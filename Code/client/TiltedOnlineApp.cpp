#include <TiltedOnlinePCH.h>

#include <TiltedOnlineApp.h>

#include <DInputHook.hpp>
#include <dinput.h>
#include <WindowsHook.hpp>

#include <World.h>

#include <spdlog/spdlog.h>
#include <spdlog/sinks/rotating_file_sink.h>
#include <spdlog/sinks/stdout_color_sinks.h>

#include <Systems/RenderSystemD3D11.h>

#include <Services/OverlayService.h>
#include <Services/ImguiService.h>
#include <Services/DiscordService.h>

#include <Games/Misc/SubtitleManager.h>

#include <NvidiaUtil.h>

using TiltedPhoques::Debug;

// Skyrim Together Tweaks finds DInputHook::Get() by its first bytes, "48 83 EC 38 B9 68", to rebind the UI keys. The
// B9 is a mov of the TLS offset MSVC uses for thread-safe statics, which moves whenever a thread_local is added, and
// Tweaks then stops the game at boot. This entry point starts with those bytes and jumps to DInputHook::Get(). It's
// data in a code section so the compiler can't change it, and exported so the linker keeps it.
namespace
{
struct DInputHookGetEntry
{
    uint8_t Code[24];
    TiltedPhoques::DInputHook& (*pTarget)() noexcept;
};
static_assert(offsetof(DInputHookGetEntry, pTarget) == 24);
} // namespace

#pragma section(".text$tpentry", read, execute)
extern "C" __declspec(dllexport) __declspec(allocate(".text$tpentry")) constinit const DInputHookGetEntry TiltedPhoques_DInputHook_Get = {
    {
        0x48, 0x83, 0xEC, 0x38,             // sub rsp, 38h
        0xB9, 0x68, 0x00, 0x00, 0x00,       // mov ecx, 68h (only there to match the pattern)
        0x48, 0x83, 0xC4, 0x38,             // add rsp, 38h
        0xFF, 0x25, 0x05, 0x00, 0x00, 0x00, // jmp qword ptr [rip + 5], to pTarget
        0xCC, 0xCC, 0xCC, 0xCC, 0xCC,
    },
    &TiltedPhoques::DInputHook::Get,
};

namespace
{
// Client instances use tp_client.log, tp_client_instance_2.log, tp_client_instance_3.log, etc.
std::shared_ptr<spdlog::sinks::rotating_file_sink_mt> CreateClientLogSink(const std::filesystem::path& acLogPath)
{
    std::string filename = "tp_client.log";
    for (uint32_t instance = 1;; ++instance)
    {
        const auto mutexName = fmt::format("SkyrimTogether.ClientLog.Instance_{}", instance);
        HANDLE pMutex = CreateMutexA(nullptr, FALSE, mutexName.c_str());
        const DWORD error = GetLastError();

        if (!pMutex)
        {
            // Never fall back to a filename that another client may be writing to.
            spdlog::warn("Failed to reserve a client log slot (error {}); using a process-specific log", error);
            filename = fmt::format("tp_client_pid_{}.log", GetCurrentProcessId());
            break;
        }

        if (error == ERROR_ALREADY_EXISTS)
        {
            CloseHandle(pMutex);
            continue;
        }

        // Keep this slot's mutex handle open until process exit, like ArrangeGameWindows.
        if (instance > 1)
            filename = fmt::format("tp_client_instance_{}.log", instance);
        break;
    }
    return std::make_shared<spdlog::sinks::rotating_file_sink_mt>(acLogPath / filename, 1048576 * 10, 5);
}
}

