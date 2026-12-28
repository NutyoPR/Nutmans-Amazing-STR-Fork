#include <Services/PartyDialogueLeader.h>
#include <Services/DialogueService.h>

#include <Services/PartyService.h>
#include <Services/TransportService.h>

#include <Messages/DialogueSnapshotRequest.h>
#include <Messages/DialogueVoteRequest.h>
#include <Messages/NotifyDialogueVote.h>

#include <Actor.h>
#include <PlayerCharacter.h>
#include <Games/Misc/MenuTopicManager.h>
#include <Interface/IMenu.h>
#include <Interface/Menus/DialogueMenu.h>
#include <Interface/UI.h>
#include <World.h>

using namespace PartyDialogue;

namespace
{
constexpr double kParticipantsInterval = 0.5;
// How long a vote's pick shows in gold on every menu before it plays.
constexpr double kPickShowSeconds = 0.6;

String ReadString(const GFxValue& acValue) noexcept
{
    if (acValue.GetType() != GFxValue::kString)
        return {};

    const char* pText = acValue.GetString();
    return pText ? String(pText) : String();
}

double ReadNumber(const GFxValue& acValue) noexcept
{
    return acValue.GetType() == GFxValue::kNumber ? acValue.value.number : 0.0;
}

bool ReadBool(const GFxValue& acValue) noexcept
{
    if (acValue.GetType() == GFxValue::kBoolean)
        return acValue.value.boolean;

    return ReadNumber(acValue) != 0.0;
}

// The sneak pose, from the behavior graph as NameTagService reads it. Activating an NPC while sneaking pickpockets them.
bool IsInSneak(Actor* apActor) noexcept
{
    static BSFixedString s_isInSneak("iIsInSneak");
    uint32_t isInSneak = 0;
    return apActor->animationGraphHolder.GetVariableInt(&s_isInSneak, &isInSneak) && isInSneak != 0;
}

// Menus a conversation opens on top of itself. MenuTopicManager doesn't end the conversation for them (only when the
// Dialogue Menu closes, on a teleport or when the speaker goes away).
bool IsConversationSubMenuOpen() noexcept
{
    static const BSFixedString* s_pNames[] = {new BSFixedString("BarterMenu"), new BSFixedString("GiftMenu"), new BSFixedString("Training Menu")};

    const UI* pUI = UI::Get();
    return pUI && std::any_of(std::begin(s_pNames), std::end(s_pNames), [pUI](const BSFixedString* apName) { return pUI->GetMenuOpen(*apName); });
}
} // namespace

PartyDialogueLeader::PartyDialogueLeader(Context& aContext) noexcept
    : m_world(aContext.GameWorld)
    , m_transport(aContext.Transport)
    , m_mutex(aContext.Mutex)
    , m_stats(aContext.Counters)
    , m_overlay(aContext.GameWorld, *this)
{
}

void PartyDialogueLeader::Reset(const bool aActive) noexcept
{
    {
        std::scoped_lock lock(m_mutex);
        m_active = aActive;
        ClearConversationLocked();
        m_participantsCooldown = 0.0;
        m_speechcraft.clear();
        m_nearbyPlayers.clear();
        m_pendingStart.reset();
        m_lastAverageLogged = -1.0;
    }

    m_vendorFormId = 0;
    m_overlay.Reset();
}

DialogueSnapshot PartyDialogueLeader::GetSnapshot() const noexcept
{
    std::scoped_lock lock(m_mutex);
    return m_snapshot;
}

bool PartyDialogueLeader::IsSharingConversation() const noexcept
{
    std::scoped_lock lock(m_mutex);
    return m_active && m_snapshot.InConversation && m_snapshot.Participants.size() > 1;
}

