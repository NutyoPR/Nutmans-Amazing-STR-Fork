#include <Services/ObjectService.h>
#include <Systems/ObjectSystem.h>

#include <World.h>
#include <Events/DisconnectedEvent.h>
#include <Events/UpdateEvent.h>
#include <Events/CellChangeEvent.h>
#include <Events/ActivateEvent.h>
#include <Events/LockChangeEvent.h>
#include <Events/ScriptAnimationEvent.h>
#include <Events/WaveCommandEvent.h>
#include <Messages/ServerTimeSettings.h>
#include <Messages/AssignObjectsRequest.h>
#include <Messages/AssignObjectsResponse.h>
#include <Messages/ActivateRequest.h>
#include <Messages/NotifyActivate.h>
#include <Messages/LockChangeRequest.h>
#include <Messages/NotifyLockChange.h>
#include <Messages/ScriptAnimationRequest.h>
#include <Messages/NotifyScriptAnimation.h>
#include <Messages/NotifyRemoveObjects.h>
#include <Messages/NotifyEquipmentChanges.h>
#include <Messages/CharacterSpawnRequest.h>
#include <Games/References.h>

#include <Games/ActorExtension.h>
#include <PlayerCharacter.h>
#include <Forms/TESObjectCELL.h>
#include <Forms/TESWorldSpace.h>
#include <Forms/BGSEncounterZone.h>
#include <Forms/TESFaction.h>
#include <Games/TES.h>

#include <inttypes.h>

ObjectService::ObjectService(World& aWorld, entt::dispatcher& aDispatcher, TransportService& aTransport)
    : m_world(aWorld)
    , m_transport(aTransport)
{
    m_disconnectedConnection = aDispatcher.sink<DisconnectedEvent>().connect<&ObjectService::OnDisconnected>(this);
    m_cellChangeConnection = aDispatcher.sink<CellChangeEvent>().connect<&ObjectService::OnCellChange>(this);
    m_onActivateConnection = aDispatcher.sink<ActivateEvent>().connect<&ObjectService::OnActivate>(this);
    m_activateConnection = aDispatcher.sink<NotifyActivate>().connect<&ObjectService::OnActivateNotify>(this);
    m_lockChangeConnection = aDispatcher.sink<LockChangeEvent>().connect<&ObjectService::OnLockChange>(this);
    m_lockChangeNotifyConnection = aDispatcher.sink<NotifyLockChange>().connect<&ObjectService::OnLockChangeNotify>(this);
    m_assignObjectConnection = aDispatcher.sink<AssignObjectsResponse>().connect<&ObjectService::OnAssignObjectsResponse>(this);
    m_removeObjectsConnection = aDispatcher.sink<NotifyRemoveObjects>().connect<&ObjectService::OnRemoveObjects>(this);
    m_scriptAnimationConnection = aDispatcher.sink<ScriptAnimationEvent>().connect<&ObjectService::OnScriptAnimationEvent>(this);
    m_scriptAnimationNotifyConnection = aDispatcher.sink<NotifyScriptAnimation>().connect<&ObjectService::OnNotifyScriptAnimation>(this);
    m_waveCommandConnection = aDispatcher.sink<WaveCommandEvent>().connect<&ObjectService::OnWaveCommand>(this);
    m_updateConnection = aDispatcher.sink<UpdateEvent>().connect<&ObjectService::OnUpdate>(this);
    m_equipmentChangesConnection = aDispatcher.sink<NotifyEquipmentChanges>().connect<&ObjectService::OnNotifyEquipmentChanges>(this);
    m_characterSpawnConnection = aDispatcher.sink<CharacterSpawnRequest>().connect<&ObjectService::OnCharacterSpawnRequest>(this);

    EventDispatcherManager::Get()->activateEvent.RegisterSink(this);
}

bool IsPlayerHome(const TESObjectCELL* pCell) noexcept
{
    if (pCell && pCell->loadedCellData && pCell->loadedCellData->encounterZone)
    {
        // Only return true if cell has the NoResetZone encounter zone
        if (pCell->loadedCellData->encounterZone->formID == 0xf90b1)
        {
            switch (pCell->formID)
            {
            case 0xeec55: // one known exception: Sinderion's Field Lab
                return false;
            default: return true;
            }
        }
    }

    return false;
}

