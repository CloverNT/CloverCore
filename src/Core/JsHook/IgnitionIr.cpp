#include <CloverNT/Core/JsHook/IgnitionIr.hpp>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <format>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace CloverNT::Core::JsHook {

namespace {

    using Addr = v8::internal::Address;

    [[nodiscard]] auto MakeIrError(std::string message) -> Error {
        return Error{
                .category = ErrorCategory::System,
                .code     = static_cast<std::int32_t>(CommonErrorCode::OperationFailed),
                .message  = std::move(message),
        };
    }

    void AppendUniqueString(std::vector<std::string>& vec, const std::string_view value) {
        if (value.empty()) {
            return;
        }
        if (std::ranges::find(vec, value) == vec.end()) {
            vec.emplace_back(value);
        }
    }

    void AppendUniqueNumber(std::vector<double>& vec, const double value) {
        if (!std::isfinite(value)) {
            return;
        }
        for (const double existing: vec) {
            if (std::abs(existing - value) <= 1e-9) {
                return;
            }
        }
        vec.push_back(value);
    }

    void AppendUniqueAddr(std::vector<Addr>& vec, const Addr value) {
        if (value == 0) {
            return;
        }
        if (std::ranges::find(vec, value) == vec.end()) {
            vec.push_back(value);
        }
    }

    [[nodiscard]] auto FastReadString(v8::Isolate* isolate, const V8AbiLayout& abi, const Addr elem)
            -> std::optional<std::string> {
        V8AbiLayout::StringViewSpan span{};
        if (abi.tryViewFlatString(isolate, elem, span) && span.oneByte != nullptr) {
            bool asciiOnly = true;
            for (std::size_t i = 0; i < span.length; ++i) {
                if (span.oneByte[i] >= 0x80u) {
                    asciiOnly = false;
                    break;
                }
            }
            if (asciiOnly) {
                return std::string(reinterpret_cast<const char*>(span.oneByte), span.length);
            }
        }
        return abi.tryReadString(isolate, elem);
    }

    void ExtractBoilerplateStrings(v8::Isolate*              isolate,
                                   const V8AbiLayout&        abi,
                                   const Addr                boilerplateObj,
                                   std::vector<std::string>& outKeys,
                                   std::vector<std::string>& outAllStrings,
                                   std::vector<double>&      outNumbers) {
        if (!V8AbiLayout::isHeapObject(boilerplateObj)) {
            return;
        }
        if (abi.instanceTypeObjectBoilerplate != 0 &&
            abi.readInstanceTypeFast(boilerplateObj) != abi.instanceTypeObjectBoilerplate) {
            return;
        }
        const std::int32_t elemCount = abi.readObjectBoilerplateElementCount(boilerplateObj);
        if (elemCount < 2) {
            return;
        }
        const auto tagged = static_cast<std::int32_t>(abi.taggedSize);
        for (std::int32_t idx = 0; idx + 1 < elemCount; idx += 2) {
            const Addr kElem = abi.readTaggedMain(boilerplateObj, abi.objectBoilerplateElementsOffset + idx * tagged);
            if (const auto ks = FastReadString(isolate, abi, kElem)) {
                AppendUniqueString(outKeys, *ks);
                AppendUniqueString(outAllStrings, *ks);
            }
            const Addr vElem =
                    abi.readTaggedMain(boilerplateObj, abi.objectBoilerplateElementsOffset + (idx + 1) * tagged);
            if (const auto vs = FastReadString(isolate, abi, vElem)) {
                AppendUniqueString(outAllStrings, *vs);
            } else if (const auto vn = abi.tryReadNumber(isolate, vElem)) {
                AppendUniqueNumber(outNumbers, *vn);
            }
        }
    }

    [[nodiscard]] bool ContainsNumber(const std::vector<double>& haystack, const double needle) noexcept {
        for (const double v: haystack) {
            if (std::abs(v - needle) <= 1e-9) {
                return true;
            }
        }
        return false;
    }

    [[nodiscard]] bool OpMatchesStep(const IrOp& op, const IrPatternStep& step) noexcept {
        if (step.kind != IrKind::Any && op.kind != step.kind) {
            return false;
        }
        if (!step.strArg.empty() && op.strArg != step.strArg) {
            return false;
        }
        if (step.numArg.has_value()) {
            if (!op.numArg.has_value() || std::abs(*op.numArg - *step.numArg) > 1e-9) {
                return false;
            }
        }
        if (step.arity >= 0 && op.arity != step.arity) {
            return false;
        }
        return true;
    }

    bool MatchPatternMemo(const std::vector<IrOp>&          ops,
                          const std::vector<IrPatternStep>& pat,
                          const std::size_t                 opIdx,
                          const std::size_t                 patIdx,
                          std::vector<std::uint8_t>&        failedMemo,
                          std::size_t&                      outEndIdx) {
        if (patIdx == pat.size()) {
            outEndIdx = opIdx > 0 ? opIdx - 1 : 0;
            return true;
        }
        const std::size_t memoKey = opIdx * pat.size() + patIdx;
        if (failedMemo[memoKey] != 0) {
            return false;
        }
        const auto& step = pat[patIdx];
        if (step.isWildcardGap) {
            std::uint32_t semanticSkipped = 0;
            for (std::size_t cur = opIdx; cur <= ops.size(); ++cur) {
                if (semanticSkipped >= step.minSkip &&
                    MatchPatternMemo(ops, pat, cur, patIdx + 1, failedMemo, outEndIdx)) {
                    return true;
                }
                if (cur == ops.size()) {
                    break;
                }
                if (ops[cur].kind != IrKind::Other) {
                    if (++semanticSkipped > step.maxSkip) {
                        break;
                    }
                }
            }
            failedMemo[memoKey] = 1;
            return false;
        }
        if (opIdx >= ops.size() || !OpMatchesStep(ops[opIdx], step)) {
            failedMemo[memoKey] = 1;
            return false;
        }
        if (MatchPatternMemo(ops, pat, opIdx + 1, patIdx + 1, failedMemo, outEndIdx)) {
            return true;
        }
        failedMemo[memoKey] = 1;
        return false;
    }

