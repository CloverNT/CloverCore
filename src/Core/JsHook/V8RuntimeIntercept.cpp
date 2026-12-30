#include <CloverNT/Core/JsHook/ScriptCapture.hpp>
#include <CloverNT/Core/JsHook/V8RuntimeIntercept.hpp>

#include <Mortis/InlineHook.hpp>

#include <capstone/capstone.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <format>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>

#if defined(CloverNT_SYSTEM_WINDOWS)
    #ifndef WIN32_LEAN_AND_MEAN
        #define WIN32_LEAN_AND_MEAN
    #endif
    #ifndef NOMINMAX
        #define NOMINMAX
    #endif
    #include <Windows.h>
#else
    #include <dlfcn.h>
    #if defined(CloverNT_SYSTEM_MACOS)
        #include <mach/mach.h>
        #include <mach/mach_vm.h>
    #elif defined(CloverNT_SYSTEM_LINUX)
        #include <fcntl.h>
        #include <unistd.h>
    #endif
#endif

namespace CloverNT::Core::JsHook {

namespace {

    using Addr           = v8::internal::Address;
    using V8RuntimeFnSig = Addr(int, Addr*, v8::internal::Isolate*);
    using V8RuntimeFnPtr = V8RuntimeFnSig*;

    [[nodiscard]] auto MakeInterceptError(std::string message) -> Error {
        return Error{
                .category = ErrorCategory::System,
                .code     = static_cast<std::int32_t>(CommonErrorCode::OperationFailed),
                .message  = std::move(message),
        };
    }

    [[nodiscard]] bool IsSameModule(const std::uintptr_t addr, const std::uintptr_t refAddr) noexcept {
        if (addr < 0x10000ULL || refAddr < 0x10000ULL) {
            return false;
        }
#if defined(CloverNT_SYSTEM_WINDOWS)
        HMODULE         modA   = nullptr;
        HMODULE         modB   = nullptr;
        constexpr DWORD kFlags = GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT;
        if (!::GetModuleHandleExW(kFlags, reinterpret_cast<LPCWSTR>(addr), &modA) ||
            !::GetModuleHandleExW(kFlags, reinterpret_cast<LPCWSTR>(refAddr), &modB)) {
            return false;
        }
        return modA != nullptr && modA == modB;
#else
        Dl_info infoA{};
        Dl_info infoB{};
        if (::dladdr(reinterpret_cast<const void*>(addr), &infoA) == 0 ||
            ::dladdr(reinterpret_cast<const void*>(refAddr), &infoB) == 0) {
            return false;
        }
        return infoA.dli_fbase != nullptr && infoA.dli_fbase == infoB.dli_fbase;
#endif
    }

    struct RuntimeTarget {
        std::uintptr_t slotAddr{0};
        std::uintptr_t fnAddr{0};

        bool operator==(const RuntimeTarget&) const = default;
    };

    struct CapstoneGuard {
        csh  handle{0};
        bool ok{false};

        CapstoneGuard() noexcept {
#if defined(CloverNT_ARCH_X64) || defined(__x86_64__) || defined(_M_X64)
            ok = cs_open(CS_ARCH_X86, CS_MODE_64, &handle) == CS_ERR_OK;
#elif defined(CloverNT_ARCH_ARM64) || defined(__aarch64__) || defined(_M_ARM64)
            ok = cs_open(CS_ARCH_AARCH64, CS_MODE_ARM, &handle) == CS_ERR_OK;
#endif
            if (ok) {
                cs_option(handle, CS_OPT_DETAIL, CS_OPT_ON);
            }
        }

        ~CapstoneGuard() noexcept {
            if (ok) {
                cs_close(&handle);
            }
        }
    };

    class ReadableRegionCache {
    public:
        ReadableRegionCache() noexcept {
#if defined(CloverNT_SYSTEM_LINUX)
            refreshLinuxMaps();
#endif
        }

        [[nodiscard]] auto readableBytesAt(const std::uintptr_t addr, const std::size_t maxBytes) noexcept
                -> std::size_t {
            if (addr < 0x10000ULL || maxBytes == 0) {
                return 0;
            }
            for (std::size_t i = 0; i < mCacheCount; ++i) {
                if (addr >= mCache[i].start && addr < mCache[i].end) {
                    return std::min<std::size_t>(maxBytes, mCache[i].end - addr);
                }
            }
#if defined(CloverNT_SYSTEM_WINDOWS)
            MEMORY_BASIC_INFORMATION mbi{};
            if (::VirtualQuery(reinterpret_cast<LPCVOID>(addr), &mbi, sizeof(mbi)) == 0 || mbi.State != MEM_COMMIT) {
                return 0;
            }
            constexpr DWORD kBad  = PAGE_NOACCESS | PAGE_GUARD;
            constexpr DWORD kRead = PAGE_READONLY | PAGE_READWRITE | PAGE_WRITECOPY | PAGE_EXECUTE_READ |
                                    PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY;
            if ((mbi.Protect & kBad) != 0 || (mbi.Protect & kRead) == 0) {
                return 0;
            }
            const auto rStart = reinterpret_cast<std::uintptr_t>(mbi.BaseAddress);
            const auto rEnd   = rStart + mbi.RegionSize;
            if (rEnd <= addr) {
                return 0;
            }
            insertCache(rStart, rEnd);
            return std::min<std::size_t>(maxBytes, rEnd - addr);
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
                return 0;
            }
            if (addr < regionAddr || (info.protection & VM_PROT_READ) == 0 || regionSize == 0) {
                return 0;
            }
            const auto rStart = static_cast<std::uintptr_t>(regionAddr);
            const auto rEnd   = static_cast<std::uintptr_t>(regionAddr + regionSize);
            if (rEnd <= addr) {
                return 0;
            }
            insertCache(rStart, rEnd);
            return std::min<std::size_t>(maxBytes, rEnd - addr);
#elif defined(CloverNT_SYSTEM_LINUX)
            auto lookup = [&]() noexcept -> std::size_t {
                auto it = std::ranges::upper_bound(mLinuxRanges, addr, {}, &Range::start);
                if (it == mLinuxRanges.begin()) {
                    return 0;
                }
                --it;
                if (addr >= it->start && addr < it->end) {
                    insertCache(it->start, it->end);
                    return std::min<std::size_t>(maxBytes, it->end - addr);
                }
                return 0;
            };
            if (const auto n = lookup(); n > 0) {
                return n;
            }
            refreshLinuxMaps();
            return lookup();
#else
            return maxBytes;
#endif
        }

        [[nodiscard]] bool readPtr(const std::uintptr_t addr, std::uintptr_t& out) noexcept {
            if (readableBytesAt(addr, sizeof(out)) < sizeof(out)) {
                return false;
            }
            std::memcpy(&out, reinterpret_cast<const void*>(addr), sizeof(out));
            return true;
        }

    private:
        struct Range {
            std::uintptr_t start{0};
            std::uintptr_t end{0};
        };

        void insertCache(const std::uintptr_t start, const std::uintptr_t end) noexcept {
            const std::size_t moveCount = mCacheCount < mCache.size() ? mCacheCount : mCache.size() - 1;
            if (moveCount > 0) {
                std::memmove(&mCache[1], mCache.data(), moveCount * sizeof(Range));
            }
            mCache[0] = Range{start, end};
            if (mCacheCount < mCache.size()) {
                ++mCacheCount;
            }
        }

        std::array<Range, 16> mCache{};
        std::size_t           mCacheCount{0};
#if defined(CloverNT_SYSTEM_LINUX)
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
                const auto s = parseHex(line.substr(0, dash));
                const auto e = parseHex(line.substr(dash + 1, space - dash - 1));
                if (e <= s) {
                    continue;
                }
                if (!mLinuxRanges.empty() && mLinuxRanges.back().end == s) {
                    mLinuxRanges.back().end = e;
                } else {
                    mLinuxRanges.push_back(Range{s, e});
                }
            }
        }
#endif
    };

#if defined(CloverNT_ARCH_ARM64) || defined(__aarch64__) || defined(_M_ARM64)
    [[nodiscard]] auto Arm64ShiftedImm(const cs_aarch64_op& op) noexcept -> std::ptrdiff_t {
        auto val = static_cast<std::ptrdiff_t>(op.imm);
        if (op.shift.type == AARCH64_SFT_LSL) {
            val <<= op.shift.value;
        }
        return val;
    }
