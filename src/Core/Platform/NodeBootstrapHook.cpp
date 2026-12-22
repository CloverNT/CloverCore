#include <CloverNT/API/Events/EventBus.hpp>
#include <CloverNT/API/Events/PlatformEvents.hpp>
#include <CloverNT/API/Events/Subscription.hpp>
#include <CloverNT/API/Logger.hpp>
#include <CloverNT/API/Memory/Hook.hpp>
#include <CloverNT/API/Plugin/PluginManager.hpp>
#include <CloverNT/API/Shim/Shim.hpp>
#include <CloverNT/API/Utils/System.hpp>
#include <CloverNT/Core/Platform/NodeBootstrapHook.hpp>
#include <CloverNT/Core/Platform/NodeHostProbe.hpp>
#include <CloverNT/Core/Utils/CoreLogger.hpp>
#include <CloverNT/Core/Utils/System.hpp>

#include <exception>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <utility>

#include <QQNT/uv.h>

namespace CloverNT::Core::Platform {

struct NodeBootstrapHook::State {
    Callbacks       callbacks;
    std::mutex      mutex;
    v8::Isolate*    isolate{};
    std::thread::id loopThreadId{};
    bool            captured{};
    bool            cleanupHookRegistered{};
    bool            destroyed{};

    explicit State(Callbacks cb) : callbacks(std::move(cb)) {}
};

namespace {

