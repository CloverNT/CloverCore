#pragma once

#include <CloverNT/Core/JsHost/EsmResolver.hpp>
#include <CloverNT/Core/JsHost/JsRuntimeState.hpp>

#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace CloverNT::Core::JsHost {

struct EsmModuleEntry {
    std::uint64_t            id{};
    int                      identityHash{};
    std::string              cacheKey;
    std::string              url;
    std::filesystem::path    filePath;
    std::string              ownerKey;
    EsmModuleGraph*          ownerGraph{};
    bool                     isSdk{false};
    bool                     isSynthetic{false};
    bool                     isJsonSynthetic{false};
    v8::Global<v8::Module>   module;
    v8::Global<v8::Value>    syntheticValue;
    std::vector<std::string> syntheticExports;
    v8::Global<v8::Promise>  namespacePromise;
};

struct EsmModuleGraph {
    std::unordered_map<std::string, std::unique_ptr<EsmModuleEntry>> entries;
};

class EsmLoader {
public:
    explicit EsmLoader(JsRuntimeState& state);
    ~EsmLoader();

    EsmLoader(EsmLoader const&)            = delete;
    EsmLoader& operator=(EsmLoader const&) = delete;

    void attach(v8::Isolate* isolate, v8::Local<v8::Context> context);
    void detach(v8::Isolate* isolate);

    void clearGraph(EsmModuleGraph& graph) noexcept;
    void evictFallbackForPlugin(std::string_view ownerKey, const std::filesystem::path& pluginDir) noexcept;

    [[nodiscard]] auto loadPluginEntry(v8::Local<v8::Context>          context,
                                       const std::filesystem::path&    entryPath,
                                       JsRuntimeState::JsPluginRecord& record)
            -> Expected<JsRuntimeState::ModuleLoadOutcome>;

    [[nodiscard]] auto loadSdkBuiltinSync(v8::Local<v8::Context> context, std::string_view specifier)
            -> v8::MaybeLocal<v8::Value>;

private:
    struct ImportAttributeCheck {
        bool        ok{true};
        bool        wantsJson{false};
        std::string errorMessage;
    };

    void populateNodeBuiltins(v8::Isolate* isolate, v8::Local<v8::Context> context);
    void installIsolateCallbacks(v8::Isolate* isolate);
    void restoreIsolateCallbacks(v8::Isolate* isolate) noexcept;

    [[nodiscard]] bool isNodeBuiltin(std::string_view name) const;

    [[nodiscard]] auto findByModule(v8::Isolate* isolate, v8::Local<v8::Module> mod) const -> EsmModuleEntry*;
    [[nodiscard]] auto findById(std::uint64_t id) const -> EsmModuleEntry*;
    void               registerEntry(v8::Isolate* isolate, EsmModuleEntry& entry);
    void               unregisterEntry(const EsmModuleEntry& entry) noexcept;

    [[nodiscard]] auto buildHostDefinedOptions(v8::Isolate* isolate, std::uint64_t moduleId) const
            -> v8::Local<v8::PrimitiveArray>;

    [[nodiscard]] auto findOwnerRecordForPath(const std::filesystem::path& filePath,
                                              std::filesystem::path*       outPluginDir   = nullptr,
                                              std::optional<std::string>*  outManifestFmt = nullptr) const
            -> JsRuntimeState::JsPluginRecord*;

    [[nodiscard]] auto isTypelessJsCjs(v8::Isolate*                 isolate,
                                       v8::Local<v8::Context>       context,
                                       const std::filesystem::path& filePath,
                                       std::string_view             sourceText) const -> bool;

    [[nodiscard]] auto requireFromReferrer(v8::Isolate*                 isolate,
                                           v8::Local<v8::Context>       context,
                                           const std::filesystem::path& referrerPath,
                                           std::string_view             request) const -> v8::MaybeLocal<v8::Value>;

    [[nodiscard]] auto getOrCreateSourceModule(v8::Isolate*                 isolate,
                                               v8::Local<v8::Context>       context,
                                               const std::filesystem::path& filePath,
                                               const std::string&           url,
                                               std::string_view             preloadedSource,
                                               bool                         hasPreloadedSource,
                                               EsmModuleGraph&              graph,
                                               std::string_view             ownerKey,
                                               bool                         isSdk) -> Expected<EsmModuleEntry*>;

    [[nodiscard]] auto getOrCreateJsonModule(v8::Isolate*                 isolate,
                                             v8::Local<v8::Context>       context,
                                             const std::filesystem::path& filePath,
                                             const std::string&           url,
                                             EsmModuleGraph&              graph,
                                             std::string_view             ownerKey,
                                             bool                         isSdk) -> Expected<EsmModuleEntry*>;

