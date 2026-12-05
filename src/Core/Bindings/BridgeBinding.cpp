#include <CloverNT/API/Bridge.hpp>
#include <CloverNT/Core/Bindings/BridgeBinding.hpp>
#include <CloverNT/Core/Bindings/Registry.hpp>
#include <CloverNT/Core/Modules/BridgeRuntime.hpp>
#include <CloverNT/Core/Modules/Manager.hpp>
#include <CloverNT/Core/Modules/PluginRuntime/Bridge/ReflectBridge.hpp>
#include <CloverNT/Core/Modules/PluginRuntime/Bridge/Support.hpp>
#include <CloverNT/Core/Modules/PluginRuntime/JsRuntimeState.hpp>

#include <Alka/Alka.hpp>

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

namespace CloverNT::Core::Modules::bridge {
namespace {

    [[nodiscard]] auto bridgeValueToByteBuffer(const Reflect::BridgeValue& val) -> Expected<Reflect::ByteBuffer> {
        if (const auto* tb = std::get_if<Reflect::BridgeTypedBytes>(&val.data)) {
            return tb->buffer;
        }
        if (const auto* bytes = std::get_if<Reflect::BridgeValue::Bytes>(&val.data)) {
            return Reflect::ByteBuffer::copyOf(std::span{*bytes});
        }
        return Reflect::bridgeUnexpected(Reflect::BridgeErrorCode::TypeMismatch,
                                         "expected Uint8Array return from CloverWire handler, got " +
                                                 std::string(val.kindName()));
    }

    class JsRpcEndpoint final : public Bridge::Detail::RpcEndpointImpl {
    public:
        JsRpcEndpoint(std::string                 ownerKey,
                      const Bridge::HandleOptions options,
                      const bool                  isWire,
                      Reflect::BridgeCallable     callable) noexcept
            : mOwnerKey(std::move(ownerKey)), mOptions(options), mIsWire(isWire), mCallable(std::move(callable)) {}

        [[nodiscard]] auto ownerKey() const noexcept -> std::string_view override {
            return mOwnerKey;
        }

        [[nodiscard]] auto options() const noexcept -> const Bridge::HandleOptions& override {
            return mOptions;
        }

        [[nodiscard]] auto callableSchema() const noexcept -> const Reflect::CallableSchema* override {
            return nullptr;
        }

        [[nodiscard]] bool supportsWire() const noexcept override {
            return mIsWire;
        }

        [[nodiscard]] bool alive() const noexcept override {
            return mAlive.load(std::memory_order_acquire) && mCallable && mCallable->alive();
        }

        void revoke() noexcept override {
            mAlive.store(false, std::memory_order_release);
        }

        [[nodiscard]] auto invokeSync(const std::span<const Reflect::BridgeValue> args, Reflect::BorrowLease*)
                -> Expected<Reflect::BridgeValue> override {
            if (!alive()) {
                return Reflect::bridgeUnexpected(Reflect::BridgeErrorCode::ObjectRevoked,
                                                 "JS RPC endpoint has been unloaded");
            }
            if (!mCallable->canInvokeSyncHere()) {
                return Reflect::bridgeUnexpected(Reflect::BridgeErrorCode::CrossThreadSyncCallForbidden,
                                                 "cannot synchronously invoke JavaScript RPC endpoint from a "
                                                 "background thread; use callAsync()");
            }
            return mCallable->invoke(args);
        }

        [[nodiscard]] auto invokeAsync(std::vector<Reflect::BridgeValue> args) -> Reflect::BridgeAsync override {
            if (!alive()) {
                auto state = Reflect::BridgeAsyncState::create();
                state->reject(Reflect::bridgeError(Reflect::BridgeErrorCode::ObjectRevoked,
                                                   "JS RPC endpoint has been unloaded"));
                return state;
            }
            return mCallable->invokeAsync(std::move(args));
        }

