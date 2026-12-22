#include <CloverNT/API/Plugin/PluginManager.hpp>
#include <CloverNT/Core/Plugin/PluginResolver.hpp>
#include <CloverNT/Core/Plugin/PluginRuntime.hpp>
#include <CloverNT/Core/Subsystems/SubsystemManager.hpp>

namespace CloverNT::Plugin {
namespace {

    Expected<Core::Subsystems::SubsystemRef<Core::Plugin::PluginRuntime>> RequirePluginRuntime() {
        return Core::Subsystems::SubsystemManager::getInstance().requireSubsystem<Core::Plugin::PluginRuntime>();
    }

} // namespace

std::shared_ptr<Plugin> PluginManager::getPlugin(const std::string_view name) {
    const auto runtime = RequirePluginRuntime();
    return runtime ? runtime->get().getPlugin(name) : nullptr;
}

std::shared_ptr<Plugin> PluginManager::currentPlugin() {
    const auto runtime = RequirePluginRuntime();
    if (!runtime) {
        return nullptr;
    }
    if (auto scoped = Core::Plugin::PluginRuntime::currentPlugin()) {
        return scoped;
    }
    return runtime->get().getPlugin(Core::Plugin::Resolver::kCorePluginName);
}

std::vector<std::shared_ptr<Plugin>> PluginManager::plugins() {
    const auto runtime = RequirePluginRuntime();
    return runtime ? runtime->get().plugins() : std::vector<std::shared_ptr<Plugin>>{};
}

std::vector<PluginListing> PluginManager::scan() {
    const auto runtime = RequirePluginRuntime();
    return runtime ? runtime->get().scan() : std::vector<PluginListing>{};
}

auto PluginManager::unloadPlugin(const std::string_view name) -> Expected<void> {
    auto runtime = RequirePluginRuntime();
    if (!runtime) {
        return Unexpected(runtime.error());
    }
    return runtime->get().unloadPlugin(name);
}

auto PluginManager::loadPlugin(const std::string_view name) -> Expected<void> {
    auto runtime = RequirePluginRuntime();
    if (!runtime) {
        return Unexpected(runtime.error());
    }
    return runtime->get().loadPlugin(name);
}

auto PluginManager::reloadPlugin(const std::string_view name) -> Expected<void> {
    auto runtime = RequirePluginRuntime();
    if (!runtime) {
        return Unexpected(runtime.error());
    }
    return runtime->get().reloadPlugin(name);
}

auto PluginManager::enablePlugin(const std::string_view name) -> Expected<void> {
    auto runtime = RequirePluginRuntime();
    if (!runtime) {
        return Unexpected(runtime.error());
    }
    return runtime->get().enablePlugin(name);
}

auto PluginManager::disablePlugin(const std::string_view name) -> Expected<void> {
    auto runtime = RequirePluginRuntime();
    if (!runtime) {
        return Unexpected(runtime.error());
    }
    return runtime->get().disablePlugin(name);
}

bool PluginManager::isPluginDisabled(const std::string_view name) {
    const auto runtime = RequirePluginRuntime();
    return runtime ? runtime->get().isPluginDisabled(name) : false;
}

auto PluginManager::unloadAllPlugins() -> Expected<void> {
    auto runtime = RequirePluginRuntime();
    if (!runtime) {
        return Unexpected(runtime.error());
    }
    return runtime->get().unloadAll();
}

auto PluginManager::rescan() -> Expected<std::size_t> {
    auto runtime = RequirePluginRuntime();
    if (!runtime) {
        return Unexpected(runtime.error());
    }
    return runtime->get().rescan();
}

auto PluginManager::registerLoader(std::shared_ptr<PluginLoader> loader) -> Expected<void> {
    auto runtime = RequirePluginRuntime();
    if (!runtime) {
        return Unexpected(runtime.error());
    }
    return runtime->get().registerLoader(std::move(loader));
}

auto PluginManager::unregisterLoader(const std::string_view id) -> Expected<void> {
    auto runtime = RequirePluginRuntime();
    if (!runtime) {
        return Unexpected(runtime.error());
    }
    return runtime->get().unregisterLoader(id);
}

} // namespace CloverNT::Plugin
