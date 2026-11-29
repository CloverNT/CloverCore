#include <CloverNT/API/Logger.hpp>
#include <CloverNT/API/Reflect/Class.hpp>
#include <CloverNT/API/Reflect/Marshal.hpp>
#include <CloverNT/Core/Modules/PluginRuntime/Bridge/ReflectBridge.hpp>
#include <CloverNT/Core/Modules/PluginRuntime/Bridge/Support.hpp>

#include <Alka/Detail/Compat.hpp>
#include <Alka/Js/Value.hpp>
#include <Alka/Runtime/Dispatcher.hpp>

#if __has_include(<v8-fast-api-calls.h>)
    #include <v8-fast-api-calls.h>
    #define CLOVER_HAS_V8_FAST_API 1
#else
    #define CLOVER_HAS_V8_FAST_API 0
#endif

#include <array>
#include <atomic>
#include <cmath>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <functional>
#include <limits>
#include <memory>
#include <mutex>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <variant>
#include <vector>

namespace CloverNT::Core::Modules::bridge {

namespace {

    constexpr std::int64_t  kMaxSafeJsInt   = 9007199254740991LL;  // 2^53 - 1
    constexpr std::int64_t  kMinSafeJsInt   = -9007199254740991LL; // -(2^53 - 1)
    constexpr std::uint64_t kMaxSafeJsUint  = 9007199254740991ULL;
    constexpr std::size_t   kMaxBridgeDepth = 64;

    constexpr std::uint64_t             kJsCallableTag      = 0x434C5652'4A53464EULL; // "CLVRJSFN"
    constexpr std::uint64_t             kJsRemoteTag        = 0x434C5652'4A534F42ULL; // "CLVRJSOB"
    constexpr Alka::Detail::EmbedderTag kReflectEmbedderTag = 15;

    std::atomic<v8::Isolate*> gReflectAllocatorIsolate{nullptr};

    auto reflectLogger() -> Logger& {
        static auto instance = LoggerRegistry::getInstance().getOrCreate("CloverCore");
        return *instance;
    }

    class V8SandboxBufferBlock final : public Reflect::BufferControlBlock {
    public:
        explicit V8SandboxBufferBlock(std::shared_ptr<v8::BackingStore> store) noexcept : mStore(std::move(store)) {}

        [[nodiscard]] auto data() noexcept -> std::byte* override {
            return mStore ? static_cast<std::byte*>(mStore->Data()) : nullptr;
        }

        [[nodiscard]] auto size() const noexcept -> std::size_t override {
            return mStore ? mStore->ByteLength() : 0;
        }

        [[nodiscard]] auto mode() const noexcept -> Reflect::BufferBackingMode override {
            return Reflect::BufferBackingMode::SandboxManaged;
        }

        [[nodiscard]] bool isShared() const noexcept override {
            return mStore && mStore->IsShared();
        }

        [[nodiscard]] bool isUserResizable() const noexcept override {
            return mStore && mStore->IsResizableByUserJavaScript() && !mStore->IsShared();
        }

        [[nodiscard]] auto nativeBackingHandle() const noexcept -> const void* override {
            return &mStore;
        }

    private:
        std::shared_ptr<v8::BackingStore> mStore;
    };

    auto allocateV8SandboxBufferBlock(const std::size_t byteLength, const bool shared)
            -> std::shared_ptr<Reflect::BufferControlBlock> {
        auto* isolate = gReflectAllocatorIsolate.load(std::memory_order_acquire);
        if (isolate == nullptr) {
            return nullptr;
        }
        try {
            std::shared_ptr store = shared ? v8::SharedArrayBuffer::NewBackingStore(isolate, byteLength)
                                           : v8::ArrayBuffer::NewBackingStore(isolate, byteLength);
            if (!store) {
                return nullptr;
            }
            return std::make_shared<V8SandboxBufferBlock>(std::move(store));
        } catch (...) {
            return nullptr;
        }
    }

    struct TransparentStringHash {
        using is_transparent = void;

        [[nodiscard]] auto operator()(const std::string_view sv) const noexcept -> std::size_t {
            return std::hash<std::string_view>{}(sv);
        }

        [[nodiscard]] auto operator()(const std::string& s) const noexcept -> std::size_t {
            return std::hash<std::string_view>{}(s);
        }
    };

    [[nodiscard]] auto wrapperPrivateKey(v8::Isolate* isolate) -> v8::Local<v8::Private> {
        return v8::Private::ForApi(isolate, v8Str(isolate, "clovernt::reflect::native_wrapper"));
    }

    [[nodiscard]] auto callablePrivateKey(v8::Isolate* isolate) -> v8::Local<v8::Private> {
        return v8::Private::ForApi(isolate, v8Str(isolate, "clovernt::reflect::cpp_callable"));
    }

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

    struct IsolateReflectState;

    struct NativeWrapperRecord {
        v8::Isolate*                                  isolate{};
        std::shared_ptr<Reflect::RevocableObjectCell> sharedCell;
        std::optional<Reflect::BorrowedObjectHandle>  borrowed;
        IdentityCacheKey                              cacheKey{};
        bool                                          inCache{false};
        v8::Global<v8::Object>                        weakSelf;
    };

    struct BoundMethodSite {
        const Reflect::ClassDescriptor*  ownerDesc{};
        const Reflect::MethodDescriptor* method{};
    };

    struct BoundPropertySite {
        const Reflect::ClassDescriptor*    ownerDesc{};
        const Reflect::PropertyDescriptor* prop{};
    };

    struct CppCallableRecord {
        v8::Isolate*             isolate{};
        Reflect::BridgeCallable  callable;
        v8::Global<v8::Function> weakFn;
    };

    struct ExternalBufferDetachRecord {
        v8::Isolate*                isolate{};
        v8::Global<v8::ArrayBuffer> weakAb;
        std::atomic<bool>           detached{false};
    };

    struct PromiseReactionCell {
        Reflect::BridgeAsync state;

