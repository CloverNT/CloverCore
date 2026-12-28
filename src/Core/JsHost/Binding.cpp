#include <CloverNT/API/HostEnv.hpp>
#include <CloverNT/API/Logger.hpp>
#include <CloverNT/API/Plugin/JsPlugin.hpp>
#include <CloverNT/API/Plugin/PluginManager.hpp>
#include <CloverNT/API/Utils/String.hpp>
#include <CloverNT/Core/Bindings/Registry.hpp>
#include <CloverNT/Core/Bindings/RuntimeBinding.hpp>
#include <CloverNT/Core/Bindings/StorageBinding.hpp>
#include <CloverNT/Core/JsHost/Binding.hpp>
#include <CloverNT/Core/JsHost/HostPlatform.hpp>
#include <CloverNT/Core/JsHost/ReflectBridge.hpp>
#include <CloverNT/Core/Plugin/PluginOwner.hpp>
#include <CloverNT/Core/Subsystems/BridgeRuntime.hpp>
#include <CloverNT/Core/Subsystems/EventRuntime.hpp>
#include <CloverNT/Core/Subsystems/SubsystemManager.hpp>
#include <CloverNT/Nt/Packet.hpp>
#include <CloverNT/Runtime/Kernel.hpp>
#include <CloverNT/Runtime/Nt.h>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <exception>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <utility>

#if defined(_MSC_VER)
    #define CLOVER_GUARD_NOINLINE __declspec(noinline)
#else
    #define CLOVER_GUARD_NOINLINE __attribute__((noinline))
#endif

#ifndef CLOVERNT_VERSION_FULL
    #define CLOVERNT_VERSION_FULL "0.0.0-unknown"
#endif

namespace CloverNT::Core::JsHost {

namespace {

    constexpr std::string_view kCoreVersion{CLOVERNT_VERSION_FULL};
    constexpr std::int32_t     kGuardStatusSymbolMissing = -1;
    constexpr std::int32_t     kGuardStatusUnavailable   = 8;

    using CloverGuardSetLockedFn = std::int32_t(CloverNT_KERNEL_CALL*)(std::uint32_t families, CloverBool locked);

    struct GuardCallOutcome {
        std::int32_t                 status{kGuardStatusUnavailable};
        std::optional<std::uint32_t> lockedMask;
    };

    [[nodiscard]] auto CurrentGuardMask() noexcept -> std::optional<std::uint32_t> {
        if (!Nt::GuardAvailable()) {
            return std::nullopt;
        }
        return Nt::LockedFamilies();
    }

    [[nodiscard]] auto ResolveGuardSetLocked() noexcept -> CloverGuardSetLockedFn {
        static std::atomic<CloverGuardSetLockedFn> cached{nullptr};
        if (auto* fn = cached.load(std::memory_order_acquire); fn != nullptr) {
            return fn;
        }
        auto* fn = reinterpret_cast<CloverGuardSetLockedFn>(Nt::Detail::ResolveLoaderSymbol("CloverSetLocked"));
        if (fn != nullptr) {
            cached.store(fn, std::memory_order_release);
        }
        return fn;
    }

    CLOVER_GUARD_NOINLINE auto CallLoaderGuardSetLocked(const std::uint32_t families, const CloverBool locked) noexcept
            -> GuardCallOutcome {
        const auto fn = ResolveGuardSetLocked();
        if (fn == nullptr) {
            return {.status = kGuardStatusSymbolMissing, .lockedMask = CurrentGuardMask()};
        }
        const std::int32_t status = fn(families, locked);
        return {.status = status, .lockedMask = CurrentGuardMask()};
    }

    [[nodiscard]] auto MakeGuardSetResultDto(const std::int32_t                  status,
                                             const std::optional<std::uint32_t>& lockedMask) noexcept
            -> Bindings::GuardSetResultDto {
        Bindings::GuardSetResultDto dto{.status = status, .lockedMask = nullptr};
        if (lockedMask.has_value()) {
            dto.lockedMask = *lockedMask;
        }
        return dto;
    }

    auto LoaderVersionString() -> std::string {
        return std::string{Runtime::Kernel::selfVersion()};
    }

    auto QqVersionString() -> std::string {
        return std::string{Runtime::Kernel::qqVersion()};
    }

    auto PluginsDirString() -> std::string {
        return std::string{Runtime::Kernel::pluginsDir()};
    }

    void NoopFn(const v8::FunctionCallbackInfo<v8::Value>&) {}

    [[nodiscard]] constexpr auto VisibilityName(const Bridge::Visibility v) noexcept -> std::string_view {
        return v == Bridge::Visibility::Public ? "public" : "private";
    }

    [[nodiscard]] constexpr auto ExposureName(const Bridge::Exposure e) noexcept -> std::string_view {
        return e == Bridge::Exposure::Renderer ? "renderer" : "main";
    }

    [[nodiscard]] constexpr auto ExecutionName(const Bridge::ExecutionPolicy p) noexcept -> std::string_view {
        switch (p) {
        case Bridge::ExecutionPolicy::JsThread:
            return "jsThread";
        case Bridge::ExecutionPolicy::WorkerPool:
            return "workerPool";
        case Bridge::ExecutionPolicy::Inline:
        default:
            return "inline";
        }
    }

    [[nodiscard]] constexpr auto OverflowName(const Bridge::OverflowPolicy p) noexcept -> std::string_view {
        switch (p) {
        case Bridge::OverflowPolicy::DropNewest:
            return "dropNewest";
        case Bridge::OverflowPolicy::CoalesceLatest:
            return "coalesceLatest";
        case Bridge::OverflowPolicy::Block:
            return "block";
        case Bridge::OverflowPolicy::DropOldest:
        default:
            return "dropOldest";
        }
    }

    [[nodiscard]] auto MakeLogRecordObject(v8::Isolate* const              isolate,
                                           const v8::Local<v8::Context>    context,
                                           const std::uint64_t             seq,
                                           const std::int64_t              timestampMs,
                                           const LogLevel                  level,
                                           const std::string_view          title,
                                           const std::string_view          text,
                                           const Utils::System::TimeWithMs time) -> v8::Local<v8::Object> {
        const auto item = v8::Object::New(isolate);
        SetProperty(context, item, "seq", v8::Number::New(isolate, static_cast<double>(seq)));
        SetProperty(context, item, "timestampMs", v8::Number::New(isolate, static_cast<double>(timestampMs)));
        SetProperty(context, item, "time", V8Str(isolate, LogProtocol::FormatTimestamp(time)));
        SetProperty(context, item, "level", v8::Integer::New(isolate, static_cast<int>(level)));
        SetProperty(context, item, "levelName", V8Str(isolate, LogProtocol::LevelName(level)));
        SetProperty(context, item, "title", V8Str(isolate, title));
        SetProperty(context, item, "text", V8Str(isolate, text));
        return item;
    }

    class JsLogSinkConsumer final : public LogConsumer {
    public:
        JsLogSinkConsumer(JsRuntimeState::SelfCell* cell, Alka::Dispatcher dispatcher, Alka::Value sink)
            : mCell(cell), mDispatcher(std::move(dispatcher)), mSink(std::make_shared<Alka::Value>(std::move(sink))) {}

