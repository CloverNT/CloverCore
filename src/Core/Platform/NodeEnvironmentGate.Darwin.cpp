#include <CloverNT/API/Events/BuiltInEvents.hpp>
#include <CloverNT/API/Events/EventBus.hpp>
#include <CloverNT/API/Events/Subscription.hpp>
#include <CloverNT/API/Logger.hpp>
#include <CloverNT/API/Memory/Hook.hpp>
#include <CloverNT/API/Plugin/PluginManager.hpp>
#include <CloverNT/API/Shim/Shim.hpp>
#include <CloverNT/Core/Platform/NodeEnvironmentGate.hpp>
#include <CloverNT/Core/Utils/CoreLogger.hpp>
#include <CloverNT/Core/Utils/System.hpp>

#include <cstdint>
#include <exception>
#include <memory>
#include <mutex>
#include <optional>
#include <string_view>
#include <utility>

#include <dlfcn.h>
#include <mach-o/dyld.h>
#include <strings.h>

namespace CloverNT::Core::Platform {
namespace {

    auto logger() -> Logger& {
        return coreLogger();
    }

    using ExecSig = v8::MaybeLocal<v8::Value>(node::Environment*,
                                              node::StartExecutionCallback,
                                              node::EmbedderPreloadCallback);
    using StrSig  = v8::MaybeLocal<v8::Value>(node::Environment*, std::string_view, node::EmbedderPreloadCallback);

    constexpr std::string_view kLoadEnvExecSig =
            "node::LoadEnvironment(node::Environment*, "
            "std::function<v8::MaybeLocal<v8::Value>(node::StartExecutionCallbackInfo const&)>, "
            "std::function<void(node::Environment*, v8::Local<v8::Value>, v8::Local<v8::Value>)>)";

    constexpr std::string_view kLoadEnvStrSig =
            "node::LoadEnvironment(node::Environment*, "
            "std::basic_string_view<char, std::char_traits<char>>, "
            "std::function<void(node::Environment*, v8::Local<v8::Value>, v8::Local<v8::Value>)>)";

    [[nodiscard]] bool iequals(const std::string_view a, const std::string_view b) noexcept {
        return a.size() == b.size() && ::strncasecmp(a.data(), b.data(), a.size()) == 0;
    }

    [[nodiscard]] bool isHostFrameworkBaseName(const std::string_view baseName) noexcept {
        return iequals(baseName, "QQNT") || iequals(baseName, "Electron Framework");
    }

    [[nodiscard]] bool isHostRuntimeLoaded() noexcept {
        if (::dlsym(RTLD_DEFAULT, "_ZN2v87Isolate10GetCurrentEv") != nullptr) {
            return true;
        }
        const std::uint32_t count = ::_dyld_image_count();
        for (std::uint32_t i = 0; i < count; ++i) {
            const char* const rawPath = ::_dyld_get_image_name(i);
            if (rawPath == nullptr) {
                continue;
            }
            std::string_view leaf{rawPath};
            if (const auto slash = leaf.rfind('/'); slash != std::string_view::npos) {
                leaf.remove_prefix(slash + 1);
            }
            if (isHostFrameworkBaseName(leaf)) {
                return true;
            }
        }
        return false;
    }

} // namespace

struct NodeEnvironmentGate::Impl {
    explicit Impl(std::shared_ptr<State> state) : mState(std::move(state)) {
        std::lock_guard lock(sActiveMutex);
        sActiveState = mState;
    }

    ~Impl() {
        clearActive();
    }

    Impl(Impl const&)            = delete;
    Impl& operator=(Impl const&) = delete;

    void arm() {
        if (!mDllSub) {
            auto sub = CloverNT::Event::EventBus::on<CloverNT::Event::Events::DllLoad>(
                    [this](const CloverNT::Event::DllLoadInfo& info) {
                        if (isHostFrameworkBaseName(info.baseName)) {
                            installHook();
                        }
                    },
                    CloverNT::Event::EventPriority::High,
                    "CloverCore");
            if (sub) {
                mDllSub = std::move(*sub);
            } else {
                logger().error("NodeEnvironmentGate: failed to subscribe to DllLoad: {}", sub.error().message);
            }
        }
        if (isHostRuntimeLoaded()) {
            installHook();
        }
    }

    void disarm() {
        clearActive();
        mDllSub.unsubscribe();
        removeHooks();
    }

private:
    void clearActive() {
        std::lock_guard lock(sActiveMutex);
        if (const auto current = sActiveState.lock(); current == mState) {
            sActiveState.reset();
        }
    }

