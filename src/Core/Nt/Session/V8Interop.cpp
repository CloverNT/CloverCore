#include <CloverNT/API/Logger.hpp>
#include <CloverNT/Core/Nt/NtSubsystem.hpp>
#include <CloverNT/Core/Nt/Session/NtSessionBridge.hpp>
#include <CloverNT/Core/Nt/Session/NtSessionBridgeInternal.hpp>
#include <CloverNT/Core/Nt/Store/NtStore.hpp>

#include <Alka/Detail/State.hpp>
#include <Alka/Runtime/Dispatcher.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <charconv>
#include <cmath>
#include <cstring>
#include <format>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace CloverNT::Core::Nt {

struct NtSessionBridge::PromiseContinuationState {
    struct Callbacks {
        std::function<void(v8::Local<v8::Context>, v8::Local<v8::Value>)> onFulfilled;
        std::function<void(std::string)>                                  onRejected;
        std::function<void()>                                             onTimeout;
    };

    std::mutex        mutex;
    NtSessionBridge*  owner{};
    DeadlineTimer*    timer{};
    Alka::Dispatcher  dispatcher;
    Callbacks         callbacks;
    std::uint64_t     timerId{0};
    std::atomic<bool> settled{false};
};

namespace {

    void LogUnhandledBridgeException(const std::string_view context) noexcept {
        try {
            SessionDetail::BridgeLogger().error(
                    "unhandled exception in {}: {}", context, FromCurrentException().message);
        } catch (...) {}
    }

    [[nodiscard]] auto FormatPromiseRejection(v8::Isolate* isolate, const v8::Local<v8::Value> reason) -> std::string {
        const v8::TryCatch tc(isolate);
        if (auto msg = ToUtf8(isolate, reason); !msg.empty()) {
            return msg;
        }
        return "NT promise rejected";
    }

    void InvokePromiseRejection(const std::function<void(std::string)>& errCb,
                                std::string                             msg,
                                const std::string_view                  unhandledContext = {}) noexcept {
        try {
            if (errCb) {
                errCb(std::move(msg));
            } else if (!unhandledContext.empty()) {
                SessionDetail::BridgeLogger().error("unhandled exception in {}: {}", unhandledContext, msg);
            }
        } catch (...) {
            LogUnhandledBridgeException("promise rejection callback");
        }
    }

    void InvokePromiseFulfillment(v8::Isolate*                                                             isolate,
                                  const v8::Local<v8::Context>                                             ctx,
                                  const v8::Local<v8::Value>                                               rawVal,
                                  const std::function<void(v8::Local<v8::Context>, v8::Local<v8::Value>)>& okCb,
                                  const std::function<void(std::string)>& errCb) noexcept {
        if (!okCb) {
            return;
        }
        const v8::TryCatch tc(isolate);
        const auto         val = rawVal.IsEmpty() ? v8::Local<v8::Value>{v8::Undefined(isolate)} : rawVal;
        try {
            okCb(ctx, val);
        } catch (...) {
            const auto err = FromCurrentException();
            InvokePromiseRejection(errCb,
                                   err.message.empty() ? "NT promise callback failed" : err.message,
                                   "promise fulfillment callback");
        }
    }

    using PromiseCallbacks = NtSessionBridge::PromiseContinuationState::Callbacks;

    struct PromiseContinuationHandle {
        v8::Isolate*                                               isolate{};
        std::shared_ptr<NtSessionBridge::PromiseContinuationState> state;
        v8::Global<v8::External>                                   weakExt;
    };

    struct PromiseHandleRegistry {
        std::mutex                                                                       mutex;
        std::unordered_map<v8::Isolate*, std::unordered_set<PromiseContinuationHandle*>> byIsolate;
        std::unordered_set<v8::Isolate*>                                                 disposeHooked;
    };

    auto LivePromiseHandles() -> PromiseHandleRegistry& {
        static PromiseHandleRegistry reg;
        return reg;
    }

    void RejectPromiseState(const std::shared_ptr<NtSessionBridge::PromiseContinuationState>& state,
                            bool                                                              untrack,
                            std::string                                                       reason) noexcept;

    void DisposePromiseHandlesForIsolate(v8::Isolate* isolate) noexcept {
        std::vector<std::unique_ptr<PromiseContinuationHandle>> doomed;
        {
            auto&           reg = LivePromiseHandles();
            std::lock_guard lock(reg.mutex);
            reg.disposeHooked.erase(isolate);
            if (const auto it = reg.byIsolate.find(isolate); it != reg.byIsolate.end()) {
                doomed.reserve(it->second.size());
                for (auto* raw: it->second) {
                    doomed.emplace_back(raw);
                }
                reg.byIsolate.erase(it);
            }
        }
        for (auto& handle: doomed) {
            if (!handle) {
                continue;
            }
            handle->weakExt.ClearWeak();
            handle->weakExt.Reset();
            if (auto state = std::move(handle->state); state && !state->settled.load(std::memory_order_acquire)) {
                RejectPromiseState(state, true, "V8 isolate disposed before NT promise settled");
            }
        }
    }