        void consume(LogMessage const& message, std::string_view, std::string_view) override {
            const auto* const live = mCell != nullptr ? mCell->state.load(std::memory_order_acquire) : nullptr;
            if (live == nullptr || !live->isAttached()) {
                return;
            }
            const auto seq   = mSeq.fetch_add(1, std::memory_order_relaxed);
            const auto nowMs = std::chrono::duration_cast<std::chrono::milliseconds>(
                                       std::chrono::system_clock::now().time_since_epoch())
                                       .count();
            LogMessage copy  = message;
            auto       sink  = mSink;
            auto*      cell  = mCell;
            (void) mDispatcher.post([cell, sink, seq, nowMs, msg = std::move(copy)]() mutable {
                if (!sink || !sink->valid()) {
                    return;
                }
                const auto* const current = cell != nullptr ? cell->state.load(std::memory_order_acquire) : nullptr;
                if (current == nullptr || !current->isAttached() || !current->isOnMainThread()) {
                    return;
                }
                v8::Isolate* const callIsolate = current->mIsolate;
                if (callIsolate == nullptr) {
                    return;
                }
                const v8::Isolate::Scope isolateScope(callIsolate);
                const v8::HandleScope    handleScope(callIsolate);
                const auto               callCtx = current->mContext.Get(callIsolate);
                const v8::Context::Scope contextScope(callCtx);
                if (!sink->valid() || !sink->belongsTo(callIsolate)) {
                    return;
                }
                const auto fnVal = sink->local(callIsolate);
                if (fnVal.IsEmpty() || !fnVal->IsFunction()) {
                    return;
                }
                const v8::TryCatch   tryCatch(callIsolate);
                v8::Local<v8::Value> argv[1]{
                        MakeLogRecordObject(callIsolate, callCtx, seq, nowMs, msg.level, msg.title, msg.text, msg.time),
                };
                (void) fnVal.As<v8::Function>()->Call(callCtx, v8::Undefined(callIsolate), 1, argv);
            });
        }

    private:
        JsRuntimeState::SelfCell*    mCell{};
        Alka::Dispatcher             mDispatcher;
        std::shared_ptr<Alka::Value> mSink;
        std::atomic<std::uint64_t>   mSeq{1};
    };