    [[nodiscard]] auto getOrCreateCjsSyntheticModule(v8::Isolate*                 isolate,
                                                     v8::Local<v8::Context>       context,
                                                     const std::filesystem::path& referrerPath,
                                                     const EsmResolvedTarget&     resolved,
                                                     EsmModuleGraph&              graph,
                                                     std::string_view             ownerKey,
                                                     bool                         isSdk) -> Expected<EsmModuleEntry*>;

    [[nodiscard]] auto resolveAndMaterialize(v8::Isolate*                 isolate,
                                             v8::Local<v8::Context>       context,
                                             std::string_view             specifier,
                                             const ImportAttributeCheck&  attrCheck,
                                             const std::filesystem::path& referrerPath,
                                             const std::string&           referrerUrl,
                                             EsmModuleGraph*              preferredPluginGraph,
                                             std::string_view preferredOwnerKey) -> Expected<EsmModuleEntry*>;

    [[nodiscard]] auto instantiateAndEvaluate(v8::Isolate*           isolate,
                                              v8::Local<v8::Context> context,
                                              EsmModuleEntry& entry) -> Expected<JsRuntimeState::ModuleLoadOutcome>;

    [[nodiscard]] static auto inspectImportAttributes(v8::Isolate* isolate, v8::Local<v8::FixedArray> attrs, int stride)
            -> ImportAttributeCheck;

    static auto onResolveModule(v8::Local<v8::Context>    context,
                                v8::Local<v8::String>     specifier,
                                v8::Local<v8::FixedArray> importAttributes,
                                v8::Local<v8::Module>     referrer) -> v8::MaybeLocal<v8::Module>;

    static auto onEvaluateSyntheticModule(v8::Local<v8::Context> context, v8::Local<v8::Module> module)
            -> v8::MaybeLocal<v8::Value>;

    static void onHostInitializeImportMetaObject(v8::Local<v8::Context> context,
                                                 v8::Local<v8::Module>  module,
                                                 v8::Local<v8::Object>  meta);

    static auto onHostImportModuleDynamically(v8::Local<v8::Context>    context,
                                              v8::Local<v8::Data>       hostDefinedOptions,
                                              v8::Local<v8::Value>      resourceName,
                                              v8::Local<v8::String>     specifier,
                                              v8::Local<v8::FixedArray> importAttributes)
            -> v8::MaybeLocal<v8::Promise>;

    static auto onHostImportModuleWithPhaseDynamically(v8::Local<v8::Context>    context,
                                                       v8::Local<v8::Data>       hostDefinedOptions,
                                                       v8::Local<v8::Value>      resourceName,
                                                       v8::Local<v8::String>     specifier,
                                                       v8::ModuleImportPhase     phase,
                                                       v8::Local<v8::FixedArray> importAttributes)
            -> v8::MaybeLocal<v8::Promise>;

    [[nodiscard]] auto handleDynamicImport(v8::Isolate*              isolate,
                                           v8::Local<v8::Context>    context,
                                           v8::Local<v8::Data>       hostDefinedOptions,
                                           v8::Local<v8::Value>      resourceName,
                                           v8::Local<v8::String>     specifier,
                                           v8::ModuleImportPhase     phase,
                                           bool                      hasPhase,
                                           v8::Local<v8::FixedArray> importAttributes) -> v8::MaybeLocal<v8::Promise>;

    static void onImportMetaResolve(const v8::FunctionCallbackInfo<v8::Value>& args);
    static void onAsyncEvalFulfilled(const v8::FunctionCallbackInfo<v8::Value>& args);
    static void onAsyncEvalRejected(const v8::FunctionCallbackInfo<v8::Value>& args);

    JsRuntimeState&                                    mState;
    v8::Isolate*                                       mIsolate{};
    v8::Global<v8::Symbol>                             mHostMagicSymbol;
    std::unordered_set<std::string>                    mNodeBuiltins;
    EsmModuleGraph                                     mSdkGraph;
    EsmModuleGraph                                     mDynamicFallbackGraph;
    std::uint64_t                                      mNextModuleId{1};
    std::unordered_map<std::uint64_t, EsmModuleEntry*> mById;
    std::unordered_multimap<int, EsmModuleEntry*>      mByIdentityHash;

    v8::HostImportModuleDynamicallyCallback          mOrigImportDynamically{};
    v8::HostImportModuleWithPhaseDynamicallyCallback mOrigImportWithPhaseDynamically{};
    v8::HostInitializeImportMetaObjectCallback       mOrigInitImportMeta{};
    bool                                             mImportCallbackInstalled{false};
    bool                                             mImportWithPhaseCallbackInstalled{false};
    bool                                             mImportMetaCallbackInstalled{false};
};

} // namespace CloverNT::Core::JsHost
