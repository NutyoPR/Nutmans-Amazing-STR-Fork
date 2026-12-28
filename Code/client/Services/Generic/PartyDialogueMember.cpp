#include <Services/PartyDialogueMember.h>
#include <Services/DialogueService.h>

#include <Services/PartyService.h>
#include <Services/TransportService.h>

#include <Messages/DialogueVoteRequest.h>
#include <Messages/NotifyDialogueSnapshot.h>

#include <Actor.h>
#include <PlayerCharacter.h>
#include <Forms/ActorValueInfo.h>
#include <Forms/TESQuest.h>
#include <Forms/TESObjectCELL.h>
#include <Games/Misc/MenuTopicManager.h>
#include <Interface/IMenu.h>
#include <Interface/Menus/DialogueMenu.h>
#include <Interface/Menus/PartyDialogueMenu.h>
#include <World.h>

using namespace PartyDialogue;

namespace
{
constexpr double kSpeechcraftInterval = 1.0;
constexpr double kBusyInterval = 0.5;
// How long the leader's game gets to open a conversation a member asked for before the member is told it didn't.
constexpr uint64_t kMoveRequestTimeoutMs = 3000;
// How long the UI gets to open or take down the menu before we ask again or force it.
constexpr double kMirrorRequestTimeout = 2.0;
// How long a member who stepped out of the party menu (Tab) has before it opens again.
constexpr auto kStepOutGrace = std::chrono::seconds(5);
// Quests of type None with at least this many stages are story quests, see IsStoryQuest.
constexpr uint32_t kStoryStageCount = 5;

// Whether a topic of this quest moves the story along, so a member's conversation goes to the leader's game. Checked
// against Enderal's data (Skyrim.esm and Forgotten Stories): main, guild and side quests (types 1, 3, 4, 5, 8) own the
// story topics; Miscellaneous (6) owns MerchantDialogue, BankSystem, GenericDialogue and the like. Type None (0) mixes
// both: the story quests among them (MQ09, MQ10a, NQ05, NQ06, NQ26) have 5 to 18 stages, the small-talk and companion
// quests (ArkGenericDialogue, JesparDialogue...) 4 at most. NQ20 (2 stages) is the one story quest this misses.
bool IsStoryQuest(const TESQuest* apQuest) noexcept
{
    if (!apQuest)
        return false;

    switch (apQuest->type)
    {
    case TESQuest::Type::Miscellaneous: return false;
    case TESQuest::Type::None:
    {
        uint32_t stages = 0;
        for (TESQuest::Stage* pStage : const_cast<TESQuest*>(apQuest)->stages)
        {
            if (pStage)
                ++stages;
        }
        return stages >= kStoryStageCount;
    }
    default: return true;
    }
}

// How many of the topics the dialogue menu shows are story topics, and how many it shows.
std::pair<uint32_t, uint32_t> CountStoryTopics() noexcept
{
    uint32_t story = 0;
    uint32_t shown = 0;

    const MenuTopicManager* pManager = MenuTopicManager::Get();
    if (!pManager || !pManager->pOptions)
        return {story, shown};

    const auto* pEntry = &pManager->pOptions->entry;
    if (pManager->skipFirstOption)
        pEntry = pEntry->next;

    for (; pEntry && pEntry->data; pEntry = pEntry->next)
    {
        if (pEntry->data->hidden)
            continue;
        ++shown;
        if (IsStoryQuest(pEntry->data->parentQuest))
            ++story;
    }

    return {story, shown};
}

GFxValue MakeString(const String& acText) noexcept
{
    GFxValue value{};
    value.type = GFxValue::kString;
    value.value.pString = acText.c_str();
    return value;
}

GFxValue MakeNumber(const double acNumber) noexcept
{
    GFxValue value{};
    value.type = GFxValue::kNumber;
    value.value.number = acNumber;
    return value;
}

GFxValue MakeBool(const bool acBool) noexcept
{
    GFxValue value{};
    value.type = GFxValue::kBoolean;
    value.value.boolean = acBool;
    return value;
}
} // namespace

PartyDialogueMember::PartyDialogueMember(Context& aContext) noexcept
    : m_world(aContext.GameWorld)
    , m_transport(aContext.Transport)
    , m_mutex(aContext.Mutex)
    , m_stats(aContext.Counters)
    , m_overlay(aContext.GameWorld, *this)
{
}

