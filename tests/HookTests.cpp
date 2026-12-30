#include "TestHarness.hpp"

#include <CloverNT/API/Memory/Hook.hpp>
#include <CloverNT/API/Plugin/PluginManager.hpp>
#include <CloverNT/Core/Hook/HookTrampolinePool.hpp>
#include <CloverNT/Core/Subsystems/EventRuntime.hpp>
#include <CloverNT/Core/Subsystems/HookRuntime.hpp>
#include <CloverNT/Core/Subsystems/SubsystemManager.hpp>
#include <CloverNT/Runtime/Kernel.h>

#include <array>
#include <cstdint>
#include <memory>

#if !defined(CloverNT_SYSTEM_WINDOWS)
extern "C" {
__attribute__((weak)) CloverHook CloverHookInline(CloverAddress, void*, std::int32_t, void**) {
    return 0;
}
__attribute__((weak)) CloverHook CloverHookImport(const char*, const char*, const char*, void*, std::int32_t, void**) {
    return 0;
}
__attribute__((weak)) CloverBool CloverHookRemove(CloverHook) {
    return 0;
}
}
#endif

namespace CloverNT::Plugin {
auto PluginManager::currentPlugin() -> std::shared_ptr<Plugin> {
    return nullptr;
}
} // namespace CloverNT::Plugin

namespace {

int TargetAdd(const int a, const int b) noexcept {
    return a + b;
}

int TargetMul(const int a, const int b) noexcept {
    return a * b;
}

int TargetSub(const int a, const int b) noexcept {
    return a - b;
}

using BinaryIntFn = int (*)(int, int) noexcept;

void TestHookTrampolinePoolWxRelayLifecycle() {
    using namespace CloverNT::Core::Hook;

    const auto relay = AllocateRelay(reinterpret_cast<void*>(&TargetAdd));
    CHECK(static_cast<bool>(relay));
    CHECK(relay.entryAddress != 0);

    const auto fn = reinterpret_cast<BinaryIntFn>(relay.entryAddress);
    CHECK(fn(7, 5) == 12);

    // Atomic redirect switches the target without mutating executable code pages.
    RedirectRelay(relay, reinterpret_cast<void*>(&TargetMul));
    CHECK(fn(7, 5) == 35);

    RedirectRelay(relay, reinterpret_cast<void*>(&TargetSub));
    CHECK(fn(7, 5) == 2);

    // Allocate multiple independent relays and verify isolation.
    std::array<CloverNT::Memory::Detail::CoreRelayHandle, 8> handles{};
    for (std::size_t i = 0; i < handles.size(); ++i) {
        handles[i] = AllocateRelay(reinterpret_cast<void*>(i % 2 == 0 ? &TargetAdd : &TargetMul));
        CHECK(static_cast<bool>(handles[i]));
        CHECK(handles[i].entryAddress != relay.entryAddress);
    }
    for (std::size_t i = 0; i < handles.size(); ++i) {
        const auto hfn = reinterpret_cast<BinaryIntFn>(handles[i].entryAddress);
        CHECK(hfn(6, 4) == (i % 2 == 0 ? 10 : 24));
    }

    // Release and re-allocate to verify free-slot reuse cleanly.
    const CloverNT::Memory::Address releasedAddr = handles[0].entryAddress;
    ReleaseRelay(handles[0]);
    const auto reused = AllocateRelay(reinterpret_cast<void*>(&TargetSub));
    CHECK(static_cast<bool>(reused));
    CHECK(reused.entryAddress == releasedAddr);
    CHECK(reinterpret_cast<BinaryIntFn>(reused.entryAddress)(9, 4) == 5);

    ReleaseRelay(reused);
    for (std::size_t i = 1; i < handles.size(); ++i) {
        ReleaseRelay(handles[i]);
    }
    ReleaseRelay(relay);
}

void TestDirectHookStateRelayAndQuiesce() {
    using Sig = int(int, int);
    std::atomic<int (*)(int, int)> origSlot{&TargetAdd};

    const auto state = std::make_shared<CloverNT::Memory::Hook::Detail::DirectHookState<Sig>>(
            &TargetMul, reinterpret_cast<void**>(&origSlot));
    CHECK(state->rawFunction() != nullptr);
    CHECK(state->original() == &TargetAdd);

    CHECK(state->rawFunction()(7, 5) == 35);

    state->quiesce();
    CHECK(state->rawFunction()(7, 5) == 12);
}

void TestHookRuntimeSubsystemLifecycle() {
    using namespace CloverNT::Core::Subsystems;

    SubsystemManager mgr;
    CHECK(mgr.initialize().has_value());
    CHECK(mgr.registerSubsystem<EventRuntime>("EventRuntime", "Events").has_value());
    CHECK(mgr.registerSubsystem<HookRuntime>("HookRuntime", "Hooks", SubsystemDeps<EventRuntime>()).has_value());
    CHECK(mgr.loadAll().has_value());
    CHECK(mgr.enableAll().has_value());
    CHECK(mgr.getSubsystem<HookRuntime>() != nullptr);
    CHECK(mgr.disableAll().has_value());
    CHECK(mgr.unloadAll().has_value());
    CHECK(mgr.destroy().has_value());
}

} // namespace

int main() {
    return CloverNT::Test::RunSuite("CloverHookTests", [] {
        TestHookTrampolinePoolWxRelayLifecycle();
        TestDirectHookStateRelayAndQuiesce();
        TestHookRuntimeSubsystemLifecycle();
    });
}
