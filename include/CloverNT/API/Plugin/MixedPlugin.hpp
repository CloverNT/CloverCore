#pragma once
#include <filesystem>
#include <memory>
#include <span>
#include <vector>

#include <CloverNT/API/Macros.hpp>
#include <CloverNT/API/Plugin/JsPlugin.hpp>
#include <CloverNT/API/Plugin/NativePlugin.hpp>
#include <CloverNT/API/Plugin/Plugin.hpp>

namespace CloverNT::Core::Modules {
class PluginRuntime;
} // namespace CloverNT::Core::Modules

namespace CloverNT::Plugin {

class CloverNT_API MixedPlugin : public Plugin {
public:
    MixedPlugin(Manifest manifest, std::filesystem::path directory, bool unloadable = false);
    ~MixedPlugin() override;

    [[nodiscard]] auto directory() const noexcept -> std::filesystem::path const&;
    [[nodiscard]] auto subPlugins() const noexcept -> std::span<PluginPtr const>;
    [[nodiscard]] auto nativeUnits() const -> std::vector<NativePluginPtr>;
    [[nodiscard]] auto jsUnits() const -> std::vector<JsPluginPtr>;

private:
    std::filesystem::path  mDirectory;
    std::vector<PluginPtr> mSubPlugins;

    friend class PluginManager;
    friend class Core::Modules::PluginRuntime;
};

using MixedPluginPtr = std::shared_ptr<MixedPlugin>;

} // namespace CloverNT::Plugin
