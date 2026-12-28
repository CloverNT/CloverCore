#include <CloverNT/Core/JsHook/JsHookV8Glue.hpp>
#include <CloverNT/Core/Renderer/RendererAgent.hpp>
#include <CloverNT/Core/Subsystems/JsHookRuntime.hpp>

#include <Mortis/InlineHook.hpp>

#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <deque>
#include <format>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

#if defined(_WIN32)
    #ifndef WIN32_LEAN_AND_MEAN
        #define WIN32_LEAN_AND_MEAN
    #endif
    #ifndef NOMINMAX
        #define NOMINMAX
    #endif
    #include <windows.h>
#elif defined(__APPLE__)
    #include <crt_externs.h>
    #include <sched.h>
#else
    #include <fstream>
    #include <sched.h>
#endif

#if !defined(CloverNT_HEADLESS_MODE)
    #include <CloverNT/API/Shim/Shim.hpp>
#endif

namespace CloverNT::Core::Renderer {

namespace {

    constexpr std::size_t kMaxBridgeDepth  = 64;
    constexpr std::size_t kContextCacheLen = 8;

    class LambdaTask final : public v8::Task {
    public:
        explicit LambdaTask(std::function<void()> fn) : mFn(std::move(fn)) {}
        void Run() override {
            if (mFn)
                mFn();
        }

    private:
        std::function<void()> mFn;
    };

    [[nodiscard]] auto Str(v8::Isolate* isolate, const std::string_view sv) -> v8::Local<v8::String> {
        return v8::String::NewFromUtf8(isolate, sv.data(), v8::NewStringType::kNormal, static_cast<int>(sv.size()))
                .ToLocalChecked();
    }

    [[nodiscard]] auto ToStdString(v8::Isolate* isolate, const v8::Local<v8::Value> val) -> std::string {
        if (val.IsEmpty() || val->IsNullOrUndefined()) {
            return {};
        }
        const v8::String::Utf8Value utf8(isolate, val);
        return *utf8 ? std::string(*utf8, static_cast<std::size_t>(utf8.length())) : std::string{};
    }

    template <std::size_t N>
    void WriteProp(v8::Isolate*                 isolate,
                 const v8::Local<v8::Context> ctx,
                 const v8::Local<v8::Object>  obj,
                 const char (&key)[N],
                 const v8::Local<v8::Value> val) {
        (void) obj->CreateDataProperty(ctx, v8::String::NewFromUtf8Literal(isolate, key), val);
    }

    void WritePropDynamic(v8::Isolate*                 isolate,
                        const v8::Local<v8::Context> ctx,
                        const v8::Local<v8::Object>  obj,
                        const std::string_view       key,
                        const v8::Local<v8::Value>   val) {
        (void) obj->CreateDataProperty(ctx, Str(isolate, key), val);
    }

    void ThrowErr(v8::Isolate* isolate, const std::string_view msg) {
        isolate->ThrowException(v8::Exception::Error(Str(isolate, msg)));
    }

    [[nodiscard]] auto MakeUint8Array(v8::Isolate* isolate, const void* data, const std::size_t size)
            -> v8::Local<v8::Uint8Array> {
        const auto ab = v8::ArrayBuffer::New(isolate, size);
        if (size > 0 && data != nullptr) {
            if (const auto bs = ab->GetBackingStore(); bs && bs->Data() != nullptr) {
                std::memcpy(bs->Data(), data, size);
            }
        }
        return v8::Uint8Array::New(ab, 0, size);
    }

    [[nodiscard]] auto V8ToBridgeValueImpl(v8::Isolate*                        isolate,
                                           const v8::Local<v8::Context>        ctx,
                                           const v8::Local<v8::Value>          val,
                                           std::vector<v8::Local<v8::Object>>& activeObjects,
                                           const std::size_t depth) -> Expected<Reflect::BridgeValue> {
        if (depth > kMaxBridgeDepth) {
            return Reflect::BridgeUnexpected(Reflect::BridgeErrorCode::DepthExceeded,
                                             "maximum nesting depth (64) exceeded");
        }
        if (val.IsEmpty() || val->IsUndefined() || val->IsNull()) {
            return Reflect::BridgeValue{nullptr};
        }
        if (val->IsBoolean()) {
            return Reflect::BridgeValue{val->BooleanValue(isolate)};
        }
        if (val->IsInt32()) {
            return Reflect::BridgeValue{static_cast<std::int64_t>(val.As<v8::Int32>()->Value())};
        }
        if (val->IsUint32()) {
            return Reflect::BridgeValue{static_cast<std::uint64_t>(val.As<v8::Uint32>()->Value())};
        }
        if (val->IsNumber()) {
            const double d = val.As<v8::Number>()->Value();
            if (std::isfinite(d) && std::trunc(d) == d && d >= -9007199254740991.0 && d <= 9007199254740991.0) {
                return Reflect::BridgeValue{static_cast<std::int64_t>(d)};
            }
            return Reflect::BridgeValue{d};
        }
        if (val->IsBigInt()) {
            const auto bg       = val.As<v8::BigInt>();
            bool       lossless = false;
            const auto s        = bg->Int64Value(&lossless);
            if (lossless)
                return Reflect::BridgeValue{s};
            const auto u = bg->Uint64Value(&lossless);
            if (lossless)
                return Reflect::BridgeValue{u};
            return Reflect::BridgeUnexpected(Reflect::BridgeErrorCode::IntegerOverflow, "BigInt exceeds 64-bit range");
        }
        if (val->IsString()) {
            return Reflect::BridgeValue{ToStdString(isolate, val)};
        }
        if (val->IsArrayBufferView()) {
            const auto                  view = val.As<v8::ArrayBufferView>();
            Reflect::BridgeValue::Bytes bytes(view->ByteLength());
            if (!bytes.empty())
                (void) view->CopyContents(bytes.data(), bytes.size());
            return Reflect::BridgeValue{std::move(bytes)};
        }
        if (val->IsArrayBuffer()) {
            const auto                  ab = val.As<v8::ArrayBuffer>();
            const auto                  bs = ab->GetBackingStore();
            Reflect::BridgeValue::Bytes bytes(ab->ByteLength());
            if (!bytes.empty() && bs && bs->Data() != nullptr) {
                std::memcpy(bytes.data(), bs->Data(), bytes.size());
            }
            return Reflect::BridgeValue{std::move(bytes)};
        }
        if (val->IsArray()) {
            const auto arr = val.As<v8::Array>();
            for (const auto& seen: activeObjects) {
                if (seen->StrictEquals(arr)) {
                    return Reflect::BridgeUnexpected(Reflect::BridgeErrorCode::CircularReference,
                                                     "cyclic array reference cannot be serialized");
                }
            }
            activeObjects.push_back(arr);
            struct PopGuard {
                std::vector<v8::Local<v8::Object>>* s;
                ~PopGuard() {
                    s->pop_back();
                }
            } popGuard{&activeObjects};

            Reflect::BridgeValue::Array out;
            out.reserve(arr->Length());
            for (std::uint32_t i = 0; i < arr->Length(); ++i) {
                v8::Local<v8::Value> elem;
                if (!arr->Get(ctx, i).ToLocal(&elem)) {
                    return Reflect::BridgeUnexpected(Reflect::BridgeErrorCode::ExecutionFailed,
                                                     "failed reading array element");
                }
                auto cv = V8ToBridgeValueImpl(isolate, ctx, elem, activeObjects, depth + 1);
                if (!cv)
                    return Unexpected(cv.error());
                out.push_back(std::move(*cv));
            }
            return Reflect::BridgeValue{std::move(out)};
        }
        if (val->IsObject()) {
            const auto obj = val.As<v8::Object>();
            for (const auto& seen: activeObjects) {
                if (seen->StrictEquals(obj)) {
                    return Reflect::BridgeUnexpected(Reflect::BridgeErrorCode::CircularReference,
                                                     "cyclic object reference cannot be serialized");
                }
            }
            activeObjects.push_back(obj);
            struct PopGuard {
                std::vector<v8::Local<v8::Object>>* s;
                ~PopGuard() {
                    s->pop_back();
                }
            } popGuard{&activeObjects};

            v8::Local<v8::Array> keys;
            if (!obj->GetOwnPropertyNames(ctx).ToLocal(&keys)) {
                return Reflect::BridgeUnexpected(Reflect::BridgeErrorCode::ExecutionFailed,
                                                 "failed enumerating object properties");
            }
            Reflect::BridgeValue::Object out;
            out.reserve(keys->Length());
            for (std::uint32_t i = 0; i < keys->Length(); ++i) {
                v8::Local<v8::Value> kVal;
                v8::Local<v8::Value> pVal;
                if (!keys->Get(ctx, i).ToLocal(&kVal) || !obj->Get(ctx, kVal).ToLocal(&pVal) || pVal->IsUndefined()) {
                    continue;
                }
                auto cv = V8ToBridgeValueImpl(isolate, ctx, pVal, activeObjects, depth + 1);
                if (!cv)
                    return Unexpected(cv.error());
                out.emplace_back(ToStdString(isolate, kVal), std::move(*cv));
            }
            return Reflect::BridgeValue{std::move(out)};
        }
        return Reflect::BridgeValue{nullptr};
    }

