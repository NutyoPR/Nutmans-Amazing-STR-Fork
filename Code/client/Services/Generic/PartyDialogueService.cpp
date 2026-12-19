#include <Services/PartyDialogueService.h>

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
#include <World.h>

namespace
{
constexpr double kParticipantsInterval = 0.5;
constexpr double kSpeechcraftInterval = 1.0;
// How often the profile line is logged, when there was anything to profile.
constexpr double kProfileInterval = 60.0;
// Room to serialize a snapshot in to measure it.
constexpr size_t kMeasureBufferSize = 1 << 16;
// How long a service conversation the player asked for may take to start.
constexpr double kServiceStartTimeout = 10.0;
// Quests of type None with at least this many stages are story quests, see ClassifyQuest.
constexpr uint32_t kStoryStageCount = 5;
constexpr double kBusyInterval = 0.5;
// How long the UI gets to open or take down the menu before we ask again or force it.
constexpr double kMirrorRequestTimeout = 2.0;

// Menus of the member's own that keep them out of the leader's conversation while open. All of them are in the
// game's string table under these names.
constexpr const char* kBusyMenus[] = {"Dialogue Menu",  "BarterMenu", "GiftMenu",    "Training Menu", "ContainerMenu",   "InventoryMenu", "MagicMenu",
                                      "Lockpicking Menu", "Book Menu", "Journal Menu", "MapMenu",       "Console",         "Loading Menu",  "Sleep/Wait Menu",
                                      "Crafting Menu",  "TweenMenu",  "StatsMenu",   "FavoritesMenu", "LevelUp Menu",    "RaceSex Menu",  "MessageBoxMenu"};

enum class TopicKind : uint8_t
{
    // Small talk: voted on in the party's conversation, fine in a member's own.
    kGeneric,
    // Moves a member's conversation to the leader's game.
    kStory,
    // Shops, training, banks: never voted on, played on the game of whoever picks it.
    kService,
};

// What a topic is, from its quest. Checked against Enderal's data (Skyrim.esm and Forgotten Stories): main, guild and
// side quests (types 1, 3, 4, 5, 8) own the story topics; Miscellaneous (6) owns MerchantDialogue, BankSystem,
// GenericDialogue and the like. Type None (0) mixes both: the story quests among them (MQ09, MQ10a, NQ05, NQ06, NQ26)
// have 5 to 18 stages, the small-talk and companion quests (ArkGenericDialogue, JesparDialogue...) 4 at most. NQ20 (2
// stages) is the one story quest this misses.
TopicKind ClassifyQuest(const TESQuest* apQuest) noexcept
{
    if (!apQuest)
        return TopicKind::kGeneric;

    switch (apQuest->type)
    {
    case TESQuest::Type::Miscellaneous: return TopicKind::kService;
    case TESQuest::Type::None:
    {
        uint32_t stages = 0;
        for (TESQuest::Stage* pStage : const_cast<TESQuest*>(apQuest)->stages)
        {
            if (pStage)
                ++stages;
        }
        return stages >= kStoryStageCount ? TopicKind::kStory : TopicKind::kGeneric;
    }
    default: return TopicKind::kStory;
    }
}

// The kind of each topic the dialogue menu shows, by the menu's topic index.
Vector<std::pair<uint32_t, TopicKind>> ReadTopicKinds() noexcept
{
    Vector<std::pair<uint32_t, TopicKind>> kinds;

    const MenuTopicManager* pManager = MenuTopicManager::Get();
    if (!pManager || !pManager->pOptions)
        return kinds;

    const auto* pEntry = &pManager->pOptions->entry;
    if (pManager->skipFirstOption)
        pEntry = pEntry->next;

    for (uint32_t index = 0; pEntry && pEntry->data; pEntry = pEntry->next, ++index)
    {
        if (!pEntry->data->hidden)
            kinds.emplace_back(index, ClassifyQuest(pEntry->data->parentQuest));
    }

    return kinds;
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

String GetPlayerName(World& aWorld, const uint32_t acPlayerId) noexcept
{
    if (const String* pName = aWorld.GetPartyService().GetKnownName(acPlayerId))
        return *pName;

    return fmt::format("Player {}", acPlayerId).c_str();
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
    }
    else if (std::strcmp(apMethod, GameDialogueMenu::kPopulateDialogueList) == 0)
    {
        // (text, isNew, topicIndex) per topic, then the topic to select or -1, as DialogueMenu.as reads them.
        snapshot.Topics.clear();
        for (uint32_t i = 0; aCount >= 1 && i + 2 < aCount - 1; i += 3)
        {
            DialogueTopic topic{};
            topic.Text = ReadString(apArgs[i]);
            topic.IsNew = ReadBool(apArgs[i + 1]);
            topic.Index = static_cast<uint32_t>(ReadNumber(apArgs[i + 2]));
            snapshot.Topics.push_back(std::move(topic));
        }
        snapshot.SelectedIndex = aCount >= 1 ? static_cast<int32_t>(ReadNumber(apArgs[aCount - 1])) : -1;
        // The game calls this with MenuTopicManager's list built and locked.
        for (const auto& [cIndex, cKind] : ReadTopicKinds())
        {
            for (auto& topic : snapshot.Topics)
            {
                if (topic.Index == cIndex)
                    topic.IsService = cKind == TopicKind::kService;
            }
        }
        snapshot.ListShown = false;
        ++snapshot.TurnSeq;
        m_topicVotes.clear();
        m_leaderHoldsTopic = false;
        spdlog::debug("[PartyDialogue] Turn {}: {} topics", snapshot.TurnSeq, snapshot.Topics.size());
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

    // Alone, nothing to choose from, or the leader's own shopping: play it as the game would.
    const DialogueTopic* pTopic = FindTopicLocked(aTopicIndex);
    if (m_snapshot.Participants.size() <= 1 || m_snapshot.Topics.size() <= 1 || (pTopic && pTopic->IsService))
    {
        ++m_stats.TopicsPlayed;
        return true;
    }

    m_topicVotes[m_transport.GetLocalPlayerId()] = aTopicIndex;
    RefreshVoteListsLocked();
    m_dirty = true;

    if (HasEveryoneVotedLocked(m_snapshot.TopicVoters))
    {
        aPlayIndex = PickTopicLocked();
        ++m_stats.TopicsPlayed;
        RecordVoteTimeLocked();
        return true;
    }

    m_leaderHoldsTopic = true;
    m_allowClick = true;
    NoticeLocked(fmt::format("Waiting for the party to pick ({}/{}). Click to go ahead without them.", m_snapshot.TopicVoters.size(), m_snapshot.Participants.size()).c_str());
    spdlog::info("[PartyDialogue] Turn {}: leader picked topic {}, waiting for {} more", m_snapshot.TurnSeq, aTopicIndex, m_snapshot.Participants.size() - m_snapshot.TopicVoters.size());
    return false;
}

bool PartyDialogueService::OnLeaderSkip() noexcept
{
    std::scoped_lock lock(m_mutex);
    if (m_role != Role::kLeader || !m_snapshot.InConversation)
        return true;

    HookTimer timer(m_stats);

    // A click while the pick is held: go ahead with the votes there are.
    if (m_leaderHoldsTopic)
    {
        m_leaderHoldsTopic = false;
        m_pendingAction = {LeaderAction::kPlayTopic, PickTopicLocked()};
        ++m_stats.ForcedByLeader;
        ++m_stats.TopicsPlayed;
        RecordVoteTimeLocked();
        spdlog::info("[PartyDialogue] Turn {}: leader went ahead with {}/{} votes", m_snapshot.TurnSeq, m_snapshot.TopicVoters.size(), m_snapshot.Participants.size());
        return false;
    }

    if (m_snapshot.Participants.size() <= 1)
        return true;

    // A second click on the same line skips it anyway.
    if (m_leaderHoldsSkip)
    {
        m_leaderHoldsSkip = false;
        ++m_stats.ForcedByLeader;
        ++m_stats.SkipsPlayed;
        spdlog::info("[PartyDialogue] Line {}: leader skipped it with {}/{} votes", m_snapshot.LineSeq, m_snapshot.SkipVoters.size(), m_snapshot.Participants.size());
        return true;
    }

    m_skipVotes.insert(m_transport.GetLocalPlayerId());
    RefreshVoteListsLocked();
    m_dirty = true;

    if (HasEveryoneVotedLocked(m_snapshot.SkipVoters))
    {
        ++m_stats.SkipsPlayed;
        return true;
    }

    m_leaderHoldsSkip = true;
    m_allowClick = true;
    NoticeLocked(fmt::format("Waiting for the party to skip ({}/{}). Click again to skip anyway.", m_snapshot.SkipVoters.size(), m_snapshot.Participants.size()).c_str());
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

    ++m_stats.VotesReceived;
    const String cName = GetPlayerName(m_world, acMessage.PlayerId);

    switch (acMessage.VoteKind)
    {
    case DialogueVoteRequest::kTopic:
    {
        const DialogueTopic* pTopic = FindTopicLocked(acMessage.Value);
        if (!m_snapshot.InConversation || acMessage.Seq != m_snapshot.TurnSeq || !pTopic)
        {
            ++m_stats.StaleVotes;
            spdlog::info("[PartyDialogue] Dropped {}'s pick of topic {} for turn {}, the turn is {}", cName, acMessage.Value, acMessage.Seq, m_snapshot.TurnSeq);
            return;
        }
        m_topicVotes[acMessage.PlayerId] = acMessage.Value;
        NoticeLocked(fmt::format("{} picked \"{}\".", cName, pTopic->Text).c_str());
        spdlog::info("[PartyDialogue] Turn {}: {} picked topic {}", m_snapshot.TurnSeq, cName, acMessage.Value);
        break;
    }
    case DialogueVoteRequest::kSkip:
        if (!m_snapshot.InConversation || acMessage.Seq != m_snapshot.LineSeq)
        {
            ++m_stats.StaleVotes;
            spdlog::info("[PartyDialogue] Dropped {}'s skip of line {}, the line is {}", cName, acMessage.Seq, m_snapshot.LineSeq);
            return;
        }
        m_skipVotes.insert(acMessage.PlayerId);
        NoticeLocked(fmt::format("{} wants to skip.", cName).c_str());
        break;
    case DialogueVoteRequest::kLeave:
        m_leftPlayers.insert(acMessage.PlayerId);
        m_participantsCooldown = 0.0;
        spdlog::info("[PartyDialogue] {} left the conversation", cName);
        break;
    case DialogueVoteRequest::kJoin:
        m_leftPlayers.erase(acMessage.PlayerId);
        m_participantsCooldown = 0.0;
        spdlog::info("[PartyDialogue] {} wants back into the conversation", cName);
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
            m_leftPlayers.clear();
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
    Vector<String> notices;
    std::optional<DialogueSnapshotRequest> request;
    {
        std::scoped_lock lock(m_mutex);
        if (m_pendingAction.Type == LeaderAction::kNone)
            m_pendingAction = CheckVotesLocked();
        action = std::exchange(m_pendingAction, {});
        allowClick = std::exchange(m_allowClick, false);
        notices.swap(m_notices);
        if (m_dirty)
        {
            m_dirty = false;
            request.emplace();
            request->Snapshot = m_snapshot;
            ++m_stats.SnapshotsSent;
        }
    }

    // Outside the lock: the game calls the hooks back from these.
    switch (action.Type)
    {
    case LeaderAction::kPlayTopic:
        spdlog::info("[PartyDialogue] Playing topic {}", action.TopicIndex);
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

    for (const auto& cNotice : notices)
        Utils::ShowHudMessage(cNotice);

    if (request)
    {
        const size_t cBytes = MeasureSnapshot(request->Snapshot);
        spdlog::debug("[PartyDialogue] Sending snapshot: turn {}, line {}, {} topics, players [{}], {} bytes", request->Snapshot.TurnSeq, request->Snapshot.LineSeq, request->Snapshot.Topics.size(),
                      JoinIds(request->Snapshot.Participants), cBytes);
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

    std::scoped_lock lock(m_mutex);
    m_participantsCooldown = kParticipantsInterval;

    Vector<uint32_t> participants;
    for (const uint32_t cId : inRange)
    {
        if (cId == cLocalId || m_leftPlayers.count(cId) == 0)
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
        spdlog::info("[PartyDialogue] Leader conversation with {:X} ended after {} ms: {} topics played ({} split, {} by the leader alone), {} lines skipped, {} votes received ({} stale), "
                     "{} snapshots sent, longest vote {} ms",
                     m_speakerFormId, ElapsedMs(m_conversationStartedAt), cNow.TopicsPlayed - cStart.TopicsPlayed, cNow.SplitPicks - cStart.SplitPicks, cNow.ForcedByLeader - cStart.ForcedByLeader,
                     cNow.SkipsPlayed - cStart.SkipsPlayed, cNow.VotesReceived - cStart.VotesReceived, cNow.StaleVotes - cStart.StaleVotes, cNow.SnapshotsSent - cStart.SnapshotsSent, cNow.LongestVoteMs);

        // The sequence numbers keep counting, so a late vote can't match the next conversation.
        const uint32_t cTurnSeq = m_snapshot.TurnSeq;
        const uint32_t cLineSeq = m_snapshot.LineSeq;
        m_snapshot = {};
        m_snapshot.TurnSeq = cTurnSeq;
        m_snapshot.LineSeq = cLineSeq;

        m_topicVotes.clear();
        m_skipVotes.clear();
        m_leftPlayers.clear();
        m_leaderHoldsTopic = false;
        m_leaderHoldsSkip = false;
        m_allowClick = false;
        m_pendingAction = {};
        m_speakerFormId = 0;
        m_dirty = false;

        request.Snapshot = m_snapshot;
        ++m_stats.SnapshotsSent;
    }

    m_transport.Send(request);
}

void PartyDialogueService::HandleStartRequest(const StartRequest& acRequest) noexcept
{
    auto* pNpc = Cast<Actor>(TESForm::GetById(acRequest.FormId));
    PlayerCharacter* pPlayer = PlayerCharacter::Get();
    if (!pNpc || !pPlayer)
        return;

    const String cName = GetPlayerName(m_world, acRequest.PlayerId);
    const char* pNpcName = GetName(pNpc);

    const char* pReason = nullptr;
    if (GameDialogueMenu::IsOpen())
        pReason = "already in a conversation";
    else if (IsLocalPlayerBusy())
        pReason = "busy in a menu";
    else if (!IsInRange(pNpc, pPlayer))
        pReason = "too far away";

    if (pReason)
    {
        spdlog::info("[PartyDialogue] {} asked for a conversation with {:X}; not opened, the leader is {}", cName, acRequest.FormId, pReason);
        Utils::ShowHudMessage(fmt::format("{} wants you to talk to {}.", cName, pNpcName).c_str());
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
        return {LeaderAction::kPlayTopic, PickTopicLocked()};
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
    for (const auto& [cIndex, cVotes] : tally)
    {
        if (roll < cVotes)
        {
            spdlog::info("[PartyDialogue] Turn {}: picked topic {} with {}/{} votes ({} topics had votes)", m_snapshot.TurnSeq, cIndex, cVotes, total, tally.size());
            return cIndex;
        }
        roll -= cVotes;
    }

    return tally.back().first;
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
        topic.Votes = 0;

    for (const auto& [cPlayerId, cIndex] : m_topicVotes)
    {
        snapshot.TopicVoters.push_back(cPlayerId);
        for (auto& topic : snapshot.Topics)
        {
            if (topic.Index == cIndex)
                topic.Votes = static_cast<uint8_t>(std::min<uint32_t>(topic.Votes + 1u, 0xFF));
        }
    }

    snapshot.SkipVoters.assign(m_skipVotes.begin(), m_skipVotes.end());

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
    m_notices.push_back(std::move(aText));
}

// ---------------------------------------------------------------------------------------------------------------------
// Member
// ---------------------------------------------------------------------------------------------------------------------

void PartyDialogueService::OnNotifyDialogueSnapshot(const NotifyDialogueSnapshot& acMessage) noexcept
{
    const auto& partyService = m_world.GetPartyService();
    if (!partyService.IsInParty() || partyService.IsLeader() || acMessage.PlayerId != partyService.GetLeaderPlayerId())
        return;

    std::scoped_lock lock(m_mutex);
    // It can arrive before OnUpdate has seen this leader; record it so that doesn't reset the state.
    m_role = Role::kMember;
    m_leaderId = acMessage.PlayerId;

    m_leaderSnapshot = acMessage.Snapshot;
    m_leaderSnapshotChanged = true;
    ++m_stats.SnapshotsReceived;

    const auto& cSnapshot = acMessage.Snapshot;
    spdlog::debug("[PartyDialogue] Got snapshot: {}, turn {}, line {}, {} topics, players [{}], voted [{}], skip [{}]", cSnapshot.InConversation ? "talking" : "not talking", cSnapshot.TurnSeq,
                  cSnapshot.LineSeq, cSnapshot.Topics.size(), JoinIds(cSnapshot.Participants), JoinIds(cSnapshot.TopicVoters), JoinIds(cSnapshot.SkipVoters));
}

void PartyDialogueService::UpdateMember(const double aDelta) noexcept
{
    ReportSpeechcraft(aDelta);
    UpdateServiceConversation(aDelta);

    bool checkLocal;
    {
        std::scoped_lock lock(m_mutex);
        checkLocal = std::exchange(m_checkLocalConversation, false);
    }
    if (checkLocal)
        CheckLocalConversation();

    const bool cMirrorOpen = TrackMirror();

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

    if (!snapshot.InConversation)
    {
        m_leftByPlayer = false;
        m_leftWhileBusy = false;
    }

    const bool cListed = snapshot.InConversation && Contains(snapshot.Participants, cLocalId);

    // Busy with a menu of our own (a shop, a container, a conversation of our own): don't hold the party up, and come
    // back once done, unless the player left on purpose.
    if (snapshot.InConversation && !m_leftByPlayer)
    {
        if (m_busy && cListed && !m_leftWhileBusy)
        {
            spdlog::info("[PartyDialogue] Leaving the leader's conversation while another menu is open");
            m_leftWhileBusy = true;
            SendVote(DialogueVoteRequest::kLeave, 0, 0);
        }
        else if (!m_busy && m_leftWhileBusy)
        {
            spdlog::info("[PartyDialogue] Back in the leader's conversation");
            m_leftWhileBusy = false;
            SendVote(DialogueVoteRequest::kJoin, 0, 0);
        }
    }

    const bool cWantMirror = cListed && !m_busy && !m_leftByPlayer;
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
            spdlog::info("[PartyDialogue] Closing the party dialogue menu ({})", snapshot.InConversation ? "not taking part" : "the conversation ended");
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
}

void PartyDialogueService::ApplyToMirror(const bool aFull) noexcept
{
    PartyDialogueMenu* pMenu = PartyDialogueMenu::Get();
    if (!pMenu)
        return;

    DialogueSnapshot snapshot;
    {
        std::scoped_lock lock(m_mutex);
        snapshot = m_leaderSnapshot;
    }

    const DialogueSnapshot& cShown = m_shownSnapshot;

    uint32_t invokes = 0;
    const auto invoke = [pMenu, &invokes](const char* apMethod, const GFxValue* apArgs = nullptr, const uint32_t acCount = 0)
    {
        ++invokes;
        pMenu->Invoke(apMethod, apArgs, acCount);
    };
    const uint32_t cLocalId = m_transport.GetLocalPlayerId();

    if (aFull || snapshot.SpeakerName != cShown.SpeakerName)
    {
        const GFxValue cName = MakeString(snapshot.SpeakerName);
        invoke(GameDialogueMenu::kSetSpeakerName, &cName, 1);
    }

    const bool cNewTurn = aFull || snapshot.TurnSeq != cShown.TurnSeq;
    if (cNewTurn || snapshot.Topics != cShown.Topics || snapshot.SelectedIndex != cShown.SelectedIndex)
    {
        // The text has to outlive the call.
        Vector<String> texts;
        texts.reserve(snapshot.Topics.size());
        for (const auto& cTopic : snapshot.Topics)
            texts.push_back(cTopic.Votes ? String(fmt::format("{}  ({})", cTopic.Text, cTopic.Votes).c_str()) : cTopic.Text);

        Vector<GFxValue> args;
        args.reserve(snapshot.Topics.size() * 3 + 1);
        for (size_t i = 0; i < snapshot.Topics.size(); ++i)
        {
            args.push_back(MakeString(texts[i]));
            args.push_back(MakeBool(snapshot.Topics[i].IsNew));
            args.push_back(MakeNumber(snapshot.Topics[i].Index));
        }
        args.push_back(MakeNumber(snapshot.SelectedIndex));
        invoke(GameDialogueMenu::kPopulateDialogueList, args.data(), static_cast<uint32_t>(args.size()));
    }

    if (snapshot.ListShown && (cNewTurn || !cShown.ListShown))
    {
        const GFxValue cArgs[] = {MakeBool(true), MakeBool(snapshot.HideExit)};
        invoke(GameDialogueMenu::kShowDialogueList, cArgs, 2);
    }

    const bool cNewLine = aFull || snapshot.LineSeq != cShown.LineSeq;
    if (cNewLine || snapshot.Line != cShown.Line || snapshot.SkipVoters != cShown.SkipVoters || snapshot.Participants.size() != cShown.Participants.size())
    {
        if (snapshot.Line.empty())
        {
            invoke(GameDialogueMenu::kHideDialogueText);
        }
        else
        {
            const String cText = snapshot.SkipVoters.empty() ? snapshot.Line : String(fmt::format("{}  (skip {}/{})", snapshot.Line, snapshot.SkipVoters.size(), snapshot.Participants.size()).c_str());
            const GFxValue cLine = MakeString(cText);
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
    m_shownSnapshot = std::move(snapshot);
    m_mirrorPrimed = true;
}

bool PartyDialogueService::TrackMirror() noexcept
{
    const bool cOpen = PartyDialogueMenu::Get() != nullptr;

    std::scoped_lock lock(m_mutex);
    if (cOpen != m_mirrorOpen)
    {
        m_mirrorOpen = cOpen;
        m_mirrorRequested = false;
        m_mirrorPrimed = false;
        m_closingMirror = false;
        m_shownSnapshot = {};
        if (cOpen)
            ++m_stats.MirrorOpens;
        spdlog::info("[PartyDialogue] Party dialogue menu {}", cOpen ? "opened" : "closed");
    }

    return cOpen;
}

void PartyDialogueService::OnMirrorTopicClicked(const uint32_t aTopicIndex) noexcept
{
    uint32_t turn;
    bool isService = false;
    uint32_t speakerId = 0;
    {
        std::scoped_lock lock(m_mutex);
        turn = m_leaderSnapshot.TurnSeq;
        speakerId = m_leaderSnapshot.SpeakerId;
        for (const auto& cTopic : m_leaderSnapshot.Topics)
        {
            if (cTopic.Index == aTopicIndex)
                isService = cTopic.IsService;
        }
    }

    // A shop or the like: leave the party's conversation and talk to the NPC on this game, where it has to open.
    if (isService)
    {
        const auto cEntity = speakerId ? Utils::FindEntityByServerId(speakerId) : std::nullopt;
        const auto* pFormId = cEntity ? m_world.try_get<FormIdComponent>(*cEntity) : nullptr;
        if (pFormId)
        {
            spdlog::info("[PartyDialogue] Picked service topic {}: talking to {:X} on this game", aTopicIndex, pFormId->Id);
            m_serviceFormId.store(pFormId->Id, std::memory_order_relaxed);
            m_serviceActivatePending = true;
            m_serviceStarted = false;
            m_serviceAge = 0.0;
            // Not from inside the movie's own callback: the next update takes the menu down (m_leftByPlayer).
            m_leftByPlayer = true;
            SendVote(DialogueVoteRequest::kLeave, 0, 0);
            {
                std::scoped_lock lock(m_mutex);
                ++m_stats.ServiceTopicsLocal;
            }
            return;
        }
    }

    spdlog::info("[PartyDialogue] Picked topic {} for turn {}", aTopicIndex, turn);
    m_topicVoteSent.emplace(turn, Clock::now());
    SendVote(DialogueVoteRequest::kTopic, turn, aTopicIndex);
}

void PartyDialogueService::OnMirrorSkip() noexcept
{
    uint32_t line;
    {
        std::scoped_lock lock(m_mutex);
        line = m_leaderSnapshot.LineSeq;
    }

    spdlog::info("[PartyDialogue] Asked to skip line {}", line);
    m_skipVoteSent.emplace(line, Clock::now());
    SendVote(DialogueVoteRequest::kSkip, line, 0);
}

void PartyDialogueService::OnMirrorClosed() noexcept
{
    if (m_closingMirror)
        return;

    // The player closed it: stop holding the party up until they talk to the NPC again.
    spdlog::info("[PartyDialogue] Left the leader's conversation");
    m_leftByPlayer = true;
    m_closingMirror = true;
    m_mirrorRequestAge = 0.0;
    SendVote(DialogueVoteRequest::kLeave, 0, 0);
}

bool PartyDialogueService::RequestJoin() noexcept
{
    DialogueSnapshot snapshot;
    {
        std::scoped_lock lock(m_mutex);
        if (m_role != Role::kMember)
            return false;
        snapshot = m_leaderSnapshot;
    }

    if (!snapshot.InConversation)
        return false;

    if (m_leftByPlayer)
    {
        spdlog::info("[PartyDialogue] Asking back into the leader's conversation");
        m_leftByPlayer = false;
        SendVote(DialogueVoteRequest::kJoin, 0, 0);
        return true;
    }

    if (Contains(snapshot.Participants, m_transport.GetLocalPlayerId()))
    {
        m_mirrorRequested = false;
        return true;
    }

    return false;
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

bool PartyDialogueService::IsServiceConversation(const uint32_t aFormId) const noexcept
{
    return aFormId != 0 && m_serviceFormId.load(std::memory_order_relaxed) == aFormId;
}

void PartyDialogueService::CheckLocalConversation() noexcept
{
    const Actor* pNpc = FindConversationSpeaker();
    if (!pNpc || pNpc->formID == m_routedFormId || IsServiceConversation(pNpc->formID))
        return;

    uint32_t story = 0, service = 0, generic = 0;
    for (const auto& [cIndex, cKind] : ReadTopicKinds())
    {
        switch (cKind)
        {
        case TopicKind::kStory: ++story; break;
        case TopicKind::kService: ++service; break;
        default: ++generic; break;
        }
    }

    spdlog::info("[PartyDialogue] Own conversation with {:X}: {} story, {} service, {} other topics", pNpc->formID, story, service, generic);
    if (story == 0)
        return;

    const auto cServerId = FindServerId(m_world, pNpc->formID);
    if (!cServerId)
    {
        spdlog::info("[PartyDialogue] {:X} has no server id, so the conversation stays on this game", pNpc->formID);
        return;
    }

    m_routedFormId = pNpc->formID;
    SendVote(DialogueVoteRequest::kStartConversation, 0, *cServerId);

    // Whether the leader is close enough, as this game sees it; the leader's game decides.
    const uint32_t cLeaderId = m_world.GetPartyService().GetLeaderPlayerId();
    bool leaderInRange = false;
    const auto view = m_world.view<PlayerComponent, FormIdComponent>();
    for (const auto entity : view)
    {
        if (view.get<PlayerComponent>(entity).Id == cLeaderId)
            leaderInRange = IsInRange(pNpc, Cast<Actor>(TESForm::GetById(view.get<FormIdComponent>(entity).Id)));
    }

    Utils::ShowHudMessage(leaderInRange ? "The party leader takes this conversation." : "The party leader needs to be here to talk about this.");

    // Closes the menu the way the player would (Tab): it fades, then the game's CloseMenu ends the conversation.
    if (const IMenu* pMenu = GameDialogueMenu::Get())
        GameDialogueMenu::InvokeMovie(pMenu->uiMovie, GameDialogueMenu::kStartHideMenu, nullptr, 0);
}

void PartyDialogueService::UpdateServiceConversation(const double aDelta) noexcept
{
    const MenuTopicManager* pManager = MenuTopicManager::Get();
    const bool cTalking = pManager && pManager->menuOpen;
    if (!cTalking)
        m_routedFormId = 0;

    const uint32_t cServiceFormId = m_serviceFormId.load(std::memory_order_relaxed);
    if (!cServiceFormId)
        return;

    m_serviceAge += aDelta;

    if (m_serviceActivatePending && !PartyDialogueMenu::Get())
    {
        m_serviceActivatePending = false;
        auto* pNpc = Cast<Actor>(TESForm::GetById(cServiceFormId));
        if (PlayerCharacter* pPlayer = PlayerCharacter::Get(); pNpc && pPlayer)
            pNpc->Activate(pPlayer, 0, nullptr, 1, 0);
        return;
    }

    if (cTalking)
    {
        m_serviceStarted = true;
        return;
    }

    // The conversation the player asked for ended, or never started.
    if (m_serviceStarted || (!m_serviceActivatePending && m_serviceAge > kServiceStartTimeout))
    {
        spdlog::info("[PartyDialogue] Own conversation with {:X} for a service topic is over", cServiceFormId);
        m_serviceFormId.store(0, std::memory_order_relaxed);
        m_serviceStarted = false;
    }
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

    switch (cRole)
    {
    case Role::kLeader: UpdateLeader(acEvent.Delta); break;
    case Role::kMember: UpdateMember(acEvent.Delta); break;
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

    const auto cAck = [this](std::optional<std::pair<uint32_t, Clock::time_point>>& aSent, const uint32_t acSeq, const Vector<uint32_t>& acVoters, const uint32_t acLocalId, const char* apWhat)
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
    spdlog::info("[PartyDialogue] Profile ({}): update avg {} us (max {} us overall); hooks {} calls, avg {} us (max {} us overall); snapshots {} sent, avg {} bytes (max {}), {} received; "
                 "votes {} sent, {} received ({} stale); vote ack last {} ms, max {} ms; {} speech checks averaged; {} movie calls into the party menu",
                 GetRoleName(), Average(now.UpdateTotalUs - start.UpdateTotalUs, cUpdates), now.UpdateMaxUs, cHooks, Average(now.HookTotalUs - start.HookTotalUs, cHooks), now.HookMaxUs, cSent,
                 Average(now.SnapshotBytesTotal - start.SnapshotBytesTotal, cSent), now.SnapshotBytesMax, cReceived, now.VotesSent - start.VotesSent, now.VotesReceived - start.VotesReceived,
                 now.StaleVotes - start.StaleVotes, now.VoteAckLastMs, now.VoteAckMaxMs, now.SpeechChecksAveraged - start.SpeechChecksAveraged, now.MirrorInvokes - start.MirrorInvokes);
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

    spdlog::info("[PartyDialogue] State: role {}, leader {}, mirror {}, busy {}, left by player {}, left while busy {}, service NPC {:X}, routed NPC {:X}", pRole, m_leaderId,
                 m_mirrorOpen ? "open" : "closed", m_busy, m_leftByPlayer, m_leftWhileBusy, m_serviceFormId.load(std::memory_order_relaxed), m_routedFormId);
    spdlog::info("[PartyDialogue] Snapshot: {}, speaker {:X} \"{}\", turn {}, line {} \"{}\", voice ready {}, list shown {}, hide exit {}, selected {}", cSnapshot.InConversation ? "talking" : "not talking",
                 cSnapshot.SpeakerId, cSnapshot.SpeakerName, cSnapshot.TurnSeq, cSnapshot.LineSeq, cSnapshot.Line, cSnapshot.VoiceReady, cSnapshot.ListShown, cSnapshot.HideExit, cSnapshot.SelectedIndex);
    spdlog::info("[PartyDialogue] Players [{}], voted [{}], skip [{}]", JoinIds(cSnapshot.Participants), JoinIds(cSnapshot.TopicVoters), JoinIds(cSnapshot.SkipVoters));
    for (const auto& cTopic : cSnapshot.Topics)
        spdlog::info("[PartyDialogue]   topic {}: \"{}\" votes {}{}{}", cTopic.Index, cTopic.Text, cTopic.Votes, cTopic.IsNew ? ", new" : "", cTopic.IsService ? ", service" : "");
    if (m_role == Role::kLeader)
    {
        spdlog::info("[PartyDialogue] Leader holds topic {}, holds skip {}, left [{}], speaker form {:X}", m_leaderHoldsTopic, m_leaderHoldsSkip, m_leftPlayers.size(), m_speakerFormId);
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

        const uint32_t cTurnSeq = m_snapshot.TurnSeq;
        const uint32_t cLineSeq = m_snapshot.LineSeq;
        m_snapshot = {};
        m_snapshot.TurnSeq = cTurnSeq;
        m_snapshot.LineSeq = cLineSeq;
        m_dirty = false;
        m_topicVotes.clear();
        m_skipVotes.clear();
        m_leftPlayers.clear();
        m_leaderHoldsTopic = false;
        m_leaderHoldsSkip = false;
        m_allowClick = false;
        m_pendingAction = {};
        m_notices.clear();
        m_speakerFormId = 0;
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

    m_leftByPlayer = false;
    m_leftWhileBusy = false;
    m_mirrorRequested = false;
    m_mirrorRequestAge = 0.0;
    m_reportedSpeechcraft = UINT32_MAX;
    m_speechcraftCooldown = 0.0;
    m_routedFormId = 0;
    m_serviceFormId.store(0, std::memory_order_relaxed);
    m_serviceActivatePending = false;
    m_serviceStarted = false;
    m_serviceAge = 0.0;

    if (closeMirror)
        PartyDialogueMenu::Close();
}