    struct AwaitState {
        bool                  done{};
        bool                  failed{};
        v8::Global<v8::Value> value;
        v8::Global<v8::Value> error;
    };

} // namespace

auto MakeNoopCleanupFn(const v8::Local<v8::Context> context) -> v8::Local<v8::Function> {
    v8::Isolate* isolate = v8::Isolate::GetCurrent();
    return MakeFn(context, &NoopFn, v8::Undefined(isolate));
}

void LoggerBridge::factory(const v8::FunctionCallbackInfo<v8::Value>& args) {
    GuardedCallback(args, [&] {
        if (auto* state = StateOf(args); state != nullptr) {
            v8::Isolate*      isolate = args.GetIsolate();
            const std::string scope   = args.Length() > 0 ? ToUtf8(isolate, args[0]) : std::string{};
            args.GetReturnValue().Set(create(*state, isolate->GetCurrentContext(), scope));
        }
    });
}

void LoggerBridge::sink(const v8::FunctionCallbackInfo<v8::Value>& args) {
    GuardedCallback(args, [&] {
        auto* state = StateOf(args);
        if (state == nullptr) {
            return;
        }
        v8::Isolate* isolate = args.GetIsolate();
        const auto   context = isolate->GetCurrentContext();
        const int level = args.Length() > 0 ? args[0]->Int32Value(context).FromMaybe(static_cast<int>(LogLevel::Info))
                                            : static_cast<int>(LogLevel::Info);
        const std::string scope   = args.Length() > 1 ? ToUtf8(isolate, args[1]) : std::string{};
        const std::string message = args.Length() > 2 ? ToUtf8(isolate, args[2]) : std::string{};
        state->resolveLogger(scope)->log(static_cast<LogLevel>(level), message);
    });
}

auto LoggerBridge::create(JsRuntimeState& state, const v8::Local<v8::Context> context, const std::string& scope)
        -> v8::Local<v8::Value> {
    return Bindings::MintLogger(context, state, scope);
}

auto PluginManagerBridge::instance(JsRuntimeState& state, const v8::Local<v8::Context> context)
        -> v8::Local<v8::Value> {
    return Bindings::MintPluginManager(context, state);
}

void LinkedBinding::runEventLoopOnce(const v8::FunctionCallbackInfo<v8::Value>& args) {
    GuardedCallback(args, [&] {
        if (const auto* state = StateOf(args); state != nullptr) {
            (void) state->runEventLoopOnce();
        }
    });
}

void LinkedBinding::getGuardLocked(const v8::FunctionCallbackInfo<v8::Value>& args) {
    GuardedCallback(args, [&] {
        v8::Isolate* isolate = args.GetIsolate();
        if (const auto mask = CurrentGuardMask(); mask.has_value()) {
            args.GetReturnValue().Set(v8::Integer::NewFromUnsigned(isolate, *mask));
        } else {
            args.GetReturnValue().SetNull();
        }
    });
}

void LinkedBinding::setGuardLocked(const v8::FunctionCallbackInfo<v8::Value>& args) {
    GuardedCallback(args, [&] {
        v8::Isolate*     isolate = args.GetIsolate();
        const auto       context = isolate->GetCurrentContext();
        Alka::ConvertCtx cx{isolate, context};

        const Alka::Promise<Bindings::GuardSetResultDto> promise(cx);
        if (!promise.valid()) {
            return;
        }
        args.GetReturnValue().Set(Alka::toJs(cx, promise));

        const auto*      state    = StateOf(args);
        const uint32_t   families = args.Length() > 0 ? args[0]->Uint32Value(context).FromMaybe(0u) : 0u;
        const CloverBool locked   = args.Length() > 1 && args[1]->BooleanValue(isolate) ? 1 : 0;

        if (state == nullptr || !state->isAttached()) {
            (void) promise.resolve(MakeGuardSetResultDto(kGuardStatusUnavailable, CurrentGuardMask()));
            return;
        }

        auto settler = promise.settler();
        try {
            std::thread([settler = std::move(settler), families, locked]() mutable {
                const auto [status, lockedMask] = CallLoaderGuardSetLocked(families, locked);
                (void) settler.resolve(MakeGuardSetResultDto(status, lockedMask));
            }).detach();
        } catch (...) {
            (void) settler.resolve(MakeGuardSetResultDto(kGuardStatusUnavailable, CurrentGuardMask()));
        }
    });
}

void LinkedBinding::bridgeInvoke(const v8::FunctionCallbackInfo<v8::Value>& args) {
    GuardedCallback(args, [&] {
        v8::Isolate* const isolate = args.GetIsolate();
        const auto         context = isolate->GetCurrentContext();
        if (args.Length() < 2 || !args[0]->IsString() || !args[1]->IsString()) {
            isolate->ThrowException(v8::Exception::TypeError(
                    V8Str(isolate, "bridgeInvoke expects (targetPlugin: string, name: string, args?: unknown[])")));
            return;
        }
        auto br = Subsystems::SubsystemManager::getInstance().getSubsystem<Subsystems::BridgeRuntime>();
        if (!br) {
            isolate->ThrowException(v8::Exception::Error(V8Str(isolate, "BridgeRuntime is not available")));
            return;
        }

        const std::string targetPlugin = ToUtf8(isolate, args[0]);
        const std::string name         = ToUtf8(isolate, args[1]);

        bool       needsSnapshot = false;
        const auto schema        = br->lookupRendererRpcSchema(targetPlugin, name, &needsSnapshot);

        std::vector<Reflect::BridgeValue> packed;
        Reflect::BridgeAsync              asyncState;
        if (args.Length() >= 3 && args[2]->IsArray()) {
            const auto        arr = args[2].As<v8::Array>();
            const std::size_t len = arr->Length();
            packed.reserve(len);
            for (std::size_t i = 0; i < len; ++i) {
                v8::Local<v8::Value> elem;
                if (!arr->Get(context, static_cast<std::uint32_t>(i)).ToLocal(&elem)) {
                    elem = v8::Undefined(isolate);
                }
                const Reflect::TypeSchema* paramSchema =
                        schema.has_value() && i < schema->paramTypes.size() ? schema->paramTypes[i] : nullptr;
                auto converted = paramSchema != nullptr || needsSnapshot
                                         ? BridgeValueFromV8WithSchema(
                                                   isolate, context, elem, paramSchema, nullptr, needsSnapshot)
                                         : BridgeValueFromV8(isolate, context, elem, nullptr);
                if (!converted) {
                    asyncState = Reflect::BridgeAsyncState::create();
                    asyncState->reject(
                            Reflect::PrependErrorPath(std::move(converted).error(), "arg[" + std::to_string(i) + "]"));
                    break;
                }
                packed.push_back(std::move(*converted));
            }
        }

        if (!asyncState) {
            asyncState = br->invokeFromRenderer(targetPlugin, name, std::move(packed));
        }

        auto jsPromise = BridgeValueToV8(isolate, context, Reflect::BridgeValue{std::move(asyncState)});
        if (!jsPromise) {
            isolate->ThrowException(v8::Exception::Error(V8Str(isolate, jsPromise.error().message)));
            return;
        }
        args.GetReturnValue().Set(*jsPromise);
    });
}

void LinkedBinding::bridgeInvokeWire(const v8::FunctionCallbackInfo<v8::Value>& args) {
    GuardedCallback(args, [&] {
        v8::Isolate* const isolate = args.GetIsolate();
        const auto         context = isolate->GetCurrentContext();
        if (args.Length() < 3 || !args[0]->IsString() || !args[1]->IsString() ||
            (!args[2]->IsArrayBufferView() && !args[2]->IsArrayBuffer())) {
            isolate->ThrowException(v8::Exception::TypeError(V8Str(
                    isolate, "bridgeInvokeWire expects (targetPlugin: string, name: string, frame: Uint8Array)")));
            return;
        }
        const auto br = Subsystems::SubsystemManager::getInstance().getSubsystem<Subsystems::BridgeRuntime>();
        if (!br) {
            isolate->ThrowException(v8::Exception::Error(V8Str(isolate, "BridgeRuntime is not available")));
            return;
        }

        const std::string         targetPlugin = ToUtf8(isolate, args[0]);
        const std::string         name         = ToUtf8(isolate, args[1]);
        std::vector<std::uint8_t> frame;
        if (args[2]->IsArrayBufferView()) {
            const auto abv = args[2].As<v8::ArrayBufferView>();
            frame.resize(abv->ByteLength());
            if (!frame.empty()) {
                abv->CopyContents(frame.data(), frame.size());
            }
        } else {
            const auto ab    = args[2].As<v8::ArrayBuffer>();
            const auto store = ab->GetBackingStore();
            if (store && store->Data() != nullptr && ab->ByteLength() > 0) {
                const auto* ptr = static_cast<const std::uint8_t*>(store->Data());
                frame.assign(ptr, ptr + ab->ByteLength());
            }
        }

        auto asyncState = br->invokeWireFromRenderer(targetPlugin, name, std::move(frame));
        auto jsPromise  = BridgeValueToV8(isolate, context, Reflect::BridgeValue{std::move(asyncState)});
        if (!jsPromise) {
            isolate->ThrowException(v8::Exception::Error(V8Str(isolate, jsPromise.error().message)));
            return;
        }
        args.GetReturnValue().Set(*jsPromise);
    });
}

void LinkedBinding::bridgeSubscribe(const v8::FunctionCallbackInfo<v8::Value>& args) {
    GuardedCallback(args, [&] {
        v8::Isolate* const isolate = args.GetIsolate();
        if (args.Length() < 2 || !args[0]->IsString() || !args[1]->IsString()) {
            isolate->ThrowException(v8::Exception::TypeError(
                    V8Str(isolate, "bridgeSubscribe expects (targetPlugin: string, name: string)")));
            return;
        }
        const auto br = Subsystems::SubsystemManager::getInstance().getSubsystem<Subsystems::BridgeRuntime>();
        if (!br) {
            isolate->ThrowException(v8::Exception::Error(V8Str(isolate, "BridgeRuntime is not available")));
            return;
        }
        const std::string targetPlugin = ToUtf8(isolate, args[0]);
        const std::string name         = ToUtf8(isolate, args[1]);
        const auto        subId        = br->subscribeFromRenderer(targetPlugin, name);
        if (!subId) {
            isolate->ThrowException(v8::Exception::Error(V8Str(isolate, subId.error().message)));
            return;
        }
        args.GetReturnValue().Set(v8::Number::New(isolate, static_cast<double>(*subId)));
    });
}

void LinkedBinding::bridgeUnsubscribe(const v8::FunctionCallbackInfo<v8::Value>& args) {
    GuardedCallback(args, [&] {
        v8::Isolate* const isolate = args.GetIsolate();
        const auto         context = isolate->GetCurrentContext();
        if (args.Length() < 1 || !args[0]->IsNumber()) {
            args.GetReturnValue().Set(false);
            return;
        }
        const double rawId = args[0]->NumberValue(context).FromMaybe(0.0);
        if (!(rawId > 0.0)) {
            args.GetReturnValue().Set(false);
            return;
        }
        const auto br = Subsystems::SubsystemManager::getInstance().getSubsystem<Subsystems::BridgeRuntime>();
        if (!br) {
            args.GetReturnValue().Set(false);
            return;
        }
        args.GetReturnValue().Set(br->unsubscribeFromRenderer(static_cast<Bridge::BridgeHandleId>(rawId)));
    });
}

void LinkedBinding::setBridgeStreamSink(const v8::FunctionCallbackInfo<v8::Value>& args) {
    GuardedCallback(args, [&] {
        const auto* state = StateOf(args);
        const auto  br    = Subsystems::SubsystemManager::getInstance().getSubsystem<Subsystems::BridgeRuntime>();
        if (state == nullptr || !br) {
            return;
        }
        v8::Isolate* const isolate = args.GetIsolate();
        const auto         context = isolate->GetCurrentContext();
        if (args.Length() < 1 || args[0]->IsNullOrUndefined()) {
            br->clearRendererStreamSink();
            return;
        }
        if (!args[0]->IsFunction()) {
            isolate->ThrowException(
                    v8::Exception::TypeError(V8Str(isolate, "setBridgeStreamSink expects a function or null")));
            return;
        }
        auto*            cell = state->selfCell();
        Alka::ConvertCtx cx{isolate, context};
        Alka::Value      sinkFn{cx, args[0]};
        br->setRendererStreamSink(
                [cell, sink = std::move(sinkFn)](const Bridge::BridgeHandleId                         subId,
                                                 const std::span<const Bridge::Detail::StreamItemPtr> batch) mutable {
                    if (!sink.valid() || batch.empty()) {
                        return;
                    }
                    auto* const live = cell != nullptr ? cell->state.load(std::memory_order_acquire) : nullptr;
                    if (live == nullptr || !live->isAttached() || !live->isOnMainThread()) {
                        return;
                    }
                    v8::Isolate* const callIsolate = live->mIsolate;
                    if (callIsolate == nullptr) {
                        return;
                    }
                    const v8::Isolate::Scope isolateScope(callIsolate);
                    const v8::HandleScope    handleScope(callIsolate);
                    const auto               callCtx = live->mContext.Get(callIsolate);
                    const v8::Context::Scope contextScope(callCtx);
                    if (!sink.valid() || !sink.belongsTo(callIsolate)) {
                        return;
                    }
                    const auto fnVal = sink.local(callIsolate);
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
                        if (auto jsVal = BridgeValueToV8(callIsolate, callCtx, **bv); jsVal) {
                            jsItems.push_back(*jsVal);
                        }
                    }
                    if (jsItems.empty()) {
                        return;
                    }
                    const v8::TryCatch   tryCatch(callIsolate);
                    v8::Local<v8::Value> argv[2]{
                            v8::Number::New(callIsolate, static_cast<double>(subId)),
                            v8::Array::New(callIsolate, jsItems.data(), jsItems.size()),
                    };
                    (void) fnVal.As<v8::Function>()->Call(callCtx, v8::Undefined(callIsolate), 2, argv);
                });
    });
}

