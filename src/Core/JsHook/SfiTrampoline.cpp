#include <CloverNT/Core/JsHook/ScriptCapture.hpp>
#include <CloverNT/Core/JsHook/SfiTrampoline.hpp>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <format>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>

namespace CloverNT::Core::JsHook {

namespace {

    using Addr = v8::internal::Address;

    [[nodiscard]] auto MakeTrampolineError(std::string message, CommonErrorCode code = CommonErrorCode::OperationFailed)
            -> Error {
        return Error{
                .category = ErrorCategory::System,
                .code     = static_cast<std::int32_t>(code),
                .message  = std::move(message),
        };
    }

    [[nodiscard]] auto EvalEager(v8::Isolate*                 isolate,
                                 const v8::Local<v8::Context> context,
                                 const std::string_view       srcUtf8) -> v8::MaybeLocal<v8::Value> {
        const ScriptCapture::SuppressScope suppressScripts;
        v8::Local<v8::String>              src;
        if (!v8::String::NewFromUtf8(
                     isolate, srcUtf8.data(), v8::NewStringType::kNormal, static_cast<int>(srcUtf8.size()))
                     .ToLocal(&src)) {
            return {};
        }
        v8::ScriptCompiler::Source compilerSrc(src);
        v8::Local<v8::Script>      script;
        if (!v8::ScriptCompiler::Compile(context, &compilerSrc, v8::ScriptCompiler::kEagerCompile).ToLocal(&script)) {
            return {};
        }
        return script->Run(context);
    }

    void PromoteToOldSpace(v8::Isolate* isolate, v8::Local<v8::Context>, const v8::Global<v8::Function>&) {
        if (isolate != nullptr) {
            isolate->LowMemoryNotification();
        }
    }

    [[nodiscard]] auto BuildParamList(const std::uint16_t arity) -> std::string {
        std::string params;
        for (std::uint16_t i = 0; i < arity; ++i) {
            if (i > 0)
                params += ',';
            params += 'p';
            params += std::to_string(i);
        }
        return params;
    }

    struct FunctionKindInfo {
        bool isStrict{false};
        bool isArrow{false};
        bool isAsync{false};
        bool isGenerator{false};
        bool isAsyncGenerator{false};
        bool isConstructible{true};
    };

    [[nodiscard]] auto InspectSfiKind(const V8AbiLayout& abi, const Addr sfi) noexcept -> FunctionKindInfo {
        FunctionKindInfo info{};
        if (abi.sfiFlagsOffset >= 0 && abi.sfiFlagKindMask != 0) {
            const auto flags      = abi.readSfiFlags(sfi);
            const auto kind       = (flags & abi.sfiFlagKindMask) >> abi.sfiFlagKindShift;
            info.isStrict         = (flags & abi.sfiFlagStrictMask) != 0;
            info.isArrow          = abi.isArrowKind(kind);
            info.isAsync          = abi.isAsyncKind(kind);
            info.isGenerator      = abi.isGeneratorKind(kind);
            info.isAsyncGenerator = abi.isAsyncGeneratorKind(kind);
            info.isConstructible  = abi.isConstructibleKind(kind);
        }
        return info;
    }

    thread_local std::vector<std::uint64_t> tActiveDetourIds;

    struct ActiveDetourScope {
        explicit ActiveDetourScope(const std::uint64_t id) {
            tActiveDetourIds.push_back(id);
        }
        ~ActiveDetourScope() {
            if (!tActiveDetourIds.empty()) {
                tActiveDetourIds.pop_back();
            }
        }
    };

    [[nodiscard]] bool IsDetourOnCurrentThread(const std::uint64_t id) noexcept {
        return std::ranges::find(tActiveDetourIds, id) != tActiveDetourIds.end();
    }

    [[nodiscard]] auto ReadGlobalRaw(const v8::Global<v8::Value>& g) noexcept -> Addr {
        if (g.IsEmpty()) {
            return 0;
        }
        const auto* slot = reinterpret_cast<const Addr* const*>(&g);
        return slot != nullptr && *slot != nullptr ? **slot : 0;
    }

    struct TrampolineCompiled {
        v8::Global<v8::Function> trampolineFn;
        v8::Global<v8::Value>    bytecodeStrong;
        v8::Global<v8::Value>    feedbackMetadataStrong;
        std::uint64_t            trustedDataRaw{0};
        Addr                     feedbackMetadata{0};
        bool                     reusesOrigFeedbackMetadata{false};
    };

    [[nodiscard]] auto FindReusableCallFeedbackSlot(const IgnitionTable* table,
                                                    const V8AbiLayout&   abi,
                                                    const Addr origBc) noexcept -> std::optional<std::uint8_t> {
        if (table == nullptr || !table->isValid() || origBc == 0) {
            return std::nullopt;
        }
        const auto  bcLen = abi.readBytecodeLength(origBc);
        const auto* bytes = abi.readBytecodeBytes(origBc);
        if (bytes == nullptr || bcLen <= 0) {
            return std::nullopt;
        }
        const auto decoded = table->decodeAll(bytes, static_cast<std::uint32_t>(bcLen));
        if (!decoded) {
            return std::nullopt;
        }
        for (const auto& insn: *decoded) {
            std::int64_t slot = -1;
            switch (insn.semantic) {
            case SemanticOpcode::CallUndefinedReceiver0:
                if (insn.operandCount >= 2)
                    slot = insn.operands[1];
                break;
            case SemanticOpcode::CallUndefinedReceiver1:
            case SemanticOpcode::CallProperty0:
                if (insn.operandCount >= 3)
                    slot = insn.operands[2];
                break;
            case SemanticOpcode::CallUndefinedReceiver2:
            case SemanticOpcode::CallUndefinedReceiver:
            case SemanticOpcode::CallProperty1:
            case SemanticOpcode::CallProperty:
            case SemanticOpcode::CallAnyReceiver:
            case SemanticOpcode::CallWithSpread:
                if (insn.operandCount >= 4)
                    slot = insn.operands[3];
                break;
            case SemanticOpcode::CallProperty2:
                if (insn.operandCount >= 5)
                    slot = insn.operands[4];
                break;
            default:
                break;
            }
            if (slot >= 0 && slot <= 255) {
                return static_cast<std::uint8_t>(slot);
            }
        }
        return std::nullopt;
    }

    [[nodiscard]] auto CompileTrampoline(v8::Isolate*                      isolate,
                                         v8::Local<v8::Context>            context,
                                         const V8AbiLayout&                abi,
                                         const IgnitionTable*              table,
                                         const v8::Global<v8::Function>&   oldSpaceDispatchFn,
                                         const std::int32_t                hookId,
                                         const std::uint16_t               arity,
                                         const FunctionKindInfo&           kindInfo,
                                         const std::optional<std::uint8_t> reusableCallSlot)
            -> Expected<TrampolineCompiled> {
        static std::atomic<std::uint64_t> sTrampSeq{1};
        const auto                        seq    = sTrampSeq.fetch_add(1, std::memory_order_relaxed);
        const std::string                 params = BuildParamList(arity);

        const bool        captureNewTarget = kindInfo.isConstructible;
        const std::string newTargetExpr    = captureNewTarget ? "new.target" : "undefined";
        const std::string fnName           = std::format("__cl_t_{}", seq);

        const bool        useZeroFeedback = !reusableCallSlot.has_value() && table != nullptr && table->canEmitZeroFeedbackCall();
        const std::string src = useZeroFeedback
                ? std::format("(function {}({}) {{ \"use strict\"; const _f = \"__CLOVER_DISPATCH_FN__\"; "
                              "const _r = _f({}, {}, this, {}, arguments); "
                              "return _r !== undefined ? _r : _f(0, 0, 0, 0, 0, 0, 0, 0, 0, 0); }})",
                              fnName,
                              params,
                              hookId,
                              fnName,
                              newTargetExpr)
                : std::format("(function {}({}) {{ \"use strict\"; const _f = \"__CLOVER_DISPATCH_FN__\"; "
                              "return _f({}, {}, this, {}, arguments); }})",
                              fnName,
                              params,
                              hookId,
                              fnName,
                              newTargetExpr);

        v8::Local<v8::Value> val;
        if (!EvalEager(isolate, context, src).ToLocal(&val) || !val->IsFunction()) {
            return Unexpected(MakeTrampolineError("SfiTrampoline: failed to compile JS trampoline"));
        }

        const auto fn     = val.As<v8::Function>();
        const Addr fnAddr = V8AbiLayout::unwrapLocal(fn);
        const Addr sfi    = abi.readJsFunctionSfi(fnAddr);
        const Addr bc     = abi.readSfiBytecodeArray(sfi);
        if (bc == 0) {
            return Unexpected(MakeTrampolineError("SfiTrampoline: trampoline did not produce a BytecodeArray"));
        }

        const Addr cp    = abi.readBytecodeConstantPool(bc);
        const auto cpLen = abi.readConstantPoolLength(cp);
        if (cp == 0 || cpLen < 1) {
            return Unexpected(MakeTrampolineError("SfiTrampoline: invalid trampoline ConstantPool"));
        }

        std::int32_t dispatchSlot = -1;
        for (std::int32_t i = 0; i < cpLen; ++i) {
            const Addr elem = abi.readConstantPoolElement(cp, i);
            if (const auto s = abi.tryReadString(isolate, elem); s && *s == "__CLOVER_DISPATCH_FN__") {
                dispatchSlot = i;
                break;
            }
        }
        if (dispatchSlot < 0) {
            return Unexpected(
                    MakeTrampolineError("SfiTrampoline: failed to locate dispatch placeholder slot in ConstantPool"));
        }

        const Addr dispatchAddr = V8AbiLayout::unwrapLocal(oldSpaceDispatchFn.Get(isolate));
        abi.writeConstantPoolElement(cp, dispatchSlot, dispatchAddr);

        bool reusedOrigFm = false;
        if (reusableCallSlot.has_value() && table != nullptr && table->isValid()) {
            const auto bcLen = abi.readBytecodeLength(bc);
            if (std::uint8_t* raw = abi.writableBytecodeBytes(bc); raw != nullptr && bcLen >= 6) {
                if (auto decoded = table->decodeAll(raw, static_cast<std::uint32_t>(bcLen));
                    decoded && decoded->size() >= 2) {
                    const auto& [offset, byteLength, scale, rawOpcode, semantic, operandCount, operandKinds, operands] =
                            (*decoded)[decoded->size() - 2];
                    if (const auto& retInsn = (*decoded)[decoded->size() - 1];
                        semantic == SemanticOpcode::CallUndefinedReceiver && scale == OperandScale::Single &&
                        operandCount == 4 && operands[2] == 5 && operands[3] == 0 &&
                        retInsn.semantic == SemanticOpcode::Return && offset + 4 < static_cast<std::uint32_t>(bcLen)) {
                        raw[offset + 4] = *reusableCallSlot;
                        reusedOrigFm    = true;
                    }
                }
            }
        } else if (useZeroFeedback) {
            const auto bcLen = abi.readBytecodeLength(bc);
            if (std::uint8_t* raw = abi.writableBytecodeBytes(bc); raw != nullptr && bcLen >= 24) {
                if (auto decoded = table->decodeAll(raw, static_cast<std::uint32_t>(bcLen)); decoded) {
                    auto isFeedbackFreePrefixOp = [](const SemanticOpcode sem) noexcept -> bool {
                        switch (sem) {
                        case SemanticOpcode::CreateUnmappedArguments:
                        case SemanticOpcode::CreateMappedArguments:
                        case SemanticOpcode::Mov:
                        case SemanticOpcode::Ldar:
                        case SemanticOpcode::LdaConstant:
                        case SemanticOpcode::LdaSmi:
                        case SemanticOpcode::LdaZero:
                        case SemanticOpcode::LdaUndefined:
                        case SemanticOpcode::Star:
                        case SemanticOpcode::Star0:
                        case SemanticOpcode::Star1:
                        case SemanticOpcode::Star2:
                        case SemanticOpcode::Star3:
                        case SemanticOpcode::Star4:
                        case SemanticOpcode::Star5:
                        case SemanticOpcode::Star6:
                        case SemanticOpcode::Star7:
                        case SemanticOpcode::Star8:
                        case SemanticOpcode::Star9:
                        case SemanticOpcode::Star10:
                        case SemanticOpcode::Star11:
                        case SemanticOpcode::Star12:
                        case SemanticOpcode::Star13:
                        case SemanticOpcode::Star14:
                        case SemanticOpcode::Star15:
                            return true;
                        default:
                            return false;
                        }
                    };
                    bool prefixFeedbackFree = true;
                    const DecodedInstruction* callInsn = nullptr;
                    for (const auto& insn: *decoded) {
                        if (insn.semantic == SemanticOpcode::CallUndefinedReceiver && insn.operandCount == 4 &&
                            insn.operands[2] == 5) {
                            callInsn = &insn;
                            break;
                        }
                        if (!isFeedbackFreePrefixOp(insn.semantic)) {
                            prefixFeedbackFree = false;
                            break;
                        }
                    }
                    if (prefixFeedbackFree && callInsn != nullptr) {
                        const std::int64_t calleeReg   = callInsn->operands[0];
                        const std::int64_t firstArgReg = callInsn->operands[1];
                        std::vector<std::uint8_t> patch;
                        patch.reserve(28);
                        const std::int64_t arrOps[3] = {table->arrayFunctionContextIndex(), firstArgReg, 5};
                        const std::int64_t starR7[1] = {firstArgReg - 2};
                        const std::int64_t movOps[2] = {calleeReg, firstArgReg};
                        const std::int64_t starR6[1] = {firstArgReg - 1};
                        const std::int64_t refOps[3] = {table->reflectApplyContextIndex(), firstArgReg, 3};
                        const auto         opUndef   = table->opcodeByte(SemanticOpcode::LdaUndefined);
                        const auto         opRet     = table->opcodeByte(SemanticOpcode::Return);
                        if (opUndef && opRet &&
                            table->encodeAutoScale(SemanticOpcode::CallJSRuntime, arrOps, 3, patch) &&
                            table->encodeAutoScale(SemanticOpcode::Star, starR7, 1, patch) &&
                            table->encodeAutoScale(SemanticOpcode::Mov, movOps, 2, patch) &&
                            table->encodeAutoScale(SemanticOpcode::LdaUndefined, nullptr, 0, patch) &&
                            table->encodeAutoScale(SemanticOpcode::Star, starR6, 1, patch) &&
                            table->encodeAutoScale(SemanticOpcode::CallJSRuntime, refOps, 3, patch) &&
                            table->encodeAutoScale(SemanticOpcode::Return, nullptr, 0, patch) &&
                            callInsn->offset + patch.size() <= static_cast<std::size_t>(bcLen)) {
                            std::memcpy(raw + callInsn->offset, patch.data(), patch.size());
                            const std::size_t padStart = callInsn->offset + patch.size();
                            const std::size_t total    = static_cast<std::size_t>(bcLen);
                            if (padStart < total) {
                                std::memset(raw + padStart, *opUndef, total - padStart - 1);
                                raw[total - 1] = *opRet;
                            }
                            reusedOrigFm = true;
                        }
                    }
                }
            }
        }

        TrampolineCompiled out{};
        out.trampolineFn.Reset(isolate, fn);
        out.trustedDataRaw             = abi.readSfiTrustedDataRaw(sfi);
        out.feedbackMetadata           = abi.readSfiFeedbackMetadata(sfi);
        out.reusesOrigFeedbackMetadata = reusedOrigFm;
        if (!abi.sfiTrustedFunctionDataIsIndirect) {
            if (const auto bcVal = V8AbiLayout::wrapAddress(isolate, bc); !bcVal.IsEmpty()) {
                out.bytecodeStrong.Reset(isolate, bcVal);
            }
        }
        if (out.feedbackMetadata != 0) {
            if (const auto fmVal = V8AbiLayout::wrapAddress(isolate, out.feedbackMetadata); !fmVal.IsEmpty()) {
                out.feedbackMetadataStrong.Reset(isolate, fmVal);
            }
        }
        return out;
    }

