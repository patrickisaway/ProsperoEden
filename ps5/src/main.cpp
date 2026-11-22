// PS5 Lichii - the console's frontend: klog, ProsperoEden's menu, the game, the shell's exit.
//
// The menu (ps5/menu, from ProsperoEden: Library, Settings, Patches) chooses a game; the game runs with the
// command-line frontend's boot (src/lichii_cmd/lichii.cpp) on the console's VK_KHR_display plane
// (WindowSystemType::PS5, vulkan_surface.cpp), and the menu comes back when it exits or on touchpad + L1.
// /data/lichii-new/launch.txt (a game's path) skips the menu once; /data/lichii-new/quit.txt ends the title through
// the emulator's own shutdown, from the game or the menu.
//
// SPDX-License-Identifier: GPL-3.0-or-later

#include <atomic>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <string>
#include <thread>

#include <unistd.h>

#include "common/host_memory.h"
#include "common/logging.h"
#include "common/settings.h"
#include "core/core.h"
#include "core/perf_stats.h"
#include "core/cpu_manager.h"
#include "core/file_sys/registered_cache.h"
#include "core/file_sys/vfs/vfs_real.h"
#include "core/frontend/emu_window.h"
#include "video_core/renderer_vulkan/present/perf_overlay.h"
#include "core/frontend/graphics_context.h"
#include "core/hle/service/acc/profile_manager.h"
#include "core/hle/service/am/applet_manager.h"
#include "core/hle/service/filesystem/filesystem.h"
#include "core/loader/loader.h"
#include "input_common/main.h"
#include "network/network.h"
#include "video_core/gpu.h"
#include "video_core/gpu_trace/replay.h"
#include "video_core/rasterizer_interface.h"
#include "video_core/renderer_base.h"
#include "video_core/renderer_vulkan/renderer_vulkan.h"

#include <ps5platform/klog.h>
#include <ps5platform/exec.h>
#include <ps5platform/heap.h>
#include <ps5platform/shm.h>

#include "audio_core/sink/sink_details.h"
#include "devices.h"
#include "frontend.h"
#include "lichii_menu.h"
#include "metadata_bridge.h"
#include "ps5_config.h"
#include "storage_paths.h"
#include "assets_dir.h"
#include "common/fs/path_util.h"
#include "hid_core/frontend/emulated_controller.h"
#include "hid_core/hid_core.h"
#include "platform.h"

extern "C" void radv_ps5_winsys_heap_usage(uint64_t* pool_bytes, uint64_t* available_bytes, uint64_t* driver_bytes);
extern "C" int32_t sceKernelAvailableDirectMemorySize(int64_t search_start, int64_t search_end, size_t alignment,
                                                     int64_t* start, size_t* size);
extern "C" int64_t sceKernelGetDirectMemorySize();
extern "C" int32_t sceKernelConfiguredFlexibleMemorySize(uint64_t* size);
extern "C" int32_t sceKernelAvailableFlexibleMemorySize(size_t* size);
extern "C" int32_t sceKernelAllocateDirectMemory(int64_t search_start, int64_t search_end, size_t length,
                                                 size_t alignment, int type, int64_t* start);
extern "C" int32_t sceKernelReleaseDirectMemory(int64_t start, size_t length);

struct SceKernelVirtualQueryInfo {
    void* start;
    void* end;
    int64_t offset;
    int32_t protection;
    int32_t memory_type;
    uint8_t flexible : 1, direct : 1, stack : 1, pooled : 1, committed : 1;
    char name[32];
};
extern "C" int32_t sceKernelVirtualQuery(const void* address, int flags, SceKernelVirtualQueryInfo* info, size_t size);

void HeapProfileStart();
void HeapProfileLog();

struct SceKernelDirectMemoryQueryInfo {
    int64_t start;
    int64_t end;
    int32_t memory_type;
};
extern "C" int32_t sceKernelDirectMemoryQuery(int64_t offset, int32_t flags, void* info, size_t size);

