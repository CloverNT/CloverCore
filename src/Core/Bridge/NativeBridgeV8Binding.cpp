#include <CloverNT/Core/Bridge/NativeBridgeV8Binding.hpp>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <limits>
#include <memory>
#include <optional>
#include <ranges>
#include <string>
#include <string_view>
#include <type_traits>
#include <unordered_map>
#include <utility>
#include <vector>

namespace CloverNT::Core::BridgeIpc {

namespace {

    constexpr std::size_t kMaxBridgeDepth = 64;
    constexpr double      kMaxSafeJsInt   = 9007199254740991.0;

    template <class Fn>
    class FnTask final : public v8::Task {
    public:
        explicit FnTask(Fn&& fn) : mFn(std::forward<Fn>(fn)) {}
        void Run() override {
            mFn();
        }

    private:
        Fn mFn;
    };

    struct PopGuard {
        v8::LocalVector<v8::Object>* stack;
        ~PopGuard() {
            stack->pop_back();
        }
    };

    [[nodiscard]] auto ToV8String(v8::Isolate* isolate, const std::string_view sv) -> v8::Local<v8::String> {
        if (sv.size() > static_cast<std::size_t>(std::numeric_limits<int>::max())) {
            return v8::String::Empty(isolate);
        }
        return v8::String::NewFromUtf8(isolate, sv.data(), v8::NewStringType::kNormal, static_cast<int>(sv.size()))
                .FromMaybe(v8::String::Empty(isolate));
    }

    [[nodiscard]] auto ToStdString(v8::Isolate* isolate, const v8::Local<v8::Value> val) -> std::string {
        if (val.IsEmpty() || val->IsNullOrUndefined()) {
            return {};
        }
        const v8::String::Utf8Value utf8(isolate, val);
        return *utf8 ? std::string(*utf8, static_cast<std::size_t>(utf8.length())) : std::string{};
    }

    template <std::size_t N>
    void WriteProperty(v8::Isolate*                 isolate,
                       const v8::Local<v8::Context> ctx,
                       const v8::Local<v8::Object>  obj,
                       const char (&key)[N],
                       const v8::Local<v8::Value> val) {
        (void) obj->CreateDataProperty(
                ctx, v8::String::NewFromUtf8Literal(isolate, key, v8::NewStringType::kInternalized), val);
    }

    void WriteDynamicProperty(v8::Isolate*                 isolate,
                              const v8::Local<v8::Context> ctx,
                              const v8::Local<v8::Object>  obj,
                              const std::string_view       key,
                              const v8::Local<v8::Value>   val) {
        (void) obj->CreateDataProperty(ctx, ToV8String(isolate, key), val);
    }

    void ThrowError(v8::Isolate* isolate, const std::string_view msg) {
        if (!isolate->HasPendingException()) {
            isolate->ThrowException(v8::Exception::Error(ToV8String(isolate, msg)));
        }
    }

    [[nodiscard]] bool
    TryReadSafeSize(const v8::Local<v8::Context> ctx, const v8::Local<v8::Value> val, std::size_t& out) {
        if (val.IsEmpty() || !val->IsNumber()) {
            return false;
        }
        double d = 0.0;
        if (!val->NumberValue(ctx).To(&d) || !std::isfinite(d) || d < 0.0 || d > kMaxSafeJsInt || std::trunc(d) != d) {
            return false;
        }
        if (d > static_cast<double>(std::numeric_limits<std::size_t>::max())) {
            return false;
        }
        out = static_cast<std::size_t>(d);
        return true;
    }

    void PerformContextMicrotaskCheckpoint(v8::Isolate* isolate, const v8::Local<v8::Context> ctx) {
        if (auto* mq = ctx->GetMicrotaskQueue(); mq != nullptr) {
            mq->PerformCheckpoint(isolate);
        } else {
            isolate->PerformMicrotaskCheckpoint();
        }
    }

    [[nodiscard]] auto MakeArrayBufferCopy(v8::Isolate* isolate, const void* data, const std::size_t size)
            -> v8::Local<v8::ArrayBuffer> {
        if (size == 0 || data == nullptr) {
            return v8::ArrayBuffer::New(isolate, size);
        }
        const auto ab = v8::ArrayBuffer::New(isolate, size, v8::BackingStoreInitializationMode::kUninitialized);
        if (void* dst = ab->Data(); dst != nullptr) {
            std::memcpy(dst, data, size);
        }
        return ab;
    }