    [[nodiscard]] auto CompileOrigFactory(v8::Isolate*               isolate,
                                          v8::Local<v8::Context>     context,
                                          const V8AbiLayout&         abi,
                                          const v8::Local<v8::Value> targetSfiHandle,
                                          const std::uint16_t        arity,
                                          const FunctionKindInfo&    kindInfo)
            -> Expected<std::pair<v8::Global<v8::Function>, v8::Global<v8::Value>>> {
        static std::atomic<std::uint64_t> sOrigSeq{1};
        const auto                        seq    = sOrigSeq.fetch_add(1, std::memory_order_relaxed);
        const std::string                 params = BuildParamList(arity);

        std::string inner;
        if (kindInfo.isAsyncGenerator) {
            inner = std::format(
                    "async function* __co_{}({}) {{ const _o = {{ a: {} }}; yield _o.a; }}", seq, params, seq);
        } else if (kindInfo.isGenerator) {
            inner = std::format("function* __co_{}({}) {{ const _o = {{ a: {} }}; yield _o.a; }}", seq, params, seq);
        } else if (kindInfo.isAsync) {
            inner = std::format(
                    "async function __co_{}({}) {{ const _o = {{ a: {} }}; return _o.a; }}", seq, params, seq);
        } else if (kindInfo.isArrow) {
            inner = std::format("({}) => ({{ a: {} }}).a", params, seq);
        } else if (kindInfo.isStrict) {
            inner = std::format("function __co_{}({}) {{ \"use strict\"; const _o = {{ a: {} }}; return _o.a; }}",
                                seq,
                                params,
                                seq);
        } else {
            inner = std::format("function __co_{}({}) {{ const _o = {{ a: {} }}; return _o.a; }}", seq, params, seq);
        }

        const std::string    factorySrc = std::format("(function __co_make_{}() {{ return ({}); }})", seq, inner);
        v8::Local<v8::Value> factoryVal;
        if (!EvalEager(isolate, context, factorySrc).ToLocal(&factoryVal) || !factoryVal->IsFunction()) {
            return Unexpected(MakeTrampolineError("SfiTrampoline: failed to compile shadow orig factory"));
        }
        const auto factoryFn = factoryVal.As<v8::Function>();

        v8::Local<v8::Value> sampleVal;
        if (!factoryFn->Call(context, v8::Undefined(isolate), 0, nullptr).ToLocal(&sampleVal) ||
            !sampleVal->IsFunction()) {
            return Unexpected(MakeTrampolineError("SfiTrampoline: shadow orig factory did not return a function"));
        }
        const Addr sampleAddr = V8AbiLayout::unwrapLocal(sampleVal);
        const Addr shadowSfi  = abi.readJsFunctionSfi(sampleAddr);
        const Addr targetSfi  = V8AbiLayout::unwrapLocal(targetSfiHandle);
        if (!V8AbiLayout::isHeapObject(shadowSfi) || !V8AbiLayout::isHeapObject(targetSfi)) {
            return Unexpected(MakeTrampolineError("SfiTrampoline: failed to read shadow/target SFI"));
        }

        abi.writeSfiTrustedDataRaw(shadowSfi, abi.readSfiBytecodeTrustedDataRaw(targetSfi));
        if (abi.sfiOuterScopeOrFeedbackMetadataOffset >= 0) {
            abi.writeSfiFeedbackMetadata(shadowSfi, abi.readSfiFeedbackMetadata(targetSfi));
        }
        if (abi.sfiNameOrScopeInfoOffset >= 0) {
            abi.writeSfiNameOrScopeInfo(shadowSfi, abi.readSfiNameOrScopeInfo(targetSfi));
        }
        if (abi.sfiFlagsOffset >= 0) {
            abi.writeSfiFlags(shadowSfi, abi.readSfiFlags(targetSfi));
        }

        if (const Addr fc = abi.readJsFunctionFeedbackCell(sampleAddr); V8AbiLayout::isHeapObject(fc)) {
            abi.clearFeedbackCellValue(fc);
        }
        (void) abi.resetFunctionDispatchToInterpreter(sampleAddr);

        v8::Global<v8::Function> factoryGlobal(isolate, factoryFn);
        v8::Global<v8::Value>    shadowSfiGlobal;
        if (const auto sfiVal = V8AbiLayout::wrapAddress(isolate, shadowSfi); !sfiVal.IsEmpty()) {
            shadowSfiGlobal.Reset(isolate, sfiVal);
        }
        return std::make_pair(std::move(factoryGlobal), std::move(shadowSfiGlobal));
    }

} // namespace

auto NativeCallContext::callOriginal() const -> v8::MaybeLocal<v8::Value> {
    return invokeNextFn ? invokeNextFn(receiver, args) : v8::MaybeLocal<v8::Value>{};
}

auto NativeCallContext::callOriginal(const std::vector<v8::Local<v8::Value>>& customArgs) const
        -> v8::MaybeLocal<v8::Value> {
    return invokeNextFn ? invokeNextFn(receiver, customArgs) : v8::MaybeLocal<v8::Value>{};
}

auto NativeCallContext::callOriginalWith(const v8::Local<v8::Value>               customReceiver,
                                         const std::vector<v8::Local<v8::Value>>& customArgs) const
        -> v8::MaybeLocal<v8::Value> {
    return invokeNextFn ? invokeNextFn(customReceiver, customArgs) : v8::MaybeLocal<v8::Value>{};
}

namespace {
    struct DetourEntry {
        std::uint64_t              id{0};
        std::int32_t               hookId{0};
        std::string                owner;
        std::int32_t               priority{0};
        std::atomic<bool>          enabled{true};
        std::atomic<bool>          removed{false};
        std::atomic<std::uint32_t> inFlight{0};
        NativeDetourFn             nativeDetour;
        v8::Global<v8::Function>   jsDetour;
        bool                       hasOwnerContext{false};
        v8::Global<v8::Context>    weakOwnerContext;
    };

    struct HookedSfiRecord {
        std::int32_t     hookId{0};
        std::uint16_t    arity{0};
        FunctionKindInfo kindInfo{};
        bool             trampolineInstalled{false};
        bool             trampolineReusesOrigFm{false};

        v8::Global<v8::Value>    targetSfiStrong;
        v8::Global<v8::Value>    shadowSfiStrong;
        v8::Global<v8::Value>    origBytecodeStrong;
        v8::Global<v8::Value>    origFeedbackMetadataStrong;
        v8::Global<v8::Value>    patchedBytecodeStrong;
        v8::Global<v8::Value>    trampolineBytecodeStrong;
        v8::Global<v8::Value>    trampolineFeedbackMetadataStrong;
        v8::Global<v8::Function> trampolineFnStrong;
        v8::Global<v8::Function> origFactoryFnStrong;
        v8::Global<v8::Object>   origClosureWeakMap;