// (diagnostics) The pool's free memory by where it lies: the GPU driver takes it in 2 MiB pieces at 2 MiB
// boundaries (or one block of what it asks for), so free memory in smaller holes is of no use to it.
static void LogDirectMemoryHoles() {
    const int64_t pool = sceKernelGetDirectMemorySize();
    uint64_t free_bytes = 0, large_bytes = 0, holes = 0, largest = 0, allocations = 0;
    const auto hole = [&](int64_t begin, int64_t end) {
        if (end <= begin) {
            return;
        }
        const uint64_t bytes = static_cast<uint64_t>(end - begin);
        free_bytes += bytes;
        ++holes;
        largest = std::max(largest, bytes);
        const int64_t low = (begin + 0x1fffff) & ~int64_t{0x1fffff}, high = end & ~int64_t{0x1fffff};
        if (high > low) {
            large_bytes += static_cast<uint64_t>(high - low);
        }
    };
    int64_t at = 0;
    while (at < pool && allocations < 4'000'000) {
        SceKernelDirectMemoryQueryInfo info{};
        if (sceKernelDirectMemoryQuery(at, 1 /* the next allocation */, &info, sizeof(info)) != 0 || info.end <= at) {
            break;
        }
        hole(at, info.start);
        at = info.end;
        ++allocations;
    }
    hole(at, pool);
    LOG_INFO(Frontend,
             "PS5 direct memory: {} MiB free in {} holes, {} MiB of it in 2 MiB pieces (what the GPU can take), "
             "largest {} MiB; {} allocations",
             free_bytes >> 20, holes, large_bytes >> 20, largest >> 20, allocations);
}
void CpuSampleStart();
static bool g_heap_profile = false;

