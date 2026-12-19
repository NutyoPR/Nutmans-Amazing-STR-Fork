#pragma once

#include <atomic>

struct World;
struct TransportService;
struct UpdateEvent;
struct DisconnectedEvent;
struct PartyLeftEvent;
struct NotifyDialogueState;

/**
 * @brief Shares who the party leader is talking to, so the leader can drive dialogue and the story.
 *
 * The leader's client watches its own conversation and reports the NPC (by server id) through
 * DialogueStateRequest. Members keep the last report and map it back to their local NPC.
 *
 * The state is read from engine hooks, which may run off the main thread, so what they read is kept in atomics.
 * Everything else runs on the main thread.
 */
struct DialogueService
{
    DialogueService(World& aWorld, entt::dispatcher& aDispatcher, TransportService& aTransport) noexcept;
    ~DialogueService() noexcept = default;

    TP_NOCOPYMOVE(DialogueService);

    // True on a party member (not the leader) while online. Safe from any thread.
    [[nodiscard]] bool IsPartyMember() const noexcept { return m_isPartyMember.load(std::memory_order_relaxed); }
    // True if the party leader is in a conversation with this local NPC. Safe from any thread.
    [[nodiscard]] bool IsLeaderTalkingTo(uint32_t aFormId) const noexcept;

protected:
    void OnUpdate(const UpdateEvent& acEvent) noexcept;
    void OnDisconnected(const DisconnectedEvent& acEvent) noexcept;
    void OnPartyLeft(const PartyLeftEvent& acEvent) noexcept;
    void OnNotifyDialogueState(const NotifyDialogueState& acMessage) noexcept;

private:
    // Leader side
    void UpdateOwnConversation() noexcept;
    [[nodiscard]] uint32_t FindOwnConversationPartner() const noexcept;
    void SendOwnConversation() const noexcept;

    // Member side
    void ResolveLeaderPartner() noexcept;

    void Reset() noexcept;

    World& m_world;
    TransportService& m_transport;

    std::atomic<bool> m_isPartyMember{false};
    // Local form id of the NPC the leader is talking to, 0 if none or not loaded here.
    std::atomic<uint32_t> m_leaderPartnerFormId{0};

    // Leader: the NPC we last reported, by local form id.
    uint32_t m_ownPartnerFormId{0};
    // Leader: party size at the last report, to update members who join mid-conversation.
    size_t m_reportedPartySize{0};
    // Member: the leader's partner by server id, as reported. It's looked up locally again every so often,
    // because the NPC can load or unload here at any time.
    std::optional<uint32_t> m_leaderPartnerServerId{};
    double m_resolveCooldown{0.0};
    // Leader seen at the last update; a new leader starts from a clean state.
    uint32_t m_lastLeaderId{0};
    bool m_wasLeader{false};

    entt::scoped_connection m_updateConnection;
    entt::scoped_connection m_disconnectedConnection;
    entt::scoped_connection m_partyLeftConnection;
    entt::scoped_connection m_dialogueStateConnection;
};
