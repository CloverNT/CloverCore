#include <CloverNT/API/Plugin/JsPlugin.hpp>
#include <CloverNT/API/Plugin/NativePlugin.hpp>
#include <CloverNT/API/Plugin/PluginManager.hpp>
#include <CloverNT/Core/Bindings/RuntimeBinding.hpp>
#include <CloverNT/Core/Modules/PluginRuntime/Bridge/Binding.hpp>
#include <CloverNT/Core/Modules/PluginRuntime/JsRuntimeState.hpp>

#include <Alka/Alka.hpp>

#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace CloverNT::Core::Modules::bridge {

void JsLogger::debug(const std::string& message) const {
    if (mLogger) {
        mLogger->debug(message);
    }
}
void JsLogger::info(const std::string& message) const {
    if (mLogger) {
        mLogger->info(message);
    }
}
void JsLogger::warn(const std::string& message) const {
    if (mLogger) {
        mLogger->warn(message);
    }
}
void JsLogger::error(const std::string& message) const {
    if (mLogger) {
        mLogger->error(message);
    }
}
void JsLogger::fatal(const std::string& message) const {
    if (mLogger) {
        mLogger->fatal(message);
    }
}
void JsLogger::log(const LogLevel level, std::string message) const {
    if (mLogger) {
        mLogger->logString(level, std::move(message));
    }
}
void JsLogger::setTitle(const std::string& title) const {
    if (mLogger) {
        mLogger->setTitle(title);
    }
}
void JsLogger::setMinLevel(const LogLevel level) const {
    if (mLogger) {
        mLogger->setMinLevel(level);
    }
}
void JsLogger::setOutputConsole(const bool enabled) const {
    if (mLogger) {
        mLogger->setOutputConsole(enabled);
    }
}
void JsLogger::setOutputColor(const bool enabled) const {
    if (mLogger) {
        mLogger->setOutputColor(enabled);
    }
}
void JsLogger::setLogFile(const std::string& filePath) const {
    if (!mLogger) {
        return;
    }
    if (auto result = mLogger->setLogFile(filePath); !result) {
        throw std::runtime_error(result.error().message);
    }
}
auto JsLogger::title() const -> std::string {
    return mLogger ? mLogger->title() : std::string{};
}
auto JsLogger::minLevel() const -> LogLevel {
    return mLogger ? mLogger->minLevel() : LogLevel::Info;
}
bool JsLogger::shouldLog(const LogLevel level) const {
    return mLogger && mLogger->shouldLog(level);
}
void JsLogger::flush() const {
    if (mLogger) {
        mLogger->flush();
    }
}

auto PluginManagerApi::list() const -> std::vector<PluginListDto> {
    std::vector<PluginListDto> out;
    if (mState == nullptr) {
        return out;
    }
    std::vector<std::shared_ptr<Plugin::JsPlugin>> snapshot;
    {
        std::lock_guard lock(mState->mMutex);
        snapshot = mState->mQueue;
    }
    for (const auto& plugin: snapshot) {
        if (!plugin) {
            continue;
        }
        PluginListDto dto;
        dto.name = std::string(plugin->name());
        if (plugin->mainEntry()) {
            dto.main = plugin->mainEntry()->string();
        }
        if (plugin->preloadEntry()) {
            dto.preload = plugin->preloadEntry()->string();
        }
        if (plugin->rendererEntry()) {
            dto.renderer = plugin->rendererEntry()->string();
        }
        out.push_back(std::move(dto));
    }
    return out;
}

