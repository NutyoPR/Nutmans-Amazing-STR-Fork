#include <Havok/bhkCharacterController.h>

bool bhkCharacterController::UpdateStepTiming(float aMovementDeltaTime) noexcept
{
    // Same physics timestep used by the native rigid-body controller movement path
    POINTER_SKYRIMSE(float, s_physicsDeltaTime, 389089);
    return stepInfo.UpdateDeltaTime(*s_physicsDeltaTime.Get(), aMovementDeltaTime);
}

bool bhkCharacterController::SetCollides(const bool aCollides) noexcept
{
    // Checked in the 1.7.104 executable with Ghidra, not compared with 1.6.1170. Virtual functions 8 and 9 read and write the
    // body's collision filter info, for both kinds of controller (proxy 141098b80 and 141098c10, rigid body 14109b270 and
    // 14109b320). bhkCollisionFilter (14107c870) lets a pair through when either one's info has bit 14 set.
    using TGetFilterInfo = uint32_t*(bhkCharacterController*, uint32_t*);
    using TSetFilterInfo = void(bhkCharacterController*, uint32_t);
    constexpr uint32_t kNoCollision = 1 << 14;

    void* const* pVtable = *reinterpret_cast<void* const* const*>(this);
    uint32_t info = 0;
    reinterpret_cast<TGetFilterInfo*>(pVtable[8])(this, &info);

    const uint32_t cWanted = aCollides ? info & ~kNoCollision : info | kNoCollision;
    // 0 is what the game answers when the body isn't there yet.
    if (info == 0 || cWanted == info)
        return false;

    reinterpret_cast<TSetFilterInfo*>(pVtable[9])(this, cWanted);
    return true;
}
