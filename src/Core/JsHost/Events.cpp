#include <CloverNT/API/Events/EventBus.hpp>
#include <CloverNT/Core/Bindings/EventBinding.hpp>
#include <CloverNT/Core/JsHost/EventDecoratorRegistry.hpp>
#include <CloverNT/Core/JsHost/Events.hpp>
#include <CloverNT/Core/JsHost/ReflectBridge.hpp>
#include <CloverNT/Core/JsHost/Support.hpp>

#include <Alka/Alka.hpp>

#include <atomic>
#include <cstddef>
#include <ranges>
#include <string>
#include <utility>
#include <vector>

namespace CloverNT::Core::JsHost {

namespace {

    struct ScopedControlInvalidator {
        v8::Isolate*              isolate{};
        Bindings::JsEventControl* ctrl{};

        ~ScopedControlInvalidator() noexcept {
            if (ctrl != nullptr) {
                ctrl->detach();
                if (isolate != nullptr) {
                    Alka::invalidate(isolate, ctrl);
                }
            }
        }
    };

    [[nodiscard]] bool ContainsScopedBorrow(const Reflect::BridgeValue& val) noexcept {
        if (val.isBorrowedObject()) {
            return true;
        }
        if (val.isArray()) {
            for (const auto& elem: val.asArray()) {
                if (ContainsScopedBorrow(elem)) {
                    return true;
                }
            }
            return false;
        }
        if (val.isObject()) {
            for (const auto& fieldVal: val.asObject() | std::views::values) {
                if (ContainsScopedBorrow(fieldVal)) {
                    return true;
                }
            }
            return false;
        }
        return false;
    }

} // namespace

void JsListenerSlot::dispatch(Event::EventInvocation& inv) {
    auto* const state = mStateCell != nullptr ? mStateCell->state.load(std::memory_order_acquire) : nullptr;
    if (state == nullptr || !state->isAttached()) {
        return;
    }

    if (state->isOnMainThread()) {
        v8::Isolate* const isolate = state->mIsolate;
        if (isolate == nullptr) {
            return;
        }
        const v8::Isolate::Scope isolateScope(isolate);
        const v8::HandleScope    handleScope(isolate);
        const auto               context = state->mContext.Get(isolate);
        const v8::Context::Scope contextScope(context);

        if (!mFn.valid() || !mFn.belongsTo(isolate)) {
            return;
        }
        const auto fnVal = mFn.local(isolate);
        if (fnVal.IsEmpty() || !fnVal->IsFunction()) {
            return;
        }
        const auto fn = fnVal.As<v8::Function>();

        const bool isJsFast = (inv.jsIsolate() == isolate && inv.jsFastArgs() != nullptr);

        std::vector<v8::Local<v8::Value>> argv;
        if (isJsFast) {
            const auto* rawArgs = static_cast<const v8::Local<v8::Value>*>(inv.jsFastArgs());
            const auto  count   = inv.jsFastArgCount();
            argv.reserve(count + 1);
            for (std::size_t i = 0; i < count; ++i) {
                argv.push_back(rawArgs[i]);
            }
        } else {
            const auto bridgeSpan = inv.bridgeArgs();
            if (!bridgeSpan) {
                JsRuntimeState::logger().error("Event listener (owner '{}') on '{}': {}",
                                               ownerPlugin(),
                                               inv.topic(),
                                               bridgeSpan.error().message);
                return;
            }
            argv.reserve(bridgeSpan->size() + 1);
            for (std::size_t i = 0; i < bridgeSpan->size(); ++i) {
                auto jsArg = BridgeValueToV8(isolate, context, (*bridgeSpan)[i]);
                if (!jsArg) {
                    JsRuntimeState::logger().error("Event listener (owner '{}') on '{}': arg[{}]: {}",
                                                   ownerPlugin(),
                                                   inv.topic(),
                                                   i,
                                                   jsArg.error().message);
                    return;
                }
                argv.push_back(*jsArg);
            }
        }

        const std::size_t payloadCount = argv.size();
        if (payloadCount > 0) {
            DecorateJsEvent(isolate, context, inv.topic(), argv[0]);
        }
        const bool allowCancel = inv.isCancellable() && priority() != Event::EventPriority::Monitor;

        Bindings::JsEventControl ctrl(std::string(inv.topic()),
                                      std::string(inv.sourcePlugin()),
                                      Event::DeliveryMode::Sync,
                                      allowCancel,
                                      &inv);
        Alka::ConvertCtx         cx{isolate, context};
        argv.push_back(Alka::toJs(cx, &ctrl));
        const ScopedControlInvalidator ctrlGuard{.isolate = isolate, .ctrl = &ctrl};

        const Reflect::ScopedOwnerPlugin ownerGuard(ownerPlugin());
        const v8::TryCatch               tryCatch(isolate);
        (void) fn->Call(context, v8::Undefined(isolate), static_cast<int>(argv.size()), argv.data());
        if (tryCatch.HasCaught()) {
            JsRuntimeState::logger().error("Event listener (owner '{}') threw on '{}': {}",
                                           ownerPlugin(),
                                           inv.topic(),
                                           DescribeException(isolate, context, tryCatch));
        } else if (!isJsFast && inv.isMutablePayload() && priority() != Event::EventPriority::Monitor &&
                   payloadCount > 0) {
            std::vector<Reflect::BridgeValue> updated;
            updated.reserve(payloadCount);
            bool conversionOk = true;
            for (std::size_t i = 0; i < payloadCount; ++i) {
                auto back = BridgeValueFromV8(isolate, context, argv[i], inv.borrowLease().get());
                if (!back) {
                    JsRuntimeState::logger().error("Event listener (owner '{}') on '{}': mutated arg[{}]: {}",
                                                   ownerPlugin(),
                                                   inv.topic(),
                                                   i,
                                                   back.error().message);
                    conversionOk = false;
                    break;
                }
                updated.push_back(std::move(*back));
            }
            if (conversionOk) {
                if (const auto committed = inv.commitBridgeMutation(updated); !committed) {
                    JsRuntimeState::logger().error("Event listener (owner '{}') on '{}': {}",
                                                   ownerPlugin(),
                                                   inv.topic(),
                                                   committed.error().message);
                }
            }
        }

        if (isOnce()) {
            state->untrackJsSubscription(id());
        }
        return;
    }

    const auto bridgeSpan = inv.bridgeArgs();
    if (!bridgeSpan) {
        JsRuntimeState::logger().error(
                "Event listener (owner '{}') on '{}': {}", ownerPlugin(), inv.topic(), bridgeSpan.error().message);
        return;
    }
    for (const auto& elem: *bridgeSpan) {
        if (ContainsScopedBorrow(elem)) {
            JsRuntimeState::logger().error(
                    "Event listener (owner '{}') on '{}': cannot deliver borrowed object across threads",
                    ownerPlugin(),
                    inv.topic());
            return;
        }
    }

    std::vector capturedArgs(bridgeSpan->begin(), bridgeSpan->end());
    std::string topicStr(inv.topic());
    std::string sourceStr(inv.sourcePlugin());
    std::string ownerStr(ownerPlugin());
    auto* const stateCell = mStateCell;
    Alka::Value fnCopy    = mFn;
    const auto  subId     = id();
    const bool  once      = isOnce();
    auto        act       = activity();

    const bool posted = mDispatcher.post([stateCell,
                                          fnCopy       = std::move(fnCopy),
                                          capturedArgs = std::move(capturedArgs),
                                          topicStr     = std::move(topicStr),
                                          sourceStr    = std::move(sourceStr),
                                          ownerStr     = std::move(ownerStr),
                                          subId,
                                          once,
                                          act = std::move(act)]() mutable {
        auto* const liveState = stateCell != nullptr ? stateCell->state.load(std::memory_order_acquire) : nullptr;
        if (once && liveState != nullptr) {
            liveState->untrackJsSubscription(subId);
        }
        if (act) {
            Reflect::PluginActivity::Guard pin;
            pin = act->tryEnter();
            if (!pin) {
                return;
            }
        }
        if (liveState == nullptr || !liveState->isAttached() || liveState->mIsolate == nullptr) {
            return;
        }
        v8::Isolate* const       isolate = liveState->mIsolate;
        const v8::Isolate::Scope isolateScope(isolate);
        const v8::HandleScope    handleScope(isolate);
        const auto               context = liveState->mContext.Get(isolate);
        const v8::Context::Scope contextScope(context);

        if (!fnCopy.valid() || !fnCopy.belongsTo(isolate)) {
            return;
        }
        const auto fnVal = fnCopy.local(isolate);
        if (fnVal.IsEmpty() || !fnVal->IsFunction()) {
            return;
        }
        const auto fn = fnVal.As<v8::Function>();

        std::vector<v8::Local<v8::Value>> argv;
        argv.reserve(capturedArgs.size() + 1);
        for (std::size_t i = 0; i < capturedArgs.size(); ++i) {
            auto jsArg = BridgeValueToV8(isolate, context, capturedArgs[i]);
            if (!jsArg) {
                JsRuntimeState::logger().error("Event listener (owner '{}') on '{}': arg[{}]: {}",
                                               ownerStr,
                                               topicStr,
                                               i,
                                               jsArg.error().message);
                return;
            }
            argv.push_back(*jsArg);
        }

        if (!argv.empty()) {
            DecorateJsEvent(isolate, context, topicStr, argv[0]);
        }
        Bindings::JsEventControl ctrl(
                topicStr, sourceStr, Event::DeliveryMode::Async, /*canCancel=*/false, nullptr);
        Alka::ConvertCtx cx{isolate, context};
        argv.push_back(Alka::toJs(cx, &ctrl));
        const ScopedControlInvalidator ctrlGuard{isolate, &ctrl};

        const Reflect::ScopedOwnerPlugin ownerGuard(ownerStr);
        const v8::TryCatch               tryCatch(isolate);
        (void) fn->Call(context, v8::Undefined(isolate), static_cast<int>(argv.size()), argv.data());
        if (tryCatch.HasCaught()) {
            JsRuntimeState::logger().error("Event listener (owner '{}') threw on '{}': {}",
                                           ownerStr,
                                           topicStr,
                                           DescribeException(isolate, context, tryCatch));
        }
    });
    if (!posted && once) {
        if (auto* const liveState = stateCell != nullptr ? stateCell->state.load(std::memory_order_acquire) : nullptr;
            liveState != nullptr) {
            liveState->untrackJsSubscription(subId);
        }
    }
}

} // namespace CloverNT::Core::JsHost
