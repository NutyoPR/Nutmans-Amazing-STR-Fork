#pragma once

#include <atomic>
#include <thread>

struct World;
struct UpdateEvent;
struct PlayerJoinEvent;
struct PlayerLeaveEvent;

/**
 * @brief Dispatches the current player list to the clients.
 */
struct ServerListService
{
    ServerListService(World& aWorld, entt::dispatcher& aDispatcher) noexcept;
    ~ServerListService() noexcept;

    TP_NOCOPYMOVE(ServerListService);

protected:
    void OnUpdate(const UpdateEvent& acEvent) noexcept;
    void OnPlayerJoin(const PlayerJoinEvent& acEvent) noexcept;
    void OnPlayerLeave(const PlayerLeaveEvent& acEvent) noexcept;

private:
    // What one announcement sends, copied on the server thread so the worker reads no live server state.
    struct Announcement
    {
        std::string Name;
        std::string Desc;
        std::string IconUrl;
        std::string Tags;
        uint16_t Port;
        uint16_t Tick;
        uint16_t PlayerCount;
        uint16_t MaxPlayerCount;
        bool IsPublic;
        bool HasPassword;
        int32 Flags;
    };

    void Announce() noexcept;
    // Joins a finished worker and handles its response on the server thread.
    void CollectAnnouncement() noexcept;

    // Runs on the worker. Returns the HTTP status, or 0 when the list could not be reached.
    static int PostAnnouncement(const Announcement& acAnnouncement) noexcept;

    World& m_world;

    entt::scoped_connection m_updateConnection;
    entt::scoped_connection m_playerJoinConnection;
    entt::scoped_connection m_playerLeaveConnection;
    mutable std::chrono::steady_clock::time_point m_nextAnnounce;

    // At most one announcement in flight. The destructor joins it, the client's timeouts bound the wait.
    std::thread m_worker;
    std::atomic<bool> m_workerDone{true};
    std::atomic<int> m_lastStatus{0};
    // An announcement was asked for while another was in flight, send it when that one ends.
    bool m_announceQueued = false;

    enum
    {
        kHasPassword = 1 << 0,
        kIsPublic = 1 << 1
    };
};
