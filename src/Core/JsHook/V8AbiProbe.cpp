#include <CloverNT/Core/JsHook/V8AbiProbe.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <format>
#include <limits>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#if defined(__x86_64__) || defined(_M_X64)
    #if defined(_MSC_VER)
        #include <intrin.h>
    #endif
#endif

#if defined(CloverNT_SYSTEM_WINDOWS)
    #ifndef WIN32_LEAN_AND_MEAN
        #define WIN32_LEAN_AND_MEAN
    #endif
    #ifndef NOMINMAX
        #define NOMINMAX
    #endif
    #include <Windows.h>
#elif defined(CloverNT_SYSTEM_LINUX)
    #include <fcntl.h>
    #include <unistd.h>
#elif defined(CloverNT_SYSTEM_MACOS)
    #include <mach/mach.h>
    #include <mach/mach_vm.h>
#endif

namespace CloverNT::Core::JsHook {

namespace {

    using Addr = v8::internal::Address;
    using I    = v8::internal::Internals;

    [[nodiscard]] auto MakeJsHookError(std::string message, CommonErrorCode code = CommonErrorCode::OperationFailed)
            -> Error {
        return Error{
                .category = ErrorCategory::System,
                .code     = static_cast<std::int32_t>(code),
                .message  = std::move(message),
        };
    }

    [[nodiscard]] bool IsPlausibleUserPointer(const Addr addr) noexcept {
        if (addr < 0x10000ULL) {
            return false;
        }
#if defined(CloverNT_SYSTEM_WINDOWS) && (defined(CloverNT_ARCH_X64) || defined(CloverNT_ARCH_ARM64))
        if (addr >= 0x0000800000000000ULL) {
            return false;
        }
#elif defined(CloverNT_ARCH_X64) || defined(CloverNT_ARCH_ARM64)
        if (addr >= 0x0100000000000000ULL) {
            return false;
        }
#endif
        return true;
    }

    [[nodiscard]] bool IsPlausibleHeapObject(const Addr addr) noexcept {
        return (addr & 3u) == 1u && IsPlausibleUserPointer(addr - v8::internal::kHeapObjectTag);
    }

    class SafeMemoryReader {
    public:
        SafeMemoryReader() {
#if defined(CloverNT_SYSTEM_LINUX)
            refreshLinuxMaps();
#endif
        }

        [[nodiscard]] bool isReadable(const std::uintptr_t addr, const std::size_t bytes) noexcept {
            if (bytes == 0 || !IsPlausibleUserPointer(addr) ||
                addr > std::numeric_limits<std::uintptr_t>::max() - bytes) {
                return false;
            }
            const std::uintptr_t end = addr + bytes;
            if (addr >= mCacheStart && end <= mCacheEnd) {
                return true;
            }
#if defined(CloverNT_SYSTEM_WINDOWS)
            MEMORY_BASIC_INFORMATION mbi{};
            if (::VirtualQuery(reinterpret_cast<LPCVOID>(addr), &mbi, sizeof(mbi)) == 0 || mbi.State != MEM_COMMIT) {
                return false;
            }
            constexpr DWORD kBad  = PAGE_NOACCESS | PAGE_GUARD;
            constexpr DWORD kRead = PAGE_READONLY | PAGE_READWRITE | PAGE_WRITECOPY | PAGE_EXECUTE_READ |
                                    PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY;
            if ((mbi.Protect & kBad) != 0 || (mbi.Protect & kRead) == 0) {
                return false;
            }
            const auto rStart = reinterpret_cast<std::uintptr_t>(mbi.BaseAddress);
            const auto rEnd   = rStart + mbi.RegionSize;
            if (rEnd <= addr) {
                return false;
            }
            if (end > rEnd) {
                return isReadable(rEnd, end - rEnd);
            }
            mCacheStart = rStart;
            mCacheEnd   = rEnd;
            return true;
#elif defined(CloverNT_SYSTEM_MACOS)
            mach_vm_address_t              regionAddr = addr;
            mach_vm_size_t                 regionSize = 0;
            vm_region_basic_info_data_64_t info{};
            mach_msg_type_number_t         infoCount  = VM_REGION_BASIC_INFO_COUNT_64;
            mach_port_t                    objectName = MACH_PORT_NULL;
            if (::mach_vm_region(::mach_task_self(),
                                 &regionAddr,
                                 &regionSize,
                                 VM_REGION_BASIC_INFO_64,
                                 reinterpret_cast<vm_region_info_t>(&info),
                                 &infoCount,
                                 &objectName) != KERN_SUCCESS) {
                return false;
            }
            if (addr < regionAddr || (info.protection & VM_PROT_READ) == 0 || regionSize == 0) {
                return false;
            }
            const auto rEnd = static_cast<std::uintptr_t>(regionAddr + regionSize);
            if (rEnd <= addr) {
                return false;
            }
            if (end > rEnd) {
                return isReadable(rEnd, end - rEnd);
            }
            mCacheStart = static_cast<std::uintptr_t>(regionAddr);
            mCacheEnd   = rEnd;
            return true;
#elif defined(CloverNT_SYSTEM_LINUX)
            auto checkCached = [&]() -> bool {
                auto it = std::ranges::upper_bound(mLinuxRanges, addr, {}, &Range::start);
                if (it == mLinuxRanges.begin()) {
                    return false;
                }
                --it;
                if (addr >= it->start && end <= it->end) {
                    mCacheStart = it->start;
                    mCacheEnd   = it->end;
                    return true;
                }
                return false;
            };
            if (checkCached()) {
                return true;
            }
            refreshLinuxMaps();
            return checkCached();
#else
            return true;
#endif
        }

        template <typename T>
        [[nodiscard]] bool readRawAddr(const std::uintptr_t addr, T& out) noexcept {
            if (!isReadable(addr, sizeof(T))) {
                return false;
            }
            std::memcpy(&out, reinterpret_cast<const void*>(addr), sizeof(T));
            return true;
        }

        template <typename T>
        [[nodiscard]] bool readObj(const Addr heapObj, const std::int32_t offset, T& out) noexcept {
            if (!IsPlausibleHeapObject(heapObj) || offset < 0) {
                return false;
            }
            return readRawAddr(heapObj - v8::internal::kHeapObjectTag + static_cast<std::ptrdiff_t>(offset), out);
        }

        [[nodiscard]] bool
        readTaggedMain(const V8AbiLayout& abi, const Addr heapObj, const std::int32_t offset, Addr& out) noexcept {
            if (abi.pointerCompression) {
                std::uint32_t raw = 0;
                if (!readObj(heapObj, offset, raw)) {
                    return false;
                }
                out = (raw & 1u) == 0u || raw == V8AbiLayout::kClearedWeakHeapObjectLower32
                              ? static_cast<Addr>(raw)
                              : abi.mainCageBase + static_cast<Addr>(raw);
                return true;
            }
            return readObj(heapObj, offset, out);
        }

        [[nodiscard]] bool
        readTaggedTrusted(const V8AbiLayout& abi, const Addr heapObj, const std::int32_t offset, Addr& out) noexcept {
            if (abi.pointerCompression) {
                std::uint32_t raw = 0;
                if (!readObj(heapObj, offset, raw)) {
                    return false;
                }
                if ((raw & 1u) == 0u || raw == V8AbiLayout::kClearedWeakHeapObjectLower32) {
                    out = raw;
                    return true;
                }
                const auto base =
                        abi.sandboxEnabled && abi.trustedCageBase != 0 ? abi.trustedCageBase : abi.mainCageBase;
                out = base + static_cast<Addr>(raw);
                return true;
            }
            return readObj(heapObj, offset, out);
        }

        [[nodiscard]] auto readMap(const V8AbiLayout& abi, const Addr heapObj) noexcept -> Addr {
            if (!IsPlausibleHeapObject(heapObj)) {
                return 0;
            }
            Addr map = 0;
            if (abi.pointerCompression) {
                std::uint32_t rawMap = 0;
                if (!readObj(heapObj, I::kHeapObjectMapOffset, rawMap) || (rawMap & 3u) != 1u) {
                    return 0;
                }
                map = abi.mainCageBase + static_cast<Addr>(rawMap);
            } else {
                if (!readObj(heapObj, I::kHeapObjectMapOffset, map)) {
                    return 0;
                }
            }
            return IsPlausibleHeapObject(map) ? map : 0;
        }

        [[nodiscard]] auto readInstanceType(const V8AbiLayout& abi, const Addr heapObj) noexcept -> std::uint16_t {
            const Addr map = readMap(abi, heapObj);
            if (map == 0) {
                return V8AbiLayout::kInvalidInstanceType;
            }
            if (abi.instanceTypeMap != V8AbiLayout::kInvalidInstanceType) {
                const Addr    m2     = readMap(abi, map);
                std::uint16_t m2Type = V8AbiLayout::kInvalidInstanceType;
                if (m2 == 0 || readMap(abi, m2) != m2 || !readObj(m2, I::kMapInstanceTypeOffset, m2Type) ||
                    m2Type != abi.instanceTypeMap) {
                    return V8AbiLayout::kInvalidInstanceType;
                }
            }
            std::uint16_t itype = V8AbiLayout::kInvalidInstanceType;
            return readObj(map, I::kMapInstanceTypeOffset, itype) ? itype : V8AbiLayout::kInvalidInstanceType;
        }

        [[nodiscard]] auto resolveTrustedHandle(const V8AbiLayout& abi, const std::uint32_t handle) noexcept -> Addr {
            if (!abi.sandboxEnabled || abi.trustedPointerTableBase == nullptr || handle == 0 ||
                (handle & v8::internal::kCodePointerHandleMarker) != 0) {
                return 0;
            }
            const std::uint32_t index = handle >> v8::internal::kTrustedPointerHandleShift;
            std::uint64_t       raw   = 0;
            if (!readRawAddr(reinterpret_cast<std::uintptr_t>(abi.trustedPointerTableBase) +
                                     static_cast<std::uintptr_t>(index) * sizeof(std::uint64_t),
                             raw) ||
                raw == 0) {
                return 0;
            }
            if (abi.pointerCompression && abi.trustedCageBase != 0) {
                const auto low32 = static_cast<std::uint32_t>(raw);
                if ((low32 & 3u) != 1u || low32 < 0x1000u ||
                    ((raw >> 32) & 0xFFFFu) != ((abi.trustedCageBase >> 32) & 0xFFFFu)) {
                    return 0;
                }
                return abi.trustedCageBase + static_cast<Addr>(low32);
            }
            const Addr ptr = raw & 0x0000FFFFFFFFFFFFULL;
            return IsPlausibleHeapObject(ptr) ? ptr : 0;
        }

        [[nodiscard]] auto resolveCodeHandle(const V8AbiLayout& abi, const std::uint32_t handle) noexcept -> Addr {
            if (!abi.sandboxEnabled || abi.codePointerTableBase == 0 || handle == 0 ||
                (handle & v8::internal::kCodePointerHandleMarker) == 0) {
                return 0;
            }
            const std::uint32_t index = handle >> v8::internal::kCodePointerHandleShift;
            const auto    entryAddr   = abi.codePointerTableBase +
                                        static_cast<std::uintptr_t>(index) * v8::internal::kCodePointerTableEntrySize;
            std::uint64_t entrypoint  = 0;
            if (!readRawAddr(entryAddr + v8::internal::kCodePointerTableEntryEntrypointOffset, entrypoint) ||
                entrypoint == 0 || (entrypoint >> 48) != 0) {
                return 0;
            }
            std::uint64_t raw = 0;
            if (!readRawAddr(entryAddr + v8::internal::kCodePointerTableEntryCodeObjectOffset, raw) || raw == 0 ||
                (raw & 2ULL) != 0) {
                return 0;
            }
            const Addr ptr = (raw & 0x0000FFFFFFFFFFFFULL) | v8::internal::kHeapObjectTag;
            return IsPlausibleHeapObject(ptr) ? ptr : 0;
        }

        [[nodiscard]] bool isString(const V8AbiLayout& abi, const Addr candidate) noexcept {
            const auto itype = readInstanceType(abi, candidate);
            return itype != V8AbiLayout::kInvalidInstanceType &&
                   itype < static_cast<std::uint16_t>(I::kFirstNonstringType);
        }

    private:
        std::uintptr_t mCacheStart{0};
        std::uintptr_t mCacheEnd{0};
#if defined(CloverNT_SYSTEM_LINUX)
        struct Range {
            std::uintptr_t start;
            std::uintptr_t end;
        };
        std::vector<Range> mLinuxRanges;

        void refreshLinuxMaps() noexcept {
            mLinuxRanges.clear();
            const int fd = ::open("/proc/self/maps", O_RDONLY);
            if (fd < 0) {
                return;
            }
            std::string buf;
            char        chunk[4096];
            for (;;) {
                const ssize_t n = ::read(fd, chunk, sizeof(chunk));
                if (n <= 0) {
                    break;
                }
                buf.append(chunk, static_cast<std::size_t>(n));
            }
            ::close(fd);
            auto parseHex = [](const std::string_view sv) noexcept -> std::uintptr_t {
                std::uintptr_t v = 0;
                for (const char c: sv) {
                    std::uintptr_t d = 0;
                    if (c >= '0' && c <= '9') {
                        d = static_cast<std::uintptr_t>(c - '0');
                    } else if (c >= 'a' && c <= 'f') {
                        d = static_cast<std::uintptr_t>(c - 'a' + 10);
                    } else if (c >= 'A' && c <= 'F') {
                        d = static_cast<std::uintptr_t>(c - 'A' + 10);
                    } else {
                        break;
                    }
                    v = (v << 4) | d;
                }
                return v;
            };
            std::size_t pos = 0;
            while (pos < buf.size()) {
                const std::size_t nl   = buf.find('\n', pos);
                const std::size_t endL = nl == std::string::npos ? buf.size() : nl;
                const auto        line = std::string_view(buf).substr(pos, endL - pos);
                pos                    = nl == std::string::npos ? buf.size() : nl + 1;
                const auto dash        = line.find('-');
                const auto space       = line.find(' ');
                if (dash == std::string_view::npos || space == std::string_view::npos || space + 1 >= line.size() ||
                    line[space + 1] != 'r') {
                    continue;
                }
                const auto start = parseHex(line.substr(0, dash));
                const auto end   = parseHex(line.substr(dash + 1, space - dash - 1));
                if (end <= start) {
                    continue;
                }
                if (!mLinuxRanges.empty() && mLinuxRanges.back().end == start) {
                    mLinuxRanges.back().end = end;
                } else {
                    mLinuxRanges.push_back(Range{start, end});
                }
            }
        }
#endif
    };

    [[nodiscard]] auto CompileScriptWithMeta(v8::Isolate*                 isolate,
                                             const v8::Local<v8::Context> context,
                                             const std::string_view       sourceUtf8,
                                             const std::string_view       resourceName,
                                             int&                         outScriptId) -> v8::MaybeLocal<v8::Value> {
        v8::Local<v8::String> src;
        if (!v8::String::NewFromUtf8(
                     isolate, sourceUtf8.data(), v8::NewStringType::kNormal, static_cast<int>(sourceUtf8.size()))
                     .ToLocal(&src)) {
            return {};
        }
        v8::Local<v8::String> name;
        if (!v8::String::NewFromUtf8(
                     isolate, resourceName.data(), v8::NewStringType::kNormal, static_cast<int>(resourceName.size()))
                     .ToLocal(&name)) {
            return {};
        }
        const v8::ScriptOrigin     origin(name);
        v8::ScriptCompiler::Source compilerSource(src, origin);
        v8::Local<v8::Script>      script;
        if (!v8::ScriptCompiler::Compile(context, &compilerSource).ToLocal(&script)) {
            return {};
        }
        outScriptId = script->GetUnboundScript()->GetId();
        return script->Run(context);
    }

    [[nodiscard]] auto GetObjProp(v8::Isolate*                 isolate,
                                  const v8::Local<v8::Context> context,
                                  const v8::Local<v8::Object>  obj,
                                  const std::string_view       key) -> v8::Local<v8::Value> {
        v8::Local<v8::String> k;
        if (!v8::String::NewFromUtf8(isolate, key.data(), v8::NewStringType::kNormal, static_cast<int>(key.size()))
                     .ToLocal(&k)) {
            return {};
        }
        v8::Local<v8::Value> val;
        if (!obj->Get(context, k).ToLocal(&val)) {
            return {};
        }
        return val;
    }

    [[nodiscard]] auto ReadV8StringUtf8(v8::Isolate* isolate, const v8::Local<v8::String> str) -> std::string {
        if (str.IsEmpty()) {
            return {};
        }
#if defined(V8_MAJOR_VERSION) && (V8_MAJOR_VERSION > 13 || (V8_MAJOR_VERSION == 13 && V8_MINOR_VERSION >= 3))
        const std::size_t utf8Len = str->Utf8LengthV2(isolate);
        std::string       out(utf8Len, '\0');
        if (utf8Len > 0) {
            str->WriteUtf8V2(isolate, out.data(), utf8Len, v8::String::WriteFlags::kReplaceInvalidUtf8);
        }
        return out;
#else
        const int   utf8Len = str->Utf8Length(isolate);
        std::string out(utf8Len > 0 ? static_cast<std::size_t>(utf8Len) : 0, '\0');
        if (utf8Len > 0) {
            str->WriteUtf8(isolate, out.data(), utf8Len, nullptr, v8::String::NO_NULL_TERMINATION);
        }
        return out;
#endif
    }

    [[nodiscard]] bool SafeCheckHeapObjectStringMatches(SafeMemoryReader&      mem,
                                                        v8::Isolate*           isolate,
                                                        const V8AbiLayout&     abi,
                                                        const Addr             candidate,
                                                        const std::string_view expected) {
        if (!mem.isString(abi, candidate)) {
            return false;
        }
        const auto s = abi.tryReadString(isolate, candidate);
        return s && *s == expected;
    }

    struct ArrayMatchInfo {
        bool         matched{false};
        bool         lengthIsSmi{true};
        std::int32_t lengthOffset{v8::internal::kApiTaggedSize};
        std::int32_t elementsOffset{I::kFixedArrayHeaderSize};
        std::int32_t length{0};
    };

    [[nodiscard]] auto ProbeArrayForMagicStrings(SafeMemoryReader&      mem,
                                                 v8::Isolate*           isolate,
                                                 const V8AbiLayout&     abi,
                                                 const Addr             arr,
                                                 const std::string_view s1,
                                                 const std::string_view s2) -> ArrayMatchInfo {
        ArrayMatchInfo out{};
        if (!IsPlausibleHeapObject(arr)) {
            return out;
        }
        const auto tagged = static_cast<std::int32_t>(abi.taggedSize);
        struct CandLayout {
            std::int32_t lenOff;
            std::int32_t elemOff;
            bool         isSmi;
        };
        const std::array<CandLayout, 2> layouts = {{
                {.lenOff = tagged, .elemOff = 2 * tagged, .isSmi = true},
                {.lenOff = tagged, .elemOff = 2 * tagged, .isSmi = false},
        }};
        for (const auto& [lenOff, elemOff, isSmi]: layouts) {
            std::int32_t len = 0;
            if (isSmi) {
                Addr raw = 0;
                if (!mem.readTaggedMain(abi, arr, lenOff, raw) || !V8AbiLayout::isSmi(raw)) {
                    continue;
                }
                len = V8AbiLayout::smiToInt(raw);
            } else {
                if (!mem.readObj(arr, lenOff, len)) {
                    continue;
                }
            }
            if (len < 2 || len > 128) {
                continue;
            }
            bool found1 = false;
            bool found2 = false;
            for (std::int32_t i = 0; i < len; ++i) {
                Addr elem = 0;
                if (!mem.readTaggedMain(abi, arr, elemOff + i * tagged, elem)) {
                    break;
                }
                if (!found1 && SafeCheckHeapObjectStringMatches(mem, isolate, abi, elem, s1)) {
                    found1 = true;
                }
                if (!found2 && SafeCheckHeapObjectStringMatches(mem, isolate, abi, elem, s2)) {
                    found2 = true;
                }
                if (found1 && found2) {
                    out.matched        = true;
                    out.lengthIsSmi    = isSmi;
                    out.lengthOffset   = lenOff;
                    out.elementsOffset = elemOff;
                    out.length         = len;
                    return out;
                }
            }
        }
        return out;
    }

