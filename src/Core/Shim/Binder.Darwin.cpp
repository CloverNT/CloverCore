#include <CloverNT/API/Logger.hpp>
#include <CloverNT/API/Shim/Shim.hpp>
#include <CloverNT/Core/Utils/CoreLogger.hpp>
#include <CloverNT/Core/Utils/System.hpp>
#include <CloverNT/Core/Shim/Internal.hpp>

#include <Mortis/Process.hpp>

#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_set>
#include <vector>

#include <dlfcn.h>
#include <mach-o/dyld.h>
#include <mach-o/loader.h>
#include <mach-o/nlist.h>

namespace CloverNT::Core::Shim {

namespace {

    auto GetLogger() -> Logger& {
        return CoreLogger();
    }

    [[nodiscard]] bool IsStrictEnvEnabled() noexcept {
        const char* const raw = std::getenv("CLOVERNT_SHIM_STRICT");
        if (raw == nullptr) {
            return false;
        }
        const std::string_view sv(raw);
        return !sv.empty() && sv != "0" && sv != "false" && sv != "OFF";
    }

    struct MachOImageView {
        const mach_header_64* header{};
        std::intptr_t         slide{};
    };

    [[nodiscard]] auto FindDyldViewByHeader(const void* const candidateHeader) noexcept
            -> std::optional<MachOImageView> {
        if (candidateHeader == nullptr) {
            return std::nullopt;
        }
        const std::uint32_t count = ::_dyld_image_count();
        for (std::uint32_t i = 0; i < count; ++i) {
            const auto* const mh = reinterpret_cast<const mach_header_64*>(::_dyld_get_image_header(i));
            if (mh == candidateHeader && mh->magic == MH_MAGIC_64) {
                return MachOImageView{
                        .header = mh,
                        .slide  = ::_dyld_get_image_vmaddr_slide(i),
                };
            }
        }
        return std::nullopt;
    }

    [[nodiscard]] auto ResolveMachOImage(ModuleHandle handle) noexcept -> std::optional<MachOImageView> {
        if (handle == nullptr) {
            handle = Utils::System::GetCurrentModuleHandle();
        }
        if (handle == nullptr) {
            return std::nullopt;
        }

        if (const auto direct = FindDyldViewByHeader(handle)) {
            return direct;
        }

        Dl_info info{};
        if (::dladdr(handle, &info) != 0 && info.dli_fbase != nullptr) {
            if (const auto byAddr = FindDyldViewByHeader(info.dli_fbase)) {
                return byAddr;
            }
        }

        const std::uint32_t count      = ::_dyld_image_count();
        const auto          normHandle = reinterpret_cast<std::uintptr_t>(handle) & ~std::uintptr_t{1};
        for (std::uint32_t idx = count; idx > 0; --idx) {
            const std::uint32_t i    = idx - 1;
            const char* const   name = ::_dyld_get_image_name(i);
            if (name == nullptr || name[0] == '\0') {
                continue;
            }
            void* const probe = ::dlopen(name, RTLD_NOLOAD);
            if (probe == nullptr) {
                continue;
            }
            (void) ::dlclose(probe);
            if ((reinterpret_cast<std::uintptr_t>(probe) & ~std::uintptr_t{1}) == normHandle) {
                const auto* const mh = reinterpret_cast<const mach_header_64*>(::_dyld_get_image_header(i));
                if (mh != nullptr && mh->magic == MH_MAGIC_64) {
                    return MachOImageView{
                            .header = mh,
                            .slide  = ::_dyld_get_image_vmaddr_slide(i),
                    };
                }
            }
        }

        return std::nullopt;
    }

    [[nodiscard]] bool WriteGotSlot(void** const slot, void* const value) noexcept {
        return Mortis::Process::Write(reinterpret_cast<std::uintptr_t>(slot), value).has_value();
    }

