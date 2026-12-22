#include <CloverNT/API/Events/EventBus.hpp>
#include <CloverNT/Core/Bindings/EventBinding.hpp>
#include <CloverNT/Core/JsHost/Events.hpp>
#include <CloverNT/Core/JsHost/JsRuntimeState.hpp>
#include <CloverNT/Core/JsHost/ReflectBridge.hpp>
#include <CloverNT/Core/JsHost/Support.hpp>

#include <Alka/Alka.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace CloverNT::Core::Bindings {

bool JsEventControl::cancelled() const noexcept {
    return mInvocation != nullptr ? mInvocation->isCancelled() : mCancelledSnapshot;
}

bool JsEventControl::cancel() noexcept {
    if (!mCanCancel || mInvocation == nullptr) {
        return false;
    }
    mInvocation->cancel();
    mCancelledSnapshot = true;
    return true;
}

void JsEventControl::detach() noexcept {
    if (mInvocation != nullptr) {
        mCancelledSnapshot = mInvocation->isCancelled();
        mInvocation        = nullptr;
    }
}

auto EventsApi::on(std::string name, JsEventCallback callback, const Event::EventPriority priority) -> double {
    return subscribe(name, std::move(callback), false, priority);
}

auto EventsApi::once(std::string name, JsEventCallback callback, const Event::EventPriority priority) -> double {
    return subscribe(name, std::move(callback), true, priority);
}

auto EventsApi::monitor(std::string name, JsEventCallback callback) -> double {
    return subscribe(name, std::move(callback), false, Event::EventPriority::Monitor);
}

auto EventsApi::off(const double id) -> bool {
    if (mState == nullptr || !(id > 0.0)) {
        return false;
    }
    const auto subId   = static_cast<Event::SubscriptionId>(id);
    const bool removed = Event::EventBus::off(subId);
    mState->untrackJsSubscription(subId);
    return removed;
}