void PartyDialogueLeader::OnMovieCall(const char* apMethod, const GFxValue* apArgs, const uint32_t aCount) noexcept
{
    std::scoped_lock lock(m_mutex);
    if (!m_active)
        return;

    HookTimer timer(m_stats);
    spdlog::debug("[PartyDialogue] Movie call {} ({} args)", apMethod, aCount);

    ++m_stats.MovieCallsCaptured;
    auto& snapshot = m_snapshot;

    if (std::strcmp(apMethod, GameDialogueMenu::kSetSpeakerName) == 0)
    {
        String name = aCount >= 1 ? ReadString(apArgs[0]) : String();
        if (name == snapshot.SpeakerName)
            return;
        snapshot.SpeakerName = std::move(name);
    }
    else if (std::strcmp(apMethod, GameDialogueMenu::kShowDialogueText) == 0)
    {
        // NotifyVoiceReady can come before the line's text and has started the line then (2026-12-27 playtest: every line
        // counted twice, and starting it again took VoiceReady from the members, who couldn't skip).
        const bool cIsStarted = snapshot.VoiceReady && snapshot.Line.empty();
        snapshot.Line = aCount >= 1 ? ReadString(apArgs[0]) : String();
        if (!cIsStarted)
            StartLineLocked();
    }
    else if (std::strcmp(apMethod, GameDialogueMenu::kHideDialogueText) == 0)
    {
        snapshot.Line.clear();
        snapshot.VoiceReady = false;
        // The line is over: a skip asked for it is moot, and mustn't hold the next click (the playtest's leader clicks
        // in the topic list were taken for skips of the line before).
        m_skipVotes.clear();
        m_leaderHoldsSkip = false;
    }
    else if (std::strcmp(apMethod, GameDialogueMenu::kPopulateDialogueList) == 0)
    {
        // (text, isNew, topicIndex) per topic, then the topic to select or -1, as DialogueMenu.as reads them.
        Vector<DialogueTopic> topics;
        for (uint32_t i = 0; aCount >= 1 && i + 2 < aCount - 1; i += 3)
        {
            DialogueTopic topic{};
            topic.Text = ReadString(apArgs[i]);
            topic.IsNew = ReadBool(apArgs[i + 1]);
            topic.Index = static_cast<uint32_t>(ReadNumber(apArgs[i + 2]));
            topics.push_back(std::move(topic));
        }
        snapshot.SelectedIndex = aCount >= 1 ? static_cast<int32_t>(ReadNumber(apArgs[aCount - 1])) : -1;
        // The game fills the list again while it's up (the playtest lost votes to that). The same options before
        // anything was played are the same turn, and the votes stay. After a pick, even the same list is a new choice.
        const bool cPickWaits = m_pendingAction.Type == LeaderAction::kPlayTopic;
        if ((!m_turnClosed || cPickWaits) && snapshot.TurnSeq != 0 && IsSameTopicList(topics, snapshot.Topics))
        {
            ++m_stats.RepeatedTopicLists;
            spdlog::debug("[PartyDialogue] Turn {}: the same {} topics again, votes kept", snapshot.TurnSeq, topics.size());
            return;
        }

        // A pick that hasn't played yet was for the old list.
        m_pendingAction = {};
        m_actionDelay = 0.0;
        snapshot.PickShown = false;

        snapshot.Topics = std::move(topics);
        snapshot.ListShown = false;
        snapshot.VoiceReady = false;
        ++snapshot.TurnSeq;
        m_topicVotes.clear();
        m_hovers.clear();
        m_leaderHoldsTopic = false;
        m_skipVotes.clear();
        m_leaderHoldsSkip = false;
        m_turnClosed = false;
        spdlog::info("[PartyDialogue] Turn {}: {} topics", snapshot.TurnSeq, snapshot.Topics.size());
        for (const auto& cTopic : snapshot.Topics)
            spdlog::info("[PartyDialogue]   topic {}: \"{}\"", cTopic.Index, cTopic.Text);
    }
    else if (std::strcmp(apMethod, GameDialogueMenu::kShowDialogueList) == 0)
    {
        // Shown again, or filled again while the pick shows: the turn is over and stays so.
        if (snapshot.ListShown || m_pendingAction.Type == LeaderAction::kPlayTopic)
            return;
        m_listShownAt = Clock::now();
        snapshot.ListShown = true;
    }
    else if (std::strcmp(apMethod, GameDialogueMenu::kNotifyVoiceReady) == 0)
    {
        // The game sends one after every list too (1405efe90, 1405f0820: the list, then this), which is no line.
        if (snapshot.ListShown)
            return;
        // With the player's dialogue subtitles off (bDialogueSubtitles) the game never sends a line's text, only this. With
        // the general ones off as well it doesn't send HideDialogueText either (140983e80 doesn't keep the line then), so
        // VoiceReady may still be set from the line before: each of these is a line of its own.
        if (snapshot.Line.empty())
            StartLineLocked();
        snapshot.VoiceReady = true;
    }
    else
    {
        return;
    }

    RefreshVoteListsLocked();
    m_dirty = true;
}

void PartyDialogueLeader::StartLineLocked() noexcept
{
    ++m_snapshot.LineSeq;
    m_snapshot.VoiceReady = false;
    m_skipVotes.clear();
    m_leaderHoldsSkip = false;
}

