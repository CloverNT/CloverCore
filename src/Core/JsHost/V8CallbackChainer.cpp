#include <CloverNT/API/Exception.hpp>
#include <CloverNT/API/Macros.hpp>
#if !defined(CloverNT_HEADLESS_MODE)
    #include <CloverNT/API/Shim/Shim.hpp>
#endif
#include <CloverNT/Core/JsHost/V8CallbackChainer.hpp>

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <optional>
#include <string_view>

#if defined(CloverNT_SYSTEM_WINDOWS)
    #include <Windows.h>
#else
    #include <dlfcn.h>
#endif

namespace CloverNT::Core::JsHost {
namespace {

    [[nodiscard]] auto ResolveExportedSetterAddress(const std::string_view demangledSig,
                                                    const char*            winMangled,
                                                    const char*            nixMangled) noexcept -> const std::uint8_t* {
#if !defined(CloverNT_HEADLESS_MODE)
        (void) winMangled;
        (void) nixMangled;
        return static_cast<const std::uint8_t*>(Shim::Resolve(demangledSig));
#else
        (void) demangledSig;
    #if defined(CloverNT_SYSTEM_WINDOWS)
        (void) nixMangled;
        if (HMODULE mod = ::GetModuleHandleW(L"libnode.dll"); mod != nullptr) {
            return reinterpret_cast<const std::uint8_t*>(::GetProcAddress(mod, winMangled));
        }
        return nullptr;
    #else
        (void) winMangled;
        return static_cast<const std::uint8_t*>(::dlsym(RTLD_DEFAULT, nixMangled));
    #endif
#endif
    }

    [[nodiscard]] auto DecodeIsolateCallbackSetterOffset(const std::uint8_t* code) noexcept
            -> std::optional<std::size_t> {
        if (code == nullptr) {
            return std::nullopt;
        }
#if defined(CloverNT_ARCH_X64)
        const std::uint8_t* p = code;
        for (int hop = 0; hop < 6 && p != nullptr; ++hop) {
            if (p[0] == 0xF3 && p[1] == 0x0F && p[2] == 0x1E && p[3] == 0xFA) {
                p += 4;
            }
            if (p[0] == 0xEB) {
                const auto rel = static_cast<std::int8_t>(p[1]);
                p              = p + 2 + rel;
                continue;
            }
            if (p[0] == 0xE9) {
                std::int32_t rel = 0;
                std::memcpy(&rel, p + 1, sizeof(rel));
                p = p + 5 + rel;
                continue;
            }
            if (p[0] == 0xFF && p[1] == 0x25) {
                std::int32_t disp = 0;
                std::memcpy(&disp, p + 2, sizeof(disp));
                const auto* const slot = reinterpret_cast<const std::uint8_t* const*>(p + 6 + disp);
                p                      = slot != nullptr ? *slot : nullptr;
                continue;
            }
            break;
        }
        if (p == nullptr) {
            return std::nullopt;
        }
        if (p[0] == 0xF3 && p[1] == 0x0F && p[2] == 0x1E && p[3] == 0xFA) {
            p += 4;
        }
        if (p[0] == 0x48 && p[1] == 0x89 && (p[2] == 0x91 || p[2] == 0xB7)) {
            std::int32_t disp = 0;
            std::memcpy(&disp, p + 3, sizeof(disp));
            if (disp > 0 && disp < 0x100000) {
                return static_cast<std::size_t>(disp);
            }
        }
        if (p[0] == 0x48 && p[1] == 0x89 && (p[2] == 0x51 || p[2] == 0x77)) {
            if (const auto disp = static_cast<std::int8_t>(p[3]); disp > 0) {
                return static_cast<std::size_t>(disp);
            }
        }
        return std::nullopt;
#elif defined(CloverNT_ARCH_ARM64)
        const auto* p = reinterpret_cast<const std::uint32_t*>(code);
        for (int hop = 0; hop < 6 && p != nullptr; ++hop) {
            const std::uint32_t insn = *p;
            if ((insn & 0xFFFFFF3Fu) == 0xD503241Fu) {
                ++p;
                continue;
            }
            if ((insn & 0xFC000000u) == 0x14000000u) {
                std::int32_t imm26 = static_cast<std::int32_t>(insn & 0x03FFFFFFu);
                if ((imm26 & 0x02000000) != 0) {
                    imm26 |= ~0x03FFFFFF;
                }
                p = p + imm26;
                continue;
            }
            break;
        }
        if (p == nullptr) {
            return std::nullopt;
        }
        if ((*p & 0xFFFFFF3Fu) == 0xD503241Fu) {
            ++p;
        }
        const std::uint32_t i0 = p[0];
        if ((i0 & 0xFFC003FFu) == 0xF9000001u) {
            const std::size_t off = static_cast<std::size_t>((i0 >> 10) & 0xFFFu) * 8u;
            if (off > 0 && off < 0x100000) {
                return off;
            }
        }
        if ((i0 & 0xFFC003E0u) == 0x91400000u) {
            const std::uint32_t rd   = i0 & 0x1Fu;
            const std::size_t   high = static_cast<std::size_t>((i0 >> 10) & 0xFFFu) << 12;
            const std::uint32_t i1   = p[1];
            if ((i1 & 0xFFC003FFu) == (0xF9000001u | (rd << 5))) {
                const std::size_t low = static_cast<std::size_t>((i1 >> 10) & 0xFFFu) * 8u;
                const std::size_t off = high + low;
                if (off > 0 && off < 0x100000) {
                    return off;
                }
            }
        }
        return std::nullopt;
#else
        (void) code;
        return std::nullopt;
#endif
    }