void LinkedBinding::bridgeGet(const v8::FunctionCallbackInfo<v8::Value>& args) {
    GuardedCallback(args, [&] {
        v8::Isolate* const isolate = args.GetIsolate();
        const auto         context = isolate->GetCurrentContext();
        if (args.Length() < 2 || !args[0]->IsString() || !args[1]->IsString()) {
            isolate->ThrowException(
                    v8::Exception::TypeError(V8Str(isolate, "bridgeGet expects (targetPlugin: string, name: string)")));
            return;
        }
        const auto br = Subsystems::SubsystemManager::getInstance().getSubsystem<Subsystems::BridgeRuntime>();
        if (!br) {
            isolate->ThrowException(v8::Exception::Error(V8Str(isolate, "BridgeRuntime is not available")));
            return;
        }
        const std::string targetPlugin = ToUtf8(isolate, args[0]);
        const std::string name         = ToUtf8(isolate, args[1]);
        const auto        val          = br->getValue("CloverCore", targetPlugin, name);
        if (!val) {
            isolate->ThrowException(v8::Exception::Error(V8Str(isolate, val.error().message)));
            return;
        }
        auto jsVal = BridgeValueToV8(isolate, context, *val);
        if (!jsVal) {
            isolate->ThrowException(v8::Exception::Error(V8Str(isolate, jsVal.error().message)));
            return;
        }
        args.GetReturnValue().Set(*jsVal);
    });
}

void LinkedBinding::inspectBridge(const v8::FunctionCallbackInfo<v8::Value>& args) {
    GuardedCallback(args, [&] {
        v8::Isolate* const isolate = args.GetIsolate();
        const auto         context = isolate->GetCurrentContext();
        const auto         out     = v8::Array::New(isolate);
        const auto         br = Subsystems::SubsystemManager::getInstance().getSubsystem<Subsystems::BridgeRuntime>();
        if (!br) {
            args.GetReturnValue().Set(out);
            return;
        }
        const auto    snapshot = br->inspect();
        std::uint32_t idx      = 0;
        for (const auto& [plugin, exposed, rpcs, streams, sharedMemories]: snapshot) {
            const auto nsObj = v8::Object::New(isolate);
            SetProperty(context, nsObj, "plugin", V8Str(isolate, plugin));

            const auto exposedArr = v8::Array::New(isolate, static_cast<int>(exposed.size()));
            for (std::size_t i = 0; i < exposed.size(); ++i) {
                const auto& [name, ownerKey, visibility] = exposed[i];
                const auto o                             = v8::Object::New(isolate);
                SetProperty(context, o, "name", V8Str(isolate, name));
                SetProperty(context, o, "ownerKey", V8Str(isolate, ownerKey));
                SetProperty(context, o, "visibility", V8Str(isolate, VisibilityName(visibility)));
                (void) exposedArr->Set(context, static_cast<std::uint32_t>(i), o);
            }
            SetProperty(context, nsObj, "exposed", exposedArr);

            const auto rpcsArr = v8::Array::New(isolate, static_cast<int>(rpcs.size()));
            for (std::size_t i = 0; i < rpcs.size(); ++i) {
                const auto& [name, ownerKey, visibility, exposure, execution, supportsWire] = rpcs[i];
                const auto o                                                                = v8::Object::New(isolate);
                SetProperty(context, o, "name", V8Str(isolate, name));
                SetProperty(context, o, "ownerKey", V8Str(isolate, ownerKey));
                SetProperty(context, o, "visibility", V8Str(isolate, VisibilityName(visibility)));
                SetProperty(context, o, "exposure", V8Str(isolate, ExposureName(exposure)));
                SetProperty(context, o, "execution", V8Str(isolate, ExecutionName(execution)));
                SetProperty(context, o, "supportsWire", v8::Boolean::New(isolate, supportsWire));
                (void) rpcsArr->Set(context, static_cast<std::uint32_t>(i), o);
            }
            SetProperty(context, nsObj, "rpcs", rpcsArr);

            const auto streamsArr = v8::Array::New(isolate, static_cast<int>(streams.size()));
            for (std::size_t i = 0; i < streams.size(); ++i) {
                const auto& [name, ownerKey, visibility, exposure, capacity, maxBatchSize, overflow, subscriberCount] =
                        streams[i];
                const auto o = v8::Object::New(isolate);
                SetProperty(context, o, "name", V8Str(isolate, name));
                SetProperty(context, o, "ownerKey", V8Str(isolate, ownerKey));
                SetProperty(context, o, "visibility", V8Str(isolate, VisibilityName(visibility)));
                SetProperty(context, o, "exposure", V8Str(isolate, ExposureName(exposure)));
                SetProperty(context, o, "capacity", v8::Number::New(isolate, static_cast<double>(capacity)));
                SetProperty(context, o, "maxBatchSize", v8::Number::New(isolate, static_cast<double>(maxBatchSize)));
                SetProperty(context, o, "overflow", V8Str(isolate, OverflowName(overflow)));
                SetProperty(
                        context, o, "subscriberCount", v8::Number::New(isolate, static_cast<double>(subscriberCount)));
                (void) streamsArr->Set(context, static_cast<std::uint32_t>(i), o);
            }
            SetProperty(context, nsObj, "streams", streamsArr);

            const auto shmArr = v8::Array::New(isolate, static_cast<int>(sharedMemories.size()));
            for (std::size_t i = 0; i < sharedMemories.size(); ++i) {
                const auto& [name, ownerKey, visibility, byteLength] = sharedMemories[i];
                const auto o                                         = v8::Object::New(isolate);
                SetProperty(context, o, "name", V8Str(isolate, name));
                SetProperty(context, o, "ownerKey", V8Str(isolate, ownerKey));
                SetProperty(context, o, "visibility", V8Str(isolate, VisibilityName(visibility)));
                SetProperty(context, o, "byteLength", v8::Number::New(isolate, static_cast<double>(byteLength)));
                (void) shmArr->Set(context, static_cast<std::uint32_t>(i), o);
            }
            SetProperty(context, nsObj, "sharedMemories", shmArr);

            (void) out->Set(context, idx++, nsObj);
        }
        args.GetReturnValue().Set(out);
    });
}

void LinkedBinding::inspectEvents(const v8::FunctionCallbackInfo<v8::Value>& args) {
    GuardedCallback(args, [&] {
        v8::Isolate* const isolate = args.GetIsolate();
        const auto         context = isolate->GetCurrentContext();
        const auto         out     = v8::Array::New(isolate);
        const auto         er = Subsystems::SubsystemManager::getInstance().getSubsystem<Subsystems::EventRuntime>();
        if (!er) {
            args.GetReturnValue().Set(out);
            return;
        }
        const auto    topics = er->topics();
        std::uint32_t idx    = 0;
        for (const auto& topic: topics) {
            const auto item = v8::Object::New(isolate);
            SetProperty(context, item, "topic", V8Str(isolate, topic));
            SetProperty(context,
                        item,
                        "listenerCount",
                        v8::Number::New(isolate, static_cast<double>(er->listenerCount(topic))));
            (void) out->Set(context, idx++, item);
        }
        args.GetReturnValue().Set(out);
    });
}

void LinkedBinding::setLogSink(const v8::FunctionCallbackInfo<v8::Value>& args) {
    GuardedCallback(args, [&] {
        auto* const state = StateOf(args);
        if (state == nullptr) {
            return;
        }
        v8::Isolate* const isolate = args.GetIsolate();
        const auto         context = isolate->GetCurrentContext();

        LogConsumerId oldId;
        {
            std::lock_guard lock(state->mMutex);
            oldId                     = state->mLogSinkConsumerId;
            state->mLogSinkConsumerId = 0;
        }
        if (oldId != 0) {
            (void) LoggerRegistry::getInstance().removeGlobalConsumer(oldId);
        }

        if (args.Length() < 1 || args[0]->IsNullOrUndefined()) {
            return;
        }
        if (!args[0]->IsFunction()) {
            isolate->ThrowException(v8::Exception::TypeError(V8Str(isolate, "setLogSink expects a function or null")));
            return;
        }
        Alka::ConvertCtx cx{isolate, context};
        Alka::Value      sinkFn{cx, args[0]};
        auto             consumer =
                std::make_shared<JsLogSinkConsumer>(state->selfCell(), state->mAlkaDispatcher, std::move(sinkFn));
        if (const auto added = LoggerRegistry::getInstance().addGlobalConsumer(std::move(consumer)); added) {
            std::lock_guard lock(state->mMutex);
            state->mLogSinkConsumerId = *added;
        }
    });
}