bool PartyDialogueLeader::OnTopicClicked(const uint32_t aTopicIndex, uint32_t& aPlayIndex) noexcept
{
    std::scoped_lock lock(m_mutex);
    aPlayIndex = aTopicIndex;

    if (!m_active || !m_snapshot.InConversation)
        return true;

    HookTimer timer(m_stats);

    // The pick is showing before it plays: nothing to change any more.
    if (m_pendingAction.Type == LeaderAction::kPlayTopic)
    {
        spdlog::info("[PartyDialogue] Turn {}: leader clicked while the pick shows, ignored", m_snapshot.TurnSeq);
        return false;
    }

    // An option the snapshot doesn't have can't be voted on, or played on the members' menus: the game plays it.
    if (!FindTopicLocked(aTopicIndex))
    {
        spdlog::warn("[PartyDialogue] Turn {}: leader clicked topic {}, which the snapshot doesn't have", m_snapshot.TurnSeq, aTopicIndex);
        return true;
    }

    // Alone, or a single option: play it as the game would. A single option is anyone's to click, the leader's or a
    // member's (see OnVote); two or more are voted on.
    if (m_snapshot.Participants.size() <= 1 || m_snapshot.Topics.size() == 1)
    {
        ++m_stats.TopicsPlayed;
        CloseTurnLocked();
        // The members' menus play the click too.
        if (m_snapshot.Participants.size() > 1)
        {
            SettlePickLocked(aTopicIndex, false, false);
            spdlog::info("[PartyDialogue] Turn {}: leader picked the only topic, playing it", m_snapshot.TurnSeq);
        }
        return true;
    }

    const uint32_t cLocalId = m_transport.GetLocalPlayerId();

    // A confirmed vote is taken back by clicking it again, and only then can another option be picked.
    const auto cIt = m_topicVotes.find(cLocalId);
    if (cIt != m_topicVotes.end() && cIt->second != aTopicIndex)
    {
        m_allowClick = true;
        spdlog::info("[PartyDialogue] Turn {}: leader clicked topic {} with a vote on {}, ignored", m_snapshot.TurnSeq, aTopicIndex, cIt->second);
        return false;
    }
    if (cIt != m_topicVotes.end())
    {
        m_topicVotes.erase(cIt);
        m_leaderHoldsTopic = false;
        m_allowClick = true;
        RefreshVoteListsLocked();
        m_dirty = true;
        spdlog::info("[PartyDialogue] Turn {}: leader took back the vote for topic {}", m_snapshot.TurnSeq, aTopicIndex);
        return false;
    }

    m_topicVotes[cLocalId] = aTopicIndex;
    RefreshVoteListsLocked();
    m_dirty = true;

    // The last vote: the pick shows in gold first, then Update plays it.
    if (HasEveryoneVotedLocked(m_snapshot.TopicVoters))
    {
        m_leaderHoldsTopic = false;
        ++m_stats.TopicsPlayed;
        RecordVoteTimeLocked();
        SettlePickLocked(PickTopicLocked(), true, true);
        CloseTurnLocked();
        return false;
    }

    m_leaderHoldsTopic = true;
    m_allowClick = true;
    spdlog::info(
        "[PartyDialogue] Turn {}: leader picked topic {}, waiting for {} more", m_snapshot.TurnSeq, aTopicIndex, m_snapshot.Participants.size() - m_snapshot.TopicVoters.size());
    return false;
}

void PartyDialogueLeader::OnVoteClick(const uint32_t aTopicIndex) noexcept
{
    uint32_t playIndex = aTopicIndex;
    if (OnTopicClicked(aTopicIndex, playIndex))
        GameDialogueMenu::PlayTopic(playIndex);
}

bool PartyDialogueLeader::OnSkip() noexcept
{
    std::scoped_lock lock(m_mutex);
    if (!m_active || !m_snapshot.InConversation)
        return true;

    HookTimer timer(m_stats);

    const uint32_t cLocalId = m_transport.GetLocalPlayerId();

    // A click while the pick or the skip is held changes nothing: the line plays once everyone has picked or asked to
    // skip. The leader never goes ahead alone (the playtest's double clicks forced picks nobody meant).
    if (m_leaderHoldsTopic || m_leaderHoldsSkip || m_pendingAction.Type == LeaderAction::kPlayTopic)
    {
        m_allowClick = true;
        spdlog::info("[PartyDialogue] Turn {}, line {}: leader clicked while waiting for the others, ignored", m_snapshot.TurnSeq, m_snapshot.LineSeq);
        return false;
    }

    if (m_snapshot.Participants.size() <= 1)
        return true;

    m_skipVotes.insert(cLocalId);
    RefreshVoteListsLocked();
    m_dirty = true;

    if (HasEveryoneVotedLocked(m_snapshot.SkipVoters))
    {
        ++m_stats.SkipsPlayed;
        spdlog::info("[PartyDialogue] Line {}: leader asked to skip, everyone has", m_snapshot.LineSeq);
        return true;
    }

    m_leaderHoldsSkip = true;
    m_allowClick = true;
    spdlog::info("[PartyDialogue] Line {}: leader asked to skip, waiting for {} more", m_snapshot.LineSeq, m_snapshot.Participants.size() - m_snapshot.SkipVoters.size());
    return false;
}

