#pragma once

#include <Services/PartyDialogueCommon.h>
#include <Services/PartyDialogueOverlay.h>

#include <random>

struct NotifyDialogueVote;
struct GFxValue;

/**
 * @brief The leader's side of the party's conversations, see PartyDialogueService.
 *
 * Copies what the game's dialogue menu shows into a snapshot, sends it to the party, counts the votes and plays what they
 * settle on. The menu's hooks can run off the main thread, so the state they share with it is behind the context's mutex
 * (the functions named ...Locked need it held).
 */
struct PartyDialogueLeader final : private PartyDialogueOverlay::Listener
{
    explicit PartyDialogueLeader(PartyDialogue::Context& aContext) noexcept;
    ~PartyDialogueLeader() noexcept override = default;

    TP_NOCOPYMOVE(PartyDialogueLeader);

    // Starts over. aActive: this player leads a party.
    void Reset(bool aActive) noexcept;
    void Update(double aDelta) noexcept;
    void OnVote(const NotifyDialogueVote& acMessage) noexcept;

    // From the dialogue menu's hooks. Safe from any thread.
    void OnMovieCall(const char* apMethod, const GFxValue* apArgs, uint32_t aCount) noexcept;
    // False holds the click back for the vote. When true, aPlayIndex is the topic to play.
    [[nodiscard]] bool OnTopicClicked(uint32_t aTopicIndex, uint32_t& aPlayIndex) noexcept;
    // False holds the skip back for the vote.
    [[nodiscard]] bool OnSkip() noexcept;
    // Tab in the menu. False keeps the menu open: the party has to answer.
    [[nodiscard]] bool OnCancel() noexcept;
    // From the GetActorValue condition hook: replaces the player's Speechcraft with the party's average while the game
    // checks dialogue conditions with others taking part. The real skill is never changed. Safe from any thread.
    void AdjustSpeechCheck(double& aValue) noexcept;

    // What was last sent.
    [[nodiscard]] DialogueSnapshot GetSnapshot() const noexcept;
    // Whether the conversation on screen is the party's (others take part), so its lines need no echo in chat.
    [[nodiscard]] bool IsSharingConversation() const noexcept;
    void LogState() const noexcept;

private:
    // A member asked for a conversation with an NPC.
    struct StartRequest
    {
        uint32_t FormId{};
        uint32_t PlayerId{};
    };

    // Something the game has to do once the vote allows it.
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

    // From the overlay.
    void OnHover(int32_t aTopicIndex) noexcept override;
    void OnIdle(bool aIdle) noexcept override;
    void OnVoteClick(uint32_t aTopicIndex) noexcept override;

    void UpdateParticipants(const Actor* apSpeaker) noexcept;
    // Party members within range of apCenter, the local player first.
    [[nodiscard]] Vector<uint32_t> FindPlayersInRange(const Actor* apCenter) const noexcept;
    void EndConversation() noexcept;
    void HandleStartRequest(const StartRequest& acRequest) noexcept;

    // Forgets the conversation (the sequence numbers keep counting).
    void ClearConversationLocked() noexcept;
    // A new line: skips asked for the one before are moot.
    void StartLineLocked() noexcept;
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
    // aTopicIndex: UINT32_MAX for none.
    void SetHoverLocked(uint32_t aPlayerId, uint32_t aTopicIndex) noexcept;
    void SetIdleLocked(uint32_t aPlayerId, bool aIdle) noexcept;
    // Ends the turn: votes that come in for it now are stale.
    void CloseTurnLocked() noexcept;

    using Clock = PartyDialogue::Clock;

    World& m_world;
    TransportService& m_transport;
    std::mutex& m_mutex;
    PartyDialogue::Stats& m_stats;

    bool m_active{false};
    // What the dialogue menu shows, plus the votes; sent to the party when m_dirty.
    DialogueSnapshot m_snapshot{};
    bool m_dirty{false};
    // Topic index each player picked this turn, by player id.
    Map<uint32_t, uint32_t> m_topicVotes{};
    TiltedPhoques::Set<uint32_t> m_skipVotes{};
    // Topic index each player's selection is on this turn, by player id.
    Map<uint32_t, uint32_t> m_hovers{};
    TiltedPhoques::Set<uint32_t> m_idlePlayers{};
    // Seconds before m_pendingAction runs (a pick is shown in gold first).
    double m_actionDelay{0.0};
    // The leader clicked and the click is held for the vote.
    bool m_leaderHoldsTopic{false};
    bool m_leaderHoldsSkip{false};
    // A topic of this turn was played; the turn stays closed until the next list of topics.
    bool m_turnClosed{false};
    // The game hid the exit button with the last list of topics and has no reaction to leaving it (Walk Away): the line
    // wants one of these answers.
    bool m_mustAnswer{false};
    // The held click needs the menu to accept another one (the leader may change their pick).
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
    // Party size when the snapshot was last checked, to update members who join mid-conversation.
    size_t m_partySize{0};
    // For the summary logged when a conversation ends.
    Clock::time_point m_conversationStartedAt{};
    PartyDialogue::Stats m_statsAtStart{};
    std::mt19937 m_random{std::random_device{}()};

    // Main thread only from here.
    // The vendor the leader is talking to, so it's logged once.
    uint32_t m_vendorFormId{0};
    PartyDialogueOverlay m_overlay;
};
