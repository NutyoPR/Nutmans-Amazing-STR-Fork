#pragma once

#include <Games/References.h>
#include <AI/AIProcess.h>

namespace RemoteDeathSystem
{
inline bool CanKill(Actor* apActor) noexcept
{
    // SE 1.6.1170 KillImpl (37896) requires a high process and loaded body for its physical death path.
    // AIProcess::movementType is the existing name for the process-level byte at 0x137 (high == 0).
    return apActor && apActor->currentProcess && apActor->currentProcess->movementType == 0 &&
           apActor->currentProcess->middleProcess && apActor->GetNiNode() && apActor->animationGraphHolder.IsReady();
}

// Zero health only puts an essential NPC down: the engine's kill sends it into bleedout. Its owner may still bring it back
// (a boss's second phase), so its copy isn't dead until the owner's death state says so. False for any other actor.
inline bool PutDown(Actor* apActor) noexcept
{
    if (!apActor->IsEssential())
        return false;

    if (!apActor->actorState.IsBleedingOut())
    {
        spdlog::info("Remote NPC {:X} is essential and at zero health, it goes down", apActor->formID);
        apActor->Kill();
    }
    return true;
}

// The owner has this NPC dead, so its copy can't stay essential: the engine refuses to kill it then. Scripts end that on
// the owner's client only, and Papyrus' KillEssential() doesn't for a base that isn't unique.
inline void Kill(Actor* apActor) noexcept
{
    if (apActor->IsEssential())
    {
        spdlog::info("NPC {:X} is essential here but dead for its owner, it can die now", apActor->formID);
        apActor->SetEssential(false);
    }
    apActor->Kill();
}

inline void Apply(Actor* apActor, bool aIsDead) noexcept
{
    if (!apActor || apActor->GetExtension()->IsPlayer() || apActor->IsDead() == aIsDead)
        return;

    if (!aIsDead)
    {
        spdlog::info("Respawning remote NPC {:X} because its owner has it alive", apActor->formID);
        apActor->Respawn();
    }
    // A loaded body is killed right away, like on dev. CanKill() is only for bodies that spawn already dead.
    else if (apActor->GetNiNode())
    {
        spdlog::info("Applying loaded remote NPC death {:X}", apActor->formID);
        Kill(apActor);
    }
}
} // namespace RemoteDeathSystem