        std::uint64_t         origTrustedDataRaw{0};
        std::uint64_t         patchedTrustedDataRaw{0};
        std::uint64_t         trampolineTrustedDataRaw{0};
        v8::Global<v8::Value> patchedFeedbackMetadataStrong;

        std::mutex                                                       detoursMutex;
        std::vector<std::shared_ptr<DetourEntry>>                        detours;
        std::shared_ptr<const std::vector<std::shared_ptr<DetourEntry>>> activeChainSnapshot;
        std::atomic<std::uint32_t>                                       inFlight{0};

        [[nodiscard]] auto currentOrigBytecode(v8::Isolate* isolate, const V8AbiLayout& abi) const noexcept -> Addr {
            if (abi.sfiTrustedFunctionDataIsIndirect) {
                return abi.resolveTrustedPointerHandle(static_cast<std::uint32_t>(origTrustedDataRaw));
            }
            return origBytecodeStrong.IsEmpty() ? 0 : V8AbiLayout::unwrapLocal(origBytecodeStrong.Get(isolate));
        }

        [[nodiscard]] auto currentPatchedBytecode(v8::Isolate* isolate, const V8AbiLayout& abi) const noexcept -> Addr {
            if (abi.sfiTrustedFunctionDataIsIndirect) {
                return patchedTrustedDataRaw != 0
                               ? abi.resolveTrustedPointerHandle(static_cast<std::uint32_t>(patchedTrustedDataRaw))
                               : 0;
            }
            return patchedBytecodeStrong.IsEmpty() ? 0 : V8AbiLayout::unwrapLocal(patchedBytecodeStrong.Get(isolate));
        }

        [[nodiscard]] auto currentTrampolineBytecode(v8::Isolate* isolate, const V8AbiLayout& abi) const noexcept
                -> Addr {
            if (abi.sfiTrustedFunctionDataIsIndirect) {
                return abi.resolveTrustedPointerHandle(static_cast<std::uint32_t>(trampolineTrustedDataRaw));
            }
            return trampolineBytecodeStrong.IsEmpty() ? 0
                                                      : V8AbiLayout::unwrapLocal(trampolineBytecodeStrong.Get(isolate));
        }

        [[nodiscard]] auto currentOrigFeedbackMetadata(v8::Isolate* isolate) const noexcept -> Addr {
            return origFeedbackMetadataStrong.IsEmpty()
                           ? 0
                           : V8AbiLayout::unwrapLocal(origFeedbackMetadataStrong.Get(isolate));
        }

        [[nodiscard]] auto currentTrampolineFeedbackMetadata(v8::Isolate* isolate) const noexcept -> Addr {
            return trampolineFeedbackMetadataStrong.IsEmpty()
                           ? 0
                           : V8AbiLayout::unwrapLocal(trampolineFeedbackMetadataStrong.Get(isolate));
        }

        [[nodiscard]] auto currentPatchedFeedbackMetadata(v8::Isolate* isolate) const noexcept -> Addr {
            return patchedFeedbackMetadataStrong.IsEmpty()
                           ? 0
                           : V8AbiLayout::unwrapLocal(patchedFeedbackMetadataStrong.Get(isolate));
        }

        [[nodiscard]] auto activeBaseBytecode(v8::Isolate* isolate, const V8AbiLayout& abi) const noexcept -> Addr {
            const Addr p = currentPatchedBytecode(isolate, abi);
            return p != 0 ? p : currentOrigBytecode(isolate, abi);
        }

        [[nodiscard]] auto activeBaseTrustedDataRaw(v8::Isolate* isolate, const V8AbiLayout& abi) const noexcept
                -> std::uint64_t {
            if (abi.sfiTrustedFunctionDataIsIndirect) {
                return patchedTrustedDataRaw != 0 ? patchedTrustedDataRaw : origTrustedDataRaw;
            }
            if (const Addr bc = activeBaseBytecode(isolate, abi); V8AbiLayout::isHeapObject(bc)) {
                return abi.pointerCompression ? static_cast<std::uint32_t>(bc) : static_cast<std::uint64_t>(bc);
            }
            return patchedTrustedDataRaw != 0 ? patchedTrustedDataRaw : origTrustedDataRaw;
        }

        [[nodiscard]] auto activeTrampolineTrustedDataRaw(v8::Isolate* isolate, const V8AbiLayout& abi) const noexcept
                -> std::uint64_t {
            if (abi.sfiTrustedFunctionDataIsIndirect) {
                return trampolineTrustedDataRaw;
            }
            if (const Addr bc = currentTrampolineBytecode(isolate, abi); V8AbiLayout::isHeapObject(bc)) {
                return abi.pointerCompression ? static_cast<std::uint32_t>(bc) : static_cast<std::uint64_t>(bc);
            }
            return trampolineTrustedDataRaw;
        }

        [[nodiscard]] auto activeBaseFeedbackMetadata(v8::Isolate* isolate) const noexcept -> Addr {
            const Addr p = currentPatchedFeedbackMetadata(isolate);
            return p != 0 ? p : currentOrigFeedbackMetadata(isolate);
        }
    };
} // namespace

struct SfiTrampolineManager::Impl {

    struct AsyncOrigBridgeState {
        Impl*                                     self{nullptr};
        std::shared_ptr<std::atomic<bool>>        alive;
        std::shared_ptr<HookedSfiRecord>          rec;
        std::vector<std::shared_ptr<DetourEntry>> chain;
        std::size_t                               nextIdx{0};
        v8::Global<v8::Context>                   savedContext;
        v8::Global<v8::Function>                  calleeFn;
        v8::Global<v8::Value>                     defaultReceiver;
        v8::Global<v8::Value>                     newTarget;
        v8::Global<v8::External>                  weakExt;
    };

    v8::Isolate*                       isolate{nullptr};
    const V8AbiLayout*                 abi{nullptr};
    V8DeoptGate*                       deoptGate{nullptr};
    const IgnitionTable*               table{nullptr};
    bool                               initialized{false};
    std::shared_ptr<std::atomic<bool>> aliveFlag{std::make_shared<std::atomic<bool>>(false)};

    v8::Global<v8::Function> dispatchFn;
    v8::Global<v8::Function> mintOrigFn;
    v8::Global<v8::Function> slowOrigBridgeFn;
    v8::Global<v8::Function> fastDispatchFn;
    v8::Global<v8::Function> setSlotFn;
    v8::Global<v8::Function> makeSlowOrigFn;
    v8::Global<v8::Function> reflectConstructFn;
    v8::Global<v8::Function> weakMapCtor;
    v8::Global<v8::Function> weakMapGet;
    v8::Global<v8::Function> weakMapSet;
    v8::Global<v8::String>   lengthKey;

    mutable std::mutex                                              mutex;
    std::atomic<std::int32_t>                                       nextHookId{1};
    std::atomic<std::uint64_t>                                      nextDetourId{1};
    std::atomic<std::size_t>                                        recordCount{0};
    std::vector<std::shared_ptr<HookedSfiRecord>>                   byHookIdVec;
    std::unordered_map<std::uint64_t, std::shared_ptr<DetourEntry>> byDetourId;

    [[nodiscard]] auto findRecordById(const std::int32_t hookId) const -> std::shared_ptr<HookedSfiRecord> {
        if (hookId <= 0) {
            return nullptr;
        }
        std::lock_guard lock(mutex);
        const auto      idx = static_cast<std::size_t>(hookId);
        return idx < byHookIdVec.size() ? byHookIdVec[idx] : nullptr;
    }

    [[nodiscard]] auto resolveContextFunctionProto(const v8::Local<v8::Context> ownerCtx,
                                                   const FunctionKindInfo& kindInfo) const -> v8::Local<v8::Value> {
        if (isolate == nullptr || ownerCtx.IsEmpty()) {
            return {};
        }
        const v8::Context::Scope scope(ownerCtx);
        if (!kindInfo.isAsync && !kindInfo.isGenerator && !kindInfo.isAsyncGenerator) {
            v8::Local<v8::Value> fnCtor;
            v8::Local<v8::Value> proto;
            if (ownerCtx->Global()
                        ->Get(ownerCtx, v8::String::NewFromUtf8Literal(isolate, "Function"))
                        .ToLocal(&fnCtor) &&
                fnCtor->IsObject() &&
                fnCtor.As<v8::Object>()
                        ->Get(ownerCtx, v8::String::NewFromUtf8Literal(isolate, "prototype"))
                        .ToLocal(&proto) &&
                proto->IsObject()) {
                return proto;
            }
            return {};
        }
        const std::string_view sampleSrc = kindInfo.isAsyncGenerator ? "(Object.getPrototypeOf(async function*(){}))"
                                           : kindInfo.isGenerator    ? "(Object.getPrototypeOf(function*(){}))"
                                                                     : "(Object.getPrototypeOf(async function(){}))";
        v8::Local<v8::Value>   proto;
        if (EvalEager(isolate, ownerCtx, sampleSrc).ToLocal(&proto) && proto->IsObject()) {
            return proto;
        }
        return {};
    }

