#pragma once

#include <CloverNT/API/Bridge/BridgeOwnership.hpp>
#include <CloverNT/API/Logger.hpp>
#include <CloverNT/API/Plugin/PluginActivity.hpp>
#include <CloverNT/API/Reflect/Class.hpp>
#include <CloverNT/API/Reflect/ClassDescriptor.hpp>
#include <CloverNT/API/Reflect/Marshal.hpp>
#include <CloverNT/API/Utils/String.hpp>
#include <CloverNT/Core/JsHost/ReflectBridge.hpp>
#include <CloverNT/Core/JsHost/Support.hpp>

#include <Alka/Detail/Compat.hpp>
#include <Alka/Js/Value.hpp>
#include <Alka/Runtime/Dispatcher.hpp>

#if __has_include(<v8-fast-api-calls.h>)
    #include <v8-fast-api-calls.h>
    #define CLOVER_HAS_V8_FAST_API 1
#else
    #define CLOVER_HAS_V8_FAST_API 0
#endif

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <list>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace CloverNT::Core::JsHost::Detail {

inline constexpr std::int64_t              kMaxSafeJsInt       = 9007199254740991LL;  // 2^53 - 1
inline constexpr std::int64_t              kMinSafeJsInt       = -9007199254740991LL; // -(2^53 - 1)
inline constexpr std::uint64_t             kMaxSafeJsUint      = 9007199254740991ULL;
inline constexpr std::size_t               kMaxBridgeDepth     = 64;
inline constexpr std::size_t               kMaxInternedKeys    = 2048;
inline constexpr std::size_t               kMaxInternedKeyLen  = 128;
inline constexpr std::uint64_t             kJsCallableTag      = 0x434C5652'4A53464EULL; // "CLVRJSFN"
inline constexpr std::uint64_t             kJsRemoteTag        = 0x434C5652'4A534F42ULL; // "CLVRJSOB"
inline constexpr Alka::Detail::EmbedderTag kReflectEmbedderTag = 11;

struct IdentityCacheKey {
    const Reflect::ClassDescriptor* descriptor{};
    const void*                     identity{};
    bool                            isConst{};

    bool operator==(const IdentityCacheKey&) const noexcept = default;
};

struct IdentityCacheKeyHash {
    auto operator()(const IdentityCacheKey& k) const noexcept -> std::size_t {
        const auto h1 = std::hash<const void*>{}(k.descriptor);
        const auto h2 = std::hash<const void*>{}(k.identity);
        return h1 ^ (h2 + 0x9e3779b97f4a7c15ULL + (h1 << 6) + (h1 >> 2)) ^ (k.isConst ? 1ULL : 0ULL);
    }
};

struct NativeWrapperRecord {
    v8::Isolate*                                  isolate{};
    std::shared_ptr<Reflect::RevocableObjectCell> sharedCell;
    std::optional<Reflect::BorrowedObjectHandle>  borrowed;
    IdentityCacheKey                              cacheKey{};
    bool                                          inCache{false};
    v8::Global<v8::Object>                        weakSelf;
};

struct BoundCtorSite {
    v8::Isolate*                    isolate{};
    const Reflect::ClassDescriptor* desc{};
    ModuleHandle                    ownerModule{};
    v8::Global<v8::External>        weakExt;
};

struct BoundMethodSite {
    v8::Isolate*                     isolate{};
    const Reflect::ClassDescriptor*  ownerDesc{};
    const Reflect::MethodDescriptor* method{};
    ModuleHandle                     ownerModule{};
    v8::Global<v8::External>         weakExt;
};

struct BoundPropertySite {
    v8::Isolate*                       isolate{};
    const Reflect::ClassDescriptor*    ownerDesc{};
    const Reflect::PropertyDescriptor* prop{};
    ModuleHandle                       ownerModule{};
    v8::Global<v8::External>           weakExt;
};

struct TemplateEntry {
    v8::Global<v8::FunctionTemplate> tmpl;
    ModuleHandle                     ownerModule{};
};

struct InternedKeyEntry {
    v8::Global<v8::String>           str;
    std::list<std::string>::iterator lruIt;
};

struct CppCallableRecord {
    v8::Isolate*             isolate{};
    Reflect::BridgeCallable  callable;
    v8::Global<v8::Function> weakFn;
};

struct ExternalBufferDetachRecord {
    v8::Isolate*                               isolate{};
    v8::Global<v8::ArrayBuffer>                weakAb;
    std::weak_ptr<Reflect::BufferControlBlock> block;
    std::uint64_t                              revokeHookToken{0};
    std::atomic<bool>                          detached{false};
};

struct PromiseReactionCell {
    Reflect::BridgeAsync state;

    ~PromiseReactionCell() {
        if (state) {
            state->reject(
                    Reflect::BridgeError(Reflect::BridgeErrorCode::ObjectRevoked, "JavaScript Promise never settled"));
        }
    }
};

struct PromiseReactionRecord {
    v8::Isolate*                         isolate{};
    std::shared_ptr<PromiseReactionCell> cell;
    bool                                 isReject{false};
    v8::Global<v8::Function>             weakFn;
};

struct IsolateReflectState {
    v8::Global<v8::Object>                                                                       internalCtorSentinel;
    v8::Global<v8::Private>                                                                      wrapperPrivateKey;
    v8::Global<v8::Private>                                                                      callablePrivateKey;
    std::unordered_map<const Reflect::ClassDescriptor*, TemplateEntry>                           templates;
    std::unordered_map<IdentityCacheKey, NativeWrapperRecord*, IdentityCacheKeyHash>             identityCache;
    std::list<std::string>                                                                       internedKeyLru;
    Utils::StringMap<InternedKeyEntry>                                                           internedKeys;
    std::unordered_map<NativeWrapperRecord*, std::unique_ptr<NativeWrapperRecord>>               wrappers;
    std::unordered_map<BoundCtorSite*, std::unique_ptr<BoundCtorSite>>                           ctorSites;
    std::unordered_map<BoundMethodSite*, std::unique_ptr<BoundMethodSite>>                       methodSites;
    std::unordered_map<BoundPropertySite*, std::unique_ptr<BoundPropertySite>>                   propertySites;
    std::unordered_map<CppCallableRecord*, std::unique_ptr<CppCallableRecord>>                   callables;
    std::unordered_map<ExternalBufferDetachRecord*, std::shared_ptr<ExternalBufferDetachRecord>> externalAbRecords;
    std::unordered_map<PromiseReactionRecord*, std::unique_ptr<PromiseReactionRecord>>           promiseReactions;
};

struct PinnedNativeTarget {
    Reflect::PluginActivity::Guard  guard;
    std::shared_ptr<void>           keepAlive;
    void*                           rawPtr{};
    const Reflect::ClassDescriptor* descriptor{};
    bool                            isConst{false};
};

class ScopedJsValue final : public Alka::Value {
public:
    ScopedJsValue() = default;

    ScopedJsValue(Alka::ConvertCtx& cx, const v8::Local<v8::Value> val) : Alka::Value(cx, val) {}

    [[nodiscard]] static auto
    make(v8::Isolate* isolate, const v8::Local<v8::Context> context, const v8::Local<v8::Value> val) -> ScopedJsValue {
        Alka::ConvertCtx cx{isolate, context};
        return ScopedJsValue{cx, val};
    }

    using Value::enter;
};

[[nodiscard]] auto ReflectLogger() -> Logger&;
[[nodiscard]] auto TryGetIsolateState(v8::Isolate* isolate) noexcept -> IsolateReflectState*;
[[nodiscard]] auto StateForIsolate(v8::Isolate* isolate) -> IsolateReflectState&;
[[nodiscard]] auto WrapperPrivateKey(v8::Isolate* isolate) -> v8::Local<v8::Private>;
[[nodiscard]] auto CallablePrivateKey(v8::Isolate* isolate) -> v8::Local<v8::Private>;
[[nodiscard]] auto InternKey(v8::Isolate* isolate, std::string_view text) -> v8::Local<v8::String>;

void OnWrapperWeakCallback(const v8::WeakCallbackInfo<NativeWrapperRecord>& data);
void OnCtorSiteWeakCallback(const v8::WeakCallbackInfo<BoundCtorSite>& data);
void OnMethodSiteWeakCallback(const v8::WeakCallbackInfo<BoundMethodSite>& data);
void OnPropertySiteWeakCallback(const v8::WeakCallbackInfo<BoundPropertySite>& data);
void OnCallableWeakCallback(const v8::WeakCallbackInfo<CppCallableRecord>& data);
void OnExternalAbWeakCallback(const v8::WeakCallbackInfo<ExternalBufferDetachRecord>& data);
void OnPromiseReactionWeakCallback(const v8::WeakCallbackInfo<PromiseReactionRecord>& data);
void ThrowBridgeError(v8::Isolate* isolate, const Error& err);

void               ClearReflectAllocatorIsolate(v8::Isolate* isolate) noexcept;
[[nodiscard]] auto TypedBytesToV8(v8::Isolate* isolate, const Reflect::BridgeTypedBytes& typed)
        -> Expected<v8::Local<v8::Value>>;
[[nodiscard]] auto WrapArrayBufferViewToBridge(v8::Local<v8::ArrayBufferView> view) -> Reflect::BridgeValue;
[[nodiscard]] auto WrapArrayBufferToBridge(v8::Local<v8::ArrayBuffer> ab) -> Reflect::BridgeValue;
[[nodiscard]] auto WrapSharedArrayBufferToBridge(v8::Local<v8::SharedArrayBuffer> sab) -> Reflect::BridgeValue;

[[nodiscard]] auto MakeJsBridgeCallable(v8::Isolate*            isolate,
                                        v8::Local<v8::Context>  context,
                                        v8::Local<v8::Function> fn) -> Reflect::BridgeCallable;
[[nodiscard]] auto TryUnwrapJsBridgeCallable(v8::Isolate* isolate, const Reflect::BridgeCallable& callable)
        -> std::optional<v8::Local<v8::Function>>;
[[nodiscard]] auto MakeJsRemoteObject(v8::Isolate* isolate, v8::Local<v8::Context> context, v8::Local<v8::Object> obj)
        -> Reflect::RemoteObject;
[[nodiscard]] auto TryUnwrapJsRemoteObject(v8::Isolate* isolate, const Reflect::RemoteObject& remote)
        -> std::optional<v8::Local<v8::Object>>;
void CppCallableV8Trampoline(const v8::FunctionCallbackInfo<v8::Value>& args);

[[nodiscard]] auto UnwrapSignatureVerifiedRecord(v8::Local<v8::Object> holder) noexcept -> NativeWrapperRecord*;
[[nodiscard]] auto UnwrapNativeRecord(v8::Isolate* isolate, v8::Local<v8::Context> context, v8::Local<v8::Object> obj)
        -> NativeWrapperRecord*;
[[nodiscard]] auto PinWrapperRecord(const NativeWrapperRecord* rec) -> Expected<PinnedNativeTarget>;
[[nodiscard]] auto GetOrBuildClassTemplate(v8::Isolate* isolate, const Reflect::ClassDescriptor* desc)
        -> v8::Local<v8::FunctionTemplate>;
[[nodiscard]] auto InstantiateNativeWrapper(v8::Isolate*                         isolate,
                                            v8::Local<v8::Context>               context,
                                            const Reflect::ClassDescriptor*      desc,
                                            std::unique_ptr<NativeWrapperRecord> rec) -> Expected<v8::Local<v8::Value>>;

#if CLOVER_HAS_V8_FAST_API
[[nodiscard]] auto SelectFastCFunction(const Reflect::FastMethodDescriptor& fast) -> const v8::CFunction*;
#endif

[[nodiscard]] auto WrapV8PromiseToBridgeAsync(v8::Isolate*                        isolate,
                                              v8::Local<v8::Context>              context,
                                              v8::Local<v8::Promise>              promise,
                                              Reflect::BorrowLease*               activeLease,
                                              std::vector<v8::Local<v8::Object>>& seen,
                                              std::size_t depth) -> Expected<Reflect::BridgeValue>;
[[nodiscard]] auto BridgeAsyncToV8Promise(v8::Isolate*                isolate,
                                          v8::Local<v8::Context>      context,
                                          const Reflect::BridgeAsync& asyncState) -> Expected<v8::Local<v8::Value>>;

[[nodiscard]] auto FromV8Impl(v8::Isolate*                        isolate,
                              v8::Local<v8::Context>              context,
                              v8::Local<v8::Value>                value,
                              Reflect::BorrowLease*               activeLease,
                              std::vector<v8::Local<v8::Object>>& seen,
                              std::size_t                         depth) -> Expected<Reflect::BridgeValue>;

} // namespace CloverNT::Core::JsHost::Detail