    void RegisterPromiseHandle(v8::Isolate* isolate, PromiseContinuationHandle* handle) {
        bool installHook = false;
        {
            auto&           reg = LivePromiseHandles();
            std::lock_guard lock(reg.mutex);
            reg.byIsolate[isolate].insert(handle);
            installHook = reg.disposeHooked.insert(isolate).second;
        }
        if (installHook) {
            Alka::onDisposeIsolate(isolate, [isolate] { DisposePromiseHandlesForIsolate(isolate); });
        }
    }

    [[nodiscard]] auto UnregisterPromiseHandle(PromiseContinuationHandle* handle) noexcept
            -> std::unique_ptr<PromiseContinuationHandle> {
        if (handle == nullptr) {
            return nullptr;
        }
        auto&           reg = LivePromiseHandles();
        std::lock_guard lock(reg.mutex);
        if (const auto it = reg.byIsolate.find(handle->isolate); it != reg.byIsolate.end()) {
            if (it->second.erase(handle) > 0) {
                if (it->second.empty()) {
                    reg.byIsolate.erase(it);
                }
                return std::unique_ptr<PromiseContinuationHandle>{handle};
            }
        }
        return nullptr;
    }

    [[nodiscard]] auto TakeContinuationState(const v8::FunctionCallbackInfo<v8::Value>& info) noexcept
            -> std::shared_ptr<NtSessionBridge::PromiseContinuationState> {
        auto* const handle = static_cast<PromiseContinuationHandle*>(info.Data().As<v8::External>()->Value());
        return handle != nullptr ? std::exchange(handle->state, {}) : nullptr;
    }

    [[nodiscard]] auto ClaimPromiseCallbacks(const std::shared_ptr<NtSessionBridge::PromiseContinuationState>& state,
                                             const bool                                                        untrack,
                                             const bool cancelTimer) noexcept -> std::optional<PromiseCallbacks> {
        if (!state) {
            return std::nullopt;
        }
        NtSessionBridge* owner{};
        DeadlineTimer*   timer{};
        std::uint64_t    timerId{0};
        PromiseCallbacks cbs;
        {
            std::lock_guard lock(state->mutex);
            if (state->settled.load(std::memory_order_relaxed)) {
                return std::nullopt;
            }
            state->settled.store(true, std::memory_order_release);
            owner   = std::exchange(state->owner, nullptr);
            timer   = std::exchange(state->timer, nullptr);
            timerId = std::exchange(state->timerId, 0);
            cbs     = std::exchange(state->callbacks, {});
        }
        if (cancelTimer && timer != nullptr && timerId != 0) {
            timer->cancel(timerId);
        }
        if (untrack && owner != nullptr) {
            owner->untrackPromiseContinuation(state);
        }
        return cbs;
    }

    void RejectPromiseState(const std::shared_ptr<NtSessionBridge::PromiseContinuationState>& state,
                            const bool                                                        untrack,
                            std::string                                                       reason) noexcept {
        if (const auto cbs = ClaimPromiseCallbacks(state, untrack, true)) {
            InvokePromiseRejection(cbs->onRejected, std::move(reason));
        }
    }

    void TimeoutPromiseState(const std::shared_ptr<NtSessionBridge::PromiseContinuationState>& state) noexcept {
        const auto cbs = ClaimPromiseCallbacks(state, true, false);
        if (!cbs) {
            return;
        }
        if (cbs->onTimeout) {
            try {
                cbs->onTimeout();
            } catch (...) {
                LogUnhandledBridgeException("promise timeout callback");
            }
            return;
        }
        InvokePromiseRejection(cbs->onRejected, "NT promise timed out");
    }

    template <class Fn>
    void InvokeInBridgeContext(const std::shared_ptr<NtSessionBridge::PromiseContinuationState>& state,
                               Fn&&                                                              fn) noexcept {
        if (!state || state->settled.load(std::memory_order_acquire)) {
            return;
        }
        if (auto* const iso = v8::Isolate::TryGetCurrent(); iso != nullptr) {
            const v8::HandleScope hs(iso);
            const v8::TryCatch    tc(iso);
            if (const auto ctx = NtSessionBridge::instance().context(iso); !ctx.IsEmpty()) {
                const v8::Context::Scope cs(ctx);
                fn();
            } else {
                fn();
            }
            return;
        }
        fn();
    }

    void OnPromiseContWeakGc(const v8::WeakCallbackInfo<PromiseContinuationHandle>& data) {
        const auto handle = UnregisterPromiseHandle(data.GetParameter());
        if (!handle) {
            return;
        }
        handle->weakExt.Reset();
        auto state = std::move(handle->state);
        if (!state || state->settled.load(std::memory_order_acquire)) {
            return;
        }
        try {
            const auto disp = state->dispatcher;
            if (!disp.post([state] {
                    InvokeInBridgeContext(state, [&] {
                        RejectPromiseState(state, true, "NT promise was garbage-collected before settling");
                    });
                })) {
                RejectPromiseState(state, true, "NT promise was garbage-collected before settling");
            }
        } catch (...) {
            RejectPromiseState(state, true, "NT promise was garbage-collected before settling");
        }
    }

