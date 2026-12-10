#pragma once
#include <CloverNT/API/HostEnv.hpp>
#include <CloverNT/API/Logger.hpp>
#include <CloverNT/API/Plugin/PluginLoader.hpp>
#include <CloverNT/Core/Bindings/Common.hpp>

#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <variant>
#include <vector>

namespace CloverNT::Core::Modules::bridge {

using CloverNT::LogLevel;

using HostEnvDto = Host::EnvironmentInfo;

class JsLogger : public Alka::Trackable {
public:
    explicit JsLogger(std::shared_ptr<Logger> logger) noexcept : mLogger(std::move(logger)) {}

    void debug(const std::string& message) const;
    void info(const std::string& message) const;
    void warn(const std::string& message) const;
    void error(const std::string& message) const;
    void fatal(const std::string& message) const;
    void log(LogLevel level, std::string message) const;

    void setTitle(const std::string& title) const;
    void setMinLevel(LogLevel level) const;
    void setOutputConsole(bool enabled) const;
    void setOutputColor(bool enabled) const;
    void setLogFile(const std::string& filePath) const;

    [[nodiscard]] auto title() const -> std::string;
    [[nodiscard]] auto minLevel() const -> LogLevel;
    [[nodiscard]] bool shouldLog(LogLevel level) const;
    void               flush() const;

private:
    std::shared_ptr<Logger> mLogger;
};

struct PluginListDto {
    std::string                name;
    std::optional<std::string> main;
    std::optional<std::string> preload;
    std::optional<std::string> renderer;
};

struct PluginScanDto {
    std::string                name;
    std::string                type;
    std::optional<std::string> version;
    std::optional<std::string> author;
    std::optional<std::string> description;
    bool                       passive{};
    bool                       loaded{};
    bool                       disabled{};
    bool                       unloadable{};
    bool                       builtin{};
};

struct PluginActionResultDto {
    bool                       ok{};
    std::optional<std::string> error{};
    double                     count{};
};

struct GuardSetResultDto {
    std::int32_t                                status{};
    std::variant<std::uint32_t, std::nullptr_t> lockedMask{nullptr};
};

struct PluginUnitDescriptorDto {
    std::string                                     pluginName;
    std::string                                     unitId;
    std::string                                     ownerKey;
    std::string                                     type;
    std::string                                     directory;
    std::optional<std::string>                      entry;
    std::optional<std::string>                      preloadEntry;
    std::optional<std::string>                      rendererEntry;
    std::optional<std::string>                      platform;
    std::map<std::string, std::string, std::less<>> extraInfo;

    [[nodiscard]] static auto fromNative(const Plugin::PluginUnitDescriptor& unit) -> PluginUnitDescriptorDto {
        return PluginUnitDescriptorDto{
                .pluginName    = unit.pluginName,
                .unitId        = unit.unitId,
                .ownerKey      = unit.ownerKey,
                .type          = unit.type,
                .directory     = unit.directory.string(),
                .entry         = unit.entry.empty() ? std::nullopt : std::optional{unit.entry},
                .preloadEntry  = unit.preloadEntry,
                .rendererEntry = unit.rendererEntry,
                .platform      = unit.platform,
                .extraInfo     = unit.extraInfo,
        };
    }
};

struct PluginLifecycleResultDto {
    bool                       ok{};
    std::optional<std::string> error{};
};

struct PluginLoaderConfigDto {
    std::string                                                                      id;
    Alka::Function<PluginLifecycleResultDto(std::string)>                            load;
    Alka::Function<PluginLifecycleResultDto(std::string)>                            unload;
    Alka::Function<PluginLifecycleResultDto(std::string)>                            reload;
    std::optional<Alka::Function<PluginLifecycleResultDto(PluginUnitDescriptorDto)>> loadUnit;
    std::optional<Alka::Function<PluginLifecycleResultDto(PluginUnitDescriptorDto)>> unloadUnit;
    std::optional<Alka::Function<PluginLifecycleResultDto(PluginUnitDescriptorDto)>> reloadUnit;
};

class PluginManagerApi : public Alka::Trackable {
public:
    explicit PluginManagerApi(JsRuntime::State* state) noexcept : mState(state) {}

    [[nodiscard]] auto list() const -> std::vector<PluginListDto>;
    [[nodiscard]] auto scan() const -> std::vector<PluginScanDto>;
    [[nodiscard]] bool load(const std::string& name) const;
    [[nodiscard]] bool unload(const std::string& name) const;
    [[nodiscard]] bool reload(const std::string& name) const;
    [[nodiscard]] bool enable(const std::string& name) const;
    [[nodiscard]] bool disable(const std::string& name) const;
    [[nodiscard]] bool isDisabled(const std::string& name) const;
    [[nodiscard]] auto loadWithResult(const std::string& name) const -> PluginActionResultDto;
    [[nodiscard]] auto unloadWithResult(const std::string& name) const -> PluginActionResultDto;
    [[nodiscard]] auto reloadWithResult(const std::string& name) const -> PluginActionResultDto;
    [[nodiscard]] auto enableWithResult(const std::string& name) const -> PluginActionResultDto;
    [[nodiscard]] auto disableWithResult(const std::string& name) const -> PluginActionResultDto;
    [[nodiscard]] auto rescanWithResult() const -> PluginActionResultDto;
    [[nodiscard]] bool registerLoader(std::string id, const PluginLoaderConfigDto& config) const;
    [[nodiscard]] bool unregisterLoader(std::string id) const;

private:
    JsRuntime::State* mState;
};

} // namespace CloverNT::Core::Modules::bridge

