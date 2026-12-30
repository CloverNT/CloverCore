#pragma once

#include <CloverNT/API/Expected.hpp>
#include <CloverNT/API/Macros.hpp>
#include <CloverNT/Core/Platform/V8NodeHeaders.hpp>

#if __has_include(<QQNT/v8-internal.h>)
    #include <QQNT/v8-internal.h>
#elif __has_include(<v8-internal.h>)
    #include <v8-internal.h>
#endif

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <optional>
#include <string>
#include <string_view>

namespace CloverNT::Core::JsHook {

struct V8AbiLayout {
    bool        valid{false};
    bool        pointerCompression{false};
    bool        sandboxEnabled{false};
    std::size_t taggedSize{sizeof(v8::internal::Address)};

    v8::internal::Address  mainCageBase{0};
    v8::internal::Address  trustedCageBase{0};
    v8::internal::Address* trustedPointerTableBase{nullptr};
    std::uintptr_t         codePointerTableBase{0};
    std::int32_t           codeBytecodeFieldOffset{-1};
    bool                   codeBytecodeFieldIsIndirect{false};
    std::int32_t           bytecodeSelfIndirectPointerOffset{-1};
    std::uintptr_t         jsDispatchTableBase{0};
    std::size_t            jsDispatchEntrySize{16};
    std::uint32_t          jsDispatchHandleShift{8};
    std::int32_t           jsDispatchEntrypointOffset{-1};
    std::int32_t           jsDispatchCodeOffset{-1};
    std::int32_t           jsDispatchParamCountOffset{-1};
    bool                   jsDispatchTableValid{false};

    v8::internal::Address interpreterTrampolineCode{0};
    std::uintptr_t        interpreterTrampolineEntrypoint{0};
    std::uintptr_t        compileLazyEntrypoint{0};
    std::int32_t          jsDispatchParamWordOffset{-1};
    std::uint64_t         jsDispatchCodeWordTemplate{0};
    std::uint64_t         jsDispatchParamBitMask{0};

    static constexpr std::uint16_t kInvalidInstanceType          = 0xFFFFu;
    static constexpr std::uint32_t kClearedWeakHeapObjectLower32 = v8::internal::kWeakHeapObjectTag;

    std::uint16_t         instanceTypeMap{kInvalidInstanceType};
    std::uint16_t         stringNotInternalizedBit{0};
    v8::internal::Address undefinedValue{0};
    v8::internal::Address emptyClosureFeedbackCellArray{0};
    v8::internal::Address manyClosuresCell{0};

    std::uint16_t instanceTypeJsFunction{0};
    std::uint16_t instanceTypeSfi{0};
    std::uint16_t instanceTypeBytecodeArray{0};
    std::uint16_t instanceTypeBytecodeWrapper{0};
    std::uint16_t instanceTypeCode{0};
    std::uint16_t instanceTypeDeoptData{0};
    bool          deoptDataLengthIsSmi{true};
    std::int32_t  deoptDataLengthOffset{v8::internal::kApiTaggedSize};
    std::int32_t  deoptProtectedLiteralsIndex{-1};
    std::int32_t  deoptDirectBytecodeIndex{-1};
    std::int32_t  deoptOptimizationIdIndex{-1};
    std::int32_t  isolateNextOptimizationIdOffset{-1};
    std::uint16_t instanceTypeScript{0};
    std::uint16_t instanceTypeWeakFixedArray{0};
    std::uint16_t instanceTypeFeedbackVector{0};
    std::uint16_t instanceTypeClosureFeedbackCellArray{0};
    std::uint16_t instanceTypeObjectBoilerplate{0};
    std::uint16_t instanceTypeHeapNumber{0};
    std::uint16_t instanceTypeUncompiledWithoutPreparse{0};
    std::uint16_t instanceTypeUncompiledWithPreparse{0};
    std::uint32_t sfiMapWord{0};
    std::uint32_t bytecodeArrayMapWord{0};
    std::uint32_t objectBoilerplateMapWord{0};
    std::int32_t  objectBoilerplateElementsOffset{2 * v8::internal::kApiTaggedSize};
    std::int32_t  objectBoilerplateLengthBias{0};
    bool          objectBoilerplateLengthIsPairs{false};

