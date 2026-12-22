#include <CloverNT/Core/JsHost/ReflectBridgeInternal.hpp>

#include <cstddef>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

namespace CloverNT::Core::JsHost::Detail {

namespace {

    class JsBridgeCallable final : public Reflect::BridgeCallableImpl {
    public:
        JsBridgeCallable(v8::Isolate* isolate, const v8::Local<v8::Context> context, const v8::Local<v8::Function> fn)
            : mFn(ScopedJsValue::make(isolate, context, fn)),
              mDispatcher(isolate),
              mOwnerPlugin(Reflect::CurrentOwnerPluginName()) {}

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
                return Reflect::BridgeUnexpected(Reflect::BridgeErrorCode::ObjectRevoked,
                                                 "callback is no longer available");
            }
            if (!canInvokeSyncHere()) {
                return Reflect::BridgeUnexpected(
                        Reflect::BridgeErrorCode::CrossThreadSyncCallForbidden,
                        "cannot synchronously call a JavaScript function from a background thread");
            }
            auto res = mFn.enter<Expected<Reflect::BridgeValue>>(
                    [&](const Alka::ConvertCtx&    cx,
                        const v8::Local<v8::Value> fnVal) -> Alka::Result<Expected<Reflect::BridgeValue>> {
                        std::vector<v8::Local<v8::Value>> argv;
                        argv.reserve(args.size());
                        for (std::size_t i = 0; i < args.size(); ++i) {
                            auto jsArg = BridgeValueToV8(cx.mIsolate, cx.mContext, args[i]);
                            if (!jsArg) {
                                return Expected<Reflect::BridgeValue>{Unexpected(Reflect::PrependErrorPath(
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
                            return Expected<Reflect::BridgeValue>{Reflect::BridgeUnexpected(
                                    Reflect::BridgeErrorCode::ExecutionFailed,
                                    ExtractExceptionMessage(cx.mIsolate, cx.mContext, tryCatch))};
                        }
                        return BridgeValueFromV8(cx.mIsolate, cx.mContext, jsRet);
                    });
            if (!res) {
                return Reflect::BridgeUnexpected(Reflect::BridgeErrorCode::ExecutionFailed, res.error().mMessage);
            }
            return std::move(*res);
        }

        [[nodiscard]] auto post(std::vector<Reflect::BridgeValue> args) -> Expected<void> override {
            if (!alive()) {
                return Reflect::BridgeUnexpected(Reflect::BridgeErrorCode::ObjectRevoked,
                                                 "JavaScript runtime is no longer available");
            }
            if (canInvokeSyncHere()) {
                auto syncRes = invoke(args);
                if (!syncRes) {
                    return Unexpected(std::move(syncRes).error());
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
                                auto jsArg = BridgeValueToV8(cx.mIsolate, cx.mContext, capturedArgs[i]);
                                if (!jsArg) {
                                    ReflectLogger().error("Async JS callback arg[{}]: {}", i, jsArg.error().message);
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
                                ReflectLogger().error("Async JS callback threw: {}",
                                                      ExtractExceptionMessage(cx.mIsolate, cx.mContext, tryCatch));
                            }
                            return {};
                        });
            });
            if (!posted) {
                return Reflect::BridgeUnexpected(Reflect::BridgeErrorCode::ObjectRevoked,
                                                 "failed to schedule callback on JavaScript thread");
            }
            return {};
        }

        [[nodiscard]] auto invokeAsync(std::vector<Reflect::BridgeValue> args) -> Reflect::BridgeAsync override {
            auto asyncOut = Reflect::BridgeAsyncState::create();
            if (!alive()) {
                asyncOut->reject(Reflect::BridgeError(Reflect::BridgeErrorCode::ObjectRevoked,
                                                      "callback is no longer available"));
                return asyncOut;
            }
            auto runOnJs = [fnCopy = mFn, capturedArgs = std::move(args), asyncOut]() mutable {
                auto entered = fnCopy.enter<void>([&](Alka::ConvertCtx&          cx,
                                                      const v8::Local<v8::Value> fnVal) -> Alka::Result<void> {
                    std::vector<v8::Local<v8::Value>> argv;
                    argv.reserve(capturedArgs.size());
                    for (std::size_t i = 0; i < capturedArgs.size(); ++i) {
                        auto jsArg = BridgeValueToV8(cx.mIsolate, cx.mContext, capturedArgs[i]);
                        if (!jsArg) {
                            asyncOut->reject(Reflect::PrependErrorPath(std::move(jsArg).error(),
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
                                Reflect::BridgeError(Reflect::BridgeErrorCode::ExecutionFailed,
                                                     ExtractExceptionMessage(cx.mIsolate, cx.mContext, tryCatch)));
                        return {};
                    }
                    auto converted = BridgeValueFromV8(cx.mIsolate, cx.mContext, jsRet);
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
                            Reflect::BridgeError(Reflect::BridgeErrorCode::ExecutionFailed, entered.error().mMessage));
                }
            };

            if (canInvokeSyncHere()) {
                runOnJs();
            } else if (!mDispatcher.post(std::move(runOnJs))) {
                asyncOut->reject(Reflect::BridgeError(Reflect::BridgeErrorCode::ObjectRevoked,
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
                return Reflect::BridgeUnexpected(Reflect::BridgeErrorCode::ObjectRevoked,
                                                 "object is no longer available");
            }
            if (!canAccessSyncHere()) {
                return Reflect::BridgeUnexpected(
                        Reflect::BridgeErrorCode::CrossThreadSyncCallForbidden,
                        "cannot synchronously inspect JavaScript object from a background thread");
            }
            auto res = mObj.enter<Expected<bool>>([&](const Alka::ConvertCtx&    cx,
                                                      const v8::Local<v8::Value> val) -> Alka::Result<Expected<bool>> {
                const v8::TryCatch tryCatch(cx.mIsolate);
                bool               found = false;
                if (!val.As<v8::Object>()->Has(cx.mContext, V8Str(cx.mIsolate, key)).To(&found)) {
                    return Expected<bool>{
                            Reflect::BridgeUnexpected(Reflect::BridgeErrorCode::ExecutionFailed,
                                                      ExtractExceptionMessage(cx.mIsolate, cx.mContext, tryCatch))};
                }
                return Expected<bool>{found};
            });
            if (!res) {
                return Reflect::BridgeUnexpected(Reflect::BridgeErrorCode::ExecutionFailed, res.error().mMessage);
            }
            return std::move(*res);
        }

        [[nodiscard]] auto getProperty(const std::string_view key) -> Expected<Reflect::BridgeValue> override {
            if (!alive()) {
                return Reflect::BridgeUnexpected(Reflect::BridgeErrorCode::ObjectRevoked,
                                                 "object is no longer available");
            }
            if (!canAccessSyncHere()) {
                return Reflect::BridgeUnexpected(
                        Reflect::BridgeErrorCode::CrossThreadSyncCallForbidden,
                        "cannot synchronously read JavaScript property from a background thread");
            }
            auto res = mObj.enter<Expected<Reflect::BridgeValue>>(
                    [&](const Alka::ConvertCtx&    cx,
                        const v8::Local<v8::Value> val) -> Alka::Result<Expected<Reflect::BridgeValue>> {
                        const v8::TryCatch   tryCatch(cx.mIsolate);
                        v8::Local<v8::Value> propVal;
                        if (!val.As<v8::Object>()->Get(cx.mContext, V8Str(cx.mIsolate, key)).ToLocal(&propVal)) {
                            return Expected<Reflect::BridgeValue>{Reflect::BridgeUnexpected(
                                    Reflect::BridgeErrorCode::ExecutionFailed,
                                    ExtractExceptionMessage(cx.mIsolate, cx.mContext, tryCatch))};
                        }
                        return BridgeValueFromV8(cx.mIsolate, cx.mContext, propVal);
                    });
            if (!res) {
                return Reflect::BridgeUnexpected(Reflect::BridgeErrorCode::ExecutionFailed, res.error().mMessage);
            }
            return std::move(*res);
        }

        [[nodiscard]] auto setProperty(const std::string_view key, Reflect::BridgeValue value)
                -> Expected<void> override {
            if (!alive()) {
                return Reflect::BridgeUnexpected(Reflect::BridgeErrorCode::ObjectRevoked,
                                                 "object is no longer available");
            }
            if (!canAccessSyncHere()) {
                return Reflect::BridgeUnexpected(
                        Reflect::BridgeErrorCode::CrossThreadSyncCallForbidden,
                        "cannot synchronously modify JavaScript property from a background thread");
            }
            auto res = mObj.enter<Expected<void>>(
                    [&](const Alka::ConvertCtx& cx, const v8::Local<v8::Value> val) -> Alka::Result<Expected<void>> {
                        auto jsVal = BridgeValueToV8(cx.mIsolate, cx.mContext, value);
                        if (!jsVal) {
                            return Expected<void>{Unexpected(std::move(jsVal).error())};
                        }
                        const v8::TryCatch tryCatch(cx.mIsolate);
                        bool               ok = false;
                        if (!val.As<v8::Object>()->Set(cx.mContext, V8Str(cx.mIsolate, key), *jsVal).To(&ok) || !ok) {
                            return Expected<void>{Reflect::BridgeUnexpected(
                                    Reflect::BridgeErrorCode::ExecutionFailed,
                                    tryCatch.HasCaught() ? ExtractExceptionMessage(cx.mIsolate, cx.mContext, tryCatch)
                                                         : "failed to set property '" + std::string(key) + "'")};
                        }
                        return Expected<void>{};
                    });
            if (!res) {
                return Reflect::BridgeUnexpected(Reflect::BridgeErrorCode::ExecutionFailed, res.error().mMessage);
            }
            return std::move(*res);
        }

        [[nodiscard]] auto propertyNames() -> Expected<std::vector<std::string>> override {
            if (!alive()) {
                return Reflect::BridgeUnexpected(Reflect::BridgeErrorCode::ObjectRevoked,
                                                 "object is no longer available");
            }
            if (!canAccessSyncHere()) {
                return Reflect::BridgeUnexpected(
                        Reflect::BridgeErrorCode::CrossThreadSyncCallForbidden,
                        "cannot synchronously enumerate JavaScript properties from a background thread");
            }
            auto res = mObj.enter<Expected<std::vector<std::string>>>(
                    [&](const Alka::ConvertCtx&    cx,
                        const v8::Local<v8::Value> val) -> Alka::Result<Expected<std::vector<std::string>>> {
                        return Expected<std::vector<std::string>>{ObjectOwnKeys(cx.mContext, val.As<v8::Object>())};
                    });
            if (!res) {
                return Reflect::BridgeUnexpected(Reflect::BridgeErrorCode::ExecutionFailed, res.error().mMessage);
            }
            return std::move(*res);
        }

        [[nodiscard]] auto invokeMethod(const std::string_view method, const std::span<const Reflect::BridgeValue> args)
                -> Expected<Reflect::BridgeValue> override {
            if (!alive()) {
                return Reflect::BridgeUnexpected(Reflect::BridgeErrorCode::ObjectRevoked,
                                                 "object is no longer available");
            }
            if (!canAccessSyncHere()) {
                return Reflect::BridgeUnexpected(
                        Reflect::BridgeErrorCode::CrossThreadSyncCallForbidden,
                        "cannot synchronously call JavaScript method from a background thread");
            }
            auto res = mObj.enter<Expected<Reflect::BridgeValue>>(
                    [&](const Alka::ConvertCtx&    cx,
                        const v8::Local<v8::Value> val) -> Alka::Result<Expected<Reflect::BridgeValue>> {
                        const auto           obj = val.As<v8::Object>();
                        const v8::TryCatch   tryCatch(cx.mIsolate);
                        v8::Local<v8::Value> fnVal;
                        if (!obj->Get(cx.mContext, V8Str(cx.mIsolate, method)).ToLocal(&fnVal) ||
                            !fnVal->IsFunction()) {
                            return Expected<Reflect::BridgeValue>{Reflect::BridgeUnexpected(
                                    Reflect::BridgeErrorCode::MemberNotFound,
                                    "method '" + std::string(method) + "' not found on object")};
                        }
                        std::vector<v8::Local<v8::Value>> argv;
                        argv.reserve(args.size());
                        for (std::size_t i = 0; i < args.size(); ++i) {
                            auto jsArg = BridgeValueToV8(cx.mIsolate, cx.mContext, args[i]);
                            if (!jsArg) {
                                return Expected<Reflect::BridgeValue>{Unexpected(Reflect::PrependErrorPath(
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
                            return Expected<Reflect::BridgeValue>{Reflect::BridgeUnexpected(
                                    Reflect::BridgeErrorCode::ExecutionFailed,
                                    ExtractExceptionMessage(cx.mIsolate, cx.mContext, tryCatch))};
                        }
                        return BridgeValueFromV8(cx.mIsolate, cx.mContext, jsRet);
                    });
            if (!res) {
                return Reflect::BridgeUnexpected(Reflect::BridgeErrorCode::ExecutionFailed, res.error().mMessage);
            }
            return std::move(*res);
        }

        [[nodiscard]] auto postMethod(const std::string_view method, std::vector<Reflect::BridgeValue> args)
                -> Expected<void> override {
            if (canAccessSyncHere()) {
                if (auto syncRes = invokeMethod(method, args); !syncRes) {
                    return Unexpected(std::move(syncRes).error());
                }
                return {};
            }
            if (!mDispatcher.alive()) {
                return Reflect::BridgeUnexpected(Reflect::BridgeErrorCode::ObjectRevoked,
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
                    if (!obj->Get(cx.mContext, V8Str(cx.mIsolate, methodName)).ToLocal(&fnVal) ||
                        !fnVal->IsFunction()) {
                        if (tryCatch.HasCaught()) {
                            ReflectLogger().error("Async JS method '{}' lookup threw: {}",
                                                  methodName,
                                                  ExtractExceptionMessage(cx.mIsolate, cx.mContext, tryCatch));
                        } else {
                            ReflectLogger().error("Async JS method '{}' is not a function", methodName);
                        }
                        return {};
                    }
                    std::vector<v8::Local<v8::Value>> argv;
                    argv.reserve(capturedArgs.size());
                    for (std::size_t i = 0; i < capturedArgs.size(); ++i) {
                        auto jsArg = BridgeValueToV8(cx.mIsolate, cx.mContext, capturedArgs[i]);
                        if (!jsArg) {
                            ReflectLogger().error(
                                    "Async JS method '{}' arg[{}]: {}", methodName, i, jsArg.error().message);
                            return {};
                        }
                        argv.push_back(*jsArg);
                    }
                    (void) fnVal.As<v8::Function>()->Call(
                            cx.mContext, obj, static_cast<int>(argv.size()), argv.empty() ? nullptr : argv.data());
                    if (tryCatch.HasCaught()) {
                        ReflectLogger().error("Async JS method '{}' threw: {}",
                                              methodName,
                                              ExtractExceptionMessage(cx.mIsolate, cx.mContext, tryCatch));
                    }
                    return {};
                });
            });
            if (!posted) {
                return Reflect::BridgeUnexpected(Reflect::BridgeErrorCode::ObjectRevoked,
                                                 "failed to schedule method call on JavaScript thread");
            }
            return {};
        }

        [[nodiscard]] auto invokeMethodAsync(const std::string_view method, std::vector<Reflect::BridgeValue> args)
                -> Reflect::BridgeAsync override {
            auto        asyncOut = Reflect::BridgeAsyncState::create();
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
                    if (!obj->Get(cx.mContext, V8Str(cx.mIsolate, methodName)).ToLocal(&fnVal) ||
                        !fnVal->IsFunction()) {
                        asyncOut->reject(Reflect::BridgeError(Reflect::BridgeErrorCode::MemberNotFound,
                                                              "method '" + methodName + "' not found on object"));
                        return {};
                    }
                    std::vector<v8::Local<v8::Value>> argv;
                    argv.reserve(capturedArgs.size());
                    for (std::size_t i = 0; i < capturedArgs.size(); ++i) {
                        auto jsArg = BridgeValueToV8(cx.mIsolate, cx.mContext, capturedArgs[i]);
                        if (!jsArg) {
                            asyncOut->reject(Reflect::PrependErrorPath(std::move(jsArg).error(),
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
                                Reflect::BridgeError(Reflect::BridgeErrorCode::ExecutionFailed,
                                                     ExtractExceptionMessage(cx.mIsolate, cx.mContext, tryCatch)));
                        return {};
                    }
                    auto converted = BridgeValueFromV8(cx.mIsolate, cx.mContext, jsRet);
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
                            Reflect::BridgeError(Reflect::BridgeErrorCode::ExecutionFailed, entered.error().mMessage));
                }
            };

            if (canAccessSyncHere()) {
                runOnJs();
            } else if (!mDispatcher.post(std::move(runOnJs))) {
                asyncOut->reject(Reflect::BridgeError(Reflect::BridgeErrorCode::ObjectRevoked,
                                                      "JavaScript runtime is no longer available"));
            }
            return asyncOut;
        }

        [[nodiscard]] auto getPropertyAsync(const std::string_view key) -> Reflect::BridgeAsync override {
            auto        asyncOut = Reflect::BridgeAsyncState::create();
            std::string keyStr{key};
            auto        runOnJs = [objCopy = mObj, propKey = std::move(keyStr), asyncOut]() mutable {
                auto entered = objCopy.enter<void>([&](const Alka::ConvertCtx&    cx,
                                                       const v8::Local<v8::Value> val) -> Alka::Result<void> {
                    const v8::TryCatch   tryCatch(cx.mIsolate);
                    v8::Local<v8::Value> propVal;
                    if (!val.As<v8::Object>()->Get(cx.mContext, V8Str(cx.mIsolate, propKey)).ToLocal(&propVal)) {
                        asyncOut->reject(
                                Reflect::BridgeError(Reflect::BridgeErrorCode::ExecutionFailed,
                                                     ExtractExceptionMessage(cx.mIsolate, cx.mContext, tryCatch)));
                        return {};
                    }
                    if (auto converted = BridgeValueFromV8(cx.mIsolate, cx.mContext, propVal); !converted) {
                        asyncOut->reject(std::move(converted).error());
                    } else {
                        asyncOut->resolve(std::move(*converted));
                    }
                    return {};
                });
                if (!entered) {
                    asyncOut->reject(
                            Reflect::BridgeError(Reflect::BridgeErrorCode::ExecutionFailed, entered.error().mMessage));
                }
            };

            if (canAccessSyncHere()) {
                runOnJs();
            } else if (!mDispatcher.post(std::move(runOnJs))) {
                asyncOut->reject(Reflect::BridgeError(Reflect::BridgeErrorCode::ObjectRevoked,
                                                      "JavaScript runtime is no longer available"));
            }
            return asyncOut;
        }

    private:
        ScopedJsValue    mObj;
        Alka::Dispatcher mDispatcher;
    };

} // namespace

auto MakeJsBridgeCallable(v8::Isolate* isolate, const v8::Local<v8::Context> context, const v8::Local<v8::Function> fn)
        -> Reflect::BridgeCallable {
    return std::static_pointer_cast<Reflect::BridgeCallableImpl>(
            std::make_shared<JsBridgeCallable>(isolate, context, fn));
}

auto TryUnwrapJsBridgeCallable(v8::Isolate* isolate, const Reflect::BridgeCallable& callable)
        -> std::optional<v8::Local<v8::Function>> {
    if (callable && callable->nativeTag() == kJsCallableTag) {
        if (const auto* jsCall = static_cast<const JsBridgeCallable*>(callable.get()); jsCall->belongsTo(isolate)) {
            return jsCall->localFunction(isolate);
        }
    }
    return std::nullopt;
}

auto MakeJsRemoteObject(v8::Isolate* isolate, const v8::Local<v8::Context> context, const v8::Local<v8::Object> obj)
        -> Reflect::RemoteObject {
    return std::static_pointer_cast<Reflect::RemoteObjectImpl>(std::make_shared<JsRemoteObject>(isolate, context, obj));
}

auto TryUnwrapJsRemoteObject(v8::Isolate* isolate, const Reflect::RemoteObject& remote)
        -> std::optional<v8::Local<v8::Object>> {
    if (remote && remote->nativeTag() == kJsRemoteTag) {
        if (const auto* jsRemote = static_cast<const JsRemoteObject*>(remote.get()); jsRemote->belongsTo(isolate)) {
            return jsRemote->localObject(isolate);
        }
    }
    return std::nullopt;
}

void CppCallableV8Trampoline(const v8::FunctionCallbackInfo<v8::Value>& args) {
    GuardedCallback(args, [&] {
        v8::Isolate* isolate = args.GetIsolate();
        const auto   context = isolate->GetCurrentContext();
        const auto*  rec     = DataOf<CppCallableRecord>(args);
        if (rec == nullptr || !rec->callable) {
            isolate->ThrowException(v8::Exception::Error(V8Str(isolate, "callback is no longer available")));
            return;
        }

        std::vector<Reflect::BridgeValue> callArgs;
        callArgs.reserve(static_cast<std::size_t>(args.Length()));
        for (int i = 0; i < args.Length(); ++i) {
            Reflect::BorrowScopeGuard borrowScope;
            auto converted = BridgeValueFromV8(isolate, context, args[i], borrowScope.lease().get());
            if (!converted) {
                ThrowBridgeError(
                        isolate,
                        Reflect::PrependErrorPath(std::move(converted).error(), "arg[" + std::to_string(i) + "]"));
                return;
            }
            callArgs.push_back(std::move(*converted));
        }

        auto ret = rec->callable->invoke(callArgs);
        if (!ret) {
            ThrowBridgeError(isolate, ret.error());
            return;
        }
        if (ret->isNull()) {
            return;
        }
        auto jsRet = BridgeValueToV8(isolate, context, *ret);
        if (!jsRet) {
            ThrowBridgeError(isolate, jsRet.error());
            return;
        }
        args.GetReturnValue().Set(*jsRet);
    });
}

} // namespace CloverNT::Core::JsHost::Detail