    void OnPromiseFulfilled(const v8::FunctionCallbackInfo<v8::Value>& info) {
        auto* const isolate = info.GetIsolate();
        const auto  cbs     = ClaimPromiseCallbacks(TakeContinuationState(info), true, true);
        if (!cbs) {
            return;
        }
        const auto ctx = isolate->GetCurrentContext();
        const auto val = info.Length() > 0 ? info[0] : v8::Local<v8::Value>{};
        InvokePromiseFulfillment(isolate, ctx, val, cbs->onFulfilled, cbs->onRejected);
    }

    void OnPromiseRejected(const v8::FunctionCallbackInfo<v8::Value>& info) {
        auto* const        isolate = info.GetIsolate();
        const v8::TryCatch tc(isolate);
        const auto         cbs = ClaimPromiseCallbacks(TakeContinuationState(info), true, true);
        if (!cbs) {
            return;
        }
        const auto val = info.Length() > 0 ? info[0] : v8::Local<v8::Value>{v8::Undefined(isolate)};
        InvokePromiseRejection(cbs->onRejected, FormatPromiseRejection(isolate, val));
    }

} // namespace

namespace SessionDetail {

    void CancelPendingPromiseContinuations(
            const std::span<const std::shared_ptr<NtSessionBridge::PromiseContinuationState>> pending,
            const std::string_view                                                            reason) noexcept {
        for (const auto& state: pending) {
            RejectPromiseState(state, false, std::string{reason});
        }
    }

} // namespace SessionDetail

auto V8Str(v8::Isolate* isolate, const std::string_view text) -> v8::Local<v8::String> {
    return v8::String::NewFromUtf8(isolate, text.data(), v8::NewStringType::kNormal, static_cast<int>(text.size()))
            .ToLocalChecked();
}

auto ToUtf8(v8::Isolate* isolate, const v8::Local<v8::Value> val) -> std::string {
    if (val.IsEmpty() || val->IsUndefined() || val->IsNull()) {
        return {};
    }
    const v8::String::Utf8Value utf8(isolate, val);
    return *utf8 != nullptr ? std::string{*utf8, (utf8.length())} : std::string{};
}

auto ToInt64(const v8::Local<v8::Context> ctx, const v8::Local<v8::Value> val, const std::int64_t fallback)
        -> std::int64_t {
    if (val.IsEmpty() || val->IsUndefined() || val->IsNull()) {
        return fallback;
    }
    if (val->IsBigInt()) {
        bool lossless = false;
        return val.As<v8::BigInt>()->Int64Value(&lossless);
    }
    if (val->IsNumber()) {
        return static_cast<std::int64_t>(val.As<v8::Number>()->Value());
    }
    if (val->IsString()) {
        const auto s = ToUtf8(v8::Isolate::GetCurrent(), val);
        if (!s.empty()) {
            std::int64_t parsed  = fallback;
            const auto [ptr, ec] = std::from_chars(s.data(), s.data() + s.size(), parsed);
            if (ec == std::errc{} && ptr == s.data() + s.size()) {
                return parsed;
            }
        }
    }
    return fallback;
}

auto ToInt32(const v8::Local<v8::Context> ctx, const v8::Local<v8::Value> val, const std::int32_t fallback)
        -> std::int32_t {
    return static_cast<std::int32_t>(ToInt64(ctx, val, fallback));
}

bool ToBool(v8::Isolate* isolate, const v8::Local<v8::Value> val, const bool fallback) {
    if (val.IsEmpty() || val->IsUndefined() || val->IsNull()) {
        return fallback;
    }
    return val->BooleanValue(isolate);
}

auto GetProperty(const v8::Local<v8::Context> ctx, const v8::Local<v8::Object> obj, const std::string_view key)
        -> v8::Local<v8::Value> {
    if (obj.IsEmpty()) {
        return {};
    }
    v8::Local<v8::Value> out;
    if (obj->Get(ctx, V8Str(v8::Isolate::GetCurrent(), key)).ToLocal(&out)) {
        return out;
    }
    return {};
}

void SetProperty(const v8::Local<v8::Context> ctx,
                 const v8::Local<v8::Object>  obj,
                 const std::string_view       key,
                 const v8::Local<v8::Value>   val) {
    if (!obj.IsEmpty() && !val.IsEmpty()) {
        (void) obj->Set(ctx, V8Str(v8::Isolate::GetCurrent(), key), val);
    }
}

void SetPropertyStr(const v8::Local<v8::Context> ctx,
                    const v8::Local<v8::Object>  obj,
                    const std::string_view       key,
                    const std::string_view       val) {
    SetProperty(ctx, obj, key, V8Str(v8::Isolate::GetCurrent(), val));
}