    template <typename InternalsT = I>
    [[nodiscard]] auto ProbeJsDispatchTableBase(v8::Isolate* isolate) noexcept -> std::uintptr_t {
        const auto isoAddr = reinterpret_cast<std::uintptr_t>(isolate);
        if constexpr (requires { InternalsT::kIsolateJSDispatchTableOffset; }) {

            std::uintptr_t base = 0;
            std::memcpy(&base,
                        reinterpret_cast<const void*>(isoAddr + InternalsT::kIsolateJSDispatchTableOffset),
                        sizeof(base));
            return base;
        } else if constexpr (requires { InternalsT::kJSDispatchTableOffset; }) {

            std::uintptr_t tableOrBase = 0;
            std::memcpy(&tableOrBase,
                        reinterpret_cast<const void*>(isoAddr + InternalsT::kJSDispatchTableOffset),
                        sizeof(tableOrBase));
            return tableOrBase;
        } else {
            return 0;
        }
    }

} // namespace

auto V8AbiLayout::wrapAddress(v8::Isolate* isolate, const v8::internal::Address addr) noexcept -> v8::Local<v8::Value> {
    if (isolate == nullptr || addr == 0) {
        return {};
    }
#ifdef V8_ENABLE_DIRECT_HANDLE
    return std::bit_cast<v8::Local<v8::Value>>(addr);
#else
    v8::Local<v8::Value> local = v8::Local<v8::Value>::New(isolate, v8::Undefined(isolate));
    auto*                slot  = std::bit_cast<v8::internal::Address*>(local);
    if (slot == nullptr) {
        return {};
    }
    *slot = addr;
    return local;
#endif
}

auto V8AbiLayout::resolveTrustedPointerHandle(const std::uint32_t handle) const noexcept -> Addr {
    if (!sandboxEnabled || trustedPointerTableBase == nullptr || handle == 0) {
        return 0;
    }
    if ((handle & v8::internal::kCodePointerHandleMarker) != 0) {
        return 0;
    }
    const std::uint32_t index    = handle >> v8::internal::kTrustedPointerHandleShift;
    auto*               entryPtr = reinterpret_cast<std::uint64_t*>(trustedPointerTableBase) + index;
    const auto          raw      = std::atomic_ref(*entryPtr).load(std::memory_order_acquire);
    if (raw == 0) {
        return 0;
    }
    if (pointerCompression && trustedCageBase != 0) {
        const auto low32 = static_cast<std::uint32_t>(raw);
        if ((low32 & 3u) != 1u || low32 < 0x1000u || ((raw >> 32) & 0xFFFFu) != ((trustedCageBase >> 32) & 0xFFFFu)) {
            return 0;
        }
        return trustedCageBase + static_cast<Addr>(low32);
    }

    const Addr ptr = raw & 0x0000FFFFFFFFFFFFULL;
    return isHeapObject(ptr) ? ptr : 0;
}

auto V8AbiLayout::resolveCodePointerHandle(const std::uint32_t handle) const noexcept -> Addr {
    if (!sandboxEnabled || codePointerTableBase == 0 || handle == 0 ||
        (handle & v8::internal::kCodePointerHandleMarker) == 0) {
        return 0;
    }
    const std::uint32_t index = handle >> v8::internal::kCodePointerHandleShift;
    const auto          entryAddr =
            codePointerTableBase + static_cast<std::uintptr_t>(index) * v8::internal::kCodePointerTableEntrySize;
    auto* epFieldPtr =
            reinterpret_cast<std::uint64_t*>(entryAddr + v8::internal::kCodePointerTableEntryEntrypointOffset);
    const auto ep = std::atomic_ref(*epFieldPtr).load(std::memory_order_acquire);
    if (ep == 0 || (ep >> 48) != 0) {
        return 0;
    }
    auto* codeFieldPtr =
            reinterpret_cast<std::uint64_t*>(entryAddr + v8::internal::kCodePointerTableEntryCodeObjectOffset);
    const auto raw = std::atomic_ref(*codeFieldPtr).load(std::memory_order_acquire);
    if (raw == 0 || (raw & 2ULL) != 0) {
        return 0;
    }
    const Addr ptr = (raw & 0x0000FFFFFFFFFFFFULL) | v8::internal::kHeapObjectTag;
    return IsPlausibleHeapObject(ptr) ? ptr : 0;
}

auto V8AbiLayout::extractBytecodeFromCodeOrData(const Addr dataObj) const noexcept -> Addr {
    if (!IsPlausibleHeapObject(dataObj)) {
        return 0;
    }
    const auto itype = readInstanceTypeFast(dataObj);
    if (itype == instanceTypeBytecodeArray) {
        return dataObj;
    }
    if (codeBytecodeFieldOffset < 0 || instanceTypeCode == 0 || itype != instanceTypeCode) {
        return 0;
    }

    auto unwrapInterpreterData = [&](const Addr cand) noexcept -> Addr {
        if (!IsPlausibleHeapObject(cand)) {
            return 0;
        }
        if (pointerCompression && bytecodeArrayMapWord != 0 &&
            readRaw<std::uint32_t>(cand, I::kHeapObjectMapOffset) == bytecodeArrayMapWord) {
            return cand;
        }
        const auto ct = readInstanceTypeFast(cand);
        if (ct == instanceTypeBytecodeArray) {
            return cand;
        }
        if (ct == kInvalidInstanceType ||
            ct < static_cast<std::uint16_t>(v8::internal::Internals::kFirstNonstringType)) {
            return 0;
        }
        const auto step     = static_cast<std::int32_t>(taggedSize);
        const auto startOff = sandboxEnabled ? 2 * step : step;
        for (std::int32_t off = startOff; off <= 3 * step; off += step) {
            const Addr inner = sandboxEnabled ? readTaggedTrusted(cand, off) : readTaggedMain(cand, off);
            if (IsPlausibleHeapObject(inner) && readInstanceTypeFast(inner) == instanceTypeBytecodeArray) {
                return inner;
            }
        }
        return 0;
    };

    const Addr cand = codeBytecodeFieldIsIndirect
                              ? resolveTrustedPointerHandle(readRaw<std::uint32_t>(dataObj, codeBytecodeFieldOffset))
                              : (sandboxEnabled ? readTaggedTrusted(dataObj, codeBytecodeFieldOffset)
                                                : readTaggedMain(dataObj, codeBytecodeFieldOffset));
    return unwrapInterpreterData(cand);
}

auto V8AbiLayout::readBytecodeSelfTrustedHandle(const Addr bytecodeArray) const noexcept -> std::uint32_t {
    if (!sandboxEnabled || !sfiTrustedFunctionDataIsIndirect || bytecodeSelfIndirectPointerOffset < 0 ||
        !IsPlausibleHeapObject(bytecodeArray)) {
        return 0;
    }
    const auto h = readRaw<std::uint32_t>(bytecodeArray, bytecodeSelfIndirectPointerOffset);
    if (h != 0 && (h & v8::internal::kCodePointerHandleMarker) == 0 &&
        resolveTrustedPointerHandle(h) == bytecodeArray) {
        return h;
    }
    return 0;
}

auto V8AbiLayout::readBytecodeWrapper(const Addr bytecodeArray) const noexcept -> Addr {
    if (!sandboxEnabled || !sfiTrustedFunctionDataIsIndirect || bytecodeWrapperOffset < 0 ||
        !IsPlausibleHeapObject(bytecodeArray)) {
        return 0;
    }
    const Addr wrapper = readTaggedMain(bytecodeArray, bytecodeWrapperOffset);
    if (!IsPlausibleHeapObject(wrapper)) {
        return 0;
    }
    if (instanceTypeBytecodeWrapper != 0 && readInstanceTypeFast(wrapper) != instanceTypeBytecodeWrapper) {
        return 0;
    }
    if (bytecodeWrapperBytecodeOffset >= 0) {
        const auto handle = readRaw<std::uint32_t>(wrapper, bytecodeWrapperBytecodeOffset);
        if (handle == 0 || (handle & v8::internal::kCodePointerHandleMarker) != 0 ||
            resolveTrustedPointerHandle(handle) != bytecodeArray) {
            return 0;
        }
    }
    return wrapper;
}

auto V8AbiLayout::makeBytecodeStrongRoot(v8::Isolate* isolate, const Addr bytecodeArray) const noexcept
        -> v8::Local<v8::Value> {
    if (isolate == nullptr || !IsPlausibleHeapObject(bytecodeArray)) {
        return {};
    }
    if (sfiTrustedFunctionDataIsIndirect) {
        const Addr wrapper = readBytecodeWrapper(bytecodeArray);
        return wrapper != 0 ? wrapAddress(isolate, wrapper) : v8::Local<v8::Value>{};
    }
    return wrapAddress(isolate, bytecodeArray);
}

auto V8AbiLayout::resolveBytecodeFromStrongRoot(const Addr strongRootAddr) const noexcept -> Addr {
    if (!IsPlausibleHeapObject(strongRootAddr)) {
        return 0;
    }
    if (!sfiTrustedFunctionDataIsIndirect) {
        if (pointerCompression && bytecodeArrayMapWord != 0) {
            return readRaw<std::uint32_t>(strongRootAddr, I::kHeapObjectMapOffset) == bytecodeArrayMapWord
                           ? strongRootAddr
                           : 0;
        }
        return readInstanceTypeFast(strongRootAddr) == instanceTypeBytecodeArray ? strongRootAddr : 0;
    }
    if (bytecodeWrapperBytecodeOffset < 0) {
        return 0;
    }
    if (instanceTypeBytecodeWrapper != 0 && readInstanceTypeFast(strongRootAddr) != instanceTypeBytecodeWrapper) {
        return 0;
    }
    const auto handle = readRaw<std::uint32_t>(strongRootAddr, bytecodeWrapperBytecodeOffset);
    const Addr bc     = resolveTrustedPointerHandle(handle);
    if (!IsPlausibleHeapObject(bc)) {
        return 0;
    }
    if (pointerCompression && bytecodeArrayMapWord != 0) {
        return readRaw<std::uint32_t>(bc, I::kHeapObjectMapOffset) == bytecodeArrayMapWord ? bc : 0;
    }
    return readInstanceTypeFast(bc) == instanceTypeBytecodeArray ? bc : 0;
}

auto V8AbiLayout::resolveTrustedDataRawFromStrongRoot(const Addr strongRootAddr) const noexcept -> std::uint64_t {
    if (!IsPlausibleHeapObject(strongRootAddr)) {
        return 0;
    }
    if (!sfiTrustedFunctionDataIsIndirect) {
        if (resolveBytecodeFromStrongRoot(strongRootAddr) == 0) {
            return 0;
        }
        return pointerCompression ? static_cast<std::uint32_t>(strongRootAddr)
                                  : static_cast<std::uint64_t>(strongRootAddr);
    }
    if (bytecodeWrapperBytecodeOffset < 0) {
        return 0;
    }
    if (instanceTypeBytecodeWrapper != 0 && readInstanceTypeFast(strongRootAddr) != instanceTypeBytecodeWrapper) {
        return 0;
    }
    const auto handle = readRaw<std::uint32_t>(strongRootAddr, bytecodeWrapperBytecodeOffset);
    return isValidBytecodeTrustedDataRaw(handle) ? handle : 0;
}

bool V8AbiLayout::isValidBytecodeTrustedDataRaw(const std::uint64_t raw) const noexcept {
    if (raw == 0) {
        return false;
    }
    if (sfiTrustedFunctionDataIsIndirect) {
        const auto handle = static_cast<std::uint32_t>(raw);
        if ((handle & v8::internal::kCodePointerHandleMarker) != 0) {
            return false;
        }
        const Addr obj = resolveTrustedPointerHandle(handle);
        if (!IsPlausibleHeapObject(obj)) {
            return false;
        }
        if (pointerCompression && bytecodeArrayMapWord != 0) {
            return readRaw<std::uint32_t>(obj, I::kHeapObjectMapOffset) == bytecodeArrayMapWord;
        }
        return readInstanceTypeFast(obj) == instanceTypeBytecodeArray;
    }
    const Addr obj = pointerCompression ? (mainCageBase + static_cast<Addr>(static_cast<std::uint32_t>(raw)))
                                        : static_cast<Addr>(raw);
    if (!IsPlausibleHeapObject(obj)) {
        return false;
    }
    if (pointerCompression && bytecodeArrayMapWord != 0) {
        return readRaw<std::uint32_t>(obj, I::kHeapObjectMapOffset) == bytecodeArrayMapWord;
    }
    return readInstanceTypeFast(obj) == instanceTypeBytecodeArray;
}

bool V8AbiLayout::pinSfiAgainstBytecodeFlushing(const Addr sfi) const noexcept {
    if (!IsPlausibleHeapObject(sfi) || sfiFlagsOffset < 0 || sfiFlagAllowLazyCompilationMask == 0) {
        return false;
    }
    const auto flags = readSfiFlags(sfi);
    if ((flags & sfiFlagAllowLazyCompilationMask) == 0) {
        return false;
    }
    writeSfiFlags(sfi, flags & ~sfiFlagAllowLazyCompilationMask);
    return true;
}

void V8AbiLayout::restoreSfiAllowLazyCompilation(const Addr sfi, const bool wasAllowLazy) const noexcept {
    if (!wasAllowLazy || !IsPlausibleHeapObject(sfi) || sfiFlagsOffset < 0 || sfiFlagAllowLazyCompilationMask == 0) {
        return;
    }
    const auto flags = readSfiFlags(sfi);
    if ((flags & sfiFlagAllowLazyCompilationMask) == 0) {
        writeSfiFlags(sfi, flags | sfiFlagAllowLazyCompilationMask);
    }
}

auto V8AbiLayout::readSfiTrustedDataRaw(const Addr sfi) const noexcept -> std::uint64_t {
    if (!IsPlausibleHeapObject(sfi) || sfiTrustedFunctionDataOffset < 0) {
        return 0;
    }
    if (sfiTrustedFunctionDataIsIndirect || pointerCompression) {
        return readRaw<std::uint32_t>(sfi, sfiTrustedFunctionDataOffset);
    }
    return readRaw<Addr>(sfi, sfiTrustedFunctionDataOffset);
}

auto V8AbiLayout::readSfiBytecodeTrustedDataRaw(const Addr sfi) const noexcept -> std::uint64_t {
    const auto raw = readSfiTrustedDataRaw(sfi);
    if (!sfiTrustedFunctionDataIsIndirect) {
        if (const Addr bc = readSfiBytecodeArray(sfi); bc != 0) {
            return pointerCompression ? static_cast<std::uint32_t>(bc) : static_cast<std::uint64_t>(bc);
        }
        return 0;
    }
    const auto handle = static_cast<std::uint32_t>(raw);
    if (isValidBytecodeTrustedDataRaw(handle)) {
        return handle;
    }
    if (const Addr bc = readSfiBytecodeArray(sfi); bc != 0) {
        if (const auto selfHandle = readBytecodeSelfTrustedHandle(bc); selfHandle != 0) {
            return selfHandle;
        }
        if (const Addr wrapper = readBytecodeWrapper(bc); wrapper != 0 && bytecodeWrapperBytecodeOffset >= 0) {
            if (const auto wHandle = readRaw<std::uint32_t>(wrapper, bytecodeWrapperBytecodeOffset);
                isValidBytecodeTrustedDataRaw(wHandle)) {
                return wHandle;
            }
        }
    }
    return 0;
}

void V8AbiLayout::writeSfiTrustedDataRaw(const Addr sfi, const std::uint64_t raw) const noexcept {
    if (!IsPlausibleHeapObject(sfi) || sfiTrustedFunctionDataOffset < 0) {
        return;
    }
    if (sfiTrustedFunctionDataIsIndirect || pointerCompression) {
        writeRaw<std::uint32_t>(sfi, sfiTrustedFunctionDataOffset, static_cast<std::uint32_t>(raw));
    } else {
        writeRaw<Addr>(sfi, sfiTrustedFunctionDataOffset, raw);
    }
}

auto V8AbiLayout::readSfiBytecodeArray(const Addr sfi) const noexcept -> Addr {
    if (!IsPlausibleHeapObject(sfi) || sfiTrustedFunctionDataOffset < 0) {
        return 0;
    }
    if (sfiTrustedFunctionDataIsIndirect) {
        const auto handle = readRaw<std::uint32_t>(sfi, sfiTrustedFunctionDataOffset);
        if (handle == 0) {
            return 0;
        }
        if ((handle & v8::internal::kCodePointerHandleMarker) == 0) {
            const Addr obj = resolveTrustedPointerHandle(handle);
            if (!IsPlausibleHeapObject(obj)) {
                return 0;
            }
            if (pointerCompression && bytecodeArrayMapWord != 0) {
                return readRaw<std::uint32_t>(obj, I::kHeapObjectMapOffset) == bytecodeArrayMapWord ? obj : 0;
            }
            return readInstanceTypeFast(obj) == instanceTypeBytecodeArray ? obj : 0;
        }
        return extractBytecodeFromCodeOrData(resolveCodePointerHandle(handle));
    }
    const Addr dataObj = readTaggedMain(sfi, sfiTrustedFunctionDataOffset);
    return extractBytecodeFromCodeOrData(dataObj);
}

bool V8AbiLayout::isSfiCompiledToBaselineOrJit(const Addr sfi) const noexcept {
    if (!IsPlausibleHeapObject(sfi) || sfiTrustedFunctionDataOffset < 0) {
        return false;
    }
    if (sfiTrustedFunctionDataIsIndirect) {
        const auto handle = readRaw<std::uint32_t>(sfi, sfiTrustedFunctionDataOffset);
        return (handle & v8::internal::kCodePointerHandleMarker) != 0;
    }
    const Addr dataObj = readTaggedMain(sfi, sfiTrustedFunctionDataOffset);
    if (!IsPlausibleHeapObject(dataObj) || instanceTypeCode == 0) {
        return false;
    }
    return readInstanceTypeFast(dataObj) == instanceTypeCode;
}

auto V8AbiLayout::readDispatchEntrypoint(const std::uint32_t handle) const noexcept -> std::uintptr_t {
    if (!jsDispatchTableValid || jsDispatchTableBase == 0 || jsDispatchEntrypointOffset < 0 || handle == 0) {
        return 0;
    }
    const auto idx       = handle >> jsDispatchHandleShift;
    const auto entryAddr = jsDispatchTableBase + static_cast<std::uintptr_t>(idx) * jsDispatchEntrySize;
    return std::atomic_ref(*reinterpret_cast<std::uintptr_t*>(entryAddr + jsDispatchEntrypointOffset))
            .load(std::memory_order_acquire);
}

auto V8AbiLayout::readDispatchCodeFromEntry(const std::uintptr_t entryAddr) const noexcept -> Addr {
    if (!jsDispatchTableValid || entryAddr == 0) {
        return 0;
    }
    if (jsDispatchCodeOffset >= 0) {
        if (pointerCompression) {
            const auto raw = std::atomic_ref(*reinterpret_cast<std::uint32_t*>(entryAddr + jsDispatchCodeOffset))
                                     .load(std::memory_order_acquire);
            if ((raw & 3u) != 1u || raw < 0x1000u) {
                return 0;
            }
            const auto base = sandboxEnabled && trustedCageBase != 0 ? trustedCageBase : mainCageBase;
            return base + static_cast<Addr>(raw);
        }
        const auto raw = std::atomic_ref(*reinterpret_cast<Addr*>(entryAddr + jsDispatchCodeOffset))
                                 .load(std::memory_order_acquire);
        return IsPlausibleHeapObject(raw) ? raw : 0;
    }
    if (jsDispatchParamWordOffset >= 0 && jsDispatchParamCountOffset == jsDispatchParamWordOffset &&
        jsDispatchParamBitMask == 0x1FFFFULL) {
        const auto word = std::atomic_ref(*reinterpret_cast<std::uint64_t*>(entryAddr + jsDispatchParamWordOffset))
                                  .load(std::memory_order_acquire);
        const std::uint64_t codeBits = word & ~jsDispatchParamBitMask;
        if (codeBits == 0) {
            return 0;
        }
        const Addr unpacked = (codeBits >> 16) | v8::internal::kHeapObjectTag;
        return IsPlausibleHeapObject(unpacked) ? unpacked : 0;
    }
    return 0;
}

auto V8AbiLayout::readDispatchCode(const std::uint32_t handle) const noexcept -> Addr {
    if (!jsDispatchTableValid || jsDispatchTableBase == 0 || handle == 0) {
        return 0;
    }
    const auto idx       = handle >> jsDispatchHandleShift;
    const auto entryAddr = jsDispatchTableBase + static_cast<std::uintptr_t>(idx) * jsDispatchEntrySize;
    return readDispatchCodeFromEntry(entryAddr);
}

bool V8AbiLayout::isJsBaselineOrOptimizedCode(const Addr codeObj) const noexcept {
    if (!IsPlausibleHeapObject(codeObj) || codeBytecodeFieldOffset < 0 || instanceTypeCode == 0) {
        return false;
    }
    if (readInstanceTypeFast(codeObj) != instanceTypeCode) {
        return false;
    }
    if (extractBytecodeFromCodeOrData(codeObj) != 0) {
        return true;
    }
    if (instanceTypeDeoptData == 0) {
        return false;
    }
    const Addr cand = codeBytecodeFieldIsIndirect
                              ? resolveTrustedPointerHandle(readRaw<std::uint32_t>(codeObj, codeBytecodeFieldOffset))
                              : (sandboxEnabled ? readTaggedTrusted(codeObj, codeBytecodeFieldOffset)
                                                : readTaggedMain(codeObj, codeBytecodeFieldOffset));
    if (!IsPlausibleHeapObject(cand) || readInstanceTypeFast(cand) != instanceTypeDeoptData) {
        return false;
    }
    std::int32_t len;
    if (deoptDataLengthIsSmi) {
        const Addr raw = readTaggedMain(cand, deoptDataLengthOffset);
        if (!isSmi(raw)) {
            return false;
        }
        len = smiToInt(raw);
    } else {
        len = readRaw<std::int32_t>(cand, deoptDataLengthOffset);
    }
    return len >= 4 && len <= 1048576;
}

bool V8AbiLayout::canInspectDeoptBytecodes() const noexcept {
    return instanceTypeDeoptData != 0 && (deoptProtectedLiteralsIndex >= 0 || deoptDirectBytecodeIndex >= 0);
}

bool V8AbiLayout::canInspectOptimizationId() const noexcept {
    return instanceTypeDeoptData != 0 && deoptOptimizationIdIndex >= 0 && isolateNextOptimizationIdOffset >= 0;
}

auto V8AbiLayout::readIsolateNextOptimizationId(v8::Isolate* isolate) const noexcept -> std::int32_t {
    if (isolate == nullptr || isolateNextOptimizationIdOffset < 0) {
        return -1;
    }
    const auto addr =
            reinterpret_cast<std::uintptr_t>(isolate) + static_cast<std::size_t>(isolateNextOptimizationIdOffset);
    return std::atomic_ref(*reinterpret_cast<std::int32_t*>(addr)).load(std::memory_order_acquire);
}

auto V8AbiLayout::readCodeOptimizationId(const Addr codeObj) const noexcept -> std::int32_t {
    if (instanceTypeDeoptData == 0 || deoptOptimizationIdIndex < 0 || !IsPlausibleHeapObject(codeObj) ||
        codeBytecodeFieldOffset < 0 || instanceTypeCode == 0) {
        return -1;
    }
    if (readInstanceTypeFast(codeObj) != instanceTypeCode) {
        return -1;
    }
    if (extractBytecodeFromCodeOrData(codeObj) != 0) {
        return -1; // Sparkplug baseline Code has BytecodeArray, not DeoptimizationData
    }
    const Addr dataObj = codeBytecodeFieldIsIndirect
                                 ? resolveTrustedPointerHandle(readRaw<std::uint32_t>(codeObj, codeBytecodeFieldOffset))
                                 : (sandboxEnabled ? readTaggedTrusted(codeObj, codeBytecodeFieldOffset)
                                                   : readTaggedMain(codeObj, codeBytecodeFieldOffset));
    if (!IsPlausibleHeapObject(dataObj) || readInstanceTypeFast(dataObj) != instanceTypeDeoptData) {
        return -1;
    }
    std::int32_t len;
    if (deoptDataLengthIsSmi) {
        const Addr raw = readTaggedMain(dataObj, deoptDataLengthOffset);
        if (!isSmi(raw)) {
            return -1;
        }
        len = smiToInt(raw);
    } else {
        len = readRaw<std::int32_t>(dataObj, deoptDataLengthOffset);
    }
    if (deoptOptimizationIdIndex >= len) {
        return -1;
    }
    const std::int32_t off    = deoptDataLengthOffset + static_cast<std::int32_t>(taggedSize) +
                                deoptOptimizationIdIndex * static_cast<std::int32_t>(taggedSize);
    const Addr         rawOpt = readTaggedMain(dataObj, off);
    return isSmi(rawOpt) ? smiToInt(rawOpt) : -1;
}

bool V8AbiLayout::codeReferencesAnyBytecode(const Addr codeObj, const std::span<const Addr> bytecodes) const noexcept {
    if (bytecodes.empty() || !IsPlausibleHeapObject(codeObj) || codeBytecodeFieldOffset < 0 || instanceTypeCode == 0) {
        return false;
    }
    if (readInstanceTypeFast(codeObj) != instanceTypeCode) {
        return false;
    }
    if (const Addr directBc = extractBytecodeFromCodeOrData(codeObj); directBc != 0) {
        return std::ranges::find(bytecodes, directBc) != bytecodes.end();
    }
    if (!canInspectDeoptBytecodes()) {
        return false;
    }
    const Addr dataObj = codeBytecodeFieldIsIndirect
                                 ? resolveTrustedPointerHandle(readRaw<std::uint32_t>(codeObj, codeBytecodeFieldOffset))
                                 : (sandboxEnabled ? readTaggedTrusted(codeObj, codeBytecodeFieldOffset)
                                                   : readTaggedMain(codeObj, codeBytecodeFieldOffset));
    if (!IsPlausibleHeapObject(dataObj) || readInstanceTypeFast(dataObj) != instanceTypeDeoptData) {
        return false;
    }
    auto readProtectedArrayLen = [&](const Addr arr) noexcept -> std::int32_t {
        if (deoptDataLengthIsSmi) {
            const Addr raw = readTaggedMain(arr, deoptDataLengthOffset);
            return isSmi(raw) ? smiToInt(raw) : 0;
        }
        return readRaw<std::int32_t>(arr, deoptDataLengthOffset);
    };
    const std::int32_t len      = readProtectedArrayLen(dataObj);
    const std::int32_t elemBase = deoptDataLengthOffset + static_cast<std::int32_t>(taggedSize);
    const auto         step     = static_cast<std::int32_t>(taggedSize);
    auto               readElem = [&](const Addr arr, const std::int32_t idx) noexcept -> Addr {
        const std::int32_t off = elemBase + idx * step;
        return sandboxEnabled ? readTaggedTrusted(arr, off) : readTaggedMain(arr, off);
    };
    if (deoptDirectBytecodeIndex >= 0 && deoptDirectBytecodeIndex < len) {
        const Addr bc = readElem(dataObj, deoptDirectBytecodeIndex);
        if (std::ranges::find(bytecodes, bc) != bytecodes.end()) {
            return true;
        }
    }
    if (deoptProtectedLiteralsIndex >= 0 && deoptProtectedLiteralsIndex < len) {
        if (const Addr lits = readElem(dataObj, deoptProtectedLiteralsIndex);
            IsPlausibleHeapObject(lits) && readInstanceTypeFast(lits) == instanceTypeDeoptData) {
            const std::int32_t litLen = readProtectedArrayLen(lits);
            const std::int32_t limit  = std::min<std::int32_t>(litLen, 256);
            for (std::int32_t j = 0; j < limit; ++j) {
                if (const Addr elem = readElem(lits, j); std::ranges::find(bytecodes, elem) != bytecodes.end()) {
                    return true;
                }
            }
        }
    }
    return false;
}

bool V8AbiLayout::canFastScanDispatchTable() const noexcept {
    return jsDispatchTableValid && jsDispatchTableBase != 0 && jsDispatchEntrypointOffset >= 0 &&
           interpreterTrampolineEntrypoint != 0 && codeBytecodeFieldOffset >= 0 && instanceTypeCode != 0 &&
           instanceTypeDeoptData != 0 &&
           (jsDispatchCodeOffset >= 0 ||
            (jsDispatchParamWordOffset >= 0 && jsDispatchParamCountOffset == jsDispatchParamWordOffset &&
             jsDispatchParamBitMask == 0x1FFFFULL));
}

bool V8AbiLayout::isJsFunctionJitCompiled(const Addr fn) const noexcept {
    if (!IsPlausibleHeapObject(fn) || interpreterTrampolineEntrypoint == 0) {
        return false;
    }
    const auto ep = readDispatchEntrypoint(readJsFunctionDispatchHandle(fn));
    return ep != 0 && ep != interpreterTrampolineEntrypoint &&
           (compileLazyEntrypoint == 0 || ep != compileLazyEntrypoint);
}

auto V8AbiLayout::readFixedArrayLength(const Addr arr) const noexcept -> std::int32_t {
    if (!IsPlausibleHeapObject(arr)) {
        return 0;
    }
    const Addr raw = readTaggedMain(arr, fixedArrayLengthOffset);
    return isSmi(raw) ? smiToInt(raw) : 0;
}

auto V8AbiLayout::readFixedArrayElement(const Addr arr, const std::int32_t index) const noexcept -> Addr {
    if (!IsPlausibleHeapObject(arr) || index < 0) {
        return 0;
    }
    return readTaggedMain(arr, fixedArrayElementsOffset + index * static_cast<std::int32_t>(taggedSize));
}

auto V8AbiLayout::readConstantPoolLength(const Addr pool) const noexcept -> std::int32_t {
    if (!IsPlausibleHeapObject(pool)) {
        return 0;
    }
    if (constantPoolLengthIsSmi) {
        const Addr raw = readTaggedMain(pool, constantPoolLengthOffset);
        return isSmi(raw) ? smiToInt(raw) : 0;
    }
    return readRaw<std::int32_t>(pool, constantPoolLengthOffset);
}

auto V8AbiLayout::readConstantPoolElement(const Addr pool, const std::int32_t index) const noexcept -> Addr {
    if (!IsPlausibleHeapObject(pool) || index < 0) {
        return 0;
    }

    return readTaggedMain(pool, constantPoolElementsOffset + index * static_cast<std::int32_t>(taggedSize));
}

void V8AbiLayout::writeConstantPoolElement(const Addr pool, const std::int32_t index, const Addr value) const noexcept {
    if (!IsPlausibleHeapObject(pool) || index < 0) {
        return;
    }
    writeTaggedMain(pool, constantPoolElementsOffset + index * static_cast<std::int32_t>(taggedSize), value);
}

auto V8AbiLayout::readBytecodeLength(const Addr bytecodeArray) const noexcept -> std::int32_t {
    if (!IsPlausibleHeapObject(bytecodeArray) || bytecodeLengthOffset < 0) {
        return 0;
    }
    if (bytecodeLengthIsSmi) {
        const Addr raw = readTaggedMain(bytecodeArray, bytecodeLengthOffset);
        return isSmi(raw) ? smiToInt(raw) : 0;
    }
    return readRaw<std::int32_t>(bytecodeArray, bytecodeLengthOffset);
}

auto V8AbiLayout::readBytecodeBytes(const Addr bytecodeArray) const noexcept -> const std::uint8_t* {
    if (!IsPlausibleHeapObject(bytecodeArray) || bytecodeBytesOffset < 0) {
        return nullptr;
    }
    return reinterpret_cast<const std::uint8_t*>(bytecodeArray - v8::internal::kHeapObjectTag +
                                                 static_cast<std::ptrdiff_t>(bytecodeBytesOffset));
}

auto V8AbiLayout::writableBytecodeBytes(const Addr bytecodeArray) const noexcept -> std::uint8_t* {
    if (!IsPlausibleHeapObject(bytecodeArray) || bytecodeBytesOffset < 0) {
        return nullptr;
    }
    return reinterpret_cast<std::uint8_t*>(bytecodeArray - v8::internal::kHeapObjectTag +
                                           static_cast<std::ptrdiff_t>(bytecodeBytesOffset));
}

auto V8AbiLayout::readBytecodeConstantPool(const Addr bytecodeArray) const noexcept -> Addr {
    if (!IsPlausibleHeapObject(bytecodeArray) || bytecodeConstantPoolOffset < 0) {
        return 0;
    }
    return bytecodeConstantPoolUsesTrustedCage ? readTaggedTrusted(bytecodeArray, bytecodeConstantPoolOffset)
                                               : readTaggedMain(bytecodeArray, bytecodeConstantPoolOffset);
}

auto V8AbiLayout::readBytecodeHandlerTable(const Addr bytecodeArray) const noexcept -> Addr {
    if (!IsPlausibleHeapObject(bytecodeArray) || bytecodeHandlerTableOffset < 0) {
        return 0;
    }
    return bytecodeHandlerTableUsesTrustedCage ? readTaggedTrusted(bytecodeArray, bytecodeHandlerTableOffset)
                                               : readTaggedMain(bytecodeArray, bytecodeHandlerTableOffset);
}

auto V8AbiLayout::readBytecodeFrameSize(const Addr bytecodeArray) const noexcept -> std::int32_t {
    if (!IsPlausibleHeapObject(bytecodeArray) || bytecodeFrameSizeOffset < 0) {
        return 0;
    }
    return readRaw<std::int32_t>(bytecodeArray, bytecodeFrameSizeOffset);
}

auto V8AbiLayout::readBytecodeParameterCount(const Addr bytecodeArray) const noexcept -> std::int32_t {
    if (!IsPlausibleHeapObject(bytecodeArray) || bytecodeParameterSizeOffset < 0) {
        return 0;
    }
    const std::int32_t raw =
            bytecodeParameterSizeIsU16
                    ? static_cast<std::int32_t>(readRaw<std::uint16_t>(bytecodeArray, bytecodeParameterSizeOffset))
                    : readRaw<std::int32_t>(bytecodeArray, bytecodeParameterSizeOffset);
    return bytecodeParameterUnitBytes > 1 ? raw / static_cast<std::int32_t>(bytecodeParameterUnitBytes) : raw;
}

auto V8AbiLayout::readHandlerTableLength(const Addr handlerTable) const noexcept -> std::int32_t {
    if (!IsPlausibleHeapObject(handlerTable)) {
        return 0;
    }
    if (handlerTableLengthIsSmi) {
        const Addr raw = readTaggedMain(handlerTable, handlerTableLengthOffset);
        return isSmi(raw) ? smiToInt(raw) : 0;
    }
    return readRaw<std::int32_t>(handlerTable, handlerTableLengthOffset);
}

auto V8AbiLayout::readHandlerTableData(const Addr handlerTable) const noexcept -> const std::uint8_t* {
    if (!IsPlausibleHeapObject(handlerTable)) {
        return nullptr;
    }
    return reinterpret_cast<const std::uint8_t*>(handlerTable - v8::internal::kHeapObjectTag +
                                                 static_cast<std::ptrdiff_t>(handlerTableDataOffset));
}

auto V8AbiLayout::readJsFunctionSfi(const Addr fn) const noexcept -> Addr {
    if (!IsPlausibleHeapObject(fn) || jsFunctionSharedOffset < 0) {
        return 0;
    }
    return readTaggedMain(fn, jsFunctionSharedOffset);
}

void V8AbiLayout::writeJsFunctionSfi(const Addr fn, const Addr sfi) const noexcept {
    if (!IsPlausibleHeapObject(fn) || jsFunctionSharedOffset < 0) {
        return;
    }
    writeTaggedMain(fn, jsFunctionSharedOffset, sfi);
}

auto V8AbiLayout::readJsFunctionContext(const Addr fn) const noexcept -> Addr {
    if (!IsPlausibleHeapObject(fn) || jsFunctionContextOffset < 0) {
        return 0;
    }
    return readTaggedMain(fn, jsFunctionContextOffset);
}

void V8AbiLayout::writeJsFunctionContext(const Addr fn, const Addr ctx) const noexcept {
    if (!IsPlausibleHeapObject(fn) || jsFunctionContextOffset < 0) {
        return;
    }
    writeTaggedMain(fn, jsFunctionContextOffset, ctx);
}

auto V8AbiLayout::readJsFunctionFeedbackCell(const Addr fn) const noexcept -> Addr {
    if (!IsPlausibleHeapObject(fn) || jsFunctionFeedbackCellOffset < 0) {
        return 0;
    }
    return readTaggedMain(fn, jsFunctionFeedbackCellOffset);
}

void V8AbiLayout::clearFeedbackCellValue(const Addr feedbackCell) const noexcept {
    if (!IsPlausibleHeapObject(feedbackCell) || feedbackCellValueOffset < 0) {
        return;
    }

    if (manyClosuresCell != 0 && feedbackCell == manyClosuresCell) {
        return;
    }
    const Addr curVal = readTaggedMain(feedbackCell, feedbackCellValueOffset);
    if (IsPlausibleHeapObject(curVal) &&
        (instanceTypeFeedbackVector == 0 || readInstanceTypeFast(curVal) == instanceTypeFeedbackVector)) {
        Addr resetVal = 0;
        if (feedbackVectorClosureFeedbackCellArrayOffset >= 0) {
            const Addr cfa = readTaggedMain(curVal, feedbackVectorClosureFeedbackCellArrayOffset);
            if (IsPlausibleHeapObject(cfa) && (instanceTypeClosureFeedbackCellArray == 0 ||
                                               readInstanceTypeFast(cfa) == instanceTypeClosureFeedbackCellArray)) {
                resetVal = cfa;
            }
        }
        if (resetVal == 0) {
            resetVal = emptyClosureFeedbackCellArray != 0 ? emptyClosureFeedbackCellArray : undefinedValue;
        }
        if (resetVal != 0) {
            writeTaggedMain(feedbackCell, feedbackCellValueOffset, resetVal);
        }
    }
    resetFeedbackCellInterruptBudget(feedbackCell);
}

void V8AbiLayout::resetFeedbackCellInterruptBudget(const Addr feedbackCell) const noexcept {
    if (!IsPlausibleHeapObject(feedbackCell) || feedbackCellInterruptBudgetOffset < 0 ||
        initialFeedbackCellInterruptBudget <= 0) {
        return;
    }
    if (manyClosuresCell != 0 && feedbackCell == manyClosuresCell) {
        return;
    }
    writeRaw<std::int32_t>(feedbackCell, feedbackCellInterruptBudgetOffset, initialFeedbackCellInterruptBudget);
}

auto V8AbiLayout::readJsFunctionDispatchHandle(const Addr fn) const noexcept -> std::uint32_t {
    if (!IsPlausibleHeapObject(fn) || jsFunctionDispatchHandleOffset < 0) {
        return 0;
    }
    return readRaw<std::uint32_t>(fn, jsFunctionDispatchHandleOffset);
}

auto V8AbiLayout::readSfiFeedbackMetadata(const Addr sfi) const noexcept -> Addr {
    if (!IsPlausibleHeapObject(sfi) || sfiOuterScopeOrFeedbackMetadataOffset < 0) {
        return 0;
    }
    return readTaggedMain(sfi, sfiOuterScopeOrFeedbackMetadataOffset);
}

void V8AbiLayout::writeSfiFeedbackMetadata(const Addr sfi, const Addr fm) const noexcept {
    if (!IsPlausibleHeapObject(sfi) || sfiOuterScopeOrFeedbackMetadataOffset < 0) {
        return;
    }
    writeTaggedMain(sfi, sfiOuterScopeOrFeedbackMetadataOffset, fm);
}

auto V8AbiLayout::readSfiNameOrScopeInfo(const Addr sfi) const noexcept -> Addr {
    if (!IsPlausibleHeapObject(sfi) || sfiNameOrScopeInfoOffset < 0) {
        return 0;
    }
    return readTaggedMain(sfi, sfiNameOrScopeInfoOffset);
}

void V8AbiLayout::writeSfiNameOrScopeInfo(const Addr sfi, const Addr val) const noexcept {
    if (!IsPlausibleHeapObject(sfi) || sfiNameOrScopeInfoOffset < 0) {
        return;
    }
    writeTaggedMain(sfi, sfiNameOrScopeInfoOffset, val);
}

auto V8AbiLayout::readSfiFormalParamCount(const Addr sfi) const noexcept -> std::uint16_t {
    if (!IsPlausibleHeapObject(sfi) || sfiFormalParameterCountOffset < 0) {
        return 0;
    }
    const auto raw = readRaw<std::uint16_t>(sfi, sfiFormalParameterCountOffset);
    if (sfiFormalParamCountIncludesReceiver && raw > 0) {
        return static_cast<std::uint16_t>(raw - 1);
    }
    return raw;
}

auto V8AbiLayout::readSfiFlags(const Addr sfi) const noexcept -> std::uint32_t {
    if (!IsPlausibleHeapObject(sfi) || sfiFlagsOffset < 0) {
        return 0;
    }
    return readRaw<std::uint32_t>(sfi, sfiFlagsOffset);
}

void V8AbiLayout::writeSfiFlags(const Addr sfi, const std::uint32_t flags) const noexcept {
    if (!IsPlausibleHeapObject(sfi) || sfiFlagsOffset < 0) {
        return;
    }
    writeRaw<std::uint32_t>(sfi, sfiFlagsOffset, flags);
}

auto V8AbiLayout::readSfiScript(const Addr sfi) const noexcept -> Addr {
    if (!IsPlausibleHeapObject(sfi) || sfiScriptOffset < 0) {
        return 0;
    }
    const Addr cand = readTaggedMain(sfi, sfiScriptOffset);
    if (!IsPlausibleHeapObject(cand)) {
        return 0;
    }

    if (instanceTypeScript != 0 && readInstanceTypeFast(cand) != instanceTypeScript) {
        return 0;
    }
    return cand;
}

auto V8AbiLayout::readScriptIdFast(const Addr script) const noexcept -> std::int32_t {
    if (!IsPlausibleHeapObject(script) || scriptIdOffset < 0) {
        return -1;
    }
    const Addr val = readTaggedMain(script, scriptIdOffset);
    return isSmi(val) ? smiToInt(val) : -1;
}

auto V8AbiLayout::readScriptInfos(const Addr script) const noexcept -> Addr {
    if (!IsPlausibleHeapObject(script) || scriptInfosOffset < 0) {
        return 0;
    }
    if (instanceTypeScript != 0 && readInstanceTypeFast(script) != instanceTypeScript) {
        return 0;
    }
    return readTaggedMain(script, scriptInfosOffset);
}

auto V8AbiLayout::readScriptSource(const Addr script) const noexcept -> Addr {
    if (!IsPlausibleHeapObject(script) || scriptSourceOffset < 0) {
        return 0;
    }
    if (instanceTypeScript != 0 && readInstanceTypeFast(script) != instanceTypeScript) {
        return 0;
    }
    const Addr src = readTaggedMain(script, scriptSourceOffset);
    return isStringObject(src) ? src : 0;
}

auto V8AbiLayout::readScriptName(v8::Isolate* isolate, const Addr script) const -> std::string {
    if (!IsPlausibleHeapObject(script) || scriptNameOffset < 0) {
        return {};
    }
    if (instanceTypeScript != 0 && readInstanceTypeFast(script) != instanceTypeScript) {
        return {};
    }
    const Addr nameObj = readTaggedMain(script, scriptNameOffset);
    if (const auto s = tryReadString(isolate, nameObj)) {
        return *s;
    }
    return {};
}

bool V8AbiLayout::readUncompiledSourceRange(const Addr    sfi,
                                            std::int32_t& outStart,
                                            std::int32_t& outEnd) const noexcept {
    if (!IsPlausibleHeapObject(sfi) || sfiTrustedFunctionDataOffset < 0 || uncompiledDataStartPosOffset < 0 ||
        uncompiledDataEndPosOffset < 0) {
        return false;
    }
    Addr ud;
    if (sfiTrustedFunctionDataIsIndirect) {
        const auto handle = readRaw<std::uint32_t>(sfi, sfiTrustedFunctionDataOffset);
        if (handle == 0 || (handle & v8::internal::kCodePointerHandleMarker) != 0) {
            return false;
        }
        ud = resolveTrustedPointerHandle(handle);
    } else {
        ud = readTaggedMain(sfi, sfiTrustedFunctionDataOffset);
    }
    if (!IsPlausibleHeapObject(ud)) {
        return false;
    }
    if (pointerCompression && bytecodeArrayMapWord != 0 &&
        readRaw<std::uint32_t>(ud, I::kHeapObjectMapOffset) == bytecodeArrayMapWord) {
        return false;
    }
    const auto itype = readInstanceTypeFast(ud);
    if (itype == kInvalidInstanceType || itype == instanceTypeBytecodeArray ||
        (instanceTypeCode != 0 && itype == instanceTypeCode)) {
        return false;
    }
    if (instanceTypeUncompiledWithoutPreparse != 0 && instanceTypeUncompiledWithPreparse != 0 &&
        itype != instanceTypeUncompiledWithoutPreparse && itype != instanceTypeUncompiledWithPreparse) {
        return false;
    }
    const auto s = readRaw<std::int32_t>(ud, uncompiledDataStartPosOffset);
    const auto e = readRaw<std::int32_t>(ud, uncompiledDataEndPosOffset);
    if (s < 0 || e <= s) {
        return false;
    }
    outStart = s;
    outEnd   = e;
    return true;
}

bool V8AbiLayout::tryViewFlatString(v8::Isolate* isolate, const Addr strObj, StringViewSpan& out) const noexcept {
    out = {};
    if (!IsPlausibleHeapObject(strObj)) {
        return false;
    }
    const auto itype = readInstanceTypeFast(strObj);
    if (itype == kInvalidInstanceType || itype >= static_cast<std::uint16_t>(I::kFirstNonstringType)) {
        return false;
    }
    const auto repAndEnc = static_cast<int>(itype) & I::kStringRepresentationAndEncodingMask;
    const int  rep       = repAndEnc & 0x07;
    const bool isOneByte = (repAndEnc & I::kStringEncodingMask) != 0;
    if (rep == 0) {
        if (stringLengthOffset < 0) {
            return false;
        }
        const auto len = readRaw<std::uint32_t>(strObj, stringLengthOffset);
        if (isOneByte) {
            if (seqOneByteCharsOffset < 0) {
                return false;
            }
            out.oneByte = reinterpret_cast<const std::uint8_t*>(strObj - v8::internal::kHeapObjectTag +
                                                                static_cast<std::ptrdiff_t>(seqOneByteCharsOffset));
            out.length  = len;
            return true;
        }
        if (seqTwoByteCharsOffset < 0) {
            return false;
        }
        out.twoByte = reinterpret_cast<const std::uint16_t*>(strObj - v8::internal::kHeapObjectTag +
                                                             static_cast<std::ptrdiff_t>(seqTwoByteCharsOffset));
        out.length  = len;
        return true;
    }
    if (rep == 2 && isolate != nullptr) {
        const v8::HandleScope hs(isolate);
        const auto            val = wrapAddress(isolate, strObj);
        if (val.IsEmpty() || !val->IsString()) {
            return false;
        }
        const auto str = val.As<v8::String>();
        if (isOneByte) {
            if (const auto* res = str->GetExternalOneByteStringResource(); res != nullptr) {
                out.oneByte = reinterpret_cast<const std::uint8_t*>(res->data());
                out.length  = res->length();
                return true;
            }
        } else {
            if (const auto* res = str->GetExternalStringResource(); res != nullptr) {
                out.twoByte = res->data();
                out.length  = res->length();
                return true;
            }
        }
    }
    return false;
}

bool V8AbiLayout::isStringObject(const Addr obj) const noexcept {
    if (!IsPlausibleHeapObject(obj)) {
        return false;
    }
    const auto itype = readInstanceTypeFast(obj);
    return itype != kInvalidInstanceType && itype < static_cast<std::uint16_t>(I::kFirstNonstringType);
}

auto V8AbiLayout::tryReadString(v8::Isolate* isolate, const Addr obj) const -> std::optional<std::string> {
    if (isolate == nullptr || !isStringObject(obj)) {
        return std::nullopt;
    }
    const v8::HandleScope scope(isolate);
    const auto            val = wrapAddress(isolate, obj);
    if (val.IsEmpty() || !val->IsString()) {
        return std::nullopt;
    }
    return ReadV8StringUtf8(isolate, val.As<v8::String>());
}

auto V8AbiLayout::tryReadNumber(v8::Isolate* isolate, const Addr obj) const -> std::optional<double> {
    if (isSmi(obj)) {
        return smiToInt(obj);
    }
    if (isolate == nullptr || !IsPlausibleHeapObject(obj)) {
        return std::nullopt;
    }
    if (instanceTypeHeapNumber != 0 && readInstanceTypeFast(obj) != instanceTypeHeapNumber) {
        return std::nullopt;
    }
    const v8::HandleScope scope(isolate);
    const auto            val = wrapAddress(isolate, obj);
    if (val.IsEmpty() || !val->IsNumber()) {
        return std::nullopt;
    }
    return val.As<v8::Number>()->Value();
}

bool V8AbiLayout::resetDispatchEntryToInterpreter(const std::uintptr_t entryAddr) const noexcept {
    if (!jsDispatchTableValid || entryAddr == 0 || jsDispatchEntrypointOffset < 0 ||
        interpreterTrampolineEntrypoint == 0) {
        return false;
    }
    std::atomic_ref(*reinterpret_cast<std::uintptr_t*>(entryAddr + jsDispatchEntrypointOffset))
            .store(interpreterTrampolineEntrypoint, std::memory_order_release);
    if (jsDispatchCodeOffset >= 0 && interpreterTrampolineCode != 0) {
        if (pointerCompression) {
            std::atomic_ref(*reinterpret_cast<std::uint32_t*>(entryAddr + jsDispatchCodeOffset))
                    .store(static_cast<std::uint32_t>(interpreterTrampolineCode), std::memory_order_release);
        } else {
            std::atomic_ref(*reinterpret_cast<Addr*>(entryAddr + jsDispatchCodeOffset))
                    .store(interpreterTrampolineCode, std::memory_order_release);
        }
    } else if (jsDispatchParamWordOffset >= 0 && jsDispatchParamBitMask != 0) {
        auto*                 wordPtr = reinterpret_cast<std::uint64_t*>(entryAddr + jsDispatchParamWordOffset);
        const std::atomic_ref atom(*wordPtr);
        std::uint64_t         cur = atom.load(std::memory_order_acquire);
        for (;;) {
            const std::uint64_t next =
                    (cur & jsDispatchParamBitMask) | (jsDispatchCodeWordTemplate & ~jsDispatchParamBitMask);
            if (atom.compare_exchange_weak(cur, next, std::memory_order_release, std::memory_order_acquire)) {
                break;
            }
        }
    }
    return true;
}

bool V8AbiLayout::resetDispatchHandleToInterpreter(const std::uint32_t handle) const noexcept {
    if (!jsDispatchTableValid || jsDispatchTableBase == 0 || jsDispatchHandleShift >= 32 ||
        jsDispatchEntrypointOffset < 0 || interpreterTrampolineEntrypoint == 0 || handle == 0) {
        return false;
    }
    const std::uint32_t index     = handle >> jsDispatchHandleShift;
    const auto          entryAddr = jsDispatchTableBase + static_cast<std::uintptr_t>(index) * jsDispatchEntrySize;
    return resetDispatchEntryToInterpreter(entryAddr);
}

bool V8AbiLayout::resetFunctionDispatchToInterpreter(const Addr fn) const noexcept {
    if (!IsPlausibleHeapObject(fn)) {
        return false;
    }
    const auto handle = readJsFunctionDispatchHandle(fn);
    if (handle == 0) {
        return false;
    }
    if (compileLazyEntrypoint != 0 && readDispatchEntrypoint(handle) == compileLazyEntrypoint) {
        const Addr sfi = readJsFunctionSfi(fn);
        if (!IsPlausibleHeapObject(sfi) || readSfiBytecodeArrayFast(sfi) == 0) {
            return false;
        }
    }
    return resetDispatchHandleToInterpreter(handle);
}

auto V8AbiLayout::summary() const -> std::string {
    return std::format("V8AbiLayout(valid={}, pointerCompression={}, sandbox={}, taggedSize={}, "
                       "jsFunction[sfi={},context={},feedbackCell={},feedbackValue={},interruptBudget={}/{},"
                       "dispatchHandle={}], "
                       "sharedFunctionInfo[data={},indirect={},name={},feedbackMetadata={},script={},params={},flags={}"
                       ",allowLazy=0x{:x}], "
                       "bytecodeArray[length={},wrapper={}/"
                       "{},constantPool={},handlerTable={},frame={},param={},newTarget={},bytes={}], "
                       "script[name={},source={},id={},infos={},uncompiled={}/{},seqStr={}/{}/{}], "
                       "objectBoilerplate[type={},offset={},bias={},pairs={}], "
                       "codePointerTable[active={},bytecodeOffset={},indirect={},selfHandleOffset={}], "
                       "jsDispatchTable[valid={},shift={},entrypointOffset={},codeOffset={},paramOffset={},"
                       "paramWordOffset={},deoptData={}/{}/lit={}/dir={}/optId={}/{},fastScan={}])",
                       valid,
                       pointerCompression,
                       sandboxEnabled,
                       taggedSize,
                       jsFunctionSharedOffset,
                       jsFunctionContextOffset,
                       jsFunctionFeedbackCellOffset,
                       feedbackCellValueOffset,
                       feedbackCellInterruptBudgetOffset,
                       initialFeedbackCellInterruptBudget,
                       jsFunctionDispatchHandleOffset,
                       sfiTrustedFunctionDataOffset,
                       sfiTrustedFunctionDataIsIndirect,
                       sfiNameOrScopeInfoOffset,
                       sfiOuterScopeOrFeedbackMetadataOffset,
                       sfiScriptOffset,
                       sfiFormalParameterCountOffset,
                       sfiFlagsOffset,
                       sfiFlagAllowLazyCompilationMask,
                       bytecodeLengthOffset,
                       bytecodeWrapperOffset,
                       bytecodeWrapperBytecodeOffset,
                       bytecodeConstantPoolOffset,
                       bytecodeHandlerTableOffset,
                       bytecodeFrameSizeOffset,
                       bytecodeParameterSizeOffset,
                       bytecodeIncomingNewTargetOffset,
                       bytecodeBytesOffset,
                       scriptNameOffset,
                       scriptSourceOffset,
                       scriptIdOffset,
                       scriptInfosOffset,
                       uncompiledDataStartPosOffset,
                       uncompiledDataEndPosOffset,
                       stringLengthOffset,
                       seqOneByteCharsOffset,
                       seqTwoByteCharsOffset,
                       instanceTypeObjectBoilerplate,
                       objectBoilerplateElementsOffset,
                       objectBoilerplateLengthBias,
                       objectBoilerplateLengthIsPairs,
                       codePointerTableBase != 0,
                       codeBytecodeFieldOffset,
                       codeBytecodeFieldIsIndirect,
                       bytecodeSelfIndirectPointerOffset,
                       jsDispatchTableValid,
                       jsDispatchHandleShift,
                       jsDispatchEntrypointOffset,
                       jsDispatchCodeOffset,
                       jsDispatchParamCountOffset,
                       jsDispatchParamWordOffset,
                       instanceTypeDeoptData,
                       deoptDataLengthIsSmi,
                       deoptProtectedLiteralsIndex,
                       deoptDirectBytecodeIndex,
                       deoptOptimizationIdIndex,
                       isolateNextOptimizationIdOffset,
                       canFastScanDispatchTable());
}

auto V8AbiProbe::calibrate(v8::Isolate* isolate, const v8::Local<v8::Context> context) -> Expected<V8AbiLayout> {
    if (isolate == nullptr || context.IsEmpty()) {
        return Unexpected(MakeJsHookError("V8AbiProbe: isolate or context is null", CommonErrorCode::InvalidArgument));
    }

    const v8::HandleScope    handleScope(isolate);
    const v8::Context::Scope contextScope(context);
    const v8::TryCatch       tryCatch(isolate);

    V8AbiLayout abi{};
    abi.pointerCompression = v8::internal::PointerCompressionIsEnabled();
    abi.sandboxEnabled     = v8::internal::SandboxIsEnabled();
    abi.taggedSize         = static_cast<std::size_t>(v8::internal::kApiTaggedSize);

    abi.undefinedValue = V8AbiLayout::unwrapLocal(v8::Undefined(isolate));

    if (abi.pointerCompression) {
        abi.mainCageBase =
                *reinterpret_cast<const Addr*>(reinterpret_cast<std::uintptr_t>(isolate) + I::kIsolateCageBaseOffset);
        if (abi.mainCageBase == 0 && IsPlausibleHeapObject(abi.undefinedValue)) {
            abi.mainCageBase = abi.undefinedValue & ~0xFFFFFFFFULL;
        }
    }

#ifdef V8_ENABLE_SANDBOX
    constexpr auto kTptBaseOff = []<typename T>() constexpr -> std::size_t {
        if constexpr (requires { T::kTrustedPointerTableBasePointerOffset; }) {
            return T::kTrustedPointerTableBasePointerOffset;
        } else if constexpr (requires { T::kExternalEntityTableBasePointerOffset; }) {
            return T::kExternalEntityTableBasePointerOffset;
        } else if constexpr (requires { T::kExternalPointerTableBasePointerOffset; }) {
            return T::kExternalPointerTableBasePointerOffset;
        } else {
            return 0;
        }
    }.operator()<I>();
    abi.trustedCageBase         = *reinterpret_cast<const Addr*>(reinterpret_cast<std::uintptr_t>(isolate) +
                                                                 I::kIsolateTrustedCageBaseOffset);
    abi.trustedPointerTableBase = *reinterpret_cast<Addr* const*>(reinterpret_cast<std::uintptr_t>(isolate) +
                                                                  I::kIsolateTrustedPointerTableOffset + kTptBaseOff);
    [&abi, isolate]<typename T>() {
        if constexpr (requires { T::kIsolateCodePointerTableBaseAddressOffset; }) {
            abi.codePointerTableBase = *reinterpret_cast<const std::uintptr_t*>(
                    reinterpret_cast<std::uintptr_t>(isolate) + T::kIsolateCodePointerTableBaseAddressOffset);
        }
    }.operator()<I>();
#endif

    constexpr std::string_view kMainProbeSrc = R"JS(
(function() {
  function makeClosure(tag) {
    return function closureProbe(a, b, c) {
      return tag + a + b + c;
    };
  }
  const f1 = makeClosure(0x13371);
  const f2 = makeClosure(0x24482);
  const f0 = function arity0() { return 0; };
  const fTrue = function retTrue() { return true; };
  const fSmi = function retSmi() { return 42; };
  const fStrings = function stringsFn(p0) {
    return p0 ? "__CLOVER_CALIB_S1__" : "__CLOVER_CALIB_S2__";
  };
  const f5 = function arity5(p0, p1, p2, p3, p4) {
    try {
      return p0(p1, p2, p3, p4);
    } catch (e) {
      return e;
    }
  };
  const f11 = function arity11(a0,a1,a2,a3,a4,a5,a6,a7,a8,a9,a10) { return a0 + a10; };
  const fStrict = function strictFn() { "use strict"; return 1; };
  const fArrow = (x) => x + 1;
  const fAsync = async function asyncFn(x) { return await x; };
  const fGen = function* genFn(x) { yield x; };
  const fAsyncGen = async function* asyncGenFn(x) { yield await x; };
  const fAsyncArrow = async (x) => await x;
  const _methodHolder = {
    m(x) { return x + 1; },
    async am(x) { return await x; },
    *gm(x) { yield x; },
    async *agm(x) { yield await x; },
    get g() { return 1; },
    set s(v) { return v; },
  };
  const fMethod = _methodHolder.m;
  const fAsyncMethod = _methodHolder.am;
  const fGenMethod = _methodHolder.gm;
  const fAsyncGenMethod = _methodHolder.agm;
  const fGetter = Object.getOwnPropertyDescriptor(_methodHolder, "g").get;
  const fSetter = Object.getOwnPropertyDescriptor(_methodHolder, "s").set;
  const fObjLit = function objLitFn() { return { __cl_k1__: 1, __cl_k2__: 2 }; };
  const fLocals = function localsFn(a) {
    let v0=a, v1=1, v2=2, v3=3, v4=4, v5=5, v6=6, v7=7, v8=8, v9=9;
    return v0+v1+v2+v3+v4+v5+v6+v7+v8+v9;
  };
  const fNewTarget = function newTgtFn() { return new.target; };
  const fCold = function coldFbFn(a, b) { return a + b; };
  const fWarm = function warmFbFn(a, b) { return a + b; };
  const fWarmCls = function warmClsFn(a) { const inner = () => a + 1; return inner(); };
  const fSparkplug = new Function("p0", "let s = p0 | 0; " +
    Array.from({ length: 650 }, (_, i) => "s = (s + " + ((i & 7) + 1) + ") | 0;").join("") +
    " return s ? \"__CLOVER_SP_S1__\" : \"__CLOVER_SP_S2__\";");
  class _FbClass {
    mA() { return 1; }
    mB() { return 2; }
  }
  const fClsA = _FbClass.prototype.mA;
  const fClsB = _FbClass.prototype.mB;
  const fUninvoked = (function() { return function uninvokedFn() { const o = { a: 1 }; return o.a; }; })();
  const fUninvokedNested = (function() { return function uninvokedNestedFn(a) { return function innerLazy(b) { return a + b; }; }; })();
  const fBudget1 = (function() { return function budgetFn1(x) { let a = x + 1; let b = a + 2; return a + b; }; })();
  const fBudget2 = (function() { return function budgetFn2(x) { let a = x + 1; let b = a + 2; return a + b; }; })();
  const fJit = function jitCalibFn(n) { let s = 0; for (let i = 0; i < n; ++i) s = (s + i) | 0; return s; };
  const fJit2 = function jitCalibFn2(n) { let s = 0; for (let i = 0; i < n; ++i) s = (s + i) | 0; return s; };
  const fJit3 = function jitCalibFn3(n) { let s = 0; for (let i = 0; i < n; ++i) s = (s + i) | 0; return s; };

  f1(1, 2, 3);
  f2(1, 2, 3);
  f0();
  fTrue();
  fSmi();
  fStrings(1);
  f5(function(a,b,c,d){ return a+b+c+d; }, 2, 3, 4, 5);
  f11(0,1,2,3,4,5,6,7,8,9,10);
  fStrict();
  fArrow(1);
  fAsync(1);
  fGen(1).next();
  fAsyncGen(1).next();
  fAsyncArrow(1);
  fMethod(1);
  fAsyncMethod(1);
  fGenMethod(1).next();
  fAsyncGenMethod(1).next();
  fGetter.call(_methodHolder);
  fSetter.call(_methodHolder, 1);
  fObjLit();
  fLocals(1);
  fNewTarget();
  fCold(1, 2);
  fBudget1(1);
  fBudget2(1);
  fBudget2(2);
  for (let wi = 0; wi < 64; ++wi) { fWarm(wi, 1); fWarmCls(wi); }
  for (let si = 0; si < 600; ++si) { fSparkplug(si & 1); }
  for (let ji = 0; ji < 400; ++ji) { fJit(100); }
  fJit2(1);
  fJit3(1);

  return { f1, f2, f0, fTrue, fSmi, fStrings, f5, f11, fStrict, fArrow, fAsync, fGen, fAsyncGen, fAsyncArrow, fMethod, fAsyncMethod, fGenMethod, fAsyncGenMethod, fGetter, fSetter, fObjLit, fLocals, fNewTarget, fCold, fWarm, fWarmCls, fSparkplug, fClsA, fClsB, fUninvoked, fUninvokedNested, fBudget1, fBudget2, fJit, fJit2, fJit3 };
})()
)JS";

