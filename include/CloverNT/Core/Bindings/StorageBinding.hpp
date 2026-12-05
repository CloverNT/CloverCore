#pragma once

#include <CloverNT/API/Storage/PluginConfig.hpp>
#include <CloverNT/API/Storage/PluginStorage.hpp>
#include <CloverNT/Core/Bindings/Common.hpp>

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace CloverNT::Core::Modules::bridge {

class PluginStorageApi : public Alka::Trackable {
public:
    explicit PluginStorageApi(std::shared_ptr<Storage::PluginStorage> storage) noexcept
        : mStorage(std::move(storage)) {}

    [[nodiscard]] auto filePath() const -> std::string;
    [[nodiscard]] bool has(std::string key) const;
    [[nodiscard]] auto keys() const -> std::vector<std::string>;
    [[nodiscard]] auto get(const Alka::CallInfo&      call,
                           std::string                key,
                           std::optional<Alka::Value> fallback = std::nullopt) const -> Alka::Value;
    void               set(const Alka::CallInfo& call, std::string key, Alka::Value value);
    [[nodiscard]] bool remove(std::string key);
    void               clear();
    void               reload();
    void               flush();

private:
    std::shared_ptr<Storage::PluginStorage> mStorage;
};

class PluginConfigApi : public Alka::Trackable {
public:
    PluginConfigApi(std::shared_ptr<Storage::RawPluginConfig> config,
                    std::optional<Reflect::BridgeValue>       defaults = std::nullopt) noexcept
        : mConfig(std::move(config)), mDefaults(std::move(defaults)) {}

    void setDefaults(Reflect::BridgeValue defaults);

    [[nodiscard]] auto filePath() const -> std::string;
    [[nodiscard]] auto all(const Alka::CallInfo& call) const -> Alka::Value;
    [[nodiscard]] auto get(const Alka::CallInfo&      call,
                           std::string                key,
                           std::optional<Alka::Value> fallback = std::nullopt) const -> Alka::Value;
    void               set(const Alka::CallInfo& call, std::string key, Alka::Value value);
    void               patch(const Alka::CallInfo& call, Alka::Value partial);
    void               reload();
    void               save();

private:
    std::shared_ptr<Storage::RawPluginConfig> mConfig;
    std::optional<Reflect::BridgeValue>       mDefaults;
};

} // namespace CloverNT::Core::Modules::bridge

template <>
struct Alka::Bind<CloverNT::Core::Modules::bridge::PluginStorageApi>
    : Class<CloverNT::Core::Modules::bridge::PluginStorageApi, "PluginStorage"> {
    using S                       = CloverNT::Core::Modules::bridge::PluginStorageApi;
    static constexpr auto doc     = "Persistent atomic JSON key-value storage scoped to a plugin.";
    static constexpr auto members = Alka::members(Alka::prop<"path", &S::filePath>(readonly),
                                                  Alka::method<&S::has>(arg("key")),
                                                  Alka::method<&S::keys>(),
                                                  Alka::method<&S::get>(arg("key"), arg("fallback")),
                                                  Alka::method<&S::set>(arg("key"), arg("value")),
                                                  Alka::method<"delete", &S::remove>(arg("key")),
                                                  Alka::method<&S::remove>(arg("key")),
                                                  Alka::method<&S::clear>(),
                                                  Alka::method<&S::reload>(),
                                                  Alka::method<&S::flush>());
};

template <>
struct Alka::Bind<CloverNT::Core::Modules::bridge::PluginConfigApi>
    : Class<CloverNT::Core::Modules::bridge::PluginConfigApi, "PluginConfig"> {
    using C                       = CloverNT::Core::Modules::bridge::PluginConfigApi;
    static constexpr auto doc     = "Persistent JSON configuration store scoped to a plugin.";
    static constexpr auto members = Alka::members(Alka::prop<"path", &C::filePath>(readonly),
                                                  Alka::method<&C::all>(),
                                                  Alka::method<&C::get>(arg("key"), arg("fallback")),
                                                  Alka::method<&C::set>(arg("key"), arg("value")),
                                                  Alka::method<&C::patch>(arg("partial")),
                                                  Alka::method<&C::reload>(),
                                                  Alka::method<&C::save>());
};
