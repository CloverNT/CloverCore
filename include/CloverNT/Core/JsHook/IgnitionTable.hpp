#pragma once

#include <CloverNT/API/Expected.hpp>
#include <CloverNT/Core/JsHook/V8AbiProbe.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace CloverNT::Core::JsHook {

enum class OperandScale : std::uint8_t {
    Single    = 1,
    Double    = 2,
    Quadruple = 4,
};

enum class OperandKind : std::uint8_t {
    None = 0,
    Flag8,
    Flag16,
    IntrinsicId,
    RuntimeId,
    NativeContextIndex,
    Idx,
    UImm,
    RegCount,
    Imm,
    Reg,
    RegList,
    RegPair,
    RegOut,
    RegOutList,
    RegOutPair,
    RegOutTriple,
    RegInOut,
    UnknownScalable,
};

enum class SemanticOpcode : std::uint16_t {
    Unknown = 0,

    Wide,
    ExtraWide,

    Nop,
    Illegal,
    Debugger,
    Return,
    Throw,
    ReThrow,

    LdaZero,
    LdaSmi,
    LdaUndefined,
    LdaNull,
    LdaTheHole,
    LdaTrue,
    LdaFalse,
    LdaConstant,

    Ldar,
    Star,
    Star0,
    Star1,
    Star2,
    Star3,
    Star4,
    Star5,
    Star6,
    Star7,
    Star8,
    Star9,
    Star10,
    Star11,
    Star12,
    Star13,
    Star14,
    Star15,
    Mov,

    GetNamedProperty,
    GetNamedPropertyFromSuper,
    GetKeyedProperty,
    SetNamedProperty,
    DefineNamedOwnProperty,
    SetKeyedProperty,
    DefineKeyedOwnProperty,
    DefineKeyedOwnPropertyInLiteral,
    DeletePropertyStrict,
    DeletePropertySloppy,

    LdaGlobal,
    LdaGlobalInsideTypeof,
    StaGlobal,
    LdaCurrentContextSlot,
    LdaImmutableCurrentContextSlot,
    LdaContextSlot,
    LdaImmutableContextSlot,
    StaCurrentContextSlot,
    StaContextSlot,
    CreateFunctionContext,
    CreateBlockContext,
    CreateCatchContext,
    PushContext,
    PopContext,

    CreateClosure,
    CreateObjectLiteral,
    CreateEmptyObjectLiteral,
    CreateArrayLiteral,
    CreateEmptyArrayLiteral,
    CreateRegExpLiteral,
    CloneObject,
    CreateUnmappedArguments,
    CreateMappedArguments,
    CreateRestParameter,

    CallAnyReceiver,
    CallProperty,
    CallProperty0,
    CallProperty1,
    CallProperty2,
    CallUndefinedReceiver,
    CallUndefinedReceiver0,
    CallUndefinedReceiver1,
    CallUndefinedReceiver2,
    CallWithSpread,
    CallRuntime,
    CallJSRuntime,
    Construct,
    ConstructWithSpread,

    Jump,
    JumpConstant,
    JumpLoop,
    JumpIfTrue,
    JumpIfTrueConstant,
    JumpIfFalse,
    JumpIfFalseConstant,
    JumpIfToBooleanTrue,
    JumpIfToBooleanTrueConstant,
    JumpIfToBooleanFalse,
    JumpIfToBooleanFalseConstant,
    JumpIfNull,
    JumpIfNullConstant,
    JumpIfNotNull,
    JumpIfNotNullConstant,
    JumpIfUndefined,
    JumpIfUndefinedConstant,
    JumpIfNotUndefined,
    JumpIfNotUndefinedConstant,
    JumpIfUndefinedOrNull,
    JumpIfUndefinedOrNullConstant,
    JumpIfJSReceiver,
    JumpIfJSReceiverConstant,
    JumpIfForInDone,
    SwitchOnSmiNoFeedback,