    int mainScriptId  = 0;
    int otherScriptId = 0;

    v8::Local<v8::Value> mainVal;
    if (!CompileScriptWithMeta(isolate, context, kMainProbeSrc, "__clover_calib_main__", mainScriptId)
                 .ToLocal(&mainVal) ||
        !mainVal->IsObject()) {
        return Unexpected(MakeJsHookError("V8AbiProbe: failed to evaluate main calibration script"));
    }

    v8::Local<v8::Value> otherVal;
    if (!CompileScriptWithMeta(isolate,
                               context,
                               "(function otherScriptFn(x){ return x + 7; })",
                               "__clover_calib_other__",
                               otherScriptId)
                 .ToLocal(&otherVal) ||
        !otherVal->IsFunction()) {
        return Unexpected(MakeJsHookError("V8AbiProbe: failed to evaluate secondary calibration script"));
    }

    {
        v8::Local<v8::Value> arg = v8::Integer::New(isolate, 1);
        (void) otherVal.As<v8::Function>()->Call(context, v8::Undefined(isolate), 1, &arg);
    }

    SafeMemoryReader mem;

    const auto bag = mainVal.As<v8::Object>();
    {
        if (const auto v0 = GetObjProp(isolate, context, bag, "f0"); !v0.IsEmpty() && v0->IsFunction()) {
            if (const Addr f0Map = mem.readMap(abi, V8AbiLayout::unwrapLocal(v0)); f0Map != 0) {
                if (const Addr m2 = mem.readMap(abi, f0Map); m2 != 0 && mem.readMap(abi, m2) == m2) {
                    if (std::uint16_t mapItype = V8AbiLayout::kInvalidInstanceType;
                        mem.readObj(m2, I::kMapInstanceTypeOffset, mapItype) &&
                        mapItype != V8AbiLayout::kInvalidInstanceType &&
                        mapItype >= static_cast<std::uint16_t>(I::kFirstNonstringType)) {
                        abi.instanceTypeMap = mapItype;
                    }
                }
            }
        }
    }

