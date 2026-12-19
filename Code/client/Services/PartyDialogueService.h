#pragma once

#include <Structs/DialogueSnapshot.h>

#include <atomic>
#include <chrono>
#include <mutex>
#include <random>

struct World;
struct TransportService;
struct UpdateEvent;
struct DisconnectedEvent;
struct PartyLeftEvent;
struct NotifyDialogueSnapshot;
struct NotifyDialogueVote;
struct GFxValue;
struct Actor;

/**
 * @brief Lets the whole party take part in the leader's conversations.
 *
 * Only the leader's game runs a conversation. The leader's client copies what its dialogue menu shows into a
 * DialogueSnapshot (through the DialogueMenu hooks) and sends it whenever it changes. Members in range see it in
 * PartyDialogueMenu, a copy of the dialogue menu, and their clicks come back to the leader as votes:
 *
 * - Topics: the conversation waits until everyone taking part has picked one, then plays a pick chosen at random,
 *   weighted by votes. With only one topic there's nothing to wait for.
 * - Lines: a line is skipped once everyone taking part has asked to skip it.
 * - The leader can go ahead without the others by clicking again while waiting.
 * - Shop, training and other service topics aren't voted on: they open on the game of whoever picks them.
 *
 * A member who starts a conversation of their own keeps it if it only offers service and small-talk topics. If it
 * offers a story topic, it moves to the leader's game, which opens it with the NPC, and everyone in range joins. See
 * ClassifyQuest in the .cpp for what counts as story.
 *
 * Taking part means being within kRange of the NPC: in the same worldspace outdoors, or in the same cell and on about
 * the same floor indoors. A member who closes the menu stops being waited for, until they talk to the NPC again. A
 * member who arrives mid-conversation gets the latest snapshot, which is the whole state.
 *
 * The DialogueMenu hooks can run off the main thread, so the shared state is behind m_mutex, which is never held while
 * calling into the game (the game can call the hooks back).
 */
struct PartyDialogueService
{
    PartyDialogueService(World& aWorld, entt::dispatcher& aDispatcher, TransportService& aTransport) noexcept;
    ~PartyDialogueService() noexcept = default;

    TP_NOCOPYMOVE(PartyDialogueService);

    // Players within this distance (game units) of the NPC take part.
    static constexpr float kRange = 1024.f;
    // Indoors, how far above or below the NPC they may be (a cell can span several floors).
    static constexpr float kInteriorHeightLimit = 384.f;

    // From the DialogueMenu hooks, for every call the game makes into its dialogue menu's movie. Safe from any thread.
    void OnDialogueMenuCall(const char* apMethod, const GFxValue* apArgs, uint32_t aCount) noexcept;
    // False holds the click back for the vote. When true, aPlayIndex is the topic to play (the vote's pick).
    [[nodiscard]] bool OnLeaderTopicClicked(uint32_t aTopicIndex, uint32_t& aPlayIndex) noexcept;
    // False holds the skip back for the vote.
    [[nodiscard]] bool OnLeaderSkip() noexcept;

    // Member: true while a conversation with this NPC is one the player asked to have on their own game (a service topic
    // they picked in the party's conversation). Safe from any thread.
    [[nodiscard]] bool IsServiceConversation(uint32_t aFormId) const noexcept;

    // Member, from PartyDialogueMenu's callbacks.
    void OnMirrorTopicClicked(uint32_t aTopicIndex) noexcept;
    void OnMirrorSkip() noexcept;
    void OnMirrorClosed() noexcept;

    // Leader, from the GetActorValue condition hook: replaces the player's Speechcraft with the party's average while
    // the game checks dialogue conditions with others taking part. The real skill is never changed. Safe from any
    // thread.
    void AdjustSpeechCheck(double& aValue) noexcept;

    // Member, when the player tries to talk to the NPC the leader is talking to. True if that brings the player
    // (back) into the conversation, false if they're too far away to take part.
    bool RequestJoin() noexcept;

    // Counters for the debug view and the playtest log.
    struct Stats
    {
        uint64_t SnapshotsSent{};
        uint64_t SnapshotsReceived{};
        uint64_t VotesSent{};
        uint64_t VotesReceived{};
        uint64_t StaleVotes{};
        uint64_t TopicsPlayed{};
        uint64_t SplitPicks{};
        uint64_t SkipsPlayed{};
        uint64_t ForcedByLeader{};
        uint64_t MirrorOpens{};
        uint64_t MovieCallsCaptured{};
        uint64_t SpeechChecksAveraged{};
        uint64_t ConversationsMovedToLeader{};
        uint64_t ServiceTopicsLocal{};
        // How long the last and the longest vote took, from the leader's list showing to the pick.
        uint64_t LastVoteMs{};
        uint64_t LongestVoteMs{};