void SetPropertyInt(const v8::Local<v8::Context> ctx,
                    const v8::Local<v8::Object>  obj,
                    const std::string_view       key,
                    const std::int64_t           val) {
    SetProperty(ctx, obj, key, v8::Number::New(v8::Isolate::GetCurrent(), static_cast<double>(val)));
}

void SetPropertyBool(const v8::Local<v8::Context> ctx,
                     const v8::Local<v8::Object>  obj,
                     const std::string_view       key,
                     const bool                   val) {
    SetProperty(ctx, obj, key, v8::Boolean::New(v8::Isolate::GetCurrent(), val));
}

auto CallMethod(const v8::Local<v8::Context>          ctx,
                const v8::Local<v8::Object>           recv,
                const std::string_view                method,
                const std::span<v8::Local<v8::Value>> args) -> Expected<v8::Local<v8::Value>> {
    auto* const isolate = v8::Isolate::GetCurrent();
    if (recv.IsEmpty()) {
        return Unexpected(MakeError(ErrorCategory::Plugin,
                                    CommonErrorCode::InvalidState,
                                    "receiver object is empty for " + std::string{method}));
    }
    const auto fnVal = GetProperty(ctx, recv, method);
    if (fnVal.IsEmpty() || !fnVal->IsFunction()) {
        return Unexpected(MakeError(ErrorCategory::Plugin,
                                    CommonErrorCode::NotFound,
                                    "method not found on NT wrapper: " + std::string{method}));
    }
    v8::TryCatch         tc(isolate);
    v8::Local<v8::Value> result;
    if (!fnVal.As<v8::Function>()
                 ->Call(ctx, recv, static_cast<int>(args.size()), args.empty() ? nullptr : args.data())
                 .ToLocal(&result)) {
        const auto msg = tc.HasCaught() ? ToUtf8(isolate, tc.Exception()) : ("call failed: " + std::string{method});
        return Unexpected(MakeError(ErrorCategory::General, CommonErrorCode::OperationFailed, msg));
    }
    return result;
}

auto CreateJsListenerProxy(v8::Isolate* isolate, const v8::Local<v8::Context> ctx, const v8::Local<v8::Object> handlers)
        -> v8::Local<v8::Value> {
    static constexpr auto kSrc = "(function(h) {\n"
                                 "  const noop = function() {};\n"
                                 "  return new Proxy(h, {\n"
                                 "    get(t, p) {\n"
                                 "      if (p in t) return t[p];\n"
                                 "      if (typeof p === 'string' && p !== 'then' && p !== 'toJSON') return noop;\n"
                                 "      return undefined;\n"
                                 "    }\n"
                                 "  });\n"
                                 "})";
    v8::Local<v8::Script> script;
    if (!v8::Script::Compile(ctx, V8Str(isolate, kSrc)).ToLocal(&script)) {
        return handlers;
    }
    v8::Local<v8::Value> fnVal;
    if (!script->Run(ctx).ToLocal(&fnVal) || !fnVal->IsFunction()) {
        return handlers;
    }
    v8::Local<v8::Value> args[1] = {handlers};
    v8::Local<v8::Value> out;
    if (!fnVal.As<v8::Function>()->Call(ctx, ctx->Global(), 1, args).ToLocal(&out)) {
        return handlers;
    }
    return out;
}

auto MakeV8StringArray(v8::Isolate* isolate, const v8::Local<v8::Context> ctx, const std::span<const std::string> items)
        -> v8::Local<v8::Array> {
    const auto arr = v8::Array::New(isolate, static_cast<int>(items.size()));
    for (std::size_t i = 0; i < items.size(); ++i) {
        (void) arr->Set(ctx, static_cast<std::uint32_t>(i), V8Str(isolate, items[i]));
    }
    return arr;
}

auto MakeV8StringSet(v8::Isolate* isolate, const v8::Local<v8::Context> ctx, std::span<const std::string> items)
        -> v8::Local<v8::Set> {
    auto set = v8::Set::New(isolate);
    for (const auto& item: items) {
        (void) set->Add(ctx, V8Str(isolate, item)).ToLocal(&set);
    }
    return set;
}

auto MakeV8Uint8Array(v8::Isolate* isolate, const std::span<const std::uint8_t> bytes) -> v8::Local<v8::Uint8Array> {
    auto ab = v8::ArrayBuffer::New(isolate, bytes.size());
    if (!bytes.empty() && ab->Data() != nullptr) {
        std::memcpy(ab->Data(), bytes.data(), bytes.size());
    }
    return v8::Uint8Array::New(ab, 0, bytes.size());
}

auto ExtractV8Bytes(const v8::Local<v8::Value> val) -> std::vector<std::uint8_t> {
    if (val.IsEmpty() || !val->IsArrayBufferView()) {
        return {};
    }
    const auto                view = val.As<v8::ArrayBufferView>();
    std::vector<std::uint8_t> out(view->ByteLength());
    if (!out.empty()) {
        view->CopyContents(out.data(), out.size());
    }
    return out;
}

