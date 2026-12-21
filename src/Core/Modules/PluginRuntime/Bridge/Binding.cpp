#include <CloverNT/API/HostEnv.hpp>
#include <CloverNT/API/Logger.hpp>
#include <CloverNT/API/Nt/Packet.hpp>
#include <CloverNT/API/Plugin/JsPlugin.hpp>
#include <CloverNT/API/Plugin/PluginManager.hpp>
#include <CloverNT/Core/Bindings/Registry.hpp>
#include <CloverNT/Core/Modules/BridgeRuntime.hpp>
#include <CloverNT/Core/Modules/EventRuntime.hpp>
#include <CloverNT/Core/Modules/Manager.hpp>
#include <CloverNT/Core/Modules/PluginRuntime/Bridge/Binding.hpp>
#include <CloverNT/Core/Modules/PluginRuntime/Bridge/ReflectBridge.hpp>
#include <CloverNT/Core/PluginOwner.hpp>
#include <CloverNT/Core/Storage/StorageJson.hpp>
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

namespace CloverNT::Core::Modules::bridge {

namespace {
    constexpr std::string_view kCoreVersion{CLOVERNT_VERSION_FULL};
    constexpr std::int32_t     kGuardStatusSymbolMissing = -1;
    constexpr std::int32_t     kGuardStatusUnavailable   = 8;

    using CloverGuardSetLockedFn = std::int32_t(CloverNT_KERNEL_CALL*)(std::uint32_t families, CloverBool locked);

    struct GuardCallOutcome {
        std::int32_t                 status{kGuardStatusUnavailable};
        std::optional<std::uint32_t> lockedMask;
    };

    [[nodiscard]] auto currentGuardMask() noexcept -> std::optional<std::uint32_t> {
        if (!Nt::guardAvailable()) {
            return std::nullopt;
        }
        return Nt::lockedFamilies();
    }

    [[nodiscard]] auto resolveGuardSetLocked() noexcept -> CloverGuardSetLockedFn {
        static std::atomic<CloverGuardSetLockedFn> cached{nullptr};
        if (auto* fn = cached.load(std::memory_order_acquire); fn != nullptr) {
            return fn;
        }
        auto* fn = reinterpret_cast<CloverGuardSetLockedFn>(Nt::Detail::resolveLoaderSymbol("CloverSetLocked"));
        if (fn != nullptr) {
            cached.store(fn, std::memory_order_release);
        }
        return fn;
    }

    CLOVER_GUARD_NOINLINE auto callLoaderGuardSetLocked(const std::uint32_t families, const CloverBool locked) noexcept
            -> GuardCallOutcome {
        const auto fn = resolveGuardSetLocked();
        if (fn == nullptr) {
            return {.status = kGuardStatusSymbolMissing, .lockedMask = currentGuardMask()};
        }
        const std::int32_t status = fn(families, locked);
        return {.status = status, .lockedMask = currentGuardMask()};
    }

    [[nodiscard]] auto makeGuardSetResultDto(const std::int32_t                  status,
                                             const std::optional<std::uint32_t>& lockedMask) noexcept
            -> GuardSetResultDto {
        GuardSetResultDto dto{.status = status, .lockedMask = nullptr};
        if (lockedMask.has_value()) {
            dto.lockedMask = *lockedMask;
        }
        return dto;
    }

    std::string loaderVersionString() {
        return std::string{Runtime::Kernel::selfVersion()};
    }

    std::string qqVersionString() {
        return std::string{Runtime::Kernel::qqVersion()};
    }

    std::string pluginsDirString() {
        return std::string{Runtime::Kernel::pluginsDir()};
    }

    void noopFn(const v8::FunctionCallbackInfo<v8::Value>&) {}

    void returnNoopCleanup(const v8::FunctionCallbackInfo<v8::Value>& args) {
        guardedCallback(args,
                        [&] { args.GetReturnValue().Set(makeNoopCleanupFn(args.GetIsolate()->GetCurrentContext())); });
    }

    void returnEmptyArray(const v8::FunctionCallbackInfo<v8::Value>& args) {
        guardedCallback(args, [&] { args.GetReturnValue().Set(v8::Array::New(args.GetIsolate(), 0)); });
    }

