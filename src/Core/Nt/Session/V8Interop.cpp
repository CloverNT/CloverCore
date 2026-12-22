#include <CloverNT/API/Events/BuiltInEvents.hpp>
#include <CloverNT/API/HostEnv.hpp>
#include <CloverNT/API/Logger.hpp>
#include <CloverNT/Core/JsHost/ModuleResolver.hpp>
#include <CloverNT/Core/Nt/NtSubsystem.hpp>
#include <CloverNT/Core/Nt/Protocol/MediaInspector.hpp>
#include <CloverNT/Core/Nt/Protocol/OidbClient.hpp>
#include <CloverNT/Core/Nt/Session/NtEventRouter.hpp>
#include <CloverNT/Core/Nt/Session/NtSessionBridge.hpp>
#include <CloverNT/Core/Nt/Session/NtSessionBridgeInternal.hpp>
#include <CloverNT/Core/Nt/Session/UiTelemetrySimulator.hpp>
#include <CloverNT/Core/Nt/Store/NtStore.hpp>
#include <CloverNT/Core/Platform/NodeEnvironment.hpp>
#include <CloverNT/Runtime/Host.h>

#if defined(CloverNT_SYSTEM_WINDOWS)
    #ifndef WIN32_LEAN_AND_MEAN
        #define WIN32_LEAN_AND_MEAN
    #endif
    #include <Windows.h>
#endif

#include <Alka/Alka.hpp>
#include <nlohmann/json.hpp>

#include <charconv>
#include <chrono>
#include <cstring>
#include <filesystem>
#include <format>
#include <fstream>
#include <random>
#include <thread>
#include <utility>

namespace CloverNT::Core::Nt {

namespace {

    void DestroyPromiseCont(NtSessionBridge::TrackedPromiseCont* holder) noexcept {
        if (holder == nullptr) {
            return;
        }
        if (holder->owner != nullptr) {
            holder->owner->untrackPromiseContinuation(holder);
        }
        holder->weakExt.Reset();
        delete holder;
    }

    void OnPromiseContWeakGc(const v8::WeakCallbackInfo<NtSessionBridge::TrackedPromiseCont>& data) {
        auto* const holder = data.GetParameter();
        if (holder == nullptr) {
            return;
        }
        const bool wasPending = !holder->done;
        holder->done          = true;
        auto cb               = std::move(holder->onRejected);
        DestroyPromiseCont(holder);
        if (wasPending && cb) {
            cb("NT promise was garbage-collected before settling");
        }
    }

    void onPromiseFulfilled(const v8::FunctionCallbackInfo<v8::Value>& info) {
        auto* const holder = static_cast<NtSessionBridge::TrackedPromiseCont*>(info.Data().As<v8::External>()->Value());
        if (holder == nullptr || holder->done) {
            return;
        }
        holder->done        = true;
        auto* const isolate = info.GetIsolate();
        const auto  ctx     = isolate->GetCurrentContext();
        const auto  val     = info.Length() > 0 ? info[0] : v8::Local<v8::Value>{v8::Undefined(isolate)};
        const auto  cb      = std::move(holder->onFulfilled);
        DestroyPromiseCont(holder);
        if (cb) {
            cb(ctx, val);
        }
    }