        [[nodiscard]] auto invokeWire(const std::span<const std::uint8_t> requestFrame)
                -> Expected<Reflect::ByteBuffer> override {
            if (!mIsWire) {
                return Reflect::bridgeUnexpected(Reflect::BridgeErrorCode::SchemaMismatch,
                                                 "JS RPC endpoint was not registered with { wire: true }");
            }
            if (!alive()) {
                return Reflect::bridgeUnexpected(Reflect::BridgeErrorCode::ObjectRevoked,
                                                 "JS RPC endpoint has been unloaded");
            }
            if (!mCallable->canInvokeSyncHere()) {
                return Reflect::bridgeUnexpected(
                        Reflect::BridgeErrorCode::CrossThreadSyncCallForbidden,
                        "cannot synchronously invoke JavaScript CloverWire endpoint from a background thread");
            }
            auto reqBuf = Reflect::ByteBuffer::copyOf(requestFrame);
            auto reqVal = Reflect::toBridge(reqBuf);
            if (!reqVal) {
                return unexpected(std::move(reqVal).error());
            }
            std::array callArgs{std::move(*reqVal)};
            auto       rawRet = mCallable->invoke(callArgs);
            if (!rawRet) {
                return unexpected(std::move(rawRet).error());
            }
            if (std::holds_alternative<Reflect::BridgeAsync>(rawRet->data)) {
                return Reflect::bridgeUnexpected(Reflect::BridgeErrorCode::PromiseReturnedToSyncCaller,
                                                 "JS CloverWire endpoint returned a Promise to a synchronous caller");
            }
            return bridgeValueToByteBuffer(*rawRet);
        }

        [[nodiscard]] auto invokeWireAsync(std::vector<std::uint8_t> requestFrame) -> Reflect::BridgeAsync override {
            auto outState = Reflect::BridgeAsyncState::create();
            if (!mIsWire) {
                outState->reject(Reflect::bridgeError(Reflect::BridgeErrorCode::SchemaMismatch,
                                                      "JS RPC endpoint was not registered with { wire: true }"));
                return outState;
            }
            if (!alive()) {
                outState->reject(Reflect::bridgeError(Reflect::BridgeErrorCode::ObjectRevoked,
                                                      "JS RPC endpoint has been unloaded"));
                return outState;
            }
            const auto reqBuf = Reflect::ByteBuffer::copyOf(std::span<const std::uint8_t>{requestFrame});
            auto       reqVal = Reflect::toBridge(reqBuf);
            if (!reqVal) {
                outState->reject(std::move(reqVal).error());
                return outState;
            }
            std::vector<Reflect::BridgeValue> callArgs;
            callArgs.push_back(std::move(*reqVal));
            const auto inner = mCallable->invokeAsync(std::move(callArgs));
            inner->then([outState](const Expected<Reflect::BridgeValue>& outcome) {
                if (!outcome) {
                    outState->reject(outcome.error());
                    return;
                }
                auto buf = bridgeValueToByteBuffer(*outcome);
                if (!buf) {
                    outState->reject(std::move(buf).error());
                    return;
                }
                if (auto bv = Reflect::toBridge(*buf); bv) {
                    outState->resolve(std::move(*bv));
                } else {
                    outState->reject(std::move(bv).error());
                }
            });
            return outState;
        }

    private:
        std::string             mOwnerKey;
        Bridge::HandleOptions   mOptions;
        bool                    mIsWire{false};
        Reflect::BridgeCallable mCallable;
        std::atomic<bool>       mAlive{true};
    };

    class JsStreamSubscriber final : public Bridge::Detail::StreamSubscriberImpl {
    public:
        JsStreamSubscriber(JsRuntime::State::SelfCell* stateCell,
                           std::string                 ownerKey,
                           JsStreamBatchCallback       callback) noexcept
            : mStateCell(stateCell), mOwnerKey(std::move(ownerKey)), mCallback(std::move(callback)) {}

        [[nodiscard]] auto ownerKey() const noexcept -> std::string_view override {
            return mOwnerKey;
        }

