#include <Services/DialogueService.h>

#include <Services/PartyService.h>
#include <Services/PartyDialogueService.h>
#include <Services/TransportService.h>

#include <Events/UpdateEvent.h>
#include <Events/DisconnectedEvent.h>
#include <Events/PartyLeftEvent.h>

#include <Messages/DialogueStateRequest.h>
#include <Messages/NotifyDialogueState.h>

#include <Actor.h>
#include <AI/AIProcess.h>
#include <Games/ActorExtension.h>
#include <Games/Misc/MenuTopicManager.h>
#include <Interface/UI.h>
#include <World.h>

namespace
{
// How often a member looks the leader's partner up again while it's set.
constexpr double kResolveInterval = 0.5;
// A refused caller usually retries every frame; report at most this often.
constexpr uint64_t kRefusalReportIntervalMs = 3000;
// A queued talk's decision older than this is forgotten: the engine stopped retrying it (it drops queued talks when
// the player walks away).
constexpr uint64_t kQueuedTalkTimeoutMs = 3000;

// The talk was queued and this is the engine retrying it (see HighProcessData::greetPending), not a direct call.
bool IsQueuedTalk(const Actor* apSpeaker) noexcept
{
    const AIProcess* pProcess = apSpeaker->currentProcess;
    return pProcess && pProcess->high && pProcess->high->greetPending;
}

std::optional<entt::entity> FindEntityByFormId(World& aWorld, const uint32_t acFormId) noexcept
{
    const auto view = aWorld.view<FormIdComponent>();
    for (const auto entity : view)
    {
        if (view.get<FormIdComponent>(entity).Id == acFormId)
            return entity;
    }

    return std::nullopt;
}

// Menus a conversation opens on top of itself. MenuTopicManager doesn't react to them (it only ends the
// conversation when the Dialogue Menu closes, on a teleport or when the speaker goes away), but whether the
// UI keeps the Dialogue Menu open under them isn't checked, so the partner is kept while one is open.
bool IsConversationSubMenuOpen() noexcept
{
    UI* pUI = UI::Get();
    if (!pUI)
        return false;

    return pUI->GetMenuOpen(BSFixedString("BarterMenu")) || pUI->GetMenuOpen(BSFixedString("GiftMenu")) ||
           pUI->GetMenuOpen(BSFixedString("Training Menu"));
}
} // namespace

DialogueService::DialogueService(World& aWorld, entt::dispatcher& aDispatcher, TransportService& aTransport) noexcept
    : m_world(aWorld)
    , m_transport(aTransport)
{
    m_updateConnection = aDispatcher.sink<UpdateEvent>().connect<&DialogueService::OnUpdate>(this);
    m_disconnectedConnection = aDispatcher.sink<DisconnectedEvent>().connect<&DialogueService::OnDisconnected>(this);
    m_partyLeftConnection = aDispatcher.sink<PartyLeftEvent>().connect<&DialogueService::OnPartyLeft>(this);
    m_dialogueStateConnection = aDispatcher.sink<NotifyDialogueState>().connect<&DialogueService::OnNotifyDialogueState>(this);
}

bool DialogueService::IsLeaderTalkingTo(const uint32_t aFormId) const noexcept
{
    return aFormId != 0 && m_leaderPartnerFormId.load(std::memory_order_relaxed) == aFormId;
}

bool DialogueService::IsPrivateConversation(const Actor* apSpeaker) noexcept
{
    if (!apSpeaker)
        return false;

    // A player's character has no story to share, and the leader's game can't open a conversation with its own player.
    const ActorExtension* pExtension = const_cast<Actor*>(apSpeaker)->GetExtension();
    return apSpeaker->IsVendor() || (pExtension && pExtension->IsPlayer());
}