    [[nodiscard]] auto V8ToBridgeValue(v8::Isolate*                 isolate,
                                       const v8::Local<v8::Context> ctx,
                                       const v8::Local<v8::Value>   val) -> Expected<Reflect::BridgeValue> {
        std::vector<v8::Local<v8::Object>> activeObjects;
        return V8ToBridgeValueImpl(isolate, ctx, val, activeObjects, 0);
    }

    [[nodiscard]] auto BridgeValueToV8(v8::Isolate*                 isolate,
                                       const v8::Local<v8::Context> ctx,
                                       const Reflect::BridgeValue&  val,
                                       const std::size_t            depth = 0) -> v8::Local<v8::Value> {
        if (depth > kMaxBridgeDepth) {
            return v8::Null(isolate);
        }
        return std::visit(
                [&]<class Alt>(const Alt& alt) -> v8::Local<v8::Value> {
                    if constexpr (std::same_as<Alt, std::nullptr_t>) {
                        return v8::Null(isolate);
                    } else if constexpr (std::same_as<Alt, bool>) {
                        return v8::Boolean::New(isolate, alt);
                    } else if constexpr (std::same_as<Alt, std::int64_t>) {
                        if (alt >= -9007199254740991LL && alt <= 9007199254740991LL) {
                            return v8::Number::New(isolate, static_cast<double>(alt));
                        }
                        return v8::BigInt::New(isolate, alt);
                    } else if constexpr (std::same_as<Alt, std::uint64_t>) {
                        if (alt <= 9007199254740991ULL) {
                            return v8::Number::New(isolate, static_cast<double>(alt));
                        }
                        return v8::BigInt::NewFromUnsigned(isolate, alt);
                    } else if constexpr (std::same_as<Alt, double>) {
                        return v8::Number::New(isolate, alt);
                    } else if constexpr (std::same_as<Alt, std::string>) {
                        return Str(isolate, alt);
                    } else if constexpr (std::same_as<Alt, Reflect::BridgeValue::Bytes>) {
                        return MakeUint8Array(isolate, alt.data(), alt.size());
                    } else if constexpr (std::same_as<Alt, Reflect::BridgeTypedBytes>) {
                        const auto sp = alt.buffer.alive() ? alt.buffer.span() : std::span<const std::byte>{};
                        const auto ab = v8::ArrayBuffer::New(isolate, sp.size());
                        if (!sp.empty()) {
                            if (const auto bs = ab->GetBackingStore(); bs && bs->Data() != nullptr) {
                                std::memcpy(bs->Data(), sp.data(), sp.size());
                            }
                        }
                        if (alt.asArrayBuffer)
                            return ab;
                        switch (alt.elementKind) {
                        case Reflect::ScalarElementKind::Int8:
                            return v8::Int8Array::New(ab, 0, sp.size());
                        case Reflect::ScalarElementKind::Int16:
                            return v8::Int16Array::New(ab, 0, sp.size() / 2);
                        case Reflect::ScalarElementKind::Uint16:
                            return v8::Uint16Array::New(ab, 0, sp.size() / 2);
                        case Reflect::ScalarElementKind::Int32:
                            return v8::Int32Array::New(ab, 0, sp.size() / 4);
                        case Reflect::ScalarElementKind::Uint32:
                            return v8::Uint32Array::New(ab, 0, sp.size() / 4);
                        case Reflect::ScalarElementKind::Int64:
                            return v8::BigInt64Array::New(ab, 0, sp.size() / 8);
                        case Reflect::ScalarElementKind::Uint64:
                            return v8::BigUint64Array::New(ab, 0, sp.size() / 8);
                        case Reflect::ScalarElementKind::Float32:
                            return v8::Float32Array::New(ab, 0, sp.size() / 4);
                        case Reflect::ScalarElementKind::Float64:
                            return v8::Float64Array::New(ab, 0, sp.size() / 8);
                        default:
                            return v8::Uint8Array::New(ab, 0, sp.size());
                        }
                    } else if constexpr (std::same_as<Alt, Reflect::BridgeValue::Array>) {
                        const auto arr = v8::Array::New(isolate, static_cast<int>(alt.size()));
                        for (std::size_t i = 0; i < alt.size(); ++i) {
                            (void) arr->CreateDataProperty(ctx,
                                                           static_cast<std::uint32_t>(i),
                                                           BridgeValueToV8(isolate, ctx, alt[i], depth + 1));
                        }
                        return arr;
                    } else if constexpr (std::same_as<Alt, Reflect::BridgeValue::Object>) {
                        const auto obj = v8::Object::New(isolate);
                        for (const auto& [k, v]: alt) {
                            WritePropDynamic(isolate, ctx, obj, k, BridgeValueToV8(isolate, ctx, v, depth + 1));
                        }
                        return obj;
                    } else {
                        return v8::Null(isolate);
                    }
                },
                val.data);
    }

    [[nodiscard]] auto ExtractBytesFromV8(const v8::Local<v8::Value> val, std::vector<std::uint8_t>& out) -> bool {
        if (val.IsEmpty())
            return false;
        if (val->IsArrayBufferView()) {
            const auto view = val.As<v8::ArrayBufferView>();
            out.resize(view->ByteLength());
            if (!out.empty())
                (void) view->CopyContents(out.data(), out.size());
            return true;
        }
        if (val->IsArrayBuffer()) {
            const auto ab = val.As<v8::ArrayBuffer>();
            const auto bs = ab->GetBackingStore();
            out.resize(ab->ByteLength());
            if (!out.empty() && bs && bs->Data() != nullptr) {
                std::memcpy(out.data(), bs->Data(), out.size());
            }
            return true;
        }
        return false;
    }

    struct ShmHandleBox {
        std::shared_ptr<BridgeIpc::NativeSharedMemory> shm;
        v8::Global<v8::External>                       weakExt;
    };

