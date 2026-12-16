#include <Services/DroppedItemService.h>

#include <BranchInfo.h>
#include <World.h>

#include <Events/UpdateEvent.h>
#include <Events/DisconnectedEvent.h>
#include <Events/DropItemEvent.h>
#include <Events/ReferencePickUpEvent.h>

#include <Messages/DropItemRequest.h>
#include <Messages/DropItemResponse.h>
#include <Messages/DroppedItemMoveRequest.h>
#include <Messages/PickUpDroppedItemRequest.h>
#include <Messages/NotifyDroppedItemsSpawn.h>
#include <Messages/NotifyDroppedItemMove.h>
#include <Messages/NotifyDroppedItemsRemove.h>

#include <Games/TES.h>
#include <Forms/TESObjectCELL.h>
#include <Forms/TESWorldSpace.h>
#include <Forms/TESBoundObject.h>
#include <Forms/AlchemyItem.h>

namespace
{
// How often the simulating client sends the transform while the item moves.
constexpr double cSendInterval = 0.1;
// Settled: slower than cRestSpeed (units/s) for cRestDuration.
constexpr float cRestSpeed = 2.f;
constexpr double cRestDuration = 0.5;
// Stops the simulation of an item that never settles, such as one jittering against geometry.
constexpr double cMaxSimulationTime = 10.0;
// A following copy gives up and rests where it is if the stream stops.
constexpr double cFollowTimeout = 3.0;
// Time a following copy gets to reach its final transform.
constexpr double cSettleTimeout = 1.0;
constexpr float cSettleDistance = 1.f;
constexpr float cMinTranslationSpeed = 10.f;
// Remote drops that failed to spawn, e.g. while their cell loads, are retried this often...
constexpr double cSpawnRetryInterval = 1.0;
// ...this many times, and at most this many are kept waiting at once.
constexpr uint32_t cMaxSpawnAttempts = 10;
constexpr size_t cMaxPendingSpawns = 64;
// Unresolved handles of unwanted drops are looked up this many times, once per retry interval, and at most this many
// are kept.
constexpr uint32_t cMaxOrphanChecks = 30;
constexpr size_t cMaxOrphanedHandles = 128;

DroppedItemTransform GetTransform(const TESObjectREFR* apReference) noexcept
{
    DroppedItemTransform transform{};
    transform.Position = apReference->position;
    transform.Rotation = apReference->rotation;
    return transform;
}
} // namespace

DroppedItemService::DroppedItemService(World& aWorld, entt::dispatcher& aDispatcher, TransportService& aTransport) noexcept
    : m_world(aWorld)
    , m_transport(aTransport)
{
    m_updateConnection = aDispatcher.sink<UpdateEvent>().connect<&DroppedItemService::OnUpdate>(this);
    m_disconnectedConnection = aDispatcher.sink<DisconnectedEvent>().connect<&DroppedItemService::OnDisconnected>(this);
    m_dropItemConnection = aDispatcher.sink<DropItemEvent>().connect<&DroppedItemService::OnDropItem>(this);
    m_referencePickUpConnection = aDispatcher.sink<ReferencePickUpEvent>().connect<&DroppedItemService::OnReferencePickUp>(this);
    m_dropItemResponseConnection = aDispatcher.sink<DropItemResponse>().connect<&DroppedItemService::OnDropItemResponse>(this);
    m_droppedItemsSpawnConnection = aDispatcher.sink<NotifyDroppedItemsSpawn>().connect<&DroppedItemService::OnNotifyDroppedItemsSpawn>(this);
    m_droppedItemMoveConnection = aDispatcher.sink<NotifyDroppedItemMove>().connect<&DroppedItemService::OnNotifyDroppedItemMove>(this);
    m_droppedItemsRemoveConnection = aDispatcher.sink<NotifyDroppedItemsRemove>().connect<&DroppedItemService::OnNotifyDroppedItemsRemove>(this);
}

