#pragma once

#include <Structs/AnimationVariables.h>

#include <array>
#include <cstddef>

/**
 * @brief Blends an actor's animation variables between two snapshots, like its position.
 *
 * Someone who gets 10 snapshots a second would otherwise change speed in steps. Has no game dependencies.
 */
namespace VariableBlending
{
// Slots of FloatLookupTable in AnimationGraphDescriptor_Master_Behavior: TurnDelta, SpeedSampled, Speed, SpeedDamped and
// Pitch. Behavior mods keep these slots, see BehaviorVar::ConstructModdedDescriptor. Direction isn't in here, it wraps around.
constexpr std::array<size_t, 5> cHumanoidSlots{0, 2, 4, 7, 8};

/**
 * @param aDelta 0 is the first snapshot, 1 the second.
 * @return The second snapshot's variables, with only the given floats blended. Everything else is a state and can't be.
 */
template <size_t N>
[[nodiscard]] AnimationVariables Blend(const AnimationVariables& acFirst, const AnimationVariables& acSecond, const float aDelta, const std::array<size_t, N>& acSlots) noexcept
{
    AnimationVariables result = acSecond;
    // The behavior changed in between, its slots mean something else now
    if (acFirst.Floats.size() != acSecond.Floats.size())
        return result;

    for (const size_t cSlot : acSlots)
    {
        if (cSlot < result.Floats.size())
            result.Floats[cSlot] = acFirst.Floats[cSlot] + (acSecond.Floats[cSlot] - acFirst.Floats[cSlot]) * aDelta;
    }

    return result;
}
} // namespace VariableBlending