    [[nodiscard]] auto MakeShmV8Handle(v8::Isolate*                                   isolate,
                                       const v8::Local<v8::Context>                   ctx,
                                       std::shared_ptr<BridgeIpc::NativeSharedMemory> shm) -> v8::Local<v8::Object> {
        const auto obj = v8::Object::New(isolate);
        auto*      box = new ShmHandleBox{.shm = std::move(shm), .weakExt = {}};
        const auto ext = v8::External::New(isolate, box);
        box->weakExt.Reset(isolate, ext);
        box->weakExt.SetWeak(
                box,
                [](const v8::WeakCallbackInfo<ShmHandleBox>& info) {
                    auto* b = info.GetParameter();
                    b->weakExt.Reset();
                    delete b;
                },
                v8::WeakCallbackType::kParameter);

        WriteProp(isolate, ctx, obj, "byteLength", v8::Number::New(isolate, static_cast<double>(box->shm->size())));
        WriteProp(isolate, ctx, obj, "osName", Str(isolate, box->shm->osName()));

        auto bind = [&]<std::size_t N>(const char (&name)[N], const v8::FunctionCallback cb) {
            if (v8::Local<v8::Function> fn; v8::Function::New(ctx, cb, ext).ToLocal(&fn)) {
                WriteProp(isolate, ctx, obj, name, fn);
            }
        };

        bind("read", [](const v8::FunctionCallbackInfo<v8::Value>& info) {
            auto*       iso = info.GetIsolate();
            const auto  c   = iso->GetCurrentContext();
            const auto* b   = static_cast<ShmHandleBox*>(info.Data().As<v8::External>()->Value());
            if (b == nullptr || !b->shm || !b->shm->valid()) {
                ThrowErr(iso, "NativeSharedMemory handle is closed");
                return;
            }
            const auto total = b->shm->size();
            const auto off   = info.Length() >= 1 && info[0]->IsNumber()
                                       ? static_cast<std::size_t>(info[0]->NumberValue(c).FromMaybe(0.0))
                                       : 0uz;
            if (off > total) {
                ThrowErr(iso, "SharedMemory read offset out of bounds");
                return;
            }
            const auto len =
                    info.Length() >= 2 && info[1]->IsNumber()
                            ? std::min(static_cast<std::size_t>(info[1]->NumberValue(c).FromMaybe(0.0)), total - off)
                            : total - off;
            info.GetReturnValue().Set(MakeUint8Array(iso, b->shm->data() + off, len));
        });

        bind("write", [](const v8::FunctionCallbackInfo<v8::Value>& info) {
            auto*       iso = info.GetIsolate();
            const auto  c   = iso->GetCurrentContext();
            const auto* b   = static_cast<ShmHandleBox*>(info.Data().As<v8::External>()->Value());
            if (b == nullptr || !b->shm || !b->shm->valid()) {
                ThrowErr(iso, "NativeSharedMemory handle is closed");
                return;
            }
            if (info.Length() < 1) {
                ThrowErr(iso, "SharedMemory.write(data, offset?) requires data");
                return;
            }
            std::vector<std::uint8_t> bytes;
            if (!ExtractBytesFromV8(info[0], bytes)) {
                ThrowErr(iso, "SharedMemory.write expects a TypedArray or ArrayBuffer");
                return;
            }
            const auto off = info.Length() >= 2 && info[1]->IsNumber()
                                     ? static_cast<std::size_t>(info[1]->NumberValue(c).FromMaybe(0.0))
                                     : 0uz;
            if (off + bytes.size() > b->shm->size()) {
                ThrowErr(iso, "SharedMemory write exceeds segment byteLength");
                return;
            }
            if (!bytes.empty()) {
                std::memcpy(b->shm->data() + off, bytes.data(), bytes.size());
            }
            info.GetReturnValue().Set(static_cast<double>(bytes.size()));
        });

        bind("readInt32", [](const v8::FunctionCallbackInfo<v8::Value>& info) {
            auto*       iso = info.GetIsolate();
            const auto  c   = iso->GetCurrentContext();
            const auto* b   = static_cast<ShmHandleBox*>(info.Data().As<v8::External>()->Value());
            if (b == nullptr || !b->shm || !b->shm->valid()) {
                ThrowErr(iso, "NativeSharedMemory handle is closed");
                return;
            }
            const auto off = info.Length() >= 1 && info[0]->IsNumber()
                                     ? static_cast<std::size_t>(info[0]->NumberValue(c).FromMaybe(0.0))
                                     : 0uz;
            if (off + 4 > b->shm->size() || off % 4 != 0) {
                ThrowErr(iso, "SharedMemory readInt32 offset unaligned or out of bounds");
                return;
            }
            const auto val = std::atomic_ref(*reinterpret_cast<std::int32_t*>(b->shm->data() + off))
                                     .load(std::memory_order_acquire);
            info.GetReturnValue().Set(val);
        });

        bind("writeInt32", [](const v8::FunctionCallbackInfo<v8::Value>& info) {
            auto*       iso = info.GetIsolate();
            const auto  c   = iso->GetCurrentContext();
            const auto* b   = static_cast<ShmHandleBox*>(info.Data().As<v8::External>()->Value());
            if (b == nullptr || !b->shm || !b->shm->valid()) {
                ThrowErr(iso, "NativeSharedMemory handle is closed");
                return;
            }
            if (info.Length() < 2) {
                ThrowErr(iso, "SharedMemory.writeInt32(byteOffset, value) requires 2 arguments");
                return;
            }
            const auto off = static_cast<std::size_t>(info[0]->NumberValue(c).FromMaybe(0.0));
            const auto val = info[1]->Int32Value(c).FromMaybe(0);
            if (off + 4 > b->shm->size() || off % 4 != 0) {
                ThrowErr(iso, "SharedMemory writeInt32 offset unaligned or out of bounds");
                return;
            }
            std::atomic_ref(*reinterpret_cast<std::int32_t*>(b->shm->data() + off))
                    .store(val, std::memory_order_release);
        });

        bind("close", [](const v8::FunctionCallbackInfo<v8::Value>& info) {
            if (auto* b = static_cast<ShmHandleBox*>(info.Data().As<v8::External>()->Value()); b != nullptr) {
                b->shm.reset();
            }
        });

        return obj;
    }

    struct NativeBridgeV8State {
        v8::Isolate*                    isolate{nullptr};
        v8::Global<v8::Context>         context;
        BridgeIpc::NativeBridgeClient*  client{nullptr};
        std::shared_ptr<v8::TaskRunner> taskRunner;
        std::atomic<bool>               alive{true};

        std::mutex                        queueMutex;
        std::deque<std::function<void()>> fallbackTasks;

        std::atomic<std::uint64_t>                                           nextResolverId{1};
        std::unordered_map<std::uint64_t, v8::Global<v8::Promise::Resolver>> pendingResolvers;

        std::mutex                                                  streamCbMutex;
        std::unordered_map<std::uint64_t, v8::Global<v8::Function>> streamCallbacks;

        void teardownOnV8Thread() {
            alive.store(false, std::memory_order_release);
            context.Reset();
            for (auto& gRes: pendingResolvers | std::views::values)
                gRes.Reset();
            pendingResolvers.clear();
            {
                std::lock_guard lock(streamCbMutex);
                for (auto& [subId, fn]: streamCallbacks) {
                    fn.Reset();
                    if (client != nullptr)
                        (void) client->unsubscribeStream(subId);
                }
                streamCallbacks.clear();
            }
            {
                std::lock_guard lock(queueMutex);
                fallbackTasks.clear();
            }
        }

        void postToMainThread(std::function<void()> task) {
            if (!alive.load(std::memory_order_acquire))
                return;
            if (taskRunner) {
                taskRunner->PostTask(std::make_unique<LambdaTask>(std::move(task)));
                return;
            }
            std::lock_guard lock(queueMutex);
            fallbackTasks.push_back(std::move(task));
        }

        auto drainFallback() -> std::size_t {
            std::deque<std::function<void()>> local;
            {
                std::lock_guard lock(queueMutex);
                local.swap(fallbackTasks);
            }
            for (auto& fn: local) {
                if (fn)
                    fn();
            }
            return local.size();
        }
    };

