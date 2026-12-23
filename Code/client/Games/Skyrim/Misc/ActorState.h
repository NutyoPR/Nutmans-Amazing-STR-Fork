#pragma once

#include <Misc/IMovementState.h>

struct ActorState : IMovementState
{
    virtual ~ActorState();

    uint32_t flags1;
    uint32_t flags2;

    bool IsWeaponDrawn() const noexcept { return (flags2 >> 5 & 7) >= 3; }

    bool IsWeaponFullyDrawn() const noexcept { return (flags2 >> 5 & 7) == 3; }

    bool IsBleedingOut() const noexcept { return (flags1 & 0x1E00000) == 0x1000000 || (flags1 & 0x1E00000) == 0xE00000; }

    static constexpr uint32_t kLifeStateMask = 0x1E00000;
    static constexpr uint32_t kEssentialDown = 7;

    // 0 alive, 1 dying, 2 dead, 7 down (essential or protected), 8 bleedout
    uint32_t GetLifeState() const noexcept { return (flags1 & kLifeStateMask) >> 21; }

    // An essential or protected actor at zero health.
    static bool IsEssentialDown(const uint32_t aFlags1) noexcept { return (aFlags1 & kLifeStateMask) == kEssentialDown << 21; }
    bool IsEssentialDown() const noexcept { return IsEssentialDown(flags1); }

    bool SetWeaponDrawn(bool aDraw) noexcept;
};
