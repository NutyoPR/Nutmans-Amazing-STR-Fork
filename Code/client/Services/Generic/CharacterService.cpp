#include "Forms/TESObjectCELL.h"
#include "Forms/TESWorldSpace.h"
#include "Services/PapyrusService.h"
#include <Services/PartyService.h>

#include <Services/CharacterService.h>
#include <Systems/SpawnDiagnostics.h>
#include <Services/InventoryService.h>
#include <Services/QuestService.h>
#include <Services/TransportService.h>

#include <Games/References.h>
#include <Games/Misc/SubtitleManager.h>

#include <Forms/TESNPC.h>
#include <Forms/TESRace.h>
#include <Forms/ActorValueInfo.h>
#include <NetImmerse/NiNode.h>
#include <ExtraData/ExtraOwnership.h>
#include <AI/AIProcess.h>
#include <Forms/TESPackage.h>
#include <Interface/UI.h>
#include <Forms/TESQuest.h>

#include <BranchInfo.h>
#include <Components.h>
#include <NetImmerse/NiNode.h>
#include <ModCompat/BehaviorVar.h>
#include <Misc/BSFixedString.h>

#include <Systems/InterpolationSystem.h>
#include <Systems/AnimationSystem.h>
#include <Systems/RemoteDeathSystem.h>
#include <Systems/CacheSystem.h>
#include <Systems/FaceGenSystem.h>
#include <Systems/LeveledNpcSystem.h>
#include <Systems/OwnershipSystem.h>

#include <Events/ActorAddedEvent.h>
#include <Events/ActorRemovedEvent.h>
#include <Events/UpdateEvent.h>
#include <Events/ConnectedEvent.h>
#include <Events/DisconnectedEvent.h>
#include <Events/MountEvent.h>
#include <Events/DismountEvent.h>
#include <Events/InitPackageEvent.h>
#include <Events/BeastFormChangeEvent.h>
#include <Events/AddExperienceEvent.h>
#include <Events/DialogueEvent.h>
#include <Events/SubtitleEvent.h>
#include <Events/MoveActorEvent.h>
#include <Events/PartyJoinedEvent.h>

#include <Structs/ActionEvent.h>
#include <Messages/AssignCharacterRequest.h>
#include <Messages/AssignCharacterResponse.h>
#include <Messages/ServerReferencesMoveRequest.h>
#include <Messages/ClientReferencesMoveRequest.h>
#include <Messages/RequestActionEvents.h>
#include <Messages/NotifyActionEvents.h>
#include <Messages/CharacterSpawnRequest.h>
#include <Messages/RequestFactionsChanges.h>
#include <Messages/NotifyFactionsChanges.h>
#include <Messages/NotifyRemoveCharacter.h>
#include <Messages/RequestOwnershipTransfer.h>
#include <Messages/NotifyOwnershipTransfer.h>
#include <Messages/RequestOwnershipClaim.h>
#include <Messages/RequestInventorySnapshot.h>
#include <Messages/MountRequest.h>
#include <Messages/NotifyMount.h>
#include <Messages/NewPackageRequest.h>
#include <Messages/NotifyNewPackage.h>
#include <Messages/RequestRespawn.h>
#include <Messages/NotifyRespawn.h>
#include <Messages/SyncExperienceRequest.h>
#include <Messages/NotifySyncExperience.h>
#include <Messages/DialogueRequest.h>
#include <Messages/NotifyDialogue.h>
#include <Messages/SubtitleRequest.h>
#include <Messages/NotifySubtitle.h>
#include <Messages/NotifyActorTeleport.h>

#include <array>
#include <limits>

#include <World.h>
#include <Games/TES.h>
#include <AI/AIProcess.h>

namespace
{
ActorValues ValuesUntilKilled(const ActorValues& acValues) noexcept
{
    // Zero health can kill a newly loaded copy before its body is ready to fall.
    // Only use this for a living NPC that will be killed after loading its 3D.
    ActorValues values = acValues;
    if (auto it = values.ActorValuesList.find(ActorValueInfo::kHealth); it != values.ActorValuesList.end() && it->second <= 0.f)
        it.value() = 1.f;
    return values;
}

bool CanApplyInventory(Actor* apActor) noexcept
{
    return apActor && apActor->currentProcess && apActor->currentProcess->middleProcess && apActor->GetNiNode();
}

void LogActorPlacement(const char* acpWhat, uint32_t aFormId, spdlog::level::level_enum aLevel = spdlog::level::info) noexcept
{
    if (!spdlog::should_log(aLevel))
        return;

    auto* pActor = Cast<Actor>(TESForm::GetById(aFormId));
    const auto* pPlayer = PlayerCharacter::Get();
    if (!pActor || !pPlayer)
        return;

    const auto* pCell = pActor->GetParentCellEx();
    const auto* pPlayerCell = pPlayer->GetParentCellEx();
    const auto* pWorldSpace = pActor->GetWorldSpace();
    const auto* pPlayerWorldSpace = pPlayer->GetWorldSpace();
    const auto* pExtension = pActor->GetExtension();
    spdlog::log(aLevel, "[ActorPlacement] {} {:X}: cell {:X}, worldspace {:X}, position ({:.0f}, {:.0f}, {:.0f}), remote {}; player cell {:X}, worldspace {:X}, position ({:.0f}, {:.0f}, {:.0f})",
                 acpWhat, aFormId, pCell ? pCell->formID : 0, pWorldSpace ? pWorldSpace->formID : 0, pActor->position.x, pActor->position.y,
                 pActor->position.z, pExtension && pExtension->IsRemote(), pPlayerCell ? pPlayerCell->formID : 0, pPlayerWorldSpace ? pPlayerWorldSpace->formID : 0,
                 pPlayer->position.x, pPlayer->position.y, pPlayer->position.z);
}
} // namespace

CharacterService::CharacterService(World& aWorld, entt::dispatcher& aDispatcher, TransportService& aTransport) noexcept
    : m_world(aWorld)
    , m_dispatcher(aDispatcher)
    , m_transport(aTransport)
{
    m_referenceAddedConnection = m_dispatcher.sink<ActorAddedEvent>().connect<&CharacterService::OnActorAdded>(this);
    m_referenceRemovedConnection = m_dispatcher.sink<ActorRemovedEvent>().connect<&CharacterService::OnActorRemoved>(this);

    m_updateConnection = m_dispatcher.sink<UpdateEvent>().connect<&CharacterService::OnUpdate>(this);
    m_actionConnection = m_dispatcher.sink<ActionEvent>().connect<&CharacterService::OnActionEvent>(this);

    m_connectedConnection = m_dispatcher.sink<ConnectedEvent>().connect<&CharacterService::OnConnected>(this);
    m_disconnectedConnection = m_dispatcher.sink<DisconnectedEvent>().connect<&CharacterService::OnDisconnected>(this);

    m_assignCharacterConnection = m_dispatcher.sink<AssignCharacterResponse>().connect<&CharacterService::OnAssignCharacter>(this);
    m_characterSpawnConnection = m_dispatcher.sink<CharacterSpawnRequest>().connect<&CharacterService::OnCharacterSpawn>(this);
    m_referenceMovementSnapshotConnection = m_dispatcher.sink<ServerReferencesMoveRequest>().connect<&CharacterService::OnReferencesMoveRequest>(this);
    m_actionEventsConnection = m_dispatcher.sink<NotifyActionEvents>().connect<&CharacterService::OnNotifyActionEvents>(this);
    m_factionsConnection = m_dispatcher.sink<NotifyFactionsChanges>().connect<&CharacterService::OnFactionsChanges>(this);
    m_ownershipTransferConnection = m_dispatcher.sink<NotifyOwnershipTransfer>().connect<&CharacterService::OnOwnershipTransfer>(this);
    m_removeCharacterConnection = m_dispatcher.sink<NotifyRemoveCharacter>().connect<&CharacterService::OnRemoveCharacter>(this);

    m_mountConnection = m_dispatcher.sink<MountEvent>().connect<&CharacterService::OnMountEvent>(this);
    m_dismountConnection = m_dispatcher.sink<DismountEvent>().connect<&CharacterService::OnDismountEvent>(this);
    m_notifyMountConnection = m_dispatcher.sink<NotifyMount>().connect<&CharacterService::OnNotifyMount>(this);

    m_initPackageConnection = m_dispatcher.sink<InitPackageEvent>().connect<&CharacterService::OnInitPackageEvent>(this);
    m_newPackageConnection = m_dispatcher.sink<NotifyNewPackage>().connect<&CharacterService::OnNotifyNewPackage>(this);

    m_notifyRespawnConnection = m_dispatcher.sink<NotifyRespawn>().connect<&CharacterService::OnNotifyRespawn>(this);
    m_beastFormChangeConnection = m_dispatcher.sink<BeastFormChangeEvent>().connect<&CharacterService::OnBeastFormChange>(this);

    m_addExperienceEventConnection = m_dispatcher.sink<AddExperienceEvent>().connect<&CharacterService::OnAddExperienceEvent>(this);
    m_syncExperienceConnection = m_dispatcher.sink<NotifySyncExperience>().connect<&CharacterService::OnNotifySyncExperience>(this);

    m_dialogueEventConnection = m_dispatcher.sink<DialogueEvent>().connect<&CharacterService::OnDialogueEvent>(this);
    m_dialogueSyncConnection = m_dispatcher.sink<NotifyDialogue>().connect<&CharacterService::OnNotifyDialogue>(this);

    m_subtitleEventConnection = m_dispatcher.sink<SubtitleEvent>().connect<&CharacterService::OnSubtitleEvent>(this);
    m_subtitleSyncConnection = m_dispatcher.sink<NotifySubtitle>().connect<&CharacterService::OnNotifySubtitle>(this);

    m_actorTeleportConnection = m_dispatcher.sink<NotifyActorTeleport>().connect<&CharacterService::OnNotifyActorTeleport>(this);

    m_partyJoinedConnection = aDispatcher.sink<PartyJoinedEvent>().connect<&CharacterService::OnPartyJoinedEvent>(this);
}

void CharacterService::DeleteRemoteEntityComponents(entt::entity aEntity) const noexcept
{
    m_world.remove<FaceGenComponent, InterpolationComponent, RemoteAnimationComponent, RemoteComponent, CacheComponent, WaitingFor3D, PendingInventoryComponent, PendingOwnerUpdatesComponent, PlayerComponent>(aEntity);
}

void CharacterService::DeclineOwnership(const uint32_t aServerId, const uint32_t aOwnershipEpoch) const noexcept
{
    RequestOwnershipTransfer request{};
    request.ServerId = aServerId;
    request.OwnershipEpoch = aOwnershipEpoch;
    request.Reason = OwnershipReleaseReason::DeclineGrant;
    m_transport.Send(request);
}

void CharacterService::DropAdoptedCopy(const uint32_t aServerId, const std::optional<uint32_t> aCookie) const noexcept
{
    if (aServerId == 0 && !aCookie)
        return;

    // The server may have matched our runtime actor to its own NPC and reserved that match for us. Tell it the match is
    // gone, so the next actor our game creates for this encounter can be matched again. The server ignores it otherwise.
    // With a cookie only the match made for that request is released, so a late release never clears a newer one.
    RequestOwnershipTransfer request{};
    request.ServerId = aServerId;
    request.Reason = OwnershipReleaseReason::DropAdoptedCopy;
    request.HasAdoptionCookie = aCookie.has_value();
    request.AdoptionCookie = aCookie.value_or(0);
    m_transport.Send(request);
}

void CharacterService::ReconcileActorData(
    const entt::entity aEntity, Actor* apActor, const uint32_t aOwnershipEpoch, const ActorData& acActorData, const bool aApplyInventory, const bool aIsLocalOwner) noexcept
{
    if (auto* pWaitingFor3D = m_world.try_get<WaitingFor3D>(aEntity))
    {
        pWaitingFor3D->SpawnRequest.InitialActorValues = acActorData.InitialActorValues;
        pWaitingFor3D->SpawnRequest.InventoryContent = acActorData.InitialInventory;
        pWaitingFor3D->SpawnRequest.IsDead = acActorData.IsDead;
        pWaitingFor3D->SpawnRequest.IsWeaponDrawn = acActorData.IsWeaponDrawn;
        pWaitingFor3D->SpawnRequest.OwnershipEpoch = aOwnershipEpoch;
        // The server's inventory already contains them
        pWaitingFor3D->PendingEquipmentChanges.clear();
    }

    // A new canonical snapshot supersedes deferred data from the previous owner.
    m_world.remove<PendingInventoryComponent>(aEntity);
    // While the actor waits for its 3D, the spawn request above already carries the snapshot.
    if (aApplyInventory && !CanApplyInventory(apActor) && !m_world.all_of<WaitingFor3D>(aEntity))
        m_world.emplace<PendingInventoryComponent>(aEntity, acActorData.InitialInventory, aOwnershipEpoch);

    if (!aIsLocalOwner)
        m_world.get<RemoteComponent>(aEntity).IsDead = acActorData.IsDead;

    if (!apActor)
        return;

    apActor->SetActorValues(acActorData.IsDead && !apActor->GetExtension()->IsPlayer() && !apActor->IsDead()
                               ? ValuesUntilKilled(acActorData.InitialActorValues)
                               : acActorData.InitialActorValues);

    if (aApplyInventory && CanApplyInventory(apActor))
    {
        const Inventory currentInventory = apActor->GetActorInventory();
        if (currentInventory.Entries != acActorData.InitialInventory.Entries || currentInventory.CurrentMagicEquipment != acActorData.InitialInventory.CurrentMagicEquipment)
            apActor->SetActorInventory(acActorData.InitialInventory);
    }

    if (apActor->IsDead() != acActorData.IsDead)
    {
        if (acActorData.IsDead)
        {
            // Remote actors finish death in RunRemoteUpdates after placement and 3D setup.
            if (aIsLocalOwner)
            {
                spdlog::info("Killing actor {:X} to match server state, local owner: {}", apActor->formID, aIsLocalOwner);
                RemoteDeathSystem::Kill(apActor);
            }
        }
        // Respawn resets the reference, which re-rolls leveled actors and reloads their 3D. The owner would
        // rediscover it as a new actor, so keep the local death and let the death state sync report it.
        else if (aIsLocalOwner)
            spdlog::warn("Keeping actor {:X} dead although the server has it alive", apActor->formID);
        else
        {
            spdlog::info("Respawning actor {:X} to match server state", apActor->formID);
            apActor->Respawn();
        }
    }

    if (aIsLocalOwner)
    {
        // A remote draw correction may still be queued when an ownership grant arrives.
        m_weaponDrawUpdates.erase(apActor->formID);

        if (apActor->actorState.IsWeaponDrawn() != acActorData.IsWeaponDrawn)
            apActor->SetWeaponDrawnEx(acActorData.IsWeaponDrawn);
    }
    else
        m_weaponDrawUpdates[apActor->formID] = {acActorData.IsWeaponDrawn};
}

bool CharacterService::RequestOwnership(const uint32_t aFormId, const uint32_t aServerId, const entt::entity aEntity) const noexcept
{
    Actor* pActor = Cast<Actor>(TESForm::GetById(aFormId));
    if (!pActor)
    {
        spdlog::warn("Cannot request ownership of actor {:X} because its form {:X} is unavailable", aServerId, aFormId);
        return false;
    }

    ActorExtension* pExtension = pActor->GetExtension();
    if (pExtension->IsRemotePlayer())
    {
        spdlog::warn("Cannot request ownership of remote player actor {:X}", aServerId);
        return false;
    }

    if (pActor->IsPlayerSummon())
    {
        spdlog::warn("Cannot request ownership of remote player summon {:X}", aServerId);
        return false;
    }

    const auto* pRemoteComponent = m_world.try_get<RemoteComponent>(aEntity);
    if (!pRemoteComponent || pRemoteComponent->Id != aServerId || pRemoteComponent->OwnershipEpoch == 0)
        return false;

    RequestOwnershipClaim request;
    request.ServerId = aServerId;
    request.ExpectedOwnershipEpoch = pRemoteComponent->OwnershipEpoch;

    if (!m_transport.Send(request))
        return false;

    return true;
}

void CharacterService::DeleteTempActor(const uint32_t aFormId) noexcept
{
    Actor* pActor = Cast<Actor>(TESForm::GetById(aFormId));
    if (pActor && ((pActor->formID & 0xFF000000) == 0xFF000000))
    {
        pActor->Delete();
        spdlog::info("\tDeleted actor {:X}", aFormId);
    }
}

void CharacterService::OnActorAdded(const ActorAddedEvent& acEvent) noexcept
{
    Actor* pActor = Cast<Actor>(TESForm::GetById(acEvent.FormId));

    // Back in the loaded area, so its cell is attached again and the bones stay for now
    std::erase_if(m_pendingDragonCleanups, [cFormId = acEvent.FormId](const PendingDragonCleanup& acEntry) { return acEntry.FormId == cFormId; });

    if (acEvent.FormId == 0x14)
    {
        pActor->GetExtension()->SetPlayer(true);
    }

    entt::entity entity;

    const auto view = m_world.view<RemoteComponent>();
    const auto it = std::find_if(
        std::begin(view), std::end(view),
        [&acEvent, view](entt::entity entity)
        {
            auto& remoteComponent = view.get<RemoteComponent>(entity);
            return remoteComponent.CachedRefId == acEvent.FormId;
        });

    if (it != std::end(view))
    {
        Actor* pActor = Cast<Actor>(TESForm::GetById(acEvent.FormId));
        pActor->GetExtension()->SetRemote(true);

        entity = *it;
    }
    else
        entity = m_world.create();

    m_world.emplace_or_replace<FormIdComponent>(entity, acEvent.FormId);
    m_world.emplace_or_replace<EarlyAnimationBufferComponent>(entity);

    LogActorPlacement("Added", acEvent.FormId);
    ProcessNewEntity(entity);
}

