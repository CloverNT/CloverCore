#pragma once

#include <CloverNT/Core/Bindings/Common.hpp>

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace CloverNT::Core::Bindings {

struct JsHookStatusDto {
    bool        ready{false};
    bool        compilerHooked{false};
    bool        completeSizeTable{false};
    double      calibratedSemantics{0.0};
    double      trackedScripts{0.0};
    double      hookedSfis{0.0};
    double      activeDetours{0.0};
    double      activePatches{0.0};
    double      activeWatches{0.0};
    std::string abiSummary;
};

struct JsHookFunctionDto {
    std::string                           scriptName;
    double                                arity{0.0};
    double                                bytecodeSize{0.0};
    bool                                  isStrict{false};
    bool                                  isArrow{false};
    bool                                  isAsync{false};
    bool                                  isGenerator{false};
    bool                                  isAsyncGenerator{false};
    std::vector<std::string>              strings;
    std::vector<std::string>              propReads;
    std::vector<std::string>              propWrites;
    std::vector<std::string>              calls;
    std::vector<double>                   numbers;
    std::vector<std::vector<std::string>> objectShapes;
};

struct JsHookInspectDto {
    std::string       irText;
    JsHookFunctionDto info;
    JsAny             suggestedSignature;
    double            corpusSize{0.0};
    bool              signatureIsUnique{false};
};

struct JsHookOptionsDto {
    std::optional<double> priority;
    std::optional<bool>   enabled;
    std::optional<bool>   watchFutureScripts;
};

class JsHookHandleApi : public Alka::Trackable {
public:
    explicit JsHookHandleApi(std::uint64_t id) noexcept : mId(id) {}

    [[nodiscard]] auto id() const noexcept -> double {
        return static_cast<double>(mId);
    }

    [[nodiscard]] bool enabled() const noexcept;
    bool               enable(const Alka::CallInfo& call) const;
    bool               disable(const Alka::CallInfo& call) const;
    bool               remove(const Alka::CallInfo& call);

private:
    std::uint64_t mId{0};
};

class JsHookApi : public Alka::Trackable {
public:
    JsHookApi(JsHost::JsRuntimeState* state, std::string ownerName) noexcept
        : mState(state), mOwnerName(std::move(ownerName)) {}

    [[nodiscard]] auto status(const Alka::CallInfo& call) const -> JsHookStatusDto;

    [[nodiscard]] auto discoverScripts(const Alka::CallInfo& call) const -> double;

    [[nodiscard]] auto inlineHook(const Alka::CallInfo&           call,
                                  JsAny                           targetOrQuery,
                                  JsAny                           detourFn,
                                  std::optional<JsHookOptionsDto> options = std::nullopt) const -> JsHookHandleApi;

    [[nodiscard]] auto inlineBatch(const Alka::CallInfo& call, JsAny specsVal) const -> std::vector<JsHookHandleApi>;

    [[nodiscard]] auto patch(const Alka::CallInfo&           call,
                             JsAny                           targetOrQuery,
                             JsAny                           opsOrPlan,
                             std::optional<JsHookOptionsDto> options = std::nullopt) const -> JsHookHandleApi;

    [[nodiscard]] auto search(const Alka::CallInfo& call, JsAny queryObj) const -> std::vector<JsHookFunctionDto>;
    [[nodiscard]] auto inspect(const Alka::CallInfo& call, JsAny targetOrQuery) const -> JsHookInspectDto;

    bool               enable(const Alka::CallInfo& call, double id) const;
    bool               disable(const Alka::CallInfo& call, double id) const;
    bool               remove(const Alka::CallInfo& call, double id) const;
    [[nodiscard]] bool isEnabled(double id) const noexcept;

private:
    JsHost::JsRuntimeState* mState;
    std::string             mOwnerName;
};

} // namespace CloverNT::Core::Bindings

template <>
struct Alka::Bind<CloverNT::Core::Bindings::JsHookStatusDto>
    : Record<CloverNT::Core::Bindings::JsHookStatusDto, "JsHookStatus"> {
    using T                       = CloverNT::Core::Bindings::JsHookStatusDto;
    static constexpr auto doc     = "Runtime status of the deep V8 Ignition bytecode hook engine.";
    static constexpr auto members = Alka::members(Alka::prop<&T::ready>(),
                                                  Alka::prop<&T::compilerHooked>(),
                                                  Alka::prop<&T::completeSizeTable>(),
                                                  Alka::prop<&T::calibratedSemantics>(),
                                                  Alka::prop<&T::trackedScripts>(),
                                                  Alka::prop<&T::hookedSfis>(),
                                                  Alka::prop<&T::activeDetours>(),
                                                  Alka::prop<&T::activePatches>(),
                                                  Alka::prop<&T::activeWatches>(),
                                                  Alka::prop<&T::abiSummary>());
};