    [[nodiscard]] bool HasPatternMatch(const FunctionIr& fn, const std::vector<IrPatternStep>& pattern) {
        if (pattern.empty()) {
            return true;
        }
        if (fn.ops.empty()) {
            return false;
        }
        std::vector<std::uint8_t> failedMemo((fn.ops.size() + 1) * pattern.size(), 0);
        for (std::size_t i = 0; i < fn.ops.size(); ++i) {
            if (std::size_t endIdx = 0;
                MatchPatternMemo(fn.ops, pattern, i, 0, failedMemo, endIdx) && endIdx < fn.ops.size()) {
                return true;
            }
        }
        return false;
    }

    struct RegisterCalleeMap {
        std::vector<std::pair<std::int64_t, std::string_view>> entries;

        [[nodiscard]] auto get(const std::int64_t reg) const noexcept -> std::string_view {
            for (const auto& [k, v]: entries) {
                if (k == reg) {
                    return v;
                }
            }
            return {};
        }

        void set(const std::int64_t reg, const std::string_view val) {
            if (val.empty()) {
                erase(reg);
                return;
            }
            for (auto& [k, v]: entries) {
                if (k == reg) {
                    v = val;
                    return;
                }
            }
            entries.emplace_back(reg, val);
        }

        void erase(const std::int64_t reg) noexcept {
            for (std::size_t i = 0; i < entries.size(); ++i) {
                if (entries[i].first == reg) {
                    entries[i] = entries.back();
                    entries.pop_back();
                    return;
                }
            }
        }
    };

} // namespace

auto IgnitionIrLifter::irKindName(const IrKind kind) noexcept -> std::string_view {
    switch (kind) {
    case IrKind::Any:
        return "Any";
    case IrKind::LoadConstString:
        return "LoadConstString";
    case IrKind::LoadConstNumber:
        return "LoadConstNumber";
    case IrKind::LoadLiteral:
        return "LoadLiteral";
    case IrKind::GetProperty:
        return "GetProp";
    case IrKind::SetProperty:
        return "SetProp";
    case IrKind::GetKeyed:
        return "GetKeyed";
    case IrKind::SetKeyed:
        return "SetKeyed";
    case IrKind::GetGlobal:
        return "GetGlobal";
    case IrKind::SetGlobal:
        return "SetGlobal";
    case IrKind::GetContext:
        return "GetContext";
    case IrKind::SetContext:
        return "SetContext";
    case IrKind::CreateClosure:
        return "CreateClosure";
    case IrKind::CreateObject:
        return "CreateObject";
    case IrKind::CreateArray:
        return "CreateArray";
    case IrKind::CreateRegExp:
        return "CreateRegExp";
    case IrKind::CallMethod:
        return "CallMethod";
    case IrKind::CallDirect:
        return "CallDirect";
    case IrKind::CallSpread:
        return "CallSpread";
    case IrKind::Construct:
        return "Construct";
    case IrKind::Branch:
        return "Branch";
    case IrKind::BranchIfTrue:
        return "BranchIfTrue";
    case IrKind::BranchIfFalse:
        return "BranchIfFalse";
    case IrKind::BranchIfNull:
        return "BranchIfNull";
    case IrKind::BranchIfUndefined:
        return "BranchIfUndefined";
    case IrKind::JumpLoop:
        return "JumpLoop";
    case IrKind::Switch:
        return "Switch";
    case IrKind::TestEq:
        return "TestEq";
    case IrKind::TestStrictEq:
        return "TestStrictEq";
    case IrKind::TestCompare:
        return "TestCompare";
    case IrKind::BinOp:
        return "BinOp";
    case IrKind::UnaryOp:
        return "UnaryOp";
    case IrKind::Return:
        return "Return";
    case IrKind::Throw:
        return "Throw";
    case IrKind::AsyncOp:
        return "AsyncOp";
    case IrKind::GeneratorOp:
        return "GeneratorOp";
    case IrKind::Other:
        return "Other";
    }
    return "Other";
}