    struct BridgeV8Box {
        std::shared_ptr<NativeBridgeV8State> state;
        v8::Global<v8::External>             weakExt;
    };

} // namespace

auto CreateNativeBridgeV8Object(v8::Isolate*                    isolate,
                                const v8::Local<v8::Context>    context,
                                BridgeIpc::NativeBridgeClient*  client,
                                std::shared_ptr<v8::TaskRunner> taskRunner) -> v8::MaybeLocal<v8::Object> {
    if (isolate == nullptr || context.IsEmpty() || client == nullptr) {
        return {};
    }

    const auto obj = v8::Object::New(isolate);
    const auto st  = std::make_shared<NativeBridgeV8State>();
    st->isolate    = isolate;
    st->client     = client;
    st->taskRunner = std::move(taskRunner);
    st->context.Reset(isolate, context);
    st->context.SetWeak();

    auto*      box = new BridgeV8Box{.state = st, .weakExt = {}};
    const auto ext = v8::External::New(isolate, box);
    box->weakExt.Reset(isolate, ext);
    // Attach to `ext` so destructured methods keep `box` alive until unreachable.
    box->weakExt.SetWeak(
            box,
            [](const v8::WeakCallbackInfo<BridgeV8Box>& info) {
                auto* b = info.GetParameter();
                if (b->state)
                    b->state->teardownOnV8Thread();
                b->weakExt.Reset();
                delete b;
            },
            v8::WeakCallbackType::kParameter);

    auto bind = [&]<std::size_t N>(const char (&name)[N], const v8::FunctionCallback cb) {
        if (v8::Local<v8::Function> fn; v8::Function::New(context, cb, ext).ToLocal(&fn)) {
            WriteProp(isolate, context, obj, name, fn);
        }
    };

    bind("isConnected", [](const v8::FunctionCallbackInfo<v8::Value>& info) {
        auto* b = static_cast<BridgeV8Box*>(info.Data().As<v8::External>()->Value());
        info.GetReturnValue().Set(b != nullptr && b->state && b->state->alive.load(std::memory_order_acquire) &&
                                  b->state->client != nullptr && b->state->client->isConnected());
    });

    bind("hasForegroundTaskRunner", [](const v8::FunctionCallbackInfo<v8::Value>& info) {
        auto* b = static_cast<BridgeV8Box*>(info.Data().As<v8::External>()->Value());
        info.GetReturnValue().Set(b != nullptr && b->state && b->state->alive.load(std::memory_order_acquire) &&
                                  static_cast<bool>(b->state->taskRunner));
    });

    bind("status", [](const v8::FunctionCallbackInfo<v8::Value>& info) {
        auto*      iso = info.GetIsolate();
        auto       ctx = iso->GetCurrentContext();
        auto*      b   = static_cast<BridgeV8Box*>(info.Data().As<v8::External>()->Value());
        const auto s   = b != nullptr && b->state && b->state->alive.load(std::memory_order_acquire) &&
                                         b->state->client != nullptr
                                 ? b->state->client->stats()
                                 : BridgeIpc::NativeBridgeStats{};
        const auto o   = v8::Object::New(iso);
        WriteProp(iso, ctx, o, "connected", v8::Boolean::New(iso, s.connected));
        WriteProp(iso, ctx, o, "mainPid", v8::Number::New(iso, s.mainPid));
        WriteProp(iso, ctx, o, "protocolVersion", v8::Number::New(iso, s.protocolVersion));
        WriteProp(iso, ctx, o, "callsCompleted", v8::Number::New(iso, static_cast<double>(s.callsCompleted)));
        WriteProp(iso, ctx, o, "wireCallsCompleted", v8::Number::New(iso, static_cast<double>(s.wireCallsCompleted)));
        WriteProp(iso, ctx, o, "bytesSent", v8::Number::New(iso, static_cast<double>(s.bytesSent)));
        WriteProp(iso, ctx, o, "bytesReceived", v8::Number::New(iso, static_cast<double>(s.bytesReceived)));
        WriteProp(iso,
                ctx,
                o,
                "streamBatchesReceived",
                v8::Number::New(iso, static_cast<double>(s.streamBatchesReceived)));
        WriteProp(iso, ctx, o, "shmSegmentsMapped", v8::Number::New(iso, static_cast<double>(s.shmSegmentsMapped)));
        WriteProp(iso, ctx, o, "endpoint", Str(iso, s.endpoint));
        info.GetReturnValue().Set(o);
    });

    bind("callSync", [](const v8::FunctionCallbackInfo<v8::Value>& info) {
        auto* iso = info.GetIsolate();
        auto  ctx = iso->GetCurrentContext();
        auto* b   = static_cast<BridgeV8Box*>(info.Data().As<v8::External>()->Value());
        if (b == nullptr || !b->state || !b->state->alive.load(std::memory_order_acquire) ||
            b->state->client == nullptr) {
            ThrowErr(iso, "nativeBridge is closed");
            return;
        }
        if (info.Length() < 2 || !info[0]->IsString() || !info[1]->IsString()) {
            ThrowErr(iso, "nativeBridge.callSync(plugin, method, ...args) requires plugin and method");
            return;
        }
        std::vector<Reflect::BridgeValue> args;
        args.reserve(static_cast<std::size_t>(std::max(0, info.Length() - 2)));
        for (int i = 2; i < info.Length(); ++i) {
            auto cv = V8ToBridgeValue(iso, ctx, info[i]);
            if (!cv) {
                ThrowErr(iso, cv.error().message);
                return;
            }
            args.push_back(std::move(*cv));
        }
        auto res = b->state->client->callValueSync(ToStdString(iso, info[0]), ToStdString(iso, info[1]), args);
        if (!res) {
            ThrowErr(iso, res.error().message);
            return;
        }
        info.GetReturnValue().Set(BridgeValueToV8(iso, ctx, *res));
    });

    bind("call", [](const v8::FunctionCallbackInfo<v8::Value>& info) {
        auto*       iso           = info.GetIsolate();
        const auto  ctx           = iso->GetCurrentContext();
        const auto* b             = static_cast<BridgeV8Box*>(info.Data().As<v8::External>()->Value());
        auto        resolverMaybe = v8::Promise::Resolver::New(ctx);
        if (resolverMaybe.IsEmpty())
            return;
        const auto resolver = resolverMaybe.ToLocalChecked();
        info.GetReturnValue().Set(resolver->GetPromise());

        if (b == nullptr || !b->state || !b->state->alive.load(std::memory_order_acquire) ||
            b->state->client == nullptr) {
            (void) resolver->Reject(ctx, v8::Exception::Error(Str(iso, "nativeBridge is closed")));
            return;
        }
        if (info.Length() < 2 || !info[0]->IsString() || !info[1]->IsString()) {
            (void) resolver->Reject(ctx,
                                    v8::Exception::TypeError(Str(iso, "nativeBridge.call(plugin, method, ...args)")));
            return;
        }
        std::vector<Reflect::BridgeValue> args;
        args.reserve(static_cast<std::size_t>(std::max(0, info.Length() - 2)));
        for (int i = 2; i < info.Length(); ++i) {
            auto cv = V8ToBridgeValue(iso, ctx, info[i]);
            if (!cv) {
                (void) resolver->Reject(ctx, v8::Exception::Error(Str(iso, cv.error().message)));
                return;
            }
            args.push_back(std::move(*cv));
        }

        auto       state      = b->state;
        const auto resolverId = state->nextResolverId.fetch_add(1, std::memory_order_relaxed);
        state->pendingResolvers.emplace(resolverId, v8::Global<v8::Promise::Resolver>(iso, resolver));
        state->client->callValueAsync(
                ToStdString(iso, info[0]),
                ToStdString(iso, info[1]),
                args,
                [state, resolverId](Expected<Reflect::BridgeValue> outcome) {
                    auto outcomePtr = std::make_shared<Expected<Reflect::BridgeValue>>(std::move(outcome));
                    state->postToMainThread([state, resolverId, outcomePtr] {
                        const auto it = state->pendingResolvers.find(resolverId);
                        if (it == state->pendingResolvers.end())
                            return;
                        auto gRes = std::move(it->second);
                        state->pendingResolvers.erase(it);
                        if (!state->alive.load(std::memory_order_acquire) || state->context.IsEmpty()) {
                            gRes.Reset();
                            return;
                        }
                        const v8::HandleScope    hs(state->isolate);
                        const auto               c = state->context.Get(state->isolate);
                        const v8::Context::Scope cs(c);
                        const auto               r = gRes.Get(state->isolate);
                        gRes.Reset();
                        if (!*outcomePtr) {
                            (void) r->Reject(c, v8::Exception::Error(Str(state->isolate, outcomePtr->error().message)));
                        } else {
                            (void) r->Resolve(c, BridgeValueToV8(state->isolate, c, **outcomePtr));
                        }
                        state->isolate->PerformMicrotaskCheckpoint();
                    });
                });
    });

    bind("callWireSync", [](const v8::FunctionCallbackInfo<v8::Value>& info) {
        auto*       iso = info.GetIsolate();
        const auto* b   = static_cast<BridgeV8Box*>(info.Data().As<v8::External>()->Value());
        if (b == nullptr || !b->state || !b->state->alive.load(std::memory_order_acquire) ||
            b->state->client == nullptr) {
            ThrowErr(iso, "nativeBridge is closed");
            return;
        }
        if (info.Length() < 3 || !info[0]->IsString() || !info[1]->IsString()) {
            ThrowErr(iso, "nativeBridge.callWireSync(plugin, method, frame) requires 3 args");
            return;
        }
        std::vector<std::uint8_t> reqFrame;
        if (!ExtractBytesFromV8(info[2], reqFrame)) {
            ThrowErr(iso, "nativeBridge.callWireSync frame must be a Uint8Array or ArrayBuffer");
            return;
        }
        auto res = b->state->client->callWireSync(ToStdString(iso, info[0]), ToStdString(iso, info[1]), reqFrame);
        if (!res) {
            ThrowErr(iso, res.error().message);
            return;
        }
        info.GetReturnValue().Set(MakeUint8Array(iso, res->data(), res->size()));
    });

    bind("callWire", [](const v8::FunctionCallbackInfo<v8::Value>& info) {
        auto*       iso           = info.GetIsolate();
        const auto  ctx           = iso->GetCurrentContext();
        const auto* b             = static_cast<BridgeV8Box*>(info.Data().As<v8::External>()->Value());
        auto        resolverMaybe = v8::Promise::Resolver::New(ctx);
        if (resolverMaybe.IsEmpty())
            return;
        const auto resolver = resolverMaybe.ToLocalChecked();
        info.GetReturnValue().Set(resolver->GetPromise());

        if (b == nullptr || !b->state || !b->state->alive.load(std::memory_order_acquire) ||
            b->state->client == nullptr) {
            (void) resolver->Reject(ctx, v8::Exception::Error(Str(iso, "nativeBridge is closed")));
            return;
        }
        if (info.Length() < 3 || !info[0]->IsString() || !info[1]->IsString()) {
            (void) resolver->Reject(ctx,
                                    v8::Exception::TypeError(Str(iso, "nativeBridge.callWire(plugin, method, frame)")));
            return;
        }
        std::vector<std::uint8_t> reqFrame;
        if (!ExtractBytesFromV8(info[2], reqFrame)) {
            (void) resolver->Reject(ctx, v8::Exception::TypeError(Str(iso, "CloverWire frame must be a Uint8Array")));
            return;
        }
        auto       state      = b->state;
        const auto resolverId = state->nextResolverId.fetch_add(1, std::memory_order_relaxed);
        state->pendingResolvers.emplace(resolverId, v8::Global<v8::Promise::Resolver>(iso, resolver));
        state->client->callWireAsync(
                ToStdString(iso, info[0]),
                ToStdString(iso, info[1]),
                reqFrame,
                [state, resolverId](Expected<std::vector<std::uint8_t>> outcome) {
                    auto outcomePtr = std::make_shared<Expected<std::vector<std::uint8_t>>>(std::move(outcome));
                    state->postToMainThread([state, resolverId, outcomePtr] {
                        const auto it = state->pendingResolvers.find(resolverId);
                        if (it == state->pendingResolvers.end())
                            return;
                        auto gRes = std::move(it->second);
                        state->pendingResolvers.erase(it);
                        if (!state->alive.load(std::memory_order_acquire) || state->context.IsEmpty()) {
                            gRes.Reset();
                            return;
                        }
                        const v8::HandleScope    hs(state->isolate);
                        const auto               c = state->context.Get(state->isolate);
                        const v8::Context::Scope cs(c);
                        const auto               r = gRes.Get(state->isolate);
                        gRes.Reset();
                        if (!*outcomePtr) {
                            (void) r->Reject(c, v8::Exception::Error(Str(state->isolate, outcomePtr->error().message)));
                        } else {
                            (void) r->Resolve(
                                    c, MakeUint8Array(state->isolate, (*outcomePtr)->data(), (*outcomePtr)->size()));
                        }
                        state->isolate->PerformMicrotaskCheckpoint();
                    });
                });
    });

    bind("subscribe", [](const v8::FunctionCallbackInfo<v8::Value>& info) {
        auto*       iso = info.GetIsolate();
        const auto* b   = static_cast<BridgeV8Box*>(info.Data().As<v8::External>()->Value());
        if (b == nullptr || !b->state || !b->state->alive.load(std::memory_order_acquire) ||
            b->state->client == nullptr) {
            ThrowErr(iso, "nativeBridge is closed");
            return;
        }
        if (info.Length() < 3 || !info[0]->IsString() || !info[1]->IsString() || !info[2]->IsFunction()) {
            ThrowErr(iso, "nativeBridge.subscribe(plugin, streamName, onBatch) requires 3 args");
            return;
        }
        auto       state   = b->state;
        const auto cbLocal = info[2].As<v8::Function>();
        auto       subId   = std::make_shared<std::atomic<std::uint64_t>>(0);

        auto res = state->client->subscribeStream(
                ToStdString(iso, info[0]),
                ToStdString(iso, info[1]),
                [state, subId](std::vector<Reflect::BridgeValue> batch) {
                    auto batchPtr = std::make_shared<std::vector<Reflect::BridgeValue>>(std::move(batch));
                    state->postToMainThread([state, subId, batchPtr] {
                        if (!state->alive.load(std::memory_order_acquire) || state->context.IsEmpty())
                            return;
                        const auto id = subId->load(std::memory_order_acquire);
                        if (id == 0)
                            return;

                        const v8::HandleScope    hs(state->isolate);
                        const auto               c = state->context.Get(state->isolate);
                        const v8::Context::Scope cs(c);

                        v8::Local<v8::Function> fn;
                        {
                            std::lock_guard lock(state->streamCbMutex);
                            if (const auto it = state->streamCallbacks.find(id); it != state->streamCallbacks.end()) {
                                fn = it->second.Get(state->isolate);
                            }
                        }
                        if (fn.IsEmpty())
                            return;

                        const auto arr = v8::Array::New(state->isolate, static_cast<int>(batchPtr->size()));
                        for (std::size_t i = 0; i < batchPtr->size(); ++i) {
                            (void) arr->CreateDataProperty(c,
                                                           static_cast<std::uint32_t>(i),
                                                           BridgeValueToV8(state->isolate, c, (*batchPtr)[i]));
                        }
                        v8::Local<v8::Value> arg = arr;
                        const v8::TryCatch   tc(state->isolate);
                        (void) fn->Call(c, v8::Undefined(state->isolate), 1, &arg);
                        state->isolate->PerformMicrotaskCheckpoint();
                    });
                });
        if (!res) {
            ThrowErr(iso, res.error().message);
            return;
        }
        {
            std::lock_guard lock(state->streamCbMutex);
            state->streamCallbacks.emplace(*res, v8::Global<v8::Function>(iso, cbLocal));
        }
        subId->store(*res, std::memory_order_release);
        info.GetReturnValue().Set(static_cast<double>(*res));
    });

    bind("unsubscribe", [](const v8::FunctionCallbackInfo<v8::Value>& info) {
        auto*       iso = info.GetIsolate();
        const auto  ctx = iso->GetCurrentContext();
        const auto* b   = static_cast<BridgeV8Box*>(info.Data().As<v8::External>()->Value());
        if (b == nullptr || !b->state || !b->state->alive.load(std::memory_order_acquire) ||
            b->state->client == nullptr) {
            info.GetReturnValue().Set(false);
            return;
        }
        const auto id = info.Length() >= 1 ? static_cast<std::uint64_t>(info[0]->NumberValue(ctx).FromMaybe(0.0)) : 0;
        if (id == 0) {
            info.GetReturnValue().Set(false);
            return;
        }
        {
            std::lock_guard lock(b->state->streamCbMutex);
            if (const auto it = b->state->streamCallbacks.find(id); it != b->state->streamCallbacks.end()) {
                it->second.Reset();
                b->state->streamCallbacks.erase(it);
            }
        }
        info.GetReturnValue().Set(b->state->client->unsubscribeStream(id));
    });

    bind("openSharedMemory", [](const v8::FunctionCallbackInfo<v8::Value>& info) {
        auto*       iso = info.GetIsolate();
        const auto  ctx = iso->GetCurrentContext();
        const auto* b   = static_cast<BridgeV8Box*>(info.Data().As<v8::External>()->Value());
        if (b == nullptr || !b->state || !b->state->alive.load(std::memory_order_acquire) ||
            b->state->client == nullptr) {
            ThrowErr(iso, "nativeBridge is closed");
            return;
        }
        if (info.Length() < 2 || !info[0]->IsString() || !info[1]->IsString()) {
            ThrowErr(iso, "nativeBridge.openSharedMemory(plugin, name, byteLength?, create?) requires plugin and name");
            return;
        }
        const auto byteLen = info.Length() >= 3 && info[2]->IsNumber()
                                     ? static_cast<std::size_t>(info[2]->NumberValue(ctx).FromMaybe(0.0))
                                     : 0uz;
        const bool create  = info.Length() >= 4 && info[3]->BooleanValue(iso);
        auto       res     = b->state->client->openSharedMemory(
                ToStdString(iso, info[0]), ToStdString(iso, info[1]), byteLen, create);
        if (!res) {
            ThrowErr(iso, res.error().message);
            return;
        }
        info.GetReturnValue().Set(MakeShmV8Handle(iso, ctx, std::move(*res)));
    });

    bind("_drainPending", [](const v8::FunctionCallbackInfo<v8::Value>& info) {
        const auto* b = static_cast<BridgeV8Box*>(info.Data().As<v8::External>()->Value());
        info.GetReturnValue().Set(b != nullptr && b->state && b->state->alive.load(std::memory_order_acquire)
                                          ? static_cast<double>(b->state->drainFallback())
                                          : 0.0);
    });

    return obj;
}

namespace {

#if defined(_WIN32)
    [[nodiscard]] auto GetSelfModuleHandle() noexcept -> HMODULE {
        HMODULE mod = nullptr;
        (void) GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                                  reinterpret_cast<LPCWSTR>(&GetSelfModuleHandle),
                                  &mod);
        return mod;
    }