void DroppedItemService::OnUpdate(const UpdateEvent& acEvent) noexcept
{
    UpdatePendingSpawns(acEvent.Delta);
    UpdateOrphanedHandles(acEvent.Delta);

    for (auto& item : m_items)
    {
        if (item.IsAtRest)
            continue;

        if (item.IsSimulatedLocally)
            UpdateSimulatedItem(item, acEvent.Delta);
        else
            UpdateFollowingItem(item, acEvent.Delta);
    }
}

void DroppedItemService::OnDisconnected(const DisconnectedEvent&) noexcept
{
    // The server owns registered items. Keeping a copy would leave an untracked item behind.
    for (const auto& item : m_items)
    {
        if (item.ServerId != 0)
            DeleteReference(item);
    }

    m_items.clear();

    // References created for pending drops belong to the session as well.
    Vector<uint32_t> pendingIds{};
    for (const auto& pending : m_pendingSpawns)
        pendingIds.push_back(pending.Data.ServerId);
    for (const uint32_t serverId : pendingIds)
        DiscardPendingSpawn(serverId);
    m_pendingSpawns.clear();
    m_noHandleServerIds.clear();
}

void DroppedItemService::OnDropItem(const DropItemEvent& acEvent) noexcept
{
    if (!m_transport.IsConnected() || !m_world.GetServerSettings().ItemDropsEnabled)
        return;

    auto* pReference = Cast<TESObjectREFR>(TESForm::GetById(acEvent.FormId));
    if (!pReference || !pReference->baseForm)
        return;

    TESObjectCELL* pCell = pReference->GetParentCellEx();
    if (!pCell)
        return;

    auto& modSystem = m_world.GetModSystem();

    DropItemRequest request{};
    request.LocalId = acEvent.FormId;
    request.Item = acEvent.Item;
    request.Transform = GetTransform(pReference);

    if (!modSystem.GetServerModId(pCell->formID, request.CellId))
    {
        spdlog::error("{}: server cell id not found for cell {:X}", __FUNCTION__, pCell->formID);
        return;
    }

    if (TESWorldSpace* pWorldSpace = pReference->GetWorldSpace())
    {
        if (!modSystem.GetServerModId(pWorldSpace->formID, request.WorldSpaceId))
        {
            spdlog::error("{}: server worldspace id not found for worldspace {:X}", __FUNCTION__, pWorldSpace->formID);
            return;
        }
    }

    TrackedItem item{};
    item.FormId = acEvent.FormId;
    item.BaseFormId = pReference->baseForm->formID;
    item.IsSimulatedLocally = true;
    item.LastTransform = request.Transform;
    item.LastSentTransform = request.Transform;
    m_items.push_back(item);

    m_transport.Send(request);
}

void DroppedItemService::OnReferencePickUp(const ReferencePickUpEvent& acEvent) noexcept
{
    TrackedItem* pItem = FindByFormId(acEvent.FormId);
    if (!pItem)
        return;

    if (pItem->ServerId == 0)
    {
        // The server has not answered the drop yet; send the pickup once it does.
        pItem->IsPickedUpBeforeRegistration = true;
        pItem->IsAtRest = true;
        return;
    }

    SendPickUp(*pItem);
    Erase(*pItem);
}

void DroppedItemService::OnDropItemResponse(const DropItemResponse& acMessage) noexcept
{
    // Only the local player's unregistered drops have no server id.
    TrackedItem* pItem = FindByFormId(acMessage.LocalId);
    if (!pItem || pItem->ServerId != 0)
        return;

    // The server did not register the drop, so the item stays local only.
    if (acMessage.ServerId == 0)
    {
        Erase(*pItem);
        return;
    }

    pItem->ServerId = acMessage.ServerId;
#if !IS_MASTER
    spdlog::debug("Registered drop {:X}, ref {:X}, base {:X}", pItem->ServerId, pItem->FormId, pItem->BaseFormId);
#endif

    if (pItem->IsPickedUpBeforeRegistration)
    {
        SendPickUp(*pItem);
        Erase(*pItem);
        return;
    }

    // The item settled before the server answered.
    if (pItem->IsAtRest)
        SendMove(*pItem);
}