auto PluginManagerApi::scan() const -> std::vector<PluginScanDto> {
    std::vector<PluginScanDto> out;
    for (const auto& [name, type, version, author, description, passive, loaded, disabled]:
         Plugin::PluginManager::scan()) {
        PluginScanDto dto;
        dto.name = name;
        dto.type = type;
        if (version) {
            dto.version = version->toString();
        }
        if (!author.empty()) {
            dto.author = author;
        }
        if (!description.empty()) {
            dto.description = description;
        }
        dto.passive  = passive;
        dto.loaded   = loaded;
        dto.disabled = disabled;
        if (loaded) {
            const auto colon = name.find(':');
            const auto bare =
                    colon == std::string::npos ? std::string_view{name} : std::string_view{name}.substr(colon + 1);
            if (const auto plugin = Plugin::PluginManager::getPlugin(bare)) {
                const auto native = std::dynamic_pointer_cast<Plugin::NativePlugin>(plugin);
                dto.unloadable    = native ? native->hasUnloadHandler() : plugin->isUnloadable();
                dto.builtin       = plugin->isBuiltin();
            }
        }
        out.push_back(std::move(dto));
    }
    return out;
}

bool PluginManagerApi::load(const std::string& name) const {
    return Plugin::PluginManager::loadPlugin(name).has_value();
}
bool PluginManagerApi::unload(const std::string& name) const {
    return Plugin::PluginManager::unloadPlugin(name).has_value();
}
bool PluginManagerApi::reload(const std::string& name) const {
    return Plugin::PluginManager::reloadPlugin(name).has_value();
}
bool PluginManagerApi::enable(const std::string& name) const {
    return Plugin::PluginManager::enablePlugin(name).has_value();
}
bool PluginManagerApi::disable(const std::string& name) const {
    return Plugin::PluginManager::disablePlugin(name).has_value();
}
bool PluginManagerApi::isDisabled(const std::string& name) const {
    return Plugin::PluginManager::isPluginDisabled(name);
}

auto PluginManagerApi::loadWithResult(const std::string& name) const -> PluginActionResultDto {
    if (const auto result = Plugin::PluginManager::loadPlugin(name); !result) {
        return {.ok = false, .error = result.error().message};
    }
    return {.ok = true};
}

auto PluginManagerApi::unloadWithResult(const std::string& name) const -> PluginActionResultDto {
    if (const auto result = Plugin::PluginManager::unloadPlugin(name); !result) {
        return {.ok = false, .error = result.error().message};
    }
    return {.ok = true};
}

auto PluginManagerApi::reloadWithResult(const std::string& name) const -> PluginActionResultDto {
    if (const auto result = Plugin::PluginManager::reloadPlugin(name); !result) {
        return {.ok = false, .error = result.error().message};
    }
    return {.ok = true};
}

auto PluginManagerApi::enableWithResult(const std::string& name) const -> PluginActionResultDto {
    if (const auto result = Plugin::PluginManager::enablePlugin(name); !result) {
        return {.ok = false, .error = result.error().message};
    }
    return {.ok = true};
}

auto PluginManagerApi::disableWithResult(const std::string& name) const -> PluginActionResultDto {
    if (const auto result = Plugin::PluginManager::disablePlugin(name); !result) {
        return {.ok = false, .error = result.error().message};
    }
    return {.ok = true};
}

auto PluginManagerApi::rescanWithResult() const -> PluginActionResultDto {
    const auto result = Plugin::PluginManager::rescan();
    if (!result) {
        return {.ok = false, .error = result.error().message};
    }
    return {.ok = true, .count = static_cast<double>(result.value())};
}

bool PluginManagerApi::registerLoader(std::string id, const PluginLoaderConfigDto& config) const {
    if (mState == nullptr || id.empty()) {
        return false;
    }
    if (!mState->registerLoaderCallbacks(id, config)) {
        return false;
    }
    if (const auto result =
                Plugin::PluginManager::registerLoader(std::make_shared<JsPluginLoader>(mState->selfCell(), id));
        !result) {
        mState->unregisterLoaderCallbacks(id);
        return false;
    }
    return true;
}

bool PluginManagerApi::unregisterLoader(std::string id) const {
    if (mState == nullptr) {
        return false;
    }
    const auto result = Plugin::PluginManager::unregisterLoader(id);
    if (result) {
        mState->unregisterLoaderCallbacks(id);
    }
    return result.has_value();
}

} // namespace CloverNT::Core::Modules::bridge
