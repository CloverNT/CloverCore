#include <CloverNT/API/Bridge.hpp>
#include <CloverNT/API/Events/EventBus.hpp>
#include <CloverNT/API/HostEnv.hpp>
#include <CloverNT/API/Plugin/JsPlugin.hpp>
#include <CloverNT/Core/Bindings/Registry.hpp>
#include <CloverNT/Core/Modules/PluginRuntime/Bridge/Binding.hpp>
#include <CloverNT/Core/Modules/PluginRuntime/Bridge/EsmLoader.hpp>
#include <CloverNT/Core/Modules/PluginRuntime/Bridge/Lifecycle.hpp>
#include <CloverNT/Core/Modules/PluginRuntime/Bridge/ModuleResolver.hpp>
#include <CloverNT/Core/Modules/PluginRuntime/Bridge/ReflectBridge.hpp>
#include <CloverNT/Core/PluginOwner.hpp>
#include <CloverNT/Core/Storage/StorageJson.hpp>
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

namespace CloverNT::Core::Modules::bridge {

using JsPluginRecord = JsRuntime::State::JsPluginRecord;
using Disposer       = JsRuntime::State::Disposer;
using PluginBinding  = JsRuntime::State::PluginBinding;

namespace {
    bool gShuttingDown = false;

    [[nodiscard]] auto functionProp(const v8::Local<v8::Context> context,
                                    const v8::Local<v8::Object>  object,
                                    const char*                  key) -> v8::Local<v8::Function> {
        if (const auto value = getProp(context, object, key); !value.IsEmpty() && value->IsFunction()) {
            return value.As<v8::Function>();
        }
        return {};
    }

    [[nodiscard]] auto resolvePluginExports(const v8::Local<v8::Context> context, const v8::Local<v8::Value> exports)
            -> v8::Local<v8::Value> {
        if (exports.IsEmpty() || exports->IsFunction() || !exports->IsObject()) {
            return exports;
        }
        const auto object = exports.As<v8::Object>();
        if (!functionProp(context, object, "onLoad").IsEmpty()) {
            return exports;
        }
        const auto fallback = getProp(context, object, "default");
        if (fallback.IsEmpty()) {
            return exports;
        }
        if (fallback->IsFunction()) {
            return fallback;
        }
        if (fallback->IsObject() && !functionProp(context, fallback.As<v8::Object>(), "onLoad").IsEmpty()) {
            return fallback;
        }
        return exports;
    }

    void logPromiseRejectionCallback(const v8::FunctionCallbackInfo<v8::Value>& args) {
        v8::Isolate* const isolate = args.GetIsolate();
        const auto         context = isolate->GetCurrentContext();
        const std::string  label   = args.Data()->IsString() ? toUtf8(isolate, args.Data()) : std::string{"plugin"};
        const std::string  reason  = args.Length() > 0 ? extractValueErrorMessage(isolate, context, args[0])
                                                       : std::string{"unhandled rejection"};
        JsRuntime::State::logger().error("{}: async lifecycle Promise rejected: {}", label, reason);
    }