void CharacterService::OnActorRemoved(const ActorRemovedEvent& acEvent) noexcept
{
    LogActorPlacement("Removing", acEvent.FormId);
    if (auto* pActor = Cast<Actor>(TESForm::GetById(acEvent.FormId)))
    {
        pActor->GetExtension()->Reconciliation = ActorExtension::ReconciliationStage::None;
        QueueAbsorbedDragonCleanup(pActor);
    }

    m_pendingLeveledConforms.erase(acEvent.FormId);

    auto view = m_world.view<FormIdComponent>();
    const auto entityIt = std::find_if(view.begin(), view.end(), [view, formId = acEvent.FormId](auto aEntity) { return view.get<FormIdComponent>(aEntity).Id == formId; });

    if (entityIt == view.end())
    {
        spdlog::error("Actor to remove not found in form ids map {:X}", acEvent.FormId);
        return;
    }

    const auto cId = *entityIt;

    auto& formIdComponent = view.get<FormIdComponent>(cId);
    CancelServerAssignment(*entityIt, formIdComponent.Id);

    m_world.remove<EarlyAnimationBufferComponent, PendingInventoryComponent>(cId);

    if (m_world.all_of<FormIdComponent>(cId))
        m_world.remove<FormIdComponent>(cId);

    if (m_world.orphan(cId))
        m_world.destroy(cId);

    spdlog::info("Actor removed, form id: {:X}", acEvent.FormId);
}

void CharacterService::OnUpdate(const UpdateEvent& acUpdateEvent) noexcept
{
    RunPendingMountUpdates();
    RunSpawnUpdates();
    RunLocalUpdates();
    RunFactionsUpdates();
    RunRemoteUpdates();
    ApplyPendingInventories();
    RunExperienceUpdates();
    ApplyCachedWeaponDraws(acUpdateEvent);
    ProcessLeveledConforms();
    RunStandingBodyRepairs();
    RunRemoteCorpseRagdolls();
    SpawnDiagnostics::Update();
    RunAbsorbedDragonCleanups();
}

// The vanilla dragon script keeps a dragon's bones forever once its soul is absorbed, and the game can carry them along
// with the player ("stalking" dragon skeletons), which the remote dragons of a session make much more common. Do what
// the community script fix does: once an absorbed dragon's cell is no longer attached, end its disintegration so the
// bones are removed. MQKillDragonScript puts a dragon in MQKillDragonFaction when the absorb sequence is done.
bool CharacterService::IsAbsorbedDragonToClean(Actor* apActor) noexcept
{
    constexpr uint32_t cMQKillDragonFaction = 0x35D62; // Skyrim.esm
    constexpr uint32_t cDurnehviirBase = 0x30D8;       // Dawnguard.esm, he's resummoned from the Soul Cairn

    if (!apActor || apActor->IsDeleted() || !apActor->baseForm || !apActor->IsDragon() || !apActor->IsDead())
        return false;

    if (const Mod* pDawnguard = ModManager::Get()->GetByName("Dawnguard.esm"); pDawnguard && apActor->baseForm->formID == pDawnguard->GetFormId(cDurnehviirBase))
        return false;

    auto* pFaction = Cast<TESFaction>(TESForm::GetById(cMQKillDragonFaction));
    return pFaction && apActor->IsInFaction(pFaction);
}

void CharacterService::QueueAbsorbedDragonCleanup(Actor* apActor) noexcept
{
    if (!IsAbsorbedDragonToClean(apActor))
        return;

    const uint32_t cFormId = apActor->formID;
    const auto it = std::find_if(m_pendingDragonCleanups.begin(), m_pendingDragonCleanups.end(), [cFormId](const PendingDragonCleanup& acEntry) { return acEntry.FormId == cFormId; });
    if (it != m_pendingDragonCleanups.end())
        return;

    m_pendingDragonCleanups.push_back({cFormId, apActor->baseForm->formID, std::chrono::steady_clock::now()});
}

void CharacterService::RunAbsorbedDragonCleanups() noexcept
{
    constexpr uint32_t cCritStageDisintegrateEnd = 4;
    // Long enough for any cell to unload; an entry this old is most likely stale.
    constexpr auto cMaxWait = std::chrono::minutes(10);

    if (m_pendingDragonCleanups.empty())
        return;

    // The script fix polls every half game hour; once a second is plenty.
    const auto cNow = std::chrono::steady_clock::now();
    if (cNow - m_lastDragonCleanup < std::chrono::seconds(1))
        return;
    m_lastDragonCleanup = cNow;

    Vector<PendingDragonCleanup> stillWaiting;
    for (const PendingDragonCleanup& cEntry : m_pendingDragonCleanups)
    {
        Actor* pActor = Cast<Actor>(TESForm::GetById(cEntry.FormId));

        // Same actor and still eligible, as checked when it was queued.
        if (!pActor || !pActor->baseForm || pActor->baseForm->formID != cEntry.BaseFormId || !IsAbsorbedDragonToClean(pActor))
            continue;

        const TESObjectCELL* pCell = pActor->GetParentCellEx();
        if (!pCell)
        {
            // Unknown place: it may be between cells. Don't end the disintegration blind; wait, then give up.
            if (cNow - cEntry.QueuedAt < cMaxWait)
                stillWaiting.push_back(cEntry);
            else
                spdlog::info("[SpawnDiag] Gave up on the bones of absorbed dragon {:X}, it has no cell", cEntry.FormId);
            continue;
        }

        if (pCell->IsAttached())
        {
            if (cNow - cEntry.QueuedAt < cMaxWait)
                stillWaiting.push_back(cEntry);
            continue;
        }

        spdlog::info("[SpawnDiag] Removing the bones of absorbed dragon {:X} now that its cell is unloaded", cEntry.FormId);
        pActor->SetCriticalStage(cCritStageDisintegrateEnd);
    }

    m_pendingDragonCleanups = std::move(stillWaiting);
}

void CharacterService::OnConnected(const ConnectedEvent& acConnectedEvent) noexcept
{
    ClearAbsorbedDragonCleanups();

    // Go through all the forms that were previously detected
    auto view = m_world.view<FormIdComponent>(entt::exclude<ObjectComponent>);
    Vector<entt::entity> entities(view.begin(), view.end());

    for (auto entity : entities)
    {
        auto& formIdComponent = m_world.get<FormIdComponent>(entity);
        // Delete all temporary actors on connect
        if (formIdComponent.Id > 0xFF000000)
        {
            Actor* pActor = Cast<Actor>(TESForm::GetById(formIdComponent.Id));
            if (pActor)
                pActor->Delete();

            continue;
        }

        ProcessNewEntity(entity);
    }
}

void CharacterService::OnDisconnected(const DisconnectedEvent& acDisconnectedEvent) noexcept
{
    ClearAbsorbedDragonCleanups();

    auto remoteView = m_world.view<FormIdComponent, RemoteComponent>();
    for (auto entity : remoteView)
    {
        auto& formIdComponent = remoteView.get<FormIdComponent>(entity);

        auto pActor = Cast<Actor>(TESForm::GetById(formIdComponent.Id));
        if (!pActor)
            continue;

        if (pActor->GetExtension()->IsRemotePlayer())
            pActor->Delete();
        else
            pActor->GetExtension()->SetRemote(false);
    }

    m_world.clear<WaitingForAssignmentComponent, LocalComponent, RemoteComponent, WaitingFor3D, PendingInventoryComponent, PendingOwnerUpdatesComponent>();

    for (const auto& [formId, pickFormId] : m_pendingLeveledConforms)
    {
        if (auto* pActor = Cast<Actor>(TESForm::GetById(formId)))
        {
            auto& stage = pActor->GetExtension()->Reconciliation;
            // Don't leave the actor disabled if we disconnect before re-enabling it.
            if (stage == ActorExtension::ReconciliationStage::WaitingForDisable && !pActor->IsDeleted())
                pActor->EnableImpl();

            stage = ActorExtension::ReconciliationStage::None;
        }
    }

    m_pendingLeveledConforms.clear();
}

void CharacterService::OnAssignCharacter(const AssignCharacterResponse& acMessage) noexcept
{
    spdlog::info("Received for cookie {:X}, server id {:X}", acMessage.Cookie, acMessage.ServerId);

    auto view = m_world.view<WaitingForAssignmentComponent>();
    const auto itor = std::find_if(std::begin(view), std::end(view), [view, cookie = acMessage.Cookie](auto entity) { return view.get<WaitingForAssignmentComponent>(entity).Cookie == cookie; });

    if (itor == std::end(view))
    {
        spdlog::warn("Never found requested cookie: {}", acMessage.Cookie);
        return;
    }

    const auto cEntity = *itor;
    const bool isCancelled = view.get<WaitingForAssignmentComponent>(cEntity).Cancelled;

    m_world.remove<WaitingForAssignmentComponent>(cEntity);
#if (!IS_MASTER)
    m_world.remove<ReplayedActionsDebugComponent>(cEntity);
#endif

    if (isCancelled)
    {
        if (acMessage.Owner)
            DeclineOwnership(acMessage.ServerId, acMessage.OwnershipEpoch);
        else
            DropAdoptedCopy(acMessage.ServerId, acMessage.Cookie);

        if (m_world.valid(cEntity))
            m_world.destroy(cEntity);

        return;
    }

    if (acMessage.OwnershipEpoch == 0)
    {
        if (!acMessage.Owner)
            DropAdoptedCopy(acMessage.ServerId, acMessage.Cookie);
        spdlog::warn("Ignored assignment for actor {:X} because the server returned an invalid ownership epoch", acMessage.ServerId);
        return;
    }

    const auto formIdComponent = m_world.try_get<FormIdComponent>(cEntity);
    if (!formIdComponent)
    {
        if (acMessage.Owner)
            DeclineOwnership(acMessage.ServerId, acMessage.OwnershipEpoch);
        else
            DropAdoptedCopy(acMessage.ServerId, acMessage.Cookie);

        if (m_world.valid(cEntity))
            m_world.destroy(cEntity);

        spdlog::warn("Discarded assignment for actor {:X} because the local entity no longer has a form", acMessage.ServerId);
        return;
    }

    Actor* pActor = Cast<Actor>(TESForm::GetById(formIdComponent->Id));
    if (!pActor)
    {
        if (acMessage.Owner)
            DeclineOwnership(acMessage.ServerId, acMessage.OwnershipEpoch);
        else
            DropAdoptedCopy(acMessage.ServerId, acMessage.Cookie);

        spdlog::warn("Discarded assignment for actor {:X} because form {:X} is unavailable", acMessage.ServerId, formIdComponent->Id);
        m_world.destroy(cEntity);
        return;
    }

    // TODO: how could this possibly trigger?
    // it's kinda interfering with my WaitingFor3D code
    if (acMessage.PlayerId != 0)
        m_world.emplace_or_replace<PlayerComponent>(cEntity, acMessage.PlayerId);

    ActorData actorData{};
    actorData.InitialActorValues = acMessage.AllActorValues;
    actorData.InitialInventory = acMessage.CurrentInventory;
    actorData.IsDead = acMessage.IsDead;
    actorData.IsWeaponDrawn = acMessage.IsWeaponDrawn;

    if (acMessage.Owner)
    {
        spdlog::info("Received local actor, form id: {:X}", pActor->formID);

        // We are the authority, and the server's data is only an echo of our own request snapshot, which can already be stale.
        // Applying it would e.g. Respawn() (Resurrect + Reset) an actor that was killed while the request was in flight,
        // which re-rolls leveled temporary actors, removes them, and makes them get rediscovered as new entities endlessly.
        // Any local change since the request (e.g. death) is picked up by the usual LocalComponent diffing instead.
        if (pActor->IsDead() != acMessage.IsDead)
            spdlog::info("Local actor {:X} death state changed while its assignment was in flight (server: {}, local: {}), keeping local state", pActor->formID, acMessage.IsDead, pActor->IsDead());

        m_weaponDrawUpdates.erase(pActor->formID);

        auto& localAnimationComponent = m_world.emplace_or_replace<LocalAnimationComponent>(cEntity);

        if (auto* pEarlyAnimComponent = m_world.try_get<EarlyAnimationBufferComponent>(cEntity))
        {
            for (const auto& action : pEarlyAnimComponent->Actions)
            {
                localAnimationComponent.Append(action);
            }
        }
        m_world.remove<EarlyAnimationBufferComponent>(cEntity);

        auto& localComponent = m_world.emplace_or_replace<LocalComponent>(cEntity, acMessage.ServerId, acMessage.OwnershipEpoch);
        localComponent.IsDead = acMessage.IsDead;
        localComponent.IsWeaponDrawn = acMessage.IsWeaponDrawn;
        pActor->GetExtension()->SetRemote(false);

        // The hooks can't send inventory changes without a LocalComponent, so anything that changed while the request was
        // in flight (e.g. the outfit being equipped as the actor loads) is missing on the server. Send the whole inventory.
        const Inventory currentInventory = pActor->GetActorInventory();
        // Still undressed while its 3D loads: the outfit equip is sent incrementally once it happens.
        const bool cIsLoadingUndressed = !acMessage.IsDead && !pActor->GetExtension()->IsPlayer() && !currentInventory.HasWornItems() && acMessage.CurrentInventory.HasWornItems();
        if (cIsLoadingUndressed)
            spdlog::info("Not sending the inventory of local actor {:X}, it has no worn items yet", pActor->formID);
        else if (currentInventory.Entries != acMessage.CurrentInventory.Entries || currentInventory.CurrentMagicEquipment != acMessage.CurrentInventory.CurrentMagicEquipment)
        {
            spdlog::info("Inventory of local actor {:X} changed while its assignment was in flight, sending it to the server", pActor->formID);

            RequestInventorySnapshot request{};
            request.ServerId = acMessage.ServerId;
            request.OwnershipEpoch = acMessage.OwnershipEpoch;
            request.CurrentInventory = currentInventory;
            m_transport.Send(request);
        }
    }
    else
    {
        spdlog::info("Received remote actor, form id: {:X}, isweapondrawn: {}", pActor->formID, acMessage.IsWeaponDrawn);

        // The server can answer a runtime NPC our own game created (a world encounter every player's game spawned) with the
        // matching NPC it already has. If we show that one as a spawned copy, our own actor takes its place.
        if (pActor->IsTemporary())
        {
            auto remoteView = m_world.view<RemoteComponent>();
            Vector<entt::entity> copies;
            for (const auto entity : remoteView)
            {
                if (entity != cEntity && remoteView.get<RemoteComponent>(entity).Id == acMessage.ServerId)
                    copies.push_back(entity);
            }

            for (const auto copy : copies)
            {
                const uint32_t cCopyFormId = m_world.get<RemoteComponent>(copy).CachedRefId;
                spdlog::info("[SpawnDiag] Replacing spawned copy {:X} of server actor {:X} with our own actor {:X}", cCopyFormId, acMessage.ServerId, pActor->formID);

                DeleteRemoteEntityComponents(copy);
                if (cCopyFormId != pActor->formID)
                    DeleteTempActor(cCopyFormId);

                if (m_world.orphan(copy))
                    m_world.destroy(copy);
            }
        }

        m_world.emplace_or_replace<RemoteComponent>(cEntity, acMessage.ServerId, formIdComponent->Id, acMessage.OwnershipEpoch);

        pActor->GetExtension()->SetRemote(true);

        m_world.remove<EarlyAnimationBufferComponent>(cEntity);
        InterpolationSystem::Setup(m_world, cEntity);
        AnimationSystem::Setup(m_world, cEntity);
        AnimationSystem::AddActionsForReplay(m_world.get<RemoteAnimationComponent>(cEntity), acMessage.ActionsToReplay);

#if (!IS_MASTER)
        m_world.emplace_or_replace<ReplayedActionsDebugComponent>(cEntity, acMessage.ActionsToReplay);
#endif

        ReconcileActorData(cEntity, pActor, acMessage.OwnershipEpoch, actorData, true, false);

        // We found this actor in our own area. If its owner has it in an interior we're not in (no worldspace means an
        // interior), moving it there unloads it here, the game adds it back near us (a follower) and ownership sends it
        // away again, several times a second. A 3D load still running on a worker then finds no cell and crashes the
        // game, so leave it where it is; the owner's movement updates take over.
        const TESObjectCELL* pPlayerCell = PlayerCharacter::Get()->parentCell;
        // Already there: don't move it. Moving an actor takes it out of its furniture (37313 -> 38697, checked in 1.7.104):
        // the AI stands up, but the exit action goes through PerformAction (38949), which our hook drops for a remote actor,
        // so the animation stays seated. Assumed to be why Calia never leaves her wall in Enderal's MQ06.
        constexpr float cSamePlaceDistance = 64.f;
        const TESForm* pOwnerPlace = TESForm::GetById(m_world.GetModSystem().GetGameId(acMessage.WorldSpaceId ? acMessage.WorldSpaceId : acMessage.CellId));
        const TESForm* pPlace = acMessage.WorldSpaceId ? static_cast<const TESForm*>(pActor->GetWorldSpace()) : pActor->parentCell;
        const float cDistance = glm::distance(static_cast<glm::vec3>(pActor->position), static_cast<glm::vec3>(acMessage.Position));
        if (pPlace && pPlace == pOwnerPlace && cDistance <= cSamePlaceDistance)
        {
            spdlog::info("[ActorPlacement] Not moving remote {:X}, it's {:.1f} units from where its owner has it", pActor->formID, cDistance);
        }
        else if (!acMessage.WorldSpaceId && pPlayerCell && m_world.GetModSystem().GetGameId(acMessage.CellId) != pPlayerCell->formID)
        {
            spdlog::info("[ActorPlacement] Not moving remote {:X} to the owner's interior {:X}:{:X}, the player isn't in it", pActor->formID,
                         acMessage.CellId.ModId, acMessage.CellId.BaseId);
        }
        else
        {
            spdlog::info("[ActorPlacement] Moving remote {:X} to owner worldspace {:X}:{:X}, cell {:X}:{:X}, position ({:.0f}, {:.0f}, {:.0f})", pActor->formID,
                         acMessage.WorldSpaceId.ModId, acMessage.WorldSpaceId.BaseId, acMessage.CellId.ModId, acMessage.CellId.BaseId, acMessage.Position.x, acMessage.Position.y,
                         acMessage.Position.z);
            LogActorPlacement("Before move", pActor->formID, spdlog::level::debug);
            MoveActor(pActor, acMessage.WorldSpaceId, acMessage.CellId, acMessage.Position);
            LogActorPlacement("After move", pActor->formID, spdlog::level::debug);
        }

        // The owner's leveled pick rides the assignment response for actors we discovered ourselves
        ApplyLeveledNpcPick(pActor, acMessage.LeveledNpcPickId);
    }
}

