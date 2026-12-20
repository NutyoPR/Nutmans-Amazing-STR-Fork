#include <Services/PartyDialogueService.h>
#include <Services/DialogueService.h>

#include <Services/PartyService.h>
#include <Services/TransportService.h>

#include <Events/UpdateEvent.h>
#include <Events/DisconnectedEvent.h>
#include <Events/PartyLeftEvent.h>

#include <Messages/DialogueSnapshotRequest.h>
#include <Messages/NotifyDialogueSnapshot.h>
#include <Messages/DialogueVoteRequest.h>
#include <Messages/NotifyDialogueVote.h>

#include <Actor.h>
#include <PlayerCharacter.h>
#include <Forms/ActorValueInfo.h>
#include <Forms/TESQuest.h>
#include <Forms/TESObjectCELL.h>
#include <Games/Misc/MenuTopicManager.h>
#include <Interface/IMenu.h>
#include <Interface/Menus/DialogueMenu.h>
#include <Interface/Menus/PartyDialogueMenu.h>
#include <Interface/UI.h>
#include <Forms/TESTopicInfo.h>
#include <Games/TES.h>
#include <World.h>

#include <cstdlib>
#include <filesystem>
#include <fstream>

namespace
{
constexpr double kParticipantsInterval = 0.5;
constexpr double kSpeechcraftInterval = 1.0;
// How often the profile line is logged, when there was anything to profile.
constexpr double kProfileInterval = 60.0;
// Room to serialize a snapshot in to measure it.
constexpr size_t kMeasureBufferSize = 1 << 16;
// Quests of type None with at least this many stages are story quests, see IsStoryQuest.
constexpr uint32_t kStoryStageCount = 5;
constexpr double kBusyInterval = 0.5;
// How long the leader's game gets to open a conversation a member asked for before the member is told it didn't.
constexpr uint64_t kMoveRequestTimeoutMs = 3000;

// How long the UI gets to open or take down the menu before we ask again or force it.
constexpr double kMirrorRequestTimeout = 2.0;
// How long a member who stepped out of the party menu (Tab) has before it opens again.
constexpr auto kStepOutGrace = std::chrono::seconds(5);

// How long a vote's pick shows in gold on every menu before it plays.
constexpr double kPickShowSeconds = 0.6;
// The party overlay, GameFiles/Skyrim/Interface/STR_PartyDialogue.swf (source in Tools/PartyDialogueOverlay), loaded into
// the dialogue menu's movie (DialogueMenu.swf, the game's own or the party menu's) as a clip of DialogueMenu_mc.
constexpr const char* kOverlayName = "STR_Party";
constexpr const char* kOverlayFile = "STR_PartyDialogue.swf";
constexpr double kOverlayDepth = 20000.0;
constexpr const char* kOverlayCreate = "_root.DialogueMenu_mc.createEmptyMovieClip";
constexpr const char* kOverlayLoad = "_root.DialogueMenu_mc.STR_Party.loadMovie";
constexpr const char* kOverlayUpdate = "_root.DialogueMenu_mc.STR_Party.STR_Update";
constexpr const char* kOverlayPlay = "_root.DialogueMenu_mc.STR_Party.STR_Play";
// The load is asynchronous: until the overlay answers, it's loaded again this often, this many times.
constexpr double kOverlayRetrySeconds = 2.0;
constexpr uint32_t kOverlayMaxLoads = 5;
// Lists of the dialogue lines that move a quest along, one "<plugin> <form ID within it>" per line (EnderalAllTogether
// ships Enderal's, made by its tools/quest_lines.py).
constexpr const char* kQuestLinesFolder = "Data/SkyrimTogetherReborn/QuestLines";

// Menus of the member's own that keep them out of the leader's conversation while open. All of them are in the
// game's string table under these names.
constexpr const char* kBusyMenus[] = {"Dialogue Menu",    "BarterMenu", "GiftMenu",     "Training Menu", "ContainerMenu", "InventoryMenu", "MagicMenu",
                                      "Lockpicking Menu", "Book Menu",  "Journal Menu", "MapMenu",       "Console",       "Loading Menu",  "Sleep/Wait Menu",
                                      "Crafting Menu",    "TweenMenu",  "StatsMenu",    "FavoritesMenu", "LevelUp Menu",  "RaceSex Menu",  "MessageBoxMenu"};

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

const char* GetName(const Actor* apActor) noexcept
{
    const char* pName = apActor && apActor->baseForm ? apActor->baseForm->GetName() : nullptr;
    return pName && *pName ? pName : "them";
}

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

bool Contains(const Vector<uint32_t>& acIds, const uint32_t acId) noexcept
{
    return std::find(acIds.begin(), acIds.end(), acId) != acIds.end();
}

uint64_t ElapsedMs(const std::chrono::steady_clock::time_point acSince) noexcept
{
    return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - acSince).count());
}

uint64_t ElapsedUs(const std::chrono::steady_clock::time_point acSince) noexcept
{
    return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - acSince).count());
}

uint64_t Average(const uint64_t acTotal, const uint64_t acCount) noexcept
{
    return acCount ? acTotal / acCount : 0;
}

String JoinIds(const Vector<uint32_t>& acIds) noexcept
{
    String text;
    for (const uint32_t cId : acIds)
    {
        if (!text.empty())
            text += ",";
        text += std::to_string(cId).c_str();
    }
    return text;
}

// The NPC the local player is talking to, see DialogueService::FindOwnConversationPartner.
const Actor* FindConversationSpeaker() noexcept
{
    const MenuTopicManager* pManager = MenuTopicManager::Get();
    if (!pManager || !pManager->menuOpen || !pManager->speaker)
        return nullptr;

    return Cast<Actor>(TESObjectREFR::GetByHandle(pManager->speaker.handle.iBits));
}

std::optional<uint32_t> FindServerId(World& aWorld, const uint32_t acFormId) noexcept
{
    const auto view = aWorld.view<FormIdComponent>();
    for (const auto entity : view)
    {
        if (view.get<FormIdComponent>(entity).Id == acFormId)
            return Utils::GetServerId(entity);
    }

    return std::nullopt;
}

// Outdoors cells are 4096-unit squares, so a player next to the NPC can be in the next cell: the worldspace is what
// has to match. Indoors one cell can hold several floors, so the height is limited as well.
bool IsInRange(const Actor* apSpeaker, const Actor* apPlayer) noexcept
{
    if (!apSpeaker || !apPlayer)
        return false;

    TESObjectCELL* pSpeakerCell = apSpeaker->GetParentCellEx();
    TESObjectCELL* pPlayerCell = apPlayer->GetParentCellEx();
    if (!pSpeakerCell || !pPlayerCell)
        return false;

    const bool cSpeakerInterior = pSpeakerCell->cellFlags & 1;
    const bool cPlayerInterior = pPlayerCell->cellFlags & 1;
    if (cSpeakerInterior != cPlayerInterior)
        return false;

    const float cDeltaX = apSpeaker->position.x - apPlayer->position.x;
    const float cDeltaY = apSpeaker->position.y - apPlayer->position.y;
    const float cDeltaZ = apSpeaker->position.z - apPlayer->position.z;

    if (cSpeakerInterior)
    {
        if (pSpeakerCell != pPlayerCell || std::abs(cDeltaZ) > PartyDialogueService::kInteriorHeightLimit)
            return false;
    }
    else if (apSpeaker->GetWorldSpace() != apPlayer->GetWorldSpace())
    {
        return false;
    }

    return cDeltaX * cDeltaX + cDeltaY * cDeltaY + cDeltaZ * cDeltaZ <= PartyDialogueService::kRange * PartyDialogueService::kRange;
}