    {
        const auto sIntern = v8::String::NewFromUtf8Literal(
                isolate, "__clover_intern_probe_7f3a__", v8::NewStringType::kInternalized);
        const auto sNormal =
                v8::String::NewFromUtf8Literal(isolate, "__clover_normal_probe_9c1b__", v8::NewStringType::kNormal);
        if (!sIntern.IsEmpty() && !sNormal.IsEmpty()) {
            const auto tInt = mem.readInstanceType(abi, V8AbiLayout::unwrapLocal(sIntern));
            if (const auto tNorm = mem.readInstanceType(abi, V8AbiLayout::unwrapLocal(sNormal));
                tInt != V8AbiLayout::kInvalidInstanceType && tNorm != V8AbiLayout::kInvalidInstanceType &&
                tInt < static_cast<std::uint16_t>(I::kFirstNonstringType) &&
                tNorm < static_cast<std::uint16_t>(I::kFirstNonstringType)) {
                if (const auto diff = static_cast<std::uint16_t>(tInt ^ tNorm);
                    diff != 0 && (tInt & diff) == 0 && (tNorm & diff) == diff) {
                    abi.stringNotInternalizedBit = diff;
                }
            }
        }
    }

    {
        constexpr std::string_view    kSeq1 = "__CLOVER_SEQ1_PROBE_918273__";
        constexpr std::u16string_view kSeq2 = u"__CLOVER_SEQ2_\u4e2d\u6587_PROBE__";
        v8::Local<v8::String>         s1;
        v8::Local<v8::String>         s2;
        if (v8::String::NewFromUtf8(isolate, kSeq1.data(), v8::NewStringType::kNormal, static_cast<int>(kSeq1.size()))
                    .ToLocal(&s1) &&
            v8::String::NewFromTwoByte(isolate,
                                       reinterpret_cast<const std::uint16_t*>(kSeq2.data()),
                                       v8::NewStringType::kNormal,
                                       kSeq2.size())
                    .ToLocal(&s2)) {
            const Addr a1 = V8AbiLayout::unwrapLocal(s1);
            const Addr a2 = V8AbiLayout::unwrapLocal(s2);
            const auto t1 = mem.readInstanceType(abi, a1);
            const auto t2 = mem.readInstanceType(abi, a2);
            if (t1 != V8AbiLayout::kInvalidInstanceType && t2 != V8AbiLayout::kInvalidInstanceType &&
                ((t1 & 0x07) == 0) && ((t2 & 0x07) == 0)) {
                for (std::int32_t off = static_cast<std::int32_t>(abi.taggedSize); off <= 24; off += 4) {
                    std::uint32_t l1{}, l2{};
                    if (mem.readObj(a1, off, l1) && mem.readObj(a2, off, l2) && l1 == kSeq1.size() &&
                        l2 == kSeq2.size()) {
                        abi.stringLengthOffset = off;
                        break;
                    }
                }
                if (abi.stringLengthOffset >= 0) {
                    for (std::int32_t off = abi.stringLengthOffset + 4; off <= 32; off += 4) {
                        if (mem.isReadable(a1 - v8::internal::kHeapObjectTag + off, kSeq1.size()) &&
                            std::memcmp(reinterpret_cast<const void*>(a1 - v8::internal::kHeapObjectTag + off),
                                        kSeq1.data(),
                                        kSeq1.size()) == 0) {
                            abi.seqOneByteCharsOffset = off;
                            break;
                        }
                    }
                    for (std::int32_t off = abi.stringLengthOffset + 4; off <= 32; off += 4) {
                        if (mem.isReadable(a2 - v8::internal::kHeapObjectTag + off, kSeq2.size() * 2) &&
                            std::memcmp(reinterpret_cast<const void*>(a2 - v8::internal::kHeapObjectTag + off),
                                        kSeq2.data(),
                                        kSeq2.size() * 2) == 0) {
                            abi.seqTwoByteCharsOffset = off;
                            break;
                        }
                    }
                }
            }
        }
    }

