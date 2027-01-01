#include <CloverNT/API/HostEnv.hpp>
#include <CloverNT/API/Logger.hpp>
#include <CloverNT/API/Shim/Shim.hpp>
#include <CloverNT/Core/Shim/Internal.hpp>
#include <CloverNT/Core/Utils/CoreLogger.hpp>
#include <CloverNT/Core/Utils/System.hpp>
#include <CloverNT/Runtime/Kernel.h>

#include <Mortis/Process.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <string>
#include <string_view>

#include <Windows.h>
#include <delayimp.h>

namespace CloverNT::Core::Shim {

namespace {

    auto GetLogger() -> Logger& {
        return CoreLogger();
    }

    [[nodiscard]] bool IsStrictEnvEnabled() noexcept {
        char*  value = nullptr;
        size_t len   = 0;
        if (_dupenv_s(&value, &len, "CLOVERNT_SHIM_STRICT") != 0 || value == nullptr) {
            return false;
        }
        const std::string_view sv(value);
        const bool             strict = !sv.empty() && sv != "0" && sv != "false" && sv != "OFF";
        std::free(value);
        return strict;
    }

    [[nodiscard]] bool WriteSlotPointer(ULONG_PTR* const slot, void* const target) noexcept {
        return Mortis::Process::Write(reinterpret_cast<std::uintptr_t>(slot), reinterpret_cast<ULONG_PTR>(target))
                .has_value();
    }