    [[nodiscard]] auto IsQqntDllPath(const wchar_t* const rawPath) noexcept -> bool {
        if (rawPath == nullptr || rawPath[0] == L'\0')
            return false;
        std::wstring_view wv(rawPath);
        if (const auto pos = wv.find_last_of(L"\\/"); pos != std::wstring_view::npos) {
            wv.remove_prefix(pos + 1);
        }
        if (wv.size() == 8)
            return _wcsnicmp(wv.data(), L"QQNT.dll", 8) == 0;
        if (wv.size() == 4)
            return _wcsnicmp(wv.data(), L"QQNT", 4) == 0;
        return false;
    }

    [[nodiscard]] auto ResolveWinProc(const wchar_t* primaryDll, const wchar_t* fallbackDll, const char* name) noexcept
            -> void* {
        for (const wchar_t* dll: {primaryDll, fallbackDll}) {
            if (const auto mod = GetModuleHandleW(dll); mod != nullptr) {
                if (const auto fn = GetProcAddress(mod, name); fn != nullptr) {
                    return reinterpret_cast<void*>(fn);
                }
            }
        }
        return nullptr;
    }
#endif

    [[nodiscard]] auto ReadWeakContextRaw(const v8::Global<v8::Context>& g) noexcept -> v8::internal::Address {
        if (g.IsEmpty())
            return 0;
        const auto* slot = reinterpret_cast<const v8::internal::Address* const*>(&g);
        return (slot != nullptr && *slot != nullptr) ? **slot : 0;
    }