    void installHook() {
        std::lock_guard lock(mHookMutex);
        if (mHookInstalled || !isHostRuntimeLoaded()) {
            return;
        }

        const auto bound = Shim::bindModule(Utils::System::GetCurrentModuleHandle(), {.moduleLabel = "CloverCore"});
        if (!bound) {
            logger().error("NodeEnvironmentGate: failed to bind CloverCore V8/Node imports ({}); JS runtime disabled",
                           bound.error().message);
            return;
        }

        auto* const execFn = Shim::resolve<ExecSig*>(kLoadEnvExecSig);
        auto* const strFn  = Shim::resolve<StrSig*>(kLoadEnvStrSig);
        if (execFn == nullptr && strFn == nullptr) {
            logger().error(
                    "NodeEnvironmentGate: node::LoadEnvironment not found in QQNT.framework; JS runtime disabled");
            return;
        }

        bool       any   = false;
        const auto owner = Plugin::PluginManager::getPlugin("CloverCore");
        if (execFn != nullptr) {
            if (auto hook = Memory::Hook::Inline::create(execFn, &Impl::detourLoadEnvExec, {.owner = owner}); hook) {
                mExecHook.emplace(std::move(hook).value());
                any = true;
            } else {
                logger().error("NodeEnvironmentGate: failed to hook LoadEnvironment(exec): {}", hook.error().message);
            }
        }
        if (strFn != nullptr) {
            if (auto hook = Memory::Hook::Inline::create(strFn, &Impl::detourLoadEnvStr, {.owner = owner}); hook) {
                mStrHook.emplace(std::move(hook).value());
                any = true;
            } else {
                logger().error("NodeEnvironmentGate: failed to hook LoadEnvironment(str): {}", hook.error().message);
            }
        }

        if (any) {
            mHookInstalled = true;
        }
    }

    void removeHooks() {
        std::lock_guard lock(mHookMutex);
        mExecHook.reset();
        mStrHook.reset();
        mHookInstalled = false;
    }

    static auto wrapPreload(node::EmbedderPreloadCallback preload) -> node::EmbedderPreloadCallback {
        return [preload = std::move(preload)](
                       node::Environment* e, const v8::Local<v8::Value> process, const v8::Local<v8::Value> require) {
            try {
                std::shared_ptr<State> state;
                {
                    std::lock_guard lock(sActiveMutex);
                    state = sActiveState.lock();
                }
                if (state) {
                    onPreloadState(state, e, process, require);
                }
                if (preload) {
                    preload(e, process, require);
                }
            } catch (const std::exception& exception) {
                logger().error("NodeEnvironmentGate: preload callback faulted, degrading silently: {}",
                               exception.what());
            } catch (...) {
                logger().error("NodeEnvironmentGate: preload callback faulted with an unknown exception");
            }
        };
    }

    static auto detourLoadEnvExec(const Memory::Hook::OriginalFunction<ExecSig>& original,
                                  node::Environment*                             env,
                                  node::StartExecutionCallback                   cb,
                                  node::EmbedderPreloadCallback                  preload) -> v8::MaybeLocal<v8::Value> {
        try {
            return original(env, std::move(cb), wrapPreload(std::move(preload)));
        } catch (const std::exception& exception) {
            logger().error("NodeEnvironmentGate: LoadEnvironment(exec) detour faulted, degrading silently: {}",
                           exception.what());
        } catch (...) {
            logger().error("NodeEnvironmentGate: LoadEnvironment(exec) detour faulted with an unknown exception");
        }
        return v8::MaybeLocal<v8::Value>{};
    }

    static auto detourLoadEnvStr(const Memory::Hook::OriginalFunction<StrSig>& original,
                                 node::Environment*                            env,
                                 const std::string_view                        source,
                                 node::EmbedderPreloadCallback                 preload) -> v8::MaybeLocal<v8::Value> {
        try {
            return original(env, source, wrapPreload(std::move(preload)));
        } catch (const std::exception& exception) {
            logger().error("NodeEnvironmentGate: LoadEnvironment(str) detour faulted, degrading silently: {}",
                           exception.what());
        } catch (...) {
            logger().error("NodeEnvironmentGate: LoadEnvironment(str) detour faulted with an unknown exception");
        }
        return v8::MaybeLocal<v8::Value>{};
    }

    std::shared_ptr<State>              mState;
    CloverNT::Event::ScopedSubscription mDllSub;

    std::mutex                                         mHookMutex;
    std::optional<Memory::Hook::InlineHandle<ExecSig>> mExecHook;
    std::optional<Memory::Hook::InlineHandle<StrSig>>  mStrHook;
    bool                                               mHookInstalled{};

    static std::mutex           sActiveMutex;
    static std::weak_ptr<State> sActiveState;
};

std::mutex                                NodeEnvironmentGate::Impl::sActiveMutex;
std::weak_ptr<NodeEnvironmentGate::State> NodeEnvironmentGate::Impl::sActiveState;

NodeEnvironmentGate::NodeEnvironmentGate(Callbacks callbacks) : mState(createState(std::move(callbacks))) {}

NodeEnvironmentGate::~NodeEnvironmentGate() {
    disarm();
}

void NodeEnvironmentGate::arm() {
    if (!mImpl) {
        mImpl = std::make_unique<Impl>(mState);
    }
    mImpl->arm();
}

void NodeEnvironmentGate::disarm() {
    if (mImpl) {
        mImpl->disarm();
    }
    removeCleanupHook();
}

} // namespace CloverNT::Core::Platform
