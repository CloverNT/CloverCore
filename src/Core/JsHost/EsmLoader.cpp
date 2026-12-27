#include <CloverNT/API/Exception.hpp>
#include <CloverNT/API/HostEnv.hpp>
#include <CloverNT/API/Plugin/JsPlugin.hpp>
#include <CloverNT/API/Utils/String.hpp>
#include <CloverNT/API/Utils/System.hpp>
#include <CloverNT/Core/JsHost/EsmLoader.hpp>
#include <CloverNT/Core/JsHost/HostPlatform.hpp>
#include <CloverNT/Core/JsHost/Support.hpp>
#include <CloverNT/Core/JsHost/V8CallbackChainer.hpp>
#include <CloverNT/Core/Plugin/PluginOwner.hpp>

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>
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

namespace CloverNT::Core::JsHost {

namespace {

    struct IsolateLoaderRegistry {
        std::mutex                                   mutex;
        std::atomic<std::uint64_t>                   epoch{1};
        std::unordered_map<v8::Isolate*, EsmLoader*> byIsolate;
    };

    auto LoaderRegistry() -> IsolateLoaderRegistry& {
        static IsolateLoaderRegistry registry{};
        return registry;
    }

    auto FindLoader(v8::Isolate* isolate) -> EsmLoader* {
        if (isolate == nullptr) {
            return nullptr;
        }
        auto& [mutex, epoch, byIsolate] = LoaderRegistry();
        const std::uint64_t curEp       = epoch.load(std::memory_order_acquire);
        thread_local struct {
            v8::Isolate*  isolate{};
            EsmLoader*    loader{};
            std::uint64_t epoch{};
        } tlsCache;
        if (tlsCache.isolate == isolate && tlsCache.epoch == curEp) {
            return tlsCache.loader;
        }
        std::lock_guard lock(mutex);
        const auto      it     = byIsolate.find(isolate);
        EsmLoader*      loader = it != byIsolate.end() ? it->second : nullptr;
        tlsCache.isolate       = isolate;
        tlsCache.loader        = loader;
        tlsCache.epoch         = epoch.load(std::memory_order_acquire);
        return loader;
    }

    [[nodiscard]] bool IsRegularFile(const std::filesystem::path& p) noexcept {
        std::error_code ec;
        return std::filesystem::is_regular_file(p, ec) && !ec;
    }

    [[nodiscard]] auto StripUtf8Bom(std::string text) -> std::string {
        if (text.size() >= 3 && static_cast<unsigned char>(text[0]) == 0xEF &&
            static_cast<unsigned char>(text[1]) == 0xBB && static_cast<unsigned char>(text[2]) == 0xBF) {
            text.erase(0, 3);
        }
        return text;
    }

    [[nodiscard]] auto StripShebangPreserveLines(std::string_view text) -> std::string {
        std::string out{text};
        if (out.size() >= 2 && out[0] == '#' && out[1] == '!') {
            out[0] = '/';
            out[1] = '/';
        }
        return out;
    }