    void syncRecordDispatchState(v8::Local<v8::Context> context, const std::shared_ptr<HookedSfiRecord>& rec) const {
        if (!rec) {
            return;
        }
        const auto              snapshot = std::make_shared<std::vector<std::shared_ptr<DetourEntry>>>();
        v8::Local<v8::Function> singleJsDetour;
        v8::Local<v8::Context>  singleOwnerCtx;
        bool                    singleHasOwnerCtx = false;
        bool                    canUseFastJs      = false;
        bool                    canUseMultiProto  = false;
        bool                    passthrough       = false;
        std::vector<std::pair<v8::Local<v8::Context>, v8::Local<v8::Function>>> multiEntries;
        {
            std::lock_guard dlock(rec->detoursMutex);
            snapshot->reserve(rec->detours.size());
            for (const auto& d: rec->detours) {
                if (!d || d->removed.load(std::memory_order_acquire) || !d->enabled.load(std::memory_order_acquire)) {
                    continue;
                }
                if (d->hasOwnerContext && d->weakOwnerContext.IsEmpty()) {
                    continue;
                }
                snapshot->push_back(d);
            }
            if (snapshot->empty()) {
                passthrough = true;
            } else if (snapshot->size() == 1) {
                if (const auto& only = (*snapshot)[0]; !only->nativeDetour && !only->jsDetour.IsEmpty()) {
                    singleJsDetour    = only->jsDetour.Get(isolate);
                    singleHasOwnerCtx = only->hasOwnerContext;
                    if (singleHasOwnerCtx && !only->weakOwnerContext.IsEmpty()) {
                        singleOwnerCtx = only->weakOwnerContext.Get(isolate);
                    }
                    canUseFastJs = true;
                }
            } else {
                bool allDistinctCtxJs = true;
                multiEntries.reserve(snapshot->size());
                for (const auto& d: *snapshot) {
                    if (d->nativeDetour || d->jsDetour.IsEmpty() || !d->hasOwnerContext ||
                        d->weakOwnerContext.IsEmpty()) {
                        allDistinctCtxJs = false;
                        break;
                    }
                    const auto c = d->weakOwnerContext.Get(isolate);
                    for (const auto& [prevCtx, prevFn]: multiEntries) {
                        if (prevCtx == c) {
                            allDistinctCtxJs = false;
                            break;
                        }
                    }
                    if (!allDistinctCtxJs) {
                        break;
                    }
                    multiEntries.emplace_back(c, d->jsDetour.Get(isolate));
                }
                canUseMultiProto = allDistinctCtxJs && !multiEntries.empty();
            }
            rec->activeChainSnapshot = snapshot;
        }

        if (context.IsEmpty() && isolate != nullptr) {
            context = isolate->GetCurrentContext();
        }
        v8::Local<v8::Value> ctxProto  = v8::Null(isolate);
        v8::Local<v8::Value> protoList = v8::Null(isolate);
        if (canUseFastJs && singleHasOwnerCtx) {
            if (const auto resolved = resolveContextFunctionProto(singleOwnerCtx, rec->kindInfo);
                !resolved.IsEmpty() && resolved->IsObject()) {
                ctxProto = resolved;
            } else {
                canUseFastJs = false;
            }
        } else if (canUseMultiProto && !context.IsEmpty()) {
            const auto arr = v8::Array::New(isolate, static_cast<int>(multiEntries.size() * 2));
            bool       ok  = true;
            std::vector<Addr> seenProtos;
            seenProtos.reserve(multiEntries.size());
            for (std::size_t i = 0; i < multiEntries.size(); ++i) {
                const auto p = resolveContextFunctionProto(multiEntries[i].first, rec->kindInfo);
                if (p.IsEmpty() || !p->IsObject()) {
                    ok = false;
                    break;
                }
                const Addr pAddr = V8AbiLayout::unwrapLocal(p);
                if (std::ranges::find(seenProtos, pAddr) != seenProtos.end()) {
                    ok = false;
                    break;
                }
                seenProtos.push_back(pAddr);
                (void) arr->Set(context, static_cast<std::uint32_t>(i * 2), p);
                (void) arr->Set(context, static_cast<std::uint32_t>(i * 2 + 1), multiEntries[i].second);
            }
            if (ok) {
                canUseFastJs = true;
                protoList    = arr;
            }
        }

        if (!context.IsEmpty() && !setSlotFn.IsEmpty() && !rec->origClosureWeakMap.IsEmpty()) {
            v8::Local<v8::Value> args[7] = {
                    v8::Integer::New(isolate, rec->hookId),
                    v8::Boolean::New(isolate, canUseFastJs),
                    (canUseFastJs && !singleJsDetour.IsEmpty()) ? v8::Local<v8::Value>(singleJsDetour)
                                                                : v8::Local<v8::Value>(v8::Null(isolate)),
                    rec->origClosureWeakMap.Get(isolate),
                    v8::Boolean::New(isolate, passthrough),
                    ctxProto,
                    protoList,
            };
            (void) setSlotFn.Get(isolate)->Call(context, v8::Undefined(isolate), 7, args);
        }
    }

    [[nodiscard]] auto mintOrigClosure(const v8::Local<v8::Context>            context,
                                       const std::shared_ptr<HookedSfiRecord>& rec,
                                       const v8::Local<v8::Function> calleeFn) const -> v8::MaybeLocal<v8::Function> {
        const auto           factory = rec->origFactoryFnStrong.Get(isolate);
        v8::Local<v8::Value> mintedVal;
        if (!factory->Call(context, v8::Undefined(isolate), 0, nullptr).ToLocal(&mintedVal) ||
            !mintedVal->IsFunction()) {
            return {};
        }
        const auto mintedFn = mintedVal.As<v8::Function>();

        const Addr calleeAddr = V8AbiLayout::unwrapLocal(calleeFn);
        const Addr mintedAddr = V8AbiLayout::unwrapLocal(mintedFn);
        if (const Addr calleeCtx = abi->readJsFunctionContext(calleeAddr); V8AbiLayout::isHeapObject(calleeCtx)) {
            abi->writeJsFunctionContext(mintedAddr, calleeCtx);
        }
        return mintedFn;
    }

    static void CloverMintOrigCallback(const v8::FunctionCallbackInfo<v8::Value>& info) {
        auto* iso = info.GetIsolate();
        if (info.Data().IsEmpty() || !info.Data()->IsExternal() || info.Length() < 2 || !info[1]->IsFunction()) {
            return;
        }
        const auto* self = static_cast<Impl*>(info.Data().As<v8::External>()->Value());
        if (self == nullptr || !self->initialized) {
            return;
        }
        const auto context = iso->GetCurrentContext();
        if (context.IsEmpty()) {
            return;
        }
        const std::int32_t hookId = info[0]->IsInt32() ? info[0].As<v8::Int32>()->Value() : 0;
        const auto         rec    = self->findRecordById(hookId);
        if (!rec) {
            return;
        }
        v8::Local<v8::Function> minted;
        if (self->mintOrigClosure(context, rec, info[1].As<v8::Function>()).ToLocal(&minted)) {
            info.GetReturnValue().Set(minted);
        }
    }

    [[nodiscard]] auto findRecordBySfiLocked(const Addr sfi) const noexcept -> std::shared_ptr<HookedSfiRecord> {
        for (const auto& rec: byHookIdVec) {
            if (rec && ReadGlobalRaw(rec->targetSfiStrong) == sfi) {
                return rec;
            }
        }
        return nullptr;
    }

    [[nodiscard]] auto getOrCreateOrigClosure(const v8::Local<v8::Context>            context,
                                              const std::shared_ptr<HookedSfiRecord>& rec,
                                              const v8::Local<v8::Function>           calleeFn) const
            -> v8::MaybeLocal<v8::Function> {
        const auto wm    = rec->origClosureWeakMap.Get(isolate);
        const auto wmGet = weakMapGet.Get(isolate);
        const auto wmSet = weakMapSet.Get(isolate);

        v8::Local<v8::Value> key = calleeFn;
        v8::Local<v8::Value> cached;
        if (wmGet->Call(context, wm, 1, &key).ToLocal(&cached) && cached->IsFunction()) {
            return cached.As<v8::Function>();
        }

        v8::Local<v8::Function> mintedFn;
        if (!mintOrigClosure(context, rec, calleeFn).ToLocal(&mintedFn)) {
            return {};
        }

        v8::Local<v8::Value> setArgs[2] = {calleeFn, mintedFn};
        (void) wmSet->Call(context, wm, 2, setArgs);
        return mintedFn;
    }

    [[nodiscard]] auto invokeOrigFunction(const v8::Local<v8::Context>             context,
                                          const std::shared_ptr<HookedSfiRecord>&  rec,
                                          const v8::Local<v8::Function>            calleeFn,
                                          const v8::Local<v8::Value>               receiver,
                                          const v8::Local<v8::Value>               newTarget,
                                          const std::vector<v8::Local<v8::Value>>& args) const
            -> v8::MaybeLocal<v8::Value> {
        v8::Local<v8::Function> origFn;
        if (!getOrCreateOrigClosure(context, rec, calleeFn).ToLocal(&origFn)) {
            return {};
        }

        if (!newTarget.IsEmpty() && !newTarget->IsUndefined()) {

            const auto argArr = v8::Array::New(isolate, static_cast<int>(args.size()));
            for (std::size_t i = 0; i < args.size(); ++i) {
                (void) argArr->Set(context, static_cast<std::uint32_t>(i), args[i]);
            }
            v8::Local<v8::Value> rcArgs[3] = {origFn, argArr, newTarget};
            return reflectConstructFn.Get(isolate)->Call(context, v8::Undefined(isolate), 3, rcArgs);
        }

        if (args.empty()) {
            return origFn->Call(context, receiver, 0, nullptr);
        }
        std::vector<v8::Local<v8::Value>> mutableArgs = args;
        return origFn->Call(context, receiver, static_cast<int>(mutableArgs.size()), mutableArgs.data());
    }

    static void JsOrigBridgeCallback(const v8::FunctionCallbackInfo<v8::Value>& info) {
        auto* isolate = info.GetIsolate();
        if (info.Length() < 2 || info[0].IsEmpty() || !info[0]->IsExternal()) {
            return;
        }
        const auto* state = static_cast<AsyncOrigBridgeState*>(info[0].As<v8::External>()->Value());
        if (state == nullptr || !state->alive || !state->alive->load(std::memory_order_acquire) ||
            state->self == nullptr || !state->self->initialized || !state->rec || state->calleeFn.IsEmpty()) {
            return;
        }

        auto context = isolate->GetCurrentContext();
        if (context.IsEmpty() && !state->savedContext.IsEmpty()) {
            context = state->savedContext.Get(isolate);
        }
        if (context.IsEmpty()) {
            return;
        }

        std::vector<v8::Local<v8::Value>> callArgs;
        if (info[1]->IsObject()) {
            const auto           argsObj = info[1].As<v8::Object>();
            v8::Local<v8::Value> lenVal;
            if (argsObj->Get(context, state->self->lengthKey.Get(isolate)).ToLocal(&lenVal) && lenVal->IsUint32()) {
                const auto len = lenVal.As<v8::Uint32>()->Value();
                callArgs.reserve(len);
                for (std::uint32_t i = 0; i < len; ++i) {
                    v8::Local<v8::Value> item;
                    callArgs.push_back(argsObj->Get(context, i).ToLocal(&item)
                                               ? item
                                               : v8::Local<v8::Value>(v8::Undefined(isolate)));
                }
            }
        }

        v8::Local<v8::Value> recv = state->defaultReceiver.IsEmpty() ? v8::Local<v8::Value>(v8::Undefined(isolate))
                                                                     : state->defaultReceiver.Get(isolate);
        if (!info.This().IsEmpty() && !info.This()->IsUndefined() && !info.This()->StrictEquals(context->Global())) {
            recv = info.This();
        }

        const auto calleeFn  = state->calleeFn.Get(isolate);
        const auto newTarget = state->newTarget.IsEmpty() ? v8::Local<v8::Value>(v8::Undefined(isolate))
                                                          : state->newTarget.Get(isolate);

        state->rec->inFlight.fetch_add(1, std::memory_order_acq_rel);
        struct RecGuard {
            std::atomic<std::uint32_t>* cnt;
            ~RecGuard() {
                cnt->fetch_sub(1, std::memory_order_release);
            }
        } recGuard{&state->rec->inFlight};

        v8::Local<v8::Value> ret;
        if (state->self
                    ->invokeChainStep(
                            context, state->rec, state->chain, state->nextIdx, calleeFn, recv, newTarget, callArgs)
                    .ToLocal(&ret)) {
            info.GetReturnValue().Set(ret);
        }
    }

