#ifndef _GNU_SOURCE
    #define _GNU_SOURCE 1
#endif

#include <CloverNT/API/Logger.hpp>
#include <CloverNT/API/Shim/Shim.hpp>
#include <CloverNT/Core/Shim/Internal.hpp>
#include <CloverNT/Core/Utils/System.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_set>

#include <dlfcn.h>
#include <elf.h>
#include <link.h>
#include <sys/mman.h>
#include <unistd.h>

namespace CloverNT::Core::Shim {

namespace {

    auto logger() -> Logger& {
        static auto instance = LoggerRegistry::getInstance().getOrCreate("CloverCore");
        return *instance;
    }

    [[nodiscard]] bool isStrictEnvEnabled() noexcept {
        const char* const raw = std::getenv("CLOVERNT_SHIM_STRICT");
        if (raw == nullptr) {
            return false;
        }
        const std::string_view sv(raw);
        return !sv.empty() && sv != "0" && sv != "false" && sv != "OFF";
    }

    struct ElfDynamicView {
        std::uintptr_t base{};
        const ElfW(Dyn) * dynamic{};
    };

    struct PhdrLookupCtx {
        std::uintptr_t                targetBase{};
        std::optional<ElfDynamicView> found;
    };

    int findByBasePhdrCallback(dl_phdr_info* const info, std::size_t, void* const data) {
        auto* ctx = static_cast<PhdrLookupCtx*>(data);
        if (info == nullptr || info->dlpi_phdr == nullptr) {
            return 0;
        }
        std::uintptr_t loadBase = 0;
        bool           hasLoad  = false;
        for (int i = 0; i < info->dlpi_phnum; ++i) {
            if (info->dlpi_phdr[i].p_type == PT_LOAD) {
                loadBase = info->dlpi_addr + info->dlpi_phdr[i].p_vaddr & ~(info->dlpi_phdr[i].p_align - 1);
                hasLoad  = true;
                break;
            }
        }
        const auto dlpiBase = info->dlpi_addr;
        if (dlpiBase != ctx->targetBase && (!hasLoad || loadBase != ctx->targetBase)) {
            return 0;
        }
        for (int i = 0; i < info->dlpi_phnum; ++i) {
            if (info->dlpi_phdr[i].p_type == PT_DYNAMIC) {
                ctx->found = ElfDynamicView{
                        .base    = dlpiBase,
                        .dynamic = reinterpret_cast<const ElfW(Dyn)*>(dlpiBase + info->dlpi_phdr[i].p_vaddr),
                };
                return 1;
            }
        }
        return 0;
    }

    [[nodiscard]] auto resolveElfDynamic(ModuleHandle handle) -> std::optional<ElfDynamicView> {
        if (handle == nullptr) {
            handle = Utils::System::GetCurrentModuleHandle();
        }
        if (handle == nullptr) {
            return std::nullopt;
        }

        PhdrLookupCtx ctx{.targetBase = reinterpret_cast<std::uintptr_t>(handle), .found = std::nullopt};
        if (dl_iterate_phdr(&findByBasePhdrCallback, &ctx) != 0 && ctx.found.has_value()) {
            return ctx.found;
        }

        link_map* lm = nullptr;
        if (dlinfo(handle, RTLD_DI_LINKMAP, &lm) == 0 && lm != nullptr && lm->l_ld != nullptr) {
            return ElfDynamicView{
                    .base    = lm->l_addr,
                    .dynamic = lm->l_ld,
            };
        }
        return std::nullopt;
    }

    [[nodiscard]] bool writeGotSlot(void** const slot, void* const value) noexcept {
        const auto pageSize = static_cast<std::uintptr_t>(sysconf(_SC_PAGESIZE));
        const auto addr     = reinterpret_cast<std::uintptr_t>(slot);
        if (auto* page = reinterpret_cast<void*>(addr & ~(pageSize - 1u));
            mprotect(page, pageSize, PROT_READ | PROT_WRITE) != 0) {
            return false;
        }
        *slot = value;
        return true;
    }

    [[nodiscard]] bool isJumpSlotReloc(const std::uint32_t relocType) noexcept {
#if defined(__x86_64__)
        return relocType == R_X86_64_JUMP_SLOT;
#elif defined(__aarch64__)
        return relocType == R_AARCH64_JUMP_SLOT;
#else
        (void) relocType;
        return false;
#endif
    }

