#include <CloverNT/Core/JsHook/BytecodeRewriter.hpp>
#include <CloverNT/Core/JsHook/ScriptCapture.hpp>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <format>
#include <limits>
#include <memory>
#include <mutex>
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

    [[nodiscard]] auto MakePatchError(std::string message, CommonErrorCode code = CommonErrorCode::OperationFailed)
            -> Error {
        return Error{
                .category = ErrorCategory::System,
                .code     = static_cast<std::int32_t>(code),
                .message  = std::move(message),
        };
    }

    [[nodiscard]] auto AllocateOldSpaceValue(v8::Isolate*               isolate,
                                             const v8::Local<v8::Value> value,
                                             const bool alreadyOldSpace = false) -> v8::Global<v8::Value> {
        v8::Global<v8::Value> handle(isolate, value);
        if (!alreadyOldSpace && isolate != nullptr && V8AbiLayout::isHeapObject(V8AbiLayout::unwrapLocal(value))) {
            isolate->LowMemoryNotification();
        }
        return handle;
    }

    thread_local std::vector<std::int32_t> tActiveSiteIds;

    struct ActiveSiteScope {
        explicit ActiveSiteScope(const std::int32_t id) {
            tActiveSiteIds.push_back(id);
        }
        ~ActiveSiteScope() {
            if (!tActiveSiteIds.empty()) {
                tActiveSiteIds.pop_back();
            }
        }
    };

    [[nodiscard]] bool IsSiteOnCurrentThread(const std::int32_t id) noexcept {
        return std::ranges::find(tActiveSiteIds, id) != tActiveSiteIds.end();
    }

    void WaitQuiesceSite(const std::atomic<std::uint32_t>& counter) noexcept {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(50);
        while (counter.load(std::memory_order_acquire) > 0 && std::chrono::steady_clock::now() < deadline) {
            std::this_thread::yield();
        }
    }

    struct CarrierAllocation {
        v8::Global<v8::Function> carrierFn;
        v8::Global<v8::Value>    bytecodeStrong;
        v8::Global<v8::Value>    constPoolStrong;
        std::uint64_t            trustedDataRaw{0};
        std::int32_t             allocatedBcLen{0};
        std::int32_t             allocatedCpLen{0};
        std::int32_t             allocatedHtLen{0};

        [[nodiscard]] auto liveBytecode(v8::Isolate* isolate, const V8AbiLayout& abi) const noexcept -> Addr {
            if (abi.sfiTrustedFunctionDataIsIndirect) {
                if (carrierFn.IsEmpty()) {
                    return 0;
                }
                const Addr fnAddr = V8AbiLayout::unwrapLocal(carrierFn.Get(isolate));
                return abi.readSfiBytecodeArray(abi.readJsFunctionSfi(fnAddr));
            }
            return bytecodeStrong.IsEmpty() ? 0 : V8AbiLayout::unwrapLocal(bytecodeStrong.Get(isolate));
        }
    };

    [[nodiscard]] auto CreateOriginalBytecodeAnchor(v8::Isolate*           isolate,
                                                    v8::Local<v8::Context> context,
                                                    const V8AbiLayout&     abi,
                                                    const std::uint16_t    formalParams,
                                                    const std::uint64_t    originalTrustedDataRaw)
            -> Expected<v8::Global<v8::Function>> {
        static std::atomic<std::uint64_t> sAnchorSeq{1};
        const auto                        seq = sAnchorSeq.fetch_add(1, std::memory_order_relaxed);
        std::string                       src = std::format("(function __cl_keep_{}(", seq);
        for (std::uint16_t i = 0; i < formalParams; ++i) {
            if (i > 0)
                src += ',';
            src += 'p';
            src += std::to_string(i);
        }
        src += "){})";
        v8::Local<v8::Value> val;
        if (!EvalEagerScript(isolate, context, src).ToLocal(&val) || !val->IsFunction()) {
            return Unexpected(
                    MakePatchError("BytecodeRewriter: failed to synthesize sandbox original anchor function"));
        }
        const auto fn     = val.As<v8::Function>();
        const Addr fnAddr = V8AbiLayout::unwrapLocal(fn);
        const Addr sfi    = abi.readJsFunctionSfi(fnAddr);
        if (!V8AbiLayout::isHeapObject(sfi)) {
            return Unexpected(MakePatchError("BytecodeRewriter: sandbox original anchor has invalid SFI"));
        }
        abi.writeSfiTrustedDataRaw(sfi, originalTrustedDataRaw);
        return v8::Global<v8::Function>(isolate, fn);
    }

    [[nodiscard]] auto AllocateCarrierBytecode(v8::Isolate*           isolate,
                                               v8::Local<v8::Context> context,
                                               const V8AbiLayout&     abi,
                                               const std::uint16_t    formalParams,
                                               const std::int32_t     minBcLen,
                                               const std::int32_t     minCpLen,
                                               const std::int32_t     minHtBytes) -> Expected<CarrierAllocation> {
        static std::atomic<std::uint64_t> sCarrierSeq{1};
        const auto                        seq = sCarrierSeq.fetch_add(1, std::memory_order_relaxed);
        std::string                       src = std::format("(function __cl_car_{}(", seq);
        for (std::uint16_t i = 0; i < formalParams; ++i) {
            if (i > 0)
                src += ',';
            src += 'p';
            src += std::to_string(i);
        }
        src += "){ let _s = 0;";

        const std::int32_t targetConstCount = std::max<std::int32_t>(minCpLen + 2, (minBcLen / 9) + 4);
        for (std::int32_t k = 0; k < targetConstCount; ++k) {
            src += std::format("if(_s==={})_s=\"__cl_cp_{}_{}__\";", k + 1, seq, k);
        }
        if (minHtBytes > 0) {
            const std::int32_t tryBlocks = std::max<std::int32_t>(1, (minHtBytes + 15) / 16);
            for (std::int32_t t = 0; t < tryBlocks; ++t) {
                src += std::format("try{{_s+={};}}catch(_e){{_s={};}}", t + 1, t);
            }
        }
        src += "return _s; })";

        v8::Local<v8::Value> val;
        if (!EvalEagerScript(isolate, context, src).ToLocal(&val) || !val->IsFunction()) {
            return Unexpected(MakePatchError("BytecodeRewriter: failed to synthesize carrier BytecodeArray"));
        }
        const auto fn  = val.As<v8::Function>();
        const Addr sfi = abi.readJsFunctionSfi(V8AbiLayout::unwrapLocal(fn));
        const Addr bc  = abi.readSfiBytecodeArray(sfi);
        if (bc == 0) {
            return Unexpected(MakePatchError("BytecodeRewriter: carrier function has no BytecodeArray"));
        }

        const std::int32_t bcLen = abi.readBytecodeLength(bc);
        const Addr         cp    = abi.readBytecodeConstantPool(bc);
        const std::int32_t cpLen = cp != 0 ? abi.readConstantPoolLength(cp) : 0;
        const Addr         ht    = abi.readBytecodeHandlerTable(bc);
        const std::int32_t htLen = ht != 0 ? abi.readHandlerTableLength(ht) : 0;

        if (bcLen < minBcLen || cpLen < minCpLen || htLen < minHtBytes) {
            return Unexpected(MakePatchError(
                    std::format("BytecodeRewriter: carrier allocation too small (bc={}/{}, cp={}/{}, ht={}/{})",
                                bcLen,
                                minBcLen,
                                cpLen,
                                minCpLen,
                                htLen,
                                minHtBytes)));
        }

        CarrierAllocation out{};
        out.carrierFn.Reset(isolate, fn);

        if (!abi.sfiTrustedFunctionDataIsIndirect) {
            out.bytecodeStrong.Reset(isolate, V8AbiLayout::wrapAddress(isolate, bc));
            if (cp != 0 && !abi.bytecodeConstantPoolUsesTrustedCage) {
                out.constPoolStrong.Reset(isolate, V8AbiLayout::wrapAddress(isolate, cp));
            }
        }
        out.trustedDataRaw = abi.readSfiTrustedDataRaw(sfi);
        out.allocatedBcLen = bcLen;
        out.allocatedCpLen = cpLen;
        out.allocatedHtLen = htLen;
        return out;
    }

    struct SymbolicInstruction {
        std::int32_t                labelId{-1};
        std::uint32_t               origOffset{0};
        SemanticOpcode              semantic{SemanticOpcode::Unknown};
        std::uint8_t                rawOpcode{0};
        OperandScale                scale{OperandScale::Single};
        std::uint8_t                operandCount{0};
        std::array<OperandKind, 5>  operandKinds{};
        std::array<std::int64_t, 5> operands{};
        std::vector<std::uint8_t>   verbatimBytes;
        std::int32_t                jumpTargetLabel{-1};
        bool                        isBackwardJump{false};

        std::uint32_t newOffset{0};
        std::uint32_t encodedLength{0};
    };

    struct SymbolicHandlerEntry {
        std::int32_t startLabel{-1};
        std::int32_t endLabel{-1};
        std::int32_t handlerLabel{-1};
        std::uint8_t handlerShift{3};
        std::int32_t handlerLowBits{0};
        std::int32_t dataField{0};
    };
    constexpr std::int32_t kEndOfStreamLabel = -999;

    struct SymbolicSwitchTable {
        std::int32_t              switchInsnLabel{-1};
        std::int32_t              cpStartIndex{0};
        std::vector<std::int32_t> targetLabels;
    };

    [[nodiscard]] bool IsDirectRelativeJump(const SemanticOpcode sem) noexcept {
        switch (sem) {
        case SemanticOpcode::Jump:
        case SemanticOpcode::JumpLoop:
        case SemanticOpcode::JumpIfTrue:
        case SemanticOpcode::JumpIfFalse:
        case SemanticOpcode::JumpIfToBooleanTrue:
        case SemanticOpcode::JumpIfToBooleanFalse:
        case SemanticOpcode::JumpIfNull:
        case SemanticOpcode::JumpIfNotNull:
        case SemanticOpcode::JumpIfUndefined:
        case SemanticOpcode::JumpIfNotUndefined:
        case SemanticOpcode::JumpIfUndefinedOrNull:
        case SemanticOpcode::JumpIfJSReceiver:
            return true;
        default:
            return false;
        }
    }

    [[nodiscard]] auto EncodedLengthFor(const IgnitionTable& table, const SymbolicInstruction& insn) -> std::uint32_t {
        if (insn.semantic == SemanticOpcode::Unknown) {
            return static_cast<std::uint32_t>(insn.verbatimBytes.size());
        }
        const auto op = table.opcodeByte(insn.semantic);
        if (!op) {
            return static_cast<std::uint32_t>(insn.verbatimBytes.size());
        }
        const auto& desc     = table.describe(*op);
        const int   scaleIdx = insn.scale == OperandScale::Single ? 0 : (insn.scale == OperandScale::Double ? 1 : 2);
        const std::uint32_t prefix = insn.scale == OperandScale::Single ? 0u : 1u;
        return prefix + static_cast<std::uint32_t>(desc.sizeByScale[scaleIdx]);
    }

    [[nodiscard]] auto MakeSymbolicInstruction(const IgnitionTable&                table,
                                               const SemanticOpcode                sem,
                                               std::initializer_list<std::int64_t> ops,
                                               const std::int32_t labelId = -1) -> SymbolicInstruction {
        SymbolicInstruction s{};
        s.labelId  = labelId;
        s.semantic = sem;
        if (const auto op = table.opcodeByte(sem)) {
            s.rawOpcode    = *op;
            const auto& d  = table.describe(*op);
            s.operandCount = d.operandCount;
            s.operandKinds = d.operandKinds;
        }
        std::uint8_t i = 0;
        for (const auto v: ops) {
            if (i < 5) {
                s.operands[i++] = v;
            }
        }
        if (const auto sc = table.minScaleFor(sem, s.operands.data(), s.operandCount)) {
            s.scale = *sc;
        }
        return s;
    }

    struct ResolvedCallInfo {
        bool                      valid{false};
        bool                      hasReceiver{false};
        std::int64_t              calleeReg{0};
        std::int64_t              receiverReg{0};
        std::vector<std::int64_t> argRegs;
        std::int64_t              feedbackSlot{0};
    };

    [[nodiscard]] auto ExtractCallInfo(const SymbolicInstruction& insn) -> ResolvedCallInfo {
        ResolvedCallInfo info{};
        switch (insn.semantic) {
        case SemanticOpcode::CallProperty0:
            info.valid        = true;
            info.hasReceiver  = true;
            info.calleeReg    = insn.operands[0];
            info.receiverReg  = insn.operands[1];
            info.feedbackSlot = insn.operands[2];
            break;
        case SemanticOpcode::CallProperty1:
            info.valid        = true;
            info.hasReceiver  = true;
            info.calleeReg    = insn.operands[0];
            info.receiverReg  = insn.operands[1];
            info.argRegs      = {insn.operands[2]};
            info.feedbackSlot = insn.operands[3];
            break;
        case SemanticOpcode::CallProperty2:
            info.valid        = true;
            info.hasReceiver  = true;
            info.calleeReg    = insn.operands[0];
            info.receiverReg  = insn.operands[1];
            info.argRegs      = {insn.operands[2], insn.operands[3]};
            info.feedbackSlot = insn.operands[4];
            break;
        case SemanticOpcode::CallProperty: {
            info.valid       = true;
            info.hasReceiver = true;
            info.calleeReg   = insn.operands[0];
            info.receiverReg = insn.operands[1];
            const auto count = insn.operands[2];
            for (std::int64_t i = 1; i < count; ++i) {
                info.argRegs.push_back(info.receiverReg - i);
            }
            info.feedbackSlot = insn.operands[3];
            break;
        }
        case SemanticOpcode::CallUndefinedReceiver0:
            info.valid        = true;
            info.hasReceiver  = false;
            info.calleeReg    = insn.operands[0];
            info.feedbackSlot = insn.operands[1];
            break;
        case SemanticOpcode::CallUndefinedReceiver1:
            info.valid        = true;
            info.hasReceiver  = false;
            info.calleeReg    = insn.operands[0];
            info.argRegs      = {insn.operands[1]};
            info.feedbackSlot = insn.operands[2];
            break;
        case SemanticOpcode::CallUndefinedReceiver2:
            info.valid        = true;
            info.hasReceiver  = false;
            info.calleeReg    = insn.operands[0];
            info.argRegs      = {insn.operands[1], insn.operands[2]};
            info.feedbackSlot = insn.operands[3];
            break;
        case SemanticOpcode::CallUndefinedReceiver: {
            info.valid       = true;
            info.hasReceiver = false;
            info.calleeReg   = insn.operands[0];
            const auto first = insn.operands[1];
            const auto count = insn.operands[2];
            for (std::int64_t i = 0; i < count; ++i) {
                info.argRegs.push_back(first - i);
            }
            info.feedbackSlot = insn.operands[3];
            break;
        }
        default:
            break;
        }
        return info;
    }

} // namespace