template <>
struct Alka::Bind<CloverNT::Host::EnvironmentInfo> : Record<CloverNT::Host::EnvironmentInfo, "HostEnvironment"> {
    using T                       = CloverNT::Host::EnvironmentInfo;
    static constexpr auto doc     = "Runtime environment metadata shared across desktop and headless hosts.";
    static constexpr auto members = Alka::members(Alka::prop<&T::mode>(readonly),
                                                  Alka::prop<&T::hasUI>(readonly),
                                                  Alka::prop<&T::platform>(readonly),
                                                  Alka::prop<&T::arch>(readonly),
                                                  Alka::prop<&T::qqVersion>(readonly),
                                                  Alka::prop<&T::buildId>(readonly),
                                                  Alka::prop<&T::coreDir>(readonly),
                                                  Alka::prop<&T::pluginsDir>(readonly),
                                                  Alka::prop<&T::configDir>(readonly),
                                                  Alka::prop<&T::dataDir>(readonly),
                                                  Alka::prop<&T::logsDir>(readonly),
                                                  Alka::prop<&T::appDir>(readonly),
                                                  Alka::prop<&T::nodeVersion>(readonly),
                                                  Alka::prop<&T::uvVersion>(readonly));
};

template <>
struct Alka::Bind<CloverNT::Core::Modules::bridge::JsLogger>
    : Class<CloverNT::Core::Modules::bridge::JsLogger, "Logger"> {
    using L                       = CloverNT::Core::Modules::bridge::JsLogger;
    static constexpr auto doc     = "A scoped logger.";
    static constexpr auto members = Alka::members(Alka::method<&L::debug>(arg("message")),
                                                  Alka::method<&L::info>(arg("message")),
                                                  Alka::method<&L::warn>(arg("message")),
                                                  Alka::method<&L::error>(arg("message")),
                                                  Alka::method<&L::fatal>(arg("message")),
                                                  Alka::method<&L::log>(arg("level"), arg("message")),
                                                  Alka::method<&L::setTitle>(arg("title")),
                                                  Alka::method<&L::setMinLevel>(arg("level")),
                                                  Alka::method<&L::setOutputConsole>(arg("enabled")),
                                                  Alka::method<&L::setOutputColor>(arg("enabled")),
                                                  Alka::method<&L::setLogFile>(arg("filePath")),
                                                  Alka::method<&L::title>(),
                                                  Alka::method<&L::minLevel>(),
                                                  Alka::method<&L::shouldLog>(arg("level")),
                                                  Alka::method<&L::flush>());
};

template <>
struct Alka::Bind<CloverNT::Core::Modules::bridge::PluginManagerApi>
    : Class<CloverNT::Core::Modules::bridge::PluginManagerApi, "PluginManager"> {
    using P                       = CloverNT::Core::Modules::bridge::PluginManagerApi;
    static constexpr auto doc     = "Manages CloverNT plugins.";
    static constexpr auto members = Alka::members(Alka::method<&P::list>(),
                                                  Alka::method<&P::scan>(),
                                                  Alka::method<&P::load>(arg("name")),
                                                  Alka::method<&P::unload>(arg("name")),
                                                  Alka::method<&P::reload>(arg("name")),
                                                  Alka::method<&P::enable>(arg("name")),
                                                  Alka::method<&P::disable>(arg("name")),
                                                  Alka::method<&P::isDisabled>(arg("name")),
                                                  Alka::method<&P::loadWithResult>(arg("name")),
                                                  Alka::method<&P::unloadWithResult>(arg("name")),
                                                  Alka::method<&P::reloadWithResult>(arg("name")),
                                                  Alka::method<&P::enableWithResult>(arg("name")),
                                                  Alka::method<&P::disableWithResult>(arg("name")),
                                                  Alka::method<&P::rescanWithResult>(),
                                                  Alka::method<&P::registerLoader>(arg("id"), arg("config")),
                                                  Alka::method<&P::unregisterLoader>(arg("id")));
};