void PartyDialogueLeader::OnVote(const NotifyDialogueVote& acMessage) noexcept
{
    std::scoped_lock lock(m_mutex);
    if (!m_active)
        return;

    if (acMessage.VoteKind == DialogueVoteRequest::kSpeechcraft)
    {
        m_speechcraft[acMessage.PlayerId] = acMessage.Value;
        return;
    }

    // Only the players taking part have a say in the conversation, or a name on its options.
    if (acMessage.VoteKind != DialogueVoteRequest::kStartConversation && !Contains(m_snapshot.Participants, acMessage.PlayerId))
        return;

    if (acMessage.VoteKind == DialogueVoteRequest::kIdle)
    {
        if (!m_snapshot.InConversation)
            return;
        SetIdleLocked(acMessage.PlayerId, acMessage.Value != 0);
        return;
    }

    if (acMessage.VoteKind == DialogueVoteRequest::kHover)
    {
        if (!m_snapshot.InConversation || acMessage.Seq != m_snapshot.TurnSeq)
            return;
        SetHoverLocked(acMessage.PlayerId, acMessage.Value);
        return;
    }

    ++m_stats.VotesReceived;
    const String cName = GetPlayerName(m_world, acMessage.PlayerId, m_transport.GetLocalPlayerId());

    switch (acMessage.VoteKind)
    {
    case DialogueVoteRequest::kTopic:
    {
        const DialogueTopic* pTopic = FindTopicLocked(acMessage.Value);
        if (!m_snapshot.InConversation || acMessage.Seq != m_snapshot.TurnSeq || m_turnClosed || !pTopic)
        {
            ++m_stats.StaleVotes;
            spdlog::info(
                "[PartyDialogue] Dropped {}'s pick of topic {} for turn {}, the turn is {}{}", cName, acMessage.Value, acMessage.Seq, m_snapshot.TurnSeq,
                m_turnClosed ? " (already played)" : "");
            return;
        }
        // A single option: the first click plays it, whoever it's from.
        if (m_snapshot.Topics.size() == 1 && m_pendingAction.Type == LeaderAction::kNone)
        {
            ++m_stats.TopicsPlayed;
            CloseTurnLocked();
            SettlePickLocked(acMessage.Value, false, true);
            spdlog::info("[PartyDialogue] Turn {}: {} picked the only topic, playing it", m_snapshot.TurnSeq, cName);
            return;
        }
        // A confirmed vote is taken back by clicking it again, and only then can another option be picked.
        if (const auto cIt = m_topicVotes.find(acMessage.PlayerId); cIt != m_topicVotes.end())
        {
            if (cIt->second != acMessage.Value)
            {
                spdlog::info("[PartyDialogue] Turn {}: {} clicked topic {} with a vote on {}, ignored", m_snapshot.TurnSeq, cName, acMessage.Value, cIt->second);
                return;
            }
            m_topicVotes.erase(cIt);
            spdlog::info("[PartyDialogue] Turn {}: {} took back the vote for topic {}", m_snapshot.TurnSeq, cName, acMessage.Value);
            break;
        }
        m_topicVotes[acMessage.PlayerId] = acMessage.Value;
        spdlog::info("[PartyDialogue] Turn {}: {} picked topic {}", m_snapshot.TurnSeq, cName, acMessage.Value);
        break;
    }
    case DialogueVoteRequest::kSkip:
        // A skip of a line that already ended would wait in the topic list.
        if (!m_snapshot.InConversation || acMessage.Seq != m_snapshot.LineSeq || !m_snapshot.IsLineUp())
        {
            ++m_stats.StaleVotes;
            spdlog::info("[PartyDialogue] Dropped {}'s skip of line {}, the line is {}", cName, acMessage.Seq, m_snapshot.LineSeq);
            return;
        }
        if (!m_skipVotes.insert(acMessage.PlayerId).second)
            return;
        spdlog::info("[PartyDialogue] Line {}: {} asked to skip", m_snapshot.LineSeq, cName);
        break;
    case DialogueVoteRequest::kStartConversation:
    {
        const auto cEntity = Utils::FindEntityByServerId(acMessage.Value);
        const auto* pFormId = cEntity ? m_world.try_get<FormIdComponent>(*cEntity) : nullptr;
        if (!pFormId)
        {
            spdlog::info("[PartyDialogue] {} asked for a conversation with server id {:X}, which isn't loaded here", cName, acMessage.Value);
            return;
        }
        m_pendingStart = StartRequest{pFormId->Id, acMessage.PlayerId};
        return;
    }
    default: return;
    }

    RefreshVoteListsLocked();
    m_dirty = true;
}

void PartyDialogueLeader::OnHover(const int32_t aTopicIndex) noexcept
{
    std::scoped_lock lock(m_mutex);
    if (!m_active || !m_snapshot.InConversation)
        return;

    SetHoverLocked(m_transport.GetLocalPlayerId(), aTopicIndex < 0 ? UINT32_MAX : static_cast<uint32_t>(aTopicIndex));
}

void PartyDialogueLeader::OnIdle(const bool aIdle) noexcept
{
    std::scoped_lock lock(m_mutex);
    if (!m_active || !m_snapshot.InConversation)
        return;

    SetIdleLocked(m_transport.GetLocalPlayerId(), aIdle);
}

void PartyDialogueLeader::SetHoverLocked(const uint32_t aPlayerId, const uint32_t aTopicIndex) noexcept
{
    // Nothing left to choose until the next list, which starts without hovers.
    if (m_turnClosed)
        return;

    const auto cIt = m_hovers.find(aPlayerId);
    if ((cIt != m_hovers.end() ? cIt->second : UINT32_MAX) == aTopicIndex)
        return;

    if (aTopicIndex == UINT32_MAX)
        m_hovers.erase(cIt);
    else
        m_hovers[aPlayerId] = aTopicIndex;
    RefreshVoteListsLocked();
    m_dirty = true;
}

void PartyDialogueLeader::SetIdleLocked(const uint32_t aPlayerId, const bool aIdle) noexcept
{
    if (Contains(m_snapshot.IdlePlayers, aPlayerId) == aIdle)
        return;

    if (aIdle)
        m_idlePlayers.insert(aPlayerId);
    else
        m_idlePlayers.erase(aPlayerId);
    RefreshVoteListsLocked();
    m_dirty = true;
}