void DroppedItemService::OnNotifyDroppedItemsSpawn(const NotifyDroppedItemsSpawn& acMessage) noexcept
{
    m_items.reserve(m_items.size() + acMessage.Items.size());

    for (const DroppedItemData& data : acMessage.Items)
    {
        if (FindByServerId(data.ServerId))
        {
            DiscardPendingSpawn(data.ServerId);
            continue;
        }

        // Already waiting for a retry: keep the latest payload and let the scheduled retry count the attempt.
        if (PendingSpawn* pPending = FindPendingSpawn(data.ServerId))
        {
            pPending->Data = data;
            continue;
        }

        if (m_noHandleServerIds.contains(data.ServerId))
            continue;

        // A spawn that may need a retry slot only starts if one is free, so a created reference is never left untracked.
        if (m_pendingSpawns.size() >= cMaxPendingSpawns)
        {
            spdlog::warn("{}: retry queue full, not spawning dropped item {:X}", __FUNCTION__, data.ServerId);
            continue;
        }

        SpawnState state{};
        SpawnResult result{};
        if (TESObjectREFR* pReference = SpawnItem(data, state, result))
        {
            TrackSpawned(data, pReference);
            continue;
        }

        if (result == SpawnResult::Unresolved)
            QueueRetry(data, state);
        else
        {
            if (result == SpawnResult::NoHandle)
                m_noHandleServerIds.insert(data.ServerId);
            spdlog::warn("{}: cannot spawn dropped item {:X} ({:X}:{:X}), {}", __FUNCTION__, data.ServerId, data.Item.BaseId.ModId, data.Item.BaseId.BaseId,
                         result == SpawnResult::Permanent ? "its form, cell or worldspace is missing" : "the engine returned no handle, not creating it again");
        }
    }
}

void DroppedItemService::TrackSpawned(const DroppedItemData& acData, TESObjectREFR* apReference) noexcept
{
    ErasePendingSpawn(acData.ServerId);

    TrackedItem item{};
    item.FormId = apReference->formID;
    item.BaseFormId = apReference->baseForm->formID;
    item.ServerId = acData.ServerId;
#if !IS_MASTER
    spdlog::debug("Spawned drop {:X}, ref {:X}, base {:X}, count {}", item.ServerId, item.FormId, item.BaseFormId, acData.Item.Count);
#endif
    item.IsAtRest = acData.IsAtRest;
    item.TargetTransform = acData.Transform;

    // Physics stays with the simulating client while the item moves.
    if (!item.IsAtRest)
        EnsureKeyframed(item, apReference);

    m_items.push_back(item);
}

void DroppedItemService::QueueRetry(const DroppedItemData& acData, const SpawnState& acState) noexcept
{
    // The caller checked for a free slot before creating anything.
    PendingSpawn pending{};
    pending.Data = acData;
    pending.State = acState;
    pending.Attempts = 1;
    pending.TimeUntilRetry = cSpawnRetryInterval;
    m_pendingSpawns.push_back(std::move(pending));
}

void DroppedItemService::UpdatePendingSpawns(double aDelta) noexcept
{
    if (m_pendingSpawns.empty())
        return;

    // Copy the ids due this frame: a successful spawn erases from the queue.
    Vector<uint32_t> due{};
    for (auto& pending : m_pendingSpawns)
    {
        pending.TimeUntilRetry -= aDelta;
        if (pending.TimeUntilRetry <= 0.0)
            due.push_back(pending.Data.ServerId);
    }

    for (const uint32_t serverId : due)
    {
        PendingSpawn* pPending = FindPendingSpawn(serverId);
        if (!pPending)
            continue;

        if (FindByServerId(serverId))
        {
            DiscardPendingSpawn(serverId);
            continue;
        }

        const DroppedItemData data = pPending->Data;
        SpawnState state = pPending->State;
        SpawnResult result{};
        if (TESObjectREFR* pReference = SpawnItem(data, state, result))
        {
            spdlog::info("{}: spawned dropped item {:X} on attempt {}", __FUNCTION__, serverId, pPending->Attempts + 1);
            TrackSpawned(data, pReference);
            continue;
        }

        pPending = FindPendingSpawn(serverId);
        if (!pPending)
            continue;

        pPending->State = state;
        ++pPending->Attempts;
        if (result != SpawnResult::Unresolved || pPending->Attempts >= cMaxSpawnAttempts)
        {
            spdlog::warn("{}: giving up on dropped item {:X} ({:X}:{:X}) after {} attempts, {}", __FUNCTION__, serverId, data.Item.BaseId.ModId,
                         data.Item.BaseId.BaseId, pPending->Attempts,
                         result == SpawnResult::Permanent ? "its form, cell or worldspace is missing"
                         : result == SpawnResult::Unresolved ? "the created reference never resolved"
                                                              : "the engine returned no handle");
            DiscardPendingSpawn(serverId);
            continue;
        }

        pPending->TimeUntilRetry = cSpawnRetryInterval;
    }
}