#endif

    [[nodiscard]] auto
    ProbeRootRegisterBias(ReadableRegionCache& mem, const std::uintptr_t isoAddr, const V8AbiLayout& abi, const csh cs)
            -> std::optional<std::ptrdiff_t> {
        if (isoAddr == 0 || abi.interpreterTrampolineEntrypoint == 0) {
            return std::nullopt;
        }

        std::vector<std::uintptr_t> anchorValues;
        if (abi.jsDispatchTableValid && abi.jsDispatchTableBase != 0) {
            anchorValues.push_back(abi.jsDispatchTableBase);
        }
        if (abi.trustedPointerTableBase != nullptr) {
            anchorValues.push_back(reinterpret_cast<std::uintptr_t>(abi.trustedPointerTableBase));
        }
        if (abi.codePointerTableBase != 0) {
            anchorValues.push_back(abi.codePointerTableBase);
        }
        if (abi.undefinedValue != 0) {
            anchorValues.push_back(abi.undefinedValue);
        }
        if (abi.mainCageBase != 0) {
            anchorValues.push_back(abi.mainCageBase);
        }
        if (abi.trustedCageBase != 0 && abi.trustedCageBase != abi.mainCageBase) {
            anchorValues.push_back(abi.trustedCageBase);
        }
        if (anchorValues.empty()) {
            return std::nullopt;
        }

        std::vector<std::vector<std::ptrdiff_t>> anchorOffsets(anchorValues.size());
        for (std::ptrdiff_t off = 0; off < 16384; off += static_cast<std::ptrdiff_t>(sizeof(std::uintptr_t))) {
            std::uintptr_t val = 0;
            if (!mem.readPtr(isoAddr + static_cast<std::uintptr_t>(off), val)) {
                break;
            }
            for (std::size_t k = 0; k < anchorValues.size(); ++k) {
                if (val == anchorValues[k]) {
                    anchorOffsets[k].push_back(off);
                }
            }
        }

        const std::size_t disasmBytes = mem.readableBytesAt(abi.interpreterTrampolineEntrypoint, 1024);
        if (disasmBytes == 0) {
            return std::nullopt;
        }
        cs_insn*          insns = nullptr;
        const std::size_t count = cs_disasm(cs,
                                            reinterpret_cast<const std::uint8_t*>(abi.interpreterTrampolineEntrypoint),
                                            disasmBytes,
                                            abi.interpreterTrampolineEntrypoint,
                                            0,
                                            &insns);
        if (count == 0) {
            return std::nullopt;
        }

        std::vector<std::ptrdiff_t> rootDisps;

#if defined(CloverNT_ARCH_X64) || defined(__x86_64__) || defined(_M_X64)
        std::size_t int3Run = 0;
        for (std::size_t i = 0; i < count; ++i) {
            if (insns[i].id == X86_INS_INT3) {
                if (++int3Run >= 4) {
                    break;
                }
                continue;
            }
            int3Run = 0;
            if (insns[i].detail == nullptr) {
                continue;
            }
            const auto& x86 = insns[i].detail->x86;
            for (std::uint8_t j = 0; j < x86.op_count; ++j) {
                const auto& op = x86.operands[j];
                if (op.type == X86_OP_MEM && op.mem.base == X86_REG_R13 && op.mem.index == X86_REG_INVALID) {
                    rootDisps.push_back(static_cast<std::ptrdiff_t>(op.mem.disp));
                }
            }
        }
#elif defined(CloverNT_ARCH_ARM64) || defined(__aarch64__) || defined(_M_ARM64)
        auto regIdx = [](const aarch64_reg r) noexcept -> int {
            if (r >= AARCH64_REG_X0 && r <= AARCH64_REG_X28) {
                return static_cast<int>(r - AARCH64_REG_X0);
            }
            return -1;
        };
        std::array<bool, 32>           hasRootOff{};
        std::array<std::ptrdiff_t, 32> rootOff{};

        for (std::size_t i = 0; i < count; ++i) {
            if (insns[i].detail == nullptr) {
                continue;
            }
            const auto& a = insns[i].detail->aarch64;
            if ((insns[i].id == AARCH64_INS_ADD || insns[i].id == AARCH64_INS_SUB) && a.op_count >= 3 &&
                a.operands[0].type == AARCH64_OP_REG && a.operands[1].type == AARCH64_OP_REG &&
                a.operands[2].type == AARCH64_OP_IMM) {
                const int dst = regIdx(a.operands[0].reg);
                const int src = regIdx(a.operands[1].reg);
                if (dst >= 0) {
                    const auto imm = Arm64ShiftedImm(a.operands[2]) * (insns[i].id == AARCH64_INS_SUB ? -1 : 1);
                    if (a.operands[1].reg == AARCH64_REG_X26) {
                        hasRootOff[dst] = true;
                        rootOff[dst]    = imm;
                    } else if (src >= 0 && hasRootOff[src]) {
                        hasRootOff[dst] = true;
                        rootOff[dst]    = rootOff[src] + imm;
                    } else {
                        hasRootOff[dst] = false;
                    }
                }
            } else if ((insns[i].id == AARCH64_INS_LDR || insns[i].id == AARCH64_INS_LDUR) && a.op_count >= 2 &&
                       a.operands[0].type == AARCH64_OP_REG && a.operands[1].type == AARCH64_OP_MEM) {
                const int dst = regIdx(a.operands[0].reg);
                const int b   = regIdx(a.operands[1].mem.base);
                if (a.operands[1].mem.base == AARCH64_REG_X26) {
                    rootDisps.push_back(static_cast<std::ptrdiff_t>(a.operands[1].mem.disp));
                } else if (b >= 0 && hasRootOff[b]) {
                    rootDisps.push_back(rootOff[b] + static_cast<std::ptrdiff_t>(a.operands[1].mem.disp));
                }
                if (dst >= 0) {
                    hasRootOff[dst] = false;
                }
            } else if (insns[i].id == AARCH64_INS_LDP && a.op_count >= 3 && a.operands[2].type == AARCH64_OP_MEM) {
                const int b = regIdx(a.operands[2].mem.base);
                if (a.operands[2].mem.base == AARCH64_REG_X26) {
                    const auto d = static_cast<std::ptrdiff_t>(a.operands[2].mem.disp);
                    rootDisps.push_back(d);
                    rootDisps.push_back(d + 8);
                } else if (b >= 0 && hasRootOff[b]) {
                    const auto d = rootOff[b] + static_cast<std::ptrdiff_t>(a.operands[2].mem.disp);
                    rootDisps.push_back(d);
                    rootDisps.push_back(d + 8);
                }
                if (a.operands[0].type == AARCH64_OP_REG) {
                    if (const int dst0 = regIdx(a.operands[0].reg); dst0 >= 0) {
                        hasRootOff[dst0] = false;
                    }
                }
                if (a.operands[1].type == AARCH64_OP_REG) {
                    if (const int dst1 = regIdx(a.operands[1].reg); dst1 >= 0) {
                        hasRootOff[dst1] = false;
                    }
                }
            } else if (a.op_count >= 1 && a.operands[0].type == AARCH64_OP_REG) {
                if (const int dst = regIdx(a.operands[0].reg); dst >= 0) {
                    hasRootOff[dst] = false;
                }
            }
        }
#endif
        cs_free(insns, count);

        std::unordered_map<std::ptrdiff_t, std::uint32_t> biasMask;
        for (std::size_t k = 0; k < anchorOffsets.size(); ++k) {
            for (const auto disp: rootDisps) {
                for (const auto aOff: anchorOffsets[k]) {
                    const auto bias = aOff - disp;
                    if ((bias & 7) != 0 || bias < 0 || bias > 4096) {
                        continue;
                    }
                    biasMask[bias] |= (1u << k);
                }
            }
        }

        std::optional<std::ptrdiff_t> bestBias;
        int                           bestVotes = 0;
        for (const auto& [bias, mask]: biasMask) {
            if (const int votes = std::popcount(mask);
                votes > bestVotes || (votes == bestVotes && (!bestBias || bias < *bestBias))) {
                bestVotes = votes;
                bestBias  = bias;
            }
        }
        return bestBias;
    }

    [[nodiscard]] auto CollectRuntimeTargets(ReadableRegionCache& mem,
                                             const std::uintptr_t builtinStart,
                                             const std::uintptr_t isoAddr,
                                             const std::ptrdiff_t rootBias,
                                             const std::uintptr_t refModAddr,
                                             const csh            cs,
                                             const bool           allowOneHop,
                                             const bool alwaysFollowHops = false) -> std::vector<RuntimeTarget> {
        std::vector<RuntimeTarget> out;
        if (builtinStart == 0) {
            return out;
        }
        auto addUnique = [&](const RuntimeTarget t) {
            if (t.fnAddr == 0 || !IsSameModule(t.fnAddr, refModAddr) || !IsExecutableAddress(t.fnAddr)) {
                return;
            }
            if (std::ranges::find(out, t) == out.end()) {
                out.push_back(t);
            }
        };

        const std::size_t disasmBytes = mem.readableBytesAt(builtinStart, 2048);
        if (disasmBytes == 0) {
            return out;
        }
        const auto        rootAddr = static_cast<std::uintptr_t>(static_cast<std::intptr_t>(isoAddr) + rootBias);
        cs_insn*          insns    = nullptr;
        const std::size_t count    = cs_disasm(
                cs, reinterpret_cast<const std::uint8_t*>(builtinStart), disasmBytes, builtinStart, 0, &insns);
        if (count == 0) {
            return out;
        }

        std::vector<std::uintptr_t> hopTargets;

#if defined(CloverNT_ARCH_X64) || defined(__x86_64__) || defined(_M_X64)
        auto hasNearbyControlTransfer = [&](const std::size_t fromIdx) noexcept -> bool {
            const std::size_t limit = std::min<std::size_t>(count, fromIdx + 12);
            for (std::size_t k = fromIdx + 1; k < limit; ++k) {
                const auto id = insns[k].id;
                if (id == X86_INS_CALL || id == X86_INS_JMP) {
                    return true;
                }
                if (id == X86_INS_INT3) {
                    break;
                }
            }
            return false;
        };

        std::size_t int3Run = 0;
        for (std::size_t i = 0; i < count; ++i) {
            if (insns[i].id == X86_INS_INT3) {
                if (++int3Run >= 4) {
                    break;
                }
                continue;
            }
            int3Run = 0;
            if (insns[i].detail == nullptr) {
                continue;
            }
            if (const auto& x86 = insns[i].detail->x86; insns[i].id == X86_INS_MOV && x86.op_count == 2 &&
                                                        x86.operands[0].type == X86_OP_REG &&
                                                        x86.operands[0].reg == X86_REG_RBX) {
                if (!hasNearbyControlTransfer(i)) {
                    continue;
                }
                if (x86.operands[1].type == X86_OP_MEM && x86.operands[1].mem.base == X86_REG_R13 &&
                    x86.operands[1].mem.index == X86_REG_INVALID) {
                    const auto slot = static_cast<std::uintptr_t>(static_cast<std::intptr_t>(rootAddr) +
                                                                  static_cast<std::intptr_t>(x86.operands[1].mem.disp));
                    if (std::uintptr_t fn = 0; mem.readPtr(slot, fn)) {
                        addUnique(RuntimeTarget{slot, fn});
                    }
                } else if (x86.operands[1].type == X86_OP_IMM) {
                    addUnique(RuntimeTarget{0, static_cast<std::uintptr_t>(x86.operands[1].imm)});
                }
            } else if (insns[i].id == X86_INS_MOVABS && x86.op_count == 2 && x86.operands[0].type == X86_OP_REG &&
                       x86.operands[0].reg == X86_REG_RBX && x86.operands[1].type == X86_OP_IMM) {
                if (hasNearbyControlTransfer(i)) {
                    addUnique(RuntimeTarget{0, static_cast<std::uintptr_t>(x86.operands[1].imm)});
                }
            } else if (insns[i].id == X86_INS_LEA && x86.op_count == 2 && x86.operands[0].type == X86_OP_REG &&
                       x86.operands[0].reg == X86_REG_RBX && x86.operands[1].type == X86_OP_MEM &&
                       x86.operands[1].mem.base == X86_REG_RIP) {
                if (hasNearbyControlTransfer(i)) {
                    const auto fn = static_cast<std::uintptr_t>(
                            static_cast<std::int64_t>(insns[i].address + insns[i].size) + x86.operands[1].mem.disp);
                    addUnique(RuntimeTarget{.slotAddr = 0, .fnAddr = fn});
                }
            } else if (allowOneHop &&
                       (insns[i].id == X86_INS_JMP || (alwaysFollowHops && insns[i].id == X86_INS_CALL)) &&
                       x86.op_count == 1) {
                if (x86.operands[0].type == X86_OP_IMM) {
                    if (const auto tgt = static_cast<std::uintptr_t>(x86.operands[0].imm);
                        (tgt != builtinStart && (alwaysFollowHops || tgt < builtinStart || tgt >= builtinStart + 768) &&
                         IsSameModule(tgt, refModAddr) && IsExecutableAddress(tgt)) &&
                        (std::ranges::find(hopTargets, tgt) == hopTargets.end())) {
                        hopTargets.push_back(tgt);
                    }

                } else if (x86.operands[0].type == X86_OP_MEM && x86.operands[0].mem.base == X86_REG_R13 &&
                           x86.operands[0].mem.index == X86_REG_INVALID) {
                    const auto slot = static_cast<std::uintptr_t>(static_cast<std::intptr_t>(rootAddr) +
                                                                  static_cast<std::intptr_t>(x86.operands[0].mem.disp));
                    if (std::uintptr_t tgt = 0; (mem.readPtr(slot, tgt) && tgt != builtinStart &&
                                                 IsSameModule(tgt, refModAddr) && IsExecutableAddress(tgt)) &&
                                                (std::ranges::find(hopTargets, tgt) == hopTargets.end())) {
                        hopTargets.push_back(tgt);
                    }
                }
            }
        }
#elif defined(CloverNT_ARCH_ARM64) || defined(__aarch64__) || defined(_M_ARM64)
        auto regIdx = [](const aarch64_reg r) noexcept -> int {
            if (r >= AARCH64_REG_X0 && r <= AARCH64_REG_X28) {
                return static_cast<int>(r - AARCH64_REG_X0);
            }
            return -1;
        };
        std::array<bool, 32>           hasRootOff{};
        std::array<std::ptrdiff_t, 32> rootOff{};
        std::array<bool, 32>           hasAdrp{};
        std::array<std::uintptr_t, 32> adrpVal{};

        for (std::size_t i = 0; i < count; ++i) {
            if (insns[i].detail == nullptr) {
                continue;
            }
            const auto& a = insns[i].detail->aarch64;
            if (insns[i].id == AARCH64_INS_ADRP && a.op_count >= 2 && a.operands[0].type == AARCH64_OP_REG &&
                a.operands[1].type == AARCH64_OP_IMM) {
                if (const int dst = regIdx(a.operands[0].reg); dst >= 0) {
                    hasAdrp[dst]    = true;
                    adrpVal[dst]    = static_cast<std::uintptr_t>(a.operands[1].imm);
                    hasRootOff[dst] = false;
                }
            } else if ((insns[i].id == AARCH64_INS_ADD || insns[i].id == AARCH64_INS_SUB) && a.op_count >= 3 &&
                       a.operands[0].type == AARCH64_OP_REG && a.operands[1].type == AARCH64_OP_REG &&
                       a.operands[2].type == AARCH64_OP_IMM) {
                const int  dst = regIdx(a.operands[0].reg);
                const int  src = regIdx(a.operands[1].reg);
                const auto imm = Arm64ShiftedImm(a.operands[2]) * (insns[i].id == AARCH64_INS_SUB ? -1 : 1);
                if (a.operands[0].reg == AARCH64_REG_X1 && src >= 0 && hasAdrp[src]) {
                    addUnique(RuntimeTarget{
                            0, static_cast<std::uintptr_t>(static_cast<std::intptr_t>(adrpVal[src]) + imm)});
                }
                if (dst >= 0) {
                    if (a.operands[1].reg == AARCH64_REG_X26) {
                        hasRootOff[dst] = true;
                        rootOff[dst]    = imm;
                        hasAdrp[dst]    = false;
                    } else if (src >= 0 && hasRootOff[src]) {
                        hasRootOff[dst] = true;
                        rootOff[dst]    = rootOff[src] + imm;
                        hasAdrp[dst]    = false;
                    } else {
                        hasRootOff[dst] = false;
                        hasAdrp[dst]    = false;
                    }
                }
            } else if (insns[i].id == AARCH64_INS_LDR && a.op_count >= 2 && a.operands[0].type == AARCH64_OP_REG) {
                const int dst = regIdx(a.operands[0].reg);
                if (a.operands[0].reg == AARCH64_REG_X1) {
                    if (a.operands[1].type == AARCH64_OP_MEM) {
                        const int b = regIdx(a.operands[1].mem.base);
                        if (a.operands[1].mem.base == AARCH64_REG_X26) {
                            const auto     slot = static_cast<std::uintptr_t>(static_cast<std::intptr_t>(rootAddr) +
                                                                              a.operands[1].mem.disp);
                            std::uintptr_t fn   = 0;
                            if (mem.readPtr(slot, fn)) {
                                addUnique(RuntimeTarget{slot, fn});
                            }
                        } else if (b >= 0 && hasRootOff[b]) {
                            const auto     slot = static_cast<std::uintptr_t>(static_cast<std::intptr_t>(rootAddr) +
                                                                              rootOff[b] + a.operands[1].mem.disp);
                            std::uintptr_t fn   = 0;
                            if (mem.readPtr(slot, fn)) {
                                addUnique(RuntimeTarget{slot, fn});
                            }
                        } else if (b >= 0 && hasAdrp[b]) {
                            const auto     got = static_cast<std::uintptr_t>(static_cast<std::intptr_t>(adrpVal[b]) +
                                                                             a.operands[1].mem.disp);
                            std::uintptr_t fn  = 0;
                            if (mem.readPtr(got, fn)) {
                                addUnique(RuntimeTarget{0, fn});
                            }
                        }
                    } else if (a.operands[1].type == AARCH64_OP_IMM) {
                        std::uintptr_t fn = 0;
                        if (mem.readPtr(static_cast<std::uintptr_t>(a.operands[1].imm), fn)) {
                            addUnique(RuntimeTarget{0, fn});
                        }
                    }
                }
                if (dst >= 0) {
                    hasRootOff[dst] = false;
                    hasAdrp[dst]    = false;
                }
            } else if (allowOneHop &&
                       ((insns[i].id == AARCH64_INS_B && (a.cc == AArch64CC_Invalid || a.cc == AArch64CC_AL)) ||
                        (alwaysFollowHops && insns[i].id == AARCH64_INS_BL)) &&
                       a.op_count >= 1 && a.operands[0].type == AARCH64_OP_IMM) {
                const auto tgt = static_cast<std::uintptr_t>(a.operands[0].imm);
                if (tgt != builtinStart && (alwaysFollowHops || tgt < builtinStart || tgt >= builtinStart + 768) &&
                    IsSameModule(tgt, refModAddr) && IsExecutableAddress(tgt)) {
                    if (std::ranges::find(hopTargets, tgt) == hopTargets.end()) {
                        hopTargets.push_back(tgt);
                    }
                }
            } else if (a.op_count >= 1 && a.operands[0].type == AARCH64_OP_REG) {
                if (const int dst = regIdx(a.operands[0].reg); dst >= 0) {
                    hasRootOff[dst] = false;
                    hasAdrp[dst]    = false;
                }
            }
        }
#endif
        cs_free(insns, count);

        if ((out.empty() || alwaysFollowHops) && allowOneHop) {
            std::size_t hops = 0;
            for (const auto tgt: hopTargets) {
                if (++hops > 32) {
                    break;
                }
                for (const auto& t: CollectRuntimeTargets(mem, tgt, isoAddr, rootBias, refModAddr, cs, false, false)) {
                    addUnique(t);
                }
            }
        }
        return out;
    }

    [[nodiscard]] auto ProbeInterpreterDispatchTable(ReadableRegionCache& mem,
                                                     const std::uintptr_t trampolineStart,
                                                     const std::uintptr_t isoAddr,
                                                     const std::ptrdiff_t rootBias,
                                                     const std::uintptr_t refModAddr,
                                                     const csh            cs) -> std::uintptr_t {
        const std::size_t disasmBytes = mem.readableBytesAt(trampolineStart, 512);
        if (disasmBytes == 0) {
            return 0;
        }
        const auto        rootAddr = static_cast<std::uintptr_t>(static_cast<std::intptr_t>(isoAddr) + rootBias);
        cs_insn*          insns    = nullptr;
        const std::size_t count    = cs_disasm(
                cs, reinterpret_cast<const std::uint8_t*>(trampolineStart), disasmBytes, trampolineStart, 0, &insns);
        if (count == 0) {
            return 0;
        }

        auto looksLikeDispatchTable = [&](const std::uintptr_t addr) noexcept -> bool {
            for (std::size_t k = 0; k < 64; ++k) {
                if (std::uintptr_t entry = 0;
                    !mem.readPtr(addr + k * sizeof(std::uintptr_t), entry) || !IsSameModule(entry, refModAddr)) {
                    return false;
                }
            }
            return true;
        };

        std::uintptr_t found = 0;
#if defined(CloverNT_ARCH_X64) || defined(__x86_64__) || defined(_M_X64)
        std::size_t int3Run = 0;
        for (std::size_t i = 0; i < count && found == 0; ++i) {
            if (insns[i].id == X86_INS_INT3) {
                if (++int3Run >= 4) {
                    break;
                }
                continue;
            }
            int3Run = 0;
            if (insns[i].detail == nullptr) {
                continue;
            }
            const auto& x86 = insns[i].detail->x86;
            if ((insns[i].id == X86_INS_LEA || insns[i].id == X86_INS_MOV) && x86.op_count == 2 &&
                x86.operands[1].type == X86_OP_MEM && x86.operands[1].mem.base == X86_REG_R13 &&
                x86.operands[1].mem.index == X86_REG_INVALID) {
                const auto slot = static_cast<std::uintptr_t>(static_cast<std::intptr_t>(rootAddr) +
                                                              static_cast<std::intptr_t>(x86.operands[1].mem.disp));
                if (insns[i].id == X86_INS_LEA) {
                    if (looksLikeDispatchTable(slot)) {
                        found = slot;
                    }
                } else {
                    if (std::uintptr_t ptr = 0; mem.readPtr(slot, ptr) && looksLikeDispatchTable(ptr)) {
                        found = ptr;
                    }
                }
            }
        }
#elif defined(CloverNT_ARCH_ARM64) || defined(__aarch64__) || defined(_M_ARM64)
        auto regIdx = [](const aarch64_reg r) noexcept -> int {
            if (r >= AARCH64_REG_X0 && r <= AARCH64_REG_X28) {
                return static_cast<int>(r - AARCH64_REG_X0);
            }
            return -1;
        };
        std::array<bool, 32>           hasRootOff{};
        std::array<std::ptrdiff_t, 32> rootOff{};

        for (std::size_t i = 0; i < count && found == 0; ++i) {
            if (insns[i].detail == nullptr) {
                continue;
            }
            const auto& a = insns[i].detail->aarch64;
            if ((insns[i].id == AARCH64_INS_ADD || insns[i].id == AARCH64_INS_SUB) && a.op_count >= 3 &&
                a.operands[0].type == AARCH64_OP_REG && a.operands[1].type == AARCH64_OP_REG &&
                a.operands[2].type == AARCH64_OP_IMM) {
                const int  dst = regIdx(a.operands[0].reg);
                const int  src = regIdx(a.operands[1].reg);
                const auto imm = Arm64ShiftedImm(a.operands[2]) * (insns[i].id == AARCH64_INS_SUB ? -1 : 1);
                if (a.operands[1].reg == AARCH64_REG_X26) {
                    const auto cand = static_cast<std::uintptr_t>(static_cast<std::intptr_t>(rootAddr) + imm);
                    if (looksLikeDispatchTable(cand)) {
                        found = cand;
                    } else if (dst >= 0) {
                        hasRootOff[dst] = true;
                        rootOff[dst]    = imm;
                    }
                } else if (src >= 0 && hasRootOff[src]) {
                    const auto total = rootOff[src] + imm;
                    const auto cand  = static_cast<std::uintptr_t>(static_cast<std::intptr_t>(rootAddr) + total);
                    if (looksLikeDispatchTable(cand)) {
                        found = cand;
                    } else if (dst >= 0) {
                        hasRootOff[dst] = true;
                        rootOff[dst]    = total;
                    }
                } else if (dst >= 0) {
                    hasRootOff[dst] = false;
                }
            } else if (insns[i].id == AARCH64_INS_LDR && a.op_count >= 2 && a.operands[1].type == AARCH64_OP_MEM) {
                const int dst = a.operands[0].type == AARCH64_OP_REG ? regIdx(a.operands[0].reg) : -1;
                const int b   = regIdx(a.operands[1].mem.base);
                if (a.operands[1].mem.base == AARCH64_REG_X26) {
                    const auto slot =
                            static_cast<std::uintptr_t>(static_cast<std::intptr_t>(rootAddr) + a.operands[1].mem.disp);
                    std::uintptr_t ptr = 0;
                    if (mem.readPtr(slot, ptr) && looksLikeDispatchTable(ptr)) {
                        found = ptr;
                    }
                } else if (b >= 0 && hasRootOff[b]) {
                    const auto slot    = static_cast<std::uintptr_t>(static_cast<std::intptr_t>(rootAddr) + rootOff[b] +
                                                                     a.operands[1].mem.disp);
                    std::uintptr_t ptr = 0;
                    if (mem.readPtr(slot, ptr) && looksLikeDispatchTable(ptr)) {
                        found = ptr;
                    }
                }
                if (dst >= 0) {
                    hasRootOff[dst] = false;
                }
            } else if (a.op_count >= 1 && a.operands[0].type == AARCH64_OP_REG) {
                if (const int dst = regIdx(a.operands[0].reg); dst >= 0) {
                    hasRootOff[dst] = false;
                }
            }
        }
#endif
        cs_free(insns, count);
        return found;
    }

    std::atomic<V8RuntimeFnPtr> sProbeOrig{nullptr};
    thread_local bool           tProbeActive   = false;
    thread_local std::uint32_t  tProbeHitCount = 0;
    thread_local Addr           tProbeLastArg0 = 0;
    thread_local Addr           tProbeLastRet  = 0;

    auto ProbeSlotStub(const int argc, Addr* argv, v8::internal::Isolate* iso) -> Addr {
        const auto orig = sProbeOrig.load(std::memory_order_acquire);
        if (orig == nullptr) {
            return 0;
        }
        if (tProbeActive) {
            ++tProbeHitCount;
            if (argc >= 1 && argv != nullptr) {
                tProbeLastArg0 = argv[0];
            }
        }
        const Addr ret = orig(argc, argv, iso);
        if (tProbeActive) {
            tProbeLastRet = ret;
        }
        return ret;
    }

    auto ProbeInlineDetour(const Mortis::OriginalFunction<V8RuntimeFnSig>& orig,
                           const int                                       argc,
                           Addr*                                           argv,
                           v8::internal::Isolate*                          iso) -> Addr {
        if (tProbeActive) {
            ++tProbeHitCount;
            if (argc >= 1 && argv != nullptr) {
                tProbeLastArg0 = argv[0];
            }
        }
        const Addr ret = orig(argc, argv, iso);
        if (tProbeActive) {
            tProbeLastRet = ret;
        }
        return ret;
    }

    template <class TriggerFn>
    [[nodiscard]] bool TestRuntimeCandidate(const RuntimeTarget& candidate, TriggerFn&& trigger) {
        tProbeHitCount = 0;
        tProbeLastArg0 = 0;
        tProbeLastRet  = 0;
        tProbeActive   = true;
        struct ActiveGuard {
            ~ActiveGuard() noexcept {
                tProbeActive = false;
            }
        } activeGuard;
        if (candidate.slotAddr != 0) {
            auto* slotPtr = reinterpret_cast<std::uintptr_t*>(candidate.slotAddr);
            sProbeOrig.store(reinterpret_cast<V8RuntimeFnPtr>(candidate.fnAddr), std::memory_order_release);
            std::atomic_ref(*slotPtr).store(reinterpret_cast<std::uintptr_t>(&ProbeSlotStub),
                                            std::memory_order_release);
            trigger();
            std::atomic_ref(*slotPtr).store(candidate.fnAddr, std::memory_order_release);
            return tProbeHitCount > 0;
        }
        {
            auto h = Mortis::InlineHook::Create<V8RuntimeFnSig>(candidate.fnAddr, &ProbeInlineDetour);
            if (!h) {
                return false;
            }
            trigger();
        }
        return tProbeHitCount > 0;
    }

    struct IsolateInterceptState {
        v8::Isolate*                                 isolate{nullptr};
        const V8AbiLayout*                           abi{nullptr};
        V8Deoptimizer*                               deoptimizer{nullptr};
        V8RuntimeIntercept::LazyScriptFilterCallback shouldInspectScript;
        V8RuntimeIntercept::LazyCompiledCallback     onLazyCompiled;

        RuntimeTarget compileLazyTarget{};
        RuntimeTarget installBaselineTarget{};
        RuntimeTarget jumpLoopTarget{};
        RuntimeTarget stackGuardTarget{};
        RuntimeTarget stackGuardGapTarget{};

        V8RuntimeFnPtr origCompileLazy{nullptr};
        V8RuntimeFnPtr origInstallBaseline{nullptr};
        V8RuntimeFnPtr origJumpLoop{nullptr};
        V8RuntimeFnPtr origStackGuard{nullptr};
        V8RuntimeFnPtr origStackGuardGap{nullptr};

        Addr compileLazyReturnValue{0};
        Addr installBaselineReturnValue{0};

        std::atomic<bool> active{false};
    };

    struct SharedInlineHook {
        std::optional<Mortis::InlineHookHandle<V8RuntimeFnSig>> handle;
        std::size_t                                             refCount{0};
    };

    struct InterceptHub {
        std::mutex                                                               isolatesMutex;
        std::unordered_map<v8::Isolate*, std::shared_ptr<IsolateInterceptState>> isolates;
        std::mutex                                                               inlineHooksMutex;
        std::unordered_map<std::uintptr_t, SharedInlineHook>                     inlineHooks;
        std::atomic<V8RuntimeFnPtr>                                              fallbackCompileLazy{nullptr};
        std::atomic<V8RuntimeFnPtr>                                              fallbackInstallBaseline{nullptr};
        std::atomic<V8RuntimeFnPtr>                                              fallbackJumpLoop{nullptr};
        std::atomic<V8RuntimeFnPtr>                                              fallbackStackGuard{nullptr};
        std::atomic<V8RuntimeFnPtr>                                              fallbackStackGuardGap{nullptr};
    };

    auto Hub() -> InterceptHub& {
        static auto* hub = new InterceptHub();
        return *hub;
    }

    struct ThreadInterceptCache {
        v8::Isolate*                         isolate{nullptr};
        std::weak_ptr<IsolateInterceptState> state;
    };
    thread_local ThreadInterceptCache tCache{};
    thread_local bool                 tSuppressLazyCallback = false;

    [[nodiscard]] auto LookupState(v8::Isolate* isolate) noexcept -> std::shared_ptr<IsolateInterceptState> {
        if (isolate == nullptr) {
            return nullptr;
        }
        if (tCache.isolate == isolate) {
            if (auto locked = tCache.state.lock()) {
                return locked;
            }
        }
        auto&           hub = Hub();
        std::lock_guard lock(hub.isolatesMutex);
        if (const auto it = hub.isolates.find(isolate); it != hub.isolates.end()) {
            tCache.isolate = isolate;
            tCache.state   = it->second;
            return it->second;
        }
        return nullptr;
    }

    template <class OrigFn>
    auto HandleCompileLazy(const std::shared_ptr<IsolateInterceptState>& state,
                           OrigFn&&                                      orig,
                           const int                                     argc,
                           Addr*                                         argv,
                           v8::internal::Isolate*                        internalIso) -> Addr {
        if (!state || !state->active.load(std::memory_order_acquire) || state->abi == nullptr || argc < 1 ||
            argv == nullptr) {
            return orig(argc, argv, internalIso);
        }

        const auto& abi           = *state->abi;
        bool        wasUncompiled = false;
        if (const Addr fnPre = argv[0]; V8AbiLayout::isHeapObject(fnPre)) {
            if (const Addr sfiPre = abi.readJsFunctionSfi(fnPre); V8AbiLayout::isHeapObject(sfiPre)) {
                if (state->deoptimizer != nullptr && state->deoptimizer->hasPinnedFunctions()) {
                    (void) state->deoptimizer->verifyOrRestorePinnedSfi(sfiPre);
                }
                wasUncompiled = abi.readSfiBytecodeArrayFast(sfiPre) == 0;
            }
        }

        const Addr ret = orig(argc, argv, internalIso);

        if (!wasUncompiled || tSuppressLazyCallback || !state->onLazyCompiled || !V8AbiLayout::isHeapObject(ret)) {
            return ret;
        }

        const Addr fnAddr = argv[0];
        if (!V8AbiLayout::isHeapObject(fnAddr)) {
            return ret;
        }
        const Addr sfiAddr = abi.readJsFunctionSfi(fnAddr);
        if (!V8AbiLayout::isHeapObject(sfiAddr) || abi.readSfiBytecodeArrayFast(sfiAddr) == 0) {
            return ret;
        }

        if (state->shouldInspectScript) {
            const Addr         scriptAddr = abi.readSfiScript(sfiAddr);
            const std::int32_t scriptId   = abi.readScriptIdFast(scriptAddr);
            if (!state->shouldInspectScript(scriptId)) {
                return ret;
            }
        }

        tSuppressLazyCallback = true;
        struct Guard {
            ~Guard() noexcept {
                tSuppressLazyCallback = false;
            }
        } guard;

        if (state->onLazyCompiled(state->isolate, fnAddr, sfiAddr)) {
            if (state->deoptimizer != nullptr && V8AbiLayout::isHeapObject(argv[0])) {
                state->deoptimizer->resetSingleClosure(argv[0], false);
            }
            if (state->compileLazyReturnValue != 0) {
                return state->compileLazyReturnValue;
            }
        }
        return ret;
    }

    template <class OrigFn>
    auto HandleInstallBaseline(const std::shared_ptr<IsolateInterceptState>& state,
                               OrigFn&&                                      orig,
                               const int                                     argc,
                               Addr*                                         argv,
                               v8::internal::Isolate*                        internalIso) -> Addr {
        if (state && state->active.load(std::memory_order_acquire) && state->abi != nullptr &&
            state->deoptimizer != nullptr && state->deoptimizer->hasPinnedFunctions() && argc >= 1 && argv != nullptr) {
            if (const Addr fnAddr = argv[0]; V8AbiLayout::isHeapObject(fnAddr)) {
                if (const Addr sfiAddr = state->abi->readJsFunctionSfi(fnAddr);
                    V8AbiLayout::isHeapObject(sfiAddr) && state->deoptimizer->verifyOrRestorePinnedSfi(sfiAddr)) {
                    state->deoptimizer->resetSingleClosure(fnAddr, false);
                    if (state->installBaselineReturnValue != 0) {
                        return state->installBaselineReturnValue;
                    }
                }
            }
        }
        const Addr ret = orig(argc, argv, internalIso);
        if (state && state->active.load(std::memory_order_acquire) && state->deoptimizer != nullptr &&
            state->deoptimizer->hasStaleOptimizedWatch()) {
            state->deoptimizer->evictStaleOptimizedCode();
        }
        return ret;
    }

    template <class OrigFn>
    auto HandleJumpLoopInterrupt(const std::shared_ptr<IsolateInterceptState>& state,
                                 OrigFn&&                                      orig,
                                 const int                                     argc,
                                 Addr*                                         argv,
                                 v8::internal::Isolate*                        internalIso) -> Addr {
        const Addr ret = orig(argc, argv, internalIso);
        if (state && state->active.load(std::memory_order_acquire) && state->deoptimizer != nullptr) {
            bool restoredPinned = false;
            if (state->deoptimizer->hasPinnedFunctions()) {
                restoredPinned = state->deoptimizer->verifyOrRestoreAllPinned();
            }
            if (state->deoptimizer->hasStaleOptimizedWatch()) {
                state->deoptimizer->evictStaleOptimizedCode(restoredPinned);
            }
        }
        return ret;
    }

    template <class OrigFn>
    auto HandleStackGuard(const std::shared_ptr<IsolateInterceptState>& state,
                          OrigFn&&                                      orig,
                          const int                                     argc,
                          Addr*                                         argv,
                          v8::internal::Isolate*                        internalIso) -> Addr {
        const Addr ret = orig(argc, argv, internalIso);
        if (state && state->active.load(std::memory_order_acquire) && state->deoptimizer != nullptr) {
            bool restoredPinned = false;
            if (state->deoptimizer->hasPinnedFunctions()) {
                restoredPinned = state->deoptimizer->verifyOrRestoreAllPinned();
            }
            if (state->deoptimizer->hasStaleOptimizedWatch()) {
                state->deoptimizer->evictStaleOptimizedCode(restoredPinned);
            }
        }
        return ret;
    }

    auto SlotCompileLazy(const int argc, Addr* argv, v8::internal::Isolate* internalIso) -> Addr {
        const auto state = LookupState(reinterpret_cast<v8::Isolate*>(internalIso));
        if (!state || state->origCompileLazy == nullptr) {
            const auto orig = Hub().fallbackCompileLazy.load(std::memory_order_acquire);
            return orig != nullptr ? orig(argc, argv, internalIso) : 0;
        }
        return HandleCompileLazy(state, state->origCompileLazy, argc, argv, internalIso);
    }

    auto InlineCompileLazy(const Mortis::OriginalFunction<V8RuntimeFnSig>& orig,
                           const int                                       argc,
                           Addr*                                           argv,
                           v8::internal::Isolate*                          internalIso) -> Addr {
        const auto state = LookupState(reinterpret_cast<v8::Isolate*>(internalIso));
        if (!state) {
            return orig(argc, argv, internalIso);
        }
        return HandleCompileLazy(state, orig, argc, argv, internalIso);
    }

    auto SlotInstallBaseline(const int argc, Addr* argv, v8::internal::Isolate* internalIso) -> Addr {
        const auto state = LookupState(reinterpret_cast<v8::Isolate*>(internalIso));
        if (!state || state->origInstallBaseline == nullptr) {
            const auto orig = Hub().fallbackInstallBaseline.load(std::memory_order_acquire);
            return orig != nullptr ? orig(argc, argv, internalIso) : 0;
        }
        return HandleInstallBaseline(state, state->origInstallBaseline, argc, argv, internalIso);
    }

    auto InlineInstallBaseline(const Mortis::OriginalFunction<V8RuntimeFnSig>& orig,
                               const int                                       argc,
                               Addr*                                           argv,
                               v8::internal::Isolate*                          internalIso) -> Addr {
        const auto state = LookupState(reinterpret_cast<v8::Isolate*>(internalIso));
        if (!state) {
            return orig(argc, argv, internalIso);
        }
        return HandleInstallBaseline(state, orig, argc, argv, internalIso);
    }

    auto SlotJumpLoopInterrupt(const int argc, Addr* argv, v8::internal::Isolate* internalIso) -> Addr {
        const auto state = LookupState(reinterpret_cast<v8::Isolate*>(internalIso));
        if (!state || state->origJumpLoop == nullptr) {
            const auto orig = Hub().fallbackJumpLoop.load(std::memory_order_acquire);
            return orig != nullptr ? orig(argc, argv, internalIso) : 0;
        }
        return HandleJumpLoopInterrupt(state, state->origJumpLoop, argc, argv, internalIso);
    }

    auto InlineJumpLoopInterrupt(const Mortis::OriginalFunction<V8RuntimeFnSig>& orig,
                                 const int                                       argc,
                                 Addr*                                           argv,
                                 v8::internal::Isolate*                          internalIso) -> Addr {
        const auto state = LookupState(reinterpret_cast<v8::Isolate*>(internalIso));
        if (!state) {
            return orig(argc, argv, internalIso);
        }
        return HandleJumpLoopInterrupt(state, orig, argc, argv, internalIso);
    }

    auto SlotStackGuard(const int argc, Addr* argv, v8::internal::Isolate* internalIso) -> Addr {
        const auto state = LookupState(reinterpret_cast<v8::Isolate*>(internalIso));
        if (!state || state->origStackGuard == nullptr) {
            const auto orig = Hub().fallbackStackGuard.load(std::memory_order_acquire);
            return orig != nullptr ? orig(argc, argv, internalIso) : 0;
        }
        return HandleStackGuard(state, state->origStackGuard, argc, argv, internalIso);
    }

    auto InlineStackGuard(const Mortis::OriginalFunction<V8RuntimeFnSig>& orig,
                          const int                                       argc,
                          Addr*                                           argv,
                          v8::internal::Isolate*                          internalIso) -> Addr {
        const auto state = LookupState(reinterpret_cast<v8::Isolate*>(internalIso));
        if (!state) {
            return orig(argc, argv, internalIso);
        }
        return HandleStackGuard(state, orig, argc, argv, internalIso);
    }

    auto SlotStackGuardGap(const int argc, Addr* argv, v8::internal::Isolate* internalIso) -> Addr {
        const auto state = LookupState(reinterpret_cast<v8::Isolate*>(internalIso));
        if (!state || state->origStackGuardGap == nullptr) {
            const auto orig = Hub().fallbackStackGuardGap.load(std::memory_order_acquire);
            return orig != nullptr ? orig(argc, argv, internalIso) : 0;
        }
        return HandleStackGuard(state, state->origStackGuardGap, argc, argv, internalIso);
    }

    auto InlineStackGuardGap(const Mortis::OriginalFunction<V8RuntimeFnSig>& orig,
                             const int                                       argc,
                             Addr*                                           argv,
                             v8::internal::Isolate*                          internalIso) -> Addr {
        const auto state = LookupState(reinterpret_cast<v8::Isolate*>(internalIso));
        if (!state) {
            return orig(argc, argv, internalIso);
        }
        return HandleStackGuard(state, orig, argc, argv, internalIso);
    }

    template <class InlineDetourFn>
    [[nodiscard]] bool InstallRuntimeHook(const RuntimeTarget&         target,
                                          V8RuntimeFnPtr               slotDetour,
                                          std::atomic<V8RuntimeFnPtr>& fallbackOrig,
                                          InlineDetourFn               inlineDetour,
                                          V8RuntimeFnPtr&              outOrig) {
        if (target.fnAddr == 0) {
            return false;
        }
        if (target.slotAddr != 0) {
            outOrig = reinterpret_cast<V8RuntimeFnPtr>(target.fnAddr);
            fallbackOrig.store(outOrig, std::memory_order_release);
            auto* slotPtr = reinterpret_cast<std::uintptr_t*>(target.slotAddr);
            std::atomic_ref(*slotPtr).store(reinterpret_cast<std::uintptr_t>(slotDetour), std::memory_order_release);
            return true;
        }
        auto&           hub = Hub();
        std::lock_guard lock(hub.inlineHooksMutex);
        auto& [handle, refCount] = hub.inlineHooks[target.fnAddr];
        if (!handle.has_value()) {
            auto h = Mortis::InlineHook::Create<V8RuntimeFnSig>(static_cast<Mortis::Address>(target.fnAddr),
                                                                inlineDetour);
            if (!h) {
                return false;
            }
            handle.emplace(std::move(*h));
        }
        ++refCount;
        outOrig = handle->original();
        return true;
    }

    void UninstallRuntimeHook(const RuntimeTarget& target) noexcept {
        if (target.fnAddr == 0) {
            return;
        }
        if (target.slotAddr != 0) {
            auto* slotPtr = reinterpret_cast<std::uintptr_t*>(target.slotAddr);
            std::atomic_ref(*slotPtr).store(target.fnAddr, std::memory_order_release);
            return;
        }
        std::optional<Mortis::InlineHookHandle<V8RuntimeFnSig>> toDestroy;
        {
            auto&           hub = Hub();
            std::lock_guard lock(hub.inlineHooksMutex);
            if (const auto it = hub.inlineHooks.find(target.fnAddr); it != hub.inlineHooks.end()) {
                if (it->second.refCount > 0) {
                    --it->second.refCount;
                }
                if (it->second.refCount == 0) {
                    toDestroy = std::move(it->second.handle);
                    hub.inlineHooks.erase(it);
                }
            }
        }
        toDestroy.reset();
    }

} // namespace