    enum class ContextTrust : std::uint8_t {
        NonWindow = 0, // Permanently non-main-world (preload/worker) -> safe to cache & skip forever
        UntrustedWindow,
        TrustedMainWorld,
    };

    [[nodiscard]] auto ClassifyContext(v8::Isolate* isolate, const v8::Local<v8::Context> ctx) -> ContextTrust {
        if (ctx.IsEmpty())
            return ContextTrust::NonWindow;
        const v8::TryCatch tc(isolate);
        const auto         global = ctx->Global();
        if (global.IsEmpty())
            return ContextTrust::NonWindow;
        v8::Local<v8::Value> winVal;
        if (!global->Get(ctx, v8::String::NewFromUtf8Literal(isolate, "window")).ToLocal(&winVal) ||
            !winVal->StrictEquals(global)) {
            return ContextTrust::NonWindow;
        }
        if (global->HasOwnProperty(ctx, v8::String::NewFromUtf8Literal(isolate, "__clovernt_ipc__")).FromMaybe(false) ||
            global->HasOwnProperty(ctx, v8::String::NewFromUtf8Literal(isolate, "clovernt")).FromMaybe(false)) {
            return ContextTrust::TrustedMainWorld;
        }
        v8::Local<v8::Value> locVal;
        if (global->Get(ctx, v8::String::NewFromUtf8Literal(isolate, "location")).ToLocal(&locVal) &&
            locVal->IsObject()) {
            v8::Local<v8::Value> protoVal;
            if (locVal.As<v8::Object>()
                        ->Get(ctx, v8::String::NewFromUtf8Literal(isolate, "protocol"))
                        .ToLocal(&protoVal) &&
                protoVal->IsString()) {
                const auto proto = ToStdString(isolate, protoVal);
                if (proto == "app:" || proto == "clover:") {
                    return ContextTrust::TrustedMainWorld;
                }
            }
        }
        return ContextTrust::UntrustedWindow;
    }

} // namespace

struct RendererAgent::Impl {
    std::atomic<bool>               started{false};
    std::atomic<bool>               qqntHooked{false};
    std::atomic<bool>               moduleBindAttempted{false};
    std::atomic<bool>               moduleBound{false};
    std::atomic<bool>               initPlatformHit{false};
    std::atomic<bool>               bridgeRetryAttempted{false};
    std::atomic<v8::Platform*>      v8Platform{nullptr};
    std::mutex                      mutex;
    BridgeIpc::NativeBridgeClient   bridgeClient;
    Subsystems::JsHookRuntime       jsHookRuntime;
    std::atomic<bool>               jsHookAttachAttempted{false};
    std::string                     jsHookAttachError;
    std::string                     bridgeConnectError;
    std::string                     shimBindSummary;
    std::shared_ptr<v8::TaskRunner> foregroundTaskRunner;

    std::atomic<v8::Isolate*>                             seenContextsIsolate{nullptr};
    std::array<v8::Global<v8::Context>, kContextCacheLen> seenContexts;
    std::size_t                                           seenContextsCursor{0};

    using SetFlagsFnSig             = void(const char*);
    using InitPlatformFnSig         = void(v8::Platform*);
    using CompileScriptFnSig        = v8::MaybeLocal<v8::Script>(v8::Local<v8::Context>,
                                                                 v8::ScriptCompiler::Source*,
                                                                 v8::ScriptCompiler::CompileOptions,
                                                                 v8::ScriptCompiler::NoCacheReason);
    using CompileUnboundScriptFnSig = v8::MaybeLocal<v8::UnboundScript>(v8::Isolate*,
                                                                        v8::ScriptCompiler::Source*,
                                                                        v8::ScriptCompiler::CompileOptions,
                                                                        v8::ScriptCompiler::NoCacheReason);
#if defined(_WIN32)
    using LoadLibraryExWSig = HMODULE                          WINAPI(LPCWSTR, HANDLE, DWORD);
    std::optional<Mortis::InlineHookHandle<LoadLibraryExWSig>> loadLibraryExWHook;
#endif

    std::atomic<SetFlagsFnSig*>                                        setFlagsFn{nullptr};
    std::optional<Mortis::InlineHookHandle<InitPlatformFnSig>>         initPlatformHook;
    std::optional<Mortis::InlineHookHandle<CompileScriptFnSig>>        compileScriptHook;
    std::optional<Mortis::InlineHookHandle<CompileUnboundScriptFnSig>> compileUnboundScriptHook;

    std::atomic<std::uint32_t>       inFlight{0};
    static inline std::atomic<Impl*> sSelf{nullptr};

    [[nodiscard]] bool isContextCached(v8::Isolate* isolate, const v8::Local<v8::Context> ctx) const noexcept {
        if (seenContextsIsolate.load(std::memory_order_acquire) != isolate) {
            return false;
        }
        const auto raw = JsHook::V8AbiLayout::unwrapData(ctx);
        if (raw == 0)
            return false;
        for (const auto& g: seenContexts) {
            if (ReadWeakContextRaw(g) == raw) {
                return true;
            }
        }
        return false;
    }

    void cacheContext(v8::Isolate* isolate, const v8::Local<v8::Context> ctx) noexcept {
        auto* cachedIso = seenContextsIsolate.load(std::memory_order_acquire);
        if (cachedIso != nullptr && cachedIso != isolate) {
            return;
        }
        const auto raw = JsHook::V8AbiLayout::unwrapData(ctx);
        if (raw == 0)
            return;
        for (const auto& g: seenContexts) {
            if (ReadWeakContextRaw(g) == raw)
                return;
        }
        std::size_t slot = kContextCacheLen;
        for (std::size_t i = 0; i < kContextCacheLen; ++i) {
            if (seenContexts[i].IsEmpty()) {
                slot = i;
                break;
            }
        }
        if (slot == kContextCacheLen) {
            slot               = seenContextsCursor;
            seenContextsCursor = (seenContextsCursor + 1) % kContextCacheLen;
        }
        seenContexts[slot].Reset(isolate, ctx);
        seenContexts[slot].SetWeak();
        seenContextsIsolate.store(isolate, std::memory_order_release);
    }

    static void DetourInitPlatform(Mortis::OriginalFunction<InitPlatformFnSig>& orig, v8::Platform* platform) {
        if (auto* self = sSelf.load(std::memory_order_acquire); self != nullptr) {
            self->initPlatformHit.store(true, std::memory_order_release);
            if (auto* setFlags = self->setFlagsFn.load(std::memory_order_acquire); setFlags != nullptr) {
                setFlags("--no-lazy --no-concurrent-sparkplug");
            }
            if (platform != nullptr) {
                self->v8Platform.store(platform, std::memory_order_release);
            }
        }
        orig(platform);
    }