auto CheckNtCallResult(v8::Isolate*                 isolate,
                       const v8::Local<v8::Context> ctx,
                       v8::Local<v8::Value>         val,
                       const std::string_view       opName,
                       const NtResultPolicy&        policy) -> Expected<void> {
    if (std::holds_alternative<NtPolicy::Ignore>(policy) || val.IsEmpty() || !val->IsObject()) {
        return {};
    }
    v8::TryCatch tc(isolate);
    auto getPropSafe = [&](const v8::Local<v8::Object> target, const std::string_view key) -> v8::Local<v8::Value> {
        const auto prop = GetProperty(ctx, target, key);
        if (tc.HasCaught()) {
            tc.Reset();
            return {};
        }
        return prop;
    };
    auto toUtf8Safe = [&](const v8::Local<v8::Value> v) -> std::string {
        auto s = ToUtf8(isolate, v);
        if (tc.HasCaught()) {
            tc.Reset();
            return {};
        }
        return s;
    };

    const auto obj                 = val.As<v8::Object>();
    auto       tryParseStrictInt64 = [&](const v8::Local<v8::Value> v, std::int64_t& out) -> bool {
        if (v.IsEmpty() || v->IsUndefined() || v->IsNull()) {
            return false;
        }
        if (v->IsNumber()) {
            const double d = v.As<v8::Number>()->Value();
            if (!std::isfinite(d) || std::trunc(d) != d || d < -0x1p63 || d >= 0x1p63) {
                return false;
            }
            out = static_cast<std::int64_t>(d);
            return true;
        }
        if (v->IsBigInt()) {
            bool       lossless = false;
            const auto parsed   = v.As<v8::BigInt>()->Int64Value(&lossless);
            if (!lossless) {
                return false;
            }
            out = parsed;
            return true;
        }
        if (v->IsString()) {
            const auto s = toUtf8Safe(v);
            if (!s.empty()) {
                std::int64_t parsed  = 0;
                const auto [ptr, ec] = std::from_chars(s.data(), s.data() + s.size(), parsed);
                if (ec == std::errc{} && ptr == s.data() + s.size()) {
                    out = parsed;
                    return true;
                }
            }
        }
        return false;
    };

    auto extractObjErrMsg = [&](const v8::Local<v8::Object> target) -> std::string {
        for (const std::string_view key:
             {"errMsg", "errorMsg", "wording", "errMs", "err_msg", "errorString", "clientWording", "retMsg"}) {
            if (auto msg = toUtf8Safe(getPropSafe(target, key)); !msg.empty()) {
                return msg;
            }
        }
        if (const auto info = getPropSafe(target, "loginErrorInfo"); !info.IsEmpty() && info->IsObject()) {
            const auto infoObj = info.As<v8::Object>();
            for (const std::string_view key: {"errMsg", "tipsContent", "tipsTitle"}) {
                if (auto msg = toUtf8Safe(getPropSafe(infoObj, key)); !msg.empty()) {
                    return msg;
                }
            }
        }
        return {};
    };

    auto failWith = [&](const std::string_view      field,
                        const std::int64_t          errCode,
                        const v8::Local<v8::Object> owner) -> Expected<void> {
        auto msg = extractObjErrMsg(owner);
        if (msg.empty() && owner != obj) {
            msg = extractObjErrMsg(obj);
        }
        return Unexpected(MakeError(ErrorCategory::General,
                                    CommonErrorCode::OperationFailed,
                                    std::format("{} failed ({}={}): {}", opName, field, errCode, msg),
                                    errCode));
    };

    auto isTopLevelOk = [&](const std::int64_t code) noexcept -> bool {
        if (const auto* const ok = std::get_if<NtPolicy::OkCodes>(&policy)) {
            return std::ranges::find(ok->values, code) != ok->values.end();
        }
        return code == 0;
    };

    bool hasExplicitErrField = false;
    for (const std::string_view key: {"errCode", "code", "errorCode"}) {
        if (std::int64_t code = 0; tryParseStrictInt64(getPropSafe(obj, key), code)) {
            hasExplicitErrField = true;
            if (!isTopLevelOk(code)) {
                return failWith(key, code, obj);
            }
        }
    }

    const auto rProp = getPropSafe(obj, "result");
    if (!hasExplicitErrField) {
        if (std::int64_t code = 0; tryParseStrictInt64(rProp, code) && !isTopLevelOk(code)) {
            return failWith("result", code, obj);
        }
    }

    if (!rProp.IsEmpty() && rProp->IsObject() && !rProp->IsArray()) {
        const auto   rObj  = rProp.As<v8::Object>();
        std::int64_t rCode = 0;
        if (tryParseStrictInt64(getPropSafe(rObj, "errorCode"), rCode) && rCode != 0) {
            return failWith("errorCode", rCode, rObj);
        }
    }

    if (const auto rspVal = getPropSafe(obj, "response");
        !rspVal.IsEmpty() && rspVal->IsObject() && !rspVal->IsArray()) {
        const auto   rspObj  = rspVal.As<v8::Object>();
        std::int64_t rspCode = 0;
        if (tryParseStrictInt64(getPropSafe(rspObj, "result"), rspCode) && rspCode != 0) {
            return failWith("result", rspCode, rspObj);
        }
    }

    if (const auto rspVal = getPropSafe(obj, "rsp"); !rspVal.IsEmpty() && rspVal->IsObject() && !rspVal->IsArray()) {
        const auto rspObj = rspVal.As<v8::Object>();
        for (const std::string_view key: {"err_code", "errorCode"}) {
            if (std::int64_t rspCode = 0; tryParseStrictInt64(getPropSafe(rspObj, key), rspCode) && rspCode != 0) {
                return failWith("rsp.code", rspCode, rspObj);
            }
        }
    }

    for (const std::string_view sigWrap: {"pt4tokens", "openidInfo", "sigInfo"}) {
        if (const auto sw = getPropSafe(obj, sigWrap); !sw.IsEmpty() && sw->IsObject()) {
            if (const auto info = getPropSafe(sw.As<v8::Object>(), "errorInfo"); !info.IsEmpty() && info->IsObject()) {
                std::int64_t errCode = 0;
                if (tryParseStrictInt64(getPropSafe(info.As<v8::Object>(), "errCode"), errCode) && errCode != 0) {
                    const auto msg = toUtf8Safe(getPropSafe(info.As<v8::Object>(), "errMsg"));
                    return Unexpected(MakeError(ErrorCategory::General,
                                                CommonErrorCode::OperationFailed,
                                                std::format("{} failed (errCode={}): {}", opName, errCode, msg),
                                                errCode));
                }
            }
        }
    }

    auto checkCommonResult = [&](const v8::Local<v8::Value> crVal) -> Expected<void> {
        if (crVal.IsEmpty() || !crVal->IsObject()) {
            return {};
        }
        const auto crObj = crVal.As<v8::Object>();
        if (std::int64_t rc = 0; tryParseStrictInt64(getPropSafe(crObj, "retCode"), rc) && rc != 0) {
            auto msg = toUtf8Safe(getPropSafe(crObj, "clientWording"));
            if (msg.empty()) {
                msg = toUtf8Safe(getPropSafe(crObj, "retMsg"));
            }
            return Unexpected(MakeError(ErrorCategory::General,
                                        CommonErrorCode::OperationFailed,
                                        std::format("{} failed (retCode={}): {}", opName, rc, msg),
                                        rc));
        }
        return {};
    };
    for (const std::string_view directCommonKey: {"groupFileCommonResult", "groupSpaceResult", "groupFileInfoResult"}) {
        if (auto ok = checkCommonResult(getPropSafe(obj, directCommonKey)); !ok) {
            return ok;
        }
    }
    for (const std::string_view wrapperKey:
         {"resultWithGroupItem", "renameGroupFileResult", "moveGroupFileResult", "transGroupFileResult"}) {
        if (const auto sub = getPropSafe(obj, wrapperKey); !sub.IsEmpty() && sub->IsObject()) {
            const auto subObj = sub.As<v8::Object>();
            if (auto ok = checkCommonResult(getPropSafe(subObj, "result")); !ok) {
                return ok;
            }
            if (const auto failList = getPropSafe(subObj, "failFileIdList");
                !failList.IsEmpty() && failList->IsArray() && failList.As<v8::Array>()->Length() > 0) {
                return Unexpected(
                        MakeError(ErrorCategory::General,
                                  CommonErrorCode::OperationFailed,
                                  std::format("{} failed for {} file(s)", opName, failList.As<v8::Array>()->Length())));
            }
        }
    }

    if (const auto* const extra = std::get_if<NtPolicy::ExtraCodePaths>(&policy)) {
        auto resolvePath = [&](const std::string_view path)
                -> std::optional<std::pair<v8::Local<v8::Object>, v8::Local<v8::Value>>> {
            auto cur = obj;
            for (auto rem = path;;) {
                const auto dot = rem.find('.');
                if (dot == std::string_view::npos) {
                    if (rem.empty()) {
                        return std::nullopt;
                    }
                    return std::pair{cur, getPropSafe(cur, rem)};
                }
                const auto next = getPropSafe(cur, rem.substr(0, dot));
                if (next.IsEmpty() || !next->IsObject() || next->IsArray()) {
                    return std::nullopt;
                }
                cur = next.As<v8::Object>();
                rem.remove_prefix(dot + 1);
            }
        };

        for (const auto& path: extra->paths) {
            if (const auto hit = resolvePath(path)) {
                if (std::int64_t pathCode = 0; tryParseStrictInt64(hit->second, pathCode) && pathCode != 0) {
                    return failWith(path, pathCode, hit->first);
                }
            }
        }
    }
    return {};
}

