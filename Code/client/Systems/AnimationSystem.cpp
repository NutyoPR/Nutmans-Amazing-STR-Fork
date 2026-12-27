#include <TiltedOnlinePCH.h>

#include <Systems/AnimationSystem.h>

#include <Games/Animation/TESActionData.h>
#include <Games/Animation/ActorMediator.h>

#include <Games/References.h>

#include <Forms/BGSAction.h>
#include <AI/AIProcess.h>
#include <Misc/MiddleProcess.h>

#include <Messages/RequestActionEvents.h>
#include <Structs/Movement.h>

#include <Components.h>
#include <World.h>

#include <Forms/TESObjectCELL.h>
#include <Forms/TESWorldSpace.h>

namespace
{
// Playback this far behind an action (ms) has more waiting than one a frame can clear, so it catches up
constexpr uint64_t kMaxActionDelay = 250;
constexpr uint32_t kMaxCatchUpActions = 16;
// An action this far ahead of playback (ms) was stamped by another clock, e.g. a previous owner's. Waiting for its tick
// would hold back everything behind it.
constexpr uint64_t kMaxActionLead = 2000;
constexpr uint64_t kLogInterval = 10000;

bool IsDue(const ActionEvent& acAction, const uint64_t aTick) noexcept
{
    return acAction.Tick <= aTick || (aTick != 0 && acAction.Tick - aTick > kMaxActionLead);
}

void LogHeldActions(RemoteAnimationComponent& aAnimationComponent, Actor* apActor, const uint64_t aTick, const uint64_t aNow) noexcept
{
    constexpr size_t cManyActions = 30;
    constexpr int64_t cLongDelay = 1000;

    const auto& actions = aAnimationComponent.TimePoints;
    if (actions.empty() || aNow < aAnimationComponent.NextQueueLogTick)
        return;

    // Replayed actions carry no tick, the ones waiting behind them do
    const auto cOldest = std::find_if(actions.begin(), actions.end(), [](const ActionEvent& acAction) { return acAction.Tick != 0; });
    const int64_t cDelay = cOldest != actions.end() ? static_cast<int64_t>(aTick) - static_cast<int64_t>(cOldest->Tick) : 0;
    const bool cIsAhead = aTick != 0 && -cDelay > static_cast<int64_t>(kMaxActionLead);
    if (actions.size() < cManyActions && (aTick == 0 || cDelay < cLongDelay) && !cIsAhead)
        return;

    aAnimationComponent.NextQueueLogTick = aNow + kLogInterval;
    spdlog::warn(
        "Copy {:X} has {} actions waiting, the first ({}, action {:X}, idle {:X}) {} ms late, {} to replay, playback started: {}, graph ready: {}", apActor->formID, actions.size(),
        actions.front().EventName.c_str(), actions.front().ActionId, actions.front().IdleId, cDelay, aAnimationComponent.ReplayCount, aTick != 0, apActor->animationGraphHolder.IsReady());
}

void LogRefused(RemoteAnimationComponent& aAnimationComponent, Actor* apActor, const ActionEvent& acAction, const uint64_t aNow) noexcept
{
    ++aAnimationComponent.RefusedCount;
    if (aNow < aAnimationComponent.NextRefusedLogTick)
        return;

    spdlog::info(
        "Copy {:X} refused {} actions, last {} (action {:X}, idle {:X}, type {})", apActor->formID, aAnimationComponent.RefusedCount, acAction.EventName.c_str(), acAction.ActionId,
        acAction.IdleId, acAction.Type);
    aAnimationComponent.RefusedCount = 0;
    aAnimationComponent.NextRefusedLogTick = aNow + kLogInterval;
}

void PlayFirstAction(World& aWorld, Actor* apActor, RemoteAnimationComponent& aAnimationComponent) noexcept
{
    auto& actions = aAnimationComponent.TimePoints;

    if (aAnimationComponent.ReplayCount > 0 && aAnimationComponent.ResetAnimationGraphForReplay)
    {
        apActor->animationGraphHolder.RevertAnimationGraphManager();
        aAnimationComponent.ResetAnimationGraphForReplay = false;
    }

    const auto& first = actions.front();

    const auto actionId = first.ActionId;
    const auto targetId = first.TargetId;

    const auto pAction = Cast<BGSAction>(TESForm::GetById(actionId));
    const auto pTarget = Cast<TESObjectREFR>(TESForm::GetById(targetId));

    // An NPC goes down and gets up with its owner's health (RemoteDeathSystem), which runs the engine's code and its
    // scripts' OnEnterBleedout. Written here, the state would skip both, and an older action would get it up again.
    const uint32_t cOwnState = apActor->actorState.flags1;
    const bool cKeepLifeState = !apActor->GetExtension()->IsPlayer() && (ActorState::IsEssentialDown(cOwnState) || ActorState::IsEssentialDown(first.State1));
    apActor->actorState.flags1 = cKeepLifeState ? (first.State1 & ~ActorState::kLifeStateMask) | (cOwnState & ActorState::kLifeStateMask) : first.State1;
    apActor->actorState.flags2 = first.State2;

    apActor->LoadAnimationVariables(first.Variables);

    aAnimationComponent.LastRanAction = first;

    // Play the animation
    TESActionData actionData(first.Type & 0x3, apActor, pAction, pTarget);
    actionData.eventName = BSFixedString(first.EventName.c_str());
    actionData.idleForm = Cast<TESIdleForm>(TESForm::GetById(first.IdleId));
    actionData.someFlag = ((first.Type & 0x4) != 0) ? 1 : 0;

    const auto result = ActorMediator::Get()->ForceAction(&actionData);
    if (!result)
        LogRefused(aAnimationComponent, apActor, first, aWorld.GetTick());
    if (AnimationSystem::IsStoryIdle(apActor, first, aAnimationComponent.LastLoggedIdleId))
        spdlog::info("Idle {} ({:X}) of remote NPC {:X} replayed, accepted: {}", first.EventName.c_str(), first.IdleId, apActor->formID, result);
    if (first.EventName.starts_with("pa_"))
        spdlog::info("Paired animation {} of remote actor {:X} with {:X} replayed, accepted: {}", first.EventName.c_str(), apActor->formID, pTarget ? pTarget->formID : 0, result);

    if (aAnimationComponent.ReplayCount > 0)
        aAnimationComponent.ReplayCount--;

    actions.pop_front();
}
} // namespace