    std::int32_t jsFunctionSharedOffset{-1};
    std::int32_t jsFunctionContextOffset{-1};
    std::int32_t jsFunctionFeedbackCellOffset{-1};
    std::int32_t jsFunctionDispatchHandleOffset{-1};

    std::int32_t sfiTrustedFunctionDataOffset{-1};
    bool         sfiTrustedFunctionDataIsIndirect{false};
    std::int32_t sfiNameOrScopeInfoOffset{-1};
    std::int32_t sfiOuterScopeOrFeedbackMetadataOffset{-1};
    std::int32_t sfiScriptOffset{-1};
    std::int32_t sfiFormalParameterCountOffset{-1};
    bool         sfiFormalParamCountIncludesReceiver{false};
    std::int32_t sfiFlagsOffset{-1};

    std::uint32_t sfiFlagKindMask{0};
    std::uint32_t sfiFlagKindShift{0};
    std::uint32_t sfiFlagStrictMask{0};
    std::uint32_t sfiFlagAllowLazyCompilationMask{0};
    std::uint32_t sfiKindNormal{0xFFFFFFFFu};
    std::uint32_t sfiKindArrow{0xFFFFFFFFu};
    std::uint32_t sfiKindAsync{0xFFFFFFFFu};
    std::uint32_t sfiKindGenerator{0xFFFFFFFFu};
    std::uint32_t sfiKindAsyncGenerator{0xFFFFFFFFu};
    std::uint32_t sfiKindAsyncArrow{0xFFFFFFFFu};
    std::uint32_t sfiKindConciseMethod{0xFFFFFFFFu};
    std::uint32_t sfiKindAsyncConciseMethod{0xFFFFFFFFu};
    std::uint32_t sfiKindConciseGeneratorMethod{0xFFFFFFFFu};
    std::uint32_t sfiKindAsyncConciseGeneratorMethod{0xFFFFFFFFu};
    std::uint32_t sfiKindGetter{0xFFFFFFFFu};
    std::uint32_t sfiKindSetter{0xFFFFFFFFu};

    [[nodiscard]] constexpr bool isArrowKind(const std::uint32_t kind) const noexcept {
        return kind == sfiKindArrow || kind == sfiKindAsyncArrow;
    }

    [[nodiscard]] constexpr bool isAsyncKind(const std::uint32_t kind) const noexcept {
        return kind == sfiKindAsync || kind == sfiKindAsyncArrow || kind == sfiKindAsyncConciseMethod ||
               kind == sfiKindAsyncGenerator || kind == sfiKindAsyncConciseGeneratorMethod;
    }

    [[nodiscard]] constexpr bool isGeneratorKind(const std::uint32_t kind) const noexcept {
        return kind == sfiKindGenerator || kind == sfiKindConciseGeneratorMethod || kind == sfiKindAsyncGenerator ||
               kind == sfiKindAsyncConciseGeneratorMethod;
    }

    [[nodiscard]] constexpr bool isAsyncGeneratorKind(const std::uint32_t kind) const noexcept {
        return kind == sfiKindAsyncGenerator || kind == sfiKindAsyncConciseGeneratorMethod;
    }

    [[nodiscard]] constexpr bool isConstructibleKind(const std::uint32_t kind) const noexcept {
        return !isArrowKind(kind) && !isAsyncKind(kind) && !isGeneratorKind(kind) && kind != sfiKindConciseMethod &&
               kind != sfiKindGetter && kind != sfiKindSetter;
    }

    std::int32_t bytecodeLengthOffset{-1};
    bool         bytecodeLengthIsSmi{false};
    std::int32_t bytecodeWrapperOffset{-1};
    std::int32_t bytecodeWrapperBytecodeOffset{-1};
    std::int32_t bytecodeConstantPoolOffset{-1};
    bool         bytecodeConstantPoolUsesTrustedCage{false};
    std::int32_t bytecodeHandlerTableOffset{-1};
    bool         bytecodeHandlerTableUsesTrustedCage{false};
    std::int32_t bytecodeFrameSizeOffset{-1};
    std::int32_t bytecodeParameterSizeOffset{-1};
    bool         bytecodeParameterSizeIsU16{false};
    std::size_t  bytecodeParameterUnitBytes{sizeof(void*)};
    std::int32_t bytecodeIncomingNewTargetOffset{-1};
    std::int32_t bytecodeBytesOffset{-1};