void PartyDialogueLeader::Update(const double aDelta) noexcept
{
    std::optional<StartRequest> start;
    {
        std::scoped_lock lock(m_mutex);
        start = std::exchange(m_pendingStart, std::nullopt);
    }
    if (start)
        HandleStartRequest(*start);

    const Actor* pSpeaker = GameDialogueMenu::IsOpen() ? FindConversationSpeaker() : nullptr;

    // A shopkeeper or a player: the leader's conversation stays the leader's own.
    if (DialogueService::IsPrivateConversation(pSpeaker))
    {
        if (m_vendorFormId != pSpeaker->formID)
        {
            m_vendorFormId = pSpeaker->formID;
            spdlog::info("[PartyDialogue] Leader is talking to {:X}, a vendor or a player: not shared with the party", pSpeaker->formID);
        }
        pSpeaker = nullptr;
    }
    else if (m_vendorFormId != 0)
    {
        m_vendorFormId = 0;
        // The menu calls of the shopkeeper's conversation were taken down as any; they mustn't open the next one. With
        // someone else speaking already, theirs have replaced them.
        std::scoped_lock lock(m_mutex);
        if (!pSpeaker && !m_snapshot.InConversation)
            ClearConversationLocked();
    }

    bool inConversation;
    {
        std::scoped_lock lock(m_mutex);
        inConversation = m_snapshot.InConversation;
    }

    // A shop, gift or training menu the conversation opened: whether the UI keeps the dialogue menu open under it isn't
    // checked, so the conversation goes on meanwhile. The overlay is set up again if the menu comes back.
    if (!pSpeaker && inConversation && IsConversationSubMenuOpen())
    {
        m_overlay.Update(nullptr, aDelta);
        return;
    }

    if (!pSpeaker)
    {
        if (inConversation)
            EndConversation();

        bool refreshNearby;
        {
            std::scoped_lock lock(m_mutex);
            m_participantsCooldown -= aDelta;
            refreshNearby = m_participantsCooldown <= 0.0;
            if (refreshNearby)
                m_participantsCooldown = kParticipantsInterval;
        }

        if (refreshNearby)
        {
            Vector<uint32_t> nearby = FindPlayersInRange(PlayerCharacter::Get());
            std::scoped_lock lock(m_mutex);
            m_nearbyPlayers = std::move(nearby);
        }
        return;
    }

    const size_t cPartySize = m_world.GetPartyService().GetPartyMembers().size();
    bool refreshParticipants;
    {
        std::scoped_lock lock(m_mutex);
        if (!m_snapshot.InConversation || m_speakerFormId != pSpeaker->formID)
        {
            // The game can go straight from one NPC to the next (1405ef4c0 ends the old talk itself): what was asked for
            // in the last talk isn't for this one.
            m_topicVotes.clear();
            m_skipVotes.clear();
            m_hovers.clear();
            m_pendingAction = {};
            m_leaderHoldsTopic = false;
            m_leaderHoldsSkip = false;
            m_snapshot.PickShown = false;
            m_snapshot.InConversation = true;
            m_snapshot.Participants.clear();
            m_speakerFormId = pSpeaker->formID;
            m_snapshot.SpeakerId = FindServerId(m_world, pSpeaker->formID).value_or(0);
            m_partySize = cPartySize;
            m_participantsCooldown = 0.0;
            m_conversationStartedAt = Clock::now();
            m_statsAtStart = m_stats;
            m_dirty = true;
            spdlog::info("[PartyDialogue] Leader conversation with {:X} (server id {:X}) started", m_speakerFormId, m_snapshot.SpeakerId);
        }

        // Members out of range get the snapshots too: they can't talk to the leader's partner meanwhile. Someone who joins
        // the party now needs one.
        if (cPartySize > m_partySize)
            m_dirty = true;
        m_partySize = cPartySize;

        m_participantsCooldown -= aDelta;
        refreshParticipants = m_participantsCooldown <= 0.0;
    }

    if (refreshParticipants)
        UpdateParticipants(pSpeaker);

    LeaderAction action{};
    bool allowClick;
    std::optional<DialogueSnapshotRequest> request;
    {
        std::scoped_lock lock(m_mutex);
        if (m_pendingAction.Type == LeaderAction::kNone)
            m_pendingAction = CheckVotesLocked();
        if (m_pendingAction.Type != LeaderAction::kNone)
            m_actionDelay -= aDelta;
        if (m_pendingAction.Type != LeaderAction::kNone && m_actionDelay <= 0.0)
        {
            action = std::exchange(m_pendingAction, {});
            m_actionDelay = 0.0;
            // The gold goes and the menus play the pick, with the same snapshot.
            if (action.Type == LeaderAction::kPlayTopic && m_snapshot.PickShown)
            {
                m_snapshot.PickShown = false;
                m_dirty = true;
            }
        }
        allowClick = std::exchange(m_allowClick, false);
        if (m_dirty || !m_notices.empty())
        {
            m_dirty = false;
            request.emplace();
            request->Snapshot = m_snapshot;
            request->Snapshot.Notices.swap(m_notices);
            ++m_stats.SnapshotsSent;
        }
    }

    IMenu* pMenu = GameDialogueMenu::Get();
    void* pMovie = pMenu ? pMenu->uiMovie : nullptr;

    // Outside the lock: the game calls the hooks back from these.
    switch (action.Type)
    {
    case LeaderAction::kPlayTopic:
        spdlog::info("[PartyDialogue] Playing topic {}", action.TopicIndex);
        m_overlay.Play(pMovie, action.TopicIndex);
        if (!GameDialogueMenu::PlayTopic(action.TopicIndex))
            spdlog::warn("[PartyDialogue] Couldn't play topic {}: the dialogue menu is gone", action.TopicIndex);
        break;
    case LeaderAction::kSkip:
        spdlog::info("[PartyDialogue] Skipping the line, everyone asked");
        GameDialogueMenu::PlaySkip();
        break;
    default: break;
    }

    if (allowClick)
        GameDialogueMenu::AllowClick();

    // The overlay goes in once others take part; it then stays for the menu's life.
    const uint32_t cLocalId = m_transport.GetLocalPlayerId();
    if (request && (request->Snapshot.Participants.size() > 1 || m_overlay.HasState()))
        m_overlay.SetState(PartyDialogueOverlay::MakeState(m_world, request->Snapshot, cLocalId, cLocalId));
    m_overlay.Update(pMovie, aDelta);

    if (request)
    {
        // The same lines the members get with this snapshot.
        PostToChat(m_world, request->Snapshot.Notices);

        spdlog::debug(
            "[PartyDialogue] Sending snapshot: turn {}, line {}, {} topics, players [{}]", request->Snapshot.TurnSeq, request->Snapshot.LineSeq, request->Snapshot.Topics.size(),
            JoinIds(request->Snapshot.Participants));
        m_transport.Send(*request);
    }
}