DialogueService::ConversationVerdict DialogueService::CheckConversationStart(const Actor* apSpeaker, const bool aForceGreet) const noexcept
{
    // Solo players and the leader talk freely, and everyone talks to shopkeepers and other players on their own game.
    if (!apSpeaker || !IsPartyMember() || IsPrivateConversation(apSpeaker))
        return ConversationVerdict::kAllow;

    // A talk the engine queued (the player talked to an NPC who was still talking) starts from the AI update, off the
    // main thread, where nothing in the world's entities can be looked at.
    const bool cOffMainThread = GetCurrentThreadId() != m_mainThreadId.load(std::memory_order_relaxed);
    const bool cQueuedTalk = !aForceGreet && IsQueuedTalk(apSpeaker);

    // Joining the leader's conversation would play its lines twice and split the dialogue state. Members taking part
    // already have it in the party's dialogue menu. A queued talk is dropped, or it opens here once the leader's ends.
    if (IsLeaderTalkingTo(apSpeaker->formID))
        return cQueuedTalk ? ConversationVerdict::kCancelQueuedTalk : ConversationVerdict::kLeaderIsTalking;

    // NPCs walk up to and greet "the player" of the game that runs their AI. The leader claims ownership of the NPCs
    // its game loads, so a force-greet normally plays out on the leader's game. This catches the rest: the leader
    // isn't near yet, an actor the leader doesn't claim, or a script greeting on this game. The NPC keeps its greet
    // pending, as when the game itself refuses one, and gets it once the leader's game owns it.
    if (aForceGreet)
        return ConversationVerdict::kLeaderIsGreeted;

    // The member talks to them: with the leader nearby the conversation is the party's from the start, instead of
    // opening here first (its greeting played on this game, then the leader took over). It looks through the world's
    // entities, so a queued talk waits for the main thread to decide; a script on another thread just opens it.
    if (cOffMainThread)
        return cQueuedTalk ? CheckQueuedTalk(apSpeaker->formID) : ConversationVerdict::kAllow;

    if (m_world.GetPartyDialogueService().CanMoveToLeader(apSpeaker))
        return ConversationVerdict::kMovedToLeader;

    return ConversationVerdict::kAllow;
}

void DialogueService::OnConversationRefused(const Actor* apSpeaker, const ConversationVerdict aVerdict) noexcept
{
    const size_t cIndex = static_cast<size_t>(aVerdict);
    if (!apSpeaker || aVerdict == ConversationVerdict::kAllow || cIndex >= m_lastRefusalTicks.size())
        return;

    // Every press asks the leader: not throttled (the leader's game ignores a request while it's in a conversation).
    if (aVerdict == ConversationVerdict::kMovedToLeader)
    {
        m_world.GetPartyDialogueService().MoveToLeader(apSpeaker);
        // A queued talk the engine retried on the main thread: dropped here, as off it.
        if (IsQueuedTalk(apSpeaker))
            CancelQueuedTalk(apSpeaker);
        return;
    }

    if (aVerdict == ConversationVerdict::kCancelQueuedTalk)
    {
        CancelQueuedTalk(apSpeaker);
        {
            std::scoped_lock lock(m_queuedTalkMutex);
            if (m_queuedTalk.FormId == apSpeaker->formID)
                m_queuedTalk = {};
        }
        spdlog::info("[DialogueService] Dropped the queued talk with {:X}: {}", apSpeaker->formID, IsLeaderTalkingTo(apSpeaker->formID) ? "the leader is talking to them" : "moved to the leader's game");
        return;
    }

    if (aVerdict == ConversationVerdict::kAwaitingDecision)
    {
        const uint32_t cFormId = apSpeaker->formID;
        {
            std::scoped_lock lock(m_queuedTalkMutex);
            const uint64_t cNow = GetTickCount64();
            if (m_queuedTalk.FormId == cFormId && m_queuedTalk.Decision == QueuedTalk::State::kDeciding && cNow - m_queuedTalk.Tick < kQueuedTalkTimeoutMs)
                return;
            m_queuedTalk = {cFormId, QueuedTalk::State::kDeciding, cNow};
        }
        m_world.GetRunner().Queue([this, cFormId]() { DecideQueuedTalk(cFormId); });
        return;
    }

    auto& lastTick = m_lastRefusalTicks[cIndex];
    const uint64_t cNow = GetTickCount64();
    uint64_t last = lastTick.load(std::memory_order_relaxed);
    if (cNow - last < kRefusalReportIntervalMs || !lastTick.compare_exchange_strong(last, cNow, std::memory_order_relaxed))
        return;

    const uint32_t cFormId = apSpeaker->formID;
    m_world.GetRunner().Queue([this, cFormId, aVerdict]() { ReportRefusal(cFormId, aVerdict); });
}

DialogueService::ConversationVerdict DialogueService::CheckQueuedTalk(const uint32_t aFormId) const noexcept
{
    std::scoped_lock lock(m_queuedTalkMutex);
    if (m_queuedTalk.FormId != aFormId || GetTickCount64() - m_queuedTalk.Tick >= kQueuedTalkTimeoutMs)
        return ConversationVerdict::kAwaitingDecision;

    switch (m_queuedTalk.Decision)
    {
    // Kept until it times out: the engine can retry a start that still fails, and it would be decided again each time.
    case QueuedTalk::State::kStayHere: return ConversationVerdict::kAllow;
    case QueuedTalk::State::kMoved: m_queuedTalk = {}; return ConversationVerdict::kCancelQueuedTalk;
    default: return ConversationVerdict::kAwaitingDecision;
    }
}