void CharacterService::OnCharacterSpawn(const CharacterSpawnRequest& acMessage) const noexcept
{
    if (acMessage.OwnershipEpoch == 0)
    {
        spdlog::warn("Ignored spawn for actor {:X} because the ownership epoch is invalid", acMessage.ServerId);
        return;
    }

    auto remoteView = m_world.view<RemoteComponent>();
    const auto remoteItor = std::find_if(std::begin(remoteView), std::end(remoteView), [remoteView, Id = acMessage.ServerId](auto entity) { return remoteView.get<RemoteComponent>(entity).Id == Id; });

    if (remoteItor != std::end(remoteView))
    {
        auto& remoteComponent = remoteView.get<RemoteComponent>(*remoteItor);
        if (acMessage.OwnershipEpoch <= remoteComponent.OwnershipEpoch)
        {
            spdlog::warn("Character with remote id {:X} is already spawned.", acMessage.ServerId);
            return;
        }

        // A transfer was missed, so the updates relayed since then were dropped as stale. Catch up from the spawn state.
        spdlog::info("Adopting ownership epoch {} for spawned actor {:X}, the transfer from epoch {} was missed", acMessage.OwnershipEpoch, acMessage.ServerId, remoteComponent.OwnershipEpoch);
        remoteComponent.OwnershipEpoch = acMessage.OwnershipEpoch;
        remoteComponent.IsDead = acMessage.IsDead;

        InventoryService::ApplyRemoteInventory(m_world, *remoteItor, acMessage.InventoryContent);

        if (auto* pWaitingFor3D = m_world.try_get<WaitingFor3D>(*remoteItor))
        {
            pWaitingFor3D->SpawnRequest.InitialActorValues = acMessage.InitialActorValues;
            pWaitingFor3D->SpawnRequest.IsDead = acMessage.IsDead;
            pWaitingFor3D->SpawnRequest.OwnershipEpoch = acMessage.OwnershipEpoch;
        }
        else if (const auto* pFormIdComponent = m_world.try_get<FormIdComponent>(*remoteItor))
        {
            if (Actor* pActor = Cast<Actor>(TESForm::GetById(pFormIdComponent->Id)))
            {
                pActor->SetActorValues(acMessage.IsDead && !acMessage.IsPlayer && !pActor->IsDead()
                                          ? ValuesUntilKilled(acMessage.InitialActorValues)
                                          : acMessage.InitialActorValues);
                // RunRemoteUpdates completes death after the loaded body is ready.
                if (!acMessage.IsPlayer && !acMessage.IsDead)
                    RemoteDeathSystem::Apply(pActor, false);
            }
        }

        return;
    }

    Actor* pActor = nullptr;

    std::optional<entt::entity> entity;

    // Custom forms
    if (acMessage.FormId == GameId{})
    {
        TESNPC* pNpc = nullptr;

        entity = m_world.create();

        if (acMessage.BaseId != GameId{})
        {
            // Prefer the owner's resolved leveled pick over the lossy template base
            if (acMessage.LeveledNpcPickId != GameId{})
                pNpc = Cast<TESNPC>(TESForm::GetById(m_world.GetModSystem().GetGameId(acMessage.LeveledNpcPickId)));

            if (!pNpc)
                pNpc = Cast<TESNPC>(TESForm::GetById(m_world.GetModSystem().GetGameId(acMessage.BaseId)));

            if (!pNpc)
            {
                spdlog::error("Failed to retrieve NPC, it will not be spawned, possibly missing mod, base: {:X}:{:X}, form: {:X}:{:X}", acMessage.BaseId.BaseId, acMessage.BaseId.ModId, acMessage.FormId.BaseId, acMessage.FormId.ModId);
                return;
            }

            const auto cBaseBefore = SpawnDiagnostics::SnapshotBase(pNpc);
            pNpc->Deserialize(acMessage.AppearanceBuffer, acMessage.ChangeFlags);
            SpawnDiagnostics::OnBaseAppearanceLoaded(pNpc, cBaseBefore, acMessage.ServerId, acMessage.ChangeFlags);
        }
        else
        {
            // Players and npcs with temporary ref ids and base ids (usually random events)
            pNpc = TESNPC::Create(acMessage.AppearanceBuffer, acMessage.ChangeFlags);
            FaceGenSystem::Setup(m_world, *entity, acMessage.FaceTints);
        }

        pActor = Actor::Create(pNpc);
    }
    else
    {
        const uint32_t cActorId = World::Get().GetModSystem().GetGameId(acMessage.FormId);

        auto waitingView = m_world.view<FormIdComponent, WaitingForAssignmentComponent>();
        const auto waitingItor = std::find_if(std::begin(waitingView), std::end(waitingView), [waitingView, cActorId](auto entity) { return waitingView.get<FormIdComponent>(entity).Id == cActorId; });

        if (waitingItor != std::end(waitingView))
        {
            spdlog::info("Character with form id {:X} already has a spawn request in progress.", cActorId);
            return;
        }

        auto* const pForm = TESForm::GetById(cActorId);
        pActor = Cast<Actor>(pForm);

        if (!pActor)
        {
            spdlog::error("Failed to retrieve Actor {:X}, it will not be spawned, possibly missing mod", cActorId);
            spdlog::error("\tForm : {:X}", pForm ? pForm->formID : 0);
            return;
        }

        // Moving an uninitialized reference crashes (e.g. null race); discovery will request its assignment once it loads
        if (pActor->IsStillLoading())
        {
            spdlog::info("Skipped spawn for actor {:X} because it is still loading, server id: {:X}", cActorId, acMessage.ServerId);
            return;
        }

        // Enabling and killing it here would run its death scripts again, e.g. repeating quest stages and rewards
        if (acMessage.IsDead && pActor->IsDisabled() && pActor->GetExtension()->Reconciliation != ActorExtension::ReconciliationStage::WaitingForDisable)
        {
            spdlog::info("Skipped spawn for dead actor {:X} that is disabled locally, server id: {:X}", cActorId, acMessage.ServerId);
            return;
        }

        const auto view = m_world.view<FormIdComponent>();
        const auto itor = std::find_if(std::begin(view), std::end(view), [cActorId, view](entt::entity entity) { return view.get<FormIdComponent>(entity).Id == cActorId; });

        if (itor != std::end(view))
            entity = *itor;
        else
            entity = m_world.create();
    }

    if (!pActor)
    {
        spdlog::error("Actor object {:X} could not be created.", acMessage.ServerId);
        if (acMessage.FormId == GameId{} && entity)
            m_world.destroy(*entity);
        return;
    }

    spdlog::info("CharacterSpawnRequest, server id: {:X}, form id: {:X}, dead: {}", acMessage.ServerId, pActor->formID, acMessage.IsDead);

    // Pending reconciliation re-enables the actor after applying the owner's pick.
    if (pActor->IsDisabled() && pActor->GetExtension()->Reconciliation != ActorExtension::ReconciliationStage::WaitingForDisable)
    {
        spdlog::warn("Disabled actor is being re-enabled: {:X}", pActor->formID);
        pActor->EnableImpl();
    }

    pActor->GetExtension()->SetRemote(true);

    pActor->rotation.x = acMessage.Rotation.x;
    pActor->rotation.z = acMessage.Rotation.y;
    pActor->MoveTo(PlayerCharacter::Get()->parentCell, acMessage.Position);
    pActor->SetActorValues(acMessage.IsDead && !acMessage.IsPlayer && !pActor->IsDead()
                              ? ValuesUntilKilled(acMessage.InitialActorValues)
                              : acMessage.InitialActorValues);

    pActor->GetExtension()->SetPlayer(acMessage.IsPlayer);
    if (acMessage.IsPlayer)
    {
        pActor->SetIgnoreFriendlyHit(true);
        pActor->SetPlayerRespawnMode();
        m_world.emplace_or_replace<PlayerComponent>(*entity, acMessage.PlayerId);
    }

    // Let WaitingFor3D kill a new corpse once its loaded body can fall.
    if (pActor->IsDead() && !acMessage.IsDead)
    {
        spdlog::warn("Respawning actor {:X} on spawn, it's dead in this save but alive on the server", pActor->formID);
        pActor->Respawn();
    }

    spdlog::info("Spawn Request Is summon {}", acMessage.IsPlayerSummon);

    if (acMessage.IsPlayerSummon)
    {
        // Prevents remote summons agroing other players.
        pActor->SetCommandingActor(PlayerCharacter::Get()->GetHandle());

        // So it's known whose summon it is, see PvpHostilitySystem.
        if (acMessage.SummonerPlayerId != 0)
            m_world.emplace_or_replace<SummonOwnerComponent>(*entity, acMessage.SummonerPlayerId);
    }

    // Static references arrive with their own locally rolled leveled pick; conform to the owner's.
    if (acMessage.FormId != GameId{})
        ApplyLeveledNpcPick(pActor, acMessage.LeveledNpcPickId);

    m_world.emplace_or_replace<RemoteComponent>(*entity, acMessage.ServerId, pActor->formID, acMessage.OwnershipEpoch).IsDead = acMessage.IsDead;
    SpawnDiagnostics::OnRemoteSpawned(pActor, acMessage.ServerId, acMessage.FormId == GameId{}, acMessage.IsPlayer);

    auto& interpolationComponent = InterpolationSystem::Setup(m_world, *entity);
    interpolationComponent.Position = acMessage.Position;

    AnimationSystem::Setup(m_world, *entity);

    m_world.emplace_or_replace<WaitingFor3D>(*entity, acMessage);

    auto& remoteAnimationComponent = m_world.get<RemoteAnimationComponent>(*entity);

    AnimationSystem::AddActionsForReplay(remoteAnimationComponent, acMessage.ActionsToReplay);

#if (!IS_MASTER)
    m_world.emplace_or_replace<ReplayedActionsDebugComponent>(*entity, acMessage.ActionsToReplay);
#endif
}

void CharacterService::OnReferencesMoveRequest(const ServerReferencesMoveRequest& acMessage) const noexcept
{
    // When it came off the network, not when this frame got to it. Otherwise a long frame on our side would look like
    // network jitter and make every remote actor play further behind for seconds.
    const double cArrivalTime = m_transport.GetMessageReceiveTime();

    auto view = m_world.view<RemoteComponent, InterpolationComponent>();

    for (const auto& [serverId, movement] : acMessage.Updates)
    {
        auto itor = std::find_if(std::begin(view), std::end(view), [serverId = serverId, view](entt::entity entity) { return view.get<RemoteComponent>(entity).Id == serverId; });

        if (itor == std::end(view))
            continue;

        auto& interpolationComponent = view.get<InterpolationComponent>(*itor);

        InterpolationComponent::TimePoint point;
        point.Tick = acMessage.Tick;
        point.Position = movement.Position;
        point.Rotation = {movement.Rotation.x, 0.f, movement.Rotation.y};
        point.Variables = movement.Variables;
        point.Direction = movement.Direction;
        point.HasLookAt = movement.HasLookAt;
        point.LookDirection = movement.LookDirection;

        InterpolationSystem::AddPoint(interpolationComponent, std::move(point), cArrivalTime);
    }
}

void CharacterService::OnNotifyActionEvents(const NotifyActionEvents& acMessage) const noexcept
{
    auto view = m_world.view<RemoteComponent, RemoteAnimationComponent>();

    for (const auto& [serverId, actions] : acMessage.Actions)
    {
        auto itor = std::find_if(std::begin(view), std::end(view), [serverId = serverId, view](entt::entity entity) { return view.get<RemoteComponent>(entity).Id == serverId; });

        const bool cIsPaired = std::any_of(actions.begin(), actions.end(), [](const ActionEvent& acAction) { return acAction.EventName.starts_with("pa_"); });
        if (cIsPaired)
            spdlog::info("Received a paired animation for server id {:X}, copy found: {}", serverId, itor != std::end(view));

        if (itor == std::end(view))
            continue;

        auto& animationComponent = view.get<RemoteAnimationComponent>(*itor);

        // Played once the actor's playback clock reaches their tick, in step with its movement
        for (const auto& action : actions)
        {
            animationComponent.TimePoints.push_back(action);
        }
    }
}

void CharacterService::OnActionEvent(const ActionEvent& acActionEvent) const noexcept
{
    auto view = m_world.view<LocalAnimationComponent, FormIdComponent>();
    const auto itor = std::find_if(std::begin(view), std::end(view), [id = acActionEvent.ActorId, view](entt::entity entity) { return view.get<FormIdComponent>(entity).Id == id; });

    if (itor != std::end(view))
    {
        auto& localComponent = view.get<LocalAnimationComponent>(*itor);

        // Some NPCs perform the same action every frame, e.g. trying to put away a weapon in a pose that doesn't allow it.
        // Their copies need it now and then, not hundreds of times a second.
        constexpr uint64_t cMinRepeatDelay = 100;
        constexpr uint32_t cPlayerId = 0x14;
        const auto& last = localComponent.LastProcessedAction;
        if (acActionEvent.ActorId != cPlayerId && acActionEvent.Tick - last.Tick < cMinRepeatDelay && acActionEvent.ActionId == last.ActionId && acActionEvent.IdleId == last.IdleId &&
            acActionEvent.TargetId == last.TargetId && acActionEvent.Type == last.Type && acActionEvent.EventName == last.EventName)
            return;

        localComponent.LastProcessedAction = acActionEvent;
        localComponent.Append(acActionEvent);

        if (AnimationSystem::IsStoryIdle(Cast<Actor>(TESForm::GetById(acActionEvent.ActorId)), acActionEvent, localComponent.LastLoggedIdleId))
            spdlog::info("Idle {} ({:X}) of local NPC {:X} sent", acActionEvent.EventName.c_str(), acActionEvent.IdleId, acActionEvent.ActorId);

        // More than this and the actor's copies can't play one action a frame, see AnimationSystem::Update
        constexpr uint64_t cRateWindow = 5000;
        constexpr uint32_t cManyActions = 150;
        const uint64_t cNow = m_world.GetTick();
        ++localComponent.RateCount;
        if (cNow - localComponent.RateStartTick >= cRateWindow)
        {
            if (localComponent.RateCount >= cManyActions)
                spdlog::warn(
                    "Actor {:X} sent {} actions in {} ms, last {} (action {:X}, idle {:X})", acActionEvent.ActorId, localComponent.RateCount, cNow - localComponent.RateStartTick,
                    acActionEvent.EventName.c_str(), acActionEvent.ActionId, acActionEvent.IdleId);
            localComponent.RateCount = 0;
            localComponent.RateStartTick = cNow;
        }
    }
    else if (m_transport.IsOnline())
    {
        // A `LocalAnimationComponent` is not attached yet, but the actor already exists and is running animations

        auto view = m_world.view<FormIdComponent, EarlyAnimationBufferComponent>();
        const auto itor = std::find_if(std::begin(view), std::end(view), [id = acActionEvent.ActorId, view](entt::entity entity) { return view.get<FormIdComponent>(entity).Id == id; });

        if (itor != std::end(view))
        {
            view.get<EarlyAnimationBufferComponent>(*itor).Actions.push_back(acActionEvent);
        }
    }
}

void CharacterService::OnFactionsChanges(const NotifyFactionsChanges& acEvent) const noexcept
{
    auto view = m_world.view<RemoteComponent, FormIdComponent, CacheComponent>();

    for (const auto& [id, factions] : acEvent.Changes)
    {
        const auto itor = std::find_if(std::begin(view), std::end(view), [id = id, view](entt::entity entity) { return view.get<RemoteComponent>(entity).Id == id; });

        if (itor != std::end(view))
        {
            auto& formIdComponent = view.get<FormIdComponent>(*itor);

            auto* const pActor = Cast<Actor>(TESForm::GetById(formIdComponent.Id));
            if (!pActor)
                return;

            auto& cacheComponent = view.get<CacheComponent>(*itor);
            cacheComponent.FactionsContent = factions;

            pActor->SetFactions(cacheComponent.FactionsContent);
        }
    }
}