        ~PromiseReactionCell() {
            if (state) {
                state->reject(Reflect::bridgeError(Reflect::BridgeErrorCode::ObjectRevoked,
                                                   "JavaScript Promise never settled"));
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
        v8::Global<v8::Object>                                                                internalCtorSentinel;
        std::unordered_map<const Reflect::ClassDescriptor*, v8::Global<v8::FunctionTemplate>> templates;
        std::unordered_map<IdentityCacheKey, NativeWrapperRecord*, IdentityCacheKeyHash>      identityCache;
        std::unordered_map<std::string, v8::Global<v8::String>, TransparentStringHash, std::equal_to<>> internedKeys;
        std::vector<std::unique_ptr<NativeWrapperRecord>>                                               wrappers;
        std::vector<std::unique_ptr<BoundMethodSite>>                                                   methodSites;
        std::vector<std::unique_ptr<BoundPropertySite>>                                                 propertySites;
        std::vector<std::unique_ptr<CppCallableRecord>>                                                 callables;
        std::vector<std::shared_ptr<ExternalBufferDetachRecord>> externalAbRecords;
        std::vector<std::unique_ptr<PromiseReactionRecord>>      promiseReactions;
    };

    std::mutex                                                             gIsolateMapMutex;
    std::unordered_map<v8::Isolate*, std::unique_ptr<IsolateReflectState>> gIsolateStates;

    [[nodiscard]] auto stateForIsolate(v8::Isolate* isolate) -> IsolateReflectState& {
        std::lock_guard lock(gIsolateMapMutex);
        auto&           ptr = gIsolateStates[isolate];
        if (!ptr) {
            ptr = std::make_unique<IsolateReflectState>();
            const v8::HandleScope scope(isolate);
            ptr->internalCtorSentinel.Reset(isolate, v8::Object::New(isolate));
        }
        return *ptr;
    }

    [[nodiscard]] auto internKey(v8::Isolate* isolate, const std::string_view text) -> v8::Local<v8::String> {
        {
            std::lock_guard lock(gIsolateMapMutex);
            if (auto& ptr = gIsolateStates[isolate]) {
                if (const auto it = ptr->internedKeys.find(text);
                    it != ptr->internedKeys.end() && !it->second.IsEmpty()) {
                    return it->second.Get(isolate);
                }
            }
        }
        auto            str = v8::String::NewFromUtf8(
                                      isolate, text.data(), v8::NewStringType::kInternalized, static_cast<int>(text.size()))
                                      .ToLocalChecked();
        auto&           st  = stateForIsolate(isolate);
        std::lock_guard lock(gIsolateMapMutex);
        st.internedKeys.emplace(std::string(text), v8::Global<v8::String>(isolate, str));
        return str;
    }

    void detachWrapperRecord(v8::Isolate* isolate, NativeWrapperRecord* target) noexcept {
        std::unique_ptr<NativeWrapperRecord> owned;
        {
            std::lock_guard lock(gIsolateMapMutex);
            const auto      it = gIsolateStates.find(isolate);
            if (it == gIsolateStates.end() || !it->second) {
                return;
            }
            auto& st = *it->second;
            if (target->inCache) {
                if (const auto cacheIt = st.identityCache.find(target->cacheKey);
                    cacheIt != st.identityCache.end() && cacheIt->second == target) {
                    st.identityCache.erase(cacheIt);
                }
                target->inCache = false;
            }
            for (auto vecIt = st.wrappers.begin(); vecIt != st.wrappers.end(); ++vecIt) {
                if (vecIt->get() == target) {
                    owned = std::move(*vecIt);
                    st.wrappers.erase(vecIt);
                    break;
                }
            }
        }
        if (owned) {
            owned->weakSelf.Reset();
        }
    }

    void detachCallableRecord(v8::Isolate* isolate, const CppCallableRecord* target) noexcept {
        std::unique_ptr<CppCallableRecord> owned;
        {
            std::lock_guard lock(gIsolateMapMutex);
            const auto      it = gIsolateStates.find(isolate);
            if (it == gIsolateStates.end() || !it->second) {
                return;
            }
            auto& st = *it->second;
            for (auto vecIt = st.callables.begin(); vecIt != st.callables.end(); ++vecIt) {
                if (vecIt->get() == target) {
                    owned = std::move(*vecIt);
                    st.callables.erase(vecIt);
                    break;
                }
            }
        }
        if (owned) {
            owned->weakFn.Reset();
        }
    }

    void detachExternalAbRecord(v8::Isolate* isolate, const ExternalBufferDetachRecord* target) noexcept {
        std::shared_ptr<ExternalBufferDetachRecord> owned;
        {
            std::lock_guard lock(gIsolateMapMutex);
            const auto      it = gIsolateStates.find(isolate);
            if (it == gIsolateStates.end() || !it->second) {
                return;
            }
            auto& st = *it->second;
            for (auto vecIt = st.externalAbRecords.begin(); vecIt != st.externalAbRecords.end(); ++vecIt) {
                if (vecIt->get() == target) {
                    owned = std::move(*vecIt);
                    st.externalAbRecords.erase(vecIt);
                    break;
                }
            }
        }
        if (owned) {
            owned->detached.store(true, std::memory_order_release);
            owned->weakAb.Reset();
        }
    }

    void detachPromiseReactionRecord(v8::Isolate* isolate, const PromiseReactionRecord* target) noexcept {
        std::unique_ptr<PromiseReactionRecord> owned;
        {
            std::lock_guard lock(gIsolateMapMutex);
            const auto      it = gIsolateStates.find(isolate);
            if (it == gIsolateStates.end() || !it->second) {
                return;
            }
            auto& st = *it->second;
            for (auto vecIt = st.promiseReactions.begin(); vecIt != st.promiseReactions.end(); ++vecIt) {
                if (vecIt->get() == target) {
                    owned = std::move(*vecIt);
                    st.promiseReactions.erase(vecIt);
                    break;
                }
            }
        }
        if (owned) {
            owned->weakFn.Reset();
        }
    }

    void onWrapperWeakCallback(const v8::WeakCallbackInfo<NativeWrapperRecord>& data) {
        if (auto* rec = data.GetParameter(); rec != nullptr) {
            detachWrapperRecord(data.GetIsolate(), rec);
        }
    }

    void onCallableWeakCallback(const v8::WeakCallbackInfo<CppCallableRecord>& data) {
        if (auto* rec = data.GetParameter(); rec != nullptr) {
            detachCallableRecord(data.GetIsolate(), rec);
        }
    }

    void onExternalAbWeakCallback(const v8::WeakCallbackInfo<ExternalBufferDetachRecord>& data) {
        if (auto* rec = data.GetParameter(); rec != nullptr) {
            detachExternalAbRecord(data.GetIsolate(), rec);
        }
    }

    void onPromiseReactionWeakCallback(const v8::WeakCallbackInfo<PromiseReactionRecord>& data) {
        if (auto* rec = data.GetParameter(); rec != nullptr) {
            detachPromiseReactionRecord(data.GetIsolate(), rec);
        }
    }

    [[nodiscard]] auto unwrapSignatureVerifiedRecord(const v8::Local<v8::Object> holder) noexcept
            -> NativeWrapperRecord* {
        if (holder.IsEmpty() || holder->InternalFieldCount() != 1) {
            return nullptr;
        }
        return static_cast<NativeWrapperRecord*>(Alka::Detail::internalPointer(holder, 0, kReflectEmbedderTag));
    }

    [[nodiscard]] auto unwrapNativeRecord(v8::Isolate*                 isolate,
                                          const v8::Local<v8::Context> context,
                                          const v8::Local<v8::Object>  obj) -> NativeWrapperRecord* {
        if (obj.IsEmpty() || obj->InternalFieldCount() != 1) {
            return nullptr;
        }
        const auto privKey = wrapperPrivateKey(isolate);
        bool       hasPriv = false;
        if (!obj->HasPrivate(context, privKey).To(&hasPriv) || !hasPriv) {
            return nullptr;
        }
        v8::Local<v8::Value> extVal;
        if (!obj->GetPrivate(context, privKey).ToLocal(&extVal) || !extVal->IsExternal()) {
            return nullptr;
        }
        return static_cast<NativeWrapperRecord*>(extVal.As<v8::External>()->Value());
    }

    struct PinnedNativeTarget {
        Reflect::PluginActivity::Guard  guard;
        std::shared_ptr<void>           keepAlive;
        void*                           rawPtr{};
        const Reflect::ClassDescriptor* descriptor{};
        bool                            isConst{false};
    };

    [[nodiscard]] auto pinWrapperRecord(const NativeWrapperRecord* rec) -> Expected<PinnedNativeTarget> {
        if (rec == nullptr) {
            return Reflect::bridgeUnexpected(Reflect::BridgeErrorCode::TypeMismatch,
                                             "invalid object receiver ('this')");
        }
        if (rec->sharedCell) {
            auto pinned = rec->sharedCell->pin();
            if (!pinned) {
                return unexpected(std::move(pinned).error());
            }
            const auto* desc = rec->sharedCell->descriptor();
            if (desc == nullptr) {
                return Reflect::bridgeUnexpected(Reflect::BridgeErrorCode::ObjectRevoked,
                                                 "object '" + std::string(rec->sharedCell->typeName()) +
                                                         "' is no longer available");
            }
            return PinnedNativeTarget{
                    .guard      = std::move(pinned->guard),
                    .keepAlive  = std::move(pinned->instance),
                    .rawPtr     = pinned->rawPtr,
                    .descriptor = desc,
                    .isConst    = rec->sharedCell->isConst(),
            };
        }
        if (rec->borrowed.has_value()) {
            if (!rec->borrowed->alive() || rec->borrowed->descriptor == nullptr) {
                return Reflect::bridgeUnexpected(Reflect::BridgeErrorCode::BorrowExpired,
                                                 "borrowed object has expired");
            }
            return PinnedNativeTarget{
                    .guard      = {},
                    .keepAlive  = {},
                    .rawPtr     = rec->borrowed->rawPtr,
                    .descriptor = rec->borrowed->descriptor,
                    .isConst    = rec->borrowed->isConst,
            };
        }
        return Reflect::bridgeUnexpected(Reflect::BridgeErrorCode::ObjectRevoked, "object is no longer available");
    }

    auto fromV8Impl(v8::Isolate*                        isolate,
                    v8::Local<v8::Context>              context,
                    v8::Local<v8::Value>                value,
                    Reflect::BorrowLease*               activeLease,
                    std::vector<v8::Local<v8::Object>>& seen,
                    std::size_t                         depth) -> Expected<Reflect::BridgeValue>;

    auto fromV8WithSchemaImpl(v8::Isolate*                        isolate,
                              v8::Local<v8::Context>              context,
                              v8::Local<v8::Value>                value,
                              const Reflect::TypeSchema*          schema,
                              Reflect::BorrowLease*               activeLease,
                              bool                                snapshotPlainObjects,
                              std::vector<v8::Local<v8::Object>>& seen,
                              std::size_t                         depth) -> Expected<Reflect::BridgeValue>;

    void throwBridgeError(v8::Isolate* isolate, const Error& err) {
        const auto msg  = normalizeErrorMessage(err.message);
        const auto text = msg.empty() ? std::string_view{"unknown error"} : std::string_view{msg};
        if (err.code == static_cast<std::int32_t>(Reflect::BridgeErrorCode::TypeMismatch) ||
            err.code == static_cast<std::int32_t>(Reflect::BridgeErrorCode::ReadonlyViolation)) {
            isolate->ThrowException(v8::Exception::TypeError(v8Str(isolate, text)));
            return;
        }
        if (err.code == static_cast<std::int32_t>(Reflect::BridgeErrorCode::IntegerOverflow) ||
            err.code == static_cast<std::int32_t>(Reflect::BridgeErrorCode::EnumOutOfRange)) {
            isolate->ThrowException(v8::Exception::RangeError(v8Str(isolate, text)));
            return;
        }
        isolate->ThrowException(v8::Exception::Error(v8Str(isolate, text)));
    }

    class ScopedJsValue final : public Alka::Value {
    public:
        ScopedJsValue() = default;

        ScopedJsValue(Alka::ConvertCtx& cx, const v8::Local<v8::Value> val) : Alka::Value(cx, val) {}

        [[nodiscard]] static auto make(v8::Isolate*                 isolate,
                                       const v8::Local<v8::Context> context,
                                       const v8::Local<v8::Value>   val) -> ScopedJsValue {
            Alka::ConvertCtx cx{isolate, context};
            return ScopedJsValue{cx, val};
        }

        using Value::enter;
    };

    class JsBridgeCallable final : public Reflect::BridgeCallableImpl {
    public:
        JsBridgeCallable(v8::Isolate* isolate, const v8::Local<v8::Context> context, const v8::Local<v8::Function> fn)
            : mFn(ScopedJsValue::make(isolate, context, fn)),
              mDispatcher(isolate),
              mOwnerPlugin(Reflect::currentOwnerPluginName()) {}

        [[nodiscard]] auto ownerPlugin() const noexcept -> std::string_view override {
            return mOwnerPlugin;
        }

        [[nodiscard]] bool alive() const noexcept override {
            return mFn.valid() && mDispatcher.alive();
        }

        [[nodiscard]] bool canInvokeSyncHere() const noexcept override {
            return mDispatcher.link() && mDispatcher.link()->onIsolateThread();
        }

        [[nodiscard]] auto nativeTag() const noexcept -> std::uint64_t override {
            return kJsCallableTag;
        }

        [[nodiscard]] bool belongsTo(v8::Isolate* isolate) const noexcept {
            return mFn.valid() && mFn.belongsTo(isolate);
        }

        [[nodiscard]] auto localFunction(v8::Isolate* isolate) const -> v8::Local<v8::Function> {
            return mFn.local(isolate).As<v8::Function>();
        }

        [[nodiscard]] auto invoke(const std::span<const Reflect::BridgeValue> args)
                -> Expected<Reflect::BridgeValue> override {
            if (!alive()) {
                return Reflect::bridgeUnexpected(Reflect::BridgeErrorCode::ObjectRevoked,
                                                 "callback is no longer available");
            }
            if (!canInvokeSyncHere()) {
                return Reflect::bridgeUnexpected(
                        Reflect::BridgeErrorCode::CrossThreadSyncCallForbidden,
                        "cannot synchronously call a JavaScript function from a background thread");
            }
            auto res = mFn.enter<Expected<Reflect::BridgeValue>>(
                    [&](const Alka::ConvertCtx&    cx,
                        const v8::Local<v8::Value> fnVal) -> Alka::Result<Expected<Reflect::BridgeValue>> {
                        std::vector<v8::Local<v8::Value>> argv;
                        argv.reserve(args.size());
                        for (std::size_t i = 0; i < args.size(); ++i) {
                            auto jsArg = bridgeValueToV8(cx.mIsolate, cx.mContext, args[i]);
                            if (!jsArg) {
                                return Expected<Reflect::BridgeValue>{unexpected(Reflect::prependErrorPath(
                                        std::move(jsArg).error(), "arg[" + std::to_string(i) + "]"))};
                            }
                            argv.push_back(*jsArg);
                        }
                        const v8::TryCatch   tryCatch(cx.mIsolate);
                        v8::Local<v8::Value> jsRet;
                        if (!fnVal.As<v8::Function>()
                                     ->Call(cx.mContext,
                                            v8::Undefined(cx.mIsolate),
                                            static_cast<int>(argv.size()),
                                            argv.empty() ? nullptr : argv.data())
                                     .ToLocal(&jsRet)) {
                            return Expected<Reflect::BridgeValue>{Reflect::bridgeUnexpected(
                                    Reflect::BridgeErrorCode::ExecutionFailed,
                                    extractExceptionMessage(cx.mIsolate, cx.mContext, tryCatch))};
                        }
                        return bridgeValueFromV8(cx.mIsolate, cx.mContext, jsRet);
                    });
            if (!res) {
                return Reflect::bridgeUnexpected(Reflect::BridgeErrorCode::ExecutionFailed, res.error().mMessage);
            }
            return std::move(*res);
        }

        [[nodiscard]] auto post(std::vector<Reflect::BridgeValue> args) -> Expected<void> override {
            if (!alive()) {
                return Reflect::bridgeUnexpected(Reflect::BridgeErrorCode::ObjectRevoked,
                                                 "JavaScript runtime is no longer available");
            }
            if (canInvokeSyncHere()) {
                auto syncRes = invoke(args);
                if (!syncRes) {
                    return unexpected(std::move(syncRes).error());
                }
                return {};
            }
            const ScopedJsValue fnCopy = mFn;
            const bool          posted = mDispatcher.post([fnCopy, capturedArgs = std::move(args)]() mutable {
                (void) fnCopy.enter<void>(
                        [&](const Alka::ConvertCtx& cx, const v8::Local<v8::Value> fnVal) -> Alka::Result<void> {
                            std::vector<v8::Local<v8::Value>> argv;
                            argv.reserve(capturedArgs.size());
                            for (std::size_t i = 0; i < capturedArgs.size(); ++i) {
                                auto jsArg = bridgeValueToV8(cx.mIsolate, cx.mContext, capturedArgs[i]);
                                if (!jsArg) {
                                    reflectLogger().error("Async JS callback arg[{}]: {}", i, jsArg.error().message);
                                    return {};
                                }
                                argv.push_back(*jsArg);
                            }
                            const v8::TryCatch tryCatch(cx.mIsolate);
                            (void) fnVal.As<v8::Function>()->Call(cx.mContext,
                                                                  v8::Undefined(cx.mIsolate),
                                                                  static_cast<int>(argv.size()),
                                                                  argv.empty() ? nullptr : argv.data());
                            if (tryCatch.HasCaught()) {
                                reflectLogger().error("Async JS callback threw: {}",
                                                      extractExceptionMessage(cx.mIsolate, cx.mContext, tryCatch));
                            }
                            return {};
                        });
            });
            if (!posted) {
                return Reflect::bridgeUnexpected(Reflect::BridgeErrorCode::ObjectRevoked,
                                                 "failed to schedule callback on JavaScript thread");
            }
            return {};
        }

        [[nodiscard]] auto invokeAsync(std::vector<Reflect::BridgeValue> args) -> Reflect::BridgeAsync override {
            auto asyncOut = std::make_shared<Reflect::BridgeAsyncState>();
            if (!alive()) {
                asyncOut->reject(Reflect::bridgeError(Reflect::BridgeErrorCode::ObjectRevoked,
                                                      "callback is no longer available"));
                return asyncOut;
            }
            auto runOnJs = [fnCopy = mFn, capturedArgs = std::move(args), asyncOut]() mutable {
                auto entered = fnCopy.enter<void>([&](Alka::ConvertCtx&          cx,
                                                      const v8::Local<v8::Value> fnVal) -> Alka::Result<void> {
                    std::vector<v8::Local<v8::Value>> argv;
                    argv.reserve(capturedArgs.size());
                    for (std::size_t i = 0; i < capturedArgs.size(); ++i) {
                        auto jsArg = bridgeValueToV8(cx.mIsolate, cx.mContext, capturedArgs[i]);
                        if (!jsArg) {
                            asyncOut->reject(Reflect::prependErrorPath(std::move(jsArg).error(),
                                                                       "arg[" + std::to_string(i) + "]"));
                            return {};
                        }
                        argv.push_back(*jsArg);
                    }
                    const v8::TryCatch   tryCatch(cx.mIsolate);
                    v8::Local<v8::Value> jsRet;
                    if (!fnVal.As<v8::Function>()
                                 ->Call(cx.mContext,
                                        v8::Undefined(cx.mIsolate),
                                        static_cast<int>(argv.size()),
                                        argv.empty() ? nullptr : argv.data())
                                 .ToLocal(&jsRet)) {
                        asyncOut->reject(
                                Reflect::bridgeError(Reflect::BridgeErrorCode::ExecutionFailed,
                                                     extractExceptionMessage(cx.mIsolate, cx.mContext, tryCatch)));
                        return {};
                    }
                    auto converted = bridgeValueFromV8(cx.mIsolate, cx.mContext, jsRet);
                    if (!converted) {
                        asyncOut->reject(std::move(converted).error());
                        return {};
                    }
                    if (auto* nestedPromise = std::get_if<Reflect::BridgeAsync>(&converted->data);
                        nestedPromise != nullptr && *nestedPromise) {
                        (*nestedPromise)->then([asyncOut](const Expected<Reflect::BridgeValue>& res) {
                            asyncOut->settle(res);
                        });
                    } else {
                        asyncOut->resolve(std::move(*converted));
                    }
                    return {};
                });
                if (!entered) {
                    asyncOut->reject(
                            Reflect::bridgeError(Reflect::BridgeErrorCode::ExecutionFailed, entered.error().mMessage));
                }
            };

            if (canInvokeSyncHere()) {
                runOnJs();
            } else if (!mDispatcher.post(std::move(runOnJs))) {
                asyncOut->reject(Reflect::bridgeError(Reflect::BridgeErrorCode::ObjectRevoked,
                                                      "JavaScript runtime is no longer available"));
            }
            return asyncOut;
        }

    private:
        ScopedJsValue    mFn;
        Alka::Dispatcher mDispatcher;
        std::string      mOwnerPlugin;
    };

    class JsRemoteObject final : public Reflect::RemoteObjectImpl {
    public:
        JsRemoteObject(v8::Isolate* isolate, const v8::Local<v8::Context> context, const v8::Local<v8::Object> obj)
            : mObj(ScopedJsValue::make(isolate, context, obj)), mDispatcher(isolate) {}

        [[nodiscard]] bool alive() const noexcept override {
            return mObj.valid() && mDispatcher.alive();
        }

        [[nodiscard]] bool canAccessSyncHere() const noexcept override {
            return mDispatcher.link() && mDispatcher.link()->onIsolateThread();
        }

        [[nodiscard]] auto nativeTag() const noexcept -> std::uint64_t override {
            return kJsRemoteTag;
        }

        [[nodiscard]] bool belongsTo(v8::Isolate* isolate) const noexcept {
            return mObj.valid() && mObj.belongsTo(isolate);
        }

        [[nodiscard]] auto localObject(v8::Isolate* isolate) const -> v8::Local<v8::Object> {
            return mObj.local(isolate).As<v8::Object>();
        }

        [[nodiscard]] auto hasProperty(const std::string_view key) -> Expected<bool> override {
            if (!alive()) {
                return Reflect::bridgeUnexpected(Reflect::BridgeErrorCode::ObjectRevoked,
                                                 "object is no longer available");
            }
            if (!canAccessSyncHere()) {
                return Reflect::bridgeUnexpected(
                        Reflect::BridgeErrorCode::CrossThreadSyncCallForbidden,
                        "cannot synchronously inspect JavaScript object from a background thread");
            }
            auto res = mObj.enter<Expected<bool>>([&](const Alka::ConvertCtx&    cx,
                                                      const v8::Local<v8::Value> val) -> Alka::Result<Expected<bool>> {
                const v8::TryCatch tryCatch(cx.mIsolate);
                bool               found = false;
                if (!val.As<v8::Object>()->Has(cx.mContext, v8Str(cx.mIsolate, key)).To(&found)) {
                    return Expected<bool>{
                            Reflect::bridgeUnexpected(Reflect::BridgeErrorCode::ExecutionFailed,
                                                      extractExceptionMessage(cx.mIsolate, cx.mContext, tryCatch))};
                }
                return Expected<bool>{found};
            });
            if (!res) {
                return Reflect::bridgeUnexpected(Reflect::BridgeErrorCode::ExecutionFailed, res.error().mMessage);
            }
            return std::move(*res);
        }

        [[nodiscard]] auto getProperty(const std::string_view key) -> Expected<Reflect::BridgeValue> override {
            if (!alive()) {
                return Reflect::bridgeUnexpected(Reflect::BridgeErrorCode::ObjectRevoked,
                                                 "object is no longer available");
            }
            if (!canAccessSyncHere()) {
                return Reflect::bridgeUnexpected(
                        Reflect::BridgeErrorCode::CrossThreadSyncCallForbidden,
                        "cannot synchronously read JavaScript property from a background thread");
            }
            auto res = mObj.enter<Expected<Reflect::BridgeValue>>(
                    [&](const Alka::ConvertCtx&    cx,
                        const v8::Local<v8::Value> val) -> Alka::Result<Expected<Reflect::BridgeValue>> {
                        const v8::TryCatch   tryCatch(cx.mIsolate);
                        v8::Local<v8::Value> propVal;
                        if (!val.As<v8::Object>()->Get(cx.mContext, v8Str(cx.mIsolate, key)).ToLocal(&propVal)) {
                            return Expected<Reflect::BridgeValue>{Reflect::bridgeUnexpected(
                                    Reflect::BridgeErrorCode::ExecutionFailed,
                                    extractExceptionMessage(cx.mIsolate, cx.mContext, tryCatch))};
                        }
                        return bridgeValueFromV8(cx.mIsolate, cx.mContext, propVal);
                    });
            if (!res) {
                return Reflect::bridgeUnexpected(Reflect::BridgeErrorCode::ExecutionFailed, res.error().mMessage);
            }
            return std::move(*res);
        }

        [[nodiscard]] auto setProperty(const std::string_view key, Reflect::BridgeValue value)
                -> Expected<void> override {
            if (!alive()) {
                return Reflect::bridgeUnexpected(Reflect::BridgeErrorCode::ObjectRevoked,
                                                 "object is no longer available");
            }
            if (!canAccessSyncHere()) {
                return Reflect::bridgeUnexpected(
                        Reflect::BridgeErrorCode::CrossThreadSyncCallForbidden,
                        "cannot synchronously modify JavaScript property from a background thread");
            }
            auto res = mObj.enter<Expected<void>>(
                    [&](const Alka::ConvertCtx& cx, const v8::Local<v8::Value> val) -> Alka::Result<Expected<void>> {
                        auto jsVal = bridgeValueToV8(cx.mIsolate, cx.mContext, value);
                        if (!jsVal) {
                            return Expected<void>{unexpected(std::move(jsVal).error())};
                        }
                        const v8::TryCatch tryCatch(cx.mIsolate);
                        bool               ok = false;
                        if (!val.As<v8::Object>()->Set(cx.mContext, v8Str(cx.mIsolate, key), *jsVal).To(&ok) || !ok) {
                            return Expected<void>{Reflect::bridgeUnexpected(
                                    Reflect::BridgeErrorCode::ExecutionFailed,
                                    tryCatch.HasCaught() ? extractExceptionMessage(cx.mIsolate, cx.mContext, tryCatch)
                                                         : "failed to set property '" + std::string(key) + "'")};
                        }
                        return Expected<void>{};
                    });
            if (!res) {
                return Reflect::bridgeUnexpected(Reflect::BridgeErrorCode::ExecutionFailed, res.error().mMessage);
            }
            return std::move(*res);
        }

        [[nodiscard]] auto propertyNames() -> Expected<std::vector<std::string>> override {
            if (!alive()) {
                return Reflect::bridgeUnexpected(Reflect::BridgeErrorCode::ObjectRevoked,
                                                 "object is no longer available");
            }
            if (!canAccessSyncHere()) {
                return Reflect::bridgeUnexpected(
                        Reflect::BridgeErrorCode::CrossThreadSyncCallForbidden,
                        "cannot synchronously enumerate JavaScript properties from a background thread");
            }
            auto res = mObj.enter<Expected<std::vector<std::string>>>(
                    [&](const Alka::ConvertCtx&    cx,
                        const v8::Local<v8::Value> val) -> Alka::Result<Expected<std::vector<std::string>>> {
                        return Expected<std::vector<std::string>>{objectOwnKeys(cx.mContext, val.As<v8::Object>())};
                    });
            if (!res) {
                return Reflect::bridgeUnexpected(Reflect::BridgeErrorCode::ExecutionFailed, res.error().mMessage);
            }
            return std::move(*res);
        }

        [[nodiscard]] auto invokeMethod(const std::string_view method, const std::span<const Reflect::BridgeValue> args)
                -> Expected<Reflect::BridgeValue> override {
            if (!alive()) {
                return Reflect::bridgeUnexpected(Reflect::BridgeErrorCode::ObjectRevoked,
                                                 "object is no longer available");
            }
            if (!canAccessSyncHere()) {
                return Reflect::bridgeUnexpected(
                        Reflect::BridgeErrorCode::CrossThreadSyncCallForbidden,
                        "cannot synchronously call JavaScript method from a background thread");
            }
            auto res = mObj.enter<Expected<Reflect::BridgeValue>>(
                    [&](const Alka::ConvertCtx&    cx,
                        const v8::Local<v8::Value> val) -> Alka::Result<Expected<Reflect::BridgeValue>> {
                        const auto           obj = val.As<v8::Object>();
                        const v8::TryCatch   tryCatch(cx.mIsolate);
                        v8::Local<v8::Value> fnVal;
                        if (!obj->Get(cx.mContext, v8Str(cx.mIsolate, method)).ToLocal(&fnVal) ||
                            !fnVal->IsFunction()) {
                            return Expected<Reflect::BridgeValue>{Reflect::bridgeUnexpected(
                                    Reflect::BridgeErrorCode::MemberNotFound,
                                    "method '" + std::string(method) + "' not found on object")};
                        }
                        std::vector<v8::Local<v8::Value>> argv;
                        argv.reserve(args.size());
                        for (std::size_t i = 0; i < args.size(); ++i) {
                            auto jsArg = bridgeValueToV8(cx.mIsolate, cx.mContext, args[i]);
                            if (!jsArg) {
                                return Expected<Reflect::BridgeValue>{unexpected(Reflect::prependErrorPath(
                                        std::move(jsArg).error(), "arg[" + std::to_string(i) + "]"))};
                            }
                            argv.push_back(*jsArg);
                        }
                        v8::Local<v8::Value> jsRet;
                        if (!fnVal.As<v8::Function>()
                                     ->Call(cx.mContext,
                                            obj,
                                            static_cast<int>(argv.size()),
                                            argv.empty() ? nullptr : argv.data())
                                     .ToLocal(&jsRet)) {
                            return Expected<Reflect::BridgeValue>{Reflect::bridgeUnexpected(
                                    Reflect::BridgeErrorCode::ExecutionFailed,
                                    extractExceptionMessage(cx.mIsolate, cx.mContext, tryCatch))};
                        }
                        return bridgeValueFromV8(cx.mIsolate, cx.mContext, jsRet);
                    });
            if (!res) {
                return Reflect::bridgeUnexpected(Reflect::BridgeErrorCode::ExecutionFailed, res.error().mMessage);
            }
            return std::move(*res);
        }

        [[nodiscard]] auto postMethod(const std::string_view method, std::vector<Reflect::BridgeValue> args)
                -> Expected<void> override {
            if (canAccessSyncHere()) {
                if (auto syncRes = invokeMethod(method, args); !syncRes) {
                    return unexpected(std::move(syncRes).error());
                }
                return {};
            }
            if (!mDispatcher.alive()) {
                return Reflect::bridgeUnexpected(Reflect::BridgeErrorCode::ObjectRevoked,
                                                 "JavaScript runtime is no longer available");
            }
            std::string         methodStr{method};
            const ScopedJsValue objCopy = mObj;
            const bool          posted  = mDispatcher.post([objCopy,
                                                            methodName   = std::move(methodStr),
                                                            capturedArgs = std::move(args)]() mutable {
                (void) objCopy.enter<void>([&](const Alka::ConvertCtx&    cx,
                                               const v8::Local<v8::Value> val) -> Alka::Result<void> {
                    const auto           obj = val.As<v8::Object>();
                    const v8::TryCatch   tryCatch(cx.mIsolate);
                    v8::Local<v8::Value> fnVal;
                    if (!obj->Get(cx.mContext, v8Str(cx.mIsolate, methodName)).ToLocal(&fnVal) ||
                        !fnVal->IsFunction()) {
                        if (tryCatch.HasCaught()) {
                            reflectLogger().error("Async JS method '{}' lookup threw: {}",
                                                  methodName,
                                                  extractExceptionMessage(cx.mIsolate, cx.mContext, tryCatch));
                        } else {
                            reflectLogger().error("Async JS method '{}' is not a function", methodName);
                        }
                        return {};
                    }
                    std::vector<v8::Local<v8::Value>> argv;
                    argv.reserve(capturedArgs.size());
                    for (std::size_t i = 0; i < capturedArgs.size(); ++i) {
                        auto jsArg = bridgeValueToV8(cx.mIsolate, cx.mContext, capturedArgs[i]);
                        if (!jsArg) {
                            reflectLogger().error(
                                    "Async JS method '{}' arg[{}]: {}", methodName, i, jsArg.error().message);
                            return {};
                        }
                        argv.push_back(*jsArg);
                    }
                    (void) fnVal.As<v8::Function>()->Call(
                            cx.mContext, obj, static_cast<int>(argv.size()), argv.empty() ? nullptr : argv.data());
                    if (tryCatch.HasCaught()) {
                        reflectLogger().error("Async JS method '{}' threw: {}",
                                              methodName,
                                              extractExceptionMessage(cx.mIsolate, cx.mContext, tryCatch));
                    }
                    return {};
                });
            });
            if (!posted) {
                return Reflect::bridgeUnexpected(Reflect::BridgeErrorCode::ObjectRevoked,
                                                 "failed to schedule method call on JavaScript thread");
            }
            return {};
        }

        [[nodiscard]] auto invokeMethodAsync(const std::string_view method, std::vector<Reflect::BridgeValue> args)
                -> Reflect::BridgeAsync override {
            auto        asyncOut = std::make_shared<Reflect::BridgeAsyncState>();
            std::string methodStr{method};
            auto        runOnJs = [objCopy      = mObj,
                                   methodName   = std::move(methodStr),
                                   capturedArgs = std::move(args),
                                   asyncOut]() mutable {
                auto entered = objCopy.enter<void>([&](Alka::ConvertCtx&          cx,
                                                       const v8::Local<v8::Value> val) -> Alka::Result<void> {
                    const auto           obj = val.As<v8::Object>();
                    const v8::TryCatch   tryCatch(cx.mIsolate);
                    v8::Local<v8::Value> fnVal;
                    if (!obj->Get(cx.mContext, v8Str(cx.mIsolate, methodName)).ToLocal(&fnVal) ||
                        !fnVal->IsFunction()) {
                        asyncOut->reject(Reflect::bridgeError(Reflect::BridgeErrorCode::MemberNotFound,
                                                              "method '" + methodName + "' not found on object"));
                        return {};
                    }
                    std::vector<v8::Local<v8::Value>> argv;
                    argv.reserve(capturedArgs.size());
                    for (std::size_t i = 0; i < capturedArgs.size(); ++i) {
                        auto jsArg = bridgeValueToV8(cx.mIsolate, cx.mContext, capturedArgs[i]);
                        if (!jsArg) {
                            asyncOut->reject(Reflect::prependErrorPath(std::move(jsArg).error(),
                                                                       "arg[" + std::to_string(i) + "]"));
                            return {};
                        }
                        argv.push_back(*jsArg);
                    }
                    v8::Local<v8::Value> jsRet;
                    if (!fnVal.As<v8::Function>()
                                 ->Call(cx.mContext,
                                        obj,
                                        static_cast<int>(argv.size()),
                                        argv.empty() ? nullptr : argv.data())
                                 .ToLocal(&jsRet)) {
                        asyncOut->reject(
                                Reflect::bridgeError(Reflect::BridgeErrorCode::ExecutionFailed,
                                                     extractExceptionMessage(cx.mIsolate, cx.mContext, tryCatch)));
                        return {};
                    }
                    auto converted = bridgeValueFromV8(cx.mIsolate, cx.mContext, jsRet);
                    if (!converted) {
                        asyncOut->reject(std::move(converted).error());
                        return {};
                    }
                    if (auto* nestedPromise = std::get_if<Reflect::BridgeAsync>(&converted->data);
                        nestedPromise != nullptr && *nestedPromise) {
                        (*nestedPromise)->then([asyncOut](const Expected<Reflect::BridgeValue>& res) {
                            asyncOut->settle(res);
                        });
                    } else {
                        asyncOut->resolve(std::move(*converted));
                    }
                    return {};
                });
                if (!entered) {
                    asyncOut->reject(
                            Reflect::bridgeError(Reflect::BridgeErrorCode::ExecutionFailed, entered.error().mMessage));
                }
            };

            if (canAccessSyncHere()) {
                runOnJs();
            } else if (!mDispatcher.post(std::move(runOnJs))) {
                asyncOut->reject(Reflect::bridgeError(Reflect::BridgeErrorCode::ObjectRevoked,
                                                      "JavaScript runtime is no longer available"));
            }
            return asyncOut;
        }

        [[nodiscard]] auto getPropertyAsync(const std::string_view key) -> Reflect::BridgeAsync override {
            auto        asyncOut = std::make_shared<Reflect::BridgeAsyncState>();
            std::string keyStr{key};
            auto        runOnJs = [objCopy = mObj, propKey = std::move(keyStr), asyncOut]() mutable {
                auto entered = objCopy.enter<void>([&](const Alka::ConvertCtx&    cx,
                                                       const v8::Local<v8::Value> val) -> Alka::Result<void> {
                    const v8::TryCatch   tryCatch(cx.mIsolate);
                    v8::Local<v8::Value> propVal;
                    if (!val.As<v8::Object>()->Get(cx.mContext, v8Str(cx.mIsolate, propKey)).ToLocal(&propVal)) {
                        asyncOut->reject(
                                Reflect::bridgeError(Reflect::BridgeErrorCode::ExecutionFailed,
                                                     extractExceptionMessage(cx.mIsolate, cx.mContext, tryCatch)));
                        return {};
                    }
                    if (auto converted = bridgeValueFromV8(cx.mIsolate, cx.mContext, propVal); !converted) {
                        asyncOut->reject(std::move(converted).error());
                    } else {
                        asyncOut->resolve(std::move(*converted));
                    }
                    return {};
                });
                if (!entered) {
                    asyncOut->reject(
                            Reflect::bridgeError(Reflect::BridgeErrorCode::ExecutionFailed, entered.error().mMessage));
                }
            };

            if (canAccessSyncHere()) {
                runOnJs();
            } else if (!mDispatcher.post(std::move(runOnJs))) {
                asyncOut->reject(Reflect::bridgeError(Reflect::BridgeErrorCode::ObjectRevoked,
                                                      "JavaScript runtime is no longer available"));
            }
            return asyncOut;
        }

    private:
        ScopedJsValue    mObj;
        Alka::Dispatcher mDispatcher;
    };

#if CLOVER_HAS_V8_FAST_API
    template <class O>
    concept FastOptionsCarryExternalData = requires(O& options) {
        options.isolate;
        options.data.template As<v8::External>()->Value();
    };

    template <Reflect::FastScalarKind K>
    struct FastReturnCpp {
        using Type = void;
    };
    template <>
    struct FastReturnCpp<Reflect::FastScalarKind::Bool> {
        using Type = bool;
    };
    template <>
    struct FastReturnCpp<Reflect::FastScalarKind::Int32> {
        using Type = std::int32_t;
    };
    template <>
    struct FastReturnCpp<Reflect::FastScalarKind::Uint32> {
        using Type = std::uint32_t;
    };
    template <>
    struct FastReturnCpp<Reflect::FastScalarKind::Float64> {
        using Type = double;
    };

    template <bool IsBool>
    using FastAbiParam = std::conditional_t<IsBool, bool, double>;

    [[nodiscard]] inline bool packFastSlot(const Reflect::FastScalarKind kind,
                                           const bool                    rawBool,
                                           const double                  rawNum,
                                           Reflect::FastScalarSlot&      outSlot,
                                           Error&                        outErr) noexcept {
        switch (kind) {
        case Reflect::FastScalarKind::Bool:
            outSlot.b = rawBool;
            return true;
        case Reflect::FastScalarKind::Float64:
            outSlot.f64 = rawNum;
            return true;
        case Reflect::FastScalarKind::Int32: {
            if (!std::isfinite(rawNum) || std::trunc(rawNum) != rawNum ||
                rawNum < static_cast<double>((std::numeric_limits<std::int32_t>::min)()) ||
                rawNum > static_cast<double>((std::numeric_limits<std::int32_t>::max)())) {
                outErr = Reflect::bridgeError(Reflect::BridgeErrorCode::IntegerOverflow,
                                              "number is not a valid 32-bit signed integer");
                return false;
            }
            outSlot.i32 = static_cast<std::int32_t>(rawNum);
            return true;
        }
        case Reflect::FastScalarKind::Uint32: {
            if (!std::isfinite(rawNum) || std::trunc(rawNum) != rawNum || rawNum < 0.0 ||
                rawNum > static_cast<double>((std::numeric_limits<std::uint32_t>::max)())) {
                outErr = Reflect::bridgeError(Reflect::BridgeErrorCode::IntegerOverflow,
                                              "number is not a valid 32-bit unsigned integer");
                return false;
            }
            outSlot.u32 = static_cast<std::uint32_t>(rawNum);
            return true;
        }
        case Reflect::FastScalarKind::None:
        case Reflect::FastScalarKind::Void:
            break;
        }
        outErr = Reflect::bridgeError(Reflect::BridgeErrorCode::TypeMismatch, "unsupported fast scalar parameter");
        return false;
    }

    template <class T>
    [[nodiscard]] inline bool packFastArgValue(const Reflect::FastScalarKind kind,
                                               const T                       raw,
                                               Reflect::FastScalarSlot&      outSlot,
                                               Error&                        outErr) noexcept {
        if constexpr (std::same_as<T, bool>) {
            return packFastSlot(kind, raw, 0.0, outSlot, outErr);
        } else {
            return packFastSlot(kind, false, raw, outSlot, outErr);
        }
    }

    template <Reflect::FastScalarKind RetK>
    [[nodiscard]] inline auto unpackFastReturn(const Reflect::FastScalarSlot& slot) noexcept ->
            typename FastReturnCpp<RetK>::Type {
        if constexpr (RetK == Reflect::FastScalarKind::Bool) {
            return slot.b;
        } else if constexpr (RetK == Reflect::FastScalarKind::Int32) {
            return slot.i32;
        } else if constexpr (RetK == Reflect::FastScalarKind::Uint32) {
            return slot.u32;
        } else if constexpr (RetK == Reflect::FastScalarKind::Float64) {
            return slot.f64;
        }
    }

    template <Reflect::FastScalarKind RetK, bool... ParamIsBool>
    auto fastMethodTrampoline(v8::Local<v8::Value> receiver,
                              FastAbiParam<ParamIsBool>... rawArgs,
                              v8::FastApiCallbackOptions& options) -> typename FastReturnCpp<RetK>::Type {
        using RetT = typename FastReturnCpp<RetK>::Type;
        if constexpr (!FastOptionsCarryExternalData<v8::FastApiCallbackOptions>) {
            if constexpr (!std::is_void_v<RetT>) {
                return RetT{};
            }
        } else {
            v8::Isolate* isolate = options.isolate;
            const auto*  site =
                    options.data.IsEmpty()
                            ? nullptr
                            : static_cast<const BoundMethodSite*>(options.data.template As<v8::External>()->Value());
            if (site == nullptr || site->method == nullptr || site->method->fast.invoke == nullptr ||
                receiver.IsEmpty() || !receiver->IsObject()) {
                const v8::HandleScope scope(isolate);
                throwBridgeError(
                        isolate,
                        Reflect::bridgeError(Reflect::BridgeErrorCode::TypeMismatch, "invalid fast-call receiver"));
                if constexpr (!std::is_void_v<RetT>) {
                    return RetT{};
                } else {
                    return;
                }
            }

            const auto* rec    = unwrapSignatureVerifiedRecord(receiver.As<v8::Object>());
            auto        pinned = pinWrapperRecord(rec);
            if (!pinned) {
                const v8::HandleScope scope(isolate);
                throwBridgeError(isolate, pinned.error());
                if constexpr (!std::is_void_v<RetT>) {
                    return RetT{};
                } else {
                    return;
                }
            }

            void* targetPtr = pinned->descriptor->castTo(pinned->rawPtr, site->ownerDesc->typeId);
            if (targetPtr == nullptr) {
                const v8::HandleScope scope(isolate);
                throwBridgeError(
                        isolate,
                        Reflect::bridgeError(Reflect::BridgeErrorCode::TypeMismatch, "receiver class mismatch"));
                if constexpr (!std::is_void_v<RetT>) {
                    return RetT{};
                } else {
                    return;
                }
            }

            std::array<Reflect::FastScalarSlot, 4> slots{};
            Error                                  argErr{};
            std::size_t                            argIdx = 0;
            bool                                   ok     = true;
            ((ok = ok && packFastArgValue(site->method->fast.paramKinds[argIdx], rawArgs, slots[argIdx], argErr) &&
                   (++argIdx, true)),
             ...);
            if (!ok) {
                const v8::HandleScope scope(isolate);
                throwBridgeError(isolate, argErr);
                if constexpr (!std::is_void_v<RetT>) {
                    return RetT{};
                } else {
                    return;
                }
            }

            try {
                auto res = site->method->fast.invoke(targetPtr, pinned->isConst, slots.data());
                if (!res) {
                    const v8::HandleScope scope(isolate);
                    throwBridgeError(isolate, res.error());
                    if constexpr (!std::is_void_v<RetT>) {
                        return RetT{};
                    } else {
                        return;
                    }
                }
                if constexpr (!std::is_void_v<RetT>) {
                    return unpackFastReturn<RetK>(*res);
                }
            } catch (const std::exception& ex) {
                const v8::HandleScope scope(isolate);
                throwBridgeError(isolate, Reflect::bridgeError(Reflect::BridgeErrorCode::ExecutionFailed, ex.what()));
                if constexpr (!std::is_void_v<RetT>) {
                    return RetT{};
                }
            } catch (...) {
                const v8::HandleScope scope(isolate);
                throwBridgeError(
                        isolate,
                        Reflect::bridgeError(Reflect::BridgeErrorCode::ExecutionFailed, "unknown C++ exception"));
                if constexpr (!std::is_void_v<RetT>) {
                    return RetT{};
                }
            }
        }
    }

    template <Reflect::FastScalarKind RetK, bool... ParamIsBool>
    [[nodiscard]] auto cFunctionSingleton() -> const v8::CFunction* {
        static const v8::CFunction fn = v8::CFunction::Make(&fastMethodTrampoline<RetK, ParamIsBool...>);
        return &fn;
    }

    template <Reflect::FastScalarKind RetK, std::size_t Arity, std::size_t Mask = 0>
    [[nodiscard]] auto dispatchFastMask(const std::uint8_t runtimeMask) -> const v8::CFunction* {
        if constexpr (Mask < (std::size_t{1} << Arity)) {
            if (runtimeMask == Mask) {
                return [&]<std::size_t... Is>(std::index_sequence<Is...>) {
                    return cFunctionSingleton<RetK, ((Mask & (std::size_t{1} << Is)) != 0)...>();
                }(std::make_index_sequence<Arity>{});
            }
            return dispatchFastMask<RetK, Arity, Mask + 1>(runtimeMask);
        } else {
            return nullptr;
        }
    }

    template <Reflect::FastScalarKind RetK>
    [[nodiscard]] auto selectFastArity(const std::uint8_t arity, const std::uint8_t boolMask) -> const v8::CFunction* {
        switch (arity) {
        case 0:
            return cFunctionSingleton<RetK>();
        case 1:
            return dispatchFastMask<RetK, 1>(boolMask);
        case 2:
            return dispatchFastMask<RetK, 2>(boolMask);
        case 3:
            return dispatchFastMask<RetK, 3>(boolMask);
        case 4:
            return dispatchFastMask<RetK, 4>(boolMask);
        default:
            return nullptr;
        }
    }

    [[nodiscard]] auto selectFastCFunction(const Reflect::FastMethodDescriptor& fast) -> const v8::CFunction* {
        if constexpr (!FastOptionsCarryExternalData<v8::FastApiCallbackOptions>) {
            (void) fast;
            return nullptr;
        } else {
            if (fast.invoke == nullptr || fast.arity > 4) {
                return nullptr;
            }
            std::uint8_t boolMask = 0;
            for (std::uint8_t i = 0; i < fast.arity; ++i) {
                if (fast.paramKinds[i] == Reflect::FastScalarKind::None ||
                    fast.paramKinds[i] == Reflect::FastScalarKind::Void) {
                    return nullptr;
                }
                if (fast.paramKinds[i] == Reflect::FastScalarKind::Bool) {
                    boolMask |= static_cast<std::uint8_t>(1u << i);
                }
            }
            switch (fast.returnKind) {
            case Reflect::FastScalarKind::Void:
                return selectFastArity<Reflect::FastScalarKind::Void>(fast.arity, boolMask);
            case Reflect::FastScalarKind::Bool:
                return selectFastArity<Reflect::FastScalarKind::Bool>(fast.arity, boolMask);
            case Reflect::FastScalarKind::Int32:
                return selectFastArity<Reflect::FastScalarKind::Int32>(fast.arity, boolMask);
            case Reflect::FastScalarKind::Uint32:
                return selectFastArity<Reflect::FastScalarKind::Uint32>(fast.arity, boolMask);
            case Reflect::FastScalarKind::Float64:
                return selectFastArity<Reflect::FastScalarKind::Float64>(fast.arity, boolMask);
            case Reflect::FastScalarKind::None:
                return nullptr;
            }
            return nullptr;
        }
    }
#endif

    void dynamicCtorCallback(const v8::FunctionCallbackInfo<v8::Value>& args) {
        guardedCallback(args, [&] {
            v8::Isolate* isolate = args.GetIsolate();
            const auto   context = isolate->GetCurrentContext();
            if (!args.IsConstructCall()) {
                isolate->ThrowException(
                        v8::Exception::TypeError(v8Str(isolate, "Class constructor cannot be invoked without 'new'")));
                return;
            }
            auto& st = stateForIsolate(isolate);
            if (args.Length() == 1 && args[0]->StrictEquals(st.internalCtorSentinel.Get(isolate))) {
                return;
            }

            const auto* desc = dataOf<Reflect::ClassDescriptor>(args);
            if (desc == nullptr || desc->ctors.empty()) {
                const std::string name = desc != nullptr ? std::string(desc->name) : std::string("NativeObject");
                isolate->ThrowException(v8::Exception::TypeError(
                        v8Str(isolate, "'" + name + "' cannot be constructed directly from JavaScript")));
                return;
            }

            std::shared_ptr<Reflect::RevocableObjectCell> cell;
            std::optional<Error>                          lastErr;
            const auto                                    argc = static_cast<std::size_t>(args.Length());

            for (const auto& [minArity, maxArity, paramTypes, construct]: desc->ctors) {
                if (construct == nullptr || argc < minArity || argc > maxArity) {
                    continue;
                }
                std::vector<Reflect::BridgeValue> callArgs;
                callArgs.reserve(argc);
                bool convOk = true;
                for (std::size_t i = 0; i < argc; ++i) {
                    Reflect::BorrowScopeGuard  borrowScope;
                    const Reflect::TypeSchema* paramSchema = i < paramTypes.size() ? paramTypes[i] : nullptr;
                    auto                       converted   = bridgeValueFromV8WithSchema(
                            isolate, context, args[static_cast<int>(i)], paramSchema, borrowScope.lease().get(), false);
                    if (!converted) {
                        lastErr = Reflect::prependErrorPath(std::move(converted).error(),
                                                            "arg[" + std::to_string(i) + "]");
                        convOk  = false;
                        break;
                    }
                    callArgs.push_back(std::move(*converted));
                }
                if (!convOk) {
                    continue;
                }
                auto res = construct(callArgs);
                if (res) {
                    cell = std::move(*res);
                    break;
                }
                lastErr = std::move(res).error();
            }
            if (!cell) {
                if (lastErr) {
                    throwBridgeError(isolate, *lastErr);
                } else {
                    throwBridgeError(isolate,
                                     Reflect::bridgeError(Reflect::BridgeErrorCode::ArityMismatch,
                                                          "no constructor of '" + std::string(desc->name) +
                                                                  "' accepts " + std::to_string(argc) +
                                                                  " argument(s)"));
                }
                return;
            }

            auto rec        = std::make_unique<NativeWrapperRecord>();
            rec->isolate    = isolate;
            rec->sharedCell = std::move(cell);
            rec->cacheKey =
                    IdentityCacheKey{.descriptor = desc, .identity = rec->sharedCell->identityKey(), .isConst = false};
            rec->inCache      = true;
            auto*      rawRec = rec.get();
            const auto self   = args.This();
            Alka::Detail::setInternalPointer(self, 0, rawRec, kReflectEmbedderTag);
            if (!self->SetPrivate(context, wrapperPrivateKey(isolate), v8::External::New(isolate, rawRec))
                         .FromMaybe(false)) {
                Alka::Detail::setInternalPointer(self, 0, nullptr, kReflectEmbedderTag);
                isolate->ThrowException(v8::Exception::Error(v8Str(isolate, "failed to initialize native wrapper")));
                return;
            }
            rawRec->weakSelf.Reset(isolate, self);
            rawRec->weakSelf.SetWeak(rawRec, &onWrapperWeakCallback, v8::WeakCallbackType::kParameter);

            std::lock_guard lock(gIsolateMapMutex);
            st.identityCache[rawRec->cacheKey] = rawRec;
            st.wrappers.push_back(std::move(rec));
        });
    }

    template <class CallbackInfo>
    [[nodiscard]] auto holderObjectOf(const CallbackInfo& args) noexcept -> v8::Local<v8::Object> {
        if constexpr (requires { args.HolderV2(); }) {
            return args.HolderV2();
        } else if constexpr (requires { args.Holder(); }) {
            return args.Holder();
        } else {
            return args.This();
        }
    }

    void dynamicMethodCallback(const v8::FunctionCallbackInfo<v8::Value>& args) {
        guardedCallback(args, [&] {
            v8::Isolate* isolate = args.GetIsolate();
            const auto   context = isolate->GetCurrentContext();
            const auto*  rec     = unwrapSignatureVerifiedRecord(holderObjectOf(args));
            auto         pinned  = pinWrapperRecord(rec);
            if (!pinned) {
                throwBridgeError(isolate, pinned.error());
                return;
            }

            const auto* site = dataOf<BoundMethodSite>(args);
            if (site == nullptr || site->method == nullptr || site->method->invoke == nullptr) {
                throwBridgeError(isolate,
                                 Reflect::bridgeError(Reflect::BridgeErrorCode::MemberNotFound,
                                                      "method binding is unavailable"));
                return;
            }
            void* targetPtr = pinned->descriptor->castTo(pinned->rawPtr, site->ownerDesc->typeId);
            if (targetPtr == nullptr) {
                throwBridgeError(isolate,
                                 Reflect::bridgeError(Reflect::BridgeErrorCode::TypeMismatch,
                                                      "method '" + std::string(site->method->name) +
                                                              "' is incompatible with receiver '" +
                                                              std::string(pinned->descriptor->name) + "'"));
                return;
            }

            Reflect::BorrowScopeGuard         borrowScope;
            const auto*                       sig  = site->method->signature;
            const auto                        argc = static_cast<std::size_t>(args.Length());
            std::vector<Reflect::BridgeValue> callArgs;
            callArgs.reserve(argc);
            for (std::size_t i = 0; i < argc; ++i) {
                const Reflect::TypeSchema* paramSchema =
                        sig != nullptr && i < sig->paramTypes.size() ? sig->paramTypes[i] : nullptr;
                auto converted = bridgeValueFromV8WithSchema(
                        isolate, context, args[static_cast<int>(i)], paramSchema, borrowScope.lease().get(), false);
                if (!converted) {
                    throwBridgeError(
                            isolate,
                            Reflect::prependErrorPath(std::move(converted).error(), "arg[" + std::to_string(i) + "]"));
                    return;
                }
                callArgs.push_back(std::move(*converted));
            }

            auto ret = site->method->invoke(targetPtr, pinned->isConst, callArgs, borrowScope.lease().get());
            if (!ret) {
                throwBridgeError(isolate, ret.error());
                return;
            }
            if (ret->isNull()) {
                return;
            }
            auto jsRet = bridgeValueToV8(isolate, context, *ret);
            if (!jsRet) {
                throwBridgeError(isolate, jsRet.error());
                return;
            }
            args.GetReturnValue().Set(*jsRet);
        });
    }

    void dynamicGetterCallback(const v8::FunctionCallbackInfo<v8::Value>& args) {
        guardedCallback(args, [&] {
            v8::Isolate* isolate = args.GetIsolate();
            const auto   context = isolate->GetCurrentContext();
            const auto*  rec     = unwrapSignatureVerifiedRecord(holderObjectOf(args));
            auto         pinned  = pinWrapperRecord(rec);
            if (!pinned) {
                throwBridgeError(isolate, pinned.error());
                return;
            }

            const auto* site = dataOf<BoundPropertySite>(args);
            if (site == nullptr || site->prop == nullptr || site->prop->get == nullptr) {
                return;
            }
            void* targetPtr = pinned->descriptor->castTo(pinned->rawPtr, site->ownerDesc->typeId);
            if (targetPtr == nullptr) {
                return;
            }

            Reflect::BorrowScopeGuard borrowScope;
            auto                      ret = site->prop->get(targetPtr, borrowScope.lease().get());
            if (!ret) {
                throwBridgeError(isolate, ret.error());
                return;
            }
            auto jsVal = bridgeValueToV8(isolate, context, *ret);
            if (!jsVal) {
                throwBridgeError(isolate, jsVal.error());
                return;
            }
            args.GetReturnValue().Set(*jsVal);
        });
    }

    void dynamicSetterCallback(const v8::FunctionCallbackInfo<v8::Value>& args) {
        guardedCallback(args, [&] {
            v8::Isolate* isolate = args.GetIsolate();
            const auto   context = isolate->GetCurrentContext();
            const auto*  rec     = unwrapSignatureVerifiedRecord(holderObjectOf(args));
            auto         pinned  = pinWrapperRecord(rec);
            if (!pinned) {
                throwBridgeError(isolate, pinned.error());
                return;
            }

            const auto* site     = dataOf<BoundPropertySite>(args);
            const auto  propName = site != nullptr && site->prop != nullptr ? std::string(site->prop->name)
                                                                            : std::string("<property>");
            if (pinned->isConst) {
                throwBridgeError(isolate,
                                 Reflect::bridgeError(Reflect::BridgeErrorCode::ReadonlyViolation,
                                                      "cannot assign property '" + propName + "' on read-only '" +
                                                              std::string(pinned->descriptor->name) + "'"));
                return;
            }

            if (site == nullptr || site->prop == nullptr || site->prop->readonly || site->prop->set == nullptr) {
                throwBridgeError(isolate,
                                 Reflect::bridgeError(Reflect::BridgeErrorCode::ReadonlyViolation,
                                                      "property '" + propName + "' on '" +
                                                              std::string(pinned->descriptor->name) +
                                                              "' is read-only"));
                return;
            }

            void* targetPtr = pinned->descriptor->castTo(pinned->rawPtr, site->ownerDesc->typeId);
            if (targetPtr == nullptr) {
                throwBridgeError(isolate,
                                 Reflect::bridgeError(Reflect::BridgeErrorCode::TypeMismatch,
                                                      "property '" + propName + "' is incompatible with receiver"));
                return;
            }

            Reflect::BorrowScopeGuard  borrowScope;
            const v8::Local<v8::Value> rhs       = args.Length() > 0 ? args[0] : v8::Undefined(isolate).As<v8::Value>();
            auto                       converted = bridgeValueFromV8WithSchema(
                    isolate, context, rhs, site->prop->schema, borrowScope.lease().get(), false);
            if (!converted) {
                throwBridgeError(isolate, converted.error());
                return;
            }
            if (auto res = site->prop->set(targetPtr, *converted); !res) {
                throwBridgeError(isolate, res.error());
            }
        });
    }

    [[nodiscard]] auto getOrBuildClassTemplate(v8::Isolate* isolate, const Reflect::ClassDescriptor* desc)
            -> v8::Local<v8::FunctionTemplate> {
        {
            std::lock_guard lock(gIsolateMapMutex);
            if (const auto& st = gIsolateStates[isolate]) {
                if (const auto it = st->templates.find(desc); it != st->templates.end() && !it->second.IsEmpty()) {
                    return it->second.Get(isolate);
                }
            }
        }
        auto& st = stateForIsolate(isolate);

        v8::Local<v8::FunctionTemplate> baseTmpl;
        if (desc->base != nullptr) {
            baseTmpl = getOrBuildClassTemplate(isolate, desc->base);
        }

        const auto tmpl = v8::FunctionTemplate::New(
                isolate, &dynamicCtorCallback, v8::External::New(isolate, const_cast<Reflect::ClassDescriptor*>(desc)));
        tmpl->SetClassName(internKey(isolate, desc->name));
        tmpl->InstanceTemplate()->SetInternalFieldCount(1);

        if (!baseTmpl.IsEmpty()) {
            tmpl->Inherit(baseTmpl);
        }

        const auto signature = v8::Signature::New(isolate, tmpl);
        const auto proto     = tmpl->PrototypeTemplate();
        proto->Set(v8::Symbol::GetToStringTag(isolate),
                   internKey(isolate, desc->name),
                   static_cast<v8::PropertyAttribute>(v8::ReadOnly | v8::DontEnum));

        for (const auto& method: desc->methods) {
            auto site       = std::make_unique<BoundMethodSite>();
            site->ownerDesc = desc;
            site->method    = &method;
            auto* rawSite   = site.get();
            {
                std::lock_guard lock(gIsolateMapMutex);
                st.methodSites.push_back(std::move(site));
            }
            const auto nameStr  = internKey(isolate, method.name);
            const auto siteData = v8::External::New(isolate, rawSite);
            const int  jsLen    = static_cast<int>(method.minArity);
#if CLOVER_HAS_V8_FAST_API
            const v8::CFunction* fastFn = selectFastCFunction(method.fast);
            const auto           fnTmpl = v8::FunctionTemplate::New(isolate,
                                                                    &dynamicMethodCallback,
                                                                    siteData,
                                                                    signature,
                                                                    jsLen,
                                                                    v8::ConstructorBehavior::kThrow,
                                                                    v8::SideEffectType::kHasSideEffect,
                                                                    fastFn);
#else
            const auto fnTmpl = v8::FunctionTemplate::New(
                    isolate, &dynamicMethodCallback, siteData, signature, jsLen, v8::ConstructorBehavior::kThrow);
#endif
            fnTmpl->SetClassName(nameStr);
            proto->Set(nameStr, fnTmpl);
        }

        for (const auto& prop: desc->properties) {
            auto site       = std::make_unique<BoundPropertySite>();
            site->ownerDesc = desc;
            site->prop      = &prop;
            auto* rawSite   = site.get();
            {
                std::lock_guard lock(gIsolateMapMutex);
                st.propertySites.push_back(std::move(site));
            }
            const auto nameStr    = internKey(isolate, prop.name);
            const auto siteData   = v8::External::New(isolate, rawSite);
            const auto getterTmpl = v8::FunctionTemplate::New(
                    isolate, &dynamicGetterCallback, siteData, signature, 0, v8::ConstructorBehavior::kThrow);
            v8::Local<v8::FunctionTemplate> setterTmpl;
            v8::PropertyAttribute           attrs = v8::None;
            if (!prop.readonly && prop.set != nullptr) {
                setterTmpl = v8::FunctionTemplate::New(
                        isolate, &dynamicSetterCallback, siteData, signature, 1, v8::ConstructorBehavior::kThrow);
            } else {
                attrs = v8::ReadOnly;
            }
            proto->SetAccessorProperty(nameStr, getterTmpl, setterTmpl, attrs);
        }

        {
            std::lock_guard lock(gIsolateMapMutex);
            gIsolateStates[isolate]->templates[desc].Reset(isolate, tmpl);
        }
        return tmpl;
    }

    [[nodiscard]] auto instantiateNativeWrapper(v8::Isolate*                         isolate,
                                                const v8::Local<v8::Context>         context,
                                                const Reflect::ClassDescriptor*      desc,
                                                std::unique_ptr<NativeWrapperRecord> rec)
            -> Expected<v8::Local<v8::Value>> {
        const auto              tmpl = getOrBuildClassTemplate(isolate, desc);
        v8::Local<v8::Function> ctor;
        if (!tmpl->GetFunction(context).ToLocal(&ctor)) {
            return Reflect::bridgeUnexpected(Reflect::BridgeErrorCode::ExecutionFailed,
                                             "failed to initialize wrapper for '" + std::string(desc->name) + "'");
        }
        auto&                 st     = stateForIsolate(isolate);
        v8::Local<v8::Value>  argv[] = {st.internalCtorSentinel.Get(isolate)};
        v8::Local<v8::Object> instance;
        const v8::TryCatch    tryCatch(isolate);
        if (!ctor->NewInstance(context, 1, argv).ToLocal(&instance)) {
            return Reflect::bridgeUnexpected(Reflect::BridgeErrorCode::ExecutionFailed,
                                             extractExceptionMessage(isolate, context, tryCatch));
        }

        auto* rawRec = rec.get();
        Alka::Detail::setInternalPointer(instance, 0, rawRec, kReflectEmbedderTag);
        if (!instance->SetPrivate(context, wrapperPrivateKey(isolate), v8::External::New(isolate, rawRec))
                     .FromMaybe(false)) {
            Alka::Detail::setInternalPointer(instance, 0, nullptr, kReflectEmbedderTag);
            return Reflect::bridgeUnexpected(Reflect::BridgeErrorCode::ExecutionFailed,
                                             tryCatch.HasCaught() ? extractExceptionMessage(isolate, context, tryCatch)
                                                                  : "failed to attach native wrapper state");
        }
        rawRec->weakSelf.Reset(isolate, instance);
        rawRec->weakSelf.SetWeak(rawRec, &onWrapperWeakCallback, v8::WeakCallbackType::kParameter);

        {
            std::lock_guard lock(gIsolateMapMutex);
            if (rawRec->inCache) {
                st.identityCache[rawRec->cacheKey] = rawRec;
            }
            st.wrappers.push_back(std::move(rec));
        }
        return instance.As<v8::Value>();
    }

    void cppCallableV8Trampoline(const v8::FunctionCallbackInfo<v8::Value>& args) {
        guardedCallback(args, [&] {
            v8::Isolate* isolate = args.GetIsolate();
            const auto   context = isolate->GetCurrentContext();
            const auto*  rec     = dataOf<CppCallableRecord>(args);
            if (rec == nullptr || !rec->callable) {
                isolate->ThrowException(v8::Exception::Error(v8Str(isolate, "callback is no longer available")));
                return;
            }

            std::vector<Reflect::BridgeValue> callArgs;
            callArgs.reserve(static_cast<std::size_t>(args.Length()));
            for (int i = 0; i < args.Length(); ++i) {
                Reflect::BorrowScopeGuard borrowScope;
                auto converted = bridgeValueFromV8(isolate, context, args[i], borrowScope.lease().get());
                if (!converted) {
                    throwBridgeError(
                            isolate,
                            Reflect::prependErrorPath(std::move(converted).error(), "arg[" + std::to_string(i) + "]"));
                    return;
                }
                callArgs.push_back(std::move(*converted));
            }

            auto ret = rec->callable->invoke(callArgs);
            if (!ret) {
                throwBridgeError(isolate, ret.error());
                return;
            }
            if (ret->isNull()) {
                return;
            }
            auto jsRet = bridgeValueToV8(isolate, context, *ret);
            if (!jsRet) {
                throwBridgeError(isolate, jsRet.error());
                return;
            }
            args.GetReturnValue().Set(*jsRet);
        });
    }

    void onJsPromiseSettled(const v8::FunctionCallbackInfo<v8::Value>& args) {
        v8::Isolate* isolate = args.GetIsolate();
        const auto   context = isolate->GetCurrentContext();
        auto*        rec     = dataOf<PromiseReactionRecord>(args);
        if (rec == nullptr || !rec->cell) {
            return;
        }
        const auto target   = std::exchange(rec->cell->state, nullptr);
        const bool isReject = rec->isReject;
        rec->cell.reset();
        if (!target) {
            return;
        }
        const v8::Local<v8::Value> arg = args.Length() > 0 ? args[0] : v8::Undefined(isolate).As<v8::Value>();
        if (isReject) {
            auto msg = extractValueErrorMessage(isolate, context, arg);
            target->reject(Reflect::bridgeError(Reflect::BridgeErrorCode::ExecutionFailed,
                                                msg.empty() ? "promise rejected" : std::move(msg)));
            return;
        }
        if (auto converted = bridgeValueFromV8(isolate, context, arg); !converted) {
            target->reject(std::move(converted).error());
        } else {
            target->resolve(std::move(*converted));
        }
    }

    [[nodiscard]] auto scalarKindOfView(const v8::Local<v8::ArrayBufferView> view) noexcept
            -> Reflect::ScalarElementKind {
        if (view->IsFloat32Array()) {
            return Reflect::ScalarElementKind::Float32;
        }
        if (view->IsFloat64Array()) {
            return Reflect::ScalarElementKind::Float64;
        }
        if (view->IsInt32Array()) {
            return Reflect::ScalarElementKind::Int32;
        }
        if (view->IsUint32Array()) {
            return Reflect::ScalarElementKind::Uint32;
        }
        if (view->IsInt16Array()) {
            return Reflect::ScalarElementKind::Int16;
        }
        if (view->IsUint16Array()) {
            return Reflect::ScalarElementKind::Uint16;
        }
        if (view->IsInt8Array()) {
            return Reflect::ScalarElementKind::Int8;
        }
        if (view->IsBigInt64Array()) {
            return Reflect::ScalarElementKind::Int64;
        }
        if (view->IsBigUint64Array()) {
            return Reflect::ScalarElementKind::Uint64;
        }
        return Reflect::ScalarElementKind::Uint8;
    }

    template <class BufferHandle>
    [[nodiscard]] auto instantiateTypedViewOnBuffer(const BufferHandle               buffer,
                                                    const std::size_t                byteOffset,
                                                    const std::size_t                byteLength,
                                                    const Reflect::ScalarElementKind kind,
                                                    const bool asArrayBuffer) -> v8::Local<v8::Value> {
        if (asArrayBuffer) {
            return buffer.template As<v8::Value>();
        }
        switch (kind) {
        case Reflect::ScalarElementKind::Uint8:
            return v8::Uint8Array::New(buffer, byteOffset, byteLength).template As<v8::Value>();
        case Reflect::ScalarElementKind::Int8:
            return v8::Int8Array::New(buffer, byteOffset, byteLength).template As<v8::Value>();
        case Reflect::ScalarElementKind::Int16:
            return v8::Int16Array::New(buffer, byteOffset, byteLength / 2).template As<v8::Value>();
        case Reflect::ScalarElementKind::Uint16:
            return v8::Uint16Array::New(buffer, byteOffset, byteLength / 2).template As<v8::Value>();
        case Reflect::ScalarElementKind::Int32:
            return v8::Int32Array::New(buffer, byteOffset, byteLength / 4).template As<v8::Value>();
        case Reflect::ScalarElementKind::Uint32:
            return v8::Uint32Array::New(buffer, byteOffset, byteLength / 4).template As<v8::Value>();
        case Reflect::ScalarElementKind::Int64:
            return v8::BigInt64Array::New(buffer, byteOffset, byteLength / 8).template As<v8::Value>();
        case Reflect::ScalarElementKind::Uint64:
            return v8::BigUint64Array::New(buffer, byteOffset, byteLength / 8).template As<v8::Value>();
        case Reflect::ScalarElementKind::Float32:
            return v8::Float32Array::New(buffer, byteOffset, byteLength / 4).template As<v8::Value>();
        case Reflect::ScalarElementKind::Float64:
            return v8::Float64Array::New(buffer, byteOffset, byteLength / 8).template As<v8::Value>();
        }
        return v8::Uint8Array::New(buffer, byteOffset, byteLength).template As<v8::Value>();
    }

    [[nodiscard]] auto typedBytesToV8(v8::Isolate* isolate, const Reflect::BridgeTypedBytes& typed)
            -> Expected<v8::Local<v8::Value>> {
        if (!typed.buffer.alive()) {
            return Reflect::bridgeUnexpected(Reflect::BridgeErrorCode::BufferDetached,
                                             "buffer has been detached or revoked");
        }
        const std::size_t byteLen  = typed.buffer.size();
        const std::size_t elemSize = Reflect::scalarElementByteSize(typed.elementKind);
        if (!typed.asArrayBuffer && byteLen % elemSize != 0) {
            return Reflect::bridgeUnexpected(Reflect::BridgeErrorCode::AlignmentViolation,
                                             "buffer byte length (" + std::to_string(byteLen) +
                                                     ") is not a multiple of element size (" +
                                                     std::to_string(elemSize) + ")");
        }

        const auto& block = typed.buffer.block();
        if (block && block->mode() == Reflect::BufferBackingMode::SandboxManaged) {
            const auto* storePtr = static_cast<const std::shared_ptr<v8::BackingStore>*>(block->nativeBackingHandle());
            if (storePtr != nullptr && *storePtr) {
                const auto&       store      = *storePtr;
                const std::size_t byteOffset = typed.buffer.offset();
                if (typed.asArrayBuffer && byteOffset == 0 && byteLen == store->ByteLength()) {
                    if (store->IsShared()) {
                        return v8::SharedArrayBuffer::New(isolate, store).As<v8::Value>();
                    }
                    return v8::ArrayBuffer::New(isolate, store).As<v8::Value>();
                }
                if (!typed.asArrayBuffer && byteOffset % elemSize == 0) {
                    if (store->IsShared()) {
                        const auto sab = v8::SharedArrayBuffer::New(isolate, store);
                        return instantiateTypedViewOnBuffer(sab, byteOffset, byteLen, typed.elementKind, false);
                    }
                    const auto ab = v8::ArrayBuffer::New(isolate, store);
                    return instantiateTypedViewOnBuffer(ab, byteOffset, byteLen, typed.elementKind, false);
                }
            }
        }

        if (block && block->mode() == Reflect::BufferBackingMode::ExternalOwned) {
            const auto ab = v8::ArrayBuffer::New(isolate, byteLen);
            if (byteLen > 0) {
                const auto src = typed.buffer.span();
                if (const auto dstStore = ab->GetBackingStore();
                    dstStore && dstStore->Data() != nullptr && !src.empty()) {
                    std::memcpy(dstStore->Data(), src.data(), src.size());
                }
            }

            auto detachRec     = std::make_shared<ExternalBufferDetachRecord>();
            detachRec->isolate = isolate;
            detachRec->weakAb.Reset(isolate, ab);
            detachRec->weakAb.SetWeak(detachRec.get(), &onExternalAbWeakCallback, v8::WeakCallbackType::kParameter);
            {
                std::lock_guard lock(gIsolateMapMutex);
                stateForIsolate(isolate).externalAbRecords.push_back(detachRec);
            }

            Alka::Dispatcher dispatcher{isolate};
            block->addRevokeHook([detachRec, dispatcher]() mutable {
                if (detachRec->detached.exchange(true, std::memory_order_acq_rel)) {
                    return;
                }
                auto doDetach = [detachRec] {
                    std::lock_guard lock(gIsolateMapMutex);
                    if (const auto it = gIsolateStates.find(detachRec->isolate);
                        it == gIsolateStates.end() || !it->second || detachRec->weakAb.IsEmpty()) {
                        return;
                    }
                    const v8::HandleScope scope(detachRec->isolate);
                    if (const auto localAb = detachRec->weakAb.Get(detachRec->isolate); !localAb.IsEmpty()) {
                        (void) localAb->Detach(v8::Local<v8::Value>{});
                    }
                };
                if (dispatcher.link() && dispatcher.link()->onIsolateThread()) {
                    doDetach();
                } else if (dispatcher.alive()) {
                    (void) dispatcher.post(std::move(doDetach));
                }
            });

            return instantiateTypedViewOnBuffer(ab, 0, byteLen, typed.elementKind, typed.asArrayBuffer);
        }

        if (typed.buffer.isShared()) {
            auto store = v8::SharedArrayBuffer::NewBackingStore(isolate, byteLen);
            if (byteLen > 0 && store && store->Data() != nullptr) {
                const auto src = typed.buffer.span();
                if (!src.empty()) {
                    std::memcpy(store->Data(), src.data(), src.size());
                }
            }
            const auto sab = v8::SharedArrayBuffer::New(isolate, std::move(store));
            return instantiateTypedViewOnBuffer(sab, 0, byteLen, typed.elementKind, typed.asArrayBuffer);
        }

        const auto ab = v8::ArrayBuffer::New(isolate, byteLen);
        if (byteLen > 0) {
            const auto src = typed.buffer.span();
            if (const auto dstStore = ab->GetBackingStore(); dstStore && dstStore->Data() != nullptr && !src.empty()) {
                std::memcpy(dstStore->Data(), src.data(), src.size());
            }
        }
        return instantiateTypedViewOnBuffer(ab, 0, byteLen, typed.elementKind, typed.asArrayBuffer);
    }

    [[nodiscard]] bool
    isPlainJsDataObject(v8::Isolate* isolate, const v8::Local<v8::Context> context, const v8::Local<v8::Object> obj) {
        if (obj.IsEmpty() || obj->InternalFieldCount() != 0 || obj->IsArray() || obj->IsFunction() ||
            obj->IsPromise() || obj->IsArrayBuffer() || obj->IsSharedArrayBuffer() || obj->IsArrayBufferView() ||
            obj->IsDate() || obj->IsRegExp() || obj->IsMap() || obj->IsSet()) {
            return false;
        }
        const auto proto = Alka::Detail::prototypeOf(obj);
        if (proto.IsEmpty() || proto->IsNull()) {
            return true;
        }
        const auto emptyObj = v8::Object::New(isolate);
        (void) context;
        return proto->StrictEquals(Alka::Detail::prototypeOf(emptyObj));
    }

    [[nodiscard]] auto snapshotPlainObjectFromV8(v8::Isolate*                        isolate,
                                                 const v8::Local<v8::Context>        context,
                                                 const v8::Local<v8::Object>         obj,
                                                 const Reflect::TypeSchema*          valueSchema,
                                                 Reflect::BorrowLease*               activeLease,
                                                 const bool                          snapshotPlainObjects,
                                                 std::vector<v8::Local<v8::Object>>& seen,
                                                 const std::size_t depth) -> Expected<Reflect::BridgeValue> {
        for (const auto& prev: seen) {
            if (prev->StrictEquals(obj)) {
                return Reflect::bridgeUnexpected(Reflect::BridgeErrorCode::CircularReference,
                                                 "circular object reference");
            }
        }
        seen.emplace_back(obj);

        const v8::TryCatch   tryCatch(isolate);
        v8::Local<v8::Array> ownKeys;
        if (!obj->GetOwnPropertyNames(context).ToLocal(&ownKeys)) {
            seen.pop_back();
            return Reflect::bridgeUnexpected(Reflect::BridgeErrorCode::ExecutionFailed,
                                             extractExceptionMessage(isolate, context, tryCatch));
        }

        Reflect::BridgeValue::Object out;
        out.reserve(ownKeys->Length());
        for (std::uint32_t i = 0; i < ownKeys->Length(); ++i) {
            v8::Local<v8::Value> keyVal;
            if (!ownKeys->Get(context, i).ToLocal(&keyVal)) {
                seen.pop_back();
                return Reflect::bridgeUnexpected(Reflect::BridgeErrorCode::ExecutionFailed,
                                                 extractExceptionMessage(isolate, context, tryCatch));
            }
            const std::string    keyStr = toUtf8(isolate, keyVal);
            v8::Local<v8::Value> propVal;
            if (!obj->Get(context, keyVal).ToLocal(&propVal)) {
                seen.pop_back();
                return Reflect::bridgeUnexpected(Reflect::BridgeErrorCode::ExecutionFailed,
                                                 extractExceptionMessage(isolate, context, tryCatch));
            }
            if (propVal->IsUndefined()) {
                continue;
            }
            auto converted = fromV8WithSchemaImpl(
                    isolate, context, propVal, valueSchema, activeLease, snapshotPlainObjects, seen, depth + 1);
            if (!converted) {
                seen.pop_back();
                return unexpected(Reflect::prependErrorPath(std::move(converted).error(), "." + keyStr));
            }
            out.emplace_back(keyStr, std::move(*converted));
        }

        seen.pop_back();
        return Reflect::BridgeValue{std::move(out)};
    }

    auto fromV8WithSchemaImpl(v8::Isolate*                        isolate,
                              const v8::Local<v8::Context>        context,
                              const v8::Local<v8::Value>          value,
                              const Reflect::TypeSchema*          schema,
                              Reflect::BorrowLease*               activeLease,
                              const bool                          snapshotPlainObjects,
                              std::vector<v8::Local<v8::Object>>& seen,
                              const std::size_t                   depth) -> Expected<Reflect::BridgeValue> {
        if (depth > kMaxBridgeDepth) {
            return Reflect::bridgeUnexpected(Reflect::BridgeErrorCode::DepthExceeded,
                                             "maximum object nesting depth (64) exceeded");
        }
        if (value.IsEmpty() || value->IsUndefined() || value->IsNull()) {
            return Reflect::BridgeValue{nullptr};
        }

        if (schema != nullptr) {
            if (schema->kind == Reflect::SchemaKind::Optional) {
                return fromV8WithSchemaImpl(isolate,
                                            context,
                                            value,
                                            schema->elementType,
                                            activeLease,
                                            snapshotPlainObjects,
                                            seen,
                                            depth + 1);
            }

            if (schema->kind == Reflect::SchemaKind::Aggregate && value->IsObject() && !value->IsArray() &&
                !value->IsFunction()) {
                if (const auto obj = value.As<v8::Object>(); unwrapNativeRecord(isolate, context, obj) == nullptr) {
                    for (const auto& prev: seen) {
                        if (prev->StrictEquals(obj)) {
                            return Reflect::bridgeUnexpected(Reflect::BridgeErrorCode::CircularReference,
                                                             "circular object reference");
                        }
                    }
                    seen.emplace_back(obj);

                    Reflect::BridgeValue::Object out;
                    out.reserve(schema->fields.size());
                    const v8::TryCatch tryCatch(isolate);

                    for (const auto& field: schema->fields) {
                        const auto           keyHandle = internKey(isolate, field.name);
                        v8::Local<v8::Value> rawField;
                        if (!obj->Get(context, keyHandle).ToLocal(&rawField)) {
                            seen.pop_back();
                            return Reflect::bridgeUnexpected(Reflect::BridgeErrorCode::ExecutionFailed,
                                                             extractExceptionMessage(isolate, context, tryCatch));
                        }
                        if (rawField->IsUndefined()) {
                            if (field.optional) {
                                continue;
                            }
                            seen.pop_back();
                            return Reflect::bridgeUnexpected(Reflect::BridgeErrorCode::MissingField,
                                                             "." + std::string(field.name) +
                                                                     ": missing required field");
                        }
                        auto converted = fromV8WithSchemaImpl(isolate,
                                                              context,
                                                              rawField,
                                                              field.type,
                                                              activeLease,
                                                              snapshotPlainObjects,
                                                              seen,
                                                              depth + 1);
                        if (!converted) {
                            seen.pop_back();
                            return unexpected(Reflect::prependErrorPath(std::move(converted).error(),
                                                                        "." + std::string(field.name)));
                        }
                        out.emplace_back(std::string(field.name), std::move(*converted));
                    }

                    seen.pop_back();
                    return Reflect::BridgeValue{std::move(out)};
                }
            }

            if (schema->kind == Reflect::SchemaKind::Map && value->IsObject() && !value->IsArray() &&
                !value->IsFunction()) {
                if (const auto obj = value.As<v8::Object>(); unwrapNativeRecord(isolate, context, obj) == nullptr) {
                    return snapshotPlainObjectFromV8(
                            isolate, context, obj, schema->valueType, activeLease, snapshotPlainObjects, seen, depth);
                }
            }

            if (schema->kind == Reflect::SchemaKind::Array && value->IsArray()) {
                const auto arr = value.As<v8::Array>();
                for (const auto& prev: seen) {
                    if (prev->StrictEquals(arr)) {
                        return Reflect::bridgeUnexpected(Reflect::BridgeErrorCode::CircularReference,
                                                         "circular array reference");
                    }
                }
                seen.emplace_back(arr);
                Reflect::BridgeValue::Array out;
                out.reserve(arr->Length());
                for (std::uint32_t i = 0; i < arr->Length(); ++i) {
                    v8::Local<v8::Value> elem;
                    if (!arr->Get(context, i).ToLocal(&elem)) {
                        seen.pop_back();
                        return Reflect::bridgeUnexpected(Reflect::BridgeErrorCode::ExecutionFailed,
                                                         "failed reading array element [" + std::to_string(i) + "]");
                    }
                    auto converted = fromV8WithSchemaImpl(isolate,
                                                          context,
                                                          elem,
                                                          schema->elementType,
                                                          activeLease,
                                                          snapshotPlainObjects,
                                                          seen,
                                                          depth + 1);
                    if (!converted) {
                        seen.pop_back();
                        return unexpected(
                                Reflect::prependErrorPath(std::move(converted).error(), "[" + std::to_string(i) + "]"));
                    }
                    out.push_back(std::move(*converted));
                }
                seen.pop_back();
                return Reflect::BridgeValue{std::move(out)};
            }

            if (schema->kind == Reflect::SchemaKind::Tuple && value->IsArray()) {
                const auto arr = value.As<v8::Array>();
                for (const auto& prev: seen) {
                    if (prev->StrictEquals(arr)) {
                        return Reflect::bridgeUnexpected(Reflect::BridgeErrorCode::CircularReference,
                                                         "circular array reference");
                    }
                }
                seen.emplace_back(arr);
                Reflect::BridgeValue::Array out;
                out.reserve(arr->Length());
                for (std::uint32_t i = 0; i < arr->Length(); ++i) {
                    v8::Local<v8::Value> elem;
                    if (!arr->Get(context, i).ToLocal(&elem)) {
                        seen.pop_back();
                        return Reflect::bridgeUnexpected(Reflect::BridgeErrorCode::ExecutionFailed,
                                                         "failed reading tuple element [" + std::to_string(i) + "]");
                    }
                    const Reflect::TypeSchema* itemSchema =
                            i < schema->itemTypes.size() ? schema->itemTypes[i] : nullptr;
                    auto converted = fromV8WithSchemaImpl(
                            isolate, context, elem, itemSchema, activeLease, snapshotPlainObjects, seen, depth + 1);
                    if (!converted) {
                        seen.pop_back();
                        return unexpected(
                                Reflect::prependErrorPath(std::move(converted).error(), "[" + std::to_string(i) + "]"));
                    }
                    out.push_back(std::move(*converted));
                }
                seen.pop_back();
                return Reflect::BridgeValue{std::move(out)};
            }

            if (schema->kind == Reflect::SchemaKind::Variant && value->IsObject() && !value->IsArray() &&
                !value->IsFunction()) {
                if (const auto obj = value.As<v8::Object>(); isPlainJsDataObject(isolate, context, obj)) {
                    return snapshotPlainObjectFromV8(isolate, context, obj, nullptr, activeLease, true, seen, depth);
                }
            }
        }

        if (snapshotPlainObjects && value->IsArray()) {
            const auto arr = value.As<v8::Array>();
            for (const auto& prev: seen) {
                if (prev->StrictEquals(arr)) {
                    return Reflect::bridgeUnexpected(Reflect::BridgeErrorCode::CircularReference,
                                                     "circular array reference");
                }
            }
            seen.emplace_back(arr);
            Reflect::BridgeValue::Array out;
            out.reserve(arr->Length());
            for (std::uint32_t i = 0; i < arr->Length(); ++i) {
                v8::Local<v8::Value> elem;
                if (!arr->Get(context, i).ToLocal(&elem)) {
                    seen.pop_back();
                    return Reflect::bridgeUnexpected(Reflect::BridgeErrorCode::ExecutionFailed,
                                                     "failed reading array element [" + std::to_string(i) + "]");
                }
                auto converted = fromV8WithSchemaImpl(
                        isolate, context, elem, nullptr, activeLease, snapshotPlainObjects, seen, depth + 1);
                if (!converted) {
                    seen.pop_back();
                    return unexpected(
                            Reflect::prependErrorPath(std::move(converted).error(), "[" + std::to_string(i) + "]"));
                }
                out.push_back(std::move(*converted));
            }
            seen.pop_back();
            return Reflect::BridgeValue{std::move(out)};
        }

        if (snapshotPlainObjects && value->IsObject()) {
            if (const auto obj = value.As<v8::Object>(); isPlainJsDataObject(isolate, context, obj)) {
                return snapshotPlainObjectFromV8(
                        isolate, context, obj, nullptr, activeLease, snapshotPlainObjects, seen, depth);
            }
        }

        return fromV8Impl(isolate, context, value, activeLease, seen, depth);
    }

    auto fromV8Impl(v8::Isolate*                        isolate,
                    const v8::Local<v8::Context>        context,
                    const v8::Local<v8::Value>          value,
                    Reflect::BorrowLease*               activeLease,
                    std::vector<v8::Local<v8::Object>>& seen,
                    const std::size_t                   depth) -> Expected<Reflect::BridgeValue> {
        if (depth > kMaxBridgeDepth) {
            return Reflect::bridgeUnexpected(Reflect::BridgeErrorCode::DepthExceeded,
                                             "maximum object nesting depth (64) exceeded");
        }
        if (value.IsEmpty() || value->IsUndefined() || value->IsNull()) {
            return Reflect::BridgeValue{nullptr};
        }
        if (value->IsBoolean()) {
            return Reflect::BridgeValue{value->BooleanValue(isolate)};
        }
        if (value->IsInt32()) {
            return Reflect::BridgeValue{static_cast<std::int64_t>(value.As<v8::Int32>()->Value())};
        }
        if (value->IsUint32()) {
            return Reflect::BridgeValue{static_cast<std::uint64_t>(value.As<v8::Uint32>()->Value())};
        }
        if (value->IsNumber()) {
            const double d = value.As<v8::Number>()->Value();
            if (std::isfinite(d) && std::trunc(d) == d && d >= static_cast<double>(kMinSafeJsInt) &&
                d <= static_cast<double>(kMaxSafeJsInt)) {
                return Reflect::BridgeValue{static_cast<std::int64_t>(d)};
            }
            return Reflect::BridgeValue{d};
        }
        if (value->IsBigInt()) {
            const auto bg       = value.As<v8::BigInt>();
            bool       lossless = false;
            const auto signedV  = bg->Int64Value(&lossless);
            if (lossless) {
                return Reflect::BridgeValue{signedV};
            }
            const auto unsignedV = bg->Uint64Value(&lossless);
            if (lossless) {
                return Reflect::BridgeValue{unsignedV};
            }
            return Reflect::bridgeUnexpected(Reflect::BridgeErrorCode::IntegerOverflow,
                                             "BigInt value exceeds 64-bit integer range");
        }
        if (value->IsString()) {
            return Reflect::BridgeValue{toUtf8(isolate, value)};
        }

        if (value->IsArrayBufferView()) {
            const auto view = value.As<v8::ArrayBufferView>();
            const auto kind = scalarKindOfView(view);
            if (view->HasBuffer()) {
                if (const auto ab = view->Buffer(); !ab.IsEmpty()) {
                    if (auto store = ab->GetBackingStore()) {
                        auto block = std::make_shared<V8SandboxBufferBlock>(std::move(store));
                        return Reflect::BridgeValue{Reflect::BridgeTypedBytes{
                                .buffer =
                                        Reflect::ByteBuffer{
                                                std::move(block), view->ByteOffset(), view->ByteLength(), false},
                                .elementKind   = kind,
                                .asArrayBuffer = false,
                        }};
                    }
                }
            }
            auto fallback = Reflect::ByteBuffer::allocate(view->ByteLength());
            if (view->ByteLength() > 0) {
                if (auto* dst = fallback.writableData(); dst != nullptr) {
                    (void) view->CopyContents(dst, view->ByteLength());
                }
            }
            return Reflect::BridgeValue{Reflect::BridgeTypedBytes{
                    .buffer        = std::move(fallback),
                    .elementKind   = kind,
                    .asArrayBuffer = false,
            }};
        }

        if (value->IsArrayBuffer()) {
            const auto ab = value.As<v8::ArrayBuffer>();
            if (auto store = ab->GetBackingStore()) {
                auto block = std::make_shared<V8SandboxBufferBlock>(std::move(store));
                return Reflect::BridgeValue{Reflect::BridgeTypedBytes{
                        .buffer        = Reflect::ByteBuffer{std::move(block), 0, ab->ByteLength(), false},
                        .elementKind   = Reflect::ScalarElementKind::Uint8,
                        .asArrayBuffer = true,
                }};
            }
            return Reflect::BridgeValue{Reflect::BridgeTypedBytes{
                    .buffer        = Reflect::ByteBuffer::allocate(0),
                    .elementKind   = Reflect::ScalarElementKind::Uint8,
                    .asArrayBuffer = true,
            }};
        }

        if (value->IsSharedArrayBuffer()) {
            const auto sab = value.As<v8::SharedArrayBuffer>();
            if (auto store = sab->GetBackingStore()) {
                auto block = std::make_shared<V8SandboxBufferBlock>(std::move(store));
                return Reflect::BridgeValue{Reflect::BridgeTypedBytes{
                        .buffer        = Reflect::ByteBuffer{std::move(block), 0, sab->ByteLength(), false},
                        .elementKind   = Reflect::ScalarElementKind::Uint8,
                        .asArrayBuffer = true,
                }};
            }
            return Reflect::BridgeValue{Reflect::BridgeTypedBytes{
                    .buffer        = Reflect::ByteBuffer::allocateShared(0),
                    .elementKind   = Reflect::ScalarElementKind::Uint8,
                    .asArrayBuffer = true,
            }};
        }

        if (value->IsPromise()) {
            const auto promise  = value.As<v8::Promise>();
            auto       asyncOut = std::make_shared<Reflect::BridgeAsyncState>();
            if (promise->State() == v8::Promise::kFulfilled) {
                if (auto inner = fromV8Impl(isolate, context, promise->Result(), activeLease, seen, depth + 1);
                    !inner) {
                    asyncOut->reject(std::move(inner).error());
                } else {
                    asyncOut->resolve(std::move(*inner));
                }
                return Reflect::BridgeValue{std::move(asyncOut)};
            }
            if (promise->State() == v8::Promise::kRejected) {
                auto msg = extractValueErrorMessage(isolate, context, promise->Result());
                asyncOut->reject(Reflect::bridgeError(Reflect::BridgeErrorCode::ExecutionFailed,
                                                      msg.empty() ? "promise rejected" : std::move(msg)));
                return Reflect::BridgeValue{std::move(asyncOut)};
            }

            const v8::TryCatch tryCatch(isolate);
            auto               cell        = std::make_shared<PromiseReactionCell>();
            cell->state                    = asyncOut;
            auto okRec                     = std::make_unique<PromiseReactionRecord>();
            okRec->isolate                 = isolate;
            okRec->cell                    = cell;
            okRec->isReject                = false;
            auto errRec                    = std::make_unique<PromiseReactionRecord>();
            errRec->isolate                = isolate;
            errRec->cell                   = cell;
            errRec->isReject               = true;
            auto*                  rawOk   = okRec.get();
            auto*                  rawErr  = errRec.get();
            auto                   onOkFn  = makeFn(context, &onJsPromiseSettled, v8::External::New(isolate, rawOk));
            auto                   onErrFn = makeFn(context, &onJsPromiseSettled, v8::External::New(isolate, rawErr));
            v8::Local<v8::Promise> chained;
            if (!onOkFn.IsEmpty() && !onErrFn.IsEmpty() && promise->Then(context, onOkFn, onErrFn).ToLocal(&chained)) {
                rawOk->weakFn.Reset(isolate, onOkFn);
                rawOk->weakFn.SetWeak(rawOk, &onPromiseReactionWeakCallback, v8::WeakCallbackType::kParameter);
                rawErr->weakFn.Reset(isolate, onErrFn);
                rawErr->weakFn.SetWeak(rawErr, &onPromiseReactionWeakCallback, v8::WeakCallbackType::kParameter);
                auto&           st = stateForIsolate(isolate);
                std::lock_guard lock(gIsolateMapMutex);
                st.promiseReactions.push_back(std::move(okRec));
                st.promiseReactions.push_back(std::move(errRec));
            } else {
                cell->state.reset();
                asyncOut->reject(Reflect::bridgeError(Reflect::BridgeErrorCode::ExecutionFailed,
                                                      tryCatch.HasCaught()
                                                              ? extractExceptionMessage(isolate, context, tryCatch)
                                                              : "failed to attach Promise settlement handlers"));
            }
            return Reflect::BridgeValue{std::move(asyncOut)};
        }

        if (value->IsFunction()) {
            const auto fn      = value.As<v8::Function>();
            const auto privKey = callablePrivateKey(isolate);
            bool       hasPriv = false;
            if (fn->HasPrivate(context, privKey).To(&hasPriv) && hasPriv) {
                v8::Local<v8::Value> extVal;
                if (fn->GetPrivate(context, privKey).ToLocal(&extVal) && extVal->IsExternal()) {
                    if (const auto* rec = static_cast<CppCallableRecord*>(extVal.As<v8::External>()->Value());
                        rec != nullptr && rec->callable) {
                        return Reflect::BridgeValue{rec->callable};
                    }
                }
            }
            return Reflect::BridgeValue{std::static_pointer_cast<Reflect::BridgeCallableImpl>(
                    std::make_shared<JsBridgeCallable>(isolate, context, fn))};
        }

        if (value->IsArray()) {
            const auto arr = value.As<v8::Array>();
            for (const auto& prev: seen) {
                if (prev->StrictEquals(arr)) {
                    return Reflect::bridgeUnexpected(Reflect::BridgeErrorCode::CircularReference,
                                                     "circular array reference");
                }
            }
            seen.emplace_back(arr);
            Reflect::BridgeValue::Array out;
            out.reserve(arr->Length());
            for (std::uint32_t i = 0; i < arr->Length(); ++i) {
                v8::Local<v8::Value> elem;
                if (!arr->Get(context, i).ToLocal(&elem)) {
                    seen.pop_back();
                    return Reflect::bridgeUnexpected(Reflect::BridgeErrorCode::ExecutionFailed,
                                                     "failed reading array element [" + std::to_string(i) + "]");
                }
                auto converted = fromV8Impl(isolate, context, elem, activeLease, seen, depth + 1);
                if (!converted) {
                    seen.pop_back();
                    return unexpected(
                            Reflect::prependErrorPath(std::move(converted).error(), "[" + std::to_string(i) + "]"));
                }
                out.push_back(std::move(*converted));
            }
            seen.pop_back();
            return Reflect::BridgeValue{std::move(out)};
        }

        if (value->IsObject()) {
            const auto obj = value.As<v8::Object>();
            if (const auto* rec = unwrapNativeRecord(isolate, context, obj); rec != nullptr) {
                if (rec->sharedCell) {
                    return Reflect::BridgeValue{rec->sharedCell};
                }
                if (rec->borrowed.has_value()) {
                    return Reflect::BridgeValue{*rec->borrowed};
                }
                return Reflect::bridgeUnexpected(Reflect::BridgeErrorCode::ObjectRevoked,
                                                 "object is no longer available");
            }

            return Reflect::BridgeValue{std::static_pointer_cast<Reflect::RemoteObjectImpl>(
                    std::make_shared<JsRemoteObject>(isolate, context, obj))};
        }

        return Reflect::BridgeValue{nullptr};
    }

} // namespace

auto bridgeValueToV8(v8::Isolate*                 isolate,
                     const v8::Local<v8::Context> context,
                     const Reflect::BridgeValue&  value,
                     const std::size_t            depth) -> Expected<v8::Local<v8::Value>> {
    if (depth > kMaxBridgeDepth) {
        return Reflect::bridgeUnexpected(Reflect::BridgeErrorCode::DepthExceeded,
                                         "maximum object nesting depth (64) exceeded");
    }

    return std::visit(
            [&]<class Alt>(const Alt& alt) -> Expected<v8::Local<v8::Value>> {
                if constexpr (std::same_as<Alt, std::nullptr_t>) {
                    return v8::Local<v8::Value>{v8::Null(isolate)};
                } else if constexpr (std::same_as<Alt, bool>) {
                    return v8::Local<v8::Value>{v8::Boolean::New(isolate, alt)};
                } else if constexpr (std::same_as<Alt, std::int64_t>) {
                    if (alt >= kMinSafeJsInt && alt <= kMaxSafeJsInt) {
                        return v8::Local<v8::Value>{v8::Number::New(isolate, static_cast<double>(alt))};
                    }
                    return v8::Local<v8::Value>{v8::BigInt::New(isolate, alt)};
                } else if constexpr (std::same_as<Alt, std::uint64_t>) {
                    if (alt <= kMaxSafeJsUint) {
                        return v8::Local<v8::Value>{v8::Number::New(isolate, static_cast<double>(alt))};
                    }
                    return v8::Local<v8::Value>{v8::BigInt::NewFromUnsigned(isolate, alt)};
                } else if constexpr (std::same_as<Alt, double>) {
                    return v8::Local<v8::Value>{v8::Number::New(isolate, alt)};
                } else if constexpr (std::same_as<Alt, std::string>) {
                    return v8::Local<v8::Value>{v8Str(isolate, alt)};
                } else if constexpr (std::same_as<Alt, Reflect::BridgeValue::Bytes>) {
                    const auto ab = v8::ArrayBuffer::New(isolate, alt.size());
                    if (!alt.empty()) {
                        if (const auto store = ab->GetBackingStore(); store && store->Data() != nullptr) {
                            std::memcpy(store->Data(), alt.data(), alt.size());
                        }
                    }
                    return v8::Local<v8::Value>{v8::Uint8Array::New(ab, 0, alt.size())};
                } else if constexpr (std::same_as<Alt, Reflect::BridgeTypedBytes>) {
                    return typedBytesToV8(isolate, alt);
                } else if constexpr (std::same_as<Alt, Reflect::BridgeValue::Array>) {
                    std::vector<v8::Local<v8::Value>> elems;
                    elems.reserve(alt.size());
                    for (std::size_t i = 0; i < alt.size(); ++i) {
                        auto elem = bridgeValueToV8(isolate, context, alt[i], depth + 1);
                        if (!elem) {
                            return unexpected(
                                    Reflect::prependErrorPath(std::move(elem).error(), "[" + std::to_string(i) + "]"));
                        }
                        elems.push_back(*elem);
                    }
                    return v8::Local<v8::Value>{
                            v8::Array::New(isolate, elems.empty() ? nullptr : elems.data(), elems.size())};
                } else if constexpr (std::same_as<Alt, Reflect::BridgeValue::Object>) {
                    if (alt.empty()) {
                        return v8::Local<v8::Value>{v8::Object::New(isolate)};
                    }
                    bool uniqueKeys = alt.size() <= 32;
                    if (uniqueKeys) {
                        for (std::size_t i = 1; i < alt.size() && uniqueKeys; ++i) {
                            for (std::size_t j = 0; j < i; ++j) {
                                if (alt[i].first == alt[j].first) {
                                    uniqueKeys = false;
                                    break;
                                }
                            }
                        }
                    }
                    if (uniqueKeys) {
                        std::array<v8::Local<v8::Name>, 32>  names{};
                        std::array<v8::Local<v8::Value>, 32> values{};
                        for (std::size_t i = 0; i < alt.size(); ++i) {
                            auto prop = bridgeValueToV8(isolate, context, alt[i].second, depth + 1);
                            if (!prop) {
                                return unexpected(
                                        Reflect::prependErrorPath(std::move(prop).error(), "." + alt[i].first));
                            }
                            names[i]  = internKey(isolate, alt[i].first);
                            values[i] = *prop;
                        }
                        const auto objectProto = Alka::Detail::prototypeOf(v8::Object::New(isolate));
                        return v8::Local<v8::Value>{
                                v8::Object::New(isolate, objectProto, names.data(), values.data(), alt.size())};
                    }

                    const auto obj = v8::Object::New(isolate);
                    for (const auto& [k, v]: alt) {
                        auto prop = bridgeValueToV8(isolate, context, v, depth + 1);
                        if (!prop) {
                            return unexpected(Reflect::prependErrorPath(std::move(prop).error(), "." + k));
                        }
                        if (!obj->CreateDataProperty(context, internKey(isolate, k), *prop).FromMaybe(false)) {
                            return Reflect::bridgeUnexpected(Reflect::BridgeErrorCode::ExecutionFailed,
                                                             "failed to define property '" + k + "'");
                        }
                    }
                    return v8::Local<v8::Value>{obj};
                } else if constexpr (std::same_as<Alt, std::shared_ptr<Reflect::RevocableObjectCell>>) {
                    if (!alt) {
                        return v8::Local<v8::Value>{v8::Null(isolate)};
                    }
                    const auto* desc = alt->descriptor();
                    if (!alt->alive() || desc == nullptr) {
                        return Reflect::bridgeUnexpected(Reflect::BridgeErrorCode::ObjectRevoked,
                                                         "object '" + std::string(alt->typeName()) +
                                                                 "' is no longer available");
                    }
                    const IdentityCacheKey key{desc, alt->identityKey(), alt->isConst()};
                    {
                        std::lock_guard lock(gIsolateMapMutex);
                        if (const auto stIt = gIsolateStates.find(isolate);
                            stIt != gIsolateStates.end() && stIt->second) {
                            if (const auto cacheIt = stIt->second->identityCache.find(key);
                                cacheIt != stIt->second->identityCache.end() && cacheIt->second != nullptr &&
                                !cacheIt->second->weakSelf.IsEmpty()) {
                                return v8::Local<v8::Value>{cacheIt->second->weakSelf.Get(isolate)};
                            }
                        }
                    }
                    auto rec        = std::make_unique<NativeWrapperRecord>();
                    rec->isolate    = isolate;
                    rec->sharedCell = alt;
                    rec->cacheKey   = key;
                    rec->inCache    = true;
                    return instantiateNativeWrapper(isolate, context, desc, std::move(rec));
                } else if constexpr (std::same_as<Alt, Reflect::BorrowedObjectHandle>) {
                    if (alt.rawPtr == nullptr) {
                        return v8::Local<v8::Value>{v8::Null(isolate)};
                    }
                    if (!alt.alive() || alt.descriptor == nullptr) {
                        return Reflect::bridgeUnexpected(Reflect::BridgeErrorCode::BorrowExpired,
                                                         "borrowed object has expired");
                    }
                    auto rec      = std::make_unique<NativeWrapperRecord>();
                    rec->isolate  = isolate;
                    rec->borrowed = alt;
                    rec->inCache  = false;
                    return instantiateNativeWrapper(isolate, context, alt.descriptor, std::move(rec));
                } else if constexpr (std::same_as<Alt, Reflect::RemoteObject>) {
                    if (!alt) {
                        return v8::Local<v8::Value>{v8::Null(isolate)};
                    }
                    if (alt->nativeTag() == kJsRemoteTag) {
                        if (const auto* jsRemote = static_cast<const JsRemoteObject*>(alt.get());
                            jsRemote->belongsTo(isolate)) {
                            return v8::Local<v8::Value>{jsRemote->localObject(isolate)};
                        }
                    }
                    auto keys = alt->propertyNames();
                    if (!keys) {
                        return unexpected(std::move(keys).error());
                    }
                    const auto obj = v8::Object::New(isolate);
                    for (const auto& k: *keys) {
                        auto v = alt->getProperty(k);
                        if (!v) {
                            return unexpected(Reflect::prependErrorPath(std::move(v).error(), "." + k));
                        }
                        auto jsV = bridgeValueToV8(isolate, context, *v, depth + 1);
                        if (!jsV) {
                            return unexpected(Reflect::prependErrorPath(std::move(jsV).error(), "." + k));
                        }
                        if (!obj->CreateDataProperty(context, internKey(isolate, k), *jsV).FromMaybe(false)) {
                            return Reflect::bridgeUnexpected(Reflect::BridgeErrorCode::ExecutionFailed,
                                                             "failed to define property '" + k + "'");
                        }
                    }
                    return v8::Local<v8::Value>{obj};
                } else if constexpr (std::same_as<Alt, Reflect::BridgeCallable>) {
                    if (!alt) {
                        return v8::Local<v8::Value>{v8::Null(isolate)};
                    }
                    if (alt->nativeTag() == kJsCallableTag) {
                        if (const auto* jsCall = static_cast<const JsBridgeCallable*>(alt.get());
                            jsCall->belongsTo(isolate)) {
                            return v8::Local<v8::Value>{jsCall->localFunction(isolate)};
                        }
                    }
                    auto rec          = std::make_unique<CppCallableRecord>();
                    rec->isolate      = isolate;
                    rec->callable     = alt;
                    auto*      rawRec = rec.get();
                    const auto fn     = makeFn(context, &cppCallableV8Trampoline, v8::External::New(isolate, rawRec));
                    if (fn.IsEmpty() ||
                        !fn->SetPrivate(context, callablePrivateKey(isolate), v8::External::New(isolate, rawRec))
                                 .FromMaybe(false)) {
                        return Reflect::bridgeUnexpected(Reflect::BridgeErrorCode::ExecutionFailed,
                                                         "failed to wrap callback");
                    }
                    rawRec->weakFn.Reset(isolate, fn);
                    rawRec->weakFn.SetWeak(rawRec, &onCallableWeakCallback, v8::WeakCallbackType::kParameter);
                    {
                        std::lock_guard lock(gIsolateMapMutex);
                        stateForIsolate(isolate).callables.push_back(std::move(rec));
                    }
                    return v8::Local<v8::Value>{fn};
                } else if constexpr (std::same_as<Alt, Reflect::BridgeAsync>) {
                    v8::Local<v8::Promise::Resolver> resolver;
                    if (!v8::Promise::Resolver::New(context).ToLocal(&resolver)) {
                        return Reflect::bridgeUnexpected(Reflect::BridgeErrorCode::ExecutionFailed,
                                                         "failed to create Promise");
                    }
                    const auto promise = resolver->GetPromise();
                    if (!alt) {
                        const v8::TryCatch tryCatch(isolate);
                        (void) resolver->Resolve(context, v8::Undefined(isolate));
                        return v8::Local<v8::Value>{promise};
                    }

                    ScopedJsValue    resolverHandle = ScopedJsValue::make(isolate, context, resolver);
                    Alka::Dispatcher dispatcher{isolate};
                    dispatcher.retain();

                    alt->then([resolverHandle = std::move(resolverHandle),
                               dispatcher](const Expected<Reflect::BridgeValue>& outcome) mutable {
                        auto settleOnJs = [resolverHandle, dispatcher, outcome]() mutable {
                            (void) resolverHandle.enter<void>([&](const Alka::ConvertCtx&    cx,
                                                                  const v8::Local<v8::Value> resVal)
                                                                      -> Alka::Result<void> {
                                const v8::TryCatch tryCatch(cx.mIsolate);
                                const auto         res = resVal.As<v8::Promise::Resolver>();
                                if (!outcome) {
                                    const auto msg = normalizeErrorMessage(outcome.error().message);
                                    (void) res->Reject(cx.mContext,
                                                       v8::Exception::Error(v8Str(
                                                               cx.mIsolate, msg.empty() ? "promise rejected" : msg)));
                                    return {};
                                }
                                if (outcome->isNull()) {
                                    (void) res->Resolve(cx.mContext, v8::Undefined(cx.mIsolate));
                                    return {};
                                }
                                if (auto jsVal = bridgeValueToV8(cx.mIsolate, cx.mContext, *outcome); !jsVal) {
                                    const auto msg = normalizeErrorMessage(jsVal.error().message);
                                    (void) res->Reject(cx.mContext,
                                                       v8::Exception::Error(v8Str(
                                                               cx.mIsolate, msg.empty() ? "promise rejected" : msg)));
                                } else {
                                    (void) res->Resolve(cx.mContext, *jsVal);
                                }
                                return {};
                            });
                            dispatcher.release();
                        };

                        if (dispatcher.link() && dispatcher.link()->onIsolateThread()) {
                            settleOnJs();
                        } else if (!dispatcher.post(std::move(settleOnJs))) {
                            dispatcher.release();
                        }
                    });

                    return v8::Local<v8::Value>{promise};
                } else {
                    static_assert(sizeof(Alt) == 0, "Unhandled BridgeValue alternative");
                }
            },
            value.data);
}

auto bridgeValueFromV8(v8::Isolate*                 isolate,
                       const v8::Local<v8::Context> context,
                       const v8::Local<v8::Value>   value,
                       Reflect::BorrowLease*        activeLease) -> Expected<Reflect::BridgeValue> {
    std::vector<v8::Local<v8::Object>> seen;
    return fromV8Impl(isolate, context, value, activeLease, seen, 0);
}

auto bridgeValueFromV8WithSchema(v8::Isolate*                 isolate,
                                 const v8::Local<v8::Context> context,
                                 const v8::Local<v8::Value>   value,
                                 const Reflect::TypeSchema*   schema,
                                 Reflect::BorrowLease*        activeLease,
                                 const bool                   snapshotPlainObjects) -> Expected<Reflect::BridgeValue> {
    std::vector<v8::Local<v8::Object>> seen;
    return fromV8WithSchemaImpl(isolate, context, value, schema, activeLease, snapshotPlainObjects, seen, 0);
}

auto writeBridgeFieldsToV8Object(v8::Isolate*                 isolate,
                                 const v8::Local<v8::Context> context,
                                 const v8::Local<v8::Object>  target,
                                 const Reflect::BridgeValue&  updated) -> Expected<void> {
    const auto* fields = std::get_if<Reflect::BridgeValue::Object>(&updated.data);
    if (fields == nullptr) {
        return {};
    }
    const v8::TryCatch tryCatch(isolate);
    for (const auto& [k, v]: *fields) {
        auto jsVal = bridgeValueToV8(isolate, context, v);
        if (!jsVal) {
            return unexpected(Reflect::prependErrorPath(std::move(jsVal).error(), "." + k));
        }
        bool ok = false;
        if (!target->Set(context, internKey(isolate, k), *jsVal).To(&ok) || !ok) {
            return Reflect::bridgeUnexpected(Reflect::BridgeErrorCode::ExecutionFailed,
                                             tryCatch.HasCaught() ? extractExceptionMessage(isolate, context, tryCatch)
                                                                  : "failed to update field '" + k + "'");
        }
    }
    return {};
}

void installReflectBufferAllocator(v8::Isolate* isolate) noexcept {
    if (isolate == nullptr) {
        return;
    }
    gReflectAllocatorIsolate.store(isolate, std::memory_order_release);
    Reflect::Detail::setBufferSandboxAllocator(&allocateV8SandboxBufferBlock);
}

void disposeReflectIsolate(v8::Isolate* isolate) noexcept {
    if (isolate == nullptr) {
        return;
    }
    v8::Isolate* expected = isolate;
    if (gReflectAllocatorIsolate.compare_exchange_strong(expected, nullptr, std::memory_order_acq_rel)) {
        Reflect::Detail::setBufferSandboxAllocator(nullptr);
    }

    std::unique_ptr<IsolateReflectState> doomed;
    {
        std::lock_guard lock(gIsolateMapMutex);
        if (const auto it = gIsolateStates.find(isolate); it != gIsolateStates.end()) {
            doomed = std::move(it->second);
            gIsolateStates.erase(it);
        }
    }
    if (!doomed) {
        return;
    }
    for (auto& w: doomed->wrappers) {
        if (w) {
            w->weakSelf.ClearWeak();
            w->weakSelf.Reset();
        }
    }
    for (auto& c: doomed->callables) {
        if (c) {
            c->weakFn.ClearWeak();
            c->weakFn.Reset();
        }
    }
    for (auto& ab: doomed->externalAbRecords) {
        if (ab) {
            ab->detached.store(true, std::memory_order_release);
            ab->weakAb.ClearWeak();
            ab->weakAb.Reset();
        }
    }
    for (auto& r: doomed->promiseReactions) {
        if (r) {
            r->weakFn.ClearWeak();
            r->weakFn.Reset();
        }
    }
    for (auto& k: doomed->internedKeys | std::views::values) {
        k.Reset();
    }
    for (auto& t: doomed->templates | std::views::values) {
        t.Reset();
    }
    doomed->internalCtorSentinel.Reset();
}

auto sharedByteBufferToV8(v8::Isolate* isolate, const Reflect::ByteBuffer& buffer) -> Expected<v8::Local<v8::Value>> {
    if (isolate == nullptr) {
        return Reflect::bridgeUnexpected(Reflect::BridgeErrorCode::ObjectRevoked, "JavaScript isolate is unavailable");
    }
    const auto& block = buffer.block();
    if (!block || !block->alive()) {
        return Reflect::bridgeUnexpected(Reflect::BridgeErrorCode::BufferDetached, "shared buffer is detached");
    }
    if (block->mode() == Reflect::BufferBackingMode::SandboxManaged && block->nativeBackingHandle() != nullptr) {
        const auto* storePtr = static_cast<const std::shared_ptr<v8::BackingStore>*>(block->nativeBackingHandle());
        if (storePtr != nullptr && *storePtr && (*storePtr)->IsShared()) {
            return v8::Local<v8::Value>{v8::SharedArrayBuffer::New(isolate, *storePtr)};
        }
    }
    return Reflect::bridgeUnexpected(Reflect::BridgeErrorCode::InvalidArgument,
                                     "shared memory buffer was allocated before V8 Sandbox initialization and cannot "
                                     "be wrapped as SharedArrayBuffer");
}

} // namespace CloverNT::Core::Modules::bridge