        [[nodiscard]] bool wantsJsThread() const noexcept override {
            return true;
        }

        [[nodiscard]] bool alive() const noexcept override {
            return mAlive.load(std::memory_order_acquire) && mCallback.valid();
        }

        void revoke() noexcept override {
            mAlive.store(false, std::memory_order_release);
        }

        void onBatch(const std::span<const Bridge::Detail::StreamItemPtr> batch) override {
            if (!alive() || batch.empty()) {
                return;
            }
            auto* const live = mStateCell != nullptr ? mStateCell->state.load(std::memory_order_acquire) : nullptr;
            if (live == nullptr || !live->isAttached() || !live->isOnMainThread()) {
                return;
            }
            v8::Isolate* const isolate = live->mIsolate;
            if (isolate == nullptr) {
                return;
            }
            const v8::Isolate::Scope isolateScope(isolate);
            const v8::HandleScope    handleScope(isolate);
            const auto               context = live->mContext.Get(isolate);
            const v8::Context::Scope contextScope(context);
            if (!alive() || !mCallback.belongsTo(isolate)) {
                return;
            }
            const auto fnVal = mCallback.local(isolate);
            if (fnVal.IsEmpty() || !fnVal->IsFunction()) {
                return;
            }
            std::vector<v8::Local<v8::Value>> jsItems;
            jsItems.reserve(batch.size());
            for (const auto& itemPtr: batch) {
                if (!itemPtr) {
                    continue;
                }
                auto bv = itemPtr->ensureBridgeValue();
                if (!bv) {
                    continue;
                }
                if (auto jsVal = bridgeValueToV8(isolate, context, **bv); jsVal) {
                    jsItems.push_back(*jsVal);
                }
            }
            if (jsItems.empty()) {
                return;
            }
            const v8::TryCatch   tryCatch(isolate);
            v8::Local<v8::Value> argv[1]{
                    v8::Array::New(isolate, jsItems.data(), jsItems.size()),
            };
            (void) fnVal.As<v8::Function>()->Call(context, v8::Undefined(isolate), 1, argv);
        }

    private:
        JsRuntime::State::SelfCell* mStateCell{nullptr};
        std::string                 mOwnerKey;
        JsStreamBatchCallback       mCallback;
        std::atomic<bool>           mAlive{true};
    };

    [[nodiscard]] auto marshalJsCallArgs(v8::Isolate*                   isolate,
                                         const v8::Local<v8::Context>   context,
                                         const std::string_view         callerOwner,
                                         const std::string_view         targetPlugin,
                                         const std::string_view         endpointName,
                                         const Alka::Rest<Alka::Value>& jsArgs,
                                         Reflect::BorrowLease* const    activeLease,
                                         const bool forceSnapshot) -> Expected<std::vector<Reflect::BridgeValue>> {
        bool       needsSnapshot = false;
        const auto schema =
                Bridge::Detail::lookupRpcSchemaImpl(callerOwner, targetPlugin, endpointName, &needsSnapshot);
        if (forceSnapshot) {
            needsSnapshot = true;
        }

        std::vector<Reflect::BridgeValue> packed;
        packed.reserve(jsArgs.size());
        for (std::size_t i = 0; i < jsArgs.size(); ++i) {
            const auto                 rawVal = jsArgs[i].valid() && jsArgs[i].belongsTo(isolate)
                                                        ? jsArgs[i].local(isolate)
                                                        : v8::Undefined(isolate).As<v8::Value>();
            const Reflect::TypeSchema* paramSchema =
                    schema != nullptr && i < schema->paramTypes.size() ? schema->paramTypes[i] : nullptr;
            auto converted = paramSchema != nullptr || needsSnapshot
                                     ? bridgeValueFromV8WithSchema(
                                               isolate, context, rawVal, paramSchema, activeLease, needsSnapshot)
                                     : bridgeValueFromV8(isolate, context, rawVal, activeLease);
            if (!converted) {
                return unexpected(
                        Reflect::prependErrorPath(std::move(converted).error(), "arg[" + std::to_string(i) + "]"));
            }
            packed.push_back(std::move(*converted));
        }
        return packed;
    }

