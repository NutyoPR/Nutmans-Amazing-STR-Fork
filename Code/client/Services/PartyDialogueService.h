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
namespace GameDialogueMenu
{
struct OverlayReport;
}

/**
 * @brief Lets the whole party take part in the leader's conversations.
 *
 * Only the leader's game runs a conversation. The leader's client copies what its dialogue menu shows into a
 * DialogueSnapshot (through the DialogueMenu hooks) and sends it whenever it changes. Members in range see it in
 * PartyDialogueMenu, a copy of the dialogue menu, and their clicks come back to the leader as votes:
 *
 * - Topics: the conversation waits until everyone taking part has picked one, then plays a pick chosen at random,
 *   weighted by votes. A single topic isn't voted on: the first click, the leader's or a member's, plays it for
 *   everyone.
 * - Lines: a line is skipped once everyone taking part has asked to skip it.
 * - Otherwise the leader's click is a vote like anyone's: the leader never goes ahead without the others.
 * - Who picked what goes to STR's chat. The leader writes the lines and sends them in the snapshot, so everyone taking
 *   part reads the same thing, and the menus look the same on every game.
 *
 * Vendors are left out completely: talking to someone in a vendor faction is a normal conversation on each game.
 *
 * A member who talks to an NPC (not a vendor) with the leader within kRange of them doesn't open a conversation of their
 * own: the leader's game opens it, and everyone in range joins (DialogueService's kMovedToLeader). Without the leader
 * nearby the member keeps their own conversation if it only offers small talk; if it offers a story topic (IsStoryQuest
 * in the .cpp), the member is told the leader needs to be there.
 *
 * Taking part means being within kRange of the NPC: in the same worldspace outdoors, or in the same cell and on about
 * the same floor indoors. Once in, a member stays in until the conversation ends or they leave the party, and walking
 * away doesn't drop them. Tab only steps out of the menu for a few seconds (to move in a scene, say); it then opens
 * again. A member who arrives mid-conversation, or comes back, gets the latest snapshot, which is the whole state.
 *
 * The DialogueMenu hooks can run off the main thread, so the shared state is behind m_mutex, which is never held while
 * calling into the game (the game can call the hooks back).
 */
struct PartyDialogueService
{
    PartyDialogueService(World& aWorld, entt::dispatcher& aDispatcher, TransportService& aTransport) noexcept;
    ~PartyDialogueService() noexcept = default;

    TP_NOCOPYMOVE(PartyDialogueService);

    // Players within this distance (game units, about 7.3 m) of the NPC take part; the leader too, for a member's story
    // conversation to move to the leader's game.
    static constexpr float kRange = 512.f;
    // Indoors, how far above or below the NPC they may be (a cell can span several floors).
    static constexpr float kInteriorHeightLimit = 384.f;

    // From the DialogueMenu hooks, for every call the game makes into its dialogue menu's movie. Safe from any thread.
    void OnDialogueMenuCall(const char* apMethod, const GFxValue* apArgs, uint32_t aCount) noexcept;
    // False holds the click back for the vote. When true, aPlayIndex is the topic to play (the vote's pick).
    [[nodiscard]] bool OnLeaderTopicClicked(uint32_t aTopicIndex, uint32_t& aPlayIndex) noexcept;
    // False holds the skip back for the vote.
    [[nodiscard]] bool OnLeaderSkip() noexcept;

    // From the party overlay: the leader's own dialogue menu (aMirror false) or the member's party menu.
    void OnOverlayReport(const GameDialogueMenu::OverlayReport& acReport, bool aMirror) noexcept;

    // Member, from PartyDialogueMenu's callbacks.
    void OnMirrorTopicClicked(uint32_t aTopicIndex) noexcept;
    void OnMirrorSkip() noexcept;
    void OnMirrorClosed() noexcept;
    // Member, Cancel (Tab) in the party menu: the menu goes away for a few seconds so the player can move (in a scene,
    // say), then opens again while the leader's conversation goes on. The player still takes part meanwhile.
    void OnMirrorStepOut() noexcept;