auto IgnitionIrLifter::lift(v8::Isolate*         isolate,
                            const V8AbiLayout&   abi,
                            const IgnitionTable& table,
                            const Addr           sfi,
                            const Addr           overrideBytecode) -> Expected<FunctionIr> {
    if (isolate == nullptr || !abi.valid || !table.isValid() || !V8AbiLayout::isHeapObject(sfi)) {
        return Unexpected(MakeIrError("IgnitionIrLifter::lift: invalid arguments"));
    }

    const Addr bc = V8AbiLayout::isHeapObject(overrideBytecode) ? overrideBytecode : abi.readSfiBytecodeArray(sfi);
    if (bc == 0) {
        return Unexpected(MakeIrError("IgnitionIrLifter::lift: SFI has no compiled BytecodeArray"));
    }

    const std::int32_t  bcLen = abi.readBytecodeLength(bc);
    const std::uint8_t* bcPtr = abi.readBytecodeBytes(bc);
    if (bcLen <= 0 || bcPtr == nullptr) {
        return Unexpected(MakeIrError("IgnitionIrLifter::lift: empty or unreadable BytecodeArray"));
    }

    auto decoded = table.decodeAll(bcPtr, static_cast<std::uint32_t>(bcLen));
    if (!decoded) {
        return Unexpected(decoded.error());
    }

    FunctionIr fn{};
    fn.sfi          = sfi;
    fn.bytecode     = bc;
    fn.bytecodeSize = static_cast<std::uint32_t>(bcLen);
    fn.arity        = abi.readSfiFormalParamCount(sfi);
    fn.script       = abi.readSfiScript(sfi);
    if (fn.script != 0) {
        fn.scriptName = abi.readScriptName(isolate, fn.script);
    }

    if (abi.sfiFlagsOffset >= 0 && abi.sfiFlagKindMask != 0) {
        const auto flags    = V8AbiLayout::readRaw<std::uint32_t>(sfi, abi.sfiFlagsOffset);
        const auto kind     = (flags & abi.sfiFlagKindMask) >> abi.sfiFlagKindShift;
        fn.isStrict         = (flags & abi.sfiFlagStrictMask) != 0;
        fn.isArrow          = abi.isArrowKind(kind);
        fn.isAsync          = abi.isAsyncKind(kind);
        fn.isGenerator      = abi.isGeneratorKind(kind);
        fn.isAsyncGenerator = abi.isAsyncGeneratorKind(kind);
    }

    const Addr                              cp    = abi.readBytecodeConstantPool(bc);
    const std::int32_t                      cpLen = cp != 0 ? abi.readConstantPoolLength(cp) : 0;
    const auto                              cpCnt = static_cast<std::size_t>(std::max<std::int32_t>(0, cpLen));
    std::vector<Addr>                       cpRaw(cpCnt);
    std::vector<std::optional<std::string>> cpStr(cpCnt);
    std::vector<std::optional<double>>      cpNum(cpCnt);
    std::vector<std::vector<std::string>>   cpBoilerplateKeys(cpCnt);
    for (std::int32_t i = 0; i < cpLen; ++i) {
        const auto idx  = static_cast<std::size_t>(i);
        const Addr elem = abi.readConstantPoolElement(cp, i);
        cpRaw[idx]      = elem;
        if (auto s = FastReadString(isolate, abi, elem)) {
            AppendUniqueString(fn.strings, *s);
            cpStr[idx] = std::move(*s);
        } else if (const auto n = abi.tryReadNumber(isolate, elem)) {
            AppendUniqueNumber(fn.numbers, *n);
            cpNum[idx] = *n;
        } else if (V8AbiLayout::isHeapObject(elem)) {
            if (const auto itype = abi.readInstanceTypeFast(elem);
                abi.instanceTypeSfi != 0 && itype == abi.instanceTypeSfi) {
                AppendUniqueAddr(fn.childSfis, elem);
            } else if (abi.instanceTypeObjectBoilerplate != 0 && itype == abi.instanceTypeObjectBoilerplate) {
                ExtractBoilerplateStrings(isolate, abi, elem, cpBoilerplateKeys[idx], fn.strings, fn.numbers);
            }
        }
    }

    auto cpElemAt = [&](const std::int64_t idx) noexcept -> Addr {
        return (idx >= 0 && static_cast<std::size_t>(idx) < cpRaw.size()) ? cpRaw[static_cast<std::size_t>(idx)] : 0;
    };
    auto cpStrAt = [&](const std::int64_t idx) noexcept -> std::string_view {
        if (idx >= 0 && static_cast<std::size_t>(idx) < cpStr.size() && cpStr[static_cast<std::size_t>(idx)]) {
            return *cpStr[static_cast<std::size_t>(idx)];
        }
        return {};
    };
    auto cpNumAt = [&](const std::int64_t idx) noexcept -> std::optional<double> {
        if (idx >= 0 && static_cast<std::size_t>(idx) < cpNum.size()) {
            return cpNum[static_cast<std::size_t>(idx)];
        }
        return std::nullopt;
    };
    auto cpTargetAt = [&](const std::uint32_t insnOff,
                          const std::int64_t  idx) noexcept -> std::optional<std::uint32_t> {
        if (const auto delta = cpNumAt(idx); delta.has_value()) {
            const auto target = static_cast<std::int64_t>(insnOff) + static_cast<std::int64_t>(*delta);
            if (target >= 0 && target <= static_cast<std::int64_t>(bcLen)) {
                return static_cast<std::uint32_t>(target);
            }
        }
        return std::nullopt;
    };

    RegisterCalleeMap regCalleeName;
    std::string_view  accCalleeName;

    fn.ops.reserve(decoded->size());
    for (const auto& insn: *decoded) {
        IrOp op{};
        op.bcOffset    = insn.offset;
        op.bcLength    = insn.byteLength;
        op.rawSemantic = insn.semantic;
        op.rawOpcode   = insn.rawOpcode;

        switch (insn.semantic) {
        case SemanticOpcode::LdaConstant: {
            op.constPoolIndex = static_cast<std::int32_t>(insn.operands[0]);
            if (const auto s = cpStrAt(insn.operands[0]); !s.empty()) {
                op.kind   = IrKind::LoadConstString;
                op.strArg = std::string(s);
            } else if (const auto n = cpNumAt(insn.operands[0])) {
                op.kind   = IrKind::LoadConstNumber;
                op.numArg = *n;
            } else {
                op.kind = IrKind::LoadLiteral;
            }
            accCalleeName = {};
            break;
        }
        case SemanticOpcode::LdaSmi:
            op.kind   = IrKind::LoadConstNumber;
            op.numArg = static_cast<double>(insn.operands[0]);
            AppendUniqueNumber(fn.numbers, *op.numArg);
            accCalleeName = {};
            break;
        case SemanticOpcode::LdaZero:
            op.kind   = IrKind::LoadConstNumber;
            op.numArg = 0.0;
            AppendUniqueNumber(fn.numbers, 0.0);
            accCalleeName = {};
            break;
        case SemanticOpcode::LdaTrue:
            op.kind       = IrKind::LoadLiteral;
            op.strArg     = "true";
            accCalleeName = {};
            break;
        case SemanticOpcode::LdaFalse:
            op.kind       = IrKind::LoadLiteral;
            op.strArg     = "false";
            accCalleeName = {};
            break;
        case SemanticOpcode::LdaNull:
            op.kind       = IrKind::LoadLiteral;
            op.strArg     = "null";
            accCalleeName = {};
            break;
        case SemanticOpcode::LdaUndefined:
            op.kind       = IrKind::LoadLiteral;
            op.strArg     = "undefined";
            accCalleeName = {};
            break;

        case SemanticOpcode::Ldar:
            op.kind       = IrKind::Other;
            accCalleeName = regCalleeName.get(insn.operands[0]);
            break;
        case SemanticOpcode::Star:
            op.kind = IrKind::Other;
            regCalleeName.set(insn.operands[0], accCalleeName);
            break;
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
        case SemanticOpcode::Star15: {
            op.kind = IrKind::Other;
            const auto localIdx =
                    static_cast<std::int32_t>(insn.semantic) - static_cast<std::int32_t>(SemanticOpcode::Star0);
            regCalleeName.set(table.localRegister(localIdx), accCalleeName);
            break;
        }
        case SemanticOpcode::Mov:
            op.kind = IrKind::Other;
            regCalleeName.set(insn.operands[1], regCalleeName.get(insn.operands[0]));
            break;

        case SemanticOpcode::GetNamedProperty:
        case SemanticOpcode::GetNamedPropertyFromSuper: {
            op.kind           = IrKind::GetProperty;
            op.constPoolIndex = static_cast<std::int32_t>(insn.operands[1]);
            accCalleeName     = cpStrAt(insn.operands[1]);
            if (!accCalleeName.empty()) {
                op.strArg = std::string(accCalleeName);
                AppendUniqueString(fn.propReads, accCalleeName);
            }
            break;
        }
        case SemanticOpcode::SetNamedProperty:
        case SemanticOpcode::DefineNamedOwnProperty: {
            op.kind           = IrKind::SetProperty;
            op.constPoolIndex = static_cast<std::int32_t>(insn.operands[1]);
            if (const auto s = cpStrAt(insn.operands[1]); !s.empty()) {
                op.strArg = std::string(s);
                AppendUniqueString(fn.propWrites, s);
                if (insn.semantic == SemanticOpcode::DefineNamedOwnProperty && !fn.objectShapes.empty()) {
                    AppendUniqueString(fn.objectShapes.back(), s);
                }
            }
            break;
        }
        case SemanticOpcode::GetKeyedProperty:
            op.kind       = IrKind::GetKeyed;
            accCalleeName = {};
            break;
        case SemanticOpcode::SetKeyedProperty:
        case SemanticOpcode::DefineKeyedOwnProperty:
        case SemanticOpcode::DefineKeyedOwnPropertyInLiteral:
            op.kind = IrKind::SetKeyed;
            break;

        case SemanticOpcode::LdaGlobal:
        case SemanticOpcode::LdaGlobalInsideTypeof: {
            op.kind           = IrKind::GetGlobal;
            op.constPoolIndex = static_cast<std::int32_t>(insn.operands[0]);
            accCalleeName     = cpStrAt(insn.operands[0]);
            if (!accCalleeName.empty()) {
                op.strArg = std::string(accCalleeName);
            }
            break;
        }
        case SemanticOpcode::StaGlobal: {
            op.kind           = IrKind::SetGlobal;
            op.constPoolIndex = static_cast<std::int32_t>(insn.operands[0]);
            if (const auto s = cpStrAt(insn.operands[0]); !s.empty()) {
                op.strArg = std::string(s);
            }
            break;
        }

        case SemanticOpcode::LdaCurrentContextSlot:
        case SemanticOpcode::LdaImmutableCurrentContextSlot:
        case SemanticOpcode::LdaContextSlot:
        case SemanticOpcode::LdaImmutableContextSlot:
            op.kind       = IrKind::GetContext;
            accCalleeName = {};
            break;
        case SemanticOpcode::StaCurrentContextSlot:
        case SemanticOpcode::StaContextSlot:
            op.kind = IrKind::SetContext;
            break;

        case SemanticOpcode::CreateClosure:
            op.kind           = IrKind::CreateClosure;
            op.constPoolIndex = static_cast<std::int32_t>(insn.operands[0]);
            op.childSfi       = cpElemAt(insn.operands[0]);
            accCalleeName     = {};
            break;
        case SemanticOpcode::CreateObjectLiteral:
            op.kind           = IrKind::CreateObject;
            op.constPoolIndex = static_cast<std::int32_t>(insn.operands[0]);
            if (insn.operands[0] >= 0 && static_cast<std::size_t>(insn.operands[0]) < cpBoilerplateKeys.size()) {
                op.objectKeys = cpBoilerplateKeys[static_cast<std::size_t>(insn.operands[0])];
            }
            fn.objectShapes.push_back(op.objectKeys);
            accCalleeName = {};
            break;
        case SemanticOpcode::CreateEmptyObjectLiteral:
            op.kind = IrKind::CreateObject;
            fn.objectShapes.emplace_back();
            accCalleeName = {};
            break;
        case SemanticOpcode::CreateArrayLiteral:
        case SemanticOpcode::CreateEmptyArrayLiteral:
            op.kind       = IrKind::CreateArray;
            accCalleeName = {};
            break;
        case SemanticOpcode::CreateRegExpLiteral:
            op.kind = IrKind::CreateRegExp;
            if (const auto s = cpStrAt(insn.operands[0]); !s.empty()) {
                op.strArg = std::string(s);
            }
            accCalleeName = {};
            break;

        case SemanticOpcode::CallProperty0:
        case SemanticOpcode::CallProperty1:
        case SemanticOpcode::CallProperty2:
        case SemanticOpcode::CallProperty: {
            op.kind = IrKind::CallMethod;
            if (insn.semantic == SemanticOpcode::CallProperty0)
                op.arity = 0;
            else if (insn.semantic == SemanticOpcode::CallProperty1)
                op.arity = 1;
            else if (insn.semantic == SemanticOpcode::CallProperty2)
                op.arity = 2;
            else
                op.arity = static_cast<std::int32_t>(insn.operands[2]) - 1;
            if (const auto name = regCalleeName.get(insn.operands[0]); !name.empty()) {
                op.strArg = std::string(name);
                AppendUniqueString(fn.calls, name);
            }
            accCalleeName = {};
            break;
        }
        case SemanticOpcode::CallUndefinedReceiver0:
        case SemanticOpcode::CallUndefinedReceiver1:
        case SemanticOpcode::CallUndefinedReceiver2:
        case SemanticOpcode::CallUndefinedReceiver:
        case SemanticOpcode::CallAnyReceiver: {
            op.kind = IrKind::CallDirect;
            if (insn.semantic == SemanticOpcode::CallUndefinedReceiver0)
                op.arity = 0;
            else if (insn.semantic == SemanticOpcode::CallUndefinedReceiver1)
                op.arity = 1;
            else if (insn.semantic == SemanticOpcode::CallUndefinedReceiver2)
                op.arity = 2;
            else if (insn.semantic == SemanticOpcode::CallAnyReceiver)
                op.arity = std::max<std::int32_t>(0, static_cast<std::int32_t>(insn.operands[2]) - 1);
            else
                op.arity = static_cast<std::int32_t>(insn.operands[2]);
            if (const auto name = regCalleeName.get(insn.operands[0]); !name.empty()) {
                op.strArg = std::string(name);
                AppendUniqueString(fn.calls, name);
            }
            accCalleeName = {};
            break;
        }
        case SemanticOpcode::CallWithSpread:
            op.kind = IrKind::CallSpread;
            if (const auto name = regCalleeName.get(insn.operands[0]); !name.empty()) {
                op.strArg = std::string(name);
                AppendUniqueString(fn.calls, name);
            }
            accCalleeName = {};
            break;
        case SemanticOpcode::Construct:
        case SemanticOpcode::ConstructWithSpread:
            op.kind = IrKind::Construct;
            if (const auto name = regCalleeName.get(insn.operands[0]); !name.empty()) {
                op.strArg = std::string(name);
                AppendUniqueString(fn.calls, name);
            }
            accCalleeName = {};
            break;

        case SemanticOpcode::Jump:
            op.kind         = IrKind::Branch;
            op.targetOffset = static_cast<std::uint32_t>(insn.offset + insn.operands[0]);
            break;
        case SemanticOpcode::JumpConstant:
            op.kind           = IrKind::Branch;
            op.constPoolIndex = static_cast<std::int32_t>(insn.operands[0]);
            op.targetOffset   = cpTargetAt(insn.offset, insn.operands[0]);
            break;
        case SemanticOpcode::JumpLoop:
            op.kind         = IrKind::JumpLoop;
            op.targetOffset = insn.offset >= static_cast<std::uint32_t>(insn.operands[0])
                                      ? insn.offset - static_cast<std::uint32_t>(insn.operands[0])
                                      : 0u;
            break;
        case SemanticOpcode::JumpIfTrue:
        case SemanticOpcode::JumpIfToBooleanTrue:
        case SemanticOpcode::JumpIfJSReceiver:
            op.kind         = IrKind::BranchIfTrue;
            op.targetOffset = static_cast<std::uint32_t>(insn.offset + insn.operands[0]);
            break;
        case SemanticOpcode::JumpIfTrueConstant:
        case SemanticOpcode::JumpIfToBooleanTrueConstant:
        case SemanticOpcode::JumpIfJSReceiverConstant:
            op.kind           = IrKind::BranchIfTrue;
            op.constPoolIndex = static_cast<std::int32_t>(insn.operands[0]);
            op.targetOffset   = cpTargetAt(insn.offset, insn.operands[0]);
            break;
        case SemanticOpcode::JumpIfFalse:
        case SemanticOpcode::JumpIfToBooleanFalse:
            op.kind         = IrKind::BranchIfFalse;
            op.targetOffset = static_cast<std::uint32_t>(insn.offset + insn.operands[0]);
            break;
        case SemanticOpcode::JumpIfFalseConstant:
        case SemanticOpcode::JumpIfToBooleanFalseConstant:
            op.kind           = IrKind::BranchIfFalse;
            op.constPoolIndex = static_cast<std::int32_t>(insn.operands[0]);
            op.targetOffset   = cpTargetAt(insn.offset, insn.operands[0]);
            break;
        case SemanticOpcode::JumpIfNull:
        case SemanticOpcode::JumpIfNotNull:
            op.kind         = IrKind::BranchIfNull;
            op.targetOffset = static_cast<std::uint32_t>(insn.offset + insn.operands[0]);
            break;
        case SemanticOpcode::JumpIfNullConstant:
        case SemanticOpcode::JumpIfNotNullConstant:
            op.kind           = IrKind::BranchIfNull;
            op.constPoolIndex = static_cast<std::int32_t>(insn.operands[0]);
            op.targetOffset   = cpTargetAt(insn.offset, insn.operands[0]);
            break;
        case SemanticOpcode::JumpIfUndefined:
        case SemanticOpcode::JumpIfNotUndefined:
        case SemanticOpcode::JumpIfUndefinedOrNull:
            op.kind         = IrKind::BranchIfUndefined;
            op.targetOffset = static_cast<std::uint32_t>(insn.offset + insn.operands[0]);
            break;
        case SemanticOpcode::JumpIfUndefinedConstant:
        case SemanticOpcode::JumpIfNotUndefinedConstant:
        case SemanticOpcode::JumpIfUndefinedOrNullConstant:
            op.kind           = IrKind::BranchIfUndefined;
            op.constPoolIndex = static_cast<std::int32_t>(insn.operands[0]);
            op.targetOffset   = cpTargetAt(insn.offset, insn.operands[0]);
            break;
        case SemanticOpcode::SwitchOnSmiNoFeedback:
            op.kind = IrKind::Switch;
            break;

        case SemanticOpcode::TestEqual:
            op.kind       = IrKind::TestEq;
            accCalleeName = {};
            break;
        case SemanticOpcode::TestEqualStrict:
            op.kind       = IrKind::TestStrictEq;
            accCalleeName = {};
            break;
        case SemanticOpcode::TestLessThan:
        case SemanticOpcode::TestGreaterThan:
        case SemanticOpcode::TestLessThanOrEqual:
        case SemanticOpcode::TestGreaterThanOrEqual:
        case SemanticOpcode::TestInstanceOf:
        case SemanticOpcode::TestIn:
        case SemanticOpcode::TestNull:
        case SemanticOpcode::TestUndefined:
        case SemanticOpcode::TestTypeOf:
            op.kind       = IrKind::TestCompare;
            accCalleeName = {};
            break;
        case SemanticOpcode::Add:
        case SemanticOpcode::Sub:
        case SemanticOpcode::Mul:
        case SemanticOpcode::Div:
        case SemanticOpcode::Mod:
        case SemanticOpcode::Exp:
        case SemanticOpcode::BitwiseOr:
        case SemanticOpcode::BitwiseXor:
        case SemanticOpcode::BitwiseAnd:
        case SemanticOpcode::ShiftLeft:
        case SemanticOpcode::ShiftRight:
        case SemanticOpcode::ShiftRightLogical:
            op.kind       = IrKind::BinOp;
            accCalleeName = {};
            break;
        case SemanticOpcode::AddSmi:
        case SemanticOpcode::SubSmi:
        case SemanticOpcode::MulSmi:
        case SemanticOpcode::DivSmi:
        case SemanticOpcode::ModSmi:
        case SemanticOpcode::BitwiseOrSmi:
        case SemanticOpcode::BitwiseXorSmi:
        case SemanticOpcode::BitwiseAndSmi:
        case SemanticOpcode::ShiftLeftSmi:
        case SemanticOpcode::ShiftRightSmi:
        case SemanticOpcode::ShiftRightLogicalSmi:
            op.kind   = IrKind::BinOp;
            op.numArg = static_cast<double>(insn.operands[0]);
            AppendUniqueNumber(fn.numbers, *op.numArg);
            accCalleeName = {};
            break;
        case SemanticOpcode::Negate:
        case SemanticOpcode::BitwiseNot:
        case SemanticOpcode::ToBooleanLogicalNot:
        case SemanticOpcode::LogicalNot:
        case SemanticOpcode::TypeOf:
        case SemanticOpcode::Inc:
        case SemanticOpcode::Dec:
            op.kind       = IrKind::UnaryOp;
            accCalleeName = {};
            break;
        case SemanticOpcode::Return:
            op.kind = IrKind::Return;
            break;
        case SemanticOpcode::Throw:
        case SemanticOpcode::ReThrow:
            op.kind = IrKind::Throw;
            break;
        case SemanticOpcode::AsyncFunctionEnter:
        case SemanticOpcode::AsyncFunctionAwait:
        case SemanticOpcode::AsyncFunctionResolve:
        case SemanticOpcode::AsyncFunctionReject:
            op.kind    = IrKind::AsyncOp;
            fn.isAsync = true;
            break;
        case SemanticOpcode::CreateGeneratorObject:
        case SemanticOpcode::SuspendGenerator:
        case SemanticOpcode::ResumeGenerator:
        case SemanticOpcode::SwitchOnGeneratorState:
            op.kind        = IrKind::GeneratorOp;
            fn.isGenerator = true;
            break;
        default:
            op.kind       = IrKind::Other;
            accCalleeName = {};
            break;
        }

        fn.ops.push_back(std::move(op));
    }

    std::erase_if(fn.objectShapes, [](const std::vector<std::string>& shape) { return shape.empty(); });

    return fn;
}