template <>
struct Alka::Bind<CloverNT::Core::Modules::bridge::PluginListDto>
    : Record<CloverNT::Core::Modules::bridge::PluginListDto, "PluginListing"> {
    using T                       = CloverNT::Core::Modules::bridge::PluginListDto;
    static constexpr auto doc     = "A loaded plugin's entry points.";
    static constexpr auto members = Alka::members(Alka::prop<&T::name>(readonly),
                                                  Alka::prop<&T::main>(readonly),
                                                  Alka::prop<&T::preload>(readonly),
                                                  Alka::prop<&T::renderer>(readonly));
};

template <>
struct Alka::Bind<CloverNT::Core::Modules::bridge::PluginScanDto>
    : Record<CloverNT::Core::Modules::bridge::PluginScanDto, "PluginScan"> {
    using T                       = CloverNT::Core::Modules::bridge::PluginScanDto;
    static constexpr auto doc     = "A discovered plugin (whether or not loaded).";
    static constexpr auto members = Alka::members(Alka::prop<&T::name>(readonly),
                                                  Alka::prop<&T::type>(readonly),
                                                  Alka::prop<&T::version>(readonly),
                                                  Alka::prop<&T::author>(readonly),
                                                  Alka::prop<&T::description>(readonly),
                                                  Alka::prop<&T::passive>(readonly),
                                                  Alka::prop<&T::loaded>(readonly),
                                                  Alka::prop<&T::disabled>(readonly),
                                                  Alka::prop<&T::unloadable>(readonly),
                                                  Alka::prop<&T::builtin>(readonly));
};

template <>
struct Alka::Bind<CloverNT::Core::Modules::bridge::PluginActionResultDto>
    : Record<CloverNT::Core::Modules::bridge::PluginActionResultDto, "PluginActionResult"> {
    using T                       = CloverNT::Core::Modules::bridge::PluginActionResultDto;
    static constexpr auto doc     = "Result of a plugin lifecycle or rescan operation.";
    static constexpr auto members = Alka::members(
            Alka::prop<&T::ok>(readonly), Alka::prop<&T::error>(readonly), Alka::prop<&T::count>(readonly));
};

template <>
struct Alka::Bind<CloverNT::Core::Modules::bridge::GuardSetResultDto>
    : Record<CloverNT::Core::Modules::bridge::GuardSetResultDto, "GuardSetResult"> {
    using T                   = CloverNT::Core::Modules::bridge::GuardSetResultDto;
    static constexpr auto doc = "Result of toggling an ApiGuard / PatchGuard family mask.";
    static constexpr auto members =
            Alka::members(Alka::prop<&T::status>(readonly), Alka::prop<&T::lockedMask>(readonly));
};

template <>
struct Alka::Bind<CloverNT::Core::Modules::bridge::PluginUnitDescriptorDto>
    : Record<CloverNT::Core::Modules::bridge::PluginUnitDescriptorDto, "CloverPluginUnitDescriptor"> {
    using T                       = CloverNT::Core::Modules::bridge::PluginUnitDescriptorDto;
    static constexpr auto doc     = "Describes one unit inside a `type=\"mixed\"` plugin.";
    static constexpr auto members = Alka::members(Alka::prop<&T::pluginName>(readonly),
                                                  Alka::prop<&T::unitId>(readonly),
                                                  Alka::prop<&T::ownerKey>(readonly),
                                                  Alka::prop<&T::type>(readonly),
                                                  Alka::prop<&T::directory>(readonly),
                                                  Alka::prop<&T::entry>(readonly),
                                                  Alka::prop<&T::preloadEntry>(readonly),
                                                  Alka::prop<&T::rendererEntry>(readonly),
                                                  Alka::prop<&T::platform>(readonly),
                                                  Alka::prop<&T::extraInfo>(readonly));
};

template <>
struct Alka::Bind<CloverNT::Core::Modules::bridge::PluginLifecycleResultDto>
    : Record<CloverNT::Core::Modules::bridge::PluginLifecycleResultDto, "CloverPluginLifecycleResult"> {
    using T                       = CloverNT::Core::Modules::bridge::PluginLifecycleResultDto;
    static constexpr auto doc     = "Result returned by a plugin loader lifecycle callback.";
    static constexpr auto members = Alka::members(Alka::prop<&T::ok>(), Alka::prop<&T::error>());
};

template <>
struct Alka::Bind<CloverNT::Core::Modules::bridge::PluginLoaderConfigDto>
    : Record<CloverNT::Core::Modules::bridge::PluginLoaderConfigDto, "CloverPluginLoaderConfig"> {
    using T                       = CloverNT::Core::Modules::bridge::PluginLoaderConfigDto;
    static constexpr auto doc     = "Config accepted by `PluginManager.registerLoader`.";
    static constexpr auto members = Alka::members(Alka::prop<&T::id>(),
                                                  Alka::prop<&T::load>(),
                                                  Alka::prop<&T::unload>(),
                                                  Alka::prop<&T::reload>(),
                                                  Alka::prop<&T::loadUnit>(),
                                                  Alka::prop<&T::unloadUnit>(),
                                                  Alka::prop<&T::reloadUnit>());
};