// Find each loaded faction's containers for a jailed player's belongings and stolen items.
// Do not sync them: each player's items must stay separate (#700).
// Only compare the container pointers; never read through them.
Set<const TESObjectREFR*> GetPlayerStashContainers() noexcept
{
    Set<const TESObjectREFR*> containers{};

    ModManager* pModManager = ModManager::Get();
    if (!pModManager)
        return containers;

    for (const TESFaction* pFaction : pModManager->factions)
    {
        if (!pFaction)
            continue;

        if (pFaction->crimeData.playerInventoryContainer)
            containers.insert(pFaction->crimeData.playerInventoryContainer);

        if (pFaction->crimeData.stolenGoodsContainer)
            containers.insert(pFaction->crimeData.stolenGoodsContainer);
    }

    return containers;
}

bool ShouldSyncObject(const TESObjectREFR* apObject, const Set<const TESObjectREFR*>& acPlayerStashContainers) noexcept
{
    if (!apObject)
        return false;

    if (acPlayerStashContainers.contains(apObject))
        return false;

    // Quest chests that take the player's whole inventory without going through faction crime data.
    switch (apObject->formID)
    {
    case 0x39CF1: // Don't sync the chest in the "Diplomatic Immunity" quest
        return false;
    case 0x3EF03: // ...as well as in the "No One Escapes Cidhna Mine" quest
        return false;
    default:
        return true;
    }
}

void ObjectService::OnDisconnected(const DisconnectedEvent&) noexcept
{
    m_subGraphReplays.clear();
    m_pendingActivations.clear();
    ObjectSystem::Clear(m_world);
}

void ObjectService::OnCellChange(const CellChangeEvent& acEvent) noexcept
{
    if (!m_transport.IsConnected())
        return;

    PlayerCharacter* pPlayer = PlayerCharacter::Get();
    TESObjectCELL* pCell = pPlayer->parentCell;

    // Player homes should not be synced, so that chest contents,
    // which are often used as storage, are never accidentally wiped.
    if (!World::Get().GetServerSettings().SyncPlayerHomes && IsPlayerHome(pCell))
        return;

    GameId cellId{};
    if (!m_world.GetModSystem().GetServerModId(pCell->formID, cellId))
    {
        spdlog::error("Server cell id not found for cell form id {:X}", pCell->formID);
        return;
    }

    GameId worldSpaceId{};
    if (TESWorldSpace* pWorldSpace = pPlayer->GetWorldSpace())
    {
        if (!m_world.GetModSystem().GetServerModId(pWorldSpace->formID, worldSpaceId))
        {
            spdlog::error("Server world space id not found for world space form id {:X}", pWorldSpace->formID);
            return;
        }
    }

    Vector<FormType> formTypes = {FormType::Container, FormType::Door};
    // Door seemed to be at the wrong form id (29, now 32), verify this.
    Vector<TESObjectREFR*> objects = pCell->GetRefsByFormTypes(formTypes);

    AssignObjectsRequest request{};

    const Set<const TESObjectREFR*> playerStashContainers = GetPlayerStashContainers();

    for (TESObjectREFR* pObject : objects)
    {
        if (!ShouldSyncObject(pObject, playerStashContainers))
        {
            spdlog::warn("Excluding sync for {:X}", pObject->formID);
            continue;
        }

        ObjectData objectData{};
        objectData.CellId = cellId;
        objectData.WorldSpaceId = worldSpaceId;
        objectData.CurrentCoords = GridCellCoords::CalculateGridCellCoords(pObject->position.x, pObject->position.y);

        if (!m_world.GetModSystem().GetServerModId(pObject->formID, objectData.Id))
        {
            spdlog::error("Server form id not found for object with form id {:X}", pObject->formID);
            continue;
        }

        if (Lock* pLock = pObject->GetLock())
        {
            objectData.CurrentLockData.IsLocked = pLock->IsLocked();
            objectData.CurrentLockData.LockLevel = pLock->lockLevel;
        }

        if (pObject->baseForm->formType == FormType::Container)
            objectData.CurrentInventory = pObject->GetInventory();

        request.Objects.push_back(objectData);
    }

    m_transport.Send(request);
}