void LinkedBinding::getRecentLogs(const v8::FunctionCallbackInfo<v8::Value>& args) {
    GuardedCallback(args, [&] {
        v8::Isolate* const isolate = args.GetIsolate();
        const auto         context = isolate->GetCurrentContext();
        std::size_t        limit   = 200;
        if (args.Length() >= 1 && args[0]->IsNumber()) {
            const auto raw = args[0]->IntegerValue(context).FromMaybe(200);
            limit          = raw <= 0 ? 0 : static_cast<std::size_t>(raw);
        }
        const auto records = LoggerRegistry::getInstance().recentLogs(limit);
        const auto out     = v8::Array::New(isolate, static_cast<int>(records.size()));
        for (std::size_t i = 0; i < records.size(); ++i) {
            const auto& [seq, timestampMs, level, title, text, time] = records[i];
            (void) out->Set(context,
                            static_cast<std::uint32_t>(i),
                            MakeLogRecordObject(isolate, context, seq, timestampMs, level, title, text, time));
        }
        args.GetReturnValue().Set(out);
    });
}

void LinkedBinding::listLoggers(const v8::FunctionCallbackInfo<v8::Value>& args) {
    GuardedCallback(args, [&] {
        v8::Isolate* const isolate = args.GetIsolate();
        const auto         context = isolate->GetCurrentContext();
        const auto         loggers = LoggerRegistry::getInstance().loggers();
        const auto         out     = v8::Array::New(isolate, static_cast<int>(loggers.size()));
        std::uint32_t      idx     = 0;
        for (const auto& logger: loggers) {
            if (!logger) {
                continue;
            }
            const auto level = logger->minLevel();
            const auto item  = v8::Object::New(isolate);
            SetProperty(context, item, "title", V8Str(isolate, logger->title()));
            SetProperty(context, item, "minLevel", v8::Integer::New(isolate, static_cast<int>(level)));
            SetProperty(context, item, "minLevelName", V8Str(isolate, LogProtocol::LevelName(level)));
            (void) out->Set(context, idx++, item);
        }
        args.GetReturnValue().Set(out);
    });
}

void LinkedBinding::setLoggerLevel(const v8::FunctionCallbackInfo<v8::Value>& args) {
    GuardedCallback(args, [&] {
        v8::Isolate* const isolate = args.GetIsolate();
        const auto         context = isolate->GetCurrentContext();
        if (args.Length() < 2 || !args[0]->IsString() || !args[1]->IsNumber()) {
            isolate->ThrowException(
                    v8::Exception::TypeError(V8Str(isolate, "setLoggerLevel expects (title: string, level: number)")));
            return;
        }
        const std::string title    = ToUtf8(isolate, args[0]);
        const int         rawLevel = args[1]->Int32Value(context).FromMaybe(static_cast<int>(LogLevel::Info));
        if (rawLevel < static_cast<int>(LogLevel::Debug) || rawLevel > static_cast<int>(LogLevel::Fatal)) {
            isolate->ThrowException(v8::Exception::RangeError(V8Str(isolate, "Invalid log level (expected 0..4)")));
            return;
        }
        const auto level = static_cast<LogLevel>(rawLevel);
        if (title == "*") {
            for (const auto loggers = LoggerRegistry::getInstance().loggers(); const auto& logger: loggers) {
                if (logger) {
                    logger->setMinLevel(level);
                }
            }
            args.GetReturnValue().Set(v8::Boolean::New(isolate, true));
            return;
        }
        if (const auto logger = LoggerRegistry::getInstance().tryGet(title)) {
            logger->setMinLevel(level);
            args.GetReturnValue().Set(v8::Boolean::New(isolate, true));
            return;
        }
        args.GetReturnValue().Set(v8::Boolean::New(isolate, false));
    });
}

void LinkedBinding::getActiveJsUnits(const v8::FunctionCallbackInfo<v8::Value>& args) {
    GuardedCallback(args, [&] {
        const auto*        state   = StateOf(args);
        v8::Isolate* const isolate = args.GetIsolate();
        const auto         context = isolate->GetCurrentContext();
        const auto         out     = v8::Array::New(isolate);
        if (state == nullptr) {
            args.GetReturnValue().Set(out);
            return;
        }
        const auto    units = state->orderedActiveUnits();
        std::uint32_t idx   = 0;
        for (const auto& u: units) {
            const auto item = v8::Object::New(isolate);
            SetProperty(context, item, "key", V8Str(isolate, u.key));
            SetProperty(context, item, "name", V8Str(isolate, u.name));
            SetProperty(context, item, "directory", V8Str(isolate, u.directory.string()));
            SetProperty(context, item, "epoch", v8::Number::New(isolate, static_cast<double>(u.epoch)));
            if (u.format) {
                SetProperty(context, item, "format", V8Str(isolate, *u.format));
            }
            if (u.preloadPath) {
                SetProperty(context, item, "preloadPath", V8Str(isolate, u.preloadPath->string()));
            }
            if (u.rendererPath) {
                SetProperty(context, item, "rendererPath", V8Str(isolate, u.rendererPath->string()));
            }
            (void) out->Set(context, idx++, item);
        }
        args.GetReturnValue().Set(out);
    });
}

void LinkedBinding::setLifecycleHook(const v8::FunctionCallbackInfo<v8::Value>& args) {
    GuardedCallback(args, [&] {
        auto* state = StateOf(args);
        if (state == nullptr) {
            return;
        }
        std::lock_guard lock(state->mMutex);
        if (args.Length() < 1 || args[0]->IsNullOrUndefined()) {
            state->mLifecycleNotifyHook.Reset();
            return;
        }
        if (args[0]->IsFunction()) {
            state->mLifecycleNotifyHook.Reset(args.GetIsolate(), args[0].As<v8::Function>());
        }
    });
}

void LinkedBinding::setContextDecorator(const v8::FunctionCallbackInfo<v8::Value>& args) {
    GuardedCallback(args, [&] {
        auto* state = StateOf(args);
        if (state == nullptr) {
            return;
        }
        std::lock_guard lock(state->mMutex);
        if (args.Length() < 1 || args[0]->IsNullOrUndefined()) {
            state->mContextDecoratorHook.Reset();
            return;
        }
        if (args[0]->IsFunction()) {
            state->mContextDecoratorHook.Reset(args.GetIsolate(), args[0].As<v8::Function>());
        }
    });
}

void LinkedBinding::resolveCallerOwner(const v8::FunctionCallbackInfo<v8::Value>& args) {
    GuardedCallback(args, [&] {
        v8::Isolate* isolate = args.GetIsolate();
        const auto*  state   = StateOf(args);
        const auto   owner   = state != nullptr ? state->resolveCallerOwner(isolate) : std::string{"CloverCore"};
        args.GetReturnValue().Set(V8Str(isolate, owner));
    });
}

void LinkedBinding::commandsForOwner(const v8::FunctionCallbackInfo<v8::Value>& args) {
    GuardedCallback(args, [&] {
        auto* state = StateOf(args);
        if (state == nullptr) {
            return;
        }
        v8::Isolate* const isolate = args.GetIsolate();
        const auto         context = isolate->GetCurrentContext();
        const std::string  owner   = args.Length() >= 1 && args[0]->IsString() && args[0].As<v8::String>()->Length() > 0
                                             ? ToUtf8(isolate, args[0])
                                             : state->resolveCallerOwner(isolate);
        args.GetReturnValue().Set(state->scopedCommandsForOwner(context, owner));
    });
}