    void maybeAttachToContext(v8::Isolate* isolate, v8::Local<v8::Context> explicitCtx = {}) {
        if (isolate == nullptr || !started.load(std::memory_order_acquire)) {
            return;
        }
        if (!moduleBound.load(std::memory_order_acquire)) {
            bindShimAndConnectBridge();
            if (!moduleBound.load(std::memory_order_acquire))
                return;
        }

        if (!explicitCtx.IsEmpty() && isContextCached(isolate, explicitCtx)) {
            return;
        }

        const v8::HandleScope hs(isolate);
        const auto            ctx = !explicitCtx.IsEmpty() ? explicitCtx : isolate->GetCurrentContext();
        if (ctx.IsEmpty() || isContextCached(isolate, ctx)) {
            return;
        }
        const auto global = ctx->Global();
        if (global.IsEmpty())
            return;

        const auto bridgeKey = v8::String::NewFromUtf8Literal(isolate, "__cloverntNativeBridge__");
        if (global->HasOwnProperty(ctx, bridgeKey).FromMaybe(false)) {
            cacheContext(isolate, ctx);
            return;
        }
        const auto trust = ClassifyContext(isolate, ctx);
        if (trust == ContextTrust::NonWindow) {
            cacheContext(isolate, ctx);
            return;
        }
        if (trust != ContextTrust::TrustedMainWorld) {
            return;
        }

        const v8::Context::Scope cs(ctx);
        const v8::TryCatch       tc(isolate);

        if (!foregroundTaskRunner) {
            if (auto* plat = v8Platform.load(std::memory_order_acquire); plat != nullptr) {
                foregroundTaskRunner = plat->GetForegroundTaskRunner(isolate);
            }
        }

        if (!jsHookAttachAttempted.exchange(true, std::memory_order_acq_rel)) {
            if (auto res = jsHookRuntime.ensureAttached(isolate, ctx, true); !res) {
                std::lock_guard lock(mutex);
                jsHookAttachError = res.error().message;
            }
        }

        if (jsHookRuntime.isReady()) {
            if (v8::Local<v8::Object> jhObj;
                JsHook::CreateJsHookV8Object(isolate, ctx, &jsHookRuntime, "renderer").ToLocal(&jhObj)) {
                v8::PropertyDescriptor desc(jhObj, false);
                (void) global->DefineProperty(
                        ctx, v8::String::NewFromUtf8Literal(isolate, "__cloverntNativeJsHook__"), desc);
            }
        }

        if (!bridgeClient.isConnected() && !bridgeRetryAttempted.exchange(true, std::memory_order_acq_rel)) {
            if (auto br = bridgeClient.connect({}, 50); !br) {
                std::lock_guard lock(mutex);
                if (bridgeConnectError.empty())
                    bridgeConnectError = br.error().message;
            } else {
                std::lock_guard lock(mutex);
                bridgeConnectError.clear();
            }
        }
        if (v8::Local<v8::Object> brObj;
            CreateNativeBridgeV8Object(isolate, ctx, &bridgeClient, foregroundTaskRunner).ToLocal(&brObj)) {
            v8::PropertyDescriptor desc(brObj, false);
            (void) global->DefineProperty(ctx, bridgeKey, desc);
        }

        {
            const auto  diag = v8::Object::New(isolate);
            const auto  st   = jsHookRuntime.status();
            std::string errCopy, bindCopy, bridgeErrCopy;
            {
                std::lock_guard lock(mutex);
                errCopy       = jsHookAttachError;
                bindCopy      = shimBindSummary;
                bridgeErrCopy = bridgeConnectError;
            }
            const auto brStats = bridgeClient.stats();
            WriteProp(isolate, ctx, diag, "jsHookReady", v8::Boolean::New(isolate, st.ready));
            WriteProp(isolate, ctx, diag, "compilerHooked", v8::Boolean::New(isolate, st.compilerHooked));
            WriteProp(isolate, ctx, diag, "abiSummary", Str(isolate, st.abiSummary));
            WriteProp(isolate, ctx, diag, "jsHookError", Str(isolate, errCopy));
            WriteProp(isolate, ctx, diag, "shimBind", Str(isolate, bindCopy));
            WriteProp(isolate,
                    ctx,
                    diag,
                    "initPlatformHit",
                    v8::Boolean::New(isolate, initPlatformHit.load(std::memory_order_acquire)));
            WriteProp(isolate, ctx, diag, "bridgeConnected", v8::Boolean::New(isolate, bridgeClient.isConnected()));
            WriteProp(isolate, ctx, diag, "bridgeEndpoint", Str(isolate, brStats.endpoint));
            WriteProp(isolate, ctx, diag, "bridgeError", Str(isolate, bridgeErrCopy));
            v8::PropertyDescriptor desc(diag, false);
            (void) global->DefineProperty(
                    ctx, v8::String::NewFromUtf8Literal(isolate, "__cloverntRendererDiag__"), desc);
        }

        cacheContext(isolate, ctx);
    }

    static v8::MaybeLocal<v8::Script> DetourCompileScript(Mortis::OriginalFunction<CompileScriptFnSig>& orig,
                                                          v8::Local<v8::Context>                        context,
                                                          v8::ScriptCompiler::Source*                   source,
                                                          v8::ScriptCompiler::CompileOptions            options,
                                                          v8::ScriptCompiler::NoCacheReason             reason) {
        if (auto* self = sSelf.load(std::memory_order_acquire); self != nullptr && !context.IsEmpty()) {
            self->inFlight.fetch_add(1, std::memory_order_acq_rel);
            struct Guard {
                std::atomic<std::uint32_t>* cnt;
                ~Guard() {
                    cnt->fetch_sub(1, std::memory_order_release);
                }
            } guard{&self->inFlight};
            static thread_local bool sInAttach = false;
            if (!sInAttach && self->started.load(std::memory_order_acquire)) {
                sInAttach = true;
                self->maybeAttachToContext(v8::Isolate::GetCurrent(), context);
                sInAttach = false;
            }
        }
        return orig(context, source, options, reason);
    }

    static v8::MaybeLocal<v8::UnboundScript>
    DetourCompileUnboundScript(const Mortis::OriginalFunction<CompileUnboundScriptFnSig>& orig,
                               v8::Isolate*                                               isolate,
                               v8::ScriptCompiler::Source*                                source,
                               const v8::ScriptCompiler::CompileOptions                   options,
                               const v8::ScriptCompiler::NoCacheReason                    reason) {
        if (auto* self = sSelf.load(std::memory_order_acquire); self != nullptr && isolate != nullptr) {
            self->inFlight.fetch_add(1, std::memory_order_acq_rel);
            struct Guard {
                std::atomic<std::uint32_t>* cnt;
                ~Guard() {
                    cnt->fetch_sub(1, std::memory_order_release);
                }
            } guard{&self->inFlight};
            thread_local bool sInAttach = false;
            if (!sInAttach && self->started.load(std::memory_order_acquire)) {
                sInAttach = true;
                self->maybeAttachToContext(isolate, {});
                sInAttach = false;
            }
        }
        return orig(isolate, source, options, reason);
    }

#if defined(_WIN32)
    void installDirectV8Hooks(HMODULE const qqntMod) {
        if (qqntMod == nullptr)
            return;
        auto directProc = [&](const char* mangled) -> void* {
            return reinterpret_cast<void*>(GetProcAddress(qqntMod, mangled));
        };
        if (void* pSetFlags = directProc("?SetFlagsFromString@V8@v8@@SAXPEBD@Z"); pSetFlags != nullptr) {
            setFlagsFn.store(reinterpret_cast<SetFlagsFnSig*>(pSetFlags), std::memory_order_release);
        }
        if (!initPlatformHook.has_value()) {
            if (void* p = directProc("?InitializePlatform@V8@v8@@SAXPEAVPlatform@2@@Z"); p != nullptr) {
                if (auto h = Mortis::InlineHook::Create<InitPlatformFnSig>(reinterpret_cast<Mortis::Address>(p),
                                                                           &DetourInitPlatform)) {
                    initPlatformHook.emplace(std::move(*h));
                }
            }
        }
        if (!compileScriptHook.has_value()) {
            if (void* p =
                        directProc("?Compile@ScriptCompiler@v8@@SA?AV?$MaybeLocal@VScript@v8@@@2@"
                                   "V?$Local@VContext@v8@@@2@PEAVSource@12@W4CompileOptions@12@W4NoCacheReason@12@@Z");
                p != nullptr) {
                if (auto h = Mortis::InlineHook::Create<CompileScriptFnSig>(reinterpret_cast<Mortis::Address>(p),
                                                                            &DetourCompileScript)) {
                    compileScriptHook.emplace(std::move(*h));
                }
            }
        }
        if (!compileUnboundScriptHook.has_value()) {
            if (void* p = directProc("?CompileUnboundScript@ScriptCompiler@v8@@SA?AV?$MaybeLocal@VUnboundScript@v8@@@2@"
                                     "PEAVIsolate@2@PEAVSource@12@W4CompileOptions@12@W4NoCacheReason@12@@Z");
                p != nullptr) {
                if (auto h = Mortis::InlineHook::Create<CompileUnboundScriptFnSig>(reinterpret_cast<Mortis::Address>(p),
                                                                                   &DetourCompileUnboundScript)) {
                    compileUnboundScriptHook.emplace(std::move(*h));
                }
            }
        }
    }
#endif