auto IgnitionIrLifter::formatText(const FunctionIr& ir) -> std::string {
    std::ostringstream oss;
    oss << std::format("; SFI=0x{:x} script=\"{}\" arity={} size={}B flags=[{}{}{}{}{}]\n",
                       ir.sfi,
                       ir.scriptName,
                       ir.arity,
                       ir.bytecodeSize,
                       ir.isStrict ? "strict " : "",
                       ir.isArrow ? "arrow " : "",
                       ir.isAsync ? "async " : "",
                       ir.isGenerator ? "gen " : "",
                       ir.isAsyncGenerator ? "asyncGen " : "");
    for (const auto& op: ir.ops) {
        const auto semStr = op.rawSemantic == SemanticOpcode::Unknown
                                    ? std::format("Unknown(0x{:02x},{}B)", op.rawOpcode, op.bcLength)
                                    : std::string(IgnitionTable::semanticName(op.rawSemantic));
        oss << std::format("  {:04x}: {:<18} ({:<24})", op.bcOffset, irKindName(op.kind), semStr);
        if (!op.strArg.empty())
            oss << " \"" << op.strArg << "\"";
        if (op.numArg.has_value())
            oss << " #" << *op.numArg;
        if (op.arity >= 0)
            oss << " argc=" << op.arity;
        if (op.targetOffset.has_value())
            oss << std::format(" -> {:04x}", *op.targetOffset);
        if (!op.objectKeys.empty()) {
            oss << " keys={";
            for (std::size_t i = 0; i < op.objectKeys.size(); ++i) {
                if (i > 0)
                    oss << ",";
                oss << op.objectKeys[i];
            }
            oss << "}";
        }
        oss << "\n";
    }
    return oss.str();
}

