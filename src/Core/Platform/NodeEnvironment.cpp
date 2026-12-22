#include <CloverNT/Core/Platform/NodeEnvironment.hpp>

#include <filesystem>
#include <mutex>

namespace CloverNT::Core::Platform {
namespace {

    struct Holder {
        std::mutex            mutex;
        node::Environment*    env{};
        v8::Isolate*          isolate{};
        v8::Global<v8::Value> require;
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
    auto& [mutex, env, isolate, require, coreDir, present, runnable, loopThread] = HolderInstance();
    std::lock_guard lock(mutex);
    env     = context.env;
    isolate = context.isolate;
    require.Reset(context.isolate, context.require);
    coreDir    = context.coreDir;
    present    = true;
    runnable   = true;
    loopThread = uv_thread_self();
}

void NodeEnvironment::clear() {
    auto& [mutex, env, isolate, require, coreDir, present, runnable, loopThread] = HolderInstance();
    std::lock_guard lock(mutex);
    if (present && isolate != nullptr) {
        const auto self = uv_thread_self();
        if (uv_thread_equal(&self, &loopThread) != 0) {
            require.Reset();
        }
    }
    env     = nullptr;
    isolate = nullptr;
    coreDir.clear();
    present  = false;
    runnable = false;
}

bool NodeEnvironment::isPresent() {
    auto& [mutex, env, isolate, require, coreDir, present, runnable, loopThread] = HolderInstance();
    std::lock_guard lock(mutex);
    return present;
}

bool NodeEnvironment::isRunnable() {
    auto& [mutex, env, isolate, require, coreDir, present, runnable, loopThread] = HolderInstance();
    std::lock_guard lock(mutex);
    return runnable;
}

void NodeEnvironment::markStopped() {
    auto& [mutex, env, isolate, require, coreDir, present, runnable, loopThread] = HolderInstance();
    std::lock_guard lock(mutex);
    runnable = false;
}

bool NodeEnvironment::current(EnvironmentContext& out) {
    auto& [mutex, env, isolate, require, coreDir, present, runnable, loopThread] = HolderInstance();
    std::lock_guard lock(mutex);
    if (!present || isolate == nullptr) {
        return false;
    }
    if (const auto self = uv_thread_self(); uv_thread_equal(&self, &loopThread) == 0) {
        return false;
    }
    out.env     = env;
    out.isolate = isolate;
    out.context = isolate->GetCurrentContext();
    out.require = require.Get(isolate);
    out.coreDir = coreDir;
    return true;
}

} // namespace CloverNT::Core::Platform