void PartyDialogueMember::Reset(const bool aActive) noexcept
{
    m_active.store(aActive, std::memory_order_relaxed);
    m_checkLocalConversation.store(false, std::memory_order_relaxed);
    {
        std::scoped_lock lock(m_mutex);
        m_leaderSnapshot = {};
    }

    m_leaderId = 0;
    m_leaderSnapshotChanged = false;
    // One still on its way comes up otherwise, with nothing left to close it.
    const bool cCloseMenu = m_mirrorOpen || m_mirrorRequested;
    m_closingMirror = m_mirrorOpen;
    m_mirrorRequested = false;
    m_mirrorRequestAge = 0.0;
    m_stepOutUntil = {};
    m_overlay.Reset();
    m_hoverSent = {0, UINT32_MAX};
    m_idleSent = false;
    m_reportedSpeechcraft = UINT32_MAX;
    m_speechcraftCooldown = 0.0;
    m_routedFormId = 0;
    m_moveRequestFormId = 0;
    m_topicVoteSent.reset();
    m_skipVoteSent.reset();
    m_busy = false;
    m_busyCooldown = 0.0;

    if (cCloseMenu)
        PartyDialogueMenu::Close();
}

DialogueSnapshot PartyDialogueMember::GetSnapshot() const noexcept
{
    std::scoped_lock lock(m_mutex);
    return m_leaderSnapshot;
}

bool PartyDialogueMember::IsMenuOpen() const noexcept
{
    return PartyDialogueMenu::Get() != nullptr;
}

void PartyDialogueMember::OnMovieCall(const char* apMethod) noexcept
{
    // The player's own conversation: its topics are checked on the next update.
    if (IsActive() && std::strcmp(apMethod, GameDialogueMenu::kPopulateDialogueList) == 0)
        m_checkLocalConversation.store(true, std::memory_order_relaxed);
}

void PartyDialogueMember::OnSnapshot(const NotifyDialogueSnapshot& acMessage) noexcept
{
    const auto& cSnapshot = acMessage.Snapshot;
    {
        std::scoped_lock lock(m_mutex);
        m_leaderSnapshot = cSnapshot;
        m_leaderSnapshot.Notices.clear();
        ++m_stats.SnapshotsReceived;
    }
    m_leaderId = acMessage.PlayerId;
    m_leaderSnapshotChanged = true;

    spdlog::debug(
        "[PartyDialogue] Got snapshot: {}, turn {}, line {}, {} topics, players [{}], voted [{}], skip [{}], {} chat lines", cSnapshot.InConversation ? "talking" : "not talking",
        cSnapshot.TurnSeq, cSnapshot.LineSeq, cSnapshot.Topics.size(), JoinIds(cSnapshot.Participants), JoinIds(cSnapshot.TopicVoters), JoinIds(cSnapshot.SkipVoters),
        cSnapshot.Notices.size());

    // The leader's lines about the votes, for everyone taking part.
    if (!cSnapshot.Notices.empty() && Contains(cSnapshot.Participants, m_transport.GetLocalPlayerId()))
        PostToChat(m_world, cSnapshot.Notices);
}