void CharacterService::OnOwnershipTransfer(const NotifyOwnershipTransfer& acMessage) noexcept
{
    if (acMessage.OwnershipEpoch == 0)
    {
        spdlog::warn("Ignored ownership update for actor {:X} because the epoch is invalid", acMessage.ServerId);
        return;
    }

    auto entity = Utils::FindEntityByServerId(acMessage.ServerId);
    if (entity && !m_world.any_of<LocalComponent, RemoteComponent>(*entity))
        entity.reset();

    const uint32_t currentEpoch = entity ? OwnershipSystem::GetOwnershipEpoch(m_world, *entity) : 0;

    if (currentEpoch != 0 && acMessage.OwnershipEpoch <= currentEpoch)
    {
        spdlog::debug("Ignored stale ownership update for actor {:X} at epoch {}; current epoch is {}", acMessage.ServerId, acMessage.OwnershipEpoch, currentEpoch);
        return;
    }

    const bool isLocalOwner = acMessage.OwnerPlayerId == m_transport.GetLocalPlayerId();
    if (!entity)
    {
        // A transfer does not contain enough form data to recreate an unknown actor. Decline so the server can try another loaded client.
        if (isLocalOwner)
            DeclineOwnership(acMessage.ServerId, acMessage.OwnershipEpoch);
        else
            spdlog::debug("Ignored ownership update for unknown actor {:X} at epoch {}", acMessage.ServerId, acMessage.OwnershipEpoch);
        return;
    }

    const entt::entity cEntity = *entity;
    const auto* pFormIdComponent = m_world.try_get<FormIdComponent>(cEntity);
    Actor* pActor = pFormIdComponent ? Cast<Actor>(TESForm::GetById(pFormIdComponent->Id)) : nullptr;

    // Preserve the accepted epoch's pick for actors that still need to be created.
    if (auto* pWaitingFor3D = m_world.try_get<WaitingFor3D>(cEntity))
        pWaitingFor3D->SpawnRequest.LeveledNpcPickId = acMessage.LeveledNpcPickId;

    if (isLocalOwner)
    {
        if (!pFormIdComponent || !CanApplyInventory(pActor) ||
            (acMessage.CurrentActorData.IsDead && !pActor->IsDead() && !RemoteDeathSystem::CanKill(pActor)))
        {
            uint32_t cachedRefId = pFormIdComponent ? pFormIdComponent->Id : 0;
            if (const auto* pRemoteComponent = m_world.try_get<RemoteComponent>(cEntity))
                cachedRefId = pRemoteComponent->CachedRefId;

            if (pActor)
                pActor->GetExtension()->SetRemote(true);

            m_world.remove<LocalAnimationComponent, LocalComponent>(cEntity);
            if (m_world.all_of<RemoteComponent>(cEntity))
                m_world.get<RemoteComponent>(cEntity).OwnershipEpoch = acMessage.OwnershipEpoch;
            else if (cachedRefId != 0)
                m_world.emplace<RemoteComponent>(cEntity, acMessage.ServerId, cachedRefId, acMessage.OwnershipEpoch);

            if (auto* pRemote = m_world.try_get<RemoteComponent>(cEntity))
                pRemote->IsDead = acMessage.CurrentActorData.IsDead;

            spdlog::warn("Declined ownership of actor {:X} at epoch {} because the actor is not ready", acMessage.ServerId, acMessage.OwnershipEpoch);
            DeclineOwnership(acMessage.ServerId, acMessage.OwnershipEpoch);
            return;
        }

        // Reconcile while hooks still treat the actor as remote/non-authoritative.
        pActor->GetExtension()->SetRemote(true);
        m_world.remove<LocalAnimationComponent, LocalComponent>(cEntity);
        m_world.emplace_or_replace<RemoteComponent>(cEntity, acMessage.ServerId, pFormIdComponent->Id, acMessage.OwnershipEpoch);

        ReconcileActorData(cEntity, pActor, acMessage.OwnershipEpoch, acMessage.CurrentActorData, true, true);
        ApplyLeveledNpcPick(pActor, acMessage.LeveledNpcPickId);

        DeleteRemoteEntityComponents(cEntity);
        CacheSystem::Setup(m_world, cEntity, pActor);
        m_world.emplace_or_replace<LocalAnimationComponent>(cEntity);
        auto& localComponent = m_world.emplace_or_replace<LocalComponent>(cEntity, acMessage.ServerId, acMessage.OwnershipEpoch);
        localComponent.IsDead = acMessage.CurrentActorData.IsDead;
        localComponent.IsWeaponDrawn = acMessage.CurrentActorData.IsWeaponDrawn;

        // LocalComponent is installed only after canonical reconciliation is complete.
        pActor->GetExtension()->SetRemote(false);
        spdlog::info("Gained ownership of actor {:X} at epoch {}, form id: {:X}", acMessage.ServerId, acMessage.OwnershipEpoch, pActor->formID);
        return;
    }

    if (pActor)
        pActor->GetExtension()->SetRemote(true);

    m_world.remove<LocalAnimationComponent, LocalComponent>(cEntity);

    if (pFormIdComponent)
    {
        m_world.emplace_or_replace<RemoteComponent>(cEntity, acMessage.ServerId, pFormIdComponent->Id, acMessage.OwnershipEpoch);

        // The new owner carries on from its own, older view of the actor and stamps snapshots with its own clock, so the
        // previous owner's snapshots and timing estimates would only drag the actor back. Start over from where it is now.
        const auto* pOldInterpolationComponent = m_world.try_get<InterpolationComponent>(cEntity);
        const glm::vec3 cPosition = pActor ? pActor->position : (pOldInterpolationComponent ? pOldInterpolationComponent->Position : glm::vec3{});
        InterpolationSystem::Setup(m_world, cEntity).Position = cPosition;
        m_world.remove<PendingOwnerUpdatesComponent>(cEntity);

        if (!m_world.all_of<RemoteAnimationComponent>(cEntity))
            AnimationSystem::Setup(m_world, cEntity);
    }
    else if (auto* pRemoteComponent = m_world.try_get<RemoteComponent>(cEntity))
    {
        pRemoteComponent->OwnershipEpoch = acMessage.OwnershipEpoch;
    }

    ReconcileActorData(cEntity, pActor, acMessage.OwnershipEpoch, acMessage.CurrentActorData, true, false);
    if (pActor)
        ApplyLeveledNpcPick(pActor, acMessage.LeveledNpcPickId);

    spdlog::info(
        "Actor {:X} is now owned by player {:X} at epoch {}, form id: {:X}", acMessage.ServerId, acMessage.OwnerPlayerId, acMessage.OwnershipEpoch, pActor ? pActor->formID : 0);

    // The leader owns every actor it has loaded. It gets here when an actor went to someone else while the leader wasn't
    // ready for it, or when a stale claim was answered with the current owner. Without 3D the grant would only be declined.
    if (pFormIdComponent && pActor && pActor->GetNiNode() && !m_world.all_of<WaitingFor3D>(cEntity))
        ProcessNewEntity(cEntity);
}

void CharacterService::OnRemoveCharacter(const NotifyRemoveCharacter& acMessage) const noexcept
{
    const auto entity = Utils::FindEntityByServerId(acMessage.ServerId);
    if (!entity || !m_world.any_of<LocalComponent, RemoteComponent>(*entity))
        return;

    const entt::entity cEntity = *entity;
    const auto* pFormIdComponent = m_world.try_get<FormIdComponent>(cEntity);
    Actor* pActor = pFormIdComponent ? Cast<Actor>(TESForm::GetById(pFormIdComponent->Id)) : nullptr;

    if (m_world.all_of<LocalComponent>(cEntity))
    {
        // The server only drops an actor once nobody accepts it, so we can still be holding it as local when our assignment
        // request was answered after we had declined the same grant. Streaming it under the old id would sync nothing.
        spdlog::warn("Server removed actor {:X} while it is still owned locally", acMessage.ServerId);
        m_world.remove<LocalAnimationComponent, LocalComponent>(cEntity);
    }
    else
    {
        if (pActor && pActor->IsTemporary())
        {
            CharacterService::DeleteTempActor(pActor->formID);
            pActor = nullptr;
        }
        else if (pActor)
            pActor->GetExtension()->SetRemote(false);

        DeleteRemoteEntityComponents(cEntity);
    }

    // Nobody owns the actor on the server anymore, so if it is still loaded here, ask for it instead of running it unsynced.
    if (pActor && pActor->GetNiNode() && !pActor->GetExtension()->IsPlayer())
    {
        spdlog::info("Requesting assignment of actor {:X} after the server removed it, server id: {:X}", pActor->formID, acMessage.ServerId);
        ProcessNewEntity(cEntity);
    }
}

void CharacterService::OnNotifyRespawn(const NotifyRespawn& acMessage) const noexcept
{
    auto view = m_world.view<FormIdComponent, RemoteComponent>();
    const auto entityIt = std::find_if(view.begin(), view.end(), [view, id = acMessage.ActorId](auto aEntity) { return view.get<RemoteComponent>(aEntity).Id == id; });

    if (entityIt == view.end())
    {
        spdlog::error("Actor to respawn not found in: {:X}", acMessage.ActorId);
        return;
    }

    const auto cId = *entityIt;

    auto& formIdComponent = view.get<FormIdComponent>(cId);
    CancelServerAssignment(*entityIt, formIdComponent.Id);

    m_world.remove<EarlyAnimationBufferComponent>(cId);

    if (m_world.all_of<FormIdComponent>(cId))
        m_world.remove<FormIdComponent>(cId);

    if (m_world.orphan(cId))
        m_world.destroy(cId);

    RequestRespawn request;
    request.ActorId = acMessage.ActorId;

    spdlog::info("Respawning remote server id {:X}, its owner changed form", acMessage.ActorId);
    m_transport.Send(request);
}

void CharacterService::OnBeastFormChange(const BeastFormChangeEvent& acEvent) const noexcept
{
    auto view = m_world.view<FormIdComponent>();

    const auto it = std::find_if(view.begin(), view.end(), [view](auto entity) { return view.get<FormIdComponent>(entity).Id == 0x14; });

    std::optional<uint32_t> serverIdRes = Utils::GetServerId(*it);
    if (!serverIdRes.has_value())
    {
        spdlog::error("{}: failed to find server id", __FUNCTION__);
        return;
    }

    uint32_t serverId = serverIdRes.value();

    RequestRespawn request;
    request.ActorId = serverId;

    Actor* pActor = Utils::GetByServerId<Actor>(serverId);
    if (!pActor)
    {
        spdlog::warn(__FUNCTION__ ": could not find actor for server id {:X}", serverId);
        return;
    }

    TESNPC* pNpc = Cast<TESNPC>(pActor->baseForm);
    if (!pNpc)
    {
        spdlog::warn(__FUNCTION__ ": could not find actor baseform for server id {:X}", serverId);
        return;
    }

    pNpc->Serialize(&request.AppearanceBuffer);
    request.ChangeFlags = pNpc->GetChangeFlags();

    spdlog::info("Changed form (race {:X}), asking the other players to respawn our copy (server id {:X})", pActor->race ? pActor->race->formID : 0, serverId);
    m_transport.Send(request);
}

namespace
{
constexpr uint32_t kPlayerFactionId = 0xDB1;

// A mount bought by one player stays owned by its stable's faction on every other client, because the owner is only set by
// the buying client's script, so the others get "steal" and a bounty when they ride it. Party members own each other's mounts.
void ShareMountOwnerWithParty(Actor* apMount) noexcept
{
    auto* pOwnership = Cast<ExtraOwnership>(apMount->extraData.GetByType(ExtraDataType::Ownership));
    TESForm* pPlayerFaction = TESForm::GetById(kPlayerFactionId);
    if (!pOwnership || !pOwnership->owner || !pPlayerFaction || pOwnership->owner == pPlayerFaction)
        return;

    spdlog::info("Mount {:X}: owner {:X} -> {:X} for a party rider", apMount->formID, pOwnership->owner->formID, pPlayerFaction->formID);
    pOwnership->owner = pPlayerFaction;
}
} // namespace

void CharacterService::OnMountEvent(const MountEvent& acEvent) const noexcept
{
    auto view = m_world.view<FormIdComponent>();

    const auto riderIt = std::find_if(std::begin(view), std::end(view), [id = acEvent.RiderID, view](auto entity) { return view.get<FormIdComponent>(entity).Id == id; });

    if (riderIt == std::end(view))
    {
        spdlog::warn("Rider not found, form id: {:X}", acEvent.RiderID);
        return;
    }

    const entt::entity cRiderEntity = *riderIt;
    const auto* pRiderLocalComponent = m_world.try_get<LocalComponent>(cRiderEntity);
    if (!pRiderLocalComponent)
        return;

    const auto mountIt = std::find_if(std::begin(view), std::end(view), [id = acEvent.MountID, view](auto entity) { return view.get<FormIdComponent>(entity).Id == id; });

    if (mountIt == std::end(view))
    {
        spdlog::warn("Mount not found, form id: {:X}", acEvent.MountID);
        return;
    }

    const entt::entity cMountEntity = *mountIt;

    uint32_t mountServerId = 0;
    uint32_t mountOwnershipEpoch = 0;
    if (const auto* pMountLocalComponent = m_world.try_get<LocalComponent>(cMountEntity))
    {
        mountServerId = pMountLocalComponent->Id;
        mountOwnershipEpoch = pMountLocalComponent->OwnershipEpoch;
    }
    else if (const auto* pMountRemoteComponent = m_world.try_get<RemoteComponent>(cMountEntity))
    {
        mountServerId = pMountRemoteComponent->Id;
        mountOwnershipEpoch = pMountRemoteComponent->OwnershipEpoch;
    }
    else
        return;

    MountRequest request{};
    request.RiderId = pRiderLocalComponent->Id;
    request.RiderOwnershipEpoch = pRiderLocalComponent->OwnershipEpoch;
    request.MountId = mountServerId;
    request.MountOwnershipEpoch = mountOwnershipEpoch;

    m_occupiedMounts[mountServerId] = pRiderLocalComponent->Id;
    m_pendingMounts[mountServerId] = std::chrono::steady_clock::now();
    RefreshOccupiedMountForms();
    m_transport.Send(request);
}

void CharacterService::OnNotifyMount(const NotifyMount& acMessage) const noexcept
{
    if (acMessage.Dismount)
    {
        m_occupiedMounts.erase(acMessage.MountId);
        RefreshOccupiedMountForms();
        return;
    }

    m_occupiedMounts[acMessage.MountId] = acMessage.RiderId;
    RefreshOccupiedMountForms();

    auto remoteView = m_world.view<RemoteComponent, FormIdComponent>();

    const auto riderIt = std::find_if(std::begin(remoteView), std::end(remoteView), [remoteView, Id = acMessage.RiderId](auto entity) { return remoteView.get<RemoteComponent>(entity).Id == Id; });

    if (riderIt == std::end(remoteView))
    {
        spdlog::warn("Rider with remote id {:X} not found.", acMessage.RiderId);
        return;
    }

    auto& riderFormIdComponent = remoteView.get<FormIdComponent>(*riderIt);
    TESForm* pRiderForm = TESForm::GetById(riderFormIdComponent.Id);
    Actor* pRider = Cast<Actor>(pRiderForm);
    if (!pRider)
        return;

    const auto mountIt = std::find_if(std::begin(remoteView), std::end(remoteView), [remoteView, Id = acMessage.MountId](auto entity) { return remoteView.get<RemoteComponent>(entity).Id == Id; });
    if (mountIt == std::end(remoteView))
    {
        spdlog::warn("Cannot apply mount update because mount {:X} is unavailable", acMessage.MountId);
        return;
    }

    const auto& mountFormIdComponent = remoteView.get<FormIdComponent>(*mountIt);
    Actor* pMount = Cast<Actor>(TESForm::GetById(mountFormIdComponent.Id));
    if (!pMount)
        return;

    const auto* pRiderPlayer = m_world.try_get<PlayerComponent>(*riderIt);
    if (pRiderPlayer)
    {
        const auto& cMembers = m_world.GetPartyService().GetPartyMembers();
        if (std::find(cMembers.begin(), cMembers.end(), pRiderPlayer->Id) != cMembers.end())
            ShareMountOwnerWithParty(pMount);
    }

    pRider->InitiateMountPackage(pMount);
}

bool CharacterService::IsMountOccupiedByOther(const uint32_t aMountFormId, const uint32_t aRiderFormId) const noexcept
{
    std::lock_guard guard(m_occupiedMountFormsLock);
    const auto it = m_occupiedMountForms.find(aMountFormId);
    return it != m_occupiedMountForms.end() && it->second != aRiderFormId;
}

void CharacterService::RefreshOccupiedMountForms() const noexcept
{
    Map<uint32_t, uint32_t> serverToForm;
    const auto view = m_world.view<FormIdComponent>();
    for (auto entity : view)
    {
        // Not Utils::GetServerId: it logs every entity still waiting for its server id, and this runs every 250 ms
        const uint32_t cFormId = view.get<FormIdComponent>(entity).Id;
        if (const auto* pLocal = m_world.try_get<LocalComponent>(entity))
            serverToForm[pLocal->Id] = cFormId;
        else if (const auto* pRemote = m_world.try_get<RemoteComponent>(entity))
            serverToForm[pRemote->Id] = cFormId;
    }

    Map<uint32_t, uint32_t> occupiedForms;
    for (auto it = m_occupiedMounts.begin(); it != m_occupiedMounts.end();)
    {
        const auto riderIt = serverToForm.find(it->second);
        // The rider left the game or its entity is gone: the mount is free
        if (riderIt == serverToForm.end())
        {
            it = m_occupiedMounts.erase(it);
            continue;
        }

        if (const auto mountIt = serverToForm.find(it->first); mountIt != serverToForm.end())
            occupiedForms[mountIt->second] = riderIt->second;
        ++it;
    }

    std::lock_guard guard(m_occupiedMountFormsLock);
    m_occupiedMountForms = std::move(occupiedForms);
}

namespace
{
bool ReadNodeWorld(NiAVObject* apNode, glm::vec3& aOut) noexcept
{
    if (!apNode)
        return false;
    aOut = apNode->worldTranslate;
    return true;
}
} // namespace

