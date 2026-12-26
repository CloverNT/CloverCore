#include <CloverNT/Core/JsHost/ReflectBridgeInternal.hpp>
#include <CloverNT/Core/Utils/CoreLogger.hpp>

#include <atomic>
#include <memory>
#include <mutex>
#include <ranges>
#include <shared_mutex>
#include <unordered_map>

namespace CloverNT::Core::JsHost {

namespace Detail {

    namespace {

        struct IsolateStateRegistry {
            std::atomic<v8::Isolate*>                                              primaryIsolate{nullptr};
            std::atomic<IsolateReflectState*>                                      primaryState{nullptr};
            std::shared_mutex                                                      fallbackMutex;
            std::unordered_map<v8::Isolate*, std::unique_ptr<IsolateReflectState>> states;
        };

        auto Registry() -> IsolateStateRegistry& {
            static IsolateStateRegistry sRegistry{};
            return sRegistry;
        }

        void DetachWrapperRecord(v8::Isolate* isolate, NativeWrapperRecord* target) noexcept {
            auto* st = TryGetIsolateState(isolate);
            if (st == nullptr) {
                return;
            }
            if (target->inCache) {
                if (const auto cacheIt = st->identityCache.find(target->cacheKey);
                    cacheIt != st->identityCache.end() && cacheIt->second == target) {
                    st->identityCache.erase(cacheIt);
                }
                target->inCache = false;
            }
            std::unique_ptr<NativeWrapperRecord> owned;
            if (const auto it = st->wrappers.find(target); it != st->wrappers.end()) {
                owned = std::move(it->second);
                st->wrappers.erase(it);
            }
            if (owned) {
                owned->weakSelf.Reset();
            }
        }

        void DetachCallableRecord(v8::Isolate* isolate, CppCallableRecord* target) noexcept {
            auto* st = TryGetIsolateState(isolate);
            if (st == nullptr) {
                return;
            }
            std::unique_ptr<CppCallableRecord> owned;
            if (const auto it = st->callables.find(target); it != st->callables.end()) {
                owned = std::move(it->second);
                st->callables.erase(it);
            }
            if (owned) {
                owned->weakFn.Reset();
            }
        }

        void DetachExternalAbRecord(v8::Isolate* isolate, ExternalBufferDetachRecord* target) noexcept {
            auto* st = TryGetIsolateState(isolate);
            if (st == nullptr) {
                return;
            }
            std::shared_ptr<ExternalBufferDetachRecord> owned;
            if (const auto it = st->externalAbRecords.find(target); it != st->externalAbRecords.end()) {
                owned = std::move(it->second);
                st->externalAbRecords.erase(it);
            }
            if (owned) {
                owned->detached.store(true, std::memory_order_release);
                owned->weakAb.Reset();
            }
        }

        void DetachPromiseReactionRecord(v8::Isolate* isolate, PromiseReactionRecord* target) noexcept {
            auto* st = TryGetIsolateState(isolate);
            if (st == nullptr) {
                return;
            }
            std::unique_ptr<PromiseReactionRecord> owned;
            if (const auto it = st->promiseReactions.find(target); it != st->promiseReactions.end()) {
                owned = std::move(it->second);
                st->promiseReactions.erase(it);
            }
            if (owned) {
                owned->weakFn.Reset();
            }
        }

    } // namespace

    auto ReflectLogger() -> Logger& {
        return Core::CoreLogger();
    }

    auto TryGetIsolateState(v8::Isolate* isolate) noexcept -> IsolateReflectState* {
        if (isolate == nullptr) {
            return nullptr;
        }
        auto& reg = Registry();
        if (reg.primaryIsolate.load(std::memory_order_acquire) == isolate) {
            return reg.primaryState.load(std::memory_order_acquire);
        }
        std::shared_lock lock(reg.fallbackMutex);
        const auto       it = reg.states.find(isolate);
        return (it != reg.states.end() && it->second) ? it->second.get() : nullptr;
    }

    auto StateForIsolate(v8::Isolate* isolate) -> IsolateReflectState& {
        if (auto* existing = TryGetIsolateState(isolate); existing != nullptr) {
            return *existing;
        }
        auto&            reg = Registry();
        std::unique_lock lock(reg.fallbackMutex);
        auto&            ptr = reg.states[isolate];
        if (!ptr) {
            ptr = std::make_unique<IsolateReflectState>();
            const v8::HandleScope scope(isolate);
            ptr->internalCtorSentinel.Reset(isolate, v8::Object::New(isolate));
            ptr->wrapperPrivateKey.Reset(
                    isolate, v8::Private::ForApi(isolate, V8Str(isolate, "clovernt::reflect::native_wrapper")));
            ptr->callablePrivateKey.Reset(
                    isolate, v8::Private::ForApi(isolate, V8Str(isolate, "clovernt::reflect::cpp_callable")));
        }
        auto* raw = ptr.get();
        if (reg.primaryIsolate.load(std::memory_order_relaxed) == nullptr) {
            reg.primaryState.store(raw, std::memory_order_release);
            reg.primaryIsolate.store(isolate, std::memory_order_release);
        }
        return *raw;
    }

    auto WrapperPrivateKey(v8::Isolate* isolate) -> v8::Local<v8::Private> {
        return StateForIsolate(isolate).wrapperPrivateKey.Get(isolate);
    }

