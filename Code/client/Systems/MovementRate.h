#pragma once

#include <cstddef>
#include <vector>

/**
 * @brief Picks how often this client sends each of its actors' movement.
 *
 * Every actor has a minimum rate, about 30 per second for players, mounts and actors in combat and 10 for the rest. What is
 * left of the bandwidth budget goes to the actors other players can see best: first everyone nearby gets 30, then 60.
 * Has no game dependencies. Times are in ms.
 */
namespace MovementRate
{
// Time between snapshots. They go out on the first frame that is at least this late, so these are a little below 60, 30 and
// 10 per second to not miss a frame at 60 fps.
constexpr double cFullInterval = 14.0;
constexpr double cHalfInterval = 30.0;
constexpr double cLowInterval = 90.0;

// A GameNetworkingSockets connection sends 128 KB/s at most unless the ping is very low, and queues what doesn't fit.
// This leaves room for everything else.
constexpr size_t cBudgetBytes = 96 * 1024;
// A humanoid's snapshot takes ~125 bytes, the rest is its share of the packet
constexpr size_t cSnapshotBytes = 140;

// In game units, to the nearest other player
constexpr float cFullRateDistance = 2048.f;
constexpr float cHalfRateDistance = 4096.f;

// A rate is kept for at least this long before it's lowered, remote playback changes speed for a moment when it does
constexpr double cHoldTime = 3000.0;

// Someone who hasn't moved for this long is part of the background, like a shopkeeper, and gets the minimum rate
constexpr double cRestTime = 10000.0;

// Kept for each actor this client owns
struct State
{
    double LastMoved{};
    // At the minimum rate only for standing still, so it has to end as soon as the actor moves
    bool IsResting{};
    double Interval{cLowInterval};
    double ChangedAt{};
    double LastSent{};
};

struct Candidate
{
    State* pState{};
    // To the nearest other player
    float Distance{};
    // A player, or a mount
    bool IsPlayer{};
    bool IsInCombat{};
    // Watched from anywhere in the scene, so it counts as close
    bool IsInScene{};
    bool IsMoving{};
    bool IsDead{};
};

// The longest interval an actor is ever sent at
[[nodiscard]] double GetMinimumRateInterval(bool aIsPlayer, bool aIsInCombat) noexcept;

/**
 * @param aOtherPlayers How many other players are around, each receives this client's actors and those of the others.
 * @param aIsCongested Whether data is queueing up on the connection, everything then gets its minimum rate.
 */
void Assign(std::vector<Candidate>& aCandidates, size_t aOtherPlayers, bool aIsCongested, double aNow) noexcept;

// Whether the actor's next snapshot is due. aMinimumRateInterval applies right away, e.g. when a fight starts, and so does
// a resting actor starting to move.
[[nodiscard]] bool IsDue(const State& acState, double aMinimumRateInterval, bool aHasMoved, double aNow) noexcept;
} // namespace MovementRate