Vector<uint32_t> PartyDialogueLeader::FindPlayersInRange(const Actor* apCenter) const noexcept
{
    const uint32_t cLocalId = m_transport.GetLocalPlayerId();
    const auto& cMembers = m_world.GetPartyService().GetPartyMembers();

    Vector<uint32_t> inRange{cLocalId};
    const auto view = m_world.view<PlayerComponent, FormIdComponent>();
    for (const auto entity : view)
    {
        const uint32_t cPlayerId = view.get<PlayerComponent>(entity).Id;
        if (cPlayerId == cLocalId || !Contains(cMembers, cPlayerId))
            continue;

        const auto* pPlayer = Cast<Actor>(TESForm::GetById(view.get<FormIdComponent>(entity).Id));
        if (IsInRange(apCenter, pPlayer))
            inRange.push_back(cPlayerId);
    }

    return inRange;
}

void PartyDialogueLeader::UpdateParticipants(const Actor* apSpeaker) noexcept
{
    const uint32_t cLocalId = m_transport.GetLocalPlayerId();
    const Vector<uint32_t> inRange = FindPlayersInRange(apSpeaker);
    const uint32_t cSpeakerId = FindServerId(m_world, apSpeaker->formID).value_or(0);
    const auto& cMembers = m_world.GetPartyService().GetPartyMembers();

    std::scoped_lock lock(m_mutex);
    m_participantsCooldown = kParticipantsInterval;

    // The NPC may only have got a server id since the conversation started.
    if (cSpeakerId != m_snapshot.SpeakerId)
    {
        m_snapshot.SpeakerId = cSpeakerId;
        m_dirty = true;
    }

    // Players who come in range join; nobody drops out until the conversation ends, unless they leave the party.
    Vector<uint32_t> participants = inRange;
    for (const uint32_t cId : m_snapshot.Participants)
    {
        if (cId != cLocalId && Contains(cMembers, cId) && !Contains(participants, cId))
            participants.push_back(cId);
    }
    std::sort(participants.begin(), participants.end());

    if (participants == m_snapshot.Participants)
        return;

    spdlog::info("[PartyDialogue] {} players take part now (were {})", participants.size(), m_snapshot.Participants.size());
    // What someone who left the party asked for goes with them.
    for (const uint32_t cId : m_snapshot.Participants)
    {
        if (Contains(participants, cId))
            continue;
        m_topicVotes.erase(cId);
        m_skipVotes.erase(cId);
        m_hovers.erase(cId);
        m_idlePlayers.erase(cId);
    }
    m_snapshot.Participants = std::move(participants);
    RefreshVoteListsLocked();
    m_dirty = true;
}

void PartyDialogueLeader::EndConversation() noexcept
{
    DialogueSnapshotRequest request{};
    {
        std::scoped_lock lock(m_mutex);

        const Stats& cNow = m_stats;
        const Stats& cStart = m_statsAtStart;
        spdlog::info(
            "[PartyDialogue] Leader conversation with {:X} ended after {} ms: {} topics played ({} split), {} lines skipped, {} votes received ({} stale), {} snapshots sent, "
            "longest vote this session {} ms",
            m_speakerFormId, ElapsedMs(m_conversationStartedAt), cNow.TopicsPlayed - cStart.TopicsPlayed, cNow.SplitPicks - cStart.SplitPicks,
            cNow.SkipsPlayed - cStart.SkipsPlayed, cNow.VotesReceived - cStart.VotesReceived, cNow.StaleVotes - cStart.StaleVotes, cNow.SnapshotsSent - cStart.SnapshotsSent,
            cNow.LongestVoteMs);

        ClearConversationLocked();
        request.Snapshot = m_snapshot;
        ++m_stats.SnapshotsSent;
    }

    m_overlay.Reset();

    m_transport.Send(request);
}

void PartyDialogueLeader::ClearConversationLocked() noexcept
{
    // The sequence numbers keep counting, so a late vote can't match the next conversation.
    const uint32_t cTurnSeq = m_snapshot.TurnSeq;
    const uint32_t cLineSeq = m_snapshot.LineSeq;
    const uint32_t cPickSeq = m_snapshot.PickSeq;
    m_snapshot = {};
    m_snapshot.TurnSeq = cTurnSeq;
    m_snapshot.LineSeq = cLineSeq;
    m_snapshot.PickSeq = cPickSeq;

    m_topicVotes.clear();
    m_skipVotes.clear();
    m_hovers.clear();
    m_idlePlayers.clear();
    m_actionDelay = 0.0;
    m_notices.clear();
    m_leaderHoldsTopic = false;
    m_leaderHoldsSkip = false;
    m_turnClosed = false;
    m_allowClick = false;
    m_pendingAction = {};
    m_speakerFormId = 0;
    m_dirty = false;
}

