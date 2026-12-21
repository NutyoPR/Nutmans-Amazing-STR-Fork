#pragma once

#include <array>
#include <atomic>
#include <mutex>

struct World;
struct TransportService;
struct UpdateEvent;
struct DisconnectedEvent;
struct PartyLeftEvent;
struct NotifyDialogueState;
struct Actor;

/**
 * @brief Shares who the party leader is talking to, so the leader can drive dialogue and the story.
 *
 * The leader's client watches its own conversation and reports the NPC (by server id) through
 * DialogueStateRequest. Members keep the last report and map it back to their local NPC.
 *
 * Policies on top of that state decide whether a conversation may start on this client. Each one is a small check in
 * CheckConversationStart with its own ConversationVerdict, so a fuller dialogue system can add or change them without
 * touching the hooks.
 *
 * The state is read from engine hooks, which may run off the main thread, so what they read is kept in atomics.
 * Everything else runs on the main thread.
 */
struct DialogueService
{
    DialogueService(World& aWorld, entt::dispatcher& aDispatcher, TransportService& aTransport) noexcept;
    ~DialogueService() noexcept = default;

    TP_NOCOPYMOVE(DialogueService);

    enum class ConversationVerdict : uint8_t
    {
        kAllow,
        // The leader is in a conversation with this NPC.
        kLeaderIsTalking,
        // An NPC tries to start a conversation (force-greet) with a member; only the leader is greeted.
        kLeaderIsGreeted,
        // A member talks to an NPC with the leader nearby: the leader's game opens the conversation for the party.
        kMovedToLeader,
        // A member's queued talk (it starts off the main thread, see HighProcessData::greetPending): held back until
        // the main thread has decided whether it opens here or on the leader's game.
        kAwaitingDecision,
        // A member's queued talk that went to the leader's game, or with an NPC the leader is talking to: dropped
        // here, as the engine drops one itself.
        kCancelQueuedTalk,

        kCount
    };

    // Asked by the SetDialogueWithPlayer hook before a conversation with the local player starts. Safe from any thread.
    [[nodiscard]] ConversationVerdict CheckConversationStart(const Actor* apSpeaker, bool aForceGreet) const noexcept;
    // Told by the same hook after it refused one. Safe from any thread.
    void OnConversationRefused(const Actor* apSpeaker, ConversationVerdict aVerdict) noexcept;

    // True on a party member (not the leader) while online. Safe from any thread.
    [[nodiscard]] bool IsPartyMember() const noexcept { return m_isPartyMember.load(std::memory_order_relaxed); }
    // True if the party leader is in a conversation with this local NPC. Safe from any thread.
    [[nodiscard]] bool IsLeaderTalkingTo(uint32_t aFormId) const noexcept;
    // Conversations the party never shares or moves: shopkeepers, and other players' characters. Safe from any thread.
    [[nodiscard]] static bool IsPrivateConversation(const Actor* apSpeaker) noexcept;

protected:
    void OnUpdate(const UpdateEvent& acEvent) noexcept;
    void OnDisconnected(const DisconnectedEvent& acEvent) noexcept;
    void OnPartyLeft(const PartyLeftEvent& acEvent) noexcept;
    void OnNotifyDialogueState(const NotifyDialogueState& acMessage) noexcept;

private:
    // Leader side
    void UpdateOwnConversation() noexcept;
    [[nodiscard]] uint32_t FindOwnConversationPartner() const noexcept;
    // False if the partner has no server id yet.
    [[nodiscard]] bool SendOwnConversation() const noexcept;

    // Member side
    void ResolveLeaderPartner() noexcept;
    void ReportRefusal(uint32_t aFormId, ConversationVerdict aVerdict) const noexcept;
    // A member's queued talk: what the main thread decided for it, if anything yet. Safe from any thread.
    [[nodiscard]] ConversationVerdict CheckQueuedTalk(uint32_t aFormId) const noexcept;
    // Main thread: moves the queued talk to the leader's game if it would move when the player talks directly.
    void DecideQueuedTalk(uint32_t aFormId) noexcept;
    // On the thread that runs the queued talk, from inside its start: drops it like the engine does.
    static void CancelQueuedTalk(const Actor* apSpeaker) noexcept;

    void Reset() noexcept;

    World& m_world;
    TransportService& m_transport;

    std::atomic<bool> m_isPartyMember{false};
    // The thread that runs OnUpdate, the game's main thread.
    std::atomic<uint32_t> m_mainThreadId{0};
    // Local form id of the NPC the leader is talking to, 0 if none or not loaded here.
    std::atomic<uint32_t> m_leaderPartnerFormId{0};
    // Tick of the last refusal reported per verdict, to throttle callers that retry every frame.
    std::array<std::atomic<uint64_t>, static_cast<size_t>(ConversationVerdict::kCount)> m_lastRefusalTicks{};

    // The member's queued talk the main thread decides for. The engine retries the start every AI update while it's
    // held back, so the decision is picked up by the next try.
    struct QueuedTalk
    {
        enum class State : uint8_t
        {
            kNone,
            kDeciding,
            kStayHere,
            kMoved,
        };

        uint32_t FormId{0};
        State Decision{State::kNone};
        uint64_t Tick{0};
    };
    mutable std::mutex m_queuedTalkMutex;
    mutable QueuedTalk m_queuedTalk{};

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