    std::int32_t fixedArrayLengthOffset{v8::internal::kApiTaggedSize};
    std::int32_t fixedArrayElementsOffset{v8::internal::Internals::kFixedArrayHeaderSize};
    bool         constantPoolLengthIsSmi{true};
    std::int32_t constantPoolLengthOffset{v8::internal::kApiTaggedSize};
    std::int32_t constantPoolElementsOffset{v8::internal::Internals::kFixedArrayHeaderSize};
    bool         handlerTableLengthIsSmi{true};
    std::int32_t handlerTableLengthOffset{v8::internal::kApiTaggedSize};
    std::int32_t handlerTableDataOffset{v8::internal::Internals::kFixedArrayHeaderSize};

    std::int32_t scriptNameOffset{-1};
    std::int32_t scriptSourceOffset{-1};
    std::int32_t scriptIdOffset{-1};
    std::int32_t scriptInfosOffset{-1};
    std::int32_t uncompiledDataStartPosOffset{-1};
    std::int32_t uncompiledDataEndPosOffset{-1};
    std::int32_t stringLengthOffset{-1};
    std::int32_t seqOneByteCharsOffset{-1};
    std::int32_t seqTwoByteCharsOffset{-1};

    std::int32_t feedbackCellValueOffset{v8::internal::kApiTaggedSize};
    std::int32_t feedbackCellInterruptBudgetOffset{-1};
    std::int32_t initialFeedbackCellInterruptBudget{0};
    std::int32_t feedbackVectorClosureFeedbackCellArrayOffset{-1};

    template <class T>
    [[nodiscard]] static auto readGlobalRaw(const v8::Global<T>& handle) noexcept -> v8::internal::Address {
        if (handle.IsEmpty()) {
            return 0;
        }
        const v8::internal::Address* slot = nullptr;
        std::memcpy(static_cast<void*>(&slot),
                    static_cast<const void*>(std::addressof(handle)), // NOLINT(bugprone-undefined-memory-manipulation)
                    sizeof(slot));
        return slot != nullptr ? *slot : 0;
    }

    [[nodiscard]] static auto unwrapLocal(const v8::Local<v8::Value> value) noexcept -> v8::internal::Address {
        if (value.IsEmpty()) {
            return 0;
        }
        return v8::internal::ValueHelper::ValueAsAddress(*value);
    }

    [[nodiscard]] static auto unwrapData(const v8::Local<v8::Data> value) noexcept -> v8::internal::Address {
        if (value.IsEmpty()) {
            return 0;
        }
        return v8::internal::ValueHelper::ValueAsAddress(*value);
    }

    [[nodiscard]] static auto wrapAddress(v8::Isolate* isolate, v8::internal::Address addr) noexcept
            -> v8::Local<v8::Value>;

    [[nodiscard]] static constexpr bool isSmi(const v8::internal::Address value) noexcept {
        return (value & static_cast<v8::internal::Address>(v8::internal::kSmiTagMask)) ==
               static_cast<v8::internal::Address>(v8::internal::kSmiTag);
    }

    [[nodiscard]] static constexpr bool isHeapObject(const v8::internal::Address value) noexcept {
        return value >= 0x10000ULL && v8::internal::Internals::HasHeapObjectTag(value);
    }

    [[nodiscard]] static constexpr bool isWeakHeapObject(const v8::internal::Address value) noexcept {
        return value >= 0x10000ULL && (value & static_cast<v8::internal::Address>(v8::internal::kHeapObjectTagMask)) ==
                                              static_cast<v8::internal::Address>(v8::internal::kWeakHeapObjectTag);
    }

    [[nodiscard]] static constexpr auto clearWeak(const v8::internal::Address value) noexcept -> v8::internal::Address {
        if (value == kClearedWeakHeapObjectLower32) {
            return 0;
        }
        return isWeakHeapObject(value) ? value & ~static_cast<v8::internal::Address>(2) : value;
    }