void PartyDialogueMember::Update(const double aDelta) noexcept
{
    ReportSpeechcraft(aDelta);
    UpdateOwnConversation();

    if (m_checkLocalConversation.exchange(false, std::memory_order_relaxed))
        CheckLocalConversation();

    const bool cChanged = std::exchange(m_leaderSnapshotChanged, false);
    const DialogueSnapshot& cSnapshot = m_leaderSnapshot;

    if (cChanged)
        TrackVoteAck(cSnapshot);

    const uint32_t cLocalId = m_transport.GetLocalPlayerId();

    m_busyCooldown -= aDelta;
    if (m_busyCooldown <= 0.0)
    {
        m_busyCooldown = kBusyInterval;
        m_busy = IsLocalPlayerBusy();
    }

    const bool cListed = cSnapshot.InConversation && Contains(cSnapshot.Participants, cLocalId);

    // The leader's game didn't open the conversation the player asked for (it's busy, or the leader walked off).
    if (m_moveRequestFormId != 0)
    {
        if (cListed)
            m_moveRequestFormId = 0;
        else if (ElapsedMs(m_moveRequestedAt) >= kMoveRequestTimeoutMs)
        {
            spdlog::info("[PartyDialogue] The leader's game didn't open the conversation with {:X}", m_moveRequestFormId);
            const char* pName = GetName(Cast<Actor>(TESForm::GetById(m_moveRequestFormId)));
            PostToChat(m_world, {String(fmt::format("The party leader can't talk to {} right now.", pName).c_str())});
            m_moveRequestFormId = 0;
        }
    }

    // A step out (Tab) lasts for this conversation only.
    if (!cSnapshot.InConversation)
        m_stepOutUntil = {};
    const bool cSteppedOut = Clock::now() < m_stepOutUntil;

    // The player stays in the conversation until it ends. Stepping out closes the menu for a few seconds, and another
    // menu of theirs delays the party's menu until it closes.
    const bool cWantMirror = cListed && !cSteppedOut && (m_mirrorOpen || !m_busy);
    m_mirrorRequestAge += aDelta;

    // Fading out. A conversation that starts meanwhile gets a new menu once this one is gone.
    if (m_mirrorOpen && m_closingMirror)
    {
        if (m_mirrorRequestAge > kMirrorRequestTimeout)
        {
            PartyDialogueMenu::Close();
            m_mirrorRequestAge = 0.0;
        }
        return;
    }

    if (cWantMirror && !m_mirrorOpen)
    {
        if (!m_mirrorRequested || m_mirrorRequestAge > kMirrorRequestTimeout)
        {
            PartyDialogueMenu::Register();
            PartyDialogueMenu::Open();
            m_mirrorRequested = true;
            m_mirrorRequestAge = 0.0;
            spdlog::info("[PartyDialogue] Opening the party dialogue menu (turn {}, line {})", cSnapshot.TurnSeq, cSnapshot.LineSeq);
        }
        return;
    }

    if (!cWantMirror && m_mirrorOpen)
    {
        // Fade out as the game's menu does; the movie then calls CloseMenu and FadeDone, and FadeDone closes it.
        m_closingMirror = true;
        m_mirrorRequestAge = 0.0;
        if (auto* pMenu = PartyDialogueMenu::Get())
            pMenu->Invoke(GameDialogueMenu::kStartHideMenu);
        const char* pReason = !cSnapshot.InConversation ? "the conversation ended" : cSteppedOut ? "stepped out for a few seconds" : "no longer taking part";
        spdlog::info("[PartyDialogue] Closing the party dialogue menu ({})", pReason);
        return;
    }

    if (m_mirrorOpen && (cChanged || !m_mirrorPrimed))
        ApplyToMenu(!m_mirrorPrimed);

    if (m_mirrorOpen && m_mirrorPrimed)
    {
        if (const PartyDialogueMenu* pMenu = PartyDialogueMenu::Get())
            m_overlay.Update(pMenu->uiMovie, aDelta);
    }
}