template <>
struct Alka::Bind<CloverNT::Core::Bindings::JsHookFunctionDto>
    : Record<CloverNT::Core::Bindings::JsHookFunctionDto, "JsHookFunctionInfo"> {
    using T                       = CloverNT::Core::Bindings::JsHookFunctionDto;
    static constexpr auto doc     = "Semantic metadata lifted from a live V8 SharedFunctionInfo / BytecodeArray.";
    static constexpr auto members = Alka::members(Alka::prop<&T::scriptName>(),
                                                  Alka::prop<&T::arity>(),
                                                  Alka::prop<&T::bytecodeSize>(),
                                                  Alka::prop<&T::isStrict>(),
                                                  Alka::prop<&T::isArrow>(),
                                                  Alka::prop<&T::isAsync>(),
                                                  Alka::prop<&T::isGenerator>(),
                                                  Alka::prop<&T::isAsyncGenerator>(),
                                                  Alka::prop<&T::strings>(),
                                                  Alka::prop<&T::propReads>(),
                                                  Alka::prop<&T::propWrites>(),
                                                  Alka::prop<&T::calls>(),
                                                  Alka::prop<&T::numbers>(),
                                                  Alka::prop<&T::objectShapes>());
};

template <>
struct Alka::Bind<CloverNT::Core::Bindings::JsHookInspectDto>
    : Record<CloverNT::Core::Bindings::JsHookInspectDto, "JsHookInspectReport"> {
    using T                       = CloverNT::Core::Bindings::JsHookInspectDto;
    static constexpr auto doc     = "Normalized Ignition IR report and auto-generated anti-rebundling signature.";
    static constexpr auto members = Alka::members(Alka::prop<&T::irText>(),
                                                  Alka::prop<&T::info>(),
                                                  Alka::prop<&T::suggestedSignature>(),
                                                  Alka::prop<&T::corpusSize>(),
                                                  Alka::prop<&T::signatureIsUnique>());
};

template <>
struct Alka::Bind<CloverNT::Core::Bindings::JsHookOptionsDto>
    : Record<CloverNT::Core::Bindings::JsHookOptionsDto, "JsHookOptions"> {
    using T                   = CloverNT::Core::Bindings::JsHookOptionsDto;
    static constexpr auto doc = "Options for installing a JS inline hook or bytecode micro-patch.";
    static constexpr auto members =
            Alka::members(Alka::prop<&T::priority>(), Alka::prop<&T::enabled>(), Alka::prop<&T::watchFutureScripts>());
};

template <>
struct Alka::Bind<CloverNT::Core::Bindings::JsHookHandleApi>
    : Class<CloverNT::Core::Bindings::JsHookHandleApi, "JsHookHandle"> {
    using H                       = CloverNT::Core::Bindings::JsHookHandleApi;
    static constexpr auto doc     = "Lifecycle handle for an installed V8 bytecode hook or mid-function patch.";
    static constexpr auto members = Alka::members(Alka::prop<"id", &H::id>(readonly),
                                                  Alka::prop<"enabled", &H::enabled>(readonly),
                                                  Alka::method<&H::enable>(),
                                                  Alka::method<&H::disable>(),
                                                  Alka::method<&H::remove>());
};

template <>
struct Alka::Bind<CloverNT::Core::Bindings::JsHookApi> : Class<CloverNT::Core::Bindings::JsHookApi, "JsHook"> {
    using J                       = CloverNT::Core::Bindings::JsHookApi;
    static constexpr auto doc     = "Deep V8 Ignition bytecode inline hooking, mid-function patching, and inspection.";
    static constexpr auto members = Alka::members(Alka::method<&J::status>(),
                                                  Alka::method<&J::discoverScripts>(),
                                                  Alka::method<"inline", &J::inlineHook>(),
                                                  Alka::method<&J::inlineBatch>(),
                                                  Alka::method<&J::patch>(),
                                                  Alka::method<&J::search>(),
                                                  Alka::method<&J::inspect>(),
                                                  Alka::method<&J::enable>(),
                                                  Alka::method<&J::disable>(),
                                                  Alka::method<&J::remove>(),
                                                  Alka::method<&J::isEnabled>());
};