    [[nodiscard]] auto FormatTryCatchDetailed(v8::Isolate*                 isolate,
                                              const v8::Local<v8::Context> context,
                                              const v8::TryCatch&          tryCatch,
                                              const std::string_view       fallbackResource) -> std::string {
        if (!tryCatch.HasCaught()) {
            return "unknown ESM error";
        }
        std::string header;
        if (const auto msg = tryCatch.Message(); !msg.IsEmpty()) {
            const std::string resName = !msg->GetScriptResourceName().IsEmpty()
                                                ? ToUtf8(isolate, msg->GetScriptResourceName())
                                                : std::string{fallbackResource};
            const int         line    = msg->GetLineNumber(context).FromMaybe(-1);
            const int         col     = msg->GetStartColumn(context).FromMaybe(-1);
            if (!resName.empty() && line > 0) {
                header = col >= 0 ? std::format("{}:{}:{}", resName, line, col + 1)
                                  : std::format("{}:{}", resName, line);
            }
            v8::Local<v8::String> srcLine;
            if (msg->GetSourceLine(context).ToLocal(&srcLine) && !srcLine.IsEmpty()) {
                if (const auto srcText = ToUtf8(isolate, srcLine); !srcText.empty() && srcText.size() <= 240) {
                    header += "\n  " + srcText;
                }
            }
        }
        const std::string detail = DescribeException(isolate, context, tryCatch);
        if (!header.empty() && detail.find(header.substr(0, header.find('\n'))) == std::string::npos) {
            return header + "\n" + detail;
        }
        return detail;
    }

} // namespace

EsmLoader::EsmLoader(JsRuntimeState& state) : mState(state) {}

EsmLoader::~EsmLoader() {
    clearGraph(mDynamicFallbackGraph);
    clearGraph(mSdkGraph);
    if (mIsolate != nullptr) {
        auto& [mutex, epoch, byIsolate] = LoaderRegistry();
        std::lock_guard lock(mutex);
        if (const auto it = byIsolate.find(mIsolate); it != byIsolate.end() && it->second == this) {
            byIsolate.erase(it);
            epoch.fetch_add(1, std::memory_order_release);
        }
    }
}

void EsmLoader::attach(v8::Isolate* isolate, const v8::Local<v8::Context> context) {
    if (isolate == nullptr) {
        return;
    }
    mIsolate = isolate;
    mHostMagicSymbol.Reset(isolate, v8::Symbol::New(isolate, V8Str(isolate, "clovernt.esm.host")));
    populateNodeBuiltins(isolate, context);

    {
        auto& [mutex, epoch, byIsolate] = LoaderRegistry();
        std::lock_guard lock(mutex);
        byIsolate[isolate] = this;
        epoch.fetch_add(1, std::memory_order_release);
    }

    installIsolateCallbacks(isolate);
}

void EsmLoader::detach(v8::Isolate* isolate) {
    if (v8::Isolate* targetIsolate = isolate != nullptr ? isolate : mIsolate; targetIsolate != nullptr) {
        restoreIsolateCallbacks(targetIsolate);
        auto& [mutex, epoch, byIsolate] = LoaderRegistry();
        std::lock_guard lock(mutex);
        if (const auto it = byIsolate.find(targetIsolate); it != byIsolate.end() && it->second == this) {
            byIsolate.erase(it);
            epoch.fetch_add(1, std::memory_order_release);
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

void EsmLoader::evictFallbackForPlugin(const std::string_view       ownerKey,
                                       const std::filesystem::path& pluginDir) noexcept {
    if (mDynamicFallbackGraph.entries.empty()) {
        return;
    }
    for (auto it = mDynamicFallbackGraph.entries.begin(); it != mDynamicFallbackGraph.entries.end();) {
        const auto& entry = it->second;
        bool        match = false;
        if (entry) {
            if (!ownerKey.empty() && entry->ownerKey == ownerKey) {
                match = true;
            } else if (!pluginDir.empty() && !entry->filePath.empty() &&
                       Utils::System::IsPathInside(entry->filePath, pluginDir)) {
                match = true;
            }
        }
        if (match) {
            unregisterEntry(*entry);
            entry->namespacePromise.Reset();
            entry->syntheticValue.Reset();
            entry->module.Reset();
            it = mDynamicFallbackGraph.entries.erase(it);
        } else {
            ++it;
        }
    }
}

void EsmLoader::populateNodeBuiltins(v8::Isolate* isolate, const v8::Local<v8::Context> context) {
    mNodeBuiltins.clear();
    if (mState.mModuleBuiltin.IsEmpty()) {
        return;
    }
    const v8::TryCatch tryCatch(isolate);
    const auto         modObj = mState.mModuleBuiltin.Get(isolate);
    const auto         arrVal = GetProperty(context, modObj, "builtinModules");
    if (arrVal.IsEmpty() || !arrVal->IsArray()) {
        return;
    }
    const auto arr = arrVal.As<v8::Array>();
    for (std::uint32_t i = 0; i < arr->Length(); ++i) {
        v8::Local<v8::Value> elem;
        if (arr->Get(context, i).ToLocal(&elem) && elem->IsString()) {
            if (std::string name = ToUtf8(isolate, elem); !name.empty()) {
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
    mOrigImportDynamically   = ChainHostImportModuleDynamically(isolate, &EsmLoader::onHostImportModuleDynamically);
    mImportCallbackInstalled = true;
    mOrigImportWithPhaseDynamically =
            ChainHostImportModuleWithPhaseDynamically(isolate, &EsmLoader::onHostImportModuleWithPhaseDynamically);
    mImportWithPhaseCallbackInstalled = true;
    mOrigInitImportMeta = ChainHostInitializeImportMetaObject(isolate, &EsmLoader::onHostInitializeImportMetaObject);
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
        -> JsRuntimeState::JsPluginRecord* {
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
    const std::string          cjsBody = StripShebangPreserveLines(sourceText);
    const v8::ScriptOrigin     origin(V8Str(isolate, Utils::PathToUtf8(filePath)));
    v8::ScriptCompiler::Source source(V8Str(isolate, cjsBody), origin);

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
    const auto createRequireVal = GetProperty(context, modObj, "createRequire");
    if (createRequireVal.IsEmpty() || !createRequireVal->IsFunction()) {
        return {};
    }
    const std::filesystem::path anchor =
            !referrerPath.empty()
                    ? referrerPath
                    : ((mState.mCoreDir.empty() ? std::filesystem::current_path() : mState.mCoreDir) / "clover.json");

    v8::Local<v8::Value> anchorArg = V8Str(isolate, Utils::PathToUtf8(anchor));
    v8::Local<v8::Value> reqFnVal;
    if (!createRequireVal.As<v8::Function>()->Call(context, modObj, 1, &anchorArg).ToLocal(&reqFnVal) ||
        !reqFnVal->IsFunction()) {
        return {};
    }
    v8::Local<v8::Value> reqArg = V8Str(isolate, request);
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
    if (!IsRegularFile(filePath)) {
        return MakeJsError("ERR_MODULE_NOT_FOUND: Cannot find module '" + Utils::PathToUtf8(filePath) + "'",
                           CommonErrorCode::NotFound);
    }

    const std::string sourceText =
            hasPreloadedSource ? std::string{preloadedSource} : StripUtf8Bom(ReadFileUtf8(filePath));
    const std::uint64_t modId    = mNextModuleId++;
    const auto          hostOpts = buildHostDefinedOptions(isolate, modId);

    const v8::ScriptOrigin     origin(V8Str(isolate, url),
                                      0,
                                      0,
                                      false,
                                      -1,
                                      v8::Local<v8::Value>{},
                                      false,
                                      false,
                                      /*is_module=*/true,
                                      hostOpts);
    v8::ScriptCompiler::Source source(V8Str(isolate, sourceText), origin);

    const v8::TryCatch    tryCatch(isolate);
    v8::Local<v8::Module> compiled;
    if (!v8::ScriptCompiler::CompileModule(isolate, &source).ToLocal(&compiled) || compiled.IsEmpty()) {
        const std::string err = FormatTryCatchDetailed(isolate, context, tryCatch, url);
        return MakeJsError(err, CommonErrorCode::CallbackFailed);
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
    if (!IsRegularFile(filePath)) {
        return MakeJsError("ERR_MODULE_NOT_FOUND: Cannot find JSON module '" + CloverNT::Utils::PathToUtf8(filePath) +
                                   "'",
                           CommonErrorCode::NotFound);
    }

    const std::string    rawJson = StripUtf8Bom(ReadFileUtf8(filePath));
    const v8::TryCatch   tryCatch(isolate);
    v8::Local<v8::Value> parsed;
    if (!v8::JSON::Parse(context, V8Str(isolate, rawJson)).ToLocal(&parsed)) {
        const std::string err = FormatTryCatchDetailed(isolate, context, tryCatch, url);
        return MakeJsError(err, CommonErrorCode::CallbackFailed);
    }

    v8::Local<v8::String> exportNames[1] = {v8::String::NewFromUtf8Literal(isolate, "default")};
    const auto synth = v8::Module::CreateSyntheticModule(isolate,
                                                         V8Str(isolate, url),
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
        const std::string err = FormatTryCatchDetailed(isolate, context, reqCatch, resolved.cjsRequest);
        return MakeJsError(err, CommonErrorCode::CallbackFailed);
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
                    std::string k = ToUtf8(isolate, kVal);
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
        v8ExportNames.push_back(V8Str(isolate, name));
    }

    const auto synth = v8::Module::CreateSyntheticModule(
            isolate,
            V8Str(isolate, resolved.url),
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
        return MakeJsError(attrCheck.errorMessage, CommonErrorCode::InvalidArgument);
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
            .isHeadless     = mState.hostPlatform().isHeadless(),
            .isNodeBuiltin  = [this](const std::string_view s) { return isNodeBuiltin(s); },
    };

    const auto resolved = EsmResolver::resolve(specifier, resolveOpts);
    if (!resolved) {
        return Unexpected(resolved.error());
    }

    if (resolved->format == EsmModuleFormat::Json && !attrCheck.wantsJson) {
        return MakeJsError("ERR_IMPORT_ATTRIBUTE_MISSING: Module \"" + resolved->url +
                                   "\" needs an import attribute of \"type: json\"",
                           CommonErrorCode::InvalidArgument);
    }
    if (resolved->format != EsmModuleFormat::Json && attrCheck.wantsJson) {
        return MakeJsError("ERR_IMPORT_ATTRIBUTE_TYPE_INCOMPATIBLE: Module \"" + resolved->url +
                                   "\" is not of type \"json\"",
                           CommonErrorCode::InvalidArgument);
    }

    if (resolved->kind == EsmResolvedKind::SdkFile) {
        return getOrCreateSourceModule(
                isolate, context, resolved->filePath, resolved->url, {}, false, mSdkGraph, {}, /*isSdk=*/true);
    }

    const bool intoSdkGraph = preferredPluginGraph == nullptr && !referrerPath.empty() && !mState.mCoreDir.empty() &&
                              Utils::System::IsPathInside(referrerPath, mState.mCoreDir);
    EsmModuleGraph& targetGraph = intoSdkGraph                      ? mSdkGraph
                                  : preferredPluginGraph != nullptr ? *preferredPluginGraph
                                                                    : mDynamicFallbackGraph;

    if (resolved->kind == EsmResolvedKind::BuiltinOrCjs) {
        return getOrCreateCjsSyntheticModule(
                isolate, context, referrerPath, *resolved, targetGraph, resolvedOwnerKey, intoSdkGraph);
    }

    if (resolved->format == EsmModuleFormat::Json) {
        return getOrCreateJsonModule(
                isolate, context, resolved->filePath, resolved->url, targetGraph, resolvedOwnerKey, intoSdkGraph);
    }

    if (resolved->format == EsmModuleFormat::Unknown) {
        const std::string src = StripUtf8Bom(ReadFileUtf8(resolved->filePath));
        if (isTypelessJsCjs(isolate, context, resolved->filePath, src)) {
            EsmResolvedTarget asCjs{
                    .kind       = EsmResolvedKind::BuiltinOrCjs,
                    .format     = EsmModuleFormat::Cjs,
                    .filePath   = resolved->filePath,
                    .url        = EsmResolver::pathToFileUrl(resolved->filePath),
                    .cjsRequest = Utils::PathToUtf8(resolved->filePath),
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
                                       EsmModuleEntry& entry) -> Expected<JsRuntimeState::ModuleLoadOutcome> {
    const auto mod = entry.module.Get(isolate);
    if (mod.IsEmpty()) {
        return MakeJsError("ESM module handle is empty", CommonErrorCode::OperationFailed);
    }

    if (mod->GetStatus() == v8::Module::kUninstantiated) {
        const v8::TryCatch instCatch(isolate);
        if (!mod->InstantiateModule(context, &EsmLoader::onResolveModule).FromMaybe(false)) {
            const std::string err = FormatTryCatchDetailed(isolate, context, instCatch, entry.url);
            return MakeJsError(err, CommonErrorCode::CallbackFailed);
        }
    }

    const auto status = mod->GetStatus();
    if (status == v8::Module::kEvaluated) {
        return JsRuntimeState::ModuleLoadOutcome{
                .isAsync = false,
                .exports = mod->GetModuleNamespace(),
                .promise = {},
        };
    }
    if (status == v8::Module::kErrored) {
        const auto        exc = mod->GetException();
        const std::string msg = ExtractValueErrorMessage(isolate, context, exc);
        return MakeJsError(msg.empty() ? "ESM module is in errored state" : msg, CommonErrorCode::CallbackFailed);
    }
    if (status == v8::Module::kEvaluating) {
        if (!entry.namespacePromise.IsEmpty()) {
            return JsRuntimeState::ModuleLoadOutcome{
                    .isAsync = true,
                    .exports = {},
                    .promise = entry.namespacePromise.Get(isolate),
            };
        }
        return JsRuntimeState::ModuleLoadOutcome{
                .isAsync = false,
                .exports = mod->GetModuleNamespace(),
                .promise = {},
        };
    }

    const v8::TryCatch   evalCatch(isolate);
    v8::Local<v8::Value> evalVal;
    if (!mod->Evaluate(context).ToLocal(&evalVal) || !evalVal->IsPromise()) {
        const std::string err = FormatTryCatchDetailed(isolate, context, evalCatch, entry.url);
        return MakeJsError(err, CommonErrorCode::CallbackFailed);
    }

    const auto evalPromise = evalVal.As<v8::Promise>();
    isolate->PerformMicrotaskCheckpoint();

    if (evalPromise->State() == v8::Promise::kFulfilled) {
        return JsRuntimeState::ModuleLoadOutcome{
                .isAsync = false,
                .exports = mod->GetModuleNamespace(),
                .promise = {},
        };
    }
    if (evalPromise->State() == v8::Promise::kRejected) {
        const auto        reason = evalPromise->Result();
        const std::string msg    = ExtractValueErrorMessage(isolate, context, reason);
        return MakeJsError(msg.empty() ? "ESM evaluation rejected" : msg, CommonErrorCode::CallbackFailed);
    }

    v8::Local<v8::Promise::Resolver> nsResolver;
    if (!v8::Promise::Resolver::New(context).ToLocal(&nsResolver)) {
        return MakeJsError("failed to allocate namespace Promise::Resolver", CommonErrorCode::OperationFailed);
    }

    const auto cbData = v8::Array::New(isolate, 3);
    (void) cbData->Set(context, 0, v8::External::New(isolate, mState.selfCell()));
    (void) cbData->Set(context, 1, v8::BigInt::NewFromUnsigned(isolate, entry.id));
    (void) cbData->Set(context, 2, nsResolver);

    const auto onOk  = MakeFn(context, &EsmLoader::onAsyncEvalFulfilled, cbData);
    const auto onErr = MakeFn(context, &EsmLoader::onAsyncEvalRejected, cbData);
    (void) evalPromise->Then(context, onOk, onErr);

    const auto nsPromise = nsResolver->GetPromise();
    entry.namespacePromise.Reset(isolate, nsPromise);
    return JsRuntimeState::ModuleLoadOutcome{
            .isAsync = true,
            .exports = {},
            .promise = nsPromise,
    };
}

auto EsmLoader::loadPluginEntry(const v8::Local<v8::Context>    context,
                                const std::filesystem::path&    entryPath,
                                JsRuntimeState::JsPluginRecord& record) -> Expected<JsRuntimeState::ModuleLoadOutcome> {
    v8::Isolate* const isolate = mIsolate != nullptr ? mIsolate : v8::Isolate::GetCurrent();
    if (isolate == nullptr) {
        return MakeJsError("V8 Isolate is not attached", CommonErrorCode::Inactive);
    }

    std::error_code       ec;
    std::filesystem::path normPath = std::filesystem::absolute(entryPath, ec);
    if (ec) {
        normPath = entryPath;
    }
    normPath = normPath.lexically_normal();
    if (!IsRegularFile(normPath)) {
        return MakeJsError("ERR_MODULE_NOT_FOUND: Entry file does not exist: " + Utils::PathToUtf8(normPath),
                           CommonErrorCode::NotFound);
    }

    if (!record.esmGraph) {
        record.esmGraph = std::make_unique<EsmModuleGraph>();
    }

    const std::optional<std::string_view> manifestFmt =
            record.format ? std::optional<std::string_view>{*record.format} : std::nullopt;
    const auto declaredFmt = EsmResolver::detectDeclaredFormat(normPath, record.directory, manifestFmt);
    const auto pathStr     = Utils::PathToUtf8(normPath);

    if (declaredFmt == EsmModuleFormat::Cjs || declaredFmt == EsmModuleFormat::Addon) {
        const v8::TryCatch   reqCatch(isolate);
        v8::Local<v8::Value> exports;
        if (!mState.requireModule(context, pathStr).ToLocal(&exports)) {
            const std::string detail = FormatTryCatchDetailed(isolate, context, reqCatch, pathStr);
            JsRuntimeState::logger().error("Module '{}' failed to load: {}", pathStr, detail);
            return MakeJsError(reqCatch.HasCaught() ? ExtractExceptionMessage(isolate, context, reqCatch)
                                                    : "CommonJS require failed",
                               CommonErrorCode::CallbackFailed);
        }
        return JsRuntimeState::ModuleLoadOutcome{.isAsync = false, .exports = exports, .promise = {}};
    }

    if (declaredFmt == EsmModuleFormat::Json) {
        const v8::TryCatch   jsonCatch(isolate);
        v8::Local<v8::Value> parsed;
        if (!v8::JSON::Parse(context, V8Str(isolate, StripUtf8Bom(ReadFileUtf8(normPath)))).ToLocal(&parsed)) {
            return MakeJsError(FormatTryCatchDetailed(isolate, context, jsonCatch, pathStr),
                               CommonErrorCode::CallbackFailed);
        }
        return JsRuntimeState::ModuleLoadOutcome{.isAsync = false, .exports = parsed, .promise = {}};
    }

    const std::string url = EsmResolver::pathToFileUrl(normPath);
    std::string       preloadedSrc;
    bool              hasPreloaded = false;

    if (declaredFmt == EsmModuleFormat::Unknown) {
        preloadedSrc = StripUtf8Bom(ReadFileUtf8(normPath));
        hasPreloaded = true;
        if (isTypelessJsCjs(isolate, context, normPath, preloadedSrc)) {
            const v8::TryCatch   reqCatch(isolate);
            v8::Local<v8::Value> exports;
            if (!mState.requireModule(context, pathStr).ToLocal(&exports)) {
                const std::string detail = FormatTryCatchDetailed(isolate, context, reqCatch, pathStr);
                JsRuntimeState::logger().error("Module '{}' failed to load: {}", pathStr, detail);
                return MakeJsError(reqCatch.HasCaught() ? ExtractExceptionMessage(isolate, context, reqCatch)
                                                        : "CommonJS require failed",
                                   CommonErrorCode::CallbackFailed);
            }
            return JsRuntimeState::ModuleLoadOutcome{.isAsync = false, .exports = exports, .promise = {}};
        }
    }

    const auto entry = getOrCreateSourceModule(
            isolate, context, normPath, url, preloadedSrc, hasPreloaded, *record.esmGraph, record.key, /*isSdk=*/false);
    if (!entry) {
        JsRuntimeState::logger().error("Module '{}' failed to compile: {}", pathStr, entry.error().message);
        return Unexpected(entry.error());
    }

    auto outcome = instantiateAndEvaluate(isolate, context, **entry);
    if (!outcome) {
        JsRuntimeState::logger().error("Module '{}' ESM evaluation failed: {}", pathStr, outcome.error().message);
    }
    return outcome;
}

auto EsmLoader::loadSdkBuiltinSync(const v8::Local<v8::Context> context, const std::string_view specifier)
        -> v8::MaybeLocal<v8::Value> {
    v8::Isolate* const isolate = mIsolate != nullptr ? mIsolate : v8::Isolate::GetCurrent();
    if (isolate == nullptr) {
        return {};
    }
    const auto sdkPath =
            EsmResolver::resolveBuiltinToDiskPath(mState.mCoreDir, specifier, mState.hostPlatform().isHeadless());
    if (sdkPath.empty()) {
        return {};
    }
    const std::string url   = EsmResolver::pathToFileUrl(sdkPath);
    const auto        entry = getOrCreateSourceModule(
            isolate, context, sdkPath, url, {}, /*hasPreloadedSource=*/false, mSdkGraph, {}, /*isSdk=*/true);
    if (!entry) {
        isolate->ThrowException(v8::Exception::Error(V8Str(isolate, entry.error().message)));
        return {};
    }
    const auto outcome = instantiateAndEvaluate(isolate, context, **entry);
    if (!outcome) {
        isolate->ThrowException(v8::Exception::Error(V8Str(isolate, outcome.error().message)));
        return {};
    }
    if (outcome->isAsync) {
        isolate->ThrowException(v8::Exception::Error(
                V8Str(isolate, "ERR_REQUIRE_ASYNC_MODULE: Builtin SDK module unexpectedly suspended on await")));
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
        const std::string key = ToUtf8(isolate, kData.As<v8::Value>());
        const std::string val = ToUtf8(isolate, vData.As<v8::Value>());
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
    auto* const        loader  = FindLoader(isolate);
    if (loader == nullptr) {
        isolate->ThrowException(v8::Exception::Error(V8Str(isolate, "CloverNT EsmLoader is not active")));
        return {};
    }

    const auto* refEntry = loader->findByModule(isolate, referrer);
    if (refEntry == nullptr) {
        isolate->ThrowException(v8::Exception::Error(V8Str(isolate, "Unknown referrer module in EsmLoader")));
        return {};
    }

    const auto        attrCheck = inspectImportAttributes(isolate, importAttributes, /*stride=*/3);
    const std::string specStr   = ToUtf8(isolate, specifier);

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
            isolate->ThrowException(v8::Exception::TypeError(V8Str(isolate, msg)));
        } else {
            isolate->ThrowException(v8::Exception::Error(V8Str(isolate, msg)));
        }
        return {};
    }
    return (*resolvedEntry)->module.Get(isolate);
}

auto EsmLoader::onEvaluateSyntheticModule(const v8::Local<v8::Context> context, const v8::Local<v8::Module> module)
        -> v8::MaybeLocal<v8::Value> {
    v8::Isolate* const isolate = v8::Isolate::GetCurrent();
    const auto* const  loader  = FindLoader(isolate);
    if (loader == nullptr) {
        isolate->ThrowException(v8::Exception::Error(V8Str(isolate, "CloverNT EsmLoader is not active")));
        return {};
    }
    const auto* entry = loader->findByModule(isolate, module);
    if (entry == nullptr || !entry->isSynthetic) {
        isolate->ThrowException(v8::Exception::Error(V8Str(isolate, "Unknown synthetic module in EsmLoader")));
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
            const auto           keyStr = V8Str(isolate, exportName);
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
    const auto* const  loader  = FindLoader(isolate);
    if (loader == nullptr) {
        return;
    }

    if (const auto* entry = loader->findByModule(isolate, module); entry != nullptr) {
        (void) meta->SetPrototypeV2(context, v8::Null(isolate));
        (void) meta->CreateDataProperty(
                context, v8::String::NewFromUtf8Literal(isolate, "url"), V8Str(isolate, entry->url));
        if (!entry->filePath.empty()) {
            (void) meta->CreateDataProperty(context,
                                            v8::String::NewFromUtf8Literal(isolate, "filename"),
                                            V8Str(isolate, Utils::PathToUtf8(entry->filePath)));
            (void) meta->CreateDataProperty(context,
                                            v8::String::NewFromUtf8Literal(isolate, "dirname"),
                                            V8Str(isolate, Utils::PathToUtf8(entry->filePath.parent_path())));
        }

        const auto resolveData = v8::Array::New(isolate, 2);
        (void) resolveData->Set(context, 0, v8::External::New(isolate, loader->mState.selfCell()));
        (void) resolveData->Set(context, 1, v8::BigInt::NewFromUnsigned(isolate, entry->id));
        const auto resolveFn = MakeFn(context, &EsmLoader::onImportMetaResolve, resolveData);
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
    auto* const        loader  = FindLoader(isolate);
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
    auto* const        loader  = FindLoader(isolate);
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
        return rejectWith(v8::Exception::SyntaxError(V8Str(isolate, "Source phase import is not supported")));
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
                V8Str(isolate, "Cannot dynamically import from an unloaded CloverNT plugin module")));
    }

    const std::string     specStr = ToUtf8(isolate, specifier);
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
        const std::string rawResource = !resourceName.IsEmpty() ? ToUtf8(isolate, resourceName) : std::string{};
        referrerPath                  = EsmResolver::fileUrlOrPathToPath(rawResource);

        const bool isCloverSpec = specStr.starts_with("clover:") || specStr == "@clovernt/sdk" ||
                                  specStr.starts_with("@clovernt/sdk/") ||
                                  (mState.hostPlatform().isHeadless() && specStr == "electron");

        std::filesystem::path pluginDir;
        auto*                 ownerRec           = findOwnerRecordForPath(referrerPath, &pluginDir, nullptr);
        const bool            isFromFramework    = !referrerPath.empty() && !mState.mCoreDir.empty() &&
                                                   Utils::System::IsPathInside(referrerPath, mState.mCoreDir);
        const bool            isFromCloverPlugin = ownerRec != nullptr || !pluginDir.empty();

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
        const auto  exc = msg.starts_with("ERR_IMPORT_ATTRIBUTE_") ? v8::Exception::TypeError(V8Str(isolate, msg))
                                                                   : v8::Exception::Error(V8Str(isolate, msg));
        return rejectWith(exc);
    }

    const JsRuntimeState::ActiveOwnerScope ownerScope(mState, ownerKey.empty() ? std::string{"CloverCore"} : ownerKey);
    auto                                   outcome = instantiateAndEvaluate(isolate, context, **targetEntry);
    if (!outcome) {
        return rejectWith(v8::Exception::Error(V8Str(isolate, outcome.error().message)));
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
    GuardedCallback(args, [&] {
        v8::Isolate* const isolate = args.GetIsolate();
        const auto         context = isolate->GetCurrentContext();
        if (args.Length() < 1 || !args[0]->IsString()) {
            isolate->ThrowException(
                    v8::Exception::TypeError(V8Str(isolate, "import.meta.resolve requires a string specifier")));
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
        const auto* cell  = static_cast<JsRuntimeState::SelfCell*>(cellVal.As<v8::External>()->Value());
        const auto* state = cell != nullptr ? cell->state.load(std::memory_order_acquire) : nullptr;
        if (state == nullptr || !state->mEsmLoader) {
            isolate->ThrowException(v8::Exception::Error(V8Str(isolate, "JS runtime is detached")));
            return;
        }

        bool                lossless{};
        const std::uint64_t modId    = idVal.As<v8::BigInt>()->Uint64Value(&lossless);
        const auto*         refEntry = state->mEsmLoader->findById(modId);
        if (refEntry == nullptr) {
            isolate->ThrowException(
                    v8::Exception::Error(V8Str(isolate, "Cannot call import.meta.resolve on unloaded module")));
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
                .isHeadless     = state->hostPlatform().isHeadless(),
                .isNodeBuiltin  = [loader = state->mEsmLoader.get()](
                                          const std::string_view s) { return loader->isNodeBuiltin(s); },
        };
        const auto resolved = EsmResolver::resolve(ToUtf8(isolate, args[0]), opts);
        if (!resolved) {
            isolate->ThrowException(v8::Exception::Error(V8Str(isolate, resolved.error().message)));
            return;
        }
        args.GetReturnValue().Set(V8Str(isolate, resolved->url));
    });
}

void EsmLoader::onAsyncEvalFulfilled(const v8::FunctionCallbackInfo<v8::Value>& args) {
    GuardedCallback(args, [&] {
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
        const auto* cell     = static_cast<JsRuntimeState::SelfCell*>(cellVal.As<v8::External>()->Value());
        const auto* state    = cell != nullptr ? cell->state.load(std::memory_order_acquire) : nullptr;
        if (state == nullptr || !state->mEsmLoader) {
            (void) resolver->Reject(context, v8::Exception::Error(V8Str(isolate, "JS runtime detached")));
            return;
        }
        bool                lossless{};
        const std::uint64_t modId = idVal.As<v8::BigInt>()->Uint64Value(&lossless);
        auto*               entry = state->mEsmLoader->findById(modId);
        if (entry == nullptr || entry->module.IsEmpty()) {
            (void) resolver->Reject(
                    context, v8::Exception::Error(V8Str(isolate, "Module unloaded before async evaluation finished")));
            return;
        }
        entry->namespacePromise.Reset();
        (void) resolver->Resolve(context, entry->module.Get(isolate)->GetModuleNamespace());
    });
}

void EsmLoader::onAsyncEvalRejected(const v8::FunctionCallbackInfo<v8::Value>& args) {
    GuardedCallback(args, [&] {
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
            const auto* cell = static_cast<JsRuntimeState::SelfCell*>(cellVal.As<v8::External>()->Value());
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
                args.Length() > 0 ? args[0] : v8::Exception::Error(V8Str(isolate, "ESM evaluation rejected"));
        (void) resolver->Reject(context, reason);
    });
}

} // namespace CloverNT::Core::JsHost