    void returnZero(const v8::FunctionCallbackInfo<v8::Value>& args) {
        guardedCallback(args, [&] { args.GetReturnValue().Set(v8::Integer::New(args.GetIsolate(), 0)); });
    }
} // namespace

auto makeNoopCleanupFn(const v8::Local<v8::Context> context) -> v8::Local<v8::Function> {
    v8::Isolate* isolate = v8::Isolate::GetCurrent();
    return makeFn(context, &noopFn, v8::Undefined(isolate));
}

auto makeHeadlessIpcStub(const v8::Local<v8::Context> context) -> v8::Local<v8::Object> {
    v8::Isolate* isolate = v8::Isolate::GetCurrent();
    const auto   undef   = v8::Undefined(isolate);
    const auto   ipc     = v8::Object::New(isolate);
    setProp(context, ipc, "intercept", makeFn(context, &returnNoopCleanup, undef));
    setProp(context, ipc, "onPush", makeFn(context, &returnNoopCleanup, undef));
    return ipc;
}

auto makeHeadlessWindowsStub(const v8::Local<v8::Context> context) -> v8::Local<v8::Object> {
    v8::Isolate* isolate = v8::Isolate::GetCurrent();
    const auto   undef   = v8::Undefined(isolate);
    const auto   wins    = v8::Object::New(isolate);
    setProp(context, wins, "list", makeFn(context, &returnEmptyArray, undef));
    setProp(context, wins, "reload", makeFn(context, &returnZero, undef));
    setProp(context, wins, "onBeforeCreate", makeFn(context, &returnNoopCleanup, undef));
    setProp(context, wins, "onCreated", makeFn(context, &returnNoopCleanup, undef));
    return wins;
}

void Logger::factory(const v8::FunctionCallbackInfo<v8::Value>& args) {
    guardedCallback(args, [&] {
        if (auto* state = stateOf(args); state != nullptr) {
            v8::Isolate*      isolate = args.GetIsolate();
            const std::string scope   = args.Length() > 0 ? toUtf8(isolate, args[0]) : std::string{};
            args.GetReturnValue().Set(create(*state, isolate->GetCurrentContext(), scope));
        }
    });
}

void Logger::sink(const v8::FunctionCallbackInfo<v8::Value>& args) {
    guardedCallback(args, [&] {
        auto* state = stateOf(args);
        if (state == nullptr) {
            return;
        }
        v8::Isolate* isolate = args.GetIsolate();
        const auto   context = isolate->GetCurrentContext();
        const int level = args.Length() > 0 ? args[0]->Int32Value(context).FromMaybe(static_cast<int>(LogLevel::Info))
                                            : static_cast<int>(LogLevel::Info);
        const std::string scope   = args.Length() > 1 ? toUtf8(isolate, args[1]) : std::string{};
        const std::string message = args.Length() > 2 ? toUtf8(isolate, args[2]) : std::string{};
        state->resolveLogger(scope)->log(static_cast<LogLevel>(level), message);
    });
}

auto Logger::create(JsRuntime::State& state, const v8::Local<v8::Context> context, const std::string& scope)
        -> v8::Local<v8::Value> {
    return mintLogger(context, state, scope);
}

auto PluginManager::instance(JsRuntime::State& state, const v8::Local<v8::Context> context) -> v8::Local<v8::Value> {
    return mintPluginManager(context, state);
}

void LinkedBinding::runEventLoopOnce(const v8::FunctionCallbackInfo<v8::Value>& args) {
    guardedCallback(args, [&] {
        if (const auto* state = stateOf(args); state != nullptr) {
            (void) state->runEventLoopOnce();
        }
    });
}

void LinkedBinding::getGuardLocked(const v8::FunctionCallbackInfo<v8::Value>& args) {
    guardedCallback(args, [&] {
        v8::Isolate* isolate = args.GetIsolate();
        if (const auto mask = currentGuardMask(); mask.has_value()) {
            args.GetReturnValue().Set(v8::Integer::NewFromUnsigned(isolate, *mask));
        } else {
            args.GetReturnValue().SetNull();
        }
    });
}

void LinkedBinding::setGuardLocked(const v8::FunctionCallbackInfo<v8::Value>& args) {
    guardedCallback(args, [&] {
        v8::Isolate*     isolate = args.GetIsolate();
        const auto       context = isolate->GetCurrentContext();
        Alka::ConvertCtx cx{isolate, context};

        const Alka::Promise<GuardSetResultDto> promise(cx);
        if (!promise.valid()) {
            return;
        }
        args.GetReturnValue().Set(Alka::toJs(cx, promise));

        const auto*      state    = stateOf(args);
        const uint32_t   families = args.Length() > 0 ? args[0]->Uint32Value(context).FromMaybe(0u) : 0u;
        const CloverBool locked   = args.Length() > 1 && args[1]->BooleanValue(isolate) ? 1 : 0;

        if (state == nullptr || !state->isAttached()) {
            (void) promise.resolve(makeGuardSetResultDto(kGuardStatusUnavailable, currentGuardMask()));
            return;
        }

        auto settler = promise.settler();
        try {
            std::thread([settler = std::move(settler), families, locked]() mutable {
                const auto [status, lockedMask] = callLoaderGuardSetLocked(families, locked);
                (void) settler.resolve(makeGuardSetResultDto(status, lockedMask));
            }).detach();
        } catch (...) {
            (void) settler.resolve(makeGuardSetResultDto(kGuardStatusUnavailable, currentGuardMask()));
        }
    });
}

void LinkedBinding::bridgeInvoke(const v8::FunctionCallbackInfo<v8::Value>& args) {
    guardedCallback(args, [&] {
        v8::Isolate* const isolate = args.GetIsolate();
        const auto         context = isolate->GetCurrentContext();
        if (args.Length() < 2 || !args[0]->IsString() || !args[1]->IsString()) {
            isolate->ThrowException(v8::Exception::TypeError(
                    v8Str(isolate, "bridgeInvoke expects (targetPlugin: string, name: string, args?: unknown[])")));
            return;
        }
        auto br = Manager::getInstance().getModule<BridgeRuntime>();
        if (!br) {
            isolate->ThrowException(v8::Exception::Error(v8Str(isolate, "BridgeRuntime is not available")));
            return;
        }

        const std::string targetPlugin = toUtf8(isolate, args[0]);
        const std::string name         = toUtf8(isolate, args[1]);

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
                        schema != nullptr && i < schema->paramTypes.size() ? schema->paramTypes[i] : nullptr;
                auto converted = paramSchema != nullptr || needsSnapshot
                                         ? bridgeValueFromV8WithSchema(
                                                   isolate, context, elem, paramSchema, nullptr, needsSnapshot)
                                         : bridgeValueFromV8(isolate, context, elem, nullptr);
                if (!converted) {
                    asyncState = Reflect::BridgeAsyncState::create();
                    asyncState->reject(
                            Reflect::prependErrorPath(std::move(converted).error(), "arg[" + std::to_string(i) + "]"));
                    break;
                }
                packed.push_back(std::move(*converted));
            }
        }

        if (!asyncState) {
            asyncState = br->invokeFromRenderer(targetPlugin, name, std::move(packed));
        }

        auto jsPromise = bridgeValueToV8(isolate, context, Reflect::BridgeValue{std::move(asyncState)});
        if (!jsPromise) {
            isolate->ThrowException(v8::Exception::Error(v8Str(isolate, jsPromise.error().message)));
            return;
        }
        args.GetReturnValue().Set(*jsPromise);
    });
}

void LinkedBinding::bridgeInvokeWire(const v8::FunctionCallbackInfo<v8::Value>& args) {
    guardedCallback(args, [&] {
        v8::Isolate* const isolate = args.GetIsolate();
        const auto         context = isolate->GetCurrentContext();
        if (args.Length() < 3 || !args[0]->IsString() || !args[1]->IsString() ||
            (!args[2]->IsArrayBufferView() && !args[2]->IsArrayBuffer())) {
            isolate->ThrowException(v8::Exception::TypeError(v8Str(
                    isolate, "bridgeInvokeWire expects (targetPlugin: string, name: string, frame: Uint8Array)")));
            return;
        }
        const auto br = Manager::getInstance().getModule<BridgeRuntime>();
        if (!br) {
            isolate->ThrowException(v8::Exception::Error(v8Str(isolate, "BridgeRuntime is not available")));
            return;
        }

        const std::string         targetPlugin = toUtf8(isolate, args[0]);
        const std::string         name         = toUtf8(isolate, args[1]);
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
        auto jsPromise  = bridgeValueToV8(isolate, context, Reflect::BridgeValue{std::move(asyncState)});
        if (!jsPromise) {
            isolate->ThrowException(v8::Exception::Error(v8Str(isolate, jsPromise.error().message)));
            return;
        }
        args.GetReturnValue().Set(*jsPromise);
    });
}