TiltedOnlineApp::TiltedOnlineApp()
{
    // Set console code page to UTF-8 so console known how to interpret string data
    SetConsoleOutputCP(CP_UTF8);

    auto logPath = TiltedPhoques::GetPath() / "logs";

    std::error_code ec;
    create_directory(logPath, ec);

    auto rotatingLogger = CreateClientLogSink(logPath);
    // rotatingLogger->set_level(spdlog::level::debug);
    auto console = std::make_shared<spdlog::sinks::stdout_color_sink_mt>();
    auto logger = std::make_shared<spdlog::logger>("", spdlog::sinks_init_list{console, rotatingLogger});
    logger->set_pattern("%^[%Y-%m-%d %H:%M:%S.%e] [%l] [tid %t] %$ %v");
    spdlog::flush_every(std::chrono::seconds(1));
    set_default_logger(logger);

    // The file goes on from the last launch, so mark where this one starts and which build it is.
    spdlog::info("==== Skyrim Together started, build " BUILD_BRANCH "@" BUILD_COMMIT " ====");
}

TiltedOnlineApp::~TiltedOnlineApp() = default;

void* TiltedOnlineApp::GetMainAddress() const
{
    POINTER_SKYRIMSE(void, winMain, 36544);

    return winMain.GetPtr();
}

bool TiltedOnlineApp::BeginMain()
{
    World::Create();
    World::Get().ctx().at<DiscordService>().Init();
    World::Get().ctx().emplace<RenderSystemD3D11>(World::Get().ctx().at<OverlayService>(), World::Get().ctx().at<ImguiService>());

    // TODO: Figure out a way to un-blacklist NvCamera64.dll (see DllBlocklist.cpp). Then this hack can be removed
    if (IsNvidiaOverlayLoaded())
        ApplyNvidiaFix();

    return true;
}

bool TiltedOnlineApp::EndMain()
{
    UninstallHooks();
    if (m_pDevice)
        m_pDevice->Release();

    return true;
}

void TiltedOnlineApp::Update()
{
    // Reverting a change that used to be here to disable bUseFaceGenPreprocessedHeads==true (which is 
    // the default) handling. Extensive testing over months by multiple parties showed that enabling 
    // the flag introduces no issues WITH PROPERLY GENERATED CHARACTERS (in-game character generation 
    // or showracemenu). The shortcut of  "coc riverwood" from the main menu skips proper character generation.
    // 
    // Plus, having it on  has some benefits like helping with neck seams. Comment to avoid revisiting.
    // 
    // There are still some issues to track down, like hair color and maybe face tint not syncing correctly,
    // but they are unrelated and unchanged by this flag.
    // 
 
    // Make sure the window stays active
    POINTER_SKYRIMSE(uint32_t, bAlwaysActive, 380768);

    *bAlwaysActive = 1;

    // SKSE has sent kPostLoad by the first frame, so plugins have installed their hooks.
    SubtitleManager::InstallHooks();

    World::Get().Update();
}

bool TiltedOnlineApp::Attach()
{
    TiltedPhoques::Debug::OnAttach();

    // TiltedPhoques::Nop(0x1405D3FA1, 6);
    return true;
}

bool TiltedOnlineApp::Detach()
{
    TiltedPhoques::Debug::OnDetach();
    return true;
}

void TiltedOnlineApp::InstallHooks2()
{
    TiltedPhoques::Initializer::RunAll();

    TiltedPhoques::DInputHook::Install();
    TiltedPhoques::DInputHook::Get().SetToggleKeys({DIK_F2, DIK_RCONTROL});
}

void TiltedOnlineApp::UninstallHooks()
{
}

void TiltedOnlineApp::ApplyNvidiaFix() noexcept
{
    auto d3dFeatureLevelOut = D3D_FEATURE_LEVEL_11_0;
    HRESULT hr = CreateEarlyDxDevice(&m_pDevice, &d3dFeatureLevelOut);
    if (FAILED(hr))
        spdlog::error("D3D11CreateDevice failed. Detected an NVIDIA GPU, error code={0:x}", hr);

    if (d3dFeatureLevelOut < D3D_FEATURE_LEVEL_11_0)
        spdlog::warn("Unexpected D3D11 feature level detected (< 11.0), may cause issues");
}