namespace {

// (bring-up diagnostics) Every mapping of the process, summed by name and by 4 GiB of address space, direct and
// flexible apart: where the console's memory is.
void LogMappings() {
    std::map<std::string, std::pair<uint64_t, uint64_t>> by_name; // direct, flexible
    std::map<uint64_t, std::pair<uint64_t, uint64_t>> by_area;
    uint64_t direct = 0, flexible = 0, other = 0;
    const void* at = nullptr;
    for (int count = 0; count < 2'000'000; ++count) {
        SceKernelVirtualQueryInfo info{};
        if (sceKernelVirtualQuery(at, 1 /* the next mapping */, &info, sizeof(info)) != 0) {
            break;
        }
        const uint64_t begin = reinterpret_cast<uintptr_t>(info.start), end = reinterpret_cast<uintptr_t>(info.end);
        if (end <= begin) {
            break;
        }
        const uint64_t bytes = end - begin;
        std::string name(info.name, strnlen(info.name, sizeof(info.name)));
        if (name.empty()) {
            name = "(unnamed)";
        }
        if (info.direct) {
            direct += bytes;
            by_name[name].first += bytes;
            by_area[begin >> 32].first += bytes;
        } else if (info.flexible) {
            flexible += bytes;
            by_name[name].second += bytes;
            by_area[begin >> 32].second += bytes;
        } else {
            other += bytes;
        }
        at = info.end;
    }
    LOG_INFO(Frontend, "PS5 mappings: direct {} MiB, flexible {} MiB, other {} MiB", direct >> 20, flexible >> 20,
             other >> 20);
    std::vector<std::pair<uint64_t, std::string>> names;
    for (const auto& [name, sizes] : by_name) {
        names.emplace_back(sizes.first + sizes.second, name);
    }
    std::sort(names.rbegin(), names.rend());
    for (size_t i = 0; i < std::min<size_t>(names.size(), 16); ++i) {
        const auto& sizes = by_name[names[i].second];
        LOG_INFO(Frontend, "PS5 mappings: name '{}': direct {} MiB, flexible {} MiB", names[i].second,
                 sizes.first >> 20, sizes.second >> 20);
    }
    for (const auto& [area, sizes] : by_area) {
        if ((sizes.first + sizes.second) >= (uint64_t{32} << 20)) {
            LOG_INFO(Frontend, "PS5 mappings: area {:#x}_0000_0000: direct {} MiB, flexible {} MiB", area,
                     sizes.first >> 20, sizes.second >> 20);
        }
    }
}

// Beside the earlier PS5_Lichii (PPSA99009 and /data/lichii), whose data this build leaves alone: its own folder,
// and the game file where that one keeps it, read only.
constexpr const char* kRoot = "/data/lichii-new";

class NoContext final : public Core::Frontend::GraphicsContext {};

// The console's display: no window system, one plane surface made by the Vulkan renderer itself.
class EmuWindowPS5 final : public Core::Frontend::EmuWindow {
public:
    EmuWindowPS5() {
        window_info.type = Core::Frontend::WindowSystemType::PS5;
        window_info.render_surface_scale = 1.0f;
        UpdateCurrentFramebufferLayout(1920, 1080);
    }
    std::unique_ptr<Core::Frontend::GraphicsContext> CreateSharedContext() const override {
        return std::make_unique<NoContext>();
    }
    bool IsShown() const override {
        return true;
    }
    // The performance overlay's figures (the perf_overlay setting), measured where the frame is composed: on the
    // GPU thread, once a game frame.
    void OnFrameDisplayed() override {
        const double now =
            std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
        clock.Present(now);
        if (system != nullptr && now - speed_time >= 1.0) {
            speed = system->GetAndResetPerfStats().emulation_speed * 100.0;
            // (frame generation's count only grows: what it added in the last second)
            const u64 made = system->GPU().Renderer().GetFrameGenStatus().generated_frames;
            generated = speed_time > 0 ? static_cast<double>(made - generated_frames) / (now - speed_time) : 0.0;
            generated_frames = made;
            // The pool the title and the GPU share, and the driver's part of what is taken.
            radv_ps5_winsys_heap_usage(&pool, &available, &driver);
            speed_time = now;
        }
        Vulkan::PerfOverlay::Set({
            .fps = clock.fps,
            .shown_fps = clock.fps < 0 ? -1.0 : clock.fps + generated,
            .worst_ms = clock.worst_ms,
            .speed = speed,
            .memory_free = available,
            .memory_total = pool,
            .graphics = driver,
        });
    }
    void SetSystem(Core::System* system_) {
        system = system_;
    }

private:
    Core::System* system{};
    Vulkan::PerfOverlay::Clock clock;
    double speed{100}, speed_time{}, generated{};
    u64 generated_frames{};
    uint64_t pool{}, available{}, driver{};
};

bool Exists(const std::string& path) {
    std::error_code error;
    return std::filesystem::exists(path, error);
}

// The first line of /data/lichii-new/launch.txt: a game to start without the menu (unattended runs).
std::string LaunchFile() {
    std::ifstream launch(std::string{kRoot} + "/launch.txt");
    std::string line;
    if (launch && std::getline(launch, line) && !line.empty()) {
        return line;
    }
    return {};
}

// Once per process: Lichii's folders, its log.
void Setup() {
    // Lichii's folders under kRoot: the title cannot write /app0, and has no home directory.
    setenv("HOME", kRoot, 1);
    setenv("XDG_DATA_HOME", (std::string{kRoot} + "/data").c_str(), 1);
    setenv("XDG_CONFIG_HOME", (std::string{kRoot} + "/config").c_str(), 1);
    setenv("XDG_CACHE_HOME", (std::string{kRoot} + "/cache").c_str(), 1);
    setenv("MESA_SHADER_CACHE_DIR", (std::string{kRoot} + "/cache/mesa").c_str(), 1);
    // (The texture cache's collector thresholds are Lichii's own again. They were lowered to 1 and 2 GiB while an
    // area load ran the pool dry; with the pool's free memory counted in full and the texture store, the field at
    // those limits threw out and reloaded its textures in a loop: 7 GiB uploaded in three minutes, 15 fps.)
    // (experiments) debug-env.txt: "NAME=value" lines, set before anything reads them (Lichii's profilers and knobs).
    {
        std::ifstream variables(std::string{kRoot} + "/debug-env.txt");
        for (std::string line; std::getline(variables, line);) {
            if (const size_t equals = line.find('='); equals != std::string::npos && equals > 0) {
                setenv(line.substr(0, equals).c_str(), line.substr(equals + 1).c_str(), 1);
            }
        }
    }
    std::error_code error;
    std::filesystem::create_directories(std::string{kRoot} + "/cache/mesa", error);
    std::filesystem::create_directories(std::string{kRoot} + "/config/lichii/custom", error); // (Lichii's config.ini)

    // Lichii's console log writes the stream stdout: pointed at stderr's, which the platform layer sends to klog
    // (dup2 is refused on the console, so the stream moves, as ps5_klog_capture_stderr moves stderr's).
    stdout = stderr;
    Common::Log::Initialize();
    Common::Log::SetColorConsoleBackendEnabled(true);
    Common::Log::Start();

    // (diagnostics) heap-profile.txt: the title heap by caller, logged every 100 s (heap_profile.cpp).
    CpuSampleStart(); // (diagnostics) EDEN_PS5_CPU_SAMPLE, cpu_sample.cpp
    g_heap_profile = Exists(std::string{kRoot} + "/heap-profile.txt");
    if (g_heap_profile) {
        HeapProfileStart();
    }
    if (Exists(std::string{kRoot} + "/probe-dmem.txt")) {
        // (bring-up probe: how many 64 KiB units the console lets a title back in one reserved range, as the guest
        // memory is backed; each is its own allocation and mapping. All released again.)
        constexpr size_t kRange = size_t{13} << 30;
        void* range = nullptr;
        if (ps5_vrange_reserve(kRange, reinterpret_cast<void*>(0x20'0000'0000), 0x10000, &range) == 0) {
            size_t units = 0;
            int result = 0;
            for (; units < kRange / 0x10000; ++units) {
                result = ps5_vrange_commit(static_cast<u8*>(range) + units * 0x10000, 0x10000,
                                           PS5_SHM_READ | PS5_SHM_WRITE);
                if (result != 0) {
                    break;
                }
            }
            int64_t at = 0;
            size_t largest = 0;
            sceKernelAvailableDirectMemorySize(0, sceKernelGetDirectMemorySize(), 0x10000, &at, &largest);
            say("probe-dmem: %zu units backed (%zu MiB), then %#x; largest free block %zu MiB", units, units / 16,
                static_cast<unsigned>(result), largest >> 20);
            ps5_vrange_release(range, kRange);
        } else {
            say("probe-dmem: no range");
        }
    }
    Eden::FilesystemAccessStatus() = 0; // (this title reads and writes /data)
    // Lichii's settings: <config>/config.ini, written with its defaults the first time.
    Ps5Config config;
}

// Lichii's settings for this game, as the desktop frontend applies them: config.ini (loaded at start, and what the
// menu's Settings change), then the game's own custom/<title ID>.ini over it when there is one.
// (experiments: settings-override.txt's "setting=value" lines, by the settings' config names, over the config)
void ApplySettingOverrides() {
    std::ifstream overrides(std::string{kRoot} + "/settings-override.txt");
    for (std::string line; std::getline(overrides, line);) {
        const auto equals = line.find('=');
        if (equals == std::string::npos) {
            continue;
        }
        const auto found = Settings::values.linkage.by_key.find(line.substr(0, equals));
        if (found != Settings::values.linkage.by_key.end()) {
            found->second->LoadString(line.substr(equals + 1));
            say("setting %s = %s", found->first.c_str(), found->second->ToString().c_str());
        }
    }
}

void LoadGameSettings(const std::string& game) {
    Common::FS::SetEdenPath(Common::FS::EdenPath::KeysDir, Eden::AssetsPath("keys"));
    const uint64_t title_id = eden_game_title_id(game.c_str());
    if (title_id != 0) {
        Ps5Config game_config{title_id};
        // (experiments: add-ons named in disable-addons.txt are off for this game, as Lichii's Add-Ons page sets them)
        std::ifstream names(std::string{kRoot} + "/disable-addons.txt");
        for (std::string name; std::getline(names, name);) {
            if (!name.empty()) {
                Settings::values.disabled_addons[title_id].push_back(name);
                say("add-on off: %s", name.c_str());
            }
        }
    }
    ApplySettingOverrides();
    say("launch: %s (title %016llx), %s", game.c_str(), static_cast<unsigned long long>(title_id),
        Settings::IsDockedMode() ? "docked" : "handheld");
}

enum class Ended { Menu, Quit };

// One game, until it exits (the menu comes back), touchpad + L1 (the menu) or quit.txt (the title ends).
Ended Play(const std::string& game) {
    std::error_code error;
    say("game: %s (%s)", game.c_str(), Exists(game) ? "found" : "missing");
    if (!Exists(game)) {
        throw std::runtime_error("the game file is missing: " + game);
    }
    LoadGameSettings(game);
    // MihawkGen's network is the title's own file (Vulkan::MihawkGenChain reads the name here).
    setenv("LICHII_MIHAWKGEN_WEIGHTS", Eden::AppFile("mihawkgen/network.fgw").c_str(), 1);

    Settings::values.renderer_backend.SetValue(Settings::RendererBackend::Vulkan);
    // Sound through the console's AudioOut (ps5/menu/audio.cpp), whatever sink config.ini names.
    AudioCore::Sink::Ps5SinkFactory = []() -> std::unique_ptr<AudioCore::Sink::Sink> {
        return std::make_unique<Eden::AudioSink>();
    };

    const bool network = Network::Init();
    auto system = std::make_unique<Core::System>();
    InputCommon::InputSubsystem input;
    input.Initialize();
    // DualSense controllers as Pro Controllers (ProsperoEden's pad driver, ps5/menu/pad.cpp): player 1 is the user
    // who launched the title, other signed-in users' controllers become players 2-4 as they appear.
    Eden::Pad pad{*input.GetVirtualGamepad()};
    if (!pad.Open()) {
        say("no controller (the pad could not be opened)");
    }
    {
        const unsigned connected = pad.ConnectedPlayers();
        (void)pad.TakeConnectionChanges();
        for (std::size_t index = 0; index < Eden::Pad::kMaxPlayers; ++index) {
            auto& player = Settings::values.players.GetValue()[index];
            player.connected = index == 0 || (connected & (1u << index)) != 0;
            player.controller_type = Settings::ControllerType::ProController;
        }
    }
    system->Initialize();
    system->ApplySettings();
    EmuWindowPS5 window;
    window.SetSystem(system.get());

    system->SetContentProvider(std::make_unique<FileSys::ContentProviderUnion>());
    static FileSys::ManualContentProvider manual_provider;
    system->RegisterContentProvider(FileSys::ContentProviderUnionSlot::FrontendManual, &manual_provider);
    system->SetFilesystem(std::make_shared<FileSys::RealVfsFilesystem>());
    system->GetFileSystemController().CreateFactories(*system->GetFilesystem());
    system->GetUserChannel().clear();
    system->GetProfileManager().ResetUserSaveFile();

    Service::AM::FrontendAppletParameters parameters{.applet_id = Service::AM::AppletId::Application};
    Core::SystemResultStatus result;
    try {
        result = system->Load(window, game, parameters);
    } catch (const std::exception& exception) {
        // (straight to klog: what goes through stderr's pipe can be lost if unwinding crashes)
        const std::string line = std::string{"[Lichii] load threw: "} + exception.what() + "\n";
        sceKernelDebugOutText(0, line.c_str());
        throw;
    }
    say("load: %u", static_cast<unsigned>(result));
    if (result != Core::SystemResultStatus::Success) {
        LOG_CRITICAL(Frontend, "Loading {} failed: {}", game, static_cast<unsigned>(result));
        system.reset();
        pad.Close();
        input.Shutdown();
        if (network) {
            Network::Shutdown();
        }
        throw std::runtime_error("Lichii could not load it (error " + std::to_string(static_cast<unsigned>(result)) + ")");
    }

    // The loading screen until the game's first frame: the game's cover and name, and the shader cache's progress
    // (Lichii's own load stages), drawn ten times a second and shown by the renderer, which owns the display now.
    struct Progress {
        std::atomic<int> stage{-1};
        std::atomic<size_t> value{0}, total{0};
        std::atomic_bool done{false};
    } progress;
    auto& renderer = static_cast<Vulkan::RendererVulkan&>(system->Renderer()); // (the only backend built)
    std::string title, cover;
    LichiiGameCard(game, title, cover);
    std::thread loading_screen;
    if (LoadingScreenBegin(title, cover)) {
        loading_screen = std::thread([&progress, &renderer] {
            while (!progress.done) {
                const size_t value = progress.value, total = progress.total;
                std::string status = "Starting";
                switch (static_cast<VideoCore::LoadCallbackStage>(progress.stage.load())) {
                case VideoCore::LoadCallbackStage::Prepare: status = "Preparing the shader cache"; break;
                case VideoCore::LoadCallbackStage::Build: status = "Loading shaders"; break;
                case VideoCore::LoadCallbackStage::Warm: status = "Building shaders"; break;
                case VideoCore::LoadCallbackStage::Complete: status = "Starting the game"; break;
                default: break;
                }
                const bool counting = progress.stage >= 0 && total > 0;
                const auto picture = LoadingScreenDraw(
                    status, counting ? float(value) / float(total) : 0.0f,
                    counting ? std::to_string(value) + " / " + std::to_string(total) : std::string{});
                if (!picture.empty()) {
                    renderer.PresentImage(picture, 1920, 1080);
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(100));
            }
        });
    }
    system->GPU().Start();
    system->GetCpuManager().OnGpuReady();
    if (Settings::values.use_disk_shader_cache.GetValue()) {
        system->Renderer().ReadRasterizer()->LoadDiskResources(
            system->GetApplicationProcessProgramID(), std::stop_token{},
            [&progress](VideoCore::LoadCallbackStage stage, size_t value, size_t total) {
                progress.stage = static_cast<int>(stage);
                progress.value = value;
                progress.total = total;
            });
    }
    progress.done = true;
    if (loading_screen.joinable()) {
        loading_screen.join(); // (before the game runs: its own frames replace the last loading frame)
    }
    LoadingScreenEnd();
    static std::atomic_bool exited{false};
    exited = false; // (a game before this one may have exited)
    system->RegisterExitCallback([] { exited = true; });
    void(system->Run());
    say("running");

    const std::string quit = std::string{kRoot} + "/quit.txt";
    std::filesystem::remove(quit, error);
    // The pad is read every 4 ms; quit.txt is looked for every 100 ms. Touchpad + L1 goes back to the menu.
    const char* reason = "the game exited";
    // game-keys.txt in the data folder: a script of presses over the live pad, for runs with no one at the controller
    // ("A:200 W:6000 LS:0,1:1500 L+R:300" = A for 200 ms, wait 6 s, left stick up for 1.5 s, L and R together for
    // 300 ms), read once and removed.
    using Button = InputCommon::VirtualGamepad::VirtualButton;
    struct Step {
        int button = -1; // a VirtualButton, -1 to wait, -2 for the left stick
        int button2 = -1; // a second VirtualButton held with it ("L+R")
        float x = 0, y = 0;
        int ms = 0;
    };
    std::vector<Step> script;
    {
        const std::string keys = std::string{kRoot} + "/game-keys.txt";
        std::ifstream file(keys);
        static const std::pair<const char*, Button> names[] = {
            {"A", Button::ButtonA}, {"B", Button::ButtonB}, {"X", Button::ButtonX}, {"Y", Button::ButtonY},
            {"L", Button::TriggerL}, {"R", Button::TriggerR}, {"ZL", Button::TriggerZL}, {"ZR", Button::TriggerZR},
            {"PLUS", Button::ButtonPlus}, {"MINUS", Button::ButtonMinus}, {"UP", Button::ButtonUp},
            {"DOWN", Button::ButtonDown}, {"LEFT", Button::ButtonLeft}, {"RIGHT", Button::ButtonRight}};
        for (std::string word; file >> word;) {
            Step step;
            const auto colon = word.rfind(':');
            if (colon == std::string::npos) {
                continue;
            }
            step.ms = std::atoi(word.c_str() + colon + 1);
            const std::string name = word.substr(0, colon);
            if (name == "W") {
                step.button = -1;
            } else if (name.starts_with("LS:")) {
                step.button = -2;
                std::sscanf(name.c_str() + 3, "%f,%f", &step.x, &step.y);
            } else {
                const auto plus = name.find('+');
                const std::string first = name.substr(0, plus);
                const std::string second = plus == std::string::npos ? std::string{} : name.substr(plus + 1);
                for (const auto& [text, button] : names) {
                    if (first == text) {
                        step.button = static_cast<int>(button);
                    }
                    if (second == text) {
                        step.button2 = static_cast<int>(button);
                    }
                }
                if (step.button == -1 || (!second.empty() && step.button2 == -1)) {
                    continue;
                }
            }
            script.push_back(step);
        }
        std::filesystem::remove(keys, error);
        if (!script.empty()) {
            say("game-keys: %zu steps", script.size());
        }
    }
    std::size_t step_index = 0;
    auto step_end = std::chrono::steady_clock::now();
    bool step_started = false;
    for (unsigned tick = 0; !exited; ++tick) {
        pad.Poll();
        if (step_index < script.size()) {
            const auto now = std::chrono::steady_clock::now();
            const Step& step = script[step_index];
            if (!step_started) {
                step_started = true;
                step_end = now + std::chrono::milliseconds(step.ms);
            }
            const bool held = now < step_end;
            if (step.button >= 0) {
                pad.Engine().SetButtonState(0, static_cast<Button>(step.button), held);
            }
            if (step.button2 >= 0) {
                pad.Engine().SetButtonState(0, static_cast<Button>(step.button2), held);
            } else if (step.button == -2) {
                pad.Engine().SetStickPosition(0, 0, held ? step.x : 0.0f, held ? step.y : 0.0f);
            }
            if (!held) {
                ++step_index;
                step_started = false;
            }
        }
        if (g_heap_profile && tick % 25000 == 24999) {
            HeapProfileLog();
        }
        if (tick % 500 == 0) {
            // Every 2 s: the driver's memory, the console's largest free block, the touch-backed ranges', the code's.
            uint64_t pool = 0, available = 0, driver = 0;
            radv_ps5_winsys_heap_usage(&pool, &available, &driver);
            struct ps5_shm_stats stats{};
            ps5_shm_live(&stats);
            int64_t start = 0;
            size_t largest = 0;
            sceKernelAvailableDirectMemorySize(0, sceKernelGetDirectMemorySize(), 0x10000, &start, &largest);
            uint64_t jit_regions = 0, jit_bytes = 0;
            ps5_exec_live(&jit_regions, &jit_bytes);
            uint64_t flexible = 0;
            size_t flexible_free = 0;
            sceKernelConfiguredFlexibleMemorySize(&flexible);
            sceKernelAvailableFlexibleMemorySize(&flexible_free);
            // The heap keeps what a burst of allocations leaves free until it is told to give it back.
            if (tick % 2500 == 0) {
                ps5_heap_trim();
                LogDirectMemoryHoles();
            }
            struct ps5_heap_stats heap{};
            ps5_heap_stats(&heap);
            LOG_INFO(Frontend, "PS5 memory: driver {} MiB of a {} MiB pool ({} MiB available), touch-backed {} MiB, "
                               "executable {} MiB, heap {} MiB ({} in blocks), largest free direct block {} MiB; "
                               "flexible {} MiB free of {}",
                     driver >> 20, pool >> 20, available >> 20, (stats.committed_bytes + Common::Ps5OwnUnitBytes()) >> 20, jit_bytes >> 20,
                     heap.mapped_bytes >> 20, heap.in_use_bytes >> 20, largest >> 20, flexible_free >> 20,
                     flexible >> 20);
            if (Exists(std::string{kRoot} + "/vm-map.txt")) {
                std::filesystem::remove(std::string{kRoot} + "/vm-map.txt", error);
                LogMappings();
            }
        }
        if (pad.TakeReturnToMenu()) {
            reason = "touchpad + L1: the menu";
            break;
        }
        if (pad.TakeHudToggle()) { // (touchpad + R1: the performance overlay, for this game)
            Settings::values.perf_overlay.SetValue(!Settings::values.perf_overlay.GetValue());
        }
        if (const unsigned changed = pad.TakeConnectionChanges()) {
            const unsigned connected = pad.ConnectedPlayers();
            for (std::size_t index = 1; index < Eden::Pad::kMaxPlayers; ++index) {
                if (!(changed & (1u << index))) {
                    continue;
                }
                const bool present = (connected & (1u << index)) != 0;
                Settings::values.players.GetValue()[index].connected = present;
                auto* controller = system->HIDCore().GetEmulatedControllerByIndex(index);
                if (present) {
                    controller->SetNpadStyleIndex(Core::HID::NpadStyleIndex::Fullkey);
                    controller->Connect();
                } else {
                    controller->Disconnect();
                }
            }
        }
        if (tick % 25 == 0 && Exists(quit)) {
            reason = "quit.txt";
            break;
        }
        // game-capture.txt in the data folder: the game's next frame as game.tga there (Lichii's screenshot), for
        // seeing a run with no one watching.
        if (tick % 25 == 0 && Exists(std::string{kRoot} + "/game-capture.txt")) {
            std::filesystem::remove(std::string{kRoot} + "/game-capture.txt", error);
            static std::vector<u8> shot;
            const auto layout = window.GetFramebufferLayout();
            shot.assign(size_t{layout.width} * layout.height * 4, 0);
            const u32 width = layout.width, height = layout.height;
            system->Renderer().RequestScreenshot(shot.data(), [width, height](bool invert_y) {
                u8 header[18]{};
                header[2] = 2; // (uncompressed, 32-bit BGRA)
                header[12] = u8(width), header[13] = u8(width >> 8), header[14] = u8(height), header[15] = u8(height >> 8);
                header[16] = 32;
                header[17] = invert_y ? 0x08 : 0x28; // (rows from the bottom, or from the top)
                std::ofstream out(std::string{kRoot} + "/game.tga", std::ios::binary);
                out.write(reinterpret_cast<const char*>(header), sizeof(header));
                out.write(reinterpret_cast<const char*>(shot.data()), static_cast<std::streamsize>(shot.size()));
            }, layout);
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(4));
    }
    say("shutting down (%s)", reason);
    std::filesystem::remove(quit, error);
    system->DetachDebugger();
    void(system->Pause());
    system->ShutdownMainProcess();
    system.reset();
    pad.Close();
    input.Shutdown();
    if (network) {
        Network::Shutdown();
    }
    Settings::RestoreGlobalState(false); // (the game's own settings go; the menu shows the global ones)
    return std::string_view{reason} == "quit.txt" ? Ended::Quit : Ended::Menu;
}

} // namespace

