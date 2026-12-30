#include <CloverNT/Core/Platform/NodeEnvironment.hpp>

#include <Alka/Detail/State.hpp>

#include <filesystem>
#include <mutex>

namespace CloverNT::Core::Platform {
namespace {

    struct Holder {
        std::mutex            mutex;
        node::Environment*    env{};
        v8::Isolate*          isolate{};
        v8::Global<v8::Value> require;
        v8::Isolate*          requireIsolate{};
        v8::Isolate*          disposeHookIsolate{};
        std::filesystem::path coreDir;
        bool                  present{};
        bool                  runnable{};
        uv_thread_t           loopThread{};
    };

    auto HolderInstance() -> Holder& {
        static Holder instance{};
        return instance;
    }

} // namespace

void NodeEnvironment::publish(const EnvironmentContext& context) {
    bool installHook = false;
    {
        auto& [mutex,
               env,
               isolate,
               require,
               requireIsolate,
               disposeHookIsolate,
               coreDir,
               present,
               runnable,
               loopThread] = HolderInstance();
        std::lock_guard lock(mutex);
        env     = context.env;
        isolate = context.isolate;
        require.Reset(context.isolate, context.require);
        requireIsolate = context.isolate;
        coreDir        = context.coreDir;
        present        = true;
        runnable       = true;
        loopThread     = uv_thread_self();
        if (context.isolate != nullptr && disposeHookIsolate != context.isolate) {
            disposeHookIsolate = context.isolate;
            installHook        = true;
        }
    }
    if (installHook) {
        auto* const targetIso = context.isolate;
        Alka::onDisposeIsolate(targetIso, [targetIso] {
            auto&           h = HolderInstance();
            std::lock_guard lock(h.mutex);
            if (h.requireIsolate == targetIso) {
                h.require.Reset();
                h.requireIsolate = nullptr;
            }
            if (h.disposeHookIsolate == targetIso) {
                h.disposeHookIsolate = nullptr;
            }
        });
    }
}

void NodeEnvironment::clear() {
    auto&           h = HolderInstance();
    std::lock_guard lock(h.mutex);
    if (h.requireIsolate != nullptr) {
        auto* const self = uv_thread_self();
        if (v8::Isolate::TryGetCurrent() == h.requireIsolate || uv_thread_equal(&self, &h.loopThread) != 0) {
            h.require.Reset();
            h.requireIsolate = nullptr;
        }
    }
    h.env     = nullptr;
    h.isolate = nullptr;
    h.coreDir.clear();
    h.present  = false;
    h.runnable = false;
}

bool NodeEnvironment::isPresent() {
    auto&           h = HolderInstance();
    std::lock_guard lock(h.mutex);
    return h.present;
}

bool NodeEnvironment::isRunnable() {
    auto&           h = HolderInstance();
    std::lock_guard lock(h.mutex);
    return h.runnable;
}

void NodeEnvironment::markStopped() {
    auto&           h = HolderInstance();
    std::lock_guard lock(h.mutex);
    h.runnable = false;
}

bool NodeEnvironment::current(EnvironmentContext& out) {
    auto&           h = HolderInstance();
    std::lock_guard lock(h.mutex);
    if (!h.present || h.isolate == nullptr) {
        return false;
    }
    if (auto* const self = uv_thread_self(); uv_thread_equal(&self, &h.loopThread) == 0) {
        return false;
    }
    out.env     = h.env;
    out.isolate = h.isolate;
    out.context = h.isolate->GetCurrentContext();
    out.require = h.require.Get(h.isolate);
    out.coreDir = h.coreDir;
    return true;
}

} // namespace CloverNT::Core::Platform
