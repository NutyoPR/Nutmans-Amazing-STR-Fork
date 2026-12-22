#pragma once

#include <Services/PartyDialogueLeader.h>
#include <Services/PartyDialogueMember.h>

#include <atomic>

struct UpdateEvent;
struct DisconnectedEvent;
struct PartyLeftEvent;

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
 * own: the leader's game opens it, and everyone in range joins (DialogueService::DecidePendingTalk). Without the leader
 * nearby the member keeps their own conversation if it only offers small talk; if it offers a story topic (IsStoryQuest
 * in PartyDialogueMember.cpp), the member is told the leader needs to be there.
 *
 * Taking part means being within kRange of the NPC: in the same worldspace outdoors, or in the same cell and on about
 * the same floor indoors. Once in, a member stays in until the conversation ends or they leave the party, and walking
 * away doesn't drop them. Tab only steps out of the menu for a few seconds (to move in a scene, say); it then opens
 * again. A member who arrives mid-conversation, or comes back, gets the latest snapshot, which is the whole state.
 *
 * PartyDialogueLeader and PartyDialogueMember do the work; this picks the one that fits the player's role, and keeps the
 * counters.
 */
struct PartyDialogueService
{
    using Stats = PartyDialogue::Stats;

    PartyDialogueService(World& aWorld, entt::dispatcher& aDispatcher, TransportService& aTransport) noexcept;
    ~PartyDialogueService() noexcept = default;

    TP_NOCOPYMOVE(PartyDialogueService);

    [[nodiscard]] PartyDialogueLeader& GetLeader() noexcept { return m_leader; }
    [[nodiscard]] PartyDialogueMember& GetMember() noexcept { return m_member; }

    // From the DialogueMenu hooks, for every call the game makes into its dialogue menu's movie. Safe from any thread.
    void OnDialogueMenuCall(const char* apMethod, const GFxValue* apArgs, uint32_t aCount) noexcept;

    [[nodiscard]] Stats GetStats() const noexcept;
    // What the leader's client last sent, or what a member's last got.
    [[nodiscard]] DialogueSnapshot GetSnapshot() const noexcept;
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
    enum class Role : uint8_t
    {
        kNone,
        kLeader,
        kMember,
    };

    void SetRole(Role aRole, uint32_t aLeaderId) noexcept;
    void LogProfile() noexcept;

    World& m_world;
    TransportService& m_transport;

    PartyDialogue::Context m_context;
    PartyDialogueLeader m_leader;
    PartyDialogueMember m_member;

    // Atomic for the debug view, which may draw on another thread.
    std::atomic<Role> m_role{Role::kNone};
    // Main thread only.
    uint32_t m_leaderId{0};
    // The counters at the start of the current profiling window, see LogProfile.
    Stats m_profileWindowStart{};
    double m_profileCooldown{0.0};

    entt::scoped_connection m_updateConnection;
    entt::scoped_connection m_disconnectedConnection;
    entt::scoped_connection m_partyLeftConnection;
    entt::scoped_connection m_snapshotConnection;
    entt::scoped_connection m_voteConnection;
};
