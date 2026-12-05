#pragma once
#include <CloverNT/Core/Bindings/Common.hpp>

#include <optional>
#include <string>
#include <utility>
#include <variant>

namespace CloverNT::Core::Modules::bridge {

struct BridgeExposeOptionsDto {
    std::optional<JsVisibility> visibility;
    std::optional<bool>         overwrite;
};

struct BridgeHandleOptionsDto {
    std::optional<JsVisibility>      visibility;
    std::optional<JsExposure>        exposure;
    std::optional<JsExecutionPolicy> execution;
    std::optional<bool>              overwrite;
    std::optional<bool>              wire;
};

struct BridgeStreamOptionsDto {
    std::optional<JsVisibility>     visibility;
    std::optional<JsExposure>       exposure;
    std::optional<double>           capacity;
    std::optional<double>           maxBatchSize;
    std::optional<JsOverflowPolicy> overflow;
    std::optional<bool>             overwrite;
};

struct BridgeSharedMemoryOptionsDto {
    std::optional<JsVisibility> visibility;
    std::optional<bool>         create;
};

class BridgePeerApi : public Alka::Trackable {
public:
    BridgePeerApi(JsRuntime::State* state, std::string callerOwner, std::string targetPlugin) noexcept
        : mState(state), mCallerOwner(std::move(callerOwner)), mTargetPlugin(std::move(targetPlugin)) {}

    [[nodiscard]] bool has(std::string name) const;
    [[nodiscard]] auto get(const Alka::CallInfo& call, std::string name) const -> Alka::Value;
    [[nodiscard]] auto call(const Alka::CallInfo& call, std::string name, Alka::Rest<Alka::Value> args) const
            -> JsPromiseAny;
    [[nodiscard]] auto callSync(const Alka::CallInfo& call, std::string name, Alka::Rest<Alka::Value> args) const
            -> Alka::Value;
    [[nodiscard]] auto callWire(const Alka::CallInfo& call, std::string name, JsBytesView frame) const
            -> JsPromiseBytes;
    [[nodiscard]] auto callWireSync(const Alka::CallInfo& call, std::string name, JsBytesView frame) const
            -> JsBytesView;
    void               pushStream(const Alka::CallInfo& call, std::string name, Alka::Value item) const;
    [[nodiscard]] auto subscribe(std::string name, JsStreamBatchCallback onBatch) const -> double;
    [[nodiscard]] bool unsubscribe(double id) const;
    [[nodiscard]] auto sharedMemory(const Alka::CallInfo&                       call,
                                    std::string                                 name,
                                    double                                      byteLength = 0.0,
                                    std::optional<BridgeSharedMemoryOptionsDto> options    = std::nullopt) const
            -> JsSharedArrayBuffer;

private:
    JsRuntime::State* mState;
    std::string       mCallerOwner;
    std::string       mTargetPlugin;
};

class BridgeApi : public Alka::Trackable {
public:
    BridgeApi(JsRuntime::State* state, std::string ownerName) noexcept
        : mState(state), mOwnerName(std::move(ownerName)) {}

    void               expose(const Alka::CallInfo&                 call,
                              std::string                           name,
                              Alka::Value                           value,
                              std::optional<BridgeExposeOptionsDto> options = std::nullopt);
    [[nodiscard]] bool unexpose(std::string name);
    [[nodiscard]] bool has(std::string name) const;
    [[nodiscard]] auto get(const Alka::CallInfo& call, std::string name) const -> Alka::Value;

    [[nodiscard]] auto handle(std::string                           name,
                              JsEventCallback                       callback,
                              std::optional<BridgeHandleOptionsDto> options = std::nullopt) -> double;
    [[nodiscard]] bool unhandle(std::variant<double, std::string> idOrName);
    [[nodiscard]] auto call(const Alka::CallInfo& call, std::string name, Alka::Rest<Alka::Value> args) const
            -> JsPromiseAny;
    [[nodiscard]] auto callSync(const Alka::CallInfo& call, std::string name, Alka::Rest<Alka::Value> args) const
            -> Alka::Value;
    [[nodiscard]] auto callWire(const Alka::CallInfo& call, std::string name, JsBytesView frame) const
            -> JsPromiseBytes;
    [[nodiscard]] auto callWireSync(const Alka::CallInfo& call, std::string name, JsBytesView frame) const
            -> JsBytesView;

    void               createStream(std::string name, std::optional<BridgeStreamOptionsDto> options = std::nullopt);
    void               pushStream(const Alka::CallInfo& call, std::string name, Alka::Value item) const;
    [[nodiscard]] bool closeStream(std::string name);
    [[nodiscard]] auto subscribe(std::string name, JsStreamBatchCallback onBatch) const -> double;
    [[nodiscard]] bool unsubscribe(double id) const;

    [[nodiscard]] auto sharedMemory(const Alka::CallInfo&                       call,
                                    std::string                                 name,
                                    double                                      byteLength = 0.0,
                                    std::optional<BridgeSharedMemoryOptionsDto> options    = std::nullopt) const
            -> JsSharedArrayBuffer;

    [[nodiscard]] auto peer(std::string pluginName) -> BridgePeerApi*;

private:
    JsRuntime::State* mState;
    std::string       mOwnerName;
};

} // namespace CloverNT::Core::Modules::bridge