    Add,
    Sub,
    Mul,
    Div,
    Mod,
    Exp,
    BitwiseOr,
    BitwiseXor,
    BitwiseAnd,
    ShiftLeft,
    ShiftRight,
    ShiftRightLogical,
    AddSmi,
    SubSmi,
    MulSmi,
    DivSmi,
    ModSmi,
    ExpSmi,
    BitwiseOrSmi,
    BitwiseXorSmi,
    BitwiseAndSmi,
    ShiftLeftSmi,
    ShiftRightSmi,
    ShiftRightLogicalSmi,
    Inc,
    Dec,
    Negate,
    BitwiseNot,
    ToBooleanLogicalNot,
    LogicalNot,
    TypeOf,
    TestEqual,
    TestEqualStrict,
    TestLessThan,
    TestGreaterThan,
    TestLessThanOrEqual,
    TestGreaterThanOrEqual,
    TestReferenceEqual,
    TestInstanceOf,
    TestIn,
    TestNull,
    TestUndefined,
    TestTypeOf,

    AsyncFunctionEnter,
    AsyncFunctionAwait,
    AsyncFunctionResolve,
    AsyncFunctionReject,
    CreateGeneratorObject,
    SuspendGenerator,
    ResumeGenerator,
    SwitchOnGeneratorState,
    ForInEnumerate,
    ForInPrepare,
    ForInNext,
    ForInStep,

    kCount,
};

struct OpcodeDescriptor {
    bool                        known{false};
    std::uint8_t                rawOpcode{0};
    SemanticOpcode              semantic{SemanticOpcode::Unknown};
    std::uint8_t                operandCount{0};
    std::array<OperandKind, 5>  operandKinds{};
    std::array<std::uint8_t, 3> sizeByScale{};
};

struct DecodedInstruction {
    std::uint32_t               offset{0};
    std::uint32_t               byteLength{0};
    OperandScale                scale{OperandScale::Single};
    std::uint8_t                rawOpcode{0};
    SemanticOpcode              semantic{SemanticOpcode::Unknown};
    std::uint8_t                operandCount{0};
    std::array<OperandKind, 5>  operandKinds{};
    std::array<std::int64_t, 5> operands{};

    [[nodiscard]] bool isPrefix() const noexcept {
        return semantic == SemanticOpcode::Wide || semantic == SemanticOpcode::ExtraWide;
    }

    [[nodiscard]] bool isJump() const noexcept;
    [[nodiscard]] bool isConditionalJump() const noexcept;
    [[nodiscard]] bool isConstantJump() const noexcept;
    [[nodiscard]] bool isCall() const noexcept;
    [[nodiscard]] bool isPropertyLoad() const noexcept;
    [[nodiscard]] bool isPropertyStore() const noexcept;
    [[nodiscard]] bool isTerminator() const noexcept;
};

class IgnitionTable {
public:
    [[nodiscard]] static auto calibrate(v8::Isolate* isolate, v8::Local<v8::Context> context, const V8AbiLayout& abi)
            -> Expected<IgnitionTable>;

    [[nodiscard]] bool isValid() const noexcept {
        return mValid;
    }

    [[nodiscard]] bool hasCompleteSizeTable() const noexcept {
        return mHasCompleteSizeTable;
    }

    [[nodiscard]] auto calibratedSemanticCount() const noexcept -> std::size_t {
        return mCalibratedSemanticCount;
    }

    [[nodiscard]] auto opcodeByte(SemanticOpcode sem) const noexcept -> std::optional<std::uint8_t>;
    [[nodiscard]] auto describe(std::uint8_t rawOpcode) const noexcept -> const OpcodeDescriptor&;
    [[nodiscard]] auto semanticOf(std::uint8_t rawOpcode) const noexcept -> SemanticOpcode;
    [[nodiscard]] auto invertBranch(SemanticOpcode sem) const noexcept -> std::optional<SemanticOpcode>;