void ObjectService::OnAssignObjectsResponse(const AssignObjectsResponse& acMessage) noexcept
{
    for (const ObjectData& objectData : acMessage.Objects)
    {
        const uint32_t cObjectId = World::Get().GetModSystem().GetGameId(objectData.Id);
        TESObjectREFR* pObject = Cast<TESObjectREFR>(TESForm::GetById(cObjectId));
        if (!pObject)
        {
            spdlog::error("Object not found for form id {:X}", objectData.Id);
            continue;
        }

        CreateObjectEntity(pObject->formID, objectData.ServerId);

        if (objectData.IsSenderFirst)
            continue;

        if (objectData.CurrentLockData != LockData{})
        {
            Lock* pLock = pObject->GetLock();

            if (!pLock)
            {
                pLock = pObject->CreateLock();
                if (!pLock)
                    continue;
            }

            pLock->lockLevel = objectData.CurrentLockData.LockLevel;
            pLock->SetLock(objectData.CurrentLockData.IsLocked);
            pObject->LockChange();
        }

        if (pObject->baseForm->formType == FormType::Container)
        {
            Inventory currentInventory = pObject->GetInventory();

            if (currentInventory.ContainsQuestItems())
                pObject->SetInventoryRetainingQuestItems(currentInventory, objectData.CurrentInventory);
            else
                pObject->SetInventory(objectData.CurrentInventory);
        }
    }
}

void ObjectService::OnRemoveObjects(const NotifyRemoveObjects& acMessage) noexcept
{
    // Only remove ECS bindings; the corresponding Skyrim references still exist.
    ObjectSystem::Remove(m_world, acMessage.ServerIds);
}

entt::entity ObjectService::CreateObjectEntity(const uint32_t acFormId, const uint32_t acServerId) noexcept
{
    spdlog::debug("Assigning object form id {:X} to server id {:X}", acFormId, acServerId);
    return ObjectSystem::Setup(m_world, acFormId, acServerId);
}

static bool IsLever(const TESObjectREFR* apObject) noexcept
{
    return apObject->baseForm && apObject->baseForm->formID == 0x21513;
}

// Doors and levers that are safe to use again later, when the player who used them first is already further ahead.
static bool CanCatchUp(TESObjectREFR* apObject) noexcept
{
    // Levers that only open one gate, and the three of the Shroud Hearth Barrow puzzle. Others can set off traps.
    static const Set<uint32_t> s_levers{0x15762, 0x220B0, 0x285C6, 0x3275F, 0x32BF9, 0x4660D, 0x59133, 0x6A9E2, 0x6F595, 0x6F596,   0x6F597,   0x72DBE,
                                        0x7CC20, 0xAA6D3, 0xAA6D4, 0xAB33C, 0xB1CA0, 0xB6395, 0xC7FF8, 0xF82EF, 0xF82F1, 0x2002F8E, 0x2004E86, 0x403412C};

    if (!apObject->baseForm || apObject->IsTemporary())
        return false;

    if (IsLever(apObject))
        return s_levers.contains(apObject->formID);

    if (apObject->baseForm->formType != FormType::Door)
        return false;

    // Load doors don't open, and doors that are wired to something else can set off traps
    for (const auto type : {ExtraDataType::Teleport, ExtraDataType::EnableStateParent, ExtraDataType::LinkedRef, ExtraDataType::ActivateRef, ExtraDataType::ActivateRefChildren})
    {
        if (apObject->extraData.Contains(type))
            return false;
    }

    return true;
}

