#include <Services/DialogueService.h>

#include <Services/PartyService.h>
#include <Services/PartyDialogueService.h>
#include <Services/TransportService.h>

#include <Events/UpdateEvent.h>
#include <Events/DisconnectedEvent.h>
#include <Events/PartyLeftEvent.h>

#include <Messages/NotifyDialogueSnapshot.h>

#include <Actor.h>
#include <AI/AIProcess.h>
#include <Games/ActorExtension.h>
#include <Games/Misc/MenuTopicManager.h>
#include <World.h>

namespace
{
// How often a member looks the leader's partner up again while it's set.
constexpr double kResolveInterval = 0.5;
// A refused caller usually retries every frame; report at most this often.
constexpr uint64_t kRefusalReportIntervalMs = 3000;
// A held talk's decision older than this is forgotten: the engine stopped retrying it (it drops queued talks when
// the player walks away).
constexpr uint64_t kPendingTalkTimeoutMs = 3000;

// The talk was queued and this is the engine retrying it (see HighProcessData::greetPending), not a direct call.
bool IsQueuedTalk(const Actor* apSpeaker) noexcept
{
    const AIProcess* pProcess = apSpeaker->currentProcess;
    return pProcess && pProcess->high && pProcess->high->greetPending;
}
} // namespace

DialogueService::DialogueService(World& aWorld, entt::dispatcher& aDispatcher, TransportService& aTransport) noexcept
    : m_world(aWorld)
    , m_transport(aTransport)
{
    m_updateConnection = aDispatcher.sink<UpdateEvent>().connect<&DialogueService::OnUpdate>(this);
    m_disconnectedConnection = aDispatcher.sink<DisconnectedEvent>().connect<&DialogueService::OnDisconnected>(this);
    m_partyLeftConnection = aDispatcher.sink<PartyLeftEvent>().connect<&DialogueService::OnPartyLeft>(this);
    m_snapshotConnection = aDispatcher.sink<NotifyDialogueSnapshot>().connect<&DialogueService::OnNotifyDialogueSnapshot>(this);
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

    // Joining the leader's conversation would play its lines twice and split the dialogue state. Members taking part
    // already have it in the party's dialogue menu. A queued talk is dropped, or it opens here once the leader's ends.
    if (IsLeaderTalkingTo(apSpeaker->formID))
        return !aForceGreet && IsQueuedTalk(apSpeaker) ? ConversationVerdict::kCancelQueuedTalk : ConversationVerdict::kLeaderIsTalking;

    // NPCs walk up to and greet "the player" of the game that runs their AI. The leader claims ownership of the NPCs
    // its game loads, so a force-greet normally plays out on the leader's game. This catches the rest: the leader
    // isn't near yet, an actor the leader doesn't claim, or a script greeting on this game. The NPC keeps its greet
    // pending, as when the game itself refuses one, and gets it once the leader's game owns it.
    if (aForceGreet)
        return ConversationVerdict::kLeaderIsGreeted;

    // The member talks to them: with the leader nearby the conversation is the party's from the start, instead of
    // opening here first (its greeting played on this game, then the leader took over). Deciding looks through the
    // world's entities, and the game starts talks and runs our update on changing job threads: the update decides.
    return CheckPendingTalk(apSpeaker->formID);
}