    void onPromiseRejected(const v8::FunctionCallbackInfo<v8::Value>& info) {
        auto* const holder = static_cast<NtSessionBridge::TrackedPromiseCont*>(info.Data().As<v8::External>()->Value());
        if (holder == nullptr || holder->done) {
            return;
        }
        holder->done        = true;
        auto* const isolate = info.GetIsolate();
        const auto  val     = info.Length() > 0 ? info[0] : v8::Local<v8::Value>{v8::Undefined(isolate)};
        std::string msg     = ToUtf8(isolate, val);
        if (msg.empty()) {
            msg = "NT promise rejected";
        }
        const auto cb = std::move(holder->onRejected);
        DestroyPromiseCont(holder);
        if (cb) {
            cb(std::move(msg));
        }
    }

} // namespace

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
                       const std::string_view       opName) -> Expected<void> {
    if (val.IsEmpty() || !val->IsObject()) {
        return {};
    }
    const auto   obj                 = val.As<v8::Object>();
    std::int64_t code                = 0;
    bool         hasCode             = false;
    auto         tryParseStrictInt64 = [&](const v8::Local<v8::Value> v, std::int64_t& out) -> bool {
        if (v.IsEmpty() || v->IsUndefined() || v->IsNull()) {
            return false;
        }
        if (v->IsNumber()) {
            out = static_cast<std::int64_t>(v.As<v8::Number>()->Value());
            return true;
        }
        if (v->IsBigInt()) {
            bool lossless = false;
            out           = v.As<v8::BigInt>()->Int64Value(&lossless);
            return true;
        }
        if (v->IsString()) {
            const auto s = ToUtf8(isolate, v);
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

    const auto rProp = GetProperty(ctx, obj, "result");
    if (tryParseStrictInt64(rProp, code)) {
        hasCode = true;
    } else if (tryParseStrictInt64(GetProperty(ctx, obj, "errCode"), code)) {
        hasCode = true;
    } else if (tryParseStrictInt64(GetProperty(ctx, obj, "code"), code)) {
        hasCode = true;
    } else if (tryParseStrictInt64(GetProperty(ctx, obj, "errorCode"), code)) {
        hasCode = true;
    }
    if (hasCode && code != 0) {
        auto errMsg = ToUtf8(isolate, GetProperty(ctx, obj, "errMsg"));
        if (errMsg.empty()) {
            errMsg = ToUtf8(isolate, GetProperty(ctx, obj, "wording"));
        }
        if (errMsg.empty()) {
            errMsg = ToUtf8(isolate, GetProperty(ctx, obj, "errMs"));
        }
        if (errMsg.empty()) {
            if (const auto lei = GetProperty(ctx, obj, "loginErrorInfo"); !lei.IsEmpty() && lei->IsObject()) {
                const auto leiObj = lei.As<v8::Object>();
                errMsg            = ToUtf8(isolate, GetProperty(ctx, leiObj, "errMsg"));
                if (errMsg.empty()) {
                    errMsg = ToUtf8(isolate, GetProperty(ctx, leiObj, "tipsContent"));
                }
            }
        }
        return Unexpected(MakeError(ErrorCategory::General,
                                    CommonErrorCode::OperationFailed,
                                    std::format("{} failed (code={}): {}", opName, code, errMsg)));
    }

    if (!rProp.IsEmpty() && rProp->IsObject() && !rProp->IsArray()) {
        const auto   rObj  = rProp.As<v8::Object>();
        std::int64_t rCode = 0;
        if (tryParseStrictInt64(GetProperty(ctx, rObj, "errorCode"), rCode) && rCode != 0) {
            auto msg = ToUtf8(isolate, GetProperty(ctx, rObj, "wording"));
            if (msg.empty()) {
                msg = ToUtf8(isolate, GetProperty(ctx, obj, "errMsg"));
            }
            return Unexpected(MakeError(ErrorCategory::General,
                                        CommonErrorCode::OperationFailed,
                                        std::format("{} failed (errorCode={}): {}", opName, rCode, msg)));
        }
    }

    if (const auto rspVal = GetProperty(ctx, obj, "response");
        !rspVal.IsEmpty() && rspVal->IsObject() && !rspVal->IsArray()) {
        const auto   rspObj  = rspVal.As<v8::Object>();
        std::int64_t rspCode = 0;
        if (tryParseStrictInt64(GetProperty(ctx, rspObj, "result"), rspCode) && rspCode != 0) {
            auto msg = ToUtf8(isolate, GetProperty(ctx, rspObj, "errMs"));
            if (msg.empty()) {
                msg = ToUtf8(isolate, GetProperty(ctx, rspObj, "errMsg"));
            }
            return Unexpected(MakeError(ErrorCategory::General,
                                        CommonErrorCode::OperationFailed,
                                        std::format("{} failed (result={}): {}", opName, rspCode, msg)));
        }
    }

    if (const auto rspVal = GetProperty(ctx, obj, "rsp");
        !rspVal.IsEmpty() && rspVal->IsObject() && !rspVal->IsArray()) {
        const auto   rspObj  = rspVal.As<v8::Object>();
        std::int64_t rspCode = 0;
        if ((tryParseStrictInt64(GetProperty(ctx, rspObj, "err_code"), rspCode) ||
             tryParseStrictInt64(GetProperty(ctx, rspObj, "errorCode"), rspCode)) &&
            rspCode != 0) {
            auto msg = ToUtf8(isolate, GetProperty(ctx, rspObj, "err_msg"));
            if (msg.empty()) {
                msg = ToUtf8(isolate, GetProperty(ctx, rspObj, "errMsg"));
            }
            return Unexpected(MakeError(ErrorCategory::General,
                                        CommonErrorCode::OperationFailed,
                                        std::format("{} failed (rsp.code={}): {}", opName, rspCode, msg)));
        }
    }

    for (const std::string_view sigWrap: {"pt4tokens", "openidInfo", "sigInfo"}) {
        if (const auto sw = GetProperty(ctx, obj, sigWrap); !sw.IsEmpty() && sw->IsObject()) {
            if (const auto ei = GetProperty(ctx, sw.As<v8::Object>(), "errorInfo"); !ei.IsEmpty() && ei->IsObject()) {
                std::int64_t eCode = 0;
                if (tryParseStrictInt64(GetProperty(ctx, ei.As<v8::Object>(), "errCode"), eCode) && eCode != 0) {
                    const auto msg = ToUtf8(isolate, GetProperty(ctx, ei.As<v8::Object>(), "errMsg"));
                    return Unexpected(MakeError(ErrorCategory::General,
                                                CommonErrorCode::OperationFailed,
                                                std::format("{} failed (errCode={}): {}", opName, eCode, msg)));
                }
            }
        }
    }

    auto checkCommonResult = [&](const v8::Local<v8::Value> crVal) -> Expected<void> {
        if (crVal.IsEmpty() || !crVal->IsObject()) {
            return {};
        }
        const auto crObj = crVal.As<v8::Object>();
        if (std::int64_t rc = 0; tryParseStrictInt64(GetProperty(ctx, crObj, "retCode"), rc) && rc != 0) {
            auto msg = ToUtf8(isolate, GetProperty(ctx, crObj, "clientWording"));
            if (msg.empty()) {
                msg = ToUtf8(isolate, GetProperty(ctx, crObj, "retMsg"));
            }
            return Unexpected(MakeError(ErrorCategory::General,
                                        CommonErrorCode::OperationFailed,
                                        std::format("{} failed (retCode={}): {}", opName, rc, msg)));
        }
        return {};
    };
    for (const std::string_view directCommonKey: {"groupFileCommonResult", "groupSpaceResult", "groupFileInfoResult"}) {
        if (auto ok = checkCommonResult(GetProperty(ctx, obj, directCommonKey)); !ok) {
            return ok;
        }
    }
    for (const std::string_view wrapperKey:
         {"resultWithGroupItem", "renameGroupFileResult", "moveGroupFileResult", "transGroupFileResult"}) {
        if (const auto sub = GetProperty(ctx, obj, wrapperKey); !sub.IsEmpty() && sub->IsObject()) {
            const auto subObj = sub.As<v8::Object>();
            if (auto ok = checkCommonResult(GetProperty(ctx, subObj, "result")); !ok) {
                return ok;
            }
            if (const auto failList = GetProperty(ctx, subObj, "failFileIdList");
                !failList.IsEmpty() && failList->IsArray() && failList.As<v8::Array>()->Length() > 0) {
                return Unexpected(
                        MakeError(ErrorCategory::General,
                                  CommonErrorCode::OperationFailed,
                                  std::format("{} failed for {} file(s)", opName, failList.As<v8::Array>()->Length())));
            }
        }
    }
    return {};
}

void AttachV8PromiseContinuation(v8::Isolate*                                                      isolate,
                                 const v8::Local<v8::Context>                                      ctx,
                                 const v8::Local<v8::Value>                                        maybePromise,
                                 std::function<void(v8::Local<v8::Context>, v8::Local<v8::Value>)> onFulfilled,
                                 std::function<void(std::string)>                                  onRejected) {
    if (maybePromise.IsEmpty() || !maybePromise->IsPromise()) {
        if (onFulfilled) {
            onFulfilled(ctx, maybePromise);
        }
        return;
    }
    const auto promise = maybePromise.As<v8::Promise>();
    if (promise->State() == v8::Promise::kFulfilled) {
        if (onFulfilled) {
            onFulfilled(ctx, promise->Result());
        }
        return;
    }
    if (promise->State() == v8::Promise::kRejected) {
        promise->MarkAsHandled();
        if (onRejected) {
            onRejected(ToUtf8(isolate, promise->Result()));
        }
        return;
    }

    auto& bridge = NtSessionBridge::instance();
    auto* holder = new NtSessionBridge::TrackedPromiseCont{
            .owner       = &bridge,
            .onFulfilled = std::move(onFulfilled),
            .onRejected  = std::move(onRejected),
    };
    const auto              ext = v8::External::New(isolate, holder);
    v8::Local<v8::Function> okFn;
    v8::Local<v8::Function> errFn;
    if (!v8::Function::New(ctx, &onPromiseFulfilled, ext, 1).ToLocal(&okFn) ||
        !v8::Function::New(ctx, &onPromiseRejected, ext, 1).ToLocal(&errFn) ||
        promise->Then(ctx, okFn, errFn).IsEmpty()) {
        const auto cb = std::move(holder->onRejected);
        delete holder;
        if (cb) {
            cb("failed attaching V8 promise continuation");
        }
        return;
    }
    holder->weakExt.Reset(isolate, ext);
    holder->weakExt.SetWeak(holder, &OnPromiseContWeakGc, v8::WeakCallbackType::kParameter);
    bridge.trackPromiseContinuation(holder);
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
