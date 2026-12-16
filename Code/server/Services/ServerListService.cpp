#include <Events/PlayerJoinEvent.h>
#include <Events/PlayerLeaveEvent.h>
#include <Events/UpdateEvent.h>
#include <GameServer.h>
#include <Services/ServerListService.h>

#include <console/Setting.h>

#define CPPHTTPLIB_OPENSSL_SUPPORT
#include <httplib.h>

extern Console::Setting<uint32_t> uMaxPlayerCount;

static constexpr char kMasterServerEndpoint[] =
    //"http://127.0.0.1:8000";
    "https://skyrim-reborn-list.skyrim-together.com";

ServerListService::ServerListService(World& aWorld, entt::dispatcher& aDispatcher) noexcept
    : m_world(aWorld)
    , m_updateConnection(aDispatcher.sink<UpdateEvent>().connect<&ServerListService::OnUpdate>(this))
    , m_nextAnnounce(std::chrono::seconds(0))
{
    if (!GameServer::Get()->IsPublicServer())
        spdlog::warn("bAnnounceServer is set to false. The server will not show up as a public server. "
                     "If you are just playing with friends, this is probably what you want.");
}

ServerListService::~ServerListService() noexcept
{
    // The worker only touches its own copy and the atomics, the client's timeouts bound this wait.
    if (m_worker.joinable())
        m_worker.join();
}

void ServerListService::OnUpdate(const UpdateEvent& acEvent) noexcept
{
    CollectAnnouncement();

    if (m_nextAnnounce < std::chrono::steady_clock::now())
    {
        Announce();

        m_nextAnnounce = (std::chrono::steady_clock::now() + std::chrono::minutes(1));
    }
}

void ServerListService::OnPlayerJoin(const PlayerJoinEvent& acEvent) noexcept
{
    Announce();

    m_nextAnnounce = (std::chrono::steady_clock::now() + std::chrono::minutes(1));
}

void ServerListService::OnPlayerLeave(const PlayerLeaveEvent& acEvent) noexcept
{
    Announce();

    m_nextAnnounce = (std::chrono::steady_clock::now() + std::chrono::minutes(1));
}

void ServerListService::CollectAnnouncement() noexcept
{
    if (!m_worker.joinable() || !m_workerDone.load(std::memory_order_acquire))
        return;

    m_worker.join();

    // If we send a 403 it means we banned this server
    if (m_lastStatus.load(std::memory_order_relaxed) == 403)
    {
        GameServer::Get()->Kill();
        return;
    }

    if (m_announceQueued)
    {
        m_announceQueued = false;
        Announce();
    }
}

void ServerListService::Announce() noexcept
{
    CollectAnnouncement();
    if (m_worker.joinable())
    {
        // Still sending the previous one, send fresh values once it's done.
        m_announceQueued = true;
        return;
    }

    auto* pServer = GameServer::Get();
    const auto& cInfo = pServer->GetInfo();

    Announcement announcement{};
    announcement.Name = std::string(cInfo.name.c_str(), cInfo.name.size());
    announcement.Desc = std::string(cInfo.desc.c_str(), cInfo.desc.size());
    announcement.IconUrl = std::string(cInfo.icon_url.c_str(), cInfo.icon_url.size());
    announcement.Tags = std::string(cInfo.tagList.c_str(), cInfo.tagList.size());
    announcement.Port = pServer->GetPort();
    announcement.Tick = cInfo.tick_rate;
    announcement.PlayerCount = static_cast<uint16_t>(m_world.GetPlayerManager().Count());
    announcement.MaxPlayerCount = uMaxPlayerCount.value_as<uint16_t>();
    announcement.IsPublic = pServer->IsPublicServer();
    announcement.HasPassword = pServer->IsPasswordProtected();
    // Built from the current values each time, so turning a setting off clears its flag.
    announcement.Flags = (announcement.IsPublic ? kIsPublic : 0) | (announcement.HasPassword ? kHasPassword : 0);

    m_workerDone.store(false, std::memory_order_relaxed);
    // std::thread throws std::system_error when it cannot start one; skip this announcement rather than terminate.
    try
    {
        m_worker = std::thread(
            [this, announcement = std::move(announcement)]()
            {
                m_lastStatus.store(PostAnnouncement(announcement), std::memory_order_relaxed);
                m_workerDone.store(true, std::memory_order_release);
            });
    }
    catch (const std::exception& acException)
    {
        m_workerDone.store(true, std::memory_order_relaxed);
        spdlog::error("Could not start the server list announcement: {}", acException.what());
    }
}

int ServerListService::PostAnnouncement(const Announcement& acAnnouncement) noexcept
{
    const std::string kVersion{BUILD_COMMIT};
    const httplib::Params params{
        {"name", acAnnouncement.Name},
        {"desc", acAnnouncement.Desc},
        {"icon_url", acAnnouncement.IconUrl},
        {"version", kVersion},
        {"port", std::to_string(acAnnouncement.Port)},
        {"tick", std::to_string(acAnnouncement.Tick)},
        {"player_count", std::to_string(acAnnouncement.PlayerCount)},
        {"max_player_count", std::to_string(acAnnouncement.MaxPlayerCount)},
        {"tags", acAnnouncement.Tags},
        {"public", acAnnouncement.IsPublic ? "true" : "false"},
        {"pass", acAnnouncement.HasPassword ? "true" : "false"},
        {"flags", std::to_string(acAnnouncement.Flags)},
    };

    httplib::Client client(kMasterServerEndpoint);
    // The list records the address the announce came from, so stick to IPv4 or dual-stack hosts get listed
    // under an IPv6 address most players can't reach.
    client.set_address_family(AF_INET);
    client.enable_server_certificate_verification(false);
    // These bound how long shutdown can wait for an announcement in flight.
    client.set_connection_timeout(std::chrono::seconds(10));
    client.set_write_timeout(std::chrono::seconds(10));
    client.set_read_timeout(std::chrono::milliseconds(30000));
    const auto response = client.Post("/announce", params);

    if (!response)
    {
        spdlog::error("Server could not reach the server list! {}", to_string(response.error()));
        return 0;
    }

    if (response->status != 200 && response->status != 403)
        spdlog::error("Server list error! {}", response->body);

    return response->status;
}
