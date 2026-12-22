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

// The owner has this NPC dead, so its copy can't stay essential or protected: the engine refuses to kill it then. Scripts
// end that on the owner's client only. The flags stay off: the engine turns a dying essential actor back into a downed one.
inline void Kill(Actor* apActor) noexcept
{
    if (apActor->GoesDown())
    {
        spdlog::info("NPC {:X} is essential or protected here but has to die, it can now", apActor->formID);
        apActor->SetMortal();
    }
    // KillImpl does nothing to an actor that is down. The game's own script kill gets it up first too.
    if (apActor->actorState.IsEssentialDown())
        apActor->SetLifeState(0);
    apActor->Kill();
}

// Follows the owner's health down and up again. The life state alone does it: KillImpl would play the death action first.
inline void UpdateDown(Actor* apActor, const float aHealth) noexcept
{
    if (apActor->IsDead())
        return;

    if (aHealth <= 0.f && apActor->GoesDown() && !apActor->actorState.IsBleedingOut())
        apActor->SetLifeState(ActorState::kEssentialDown);
    // The engine gets it up at 1 health too.
    else if (aHealth >= 1.f && apActor->actorState.IsEssentialDown())
        apActor->SetLifeState(0);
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