    [[nodiscard]] static constexpr auto smiToInt(const v8::internal::Address value) noexcept -> std::int32_t {
        return v8::internal::Internals::SmiValue(value);
    }

    [[nodiscard]] static constexpr auto intToSmi(const std::int32_t value) noexcept -> v8::internal::Address {
        return v8::internal::Internals::IntToSmi(value);
    }

    template <typename T>
    [[nodiscard]] static auto readRaw(const v8::internal::Address heapObj, const std::int32_t offset) noexcept -> T {
        T          val{};
        const auto addr = heapObj - v8::internal::kHeapObjectTag + static_cast<std::ptrdiff_t>(offset);
        std::memcpy(&val, reinterpret_cast<const void*>(addr), sizeof(T));
        return val;
    }

    template <typename T>
    static void writeRaw(const v8::internal::Address heapObj, const std::int32_t offset, T val) noexcept {
        const auto addr = heapObj - v8::internal::kHeapObjectTag + static_cast<std::ptrdiff_t>(offset);
        std::memcpy(reinterpret_cast<void*>(addr), &val, sizeof(T));
    }

    [[nodiscard]] auto readTaggedMain(const v8::internal::Address heapObj, const std::int32_t offset) const noexcept
            -> v8::internal::Address {
        if (pointerCompression) {
            const auto raw = readRaw<std::uint32_t>(heapObj, offset);
            if ((raw & 1u) == 0u || raw == kClearedWeakHeapObjectLower32) {
                return raw;
            }
            return mainCageBase + static_cast<v8::internal::Address>(raw);
        }
        return readRaw<v8::internal::Address>(heapObj, offset);
    }

    [[nodiscard]] auto readTaggedTrusted(const v8::internal::Address heapObj, const std::int32_t offset) const noexcept
            -> v8::internal::Address {
        if (pointerCompression) {
            const auto raw = readRaw<std::uint32_t>(heapObj, offset);
            if ((raw & 1u) == 0u || raw == kClearedWeakHeapObjectLower32) {
                return raw;
            }
            const auto base = sandboxEnabled && trustedCageBase != 0 ? trustedCageBase : mainCageBase;
            return base + static_cast<v8::internal::Address>(raw);
        }
        return readRaw<v8::internal::Address>(heapObj, offset);
    }

    void writeTaggedMain(const v8::internal::Address heapObj,
                         const std::int32_t          offset,
                         const v8::internal::Address value) const noexcept {
        if (pointerCompression) {
            writeRaw<std::uint32_t>(heapObj, offset, static_cast<std::uint32_t>(value));
        } else {
            writeRaw<v8::internal::Address>(heapObj, offset, value);
        }
    }

    [[nodiscard]] auto resolveTrustedPointerHandle(std::uint32_t handle) const noexcept -> v8::internal::Address;
    [[nodiscard]] auto resolveCodePointerHandle(std::uint32_t handle) const noexcept -> v8::internal::Address;
    [[nodiscard]] auto extractBytecodeFromCodeOrData(v8::internal::Address dataObj) const noexcept
            -> v8::internal::Address;
    [[nodiscard]] auto readBytecodeSelfTrustedHandle(v8::internal::Address bytecodeArray) const noexcept
            -> std::uint32_t;
    [[nodiscard]] auto readBytecodeWrapper(v8::internal::Address bytecodeArray) const noexcept -> v8::internal::Address;
    [[nodiscard]] auto makeBytecodeStrongRoot(v8::Isolate* isolate, v8::internal::Address bytecodeArray) const noexcept
            -> v8::Local<v8::Value>;
    [[nodiscard]] auto resolveBytecodeFromStrongRoot(v8::internal::Address strongRootAddr) const noexcept
            -> v8::internal::Address;
    [[nodiscard]] auto resolveTrustedDataRawFromStrongRoot(v8::internal::Address strongRootAddr) const noexcept
            -> std::uint64_t;
    [[nodiscard]] bool isValidBytecodeTrustedDataRaw(std::uint64_t raw) const noexcept;
    [[nodiscard]] bool pinSfiAgainstBytecodeFlushing(v8::internal::Address sfi) const noexcept;
    void               restoreSfiAllowLazyCompilation(v8::internal::Address sfi, bool wasAllowLazy) const noexcept;