void ObjectService::OnActivate(const ActivateEvent& acEvent) noexcept
{
    // The event was queued when the game activated the object, and the game may have deleted the object since (an item
    // an NPC picked up) or the activator. Use them only if their form IDs still name the same objects.
    TESObjectREFR* pObject = Cast<TESObjectREFR>(TESForm::GetById(acEvent.ObjectId));
    Actor* pActivator = Cast<Actor>(TESForm::GetById(acEvent.ActivatorId));
    if (!pObject || pObject != acEvent.pObject || !pActivator || pActivator != acEvent.pActivator)
    {
        spdlog::debug("Activation of {:X} by {:X} skipped: one of them no longer exists", acEvent.ObjectId, acEvent.ActivatorId);
        return;
    }

    const bool cIsLocalPlayer = pActivator == PlayerCharacter::Get();
    if (cIsLocalPlayer)
        CancelPendingActivation(pObject->formID);

    if (acEvent.ActivateFlag)
    {
        pObject->Activate(pActivator, acEvent.Unk1, acEvent.pObjectToGet, acEvent.Count, acEvent.DefaultProcessing);
    }

    if (!m_transport.IsConnected())
        return;

    if (Lock* pLock = pObject->GetLock())
    {
        if (pLock->IsLocked())
            return;
    }

    ActivateRequest request;

    if (!m_world.GetModSystem().GetServerModId(pObject->formID, request.Id))
    {
        spdlog::error("Server form id not found for object form id {:X}", pObject->formID);
        return;
    }

    TESObjectCELL* pCell = pObject->GetParentCellEx();
    if (!pCell)
    {
        spdlog::error("Activated object has no parent cell: {:X}", pObject->formID);
        return;
    }

    if (!m_world.GetModSystem().GetServerModId(pCell->formID, request.CellId))
    {
        spdlog::error("Server cell id not found for cell form id {:X}", pCell->formID);
        return;
    }

    auto view = m_world.view<FormIdComponent>();
    const auto pEntity = std::find_if(std::begin(view), std::end(view), [id = pActivator->formID, view](entt::entity entity) { return view.get<FormIdComponent>(entity).Id == id; });

    if (pEntity == std::end(view))
    {
        // spdlog::error("Activator entity not found for form id {:X}", pActivator->formID);
        return;
    }

    std::optional<uint32_t> serverIdRes = Utils::GetServerId(*pEntity);
    if (!serverIdRes.has_value())
        return;

    request.ActivatorId = serverIdRes.value();
    request.PreActivationOpenState = acEvent.PreActivationOpenState;

    const bool cIsSettled = acEvent.PreActivationOpenState == TESObjectREFR::kOpen || acEvent.PreActivationOpenState == TESObjectREFR::kClosed;
    request.CatchUp = cIsLocalPlayer && (cIsSettled || IsLever(pObject)) && CanCatchUp(pObject);

    m_transport.Send(request);
}

bool ObjectService::CancelPendingActivation(const uint32_t aObjectId) noexcept
{
    return std::erase_if(m_pendingActivations, [aObjectId](const PendingActivation& acEntry) { return acEntry.ObjectId == aObjectId; }) > 0;
}

void ObjectService::AddPendingActivation(const NotifyActivate& acMessage, const uint32_t aObjectId) noexcept
{
    auto* pObject = Cast<TESObjectREFR>(TESForm::GetById(aObjectId));
    const bool cIsLever = acMessage.PreActivationOpenState == TESObjectREFR::kNone;

    // Two pulls of the same lever cancel each other out. For a door, only the last use matters.
    // The object itself may not be loaded yet.
    const bool cWasPending = CancelPendingActivation(aObjectId);
    if ((cIsLever && cWasPending) || (pObject && pObject->IsDeleted()))
        return;

    constexpr size_t cMaxPending = 256;
    if (m_pendingActivations.size() >= cMaxPending)
        m_pendingActivations.erase(m_pendingActivations.begin());

    m_pendingActivations.push_back({aObjectId, acMessage.ActivatorId, acMessage.PreActivationOpenState});
}

