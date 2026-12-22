#pragma once

#include <filesystem>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <string_view>

#include <CloverNT/API/Expected.hpp>

namespace CloverNT::Plugin {

struct PluginUnitDescriptor {
    std::string                                     pluginName;
    std::string                                     unitId;
    std::string                                     ownerKey;
    std::string                                     type;
    std::filesystem::path                           directory;
    std::string                                     entry;
    std::optional<std::string>                      preloadEntry;
    std::optional<std::string>                      rendererEntry;
    std::optional<std::string>                      format;
    std::optional<std::string>                      platform;
    std::map<std::string, std::string, std::less<>> extraInfo;
};

class PluginLoader {
public:
    virtual ~PluginLoader() = default;

    [[nodiscard]] virtual auto id() const -> std::string_view = 0;

    [[nodiscard]] virtual auto load(std::string_view name) -> Expected<void>   = 0;
    [[nodiscard]] virtual auto unload(std::string_view name) -> Expected<void> = 0;
    [[nodiscard]] virtual auto reload(std::string_view name) -> Expected<void> = 0;

    [[nodiscard]] virtual bool supportsSubPlugin() const noexcept {
        return false;
    }

    [[nodiscard]] virtual auto loadUnit(PluginUnitDescriptor const&) -> Expected<void> {
        return Unexpected(MakeError(ErrorCategory::Plugin,
                                    CommonErrorCode::Unsupported,
                                    "loader '" + std::string(id()) + "' does not support mixed sub-plugins"));
    }

    [[nodiscard]] virtual auto unloadUnit(PluginUnitDescriptor const&) -> Expected<void> {
        return Unexpected(MakeError(ErrorCategory::Plugin,
                                    CommonErrorCode::Unsupported,
                                    "loader '" + std::string(id()) + "' does not support mixed sub-plugins"));
    }

    [[nodiscard]] virtual auto reloadUnit(PluginUnitDescriptor const& unit) -> Expected<void> {
        if (auto unloaded = unloadUnit(unit); !unloaded) {
            return unloaded;
        }
        return loadUnit(unit);
    }
};

} // namespace CloverNT::Plugin