    // Leader, from the GetActorValue condition hook: replaces the player's Speechcraft with the party's average while
    // the game checks dialogue conditions with others taking part. The real skill is never changed. Safe from any
    // thread.
    void AdjustSpeechCheck(double& aValue) noexcept;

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
        // The game filled the topic list again with the same options; the turn and its votes were kept.
        uint64_t RepeatedTopicLists{};
        uint64_t MirrorOpens{};
        uint64_t MovieCallsCaptured{};
        uint64_t SpeechChecksAveraged{};
        uint64_t ConversationsMovedToLeader{};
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
    // Leader: whether the conversation on screen is the party's (others take part), so its lines need no echo in chat.
    [[nodiscard]] bool IsSharingConversation() const noexcept;
    // Member: whether a conversation the player starts with apNpc should open on the leader's game instead (the leader is
    // within kRange of them, and the server knows them). Main thread.
    [[nodiscard]] bool CanMoveToLeader(const Actor* apNpc) const noexcept;
    // Member: asks the leader's game to open the conversation with apNpc (after CanMoveToLeader). Main thread.
    void MoveToLeader(const Actor* apNpc) noexcept;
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
    // Forgets the conversation (the sequence numbers keep counting).
    void ClearConversationLocked() noexcept;
    void HandleStartRequest(const StartRequest& acRequest) noexcept;
    [[nodiscard]] LeaderAction CheckVotesLocked() noexcept;
    // Picks from the votes, and writes a split vote's result to the chat lines.
    [[nodiscard]] uint32_t PickTopicLocked() noexcept;
    // The party settled on aTopicIndex. A vote's pick (aShow) is shown in gold on every menu for kPickShowSeconds, then
    // played; otherwise it plays on the next update. aPlay false: the game is already playing it (the leader's own click).
    void SettlePickLocked(uint32_t aTopicIndex, bool aShow, bool aPlay) noexcept;
    [[nodiscard]] bool HasEveryoneVotedLocked(const Vector<uint32_t>& acVoters) const noexcept;
    void RecordVoteTimeLocked() noexcept;
    void RefreshVoteListsLocked() noexcept;
    [[nodiscard]] const DialogueTopic* FindTopicLocked(uint32_t aTopicIndex) const noexcept;
    void NoticeLocked(String aText) noexcept;
    // Ends the turn: votes that come in for it now are stale.
    void CloseTurnLocked() noexcept;

    // Member
    void UpdateMember(double aDelta, bool aMirrorOpen) noexcept;
    // Notices the menu opening or going away (the UI creates and frees it).
    [[nodiscard]] bool TrackMirror() noexcept;
    void ApplyToMirror(bool aFull) noexcept;
    void SendVote(uint8_t aKind, uint32_t aSeq, uint32_t aValue) noexcept;
    void ReportSpeechcraft(double aDelta) noexcept;