void LinkedBinding::registerBinding(const v8::Local<v8::Object>  exports,
                                    const v8::Local<v8::Value>   module,
                                    const v8::Local<v8::Context> context,
                                    void*                        priv) {
    try {
        (void) module;
        const auto*     cell    = static_cast<JsRuntimeState::SelfCell*>(priv);
        auto*           state   = cell != nullptr ? cell->state.load(std::memory_order_acquire) : nullptr;
        v8::Isolate*    isolate = v8::Isolate::GetCurrent();
        v8::HandleScope scope(isolate);

        SetProperty(context, exports, "version", V8Str(isolate, kCoreVersion));
        SetProperty(context, exports, "loaderVersion", V8Str(isolate, LoaderVersionString()));
        SetProperty(context, exports, "qqVersion", V8Str(isolate, QqVersionString()));
        SetProperty(context, exports, "pluginsDir", V8Str(isolate, PluginsDirString()));
        if (state == nullptr) {
            return;
        }

        std::string coreDir;
        {
            std::lock_guard lock(state->mMutex);
            coreDir = state->mCoreDir.string();
        }
        SetProperty(context, exports, "coreDir", V8Str(isolate, coreDir));
        SetProperty(context, exports, "configDir", V8Str(isolate, Host::GetConfigDirectory().string()));
        SetProperty(context, exports, "dataDir", V8Str(isolate, Host::GetDataDirectory().string()));
        SetProperty(context,
                    exports,
                    "coreConfigDir",
                    V8Str(isolate, Host::GetPluginConfigDirectory("CloverCore").string()));
        SetProperty(
                context, exports, "coreDataDir", V8Str(isolate, Host::GetPluginDataDirectory("CloverCore").string()));

        const auto external = v8::External::New(isolate, state->selfCell());
        SetProperty(context, exports, "log", MakeFn(context, &LoggerBridge::sink, external));
        SetProperty(context, exports, "createLogger", MakeFn(context, &LoggerBridge::factory, external));
        SetProperty(context, exports, "runEventLoopOnce", MakeFn(context, &LinkedBinding::runEventLoopOnce, external));
        SetProperty(context, exports, "getGuardLocked", MakeFn(context, &LinkedBinding::getGuardLocked, external));
        SetProperty(context, exports, "setGuardLocked", MakeFn(context, &LinkedBinding::setGuardLocked, external));
        SetProperty(context, exports, "bridgeInvoke", MakeFn(context, &LinkedBinding::bridgeInvoke, external));
        SetProperty(context, exports, "bridgeInvokeWire", MakeFn(context, &LinkedBinding::bridgeInvokeWire, external));
        SetProperty(context, exports, "bridgeSubscribe", MakeFn(context, &LinkedBinding::bridgeSubscribe, external));
        SetProperty(
                context, exports, "bridgeUnsubscribe", MakeFn(context, &LinkedBinding::bridgeUnsubscribe, external));
        SetProperty(context,
                    exports,
                    "setBridgeStreamSink",
                    MakeFn(context, &LinkedBinding::setBridgeStreamSink, external));
        SetProperty(context, exports, "bridgeGet", MakeFn(context, &LinkedBinding::bridgeGet, external));
        SetProperty(context, exports, "inspectBridge", MakeFn(context, &LinkedBinding::inspectBridge, external));
        SetProperty(context, exports, "inspectEvents", MakeFn(context, &LinkedBinding::inspectEvents, external));
        SetProperty(context, exports, "setLogSink", MakeFn(context, &LinkedBinding::setLogSink, external));
        SetProperty(context, exports, "getRecentLogs", MakeFn(context, &LinkedBinding::getRecentLogs, external));
        SetProperty(context, exports, "listLoggers", MakeFn(context, &LinkedBinding::listLoggers, external));
        SetProperty(context, exports, "setLoggerLevel", MakeFn(context, &LinkedBinding::setLoggerLevel, external));
        SetProperty(context, exports, "getActiveJsUnits", MakeFn(context, &LinkedBinding::getActiveJsUnits, external));
        SetProperty(context, exports, "setLifecycleHook", MakeFn(context, &LinkedBinding::setLifecycleHook, external));
        SetProperty(context,
                    exports,
                    "setContextDecorator",
                    MakeFn(context, &LinkedBinding::setContextDecorator, external));
        SetProperty(
                context, exports, "resolveCallerOwner", MakeFn(context, &LinkedBinding::resolveCallerOwner, external));
        SetProperty(context, exports, "commandsForOwner", MakeFn(context, &LinkedBinding::commandsForOwner, external));
        SetProperty(context, exports, "pluginManager", PluginManagerBridge::instance(*state, context));
    } catch (const std::exception& exception) {
        JsRuntimeState::logger().error("clovernt linked binding registration failed: {}", exception.what());
    } catch (...) {
        JsRuntimeState::logger().error("clovernt linked binding registration failed: unknown exception");
    }
}

auto Deasync::create(const JsRuntimeState& state, const v8::Local<v8::Context> context) -> v8::Local<v8::Object> {
    v8::Isolate* isolate = v8::Isolate::GetCurrent();
    const auto   ext     = v8::External::New(isolate, state.selfCell());
    const auto   deasync = v8::Object::New(isolate);
    SetProperty(context, deasync, "loopWhile", MakeFn(context, &Deasync::loopWhile, ext));
    SetProperty(context, deasync, "await", MakeFn(context, &Deasync::await, ext));
    return deasync;
}

void Deasync::loopWhile(const v8::FunctionCallbackInfo<v8::Value>& args) {
    GuardedCallback(args, [&] {
        auto* state = StateOf(args);
        if (state == nullptr || args.Length() < 1 || !args[0]->IsFunction()) {
            return;
        }
        v8::Isolate* isolate = args.GetIsolate();
        const auto   context = isolate->GetCurrentContext();
        const auto   pred    = args[0].As<v8::Function>();
        const auto   test    = [&] {
            v8::Local<v8::Value> r;
            if (pred->Call(context, context->Global(), 0, nullptr).ToLocal(&r)) {
                return r->BooleanValue(isolate);
            }
            return false;
        };
        while (test()) {
            if (!state->isAttached()) {
                isolate->ThrowException(v8::Exception::Error(V8Str(isolate, "deasync.loopWhile: JS runtime detached")));
                return;
            }
            state->tickCallback();
            if (test()) {
                if (state->runEventLoopOnce() == 0 && test()) {
                    isolate->ThrowException(v8::Exception::Error(
                            V8Str(isolate, "deasync.loopWhile: event loop has no active handles left")));
                    return;
                }
            }
        }
    });
}

void Deasync::awaitOnOk(const v8::FunctionCallbackInfo<v8::Value>& args) {
    GuardedCallback(args, [&] {
        auto* st = DataOf<AwaitState>(args);
        if (st == nullptr || st->done) {
            return;
        }
        if (args.Length() > 0) {
            st->value.Reset(args.GetIsolate(), args[0]);
        }
        st->done = true;
    });
}

void Deasync::awaitOnErr(const v8::FunctionCallbackInfo<v8::Value>& args) {
    GuardedCallback(args, [&] {
        auto* st = DataOf<AwaitState>(args);
        if (st == nullptr || st->done) {
            return;
        }
        if (args.Length() > 0) {
            st->error.Reset(args.GetIsolate(), args[0]);
        }
        st->failed = true;
        st->done   = true;
    });
}

