#include <CloverNT/Core/JsHost/ReflectBridgeInternal.hpp>

#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace CloverNT::Core::JsHost::Detail {

namespace {

    void OnJsPromiseSettled(const v8::FunctionCallbackInfo<v8::Value>& args) {
        v8::Isolate* isolate = args.GetIsolate();
        const auto   context = isolate->GetCurrentContext();
        auto*        rec     = DataOf<PromiseReactionRecord>(args);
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
            auto msg = ExtractValueErrorMessage(isolate, context, arg);
            target->reject(Reflect::BridgeError(Reflect::BridgeErrorCode::ExecutionFailed,
                                                msg.empty() ? "promise rejected" : std::move(msg)));
            return;
        }
        if (auto converted = BridgeValueFromV8(isolate, context, arg); !converted) {
            target->reject(std::move(converted).error());
        } else {
            target->resolve(std::move(*converted));
        }
    }

} // namespace

auto WrapV8PromiseToBridgeAsync(v8::Isolate*                        isolate,
                                const v8::Local<v8::Context>        context,
                                const v8::Local<v8::Promise>        promise,
                                Reflect::BorrowLease*               activeLease,
                                std::vector<v8::Local<v8::Object>>& seen,
                                const std::size_t                   depth) -> Expected<Reflect::BridgeValue> {
    auto asyncOut = Reflect::BridgeAsyncState::create();
    if (promise->State() == v8::Promise::kFulfilled) {
        if (auto inner = FromV8Impl(isolate, context, promise->Result(), activeLease, seen, depth + 1); !inner) {
            asyncOut->reject(std::move(inner).error());
        } else {
            asyncOut->resolve(std::move(*inner));
        }
        return Reflect::BridgeValue{std::move(asyncOut)};
    }
    if (promise->State() == v8::Promise::kRejected) {
        auto msg = ExtractValueErrorMessage(isolate, context, promise->Result());
        asyncOut->reject(Reflect::BridgeError(Reflect::BridgeErrorCode::ExecutionFailed,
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
    auto                   onOkFn  = MakeFn(context, &OnJsPromiseSettled, v8::External::New(isolate, rawOk));
    auto                   onErrFn = MakeFn(context, &OnJsPromiseSettled, v8::External::New(isolate, rawErr));
    v8::Local<v8::Promise> chained;
    if (!onOkFn.IsEmpty() && !onErrFn.IsEmpty() && promise->Then(context, onOkFn, onErrFn).ToLocal(&chained)) {
        rawOk->weakFn.Reset(isolate, onOkFn);
        rawOk->weakFn.SetWeak(rawOk, &OnPromiseReactionWeakCallback, v8::WeakCallbackType::kParameter);
        rawErr->weakFn.Reset(isolate, onErrFn);
        rawErr->weakFn.SetWeak(rawErr, &OnPromiseReactionWeakCallback, v8::WeakCallbackType::kParameter);
        auto& st = StateForIsolate(isolate);
        st.promiseReactions.emplace(rawOk, std::move(okRec));
        st.promiseReactions.emplace(rawErr, std::move(errRec));
    } else {
        cell->state.reset();
        asyncOut->reject(Reflect::BridgeError(Reflect::BridgeErrorCode::ExecutionFailed,
                                              tryCatch.HasCaught() ? ExtractExceptionMessage(isolate, context, tryCatch)
                                                                   : "failed to attach Promise settlement handlers"));
    }
    return Reflect::BridgeValue{std::move(asyncOut)};
}

auto BridgeAsyncToV8Promise(v8::Isolate*                 isolate,
                            const v8::Local<v8::Context> context,
                            const Reflect::BridgeAsync&  asyncState) -> Expected<v8::Local<v8::Value>> {
    v8::Local<v8::Promise::Resolver> resolver;
    if (!v8::Promise::Resolver::New(context).ToLocal(&resolver)) {
        return Reflect::BridgeUnexpected(Reflect::BridgeErrorCode::ExecutionFailed, "failed to create Promise");
    }
    const auto promise = resolver->GetPromise();
    if (!asyncState) {
        const v8::TryCatch tryCatch(isolate);
        (void) resolver->Resolve(context, v8::Undefined(isolate));
        return v8::Local<v8::Value>{promise};
    }

    ScopedJsValue    resolverHandle = ScopedJsValue::make(isolate, context, resolver);
    Alka::Dispatcher dispatcher{isolate};
    dispatcher.retain();

    asyncState->then([resolverHandle = std::move(resolverHandle),
                      dispatcher](const Expected<Reflect::BridgeValue>& outcome) mutable {
        auto settleOnJs = [resolverHandle, dispatcher, outcome]() mutable {
            (void) resolverHandle.enter<void>(
                    [&](const Alka::ConvertCtx& cx, const v8::Local<v8::Value> resVal) -> Alka::Result<void> {
                        const v8::TryCatch tryCatch(cx.mIsolate);
                        const auto         res = resVal.As<v8::Promise::Resolver>();
                        if (!outcome) {
                            const auto msg = NormalizeErrorMessage(outcome.error().message);
                            (void) res->Reject(
                                    cx.mContext,
                                    v8::Exception::Error(V8Str(cx.mIsolate, msg.empty() ? "promise rejected" : msg)));
                            return {};
                        }
                        if (outcome->isNull()) {
                            (void) res->Resolve(cx.mContext, v8::Undefined(cx.mIsolate));
                            return {};
                        }
                        if (auto jsVal = BridgeValueToV8(cx.mIsolate, cx.mContext, *outcome); !jsVal) {
                            const auto msg = NormalizeErrorMessage(jsVal.error().message);
                            (void) res->Reject(
                                    cx.mContext,
                                    v8::Exception::Error(V8Str(cx.mIsolate, msg.empty() ? "promise rejected" : msg)));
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
}

} // namespace CloverNT::Core::JsHost::Detail