void ObjectService::RunPendingActivations() noexcept
{
    const auto now = std::chrono::steady_clock::now();
    if (m_pendingActivations.empty() || now < m_nextPendingCheck)
        return;

    m_nextPendingCheck = now + std::chrono::milliseconds(100);

    const auto* pCell = PlayerCharacter::Get()->parentCell;
    if (!pCell)
        return;

    for (const auto entry : m_pendingActivations)
    {
        auto* pObject = Cast<TESObjectREFR>(TESForm::GetById(entry.ObjectId));
        if (!pObject || pObject->IsDeleted() || pObject->IsDisabled() || pObject->GetParentCellEx() != pCell || !pObject->GetNiNode())
            continue;

        auto* pActor = Utils::GetByServerId<Actor>(entry.ActivatorId);
        if (!pActor || pActor->IsDeleted() || pActor->parentCell != pCell || !pActor->GetNiNode() || !pActor->GetExtension()->IsRemote())
            continue;

        if (IsLever(pObject))
        {
            // Give the previous lever time to finish
            if (now < m_nextLeverPull)
                continue;

            m_nextLeverPull = now + std::chrono::seconds(2);
        }
        else
        {
            const auto* pLock = pObject->GetLock();
            const auto state = pObject->GetOpenState();
            if ((pLock && pLock->IsLocked()) || state == TESObjectREFR::kOpening || state == TESObjectREFR::kClosing)
                continue;

            // Already the way the other player left it
            if (state != entry.OpenState)
            {
                CancelPendingActivation(entry.ObjectId);
                return;
            }
        }

        // Remove it first, using a door twice would close it again
        CancelPendingActivation(entry.ObjectId);
        spdlog::info("Catching up on activation of {:X} by {:X}", entry.ObjectId, entry.ActivatorId);
        pObject->Activate(pActor, 0, nullptr, 1, 0);
        return;
    }
}

void ObjectService::OnActivateNotify(const NotifyActivate& acMessage) noexcept
{
    if (acMessage.CatchUp)
    {
        if (const uint32_t cPendingId = m_world.GetModSystem().GetGameId(acMessage.Id))
            AddPendingActivation(acMessage, cPendingId);
        return;
    }

    Actor* pActor = Utils::GetByServerId<Actor>(acMessage.ActivatorId);
    if (!pActor)
    {
        spdlog::error("{}: could not find actor server id {:X}", __FUNCTION__, acMessage.ActivatorId);
        return;
    }

    const uint32_t cObjectId = World::Get().GetModSystem().GetGameId(acMessage.Id);
    TESObjectREFR* pObject = Cast<TESObjectREFR>(TESForm::GetById(cObjectId));
    if (!pObject)
    {
        spdlog::error("Failed to retrieve object to activate.");
        return;
    }

    if (pObject->baseForm->formType == FormType::Door)
    {
        auto remotePreActivationState = static_cast<TESObjectREFR::OpenState>(acMessage.PreActivationOpenState);
        TESObjectREFR::OpenState localState = pObject->GetOpenState();

        if (remotePreActivationState != localState)
        {
            // The doors are unsynced at this point. If we'll Activate the one on our side
            // it'll just continue to be unsynced (open remotely, closed locally and vice versa)
            return;
        }
    }

    // unsure if these flags are the best, but these are passed with the papyrus Activate fn
    // might be an idea to have the client send the flags through NotifyActivate
    pObject->Activate(pActor, 0, nullptr, 1, 0);
}

void ObjectService::OnLockChange(const LockChangeEvent& acEvent) noexcept
{
    if (!m_transport.IsConnected())
        return;

    LockChangeRequest request;

    if (!m_world.GetModSystem().GetServerModId(acEvent.FormId, request.Id))
    {
        spdlog::error("Server form id for lock object not found, form id: {:X}", acEvent.FormId);
        return;
    }

    const auto* const pObject = Cast<TESObjectREFR>(TESForm::GetById(acEvent.FormId));

    TESObjectCELL* pCell = pObject->GetParentCellEx();
    if (!pCell)
    {
        spdlog::error("Activated object has no parent cell: {:X}", pObject->formID);
        return;
    }

    if (!m_world.GetModSystem().GetServerModId(pCell->formID, request.CellId))
    {
        spdlog::error("Server cell id for cell not found, cell form id: {:X}", pCell->formID);
        return;
    }

    request.IsLocked = acEvent.IsLocked;
    request.LockLevel = acEvent.LockLevel;

    m_transport.Send(request);
}