DroppedItemService::PendingSpawn* DroppedItemService::FindPendingSpawn(uint32_t aServerId) noexcept
{
    if (aServerId == 0)
        return nullptr;

    const auto it = std::find_if(m_pendingSpawns.begin(), m_pendingSpawns.end(), [aServerId](const PendingSpawn& acPending) { return acPending.Data.ServerId == aServerId; });
    return it != m_pendingSpawns.end() ? &*it : nullptr;
}

void DroppedItemService::ErasePendingSpawn(uint32_t aServerId) noexcept
{
    const auto it = std::find_if(m_pendingSpawns.begin(), m_pendingSpawns.end(), [aServerId](const PendingSpawn& acPending) { return acPending.Data.ServerId == aServerId; });
    if (it == m_pendingSpawns.end())
        return;

    if (it != m_pendingSpawns.end() - 1)
        *it = std::move(m_pendingSpawns.back());
    m_pendingSpawns.pop_back();
}

// Drops a pending spawn that will not be tracked. A reference the engine already created for it must not stay in the
// world untracked: delete it if its handle resolves now, or keep looking it up for a while if it does not.
void DroppedItemService::DiscardPendingSpawn(uint32_t aServerId) noexcept
{
    const PendingSpawn* pPending = FindPendingSpawn(aServerId);
    if (!pPending)
        return;

    if (const uint32_t cHandle = pPending->State.RefHandle)
    {
        if (TESObjectREFR* pReference = TESObjectREFR::GetByHandle(cHandle))
        {
            if (pReference->baseForm && pReference->baseForm->formID == pPending->State.BaseFormId)
            {
                spdlog::info("{}: deleting the created reference {:X} of dropped item {:X}", __FUNCTION__, pReference->formID, aServerId);
                pReference->Disable();
                pReference->Delete();
            }
        }
        else
        {
            if (m_orphanedHandles.size() >= cMaxOrphanedHandles)
            {
                spdlog::warn("{}: too many unresolved references, no longer watching handle {:X} of dropped item {:X}", __FUNCTION__,
                             m_orphanedHandles.front().Handle, m_orphanedHandles.front().ServerId);
                m_orphanedHandles.erase(m_orphanedHandles.begin());
            }

            spdlog::info("{}: watching unresolved handle {:X} of discarded dropped item {:X} for cleanup", __FUNCTION__, cHandle, aServerId);
            m_orphanedHandles.push_back({cHandle, pPending->State.BaseFormId, aServerId, 0});
        }
    }

    ErasePendingSpawn(aServerId);
}