void PartyDialogueLeader::HandleStartRequest(const StartRequest& acRequest) noexcept
{
    auto* pNpc = Cast<Actor>(TESForm::GetById(acRequest.FormId));
    PlayerCharacter* pPlayer = PlayerCharacter::Get();
    if (!pNpc || !pPlayer)
        return;

    const String cName = GetPlayerName(m_world, acRequest.PlayerId, m_transport.GetLocalPlayerId());
    const char* pNpcName = GetName(pNpc);

    const char* pReason = nullptr;
    if (GameDialogueMenu::IsOpen())
        pReason = "already in a conversation";
    else if (IsLocalPlayerBusy())
        pReason = "busy in a menu";
    else if (!IsInRange(pNpc, pPlayer))
        pReason = "too far away";
    // Activating them would loot the body or pickpocket them instead (TESNPC::Activate, 1403c05c0).
    else if (pNpc->IsDead())
        pReason = "looking at a body";
    else if (IsInSneak(pPlayer))
        pReason = "sneaking";

    if (pReason)
    {
        spdlog::info("[PartyDialogue] {} asked for a conversation with {:X}; not opened, the leader is {}", cName, acRequest.FormId, pReason);
        PostToChat(m_world, {String(fmt::format("{} wants you to talk to {}.", cName, pNpcName).c_str())});
        return;
    }

    spdlog::info("[PartyDialogue] Opening the conversation with {:X} {} asked for", acRequest.FormId, cName);
    {
        std::scoped_lock lock(m_mutex);
        ++m_stats.ConversationsMovedToLeader;
    }
    // As if the leader talked to them: TESNPC::Activate starts the conversation for the player activator.
    pNpc->Activate(pPlayer, 0, nullptr, 1, 0);
}

PartyDialogueLeader::LeaderAction PartyDialogueLeader::CheckVotesLocked() noexcept
{
    if (m_leaderHoldsTopic && HasEveryoneVotedLocked(m_snapshot.TopicVoters))
    {
        m_leaderHoldsTopic = false;
        ++m_stats.TopicsPlayed;
        RecordVoteTimeLocked();
        SettlePickLocked(PickTopicLocked(), true, true);
        CloseTurnLocked();
        return m_pendingAction;
    }

    if (m_leaderHoldsSkip && HasEveryoneVotedLocked(m_snapshot.SkipVoters))
    {
        m_leaderHoldsSkip = false;
        ++m_stats.SkipsPlayed;
        return {LeaderAction::kSkip};
    }

    return {};
}

uint32_t PartyDialogueLeader::PickTopicLocked() noexcept
{
    // Votes of the players taking part, per topic, in the order the menu lists the topics.
    Vector<std::pair<uint32_t, uint32_t>> tally;
    uint32_t total = 0;
    for (const auto& cTopic : m_snapshot.Topics)
    {
        uint32_t votes = 0;
        for (const auto& [cPlayerId, cIndex] : m_topicVotes)
        {
            if (cIndex == cTopic.Index && Contains(m_snapshot.Participants, cPlayerId))
                ++votes;
        }
        if (votes)
        {
            tally.emplace_back(cTopic.Index, votes);
            total += votes;
        }
    }

    if (tally.empty())
    {
        // Can't happen while the leader's own pick is in, but play something sensible rather than nothing.
        const auto cIt = m_topicVotes.find(m_transport.GetLocalPlayerId());
        return cIt != m_topicVotes.end() ? cIt->second : (m_snapshot.Topics.empty() ? 0 : m_snapshot.Topics.front().Index);
    }

    if (tally.size() > 1)
        ++m_stats.SplitPicks;

    std::uniform_int_distribution<uint32_t> distribution(0, total - 1);
    uint32_t roll = distribution(m_random);
    auto picked = tally.back();
    for (const auto& cEntry : tally)
    {
        if (roll < cEntry.second)
        {
            picked = cEntry;
            break;
        }
        roll -= cEntry.second;
    }

    const auto [cIndex, cVotes] = picked;
    spdlog::info("[PartyDialogue] Turn {}: picked topic {} with {}/{} votes ({} topics had votes)", m_snapshot.TurnSeq, cIndex, cVotes, total, tally.size());

    const DialogueTopic* pTopic = FindTopicLocked(cIndex);
    const String cText = pTopic ? pTopic->Text : String("?");
    // Everyone agreeing needs no line: the line playing says it.
    if (tally.size() > 1)
        NoticeLocked(fmt::format("Split vote, the dice picked \"{}\" ({} of {} votes).", cText, cVotes, total).c_str());

    return cIndex;
}

void PartyDialogueLeader::SettlePickLocked(const uint32_t aTopicIndex, const bool aShow, const bool aPlay) noexcept
{
    ++m_snapshot.PickSeq;
    m_snapshot.PickedIndex = static_cast<int32_t>(aTopicIndex);
    m_snapshot.PickShown = aShow;
    m_dirty = true;

    if (aPlay)
    {
        m_pendingAction = {LeaderAction::kPlayTopic, aTopicIndex};
        m_actionDelay = aShow ? kPickShowSeconds : 0.0;
    }
}