// A mount attempt can fail before the engine links rider and mount: InitiateMountPackage (37905) only queues an AI package,
// so no interaction ever ends for HookEndInteraction to see. A mount the rider hasn't reached in time is freed.
void CharacterService::RunPendingMountUpdates() noexcept
{
    constexpr auto cPollInterval = 250ms;
    // shortcut: an NPC rider walking to a far mount for more than this frees it early; needs a verified
    // "mount package still running" signal to fix
    constexpr auto cClimbTimeout = 6000ms;
    static std::chrono::steady_clock::time_point s_lastPoll;

    const auto now = std::chrono::steady_clock::now();
    if (m_occupiedMounts.empty() || now - s_lastPoll < cPollInterval)
        return;
    s_lastPoll = now;

    // Riders that left the game free their mounts
    RefreshOccupiedMountForms();

    Vector<uint32_t> expiredMounts;
    for (auto it = m_pendingMounts.begin(); it != m_pendingMounts.end();)
    {
        const uint32_t mountId = it->first;
        if (!m_occupiedMounts.contains(mountId))
        {
            it = m_pendingMounts.erase(it);
            continue;
        }

        Actor* pMount = nullptr;
        for (auto entity : m_world.view<FormIdComponent>())
        {
            const auto* pLocal = m_world.try_get<LocalComponent>(entity);
            const auto* pRemote = m_world.try_get<RemoteComponent>(entity);
            if ((pLocal && pLocal->Id == mountId) || (pRemote && pRemote->Id == mountId))
            {
                pMount = Cast<Actor>(TESForm::GetById(m_world.get<FormIdComponent>(entity).Id));
                break;
            }
        }

        // The engine linked them (41540 adds ExtraInteraction to both): HookEndInteraction takes it from here
        if (pMount && pMount->extraData.GetByType(ExtraDataType::Interaction))
        {
            it = m_pendingMounts.erase(it);
            continue;
        }

        if (now - it->second >= cClimbTimeout)
            expiredMounts.push_back(mountId);
        ++it;
    }

    for (const uint32_t cMountId : expiredMounts)
        FreeMount(cMountId);
}

void CharacterService::OnDismountEvent(const DismountEvent& acEvent) const noexcept
{
    std::optional<uint32_t> riderId;
    std::optional<uint32_t> mountId;
    const auto view = m_world.view<FormIdComponent>();
    for (auto entity : view)
    {
        const uint32_t cFormId = view.get<FormIdComponent>(entity).Id;
        if (cFormId == acEvent.RiderID)
        {
            if (const auto* pRiderLocal = m_world.try_get<LocalComponent>(entity))
                riderId = pRiderLocal->Id;
        }
        else if (cFormId == acEvent.MountID)
            mountId = Utils::GetServerId(entity);
    }

    if (!riderId || !mountId)
        return;

    const auto it = m_occupiedMounts.find(*mountId);
    if (it != m_occupiedMounts.end() && it->second == *riderId)
        FreeMount(*mountId);
}

void CharacterService::FreeMount(const uint32_t aMountId) const noexcept
{
    const auto occupiedIt = m_occupiedMounts.find(aMountId);
    if (occupiedIt == m_occupiedMounts.end())
        return;

    const uint32_t riderId = occupiedIt->second;
    m_occupiedMounts.erase(occupiedIt);
    m_pendingMounts.erase(aMountId);
    RefreshOccupiedMountForms();

    const LocalComponent* pRiderLocal = nullptr;
    const LocalComponent* pMountLocal = nullptr;
    for (auto entity : m_world.view<LocalComponent>())
    {
        const auto& local = m_world.get<LocalComponent>(entity);
        if (local.Id == riderId)
            pRiderLocal = &local;
        else if (local.Id == aMountId)
            pMountLocal = &local;
    }

    // The server only takes a dismount from the mount's owner
    if (!pRiderLocal || !pMountLocal)
        return;

    MountRequest request{};
    request.RiderId = pRiderLocal->Id;
    request.RiderOwnershipEpoch = pRiderLocal->OwnershipEpoch;
    request.MountId = aMountId;
    request.MountOwnershipEpoch = pMountLocal->OwnershipEpoch;
    request.Dismount = true;
    m_transport.Send(request);
    spdlog::info("Mount {:X} freed by rider {:X}", aMountId, riderId);
}

void CharacterService::OnInitPackageEvent(const InitPackageEvent& acEvent) const noexcept
{
    if (!m_transport.IsConnected())
        return;

    auto view = m_world.view<FormIdComponent>();

    const auto actorIt = std::find_if(std::begin(view), std::end(view), [id = acEvent.ActorId, view](auto entity) { return view.get<FormIdComponent>(entity).Id == id; });

    if (actorIt == std::end(view))
        return;

    const entt::entity cActorEntity = *actorIt;

    std::optional<uint32_t> actorServerIdRes = Utils::GetServerId(cActorEntity);
    if (!actorServerIdRes.has_value())
    {
        spdlog::error("{}: failed to find server id", __FUNCTION__);
        return;
    }

    NewPackageRequest request;
    request.ActorId = actorServerIdRes.value();
    if (!m_world.GetModSystem().GetServerModId(acEvent.PackageId, request.PackageId.ModId, request.PackageId.BaseId))
        return;

    m_transport.Send(request);
}

void CharacterService::OnNotifyNewPackage(const NotifyNewPackage& acMessage) const noexcept
{
    auto remoteView = m_world.view<RemoteComponent, FormIdComponent>();
    const auto remoteIt = std::find_if(std::begin(remoteView), std::end(remoteView), [remoteView, Id = acMessage.ActorId](auto entity) { return remoteView.get<RemoteComponent>(entity).Id == Id; });

    if (remoteIt == std::end(remoteView))
    {
        spdlog::warn("Actor for package with remote id {:X} not found.", acMessage.ActorId);
        return;
    }

    auto formIdComponent = remoteView.get<FormIdComponent>(*remoteIt);

    const TESForm* pForm = TESForm::GetById(formIdComponent.Id);
    Actor* pActor = Cast<Actor>(pForm);

    const uint32_t cPackageFormId = World::Get().GetModSystem().GetGameId(acMessage.PackageId);
    const TESForm* pPackageForm = TESForm::GetById(cPackageFormId);
    if (!pPackageForm)
    {
        spdlog::warn("Actor package not found, base id: {:X}, mod id: {:X}", acMessage.PackageId.BaseId, acMessage.PackageId.ModId);
        return;
    }

    TESPackage* pPackage = Cast<TESPackage>(pPackageForm);

    // The actor can be gone here while its owner still sends updates for it
    if (!pActor || !pPackage)
    {
        spdlog::warn("Skipped package {:X} for actor {:X}, actor found: {}, package found: {}", cPackageFormId, formIdComponent.Id, pActor != nullptr, pPackage != nullptr);
        return;
    }

    pActor->SetPackage(pPackage);
}

void CharacterService::OnAddExperienceEvent(const AddExperienceEvent& acEvent) noexcept
{
    m_cachedExperience += acEvent.Experience;
}

void CharacterService::OnNotifySyncExperience(const NotifySyncExperience& acMessage) noexcept
{
    PlayerCharacter* pPlayer = PlayerCharacter::Get();

    if (PlayerCharacter::LastUsedCombatSkill == -1)
        return;

    pPlayer->AddSkillExperience(PlayerCharacter::LastUsedCombatSkill, acMessage.Experience);
}

// Whether the phase waits on a package of an NPC remote here. Packages only complete on the client running the NPC's AI,
// so this copy of the scene can't get past the phase on its own.
static bool IsPhaseStuckOnRemotePackage(BGSScene* apScene, uint32_t aPhaseIndex) noexcept
{
    // A phase with completion conditions ends once they pass, even mid-action, so this copy catches up within milliseconds.
    const BGSScenePhase* pPhase = apScene->phases[aPhaseIndex];
    if (!pPhase || pPhase->HasCompletionConditions())
        return false;

    for (BGSSceneAction* pAction : apScene->actions)
    {
        if (!pAction || pAction->GetType() != BGSSceneAction::Type::kPackage || !pAction->BlocksPhase(aPhaseIndex))
            continue;

        Actor* pActor = Cast<Actor>(apScene->owningQuest ? apScene->owningQuest->GetAliasedRef(pAction->actorId) : nullptr);
        ActorExtension* pExtension = pActor ? pActor->GetExtension() : nullptr;
        if (pExtension && pExtension->IsRemote())
            return true;
    }

    return false;
}

// Whether the local copy of the line's scene voices it itself or already did, so the sender's would cut it off and end the
// phase early. A copy stuck in an earlier phase on a remote NPC's package never reaches the line, so it plays the sender's.
static bool IsLineVoicedByLocalScene(Actor* apActor, const GameId& acSceneId, uint32_t aScenePhase) noexcept
{
    BGSScene* pScene = apActor->GetCurrentScene();
    if (!acSceneId || !pScene || !pScene->isPlaying || pScene->formID != World::Get().GetModSystem().GetGameId(acSceneId))
        return false;

    // At or past the sender's phase. A phase index past the end means the scene is starting or ending here.
    const uint32_t cPhase = pScene->currentPhaseIndex;
    if (cPhase >= aScenePhase || cPhase >= pScene->phases.length)
        return true;

    return !IsPhaseStuckOnRemotePackage(pScene, cPhase);
}

void CharacterService::OnDialogueEvent(const DialogueEvent& acEvent) noexcept
{
    if (!m_transport.IsConnected())
        return;

    // Nearly every line comes in twice within a few milliseconds. Sent twice, it would restart on the other games.
    const auto cNow = std::chrono::steady_clock::now();
    const bool cIsRepeat = acEvent.ActorID == m_lastVoiceActorId && acEvent.VoiceFile == m_lastVoiceFile && cNow - m_lastVoiceTime < kVoiceRepeatWindow;
    m_lastVoiceActorId = acEvent.ActorID;
    m_lastVoiceFile = acEvent.VoiceFile;
    m_lastVoiceTime = cNow;
    if (cIsRepeat)
    {
        spdlog::debug("Not sending the voice line of {:X} again: {}", acEvent.ActorID, acEvent.VoiceFile);
        return;
    }

    auto view = m_world.view<FormIdComponent>(entt::exclude<ObjectComponent>);
    auto entityIt = std::find_if(view.begin(), view.end(), [view, formId = acEvent.ActorID](auto entity) { return view.get<FormIdComponent>(entity).Id == formId; });

    if (entityIt == view.end())
        return;

    auto serverIdRes = Utils::GetServerId(*entityIt);
    if (!serverIdRes)
    {
        spdlog::error("{}: server id not found for form id {:X}", __FUNCTION__, acEvent.ActorID);
        return;
    }

    DialogueRequest request{};
    request.ServerId = serverIdRes.value();
    request.SoundFilename = acEvent.VoiceFile;
    if (acEvent.SceneID && m_world.GetModSystem().GetServerModId(acEvent.SceneID, request.SceneId))
        request.ScenePhase = acEvent.ScenePhase;

    m_transport.Send(request);
}

void CharacterService::OnNotifyDialogue(const NotifyDialogue& acMessage) noexcept
{
    // A member can initiate dialogue with an NPC owned by this client.
    Actor* pActor = Utils::GetByServerId<Actor>(acMessage.ServerId);
    if (!pActor)
        return;

    // Every client plays scenes itself, the local copy usually voices the line. Menu and other-scene lines still play.
    if (IsLineVoicedByLocalScene(pActor, acMessage.SceneId, acMessage.ScenePhase))
    {
        spdlog::info(
            "Skipping remote dialogue for actor {:X}, sender's phase {}, it plays the same scene {:X} here, file: {}", pActor->formID, acMessage.ScenePhase,
            pActor->GetCurrentScene()->formID, acMessage.SoundFilename);
        return;
    }

    pActor->StopCurrentDialogue(true);
    pActor->SpeakSound(acMessage.SoundFilename.c_str());
}

void CharacterService::OnSubtitleEvent(const SubtitleEvent& acEvent) noexcept
{
    if (!m_transport.IsConnected())
        return;

    auto view = m_world.view<FormIdComponent>(entt::exclude<ObjectComponent>);
    auto entityIt = std::find_if(view.begin(), view.end(), [view, formId = acEvent.SpeakerID](auto entity) { return view.get<FormIdComponent>(entity).Id == formId; });

    if (entityIt == view.end())
        return;

    auto serverIdRes = Utils::GetServerId(*entityIt);
    if (!serverIdRes)
    {
        spdlog::error("{}: server id not found for form id {:X}", __FUNCTION__, acEvent.SpeakerID);
        return;
    }

    SubtitleRequest request{};
    request.ServerId = serverIdRes.value();
    request.Text = acEvent.Text;
    request.TopicFormId = acEvent.TopicFormID;
    if (acEvent.SceneID && m_world.GetModSystem().GetServerModId(acEvent.SceneID, request.SceneId))
        request.ScenePhase = acEvent.ScenePhase;

    m_transport.Send(request);
}

void CharacterService::OnNotifySubtitle(const NotifySubtitle& acMessage) noexcept
{
    Actor* pActor = Utils::GetByServerId<Actor>(acMessage.ServerId);
    if (!pActor)
        return;

    // The local copy of the scene shows its own subtitle, see OnNotifyDialogue. Only the actor's own voice line ending
    // hides a subtitle, so a remote one arriving after the local line has finished would stay on screen.
    if (IsLineVoicedByLocalScene(pActor, acMessage.SceneId, acMessage.ScenePhase))
        return;

    // This is only for fallout 4
    TESTopicInfo* pInfo = nullptr;
    pInfo = Cast<TESTopicInfo>(TESForm::GetById(acMessage.TopicFormId));

    SubtitleManager::Get()->ShowSubtitle(pActor, acMessage.Text.c_str(), pInfo);
}

void CharacterService::OnNotifyActorTeleport(const NotifyActorTeleport& acMessage) noexcept
{
    auto& modSystem = m_world.GetModSystem();

    const uint32_t cActorId = World::Get().GetModSystem().GetGameId(acMessage.FormId);
    Actor* pActor = Cast<Actor>(TESForm::GetById(cActorId));
    if (!pActor)
    {
        spdlog::error(__FUNCTION__ ": failed to retrieve actor to teleport.");
        return;
    }

    MoveActor(pActor, acMessage.WorldSpaceId, acMessage.CellId, acMessage.Position);

    spdlog::info("Successfully teleported actor, form id: {:X}, world space: {:X}, cell: {:X}, position: ({}, {}, {})", pActor->formID, acMessage.WorldSpaceId.BaseId, acMessage.CellId.BaseId, acMessage.Position.x, acMessage.Position.y, acMessage.Position.z);
}

void CharacterService::OnPartyJoinedEvent(const PartyJoinedEvent& acEvent) noexcept
{
    // Takes ownership of all actors
    if (acEvent.IsLeader)
    {
        auto view = m_world.view<FormIdComponent>(entt::exclude<ObjectComponent>);
        Vector<entt::entity> entities(view.begin(), view.end());

        for (auto entity : entities)
            ProcessNewEntity(entity);
    }
}

void CharacterService::MoveActor(const Actor* apActor, const GameId& acWorldSpaceId, const GameId& acCellId, const Vector3_NetQuantize& acPosition) const noexcept
{
    TESObjectCELL* pCell = nullptr;
    if (!acWorldSpaceId)
    {
        const uint32_t cCellId = m_world.GetModSystem().GetGameId(acCellId);
        pCell = Cast<TESObjectCELL>(TESForm::GetById(cCellId));
    }
    // In case of lazy-loading of exterior cells
    else
    {
        const uint32_t cWorldSpaceId = m_world.GetModSystem().GetGameId(acWorldSpaceId);
        TESWorldSpace* const pWorldSpace = Cast<TESWorldSpace>(TESForm::GetById(cWorldSpaceId));

        // Loading a cell outside the player's worldspace can crash the reference promote tasks and strands the actor
        // there in our save. It's placed when it spawns instead.
        if (pWorldSpace && pWorldSpace != PlayerCharacter::Get()->GetWorldSpace())
        {
            spdlog::info(__FUNCTION__ ": skipped moving actor {:X} to worldspace {:X}, the player isn't in it", apActor->formID, cWorldSpaceId);
            return;
        }

        if (pWorldSpace)
        {
            GridCellCoords coordinates = GridCellCoords::CalculateGridCellCoords(acPosition);
            pCell = pWorldSpace->LoadCell(coordinates.X, coordinates.Y);
        }
    }

    if (!pCell)
    {
        spdlog::error(__FUNCTION__ ": failed to fetch cell to teleport, actor: {:X}, worldspace: {:X}, cell: {:X}, position: {}, {}, {}", apActor->formID, acWorldSpaceId.BaseId, acCellId.BaseId, acPosition.x, acPosition.y, acPosition.z);
        return;
    }

    apActor->MoveTo(pCell, acPosition);
}

void CharacterService::ProcessNewEntity(entt::entity aEntity) const noexcept
{
    if (!m_transport.IsOnline())
        return;

    auto& formIdComponent = m_world.get<FormIdComponent>(aEntity);

    Actor* const pActor = Cast<Actor>(TESForm::GetById(formIdComponent.Id));
    if (!pActor)
    {
        spdlog::warn(__FUNCTION__ ": actor for new entity not found, form id: {:X}", formIdComponent.Id);
        return;
    }

    if (auto* pRemoteComponent = m_world.try_get<RemoteComponent>(aEntity); pRemoteComponent)
    {
        // TODO(cosideci): don't just take all actors (i.e. from other parties),
        // maybe check it server side, add a variable to the request.
        if (m_world.GetPartyService().IsLeader() && !pActor->IsTemporary() && !pActor->IsMount())
        {
            spdlog::info("Sending ownership claim for actor {:X} with server id {:X}", pActor->formID, pRemoteComponent->Id);

            RequestOwnership(pActor->formID, pRemoteComponent->Id, aEntity);
        }
        else
            spdlog::info("New entity remotely managed, form id: {:X}, server id: {:X}", pActor->formID, pRemoteComponent->Id);

        return;
    }

    if (m_world.any_of<RemoteComponent, LocalComponent, WaitingForAssignmentComponent>(aEntity))
        return;

    CacheSystem::Setup(World::Get(), aEntity, pActor);

    RequestServerAssignment(aEntity);
}