template <>
struct Alka::Bind<CloverNT::Core::Modules::bridge::BridgeExposeOptionsDto>
    : Record<CloverNT::Core::Modules::bridge::BridgeExposeOptionsDto, "BridgeExposeOptions"> {
    using T                       = CloverNT::Core::Modules::bridge::BridgeExposeOptionsDto;
    static constexpr auto doc     = "Options for exposing a value or service on CloverNT Bridge.";
    static constexpr auto members = Alka::members(Alka::prop<&T::visibility>(), Alka::prop<&T::overwrite>());
};

template <>
struct Alka::Bind<CloverNT::Core::Modules::bridge::BridgeHandleOptionsDto>
    : Record<CloverNT::Core::Modules::bridge::BridgeHandleOptionsDto, "BridgeHandleOptions"> {
    using T                       = CloverNT::Core::Modules::bridge::BridgeHandleOptionsDto;
    static constexpr auto doc     = "Options for registering an RPC endpoint on CloverNT Bridge.";
    static constexpr auto members = Alka::members(Alka::prop<&T::visibility>(),
                                                  Alka::prop<&T::exposure>(),
                                                  Alka::prop<&T::execution>(),
                                                  Alka::prop<&T::overwrite>(),
                                                  Alka::prop<&T::wire>());
};

template <>
struct Alka::Bind<CloverNT::Core::Modules::bridge::BridgeStreamOptionsDto>
    : Record<CloverNT::Core::Modules::bridge::BridgeStreamOptionsDto, "BridgeStreamOptions"> {
    using T                       = CloverNT::Core::Modules::bridge::BridgeStreamOptionsDto;
    static constexpr auto doc     = "Options for creating a bounded MPSC stream on CloverNT Bridge.";
    static constexpr auto members = Alka::members(Alka::prop<&T::visibility>(),
                                                  Alka::prop<&T::exposure>(),
                                                  Alka::prop<&T::capacity>(),
                                                  Alka::prop<&T::maxBatchSize>(),
                                                  Alka::prop<&T::overflow>(),
                                                  Alka::prop<&T::overwrite>());
};

template <>
struct Alka::Bind<CloverNT::Core::Modules::bridge::BridgeSharedMemoryOptionsDto>
    : Record<CloverNT::Core::Modules::bridge::BridgeSharedMemoryOptionsDto, "BridgeSharedMemoryOptions"> {
    using T                       = CloverNT::Core::Modules::bridge::BridgeSharedMemoryOptionsDto;
    static constexpr auto doc     = "Options for opening or creating named shared memory on CloverNT Bridge.";
    static constexpr auto members = Alka::members(Alka::prop<&T::visibility>(), Alka::prop<&T::create>());
};

template <>
struct Alka::Bind<CloverNT::Core::Modules::bridge::BridgePeerApi>
    : Class<CloverNT::Core::Modules::bridge::BridgePeerApi, "BridgePeer"> {
    using P                   = CloverNT::Core::Modules::bridge::BridgePeerApi;
    static constexpr auto doc = "Cross-plugin Bridge handle scoped to a target plugin's public namespace.";
    static constexpr auto members =
            Alka::members(Alka::method<&P::has>(arg("name")),
                          Alka::method<&P::get>(arg("name")),
                          Alka::method<&P::call>(arg("name"), arg("args")),
                          Alka::method<&P::callSync>(arg("name"), arg("args")),
                          Alka::method<&P::callWire>(arg("name"), arg("frame")),
                          Alka::method<&P::callWireSync>(arg("name"), arg("frame")),
                          Alka::method<&P::pushStream>(arg("name"), arg("item")),
                          Alka::method<&P::subscribe>(arg("name"), arg("onBatch")),
                          Alka::method<&P::unsubscribe>(arg("id")),
                          Alka::method<&P::sharedMemory>(arg("name"), arg("byteLength") = 0.0, arg("options")));
};

template <>
struct Alka::Bind<CloverNT::Core::Modules::bridge::BridgeApi>
    : Class<CloverNT::Core::Modules::bridge::BridgeApi, "Bridge"> {
    using B = CloverNT::Core::Modules::bridge::BridgeApi;
    static constexpr auto doc =
            "High-performance C++ <-> JS data transport, RPC, bounded MPSC streams, and SharedArrayBuffer bridge.";
    static constexpr auto members =
            Alka::members(Alka::method<&B::expose>(arg("name"), arg("value"), arg("options")),
                          Alka::method<&B::unexpose>(arg("name")),
                          Alka::method<&B::has>(arg("name")),
                          Alka::method<&B::get>(arg("name")),
                          Alka::method<&B::handle>(arg("name"), arg("callback"), arg("options")),
                          Alka::method<&B::unhandle>(arg("idOrName")),
                          Alka::method<&B::call>(arg("name"), arg("args")),
                          Alka::method<&B::callSync>(arg("name"), arg("args")),
                          Alka::method<&B::callWire>(arg("name"), arg("frame")),
                          Alka::method<&B::callWireSync>(arg("name"), arg("frame")),
                          Alka::method<&B::createStream>(arg("name"), arg("options")),
                          Alka::method<&B::pushStream>(arg("name"), arg("item")),
                          Alka::method<&B::closeStream>(arg("name")),
                          Alka::method<&B::subscribe>(arg("name"), arg("onBatch")),
                          Alka::method<&B::unsubscribe>(arg("id")),
                          Alka::method<&B::sharedMemory>(arg("name"), arg("byteLength") = 0.0, arg("options")),
                          Alka::method<&B::peer>(arg("pluginName")));
};