    [[nodiscard]] auto invokeChainStep(v8::Local<v8::Context>                           context,
                                       const std::shared_ptr<HookedSfiRecord>&          rec,
                                       const std::vector<std::shared_ptr<DetourEntry>>& chain,
                                       const std::size_t                                idx,
                                       const v8::Local<v8::Function>                    calleeFn,
                                       const v8::Local<v8::Value>                       curReceiver,
                                       const v8::Local<v8::Value>                       newTarget,
                                       const std::vector<v8::Local<v8::Value>>& curArgs) -> v8::MaybeLocal<v8::Value> {

        v8::Local<v8::Context> calleeCtx;
        bool                   checkedCalleeCtx = false;
        std::size_t            cur              = idx;
        while (cur < chain.size()) {
            const auto& cand = chain[cur];
            if (cand->removed.load(std::memory_order_acquire) || !cand->enabled.load(std::memory_order_acquire)) {
                ++cur;
                continue;
            }
            if (cand->hasOwnerContext) {
                if (cand->weakOwnerContext.IsEmpty()) {
                    ++cur;
                    continue;
                }
                if (!checkedCalleeCtx) {
                    checkedCalleeCtx = true;
                    (void) calleeFn->GetCreationContext().ToLocal(&calleeCtx);
                }
                if (!calleeCtx.IsEmpty() && calleeCtx != cand->weakOwnerContext.Get(isolate)) {
                    ++cur;
                    continue;
                }
            }
            break;
        }
        if (cur >= chain.size()) {
            return invokeOrigFunction(context, rec, calleeFn, curReceiver, newTarget, curArgs);
        }

        const auto& entry = chain[cur];
        entry->inFlight.fetch_add(1, std::memory_order_acq_rel);
        struct EntryGuard {
            std::atomic<std::uint32_t>* cnt;
            ~EntryGuard() {
                cnt->fetch_sub(1, std::memory_order_release);
            }
        } entryGuard{&entry->inFlight};
        ActiveDetourScope activeScope(entry->id);

        NativeDetourFn          nativeCopy;
        v8::Local<v8::Function> jsCopy;
        {
            std::lock_guard dlock(rec->detoursMutex);
            if (!entry->removed.load(std::memory_order_acquire)) {
                nativeCopy = entry->nativeDetour;
                if (!entry->jsDetour.IsEmpty()) {
                    jsCopy = entry->jsDetour.Get(isolate);
                }
            }
        }

        if (nativeCopy) {
            auto nextFn = [this, context, rec, chain, nextIdx = cur + 1, calleeFn, newTarget](
                                  const v8::Local<v8::Value>               nextRecv,
                                  const std::vector<v8::Local<v8::Value>>& nextArgs) {
                return invokeChainStep(context, rec, chain, nextIdx, calleeFn, nextRecv, newTarget, nextArgs);
            };
            NativeCallContext callCtx{};
            callCtx.isolate      = isolate;
            callCtx.context      = context;
            callCtx.callee       = calleeFn;
            callCtx.receiver     = curReceiver;
            callCtx.newTarget    = newTarget;
            callCtx.args         = curArgs;
            callCtx.invokeNextFn = std::move(nextFn);
            return nativeCopy(callCtx);
        }

        if (!jsCopy.IsEmpty()) {
            auto* bridgeState    = new AsyncOrigBridgeState{};
            bridgeState->self    = this;
            bridgeState->alive   = aliveFlag;
            bridgeState->rec     = rec;
            bridgeState->chain   = chain;
            bridgeState->nextIdx = cur + 1;
            bridgeState->savedContext.Reset(isolate, context);
            bridgeState->calleeFn.Reset(isolate, calleeFn);
            bridgeState->defaultReceiver.Reset(isolate, curReceiver);
            bridgeState->newTarget.Reset(isolate, newTarget);

            const auto ext = v8::External::New(isolate, bridgeState);
            bridgeState->weakExt.Reset(isolate, ext);
            bridgeState->weakExt.SetWeak(
                    bridgeState,
                    [](const v8::WeakCallbackInfo<AsyncOrigBridgeState>& wi) {
                        auto* st = wi.GetParameter();
                        st->weakExt.Reset();
                        delete st;
                    },
                    v8::WeakCallbackType::kParameter);

            v8::Local<v8::Value> mkArgs[2] = {slowOrigBridgeFn.Get(isolate), ext};
            v8::Local<v8::Value> origBridgeVal;
            if (!makeSlowOrigFn.Get(isolate)
                         ->Call(context, v8::Undefined(isolate), 2, mkArgs)
                         .ToLocal(&origBridgeVal) ||
                !origBridgeVal->IsFunction()) {
                return {};
            }
            const auto                        origBridgeFn = origBridgeVal.As<v8::Function>();
            std::vector<v8::Local<v8::Value>> jsCallArgs;
            jsCallArgs.reserve(curArgs.size() + 1);
            jsCallArgs.push_back(origBridgeFn);
            for (const auto& a: curArgs) {
                jsCallArgs.push_back(a);
            }
            return jsCopy->Call(context, curReceiver, static_cast<int>(jsCallArgs.size()), jsCallArgs.data());
        }

        return invokeChainStep(context, rec, chain, cur + 1, calleeFn, curReceiver, newTarget, curArgs);
    }

    static void CloverDispatchCallback(const v8::FunctionCallbackInfo<v8::Value>& info) {
        auto* isolate = info.GetIsolate();
        if (info.Data().IsEmpty() || !info.Data()->IsExternal() || info.Length() < 5) {
            return;
        }
        auto* self = static_cast<Impl*>(info.Data().As<v8::External>()->Value());
        if (self == nullptr || !self->initialized) {
            return;
        }

        const auto context = isolate->GetCurrentContext();
        if (context.IsEmpty()) {
            return;
        }

        const std::int32_t hookId = info[0]->IsInt32() ? info[0].As<v8::Int32>()->Value() : 0;
        if (!info[1]->IsFunction()) {
            return;
        }
        const auto calleeFn  = info[1].As<v8::Function>();
        const auto receiver  = info[2];
        const auto newTarget = info[3];
        const auto argsVal   = info[4];

        const auto rec = self->findRecordById(hookId);
        if (!rec) {
            return;
        }

        rec->inFlight.fetch_add(1, std::memory_order_acq_rel);
        struct RecGuard {
            std::atomic<std::uint32_t>* cnt;
            ~RecGuard() {
                cnt->fetch_sub(1, std::memory_order_release);
            }
        } recGuard{&rec->inFlight};

        std::vector<v8::Local<v8::Value>> args;
        if (argsVal->IsObject()) {
            const auto           argsObj = argsVal.As<v8::Object>();
            v8::Local<v8::Value> lenVal;
            if (argsObj->Get(context, self->lengthKey.Get(isolate)).ToLocal(&lenVal) && lenVal->IsUint32()) {
                const auto len = lenVal.As<v8::Uint32>()->Value();
                args.reserve(len);
                for (std::uint32_t i = 0; i < len; ++i) {
                    v8::Local<v8::Value> item;
                    if (argsObj->Get(context, i).ToLocal(&item)) {
                        args.push_back(item);
                    } else {
                        args.push_back(v8::Undefined(isolate));
                    }
                }
            }
        }

        std::shared_ptr<const std::vector<std::shared_ptr<DetourEntry>>> chainPtr;
        {
            std::lock_guard lock(rec->detoursMutex);
            chainPtr = rec->activeChainSnapshot;
        }
        static constexpr std::vector<std::shared_ptr<DetourEntry>> kEmptyChain;
        const auto&                                                chain = chainPtr ? *chainPtr : kEmptyChain;

        v8::Local<v8::Value> result;
        if (self->invokeChainStep(context, rec, chain, 0, calleeFn, receiver, newTarget, args).ToLocal(&result)) {
            info.GetReturnValue().Set(result);
        }
    }

    void applyRecordStateToTargetSfi(const v8::Local<v8::Context>            context,
                                     const std::shared_ptr<HookedSfiRecord>& rec,
                                     const bool                              wantTrampoline,
                                     const v8::Local<v8::Function>           knownClosure,
                                     const bool                              deoptExisting) const {
        const Addr targetSfi = V8AbiLayout::unwrapLocal(rec->targetSfiStrong.Get(isolate));
        if (!V8AbiLayout::isHeapObject(targetSfi)) {
            return;
        }

        const bool mutateFeedbackMetadata = !rec->trampolineReusesOrigFm;
        if (deoptGate != nullptr) {
            if (deoptExisting && !context.IsEmpty()) {
                deoptGate->drainPendingBaselineInstall(isolate, context);
            }
            const Addr curSfi = V8AbiLayout::unwrapLocal(rec->targetSfiStrong.Get(isolate));
            if (!V8AbiLayout::isHeapObject(curSfi)) {
                return;
            }
            const bool targetIsHotJit =
                    abi->isSfiCompiledToBaselineOrJit(curSfi) ||
                    (!knownClosure.IsEmpty() && abi->isJsFunctionJitCompiled(V8AbiLayout::unwrapLocal(knownClosure)));
            const bool needHeapDeopt =
                    deoptExisting && !context.IsEmpty() && (mutateFeedbackMetadata || targetIsHotJit);
            if (needHeapDeopt) {
                (void) deoptGate->deoptimizeForSfi(isolate, context, curSfi, true);
            }
            if (!knownClosure.IsEmpty()) {
                deoptGate->resetSingleClosure(V8AbiLayout::unwrapLocal(knownClosure), mutateFeedbackMetadata);
            }
        }

        const Addr liveTargetSfi = V8AbiLayout::unwrapLocal(rec->targetSfiStrong.Get(isolate));
        if (!V8AbiLayout::isHeapObject(liveTargetSfi)) {
            return;
        }
        const std::uint64_t desiredData = wantTrampoline ? rec->activeTrampolineTrustedDataRaw(isolate, *abi)
                                                         : rec->activeBaseTrustedDataRaw(isolate, *abi);
        const Addr          desiredBc =
                wantTrampoline ? rec->currentTrampolineBytecode(isolate, *abi) : rec->activeBaseBytecode(isolate, *abi);
        const Addr desiredFm = mutateFeedbackMetadata
                                       ? (wantTrampoline ? rec->currentTrampolineFeedbackMetadata(isolate)
                                                         : rec->activeBaseFeedbackMetadata(isolate))
                                       : 0;

        if (desiredData != 0) {
            abi->writeSfiTrustedDataRaw(liveTargetSfi, desiredData);
        }
        if (mutateFeedbackMetadata && desiredFm != 0 && abi->sfiOuterScopeOrFeedbackMetadataOffset >= 0) {
            abi->writeSfiFeedbackMetadata(liveTargetSfi, desiredFm);
        }
        rec->trampolineInstalled = wantTrampoline;

        if (deoptGate != nullptr) {
            if (wantTrampoline || rec->patchedTrustedDataRaw != 0) {
                deoptGate->pinSfi(
                        liveTargetSfi, abi->sfiTrustedFunctionDataIsIndirect ? desiredData : 0, desiredBc, desiredFm);
            } else {
                deoptGate->unpinSfi(liveTargetSfi);
            }
        }
    }

    [[nodiscard]] static bool hasAnyEnabledDetour(const std::shared_ptr<HookedSfiRecord>& rec) {
        std::lock_guard lock(rec->detoursMutex);
        for (const auto& d: rec->detours) {
            if (d && !d->removed.load(std::memory_order_acquire) && d->enabled.load(std::memory_order_acquire)) {
                return true;
            }
        }
        return false;
    }