    template <typename CallbackFn, typename SetterInvoker>
    auto InstallAndVerifyIsolateCallback(v8::Isolate*           isolate,
                                         const std::string_view demangledSig,
                                         const char*            winMangled,
                                         const char*            nixMangled,
                                         CallbackFn             newCb,
                                         SetterInvoker&&        invokeSetter) noexcept -> CallbackFn {
        CallbackFn                 savedOrig = nullptr;
        std::optional<std::size_t> probedOffset;
        try {
            (void) GuardHardwareFault([&]() -> Expected<void> {
                const auto* code = ResolveExportedSetterAddress(demangledSig, winMangled, nixMangled);
                probedOffset     = DecodeIsolateCallbackSetterOffset(code);
                if (probedOffset.has_value()) {
                    const auto* slot = reinterpret_cast<const CallbackFn*>(
                            reinterpret_cast<const std::uint8_t*>(isolate) + *probedOffset);
                    savedOrig = *slot;
                }
                return {};
            });
        } catch (...) {
            savedOrig    = nullptr;
            probedOffset = std::nullopt;
        }

        invokeSetter(newCb);

        if (probedOffset.has_value()) {
            bool verified = false;
            try {
                (void) GuardHardwareFault([&]() -> Expected<void> {
                    const auto* slot = reinterpret_cast<const CallbackFn*>(
                            reinterpret_cast<const std::uint8_t*>(isolate) + *probedOffset);
                    verified = (*slot == newCb);
                    return {};
                });
            } catch (...) {
                verified = false;
            }
            if (!verified || savedOrig == newCb) {
                savedOrig = nullptr;
            }
        } else {
            savedOrig = nullptr;
        }
        return savedOrig;
    }

} // namespace

auto ChainHostImportModuleDynamically(v8::Isolate*                                  isolate,
                                      const v8::HostImportModuleDynamicallyCallback newCallback) noexcept
        -> v8::HostImportModuleDynamicallyCallback {
    static constexpr std::string_view kSig =
            "v8::Isolate::SetHostImportModuleDynamicallyCallback("
            "v8::MaybeLocal<v8::Promise> (*)(v8::Local<v8::Context>, v8::Local<v8::Data>, "
            "v8::Local<v8::Value>, v8::Local<v8::String>, v8::Local<v8::FixedArray>))";
    static constexpr auto kWin =
            "?SetHostImportModuleDynamicallyCallback@Isolate@v8@@QEAAXP6A?AV?$MaybeLocal@VPromise@v8@@@2@"
            "V?$Local@VContext@v8@@@2@V?$Local@VData@v8@@@2@V?$Local@VValue@v8@@@2@"
            "V?$Local@VString@v8@@@2@V?$Local@VFixedArray@v8@@@2@@Z@Z";
    static constexpr auto kNix =
            "_ZN2v87Isolate38SetHostImportModuleDynamicallyCallbackEPFNS_10MaybeLocalINS_7PromiseEEE"
            "NS_5LocalINS_7ContextEEENS4_INS_4DataEEENS4_INS_5ValueEEENS4_INS_6StringEEENS4_INS_10FixedArrayEEEE";
    return InstallAndVerifyIsolateCallback(
            isolate, kSig, kWin, kNix, newCallback, [isolate](v8::HostImportModuleDynamicallyCallback cb) {
                isolate->SetHostImportModuleDynamicallyCallback(cb);
            });
}

auto ChainHostImportModuleWithPhaseDynamically(
        v8::Isolate* isolate, const v8::HostImportModuleWithPhaseDynamicallyCallback newCallback) noexcept
        -> v8::HostImportModuleWithPhaseDynamicallyCallback {
    static constexpr std::string_view kSig =
            "v8::Isolate::SetHostImportModuleWithPhaseDynamicallyCallback("
            "v8::MaybeLocal<v8::Promise> (*)(v8::Local<v8::Context>, v8::Local<v8::Data>, "
            "v8::Local<v8::Value>, v8::Local<v8::String>, v8::ModuleImportPhase, v8::Local<v8::FixedArray>))";
    static constexpr auto kWin =
            "?SetHostImportModuleWithPhaseDynamicallyCallback@Isolate@v8@@QEAAXP6A?AV?$MaybeLocal@VPromise@v8@@@2@"
            "V?$Local@VContext@v8@@@2@V?$Local@VData@v8@@@2@V?$Local@VValue@v8@@@2@"
            "V?$Local@VString@v8@@@2@W4ModuleImportPhase@2@V?$Local@VFixedArray@v8@@@2@@Z@Z";
    static constexpr auto kNix =
            "_ZN2v87Isolate47SetHostImportModuleWithPhaseDynamicallyCallbackEPFNS_10MaybeLocalINS_7PromiseEEE"
            "NS_5LocalINS_7ContextEEENS4_INS_4DataEEENS4_INS_5ValueEEENS4_INS_6StringEEENS_17ModuleImportPhaseE"
            "NS4_INS_10FixedArrayEEEE";
    return InstallAndVerifyIsolateCallback(
            isolate, kSig, kWin, kNix, newCallback, [isolate](v8::HostImportModuleWithPhaseDynamicallyCallback cb) {
                isolate->SetHostImportModuleWithPhaseDynamicallyCallback(cb);
            });
}

auto ChainHostInitializeImportMetaObject(v8::Isolate*                                     isolate,
                                         const v8::HostInitializeImportMetaObjectCallback newCallback) noexcept
        -> v8::HostInitializeImportMetaObjectCallback {
    static constexpr std::string_view kSig =
            "v8::Isolate::SetHostInitializeImportMetaObjectCallback("
            "void (*)(v8::Local<v8::Context>, v8::Local<v8::Module>, v8::Local<v8::Object>))";
    static constexpr auto kWin =
            "?SetHostInitializeImportMetaObjectCallback@Isolate@v8@@QEAAXP6AXV?$Local@VContext@v8@@@2@"
            "V?$Local@VModule@v8@@@2@V?$Local@VObject@v8@@@2@@Z@Z";
    static constexpr auto kNix = "_ZN2v87Isolate41SetHostInitializeImportMetaObjectCallbackEPFvNS_5LocalINS_7ContextEEE"
                                 "NS1_INS_6ModuleEEENS1_INS_6ObjectEEEE";
    return InstallAndVerifyIsolateCallback(
            isolate, kSig, kWin, kNix, newCallback, [isolate](v8::HostInitializeImportMetaObjectCallback cb) {
                isolate->SetHostInitializeImportMetaObjectCallback(cb);
            });
}

} // namespace CloverNT::Core::JsHost
