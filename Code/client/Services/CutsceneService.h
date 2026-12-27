#pragma once

#include <atomic>

struct World;
struct UpdateEvent;

/**
 * @brief Keeps party members out of each other's way while the game holds them.
 *
 * - Locked in place (controls taken away, or in a conversation): the player may still walk a few steps around where it began,
 *   see FreeMovement.
 * - Steered by the game (Game.SetPlayerAIDriven, how Enderal moves and poses the player in its cutscenes): the other party
 *   members aren't drawn on this game and don't collide, so that the scene looks as it does alone.
 *
 * Both only look at this game's own player, so nothing is sent.
 */
struct CutsceneService
{
    CutsceneService(World& aWorld, entt::dispatcher& aDispatcher) noexcept;
    ~CutsceneService() noexcept = default;

    TP_NOCOPYMOVE(CutsceneService);

    // The game is steering this player, and the party is hidden.
    [[nodiscard]] bool IsHidingParty() const noexcept { return m_hidingParty; }

private:
    // What was changed on another player's copy, to put back only that.
    struct HiddenCopy
    {
        bool Drawn{false};
        bool Collides{false};
    };

    void OnUpdate(const UpdateEvent&) noexcept;
    void UpdateWalking(bool aSteered) noexcept;
    void StopWalking(const char* acpReason) noexcept;
    void HideParty() noexcept;
    void ShowParty() noexcept;
    static void ShowCopy(uint32_t aFormId, const HiddenCopy& acCopy) noexcept;

    World& m_world;

    // Where the player was when the game locked them in place.
    float m_originX{0.f};
    float m_originY{0.f};
    bool m_locked{false};
    bool m_walking{false};

    // Read by the name tags, which may draw on another thread.
    std::atomic<bool> m_hidingParty{false};
    Map<uint32_t, HiddenCopy> m_hidden;

    entt::scoped_connection m_updateConnection;
};
