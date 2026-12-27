#pragma once

#include <CloverNT/API/Expected.hpp>
#include <CloverNT/API/LibraryEntrypoint.hpp>

#include <functional>
#include <memory>
#include <string_view>

namespace CloverNT::Plugin {
class JsPlugin;
} // namespace CloverNT::Plugin

namespace CloverNT::Core::Platform {
struct EnvironmentContext;
} // namespace CloverNT::Core::Platform

namespace CloverNT::Core::JsHost {

struct JsRuntimeState;

class JsRuntime {
public:
    using State = JsRuntimeState;

    struct Callbacks {
        std::function<void()>                                                       onLoadStarting;
        std::function<void(std::string_view name, bool ok, std::string_view error)> onPluginResult;
        std::function<void()>                                                       onPluginsDone;
    };

    explicit JsRuntime(Callbacks callbacks);
    ~JsRuntime();

    static void ensureStaticPools();

    JsRuntime(JsRuntime const&)            = delete;
    JsRuntime& operator=(JsRuntime const&) = delete;

    void attach(const Platform::EnvironmentContext& environment) const;
    void detach() const;
    void driveQueuedPlugins() const;

    [[nodiscard]] auto enqueue(std::shared_ptr<Plugin::JsPlugin> plugin) const -> Expected<void>;
    void               forget(std::string_view name) const;
    void               onPluginUnloaded(std::string_view logicalPluginName) const;
    void               evictNativeModule(ModuleHandle module) const;

    [[nodiscard]] bool isReady() const noexcept;
    [[nodiscard]] bool hasLifecycleHook() const noexcept;
    void               reloadWindows() const;

    [[nodiscard]] auto loadPlugin(std::string_view name) const -> Expected<void>;
    [[nodiscard]] auto unloadPlugin(std::string_view name) const -> Expected<void>;
    [[nodiscard]] auto reloadPlugin(std::string_view name) const -> Expected<void>;

private:
    std::unique_ptr<JsRuntimeState> mState;
};

} // namespace CloverNT::Core::JsHost