void PartyDialogueMember::ApplyToMenu(const bool aFull) noexcept
{
    PartyDialogueMenu* pMenu = PartyDialogueMenu::Get();
    if (!pMenu)
        return;

    const DialogueSnapshot& cSnapshot = m_leaderSnapshot;
    const DialogueSnapshot& cShown = m_shownSnapshot;

    uint32_t invokes = 0;
    const auto invoke = [pMenu, &invokes](const char* apMethod, const GFxValue* apArgs = nullptr, const uint32_t acCount = 0)
    {
        ++invokes;
        pMenu->Invoke(apMethod, apArgs, acCount);
    };
    const uint32_t cLocalId = m_transport.GetLocalPlayerId();

    // Everything is drawn as the leader's menu draws it; the votes are drawn by the overlay.
    if (aFull || cSnapshot.SpeakerName != cShown.SpeakerName)
    {
        const GFxValue cName = MakeString(cSnapshot.SpeakerName);
        invoke(GameDialogueMenu::kSetSpeakerName, &cName, 1);
    }

    // The party settled on an option: the menu plays it as a click would, unless the player's own click already did or the
    // next list is here already.
    const bool cNewTurn = aFull || cSnapshot.TurnSeq != cShown.TurnSeq;
    if (!cNewTurn && !cSnapshot.PickShown && cSnapshot.PickedIndex >= 0 && (cSnapshot.PickSeq != cShown.PickSeq || cShown.PickShown))
        m_overlay.Play(pMenu->uiMovie, static_cast<uint32_t>(cSnapshot.PickedIndex));

    if (cNewTurn || !IsSameTopicList(cSnapshot.Topics, cShown.Topics) || cSnapshot.SelectedIndex != cShown.SelectedIndex)
    {
        Vector<GFxValue> args;
        args.reserve(cSnapshot.Topics.size() * 3 + 1);
        for (size_t i = 0; i < cSnapshot.Topics.size(); ++i)
        {
            args.push_back(MakeString(cSnapshot.Topics[i].Text));
            args.push_back(MakeBool(cSnapshot.Topics[i].IsNew));
            args.push_back(MakeNumber(cSnapshot.Topics[i].Index));
        }
        args.push_back(MakeNumber(cSnapshot.SelectedIndex));
        invoke(GameDialogueMenu::kPopulateDialogueList, args.data(), static_cast<uint32_t>(args.size()));
    }

    if (cSnapshot.ListShown && (cNewTurn || !cShown.ListShown))
    {
        // No exit button: members don't leave the leader's conversation (Tab only steps out for a few seconds).
        const GFxValue cArgs[] = {MakeBool(true), MakeBool(true)};
        invoke(GameDialogueMenu::kShowDialogueList, cArgs, 2);
        // DialogueMenu.as takes a topic click only while bAllowProgress is set; SkipText clears it and only OnVoiceReady
        // (NotifyVoiceReady) sets it again, after SetClickDelay's time. On the leader's game the skip goes through and
        // the next line sets it. Here a skip is only a vote: when the line ended by itself and the list came, nothing set
        // it again and the list took no clicks (the 2026-12-20 playtest's softlocks, every time after a member's skip).
        GameDialogueMenu::SetClickDelay(pMenu->uiMovie, GameDialogueMenu::kListClickDelay);
        invoke(GameDialogueMenu::kNotifyVoiceReady);
    }

    const bool cNewLine = aFull || cSnapshot.LineSeq != cShown.LineSeq;
    if (cNewLine || cSnapshot.Line != cShown.Line)
    {
        if (cSnapshot.Line.empty())
        {
            invoke(GameDialogueMenu::kHideDialogueText);
        }
        else
        {
            const GFxValue cLine = MakeString(cSnapshot.Line);
            invoke(GameDialogueMenu::kShowDialogueText, &cLine, 1);
        }
    }

    // Lets the player click to skip, unless they already did for this line.
    const bool cVoiceReadyNow = cSnapshot.VoiceReady && (cNewLine || !cShown.VoiceReady);
    const bool cAskedToSkip = Contains(cSnapshot.SkipVoters, cLocalId);
    if (cVoiceReadyNow && !cAskedToSkip)
    {
        GameDialogueMenu::SetClickDelay(pMenu->uiMovie, GameDialogueMenu::kLineClickDelay);
        invoke(GameDialogueMenu::kNotifyVoiceReady);
    }

    // Logged until we know whether every line reaches members as ready to skip (the playtests' unskippable lines).
    if (!aFull && !cSnapshot.Line.empty() && cVoiceReadyNow)
        spdlog::info("[PartyDialogue] Line {}: ready to skip{}{}", cSnapshot.LineSeq, cNewLine ? " as it came" : "", cAskedToSkip ? " (already asked, not passed on)" : "");
    else if (!aFull && cNewLine && !cSnapshot.Line.empty())
        spdlog::info("[PartyDialogue] Line {}: shown, not ready to skip yet", cSnapshot.LineSeq);

    {
        std::scoped_lock lock(m_mutex);
        m_stats.MirrorInvokes += invokes;
    }

    spdlog::debug("[PartyDialogue] Updated the party dialogue menu: {} (turn {}, line {})", aFull ? "full" : "changes", cSnapshot.TurnSeq, cSnapshot.LineSeq);
    m_overlay.SetState(PartyDialogueOverlay::MakeState(m_world, cSnapshot, m_leaderId, cLocalId));
    m_shownSnapshot = cSnapshot;
    m_mirrorPrimed = true;
}