#ifdef __LLVM_INSTR_PROFILE_GENERATE
// An instrumented build (docs/ps5/pgo.md). The title never reaches exit(), so main writes the counters itself.
extern "C" void __llvm_profile_set_filename(const char*);
extern "C" int __llvm_profile_write_file(void);
struct ProfileWriter {
    ProfileWriter() {
        std::error_code error;
        std::filesystem::create_directories(std::string{kRoot} + "/pgo", error);
        __llvm_profile_set_filename("/data/lichii-new/pgo/lichii-%m.profraw");
    }
    ~ProfileWriter() {
        say("profile written: %d", __llvm_profile_write_file());
    }
};
#endif

void FastmemProbe(); // (fastmem_probe.cpp)

int main() {
    platform_init("Lichii");
#ifdef __LLVM_INSTR_PROFILE_GENERATE
    const ProfileWriter profile_writer;
#endif
    try {
        Setup();
    } catch (const std::exception& exception) {
        say("stopped by an exception: %s", exception.what());
        return 1;
    }
    const std::string quit = std::string{kRoot} + "/quit.txt";
    std::error_code error;
    std::filesystem::remove(quit, error);
    if (Exists(std::string{kRoot} + "/fastmem-probe.txt")) {
        FastmemProbe();
        std::filesystem::remove(std::string{kRoot} + "/fastmem-probe.txt", error);
        say("exit status 0 (fastmem probe)");
        return 0;
    }
    // replay.txt: a GPU trace's path (docs/nx2/gpu-trace.md), replayed without a game for its frame times, which
    // land in replay/frames.json. The same commands every run: the A/B for the GPU threads.
    if (std::ifstream replay(std::string{kRoot} + "/replay.txt"); replay) {
        VideoCommon::GpuTrace::ReplayOptions options;
        std::string trace;
        std::getline(replay, trace);
        options.trace = trace;
        options.out = std::string{kRoot} + "/replay";
        // EDEN_PS5_REPLAY_CAPTURE=1: every frame as a PNG with its hash, to compare pictures (slow).
        options.timing_only = std::getenv("EDEN_PS5_REPLAY_CAPTURE") == nullptr;
        Settings::values.renderer_backend.SetValue(Settings::RendererBackend::Vulkan);
        ApplySettingOverrides();
        Core::System system;
        EmuWindowPS5 window;
        window.SetSystem(&system);
        options.window = &window;
        std::string replay_error;
        const bool done = VideoCommon::GpuTrace::Replay(system, options, replay_error);
        say("exit status %d (replay: %s)", done ? 0 : 1, done ? "done" : replay_error.c_str());
        std::filesystem::remove(std::string{kRoot} + "/replay.txt", error);
        return done ? 0 : 1;
    }
    std::string launch_error;
    std::string game = LaunchFile();
    for (;;) {
        if (game.empty()) {
            game = SelectLichiiGame(launch_error);
        }
        if (game.empty()) {
            say("exit status 0 (the menu closed)");
            break;
        }
        launch_error.clear();
        try {
            if (Play(game) == Ended::Quit) {
                say("exit status 0 (quit.txt)");
                break;
            }
        } catch (const std::exception& exception) {
            launch_error = exception.what();
            say("stopped by an exception: %s", exception.what());
        }
        game.clear();
        std::filesystem::remove(std::string{kRoot} + "/launch.txt", error); // (once: the menu next)
    }
    std::filesystem::remove(quit, error);
    return 0;
}