struct V8RuntimeIntercept::Impl {
    std::shared_ptr<IsolateInterceptState> state;
    bool                                   compileLazyHooked{false};
    bool                                   installBaselineHooked{false};
    bool                                   jumpLoopHooked{false};
    bool                                   stackGuardHooked{false};
    bool                                   stackGuardGapHooked{false};
    std::atomic<std::uint64_t>             dummyNonce{1};

    [[nodiscard]] auto createVirginLazyDummy(v8::Isolate*                 isolate,
                                             const v8::Local<v8::Context> context,
                                             const std::uint16_t          arity) -> v8::Local<v8::Function> {
        std::string src = std::format("(function(){{ return function __cl_lz_{}__(",
                                      dummyNonce.fetch_add(1, std::memory_order_relaxed));
        for (std::uint16_t i = 0; i < arity; ++i) {
            if (i > 0) {
                src += ',';
            }
            src += 'p';
            src += std::to_string(i);
        }
        src += "){ return 0; }; })()";

        const ScriptCapture::SuppressScope suppress;
        v8::Local<v8::String>              jsSrc;
        if (!v8::String::NewFromUtf8(isolate, src.data(), v8::NewStringType::kNormal, static_cast<int>(src.size()))
                     .ToLocal(&jsSrc)) {
            return {};
        }
        v8::ScriptCompiler::Source compilerSrc(jsSrc);
        v8::Local<v8::Script>      script;
        if (!v8::ScriptCompiler::Compile(context, &compilerSrc, v8::ScriptCompiler::kNoCompileOptions)
                     .ToLocal(&script)) {
            return {};
        }
        v8::Local<v8::Value> val;
        if (!script->Run(context).ToLocal(&val) || !val->IsFunction()) {
            return {};
        }
        return val.As<v8::Function>();
    }
};