void CharacterService::RequestServerAssignment(const entt::entity aEntity) const noexcept
{
    if (!m_transport.IsOnline())
        return;

    static uint32_t sCookieSeed = 0;

    const auto& formIdComponent = m_world.get<FormIdComponent>(aEntity);

    auto* pActor = Cast<Actor>(TESForm::GetById(formIdComponent.Id));
    if (!pActor)
        return;

    TESNPC* pNpc = Cast<TESNPC>(pActor->baseForm);
    if (!pNpc)
        return;

    AssignCharacterRequest message{};

    message.Cookie = sCookieSeed;

    if (!m_world.GetModSystem().GetServerModId(formIdComponent.Id, message.ReferenceId))
    {
        spdlog::error("Server reference id not found for form id {:X}", formIdComponent.Id);
        return;
    }

    if (!m_world.GetModSystem().GetServerModId(pActor->parentCell->formID, message.CellId))
    {
        spdlog::error("Server cell id not found for cell id {:X}", pActor->parentCell->formID);
        return;
    }

    if (const auto pWorldSpace = pActor->GetWorldSpace())
    {
        if (!m_world.GetModSystem().GetServerModId(pWorldSpace->formID, message.WorldSpaceId))
            return;
    }

    message.Position = pActor->position;
    message.Rotation.x = pActor->rotation.x;
    message.Rotation.y = pActor->rotation.z;

    // Serialize the base form
    const auto isPlayer = (formIdComponent.Id == 0x14);
    const auto isTemporary = pActor->formID >= 0xFF000000;

    if (isPlayer)
    {
        pNpc->MarkChanged(0x2000800);
    }

    const auto changeFlags = pNpc->GetChangeFlags();

    if (isPlayer || changeFlags != 0)
    {
        message.ChangeFlags = changeFlags;
        pNpc->Serialize(&message.AppearanceBuffer);
    }

    if (isPlayer)
    {
        auto& entries = message.FaceTints.Entries;

        const auto& tints = PlayerCharacter::Get()->GetTints();

        entries.resize(tints.length);

        for (auto i = 0u; i < tints.length; ++i)
        {
            entries[i].Alpha = tints[i]->alpha;
            entries[i].Color = tints[i]->color;
            entries[i].Type = tints[i]->type;

            if (tints[i]->texture)
                entries[i].Name = tints[i]->texture->name.AsAscii();
        }
    }

    if (isPlayer)
    {
        auto& questLog = message.QuestContent.Entries;
        auto& modSystem = m_world.GetModSystem();

        for (const auto& objective : PlayerCharacter::Get()->objectives)
        {
            auto* pQuest = objective.instance->quest;
            if (!pQuest)
                continue;

            if (!QuestService::IsNonSyncableQuest(pQuest))
            {
                GameId id{};

                if (modSystem.GetServerModId(pQuest->formID, id))
                {
                    auto& entry = questLog.emplace_back();
                    entry.Stage = pQuest->currentStage;
                    entry.Id = id;
                }
            }
        }

        // remove duplicates
        const auto ip = std::unique(questLog.begin(), questLog.end());
        questLog.resize(std::distance(questLog.begin(), ip));
    }

    message.CurrentActorData = BuildActorData(pActor);

    message.FactionsContent = pActor->GetFactions();
    message.IsDragon = pActor->IsDragon();
    message.IsMount = pActor->IsMount();
    message.IsPlayerSummon = pActor->GetCommandingActor() && pActor->GetCommandingActor()->formID == 0x14;

    if (const TESNPC* pPick = pActor->GetLeveledPick())
    {
        const uint32_t pickFormId = pPick->formID;
        if (m_world.GetModSystem().GetServerModId(pickFormId, message.LeveledNpcPickId))
            spdlog::info("Captured leveled NPC pick {:X} for actor {:X} (base {:X})", pickFormId, pActor->formID, pNpc->formID);
        else
            spdlog::warn("Leveled NPC pick {:X} has no server id, identity sync skipped", pickFormId);
    }
    else if (pNpc->IsTemporary())
    {
        spdlog::info("No leveled pick recoverable for temp base {:X} (actor {:X}), identity sync unavailable", pNpc->formID, pActor->formID);
    }

    if (pNpc->IsTemporary())
        pNpc = pNpc->GetTemplateBase();

    if (isTemporary)
    {
        if (pNpc && !m_world.GetModSystem().GetServerModId(pNpc->formID, message.FormId))
        {
            spdlog::error("Server NPC form id not found for form id {:X}", pNpc->formID);
            return;
        }
    }

    // Serialize actions
    auto* const pExtension = pActor->GetExtension();

    message.LatestAction = pExtension->LatestAnimation;
    pActor->SaveAnimationVariables(message.LatestAction.Variables);

    spdlog::info("Request id: {:X}, cookie: {:X}, entity: {:X}", formIdComponent.Id, sCookieSeed, to_integral(aEntity));

    if (m_transport.Send(message))
    {
        m_world.emplace<WaitingForAssignmentComponent>(aEntity, sCookieSeed);

        sCookieSeed++;
    }
}

void CharacterService::CancelServerAssignment(const entt::entity aEntity, const uint32_t aFormId) const noexcept
{
    if (m_world.all_of<RemoteComponent>(aEntity))
    {
        Actor* pActor = Cast<Actor>(TESForm::GetById(aFormId));

        // Only runtime actors are ever matched to a server NPC they did not create.
        if (!pActor || pActor->IsTemporary())
            DropAdoptedCopy(m_world.get<RemoteComponent>(aEntity).Id, std::nullopt);

        if (pActor)
        {
            if (pActor->IsTemporary())
            {
                spdlog::info("Temporary Remote Deleted {:X}", aFormId);
                pActor->Delete();
            }
            else
            {
                pActor->GetExtension()->SetRemote(false);
            }
        }

        DeleteRemoteEntityComponents(aEntity);

        return;
    }

    // Keep the cookie until the server response arrives so awarded ownership can be relinquished.
    if (m_world.all_of<WaitingForAssignmentComponent>(aEntity))
    {
        auto& waitingComponent = m_world.get<WaitingForAssignmentComponent>(aEntity);
        waitingComponent.Cancelled = true;

        // Release a match the server may already have made for this request now, before this actor can come back and
        // register again: the reply can still be on its way, and the late release it triggers names only this cookie.
        Actor* pActor = Cast<Actor>(TESForm::GetById(aFormId));
        if (!pActor || pActor->IsTemporary())
            DropAdoptedCopy(0, waitingComponent.Cookie);
        return;
    }

    if (m_world.all_of<LocalComponent>(aEntity))
    {
        auto& localComponent = m_world.get<LocalComponent>(aEntity);

        RequestOwnershipTransfer request{};
        request.ServerId = localComponent.Id;
        request.OwnershipEpoch = localComponent.OwnershipEpoch;
        request.Reason = OwnershipReleaseReason::Relinquish;

        if (Actor* pActor = Cast<Actor>(TESForm::GetById(aFormId)))
        {
            if (!pActor->IsTemporary())
            {
                auto& modSystem = m_world.GetModSystem();

                if (TESWorldSpace* pWorldSpace = pActor->GetWorldSpace())
                {
                    if (!modSystem.GetServerModId(pWorldSpace->formID, request.WorldSpaceId))
                        spdlog::error("World space id not found, despite having a world space, {:X}", pWorldSpace->formID);
                }

                if (TESObjectCELL* pCell = pActor->GetParentCellEx())
                {
                    if (!modSystem.GetServerModId(pCell->formID, request.CellId))
                        spdlog::error("Cell id not found, despite having a cell, {:X}", pCell->formID);
                }

                request.Position = pActor->position;
            }
        }

        if (const Actor* pActor = Cast<Actor>(TESForm::GetById(aFormId)); pActor && pActor->IsTemporary())
        {
            // [SpawnDiag] The server hands the NPC to another player, who keeps it alive even if our game deleted it.
            spdlog::info("[SpawnDiag] Releasing local runtime actor {:X}, server id {:X} (deleted: {}, disabled: {}, dead: {})", aFormId, localComponent.Id,
                         pActor->IsDeleted(), pActor->IsDisabled(), pActor->IsDead());
        }

        spdlog::info(
            "Transferring ownership of local actor, server id: {:X}, epoch: {}, worldspace: {:X}, cell: {:X}, position: "
            "({}, {}, {})",
            request.ServerId, request.OwnershipEpoch, request.WorldSpaceId.BaseId, request.CellId.BaseId, request.Position.x, request.Position.y, request.Position.z);

        m_transport.Send(request);

        m_world.remove<LocalAnimationComponent, LocalComponent>(aEntity);
    }
}

Actor* CharacterService::CreateCharacterForEntity(entt::entity aEntity) const noexcept
{
    auto* pWaitingFor3D = m_world.try_get<WaitingFor3D>(aEntity);
    auto* pInterpolationComponent = m_world.try_get<InterpolationComponent>(aEntity);

    if (!pWaitingFor3D || !pInterpolationComponent)
    {
        spdlog::error(__FUNCTION__ ": could not find WaitingFor3D or InterpolationComponent");
        return nullptr;
    }

    auto& acMessage = pWaitingFor3D->SpawnRequest;

    Actor* pActor = nullptr;

    // Custom forms
    if (acMessage.FormId == GameId{})
    {
        TESNPC* pNpc = nullptr;

        if (acMessage.BaseId != GameId{})
        {
            // Prefer the owner's resolved leveled pick over the lossy template base
            if (acMessage.LeveledNpcPickId != GameId{})
                pNpc = Cast<TESNPC>(TESForm::GetById(m_world.GetModSystem().GetGameId(acMessage.LeveledNpcPickId)));

            if (!pNpc)
                pNpc = Cast<TESNPC>(TESForm::GetById(m_world.GetModSystem().GetGameId(acMessage.BaseId)));

            if (!pNpc)
            {
                spdlog::error("Failed to retrieve NPC, it will not be spawned, possibly missing mod");
                return nullptr;
            }

            const auto cBaseBefore = SpawnDiagnostics::SnapshotBase(pNpc);
            pNpc->Deserialize(acMessage.AppearanceBuffer, acMessage.ChangeFlags);
            SpawnDiagnostics::OnBaseAppearanceLoaded(pNpc, cBaseBefore, m_world.get<RemoteComponent>(aEntity).Id, acMessage.ChangeFlags);
        }
        else
        {
            pNpc = TESNPC::Create(acMessage.AppearanceBuffer, acMessage.ChangeFlags);
            FaceGenSystem::Setup(m_world, aEntity, acMessage.FaceTints);
        }

        pActor = Actor::Create(pNpc);
    }

    auto& remoteComponent = m_world.get<RemoteComponent>(aEntity);

    if (!pActor)
    {
        spdlog::error(__FUNCTION__ ": could not spawn actor for remote server id {:X}.", remoteComponent.Id);
        return nullptr;
    }

    pActor->GetExtension()->SetRemote(true);
    pActor->rotation.x = acMessage.Rotation.x;
    pActor->rotation.z = acMessage.Rotation.y;
    pActor->MoveTo(PlayerCharacter::Get()->parentCell, pInterpolationComponent->Position);
    pActor->SetActorValues(acMessage.IsDead && !acMessage.IsPlayer && !pActor->IsDead()
                              ? ValuesUntilKilled(acMessage.InitialActorValues)
                              : acMessage.InitialActorValues);

    pActor->GetExtension()->SetPlayer(acMessage.IsPlayer);
    if (acMessage.IsPlayer)
    {
        pActor->SetIgnoreFriendlyHit(true);
        pActor->SetPlayerRespawnMode();
        m_world.emplace_or_replace<PlayerComponent>(aEntity, acMessage.PlayerId);
    }

    remoteComponent.IsDead = acMessage.IsDead;

    // Recreated copies use the same WaitingFor3D death transition as new spawns.
    if (pActor->IsDead() && !acMessage.IsDead)
    {
        spdlog::warn("Respawning actor {:X} on spawn, it's dead in this save but alive on the server", pActor->formID);
        pActor->Respawn();
    }

    spdlog::info("Spawned character for entity, server id: {:X}", remoteComponent.Id);
    SpawnDiagnostics::OnRemoteSpawned(pActor, remoteComponent.Id, acMessage.FormId == GameId{}, acMessage.IsPlayer);

    return pActor;
}

ActorData CharacterService::BuildActorData(Actor* apActor) const noexcept
{
    ActorData actorData{};
    actorData.InitialActorValues = apActor->GetEssentialActorValues();
    actorData.InitialInventory = apActor->GetActorInventory();
    actorData.IsDead = apActor->IsDead();
    actorData.IsWeaponDrawn = apActor->actorState.IsWeaponFullyDrawn();

    return actorData;
}

void CharacterService::ApplyLeveledNpcPick(Actor* apActor, const GameId& acPickId) const noexcept
{
    if (acPickId == GameId{})
        return;

    TESNPC* pBase = Cast<TESNPC>(apActor->baseForm);
    if (!pBase)
        return;

    if (!LeveledNpcSystem::GetOriginalBase(apActor))
        {
        spdlog::warn("Leveled pick {:x}:{:x} received for actor {:X} without an original leveled base, keeping local base", acPickId.ModId, acPickId.BaseId, apActor->formID);
            return;
        }

    const uint32_t cPickId = World::Get().GetModSystem().GetGameId(acPickId);
    if (cPickId == 0)
    {
        spdlog::warn("Leveled NPC pick {:X}:{:X} not resolvable, possibly missing mod, keeping local pick", acPickId.ModId, acPickId.BaseId);
        return;
    }

    TESNPC* pPick = Cast<TESNPC>(TESForm::GetById(cPickId));
    if (!pPick)
    {
        spdlog::warn("Leveled NPC pick {:X} is not an NPC, keeping local pick", cPickId);
        return;
    }

    // Conforming disables and rebuilds the actor, and a corpse can come back from that standing.
    if (apActor->IsDead() && m_pendingLeveledConforms.find(apActor->formID) == m_pendingLeveledConforms.end())
    {
        spdlog::info("Not rebuilding dead actor {:X} for the owner's leveled pick {:X}", apActor->formID, cPickId);
        return;
    }

    const TESNPC* pLocalPick = apActor->GetLeveledPick();
    const uint32_t localPickId = pLocalPick ? pLocalPick->formID : 0;

    // Even a pick matching the current base must supersede pending work.
    if (pBase->IsTemporary() && localPickId == cPickId && m_pendingLeveledConforms.find(apActor->formID) == m_pendingLeveledConforms.end())
    {
        spdlog::info("Leveled actor {:X} already matches owner's pick {:X}", apActor->formID, cPickId);
        return;
    }

    spdlog::info("Queued leveled NPC reconciliation for actor {:X}, base: {:X}, local pick: {:X}, owner's pick: {:X}",
        apActor->formID, pBase->formID, localPickId, cPickId);

    // Defer reference changes to the service update: cell attach may still own the actor here.
    // Preserve the stage when a newer pick arrives during a disable or rebuild.
    m_pendingLeveledConforms[apActor->formID] = cPickId;
}