    [[nodiscard]] auto readSfiBytecodeArray(v8::internal::Address sfi) const noexcept -> v8::internal::Address;
    [[nodiscard]] auto readSfiBytecodeArrayFast(const v8::internal::Address sfi) const noexcept
            -> v8::internal::Address {
        if (!isHeapObject(sfi) || sfiTrustedFunctionDataOffset < 0) {
            return 0;
        }
        if (sfiTrustedFunctionDataIsIndirect && pointerCompression && bytecodeArrayMapWord != 0 &&
            trustedPointerTableBase != nullptr && trustedCageBase != 0) {
            const auto handle = readRaw<std::uint32_t>(sfi, sfiTrustedFunctionDataOffset);
            if (handle == 0) {
                return 0;
            }
            if ((handle & v8::internal::kCodePointerHandleMarker) == 0) {
                const std::uint32_t index = handle >> v8::internal::kTrustedPointerHandleShift;
                const auto raw   = std::atomic_ref(*(reinterpret_cast<std::uint64_t*>(trustedPointerTableBase) + index))
                                           .load(std::memory_order_acquire);
                const auto low32 = static_cast<std::uint32_t>(raw);
                if ((low32 & 3u) != 1u || low32 < 0x1000u ||
                    ((raw >> 32) & 0xFFFFu) != ((trustedCageBase >> 32) & 0xFFFFu)) {
                    return 0;
                }
                const auto obj = trustedCageBase + static_cast<v8::internal::Address>(low32);
                return readRaw<std::uint32_t>(obj, v8::internal::Internals::kHeapObjectMapOffset) ==
                                       bytecodeArrayMapWord
                               ? obj
                               : 0;
            }
            return readSfiBytecodeArray(sfi);
        }
        return readSfiBytecodeArray(sfi);
    }
    [[nodiscard]] auto readSfiTrustedDataRaw(v8::internal::Address sfi) const noexcept -> std::uint64_t;
    [[nodiscard]] auto readSfiBytecodeTrustedDataRaw(v8::internal::Address sfi) const noexcept -> std::uint64_t;
    void               writeSfiTrustedDataRaw(v8::internal::Address sfi, std::uint64_t raw) const noexcept;
    [[nodiscard]] bool isSfiCompiledToBaselineOrJit(v8::internal::Address sfi) const noexcept;
    [[nodiscard]] auto readDispatchEntrypoint(std::uint32_t handle) const noexcept -> std::uintptr_t;
    [[nodiscard]] auto readDispatchCodeFromEntry(std::uintptr_t entryAddr) const noexcept -> v8::internal::Address;
    [[nodiscard]] auto readDispatchCode(std::uint32_t handle) const noexcept -> v8::internal::Address;
    [[nodiscard]] bool isJsBaselineOrOptimizedCode(v8::internal::Address codeObj) const noexcept;
    [[nodiscard]] bool canInspectDeoptBytecodes() const noexcept;
    [[nodiscard]] bool canInspectOptimizationId() const noexcept;
    [[nodiscard]] auto readIsolateNextOptimizationId(v8::Isolate* isolate) const noexcept -> std::int32_t;
    [[nodiscard]] auto readCodeOptimizationId(v8::internal::Address codeObj) const noexcept -> std::int32_t;
    [[nodiscard]] bool codeReferencesAnyBytecode(v8::internal::Address                  codeObj,
                                                 std::span<const v8::internal::Address> bytecodes) const noexcept;
    [[nodiscard]] bool canFastScanDispatchTable() const noexcept;
    [[nodiscard]] bool isJsFunctionJitCompiled(v8::internal::Address fn) const noexcept;