    auto GetLogger() -> Logger& {
        return CoreLogger();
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

    struct CleanupRegistry {
        std::mutex                                                                               mutex;
        std::unordered_map<NodeBootstrapHook::State*, std::shared_ptr<NodeBootstrapHook::State>> active;
    };

    auto CleanupHandles() -> CleanupRegistry& {
        static CleanupRegistry registry{};
        return registry;
    }

} // namespace

struct NodeBootstrapHook::Impl {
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
        if (NeedsDllLoadSubscription() && !mDllSub) {
            auto sub = Event::EventBus::on<Event::Events::DllLoad>(
                    [this](const Event::DllLoadInfo& info) {
                        if (MatchesHostModuleBaseName(info.baseName)) {
                            installHook();
                        }
                    },
                    Event::EventPriority::High,
                    "CloverCore");
            if (sub) {
                mDllSub = std::move(*sub);
            } else {
                GetLogger().error("NodeBootstrapHook: failed to subscribe to DllLoad: {}", sub.error().message);
            }
        }
        if (IsHostRuntimeLoaded()) {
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
        if (mHookInstalled || !IsHostRuntimeLoaded()) {
            return;
        }
        const auto bound = Shim::BindModule(Utils::System::GetCurrentModuleHandle(), {.moduleLabel = "CloverCore"});
        if (!bound) {
            GetLogger().error("NodeBootstrapHook: failed to bind CloverCore V8/Node imports ({}); JS runtime disabled",
                              bound.error().message);
            return;
        }

        auto* const execFn = Shim::Resolve<ExecSig*>(kLoadEnvExecSig);
        auto* const strFn  = Shim::Resolve<StrSig*>(kLoadEnvStrSig);
        if (execFn == nullptr && strFn == nullptr) {
            GetLogger().error(
                    "NodeBootstrapHook: node::LoadEnvironment not found in host runtime; JS runtime disabled");
            return;
        }

        bool       any   = false;
        const auto owner = Plugin::PluginManager::getPlugin("CloverCore");
        if (execFn != nullptr) {
            if (auto hook = Memory::Hook::Inline::Create(execFn, &Impl::detourLoadEnvExec, {.owner = owner}); hook) {
                mExecHook.emplace(std::move(hook).value());
                any = true;
            } else {
                GetLogger().error("NodeBootstrapHook: failed to hook LoadEnvironment(exec): {}", hook.error().message);
            }
        }
        if (strFn != nullptr) {
            if (auto hook = Memory::Hook::Inline::Create(strFn, &Impl::detourLoadEnvStr, {.owner = owner}); hook) {
                mStrHook.emplace(std::move(hook).value());
                any = true;
            } else {
                GetLogger().error("NodeBootstrapHook: failed to hook LoadEnvironment(str): {}", hook.error().message);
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
                GetLogger().error("NodeBootstrapHook: preload callback faulted, degrading silently: {}",
                                  exception.what());
            } catch (...) {
                GetLogger().error("NodeBootstrapHook: preload callback faulted with an unknown exception");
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
            GetLogger().error("NodeBootstrapHook: LoadEnvironment(exec) detour faulted, degrading silently: {}",
                              exception.what());
        } catch (...) {
            GetLogger().error("NodeBootstrapHook: LoadEnvironment(exec) detour faulted with an unknown exception");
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
            GetLogger().error("NodeBootstrapHook: LoadEnvironment(str) detour faulted, degrading silently: {}",
                              exception.what());
        } catch (...) {
            GetLogger().error("NodeBootstrapHook: LoadEnvironment(str) detour faulted with an unknown exception");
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

std::mutex                              NodeBootstrapHook::Impl::sActiveMutex;
std::weak_ptr<NodeBootstrapHook::State> NodeBootstrapHook::Impl::sActiveState;

NodeBootstrapHook::NodeBootstrapHook(Callbacks callbacks) : mState(createState(std::move(callbacks))) {}

NodeBootstrapHook::~NodeBootstrapHook() {
    disarm();
}

void NodeBootstrapHook::arm() {
    if (!mImpl) {
        mImpl = std::make_unique<Impl>(mState);
    }
    mImpl->arm();
}

void NodeBootstrapHook::disarm() {
    if (mImpl) {
        mImpl->disarm();
    }
    removeCleanupHook();
}

auto NodeBootstrapHook::createState(Callbacks callbacks) -> std::shared_ptr<State> {
    return std::make_shared<State>(std::move(callbacks));
}

void NodeBootstrapHook::onPreload(node::Environment*         env,
                                  const v8::Local<v8::Value> process,
                                  const v8::Local<v8::Value> require) {
    onPreloadState(mState, env, process, require);
}

void NodeBootstrapHook::onPreloadState(const std::shared_ptr<State>& state,
                                       node::Environment*            env,
                                       const v8::Local<v8::Value>    process,
                                       const v8::Local<v8::Value>    require) {
    try {
        (void) process;
        if (!state) {
            return;
        }
        v8::Isolate* isolate = v8::Isolate::GetCurrent();
        if (isolate == nullptr) {
            return;
        }
        if (const auto abiCheck = Shim::VerifyIsolateAbi(isolate); !abiCheck) {
            GetLogger().error("NodeBootstrapHook: {}; JS runtime disabled while native substrate stays active",
                              abiCheck.error().message);
            return;
        }

        State* const stateKey = state.get();
        {
            std::lock_guard lock(state->mutex);
            if (state->destroyed || state->captured) {
                return;
            }
            state->captured     = true;
            state->isolate      = isolate;
            state->loopThreadId = std::this_thread::get_id();
        }
        {
            auto& [mutex, active] = CleanupHandles();
            std::lock_guard lock(mutex);
            active.insert_or_assign(stateKey, state);
        }

        node::AddEnvironmentCleanupHook(isolate, &NodeBootstrapHook::onCleanup, stateKey);

        std::function<void(const EnvironmentContext&)> onReady;
        {
            std::lock_guard lock(state->mutex);
            if (state->destroyed) {
                auto&           reg = CleanupHandles();
                std::lock_guard regLock(reg.mutex);
                if (reg.active.erase(stateKey) > 0) {
                    node::RemoveEnvironmentCleanupHook(isolate, &NodeBootstrapHook::onCleanup, stateKey);
                }
                return;
            }
            state->cleanupHookRegistered = true;
            onReady                      = state->callbacks.onEnvironmentReady;
        }

        const EnvironmentContext context{
                .env     = env,
                .isolate = isolate,
                .context = isolate->GetCurrentContext(),
                .require = require,
                .coreDir = CloverNT::Utils::System::GetModuleDirectory(Utils::System::GetCurrentModuleHandle()),
        };
        if (onReady) {
            onReady(context);
        }
    } catch (const std::exception& e) {
        GetLogger().error("NodeBootstrapHook::onPreload faulted: {}", e.what());
    } catch (...) {
        GetLogger().error("NodeBootstrapHook::onPreload faulted with an unknown exception");
    }
}

void NodeBootstrapHook::onCleanup(void* arg) {
    auto* const            stateKey = static_cast<State*>(arg);
    std::shared_ptr<State> state;
    {
        auto&           reg = CleanupHandles();
        std::lock_guard lock(reg.mutex);
        if (const auto it = reg.active.find(stateKey); it != reg.active.end()) {
            state = std::move(it->second);
            reg.active.erase(it);
        }
    }

    try {
        if (!state) {
            return;
        }
        std::function<void()> destroyed;
        {
            std::lock_guard lock(state->mutex);
            state->cleanupHookRegistered = false;
            if (state->destroyed) {
                return;
            }
            state->destroyed = true;
            destroyed        = std::move(state->callbacks.onEnvironmentDestroyed);
            state->callbacks = {};
        }
        if (destroyed) {
            destroyed();
        }
    } catch (const std::exception& e) {
        GetLogger().error("NodeBootstrapHook::onCleanup faulted: {}", e.what());
    } catch (...) {
        GetLogger().error("NodeBootstrapHook::onCleanup faulted with an unknown exception");
    }
}

void NodeBootstrapHook::removeCleanupHook() {
    if (!mState) {
        return;
    }
    std::lock_guard lock(mState->mutex);
    mState->destroyed = true;
    mState->callbacks = {};
    if (!Utils::System::IsProcessShuttingDown() && mState->cleanupHookRegistered && mState->isolate != nullptr &&
        std::this_thread::get_id() == mState->loopThreadId) {
        mState->cleanupHookRegistered = false;
        auto& [mutex, active]         = CleanupHandles();
        std::lock_guard regLock(mutex);
        if (active.erase(mState.get()) > 0) {
            node::RemoveEnvironmentCleanupHook(mState->isolate, &NodeBootstrapHook::onCleanup, mState.get());
        }
    }
}

} // namespace CloverNT::Core::Platform