void DroppedItemService::UpdateOrphanedHandles(double aDelta) noexcept
{
    if (m_orphanedHandles.empty())
        return;

    m_timeUntilOrphanCheck -= aDelta;
    if (m_timeUntilOrphanCheck > 0.0)
        return;
    m_timeUntilOrphanCheck = cSpawnRetryInterval;

    std::erase_if(m_orphanedHandles, [](OrphanedHandle& aOrphan)
    {
        if (TESObjectREFR* pReference = TESObjectREFR::GetByHandle(aOrphan.Handle))
        {
            // The handle's generation guards against reuse; the base check makes sure it is the reference we created.
            if (pReference->baseForm && pReference->baseForm->formID == aOrphan.BaseFormId)
            {
                spdlog::info("UpdateOrphanedHandles: deleting late reference {:X} of discarded dropped item {:X}", pReference->formID, aOrphan.ServerId);
                pReference->Disable();
                pReference->Delete();
            }
            return true;
        }

        if (++aOrphan.Attempts < cMaxOrphanChecks)
            return false;

        spdlog::warn("UpdateOrphanedHandles: handle {:X} of discarded dropped item {:X} never resolved, giving up", aOrphan.Handle, aOrphan.ServerId);
        return true;
    });
}

void DroppedItemService::OnNotifyDroppedItemMove(const NotifyDroppedItemMove& acMessage) noexcept
{
    const auto& move = acMessage.Move;

    TrackedItem* pItem = FindByServerId(move.ServerId);
    if (!pItem)
    {
        // Not spawned yet: the retry uses the latest transform.
        if (PendingSpawn* pPending = FindPendingSpawn(move.ServerId))
        {
            pPending->Data.Transform = move.Transform;
            pPending->Data.IsAtRest = move.IsAtRest;
        }
        return;
    }

    if (pItem->IsSimulatedLocally)
        return;

    // A copy that timed out resumes following, so a late update still lands it.
    pItem->IsAtRest = false;
    pItem->TimeSinceUpdate = 0.0;
    pItem->TargetTransform = move.Transform;
    pItem->IsSettling = move.IsAtRest;

    TESObjectREFR* pReference = GetReference(*pItem);

    const NiPoint3 position(move.Transform.Position);
    const NiPoint3 rotation(move.Transform.Rotation);

    // Without 3D there is nothing to animate; place the reference so it loads in the right spot.
    if (!pReference || !pReference->GetNiNode())
    {
        if (pReference)
        {
            pReference->SetLocation(position);
            pReference->SetRotation(rotation.x, rotation.y, rotation.z);
        }

        pItem->IsAtRest = move.IsAtRest;
        return;
    }

    EnsureKeyframed(*pItem, pReference);

    // Reach the new sample by the time the next one arrives.
    const float distance = glm::distance(static_cast<glm::vec3>(pReference->position), static_cast<glm::vec3>(position));
    const float speed = std::max(distance / static_cast<float>(cSendInterval), cMinTranslationSpeed);
    pReference->TranslateTo(position, rotation, speed);
}

void DroppedItemService::OnNotifyDroppedItemsRemove(const NotifyDroppedItemsRemove& acMessage) noexcept
{
    for (const uint32_t serverId : acMessage.ServerIds)
    {
        // A removed item must never reappear from a late retry.
        DiscardPendingSpawn(serverId);
        m_noHandleServerIds.erase(serverId);

        TrackedItem* pItem = FindByServerId(serverId);
#if !IS_MASTER
        spdlog::debug("Received removal for drop {:X}, tracked {}", serverId, pItem != nullptr);
#endif
        if (!pItem)
            continue;

        DeleteReference(*pItem);
        Erase(*pItem);
    }
}

void DroppedItemService::UpdateSimulatedItem(TrackedItem& aItem, double aDelta) noexcept
{
    if (TESObjectREFR* pReference = GetReference(aItem))
    {
        aItem.SimulationTime += aDelta;
        aItem.TimeSinceSend += aDelta;
        aItem.LastTransform = GetTransform(pReference);

        // No 3D means no rigid body yet.
        if (pReference->GetNiNode())
        {
            NiPoint3 velocity{};
            pReference->GetLinearVelocity(velocity);

            if (glm::length(static_cast<glm::vec3>(velocity)) < cRestSpeed)
                aItem.RestTime += aDelta;
            else
                aItem.RestTime = 0.0;
        }

        aItem.IsAtRest = aItem.RestTime >= cRestDuration || aItem.SimulationTime >= cMaxSimulationTime;
    }
    else
    {
        // The reference is gone, e.g. its cell unloaded. Leave the item where it was last seen.
        aItem.IsAtRest = true;
    }

    // Without a server id yet, the drop response sends the final transform.
    if (aItem.ServerId == 0)
        return;

    if (aItem.IsAtRest || (aItem.TimeSinceSend >= cSendInterval && aItem.LastTransform != aItem.LastSentTransform))
        SendMove(aItem);
}

