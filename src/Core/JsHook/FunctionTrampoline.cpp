#include <CloverNT/Core/JsHook/FunctionTrampoline.hpp>
#include <CloverNT/Core/JsHook/ScriptCapture.hpp>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <format>
#include <memory>
#include <mutex>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <unordered_set>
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

    [[nodiscard]] auto BuildParameterList(const std::uint16_t arity) -> std::string {
        std::string params;
        for (std::uint16_t i = 0; i < arity; ++i) {
            if (i > 0) {
                params += ',';
            }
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

    [[nodiscard]] auto InspectFunctionKind(const V8AbiLayout& abi, const Addr sfi) noexcept -> FunctionKindInfo {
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

    struct CompiledTrampoline {
        v8::Global<v8::Function> trampolineFunction;
        v8::Global<v8::Value>    bytecodeStrong;
        v8::Global<v8::Value>    feedbackMetadataStrong;
        std::uint64_t            trustedDataRaw{0};
        Addr                     feedbackMetadata{0};
        bool                     reusesOriginalFeedbackMetadata{false};
    };

    [[nodiscard]] auto FindReusableCallFeedbackSlot(const IgnitionTable* table,
                                                    const V8AbiLayout&   abi,
                                                    const Addr           originalBytecode) noexcept
            -> std::optional<std::uint8_t> {
        if (table == nullptr || !table->isValid() || originalBytecode == 0) {
            return std::nullopt;
        }
        const auto  length = abi.readBytecodeLength(originalBytecode);
        const auto* bytes  = abi.readBytecodeBytes(originalBytecode);
        if (bytes == nullptr || length <= 0) {
            return std::nullopt;
        }
        const auto decoded = table->decodeAll(bytes, static_cast<std::uint32_t>(length));
        if (!decoded) {
            return std::nullopt;
        }
        for (const auto& instruction: *decoded) {
            std::int64_t slot = -1;
            switch (instruction.semantic) {
            case SemanticOpcode::CallUndefinedReceiver0:
                if (instruction.operandCount >= 2) {
                    slot = instruction.operands[1];
                }
                break;
            case SemanticOpcode::CallUndefinedReceiver1:
            case SemanticOpcode::CallProperty0:
                if (instruction.operandCount >= 3) {
                    slot = instruction.operands[2];
                }
                break;
            case SemanticOpcode::CallUndefinedReceiver2:
            case SemanticOpcode::CallUndefinedReceiver:
            case SemanticOpcode::CallProperty1:
            case SemanticOpcode::CallProperty:
            case SemanticOpcode::CallAnyReceiver:
            case SemanticOpcode::CallWithSpread:
                if (instruction.operandCount >= 4) {
                    slot = instruction.operands[3];
                }
                break;
            case SemanticOpcode::CallProperty2:
                if (instruction.operandCount >= 5) {
                    slot = instruction.operands[4];
                }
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

    [[nodiscard]] auto CompileTrampolineAttempt(v8::Isolate*                      isolate,
                                                v8::Local<v8::Context>            context,
                                                const V8AbiLayout&                abi,
                                                const IgnitionTable*              table,
                                                const v8::Global<v8::Function>&   oldSpaceDispatchFn,
                                                const std::int32_t                hookId,
                                                const std::uint16_t               arity,
                                                const FunctionKindInfo&           kindInfo,
                                                const std::optional<std::uint8_t> reusableCallSlot,
                                                const bool forceZeroFeedback) -> Expected<CompiledTrampoline> {
        static std::atomic<std::uint64_t> sSequence{1};
        const auto                        seq    = sSequence.fetch_add(1, std::memory_order_relaxed);
        const std::string                 params = BuildParameterList(arity);

        const std::string newTargetExpr = kindInfo.isConstructible ? "new.target" : "undefined";
        const std::string fnName        = std::format("__cl_t_{}", seq);

        const bool        useZeroFeedback = (forceZeroFeedback || !reusableCallSlot.has_value()) && table != nullptr &&
                                            table->canEmitZeroFeedbackCall();
        const std::string source =
                useZeroFeedback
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

        v8::Local<v8::Value> value;
        if (!EvalEagerScript(isolate, context, source).ToLocal(&value) || !value->IsFunction()) {
            return Unexpected(MakeTrampolineError("FunctionTrampoline: failed to compile JS trampoline"));
        }

        const auto fn       = value.As<v8::Function>();
        const Addr fnAddr   = V8AbiLayout::unwrapLocal(fn);
        const Addr sfi      = abi.readJsFunctionSfi(fnAddr);
        const Addr bytecode = abi.readSfiBytecodeArray(sfi);
        if (bytecode == 0) {
            return Unexpected(MakeTrampolineError("FunctionTrampoline: trampoline did not produce a BytecodeArray"));
        }

        const Addr constantPool       = abi.readBytecodeConstantPool(bytecode);
        const auto constantPoolLength = abi.readConstantPoolLength(constantPool);
        if (constantPool == 0 || constantPoolLength < 1) {
            return Unexpected(MakeTrampolineError("FunctionTrampoline: invalid trampoline ConstantPool"));
        }

        std::int32_t dispatchSlot = -1;
        for (std::int32_t i = 0; i < constantPoolLength; ++i) {
            const Addr elem = abi.readConstantPoolElement(constantPool, i);
            if (const auto text = abi.tryReadString(isolate, elem); text && *text == "__CLOVER_DISPATCH_FN__") {
                dispatchSlot = i;
                break;
            }
        }
        if (dispatchSlot < 0) {
            return Unexpected(MakeTrampolineError(
                    "FunctionTrampoline: failed to locate dispatch placeholder slot in ConstantPool"));
        }

        const Addr dispatchAddr = V8AbiLayout::unwrapLocal(oldSpaceDispatchFn.Get(isolate));
        abi.writeConstantPoolElement(constantPool, dispatchSlot, dispatchAddr);

        bool reusesOriginalFeedback = false;
        if (!forceZeroFeedback && reusableCallSlot.has_value() && table != nullptr && table->isValid()) {
            const auto length = abi.readBytecodeLength(bytecode);
            if (std::uint8_t* raw = abi.writableBytecodeBytes(bytecode); raw != nullptr && length >= 6) {
                if (auto decoded = table->decodeAll(raw, static_cast<std::uint32_t>(length));
                    decoded && decoded->size() >= 2) {
                    const auto& [offset, byteLength, scale, rawOpcode, semantic, operandCount, operandKinds, operands] =
                            (*decoded)[decoded->size() - 2];
                    if (const auto& returnInsn = (*decoded)[decoded->size() - 1];
                        semantic == SemanticOpcode::CallUndefinedReceiver && scale == OperandScale::Single &&
                        operandCount == 4 && operands[2] == 5 && operands[3] == 0 &&
                        returnInsn.semantic == SemanticOpcode::Return &&
                        offset + 4 < static_cast<std::uint32_t>(length)) {
                        raw[offset + 4]        = *reusableCallSlot;
                        reusesOriginalFeedback = true;
                    }
                }
            }
        } else if (useZeroFeedback) {
            const auto length = abi.readBytecodeLength(bytecode);
            if (std::uint8_t* raw = abi.writableBytecodeBytes(bytecode); raw != nullptr && length >= 24) {
                if (auto decoded = table->decodeAll(raw, static_cast<std::uint32_t>(length)); decoded) {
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
                        case SemanticOpcode::LdaNull:
                        case SemanticOpcode::LdaTheHole:
                        case SemanticOpcode::LdaTrue:
                        case SemanticOpcode::LdaFalse:
                        case SemanticOpcode::LdaCurrentContextSlot:
                        case SemanticOpcode::LdaImmutableCurrentContextSlot:
                        case SemanticOpcode::LdaContextSlot:
                        case SemanticOpcode::LdaImmutableContextSlot:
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
                    bool                      prefixFeedbackFree = true;
                    const DecodedInstruction* callInstruction    = nullptr;
                    for (const auto& instruction: *decoded) {
                        if (instruction.semantic == SemanticOpcode::CallUndefinedReceiver &&
                            instruction.operandCount == 4 && instruction.operands[2] == 5) {
                            callInstruction = &instruction;
                            break;
                        }
                        if (!isFeedbackFreePrefixOp(instruction.semantic)) {
                            prefixFeedbackFree = false;
                            break;
                        }
                    }
                    if (prefixFeedbackFree && callInstruction != nullptr) {
                        const std::int64_t        calleeReg   = callInstruction->operands[0];
                        const std::int64_t        firstArgReg = callInstruction->operands[1];
                        std::vector<std::uint8_t> patch;
                        patch.reserve(28);
                        const std::int64_t arrayOps[3]   = {table->arrayFunctionContextIndex(), firstArgReg, 5};
                        const std::int64_t storeArgs[1]  = {firstArgReg - 2};
                        const std::int64_t moveCallee[2] = {calleeReg, firstArgReg};
                        const std::int64_t storeRecv[1]  = {firstArgReg - 1};
                        const std::int64_t applyOps[3]   = {table->reflectApplyContextIndex(), firstArgReg, 3};
                        const auto         opUndefined   = table->opcodeByte(SemanticOpcode::LdaUndefined);
                        const auto         opReturn      = table->opcodeByte(SemanticOpcode::Return);
                        if (opUndefined && opReturn &&
                            table->encodeAutoScale(SemanticOpcode::CallJSRuntime, arrayOps, 3, patch) &&
                            table->encodeAutoScale(SemanticOpcode::Star, storeArgs, 1, patch) &&
                            table->encodeAutoScale(SemanticOpcode::Mov, moveCallee, 2, patch) &&
                            table->encodeAutoScale(SemanticOpcode::LdaUndefined, nullptr, 0, patch) &&
                            table->encodeAutoScale(SemanticOpcode::Star, storeRecv, 1, patch) &&
                            table->encodeAutoScale(SemanticOpcode::CallJSRuntime, applyOps, 3, patch) &&
                            table->encodeAutoScale(SemanticOpcode::Return, nullptr, 0, patch) &&
                            callInstruction->offset + patch.size() <= static_cast<std::size_t>(length)) {
                            std::memcpy(raw + callInstruction->offset, patch.data(), patch.size());
                            const std::size_t padStart = callInstruction->offset + patch.size();
                            const auto        total    = static_cast<std::size_t>(length);
                            if (padStart < total) {
                                std::memset(raw + padStart, *opUndefined, total - padStart - 1);
                                raw[total - 1] = *opReturn;
                            }
                            reusesOriginalFeedback = true;
                        }
                    }
                }
            }
        }

        (void) abi.pinSfiAgainstBytecodeFlushing(sfi);
        const std::uint64_t bcTrustedDataRaw = abi.readSfiBytecodeTrustedDataRaw(sfi);
        if (!abi.isValidBytecodeTrustedDataRaw(bcTrustedDataRaw)) {
            return Unexpected(MakeTrampolineError("FunctionTrampoline: trampoline produced invalid BytecodeArray"));
        }
        if (abi.readSfiTrustedDataRaw(sfi) != bcTrustedDataRaw) {
            abi.writeSfiTrustedDataRaw(sfi, bcTrustedDataRaw);
        }

        CompiledTrampoline out{};
        out.trampolineFunction.Reset(isolate, fn);
        out.trustedDataRaw                 = bcTrustedDataRaw;
        out.feedbackMetadata               = abi.readSfiFeedbackMetadata(sfi);
        out.reusesOriginalFeedbackMetadata = reusesOriginalFeedback;
        if (const auto bcVal = abi.makeBytecodeStrongRoot(isolate, bytecode); !bcVal.IsEmpty()) {
            out.bytecodeStrong.Reset(isolate, bcVal);
        }
        if (out.feedbackMetadata != 0) {
            if (const auto fmVal = V8AbiLayout::wrapAddress(isolate, out.feedbackMetadata); !fmVal.IsEmpty()) {
                out.feedbackMetadataStrong.Reset(isolate, fmVal);
            }
        }
        return out;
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
            -> Expected<CompiledTrampoline> {
        auto first = CompileTrampolineAttempt(
                isolate, context, abi, table, oldSpaceDispatchFn, hookId, arity, kindInfo, reusableCallSlot, false);
        if (!first || first->reusesOriginalFeedbackMetadata || !reusableCallSlot.has_value() || table == nullptr ||
            !table->canEmitZeroFeedbackCall()) {
            return first;
        }

        if (auto fallback = CompileTrampolineAttempt(
                    isolate, context, abi, table, oldSpaceDispatchFn, hookId, arity, kindInfo, std::nullopt, true);
            fallback && fallback->reusesOriginalFeedbackMetadata) {
            return fallback;
        }
        return first;
    }

    [[nodiscard]] auto CreateSandboxOriginalAnchor(v8::Isolate*           isolate,
                                                   v8::Local<v8::Context> context,
                                                   const V8AbiLayout&     abi,
                                                   const std::uint16_t    arity,
                                                   const std::uint64_t    originalTrustedDataRaw)
            -> Expected<v8::Global<v8::Function>> {
        static std::atomic<std::uint64_t> sAnchorSeq{1};
        const auto                        seq = sAnchorSeq.fetch_add(1, std::memory_order_relaxed);
        const std::string    src = std::format("(function __cl_ta_{}({}){{}})", seq, BuildParameterList(arity));
        v8::Local<v8::Value> val;
        if (!EvalEagerScript(isolate, context, src).ToLocal(&val) || !val->IsFunction()) {
            return Unexpected(MakeTrampolineError("FunctionTrampoline: failed to create sandbox original anchor"));
        }
        const auto fn  = val.As<v8::Function>();
        const Addr sfi = abi.readJsFunctionSfi(V8AbiLayout::unwrapLocal(fn));
        if (!V8AbiLayout::isHeapObject(sfi)) {
            return Unexpected(MakeTrampolineError("FunctionTrampoline: sandbox original anchor has invalid SFI"));
        }
        if (!abi.isValidBytecodeTrustedDataRaw(originalTrustedDataRaw)) {
            return Unexpected(
                    MakeTrampolineError("FunctionTrampoline: sandbox original anchor received invalid handle"));
        }
        abi.writeSfiTrustedDataRaw(sfi, originalTrustedDataRaw);
        (void) abi.pinSfiAgainstBytecodeFlushing(sfi);
        return v8::Global<v8::Function>(isolate, fn);
    }

    [[nodiscard]] auto CompileOriginalClosureFactory(v8::Isolate*               isolate,
                                                     v8::Local<v8::Context>     context,
                                                     const V8AbiLayout&         abi,
                                                     const v8::Local<v8::Value> targetSfiHandle,
                                                     const std::uint16_t        arity,
                                                     const FunctionKindInfo&    kindInfo,
                                                     const std::uint64_t        overrideTrustedDataRaw = 0,
                                                     const Addr                 overrideFeedbackMeta   = 0)
            -> Expected<std::pair<v8::Global<v8::Function>, v8::Global<v8::Value>>> {
        static std::atomic<std::uint64_t> sSequence{1};
        const auto                        seq    = sSequence.fetch_add(1, std::memory_order_relaxed);
        const std::string                 params = BuildParameterList(arity);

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

        const std::string    factorySource = std::format("(function __co_make_{}() {{ return ({}); }})", seq, inner);
        v8::Local<v8::Value> factoryVal;
        if (!EvalEagerScript(isolate, context, factorySource).ToLocal(&factoryVal) || !factoryVal->IsFunction()) {
            return Unexpected(MakeTrampolineError("FunctionTrampoline: failed to compile shadow original factory"));
        }
        const auto factoryFn = factoryVal.As<v8::Function>();

        v8::Local<v8::Value> sampleVal;
        if (!factoryFn->Call(context, v8::Undefined(isolate), 0, nullptr).ToLocal(&sampleVal) ||
            !sampleVal->IsFunction()) {
            return Unexpected(
                    MakeTrampolineError("FunctionTrampoline: shadow original factory did not return a function"));
        }
        const Addr sampleAddr = V8AbiLayout::unwrapLocal(sampleVal);
        const Addr shadowSfi  = abi.readJsFunctionSfi(sampleAddr);
        const Addr targetSfi  = V8AbiLayout::unwrapLocal(targetSfiHandle);
        if (!V8AbiLayout::isHeapObject(shadowSfi) || !V8AbiLayout::isHeapObject(targetSfi)) {
            return Unexpected(MakeTrampolineError("FunctionTrampoline: failed to read shadow or target SFI"));
        }

        const std::uint64_t trustedDataToWrite =
                overrideTrustedDataRaw != 0 ? overrideTrustedDataRaw : abi.readSfiBytecodeTrustedDataRaw(targetSfi);
        if (!abi.isValidBytecodeTrustedDataRaw(trustedDataToWrite)) {
            return Unexpected(MakeTrampolineError(
                    "FunctionTrampoline: target SFI has no valid BytecodeArray handle for shadow factory"));
        }

        if (const Addr factorySfi = abi.readJsFunctionSfi(V8AbiLayout::unwrapLocal(factoryFn));
            V8AbiLayout::isHeapObject(factorySfi)) {
            (void) abi.pinSfiAgainstBytecodeFlushing(factorySfi);
        }

        abi.writeSfiTrustedDataRaw(shadowSfi, trustedDataToWrite);
        if (abi.sfiOuterScopeOrFeedbackMetadataOffset >= 0) {
            abi.writeSfiFeedbackMetadata(shadowSfi,
                                         overrideFeedbackMeta != 0 ? overrideFeedbackMeta
                                                                   : abi.readSfiFeedbackMetadata(targetSfi));
        }
        if (abi.sfiNameOrScopeInfoOffset >= 0) {
            abi.writeSfiNameOrScopeInfo(shadowSfi, abi.readSfiNameOrScopeInfo(targetSfi));
        }
        if (abi.sfiFlagsOffset >= 0) {
            abi.writeSfiFlags(shadowSfi, abi.readSfiFlags(targetSfi));
        }
        (void) abi.pinSfiAgainstBytecodeFlushing(shadowSfi);

        if (const Addr feedbackCell = abi.readJsFunctionFeedbackCell(sampleAddr);
            V8AbiLayout::isHeapObject(feedbackCell)) {
            abi.clearFeedbackCellValue(feedbackCell);
        }
        (void) abi.resetFunctionDispatchToInterpreter(sampleAddr);

        v8::Global<v8::Function> factoryGlobal(isolate, factoryFn);
        v8::Global<v8::Value>    shadowSfiGlobal;
        if (const auto sfiVal = V8AbiLayout::wrapAddress(isolate, shadowSfi); !sfiVal.IsEmpty()) {
            shadowSfiGlobal.Reset(isolate, sfiVal);
        }
        return std::make_pair(std::move(factoryGlobal), std::move(shadowSfiGlobal));
    }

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

    struct HookedFunctionRecord {
        std::int32_t     hookId{0};
        std::uint16_t    arity{0};
        FunctionKindInfo kindInfo{};
        bool             trampolineInstalled{false};
        bool             reusesOriginalFeedback{false};
        bool             targetWasAllowLazy{false};

        struct ContextOriginalFactory {
            v8::Global<v8::Context>  weakContext;
            v8::Global<v8::Function> factoryFn;
            v8::Global<v8::Value>    shadowSfiStrong;
        };

        v8::Global<v8::Value>               targetSfiStrong;
        std::vector<ContextOriginalFactory> contextFactories;
        v8::Global<v8::Value>               originalBytecodeStrong;
        v8::Global<v8::Function>            originalAnchorFn;
        v8::Global<v8::Value>               originalFeedbackMetadataStrong;
        v8::Global<v8::Value>               patchedBytecodeStrong;
        v8::Global<v8::Value>               patchedFeedbackMetadataStrong;
        v8::Global<v8::Value>               trampolineBytecodeStrong;
        v8::Global<v8::Value>               trampolineFeedbackMetadataStrong;
        v8::Global<v8::Function>            trampolineFnStrong;
        v8::Global<v8::Object>              originalClosureWeakMap;

        std::uint64_t originalTrustedDataRaw{0};
        std::uint64_t patchedTrustedDataRaw{0};
        std::uint64_t trampolineTrustedDataRaw{0};

        std::mutex                                                       detoursMutex;
        std::vector<std::shared_ptr<DetourEntry>>                        detours;
        std::shared_ptr<const std::vector<std::shared_ptr<DetourEntry>>> activeChainSnapshot;

        [[nodiscard]] auto currentOriginalBytecode(const v8::Isolate* isolate, const V8AbiLayout& abi) const noexcept
                -> Addr {
            (void) isolate;
            if (!originalBytecodeStrong.IsEmpty()) {
                if (const Addr bc =
                            abi.resolveBytecodeFromStrongRoot(V8AbiLayout::readGlobalRaw(originalBytecodeStrong));
                    bc != 0) {
                    return bc;
                }
            }
            if (abi.sfiTrustedFunctionDataIsIndirect) {
                if (!originalAnchorFn.IsEmpty()) {
                    const Addr fnAddr = V8AbiLayout::readGlobalRaw(originalAnchorFn);
                    if (V8AbiLayout::isHeapObject(fnAddr)) {
                        if (const Addr bc = abi.readSfiBytecodeArray(abi.readJsFunctionSfi(fnAddr)); bc != 0) {
                            return bc;
                        }
                    }
                }
                return abi.isValidBytecodeTrustedDataRaw(originalTrustedDataRaw)
                               ? abi.resolveTrustedPointerHandle(static_cast<std::uint32_t>(originalTrustedDataRaw))
                               : 0;
            }
            return 0;
        }

        [[nodiscard]] auto currentPatchedBytecode(const v8::Isolate* isolate, const V8AbiLayout& abi) const noexcept
                -> Addr {
            (void) isolate;
            if (!patchedBytecodeStrong.IsEmpty()) {
                if (const Addr bc =
                            abi.resolveBytecodeFromStrongRoot(V8AbiLayout::readGlobalRaw(patchedBytecodeStrong));
                    bc != 0) {
                    return bc;
                }
            }
            if (abi.sfiTrustedFunctionDataIsIndirect) {
                return abi.isValidBytecodeTrustedDataRaw(patchedTrustedDataRaw)
                               ? abi.resolveTrustedPointerHandle(static_cast<std::uint32_t>(patchedTrustedDataRaw))
                               : 0;
            }
            return 0;
        }

        [[nodiscard]] auto currentTrampolineBytecode(const v8::Isolate* isolate, const V8AbiLayout& abi) const noexcept
                -> Addr {
            (void) isolate;
            if (!trampolineBytecodeStrong.IsEmpty()) {
                if (const Addr bc =
                            abi.resolveBytecodeFromStrongRoot(V8AbiLayout::readGlobalRaw(trampolineBytecodeStrong));
                    bc != 0) {
                    return bc;
                }
            }
            if (abi.sfiTrustedFunctionDataIsIndirect) {
                if (!trampolineFnStrong.IsEmpty()) {
                    const Addr fnAddr = V8AbiLayout::readGlobalRaw(trampolineFnStrong);
                    if (V8AbiLayout::isHeapObject(fnAddr)) {
                        if (const Addr bc = abi.readSfiBytecodeArray(abi.readJsFunctionSfi(fnAddr)); bc != 0) {
                            return bc;
                        }
                    }
                }
                return abi.isValidBytecodeTrustedDataRaw(trampolineTrustedDataRaw)
                               ? abi.resolveTrustedPointerHandle(static_cast<std::uint32_t>(trampolineTrustedDataRaw))
                               : 0;
            }
            return 0;
        }

        [[nodiscard]] auto currentOriginalFeedbackMetadata(const v8::Isolate* isolate) const noexcept -> Addr {
            (void) isolate;
            return V8AbiLayout::readGlobalRaw(originalFeedbackMetadataStrong);
        }

        [[nodiscard]] auto currentTrampolineFeedbackMetadata(const v8::Isolate* isolate) const noexcept -> Addr {
            (void) isolate;
            return V8AbiLayout::readGlobalRaw(trampolineFeedbackMetadataStrong);
        }

        [[nodiscard]] auto currentPatchedFeedbackMetadata(const v8::Isolate* isolate) const noexcept -> Addr {
            (void) isolate;
            return V8AbiLayout::readGlobalRaw(patchedFeedbackMetadataStrong);
        }

        [[nodiscard]] auto activeBaseBytecode(const v8::Isolate* isolate, const V8AbiLayout& abi) const noexcept
                -> Addr {
            const Addr patched = currentPatchedBytecode(isolate, abi);
            return patched != 0 ? patched : currentOriginalBytecode(isolate, abi);
        }

        [[nodiscard]] auto activeBaseTrustedDataRaw(const v8::Isolate* isolate, const V8AbiLayout& abi) const noexcept
                -> std::uint64_t {
            (void) isolate;
            if (patchedTrustedDataRaw != 0 || !patchedBytecodeStrong.IsEmpty()) {
                if (!patchedBytecodeStrong.IsEmpty()) {
                    if (const auto raw = abi.resolveTrustedDataRawFromStrongRoot(
                                V8AbiLayout::readGlobalRaw(patchedBytecodeStrong));
                        raw != 0) {
                        return raw;
                    }
                }
                if (abi.sfiTrustedFunctionDataIsIndirect && abi.isValidBytecodeTrustedDataRaw(patchedTrustedDataRaw)) {
                    return patchedTrustedDataRaw;
                }
            }
            if (!originalBytecodeStrong.IsEmpty()) {
                if (const auto raw =
                            abi.resolveTrustedDataRawFromStrongRoot(V8AbiLayout::readGlobalRaw(originalBytecodeStrong));
                    raw != 0) {
                    return raw;
                }
            }
            if (abi.sfiTrustedFunctionDataIsIndirect && abi.isValidBytecodeTrustedDataRaw(originalTrustedDataRaw)) {
                return originalTrustedDataRaw;
            }
            return 0;
        }

        [[nodiscard]] auto activeTrampolineTrustedDataRaw(v8::Isolate* isolate, const V8AbiLayout& abi) const noexcept
                -> std::uint64_t {
            (void) isolate;
            if (!trampolineBytecodeStrong.IsEmpty()) {
                if (const auto raw = abi.resolveTrustedDataRawFromStrongRoot(
                            V8AbiLayout::readGlobalRaw(trampolineBytecodeStrong));
                    raw != 0) {
                    return raw;
                }
            }
            if (abi.sfiTrustedFunctionDataIsIndirect && abi.isValidBytecodeTrustedDataRaw(trampolineTrustedDataRaw)) {
                return trampolineTrustedDataRaw;
            }
            return 0;
        }

        [[nodiscard]] auto activeBaseFeedbackMetadata(v8::Isolate* isolate) const noexcept -> Addr {
            const Addr patched = currentPatchedFeedbackMetadata(isolate);
            return patched != 0 ? patched : currentOriginalFeedbackMetadata(isolate);
        }
    };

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

struct FunctionTrampolineManager::Impl {
    struct OriginalCallState {
        Impl*                                     self{nullptr};
        std::shared_ptr<std::atomic<bool>>        alive;
        std::shared_ptr<HookedFunctionRecord>     record;
        std::vector<std::shared_ptr<DetourEntry>> chain;
        std::size_t                               nextIndex{0};
        v8::Global<v8::Context>                   savedContext;
        v8::Global<v8::Function>                  calleeFn;
        v8::Global<v8::Value>                     defaultReceiver;
        v8::Global<v8::Value>                     newTarget;
        v8::Global<v8::External>                  weakExternal;
    };

    struct CallbackBox {
        Impl*                              self{nullptr};
        std::shared_ptr<std::atomic<bool>> alive;
        v8::Global<v8::External>           weakExt;
    };

    struct ContextProtoCache {
        v8::Global<v8::Context> weakContext;
        v8::Global<v8::Value>   protos[4];
    };

    v8::Isolate*                       isolate{nullptr};
    const V8AbiLayout*                 abi{nullptr};
    V8Deoptimizer*                     deoptimizer{nullptr};
    const IgnitionTable*               table{nullptr};
    bool                               initialized{false};
    mutable bool                       dispatchTenured{false};
    std::shared_ptr<std::atomic<bool>> aliveFlag{std::make_shared<std::atomic<bool>>(false)};
    v8::Global<v8::Context>            helperContext;
    v8::Global<v8::Context>            initContext;
    PatchedBaseResolver                patchedBaseResolver;

    v8::Global<v8::Function> originalCallBridgeFn;
    v8::Global<v8::Function> fastDispatchFn;
    v8::Global<v8::Function> setSlotFn;
    v8::Global<v8::Function> clearSlotFn;
    v8::Global<v8::Function> clearAllSlotsFn;
    v8::Global<v8::Function> makeOriginalWrapperFn;
    v8::Global<v8::Function> reflectConstructFn;
    v8::Global<v8::Function> weakMapCtor;
    v8::Global<v8::Function> weakMapGet;
    v8::Global<v8::Function> weakMapSet;
    v8::Global<v8::String>   lengthKey;

    mutable std::mutex                                              mutex;
    mutable std::vector<ContextProtoCache>                          protoCache;
    std::atomic<std::int32_t>                                       nextHookId{1};
    std::atomic<std::uint64_t>                                      nextDetourId{1};
    std::atomic<std::size_t>                                        recordCount{0};
    std::vector<std::shared_ptr<HookedFunctionRecord>>              recordsByHookId;
    std::unordered_map<std::uint64_t, std::shared_ptr<DetourEntry>> detoursById;

    [[nodiscard]] auto resolveContext(const v8::Local<v8::Context> explicitCtx) const -> v8::Local<v8::Context> {
        if (!explicitCtx.IsEmpty()) {
            return explicitCtx;
        }
        if (isolate != nullptr) {
            if (const auto cur = isolate->GetCurrentContext(); !cur.IsEmpty()) {
                return cur;
            }
            if (!helperContext.IsEmpty()) {
                return helperContext.Get(isolate);
            }
            if (!initContext.IsEmpty()) {
                return initContext.Get(isolate);
            }
        }
        return {};
    }

    [[nodiscard]] auto resolveHelperContext(const v8::Local<v8::Context> fallback) const -> v8::Local<v8::Context> {
        if (isolate != nullptr && !helperContext.IsEmpty()) {
            return helperContext.Get(isolate);
        }
        return resolveContext(fallback);
    }

    void reclaimUnusedRecord(const v8::Local<v8::Context>                 context,
                             const std::shared_ptr<HookedFunctionRecord>& record) {
        if (!record || isolate == nullptr) {
            return;
        }
        std::int32_t reclaimedHookId;
        {
            std::lock_guard lock(mutex);
            std::lock_guard detoursLock(record->detoursMutex);
            if (!record->detours.empty() || record->trampolineInstalled || record->patchedTrustedDataRaw != 0 ||
                !record->patchedBytecodeStrong.IsEmpty()) {
                return;
            }
            const auto index = static_cast<std::size_t>(record->hookId);
            if (record->hookId > 0 && index < recordsByHookId.size() && recordsByHookId[index] == record) {
                recordsByHookId[index].reset();
                if (recordCount.load(std::memory_order_acquire) > 0) {
                    recordCount.fetch_sub(1, std::memory_order_release);
                }
                reclaimedHookId = record->hookId;
            } else {
                return;
            }
        }

        if (reclaimedHookId > 0 && !clearSlotFn.IsEmpty()) {
            const v8::HandleScope scope(isolate);
            if (const auto hctx = resolveHelperContext(context); !hctx.IsEmpty()) {
                const v8::Context::Scope ctxScope(hctx);
                const v8::TryCatch       tc(isolate);
                v8::Local<v8::Value>     arg = v8::Integer::New(isolate, reclaimedHookId);
                (void) clearSlotFn.Get(isolate)->Call(hctx, v8::Undefined(isolate), 1, &arg);
            }
        }

        std::lock_guard detoursLock(record->detoursMutex);
        record->activeChainSnapshot.reset();
        record->targetSfiStrong.Reset();
        for (auto& cf: record->contextFactories) {
            cf.weakContext.Reset();
            cf.factoryFn.Reset();
            cf.shadowSfiStrong.Reset();
        }
        record->contextFactories.clear();
        record->originalBytecodeStrong.Reset();
        record->originalAnchorFn.Reset();
        record->originalFeedbackMetadataStrong.Reset();
        record->patchedBytecodeStrong.Reset();
        record->patchedFeedbackMetadataStrong.Reset();
        record->trampolineBytecodeStrong.Reset();
        record->trampolineFeedbackMetadataStrong.Reset();
        record->trampolineFnStrong.Reset();
        record->originalClosureWeakMap.Reset();
    }

    [[nodiscard]] auto findRecordById(const std::int32_t hookId) const -> std::shared_ptr<HookedFunctionRecord> {
        if (hookId <= 0) {
            return nullptr;
        }
        std::lock_guard lock(mutex);
        const auto      index = static_cast<std::size_t>(hookId);
        return index < recordsByHookId.size() ? recordsByHookId[index] : nullptr;
    }

    [[nodiscard]] auto resolveContextFunctionPrototype(const v8::Local<v8::Context> ownerContext,
                                                       const FunctionKindInfo& kindInfo) const -> v8::Local<v8::Value> {
        if (isolate == nullptr || ownerContext.IsEmpty()) {
            return {};
        }
        const int  slot   = kindInfo.isAsyncGenerator ? 3 : (kindInfo.isGenerator ? 2 : (kindInfo.isAsync ? 1 : 0));
        const Addr rawCtx = V8AbiLayout::unwrapData(ownerContext);
        std::erase_if(protoCache, [](const ContextProtoCache& c) { return c.weakContext.IsEmpty(); });
        for (auto& entry: protoCache) {
            if (V8AbiLayout::readGlobalRaw(entry.weakContext) == rawCtx) {
                if (!entry.protos[slot].IsEmpty()) {
                    return entry.protos[slot].Get(isolate);
                }
                break;
            }
        }

        const v8::Context::Scope scope(ownerContext);
        v8::Local<v8::Value>     proto;
        if (slot == 0) {
            v8::Local<v8::Value> fnCtor;
            if (ownerContext->Global()
                        ->Get(ownerContext, v8::String::NewFromUtf8Literal(isolate, "Function"))
                        .ToLocal(&fnCtor) &&
                fnCtor->IsObject() &&
                fnCtor.As<v8::Object>()
                        ->Get(ownerContext, v8::String::NewFromUtf8Literal(isolate, "prototype"))
                        .ToLocal(&proto) &&
                !proto->IsObject()) {
                proto.Clear();
            }
        } else {
            const std::string_view sampleSource = slot == 3   ? "(Object.getPrototypeOf(async function*(){}))"
                                                  : slot == 2 ? "(Object.getPrototypeOf(function*(){}))"
                                                              : "(Object.getPrototypeOf(async function(){}))";
            if (!EvalEagerScript(isolate, ownerContext, sampleSource).ToLocal(&proto) || !proto->IsObject()) {
                proto.Clear();
            }
        }

        if (!proto.IsEmpty()) {
            ContextProtoCache* target = nullptr;
            for (auto& entry: protoCache) {
                if (V8AbiLayout::readGlobalRaw(entry.weakContext) == rawCtx) {
                    target = &entry;
                    break;
                }
            }
            if (target == nullptr) {
                auto& added = protoCache.emplace_back();
                added.weakContext.Reset(isolate, ownerContext);
                added.weakContext.SetWeak();
                target = &added;
            }
            target->protos[slot].Reset(isolate, proto);
            target->protos[slot].SetWeak();
        }
        return proto;
    }

    void syncRecordDispatchState(v8::Local<v8::Context>                       context,
                                 const std::shared_ptr<HookedFunctionRecord>& record) const {
        if (!record) {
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
            std::lock_guard detoursLock(record->detoursMutex);
            snapshot->reserve(record->detours.size());
            for (const auto& entry: record->detours) {
                if (!entry || entry->removed.load(std::memory_order_acquire) ||
                    !entry->enabled.load(std::memory_order_acquire)) {
                    continue;
                }
                if (entry->hasOwnerContext && entry->weakOwnerContext.IsEmpty()) {
                    continue;
                }
                snapshot->push_back(entry);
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
                for (const auto& entry: *snapshot) {
                    if (entry->nativeDetour || entry->jsDetour.IsEmpty() || !entry->hasOwnerContext ||
                        entry->weakOwnerContext.IsEmpty()) {
                        allDistinctCtxJs = false;
                        break;
                    }
                    const auto ownerCtx = entry->weakOwnerContext.Get(isolate);
                    for (const auto& [prevCtx, prevFn]: multiEntries) {
                        if (prevCtx == ownerCtx) {
                            allDistinctCtxJs = false;
                            break;
                        }
                    }
                    if (!allDistinctCtxJs) {
                        break;
                    }
                    multiEntries.emplace_back(ownerCtx, entry->jsDetour.Get(isolate));
                }
                canUseMultiProto = allDistinctCtxJs && !multiEntries.empty();
            }
            record->activeChainSnapshot = snapshot;
        }

        context                        = resolveContext(context);
        v8::Local<v8::Value> ctxProto  = v8::Null(isolate);
        v8::Local<v8::Value> protoList = v8::Null(isolate);
        if (canUseFastJs && singleHasOwnerCtx) {
            if (const auto resolved = resolveContextFunctionPrototype(singleOwnerCtx, record->kindInfo);
                !resolved.IsEmpty() && resolved->IsObject()) {
                ctxProto = resolved;
            } else {
                canUseFastJs = false;
            }
        } else if (canUseMultiProto && !context.IsEmpty()) {
            const auto                 array = v8::Array::New(isolate, static_cast<int>(multiEntries.size() * 2));
            bool                       ok    = true;
            v8::LocalVector<v8::Value> seenProtos(isolate);
            seenProtos.reserve(multiEntries.size());
            for (std::size_t i = 0; i < multiEntries.size(); ++i) {
                const auto proto = resolveContextFunctionPrototype(multiEntries[i].first, record->kindInfo);
                if (proto.IsEmpty() || !proto->IsObject()) {
                    ok = false;
                    break;
                }
                bool dup = false;
                for (const auto& prev: seenProtos) {
                    if (prev->StrictEquals(proto)) {
                        dup = true;
                        break;
                    }
                }
                if (dup) {
                    ok = false;
                    break;
                }
                seenProtos.push_back(proto);
                (void) array->Set(context, static_cast<std::uint32_t>(i * 2), proto);
                (void) array->Set(context, static_cast<std::uint32_t>(i * 2 + 1), multiEntries[i].second);
            }
            if (ok) {
                canUseFastJs = true;
                protoList    = array;
            }
        }

        if (!context.IsEmpty() && !setSlotFn.IsEmpty() && !record->originalClosureWeakMap.IsEmpty()) {
            v8::Local<v8::Value> args[7] = {
                    v8::Integer::New(isolate, record->hookId),
                    v8::Boolean::New(isolate, canUseFastJs),
                    (canUseFastJs && !singleJsDetour.IsEmpty()) ? v8::Local<v8::Value>(singleJsDetour)
                                                                : v8::Local<v8::Value>(v8::Null(isolate)),
                    record->originalClosureWeakMap.Get(isolate),
                    v8::Boolean::New(isolate, passthrough),
                    ctxProto,
                    protoList,
            };
            (void) setSlotFn.Get(isolate)->Call(context, v8::Undefined(isolate), 7, args);
        }
    }

    [[nodiscard]] auto createOriginalClosure(const v8::Local<v8::Context>                 context,
                                             const std::shared_ptr<HookedFunctionRecord>& record,
                                             const v8::Local<v8::Function>                calleeFn) const
            -> v8::MaybeLocal<v8::Function> {
        v8::Local<v8::Context> targetCtx;
        if (!calleeFn->GetCreationContext().ToLocal(&targetCtx) || targetCtx.IsEmpty()) {
            targetCtx = resolveContext(context);
        }
        if (targetCtx.IsEmpty()) {
            return {};
        }
        const Addr rawTargetCtx = V8AbiLayout::unwrapData(targetCtx);

        v8::Local<v8::Function> factory;
        v8::Local<v8::Value>    shadowSfiVal;
        {
            std::lock_guard lock(record->detoursMutex);
            std::erase_if(record->contextFactories, [](const auto& cf) { return cf.weakContext.IsEmpty(); });
            for (const auto& cf: record->contextFactories) {
                if (V8AbiLayout::readGlobalRaw(cf.weakContext) == rawTargetCtx && !cf.factoryFn.IsEmpty()) {
                    factory = cf.factoryFn.Get(isolate);
                    if (!cf.shadowSfiStrong.IsEmpty()) {
                        shadowSfiVal = cf.shadowSfiStrong.Get(isolate);
                    }
                    break;
                }
            }
        }

        const v8::Context::Scope targetScope(targetCtx);
        if (factory.IsEmpty()) {
            if (record->targetSfiStrong.IsEmpty()) {
                return {};
            }
            const auto targetSfiHandle = record->targetSfiStrong.Get(isolate);
            const auto baseData        = record->activeBaseTrustedDataRaw(isolate, *abi);
            if (!abi->isValidBytecodeTrustedDataRaw(baseData)) {
                return {};
            }
            const Addr baseFeedback = record->activeBaseFeedbackMetadata(isolate);
            auto       factoryRes   = CompileOriginalClosureFactory(
                    isolate, targetCtx, *abi, targetSfiHandle, record->arity, record->kindInfo, baseData, baseFeedback);
            if (!factoryRes) {
                return {};
            }
            factory = factoryRes->first.Get(isolate);
            if (!factoryRes->second.IsEmpty()) {
                shadowSfiVal = factoryRes->second.Get(isolate);
            }
            std::lock_guard lock(record->detoursMutex);
            bool            exists = false;
            for (const auto& [weakContext, factoryFn, shadowSfiStrong]: record->contextFactories) {
                if (V8AbiLayout::readGlobalRaw(weakContext) == rawTargetCtx && !factoryFn.IsEmpty()) {
                    factory = factoryFn.Get(isolate);
                    if (!shadowSfiStrong.IsEmpty()) {
                        shadowSfiVal = shadowSfiStrong.Get(isolate);
                    }
                    exists = true;
                    break;
                }
            }
            if (!exists) {
                HookedFunctionRecord::ContextOriginalFactory cf{};
                cf.weakContext.Reset(isolate, targetCtx);
                cf.weakContext.SetWeak();
                cf.factoryFn       = std::move(factoryRes->first);
                cf.shadowSfiStrong = std::move(factoryRes->second);
                record->contextFactories.push_back(std::move(cf));
            }
        }

        if (const Addr factorySfi = abi->readJsFunctionSfi(V8AbiLayout::unwrapLocal(factory));
            V8AbiLayout::isHeapObject(factorySfi)) {
            (void) abi->pinSfiAgainstBytecodeFlushing(factorySfi);
        }
        if (const Addr shadowSfi = shadowSfiVal.IsEmpty() ? 0 : V8AbiLayout::unwrapLocal(shadowSfiVal);
            V8AbiLayout::isHeapObject(shadowSfi)) {
            const Addr curShadowBc = abi->readSfiBytecodeArray(shadowSfi);
            const Addr wantBaseBc  = record->activeBaseBytecode(isolate, *abi);
            if (curShadowBc == 0 || (wantBaseBc != 0 && curShadowBc != wantBaseBc)) {
                const auto baseData = record->activeBaseTrustedDataRaw(isolate, *abi);
                if (!abi->isValidBytecodeTrustedDataRaw(baseData)) {
                    return {};
                }
                abi->writeSfiTrustedDataRaw(shadowSfi, baseData);
                if (const Addr baseFeedback = record->activeBaseFeedbackMetadata(isolate);
                    baseFeedback != 0 && abi->sfiOuterScopeOrFeedbackMetadataOffset >= 0) {
                    abi->writeSfiFeedbackMetadata(shadowSfi, baseFeedback);
                }
            }
            (void) abi->pinSfiAgainstBytecodeFlushing(shadowSfi);
            if (abi->readSfiBytecodeArray(shadowSfi) == 0) {
                return {};
            }
        }

        v8::Local<v8::Value> createdVal;
        if (!factory->Call(targetCtx, v8::Undefined(isolate), 0, nullptr).ToLocal(&createdVal) ||
            !createdVal->IsFunction()) {
            return {};
        }
        const auto createdFn = createdVal.As<v8::Function>();

        const Addr calleeAddr  = V8AbiLayout::unwrapLocal(calleeFn);
        const Addr createdAddr = V8AbiLayout::unwrapLocal(createdFn);
        if (const Addr calleeContext = abi->readJsFunctionContext(calleeAddr);
            V8AbiLayout::isHeapObject(calleeContext)) {
            abi->writeJsFunctionContext(createdAddr, calleeContext);
        }
        if (record->kindInfo.isConstructible) {
            const auto calleeProto  = calleeFn->GetPrototypeV2();
            const auto createdProto = createdFn->GetPrototypeV2();
            if (!calleeProto.IsEmpty() && !calleeProto->StrictEquals(createdProto)) {
                (void) createdFn->SetPrototypeV2(targetCtx, calleeProto);
            }
        }
        return createdFn;
    }

    static void CreateOriginalClosureCallback(const v8::FunctionCallbackInfo<v8::Value>& info) {
        auto* iso = info.GetIsolate();
        if (info.Data().IsEmpty() || !info.Data()->IsExternal() || info.Length() < 2 || !info[1]->IsFunction()) {
            return;
        }
        const auto* box = static_cast<CallbackBox*>(info.Data().As<v8::External>()->Value());
        if (box == nullptr || !box->alive || !box->alive->load(std::memory_order_acquire) || box->self == nullptr ||
            !box->self->initialized) {
            return;
        }
        const auto* self    = box->self;
        const auto  context = iso->GetCurrentContext();
        if (context.IsEmpty()) {
            return;
        }
        const std::int32_t hookId = info[0]->IsInt32() ? info[0].As<v8::Int32>()->Value() : 0;
        const auto         record = self->findRecordById(hookId);
        if (!record) {
            return;
        }
        v8::Local<v8::Function> created;
        if (self->createOriginalClosure(context, record, info[1].As<v8::Function>()).ToLocal(&created)) {
            info.GetReturnValue().Set(created);
        }
    }

    [[nodiscard]] auto findRecordBySfiLocked(const Addr sfi) const noexcept -> std::shared_ptr<HookedFunctionRecord> {
        for (const auto& record: recordsByHookId) {
            if (record && V8AbiLayout::readGlobalRaw(record->targetSfiStrong) == sfi) {
                return record;
            }
        }
        return nullptr;
    }

    [[nodiscard]] auto getOrCreateOriginalClosure(const v8::Local<v8::Context>                 context,
                                                  const std::shared_ptr<HookedFunctionRecord>& record,
                                                  const v8::Local<v8::Function>                calleeFn) const
            -> v8::MaybeLocal<v8::Function> {
        const auto weakMap = record->originalClosureWeakMap.Get(isolate);
        const auto wmGet   = weakMapGet.Get(isolate);
        const auto wmSet   = weakMapSet.Get(isolate);

        v8::Local<v8::Value> key = calleeFn;
        v8::Local<v8::Value> cached;
        if (wmGet->Call(context, weakMap, 1, &key).ToLocal(&cached) && cached->IsFunction()) {
            return cached.As<v8::Function>();
        }

        v8::Local<v8::Function> createdFn;
        if (!createOriginalClosure(context, record, calleeFn).ToLocal(&createdFn)) {
            return {};
        }

        v8::Local<v8::Value> setArgs[2] = {calleeFn, createdFn};
        (void) wmSet->Call(context, weakMap, 2, setArgs);
        return createdFn;
    }

    [[nodiscard]] auto invokeOriginalFunction(const v8::Local<v8::Context>                 context,
                                              const std::shared_ptr<HookedFunctionRecord>& record,
                                              const v8::Local<v8::Function>                calleeFn,
                                              const v8::Local<v8::Value>                   receiver,
                                              const v8::Local<v8::Value>                   newTarget,
                                              const std::span<const v8::Local<v8::Value>>  args) const
            -> v8::MaybeLocal<v8::Value> {
        v8::Local<v8::Function> originalFn;
        if (!getOrCreateOriginalClosure(context, record, calleeFn).ToLocal(&originalFn)) {
            return {};
        }

        if (!newTarget.IsEmpty() && !newTarget->IsUndefined()) {
            const auto argArray = v8::Array::New(isolate, static_cast<int>(args.size()));
            for (std::size_t i = 0; i < args.size(); ++i) {
                (void) argArray->Set(context, static_cast<std::uint32_t>(i), args[i]);
            }
            v8::Local<v8::Value> constructArgs[3] = {originalFn, argArray, newTarget};
            return reflectConstructFn.Get(isolate)->Call(context, v8::Undefined(isolate), 3, constructArgs);
        }

        if (args.empty()) {
            return originalFn->Call(context, receiver, 0, nullptr);
        }
        return originalFn->Call(
                context, receiver, static_cast<int>(args.size()), const_cast<v8::Local<v8::Value>*>(args.data()));
    }

    static void InvokeOriginalCallback(const v8::FunctionCallbackInfo<v8::Value>& info) {
        auto* isolate = info.GetIsolate();
        if (info.Length() < 3 || info[0].IsEmpty() || !info[0]->IsExternal()) {
            return;
        }
        const auto* state = static_cast<OriginalCallState*>(info[0].As<v8::External>()->Value());
        if (state == nullptr || !state->alive || !state->alive->load(std::memory_order_acquire) ||
            state->self == nullptr || !state->self->initialized || !state->record || state->calleeFn.IsEmpty()) {
            return;
        }

        auto context = isolate->GetCurrentContext();
        if (context.IsEmpty() && !state->savedContext.IsEmpty()) {
            context = state->savedContext.Get(isolate);
        }
        if (context.IsEmpty()) {
            return;
        }

        constexpr std::uint32_t               kStackCap = 16;
        v8::Local<v8::Value>                  stackArgs[kStackCap];
        std::vector<v8::Local<v8::Value>>     heapArgs;
        std::span<const v8::Local<v8::Value>> callArgs;
        if (info[2]->IsObject()) {
            const auto           argsObj = info[2].As<v8::Object>();
            v8::Local<v8::Value> lenVal;
            if (argsObj->Get(context, state->self->lengthKey.Get(isolate)).ToLocal(&lenVal) && lenVal->IsUint32()) {
                const auto len = lenVal.As<v8::Uint32>()->Value();
                if (len <= kStackCap) {
                    for (std::uint32_t i = 0; i < len; ++i) {
                        v8::Local<v8::Value> item;
                        stackArgs[i] = argsObj->Get(context, i).ToLocal(&item)
                                               ? item
                                               : v8::Local<v8::Value>(v8::Undefined(isolate));
                    }
                    callArgs = std::span<const v8::Local<v8::Value>>(stackArgs, len);
                } else {
                    heapArgs.reserve(len);
                    for (std::uint32_t i = 0; i < len; ++i) {
                        v8::Local<v8::Value> item;
                        heapArgs.push_back(argsObj->Get(context, i).ToLocal(&item)
                                                   ? item
                                                   : v8::Local<v8::Value>(v8::Undefined(isolate)));
                    }
                    callArgs = heapArgs;
                }
            }
        }

        v8::Local<v8::Value> receiver = state->defaultReceiver.IsEmpty() ? v8::Local<v8::Value>(v8::Undefined(isolate))
                                                                         : state->defaultReceiver.Get(isolate);
        if (!info[1].IsEmpty() && !info[1]->IsUndefined()) {
            receiver = info[1];
        }

        const auto calleeFn  = state->calleeFn.Get(isolate);
        const auto newTarget = state->newTarget.IsEmpty() ? v8::Local<v8::Value>(v8::Undefined(isolate))
                                                          : state->newTarget.Get(isolate);

        v8::Local<v8::Value> ret;
        if (state->self
                    ->invokeChainStep(context,
                                      state->record,
                                      state->chain,
                                      state->nextIndex,
                                      calleeFn,
                                      receiver,
                                      newTarget,
                                      callArgs)
                    .ToLocal(&ret)) {
            info.GetReturnValue().Set(ret);
        }
    }

    [[nodiscard]] auto invokeChainStep(v8::Local<v8::Context>                           context,
                                       const std::shared_ptr<HookedFunctionRecord>&     record,
                                       const std::vector<std::shared_ptr<DetourEntry>>& chain,
                                       const std::size_t                                index,
                                       const v8::Local<v8::Function>                    calleeFn,
                                       const v8::Local<v8::Value>                       receiver,
                                       const v8::Local<v8::Value>                       newTarget,
                                       const std::span<const v8::Local<v8::Value>> args) -> v8::MaybeLocal<v8::Value> {
        v8::Local<v8::Context> calleeContext;
        bool                   checkedCalleeContext = false;
        std::size_t            cursor               = index;
        while (cursor < chain.size()) {
            const auto& candidate = chain[cursor];
            if (candidate->removed.load(std::memory_order_acquire) ||
                !candidate->enabled.load(std::memory_order_acquire)) {
                ++cursor;
                continue;
            }
            if (candidate->hasOwnerContext) {
                if (candidate->weakOwnerContext.IsEmpty()) {
                    ++cursor;
                    continue;
                }
                if (!checkedCalleeContext) {
                    checkedCalleeContext = true;
                    (void) calleeFn->GetCreationContext().ToLocal(&calleeContext);
                }
                if (!calleeContext.IsEmpty() && calleeContext != candidate->weakOwnerContext.Get(isolate)) {
                    ++cursor;
                    continue;
                }
            }
            break;
        }
        if (cursor >= chain.size()) {
            return invokeOriginalFunction(context, record, calleeFn, receiver, newTarget, args);
        }

        const auto& entry = chain[cursor];
        entry->inFlight.fetch_add(1, std::memory_order_seq_cst);
        struct EntryGuard {
            std::atomic<std::uint32_t>* count;
            ~EntryGuard() {
                count->fetch_sub(1, std::memory_order_seq_cst);
            }
        } entryGuard{&entry->inFlight};
        ActiveDetourScope activeScope(entry->id);

        NativeDetourFn          nativeCopy;
        v8::Local<v8::Function> jsCopy;
        if (!entry->removed.load(std::memory_order_seq_cst)) {
            nativeCopy = entry->nativeDetour;
            if (!entry->jsDetour.IsEmpty()) {
                jsCopy = entry->jsDetour.Get(isolate);
            }
        }

        if (nativeCopy) {
            auto nextFn = [this, context, record, chain, nextIdx = cursor + 1, calleeFn, newTarget](
                                  const v8::Local<v8::Value>               nextReceiver,
                                  const std::vector<v8::Local<v8::Value>>& nextArgs) {
                return invokeChainStep(context, record, chain, nextIdx, calleeFn, nextReceiver, newTarget, nextArgs);
            };
            NativeCallContext callContext{};
            callContext.isolate   = isolate;
            callContext.context   = context;
            callContext.callee    = calleeFn;
            callContext.receiver  = receiver;
            callContext.newTarget = newTarget;
            callContext.args.assign(args.begin(), args.end());
            callContext.invokeNextFn = std::move(nextFn);
            return nativeCopy(callContext);
        }

        if (!jsCopy.IsEmpty()) {
            auto* callState      = new OriginalCallState{};
            callState->self      = this;
            callState->alive     = aliveFlag;
            callState->record    = record;
            callState->chain     = chain;
            callState->nextIndex = cursor + 1;
            callState->savedContext.Reset(isolate, context);
            callState->calleeFn.Reset(isolate, calleeFn);
            callState->defaultReceiver.Reset(isolate, receiver);
            callState->newTarget.Reset(isolate, newTarget);

            const auto ext = v8::External::New(isolate, callState);
            callState->weakExternal.Reset(isolate, ext);
            callState->weakExternal.SetWeak(
                    callState,
                    [](const v8::WeakCallbackInfo<OriginalCallState>& info) {
                        auto* st = info.GetParameter();
                        st->weakExternal.Reset();
                        delete st;
                    },
                    v8::WeakCallbackType::kParameter);

            v8::Local<v8::Value> wrapperArgs[2] = {originalCallBridgeFn.Get(isolate), ext};
            v8::Local<v8::Value> wrapperVal;
            if (!makeOriginalWrapperFn.Get(isolate)
                         ->Call(context, v8::Undefined(isolate), 2, wrapperArgs)
                         .ToLocal(&wrapperVal) ||
                !wrapperVal->IsFunction()) {
                return {};
            }
            const auto            wrapperFn     = wrapperVal.As<v8::Function>();
            constexpr std::size_t kStackCallCap = 17;
            if (args.size() + 1 <= kStackCallCap) {
                v8::Local<v8::Value> stackCall[kStackCallCap];
                stackCall[0] = wrapperFn;
                for (std::size_t i = 0; i < args.size(); ++i) {
                    stackCall[i + 1] = args[i];
                }
                return jsCopy->Call(context, receiver, static_cast<int>(args.size() + 1), stackCall);
            }
            std::vector<v8::Local<v8::Value>> jsCallArgs;
            jsCallArgs.reserve(args.size() + 1);
            jsCallArgs.emplace_back(wrapperFn);
            for (const auto& arg: args) {
                jsCallArgs.push_back(arg);
            }
            return jsCopy->Call(context, receiver, static_cast<int>(jsCallArgs.size()), jsCallArgs.data());
        }

        return invokeChainStep(context, record, chain, cursor + 1, calleeFn, receiver, newTarget, args);
    }

    static void DispatchCallback(const v8::FunctionCallbackInfo<v8::Value>& info) {
        auto* isolate = info.GetIsolate();
        if (info.Data().IsEmpty() || !info.Data()->IsExternal() || info.Length() < 5) {
            return;
        }
        const auto* box = static_cast<CallbackBox*>(info.Data().As<v8::External>()->Value());
        if (box == nullptr || !box->alive || !box->alive->load(std::memory_order_acquire) || box->self == nullptr ||
            !box->self->initialized) {
            return;
        }
        auto* self = box->self;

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

        const auto record = self->findRecordById(hookId);
        if (!record) {
            return;
        }

        constexpr std::uint32_t               kStackCap = 16;
        v8::Local<v8::Value>                  stackArgs[kStackCap];
        std::vector<v8::Local<v8::Value>>     heapArgs;
        std::span<const v8::Local<v8::Value>> args;
        if (argsVal->IsObject()) {
            const auto           argsObj = argsVal.As<v8::Object>();
            v8::Local<v8::Value> lenVal;
            if (argsObj->Get(context, self->lengthKey.Get(isolate)).ToLocal(&lenVal) && lenVal->IsUint32()) {
                const auto len = lenVal.As<v8::Uint32>()->Value();
                if (len <= kStackCap) {
                    for (std::uint32_t i = 0; i < len; ++i) {
                        v8::Local<v8::Value> item;
                        stackArgs[i] = argsObj->Get(context, i).ToLocal(&item)
                                               ? item
                                               : v8::Local<v8::Value>(v8::Undefined(isolate));
                    }
                    args = std::span<const v8::Local<v8::Value>>(stackArgs, len);
                } else {
                    heapArgs.reserve(len);
                    for (std::uint32_t i = 0; i < len; ++i) {
                        v8::Local<v8::Value> item;
                        heapArgs.push_back(argsObj->Get(context, i).ToLocal(&item)
                                                   ? item
                                                   : v8::Local<v8::Value>(v8::Undefined(isolate)));
                    }
                    args = heapArgs;
                }
            }
        }

        std::shared_ptr<const std::vector<std::shared_ptr<DetourEntry>>> chainPtr;
        {
            std::lock_guard lock(record->detoursMutex);
            chainPtr = record->activeChainSnapshot;
        }
        static constexpr std::vector<std::shared_ptr<DetourEntry>> kEmptyChain;
        const auto&                                                chain = chainPtr ? *chainPtr : kEmptyChain;

        v8::Local<v8::Value> result;
        if (self->invokeChainStep(context, record, chain, 0, calleeFn, receiver, newTarget, args).ToLocal(&result)) {
            info.GetReturnValue().Set(result);
        }
    }

    void applyRecordStateToTarget(const v8::Local<v8::Context>                 context,
                                  const std::shared_ptr<HookedFunctionRecord>& record,
                                  const bool                                   wantTrampoline,
                                  const v8::Local<v8::Function>                knownClosure,
                                  const bool                                   deoptExisting) const {
        if (const Addr targetSfi = V8AbiLayout::unwrapLocal(record->targetSfiStrong.Get(isolate));
            !V8AbiLayout::isHeapObject(targetSfi)) {
            return;
        }

        const bool mutateFeedbackMetadata = !record->reusesOriginalFeedback;
        if (deoptimizer != nullptr) {
            if (deoptExisting && !context.IsEmpty()) {
                deoptimizer->drainPendingBaselineInstall(isolate, context);
            }
            const Addr currentSfi = V8AbiLayout::unwrapLocal(record->targetSfiStrong.Get(isolate));
            if (!V8AbiLayout::isHeapObject(currentSfi)) {
                return;
            }
            if (deoptExisting && !context.IsEmpty()) {
                (void) deoptimizer->deoptimizeForFunction(isolate, context, currentSfi, true, mutateFeedbackMetadata);
            }
            if (!knownClosure.IsEmpty()) {
                deoptimizer->resetSingleClosure(V8AbiLayout::unwrapLocal(knownClosure), mutateFeedbackMetadata);
            }
        }

        const Addr liveTargetSfi = V8AbiLayout::unwrapLocal(record->targetSfiStrong.Get(isolate));
        if (!V8AbiLayout::isHeapObject(liveTargetSfi)) {
            return;
        }
        const std::uint64_t desiredData     = wantTrampoline ? record->activeTrampolineTrustedDataRaw(isolate, *abi)
                                                             : record->activeBaseTrustedDataRaw(isolate, *abi);
        const Addr          desiredBytecode = wantTrampoline ? record->currentTrampolineBytecode(isolate, *abi)
                                                             : record->activeBaseBytecode(isolate, *abi);
        const Addr desiredFeedback = mutateFeedbackMetadata
                                             ? (wantTrampoline ? record->currentTrampolineFeedbackMetadata(isolate)
                                                               : record->activeBaseFeedbackMetadata(isolate))
                                             : 0;

        if (abi->isValidBytecodeTrustedDataRaw(desiredData)) {
            abi->writeSfiTrustedDataRaw(liveTargetSfi, desiredData);
        }
        if (mutateFeedbackMetadata && desiredFeedback != 0 && abi->sfiOuterScopeOrFeedbackMetadataOffset >= 0) {
            abi->writeSfiFeedbackMetadata(liveTargetSfi, desiredFeedback);
        }
        record->trampolineInstalled = wantTrampoline;

        if (wantTrampoline || record->patchedTrustedDataRaw != 0) {
            if (abi->pinSfiAgainstBytecodeFlushing(liveTargetSfi)) {
                record->targetWasAllowLazy = true;
            }
        } else {
            abi->restoreSfiAllowLazyCompilation(liveTargetSfi, record->targetWasAllowLazy);
            record->targetWasAllowLazy = false;
        }

        if (deoptimizer != nullptr) {
            if (wantTrampoline || record->patchedTrustedDataRaw != 0) {
                deoptimizer->pinFunction(liveTargetSfi,
                                         abi->sfiTrustedFunctionDataIsIndirect ? desiredData : 0,
                                         desiredBytecode,
                                         desiredFeedback);
            } else {
                deoptimizer->unpinFunction(liveTargetSfi);
            }
        }
    }

    [[nodiscard]] static bool hasAnyEnabledDetour(const std::shared_ptr<HookedFunctionRecord>& record) {
        std::lock_guard lock(record->detoursMutex);
        for (const auto& entry: record->detours) {
            if (entry && !entry->removed.load(std::memory_order_acquire) &&
                entry->enabled.load(std::memory_order_acquire)) {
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

FunctionTrampolineManager::FunctionTrampolineManager() = default;
FunctionTrampolineManager::~FunctionTrampolineManager() {
    shutdown();
}

auto FunctionTrampolineManager::initialize(v8::Isolate*                 isolate,
                                           const v8::Local<v8::Context> context,
                                           const V8AbiLayout*           abi,
                                           V8Deoptimizer*               deoptimizer,
                                           const IgnitionTable*         table,
                                           const bool                   promoteNow) -> Expected<void> {
    if (isolate == nullptr || context.IsEmpty() || abi == nullptr || !abi->valid) {
        return Unexpected(MakeTrampolineError("FunctionTrampolineManager::initialize: invalid arguments",
                                              CommonErrorCode::InvalidArgument));
    }
    if (!mImpl) {
        mImpl = std::make_unique<Impl>();
    }
    if (mImpl->initialized) {
        return {};
    }

    const v8::HandleScope scope(isolate);

    v8::Local<v8::Context> helperCtx;
    {
        const ScriptCapture::SuppressScope suppress;
        helperCtx = v8::Context::New(isolate);
    }
    if (helperCtx.IsEmpty()) {
        helperCtx = context;
    }
    const v8::Context::Scope ctxScope(helperCtx);

    mImpl->isolate     = isolate;
    mImpl->abi         = abi;
    mImpl->deoptimizer = deoptimizer;
    mImpl->table       = table;
    mImpl->aliveFlag   = std::make_shared<std::atomic<bool>>(false);
    mImpl->helperContext.Reset(isolate, helperCtx);
    mImpl->initContext.Reset(isolate, context);
    mImpl->initContext.SetWeak();

    auto*      box = new Impl::CallbackBox{mImpl.get(), mImpl->aliveFlag, {}};
    const auto ext = v8::External::New(isolate, box);
    box->weakExt.Reset(isolate, ext);
    box->weakExt.SetWeak(
            box,
            [](const v8::WeakCallbackInfo<Impl::CallbackBox>& wi) {
                auto* b = wi.GetParameter();
                b->weakExt.Reset();
                delete b;
            },
            v8::WeakCallbackType::kParameter);

    v8::Local<v8::Function> dispatchFn;
    v8::Local<v8::Function> createOrigFn;
    v8::Local<v8::Function> origBridgeFn;
    if (!v8::Function::New(helperCtx, &Impl::DispatchCallback, ext, 5, v8::ConstructorBehavior::kThrow)
                 .ToLocal(&dispatchFn) ||
        !v8::Function::New(helperCtx, &Impl::CreateOriginalClosureCallback, ext, 2, v8::ConstructorBehavior::kThrow)
                 .ToLocal(&createOrigFn) ||
        !v8::Function::New(helperCtx, &Impl::InvokeOriginalCallback, ext, 3, v8::ConstructorBehavior::kThrow)
                 .ToLocal(&origBridgeFn)) {
        return Unexpected(MakeTrampolineError("FunctionTrampolineManager: failed to create dispatch callbacks"));
    }

    static constexpr std::string_view kFastRuntimeSource = R"JS(
(function(slowDispatch, createOriginal) {
    "use strict";
    const slots = [];
    const getProto = Object.getPrototypeOf;
    function resolveOriginal(wm, id, callee) {
        let orig = wm.get(callee);
        if (orig === undefined) {
            orig = createOriginal(id, callee);
            if (orig === undefined) return undefined;
            wm.set(callee, orig);
        }
        return orig;
    }
    function fastDispatch(id, callee, recv, newTarget, args) {
        const s = slots[id];
        if (s !== undefined && newTarget === undefined) {
            if (s.passthrough) {
                const orig = resolveOriginal(s.wm, id, callee);
                return orig === undefined ? undefined : orig.apply(recv, args);
            }
            if (s.fast) {
                let detour = s.detour;
                if (s.byProto !== null) {
                    detour = s.byProto.get(getProto(callee));
                    if (detour === undefined) {
                        const orig = resolveOriginal(s.wm, id, callee);
                        return orig === undefined ? undefined : orig.apply(recv, args);
                    }
                } else if (s.ctxProto !== null && getProto(callee) !== s.ctxProto) {
                    const orig = resolveOriginal(s.wm, id, callee);
                    return orig === undefined ? undefined : orig.apply(recv, args);
                }
                const wm = s.wm;
                const origArg = function() {
                    const orig = resolveOriginal(wm, id, callee);
                    if (orig === undefined) return undefined;
                    const t = this === undefined ? recv : this;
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
    function clearSlot(id) {
        slots[id] = undefined;
    }
    function clearAllSlots() {
        slots.length = 0;
    }
    function makeOriginalWrapper(bridgeFn, ext) {
        return function() {
            return bridgeFn(ext, this, arguments);
        };
    }
    return {
        fastDispatch,
        setSlot,
        clearSlot,
        clearAllSlots,
        makeOriginalWrapper,
        rc: Reflect.construct,
        wmCtor: WeakMap,
        wmGet: WeakMap.prototype.get,
        wmSet: WeakMap.prototype.set,
    };
})
)JS";

    v8::Local<v8::Value> factoryVal;
    if (!EvalEagerScript(isolate, helperCtx, kFastRuntimeSource).ToLocal(&factoryVal) || !factoryVal->IsFunction()) {
        return Unexpected(MakeTrampolineError("FunctionTrampolineManager: failed to compile JS fast-dispatch runtime"));
    }
    v8::Local<v8::Value> initArgs[2] = {dispatchFn, createOrigFn};
    v8::Local<v8::Value> helpersVal;
    if (!factoryVal.As<v8::Function>()->Call(helperCtx, v8::Undefined(isolate), 2, initArgs).ToLocal(&helpersVal) ||
        !helpersVal->IsObject()) {
        return Unexpected(
                MakeTrampolineError("FunctionTrampolineManager: failed to initialize JS fast-dispatch runtime"));
    }
    const auto helpersObj = helpersVal.As<v8::Object>();
    auto       getHelper  = [&](const char* key) -> v8::Local<v8::Function> {
        v8::Local<v8::Value> val;
        if (helpersObj->Get(helperCtx, v8::String::NewFromUtf8(isolate, key).ToLocalChecked()).ToLocal(&val) &&
            val->IsFunction()) {
            return val.As<v8::Function>();
        }
        return {};
    };

    const auto fastDisp    = getHelper("fastDispatch");
    const auto setSlot     = getHelper("setSlot");
    const auto clearSlot   = getHelper("clearSlot");
    const auto clearSlots  = getHelper("clearAllSlots");
    const auto makeWrapper = getHelper("makeOriginalWrapper");
    const auto rc          = getHelper("rc");
    const auto wmCtor      = getHelper("wmCtor");
    const auto wmGet       = getHelper("wmGet");
    const auto wmSet       = getHelper("wmSet");
    if (fastDisp.IsEmpty() || setSlot.IsEmpty() || clearSlot.IsEmpty() || clearSlots.IsEmpty() ||
        makeWrapper.IsEmpty() || rc.IsEmpty() || wmCtor.IsEmpty() || wmGet.IsEmpty() || wmSet.IsEmpty()) {
        return Unexpected(MakeTrampolineError("FunctionTrampolineManager: missing JS runtime helpers"));
    }

    mImpl->originalCallBridgeFn.Reset(isolate, origBridgeFn);
    mImpl->fastDispatchFn.Reset(isolate, fastDisp);
    mImpl->setSlotFn.Reset(isolate, setSlot);
    mImpl->clearSlotFn.Reset(isolate, clearSlot);
    mImpl->clearAllSlotsFn.Reset(isolate, clearSlots);
    mImpl->makeOriginalWrapperFn.Reset(isolate, makeWrapper);
    mImpl->reflectConstructFn.Reset(isolate, rc);
    mImpl->weakMapCtor.Reset(isolate, wmCtor);
    mImpl->weakMapGet.Reset(isolate, wmGet);
    mImpl->weakMapSet.Reset(isolate, wmSet);
    mImpl->lengthKey.Reset(
            isolate, v8::String::NewFromUtf8(isolate, "length", v8::NewStringType::kInternalized, 6).ToLocalChecked());

    if (promoteNow) {
        isolate->LowMemoryNotification();
        mImpl->dispatchTenured = true;
    } else {
        mImpl->dispatchTenured = false;
    }

    mImpl->aliveFlag->store(true, std::memory_order_release);
    mImpl->initialized = true;
    return {};
}

void FunctionTrampolineManager::markDispatchTenured() const noexcept {
    if (mImpl) {
        mImpl->dispatchTenured = true;
    }
}

void FunctionTrampolineManager::setPatchedBaseResolver(PatchedBaseResolver resolver) const {
    if (!mImpl) {
        return;
    }
    std::lock_guard lock(mImpl->mutex);
    mImpl->patchedBaseResolver = std::move(resolver);
}

void FunctionTrampolineManager::shutdown() const noexcept {
    if (!mImpl || !mImpl->initialized) {
        return;
    }
    mImpl->aliveFlag->store(false, std::memory_order_release);
    std::vector<std::shared_ptr<HookedFunctionRecord>> records;
    {
        std::lock_guard lock(mImpl->mutex);
        records.swap(mImpl->recordsByHookId);
        mImpl->detoursById.clear();
        mImpl->protoCache.clear();
        mImpl->patchedBaseResolver = nullptr;
        mImpl->recordCount.store(0, std::memory_order_release);
    }

    if (mImpl->isolate != nullptr) {
        const v8::HandleScope scope(mImpl->isolate);
        const auto            ctx = mImpl->resolveContext({});
        if (!ctx.IsEmpty() && !mImpl->clearAllSlotsFn.IsEmpty()) {
            const v8::Context::Scope ctxScope(ctx);
            const v8::TryCatch       tc(mImpl->isolate);
            (void) mImpl->clearAllSlotsFn.Get(mImpl->isolate)->Call(ctx, v8::Undefined(mImpl->isolate), 0, nullptr);
        }
        std::vector<Addr> restoredSfis;
        restoredSfis.reserve(records.size());
        for (const auto& record: records) {
            if (!record) {
                continue;
            }
            if (!record->targetSfiStrong.IsEmpty() && mImpl->abi != nullptr && mImpl->abi->valid) {
                if (const Addr sfi = V8AbiLayout::readGlobalRaw(record->targetSfiStrong);
                    V8AbiLayout::isHeapObject(sfi)) {
                    std::uint64_t originalData = 0;
                    if (!record->originalBytecodeStrong.IsEmpty()) {
                        originalData = mImpl->abi->resolveTrustedDataRawFromStrongRoot(
                                V8AbiLayout::readGlobalRaw(record->originalBytecodeStrong));
                    }
                    if (originalData == 0 && mImpl->abi->sfiTrustedFunctionDataIsIndirect) {
                        originalData = record->originalTrustedDataRaw;
                    }
                    if (mImpl->abi->isValidBytecodeTrustedDataRaw(originalData)) {
                        mImpl->abi->writeSfiTrustedDataRaw(sfi, originalData);
                    }
                    if (const Addr originalFeedback = record->currentOriginalFeedbackMetadata(mImpl->isolate);
                        originalFeedback != 0 && mImpl->abi->sfiOuterScopeOrFeedbackMetadataOffset >= 0) {
                        mImpl->abi->writeSfiFeedbackMetadata(sfi, originalFeedback);
                    }
                    mImpl->abi->restoreSfiAllowLazyCompilation(sfi, record->targetWasAllowLazy);
                    record->targetWasAllowLazy = false;
                    if (mImpl->deoptimizer != nullptr) {
                        mImpl->deoptimizer->unpinFunction(sfi);
                    }
                    if (record->trampolineInstalled) {
                        restoredSfis.push_back(sfi);
                    }
                }
            }
            {
                std::lock_guard detoursLock(record->detoursMutex);
                for (auto& entry: record->detours) {
                    if (entry) {
                        entry->removed.store(true, std::memory_order_seq_cst);
                        entry->jsDetour.Reset();
                        entry->weakOwnerContext.Reset();
                    }
                }
                record->detours.clear();
            }
            record->targetSfiStrong.Reset();
            for (auto& cf: record->contextFactories) {
                cf.weakContext.Reset();
                cf.factoryFn.Reset();
                cf.shadowSfiStrong.Reset();
            }
            record->contextFactories.clear();
            record->originalBytecodeStrong.Reset();
            record->originalAnchorFn.Reset();
            record->originalFeedbackMetadataStrong.Reset();
            record->patchedBytecodeStrong.Reset();
            record->patchedFeedbackMetadataStrong.Reset();
            record->trampolineBytecodeStrong.Reset();
            record->trampolineFeedbackMetadataStrong.Reset();
            record->trampolineFnStrong.Reset();
            record->originalClosureWeakMap.Reset();
        }
        if (mImpl->deoptimizer != nullptr && !restoredSfis.empty() && !ctx.IsEmpty()) {
            const v8::Context::Scope ctxScope(ctx);
            (void) mImpl->deoptimizer->deoptimizeForFunctions(mImpl->isolate, ctx, restoredSfis, true, false);
        }
    }

    mImpl->helperContext.Reset();
    mImpl->initContext.Reset();
    mImpl->originalCallBridgeFn.Reset();
    mImpl->fastDispatchFn.Reset();
    mImpl->setSlotFn.Reset();
    mImpl->clearSlotFn.Reset();
    mImpl->clearAllSlotsFn.Reset();
    mImpl->makeOriginalWrapperFn.Reset();
    mImpl->reflectConstructFn.Reset();
    mImpl->weakMapCtor.Reset();
    mImpl->weakMapGet.Reset();
    mImpl->weakMapSet.Reset();
    mImpl->lengthKey.Reset();
    mImpl->dispatchTenured = false;
    mImpl->initialized     = false;
}

bool FunctionTrampolineManager::isInitialized() const noexcept {
    return mImpl && mImpl->initialized;
}

bool FunctionTrampolineManager::needsHeapDeoptForFunction(const Addr targetSfi) const noexcept {
    if (!mImpl || !mImpl->initialized || mImpl->abi == nullptr || !V8AbiLayout::isHeapObject(targetSfi)) {
        return true;
    }
    if (mImpl->recordCount.load(std::memory_order_acquire) != 0) {
        std::lock_guard lock(mImpl->mutex);
        if (const auto record = mImpl->findRecordBySfiLocked(targetSfi); record && record->trampolineInstalled) {
            return false;
        }
    }
    return true;
}

bool FunctionTrampolineManager::reusesOriginalFeedbackMetadata(const Addr targetSfi) const noexcept {
    if (!mImpl || !mImpl->initialized || !V8AbiLayout::isHeapObject(targetSfi)) {
        return false;
    }
    std::lock_guard lock(mImpl->mutex);
    const auto      record = mImpl->findRecordBySfiLocked(targetSfi);
    return record && record->reusesOriginalFeedback;
}

auto FunctionTrampolineManager::addDetour(const v8::Local<v8::Context>  context,
                                          const Addr                    targetSfi,
                                          const DetourSpec&             spec,
                                          const v8::Local<v8::Function> knownClosure,
                                          const bool deoptExisting) const -> Expected<std::uint64_t> {
    if (!mImpl || !mImpl->initialized) {
        return Unexpected(MakeTrampolineError("FunctionTrampolineManager is not initialized"));
    }
    if (context.IsEmpty() || !V8AbiLayout::isHeapObject(targetSfi)) {
        return Unexpected(MakeTrampolineError("FunctionTrampolineManager::addDetour: invalid target SFI",
                                              CommonErrorCode::InvalidArgument));
    }
    if (!spec.nativeDetour && spec.jsDetour.IsEmpty()) {
        return Unexpected(MakeTrampolineError("FunctionTrampolineManager::addDetour: detour callback is empty",
                                              CommonErrorCode::InvalidArgument));
    }

    const v8::HandleScope    scope(mImpl->isolate);
    const v8::Context::Scope ctxScope(context);

    const auto targetSfiHandle = V8AbiLayout::wrapAddress(mImpl->isolate, targetSfi);
    if (targetSfiHandle.IsEmpty()) {
        return Unexpected(MakeTrampolineError("FunctionTrampolineManager::addDetour: failed to wrap target SFI"));
    }

    std::shared_ptr<HookedFunctionRecord> record;
    bool                                  newlyCreated = false;
    {
        std::lock_guard lock(mImpl->mutex);
        record = mImpl->findRecordBySfiLocked(V8AbiLayout::unwrapLocal(targetSfiHandle));
    }

    if (!record) {
        const bool prePinnedLazy = mImpl->abi->pinSfiAgainstBytecodeFlushing(V8AbiLayout::unwrapLocal(targetSfiHandle));
        bool       pinOwnershipTransferred = false;
        struct PrePinRollback {
            const V8AbiLayout*   abi;
            v8::Local<v8::Value> sfiHandle;
            bool                 wasLazy;
            bool*                transferred;
            ~PrePinRollback() {
                if (wasLazy && !*transferred) {
                    abi->restoreSfiAllowLazyCompilation(V8AbiLayout::unwrapLocal(sfiHandle), true);
                }
            }
        } prePinRollback{mImpl->abi, targetSfiHandle, prePinnedLazy, &pinOwnershipTransferred};

        if (!mImpl->dispatchTenured) {
            mImpl->isolate->LowMemoryNotification();
            mImpl->dispatchTenured = true;
        }
        const Addr          currentSfi = V8AbiLayout::unwrapLocal(targetSfiHandle);
        PatchedBaseResolver resolverCopy;
        {
            std::lock_guard lock(mImpl->mutex);
            resolverCopy = mImpl->patchedBaseResolver;
        }
        std::optional<PatchedBaseSnapshot> prePatched       = resolverCopy ? resolverCopy(currentSfi) : std::nullopt;
        const Addr                         originalBytecode = prePatched && prePatched->origBytecode != 0
                                                                      ? prePatched->origBytecode
                                                                      : mImpl->abi->readSfiBytecodeArray(currentSfi);
        if (originalBytecode == 0) {
            return Unexpected(MakeTrampolineError(
                    "FunctionTrampolineManager::addDetour: target SFI has no compiled BytecodeArray"));
        }
        v8::Global<v8::Value> origBcRoot;
        if (const auto rootVal = mImpl->abi->makeBytecodeStrongRoot(mImpl->isolate, originalBytecode);
            !rootVal.IsEmpty()) {
            origBcRoot.Reset(mImpl->isolate, rootVal);
        }
        v8::Global<v8::Value> prePatchedBcRoot;
        v8::Global<v8::Value> preOrigFmRoot;
        if (prePatched) {
            if (V8AbiLayout::isHeapObject(prePatched->patchedBytecode)) {
                if (const auto pRoot = mImpl->abi->makeBytecodeStrongRoot(mImpl->isolate, prePatched->patchedBytecode);
                    !pRoot.IsEmpty()) {
                    prePatchedBcRoot.Reset(mImpl->isolate, pRoot);
                }
            }
            if (V8AbiLayout::isHeapObject(prePatched->origFeedbackMetadata)) {
                preOrigFmRoot.Reset(mImpl->isolate,
                                    V8AbiLayout::wrapAddress(mImpl->isolate, prePatched->origFeedbackMetadata));
            }
        }

        const std::int32_t hookId = mImpl->nextHookId.fetch_add(1, std::memory_order_acq_rel);
        std::uint16_t      arity  = mImpl->abi->readSfiFormalParamCount(currentSfi);
        if (const std::int32_t paramCount = mImpl->abi->readBytecodeParameterCount(originalBytecode); paramCount >= 1) {
            arity = static_cast<std::uint16_t>(paramCount - 1);
        }
        const FunctionKindInfo kindInfo = InspectFunctionKind(*mImpl->abi, currentSfi);
        const auto reusableCallSlot     = FindReusableCallFeedbackSlot(mImpl->table, *mImpl->abi, originalBytecode);

        auto factoryRes = CompileOriginalClosureFactory(
                mImpl->isolate,
                context,
                *mImpl->abi,
                targetSfiHandle,
                arity,
                kindInfo,
                prePatched && prePatched->patchedTrustedDataRaw != 0 ? prePatched->patchedTrustedDataRaw : 0,
                V8AbiLayout::readGlobalRaw(preOrigFmRoot));
        if (!factoryRes) {
            return Unexpected(factoryRes.error());
        }

        const auto                   trampolineCtx = mImpl->resolveHelperContext(context);
        Expected<CompiledTrampoline> trampolineRes = Unexpected(MakeTrampolineError("uninitialized"));
        {
            const v8::Context::Scope trampScope(trampolineCtx);
            trampolineRes = CompileTrampoline(mImpl->isolate,
                                              trampolineCtx,
                                              *mImpl->abi,
                                              mImpl->table,
                                              mImpl->fastDispatchFn,
                                              hookId,
                                              arity,
                                              kindInfo,
                                              reusableCallSlot);
        }
        if (!trampolineRes) {
            return Unexpected(trampolineRes.error());
        }

        v8::Local<v8::Object> weakMapObj;
        {
            const v8::Context::Scope trampScope(trampolineCtx);
            if (!mImpl->weakMapCtor.Get(mImpl->isolate)->NewInstance(trampolineCtx, 0, nullptr).ToLocal(&weakMapObj)) {
                return Unexpected(MakeTrampolineError("FunctionTrampolineManager: failed to create WeakMap"));
            }
        }

        const Addr    liveSfi            = V8AbiLayout::unwrapLocal(targetSfiHandle);
        const Addr    liveOrigFeedback   = !preOrigFmRoot.IsEmpty() ? V8AbiLayout::readGlobalRaw(preOrigFmRoot)
                                                                    : mImpl->abi->readSfiFeedbackMetadata(liveSfi);
        std::uint64_t liveOrigTrustedRaw = 0;
        if (!origBcRoot.IsEmpty()) {
            liveOrigTrustedRaw =
                    mImpl->abi->resolveTrustedDataRawFromStrongRoot(V8AbiLayout::readGlobalRaw(origBcRoot));
        }
        if (liveOrigTrustedRaw == 0) {
            liveOrigTrustedRaw = prePatched && prePatched->origTrustedDataRaw != 0
                                         ? prePatched->origTrustedDataRaw
                                         : mImpl->abi->readSfiBytecodeTrustedDataRaw(liveSfi);
        }
        if (!mImpl->abi->isValidBytecodeTrustedDataRaw(liveOrigTrustedRaw)) {
            return Unexpected(MakeTrampolineError(
                    "FunctionTrampolineManager::addDetour: original BytecodeArray handle became invalid"));
        }

        v8::Global<v8::Function> origAnchorFn;
        if (mImpl->abi->sfiTrustedFunctionDataIsIndirect && origBcRoot.IsEmpty()) {
            const v8::Context::Scope trampScope(trampolineCtx);
            if (auto anchorRes = CreateSandboxOriginalAnchor(
                        mImpl->isolate, trampolineCtx, *mImpl->abi, arity, liveOrigTrustedRaw)) {
                origAnchorFn = std::move(*anchorRes);
            }
        }

        auto createdRecord                      = std::make_shared<HookedFunctionRecord>();
        createdRecord->hookId                   = hookId;
        createdRecord->arity                    = arity;
        createdRecord->kindInfo                 = kindInfo;
        createdRecord->reusesOriginalFeedback   = trampolineRes->reusesOriginalFeedbackMetadata;
        createdRecord->targetWasAllowLazy       = prePinnedLazy;
        createdRecord->originalTrustedDataRaw   = liveOrigTrustedRaw;
        createdRecord->trampolineTrustedDataRaw = trampolineRes->trustedDataRaw;
        createdRecord->targetSfiStrong.Reset(mImpl->isolate, targetSfiHandle);
        {
            HookedFunctionRecord::ContextOriginalFactory cf{};
            cf.weakContext.Reset(mImpl->isolate, context);
            cf.weakContext.SetWeak();
            cf.factoryFn       = std::move(factoryRes->first);
            cf.shadowSfiStrong = std::move(factoryRes->second);
            createdRecord->contextFactories.push_back(std::move(cf));
        }
        createdRecord->originalAnchorFn       = std::move(origAnchorFn);
        createdRecord->originalBytecodeStrong = std::move(origBcRoot);
        if (prePatched) {
            createdRecord->patchedTrustedDataRaw = prePatched->patchedTrustedDataRaw;
            if (!prePatchedBcRoot.IsEmpty()) {
                createdRecord->patchedBytecodeStrong = std::move(prePatchedBcRoot);
            }
        }
        if (liveOrigFeedback != 0) {
            createdRecord->originalFeedbackMetadataStrong.Reset(
                    mImpl->isolate, V8AbiLayout::wrapAddress(mImpl->isolate, liveOrigFeedback));
        }
        createdRecord->trampolineFnStrong               = std::move(trampolineRes->trampolineFunction);
        createdRecord->trampolineBytecodeStrong         = std::move(trampolineRes->bytecodeStrong);
        createdRecord->trampolineFeedbackMetadataStrong = std::move(trampolineRes->feedbackMetadataStrong);
        createdRecord->originalClosureWeakMap.Reset(mImpl->isolate, weakMapObj);

        std::lock_guard lock(mImpl->mutex);
        if (auto existing = mImpl->findRecordBySfiLocked(V8AbiLayout::unwrapLocal(targetSfiHandle))) {
            if (prePinnedLazy) {
                existing->targetWasAllowLazy = true;
            }
            record                  = std::move(existing);
            newlyCreated            = false;
            pinOwnershipTransferred = true;
        } else {
            record = std::move(createdRecord);
            if (hookId > 0) {
                const auto index = static_cast<std::size_t>(hookId);
                if (mImpl->recordsByHookId.size() <= index) {
                    mImpl->recordsByHookId.resize(index + 1);
                }
                mImpl->recordsByHookId[index] = record;
                mImpl->recordCount.fetch_add(1, std::memory_order_release);
            }
            newlyCreated            = true;
            pinOwnershipTransferred = true;
        }
    }

    auto entry      = std::make_shared<DetourEntry>();
    entry->id       = mImpl->nextDetourId.fetch_add(1, std::memory_order_acq_rel);
    entry->hookId   = record->hookId;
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
        std::lock_guard detoursLock(record->detoursMutex);
        record->detours.push_back(entry);
        std::ranges::stable_sort(record->detours,
                                 [](const auto& a, const auto& b) { return a->priority > b->priority; });
    }
    {
        std::lock_guard lock(mImpl->mutex);
        mImpl->detoursById.emplace(entry->id, entry);
    }

    mImpl->syncRecordDispatchState(context, record);

    if (spec.enabled && (!record->trampolineInstalled || newlyCreated)) {
        mImpl->applyRecordStateToTarget(context, record, true, knownClosure, deoptExisting);
    }

    return entry->id;
}

auto FunctionTrampolineManager::enableDetour(const v8::Local<v8::Context> context, const std::uint64_t detourId) const
        -> Expected<void> {
    if (!mImpl || !mImpl->initialized) {
        return Unexpected(MakeTrampolineError("FunctionTrampolineManager is not initialized"));
    }
    std::shared_ptr<DetourEntry>          entry;
    std::shared_ptr<HookedFunctionRecord> record;
    {
        std::lock_guard lock(mImpl->mutex);
        if (const auto it = mImpl->detoursById.find(detourId); it != mImpl->detoursById.end()) {
            entry = it->second;
            if (const auto index = static_cast<std::size_t>(entry->hookId);
                entry->hookId > 0 && index < mImpl->recordsByHookId.size()) {
                record = mImpl->recordsByHookId[index];
            }
        }
    }
    if (!entry || !record || entry->removed.load(std::memory_order_acquire)) {
        return Unexpected(MakeTrampolineError("Detour handle is invalid or removed", CommonErrorCode::InvalidArgument));
    }
    entry->enabled.store(true, std::memory_order_release);
    const v8::HandleScope scope(mImpl->isolate);
    const auto            ctx = mImpl->resolveContext(context);
    if (!ctx.IsEmpty()) {
        const v8::Context::Scope ctxScope(ctx);
        mImpl->syncRecordDispatchState(ctx, record);
    }
    if (!record->trampolineInstalled) {
        mImpl->applyRecordStateToTarget(ctx, record, true, {}, true);
    }
    return {};
}

auto FunctionTrampolineManager::disableDetour(const v8::Local<v8::Context> context, const std::uint64_t detourId) const
        -> Expected<void> {
    if (!mImpl || !mImpl->initialized) {
        return Unexpected(MakeTrampolineError("FunctionTrampolineManager is not initialized"));
    }
    std::shared_ptr<DetourEntry>          entry;
    std::shared_ptr<HookedFunctionRecord> record;
    {
        std::lock_guard lock(mImpl->mutex);
        if (const auto it = mImpl->detoursById.find(detourId); it != mImpl->detoursById.end()) {
            entry = it->second;
            if (const auto index = static_cast<std::size_t>(entry->hookId);
                entry->hookId > 0 && index < mImpl->recordsByHookId.size()) {
                record = mImpl->recordsByHookId[index];
            }
        }
    }
    if (!entry || !record || entry->removed.load(std::memory_order_acquire)) {
        return Unexpected(MakeTrampolineError("Detour handle is invalid or removed", CommonErrorCode::InvalidArgument));
    }
    entry->enabled.store(false, std::memory_order_release);
    {
        const v8::HandleScope scope(mImpl->isolate);
        if (const auto ctx = mImpl->resolveContext(context); !ctx.IsEmpty()) {
            const v8::Context::Scope ctxScope(ctx);
            mImpl->syncRecordDispatchState(ctx, record);
            if (record->trampolineInstalled && !Impl::hasAnyEnabledDetour(record)) {
                mImpl->applyRecordStateToTarget(ctx, record, false, {}, true);
            }
        }
    }
    return {};
}

auto FunctionTrampolineManager::removeDetour(const v8::Local<v8::Context> context, const std::uint64_t detourId)
        -> Expected<void> {
    if (!mImpl || !mImpl->initialized) {
        return {};
    }
    std::shared_ptr<DetourEntry>          entry;
    std::shared_ptr<HookedFunctionRecord> record;
    {
        std::lock_guard lock(mImpl->mutex);
        const auto      it = mImpl->detoursById.find(detourId);
        if (it == mImpl->detoursById.end()) {
            return {};
        }
        entry = std::move(it->second);
        mImpl->detoursById.erase(it);
        if (const auto index = static_cast<std::size_t>(entry->hookId);
            entry->hookId > 0 && index < mImpl->recordsByHookId.size()) {
            record = mImpl->recordsByHookId[index];
        }
    }
    if (!entry) {
        return {};
    }
    entry->enabled.store(false, std::memory_order_seq_cst);
    entry->removed.store(true, std::memory_order_seq_cst);

    if (record) {
        {
            std::lock_guard detoursLock(record->detoursMutex);
            std::erase_if(record->detours, [&](const auto& d) { return !d || d->id == detourId; });
        }
        {
            const v8::HandleScope scope(mImpl->isolate);
            if (const auto ctx = mImpl->resolveContext(context); !ctx.IsEmpty()) {
                const v8::Context::Scope ctxScope(ctx);
                mImpl->syncRecordDispatchState(ctx, record);
                if (record->trampolineInstalled && !Impl::hasAnyEnabledDetour(record)) {
                    mImpl->applyRecordStateToTarget(ctx, record, false, {}, true);
                }
            }
        }
    }
    if (const bool selfRemoving = IsDetourOnCurrentThread(detourId); !selfRemoving) {
        Impl::WaitQuiesce(entry->inFlight);
    }
    auto clearEntry = [&]() {
        entry->nativeDetour = nullptr;
        entry->jsDetour.Reset();
        entry->weakOwnerContext.Reset();
    };
    if (record) {
        std::lock_guard detoursLock(record->detoursMutex);
        clearEntry();
    } else {
        clearEntry();
    }
    return {};
}

auto FunctionTrampolineManager::removeDetoursBatch(const v8::Local<v8::Context>         context,
                                                   const std::span<const std::uint64_t> detourIds) -> Expected<void> {
    if (!mImpl || !mImpl->initialized || detourIds.empty()) {
        return {};
    }
    if (detourIds.size() == 1) {
        return removeDetour(context, detourIds[0]);
    }

    struct RemovedItem {
        std::shared_ptr<DetourEntry>          entry;
        std::shared_ptr<HookedFunctionRecord> record;
    };
    std::vector<RemovedItem>                           removed;
    std::vector<std::shared_ptr<HookedFunctionRecord>> affectedRecords;
    removed.reserve(detourIds.size());
    {
        std::lock_guard lock(mImpl->mutex);
        for (const auto detourId: detourIds) {
            const auto it = mImpl->detoursById.find(detourId);
            if (it == mImpl->detoursById.end()) {
                continue;
            }
            auto                                  entry = std::move(it->second);
            std::shared_ptr<HookedFunctionRecord> record;
            mImpl->detoursById.erase(it);
            if (entry) {
                if (const auto index = static_cast<std::size_t>(entry->hookId);
                    entry->hookId > 0 && index < mImpl->recordsByHookId.size()) {
                    record = mImpl->recordsByHookId[index];
                }
                if (record && std::ranges::find(affectedRecords, record) == affectedRecords.end()) {
                    affectedRecords.push_back(record);
                }
                removed.push_back(RemovedItem{std::move(entry), std::move(record)});
            }
        }
    }
    if (removed.empty()) {
        return {};
    }

    std::unordered_set<std::uint64_t> removedIdSet;
    removedIdSet.reserve(removed.size() * 2 + 1);
    for (const auto& item: removed) {
        item.entry->enabled.store(false, std::memory_order_seq_cst);
        item.entry->removed.store(true, std::memory_order_seq_cst);
        removedIdSet.insert(item.entry->id);
    }

    for (const auto& record: affectedRecords) {
        std::lock_guard detoursLock(record->detoursMutex);
        std::erase_if(record->detours, [&](const auto& d) { return !d || removedIdSet.contains(d->id); });
    }

    {
        const v8::HandleScope scope(mImpl->isolate);
        if (const auto ctx = mImpl->resolveContext(context); !ctx.IsEmpty()) {
            const v8::Context::Scope                           ctxScope(ctx);
            std::vector<std::shared_ptr<HookedFunctionRecord>> recordsToRestore;
            bool                                               anyMutatesFeedback = false;
            for (const auto& record: affectedRecords) {
                mImpl->syncRecordDispatchState(ctx, record);
                if (record->trampolineInstalled && !Impl::hasAnyEnabledDetour(record)) {
                    recordsToRestore.push_back(record);
                    if (!record->reusesOriginalFeedback) {
                        anyMutatesFeedback = true;
                    }
                }
            }
            if (!recordsToRestore.empty()) {
                if (mImpl->deoptimizer != nullptr) {
                    mImpl->deoptimizer->drainPendingBaselineInstall(mImpl->isolate, ctx);
                    std::vector<Addr> restoreSfis;
                    restoreSfis.reserve(recordsToRestore.size());
                    for (const auto& record: recordsToRestore) {
                        if (const Addr sfi = V8AbiLayout::unwrapLocal(record->targetSfiStrong.Get(mImpl->isolate));
                            V8AbiLayout::isHeapObject(sfi)) {
                            restoreSfis.push_back(sfi);
                        }
                    }
                    if (!restoreSfis.empty()) {
                        (void) mImpl->deoptimizer->deoptimizeForFunctions(
                                mImpl->isolate, ctx, restoreSfis, true, anyMutatesFeedback);
                    }
                }
                for (const auto& record: recordsToRestore) {
                    mImpl->applyRecordStateToTarget(ctx, record, false, {}, false);
                }
            }
        }
    }

    for (const auto& item: removed) {
        if (!IsDetourOnCurrentThread(item.entry->id)) {
            Impl::WaitQuiesce(item.entry->inFlight);
        }
        auto clearEntry = [&]() {
            item.entry->nativeDetour = nullptr;
            item.entry->jsDetour.Reset();
            item.entry->weakOwnerContext.Reset();
        };
        if (item.record) {
            std::lock_guard detoursLock(item.record->detoursMutex);
            clearEntry();
        } else {
            clearEntry();
        }
    }
    return {};
}

void FunctionTrampolineManager::removeAllForOwner(const v8::Local<v8::Context> context, const std::string_view owner) {
    if (!mImpl || !mImpl->initialized || owner.empty()) {
        return;
    }
    std::vector<std::uint64_t> ids;
    {
        std::lock_guard lock(mImpl->mutex);
        for (const auto& [id, entry]: mImpl->detoursById) {
            if (entry && entry->owner == owner) {
                ids.push_back(id);
            }
        }
    }
    if (!ids.empty()) {
        (void) removeDetoursBatch(context, ids);
    }
}

void FunctionTrampolineManager::removeAllForContext(const v8::Local<v8::Context> context) {
    if (!mImpl || !mImpl->initialized) {
        return;
    }
    std::vector<std::uint64_t>                         ids;
    std::vector<std::shared_ptr<HookedFunctionRecord>> allRecords;
    {
        std::lock_guard lock(mImpl->mutex);
        for (const auto& [id, entry]: mImpl->detoursById) {
            if (!entry || !entry->hasOwnerContext) {
                continue;
            }
            if (entry->weakOwnerContext.IsEmpty() || (!context.IsEmpty() && entry->weakOwnerContext == context)) {
                ids.push_back(id);
            }
        }
        std::erase_if(mImpl->protoCache, [&context](const Impl::ContextProtoCache& c) {
            return c.weakContext.IsEmpty() || (!context.IsEmpty() && c.weakContext == context);
        });
        allRecords = mImpl->recordsByHookId;
    }
    if (!ids.empty()) {
        (void) removeDetoursBatch(context, ids);
    }
    for (const auto& record: allRecords) {
        if (!record) {
            continue;
        }
        {
            std::lock_guard detoursLock(record->detoursMutex);
            std::erase_if(record->contextFactories, [&context](auto& cf) {
                if (cf.weakContext.IsEmpty() || (!context.IsEmpty() && cf.weakContext == context)) {
                    cf.weakContext.Reset();
                    cf.factoryFn.Reset();
                    cf.shadowSfiStrong.Reset();
                    return true;
                }
                return false;
            });
        }
        mImpl->reclaimUnusedRecord(context, record);
    }
}

void FunctionTrampolineManager::setPatchedBaseBytecode(const Addr                 targetSfi,
                                                       const v8::Local<v8::Value> bytecodeStrongRef,
                                                       const std::uint64_t        patchedTrustedDataRaw,
                                                       const Addr                 patchedFeedbackMetadata) const {
    if (!mImpl || !mImpl->initialized) {
        return;
    }
    std::shared_ptr<HookedFunctionRecord> record;
    {
        std::lock_guard lock(mImpl->mutex);
        record = mImpl->findRecordBySfiLocked(targetSfi);
    }
    if (!record) {
        return;
    }
    const v8::HandleScope scope(mImpl->isolate);
    record->patchedTrustedDataRaw = patchedTrustedDataRaw;
    if (!bytecodeStrongRef.IsEmpty()) {
        record->patchedBytecodeStrong.Reset(mImpl->isolate, bytecodeStrongRef);
    } else {
        record->patchedBytecodeStrong.Reset();
    }
    if (V8AbiLayout::isHeapObject(patchedFeedbackMetadata)) {
        record->patchedFeedbackMetadataStrong.Reset(mImpl->isolate,
                                                    V8AbiLayout::wrapAddress(mImpl->isolate, patchedFeedbackMetadata));
    } else {
        record->patchedFeedbackMetadataStrong.Reset();
    }

    if (const auto ctx = mImpl->resolveHelperContext({}); !ctx.IsEmpty() && !mImpl->weakMapCtor.IsEmpty()) {
        const v8::Context::Scope ctxScope(ctx);
        v8::Local<v8::Object>    freshWeakMap;
        if (mImpl->weakMapCtor.Get(mImpl->isolate)->NewInstance(ctx, 0, nullptr).ToLocal(&freshWeakMap)) {
            record->originalClosureWeakMap.Reset(mImpl->isolate, freshWeakMap);
            mImpl->syncRecordDispatchState(ctx, record);
        }
        if (mImpl->deoptimizer != nullptr) {
            std::vector<Addr> shadowSfis;
            {
                std::lock_guard detoursLock(record->detoursMutex);
                for (const auto& cf: record->contextFactories) {
                    if (!cf.shadowSfiStrong.IsEmpty()) {
                        if (const Addr s = V8AbiLayout::readGlobalRaw(cf.shadowSfiStrong);
                            V8AbiLayout::isHeapObject(s)) {
                            shadowSfis.push_back(s);
                        }
                    }
                }
            }
            if (!shadowSfis.empty()) {
                mImpl->deoptimizer->drainPendingBaselineInstall(mImpl->isolate, ctx);
                (void) mImpl->deoptimizer->deoptimizeForFunctions(mImpl->isolate, ctx, shadowSfis, false, false);
            }
        }
    }

    const auto baseData     = record->activeBaseTrustedDataRaw(mImpl->isolate, *mImpl->abi);
    const Addr baseBytecode = record->activeBaseBytecode(mImpl->isolate, *mImpl->abi);
    const Addr baseFeedback = record->activeBaseFeedbackMetadata(mImpl->isolate);
    {
        std::lock_guard detoursLock(record->detoursMutex);
        for (const auto& cf: record->contextFactories) {
            if (!cf.shadowSfiStrong.IsEmpty()) {
                if (const Addr shadowSfi = V8AbiLayout::readGlobalRaw(cf.shadowSfiStrong);
                    V8AbiLayout::isHeapObject(shadowSfi)) {
                    if (mImpl->abi->isValidBytecodeTrustedDataRaw(baseData)) {
                        mImpl->abi->writeSfiTrustedDataRaw(shadowSfi, baseData);
                    }
                    if (baseFeedback != 0 && mImpl->abi->sfiOuterScopeOrFeedbackMetadataOffset >= 0) {
                        mImpl->abi->writeSfiFeedbackMetadata(shadowSfi, baseFeedback);
                    }
                    (void) mImpl->abi->pinSfiAgainstBytecodeFlushing(shadowSfi);
                }
            }
        }
    }

    if (!record->trampolineInstalled && !record->targetSfiStrong.IsEmpty()) {
        if (const Addr sfi = V8AbiLayout::readGlobalRaw(record->targetSfiStrong); V8AbiLayout::isHeapObject(sfi)) {
            if (mImpl->abi->isValidBytecodeTrustedDataRaw(baseData)) {
                mImpl->abi->writeSfiTrustedDataRaw(sfi, baseData);
            }
            if (patchedTrustedDataRaw != 0) {
                if (mImpl->abi->pinSfiAgainstBytecodeFlushing(sfi)) {
                    record->targetWasAllowLazy = true;
                }
            } else {
                mImpl->abi->restoreSfiAllowLazyCompilation(sfi, record->targetWasAllowLazy);
                record->targetWasAllowLazy = false;
            }
            if (mImpl->deoptimizer != nullptr) {
                if (patchedTrustedDataRaw != 0) {
                    mImpl->deoptimizer->pinFunction(sfi,
                                                    mImpl->abi->sfiTrustedFunctionDataIsIndirect ? baseData : 0,
                                                    baseBytecode,
                                                    baseFeedback);
                } else {
                    mImpl->deoptimizer->unpinFunction(sfi);
                }
            }
        }
    }
    if (patchedTrustedDataRaw == 0 && bytecodeStrongRef.IsEmpty()) {
        mImpl->reclaimUnusedRecord({}, record);
    }
}

void FunctionTrampolineManager::clearPatchedBaseBytecode(const Addr targetSfi) const {
    setPatchedBaseBytecode(targetSfi, {}, 0, 0);
}

bool FunctionTrampolineManager::hasActiveTrampoline(const Addr targetSfi) const noexcept {
    if (!mImpl || !mImpl->initialized || mImpl->recordCount.load(std::memory_order_acquire) == 0) {
        return false;
    }
    std::lock_guard lock(mImpl->mutex);
    const auto      record = mImpl->findRecordBySfiLocked(targetSfi);
    return record && record->trampolineInstalled;
}

void FunctionTrampolineManager::copyOriginalBytecodeMap(std::vector<std::pair<Addr, Addr>>& out) const {
    if (!mImpl || !mImpl->initialized || mImpl->abi == nullptr ||
        mImpl->recordCount.load(std::memory_order_acquire) == 0) {
        return;
    }
    std::lock_guard lock(mImpl->mutex);
    for (const auto& record: mImpl->recordsByHookId) {
        if (!record) {
            continue;
        }
        const Addr sfi = V8AbiLayout::readGlobalRaw(record->targetSfiStrong);
        if (!V8AbiLayout::isHeapObject(sfi)) {
            continue;
        }
        const Addr bytecode = record->currentOriginalBytecode(mImpl->isolate, *mImpl->abi);
        if (V8AbiLayout::isHeapObject(bytecode)) {
            out.emplace_back(sfi, bytecode);
        }
    }
}

auto FunctionTrampolineManager::originalBytecodeOf(const Addr targetSfi) const noexcept -> Addr {
    if (!mImpl || !mImpl->initialized || mImpl->abi == nullptr) {
        return 0;
    }
    if (mImpl->recordCount.load(std::memory_order_acquire) != 0) {
        std::lock_guard lock(mImpl->mutex);
        if (const auto record = mImpl->findRecordBySfiLocked(targetSfi)) {
            const v8::HandleScope scope(mImpl->isolate);
            if (const Addr bytecode = record->currentOriginalBytecode(mImpl->isolate, *mImpl->abi); bytecode != 0) {
                return bytecode;
            }
        }
    }
    return mImpl->abi->readSfiBytecodeArray(targetSfi);
}

auto FunctionTrampolineManager::originalTrustedDataRawOf(const Addr targetSfi) const noexcept -> std::uint64_t {
    if (!mImpl || !mImpl->initialized || mImpl->abi == nullptr) {
        return 0;
    }
    if (mImpl->recordCount.load(std::memory_order_acquire) != 0) {
        std::lock_guard lock(mImpl->mutex);
        if (const auto record = mImpl->findRecordBySfiLocked(targetSfi)) {
            if (!record->originalBytecodeStrong.IsEmpty()) {
                if (const auto raw = mImpl->abi->resolveTrustedDataRawFromStrongRoot(
                            V8AbiLayout::readGlobalRaw(record->originalBytecodeStrong));
                    raw != 0) {
                    return raw;
                }
            }
            if (mImpl->abi->isValidBytecodeTrustedDataRaw(record->originalTrustedDataRaw)) {
                return record->originalTrustedDataRaw;
            }
            return 0;
        }
    }
    return mImpl->abi->readSfiBytecodeTrustedDataRaw(targetSfi);
}

auto FunctionTrampolineManager::originalFeedbackMetadataOf(const Addr targetSfi) const noexcept -> Addr {
    if (!mImpl || !mImpl->initialized || mImpl->abi == nullptr) {
        return 0;
    }
    if (mImpl->recordCount.load(std::memory_order_acquire) != 0) {
        std::lock_guard lock(mImpl->mutex);
        if (const auto record = mImpl->findRecordBySfiLocked(targetSfi)) {
            const v8::HandleScope scope(mImpl->isolate);
            return record->currentOriginalFeedbackMetadata(mImpl->isolate);
        }
    }
    return mImpl->abi->readSfiFeedbackMetadata(targetSfi);
}

auto FunctionTrampolineManager::activeHookedFunctionCount() const noexcept -> std::size_t {
    if (!mImpl || !mImpl->initialized) {
        return 0;
    }
    std::lock_guard lock(mImpl->mutex);
    std::size_t     count = 0;
    for (const auto& record: mImpl->recordsByHookId) {
        if (record && record->trampolineInstalled && Impl::hasAnyEnabledDetour(record)) {
            ++count;
        }
    }
    return count;
}

auto FunctionTrampolineManager::totalDetourCount() const noexcept -> std::size_t {
    if (!mImpl || !mImpl->initialized) {
        return 0;
    }
    std::lock_guard lock(mImpl->mutex);
    return mImpl->detoursById.size();
}

} // namespace CloverNT::Core::JsHook
