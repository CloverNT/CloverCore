#include <CloverNT/API/Exception.hpp>
#include <CloverNT/API/HostEnv.hpp>
#include <CloverNT/API/Plugin/JsPlugin.hpp>
#include <CloverNT/API/Utils/System.hpp>
#if !defined(CloverNT_HEADLESS_MODE)
    #include <CloverNT/API/Shim/Shim.hpp>
#endif
#include <CloverNT/Core/Modules/PluginRuntime/Bridge/EsmLoader.hpp>
#include <CloverNT/Core/Modules/PluginRuntime/Bridge/Support.hpp>
#include <CloverNT/Core/PluginOwner.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <format>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#if defined(CloverNT_SYSTEM_WINDOWS)
    #include <windows.h>
#else
    #include <dlfcn.h>
#endif

namespace CloverNT::Core::Modules::bridge {

namespace {

    struct IsolateLoaderRegistry {
        std::mutex                                   mutex;
        std::unordered_map<v8::Isolate*, EsmLoader*> byIsolate;
    };

    auto loaderRegistry() -> IsolateLoaderRegistry& {
        static auto* const sRegistry = new IsolateLoaderRegistry{};
        return *sRegistry;
    }

    auto findLoader(v8::Isolate* isolate) -> EsmLoader* {
        if (isolate == nullptr) {
            return nullptr;
        }
        auto& [mutex, byIsolate] = loaderRegistry();
        std::lock_guard lock(mutex);
        if (const auto it = byIsolate.find(isolate); it != byIsolate.end()) {
            return it->second;
        }
        return nullptr;
    }

    [[nodiscard]] auto utf8FromPath(const std::filesystem::path& p) -> std::string {
        const auto u8 = p.u8string();
        return {reinterpret_cast<const char*>(u8.data()), u8.size()};
    }

    [[nodiscard]] bool isRegularFile(const std::filesystem::path& p) noexcept {
        std::error_code ec;
        return std::filesystem::is_regular_file(p, ec) && !ec;
    }

    [[nodiscard]] auto stripUtf8Bom(std::string text) -> std::string {
        if (text.size() >= 3 && static_cast<unsigned char>(text[0]) == 0xEF &&
            static_cast<unsigned char>(text[1]) == 0xBB && static_cast<unsigned char>(text[2]) == 0xBF) {
            text.erase(0, 3);
        }
        return text;
    }

    [[nodiscard]] auto stripShebangPreserveLines(std::string_view text) -> std::string {
        std::string out{text};
        if (out.size() >= 2 && out[0] == '#' && out[1] == '!') {
            out[0] = '/';
            out[1] = '/';
        }
        return out;
    }

    [[nodiscard]] auto formatTryCatchDetailed(v8::Isolate*                 isolate,
                                              const v8::Local<v8::Context> context,
                                              const v8::TryCatch&          tryCatch,
                                              const std::string_view       fallbackResource) -> std::string {
        if (!tryCatch.HasCaught()) {
            return "unknown ESM error";
        }
        std::string header;
        if (const auto msg = tryCatch.Message(); !msg.IsEmpty()) {
            const std::string resName = !msg->GetScriptResourceName().IsEmpty()
                                                ? toUtf8(isolate, msg->GetScriptResourceName())
                                                : std::string{fallbackResource};
            const int         line    = msg->GetLineNumber(context).FromMaybe(-1);
            const int         col     = msg->GetStartColumn(context).FromMaybe(-1);
            if (!resName.empty() && line > 0) {
                header = col >= 0 ? std::format("{}:{}:{}", resName, line, col + 1)
                                  : std::format("{}:{}", resName, line);
            }
            v8::Local<v8::String> srcLine;
            if (msg->GetSourceLine(context).ToLocal(&srcLine) && !srcLine.IsEmpty()) {
                if (const auto srcText = toUtf8(isolate, srcLine); !srcText.empty() && srcText.size() <= 240) {
                    header += "\n  " + srcText;
                }
            }
        }
        const std::string detail = describeException(isolate, context, tryCatch);
        if (!header.empty() && detail.find(header.substr(0, header.find('\n'))) == std::string::npos) {
            return header + "\n" + detail;
        }
        return detail;
    }

    [[nodiscard]] auto resolveExportedSetterAddress(const std::string_view demangledSig,
                                                    const char*            winMangled,
                                                    const char*            nixMangled) noexcept -> const std::uint8_t* {
#if !defined(CloverNT_HEADLESS_MODE)
        (void) winMangled;
        (void) nixMangled;
        return static_cast<const std::uint8_t*>(Shim::resolve(demangledSig));
#else
        (void) demangledSig;
    #if defined(CloverNT_SYSTEM_WINDOWS)
        (void) nixMangled;
        if (HMODULE mod = GetModuleHandleW(L"libnode.dll"); mod != nullptr) {
            return reinterpret_cast<const std::uint8_t*>(GetProcAddress(mod, winMangled));
        }
        return nullptr;
    #else
        (void) winMangled;
        return static_cast<const std::uint8_t*>(dlsym(RTLD_DEFAULT, nixMangled));
    #endif
#endif
    }