V8RuntimeIntercept::V8RuntimeIntercept() = default;
V8RuntimeIntercept::~V8RuntimeIntercept() {
    detach();
}

auto V8RuntimeIntercept::attach(v8::Isolate*                 isolate,
                                const v8::Local<v8::Context> context,
                                const V8AbiLayout*           abi,
                                V8Deoptimizer*               deoptimizer,
                                const IgnitionTable*         table,
                                LazyScriptFilterCallback     shouldInspectScript,
                                LazyCompiledCallback         onLazyCompiled) -> Expected<void> {
    if (isolate == nullptr || context.IsEmpty() || abi == nullptr || !abi->valid) {
        return Unexpected(MakeInterceptError("V8RuntimeIntercept::attach: invalid arguments"));
    }
    if (!mImpl) {
        mImpl = std::make_unique<Impl>();
    }
    if (mImpl->state && mImpl->state->active.load(std::memory_order_acquire)) {
        return {};
    }

    const CapstoneGuard cs;
    if (!cs.ok) {
        return Unexpected(MakeInterceptError("V8RuntimeIntercept::attach: Capstone init failed"));
    }

    ReadableRegionCache mem;
    const auto          isoAddr  = reinterpret_cast<std::uintptr_t>(isolate);
    const auto          rootBias = ProbeRootRegisterBias(mem, isoAddr, *abi, cs.handle);
    if (!rootBias) {
        return Unexpected(MakeInterceptError("V8RuntimeIntercept::attach: failed to calibrate root register bias"));
    }

    const ScriptCapture::SuppressScope suppressScripts;
    const v8::HandleScope              hs(isolate);
    const v8::Context::Scope           ctxScope(context);
    const v8::TryCatch                 tc(isolate);

    static std::atomic<std::uint64_t> sProbeNonce{1};
    RuntimeTarget                     compileLazyTarget{};
    Addr                              compileLazyRetVal = 0;
    if (abi->compileLazyEntrypoint != 0) {
        for (const auto& cand: CollectRuntimeTargets(mem,
                                                     abi->compileLazyEntrypoint,
                                                     isoAddr,
                                                     *rootBias,
                                                     abi->compileLazyEntrypoint,
                                                     cs.handle,
                                                     true)) {
            const auto uniqueSrc = std::format("(function(){{ return function __cl_pl_{}__(){{ return {}; }}; }})()",
                                               sProbeNonce.fetch_add(1, std::memory_order_relaxed),
                                               0x51a7);
            v8::Local<v8::String> probeSrc;
            if (!v8::String::NewFromUtf8(
                         isolate, uniqueSrc.data(), v8::NewStringType::kNormal, static_cast<int>(uniqueSrc.size()))
                         .ToLocal(&probeSrc)) {
                continue;
            }
            v8::ScriptCompiler::Source csSrc(probeSrc);
            v8::Local<v8::Script>      script;
            v8::Local<v8::Value>       fnVal;
            if (!v8::ScriptCompiler::Compile(context, &csSrc, v8::ScriptCompiler::kNoCompileOptions).ToLocal(&script) ||
                !script->Run(context).ToLocal(&fnVal) || !fnVal->IsFunction()) {
                continue;
            }
            const auto fn = fnVal.As<v8::Function>();
            if (abi->readSfiBytecodeArrayFast(abi->readJsFunctionSfi(V8AbiLayout::unwrapLocal(fn))) != 0) {
                continue;
            }
            const Addr preFn = V8AbiLayout::unwrapLocal(fn);
            if (TestRuntimeCandidate(cand, [&] { (void) fn->Call(context, v8::Undefined(isolate), 0, nullptr); }) &&
                (tProbeLastArg0 == preFn || tProbeLastArg0 == V8AbiLayout::unwrapLocal(fn))) {
                compileLazyTarget = cand;
                if (V8AbiLayout::isHeapObject(tProbeLastRet)) {
                    compileLazyRetVal = tProbeLastRet;
                }
                break;
            }
        }
    }

    RuntimeTarget           installBaselineTarget{};
    Addr                    installBaselineRetVal = 0;
    v8::Local<v8::Function> baselineProbeFn;
    if (abi->sfiTrustedFunctionDataIsIndirect || abi->instanceTypeCode != 0) {
        const auto candidates = CollectRuntimeTargets(mem,
                                                      abi->interpreterTrampolineEntrypoint,
                                                      isoAddr,
                                                      *rootBias,
                                                      abi->interpreterTrampolineEntrypoint,
                                                      cs.handle,
                                                      false);
        if (!candidates.empty()) {
            std::string body = "(function(){ function mk(){ return function __cl_sp__(x){ let s = x | 0; ";
            for (int k = 0; k < 240; ++k) {
                body += "s = (s + 1) | 0; ";
            }
            body += "return s; }; } return mk; })()";
            v8::Local<v8::String> spSrc;
            v8::Local<v8::Script> script;
            v8::Local<v8::Value>  mkVal;
            v8::Local<v8::Value>  c1Val;
            v8::Local<v8::Value>  c2Val;
            if (v8::String::NewFromUtf8(isolate, body.data(), v8::NewStringType::kNormal, static_cast<int>(body.size()))
                        .ToLocal(&spSrc)) {
                v8::ScriptCompiler::Source csSrc(spSrc);
                if (v8::ScriptCompiler::Compile(context, &csSrc, v8::ScriptCompiler::kNoCompileOptions)
                            .ToLocal(&script) &&
                    script->Run(context).ToLocal(&mkVal) && mkVal->IsFunction()) {
                    const auto mk = mkVal.As<v8::Function>();
                    if (mk->Call(context, v8::Undefined(isolate), 0, nullptr).ToLocal(&c1Val) && c1Val->IsFunction() &&
                        mk->Call(context, v8::Undefined(isolate), 0, nullptr).ToLocal(&c2Val) && c2Val->IsFunction()) {
                        const auto           c1  = c1Val.As<v8::Function>();
                        const auto           c2  = c2Val.As<v8::Function>();
                        v8::Local<v8::Value> arg = v8::Integer::New(isolate, 1);
                        (void) c2->Call(context, v8::Undefined(isolate), 1, &arg);

                        auto isBaseline = [&]() noexcept -> bool {
                            return abi->isSfiCompiledToBaselineOrJit(
                                    abi->readJsFunctionSfi(V8AbiLayout::unwrapLocal(c1)));
                        };
                        const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(50);
                        for (int attempt = 0; attempt < 250 && !isBaseline(); ++attempt) {
                            for (int k = 0; k < 64; ++k) {
                                (void) c1->Call(context, v8::Undefined(isolate), 1, &arg);
                            }
                            if (deoptimizer != nullptr) {
                                deoptimizer->drainPendingBaselineInstall(isolate, context);
                            }
                            if (isBaseline() || std::chrono::steady_clock::now() >= deadline) {
                                break;
                            }
                            std::this_thread::yield();
                        }

                        if (isBaseline()) {
                            baselineProbeFn = c1;
                            for (const auto& cand: candidates) {
                                (void) abi->resetFunctionDispatchToInterpreter(V8AbiLayout::unwrapLocal(c2));
                                if (const Addr preC2 = V8AbiLayout::unwrapLocal(c2);
                                    TestRuntimeCandidate(
                                            cand,
                                            [&]() { (void) c2->Call(context, v8::Undefined(isolate), 1, &arg); }) &&
                                    (tProbeLastArg0 == preC2 || tProbeLastArg0 == V8AbiLayout::unwrapLocal(c2))) {
                                    installBaselineTarget = cand;
                                    if (tProbeLastRet == abi->undefinedValue) {
                                        installBaselineRetVal = abi->undefinedValue;
                                    } else if (compileLazyRetVal != 0) {
                                        installBaselineRetVal = compileLazyRetVal;
                                    } else {
                                        installBaselineRetVal = abi->interpreterTrampolineCode;
                                    }
                                    break;
                                }
                            }
                        }
                    }
                }
            }
        }
    }

    RuntimeTarget jumpLoopTarget{};
    if (table != nullptr && table->isValid()) {
        if (const auto jumpLoopOp = table->opcodeByte(SemanticOpcode::JumpLoop); jumpLoopOp.has_value()) {
            const auto dispTable = ProbeInterpreterDispatchTable(mem,
                                                                 abi->interpreterTrampolineEntrypoint,
                                                                 isoAddr,
                                                                 *rootBias,
                                                                 abi->interpreterTrampolineEntrypoint,
                                                                 cs.handle);
            if (std::uintptr_t handlerAddr = 0;
                dispTable != 0 &&
                mem.readPtr(dispTable + static_cast<std::uintptr_t>(*jumpLoopOp) * sizeof(std::uintptr_t),
                            handlerAddr) &&
                IsSameModule(handlerAddr, abi->interpreterTrampolineEntrypoint)) {
                const auto candidates = CollectRuntimeTargets(
                        mem, handlerAddr, isoAddr, *rootBias, abi->interpreterTrampolineEntrypoint, cs.handle, false);
                if (!candidates.empty()) {
                    const auto jlSrc = v8::String::NewFromUtf8Literal(
                            isolate,
                            "(function __cl_jl__(){ let s = 0; for (let i = 0; i < 4000; ++i) s = (s + i) | 0; "
                            "return s; })");
                    v8::Local<v8::Script>      script;
                    v8::Local<v8::Value>       fnVal;
                    v8::ScriptCompiler::Source csSrc(jlSrc);
                    if (v8::ScriptCompiler::Compile(context, &csSrc, v8::ScriptCompiler::kEagerCompile)
                                .ToLocal(&script) &&
                        script->Run(context).ToLocal(&fnVal) && fnVal->IsFunction()) {
                        const auto fn = fnVal.As<v8::Function>();
                        for (const auto& cand: candidates) {
                            (void) abi->resetFunctionDispatchToInterpreter(V8AbiLayout::unwrapLocal(fn));
                            if (const Addr fc = abi->readJsFunctionFeedbackCell(V8AbiLayout::unwrapLocal(fn));
                                fc != 0) {
                                abi->clearFeedbackCellValue(fc);
                            }
                            if (TestRuntimeCandidate(cand, [&]() {
                                    (void) fn->Call(context, v8::Undefined(isolate), 0, nullptr);
                                })) {
                                jumpLoopTarget = cand;
                                break;
                            }
                        }
                    }
                }
            }
        }
    }

    RuntimeTarget stackGuardTarget{};
    RuntimeTarget stackGuardGapTarget{};
    {
        auto probeInterruptTarget = [&](const std::vector<RuntimeTarget>& cands,
                                        const v8::Local<v8::Function>     fn,
                                        const int                         argc,
                                        v8::Local<v8::Value>*             argv,
                                        const RuntimeTarget&              skipA,
                                        const RuntimeTarget&              skipB,
                                        const RuntimeTarget&              skipC,
                                        const RuntimeTarget&              skipD) -> RuntimeTarget {
            for (const auto& cand: cands) {
                if (cand == skipA || cand == skipB || cand == skipC || cand == skipD) {
                    continue;
                }
                if (TestRuntimeCandidate(cand,
                                         [&]() {
                                             isolate->RequestInterrupt([](v8::Isolate*, void*) {}, nullptr);
                                             (void) fn->Call(context, v8::Undefined(isolate), argc, argv);
                                         }) &&
                    !TestRuntimeCandidate(cand,
                                          [&]() { (void) fn->Call(context, v8::Undefined(isolate), argc, argv); })) {
                    return cand;
                }
            }
            return {};
        };

        const auto            sgSrc = v8::String::NewFromUtf8Literal(isolate, "(function __cl_sg__(){ return 1; })");
        v8::Local<v8::Script> sgScript;
        v8::Local<v8::Value>  sgVal;
        v8::ScriptCompiler::Source sgCs(sgSrc);
        if (v8::ScriptCompiler::Compile(context, &sgCs, v8::ScriptCompiler::kEagerCompile).ToLocal(&sgScript) &&
            sgScript->Run(context).ToLocal(&sgVal) && sgVal->IsFunction()) {
            const auto sgFn = sgVal.As<v8::Function>();
            (void) sgFn->Call(context, v8::Undefined(isolate), 0, nullptr);
            const auto sgCands = CollectRuntimeTargets(mem,
                                                       abi->interpreterTrampolineEntrypoint,
                                                       isoAddr,
                                                       *rootBias,
                                                       abi->interpreterTrampolineEntrypoint,
                                                       cs.handle,
                                                       true,
                                                       true);
            stackGuardTarget   = probeInterruptTarget(sgCands,
                                                      sgFn,
                                                      0,
                                                      nullptr,
                                                      compileLazyTarget,
                                                      installBaselineTarget,
                                                      jumpLoopTarget,
                                                      RuntimeTarget{});
        }

        if (!baselineProbeFn.IsEmpty()) {
            const auto dh = abi->readJsFunctionDispatchHandle(V8AbiLayout::unwrapLocal(baselineProbeFn));
            if (const auto ep = abi->readDispatchEntrypoint(dh);
                ep != 0 && ep != abi->interpreterTrampolineEntrypoint) {
                const auto gapCands = CollectRuntimeTargets(
                        mem, ep, isoAddr, *rootBias, abi->interpreterTrampolineEntrypoint, cs.handle, true, true);
                v8::Local<v8::Value> arg = v8::Integer::New(isolate, 1);
                stackGuardGapTarget      = probeInterruptTarget(gapCands,
                                                                baselineProbeFn,
                                                                1,
                                                                &arg,
                                                                compileLazyTarget,
                                                                installBaselineTarget,
                                                                jumpLoopTarget,
                                                                stackGuardTarget);
            }
        }
    }

    auto state                        = std::make_shared<IsolateInterceptState>();
    state->isolate                    = isolate;
    state->abi                        = abi;
    state->deoptimizer                = deoptimizer;
    state->shouldInspectScript        = std::move(shouldInspectScript);
    state->onLazyCompiled             = std::move(onLazyCompiled);
    state->compileLazyTarget          = compileLazyTarget;
    state->installBaselineTarget      = installBaselineTarget;
    state->jumpLoopTarget             = jumpLoopTarget;
    state->stackGuardTarget           = stackGuardTarget;
    state->stackGuardGapTarget        = stackGuardGapTarget;
    state->compileLazyReturnValue     = compileLazyRetVal;
    state->installBaselineReturnValue = installBaselineRetVal;

    auto& hub = Hub();
    {
        std::lock_guard lock(hub.isolatesMutex);
        hub.isolates.insert_or_assign(isolate, state);
    }

    if (compileLazyTarget.fnAddr != 0) {
        mImpl->compileLazyHooked = InstallRuntimeHook(compileLazyTarget,
                                                      &SlotCompileLazy,
                                                      hub.fallbackCompileLazy,
                                                      &InlineCompileLazy,
                                                      state->origCompileLazy);
    }
    if (installBaselineTarget.fnAddr != 0) {
        mImpl->installBaselineHooked = InstallRuntimeHook(installBaselineTarget,
                                                          &SlotInstallBaseline,
                                                          hub.fallbackInstallBaseline,
                                                          &InlineInstallBaseline,
                                                          state->origInstallBaseline);
    }
    if (jumpLoopTarget.fnAddr != 0) {
        mImpl->jumpLoopHooked = InstallRuntimeHook(jumpLoopTarget,
                                                   &SlotJumpLoopInterrupt,
                                                   hub.fallbackJumpLoop,
                                                   &InlineJumpLoopInterrupt,
                                                   state->origJumpLoop);
    }
    if (stackGuardTarget.fnAddr != 0) {
        mImpl->stackGuardHooked = InstallRuntimeHook(
                stackGuardTarget, &SlotStackGuard, hub.fallbackStackGuard, &InlineStackGuard, state->origStackGuard);
    }
    if (stackGuardGapTarget.fnAddr != 0 && stackGuardGapTarget.fnAddr != stackGuardTarget.fnAddr) {
        mImpl->stackGuardGapHooked = InstallRuntimeHook(stackGuardGapTarget,
                                                        &SlotStackGuardGap,
                                                        hub.fallbackStackGuardGap,
                                                        &InlineStackGuardGap,
                                                        state->origStackGuardGap);
    }

    state->active.store(true, std::memory_order_release);
    mImpl->state = std::move(state);
    return {};
}