    [[nodiscard]] auto invokeJsGetValue(const Alka::CallInfo&  call,
                                        const std::string_view callerOwner,
                                        const std::string_view targetPlugin,
                                        const std::string_view name) -> Alka::Value {
        v8::Isolate* const isolate = call.mIsolate != nullptr ? call.mIsolate : v8::Isolate::GetCurrent();
        const auto         context = !call.mContext.IsEmpty() ? call.mContext : isolate->GetCurrentContext();
        const auto         raw     = Bridge::Detail::getValueImpl(callerOwner, targetPlugin, name);
        if (!raw) {
            throw Alka::JsException(raw.error().message);
        }
        const auto jsVal = bridgeValueToV8(isolate, context, *raw);
        if (!jsVal) {
            throw Alka::JsException(jsVal.error().message);
        }
        Alka::ConvertCtx cx{isolate, context};
        return Alka::Value{cx, *jsVal};
    }

    [[nodiscard]] auto invokeJsRpcAsync(const Alka::CallInfo&          call,
                                        const std::string_view         callerOwner,
                                        const std::string_view         targetPlugin,
                                        const std::string_view         name,
                                        const Alka::Rest<Alka::Value>& args) -> JsPromiseAny {
        v8::Isolate* const isolate = call.mIsolate != nullptr ? call.mIsolate : v8::Isolate::GetCurrent();
        const auto         context = !call.mContext.IsEmpty() ? call.mContext : isolate->GetCurrentContext();
        Alka::ConvertCtx   cx{isolate, context};

        Reflect::BridgeAsync asyncState;
        if (auto packed = marshalJsCallArgs(isolate, context, callerOwner, targetPlugin, name, args, nullptr, false);
            !packed) {
            asyncState = Reflect::BridgeAsyncState::create();
            asyncState->reject(std::move(packed).error());
        } else {
            asyncState = Bridge::Detail::callRpcAsyncImpl(callerOwner, targetPlugin, name, std::move(*packed));
        }
        auto jsPromise = bridgeValueToV8(isolate, context, Reflect::BridgeValue{std::move(asyncState)});
        if (!jsPromise) {
            throw Alka::JsException(jsPromise.error().message);
        }
        return JsPromiseAny{cx, *jsPromise};
    }

    [[nodiscard]] auto invokeJsRpcSync(const Alka::CallInfo&          call,
                                       const std::string_view         callerOwner,
                                       const std::string_view         targetPlugin,
                                       const std::string_view         name,
                                       const Alka::Rest<Alka::Value>& args) -> Alka::Value {
        v8::Isolate* const isolate = call.mIsolate != nullptr ? call.mIsolate : v8::Isolate::GetCurrent();
        const auto         context = !call.mContext.IsEmpty() ? call.mContext : isolate->GetCurrentContext();
        const Reflect::BorrowScopeGuard borrowScope;

        auto packed = marshalJsCallArgs(
                isolate, context, callerOwner, targetPlugin, name, args, borrowScope.lease().get(), false);
        if (!packed) {
            throw Alka::JsException(packed.error().message);
        }
        const auto ret =
                Bridge::Detail::callRpcSyncImpl(callerOwner, targetPlugin, name, *packed, borrowScope.lease().get());
        if (!ret) {
            throw Alka::JsException(ret.error().message);
        }
        if (std::holds_alternative<Reflect::BridgeAsync>(ret->data)) {
            throw Alka::JsException("RPC endpoint '" + std::string(name) +
                                    "' returned a Promise; use call() instead of callSync()");
        }
        const auto jsRet = bridgeValueToV8(isolate, context, *ret);
        if (!jsRet) {
            throw Alka::JsException(jsRet.error().message);
        }
        Alka::ConvertCtx cx{isolate, context};
        return Alka::Value{cx, *jsRet};
    }