    if (const Addr heapNumAddr = V8AbiLayout::unwrapLocal(v8::Number::New(isolate, 1234567.875));
        IsPlausibleHeapObject(heapNumAddr)) {
        if (const auto t = mem.readInstanceType(abi, heapNumAddr); t != V8AbiLayout::kInvalidInstanceType) {
            abi.instanceTypeHeapNumber = t;
        }
    }

    auto getFnAddr = [&](const std::string_view key) -> Addr {
        const auto v = GetObjProp(isolate, context, bag, key);
        return !v.IsEmpty() && v->IsFunction() ? V8AbiLayout::unwrapLocal(v) : 0;
    };

    const Addr f1               = getFnAddr("f1");
    const Addr f2               = getFnAddr("f2");
    const Addr f0               = getFnAddr("f0");
    const Addr fTrue            = getFnAddr("fTrue");
    const Addr fSmi             = getFnAddr("fSmi");
    const Addr fStrings         = getFnAddr("fStrings");
    const Addr f5               = getFnAddr("f5");
    const Addr f11              = getFnAddr("f11");
    const Addr fStrict          = getFnAddr("fStrict");
    const Addr fArrow           = getFnAddr("fArrow");
    const Addr fAsync           = getFnAddr("fAsync");
    const Addr fGen             = getFnAddr("fGen");
    const Addr fAsyncGen        = getFnAddr("fAsyncGen");
    const Addr fAsyncArrow      = getFnAddr("fAsyncArrow");
    const Addr fMethod          = getFnAddr("fMethod");
    const Addr fAsyncMethod     = getFnAddr("fAsyncMethod");
    const Addr fGenMethod       = getFnAddr("fGenMethod");
    const Addr fAsyncGenMethod  = getFnAddr("fAsyncGenMethod");
    const Addr fGetter          = getFnAddr("fGetter");
    const Addr fSetter          = getFnAddr("fSetter");
    const Addr fObjLit          = getFnAddr("fObjLit");
    const Addr fLocals          = getFnAddr("fLocals");
    const Addr fNewTarget       = getFnAddr("fNewTarget");
    const Addr fCold            = getFnAddr("fCold");
    const Addr fWarm            = getFnAddr("fWarm");
    const Addr fWarmCls         = getFnAddr("fWarmCls");
    const Addr fClsA            = getFnAddr("fClsA");
    const Addr fClsB            = getFnAddr("fClsB");
    const Addr fUninvoked       = getFnAddr("fUninvoked");
    const Addr fUninvokedNested = getFnAddr("fUninvokedNested");
    const Addr fBudget1         = getFnAddr("fBudget1");
    const Addr fBudget2         = getFnAddr("fBudget2");
    const Addr fOther           = V8AbiLayout::unwrapLocal(otherVal);

    if (f1 == 0 || f2 == 0 || f0 == 0 || fTrue == 0 || fSmi == 0 || f5 == 0 || f11 == 0 || fOther == 0) {
        return Unexpected(MakeJsHookError("V8AbiProbe: missing calibration function handles"));
    }

    const auto tagged          = static_cast<std::int32_t>(abi.taggedSize);
    abi.instanceTypeJsFunction = mem.readInstanceType(abi, f0);

    for (std::int32_t off = tagged; off <= 16 * tagged; off += tagged) {
        Addr v1 = 0, v2 = 0, v0 = 0, v5 = 0;
        if (!mem.readTaggedMain(abi, f1, off, v1) || !mem.readTaggedMain(abi, f2, off, v2) ||
            !mem.readTaggedMain(abi, f0, off, v0) || !mem.readTaggedMain(abi, f5, off, v5)) {
            continue;
        }
        if (!IsPlausibleHeapObject(v1) || !IsPlausibleHeapObject(v2)) {
            continue;
        }

        if (abi.jsFunctionContextOffset < 0 && v1 != v2) {
            bool found1 = false;
            bool found2 = false;
            for (std::int32_t slotOff = 2 * tagged; slotOff <= 16 * tagged; slotOff += tagged) {
                Addr e1 = 0, e2 = 0;
                if (mem.readTaggedMain(abi, v1, slotOff, e1) && V8AbiLayout::isSmi(e1) &&
                    V8AbiLayout::smiToInt(e1) == 0x13371) {
                    found1 = true;
                }
                if (mem.readTaggedMain(abi, v2, slotOff, e2) && V8AbiLayout::isSmi(e2) &&
                    V8AbiLayout::smiToInt(e2) == 0x24482) {
                    found2 = true;
                }
            }
            if (found1 && found2) {
                abi.jsFunctionContextOffset = off;
            }
        }

        if (abi.jsFunctionSharedOffset < 0 && v1 == v2 && IsPlausibleHeapObject(v0) && IsPlausibleHeapObject(v5) &&
            v0 != v5 && v1 != v0) {
            Addr v11 = 0;
            if (!mem.readTaggedMain(abi, f11, off, v11) || !IsPlausibleHeapObject(v11)) {
                continue;
            }
            const auto t1 = mem.readInstanceType(abi, v1);
            const auto t0 = mem.readInstanceType(abi, v0);
            const auto t5 = mem.readInstanceType(abi, v5);
            if (const auto t11 = mem.readInstanceType(abi, v11);
                t1 == V8AbiLayout::kInvalidInstanceType || t1 != t0 || t1 != t5 || t1 != t11) {
                continue;
            }
            for (std::int32_t pOff = tagged; pOff <= 96; pOff += 2) {
                std::uint16_t p0{}, p1{}, p5{}, p11{};
                if (!mem.readObj(v0, pOff, p0) || !mem.readObj(v1, pOff, p1) || !mem.readObj(v5, pOff, p5) ||
                    !mem.readObj(v11, pOff, p11)) {
                    continue;
                }
                if (p0 == 0 && p1 == 3 && p5 == 5 && p11 == 11) {
                    abi.jsFunctionSharedOffset              = off;
                    abi.instanceTypeSfi                     = t1;
                    abi.sfiFormalParameterCountOffset       = pOff;
                    abi.sfiFormalParamCountIncludesReceiver = false;
                    break;
                }
                if (p0 == 1 && p1 == 4 && p5 == 6 && p11 == 12) {
                    abi.jsFunctionSharedOffset              = off;
                    abi.instanceTypeSfi                     = t1;
                    abi.sfiFormalParameterCountOffset       = pOff;
                    abi.sfiFormalParamCountIncludesReceiver = true;
                    break;
                }
            }
        }
    }

    if (abi.jsFunctionSharedOffset < 0 || abi.jsFunctionContextOffset < 0) {
        return Unexpected(
                MakeJsHookError(std::format("V8AbiProbe: failed to locate JSFunction offsets (sfi={}, ctx={})",
                                            abi.jsFunctionSharedOffset,
                                            abi.jsFunctionContextOffset)));
    }

    const Addr sfi0 = abi.readJsFunctionSfi(f0);
    if (abi.pointerCompression && IsPlausibleHeapObject(sfi0)) {
        (void) mem.readObj(sfi0, I::kHeapObjectMapOffset, abi.sfiMapWord);
    }
    const Addr sfiTrue           = abi.readJsFunctionSfi(fTrue);
    const Addr sfiSmi            = abi.readJsFunctionSfi(fSmi);
    const Addr sfiStrings        = abi.readJsFunctionSfi(fStrings);
    const Addr sfi5              = abi.readJsFunctionSfi(f5);
    const Addr sfi11             = abi.readJsFunctionSfi(f11);
    const Addr sfiStrict         = abi.readJsFunctionSfi(fStrict);
    const Addr sfiArrow          = abi.readJsFunctionSfi(fArrow);
    const Addr sfiAsync          = abi.readJsFunctionSfi(fAsync);
    const Addr sfiGen            = abi.readJsFunctionSfi(fGen);
    const Addr sfiAsyncGen       = abi.readJsFunctionSfi(fAsyncGen);
    const Addr sfiAsyncArrow     = fAsyncArrow != 0 ? abi.readJsFunctionSfi(fAsyncArrow) : 0;
    const Addr sfiMethod         = fMethod != 0 ? abi.readJsFunctionSfi(fMethod) : 0;
    const Addr sfiAsyncMethod    = fAsyncMethod != 0 ? abi.readJsFunctionSfi(fAsyncMethod) : 0;
    const Addr sfiGenMethod      = fGenMethod != 0 ? abi.readJsFunctionSfi(fGenMethod) : 0;
    const Addr sfiAsyncGenMethod = fAsyncGenMethod != 0 ? abi.readJsFunctionSfi(fAsyncGenMethod) : 0;
    const Addr sfiGetter         = fGetter != 0 ? abi.readJsFunctionSfi(fGetter) : 0;
    const Addr sfiSetter         = fSetter != 0 ? abi.readJsFunctionSfi(fSetter) : 0;
    const Addr sfiObjLit         = abi.readJsFunctionSfi(fObjLit);
    const Addr sfiLocals         = abi.readJsFunctionSfi(fLocals);
    const Addr sfiNewTarget      = abi.readJsFunctionSfi(fNewTarget);
    const Addr sfiOther          = abi.readJsFunctionSfi(fOther);

    if (const auto jdtRawBase = ProbeJsDispatchTableBase(isolate); IsPlausibleUserPointer(jdtRawBase)) {
        std::vector<std::uintptr_t> candidateBases;
        candidateBases.push_back(jdtRawBase);
        std::uintptr_t derefBase = 0;
        if (mem.readRawAddr(jdtRawBase, derefBase) && IsPlausibleUserPointer(derefBase)) {
            candidateBases.push_back(derefBase);
        }

        for (const auto base: candidateBases) {
            for (std::int32_t dhOff = tagged; dhOff <= 16 * tagged && !abi.jsDispatchTableValid; dhOff += 4) {
                if (dhOff == abi.jsFunctionSharedOffset || dhOff == abi.jsFunctionContextOffset) {
                    continue;
                }
                std::uint32_t h0{}, h1{}, h5{}, h11{};
                if (!mem.readObj(f0, dhOff, h0) || !mem.readObj(f1, dhOff, h1) || !mem.readObj(f5, dhOff, h5) ||
                    !mem.readObj(f11, dhOff, h11)) {
                    continue;
                }
                if (h0 == 0 || h1 == 0 || h5 == 0 || h11 == 0 || h0 == h5 || h5 == h11) {
                    continue;
                }
                for (constexpr std::array kShifts = {8u, 9u, 10u, 7u, 0u}; const auto shift: kShifts) {
                    const std::uint32_t i0  = h0 >> shift;
                    const std::uint32_t i1  = h1 >> shift;
                    const std::uint32_t i5  = h5 >> shift;
                    const std::uint32_t i11 = h11 >> shift;
                    if (i0 == 0 || i0 > 4'000'000u || i1 > 4'000'000u || i5 > 4'000'000u || i11 > 4'000'000u) {
                        continue;
                    }
                    for (constexpr std::array<std::size_t, 2> kEntrySizes = {16u, 24u};
                         const auto                           entrySize: kEntrySizes) {
                        const auto e0  = base + static_cast<std::uintptr_t>(i0) * entrySize;
                        const auto e1  = base + static_cast<std::uintptr_t>(i1) * entrySize;
                        const auto e5  = base + static_cast<std::uintptr_t>(i5) * entrySize;
                        const auto e11 = base + static_cast<std::uintptr_t>(i11) * entrySize;
                        if (!mem.isReadable(e0, entrySize) || !mem.isReadable(e1, entrySize) ||
                            !mem.isReadable(e5, entrySize) || !mem.isReadable(e11, entrySize)) {
                            continue;
                        }

                        std::int32_t paramOff = -1;
                        for (std::int32_t po = 0; po < static_cast<std::int32_t>(entrySize); po += 2) {
                            std::uint16_t p0{}, p1{}, p5{}, p11{};
                            std::memcpy(&p0, reinterpret_cast<const void*>(e0 + po), 2);
                            std::memcpy(&p1, reinterpret_cast<const void*>(e1 + po), 2);
                            std::memcpy(&p5, reinterpret_cast<const void*>(e5 + po), 2);
                            std::memcpy(&p11, reinterpret_cast<const void*>(e11 + po), 2);
                            if (p0 == 1 && p1 == 4 && p5 == 6 && p11 == 12) {
                                paramOff = po;
                                break;
                            }
                        }
                        if (paramOff < 0) {
                            continue;
                        }

                        std::int32_t   epOff = -1;
                        std::uintptr_t epVal = 0;
                        for (std::int32_t eo = 0; eo + 8 <= static_cast<std::int32_t>(entrySize); eo += 8) {
                            std::uintptr_t a0{}, a5{}, a11{};
                            std::memcpy(&a0, reinterpret_cast<const void*>(e0 + eo), 8);
                            std::memcpy(&a5, reinterpret_cast<const void*>(e5 + eo), 8);
                            std::memcpy(&a11, reinterpret_cast<const void*>(e11 + eo), 8);
                            if (IsPlausibleUserPointer(a0) && a0 == a5 && a0 == a11 && (a0 & 1u) == 0u) {
                                epOff = eo;
                                epVal = a0;
                                break;
                            }
                        }
                        if (epOff < 0) {
                            continue;
                        }

                        const std::int32_t pWordOff = paramOff & ~7;
                        if (pWordOff + 8 <= static_cast<std::int32_t>(entrySize) &&
                            (pWordOff + 8 <= epOff || pWordOff >= epOff + 8)) {
                            std::uint64_t w0 = 0, w5 = 0, w11 = 0;
                            std::memcpy(&w0, reinterpret_cast<const void*>(e0 + pWordOff), 8);
                            std::memcpy(&w5, reinterpret_cast<const void*>(e5 + pWordOff), 8);
                            std::memcpy(&w11, reinterpret_cast<const void*>(e11 + pWordOff), 8);
                            const std::uint32_t bitShift = static_cast<std::uint32_t>((paramOff - pWordOff) * 8);
                            const std::uint64_t pMask    = bitShift == 0 ? 0x1FFFFULL : (0xFFFFULL << bitShift);
                            const std::uint64_t codeBits = w0 & ~pMask;
                            if (codeBits != 0 && codeBits == (w5 & ~pMask) && codeBits == (w11 & ~pMask)) {
                                abi.jsDispatchParamWordOffset  = pWordOff;
                                abi.jsDispatchCodeWordTemplate = codeBits;
                                abi.jsDispatchParamBitMask     = pMask;
                                if (bitShift == 0) {
                                    if (const Addr unpacked = (codeBits >> 16) | v8::internal::kHeapObjectTag;
                                        IsPlausibleHeapObject(unpacked)) {
                                        abi.interpreterTrampolineCode = unpacked;
                                    }
                                }
                            }
                        }

                        std::int32_t codeOff = -1;
                        Addr         codeVal = abi.interpreterTrampolineCode;
                        if (abi.jsDispatchParamWordOffset < 0) {
                            for (std::int32_t co = 0; co + tagged <= static_cast<std::int32_t>(entrySize);
                                 co += tagged) {
                                if ((co >= epOff && co < epOff + 8) || (co >= paramOff && co < paramOff + 2)) {
                                    continue;
                                }
                                Addr c0 = 0, c5 = 0, c11 = 0;
                                if (abi.pointerCompression) {
                                    std::uint32_t r0{}, r5{}, r11{};
                                    std::memcpy(&r0, reinterpret_cast<const void*>(e0 + co), 4);
                                    std::memcpy(&r5, reinterpret_cast<const void*>(e5 + co), 4);
                                    std::memcpy(&r11, reinterpret_cast<const void*>(e11 + co), 4);
                                    if (r0 == r5 && r0 == r11 && (r0 & 1u) == 1u) {
                                        c0 = (abi.sandboxEnabled && abi.trustedCageBase != 0 ? abi.trustedCageBase
                                                                                             : abi.mainCageBase) +
                                             r0;
                                        c5 = c11 = c0;
                                    }
                                } else {
                                    std::memcpy(&c0, reinterpret_cast<const void*>(e0 + co), 8);
                                    std::memcpy(&c5, reinterpret_cast<const void*>(e5 + co), 8);
                                    std::memcpy(&c11, reinterpret_cast<const void*>(e11 + co), 8);
                                }
                                if (IsPlausibleHeapObject(c0) && c0 == c5 && c0 == c11) {
                                    codeOff = co;
                                    codeVal = c0;
                                    break;
                                }
                            }
                        }

                        abi.jsDispatchTableBase             = base;
                        abi.jsDispatchEntrySize             = entrySize;
                        abi.jsDispatchHandleShift           = shift;
                        abi.jsDispatchParamCountOffset      = paramOff;
                        abi.jsDispatchEntrypointOffset      = epOff;
                        abi.jsDispatchCodeOffset            = codeOff;
                        abi.jsFunctionDispatchHandleOffset  = dhOff;
                        abi.interpreterTrampolineEntrypoint = epVal;
                        abi.interpreterTrampolineCode       = codeVal;
                        abi.jsDispatchTableValid            = true;
                        break;
                    }
                    if (abi.jsDispatchTableValid) {
                        break;
                    }
                }
            }
            if (abi.jsDispatchTableValid) {
                break;
            }
        }
    }