        // Profiling. Time spent in OnUpdate, and in the engine hooks' handlers (movie calls, clicks, speech checks).
        uint64_t Updates{};
        uint64_t UpdateTotalUs{};
        uint64_t UpdateMaxUs{};
        uint64_t HookCalls{};
        uint64_t HookTotalUs{};
        uint64_t HookMaxUs{};
        // Size of the snapshots sent, serialized.
        uint64_t SnapshotBytesTotal{};
        uint64_t SnapshotBytesMax{};
        // Member: from sending a vote to seeing it in the leader's snapshot.
        uint64_t VoteAcks{};
        uint64_t VoteAckLastMs{};
        uint64_t VoteAckMaxMs{};
        // Member: calls made into the party dialogue menu's movie.
        uint64_t MirrorInvokes{};
    };

    [[nodiscard]] Stats GetStats() const noexcept;
    // What the leader's client last sent, or what a member's last got.
    [[nodiscard]] DialogueSnapshot GetSnapshot() const noexcept;
    [[nodiscard]] bool IsMirrorOpen() const noexcept;
    [[nodiscard]] const char* GetRoleName() const noexcept;
    // Writes the whole state to the log, for bug reports.
    void LogState() const noexcept;

protected:
    void OnUpdate(const UpdateEvent& acEvent) noexcept;
    void OnDisconnected(const DisconnectedEvent& acEvent) noexcept;
    void OnPartyLeft(const PartyLeftEvent& acEvent) noexcept;
    void OnNotifyDialogueSnapshot(const NotifyDialogueSnapshot& acMessage) noexcept;
    void OnNotifyDialogueVote(const NotifyDialogueVote& acMessage) noexcept;

private:
    using Clock = std::chrono::steady_clock;

    enum class Role : uint8_t
    {
        kNone,
        kLeader,
        kMember,
    };

    // A member asked the leader's game to open a conversation with an NPC.
    struct StartRequest
    {
        uint32_t FormId{};
        uint32_t PlayerId{};
    };

    // Something the leader's game has to do once the vote allows it.
    struct LeaderAction
    {
        enum Kind : uint8_t
        {
            kNone,
            kPlayTopic,
            kSkip,
        };

        Kind Type{kNone};
        uint32_t TopicIndex{};
    };

    // Leader
    void UpdateLeader(double aDelta) noexcept;
    void UpdateParticipants(const Actor* apSpeaker) noexcept;
    // Party members within kRange of apCenter, the local player first.
    [[nodiscard]] Vector<uint32_t> FindPlayersInRange(const Actor* apCenter) const noexcept;
    void EndLeaderConversation() noexcept;
    void HandleStartRequest(const StartRequest& acRequest) noexcept;
    [[nodiscard]] LeaderAction CheckVotesLocked() noexcept;
    [[nodiscard]] uint32_t PickTopicLocked() noexcept;
    [[nodiscard]] bool HasEveryoneVotedLocked(const Vector<uint32_t>& acVoters) const noexcept;
    void RecordVoteTimeLocked() noexcept;
    void RefreshVoteListsLocked() noexcept;
    [[nodiscard]] const DialogueTopic* FindTopicLocked(uint32_t aTopicIndex) const noexcept;
    void NoticeLocked(String aText) noexcept;

    // Member
    void UpdateMember(double aDelta) noexcept;
    // Notices the menu opening or going away (the UI creates and frees it).
    [[nodiscard]] bool TrackMirror() noexcept;
    void ApplyToMirror(bool aFull) noexcept;
    void SendVote(uint8_t aKind, uint32_t aSeq, uint32_t aValue) noexcept;
    void ReportSpeechcraft(double aDelta) noexcept;
    // Moves the player's own conversation to the leader's game if it offers a story topic.
    void CheckLocalConversation() noexcept;
    void UpdateServiceConversation(double aDelta) noexcept;
    [[nodiscard]] bool IsLocalPlayerBusy() const noexcept;

    void Reset() noexcept;
    void LogProfile() noexcept;
    void TrackVoteAck(const DialogueSnapshot& acSnapshot) noexcept;
    [[nodiscard]] size_t MeasureSnapshot(const DialogueSnapshot& acSnapshot) noexcept;

