#include "TestHarness.hpp"

#include <CloverNT/API/Bridge.hpp>
#include <CloverNT/API/Events/EventBus.hpp>
#include <CloverNT/API/Logger.hpp>
#include <CloverNT/API/Plugin/PluginActivity.hpp>
#include <CloverNT/Core/Bridge/NativeBridgeIpc.hpp>
#include <CloverNT/Core/Renderer/RendererIpcLogger.hpp>
#include <CloverNT/Core/Renderer/RendererNativeLibs.hpp>
#include <CloverNT/Core/Renderer/RendererPluginManager.hpp>
#include <CloverNT/Core/Subsystems/BridgeRuntime.hpp>
#include <CloverNT/Core/Subsystems/EventRuntime.hpp>
#include <CloverNT/Core/Subsystems/HookRuntime.hpp>
#include <CloverNT/Core/Subsystems/SubsystemManager.hpp>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace {

#if defined(_MSC_VER)
__declspec(noinline) int HostTargetCompute(const int a, const int b) noexcept {
#else
__attribute__((noinline)) int HostTargetCompute(const int a, const int b) noexcept {
#endif
    volatile int x = a;
    volatile int y = b;
    return x + y;
}

std::filesystem::path gFixturePath;

void TestEndToEndRendererNativePluginSdk() {
    using namespace CloverNT;
    using namespace CloverNT::Core::Subsystems;
    using namespace CloverNT::Core::Renderer;
    using namespace CloverNT::Core::BridgeIpc;

    CHECK(std::filesystem::exists(gFixturePath));
    CHECK(HostTargetCompute(3, 4) == 7);

    auto& mgr = SubsystemManager::getInstance();
    CHECK(mgr.initialize().has_value());
    (void) mgr.registerSubsystem<EventRuntime>("EventRuntime", "Events");
    (void) mgr.registerSubsystem<HookRuntime>("HookRuntime", "Hooks", SubsystemDeps<EventRuntime>());
    (void) mgr.registerSubsystem<BridgeRuntime>("BridgeRuntime", "Bridge", SubsystemDeps<EventRuntime>());
    CHECK(mgr.loadAll().has_value());
    CHECK(mgr.enableAll().has_value());

    auto bridgeRt = mgr.getSubsystem<BridgeRuntime>();
    CHECK(bridgeRt != nullptr);

    const Plugin::ScopedOwnerPlugin hostOwner{"FixtureHost"};
    CHECK(Bridge::Bridge::expose("targetFnAddr",
                                 static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(&HostTargetCompute)),
                                 Bridge::ExposeOptions{.visibility = Bridge::Visibility::Public})
                  .has_value());
    CHECK(Bridge::Bridge::expose("shouldFailLoad",
                                 false,
                                 Bridge::ExposeOptions{.visibility = Bridge::Visibility::Public, .overwrite = true})
                  .has_value());

    auto hEcho = Bridge::Bridge::handle(
            "echo",
            [](const std::string& s) -> std::string { return "MAIN:" + s; },
            Bridge::HandleOptions{.visibility = Bridge::Visibility::Public, .exposure = Bridge::Exposure::Renderer});
    CHECK(hEcho.has_value());

    auto hWire = Bridge::Bridge::handle(
            "wireDouble",
            [](const std::int32_t n) -> std::int32_t { return n * 2; },
            Bridge::HandleOptions{.visibility = Bridge::Visibility::Public, .exposure = Bridge::Exposure::Renderer});
    CHECK(hWire.has_value());

    const std::string ep = DefaultEndpointForPid(CurrentProcessId()) + "_renderer_sdk_test";
    CHECK(bridgeRt->startNativeIpcServer(ep).has_value());
    auto hostShm = bridgeRt->openCrossProcessSharedMemory("FixtureHost", "fixtureShm", 64, /*create=*/true);
    CHECK(hostShm.has_value());
    std::memset((*hostShm)->data(), 0, (*hostShm)->size());

    struct LogCapture final : LogConsumer {
        std::mutex               mtx;
        std::condition_variable  cv;
        std::vector<std::string> texts;

        void consume(LogMessage const& msg, std::string_view, std::string_view) override {
            if (msg.title == "FixturePlugin:renderer") {
                std::lock_guard lock(mtx);
                texts.push_back(msg.text);
                cv.notify_all();
            }
        }
    };
    auto logCapture = std::make_shared<LogCapture>();
    auto logCapId   = LoggerRegistry::getInstance().addGlobalConsumer(logCapture);
    CHECK(logCapId.has_value());

    NativeBridgeClient client;
    CHECK(client.connect(ep, 2000).has_value());

    auto ipcLogConsumer = std::make_shared<RendererIpcLogConsumer>(&client);
    auto ipcLogId       = LoggerRegistry::getInstance().addGlobalConsumer(ipcLogConsumer);
    CHECK(ipcLogId.has_value());

    auto& rpMgr = RendererPluginManager::Instance();
    rpMgr.bindRuntime(&client, {}, [] { return true; });

    struct CleanupGuard {
        RendererPluginManager&                   rp;
        NativeBridgeClient&                      cli;
        std::shared_ptr<RendererIpcLogConsumer>& ipcCons;
        LogConsumerId                            ipcId;
        LogConsumerId                            capId;
        std::shared_ptr<BridgeRuntime>&          br;
        SubsystemManager&                        sm;
        ~CleanupGuard() {
            rp.unloadAll(UnloadReason::DynamicUnload);
            rp.unbindRuntime();
            if (ipcId != 0) {
                (void) LoggerRegistry::getInstance().removeGlobalConsumer(ipcId);
            }
            if (capId != 0) {
                (void) LoggerRegistry::getInstance().removeGlobalConsumer(capId);
            }
            if (ipcCons) {
                ipcCons->setClient(nullptr);
            }
            cli.setRendererPluginSyncCallback({});
            cli.disconnect();
            if (br) {
                br->stopNativeIpcServer();
            }
            ClearRendererNativeManifest();
            (void) Bridge::Bridge::clearPlugin("FixtureHost");
            (void) sm.destroy();
        }
    } cleanup{rpMgr, client, ipcLogConsumer, *ipcLogId, *logCapId, bridgeRt, mgr};

    std::vector<int>         pongs;
    std::vector<std::string> cleanups;
    std::vector<int>         unloads;
    std::string              echoResult;
    std::int32_t             wireResult{0};

    auto subPong = Event::EventBus::on(
            "FixturePlugin:pong",
            [&](const int v) { pongs.push_back(v); },
            Event::EventPriority::Normal,
            "TestHarness");
    auto subClean = Event::EventBus::on(
            "FixturePlugin:cleanup",
            [&](const std::string& s) { cleanups.push_back(s); },
            Event::EventPriority::Normal,
            "TestHarness");
    auto subUnload = Event::EventBus::on(
            "FixturePlugin:unloaded",
            [&](const int r) { unloads.push_back(r); },
            Event::EventPriority::Normal,
            "TestHarness");
    auto subEcho = Event::EventBus::on(
            "FixturePlugin:echo_result",
            [&](const std::string& s) { echoResult = s; },
            Event::EventPriority::Normal,
            "TestHarness");
    auto subWire = Event::EventBus::on(
            "FixturePlugin:wire_result",
            [&](const std::int32_t v) { wireResult = v; },
            Event::EventPriority::Normal,
            "TestHarness");
    CHECK(subPong.has_value() && subClean.has_value() && subUnload.has_value() && subEcho.has_value() &&
          subWire.has_value());

    RendererNativeManifest manifest{};
    manifest.host = RendererHostSnapshot{
            .mainPid   = CurrentProcessId(),
            .mode      = "desktop",
            .platform  = "windows",
            .arch      = "x64",
            .qqVersion = "9.9.18",
    };
    manifest.plugins = {
            RendererPluginRecord{
                    .name       = "FixturePlugin",
                    .ownerKey   = "FixturePlugin",
                    .version    = "1.0.0",
                    .entryPath  = gFixturePath,
                    .stagedPath = gFixturePath,
                    .pluginDir  = gFixturePath.parent_path(),
                    .loadStage  = RendererLoadStage::Ready,
                    .flags      = 0u, // no V8 shim needed for fixture DLL
                    .generation = 1u,
            },
    };
    (void) PublishRendererNativeManifest(manifest);

    rpMgr.loadFromManifest(manifest, RendererLoadStage::Early);
    CHECK(rpMgr.getPlugin("FixturePlugin") == nullptr);
    CHECK(HostTargetCompute(3, 4) == 7);

    rpMgr.loadFromManifest(manifest, RendererLoadStage::Ready);
    auto loaded = rpMgr.getPlugin("FixturePlugin");
    CHECK(loaded != nullptr);
    CHECK(loaded->name() == "FixturePlugin");
    CHECK(loaded->generation() == 1u);

    CHECK(HostTargetCompute(3, 4) == 107);

    CHECK(Event::EventBus::emit("FixtureHost:ping", 5).has_value());
    CHECK(pongs.size() == 1 && pongs[0] == 6);

    CHECK(echoResult == "MAIN:from-renderer");
    CHECK(wireResult == 42);
    CHECK(std::string_view(reinterpret_cast<const char*>((*hostShm)->data())) == "RENDERER_SHM_WRITTEN");

    {
        std::unique_lock lock(logCapture->mtx);
        CHECK(logCapture->cv.wait_for(lock, std::chrono::seconds(2), [&] { return !logCapture->texts.empty(); }));
    }

    std::mutex              syncMtx;
    std::condition_variable syncCv;
    bool                    syncDone{false};
    client.setRendererPluginSyncCallback([&](const std::uint64_t) {
        std::thread([&] {
            rpMgr.syncFromSharedMemory(CurrentProcessId());
            std::lock_guard lock(syncMtx);
            syncDone = true;
            syncCv.notify_all();
        }).detach();
    });

    manifest.plugins[0].generation = 2u;
    const auto gen2                = PublishRendererNativeManifest(manifest);
    bridgeRt->broadcastRendererPluginSync(gen2);
    {
        std::unique_lock lock(syncMtx);
        CHECK(syncCv.wait_for(lock, std::chrono::seconds(3), [&] { return syncDone; }));
    }
    client.setRendererPluginSyncCallback({});

    CHECK(unloads.size() == 1 && unloads[0] == static_cast<int>(UnloadReason::DynamicUnload));
    CHECK(cleanups == (std::vector<std::string>{"second", "first"}));
    CHECK(HostTargetCompute(3, 4) == 207);

    pongs.clear();
    CHECK(Event::EventBus::emit("FixtureHost:ping", 5).has_value());
    CHECK(pongs.size() == 1 && pongs[0] == 7); // 5 + gen 2

    manifest.plugins.clear();
    (void) PublishRendererNativeManifest(manifest);
    rpMgr.syncFromManifest(manifest);
    CHECK(rpMgr.getPlugin("FixturePlugin") == nullptr);
    CHECK(HostTargetCompute(3, 4) == 7);
    pongs.clear();
    CHECK(Event::EventBus::emit("FixtureHost:ping", 5).has_value());
    CHECK(pongs.empty());

    CHECK(Bridge::Bridge::expose("shouldFailLoad",
                                 true,
                                 Bridge::ExposeOptions{.visibility = Bridge::Visibility::Public, .overwrite = true})
                  .has_value());
    cleanups.clear();
    RendererPluginRecord failRec{
            .name       = "FixturePlugin",
            .ownerKey   = "FixturePlugin",
            .version    = "1.0.0",
            .entryPath  = gFixturePath,
            .stagedPath = gFixturePath,
            .pluginDir  = gFixturePath.parent_path(),
            .loadStage  = RendererLoadStage::Ready,
            .flags      = 0u,
            .generation = 3u,
    };
    auto failRes = rpMgr.loadPluginRecord(failRec, manifest.host);
    CHECK(!failRes.has_value());
    CHECK(rpMgr.getPlugin("FixturePlugin") == nullptr);
    CHECK(HostTargetCompute(3, 4) == 7);
    CHECK(cleanups == (std::vector<std::string>{"second", "first"}));
    pongs.clear();
    CHECK(Event::EventBus::emit("FixtureHost:ping", 5).has_value());
    CHECK(pongs.empty());
}

} // namespace

int main(const int argc, char** argv) {
    if (argc > 0 && argv != nullptr && argv[0] != nullptr) {
        const auto exeDir = std::filesystem::path(argv[0]).parent_path();
#if defined(CloverNT_SYSTEM_WINDOWS)
        gFixturePath = exeDir / "TestRendererPluginFixture.dll";
#elif defined(CloverNT_SYSTEM_MACOS)
        gFixturePath = exeDir / "TestRendererPluginFixture.dylib";
#else
        gFixturePath = exeDir / "TestRendererPluginFixture.so";
#endif
    }
    return CloverNT::Test::RunSuite("CloverRendererPluginTests", [] { TestEndToEndRendererNativePluginSdk(); });
}