void ObjectService::OnLockChangeNotify(const NotifyLockChange& acMessage) noexcept
{
    const auto cObjectId = World::Get().GetModSystem().GetGameId(acMessage.Id);
    if (cObjectId == 0)
    {
        spdlog::error("Failed to retrieve object id to (un)lock.");
        return;
    }

    auto* pObject = Cast<TESObjectREFR>(TESForm::GetById(cObjectId));
    if (!pObject)
    {
        spdlog::error("Failed to retrieve object to (un)lock.");
        return;
    }

    auto* pLock = pObject->GetLock();

    if(!acMessage.IsLocked)
    {
        if (!pLock || !pLock->IsLocked())
            return;
    }

    if (!pLock && acMessage.IsLocked)
    {
        pLock = pObject->CreateLock();
        if (!pLock)
        {
            spdlog::error("Failed to create lock for object form id {:X}", pObject->formID);
            return;
        }
    }

    pLock->lockLevel = acMessage.LockLevel;
    pLock->SetLock(acMessage.IsLocked);
    pObject->LockChange();
}

// ScriptAnimationEvent carries a LOCAL form id; the wire format
// (ScriptAnimationRequest/NotifyScriptAnimation.FormID) carries a SERVER id.
// The translation happens here; refs without a server id are local-only.
void ObjectService::OnScriptAnimationEvent(const ScriptAnimationEvent& acEvent) noexcept
{
    if (!m_transport.IsOnline())
        return;

    auto view = m_world.view<FormIdComponent>();
    const auto it = std::find_if(view.begin(), view.end(), [view, id = acEvent.FormID](auto entity) { return view.get<FormIdComponent>(entity).Id == id; });

    if (it == view.end())
    {
        spdlog::debug("{}: no synced entity for form id {:X}, event {}", __FUNCTION__, acEvent.FormID, acEvent.EventName.c_str());
        return;
    }

    std::optional<uint32_t> serverIdRes = Utils::GetServerId(*it);
    if (!serverIdRes.has_value())
        return;

    ScriptAnimationRequest request{};
    request.FormID = serverIdRes.value();
    request.Animation = acEvent.Animation;
    request.EventName = acEvent.EventName;
    request.IsSubGraph = acEvent.IsSubGraph;

    spdlog::info("Sending script animation {}/{} of {:X} (server id {:X}), subgraph: {}", acEvent.Animation.c_str(), acEvent.EventName.c_str(),
                 acEvent.FormID, request.FormID, acEvent.IsSubGraph);
    m_transport.Send(request);
}

void ObjectService::OnWaveCommand(const WaveCommandEvent& acEvent) noexcept
{
    if (!m_transport.IsOnline())
        return;

    auto view = m_world.view<FormIdComponent>();
    const auto it = std::find_if(view.begin(), view.end(), [view](auto entity) { return view.get<FormIdComponent>(entity).Id == 0x14; });

    if (it == view.end())
    {
        spdlog::debug("{}: local player entity not found", __FUNCTION__);
        return;
    }

    std::optional<uint32_t> serverIdRes = Utils::GetServerId(*it);
    if (!serverIdRes.has_value())
    {
        spdlog::debug("{}: local player has no server id yet", __FUNCTION__);
        return;
    }

    ScriptAnimationRequest request{};
    request.FormID = serverIdRes.value();
    request.EventName = "IdleWave";

    m_transport.Send(request);

    // The relay no longer echoes to the sender; play the wave locally.
    BSFixedString eventName("IdleWave");
    PlayerCharacter::Get()->SendAnimationEvent(&eventName);
}

