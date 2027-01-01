#pragma once

#include <CloverNT/API/Expected.hpp>
#include <CloverNT/API/Macros.hpp>
#include <CloverNT/API/Renderer/ContextView.hpp>
#include <CloverNT/API/Renderer/RendererPlugin.hpp>
#include <CloverNT/API/Utils/DynamicLibrary.hpp>
#include <CloverNT/Core/Bridge/NativeBridgeIpc.hpp>
#include <CloverNT/Core/Renderer/RendererNativeLibs.hpp>

#include <QQNT/v8.h>

#include <atomic>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace CloverNT::Renderer::Detail {

struct ContextViewState {
    std::uint64_t           id{};
    std::string             origin;
    std::string             url;
    bool                    isMainWorld{true};
    v8::Isolate*            isolate{nullptr};
    v8::Global<v8::Context> context;
    std::string             activeOwnerKey;
};

struct RendererPluginAccess {
    static auto invokeContextReady(const RendererPlugin& plugin, ContextView& ctx) -> void;
    static auto invokeContextUnload(const RendererPlugin& plugin, ContextView& ctx) -> void;
    static auto invokeUnload(const RendererPlugin& plugin, UnloadReason reason) -> bool;
    static void runDeferredCleanups(const RendererPlugin& plugin) noexcept;
    static void clearCallbacks(const RendererPlugin& plugin) noexcept;
};

} // namespace CloverNT::Renderer::Detail

namespace CloverNT::Core::Renderer {

class CloverNT_API RendererPluginManager final {
public:
    using V8TaskPoster = std::function<bool(std::function<void()>)>;
    using IsOnV8Fn     = std::function<bool()>;

    static auto Instance() -> RendererPluginManager&;

    RendererPluginManager();
    ~RendererPluginManager();
    RendererPluginManager(const RendererPluginManager&)            = delete;
    RendererPluginManager& operator=(const RendererPluginManager&) = delete;

    void bindRuntime(BridgeIpc::NativeBridgeClient* bridgeClient, V8TaskPoster v8Poster, IsOnV8Fn isOnV8Thread);
    void unbindRuntime() noexcept;
    void resetForForkChild() noexcept;

    [[nodiscard]] auto bridgeClient() const noexcept -> BridgeIpc::NativeBridgeClient*;
    [[nodiscard]] bool isOnV8Thread() const noexcept;
    [[nodiscard]] bool postToV8Thread(std::string_view ownerKey, std::function<void()> task) const;

    void loadFromManifest(const RendererNativeManifest& manifest, RendererLoadStage maxStage);
    void syncFromManifest(const RendererNativeManifest& manifest);
    void syncFromSharedMemory(std::uint32_t mainPidOverride = 0);

    [[nodiscard]] auto loadPluginRecord(const RendererPluginRecord& record, const RendererHostSnapshot& host)
            -> Expected<CloverNT::Renderer::RendererPluginPtr>;

    [[nodiscard]] auto unloadPlugin(std::string_view ownerKey, UnloadReason reason) -> Expected<void>;
    void               unloadAll(UnloadReason reason) noexcept;

    [[nodiscard]] auto getPlugin(std::string_view ownerKey) const -> CloverNT::Renderer::RendererPluginPtr;
    [[nodiscard]] auto loadedPlugins() const -> std::vector<CloverNT::Renderer::RendererPluginPtr>;

    auto registerContext(v8::Isolate*           isolate,
                         v8::Local<v8::Context> context,
                         std::string            origin,
                         std::string            url,
                         bool                   isMainWorld) -> std::uint64_t;
    void notifyContextReady(std::uint64_t contextId);
    void notifyContextUnload(std::uint64_t contextId);
    void clearAllContexts() noexcept;

    void addContextCleanup(std::uint64_t contextId, std::string_view ownerKey, std::function<void()> cleanup);

    void trackBridgeSubscription(std::string_view ownerKey, std::uint64_t subId);
    void untrackBridgeSubscription(std::string_view ownerKey, std::uint64_t subId) noexcept;

    [[nodiscard]] auto exposeV8Reflected(std::string_view                                  ownerKey,
                                         std::string_view                                  pluginName,
                                         std::string_view                                  memberName,
                                         CloverNT::Renderer::RendererV8Facade::ReflectedFn fn) -> Expected<void>;
    [[nodiscard]] auto exposeV8Value(std::string_view     ownerKey,
                                     std::string_view     pluginName,
                                     std::string_view     memberName,
                                     Reflect::BridgeValue value) -> Expected<void>;
    [[nodiscard]] auto exposeV8Function(std::string_view                                 ownerKey,
                                        std::string_view                                 pluginName,
                                        std::string_view                                 memberName,
                                        CloverNT::Renderer::RendererV8Facade::V8Callback callback) -> Expected<void>;
    [[nodiscard]] auto exposeV8Object(std::string_view                                      ownerKey,
                                      std::string_view                                      pluginName,
                                      std::string_view                                      memberName,
                                      CloverNT::Renderer::RendererV8Facade::ObjectBuilderFn builder) -> Expected<void>;
    bool               unexposeV8Member(std::string_view ownerKey, std::string_view memberName) noexcept;
    void               clearV8Bindings(std::string_view ownerKey) noexcept;

    void mountV8BindingsIntoContext(v8::Isolate* isolate, v8::Local<v8::Context> context, v8::Local<v8::Object> global);

    [[nodiscard]] static auto BridgeValueToV8(v8::Isolate*                isolate,
                                              v8::Local<v8::Context>      context,
                                              const Reflect::BridgeValue& value) -> v8::Local<v8::Value>;
    [[nodiscard]] static auto V8ToBridgeValue(v8::Isolate*           isolate,
                                              v8::Local<v8::Context> context,
                                              v8::Local<v8::Value>   value,
                                              std::size_t            depth = 0) -> Reflect::BridgeValue;

    [[nodiscard]] static auto CurrentPluginTls() noexcept -> std::weak_ptr<CloverNT::Renderer::RendererPlugin>&;

private:
    struct V8BindingEntry;
    struct PluginV8Namespace;
    struct LoadedEntry;
    struct ActiveContext;

    void refreshLiveContextsForPlugin(const std::string& pluginName);
    void mountSinglePluginIntoContextLocked(v8::Isolate*             isolate,
                                            v8::Local<v8::Context>   context,
                                            v8::Local<v8::Object>    nativePluginsObj,
                                            const std::string&       pluginName,
                                            const PluginV8Namespace& ns);
    void detachAndCleanupPluginResources(const std::string& ownerKey, bool shuttingDown);

    mutable std::mutex             mRuntimeMutex;
    BridgeIpc::NativeBridgeClient* mBridgeClient{nullptr};
    V8TaskPoster                   mV8Poster;
    IsOnV8Fn                       mIsOnV8Thread;

    mutable std::mutex                                                     mMutex;
    RendererLoadStage                                                      mMaxStageReached{RendererLoadStage::Early};
    std::map<std::string, LoadedEntry, std::less<>>                        mLoaded;
    std::vector<std::string>                                               mLoadOrder;
    std::map<std::string, std::vector<std::uint64_t>, std::less<>>         mBridgeSubsByOwner;
    std::map<std::string, std::shared_ptr<PluginV8Namespace>, std::less<>> mV8NamespacesByOwner;
    std::atomic<std::uint64_t>                                             mNextContextId{1};
    std::map<std::uint64_t, std::shared_ptr<ActiveContext>>                mContexts;
};

} // namespace CloverNT::Core::Renderer