auto CallSiteContext::callOriginal() const -> v8::MaybeLocal<v8::Value> {
    return callOriginalWith(receiver, args);
}

auto CallSiteContext::callOriginal(const std::vector<v8::Local<v8::Value>>& customArgs) const
        -> v8::MaybeLocal<v8::Value> {
    return callOriginalWith(receiver, customArgs);
}

auto CallSiteContext::callOriginalWith(const v8::Local<v8::Value>               customReceiver,
                                       const std::vector<v8::Local<v8::Value>>& customArgs) const
        -> v8::MaybeLocal<v8::Value> {
    if (origCallee.IsEmpty() || context.IsEmpty()) {
        return {};
    }
    if (customArgs.empty()) {
        return origCallee->Call(context, customReceiver, 0, nullptr);
    }
    std::vector<v8::Local<v8::Value>> mutableArgs = customArgs;
    return origCallee->Call(context, customReceiver, static_cast<int>(mutableArgs.size()), mutableArgs.data());
}

auto BytecodeVerifier::verify(const IgnitionTable&             table,
                              const std::uint8_t*              bytes,
                              const std::uint32_t              length,
                              const std::int32_t               constantPoolLen,
                              const std::int32_t               frameSizeBytes,
                              const std::int32_t               paramCount,
                              const std::vector<std::int32_t>& handlerTableEntries) -> VerificationResult {
    VerificationResult res{};
    if (!table.isValid() || bytes == nullptr || length == 0) {
        res.error = "BytecodeVerifier: empty bytecode or uncalibrated IgnitionTable";
        return res;
    }

    auto decoded = table.decodeAll(bytes, length);
    if (!decoded) {
        res.error = "BytecodeVerifier: decodeAll failed: " + decoded.error().message;
        return res;
    }
    if (decoded->empty()) {
        res.error = "BytecodeVerifier: decoded stream is empty";
        return res;
    }

    std::unordered_set<std::uint32_t> boundaries;
    boundaries.reserve(decoded->size());
    for (const auto& insn: *decoded) {
        boundaries.insert(insn.offset);
    }

    const std::int32_t frameRegs = frameSizeBytes / static_cast<std::int32_t>(sizeof(void*));
    const std::int32_t minLocal  = table.localRegister(std::max<std::int32_t>(0, frameRegs - 1));
    const std::int32_t maxParam  = table.receiverRegister() + std::max<std::int32_t>(1, paramCount) - 1;

    for (const auto& insn: *decoded) {

        if (IsDirectRelativeJump(insn.semantic)) {
            std::uint32_t target = 0;
            if (insn.semantic == SemanticOpcode::JumpLoop) {
                if (insn.operands[0] < 0 || static_cast<std::uint64_t>(insn.operands[0]) > insn.offset) {
                    res.error = std::format("BytecodeVerifier: JumpLoop underflow at offset {}", insn.offset);
                    return res;
                }
                target = insn.offset - static_cast<std::uint32_t>(insn.operands[0]);
            } else {
                if (insn.operands[0] < 0 ||
                    static_cast<std::uint64_t>(insn.offset) + static_cast<std::uint64_t>(insn.operands[0]) >= length) {
                    res.error = std::format("BytecodeVerifier: forward jump out of bounds at offset {} (+{})",
                                            insn.offset,
                                            insn.operands[0]);
                    return res;
                }
                target = insn.offset + static_cast<std::uint32_t>(insn.operands[0]);
            }
            if (!boundaries.contains(target)) {
                res.error = std::format(
                        "BytecodeVerifier: jump at offset {} targets non-boundary offset {}", insn.offset, target);
                return res;
            }
        }

        if (insn.semantic == SemanticOpcode::LdaConstant || insn.semantic == SemanticOpcode::LdaGlobal ||
            insn.semantic == SemanticOpcode::StaGlobal || insn.semantic == SemanticOpcode::CreateClosure ||
            insn.semantic == SemanticOpcode::CreateObjectLiteral ||
            insn.semantic == SemanticOpcode::CreateArrayLiteral ||
            insn.semantic == SemanticOpcode::CreateRegExpLiteral) {
            if (insn.operands[0] < 0 || insn.operands[0] >= constantPoolLen) {
                res.error = std::format("BytecodeVerifier: constant pool index {} out of bounds [0,{}) at offset {}",
                                        insn.operands[0],
                                        constantPoolLen,
                                        insn.offset);
                return res;
            }
        }
        if (insn.semantic == SemanticOpcode::GetNamedProperty || insn.semantic == SemanticOpcode::SetNamedProperty ||
            insn.semantic == SemanticOpcode::DefineNamedOwnProperty) {
            if (insn.operands[1] < 0 || insn.operands[1] >= constantPoolLen) {
                res.error = std::format("BytecodeVerifier: property name CP index {} out of bounds [0,{}) at offset {}",
                                        insn.operands[1],
                                        constantPoolLen,
                                        insn.offset);
                return res;
            }
        }

        if (insn.semantic != SemanticOpcode::Unknown && frameRegs > 0) {
            for (std::uint8_t oi = 0; oi < insn.operandCount; ++oi) {
                if (const auto k = insn.operandKinds[oi];
                    k == OperandKind::Reg || k == OperandKind::RegOut || k == OperandKind::RegInOut) {
                    if (const auto r = insn.operands[oi]; r < minLocal || r > maxParam) {
                        res.error = std::format("BytecodeVerifier: register {} out of frame [{}, {}] at offset {}",
                                                r,
                                                minLocal,
                                                maxParam,
                                                insn.offset);
                        return res;
                    }
                }
            }
        }
    }

    if (const auto& last = decoded->back();
        !last.isTerminator() && last.semantic != SemanticOpcode::Jump && last.semantic != SemanticOpcode::JumpLoop) {
        res.error = std::format("BytecodeVerifier: bytecode does not end with terminator (ends with {})",
                                IgnitionTable::semanticName(last.semantic));
        return res;
    }

    for (std::size_t i = 0; i + 3 < handlerTableEntries.size(); i += 4) {
        const auto start = static_cast<std::uint32_t>(handlerTableEntries[i]);
        const auto end   = static_cast<std::uint32_t>(handlerTableEntries[i + 1]);
        const auto rawH  = static_cast<std::uint32_t>(handlerTableEntries[i + 2]);
        const bool hOk   = boundaries.contains(rawH >> 4) || boundaries.contains(rawH >> 3) ||
                           boundaries.contains(rawH >> 2) || boundaries.contains(rawH);
        if (start >= end || end > length || !hOk) {
            res.error = std::format("BytecodeVerifier: invalid handler entry [{}, {}) -> raw=0x{:x}", start, end, rawH);
            return res;
        }
    }

    res.valid            = true;
    res.instructionCount = decoded->size();
    return res;
}

namespace {
    struct StoredPatchOp {
        PatchOpKind                kind{PatchOpKind::ReplaceStringConstant};
        std::optional<std::size_t> opIndex;
        std::vector<IrPatternStep> pattern;
        std::size_t                occurrence{0};
        std::string                matchStr;
        std::string                replaceStr;
        double                     matchNum{0.0};
        double                     replaceNum{0.0};
        bool                       boolParam{false};
        std::int32_t               siteId{0};
        std::mutex                 cbMutex;
        std::atomic<bool>          removed{false};
        std::atomic<std::uint32_t> inFlight{0};
        CallSiteDetourFn           callDetour;
        v8::Global<v8::Function>   jsCallDetour;
        ProbeCallbackFn            probeCallback;
        v8::Global<v8::Function>   jsProbeCallback;
    };

    struct PatchRecord {
        std::uint64_t                               id{0};
        std::string                                 owner;
        std::atomic<bool>                           enabled{true};
        std::atomic<bool>                           removed{false};
        v8::Global<v8::Value>                       targetSfiStrong;
        std::vector<std::shared_ptr<StoredPatchOp>> ops;
    };

    struct PatchedFunctionState {
        v8::Global<v8::Value>                     targetSfiStrong;
        v8::Global<v8::Value>                     origBytecodeStrong;
        v8::Global<v8::Function>                  origAnchorFn;
        v8::Global<v8::Value>                     origFeedbackMetadataStrong;
        std::uint64_t                             origTrustedDataRaw{0};
        std::optional<CarrierAllocation>          activeCarrier;
        std::vector<v8::Global<v8::Value>>        pinnedConstants;
        std::vector<std::shared_ptr<PatchRecord>> patches;

        [[nodiscard]] auto liveOrigBytecode(v8::Isolate* isolate, const V8AbiLayout& abi) const noexcept -> Addr {
            if (abi.sfiTrustedFunctionDataIsIndirect) {
                if (!origAnchorFn.IsEmpty()) {
                    const Addr fnAddr = V8AbiLayout::unwrapLocal(origAnchorFn.Get(isolate));
                    if (const Addr bc = abi.readSfiBytecodeArray(abi.readJsFunctionSfi(fnAddr)); bc != 0) {
                        return bc;
                    }
                }
                return abi.resolveTrustedPointerHandle(static_cast<std::uint32_t>(origTrustedDataRaw));
            }
            return origBytecodeStrong.IsEmpty() ? 0 : V8AbiLayout::unwrapLocal(origBytecodeStrong.Get(isolate));
        }
    };

    struct JsCallSiteOrigState {
        std::shared_ptr<std::atomic<bool>> alive;
        v8::Global<v8::Context>            savedContext;
        v8::Global<v8::Function>           origCallee;
        v8::Global<v8::Value>              defaultReceiver;
        v8::Global<v8::External>           weakExt;
    };
} // namespace