bool SemanticMatcher::matchesGlob(const std::string_view text, const std::string_view pattern) noexcept {
    if (pattern.empty()) {
        return true;
    }
    if (pattern.find('*') == std::string_view::npos && pattern.find('?') == std::string_view::npos) {
        return text.find(pattern) != std::string_view::npos;
    }
    std::size_t ti    = 0;
    std::size_t pi    = 0;
    std::size_t star  = std::string_view::npos;
    std::size_t match = 0;
    while (ti < text.size()) {
        if (pi < pattern.size() && (pattern[pi] == '?' || pattern[pi] == text[ti])) {
            ++ti;
            ++pi;
        } else if (pi < pattern.size() && pattern[pi] == '*') {
            star  = pi++;
            match = ti;
        } else if (star != std::string_view::npos) {
            pi = star + 1;
            ti = ++match;
        } else {
            return false;
        }
    }
    while (pi < pattern.size() && pattern[pi] == '*') {
        ++pi;
    }
    return pi == pattern.size();
}

auto SemanticMatcher::findPatternSpans(const FunctionIr& fn, const std::vector<IrPatternStep>& pattern)
        -> std::vector<PatternMatchSpan> {
    std::vector<PatternMatchSpan> spans;
    if (pattern.empty() || fn.ops.empty()) {
        return spans;
    }
    std::vector<std::uint8_t> failedMemo((fn.ops.size() + 1) * pattern.size(), 0);
    for (std::size_t i = 0; i < fn.ops.size(); ++i) {
        if (std::size_t endIdx = 0;
            MatchPatternMemo(fn.ops, pattern, i, 0, failedMemo, endIdx) && endIdx < fn.ops.size()) {
            spans.push_back(PatternMatchSpan{
                    .firstOpIndex = i,
                    .lastOpIndex  = endIdx,
            });
        }
    }
    return spans;
}