void DroppedItemService::UpdateFollowingItem(TrackedItem& aItem, double aDelta) noexcept
{
    aItem.TimeSinceUpdate += aDelta;

    TESObjectREFR* pReference = GetReference(aItem);
    if (!pReference)
        return;

    // The copy may have spawned before its 3D loaded.
    EnsureKeyframed(aItem, pReference);

    if (aItem.IsSettling)
    {
        const float distance = glm::distance(static_cast<glm::vec3>(pReference->position), static_cast<glm::vec3>(aItem.TargetTransform.Position));
        if (distance <= cSettleDistance || aItem.TimeSinceUpdate >= cSettleTimeout)
            FinishFollowing(aItem);
    }
    else if (aItem.TimeSinceUpdate >= cFollowTimeout)
    {
        spdlog::debug("{}: no transform for dropped item {:X} in {}s, letting it rest", __FUNCTION__, aItem.ServerId, cFollowTimeout);
        FinishFollowing(aItem);
    }
}

void DroppedItemService::SendMove(TrackedItem& aItem) noexcept
{
    DroppedItemMoveRequest request{};
    request.Move.ServerId = aItem.ServerId;
    request.Move.Transform = aItem.LastTransform;
    request.Move.IsAtRest = aItem.IsAtRest;

    m_transport.Send(request);

    aItem.TimeSinceSend = 0.0;
    aItem.LastSentTransform = aItem.LastTransform;
}

void DroppedItemService::SendPickUp(const TrackedItem& acItem) const noexcept
{
    PickUpDroppedItemRequest request{};
    request.ServerId = acItem.ServerId;

#if !IS_MASTER
    spdlog::debug("Requesting pickup of drop {:X}, ref {:X}, base {:X}, early {}",
        acItem.ServerId, acItem.FormId, acItem.BaseFormId, acItem.IsPickedUpBeforeRegistration);
#endif
    m_transport.Send(request);
}

void DroppedItemService::EnsureKeyframed(TrackedItem& aItem, TESObjectREFR* apReference) noexcept
{
    if (!aItem.IsKeyframed)
        aItem.IsKeyframed = apReference->SetMotionType(TESObjectREFR::MotionType::kKeyframed);
}

void DroppedItemService::FinishFollowing(TrackedItem& aItem) noexcept
{
    aItem.IsAtRest = true;
    aItem.IsSettling = false;

    TESObjectREFR* pReference = GetReference(aItem);
    if (!pReference)
        return;

    pReference->StopTranslation();

    // Give physics back, so the item reacts to hits like any other loose item.
    if (aItem.IsKeyframed)
        pReference->SetMotionType(TESObjectREFR::MotionType::kDynamic);

    aItem.IsKeyframed = false;
}

