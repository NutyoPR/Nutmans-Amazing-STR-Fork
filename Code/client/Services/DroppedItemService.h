#pragma once

#include <Structs/DroppedItemData.h>

struct World;
struct TransportService;
struct TESObjectREFR;

struct UpdateEvent;
struct DisconnectedEvent;
struct DropItemEvent;
struct ReferencePickUpEvent;
struct DropItemResponse;
struct NotifyDroppedItemsSpawn;
struct NotifyDroppedItemMove;
struct NotifyDroppedItemsRemove;

/**
 * @brief Syncs dropped items: the dropper simulates and streams the transform, other clients follow with a keyframed copy.
 * The server decides which copies each client holds, so none is left untracked; the first pickup deletes the rest.
 */
struct DroppedItemService
{
    DroppedItemService(World& aWorld, entt::dispatcher& aDispatcher, TransportService& aTransport) noexcept;
    ~DroppedItemService() noexcept = default;

    TP_NOCOPYMOVE(DroppedItemService);

protected:
    void OnUpdate(const UpdateEvent& acEvent) noexcept;
    void OnDisconnected(const DisconnectedEvent&) noexcept;
    void OnDropItem(const DropItemEvent& acEvent) noexcept;
    void OnReferencePickUp(const ReferencePickUpEvent& acEvent) noexcept;
    void OnDropItemResponse(const DropItemResponse& acMessage) noexcept;
    void OnNotifyDroppedItemsSpawn(const NotifyDroppedItemsSpawn& acMessage) noexcept;
    void OnNotifyDroppedItemMove(const NotifyDroppedItemMove& acMessage) noexcept;
    void OnNotifyDroppedItemsRemove(const NotifyDroppedItemsRemove& acMessage) noexcept;

private:
    struct TrackedItem
    {
        uint32_t FormId{};
        // Checked before touching the reference, in case the temporary form id was reused.
        uint32_t BaseFormId{};
        // Zero until the server answers the drop.
        uint32_t ServerId{};
        bool IsSimulatedLocally{};
        bool IsAtRest{};

        // Simulating client
        bool IsPickedUpBeforeRegistration{};
        double SimulationTime{};
        double RestTime{};
        double TimeSinceSend{};
        DroppedItemTransform LastTransform{};
        DroppedItemTransform LastSentTransform{};

        // Following client
        bool IsKeyframed{};
        bool IsSettling{};
        double TimeSinceUpdate{};
        DroppedItemTransform TargetTransform{};
    };

    enum class SpawnResult
    {
        Spawned,
        // The engine returned no handle. That does not prove nothing was placed (the engine can place a reference and
        // still hand back 0 when no handle slot is free), so this is terminal: never create again for this item.
        NoHandle,
        // The engine created a reference but its handle did not resolve yet. Never create another one for this item:
        // only try to resolve that handle again.
        Unresolved,
        // Retrying cannot help: the base form, cell or worldspace does not exist here.
        Permanent,
    };

    // What earlier attempts for one remote drop produced, kept across retries.
    struct SpawnState
    {
        // Resolved once, so a crafted potion is not recreated on every attempt.
        uint32_t BaseFormId{};
        // Handle of a reference the engine already created for this drop; 0 if none.
        uint32_t RefHandle{};
    };

    // A remote drop whose copy is not in the world yet. Keyed by server id and bounded.
    struct PendingSpawn
    {
        // Latest payload: a repeated spawn notification or a move replaces it.
        DroppedItemData Data{};
        SpawnState State{};
        uint32_t Attempts{};
        double TimeUntilRetry{};
    };

    void UpdateSimulatedItem(TrackedItem& aItem, double aDelta) noexcept;
    void UpdateFollowingItem(TrackedItem& aItem, double aDelta) noexcept;
    void SendMove(TrackedItem& aItem) noexcept;
    void SendPickUp(const TrackedItem& acItem) const noexcept;
    static void EnsureKeyframed(TrackedItem& aItem, TESObjectREFR* apReference) noexcept;
    void FinishFollowing(TrackedItem& aItem) noexcept;
    TESObjectREFR* SpawnItem(const DroppedItemData& acData, SpawnState& aState, SpawnResult& aResult) const noexcept;
    void TrackSpawned(const DroppedItemData& acData, TESObjectREFR* apReference) noexcept;
    void QueueRetry(const DroppedItemData& acData, const SpawnState& acState) noexcept;
    void UpdatePendingSpawns(double aDelta) noexcept;
    PendingSpawn* FindPendingSpawn(uint32_t aServerId) noexcept;
    void ErasePendingSpawn(uint32_t aServerId) noexcept;
    void DiscardPendingSpawn(uint32_t aServerId) noexcept;
    void UpdateOrphanedHandles(double aDelta) noexcept;
    TESObjectREFR* GetReference(const TrackedItem& acItem) const noexcept;
    void DeleteReference(const TrackedItem& acItem) const noexcept;
    TrackedItem* FindByFormId(uint32_t aFormId) noexcept;
    TrackedItem* FindByServerId(uint32_t aServerId) noexcept;
    void Erase(const TrackedItem& acItem) noexcept;

    World& m_world;
    TransportService& m_transport;

    Vector<TrackedItem> m_items{};
    Vector<PendingSpawn> m_pendingSpawns{};

    // Handles of references created for drops that are no longer wanted (removed, given up, disconnected) but did not
    // resolve when they were dropped. Cleanup only: each is looked up again for a while and deleted if it resolves to
    // a reference of the same base. Nothing is ever spawned from here.
    struct OrphanedHandle
    {
        uint32_t Handle{};
        uint32_t BaseFormId{};
        uint32_t ServerId{};
        uint32_t Attempts{};
    };
    Vector<OrphanedHandle> m_orphanedHandles{};
    // Drops whose creation returned no handle this session. A reference may still have been placed, so a later spawn
    // notification for them (e.g. after leaving and re-entering range) does not create again.
    Set<uint32_t> m_noHandleServerIds{};
    double m_timeUntilOrphanCheck{};

    entt::scoped_connection m_updateConnection;
    entt::scoped_connection m_disconnectedConnection;
    entt::scoped_connection m_dropItemConnection;
    entt::scoped_connection m_referencePickUpConnection;
    entt::scoped_connection m_dropItemResponseConnection;
    entt::scoped_connection m_droppedItemsSpawnConnection;
    entt::scoped_connection m_droppedItemMoveConnection;
    entt::scoped_connection m_droppedItemsRemoveConnection;
};