namespace {

    bool MatchesQueryImpl(const FunctionIr&                                  fn,
                          const TargetQuery&                                 query,
                          const std::unordered_map<Addr, const FunctionIr*>* corpusIndex,
                          const std::vector<std::pair<Addr, Addr>>&          parentMap,
                          const bool                                         checkRelations) {
        if (!query.scriptPattern.empty() && !SemanticMatcher::matchesGlob(fn.scriptName, query.scriptPattern))
            return false;
        if (query.arity.has_value() && fn.arity != *query.arity)
            return false;
        if (query.minArity.has_value() && fn.arity < *query.minArity)
            return false;
        if (query.maxArity.has_value() && fn.arity > *query.maxArity)
            return false;
        if (query.isAsync.has_value() && fn.isAsync != *query.isAsync)
            return false;
        if (query.isGenerator.has_value() && fn.isGenerator != *query.isGenerator)
            return false;
        if (query.isArrow.has_value() && fn.isArrow != *query.isArrow)
            return false;
        if (query.isStrict.has_value() && fn.isStrict != *query.isStrict)
            return false;

        for (const auto& s: query.hasStrings) {
            if (std::ranges::find(fn.strings, s) == fn.strings.end())
                return false;
        }
        for (const auto& p: query.readsProps) {
            if (std::ranges::find(fn.propReads, p) == fn.propReads.end())
                return false;
        }
        for (const auto& p: query.writesProps) {
            if (std::ranges::find(fn.propWrites, p) == fn.propWrites.end())
                return false;
        }
        for (const auto& c: query.callsMethods) {
            if (std::ranges::find(fn.calls, c) == fn.calls.end())
                return false;
        }
        for (const double num: query.hasNumbers) {
            if (!ContainsNumber(fn.numbers, num))
                return false;
        }
        for (const auto& reqShape: query.hasObjectShapes) {
            bool anyShape = false;
            for (const auto& actualShape: fn.objectShapes) {
                bool allKeys = true;
                for (const auto& k: reqShape) {
                    if (std::ranges::find(actualShape, k) == actualShape.end()) {
                        allKeys = false;
                        break;
                    }
                }
                if (allKeys) {
                    anyShape = true;
                    break;
                }
            }
            if (!anyShape)
                return false;
        }
        if (!query.irPattern.empty() && !HasPatternMatch(fn, query.irPattern)) {
            return false;
        }

        if (!checkRelations) {
            return true;
        }

        if (query.enclosing) {
            if (corpusIndex == nullptr) {
                return false;
            }
            bool parentOk = false;
            for (const auto& [childSfi, parentSfi]: parentMap) {
                if (childSfi != fn.sfi)
                    continue;
                if (const auto it = corpusIndex->find(parentSfi);
                    it != corpusIndex->end() &&
                    MatchesQueryImpl(*it->second, *query.enclosing, corpusIndex, parentMap, true)) {
                    parentOk = true;
                    break;
                }
            }
            if (!parentOk)
                return false;
        }

        for (const auto& childQuery: query.hasChildren) {
            if (corpusIndex == nullptr) {
                return false;
            }
            bool childOk = false;
            for (const Addr childSfi: fn.childSfis) {
                if (const auto it = corpusIndex->find(childSfi);
                    it != corpusIndex->end() &&
                    MatchesQueryImpl(*it->second, childQuery, corpusIndex, parentMap, true)) {
                    childOk = true;
                    break;
                }
            }
            if (!childOk)
                return false;
        }

        return true;
    }

} // namespace