void ObjectService::OnNotifyScriptAnimation(const NotifyScriptAnimation& acMessage) noexcept
{
    // FormID carries a server id; resolve it to whatever local form mirrors that entity
    TESObjectREFR* pObject = Utils::GetByServerId<TESObjectREFR>(acMessage.FormID);

    spdlog::info("Received script animation {}/{} for server id {:X} ({:X}), subgraph: {}", acMessage.Animation.c_str(), acMessage.EventName.c_str(),
                 acMessage.FormID, pObject ? pObject->formID : 0, acMessage.IsSubGraph);

    // Kept even when the copy isn't loaded yet, so it still gets the event once it is.
    if (acMessage.IsSubGraph)
    {
        m_subGraphReplays[acMessage.FormID].EventName = acMessage.EventName.c_str();
        RetrySubGraphEvent(acMessage.FormID, "received");
        return;
    }

    if (!pObject)
        return;

    BSFixedString eventName(acMessage.EventName.c_str());
    if (acMessage.Animation == String{})
    {
        if (IsRepeatedScriptAnimation(pObject->formID, acMessage.EventName.c_str(), true))
        {
            spdlog::info("Script animation {} of {:X} was already played by a script here, not played again", acMessage.EventName.c_str(), pObject->formID);
            return;
        }
        pObject->SendAnimationEvent(&eventName);
    }
    else
    {
        BSFixedString animation(acMessage.Animation.c_str());
        pObject->PlayAnimationAndWait(&animation, &eventName);
    }
}

// Tries the event from the next update on, until a worn item's graph takes it or it times out.
void ObjectService::RetrySubGraphEvent(uint32_t aServerId, const char* acpReason) noexcept
{
    constexpr double cGiveUpAfter = 10.0;

    auto it = m_subGraphReplays.find(aServerId);
    if (it == m_subGraphReplays.end())
        return;

    spdlog::info("Subgraph event {} for server id {:X} is pending ({})", it.value().EventName.c_str(), aServerId, acpReason);
    it.value().Delay = 0.0;
    it.value().TimeLeft = cGiveUpAfter;
}

// The skin armor can be equipped on the copy after the event arrived. A pending event gets more time, one that was
// already taken is left alone.
void ObjectService::OnNotifyEquipmentChanges(const NotifyEquipmentChanges& acMessage) noexcept
{
    auto it = m_subGraphReplays.find(acMessage.ServerId);
    if (it != m_subGraphReplays.end() && it.value().Delay >= 0.0)
        RetrySubGraphEvent(acMessage.ServerId, "gear changed");
}

// A beast form respawns the copy, which loads a new body that has missed the event.
void ObjectService::OnCharacterSpawnRequest(const CharacterSpawnRequest& acMessage) noexcept
{
    RetrySubGraphEvent(acMessage.ServerId, "copy respawned");
}

void ObjectService::OnUpdate(const UpdateEvent& acEvent) noexcept
{
    RunPendingActivations();

    constexpr double cRetryInterval = 0.25;

    for (auto it = m_subGraphReplays.begin(); it != m_subGraphReplays.end(); ++it)
    {
        auto& replay = it.value();
        if (replay.Delay < 0.0)
            continue;

        replay.Delay -= acEvent.Delta;
        replay.TimeLeft -= acEvent.Delta;
        if (replay.Delay > 0.0)
            continue;

        TESObjectREFR* pObject = Utils::GetByServerId<TESObjectREFR>(it->first);
        if (pObject && pObject->GetNiNode() && SendSubGraphEventUnsynced(pObject, replay.EventName.c_str()))
        {
            replay.Delay = -1.0;
            spdlog::info("Subgraph event {} taken by {:X} (server id {:X})", replay.EventName.c_str(), pObject->formID, it->first);
            continue;
        }

        if (replay.TimeLeft <= 0.0)
        {
            replay.Delay = -1.0;
            spdlog::info("Subgraph event {} for server id {:X} not taken, giving up", replay.EventName.c_str(), it->first);
            continue;
        }

        replay.Delay = cRetryInterval;
    }
}

BSTEventResult ObjectService::OnEvent(const TESActivateEvent* acEvent, const EventDispatcher<TESActivateEvent>* aDispatcher)
{
#if ENVIRONMENT_DEBUG
    auto view = m_world.view<ObjectComponent>();

    const auto itor = std::find_if(std::begin(view), std::end(view), [id = acEvent->object->formID, view](entt::entity entity) { return view.get<ObjectComponent>(entity).Id == id; });

    if (itor == std::end(view))
    {
        AddObjectComponent(acEvent->object);
    }
#endif

    return BSTEventResult::kOk;
}