    [[nodiscard]] auto invokeJsWireAsync(const Alka::CallInfo&  call,
                                         const std::string_view callerOwner,
                                         const std::string_view targetPlugin,
                                         const std::string_view name,
                                         const JsBytesView&     frame) -> JsPromiseBytes {
        v8::Isolate* const isolate = call.mIsolate != nullptr ? call.mIsolate : v8::Isolate::GetCurrent();
        const auto         context = !call.mContext.IsEmpty() ? call.mContext : isolate->GetCurrentContext();
        const std::span    span{reinterpret_cast<const std::uint8_t*>(frame.data()), frame.size()};
        auto               asyncState = Bridge::Detail::callRpcWireAsyncImpl(callerOwner, targetPlugin, name, span);
        auto               jsPromise  = bridgeValueToV8(isolate, context, Reflect::BridgeValue{std::move(asyncState)});
        if (!jsPromise) {
            throw Alka::JsException(jsPromise.error().message);
        }
        Alka::ConvertCtx cx{isolate, context};
        return JsPromiseBytes{cx, *jsPromise};
    }

    [[nodiscard]] auto invokeJsWireSync(const Alka::CallInfo&  call,
                                        const std::string_view callerOwner,
                                        const std::string_view targetPlugin,
                                        const std::string_view name,
                                        const JsBytesView&     frame) -> JsBytesView {
        v8::Isolate* const isolate = call.mIsolate != nullptr ? call.mIsolate : v8::Isolate::GetCurrent();
        const auto         context = !call.mContext.IsEmpty() ? call.mContext : isolate->GetCurrentContext();
        const std::span    span{reinterpret_cast<const std::uint8_t*>(frame.data()), frame.size()};
        const auto         out = Bridge::Detail::callRpcWireImpl(callerOwner, targetPlugin, name, span);
        if (!out) {
            throw Alka::JsException(out.error().message);
        }
        const auto bv = Reflect::toBridge(*out);
        if (!bv) {
            throw Alka::JsException(bv.error().message);
        }
        const auto jsVal = bridgeValueToV8(isolate, context, *bv);
        if (!jsVal) {
            throw Alka::JsException(jsVal.error().message);
        }
        Alka::ConvertCtx cx{isolate, context};
        auto             view = Alka::fromJs<JsBytesView>(cx, *jsVal);
        if (!view) {
            throw Alka::JsException(view.error().message());
        }
        return std::move(*view);
    }

    void invokeJsPushStream(const Alka::CallInfo&  call,
                            const std::string_view callerOwner,
                            const std::string_view targetPlugin,
                            const std::string_view name,
                            const Alka::Value&     item) {
        v8::Isolate* const isolate = call.mIsolate != nullptr ? call.mIsolate : v8::Isolate::GetCurrent();
        const auto         context = !call.mContext.IsEmpty() ? call.mContext : isolate->GetCurrentContext();
        const auto         backend = Bridge::Detail::openStreamImpl(callerOwner, targetPlugin, name);
        if (!backend) {
            throw Alka::JsException(backend.error().message);
        }
        const auto rawVal =
                item.valid() && item.belongsTo(isolate) ? item.local(isolate) : v8::Undefined(isolate).As<v8::Value>();
        auto converted =
                bridgeValueFromV8WithSchema(isolate, context, rawVal, nullptr, nullptr, /*snapshotPlainObjects=*/true);
        if (!converted) {
            throw Alka::JsException(converted.error().message);
        }
        auto streamItem = std::make_shared<const Bridge::Detail::StreamItem>(std::move(*converted));
        if (const auto pushed = (*backend)->pushItem(std::move(streamItem)); !pushed) {
            throw Alka::JsException(pushed.error().message);
        }
    }

