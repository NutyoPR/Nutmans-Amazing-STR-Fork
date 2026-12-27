#include <TiltedOnlinePCH.h>

#include <Games/References.h>

#include <Forms/BGSAction.h>
#include <Forms/TESIdleForm.h>

#include <Structs/ActionEvent.h>

#include <Games/Animation/ActorMediator.h>
#include <Games/Animation/TESActionData.h>

#include <Misc/BSFixedString.h>
#include <DefaultObjectManager.h>

#include <World.h>

TP_THIS_FUNCTION(TPerformAction, uint8_t, ActorMediator, TESActionData* apAction);
static TPerformAction* RealPerformAction;

// TODO: make scoped override
thread_local bool g_forceAnimation = false;
// Result of the last action the game performed while g_forceAnimation was set (-1: none).
thread_local int g_forcedActionResult = -1;

namespace
{
// The game kills an actor through these actions, they take its body from its dying pose into its ragdoll.
bool IsDeathAction(const BGSAction* apAction) noexcept
{
    if (!apAction)
        return false;

    const auto& objects = DefaultObjectManager::Get();
    return apAction == objects.actionDeath || apAction == objects.actionDeathWait || apAction == objects.actionRagdollInstant;
}
} // namespace

// ActionActivate in Skyrim.esm (default object 0x37)
constexpr uint32_t kActionActivateId = 0x13009;

static bool IsMountRef(TESObjectREFR* apRef) noexcept
{
    auto* pActor = Cast<Actor>(apRef);
    return pActor && pActor->IsMount();
}

// An NPC can try the same idle every frame: one line per NPC and idle every 5 seconds.
static bool ShouldLogRefusedIdle(const ActionEvent& acAction) noexcept
{
    static std::mutex s_lock;
    static TiltedPhoques::Map<uint64_t, uint64_t> s_loggedAt;

    std::scoped_lock lock(s_lock);
    uint64_t& loggedAt = s_loggedAt[(static_cast<uint64_t>(acAction.ActorId) << 32) | acAction.IdleId];
    if (loggedAt != 0 && acAction.Tick < loggedAt + 5000)
        return false;

    loggedAt = acAction.Tick;
    return true;
}

uint8_t TP_MAKE_THISCALL(HookPerformAction, ActorMediator, TESActionData* apAction)
{
    // Action data without an action form (or actor) can't be described to the other players, so it isn't sent. The
    // engine makes it for actions whose default object Skyrim.esm leaves empty, like "Action Waterwalk Start" (AWWS,
    // default object 111, read by 37348). Reading its form ID here crashed the leader's game when an NPC in Enderal's
    // MQ05 jail cell started water walking on 2026-12-20. A remote copy still ignores its own actions, like below.
    if (!apAction || !apAction->actor || !apAction->action)
    {
        if (apAction && apAction->actor && apAction->actor->GetExtension()->IsRemote() && !g_forceAnimation)
            return 0;

        const uint8_t cResult = TiltedPhoques::ThisCall(RealPerformAction, apThis, apAction);
        if (g_forceAnimation)
            g_forcedActionResult = cResult;
        return cResult;
    }

    auto pActor = apAction->actor;
    const auto pExtension = pActor->GetExtension();

    if (!pExtension->IsRemote() || g_forceAnimation)
    {
        ActionEvent action;
        action.State1 = pActor->actorState.flags1;
        action.State2 = pActor->actorState.flags2;
        action.Type = apAction->unkInput | (apAction->someFlag ? 0x4 : 0);
        action.Tick = World::Get().GetTick();
        action.ActorId = pActor->formID;
        action.ActionId = apAction->action->formID;
        action.TargetId = apAction->target ? apAction->target->formID : 0;

        pActor->SaveAnimationVariables(action.Variables);

        // The game only asks whether the actor could play the action. A yes changes the flag during the call, but nothing
        // plays (38949), the game performs the action afterwards.
        const bool cIsQuestion = apAction->someFlag == BGSActionData::kTransitionNoAnimation;

        const auto res = TiltedPhoques::ThisCall(RealPerformAction, apThis, apAction);

        if (g_forceAnimation)
            g_forcedActionResult = res;

        // spdlog::debug("Action event name: {}, target name: {}", apAction->eventName.AsAscii(), apAction->targetEventName.AsAscii());

        // Mounting performs ActionActivate on the mount (MountInteraction 40351). When it fails nothing is linked and the
        // engine starts the mount package again (39637, 39669), so replaying a failed try would start the animation on the
        // remote copy before the real climb
        if (!res && apAction->action && apAction->action->formID == kActionActivateId && !g_forceAnimation && (pActor->IsMount() || IsMountRef(*apAction->target)))
            return res;

        // A copy would perform the question: scene NPCs are asked to stop their idle hundreds of times a second, and
        // KillImpl's question ragdolled NPCs that only went down.
        if (cIsQuestion || g_forceAnimation)
            return res;

        action.EventName = apAction->eventName.AsAscii();
        action.TargetEventName = apAction->targetEventName.AsAscii();
        action.IdleId = apAction->idleForm ? apAction->idleForm->formID : 0;

        if (action.EventName.starts_with("pa_"))
            spdlog::info("Paired animation {} of local actor {:X} with {:X}, accepted: {}", action.EventName.c_str(), action.ActorId, action.TargetId, res);

        // An idle this game refused didn't play here, so copies mustn't play it: one of them can be in a state that takes it.
        constexpr uint32_t cActionIdleId = 0x13002;
        if (!res && action.ActionId == cActionIdleId && action.IdleId != 0 && !pExtension->IsPlayer() && !pActor->IsMount())
        {
            if (pActor->GoesDown() && ShouldLogRefusedIdle(action))
                spdlog::info("Idle {} ({:X}) of local NPC {:X} refused, not sent", action.EventName.c_str(), action.IdleId, action.ActorId);
            return res;
        }

        // Save for later
        if (res)
        {
            pExtension->LatestAnimation = action;
        }

        World::Get().GetRunner().Trigger(action);

        return res;
    }

    // A remote NPC's copy dies here: from Kill() when its owner has it dead, or from a local killing blow. Its death
    // actions have to reach its behavior graph, or it is dead but stays kneeling or on its feet instead of falling.
    // They're not sent, every client kills its own copy. Players keep their own death flow.
    if (!pExtension->IsPlayer() && IsDeathAction(apAction->action))
    {
        const uint8_t cResult = TiltedPhoques::ThisCall(RealPerformAction, apThis, apAction);
        spdlog::info("Death action {:X} on remote NPC {:X}, accepted: {}", apAction->action->formID, pActor->formID, cResult);
        return cResult;
    }

    return 0;
}