String GetPlayerName(World& aWorld, const uint32_t acPlayerId, const uint32_t acLocalId) noexcept
{
    if (const String* pName = aWorld.GetPartyService().GetKnownName(acPlayerId))
        return *pName;

    // The player list leaves out the local player; the server knows them by their character's name.
    if (acPlayerId == acLocalId)
    {
        if (const PlayerCharacter* pPlayer = PlayerCharacter::Get(); pPlayer && pPlayer->baseForm)
        {
            const char* pName = pPlayer->baseForm->GetName();
            if (pName && *pName)
                return pName;
        }
    }

    return fmt::format("Player {}", acPlayerId).c_str();
}

// Same options in the same order, whatever the votes on them.
bool IsSameTopicList(const Vector<DialogueTopic>& acLhs, const Vector<DialogueTopic>& acRhs) noexcept
{
    if (acLhs.size() != acRhs.size())
        return false;

    for (size_t i = 0; i < acLhs.size(); ++i)
    {
        const auto& cLhs = acLhs[i];
        const auto& cRhs = acRhs[i];
        if (cLhs.Text != cRhs.Text || cLhs.Index != cRhs.Index || cLhs.IsNew != cRhs.IsNew)
            return false;
    }

    return true;
}

// Vendors and players are left out of the party's conversations, see PartyDialogueService.
bool IsPrivate(const Actor* apActor) noexcept
{
    return DialogueService::IsPrivateConversation(apActor);
}

// The sneak pose, from the behavior graph as NameTagService reads it. Activating an NPC while sneaking pickpockets them.
bool IsInSneak(Actor* apActor) noexcept
{
    static BSFixedString s_isInSneak("iIsInSneak");
    uint32_t isInSneak = 0;
    return apActor->animationGraphHolder.GetVariableInt(&s_isInSneak, &isInSneak) && isInSneak != 0;
}
} // namespace

PartyDialogueService::PartyDialogueService(World& aWorld, entt::dispatcher& aDispatcher, TransportService& aTransport) noexcept
    : m_world(aWorld)
    , m_transport(aTransport)
{
    m_updateConnection = aDispatcher.sink<UpdateEvent>().connect<&PartyDialogueService::OnUpdate>(this);
    m_disconnectedConnection = aDispatcher.sink<DisconnectedEvent>().connect<&PartyDialogueService::OnDisconnected>(this);
    m_partyLeftConnection = aDispatcher.sink<PartyLeftEvent>().connect<&PartyDialogueService::OnPartyLeft>(this);
    m_snapshotConnection = aDispatcher.sink<NotifyDialogueSnapshot>().connect<&PartyDialogueService::OnNotifyDialogueSnapshot>(this);
    m_voteConnection = aDispatcher.sink<NotifyDialogueVote>().connect<&PartyDialogueService::OnNotifyDialogueVote>(this);
}

PartyDialogueService::Stats PartyDialogueService::GetStats() const noexcept
{
    std::scoped_lock lock(m_mutex);
    return m_stats;
}

DialogueSnapshot PartyDialogueService::GetSnapshot() const noexcept
{
    std::scoped_lock lock(m_mutex);
    return m_role == Role::kLeader ? m_snapshot : m_leaderSnapshot;
}

bool PartyDialogueService::IsMirrorOpen() const noexcept
{
    return PartyDialogueMenu::Get() != nullptr;
}

bool PartyDialogueService::IsSharingConversation() const noexcept
{
    std::scoped_lock lock(m_mutex);
    return m_role == Role::kLeader && m_snapshot.InConversation && m_snapshot.Participants.size() > 1;
}

// ---------------------------------------------------------------------------------------------------------------------
// Leader
// ---------------------------------------------------------------------------------------------------------------------

void PartyDialogueService::OnDialogueMenuCall(const char* apMethod, const GFxValue* apArgs, const uint32_t aCount) noexcept
{
    std::scoped_lock lock(m_mutex);
    if (!apMethod || m_role == Role::kNone)
        return;

    HookTimer timer(m_stats);
    spdlog::debug("[PartyDialogue] Movie call {} ({} args)", apMethod, aCount);

    // A member's own conversation: its topics are checked on the next update.
    if (m_role == Role::kMember)
    {
        if (std::strcmp(apMethod, GameDialogueMenu::kPopulateDialogueList) == 0)
            m_checkLocalConversation = true;
        return;
    }

    if (m_role != Role::kLeader)
        return;

    ++m_stats.MovieCallsCaptured;
    auto& snapshot = m_snapshot;

    if (std::strcmp(apMethod, GameDialogueMenu::kSetSpeakerName) == 0)
    {
        snapshot.SpeakerName = aCount >= 1 ? ReadString(apArgs[0]) : String();
    }
    else if (std::strcmp(apMethod, GameDialogueMenu::kShowDialogueText) == 0)
    {
        snapshot.Line = aCount >= 1 ? ReadString(apArgs[0]) : String();
        snapshot.VoiceReady = false;
        ++snapshot.LineSeq;
        m_skipVotes.clear();
        m_leaderHoldsSkip = false;
    }
    else if (std::strcmp(apMethod, GameDialogueMenu::kHideDialogueText) == 0)
    {
        snapshot.Line.clear();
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
        if (!m_turnClosed && snapshot.TurnSeq != 0 && IsSameTopicList(topics, snapshot.Topics))
        {
            ++m_stats.RepeatedTopicLists;
            spdlog::debug("[PartyDialogue] Turn {}: the same {} topics again, votes kept", snapshot.TurnSeq, topics.size());
            return;
        }

        MarkQuestTopicsLocked(topics);
        snapshot.Topics = std::move(topics);
        snapshot.ListShown = false;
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
        if (!snapshot.ListShown)
            m_listShownAt = Clock::now();
        snapshot.ListShown = true;
        snapshot.HideExit = aCount >= 2 && ReadBool(apArgs[1]);
    }
    else if (std::strcmp(apMethod, GameDialogueMenu::kNotifyVoiceReady) == 0)
    {
        snapshot.VoiceReady = true;
    }
    else
    {
        // StartHideMenu: the end of the conversation is picked up in UpdateLeader.
        return;
    }

    RefreshVoteListsLocked();
    m_dirty = true;
}