void LinkedBinding::bridgeSubscribe(const v8::FunctionCallbackInfo<v8::Value>& args) {
    guardedCallback(args, [&] {
        v8::Isolate* const isolate = args.GetIsolate();
        if (args.Length() < 2 || !args[0]->IsString() || !args[1]->IsString()) {
            isolate->ThrowException(v8::Exception::TypeError(
                    v8Str(isolate, "bridgeSubscribe expects (targetPlugin: string, name: string)")));
            return;
        }
        const auto br = Manager::getInstance().getModule<BridgeRuntime>();
        if (!br) {
            isolate->ThrowException(v8::Exception::Error(v8Str(isolate, "BridgeRuntime is not available")));
            return;
        }
        const std::string targetPlugin = toUtf8(isolate, args[0]);
        const std::string name         = toUtf8(isolate, args[1]);
        const auto        subId        = br->subscribeFromRenderer(targetPlugin, name);
        if (!subId) {
            isolate->ThrowException(v8::Exception::Error(v8Str(isolate, subId.error().message)));
            return;
        }
        args.GetReturnValue().Set(v8::Number::New(isolate, static_cast<double>(*subId)));
    });
}

void LinkedBinding::bridgeUnsubscribe(const v8::FunctionCallbackInfo<v8::Value>& args) {
    guardedCallback(args, [&] {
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
        const auto br = Manager::getInstance().getModule<BridgeRuntime>();
        if (!br) {
            args.GetReturnValue().Set(false);
            return;
        }
        args.GetReturnValue().Set(br->unsubscribeFromRenderer(static_cast<Bridge::BridgeHandleId>(rawId)));
    });
}