    void onAsyncDisposeResolvedCallback(const v8::FunctionCallbackInfo<v8::Value>& args) {
        guardedCallback(args, [&] {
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

    void trackAsyncLifecycleResult(v8::Isolate*                 isolate,
                                   const v8::Local<v8::Context> context,
                                   const std::string&           name,
                                   const v8::Local<v8::Value>   result,
                                   const std::string_view       what,
                                   PluginBinding*               bindingForDispose = nullptr) {
        if (result.IsEmpty() || !result->IsPromise()) {
            return;
        }
        const v8::TryCatch tryCatch(isolate);
        const auto         promise = result.As<v8::Promise>();
        const auto         label   = v8Str(isolate, name + " (" + std::string{what} + ")");
        const auto         catchFn = makeFn(context, &logPromiseRejectionCallback, label);
        if (bindingForDispose != nullptr) {
            const auto thenFn =
                    makeFn(context, &onAsyncDisposeResolvedCallback, v8::External::New(isolate, bindingForDispose));
            (void) promise->Then(context, thenFn, catchFn);
        } else {
            (void) promise->Catch(context, catchFn);
        }
    }

    [[nodiscard]] bool hasFrameworkPreloadRunner(const JsRuntime::State& state) noexcept {
        std::error_code ec;
        return !state.mCoreDir.empty() &&
               std::filesystem::is_regular_file(state.mCoreDir / "framework" / "clovernt-preload.cjs", ec) && !ec;
    }

    struct AsyncModuleContinuation {
        JsRuntime::State::SelfCell* cell{};
        std::string                 key;
        std::uint64_t               token{};
    };
} // namespace

void CloverContext::setShuttingDown(const bool value) {
    gShuttingDown = value;
}

bool CloverContext::isShuttingDown() noexcept {
    return gShuttingDown;
}

namespace {

    struct HeadersChainState {
        v8::Global<v8::Object>                details;
        v8::Global<v8::Function>              finalCallback;
        v8::Global<v8::Object>                mergedResponse;
        std::vector<v8::Global<v8::Function>> listeners;
        std::size_t                           index{0};
    };

    void advanceHeadersChain(v8::Isolate*                              isolate,
                             v8::Local<v8::Context>                    context,
                             const std::shared_ptr<HeadersChainState>& chain);

    struct HeadersStepData {
        std::shared_ptr<HeadersChainState> chain;
        bool                               settled{false};
    };

    void onHeadersStepCallback(const v8::FunctionCallbackInfo<v8::Value>& args) {
        guardedCallback(args, [&] {
            auto* step = dataOf<HeadersStepData>(args);
            if (step == nullptr) {
                return;
            }
            if (step->settled) {
                return;
            }
            step->settled    = true;
            const auto chain = std::move(step->chain);
            delete step;
            if (!chain) {
                return;
            }

            v8::Isolate* isolate = args.GetIsolate();
            const auto   context = isolate->GetCurrentContext();

            if (args.Length() > 0 && args[0]->IsObject()) {
                const auto resp    = args[0].As<v8::Object>();
                const auto merged  = chain->mergedResponse.Get(isolate);
                const auto details = chain->details.Get(isolate);

                if (const auto cancelVal = getProp(context, resp, "cancel");
                    !cancelVal.IsEmpty() && cancelVal->BooleanValue(isolate)) {
                    setProp(context, merged, "cancel", v8::Boolean::New(isolate, true));
                    if (!chain->finalCallback.IsEmpty()) {
                        v8::Local<v8::Value> cbArgs[] = {merged};
                        (void) chain->finalCallback.Get(isolate)->Call(context, v8::Undefined(isolate), 1, cbArgs);
                    }
                    return;
                }
                if (const auto headersVal = getProp(context, resp, "responseHeaders");
                    !headersVal.IsEmpty() && headersVal->IsObject()) {
                    setProp(context, merged, "responseHeaders", headersVal);
                    setProp(context, details, "responseHeaders", headersVal);
                }
                if (const auto statusVal = getProp(context, resp, "statusLine");
                    !statusVal.IsEmpty() && statusVal->IsString()) {
                    setProp(context, merged, "statusLine", statusVal);
                }
            }

            advanceHeadersChain(isolate, context, chain);
        });
    }

    void advanceHeadersChain(v8::Isolate*                              isolate,
                             const v8::Local<v8::Context>              context,
                             const std::shared_ptr<HeadersChainState>& chain) {
        if (chain->index >= chain->listeners.size()) {
            if (!chain->finalCallback.IsEmpty()) {
                v8::Local<v8::Value> cbArgs[] = {chain->mergedResponse.Get(isolate)};
                (void) chain->finalCallback.Get(isolate)->Call(context, v8::Undefined(isolate), 1, cbArgs);
            }
            return;
        }

        const auto listener = chain->listeners[chain->index++].Get(isolate);
        auto*      step     = new HeadersStepData{.chain = chain, .settled = false};
        const auto stepFn   = makeFn(context, &onHeadersStepCallback, v8::External::New(isolate, step));

        v8::Local<v8::Value> callArgs[] = {chain->details.Get(isolate), stepFn};
        const v8::TryCatch   tryCatch(isolate);
        if (listener->Call(context, v8::Undefined(isolate), 2, callArgs).IsEmpty()) {
            JsRuntime::State::logger().error("onHeadersReceived listener threw: {}",
                                             describeException(isolate, context, tryCatch));
            if (!step->settled) {
                step->settled = true;
                step->chain.reset();
                delete step;
                advanceHeadersChain(isolate, context, chain);
            }
        }
    }

    void onHeadersReceivedMuxDispatch(const v8::FunctionCallbackInfo<v8::Value>& args) {
        guardedCallback(args, [&] {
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
            const auto* cell    = static_cast<JsRuntime::State::SelfCell*>(cellVal.As<v8::External>()->Value());
            const auto* state   = cell != nullptr ? cell->state.load(std::memory_order_acquire) : nullptr;
            const auto  finalCb = args[1].As<v8::Function>();

            if (state == nullptr) {
                const auto fallback = v8::Object::New(isolate);
                setProp(context, fallback, "cancel", v8::Boolean::New(isolate, false));
                v8::Local<v8::Value> cbArgs[] = {fallback};
                (void) finalCb->Call(context, v8::Undefined(isolate), 1, cbArgs);
                return;
            }

            const auto webRequest = webReqVal.As<v8::Object>();
            const auto chain      = std::make_shared<HeadersChainState>();
            chain->details.Reset(isolate, args[0].As<v8::Object>());
            chain->finalCallback.Reset(isolate, finalCb);

            const auto merged = v8::Object::New(isolate);
            setProp(context, merged, "cancel", v8::Boolean::New(isolate, false));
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

            advanceHeadersChain(isolate, context, chain);
        });
    }

    void onTimeoutFired(const v8::FunctionCallbackInfo<v8::Value>& args) {
        guardedCallback(args, [&] {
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

    void
    executeDisposer(JsRuntime::State& state, const v8::Local<v8::Context> context, v8::Isolate* isolate, Disposer& d) {
        switch (d.kind) {
        case Disposer::Kind::RemoveListener:
            if (!d.target.IsEmpty() && !d.listener.IsEmpty()) {
                invokeMethod(context,
                             d.target.Get(isolate),
                             "removeListener",
                             {v8Str(isolate, d.key), d.listener.Get(isolate)});
            }
            break;
        case Disposer::Kind::RemoveHandler:
            if (!d.target.IsEmpty()) {
                invokeMethod(context, d.target.Get(isolate), "removeHandler", {v8Str(isolate, d.key)});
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
                            invokeMethod(context, webReq, "onHeadersReceived", {v8::Null(isolate)});
                            state.mHeadersMuxes.erase(it);
                        }
                        break;
                    }
                }
            }
            break;
        case Disposer::Kind::ClearTimer:
            if (!d.timerId.IsEmpty()) {
                invokeMethod(context,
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

    void onEarlyDispose(const v8::FunctionCallbackInfo<v8::Value>& args) {
        guardedCallback(args, [&] {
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
            Disposer removed = std::move(*it);
            rec->disposers.erase(it);
            if (runAction && !gShuttingDown) {
                const v8::TryCatch tryCatch(isolate);
                executeDisposer(*state, context, isolate, removed);
            }
        });
    }

    [[nodiscard]] auto makeDisposerCleanup(PluginBinding*               binding,
                                           const v8::Local<v8::Context> context,
                                           const std::uint64_t          disposerId,
                                           const bool                   runAction) -> v8::Local<v8::Function> {
        if (disposerId == 0 || binding == nullptr) {
            return makeNoopCleanupFn(context);
        }
        v8::Isolate* isolate  = v8::Isolate::GetCurrent();
        const auto   wrapData = v8::Array::New(isolate, 3);
        (void) wrapData->Set(context, 0, v8::External::New(isolate, binding));
        (void) wrapData->Set(context, 1, v8::BigInt::NewFromUnsigned(isolate, disposerId));
        (void) wrapData->Set(context, 2, v8::Boolean::New(isolate, runAction));
        return makeFn(context, &onEarlyDispose, wrapData);
    }

} // namespace

void CloverContext::invalidateBindings(JsRuntime::State& state, const JsPluginRecord* record) {
    for (auto* binding: state.mBindings) {
        if (binding != nullptr && binding->record.load(std::memory_order_acquire) == record) {
            binding->alive.store(false, std::memory_order_release);
            binding->record.store(nullptr, std::memory_order_release);
            binding->state.store(nullptr, std::memory_order_release);
        }
    }
    if (record != nullptr) {
        const auto& ownerKey = record->key.empty() ? record->name : record->key;
        (void) Event::EventBus::clearPlugin(ownerKey);
        (void) Bridge::Bridge::clearPlugin(ownerKey);
    }
}

auto CloverContext::liveBinding(const v8::FunctionCallbackInfo<v8::Value>& args) -> JsRuntime::State::PluginBinding* {
    auto* binding = dataOf<PluginBinding>(args);
    if (binding == nullptr || !binding->alive.load(std::memory_order_acquire) ||
        binding->record.load(std::memory_order_acquire) == nullptr ||
        binding->state.load(std::memory_order_acquire) == nullptr) {
        return nullptr;
    }
    return binding;
}

auto CloverContext::pushListenerDisposer(PluginBinding*                binding,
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
    guardedCallback(args, [&] {
        v8::Isolate* isolate = args.GetIsolate();
        const auto   context = isolate->GetCurrentContext();
        auto*        binding = liveBinding(args);
        if (binding == nullptr) {
            args.GetReturnValue().Set(makeNoopCleanupFn(context));
            return;
        }
        const auto* state = binding->state.load(std::memory_order_acquire);
        if (state == nullptr || args.Length() < 2 || !args[1]->IsFunction() || state->mApp.IsEmpty()) {
            args.GetReturnValue().Set(makeNoopCleanupFn(context));
            return;
        }
        const auto app = state->mApp.Get(isolate);
        invokeMethod(context, app, "on", {args[0], args[1]});
        const auto id =
                pushListenerDisposer(binding, isolate, app, toUtf8(isolate, args[0]), args[1].As<v8::Function>());
        args.GetReturnValue().Set(makeDisposerCleanup(binding, context, id, /*runAction=*/true));
    });
}

void CloverContext::ipcOn(const v8::FunctionCallbackInfo<v8::Value>& args) {
    guardedCallback(args, [&] {
        v8::Isolate* isolate = args.GetIsolate();
        const auto   context = isolate->GetCurrentContext();
        auto*        binding = liveBinding(args);
        if (binding == nullptr) {
            args.GetReturnValue().Set(makeNoopCleanupFn(context));
            return;
        }
        const auto* state = binding->state.load(std::memory_order_acquire);
        if (state == nullptr || args.Length() < 2 || !args[1]->IsFunction() || state->mIpcMain.IsEmpty()) {
            args.GetReturnValue().Set(makeNoopCleanupFn(context));
            return;
        }
        const auto ipc = state->mIpcMain.Get(isolate);
        invokeMethod(context, ipc, "on", {args[0], args[1]});
        const auto id =
                pushListenerDisposer(binding, isolate, ipc, toUtf8(isolate, args[0]), args[1].As<v8::Function>());
        args.GetReturnValue().Set(makeDisposerCleanup(binding, context, id, /*runAction=*/true));
    });
}

void CloverContext::ipcHandle(const v8::FunctionCallbackInfo<v8::Value>& args) {
    guardedCallback(args, [&] {
        v8::Isolate* isolate = args.GetIsolate();
        const auto   context = isolate->GetCurrentContext();
        auto*        binding = liveBinding(args);
        if (binding == nullptr) {
            args.GetReturnValue().Set(makeNoopCleanupFn(context));
            return;
        }
        auto* state = binding->state.load(std::memory_order_acquire);
        auto* rec   = binding->record.load(std::memory_order_acquire);
        if (state == nullptr || rec == nullptr || args.Length() < 2 || !args[1]->IsFunction() ||
            state->mIpcMain.IsEmpty()) {
            args.GetReturnValue().Set(makeNoopCleanupFn(context));
            return;
        }
        const auto ipc = state->mIpcMain.Get(isolate);
        invokeMethod(context, ipc, "handle", {args[0], args[1]});
        const std::uint64_t id = state->mNextDisposerId++;
        Disposer            disposer;
        disposer.id   = id;
        disposer.kind = Disposer::Kind::RemoveHandler;
        disposer.target.Reset(isolate, ipc);
        disposer.key = toUtf8(isolate, args[0]);
        rec->disposers.push_back(std::move(disposer));
        args.GetReturnValue().Set(makeDisposerCleanup(binding, context, id, /*runAction=*/true));
    });
}

void CloverContext::onHeadersReceived(const v8::FunctionCallbackInfo<v8::Value>& args) {
    guardedCallback(args, [&] {
        v8::Isolate* isolate = args.GetIsolate();
        const auto   context = isolate->GetCurrentContext();
        auto*        binding = liveBinding(args);
        if (binding == nullptr || args.Length() < 2 || !args[0]->IsObject() || !args[1]->IsFunction()) {
            args.GetReturnValue().Set(makeNoopCleanupFn(context));
            return;
        }
        auto* state = binding->state.load(std::memory_order_acquire);
        auto* rec   = binding->record.load(std::memory_order_acquire);
        if (state == nullptr || rec == nullptr) {
            args.GetReturnValue().Set(makeNoopCleanupFn(context));
            return;
        }
        const auto                 session   = args[0].As<v8::Object>();
        const v8::Local<v8::Value> webReqVal = getProp(context, session, "webRequest");
        if (webReqVal.IsEmpty() || !webReqVal->IsObject()) {
            args.GetReturnValue().Set(makeNoopCleanupFn(context));
            return;
        }
        const auto webRequest = webReqVal.As<v8::Object>();

        JsRuntime::State::WebRequestHeadersMux* targetMux = nullptr;
        for (const auto& existing: state->mHeadersMuxes) {
            if (existing && !existing->webRequest.IsEmpty() &&
                existing->webRequest.Get(isolate)->StrictEquals(webRequest)) {
                targetMux = existing.get();
                break;
            }
        }
        if (targetMux == nullptr) {
            auto mux       = std::make_unique<JsRuntime::State::WebRequestHeadersMux>();
            mux->stateCell = state->selfCell();
            mux->webRequest.Reset(isolate, webRequest);
            targetMux = mux.get();
            state->mHeadersMuxes.push_back(std::move(mux));

            const auto muxData = v8::Array::New(isolate, 2);
            (void) muxData->Set(context, 0, v8::External::New(isolate, state->selfCell()));
            (void) muxData->Set(context, 1, webRequest);
            const auto muxFn = makeFn(context, &onHeadersReceivedMuxDispatch, muxData);
            invokeMethod(context, webRequest, "onHeadersReceived", {muxFn});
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
        args.GetReturnValue().Set(makeDisposerCleanup(binding, context, disposerId, /*runAction=*/true));
    });
}

void CloverContext::setTimer(const v8::FunctionCallbackInfo<v8::Value>& args, const bool interval) {
    guardedCallback(args, [&] {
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
        const v8::Local<v8::Value> fnVal = getProp(context, context->Global(), interval ? "setInterval" : "setTimeout");
        if (fnVal.IsEmpty() || !fnVal->IsFunction()) {
            return;
        }
        const std::uint64_t               token = state->mNextTimerToken++;
        std::vector<v8::Local<v8::Value>> argv;
        argv.reserve(static_cast<std::size_t>(args.Length()));
        for (int i = 0; i < args.Length(); ++i) {
            if (i == 0 && !interval && args[0]->IsFunction()) {
                const auto wrapData = v8::Array::New(isolate, 3);
                (void) wrapData->Set(context, 0, v8::External::New(isolate, binding));
                (void) wrapData->Set(context, 1, v8::BigInt::NewFromUnsigned(isolate, token));
                (void) wrapData->Set(context, 2, args[0]);
                argv.emplace_back(makeFn(context, &onTimeoutFired, wrapData));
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
    guardedCallback(args, [&] {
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
            if (auto bv = bridgeValueFromV8WithSchema(
                        isolate, context, args[0], nullptr, nullptr, /*snapshotPlainObjects=*/true);
                bv) {
                defaults = std::move(*bv);
            }
        }
        args.GetReturnValue().Set(mintConfig(context, *state, rec->name, defaults));
    });
}

void CloverContext::openStorage(const v8::FunctionCallbackInfo<v8::Value>& args) {
    guardedCallback(args, [&] {
        const auto* binding = liveBinding(args);
        if (binding == nullptr) {
            return;
        }
        auto* state = binding->state.load(std::memory_order_acquire);
        auto* rec   = binding->record.load(std::memory_order_acquire);
        if (state == nullptr || rec == nullptr) {
            return;
        }
        v8::Isolate* const      isolate = args.GetIsolate();
        const auto              context = isolate->GetCurrentContext();
        Storage::StorageOptions options{};
        if (args.Length() >= 1 && args[0]->IsObject()) {
            Alka::ConvertCtx cx{isolate, context};
            const auto       parsed = Alka::fromJs<StorageOpenOptionsDto>(cx, args[0]);
            if (!parsed) {
                isolate->ThrowException(v8::Exception::TypeError(v8Str(isolate, parsed.error().mMessage)));
                return;
            }
            if (parsed->backend.has_value()) {
                options.backend = static_cast<Storage::StorageBackend>(*parsed->backend);
            }
            if (parsed->path.has_value() && !parsed->path->empty()) {
                options.filePath = Storage::Detail::utf8ToPath(*parsed->path);
            }
            if (parsed->autoMigrate.has_value()) {
                options.autoMigrate = *parsed->autoMigrate;
            }
        }
        const auto jsStore = mintStorage(context, *state, rec->name, options);
        if (!options.filePath.empty() && !jsStore.IsEmpty() && jsStore->IsObject()) {
            Alka::ConvertCtx cx{isolate, context};
            if (auto storeApi = Alka::fromJs<PluginStorageApi*>(cx, jsStore); storeApi && *storeApi != nullptr) {
                auto     weakStore = std::weak_ptr<Storage::PluginStorage>((*storeApi)->underlying());
                Disposer disposer;
                disposer.id           = state->mNextDisposerId++;
                disposer.kind         = Disposer::Kind::NativeAction;
                disposer.nativeAction = [weakStore]() {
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
    guardedCallback(args, [&] {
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
            filename = toUtf8(isolate, args[0]);
        }
        if (args.Length() >= 2 && args[1]->IsBoolean()) {
            readOnly = args[1]->BooleanValue(isolate);
        } else if (args.Length() >= 2 && args[1]->IsObject()) {
            const auto roVal = getProp(context, args[1].As<v8::Object>(), "readOnly");
            if (!roVal.IsEmpty() && roVal->IsBoolean()) {
                readOnly = roVal->BooleanValue(isolate);
            }
        }
        const auto jsDb = mintSqlite(context, *state, rec->name, filename, readOnly);
        if (!filename.empty() && !jsDb.IsEmpty() && jsDb->IsObject()) {
            Alka::ConvertCtx cx{isolate, context};
            if (auto dbApi = Alka::fromJs<SqliteDatabaseApi*>(cx, jsDb); dbApi && *dbApi != nullptr) {
                auto     weakDb = std::weak_ptr((*dbApi)->database());
                Disposer disposer;
                disposer.id           = state->mNextDisposerId++;
                disposer.kind         = Disposer::Kind::NativeAction;
                disposer.nativeAction = [weakDb]() {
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
    guardedCallback(args, [&] {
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

        if (Host::phase() == "ready") {
            if (const auto setTimeoutVal = getProp(context, context->Global(), "queueMicrotask");
                !setTimeoutVal.IsEmpty() && setTimeoutVal->IsFunction()) {
                v8::Local<v8::Value> cbArg = args[0];
                (void) setTimeoutVal.As<v8::Function>()->Call(context, context->Global(), 1, &cbArg);
                return;
            }
        }

        if (const auto eventsVal = mintEvents(context, *state, ownerKey);
            !eventsVal.IsEmpty() && eventsVal->IsObject()) {
            invokeMethod(context, eventsVal.As<v8::Object>(), "once", {v8Str(isolate, "clovernt:ready"), args[0]});
        }
    });
}

void CloverContext::onUnload(const v8::FunctionCallbackInfo<v8::Value>& args) {
    guardedCallback(args, [&] {
        v8::Isolate* isolate = args.GetIsolate();
        const auto   context = isolate->GetCurrentContext();
        auto*        binding = liveBinding(args);
        if (binding == nullptr || args.Length() < 1 || !args[0]->IsFunction()) {
            args.GetReturnValue().Set(makeNoopCleanupFn(context));
            return;
        }
        auto* state = binding->state.load(std::memory_order_acquire);
        auto* rec   = binding->record.load(std::memory_order_acquire);
        if (state == nullptr || rec == nullptr) {
            args.GetReturnValue().Set(makeNoopCleanupFn(context));
            return;
        }
        const std::uint64_t id = state->mNextDisposerId++;
        Disposer            disposer;
        disposer.id   = id;
        disposer.kind = Disposer::Kind::CallFn;
        disposer.fn.Reset(isolate, args[0].As<v8::Function>());
        rec->disposers.push_back(std::move(disposer));
        args.GetReturnValue().Set(makeDisposerCleanup(binding, context, id, /*runAction=*/false));
    });
}

void CloverContext::registerDisposer(const v8::FunctionCallbackInfo<v8::Value>& args) {
    guardedCallback(args, [&] {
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

auto CloverContext::create(JsRuntime::State& state, const v8::Local<v8::Context> context, JsPluginRecord& record)
        -> v8::Local<v8::Object> {
    v8::Isolate* isolate = v8::Isolate::GetCurrent();
    const auto   ctxObj  = v8::Object::New(isolate);

    setProp(context, ctxObj, "name", v8Str(isolate, record.name));
    setProp(context, ctxObj, "version", v8Str(isolate, CLOVERNT_VERSION_FULL));
    setProp(context, ctxObj, "loaderVersion", v8Str(isolate, std::string{Runtime::Kernel::selfVersion()}));
    setProp(context, ctxObj, "qqVersion", v8Str(isolate, std::string{Runtime::Kernel::qqVersion()}));
    setProp(context, ctxObj, "coreDir", v8Str(isolate, state.mCoreDir.string()));
    setProp(context, ctxObj, "pluginsDir", v8Str(isolate, std::string{Runtime::Kernel::pluginsDir()}));
    setProp(context, ctxObj, "configDir", v8Str(isolate, Host::pluginConfigDirectory(record.name).string()));
    setProp(context, ctxObj, "dataDir", v8Str(isolate, Host::pluginDataDirectory(record.name).string()));
    setProp(context, ctxObj, "env", mintHostEnv(context, state));
    (void) ctxObj->SetNativeDataProperty(
            context, v8Str(isolate, "plugins"), &pluginsGetter, nullptr, v8::External::New(isolate, state.selfCell()));
    setProp(context, ctxObj, "logger", Logger::create(state, context, record.name));
    if (!state.mElectron.IsEmpty()) {
        setProp(context, ctxObj, "electron", state.mElectron.Get(isolate));
    }

    auto*      bindingPtr = state.allocatePluginBinding(&record);
    const auto bext       = v8::External::New(isolate, bindingPtr);

    const auto app = v8::Object::New(isolate);
    setProp(context, app, "on", makeFn(context, &CloverContext::appOn, bext));
    setProp(context, ctxObj, "app", app);

    const auto ipcMain = v8::Object::New(isolate);
    setProp(context, ipcMain, "on", makeFn(context, &CloverContext::ipcOn, bext));
    setProp(context, ipcMain, "handle", makeFn(context, &CloverContext::ipcHandle, bext));
    setProp(context, ctxObj, "ipcMain", ipcMain);

    setProp(context, ctxObj, "onHeadersReceived", makeFn(context, &CloverContext::onHeadersReceived, bext));
    setProp(context, ctxObj, "setTimeout", makeFn(context, &CloverContext::setTimeout, bext));
    setProp(context, ctxObj, "setInterval", makeFn(context, &CloverContext::setInterval, bext));
    setProp(context, ctxObj, "config", makeFn(context, &CloverContext::config, bext));
    setProp(context, ctxObj, "openStorage", makeFn(context, &CloverContext::openStorage, bext));
    setProp(context, ctxObj, "sqlite", makeFn(context, &CloverContext::sqlite, bext));
    setProp(context, ctxObj, "onReady", makeFn(context, &CloverContext::onReady, bext));
    setProp(context, ctxObj, "onUnload", makeFn(context, &CloverContext::onUnload, bext));
    const auto& ownerKey = record.key.empty() ? record.name : record.key;
    setProp(context, ctxObj, "events", mintEvents(context, state, ownerKey));
    setProp(context, ctxObj, "bridge", mintBridge(context, state, ownerKey));
    setProp(context, ctxObj, "packet", mintPacket(context, state));
    setProp(context, ctxObj, "storage", mintStorage(context, state, record.name));
    if (const auto cloverGlobal = getProp(context, context->Global(), "clovernt");
        !cloverGlobal.IsEmpty() && cloverGlobal->IsObject()) {
        if (const auto ntVal = getProp(context, cloverGlobal.As<v8::Object>(), "nt"); !ntVal.IsEmpty()) {
            setProp(context, ctxObj, "nt", ntVal);
        } else {
            setProp(context, ctxObj, "nt", mintNtClient(context, state));
        }
    } else {
        setProp(context, ctxObj, "nt", mintNtClient(context, state));
    }
    setProp(context, ctxObj, "ipc", makeHeadlessIpcStub(context));
    setProp(context, ctxObj, "windows", makeHeadlessWindowsStub(context));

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
                v8Str(isolate, ownerKey),
                makeFn(context, &CloverContext::registerDisposer, bext),
        };
        (void) decorator->Call(context, context->Global(), 3, argv);
        if (tryCatch.HasCaught()) {
            JsRuntime::State::logger().error("CloverContext decorator threw for '{}': {}",
                                             ownerKey,
                                             describeException(isolate, context, tryCatch));
        }
    }
    return ctxObj;
}

void CloverContext::runDisposers(JsRuntime::State&            state,
                                 const v8::Local<v8::Context> context,
                                 JsPluginRecord&              record,
                                 std::vector<std::string>&    errors) {
    v8::Isolate* isolate = v8::Isolate::GetCurrent();
    for (auto disposers = std::exchange(record.disposers, {}); auto& d: std::views::reverse(disposers)) {
        if (gShuttingDown && d.kind != Disposer::Kind::CallFn && d.kind != Disposer::Kind::NativeAction) {
            continue;
        }
        const v8::TryCatch tryCatch(isolate);
        executeDisposer(state, context, isolate, d);
        if (tryCatch.HasCaught()) {
            JsRuntime::State::logger().error(
                    "Plugin '{}' disposer threw: {}", record.name, describeException(isolate, context, tryCatch));
            errors.push_back(extractExceptionMessage(isolate, context, tryCatch));
        }
    }
}

void PluginLifecycle::purgeCache(JsRuntime::State&            state,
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
            (void) cache->Delete(context, v8Str(isolate, key));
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
            for (const auto& key: objectOwnKeys(context, cache)) {
                if (const auto keyPath = ModuleResolver::fileUrlOrPathToPath(key);
                    !keyPath.empty() && Utils::System::IsPathInside(keyPath, record.directory)) {
                    (void) cache->Delete(context, v8Str(isolate, key));
                }
            }
        }
    }
}

auto PluginLifecycle::activateLoadedModule(JsRuntime::State&            state,
                                           const v8::Local<v8::Context> context,
                                           JsPluginRecord&              record,
                                           const v8::Local<v8::Value>   exports) -> Expected<void> {
    v8::Isolate* const               isolate = state.mIsolate != nullptr ? state.mIsolate : v8::Isolate::GetCurrent();
    const std::string&               key     = record.key;
    const v8::TryCatch               tryCatch(isolate);
    const auto                       ctxObj        = CloverContext::create(state, context, record);
    JsRuntime::State::PluginBinding* latestBinding = !state.mBindings.empty() ? state.mBindings.back() : nullptr;

    if (const auto entry = resolvePluginExports(context, exports); entry->IsFunction()) {
        v8::Local<v8::Value> ctxArgs[] = {ctxObj};
        v8::Local<v8::Value> disposeVal;
        const bool called = entry.As<v8::Function>()->Call(context, context->Global(), 1, ctxArgs).ToLocal(&disposeVal);
        if (!called) {
            if (tryCatch.HasCaught()) {
                JsRuntime::State::logger().error(
                        "Plugin '{}' entry threw: {}", key, describeException(isolate, context, tryCatch));
            }
            const std::string err =
                    tryCatch.HasCaught() ? extractExceptionMessage(isolate, context, tryCatch) : "plugin entry threw";
            CloverContext::invalidateBindings(state, &record);
            std::vector<std::string> disposeErrors;
            CloverContext::runDisposers(state, context, record, disposeErrors);
            return jsError(err, CommonErrorCode::CallbackFailed);
        }
        if (disposeVal->IsFunction()) {
            Disposer disposer;
            disposer.kind = Disposer::Kind::CallFn;
            disposer.fn.Reset(isolate, disposeVal.As<v8::Function>());
            record.disposers.push_back(std::move(disposer));
        } else {
            trackAsyncLifecycleResult(isolate, context, key, disposeVal, "plugin entry", latestBinding);
        }
        if (exports->IsObject()) {
            if (const auto namedUnload = functionProp(context, exports.As<v8::Object>(), "onUnload");
                !namedUnload.IsEmpty() && record.onUnload.IsEmpty()) {
                record.onUnload.Reset(isolate, namedUnload);
                record.onUnloadThis.Reset(isolate, exports);
            }
        }
    } else if (entry->IsObject() && !functionProp(context, entry.As<v8::Object>(), "onLoad").IsEmpty()) {
        const auto           object    = entry.As<v8::Object>();
        v8::Local<v8::Value> ctxArgs[] = {ctxObj};
        v8::Local<v8::Value> loadResult;
        if (!functionProp(context, object, "onLoad")->Call(context, object, 1, ctxArgs).ToLocal(&loadResult)) {
            if (tryCatch.HasCaught()) {
                JsRuntime::State::logger().error(
                        "Plugin '{}' onLoad threw: {}", key, describeException(isolate, context, tryCatch));
            }
            const std::string err =
                    tryCatch.HasCaught() ? extractExceptionMessage(isolate, context, tryCatch) : "plugin onLoad threw";
            CloverContext::invalidateBindings(state, &record);
            std::vector<std::string> disposeErrors;
            CloverContext::runDisposers(state, context, record, disposeErrors);
            return jsError(err, CommonErrorCode::CallbackFailed);
        }
        trackAsyncLifecycleResult(isolate, context, key, loadResult, "onLoad", latestBinding);
        if (const auto onUnload = functionProp(context, object, "onUnload"); !onUnload.IsEmpty()) {
            record.onUnload.Reset(isolate, onUnload);
            record.onUnloadThis.Reset(isolate, object);
        }
    } else {
        if (exports->IsObject()) {
            const auto obj = exports.As<v8::Object>();
            if (const auto namedUnload = functionProp(context, obj, "onUnload"); !namedUnload.IsEmpty()) {
                record.onUnload.Reset(isolate, namedUnload);
                record.onUnloadThis.Reset(isolate, obj);
            }
        }
        if (exports->IsModuleNamespaceObject()) {
            JsRuntime::State::logger().debug(
                    "'{}': ESM entry evaluated with top-level side effects (no default/onLoad export)", key);
        } else {
            JsRuntime::State::logger().warn(
                    "'{}': the main entry exports neither a function nor an object with onLoad, so nothing was "
                    "called. Export the plugin as `export default` or `export function onLoad`.",
                    key);
        }
    }
    return {};
}

void PluginLifecycle::onAsyncModuleFulfilled(const v8::FunctionCallbackInfo<v8::Value>& args) {
    guardedCallback(args, [&] {
        const auto* rawCont = dataOf<AsyncModuleContinuation>(args);
        if (rawCont == nullptr) {
            return;
        }
        const std::unique_ptr<const AsyncModuleContinuation> cont(rawCont);
        auto* state = cont->cell != nullptr ? cont->cell->state.load(std::memory_order_acquire) : nullptr;
        if (state == nullptr || state->mIsolate == nullptr || state->mDetaching) {
            return;
        }
        v8::Isolate* const isolate = args.GetIsolate();
        const auto         context = isolate->GetCurrentContext();

        JsPluginRecord* record = nullptr;
        {
            std::lock_guard lock(state->mMutex);
            if (const auto it = state->mRecords.find(cont->key); it != state->mRecords.end() && it->second &&
                                                                 it->second->loadingAsync &&
                                                                 it->second->asyncLoadToken == cont->token) {
                record               = it->second.get();
                record->loadingAsync = false;
            }
        }
        if (record == nullptr) {
            return;
        }

        const v8::Local<v8::Value> exports = args.Length() > 0 ? args[0] : v8::Undefined(isolate).As<v8::Value>();
        const JsRuntime::State::ActiveOwnerScope ownerScope(*state, cont->key);
        if (const auto activated = activateLoadedModule(*state, context, *record, exports); !activated) {
            const bool touchesView = record->preloadPath.has_value() || record->rendererPath.has_value();
            JsRuntime::State::logger().error(
                    "Plugin '{}' async ESM activation failed: {}", cont->key, activated.error().message);
            (void) unload(*state, cont->key);
            bool hasLifecycleHook = false;
            {
                std::lock_guard lock(state->mMutex);
                hasLifecycleHook = !state->mLifecycleNotifyHook.IsEmpty();
            }
            if (!Host::isHeadless() && touchesView && !hasLifecycleHook) {
                state->reloadAllWindows();
            }
            return;
        }
        state->notifyLifecycleHook("load", *record);
    });
}

void PluginLifecycle::onAsyncModuleRejected(const v8::FunctionCallbackInfo<v8::Value>& args) {
    guardedCallback(args, [&] {
        const auto* rawCont = dataOf<AsyncModuleContinuation>(args);
        if (rawCont == nullptr) {
            return;
        }
        const std::unique_ptr<const AsyncModuleContinuation> cont(rawCont);
        auto* state = cont->cell != nullptr ? cont->cell->state.load(std::memory_order_acquire) : nullptr;
        if (state == nullptr || state->mIsolate == nullptr || state->mDetaching) {
            return;
        }
        v8::Isolate* const isolate = args.GetIsolate();
        const auto         context = isolate->GetCurrentContext();

        bool shouldAbort = false;
        bool touchesView = false;
        {
            std::lock_guard lock(state->mMutex);
            if (const auto it = state->mRecords.find(cont->key); it != state->mRecords.end() && it->second &&
                                                                 it->second->loadingAsync &&
                                                                 it->second->asyncLoadToken == cont->token) {
                it->second->loadingAsync = false;
                touchesView              = it->second->preloadPath.has_value() || it->second->rendererPath.has_value();
                shouldAbort              = true;
            }
        }
        if (!shouldAbort) {
            return;
        }
        const std::string reason = args.Length() > 0 ? extractValueErrorMessage(isolate, context, args[0])
                                                     : std::string{"async ESM evaluation rejected"};
        JsRuntime::State::logger().error("Plugin '{}' async ESM failed to load: {}", cont->key, reason);
        (void) unload(*state, cont->key);
        bool hasLifecycleHook = false;
        {
            std::lock_guard lock(state->mMutex);
            hasLifecycleHook = !state->mLifecycleNotifyHook.IsEmpty();
        }
        if (!Host::isHeadless() && touchesView && !hasLifecycleHook) {
            state->reloadAllWindows();
        }
    });
}

auto PluginLifecycle::load(JsRuntime::State&       state,
                           const Plugin::JsPlugin& plugin,
                           const std::uint64_t     preservedLoadSeq) -> Expected<void> {
    v8::Isolate* isolate = state.mIsolate;
    if (isolate == nullptr) {
        return jsError("JS runtime is not attached", CommonErrorCode::Inactive);
    }
    const std::string key = Plugin::Detail::ownerKeyOf(plugin);
    const std::string name(plugin.name());
    {
        std::lock_guard lock(state.mMutex);
        if (state.mRecords.contains(key)) {
            return jsError(key + " is already loaded", CommonErrorCode::AlreadyExists);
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

    const bool registerRawPreload = record->preloadPath && !hasFrameworkPreloadRunner(state);
    if (registerRawPreload) {
        for (auto& session: state.mSessions) {
            JsRuntime::State::registerPreloadOn(
                    context, session.Get(isolate), record->preloadId, record->preloadPath->string());
        }
    }

    if (record->mainPath) {
        std::vector<std::string> before;
        if (!state.mModuleCache.IsEmpty()) {
            before = objectOwnKeys(context, state.mModuleCache.Get(isolate));
        }
        const auto rollback = [&] {
            if (registerRawPreload) {
                for (auto& session: state.mSessions) {
                    JsRuntime::State::unregisterPreloadOn(context, session.Get(isolate), record->preloadId);
                }
            }
            if (state.mEsmLoader && record->esmGraph) {
                state.mEsmLoader->clearGraph(*record->esmGraph);
                record->esmGraph.reset();
            }
            if (!state.mModuleCache.IsEmpty()) {
                for (const auto  cache = state.mModuleCache.Get(isolate);
                     auto const& cacheKey: newKeys(objectOwnKeys(context, cache), before)) {
                    (void) cache->Delete(context, v8Str(isolate, cacheKey));
                }
            }
            (void) Bridge::Bridge::clearPlugin(key);
            (void) Event::EventBus::clearPlugin(key);
            (void) Event::EventBus::waitPluginIdle(key);
        };

        const JsRuntime::State::ActiveOwnerScope ownerScope(state, key);
        const auto                               loaded = state.loadEntryModule(context, *record->mainPath, *record);
        if (!loaded) {
            rollback();
            return unexpected(loaded.error());
        }
        if (!state.mModuleCache.IsEmpty()) {
            record->cacheKeys = newKeys(objectOwnKeys(context, state.mModuleCache.Get(isolate)), before);
        }

        if (loaded->isAsync) {
            record->loadingAsync         = true;
            const std::uint64_t curToken = ++record->asyncLoadToken;
            auto*      okData  = new AsyncModuleContinuation{.cell = state.selfCell(), .key = key, .token = curToken};
            auto*      errData = new AsyncModuleContinuation{.cell = state.selfCell(), .key = key, .token = curToken};
            const auto onOk =
                    makeFn(context, &PluginLifecycle::onAsyncModuleFulfilled, v8::External::New(isolate, okData));
            const auto onErr =
                    makeFn(context, &PluginLifecycle::onAsyncModuleRejected, v8::External::New(isolate, errData));
            {
                std::lock_guard lock(state.mMutex);
                record->loadSeq = preservedLoadSeq != 0 ? preservedLoadSeq : ++state.mNextLoadSeq;
                state.mRecords.emplace(key, std::move(record));
            }
            const v8::TryCatch tryCatch(isolate);
            auto               mutablePromise = loaded->promise;
            (void) mutablePromise->Then(context, onOk, onErr);
            return {};
        }

        if (const auto activated = activateLoadedModule(state, context, *record, loaded->exports); !activated) {
            rollback();
            return activated;
        }
    }

    const JsPluginRecord* savedPtr = record.get();
    {
        std::lock_guard lock(state.mMutex);
        record->loadSeq = preservedLoadSeq != 0 ? preservedLoadSeq : ++state.mNextLoadSeq;
        state.mRecords.emplace(key, std::move(record));
    }
    state.notifyLifecycleHook("load", *savedPtr);
    return {};
}

auto PluginLifecycle::unload(JsRuntime::State& state, const std::string_view name) -> Expected<void> {
    v8::Isolate* isolate = state.mIsolate;
    if (isolate == nullptr) {
        return jsError("JS runtime is not attached", CommonErrorCode::Inactive);
    }
    std::unique_ptr<JsPluginRecord> record;
    {
        std::lock_guard lock(state.mMutex);
        const auto      it = state.mRecords.find(name);
        if (it == state.mRecords.end()) {
            return jsError(std::string(name) + " is not loaded", CommonErrorCode::NotFound);
        }
        record               = std::move(it->second);
        record->loadingAsync = false;
        ++record->asyncLoadToken;
        state.mRecords.erase(it);
    }
    (void) state.bumpReloadEpoch(name);

    const v8::Isolate::Scope isolateScope(isolate);
    v8::HandleScope          handleScope(isolate);
    const auto               context = state.mContext.Get(isolate);
    v8::Context::Scope       contextScope(context);

    CloverContext::invalidateBindings(state, record.get());

    std::vector<std::string> errors;
    {
        const JsRuntime::State::ActiveOwnerScope ownerScope(state, record->key);
        if (!record->onUnload.IsEmpty()) {
            const v8::TryCatch         tryCatch(isolate);
            const v8::Local<v8::Value> receiver = record->onUnloadThis.IsEmpty()
                                                          ? v8::Local<v8::Value>(context->Global())
                                                          : record->onUnloadThis.Get(isolate);
            v8::Local<v8::Value>       unloadRes;
            if (record->onUnload.Get(isolate)->Call(context, receiver, 0, nullptr).ToLocal(&unloadRes)) {
                trackAsyncLifecycleResult(isolate, context, std::string{name}, unloadRes, "onUnload");
            }
            if (tryCatch.HasCaught()) {
                JsRuntime::State::logger().error(
                        "Plugin '{}' onUnload threw: {}", name, describeException(isolate, context, tryCatch));
                errors.push_back("onUnload: " + extractExceptionMessage(isolate, context, tryCatch));
            }
        }

        CloverContext::runDisposers(state, context, *record, errors);
    }

    record->scopedEvents.Reset();
    record->scopedBridge.Reset();
    (void) Bridge::Bridge::clearPlugin(record->key);
    (void) Event::EventBus::clearPlugin(record->key);
    (void) Event::EventBus::waitPluginIdle(record->key);

    if (record->preloadPath && !hasFrameworkPreloadRunner(state)) {
        for (auto& session: state.mSessions) {
            JsRuntime::State::unregisterPreloadOn(context, session.Get(isolate), record->preloadId);
        }
    }

    if (state.mEsmLoader && record->esmGraph) {
        state.mEsmLoader->clearGraph(*record->esmGraph);
        record->esmGraph.reset();
    }
    purgeCache(state, context, *record);
    state.notifyLifecycleHook("unload", *record);

    if (!errors.empty()) {
        std::string joined;
        for (std::size_t i = 0; i < errors.size(); ++i) {
            if (i != 0) {
                joined += '\n';
            }
            joined += errors[i];
        }
        return jsError(joined, CommonErrorCode::CallbackFailed);
    }
    return {};
}

auto PluginLifecycle::reload(JsRuntime::State& state, const std::string_view name) -> Expected<void> {
    std::shared_ptr<Plugin::JsPlugin> plugin;
    bool                              oldTouchesView   = false;
    std::uint64_t                     preservedLoadSeq = 0;
    {
        std::lock_guard lock(state.mMutex);
        for (auto const& queued: state.mQueue) {
            if (queued && Plugin::Detail::ownerKeyOf(*queued) == name) {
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
        return jsError("JS plugin is not queued: " + std::string(name), CommonErrorCode::NotFound);
    }
    const bool newTouchesView = plugin->preloadEntry().has_value() || plugin->rendererEntry().has_value();

    auto unloaded         = unload(state, name);
    auto loaded           = load(state, *plugin, preservedLoadSeq);
    bool hasLifecycleHook = false;
    {
        std::lock_guard lock(state.mMutex);
        hasLifecycleHook = !state.mLifecycleNotifyHook.IsEmpty();
    }
    if (!Host::isHeadless() && !hasLifecycleHook && (oldTouchesView || (loaded && newTouchesView))) {
        state.reloadAllWindows();
    }
    if (!loaded) {
        return loaded;
    }
    if (!unloaded) {
        JsRuntime::State::logger().error(
                "reload({}): unload phase reported errors: {}", name, unloaded.error().message);
    }
    return {};
}

} // namespace CloverNT::Core::Modules::bridge