void V8RuntimeIntercept::detach() noexcept {
    if (!mImpl || !mImpl->state) {
        return;
    }
    const auto state = std::move(mImpl->state);
    state->active.store(false, std::memory_order_release);

    if (mImpl->compileLazyHooked) {
        UninstallRuntimeHook(state->compileLazyTarget);
        mImpl->compileLazyHooked = false;
    }
    if (mImpl->installBaselineHooked) {
        UninstallRuntimeHook(state->installBaselineTarget);
        mImpl->installBaselineHooked = false;
    }
    if (mImpl->jumpLoopHooked) {
        UninstallRuntimeHook(state->jumpLoopTarget);
        mImpl->jumpLoopHooked = false;
    }
    if (mImpl->stackGuardHooked) {
        UninstallRuntimeHook(state->stackGuardTarget);
        mImpl->stackGuardHooked = false;
    }
    if (mImpl->stackGuardGapHooked) {
        UninstallRuntimeHook(state->stackGuardGapTarget);
        mImpl->stackGuardGapHooked = false;
    }

    {
        auto&           hub = Hub();
        std::lock_guard lock(hub.isolatesMutex);
        hub.isolates.erase(state->isolate);
    }
    if (tCache.isolate == state->isolate) {
        tCache.isolate = nullptr;
        tCache.state.reset();
    }
}