ActorMediator* ActorMediator::Get() noexcept
{
    POINTER_SKYRIMSE(ActorMediator*, s_actorMediator, 403567);

    return *(s_actorMediator.Get());
}

bool ActorMediator::PerformAction(TESActionData* apAction) noexcept
{
    const auto res = TiltedPhoques::ThisCall(RealPerformAction, this, apAction);

    return res != 0;
}

bool ActorMediator::ForceAction(TESActionData* apAction) noexcept
{
    TP_THIS_FUNCTION(TAnimationStep, uint8_t, ActorMediator, TESActionData*);
    using TApplyAnimationVariables = void*(void*, TESActionData*);

    POINTER_SKYRIMSE(TApplyAnimationVariables, ApplyAnimationVariables, 39004);
    POINTER_SKYRIMSE(TAnimationStep, PerformComplexAction, 38953);
    POINTER_SKYRIMSE(void*, qword_142F271B8, 403566);

    uint8_t result = 0;

    auto pActor = static_cast<Actor*>(apAction->actor);
    if (pActor)
    {
        result = TiltedPhoques::ThisCall(PerformComplexAction, this, apAction);

        ApplyAnimationVariables(*qword_142F271B8.Get(), apAction);
    }

    return result;
}

ActionInput::ActionInput(uint32_t aParam1, Actor* apActor, BGSAction* apAction, TESObjectREFR* apTarget)
{
    // skip vtable as we never use this directly
    actor = apActor;
    target = apTarget;
    action = apAction;
    unkInput = aParam1;
}

void ActionInput::Release()
{
    actor.Release();
    target.Release();
}

ActionOutput::ActionOutput()
    : eventName("")
    , targetEventName("")
{
    // skip vtable as we never use this directly

    result = 0;
    targetIdleForm = nullptr;
    idleForm = nullptr;
    unk1 = 0;
}

void ActionOutput::Release()
{
    eventName.Release();
    targetEventName.Release();
}

BGSActionData::BGSActionData(uint32_t aParam1, Actor* apActor, BGSAction* apAction, TESObjectREFR* apTarget)
    : ActionInput(aParam1, apActor, apAction, apTarget)
{
    // skip vtable as we never use this directly
    someFlag = 0;
}

TESActionData::TESActionData(uint32_t aParam1, Actor* apActor, BGSAction* apAction, TESObjectREFR* apTarget)
    : BGSActionData(aParam1, apActor, apAction, apTarget)
{
    POINTER_SKYRIMSE(void*, s_vtbl, 188603);

    someFlag = false;

    *reinterpret_cast<void**>(this) = s_vtbl.Get();
}

TESActionData::~TESActionData()
{
    ActionOutput::Release();
    ActionInput::Release();
}

static TiltedPhoques::Initializer s_animationHook(
    []()
    {
        POINTER_SKYRIMSE(TPerformAction, performAction, 38949);

        RealPerformAction = performAction.Get();

        TP_HOOK(&RealPerformAction, HookPerformAction);
    });