    static void WaitQuiesce(const std::atomic<std::uint32_t>& counter) noexcept {

        const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(50);
        while (counter.load(std::memory_order_acquire) > 0 && std::chrono::steady_clock::now() < deadline) {
            std::this_thread::yield();
        }
    }
};

SfiTrampolineManager::SfiTrampolineManager() = default;
SfiTrampolineManager::~SfiTrampolineManager() {
    shutdown();
}

auto SfiTrampolineManager::initialize(v8::Isolate*                 isolate,
                                      const v8::Local<v8::Context> context,
                                      const V8AbiLayout*           abi,
                                      V8DeoptGate*                 deoptGate,
                                      const IgnitionTable*         table,
                                      const bool                   promoteNow) -> Expected<void> {
    if (isolate == nullptr || context.IsEmpty() || abi == nullptr || !abi->valid) {
        return Unexpected(MakeTrampolineError("SfiTrampolineManager::initialize: invalid arguments",
                                              CommonErrorCode::InvalidArgument));
    }
    if (!mImpl) {
        mImpl = std::make_unique<Impl>();
    }
    if (mImpl->initialized) {
        return {};
    }

    const v8::HandleScope    scope(isolate);
    const v8::Context::Scope ctxScope(context);

    mImpl->isolate   = isolate;
    mImpl->abi       = abi;
    mImpl->deoptGate = deoptGate;
    mImpl->table     = table;

    const auto              ext = v8::External::New(isolate, mImpl.get());
    v8::Local<v8::Function> dispFn;
    v8::Local<v8::Function> mintFn;
    v8::Local<v8::Function> slowBridgeFn;
    if (!v8::Function::New(context, &Impl::CloverDispatchCallback, ext, 5, v8::ConstructorBehavior::kThrow)
                 .ToLocal(&dispFn) ||
        !v8::Function::New(context, &Impl::CloverMintOrigCallback, ext, 2, v8::ConstructorBehavior::kThrow)
                 .ToLocal(&mintFn) ||
        !v8::Function::New(context, &Impl::JsOrigBridgeCallback, ext, 2, v8::ConstructorBehavior::kThrow)
                 .ToLocal(&slowBridgeFn)) {
        return Unexpected(MakeTrampolineError("SfiTrampolineManager: failed to create dispatch callbacks"));
    }

    static constexpr std::string_view kFastRuntimeSrc = R"JS(
(function(slowDispatch, mintOrig) {
    "use strict";
    const slots = [];
    const getProto = Object.getPrototypeOf;
    const gThis = globalThis;
    function fastDispatch(id, callee, recv, newTarget, args) {
        const s = slots[id];
        if (s !== undefined && newTarget === undefined) {
            if (s.passthrough) {
                const wm = s.wm;
                let orig = wm.get(callee);
                if (orig === undefined) {
                    orig = mintOrig(id, callee);
                    if (orig === undefined) return undefined;
                    wm.set(callee, orig);
                }
                return orig.apply(recv, args);
            }
            if (s.fast) {
                let detour = s.detour;
                if (s.byProto !== null) {
                    detour = s.byProto.get(getProto(callee));
                    if (detour === undefined) {
                        const wm = s.wm;
                        let orig = wm.get(callee);
                        if (orig === undefined) {
                            orig = mintOrig(id, callee);
                            if (orig === undefined) return undefined;
                            wm.set(callee, orig);
                        }
                        return orig.apply(recv, args);
                    }
                } else if (s.ctxProto !== null && getProto(callee) !== s.ctxProto) {
                    const wm = s.wm;
                    let orig = wm.get(callee);
                    if (orig === undefined) {
                        orig = mintOrig(id, callee);
                        if (orig === undefined) return undefined;
                        wm.set(callee, orig);
                    }
                    return orig.apply(recv, args);
                }
                const wm = s.wm;
                const origArg = function() {
                    let orig = wm.get(callee);
                    if (orig === undefined) {
                        orig = mintOrig(id, callee);
                        if (orig === undefined) return undefined;
                        wm.set(callee, orig);
                    }
                    const t = (this === undefined || this === gThis) ? recv : this;
                    return orig.apply(t, arguments);
                };
                const n = args.length;
                if (n === 0) return detour.call(recv, origArg);
                if (n === 1) return detour.call(recv, origArg, args[0]);
                if (n === 2) return detour.call(recv, origArg, args[0], args[1]);
                if (n === 3) return detour.call(recv, origArg, args[0], args[1], args[2]);
                const callArgs = new Array(n + 1);
                callArgs[0] = origArg;
                for (let i = 0; i < n; ++i) callArgs[i + 1] = args[i];
                return detour.apply(recv, callArgs);
            }
        }
        return slowDispatch(id, callee, recv, newTarget, args);
    }
    function setSlot(id, fast, detour, wm, passthrough, ctxProto, protoList) {
        let s = slots[id];
        if (s === undefined) {
            s = { fast: false, passthrough: false, detour: null, wm: wm, ctxProto: null, byProto: null };
            slots[id] = s;
        }
        s.fast = !!fast;
        s.passthrough = !!passthrough;
        s.detour = detour || null;
        s.ctxProto = ctxProto || null;
        if (protoList !== null && protoList !== undefined) {
            const m = new Map();
            for (let i = 0; i < protoList.length; i += 2) {
                m.set(protoList[i], protoList[i + 1]);
            }
            s.byProto = m;
        } else {
            s.byProto = null;
        }
        if (wm !== undefined && wm !== null) s.wm = wm;
    }
    function makeSlowOrig(bridgeFn, ext) {
        return function() {
            return bridgeFn.call(this, ext, arguments);
        };
    }
    return {
        fastDispatch,
        setSlot,
        makeSlowOrig,
        rc: Reflect.construct,
        wmCtor: WeakMap,
        wmGet: WeakMap.prototype.get,
        wmSet: WeakMap.prototype.set,
    };
})
)JS";

    v8::Local<v8::Value> factoryVal;
    if (!EvalEager(isolate, context, kFastRuntimeSrc).ToLocal(&factoryVal) || !factoryVal->IsFunction()) {
        return Unexpected(MakeTrampolineError("SfiTrampolineManager: failed to compile JS fast-dispatch runtime"));
    }
    v8::Local<v8::Value> initArgs[2] = {dispFn, mintFn};
    v8::Local<v8::Value> helpersVal;
    if (!factoryVal.As<v8::Function>()->Call(context, v8::Undefined(isolate), 2, initArgs).ToLocal(&helpersVal) ||
        !helpersVal->IsObject()) {
        return Unexpected(MakeTrampolineError("SfiTrampolineManager: failed to initialize JS fast-dispatch runtime"));
    }
    const auto helpersObj = helpersVal.As<v8::Object>();
    auto       getHelper  = [&](const char* k) -> v8::Local<v8::Function> {
        v8::Local<v8::Value> v;
        if (helpersObj->Get(context, v8::String::NewFromUtf8(isolate, k).ToLocalChecked()).ToLocal(&v) &&
            v->IsFunction()) {
            return v.As<v8::Function>();
        }
        return {};
    };

    const auto fastDisp   = getHelper("fastDispatch");
    const auto setSlot    = getHelper("setSlot");
    const auto mkSlowOrig = getHelper("makeSlowOrig");
    const auto rc         = getHelper("rc");
    const auto wmCtor     = getHelper("wmCtor");
    const auto wmGet      = getHelper("wmGet");
    const auto wmSet      = getHelper("wmSet");
    if (fastDisp.IsEmpty() || setSlot.IsEmpty() || mkSlowOrig.IsEmpty() || rc.IsEmpty() || wmCtor.IsEmpty() ||
        wmGet.IsEmpty() || wmSet.IsEmpty()) {
        return Unexpected(MakeTrampolineError("SfiTrampolineManager: missing JS runtime helpers"));
    }

    mImpl->dispatchFn.Reset(isolate, dispFn);
    mImpl->mintOrigFn.Reset(isolate, mintFn);
    mImpl->slowOrigBridgeFn.Reset(isolate, slowBridgeFn);
    mImpl->fastDispatchFn.Reset(isolate, fastDisp);
    mImpl->setSlotFn.Reset(isolate, setSlot);
    mImpl->makeSlowOrigFn.Reset(isolate, mkSlowOrig);
    mImpl->reflectConstructFn.Reset(isolate, rc);
    mImpl->weakMapCtor.Reset(isolate, wmCtor);
    mImpl->weakMapGet.Reset(isolate, wmGet);
    mImpl->weakMapSet.Reset(isolate, wmSet);
    mImpl->lengthKey.Reset(
            isolate, v8::String::NewFromUtf8(isolate, "length", v8::NewStringType::kInternalized, 6).ToLocalChecked());

    if (promoteNow) {
        PromoteToOldSpace(isolate, context, mImpl->fastDispatchFn);
    }

    mImpl->aliveFlag->store(true, std::memory_order_release);
    mImpl->initialized = true;
    return {};
}

void SfiTrampolineManager::shutdown() const noexcept {
    if (!mImpl || !mImpl->initialized) {
        return;
    }
    mImpl->aliveFlag->store(false, std::memory_order_release);
    std::vector<std::shared_ptr<HookedSfiRecord>> records;
    {
        std::lock_guard lock(mImpl->mutex);
        records.swap(mImpl->byHookIdVec);
        mImpl->byDetourId.clear();
        mImpl->recordCount.store(0, std::memory_order_release);
    }

    if (mImpl->isolate != nullptr) {
        const v8::HandleScope scope(mImpl->isolate);
        for (const auto& rec: records) {
            if (!rec) {
                continue;
            }
            if (!rec->targetSfiStrong.IsEmpty() && mImpl->abi != nullptr && mImpl->abi->valid) {
                if (const Addr sfi = V8AbiLayout::unwrapLocal(rec->targetSfiStrong.Get(mImpl->isolate));
                    V8AbiLayout::isHeapObject(sfi)) {
                    const Addr origBc   = rec->currentOrigBytecode(mImpl->isolate, *mImpl->abi);
                    const auto origData = mImpl->abi->sfiTrustedFunctionDataIsIndirect ? rec->origTrustedDataRaw
                                          : mImpl->abi->pointerCompression ? static_cast<std::uint32_t>(origBc)
                                                                           : static_cast<std::uint64_t>(origBc);
                    if (origData != 0) {
                        mImpl->abi->writeSfiTrustedDataRaw(sfi, origData);
                    }
                    if (const Addr origFm = rec->currentOrigFeedbackMetadata(mImpl->isolate);
                        origFm != 0 && mImpl->abi->sfiOuterScopeOrFeedbackMetadataOffset >= 0) {
                        mImpl->abi->writeSfiFeedbackMetadata(sfi, origFm);
                    }
                    if (mImpl->deoptGate != nullptr) {
                        mImpl->deoptGate->unpinSfi(sfi);
                    }
                }
            }
            {
                std::lock_guard dlock(rec->detoursMutex);
                for (auto& d: rec->detours) {
                    if (d) {
                        d->removed.store(true, std::memory_order_release);
                        d->jsDetour.Reset();
                        d->weakOwnerContext.Reset();
                    }
                }
                rec->detours.clear();
            }
            rec->targetSfiStrong.Reset();
            rec->shadowSfiStrong.Reset();
            rec->origBytecodeStrong.Reset();
            rec->origFeedbackMetadataStrong.Reset();
            rec->patchedBytecodeStrong.Reset();
            rec->patchedFeedbackMetadataStrong.Reset();
            rec->trampolineBytecodeStrong.Reset();
            rec->trampolineFeedbackMetadataStrong.Reset();
            rec->trampolineFnStrong.Reset();
            rec->origFactoryFnStrong.Reset();
            rec->origClosureWeakMap.Reset();
        }
    }

    mImpl->dispatchFn.Reset();
    mImpl->mintOrigFn.Reset();
    mImpl->slowOrigBridgeFn.Reset();
    mImpl->fastDispatchFn.Reset();
    mImpl->setSlotFn.Reset();
    mImpl->makeSlowOrigFn.Reset();
    mImpl->reflectConstructFn.Reset();
    mImpl->weakMapCtor.Reset();
    mImpl->weakMapGet.Reset();
    mImpl->weakMapSet.Reset();
    mImpl->lengthKey.Reset();
    mImpl->initialized = false;
}

bool SfiTrampolineManager::isInitialized() const noexcept {
    return mImpl && mImpl->initialized;
}