void AnimationSystem::Update(World& aWorld, Actor* apActor, RemoteAnimationComponent& aAnimationComponent, const uint64_t aTick) noexcept
{
    const auto& actions = aAnimationComponent.TimePoints;

    LogHeldActions(aAnimationComponent, apActor, aTick, aWorld.GetTick());

    for (uint32_t played = 0; played < kMaxCatchUpActions && !actions.empty(); ++played)
    {
        const ActionEvent& cFirst = actions.front();
        if (!IsDue(cFirst, aTick))
            return;

        // One action a frame. The owner can perform more than that (it runs at a higher frame rate, or something keeps
        // retrying an idle), and the copy would fall further behind with every frame.
        if (played > 0 && (aAnimationComponent.ReplayCount > 0 || cFirst.Tick + kMaxActionDelay > aTick))
            return;

        // Animation graph not ready, keep the actions in queue and try again later
        if (!apActor->animationGraphHolder.IsReady())
            return;

        PlayFirstAction(aWorld, apActor, aAnimationComponent);
    }
}

void AnimationSystem::Setup(World& aWorld, const entt::entity aEntity) noexcept
{
    aWorld.emplace_or_replace<RemoteAnimationComponent>(aEntity);
}

void AnimationSystem::Clean(World& aWorld, const entt::entity aEntity) noexcept
{
    if (aWorld.all_of<RemoteAnimationComponent>(aEntity))
        aWorld.remove<RemoteAnimationComponent>(aEntity);
}

void AnimationSystem::AddActionsForReplay(RemoteAnimationComponent& aAnimationComponent,
                                          const ActionReplayChain& acReplay) noexcept
{
    // A replay rebuilds past state, so it is due right away rather than when playback reaches the original ticks
    for (auto action : acReplay.Actions)
    {
        action.Tick = 0;
        aAnimationComponent.TimePoints.push_back(std::move(action));
    }

    aAnimationComponent.ReplayCount = acReplay.Actions.size();
    aAnimationComponent.ResetAnimationGraphForReplay = acReplay.ResetAnimationGraph;
}