// Dead bodies can end up on their feet, and saves keep them that way. The game has no way to tell: IsDead only reads
// the life state and IsInRagdollState is true for any dead actor, so the skeleton has to show it.
void CharacterService::RunStandingBodyRepairs() noexcept
{
    constexpr auto cLookInterval = std::chrono::seconds(2);
    constexpr float cStandingHeight = 50.f; // Pelvis over the feet: about 60 standing, up to 43 lying on a slope.
    constexpr float cUprightTorso = 35.f;   // Head over the pelvis: about 60 standing or sitting, near 0 lying down.
    constexpr float cStillDistance = 3.f;
    constexpr float cNearPlayer = 4096.f;
    constexpr uint32_t cBodiesPerLook = 24;
    constexpr uint32_t cMaxTries = 3;

    struct StandingBody
    {
        NiPoint3 Pelvis{};
        uint32_t Tries = 0;
    };
    static TiltedPhoques::Map<uint32_t, StandingBody> s_standingBodies;
    static std::chrono::steady_clock::time_point s_nextLook{};
    static uint32_t s_bodiesToSkip = 0;

    if (!m_transport.IsConnected())
    {
        s_standingBodies.clear();
        return;
    }

    const auto cNow = std::chrono::steady_clock::now();
    if (cNow < s_nextLook)
        return;
    s_nextLook = cNow + cLookInterval;

    const PlayerCharacter* pPlayer = PlayerCharacter::Get();
    UI* pUI = UI::Get();
    if (!pPlayer || (pUI && pUI->GetMenuOpen(BSFixedString("Loading Menu"))))
        return;

    static BSFixedString s_pelvisName("NPC Pelvis [Pelv]");
    static BSFixedString s_leftFootName("NPC L Foot [Lft ]");
    static BSFixedString s_rightFootName("NPC R Foot [Rft ]");
    static BSFixedString s_headName("NPC Head [Head]");
    static BSFixedString s_ragdollEvent("RagdollInstant");

    uint32_t seen = 0;
    uint32_t looked = 0;
    for (const auto cEntity : m_world.view<FormIdComponent>(entt::exclude<ObjectComponent>))
    {
        Actor* pActor = Cast<Actor>(TESForm::GetById(m_world.get<FormIdComponent>(cEntity).Id));
        if (!pActor || pActor->GetExtension()->IsPlayer() || !pActor->IsDead() || pActor->IsDisabled())
            continue;

        const float cDeltaX = pActor->position.x - pPlayer->position.x;
        const float cDeltaY = pActor->position.y - pPlayer->position.y;
        const float cDeltaZ = pActor->position.z - pPlayer->position.z;
        if (cDeltaX * cDeltaX + cDeltaY * cDeltaY + cDeltaZ * cDeltaZ > cNearPlayer * cNearPlayer || !RemoteDeathSystem::CanKill(pActor))
            continue;

        if (seen++ < s_bodiesToSkip)
            continue;
        if (++looked > cBodiesPerLook)
            break;

        const auto* pNpc = Cast<TESNPC>(pActor->baseForm);
        const char* cpName = pNpc && pNpc->fullName.value.AsAscii() ? pNpc->fullName.value.AsAscii() : "?";

        if (const float cHealth = pActor->GetActorValue(ActorValueInfo::kHealth); cHealth > 0.f)
        {
            spdlog::info("BodyStand: dead {:X} ({}) had {:.0f} health, taking it", pActor->formID, cpName, cHealth);
            pActor->ForceActorValue(ActorValueOwner::ForceMode::DAMAGE, ActorValueInfo::kHealth, 0.f);
        }

        // Only skeletons with these bones can be told apart. Creatures without them are left as they are.
        NiNode* pRoot = pActor->GetNiNode();
        const NiAVObject* pPelvis = pRoot->GetByName(s_pelvisName);
        const NiAVObject* pLeftFoot = pRoot->GetByName(s_leftFootName);
        const NiAVObject* pRightFoot = pRoot->GetByName(s_rightFootName);
        if (!pPelvis || !pLeftFoot || !pRightFoot)
            continue;

        const NiPoint3 cPelvis = pPelvis->worldTranslate;
        const float cHeight = cPelvis.z - std::min(pLeftFoot->worldTranslate.z, pRightFoot->worldTranslate.z);

        // A body still sitting in a chair keeps its pelvis low, at knee height, but its head stays upright over it.
        const NiAVObject* pHead = pRoot->GetByName(s_headName);
        const float cTorso = pHead ? pHead->worldTranslate.z - cPelvis.z : 0.f;

        auto it = s_standingBodies.find(pActor->formID);
        if (cHeight < cStandingHeight && cTorso < cUprightTorso)
        {
            if (it != s_standingBodies.end())
            {
                spdlog::info("BodyStand: dead {:X} ({}) is lying down, pelvis {:.0f} over its feet, head {:.0f} over its pelvis", pActor->formID, cpName, cHeight, cTorso);
                s_standingBodies.erase(it);
            }
            continue;
        }

        // It has to stand still between two looks. A body that's moving is falling or being carried.
        if (it == s_standingBodies.end())
        {
            s_standingBodies[pActor->formID].Pelvis = cPelvis;
            continue;
        }

        const float cMovedX = cPelvis.x - it.value().Pelvis.x;
        const float cMovedY = cPelvis.y - it.value().Pelvis.y;
        const float cMovedZ = cPelvis.z - it.value().Pelvis.z;
        const bool cIsStill = cMovedX * cMovedX + cMovedY * cMovedY + cMovedZ * cMovedZ < cStillDistance * cStillDistance;
        it.value().Pelvis = cPelvis;
        if (!cIsStill || it.value().Tries > cMaxTries)
            continue;

        if (it.value().Tries == cMaxTries)
        {
            ++it.value().Tries;
            spdlog::warn("BodyStand: dead {:X} ({}) still stands after {} tries, giving up", pActor->formID, cpName, cMaxTries);
            continue;
        }

        ++it.value().Tries;
        const bool cWasSent = pActor->SendAnimationEvent(&s_ragdollEvent);
        spdlog::info("BodyStand: dead {:X} ({}) stands or sits, pelvis {:.0f} over its feet, head {:.0f} over its pelvis, laying it down (try {}, event accepted: {})",
                     pActor->formID, cpName, cHeight, cTorso, it.value().Tries, cWasSent);
    }

    s_bodiesToSkip = looked > cBodiesPerLook ? seen - 1 : 0;
}

// A backup for any creature, not only skeletons RunStandingBodyRepairs() can measure: every dead copy of a remote NPC
// gets one RagdollInstant shortly after its loaded body is dead here, whichever way it died. Again once its body
// reloads. A body that already lies in its ragdoll just settles.
void CharacterService::RunRemoteCorpseRagdolls() noexcept
{
    constexpr auto cLookInterval = std::chrono::milliseconds(250);
    constexpr auto cRagdollDelay = std::chrono::milliseconds(500);

    struct Corpse
    {
        std::chrono::steady_clock::time_point DeadSince{};
        bool IsRagdolled = false;
    };
    static TiltedPhoques::Map<uint32_t, Corpse> s_corpses;
    static std::chrono::steady_clock::time_point s_nextLook{};

    if (!m_transport.IsConnected())
    {
        s_corpses.clear();
        return;
    }

    const auto cNow = std::chrono::steady_clock::now();
    if (cNow < s_nextLook)
        return;
    s_nextLook = cNow + cLookInterval;

    UI* pUI = UI::Get();
    if (pUI && pUI->GetMenuOpen(BSFixedString("Loading Menu")))
        return;

    static BSFixedString s_ragdollEvent("RagdollInstant");

    TiltedPhoques::Map<uint32_t, Corpse> seen;
    for (const auto cEntity : m_world.view<FormIdComponent, RemoteComponent>(entt::exclude<WaitingFor3D>))
    {
        Actor* pActor = Cast<Actor>(TESForm::GetById(m_world.get<FormIdComponent>(cEntity).Id));
        if (!pActor || pActor->GetExtension()->IsPlayer() || !pActor->IsDead() || pActor->IsDisabled() || !RemoteDeathSystem::CanKill(pActor))
            continue;

        // The leveled swap rebuilds the body, it gets its ragdoll once that's done.
        if (m_pendingLeveledConforms.find(pActor->formID) != m_pendingLeveledConforms.end())
            continue;

        Corpse corpse{cNow, false};
        if (const auto it = s_corpses.find(pActor->formID); it != s_corpses.end())
            corpse = it->second;

        if (!corpse.IsRagdolled && cNow - corpse.DeadSince >= cRagdollDelay)
        {
            corpse.IsRagdolled = true;
            const bool cWasSent = pActor->SendAnimationEvent(&s_ragdollEvent);
            spdlog::info("CorpseRagdoll: remote corpse {:X} ragdolled, event accepted: {}", pActor->formID, cWasSent);
        }

        seen[pActor->formID] = corpse;
    }

    // Bodies that unloaded, came back to life or left are dropped, so they get a fresh ragdoll next time.
    s_corpses = std::move(seen);
}

void CharacterService::ProcessLeveledConforms() noexcept
{
    using ReconciliationStage = ActorExtension::ReconciliationStage;

    if (m_pendingLeveledConforms.empty())
        return;

    // Never touch references while the loading screen is up - the cell attach
    // owns them and mutating mid-stream crashes the loader
    UI* pUI = UI::Get();
    if (pUI && pUI->GetMenuOpen(BSFixedString("Loading Menu")))
        return;

    for (auto it = m_pendingLeveledConforms.begin(); it != m_pendingLeveledConforms.end();)
    {
        const uint32_t cPickFormId = it->second;

        Actor* pActor = Cast<Actor>(TESForm::GetById(it->first));
        TESNPC* pPick = Cast<TESNPC>(TESForm::GetById(cPickFormId));
        if (!pActor || pActor->IsDeleted() || !pPick)
        {
            if (pActor)
                pActor->GetExtension()->Reconciliation = ReconciliationStage::None;

            it = m_pendingLeveledConforms.erase(it);
            continue;
        }

        auto& stage = pActor->GetExtension()->Reconciliation;
        if (stage == ReconciliationStage::WaitingFor3D)
        {
            const auto* pCell = pActor->GetParentCellEx();
            if (!pCell || !pCell->IsAttached())
            {
                spdlog::info("Abandoning leveled NPC reconciliation for actor {:X} because its cell is not attached, pick: {:X}, cell state: {}, disabled: {}",
                    it->first, cPickFormId, pCell ? static_cast<int>(pCell->cellState) : -1, pActor->IsDisabled());
                stage = ReconciliationStage::None;
                it = m_pendingLeveledConforms.erase(it);
                continue;
            }

            if (pActor->IsDisabled() || !pActor->GetNiNode())
            {
                ++it;
                continue;
            }

            if (pActor->baseForm && pActor->baseForm->IsTemporary() && pActor->GetLeveledPick() == pPick)
            {
                spdlog::info("Completed leveled NPC reconciliation for actor {:X}, base: {:X}, pick: {:X}", it->first, pActor->baseForm->formID, cPickFormId);
                stage = ReconciliationStage::None;
                it = m_pendingLeveledConforms.erase(it);
                continue;
            }

            // A newer pick arrived during the rebuild; start its disable now.
            stage = ReconciliationStage::None;
        }

        if (stage == ReconciliationStage::WaitingForDisable)
        {
            if (!pActor->IsDisabled() || pActor->GetNiNode())
            {
                spdlog::debug("Waiting for leveled actor {:X} to finish disabling before applying pick {:X}, disabled: {}, has 3D: {}",
                    it->first, cPickFormId, pActor->IsDisabled(), pActor->GetNiNode() != nullptr);
                ++it;
                continue;
            }

            if (!LeveledNpcSystem::ApplyPick(pActor, pPick))
            {
                spdlog::warn("Could not rebuild leveled actor {:X} from its original base and pick {:X}, keeping local base", it->first, cPickFormId);
            pActor->EnableImpl();
                stage = ReconciliationStage::None;
                it = m_pendingLeveledConforms.erase(it);
                continue;
            }

            // Recompute the graph descriptor after changing picks; stale variable indices can cause out-of-bounds writes.
            pActor->GetExtension()->GraphDescriptorHash = 0;

            // Enable can return before the rebuilt 3D is available to discovery.
            stage = ReconciliationStage::WaitingFor3D;
            pActor->EnableImpl();
            spdlog::info("Re-enabled conformed leveled actor {:X}, base: {:X}, pick: {:X}, waiting for 3D",
                it->first, pActor->baseForm->formID, cPickFormId);
            ++it;
            continue;
        }

        if (!pActor->loadedState && !LeveledNpcSystem::IsLeveledNpcBase(Cast<TESNPC>(pActor->baseForm)))
        {
            // Wait for distant actors to load 3D; newer picks replace pending work and disconnects clear it.
            // Unresolved shells bypass this wait because they need a pick before they can load a model.
            ++it;
            continue;
        }

        // DisableImpl() is asynchronous: it only queues a request to disable this actor.
        // Wait for the disabled flag and old 3D removal before changing the base.
        pActor->DisableImpl();
        stage = ReconciliationStage::WaitingForDisable;
        ++it;
    }
}

static bool HasMovedSinceAssigned(const Actor* apActor, const LocalAnimationComponent& acComponent) noexcept
{
    const glm::vec3 cPosition{apActor->position.x, apActor->position.y, apActor->position.z};
    return glm::distance(cPosition, acComponent.AssignedPosition) > 1.f || std::abs(apActor->rotation.z - acComponent.AssignedYaw) > 0.01f;
}

void CharacterService::AssignMovementRates(const double aNow) const noexcept
{
    constexpr double cAssignDelay = 1000.0;
    // Data waiting this long to go out means the connection can't keep up
    constexpr SteamNetworkingMicroseconds cMaxQueueTime = 50'000;
    constexpr double cCongestionTime = 5000.0;
    constexpr double cLogDelay = 10000.0;

    static double s_lastAssign = 0.0;
    if (aNow - s_lastAssign < cAssignDelay)
        return;
    s_lastAssign = aNow;

    Vector<glm::vec3> otherPlayers;
    auto playerView = m_world.view<PlayerComponent, RemoteComponent, FormIdComponent>();
    for (auto entity : playerView)
    {
        if (const auto* pPlayer = Cast<Actor>(TESForm::GetById(playerView.get<FormIdComponent>(entity).Id)))
            otherPlayers.push_back({pPlayer->position.x, pPlayer->position.y, pPlayer->position.z});
    }

    std::vector<MovementRate::Candidate> candidates;
    auto view = m_world.view<LocalComponent, LocalAnimationComponent, FormIdComponent>();
    for (auto entity : view)
    {
        auto* pActor = Cast<Actor>(TESForm::GetById(view.get<FormIdComponent>(entity).Id));
        if (!pActor)
            continue;

        auto& component = view.get<LocalAnimationComponent>(entity);
        const glm::vec3 cPosition{pActor->position.x, pActor->position.y, pActor->position.z};

        MovementRate::Candidate candidate;
        candidate.pState = &component.Movement;
        candidate.Distance = std::numeric_limits<float>::max();
        for (const auto& otherPosition : otherPlayers)
            candidate.Distance = std::min(candidate.Distance, glm::distance(cPosition, otherPosition));
        candidate.IsPlayer = pActor == PlayerCharacter::Get() || pActor->IsMount();
        candidate.IsInCombat = pActor->IsInCombat();
        candidate.IsInScene = pActor->GetCurrentScene() != nullptr;
        candidate.IsMoving = HasMovedSinceAssigned(pActor, component);
        candidate.IsDead = pActor->IsDead();
        candidates.push_back(candidate);

        component.AssignedPosition = cPosition;
        component.AssignedYaw = pActor->rotation.z;
    }

    static double s_congestedUntil = 0.0;
    const auto cStatus = m_transport.GetConnectionStatus();
    if (cStatus.m_usecQueueTime > cMaxQueueTime)
    {
        if (aNow >= s_congestedUntil)
            spdlog::warn("The connection can't keep up ({} ms queued, {} bytes/s), lowering the movement rates", cStatus.m_usecQueueTime / 1000, cStatus.m_nSendRateBytesPerSecond);
        s_congestedUntil = aNow + cCongestionTime;
    }

    MovementRate::Assign(candidates, otherPlayers.size(), aNow < s_congestedUntil, aNow);

    std::array<size_t, 3> counts{};
    for (const auto& candidate : candidates)
    {
        const double cInterval = std::min(candidate.pState->Interval, MovementRate::GetMinimumRateInterval(candidate.IsPlayer, candidate.IsInCombat));
        ++counts[cInterval <= MovementRate::cFullInterval ? 0 : cInterval <= MovementRate::cHalfInterval ? 1 : 2];
    }

    static std::array<size_t, 3> s_loggedCounts{};
    static double s_lastLog = 0.0;
    if (counts != s_loggedCounts && aNow - s_lastLog >= cLogDelay)
    {
        s_loggedCounts = counts;
        s_lastLog = aNow;
        spdlog::info("Movement rates: {} actors at 60, {} at 30, {} at 10 per second, {} other players nearby", counts[0], counts[1], counts[2], otherPlayers.size());
    }
}

void CharacterService::RunLocalUpdates() const noexcept
{
    // Movement is unreliable, keeping each message around a single packet (~120 bytes per humanoid) means a lost packet
    // only drops a few actors
    constexpr size_t cMaxActorsPerMovementMessage = 8;

    const double cNow = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now().time_since_epoch()).count();
    AssignMovementRates(cNow);

    RequestActionEvents actionsMessage;

    ClientReferencesMoveRequest movementMessage;
    movementMessage.Tick = m_transport.GetClock().GetCurrentTick();

    const auto* pPlayer = PlayerCharacter::Get();
    auto animatedLocalView = m_world.view<LocalComponent, LocalAnimationComponent, FormIdComponent>();

    for (auto entity : animatedLocalView)
    {
        auto& localComponent = animatedLocalView.get<LocalComponent>(entity);
        auto& animationComponent = animatedLocalView.get<LocalAnimationComponent>(entity);
        auto& formIdComponent = animatedLocalView.get<FormIdComponent>(entity);

        auto* pActor = Cast<Actor>(TESForm::GetById(formIdComponent.Id));
        if (!pActor)
            continue;

        // Remote clients play actions on the same timeline as movement and show it a little late, so an action sent right
        // away is there in time
        AnimationSystem::SerializeActions(actionsMessage, localComponent, animationComponent);

        // Remote clients show actors about one snapshot interval late, see MovementRate for who is sent how often
        auto& rate = animationComponent.Movement;
        if (!MovementRate::IsDue(rate, MovementRate::GetMinimumRateInterval(pActor == pPlayer || pActor->IsMount(), pActor->IsInCombat()), HasMovedSinceAssigned(pActor, animationComponent), cNow))
            continue;
        rate.LastSent = cNow;

        if (movementMessage.Updates.size() == cMaxActorsPerMovementMessage)
        {
            m_transport.Send(movementMessage, TiltedPhoques::kUnreliable);
            movementMessage.Updates.clear();
        }

        AnimationSystem::SerializeMovement(m_world, pActor, movementMessage.Updates[localComponent.Id]);
    }

    if (!actionsMessage.Actions.empty())
        m_transport.Send(actionsMessage);

    // NoNagle on the last message sends everything queued this frame right away, in as few packets as possible
    if (!movementMessage.Updates.empty())
        m_transport.Send(movementMessage, TiltedPhoques::kUnreliableNoNagle);
}