bool SfiTrampolineManager::needsHeapDeoptForSfi(const Addr targetSfi) const noexcept {
    if (!mImpl || !mImpl->initialized || mImpl->abi == nullptr || !V8AbiLayout::isHeapObject(targetSfi)) {
        return true;
    }
    if (mImpl->recordCount.load(std::memory_order_acquire) != 0) {
        std::lock_guard lock(mImpl->mutex);
        if (const auto rec = mImpl->findRecordBySfiLocked(targetSfi); rec && rec->trampolineInstalled) {
            return false;
        }
    }
    if (mImpl->abi->isSfiCompiledToBaselineOrJit(targetSfi)) {
        return true;
    }
    if (mImpl->table != nullptr && mImpl->table->canEmitZeroFeedbackCall()) {
        return false;
    }
    const Addr origBc = mImpl->abi->readSfiBytecodeArray(targetSfi);
    return !FindReusableCallFeedbackSlot(mImpl->table, *mImpl->abi, origBc).has_value();
}

bool SfiTrampolineManager::reusesOrigFeedbackMetadata(const Addr targetSfi) const noexcept {
    if (!mImpl || !mImpl->initialized || !V8AbiLayout::isHeapObject(targetSfi)) {
        return false;
    }
    std::lock_guard lock(mImpl->mutex);
    const auto      rec = mImpl->findRecordBySfiLocked(targetSfi);
    return rec && rec->trampolineReusesOrigFm;
}

auto SfiTrampolineManager::addDetour(const v8::Local<v8::Context>  context,
                                     const Addr                    targetSfi,
                                     const DetourSpec&             spec,
                                     const v8::Local<v8::Function> knownClosure,
                                     const bool                    deoptExisting) const -> Expected<std::uint64_t> {
    if (!mImpl || !mImpl->initialized) {
        return Unexpected(MakeTrampolineError("SfiTrampolineManager is not initialized"));
    }
    if (context.IsEmpty() || !V8AbiLayout::isHeapObject(targetSfi)) {
        return Unexpected(MakeTrampolineError("SfiTrampolineManager::addDetour: invalid target SFI",
                                              CommonErrorCode::InvalidArgument));
    }
    if (!spec.nativeDetour && spec.jsDetour.IsEmpty()) {
        return Unexpected(MakeTrampolineError("SfiTrampolineManager::addDetour: detour callback is empty",
                                              CommonErrorCode::InvalidArgument));
    }

    const v8::HandleScope    scope(mImpl->isolate);
    const v8::Context::Scope ctxScope(context);

    const auto targetSfiHandle = V8AbiLayout::wrapAddress(mImpl->isolate, targetSfi);
    if (targetSfiHandle.IsEmpty()) {
        return Unexpected(MakeTrampolineError("SfiTrampolineManager::addDetour: failed to wrap target SFI"));
    }

    std::shared_ptr<HookedSfiRecord> rec;
    bool                             newlyCreated = false;
    {
        std::lock_guard lock(mImpl->mutex);
        rec = mImpl->findRecordBySfiLocked(V8AbiLayout::unwrapLocal(targetSfiHandle));
    }

    if (!rec) {
        const Addr curSfi0 = V8AbiLayout::unwrapLocal(targetSfiHandle);
        const Addr origBc0 = mImpl->abi->readSfiBytecodeArray(curSfi0);
        if (origBc0 == 0) {
            return Unexpected(
                    MakeTrampolineError("SfiTrampolineManager::addDetour: target SFI has no compiled BytecodeArray"));
        }

        const std::int32_t hookId = mImpl->nextHookId.fetch_add(1, std::memory_order_acq_rel);
        std::uint16_t      arity  = mImpl->abi->readSfiFormalParamCount(curSfi0);
        if (const std::int32_t bcParams = mImpl->abi->readBytecodeParameterCount(origBc0); bcParams >= 1) {
            arity = static_cast<std::uint16_t>(bcParams - 1);
        }
        const FunctionKindInfo kindInfo         = InspectSfiKind(*mImpl->abi, curSfi0);
        const auto             reusableCallSlot = FindReusableCallFeedbackSlot(mImpl->table, *mImpl->abi, origBc0);

        auto factoryRes = CompileOrigFactory(mImpl->isolate, context, *mImpl->abi, targetSfiHandle, arity, kindInfo);
        if (!factoryRes) {
            return Unexpected(factoryRes.error());
        }

        auto trampRes = CompileTrampoline(mImpl->isolate,
                                          context,
                                          *mImpl->abi,
                                          mImpl->table,
                                          mImpl->fastDispatchFn,
                                          hookId,
                                          arity,
                                          kindInfo,
                                          reusableCallSlot);
        if (!trampRes) {
            return Unexpected(trampRes.error());
        }

        v8::Local<v8::Object> wmObj;
        if (!mImpl->weakMapCtor.Get(mImpl->isolate)->NewInstance(context, 0, nullptr).ToLocal(&wmObj)) {
            return Unexpected(MakeTrampolineError("SfiTrampolineManager: failed to create WeakMap"));
        }

        const Addr liveSfi = V8AbiLayout::unwrapLocal(targetSfiHandle);
        const Addr origBc  = mImpl->abi->readSfiBytecodeArray(liveSfi);
        const Addr origFm  = mImpl->abi->readSfiFeedbackMetadata(liveSfi);

        rec                         = std::make_shared<HookedSfiRecord>();
        rec->hookId                 = hookId;
        rec->arity                  = arity;
        rec->kindInfo               = kindInfo;
        rec->trampolineReusesOrigFm = trampRes->reusesOrigFeedbackMetadata;

        rec->origTrustedDataRaw       = mImpl->abi->readSfiBytecodeTrustedDataRaw(liveSfi);
        rec->trampolineTrustedDataRaw = trampRes->trustedDataRaw;

        rec->targetSfiStrong.Reset(mImpl->isolate, targetSfiHandle);
        rec->shadowSfiStrong     = std::move(factoryRes->second);
        rec->origFactoryFnStrong = std::move(factoryRes->first);
        if (!mImpl->abi->sfiTrustedFunctionDataIsIndirect) {
            rec->origBytecodeStrong.Reset(mImpl->isolate, V8AbiLayout::wrapAddress(mImpl->isolate, origBc));
        }
        if (origFm != 0) {
            rec->origFeedbackMetadataStrong.Reset(mImpl->isolate, V8AbiLayout::wrapAddress(mImpl->isolate, origFm));
        }
        rec->trampolineFnStrong               = std::move(trampRes->trampolineFn);
        rec->trampolineBytecodeStrong         = std::move(trampRes->bytecodeStrong);
        rec->trampolineFeedbackMetadataStrong = std::move(trampRes->feedbackMetadataStrong);
        rec->origClosureWeakMap.Reset(mImpl->isolate, wmObj);

        std::lock_guard lock(mImpl->mutex);
        if (hookId > 0) {
            const auto idx = static_cast<std::size_t>(hookId);
            if (mImpl->byHookIdVec.size() <= idx) {
                mImpl->byHookIdVec.resize(idx + 1);
            }
            mImpl->byHookIdVec[idx] = rec;
            mImpl->recordCount.fetch_add(1, std::memory_order_release);
        }
        newlyCreated = true;
    }

    auto entry      = std::make_shared<DetourEntry>();
    entry->id       = mImpl->nextDetourId.fetch_add(1, std::memory_order_acq_rel);
    entry->hookId   = rec->hookId;
    entry->owner    = spec.owner;
    entry->priority = spec.priority;
    entry->enabled.store(spec.enabled, std::memory_order_release);
    entry->nativeDetour = spec.nativeDetour;
    if (!spec.jsDetour.IsEmpty()) {
        entry->jsDetour.Reset(mImpl->isolate, spec.jsDetour);
    }
    if (!spec.ownerContext.IsEmpty()) {
        entry->hasOwnerContext = true;
        entry->weakOwnerContext.Reset(mImpl->isolate, spec.ownerContext);
        entry->weakOwnerContext.SetWeak();
    }

    {
        std::lock_guard dlock(rec->detoursMutex);
        rec->detours.push_back(entry);
        std::ranges::stable_sort(rec->detours, [](const auto& a, const auto& b) { return a->priority > b->priority; });
    }
    {
        std::lock_guard lock(mImpl->mutex);
        mImpl->byDetourId.emplace(entry->id, entry);
    }

    mImpl->syncRecordDispatchState(context, rec);

    if (spec.enabled && (!rec->trampolineInstalled || newlyCreated)) {
        mImpl->applyRecordStateToTargetSfi(context, rec, true, knownClosure, deoptExisting);
    }

    return entry->id;
}

auto SfiTrampolineManager::enableDetour(const v8::Local<v8::Context> context, const std::uint64_t detourId) const
        -> Expected<void> {
    if (!mImpl || !mImpl->initialized) {
        return Unexpected(MakeTrampolineError("SfiTrampolineManager is not initialized"));
    }
    std::shared_ptr<DetourEntry>     entry;
    std::shared_ptr<HookedSfiRecord> rec;
    {
        std::lock_guard lock(mImpl->mutex);
        if (const auto it = mImpl->byDetourId.find(detourId); it != mImpl->byDetourId.end()) {
            entry = it->second;
            if (const auto idx = static_cast<std::size_t>(entry->hookId);
                entry->hookId > 0 && idx < mImpl->byHookIdVec.size()) {
                rec = mImpl->byHookIdVec[idx];
            }
        }
    }
    if (!entry || !rec || entry->removed.load(std::memory_order_acquire)) {
        return Unexpected(MakeTrampolineError("Detour handle is invalid or removed", CommonErrorCode::InvalidArgument));
    }
    entry->enabled.store(true, std::memory_order_release);
    {
        const v8::HandleScope scope(mImpl->isolate);
        if (const auto ctx = !context.IsEmpty() ? context : mImpl->isolate->GetCurrentContext(); !ctx.IsEmpty()) {
            const v8::Context::Scope ctxScope(ctx);
            mImpl->syncRecordDispatchState(ctx, rec);
        }
    }
    if (!rec->trampolineInstalled) {
        const v8::HandleScope scope(mImpl->isolate);
        mImpl->applyRecordStateToTargetSfi(context, rec, true, {}, true);
    }
    return {};
}

auto SfiTrampolineManager::disableDetour(const v8::Local<v8::Context> context, const std::uint64_t detourId) const
        -> Expected<void> {
    if (!mImpl || !mImpl->initialized) {
        return Unexpected(MakeTrampolineError("SfiTrampolineManager is not initialized"));
    }
    std::shared_ptr<DetourEntry>     entry;
    std::shared_ptr<HookedSfiRecord> rec;
    {
        std::lock_guard lock(mImpl->mutex);
        if (const auto it = mImpl->byDetourId.find(detourId); it != mImpl->byDetourId.end()) {
            entry = it->second;
            if (const auto idx = static_cast<std::size_t>(entry->hookId);
                entry->hookId > 0 && idx < mImpl->byHookIdVec.size()) {
                rec = mImpl->byHookIdVec[idx];
            }
        }
    }
    if (!entry || !rec || entry->removed.load(std::memory_order_acquire)) {
        return Unexpected(MakeTrampolineError("Detour handle is invalid or removed", CommonErrorCode::InvalidArgument));
    }
    entry->enabled.store(false, std::memory_order_release);
    {
        const v8::HandleScope scope(mImpl->isolate);
        if (const auto ctx = !context.IsEmpty() ? context : mImpl->isolate->GetCurrentContext(); !ctx.IsEmpty()) {
            const v8::Context::Scope ctxScope(ctx);
            mImpl->syncRecordDispatchState(ctx, rec);
        }
    }

    return {};
}