TESObjectREFR* DroppedItemService::SpawnItem(const DroppedItemData& acData, SpawnState& aState, SpawnResult& aResult) const noexcept
{
    NiPoint3 position(acData.Transform.Position);
    NiPoint3 rotation(acData.Transform.Rotation);

    // An earlier attempt created a reference: only resolve it again, never create a second one.
    if (aState.RefHandle)
    {
        TESObjectREFR* pReference = TESObjectREFR::GetByHandle(aState.RefHandle);
        if (!pReference)
        {
            spdlog::debug("{}: created reference of dropped item {:X} still does not resolve", __FUNCTION__, acData.ServerId);
            aResult = SpawnResult::Unresolved;
            return nullptr;
        }

        // Created for an older payload; move it to the latest transform.
        pReference->SetLocation(position);
        pReference->SetRotation(rotation.x, rotation.y, rotation.z);
        pReference->SetItemData(acData.Item);
        aResult = SpawnResult::Spawned;
        return pReference;
    }

    auto& modSystem = m_world.GetModSystem();
    aResult = SpawnResult::Permanent;

    // Resolve the place first, so a crafted potion is never created for a cell this client lacks.
    TESObjectCELL* pCell = nullptr;
    TESWorldSpace* pWorldSpace = nullptr;

    if (acData.WorldSpaceId)
        pWorldSpace = Cast<TESWorldSpace>(TESForm::GetById(modSystem.GetGameId(acData.WorldSpaceId)));
    else
        pCell = Cast<TESObjectCELL>(TESForm::GetById(modSystem.GetGameId(acData.CellId)));

    if (!pCell && !pWorldSpace)
        return nullptr;

    TESBoundObject* pBaseForm = nullptr;
    if (aState.BaseFormId)
        pBaseForm = Cast<TESBoundObject>(TESForm::GetById(aState.BaseFormId));
    // A player-crafted potion or poison only has a temporary form id, so recreate it from the dropper's recipe.
    if (!pBaseForm && !acData.Item.Potion.Effects.empty())
        pBaseForm = AlchemyItem::Create(acData.Item.Potion);
    else if (!pBaseForm)
        pBaseForm = Cast<TESBoundObject>(TESForm::GetById(modSystem.GetGameId(acData.Item.BaseId)));
    if (!pBaseForm)
        return nullptr;

    aState.BaseFormId = pBaseForm->formID;

    const uint32_t cHandle = ModManager::Get()->SpawnReferenceHandle(pBaseForm, position, rotation, pCell, pWorldSpace);
    if (!cHandle)
    {
        spdlog::debug("{}: the engine returned no handle for dropped item {:X}", __FUNCTION__, acData.ServerId);
        aResult = SpawnResult::NoHandle;
        return nullptr;
    }

    TESObjectREFR* pReference = TESObjectREFR::GetByHandle(cHandle);
    if (!pReference)
    {
        spdlog::debug("{}: the reference created for dropped item {:X} did not resolve (handle {:X})", __FUNCTION__, acData.ServerId, cHandle);
        aState.RefHandle = cHandle;
        aResult = SpawnResult::Unresolved;
        return nullptr;
    }

    pReference->SetItemData(acData.Item);

    aResult = SpawnResult::Spawned;
    return pReference;
}

TESObjectREFR* DroppedItemService::GetReference(const TrackedItem& acItem) const noexcept
{
    auto* pReference = Cast<TESObjectREFR>(TESForm::GetById(acItem.FormId));
    if (!pReference || !pReference->baseForm || pReference->baseForm->formID != acItem.BaseFormId)
        return nullptr;

    return pReference;
}

void DroppedItemService::DeleteReference(const TrackedItem& acItem) const noexcept
{
    TESObjectREFR* pReference = GetReference(acItem);
#if !IS_MASTER
    spdlog::debug("Deleting drop {:X}, ref {:X}, base {:X}, resolved {}", acItem.ServerId, acItem.FormId, acItem.BaseFormId, pReference != nullptr);
#endif
    if (!pReference)
        return;

    pReference->Disable();
    pReference->Delete();
}

DroppedItemService::TrackedItem* DroppedItemService::FindByFormId(uint32_t aFormId) noexcept
{
    const auto it = std::find_if(m_items.begin(), m_items.end(), [aFormId](const TrackedItem& acItem) { return acItem.FormId == aFormId; });
    return it != m_items.end() ? &*it : nullptr;
}

DroppedItemService::TrackedItem* DroppedItemService::FindByServerId(uint32_t aServerId) noexcept
{
    if (aServerId == 0)
        return nullptr;

    const auto it = std::find_if(m_items.begin(), m_items.end(), [aServerId](const TrackedItem& acItem) { return acItem.ServerId == aServerId; });
    return it != m_items.end() ? &*it : nullptr;
}

// Order doesn't matter: swap with the last item instead of shifting.
void DroppedItemService::Erase(const TrackedItem& acItem) noexcept
{
    auto& item = m_items[&acItem - m_items.data()];
    if (&item != &m_items.back())
        item = std::move(m_items.back());

    m_items.pop_back();
}
