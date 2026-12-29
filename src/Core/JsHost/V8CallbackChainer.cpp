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

namespace CloverNT::Core::JsHost {
namespace {

#if defined(CloverNT_HEADLESS_MODE)
    template <class R, class C, class... Args>
    [[nodiscard]] auto MemberFnAddress(R (C::*pmf)(Args...)) noexcept -> const std::uint8_t* {
    #if defined(CloverNT_SYSTEM_WINDOWS)
        static_assert(sizeof(pmf) == sizeof(void*));
        const std::uint8_t* addr = nullptr;
        std::memcpy(&addr, &pmf, sizeof(addr));
        return addr;
    #else
        struct ItaniumPmf {
            std::uintptr_t ptr;
            std::ptrdiff_t adj;
        };
        static_assert(sizeof(pmf) == sizeof(ItaniumPmf));
        ItaniumPmf raw{};
        std::memcpy(&raw, &pmf, sizeof(raw));
        return (raw.ptr & 1u) == 0 ? reinterpret_cast<const std::uint8_t*>(raw.ptr) : nullptr;
    #endif
    }
#endif

    [[nodiscard]] auto ResolveExportedSetterAddress([[maybe_unused]] const std::string_view demangledSig,
                                                    [[maybe_unused]] const std::uint8_t*    directAddr) noexcept
            -> const std::uint8_t* {
#if !defined(CloverNT_HEADLESS_MODE)
        return static_cast<const std::uint8_t*>(Shim::Resolve(demangledSig));
#else
        return directAddr;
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
                                         const std::uint8_t*    directAddr,
                                         CallbackFn             newCb,
                                         SetterInvoker&&        invokeSetter) noexcept -> CallbackFn {
        CallbackFn                 savedOrig = nullptr;
        std::optional<std::size_t> probedOffset;
        try {
            (void) GuardHardwareFault([&]() -> Expected<void> {
                const auto* code = ResolveExportedSetterAddress(demangledSig, directAddr);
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
#if defined(CloverNT_HEADLESS_MODE)
    const auto* const direct =
            MemberFnAddress(static_cast<void (v8::Isolate::*)(v8::HostImportModuleDynamicallyCallback)>(
                    &v8::Isolate::SetHostImportModuleDynamicallyCallback));
#else
    constexpr const std::uint8_t* direct = nullptr;
#endif
    return InstallAndVerifyIsolateCallback(
            isolate, kSig, direct, newCallback, [isolate](v8::HostImportModuleDynamicallyCallback cb) {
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
#if defined(CloverNT_HEADLESS_MODE)
    const auto* const direct =
            MemberFnAddress(static_cast<void (v8::Isolate::*)(v8::HostImportModuleWithPhaseDynamicallyCallback)>(
                    &v8::Isolate::SetHostImportModuleWithPhaseDynamicallyCallback));
#else
    constexpr const std::uint8_t* direct = nullptr;
#endif
    return InstallAndVerifyIsolateCallback(
            isolate, kSig, direct, newCallback, [isolate](v8::HostImportModuleWithPhaseDynamicallyCallback cb) {
                isolate->SetHostImportModuleWithPhaseDynamicallyCallback(cb);
            });
}

auto ChainHostInitializeImportMetaObject(v8::Isolate*                                     isolate,
                                         const v8::HostInitializeImportMetaObjectCallback newCallback) noexcept
        -> v8::HostInitializeImportMetaObjectCallback {
    static constexpr std::string_view kSig =
            "v8::Isolate::SetHostInitializeImportMetaObjectCallback("
            "void (*)(v8::Local<v8::Context>, v8::Local<v8::Module>, v8::Local<v8::Object>))";
#if defined(CloverNT_HEADLESS_MODE)
    const auto* const direct =
            MemberFnAddress(static_cast<void (v8::Isolate::*)(v8::HostInitializeImportMetaObjectCallback)>(
                    &v8::Isolate::SetHostInitializeImportMetaObjectCallback));
#else
    constexpr const std::uint8_t* direct = nullptr;
#endif
    return InstallAndVerifyIsolateCallback(
            isolate, kSig, direct, newCallback, [isolate](v8::HostInitializeImportMetaObjectCallback cb) {
                isolate->SetHostInitializeImportMetaObjectCallback(cb);
            });
}

} // namespace CloverNT::Core::JsHost