    for (std::int32_t off = tagged; off <= 16 * tagged && abi.sfiScriptOffset < 0; off += tagged) {
        Addr sc0 = 0, sc5 = 0, scOther = 0;
        if (!mem.readTaggedMain(abi, sfi0, off, sc0) || !mem.readTaggedMain(abi, sfi5, off, sc5) ||
            !mem.readTaggedMain(abi, sfiOther, off, scOther)) {
            continue;
        }
        if (!IsPlausibleHeapObject(sc0) || sc0 != sc5 || !IsPlausibleHeapObject(scOther) || sc0 == scOther) {
            continue;
        }
        const auto sc0Type = mem.readInstanceType(abi, sc0);
        if (sc0Type == V8AbiLayout::kInvalidInstanceType || sc0Type != mem.readInstanceType(abi, scOther)) {
            continue;
        }

        std::int32_t nameOff = -1;
        for (std::int32_t sOff = tagged; sOff <= 20 * tagged; sOff += tagged) {
            Addr n0 = 0, nOther = 0;
            if (mem.readTaggedMain(abi, sc0, sOff, n0) && mem.readTaggedMain(abi, scOther, sOff, nOther) &&
                SafeCheckHeapObjectStringMatches(mem, isolate, abi, n0, "__clover_calib_main__") &&
                SafeCheckHeapObjectStringMatches(mem, isolate, abi, nOther, "__clover_calib_other__")) {
                nameOff = sOff;
                break;
            }
        }
        if (nameOff >= 0) {
            abi.sfiScriptOffset    = off;
            abi.instanceTypeScript = sc0Type;
            abi.scriptNameOffset   = nameOff;

            for (std::int32_t sOff = tagged; sOff <= 24 * tagged; sOff += tagged) {
                Addr val = 0;
                if (!mem.readTaggedMain(abi, sc0, sOff, val)) {
                    continue;
                }
                if (abi.scriptSourceOffset < 0 && sOff != nameOff &&
                    SafeCheckHeapObjectStringMatches(mem, isolate, abi, val, kMainProbeSrc)) {
                    if (Addr valOther = 0;
                        mem.readTaggedMain(abi, scOther, sOff, valOther) &&
                        SafeCheckHeapObjectStringMatches(
                                mem, isolate, abi, valOther, "(function otherScriptFn(x){ return x + 7; })")) {
                        abi.scriptSourceOffset = sOff;
                    }
                }
                if (abi.scriptIdOffset < 0 && V8AbiLayout::isSmi(val) && V8AbiLayout::smiToInt(val) == mainScriptId) {
                    if (Addr valOther = 0; mem.readTaggedMain(abi, scOther, sOff, valOther) &&
                                           V8AbiLayout::isSmi(valOther) &&
                                           V8AbiLayout::smiToInt(valOther) == otherScriptId) {
                        abi.scriptIdOffset = sOff;
                    }
                }
                if (abi.scriptInfosOffset < 0 && IsPlausibleHeapObject(val)) {
                    if (Addr rawWlen = 0; mem.readTaggedMain(abi, val, abi.fixedArrayLengthOffset, rawWlen) &&
                                          V8AbiLayout::isSmi(rawWlen)) {
                        if (const std::int32_t wlen = V8AbiLayout::smiToInt(rawWlen); wlen >= 10 && wlen <= 256) {
                            bool has0 = false, has5 = false, has11 = false;
                            for (std::int32_t wi = 0; wi < wlen; ++wi) {
                                Addr rawElem = 0;
                                if (!mem.readTaggedMain(
                                            abi, val, abi.fixedArrayElementsOffset + wi * tagged, rawElem)) {
                                    break;
                                }
                                const Addr elem = V8AbiLayout::clearWeak(rawElem);
                                if (elem == sfi0) {
                                    has0 = true;
                                } else if (elem == sfi5) {
                                    has5 = true;
                                } else if (elem == sfi11) {
                                    has11 = true;
                                }
                            }
                            if (has0 && has5 && has11) {
                                abi.scriptInfosOffset          = sOff;
                                abi.instanceTypeWeakFixedArray = mem.readInstanceType(abi, val);
                            }
                        }
                    }
                }
            }
        }
    }

    auto inspectBytecodeCandidate = [&](const Addr bcCand) -> bool {
        if (!IsPlausibleHeapObject(bcCand)) {
            return false;
        }
        const auto bcType = mem.readInstanceType(abi, bcCand);
        if (bcType == V8AbiLayout::kInvalidInstanceType) {
            return false;
        }
        for (std::int32_t cpOff = tagged; cpOff <= 16 * tagged; cpOff += tagged) {
            for (const bool useTrusted: {abi.sandboxEnabled && abi.pointerCompression, false}) {
                Addr       cp = 0;
                const bool ok = useTrusted ? mem.readTaggedTrusted(abi, bcCand, cpOff, cp)
                                           : mem.readTaggedMain(abi, bcCand, cpOff, cp);
                if (!ok) {
                    continue;
                }
                if (const auto match = ProbeArrayForMagicStrings(
                            mem, isolate, abi, cp, "__CLOVER_CALIB_S1__", "__CLOVER_CALIB_S2__");
                    match.matched) {
                    abi.instanceTypeBytecodeArray           = bcType;
                    abi.bytecodeConstantPoolOffset          = cpOff;
                    abi.bytecodeConstantPoolUsesTrustedCage = useTrusted;
                    abi.constantPoolLengthIsSmi             = match.lengthIsSmi;
                    abi.constantPoolLengthOffset            = match.lengthOffset;
                    abi.constantPoolElementsOffset          = match.elementsOffset;
                    return true;
                }
            }
        }
        return false;
    };

    if (abi.sandboxEnabled) {
        for (std::int32_t off = tagged; off <= 16 * tagged && abi.sfiTrustedFunctionDataOffset < 0; off += 4) {
            std::uint32_t handle = 0;
            if (mem.readObj(sfiStrings, off, handle)) {
                if (const Addr cand = mem.resolveTrustedHandle(abi, handle); inspectBytecodeCandidate(cand)) {
                    abi.sfiTrustedFunctionDataOffset     = off;
                    abi.sfiTrustedFunctionDataIsIndirect = true;
                }
            }
        }
    }
    if (abi.sfiTrustedFunctionDataOffset < 0) {
        for (std::int32_t off = tagged; off <= 16 * tagged && abi.sfiTrustedFunctionDataOffset < 0; off += tagged) {
            Addr cand = 0;
            if (mem.readTaggedMain(abi, sfiStrings, off, cand) && inspectBytecodeCandidate(cand)) {
                abi.sfiTrustedFunctionDataOffset     = off;
                abi.sfiTrustedFunctionDataIsIndirect = false;
            }
        }
    }

    if (abi.sfiTrustedFunctionDataOffset < 0 || abi.bytecodeConstantPoolOffset < 0) {
        return Unexpected(MakeJsHookError(
                std::format("V8AbiProbe: failed to locate SFI->BytecodeArray->ConstantPool (sfiData={}, cp={})",
                            abi.sfiTrustedFunctionDataOffset,
                            abi.bytecodeConstantPoolOffset)));
    }

    if (fUninvoked != 0 && fUninvokedNested != 0) {
        const Addr sfiU1          = abi.readJsFunctionSfi(fUninvoked);
        const Addr sfiU2          = abi.readJsFunctionSfi(fUninvokedNested);
        auto       readRawDataObj = [&](const Addr sfi) noexcept -> Addr {
            if (!IsPlausibleHeapObject(sfi)) {
                return 0;
            }
            if (abi.sfiTrustedFunctionDataIsIndirect) {
                std::uint32_t h = 0;
                if (!mem.readObj(sfi, abi.sfiTrustedFunctionDataOffset, h) || h == 0 ||
                    (h & v8::internal::kCodePointerHandleMarker) != 0) {
                    return 0;
                }
                return mem.resolveTrustedHandle(abi, h);
            }
            Addr d = 0;
            return mem.readTaggedMain(abi, sfi, abi.sfiTrustedFunctionDataOffset, d) ? d : 0;
        };
        const Addr ud1 = readRawDataObj(sfiU1);
        const Addr ud2 = readRawDataObj(sfiU2);
        if (IsPlausibleHeapObject(ud1) && IsPlausibleHeapObject(ud2) &&
            mem.readInstanceType(abi, ud1) != abi.instanceTypeBytecodeArray &&
            mem.readInstanceType(abi, ud2) != abi.instanceTypeBytecodeArray) {
            constexpr std::string_view kU1Marker = "uninvokedFn()";
            constexpr std::string_view kU1Tail   = "return o.a; }";
            constexpr std::string_view kU2Marker = "uninvokedNestedFn(a)";
            constexpr std::string_view kU2Tail   = "return a + b; }; }";
            constexpr auto             u1Open    = static_cast<std::int32_t>(kMainProbeSrc.find(kU1Marker) + 11);
            constexpr auto u1End  = static_cast<std::int32_t>(kMainProbeSrc.find(kU1Tail, u1Open) + kU1Tail.size());
            constexpr auto u2Open = static_cast<std::int32_t>(kMainProbeSrc.find(kU2Marker) + 17);
            constexpr auto u2End  = static_cast<std::int32_t>(kMainProbeSrc.find(kU2Tail, u2Open) + kU2Tail.size());
            for (std::int32_t off = tagged; off <= 48; off += 4) {
                std::int32_t s1{}, e1{}, s2{}, e2{};
                if (mem.readObj(ud1, off, s1) && mem.readObj(ud1, off + 4, e1) && mem.readObj(ud2, off, s2) &&
                    mem.readObj(ud2, off + 4, e2) && s1 == u1Open && e1 == u1End && s2 == u2Open && e2 == u2End) {
                    abi.uncompiledDataStartPosOffset          = off;
                    abi.uncompiledDataEndPosOffset            = off + 4;
                    abi.instanceTypeUncompiledWithoutPreparse = mem.readInstanceType(abi, ud1);
                    abi.instanceTypeUncompiledWithPreparse    = mem.readInstanceType(abi, ud2);
                    break;
                }
            }
        }
    }

    if (abi.sandboxEnabled && abi.sfiTrustedFunctionDataIsIndirect) {
        const auto hStrings  = static_cast<std::uint32_t>(abi.readSfiTrustedDataRaw(sfiStrings));
        const Addr bcStrings = mem.resolveTrustedHandle(abi, hStrings);
        if (IsPlausibleHeapObject(bcStrings) && hStrings != 0) {
            for (std::int32_t off = 4; off <= 16; off += 4) {
                std::uint32_t candH = 0;
                if (mem.readObj(bcStrings, off, candH) && candH == hStrings) {
                    abi.bytecodeSelfIndirectPointerOffset = off;
                    break;
                }
            }
        }
    }

    const Addr bc0 = abi.readSfiBytecodeArray(sfi0);
    if (abi.pointerCompression && IsPlausibleHeapObject(bc0)) {
        (void) mem.readObj(bc0, I::kHeapObjectMapOffset, abi.bytecodeArrayMapWord);
    }
    const Addr bcTrue      = abi.readSfiBytecodeArray(sfiTrue);
    const Addr bcSmi       = abi.readSfiBytecodeArray(sfiSmi);
    const Addr bc5         = abi.readSfiBytecodeArray(sfi5);
    const Addr bc11        = abi.readSfiBytecodeArray(sfi11);
    const Addr bcStrict    = abi.readSfiBytecodeArray(sfiStrict);
    const Addr bcLocals    = abi.readSfiBytecodeArray(sfiLocals);
    const Addr bcNewTarget = abi.readSfiBytecodeArray(sfiNewTarget);
    const Addr bcObjLit    = abi.readSfiBytecodeArray(sfiObjLit);

    if (bc0 == 0 || bcTrue == 0 || bcSmi == 0 || bc5 == 0 || bc11 == 0 || bcStrict == 0 || bcLocals == 0 ||
        bcNewTarget == 0) {
        return Unexpected(MakeJsHookError("V8AbiProbe: failed to resolve BytecodeArray on calibration SFIs"));
    }

    for (std::int32_t off = tagged; off <= 64; off += 4) {
        std::int32_t l0{}, lTrue{}, lSmi{}, l5{};
        if (mem.readObj(bc0, off, l0) && mem.readObj(bcTrue, off, lTrue) && mem.readObj(bcSmi, off, lSmi) &&
            mem.readObj(bc5, off, l5) && l0 == 2 && lTrue == 2 && lSmi == 3 && l5 > 12 && l5 < 1024) {
            abi.bytecodeLengthOffset = off;
            abi.bytecodeLengthIsSmi  = false;
            break;
        }
        if (off % tagged == 0) {
            Addr s0{}, sTrue{}, sSmi{}, s5{};
            if (mem.readTaggedMain(abi, bc0, off, s0) && mem.readTaggedMain(abi, bcTrue, off, sTrue) &&
                mem.readTaggedMain(abi, bcSmi, off, sSmi) && mem.readTaggedMain(abi, bc5, off, s5) &&
                V8AbiLayout::isSmi(s0) && V8AbiLayout::isSmi(sTrue) && V8AbiLayout::isSmi(sSmi) &&
                V8AbiLayout::isSmi(s5) && V8AbiLayout::smiToInt(s0) == 2 && V8AbiLayout::smiToInt(sTrue) == 2 &&
                V8AbiLayout::smiToInt(sSmi) == 3 && V8AbiLayout::smiToInt(s5) > 12 &&
                V8AbiLayout::smiToInt(s5) < 1024) {
                abi.bytecodeLengthOffset = off;
                abi.bytecodeLengthIsSmi  = true;
                break;
            }
        }
    }

    for (std::int32_t off = 16; off <= 96; ++off) {
        std::uint8_t b0_0{}, b0_1{}, bt_0{}, bt_1{}, bs_0{}, bs_1{}, bs_2{}, bst_0{}, bst_1{}, bst_2{};
        if (!mem.readObj(bc0, off, b0_0) || !mem.readObj(bc0, off + 1, b0_1) || !mem.readObj(bcTrue, off, bt_0) ||
            !mem.readObj(bcTrue, off + 1, bt_1) || !mem.readObj(bcSmi, off, bs_0) ||
            !mem.readObj(bcSmi, off + 1, bs_1) || !mem.readObj(bcSmi, off + 2, bs_2) ||
            !mem.readObj(bcStrict, off, bst_0) || !mem.readObj(bcStrict, off + 1, bst_1) ||
            !mem.readObj(bcStrict, off + 2, bst_2)) {
            continue;
        }
        if (b0_1 == bt_1 && b0_1 == bs_2 && b0_1 == bst_2 && b0_0 != bt_0 && b0_0 != bs_0 && bt_0 != bs_0 &&
            bs_0 == bst_0 && bs_1 == 42 && bst_1 == 1) {
            abi.bytecodeBytesOffset = off;
            break;
        }
    }

    if (abi.bytecodeLengthOffset < 0 || abi.bytecodeBytesOffset < 0) {
        return Unexpected(MakeJsHookError(
                std::format("V8AbiProbe: failed to locate BytecodeArray length/bytes (len={}, bytes={})",
                            abi.bytecodeLengthOffset,
                            abi.bytecodeBytesOffset)));
    }

    for (std::int32_t off = tagged; off + 4 <= abi.bytecodeBytesOffset; off += 2) {
        constexpr std::int32_t kPtrSize = sizeof(void*);
        if (off == abi.bytecodeLengthOffset || off == abi.bytecodeConstantPoolOffset) {
            continue;
        }

        if (off % 4 == 0 && abi.bytecodeFrameSizeOffset < 0) {
            std::int32_t fs0{}, fsL{};
            if (mem.readObj(bc0, off, fs0) && mem.readObj(bcLocals, off, fsL) && fs0 >= 0 && fs0 <= 64 * kPtrSize &&
                fs0 % kPtrSize == 0 && fsL >= fs0 + 8 * kPtrSize && fsL <= 256 * kPtrSize && fsL % kPtrSize == 0) {
                abi.bytecodeFrameSizeOffset = off;
            }
        }

        if (abi.bytecodeParameterSizeOffset < 0) {
            std::uint16_t u0{}, u5{}, u11{};
            if (mem.readObj(bc0, off, u0) && mem.readObj(bc5, off, u5) && mem.readObj(bc11, off, u11) && u0 == 1 &&
                u5 == 6 && u11 == 12) {
                abi.bytecodeParameterSizeOffset = off;
                abi.bytecodeParameterSizeIsU16  = true;
                abi.bytecodeParameterUnitBytes  = 1;
            } else if (off % 4 == 0) {
                std::int32_t i0{}, i5{}, i11{};
                if (mem.readObj(bc0, off, i0) && mem.readObj(bc5, off, i5) && mem.readObj(bc11, off, i11)) {
                    if (i0 == kPtrSize && i5 == 6 * kPtrSize && i11 == 12 * kPtrSize) {
                        abi.bytecodeParameterSizeOffset = off;
                        abi.bytecodeParameterSizeIsU16  = false;
                        abi.bytecodeParameterUnitBytes  = static_cast<std::size_t>(kPtrSize);
                    } else if (i0 == 1 && i5 == 6 && i11 == 12) {
                        abi.bytecodeParameterSizeOffset = off;
                        abi.bytecodeParameterSizeIsU16  = false;
                        abi.bytecodeParameterUnitBytes  = 1;
                    }
                }
            }
        }

        if (off % 4 == 0 && abi.bytecodeIncomingNewTargetOffset < 0) {
            std::int32_t nt0{}, nt1{};
            if (mem.readObj(bc0, off, nt0) && mem.readObj(bcNewTarget, off, nt1) && nt0 == 0 && nt1 < 0 && nt1 > -64) {
                abi.bytecodeIncomingNewTargetOffset = off;
            }
        }
    }

    for (std::int32_t off = tagged; off + tagged <= abi.bytecodeBytesOffset; off += tagged) {
        if (off == abi.bytecodeConstantPoolOffset || off == abi.bytecodeLengthOffset ||
            off == abi.bytecodeFrameSizeOffset || off == abi.bytecodeParameterSizeOffset ||
            off == abi.bytecodeIncomingNewTargetOffset) {
            continue;
        }
        for (const bool useTrusted: {abi.sandboxEnabled && abi.pointerCompression, false}) {
            Addr       ht0 = 0, ht5 = 0;
            const bool ok0 =
                    useTrusted ? mem.readTaggedTrusted(abi, bc0, off, ht0) : mem.readTaggedMain(abi, bc0, off, ht0);
            const bool ok5 =
                    useTrusted ? mem.readTaggedTrusted(abi, bc5, off, ht5) : mem.readTaggedMain(abi, bc5, off, ht5);
            if (!ok0 || !ok5 || !IsPlausibleHeapObject(ht0) || !IsPlausibleHeapObject(ht5) || ht0 == ht5) {
                continue;
            }
            const auto t0 = mem.readInstanceType(abi, ht0);
            if (const auto t5 = mem.readInstanceType(abi, ht5);
                t0 == 0 || t0 == V8AbiLayout::kInvalidInstanceType || t0 != t5) {
                continue;
            }

            std::int32_t iLen0{}, iLen5{};
            if (mem.readObj(ht0, tagged, iLen0) && mem.readObj(ht5, tagged, iLen5) && iLen0 == 0 && iLen5 >= 16 &&
                iLen5 <= 512 && iLen5 % 4 == 0) {
                abi.bytecodeHandlerTableOffset          = off;
                abi.bytecodeHandlerTableUsesTrustedCage = useTrusted;
                abi.handlerTableLengthIsSmi             = false;
                abi.handlerTableLengthOffset            = tagged;
                abi.handlerTableDataOffset              = 2 * tagged;
                break;
            }
            Addr rawLen0 = 0, rawLen5 = 0;
            if (mem.readTaggedMain(abi, ht0, tagged, rawLen0) && mem.readTaggedMain(abi, ht5, tagged, rawLen5) &&
                V8AbiLayout::isSmi(rawLen0) && V8AbiLayout::isSmi(rawLen5) && V8AbiLayout::smiToInt(rawLen0) == 0 &&
                V8AbiLayout::smiToInt(rawLen5) >= 16 && V8AbiLayout::smiToInt(rawLen5) <= 512 &&
                V8AbiLayout::smiToInt(rawLen5) % 4 == 0) {
                abi.bytecodeHandlerTableOffset          = off;
                abi.bytecodeHandlerTableUsesTrustedCage = useTrusted;
                abi.handlerTableLengthIsSmi             = true;
                abi.handlerTableLengthOffset            = tagged;
                abi.handlerTableDataOffset              = 2 * tagged;
                break;
            }
        }
        if (abi.bytecodeHandlerTableOffset >= 0) {
            break;
        }
    }

    if (abi.sandboxEnabled && abi.sfiTrustedFunctionDataIsIndirect && abi.bytecodeBytesOffset > tagged) {
        const auto hStrings  = static_cast<std::uint32_t>(abi.readSfiBytecodeTrustedDataRaw(sfiStrings));
        const auto h5        = static_cast<std::uint32_t>(abi.readSfiBytecodeTrustedDataRaw(sfi5));
        const Addr bcStrings = abi.readSfiBytecodeArray(sfiStrings);
        if (hStrings != 0 && h5 != 0 && hStrings != h5 && IsPlausibleHeapObject(bcStrings) &&
            IsPlausibleHeapObject(bc5) && bcStrings != bc5) {
            for (std::int32_t off = tagged; off + tagged <= abi.bytecodeBytesOffset; off += tagged) {
                if (off == abi.bytecodeSelfIndirectPointerOffset || off == abi.bytecodeLengthOffset ||
                    off == abi.bytecodeConstantPoolOffset || off == abi.bytecodeHandlerTableOffset ||
                    off == abi.bytecodeFrameSizeOffset || off == abi.bytecodeParameterSizeOffset ||
                    off == abi.bytecodeIncomingNewTargetOffset) {
                    continue;
                }
                Addr w1 = 0, w2 = 0;
                if (!mem.readTaggedMain(abi, bcStrings, off, w1) || !mem.readTaggedMain(abi, bc5, off, w2) ||
                    !IsPlausibleHeapObject(w1) || !IsPlausibleHeapObject(w2) || w1 == w2) {
                    continue;
                }
                const auto wt1 = mem.readInstanceType(abi, w1);
                const auto wt2 = mem.readInstanceType(abi, w2);
                if (wt1 == V8AbiLayout::kInvalidInstanceType || wt1 != wt2 ||
                    wt1 < static_cast<std::uint16_t>(I::kFirstNonstringType) || wt1 == abi.instanceTypeBytecodeArray) {
                    continue;
                }
                for (std::int32_t wOff = tagged; wOff <= 4 * tagged; wOff += 4) {
                    std::uint32_t wh1{}, wh2{};
                    if (mem.readObj(w1, wOff, wh1) && mem.readObj(w2, wOff, wh2) && wh1 == hStrings && wh2 == h5) {
                        abi.bytecodeWrapperOffset         = off;
                        abi.instanceTypeBytecodeWrapper   = wt1;
                        abi.bytecodeWrapperBytecodeOffset = wOff;
                        break;
                    }
                }
                if (abi.bytecodeWrapperOffset >= 0) {
                    break;
                }
            }
        }
    }

