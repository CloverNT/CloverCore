#pragma once

#include <CloverNT/API/Expected.hpp>
#include <CloverNT/Core/JsHook/IgnitionTable.hpp>
#include <CloverNT/Core/JsHook/V8AbiProbe.hpp>

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace CloverNT::Core::JsHook {

enum class IrKind : std::uint8_t {
    Any = 0,
    LoadConstString,
    LoadConstNumber,
    LoadLiteral,
    GetProperty,
    SetProperty,
    GetKeyed,
    SetKeyed,
    GetGlobal,
    SetGlobal,
    GetContext,
    SetContext,
    CreateClosure,
    CreateObject,
    CreateArray,
    CreateRegExp,
    CallMethod,
    CallDirect,
    CallSpread,
    Construct,
    Branch,
    BranchIfTrue,
    BranchIfFalse,
    BranchIfNull,
    BranchIfUndefined,
    JumpLoop,
    Switch,
    TestEq,
    TestStrictEq,
    TestCompare,
    BinOp,
    UnaryOp,
    Return,
    Throw,
    AsyncOp,
    GeneratorOp,
    Other,
};

struct IrOp {
    std::uint32_t                bcOffset{0};
    std::uint32_t                bcLength{0};
    SemanticOpcode               rawSemantic{SemanticOpcode::Unknown};
    std::uint8_t                 rawOpcode{0};
    IrKind                       kind{IrKind::Other};
    std::string                  strArg;
    std::optional<double>        numArg;
    std::int32_t                 arity{-1};
    std::optional<std::uint32_t> targetOffset;
    std::vector<std::string>     objectKeys;
    v8::internal::Address        childSfi{0};
    std::int32_t                 constPoolIndex{-1};
};

struct FunctionIr {
    v8::internal::Address sfi{0};
    v8::internal::Address bytecode{0};
    v8::internal::Address script{0};
    std::string           scriptName;
    std::uint16_t         arity{0};
    std::uint32_t         bytecodeSize{0};
    bool                  isStrict{false};
    bool                  isArrow{false};
    bool                  isAsync{false};
    bool                  isGenerator{false};
    bool                  isAsyncGenerator{false};

    std::vector<std::string>              strings;
    std::vector<std::string>              propReads;
    std::vector<std::string>              propWrites;
    std::vector<std::string>              calls;
    std::vector<double>                   numbers;
    std::vector<std::vector<std::string>> objectShapes;
    std::vector<v8::internal::Address>    childSfis;
    std::vector<IrOp>                     ops;
};

struct IrPatternStep {
    IrKind                kind{IrKind::Any};
    std::string           strArg;
    std::optional<double> numArg;
    std::int32_t          arity{-1};
    std::uint32_t         minSkip{0};
    std::uint32_t         maxSkip{0};
    bool                  isWildcardGap{false};

    [[nodiscard]] static auto Wildcard(std::uint32_t minOps = 0, std::uint32_t maxOps = 8) -> IrPatternStep {
        IrPatternStep s{};
        s.isWildcardGap = true;
        s.minSkip       = minOps;
        s.maxSkip       = maxOps;
        return s;
    }
};

enum class MatchPolicy : std::uint8_t {
    Unique = 0,
    First,
    All,
};

struct TargetQuery {
    std::string                           label;
    std::string                           scriptPattern;
    std::optional<std::uint16_t>          arity;
    std::optional<std::uint16_t>          minArity;
    std::optional<std::uint16_t>          maxArity;
    std::optional<bool>                   isAsync;
    std::optional<bool>                   isGenerator;
    std::optional<bool>                   isArrow;
    std::optional<bool>                   isStrict;
    std::vector<std::string>              hasStrings;
    std::vector<std::string>              readsProps;
    std::vector<std::string>              writesProps;
    std::vector<std::string>              callsMethods;
    std::vector<double>                   hasNumbers;
    std::vector<std::vector<std::string>> hasObjectShapes;
    std::vector<IrPatternStep>            irPattern;
    std::shared_ptr<TargetQuery>          enclosing;
    std::vector<TargetQuery>              hasChildren;
    MatchPolicy                           policy{MatchPolicy::Unique};
};

struct PatternMatchSpan {
    std::size_t firstOpIndex{0};
    std::size_t lastOpIndex{0};
};

struct InspectReport {
    FunctionIr  ir;
    std::string irText;
    TargetQuery suggestedSignature;
    std::size_t corpusSize{0};
    bool        signatureIsUnique{false};
};

class IgnitionIrLifter {
public:
    [[nodiscard]] static auto lift(v8::Isolate*          isolate,
                                   const V8AbiLayout&    abi,
                                   const IgnitionTable&  table,
                                   v8::internal::Address sfi,
                                   v8::internal::Address overrideBytecode = 0) -> Expected<FunctionIr>;

    [[nodiscard]] static auto formatText(const FunctionIr& ir) -> std::string;
    [[nodiscard]] static auto irKindName(IrKind kind) noexcept -> std::string_view;
};

class SemanticMatcher {
public:
    [[nodiscard]] static bool
    matchesQuery(const FunctionIr&                                                           fn,
                 const TargetQuery&                                                          query,
                 const std::vector<FunctionIr>&                                              corpus         = {},
                 const std::vector<std::pair<v8::internal::Address, v8::internal::Address>>& parentMap      = {},
                 bool                                                                        checkRelations = true);

    [[nodiscard]] static auto findPatternSpans(const FunctionIr& fn, const std::vector<IrPatternStep>& pattern)
            -> std::vector<PatternMatchSpan>;

    [[nodiscard]] static auto suggestUniqueSignature(const FunctionIr& target, const std::vector<FunctionIr>& corpus)
            -> TargetQuery;

    [[nodiscard]] static bool matchesGlob(std::string_view text, std::string_view pattern) noexcept;
};

} // namespace CloverNT::Core::JsHook