    FARPROC WINAPI DelayFailureHook(const unsigned dliNotify, PDelayLoadInfo pdli) {
        if (pdli == nullptr) {
            return nullptr;
        }
        const char* const dll = pdli->szDll != nullptr ? pdli->szDll : "<unknown-dll>";
        if (!IsManagedImportModule(dll)) {
            return nullptr;
        }

        if (dliNotify == dliFailLoadLib) {
            return nullptr;
        }
        if (dliNotify != dliFailGetProc) {
            return nullptr;
        }

        if (const char* const sym = pdli->dlp.fImportByName ? pdli->dlp.szProcName : nullptr; sym != nullptr) {
            CloverNT::Shim::RefreshExports();
            if (const auto res = CloverNT::Shim::Lookup(sym); res) {
                if (res.kind != CloverNT::Shim::ResolutionKind::Direct) {
                    GetLogger().info("CloverNT::Shim resolved delay-import {} -> {}",
                                     CloverNT::Shim::Demangle(sym),
                                     res.matchedSymbol);
                }
                return reinterpret_cast<FARPROC>(res.address);
            }
            return reinterpret_cast<FARPROC>(AllocateTripwire("CloverCore", dll, sym));
        }
        return reinterpret_cast<FARPROC>(AllocateTripwire("CloverCore", dll, "<ordinal-import>"));
    }

} // namespace

extern "C" const PfnDliHook __pfnDliFailureHook2 = &DelayFailureHook; // NOLINT

auto BindPlatformModule(ModuleHandle module, CloverNT::Shim::BindOptions const& options)
        -> Expected<CloverNT::Shim::BindReport> {
    if (module == nullptr) {
        module = Utils::System::GetCurrentModuleHandle();
    }
    if (module == nullptr) {
        return Unexpected(
                ErrorCategory::DynamicLibrary, CommonErrorCode::InvalidArgument, "target module handle is null");
    }

    bool          didRefreshExports = false;
    const HMODULE exeMod            = GetModuleHandleW(nullptr);
    const auto    ensureExports     = [&] {
        if (!didRefreshExports) {
            CloverNT::Shim::RefreshExports();
            didRefreshExports = true;
        }
    };

    const auto  base = reinterpret_cast<std::uintptr_t>(module);
    const auto* dos  = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
    if (dos->e_magic != IMAGE_DOS_SIGNATURE || dos->e_lfanew <= 0) {
        return Unexpected(ErrorCategory::DynamicLibrary, CommonErrorCode::ParseFailed, "invalid PE DOS header");
    }

    const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS*>(base + static_cast<std::uintptr_t>(dos->e_lfanew));
    if (nt->Signature != IMAGE_NT_SIGNATURE || nt->OptionalHeader.Magic != IMAGE_NT_OPTIONAL_HDR_MAGIC) {
        return Unexpected(ErrorCategory::DynamicLibrary, CommonErrorCode::ParseFailed, "invalid PE NT headers");
    }

    CloverNT::Shim::BindReport report{};
    const std::string_view     label = options.moduleLabel.empty() ? std::string_view{"<module>"} : options.moduleLabel;

    if (const auto& [VirtualAddress, Size] = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_DELAY_IMPORT];
        VirtualAddress != 0 && Size >= sizeof(IMAGE_DELAYLOAD_DESCRIPTOR)) {
        for (const auto* desc = reinterpret_cast<const IMAGE_DELAYLOAD_DESCRIPTOR*>(base + VirtualAddress);
             desc->DllNameRVA != 0;
             ++desc) {
            const bool rvaBased = (desc->Attributes.AllAttributes & 1u) != 0u;
            const auto toVa     = [&](const DWORD rvaOrVa) noexcept -> std::uintptr_t {
                return rvaOrVa == 0 ? 0u : rvaBased ? base + rvaOrVa : static_cast<std::uintptr_t>(rvaOrVa);
            };

            const auto* dllName = reinterpret_cast<const char*>(toVa(desc->DllNameRVA));
            if (dllName == nullptr || !IsManagedImportModule(dllName)) {
                continue;
            }

            HMODULE hostDll = nullptr;
            {
                using ModuleBaseFn = CloverAddress(CloverNT_KERNEL_CALL*)(const char*);
                if (const auto fn = reinterpret_cast<ModuleBaseFn>(Host::ResolveHostSymbol("CloverModuleBase"));
                    fn != nullptr) {
                    hostDll = reinterpret_cast<HMODULE>(fn(dllName));
                } else {
                    hostDll = GetModuleHandleA(dllName);
                }
            }
            if (hostDll != nullptr && desc->ModuleHandleRVA != 0) {
                if (auto* const modSlot = reinterpret_cast<HMODULE*>(toVa(desc->ModuleHandleRVA));
                    modSlot != nullptr && *modSlot == nullptr) {
                    (void) WriteSlotPointer(reinterpret_cast<ULONG_PTR*>(modSlot), hostDll);
                }
            }

            const auto* nameThunk = reinterpret_cast<const IMAGE_THUNK_DATA*>(toVa(desc->ImportNameTableRVA));
            auto*       iatThunk  = reinterpret_cast<IMAGE_THUNK_DATA*>(toVa(desc->ImportAddressTableRVA));
            if (nameThunk == nullptr || iatThunk == nullptr) {
                continue;
            }

            for (; nameThunk->u1.AddressOfData != 0; ++nameThunk, ++iatThunk) {
                if (IMAGE_SNAP_BY_ORDINAL(nameThunk->u1.Ordinal)) {
                    continue;
                }
                const auto* importByName = reinterpret_cast<const IMAGE_IMPORT_BY_NAME*>(
                        toVa(static_cast<DWORD>(nameThunk->u1.AddressOfData)));
                if (importByName == nullptr) {
                    continue;
                }
                const std::string_view symName(importByName->Name);
                void*                  fastAddr = LookupSyntheticRaw(symName);
                if (fastAddr == nullptr && hostDll != nullptr) {
                    fastAddr = reinterpret_cast<void*>(GetProcAddress(hostDll, importByName->Name));
                }
                if (fastAddr == nullptr && exeMod != nullptr && exeMod != hostDll) {
                    fastAddr = reinterpret_cast<void*>(GetProcAddress(exeMod, importByName->Name));
                }
                if (fastAddr != nullptr) {
                    if (!WriteSlotPointer(&iatThunk->u1.Function, fastAddr)) {
                        if (didRefreshExports) {
                            ReleaseExportIndex();
                        }
                        return Unexpected(ErrorCategory::Memory,
                                          CommonErrorCode::OperationFailed,
                                          "failed to update delay-import IAT slot for " + std::string(symName));
                    }
                    ++report.directCount;
                    continue;
                }

                ensureExports();
                if (const auto res = CloverNT::Shim::Lookup(symName); res) {
                    if (!WriteSlotPointer(&iatThunk->u1.Function, res.address)) {
                        ReleaseExportIndex();
                        return Unexpected(ErrorCategory::Memory,
                                          CommonErrorCode::OperationFailed,
                                          "failed to update delay-import IAT slot for " + std::string(symName));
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
                auto        cands   = FindOverloadCandidates(symName);
                GetLogger().warn("CloverNT::Shim [{}]: unresolved symbol {} ({})", label, decoded, symName);
                for (const auto& cand: cands) {
                    GetLogger().warn("    candidate in runtime: {}", cand);
                }
                report.unresolved.push_back(CloverNT::Shim::UnresolvedEntry{
                        .importModule = dllName,
                        .symbol       = std::string(symName),
                        .demangled    = std::move(decoded),
                        .candidates   = std::move(cands),
                });

                if (options.installTripwire) {
                    void* const tripwire = AllocateTripwire(label, dllName, symName);
                    (void) WriteSlotPointer(&iatThunk->u1.Function, tripwire);
                }
            }
        }
    }

    if (didRefreshExports) {
        ReleaseExportIndex();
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