void AttachV8PromiseContinuation(v8::Isolate*                                                      isolate,
                                 const v8::Local<v8::Context>                                      ctx,
                                 const v8::Local<v8::Value>                                        maybePromise,
                                 std::function<void(v8::Local<v8::Context>, v8::Local<v8::Value>)> onFulfilled,
                                 std::function<void(std::string)>                                  onRejected,
                                 const std::optional<std::uint32_t>                                timeoutMs,
                                 std::function<void()>                                             onTimeout) {
    if (maybePromise.IsEmpty() || !maybePromise->IsPromise()) {
        InvokePromiseFulfillment(isolate, ctx, maybePromise, onFulfilled, onRejected);
        return;
    }
    const auto promise = maybePromise.As<v8::Promise>();
    if (promise->State() == v8::Promise::kFulfilled) {
        InvokePromiseFulfillment(isolate, ctx, promise->Result(), onFulfilled, onRejected);
        return;
    }
    if (promise->State() == v8::Promise::kRejected) {
        promise->MarkAsHandled();
        InvokePromiseRejection(onRejected, FormatPromiseRejection(isolate, promise->Result()));
        return;
    }

    auto&      bridge = NtSessionBridge::instance();
    const auto state  = std::make_shared<NtSessionBridge::PromiseContinuationState>();
    state->owner      = &bridge;
    state->dispatcher = Alka::Dispatcher{isolate};
    state->callbacks  = {
            .onFulfilled = std::move(onFulfilled),
            .onRejected  = std::move(onRejected),
            .onTimeout   = std::move(onTimeout),
    };

    auto handle =
            std::make_unique<PromiseContinuationHandle>(PromiseContinuationHandle{.isolate = isolate, .state = state});

    v8::Local<v8::External> ext;
    v8::Local<v8::Function> okFn;
    v8::Local<v8::Function> errFn;
    v8::Local<v8::Promise>  derived;
    {
        const v8::TryCatch tc(isolate);
        ext = v8::External::New(isolate, handle.get());
        if (!v8::Function::New(ctx, &OnPromiseFulfilled, ext, 1).ToLocal(&okFn) ||
            !v8::Function::New(ctx, &OnPromiseRejected, ext, 1).ToLocal(&errFn) ||
            !promise->Then(ctx, okFn, errFn).ToLocal(&derived)) {
            RejectPromiseState(state, false, "failed attaching V8 promise continuation");
            return;
        }
        derived->MarkAsHandled();
    }

    auto* const rawHandle = handle.release();
    rawHandle->weakExt.Reset(isolate, ext);
    rawHandle->weakExt.SetWeak(rawHandle, &OnPromiseContWeakGc, v8::WeakCallbackType::kParameter);
    RegisterPromiseHandle(isolate, rawHandle);
    if (!bridge.trackPromiseContinuation(state)) {
        RejectPromiseState(state, false, "QQNT session stopped");
        return;
    }

    if (!timeoutMs || *timeoutMs == 0) {
        return;
    }
    auto&           timer = NtSubsystem::Correlator().timer();
    std::lock_guard lock(state->mutex);
    if (!state->settled.load(std::memory_order_relaxed)) {
        state->timer   = &timer;
        state->timerId = timer.schedule(*timeoutMs, [weakState = std::weak_ptr{state}] {
            const auto live = weakState.lock();
            if (!live || live->settled.load(std::memory_order_acquire)) {
                return;
            }
            if (!live->dispatcher.post([live] { InvokeInBridgeContext(live, [&] { TimeoutPromiseState(live); }); })) {
                TimeoutPromiseState(live);
            }
        });
    }
}