    [[nodiscard]] static auto semanticName(SemanticOpcode sem) noexcept -> std::string_view;

    [[nodiscard]] auto paramRegister(std::int32_t paramIndex) const noexcept -> std::int32_t {

        return mReceiverReg + 1 + paramIndex;
    }

    [[nodiscard]] auto receiverRegister() const noexcept -> std::int32_t {
        return mReceiverReg;
    }

    [[nodiscard]] auto firstLocalRegister() const noexcept -> std::int32_t {
        return mFirstLocalReg;
    }

    [[nodiscard]] auto localRegister(std::int32_t localIndex) const noexcept -> std::int32_t {
        return mFirstLocalReg - localIndex;
    }

    [[nodiscard]] auto closureRegister() const noexcept -> std::int32_t {
        return mClosureReg;
    }

    [[nodiscard]] auto reflectApplyContextIndex() const noexcept -> std::int32_t {
        return mReflectApplyContextIndex;
    }

    [[nodiscard]] auto arrayFunctionContextIndex() const noexcept -> std::int32_t {
        return mArrayFunctionContextIndex;
    }

    [[nodiscard]] bool canEmitZeroFeedbackCall() const noexcept {
        return mValid && mReflectApplyContextIndex >= 0 && mArrayFunctionContextIndex >= 0 &&
               opcodeByte(SemanticOpcode::CallJSRuntime).has_value() && opcodeByte(SemanticOpcode::Star).has_value() &&
               opcodeByte(SemanticOpcode::Mov).has_value() && opcodeByte(SemanticOpcode::LdaUndefined).has_value() &&
               opcodeByte(SemanticOpcode::Return).has_value();
    }

    [[nodiscard]] auto decodeOne(const std::uint8_t* bytes, std::uint32_t totalLen, std::uint32_t offset) const noexcept
            -> std::optional<DecodedInstruction>;

    [[nodiscard]] auto decodeAll(const std::uint8_t* bytes, std::uint32_t totalLen) const
            -> Expected<std::vector<DecodedInstruction>>;

    [[nodiscard]] bool encodeOne(SemanticOpcode             sem,
                                 OperandScale               scale,
                                 const std::int64_t*        operands,
                                 std::uint8_t               operandCount,
                                 std::vector<std::uint8_t>& out) const;

    [[nodiscard]] auto minScaleFor(SemanticOpcode      sem,
                                   const std::int64_t* operands,
                                   std::uint8_t        operandCount) const noexcept -> std::optional<OperandScale>;

    [[nodiscard]] bool encodeAutoScale(SemanticOpcode             sem,
                                       const std::int64_t*        operands,
                                       std::uint8_t               operandCount,
                                       std::vector<std::uint8_t>& out) const;

    [[nodiscard]] static auto operandByteSize(OperandKind kind, OperandScale scale) noexcept -> std::uint8_t;
    [[nodiscard]] static bool isScalableOperand(OperandKind kind) noexcept;
    [[nodiscard]] static bool isSignedOperand(OperandKind kind) noexcept;

private:
    bool                                                                       mValid{false};
    bool                                                                       mHasCompleteSizeTable{false};
    std::size_t                                                                mCalibratedSemanticCount{0};
    std::uint8_t                                                               mWidePrefix{0x00};
    std::uint8_t                                                               mExtraWidePrefix{0x01};
    std::int32_t                                                               mReceiverReg{2};
    std::int32_t                                                               mFirstLocalReg{-2};
    std::int32_t                                                               mClosureReg{-1};
    std::int32_t                                                               mReflectApplyContextIndex{-1};
    std::int32_t                                                               mArrayFunctionContextIndex{-1};
    std::array<OpcodeDescriptor, 256>                                          mByRaw{};
    std::array<std::int16_t, static_cast<std::size_t>(SemanticOpcode::kCount)> mBySemantic{};
};

} // namespace CloverNT::Core::JsHook