void AnimationSystem::AddAction(RemoteAnimationComponent& aAnimationComponent, const std::string& acActionDiff) noexcept
{
    auto itor = std::begin(aAnimationComponent.TimePoints);
    const auto end = std::cend(aAnimationComponent.TimePoints);

    auto& lastProcessedAction = aAnimationComponent.LastProcessedAction;

    TiltedPhoques::ViewBuffer buffer((uint8_t*)acActionDiff.data(), acActionDiff.size());
    Buffer::Reader reader(&buffer);

    lastProcessedAction.ApplyDifferential(reader);

    aAnimationComponent.TimePoints.push_back(lastProcessedAction);
}

void AnimationSystem::SerializeMovement(World& aWorld, Actor* apActor, Movement& aMovement) noexcept
{
    if (const auto pCell = apActor->parentCell)
        aWorld.GetModSystem().GetServerModId(pCell->formID, aMovement.CellId.ModId, aMovement.CellId.BaseId);

    if (const auto pWorldSpace = apActor->GetWorldSpace())
        aWorld.GetModSystem().GetServerModId(pWorldSpace->formID, aMovement.WorldSpaceId.ModId, aMovement.WorldSpaceId.BaseId);

    aMovement.Position = apActor->position;

    aMovement.Rotation.x = apActor->rotation.x;
    aMovement.Rotation.y = apActor->rotation.z;

    apActor->SaveAnimationVariables(aMovement.Variables);

    if (apActor->currentProcess && apActor->currentProcess->middleProcess)
    {
        aMovement.Direction = apActor->currentProcess->middleProcess->direction;

        static BSFixedString s_targetLocation("TargetLocation");
        NiPoint3 target{};

        if (apActor == PlayerCharacter::Get() && apActor->currentProcess->middleProcess->lookAt &&
            apActor->animationGraphHolder.GetVariableNiPoint3(&s_targetLocation, &target))
        {
            const glm::vec3 cDirection = target - apActor->GetLookingAtLocation();

            aMovement.HasLookAt = true;
            aMovement.LookDirection.x = std::atan2(cDirection.z, std::hypot(cDirection.x, cDirection.y));
            aMovement.LookDirection.y = std::atan2(cDirection.x, cDirection.y);
        }
    }
}

void AnimationSystem::SerializeActions(RequestActionEvents& aMessage, LocalComponent& localComponent, LocalAnimationComponent& animationComponent) noexcept
{
    if (animationComponent.Actions.empty())
        return;

    localComponent.CurrentAction = animationComponent.Actions.back();

    aMessage.Actions[localComponent.Id] = std::move(animationComponent.Actions);
    animationComponent.Actions.clear();
}

bool AnimationSystem::IsStoryIdle(Actor* apActor, const ActionEvent& acAction, uint32_t& aLastIdleId) noexcept
{
    constexpr uint32_t cActionIdleId = 0x13002;
    if (acAction.ActionId != cActionIdleId || acAction.IdleId == 0 || acAction.IdleId == aLastIdleId)
        return false;

    if (!apActor || apActor->GetExtension()->IsPlayer() || !apActor->GoesDown())
        return false;

    aLastIdleId = acAction.IdleId;
    return true;
}

bool AnimationSystem::Serialize(World& aWorld, const ActionEvent& aActionEvent, const ActionEvent& aLastProcessedAction, std::string* apData)
{
    uint32_t actionBaseId = 0;
    uint32_t actionModId = 0;
    if (!aWorld.GetModSystem().GetServerModId(aActionEvent.ActionId, actionModId, actionBaseId))
        return false;

    uint32_t targetBaseId = 0;
    uint32_t targetModId = 0;
    if (!aWorld.GetModSystem().GetServerModId(aActionEvent.TargetId, targetModId, targetBaseId))
        return false;

    uint8_t scratch[1 << 14];
    TiltedPhoques::ViewBuffer buffer(scratch, std::size(scratch));
    Buffer::Writer writer(&buffer);
    aActionEvent.GenerateDifferential(aLastProcessedAction, writer);

    apData->assign(buffer.GetData(), buffer.GetData() + writer.Size());

    return true;
}
