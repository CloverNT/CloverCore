#pragma once

#include <CloverNT/API/Expected.hpp>
#include <CloverNT/Core/JsHook/FunctionTrampoline.hpp>
#include <CloverNT/Core/JsHook/IgnitionIr.hpp>
#include <CloverNT/Core/JsHook/IgnitionTable.hpp>
#include <CloverNT/Core/JsHook/V8AbiProbe.hpp>
#include <CloverNT/Core/JsHook/V8Deoptimizer.hpp>

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace CloverNT::Core::JsHook {

struct CallSiteContext {
    v8::Isolate*                      isolate{nullptr};
    v8::Local<v8::Context>            context;
    v8::Local<v8::Function>           origCallee;
    v8::Local<v8::Value>              receiver;
    std::vector<v8::Local<v8::Value>> args;

    [[nodiscard]] auto callOriginal() const -> v8::MaybeLocal<v8::Value>;
    [[nodiscard]] auto callOriginal(const std::vector<v8::Local<v8::Value>>& customArgs) const
            -> v8::MaybeLocal<v8::Value>;
    [[nodiscard]] auto callOriginalWith(v8::Local<v8::Value>                     customReceiver,
                                        const std::vector<v8::Local<v8::Value>>& customArgs) const
            -> v8::MaybeLocal<v8::Value>;
};

using CallSiteDetourFn = std::function<v8::MaybeLocal<v8::Value>(const CallSiteContext&)>;
using ProbeCallbackFn  = std::function<void(v8::Isolate*, v8::Local<v8::Context>, v8::Local<v8::Value> accumulator)>;

enum class PatchOpKind : std::uint8_t {

    ReplaceStringConstant = 0,
    ReplaceNumberConstant,
    ForceBranch,
    InvertBranch,
    FlipBooleanLiteral,
    NopRange,

    DetourCallSite,
    InsertProbe,
};

struct PatchOp {
    PatchOpKind kind{PatchOpKind::ReplaceStringConstant};

    std::optional<std::size_t> opIndex;
    std::vector<IrPatternStep> pattern;
    std::size_t                occurrence{0};
    std::string                matchStr;
    std::string                replaceStr;
    double                     matchNum{0.0};
    double                     replaceNum{0.0};
    bool                       boolParam{false};
    CallSiteDetourFn           callDetour;
    v8::Local<v8::Function>    jsCallDetour;
    ProbeCallbackFn            probeCallback;
    v8::Local<v8::Function>    jsProbeCallback;
};

struct PatchPlan {
    std::string          owner;
    bool                 enabled{true};
    std::vector<PatchOp> ops;
};

struct VerificationResult {
    bool        valid{false};
    std::string error;
    std::size_t instructionCount{0};
};

class BytecodeVerifier {
public:
    [[nodiscard]] static auto verify(const IgnitionTable&             table,
                                     const std::uint8_t*              bytes,
                                     std::uint32_t                    length,
                                     std::int32_t                     constantPoolLen,
                                     std::int32_t                     frameSizeBytes,
                                     std::int32_t                     paramCount,
                                     const std::vector<std::int32_t>& handlerTableEntries = {}) -> VerificationResult;
};

class BytecodeRewriter {
public:
    BytecodeRewriter();
    ~BytecodeRewriter();

    BytecodeRewriter(const BytecodeRewriter&)            = delete;
    BytecodeRewriter& operator=(const BytecodeRewriter&) = delete;

    [[nodiscard]] auto initialize(v8::Isolate*               isolate,
                                  v8::Local<v8::Context>     context,
                                  const V8AbiLayout*         abi,
                                  const IgnitionTable*       table,
                                  V8Deoptimizer*             deoptimizer,
                                  FunctionTrampolineManager* trampolineManager,
                                  bool                       promoteNow = true) -> Expected<void>;
    void               shutdown() noexcept;

    [[nodiscard]] bool isInitialized() const noexcept;

    [[nodiscard]] auto addPatch(v8::Local<v8::Context>  context,
                                v8::internal::Address   targetSfi,
                                const PatchPlan&        plan,
                                v8::Local<v8::Function> knownClosure  = {},
                                bool                    deoptExisting = true) -> Expected<std::uint64_t>;

    [[nodiscard]] auto enablePatch(v8::Local<v8::Context> context, std::uint64_t patchId) -> Expected<void>;
    [[nodiscard]] auto disablePatch(v8::Local<v8::Context> context, std::uint64_t patchId) -> Expected<void>;
    [[nodiscard]] auto removePatch(v8::Local<v8::Context> context, std::uint64_t patchId) -> Expected<void>;
    [[nodiscard]] bool isPatchEnabled(std::uint64_t patchId) const noexcept;

    void removeAllForOwner(v8::Local<v8::Context> context, std::string_view owner);

    void copyOriginalBytecodeMap(std::vector<std::pair<v8::internal::Address, v8::internal::Address>>& out) const;
    [[nodiscard]] auto originalBytecodeOf(v8::internal::Address targetSfi) const noexcept -> v8::internal::Address;

    [[nodiscard]] auto activePatchCount() const noexcept -> std::size_t;

private:
    struct Impl;
    std::unique_ptr<Impl> mImpl;
};

} // namespace CloverNT::Core::JsHook