auto FormatProfileArea(const std::string_view country, const std::string_view province, const std::string_view city)
        -> std::string {
    std::string out;
    auto        appendPart = [&](const std::string_view part) {
        if (part.empty() || part == "0") {
            return;
        }
        if (!out.empty()) {
            out.push_back(' ');
        }
        out.append(part);
    };
    appendPart(country);
    appendPart(province);
    appendPart(city);
    return out;
}

auto ResolveUinFromKernelSync(v8::Isolate* isolate, const v8::Local<v8::Context> ctx, const std::string_view uid)
        -> std::int64_t {
    if (uid.empty()) {
        return 0;
    }
    if (const auto cached = NtStore::instance().getUin(uid); cached > 0) {
        return cached;
    }
    if (isolate == nullptr || ctx.IsEmpty()) {
        return 0;
    }
    const auto profSvc = NtSessionBridge::instance().getService(isolate, ctx, "getProfileService");
    if (profSvc.IsEmpty()) {
        return 0;
    }
    const std::string    uidStr{uid};
    const std::array     items   = {uidStr};
    v8::Local<v8::Value> args[2] = {
            V8Str(isolate, "CloverCore"),
            MakeV8StringArray(isolate, ctx, items),
    };
    if (auto syncMap = CallMethod(ctx, profSvc, "getUinByUid", args); syncMap && !syncMap->IsEmpty()) {
        std::int64_t uin = 0;
        if ((*syncMap)->IsMap()) {
            v8::Local<v8::Value> got;
            if ((*syncMap).As<v8::Map>()->Get(ctx, V8Str(isolate, uidStr)).ToLocal(&got)) {
                uin = ToInt64(ctx, got, 0);
            }
        } else if ((*syncMap)->IsObject()) {
            uin = ToInt64(ctx, GetProperty(ctx, (*syncMap).As<v8::Object>(), uidStr), 0);
        }
        if (uin > 0) {
            NtStore::instance().recordUidUin(uidStr, uin);
            return uin;
        }
    }
    if (const auto baseProf = QueryCachedBaseProfileSync(isolate, ctx, uid); baseProf && baseProf->uin > 0) {
        return baseProf->uin;
    }
    return 0;
}

