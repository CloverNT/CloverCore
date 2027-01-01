#include <CloverNT/API/Logger.hpp>
#include <CloverNT/API/Plugin/PluginId.hpp>
#include <CloverNT/API/Renderer/ContextView.hpp>
#include <CloverNT/API/Renderer/RendererBridge.hpp>
#include <CloverNT/API/Renderer/RendererPlugin.hpp>
#include <CloverNT/API/Renderer/RendererPluginBase.hpp>
#include <CloverNT/API/Renderer/RendererV8.hpp>
#include <CloverNT/API/Utils/String.hpp>
#include <CloverNT/Core/Bridge/NativeBridgeIpc.hpp>
#include <CloverNT/Core/Renderer/RendererPluginManager.hpp>

#include <QQNT/v8.h>

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <ranges>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace CloverNT::Renderer {

namespace {

    [[nodiscard]] auto MakeRendererError(std::string           message,
                                         const CommonErrorCode code = CommonErrorCode::InvalidState) -> Error {
        return MakeError(ErrorCategory::Plugin, code, std::move(message));
    }

    [[nodiscard]] auto ToV8Str(v8::Isolate* isolate, const std::string_view sv) -> v8::Local<v8::String> {
        return v8::String::NewFromUtf8(isolate, sv.data(), v8::NewStringType::kNormal, static_cast<int>(sv.size()))
                .FromMaybe(v8::String::Empty(isolate));
    }

    [[nodiscard]] auto FromV8Str(v8::Isolate* isolate, const v8::Local<v8::Value> val) -> std::string {
        if (val.IsEmpty() || val->IsNullOrUndefined()) {
            return {};
        }
        const v8::String::Utf8Value utf8(isolate, val);
        return *utf8 ? std::string(*utf8, static_cast<std::size_t>(utf8.length())) : std::string{};
    }

    [[nodiscard]] auto SanitizeFolder(const std::string_view raw) -> std::string {
        return Utils::SanitizePathComponent(Plugin::Detail::LogicalNameOf(raw), "default");
    }

} // namespace

ContextView::ContextView(std::shared_ptr<Detail::ContextViewState> state) noexcept : mState(std::move(state)) {}

ContextView::~ContextView() = default;

ContextView::ContextView(ContextView&&) noexcept = default;

auto ContextView::operator=(ContextView&&) noexcept -> ContextView& = default;

auto ContextView::id() const noexcept -> std::uint64_t {
    return mState ? mState->id : 0u;
}

auto ContextView::origin() const noexcept -> std::string_view {
    return mState ? std::string_view{mState->origin} : std::string_view{};
}

auto ContextView::url() const noexcept -> std::string_view {
    return mState ? std::string_view{mState->url} : std::string_view{};
}

bool ContextView::isMainWorld() const noexcept {
    return mState && mState->isMainWorld;
}

auto ContextView::isolate() const noexcept -> v8::Isolate* {
    return mState ? mState->isolate : nullptr;
}

#if CloverNT_RENDERER_HAS_V8
auto ContextView::context() const noexcept -> v8::Local<v8::Context> {
    if (!mState || mState->isolate == nullptr || mState->context.IsEmpty()) {
        return {};
    }
    return mState->context.Get(mState->isolate);
}

auto ContextView::global() const noexcept -> v8::Local<v8::Object> {
    const auto ctx = context();
    return ctx.IsEmpty() ? v8::Local<v8::Object>{} : ctx->Global();
}

auto ContextView::evalScriptV8(const std::string_view source, const std::string_view scriptName) const
        -> Expected<v8::Local<v8::Value>> {
    auto* const iso = isolate();
    const auto  ctx = context();
    if (iso == nullptr || ctx.IsEmpty()) {
        return Unexpected(MakeRendererError("V8 context is no longer alive"));
    }
    if (!Core::Renderer::RendererPluginManager::Instance().isOnV8Thread()) {
        return Unexpected(MakeRendererError("evalScript must be called on the V8 main thread"));
    }
    const v8::Context::Scope cs(ctx);
    const v8::TryCatch       tc(iso);
    v8::ScriptOrigin         origin(ToV8Str(iso, scriptName.empty() ? "clovernt-renderer-eval.js" : scriptName));
    v8::Local<v8::Script>    script;
    if (!v8::Script::Compile(ctx, ToV8Str(iso, source), &origin).ToLocal(&script)) {
        const std::string msg = tc.HasCaught() ? FromV8Str(iso, tc.Exception()) : "script compilation failed";
        return Unexpected(MakeRendererError(msg, CommonErrorCode::OperationFailed));
    }
    v8::Local<v8::Value> result;
    if (!script->Run(ctx).ToLocal(&result)) {
        const std::string msg = tc.HasCaught() ? FromV8Str(iso, tc.Exception()) : "script execution threw";
        return Unexpected(MakeRendererError(msg, CommonErrorCode::OperationFailed));
    }
    return result;
}
#endif

auto ContextView::evalScript(const std::string_view source, const std::string_view scriptName) const
        -> Expected<Reflect::BridgeValue> {
    auto* const iso = isolate();
    if (iso == nullptr) {
        return Unexpected(MakeRendererError("V8 isolate is unavailable"));
    }
    const v8::HandleScope hs(iso);
    auto                  res = evalScriptV8(source, scriptName);
    if (!res) {
        return Unexpected(std::move(res).error());
    }
    return Core::Renderer::RendererPluginManager::V8ToBridgeValue(iso, context(), *res);
}

bool ContextView::postTask(std::function<void()> task) const {
    if (!task) {
        return false;
    }
    std::string owner;
    if (mState && !mState->activeOwnerKey.empty()) {
        owner = mState->activeOwnerKey;
    } else {
        owner = Plugin::CurrentOwnerPluginName();
    }
    return Core::Renderer::RendererPluginManager::Instance().postToV8Thread(owner, std::move(task));
}

void ContextView::retain(std::function<void()> cleanup) const {
    if (!mState || !cleanup) {
        return;
    }
    std::string owner = mState->activeOwnerKey.empty() ? Plugin::CurrentOwnerPluginName() : mState->activeOwnerKey;
    Core::Renderer::RendererPluginManager::Instance().addContextCleanup(mState->id, owner, std::move(cleanup));
}

SharedMemoryRegion::SharedMemoryRegion(std::shared_ptr<Core::BridgeIpc::NativeSharedMemory> impl) noexcept
    : mImpl(std::move(impl)) {}

SharedMemoryRegion::~SharedMemoryRegion() = default;

bool SharedMemoryRegion::valid() const noexcept {
    return mImpl && mImpl->valid();
}

auto SharedMemoryRegion::data() noexcept -> std::uint8_t* {
    return mImpl ? mImpl->data() : nullptr;
}

auto SharedMemoryRegion::data() const noexcept -> const std::uint8_t* {
    return mImpl ? mImpl->data() : nullptr;
}

auto SharedMemoryRegion::size() const noexcept -> std::size_t {
    return mImpl ? mImpl->size() : 0u;
}

auto SharedMemoryRegion::osName() const noexcept -> std::string_view {
    return mImpl ? mImpl->osName() : std::string_view{};
}

StreamSubscription::StreamSubscription(std::string ownerKey, const std::uint64_t id) noexcept
    : mOwnerKey(std::move(ownerKey)), mId(id) {}

StreamSubscription::~StreamSubscription() {
    reset();
}

StreamSubscription::StreamSubscription(StreamSubscription&& other) noexcept
    : mOwnerKey(std::move(other.mOwnerKey)), mId(std::exchange(other.mId, 0u)) {}

auto StreamSubscription::operator=(StreamSubscription&& other) noexcept -> StreamSubscription& {
    if (this != &other) {
        reset();
        mOwnerKey = std::move(other.mOwnerKey);
        mId       = std::exchange(other.mId, 0u);
    }
    return *this;
}

void StreamSubscription::reset() noexcept {
    const auto id = std::exchange(mId, 0u);
    if (id == 0) {
        return;
    }
    auto& mgr = Core::Renderer::RendererPluginManager::Instance();
    mgr.untrackBridgeSubscription(mOwnerKey, id);
    if (const auto* client = mgr.bridgeClient(); client != nullptr && client->isConnected()) {
        client->unsubscribeStreamAsync(id);
    }
}

auto StreamSubscription::release() noexcept -> std::uint64_t {
    return std::exchange(mId, 0u);
}

PeerBridgeFacade::PeerBridgeFacade(std::string ownerKey, std::string targetPlugin) noexcept
    : mOwnerKey(std::move(ownerKey)), mTargetPlugin(std::move(targetPlugin)) {}

auto PeerBridgeFacade::callValue(const std::string_view method, const std::span<const Reflect::BridgeValue> args) const
        -> Expected<Reflect::BridgeValue> {
    auto* client = Core::Renderer::RendererPluginManager::Instance().bridgeClient();
    if (client == nullptr || !client->isConnected()) {
        return Unexpected(
                MakeError(ErrorCategory::Bridge, CommonErrorCode::Inactive, "Renderer bridge is not connected"));
    }
    return client->callValueSync(mTargetPlugin, method, args);
}

void PeerBridgeFacade::callValueAsync(const std::string_view            method,
                                      std::vector<Reflect::BridgeValue> args,
                                      ValueCallback                     onComplete) const {
    const auto* client = Core::Renderer::RendererPluginManager::Instance().bridgeClient();
    if (client == nullptr || !client->isConnected()) {
        if (onComplete) {
            onComplete(Unexpected(
                    MakeError(ErrorCategory::Bridge, CommonErrorCode::Inactive, "Renderer bridge is not connected")));
        }
        return;
    }
    auto activity = Plugin::AcquirePluginActivity(mOwnerKey);
    auto ownerKey = mOwnerKey;
    client->callValueAsync(mTargetPlugin,
                           method,
                           args,
                           [activity = std::move(activity), ownerKey = std::move(ownerKey), cb = std::move(onComplete)](
                                   Expected<Reflect::BridgeValue> res) {
                               if (!cb) {
                                   return;
                               }
                               const auto guard = activity ? activity->tryEnter() : Plugin::PluginActivity::Guard{};
                               if (activity && !guard) {
                                   return;
                               }
                               const Plugin::ScopedOwnerPlugin            ownerScope(ownerKey);
                               const Plugin::Detail::ScopedDispatchPlugin dispatchScope(ownerKey);
                               try {
                                   cb(std::move(res));
                               } catch (...) {}
                           });
}

auto PeerBridgeFacade::callWireRaw(const std::string_view              method,
                                   const std::span<const std::uint8_t> requestFrame) const
        -> Expected<std::vector<std::uint8_t>> {
    auto* client = Core::Renderer::RendererPluginManager::Instance().bridgeClient();
    if (client == nullptr || !client->isConnected()) {
        return Unexpected(
                MakeError(ErrorCategory::Bridge, CommonErrorCode::Inactive, "Renderer bridge is not connected"));
    }
    return client->callWireSync(mTargetPlugin, method, requestFrame);
}

void PeerBridgeFacade::callWireRawAsync(const std::string_view    method,
                                        std::vector<std::uint8_t> requestFrame,
                                        WireCallback              onComplete) const {
    auto* client = Core::Renderer::RendererPluginManager::Instance().bridgeClient();
    if (client == nullptr || !client->isConnected()) {
        if (onComplete) {
            onComplete(Unexpected(
                    MakeError(ErrorCategory::Bridge, CommonErrorCode::Inactive, "Renderer bridge is not connected")));
        }
        return;
    }
    auto activity = Plugin::AcquirePluginActivity(mOwnerKey);
    auto ownerKey = mOwnerKey;
    client->callWireAsync(mTargetPlugin,
                          method,
                          requestFrame,
                          [activity = std::move(activity), ownerKey = std::move(ownerKey), cb = std::move(onComplete)](
                                  Expected<std::vector<std::uint8_t>> res) {
                              if (!cb) {
                                  return;
                              }
                              const auto guard = activity ? activity->tryEnter() : Plugin::PluginActivity::Guard{};
                              if (activity && !guard) {
                                  return;
                              }
                              const Plugin::ScopedOwnerPlugin            ownerScope(ownerKey);
                              const Plugin::Detail::ScopedDispatchPlugin dispatchScope(ownerKey);
                              try {
                                  cb(std::move(res));
                              } catch (...) {}
                          });
}

auto PeerBridgeFacade::getValueRaw(const std::string_view name) const -> Expected<Reflect::BridgeValue> {
    auto* client = Core::Renderer::RendererPluginManager::Instance().bridgeClient();
    if (client == nullptr || !client->isConnected()) {
        return Unexpected(
                MakeError(ErrorCategory::Bridge, CommonErrorCode::Inactive, "Renderer bridge is not connected"));
    }
    return client->getValueSync(mOwnerKey, mTargetPlugin, name);
}

auto PeerBridgeFacade::hasValue(const std::string_view name) const -> Expected<bool> {
    auto* client = Core::Renderer::RendererPluginManager::Instance().bridgeClient();
    if (client == nullptr || !client->isConnected()) {
        return Unexpected(
                MakeError(ErrorCategory::Bridge, CommonErrorCode::Inactive, "Renderer bridge is not connected"));
    }
    return client->hasValueSync(mOwnerKey, mTargetPlugin, name);
}

auto PeerBridgeFacade::subscribeRaw(const std::string_view streamName, StreamBatchCallback onBatch) const
        -> Expected<StreamSubscription> {
    auto& mgr    = Core::Renderer::RendererPluginManager::Instance();
    auto* client = mgr.bridgeClient();
    if (client == nullptr || !client->isConnected()) {
        return Unexpected(
                MakeError(ErrorCategory::Bridge, CommonErrorCode::Inactive, "Renderer bridge is not connected"));
    }
    auto activity = Plugin::AcquirePluginActivity(mOwnerKey);
    auto ownerKey = mOwnerKey;
    auto subId    = client->subscribeStream(
            mTargetPlugin,
            streamName,
            [activity = std::move(activity), ownerKey = std::move(ownerKey), cb = std::move(onBatch)](
                    std::vector<Reflect::BridgeValue> batch) {
                if (!cb) {
                    return;
                }
                const auto guard = activity ? activity->tryEnter() : Plugin::PluginActivity::Guard{};
                if (activity && !guard) {
                    return;
                }
                const Plugin::ScopedOwnerPlugin            ownerScope(ownerKey);
                const Plugin::Detail::ScopedDispatchPlugin dispatchScope(ownerKey);
                try {
                    cb(std::move(batch));
                } catch (...) {}
            });
    if (!subId) {
        return Unexpected(std::move(subId).error());
    }
    mgr.trackBridgeSubscription(mOwnerKey, *subId);
    return StreamSubscription{mOwnerKey, *subId};
}

auto PeerBridgeFacade::openSharedMemory(const std::string_view name,
                                        const std::size_t      byteLength,
                                        const bool             create) const -> Expected<SharedMemoryRegion> {
    auto* client = Core::Renderer::RendererPluginManager::Instance().bridgeClient();
    if (client == nullptr || !client->isConnected()) {
        return Unexpected(
                MakeError(ErrorCategory::Bridge, CommonErrorCode::Inactive, "Renderer bridge is not connected"));
    }
    auto shm = client->openSharedMemory(mTargetPlugin, name, byteLength, create);
    if (!shm) {
        return Unexpected(std::move(shm).error());
    }
    return SharedMemoryRegion{std::move(*shm)};
}


RendererBridgeFacade::RendererBridgeFacade(std::string ownerKey, std::string pluginName) noexcept
    : mOwnerKey(std::move(ownerKey)), mPluginName(std::move(pluginName)) {}

bool RendererBridgeFacade::isConnected() const noexcept {
    const auto* client = Core::Renderer::RendererPluginManager::Instance().bridgeClient();
    return client != nullptr && client->isConnected();
}

auto RendererBridgeFacade::mainPid() const noexcept -> std::uint32_t {
    const auto* client = Core::Renderer::RendererPluginManager::Instance().bridgeClient();
    return client != nullptr ? client->mainPid() : 0u;
}

auto RendererBridgeFacade::fetchConfigRaw(const std::string_view targetPlugin) const -> Expected<Reflect::BridgeValue> {
    const std::string_view plugin = targetPlugin.empty() ? std::string_view{mPluginName} : targetPlugin;
    return peer("CloverCore").call<Reflect::BridgeValue>("renderer.getPluginConfig", std::string(plugin));
}

RendererV8Facade::RendererV8Facade(std::string ownerKey, std::string pluginName) noexcept
    : mOwnerKey(std::move(ownerKey)), mPluginName(std::move(pluginName)) {}

auto RendererV8Facade::exposeReflected(const std::string_view name, ReflectedFn fn) const -> Expected<void> {
    return Core::Renderer::RendererPluginManager::Instance().exposeV8Reflected(
            mOwnerKey, mPluginName, name, std::move(fn));
}

auto RendererV8Facade::exposeValue(const std::string_view name, Reflect::BridgeValue value) const -> Expected<void> {
    return Core::Renderer::RendererPluginManager::Instance().exposeV8Value(
            mOwnerKey, mPluginName, name, std::move(value));
}

#if CloverNT_RENDERER_HAS_V8
auto RendererV8Facade::exposeFunction(const std::string_view name, V8Callback callback) const -> Expected<void> {
    return Core::Renderer::RendererPluginManager::Instance().exposeV8Function(
            mOwnerKey, mPluginName, name, std::move(callback));
}

auto RendererV8Facade::exposeObject(const std::string_view name, ObjectBuilderFn builder) const -> Expected<void> {
    return Core::Renderer::RendererPluginManager::Instance().exposeV8Object(
            mOwnerKey, mPluginName, name, std::move(builder));
}
#endif

bool RendererV8Facade::unexpose(const std::string_view name) const noexcept {
    return Core::Renderer::RendererPluginManager::Instance().unexposeV8Member(mOwnerKey, name);
}

void RendererV8Facade::clearAll() const noexcept {
    Core::Renderer::RendererPluginManager::Instance().clearV8Bindings(mOwnerKey);
}

struct RendererPlugin::Impl {
    std::filesystem::path              directory;
    std::filesystem::path              entryPath;
    std::filesystem::path              stagedPath;
    RendererRuntimeInfo                runtimeInfo;
    std::uint64_t                      generation{1};
    void*                              nativeHandle{nullptr};
    std::shared_ptr<Logger>            logger;
    mutable std::mutex                 mutex;
    std::vector<ContextCallback>       contextReadyCallbacks;
    std::vector<ContextCallback>       contextUnloadCallbacks;
    std::vector<UnloadCallback>        unloadCallbacks;
    std::vector<std::function<void()>> deferredCleanups;
};

RendererPlugin::RendererPlugin(CloverNT::Plugin::Manifest manifest,
                               std::filesystem::path        directory,
                               std::filesystem::path        entryPath,
                               std::filesystem::path        stagedPath,
                               RendererRuntimeInfo          runtimeInfo,
                               const std::uint64_t          generation,
                               void* const                  nativeHandle)
    : Plugin(std::move(manifest), /*unloadable=*/true), mImpl(std::make_unique<Impl>()) {
    mImpl->directory    = std::move(directory);
    mImpl->entryPath    = std::move(entryPath);
    mImpl->stagedPath   = std::move(stagedPath);
    mImpl->runtimeInfo  = std::move(runtimeInfo);
    mImpl->generation   = generation;
    mImpl->nativeHandle = nativeHandle;
    mImpl->logger       = LoggerRegistry::getInstance().getOrCreate(std::string(name()) + ":renderer");
    if (mImpl->logger) {
        mImpl->logger->setOutputConsole(false);
    }
}

RendererPlugin::~RendererPlugin() = default;

auto RendererPlugin::current() -> std::shared_ptr<RendererPlugin> {
    return Core::Renderer::RendererPluginManager::CurrentPluginTls().lock();
}

auto RendererPlugin::directory() const noexcept -> std::filesystem::path const& {
    return mImpl->directory;
}

auto RendererPlugin::entryPath() const noexcept -> std::filesystem::path const& {
    return mImpl->entryPath;
}

auto RendererPlugin::stagedPath() const noexcept -> std::filesystem::path const& {
    return mImpl->stagedPath;
}

auto RendererPlugin::dataDir() const -> std::filesystem::path {
    const auto base = mImpl->runtimeInfo.dataDir.empty() ? Host::GetDataDirectory()
                                                         : Utils::Utf8ToPath(mImpl->runtimeInfo.dataDir);
    return base / SanitizeFolder(name());
}

auto RendererPlugin::configDir() const -> std::filesystem::path {
    const auto base = mImpl->runtimeInfo.configDir.empty() ? Host::GetConfigDirectory()
                                                           : Utils::Utf8ToPath(mImpl->runtimeInfo.configDir);
    return base / SanitizeFolder(name());
}

void* RendererPlugin::nativeHandle() const noexcept {
    return mImpl->nativeHandle;
}

auto RendererPlugin::mainPid() const noexcept -> std::uint32_t {
    if (const auto live = bridge().mainPid(); live != 0) {
        return live;
    }
    return mImpl->runtimeInfo.mainPid;
}

auto RendererPlugin::rendererPid() const noexcept -> std::uint32_t {
    return mImpl->runtimeInfo.rendererPid;
}

auto RendererPlugin::runtimeInfo() const noexcept -> RendererRuntimeInfo const& {
    return mImpl->runtimeInfo;
}

auto RendererPlugin::env() const -> Host::EnvironmentInfo {
    const auto& info = mImpl->runtimeInfo;
    return Host::EnvironmentInfo{
            .mode       = info.mode.empty() ? "desktop" : info.mode,
            .hasUI      = true,
            .platform   = info.platform,
            .arch       = info.arch,
            .qqVersion  = info.qqVersion,
            .buildId    = info.buildId,
            .appId      = info.appId,
            .qua        = info.qua,
            .coreDir    = info.coreDir,
            .pluginsDir = info.pluginsDir,
            .configDir  = info.configDir,
            .dataDir    = info.dataDir,
            .logsDir    = info.logsDir,
            .appDir     = info.appDir,
    };
}

auto RendererPlugin::generation() const noexcept -> std::uint64_t {
    return mImpl->generation;
}

auto RendererPlugin::logger() const -> Logger& {
    return *mImpl->logger;
}

bool RendererPlugin::isOnV8Thread() const noexcept {
    return Core::Renderer::RendererPluginManager::Instance().isOnV8Thread();
}

bool RendererPlugin::postToV8Thread(std::function<void()> task) const {
    return Core::Renderer::RendererPluginManager::Instance().postToV8Thread(ownerKey(), std::move(task));
}

void RendererPlugin::deferCleanup(std::function<void()> cleanup) const {
    if (!cleanup) {
        return;
    }
    std::lock_guard lock(mImpl->mutex);
    mImpl->deferredCleanups.push_back(std::move(cleanup));
}

void RendererPlugin::onContextReady(ContextCallback callback) const {
    if (!callback) {
        return;
    }
    std::lock_guard lock(mImpl->mutex);
    mImpl->contextReadyCallbacks.push_back(std::move(callback));
}

void RendererPlugin::onContextUnload(ContextCallback callback) const {
    if (!callback) {
        return;
    }
    std::lock_guard lock(mImpl->mutex);
    mImpl->contextUnloadCallbacks.push_back(std::move(callback));
}

void RendererPlugin::onUnload(UnloadCallback callback) const {
    if (!callback) {
        return;
    }
    std::lock_guard lock(mImpl->mutex);
    mImpl->unloadCallbacks.push_back(std::move(callback));
}

void RendererPlugin::onUnload(std::function<bool()> callback) const {
    if (!callback) {
        return;
    }
    onUnload([fn = std::move(callback)](const UnloadReason) -> bool { return fn(); });
}

namespace Detail {

    void RendererPluginAccess::invokeContextReady(const RendererPlugin& plugin, ContextView& ctx) {
        std::vector<RendererPlugin::ContextCallback> snapshot;
        {
            std::lock_guard lock(plugin.mImpl->mutex);
            snapshot = plugin.mImpl->contextReadyCallbacks;
        }
        for (const auto& cb: snapshot) {
            if (cb) {
                cb(ctx);
            }
        }
    }

    void RendererPluginAccess::invokeContextUnload(const RendererPlugin& plugin, ContextView& ctx) {
        std::vector<RendererPlugin::ContextCallback> snapshot;
        {
            std::lock_guard lock(plugin.mImpl->mutex);
            snapshot = plugin.mImpl->contextUnloadCallbacks;
        }
        for (const auto& cb: std::views::reverse(snapshot)) {
            if (cb) {
                cb(ctx);
            }
        }
    }

    bool RendererPluginAccess::invokeUnload(const RendererPlugin& plugin, const UnloadReason reason) {
        std::vector<RendererPlugin::UnloadCallback> snapshot;
        {
            std::lock_guard lock(plugin.mImpl->mutex);
            snapshot = plugin.mImpl->unloadCallbacks;
        }
        bool ok = true;
        for (const auto& cb: std::views::reverse(snapshot)) {
            if (cb && !cb(reason)) {
                ok = false;
            }
        }
        return ok;
    }

    void RendererPluginAccess::runDeferredCleanups(const RendererPlugin& plugin) noexcept {
        std::vector<std::function<void()>> cleanups;
        {
            std::lock_guard lock(plugin.mImpl->mutex);
            cleanups.swap(plugin.mImpl->deferredCleanups);
        }
        for (auto& fn: std::views::reverse(cleanups)) {
            if (fn) {
                try {
                    fn();
                } catch (...) {}
            }
        }
    }

    void RendererPluginAccess::clearCallbacks(const RendererPlugin& plugin) noexcept {
        std::lock_guard lock(plugin.mImpl->mutex);
        plugin.mImpl->contextReadyCallbacks.clear();
        plugin.mImpl->contextUnloadCallbacks.clear();
        plugin.mImpl->unloadCallbacks.clear();
        plugin.mImpl->deferredCleanups.clear();
    }

} // namespace Detail

void RendererPluginBase::bindSelf(RendererPlugin& plugin) noexcept {
    mSelf = &plugin;
}

void RendererPluginBase::clearSelf() noexcept {
    mSelf = nullptr;
}

auto RendererPluginBase::self() const -> RendererPlugin& {
    if (mSelf == nullptr) {
        throw std::logic_error("RendererPluginBase::self() called outside active plugin lifecycle");
    }
    return *mSelf;
}

auto RendererPluginBase::logger() const -> Logger& {
    return self().logger();
}

auto RendererPluginBase::name() const -> std::string_view {
    return self().name();
}

auto RendererPluginBase::ownerKey() const -> std::string {
    return self().ownerKey();
}

auto RendererPluginBase::manifest() const -> Plugin::Manifest const& {
    return self().manifest();
}

auto RendererPluginBase::directory() const -> std::filesystem::path const& {
    return self().directory();
}

auto RendererPluginBase::entryPath() const -> std::filesystem::path const& {
    return self().entryPath();
}

auto RendererPluginBase::stagedPath() const -> std::filesystem::path const& {
    return self().stagedPath();
}

auto RendererPluginBase::dataDir() const -> std::filesystem::path {
    return self().dataDir();
}

auto RendererPluginBase::configDir() const -> std::filesystem::path {
    return self().configDir();
}

auto RendererPluginBase::mainPid() const -> std::uint32_t {
    return self().mainPid();
}

auto RendererPluginBase::rendererPid() const -> std::uint32_t {
    return self().rendererPid();
}

auto RendererPluginBase::runtimeInfo() const -> RendererRuntimeInfo const& {
    return self().runtimeInfo();
}

auto RendererPluginBase::env() const -> Host::EnvironmentInfo {
    return self().env();
}

auto RendererPluginBase::bridge() const -> RendererBridgeFacade {
    return self().bridge();
}

auto RendererPluginBase::v8() const -> RendererV8Facade {
    return self().v8();
}

bool RendererPluginBase::isOnV8Thread() const {
    return self().isOnV8Thread();
}

bool RendererPluginBase::postToV8Thread(std::function<void()> task) const {
    return self().postToV8Thread(std::move(task));
}

void RendererPluginBase::deferCleanup(std::function<void()> cleanup) const {
    self().deferCleanup(std::move(cleanup));
}

} // namespace CloverNT::Renderer