void LinkedBinding::setBridgeStreamSink(const v8::FunctionCallbackInfo<v8::Value>& args) {
    guardedCallback(args, [&] {
        const auto* state = stateOf(args);
        const auto  br    = Manager::getInstance().getModule<BridgeRuntime>();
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
                    v8::Exception::TypeError(v8Str(isolate, "setBridgeStreamSink expects a function or null")));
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
                        if (auto jsVal = bridgeValueToV8(callIsolate, callCtx, **bv); jsVal) {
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

namespace {

    [[nodiscard]] constexpr auto visibilityName(const Bridge::Visibility v) noexcept -> std::string_view {
        return v == Bridge::Visibility::Public ? "public" : "private";
    }

    [[nodiscard]] constexpr auto exposureName(const Bridge::Exposure e) noexcept -> std::string_view {
        return e == Bridge::Exposure::Renderer ? "renderer" : "main";
    }

    [[nodiscard]] constexpr auto executionName(const Bridge::ExecutionPolicy p) noexcept -> std::string_view {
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

    [[nodiscard]] constexpr auto overflowName(const Bridge::OverflowPolicy p) noexcept -> std::string_view {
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

    [[nodiscard]] auto makeLogRecordObject(v8::Isolate* const              isolate,
                                           const v8::Local<v8::Context>    context,
                                           const std::uint64_t             seq,
                                           const std::int64_t              timestampMs,
                                           const LogLevel                  level,
                                           const std::string_view          title,
                                           const std::string_view          text,
                                           const Utils::System::TimeWithMs time) -> v8::Local<v8::Object> {
        const auto item = v8::Object::New(isolate);
        setProp(context, item, "seq", v8::Number::New(isolate, static_cast<double>(seq)));
        setProp(context, item, "timestampMs", v8::Number::New(isolate, static_cast<double>(timestampMs)));
        setProp(context, item, "time", v8Str(isolate, LogProtocol::formatTimestamp(time)));
        setProp(context, item, "level", v8::Integer::New(isolate, static_cast<int>(level)));
        setProp(context, item, "levelName", v8Str(isolate, LogProtocol::levelName(level)));
        setProp(context, item, "title", v8Str(isolate, title));
        setProp(context, item, "text", v8Str(isolate, text));
        return item;
    }

    class JsLogSinkConsumer final : public LogConsumer {
    public:
        JsLogSinkConsumer(JsRuntime::State::SelfCell* cell, Alka::Dispatcher dispatcher, Alka::Value sink)
            : mCell(cell), mDispatcher(std::move(dispatcher)), mSink(std::make_shared<Alka::Value>(std::move(sink))) {}

        void consume(LogMessage const& message, std::string_view, std::string_view) override {
            auto* const live = mCell != nullptr ? mCell->state.load(std::memory_order_acquire) : nullptr;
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
                auto* const current = cell != nullptr ? cell->state.load(std::memory_order_acquire) : nullptr;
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
                        makeLogRecordObject(callIsolate, callCtx, seq, nowMs, msg.level, msg.title, msg.text, msg.time),
                };
                (void) fnVal.As<v8::Function>()->Call(callCtx, v8::Undefined(callIsolate), 1, argv);
            });
        }

    private:
        JsRuntime::State::SelfCell*  mCell{};
        Alka::Dispatcher             mDispatcher;
        std::shared_ptr<Alka::Value> mSink;
        std::atomic<std::uint64_t>   mSeq{1};
    };

} // namespace

void LinkedBinding::bridgeGet(const v8::FunctionCallbackInfo<v8::Value>& args) {
    guardedCallback(args, [&] {
        v8::Isolate* const isolate = args.GetIsolate();
        const auto         context = isolate->GetCurrentContext();
        if (args.Length() < 2 || !args[0]->IsString() || !args[1]->IsString()) {
            isolate->ThrowException(
                    v8::Exception::TypeError(v8Str(isolate, "bridgeGet expects (targetPlugin: string, name: string)")));
            return;
        }
        const auto br = Manager::getInstance().getModule<BridgeRuntime>();
        if (!br) {
            isolate->ThrowException(v8::Exception::Error(v8Str(isolate, "BridgeRuntime is not available")));
            return;
        }
        const std::string targetPlugin = toUtf8(isolate, args[0]);
        const std::string name         = toUtf8(isolate, args[1]);
        const auto        val          = br->getValue("CloverCore", targetPlugin, name);
        if (!val) {
            isolate->ThrowException(v8::Exception::Error(v8Str(isolate, val.error().message)));
            return;
        }
        auto jsVal = bridgeValueToV8(isolate, context, *val);
        if (!jsVal) {
            isolate->ThrowException(v8::Exception::Error(v8Str(isolate, jsVal.error().message)));
            return;
        }
        args.GetReturnValue().Set(*jsVal);
    });
}

void LinkedBinding::inspectBridge(const v8::FunctionCallbackInfo<v8::Value>& args) {
    guardedCallback(args, [&] {
        v8::Isolate* const isolate = args.GetIsolate();
        const auto         context = isolate->GetCurrentContext();
        const auto         out     = v8::Array::New(isolate);
        const auto         br      = Manager::getInstance().getModule<BridgeRuntime>();
        if (!br) {
            args.GetReturnValue().Set(out);
            return;
        }
        const auto    snapshot = br->inspect();
        std::uint32_t idx      = 0;
        for (const auto& ns: snapshot) {
            const auto nsObj = v8::Object::New(isolate);
            setProp(context, nsObj, "plugin", v8Str(isolate, ns.plugin));

            const auto exposedArr = v8::Array::New(isolate, static_cast<int>(ns.exposed.size()));
            for (std::size_t i = 0; i < ns.exposed.size(); ++i) {
                const auto& e = ns.exposed[i];
                const auto  o = v8::Object::New(isolate);
                setProp(context, o, "name", v8Str(isolate, e.name));
                setProp(context, o, "ownerKey", v8Str(isolate, e.ownerKey));
                setProp(context, o, "visibility", v8Str(isolate, visibilityName(e.visibility)));
                (void) exposedArr->Set(context, static_cast<std::uint32_t>(i), o);
            }
            setProp(context, nsObj, "exposed", exposedArr);

            const auto rpcsArr = v8::Array::New(isolate, static_cast<int>(ns.rpcs.size()));
            for (std::size_t i = 0; i < ns.rpcs.size(); ++i) {
                const auto& r = ns.rpcs[i];
                const auto  o = v8::Object::New(isolate);
                setProp(context, o, "name", v8Str(isolate, r.name));
                setProp(context, o, "ownerKey", v8Str(isolate, r.ownerKey));
                setProp(context, o, "visibility", v8Str(isolate, visibilityName(r.visibility)));
                setProp(context, o, "exposure", v8Str(isolate, exposureName(r.exposure)));
                setProp(context, o, "execution", v8Str(isolate, executionName(r.execution)));
                setProp(context, o, "supportsWire", v8::Boolean::New(isolate, r.supportsWire));
                (void) rpcsArr->Set(context, static_cast<std::uint32_t>(i), o);
            }
            setProp(context, nsObj, "rpcs", rpcsArr);

            const auto streamsArr = v8::Array::New(isolate, static_cast<int>(ns.streams.size()));
            for (std::size_t i = 0; i < ns.streams.size(); ++i) {
                const auto& s = ns.streams[i];
                const auto  o = v8::Object::New(isolate);
                setProp(context, o, "name", v8Str(isolate, s.name));
                setProp(context, o, "ownerKey", v8Str(isolate, s.ownerKey));
                setProp(context, o, "visibility", v8Str(isolate, visibilityName(s.visibility)));
                setProp(context, o, "exposure", v8Str(isolate, exposureName(s.exposure)));
                setProp(context, o, "capacity", v8::Number::New(isolate, static_cast<double>(s.capacity)));
                setProp(context, o, "maxBatchSize", v8::Number::New(isolate, static_cast<double>(s.maxBatchSize)));
                setProp(context, o, "overflow", v8Str(isolate, overflowName(s.overflow)));
                setProp(context,
                        o,
                        "subscriberCount",
                        v8::Number::New(isolate, static_cast<double>(s.subscriberCount)));
                (void) streamsArr->Set(context, static_cast<std::uint32_t>(i), o);
            }
            setProp(context, nsObj, "streams", streamsArr);

            const auto shmArr = v8::Array::New(isolate, static_cast<int>(ns.sharedMemories.size()));
            for (std::size_t i = 0; i < ns.sharedMemories.size(); ++i) {
                const auto& m = ns.sharedMemories[i];
                const auto  o = v8::Object::New(isolate);
                setProp(context, o, "name", v8Str(isolate, m.name));
                setProp(context, o, "ownerKey", v8Str(isolate, m.ownerKey));
                setProp(context, o, "visibility", v8Str(isolate, visibilityName(m.visibility)));
                setProp(context, o, "byteLength", v8::Number::New(isolate, static_cast<double>(m.byteLength)));
                (void) shmArr->Set(context, static_cast<std::uint32_t>(i), o);
            }
            setProp(context, nsObj, "sharedMemories", shmArr);

            (void) out->Set(context, idx++, nsObj);
        }
        args.GetReturnValue().Set(out);
    });
}

void LinkedBinding::inspectEvents(const v8::FunctionCallbackInfo<v8::Value>& args) {
    guardedCallback(args, [&] {
        v8::Isolate* const isolate = args.GetIsolate();
        const auto         context = isolate->GetCurrentContext();
        const auto         out     = v8::Array::New(isolate);
        const auto         er      = Manager::getInstance().getModule<EventRuntime>();
        if (!er) {
            args.GetReturnValue().Set(out);
            return;
        }
        const auto    topics = er->topics();
        std::uint32_t idx    = 0;
        for (const auto& topic: topics) {
            const auto item = v8::Object::New(isolate);
            setProp(context, item, "topic", v8Str(isolate, topic));
            setProp(context,
                    item,
                    "listenerCount",
                    v8::Number::New(isolate, static_cast<double>(er->listenerCount(topic))));
            (void) out->Set(context, idx++, item);
        }
        args.GetReturnValue().Set(out);
    });
}

void LinkedBinding::setLogSink(const v8::FunctionCallbackInfo<v8::Value>& args) {
    guardedCallback(args, [&] {
        auto* const state = stateOf(args);
        if (state == nullptr) {
            return;
        }
        v8::Isolate* const isolate = args.GetIsolate();
        const auto         context = isolate->GetCurrentContext();

        LogConsumerId oldId = 0;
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
            isolate->ThrowException(v8::Exception::TypeError(v8Str(isolate, "setLogSink expects a function or null")));
            return;
        }
        Alka::ConvertCtx cx{isolate, context};
        Alka::Value      sinkFn{cx, args[0]};
        auto             consumer =
                std::make_shared<JsLogSinkConsumer>(state->selfCell(), state->mAlkaDispatcher, std::move(sinkFn));
        if (auto added = LoggerRegistry::getInstance().addGlobalConsumer(std::move(consumer)); added) {
            std::lock_guard lock(state->mMutex);
            state->mLogSinkConsumerId = *added;
        }
    });
}

void LinkedBinding::getRecentLogs(const v8::FunctionCallbackInfo<v8::Value>& args) {
    guardedCallback(args, [&] {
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
            const auto& r = records[i];
            (void) out->Set(
                    context,
                    static_cast<std::uint32_t>(i),
                    makeLogRecordObject(isolate, context, r.seq, r.timestampMs, r.level, r.title, r.text, r.time));
        }
        args.GetReturnValue().Set(out);
    });
}

