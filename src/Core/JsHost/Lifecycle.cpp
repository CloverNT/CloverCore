#include <CloverNT/API/Bridge.hpp>
#include <CloverNT/API/Command/CommandRegistry.hpp>
#include <CloverNT/API/Events/EventBus.hpp>
#include <CloverNT/API/HostEnv.hpp>
#include <CloverNT/API/Plugin/JsPlugin.hpp>
#include <CloverNT/API/Storage/PluginConfig.hpp>
#include <CloverNT/API/Storage/PluginStorage.hpp>
#include <CloverNT/API/Utils/String.hpp>
#include <CloverNT/Core/Bindings/Registry.hpp>
#include <CloverNT/Core/Bindings/StorageBinding.hpp>
#include <CloverNT/Core/JsHost/Binding.hpp>
#include <CloverNT/Core/JsHost/EsmLoader.hpp>
#include <CloverNT/Core/JsHost/HostPlatform.hpp>
#include <CloverNT/Core/JsHost/Lifecycle.hpp>
#include <CloverNT/Core/JsHost/ModuleResolver.hpp>
#include <CloverNT/Core/JsHost/ReflectBridge.hpp>
#include <CloverNT/Core/JsHost/Support.hpp>
#include <CloverNT/Core/Plugin/PluginOwner.hpp>
#include <CloverNT/Core/Subsystems/JsHookRuntime.hpp>
#include <CloverNT/Runtime/Kernel.hpp>

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <ranges>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace CloverNT::Core::JsHost {

using JsPluginRecord = JsRuntimeState::JsPluginRecord;
using Disposer       = JsRuntimeState::Disposer;
using PluginBinding  = JsRuntimeState::PluginBinding;

namespace {

    std::atomic gShuttingDown{false};

    [[nodiscard]] auto FunctionProp(const v8::Local<v8::Context> context,
                                    const v8::Local<v8::Object>  object,
                                    const char*                  key) -> v8::Local<v8::Function> {
        if (const auto value = GetProperty(context, object, key); !value.IsEmpty() && value->IsFunction()) {
            return value.As<v8::Function>();
        }
        return {};
    }

    [[nodiscard]] auto ResolvePluginExports(const v8::Local<v8::Context> context, const v8::Local<v8::Value> exports)
            -> v8::Local<v8::Value> {
        if (exports.IsEmpty() || exports->IsFunction() || !exports->IsObject()) {
            return exports;
        }
        const auto object = exports.As<v8::Object>();
        if (!FunctionProp(context, object, "onLoad").IsEmpty()) {
            return exports;
        }
        const auto fallback = GetProperty(context, object, "default");
        if (fallback.IsEmpty()) {
            return exports;
        }
        if (fallback->IsFunction()) {
            return fallback;
        }
        if (fallback->IsObject() && !FunctionProp(context, fallback.As<v8::Object>(), "onLoad").IsEmpty()) {
            return fallback;
        }
        return exports;
    }

    void LogPromiseRejectionCallback(const v8::FunctionCallbackInfo<v8::Value>& args) {
        v8::Isolate* const isolate = args.GetIsolate();
        const auto         context = isolate->GetCurrentContext();
        const std::string  label   = args.Data()->IsString() ? ToUtf8(isolate, args.Data()) : std::string{"plugin"};
        const std::string  reason  = args.Length() > 0 ? ExtractValueErrorMessage(isolate, context, args[0])
                                                       : std::string{"unhandled rejection"};
        JsRuntimeState::logger().error("{}: async lifecycle Promise rejected: {}", label, reason);
    }

    void OnAsyncDisposeResolvedCallback(const v8::FunctionCallbackInfo<v8::Value>& args) {
        GuardedCallback(args, [&] {
            if (args.Length() < 1 || !args[0]->IsFunction() || !args.Data()->IsExternal()) {
                return;
            }
            const auto* binding = static_cast<PluginBinding*>(args.Data().As<v8::External>()->Value());
            if (binding == nullptr) {
                return;
            }
            v8::Isolate* const isolate = args.GetIsolate();
            const auto         context = isolate->GetCurrentContext();
            const auto         fn      = args[0].As<v8::Function>();
            if (!binding->alive.load(std::memory_order_acquire)) {
                const v8::TryCatch tryCatch(isolate);
                (void) fn->Call(context, context->Global(), 0, nullptr);
                return;
            }
            if (auto* rec = binding->record.load(std::memory_order_acquire); rec != nullptr) {
                Disposer disposer;
                disposer.kind = Disposer::Kind::CallFn;
                disposer.fn.Reset(isolate, fn);
                rec->disposers.push_back(std::move(disposer));
            }
        });
    }

    void TrackAsyncLifecycleResult(JsRuntimeState&                       state,
                                   v8::Isolate*                          isolate,
                                   const v8::Local<v8::Context>          context,
                                   const std::string&                    name,
                                   const v8::Local<v8::Value>            result,
                                   const std::string_view                what,
                                   const std::shared_ptr<PluginBinding>& bindingForDispose = {}) {
        if (result.IsEmpty() || !result->IsPromise()) {
            return;
        }
        const v8::TryCatch tryCatch(isolate);
        const auto         promise = result.As<v8::Promise>();
        const auto         label   = V8Str(isolate, name + " (" + std::string{what} + ")");
        const auto         catchFn = MakeFn(context, &LogPromiseRejectionCallback, label);
        if (bindingForDispose) {
            const auto thenFn = MakeFn(
                    context, &OnAsyncDisposeResolvedCallback, state.trackManagedExternal(isolate, bindingForDispose));
            (void) promise->Then(context, thenFn, catchFn);
        } else {
            (void) promise->Catch(context, catchFn);
        }
    }

    struct HeadersChainState {
        JsRuntimeState::SelfCell*             stateCell{};
        v8::Global<v8::Object>                details;
        v8::Global<v8::Function>              finalCallback;
        v8::Global<v8::Object>                mergedResponse;
        std::vector<v8::Global<v8::Function>> listeners;
        std::size_t                           index{0};

        void reset() noexcept {
            details.Reset();
            finalCallback.Reset();
            mergedResponse.Reset();
            for (auto& fn: listeners) {
                fn.Reset();
            }
            listeners.clear();
        }
    };

    void AdvanceHeadersChain(JsRuntimeState&                           state,
                             v8::Isolate*                              isolate,
                             v8::Local<v8::Context>                    context,
                             const std::shared_ptr<HeadersChainState>& chain);

    struct HeadersStepData {
        std::shared_ptr<HeadersChainState> chain;
        bool                               settled{false};
    };

    void OnHeadersStepCallback(const v8::FunctionCallbackInfo<v8::Value>& args) {
        GuardedCallback(args, [&] {
            auto* step = DataOf<HeadersStepData>(args);
            if (step == nullptr || step->settled) {
                return;
            }
            step->settled    = true;
            const auto chain = std::move(step->chain);
            if (!chain) {
                return;
            }
            auto* state =
                    chain->stateCell != nullptr ? chain->stateCell->state.load(std::memory_order_acquire) : nullptr;
            if (state == nullptr) {
                return;
            }

            v8::Isolate* isolate = args.GetIsolate();
            const auto   context = isolate->GetCurrentContext();

            if (args.Length() > 0 && args[0]->IsObject()) {
                const auto resp    = args[0].As<v8::Object>();
                const auto merged  = chain->mergedResponse.Get(isolate);
                const auto details = chain->details.Get(isolate);

                if (const auto cancelVal = GetProperty(context, resp, "cancel");
                    !cancelVal.IsEmpty() && cancelVal->BooleanValue(isolate)) {
                    SetProperty(context, merged, "cancel", v8::Boolean::New(isolate, true));
                    const auto finalCb = chain->finalCallback.IsEmpty() ? v8::Local<v8::Function>{}
                                                                        : chain->finalCallback.Get(isolate);
                    chain->reset();
                    if (!finalCb.IsEmpty()) {
                        v8::Local<v8::Value> cbArgs[] = {merged};
                        (void) finalCb->Call(context, v8::Undefined(isolate), 1, cbArgs);
                    }
                    return;
                }
                if (const auto headersVal = GetProperty(context, resp, "responseHeaders");
                    !headersVal.IsEmpty() && headersVal->IsObject()) {
                    SetProperty(context, merged, "responseHeaders", headersVal);
                    SetProperty(context, details, "responseHeaders", headersVal);
                }
                if (const auto statusVal = GetProperty(context, resp, "statusLine");
                    !statusVal.IsEmpty() && statusVal->IsString()) {
                    SetProperty(context, merged, "statusLine", statusVal);
                }
            }

            AdvanceHeadersChain(*state, isolate, context, chain);
        });
    }

    void AdvanceHeadersChain(JsRuntimeState&                           state,
                             v8::Isolate*                              isolate,
                             const v8::Local<v8::Context>              context,
                             const std::shared_ptr<HeadersChainState>& chain) {
        if (chain->index >= chain->listeners.size()) {
            const auto finalCb =
                    chain->finalCallback.IsEmpty() ? v8::Local<v8::Function>{} : chain->finalCallback.Get(isolate);
            const auto merged =
                    chain->mergedResponse.IsEmpty() ? v8::Local<v8::Object>{} : chain->mergedResponse.Get(isolate);
            chain->reset();
            if (!finalCb.IsEmpty() && !merged.IsEmpty()) {
                v8::Local<v8::Value> cbArgs[] = {merged};
                (void) finalCb->Call(context, v8::Undefined(isolate), 1, cbArgs);
            }
            return;
        }

        const auto listener = chain->listeners[chain->index++].Get(isolate);
        const auto step     = std::make_shared<HeadersStepData>(HeadersStepData{.chain = chain, .settled = false});
        const auto stepExt  = state.trackManagedExternal(isolate, step);
        const auto stepFn   = MakeFn(context, &OnHeadersStepCallback, stepExt);

        v8::Local<v8::Value> callArgs[] = {chain->details.Get(isolate), stepFn};
        const v8::TryCatch   tryCatch(isolate);
        if (listener->Call(context, v8::Undefined(isolate), 2, callArgs).IsEmpty()) {
            JsRuntimeState::logger().error("onHeadersReceived listener threw: {}",
                                           DescribeException(isolate, context, tryCatch));
            if (!step->settled) {
                step->settled = true;
                step->chain.reset();
                AdvanceHeadersChain(state, isolate, context, chain);
            }
        }
    }

    void OnHeadersReceivedMuxDispatch(const v8::FunctionCallbackInfo<v8::Value>& args) {
        GuardedCallback(args, [&] {
            v8::Isolate* isolate = args.GetIsolate();
            const auto   context = isolate->GetCurrentContext();
            if (!args.Data()->IsArray() || args.Length() < 2 || !args[0]->IsObject() || !args[1]->IsFunction()) {
                return;
            }
            const auto           muxData = args.Data().As<v8::Array>();
            v8::Local<v8::Value> cellVal;
            v8::Local<v8::Value> webReqVal;
            if (!muxData->Get(context, 0).ToLocal(&cellVal) || !muxData->Get(context, 1).ToLocal(&webReqVal) ||
                !cellVal->IsExternal() || !webReqVal->IsObject()) {
                return;
            }
            auto*      cell    = static_cast<JsRuntimeState::SelfCell*>(cellVal.As<v8::External>()->Value());
            auto*      state   = cell != nullptr ? cell->state.load(std::memory_order_acquire) : nullptr;
            const auto finalCb = args[1].As<v8::Function>();

            if (state == nullptr) {
                const auto fallback = v8::Object::New(isolate);
                SetProperty(context, fallback, "cancel", v8::Boolean::New(isolate, false));
                v8::Local<v8::Value> cbArgs[] = {fallback};
                (void) finalCb->Call(context, v8::Undefined(isolate), 1, cbArgs);
                return;
            }

            const auto webRequest = webReqVal.As<v8::Object>();
            const auto chain      = std::make_shared<HeadersChainState>();
            chain->stateCell      = cell;
            chain->details.Reset(isolate, args[0].As<v8::Object>());
            chain->finalCallback.Reset(isolate, finalCb);

            const auto merged = v8::Object::New(isolate);
            SetProperty(context, merged, "cancel", v8::Boolean::New(isolate, false));
            chain->mergedResponse.Reset(isolate, merged);

            for (const auto& mux: state->mHeadersMuxes) {
                if (mux && !mux->webRequest.IsEmpty() && mux->webRequest.Get(isolate)->StrictEquals(webRequest)) {
                    chain->listeners.reserve(mux->entries.size());
                    for (const auto& [id, listener]: mux->entries) {
                        if (!listener.IsEmpty()) {
                            chain->listeners.emplace_back(isolate, listener.Get(isolate));
                        }
                    }
                    break;
                }
            }

            AdvanceHeadersChain(*state, isolate, context, chain);
        });
    }

    void OnTimeoutFired(const v8::FunctionCallbackInfo<v8::Value>& args) {
        GuardedCallback(args, [&] {
            v8::Isolate* isolate = args.GetIsolate();
            const auto   context = isolate->GetCurrentContext();
            if (!args.Data()->IsArray()) {
                return;
            }
            const auto           wrapData = args.Data().As<v8::Array>();
            v8::Local<v8::Value> bindVal;
            v8::Local<v8::Value> tokenVal;
            v8::Local<v8::Value> fnVal;
            if (!wrapData->Get(context, 0).ToLocal(&bindVal) || !wrapData->Get(context, 1).ToLocal(&tokenVal) ||
                !wrapData->Get(context, 2).ToLocal(&fnVal) || !fnVal->IsFunction()) {
                return;
            }
            if (bindVal->IsExternal() && tokenVal->IsBigInt()) {
                const auto*         binding = static_cast<PluginBinding*>(bindVal.As<v8::External>()->Value());
                bool                lossless{};
                const std::uint64_t token = tokenVal.As<v8::BigInt>()->Uint64Value(&lossless);
                if (binding != nullptr && binding->alive.load(std::memory_order_acquire)) {
                    if (auto* rec = binding->record.load(std::memory_order_acquire); rec != nullptr) {
                        std::erase_if(rec->disposers, [token](const Disposer& d) {
                            return d.kind == Disposer::Kind::ClearTimer && !d.interval && d.timerToken == token;
                        });
                    }
                }
            }

            std::vector<v8::Local<v8::Value>> callArgs;
            callArgs.reserve(static_cast<std::size_t>(args.Length()));
            for (int i = 0; i < args.Length(); ++i) {
                callArgs.push_back(args[i]);
            }
            (void) fnVal.As<v8::Function>()->Call(context,
                                                  args.This(),
                                                  static_cast<int>(callArgs.size()),
                                                  callArgs.empty() ? nullptr : callArgs.data());
        });
    }

    void ExecuteDisposer(JsRuntimeState&              state,
                         const v8::Local<v8::Context> context,
                         v8::Isolate*                 isolate,
                         const Disposer&              d) {
        switch (d.kind) {
        case Disposer::Kind::RemoveListener:
            if (!d.target.IsEmpty() && !d.listener.IsEmpty()) {
                InvokeMethod(context,
                             d.target.Get(isolate),
                             "removeListener",
                             {V8Str(isolate, d.key), d.listener.Get(isolate)});
            }
            break;
        case Disposer::Kind::RemoveHandler:
            if (!d.target.IsEmpty()) {
                InvokeMethod(context, d.target.Get(isolate), "removeHandler", {V8Str(isolate, d.key)});
            }
            break;
        case Disposer::Kind::RemoveHeadersReceived:
            if (!d.target.IsEmpty()) {
                const auto webReq  = d.target.Get(isolate);
                const auto entryId = d.headersHandlerId;
                for (auto it = state.mHeadersMuxes.begin(); it != state.mHeadersMuxes.end(); ++it) {
                    if (const auto& mux = *it;
                        mux && !mux->webRequest.IsEmpty() && mux->webRequest.Get(isolate)->StrictEquals(webReq)) {
                        std::erase_if(mux->entries, [entryId](const auto& e) { return e.id == entryId; });
                        if (mux->entries.empty()) {
                            InvokeMethod(context, webReq, "onHeadersReceived", {v8::Null(isolate)});
                            state.mHeadersMuxes.erase(it);
                        }
                        break;
                    }
                }
            }
            break;
        case Disposer::Kind::ClearTimer:
            if (!d.timerId.IsEmpty()) {
                InvokeMethod(context,
                             context->Global(),
                             d.interval ? "clearInterval" : "clearTimeout",
                             {d.timerId.Get(isolate)});
            }
            break;
        case Disposer::Kind::CallFn:
            if (!d.fn.IsEmpty()) {
                (void) d.fn.Get(isolate)->Call(context, context->Global(), 0, nullptr);
            }
            break;
        case Disposer::Kind::NativeAction:
            if (d.nativeAction) {
                d.nativeAction();
            }
            break;
        }
    }

    void OnEarlyDispose(const v8::FunctionCallbackInfo<v8::Value>& args) {
        GuardedCallback(args, [&] {
            v8::Isolate* isolate = args.GetIsolate();
            const auto   context = isolate->GetCurrentContext();
            if (!args.Data()->IsArray()) {
                return;
            }
            const auto           wrapData = args.Data().As<v8::Array>();
            v8::Local<v8::Value> bindVal;
            v8::Local<v8::Value> idVal;
            v8::Local<v8::Value> runVal;
            if (!wrapData->Get(context, 0).ToLocal(&bindVal) || !wrapData->Get(context, 1).ToLocal(&idVal) ||
                !wrapData->Get(context, 2).ToLocal(&runVal) || !bindVal->IsExternal() || !idVal->IsBigInt()) {
                return;
            }
            const auto* binding = static_cast<PluginBinding*>(bindVal.As<v8::External>()->Value());
            if (binding == nullptr || !binding->alive.load(std::memory_order_acquire)) {
                return;
            }
            auto* state = binding->state.load(std::memory_order_acquire);
            auto* rec   = binding->record.load(std::memory_order_acquire);
            if (state == nullptr || rec == nullptr) {
                return;
            }
            bool                lossless{};
            const std::uint64_t targetId  = idVal.As<v8::BigInt>()->Uint64Value(&lossless);
            const bool          runAction = runVal->BooleanValue(isolate);
            const auto          it =
                    std::ranges::find_if(rec->disposers, [targetId](const Disposer& d) { return d.id == targetId; });
            if (it == rec->disposers.end()) {
                return;
            }
            const Disposer removed = std::move(*it);
            rec->disposers.erase(it);
            if (runAction && !gShuttingDown.load(std::memory_order_acquire)) {
                const v8::TryCatch tryCatch(isolate);
                ExecuteDisposer(*state, context, isolate, removed);
            }
        });
    }

    [[nodiscard]] auto MakeDisposerCleanup(PluginBinding*               binding,
                                           const v8::Local<v8::Context> context,
                                           const std::uint64_t          disposerId,
                                           const bool                   runAction) -> v8::Local<v8::Function> {
        if (disposerId == 0 || binding == nullptr) {
            return MakeNoopCleanupFn(context);
        }
        auto* state = binding->state.load(std::memory_order_acquire);
        auto* rec   = binding->record.load(std::memory_order_acquire);
        if (state == nullptr || rec == nullptr || !rec->binding) {
            return MakeNoopCleanupFn(context);
        }
        v8::Isolate* isolate  = v8::Isolate::GetCurrent();
        const auto   wrapData = v8::Array::New(isolate, 3);
        (void) wrapData->Set(context, 0, state->trackManagedExternal(isolate, rec->binding));
        (void) wrapData->Set(context, 1, v8::BigInt::NewFromUnsigned(isolate, disposerId));
        (void) wrapData->Set(context, 2, v8::Boolean::New(isolate, runAction));
        return MakeFn(context, &OnEarlyDispose, wrapData);
    }

    struct AsyncContinuationFields {
        JsRuntimeState* state{};
        std::string     key;
        std::uint64_t   token{};
    };

    [[nodiscard]] auto UnpackAsyncContinuation(const v8::FunctionCallbackInfo<v8::Value>& args,
                                               v8::Isolate*                               isolate,
                                               const v8::Local<v8::Context>               context)
            -> std::optional<AsyncContinuationFields> {
        if (!args.Data()->IsArray()) {
            return std::nullopt;
        }
        const auto           arr = args.Data().As<v8::Array>();
        v8::Local<v8::Value> cellVal;
        v8::Local<v8::Value> keyVal;
        v8::Local<v8::Value> tokenVal;
        if (!arr->Get(context, 0).ToLocal(&cellVal) || !arr->Get(context, 1).ToLocal(&keyVal) ||
            !arr->Get(context, 2).ToLocal(&tokenVal) || !cellVal->IsExternal() || !keyVal->IsString() ||
            !tokenVal->IsBigInt()) {
            return std::nullopt;
        }
        const auto* cell  = static_cast<JsRuntimeState::SelfCell*>(cellVal.As<v8::External>()->Value());
        auto*       state = cell != nullptr ? cell->state.load(std::memory_order_acquire) : nullptr;
        if (state == nullptr || state->mIsolate == nullptr || state->mDetaching) {
            return std::nullopt;
        }
        bool                lossless{};
        const std::uint64_t token = tokenVal.As<v8::BigInt>()->Uint64Value(&lossless);
        return AsyncContinuationFields{
                .state = state,
                .key   = ToUtf8(isolate, keyVal),
                .token = token,
        };
    }

} // namespace

void CloverContext::setShuttingDown(const bool value) {
    gShuttingDown.store(value, std::memory_order_release);
}

bool CloverContext::isShuttingDown() noexcept {
    return gShuttingDown.load(std::memory_order_acquire);
}

void CloverContext::invalidateBindings(JsRuntimeState& state, const JsPluginRecord* record) {
    {
        std::lock_guard lock(state.mMutex);
        std::erase_if(state.mBindings, [record](const std::weak_ptr<PluginBinding>& wp) {
            const auto binding = wp.lock();
            if (!binding) {
                return true;
            }
            if (binding->record.load(std::memory_order_acquire) == record) {
                binding->alive.store(false, std::memory_order_release);
                binding->record.store(nullptr, std::memory_order_release);
                binding->state.store(nullptr, std::memory_order_release);
                return true;
            }
            return !binding->alive.load(std::memory_order_acquire);
        });
    }
    if (record != nullptr) {
        const auto& ownerKey = record->key.empty() ? record->name : record->key;
        (void) Command::CommandRegistry::clearPlugin(ownerKey);
        (void) Event::EventBus::clearPlugin(ownerKey);
        (void) Bridge::Bridge::clearPlugin(ownerKey);
    }
}

auto CloverContext::liveBinding(const v8::FunctionCallbackInfo<v8::Value>& args) -> JsRuntimeState::PluginBinding* {
    auto* binding = DataOf<PluginBinding>(args);
    if (binding == nullptr || !binding->alive.load(std::memory_order_acquire) ||
        binding->record.load(std::memory_order_acquire) == nullptr ||
        binding->state.load(std::memory_order_acquire) == nullptr) {
        return nullptr;
    }
    return binding;
}

auto CloverContext::pushListenerDisposer(const PluginBinding*          binding,
                                         v8::Isolate*                  isolate,
                                         const v8::Local<v8::Object>   target,
                                         const std::string&            key,
                                         const v8::Local<v8::Function> listener) -> std::uint64_t {
    auto* state = binding->state.load(std::memory_order_acquire);
    auto* rec   = binding->record.load(std::memory_order_acquire);
    if (state == nullptr || rec == nullptr) {
        return 0;
    }
    const std::uint64_t id = state->mNextDisposerId++;
    Disposer            disposer;
    disposer.id   = id;
    disposer.kind = Disposer::Kind::RemoveListener;
    disposer.target.Reset(isolate, target);
    disposer.key = key;
    disposer.listener.Reset(isolate, listener);
    rec->disposers.push_back(std::move(disposer));
    return id;
}

void CloverContext::appOn(const v8::FunctionCallbackInfo<v8::Value>& args) {
    GuardedCallback(args, [&] {
        v8::Isolate* isolate = args.GetIsolate();
        const auto   context = isolate->GetCurrentContext();
        auto*        binding = liveBinding(args);
        if (binding == nullptr) {
            args.GetReturnValue().Set(MakeNoopCleanupFn(context));
            return;
        }
        const auto* state = binding->state.load(std::memory_order_acquire);
        if (state == nullptr || args.Length() < 2 || !args[1]->IsFunction() || state->mApp.IsEmpty()) {
            args.GetReturnValue().Set(MakeNoopCleanupFn(context));
            return;
        }
        const auto app = state->mApp.Get(isolate);
        InvokeMethod(context, app, "on", {args[0], args[1]});
        const auto id =
                pushListenerDisposer(binding, isolate, app, ToUtf8(isolate, args[0]), args[1].As<v8::Function>());
        args.GetReturnValue().Set(MakeDisposerCleanup(binding, context, id, /*runAction=*/true));
    });
}

void CloverContext::ipcOn(const v8::FunctionCallbackInfo<v8::Value>& args) {
    GuardedCallback(args, [&] {
        v8::Isolate* isolate = args.GetIsolate();
        const auto   context = isolate->GetCurrentContext();
        auto*        binding = liveBinding(args);
        if (binding == nullptr) {
            args.GetReturnValue().Set(MakeNoopCleanupFn(context));
            return;
        }
        const auto* state = binding->state.load(std::memory_order_acquire);
        if (state == nullptr || args.Length() < 2 || !args[1]->IsFunction() || state->mIpcMain.IsEmpty()) {
            args.GetReturnValue().Set(MakeNoopCleanupFn(context));
            return;
        }
        const auto ipc = state->mIpcMain.Get(isolate);
        InvokeMethod(context, ipc, "on", {args[0], args[1]});
        const auto id =
                pushListenerDisposer(binding, isolate, ipc, ToUtf8(isolate, args[0]), args[1].As<v8::Function>());
        args.GetReturnValue().Set(MakeDisposerCleanup(binding, context, id, /*runAction=*/true));
    });
}

void CloverContext::ipcHandle(const v8::FunctionCallbackInfo<v8::Value>& args) {
    GuardedCallback(args, [&] {
        v8::Isolate* isolate = args.GetIsolate();
        const auto   context = isolate->GetCurrentContext();
        auto*        binding = liveBinding(args);
        if (binding == nullptr) {
            args.GetReturnValue().Set(MakeNoopCleanupFn(context));
            return;
        }
        auto* state = binding->state.load(std::memory_order_acquire);
        auto* rec   = binding->record.load(std::memory_order_acquire);
        if (state == nullptr || rec == nullptr || args.Length() < 2 || !args[1]->IsFunction() ||
            state->mIpcMain.IsEmpty()) {
            args.GetReturnValue().Set(MakeNoopCleanupFn(context));
            return;
        }
        const auto ipc = state->mIpcMain.Get(isolate);
        InvokeMethod(context, ipc, "handle", {args[0], args[1]});
        const std::uint64_t id = state->mNextDisposerId++;
        Disposer            disposer;
        disposer.id   = id;
        disposer.kind = Disposer::Kind::RemoveHandler;
        disposer.target.Reset(isolate, ipc);
        disposer.key = ToUtf8(isolate, args[0]);
        rec->disposers.push_back(std::move(disposer));
        args.GetReturnValue().Set(MakeDisposerCleanup(binding, context, id, /*runAction=*/true));
    });
}

void CloverContext::onHeadersReceived(const v8::FunctionCallbackInfo<v8::Value>& args) {
    GuardedCallback(args, [&] {
        v8::Isolate* isolate = args.GetIsolate();
        const auto   context = isolate->GetCurrentContext();
        auto*        binding = liveBinding(args);
        if (binding == nullptr || args.Length() < 2 || !args[0]->IsObject() || !args[1]->IsFunction()) {
            args.GetReturnValue().Set(MakeNoopCleanupFn(context));
            return;
        }
        auto* state = binding->state.load(std::memory_order_acquire);
        auto* rec   = binding->record.load(std::memory_order_acquire);
        if (state == nullptr || rec == nullptr) {
            args.GetReturnValue().Set(MakeNoopCleanupFn(context));
            return;
        }
        const auto                 session   = args[0].As<v8::Object>();
        const v8::Local<v8::Value> webReqVal = GetProperty(context, session, "webRequest");
        if (webReqVal.IsEmpty() || !webReqVal->IsObject()) {
            args.GetReturnValue().Set(MakeNoopCleanupFn(context));
            return;
        }
        const auto webRequest = webReqVal.As<v8::Object>();

        JsRuntimeState::WebRequestHeadersMux* targetMux = nullptr;
        for (const auto& existing: state->mHeadersMuxes) {
            if (existing && !existing->webRequest.IsEmpty() &&
                existing->webRequest.Get(isolate)->StrictEquals(webRequest)) {
                targetMux = existing.get();
                break;
            }
        }
        if (targetMux == nullptr) {
            auto mux       = std::make_unique<JsRuntimeState::WebRequestHeadersMux>();
            mux->stateCell = state->selfCell();
            mux->webRequest.Reset(isolate, webRequest);
            targetMux = mux.get();
            state->mHeadersMuxes.push_back(std::move(mux));

            const auto muxData = v8::Array::New(isolate, 2);
            (void) muxData->Set(context, 0, v8::External::New(isolate, state->selfCell()));
            (void) muxData->Set(context, 1, webRequest);
            const auto muxFn = MakeFn(context, &OnHeadersReceivedMuxDispatch, muxData);
            InvokeMethod(context, webRequest, "onHeadersReceived", {muxFn});
        }

        const std::uint64_t handlerId = state->mNextHeadersHandlerId++;
        auto& [id, listener]          = targetMux->entries.emplace_back();
        id                            = handlerId;
        listener.Reset(isolate, args[1].As<v8::Function>());

        const std::uint64_t disposerId = state->mNextDisposerId++;
        Disposer            disposer;
        disposer.id               = disposerId;
        disposer.kind             = Disposer::Kind::RemoveHeadersReceived;
        disposer.headersHandlerId = handlerId;
        disposer.target.Reset(isolate, webRequest);
        rec->disposers.push_back(std::move(disposer));
        args.GetReturnValue().Set(MakeDisposerCleanup(binding, context, disposerId, /*runAction=*/true));
    });
}

void CloverContext::setTimer(const v8::FunctionCallbackInfo<v8::Value>& args, const bool interval) {
    GuardedCallback(args, [&] {
        auto* binding = liveBinding(args);
        if (binding == nullptr) {
            return;
        }
        auto* state = binding->state.load(std::memory_order_acquire);
        auto* rec   = binding->record.load(std::memory_order_acquire);
        if (state == nullptr || rec == nullptr) {
            return;
        }
        v8::Isolate*               isolate = args.GetIsolate();
        const auto                 context = isolate->GetCurrentContext();
        const v8::Local<v8::Value> fnVal =
                GetProperty(context, context->Global(), interval ? "setInterval" : "setTimeout");
        if (fnVal.IsEmpty() || !fnVal->IsFunction()) {
            return;
        }
        std::erase_if(rec->disposers, [&](const Disposer& d) {
            if (d.kind != Disposer::Kind::ClearTimer) {
                return false;
            }
            if (d.timerId.IsEmpty()) {
                return true;
            }
            const auto val = d.timerId.Get(isolate);
            if (!val->IsObject()) {
                return false;
            }
            const auto destroyed = GetProperty(context, val.As<v8::Object>(), "_destroyed");
            return !destroyed.IsEmpty() && destroyed->IsTrue();
        });

        const std::uint64_t               token = state->mNextTimerToken++;
        std::vector<v8::Local<v8::Value>> argv;
        argv.reserve(static_cast<std::size_t>(args.Length()));
        for (int i = 0; i < args.Length(); ++i) {
            if (i == 0 && !interval && args[0]->IsFunction()) {
                const auto wrapData = v8::Array::New(isolate, 3);
                (void) wrapData->Set(context, 0, state->trackManagedExternal(isolate, rec->binding));
                (void) wrapData->Set(context, 1, v8::BigInt::NewFromUnsigned(isolate, token));
                (void) wrapData->Set(context, 2, args[0]);
                argv.emplace_back(MakeFn(context, &OnTimeoutFired, wrapData));
            } else {
                argv.push_back(args[i]);
            }
        }
        v8::Local<v8::Value> idValue;
        if (!fnVal.As<v8::Function>()
                     ->Call(context,
                            context->Global(),
                            static_cast<int>(argv.size()),
                            argv.empty() ? nullptr : argv.data())
                     .ToLocal(&idValue)) {
            return;
        }
        Disposer disposer;
        disposer.kind       = Disposer::Kind::ClearTimer;
        disposer.interval   = interval;
        disposer.timerToken = token;
        disposer.timerId.Reset(isolate, idValue);
        rec->disposers.push_back(std::move(disposer));
        args.GetReturnValue().Set(idValue);
    });
}

void CloverContext::setTimeout(const v8::FunctionCallbackInfo<v8::Value>& args) {
    setTimer(args, false);
}

void CloverContext::setInterval(const v8::FunctionCallbackInfo<v8::Value>& args) {
    setTimer(args, true);
}

void CloverContext::config(const v8::FunctionCallbackInfo<v8::Value>& args) {
    GuardedCallback(args, [&] {
        const auto* binding = liveBinding(args);
        if (binding == nullptr) {
            return;
        }
        auto*       state = binding->state.load(std::memory_order_acquire);
        const auto* rec   = binding->record.load(std::memory_order_acquire);
        if (state == nullptr || rec == nullptr) {
            return;
        }
        v8::Isolate* const                  isolate = args.GetIsolate();
        const auto                          context = isolate->GetCurrentContext();
        std::optional<Reflect::BridgeValue> defaults;
        if (args.Length() >= 1 && args[0]->IsObject() && !args[0]->IsArray()) {
            if (auto bv = BridgeValueFromV8WithSchema(
                        isolate, context, args[0], nullptr, nullptr, /*snapshotPlainObjects=*/true);
                bv) {
                defaults = std::move(*bv);
            }
        }
        args.GetReturnValue().Set(Bindings::MintConfig(context, *state, rec->name, defaults));
    });
}

void CloverContext::openStorage(const v8::FunctionCallbackInfo<v8::Value>& args) {
    GuardedCallback(args, [&] {
        const auto* binding = liveBinding(args);
        if (binding == nullptr) {
            return;
        }
        auto* state = binding->state.load(std::memory_order_acquire);
        auto* rec   = binding->record.load(std::memory_order_acquire);
        if (state == nullptr || rec == nullptr) {
            return;
        }
        v8::Isolate* const                isolate = args.GetIsolate();
        const auto                        context = isolate->GetCurrentContext();
        CloverNT::Storage::StorageOptions options{};
        if (args.Length() >= 1 && args[0]->IsObject()) {
            Alka::ConvertCtx cx{isolate, context};
            const auto       parsed = Alka::fromJs<Bindings::StorageOpenOptionsDto>(cx, args[0]);
            if (!parsed) {
                isolate->ThrowException(v8::Exception::TypeError(V8Str(isolate, parsed.error().mMessage)));
                return;
            }
            if (parsed->backend.has_value()) {
                options.backend = static_cast<CloverNT::Storage::StorageBackend>(*parsed->backend);
            }
            if (parsed->path.has_value() && !parsed->path->empty()) {
                options.filePath = Utils::Utf8ToPath(*parsed->path);
            }
            if (parsed->autoMigrate.has_value()) {
                options.autoMigrate = *parsed->autoMigrate;
            }
        }
        const auto jsStore = Bindings::MintStorage(context, *state, rec->name, options);
        if (!options.filePath.empty() && !jsStore.IsEmpty() && jsStore->IsObject()) {
            Alka::ConvertCtx cx{isolate, context};
            if (auto storeApi = Alka::fromJs<Bindings::PluginStorageApi*>(cx, jsStore);
                storeApi && *storeApi != nullptr) {
                auto     weakStore = std::weak_ptr((*storeApi)->underlying());
                Disposer disposer;
                disposer.id           = state->mNextDisposerId++;
                disposer.kind         = Disposer::Kind::NativeAction;
                disposer.nativeAction = [weakStore] {
                    if (const auto locked = weakStore.lock()) {
                        (void) locked->close();
                    }
                };
                rec->disposers.push_back(std::move(disposer));
            }
        }
        args.GetReturnValue().Set(jsStore);
    });
}

void CloverContext::sqlite(const v8::FunctionCallbackInfo<v8::Value>& args) {
    GuardedCallback(args, [&] {
        const auto* binding = liveBinding(args);
        if (binding == nullptr) {
            return;
        }
        auto* state = binding->state.load(std::memory_order_acquire);
        auto* rec   = binding->record.load(std::memory_order_acquire);
        if (state == nullptr || rec == nullptr) {
            return;
        }
        v8::Isolate* const isolate = args.GetIsolate();
        const auto         context = isolate->GetCurrentContext();
        std::string        filename;
        bool               readOnly = false;
        if (args.Length() >= 1 && args[0]->IsString()) {
            filename = ToUtf8(isolate, args[0]);
        }
        if (args.Length() >= 2 && args[1]->IsBoolean()) {
            readOnly = args[1]->BooleanValue(isolate);
        } else if (args.Length() >= 2 && args[1]->IsObject()) {
            if (const auto roVal = GetProperty(context, args[1].As<v8::Object>(), "readOnly");
                !roVal.IsEmpty() && roVal->IsBoolean()) {
                readOnly = roVal->BooleanValue(isolate);
            }
        }
        const auto jsDb = Bindings::MintSqlite(context, *state, rec->name, filename, readOnly);
        if (!filename.empty() && !jsDb.IsEmpty() && jsDb->IsObject()) {
            Alka::ConvertCtx cx{isolate, context};
            if (auto dbApi = Alka::fromJs<Bindings::SqliteDatabaseApi*>(cx, jsDb); dbApi && *dbApi != nullptr) {
                auto     weakDb = std::weak_ptr((*dbApi)->database());
                Disposer disposer;
                disposer.id           = state->mNextDisposerId++;
                disposer.kind         = Disposer::Kind::NativeAction;
                disposer.nativeAction = [weakDb] {
                    if (const auto locked = weakDb.lock()) {
                        (void) locked->close();
                    }
                };
                rec->disposers.push_back(std::move(disposer));
            }
        }
        args.GetReturnValue().Set(jsDb);
    });
}

void CloverContext::onReady(const v8::FunctionCallbackInfo<v8::Value>& args) {
    GuardedCallback(args, [&] {
        const auto* binding = liveBinding(args);
        if (binding == nullptr || args.Length() < 1 || !args[0]->IsFunction()) {
            return;
        }
        auto*       state = binding->state.load(std::memory_order_acquire);
        const auto* rec   = binding->record.load(std::memory_order_acquire);
        if (state == nullptr || rec == nullptr) {
            return;
        }
        v8::Isolate* const isolate  = args.GetIsolate();
        const auto         context  = isolate->GetCurrentContext();
        const auto&        ownerKey = rec->key.empty() ? rec->name : rec->key;

        if (Host::GetPhase() == "ready") {
            if (const auto queueMicrotaskVal = GetProperty(context, context->Global(), "queueMicrotask");
                !queueMicrotaskVal.IsEmpty() && queueMicrotaskVal->IsFunction()) {
                v8::Local<v8::Value> cbArg = args[0];
                (void) queueMicrotaskVal.As<v8::Function>()->Call(context, context->Global(), 1, &cbArg);
                return;
            }
        }

        if (const auto eventsVal = Bindings::MintEvents(context, *state, ownerKey);
            !eventsVal.IsEmpty() && eventsVal->IsObject()) {
            InvokeMethod(context, eventsVal.As<v8::Object>(), "once", {V8Str(isolate, "clovernt:ready"), args[0]});
        }
    });
}

void CloverContext::onUnload(const v8::FunctionCallbackInfo<v8::Value>& args) {
    GuardedCallback(args, [&] {
        v8::Isolate* isolate = args.GetIsolate();
        const auto   context = isolate->GetCurrentContext();
        auto*        binding = liveBinding(args);
        if (binding == nullptr || args.Length() < 1 || !args[0]->IsFunction()) {
            args.GetReturnValue().Set(MakeNoopCleanupFn(context));
            return;
        }
        auto* state = binding->state.load(std::memory_order_acquire);
        auto* rec   = binding->record.load(std::memory_order_acquire);
        if (state == nullptr || rec == nullptr) {
            args.GetReturnValue().Set(MakeNoopCleanupFn(context));
            return;
        }
        const std::uint64_t id = state->mNextDisposerId++;
        Disposer            disposer;
        disposer.id   = id;
        disposer.kind = Disposer::Kind::CallFn;
        disposer.fn.Reset(isolate, args[0].As<v8::Function>());
        rec->disposers.push_back(std::move(disposer));
        args.GetReturnValue().Set(MakeDisposerCleanup(binding, context, id, /*runAction=*/false));
    });
}

void CloverContext::registerDisposer(const v8::FunctionCallbackInfo<v8::Value>& args) {
    GuardedCallback(args, [&] {
        const auto* binding = liveBinding(args);
        if (binding == nullptr || args.Length() < 1 || !args[0]->IsFunction()) {
            args.GetReturnValue().Set(false);
            return;
        }
        auto* state = binding->state.load(std::memory_order_acquire);
        auto* rec   = binding->record.load(std::memory_order_acquire);
        if (state == nullptr || rec == nullptr) {
            args.GetReturnValue().Set(false);
            return;
        }
        Disposer disposer;
        disposer.id   = state->mNextDisposerId++;
        disposer.kind = Disposer::Kind::CallFn;
        disposer.fn.Reset(args.GetIsolate(), args[0].As<v8::Function>());
        rec->disposers.push_back(std::move(disposer));
        args.GetReturnValue().Set(true);
    });
}

auto CloverContext::create(JsRuntimeState& state, const v8::Local<v8::Context> context, JsPluginRecord& record)
        -> v8::Local<v8::Object> {
    v8::Isolate* isolate = v8::Isolate::GetCurrent();
    const auto   ctxObj  = v8::Object::New(isolate);

    SetProperty(context, ctxObj, "name", V8Str(isolate, record.name));
    SetProperty(context, ctxObj, "version", V8Str(isolate, CLOVERNT_VERSION_FULL));
    SetProperty(context, ctxObj, "loaderVersion", V8Str(isolate, std::string{Runtime::Kernel::selfVersion()}));
    SetProperty(context, ctxObj, "qqVersion", V8Str(isolate, std::string{Runtime::Kernel::qqVersion()}));
    SetProperty(context, ctxObj, "coreDir", V8Str(isolate, state.mCoreDir.string()));
    SetProperty(context, ctxObj, "pluginsDir", V8Str(isolate, std::string{Runtime::Kernel::pluginsDir()}));
    SetProperty(context, ctxObj, "configDir", V8Str(isolate, Host::GetPluginConfigDirectory(record.name).string()));
    SetProperty(context, ctxObj, "dataDir", V8Str(isolate, Host::GetPluginDataDirectory(record.name).string()));
    SetProperty(context, ctxObj, "env", Bindings::MintHostEnv(context, state));
    (void) ctxObj->SetNativeDataProperty(
            context, V8Str(isolate, "plugins"), &PluginsGetter, nullptr, v8::External::New(isolate, state.selfCell()));
    SetProperty(context, ctxObj, "logger", LoggerBridge::create(state, context, record.name));
    if (!state.mElectron.IsEmpty()) {
        SetProperty(context, ctxObj, "electron", state.mElectron.Get(isolate));
    }

    const auto binding = state.allocatePluginBinding(&record);
    const auto bext    = state.trackManagedExternal(isolate, binding);

    const auto app = v8::Object::New(isolate);
    SetProperty(context, app, "on", MakeFn(context, &CloverContext::appOn, bext));
    SetProperty(context, ctxObj, "app", app);

    const auto ipcMain = v8::Object::New(isolate);
    SetProperty(context, ipcMain, "on", MakeFn(context, &CloverContext::ipcOn, bext));
    SetProperty(context, ipcMain, "handle", MakeFn(context, &CloverContext::ipcHandle, bext));
    SetProperty(context, ctxObj, "ipcMain", ipcMain);

    SetProperty(context, ctxObj, "onHeadersReceived", MakeFn(context, &CloverContext::onHeadersReceived, bext));
    SetProperty(context, ctxObj, "setTimeout", MakeFn(context, &CloverContext::setTimeout, bext));
    SetProperty(context, ctxObj, "setInterval", MakeFn(context, &CloverContext::setInterval, bext));
    SetProperty(context, ctxObj, "config", MakeFn(context, &CloverContext::config, bext));
    SetProperty(context, ctxObj, "openStorage", MakeFn(context, &CloverContext::openStorage, bext));
    SetProperty(context, ctxObj, "sqlite", MakeFn(context, &CloverContext::sqlite, bext));
    SetProperty(context, ctxObj, "onReady", MakeFn(context, &CloverContext::onReady, bext));
    SetProperty(context, ctxObj, "onUnload", MakeFn(context, &CloverContext::onUnload, bext));
    const auto& ownerKey = record.key.empty() ? record.name : record.key;
    SetProperty(context, ctxObj, "events", Bindings::MintEvents(context, state, ownerKey));
    SetProperty(context, ctxObj, "bridge", Bindings::MintBridge(context, state, ownerKey));
    SetProperty(context, ctxObj, "commands", Bindings::MintCommands(context, state, ownerKey));
    SetProperty(context, ctxObj, "jsHook", Bindings::MintJsHook(context, state, ownerKey));
    SetProperty(context, ctxObj, "packet", Bindings::MintPacket(context, state));
    SetProperty(context, ctxObj, "storage", Bindings::MintStorage(context, state, record.name));
    if (const auto cloverGlobal = GetProperty(context, context->Global(), "clovernt");
        !cloverGlobal.IsEmpty() && cloverGlobal->IsObject()) {
        if (const auto ntVal = GetProperty(context, cloverGlobal.As<v8::Object>(), "nt"); !ntVal.IsEmpty()) {
            SetProperty(context, ctxObj, "nt", ntVal);
        } else {
            SetProperty(context, ctxObj, "nt", Bindings::MintNtClient(context, state));
        }
    } else {
        SetProperty(context, ctxObj, "nt", Bindings::MintNtClient(context, state));
    }
    if (state.mHostPlatform) {
        state.mHostPlatform->attachContextExtensions(isolate, context, ctxObj);
    }

    v8::Local<v8::Function> decorator;
    {
        std::lock_guard lock(state.mMutex);
        if (!state.mContextDecoratorHook.IsEmpty()) {
            decorator = state.mContextDecoratorHook.Get(isolate);
        }
    }
    if (!decorator.IsEmpty()) {
        const v8::TryCatch   tryCatch(isolate);
        v8::Local<v8::Value> argv[3]{
                ctxObj,
                V8Str(isolate, ownerKey),
                MakeFn(context, &CloverContext::registerDisposer, bext),
        };
        (void) decorator->Call(context, context->Global(), 3, argv);
        if (tryCatch.HasCaught()) {
            JsRuntimeState::logger().error("CloverContext decorator threw for '{}': {}",
                                           ownerKey,
                                           DescribeException(isolate, context, tryCatch));
        }
    }
    return ctxObj;
}

void CloverContext::runDisposers(JsRuntimeState&              state,
                                 const v8::Local<v8::Context> context,
                                 JsPluginRecord&              record,
                                 std::vector<std::string>&    errors) {
    v8::Isolate* isolate      = v8::Isolate::GetCurrent();
    const bool   shuttingDown = gShuttingDown.load(std::memory_order_acquire);
    for (auto disposers = std::exchange(record.disposers, {}); auto& d: std::views::reverse(disposers)) {
        if (shuttingDown && d.kind != Disposer::Kind::CallFn && d.kind != Disposer::Kind::NativeAction) {
            continue;
        }
        const v8::TryCatch tryCatch(isolate);
        ExecuteDisposer(state, context, isolate, d);
        if (tryCatch.HasCaught()) {
            JsRuntimeState::logger().error(
                    "Plugin '{}' disposer threw: {}", record.name, DescribeException(isolate, context, tryCatch));
            errors.push_back(ExtractExceptionMessage(isolate, context, tryCatch));
        }
    }
}

void PluginLifecycle::purgeCache(JsRuntimeState&              state,
                                 const v8::Local<v8::Context> context,
                                 const JsPluginRecord&        record) {
    if (state.mModuleCache.IsEmpty()) {
        return;
    }
    v8::Isolate* isolate = v8::Isolate::GetCurrent();
    const auto   cache   = state.mModuleCache.Get(isolate);
    for (auto const& key: record.cacheKeys) {
        bool stillReferenced = false;
        {
            std::lock_guard lock(state.mMutex);
            for (const auto& otherRecord: state.mRecords | std::views::values) {
                if (otherRecord && std::ranges::find(otherRecord->cacheKeys, key) != otherRecord->cacheKeys.end()) {
                    stillReferenced = true;
                    break;
                }
            }
        }
        if (!stillReferenced) {
            (void) cache->Delete(context, V8Str(isolate, key));
        }
    }
    if (!record.directory.empty()) {
        bool dirSharedWithActiveUnit = false;
        {
            std::lock_guard lock(state.mMutex);
            for (const auto& otherRecord: state.mRecords | std::views::values) {
                if (otherRecord && otherRecord->directory == record.directory) {
                    dirSharedWithActiveUnit = true;
                    break;
                }
            }
        }
        if (!dirSharedWithActiveUnit) {
            for (const auto& key: ObjectOwnKeys(context, cache)) {
                if (const auto keyPath = ModuleResolver::fileUrlOrPathToPath(key);
                    !keyPath.empty() && Utils::System::IsPathInside(keyPath, record.directory)) {
                    (void) cache->Delete(context, V8Str(isolate, key));
                }
            }
        }
    }
}

auto PluginLifecycle::activateLoadedModule(JsRuntimeState&              state,
                                           const v8::Local<v8::Context> context,
                                           JsPluginRecord&              record,
                                           const v8::Local<v8::Value>   exports) -> Expected<void> {
    v8::Isolate* const isolate = state.mIsolate != nullptr ? state.mIsolate : v8::Isolate::GetCurrent();
    const std::string& key     = record.key;
    const v8::TryCatch tryCatch(isolate);
    const auto         ctxObj        = CloverContext::create(state, context, record);
    const auto&        latestBinding = record.binding;

    if (const auto entry = ResolvePluginExports(context, exports); entry->IsFunction()) {
        v8::Local<v8::Value> ctxArgs[] = {ctxObj};
        v8::Local<v8::Value> disposeVal;
        if (const bool called =
                    entry.As<v8::Function>()->Call(context, context->Global(), 1, ctxArgs).ToLocal(&disposeVal);
            !called) {
            if (tryCatch.HasCaught()) {
                JsRuntimeState::logger().error(
                        "Plugin '{}' entry threw: {}", key, DescribeException(isolate, context, tryCatch));
            }
            const std::string err =
                    tryCatch.HasCaught() ? ExtractExceptionMessage(isolate, context, tryCatch) : "plugin entry threw";
            CloverContext::invalidateBindings(state, &record);
            std::vector<std::string> disposeErrors;
            CloverContext::runDisposers(state, context, record, disposeErrors);
            return MakeJsError(err, CommonErrorCode::CallbackFailed);
        }
        if (disposeVal->IsFunction()) {
            Disposer disposer;
            disposer.kind = Disposer::Kind::CallFn;
            disposer.fn.Reset(isolate, disposeVal.As<v8::Function>());
            record.disposers.push_back(std::move(disposer));
        } else {
            TrackAsyncLifecycleResult(state, isolate, context, key, disposeVal, "plugin entry", latestBinding);
        }
        if (exports->IsObject()) {
            if (const auto namedUnload = FunctionProp(context, exports.As<v8::Object>(), "onUnload");
                !namedUnload.IsEmpty() && record.onUnload.IsEmpty()) {
                record.onUnload.Reset(isolate, namedUnload);
                record.onUnloadThis.Reset(isolate, exports);
            }
        }
    } else if (entry->IsObject() && !FunctionProp(context, entry.As<v8::Object>(), "onLoad").IsEmpty()) {
        const auto           object    = entry.As<v8::Object>();
        v8::Local<v8::Value> ctxArgs[] = {ctxObj};
        v8::Local<v8::Value> loadResult;
        if (!FunctionProp(context, object, "onLoad")->Call(context, object, 1, ctxArgs).ToLocal(&loadResult)) {
            if (tryCatch.HasCaught()) {
                JsRuntimeState::logger().error(
                        "Plugin '{}' onLoad threw: {}", key, DescribeException(isolate, context, tryCatch));
            }
            const std::string err =
                    tryCatch.HasCaught() ? ExtractExceptionMessage(isolate, context, tryCatch) : "plugin onLoad threw";
            CloverContext::invalidateBindings(state, &record);
            std::vector<std::string> disposeErrors;
            CloverContext::runDisposers(state, context, record, disposeErrors);
            return MakeJsError(err, CommonErrorCode::CallbackFailed);
        }
        TrackAsyncLifecycleResult(state, isolate, context, key, loadResult, "onLoad", latestBinding);
        if (const auto onUnload = FunctionProp(context, object, "onUnload"); !onUnload.IsEmpty()) {
            record.onUnload.Reset(isolate, onUnload);
            record.onUnloadThis.Reset(isolate, object);
        }
    } else {
        if (exports->IsObject()) {
            const auto obj = exports.As<v8::Object>();
            if (const auto namedUnload = FunctionProp(context, obj, "onUnload"); !namedUnload.IsEmpty()) {
                record.onUnload.Reset(isolate, namedUnload);
                record.onUnloadThis.Reset(isolate, obj);
            }
        }
        if (exports->IsModuleNamespaceObject()) {
            JsRuntimeState::logger().debug(
                    "'{}': ESM entry evaluated with top-level side effects (no default/onLoad export)", key);
        } else {
            JsRuntimeState::logger().warn(
                    "'{}': the main entry exports neither a function nor an object with onLoad, so nothing was "
                    "called. Export the plugin as `export default` or `export function onLoad`.",
                    key);
        }
    }
    return {};
}

void PluginLifecycle::onAsyncModuleFulfilled(const v8::FunctionCallbackInfo<v8::Value>& args) {
    GuardedCallback(args, [&] {
        v8::Isolate* const isolate = args.GetIsolate();
        const auto         context = isolate->GetCurrentContext();
        const auto         cont    = UnpackAsyncContinuation(args, isolate, context);
        if (!cont) {
            return;
        }
        auto* state = cont->state;

        JsPluginRecord*                     record           = nullptr;
        bool                                reportBootResult = false;
        bool                                touchesView      = false;
        std::shared_ptr<AsyncHotLoadWaiter> hotWaiter;
        {
            std::lock_guard lock(state->mMutex);
            if (const auto it = state->mRecords.find(cont->key); it != state->mRecords.end() && it->second &&
                                                                 it->second->loadingAsync &&
                                                                 it->second->asyncLoadToken == cont->token) {
                record               = it->second.get();
                record->loadingAsync = false;
                reportBootResult     = std::exchange(record->reportBootResult, false);
                touchesView          = record->preloadPath.has_value() || record->rendererPath.has_value();
                hotWaiter            = std::move(record->hotWaiter);
            }
        }
        if (record == nullptr) {
            return;
        }

        const v8::Local<v8::Value> exports = args.Length() > 0 ? args[0] : v8::Undefined(isolate).As<v8::Value>();
        const JsRuntimeState::ActiveOwnerScope ownerScope(*state, cont->key);
        if (const auto activated = activateLoadedModule(*state, context, *record, exports); !activated) {
            const std::string err = activated.error().message;
            JsRuntimeState::logger().error("Plugin '{}' async ESM activation failed: {}", cont->key, err);
            (void) unload(*state, cont->key);
            if (hotWaiter) {
                hotWaiter->ok    = false;
                hotWaiter->error = err;
                hotWaiter->done  = true;
            }
            if (reportBootResult) {
                state->onBootAsyncPluginSettled(cont->key, false, err, false);
            } else {
                bool hasLifecycleHook;
                {
                    std::lock_guard lock(state->mMutex);
                    hasLifecycleHook = !state->mLifecycleNotifyHook.IsEmpty();
                }
                if (!state->hostPlatform().isHeadless() && touchesView && !hasLifecycleHook) {
                    state->reloadAllWindows();
                }
            }
            return;
        }
        state->notifyLifecycleHook("load", *record);
        if (hotWaiter) {
            hotWaiter->ok   = true;
            hotWaiter->done = true;
        }
        if (reportBootResult) {
            state->onBootAsyncPluginSettled(cont->key, true, {}, touchesView);
        }
    });
}

void PluginLifecycle::onAsyncModuleRejected(const v8::FunctionCallbackInfo<v8::Value>& args) {
    GuardedCallback(args, [&] {
        v8::Isolate* const isolate = args.GetIsolate();
        const auto         context = isolate->GetCurrentContext();
        const auto         cont    = UnpackAsyncContinuation(args, isolate, context);
        if (!cont) {
            return;
        }
        auto* state = cont->state;

        bool                                shouldAbort      = false;
        bool                                touchesView      = false;
        bool                                reportBootResult = false;
        std::shared_ptr<AsyncHotLoadWaiter> hotWaiter;
        {
            std::lock_guard lock(state->mMutex);
            if (const auto it = state->mRecords.find(cont->key); it != state->mRecords.end() && it->second &&
                                                                 it->second->loadingAsync &&
                                                                 it->second->asyncLoadToken == cont->token) {
                it->second->loadingAsync = false;
                touchesView              = it->second->preloadPath.has_value() || it->second->rendererPath.has_value();
                reportBootResult         = std::exchange(it->second->reportBootResult, false);
                hotWaiter                = std::move(it->second->hotWaiter);
                shouldAbort              = true;
            }
        }
        if (!shouldAbort) {
            return;
        }
        const std::string reason = args.Length() > 0 ? ExtractValueErrorMessage(isolate, context, args[0])
                                                     : std::string{"async ESM evaluation rejected"};
        JsRuntimeState::logger().error("Plugin '{}' async ESM failed to load: {}", cont->key, reason);
        (void) unload(*state, cont->key);
        if (hotWaiter) {
            hotWaiter->ok    = false;
            hotWaiter->error = reason;
            hotWaiter->done  = true;
        }
        if (reportBootResult) {
            state->onBootAsyncPluginSettled(cont->key, false, reason, false);
        } else {
            bool hasLifecycleHook;
            {
                std::lock_guard lock(state->mMutex);
                hasLifecycleHook = !state->mLifecycleNotifyHook.IsEmpty();
            }
            if (!state->hostPlatform().isHeadless() && touchesView && !hasLifecycleHook) {
                state->reloadAllWindows();
            }
        }
    });
}

auto PluginLifecycle::load(JsRuntimeState&                            state,
                           const CloverNT::Plugin::JsPlugin&          plugin,
                           const std::uint64_t                        preservedLoadSeq,
                           const bool                                 reportBootResult,
                           const std::shared_ptr<AsyncHotLoadWaiter>& hotWaiter) -> Expected<JsLoadStatus> {
    v8::Isolate* isolate = state.mIsolate;
    if (isolate == nullptr) {
        return MakeJsError("JS runtime is not attached", CommonErrorCode::Inactive);
    }
    const std::string key = Plugin::OwnerKeyOf(plugin);
    const std::string name(plugin.name());
    {
        std::lock_guard lock(state.mMutex);
        if (state.mRecords.contains(key)) {
            return MakeJsError(key + " is already loaded", CommonErrorCode::AlreadyExists);
        }
    }

    const v8::Isolate::Scope isolateScope(isolate);
    v8::HandleScope          handleScope(isolate);
    const auto               context = state.mContext.Get(isolate);
    v8::Context::Scope       contextScope(context);

    auto record          = std::make_unique<JsPluginRecord>();
    record->key          = key;
    record->name         = name;
    record->directory    = plugin.directory();
    record->format       = plugin.manifest().format;
    record->manifest     = plugin.manifest();
    record->epoch        = state.currentReloadEpoch(key);
    record->mainPath     = plugin.mainEntry();
    record->preloadPath  = plugin.preloadEntry();
    record->rendererPath = plugin.rendererEntry();
    record->preloadId    = "clovernt:" + key;

    const bool registerRawPreload = record->preloadPath && !state.hostPlatform().hasFrameworkPreload(state);
    if (registerRawPreload) {
        for (auto& session: state.mSessions) {
            if (session && !session->weakSession.IsEmpty()) {
                JsRuntimeState::registerPreloadOn(
                        context, session->weakSession.Get(isolate), record->preloadId, record->preloadPath->string());
            }
        }
    }

    if (record->mainPath) {
        std::vector<std::string> before;
        if (!state.mModuleCache.IsEmpty()) {
            before = ObjectOwnKeys(context, state.mModuleCache.Get(isolate));
        }
        const auto rollback = [&] {
            if (registerRawPreload) {
                for (auto& session: state.mSessions) {
                    if (session && !session->weakSession.IsEmpty()) {
                        JsRuntimeState::unregisterPreloadOn(
                                context, session->weakSession.Get(isolate), record->preloadId);
                    }
                }
            }
            if (state.mEsmLoader) {
                if (record->esmGraph) {
                    state.mEsmLoader->clearGraph(*record->esmGraph);
                    record->esmGraph.reset();
                }
                state.mEsmLoader->evictFallbackForPlugin(record->key, record->directory);
            }
            if (!state.mModuleCache.IsEmpty()) {
                for (const auto  cache = state.mModuleCache.Get(isolate);
                     auto const& cacheKey: NewKeys(ObjectOwnKeys(context, cache), before)) {
                    (void) cache->Delete(context, V8Str(isolate, cacheKey));
                }
            }
            (void) Command::CommandRegistry::clearPlugin(key);
            (void) Bridge::Bridge::clearPlugin(key);
            (void) Event::EventBus::clearPlugin(key);
            (void) Command::CommandRegistry::waitPluginIdle(key);
            (void) Event::EventBus::waitPluginIdle(key);
        };

        const JsRuntimeState::ActiveOwnerScope ownerScope(state, key);
        const auto                             loaded = state.loadEntryModule(context, *record->mainPath, *record);
        if (!loaded) {
            rollback();
            return Unexpected(loaded.error());
        }
        if (!state.mModuleCache.IsEmpty()) {
            record->cacheKeys = NewKeys(ObjectOwnKeys(context, state.mModuleCache.Get(isolate)), before);
        }

        if (loaded->isAsync) {
            record->loadingAsync         = true;
            record->reportBootResult     = reportBootResult;
            record->hotWaiter            = hotWaiter;
            const std::uint64_t curToken = ++record->asyncLoadToken;

            const auto cbData = v8::Array::New(isolate, 3);
            (void) cbData->Set(context, 0, v8::External::New(isolate, state.selfCell()));
            (void) cbData->Set(context, 1, V8Str(isolate, key));
            (void) cbData->Set(context, 2, v8::BigInt::NewFromUnsigned(isolate, curToken));

            const auto onOk  = MakeFn(context, &PluginLifecycle::onAsyncModuleFulfilled, cbData);
            const auto onErr = MakeFn(context, &PluginLifecycle::onAsyncModuleRejected, cbData);
            {
                std::lock_guard lock(state.mMutex);
                record->loadSeq = preservedLoadSeq != 0 ? preservedLoadSeq : ++state.mNextLoadSeq;
                state.mRecords.emplace(key, std::move(record));
            }
            const v8::TryCatch tryCatch(isolate);
            auto               mutablePromise = loaded->promise;
            (void) mutablePromise->Then(context, onOk, onErr);
            return JsLoadStatus::PendingAsync;
        }

        if (const auto activated = activateLoadedModule(state, context, *record, loaded->exports); !activated) {
            rollback();
            return Unexpected(activated.error());
        }
    }

    const JsPluginRecord* savedPtr = record.get();
    {
        std::lock_guard lock(state.mMutex);
        record->loadSeq = preservedLoadSeq != 0 ? preservedLoadSeq : ++state.mNextLoadSeq;
        state.mRecords.emplace(key, std::move(record));
    }
    state.notifyLifecycleHook("load", *savedPtr);
    return JsLoadStatus::Loaded;
}

auto PluginLifecycle::unload(JsRuntimeState& state, const std::string_view name) -> Expected<void> {
    v8::Isolate* isolate = state.mIsolate;
    if (isolate == nullptr) {
        return MakeJsError("JS runtime is not attached", CommonErrorCode::Inactive);
    }
    std::unique_ptr<JsPluginRecord>     record;
    bool                                reportBootResult;
    std::shared_ptr<AsyncHotLoadWaiter> hotWaiter;
    {
        std::lock_guard lock(state.mMutex);
        const auto      it = state.mRecords.find(name);
        if (it == state.mRecords.end()) {
            return MakeJsError(std::string(name) + " is not loaded", CommonErrorCode::NotFound);
        }
        record               = std::move(it->second);
        record->loadingAsync = false;
        ++record->asyncLoadToken;
        reportBootResult = std::exchange(record->reportBootResult, false);
        hotWaiter        = std::move(record->hotWaiter);
        state.mRecords.erase(it);
    }
    (void) state.bumpReloadEpoch(name);

    if (hotWaiter && !hotWaiter->done) {
        hotWaiter->ok    = false;
        hotWaiter->error = "plugin unloaded while async ESM evaluation was pending";
        hotWaiter->done  = true;
    }

    const v8::Isolate::Scope isolateScope(isolate);
    v8::HandleScope          handleScope(isolate);
    const auto               context = state.mContext.Get(isolate);
    v8::Context::Scope       contextScope(context);

    CloverContext::invalidateBindings(state, record.get());

    std::vector<std::string> errors;
    {
        const JsRuntimeState::ActiveOwnerScope ownerScope(state, record->key);
        if (!record->onUnload.IsEmpty()) {
            const v8::TryCatch         tryCatch(isolate);
            const v8::Local<v8::Value> receiver = record->onUnloadThis.IsEmpty()
                                                          ? v8::Local<v8::Value>(context->Global())
                                                          : record->onUnloadThis.Get(isolate);
            v8::Local<v8::Value>       unloadRes;
            if (record->onUnload.Get(isolate)->Call(context, receiver, 0, nullptr).ToLocal(&unloadRes)) {
                TrackAsyncLifecycleResult(state, isolate, context, std::string{name}, unloadRes, "onUnload");
            }
            if (tryCatch.HasCaught()) {
                JsRuntimeState::logger().error(
                        "Plugin '{}' onUnload threw: {}", name, DescribeException(isolate, context, tryCatch));
                errors.push_back("onUnload: " + ExtractExceptionMessage(isolate, context, tryCatch));
            }
        }

        CloverContext::runDisposers(state, context, *record, errors);
    }

    record->scopedEvents.Reset();
    record->scopedBridge.Reset();
    record->scopedCommands.Reset();
    record->scopedJsHook.Reset();
    if (auto* const jsHookRt = Subsystems::JsHookRuntime::Current(); jsHookRt != nullptr) {
        jsHookRt->clearPluginResources(context, record->key);
    }
    (void) Command::CommandRegistry::clearPlugin(record->key);
    (void) Bridge::Bridge::clearPlugin(record->key);
    (void) Event::EventBus::clearPlugin(record->key);
    (void) Command::CommandRegistry::waitPluginIdle(record->key);
    (void) Event::EventBus::waitPluginIdle(record->key);

    if (record->preloadPath && !state.hostPlatform().hasFrameworkPreload(state)) {
        for (auto& session: state.mSessions) {
            if (session && !session->weakSession.IsEmpty()) {
                JsRuntimeState::unregisterPreloadOn(context, session->weakSession.Get(isolate), record->preloadId);
            }
        }
    }

    if (state.mEsmLoader) {
        if (record->esmGraph) {
            state.mEsmLoader->clearGraph(*record->esmGraph);
            record->esmGraph.reset();
        }
        state.mEsmLoader->evictFallbackForPlugin(record->key, record->directory);
    }
    purgeCache(state, context, *record);
    state.notifyLifecycleHook("unload", *record);

    if (reportBootResult) {
        state.onBootAsyncPluginSettled(record->key, false, "unloaded before async ESM load finished", false);
    }

    if (!errors.empty()) {
        std::string joined;
        for (std::size_t i = 0; i < errors.size(); ++i) {
            if (i != 0) {
                joined += '\n';
            }
            joined += errors[i];
        }
        return MakeJsError(joined, CommonErrorCode::CallbackFailed);
    }
    return {};
}

auto PluginLifecycle::reload(JsRuntimeState& state, const std::string_view name) -> Expected<void> {
    std::shared_ptr<CloverNT::Plugin::JsPlugin> plugin;
    bool                                        oldTouchesView   = false;
    std::uint64_t                               preservedLoadSeq = 0;
    {
        std::lock_guard lock(state.mMutex);
        for (auto const& queued: state.mQueue) {
            if (queued && Plugin::OwnerKeyOf(*queued) == name) {
                plugin = queued;
                break;
            }
        }
        if (const auto it = state.mRecords.find(name); it != state.mRecords.end() && it->second) {
            oldTouchesView   = it->second->preloadPath.has_value() || it->second->rendererPath.has_value();
            preservedLoadSeq = it->second->loadSeq;
        }
    }
    if (!plugin) {
        return MakeJsError("JS plugin is not queued: " + std::string(name), CommonErrorCode::NotFound);
    }
    const bool newTouchesView = plugin->preloadEntry().has_value() || plugin->rendererEntry().has_value();

    auto unloaded = unload(state, name);
    state.onPluginUnloaded(plugin->name());
    (void) CloverNT::Storage::PluginStorage::closeForPlugin(plugin->name());
    CloverNT::Storage::RawPluginConfig::evictForPlugin(plugin->name());
    auto           waiter  = std::make_shared<AsyncHotLoadWaiter>();
    auto           loadRes = load(state, *plugin, preservedLoadSeq, /*reportBootResult=*/false, waiter);
    Expected<void> loaded;
    if (!loadRes) {
        loaded = Unexpected(loadRes.error());
    } else if (*loadRes == JsLoadStatus::PendingAsync) {
        loaded = state.awaitHotAsyncLoad(waiter);
    }

    bool hasLifecycleHook = false;
    {
        std::lock_guard lock(state.mMutex);
        hasLifecycleHook = !state.mLifecycleNotifyHook.IsEmpty();
    }
    if (!state.hostPlatform().isHeadless() && !hasLifecycleHook && (oldTouchesView || (loaded && newTouchesView))) {
        state.reloadAllWindows();
    }
    if (!loaded) {
        return loaded;
    }
    if (!unloaded) {
        JsRuntimeState::logger().error("reload({}): unload phase reported errors: {}", name, unloaded.error().message);
    }
    return {};
}

} // namespace CloverNT::Core::JsHost
