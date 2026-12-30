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
        std::uint64_t            trustedDataRaw{0};
        std::int32_t             allocatedBcLen{0};
        std::int32_t             allocatedCpLen{0};
        std::int32_t             allocatedHtLen{0};

        [[nodiscard]] auto liveBytecode(v8::Isolate* isolate, const V8AbiLayout& abi) const noexcept -> Addr {
            (void) isolate;
            if (!bytecodeStrong.IsEmpty()) {
                if (const Addr bc = abi.resolveBytecodeFromStrongRoot(V8AbiLayout::readGlobalRaw(bytecodeStrong));
                    bc != 0) {
                    return bc;
                }
            }
            if (abi.sfiTrustedFunctionDataIsIndirect) {
                const Addr fnAddr = V8AbiLayout::readGlobalRaw(carrierFn);
                if (!V8AbiLayout::isHeapObject(fnAddr)) {
                    return 0;
                }
                return abi.readSfiBytecodeArray(abi.readJsFunctionSfi(fnAddr));
            }
            return 0;
        }

        [[nodiscard]] auto liveTrustedDataRaw(v8::Isolate* isolate, const V8AbiLayout& abi) const noexcept
                -> std::uint64_t {
            (void) isolate;
            if (!bytecodeStrong.IsEmpty()) {
                if (const auto raw =
                            abi.resolveTrustedDataRawFromStrongRoot(V8AbiLayout::readGlobalRaw(bytecodeStrong));
                    raw != 0) {
                    return raw;
                }
            }
            return abi.isValidBytecodeTrustedDataRaw(trustedDataRaw) ? trustedDataRaw : 0;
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
        if (!abi.isValidBytecodeTrustedDataRaw(originalTrustedDataRaw)) {
            return Unexpected(MakePatchError("BytecodeRewriter: sandbox original anchor received invalid handle"));
        }
        abi.writeSfiTrustedDataRaw(sfi, originalTrustedDataRaw);
        (void) abi.pinSfiAgainstBytecodeFlushing(sfi);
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
        (void) abi.pinSfiAgainstBytecodeFlushing(sfi);

        if (const auto rootVal = abi.makeBytecodeStrongRoot(isolate, bc); !rootVal.IsEmpty()) {
            out.bytecodeStrong.Reset(isolate, rootVal);
        }
        const std::uint64_t bcTrustedRaw = abi.readSfiBytecodeTrustedDataRaw(sfi);
        if (!abi.isValidBytecodeTrustedDataRaw(bcTrustedRaw)) {
            return Unexpected(MakePatchError("BytecodeRewriter: carrier produced invalid BytecodeArray handle"));
        }
        if (abi.readSfiTrustedDataRaw(sfi) != bcTrustedRaw) {
            abi.writeSfiTrustedDataRaw(sfi, bcTrustedRaw);
        }
        out.trustedDataRaw = bcTrustedRaw;
        out.allocatedBcLen = bcLen;
        out.allocatedCpLen = cpLen;
        out.allocatedHtLen = htLen;
        return out;
    }

    struct SymbolicInstruction {
        std::int32_t                labelId{-1};
        std::int32_t                origOpIndex{-1};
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

    [[nodiscard]] bool IsConstantJumpSemantic(const SemanticOpcode sem) noexcept {
        switch (sem) {
        case SemanticOpcode::JumpConstant:
        case SemanticOpcode::JumpIfTrueConstant:
        case SemanticOpcode::JumpIfFalseConstant:
        case SemanticOpcode::JumpIfToBooleanTrueConstant:
        case SemanticOpcode::JumpIfToBooleanFalseConstant:
        case SemanticOpcode::JumpIfNullConstant:
        case SemanticOpcode::JumpIfNotNullConstant:
        case SemanticOpcode::JumpIfUndefinedConstant:
        case SemanticOpcode::JumpIfNotUndefinedConstant:
        case SemanticOpcode::JumpIfUndefinedOrNullConstant:
        case SemanticOpcode::JumpIfJSReceiverConstant:
            return true;
        default:
            return false;
        }
    }

    [[nodiscard]] bool IsConditionalBranchSemantic(const SemanticOpcode sem) noexcept {
        switch (sem) {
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
        case SemanticOpcode::JumpIfTrueConstant:
        case SemanticOpcode::JumpIfFalseConstant:
        case SemanticOpcode::JumpIfToBooleanTrueConstant:
        case SemanticOpcode::JumpIfToBooleanFalseConstant:
        case SemanticOpcode::JumpIfNullConstant:
        case SemanticOpcode::JumpIfNotNullConstant:
        case SemanticOpcode::JumpIfUndefinedConstant:
        case SemanticOpcode::JumpIfNotUndefinedConstant:
        case SemanticOpcode::JumpIfUndefinedOrNullConstant:
        case SemanticOpcode::JumpIfJSReceiverConstant:
            return true;
        default:
            return false;
        }
    }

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

    [[nodiscard]] auto MakeSymbolicInstruction(const IgnitionTable&                      table,
                                               const SemanticOpcode                      sem,
                                               const std::initializer_list<std::int64_t> ops,
                                               const std::int32_t                        labelId = -1,
                                               const std::int32_t origOpIndex = -1) -> SymbolicInstruction {
        SymbolicInstruction s{};
        s.labelId     = labelId;
        s.origOpIndex = origOpIndex;
        s.semantic    = sem;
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
    return origCallee->Call(context,
                            customReceiver,
                            static_cast<int>(customArgs.size()),
                            const_cast<v8::Local<v8::Value>*>(customArgs.data()));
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
                if (insn.operands[0] < 0 || std::cmp_greater(insn.operands[0], insn.offset)) {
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

        if ((insn.semantic == SemanticOpcode::LdaConstant || insn.semantic == SemanticOpcode::LdaGlobal ||
             insn.semantic == SemanticOpcode::StaGlobal || insn.semantic == SemanticOpcode::CreateClosure ||
             insn.semantic == SemanticOpcode::CreateObjectLiteral ||
             insn.semantic == SemanticOpcode::CreateArrayLiteral ||
             insn.semantic == SemanticOpcode::CreateRegExpLiteral || insn.isConstantJump()) &&
            (insn.operands[0] < 0 || insn.operands[0] >= constantPoolLen)) {
            res.error = std::format("BytecodeVerifier: constant pool index {} out of bounds [0,{}) at offset {}",
                                    insn.operands[0],
                                    constantPoolLen,
                                    insn.offset);
            return res;
        }

        if ((insn.semantic == SemanticOpcode::GetNamedProperty || insn.semantic == SemanticOpcode::SetNamedProperty ||
             insn.semantic == SemanticOpcode::DefineNamedOwnProperty) &&
            (insn.operands[1] < 0 || insn.operands[1] >= constantPoolLen)) {
            res.error = std::format("BytecodeVerifier: property name CP index {} out of bounds [0,{}) at offset {}",
                                    insn.operands[1],
                                    constantPoolLen,
                                    insn.offset);
            return res;
        }


        if (insn.semantic != SemanticOpcode::Unknown && frameRegs > 0) {
            auto regOk = [&](const std::int64_t r) noexcept -> bool { return r >= minLocal && r <= maxParam; };
            for (std::uint8_t oi = 0; oi < insn.operandCount; ++oi) {
                const auto k = insn.operandKinds[oi];
                const auto r = insn.operands[oi];
                if (k == OperandKind::Reg || k == OperandKind::RegOut || k == OperandKind::RegInOut) {
                    if (!regOk(r)) {
                        res.error = std::format("BytecodeVerifier: register {} out of frame [{}, {}] at offset {}",
                                                r,
                                                minLocal,
                                                maxParam,
                                                insn.offset);
                        return res;
                    }
                } else if (k == OperandKind::RegPair || k == OperandKind::RegOutPair) {
                    if (!regOk(r) || !regOk(r - 1)) {
                        res.error =
                                std::format("BytecodeVerifier: reg pair [{}, {}] out of frame [{}, {}] at offset {}",
                                            r,
                                            r - 1,
                                            minLocal,
                                            maxParam,
                                            insn.offset);
                        return res;
                    }
                } else if (k == OperandKind::RegOutTriple) {
                    if (!regOk(r) || !regOk(r - 2)) {
                        res.error =
                                std::format("BytecodeVerifier: reg triple [{}, {}] out of frame [{}, {}] at offset {}",
                                            r,
                                            r - 2,
                                            minLocal,
                                            maxParam,
                                            insn.offset);
                        return res;
                    }
                } else if ((k == OperandKind::RegList || k == OperandKind::RegOutList) && oi + 1 < insn.operandCount &&
                           insn.operandKinds[oi + 1] == OperandKind::RegCount) {
                    const auto cnt = insn.operands[oi + 1];
                    if (cnt < 0 || (cnt > 0 && (!regOk(r) || !regOk(r - (cnt - 1))))) {
                        res.error = std::format(
                                "BytecodeVerifier: reg list (base={}, count={}) out of frame [{}, {}] at offset {}",
                                r,
                                cnt,
                                minLocal,
                                maxParam,
                                insn.offset);
                        return res;
                    }
                }
            }
        }
    }

    if (const auto& last = decoded->back(); !last.isTerminator() && last.semantic != SemanticOpcode::Jump &&
                                            last.semantic != SemanticOpcode::JumpConstant &&
                                            last.semantic != SemanticOpcode::JumpLoop) {
        res.error = std::format("BytecodeVerifier: bytecode does not end with terminator (ends with {})",
                                IgnitionTable::semanticName(last.semantic));
        return res;
    }

    for (std::size_t i = 0; i + 3 < handlerTableEntries.size(); i += 4) {
        const auto start = static_cast<std::uint32_t>(handlerTableEntries[i]);
        const auto end   = static_cast<std::uint32_t>(handlerTableEntries[i + 1]);
        const auto rawH  = static_cast<std::uint32_t>(handlerTableEntries[i + 2]);
        const auto h4    = rawH >> 4;
        const auto h3    = rawH >> 3;
        const auto h2    = rawH >> 2;
        const bool hOk   = (h4 > 0 && boundaries.contains(h4)) || (h3 > 0 && boundaries.contains(h3)) ||
                           (h2 > 0 && boundaries.contains(h2));
        if (start >= end || end > length || !hOk) {
            res.error = std::format("BytecodeVerifier: invalid handler entry [{}, {}) -> raw=0x{:x}", start, end, rawH);
            return res;
        }
    }

    res.valid = true;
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
        std::mutex                                stateMutex;
        v8::Global<v8::Value>                     targetSfiStrong;
        v8::Global<v8::Value>                     origBytecodeStrong;
        v8::Global<v8::Function>                  origAnchorFn;
        v8::Global<v8::Value>                     origFeedbackMetadataStrong;
        std::uint64_t                             origTrustedDataRaw{0};
        bool                                      targetWasAllowLazy{false};
        std::optional<CarrierAllocation>          activeCarrier;
        std::vector<v8::Global<v8::Value>>        pinnedConstants;
        std::vector<std::shared_ptr<PatchRecord>> patches;

        [[nodiscard]] auto liveOrigBytecode(v8::Isolate* isolate, const V8AbiLayout& abi) const noexcept -> Addr {
            (void) isolate;
            if (!origBytecodeStrong.IsEmpty()) {
                if (const Addr bc = abi.resolveBytecodeFromStrongRoot(V8AbiLayout::readGlobalRaw(origBytecodeStrong));
                    bc != 0) {
                    return bc;
                }
            }
            if (abi.sfiTrustedFunctionDataIsIndirect) {
                if (const Addr fnAddr = V8AbiLayout::readGlobalRaw(origAnchorFn); V8AbiLayout::isHeapObject(fnAddr)) {
                    if (const Addr bc = abi.readSfiBytecodeArray(abi.readJsFunctionSfi(fnAddr)); bc != 0) {
                        return bc;
                    }
                }
                return abi.isValidBytecodeTrustedDataRaw(origTrustedDataRaw)
                               ? abi.resolveTrustedPointerHandle(static_cast<std::uint32_t>(origTrustedDataRaw))
                               : 0;
            }
            return 0;
        }

        [[nodiscard]] auto liveOrigTrustedDataRaw(const v8::Isolate* isolate, const V8AbiLayout& abi) const noexcept
                -> std::uint64_t {
            (void) isolate;
            if (!origBytecodeStrong.IsEmpty()) {
                if (const auto raw =
                            abi.resolveTrustedDataRawFromStrongRoot(V8AbiLayout::readGlobalRaw(origBytecodeStrong));
                    raw != 0) {
                    return raw;
                }
            }
            return abi.isValidBytecodeTrustedDataRaw(origTrustedDataRaw) ? origTrustedDataRaw : 0;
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
    struct CallbackBox {
        Impl*                              self{nullptr};
        std::shared_ptr<std::atomic<bool>> alive;
        v8::Global<v8::External>           weakExt;
    };

    v8::Isolate*                       isolate{nullptr};
    const V8AbiLayout*                 abi{nullptr};
    const IgnitionTable*               table{nullptr};
    V8Deoptimizer*                     deoptimizer{nullptr};
    FunctionTrampolineManager*         trampolineManager{nullptr};
    bool                               initialized{false};
    mutable bool                       dispatchTenured{false};
    std::shared_ptr<std::atomic<bool>> aliveFlag{std::make_shared<std::atomic<bool>>(false)};
    v8::Global<v8::Context>            helperContext;
    v8::Global<v8::Context>            initContext;

    v8::Global<v8::Function> callSiteDispatchFn;
    v8::Global<v8::Function> probeDispatchFn;
    v8::Global<v8::Function> callSiteOrigBridgeFn;
    v8::Global<v8::Function> makeCallSiteOrigWrapperFn;
    v8::Global<v8::String>   lengthKey;

    mutable std::mutex                                              mutex;
    std::atomic<std::uint64_t>                                      nextPatchId{1};
    std::atomic<std::int32_t>                                       nextSiteId{1};
    std::atomic<std::size_t>                                        stateCount{0};
    std::vector<std::shared_ptr<PatchedFunctionState>>              functionStates;
    std::unordered_map<std::uint64_t, std::shared_ptr<PatchRecord>> byPatchId;
    std::vector<std::shared_ptr<StoredPatchOp>>                     sitesById;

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

    void reclaimEmptyStateIfUnused(const std::shared_ptr<PatchedFunctionState>& state) {
        if (!state) {
            return;
        }
        {
            std::lock_guard lock(mutex);
            std::lock_guard stateLock(state->stateMutex);
            if (!state->patches.empty() || state->activeCarrier.has_value()) {
                return;
            }
            const auto erased = std::erase(functionStates, state);
            if (erased == 0) {
                return;
            }
            if (stateCount.load(std::memory_order_acquire) >= erased) {
                stateCount.fetch_sub(erased, std::memory_order_release);
            } else {
                stateCount.store(0, std::memory_order_release);
            }
        }
        std::lock_guard stateLock(state->stateMutex);
        state->targetSfiStrong.Reset();
        state->origBytecodeStrong.Reset();
        state->origAnchorFn.Reset();
        state->origFeedbackMetadataStrong.Reset();
        state->activeCarrier.reset();
        state->pinnedConstants.clear();
    }

    [[nodiscard]] auto findSiteById(const std::int32_t siteId) const -> std::shared_ptr<StoredPatchOp> {
        if (siteId <= 0) {
            return nullptr;
        }
        std::lock_guard lock(mutex);
        const auto      idx = static_cast<std::size_t>(siteId);
        return idx < sitesById.size() ? sitesById[idx] : nullptr;
    }

    static void JsCallSiteOrigCallback(const v8::FunctionCallbackInfo<v8::Value>& info) {
        auto* isolate = info.GetIsolate();
        if (info.Length() < 3 || info[0].IsEmpty() || !info[0]->IsExternal()) {
            return;
        }
        auto* st = static_cast<JsCallSiteOrigState*>(info[0].As<v8::External>()->Value());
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
        const auto* box    = info.Data().IsEmpty() || !info.Data()->IsExternal()
                                     ? nullptr
                                     : static_cast<CallbackBox*>(info.Data().As<v8::External>()->Value());
        const auto  lenKey = (box != nullptr && box->self != nullptr && !box->self->lengthKey.IsEmpty())
                                     ? box->self->lengthKey.Get(isolate)
                                     : v8::String::NewFromUtf8Literal(isolate, "length");

        constexpr std::uint32_t           kStackCap = 16;
        v8::Local<v8::Value>              stackArgs[kStackCap];
        std::vector<v8::Local<v8::Value>> heapArgs;
        v8::Local<v8::Value>*             argPtr = nullptr;
        int                               argLen = 0;
        if (info[2]->IsObject()) {
            const auto           argsObj = info[2].As<v8::Object>();
            v8::Local<v8::Value> lenVal;
            if (argsObj->Get(context, lenKey).ToLocal(&lenVal) && lenVal->IsUint32()) {
                const auto len = lenVal.As<v8::Uint32>()->Value();
                argLen         = static_cast<int>(len);
                if (len <= kStackCap) {
                    for (std::uint32_t i = 0; i < len; ++i) {
                        v8::Local<v8::Value> item;
                        stackArgs[i] = argsObj->Get(context, i).ToLocal(&item)
                                               ? item
                                               : v8::Local<v8::Value>(v8::Undefined(isolate));
                    }
                    argPtr = len > 0 ? stackArgs : nullptr;
                } else {
                    heapArgs.reserve(len);
                    for (std::uint32_t i = 0; i < len; ++i) {
                        v8::Local<v8::Value> item;
                        heapArgs.push_back(argsObj->Get(context, i).ToLocal(&item)
                                                   ? item
                                                   : v8::Local<v8::Value>(v8::Undefined(isolate)));
                    }
                    argPtr = heapArgs.data();
                }
            }
        }
        v8::Local<v8::Value> recv = st->defaultReceiver.IsEmpty() ? v8::Local<v8::Value>(v8::Undefined(isolate))
                                                                  : st->defaultReceiver.Get(isolate);
        if (!info[1].IsEmpty() && !info[1]->IsUndefined()) {
            recv = info[1];
        }
        v8::Local<v8::Value> ret;
        if (st->origCallee.Get(isolate)->Call(context, recv, argLen, argPtr).ToLocal(&ret)) {
            info.GetReturnValue().Set(ret);
        }
    }

    static void CallSiteDispatchCallback(const v8::FunctionCallbackInfo<v8::Value>& info) {
        auto* isolate = info.GetIsolate();
        if (info.Data().IsEmpty() || !info.Data()->IsExternal() || info.Length() < 3) {
            return;
        }
        const auto* box = static_cast<CallbackBox*>(info.Data().As<v8::External>()->Value());
        if (box == nullptr || !box->alive || !box->alive->load(std::memory_order_acquire) || box->self == nullptr ||
            !box->self->initialized) {
            return;
        }
        auto*      self    = box->self;
        const auto context = isolate->GetCurrentContext();
        if (context.IsEmpty()) {
            return;
        }

        const std::int32_t siteId    = info[0]->IsInt32() ? info[0].As<v8::Int32>()->Value() : 0;
        const auto         calleeVal = info[1];
        const auto         receiver  = info[2];

        const int                         argCount  = info.Length() - 3;
        constexpr int                     kStackCap = 16;
        v8::Local<v8::Value>              stackArgs[kStackCap];
        std::vector<v8::Local<v8::Value>> heapArgs;
        v8::Local<v8::Value>*             argPtr = nullptr;
        if (argCount > 0) {
            if (argCount <= kStackCap) {
                for (int i = 0; i < argCount; ++i) {
                    stackArgs[i] = info[3 + i];
                }
                argPtr = stackArgs;
            } else {
                heapArgs.reserve(static_cast<std::size_t>(argCount));
                for (int i = 0; i < argCount; ++i) {
                    heapArgs.push_back(info[3 + i]);
                }
                argPtr = heapArgs.data();
            }
        }

        const auto op = self->findSiteById(siteId);

        if (!calleeVal->IsFunction()) {
            isolate->ThrowException(v8::Exception::TypeError(v8::String::NewFromUtf8Literal(
                    isolate, "CloverJsHook: detoured call-site target is not a function")));
            return;
        }
        const auto origCallee = calleeVal.As<v8::Function>();

        if (!op || op->removed.load(std::memory_order_acquire)) {
            v8::Local<v8::Value> ret;
            if (origCallee->Call(context, receiver, argCount, argPtr).ToLocal(&ret)) {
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
            if (argCount > 0) {
                ctx.args.assign(argPtr, argPtr + argCount);
            }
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
            v8::Local<v8::Value> wrapperArgs[2] = {self->callSiteOrigBridgeFn.Get(isolate), ext};
            v8::Local<v8::Value> origVal;
            if (!self->makeCallSiteOrigWrapperFn.Get(isolate)
                         ->Call(context, v8::Undefined(isolate), 2, wrapperArgs)
                         .ToLocal(&origVal) ||
                !origVal->IsFunction()) {
                return;
            }
            const auto origFn = origVal.As<v8::Function>();
            if (argCount + 1 <= kStackCap + 1) {
                v8::Local<v8::Value> jsStack[kStackCap + 1];
                jsStack[0] = origFn;
                for (int i = 0; i < argCount; ++i) {
                    jsStack[i + 1] = argPtr[i];
                }
                v8::Local<v8::Value> ret;
                if (jsCopy->Call(context, receiver, argCount + 1, jsStack).ToLocal(&ret)) {
                    info.GetReturnValue().Set(ret);
                }
            } else {
                std::vector<v8::Local<v8::Value>> jsArgs;
                jsArgs.reserve(static_cast<std::size_t>(argCount) + 1);
                jsArgs.emplace_back(origFn);
                for (int i = 0; i < argCount; ++i) {
                    jsArgs.push_back(argPtr[i]);
                }
                v8::Local<v8::Value> ret;
                if (jsCopy->Call(context, receiver, static_cast<int>(jsArgs.size()), jsArgs.data()).ToLocal(&ret)) {
                    info.GetReturnValue().Set(ret);
                }
            }
            return;
        }

        v8::Local<v8::Value> ret;
        if (origCallee->Call(context, receiver, argCount, argPtr).ToLocal(&ret)) {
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
        const auto* box = static_cast<CallbackBox*>(info.Data().As<v8::External>()->Value());
        if (box == nullptr || !box->alive || !box->alive->load(std::memory_order_acquire) || box->self == nullptr ||
            !box->self->initialized) {
            return;
        }
        auto*      self    = box->self;
        const auto context = isolate->GetCurrentContext();
        if (context.IsEmpty()) {
            return;
        }
        const std::int32_t siteId = info[0]->IsInt32() ? info[0].As<v8::Int32>()->Value() : 0;
        const auto         op     = self->findSiteById(siteId);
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

    [[nodiscard]] auto findStateBySfiLocked(const Addr sfi) const noexcept -> std::shared_ptr<PatchedFunctionState> {
        for (const auto& st: functionStates) {
            if (st && V8AbiLayout::readGlobalRaw(st->targetSfiStrong) == sfi) {
                return st;
            }
        }
        return nullptr;
    }

    [[nodiscard]] auto recomposeAndCommit(v8::Local<v8::Context>                       context,
                                          const std::shared_ptr<PatchedFunctionState>& state,
                                          const v8::Local<v8::Function>                knownClosure,
                                          const bool deoptExisting) const -> Expected<void> {
        const v8::HandleScope scope(isolate);
        context = resolveContext(context);
        if (context.IsEmpty()) {
            return Unexpected(MakePatchError("BytecodeRewriter: no V8 context available"));
        }
        const v8::Context::Scope ctxScope(context);
        std::lock_guard          stateLock(state->stateMutex);

        const Addr targetSfi = V8AbiLayout::readGlobalRaw(state->targetSfiStrong);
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
                if (deoptExisting) {
                    deoptimizer->drainPendingBaselineInstall(isolate, context);
                    if (const Addr curSfi = V8AbiLayout::readGlobalRaw(state->targetSfiStrong);
                        V8AbiLayout::isHeapObject(curSfi)) {
                        (void) deoptimizer->deoptimizeForFunction(isolate, context, curSfi, true);
                    }
                }
                if (!knownClosure.IsEmpty()) {
                    deoptimizer->resetSingleClosure(V8AbiLayout::unwrapLocal(knownClosure), false);
                }
            }
            if (trampolineManager != nullptr && trampolineManager->isInitialized()) {
                if (const Addr preSfi = V8AbiLayout::readGlobalRaw(state->targetSfiStrong);
                    V8AbiLayout::isHeapObject(preSfi)) {
                    trampolineManager->clearPatchedBaseBytecode(preSfi);
                }
            }
            const Addr liveSfi       = V8AbiLayout::readGlobalRaw(state->targetSfiStrong);
            const bool hasTrampoline = (trampolineManager != nullptr && trampolineManager->isInitialized() &&
                                        trampolineManager->hasActiveTrampoline(liveSfi));
            if (!hasTrampoline && state->activeCarrier.has_value() && V8AbiLayout::isHeapObject(liveSfi)) {
                const Addr curBc = abi->readSfiBytecodeArray(liveSfi);
                if (const Addr prevCarrierBc = state->activeCarrier->liveBytecode(isolate, *abi);
                    prevCarrierBc != 0 && curBc == prevCarrierBc) {
                    if (const std::uint64_t origRaw = state->liveOrigTrustedDataRaw(isolate, *abi);
                        abi->isValidBytecodeTrustedDataRaw(origRaw)) {
                        abi->writeSfiTrustedDataRaw(liveSfi, origRaw);
                    }
                    abi->restoreSfiAllowLazyCompilation(liveSfi, state->targetWasAllowLazy);
                    state->targetWasAllowLazy = false;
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
        bool                               needsTenure          = false;
        bool                               usesDispatchCallback = false;

        auto appendPinnedConstant = [&](const v8::Local<v8::Value> val,
                                        const bool                 alreadyOldSpace = false) -> std::int32_t {
            v8::Global<v8::Value> g(isolate, val);
            if (!alreadyOldSpace && V8AbiLayout::isHeapObject(V8AbiLayout::unwrapLocal(val))) {
                needsTenure = true;
            }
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

        for (std::size_t idx = 0; idx < decoded->size(); ++idx) {
            const auto&         d = (*decoded)[idx];
            SymbolicInstruction s{};
            s.labelId      = nextLabelId++;
            s.origOpIndex  = static_cast<std::int32_t>(idx);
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
            } else if (IsConstantJumpSemantic(s.semantic)) {
                const auto cpIdx = static_cast<std::size_t>(s.operands[0]);
                if (cpIdx < origCpSmis.size() && origCpSmis[cpIdx].has_value()) {
                    const auto rel = *origCpSmis[cpIdx];
                    const auto tgt = static_cast<std::uint32_t>(static_cast<std::int64_t>(s.origOffset) + rel);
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
                if (std::cmp_equal(off, origBcLen)) {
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

                for (const bool requireAfterEnd: {true, false}) {
                    for (const std::uint8_t sh: {std::uint8_t{4}, std::uint8_t{3}, std::uint8_t{2}}) {
                        const auto cand = rawH >> sh;
                        if (cand == 0 || (requireAfterEnd && cand < endOff)) {
                            continue;
                        }
                        if (const auto it = offsetToLabel.find(cand); it != offsetToLabel.end()) {
                            he.handlerShift   = sh;
                            he.handlerLowBits = static_cast<std::int32_t>(rawH & ((1u << sh) - 1u));
                            he.handlerLabel   = it->second;
                            break;
                        }
                    }
                    if (he.handlerLabel >= 0) {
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
            if (s.semantic == SemanticOpcode::SwitchOnSmiNoFeedback ||
                s.semantic == SemanticOpcode::SwitchOnGeneratorState) {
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

        auto findTargetSpan = [&](const StoredPatchOp& op) -> std::optional<std::pair<std::size_t, std::size_t>> {
            if (op.opIndex.has_value()) {
                const auto targetOrigIdx = static_cast<std::int32_t>(*op.opIndex);
                for (std::size_t i = 0; i < insns.size(); ++i) {
                    if (insns[i].origOpIndex == targetOrigIdx) {
                        return std::make_pair(i, i);
                    }
                }
                return std::nullopt;
            }
            if (!op.pattern.empty() && origIr.has_value()) {
                if (const auto spans = SemanticMatcher::findPatternSpans(*origIr, op.pattern);
                    op.occurrence < spans.size()) {
                    const auto& sp      = spans[op.occurrence];
                    const auto  oiFirst = static_cast<std::int32_t>(sp.firstOpIndex);
                    const auto  oiLast  = static_cast<std::int32_t>(sp.lastOpIndex);
                    std::size_t iFirst  = std::numeric_limits<std::size_t>::max();
                    std::size_t iLast   = std::numeric_limits<std::size_t>::max();
                    for (std::size_t i = 0; i < insns.size(); ++i) {
                        if (insns[i].origOpIndex == oiFirst)
                            iFirst = i;
                        if (insns[i].origOpIndex == oiLast)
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
                v8::Local<v8::String> newStr;
                if (!v8::String::NewFromUtf8(isolate,
                                             op->replaceStr.data(),
                                             v8::NewStringType::kInternalized,
                                             static_cast<int>(op->replaceStr.size()))
                             .ToLocal(&newStr)) {
                    return Unexpected(MakePatchError("BytecodeRewriter: failed to create replacement string"));
                }
                const auto pinnedIdx = static_cast<std::int32_t>(newPinnedConstants.size());
                bool       replaced  = false;

                if (op->opIndex.has_value() || !op->pattern.empty()) {
                    const auto sp = findTargetSpan(*op);
                    if (!sp) {
                        return Unexpected(
                                MakePatchError("BytecodeRewriter: selector did not match for ReplaceStringConstant"));
                    }
                    for (std::size_t i = sp->first; i <= sp->second; ++i) {
                        if (insns[i].semantic == SemanticOpcode::LdaConstant) {
                            const auto newIdx =
                                    appendSpec(ConstantSlotSpec{ConstantSlotKind::PinnedConstant, pinnedIdx});
                            insns[i].operands[0] = newIdx;
                            replaced             = true;
                        }
                    }
                } else {
                    std::optional<std::int32_t> newSlot;
                    for (auto& insn: insns) {
                        if (insn.semantic == SemanticOpcode::LdaConstant) {
                            const auto ci = static_cast<std::size_t>(insn.operands[0]);
                            if (ci < origCpStrings.size() && origCpStrings[ci].has_value() &&
                                *origCpStrings[ci] == op->matchStr) {
                                if (!newSlot) {
                                    newSlot = appendSpec(ConstantSlotSpec{ConstantSlotKind::PinnedConstant, pinnedIdx});
                                }
                                insn.operands[0] = *newSlot;
                                replaced         = true;
                            }
                        }
                    }
                }
                if (!replaced) {
                    return Unexpected(MakePatchError(std::format(
                            "BytecodeRewriter: no string constant matched ReplaceStringConstant('{}')", op->matchStr)));
                }
                newPinnedConstants.emplace_back(isolate, newStr);
                break;
            }

            case PatchOpKind::ReplaceNumberConstant: {
                const bool isExactInt = std::isfinite(op->replaceNum) && std::floor(op->replaceNum) == op->replaceNum &&
                                        op->replaceNum >= -1073741824.0 && op->replaceNum <= 1073741823.0;
                const auto replaceInt = static_cast<std::int32_t>(op->replaceNum);

                auto replaceNumberInsn = [&](SymbolicInstruction& insn) {
                    if (isExactInt && replaceInt == 0 && table->opcodeByte(SemanticOpcode::LdaZero)) {
                        insn = MakeSymbolicInstruction(
                                *table, SemanticOpcode::LdaZero, {}, insn.labelId, insn.origOpIndex);
                    } else if (isExactInt && table->opcodeByte(SemanticOpcode::LdaSmi)) {
                        insn = MakeSymbolicInstruction(
                                *table, SemanticOpcode::LdaSmi, {replaceInt}, insn.labelId, insn.origOpIndex);
                    } else {
                        const auto idx = appendPinnedConstant(v8::Number::New(isolate, op->replaceNum), false);
                        insn           = MakeSymbolicInstruction(
                                *table, SemanticOpcode::LdaConstant, {idx}, insn.labelId, insn.origOpIndex);
                    }
                };

                bool replaced = false;
                if (op->opIndex.has_value() || !op->pattern.empty()) {
                    const auto sp = findTargetSpan(*op);
                    if (!sp) {
                        return Unexpected(
                                MakePatchError("BytecodeRewriter: selector did not match for ReplaceNumberConstant"));
                    }
                    for (std::size_t i = sp->first; i <= sp->second; ++i) {
                        if (insns[i].semantic == SemanticOpcode::LdaZero ||
                            insns[i].semantic == SemanticOpcode::LdaSmi ||
                            insns[i].semantic == SemanticOpcode::LdaConstant) {
                            replaceNumberInsn(insns[i]);
                            replaced = true;
                        }
                    }
                } else {
                    std::optional<ConstantSlotSpec> newNumSpec;
                    for (std::size_t ci = 0; ci < origCpNumbers.size(); ++ci) {
                        if (origCpNumbers[ci].has_value() && !origCpSmis[ci].has_value() &&
                            std::abs(*origCpNumbers[ci] - op->matchNum) <= 1e-9) {
                            if (!newNumSpec) {
                                const auto numVal = v8::Number::New(isolate, op->replaceNum);
                                if (V8AbiLayout::isHeapObject(V8AbiLayout::unwrapLocal(numVal))) {
                                    needsTenure = true;
                                }
                                const auto pIdx = static_cast<std::int32_t>(newPinnedConstants.size());
                                newPinnedConstants.emplace_back(isolate, numVal);
                                newNumSpec = ConstantSlotSpec{ConstantSlotKind::PinnedConstant, pIdx};
                            }
                            newCpSpecs[ci]    = *newNumSpec;
                            origCpNumbers[ci] = op->replaceNum;
                            replaced          = true;
                        }
                    }
                    for (auto& insn: insns) {
                        if ((insn.semantic == SemanticOpcode::LdaZero && std::abs(op->matchNum) <= 1e-9) ||
                            (insn.semantic == SemanticOpcode::LdaSmi &&
                             std::abs(static_cast<double>(insn.operands[0]) - op->matchNum) <= 1e-9)) {
                            replaceNumberInsn(insn);
                            replaced = true;
                        }
                    }
                }
                if (!replaced) {
                    return Unexpected(MakePatchError(std::format(
                            "BytecodeRewriter: no numeric constant matched ReplaceNumberConstant({})", op->matchNum)));
                }
                break;
            }

            case PatchOpKind::ForceBranch:
            case PatchOpKind::InvertBranch: {
                std::size_t targetIdx = std::numeric_limits<std::size_t>::max();
                if (op->opIndex.has_value() || !op->pattern.empty()) {
                    const auto sp = findTargetSpan(*op);
                    if (!sp) {
                        return Unexpected(
                                MakePatchError("BytecodeRewriter: selector did not match for Force/InvertBranch"));
                    }
                    for (std::size_t i = sp->first; i <= sp->second; ++i) {
                        if (IsConditionalBranchSemantic(insns[i].semantic)) {
                            targetIdx = i;
                            break;
                        }
                    }
                } else {
                    std::size_t seen = 0;
                    for (std::size_t i = 0; i < insns.size(); ++i) {
                        if (IsConditionalBranchSemantic(insns[i].semantic) && seen++ == op->occurrence) {
                            targetIdx = i;
                            break;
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
                    const auto jmpSem = IsConstantJumpSemantic(insn.semantic) &&
                                                        table->opcodeByte(SemanticOpcode::JumpConstant).has_value()
                                                ? SemanticOpcode::JumpConstant
                                                : SemanticOpcode::Jump;
                    const auto jmpOp  = table->opcodeByte(jmpSem);
                    if (!jmpOp) {
                        return Unexpected(MakePatchError("BytecodeRewriter: Jump opcode not calibrated"));
                    }
                    insn.semantic     = jmpSem;
                    insn.rawOpcode    = *jmpOp;
                    insn.operandKinds = table->describe(*jmpOp).operandKinds;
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
                    insn.operandKinds    = table->describe(*jmpOp).operandKinds;
                    insn.jumpTargetLabel = insns[targetIdx + 1].labelId;
                }
                break;
            }

            case PatchOpKind::FlipBooleanLiteral: {
                auto flipAt = [&](SymbolicInstruction& insn) -> bool {
                    if (insn.semantic == SemanticOpcode::LdaTrue) {
                        insn = MakeSymbolicInstruction(
                                *table, SemanticOpcode::LdaFalse, {}, insn.labelId, insn.origOpIndex);
                        return true;
                    }
                    if (insn.semantic == SemanticOpcode::LdaFalse) {
                        insn = MakeSymbolicInstruction(
                                *table, SemanticOpcode::LdaTrue, {}, insn.labelId, insn.origOpIndex);
                        return true;
                    }
                    return false;
                };
                bool flipped = false;
                if (op->opIndex.has_value() || !op->pattern.empty()) {
                    const auto sp = findTargetSpan(*op);
                    if (!sp) {
                        return Unexpected(
                                MakePatchError("BytecodeRewriter: selector did not match for FlipBooleanLiteral"));
                    }
                    for (std::size_t i = sp->first; i <= sp->second; ++i) {
                        if (flipAt(insns[i])) {
                            flipped = true;
                        }
                    }
                } else {
                    std::size_t seen = 0;
                    for (auto& insn: insns) {
                        if ((insn.semantic == SemanticOpcode::LdaTrue || insn.semantic == SemanticOpcode::LdaFalse) &&
                            (seen++ == op->occurrence)) {
                            flipped = flipAt(insn);
                            break;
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
                        MakeSymbolicInstruction(*table, SemanticOpcode::Jump, {0}, insns[sp->first].labelId, -1);
                skipJmp.jumpTargetLabel = insns[sp->second + 1].labelId;
                insns.insert(insns.begin() + static_cast<std::ptrdiff_t>(sp->first), skipJmp);

                insns[sp->first + 1].labelId = nextLabelId++;
                break;
            }

            case PatchOpKind::DetourCallSite: {
                std::size_t callIdx = std::numeric_limits<std::size_t>::max();
                if (op->opIndex.has_value() || !op->pattern.empty()) {
                    const auto sp = findTargetSpan(*op);
                    if (!sp) {
                        return Unexpected(
                                MakePatchError("BytecodeRewriter: selector did not match for DetourCallSite"));
                    }
                    for (std::size_t i = sp->second + 1; i-- > sp->first;) {
                        if (ExtractCallInfo(insns[i]).valid) {
                            callIdx = i;
                            break;
                        }
                    }
                } else if (!op->matchStr.empty()) {
                    std::size_t seen = 0;
                    for (std::size_t i = 0; i < insns.size(); ++i) {
                        if ((ExtractCallInfo(insns[i]).valid && origIr.has_value() && insns[i].origOpIndex >= 0 &&
                             static_cast<std::size_t>(insns[i].origOpIndex) < origIr->ops.size() &&
                             origIr->ops[static_cast<std::size_t>(insns[i].origOpIndex)].strArg == op->matchStr) &&
                            (seen++ == op->occurrence)) {
                            callIdx = i;
                            break;
                        }
                    }
                } else {
                    std::size_t seen = 0;
                    for (std::size_t i = 0; i < insns.size(); ++i) {
                        if (ExtractCallInfo(insns[i]).valid && seen++ == op->occurrence) {
                            callIdx = i;
                            break;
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
                usesDispatchCallback = true;

                const std::int32_t               preservedLabel = insns[callIdx].labelId;
                const std::int32_t               preservedOrig  = insns[callIdx].origOpIndex;
                std::vector<SymbolicInstruction> seq;
                seq.push_back(MakeSymbolicInstruction(
                        *table, SemanticOpcode::LdaConstant, {cpDispIdx}, preservedLabel, preservedOrig));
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
                usesDispatchCallback = true;

                const std::int32_t origLabel = insns[sp->first].labelId;
                insns[sp->first].labelId     = nextLabelId++;

                std::vector<SymbolicInstruction> seq;
                seq.push_back(MakeSymbolicInstruction(*table, SemanticOpcode::Star, {s2}, origLabel, -1));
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

        std::unordered_set<std::int32_t> claimedConstJumpSlots;
        for (auto& insn: insns) {
            if (IsConstantJumpSemantic(insn.semantic) && insn.jumpTargetLabel >= 0) {
                const auto cpIdx = static_cast<std::int32_t>(insn.operands[0]);
                if (!claimedConstJumpSlots.insert(cpIdx).second) {
                    const auto freshSlot = appendSpec(ConstantSlotSpec{ConstantSlotKind::SmiValue, 0});
                    insn.operands[0]     = freshSlot;
                    claimedConstJumpSlots.insert(freshSlot);
                }
            }
        }

        if (needsTenure || (usesDispatchCallback && !dispatchTenured)) {
            isolate->LowMemoryNotification();
            dispatchTenured = true;
        }

        std::unordered_map<std::int32_t, std::uint32_t> labelToNewOffset;
        bool                                            converged = false;
        for (int iter = 0; iter < 16; ++iter) {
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
                if (static_cast<std::uint8_t>(*minSc) > static_cast<std::uint8_t>(insn.scale)) {
                    insn.scale = *minSc;
                    changed    = true;
                }
            }
            if (!changed) {
                converged = true;
                break;
            }
        }
        if (!converged) {
            return Unexpected(MakePatchError("BytecodeRewriter: jump scale layout failed to converge"));
        }

        for (const auto& insn: insns) {
            if (IsConstantJumpSemantic(insn.semantic) && insn.jumpTargetLabel >= 0) {
                const auto it = labelToNewOffset.find(insn.jumpTargetLabel);
                if (it == labelToNewOffset.end()) {
                    return Unexpected(MakePatchError("BytecodeRewriter: unresolved constant jump target label"));
                }
                const auto rel   = static_cast<std::int32_t>(it->second) - static_cast<std::int32_t>(insn.newOffset);
                const auto cpIdx = static_cast<std::size_t>(insn.operands[0]);
                if (cpIdx >= newCpSpecs.size()) {
                    return Unexpected(MakePatchError("BytecodeRewriter: constant jump CP index out of bounds"));
                }
                newCpSpecs[cpIdx] = ConstantSlotSpec{ConstantSlotKind::SmiValue, rel};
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
        const auto                  carrierCtx = resolveHelperContext(context);
        Expected<CarrierAllocation> carrierRes = Unexpected(MakePatchError("uninitialized"));
        {
            const v8::Context::Scope carrierScope(carrierCtx);
            carrierRes = AllocateCarrierBytecode(isolate,
                                                 carrierCtx,
                                                 *abi,
                                                 arity,
                                                 static_cast<std::int32_t>(finalBytes.size()),
                                                 static_cast<std::int32_t>(newCpSpecs.size()),
                                                 static_cast<std::int32_t>(remappedHandlers.size() * 4));
        }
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
        for (auto i = static_cast<std::int32_t>(newCpSpecs.size()); i < carrierRes->allocatedCpLen; ++i) {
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

        const Addr          preLiveSfi = V8AbiLayout::readGlobalRaw(state->targetSfiStrong);
        const std::uint64_t newDataRaw = carrierRes->liveTrustedDataRaw(isolate, *abi);
        const Addr          preOrigFm  = V8AbiLayout::readGlobalRaw(state->origFeedbackMetadataStrong);
        if (!abi->isValidBytecodeTrustedDataRaw(newDataRaw)) {
            return Unexpected(MakePatchError("BytecodeRewriter: carrier BytecodeArray handle became invalid"));
        }

        state->activeCarrier.emplace(std::move(*carrierRes));
        state->pinnedConstants = std::move(newPinnedConstants);

        if (trampolineManager != nullptr && trampolineManager->isInitialized()) {
            const v8::Local<v8::Value> bcRef = state->activeCarrier->bytecodeStrong.IsEmpty()
                                                       ? v8::Local<v8::Value>{}
                                                       : state->activeCarrier->bytecodeStrong.Get(isolate);
            trampolineManager->setPatchedBaseBytecode(preLiveSfi, bcRef, newDataRaw, preOrigFm);
        }

        const Addr          liveSfi            = V8AbiLayout::readGlobalRaw(state->targetSfiStrong);
        const Addr          liveNewBc          = state->activeCarrier->liveBytecode(isolate, *abi);
        const std::uint64_t liveDataRaw        = state->activeCarrier->liveTrustedDataRaw(isolate, *abi);
        const Addr          origFm             = V8AbiLayout::readGlobalRaw(state->origFeedbackMetadataStrong);
        const bool          hasTrampolineOnSfi = (trampolineManager != nullptr && trampolineManager->isInitialized() &&
                                                  trampolineManager->hasActiveTrampoline(liveSfi));
        if (!hasTrampolineOnSfi && V8AbiLayout::isHeapObject(liveSfi) &&
            abi->isValidBytecodeTrustedDataRaw(liveDataRaw)) {
            abi->writeSfiTrustedDataRaw(liveSfi, liveDataRaw);
            if (abi->pinSfiAgainstBytecodeFlushing(liveSfi)) {
                state->targetWasAllowLazy = true;
            }
            if (deoptimizer != nullptr) {
                deoptimizer->pinFunction(
                        liveSfi, abi->sfiTrustedFunctionDataIsIndirect ? liveDataRaw : 0, liveNewBc, origFm);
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

    mImpl->isolate           = isolate;
    mImpl->abi               = abi;
    mImpl->table             = table;
    mImpl->deoptimizer       = deoptimizer;
    mImpl->trampolineManager = trampolineManager;
    mImpl->aliveFlag         = std::make_shared<std::atomic<bool>>(false);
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

    v8::Local<v8::Function> csFn;
    v8::Local<v8::Function> prFn;
    v8::Local<v8::Function> csOrigBridgeFn;
    v8::Local<v8::Value>    makeWrapperVal;
    if (!v8::Function::New(helperCtx, &Impl::CallSiteDispatchCallback, ext, 3, v8::ConstructorBehavior::kThrow)
                 .ToLocal(&csFn) ||
        !v8::Function::New(helperCtx, &Impl::ProbeDispatchCallback, ext, 2, v8::ConstructorBehavior::kThrow)
                 .ToLocal(&prFn) ||
        !v8::Function::New(helperCtx, &Impl::JsCallSiteOrigCallback, ext, 3, v8::ConstructorBehavior::kThrow)
                 .ToLocal(&csOrigBridgeFn) ||
        !EvalEagerScript(
                 isolate,
                 helperCtx,
                 R"JS((function(bridgeFn, ext){ "use strict"; return function(){ return bridgeFn(ext, this, arguments); }; }))JS")
                 .ToLocal(&makeWrapperVal) ||
        !makeWrapperVal->IsFunction()) {
        return Unexpected(MakePatchError("BytecodeRewriter: failed to create dispatch callbacks"));
    }

    mImpl->callSiteDispatchFn.Reset(isolate, csFn);
    mImpl->probeDispatchFn.Reset(isolate, prFn);
    mImpl->callSiteOrigBridgeFn.Reset(isolate, csOrigBridgeFn);
    mImpl->makeCallSiteOrigWrapperFn.Reset(isolate, makeWrapperVal.As<v8::Function>());
    mImpl->lengthKey.Reset(
            isolate, v8::String::NewFromUtf8(isolate, "length", v8::NewStringType::kInternalized, 6).ToLocalChecked());

    if (promoteNow) {
        isolate->LowMemoryNotification();
        mImpl->dispatchTenured = true;
    } else {
        mImpl->dispatchTenured = false;
    }

    if (trampolineManager != nullptr) {
        auto* implPtr = mImpl.get();
        auto  alive   = mImpl->aliveFlag;
        trampolineManager->setPatchedBaseResolver(
                [implPtr, alive](const Addr sfi) -> std::optional<FunctionTrampolineManager::PatchedBaseSnapshot> {
                    if (!alive->load(std::memory_order_acquire) || implPtr == nullptr || !implPtr->initialized ||
                        implPtr->stateCount.load(std::memory_order_acquire) == 0) {
                        return std::nullopt;
                    }
                    std::shared_ptr<PatchedFunctionState> st;
                    {
                        std::lock_guard lock(implPtr->mutex);
                        st = implPtr->findStateBySfiLocked(sfi);
                    }
                    if (!st) {
                        return std::nullopt;
                    }
                    std::lock_guard                                stateLock(st->stateMutex);
                    FunctionTrampolineManager::PatchedBaseSnapshot snap{};
                    snap.origBytecode         = st->liveOrigBytecode(implPtr->isolate, *implPtr->abi);
                    snap.origTrustedDataRaw   = st->liveOrigTrustedDataRaw(implPtr->isolate, *implPtr->abi);
                    snap.origFeedbackMetadata = V8AbiLayout::readGlobalRaw(st->origFeedbackMetadataStrong);
                    if (st->activeCarrier.has_value()) {
                        snap.patchedBytecode = st->activeCarrier->liveBytecode(implPtr->isolate, *implPtr->abi);
                        snap.patchedTrustedDataRaw =
                                st->activeCarrier->liveTrustedDataRaw(implPtr->isolate, *implPtr->abi);
                    }
                    return snap;
                });
    }

    mImpl->aliveFlag->store(true, std::memory_order_release);
    mImpl->initialized = true;
    return {};
}

void BytecodeRewriter::shutdown() noexcept {
    if (!mImpl || !mImpl->initialized) {
        return;
    }
    mImpl->aliveFlag->store(false, std::memory_order_release);
    if (mImpl->trampolineManager != nullptr) {
        mImpl->trampolineManager->setPatchedBaseResolver(nullptr);
    }
    std::vector<std::shared_ptr<PatchedFunctionState>> states;
    {
        std::lock_guard lock(mImpl->mutex);
        states.swap(mImpl->functionStates);
        mImpl->stateCount.store(0, std::memory_order_release);
        mImpl->byPatchId.clear();
        mImpl->sitesById.clear();
    }
    if (mImpl->isolate != nullptr) {
        const v8::HandleScope scope(mImpl->isolate);
        const auto            ctx = mImpl->resolveContext({});
        std::vector<Addr>     restoredSfis;
        restoredSfis.reserve(states.size());
        for (const auto& st: states) {
            if (!st)
                continue;
            std::lock_guard stateLock(st->stateMutex);
            if (!st->targetSfiStrong.IsEmpty() && mImpl->abi != nullptr) {
                const Addr sfi = V8AbiLayout::readGlobalRaw(st->targetSfiStrong);
                if (mImpl->trampolineManager != nullptr && mImpl->trampolineManager->isInitialized() &&
                    V8AbiLayout::isHeapObject(sfi)) {
                    mImpl->trampolineManager->clearPatchedBaseBytecode(sfi);
                }
                const Addr liveSfi = V8AbiLayout::readGlobalRaw(st->targetSfiStrong);
                const Addr origBc  = st->liveOrigBytecode(mImpl->isolate, *mImpl->abi);
                const Addr carBc   = st->activeCarrier.has_value()
                                             ? st->activeCarrier->liveBytecode(mImpl->isolate, *mImpl->abi)
                                             : 0;
                if (V8AbiLayout::isHeapObject(liveSfi) && V8AbiLayout::isHeapObject(origBc) && carBc != 0 &&
                    mImpl->abi->readSfiBytecodeArray(liveSfi) == carBc) {
                    if (const std::uint64_t origRaw = st->liveOrigTrustedDataRaw(mImpl->isolate, *mImpl->abi);
                        mImpl->abi->isValidBytecodeTrustedDataRaw(origRaw)) {
                        mImpl->abi->writeSfiTrustedDataRaw(liveSfi, origRaw);
                    }
                    mImpl->abi->restoreSfiAllowLazyCompilation(liveSfi, st->targetWasAllowLazy);
                    st->targetWasAllowLazy = false;
                    if (mImpl->deoptimizer != nullptr) {
                        mImpl->deoptimizer->unpinFunction(liveSfi);
                    }
                    restoredSfis.push_back(liveSfi);
                }
            }
        }
        if (mImpl->deoptimizer != nullptr && !restoredSfis.empty() && !ctx.IsEmpty()) {
            const v8::Context::Scope ctxScope(ctx);
            (void) mImpl->deoptimizer->deoptimizeForFunctions(mImpl->isolate, ctx, restoredSfis, true, false);
        }
        for (auto& st: states) {
            if (!st)
                continue;
            std::lock_guard stateLock(st->stateMutex);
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
    mImpl->helperContext.Reset();
    mImpl->initContext.Reset();
    mImpl->callSiteDispatchFn.Reset();
    mImpl->probeDispatchFn.Reset();
    mImpl->callSiteOrigBridgeFn.Reset();
    mImpl->makeCallSiteOrigWrapperFn.Reset();
    mImpl->lengthKey.Reset();
    mImpl->dispatchTenured = false;
    mImpl->initialized     = false;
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
        if (origBc == 0 || !mImpl->abi->isValidBytecodeTrustedDataRaw(origTrustedDataRaw)) {
            return Unexpected(MakePatchError("BytecodeRewriter::addPatch: target SFI has no BytecodeArray"));
        }

        const bool pinnedLazy = mImpl->abi->pinSfiAgainstBytecodeFlushing(curSfi);
        bool       pinOwned   = false;
        struct PatchPinRollback {
            const V8AbiLayout*   abi;
            v8::Local<v8::Value> sfiHandle;
            bool                 wasLazy;
            bool*                owned;
            ~PatchPinRollback() {
                if (wasLazy && !*owned) {
                    abi->restoreSfiAllowLazyCompilation(V8AbiLayout::unwrapLocal(sfiHandle), true);
                }
            }
        } pinRollback{mImpl->abi, targetSfiHandle, pinnedLazy, &pinOwned};

        v8::Local<v8::Value> origFmHandle;
        if (origFm != 0) {
            origFmHandle = V8AbiLayout::wrapAddress(mImpl->isolate, origFm);
        }

        auto newState                = std::make_shared<PatchedFunctionState>();
        newState->origTrustedDataRaw = origTrustedDataRaw;
        newState->targetWasAllowLazy = pinnedLazy;
        if (const auto bcRoot = mImpl->abi->makeBytecodeStrongRoot(mImpl->isolate, origBc); !bcRoot.IsEmpty()) {
            newState->origBytecodeStrong.Reset(mImpl->isolate, bcRoot);
        }
        if (mImpl->abi->sfiTrustedFunctionDataIsIndirect && newState->origBytecodeStrong.IsEmpty()) {
            std::uint16_t arity = mImpl->abi->readSfiFormalParamCount(curSfi);
            if (const std::int32_t bcParams = mImpl->abi->readBytecodeParameterCount(origBc); bcParams >= 1) {
                arity = static_cast<std::uint16_t>(bcParams - 1);
            }
            const auto                         anchorCtx = mImpl->resolveHelperContext(context);
            Expected<v8::Global<v8::Function>> anchorRes = Unexpected(MakePatchError("uninitialized"));
            {
                const v8::Context::Scope anchorScope(anchorCtx);
                anchorRes =
                        CreateOriginalBytecodeAnchor(mImpl->isolate, anchorCtx, *mImpl->abi, arity, origTrustedDataRaw);
            }
            if (!anchorRes) {
                return Unexpected(anchorRes.error());
            }
            newState->origAnchorFn = std::move(*anchorRes);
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
        } else if (pinnedLazy) {
            state->targetWasAllowLazy = true;
        }
        pinOwned = true;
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
            const auto      idx = static_cast<std::size_t>(op->siteId);
            if (mImpl->sitesById.size() <= idx) {
                mImpl->sitesById.resize(idx + 1);
            }
            mImpl->sitesById[idx] = op;
        }
        rec->ops.push_back(std::move(op));
    }

    {
        std::lock_guard stateLock(state->stateMutex);
        state->patches.push_back(rec);
    }
    if (plan.enabled) {
        if (auto res = mImpl->recomposeAndCommit(context, state, knownClosure, deoptExisting); !res) {
            {
                std::lock_guard stateLock(state->stateMutex);
                std::erase(state->patches, rec);
            }
            std::lock_guard lock(mImpl->mutex);
            for (const auto sid: registeredSites) {
                if (const auto idx = static_cast<std::size_t>(sid); idx < mImpl->sitesById.size()) {
                    mImpl->sitesById[idx].reset();
                }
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
            if (rec) {
                if (const Addr sfi = V8AbiLayout::readGlobalRaw(rec->targetSfiStrong); V8AbiLayout::isHeapObject(sfi)) {
                    state = mImpl->findStateBySfiLocked(sfi);
                }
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
            if (rec) {
                if (const Addr sfi = V8AbiLayout::readGlobalRaw(rec->targetSfiStrong); V8AbiLayout::isHeapObject(sfi)) {
                    state = mImpl->findStateBySfiLocked(sfi);
                }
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
                if (op && op->siteId > 0) {
                    const auto idx = static_cast<std::size_t>(op->siteId);
                    if (idx < mImpl->sitesById.size()) {
                        mImpl->sitesById[idx].reset();
                    }
                }
            }
            if (const Addr sfi = V8AbiLayout::readGlobalRaw(rec->targetSfiStrong); V8AbiLayout::isHeapObject(sfi)) {
                state = mImpl->findStateBySfiLocked(sfi);
            }
        }
    }
    if (!rec) {
        return {};
    }
    rec->enabled.store(false, std::memory_order_release);
    rec->removed.store(true, std::memory_order_release);
    if (state) {
        bool becameEmpty = false;
        {
            std::lock_guard stateLock(state->stateMutex);
            std::erase(state->patches, rec);
            becameEmpty = state->patches.empty();
        }
        (void) mImpl->recomposeAndCommit(context, state, {}, true);
        if (becameEmpty) {
            mImpl->reclaimEmptyStateIfUnused(state);
        }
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