    [[nodiscard]] auto readInstanceTypeFast(const v8::internal::Address heapObj) const noexcept -> std::uint16_t {
        if (!isHeapObject(heapObj)) {
            return kInvalidInstanceType;
        }
        if (pointerCompression) {
            const auto rawMap = readRaw<std::uint32_t>(heapObj, v8::internal::Internals::kHeapObjectMapOffset);
            if ((rawMap & 3u) != 1u) {
                return kInvalidInstanceType;
            }
            return readRaw<std::uint16_t>(mainCageBase + static_cast<v8::internal::Address>(rawMap),
                                          v8::internal::Internals::kMapInstanceTypeOffset);
        }
        const auto map = readRaw<v8::internal::Address>(heapObj, v8::internal::Internals::kHeapObjectMapOffset);
        if (!isHeapObject(map)) {
            return kInvalidInstanceType;
        }
        return readRaw<std::uint16_t>(map, v8::internal::Internals::kMapInstanceTypeOffset);
    }

    [[nodiscard]] auto readConstantPoolData(const v8::internal::Address pool) const noexcept -> const void* {
        if (!isHeapObject(pool)) {
            return nullptr;
        }
        return reinterpret_cast<const void*>(pool - v8::internal::kHeapObjectTag +
                                             static_cast<std::ptrdiff_t>(constantPoolElementsOffset));
    }

    [[nodiscard]] auto readFixedArrayData(const v8::internal::Address arr) const noexcept -> const void* {
        if (!isHeapObject(arr)) {
            return nullptr;
        }
        return reinterpret_cast<const void*>(arr - v8::internal::kHeapObjectTag +
                                             static_cast<std::ptrdiff_t>(fixedArrayElementsOffset));
    }

    [[nodiscard]] auto readObjectBoilerplateData(const v8::internal::Address bp) const noexcept -> const void* {
        if (!isHeapObject(bp)) {
            return nullptr;
        }
        return reinterpret_cast<const void*>(bp - v8::internal::kHeapObjectTag +
                                             static_cast<std::ptrdiff_t>(objectBoilerplateElementsOffset));
    }

    [[nodiscard]] auto readObjectBoilerplateElementCount(const v8::internal::Address bp) const noexcept
            -> std::int32_t {
        const std::int32_t rawLen = readFixedArrayLength(bp);
        if (rawLen <= 0 || rawLen > 2048) {
            return 0;
        }
        if (objectBoilerplateLengthIsPairs) {
            return rawLen * 2;
        }
        const std::int32_t count = rawLen - objectBoilerplateLengthBias;
        return count > 0 ? count : 0;
    }

    [[nodiscard]] auto readFixedArrayLength(v8::internal::Address arr) const noexcept -> std::int32_t;
    [[nodiscard]] auto readFixedArrayElement(v8::internal::Address arr, std::int32_t index) const noexcept
            -> v8::internal::Address;
    [[nodiscard]] auto readConstantPoolLength(v8::internal::Address pool) const noexcept -> std::int32_t;
    [[nodiscard]] auto readConstantPoolElement(v8::internal::Address pool, std::int32_t index) const noexcept
            -> v8::internal::Address;
    void writeConstantPoolElement(v8::internal::Address pool,
                                  std::int32_t          index,
                                  v8::internal::Address value) const noexcept;

    [[nodiscard]] auto readBytecodeLength(v8::internal::Address bytecodeArray) const noexcept -> std::int32_t;
    [[nodiscard]] auto readBytecodeBytes(v8::internal::Address bytecodeArray) const noexcept -> const std::uint8_t*;
    [[nodiscard]] auto writableBytecodeBytes(v8::internal::Address bytecodeArray) const noexcept -> std::uint8_t*;
    [[nodiscard]] auto readBytecodeConstantPool(v8::internal::Address bytecodeArray) const noexcept
            -> v8::internal::Address;
    [[nodiscard]] auto readBytecodeHandlerTable(v8::internal::Address bytecodeArray) const noexcept
            -> v8::internal::Address;
    [[nodiscard]] auto readBytecodeFrameSize(v8::internal::Address bytecodeArray) const noexcept -> std::int32_t;
    [[nodiscard]] auto readBytecodeParameterCount(v8::internal::Address bytecodeArray) const noexcept -> std::int32_t;

    [[nodiscard]] auto readHandlerTableLength(v8::internal::Address handlerTable) const noexcept -> std::int32_t;
    [[nodiscard]] auto readHandlerTableData(v8::internal::Address handlerTable) const noexcept -> const std::uint8_t*;