auto ResolveUidFromKernelSync(v8::Isolate* isolate, const v8::Local<v8::Context> ctx, const std::int64_t uin)
        -> std::string {
    if (uin <= 0) {
        return {};
    }
    if (auto cached = NtStore::instance().getUid(uin); !cached.empty()) {
        return cached;
    }
    if (isolate == nullptr || ctx.IsEmpty()) {
        return {};
    }
    const auto profSvc = NtSessionBridge::instance().getService(isolate, ctx, "getProfileService");
    if (profSvc.IsEmpty()) {
        return {};
    }
    const std::string    uinStr  = std::to_string(uin);
    const std::array     items   = {uinStr};
    v8::Local<v8::Value> args[2] = {
            V8Str(isolate, "CloverCore"),
            MakeV8StringArray(isolate, ctx, items),
    };
    if (const auto syncMap = CallMethod(ctx, profSvc, "getUidByUin", args); syncMap && !syncMap->IsEmpty()) {
        std::string uid;
        if ((*syncMap)->IsMap()) {
            v8::Local<v8::Value> got;
            if (syncMap->As<v8::Map>()->Get(ctx, V8Str(isolate, uinStr)).ToLocal(&got) && got->IsString()) {
                uid = ToUtf8(isolate, got);
            }
        } else if ((*syncMap)->IsObject()) {
            uid = ToUtf8(isolate, GetProperty(ctx, (*syncMap).As<v8::Object>(), uinStr));
        }
        if (!uid.empty()) {
            NtStore::instance().recordUidUin(uid, uin);
            return uid;
        }
    }
    return {};
}

auto QueryCachedBaseProfileSync(v8::Isolate* isolate, const v8::Local<v8::Context> ctx, const std::string_view uid)
        -> std::optional<CachedBaseProfile> {
    if (uid.empty() || isolate == nullptr || ctx.IsEmpty()) {
        return std::nullopt;
    }
    const auto profSvc = NtSessionBridge::instance().getService(isolate, ctx, "getProfileService");
    if (profSvc.IsEmpty()) {
        return std::nullopt;
    }
    const std::string    uidStr{uid};
    const std::array     items   = {uidStr};
    v8::Local<v8::Value> args[2] = {
            V8Str(isolate, "CloverCore"),
            MakeV8StringArray(isolate, ctx, items),
    };
    auto pm = CallMethod(ctx, profSvc, "getCoreAndBaseInfo", args);
    if (!pm || pm->IsEmpty()) {
        return std::nullopt;
    }
    v8::Local<v8::Object> entry;
    if ((*pm)->IsMap()) {
        v8::Local<v8::Value> got;
        if (pm->As<v8::Map>()->Get(ctx, V8Str(isolate, uidStr)).ToLocal(&got) && got->IsObject()) {
            entry = got.As<v8::Object>();
        }
    } else if ((*pm)->IsObject()) {
        if (const auto got = GetProperty(ctx, (*pm).As<v8::Object>(), uidStr); !got.IsEmpty() && got->IsObject()) {
            entry = got.As<v8::Object>();
        }
    }
    if (entry.IsEmpty()) {
        return std::nullopt;
    }
    const auto        coreVal = GetProperty(ctx, entry, "coreInfo");
    const auto        baseVal = GetProperty(ctx, entry, "baseInfo");
    CachedBaseProfile out{};
    out.uin = ToInt64(ctx, GetProperty(ctx, entry, "uin"), 0);
    if (coreVal->IsObject()) {
        const auto core = coreVal.As<v8::Object>();
        if (out.uin <= 0) {
            out.uin = ToInt64(ctx, GetProperty(ctx, core, "uin"), 0);
        }
        out.nickname = ToUtf8(isolate, GetProperty(ctx, core, "nick"));
    }
    if (baseVal->IsObject()) {
        const auto base = baseVal.As<v8::Object>();
        out.sex         = ToInt32(ctx, GetProperty(ctx, base, "sex"), 0);
        out.age         = ToInt32(ctx, GetProperty(ctx, base, "age"), 0);
    }
    if (out.uin > 0) {
        NtStore::instance().recordUidUin(uidStr, out.uin);
    }
    return out;
}

} // namespace CloverNT::Core::Nt
