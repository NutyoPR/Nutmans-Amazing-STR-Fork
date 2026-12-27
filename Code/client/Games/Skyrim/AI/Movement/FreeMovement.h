#pragma once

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

// Allowed from the next input update on, within aRadius of (aX, aY). Safe from any thread.
void Allow(float aX, float aY, float aRadius) noexcept;
void Disallow() noexcept;
} // namespace FreeMovement