bool V8RuntimeIntercept::isCompileLazyHooked() const noexcept {
    return mImpl && mImpl->compileLazyHooked;
}

bool V8RuntimeIntercept::isInstallBaselineHooked() const noexcept {
    return mImpl && mImpl->installBaselineHooked;
}

bool V8RuntimeIntercept::isStackGuardHooked() const noexcept {
    return mImpl && (mImpl->stackGuardHooked || mImpl->stackGuardGapHooked);
}

bool V8RuntimeIntercept::compileLazyFunction(v8::Isolate*                  isolate,
                                             const v8::Local<v8::Context>  context,
                                             const v8::Local<v8::Function> fn) const {
    if (!mImpl || !mImpl->state || mImpl->state->origCompileLazy == nullptr || isolate == nullptr ||
        context.IsEmpty() || fn.IsEmpty()) {
        return false;
    }
    const auto& abi = *mImpl->state->abi;
    const Addr  sfi = abi.readJsFunctionSfi(V8AbiLayout::unwrapLocal(fn));
    if (!V8AbiLayout::isHeapObject(sfi)) {
        return false;
    }
    if (abi.readSfiBytecodeArrayFast(sfi) != 0) {
        return true;
    }

    const v8::Context::Scope ctxScope(context);
    const v8::TryCatch       tc(isolate);
    const bool               prevSuppress = tSuppressLazyCallback;
    tSuppressLazyCallback                 = true;
    struct Guard {
        bool prev;
        ~Guard() noexcept {
            tSuppressLazyCallback = prev;
        }
    } guard{prevSuppress};

#ifdef V8_ENABLE_DIRECT_HANDLE
    Addr  argBuf  = V8AbiLayout::unwrapLocal(fn);
    Addr* argSlot = &argBuf;
#else
    auto* argSlot = reinterpret_cast<Addr*>(*fn);
#endif
    if (const Addr ret = mImpl->state->origCompileLazy(1, argSlot, reinterpret_cast<v8::internal::Isolate*>(isolate));
        tc.HasCaught() || ret == 0) {
        return false;
    }
    const Addr liveSfi = abi.readJsFunctionSfi(V8AbiLayout::unwrapLocal(fn));
    return V8AbiLayout::isHeapObject(liveSfi) && abi.readSfiBytecodeArrayFast(liveSfi) != 0;
}