void PartyDialogueMember::TrackMenu() noexcept
{
    const bool cOpen = PartyDialogueMenu::Get() != nullptr;
    if (cOpen == m_mirrorOpen)
        return;

    // The camera turns at the screen's edges and the controls narrow as in the game's own dialogue.
    PartyDialogueMenu::NotifyPlayerControls(cOpen);

    // A new menu, maybe at the old one's address: the overlay is set up in it again, and what was sent from the old one
    // is settled.
    m_overlay.Reset();
    m_topicVoteSent.reset();
    m_skipVoteSent.reset();
    OnIdle(false);

    m_mirrorOpen = cOpen;
    m_mirrorRequested = false;
    m_mirrorPrimed = false;
    m_closingMirror = false;
    m_shownSnapshot = {};
    if (cOpen)
    {
        std::scoped_lock lock(m_mutex);
        ++m_stats.MirrorOpens;
    }
    spdlog::info("[PartyDialogue] Party dialogue menu {}", cOpen ? "opened" : "closed");
}

void PartyDialogueMember::OnTopicClicked(const uint32_t aTopicIndex) noexcept
{
    // The menu still takes clicks while it fades out; someone who steps out doesn't vote.
    if (m_closingMirror)
        return;

    // The turn on screen, which the clicked index belongs to: the leader's newer snapshot may not be shown yet, and its
    // turn would make this a pick in a list the player hasn't seen (the leader drops it as stale instead).
    const uint32_t cTurn = m_shownSnapshot.TurnSeq;

    // With a confirmed vote on another option only clicking that one (to take it back) does anything; the leader would
    // drop this anyway.
    const uint32_t cLocalId = m_transport.GetLocalPlayerId();
    for (const auto& cTopic : m_shownSnapshot.Topics)
    {
        if (cTopic.Index != aTopicIndex && Contains(cTopic.Voters, cLocalId))
        {
            spdlog::info("[PartyDialogue] Clicked topic {} with a vote on {}, not sent", aTopicIndex, cTopic.Index);
            return;
        }
    }

    spdlog::info("[PartyDialogue] Picked topic {} for turn {}", aTopicIndex, cTurn);
    m_topicVoteSent.emplace(cTurn, Clock::now());
    SendVote(DialogueVoteRequest::kTopic, cTurn, aTopicIndex);
}

void PartyDialogueMember::OnVoteClick(const uint32_t aTopicIndex) noexcept
{
    OnTopicClicked(aTopicIndex);
}

void PartyDialogueMember::OnHover(const int32_t aTopicIndex) noexcept
{
    const uint32_t cTurn = m_shownSnapshot.TurnSeq;
    const uint32_t cIndex = aTopicIndex < 0 ? UINT32_MAX : static_cast<uint32_t>(aTopicIndex);
    if (std::make_pair(cTurn, cIndex) == m_hoverSent)
        return;

    m_hoverSent = {cTurn, cIndex};
    // Not a vote: left out of the vote counters.
    DialogueVoteRequest request{};
    request.VoteKind = DialogueVoteRequest::kHover;
    request.Seq = cTurn;
    request.Value = cIndex;
    m_transport.Send(request);
}

void PartyDialogueMember::OnIdle(const bool aIdle) noexcept
{
    if (aIdle == m_idleSent)
        return;

    m_idleSent = aIdle;
    DialogueVoteRequest request{};
    request.VoteKind = DialogueVoteRequest::kIdle;
    request.Value = aIdle ? 1 : 0;
    m_transport.Send(request);
}

void PartyDialogueMember::OnSkip() noexcept
{
    // As for topics.
    if (m_closingMirror)
        return;

    // The line on screen, as for topics.
    const uint32_t cLine = m_shownSnapshot.LineSeq;

    spdlog::info("[PartyDialogue] Asked to skip line {}", cLine);
    m_skipVoteSent.emplace(cLine, Clock::now());
    SendVote(DialogueVoteRequest::kSkip, cLine, 0);
}

void PartyDialogueMember::OnMenuClosed() noexcept
{
    if (m_closingMirror)
        return;

    // Cancel is kept from the movie (PartyDialogueMenu::ProcessMessage steps out instead) and the exit button hidden, so
    // this shouldn't happen. If it does, the movie fades out and goes away, and Update opens it again: the player
    // stays in.
    spdlog::warn("[PartyDialogue] The party dialogue menu asked to close while the conversation goes on; it opens again");
    m_mirrorRequested = false;
}