struct BytecodeRewriter::Impl {
    v8::Isolate*                       isolate{nullptr};
    const V8AbiLayout*                 abi{nullptr};
    const IgnitionTable*               table{nullptr};
    V8Deoptimizer*                     deoptimizer{nullptr};
    FunctionTrampolineManager*         trampolineManager{nullptr};
    bool                               initialized{false};
    std::shared_ptr<std::atomic<bool>> aliveFlag{std::make_shared<std::atomic<bool>>(false)};

    v8::Global<v8::Function> callSiteDispatchFn;
    v8::Global<v8::Function> probeDispatchFn;

    mutable std::mutex                                               mutex;
    std::atomic<std::uint64_t>                                       nextPatchId{1};
    std::atomic<std::int32_t>                                        nextSiteId{1};
    std::atomic<std::size_t>                                         stateCount{0};
    std::vector<std::shared_ptr<PatchedFunctionState>>               functionStates;
    std::unordered_map<std::uint64_t, std::shared_ptr<PatchRecord>>  byPatchId;
    std::unordered_map<std::int32_t, std::shared_ptr<StoredPatchOp>> bySiteId;

    static void JsCallSiteOrigCallback(const v8::FunctionCallbackInfo<v8::Value>& info) {
        auto* isolate = info.GetIsolate();
        if (info.Data().IsEmpty() || !info.Data()->IsExternal()) {
            return;
        }
        auto* st = static_cast<JsCallSiteOrigState*>(info.Data().As<v8::External>()->Value());
        if (st == nullptr || !st->alive || !st->alive->load(std::memory_order_acquire) || st->origCallee.IsEmpty()) {
            return;
        }
        auto context = isolate->GetCurrentContext();
        if (context.IsEmpty() && !st->savedContext.IsEmpty()) {
            context = st->savedContext.Get(isolate);
        }
        if (context.IsEmpty()) {
            return;
        }
        std::vector<v8::Local<v8::Value>> callArgs;
        callArgs.reserve(static_cast<std::size_t>(info.Length()));
        for (int i = 0; i < info.Length(); ++i) {
            callArgs.push_back(info[i]);
        }
        v8::Local<v8::Value> recv = st->defaultReceiver.IsEmpty() ? v8::Local<v8::Value>(v8::Undefined(isolate))
                                                                  : st->defaultReceiver.Get(isolate);
        if (!info.This().IsEmpty() && !info.This()->IsUndefined() && !info.This()->StrictEquals(context->Global())) {
            recv = info.This();
        }
        v8::Local<v8::Value> ret;
        if (st->origCallee.Get(isolate)
                    ->Call(context,
                           recv,
                           static_cast<int>(callArgs.size()),
                           callArgs.empty() ? nullptr : callArgs.data())
                    .ToLocal(&ret)) {
            info.GetReturnValue().Set(ret);
        }
    }