bool SemanticMatcher::matchesQuery(const FunctionIr&                         fn,
                                   const TargetQuery&                        query,
                                   const std::vector<FunctionIr>&            corpus,
                                   const std::vector<std::pair<Addr, Addr>>& parentMap,
                                   const bool                                checkRelations) {
    if (!checkRelations || (!query.enclosing && query.hasChildren.empty())) {
        return MatchesQueryImpl(fn, query, nullptr, parentMap, checkRelations);
    }
    std::unordered_map<Addr, const FunctionIr*> corpusIndex;
    corpusIndex.reserve(corpus.size());
    for (const auto& cand: corpus) {
        corpusIndex.emplace(cand.sfi, &cand);
    }
    return MatchesQueryImpl(fn, query, &corpusIndex, parentMap, true);
}

auto SemanticMatcher::suggestUniqueSignature(const FunctionIr& target, const std::vector<FunctionIr>& corpus)
        -> TargetQuery {
    TargetQuery sig{};
    sig.arity = target.arity;
    if (target.isAsync)
        sig.isAsync = true;
    if (target.isGenerator)
        sig.isGenerator = true;

    auto countMatches = [&](const TargetQuery& q) -> std::size_t {
        std::size_t hits = 0;
        for (const auto& fn: corpus) {
            if (matchesQuery(fn, q))
                ++hits;
        }
        return hits;
    };

    struct RankedAnchor {
        enum class Kind : std::uint8_t { String, PropRead, PropWrite, Call } kind;
        std::string_view value;
        std::size_t      freq{0};
    };
    std::vector<RankedAnchor> pool;
    auto                      addRanked = [&](const RankedAnchor::Kind kind, const std::vector<std::string>& vals) {
        for (const auto& v: vals) {
            std::size_t freq = 0;
            for (const auto& fn: corpus) {
                const auto& vec = kind == RankedAnchor::Kind::String      ? fn.strings
                                  : kind == RankedAnchor::Kind::PropRead  ? fn.propReads
                                  : kind == RankedAnchor::Kind::PropWrite ? fn.propWrites
                                                                          : fn.calls;
                if (std::ranges::find(vec, v) != vec.end())
                    ++freq;
            }
            pool.push_back(RankedAnchor{kind, v, freq});
        }
    };
    addRanked(RankedAnchor::Kind::Call, target.calls);
    addRanked(RankedAnchor::Kind::PropRead, target.propReads);
    addRanked(RankedAnchor::Kind::PropWrite, target.propWrites);
    addRanked(RankedAnchor::Kind::String, target.strings);

    std::ranges::sort(pool, [](const RankedAnchor& a, const RankedAnchor& b) {
        return a.freq != b.freq ? a.freq < b.freq : a.value.size() > b.value.size();
    });

    for (const auto& item: pool) {
        if (item.kind == RankedAnchor::Kind::String)
            sig.hasStrings.emplace_back(item.value);
        else if (item.kind == RankedAnchor::Kind::PropRead)
            sig.readsProps.emplace_back(item.value);
        else if (item.kind == RankedAnchor::Kind::PropWrite)
            sig.writesProps.emplace_back(item.value);
        else
            sig.callsMethods.emplace_back(item.value);
        if (corpus.empty() || countMatches(sig) <= 1)
            break;
        if (sig.hasStrings.size() + sig.readsProps.size() + sig.writesProps.size() + sig.callsMethods.size() >= 6) {
            break;
        }
    }

    if (!corpus.empty() && countMatches(sig) > 1) {
        std::vector<IrPatternStep> pat;
        for (const auto& op: target.ops) {
            if (op.kind == IrKind::GetProperty || op.kind == IrKind::SetProperty || op.kind == IrKind::CallMethod ||
                op.kind == IrKind::CallDirect || op.kind == IrKind::LoadConstString ||
                op.kind == IrKind::BranchIfFalse || op.kind == IrKind::BranchIfTrue ||
                op.kind == IrKind::TestStrictEq) {
                if (!pat.empty())
                    pat.push_back(IrPatternStep::Wildcard(0, 6));
                IrPatternStep step{};
                step.kind   = op.kind;
                step.strArg = op.strArg;
                step.arity  = op.arity;
                pat.push_back(std::move(step));
                if (pat.size() >= 7)
                    break;
            }
        }
        if (!pat.empty()) {
            sig.irPattern = std::move(pat);
        }
    }

    if (!corpus.empty() && countMatches(sig) > 1 && !target.scriptName.empty()) {
        std::string_view base = target.scriptName;
        if (const auto pos = base.find_last_of("/\\"); pos != std::string_view::npos && pos + 1 < base.size()) {
            base = base.substr(pos + 1);
        }
        sig.scriptPattern = "*" + std::string(base);
    }

    return sig;
}

} // namespace CloverNT::Core::JsHook
