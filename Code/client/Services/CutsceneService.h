#pragma once

#include <Games/Primitives.h>

#include <atomic>
#include <chrono>

struct World;
struct UpdateEvent;
struct TransportService;
struct NotifyCutsceneState;
struct BGSScene;

/**
 * @brief Keeps the party together, and out of each other's way, while the game holds them.
 *
 * - Locked in place (controls taken away, or in a conversation): the player may still walk a few steps around where it began,
 *   see FreeMovement.
 * - Steered by the game (Game.SetPlayerAIDriven, how Enderal moves and poses the player in its cutscenes): the other party
 *   members aren't drawn on this game and don't collide, so that the scene looks as it does alone.
 *
 * Both only look at this game's own player, so nothing is sent for them.
 *
 * - In a scene that steers the leader: the leader's game reports which phase the scene is in. A member far from the leader is
 *   brought to them, and a member whose scene is still in an earlier phase is put on their mark, so that it goes on too. A
 *   leader who can't reach their own mark is put on it after a while.
 */
struct CutsceneService
{
    CutsceneService(World& aWorld, entt::dispatcher& aDispatcher, TransportService& aTransport) noexcept;
    ~CutsceneService() noexcept = default;

    TP_NOCOPYMOVE(CutsceneService);

    // The game is steering this player, and the party is hidden.
    [[nodiscard]] bool IsHidingParty() const noexcept { return m_hidingParty; }

    // Told when a conversation on this game starts, with the NPC if they walked up to the player, or 0. Safe from any thread.
    void OnConversationStart(uint32_t aGreeterFormId) noexcept { m_greeterFormId = aGreeterFormId; }

private:
    // What was changed on another player's copy, to put back only that.
    struct HiddenCopy
    {
        bool Drawn{false};
        bool Collides{false};
    };

    // The leader's scene, as last reported.
    struct LeaderScene
    {
        uint32_t PlayerId{};
        uint32_t FormId{};
        uint32_t Phase{};
        uint32_t CellId{};
        uint32_t WorldSpaceId{};
        NiPoint3 Position{};
        // Whether this player was brought to the leader already, or was close enough.
        bool Gathered{};
    };

    void OnUpdate(const UpdateEvent&) noexcept;
    void OnNotifyCutsceneState(const NotifyCutsceneState& acMessage) noexcept;
    void UpdateLeader(bool aSteered) noexcept;
    void UpdateMember() noexcept;
    void ReportScene(uint32_t aFormId, uint32_t aPhase) noexcept;
    void GatherAtLeader() noexcept;
    void CatchUp(BGSScene* apScene) noexcept;
    // Once for each phase. Returns whether the player had their time to finish there since.
    bool PutOnMark(BGSScene* apScene, const char* acpReason) noexcept;
    void ResetScenes() noexcept;
    void UpdateWalking(bool aSteered) noexcept;
    void StopWalking(const char* acpReason) noexcept;
    void HideParty() noexcept;
    void ShowParty() noexcept;
    static void ShowCopy(uint32_t aFormId, const HiddenCopy& acCopy) noexcept;

    World& m_world;
    TransportService& m_transport;

    // Leader: the scene and phase the members were told last.
    uint32_t m_reportedScene{0};
    uint32_t m_reportedPhase{0};
    // Leader: where they were when they last got anywhere, and since when.
    NiPoint3 m_progressPosition{};
    std::chrono::steady_clock::time_point m_progressTime{};

    // Member: what the leader reported last. No FormId if there's nothing to follow.
    LeaderScene m_leaderScene;

    // The scene phase this player was put on their mark in, and when.
    uint32_t m_markScene{0};
    uint32_t m_markPhase{0};
    std::chrono::steady_clock::time_point m_markTime{};

    // Where the player was when the game locked them in place.
    float m_originX{0.f};
    float m_originY{0.f};
    // An NPC who walked up to the player ends the talk once they're too far apart, and then starts it all over: how far the
    // player may be from them. See UpdateWalking.
    float m_greeterDistance{0.f};
    std::atomic<uint32_t> m_greeterFormId{0};
    bool m_locked{false};
    bool m_walking{false};

    // Read by the name tags, which may draw on another thread.
    std::atomic<bool> m_hidingParty{false};
    Map<uint32_t, HiddenCopy> m_hidden;

    entt::scoped_connection m_updateConnection;
    entt::scoped_connection m_cutsceneStateConnection;
};