void DialogueService::DecideQueuedTalk(const uint32_t aFormId) noexcept
{
    auto& partyDialogue = m_world.GetPartyDialogueService();
    const Actor* pSpeaker = Cast<Actor>(TESForm::GetById(aFormId));
    const bool cMove = pSpeaker && partyDialogue.CanMoveToLeader(pSpeaker);
    if (cMove)
        partyDialogue.MoveToLeader(pSpeaker);

    spdlog::info("[DialogueService] Queued talk with {:X}: {}", aFormId, cMove ? "moved to the leader's game" : "opens on this game");

    std::scoped_lock lock(m_queuedTalkMutex);
    if (m_queuedTalk.FormId == aFormId && m_queuedTalk.Decision == QueuedTalk::State::kDeciding)
        m_queuedTalk = {aFormId, cMove ? QueuedTalk::State::kMoved : QueuedTalk::State::kStayHere, GetTickCount64()};
}

void DialogueService::CancelQueuedTalk(const Actor* apSpeaker) noexcept
{
    // What the engine's AI update (140704c70, ID 39637) does when it drops a player's queued talk: hide the dialogue
    // menu opened for it (140704df1 calls 14098e450, ID 52856), clear the menu's open flag (MenuTopicManager +0xB1),
    // then the pending greet. It runs on this same thread, inside the start the engine is retrying.
    using THideDialogueMenu = void();
    POINTER_SKYRIMSE(THideDialogueMenu, s_hideDialogueMenu, 52856);
    s_hideDialogueMenu.Get()();

    if (MenuTopicManager* pManager = MenuTopicManager::Get())
        pManager->menuOpen = false;

    if (const AIProcess* pProcess = apSpeaker->currentProcess; pProcess && pProcess->high)
        pProcess->high->greetPending = false;
}

void DialogueService::ReportRefusal(const uint32_t aFormId, const ConversationVerdict aVerdict) const noexcept
{
    const auto* pActor = Cast<Actor>(TESForm::GetById(aFormId));
    const char* pName = pActor && pActor->baseForm ? pActor->baseForm->GetName() : nullptr;
    if (!pName || !*pName)
        pName = "them";

    switch (aVerdict)
    {
    case ConversationVerdict::kLeaderIsTalking:
        // Members taking part have the party's dialogue menu up; this is someone who came too late or from too far.
        if (m_world.GetPartyDialogueService().IsMirrorOpen())
            break;
        spdlog::info("[DialogueService] Refused a conversation with {:X}: the party leader is talking to them", aFormId);
        m_world.GetOverlayService().SendSystemMessage(fmt::format("The party leader is talking to {}.", pName));
        break;
    case ConversationVerdict::kLeaderIsGreeted:
        // No notice: the member didn't ask for this conversation.
        spdlog::info("[DialogueService] Refused a conversation {:X} started with this player: NPCs only greet the party leader", aFormId);
        break;
    default: break;
    }
}

void DialogueService::OnUpdate(const UpdateEvent& acEvent) noexcept
{
    m_mainThreadId.store(GetCurrentThreadId(), std::memory_order_relaxed);

    const auto& partyService = m_world.GetPartyService();
    const bool cInParty = m_transport.IsOnline() && partyService.IsInParty();
    const bool cIsLeader = cInParty && partyService.IsLeader();

    // A new leader, or a change of role, makes whatever we knew stale.
    if (cInParty && (partyService.GetLeaderPlayerId() != m_lastLeaderId || cIsLeader != m_wasLeader))
    {
        Reset();
        m_lastLeaderId = partyService.GetLeaderPlayerId();
        m_wasLeader = cIsLeader;
    }

    m_isPartyMember.store(cInParty && !cIsLeader, std::memory_order_relaxed);

    if (!cInParty)
        return;

    if (cIsLeader)
    {
        UpdateOwnConversation();
        return;
    }

    m_resolveCooldown -= acEvent.Delta;
    if (m_resolveCooldown <= 0.0)
    {
        m_resolveCooldown = kResolveInterval;
        ResolveLeaderPartner();
    }
}

