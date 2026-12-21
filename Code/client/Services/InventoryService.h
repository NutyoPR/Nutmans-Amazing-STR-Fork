#pragma once

struct World;
struct TransportService;

struct UpdateEvent;
struct NotifyObjectInventoryChanges;
struct NotifyInventoryChanges;
struct InventoryChangeEvent;
struct EquipmentChangeEvent;
struct OutfitChangeEvent;
struct NotifyEquipmentChanges;
struct NotifyInventorySnapshot;
struct Inventory;
struct Actor;

/**
 * @brief Manages inventories of actors and containers.
 *
 * The initial contents of actor inventories are synced through spawn messages through CharacterService
 * @see CharacterService
 * The initial contents of container inventories are synced through the ObjectService
 * @see ObjectService
 * The InventoryService manages any changes to both the current equipment of actors,
 * and the contents of both actor and object inventories.
 */
struct InventoryService
{
    InventoryService(World& aWorld, entt::dispatcher& aDispatcher, TransportService& aTransport) noexcept;
    ~InventoryService() noexcept = default;

    TP_NOCOPYMOVE(InventoryService);

    /**
     * @brief Check weapon state.
     * @see RunWeaponStateUpdates
     */
    void OnUpdate(const UpdateEvent& acUpdateEvent) noexcept;
    /**
     * @brief Sends out inventory changes made by the local client.
     */
    void OnInventoryChangeEvent(const InventoryChangeEvent& acEvent) noexcept;
    /**
     * @brief Sends out equipment changes made by the local client.
     */
    void OnEquipmentChangeEvent(const EquipmentChangeEvent& acEvent) noexcept;
    /**
     * @brief Notes an actor whose outfit changed, see RunOutfitSnapshots.
     */
    void OnOutfitChangeEvent(const OutfitChangeEvent& acEvent) noexcept;

    /**
     * @brief Applies inventory changes sent by the server.
     */
    void OnNotifyInventoryChanges(const NotifyInventoryChanges& acMessage) noexcept;
    /**
     * @brief Applies equipment changes sent by the server.
     */
    void OnNotifyEquipmentChanges(const NotifyEquipmentChanges& acMessage) noexcept;
    /**
     * @brief Applies an owner's full inventory to a remote actor.
     */
    void OnNotifyInventorySnapshot(const NotifyInventorySnapshot& acMessage) noexcept;

    /**
     * @brief Applies a full inventory from the server to a remote actor, or to its pending spawn if its 3D isn't loaded yet.
     */
    static void ApplyRemoteInventory(World& aWorld, entt::entity aEntity, const Inventory& acInventory) noexcept;
    /**
     * @brief Applies an equipment change relayed from an actor's owner.
     */
    static void ApplyEquipmentChange(Actor* apActor, const NotifyEquipmentChanges& acMessage) noexcept;

private:
    /**
     * Checks whether local actors their weapon draw states have changed,
     * and if so, send the new states to the server.
     */
    void RunWeaponStateUpdates() noexcept;
    /**
     * @brief Sends the whole inventory of actors whose outfit changed, once the new outfit is worn, if this client owns
     * them by then.
     */
    void RunOutfitSnapshots(double aDelta) noexcept;

    // Actors whose outfit a script changed. By form ID: a cell load can replace the actor's entity, or move its
    // ownership, in the moment the script runs.
    struct PendingOutfitSnapshot
    {
        uint32_t FormId;
        double Age;
        // Sent once; the armor it said was worn, checked again a moment later.
        bool Sent = false;
        String SentWorn{};
    };
    Vector<PendingOutfitSnapshot> m_pendingOutfitSnapshots;

    World& m_world;
    entt::dispatcher& m_dispatcher;
    TransportService& m_transport;

    entt::scoped_connection m_updateConnection;
    entt::scoped_connection m_inventoryConnection;
    entt::scoped_connection m_equipmentConnection;
    entt::scoped_connection m_outfitConnection;
    entt::scoped_connection m_inventoryChangeConnection;
    entt::scoped_connection m_equipmentChangeConnection;
    entt::scoped_connection m_inventorySnapshotConnection;
};