    if (bcObjLit != 0) {
        const Addr cp  = abi.readBytecodeConstantPool(bcObjLit);
        const auto len = abi.readConstantPoolLength(cp);
        for (std::int32_t i = 0; i < len && abi.instanceTypeObjectBoilerplate == 0; ++i) {
            const Addr elem = abi.readConstantPoolElement(cp, i);
            if (!IsPlausibleHeapObject(elem) || mem.isString(abi, elem)) {
                continue;
            }
            Addr rawLenAddr = 0;
            if (!mem.readTaggedMain(abi, elem, tagged, rawLenAddr) || !V8AbiLayout::isSmi(rawLenAddr)) {
                continue;
            }
            const std::int32_t rawLen = V8AbiLayout::smiToInt(rawLenAddr);
            if (rawLen < 2 || rawLen > 8) {
                continue;
            }
            for (const std::int32_t elemOff: {2 * tagged, 3 * tagged, 4 * tagged, 5 * tagged}) {
                Addr k0{}, v0{}, k1{}, v1{};
                if (!mem.readTaggedMain(abi, elem, elemOff, k0) ||
                    !mem.readTaggedMain(abi, elem, elemOff + tagged, v0) ||
                    !mem.readTaggedMain(abi, elem, elemOff + 2 * tagged, k1) ||
                    !mem.readTaggedMain(abi, elem, elemOff + 3 * tagged, v1)) {
                    continue;
                }
                if (SafeCheckHeapObjectStringMatches(mem, isolate, abi, k0, "__cl_k1__") && V8AbiLayout::isSmi(v0) &&
                    V8AbiLayout::smiToInt(v0) == 1 &&
                    SafeCheckHeapObjectStringMatches(mem, isolate, abi, k1, "__cl_k2__") && V8AbiLayout::isSmi(v1) &&
                    V8AbiLayout::smiToInt(v1) == 2) {
                    abi.instanceTypeObjectBoilerplate   = mem.readInstanceType(abi, elem);
                    abi.objectBoilerplateElementsOffset = elemOff;
                    if (rawLen == 2) {
                        abi.objectBoilerplateLengthIsPairs = true;
                        abi.objectBoilerplateLengthBias    = 0;
                    } else {
                        abi.objectBoilerplateLengthIsPairs = false;
                        abi.objectBoilerplateLengthBias    = rawLen >= 4 ? rawLen - 4 : 0;
                    }
                    if (abi.pointerCompression) {
                        (void) mem.readObj(elem, I::kHeapObjectMapOffset, abi.objectBoilerplateMapWord);
                    }
                    break;
                }
            }
        }
    }

    for (std::int32_t off = tagged; off <= 96 && abi.sfiFlagsOffset < 0; off += 4) {
        if (off == abi.sfiTrustedFunctionDataOffset || off == abi.sfiScriptOffset ||
            off == abi.sfiFormalParameterCountOffset) {
            continue;
        }
        std::uint32_t fl0{}, fl5{}, flStrict{}, flArrow{}, flAsync{}, flGen{}, flAsyncGen{};
        if (!mem.readObj(sfi0, off, fl0) || !mem.readObj(sfi5, off, fl5) || !mem.readObj(sfiStrict, off, flStrict) ||
            !mem.readObj(sfiArrow, off, flArrow) || !mem.readObj(sfiAsync, off, flAsync) ||
            !mem.readObj(sfiGen, off, flGen) || !mem.readObj(sfiAsyncGen, off, flAsyncGen)) {
            continue;
        }

        const std::uint32_t strictDiff = fl0 ^ flStrict;
        if (strictDiff == 0 || std::popcount(strictDiff) > 2) {
            continue;
        }
        for (std::uint32_t shift = 0; shift <= 27; ++shift) {
            const std::uint32_t mask = 0x1Fu << shift;
            const std::uint32_t k0   = (fl0 & mask) >> shift;
            const std::uint32_t k5   = (fl5 & mask) >> shift;
            const std::uint32_t kSt  = (flStrict & mask) >> shift;
            const std::uint32_t kA   = (flArrow & mask) >> shift;
            const std::uint32_t kAs  = (flAsync & mask) >> shift;
            const std::uint32_t kG   = (flGen & mask) >> shift;
            if (const std::uint32_t kAG = (flAsyncGen & mask) >> shift;
                k0 == k5 && k0 == kSt && k0 != kA && k0 != kAs && k0 != kG && k0 != kAG && kA != kAs && kA != kG &&
                kA != kAG && kAs != kG && kAs != kAG && kG != kAG && k0 < 28 && kA < 28 && kAs < 28 && kG < 28 &&
                kAG < 28) {
                abi.sfiFlagsOffset        = off;
                abi.sfiFlagStrictMask     = strictDiff & ~mask;
                abi.sfiFlagKindShift      = shift;
                abi.sfiFlagKindMask       = mask;
                abi.sfiKindNormal         = k0;
                abi.sfiKindArrow          = kA;
                abi.sfiKindAsync          = kAs;
                abi.sfiKindGenerator      = kG;
                abi.sfiKindAsyncGenerator = kAG;
                auto extractKind          = [&](const Addr sfiAddr) -> std::uint32_t {
                    std::uint32_t rawFl = 0;
                    return sfiAddr != 0 && mem.readObj(sfiAddr, off, rawFl) ? (rawFl & mask) >> shift : 0xFFFFFFFFu;
                };
                abi.sfiKindAsyncArrow                  = extractKind(sfiAsyncArrow);
                abi.sfiKindConciseMethod               = extractKind(sfiMethod);
                abi.sfiKindAsyncConciseMethod          = extractKind(sfiAsyncMethod);
                abi.sfiKindConciseGeneratorMethod      = extractKind(sfiGenMethod);
                abi.sfiKindAsyncConciseGeneratorMethod = extractKind(sfiAsyncGenMethod);
                abi.sfiKindGetter                      = extractKind(sfiGetter);
                abi.sfiKindSetter                      = extractKind(sfiSetter);
                break;
            }
        }
    }

    if (abi.sfiFlagsOffset >= 0) {
        std::uint32_t    allInner  = 0xFFFFFFFFu;
        bool             hasInner  = false;
        const std::array innerSfis = {
                sfi0,
                sfi5,
                sfiStrict,
                sfiArrow,
                sfiAsync,
                sfiGen,
                sfiAsyncGen,
                sfiMethod,
                sfiGetter,
                sfiSetter,
        };
        for (const Addr s: innerSfis) {
            std::uint32_t fl = 0;
            if (s != 0 && mem.readObj(s, abi.sfiFlagsOffset, fl)) {
                allInner &= fl;
                hasInner = true;
            }
        }
        std::uint32_t           nativeFlags = 0;
        v8::Local<v8::Function> nativeProbeFn;
        if (v8::Function::New(
                    context, [](const v8::FunctionCallbackInfo<v8::Value>&) {}, {}, 0, v8::ConstructorBehavior::kThrow)
                    .ToLocal(&nativeProbeFn)) {
            if (const Addr sfiNative = abi.readJsFunctionSfi(V8AbiLayout::unwrapLocal(nativeProbeFn));
                IsPlausibleHeapObject(sfiNative) && mem.readInstanceType(abi, sfiNative) == abi.instanceTypeSfi) {
                (void) mem.readObj(sfiNative, abi.sfiFlagsOffset, nativeFlags);
            }
        }
        if (hasInner) {
            const std::uint32_t cand = allInner & ~nativeFlags & ~abi.sfiFlagKindMask & ~abi.sfiFlagStrictMask;
            if (std::popcount(cand) == 1) {
                abi.sfiFlagAllowLazyCompilationMask = cand;
            }
        }
    }

    for (std::int32_t off = tagged; off <= 16 * tagged && abi.jsFunctionFeedbackCellOffset < 0; off += tagged) {
        if (off == abi.jsFunctionSharedOffset || off == abi.jsFunctionContextOffset ||
            off == abi.jsFunctionDispatchHandleOffset) {
            continue;
        }
        Addr v0 = 0, v5 = 0, v1 = 0;
        if (!mem.readTaggedMain(abi, f0, off, v0) || !mem.readTaggedMain(abi, f5, off, v5) ||
            !mem.readTaggedMain(abi, f1, off, v1)) {
            continue;
        }
        if (!IsPlausibleHeapObject(v0) || !IsPlausibleHeapObject(v5) || !IsPlausibleHeapObject(v1)) {
            continue;
        }
        if (v0 == v5 || v0 == v1 || v5 == v1) {
            continue;
        }
        const auto t0 = mem.readInstanceType(abi, v0);
        const auto t5 = mem.readInstanceType(abi, v5);
        if (const auto t1 = mem.readInstanceType(abi, v1);
            t0 != V8AbiLayout::kInvalidInstanceType && t0 == t5 && t0 == t1 && t0 != abi.instanceTypeSfi) {
            abi.jsFunctionFeedbackCellOffset = off;
        }
    }

    if (abi.jsFunctionFeedbackCellOffset >= 0 && fCold != 0 && fWarm != 0) {
        const Addr fcCold = abi.readJsFunctionFeedbackCell(fCold);
        if (const Addr fcWarm = abi.readJsFunctionFeedbackCell(fWarm);
            IsPlausibleHeapObject(fcCold) && IsPlausibleHeapObject(fcWarm)) {
            for (std::int32_t off = tagged; off <= 6 * tagged; off += tagged) {
                Addr vc = 0, vw = 0;
                if (!mem.readTaggedMain(abi, fcCold, off, vc) || !mem.readTaggedMain(abi, fcWarm, off, vw) ||
                    !IsPlausibleHeapObject(vc) || !IsPlausibleHeapObject(vw) || vc == vw) {
                    continue;
                }
                Addr       vcLen = 0;
                const bool vcIsEmptyReset =
                        vc == abi.undefinedValue || (mem.readTaggedMain(abi, vc, tagged, vcLen) &&
                                                     V8AbiLayout::isSmi(vcLen) && V8AbiLayout::smiToInt(vcLen) == 0);
                if (vcIsEmptyReset && vw != abi.undefinedValue) {
                    abi.feedbackCellValueOffset    = off;
                    abi.instanceTypeFeedbackVector = mem.readInstanceType(abi, vw);
                    if (vc != abi.undefinedValue) {
                        abi.emptyClosureFeedbackCellArray        = vc;
                        abi.instanceTypeClosureFeedbackCellArray = mem.readInstanceType(abi, vc);
                    }
                    break;
                }
            }
        }
        if (abi.emptyClosureFeedbackCellArray != 0 && fWarm != 0 && fWarmCls != 0 && abi.feedbackCellValueOffset >= 0) {
            const Addr fcW  = abi.readJsFunctionFeedbackCell(fWarm);
            const Addr fcWc = abi.readJsFunctionFeedbackCell(fWarmCls);
            Addr       fvW = 0, fvWc = 0;
            if (IsPlausibleHeapObject(fcW) && IsPlausibleHeapObject(fcWc) &&
                mem.readTaggedMain(abi, fcW, abi.feedbackCellValueOffset, fvW) &&
                mem.readTaggedMain(abi, fcWc, abi.feedbackCellValueOffset, fvWc) && IsPlausibleHeapObject(fvW) &&
                IsPlausibleHeapObject(fvWc)) {
                for (std::int32_t fvOff = tagged; fvOff <= 12 * tagged; fvOff += tagged) {
                    Addr aW = 0, aWc = 0;
                    if (!mem.readTaggedMain(abi, fvW, fvOff, aW) || !mem.readTaggedMain(abi, fvWc, fvOff, aWc)) {
                        continue;
                    }
                    Addr lenWc = 0;
                    if (aW == abi.emptyClosureFeedbackCellArray && IsPlausibleHeapObject(aWc) && aWc != aW &&
                        mem.readInstanceType(abi, aWc) == abi.instanceTypeClosureFeedbackCellArray &&
                        mem.readTaggedMain(abi, aWc, tagged, lenWc) && V8AbiLayout::isSmi(lenWc) &&
                        V8AbiLayout::smiToInt(lenWc) == 1) {
                        abi.feedbackVectorClosureFeedbackCellArrayOffset = fvOff;
                        break;
                    }
                }
            }
        }
        if (fClsA != 0 && fClsB != 0) {
            const Addr fcA = abi.readJsFunctionFeedbackCell(fClsA);
            if (const Addr fcB = abi.readJsFunctionFeedbackCell(fClsB); IsPlausibleHeapObject(fcA) && fcA == fcB) {
                abi.manyClosuresCell = fcA;
            }
        }
        if (abi.emptyClosureFeedbackCellArray == 0 && fUninvoked != 0 && abi.feedbackCellValueOffset >= 0) {
            if (const Addr fcU = abi.readJsFunctionFeedbackCell(fUninvoked); IsPlausibleHeapObject(fcU)) {
                Addr vu = 0, vuLen = 0;
                if (mem.readTaggedMain(abi, fcU, abi.feedbackCellValueOffset, vu) && IsPlausibleHeapObject(vu) &&
                    vu != abi.undefinedValue && mem.readTaggedMain(abi, vu, tagged, vuLen) &&
                    V8AbiLayout::isSmi(vuLen) && V8AbiLayout::smiToInt(vuLen) == 0) {
                    abi.emptyClosureFeedbackCellArray = vu;
                }
            }
        }

        if (fBudget1 != 0 && fBudget2 != 0) {
            const Addr          fc1 = abi.readJsFunctionFeedbackCell(fBudget1);
            const Addr          fc2 = abi.readJsFunctionFeedbackCell(fBudget2);
            const std::uint32_t dh1 = abi.readJsFunctionDispatchHandle(fBudget1);
            const std::uint32_t dh2 = abi.readJsFunctionDispatchHandle(fBudget2);
            if (IsPlausibleHeapObject(fc1) && IsPlausibleHeapObject(fc2) && fc1 != fc2) {
                for (const std::int32_t off:
                     {abi.feedbackCellValueOffset + tagged, abi.feedbackCellValueOffset + tagged + 4}) {
                    std::int32_t b1{}, b2{};
                    if (!mem.readObj(fc1, off, b1) || !mem.readObj(fc2, off, b2)) {
                        continue;
                    }
                    if ((dh1 != 0 && static_cast<std::uint32_t>(b1) == dh1) ||
                        (dh2 != 0 && static_cast<std::uint32_t>(b2) == dh2)) {
                        continue;
                    }
                    if (b1 > 0 && b2 >= 0 && b1 > b2 && (b1 - b2) >= 2 && (b1 - b2) <= 256) {
                        abi.feedbackCellInterruptBudgetOffset  = off;
                        abi.initialFeedbackCellInterruptBudget = b1 + (b1 - b2);
                        break;
                    }
                }
            }
        }

        if (fUninvoked != 0 && abi.jsDispatchTableValid && abi.jsDispatchEntrypointOffset >= 0) {
            if (const auto dh = abi.readJsFunctionDispatchHandle(fUninvoked); dh != 0) {
                const auto idx = dh >> abi.jsDispatchHandleShift;
                const auto entryAddr =
                        abi.jsDispatchTableBase + static_cast<std::uintptr_t>(idx) * abi.jsDispatchEntrySize;
                std::uintptr_t ep = 0;
                if (mem.readRawAddr(entryAddr + abi.jsDispatchEntrypointOffset, ep) && ep != 0 &&
                    ep != abi.interpreterTrampolineEntrypoint) {
                    abi.compileLazyEntrypoint = ep;
                }
            }
        }
    }

    for (std::int32_t off = tagged; off <= 16 * tagged && abi.sfiOuterScopeOrFeedbackMetadataOffset < 0;
         off += tagged) {
        if (off == abi.sfiTrustedFunctionDataOffset || off == abi.sfiScriptOffset) {
            continue;
        }
        Addr m0 = 0, mTrue = 0, mSmi = 0, m5 = 0, m11 = 0;
        if (!mem.readTaggedMain(abi, sfi0, off, m0) || !mem.readTaggedMain(abi, sfiTrue, off, mTrue) ||
            !mem.readTaggedMain(abi, sfiSmi, off, mSmi) || !mem.readTaggedMain(abi, sfi5, off, m5) ||
            !mem.readTaggedMain(abi, sfi11, off, m11)) {
            continue;
        }
        if (!IsPlausibleHeapObject(m0) || m0 != mTrue || m0 != mSmi || !IsPlausibleHeapObject(m5) ||
            !IsPlausibleHeapObject(m11) || m5 == m0 || m11 == m0 || m5 == m11) {
            continue;
        }
        const auto t0 = mem.readInstanceType(abi, m0);
        const auto t5 = mem.readInstanceType(abi, m5);
        if (const auto t11 = mem.readInstanceType(abi, m11); t0 != V8AbiLayout::kInvalidInstanceType && t0 == t5 &&
                                                             t0 == t11 && t0 != abi.instanceTypeScript &&
                                                             t0 != abi.instanceTypeSfi) {
            abi.sfiOuterScopeOrFeedbackMetadataOffset = off;
        }
    }

    auto fieldMatchesName = [&](const Addr val, const std::string_view expectedName) -> bool {
        if (SafeCheckHeapObjectStringMatches(mem, isolate, abi, val, expectedName)) {
            return true;
        }
        if (!IsPlausibleHeapObject(val)) {
            return false;
        }
        for (std::int32_t i = tagged; i <= 16 * tagged; i += tagged) {
            if (Addr elem = 0; mem.readTaggedMain(abi, val, i, elem) &&
                               SafeCheckHeapObjectStringMatches(mem, isolate, abi, elem, expectedName)) {
                return true;
            }
        }
        return false;
    };
    for (std::int32_t off = tagged; off <= 16 * tagged && abi.sfiNameOrScopeInfoOffset < 0; off += tagged) {
        if (off == abi.sfiTrustedFunctionDataOffset || off == abi.sfiScriptOffset ||
            off == abi.sfiOuterScopeOrFeedbackMetadataOffset) {
            continue;
        }
        Addr n0 = 0, n5 = 0;
        if (mem.readTaggedMain(abi, sfi0, off, n0) && mem.readTaggedMain(abi, sfi5, off, n5) &&
            fieldMatchesName(n0, "arity0") && fieldMatchesName(n5, "arity5")) {
            abi.sfiNameOrScopeInfoOffset = off;
        }
    }

    const auto fSparkplugVal = GetObjProp(isolate, context, bag, "fSparkplug");
    if (!fSparkplugVal.IsEmpty() && fSparkplugVal->IsFunction()) {
        const auto fnSp      = fSparkplugVal.As<v8::Function>();
        auto       liveSfiSp = [&]() noexcept -> Addr { return abi.readJsFunctionSfi(V8AbiLayout::unwrapLocal(fnSp)); };
        auto       isBaselineInstalled = [&]() noexcept -> bool {
            const Addr s = liveSfiSp();
            if (!IsPlausibleHeapObject(s)) {
                return false;
            }
            if (abi.sfiTrustedFunctionDataIsIndirect) {
                return (static_cast<std::uint32_t>(abi.readSfiTrustedDataRaw(s)) &
                        v8::internal::kCodePointerHandleMarker) != 0;
            }
            const Addr d = abi.readTaggedMain(s, abi.sfiTrustedFunctionDataOffset);
            return IsPlausibleHeapObject(d) && mem.readInstanceType(abi, d) != abi.instanceTypeBytecodeArray;
        };
        if (!isBaselineInstalled()) {
            const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(5);
            for (int attempt = 0; attempt < 30 && !isBaselineInstalled(); ++attempt) {
                for (int k = 0; k < 64; ++k) {
                    v8::Local<v8::Value> arg = v8::Integer::New(isolate, k & 1);
                    (void) fnSp->Call(context, v8::Undefined(isolate), 1, &arg);
                }
                if (isBaselineInstalled() || std::chrono::steady_clock::now() >= deadline) {
                    break;
                }
                std::this_thread::yield();
            }
        }

        const Addr curSfiSp = liveSfiSp();
        if (abi.sandboxEnabled && abi.sfiTrustedFunctionDataIsIndirect && curSfiSp != 0 &&
            abi.codePointerTableBase != 0) {
            const auto spHandle = static_cast<std::uint32_t>(abi.readSfiTrustedDataRaw(curSfiSp));
            if ((spHandle & v8::internal::kCodePointerHandleMarker) != 0) {
                const auto                  origCptBase = abi.codePointerTableBase;
                std::vector<std::uintptr_t> cptCandidates;
                cptCandidates.push_back(origCptBase);
                std::uintptr_t deref = 0;
                if (mem.readRawAddr(origCptBase, deref) && IsPlausibleUserPointer(deref)) {
                    cptCandidates.push_back(deref);
                }

                auto matchesSparkplugBc = [&](const Addr cand) -> bool {
                    if (!IsPlausibleHeapObject(cand)) {
                        return false;
                    }
                    Addr bc = 0;
                    if (mem.readInstanceType(abi, cand) == abi.instanceTypeBytecodeArray) {
                        bc = cand;
                    } else {
                        for (std::int32_t ioff = 2 * tagged; ioff <= 3 * tagged; ioff += tagged) {
                            Addr x = 0;
                            if (mem.readTaggedTrusted(abi, cand, ioff, x) && IsPlausibleHeapObject(x) &&
                                mem.readInstanceType(abi, x) == abi.instanceTypeBytecodeArray) {
                                bc = x;
                                break;
                            }
                        }
                    }
                    if (bc == 0) {
                        return false;
                    }
                    const Addr cp = abi.readBytecodeConstantPool(bc);
                    return ProbeArrayForMagicStrings(mem, isolate, abi, cp, "__CLOVER_SP_S1__", "__CLOVER_SP_S2__")
                            .matched;
                };

                bool calibrated = false;
                for (const auto candBase: cptCandidates) {
                    abi.codePointerTableBase = candBase;
                    const Addr codeObj       = mem.resolveCodeHandle(abi, spHandle);
                    const auto codeType      = IsPlausibleHeapObject(codeObj) ? mem.readInstanceType(abi, codeObj)
                                                                              : V8AbiLayout::kInvalidInstanceType;
                    if (!IsPlausibleHeapObject(codeObj) || codeType == V8AbiLayout::kInvalidInstanceType ||
                        codeType < static_cast<std::uint16_t>(I::kFirstNonstringType)) {
                        continue;
                    }
                    for (std::int32_t off = 2 * tagged; off <= 128 && !calibrated; off += 4) {
                        Addr directCand = 0;
                        if (mem.readTaggedTrusted(abi, codeObj, off, directCand) && matchesSparkplugBc(directCand)) {
                            abi.instanceTypeCode            = codeType;
                            abi.codeBytecodeFieldOffset     = off;
                            abi.codeBytecodeFieldIsIndirect = false;
                            calibrated                      = true;
                            break;
                        }
                        std::uint32_t h = 0;
                        if (mem.readObj(codeObj, off, h) && h != 0 &&
                            (h & v8::internal::kCodePointerHandleMarker) == 0) {
                            if (const Addr indCand = mem.resolveTrustedHandle(abi, h); matchesSparkplugBc(indCand)) {
                                abi.instanceTypeCode            = codeType;
                                abi.codeBytecodeFieldOffset     = off;
                                abi.codeBytecodeFieldIsIndirect = true;
                                calibrated                      = true;
                                break;
                            }
                        }
                    }
                    if (calibrated) {
                        break;
                    }
                }
                if (!calibrated) {
                    abi.codePointerTableBase = origCptBase;
                }
            }
        } else if (!abi.sfiTrustedFunctionDataIsIndirect && curSfiSp != 0) {
            Addr dataObj = 0;
            if (mem.readTaggedMain(abi, curSfiSp, abi.sfiTrustedFunctionDataOffset, dataObj) &&
                IsPlausibleHeapObject(dataObj)) {
                const auto dt = mem.readInstanceType(abi, dataObj);
                if (dt != V8AbiLayout::kInvalidInstanceType && dt != abi.instanceTypeBytecodeArray) {
                    bool calibrated = false;
                    for (std::int32_t off = tagged; off <= 128 && !calibrated; off += tagged) {
                        Addr cand = 0;
                        if (!mem.readTaggedMain(abi, dataObj, off, cand) || !IsPlausibleHeapObject(cand)) {
                            continue;
                        }
                        Addr bc = mem.readInstanceType(abi, cand) == abi.instanceTypeBytecodeArray ? cand : 0;
                        if (bc == 0) {
                            for (std::int32_t ioff = tagged; ioff <= 3 * tagged; ioff += tagged) {
                                Addr inner = 0;
                                if (mem.readTaggedMain(abi, cand, ioff, inner) && IsPlausibleHeapObject(inner) &&
                                    mem.readInstanceType(abi, inner) == abi.instanceTypeBytecodeArray) {
                                    bc = inner;
                                    break;
                                }
                            }
                        }
                        if (bc != 0 && ProbeArrayForMagicStrings(mem,
                                                                 isolate,
                                                                 abi,
                                                                 abi.readBytecodeConstantPool(bc),
                                                                 "__CLOVER_SP_S1__",
                                                                 "__CLOVER_SP_S2__")
                                               .matched) {
                            abi.instanceTypeCode            = dt;
                            abi.codeBytecodeFieldOffset     = off;
                            abi.codeBytecodeFieldIsIndirect = false;
                            calibrated                      = true;
                        }
                    }
                }
            }
        }
    }