    void bindShimAndConnectBridge() {
#if !defined(CloverNT_HEADLESS_MODE)
        if (moduleBindAttempted.exchange(true, std::memory_order_acq_rel))
            return;
        Shim::RefreshExports();
    #if defined(_WIN32)
        if (HMODULE selfMod = GetSelfModuleHandle(); selfMod != nullptr) {
            auto            bindRes = Shim::BindModule(selfMod,
                                                       Shim::BindOptions{
                                                               .moduleLabel     = "CloverRenderer",
                                                               .installTripwire = false,
                                                               .strict          = false,
                                                       });
            std::lock_guard lock(mutex);
            shimBindSummary = bindRes ? std::format("direct={},shimmed={},unresolved={}",
                                                    bindRes->directCount,
                                                    bindRes->shimmedCount,
                                                    bindRes->unresolved.size())
                                      : "error:" + bindRes.error().message;
        }
    #endif

        if (!setFlagsFn.load(std::memory_order_acquire)) {
            if (void* p = Shim::Resolve("v8::V8::SetFlagsFromString(char const*)"); p != nullptr) {
                setFlagsFn.store(reinterpret_cast<SetFlagsFnSig*>(p), std::memory_order_release);
            }
        }
        if (!initPlatformHook.has_value()) {
            if (void* p = Shim::Resolve("v8::V8::InitializePlatform(v8::Platform*)"); p != nullptr) {
                if (auto h = Mortis::InlineHook::Create<InitPlatformFnSig>(reinterpret_cast<Mortis::Address>(p),
                                                                           &DetourInitPlatform)) {
                    initPlatformHook.emplace(std::move(*h));
                }
            }
        }
        if (!compileScriptHook.has_value()) {
            if (void* p = Shim::Resolve("v8::ScriptCompiler::Compile(v8::Local<v8::Context>, "
                                        "v8::ScriptCompiler::Source*, v8::ScriptCompiler::CompileOptions, "
                                        "v8::ScriptCompiler::NoCacheReason)");
                p != nullptr) {
                if (auto h = Mortis::InlineHook::Create<CompileScriptFnSig>(reinterpret_cast<Mortis::Address>(p),
                                                                            &DetourCompileScript)) {
                    compileScriptHook.emplace(std::move(*h));
                }
            }
        }
        if (!compileUnboundScriptHook.has_value()) {
            if (void* p = Shim::Resolve("v8::ScriptCompiler::CompileUnboundScript(v8::Isolate*, "
                                        "v8::ScriptCompiler::Source*, v8::ScriptCompiler::CompileOptions, "
                                        "v8::ScriptCompiler::NoCacheReason)");
                p != nullptr) {
                if (auto h = Mortis::InlineHook::Create<CompileUnboundScriptFnSig>(reinterpret_cast<Mortis::Address>(p),
                                                                                   &DetourCompileUnboundScript)) {
                    compileUnboundScriptHook.emplace(std::move(*h));
                }
            }
        }

        moduleBound.store(true, std::memory_order_release);

        if (!bridgeClient.isConnected()) {
            if (auto br = bridgeClient.connect({}, 150); !br) {
                std::lock_guard lock(mutex);
                bridgeConnectError = br.error().message;
            } else {
                std::lock_guard lock(mutex);
                bridgeConnectError.clear();
            }
        }
#endif
    }

#if defined(_WIN32)
    void onQqntLoaded(HMODULE const qqntMod) {
        if (qqntMod == nullptr || qqntHooked.exchange(true, std::memory_order_acq_rel))
            return;
        installDirectV8Hooks(qqntMod);
        bindShimAndConnectBridge();
    }

    static HMODULE WINAPI DetourLoadLibraryExW(Mortis::OriginalFunction<LoadLibraryExWSig>& orig,
                                               LPCWSTR                                      lpLibFileName,
                                               HANDLE                                       hFile,
                                               DWORD                                        dwFlags) {
        const HMODULE   mod  = orig(lpLibFileName, hFile, dwFlags);
        auto* const     self = sSelf.load(std::memory_order_acquire);
        constexpr DWORD kNonExecFlags =
                LOAD_LIBRARY_AS_DATAFILE | LOAD_LIBRARY_AS_DATAFILE_EXCLUSIVE | LOAD_LIBRARY_AS_IMAGE_RESOURCE;
        if (mod != nullptr && self != nullptr && !self->qqntHooked.load(std::memory_order_relaxed) &&
            lpLibFileName != nullptr && (dwFlags & kNonExecFlags) == 0 && IsQqntDllPath(lpLibFileName)) {
            self->inFlight.fetch_add(1, std::memory_order_acq_rel);
            struct Guard {
                std::atomic<std::uint32_t>* cnt;
                ~Guard() {
                    cnt->fetch_sub(1, std::memory_order_release);
                }
            } guard{&self->inFlight};
            thread_local bool sInQqntHook = false;
            if (!sInQqntHook && self->started.load(std::memory_order_acquire)) {
                sInQqntHook = true;
                self->onQqntLoaded(mod);
                sInQqntHook = false;
            }
        }
        return mod;
    }
#endif

    void armHooksDirectly() {
#if !defined(CloverNT_HEADLESS_MODE)
    #if defined(_WIN32)
        if (HMODULE qqntMod = GetModuleHandleW(L"QQNT.dll"); qqntMod != nullptr) {
            qqntHooked.store(true, std::memory_order_release);
            installDirectV8Hooks(qqntMod);
            return;
        }
        if (void* llExW = ResolveWinProc(L"kernelbase.dll", L"kernel32.dll", "LoadLibraryExW"); llExW != nullptr) {
            if (auto h = Mortis::InlineHook::Create<LoadLibraryExWSig>(reinterpret_cast<Mortis::Address>(llExW),
                                                                       &DetourLoadLibraryExW)) {
                loadLibraryExWHook.emplace(std::move(*h));
            }
        }
        if (const auto qqntMod = GetModuleHandleW(L"QQNT.dll");
            qqntMod != nullptr && !qqntHooked.exchange(true, std::memory_order_acq_rel)) {
            installDirectV8Hooks(qqntMod);
        }
    #else
        bindShimAndConnectBridge();
    #endif
#endif
    }
};

RendererAgent::RendererAgent() : mImpl(std::make_unique<Impl>()) {}

RendererAgent::~RendererAgent() {
    stop();
}

auto RendererAgent::Instance() -> RendererAgent& {
    static RendererAgent agent;
    return agent;
}

bool RendererAgent::IsRendererProcess() noexcept {
#if defined(_WIN32)
    const wchar_t* cmd = GetCommandLineW();
    if (cmd == nullptr)
        return false;
    const std::wstring_view sv(cmd);
    return sv.find(L"--type=renderer") != std::wstring_view::npos &&
           sv.find(L"--type=gpu-process") == std::wstring_view::npos &&
           sv.find(L"--type=utility") == std::wstring_view::npos;
#elif defined(__APPLE__)
    int    argc = *_NSGetArgc();
    char** argv = *_NSGetArgv();
    for (int i = 1; i < argc; ++i) {
        if (argv[i] != nullptr && std::string_view(argv[i]) == "--type=renderer")
            return true;
    }
    return false;
#else
    std::ifstream f("/proc/self/cmdline", std::ios::binary);
    std::string   buf((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    return buf.find("--type=renderer") != std::string::npos;
#endif
}

void RendererAgent::start() {
    if (mImpl->started.exchange(true, std::memory_order_acq_rel))
        return;
    Impl::sSelf.store(mImpl.get(), std::memory_order_release);
    mImpl->armHooksDirectly();
}

void RendererAgent::stop() noexcept {
    if (!mImpl || !mImpl->started.exchange(false, std::memory_order_acq_rel))
        return;
#if defined(_WIN32)
    mImpl->loadLibraryExWHook.reset();
#endif
    mImpl->compileUnboundScriptHook.reset();
    mImpl->compileScriptHook.reset();
    mImpl->initPlatformHook.reset();
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(200);
    while (mImpl->inFlight.load(std::memory_order_acquire) > 0 && std::chrono::steady_clock::now() < deadline) {
#if defined(_WIN32)
        SwitchToThread();
#else
        sched_yield();
#endif
    }
    mImpl->jsHookRuntime.detachIsolate();
    mImpl->seenContextsIsolate.store(nullptr, std::memory_order_release);
    for (auto& g: mImpl->seenContexts)
        g.Reset();
    mImpl->bridgeClient.disconnect();
    mImpl->foregroundTaskRunner.reset();
    auto* expected = mImpl.get();
    Impl::sSelf.compare_exchange_strong(expected, nullptr, std::memory_order_acq_rel);
}

} // namespace CloverNT::Core::Renderer