bool V8RuntimeIntercept::compileLazySfi(v8::Isolate*                 isolate,
                                        const v8::Local<v8::Context> context,
                                        const Addr                   sfi) const {
    if (!mImpl || !mImpl->state || mImpl->state->origCompileLazy == nullptr || isolate == nullptr ||
        context.IsEmpty() || !V8AbiLayout::isHeapObject(sfi)) {
        return false;
    }
    const auto& abi = *mImpl->state->abi;
    if (abi.readSfiBytecodeArrayFast(sfi) != 0) {
        return true;
    }

    const v8::HandleScope    hs(isolate);
    const v8::Context::Scope ctxScope(context);
    const v8::TryCatch       tc(isolate);

    const auto sfiHandle = V8AbiLayout::wrapAddress(isolate, sfi);
    if (sfiHandle.IsEmpty()) {
        return false;
    }
    const auto rawParams = V8AbiLayout::readRaw<std::uint16_t>(sfi, abi.sfiFormalParameterCountOffset);
    const auto arity     = abi.readSfiFormalParamCount(sfi);
    if (arity > 128) {
        return false;
    }

    const auto tmpFn = mImpl->createVirginLazyDummy(isolate, context, arity);
    if (tmpFn.IsEmpty()) {
        return false;
    }
    const Addr liveSfi = V8AbiLayout::unwrapLocal(sfiHandle);
    if (!V8AbiLayout::isHeapObject(liveSfi)) {
        return false;
    }
    if (abi.readSfiBytecodeArrayFast(liveSfi) != 0) {
        return true;
    }

    const Addr tmpFnAddr    = V8AbiLayout::unwrapLocal(tmpFn);
    const Addr tmpSfi       = abi.readJsFunctionSfi(tmpFnAddr);
    const auto tmpSfiHandle = V8AbiLayout::wrapAddress(isolate, tmpSfi);
    if (tmpSfiHandle.IsEmpty()) {
        return false;
    }
    const auto tmpRawParm = V8AbiLayout::readRaw<std::uint16_t>(tmpSfi, abi.sfiFormalParameterCountOffset);
    if (tmpRawParm != rawParams) {
        return false;
    }

    abi.writeJsFunctionSfi(tmpFnAddr, liveSfi);
    struct RestoreTmpSfiGuard {
        const V8AbiLayout&   abi;
        v8::Local<v8::Value> fn;
        v8::Local<v8::Value> origSfi;
        ~RestoreTmpSfiGuard() noexcept {
            const Addr fnAddr  = V8AbiLayout::unwrapLocal(fn);
            const Addr sfiAddr = V8AbiLayout::unwrapLocal(origSfi);
            if (V8AbiLayout::isHeapObject(fnAddr) && V8AbiLayout::isHeapObject(sfiAddr)) {
                abi.writeJsFunctionSfi(fnAddr, sfiAddr);
            }
        }
    } restoreGuard{abi, tmpFn, tmpSfiHandle};

    const bool prevSuppress = tSuppressLazyCallback;
    tSuppressLazyCallback   = true;
    struct Guard {
        bool prev;
        ~Guard() noexcept {
            tSuppressLazyCallback = prev;
        }
    } guard{prevSuppress};

#ifdef V8_ENABLE_DIRECT_HANDLE
    Addr  argBuf  = V8AbiLayout::unwrapLocal(tmpFn);
    Addr* argSlot = &argBuf;
#else
    auto* argSlot = reinterpret_cast<Addr*>(*tmpFn);
#endif
    const Addr ret = mImpl->state->origCompileLazy(1, argSlot, reinterpret_cast<v8::internal::Isolate*>(isolate));
    if (tc.HasCaught() || ret == 0) {
        return false;
    }
    const Addr postSfi = V8AbiLayout::unwrapLocal(sfiHandle);
    return V8AbiLayout::isHeapObject(postSfi) && abi.readSfiBytecodeArrayFast(postSfi) != 0;
}

} // namespace CloverNT::Core::JsHook