bool PartyDialogueLeader::HasEveryoneVotedLocked(const Vector<uint32_t>& acVoters) const noexcept
{
    for (const uint32_t cId : m_snapshot.Participants)
    {
        if (!Contains(acVoters, cId))
            return false;
    }

    return true;
}

void PartyDialogueLeader::RecordVoteTimeLocked() noexcept
{
    if (m_listShownAt == Clock::time_point{})
        return;

    m_stats.LastVoteMs = ElapsedMs(m_listShownAt);
    m_stats.LongestVoteMs = std::max(m_stats.LongestVoteMs, m_stats.LastVoteMs);
    m_listShownAt = {};
}

void PartyDialogueLeader::RefreshVoteListsLocked() noexcept
{
    auto& snapshot = m_snapshot;

    snapshot.TopicVoters.clear();
    for (auto& topic : snapshot.Topics)
    {
        topic.Voters.clear();
        topic.Hovering.clear();
    }

    for (const auto& [cPlayerId, cIndex] : m_topicVotes)
    {
        snapshot.TopicVoters.push_back(cPlayerId);
        for (auto& topic : snapshot.Topics)
        {
            if (topic.Index == cIndex)
                topic.Voters.push_back(cPlayerId);
        }
    }

    for (const auto& [cPlayerId, cIndex] : m_hovers)
    {
        for (auto& topic : snapshot.Topics)
        {
            if (topic.Index == cIndex)
                topic.Hovering.push_back(cPlayerId);
        }
    }

    // In player order, so the tags don't swap places as the map's order changes.
    for (auto& topic : snapshot.Topics)
    {
        std::sort(topic.Voters.begin(), topic.Voters.end());
        std::sort(topic.Hovering.begin(), topic.Hovering.end());
    }

    snapshot.SkipVoters.assign(m_skipVotes.begin(), m_skipVotes.end());
    snapshot.IdlePlayers.assign(m_idlePlayers.begin(), m_idlePlayers.end());
    std::sort(snapshot.IdlePlayers.begin(), snapshot.IdlePlayers.end());

    std::sort(snapshot.TopicVoters.begin(), snapshot.TopicVoters.end());
    std::sort(snapshot.SkipVoters.begin(), snapshot.SkipVoters.end());
}

const DialogueTopic* PartyDialogueLeader::FindTopicLocked(const uint32_t aTopicIndex) const noexcept
{
    for (const auto& cTopic : m_snapshot.Topics)
    {
        if (cTopic.Index == aTopicIndex)
            return &cTopic;
    }

    return nullptr;
}

void PartyDialogueLeader::NoticeLocked(String aText) noexcept
{
    spdlog::info("[PartyDialogue] Chat: {}", aText);
    m_notices.push_back(std::move(aText));
    m_dirty = true;
}

void PartyDialogueLeader::CloseTurnLocked() noexcept
{
    m_turnClosed = true;
    // The menus take the list down as the pick plays; a player who opens the party's menu now mustn't get it.
    m_snapshot.ListShown = false;
    // Nor is a line without text still up.
    m_snapshot.VoiceReady = false;
}

void PartyDialogueLeader::AdjustSpeechCheck(double& aValue) noexcept
{
    // Only while the leader's game is in a conversation with the player, which is when dialogue conditions are
    // checked. A script reading the skill outside one gets the real value.
    const MenuTopicManager* pManager = MenuTopicManager::Get();
    if (!pManager || !pManager->menuOpen)
        return;

    // A shopkeeper's conversation is the leader's own, so is its haggling.
    if (DialogueService::IsPrivateConversation(FindConversationSpeaker()))
        return;

    std::scoped_lock lock(m_mutex);
    if (!m_active)
        return;

    HookTimer timer(m_stats);
    const uint32_t cLocalId = m_transport.GetLocalPlayerId();
    const Vector<uint32_t>& cGroup = m_snapshot.InConversation ? m_snapshot.Participants : m_nearbyPlayers;

    double total = aValue;
    uint32_t count = 1;
    for (const uint32_t cId : cGroup)
    {
        if (cId == cLocalId)
            continue;

        const auto cIt = m_speechcraft.find(cId);
        if (cIt == m_speechcraft.end())
            continue;

        total += cIt->second / 100.0;
        ++count;
    }

    if (count <= 1)
        return;

    const double cAverage = total / count;
    ++m_stats.SpeechChecksAveraged;
    if (std::abs(cAverage - m_lastAverageLogged) >= 0.01)
    {
        m_lastAverageLogged = cAverage;
        spdlog::info("[PartyDialogue] Speech checks use the party's average Speechcraft {:.2f} ({} players, leader {:.2f})", cAverage, count, aValue);
    }

    aValue = cAverage;
}

void PartyDialogueLeader::LogState() const noexcept
{
    std::scoped_lock lock(m_mutex);
    spdlog::info(
        "[PartyDialogue] Leader holds topic {}, holds skip {}, turn closed {}, speaker form {:X}, vendor form {:X}", m_leaderHoldsTopic, m_leaderHoldsSkip, m_turnClosed,
        m_speakerFormId, m_vendorFormId);
    for (const auto& [cId, cValue] : m_speechcraft)
        spdlog::info("[PartyDialogue]   player {} Speechcraft {:.2f}", cId, cValue / 100.0);
}