    [[nodiscard]] bool IsLikelyFunctionSymbol(const bool             isLazyPointer,
                                              const std::string_view symName,
                                              const std::string_view demangled) noexcept {
        if (isLazyPointer) {
            return true;
        }
        if (symName.starts_with("uv_") || symName.starts_with("napi_") || symName.starts_with("node_api_") ||
            symName.starts_with("node_")) {
            return true;
        }
        return demangled.find('(') != std::string_view::npos;
    }

} // namespace

auto BindPlatformModule(const ModuleHandle module, CloverNT::Shim::BindOptions const& options)
        -> Expected<CloverNT::Shim::BindReport> {
    const auto view = ResolveMachOImage(module);
    if (!view || view->header == nullptr) {
        return Unexpected(
                ErrorCategory::DynamicLibrary, CommonErrorCode::ParseFailed, "failed to locate Mach-O 64 image header");
    }

    CloverNT::Shim::RefreshExports();

    struct PointerSection {
        const section_64* sec{};
        bool              isLazy{};
    };

    const mach_header_64*          mh              = view->header;
    const std::intptr_t            slide           = view->slide;
    std::uint64_t                  linkeditVmaddr  = 0;
    std::uint64_t                  linkeditFileoff = 0;
    bool                           haveLinkedit    = false;
    const struct symtab_command*   symCmd          = nullptr;
    const struct dysymtab_command* dysymCmd        = nullptr;
    std::vector<PointerSection>    ptrSections;

    const auto* lc = reinterpret_cast<const load_command*>(reinterpret_cast<const std::uint8_t*>(mh) + sizeof(*mh));
    for (std::uint32_t c = 0; c < mh->ncmds; ++c) {
        if (lc->cmd == LC_SEGMENT_64) {
            const auto* const      seg = reinterpret_cast<const segment_command_64*>(lc);
            const std::string_view segName{seg->segname, ::strnlen(seg->segname, 16)};
            if (segName == "__LINKEDIT") {
                linkeditVmaddr  = seg->vmaddr;
                linkeditFileoff = seg->fileoff;
                haveLinkedit    = true;
            }
            const auto* const sects =
                    reinterpret_cast<const section_64*>(reinterpret_cast<const std::uint8_t*>(seg) + sizeof(*seg));
            for (std::uint32_t s = 0; s < seg->nsects; ++s) {
                const std::uint32_t secType = sects[s].flags & SECTION_TYPE;
                if (sects[s].size >= sizeof(void*) &&
                    (secType == S_NON_LAZY_SYMBOL_POINTERS || secType == S_LAZY_SYMBOL_POINTERS)) {
                    ptrSections.push_back(PointerSection{
                            .sec    = &sects[s],
                            .isLazy = secType == S_LAZY_SYMBOL_POINTERS,
                    });
                }
            }
        } else if (lc->cmd == LC_SYMTAB) {
            symCmd = reinterpret_cast<const  symtab_command*>(lc);
        } else if (lc->cmd == LC_DYSYMTAB) {
            dysymCmd = reinterpret_cast<const  dysymtab_command*>(lc);
        }
        lc = reinterpret_cast<const load_command*>(reinterpret_cast<const std::uint8_t*>(lc) + lc->cmdsize);
    }

    if (!haveLinkedit || symCmd == nullptr) {
        return Unexpected(ErrorCategory::DynamicLibrary,
                          CommonErrorCode::ParseFailed,
                          "Mach-O LC_SYMTAB or __LINKEDIT segment missing");
    }

    CloverNT::Shim::BindReport report{};
    if (dysymCmd == nullptr || dysymCmd->nindirectsyms == 0 || ptrSections.empty()) {
        return report;
    }

    const auto        linkeditBase = static_cast<std::uintptr_t>(linkeditVmaddr) + static_cast<std::uintptr_t>(slide);
    const auto* const symtab =
            reinterpret_cast<const struct nlist_64*>(linkeditBase + (symCmd->symoff - linkeditFileoff));
    const char* const strtab = reinterpret_cast<const char*>(linkeditBase + (symCmd->stroff - linkeditFileoff));
    const auto* const indirectSyms =
            reinterpret_cast<const std::uint32_t*>(linkeditBase + (dysymCmd->indirectsymoff - linkeditFileoff));

    std::unordered_set<std::string> recordedUnresolved;
    const std::string_view label = options.moduleLabel.empty() ? std::string_view{"<module>"} : options.moduleLabel;

    for (const auto& [sec, isLazy]: ptrSections) {
        const std::size_t   slotCount    = static_cast<std::size_t>(sec->size) / sizeof(void*);
        const std::uint32_t indirectBase = sec->reserved1;
        const auto          secAddr      = static_cast<std::uintptr_t>(sec->addr) + static_cast<std::uintptr_t>(slide);
        auto** const        slots        = reinterpret_cast<void**>(secAddr);

        for (std::size_t k = 0; k < slotCount; ++k) {
            if (indirectBase + k >= dysymCmd->nindirectsyms) {
                break;
            }
            const std::uint32_t symIdx = indirectSyms[indirectBase + static_cast<std::uint32_t>(k)];
            if ((symIdx & (INDIRECT_SYMBOL_LOCAL | INDIRECT_SYMBOL_ABS)) != 0 || symIdx >= symCmd->nsyms) {
                continue;
            }

            const auto& sym = symtab[symIdx];
            if ((sym.n_type & N_STAB) != 0 || (sym.n_type & N_TYPE) != N_UNDF || sym.n_value != 0) {
                continue;
            }
            const std::uint32_t strx = sym.n_un.n_strx;
            if (strx == 0 || strx >= symCmd->strsize) {
                continue;
            }

            const char* const rawName = strtab + strx;
            const std::size_t maxLen  = symCmd->strsize - strx;
            std::string_view  symName{rawName, ::strnlen(rawName, maxLen)};
            if (!symName.empty() && symName.front() == '_') {
                symName.remove_prefix(1);
            }
            if (!IsManagedSymbol(symName)) {
                continue;
            }

            auto** const slot = &slots[k];
            if (const auto res = CloverNT::Shim::Lookup(symName); res) {
                if (*slot != res.address) {
                    if (!WriteGotSlot(slot, res.address)) {
                        return Unexpected(ErrorCategory::Memory,
                                          CommonErrorCode::OperationFailed,
                                          "failed to update Mach-O GOT slot for " + std::string(symName));
                    }
                }
                if (res.kind == CloverNT::Shim::ResolutionKind::Direct) {
                    ++report.directCount;
                } else {
                    ++report.shimmedCount;
                    GetLogger().info("CloverNT::Shim [{}]: shimmed {} -> {}",
                                     label,
                                     CloverNT::Shim::Demangle(symName),
                                     CloverNT::Shim::Demangle(res.matchedSymbol));
                }
                continue;
            }

            std::string decoded = CloverNT::Shim::Demangle(symName);
            const bool  isFn    = IsLikelyFunctionSymbol(isLazy, symName, decoded);

            if (recordedUnresolved.emplace(symName).second) {
                auto cands = FindOverloadCandidates(symName);
                GetLogger().warn("CloverNT::Shim [{}]: unresolved symbol {} ({})", label, decoded, symName);
                for (const auto& cand: cands) {
                    GetLogger().warn("    candidate in runtime: {}", cand);
                }
                report.unresolved.push_back(CloverNT::Shim::UnresolvedEntry{
                        .importModule = "QQNT",
                        .symbol       = std::string(symName),
                        .demangled    = std::move(decoded),
                        .candidates   = std::move(cands),
                });
            }

            if (options.installTripwire && isFn) {
                void* const tripwire = AllocateTripwire(label, "QQNT", symName);
                (void) WriteGotSlot(slot, tripwire);
            }
        }
    }

    if ((options.strict || IsStrictEnvEnabled()) && !report.ok()) {
        return Unexpected(ErrorCategory::DynamicLibrary,
                          CommonErrorCode::NotFound,
                          std::string(label) + " has " + std::to_string(report.unresolved.size()) +
                                  " unresolved V8/Node symbol(s) under strict mode");
    }

    return report;
}

} // namespace CloverNT::Core::Shim
