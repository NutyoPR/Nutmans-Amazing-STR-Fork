#pragma once

#include <optional>

struct InputEvent;

/**
 * @brief Lets the player walk while the game holds them still: controls locked by a script, or a conversation.
 *
 * Only the walking comes back. The lock itself stays, so sprinting, jumping, fighting, sneaking and activating stay off.
 * The engine side and how it was checked are in the .cpp; CutsceneService decides when, and how far.
 */
namespace FreeMovement
{
// Whether the game steers the player itself (Game.SetPlayerAIDriven).
[[nodiscard]] bool IsPlayerAIDriven() noexcept;
// The player is on their feet, alive and seen through the normal first or third person camera, with no animation moving them.
[[nodiscard]] bool CanPlayerWalk() noexcept;
// The player is seated, down, or in an animation, rather than standing or walking.
[[nodiscard]] bool IsPlayerPosed() noexcept;
// Whether the player is walking this way right now. The same keys and stick also move the selection in the dialogue menu.
[[nodiscard]] bool IsMoveKeyHeld() noexcept;

// The frame's input events, before the game handles them.
void OnInput(const InputEvent* apEvents) noexcept;

// A circle on the ground the player can't walk out of.
struct Area
{
    float X{};
    float Y{};
    float Radius{};
};

// Allowed from the next input update on, inside acArea and, if given, also inside acNear. Safe from any thread.
void Allow(const Area& acArea, const std::optional<Area>& acNear) noexcept;
void Disallow() noexcept;
} // namespace FreeMovement