void DialogueService::OnDisconnected(const DisconnectedEvent& acEvent) noexcept
{
    Reset();
}

void DialogueService::OnPartyLeft(const PartyLeftEvent& acEvent) noexcept
{
    Reset();
}

void DialogueService::OnNotifyDialogueState(const NotifyDialogueState& acMessage) noexcept
{
    const auto& partyService = m_world.GetPartyService();
    if (!partyService.IsInParty() || partyService.IsLeader() || acMessage.PlayerId != partyService.GetLeaderPlayerId())
        return;

    spdlog::debug("[DialogueService] Leader {} {} conversation, speaker server id {:X}", acMessage.PlayerId, acMessage.InConversation ? "is in a" : "ended the", acMessage.SpeakerId);

    // The report can arrive before OnUpdate has seen this leader; record it so that doesn't reset the state.
    m_lastLeaderId = acMessage.PlayerId;
    m_wasLeader = false;

    if (acMessage.InConversation)
        m_leaderPartnerServerId = acMessage.SpeakerId;
    else
        m_leaderPartnerServerId.reset();

    m_resolveCooldown = kResolveInterval;
    ResolveLeaderPartner();
}

void DialogueService::UpdateOwnConversation() noexcept
{
    const uint32_t cPartner = FindOwnConversationPartner();
    const size_t cPartySize = m_world.GetPartyService().GetPartyMembers().size();

    if (cPartner == m_ownPartnerFormId && (cPartner == 0 || cPartySize <= m_reportedPartySize))
    {
        m_reportedPartySize = cPartySize;
        return;
    }

    m_ownPartnerFormId = cPartner;
    // Without a server id nothing went out: tried again on the next update, until the NPC has one.
    m_reportedPartySize = SendOwnConversation() ? cPartySize : 0;
}

uint32_t DialogueService::FindOwnConversationPartner() const noexcept
{
    // MenuTopicManager sets speaker (0x68) and menuOpen (0xB1) when a conversation with the player starts
    // (1405ef4c0 in 1.7.104) and clears both when it ends (full reset, 1405ee910).
    if (const MenuTopicManager* pManager = MenuTopicManager::Get(); pManager && pManager->menuOpen && pManager->speaker)
    {
        // Shopkeepers and players aren't shared: members stay free to talk to them meanwhile.
        if (const Actor* pSpeaker = Cast<Actor>(TESObjectREFR::GetByHandle(pManager->speaker.handle.iBits)))
            return IsPrivateConversation(pSpeaker) ? 0 : pSpeaker->formID;
    }

    if (m_ownPartnerFormId != 0 && IsConversationSubMenuOpen())
        return m_ownPartnerFormId;

    return 0;
}

bool DialogueService::SendOwnConversation() const noexcept
{
    DialogueStateRequest request{};

    if (m_ownPartnerFormId != 0)
    {
        const auto cEntity = FindEntityByFormId(m_world, m_ownPartnerFormId);
        const auto cServerId = cEntity ? Utils::GetServerId(*cEntity) : std::nullopt;
        if (!cServerId)
        {
            // Not synced (yet), so members have no way to find it. They aren't held back from it meanwhile.
            spdlog::debug("[DialogueService] No server id for conversation partner {:X} yet, not shared with the party", m_ownPartnerFormId);
            return false;
        }

        request.InConversation = true;
        request.SpeakerId = *cServerId;
    }

    spdlog::debug("[DialogueService] Sending conversation state: {}, partner {:X}, server id {:X}", request.InConversation, m_ownPartnerFormId, request.SpeakerId);

    m_transport.Send(request);
    return true;
}

void DialogueService::ResolveLeaderPartner() noexcept
{
    uint32_t formId = 0;

    if (m_leaderPartnerServerId)
    {
        if (const auto cEntity = Utils::FindEntityByServerId(*m_leaderPartnerServerId))
        {
            if (const auto* pFormIdComponent = m_world.try_get<FormIdComponent>(*cEntity))
                formId = pFormIdComponent->Id;
        }
    }

    m_leaderPartnerFormId.store(formId, std::memory_order_relaxed);
}

void DialogueService::Reset() noexcept
{
    m_leaderPartnerFormId.store(0, std::memory_order_relaxed);
    m_leaderPartnerServerId.reset();
    m_ownPartnerFormId = 0;
    m_reportedPartySize = 0;
    m_resolveCooldown = 0.0;

    std::scoped_lock lock(m_queuedTalkMutex);
    m_queuedTalk = {};
}