    [[nodiscard]] bool isSupportedGotReloc(const std::uint32_t relocType) noexcept {
#if defined(__x86_64__)
        return relocType == R_X86_64_JUMP_SLOT || relocType == R_X86_64_GLOB_DAT || relocType == R_X86_64_64;
#elif defined(__aarch64__)
        return relocType == R_AARCH64_JUMP_SLOT || relocType == R_AARCH64_GLOB_DAT || relocType == R_AARCH64_ABS64;
#else
        (void) relocType;
        return false;
#endif
    }

} // namespace

auto bindPlatformModule(const ModuleHandle module, CloverNT::Shim::BindOptions const& options)
        -> Expected<CloverNT::Shim::BindReport> {
    const auto view = resolveElfDynamic(module);
    if (!view) {
        return unexpected(
                ErrorCategory::DynamicLibrary, CommonErrorCode::ParseFailed, "failed to locate ELF PT_DYNAMIC segment");
    }

    CloverNT::Shim::refreshExports();

    const ElfW(Sym)* symtab = nullptr;
    const char*    strtab   = nullptr;
    std::uintptr_t jmprel   = 0;
    std::size_t    pltrelsz = 0;
    std::uintptr_t rela     = 0;
    std::size_t    relasz   = 0;

    for (const auto* dyn = view->dynamic; dyn->d_tag != DT_NULL; ++dyn) {
        switch (dyn->d_tag) {
        case DT_SYMTAB:
            symtab = reinterpret_cast<const ElfW(Sym)*>(dyn->d_un.d_ptr);
            break;
        case DT_STRTAB:
            strtab = reinterpret_cast<const char*>(dyn->d_un.d_ptr);
            break;
        case DT_JMPREL:
            jmprel = static_cast<std::uintptr_t>(dyn->d_un.d_ptr);
            break;
        case DT_PLTRELSZ:
            pltrelsz = static_cast<std::size_t>(dyn->d_un.d_val);
            break;
        case DT_RELA:
            rela = static_cast<std::uintptr_t>(dyn->d_un.d_ptr);
            break;
        case DT_RELASZ:
            relasz = static_cast<std::size_t>(dyn->d_un.d_val);
            break;
        default:
            break;
        }
    }

    if (symtab == nullptr || strtab == nullptr) {
        return unexpected(
                ErrorCategory::DynamicLibrary, CommonErrorCode::ParseFailed, "ELF dynamic symbol/string table missing");
    }

    CloverNT::Shim::BindReport      report{};
    std::unordered_set<std::string> recordedUnresolved;
    const std::string_view label = options.moduleLabel.empty() ? std::string_view{"<module>"} : options.moduleLabel;

    const auto processTable = [&](const std::uintptr_t tableAddr, const std::size_t tableBytes) -> Expected<void> {
        if (tableAddr == 0 || tableBytes < sizeof(ElfW(Rela))) {
            return {};
        }
        const auto* entries = reinterpret_cast<const ElfW(Rela)*>(tableAddr);
        const auto  count   = tableBytes / sizeof(ElfW(Rela));
        for (std::size_t i = 0; i < count; ++i) {
            const auto relocType = static_cast<std::uint32_t>(ELF64_R_TYPE(entries[i].r_info));
            const auto symIdx    = ELF64_R_SYM(entries[i].r_info);
            if (symIdx == 0 || !isSupportedGotReloc(relocType)) {
                continue;
            }
            const auto& sym = symtab[symIdx];
            if (sym.st_name == 0 || sym.st_shndx != SHN_UNDEF) {
                continue;
            }
            const std::string_view symName(strtab + sym.st_name);
            if (!isManagedSymbol(symName)) {
                continue;
            }

            auto** const slot = reinterpret_cast<void**>(view->base + entries[i].r_offset);
            if (const auto res = CloverNT::Shim::lookup(symName); res) {
                const auto desired =
                        reinterpret_cast<void*>(reinterpret_cast<std::uintptr_t>(res.address) + entries[i].r_addend);
                if (*slot != desired) {
                    if (!writeGotSlot(slot, desired)) {
                        return unexpected(ErrorCategory::Memory,
                                          CommonErrorCode::OperationFailed,
                                          "failed to update ELF GOT slot for " + std::string(symName));
                    }
                }
                if (res.kind == CloverNT::Shim::ResolutionKind::Direct) {
                    ++report.directCount;
                } else {
                    ++report.shimmedCount;
                    logger().info("CloverNT::Shim [{}]: shimmed {} -> {}",
                                  label,
                                  CloverNT::Shim::demangle(symName),
                                  CloverNT::Shim::demangle(res.matchedSymbol));
                }
                continue;
            }

            if (recordedUnresolved.emplace(symName).second) {
                std::string decoded = CloverNT::Shim::demangle(symName);
                auto        cands   = findOverloadCandidates(symName);
                logger().warn("CloverNT::Shim [{}]: unresolved symbol {} ({})", label, decoded, symName);
                for (const auto& cand: cands) {
                    logger().warn("    candidate in runtime: {}", cand);
                }
                report.unresolved.push_back(CloverNT::Shim::UnresolvedEntry{
                        .importModule = "host",
                        .symbol       = std::string(symName),
                        .demangled    = std::move(decoded),
                        .candidates   = std::move(cands),
                });
            }

            if (const auto symType = ELF64_ST_TYPE(sym.st_info);
                options.installTripwire && (isJumpSlotReloc(relocType) || symType == STT_FUNC)) {
                void* const tripwire = allocateTripwire(label, "host", symName);
                (void) writeGotSlot(slot, tripwire);
            }
        }
        return {};
    };

    if (auto r = processTable(jmprel, pltrelsz); !r) {
        return unexpected(r.error());
    }
    if (auto r = processTable(rela, relasz); !r) {
        return unexpected(r.error());
    }

    if ((options.strict || isStrictEnvEnabled()) && !report.ok()) {
        return unexpected(ErrorCategory::DynamicLibrary,
                          CommonErrorCode::NotFound,
                          std::string(label) + " has " + std::to_string(report.unresolved.size()) +
                                  " unresolved V8/Node symbol(s) under strict mode");
    }

    return report;
}

} // namespace CloverNT::Core::Shim