auto SfiTrampolineManager::removeDetour(const v8::Local<v8::Context> context, const std::uint64_t detourId)
        -> Expected<void> {
    if (!mImpl || !mImpl->initialized) {
        return {};
    }
    std::shared_ptr<DetourEntry>     entry;
    std::shared_ptr<HookedSfiRecord> rec;
    {
        std::lock_guard lock(mImpl->mutex);
        const auto      it = mImpl->byDetourId.find(detourId);
        if (it == mImpl->byDetourId.end()) {
            return {};
        }
        entry = std::move(it->second);
        mImpl->byDetourId.erase(it);
        if (const auto idx = static_cast<std::size_t>(entry->hookId);
            entry->hookId > 0 && idx < mImpl->byHookIdVec.size()) {
            rec = mImpl->byHookIdVec[idx];
        }
    }
    if (!entry) {
        return {};
    }
    entry->enabled.store(false, std::memory_order_release);
    entry->removed.store(true, std::memory_order_release);

    if (rec) {
        {
            std::lock_guard dlock(rec->detoursMutex);
            std::erase_if(rec->detours, [&](const auto& d) { return !d || d->id == detourId; });
        }
        {
            const v8::HandleScope scope(mImpl->isolate);
            if (const auto ctx = !context.IsEmpty() ? context : mImpl->isolate->GetCurrentContext(); !ctx.IsEmpty()) {
                const v8::Context::Scope ctxScope(ctx);
                mImpl->syncRecordDispatchState(ctx, rec);
            }
        }
    }
    if (!IsDetourOnCurrentThread(detourId)) {
        Impl::WaitQuiesce(entry->inFlight);
    }
    if (rec) {
        std::lock_guard dlock(rec->detoursMutex);
        entry->nativeDetour = nullptr;
        entry->jsDetour.Reset();
        entry->weakOwnerContext.Reset();
    } else {
        entry->nativeDetour = nullptr;
        entry->jsDetour.Reset();
        entry->weakOwnerContext.Reset();
    }
    return {};
}

bool SfiTrampolineManager::isDetourEnabled(const std::uint64_t detourId) const noexcept {
    if (!mImpl || !mImpl->initialized) {
        return false;
    }
    std::lock_guard lock(mImpl->mutex);
    if (const auto it = mImpl->byDetourId.find(detourId); it != mImpl->byDetourId.end() && it->second) {
        return !it->second->removed.load(std::memory_order_acquire) &&
               it->second->enabled.load(std::memory_order_acquire);
    }
    return false;
}

void SfiTrampolineManager::removeAllForOwner(const v8::Local<v8::Context> context, const std::string_view owner) {
    if (!mImpl || !mImpl->initialized || owner.empty()) {
        return;
    }
    std::vector<std::uint64_t> ids;
    {
        std::lock_guard lock(mImpl->mutex);
        for (const auto& [id, d]: mImpl->byDetourId) {
            if (d && d->owner == owner) {
                ids.push_back(id);
            }
        }
    }
    for (const auto id: ids) {
        (void) removeDetour(context, id);
    }
}

void SfiTrampolineManager::setPatchedBaseBytecode(const Addr                 targetSfi,
                                                  const v8::Local<v8::Value> bytecodeStrongRef,
                                                  const std::uint64_t        patchedTrustedDataRaw,
                                                  const Addr                 patchedFeedbackMetadata) const {
    if (!mImpl || !mImpl->initialized) {
        return;
    }
    std::shared_ptr<HookedSfiRecord> rec;
    {
        std::lock_guard lock(mImpl->mutex);
        rec = mImpl->findRecordBySfiLocked(targetSfi);
    }
    if (!rec) {
        return;
    }
    rec->patchedTrustedDataRaw = patchedTrustedDataRaw;
    if (!mImpl->abi->sfiTrustedFunctionDataIsIndirect && !bytecodeStrongRef.IsEmpty()) {
        rec->patchedBytecodeStrong.Reset(mImpl->isolate, bytecodeStrongRef);
    } else {
        rec->patchedBytecodeStrong.Reset();
    }
    if (V8AbiLayout::isHeapObject(patchedFeedbackMetadata)) {
        const v8::HandleScope scope(mImpl->isolate);
        rec->patchedFeedbackMetadataStrong.Reset(mImpl->isolate,
                                                 V8AbiLayout::wrapAddress(mImpl->isolate, patchedFeedbackMetadata));
    } else {
        rec->patchedFeedbackMetadataStrong.Reset();
    }

    const v8::HandleScope scope(mImpl->isolate);
    const auto            baseData = rec->activeBaseTrustedDataRaw(mImpl->isolate, *mImpl->abi);
    const Addr            baseBc   = rec->activeBaseBytecode(mImpl->isolate, *mImpl->abi);
    const Addr            baseFm   = rec->activeBaseFeedbackMetadata(mImpl->isolate);
    if (!rec->shadowSfiStrong.IsEmpty()) {
        if (const Addr shadowSfi = V8AbiLayout::unwrapLocal(rec->shadowSfiStrong.Get(mImpl->isolate));
            V8AbiLayout::isHeapObject(shadowSfi)) {
            mImpl->abi->writeSfiTrustedDataRaw(shadowSfi, baseData);
            if (baseFm != 0 && mImpl->abi->sfiOuterScopeOrFeedbackMetadataOffset >= 0) {
                mImpl->abi->writeSfiFeedbackMetadata(shadowSfi, baseFm);
            }
        }
    }

    if (const auto ctx = mImpl->isolate->GetCurrentContext(); !ctx.IsEmpty() && !mImpl->weakMapCtor.IsEmpty()) {
        const v8::Context::Scope ctxScope(ctx);
        v8::Local<v8::Object>    freshWm;
        if (mImpl->weakMapCtor.Get(mImpl->isolate)->NewInstance(ctx, 0, nullptr).ToLocal(&freshWm)) {
            rec->origClosureWeakMap.Reset(mImpl->isolate, freshWm);
            mImpl->syncRecordDispatchState(ctx, rec);
        }
    }

    if (!rec->trampolineInstalled && !rec->targetSfiStrong.IsEmpty()) {
        if (const Addr sfi = V8AbiLayout::unwrapLocal(rec->targetSfiStrong.Get(mImpl->isolate));
            V8AbiLayout::isHeapObject(sfi)) {
            mImpl->abi->writeSfiTrustedDataRaw(sfi, baseData);
            if (mImpl->deoptGate != nullptr) {
                mImpl->deoptGate->pinSfi(
                        sfi, mImpl->abi->sfiTrustedFunctionDataIsIndirect ? baseData : 0, baseBc, baseFm);
            }
        }
    }
}

void SfiTrampolineManager::clearPatchedBaseBytecode(const Addr targetSfi) const {
    setPatchedBaseBytecode(targetSfi, {}, 0, 0);
}

bool SfiTrampolineManager::hasActiveTrampoline(const Addr targetSfi) const noexcept {
    if (!mImpl || !mImpl->initialized || mImpl->recordCount.load(std::memory_order_acquire) == 0) {
        return false;
    }
    std::lock_guard lock(mImpl->mutex);
    const auto      rec = mImpl->findRecordBySfiLocked(targetSfi);
    return rec && rec->trampolineInstalled;
}

void SfiTrampolineManager::copyOrigBytecodeMap(std::vector<std::pair<Addr, Addr>>& out) const {
    if (!mImpl || !mImpl->initialized || mImpl->abi == nullptr ||
        mImpl->recordCount.load(std::memory_order_acquire) == 0) {
        return;
    }
    std::lock_guard lock(mImpl->mutex);
    for (const auto& rec: mImpl->byHookIdVec) {
        if (!rec) {
            continue;
        }
        const Addr sfi = ReadGlobalRaw(rec->targetSfiStrong);
        if (!V8AbiLayout::isHeapObject(sfi)) {
            continue;
        }
        const Addr bc = mImpl->abi->sfiTrustedFunctionDataIsIndirect
                                ? mImpl->abi->resolveTrustedPointerHandle(
                                          static_cast<std::uint32_t>(rec->origTrustedDataRaw))
                                : ReadGlobalRaw(rec->origBytecodeStrong);
        if (V8AbiLayout::isHeapObject(bc)) {
            out.emplace_back(sfi, bc);
        }
    }
}

auto SfiTrampolineManager::originalBytecodeOf(const Addr targetSfi) const noexcept -> Addr {
    if (!mImpl || !mImpl->initialized || mImpl->abi == nullptr) {
        return 0;
    }
    if (mImpl->recordCount.load(std::memory_order_acquire) != 0) {
        std::lock_guard lock(mImpl->mutex);
        if (const auto rec = mImpl->findRecordBySfiLocked(targetSfi)) {
            const v8::HandleScope scope(mImpl->isolate);
            if (const Addr bc = rec->currentOrigBytecode(mImpl->isolate, *mImpl->abi); bc != 0) {
                return bc;
            }
        }
    }
    return mImpl->abi->readSfiBytecodeArray(targetSfi);
}

auto SfiTrampolineManager::originalTrustedDataRawOf(const Addr targetSfi) const noexcept -> std::uint64_t {
    if (!mImpl || !mImpl->initialized || mImpl->abi == nullptr) {
        return 0;
    }
    if (mImpl->recordCount.load(std::memory_order_acquire) != 0) {
        std::lock_guard lock(mImpl->mutex);
        if (const auto rec = mImpl->findRecordBySfiLocked(targetSfi)) {
            if (mImpl->abi->sfiTrustedFunctionDataIsIndirect) {
                return rec->origTrustedDataRaw;
            }
            const v8::HandleScope scope(mImpl->isolate);
            if (const Addr bc = rec->currentOrigBytecode(mImpl->isolate, *mImpl->abi); V8AbiLayout::isHeapObject(bc)) {
                return mImpl->abi->pointerCompression ? static_cast<std::uint32_t>(bc)
                                                      : static_cast<std::uint64_t>(bc);
            }
            return rec->origTrustedDataRaw;
        }
    }
    return mImpl->abi->readSfiTrustedDataRaw(targetSfi);
}

auto SfiTrampolineManager::originalFeedbackMetadataOf(const Addr targetSfi) const noexcept -> Addr {
    if (!mImpl || !mImpl->initialized || mImpl->abi == nullptr) {
        return 0;
    }
    if (mImpl->recordCount.load(std::memory_order_acquire) != 0) {
        std::lock_guard lock(mImpl->mutex);
        if (const auto rec = mImpl->findRecordBySfiLocked(targetSfi)) {
            const v8::HandleScope scope(mImpl->isolate);
            return rec->currentOrigFeedbackMetadata(mImpl->isolate);
        }
    }
    return mImpl->abi->readSfiFeedbackMetadata(targetSfi);
}

auto SfiTrampolineManager::activeHookedSfiCount() const noexcept -> std::size_t {
    if (!mImpl || !mImpl->initialized) {
        return 0;
    }
    std::lock_guard lock(mImpl->mutex);
    std::size_t     count = 0;
    for (const auto& rec: mImpl->byHookIdVec) {
        if (rec && rec->trampolineInstalled && mImpl->hasAnyEnabledDetour(rec)) {
            ++count;
        }
    }
    return count;
}

auto SfiTrampolineManager::totalDetourCount() const noexcept -> std::size_t {
    if (!mImpl || !mImpl->initialized) {
        return 0;
    }
    std::lock_guard lock(mImpl->mutex);
    return mImpl->byDetourId.size();
}

} // namespace CloverNT::Core::JsHook