void DialogueService::OnConversationRefused(const Actor* apSpeaker, const ConversationVerdict aVerdict) noexcept
{
    const size_t cIndex = static_cast<size_t>(aVerdict);
    if (!apSpeaker || aVerdict == ConversationVerdict::kAllow || cIndex >= m_lastRefusalTicks.size())
        return;

    if (aVerdict == ConversationVerdict::kCancelQueuedTalk)
    {
        CancelQueuedTalk(apSpeaker);
        {
            std::scoped_lock lock(m_pendingTalkMutex);
            if (m_pendingTalk.FormId == apSpeaker->formID)
                m_pendingTalk = {};
        }
        spdlog::info(
            "[DialogueService] Dropped the queued talk with {:X}: {}", apSpeaker->formID,
            IsLeaderTalkingTo(apSpeaker->formID) ? "the leader is talking to them" : "moved to the leader's game");
        return;
    }

    if (aVerdict == ConversationVerdict::kAwaitingDecision)
    {
        const uint32_t cFormId = apSpeaker->formID;
        {
            std::scoped_lock lock(m_pendingTalkMutex);
            const uint64_t cNow = GetTickCount64();
            if (m_pendingTalk.FormId == cFormId && m_pendingTalk.Decision == PendingTalk::State::kDeciding && cNow - m_pendingTalk.Tick < kPendingTalkTimeoutMs)
                return;
            m_pendingTalk = {cFormId, PendingTalk::State::kDeciding, cNow};
        }
        m_world.GetRunner().Queue([this, cFormId]() { DecidePendingTalk(cFormId); });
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

DialogueService::ConversationVerdict DialogueService::CheckPendingTalk(const uint32_t aFormId) const noexcept
{
    std::scoped_lock lock(m_pendingTalkMutex);
    if (m_pendingTalk.FormId != aFormId || GetTickCount64() - m_pendingTalk.Tick >= kPendingTalkTimeoutMs)
        return ConversationVerdict::kAwaitingDecision;

    switch (m_pendingTalk.Decision)
    {
    // Kept until it times out: the engine can retry a start that still fails, and it would be decided again each time.
    case PendingTalk::State::kStayHere: return ConversationVerdict::kAllow;
    case PendingTalk::State::kMoved: m_pendingTalk = {}; return ConversationVerdict::kCancelQueuedTalk;
    default: return ConversationVerdict::kAwaitingDecision;
    }
}

void DialogueService::DecidePendingTalk(const uint32_t aFormId) noexcept
{
    {
        std::scoped_lock lock(m_pendingTalkMutex);
        // The player talked to someone else meanwhile.
        if (m_pendingTalk.FormId != aFormId || m_pendingTalk.Decision != PendingTalk::State::kDeciding)
            return;
    }

    auto& partyDialogue = m_world.GetPartyDialogueService().GetMember();
    auto* pSpeaker = Cast<Actor>(TESForm::GetById(aFormId));
    // Read before moving it: the engine retries a queued talk itself, a direct one was refused for good.
    const bool cQueued = pSpeaker && IsQueuedTalk(pSpeaker);
    const bool cMove = pSpeaker && partyDialogue.CanMoveToLeader(pSpeaker);
    if (cMove)
        partyDialogue.MoveToLeader(pSpeaker);

    spdlog::info("[DialogueService] {} with {:X}: {}", cQueued ? "Queued talk" : "Talk", aFormId, cMove ? "moved to the leader's game" : "opens on this game");

    {
        std::scoped_lock lock(m_pendingTalkMutex);
        if (m_pendingTalk.FormId != aFormId || m_pendingTalk.Decision != PendingTalk::State::kDeciding)
            return;

        // Nothing is left to cancel for a direct talk that moved, and the next press has to ask again.
        if (cMove && !cQueued)
            m_pendingTalk = {};
        else
            m_pendingTalk = {aFormId, cMove ? PendingTalk::State::kMoved : PendingTalk::State::kStayHere, GetTickCount64()};
    }

    // Only the refused call again: activating the NPC a second time would run its OnActivate scripts twice.
    if (!cMove && !cQueued && pSpeaker)
    {
        pSpeaker->StartDialogueWithPlayer();

        // The next press asks again, the leader may be near by then. Unless the engine queued this one: it retries it.
        std::scoped_lock lock(m_pendingTalkMutex);
        if (m_pendingTalk.FormId == aFormId && !IsQueuedTalk(pSpeaker))
            m_pendingTalk = {};
    }
}

void DialogueService::CancelQueuedTalk(const Actor* apSpeaker) noexcept
{
    // What the engine's AI update (140704c70, ID 39637) does when it drops a player's queued talk: hide the dialogue
    // menu opened for it (140704df1 calls 14098e450, ID 52856), clear the menu's open flag (MenuTopicManager +0xB1),
    // then the pending greet. It runs on this same thread, inside the start the engine is retrying.
    //
    // The menu is left alone while the player talks to someone else (a vendor, say): the engine also retries a queued talk
    // then, and hiding the menu would end that conversation.
    MenuTopicManager* pManager = MenuTopicManager::Get();
    if (!pManager || !pManager->menuOpen || !pManager->speaker || pManager->IsCurrentSpeaker(apSpeaker->GetHandle()))
    {
        using THideDialogueMenu = void();
        POINTER_SKYRIMSE(THideDialogueMenu, s_hideDialogueMenu, 52856);
        s_hideDialogueMenu.Get()();

        if (pManager)
            pManager->menuOpen = false;
    }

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
        if (m_world.GetPartyDialogueService().GetMember().IsMenuOpen())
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

    if (!cInParty || cIsLeader)
        return;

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

void DialogueService::OnNotifyDialogueSnapshot(const NotifyDialogueSnapshot& acMessage) noexcept
{
    const auto& partyService = m_world.GetPartyService();
    if (!partyService.IsInParty() || partyService.IsLeader() || acMessage.PlayerId != partyService.GetLeaderPlayerId())
        return;

    // It can arrive before OnUpdate has seen this leader; record them so that doesn't reset the state.
    m_lastLeaderId = acMessage.PlayerId;
    m_wasLeader = false;

    // No server id: the leader's game doesn't have one for the NPC yet, so members have no way to find it.
    const uint32_t cSpeakerId = acMessage.Snapshot.InConversation ? acMessage.Snapshot.SpeakerId : 0;
    if (cSpeakerId == m_leaderPartnerServerId)
        return;

    spdlog::debug("[DialogueService] Leader {} talks to server id {:X} now (0: nobody)", acMessage.PlayerId, cSpeakerId);
    m_leaderPartnerServerId = cSpeakerId;
    m_resolveCooldown = kResolveInterval;
    ResolveLeaderPartner();
}

void DialogueService::ResolveLeaderPartner() noexcept
{
    uint32_t formId = 0;

    if (m_leaderPartnerServerId != 0)
    {
        if (const auto cEntity = Utils::FindEntityByServerId(m_leaderPartnerServerId))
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
    m_leaderPartnerServerId = 0;
    m_resolveCooldown = 0.0;

    std::scoped_lock lock(m_pendingTalkMutex);
    m_pendingTalk = {};
}