    [[nodiscard]] auto readJsFunctionSfi(v8::internal::Address fn) const noexcept -> v8::internal::Address;
    void               writeJsFunctionSfi(v8::internal::Address fn, v8::internal::Address sfi) const noexcept;
    [[nodiscard]] auto readJsFunctionContext(v8::internal::Address fn) const noexcept -> v8::internal::Address;
    void               writeJsFunctionContext(v8::internal::Address fn, v8::internal::Address ctx) const noexcept;
    [[nodiscard]] auto readJsFunctionFeedbackCell(v8::internal::Address fn) const noexcept -> v8::internal::Address;
    void               clearFeedbackCellValue(v8::internal::Address feedbackCell) const noexcept;
    void               resetFeedbackCellInterruptBudget(v8::internal::Address feedbackCell) const noexcept;
    [[nodiscard]] auto readJsFunctionDispatchHandle(v8::internal::Address fn) const noexcept -> std::uint32_t;

    [[nodiscard]] auto readSfiFeedbackMetadata(v8::internal::Address sfi) const noexcept -> v8::internal::Address;
    void               writeSfiFeedbackMetadata(v8::internal::Address sfi, v8::internal::Address fm) const noexcept;
    [[nodiscard]] auto readSfiNameOrScopeInfo(v8::internal::Address sfi) const noexcept -> v8::internal::Address;
    void               writeSfiNameOrScopeInfo(v8::internal::Address sfi, v8::internal::Address val) const noexcept;
    [[nodiscard]] auto readSfiFormalParamCount(v8::internal::Address sfi) const noexcept -> std::uint16_t;
    [[nodiscard]] auto readSfiFlags(v8::internal::Address sfi) const noexcept -> std::uint32_t;
    void               writeSfiFlags(v8::internal::Address sfi, std::uint32_t flags) const noexcept;
    [[nodiscard]] auto readSfiScript(v8::internal::Address sfi) const noexcept -> v8::internal::Address;
    [[nodiscard]] auto readScriptIdFast(v8::internal::Address script) const noexcept -> std::int32_t;
    [[nodiscard]] auto readScriptInfos(v8::internal::Address script) const noexcept -> v8::internal::Address;
    [[nodiscard]] auto readScriptSource(v8::internal::Address script) const noexcept -> v8::internal::Address;
    [[nodiscard]] auto readScriptName(v8::Isolate* isolate, v8::internal::Address script) const -> std::string;
    [[nodiscard]] bool
    readUncompiledSourceRange(v8::internal::Address sfi, std::int32_t& outStart, std::int32_t& outEnd) const noexcept;

    struct StringViewSpan {
        const std::uint8_t*  oneByte{nullptr};
        const std::uint16_t* twoByte{nullptr};
        std::size_t          length{0};
    };
    [[nodiscard]] bool
    tryViewFlatString(v8::Isolate* isolate, v8::internal::Address strObj, StringViewSpan& out) const noexcept;

    bool resetDispatchEntryToInterpreter(std::uintptr_t entryAddr) const noexcept;
    bool resetDispatchHandleToInterpreter(std::uint32_t handle) const noexcept;

    [[nodiscard]] bool isStringObject(v8::internal::Address obj) const noexcept;
    [[nodiscard]] auto tryReadString(v8::Isolate* isolate, v8::internal::Address obj) const
            -> std::optional<std::string>;
    [[nodiscard]] auto tryReadNumber(v8::Isolate* isolate, v8::internal::Address obj) const -> std::optional<double>;

    bool resetFunctionDispatchToInterpreter(v8::internal::Address fn) const noexcept;

    [[nodiscard]] auto summary() const -> std::string;
};

class V8AbiProbe {
public:
    [[nodiscard]] static auto calibrate(v8::Isolate* isolate, v8::Local<v8::Context> context) -> Expected<V8AbiLayout>;
};

[[nodiscard]] bool HasAvx2Support() noexcept;
[[nodiscard]] bool IsExecutableAddress(std::uintptr_t addr) noexcept;
[[nodiscard]] bool ReadMemoryChecked(std::uintptr_t addr, void* out, std::size_t bytes) noexcept;

} // namespace CloverNT::Core::JsHook