bool PartyDialogueService::OnLeaderTopicClicked(const uint32_t aTopicIndex, uint32_t& aPlayIndex) noexcept
{
    std::scoped_lock lock(m_mutex);
    aPlayIndex = aTopicIndex;

    if (m_role != Role::kLeader || !m_snapshot.InConversation)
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
    // member's (see OnNotifyDialogueVote); two or more are voted on.
    if (m_snapshot.Participants.size() <= 1 || m_snapshot.Topics.size() == 1)
    {
        ++m_stats.TopicsPlayed;
        CloseTurnLocked();
        // The members' menus play the click too.
        if (m_snapshot.Participants.size() > 1)
            SettlePickLocked(aTopicIndex, false, false);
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

    // The last vote: the pick shows in gold first, then UpdateLeader plays it.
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

bool PartyDialogueService::OnLeaderSkip() noexcept
{
    std::scoped_lock lock(m_mutex);
    if (m_role != Role::kLeader || !m_snapshot.InConversation)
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

void PartyDialogueService::OnNotifyDialogueVote(const NotifyDialogueVote& acMessage) noexcept
{
    std::scoped_lock lock(m_mutex);
    if (m_role != Role::kLeader)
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
        if (acMessage.Value)
            m_idlePlayers.insert(acMessage.PlayerId);
        else
            m_idlePlayers.erase(acMessage.PlayerId);
        RefreshVoteListsLocked();
        m_dirty = true;
        return;
    }

    if (acMessage.VoteKind == DialogueVoteRequest::kHover)
    {
        if (!m_snapshot.InConversation || acMessage.Seq != m_snapshot.TurnSeq)
            return;
        if (acMessage.Value == UINT32_MAX)
            m_hovers.erase(acMessage.PlayerId);
        else
            m_hovers[acMessage.PlayerId] = acMessage.Value;
        RefreshVoteListsLocked();
        m_dirty = true;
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
        RefreshVoteListsLocked();
        spdlog::info("[PartyDialogue] Turn {}: {} picked topic {}", m_snapshot.TurnSeq, cName, acMessage.Value);
        break;
    }
    case DialogueVoteRequest::kSkip:
        // A skip of a line that already ended would wait in the topic list.
        if (!m_snapshot.InConversation || acMessage.Seq != m_snapshot.LineSeq || m_snapshot.Line.empty())
        {
            ++m_stats.StaleVotes;
            spdlog::info("[PartyDialogue] Dropped {}'s skip of line {}, the line is {}", cName, acMessage.Seq, m_snapshot.LineSeq);
            return;
        }
        if (!m_skipVotes.insert(acMessage.PlayerId).second)
            return;
        RefreshVoteListsLocked();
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

void PartyDialogueService::UpdateLeader(const double aDelta) noexcept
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
    if (IsPrivate(pSpeaker))
    {
        if (m_vendorFormId != pSpeaker->formID)
        {
            m_vendorFormId = pSpeaker->formID;
            spdlog::info("[PartyDialogue] Leader is talking to {:X}, a vendor or a player: not shared with the party", pSpeaker->formID);
        }
        pSpeaker = nullptr;
    }
    else if (!pSpeaker && m_vendorFormId != 0)
    {
        // The menu calls of the shopkeeper's conversation were taken down as any; they mustn't open the next one.
        m_vendorFormId = 0;
        std::scoped_lock lock(m_mutex);
        if (!m_snapshot.InConversation)
            ClearConversationLocked();
    }

    bool inConversation;
    {
        std::scoped_lock lock(m_mutex);
        inConversation = m_snapshot.InConversation;
    }

    if (!pSpeaker)
    {
        if (inConversation)
            EndLeaderConversation();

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

    bool refreshParticipants;
    {
        std::scoped_lock lock(m_mutex);
        if (!m_snapshot.InConversation || m_speakerFormId != pSpeaker->formID)
        {
            m_snapshot.InConversation = true;
            m_speakerFormId = pSpeaker->formID;
            m_snapshot.SpeakerId = FindServerId(m_world, pSpeaker->formID).value_or(0);
            m_participantsCooldown = 0.0;
            m_conversationStartedAt = Clock::now();
            m_statsAtStart = m_stats;
            m_dirty = true;
            spdlog::info("[PartyDialogue] Leader conversation with {:X} (server id {:X}) started", m_speakerFormId, m_snapshot.SpeakerId);
        }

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
        PlayOnOverlay(pMovie, action.TopicIndex);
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
    if (request && (request->Snapshot.Participants.size() > 1 || m_overlay.pMovie == pMovie))
        m_overlayWanted = BuildOverlayState(request->Snapshot, m_transport.GetLocalPlayerId());
    if (!m_overlayWanted.empty())
        PushOverlay(pMovie, aDelta);

    if (request)
    {
        // The same lines the members get with this snapshot.
        PostToChat(request->Snapshot.Notices);

        const size_t cBytes = MeasureSnapshot(request->Snapshot);
        spdlog::debug(
            "[PartyDialogue] Sending snapshot: turn {}, line {}, {} topics, players [{}], {} bytes", request->Snapshot.TurnSeq, request->Snapshot.LineSeq,
            request->Snapshot.Topics.size(), JoinIds(request->Snapshot.Participants), cBytes);
        m_transport.Send(*request);
    }
}

Vector<uint32_t> PartyDialogueService::FindPlayersInRange(const Actor* apCenter) const noexcept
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

void PartyDialogueService::UpdateParticipants(const Actor* apSpeaker) noexcept
{
    const uint32_t cLocalId = m_transport.GetLocalPlayerId();
    const Vector<uint32_t> inRange = FindPlayersInRange(apSpeaker);
    const auto& cMembers = m_world.GetPartyService().GetPartyMembers();

    std::scoped_lock lock(m_mutex);
    m_participantsCooldown = kParticipantsInterval;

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
    m_snapshot.Participants = std::move(participants);
    RefreshVoteListsLocked();
    m_dirty = true;
}

void PartyDialogueService::EndLeaderConversation() noexcept
{
    DialogueSnapshotRequest request{};
    {
        std::scoped_lock lock(m_mutex);

        const Stats& cNow = m_stats;
        const Stats& cStart = m_statsAtStart;
        spdlog::info(
            "[PartyDialogue] Leader conversation with {:X} ended after {} ms: {} topics played ({} split), {} lines skipped, {} votes received ({} stale), {} snapshots sent, "
            "longest vote {} ms",
            m_speakerFormId, ElapsedMs(m_conversationStartedAt), cNow.TopicsPlayed - cStart.TopicsPlayed, cNow.SplitPicks - cStart.SplitPicks,
            cNow.SkipsPlayed - cStart.SkipsPlayed, cNow.VotesReceived - cStart.VotesReceived, cNow.StaleVotes - cStart.StaleVotes, cNow.SnapshotsSent - cStart.SnapshotsSent,
            cNow.LongestVoteMs);

        ClearConversationLocked();
        request.Snapshot = m_snapshot;
        ++m_stats.SnapshotsSent;
    }

    // The menu and its overlay are going; the next conversation's start over.
    m_overlay = {};
    m_overlayWanted.clear();

    m_transport.Send(request);
}

void PartyDialogueService::ClearConversationLocked() noexcept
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

void PartyDialogueService::HandleStartRequest(const StartRequest& acRequest) noexcept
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
        PostToChat({String(fmt::format("{} wants you to talk to {}.", cName, pNpcName).c_str())});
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

PartyDialogueService::LeaderAction PartyDialogueService::CheckVotesLocked() noexcept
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

uint32_t PartyDialogueService::PickTopicLocked() noexcept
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

void PartyDialogueService::SettlePickLocked(const uint32_t aTopicIndex, const bool aShow, const bool aPlay) noexcept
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

bool PartyDialogueService::HasEveryoneVotedLocked(const Vector<uint32_t>& acVoters) const noexcept
{
    for (const uint32_t cId : m_snapshot.Participants)
    {
        if (!Contains(acVoters, cId))
            return false;
    }

    return true;
}

void PartyDialogueService::RecordVoteTimeLocked() noexcept
{
    if (m_listShownAt == Clock::time_point{})
        return;

    m_stats.LastVoteMs = ElapsedMs(m_listShownAt);
    m_stats.LongestVoteMs = std::max(m_stats.LongestVoteMs, m_stats.LastVoteMs);
    m_listShownAt = {};
}

void PartyDialogueService::RefreshVoteListsLocked() noexcept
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

const DialogueTopic* PartyDialogueService::FindTopicLocked(const uint32_t aTopicIndex) const noexcept
{
    for (const auto& cTopic : m_snapshot.Topics)
    {
        if (cTopic.Index == aTopicIndex)
            return &cTopic;
    }

    return nullptr;
}

void PartyDialogueService::NoticeLocked(String aText) noexcept
{
    spdlog::info("[PartyDialogue] Chat: {}", aText);
    m_notices.push_back(std::move(aText));
    m_dirty = true;
}

void PartyDialogueService::CloseTurnLocked() noexcept
{
    m_turnClosed = true;
    // The menus take the list down as the pick plays; a player who opens the party's menu now mustn't get it.
    m_snapshot.ListShown = false;
}

void PartyDialogueService::PostToChat(const Vector<String>& acLines) noexcept
{
    auto& overlay = m_world.GetOverlayService();
    for (const auto& cLine : acLines)
        overlay.SendSystemMessage(std::string(cLine.c_str(), cLine.size()));
}

// ---------------------------------------------------------------------------------------------------------------------
// Member
// ---------------------------------------------------------------------------------------------------------------------

void PartyDialogueService::OnNotifyDialogueSnapshot(const NotifyDialogueSnapshot& acMessage) noexcept
{
    const auto& partyService = m_world.GetPartyService();
    if (!partyService.IsInParty() || partyService.IsLeader() || acMessage.PlayerId != partyService.GetLeaderPlayerId())
        return;

    const auto& cSnapshot = acMessage.Snapshot;
    {
        std::scoped_lock lock(m_mutex);
        // It can arrive before OnUpdate has seen this leader; record it so that doesn't reset the state.
        m_role = Role::kMember;
        m_leaderId = acMessage.PlayerId;

        m_leaderSnapshot = cSnapshot;
        m_leaderSnapshot.Notices.clear();
        m_leaderSnapshotChanged = true;
        ++m_stats.SnapshotsReceived;
    }

    spdlog::debug(
        "[PartyDialogue] Got snapshot: {}, turn {}, line {}, {} topics, players [{}], voted [{}], skip [{}], {} chat lines", cSnapshot.InConversation ? "talking" : "not talking",
        cSnapshot.TurnSeq, cSnapshot.LineSeq, cSnapshot.Topics.size(), JoinIds(cSnapshot.Participants), JoinIds(cSnapshot.TopicVoters), JoinIds(cSnapshot.SkipVoters),
        cSnapshot.Notices.size());

    // The leader's lines about the votes, for everyone taking part.
    if (!cSnapshot.Notices.empty() && Contains(cSnapshot.Participants, m_transport.GetLocalPlayerId()))
        PostToChat(cSnapshot.Notices);
}

void PartyDialogueService::UpdateMember(const double aDelta, const bool aMirrorOpen) noexcept
{
    ReportSpeechcraft(aDelta);
    UpdateOwnConversation();

    bool checkLocal;
    {
        std::scoped_lock lock(m_mutex);
        checkLocal = std::exchange(m_checkLocalConversation, false);
    }
    if (checkLocal)
        CheckLocalConversation();

    const bool cMirrorOpen = aMirrorOpen;

    // The leader's game didn't open the conversation the player asked for (it's busy, or the leader walked off).
    if (m_moveRequestFormId != 0)
    {
        if (cMirrorOpen)
            m_moveRequestFormId = 0;
        else if (ElapsedMs(m_moveRequestedAt) >= kMoveRequestTimeoutMs)
        {
            spdlog::info("[PartyDialogue] The leader's game didn't open the conversation with {:X}", m_moveRequestFormId);
            const char* pName = GetName(Cast<Actor>(TESForm::GetById(m_moveRequestFormId)));
            PostToChat({String(fmt::format("The party leader can't talk to {} right now.", pName).c_str())});
            m_moveRequestFormId = 0;
        }
    }

    bool changed;
    DialogueSnapshot snapshot;
    {
        std::scoped_lock lock(m_mutex);
        changed = std::exchange(m_leaderSnapshotChanged, false);
        snapshot = m_leaderSnapshot;
    }

    if (changed)
        TrackVoteAck(snapshot);

    const uint32_t cLocalId = m_transport.GetLocalPlayerId();

    m_busyCooldown -= aDelta;
    if (m_busyCooldown <= 0.0)
    {
        m_busyCooldown = kBusyInterval;
        m_busy = IsLocalPlayerBusy();
    }

    const bool cListed = snapshot.InConversation && Contains(snapshot.Participants, cLocalId);

    // A step out (Tab) lasts for this conversation only.
    if (!snapshot.InConversation)
        m_stepOutUntil = {};
    const bool cSteppedOut = Clock::now() < m_stepOutUntil;

    // The player stays in the conversation until it ends. Stepping out closes the menu for a few seconds, and another
    // menu of theirs delays the party's menu until it closes.
    const bool cWantMirror = cListed && !cSteppedOut && (cMirrorOpen || !m_busy);
    m_mirrorRequestAge += aDelta;

    if (cWantMirror && !cMirrorOpen)
    {
        if (!m_mirrorRequested || m_mirrorRequestAge > kMirrorRequestTimeout)
        {
            PartyDialogueMenu::Register();
            PartyDialogueMenu::Open();
            m_mirrorRequested = true;
            m_mirrorRequestAge = 0.0;
            spdlog::info("[PartyDialogue] Opening the party dialogue menu (turn {}, line {})", snapshot.TurnSeq, snapshot.LineSeq);
        }
        return;
    }

    if (!cWantMirror && cMirrorOpen)
    {
        if (!m_closingMirror)
        {
            // Fade out as the game's menu does; the movie then calls CloseMenu and FadeDone, and FadeDone closes it.
            m_closingMirror = true;
            m_mirrorRequestAge = 0.0;
            if (auto* pMenu = PartyDialogueMenu::Get())
                pMenu->Invoke(GameDialogueMenu::kStartHideMenu);
            const char* pReason = !snapshot.InConversation ? "the conversation ended" : cSteppedOut ? "stepped out for a few seconds" : "no longer taking part";
            spdlog::info("[PartyDialogue] Closing the party dialogue menu ({})", pReason);
        }
        else if (m_mirrorRequestAge > kMirrorRequestTimeout)
        {
            PartyDialogueMenu::Close();
            m_mirrorRequestAge = 0.0;
        }
        return;
    }

    if (cMirrorOpen && !m_closingMirror && (changed || !m_mirrorPrimed))
        ApplyToMirror(!m_mirrorPrimed);

    if (cMirrorOpen && !m_closingMirror && m_mirrorPrimed)
    {
        if (const PartyDialogueMenu* pMenu = PartyDialogueMenu::Get())
            PushOverlay(pMenu->uiMovie, aDelta);
    }
}

void PartyDialogueService::ApplyToMirror(const bool aFull) noexcept
{
    PartyDialogueMenu* pMenu = PartyDialogueMenu::Get();
    if (!pMenu)
        return;

    DialogueSnapshot snapshot;
    uint32_t leaderId;
    {
        std::scoped_lock lock(m_mutex);
        snapshot = m_leaderSnapshot;
        leaderId = m_leaderId;
    }

    const DialogueSnapshot& cShown = m_shownSnapshot;

    uint32_t invokes = 0;
    const auto invoke = [pMenu, &invokes](const char* apMethod, const GFxValue* apArgs = nullptr, const uint32_t acCount = 0)
    {
        ++invokes;
        pMenu->Invoke(apMethod, apArgs, acCount);
    };
    const uint32_t cLocalId = m_transport.GetLocalPlayerId();

    // Everything is drawn as the leader's menu draws it; the votes are drawn by the overlay, see BuildOverlayState.
    if (aFull || snapshot.SpeakerName != cShown.SpeakerName)
    {
        const GFxValue cName = MakeString(snapshot.SpeakerName);
        invoke(GameDialogueMenu::kSetSpeakerName, &cName, 1);
    }

    // The party settled on an option: the menu plays it as a click would, unless the player's own click already did.
    if (!aFull && !snapshot.PickShown && snapshot.PickedIndex >= 0 && (snapshot.PickSeq != cShown.PickSeq || cShown.PickShown))
        PlayOnOverlay(pMenu->uiMovie, static_cast<uint32_t>(snapshot.PickedIndex));

    const bool cNewTurn = aFull || snapshot.TurnSeq != cShown.TurnSeq;
    if (cNewTurn || !IsSameTopicList(snapshot.Topics, cShown.Topics) || snapshot.SelectedIndex != cShown.SelectedIndex)
    {
        Vector<GFxValue> args;
        args.reserve(snapshot.Topics.size() * 3 + 1);
        for (size_t i = 0; i < snapshot.Topics.size(); ++i)
        {
            args.push_back(MakeString(snapshot.Topics[i].Text));
            args.push_back(MakeBool(snapshot.Topics[i].IsNew));
            args.push_back(MakeNumber(snapshot.Topics[i].Index));
        }
        args.push_back(MakeNumber(snapshot.SelectedIndex));
        invoke(GameDialogueMenu::kPopulateDialogueList, args.data(), static_cast<uint32_t>(args.size()));
    }

    if (snapshot.ListShown && (cNewTurn || !cShown.ListShown))
    {
        // No exit button: members don't leave the leader's conversation (Tab only steps out for a few seconds).
        const GFxValue cArgs[] = {MakeBool(true), MakeBool(true)};
        invoke(GameDialogueMenu::kShowDialogueList, cArgs, 2);
        // DialogueMenu.as takes a topic click only while bAllowProgress is set; SkipText clears it and only OnVoiceReady
        // (NotifyVoiceReady) sets it again, after ALLOW_PROGRESS_DELAY. On the leader's game the skip goes through and
        // the next line sets it. Here a skip is only a vote: when the line ended by itself and the list came, nothing set
        // it again and the list took no clicks (the 2026-12-20 playtest's softlocks, every time after a member's skip).
        invoke(GameDialogueMenu::kNotifyVoiceReady);
    }

    const bool cNewLine = aFull || snapshot.LineSeq != cShown.LineSeq;
    if (cNewLine || snapshot.Line != cShown.Line)
    {
        if (snapshot.Line.empty())
        {
            invoke(GameDialogueMenu::kHideDialogueText);
        }
        else
        {
            const GFxValue cLine = MakeString(snapshot.Line);
            invoke(GameDialogueMenu::kShowDialogueText, &cLine, 1);
        }
    }

    // Lets the player click to skip, unless they already did for this line.
    if (snapshot.VoiceReady && (cNewLine || !cShown.VoiceReady) && !Contains(snapshot.SkipVoters, cLocalId))
        invoke(GameDialogueMenu::kNotifyVoiceReady);

    {
        std::scoped_lock lock(m_mutex);
        m_stats.MirrorInvokes += invokes;
    }

    spdlog::debug("[PartyDialogue] Updated the party dialogue menu: {} (turn {}, line {})", aFull ? "full" : "changes", snapshot.TurnSeq, snapshot.LineSeq);
    m_overlayWanted = BuildOverlayState(snapshot, leaderId);
    m_shownSnapshot = std::move(snapshot);
    m_mirrorPrimed = true;
}

bool PartyDialogueService::TrackMirror() noexcept
{
    const bool cOpen = PartyDialogueMenu::Get() != nullptr;

    bool changed;
    {
        std::scoped_lock lock(m_mutex);
        changed = cOpen != m_mirrorOpen;
    }
    if (!changed)
        return cOpen;

    // The camera turns at the screen's edges and the controls narrow as in the game's own dialogue (outside the lock: it
    // calls into the game).
    PartyDialogueMenu::NotifyPlayerControls(cOpen);

    // A new menu, maybe at the old one's address: the overlay is loaded into it again, and what was sent from the
    // old one is settled.
    m_overlay = {};
    m_overlayWanted.clear();
    m_topicVoteSent.reset();
    m_skipVoteSent.reset();
    OnMirrorIdle(false);

    std::scoped_lock lock(m_mutex);
    m_mirrorOpen = cOpen;
    m_mirrorRequested = false;
    m_mirrorPrimed = false;
    m_closingMirror = false;
    m_shownSnapshot = {};
    if (cOpen)
        ++m_stats.MirrorOpens;
    spdlog::info("[PartyDialogue] Party dialogue menu {}", cOpen ? "opened" : "closed");

    return cOpen;
}

void PartyDialogueService::OnMirrorTopicClicked(const uint32_t aTopicIndex) noexcept
{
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

void PartyDialogueService::OnMirrorHover(const int32_t aTopicIndex) noexcept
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

void PartyDialogueService::OnLeaderHover(const int32_t aTopicIndex) noexcept
{
    std::scoped_lock lock(m_mutex);
    if (m_role != Role::kLeader || !m_snapshot.InConversation)
        return;

    const uint32_t cLocalId = m_transport.GetLocalPlayerId();
    if (aTopicIndex < 0)
        m_hovers.erase(cLocalId);
    else
        m_hovers[cLocalId] = static_cast<uint32_t>(aTopicIndex);
    RefreshVoteListsLocked();
    m_dirty = true;
}

String PartyDialogueService::BuildOverlayState(const DialogueSnapshot& acSnapshot, const uint32_t aLeaderId) const noexcept
{
    const uint32_t cLocalId = m_transport.GetLocalPlayerId();
    // Plain text in a one-line field, between the state's separators.
    const auto tagName = [this, cLocalId](const uint32_t acId)
    {
        String name;
        for (const char c : GetPlayerName(m_world, acId, cLocalId))
            name += c == '|' || c == '\n' || c == '\r' ? ' ' : c;
        return name;
    };
    const auto topicOf = [&acSnapshot](const uint32_t acId, const bool acVote) -> int32_t
    {
        for (const auto& cTopic : acSnapshot.Topics)
        {
            const auto& cIds = acVote ? cTopic.Voters : cTopic.Hovering;
            if (std::find(cIds.begin(), cIds.end(), acId) != cIds.end())
                return static_cast<int32_t>(cTopic.Index);
        }
        return -1;
    };

    // Voting: the list is up with two options or more, two players or more take part, and nothing is picked yet. A click
    // is then a vote, and the list stays up.
    const bool cParty = acSnapshot.Participants.size() > 1;
    const bool cVoting = cParty && acSnapshot.Topics.size() > 1 && acSnapshot.ListShown && !acSnapshot.PickShown;
    String state = fmt::format("M|{}|{}", cVoting ? 1 : 0, acSnapshot.PickShown ? acSnapshot.PickedIndex : -1).c_str();

    // Each player's name goes next to the option they confirmed (gold) or are on (white, grey when idle).
    if (cParty)
    {
        for (const uint32_t cId : acSnapshot.Participants)
        {
            const bool cIdle = std::find(acSnapshot.IdlePlayers.begin(), acSnapshot.IdlePlayers.end(), cId) != acSnapshot.IdlePlayers.end();
            state += fmt::format("\nP|{}|{}|{}|{}|{}|{}", tagName(cId), topicOf(cId, false), topicOf(cId, true), cIdle ? 1 : 0, cId == aLeaderId ? 1 : 0, cId == cLocalId ? 1 : 0)
                         .c_str();
        }

        for (const uint32_t cId : acSnapshot.SkipVoters)
            state += fmt::format("\nS|{}", tagName(cId)).c_str();
    }

    for (const auto& cTopic : acSnapshot.Topics)
    {
        if (cTopic.Quest)
            state += fmt::format("\nQ|{}", cTopic.Index).c_str();
    }

    return state;
}

void PartyDialogueService::OnOverlayReport(const GameDialogueMenu::OverlayReport& acReport, const bool aMirror) noexcept
{
    switch (acReport.Type)
    {
    case GameDialogueMenu::OverlayReport::kHover: return aMirror ? OnMirrorHover(acReport.Value) : OnLeaderHover(acReport.Value);
    case GameDialogueMenu::OverlayReport::kIdle: return aMirror ? OnMirrorIdle(acReport.Value != 0) : OnLeaderIdle(acReport.Value != 0);
    case GameDialogueMenu::OverlayReport::kLog:
        spdlog::info("[PartyDialogue] Overlay in the {}: {}", aMirror ? "party menu" : "dialogue menu", acReport.pText ? acReport.pText : "");
        return;
    default: return;
    }
}

void PartyDialogueService::OnLeaderIdle(const bool aIdle) noexcept
{
    std::scoped_lock lock(m_mutex);
    if (m_role != Role::kLeader || !m_snapshot.InConversation)
        return;

    const uint32_t cLocalId = m_transport.GetLocalPlayerId();
    if (aIdle)
        m_idlePlayers.insert(cLocalId);
    else
        m_idlePlayers.erase(cLocalId);
    RefreshVoteListsLocked();
    m_dirty = true;
}

void PartyDialogueService::OnMirrorIdle(const bool aIdle) noexcept
{
    if (aIdle == m_idleSent)
        return;

    m_idleSent = aIdle;
    DialogueVoteRequest request{};
    request.VoteKind = DialogueVoteRequest::kIdle;
    request.Value = aIdle ? 1 : 0;
    m_transport.Send(request);
}

void PartyDialogueService::LoadQuestLinesLocked() noexcept
{
    if (m_questLinesLoaded)
        return;
    m_questLinesLoaded = true;

    const ModManager* pMods = ModManager::Get();
    if (!pMods)
        return;

    std::error_code error;
    std::filesystem::directory_iterator it(kQuestLinesFolder, error);
    const std::filesystem::directory_iterator cEnd{};
    for (; !error && it != cEnd; it.increment(error))
    {
        const auto& cPath = it->path();
        if (cPath.extension() != ".txt")
            continue;

        std::ifstream file(cPath);
        std::string line;
        uint32_t lines = 0;
        uint32_t unloaded = 0;
        while (std::getline(file, line))
        {
            while (!line.empty() && (line.back() == '\r' || line.back() == ' '))
                line.pop_back();
            const size_t cSpace = line.find_last_of(' ');
            if (line.empty() || line[0] == '#' || cSpace == std::string::npos)
                continue;

            const std::string cPlugin = line.substr(0, cSpace);
            char* pEnd = nullptr;
            const unsigned long cLocal = std::strtoul(line.c_str() + cSpace + 1, &pEnd, 16);
            if (pEnd == line.c_str() + cSpace + 1 || *pEnd != '\0' || cLocal > 0xFFFFFF)
            {
                spdlog::warn("[PartyDialogue] Skipped quest line \"{}\" in {}: not a plugin name and a form id", line, cPath.filename().string());
                continue;
            }
            const Mod* pMod = pMods->GetByName(cPlugin.c_str());
            if (!pMod || !pMod->IsLoaded())
            {
                ++unloaded;
                continue;
            }
            m_questLines.insert(pMod->GetFormId(static_cast<uint32_t>(cLocal)));
            ++lines;
        }
        spdlog::info("[PartyDialogue] Quest lines: {} from {} ({} of plugins not loaded)", lines, cPath.filename().string(), unloaded);
    }
}

void PartyDialogueService::MarkQuestTopicsLocked(Vector<DialogueTopic>& aTopics) noexcept
{
    LoadQuestLinesLocked();
    if (m_questLines.empty())
        return;

    const MenuTopicManager* pManager = MenuTopicManager::Get();
    if (!pManager || !pManager->pOptions)
        return;

    // Counted as the menu's topicIndex counts them: every entry, after the first if the menu skips it.
    const auto* pEntry = &pManager->pOptions->entry;
    if (pManager->skipFirstOption)
        pEntry = pEntry->next;

    for (uint32_t index = 0; pEntry && pEntry->data; pEntry = pEntry->next, ++index)
    {
        const TESTopicInfo* pInfo = pEntry->data->topicInfo;
        if (!pInfo || !m_questLines.count(pInfo->formID))
            continue;
        for (auto& topic : aTopics)
        {
            if (topic.Index == index)
                topic.Quest = true;
        }
    }
}

void PartyDialogueService::PushOverlay(void* apMovie, const double aDelta) noexcept
{
    auto& overlay = m_overlay;
    if (apMovie != overlay.pMovie)
    {
        overlay = {};
        overlay.pMovie = apMovie;
    }
    if (!apMovie || (overlay.Ready && overlay.Sent == m_overlayWanted))
        return;

    const GFxValue cState = MakeString(m_overlayWanted);
    if (GameDialogueMenu::InvokePath(apMovie, kOverlayUpdate, &cState, 1))
    {
        if (!overlay.Ready)
            spdlog::info("[PartyDialogue] Party overlay is up (after {} loads)", overlay.Loads);
        overlay.Ready = true;
        overlay.Sent = m_overlayWanted;
        return;
    }

    overlay.Ready = false;
    overlay.RetryIn -= aDelta;
    if (overlay.RetryIn > 0.0 || overlay.Loads > kOverlayMaxLoads)
        return;

    overlay.RetryIn = kOverlayRetrySeconds;
    if (++overlay.Loads > kOverlayMaxLoads)
    {
        spdlog::warn("[PartyDialogue] The party overlay didn't load ({} is missing from Data/Interface?); the menu works without it", kOverlayFile);
        return;
    }

    const String cName = kOverlayName;
    const String cFile = kOverlayFile;
    const GFxValue cCreate[] = {MakeString(cName), MakeNumber(kOverlayDepth)};
    const GFxValue cLoad = MakeString(cFile);
    const bool cCreated = GameDialogueMenu::InvokePath(apMovie, kOverlayCreate, cCreate, 2);
    const bool cLoading = GameDialogueMenu::InvokePath(apMovie, kOverlayLoad, &cLoad, 1);
    spdlog::info("[PartyDialogue] Loading the party overlay, try {}: clip {}, load {}", overlay.Loads, cCreated ? "made" : "failed", cLoading ? "started" : "failed");
}

void PartyDialogueService::PlayOnOverlay(void* apMovie, const uint32_t aTopicIndex) noexcept
{
    if (!apMovie || !m_overlay.Ready || m_overlay.pMovie != apMovie)
        return;

    const GFxValue cIndex = MakeNumber(aTopicIndex);
    const bool cPlayed = GameDialogueMenu::InvokePath(apMovie, kOverlayPlay, &cIndex, 1);
    spdlog::debug("[PartyDialogue] Overlay {} topic {}", cPlayed ? "played" : "didn't play", aTopicIndex);
}

void PartyDialogueService::OnMirrorSkip() noexcept
{
    // The line on screen, as for topics.
    const uint32_t cLine = m_shownSnapshot.LineSeq;

    spdlog::info("[PartyDialogue] Asked to skip line {}", cLine);
    m_skipVoteSent.emplace(cLine, Clock::now());
    SendVote(DialogueVoteRequest::kSkip, cLine, 0);
}

void PartyDialogueService::OnMirrorClosed() noexcept
{
    if (m_closingMirror)
        return;

    // Cancel is kept from the movie (PartyDialogueMenu::ProcessMessage steps out instead) and the exit button hidden, so
    // this shouldn't happen. If it does, the movie fades out and goes away, and UpdateMember opens it again: the player
    // stays in.
    spdlog::warn("[PartyDialogue] The party dialogue menu asked to close while the conversation goes on; it opens again");
    m_mirrorRequested = false;
}

void PartyDialogueService::OnMirrorStepOut() noexcept
{
    // Once per press: a second Tab while the menu fades out or stays closed doesn't extend the wait.
    if (m_closingMirror || Clock::now() < m_stepOutUntil)
        return;

    m_stepOutUntil = Clock::now() + kStepOutGrace;
    spdlog::info("[PartyDialogue] Stepped out of the party dialogue menu, it opens again in {} s", kStepOutGrace.count());
}

void PartyDialogueService::SendVote(const uint8_t aKind, const uint32_t aSeq, const uint32_t aValue) noexcept
{
    DialogueVoteRequest request{};
    request.VoteKind = static_cast<DialogueVoteRequest::Kind>(aKind);
    request.Seq = aSeq;
    request.Value = aValue;
    m_transport.Send(request);

    std::scoped_lock lock(m_mutex);
    ++m_stats.VotesSent;
}

void PartyDialogueService::ReportSpeechcraft(const double aDelta) noexcept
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

void PartyDialogueService::AdjustSpeechCheck(double& aValue) noexcept
{
    // Only while the leader's game is in a conversation with the player, which is when dialogue conditions are
    // checked. A script reading the skill outside one gets the real value.
    const MenuTopicManager* pManager = MenuTopicManager::Get();
    if (!pManager || !pManager->menuOpen)
        return;

    // A shopkeeper's conversation is the leader's own, so is its haggling.
    if (IsPrivate(FindConversationSpeaker()))
        return;

    std::scoped_lock lock(m_mutex);
    if (m_role != Role::kLeader)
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

void PartyDialogueService::CheckLocalConversation() noexcept
{
    const Actor* pNpc = FindConversationSpeaker();
    if (!pNpc || pNpc->formID == m_routedFormId)
        return;

    // Shopkeepers and players talk to each player on their own.
    if (IsPrivate(pNpc))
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
        PostToChat({String("The party leader needs to be here to talk about this.")});

    // Closes the menu the way the player would (Tab): it fades, then the game's CloseMenu ends the conversation.
    if (const IMenu* pMenu = GameDialogueMenu::Get())
        GameDialogueMenu::InvokeMovie(pMenu->uiMovie, GameDialogueMenu::kStartHideMenu, nullptr, 0);
}

const Actor* PartyDialogueService::FindLeaderActor() const noexcept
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

bool PartyDialogueService::IsLeaderNear(const Actor* apNpc) const noexcept
{
    return IsInRange(apNpc, FindLeaderActor());
}

bool PartyDialogueService::CanMoveToLeader(const Actor* apNpc) const noexcept
{
    {
        std::scoped_lock lock(m_mutex);
        if (m_role != Role::kMember)
            return false;
    }

    if (!apNpc || IsPrivate(apNpc))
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

void PartyDialogueService::MoveToLeader(const Actor* apNpc) noexcept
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

void PartyDialogueService::UpdateOwnConversation() noexcept
{
    const MenuTopicManager* pManager = MenuTopicManager::Get();
    if (!pManager || !pManager->menuOpen)
        m_routedFormId = 0;
}

bool PartyDialogueService::IsLocalPlayerBusy() const noexcept
{
    if (const MenuTopicManager* pManager = MenuTopicManager::Get(); pManager && pManager->menuOpen)
        return true;

    const UI* pUI = UI::Get();
    if (!pUI)
        return false;

    for (const char* pName : kBusyMenus)
    {
        if (pUI->GetMenuOpen(BSFixedString(pName)))
            return true;
    }

    return false;
}

// ---------------------------------------------------------------------------------------------------------------------
// Both
// ---------------------------------------------------------------------------------------------------------------------

void PartyDialogueService::OnUpdate(const UpdateEvent& acEvent) noexcept
{
    const Clock::time_point cStart = Clock::now();

    const auto& partyService = m_world.GetPartyService();
    const bool cInParty = m_transport.IsOnline() && partyService.IsInParty();
    const Role cRole = !cInParty ? Role::kNone : partyService.IsLeader() ? Role::kLeader : Role::kMember;
    const uint32_t cLeaderId = cInParty ? partyService.GetLeaderPlayerId() : 0;

    bool changed;
    {
        std::scoped_lock lock(m_mutex);
        changed = cRole != m_role || cLeaderId != m_leaderId;
    }

    if (changed)
    {
        spdlog::info("[PartyDialogue] Role changed to {} (leader {})", cRole == Role::kLeader ? "leader" : cRole == Role::kMember ? "member" : "none", cLeaderId);
        Reset();
        std::scoped_lock lock(m_mutex);
        m_role = cRole;
        m_leaderId = cLeaderId;
    }

    // Whatever the role: the controls the party's menu took have to come back when it goes, also after leaving the party.
    const bool cMirrorOpen = TrackMirror();

    switch (cRole)
    {
    case Role::kLeader: UpdateLeader(acEvent.Delta); break;
    case Role::kMember: UpdateMember(acEvent.Delta, cMirrorOpen); break;
    default: break;
    }

    if (cRole != Role::kNone)
    {
        const uint64_t cUs = ElapsedUs(cStart);
        std::scoped_lock lock(m_mutex);
        ++m_stats.Updates;
        m_stats.UpdateTotalUs += cUs;
        m_stats.UpdateMaxUs = std::max(m_stats.UpdateMaxUs, cUs);
    }

    m_profileCooldown -= acEvent.Delta;
    if (m_profileCooldown <= 0.0)
    {
        m_profileCooldown = kProfileInterval;
        LogProfile();
    }
}

PartyDialogueService::HookTimer::~HookTimer() noexcept
{
    const uint64_t cUs = ElapsedUs(m_start);
    ++m_stats.HookCalls;
    m_stats.HookTotalUs += cUs;
    m_stats.HookMaxUs = std::max(m_stats.HookMaxUs, cUs);
}

size_t PartyDialogueService::MeasureSnapshot(const DialogueSnapshot& acSnapshot) noexcept
{
    if (m_measureBuffer.size() < kMeasureBufferSize)
        m_measureBuffer.resize(kMeasureBufferSize);

    TiltedPhoques::ViewBuffer buffer(m_measureBuffer.data(), m_measureBuffer.size());
    TiltedPhoques::Buffer::Writer writer(&buffer);
    acSnapshot.Serialize(writer);
    const size_t cBytes = writer.Size();

    std::scoped_lock lock(m_mutex);
    m_stats.SnapshotBytesTotal += cBytes;
    m_stats.SnapshotBytesMax = std::max<uint64_t>(m_stats.SnapshotBytesMax, cBytes);
    return cBytes;
}

void PartyDialogueService::TrackVoteAck(const DialogueSnapshot& acSnapshot) noexcept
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

void PartyDialogueService::LogProfile() noexcept
{
    Stats now;
    Stats start;
    {
        std::scoped_lock lock(m_mutex);
        now = m_stats;
        start = std::exchange(m_profileWindowStart, m_stats);
    }

    const uint64_t cHooks = now.HookCalls - start.HookCalls;
    const uint64_t cSent = now.SnapshotsSent - start.SnapshotsSent;
    const uint64_t cReceived = now.SnapshotsReceived - start.SnapshotsReceived;
    const uint64_t cVotes = now.VotesSent - start.VotesSent + now.VotesReceived - start.VotesReceived;
    if (cHooks == 0 && cSent == 0 && cReceived == 0 && cVotes == 0)
        return;

    const uint64_t cUpdates = now.Updates - start.Updates;
    spdlog::info(
        "[PartyDialogue] Profile ({}): update avg {} us (max {} us overall); hooks {} calls, avg {} us (max {} us overall); snapshots {} sent, avg {} bytes (max {}), {} received; "
        "votes {} sent, {} received ({} stale); vote ack last {} ms, max {} ms; {} speech checks averaged; {} movie calls into the party menu",
        GetRoleName(), Average(now.UpdateTotalUs - start.UpdateTotalUs, cUpdates), now.UpdateMaxUs, cHooks, Average(now.HookTotalUs - start.HookTotalUs, cHooks), now.HookMaxUs,
        cSent, Average(now.SnapshotBytesTotal - start.SnapshotBytesTotal, cSent), now.SnapshotBytesMax, cReceived, now.VotesSent - start.VotesSent,
        now.VotesReceived - start.VotesReceived, now.StaleVotes - start.StaleVotes, now.VoteAckLastMs, now.VoteAckMaxMs, now.SpeechChecksAveraged - start.SpeechChecksAveraged,
        now.MirrorInvokes - start.MirrorInvokes);
}

const char* PartyDialogueService::GetRoleName() const noexcept
{
    std::scoped_lock lock(m_mutex);
    switch (m_role)
    {
    case Role::kLeader: return "leader";
    case Role::kMember: return "member";
    default: return "none";
    }
}

void PartyDialogueService::LogState() const noexcept
{
    const char* pRole = GetRoleName();

    std::scoped_lock lock(m_mutex);
    const DialogueSnapshot& cSnapshot = m_role == Role::kLeader ? m_snapshot : m_leaderSnapshot;

    spdlog::info(
        "[PartyDialogue] State: role {}, leader {}, mirror {}, busy {}, routed NPC {:X}, vendor NPC {:X}", pRole, m_leaderId, m_mirrorOpen ? "open" : "closed", m_busy,
        m_routedFormId, m_vendorFormId);
    spdlog::info(
        "[PartyDialogue] Snapshot: {}, speaker {:X} \"{}\", turn {}, line {} \"{}\", voice ready {}, list shown {}, hide exit {}, selected {}",
        cSnapshot.InConversation ? "talking" : "not talking", cSnapshot.SpeakerId, cSnapshot.SpeakerName, cSnapshot.TurnSeq, cSnapshot.LineSeq, cSnapshot.Line,
        cSnapshot.VoiceReady, cSnapshot.ListShown, cSnapshot.HideExit, cSnapshot.SelectedIndex);
    spdlog::info("[PartyDialogue] Players [{}], voted [{}], skip [{}]", JoinIds(cSnapshot.Participants), JoinIds(cSnapshot.TopicVoters), JoinIds(cSnapshot.SkipVoters));
    for (const auto& cTopic : cSnapshot.Topics)
        spdlog::info(
            "[PartyDialogue]   topic {}: \"{}\" voters [{}], on it [{}]{}", cTopic.Index, cTopic.Text, JoinIds(cTopic.Voters), JoinIds(cTopic.Hovering),
            cTopic.IsNew ? ", new" : "");
    if (m_role == Role::kLeader)
    {
        spdlog::info(
            "[PartyDialogue] Leader holds topic {}, holds skip {}, turn closed {}, speaker form {:X}", m_leaderHoldsTopic, m_leaderHoldsSkip, m_turnClosed, m_speakerFormId);
        for (const auto& [cId, cValue] : m_speechcraft)
            spdlog::info("[PartyDialogue]   player {} Speechcraft {:.2f}", cId, cValue / 100.0);
    }
}

void PartyDialogueService::OnDisconnected(const DisconnectedEvent& acEvent) noexcept
{
    Reset();
}

void PartyDialogueService::OnPartyLeft(const PartyLeftEvent& acEvent) noexcept
{
    Reset();
}

void PartyDialogueService::Reset() noexcept
{
    bool closeMirror;
    {
        std::scoped_lock lock(m_mutex);
        closeMirror = m_mirrorOpen;

        m_role = Role::kNone;
        m_leaderId = 0;

        ClearConversationLocked();
        m_vendorFormId = 0;
        m_participantsCooldown = 0.0;
        m_speechcraft.clear();
        m_nearbyPlayers.clear();
        m_pendingStart.reset();
        m_checkLocalConversation = false;
        m_lastAverageLogged = -1.0;

        m_leaderSnapshot = {};
        m_leaderSnapshotChanged = false;
        m_closingMirror = closeMirror;
    }

    m_mirrorRequested = false;
    m_mirrorRequestAge = 0.0;
    m_stepOutUntil = {};
    m_overlay = {};
    m_overlayWanted.clear();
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

    if (closeMirror)
        PartyDialogueMenu::Close();
}