    if (abi.jsDispatchTableValid && abi.codeBytecodeFieldOffset >= 0 && abi.instanceTypeCode != 0) {
        if (const auto fJitVal = GetObjProp(isolate, context, bag, "fJit");
            !fJitVal.IsEmpty() && fJitVal->IsFunction()) {
            const auto fnJit              = fJitVal.As<v8::Function>();
            auto       probeOptimizedCode = [&]() -> bool {
                const Addr fnAddr = V8AbiLayout::unwrapLocal(fnJit);
                const auto handle = abi.readJsFunctionDispatchHandle(fnAddr);
                if (const auto ep = abi.readDispatchEntrypoint(handle);
                    ep == 0 || ep == abi.interpreterTrampolineEntrypoint ||
                    (abi.compileLazyEntrypoint != 0 && ep == abi.compileLazyEntrypoint)) {
                    return false;
                }
                const Addr codeObj = abi.readDispatchCode(handle);
                if (!IsPlausibleHeapObject(codeObj) || mem.readInstanceType(abi, codeObj) != abi.instanceTypeCode) {
                    return false;
                }
                if (abi.extractBytecodeFromCodeOrData(codeObj) != 0) {
                    return false; // Still Sparkplug baseline, not Maglev/TurboFan yet
                }
                Addr dataObj = 0;
                if (abi.codeBytecodeFieldIsIndirect) {
                    std::uint32_t h = 0;
                    if (!mem.readObj(codeObj, abi.codeBytecodeFieldOffset, h) || h == 0) {
                        return false;
                    }
                    dataObj = mem.resolveTrustedHandle(abi, h);
                } else if (abi.sandboxEnabled) {
                    if (!mem.readTaggedTrusted(abi, codeObj, abi.codeBytecodeFieldOffset, dataObj)) {
                        return false;
                    }
                } else {
                    if (!mem.readTaggedMain(abi, codeObj, abi.codeBytecodeFieldOffset, dataObj)) {
                        return false;
                    }
                }
                if (!IsPlausibleHeapObject(dataObj)) {
                    return false;
                }
                const auto dt = mem.readInstanceType(abi, dataObj);
                if (dt == V8AbiLayout::kInvalidInstanceType || dt == abi.instanceTypeBytecodeArray) {
                    return false;
                }

                for (const std::int32_t lenOff: {tagged, 2 * tagged}) {
                    std::int32_t len   = 0;
                    bool         isSmi = false;
                    if (Addr rawSmi = 0;
                        mem.readTaggedMain(abi, dataObj, lenOff, rawSmi) && V8AbiLayout::isSmi(rawSmi)) {
                        if (const std::int32_t l = V8AbiLayout::smiToInt(rawSmi); l >= 4 && l <= 65536) {
                            len   = l;
                            isSmi = true;
                        }
                    }
                    if (len == 0) {
                        if (std::int32_t rawI32 = 0;
                            mem.readObj(dataObj, lenOff, rawI32) && rawI32 >= 4 && rawI32 <= 65536) {
                            len   = rawI32;
                            isSmi = false;
                        }
                    }
                    if (len == 0) {
                        continue;
                    }
                    abi.instanceTypeDeoptData = dt;
                    abi.deoptDataLengthIsSmi  = isSmi;
                    abi.deoptDataLengthOffset = lenOff;

                    const Addr sfiJit = abi.readJsFunctionSfi(fnAddr);
                    const Addr bcJit  = IsPlausibleHeapObject(sfiJit) ? abi.readSfiBytecodeArray(sfiJit) : 0;
                    if (IsPlausibleHeapObject(bcJit)) {
                        const std::int32_t elemBase = lenOff + tagged;
                        const std::int32_t scanLim  = std::min<std::int32_t>(len, 16);
                        auto               readSlot = [&](const Addr arr, const std::int32_t idx, Addr& out) -> bool {
                            const std::int32_t off = elemBase + idx * tagged;
                            return abi.sandboxEnabled ? mem.readTaggedTrusted(abi, arr, off, out)
                                                      : mem.readTaggedMain(abi, arr, off, out);
                        };
                        for (std::int32_t i = 0; i < scanLim; ++i) {
                            Addr elem = 0;
                            if (!readSlot(dataObj, i, elem) || !IsPlausibleHeapObject(elem)) {
                                continue;
                            }
                            if (elem == bcJit && abi.deoptDirectBytecodeIndex < 0) {
                                abi.deoptDirectBytecodeIndex = i;
                            } else if (abi.deoptProtectedLiteralsIndex < 0 && mem.readInstanceType(abi, elem) == dt) {
                                std::int32_t subLen = 0;
                                if (isSmi) {
                                    if (Addr sRaw = 0;
                                        mem.readTaggedMain(abi, elem, lenOff, sRaw) && V8AbiLayout::isSmi(sRaw)) {
                                        subLen = V8AbiLayout::smiToInt(sRaw);
                                    }
                                } else {
                                    (void) mem.readObj(elem, lenOff, subLen);
                                }
                                const std::int32_t subLim = std::min<std::int32_t>(subLen, 64);
                                for (std::int32_t j = 0; j < subLim; ++j) {
                                    if (Addr subElem = 0; readSlot(elem, j, subElem) && subElem == bcJit) {
                                        abi.deoptProtectedLiteralsIndex = i;
                                        break;
                                    }
                                }
                            }
                        }
                    }
                    return true;
                }
                return false;
            };

            if (!probeOptimizedCode()) {
                const auto           deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(25);
                v8::Local<v8::Value> arg      = v8::Integer::New(isolate, 300);
                for (int attempt = 0; attempt < 60 && !probeOptimizedCode(); ++attempt) {
                    for (int k = 0; k < 64; ++k) {
                        (void) fnJit->Call(context, v8::Undefined(isolate), 1, &arg);
                    }
                    if (probeOptimizedCode() || std::chrono::steady_clock::now() >= deadline) {
                        break;
                    }
                    std::this_thread::yield();
                }
            }

            if (abi.instanceTypeDeoptData != 0) {
                const auto fJit2Val = GetObjProp(isolate, context, bag, "fJit2");
                const auto fJit3Val = GetObjProp(isolate, context, bag, "fJit3");
                if (!fJit2Val.IsEmpty() && fJit2Val->IsFunction() && !fJit3Val.IsEmpty() && fJit3Val->IsFunction()) {
                    auto readDeoptDataFor = [&](const v8::Local<v8::Function> fn) -> Addr {
                        const Addr fnAddr = V8AbiLayout::unwrapLocal(fn);
                        const auto handle = abi.readJsFunctionDispatchHandle(fnAddr);
                        const auto ep     = abi.readDispatchEntrypoint(handle);
                        if (ep == 0 || ep == abi.interpreterTrampolineEntrypoint ||
                            (abi.compileLazyEntrypoint != 0 && ep == abi.compileLazyEntrypoint)) {
                            return 0;
                        }
                        const Addr codeObj = abi.readDispatchCode(handle);
                        if (!IsPlausibleHeapObject(codeObj) ||
                            mem.readInstanceType(abi, codeObj) != abi.instanceTypeCode ||
                            abi.extractBytecodeFromCodeOrData(codeObj) != 0) {
                            return 0;
                        }
                        Addr dataObj = 0;
                        if (abi.codeBytecodeFieldIsIndirect) {
                            std::uint32_t h = 0;
                            if (!mem.readObj(codeObj, abi.codeBytecodeFieldOffset, h) || h == 0) {
                                return 0;
                            }
                            dataObj = mem.resolveTrustedHandle(abi, h);
                        } else if (abi.sandboxEnabled) {
                            if (!mem.readTaggedTrusted(abi, codeObj, abi.codeBytecodeFieldOffset, dataObj)) {
                                return 0;
                            }
                        } else {
                            if (!mem.readTaggedMain(abi, codeObj, abi.codeBytecodeFieldOffset, dataObj)) {
                                return 0;
                            }
                        }
                        if (!IsPlausibleHeapObject(dataObj) ||
                            mem.readInstanceType(abi, dataObj) != abi.instanceTypeDeoptData) {
                            return 0;
                        }
                        return dataObj;
                    };
                    auto warmDeoptData = [&](const v8::Local<v8::Function> fn) -> Addr {
                        if (const Addr d = readDeoptDataFor(fn); d != 0) {
                            return d;
                        }
                        const auto           dl  = std::chrono::steady_clock::now() + std::chrono::milliseconds(30);
                        v8::Local<v8::Value> arg = v8::Integer::New(isolate, 200);
                        for (int attempt = 0; attempt < 80; ++attempt) {
                            for (int k = 0; k < 64; ++k) {
                                (void) fn->Call(context, v8::Undefined(isolate), 1, &arg);
                            }
                            if (const Addr d = readDeoptDataFor(fn); d != 0) {
                                return d;
                            }
                            if (std::chrono::steady_clock::now() >= dl) {
                                break;
                            }
                            std::this_thread::yield();
                        }
                        return readDeoptDataFor(fn);
                    };
                    auto readDeoptSmis = [&](const Addr dataObj, std::array<std::int32_t, 16>& outSmis) -> int {
                        outSmis.fill(-1);
                        std::int32_t len = 0;
                        if (abi.deoptDataLengthIsSmi) {
                            if (Addr raw = 0; mem.readTaggedMain(abi, dataObj, abi.deoptDataLengthOffset, raw) &&
                                              V8AbiLayout::isSmi(raw)) {
                                len = V8AbiLayout::smiToInt(raw);
                            }
                        } else {
                            (void) mem.readObj(dataObj, abi.deoptDataLengthOffset, len);
                        }
                        const int          lim      = std::min<int>(len, 16);
                        const std::int32_t elemBase = abi.deoptDataLengthOffset + tagged;
                        for (int i = 0; i < lim; ++i) {
                            if (Addr raw = 0; mem.readTaggedMain(abi, dataObj, elemBase + i * tagged, raw) &&
                                              V8AbiLayout::isSmi(raw)) {
                                outSmis[static_cast<std::size_t>(i)] = V8AbiLayout::smiToInt(raw);
                            }
                        }
                        return lim;
                    };
                    constexpr std::size_t kIsoScanBytes        = 131072;
                    constexpr std::size_t kIsoScanWords        = kIsoScanBytes / sizeof(std::int32_t);
                    const auto            isoBase              = reinterpret_cast<std::uintptr_t>(isolate);
                    auto                  snapshotIsolateWords = [&]() -> std::vector<std::int32_t> {
                        std::vector snap(kIsoScanWords, -1);
                        for (std::size_t off = 0; off < kIsoScanBytes; off += 4096) {
                            if (!mem.isReadable(isoBase + off, 4096)) {
                                break;
                            }
                            std::memcpy(snap.data() + off / sizeof(std::int32_t),
                                        reinterpret_cast<const void*>(isoBase + off),
                                        4096);
                        }
                        return snap;
                    };

                    if (const Addr d1 = readDeoptDataFor(fnJit); d1 != 0) {
                        std::array<std::int32_t, 16> s1{};
                        const int                    n1    = readDeoptSmis(d1, s1);
                        const auto                   snap1 = snapshotIsolateWords();
                        if (const Addr d2 = warmDeoptData(fJit2Val.As<v8::Function>()); d2 != 0) {
                            std::array<std::int32_t, 16> s2{};
                            const int                    n2    = readDeoptSmis(d2, s2);
                            const auto                   snap2 = snapshotIsolateWords();
                            if (const Addr d3 = warmDeoptData(fJit3Val.As<v8::Function>()); d3 != 0) {
                                std::array<std::int32_t, 16> s3{};
                                const int                    n3        = readDeoptSmis(d3, s3);
                                const auto                   snap3     = snapshotIsolateWords();
                                const int                    lim       = std::min({n1, n2, n3, 16});
                                std::int32_t                 bestIdx   = -1;
                                std::int32_t                 bestDelta = 1000000;
                                for (int i = 0; i < lim; ++i) {
                                    const auto v1 = s1[static_cast<std::size_t>(i)];
                                    const auto v2 = s2[static_cast<std::size_t>(i)];
                                    const auto v3 = s3[static_cast<std::size_t>(i)];
                                    if (v1 >= 0 && v2 > v1 && v3 > v2 && (v2 - v1) <= 16 && (v3 - v2) <= 16) {
                                        if (const std::int32_t dSum = (v2 - v1) + (v3 - v2); dSum < bestDelta) {
                                            bestDelta = dSum;
                                            bestIdx   = i;
                                        }
                                    }
                                }
                                if (bestIdx >= 0) {
                                    abi.deoptOptimizationIdIndex  = bestIdx;
                                    const auto                id1 = s1[static_cast<std::size_t>(bestIdx)];
                                    const auto                id2 = s2[static_cast<std::size_t>(bestIdx)];
                                    const auto                id3 = s3[static_cast<std::size_t>(bestIdx)];
                                    std::vector<std::int32_t> isoCands;
                                    std::vector<std::int32_t> exactCands;
                                    for (std::size_t w = 0; w < kIsoScanWords; ++w) {
                                        const auto x1 = snap1[w];
                                        const auto x2 = snap2[w];
                                        const auto x3 = snap3[w];
                                        if (x1 > id1 && x1 <= id2 && x2 > id2 && x2 <= id3 && x3 > id3 &&
                                            x3 <= id3 + 16) {
                                            const auto byteOff = static_cast<std::int32_t>(w * sizeof(std::int32_t));
                                            isoCands.push_back(byteOff);
                                            if (x1 == id2 && x2 == id3) {
                                                exactCands.push_back(byteOff);
                                            }
                                        }
                                    }
                                    if (isoCands.size() == 1) {
                                        abi.isolateNextOptimizationIdOffset = isoCands[0];
                                    } else if (exactCands.size() == 1) {
                                        abi.isolateNextOptimizationIdOffset = exactCands[0];
                                    }
                                }
                            }
                        }
                    }
                }
            }

            if (abi.instanceTypeDeoptData != 0 && IsPlausibleHeapObject(abi.interpreterTrampolineCode) &&
                abi.isJsBaselineOrOptimizedCode(abi.interpreterTrampolineCode)) {
                abi.instanceTypeDeoptData = 0;
            }
        }
    }

    abi.valid = abi.jsFunctionSharedOffset >= 0 && abi.jsFunctionContextOffset >= 0 &&
                abi.sfiTrustedFunctionDataOffset >= 0 && abi.bytecodeLengthOffset >= 0 &&
                abi.bytecodeBytesOffset >= 0 && abi.bytecodeConstantPoolOffset >= 0;

    if (!abi.valid) {
        return Unexpected(MakeJsHookError("V8AbiProbe: incomplete layout calibration: " + abi.summary()));
    }
    return abi;
}

bool HasAvx2Support() noexcept {
#if defined(__x86_64__) || defined(_M_X64)
    static const bool supported = []() noexcept -> bool {
    #if defined(_MSC_VER)
        int info[4]{};
        __cpuid(info, 0);
        if (info[0] < 7) {
            return false;
        }
        __cpuid(info, 1);
        if (constexpr int kOsXsaveAndAvx = (1 << 27) | (1 << 28); (info[2] & kOsXsaveAndAvx) != kOsXsaveAndAvx) {
            return false;
        }
        if ((_xgetbv(0) & 0x6ULL) != 0x6ULL) {
            return false;
        }
        __cpuidex(info, 7, 0);
        return (info[1] & (1 << 5)) != 0;
    #else
        return __builtin_cpu_supports("avx2");
    #endif
    }();
    return supported;
#else
    return false;
#endif
}

bool ReadMemoryChecked(const std::uintptr_t addr, void* out, const std::size_t bytes) noexcept {
    if (out == nullptr || bytes == 0) {
        return false;
    }
    thread_local SafeMemoryReader reader;
    if (!reader.isReadable(addr, bytes)) {
        return false;
    }
    std::memcpy(out, reinterpret_cast<const void*>(addr), bytes);
    return true;
}

bool IsExecutableAddress(const std::uintptr_t addr) noexcept {
    if (!IsPlausibleUserPointer(addr)) {
        return false;
    }
#if defined(CloverNT_SYSTEM_WINDOWS)
    MEMORY_BASIC_INFORMATION mbi{};
    if (::VirtualQuery(reinterpret_cast<LPCVOID>(addr), &mbi, sizeof(mbi)) == 0 || mbi.State != MEM_COMMIT) {
        return false;
    }
    constexpr DWORD kBad  = PAGE_NOACCESS | PAGE_GUARD;
    constexpr DWORD kExec = PAGE_EXECUTE | PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY;
    return (mbi.Protect & kBad) == 0 && (mbi.Protect & kExec) != 0;
#elif defined(CloverNT_SYSTEM_MACOS)
    mach_vm_address_t              regionAddr = addr;
    mach_vm_size_t                 regionSize = 0;
    vm_region_basic_info_data_64_t info{};
    mach_msg_type_number_t         infoCount  = VM_REGION_BASIC_INFO_COUNT_64;
    mach_port_t                    objectName = MACH_PORT_NULL;
    return ::mach_vm_region(::mach_task_self(),
                            &regionAddr,
                            &regionSize,
                            VM_REGION_BASIC_INFO_64,
                            reinterpret_cast<vm_region_info_t>(&info),
                            &infoCount,
                            &objectName) == KERN_SUCCESS &&
           addr >= regionAddr && (info.protection & VM_PROT_EXECUTE) != 0;
#elif defined(CloverNT_SYSTEM_LINUX)
    const int fd = ::open("/proc/self/maps", O_RDONLY);
    if (fd < 0) {
        return false;
    }
    std::string buf;
    char        chunk[4096];
    for (;;) {
        const ssize_t n = ::read(fd, chunk, sizeof(chunk));
        if (n <= 0) {
            break;
        }
        buf.append(chunk, static_cast<std::size_t>(n));
    }
    ::close(fd);
    auto parseHex = [](const std::string_view sv) noexcept -> std::uintptr_t {
        std::uintptr_t v = 0;
        for (const char c: sv) {
            std::uintptr_t d = 0;
            if (c >= '0' && c <= '9') {
                d = static_cast<std::uintptr_t>(c - '0');
            } else if (c >= 'a' && c <= 'f') {
                d = static_cast<std::uintptr_t>(c - 'a' + 10);
            } else if (c >= 'A' && c <= 'F') {
                d = static_cast<std::uintptr_t>(c - 'A' + 10);
            } else {
                break;
            }
            v = (v << 4) | d;
        }
        return v;
    };
    std::size_t pos = 0;
    while (pos < buf.size()) {
        const std::size_t nl   = buf.find('\n', pos);
        const std::size_t endL = nl == std::string::npos ? buf.size() : nl;
        const auto        line = std::string_view(buf).substr(pos, endL - pos);
        pos                    = nl == std::string::npos ? buf.size() : nl + 1;
        const auto dash        = line.find('-');
        const auto space       = line.find(' ');
        if (dash == std::string_view::npos || space == std::string_view::npos || space + 3 >= line.size() ||
            line[space + 3] != 'x') {
            continue;
        }
        const auto s = parseHex(line.substr(0, dash));
        const auto e = parseHex(line.substr(dash + 1, space - dash - 1));
        if (addr >= s && addr < e) {
            return true;
        }
    }
    return false;
#else
    return true;
#endif
}

} // namespace CloverNT::Core::JsHook