    static void CallSiteDispatchCallback(const v8::FunctionCallbackInfo<v8::Value>& info) {
        auto* isolate = info.GetIsolate();
        if (info.Data().IsEmpty() || !info.Data()->IsExternal() || info.Length() < 3) {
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

        const std::int32_t siteId    = info[0]->IsInt32() ? info[0].As<v8::Int32>()->Value() : 0;
        const auto         calleeVal = info[1];
        const auto         receiver  = info[2];

        std::vector<v8::Local<v8::Value>> callArgs;
        for (int i = 3; i < info.Length(); ++i) {
            callArgs.push_back(info[i]);
        }

        std::shared_ptr<StoredPatchOp> op;
        {
            std::lock_guard lock(self->mutex);
            if (const auto it = self->bySiteId.find(siteId); it != self->bySiteId.end()) {
                op = it->second;
            }
        }

        if (!calleeVal->IsFunction()) {
            isolate->ThrowException(v8::Exception::TypeError(v8::String::NewFromUtf8Literal(
                    isolate, "CloverJsHook: detoured call-site target is not a function")));
            return;
        }
        const auto origCallee = calleeVal.As<v8::Function>();

        if (!op || op->removed.load(std::memory_order_acquire)) {
            v8::Local<v8::Value> ret;
            if (origCallee
                        ->Call(context,
                               receiver,
                               static_cast<int>(callArgs.size()),
                               callArgs.empty() ? nullptr : callArgs.data())
                        .ToLocal(&ret)) {
                info.GetReturnValue().Set(ret);
            }
            return;
        }

        op->inFlight.fetch_add(1, std::memory_order_acq_rel);
        struct OpGuard {
            std::atomic<std::uint32_t>* cnt;
            ~OpGuard() {
                cnt->fetch_sub(1, std::memory_order_release);
            }
        } opGuard{&op->inFlight};
        ActiveSiteScope siteScope(siteId);

        CallSiteDetourFn        callCopy;
        v8::Local<v8::Function> jsCopy;
        {
            std::lock_guard cbLock(op->cbMutex);
            if (!op->removed.load(std::memory_order_acquire)) {
                callCopy = op->callDetour;
                if (!op->jsCallDetour.IsEmpty()) {
                    jsCopy = op->jsCallDetour.Get(isolate);
                }
            }
        }

        if (callCopy) {
            CallSiteContext ctx{};
            ctx.isolate    = isolate;
            ctx.context    = context;
            ctx.origCallee = origCallee;
            ctx.receiver   = receiver;
            ctx.args       = std::move(callArgs);
            v8::Local<v8::Value> ret;
            if (callCopy(ctx).ToLocal(&ret)) {
                info.GetReturnValue().Set(ret);
            }
            return;
        }

        if (!jsCopy.IsEmpty()) {
            auto* origSt  = new JsCallSiteOrigState{};
            origSt->alive = self->aliveFlag;
            origSt->savedContext.Reset(isolate, context);
            origSt->origCallee.Reset(isolate, origCallee);
            origSt->defaultReceiver.Reset(isolate, receiver);
            const auto ext = v8::External::New(isolate, origSt);
            origSt->weakExt.Reset(isolate, ext);
            origSt->weakExt.SetWeak(
                    origSt,
                    [](const v8::WeakCallbackInfo<JsCallSiteOrigState>& wi) {
                        auto* st = wi.GetParameter();
                        st->weakExt.Reset();
                        delete st;
                    },
                    v8::WeakCallbackType::kParameter);
            v8::Local<v8::Function> origFn;
            if (!v8::Function::New(context, &JsCallSiteOrigCallback, ext, 0, v8::ConstructorBehavior::kThrow)
                         .ToLocal(&origFn)) {
                return;
            }
            std::vector<v8::Local<v8::Value>> jsArgs;
            jsArgs.reserve(callArgs.size() + 1);
            jsArgs.push_back(origFn);
            for (const auto& a: callArgs) {
                jsArgs.push_back(a);
            }
            v8::Local<v8::Value> ret;
            if (jsCopy->Call(context, receiver, static_cast<int>(jsArgs.size()), jsArgs.data()).ToLocal(&ret)) {
                info.GetReturnValue().Set(ret);
            }
            return;
        }

        v8::Local<v8::Value> ret;
        if (origCallee
                    ->Call(context,
                           receiver,
                           static_cast<int>(callArgs.size()),
                           callArgs.empty() ? nullptr : callArgs.data())
                    .ToLocal(&ret)) {
            info.GetReturnValue().Set(ret);
        }
    }

    static void ProbeDispatchCallback(const v8::FunctionCallbackInfo<v8::Value>& info) {
        auto* isolate = info.GetIsolate();
        if (info.Length() >= 2) {
            info.GetReturnValue().Set(info[1]);
        }
        if (info.Data().IsEmpty() || !info.Data()->IsExternal() || info.Length() < 2) {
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
        const std::int32_t             siteId = info[0]->IsInt32() ? info[0].As<v8::Int32>()->Value() : 0;
        std::shared_ptr<StoredPatchOp> op;
        {
            std::lock_guard lock(self->mutex);
            if (const auto it = self->bySiteId.find(siteId); it != self->bySiteId.end()) {
                op = it->second;
            }
        }
        if (!op || op->removed.load(std::memory_order_acquire)) {
            return;
        }
        op->inFlight.fetch_add(1, std::memory_order_acq_rel);
        struct OpGuard {
            std::atomic<std::uint32_t>* cnt;
            ~OpGuard() {
                cnt->fetch_sub(1, std::memory_order_release);
            }
        } opGuard{&op->inFlight};
        ActiveSiteScope siteScope(siteId);

        ProbeCallbackFn         probeCopy;
        v8::Local<v8::Function> jsCopy;
        {
            std::lock_guard cbLock(op->cbMutex);
            if (!op->removed.load(std::memory_order_acquire)) {
                probeCopy = op->probeCallback;
                if (!op->jsProbeCallback.IsEmpty()) {
                    jsCopy = op->jsProbeCallback.Get(isolate);
                }
            }
        }
        if (probeCopy) {
            probeCopy(isolate, context, info[1]);
        } else if (!jsCopy.IsEmpty()) {
            v8::Local<v8::Value> arg = info[1];
            (void) jsCopy->Call(context, v8::Undefined(isolate), 1, &arg);
        }
    }

    [[nodiscard]] auto findStateBySfiLocked(const Addr sfi) const -> std::shared_ptr<PatchedFunctionState> {
        const v8::HandleScope scope(isolate);
        for (const auto& st: functionStates) {
            if (st && !st->targetSfiStrong.IsEmpty() &&
                V8AbiLayout::unwrapLocal(st->targetSfiStrong.Get(isolate)) == sfi) {
                return st;
            }
        }
        return nullptr;
    }

    [[nodiscard]] auto recomposeAndCommit(v8::Local<v8::Context>                       context,
                                          const std::shared_ptr<PatchedFunctionState>& state,
                                          const v8::Local<v8::Function>                knownClosure,
                                          const bool deoptExisting) const -> Expected<void> {
        const v8::HandleScope    scope(isolate);
        const v8::Context::Scope ctxScope(context);

        const Addr targetSfi = V8AbiLayout::unwrapLocal(state->targetSfiStrong.Get(isolate));
        const Addr origBc    = state->liveOrigBytecode(isolate, *abi);
        if (!V8AbiLayout::isHeapObject(targetSfi) || !V8AbiLayout::isHeapObject(origBc)) {
            return Unexpected(MakePatchError("BytecodeRewriter: invalid SFI or original BytecodeArray"));
        }

        std::vector<std::shared_ptr<StoredPatchOp>> activeOps;
        for (const auto& rec: state->patches) {
            if (rec && !rec->removed.load(std::memory_order_acquire) && rec->enabled.load(std::memory_order_acquire)) {
                for (const auto& op: rec->ops) {
                    activeOps.push_back(op);
                }
            }
        }

        if (activeOps.empty()) {
            if (deoptimizer != nullptr) {
                if (deoptExisting && !context.IsEmpty()) {
                    deoptimizer->drainPendingBaselineInstall(isolate, context);
                    (void) deoptimizer->deoptimizeForFunction(isolate, context, targetSfi, true);
                }
                if (!knownClosure.IsEmpty()) {
                    deoptimizer->resetSingleClosure(V8AbiLayout::unwrapLocal(knownClosure), false);
                }
            }
            const Addr liveSfi       = V8AbiLayout::unwrapLocal(state->targetSfiStrong.Get(isolate));
            const Addr liveBc        = state->liveOrigBytecode(isolate, *abi);
            const bool hasTrampoline = (trampolineManager != nullptr && trampolineManager->isInitialized() &&
                                        trampolineManager->hasActiveTrampoline(liveSfi));
            if (trampolineManager != nullptr && trampolineManager->isInitialized()) {
                trampolineManager->clearPatchedBaseBytecode(liveSfi);
            }
            if (!hasTrampoline && state->activeCarrier.has_value()) {
                const Addr curBc = abi->readSfiBytecodeArray(liveSfi);
                if (const Addr prevCarrierBc = state->activeCarrier->liveBytecode(isolate, *abi);
                    prevCarrierBc != 0 && curBc == prevCarrierBc) {
                    const std::uint64_t origRaw =
                            abi->sfiTrustedFunctionDataIsIndirect
                                    ? state->origTrustedDataRaw
                                    : (abi->pointerCompression ? static_cast<std::uint32_t>(liveBc)
                                                               : static_cast<std::uint64_t>(liveBc));
                    abi->writeSfiTrustedDataRaw(liveSfi, origRaw);
                    if (deoptimizer != nullptr) {
                        deoptimizer->unpinFunction(liveSfi);
                    }
                }
            }
            state->activeCarrier.reset();
            state->pinnedConstants.clear();
            return {};
        }

        const std::int32_t  origBcLen = abi->readBytecodeLength(origBc);
        const std::uint8_t* origBytes = abi->readBytecodeBytes(origBc);
        auto                decoded   = table->decodeAll(origBytes, static_cast<std::uint32_t>(origBcLen));
        if (!decoded) {
            return Unexpected(MakePatchError("BytecodeRewriter: decodeAll(B_orig) failed: " + decoded.error().message));
        }

        enum class ConstantSlotKind : std::uint8_t {
            OriginalSlot,
            PinnedConstant,
            SmiValue,
            CallSiteDispatch,
            ProbeDispatch,
        };
        struct ConstantSlotSpec {
            ConstantSlotKind kind{ConstantSlotKind::OriginalSlot};
            std::int32_t     indexOrSmi{0};
        };

        const Addr         origCp    = abi->readBytecodeConstantPool(origBc);
        const std::int32_t origCpLen = origCp != 0 ? abi->readConstantPoolLength(origCp) : 0;

        std::vector<std::optional<std::string>> origCpStrings(
                static_cast<std::size_t>(std::max<std::int32_t>(0, origCpLen)));
        std::vector<std::optional<double>> origCpNumbers(
                static_cast<std::size_t>(std::max<std::int32_t>(0, origCpLen)));
        std::vector<std::optional<std::int32_t>> origCpSmis(
                static_cast<std::size_t>(std::max<std::int32_t>(0, origCpLen)));
        std::vector<ConstantSlotSpec> newCpSpecs(static_cast<std::size_t>(std::max<std::int32_t>(0, origCpLen)));
        for (std::int32_t i = 0; i < origCpLen; ++i) {
            const Addr elem   = abi->readConstantPoolElement(origCp, i);
            const auto ui     = static_cast<std::size_t>(i);
            newCpSpecs[ui]    = ConstantSlotSpec{.kind = ConstantSlotKind::OriginalSlot, .indexOrSmi = i};
            origCpStrings[ui] = abi->tryReadString(isolate, elem);
            origCpNumbers[ui] = abi->tryReadNumber(isolate, elem);
            if (V8AbiLayout::isSmi(elem)) {
                origCpSmis[ui] = V8AbiLayout::smiToInt(elem);
            }
        }
        std::vector<v8::Global<v8::Value>> newPinnedConstants;

        auto appendPinnedConstant = [&](const v8::Local<v8::Value> val) -> std::int32_t {
            auto       g         = AllocateOldSpaceValue(isolate, val);
            const auto pinnedIdx = static_cast<std::int32_t>(newPinnedConstants.size());
            newPinnedConstants.push_back(std::move(g));
            const auto cpIdx = static_cast<std::int32_t>(newCpSpecs.size());
            newCpSpecs.push_back(ConstantSlotSpec{.kind = ConstantSlotKind::PinnedConstant, .indexOrSmi = pinnedIdx});
            return cpIdx;
        };
        auto appendSpec = [&](const ConstantSlotSpec spec) -> std::int32_t {
            const auto cpIdx = static_cast<std::int32_t>(newCpSpecs.size());
            newCpSpecs.push_back(spec);
            return cpIdx;
        };

        std::optional<FunctionIr> origIr;
        if (auto r = IgnitionIrLifter::lift(isolate, *abi, *table, targetSfi, origBc)) {
            origIr = std::move(*r);
        }

        std::unordered_map<std::uint32_t, std::int32_t> offsetToLabel;
        std::vector<SymbolicInstruction>                insns;
        insns.reserve(decoded->size());
        std::int32_t nextLabelId = 1;

        for (const auto& d: *decoded) {
            SymbolicInstruction s{};
            s.labelId      = nextLabelId++;
            s.origOffset   = d.offset;
            s.semantic     = d.semantic;
            s.rawOpcode    = d.rawOpcode;
            s.scale        = d.scale;
            s.operandCount = d.operandCount;
            s.operandKinds = d.operandKinds;
            s.operands     = d.operands;
            s.verbatimBytes.assign(origBytes + d.offset, origBytes + d.offset + d.byteLength);
            offsetToLabel.emplace(d.offset, s.labelId);
            insns.push_back(std::move(s));
        }

        for (auto& s: insns) {
            if (IsDirectRelativeJump(s.semantic)) {
                if (s.semantic == SemanticOpcode::JumpLoop) {
                    s.isBackwardJump = true;
                    const auto tgt   = s.origOffset - static_cast<std::uint32_t>(s.operands[0]);
                    if (const auto it = offsetToLabel.find(tgt); it != offsetToLabel.end()) {
                        s.jumpTargetLabel = it->second;
                    }
                } else {
                    const auto tgt = s.origOffset + static_cast<std::uint32_t>(s.operands[0]);
                    if (const auto it = offsetToLabel.find(tgt); it != offsetToLabel.end()) {
                        s.jumpTargetLabel = it->second;
                    }
                }
            }
        }

        std::vector<SymbolicHandlerEntry> symHandlers;
        const Addr                        origHt = abi->readBytecodeHandlerTable(origBc);
        if (const std::int32_t origHtLen = origHt != 0 ? abi->readHandlerTableLength(origHt) : 0;
            origHt != 0 && origHtLen >= 16) {
            const auto* htPtr           = abi->readHandlerTableData(origHt);
            auto        findOffsetLabel = [&](const std::uint32_t off) -> std::int32_t {
                if (off == static_cast<std::uint32_t>(origBcLen)) {
                    return kEndOfStreamLabel;
                }
                if (const auto it = offsetToLabel.find(off); it != offsetToLabel.end()) {
                    return it->second;
                }

                for (const auto& s: insns) {
                    if (s.origOffset >= off) {
                        return s.labelId;
                    }
                }
                return kEndOfStreamLabel;
            };
            for (std::int32_t off = 0; off + 16 <= origHtLen; off += 16) {
                std::int32_t raw[4]{};
                std::memcpy(raw, htPtr + off, 16);
                SymbolicHandlerEntry he{};
                const auto           startOff = static_cast<std::uint32_t>(raw[0]);
                const auto           endOff   = static_cast<std::uint32_t>(raw[1]);
                const auto           rawH     = static_cast<std::uint32_t>(raw[2]);
                he.startLabel                 = findOffsetLabel(startOff);
                he.endLabel                   = findOffsetLabel(endOff);
                he.dataField                  = raw[3];

                for (const std::uint8_t sh:
                     {std::uint8_t{3}, std::uint8_t{2}, std::uint8_t{4}, std::uint8_t{1}, std::uint8_t{0}}) {
                    const auto cand = rawH >> sh;
                    if (const auto it = offsetToLabel.find(cand); it != offsetToLabel.end()) {
                        he.handlerShift   = sh;
                        he.handlerLowBits = static_cast<std::int32_t>(rawH & ((1u << sh) - 1u));
                        he.handlerLabel   = it->second;
                        break;
                    }
                }
                if (he.handlerLabel < 0) {
                    return Unexpected(MakePatchError(std::format(
                            "BytecodeRewriter: unrecognized HandlerTable entry [{}, {}, 0x{:x}, 0x{:x}] (origBcLen={})",
                            raw[0],
                            raw[1],
                            rawH,
                            raw[3],
                            origBcLen)));
                }
                symHandlers.push_back(he);
            }
        }

        std::vector<SymbolicSwitchTable> symSwitches;
        for (const auto& s: insns) {
            if (s.semantic == SemanticOpcode::SwitchOnSmiNoFeedback) {
                SymbolicSwitchTable sw{};
                sw.switchInsnLabel = s.labelId;
                sw.cpStartIndex    = static_cast<std::int32_t>(s.operands[0]);
                const auto tblSize = static_cast<std::int32_t>(s.operands[1]);
                for (std::int32_t k = 0; k < tblSize; ++k) {
                    const auto idx = sw.cpStartIndex + k;
                    if (idx >= 0 && static_cast<std::size_t>(idx) < origCpSmis.size() &&
                        origCpSmis[static_cast<std::size_t>(idx)].has_value()) {
                        const auto rel = *origCpSmis[static_cast<std::size_t>(idx)];
                        const auto tgt = static_cast<std::uint32_t>(static_cast<std::int64_t>(s.origOffset) + rel);
                        if (const auto it = offsetToLabel.find(tgt); it != offsetToLabel.end()) {
                            sw.targetLabels.push_back(it->second);
                        } else {
                            sw.targetLabels.push_back(-1);
                        }
                    } else {
                        sw.targetLabels.push_back(-1);
                    }
                }
                symSwitches.push_back(std::move(sw));
            }
        }

        std::optional<std::int64_t> existingCallFbSlot;
        for (const auto& s: insns) {
            if (const auto ci = ExtractCallInfo(s); ci.valid) {
                existingCallFbSlot = ci.feedbackSlot;
                break;
            }
        }

        std::unordered_map<std::int32_t, std::string> labelToCalleeName;
        {
            std::unordered_map<std::int64_t, std::string> regName;
            std::string                                   accName;
            for (const auto& s: insns) {
                if (s.semantic == SemanticOpcode::GetNamedProperty ||
                    s.semantic == SemanticOpcode::GetNamedPropertyFromSuper) {
                    if (const auto idx = s.operands[1]; idx >= 0 &&
                                                        static_cast<std::size_t>(idx) < origCpStrings.size() &&
                                                        origCpStrings[static_cast<std::size_t>(idx)].has_value()) {
                        accName = *origCpStrings[static_cast<std::size_t>(idx)];
                    }
                } else if (s.semantic == SemanticOpcode::LdaGlobal ||
                           s.semantic == SemanticOpcode::LdaGlobalInsideTypeof) {
                    const auto idx = s.operands[0];
                    if (idx >= 0 && static_cast<std::size_t>(idx) < origCpStrings.size() &&
                        origCpStrings[static_cast<std::size_t>(idx)].has_value()) {
                        accName = *origCpStrings[static_cast<std::size_t>(idx)];
                    }
                } else if (s.semantic == SemanticOpcode::Star) {
                    regName[s.operands[0]] = accName;
                } else if (s.semantic >= SemanticOpcode::Star0 && s.semantic <= SemanticOpcode::Star15) {
                    const auto li =
                            static_cast<std::int32_t>(s.semantic) - static_cast<std::int32_t>(SemanticOpcode::Star0);
                    regName[table->localRegister(li)] = accName;
                } else if (s.semantic == SemanticOpcode::Mov) {
                    if (const auto it = regName.find(s.operands[0]); it != regName.end()) {
                        regName[s.operands[1]] = it->second;
                    }
                } else if (const auto ci = ExtractCallInfo(s); ci.valid) {
                    if (const auto it = regName.find(ci.calleeReg); it != regName.end() && !it->second.empty()) {
                        labelToCalleeName[s.labelId] = it->second;
                    }
                    accName.clear();
                } else {
                    accName.clear();
                }
            }
        }

        auto findTargetSpan = [&](const StoredPatchOp& op) -> std::optional<std::pair<std::size_t, std::size_t>> {
            if (op.opIndex.has_value()) {

                const std::int32_t targetLabel = static_cast<std::int32_t>(*op.opIndex) + 1;
                for (std::size_t i = 0; i < insns.size(); ++i) {
                    if (insns[i].labelId == targetLabel) {
                        return std::make_pair(i, i);
                    }
                }
                return std::nullopt;
            }
            if (!op.pattern.empty() && origIr.has_value()) {
                if (const auto spans = SemanticMatcher::findPatternSpans(*origIr, op.pattern);
                    op.occurrence < spans.size()) {
                    const auto& sp       = spans[op.occurrence];
                    const auto  lblFirst = static_cast<std::int32_t>(sp.firstOpIndex) + 1;
                    const auto  lblLast  = static_cast<std::int32_t>(sp.lastOpIndex) + 1;
                    std::size_t iFirst   = std::numeric_limits<std::size_t>::max();
                    std::size_t iLast    = std::numeric_limits<std::size_t>::max();
                    for (std::size_t i = 0; i < insns.size(); ++i) {
                        if (insns[i].labelId == lblFirst)
                            iFirst = i;
                        if (insns[i].labelId == lblLast)
                            iLast = i;
                    }
                    if (iFirst <= iLast && iLast < insns.size()) {
                        return std::make_pair(iFirst, iLast);
                    }
                }
            }
            return std::nullopt;
        };

        std::int32_t neededFrameBytes = abi->readBytecodeFrameSize(origBc);
        auto         allocScratchRegs = [&](const std::int32_t count) -> std::int32_t {
            constexpr auto ptrSz    = static_cast<std::int32_t>(sizeof(void*));
            const auto     curRegs  = neededFrameBytes / ptrSz;
            const auto     firstReg = table->localRegister(curRegs);
            neededFrameBytes += count * ptrSz;
            return firstReg;
        };

        for (const auto& op: activeOps) {
            switch (op->kind) {
            case PatchOpKind::ReplaceStringConstant: {

                const auto newStr    = v8::String::NewFromUtf8(isolate,
                                                               op->replaceStr.data(),
                                                               v8::NewStringType::kInternalized,
                                                               static_cast<int>(op->replaceStr.size()))
                                               .ToLocalChecked();
                auto       pinned    = AllocateOldSpaceValue(isolate, newStr, true);
                const auto pinnedIdx = static_cast<std::int32_t>(newPinnedConstants.size());
                bool       replaced  = false;

                if (op->opIndex.has_value() || !op->pattern.empty()) {
                    if (const auto sp = findTargetSpan(*op)) {
                        for (std::size_t i = sp->first; i <= sp->second; ++i) {
                            if (insns[i].semantic == SemanticOpcode::LdaConstant) {
                                const auto newIdx =
                                        appendSpec(ConstantSlotSpec{ConstantSlotKind::PinnedConstant, pinnedIdx});
                                insns[i].operands[0] = newIdx;
                                replaced             = true;
                            }
                        }
                    }
                } else {
                    for (std::size_t ci = 0; ci < origCpStrings.size(); ++ci) {
                        if (origCpStrings[ci].has_value() && *origCpStrings[ci] == op->matchStr) {
                            newCpSpecs[ci]    = ConstantSlotSpec{ConstantSlotKind::PinnedConstant, pinnedIdx};
                            origCpStrings[ci] = op->replaceStr;
                            replaced          = true;
                        }
                    }
                }
                if (replaced) {
                    newPinnedConstants.push_back(std::move(pinned));
                }
                break;
            }

            case PatchOpKind::ReplaceNumberConstant: {
                const bool isExactInt = std::isfinite(op->replaceNum) && std::floor(op->replaceNum) == op->replaceNum &&
                                        op->replaceNum >= -1073741824.0 && op->replaceNum <= 1073741823.0;
                const auto replaceInt = static_cast<std::int32_t>(op->replaceNum);

                auto replaceNumberInsn = [&](SymbolicInstruction& insn) {
                    if (isExactInt && replaceInt == 0 && table->opcodeByte(SemanticOpcode::LdaZero)) {
                        insn = MakeSymbolicInstruction(*table, SemanticOpcode::LdaZero, {}, insn.labelId);
                    } else if (isExactInt && table->opcodeByte(SemanticOpcode::LdaSmi)) {
                        insn = MakeSymbolicInstruction(*table, SemanticOpcode::LdaSmi, {replaceInt}, insn.labelId);
                    } else {
                        const auto idx = appendPinnedConstant(v8::Number::New(isolate, op->replaceNum));
                        insn = MakeSymbolicInstruction(*table, SemanticOpcode::LdaConstant, {idx}, insn.labelId);
                    }
                };

                if (op->opIndex.has_value() || !op->pattern.empty()) {
                    if (const auto sp = findTargetSpan(*op)) {
                        for (std::size_t i = sp->first; i <= sp->second; ++i) {
                            if (insns[i].semantic == SemanticOpcode::LdaZero ||
                                insns[i].semantic == SemanticOpcode::LdaSmi ||
                                insns[i].semantic == SemanticOpcode::LdaConstant) {
                                replaceNumberInsn(insns[i]);
                            }
                        }
                    }
                } else {

                    std::optional<ConstantSlotSpec> newNumSpec;
                    for (std::size_t ci = 0; ci < origCpNumbers.size(); ++ci) {
                        if (origCpNumbers[ci].has_value() && !origCpSmis[ci].has_value() &&
                            std::abs(*origCpNumbers[ci] - op->matchNum) <= 1e-9) {
                            if (!newNumSpec) {
                                auto       g = AllocateOldSpaceValue(isolate, v8::Number::New(isolate, op->replaceNum));
                                const auto pIdx = static_cast<std::int32_t>(newPinnedConstants.size());
                                newPinnedConstants.push_back(std::move(g));
                                newNumSpec = ConstantSlotSpec{ConstantSlotKind::PinnedConstant, pIdx};
                            }
                            newCpSpecs[ci]    = *newNumSpec;
                            origCpNumbers[ci] = op->replaceNum;
                        }
                    }
                    for (auto& insn: insns) {
                        if (insn.semantic == SemanticOpcode::LdaZero && std::abs(op->matchNum) <= 1e-9) {
                            replaceNumberInsn(insn);
                        } else if (insn.semantic == SemanticOpcode::LdaSmi &&
                                   std::abs(static_cast<double>(insn.operands[0]) - op->matchNum) <= 1e-9) {
                            replaceNumberInsn(insn);
                        }
                    }
                }
                break;
            }

            case PatchOpKind::ForceBranch:
            case PatchOpKind::InvertBranch: {
                std::size_t targetIdx = std::numeric_limits<std::size_t>::max();
                if (const auto sp = findTargetSpan(*op)) {
                    for (std::size_t i = sp->first; i <= sp->second; ++i) {
                        if (IsDirectRelativeJump(insns[i].semantic) && insns[i].semantic != SemanticOpcode::Jump &&
                            insns[i].semantic != SemanticOpcode::JumpLoop) {
                            targetIdx = i;
                            break;
                        }
                    }
                } else {
                    std::size_t seen = 0;
                    for (std::size_t i = 0; i < insns.size(); ++i) {
                        if (IsDirectRelativeJump(insns[i].semantic) && insns[i].semantic != SemanticOpcode::Jump &&
                            insns[i].semantic != SemanticOpcode::JumpLoop) {
                            if (seen++ == op->occurrence) {
                                targetIdx = i;
                                break;
                            }
                        }
                    }
                }
                if (targetIdx >= insns.size()) {
                    return Unexpected(
                            MakePatchError("BytecodeRewriter: no conditional branch matched Force/InvertBranch"));
                }
                auto& insn = insns[targetIdx];
                if (op->kind == PatchOpKind::InvertBranch) {
                    const auto inv = table->invertBranch(insn.semantic);
                    if (!inv) {
                        return Unexpected(MakePatchError(std::format("BytecodeRewriter: cannot invert branch opcode {}",
                                                                     IgnitionTable::semanticName(insn.semantic))));
                    }
                    insn.semantic  = *inv;
                    insn.rawOpcode = *table->opcodeByte(*inv);
                } else if (op->boolParam) {

                    const auto jmpOp = table->opcodeByte(SemanticOpcode::Jump);
                    if (!jmpOp) {
                        return Unexpected(MakePatchError("BytecodeRewriter: Jump opcode not calibrated"));
                    }
                    insn.semantic  = SemanticOpcode::Jump;
                    insn.rawOpcode = *jmpOp;
                } else {

                    if (targetIdx + 1 >= insns.size()) {
                        return Unexpected(
                                MakePatchError("BytecodeRewriter: cannot force fallthrough on final instruction"));
                    }
                    const auto jmpOp = table->opcodeByte(SemanticOpcode::Jump);
                    if (!jmpOp) {
                        return Unexpected(MakePatchError("BytecodeRewriter: Jump opcode not calibrated"));
                    }
                    insn.semantic        = SemanticOpcode::Jump;
                    insn.rawOpcode       = *jmpOp;
                    insn.jumpTargetLabel = insns[targetIdx + 1].labelId;
                }
                break;
            }

            case PatchOpKind::FlipBooleanLiteral: {
                auto flipAt = [&](SymbolicInstruction& insn) -> bool {
                    if (insn.semantic == SemanticOpcode::LdaTrue) {
                        insn = MakeSymbolicInstruction(*table, SemanticOpcode::LdaFalse, {}, insn.labelId);
                        return true;
                    }
                    if (insn.semantic == SemanticOpcode::LdaFalse) {
                        insn = MakeSymbolicInstruction(*table, SemanticOpcode::LdaTrue, {}, insn.labelId);
                        return true;
                    }
                    return false;
                };
                bool flipped = false;
                if (const auto sp = findTargetSpan(*op)) {
                    for (std::size_t i = sp->first; i <= sp->second; ++i) {
                        if (flipAt(insns[i])) {
                            flipped = true;
                        }
                    }
                } else {
                    std::size_t seen = 0;
                    for (auto& insn: insns) {
                        if (insn.semantic == SemanticOpcode::LdaTrue || insn.semantic == SemanticOpcode::LdaFalse) {
                            if (seen++ == op->occurrence) {
                                flipped = flipAt(insn);
                                break;
                            }
                        }
                    }
                }
                if (!flipped) {
                    return Unexpected(
                            MakePatchError("BytecodeRewriter: no boolean literal matched FlipBooleanLiteral"));
                }
                break;
            }

            case PatchOpKind::NopRange: {
                const auto sp = findTargetSpan(*op);
                if (!sp || sp->second + 1 >= insns.size()) {
                    return Unexpected(MakePatchError("BytecodeRewriter: invalid NopRange span"));
                }
                const auto jmpOp = table->opcodeByte(SemanticOpcode::Jump);
                if (!jmpOp) {
                    return Unexpected(MakePatchError("BytecodeRewriter: Jump opcode not calibrated"));
                }

                SymbolicInstruction skipJmp =
                        MakeSymbolicInstruction(*table, SemanticOpcode::Jump, {0}, insns[sp->first].labelId);
                skipJmp.jumpTargetLabel = insns[sp->second + 1].labelId;
                insns.insert(insns.begin() + static_cast<std::ptrdiff_t>(sp->first), skipJmp);

                insns[sp->first + 1].labelId = nextLabelId++;
                break;
            }

            case PatchOpKind::DetourCallSite: {

                std::size_t callIdx = std::numeric_limits<std::size_t>::max();
                if (const auto sp = findTargetSpan(*op)) {
                    for (std::size_t i = sp->second + 1; i-- > sp->first;) {
                        if (ExtractCallInfo(insns[i]).valid) {
                            callIdx = i;
                            break;
                        }
                    }
                } else if (!op->matchStr.empty()) {
                    std::size_t seen = 0;
                    for (std::size_t i = 0; i < insns.size(); ++i) {
                        if (ExtractCallInfo(insns[i]).valid) {
                            const auto it = labelToCalleeName.find(insns[i].labelId);
                            if (it != labelToCalleeName.end() && it->second == op->matchStr) {
                                if (seen++ == op->occurrence) {
                                    callIdx = i;
                                    break;
                                }
                            }
                        }
                    }
                } else {
                    std::size_t seen = 0;
                    for (std::size_t i = 0; i < insns.size(); ++i) {
                        if (ExtractCallInfo(insns[i]).valid) {
                            if (seen++ == op->occurrence) {
                                callIdx = i;
                                break;
                            }
                        }
                    }
                }
                if (callIdx >= insns.size()) {
                    return Unexpected(MakePatchError(std::format(
                            "BytecodeRewriter: no call site matched DetourCallSite(matchStr='{}')", op->matchStr)));
                }

                const auto callInfo = ExtractCallInfo(insns[callIdx]);
                if (!callInfo.valid || !table->opcodeByte(SemanticOpcode::CallUndefinedReceiver) ||
                    !table->opcodeByte(SemanticOpcode::Mov) || !table->opcodeByte(SemanticOpcode::Star)) {
                    return Unexpected(MakePatchError(
                            "BytecodeRewriter: required CallUndefinedReceiver/Mov/Star opcodes unavailable"));
                }

                const auto argc = static_cast<std::int32_t>(callInfo.argRegs.size());
                const auto s0   = allocScratchRegs(4 + argc);
                const auto s1   = s0 - 1;
                const auto s2   = s0 - 2;
                const auto s3   = s0 - 3;

                const auto cpDispIdx = appendSpec(ConstantSlotSpec{ConstantSlotKind::CallSiteDispatch, 0});

                const std::int32_t               preservedLabel = insns[callIdx].labelId;
                std::vector<SymbolicInstruction> seq;
                seq.push_back(
                        MakeSymbolicInstruction(*table, SemanticOpcode::LdaConstant, {cpDispIdx}, preservedLabel));
                seq.push_back(MakeSymbolicInstruction(*table, SemanticOpcode::Star, {s0}, nextLabelId++));
                seq.push_back(MakeSymbolicInstruction(*table, SemanticOpcode::LdaSmi, {op->siteId}, nextLabelId++));
                seq.push_back(MakeSymbolicInstruction(*table, SemanticOpcode::Star, {s1}, nextLabelId++));
                seq.push_back(
                        MakeSymbolicInstruction(*table, SemanticOpcode::Mov, {callInfo.calleeReg, s2}, nextLabelId++));
                if (callInfo.hasReceiver) {
                    seq.push_back(MakeSymbolicInstruction(
                            *table, SemanticOpcode::Mov, {callInfo.receiverReg, s3}, nextLabelId++));
                } else {
                    seq.push_back(MakeSymbolicInstruction(*table, SemanticOpcode::LdaUndefined, {}, nextLabelId++));
                    seq.push_back(MakeSymbolicInstruction(*table, SemanticOpcode::Star, {s3}, nextLabelId++));
                }
                for (std::int32_t ai = 0; ai < argc; ++ai) {
                    seq.push_back(MakeSymbolicInstruction(*table,
                                                          SemanticOpcode::Mov,
                                                          {callInfo.argRegs[static_cast<std::size_t>(ai)], s3 - 1 - ai},
                                                          nextLabelId++));
                }

                seq.push_back(
                        MakeSymbolicInstruction(*table,
                                                SemanticOpcode::CallUndefinedReceiver,
                                                {s0, s1, static_cast<std::int64_t>(3 + argc), callInfo.feedbackSlot},
                                                nextLabelId++));

                insns.erase(insns.begin() + static_cast<std::ptrdiff_t>(callIdx));
                insns.insert(insns.begin() + static_cast<std::ptrdiff_t>(callIdx), seq.begin(), seq.end());
                break;
            }

            case PatchOpKind::InsertProbe: {
                const auto sp = findTargetSpan(*op);
                if (!sp || !existingCallFbSlot.has_value()) {
                    return Unexpected(MakePatchError(
                            "BytecodeRewriter: InsertProbe requires valid anchor and at least one Call feedback slot"));
                }
                const auto s0        = allocScratchRegs(3);
                const auto s1        = s0 - 1;
                const auto s2        = s0 - 2;
                const auto cpDispIdx = appendSpec(ConstantSlotSpec{ConstantSlotKind::ProbeDispatch, 0});

                const std::int32_t origLabel = insns[sp->first].labelId;
                insns[sp->first].labelId     = nextLabelId++;

                std::vector<SymbolicInstruction> seq;
                seq.push_back(MakeSymbolicInstruction(*table, SemanticOpcode::Star, {s2}, origLabel));
                seq.push_back(MakeSymbolicInstruction(*table, SemanticOpcode::LdaConstant, {cpDispIdx}, nextLabelId++));
                seq.push_back(MakeSymbolicInstruction(*table, SemanticOpcode::Star, {s0}, nextLabelId++));
                seq.push_back(MakeSymbolicInstruction(*table, SemanticOpcode::LdaSmi, {op->siteId}, nextLabelId++));
                seq.push_back(MakeSymbolicInstruction(*table, SemanticOpcode::Star, {s1}, nextLabelId++));
                seq.push_back(MakeSymbolicInstruction(*table,
                                                      SemanticOpcode::CallUndefinedReceiver2,
                                                      {s0, s1, s2, *existingCallFbSlot},
                                                      nextLabelId++));

                insns.insert(insns.begin() + static_cast<std::ptrdiff_t>(sp->first), seq.begin(), seq.end());
                break;
            }
            }
        }

        std::unordered_map<std::int32_t, std::uint32_t> labelToNewOffset;
        for (int iter = 0; iter < 10; ++iter) {
            std::uint32_t curOff = 0;
            labelToNewOffset.clear();
            for (auto& insn: insns) {
                insn.newOffset     = curOff;
                insn.encodedLength = EncodedLengthFor(*table, insn);
                if (insn.labelId >= 0) {
                    labelToNewOffset[insn.labelId] = curOff;
                }
                curOff += insn.encodedLength;
            }

            bool changed = false;
            for (auto& insn: insns) {
                if (insn.semantic == SemanticOpcode::Unknown) {
                    continue;
                }
                if (IsDirectRelativeJump(insn.semantic) && insn.jumpTargetLabel >= 0) {
                    const auto it = labelToNewOffset.find(insn.jumpTargetLabel);
                    if (it == labelToNewOffset.end()) {
                        return Unexpected(MakePatchError("BytecodeRewriter: unresolved symbolic jump label"));
                    }
                    const std::uint32_t tgtOff = it->second;
                    if (insn.isBackwardJump) {
                        if (tgtOff > insn.newOffset) {
                            return Unexpected(MakePatchError("BytecodeRewriter: JumpLoop target moved forward"));
                        }
                        insn.operands[0] = static_cast<std::int64_t>(insn.newOffset - tgtOff);
                    } else {
                        if (tgtOff < insn.newOffset) {
                            return Unexpected(MakePatchError("BytecodeRewriter: forward jump target moved backward"));
                        }
                        insn.operands[0] = static_cast<std::int64_t>(tgtOff - insn.newOffset);
                    }
                }
                const auto minSc = table->minScaleFor(insn.semantic, insn.operands.data(), insn.operandCount);
                if (!minSc) {
                    return Unexpected(MakePatchError(std::format("BytecodeRewriter: operands out of range for {}",
                                                                 IgnitionTable::semanticName(insn.semantic))));
                }
                if (*minSc != insn.scale) {
                    insn.scale = *minSc;
                    changed    = true;
                }
            }
            if (!changed) {
                break;
            }
        }

        std::vector<std::uint8_t> finalBytes;
        for (const auto& insn: insns) {
            if (insn.semantic == SemanticOpcode::Unknown) {
                finalBytes.insert(finalBytes.end(), insn.verbatimBytes.begin(), insn.verbatimBytes.end());
            } else {
                if (!table->encodeOne(insn.semantic, insn.scale, insn.operands.data(), insn.operandCount, finalBytes)) {
                    return Unexpected(MakePatchError(std::format("BytecodeRewriter: encodeOne failed for {}",
                                                                 IgnitionTable::semanticName(insn.semantic))));
                }
            }
        }

        std::vector<std::int32_t> remappedHandlers;
        remappedHandlers.reserve(symHandlers.size() * 4);
        auto resolveLabelOffset = [&](const std::int32_t lbl) -> std::optional<std::uint32_t> {
            if (lbl == kEndOfStreamLabel) {
                return static_cast<std::uint32_t>(finalBytes.size());
            }
            if (const auto it = labelToNewOffset.find(lbl); it != labelToNewOffset.end()) {
                return it->second;
            }
            return std::nullopt;
        };
        for (const auto& he: symHandlers) {
            const auto sOff = resolveLabelOffset(he.startLabel);
            const auto eOff = resolveLabelOffset(he.endLabel);
            const auto hOff = resolveLabelOffset(he.handlerLabel);
            if (!sOff || !eOff || !hOff) {
                return Unexpected(MakePatchError("BytecodeRewriter: unresolved HandlerTable label during relocation"));
            }
            remappedHandlers.push_back(static_cast<std::int32_t>(*sOff));
            remappedHandlers.push_back(static_cast<std::int32_t>(*eOff));
            remappedHandlers.push_back(static_cast<std::int32_t>((*hOff << he.handlerShift) |
                                                                 static_cast<std::uint32_t>(he.handlerLowBits)));
            remappedHandlers.push_back(he.dataField);
        }

        for (const auto& sw: symSwitches) {
            const auto swIt = labelToNewOffset.find(sw.switchInsnLabel);
            if (swIt == labelToNewOffset.end()) {
                continue;
            }
            for (std::size_t k = 0; k < sw.targetLabels.size(); ++k) {
                const auto tIt = labelToNewOffset.find(sw.targetLabels[k]);
                if (tIt != labelToNewOffset.end()) {
                    const auto rel = static_cast<std::int32_t>(tIt->second) - static_cast<std::int32_t>(swIt->second);
                    newCpSpecs[static_cast<std::size_t>(sw.cpStartIndex) + k] =
                            ConstantSlotSpec{ConstantSlotKind::SmiValue, rel};
                }
            }
        }

        const Addr         preVerOrigBc = state->liveOrigBytecode(isolate, *abi);
        const Addr         preVerSfi    = V8AbiLayout::unwrapLocal(state->targetSfiStrong.Get(isolate));
        const std::int32_t paramCount   = abi->readBytecodeParameterCount(preVerOrigBc);
        const auto         ver          = BytecodeVerifier::verify(*table,
                                                                   finalBytes.data(),
                                                                   static_cast<std::uint32_t>(finalBytes.size()),
                                                                   static_cast<std::int32_t>(newCpSpecs.size()),
                                                                   neededFrameBytes,
                                                                   paramCount,
                                                                   remappedHandlers);
        if (!ver.valid) {
            return Unexpected(MakePatchError("BytecodeVerifier rejected patched bytecode: " + ver.error));
        }

        std::uint16_t arity = abi->readSfiFormalParamCount(preVerSfi);
        if (paramCount >= 1) {
            arity = static_cast<std::uint16_t>(paramCount - 1);
        }
        auto carrierRes = AllocateCarrierBytecode(isolate,
                                                  context,
                                                  *abi,
                                                  arity,
                                                  static_cast<std::int32_t>(finalBytes.size()),
                                                  static_cast<std::int32_t>(newCpSpecs.size()),
                                                  static_cast<std::int32_t>(remappedHandlers.size() * 4));
        if (!carrierRes) {
            return Unexpected(carrierRes.error());
        }

        const Addr liveOrigBc = state->liveOrigBytecode(isolate, *abi);
        const Addr carrierBc  = carrierRes->liveBytecode(isolate, *abi);
        const Addr carrierCp  = abi->readBytecodeConstantPool(carrierBc);
        const Addr carrierHt  = abi->readBytecodeHandlerTable(carrierBc);

        std::uint8_t* dstBytes = abi->writableBytecodeBytes(carrierBc);
        std::memcpy(dstBytes, finalBytes.data(), finalBytes.size());
        const std::uint8_t padByte = table->opcodeByte(SemanticOpcode::Return).value_or(0);
        if (static_cast<std::size_t>(carrierRes->allocatedBcLen) > finalBytes.size()) {
            std::memset(dstBytes + finalBytes.size(),
                        padByte,
                        static_cast<std::size_t>(carrierRes->allocatedBcLen) - finalBytes.size());
        }

        if (abi->bytecodeFrameSizeOffset >= 0) {
            V8AbiLayout::writeRaw<std::int32_t>(carrierBc, abi->bytecodeFrameSizeOffset, neededFrameBytes);
        }
        if (abi->bytecodeParameterSizeOffset >= 0) {
            if (abi->bytecodeParameterSizeIsU16) {
                const auto p = V8AbiLayout::readRaw<std::uint16_t>(liveOrigBc, abi->bytecodeParameterSizeOffset);
                V8AbiLayout::writeRaw<std::uint16_t>(carrierBc, abi->bytecodeParameterSizeOffset, p);
            } else {
                const auto p = V8AbiLayout::readRaw<std::int32_t>(liveOrigBc, abi->bytecodeParameterSizeOffset);
                V8AbiLayout::writeRaw<std::int32_t>(carrierBc, abi->bytecodeParameterSizeOffset, p);
            }
        }
        if (abi->bytecodeIncomingNewTargetOffset >= 0) {
            const auto nt = V8AbiLayout::readRaw<std::int32_t>(liveOrigBc, abi->bytecodeIncomingNewTargetOffset);
            V8AbiLayout::writeRaw<std::int32_t>(carrierBc, abi->bytecodeIncomingNewTargetOffset, nt);
        }

        const Addr liveOrigCp = abi->readBytecodeConstantPool(liveOrigBc);
        const Addr liveCsDisp = V8AbiLayout::unwrapLocal(callSiteDispatchFn.Get(isolate));
        const Addr livePrDisp = V8AbiLayout::unwrapLocal(probeDispatchFn.Get(isolate));
        for (std::size_t i = 0; i < newCpSpecs.size(); ++i) {
            const auto& sp  = newCpSpecs[i];
            Addr        val = V8AbiLayout::intToSmi(0);
            switch (sp.kind) {
            case ConstantSlotKind::OriginalSlot:
                val = abi->readConstantPoolElement(liveOrigCp, sp.indexOrSmi);
                break;
            case ConstantSlotKind::PinnedConstant:
                val = V8AbiLayout::unwrapLocal(
                        newPinnedConstants[static_cast<std::size_t>(sp.indexOrSmi)].Get(isolate));
                break;
            case ConstantSlotKind::SmiValue:
                val = V8AbiLayout::intToSmi(sp.indexOrSmi);
                break;
            case ConstantSlotKind::CallSiteDispatch:
                val = liveCsDisp;
                break;
            case ConstantSlotKind::ProbeDispatch:
                val = livePrDisp;
                break;
            }
            abi->writeConstantPoolElement(carrierCp, static_cast<std::int32_t>(i), val);
        }
        for (std::int32_t i = static_cast<std::int32_t>(newCpSpecs.size()); i < carrierRes->allocatedCpLen; ++i) {
            abi->writeConstantPoolElement(carrierCp, i, V8AbiLayout::intToSmi(0));
        }

        if (!remappedHandlers.empty() && carrierHt != 0) {
            auto* htDst = const_cast<std::uint8_t*>(abi->readHandlerTableData(carrierHt));
            std::memcpy(htDst, remappedHandlers.data(), remappedHandlers.size() * sizeof(std::int32_t));
            if (static_cast<std::size_t>(carrierRes->allocatedHtLen) > remappedHandlers.size() * sizeof(std::int32_t)) {
                std::memset(htDst + remappedHandlers.size() * sizeof(std::int32_t),
                            0,
                            static_cast<std::size_t>(carrierRes->allocatedHtLen) -
                                    remappedHandlers.size() * sizeof(std::int32_t));
            }
        }

        if (deoptimizer != nullptr) {
            if (deoptExisting && !context.IsEmpty()) {
                deoptimizer->drainPendingBaselineInstall(isolate, context);
                if (const Addr curSfi = V8AbiLayout::unwrapLocal(state->targetSfiStrong.Get(isolate));
                    V8AbiLayout::isHeapObject(curSfi)) {
                    (void) deoptimizer->deoptimizeForFunction(isolate, context, curSfi, true);
                }
            }
            if (!knownClosure.IsEmpty()) {
                deoptimizer->resetSingleClosure(V8AbiLayout::unwrapLocal(knownClosure), false);
            }
        }

        const Addr          liveSfi    = V8AbiLayout::unwrapLocal(state->targetSfiStrong.Get(isolate));
        const Addr          liveNewBc  = carrierRes->liveBytecode(isolate, *abi);
        const std::uint64_t newDataRaw = abi->sfiTrustedFunctionDataIsIndirect
                                                 ? carrierRes->trustedDataRaw
                                                 : (abi->pointerCompression ? static_cast<std::uint32_t>(liveNewBc)
                                                                            : static_cast<std::uint64_t>(liveNewBc));
        const Addr          origFm = state->origFeedbackMetadataStrong.IsEmpty()
                                             ? 0
                                             : V8AbiLayout::unwrapLocal(state->origFeedbackMetadataStrong.Get(isolate));

        state->activeCarrier.emplace(std::move(*carrierRes));
        state->pinnedConstants = std::move(newPinnedConstants);

        const bool hasTrampolineOnSfi = (trampolineManager != nullptr && trampolineManager->isInitialized() &&
                                         trampolineManager->hasActiveTrampoline(liveSfi));
        if (trampolineManager != nullptr && trampolineManager->isInitialized()) {
            const v8::Local<v8::Value> bcRef = abi->sfiTrustedFunctionDataIsIndirect
                                                       ? v8::Local<v8::Value>{}
                                                       : state->activeCarrier->bytecodeStrong.Get(isolate);
            trampolineManager->setPatchedBaseBytecode(liveSfi, bcRef, newDataRaw, origFm);
        }
        if (!hasTrampolineOnSfi) {
            abi->writeSfiTrustedDataRaw(liveSfi, newDataRaw);
            if (deoptimizer != nullptr) {
                deoptimizer->pinFunction(
                        liveSfi, abi->sfiTrustedFunctionDataIsIndirect ? newDataRaw : 0, liveNewBc, origFm);
            }
        }

        return {};
    }
};

BytecodeRewriter::BytecodeRewriter() = default;
BytecodeRewriter::~BytecodeRewriter() {
    shutdown();
}

auto BytecodeRewriter::initialize(v8::Isolate*                 isolate,
                                  const v8::Local<v8::Context> context,
                                  const V8AbiLayout*           abi,
                                  const IgnitionTable*         table,
                                  V8Deoptimizer*               deoptimizer,
                                  FunctionTrampolineManager*   trampolineManager,
                                  const bool                   promoteNow) -> Expected<void> {
    if (isolate == nullptr || context.IsEmpty() || abi == nullptr || !abi->valid || table == nullptr ||
        !table->isValid()) {
        return Unexpected(
                MakePatchError("BytecodeRewriter::initialize: invalid arguments", CommonErrorCode::InvalidArgument));
    }
    if (!mImpl) {
        mImpl = std::make_unique<Impl>();
    }
    if (mImpl->initialized) {
        return {};
    }

    const v8::HandleScope    scope(isolate);
    const v8::Context::Scope ctxScope(context);

    mImpl->isolate           = isolate;
    mImpl->abi               = abi;
    mImpl->table             = table;
    mImpl->deoptimizer       = deoptimizer;
    mImpl->trampolineManager = trampolineManager;

    const auto              ext = v8::External::New(isolate, mImpl.get());
    v8::Local<v8::Function> csFn;
    v8::Local<v8::Function> prFn;
    if (!v8::Function::New(context, &Impl::CallSiteDispatchCallback, ext, 3, v8::ConstructorBehavior::kThrow)
                 .ToLocal(&csFn) ||
        !v8::Function::New(context, &Impl::ProbeDispatchCallback, ext, 2, v8::ConstructorBehavior::kThrow)
                 .ToLocal(&prFn)) {
        return Unexpected(MakePatchError("BytecodeRewriter: failed to create dispatch callbacks"));
    }

    v8::Global<v8::Value> csVal(isolate, csFn);
    v8::Global<v8::Value> prVal(isolate, prFn);
    if (promoteNow) {
        isolate->LowMemoryNotification();
    }

    mImpl->callSiteDispatchFn.Reset(isolate, csVal.Get(isolate).As<v8::Function>());
    mImpl->probeDispatchFn.Reset(isolate, prVal.Get(isolate).As<v8::Function>());
    mImpl->aliveFlag->store(true, std::memory_order_release);
    mImpl->initialized = true;
    return {};
}

void BytecodeRewriter::shutdown() noexcept {
    if (!mImpl || !mImpl->initialized) {
        return;
    }
    mImpl->aliveFlag->store(false, std::memory_order_release);
    std::vector<std::shared_ptr<PatchedFunctionState>> states;
    {
        std::lock_guard lock(mImpl->mutex);
        states.swap(mImpl->functionStates);
        mImpl->stateCount.store(0, std::memory_order_release);
        mImpl->byPatchId.clear();
        mImpl->bySiteId.clear();
    }
    if (mImpl->isolate != nullptr) {
        const v8::HandleScope scope(mImpl->isolate);
        for (auto& st: states) {
            if (!st)
                continue;
            if (!st->targetSfiStrong.IsEmpty() && mImpl->abi != nullptr) {
                const Addr sfi    = V8AbiLayout::unwrapLocal(st->targetSfiStrong.Get(mImpl->isolate));
                const Addr origBc = st->liveOrigBytecode(mImpl->isolate, *mImpl->abi);
                const Addr carBc  = st->activeCarrier.has_value()
                                            ? st->activeCarrier->liveBytecode(mImpl->isolate, *mImpl->abi)
                                            : 0;
                if (V8AbiLayout::isHeapObject(sfi) && V8AbiLayout::isHeapObject(origBc) && carBc != 0 &&
                    mImpl->abi->readSfiBytecodeArray(sfi) == carBc) {
                    const std::uint64_t origRaw =
                            mImpl->abi->sfiTrustedFunctionDataIsIndirect
                                    ? st->origTrustedDataRaw
                                    : (mImpl->abi->pointerCompression ? static_cast<std::uint32_t>(origBc)
                                                                      : static_cast<std::uint64_t>(origBc));
                    mImpl->abi->writeSfiTrustedDataRaw(sfi, origRaw);
                    if (mImpl->deoptimizer != nullptr) {
                        mImpl->deoptimizer->unpinFunction(sfi);
                    }
                }
            }
            for (auto& p: st->patches) {
                if (!p)
                    continue;
                for (auto& op: p->ops) {
                    if (op) {
                        op->removed.store(true, std::memory_order_release);
                        std::lock_guard cbLock(op->cbMutex);
                        op->jsCallDetour.Reset();
                        op->jsProbeCallback.Reset();
                        op->callDetour    = nullptr;
                        op->probeCallback = nullptr;
                    }
                }
                p->targetSfiStrong.Reset();
            }
            st->targetSfiStrong.Reset();
            st->origBytecodeStrong.Reset();
            st->origAnchorFn.Reset();
            st->origFeedbackMetadataStrong.Reset();
            st->activeCarrier.reset();
            st->pinnedConstants.clear();
        }
    }
    mImpl->callSiteDispatchFn.Reset();
    mImpl->probeDispatchFn.Reset();
    mImpl->initialized = false;
}

bool BytecodeRewriter::isInitialized() const noexcept {
    return mImpl && mImpl->initialized;
}

auto BytecodeRewriter::addPatch(const v8::Local<v8::Context>  context,
                                const Addr                    targetSfi,
                                const PatchPlan&              plan,
                                const v8::Local<v8::Function> knownClosure,
                                const bool                    deoptExisting) -> Expected<std::uint64_t> {
    if (!mImpl || !mImpl->initialized) {
        return Unexpected(MakePatchError("BytecodeRewriter is not initialized"));
    }
    if (context.IsEmpty() || !V8AbiLayout::isHeapObject(targetSfi) || plan.ops.empty()) {
        return Unexpected(MakePatchError("BytecodeRewriter::addPatch: invalid target SFI or empty ops",
                                         CommonErrorCode::InvalidArgument));
    }

    const v8::HandleScope    scope(mImpl->isolate);
    const v8::Context::Scope ctxScope(context);

    const auto targetSfiHandle = V8AbiLayout::wrapAddress(mImpl->isolate, targetSfi);
    if (targetSfiHandle.IsEmpty()) {
        return Unexpected(MakePatchError("BytecodeRewriter::addPatch: failed to wrap target SFI"));
    }

    std::shared_ptr<PatchedFunctionState> state;
    {
        std::lock_guard lock(mImpl->mutex);
        state = mImpl->findStateBySfiLocked(V8AbiLayout::unwrapLocal(targetSfiHandle));
    }

    if (!state) {
        const Addr curSfi = V8AbiLayout::unwrapLocal(targetSfiHandle);

        Addr          origBc             = 0;
        std::uint64_t origTrustedDataRaw = 0;
        Addr          origFm             = 0;
        if (mImpl->trampolineManager != nullptr && mImpl->trampolineManager->isInitialized()) {
            origBc             = mImpl->trampolineManager->originalBytecodeOf(curSfi);
            origTrustedDataRaw = mImpl->trampolineManager->originalTrustedDataRawOf(curSfi);
            origFm             = mImpl->trampolineManager->originalFeedbackMetadataOf(curSfi);
        }
        if (origBc == 0) {
            origBc             = mImpl->abi->readSfiBytecodeArray(curSfi);
            origTrustedDataRaw = mImpl->abi->readSfiBytecodeTrustedDataRaw(curSfi);
            origFm             = mImpl->abi->readSfiFeedbackMetadata(curSfi);
        }
        if (origBc == 0) {
            return Unexpected(MakePatchError("BytecodeRewriter::addPatch: target SFI has no BytecodeArray"));
        }

        v8::Local<v8::Value> origFmHandle;
        if (origFm != 0) {
            origFmHandle = V8AbiLayout::wrapAddress(mImpl->isolate, origFm);
        }

        auto newState                = std::make_shared<PatchedFunctionState>();
        newState->origTrustedDataRaw = origTrustedDataRaw;
        if (mImpl->abi->sfiTrustedFunctionDataIsIndirect) {
            std::uint16_t arity = mImpl->abi->readSfiFormalParamCount(curSfi);
            if (const std::int32_t bcParams = mImpl->abi->readBytecodeParameterCount(origBc); bcParams >= 1) {
                arity = static_cast<std::uint16_t>(bcParams - 1);
            }
            auto anchorRes =
                    CreateOriginalBytecodeAnchor(mImpl->isolate, context, *mImpl->abi, arity, origTrustedDataRaw);
            if (!anchorRes) {
                return Unexpected(anchorRes.error());
            }
            newState->origAnchorFn = std::move(*anchorRes);
        } else {
            newState->origBytecodeStrong.Reset(mImpl->isolate, V8AbiLayout::wrapAddress(mImpl->isolate, origBc));
        }
        newState->targetSfiStrong.Reset(mImpl->isolate, targetSfiHandle);
        if (!origFmHandle.IsEmpty()) {
            newState->origFeedbackMetadataStrong.Reset(mImpl->isolate, origFmHandle);
        }

        std::lock_guard lock(mImpl->mutex);
        state = mImpl->findStateBySfiLocked(V8AbiLayout::unwrapLocal(targetSfiHandle));
        if (!state) {
            state = std::move(newState);
            mImpl->functionStates.push_back(state);
            mImpl->stateCount.fetch_add(1, std::memory_order_release);
        }
    }

    auto rec   = std::make_shared<PatchRecord>();
    rec->id    = mImpl->nextPatchId.fetch_add(1, std::memory_order_acq_rel);
    rec->owner = plan.owner;
    rec->enabled.store(plan.enabled, std::memory_order_release);
    rec->targetSfiStrong.Reset(mImpl->isolate, targetSfiHandle);

    std::vector<std::int32_t> registeredSites;
    for (const auto& srcOp: plan.ops) {
        auto op           = std::make_shared<StoredPatchOp>();
        op->kind          = srcOp.kind;
        op->opIndex       = srcOp.opIndex;
        op->pattern       = srcOp.pattern;
        op->occurrence    = srcOp.occurrence;
        op->matchStr      = srcOp.matchStr;
        op->replaceStr    = srcOp.replaceStr;
        op->matchNum      = srcOp.matchNum;
        op->replaceNum    = srcOp.replaceNum;
        op->boolParam     = srcOp.boolParam;
        op->callDetour    = srcOp.callDetour;
        op->probeCallback = srcOp.probeCallback;
        if (!srcOp.jsCallDetour.IsEmpty()) {
            op->jsCallDetour.Reset(mImpl->isolate, srcOp.jsCallDetour);
        }
        if (!srcOp.jsProbeCallback.IsEmpty()) {
            op->jsProbeCallback.Reset(mImpl->isolate, srcOp.jsProbeCallback);
        }
        if (op->kind == PatchOpKind::DetourCallSite || op->kind == PatchOpKind::InsertProbe) {
            op->siteId = mImpl->nextSiteId.fetch_add(1, std::memory_order_acq_rel);
            registeredSites.push_back(op->siteId);
            std::lock_guard lock(mImpl->mutex);
            mImpl->bySiteId.emplace(op->siteId, op);
        }
        rec->ops.push_back(std::move(op));
    }

    state->patches.push_back(rec);
    if (plan.enabled) {
        if (auto res = mImpl->recomposeAndCommit(context, state, knownClosure, deoptExisting); !res) {

            std::erase(state->patches, rec);
            std::lock_guard lock(mImpl->mutex);
            for (const auto sid: registeredSites) {
                mImpl->bySiteId.erase(sid);
            }
            return Unexpected(res.error());
        }
    }

    {
        std::lock_guard lock(mImpl->mutex);
        mImpl->byPatchId.emplace(rec->id, rec);
    }
    return rec->id;
}

auto BytecodeRewriter::enablePatch(const v8::Local<v8::Context> context, const std::uint64_t patchId)
        -> Expected<void> {
    if (!mImpl || !mImpl->initialized) {
        return Unexpected(MakePatchError("BytecodeRewriter is not initialized"));
    }
    std::shared_ptr<PatchRecord>          rec;
    std::shared_ptr<PatchedFunctionState> state;
    {
        std::lock_guard lock(mImpl->mutex);
        if (const auto it = mImpl->byPatchId.find(patchId); it != mImpl->byPatchId.end()) {
            rec = it->second;
            if (rec && !rec->targetSfiStrong.IsEmpty()) {
                const v8::HandleScope scope(mImpl->isolate);
                state = mImpl->findStateBySfiLocked(V8AbiLayout::unwrapLocal(rec->targetSfiStrong.Get(mImpl->isolate)));
            }
        }
    }
    if (!rec || !state || rec->removed.load(std::memory_order_acquire)) {
        return Unexpected(MakePatchError("Patch handle invalid or removed", CommonErrorCode::InvalidArgument));
    }
    rec->enabled.store(true, std::memory_order_release);
    return mImpl->recomposeAndCommit(context, state, {}, true);
}

auto BytecodeRewriter::disablePatch(const v8::Local<v8::Context> context, const std::uint64_t patchId)
        -> Expected<void> {
    if (!mImpl || !mImpl->initialized) {
        return Unexpected(MakePatchError("BytecodeRewriter is not initialized"));
    }
    std::shared_ptr<PatchRecord>          rec;
    std::shared_ptr<PatchedFunctionState> state;
    {
        std::lock_guard lock(mImpl->mutex);
        if (const auto it = mImpl->byPatchId.find(patchId); it != mImpl->byPatchId.end()) {
            rec = it->second;
            if (rec && !rec->targetSfiStrong.IsEmpty()) {
                const v8::HandleScope scope(mImpl->isolate);
                state = mImpl->findStateBySfiLocked(V8AbiLayout::unwrapLocal(rec->targetSfiStrong.Get(mImpl->isolate)));
            }
        }
    }
    if (!rec || !state || rec->removed.load(std::memory_order_acquire)) {
        return Unexpected(MakePatchError("Patch handle invalid or removed", CommonErrorCode::InvalidArgument));
    }
    rec->enabled.store(false, std::memory_order_release);
    return mImpl->recomposeAndCommit(context, state, {}, true);
}

auto BytecodeRewriter::removePatch(const v8::Local<v8::Context> context, const std::uint64_t patchId)
        -> Expected<void> {
    if (!mImpl || !mImpl->initialized) {
        return {};
    }
    std::shared_ptr<PatchRecord>          rec;
    std::shared_ptr<PatchedFunctionState> state;
    {
        std::lock_guard lock(mImpl->mutex);
        const auto      it = mImpl->byPatchId.find(patchId);
        if (it == mImpl->byPatchId.end()) {
            return {};
        }
        rec = std::move(it->second);
        mImpl->byPatchId.erase(it);
        if (rec) {
            for (const auto& op: rec->ops) {
                if (op && op->siteId != 0) {
                    mImpl->bySiteId.erase(op->siteId);
                }
            }
            if (!rec->targetSfiStrong.IsEmpty()) {
                const v8::HandleScope scope(mImpl->isolate);
                state = mImpl->findStateBySfiLocked(V8AbiLayout::unwrapLocal(rec->targetSfiStrong.Get(mImpl->isolate)));
            }
        }
    }
    if (!rec) {
        return {};
    }
    rec->enabled.store(false, std::memory_order_release);
    rec->removed.store(true, std::memory_order_release);
    if (state) {
        std::erase(state->patches, rec);
        (void) mImpl->recomposeAndCommit(context, state, {}, true);
    }
    for (auto& op: rec->ops) {
        if (op) {
            op->removed.store(true, std::memory_order_release);
            if (!IsSiteOnCurrentThread(op->siteId)) {
                WaitQuiesceSite(op->inFlight);
            }
            std::lock_guard cbLock(op->cbMutex);
            op->jsCallDetour.Reset();
            op->jsProbeCallback.Reset();
            op->callDetour    = nullptr;
            op->probeCallback = nullptr;
        }
    }
    rec->targetSfiStrong.Reset();
    return {};
}

bool BytecodeRewriter::isPatchEnabled(const std::uint64_t patchId) const noexcept {
    if (!mImpl || !mImpl->initialized) {
        return false;
    }
    std::lock_guard lock(mImpl->mutex);
    if (const auto it = mImpl->byPatchId.find(patchId); it != mImpl->byPatchId.end() && it->second) {
        return !it->second->removed.load(std::memory_order_acquire) &&
               it->second->enabled.load(std::memory_order_acquire);
    }
    return false;
}

void BytecodeRewriter::removeAllForOwner(const v8::Local<v8::Context> context, const std::string_view owner) {
    if (!mImpl || !mImpl->initialized || owner.empty()) {
        return;
    }
    std::vector<std::uint64_t> ids;
    {
        std::lock_guard lock(mImpl->mutex);
        for (const auto& [id, rec]: mImpl->byPatchId) {
            if (rec && rec->owner == owner) {
                ids.push_back(id);
            }
        }
    }
    for (const auto id: ids) {
        (void) removePatch(context, id);
    }
}

void BytecodeRewriter::copyOriginalBytecodeMap(std::vector<std::pair<Addr, Addr>>& out) const {
    if (!mImpl || !mImpl->initialized || mImpl->abi == nullptr ||
        mImpl->stateCount.load(std::memory_order_acquire) == 0) {
        return;
    }
    std::lock_guard       lock(mImpl->mutex);
    const v8::HandleScope scope(mImpl->isolate);
    for (const auto& st: mImpl->functionStates) {
        if (!st || st->targetSfiStrong.IsEmpty()) {
            continue;
        }
        const Addr sfi = V8AbiLayout::unwrapLocal(st->targetSfiStrong.Get(mImpl->isolate));
        const Addr bc  = st->liveOrigBytecode(mImpl->isolate, *mImpl->abi);
        if (V8AbiLayout::isHeapObject(sfi) && V8AbiLayout::isHeapObject(bc)) {
            out.emplace_back(sfi, bc);
        }
    }
}

auto BytecodeRewriter::originalBytecodeOf(const v8::internal::Address targetSfi) const noexcept
        -> v8::internal::Address {
    if (!mImpl || !mImpl->initialized || mImpl->abi == nullptr || !V8AbiLayout::isHeapObject(targetSfi) ||
        mImpl->stateCount.load(std::memory_order_acquire) == 0) {
        return 0;
    }
    std::lock_guard       lock(mImpl->mutex);
    const v8::HandleScope scope(mImpl->isolate);
    if (const auto st = mImpl->findStateBySfiLocked(targetSfi)) {
        return st->liveOrigBytecode(mImpl->isolate, *mImpl->abi);
    }
    return 0;
}

auto BytecodeRewriter::activePatchCount() const noexcept -> std::size_t {
    if (!mImpl || !mImpl->initialized) {
        return 0;
    }
    std::lock_guard lock(mImpl->mutex);
    return mImpl->byPatchId.size();
}

} // namespace CloverNT::Core::JsHook