    [[nodiscard]] auto MakeUint8Array(v8::Isolate* isolate, const void* data, const std::size_t size)
            -> v8::Local<v8::Uint8Array> {
        return v8::Uint8Array::New(MakeArrayBufferCopy(isolate, data, size), 0, size);
    }

    [[nodiscard]] auto V8ToBridgeValueImpl(v8::Isolate*                 isolate,
                                           const v8::Local<v8::Context> ctx,
                                           const v8::Local<v8::Value>   val,
                                           v8::LocalVector<v8::Object>& activeObjects,
                                           const std::size_t            depth) -> Expected<Reflect::BridgeValue> {
        if (depth > kMaxBridgeDepth) {
            return Reflect::BridgeUnexpected(Reflect::BridgeErrorCode::DepthExceeded,
                                             "maximum nesting depth (64) exceeded");
        }
        if (val.IsEmpty() || val->IsUndefined() || val->IsNull() || val->IsFunction()) {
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
            if (std::isfinite(d) && std::trunc(d) == d && d >= -kMaxSafeJsInt && d <= kMaxSafeJsInt) {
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
            if (!bytes.empty()) {
                (void) view->CopyContents(bytes.data(), bytes.size());
            }
            return Reflect::BridgeValue{std::move(bytes)};
        }
        if (val->IsArrayBuffer()) {
            const auto                  ab = val.As<v8::ArrayBuffer>();
            Reflect::BridgeValue::Bytes bytes(ab->ByteLength());
            if (!bytes.empty()) {
                if (const void* src = ab->Data(); src != nullptr) {
                    std::memcpy(bytes.data(), src, bytes.size());
                }
            }
            return Reflect::BridgeValue{std::move(bytes)};
        }
        if (val->IsSharedArrayBuffer()) {
            const auto                  sab = val.As<v8::SharedArrayBuffer>();
            Reflect::BridgeValue::Bytes bytes(sab->ByteLength());
            if (!bytes.empty()) {
                if (const void* src = sab->Data(); src != nullptr) {
                    std::memcpy(bytes.data(), src, bytes.size());
                }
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
            const PopGuard popGuard{&activeObjects};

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
            const PopGuard popGuard{&activeObjects};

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
                if (!keys->Get(ctx, i).ToLocal(&kVal) || !obj->Get(ctx, kVal).ToLocal(&pVal)) {
                    return Reflect::BridgeUnexpected(Reflect::BridgeErrorCode::ExecutionFailed,
                                                     "failed reading object property");
                }
                if (pVal->IsUndefined() || pVal->IsFunction()) {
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
        v8::LocalVector<v8::Object> activeObjects(isolate);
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
                        return ToV8String(isolate, alt);
                    } else if constexpr (std::same_as<Alt, Reflect::BridgeValue::Bytes>) {
                        return MakeUint8Array(isolate, alt.data(), alt.size());
                    } else if constexpr (std::same_as<Alt, Reflect::BridgeTypedBytes>) {
                        const auto sp = alt.buffer.alive() ? alt.buffer.span() : std::span<const std::byte>{};
                        const auto ab = MakeArrayBufferCopy(isolate, sp.data(), sp.size());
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
                            WriteDynamicProperty(isolate, ctx, obj, k, BridgeValueToV8(isolate, ctx, v, depth + 1));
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
            out.resize(ab->ByteLength());
            if (!out.empty()) {
                if (const void* src = ab->Data(); src != nullptr) {
                    std::memcpy(out.data(), src, out.size());
                }
            }
            return true;
        }
        if (val->IsSharedArrayBuffer()) {
            const auto sab = val.As<v8::SharedArrayBuffer>();
            out.resize(sab->ByteLength());
            if (!out.empty()) {
                if (const void* src = sab->Data(); src != nullptr) {
                    std::memcpy(out.data(), src, out.size());
                }
            }
            return true;
        }
        return false;
    }

    struct SharedMemoryBinding {
        std::shared_ptr<NativeSharedMemory> shm;
        v8::Global<v8::External>            weakExternal;
    };

    [[nodiscard]] auto CreateSharedMemoryObject(v8::Isolate*                        isolate,
                                                const v8::Local<v8::Context>        ctx,
                                                std::shared_ptr<NativeSharedMemory> shm) -> v8::Local<v8::Object> {
        const auto obj     = v8::Object::New(isolate);
        auto*      binding = new SharedMemoryBinding{.shm = std::move(shm), .weakExternal = {}};
        const auto ext     = v8::External::New(isolate, binding);
        binding->weakExternal.Reset(isolate, ext);
        binding->weakExternal.SetWeak(
                binding,
                [](const v8::WeakCallbackInfo<SharedMemoryBinding>& info) {
                    auto* b = info.GetParameter();
                    b->weakExternal.Reset();
                    delete b;
                },
                v8::WeakCallbackType::kParameter);

        WriteProperty(
                isolate, ctx, obj, "byteLength", v8::Number::New(isolate, static_cast<double>(binding->shm->size())));
        WriteProperty(isolate, ctx, obj, "osName", ToV8String(isolate, binding->shm->osName()));

        auto bind = [&]<std::size_t N>(const char (&name)[N], const v8::FunctionCallback cb) {
            if (v8::Local<v8::Function> fn; v8::Function::New(ctx, cb, ext).ToLocal(&fn)) {
                WriteProperty(isolate, ctx, obj, name, fn);
            }
        };

        bind("read", [](const v8::FunctionCallbackInfo<v8::Value>& info) {
            auto*       iso = info.GetIsolate();
            const auto  c   = iso->GetCurrentContext();
            const auto* b   = static_cast<SharedMemoryBinding*>(info.Data().As<v8::External>()->Value());
            if (b == nullptr || !b->shm || !b->shm->valid()) {
                ThrowError(iso, "NativeSharedMemory handle is closed");
                return;
            }
            const auto  total = b->shm->size();
            std::size_t off   = 0;
            if (info.Length() >= 1 && !info[0]->IsUndefined()) {
                if (!TryReadSafeSize(c, info[0], off)) {
                    ThrowError(iso, "SharedMemory read offset must be a non-negative safe integer");
                    return;
                }
            }
            if (off > total) {
                ThrowError(iso, "SharedMemory read offset out of bounds");
                return;
            }
            std::size_t len = total - off;
            if (info.Length() >= 2 && !info[1]->IsUndefined()) {
                std::size_t reqLen = 0;
                if (!TryReadSafeSize(c, info[1], reqLen)) {
                    ThrowError(iso, "SharedMemory read length must be a non-negative safe integer");
                    return;
                }
                len = std::min(reqLen, total - off);
            }
            info.GetReturnValue().Set(MakeUint8Array(iso, b->shm->data() + off, len));
        });

        bind("write", [](const v8::FunctionCallbackInfo<v8::Value>& info) {
            auto*       iso = info.GetIsolate();
            const auto  c   = iso->GetCurrentContext();
            const auto* b   = static_cast<SharedMemoryBinding*>(info.Data().As<v8::External>()->Value());
            if (b == nullptr || !b->shm || !b->shm->valid()) {
                ThrowError(iso, "NativeSharedMemory handle is closed");
                return;
            }
            if (info.Length() < 1) {
                ThrowError(iso, "SharedMemory.write(data, offset?) requires data");
                return;
            }
            std::size_t off = 0;
            if (info.Length() >= 2 && !info[1]->IsUndefined()) {
                if (!TryReadSafeSize(c, info[1], off)) {
                    ThrowError(iso, "SharedMemory write offset must be a non-negative safe integer");
                    return;
                }
            }
            const std::size_t total = b->shm->size();
            const auto        src   = info[0];
            if (src->IsArrayBufferView()) {
                const auto        view = src.As<v8::ArrayBufferView>();
                const std::size_t len  = view->ByteLength();
                if (off > total || len > total - off) {
                    ThrowError(iso, "SharedMemory write exceeds segment byteLength");
                    return;
                }
                if (len > 0) {
                    (void) view->CopyContents(b->shm->data() + off, len);
                }
                info.GetReturnValue().Set(static_cast<double>(len));
                return;
            }
            if (src->IsArrayBuffer() || src->IsSharedArrayBuffer()) {
                const std::size_t len = src->IsArrayBuffer() ? src.As<v8::ArrayBuffer>()->ByteLength()
                                                             : src.As<v8::SharedArrayBuffer>()->ByteLength();
                if (off > total || len > total - off) {
                    ThrowError(iso, "SharedMemory write exceeds segment byteLength");
                    return;
                }
                if (len > 0) {
                    const void* ptr = src->IsArrayBuffer() ? src.As<v8::ArrayBuffer>()->Data()
                                                           : src.As<v8::SharedArrayBuffer>()->Data();
                    if (ptr != nullptr) {
                        std::memcpy(b->shm->data() + off, ptr, len);
                    }
                }
                info.GetReturnValue().Set(static_cast<double>(len));
                return;
            }
            ThrowError(iso, "SharedMemory.write expects a TypedArray or ArrayBuffer");
        });

        bind("readInt32", [](const v8::FunctionCallbackInfo<v8::Value>& info) {
            auto*       iso = info.GetIsolate();
            const auto  c   = iso->GetCurrentContext();
            const auto* b   = static_cast<SharedMemoryBinding*>(info.Data().As<v8::External>()->Value());
            if (b == nullptr || !b->shm || !b->shm->valid()) {
                ThrowError(iso, "NativeSharedMemory handle is closed");
                return;
            }
            std::size_t off = 0;
            if (info.Length() >= 1 && !info[0]->IsUndefined()) {
                if (!TryReadSafeSize(c, info[0], off)) {
                    ThrowError(iso, "SharedMemory readInt32 offset must be a non-negative safe integer");
                    return;
                }
            }
            const std::size_t total = b->shm->size();
            if (total < 4 || off > total - 4 || (off & 3u) != 0) {
                ThrowError(iso, "SharedMemory readInt32 offset unaligned or out of bounds");
                return;
            }
            const auto val = std::atomic_ref(*reinterpret_cast<std::int32_t*>(b->shm->data() + off))
                                     .load(std::memory_order_acquire);
            info.GetReturnValue().Set(val);
        });

        bind("writeInt32", [](const v8::FunctionCallbackInfo<v8::Value>& info) {
            auto*       iso = info.GetIsolate();
            const auto  c   = iso->GetCurrentContext();
            const auto* b   = static_cast<SharedMemoryBinding*>(info.Data().As<v8::External>()->Value());
            if (b == nullptr || !b->shm || !b->shm->valid()) {
                ThrowError(iso, "NativeSharedMemory handle is closed");
                return;
            }
            if (info.Length() < 2) {
                ThrowError(iso, "SharedMemory.writeInt32(byteOffset, value) requires 2 arguments");
                return;
            }
            std::size_t off = 0;
            if (!TryReadSafeSize(c, info[0], off)) {
                ThrowError(iso, "SharedMemory writeInt32 offset must be a non-negative safe integer");
                return;
            }
            std::int32_t val = 0;
            if (!info[1]->Int32Value(c).To(&val)) {
                return;
            }
            const std::size_t total = b->shm->size();
            if (total < 4 || off > total - 4 || (off & 3u) != 0) {
                ThrowError(iso, "SharedMemory writeInt32 offset unaligned or out of bounds");
                return;
            }
            std::atomic_ref(*reinterpret_cast<std::int32_t*>(b->shm->data() + off))
                    .store(val, std::memory_order_release);
        });

        bind("close", [](const v8::FunctionCallbackInfo<v8::Value>& info) {
            if (auto* b = static_cast<SharedMemoryBinding*>(info.Data().As<v8::External>()->Value()); b != nullptr) {
                b->shm.reset();
            }
        });

        return obj;
    }

    struct NativeBridgeV8State {
        v8::Isolate*                       isolate{nullptr};
        v8::Global<v8::Context>            context;
        NativeBridgeClient*                client{nullptr};
        std::shared_ptr<std::atomic<bool>> clientAlive;
        std::shared_ptr<v8::TaskRunner>    taskRunner;
        std::atomic<bool>                  alive{true};

        std::atomic<std::uint64_t>                                           nextResolverId{1};
        std::unordered_map<std::uint64_t, v8::Global<v8::Promise::Resolver>> pendingResolvers;
        std::unordered_map<std::uint64_t, v8::Global<v8::Function>>          streamCallbacks;

        [[nodiscard]] bool isClientAlive() const noexcept {
            return alive.load(std::memory_order_acquire) && client != nullptr &&
                   (!clientAlive || clientAlive->load(std::memory_order_acquire));
        }

        void teardownOnV8Thread() {
            const bool canUnsub = client != nullptr && (!clientAlive || clientAlive->load(std::memory_order_acquire));
            alive.store(false, std::memory_order_release);
            context.Reset();
            for (auto& gRes: pendingResolvers | std::views::values) {
                gRes.Reset();
            }
            pendingResolvers.clear();
            for (auto& [subId, fn]: streamCallbacks) {
                fn.Reset();
                if (canUnsub) {
                    client->unsubscribeStreamAsync(subId);
                }
            }
            streamCallbacks.clear();
        }

        template <class Fn>
        void postToMainThread(Fn&& task) {
            if (!alive.load(std::memory_order_acquire) || !taskRunner) {
                return;
            }
            auto wrapped = std::make_unique<FnTask<std::decay_t<Fn>>>(std::forward<Fn>(task));
            if (taskRunner->NonNestableTasksEnabled()) {
                taskRunner->PostNonNestableTask(std::move(wrapped));
            } else {
                taskRunner->PostTask(std::move(wrapped));
            }
        }
    };

    struct BridgeBinding {
        std::shared_ptr<NativeBridgeV8State> state;
        v8::Global<v8::External>             weakExternal;
    };

    template <class ValueBuilder>
    void SettlePromiseOnV8Thread(const std::shared_ptr<NativeBridgeV8State>& state,
                                 const std::uint64_t                         resolverId,
                                 const std::optional<std::string_view>       errorMsg,
                                 ValueBuilder&&                              buildValue) {
        const auto it = state->pendingResolvers.find(resolverId);
        if (it == state->pendingResolvers.end()) {
            return;
        }
        auto gRes = std::move(it->second);
        state->pendingResolvers.erase(it);
        if (!state->alive.load(std::memory_order_acquire) || state->context.IsEmpty()) {
            gRes.Reset();
            return;
        }
        const v8::Isolate::Scope isoScope(state->isolate);
        const v8::HandleScope    hs(state->isolate);
        const auto               c = state->context.Get(state->isolate);
        const v8::Context::Scope cs(c);
        const v8::TryCatch       tc(state->isolate);
        const auto               r = gRes.Get(state->isolate);
        gRes.Reset();
        if (errorMsg) {
            (void) r->Reject(c, v8::Exception::Error(ToV8String(state->isolate, *errorMsg)));
        } else {
            (void) r->Resolve(c, buildValue(state->isolate, c));
        }
        PerformContextMicrotaskCheckpoint(state->isolate, c);
    }

} // namespace

auto CreateNativeBridgeV8Object(v8::Isolate*                       isolate,
                                const v8::Local<v8::Context>       context,
                                NativeBridgeClient*                client,
                                std::shared_ptr<v8::TaskRunner>    taskRunner,
                                std::shared_ptr<std::atomic<bool>> clientAlive) -> v8::MaybeLocal<v8::Object> {
    if (isolate == nullptr || context.IsEmpty() || client == nullptr || !taskRunner) {
        return {};
    }

    const auto obj  = v8::Object::New(isolate);
    const auto st   = std::make_shared<NativeBridgeV8State>();
    st->isolate     = isolate;
    st->client      = client;
    st->clientAlive = std::move(clientAlive);
    st->taskRunner  = std::move(taskRunner);
    st->context.Reset(isolate, context);
    st->context.SetWeak();

    auto*      binding = new BridgeBinding{.state = st, .weakExternal = {}};
    const auto ext     = v8::External::New(isolate, binding);
    binding->weakExternal.Reset(isolate, ext);
    binding->weakExternal.SetWeak(
            binding,
            [](const v8::WeakCallbackInfo<BridgeBinding>& info) {
                auto* b = info.GetParameter();
                b->weakExternal.Reset();
                if (b->state) {
                    b->state->alive.store(false, std::memory_order_release);
                }
                info.SetSecondPassCallback([](const v8::WeakCallbackInfo<BridgeBinding>& secondInfo) {
                    auto* b2 = secondInfo.GetParameter();
                    if (b2->state) {
                        b2->state->teardownOnV8Thread();
                    }
                    delete b2;
                });
            },
            v8::WeakCallbackType::kParameter);

    auto bind = [&]<std::size_t N>(const char (&name)[N], const v8::FunctionCallback cb) {
        if (v8::Local<v8::Function> fn; v8::Function::New(context, cb, ext).ToLocal(&fn)) {
            WriteProperty(isolate, context, obj, name, fn);
        }
    };

    bind("isConnected", [](const v8::FunctionCallbackInfo<v8::Value>& info) {
        auto* b = static_cast<BridgeBinding*>(info.Data().As<v8::External>()->Value());
        info.GetReturnValue().Set(b != nullptr && b->state && b->state->isClientAlive() &&
                                  b->state->client->isConnected());
    });

    bind("status", [](const v8::FunctionCallbackInfo<v8::Value>& info) {
        auto*      iso = info.GetIsolate();
        auto       ctx = iso->GetCurrentContext();
        auto*      b   = static_cast<BridgeBinding*>(info.Data().As<v8::External>()->Value());
        const auto s =
                b != nullptr && b->state && b->state->isClientAlive() ? b->state->client->stats() : NativeBridgeStats{};
        const auto o = v8::Object::New(iso);
        WriteProperty(iso, ctx, o, "connected", v8::Boolean::New(iso, s.connected));
        WriteProperty(iso, ctx, o, "mainPid", v8::Number::New(iso, s.mainPid));
        WriteProperty(iso, ctx, o, "protocolVersion", v8::Number::New(iso, s.protocolVersion));
        WriteProperty(iso, ctx, o, "callsCompleted", v8::Number::New(iso, static_cast<double>(s.callsCompleted)));
        WriteProperty(
                iso, ctx, o, "wireCallsCompleted", v8::Number::New(iso, static_cast<double>(s.wireCallsCompleted)));
        WriteProperty(iso, ctx, o, "bytesSent", v8::Number::New(iso, static_cast<double>(s.bytesSent)));
        WriteProperty(iso, ctx, o, "bytesReceived", v8::Number::New(iso, static_cast<double>(s.bytesReceived)));
        WriteProperty(iso,
                      ctx,
                      o,
                      "streamBatchesReceived",
                      v8::Number::New(iso, static_cast<double>(s.streamBatchesReceived)));
        WriteProperty(iso, ctx, o, "shmSegmentsMapped", v8::Number::New(iso, static_cast<double>(s.shmSegmentsMapped)));
        WriteProperty(iso, ctx, o, "endpoint", ToV8String(iso, s.endpoint));
        info.GetReturnValue().Set(o);
    });

    bind("callSync", [](const v8::FunctionCallbackInfo<v8::Value>& info) {
        auto* iso = info.GetIsolate();
        auto  ctx = iso->GetCurrentContext();
        auto* b   = static_cast<BridgeBinding*>(info.Data().As<v8::External>()->Value());
        if (b == nullptr || !b->state || !b->state->isClientAlive()) {
            ThrowError(iso, "nativeBridge is closed");
            return;
        }
        if (info.Length() < 2 || !info[0]->IsString() || !info[1]->IsString()) {
            ThrowError(iso, "nativeBridge.callSync(plugin, method, ...args) requires plugin and method");
            return;
        }
        std::vector<Reflect::BridgeValue> args;
        args.reserve(static_cast<std::size_t>(std::max(0, info.Length() - 2)));
        for (int i = 2; i < info.Length(); ++i) {
            auto cv = V8ToBridgeValue(iso, ctx, info[i]);
            if (!cv) {
                ThrowError(iso, cv.error().message);
                return;
            }
            args.push_back(std::move(*cv));
        }
        auto res = b->state->client->callValueSync(ToStdString(iso, info[0]), ToStdString(iso, info[1]), args);
        if (!res) {
            ThrowError(iso, res.error().message);
            return;
        }
        info.GetReturnValue().Set(BridgeValueToV8(iso, ctx, *res));
    });

    bind("call", [](const v8::FunctionCallbackInfo<v8::Value>& info) {
        auto*                            iso = info.GetIsolate();
        const auto                       ctx = iso->GetCurrentContext();
        const auto*                      b   = static_cast<BridgeBinding*>(info.Data().As<v8::External>()->Value());
        v8::Local<v8::Promise::Resolver> resolver;
        if (!v8::Promise::Resolver::New(ctx).ToLocal(&resolver)) {
            return;
        }
        info.GetReturnValue().Set(resolver->GetPromise());

        if (b == nullptr || !b->state || !b->state->isClientAlive()) {
            (void) resolver->Reject(ctx, v8::Exception::Error(ToV8String(iso, "nativeBridge is closed")));
            return;
        }
        if (info.Length() < 2 || !info[0]->IsString() || !info[1]->IsString()) {
            (void) resolver->Reject(
                    ctx, v8::Exception::TypeError(ToV8String(iso, "nativeBridge.call(plugin, method, ...args)")));
            return;
        }
        std::vector<Reflect::BridgeValue> args;
        args.reserve(static_cast<std::size_t>(std::max(0, info.Length() - 2)));
        for (int i = 2; i < info.Length(); ++i) {
            const v8::TryCatch tc(iso);
            auto               cv = V8ToBridgeValue(iso, ctx, info[i]);
            if (!cv) {
                const auto reason =
                        tc.HasCaught() ? tc.Exception() : v8::Exception::Error(ToV8String(iso, cv.error().message));
                (void) resolver->Reject(ctx, reason);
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
                        SettlePromiseOnV8Thread(state,
                                                resolverId,
                                                !*outcomePtr
                                                        ? std::optional<std::string_view>{outcomePtr->error().message}
                                                        : std::nullopt,
                                                [&](v8::Isolate* i, const v8::Local<v8::Context> c) {
                                                    return BridgeValueToV8(i, c, **outcomePtr);
                                                });
                    });
                });
    });

    bind("callWireSync", [](const v8::FunctionCallbackInfo<v8::Value>& info) {
        auto*       iso = info.GetIsolate();
        const auto* b   = static_cast<BridgeBinding*>(info.Data().As<v8::External>()->Value());
        if (b == nullptr || !b->state || !b->state->isClientAlive()) {
            ThrowError(iso, "nativeBridge is closed");
            return;
        }
        if (info.Length() < 3 || !info[0]->IsString() || !info[1]->IsString()) {
            ThrowError(iso, "nativeBridge.callWireSync(plugin, method, frame) requires 3 args");
            return;
        }
        std::vector<std::uint8_t> reqFrame;
        if (!ExtractBytesFromV8(info[2], reqFrame)) {
            ThrowError(iso, "nativeBridge.callWireSync frame must be a Uint8Array or ArrayBuffer");
            return;
        }
        auto res = b->state->client->callWireSync(ToStdString(iso, info[0]), ToStdString(iso, info[1]), reqFrame);
        if (!res) {
            ThrowError(iso, res.error().message);
            return;
        }
        info.GetReturnValue().Set(MakeUint8Array(iso, res->data(), res->size()));
    });

    bind("callWire", [](const v8::FunctionCallbackInfo<v8::Value>& info) {
        auto*                            iso = info.GetIsolate();
        const auto                       ctx = iso->GetCurrentContext();
        const auto*                      b   = static_cast<BridgeBinding*>(info.Data().As<v8::External>()->Value());
        v8::Local<v8::Promise::Resolver> resolver;
        if (!v8::Promise::Resolver::New(ctx).ToLocal(&resolver)) {
            return;
        }
        info.GetReturnValue().Set(resolver->GetPromise());

        if (b == nullptr || !b->state || !b->state->isClientAlive()) {
            (void) resolver->Reject(ctx, v8::Exception::Error(ToV8String(iso, "nativeBridge is closed")));
            return;
        }
        if (info.Length() < 3 || !info[0]->IsString() || !info[1]->IsString()) {
            (void) resolver->Reject(
                    ctx, v8::Exception::TypeError(ToV8String(iso, "nativeBridge.callWire(plugin, method, frame)")));
            return;
        }
        std::vector<std::uint8_t> reqFrame;
        if (!ExtractBytesFromV8(info[2], reqFrame)) {
            (void) resolver->Reject(ctx,
                                    v8::Exception::TypeError(ToV8String(iso, "CloverWire frame must be a Uint8Array")));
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
                        SettlePromiseOnV8Thread(
                                state,
                                resolverId,
                                !*outcomePtr ? std::optional<std::string_view>{outcomePtr->error().message}
                                             : std::nullopt,
                                [&](v8::Isolate* i, v8::Local<v8::Context>) {
                                    return MakeUint8Array(i, (*outcomePtr)->data(), (*outcomePtr)->size());
                                });
                    });
                });
    });

    bind("subscribe", [](const v8::FunctionCallbackInfo<v8::Value>& info) {
        auto*       iso = info.GetIsolate();
        const auto* b   = static_cast<BridgeBinding*>(info.Data().As<v8::External>()->Value());
        if (b == nullptr || !b->state || !b->state->isClientAlive()) {
            ThrowError(iso, "nativeBridge is closed");
            return;
        }
        if (info.Length() < 3 || !info[0]->IsString() || !info[1]->IsString() || !info[2]->IsFunction()) {
            ThrowError(iso, "nativeBridge.subscribe(plugin, streamName, onBatch) requires 3 args");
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

                        const v8::Isolate::Scope isoScope(state->isolate);
                        const v8::HandleScope    hs(state->isolate);
                        const auto               c = state->context.Get(state->isolate);
                        const v8::Context::Scope cs(c);
                        const v8::TryCatch       tc(state->isolate);

                        const auto it = state->streamCallbacks.find(id);
                        if (it == state->streamCallbacks.end())
                            return;
                        const auto fn = it->second.Get(state->isolate);
                        if (fn.IsEmpty())
                            return;

                        const auto arr = v8::Array::New(state->isolate, static_cast<int>(batchPtr->size()));
                        for (std::size_t i = 0; i < batchPtr->size(); ++i) {
                            (void) arr->CreateDataProperty(c,
                                                           static_cast<std::uint32_t>(i),
                                                           BridgeValueToV8(state->isolate, c, (*batchPtr)[i]));
                        }
                        v8::Local<v8::Value> arg = arr;
                        (void) fn->Call(c, v8::Undefined(state->isolate), 1, &arg);
                        PerformContextMicrotaskCheckpoint(state->isolate, c);
                    });
                });
        if (!res) {
            ThrowError(iso, res.error().message);
            return;
        }
        state->streamCallbacks.emplace(*res, v8::Global<v8::Function>(iso, cbLocal));
        subId->store(*res, std::memory_order_release);
        info.GetReturnValue().Set(static_cast<double>(*res));
    });

    bind("unsubscribe", [](const v8::FunctionCallbackInfo<v8::Value>& info) {
        auto*       iso = info.GetIsolate();
        const auto  ctx = iso->GetCurrentContext();
        const auto* b   = static_cast<BridgeBinding*>(info.Data().As<v8::External>()->Value());
        if (b == nullptr || !b->state || !b->state->isClientAlive()) {
            info.GetReturnValue().Set(false);
            return;
        }
        std::size_t id = 0;
        if (info.Length() < 1 || !TryReadSafeSize(ctx, info[0], id) || id == 0) {
            info.GetReturnValue().Set(false);
            return;
        }
        if (const auto it = b->state->streamCallbacks.find(id); it != b->state->streamCallbacks.end()) {
            it->second.Reset();
            b->state->streamCallbacks.erase(it);
        }
        info.GetReturnValue().Set(b->state->client->unsubscribeStream(id));
    });

    bind("openSharedMemory", [](const v8::FunctionCallbackInfo<v8::Value>& info) {
        auto*       iso = info.GetIsolate();
        const auto  ctx = iso->GetCurrentContext();
        const auto* b   = static_cast<BridgeBinding*>(info.Data().As<v8::External>()->Value());
        if (b == nullptr || !b->state || !b->state->isClientAlive()) {
            ThrowError(iso, "nativeBridge is closed");
            return;
        }
        if (info.Length() < 2 || !info[0]->IsString() || !info[1]->IsString()) {
            ThrowError(iso,
                       "nativeBridge.openSharedMemory(plugin, name, byteLength?, create?) requires plugin and name");
            return;
        }
        std::size_t byteLen = 0;
        if (info.Length() >= 3 && !info[2]->IsUndefined() && !info[2]->IsNull()) {
            if (!TryReadSafeSize(ctx, info[2], byteLen)) {
                ThrowError(iso, "nativeBridge.openSharedMemory byteLength must be a non-negative safe integer");
                return;
            }
        }
        const bool create = info.Length() >= 4 && info[3]->BooleanValue(iso);
        auto       res    = b->state->client->openSharedMemory(
                ToStdString(iso, info[0]), ToStdString(iso, info[1]), byteLen, create);
        if (!res) {
            ThrowError(iso, res.error().message);
            return;
        }
        info.GetReturnValue().Set(CreateSharedMemoryObject(iso, ctx, std::move(*res)));
    });

    return obj;
}

} // namespace CloverNT::Core::BridgeIpc