namespace
{
float WrapPi(float aAngle) noexcept
{
    while (aAngle > 3.14159265f)
        aAngle -= 6.2831853f;
    while (aAngle < -3.14159265f)
        aAngle += 6.2831853f;
    return aAngle;
}

// Heading (Skyrim rotation z) of a node's world rotation, as NiMatrix3::ToEulerAnglesXYZ (70215) computes it
float NodeHeading(NiAVObject* apNode) noexcept
{
    const auto& m = apNode->worldRotate;
    return std::atan2(m[0][1], m[0][0]);
}

// A paired animation (mounting a horse) moves and turns the skeleton's root bone away from the actor (paired_mount.hkx raises
// NPC Root about 130 units and turns it 90 degrees). The clip generator doesn't hand that motion to the actor
// (bApplyMotionFromRoot is off for pa_HorseEnter/pa_HorseExit in horsebehavior.hkx) and the Mount clip has no motion data.
// On remote actors it lands on top of the network position and heading (rider in the air and turned 90 degrees while
// climbing); why the owner's client doesn't show it is not verified. Measured each frame from the bone itself,
// so it follows any mount, angle or timing. Not gated on bIsSynced alone: the graph leaves the synced state a few frames
// before the bone returns to the actor.
void CancelPairRootMotion(Actor* apActor, InterpolationComponent& aInterpolation) noexcept
{
    // Riders only: the horse plays its half of the pair too, and moving it here stops its legs
    if (!apActor || apActor->GetExtension()->GraphDescriptorHash != BehaviorVar::GetHumanoidHash())
        return;

    NiNode* pRoot = apActor->GetNiNode();
    if (!pRoot)
        return;

    static BSFixedString s_npcRoot("NPC Root [Root]");
    NiAVObject* pBone = pRoot->GetByName(s_npcRoot);
    glm::vec3 root{}, bone{};
    if (!ReadNodeWorld(pRoot, root) || !ReadNodeWorld(pBone, bone))
        return;

    const glm::vec3 offset = bone - root;
    if (glm::length(offset) > 500.f)
        return;

    const float extraYaw = WrapPi(NodeHeading(pBone) - NodeHeading(pRoot));
    const bool cBoneHome = glm::length(offset) < 2.f && std::abs(extraYaw) < 0.02f;

    // Only paired animations: walking turns and idles also turn the bone a little and must be left alone. A pair starts with
    // bIsSynced and ends when the bone is back on the actor, a few frames after bIsSynced drops.
    static BSFixedString s_isSynced("bIsSynced");
    bool isSynced = false;
    apActor->animationGraphHolder.GetVariableBool(&s_isSynced, &isSynced);
    if (isSynced)
        aInterpolation.IsInPairedAnimation = true;
    else if (cBoneHome)
        aInterpolation.IsInPairedAnimation = false;
    if (cBoneHome || !aInterpolation.IsInPairedAnimation)
        return;

    // Turn the actor back by the bone's extra turn, and turn the bone's offset with it, so the body lands on the network pose.
    const float rootYaw = NodeHeading(pRoot);
    const float yaw = WrapPi(aInterpolation.Yaw - extraYaw);
    const float d = yaw - rootYaw;
    const glm::vec3 turned(offset.x * std::cos(d) + offset.y * std::sin(d), -offset.x * std::sin(d) + offset.y * std::cos(d), offset.z);
    apActor->ForcePosition(aInterpolation.Position - turned);
    apActor->SetRotation(apActor->rotation.x, apActor->rotation.y, yaw);
}
} // namespace

void CharacterService::RunRemoteUpdates() noexcept
{
    // Each remote actor is played back on its owner's timeline, only as far behind as its snapshots need, see PlaybackClock.
    // Playback can only rely on snapshots that have been handled, so it runs on the time they were last picked up at.
    const double cNow = m_transport.GetLastPollTime();

    // Interpolation has to keep running even if the actor is not in view, otherwise we will never know if we need to spawn it
    auto interpolatedEntities = m_world.view<RemoteComponent, InterpolationComponent>();

    for (auto entity : interpolatedEntities)
    {
        auto* pFormIdComponent = m_world.try_get<FormIdComponent>(entity);
        auto& interpolationComponent = interpolatedEntities.get<InterpolationComponent>(entity);

        Actor* pActor = nullptr;
        if (pFormIdComponent)
        {
            auto* pForm = TESForm::GetById(pFormIdComponent->Id);
            pActor = Cast<Actor>(pForm);
        }

        auto& remoteComponent = interpolatedEntities.get<RemoteComponent>(entity);
        const bool cDeadNpc = pActor && !pActor->GetExtension()->IsPlayer() && (remoteComponent.IsDead || pActor->IsDead());
        // Keep position synchronization, but do not overwrite a corpse's animation graph.
        InterpolationSystem::Update(pActor, interpolationComponent, cNow, !cDeadNpc, cDeadNpc && pActor->IsDead());
        if (!cDeadNpc)
            CancelPairRootMotion(pActor, interpolationComponent);

        if (pActor && !pActor->GetExtension()->IsPlayer() && pActor->actorState.IsBleedingOut() != remoteComponent.WasBleedingOut)
        {
            remoteComponent.WasBleedingOut = !remoteComponent.WasBleedingOut;
            spdlog::info(
                "Remote NPC {:X} {} (health {:.1f}, goes down: {}, owner has it dead: {})", pActor->formID, remoteComponent.WasBleedingOut ? "went into bleedout" : "left bleedout",
                pActor->GetActorValue(ActorValueInfo::kHealth), pActor->GoesDown(), remoteComponent.IsDead);
        }

        if (pActor && !pActor->GetExtension()->IsPlayer() && pActor->IsDead() != remoteComponent.WasDead)
        {
            remoteComponent.WasDead = !remoteComponent.WasDead;
            spdlog::info(
                "Remote NPC {:X} is {} here (life state {}, owner has it dead: {})", pActor->formID, remoteComponent.WasDead ? "dead" : "alive again",
                pActor->actorState.GetLifeState(), remoteComponent.IsDead);
        }

        if (!cDeadNpc || !remoteComponent.IsDead)
            continue;

        // A body that is (re)loading or already dead gets a fresh set of tries the next time it is needed.
        if (m_world.any_of<WaitingFor3D>(entity) || pActor->IsDead())
        {
            remoteComponent.KillAttempts = 0;
            continue;
        }

        // Swap to the owner's leveled pick first. The swap disables and re-enables the actor, which brings a corpse
        // back on its feet, and killing the final actor also keeps its look and loot matching the owner's body.
        if (m_pendingLeveledConforms.find(pActor->formID) != m_pendingLeveledConforms.end())
            continue;

        // The owner has this NPC dead but it is alive here. Kill() can be refused (a kill already queued), and retrying on
        // every tick floods the log and the game, so retry once a second and give up after a few tries.
        constexpr uint8_t cMaxKillAttempts = 5;
        constexpr double cKillRetryMs = 1000.0;
        // KillImpl only takes a body out of its furniture and ragdolls it in a high process. Killed earlier, a copy
        // that loaded sitting or sleeping dies in that pose, so wait until the game processes it fully.
        if (remoteComponent.KillAttempts >= cMaxKillAttempts || cNow < remoteComponent.NextKillAttempt || !RemoteDeathSystem::CanKill(pActor))
            continue;

        ++remoteComponent.KillAttempts;
        remoteComponent.NextKillAttempt = cNow + cKillRetryMs;
        if (remoteComponent.KillAttempts == 1)
            spdlog::info("Applying loaded remote NPC death {:X}", pActor->formID);
        else if (remoteComponent.KillAttempts == cMaxKillAttempts)
            spdlog::warn("Remote NPC {:X} is still alive after {} kills while its owner has it dead, giving up until its body reloads",
                         pActor->formID, cMaxKillAttempts);
        RemoteDeathSystem::Kill(pActor);
    }

    auto animatedView = m_world.view<RemoteComponent, RemoteAnimationComponent, InterpolationComponent, FormIdComponent>();

    for (auto entity : animatedView)
    {
        auto& animationComponent = animatedView.get<RemoteAnimationComponent>(entity);
        auto& formIdComponent = animatedView.get<FormIdComponent>(entity);

        auto* pForm = TESForm::GetById(formIdComponent.Id);
        auto* pActor = Cast<Actor>(pForm);
        if (!pActor)
            continue;

        if (!pActor->GetExtension()->IsPlayer() &&
            (animatedView.get<RemoteComponent>(entity).IsDead || pActor->IsDead()))
        {
            // Keep LastProcessedAction for differential decoding, but discard stale living actions.
            animationComponent.TimePoints.clear();
            animationComponent.ReplayCount = 0;
            animationComponent.ResetAnimationGraphForReplay = false;
            continue;
        }

        // Actions run on the clock the interpolation pass above just advanced, so the body and its animations stay in step
        const auto cTick = InterpolationSystem::GetPlaybackTick(animatedView.get<InterpolationComponent>(entity));

        AnimationSystem::Update(m_world, pActor, animationComponent, cTick);
    }

    auto facegenView = m_world.view<FormIdComponent, FaceGenComponent>();

    for (auto entity : facegenView)
    {
        auto& formIdComponent = facegenView.get<FormIdComponent>(entity);
        auto& faceGenComponent = facegenView.get<FaceGenComponent>(entity);

        const auto* pForm = TESForm::GetById(formIdComponent.Id);
        auto* pActor = Cast<Actor>(pForm);
        if (!pActor)
            continue;

        FaceGenSystem::Update(m_world, pActor, faceGenComponent);
    }

    auto waitingView = m_world.view<FormIdComponent, WaitingFor3D>();

    Vector<entt::entity> readyEntities;
    for (auto entity : waitingView)
    {
        auto& formIdComponent = waitingView.get<FormIdComponent>(entity);
        auto& waitingFor3D = waitingView.get<WaitingFor3D>(entity);

        Actor* pActor = Cast<Actor>(TESForm::GetById(formIdComponent.Id));
        if (!CanApplyInventory(pActor))
            continue;
        if (waitingFor3D.SpawnRequest.IsDead && !pActor->GetExtension()->IsPlayer() &&
            !pActor->IsDead() && !RemoteDeathSystem::CanKill(pActor))
            continue;

        // By now, the actor has materialized in the world and is ready for further setup

        pActor->SetActorInventory(waitingFor3D.SpawnRequest.InventoryContent);
        pActor->SetFactions(waitingFor3D.SpawnRequest.FactionsContent);

        const auto& inventoryEntries = waitingFor3D.SpawnRequest.InventoryContent.Entries;
        for (const auto& change : waitingFor3D.PendingEquipmentChanges)
        {
            // Items removed again before the 3D loaded are gone from the inventory, don't equip them back
            const bool isInventoryItem = !change.IsSpell && !change.IsShout;
            if (isInventoryItem && std::none_of(inventoryEntries.begin(), inventoryEntries.end(), [&change](const auto& acEntry) { return acEntry.BaseId == change.ItemId && acEntry.Count > 0; }))
                continue;

            InventoryService::ApplyEquipmentChange(pActor, change);
        }

        if (!waitingFor3D.SpawnRequest.IsDead && !waitingFor3D.SpawnRequest.ActionsToReplay.Actions.empty())
        {
            pActor->LoadAnimationVariables(waitingFor3D.SpawnRequest.ActionsToReplay.Actions[0].Variables);
        }

        if (!waitingFor3D.SpawnRequest.IsDead)
            m_weaponDrawUpdates[pActor->formID] = {waitingFor3D.SpawnRequest.IsWeaponDrawn};
        else
            m_weaponDrawUpdates.erase(pActor->formID);

        RemoteDeathSystem::Apply(pActor, waitingFor3D.SpawnRequest.IsDead);
        if (!waitingFor3D.SpawnRequest.IsDead && !pActor->GetExtension()->IsPlayer())
            RemoteDeathSystem::UpdateDown(pActor, pActor->GetActorValue(ActorValueInfo::kHealth));

        if (pActor->IsVampireLord())
            pActor->FixVampireLordModel();

        readyEntities.push_back(entity);

        spdlog::info("Applied 3D for actor, form id: {:X}, dead: {}", pActor->formID, pActor->IsDead());
    }

    for (auto entity : readyEntities)
    {
        m_world.remove<WaitingFor3D>(entity);

        // Reprocess the remote actor now that an ownership grant can be accepted without immediately declining it.
        ProcessNewEntity(entity);
    }
}

void CharacterService::RunFactionsUpdates() const noexcept
{
    static std::chrono::steady_clock::time_point lastSendTimePoint;
    constexpr auto cDelayBetweenSnapshots = 2000ms;

    const auto now = std::chrono::steady_clock::now();
    if (now - lastSendTimePoint < cDelayBetweenSnapshots)
        return;

    lastSendTimePoint = now;

    RequestFactionsChanges message;

    auto factionedActors = m_world.view<LocalComponent, CacheComponent, FormIdComponent>();
    for (auto entity : factionedActors)
    {
        auto& formIdComponent = factionedActors.get<FormIdComponent>(entity);
        auto& localComponent = factionedActors.get<LocalComponent>(entity);
        auto& cacheComponent = factionedActors.get<CacheComponent>(entity);

        const auto* pForm = TESForm::GetById(formIdComponent.Id);
        const auto* pActor = Cast<Actor>(pForm);
        if (!pActor)
            continue;

        // Check if cached factions and current factions are identical
        auto factions = pActor->GetFactions();

        if (cacheComponent.FactionsContent == factions)
            continue;

        cacheComponent.FactionsContent = factions;

        // If not send the current factions and replace the cached factions
        message.Changes[localComponent.Id] = factions;
    }

    if (!message.Changes.empty())
        m_transport.Send(message);
}

void CharacterService::RunSpawnUpdates() const noexcept
{
    auto invisibleView = m_world.view<RemoteComponent, InterpolationComponent, RemoteAnimationComponent, WaitingFor3D>(entt::exclude<FormIdComponent>);
    Vector<entt::entity> entities(invisibleView.begin(), invisibleView.end());

    for (const auto entity : entities)
    {
        auto& remoteComponent = m_world.get<RemoteComponent>(entity);
        auto& interpolationComponent = m_world.get<InterpolationComponent>(entity);

        if (const auto pWorldSpace = PlayerCharacter::Get()->GetWorldSpace())
        {
            float characterX = interpolationComponent.Position.x;
            float characterY = interpolationComponent.Position.y;
            const auto characterCoords = GridCellCoords::CalculateGridCellCoords(characterX, characterY);
            const TES* pTES = TES::Get();
            const auto playerCoords = GridCellCoords(pTES->centerGridX, pTES->centerGridY);

            // TODO(cosideci): IsDragon probably shouldn't be straight up false here.
            if (GridCellCoords::IsCellInGridCell(characterCoords, playerCoords, false))
            {
                auto* pActor = Cast<Actor>(TESForm::GetById(remoteComponent.CachedRefId));
                if (!pActor)
                {
                    pActor = CreateCharacterForEntity(entity);
                    if (!pActor)
                        continue;

                    remoteComponent.CachedRefId = pActor->formID;
                }

                pActor->MoveTo(PlayerCharacter::Get()->parentCell, interpolationComponent.Position);
            }
        }
    }
}

void CharacterService::RunExperienceUpdates() noexcept
{
    static std::chrono::steady_clock::time_point lastSendTimePoint;
    constexpr auto cDelayBetweenSnapshots = 1000ms;

    const auto now = std::chrono::steady_clock::now();
    if (now - lastSendTimePoint < cDelayBetweenSnapshots)
        return;

    lastSendTimePoint = now;

    if (m_cachedExperience == 0.f)
        return;

    if (!World::Get().GetPartyService().IsInParty())
        return;

    SyncExperienceRequest message;
    message.Experience = m_cachedExperience;

    m_cachedExperience = 0.f;

    m_transport.Send(message);

    spdlog::debug("Sending over experience {}", message.Experience);
}

void CharacterService::ApplyPendingInventories() noexcept
{
    auto view = m_world.view<FormIdComponent, RemoteComponent, PendingInventoryComponent>(entt::exclude<LocalComponent, WaitingFor3D>);
    for (auto entity : view)
    {
        const auto& remote = view.get<RemoteComponent>(entity);
        auto& pending = view.get<PendingInventoryComponent>(entity);
        if (remote.OwnershipEpoch != pending.OwnershipEpoch)
        {
            m_world.remove<PendingInventoryComponent>(entity);
            continue;
        }

        Actor* pActor = Cast<Actor>(TESForm::GetById(view.get<FormIdComponent>(entity).Id));
        if (!CanApplyInventory(pActor))
            continue;

        const Inventory current = pActor->GetActorInventory();
        if (current.Entries != pending.Content.Entries || current.CurrentMagicEquipment != pending.Content.CurrentMagicEquipment)
            pActor->SetActorInventory(pending.Content);

        auto updates = std::move(pending.Updates);
        m_world.remove<PendingInventoryComponent>(entity);
        for (const auto& update : updates)
            std::visit([this](const auto& acMessage) { m_dispatcher.trigger(acMessage); }, update);
    }
}

void CharacterService::ApplyCachedWeaponDraws(const UpdateEvent& acUpdateEvent) noexcept
{
    std::vector<uint32_t> toRemove{};

    for (auto& [cId, _] : m_weaponDrawUpdates)
    {
        auto& data = m_weaponDrawUpdates[cId];

        data.m_timer += acUpdateEvent.Delta;

        // Remote actors get 2 passes because Skyrim's weapon drawing is the most finnicky thing in existence.
        double maxTime = data.m_isFirstPass ? 0.5 : 2.0;
        if (data.m_timer <= maxTime)
            continue;

        Actor* pActor = Cast<Actor>(TESForm::GetById(cId));
        if (!pActor || !pActor->GetExtension()->IsRemote() ||
            (!pActor->GetExtension()->IsPlayer() && pActor->IsDead()))
        {
            toRemove.push_back(cId);
            continue;
        }

        pActor->SetWeaponDrawnEx(data.m_drawWeapon);

        if (!data.m_isFirstPass)
            toRemove.push_back(cId);

        data.m_isFirstPass = false;
    }

    for (uint32_t id : toRemove)
        m_weaponDrawUpdates.erase(id);
}