void PartyDialogueMember::OnStepOut() noexcept
{
    // Once per press: a second Tab while the menu fades out or stays closed doesn't extend the wait.
    if (m_closingMirror || Clock::now() < m_stepOutUntil)
        return;

    m_stepOutUntil = Clock::now() + kStepOutGrace;
    spdlog::info("[PartyDialogue] Stepped out of the party dialogue menu, it opens again in {} s", kStepOutGrace.count());
}

void PartyDialogueMember::SendVote(const uint8_t aKind, const uint32_t aSeq, const uint32_t aValue) noexcept
{
    DialogueVoteRequest request{};
    request.VoteKind = static_cast<DialogueVoteRequest::Kind>(aKind);
    request.Seq = aSeq;
    request.Value = aValue;
    m_transport.Send(request);

    // The leader doesn't count this one either.
    if (aKind == DialogueVoteRequest::kSpeechcraft)
        return;

    std::scoped_lock lock(m_mutex);
    ++m_stats.VotesSent;
}

void PartyDialogueMember::ReportSpeechcraft(const double aDelta) noexcept
{
    m_speechcraftCooldown -= aDelta;
    if (m_speechcraftCooldown > 0.0)
        return;
    m_speechcraftCooldown = kSpeechcraftInterval;

    const PlayerCharacter* pPlayer = PlayerCharacter::Get();
    if (!pPlayer)
        return;

    const float cSkill = std::max(pPlayer->GetActorValue(ActorValueInfo::kSpeechcraft), 0.f);
    const uint32_t cValue = static_cast<uint32_t>(std::lround(cSkill * 100.f));
    if (cValue == m_reportedSpeechcraft)
        return;

    m_reportedSpeechcraft = cValue;
    SendVote(DialogueVoteRequest::kSpeechcraft, 0, cValue);
}

void PartyDialogueMember::CheckLocalConversation() noexcept
{
    const Actor* pNpc = FindConversationSpeaker();
    if (!pNpc || pNpc->formID == m_routedFormId)
        return;

    // Shopkeepers and players talk to each player on their own.
    if (DialogueService::IsPrivateConversation(pNpc))
    {
        spdlog::info("[PartyDialogue] Own conversation with {:X}, a vendor or a player: stays on this game", pNpc->formID);
        m_routedFormId = pNpc->formID;
        return;
    }

    const auto [cStory, cShown] = CountStoryTopics();
    spdlog::info("[PartyDialogue] Own conversation with {:X}: {} of {} topics are story topics", pNpc->formID, cStory, cShown);
    if (cStory == 0)
        return;

    const auto cServerId = FindServerId(m_world, pNpc->formID);
    if (!cServerId)
    {
        spdlog::info("[PartyDialogue] {:X} has no server id, so the conversation stays on this game", pNpc->formID);
        return;
    }

    m_routedFormId = pNpc->formID;
    SendVote(DialogueVoteRequest::kStartConversation, 0, *cServerId);

    // Whether the leader is close enough, as this game sees it; the leader's game decides. Near, the conversation
    // normally never opened here (MoveToLeader): this is one the leader came close to while it was up.
    if (!IsLeaderNear(pNpc))
        PostToChat(m_world, {String("The party leader needs to be here to talk about this.")});

    // Closes the menu the way the player would (Tab): it fades, then the game's CloseMenu ends the conversation.
    if (const IMenu* pMenu = GameDialogueMenu::Get())
        GameDialogueMenu::InvokeMovie(pMenu->uiMovie, GameDialogueMenu::kStartHideMenu, nullptr, 0);
}

const Actor* PartyDialogueMember::FindLeaderActor() const noexcept
{
    const uint32_t cLeaderId = m_world.GetPartyService().GetLeaderPlayerId();
    const auto view = m_world.view<PlayerComponent, FormIdComponent>();
    for (const auto entity : view)
    {
        if (view.get<PlayerComponent>(entity).Id == cLeaderId)
            return Cast<Actor>(TESForm::GetById(view.get<FormIdComponent>(entity).Id));
    }

    return nullptr;
}

bool PartyDialogueMember::IsLeaderNear(const Actor* apNpc) const noexcept
{
    return IsInRange(apNpc, FindLeaderActor());
}