    // Adds the time between its construction and destruction to the hook counters. Construct it with m_mutex held.
    struct HookTimer
    {
        explicit HookTimer(Stats& aStats) noexcept
            : m_stats(aStats)
            , m_start(Clock::now())
        {
        }
        ~HookTimer() noexcept;

        TP_NOCOPYMOVE(HookTimer);

    private:
        Stats& m_stats;
        Clock::time_point m_start;
    };

    World& m_world;
    TransportService& m_transport;

    mutable std::mutex m_mutex;
    Role m_role{Role::kNone};
    uint32_t m_leaderId{0};
    Stats m_stats{};

    // Leader: what the dialogue menu shows, plus the votes; sent to the party when m_dirty.
    DialogueSnapshot m_snapshot{};
    bool m_dirty{false};
    // Topic index each player picked this turn, by player id.
    Map<uint32_t, uint32_t> m_topicVotes{};
    TiltedPhoques::Set<uint32_t> m_skipVotes{};
    // Members who closed their menu this conversation.
    TiltedPhoques::Set<uint32_t> m_leftPlayers{};
    // The leader clicked and the click is held for the vote.
    bool m_leaderHoldsTopic{false};
    bool m_leaderHoldsSkip{false};
    // The held click needs the menu to accept another one, so the leader can go ahead.
    bool m_allowClick{false};
    LeaderAction m_pendingAction{};
    Clock::time_point m_listShownAt{};
    Vector<String> m_notices{};
    uint32_t m_speakerFormId{0};
    // Members' Speechcraft (times 100) by player id, as they report it.
    Map<uint32_t, uint32_t> m_speechcraft{};
    // Outside a conversation: members near the leader, who take part in one that starts now. The first topic list is
    // checked before the participants are known.
    Vector<uint32_t> m_nearbyPlayers{};
    std::optional<StartRequest> m_pendingStart{};
    double m_lastAverageLogged{-1.0};
    double m_participantsCooldown{0.0};
    // For the summary logged when a conversation ends.
    Clock::time_point m_conversationStartedAt{};
    Stats m_statsAtStart{};
    std::mt19937 m_random{std::random_device{}()};

    // Member: the leader's last snapshot and what the menu shows of it.
    DialogueSnapshot m_leaderSnapshot{};
    DialogueSnapshot m_shownSnapshot{};
    bool m_leaderSnapshotChanged{false};
    bool m_mirrorOpen{false};
    bool m_mirrorPrimed{false};
    bool m_mirrorRequested{false};
    // The menu is being taken down by us, not by the player: closing it isn't leaving.
    bool m_closingMirror{false};
    // The player closed the menu (left), or we left for them because another menu was open.
    bool m_leftByPlayer{false};
    bool m_leftWhileBusy{false};
    double m_busyCooldown{0.0};
    bool m_busy{false};
    // The player's own conversation got a new topic list to check.
    bool m_checkLocalConversation{false};
    // The own conversation already moved to the leader, so it isn't sent twice.
    uint32_t m_routedFormId{0};
    // A service topic picked in the party's conversation: the NPC to talk to on this game once the menu is gone.
    std::atomic<uint32_t> m_serviceFormId{0};
    bool m_serviceActivatePending{false};
    bool m_serviceStarted{false};
    double m_serviceAge{0.0};
    // Votes sent and not yet seen in a snapshot: (turn or line, when).
    std::optional<std::pair<uint32_t, Clock::time_point>> m_topicVoteSent{};
    std::optional<std::pair<uint32_t, Clock::time_point>> m_skipVoteSent{};
    // Profiling: the counters at the start of the current window, see LogProfile.
    Stats m_profileWindowStart{};
    double m_profileCooldown{0.0};
    Vector<uint8_t> m_measureBuffer{};
    // Speechcraft last reported, times 100.
    uint32_t m_reportedSpeechcraft{UINT32_MAX};
    double m_speechcraftCooldown{0.0};
    // Seconds since we asked the UI to open or close the menu, to retry or force it if nothing happens.
    double m_mirrorRequestAge{0.0};

    entt::scoped_connection m_updateConnection;
    entt::scoped_connection m_disconnectedConnection;
    entt::scoped_connection m_partyLeftConnection;
    entt::scoped_connection m_snapshotConnection;
    entt::scoped_connection m_voteConnection;
};
