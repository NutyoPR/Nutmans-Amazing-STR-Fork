#pragma once

#include <Services/RunnerService.h>
#include <Services/TransportService.h>
#include <Services/PartyService.h>
#include <Services/TradeService.h>
#include <Services/CharacterService.h>
#include <Services/OverlayService.h>
#include <Services/CharacterService.h>
#include <Services/MagicService.h>
#include <Services/DebugService.h>
#include <Services/DialogueService.h>
#include <Services/PartyDialogueService.h>

#include <Systems/ModSystem.h>

#include <Structs/ServerSettings.h>
#include <atomic>

struct World : entt::registry
{
    World();
    ~World();

    void Update() noexcept;

    RunnerService& GetRunner() noexcept;
    TransportService& GetTransport() noexcept;
    ModSystem& GetModSystem() noexcept;

    PartyService& GetPartyService() noexcept { return ctx().at<PartyService>(); }
    const PartyService& GetPartyService() const noexcept { return ctx().at<const PartyService>(); }
    CharacterService& GetCharacterService() noexcept { return ctx().at<CharacterService>(); }
    const CharacterService& GetCharacterService() const noexcept { return ctx().at<const CharacterService>(); }
    TradeService& GetTradeService() noexcept { return ctx().at<TradeService>(); }
    const TradeService& GetTradeService() const noexcept { return ctx().at<const TradeService>(); }
    OverlayService& GetOverlayService() noexcept { return ctx().at<OverlayService>(); }
    const OverlayService& GetOverlayService() const noexcept { return ctx().at<const OverlayService>(); }
    DebugService& GetDebugService() noexcept { return ctx().at<DebugService>(); }
    const DebugService& GetDebugService() const noexcept { return ctx().at<const DebugService>(); }
    MagicService& GetMagicService() noexcept { return ctx().at<MagicService>(); }
    const MagicService& GetMagicService() const noexcept { return ctx().at<const MagicService>(); }
    DialogueService& GetDialogueService() noexcept { return ctx().at<DialogueService>(); }
    const DialogueService& GetDialogueService() const noexcept { return ctx().at<const DialogueService>(); }
    PartyDialogueService& GetPartyDialogueService() noexcept { return ctx().at<PartyDialogueService>(); }
    const PartyDialogueService& GetPartyDialogueService() const noexcept { return ctx().at<const PartyDialogueService>(); }

    auto& GetDispatcher() noexcept { return m_dispatcher; }

    const ServerSettings& GetServerSettings() const noexcept { return m_serverSettings; }
    void SetServerSettings(ServerSettings aServerSettings) noexcept
    {
        m_serverSettings = aServerSettings;
        m_pvpEnabled.store(aServerSettings.PvpEnabled, std::memory_order_relaxed);
    }

    // Detection workers can run while the main thread replaces the server settings.
    [[nodiscard]] bool IsPvpEnabled() const noexcept { return m_pvpEnabled.load(std::memory_order_relaxed); }

    [[nodiscard]] uint64_t GetTick() const noexcept;

    static void Create() noexcept;
    [[nodiscard]] static World& Get() noexcept;

private:
    entt::dispatcher m_dispatcher;
    RunnerService m_runner;
    TransportService m_transport;
    ModSystem m_modSystem;
    ServerSettings m_serverSettings{};
    std::atomic_bool m_pvpEnabled{false};

    std::chrono::high_resolution_clock::time_point m_lastFrameTime;
};