bool PartyDialogueMember::CanMoveToLeader(const Actor* apNpc) const noexcept
{
    if (!IsActive() || !apNpc || DialogueService::IsPrivateConversation(apNpc))
        return false;

    // Logged until we know why some story conversations open here first instead of on the leader's game.
    const char* pReason = nullptr;
    const Actor* pLeader = FindLeaderActor();
    if (!pLeader)
        pReason = "the leader's character isn't loaded here";
    else if (!IsInRange(apNpc, pLeader))
        pReason = "the leader isn't in range";
    else if (!FindServerId(m_world, apNpc->formID))
        pReason = "the NPC has no server id";

    if (pReason)
    {
        float distance = -1.f;
        if (pLeader)
        {
            const float cDeltaX = apNpc->position.x - pLeader->position.x;
            const float cDeltaY = apNpc->position.y - pLeader->position.y;
            const float cDeltaZ = apNpc->position.z - pLeader->position.z;
            distance = std::sqrt(cDeltaX * cDeltaX + cDeltaY * cDeltaY + cDeltaZ * cDeltaZ);
        }
        const TESObjectCELL* pNpcCell = apNpc->GetParentCellEx();
        const TESObjectCELL* pLeaderCell = pLeader ? pLeader->GetParentCellEx() : nullptr;
        spdlog::info(
            "[PartyDialogue] Talked to {:X}: stays on this game, {} (leader {:.0f} units away, NPC cell {:X}, leader cell {:X})", apNpc->formID, pReason, distance,
            pNpcCell ? pNpcCell->formID : 0, pLeaderCell ? pLeaderCell->formID : 0);
        return false;
    }

    return true;
}

void PartyDialogueMember::MoveToLeader(const Actor* apNpc) noexcept
{
    const auto cServerId = apNpc ? FindServerId(m_world, apNpc->formID) : std::nullopt;
    if (!cServerId)
        return;

    spdlog::info("[PartyDialogue] Talked to {:X}: asking the leader's game to open the conversation for the party", apNpc->formID);
    {
        std::scoped_lock lock(m_mutex);
        ++m_stats.ConversationsMovedToLeader;
    }
    m_moveRequestFormId = apNpc->formID;
    m_moveRequestedAt = Clock::now();
    SendVote(DialogueVoteRequest::kStartConversation, 0, *cServerId);
}

void PartyDialogueMember::UpdateOwnConversation() noexcept
{
    const MenuTopicManager* pManager = MenuTopicManager::Get();
    if (!pManager || !pManager->menuOpen)
        m_routedFormId = 0;
}

void PartyDialogueMember::TrackVoteAck(const DialogueSnapshot& acSnapshot) noexcept
{
    const uint32_t cLocalId = m_transport.GetLocalPlayerId();

    const auto cAck =
        [this](std::optional<std::pair<uint32_t, Clock::time_point>>& aSent, const uint32_t acSeq, const Vector<uint32_t>& acVoters, const uint32_t acLocalId, const char* apWhat)
    {
        if (!aSent)
            return;

        // The turn or line moved on: the vote was settled without our seeing it in a snapshot.
        if (acSeq != aSent->first)
        {
            aSent.reset();
            return;
        }

        if (!Contains(acVoters, acLocalId))
            return;

        const uint64_t cMs = ElapsedMs(aSent->second);
        aSent.reset();
        spdlog::info("[PartyDialogue] The leader got our {} in {} ms", apWhat, cMs);

        std::scoped_lock lock(m_mutex);
        ++m_stats.VoteAcks;
        m_stats.VoteAckLastMs = cMs;
        m_stats.VoteAckMaxMs = std::max(m_stats.VoteAckMaxMs, cMs);
    };

    cAck(m_topicVoteSent, acSnapshot.TurnSeq, acSnapshot.TopicVoters, cLocalId, "pick");
    cAck(m_skipVoteSent, acSnapshot.LineSeq, acSnapshot.SkipVoters, cLocalId, "skip");
}

void PartyDialogueMember::LogState() const noexcept
{
    spdlog::info("[PartyDialogue] Member: party menu {}, busy {}, routed NPC {:X}", m_mirrorOpen ? "open" : "closed", m_busy, m_routedFormId);
}