    [[nodiscard]] auto decodeIsolateCallbackSetterOffset(const std::uint8_t* code) noexcept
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
    auto installAndVerifyIsolateCallback(v8::Isolate*           isolate,
                                         const std::string_view demangledSig,
                                         const char*            winMangled,
                                         const char*            nixMangled,
                                         CallbackFn             newCb,
                                         SetterInvoker&&        invokeSetter) noexcept -> CallbackFn {
        CallbackFn                 savedOrig = nullptr;
        std::optional<std::size_t> probedOffset;
        try {
            (void) guardVeh([&]() -> Expected<void> {
                const auto* code = resolveExportedSetterAddress(demangledSig, winMangled, nixMangled);
                probedOffset     = decodeIsolateCallbackSetterOffset(code);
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
                (void) guardVeh([&]() -> Expected<void> {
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

EsmLoader::EsmLoader(JsRuntime::State& state) : mState(state) {}

EsmLoader::~EsmLoader() {
    clearGraph(mDynamicFallbackGraph);
    clearGraph(mSdkGraph);
    if (mIsolate != nullptr) {
        auto& [mutex, byIsolate] = loaderRegistry();
        std::lock_guard lock(mutex);
        if (const auto it = byIsolate.find(mIsolate); it != byIsolate.end() && it->second == this) {
            byIsolate.erase(it);
        }
    }
}

void EsmLoader::attach(v8::Isolate* isolate, const v8::Local<v8::Context> context) {
    if (isolate == nullptr) {
        return;
    }
    mIsolate = isolate;
    mHostMagicSymbol.Reset(isolate, v8::Symbol::New(isolate, v8Str(isolate, "clovernt.esm.host")));
    populateNodeBuiltins(isolate, context);

    {
        auto& [mutex, byIsolate] = loaderRegistry();
        std::lock_guard lock(mutex);
        byIsolate[isolate] = this;
    }

    installIsolateCallbacks(isolate);
}

void EsmLoader::detach(v8::Isolate* isolate) {
    if (v8::Isolate* targetIsolate = isolate != nullptr ? isolate : mIsolate; targetIsolate != nullptr) {
        restoreIsolateCallbacks(targetIsolate);
        auto& [mutex, byIsolate] = loaderRegistry();
        std::lock_guard lock(mutex);
        if (const auto it = byIsolate.find(targetIsolate); it != byIsolate.end() && it->second == this) {
            byIsolate.erase(it);
        }
    }

    clearGraph(mDynamicFallbackGraph);
    clearGraph(mSdkGraph);
    mById.clear();
    mByIdentityHash.clear();
    mNodeBuiltins.clear();
    mHostMagicSymbol.Reset();
    mIsolate = nullptr;
}

void EsmLoader::abandonOffThread() noexcept {
    if (mIsolate != nullptr) {
        auto& [mutex, byIsolate] = loaderRegistry();
        std::lock_guard lock(mutex);
        if (const auto it = byIsolate.find(mIsolate); it != byIsolate.end() && it->second == this) {
            byIsolate.erase(it);
        }
        mIsolate = nullptr;
    }
}

void EsmLoader::clearGraph(EsmModuleGraph& graph) noexcept {
    for (const auto& [key, entry]: graph.entries) {
        (void) key;
        if (entry) {
            unregisterEntry(*entry);
            entry->namespacePromise.Reset();
            entry->syntheticValue.Reset();
            entry->module.Reset();
        }
    }
    graph.entries.clear();
}

void EsmLoader::populateNodeBuiltins(v8::Isolate* isolate, const v8::Local<v8::Context> context) {
    mNodeBuiltins.clear();
    if (mState.mModuleBuiltin.IsEmpty()) {
        return;
    }
    const v8::TryCatch tryCatch(isolate);
    const auto         modObj = mState.mModuleBuiltin.Get(isolate);
    const auto         arrVal = getProp(context, modObj, "builtinModules");
    if (arrVal.IsEmpty() || !arrVal->IsArray()) {
        return;
    }
    const auto arr = arrVal.As<v8::Array>();
    for (std::uint32_t i = 0; i < arr->Length(); ++i) {
        v8::Local<v8::Value> elem;
        if (arr->Get(context, i).ToLocal(&elem) && elem->IsString()) {
            if (std::string name = toUtf8(isolate, elem); !name.empty()) {
                mNodeBuiltins.insert(name);
                if (name.starts_with("node:")) {
                    mNodeBuiltins.insert(name.substr(5));
                } else {
                    mNodeBuiltins.insert("node:" + name);
                }
            }
        }
    }
}

void EsmLoader::installIsolateCallbacks(v8::Isolate* isolate) {
    static constexpr std::string_view kImportDynSig =
            "v8::Isolate::SetHostImportModuleDynamicallyCallback("
            "v8::MaybeLocal<v8::Promise> (*)(v8::Local<v8::Context>, v8::Local<v8::Data>, "
            "v8::Local<v8::Value>, v8::Local<v8::String>, v8::Local<v8::FixedArray>))";
    static constexpr auto kImportDynWin =
            "?SetHostImportModuleDynamicallyCallback@Isolate@v8@@QEAAXP6A?AV?$MaybeLocal@VPromise@v8@@@2@"
            "V?$Local@VContext@v8@@@2@V?$Local@VData@v8@@@2@V?$Local@VValue@v8@@@2@"
            "V?$Local@VString@v8@@@2@V?$Local@VFixedArray@v8@@@2@@Z@Z";
    static constexpr auto kImportDynNix =
            "_ZN2v87Isolate38SetHostImportModuleDynamicallyCallbackEPFNS_10MaybeLocalINS_7PromiseEEE"
            "NS_5LocalINS_7ContextEEENS4_INS_4DataEEENS4_INS_5ValueEEENS4_INS_6StringEEENS4_INS_10FixedArrayEEEE";

    static constexpr std::string_view kImportWithPhaseSig =
            "v8::Isolate::SetHostImportModuleWithPhaseDynamicallyCallback("
            "v8::MaybeLocal<v8::Promise> (*)(v8::Local<v8::Context>, v8::Local<v8::Data>, "
            "v8::Local<v8::Value>, v8::Local<v8::String>, v8::ModuleImportPhase, v8::Local<v8::FixedArray>))";
    static constexpr auto kImportWithPhaseWin =
            "?SetHostImportModuleWithPhaseDynamicallyCallback@Isolate@v8@@QEAAXP6A?AV?$MaybeLocal@VPromise@v8@@@2@"
            "V?$Local@VContext@v8@@@2@V?$Local@VData@v8@@@2@V?$Local@VValue@v8@@@2@"
            "V?$Local@VString@v8@@@2@W4ModuleImportPhase@2@V?$Local@VFixedArray@v8@@@2@@Z@Z";
    static constexpr auto kImportWithPhaseNix =
            "_ZN2v87Isolate47SetHostImportModuleWithPhaseDynamicallyCallbackEPFNS_10MaybeLocalINS_7PromiseEEE"
            "NS_5LocalINS_7ContextEEENS4_INS_4DataEEENS4_INS_5ValueEEENS4_INS_6StringEEENS_17ModuleImportPhaseE"
            "NS4_INS_10FixedArrayEEEE";

    static constexpr std::string_view kImportMetaSig =
            "v8::Isolate::SetHostInitializeImportMetaObjectCallback("
            "void (*)(v8::Local<v8::Context>, v8::Local<v8::Module>, v8::Local<v8::Object>))";
    static constexpr auto kImportMetaWin =
            "?SetHostInitializeImportMetaObjectCallback@Isolate@v8@@QEAAXP6AXV?$Local@VContext@v8@@@2@"
            "V?$Local@VModule@v8@@@2@V?$Local@VObject@v8@@@2@@Z@Z";
    static constexpr auto kImportMetaNix =
            "_ZN2v87Isolate41SetHostInitializeImportMetaObjectCallbackEPFvNS_5LocalINS_7ContextEEE"
            "NS1_INS_6ModuleEEENS1_INS_6ObjectEEEE";

    mOrigImportDynamically   = installAndVerifyIsolateCallback(isolate,
                                                               kImportDynSig,
                                                               kImportDynWin,
                                                               kImportDynNix,
                                                               &EsmLoader::onHostImportModuleDynamically,
                                                               [isolate](v8::HostImportModuleDynamicallyCallback cb) {
                                                                 isolate->SetHostImportModuleDynamicallyCallback(cb);
                                                               });
    mImportCallbackInstalled = true;

    mOrigImportWithPhaseDynamically =
            installAndVerifyIsolateCallback(isolate,
                                            kImportWithPhaseSig,
                                            kImportWithPhaseWin,
                                            kImportWithPhaseNix,
                                            &EsmLoader::onHostImportModuleWithPhaseDynamically,
                                            [isolate](v8::HostImportModuleWithPhaseDynamicallyCallback cb) {
                                                isolate->SetHostImportModuleWithPhaseDynamicallyCallback(cb);
                                            });
    mImportWithPhaseCallbackInstalled = true;

    mOrigInitImportMeta = installAndVerifyIsolateCallback(isolate,
                                                          kImportMetaSig,
                                                          kImportMetaWin,
                                                          kImportMetaNix,
                                                          &EsmLoader::onHostInitializeImportMetaObject,
                                                          [isolate](v8::HostInitializeImportMetaObjectCallback cb) {
                                                              isolate->SetHostInitializeImportMetaObjectCallback(cb);
                                                          });
    mImportMetaCallbackInstalled = true;
}

void EsmLoader::restoreIsolateCallbacks(v8::Isolate* isolate) noexcept {
    if (isolate == nullptr) {
        return;
    }
    if (mImportCallbackInstalled) {
        if (mOrigImportDynamically != nullptr) {
            isolate->SetHostImportModuleDynamicallyCallback(mOrigImportDynamically);
        }
        mOrigImportDynamically   = nullptr;
        mImportCallbackInstalled = false;
    }
    if (mImportWithPhaseCallbackInstalled) {
        if (mOrigImportWithPhaseDynamically != nullptr) {
            isolate->SetHostImportModuleWithPhaseDynamicallyCallback(mOrigImportWithPhaseDynamically);
        }
        mOrigImportWithPhaseDynamically   = nullptr;
        mImportWithPhaseCallbackInstalled = false;
    }
    if (mImportMetaCallbackInstalled) {
        if (mOrigInitImportMeta != nullptr) {
            isolate->SetHostInitializeImportMetaObjectCallback(mOrigInitImportMeta);
        }
        mOrigInitImportMeta          = nullptr;
        mImportMetaCallbackInstalled = false;
    }
}

bool EsmLoader::isNodeBuiltin(const std::string_view name) const {
    return mNodeBuiltins.contains(std::string{name});
}

auto EsmLoader::findByModule(v8::Isolate* isolate, const v8::Local<v8::Module> mod) const -> EsmModuleEntry* {
    if (mod.IsEmpty()) {
        return nullptr;
    }
    const int hash             = mod->GetIdentityHash();
    const auto [first, second] = mByIdentityHash.equal_range(hash);
    for (auto it = first; it != second; ++it) {
        if (it->second != nullptr && !it->second->module.IsEmpty() && it->second->module.Get(isolate) == mod) {
            return it->second;
        }
    }
    return nullptr;
}

auto EsmLoader::findById(const std::uint64_t id) const -> EsmModuleEntry* {
    if (const auto it = mById.find(id); it != mById.end()) {
        return it->second;
    }
    return nullptr;
}

void EsmLoader::registerEntry(v8::Isolate* isolate, EsmModuleEntry& entry) {
    mById[entry.id] = &entry;
    if (!entry.module.IsEmpty()) {
        entry.identityHash = entry.module.Get(isolate)->GetIdentityHash();
        mByIdentityHash.emplace(entry.identityHash, &entry);
    }
}

void EsmLoader::unregisterEntry(const EsmModuleEntry& entry) noexcept {
    mById.erase(entry.id);
    if (entry.identityHash != 0) {
        const auto [first, second] = mByIdentityHash.equal_range(entry.identityHash);
        for (auto it = first; it != second; ++it) {
            if (it->second == &entry) {
                mByIdentityHash.erase(it);
                break;
            }
        }
    }
}

auto EsmLoader::buildHostDefinedOptions(v8::Isolate* isolate, const std::uint64_t moduleId) const
        -> v8::Local<v8::PrimitiveArray> {
    const auto opts = v8::PrimitiveArray::New(isolate, 2);
    if (!mHostMagicSymbol.IsEmpty()) {
        opts->Set(isolate, 0, mHostMagicSymbol.Get(isolate));
    }
    opts->Set(isolate, 1, v8::Number::New(isolate, static_cast<double>(moduleId)));
    return opts;
}

auto EsmLoader::findOwnerRecordForPath(const std::filesystem::path& filePath,
                                       std::filesystem::path*       outPluginDir,
                                       std::optional<std::string>*  outManifestFmt) const
        -> JsRuntime::State::JsPluginRecord* {
    if (filePath.empty()) {
        return nullptr;
    }
    std::lock_guard lock(mState.mMutex);
    if (!mState.mCoreDir.empty() && Utils::System::IsPathInside(filePath, mState.mCoreDir)) {
        return nullptr;
    }

    if (mState.mLoadingRecord != nullptr && Utils::System::IsPathInside(filePath, mState.mLoadingRecord->directory)) {
        if (outPluginDir != nullptr) {
            *outPluginDir = mState.mLoadingRecord->directory;
        }
        if (outManifestFmt != nullptr) {
            *outManifestFmt = mState.mLoadingRecord->format;
        }
        return mState.mLoadingRecord;
    }

    // Check currently loading / active owner stack first
    if (!mState.mActiveOwnerStack.empty()) {
        const auto& activeKey = mState.mActiveOwnerStack.back();
        if (const auto recIt = mState.mRecords.find(activeKey);
            recIt != mState.mRecords.end() && recIt->second &&
            Utils::System::IsPathInside(filePath, recIt->second->directory)) {
            if (outPluginDir != nullptr) {
                *outPluginDir = recIt->second->directory;
            }
            if (outManifestFmt != nullptr) {
                *outManifestFmt = recIt->second->format;
            }
            return recIt->second.get();
        }
    }

    for (const auto& [key, rec]: mState.mRecords) {
        (void) key;
        if (rec && Utils::System::IsPathInside(filePath, rec->directory)) {
            if (outPluginDir != nullptr) {
                *outPluginDir = rec->directory;
            }
            if (outManifestFmt != nullptr) {
                *outManifestFmt = rec->format;
            }
            return rec.get();
        }
    }

    for (const auto& plugin: mState.mQueue) {
        if (plugin && Utils::System::IsPathInside(filePath, plugin->directory())) {
            if (outPluginDir != nullptr) {
                *outPluginDir = plugin->directory();
            }
            if (outManifestFmt != nullptr) {
                *outManifestFmt = plugin->manifest().format;
            }
            break;
        }
    }
    return nullptr;
}

auto EsmLoader::isTypelessJsCjs(v8::Isolate*                 isolate,
                                const v8::Local<v8::Context> context,
                                const std::filesystem::path& filePath,
                                const std::string_view       sourceText) const -> bool {
    const std::string          cjsBody = stripShebangPreserveLines(sourceText);
    const v8::ScriptOrigin     origin(v8Str(isolate, utf8FromPath(filePath)));
    v8::ScriptCompiler::Source source(v8Str(isolate, cjsBody), origin);

    v8::Local<v8::String> params[5] = {
            v8::String::NewFromUtf8Literal(isolate, "exports"),
            v8::String::NewFromUtf8Literal(isolate, "require"),
            v8::String::NewFromUtf8Literal(isolate, "module"),
            v8::String::NewFromUtf8Literal(isolate, "__filename"),
            v8::String::NewFromUtf8Literal(isolate, "__dirname"),
    };

    const v8::TryCatch      tryCatch(isolate);
    v8::Local<v8::Function> compiledFn;
    return v8::ScriptCompiler::CompileFunction(context, &source, 5, params).ToLocal(&compiledFn) &&
           !compiledFn.IsEmpty();
}

auto EsmLoader::requireFromReferrer(v8::Isolate*                 isolate,
                                    const v8::Local<v8::Context> context,
                                    const std::filesystem::path& referrerPath,
                                    const std::string_view       request) const -> v8::MaybeLocal<v8::Value> {
    if (mState.mModuleBuiltin.IsEmpty()) {
        return {};
    }
    const auto modObj           = mState.mModuleBuiltin.Get(isolate);
    const auto createRequireVal = getProp(context, modObj, "createRequire");
    if (createRequireVal.IsEmpty() || !createRequireVal->IsFunction()) {
        return {};
    }
    const std::filesystem::path anchor =
            !referrerPath.empty()
                    ? referrerPath
                    : ((mState.mCoreDir.empty() ? std::filesystem::current_path() : mState.mCoreDir) / "clover.json");

    v8::Local<v8::Value> anchorArg = v8Str(isolate, utf8FromPath(anchor));
    v8::Local<v8::Value> reqFnVal;
    if (!createRequireVal.As<v8::Function>()->Call(context, modObj, 1, &anchorArg).ToLocal(&reqFnVal) ||
        !reqFnVal->IsFunction()) {
        return {};
    }
    v8::Local<v8::Value> reqArg = v8Str(isolate, request);
    return reqFnVal.As<v8::Function>()->Call(context, context->Global(), 1, &reqArg);
}

auto EsmLoader::getOrCreateSourceModule(v8::Isolate*                 isolate,
                                        const v8::Local<v8::Context> context,
                                        const std::filesystem::path& filePath,
                                        const std::string&           url,
                                        const std::string_view       preloadedSource,
                                        const bool                   hasPreloadedSource,
                                        EsmModuleGraph&              graph,
                                        const std::string_view       ownerKey,
                                        const bool                   isSdk) -> Expected<EsmModuleEntry*> {
    if (const auto existing = graph.entries.find(url); existing != graph.entries.end() && existing->second) {
        return existing->second.get();
    }
    if (!isRegularFile(filePath)) {
        return jsError("ERR_MODULE_NOT_FOUND: Cannot find module '" + utf8FromPath(filePath) + "'",
                       CommonErrorCode::NotFound);
    }

    const std::string sourceText =
            hasPreloadedSource ? std::string{preloadedSource} : stripUtf8Bom(readFileUtf8(filePath));
    const std::uint64_t modId    = mNextModuleId++;
    const auto          hostOpts = buildHostDefinedOptions(isolate, modId);

    const v8::ScriptOrigin     origin(v8Str(isolate, url),
                                      0,
                                      0,
                                      false,
                                      -1,
                                      v8::Local<v8::Value>{},
                                      false,
                                      false,
                                      /*is_module=*/true,
                                      hostOpts);
    v8::ScriptCompiler::Source source(v8Str(isolate, sourceText), origin);

    const v8::TryCatch    tryCatch(isolate);
    v8::Local<v8::Module> compiled;
    if (!v8::ScriptCompiler::CompileModule(isolate, &source).ToLocal(&compiled) || compiled.IsEmpty()) {
        const std::string err = formatTryCatchDetailed(isolate, context, tryCatch, url);
        return jsError(err, CommonErrorCode::CallbackFailed);
    }

    auto entry        = std::make_unique<EsmModuleEntry>();
    entry->id         = modId;
    entry->cacheKey   = url;
    entry->url        = url;
    entry->filePath   = filePath;
    entry->ownerKey   = std::string{ownerKey};
    entry->ownerGraph = isSdk ? nullptr : &graph;
    entry->isSdk      = isSdk;
    entry->module.Reset(isolate, compiled);

    auto* rawPtr = entry.get();
    registerEntry(isolate, *rawPtr);
    graph.entries.emplace(url, std::move(entry));
    return rawPtr;
}

auto EsmLoader::getOrCreateJsonModule(v8::Isolate*                 isolate,
                                      const v8::Local<v8::Context> context,
                                      const std::filesystem::path& filePath,
                                      const std::string&           url,
                                      EsmModuleGraph&              graph,
                                      const std::string_view       ownerKey,
                                      const bool                   isSdk) -> Expected<EsmModuleEntry*> {
    const std::string cacheKey = "json::" + url;
    if (const auto existing = graph.entries.find(cacheKey); existing != graph.entries.end() && existing->second) {
        return existing->second.get();
    }
    if (!isRegularFile(filePath)) {
        return jsError("ERR_MODULE_NOT_FOUND: Cannot find JSON module '" + utf8FromPath(filePath) + "'",
                       CommonErrorCode::NotFound);
    }

    const std::string    rawJson = stripUtf8Bom(readFileUtf8(filePath));
    const v8::TryCatch   tryCatch(isolate);
    v8::Local<v8::Value> parsed;
    if (!v8::JSON::Parse(context, v8Str(isolate, rawJson)).ToLocal(&parsed)) {
        const std::string err = formatTryCatchDetailed(isolate, context, tryCatch, url);
        return jsError(err, CommonErrorCode::CallbackFailed);
    }

    v8::Local<v8::String> exportNames[1] = {v8::String::NewFromUtf8Literal(isolate, "default")};
    const auto synth = v8::Module::CreateSyntheticModule(isolate,
                                                         v8Str(isolate, url),
                                                         v8::MemorySpan<const v8::Local<v8::String>>(exportNames, 1),
                                                         &EsmLoader::onEvaluateSyntheticModule);

    auto entry             = std::make_unique<EsmModuleEntry>();
    entry->id              = mNextModuleId++;
    entry->cacheKey        = cacheKey;
    entry->url             = url;
    entry->filePath        = filePath;
    entry->ownerKey        = std::string{ownerKey};
    entry->ownerGraph      = isSdk ? nullptr : &graph;
    entry->isSdk           = isSdk;
    entry->isSynthetic     = true;
    entry->isJsonSynthetic = true;
    entry->syntheticExports.emplace_back("default");
    entry->syntheticValue.Reset(isolate, parsed);
    entry->module.Reset(isolate, synth);

    auto* rawPtr = entry.get();
    registerEntry(isolate, *rawPtr);
    graph.entries.emplace(cacheKey, std::move(entry));
    return rawPtr;
}

auto EsmLoader::getOrCreateCjsSyntheticModule(v8::Isolate*                 isolate,
                                              const v8::Local<v8::Context> context,
                                              const std::filesystem::path& referrerPath,
                                              const EsmResolvedTarget&     resolved,
                                              EsmModuleGraph&              graph,
                                              const std::string_view       ownerKey,
                                              const bool                   isSdk) -> Expected<EsmModuleEntry*> {
    const std::string cacheKey = "cjs::" + resolved.url;
    if (const auto existing = graph.entries.find(cacheKey); existing != graph.entries.end() && existing->second) {
        return existing->second.get();
    }

    const v8::TryCatch   reqCatch(isolate);
    v8::Local<v8::Value> cjsExports;
    if (!requireFromReferrer(isolate, context, referrerPath, resolved.cjsRequest).ToLocal(&cjsExports)) {
        const std::string err = formatTryCatchDetailed(isolate, context, reqCatch, resolved.cjsRequest);
        return jsError(err, CommonErrorCode::CallbackFailed);
    }

    std::vector<std::string>        names{"default"};
    std::unordered_set<std::string> seen{"default"};
    if (!cjsExports.IsEmpty() && cjsExports->IsObject()) {
        const auto           obj    = cjsExports.As<v8::Object>();
        constexpr auto       filter = static_cast<v8::PropertyFilter>(v8::ONLY_ENUMERABLE | v8::SKIP_SYMBOLS);
        v8::Local<v8::Array> propNames;
        if (obj->GetOwnPropertyNames(context, filter).ToLocal(&propNames)) {
            const std::uint32_t len = propNames->Length();
            names.reserve(static_cast<std::size_t>(len) + 1);
            for (std::uint32_t i = 0; i < len; ++i) {
                v8::Local<v8::Value> kVal;
                if (propNames->Get(context, i).ToLocal(&kVal) && kVal->IsString()) {
                    std::string k = toUtf8(isolate, kVal);
                    if (!k.empty() && seen.insert(k).second) {
                        names.push_back(std::move(k));
                    }
                }
            }
        }
    }

    std::vector<v8::Local<v8::String>> v8ExportNames;
    v8ExportNames.reserve(names.size());
    for (const auto& name: names) {
        v8ExportNames.push_back(v8Str(isolate, name));
    }

    const auto synth = v8::Module::CreateSyntheticModule(
            isolate,
            v8Str(isolate, resolved.url),
            v8::MemorySpan<const v8::Local<v8::String>>(v8ExportNames.data(), v8ExportNames.size()),
            &EsmLoader::onEvaluateSyntheticModule);

    auto entry              = std::make_unique<EsmModuleEntry>();
    entry->id               = mNextModuleId++;
    entry->cacheKey         = cacheKey;
    entry->url              = resolved.url;
    entry->filePath         = resolved.filePath;
    entry->ownerKey         = std::string{ownerKey};
    entry->ownerGraph       = isSdk ? nullptr : &graph;
    entry->isSdk            = isSdk;
    entry->isSynthetic      = true;
    entry->isJsonSynthetic  = false;
    entry->syntheticExports = std::move(names);
    entry->syntheticValue.Reset(isolate, cjsExports);
    entry->module.Reset(isolate, synth);

    auto* rawPtr = entry.get();
    registerEntry(isolate, *rawPtr);
    graph.entries.emplace(cacheKey, std::move(entry));
    return rawPtr;
}

auto EsmLoader::resolveAndMaterialize(v8::Isolate*                 isolate,
                                      const v8::Local<v8::Context> context,
                                      const std::string_view       specifier,
                                      const ImportAttributeCheck&  attrCheck,
                                      const std::filesystem::path& referrerPath,
                                      const std::string&           referrerUrl,
                                      EsmModuleGraph*              preferredPluginGraph,
                                      const std::string_view       preferredOwnerKey) -> Expected<EsmModuleEntry*> {
    if (!attrCheck.ok) {
        return jsError(attrCheck.errorMessage, CommonErrorCode::InvalidArgument);
    }

    std::filesystem::path      pluginDir;
    std::optional<std::string> manifestFmt;
    auto*                      ownerRec = findOwnerRecordForPath(referrerPath, &pluginDir, &manifestFmt);
    if (preferredPluginGraph == nullptr && ownerRec != nullptr && ownerRec->esmGraph) {
        preferredPluginGraph = ownerRec->esmGraph.get();
    }
    const std::string resolvedOwnerKey = !preferredOwnerKey.empty() ? std::string{preferredOwnerKey}
                                         : ownerRec != nullptr      ? ownerRec->key
                                                                    : std::string{};

    const EsmResolveOptions resolveOpts{
            .referrerPath   = referrerPath,
            .referrerUrl    = referrerUrl,
            .coreDir        = mState.mCoreDir,
            .pluginDir      = pluginDir,
            .manifestFormat = manifestFmt,
            .isHeadless     = Host::isHeadless(),
            .isNodeBuiltin  = [this](const std::string_view s) { return isNodeBuiltin(s); },
    };

    const auto resolved = EsmResolver::resolve(specifier, resolveOpts);
    if (!resolved) {
        return unexpected(resolved.error());
    }

    if (resolved->format == EsmModuleFormat::Json && !attrCheck.wantsJson) {
        return jsError("ERR_IMPORT_ATTRIBUTE_MISSING: Module \"" + resolved->url +
                               "\" needs an import attribute of \"type: json\"",
                       CommonErrorCode::InvalidArgument);
    }
    if (resolved->format != EsmModuleFormat::Json && attrCheck.wantsJson) {
        return jsError("ERR_IMPORT_ATTRIBUTE_TYPE_INCOMPATIBLE: Module \"" + resolved->url +
                               "\" is not of type \"json\"",
                       CommonErrorCode::InvalidArgument);
    }

    if (resolved->kind == EsmResolvedKind::SdkFile) {
        return getOrCreateSourceModule(
                isolate, context, resolved->filePath, resolved->url, {}, false, mSdkGraph, {}, /*isSdk=*/true);
    }

    const bool intoSdkGraph = preferredPluginGraph == nullptr && referrerPath.empty() == false &&
                              !mState.mCoreDir.empty() && Utils::System::IsPathInside(referrerPath, mState.mCoreDir);
    EsmModuleGraph& targetGraph =
            intoSdkGraph ? mSdkGraph
                         : (preferredPluginGraph != nullptr ? *preferredPluginGraph : mDynamicFallbackGraph);

    if (resolved->kind == EsmResolvedKind::BuiltinOrCjs) {
        return getOrCreateCjsSyntheticModule(
                isolate, context, referrerPath, *resolved, targetGraph, resolvedOwnerKey, intoSdkGraph);
    }

    if (resolved->format == EsmModuleFormat::Json) {
        return getOrCreateJsonModule(
                isolate, context, resolved->filePath, resolved->url, targetGraph, resolvedOwnerKey, intoSdkGraph);
    }

    if (resolved->format == EsmModuleFormat::Unknown) {
        const std::string src = stripUtf8Bom(readFileUtf8(resolved->filePath));
        if (isTypelessJsCjs(isolate, context, resolved->filePath, src)) {
            EsmResolvedTarget asCjs{
                    .kind       = EsmResolvedKind::BuiltinOrCjs,
                    .format     = EsmModuleFormat::Cjs,
                    .filePath   = resolved->filePath,
                    .url        = EsmResolver::pathToFileUrl(resolved->filePath),
                    .cjsRequest = utf8FromPath(resolved->filePath),
            };
            return getOrCreateCjsSyntheticModule(
                    isolate, context, referrerPath, asCjs, targetGraph, resolvedOwnerKey, intoSdkGraph);
        }
        return getOrCreateSourceModule(isolate,
                                       context,
                                       resolved->filePath,
                                       resolved->url,
                                       src,
                                       /*hasPreloadedSource=*/true,
                                       targetGraph,
                                       resolvedOwnerKey,
                                       intoSdkGraph);
    }

    return getOrCreateSourceModule(isolate,
                                   context,
                                   resolved->filePath,
                                   resolved->url,
                                   {},
                                   /*hasPreloadedSource=*/false,
                                   targetGraph,
                                   resolvedOwnerKey,
                                   intoSdkGraph);
}

auto EsmLoader::instantiateAndEvaluate(v8::Isolate*                 isolate,
                                       const v8::Local<v8::Context> context,
                                       EsmModuleEntry& entry) -> Expected<JsRuntime::State::ModuleLoadOutcome> {
    const auto mod = entry.module.Get(isolate);
    if (mod.IsEmpty()) {
        return jsError("ESM module handle is empty", CommonErrorCode::OperationFailed);
    }

    if (mod->GetStatus() == v8::Module::kUninstantiated) {
        const v8::TryCatch instCatch(isolate);
        if (!mod->InstantiateModule(context, &EsmLoader::onResolveModule).FromMaybe(false)) {
            const std::string err = formatTryCatchDetailed(isolate, context, instCatch, entry.url);
            return jsError(err, CommonErrorCode::CallbackFailed);
        }
    }

    const auto status = mod->GetStatus();
    if (status == v8::Module::kEvaluated) {
        return JsRuntime::State::ModuleLoadOutcome{
                .isAsync = false,
                .exports = mod->GetModuleNamespace(),
                .promise = {},
        };
    }
    if (status == v8::Module::kErrored) {
        const auto        exc = mod->GetException();
        const std::string msg = extractValueErrorMessage(isolate, context, exc);
        return jsError(msg.empty() ? "ESM module is in errored state" : msg, CommonErrorCode::CallbackFailed);
    }
    if (status == v8::Module::kEvaluating) {
        if (!entry.namespacePromise.IsEmpty()) {
            return JsRuntime::State::ModuleLoadOutcome{
                    .isAsync = true,
                    .exports = {},
                    .promise = entry.namespacePromise.Get(isolate),
            };
        }
        return JsRuntime::State::ModuleLoadOutcome{
                .isAsync = false,
                .exports = mod->GetModuleNamespace(),
                .promise = {},
        };
    }

    const v8::TryCatch   evalCatch(isolate);
    v8::Local<v8::Value> evalVal;
    if (!mod->Evaluate(context).ToLocal(&evalVal) || !evalVal->IsPromise()) {
        const std::string err = formatTryCatchDetailed(isolate, context, evalCatch, entry.url);
        return jsError(err, CommonErrorCode::CallbackFailed);
    }

    const auto evalPromise = evalVal.As<v8::Promise>();
    isolate->PerformMicrotaskCheckpoint();

    if (evalPromise->State() == v8::Promise::kFulfilled) {
        return JsRuntime::State::ModuleLoadOutcome{
                .isAsync = false,
                .exports = mod->GetModuleNamespace(),
                .promise = {},
        };
    }
    if (evalPromise->State() == v8::Promise::kRejected) {
        const auto        reason = evalPromise->Result();
        const std::string msg    = extractValueErrorMessage(isolate, context, reason);
        return jsError(msg.empty() ? "ESM evaluation rejected" : msg, CommonErrorCode::CallbackFailed);
    }

    v8::Local<v8::Promise::Resolver> nsResolver;
    if (!v8::Promise::Resolver::New(context).ToLocal(&nsResolver)) {
        return jsError("failed to allocate namespace Promise::Resolver", CommonErrorCode::OperationFailed);
    }

    const auto cbData = v8::Array::New(isolate, 3);
    (void) cbData->Set(context, 0, v8::External::New(isolate, mState.selfCell()));
    (void) cbData->Set(context, 1, v8::BigInt::NewFromUnsigned(isolate, entry.id));
    (void) cbData->Set(context, 2, nsResolver);

    const auto onOk  = makeFn(context, &EsmLoader::onAsyncEvalFulfilled, cbData);
    const auto onErr = makeFn(context, &EsmLoader::onAsyncEvalRejected, cbData);
    (void) evalPromise->Then(context, onOk, onErr);

    const auto nsPromise = nsResolver->GetPromise();
    entry.namespacePromise.Reset(isolate, nsPromise);
    return JsRuntime::State::ModuleLoadOutcome{
            .isAsync = true,
            .exports = {},
            .promise = nsPromise,
    };
}

auto EsmLoader::loadPluginEntry(const v8::Local<v8::Context>      context,
                                const std::filesystem::path&      entryPath,
                                JsRuntime::State::JsPluginRecord& record)
        -> Expected<JsRuntime::State::ModuleLoadOutcome> {
    v8::Isolate* const isolate = mIsolate != nullptr ? mIsolate : v8::Isolate::GetCurrent();
    if (isolate == nullptr) {
        return jsError("V8 Isolate is not attached", CommonErrorCode::Inactive);
    }

    std::error_code       ec;
    std::filesystem::path normPath = std::filesystem::absolute(entryPath, ec);
    if (ec) {
        normPath = entryPath;
    }
    normPath = normPath.lexically_normal();
    if (!isRegularFile(normPath)) {
        return jsError("ERR_MODULE_NOT_FOUND: Entry file does not exist: " + utf8FromPath(normPath),
                       CommonErrorCode::NotFound);
    }

    if (!record.esmGraph) {
        record.esmGraph = std::make_unique<EsmModuleGraph>();
    }

    const std::optional<std::string_view> manifestFmt =
            record.format ? std::optional<std::string_view>{*record.format} : std::nullopt;
    const auto declaredFmt = EsmResolver::detectDeclaredFormat(normPath, record.directory, manifestFmt);
    const auto pathStr     = utf8FromPath(normPath);

    if (declaredFmt == EsmModuleFormat::Cjs || declaredFmt == EsmModuleFormat::Addon) {
        const v8::TryCatch   reqCatch(isolate);
        v8::Local<v8::Value> exports;
        if (!mState.requireModule(context, pathStr).ToLocal(&exports)) {
            const std::string detail = formatTryCatchDetailed(isolate, context, reqCatch, pathStr);
            JsRuntime::State::logger().error("Module '{}' failed to load: {}", pathStr, detail);
            return jsError(reqCatch.HasCaught() ? extractExceptionMessage(isolate, context, reqCatch)
                                                : "CommonJS require failed",
                           CommonErrorCode::CallbackFailed);
        }
        return JsRuntime::State::ModuleLoadOutcome{.isAsync = false, .exports = exports, .promise = {}};
    }

    if (declaredFmt == EsmModuleFormat::Json) {
        const v8::TryCatch   jsonCatch(isolate);
        v8::Local<v8::Value> parsed;
        if (!v8::JSON::Parse(context, v8Str(isolate, stripUtf8Bom(readFileUtf8(normPath)))).ToLocal(&parsed)) {
            return jsError(formatTryCatchDetailed(isolate, context, jsonCatch, pathStr),
                           CommonErrorCode::CallbackFailed);
        }
        return JsRuntime::State::ModuleLoadOutcome{.isAsync = false, .exports = parsed, .promise = {}};
    }

    const std::string url = EsmResolver::pathToFileUrl(normPath);
    std::string       preloadedSrc;
    bool              hasPreloaded = false;

    if (declaredFmt == EsmModuleFormat::Unknown) {
        preloadedSrc = stripUtf8Bom(readFileUtf8(normPath));
        hasPreloaded = true;
        if (isTypelessJsCjs(isolate, context, normPath, preloadedSrc)) {
            const v8::TryCatch   reqCatch(isolate);
            v8::Local<v8::Value> exports;
            if (!mState.requireModule(context, pathStr).ToLocal(&exports)) {
                const std::string detail = formatTryCatchDetailed(isolate, context, reqCatch, pathStr);
                JsRuntime::State::logger().error("Module '{}' failed to load: {}", pathStr, detail);
                return jsError(reqCatch.HasCaught() ? extractExceptionMessage(isolate, context, reqCatch)
                                                    : "CommonJS require failed",
                               CommonErrorCode::CallbackFailed);
            }
            return JsRuntime::State::ModuleLoadOutcome{.isAsync = false, .exports = exports, .promise = {}};
        }
    }

    const auto entry = getOrCreateSourceModule(
            isolate, context, normPath, url, preloadedSrc, hasPreloaded, *record.esmGraph, record.key, /*isSdk=*/false);
    if (!entry) {
        JsRuntime::State::logger().error("Module '{}' failed to compile: {}", pathStr, entry.error().message);
        return unexpected(entry.error());
    }

    auto outcome = instantiateAndEvaluate(isolate, context, **entry);
    if (!outcome) {
        JsRuntime::State::logger().error("Module '{}' ESM evaluation failed: {}", pathStr, outcome.error().message);
    }
    return outcome;
}

auto EsmLoader::loadSdkBuiltinSync(const v8::Local<v8::Context> context, const std::string_view specifier)
        -> v8::MaybeLocal<v8::Value> {
    v8::Isolate* const isolate = mIsolate != nullptr ? mIsolate : v8::Isolate::GetCurrent();
    if (isolate == nullptr) {
        return {};
    }
    const auto sdkPath = EsmResolver::resolveBuiltinToDiskPath(mState.mCoreDir, specifier, Host::isHeadless());
    if (sdkPath.empty()) {
        return {};
    }
    const std::string url   = EsmResolver::pathToFileUrl(sdkPath);
    const auto        entry = getOrCreateSourceModule(
            isolate, context, sdkPath, url, {}, /*hasPreloadedSource=*/false, mSdkGraph, {}, /*isSdk=*/true);
    if (!entry) {
        isolate->ThrowException(v8::Exception::Error(v8Str(isolate, entry.error().message)));
        return {};
    }
    const auto outcome = instantiateAndEvaluate(isolate, context, **entry);
    if (!outcome) {
        isolate->ThrowException(v8::Exception::Error(v8Str(isolate, outcome.error().message)));
        return {};
    }
    if (outcome->isAsync) {
        isolate->ThrowException(v8::Exception::Error(
                v8Str(isolate, "ERR_REQUIRE_ASYNC_MODULE: Builtin SDK module unexpectedly suspended on await")));
        return {};
    }
    return outcome->exports;
}

auto EsmLoader::inspectImportAttributes(v8::Isolate* isolate, const v8::Local<v8::FixedArray> attrs, const int stride)
        -> ImportAttributeCheck {
    ImportAttributeCheck res{};
    if (attrs.IsEmpty() || attrs->Length() == 0 || stride < 2) {
        return res;
    }
    const int len = attrs->Length();
    for (int i = 0; i + 1 < len; i += stride) {
        const auto kData = attrs->Get(i);
        const auto vData = attrs->Get(i + 1);
        if (kData.IsEmpty() || vData.IsEmpty() || !kData->IsValue() || !vData->IsValue()) {
            continue;
        }
        const std::string key = toUtf8(isolate, kData.As<v8::Value>());
        const std::string val = toUtf8(isolate, vData.As<v8::Value>());
        if (key != "type") {
            res.ok           = false;
            res.errorMessage = "ERR_IMPORT_ATTRIBUTE_UNSUPPORTED: Import attribute \"" + key + "\" is not supported";
            return res;
        }
        if (val != "json") {
            res.ok = false;
            res.errorMessage =
                    "ERR_IMPORT_ATTRIBUTE_UNSUPPORTED: Import attribute type \"" + val + "\" is not supported";
            return res;
        }
        res.wantsJson = true;
    }
    return res;
}

auto EsmLoader::onResolveModule(const v8::Local<v8::Context>    context,
                                const v8::Local<v8::String>     specifier,
                                const v8::Local<v8::FixedArray> importAttributes,
                                const v8::Local<v8::Module>     referrer) -> v8::MaybeLocal<v8::Module> {
    v8::Isolate* const isolate = v8::Isolate::GetCurrent();
    auto* const        loader  = findLoader(isolate);
    if (loader == nullptr) {
        isolate->ThrowException(v8::Exception::Error(v8Str(isolate, "CloverNT EsmLoader is not active")));
        return {};
    }

    const auto* refEntry = loader->findByModule(isolate, referrer);
    if (refEntry == nullptr) {
        isolate->ThrowException(v8::Exception::Error(v8Str(isolate, "Unknown referrer module in EsmLoader")));
        return {};
    }

    const auto        attrCheck = inspectImportAttributes(isolate, importAttributes, /*stride=*/3);
    const std::string specStr   = toUtf8(isolate, specifier);

    const auto resolvedEntry = loader->resolveAndMaterialize(isolate,
                                                             context,
                                                             specStr,
                                                             attrCheck,
                                                             refEntry->filePath,
                                                             refEntry->url,
                                                             refEntry->ownerGraph,
                                                             refEntry->ownerKey);
    if (!resolvedEntry) {
        const auto& msg = resolvedEntry.error().message;
        if (msg.starts_with("ERR_IMPORT_ATTRIBUTE_")) {
            isolate->ThrowException(v8::Exception::TypeError(v8Str(isolate, msg)));
        } else {
            isolate->ThrowException(v8::Exception::Error(v8Str(isolate, msg)));
        }
        return {};
    }
    return (*resolvedEntry)->module.Get(isolate);
}

auto EsmLoader::onEvaluateSyntheticModule(const v8::Local<v8::Context> context, const v8::Local<v8::Module> module)
        -> v8::MaybeLocal<v8::Value> {
    v8::Isolate* const isolate = v8::Isolate::GetCurrent();
    const auto* const  loader  = findLoader(isolate);
    if (loader == nullptr) {
        isolate->ThrowException(v8::Exception::Error(v8Str(isolate, "CloverNT EsmLoader is not active")));
        return {};
    }
    const auto* entry = loader->findByModule(isolate, module);
    if (entry == nullptr || !entry->isSynthetic) {
        isolate->ThrowException(v8::Exception::Error(v8Str(isolate, "Unknown synthetic module in EsmLoader")));
        return {};
    }

    const v8::Local<v8::Value> srcVal = entry->syntheticValue.IsEmpty() ? v8::Undefined(isolate).As<v8::Value>()
                                                                        : entry->syntheticValue.Get(isolate);
    if (!module->SetSyntheticModuleExport(isolate, v8::String::NewFromUtf8Literal(isolate, "default"), srcVal)
                 .FromMaybe(false)) {
        return {};
    }

    if (!entry->isJsonSynthetic && !srcVal.IsEmpty() && srcVal->IsObject()) {
        const auto obj = srcVal.As<v8::Object>();
        for (const auto& exportName: entry->syntheticExports) {
            if (exportName == "default") {
                continue;
            }
            const auto           keyStr = v8Str(isolate, exportName);
            v8::Local<v8::Value> propVal;
            if (!obj->Get(context, keyStr).ToLocal(&propVal)) {
                return {};
            }
            if (!module->SetSyntheticModuleExport(isolate, keyStr, propVal).FromMaybe(false)) {
                return {};
            }
        }
    }

    v8::Local<v8::Promise::Resolver> resolver;
    if (!v8::Promise::Resolver::New(context).ToLocal(&resolver)) {
        return {};
    }
    (void) resolver->Resolve(context, v8::Undefined(isolate));
    return resolver->GetPromise();
}

void EsmLoader::onHostInitializeImportMetaObject(const v8::Local<v8::Context> context,
                                                 const v8::Local<v8::Module>  module,
                                                 const v8::Local<v8::Object>  meta) {
    v8::Isolate* const isolate = v8::Isolate::GetCurrent();
    auto* const        loader  = findLoader(isolate);
    if (loader == nullptr) {
        return;
    }

    if (const auto* entry = loader->findByModule(isolate, module); entry != nullptr) {
        (void) meta->SetPrototypeV2(context, v8::Null(isolate));
        (void) meta->CreateDataProperty(
                context, v8::String::NewFromUtf8Literal(isolate, "url"), v8Str(isolate, entry->url));
        if (!entry->filePath.empty()) {
            (void) meta->CreateDataProperty(context,
                                            v8::String::NewFromUtf8Literal(isolate, "filename"),
                                            v8Str(isolate, utf8FromPath(entry->filePath)));
            (void) meta->CreateDataProperty(context,
                                            v8::String::NewFromUtf8Literal(isolate, "dirname"),
                                            v8Str(isolate, utf8FromPath(entry->filePath.parent_path())));
        }

        const auto resolveData = v8::Array::New(isolate, 2);
        (void) resolveData->Set(context, 0, v8::External::New(isolate, loader->mState.selfCell()));
        (void) resolveData->Set(context, 1, v8::BigInt::NewFromUnsigned(isolate, entry->id));
        const auto resolveFn = makeFn(context, &EsmLoader::onImportMetaResolve, resolveData);
        (void) meta->CreateDataProperty(context, v8::String::NewFromUtf8Literal(isolate, "resolve"), resolveFn);
        return;
    }

    if (loader->mOrigInitImportMeta != nullptr) {
        loader->mOrigInitImportMeta(context, module, meta);
    }
}

auto EsmLoader::onHostImportModuleDynamically(const v8::Local<v8::Context>    context,
                                              const v8::Local<v8::Data>       hostDefinedOptions,
                                              const v8::Local<v8::Value>      resourceName,
                                              const v8::Local<v8::String>     specifier,
                                              const v8::Local<v8::FixedArray> importAttributes)
        -> v8::MaybeLocal<v8::Promise> {
    v8::Isolate* const isolate = v8::Isolate::GetCurrent();
    auto* const        loader  = findLoader(isolate);
    if (loader == nullptr) {
        return {};
    }
    return loader->handleDynamicImport(isolate,
                                       context,
                                       hostDefinedOptions,
                                       resourceName,
                                       specifier,
                                       v8::ModuleImportPhase::kEvaluation,
                                       /*hasPhase=*/false,
                                       importAttributes);
}

auto EsmLoader::onHostImportModuleWithPhaseDynamically(const v8::Local<v8::Context>    context,
                                                       const v8::Local<v8::Data>       hostDefinedOptions,
                                                       const v8::Local<v8::Value>      resourceName,
                                                       const v8::Local<v8::String>     specifier,
                                                       const v8::ModuleImportPhase     phase,
                                                       const v8::Local<v8::FixedArray> importAttributes)
        -> v8::MaybeLocal<v8::Promise> {
    v8::Isolate* const isolate = v8::Isolate::GetCurrent();
    auto* const        loader  = findLoader(isolate);
    if (loader == nullptr) {
        return {};
    }
    return loader->handleDynamicImport(
            isolate, context, hostDefinedOptions, resourceName, specifier, phase, /*hasPhase=*/true, importAttributes);
}

auto EsmLoader::handleDynamicImport(v8::Isolate*                    isolate,
                                    const v8::Local<v8::Context>    context,
                                    const v8::Local<v8::Data>       hostDefinedOptions,
                                    const v8::Local<v8::Value>      resourceName,
                                    const v8::Local<v8::String>     specifier,
                                    const v8::ModuleImportPhase     phase,
                                    const bool                      hasPhase,
                                    const v8::Local<v8::FixedArray> importAttributes) -> v8::MaybeLocal<v8::Promise> {
    const auto delegateToOriginal = [&]() -> v8::MaybeLocal<v8::Promise> {
        if (hasPhase && mOrigImportWithPhaseDynamically != nullptr) {
            return mOrigImportWithPhaseDynamically(
                    context, hostDefinedOptions, resourceName, specifier, phase, importAttributes);
        }
        if (mOrigImportDynamically != nullptr) {
            return mOrigImportDynamically(context, hostDefinedOptions, resourceName, specifier, importAttributes);
        }
        return {};
    };

    const auto rejectWith = [&](const v8::Local<v8::Value> errVal) -> v8::MaybeLocal<v8::Promise> {
        v8::Local<v8::Promise::Resolver> resolver;
        if (!v8::Promise::Resolver::New(context).ToLocal(&resolver)) {
            return {};
        }
        (void) resolver->Reject(context, errVal);
        return resolver->GetPromise();
    };

    if (hasPhase && phase != v8::ModuleImportPhase::kEvaluation) {
        if (auto delegated = delegateToOriginal(); !delegated.IsEmpty()) {
            return delegated;
        }
        return rejectWith(v8::Exception::SyntaxError(v8Str(isolate, "Source phase import is not supported")));
    }

    bool            hasCloverTag = false;
    EsmModuleEntry* refEntry     = nullptr;
    if (!hostDefinedOptions.IsEmpty() && hostDefinedOptions->IsFixedArray() && !mHostMagicSymbol.IsEmpty()) {
        if (auto* const primArr = v8::PrimitiveArray::Cast(*hostDefinedOptions); primArr->Length() >= 2) {
            if (const auto first = primArr->Get(isolate, 0);
                !first.IsEmpty() && first->StrictEquals(mHostMagicSymbol.Get(isolate))) {
                hasCloverTag = true;
                if (const auto idV = primArr->Get(isolate, 1); !idV.IsEmpty() && idV->IsNumber()) {
                    const auto modId = static_cast<std::uint64_t>(idV.As<v8::Number>()->Value());
                    refEntry         = findById(modId);
                }
            }
        }
    }

    if (hasCloverTag && refEntry == nullptr) {
        return rejectWith(v8::Exception::Error(
                v8Str(isolate, "Cannot dynamically import from an unloaded CloverNT plugin module")));
    }

    const std::string     specStr = toUtf8(isolate, specifier);
    std::filesystem::path referrerPath;
    std::string           referrerUrl;
    EsmModuleGraph*       pluginGraph = nullptr;
    std::string           ownerKey;

    if (refEntry != nullptr) {
        referrerPath = refEntry->filePath;
        referrerUrl  = refEntry->url;
        pluginGraph  = refEntry->ownerGraph;
        ownerKey     = refEntry->ownerKey;
    } else {
        const std::string rawResource = !resourceName.IsEmpty() ? toUtf8(isolate, resourceName) : std::string{};
        referrerPath                  = EsmResolver::fileUrlOrPathToPath(rawResource);

        const bool isCloverSpec = specStr.starts_with("clover:") || specStr == "@clovernt/sdk" ||
                                  specStr.starts_with("@clovernt/sdk/") ||
                                  (Host::isHeadless() && specStr == "electron");

        std::filesystem::path pluginDir;
        auto*                 ownerRec           = findOwnerRecordForPath(referrerPath, &pluginDir, nullptr);
        const bool            isFromFramework    = !referrerPath.empty() && !mState.mCoreDir.empty() &&
                                                   Utils::System::IsPathInside(referrerPath, mState.mCoreDir);
        const bool            isFromCloverPlugin = (ownerRec != nullptr) || !pluginDir.empty();

        if (!isCloverSpec && !isFromFramework && !isFromCloverPlugin) {
            return delegateToOriginal();
        }

        if (!referrerPath.empty()) {
            referrerUrl = EsmResolver::pathToFileUrl(referrerPath);
        }
        if (ownerRec != nullptr) {
            if (!ownerRec->esmGraph) {
                ownerRec->esmGraph = std::make_unique<EsmModuleGraph>();
            }
            pluginGraph = ownerRec->esmGraph.get();
            ownerKey    = ownerRec->key;
        }
    }

    const auto attrCheck   = inspectImportAttributes(isolate, importAttributes, /*stride=*/2);
    const auto targetEntry = resolveAndMaterialize(
            isolate, context, specStr, attrCheck, referrerPath, referrerUrl, pluginGraph, ownerKey);
    if (!targetEntry) {
        const auto& msg = targetEntry.error().message;
        const auto  exc = msg.starts_with("ERR_IMPORT_ATTRIBUTE_") ? v8::Exception::TypeError(v8Str(isolate, msg))
                                                                   : v8::Exception::Error(v8Str(isolate, msg));
        return rejectWith(exc);
    }

    const JsRuntime::State::ActiveOwnerScope ownerScope(mState,
                                                        ownerKey.empty() ? std::string{"CloverCore"} : ownerKey);
    auto                                     outcome = instantiateAndEvaluate(isolate, context, **targetEntry);
    if (!outcome) {
        return rejectWith(v8::Exception::Error(v8Str(isolate, outcome.error().message)));
    }
    if (outcome->isAsync) {
        return outcome->promise;
    }

    v8::Local<v8::Promise::Resolver> resolver;
    if (!v8::Promise::Resolver::New(context).ToLocal(&resolver)) {
        return {};
    }
    (void) resolver->Resolve(context, outcome->exports);
    return resolver->GetPromise();
}

void EsmLoader::onImportMetaResolve(const v8::FunctionCallbackInfo<v8::Value>& args) {
    guardedCallback(args, [&] {
        v8::Isolate* const isolate = args.GetIsolate();
        const auto         context = isolate->GetCurrentContext();
        if (args.Length() < 1 || !args[0]->IsString()) {
            isolate->ThrowException(
                    v8::Exception::TypeError(v8Str(isolate, "import.meta.resolve requires a string specifier")));
            return;
        }
        if (!args.Data()->IsArray()) {
            return;
        }
        const auto           dataArr = args.Data().As<v8::Array>();
        v8::Local<v8::Value> cellVal;
        v8::Local<v8::Value> idVal;
        if (!dataArr->Get(context, 0).ToLocal(&cellVal) || !dataArr->Get(context, 1).ToLocal(&idVal) ||
            !cellVal->IsExternal() || !idVal->IsBigInt()) {
            return;
        }
        const auto* cell  = static_cast<JsRuntime::State::SelfCell*>(cellVal.As<v8::External>()->Value());
        const auto* state = cell != nullptr ? cell->state.load(std::memory_order_acquire) : nullptr;
        if (state == nullptr || !state->mEsmLoader) {
            isolate->ThrowException(v8::Exception::Error(v8Str(isolate, "JS runtime is detached")));
            return;
        }

        bool                lossless{};
        const std::uint64_t modId    = idVal.As<v8::BigInt>()->Uint64Value(&lossless);
        const auto*         refEntry = state->mEsmLoader->findById(modId);
        if (refEntry == nullptr) {
            isolate->ThrowException(
                    v8::Exception::Error(v8Str(isolate, "Cannot call import.meta.resolve on unloaded module")));
            return;
        }

        std::filesystem::path      pluginDir;
        std::optional<std::string> manifestFmt;
        (void) state->mEsmLoader->findOwnerRecordForPath(refEntry->filePath, &pluginDir, &manifestFmt);

        const EsmResolveOptions opts{
                .referrerPath   = refEntry->filePath,
                .referrerUrl    = refEntry->url,
                .coreDir        = state->mCoreDir,
                .pluginDir      = pluginDir,
                .manifestFormat = manifestFmt,
                .isHeadless     = Host::isHeadless(),
                .isNodeBuiltin  = [loader = state->mEsmLoader.get()](
                                          const std::string_view s) { return loader->isNodeBuiltin(s); },
        };
        const auto resolved = EsmResolver::resolve(toUtf8(isolate, args[0]), opts);
        if (!resolved) {
            isolate->ThrowException(v8::Exception::Error(v8Str(isolate, resolved.error().message)));
            return;
        }
        args.GetReturnValue().Set(v8Str(isolate, resolved->url));
    });
}

void EsmLoader::onAsyncEvalFulfilled(const v8::FunctionCallbackInfo<v8::Value>& args) {
    guardedCallback(args, [&] {
        v8::Isolate* const isolate = args.GetIsolate();
        const auto         context = isolate->GetCurrentContext();
        if (!args.Data()->IsArray()) {
            return;
        }
        const auto           dataArr = args.Data().As<v8::Array>();
        v8::Local<v8::Value> cellVal;
        v8::Local<v8::Value> idVal;
        v8::Local<v8::Value> resolverVal;
        if (!dataArr->Get(context, 0).ToLocal(&cellVal) || !dataArr->Get(context, 1).ToLocal(&idVal) ||
            !dataArr->Get(context, 2).ToLocal(&resolverVal) || !cellVal->IsExternal() || !idVal->IsBigInt() ||
            !resolverVal->IsObject()) {
            return;
        }
        const auto  resolver = resolverVal.As<v8::Promise::Resolver>();
        const auto* cell     = static_cast<JsRuntime::State::SelfCell*>(cellVal.As<v8::External>()->Value());
        const auto* state    = cell != nullptr ? cell->state.load(std::memory_order_acquire) : nullptr;
        if (state == nullptr || !state->mEsmLoader) {
            (void) resolver->Reject(context, v8::Exception::Error(v8Str(isolate, "JS runtime detached")));
            return;
        }
        bool                lossless{};
        const std::uint64_t modId = idVal.As<v8::BigInt>()->Uint64Value(&lossless);
        auto*               entry = state->mEsmLoader->findById(modId);
        if (entry == nullptr || entry->module.IsEmpty()) {
            (void) resolver->Reject(
                    context, v8::Exception::Error(v8Str(isolate, "Module unloaded before async evaluation finished")));
            return;
        }
        entry->namespacePromise.Reset();
        (void) resolver->Resolve(context, entry->module.Get(isolate)->GetModuleNamespace());
    });
}

void EsmLoader::onAsyncEvalRejected(const v8::FunctionCallbackInfo<v8::Value>& args) {
    guardedCallback(args, [&] {
        v8::Isolate* const isolate = args.GetIsolate();
        const auto         context = isolate->GetCurrentContext();
        if (!args.Data()->IsArray()) {
            return;
        }
        const auto           dataArr = args.Data().As<v8::Array>();
        v8::Local<v8::Value> cellVal;
        v8::Local<v8::Value> idVal;
        v8::Local<v8::Value> resolverVal;
        if (!dataArr->Get(context, 0).ToLocal(&cellVal) || !dataArr->Get(context, 1).ToLocal(&idVal) ||
            !dataArr->Get(context, 2).ToLocal(&resolverVal) || !resolverVal->IsObject()) {
            return;
        }
        const auto resolver = resolverVal.As<v8::Promise::Resolver>();
        if (cellVal->IsExternal() && idVal->IsBigInt()) {
            const auto* cell = static_cast<JsRuntime::State::SelfCell*>(cellVal.As<v8::External>()->Value());
            if (const auto* state = cell != nullptr ? cell->state.load(std::memory_order_acquire) : nullptr;
                state != nullptr && state->mEsmLoader) {
                bool                lossless{};
                const std::uint64_t modId = idVal.As<v8::BigInt>()->Uint64Value(&lossless);
                if (auto* entry = state->mEsmLoader->findById(modId); entry != nullptr) {
                    entry->namespacePromise.Reset();
                }
            }
        }
        const v8::Local<v8::Value> reason =
                args.Length() > 0 ? args[0] : v8::Exception::Error(v8Str(isolate, "ESM evaluation rejected"));
        (void) resolver->Reject(context, reason);
    });
}

} // namespace CloverNT::Core::Modules::bridge
