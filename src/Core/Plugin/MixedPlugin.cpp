#include <CloverNT/API/Plugin/MixedPlugin.hpp>

#include <utility>

namespace CloverNT::Plugin {

MixedPlugin::MixedPlugin(Manifest manifest, std::filesystem::path directory, const bool unloadable)
    : Plugin(std::move(manifest), unloadable), mDirectory(std::move(directory)) {}

MixedPlugin::~MixedPlugin() = default;

auto MixedPlugin::directory() const noexcept -> std::filesystem::path const& {
    return mDirectory;
}

auto MixedPlugin::subPlugins() const noexcept -> std::span<PluginPtr const> {
    return mSubPlugins;
}

auto MixedPlugin::nativeUnits() const -> std::vector<NativePluginPtr> {
    std::vector<NativePluginPtr> out;
    for (auto const& sub: mSubPlugins) {
        if (auto native = std::dynamic_pointer_cast<NativePlugin>(sub)) {
            out.push_back(std::move(native));
        }
    }
    return out;
}

auto MixedPlugin::jsUnits() const -> std::vector<JsPluginPtr> {
    std::vector<JsPluginPtr> out;
    for (auto const& sub: mSubPlugins) {
        if (auto js = std::dynamic_pointer_cast<JsPlugin>(sub)) {
            out.push_back(std::move(js));
        }
    }
    return out;
}

} // namespace CloverNT::Plugin