    // The party overlay (STR_PartyDialogue.swf) in a dialogue menu's movie: the leader's own menu or the member's party
    // menu. Its state is one string (see the .swf's source, Tools/PartyDialogueOverlay).
    [[nodiscard]] String BuildOverlayState(const DialogueSnapshot& acSnapshot, uint32_t aLeaderId) const noexcept;
    // Overlay reports, by where they come from.
    void OnLeaderHover(int32_t aTopicIndex) noexcept;
    void OnLeaderIdle(bool aIdle) noexcept;
    void OnMirrorHover(int32_t aTopicIndex) noexcept;
    void OnMirrorIdle(bool aIdle) noexcept;
    // Marks the topics whose line moves a quest along, from the dialogue menu's options (the game holds their lock while
    // it fills the menu, which is when this runs).
    void MarkQuestTopicsLocked(Vector<DialogueTopic>& aTopics) noexcept;
    // Reads Data/SkyrimTogetherReborn/QuestLines/*.txt once: "<plugin> <form ID within it>" per line.
    void LoadQuestLinesLocked() noexcept;
    // Loads the overlay into apMovie if it isn't there, and sends it m_overlayWanted when that changed. Main thread.
    void PushOverlay(void* apMovie, double aDelta) noexcept;
    // Plays the pick on the menu as a click would (its animation); the game plays the topic itself.
    void PlayOnOverlay(void* apMovie, uint32_t aTopicIndex) noexcept;
    // Moves the player's own conversation to the leader's game if it offers a story topic.
    void CheckLocalConversation() noexcept;
    // The leader's character as this game shows it, or null when it isn't loaded here.
    [[nodiscard]] const Actor* FindLeaderActor() const noexcept;
    // The leader's character, as this game shows it, within kRange of apNpc.
    [[nodiscard]] bool IsLeaderNear(const Actor* apNpc) const noexcept;
    void UpdateOwnConversation() noexcept;
    // Writes lines to STR's chat.
    void PostToChat(const Vector<String>& acLines) noexcept;
    // A menu of the player's own is open (a shop, a container, a conversation of their own): the party's menu waits for
    // it to close. The player stays in the conversation meanwhile.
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
    // Topic index each player's selection is on this turn, by player id.
    Map<uint32_t, uint32_t> m_hovers{};
    TiltedPhoques::Set<uint32_t> m_idlePlayers{};
    // Form IDs of the lines that move a quest along.
    TiltedPhoques::Set<uint32_t> m_questLines{};
    bool m_questLinesLoaded{false};
    // Seconds before m_pendingAction runs (a pick is shown in gold first).
    double m_actionDelay{0.0};
    // The leader clicked and the click is held for the vote.
    bool m_leaderHoldsTopic{false};
    bool m_leaderHoldsSkip{false};
    // A topic of this turn was played; the turn stays closed until the next list of topics.
    bool m_turnClosed{false};
    // The held click needs the menu to accept another one (the leader may change their pick).
    bool m_allowClick{false};
    LeaderAction m_pendingAction{};
    Clock::time_point m_listShownAt{};
    Vector<String> m_notices{};
    uint32_t m_speakerFormId{0};
    // The vendor the leader is talking to, so it's logged once.
    uint32_t m_vendorFormId{0};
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
    // We're taking the menu down because the conversation ended.
    bool m_closingMirror{false};
    double m_busyCooldown{0.0};
    bool m_busy{false};
    // The player's own conversation got a new topic list to check.
    bool m_checkLocalConversation{false};
    // The own conversation already moved to the leader, so it isn't sent twice.
    uint32_t m_routedFormId{0};
    // A conversation the player asked the leader's game to open (MoveToLeader), and when: if the menu doesn't open in
    // time, the player is told.
    uint32_t m_moveRequestFormId{0};
    Clock::time_point m_moveRequestedAt{};
    // Until when the party menu stays closed after the player stepped out of it (OnMirrorStepOut).
    Clock::time_point m_stepOutUntil{};
    // Votes sent and not yet seen in a snapshot: (turn or line, when).
    std::optional<std::pair<uint32_t, Clock::time_point>> m_topicVoteSent{};
    std::optional<std::pair<uint32_t, Clock::time_point>> m_skipVoteSent{};
    // Profiling: the counters at the start of the current window, see LogProfile.
    Stats m_profileWindowStart{};
    double m_profileCooldown{0.0};
    Vector<uint8_t> m_measureBuffer{};
    // The overlay in the current menu's movie (main thread): what it should show, what it was last sent, and the loads tried.
    struct Overlay
    {
        void* pMovie{nullptr};
        String Sent{};
        bool Ready{false};
        uint32_t Loads{0};
        double RetryIn{0.0};
    };
    Overlay m_overlay{};
    String m_overlayWanted{};
    // Member: the option the player's selection is on, as last sent (turn, topic index).
    std::pair<uint32_t, uint32_t> m_hoverSent{0, UINT32_MAX};
    bool m_idleSent{false};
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