void Deasync::await(const v8::FunctionCallbackInfo<v8::Value>& args) {
    GuardedCallback(args, [&] {
        auto* state = StateOf(args);
        if (state == nullptr) {
            return;
        }
        v8::Isolate* isolate = args.GetIsolate();
        const auto   context = isolate->GetCurrentContext();

        const auto                       st    = std::make_shared<AwaitState>();
        const auto                       ext   = state->trackManagedExternal(isolate, st);
        const v8::Local<v8::Value>       input = args.Length() > 0 ? args[0] : v8::Undefined(isolate).As<v8::Value>();
        v8::Local<v8::Promise::Resolver> resolver;
        if (!v8::Promise::Resolver::New(context).ToLocal(&resolver)) {
            return;
        }
        if (resolver->Resolve(context, input).IsNothing()) {
            return;
        }
        if (const auto promise = resolver->GetPromise(); promise->Then(context,
                                                                       MakeFn(context, &Deasync::awaitOnOk, ext),
                                                                       MakeFn(context, &Deasync::awaitOnErr, ext))
                                                                 .IsEmpty()) {
            return;
        }

        while (!st->done) {
            if (!state->isAttached()) {
                st->done = true;
                st->value.Reset();
                st->error.Reset();
                isolate->ThrowException(v8::Exception::Error(V8Str(isolate, "deasync.await: JS runtime detached")));
                return;
            }
            state->tickCallback();
            if (!st->done) {
                if (state->runEventLoopOnce() == 0 && !st->done) {
                    st->done = true;
                    st->value.Reset();
                    st->error.Reset();
                    isolate->ThrowException(v8::Exception::Error(V8Str(isolate,
                                                                       "deasync.await: promise never settled and event "
                                                                       "loop has no active handles")));
                    return;
                }
            }
        }
        if (st->failed) {
            const auto errLocal = st->error.IsEmpty() ? v8::Undefined(isolate).As<v8::Value>() : st->error.Get(isolate);
            st->error.Reset();
            st->value.Reset();
            isolate->ThrowException(errLocal);
            return;
        }
        const auto valLocal = st->value.IsEmpty() ? v8::Undefined(isolate).As<v8::Value>() : st->value.Get(isolate);
        st->value.Reset();
        st->error.Reset();
        args.GetReturnValue().Set(valLocal);
    });
}

void CloverntGlobal::install(JsRuntimeState& state) {
    v8::Isolate* isolate = state.mIsolate;
    if (isolate == nullptr) {
        return;
    }
    const v8::Isolate::Scope isolateScope(isolate);
    v8::HandleScope          handleScope(isolate);
    const auto               context = state.mContext.Get(isolate);
    v8::Context::Scope       contextScope(context);
    (void) context->Global()->Set(context, V8Str(isolate, "clovernt"), create(state, context));
}

auto CloverntGlobal::create(JsRuntimeState& state, const v8::Local<v8::Context> context) -> v8::Local<v8::Object> {
    v8::Isolate* isolate = state.mIsolate != nullptr ? state.mIsolate : v8::Isolate::GetCurrent();
    const auto   ext     = v8::External::New(isolate, state.selfCell());
    const auto   clover  = v8::Object::New(isolate);
    SetProperty(context, clover, "version", V8Str(isolate, kCoreVersion));
    SetProperty(context, clover, "loaderVersion", V8Str(isolate, LoaderVersionString()));
    SetProperty(context, clover, "qqVersion", V8Str(isolate, QqVersionString()));
    SetProperty(context, clover, "coreDir", V8Str(isolate, state.mCoreDir.string()));
    SetProperty(context, clover, "pluginsDir", V8Str(isolate, PluginsDirString()));
    SetProperty(context, clover, "env", Bindings::MintHostEnv(context, state));
    SetProperty(context, clover, "log", MakeFn(context, &LoggerBridge::factory, ext));
    (void) clover->SetNativeDataProperty(context, V8Str(isolate, "plugins"), &PluginsGetter, nullptr, ext);
    SetProperty(context, clover, "deasync", Deasync::create(state, context));
    (void) clover->SetNativeDataProperty(context, V8Str(isolate, "events"), &EventsGetter, nullptr, ext);
    (void) clover->SetNativeDataProperty(context, V8Str(isolate, "bridge"), &BridgeGetter, nullptr, ext);
    (void) clover->SetNativeDataProperty(context, V8Str(isolate, "commands"), &CommandsGetter, nullptr, ext);
    (void) clover->SetNativeDataProperty(context, V8Str(isolate, "jsHook"), &JsHookGetter, nullptr, ext);
    SetProperty(context, clover, "packet", Bindings::MintPacket(context, state));
    SetProperty(context, clover, "nt", Bindings::MintNtClient(context, state));
    if (state.mHostPlatform) {
        state.mHostPlatform->attachGlobalExtensions(isolate, context, clover);
    }
    SetProperty(context, clover, "storage", MakeFn(context, &CloverntGlobal::storage, ext));
    SetProperty(context, clover, "sqlite", MakeFn(context, &CloverntGlobal::sqlite, ext));
    SetProperty(context, clover, "config", MakeFn(context, &CloverntGlobal::config, ext));
    SetProperty(context, clover, "loadPlugin", MakeFn(context, &CloverntGlobal::load, ext));
    SetProperty(context, clover, "unloadPlugin", MakeFn(context, &CloverntGlobal::unload, ext));
    SetProperty(context, clover, "reloadPlugin", MakeFn(context, &CloverntGlobal::reload, ext));
    SetProperty(context, clover, "enablePlugin", MakeFn(context, &CloverntGlobal::enable, ext));
    SetProperty(context, clover, "disablePlugin", MakeFn(context, &CloverntGlobal::disable, ext));
    SetProperty(context, clover, "isPluginDisabled", MakeFn(context, &CloverntGlobal::isDisabled, ext));
    SetProperty(context, clover, "rescan", MakeFn(context, &CloverntGlobal::rescan, ext));
    SetProperty(context, clover, "registerLoader", MakeFn(context, &CloverntGlobal::registerLoader, ext));
    SetProperty(context, clover, "unregisterLoader", MakeFn(context, &CloverntGlobal::unregisterLoader, ext));
    return clover;
}

void PluginsGetter(v8::Local<v8::Name>, const v8::PropertyCallbackInfo<v8::Value>& info) {
    GuardedCallback(info, [&] {
        const auto* state = StateOf(info);
        if (state == nullptr) {
            info.GetReturnValue().Set(v8::Array::New(info.GetIsolate(), 0));
            return;
        }
        info.GetReturnValue().Set(state->buildPluginInfoArray(info.GetIsolate()->GetCurrentContext()));
    });
}

void EventsGetter(v8::Local<v8::Name>, const v8::PropertyCallbackInfo<v8::Value>& info) {
    GuardedCallback(info, [&] {
        auto* state = StateOf(info);
        if (state == nullptr) {
            return;
        }
        v8::Isolate* const isolate = info.GetIsolate();
        const auto         context = isolate->GetCurrentContext();
        info.GetReturnValue().Set(state->scopedEventsForOwner(context, state->resolveCallerOwner(isolate)));
    });
}

void BridgeGetter(v8::Local<v8::Name>, const v8::PropertyCallbackInfo<v8::Value>& info) {
    GuardedCallback(info, [&] {
        auto* state = StateOf(info);
        if (state == nullptr) {
            return;
        }
        v8::Isolate* const isolate = info.GetIsolate();
        const auto         context = isolate->GetCurrentContext();
        info.GetReturnValue().Set(state->scopedBridgeForOwner(context, state->resolveCallerOwner(isolate)));
    });
}

void CommandsGetter(v8::Local<v8::Name>, const v8::PropertyCallbackInfo<v8::Value>& info) {
    GuardedCallback(info, [&] {
        auto* state = StateOf(info);
        if (state == nullptr) {
            return;
        }
        v8::Isolate* const isolate = info.GetIsolate();
        const auto         context = isolate->GetCurrentContext();
        info.GetReturnValue().Set(state->scopedCommandsForOwner(context, state->resolveCallerOwner(isolate)));
    });
}

void JsHookGetter(v8::Local<v8::Name>, const v8::PropertyCallbackInfo<v8::Value>& info) {
    GuardedCallback(info, [&] {
        auto* state = StateOf(info);
        if (state == nullptr) {
            return;
        }
        v8::Isolate* const isolate = info.GetIsolate();
        const auto         context = isolate->GetCurrentContext();
        info.GetReturnValue().Set(state->scopedJsHookForOwner(context, state->resolveCallerOwner(isolate)));
    });
}

