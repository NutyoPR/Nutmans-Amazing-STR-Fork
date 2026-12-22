#pragma once

#include <Services/PartyDialogueCommon.h>
#include <Services/PartyDialogueOverlay.h>

#include <atomic>

struct NotifyDialogueSnapshot;

/**
 * @brief A member's side of the party's conversations, see PartyDialogueService.
 *
 * Shows the leader's snapshots in PartyDialogueMenu and sends the player's clicks to the leader as votes. Main thread only,
 * except where noted.
 */
struct PartyDialogueMember final : private PartyDialogueOverlay::Listener
{
    explicit PartyDialogueMember(PartyDialogue::Context& aContext) noexcept;
    ~PartyDialogueMember() noexcept override = default;

    TP_NOCOPYMOVE(PartyDialogueMember);

    // Starts over. aActive: this player is in a party someone else leads.
    void Reset(bool aActive) noexcept;
    // Notices the menu opening or going away (the UI creates and frees it). Every update, whatever the role: the controls
    // the menu took have to come back when it goes, also after leaving the party.
    void TrackMenu() noexcept;
    void Update(double aDelta) noexcept;
    void OnSnapshot(const NotifyDialogueSnapshot& acMessage) noexcept;

    // From the hooks on the game's own dialogue menu. Safe from any thread.
    void OnMovieCall(const char* apMethod) noexcept;

    // From PartyDialogueMenu's callbacks.
    void OnTopicClicked(uint32_t aTopicIndex) noexcept;
    void OnSkip() noexcept;
    void OnMenuClosed() noexcept;
    // Cancel (Tab) in the party menu: the menu goes away for a few seconds so the player can move (in a scene, say), then
    // opens again while the leader's conversation goes on. The player still takes part meanwhile.
    void OnStepOut() noexcept;

    // Whether a conversation the player starts with apNpc should open on the leader's game instead (the leader is within
    // range of them, and the server knows them).
    [[nodiscard]] bool CanMoveToLeader(const Actor* apNpc) const noexcept;
    // Asks the leader's game to open the conversation with apNpc (after CanMoveToLeader).
    void MoveToLeader(const Actor* apNpc) noexcept;

    // The leader's last snapshot.
    [[nodiscard]] DialogueSnapshot GetSnapshot() const noexcept;
    [[nodiscard]] bool IsMenuOpen() const noexcept;
    void LogState() const noexcept;

private:
    // From the overlay.
    void OnHover(int32_t aTopicIndex) noexcept override;
    void OnIdle(bool aIdle) noexcept override;
    void OnVoteClick(uint32_t aTopicIndex) noexcept override;

    [[nodiscard]] bool IsActive() const noexcept { return m_active.load(std::memory_order_relaxed); }
    void ApplyToMenu(bool aFull) noexcept;
    void SendVote(uint8_t aKind, uint32_t aSeq, uint32_t aValue) noexcept;
    void ReportSpeechcraft(double aDelta) noexcept;
    void TrackVoteAck(const DialogueSnapshot& acSnapshot) noexcept;
    // Moves the player's own conversation to the leader's game if it offers a story topic.
    void CheckLocalConversation() noexcept;
    void UpdateOwnConversation() noexcept;
    // The leader's character as this game shows it, or null when it isn't loaded here.
    [[nodiscard]] const Actor* FindLeaderActor() const noexcept;
    // The leader's character, as this game shows it, within range of apNpc.
    [[nodiscard]] bool IsLeaderNear(const Actor* apNpc) const noexcept;

    using Clock = PartyDialogue::Clock;

    World& m_world;
    TransportService& m_transport;
    // Guards the counters, and the leader's snapshot against GetSnapshot: only the main thread changes it.
    std::mutex& m_mutex;
    PartyDialogue::Stats& m_stats;

    std::atomic<bool> m_active{false};
    // The player's own conversation got a new topic list to check. Set by the hooks.
    std::atomic<bool> m_checkLocalConversation{false};

    // The leader's last snapshot and what the menu shows of it.
    uint32_t m_leaderId{0};
    DialogueSnapshot m_leaderSnapshot{};
    DialogueSnapshot m_shownSnapshot{};
    bool m_leaderSnapshotChanged{false};
    bool m_mirrorOpen{false};
    bool m_mirrorPrimed{false};
    bool m_mirrorRequested{false};
    // We're taking the menu down because the conversation ended.
    bool m_closingMirror{false};
    // Seconds since we asked the UI to open or close the menu, to retry or force it if nothing happens.
    double m_mirrorRequestAge{0.0};
    double m_busyCooldown{0.0};
    bool m_busy{false};
    // The own conversation already moved to the leader, so it isn't sent twice.
    uint32_t m_routedFormId{0};
    // A conversation the player asked the leader's game to open (MoveToLeader), and when: if the menu doesn't open in
    // time, the player is told.
    uint32_t m_moveRequestFormId{0};
    Clock::time_point m_moveRequestedAt{};
    // Until when the party menu stays closed after the player stepped out of it (OnStepOut).
    Clock::time_point m_stepOutUntil{};
    // Votes sent and not yet seen in a snapshot: (turn or line, when).
    std::optional<std::pair<uint32_t, Clock::time_point>> m_topicVoteSent{};
    std::optional<std::pair<uint32_t, Clock::time_point>> m_skipVoteSent{};
    // The option the player's selection is on, as last sent (turn, topic index).
    std::pair<uint32_t, uint32_t> m_hoverSent{0, UINT32_MAX};
    bool m_idleSent{false};
    // Speechcraft last reported, times 100.
    uint32_t m_reportedSpeechcraft{UINT32_MAX};
    double m_speechcraftCooldown{0.0};
    PartyDialogueOverlay m_overlay;
};