auto EventsApi::emit(const Alka::CallInfo& call, std::string name, Alka::Rest<Alka::Value> args) -> bool {
    if (mState == nullptr) {
        return false;
    }
    const auto topic = Event::EventBus::normalizeEmitTopic(name, mOwnerName, /*normalizeBare=*/true);
    if (!topic) {
        throw Alka::JsException(topic.error().message);
    }

    v8::Isolate* const    isolate = call.mIsolate != nullptr ? call.mIsolate : v8::Isolate::GetCurrent();
    const v8::HandleScope handleScope(isolate);
    const auto            context = !call.mContext.IsEmpty() ? call.mContext : isolate->GetCurrentContext();

    std::vector<v8::Local<v8::Value>> rawJsArgs;
    rawJsArgs.reserve(args.size());
    for (const auto& val: args) {
        rawJsArgs.push_back(val.valid() && val.belongsTo(isolate) ? val.local(isolate)
                                                                  : v8::Undefined(isolate).As<v8::Value>());
    }

    auto materialize = [&](const Reflect::MarshalContext& mctx) -> Expected<std::vector<Reflect::BridgeValue>> {
        std::vector<Reflect::BridgeValue> out;
        out.reserve(rawJsArgs.size());
        for (std::size_t i = 0; i < rawJsArgs.size(); ++i) {
            auto converted = JsHost::BridgeValueFromV8(isolate, context, rawJsArgs[i], mctx.activeLease);
            if (!converted) {
                return Unexpected(
                        Reflect::PrependErrorPath(std::move(converted).error(), "arg[" + std::to_string(i) + "]"));
            }
            out.push_back(std::move(*converted));
        }
        return out;
    };

    auto writeBack = [&](const std::span<const Reflect::BridgeValue> updated,
                         Reflect::MarshalContext&) -> Expected<void> {
        const std::size_t limit = std::min(rawJsArgs.size(), updated.size());
        for (std::size_t i = 0; i < limit; ++i) {
            const auto orig = rawJsArgs[i];
            if (orig.IsEmpty() || !orig->IsObject() || orig->IsFunction()) {
                continue;
            }
            if (orig->IsArray() && updated[i].isArray()) {
                const v8::TryCatch tryCatch(isolate);
                const auto         arr   = orig.As<v8::Array>();
                const auto&        items = updated[i].asArray();
                if (!arr->Set(context,
                              JsHost::V8Str(isolate, "length"),
                              v8::Integer::NewFromUnsigned(isolate, static_cast<std::uint32_t>(items.size())))
                             .FromMaybe(false)) {
                    return Reflect::BridgeUnexpected(Reflect::BridgeErrorCode::ExecutionFailed,
                                                     tryCatch.HasCaught()
                                                             ? JsHost::DescribeException(isolate, context, tryCatch)
                                                             : "failed to update array length");
                }
                for (std::size_t k = 0; k < items.size(); ++k) {
                    auto elemJs = JsHost::BridgeValueToV8(isolate, context, items[k]);
                    if (!elemJs) {
                        return Unexpected(elemJs.error());
                    }
                    if (!arr->Set(context, static_cast<std::uint32_t>(k), *elemJs).FromMaybe(false)) {
                        return Reflect::BridgeUnexpected(
                                Reflect::BridgeErrorCode::ExecutionFailed,
                                tryCatch.HasCaught() ? JsHost::DescribeException(isolate, context, tryCatch)
                                                     : "failed to update array element [" + std::to_string(k) + "]");
                    }
                }
            } else if (!orig->IsArray() && !orig->IsArrayBufferView() && !orig->IsArrayBuffer() &&
                       updated[i].isObject()) {
                if (auto res = JsHost::WriteBridgeFieldsToV8Object(isolate, context, orig.As<v8::Object>(), updated[i]);
                    !res) {
                    return res;
                }
            }
        }
        return {};
    };

    const v8::Local<v8::Value> dummyArg{};
    const void* const          fastPtr =
            rawJsArgs.empty() ? static_cast<const void*>(&dummyArg) : static_cast<const void*>(rawJsArgs.data());

    const Reflect::ScopedOwnerPlugin ownerGuard(mOwnerName);
    Event::EventInvocation           inv(*topic,
                                         mOwnerName,
                                         /*cancellable=*/true,
                                         /*mutablePayload=*/!rawJsArgs.empty(),
                                         /*nativeArgs=*/{},
                                         std::move(materialize),
                                         std::move(writeBack),
                                         isolate,
                                         fastPtr,
                                         rawJsArgs.size());

    const auto dispatched = Event::EventBus::dispatchPluginInvocation(inv);
    if (!dispatched) {
        throw Alka::JsException(dispatched.error().message);
    }
    return *dispatched;
}

auto EventsApi::subscribe(const std::string&         name,
                          JsEventCallback            callback,
                          const bool                 once,
                          const Event::EventPriority priority) -> double {
    if (mState == nullptr || !callback.valid()) {
        return -1.0;
    }
    const auto topic = Event::EventBus::normalizeSubscribeTopic(name, mOwnerName, /*normalizeBare=*/true);
    if (!topic) {
        throw Alka::JsException(topic.error().message);
    }

    const auto subId    = Event::EventBus::allocateSubscriptionId();
    auto       activity = Reflect::AcquirePluginActivity(mOwnerName);
    auto       slot     = std::make_shared<JsHost::JsListenerSlot>(subId,
                                                                   priority,
                                                                   once,
                                                                   mOwnerName,
                                                                   std::move(activity),
                                                                   mState->selfCell(),
                                                                   std::move(callback),
                                                                   mState->mAlkaDispatcher);

    const auto added = Event::EventBus::addSlot(*topic, std::move(slot));
    if (!added) {
        throw Alka::JsException(added.error().message);
    }
    mState->trackJsSubscription(*added);
    return static_cast<double>(*added);
}

} // namespace CloverNT::Core::Bindings
