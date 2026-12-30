#pragma once

#include <CloverNT/API/Expected.hpp>
#include <CloverNT/Core/JsHook/IgnitionTable.hpp>
#include <CloverNT/Core/JsHook/V8AbiProbe.hpp>
#include <CloverNT/Core/JsHook/V8Deoptimizer.hpp>

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace CloverNT::Core::JsHook {

struct NativeCallContext {
    v8::Isolate*                      isolate{nullptr};
    v8::Local<v8::Context>            context;
    v8::Local<v8::Function>           callee;
    v8::Local<v8::Value>              receiver;
    v8::Local<v8::Value>              newTarget;
    std::vector<v8::Local<v8::Value>> args;

    [[nodiscard]] bool isConstruct() const noexcept {
        return !newTarget.IsEmpty() && !newTarget->IsUndefined();
    }

    [[nodiscard]] auto callOriginal() const -> v8::MaybeLocal<v8::Value>;
    [[nodiscard]] auto callOriginal(const std::vector<v8::Local<v8::Value>>& customArgs) const
            -> v8::MaybeLocal<v8::Value>;
    [[nodiscard]] auto callOriginalWith(v8::Local<v8::Value>                     customReceiver,
                                        const std::vector<v8::Local<v8::Value>>& customArgs) const
            -> v8::MaybeLocal<v8::Value>;

    std::function<v8::MaybeLocal<v8::Value>(v8::Local<v8::Value>, const std::vector<v8::Local<v8::Value>>&)>
            invokeNextFn;
};

using NativeDetourFn = std::function<v8::MaybeLocal<v8::Value>(const NativeCallContext&)>;

struct DetourSpec {
    std::string             owner;
    std::int32_t            priority{0};
    bool                    enabled{true};
    NativeDetourFn          nativeDetour;
    v8::Local<v8::Function> jsDetour;
    v8::Local<v8::Context>  ownerContext;
};

class FunctionTrampolineManager {
public:
    FunctionTrampolineManager();
    ~FunctionTrampolineManager();

    FunctionTrampolineManager(const FunctionTrampolineManager&)            = delete;
    FunctionTrampolineManager& operator=(const FunctionTrampolineManager&) = delete;

    struct PatchedBaseSnapshot {
        v8::internal::Address origBytecode{0};
        std::uint64_t         origTrustedDataRaw{0};
        v8::internal::Address origFeedbackMetadata{0};
        v8::internal::Address patchedBytecode{0};
        std::uint64_t         patchedTrustedDataRaw{0};
    };
    using PatchedBaseResolver = std::function<std::optional<PatchedBaseSnapshot>(v8::internal::Address)>;

    [[nodiscard]] auto initialize(v8::Isolate*           isolate,
                                  v8::Local<v8::Context> context,
                                  const V8AbiLayout*     abi,
                                  V8Deoptimizer*         deoptimizer,
                                  const IgnitionTable*   table      = nullptr,
                                  bool                   promoteNow = false) -> Expected<void>;
    void               shutdown() const noexcept;
    void               markDispatchTenured() const noexcept;
    void               setPatchedBaseResolver(PatchedBaseResolver resolver) const;

    [[nodiscard]] bool isInitialized() const noexcept;
    [[nodiscard]] bool needsHeapDeoptForFunction(v8::internal::Address targetSfi) const noexcept;
    [[nodiscard]] bool reusesOriginalFeedbackMetadata(v8::internal::Address targetSfi) const noexcept;

    [[nodiscard]] auto addDetour(v8::Local<v8::Context>  context,
                                 v8::internal::Address   targetSfi,
                                 const DetourSpec&       spec,
                                 v8::Local<v8::Function> knownClosure  = {},
                                 bool                    deoptExisting = true) const -> Expected<std::uint64_t>;

    [[nodiscard]] auto enableDetour(v8::Local<v8::Context> context, std::uint64_t detourId) const -> Expected<void>;
    [[nodiscard]] auto disableDetour(v8::Local<v8::Context> context, std::uint64_t detourId) const -> Expected<void>;
    [[nodiscard]] auto removeDetour(v8::Local<v8::Context> context, std::uint64_t detourId) -> Expected<void>;
    [[nodiscard]] auto removeDetoursBatch(v8::Local<v8::Context> context, std::span<const std::uint64_t> detourIds)
            -> Expected<void>;

    void removeAllForOwner(v8::Local<v8::Context> context, std::string_view owner);
    void removeAllForContext(v8::Local<v8::Context> context);

    void setPatchedBaseBytecode(v8::internal::Address targetSfi,
                                v8::Local<v8::Value>  bytecodeStrongRef,
                                std::uint64_t         patchedTrustedDataRaw,
                                v8::internal::Address patchedFeedbackMetadata = 0) const;
    void clearPatchedBaseBytecode(v8::internal::Address targetSfi) const;

    [[nodiscard]] bool hasActiveTrampoline(v8::internal::Address targetSfi) const noexcept;
    void copyOriginalBytecodeMap(std::vector<std::pair<v8::internal::Address, v8::internal::Address>>& out) const;
    [[nodiscard]] auto originalBytecodeOf(v8::internal::Address targetSfi) const noexcept -> v8::internal::Address;
    [[nodiscard]] auto originalTrustedDataRawOf(v8::internal::Address targetSfi) const noexcept -> std::uint64_t;
    [[nodiscard]] auto originalFeedbackMetadataOf(v8::internal::Address targetSfi) const noexcept
            -> v8::internal::Address;

    [[nodiscard]] auto activeHookedFunctionCount() const noexcept -> std::size_t;
    [[nodiscard]] auto totalDetourCount() const noexcept -> std::size_t;

private:
    struct Impl;
    std::unique_ptr<Impl> mImpl;
};

} // namespace CloverNT::Core::JsHook