void CloverntGlobal::storage(const v8::FunctionCallbackInfo<v8::Value>& args) {
    GuardedCallback(args, [&] {
        auto* state = StateOf(args);
        if (state == nullptr) {
            return;
        }
        v8::Isolate* const   isolate = args.GetIsolate();
        const auto           context = isolate->GetCurrentContext();
        std::string          pluginName;
        v8::Local<v8::Value> optionsVal;

        if (args.Length() >= 1 && args[0]->IsString() && args[0].As<v8::String>()->Length() > 0) {
            pluginName = ToUtf8(isolate, args[0]);
            if (args.Length() >= 2 && args[1]->IsObject()) {
                optionsVal = args[1];
            }
        } else {
            pluginName = std::string(CloverNT::Plugin::Detail::LogicalNameOf(state->resolveCallerOwner(isolate)));
            if (args.Length() >= 1 && args[0]->IsObject()) {
                optionsVal = args[0];
            }
        }

        CloverNT::Storage::StorageOptions options{};
        if (!optionsVal.IsEmpty()) {
            Alka::ConvertCtx cx{isolate, context};
            const auto       parsed = Alka::fromJs<Bindings::StorageOpenOptionsDto>(cx, optionsVal);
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

        args.GetReturnValue().Set(Bindings::MintStorage(context, *state, pluginName, options));
    });
}

void CloverntGlobal::sqlite(const v8::FunctionCallbackInfo<v8::Value>& args) {
    GuardedCallback(args, [&] {
        auto* state = StateOf(args);
        if (state == nullptr) {
            return;
        }
        v8::Isolate* const isolate = args.GetIsolate();
        const auto         context = isolate->GetCurrentContext();
        const auto         pluginName =
                std::string(CloverNT::Plugin::Detail::LogicalNameOf(state->resolveCallerOwner(isolate)));
        std::string filename;
        bool        readOnly = false;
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
        args.GetReturnValue().Set(Bindings::MintSqlite(context, *state, pluginName, filename, readOnly));
    });
}

void CloverntGlobal::config(const v8::FunctionCallbackInfo<v8::Value>& args) {
    GuardedCallback(args, [&] {
        auto* state = StateOf(args);
        if (state == nullptr) {
            return;
        }
        v8::Isolate* const   isolate = args.GetIsolate();
        const auto           context = isolate->GetCurrentContext();
        std::string          pluginName;
        v8::Local<v8::Value> defaultsVal;
        if (args.Length() >= 1 && args[0]->IsString() && args[0].As<v8::String>()->Length() > 0) {
            pluginName = ToUtf8(isolate, args[0]);
            if (args.Length() >= 2) {
                defaultsVal = args[1];
            }
        } else {
            pluginName = std::string(CloverNT::Plugin::Detail::LogicalNameOf(state->resolveCallerOwner(isolate)));
            if (args.Length() >= 1 && args[0]->IsObject() && !args[0]->IsArray()) {
                defaultsVal = args[0];
            }
        }
        std::optional<Reflect::BridgeValue> defaults;
        if (!defaultsVal.IsEmpty() && defaultsVal->IsObject() && !defaultsVal->IsArray()) {
            if (auto bv = BridgeValueFromV8WithSchema(
                        isolate, context, defaultsVal, nullptr, nullptr, /*snapshotPlainObjects=*/true);
                bv) {
                defaults = std::move(*bv);
            }
        }
        args.GetReturnValue().Set(Bindings::MintConfig(context, *state, pluginName, defaults));
    });
}

void CloverntGlobal::load(const v8::FunctionCallbackInfo<v8::Value>& args) {
    GuardedCallback(args, [&] {
        if (args.Length() < 1) {
            args.GetReturnValue().Set(false);
            return;
        }
        args.GetReturnValue().Set(
                CloverNT::Plugin::PluginManager::loadPlugin(ToUtf8(args.GetIsolate(), args[0])).has_value());
    });
}

void CloverntGlobal::unload(const v8::FunctionCallbackInfo<v8::Value>& args) {
    GuardedCallback(args, [&] {
        if (args.Length() < 1) {
            args.GetReturnValue().Set(false);
            return;
        }
        args.GetReturnValue().Set(
                CloverNT::Plugin::PluginManager::unloadPlugin(ToUtf8(args.GetIsolate(), args[0])).has_value());
    });
}

void CloverntGlobal::reload(const v8::FunctionCallbackInfo<v8::Value>& args) {
    GuardedCallback(args, [&] {
        if (args.Length() < 1) {
            args.GetReturnValue().Set(false);
            return;
        }
        args.GetReturnValue().Set(
                CloverNT::Plugin::PluginManager::reloadPlugin(ToUtf8(args.GetIsolate(), args[0])).has_value());
    });
}

void CloverntGlobal::enable(const v8::FunctionCallbackInfo<v8::Value>& args) {
    GuardedCallback(args, [&] {
        if (args.Length() < 1) {
            args.GetReturnValue().Set(false);
            return;
        }
        args.GetReturnValue().Set(
                CloverNT::Plugin::PluginManager::enablePlugin(ToUtf8(args.GetIsolate(), args[0])).has_value());
    });
}

void CloverntGlobal::disable(const v8::FunctionCallbackInfo<v8::Value>& args) {
    GuardedCallback(args, [&] {
        if (args.Length() < 1) {
            args.GetReturnValue().Set(false);
            return;
        }
        args.GetReturnValue().Set(
                CloverNT::Plugin::PluginManager::disablePlugin(ToUtf8(args.GetIsolate(), args[0])).has_value());
    });
}

void CloverntGlobal::isDisabled(const v8::FunctionCallbackInfo<v8::Value>& args) {
    GuardedCallback(args, [&] {
        if (args.Length() < 1) {
            args.GetReturnValue().Set(false);
            return;
        }
        args.GetReturnValue().Set(
                CloverNT::Plugin::PluginManager::isPluginDisabled(ToUtf8(args.GetIsolate(), args[0])));
    });
}

void CloverntGlobal::rescan(const v8::FunctionCallbackInfo<v8::Value>& args) {
    GuardedCallback(args, [&] {
        v8::Isolate* isolate = args.GetIsolate();
        const auto   result  = CloverNT::Plugin::PluginManager::rescan();
        args.GetReturnValue().Set(v8::Number::New(isolate, result ? static_cast<double>(result.value()) : 0.0));
    });
}

void CloverntGlobal::registerLoader(const v8::FunctionCallbackInfo<v8::Value>& args) {
    GuardedCallback(args, [&] {
        auto* state = StateOf(args);
        if (state == nullptr || args.Length() < 1 || !args[0]->IsObject()) {
            args.GetReturnValue().Set(false);
            return;
        }
        v8::Isolate*     isolate = args.GetIsolate();
        const auto       context = isolate->GetCurrentContext();
        Alka::ConvertCtx cx{isolate, context};
        const auto       parsed = Alka::fromJs<Bindings::PluginLoaderConfigDto>(cx, args[0]);
        if (!parsed || parsed->id.empty()) {
            args.GetReturnValue().Set(false);
            return;
        }
        if (!state->registerLoaderCallbacks(parsed->id, *parsed)) {
            args.GetReturnValue().Set(false);
            return;
        }
        if (const auto result = CloverNT::Plugin::PluginManager::registerLoader(
                    std::make_shared<JsPluginLoader>(state->selfCell(), parsed->id));
            !result) {
            state->unregisterLoaderCallbacks(parsed->id);
            args.GetReturnValue().Set(false);
            return;
        }
        args.GetReturnValue().Set(true);
    });
}

void CloverntGlobal::unregisterLoader(const v8::FunctionCallbackInfo<v8::Value>& args) {
    GuardedCallback(args, [&] {
        auto* state = StateOf(args);
        if (state == nullptr || args.Length() < 1 || !args[0]->IsString()) {
            args.GetReturnValue().Set(false);
            return;
        }
        const std::string id     = ToUtf8(args.GetIsolate(), args[0]);
        const auto        result = CloverNT::Plugin::PluginManager::unregisterLoader(id);
        if (result) {
            state->unregisterLoaderCallbacks(id);
        }
        args.GetReturnValue().Set(result.has_value());
    });
}

} // namespace CloverNT::Core::JsHost