    [[nodiscard]] auto invokeJsSharedMemory(const Alka::CallInfo&                              call,
                                            const std::string_view                             callerOwner,
                                            const std::string_view                             targetPlugin,
                                            const std::string_view                             name,
                                            const double                                       byteLength,
                                            const std::optional<BridgeSharedMemoryOptionsDto>& options,
                                            const bool defaultCreate) -> JsSharedArrayBuffer {
        v8::Isolate* const isolate    = call.mIsolate != nullptr ? call.mIsolate : v8::Isolate::GetCurrent();
        const auto         context    = !call.mContext.IsEmpty() ? call.mContext : isolate->GetCurrentContext();
        const auto         defaultVis = targetPlugin.empty() ? Bridge::Visibility::Private : Bridge::Visibility::Public;
        const Bridge::SharedMemoryOptions opts{
                .visibility = options && options->visibility ? static_cast<Bridge::Visibility>(*options->visibility)
                                                             : defaultVis,
                .create     = options && options->create ? *options->create : defaultCreate,
        };
        const std::size_t size = byteLength > 0.0 ? static_cast<std::size_t>(byteLength) : 0;
        const auto        buf  = Bridge::Detail::openSharedMemoryImpl(callerOwner, targetPlugin, name, size, opts);
        if (!buf) {
            throw Alka::JsException(buf.error().message);
        }
        const auto sab = sharedByteBufferToV8(isolate, *buf);
        if (!sab) {
            throw Alka::JsException(sab.error().message);
        }
        Alka::ConvertCtx cx{isolate, context};
        return JsSharedArrayBuffer{cx, *sab};
    }

} // namespace

bool BridgePeerApi::has(std::string name) const {
    return Bridge::Detail::hasValueImpl(mCallerOwner, mTargetPlugin, name);
}

auto BridgePeerApi::get(const Alka::CallInfo& call, std::string name) const -> Alka::Value {
    return invokeJsGetValue(call, mCallerOwner, mTargetPlugin, name);
}

auto BridgePeerApi::call(const Alka::CallInfo& call, std::string name, Alka::Rest<Alka::Value> args) const
        -> JsPromiseAny {
    return invokeJsRpcAsync(call, mCallerOwner, mTargetPlugin, name, args);
}

auto BridgePeerApi::callSync(const Alka::CallInfo& call, std::string name, Alka::Rest<Alka::Value> args) const
        -> Alka::Value {
    return invokeJsRpcSync(call, mCallerOwner, mTargetPlugin, name, args);
}

auto BridgePeerApi::callWire(const Alka::CallInfo& call, std::string name, JsBytesView frame) const -> JsPromiseBytes {
    return invokeJsWireAsync(call, mCallerOwner, mTargetPlugin, name, frame);
}

auto BridgePeerApi::callWireSync(const Alka::CallInfo& call, std::string name, JsBytesView frame) const -> JsBytesView {
    return invokeJsWireSync(call, mCallerOwner, mTargetPlugin, name, frame);
}

void BridgePeerApi::pushStream(const Alka::CallInfo& call, std::string name, Alka::Value item) const {
    invokeJsPushStream(call, mCallerOwner, mTargetPlugin, name, item);
}

auto BridgePeerApi::subscribe(std::string name, JsStreamBatchCallback onBatch) const -> double {
    if (mState == nullptr || !onBatch.valid()) {
        return 0.0;
    }
    auto       sub = std::make_shared<JsStreamSubscriber>(mState->selfCell(), mCallerOwner, std::move(onBatch));
    const auto id  = Bridge::Detail::subscribeStreamImpl(mCallerOwner, mTargetPlugin, name, std::move(sub));
    if (!id) {
        throw Alka::JsException(id.error().message);
    }
    return static_cast<double>(*id);
}

bool BridgePeerApi::unsubscribe(const double id) const {
    if (!(id > 0.0)) {
        return false;
    }
    return Bridge::Detail::unsubscribeStreamImpl(static_cast<Bridge::BridgeHandleId>(id));
}

auto BridgePeerApi::sharedMemory(const Alka::CallInfo&                       call,
                                 std::string                                 name,
                                 const double                                byteLength,
                                 std::optional<BridgeSharedMemoryOptionsDto> options) const -> JsSharedArrayBuffer {
    return invokeJsSharedMemory(call, mCallerOwner, mTargetPlugin, name, byteLength, options, /*defaultCreate=*/false);
}

void BridgeApi::expose(const Alka::CallInfo&                 call,
                       std::string                           name,
                       Alka::Value                           value,
                       std::optional<BridgeExposeOptionsDto> options) {
    v8::Isolate* const isolate = call.mIsolate != nullptr ? call.mIsolate : v8::Isolate::GetCurrent();
    const auto         context = !call.mContext.IsEmpty() ? call.mContext : isolate->GetCurrentContext();
    const auto         rawVal =
            value.valid() && value.belongsTo(isolate) ? value.local(isolate) : v8::Undefined(isolate).As<v8::Value>();
    auto bv = bridgeValueFromV8(isolate, context, rawVal);
    if (!bv) {
        throw Alka::JsException(bv.error().message);
    }
    Bridge::ExposeOptions opts{
            .visibility = options && options->visibility ? static_cast<Bridge::Visibility>(*options->visibility)
                                                         : Bridge::Visibility::Private,
            .overwrite  = !options || !options->overwrite || *options->overwrite,
    };
    if (const auto exposed = Bridge::Detail::exposeValueImpl(mOwnerName, name, std::move(*bv), opts); !exposed) {
        throw Alka::JsException(exposed.error().message);
    }
}

bool BridgeApi::unexpose(std::string name) {
    return Bridge::Detail::unexposeValueImpl(mOwnerName, name);
}

bool BridgeApi::has(std::string name) const {
    return Bridge::Detail::hasValueImpl(mOwnerName, {}, name);
}

auto BridgeApi::get(const Alka::CallInfo& call, std::string name) const -> Alka::Value {
    return invokeJsGetValue(call, mOwnerName, {}, name);
}

auto BridgeApi::handle(std::string name, JsEventCallback callback, std::optional<BridgeHandleOptionsDto> options)
        -> double {
    if (mState == nullptr || !callback.valid()) {
        return 0.0;
    }
    v8::Isolate* const isolate = v8::Isolate::GetCurrent();
    const auto         context = isolate->GetCurrentContext();
    if (!callback.belongsTo(isolate)) {
        throw Alka::JsException("callback belongs to a different V8 Isolate");
    }
    auto bv = bridgeValueFromV8(isolate, context, callback.local(isolate));
    if (!bv || !std::holds_alternative<Reflect::BridgeCallable>(bv->data)) {
        throw Alka::JsException("expected function callback for Bridge.handle");
    }

    Bridge::HandleOptions opts{
            .visibility = options && options->visibility ? static_cast<Bridge::Visibility>(*options->visibility)
                                                         : Bridge::Visibility::Private,
            .exposure   = options && options->exposure ? static_cast<Bridge::Exposure>(*options->exposure)
                                                       : Bridge::Exposure::MainOnly,
            .execution  = options && options->execution ? static_cast<Bridge::ExecutionPolicy>(*options->execution)
                                                        : Bridge::ExecutionPolicy::JsThread,
            .overwrite  = !options || !options->overwrite || *options->overwrite,
    };
    const bool isWire = options && options->wire && *options->wire;

    auto endpoint = std::make_shared<JsRpcEndpoint>(
            mOwnerName, opts, isWire, std::get<Reflect::BridgeCallable>(std::move(bv->data)));
    const auto id = Bridge::Detail::registerRpcImpl(mOwnerName, name, std::move(endpoint));
    if (!id) {
        throw Alka::JsException(id.error().message);
    }
    return static_cast<double>(*id);
}

bool BridgeApi::unhandle(std::variant<double, std::string> idOrName) {
    if (const auto* idPtr = std::get_if<double>(&idOrName)) {
        if (!(*idPtr > 0.0)) {
            return false;
        }
        return Bridge::Detail::unregisterRpcByIdImpl(static_cast<Bridge::BridgeHandleId>(*idPtr));
    }
    return Bridge::Detail::unregisterRpcByNameImpl(mOwnerName, std::get<std::string>(idOrName));
}

auto BridgeApi::call(const Alka::CallInfo& call, std::string name, Alka::Rest<Alka::Value> args) const -> JsPromiseAny {
    return invokeJsRpcAsync(call, mOwnerName, {}, name, args);
}

auto BridgeApi::callSync(const Alka::CallInfo& call, std::string name, Alka::Rest<Alka::Value> args) const
        -> Alka::Value {
    return invokeJsRpcSync(call, mOwnerName, {}, name, args);
}

auto BridgeApi::callWire(const Alka::CallInfo& call, std::string name, JsBytesView frame) const -> JsPromiseBytes {
    return invokeJsWireAsync(call, mOwnerName, {}, name, frame);
}

auto BridgeApi::callWireSync(const Alka::CallInfo& call, std::string name, JsBytesView frame) const -> JsBytesView {
    return invokeJsWireSync(call, mOwnerName, {}, name, frame);
}

void BridgeApi::createStream(std::string name, std::optional<BridgeStreamOptionsDto> options) {
    Bridge::StreamOptions opts{
            .visibility   = options && options->visibility ? static_cast<Bridge::Visibility>(*options->visibility)
                                                           : Bridge::Visibility::Private,
            .exposure     = options && options->exposure ? static_cast<Bridge::Exposure>(*options->exposure)
                                                         : Bridge::Exposure::MainOnly,
            .capacity     = options && options->capacity && *options->capacity > 0.0
                                    ? static_cast<std::size_t>(*options->capacity)
                                    : 1024,
            .maxBatchSize = options && options->maxBatchSize && *options->maxBatchSize > 0.0
                                    ? static_cast<std::size_t>(*options->maxBatchSize)
                                    : 64,
            .overflow     = options && options->overflow ? static_cast<Bridge::OverflowPolicy>(*options->overflow)
                                                         : Bridge::OverflowPolicy::DropOldest,
            .overwrite    = !options || !options->overwrite || *options->overwrite,
    };
    if (const auto created = Bridge::Detail::createStreamImpl(mOwnerName, name, opts); !created) {
        throw Alka::JsException(created.error().message);
    }
}

void BridgeApi::pushStream(const Alka::CallInfo& call, std::string name, Alka::Value item) const {
    invokeJsPushStream(call, mOwnerName, {}, name, item);
}

bool BridgeApi::closeStream(std::string name) {
    if (auto br = Manager::getInstance().getModule<BridgeRuntime>()) {
        return br->closeStreamByName(mOwnerName, name);
    }
    return false;
}

auto BridgeApi::subscribe(std::string name, JsStreamBatchCallback onBatch) const -> double {
    if (mState == nullptr || !onBatch.valid()) {
        return 0.0;
    }
    auto       sub = std::make_shared<JsStreamSubscriber>(mState->selfCell(), mOwnerName, std::move(onBatch));
    const auto id  = Bridge::Detail::subscribeStreamImpl(mOwnerName, {}, name, std::move(sub));
    if (!id) {
        throw Alka::JsException(id.error().message);
    }
    return static_cast<double>(*id);
}

bool BridgeApi::unsubscribe(const double id) const {
    if (!(id > 0.0)) {
        return false;
    }
    return Bridge::Detail::unsubscribeStreamImpl(static_cast<Bridge::BridgeHandleId>(id));
}

auto BridgeApi::sharedMemory(const Alka::CallInfo&                       call,
                             std::string                                 name,
                             const double                                byteLength,
                             std::optional<BridgeSharedMemoryOptionsDto> options) const -> JsSharedArrayBuffer {
    return invokeJsSharedMemory(call, mOwnerName, {}, name, byteLength, options, /*defaultCreate=*/true);
}

auto BridgeApi::peer(std::string pluginName) -> BridgePeerApi* {
    return acquireBridgePeer(mState, mOwnerName, std::move(pluginName));
}

} // namespace CloverNT::Core::Modules::bridge