void LinkedBinding::listLoggers(const v8::FunctionCallbackInfo<v8::Value>& args) {
    guardedCallback(args, [&] {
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
            setProp(context, item, "title", v8Str(isolate, logger->title()));
            setProp(context, item, "minLevel", v8::Integer::New(isolate, static_cast<int>(level)));
            setProp(context, item, "minLevelName", v8Str(isolate, LogProtocol::levelName(level)));
            (void) out->Set(context, idx++, item);
        }
        args.GetReturnValue().Set(out);
    });
}

void LinkedBinding::setLoggerLevel(const v8::FunctionCallbackInfo<v8::Value>& args) {
    guardedCallback(args, [&] {
        v8::Isolate* const isolate = args.GetIsolate();
        const auto         context = isolate->GetCurrentContext();
        if (args.Length() < 2 || !args[0]->IsString() || !args[1]->IsNumber()) {
            isolate->ThrowException(
                    v8::Exception::TypeError(v8Str(isolate, "setLoggerLevel expects (title: string, level: number)")));
            return;
        }
        const std::string title    = toUtf8(isolate, args[0]);
        const int         rawLevel = args[1]->Int32Value(context).FromMaybe(static_cast<int>(LogLevel::Info));
        if (rawLevel < static_cast<int>(LogLevel::Debug) || rawLevel > static_cast<int>(LogLevel::Fatal)) {
            isolate->ThrowException(v8::Exception::RangeError(v8Str(isolate, "Invalid log level (expected 0..4)")));
            return;
        }
        const auto level = static_cast<LogLevel>(rawLevel);
        if (title == "*") {
            const auto loggers = LoggerRegistry::getInstance().loggers();
            for (const auto& logger: loggers) {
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
    guardedCallback(args, [&] {
        const auto*        state   = stateOf(args);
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
            setProp(context, item, "key", v8Str(isolate, u.key));
            setProp(context, item, "name", v8Str(isolate, u.name));
            setProp(context, item, "directory", v8Str(isolate, u.directory.string()));
            setProp(context, item, "epoch", v8::Number::New(isolate, static_cast<double>(u.epoch)));
            if (u.format) {
                setProp(context, item, "format", v8Str(isolate, *u.format));
            }
            if (u.preloadPath) {
                setProp(context, item, "preloadPath", v8Str(isolate, u.preloadPath->string()));
            }
            if (u.rendererPath) {
                setProp(context, item, "rendererPath", v8Str(isolate, u.rendererPath->string()));
            }
            (void) out->Set(context, idx++, item);
        }
        args.GetReturnValue().Set(out);
    });
}

void LinkedBinding::setLifecycleHook(const v8::FunctionCallbackInfo<v8::Value>& args) {
    guardedCallback(args, [&] {
        auto* state = stateOf(args);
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
    guardedCallback(args, [&] {
        auto* state = stateOf(args);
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
    guardedCallback(args, [&] {
        v8::Isolate* isolate = args.GetIsolate();
        const auto*  state   = stateOf(args);
        const auto   owner   = state != nullptr ? state->resolveCallerOwner(isolate) : std::string{"CloverCore"};
        args.GetReturnValue().Set(v8Str(isolate, owner));
    });
}

void LinkedBinding::registerBinding(const v8::Local<v8::Object>  exports,
                                    const v8::Local<v8::Value>   module,
                                    const v8::Local<v8::Context> context,
                                    void*                        priv) {
    try {
        (void) module;
        const auto*     cell    = static_cast<JsRuntime::State::SelfCell*>(priv);
        auto*           state   = cell != nullptr ? cell->state.load(std::memory_order_acquire) : nullptr;
        v8::Isolate*    isolate = v8::Isolate::GetCurrent();
        v8::HandleScope scope(isolate);

        setProp(context, exports, "version", v8Str(isolate, kCoreVersion));
        setProp(context, exports, "loaderVersion", v8Str(isolate, loaderVersionString()));
        setProp(context, exports, "qqVersion", v8Str(isolate, qqVersionString()));
        setProp(context, exports, "pluginsDir", v8Str(isolate, pluginsDirString()));
        if (state == nullptr) {
            return;
        }

        std::string coreDir;
        {
            std::lock_guard lock(state->mMutex);
            coreDir = state->mCoreDir.string();
        }
        setProp(context, exports, "coreDir", v8Str(isolate, coreDir));
        setProp(context, exports, "configDir", v8Str(isolate, Host::configDirectory().string()));
        setProp(context, exports, "dataDir", v8Str(isolate, Host::dataDirectory().string()));
        setProp(context, exports, "coreConfigDir", v8Str(isolate, Host::pluginConfigDirectory("CloverCore").string()));
        setProp(context, exports, "coreDataDir", v8Str(isolate, Host::pluginDataDirectory("CloverCore").string()));

        const auto external = v8::External::New(isolate, state->selfCell());
        setProp(context, exports, "log", makeFn(context, &Logger::sink, external));
        setProp(context, exports, "createLogger", makeFn(context, &Logger::factory, external));
        setProp(context, exports, "runEventLoopOnce", makeFn(context, &LinkedBinding::runEventLoopOnce, external));
        setProp(context, exports, "getGuardLocked", makeFn(context, &LinkedBinding::getGuardLocked, external));
        setProp(context, exports, "setGuardLocked", makeFn(context, &LinkedBinding::setGuardLocked, external));
        setProp(context, exports, "bridgeInvoke", makeFn(context, &LinkedBinding::bridgeInvoke, external));
        setProp(context, exports, "bridgeInvokeWire", makeFn(context, &LinkedBinding::bridgeInvokeWire, external));
        setProp(context, exports, "bridgeSubscribe", makeFn(context, &LinkedBinding::bridgeSubscribe, external));
        setProp(context, exports, "bridgeUnsubscribe", makeFn(context, &LinkedBinding::bridgeUnsubscribe, external));
        setProp(context,
                exports,
                "setBridgeStreamSink",
                makeFn(context, &LinkedBinding::setBridgeStreamSink, external));
        setProp(context, exports, "bridgeGet", makeFn(context, &LinkedBinding::bridgeGet, external));
        setProp(context, exports, "inspectBridge", makeFn(context, &LinkedBinding::inspectBridge, external));
        setProp(context, exports, "inspectEvents", makeFn(context, &LinkedBinding::inspectEvents, external));
        setProp(context, exports, "setLogSink", makeFn(context, &LinkedBinding::setLogSink, external));
        setProp(context, exports, "getRecentLogs", makeFn(context, &LinkedBinding::getRecentLogs, external));
        setProp(context, exports, "listLoggers", makeFn(context, &LinkedBinding::listLoggers, external));
        setProp(context, exports, "setLoggerLevel", makeFn(context, &LinkedBinding::setLoggerLevel, external));
        setProp(context, exports, "getActiveJsUnits", makeFn(context, &LinkedBinding::getActiveJsUnits, external));
        setProp(context, exports, "setLifecycleHook", makeFn(context, &LinkedBinding::setLifecycleHook, external));
        setProp(context,
                exports,
                "setContextDecorator",
                makeFn(context, &LinkedBinding::setContextDecorator, external));
        setProp(context, exports, "resolveCallerOwner", makeFn(context, &LinkedBinding::resolveCallerOwner, external));
        setProp(context, exports, "pluginManager", PluginManager::instance(*state, context));
    } catch (const std::exception& exception) {
        JsRuntime::State::logger().error("clovernt linked binding registration failed: {}", exception.what());
    } catch (...) {
        JsRuntime::State::logger().error("clovernt linked binding registration failed: unknown exception");
    }
}

namespace {
    struct AwaitState {
        bool                  done{};
        bool                  failed{};
        v8::Global<v8::Value> value;
        v8::Global<v8::Value> error;
    };
} // namespace

auto Deasync::create(const JsRuntime::State& state, const v8::Local<v8::Context> context) -> v8::Local<v8::Object> {
    v8::Isolate* isolate = v8::Isolate::GetCurrent();
    const auto   ext     = v8::External::New(isolate, state.selfCell());
    const auto   deasync = v8::Object::New(isolate);
    setProp(context, deasync, "loopWhile", makeFn(context, &Deasync::loopWhile, ext));
    setProp(context, deasync, "await", makeFn(context, &Deasync::await, ext));
    return deasync;
}

void Deasync::loopWhile(const v8::FunctionCallbackInfo<v8::Value>& args) {
    guardedCallback(args, [&] {
        auto* state = stateOf(args);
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
                isolate->ThrowException(v8::Exception::Error(v8Str(isolate, "deasync.loopWhile: JS runtime detached")));
                return;
            }
            state->tickCallback();
            if (test()) {
                if (state->runEventLoopOnce() == 0 && test()) {
                    isolate->ThrowException(v8::Exception::Error(
                            v8Str(isolate, "deasync.loopWhile: event loop has no active handles left")));
                    return;
                }
            }
        }
    });
}

void Deasync::awaitOnOk(const v8::FunctionCallbackInfo<v8::Value>& args) {
    guardedCallback(args, [&] {
        const auto* holder = dataOf<std::shared_ptr<AwaitState>>(args);
        if (holder == nullptr) {
            return;
        }
        const auto st = *holder;
        delete holder;
        if (!st) {
            return;
        }
        if (args.Length() > 0) {
            st->value.Reset(args.GetIsolate(), args[0]);
        }
        st->done = true;
    });
}

void Deasync::awaitOnErr(const v8::FunctionCallbackInfo<v8::Value>& args) {
    guardedCallback(args, [&] {
        const auto* holder = dataOf<std::shared_ptr<AwaitState>>(args);
        if (holder == nullptr) {
            return;
        }
        const auto st = *holder;
        delete holder;
        if (!st) {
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
    guardedCallback(args, [&] {
        auto* state = stateOf(args);
        if (state == nullptr) {
            return;
        }
        v8::Isolate* isolate = args.GetIsolate();
        const auto   context = isolate->GetCurrentContext();

        const auto                       st     = std::make_shared<AwaitState>();
        auto*                            holder = new std::shared_ptr(st);
        const auto                       ext    = v8::External::New(isolate, holder);
        const v8::Local<v8::Value>       input  = args.Length() > 0 ? args[0] : v8::Undefined(isolate).As<v8::Value>();
        v8::Local<v8::Promise::Resolver> resolver;
        if (!v8::Promise::Resolver::New(context).ToLocal(&resolver)) {
            delete holder;
            return;
        }
        if (resolver->Resolve(context, input).IsNothing()) {
            delete holder;
            return;
        }
        if (const auto promise = resolver->GetPromise(); promise->Then(context,
                                                                       makeFn(context, &Deasync::awaitOnOk, ext),
                                                                       makeFn(context, &Deasync::awaitOnErr, ext))
                                                                 .IsEmpty()) {
            delete holder;
            return;
        }

        while (!st->done) {
            if (!state->isAttached()) {
                isolate->ThrowException(v8::Exception::Error(v8Str(isolate, "deasync.await: JS runtime detached")));
                return;
            }
            state->tickCallback();
            if (!st->done) {
                if (state->runEventLoopOnce() == 0 && !st->done) {
                    isolate->ThrowException(v8::Exception::Error(v8Str(isolate,
                                                                       "deasync.await: promise never settled and event "
                                                                       "loop has no active handles")));
                    return;
                }
            }
        }
        if (st->failed) {
            isolate->ThrowException(st->error.IsEmpty() ? v8::Undefined(isolate).As<v8::Value>()
                                                        : st->error.Get(isolate));
            return;
        }
        args.GetReturnValue().Set(st->value.IsEmpty() ? v8::Undefined(isolate).As<v8::Value>()
                                                      : st->value.Get(isolate));
    });
}

void Clovernt::install(JsRuntime::State& state) {
    v8::Isolate* isolate = state.mIsolate;
    if (isolate == nullptr) {
        return;
    }
    const v8::Isolate::Scope isolateScope(isolate);
    v8::HandleScope          handleScope(isolate);
    const auto               context = state.mContext.Get(isolate);
    v8::Context::Scope       contextScope(context);
    (void) context->Global()->Set(context, v8Str(isolate, "clovernt"), create(state, context));
}

auto Clovernt::create(JsRuntime::State& state, const v8::Local<v8::Context> context) -> v8::Local<v8::Object> {
    v8::Isolate* isolate = state.mIsolate != nullptr ? state.mIsolate : v8::Isolate::GetCurrent();
    const auto   ext     = v8::External::New(isolate, state.selfCell());
    const auto   clover  = v8::Object::New(isolate);
    setProp(context, clover, "version", v8Str(isolate, kCoreVersion));
    setProp(context, clover, "loaderVersion", v8Str(isolate, loaderVersionString()));
    setProp(context, clover, "qqVersion", v8Str(isolate, qqVersionString()));
    setProp(context, clover, "coreDir", v8Str(isolate, state.mCoreDir.string()));
    setProp(context, clover, "pluginsDir", v8Str(isolate, pluginsDirString()));
    setProp(context, clover, "env", mintHostEnv(context, state));
    setProp(context, clover, "log", makeFn(context, &Logger::factory, ext));
    (void) clover->SetNativeDataProperty(context, v8Str(isolate, "plugins"), &pluginsGetter, nullptr, ext);
    setProp(context, clover, "deasync", Deasync::create(state, context));
    (void) clover->SetNativeDataProperty(context, v8Str(isolate, "events"), &eventsGetter, nullptr, ext);
    (void) clover->SetNativeDataProperty(context, v8Str(isolate, "bridge"), &bridgeGetter, nullptr, ext);
    setProp(context, clover, "packet", mintPacket(context, state));
    setProp(context, clover, "nt", mintNtClient(context, state));
    setProp(context, clover, "ipc", makeHeadlessIpcStub(context));
    setProp(context, clover, "windows", makeHeadlessWindowsStub(context));
    setProp(context, clover, "storage", makeFn(context, &Clovernt::storage, ext));
    setProp(context, clover, "sqlite", makeFn(context, &Clovernt::sqlite, ext));
    setProp(context, clover, "config", makeFn(context, &Clovernt::config, ext));
    setProp(context, clover, "loadPlugin", makeFn(context, &Clovernt::load, ext));
    setProp(context, clover, "unloadPlugin", makeFn(context, &Clovernt::unload, ext));
    setProp(context, clover, "reloadPlugin", makeFn(context, &Clovernt::reload, ext));
    setProp(context, clover, "enablePlugin", makeFn(context, &Clovernt::enable, ext));
    setProp(context, clover, "disablePlugin", makeFn(context, &Clovernt::disable, ext));
    setProp(context, clover, "isPluginDisabled", makeFn(context, &Clovernt::isDisabled, ext));
    setProp(context, clover, "rescan", makeFn(context, &Clovernt::rescan, ext));
    setProp(context, clover, "registerLoader", makeFn(context, &Clovernt::registerLoader, ext));
    setProp(context, clover, "unregisterLoader", makeFn(context, &Clovernt::unregisterLoader, ext));
    return clover;
}

void pluginsGetter(v8::Local<v8::Name>, const v8::PropertyCallbackInfo<v8::Value>& info) {
    guardedCallback(info, [&] {
        const auto* state = stateOf(info);
        if (state == nullptr) {
            info.GetReturnValue().Set(v8::Array::New(info.GetIsolate(), 0));
            return;
        }
        info.GetReturnValue().Set(state->buildPluginInfoArray(info.GetIsolate()->GetCurrentContext()));
    });
}

void eventsGetter(v8::Local<v8::Name>, const v8::PropertyCallbackInfo<v8::Value>& info) {
    guardedCallback(info, [&] {
        auto* state = stateOf(info);
        if (state == nullptr) {
            return;
        }
        v8::Isolate* const isolate = info.GetIsolate();
        const auto         context = isolate->GetCurrentContext();
        info.GetReturnValue().Set(state->scopedEventsForOwner(context, state->resolveCallerOwner(isolate)));
    });
}

void bridgeGetter(v8::Local<v8::Name>, const v8::PropertyCallbackInfo<v8::Value>& info) {
    guardedCallback(info, [&] {
        auto* state = stateOf(info);
        if (state == nullptr) {
            return;
        }
        v8::Isolate* const isolate = info.GetIsolate();
        const auto         context = isolate->GetCurrentContext();
        info.GetReturnValue().Set(state->scopedBridgeForOwner(context, state->resolveCallerOwner(isolate)));
    });
}

void Clovernt::storage(const v8::FunctionCallbackInfo<v8::Value>& args) {
    guardedCallback(args, [&] {
        auto* state = stateOf(args);
        if (state == nullptr) {
            return;
        }
        v8::Isolate* const   isolate = args.GetIsolate();
        const auto           context = isolate->GetCurrentContext();
        std::string          pluginName;
        v8::Local<v8::Value> optionsVal;

        if (args.Length() >= 1 && args[0]->IsString() && args[0].As<v8::String>()->Length() > 0) {
            pluginName = toUtf8(isolate, args[0]);
            if (args.Length() >= 2 && args[1]->IsObject()) {
                optionsVal = args[1];
            }
        } else {
            pluginName = std::string(Plugin::Detail::logicalNameOf(state->resolveCallerOwner(isolate)));
            if (args.Length() >= 1 && args[0]->IsObject()) {
                optionsVal = args[0];
            }
        }

        Storage::StorageOptions options{};
        if (!optionsVal.IsEmpty()) {
            Alka::ConvertCtx cx{isolate, context};
            const auto       parsed = Alka::fromJs<StorageOpenOptionsDto>(cx, optionsVal);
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

        args.GetReturnValue().Set(mintStorage(context, *state, pluginName, options));
    });
}

void Clovernt::sqlite(const v8::FunctionCallbackInfo<v8::Value>& args) {
    guardedCallback(args, [&] {
        auto* state = stateOf(args);
        if (state == nullptr) {
            return;
        }
        v8::Isolate* const isolate    = args.GetIsolate();
        const auto         context    = isolate->GetCurrentContext();
        const auto         pluginName = std::string(Plugin::Detail::logicalNameOf(state->resolveCallerOwner(isolate)));
        std::string        filename;
        bool               readOnly = false;
        if (args.Length() >= 1 && args[0]->IsString()) {
            filename = toUtf8(isolate, args[0]);
        }
        if (args.Length() >= 2 && args[1]->IsBoolean()) {
            readOnly = args[1]->BooleanValue(isolate);
        } else if (args.Length() >= 2 && args[1]->IsObject()) {
            if (const auto roVal = getProp(context, args[1].As<v8::Object>(), "readOnly");
                !roVal.IsEmpty() && roVal->IsBoolean()) {
                readOnly = roVal->BooleanValue(isolate);
            }
        }
        args.GetReturnValue().Set(mintSqlite(context, *state, pluginName, filename, readOnly));
    });
}

void Clovernt::config(const v8::FunctionCallbackInfo<v8::Value>& args) {
    guardedCallback(args, [&] {
        auto* state = stateOf(args);
        if (state == nullptr) {
            return;
        }
        v8::Isolate* const   isolate = args.GetIsolate();
        const auto           context = isolate->GetCurrentContext();
        std::string          pluginName;
        v8::Local<v8::Value> defaultsVal;
        if (args.Length() >= 1 && args[0]->IsString() && args[0].As<v8::String>()->Length() > 0) {
            pluginName = toUtf8(isolate, args[0]);
            if (args.Length() >= 2) {
                defaultsVal = args[1];
            }
        } else {
            pluginName = std::string(Plugin::Detail::logicalNameOf(state->resolveCallerOwner(isolate)));
            if (args.Length() >= 1 && args[0]->IsObject() && !args[0]->IsArray()) {
                defaultsVal = args[0];
            }
        }
        std::optional<Reflect::BridgeValue> defaults;
        if (!defaultsVal.IsEmpty() && defaultsVal->IsObject() && !defaultsVal->IsArray()) {
            if (auto bv = bridgeValueFromV8WithSchema(
                        isolate, context, defaultsVal, nullptr, nullptr, /*snapshotPlainObjects=*/true);
                bv) {
                defaults = std::move(*bv);
            }
        }
        args.GetReturnValue().Set(mintConfig(context, *state, pluginName, defaults));
    });
}

void Clovernt::load(const v8::FunctionCallbackInfo<v8::Value>& args) {
    guardedCallback(args, [&] {
        if (args.Length() < 1) {
            args.GetReturnValue().Set(false);
            return;
        }
        args.GetReturnValue().Set(Plugin::PluginManager::loadPlugin(toUtf8(args.GetIsolate(), args[0])).has_value());
    });
}

void Clovernt::unload(const v8::FunctionCallbackInfo<v8::Value>& args) {
    guardedCallback(args, [&] {
        if (args.Length() < 1) {
            args.GetReturnValue().Set(false);
            return;
        }
        args.GetReturnValue().Set(Plugin::PluginManager::unloadPlugin(toUtf8(args.GetIsolate(), args[0])).has_value());
    });
}

void Clovernt::reload(const v8::FunctionCallbackInfo<v8::Value>& args) {
    guardedCallback(args, [&] {
        if (args.Length() < 1) {
            args.GetReturnValue().Set(false);
            return;
        }
        args.GetReturnValue().Set(Plugin::PluginManager::reloadPlugin(toUtf8(args.GetIsolate(), args[0])).has_value());
    });
}

void Clovernt::enable(const v8::FunctionCallbackInfo<v8::Value>& args) {
    guardedCallback(args, [&] {
        if (args.Length() < 1) {
            args.GetReturnValue().Set(false);
            return;
        }
        args.GetReturnValue().Set(Plugin::PluginManager::enablePlugin(toUtf8(args.GetIsolate(), args[0])).has_value());
    });
}

void Clovernt::disable(const v8::FunctionCallbackInfo<v8::Value>& args) {
    guardedCallback(args, [&] {
        if (args.Length() < 1) {
            args.GetReturnValue().Set(false);
            return;
        }
        args.GetReturnValue().Set(Plugin::PluginManager::disablePlugin(toUtf8(args.GetIsolate(), args[0])).has_value());
    });
}

void Clovernt::isDisabled(const v8::FunctionCallbackInfo<v8::Value>& args) {
    guardedCallback(args, [&] {
        if (args.Length() < 1) {
            args.GetReturnValue().Set(false);
            return;
        }
        args.GetReturnValue().Set(Plugin::PluginManager::isPluginDisabled(toUtf8(args.GetIsolate(), args[0])));
    });
}

void Clovernt::rescan(const v8::FunctionCallbackInfo<v8::Value>& args) {
    guardedCallback(args, [&] {
        v8::Isolate* isolate = args.GetIsolate();
        const auto   result  = Plugin::PluginManager::rescan();
        args.GetReturnValue().Set(v8::Number::New(isolate, result ? static_cast<double>(result.value()) : 0.0));
    });
}

void Clovernt::registerLoader(const v8::FunctionCallbackInfo<v8::Value>& args) {
    guardedCallback(args, [&] {
        auto* state = stateOf(args);
        if (state == nullptr || args.Length() < 1 || !args[0]->IsObject()) {
            args.GetReturnValue().Set(false);
            return;
        }
        v8::Isolate*     isolate = args.GetIsolate();
        const auto       context = isolate->GetCurrentContext();
        Alka::ConvertCtx cx{isolate, context};
        const auto       parsed = Alka::fromJs<PluginLoaderConfigDto>(cx, args[0]);
        if (!parsed || parsed->id.empty()) {
            args.GetReturnValue().Set(false);
            return;
        }
        if (!state->registerLoaderCallbacks(parsed->id, *parsed)) {
            args.GetReturnValue().Set(false);
            return;
        }
        if (const auto result = Plugin::PluginManager::registerLoader(
                    std::make_shared<JsPluginLoader>(state->selfCell(), parsed->id));
            !result) {
            state->unregisterLoaderCallbacks(parsed->id);
            args.GetReturnValue().Set(false);
            return;
        }
        args.GetReturnValue().Set(true);
    });
}

void Clovernt::unregisterLoader(const v8::FunctionCallbackInfo<v8::Value>& args) {
    guardedCallback(args, [&] {
        auto* state = stateOf(args);
        if (state == nullptr || args.Length() < 1 || !args[0]->IsString()) {
            args.GetReturnValue().Set(false);
            return;
        }
        const std::string id     = toUtf8(args.GetIsolate(), args[0]);
        const auto        result = Plugin::PluginManager::unregisterLoader(id);
        if (result) {
            state->unregisterLoaderCallbacks(id);
        }
        args.GetReturnValue().Set(result.has_value());
    });
}

} // namespace CloverNT::Core::Modules::bridge