    auto CallablePrivateKey(v8::Isolate* isolate) -> v8::Local<v8::Private> {
        return StateForIsolate(isolate).callablePrivateKey.Get(isolate);
    }

    auto InternKey(v8::Isolate* isolate, const std::string_view text) -> v8::Local<v8::String> {
        auto& st = StateForIsolate(isolate);
        if (const auto it = st.internedKeys.find(text); it != st.internedKeys.end() && !it->second.IsEmpty()) {
            return it->second.Get(isolate);
        }
        auto str = v8::String::NewFromUtf8(
                           isolate, text.data(), v8::NewStringType::kInternalized, static_cast<int>(text.size()))
                           .ToLocalChecked();
        st.internedKeys.emplace(std::string(text), v8::Global<v8::String>(isolate, str));
        return str;
    }

    void OnWrapperWeakCallback(const v8::WeakCallbackInfo<NativeWrapperRecord>& data) {
        if (auto* rec = data.GetParameter(); rec != nullptr) {
            DetachWrapperRecord(data.GetIsolate(), rec);
        }
    }

    void OnCallableWeakCallback(const v8::WeakCallbackInfo<CppCallableRecord>& data) {
        if (auto* rec = data.GetParameter(); rec != nullptr) {
            DetachCallableRecord(data.GetIsolate(), rec);
        }
    }

    void OnExternalAbWeakCallback(const v8::WeakCallbackInfo<ExternalBufferDetachRecord>& data) {
        if (auto* rec = data.GetParameter(); rec != nullptr) {
            DetachExternalAbRecord(data.GetIsolate(), rec);
        }
    }

    void OnPromiseReactionWeakCallback(const v8::WeakCallbackInfo<PromiseReactionRecord>& data) {
        if (auto* rec = data.GetParameter(); rec != nullptr) {
            DetachPromiseReactionRecord(data.GetIsolate(), rec);
        }
    }

    void ThrowBridgeError(v8::Isolate* isolate, const Error& err) {
        const auto msg  = NormalizeErrorMessage(err.message);
        const auto text = msg.empty() ? std::string_view{"unknown error"} : std::string_view{msg};
        if (err.code == static_cast<std::int32_t>(Reflect::BridgeErrorCode::TypeMismatch) ||
            err.code == static_cast<std::int32_t>(Reflect::BridgeErrorCode::ReadonlyViolation)) {
            isolate->ThrowException(v8::Exception::TypeError(V8Str(isolate, text)));
            return;
        }
        if (err.code == static_cast<std::int32_t>(Reflect::BridgeErrorCode::IntegerOverflow) ||
            err.code == static_cast<std::int32_t>(Reflect::BridgeErrorCode::EnumOutOfRange)) {
            isolate->ThrowException(v8::Exception::RangeError(V8Str(isolate, text)));
            return;
        }
        isolate->ThrowException(v8::Exception::Error(V8Str(isolate, text)));
    }

} // namespace Detail

void DisposeReflectIsolate(v8::Isolate* isolate) noexcept {
    if (isolate == nullptr) {
        return;
    }
    Detail::ClearReflectAllocatorIsolate(isolate);

    std::unique_ptr<Detail::IsolateReflectState> doomed;
    {
        auto&            reg = Detail::Registry();
        std::unique_lock lock(reg.fallbackMutex);
        if (reg.primaryIsolate.load(std::memory_order_relaxed) == isolate) {
            reg.primaryIsolate.store(nullptr, std::memory_order_release);
            reg.primaryState.store(nullptr, std::memory_order_release);
        }
        if (const auto it = reg.states.find(isolate); it != reg.states.end()) {
            doomed = std::move(it->second);
            reg.states.erase(it);
        }
        if (reg.primaryIsolate.load(std::memory_order_relaxed) == nullptr && !reg.states.empty()) {
            const auto& [nextIso, nextPtr] = *reg.states.begin();
            if (nextIso != nullptr && nextPtr) {
                reg.primaryState.store(nextPtr.get(), std::memory_order_release);
                reg.primaryIsolate.store(nextIso, std::memory_order_release);
            }
        }
    }
    if (!doomed) {
        return;
    }
    for (auto& w: doomed->wrappers | std::views::values) {
        if (w) {
            w->weakSelf.ClearWeak();
            w->weakSelf.Reset();
        }
    }
    for (auto& c: doomed->callables | std::views::values) {
        if (c) {
            c->weakFn.ClearWeak();
            c->weakFn.Reset();
        }
    }
    for (auto& ab: doomed->externalAbRecords | std::views::values) {
        if (ab) {
            ab->detached.store(true, std::memory_order_release);
            ab->weakAb.ClearWeak();
            ab->weakAb.Reset();
        }
    }
    for (auto& r: doomed->promiseReactions | std::views::values) {
        if (r) {
            r->weakFn.ClearWeak();
            r->weakFn.Reset();
        }
    }
    for (auto& k: doomed->internedKeys | std::views::values) {
        k.Reset();
    }
    for (auto& t: doomed->templates | std::views::values) {
        t.Reset();
    }
    doomed->callablePrivateKey.Reset();
    doomed->wrapperPrivateKey.Reset();
    doomed->internalCtorSentinel.Reset();
}

} // namespace CloverNT::Core::JsHost
