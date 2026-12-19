#include <CloverNT/API/Events/BuiltInEvents.hpp>
#include <CloverNT/API/HostEnv.hpp>
#include <CloverNT/API/Logger.hpp>
#include <CloverNT/Core/Modules/PluginRuntime/Bridge/ModuleResolver.hpp>
#include <CloverNT/Core/Nt/Protocol/KernelPacketFallback.hpp>
#include <CloverNT/Core/Nt/Protocol/MediaInspector.hpp>
#include <CloverNT/Core/Nt/Services/NtEngineServiceBackend.hpp>
#include <CloverNT/Core/Nt/Session/NtEventRouter.hpp>
#include <CloverNT/Core/Nt/Session/NtSessionBridge.hpp>
#include <CloverNT/Core/Nt/Session/O3Controller.hpp>
#include <CloverNT/Core/Nt/Store/NtStore.hpp>
#include <CloverNT/Core/Platform/NodeEnvironment.hpp>
#include <CloverNT/Runtime/Host.h>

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

namespace CloverNT::Core::NtEngine {

namespace {

    auto bridgeLogger() -> Logger& {
        static auto inst = LoggerRegistry::getInstance().getOrCreate("NtSession");
        return *inst;
    }

    struct PromiseContHolder {
        std::function<void(v8::Local<v8::Context>, v8::Local<v8::Value>)> onFulfilled;
        std::function<void(std::string)>                                  onRejected;
        bool                                                              done{false};
    };

    void onPromiseFulfilled(const v8::FunctionCallbackInfo<v8::Value>& info) {
        auto* holder = static_cast<PromiseContHolder*>(info.Data().As<v8::External>()->Value());
        if (holder == nullptr || holder->done) {
            return;
        }
        holder->done        = true;
        auto* const isolate = info.GetIsolate();
        const auto  ctx     = isolate->GetCurrentContext();
        const auto  val     = info.Length() > 0 ? info[0] : v8::Local<v8::Value>{v8::Undefined(isolate)};
        const auto  cb      = std::move(holder->onFulfilled);
        delete holder;
        if (cb) {
            cb(ctx, val);
        }
    }

    void onPromiseRejected(const v8::FunctionCallbackInfo<v8::Value>& info) {
        auto* holder = static_cast<PromiseContHolder*>(info.Data().As<v8::External>()->Value());
        if (holder == nullptr || holder->done) {
            return;
        }
        holder->done        = true;
        auto* const isolate = info.GetIsolate();
        const auto  val     = info.Length() > 0 ? info[0] : v8::Local<v8::Value>{v8::Undefined(isolate)};
        std::string msg     = toUtf8(isolate, val);
        if (msg.empty()) {
            msg = "NT promise rejected";
        }
        const auto cb = std::move(holder->onRejected);
        delete holder;
        if (cb) {
            cb(std::move(msg));
        }
    }

    [[nodiscard]] auto readHeadlessSnapshot() -> std::optional<CloverHeadlessConfigSnapshot> {
        using GetCfgFn       = CloverBool(CloverNT_KERNEL_CALL*)(CloverHeadlessConfigSnapshot*);
        static const auto fn = reinterpret_cast<GetCfgFn>(Host::resolveHostSymbol("CloverHostGetHeadlessConfig"));
        if (fn == nullptr) {
            return std::nullopt;
        }
        CloverHeadlessConfigSnapshot snap{};
        if (fn(&snap) == 0) {
            return std::nullopt;
        }
        return snap;
    }

    struct HeadlessRuntimeMetadata {
        std::string dataDir;
        std::string qqVer;
        std::string appId;
        std::string qua;
        std::string hostName;
        std::string osVer;
        std::string osRel;
        std::string cpuName;
        std::string guid;
    };

    [[nodiscard]] auto resolveHeadlessRuntimeMetadata(v8::Isolate*                                       isolate,
                                                      const v8::Local<v8::Context>                       ctx,
                                                      const v8::Local<v8::Object>                        loginSvc,
                                                      const std::optional<CloverHeadlessConfigSnapshot>& snapOpt)
            -> HeadlessRuntimeMetadata {
        auto nonEmptyOr = [](const char* s, std::string fallback) -> std::string {
            return (s != nullptr && s[0] != '\0') ? std::string{s} : std::move(fallback);
        };
        const auto        hostEnv   = Host::environment();
        const std::string rawVer    = snapOpt ? nonEmptyOr(snapOpt->qqVersion, hostEnv.qqVersion) : hostEnv.qqVersion;
        const auto        dashPos   = rawVer.find('-');
        const std::string baseVer   = dashPos != std::string::npos ? rawVer.substr(0, dashPos) : rawVer;
        const std::string verSuffix = dashPos != std::string::npos ? rawVer.substr(dashPos + 1) : hostEnv.buildId;
        const std::string buildId   = snapOpt ? nonEmptyOr(snapOpt->buildId, verSuffix) : verSuffix;

        HeadlessRuntimeMetadata meta{};
        meta.dataDir = snapOpt ? nonEmptyOr(snapOpt->dataDir, hostEnv.dataDir) : hostEnv.dataDir;
        meta.qqVer =
                (dashPos != std::string::npos || buildId.empty()) ? rawVer : std::format("{}-{}", baseVer, buildId);
        meta.appId    = snapOpt ? nonEmptyOr(snapOpt->appId, hostEnv.appId) : hostEnv.appId;
        meta.qua      = snapOpt ? nonEmptyOr(snapOpt->qua, hostEnv.qua) : hostEnv.qua;
#if defined(CloverNT_SYSTEM_MACOS)
        constexpr const char*  kDefaultHostName  = "MacBook-Pro.local";
        constexpr const char*  kDefaultOsVer     = "macOS 15.3.1";
        constexpr const char*  kDefaultOsRel     = "24.3.0";
#elif defined(CloverNT_SYSTEM_LINUX)
        constexpr const char*  kDefaultHostName  = "clover-desktop";
        constexpr const char*  kDefaultOsVer     = "Linux 6.8.0";
        constexpr const char*  kDefaultOsRel     = "6.8.0";
#else
        constexpr const char*  kDefaultHostName  = "DESKTOP-CLOVER";
        constexpr const char*  kDefaultOsVer     = "Windows 10.0.22631";
        constexpr const char*  kDefaultOsRel     = "10.0.22631";
#endif
        meta.hostName = snapOpt ? nonEmptyOr(snapOpt->hostName, kDefaultHostName) : kDefaultHostName;
        meta.osVer    = snapOpt ? nonEmptyOr(snapOpt->osVersion, kDefaultOsVer) : kDefaultOsVer;
        meta.osRel    = snapOpt ? nonEmptyOr(snapOpt->osRelease, kDefaultOsRel) : kDefaultOsRel;
        meta.cpuName  = snapOpt ? nonEmptyOr(snapOpt->cpuName, "") : "";

        const std::string rawGuid = snapOpt ? nonEmptyOr(snapOpt->machineGuid, meta.hostName) : meta.hostName;
        meta.guid                 = md5StringHex(rawGuid);
        if (!loginSvc.IsEmpty()) {
            if (auto nativeGuid = callMethod(ctx, loginSvc, "getMachineGuid");
                nativeGuid && (*nativeGuid)->IsString()) {
                if (const auto ng = toUtf8(isolate, *nativeGuid); !ng.empty()) {
                    meta.guid = ng;
                }
            }
        }
        return meta;
    }

} // namespace

auto v8Str(v8::Isolate* isolate, const std::string_view text) -> v8::Local<v8::String> {
    return v8::String::NewFromUtf8(isolate, text.data(), v8::NewStringType::kNormal, static_cast<int>(text.size()))
            .ToLocalChecked();
}

auto toUtf8(v8::Isolate* isolate, const v8::Local<v8::Value> val) -> std::string {
    if (val.IsEmpty() || val->IsUndefined() || val->IsNull()) {
        return {};
    }
    const v8::String::Utf8Value utf8(isolate, val);
    return *utf8 != nullptr ? std::string{*utf8, (utf8.length())} : std::string{};
}

auto toInt64(const v8::Local<v8::Context> ctx, const v8::Local<v8::Value> val, const std::int64_t fallback)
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
        const auto s = toUtf8(v8::Isolate::GetCurrent(), val);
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

auto toInt32(const v8::Local<v8::Context> ctx, const v8::Local<v8::Value> val, const std::int32_t fallback)
        -> std::int32_t {
    return static_cast<std::int32_t>(toInt64(ctx, val, fallback));
}

bool toBool(v8::Isolate* isolate, const v8::Local<v8::Value> val, const bool fallback) {
    if (val.IsEmpty() || val->IsUndefined() || val->IsNull()) {
        return fallback;
    }
    return val->BooleanValue(isolate);
}

auto getProp(const v8::Local<v8::Context> ctx, const v8::Local<v8::Object> obj, const std::string_view key)
        -> v8::Local<v8::Value> {
    if (obj.IsEmpty()) {
        return {};
    }
    v8::Local<v8::Value> out;
    if (obj->Get(ctx, v8Str(v8::Isolate::GetCurrent(), key)).ToLocal(&out)) {
        return out;
    }
    return {};
}

void setProp(const v8::Local<v8::Context> ctx,
             const v8::Local<v8::Object>  obj,
             const std::string_view       key,
             const v8::Local<v8::Value>   val) {
    if (!obj.IsEmpty() && !val.IsEmpty()) {
        (void) obj->Set(ctx, v8Str(v8::Isolate::GetCurrent(), key), val);
    }
}

void setPropStr(const v8::Local<v8::Context> ctx,
                const v8::Local<v8::Object>  obj,
                const std::string_view       key,
                const std::string_view       val) {
    setProp(ctx, obj, key, v8Str(v8::Isolate::GetCurrent(), val));
}

void setPropInt(const v8::Local<v8::Context> ctx,
                const v8::Local<v8::Object>  obj,
                const std::string_view       key,
                const std::int64_t           val) {
    setProp(ctx, obj, key, v8::Number::New(v8::Isolate::GetCurrent(), static_cast<double>(val)));
}

void setPropBool(const v8::Local<v8::Context> ctx,
                 const v8::Local<v8::Object>  obj,
                 const std::string_view       key,
                 const bool                   val) {
    setProp(ctx, obj, key, v8::Boolean::New(v8::Isolate::GetCurrent(), val));
}

auto callMethod(const v8::Local<v8::Context>          ctx,
                const v8::Local<v8::Object>           recv,
                const std::string_view                method,
                const std::span<v8::Local<v8::Value>> args) -> Expected<v8::Local<v8::Value>> {
    auto* const isolate = v8::Isolate::GetCurrent();
    if (recv.IsEmpty()) {
        return unexpected(makeError(ErrorCategory::Plugin,
                                    CommonErrorCode::InvalidState,
                                    "receiver object is empty for " + std::string{method}));
    }
    const auto fnVal = getProp(ctx, recv, method);
    if (fnVal.IsEmpty() || !fnVal->IsFunction()) {
        return unexpected(makeError(ErrorCategory::Plugin,
                                    CommonErrorCode::NotFound,
                                    "method not found on NT wrapper: " + std::string{method}));
    }
    v8::TryCatch         tc(isolate);
    v8::Local<v8::Value> result;
    if (!fnVal.As<v8::Function>()
                 ->Call(ctx, recv, static_cast<int>(args.size()), args.empty() ? nullptr : args.data())
                 .ToLocal(&result)) {
        const auto msg = tc.HasCaught() ? toUtf8(isolate, tc.Exception()) : ("call failed: " + std::string{method});
        return unexpected(makeError(ErrorCategory::General, CommonErrorCode::OperationFailed, msg));
    }
    return result;
}

auto createJsListenerProxy(v8::Isolate* isolate, const v8::Local<v8::Context> ctx, const v8::Local<v8::Object> handlers)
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
    if (!v8::Script::Compile(ctx, v8Str(isolate, kSrc)).ToLocal(&script)) {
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

auto makeV8StringArray(v8::Isolate* isolate, const v8::Local<v8::Context> ctx, const std::span<const std::string> items)
        -> v8::Local<v8::Array> {
    const auto arr = v8::Array::New(isolate, static_cast<int>(items.size()));
    for (std::size_t i = 0; i < items.size(); ++i) {
        (void) arr->Set(ctx, static_cast<std::uint32_t>(i), v8Str(isolate, items[i]));
    }
    return arr;
}

auto makeV8StringSet(v8::Isolate* isolate, const v8::Local<v8::Context> ctx, std::span<const std::string> items)
        -> v8::Local<v8::Set> {
    auto set = v8::Set::New(isolate);
    for (const auto& item: items) {
        (void) set->Add(ctx, v8Str(isolate, item)).ToLocal(&set);
    }
    return set;
}

auto makeV8Uint8Array(v8::Isolate* isolate, const std::span<const std::uint8_t> bytes) -> v8::Local<v8::Uint8Array> {
    auto ab = v8::ArrayBuffer::New(isolate, bytes.size());
    if (!bytes.empty() && ab->Data() != nullptr) {
        std::memcpy(ab->Data(), bytes.data(), bytes.size());
    }
    return v8::Uint8Array::New(ab, 0, bytes.size());
}

auto extractV8Bytes(const v8::Local<v8::Value> val) -> std::vector<std::uint8_t> {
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

auto checkNtCallResult(v8::Isolate*                 isolate,
                       const v8::Local<v8::Context> ctx,
                       v8::Local<v8::Value>         val,
                       const std::string_view       opName) -> Expected<void> {
    if (val.IsEmpty() || !val->IsObject()) {
        return {};
    }
    const auto   obj     = val.As<v8::Object>();
    std::int64_t code    = 0;
    bool         hasCode = false;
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
            const auto s = toUtf8(isolate, v);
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

    const auto rProp = getProp(ctx, obj, "result");
    if (tryParseStrictInt64(rProp, code)) {
        hasCode = true;
    } else if (tryParseStrictInt64(getProp(ctx, obj, "errCode"), code)) {
        hasCode = true;
    } else if (tryParseStrictInt64(getProp(ctx, obj, "code"), code)) {
        hasCode = true;
    } else if (tryParseStrictInt64(getProp(ctx, obj, "errorCode"), code)) {
        hasCode = true;
    }
    if (hasCode && code != 0) {
        auto errMsg = toUtf8(isolate, getProp(ctx, obj, "errMsg"));
        if (errMsg.empty()) {
            errMsg = toUtf8(isolate, getProp(ctx, obj, "wording"));
        }
        if (errMsg.empty()) {
            errMsg = toUtf8(isolate, getProp(ctx, obj, "errMs"));
        }
        if (errMsg.empty()) {
            if (const auto lei = getProp(ctx, obj, "loginErrorInfo"); !lei.IsEmpty() && lei->IsObject()) {
                const auto leiObj = lei.As<v8::Object>();
                errMsg            = toUtf8(isolate, getProp(ctx, leiObj, "errMsg"));
                if (errMsg.empty()) {
                    errMsg = toUtf8(isolate, getProp(ctx, leiObj, "tipsContent"));
                }
            }
        }
        return unexpected(makeError(ErrorCategory::General,
                                    CommonErrorCode::OperationFailed,
                                    std::format("{} failed (code={}): {}", opName, code, errMsg)));
    }

    if (!rProp.IsEmpty() && rProp->IsObject() && !rProp->IsArray()) {
        const auto   rObj  = rProp.As<v8::Object>();
        std::int64_t rCode = 0;
        if (tryParseStrictInt64(getProp(ctx, rObj, "errorCode"), rCode) && rCode != 0) {
            auto msg = toUtf8(isolate, getProp(ctx, rObj, "wording"));
            if (msg.empty()) {
                msg = toUtf8(isolate, getProp(ctx, obj, "errMsg"));
            }
            return unexpected(makeError(ErrorCategory::General,
                                        CommonErrorCode::OperationFailed,
                                        std::format("{} failed (errorCode={}): {}", opName, rCode, msg)));
        }
    }

    if (const auto rspVal = getProp(ctx, obj, "response");
        !rspVal.IsEmpty() && rspVal->IsObject() && !rspVal->IsArray()) {
        const auto   rspObj  = rspVal.As<v8::Object>();
        std::int64_t rspCode = 0;
        if (tryParseStrictInt64(getProp(ctx, rspObj, "result"), rspCode) && rspCode != 0) {
            auto msg = toUtf8(isolate, getProp(ctx, rspObj, "errMs"));
            if (msg.empty()) {
                msg = toUtf8(isolate, getProp(ctx, rspObj, "errMsg"));
            }
            return unexpected(makeError(ErrorCategory::General,
                                        CommonErrorCode::OperationFailed,
                                        std::format("{} failed (result={}): {}", opName, rspCode, msg)));
        }
    }

    if (const auto rspVal = getProp(ctx, obj, "rsp"); !rspVal.IsEmpty() && rspVal->IsObject() && !rspVal->IsArray()) {
        const auto   rspObj  = rspVal.As<v8::Object>();
        std::int64_t rspCode = 0;
        if ((tryParseStrictInt64(getProp(ctx, rspObj, "err_code"), rspCode) ||
             tryParseStrictInt64(getProp(ctx, rspObj, "errorCode"), rspCode)) &&
            rspCode != 0) {
            auto msg = toUtf8(isolate, getProp(ctx, rspObj, "err_msg"));
            if (msg.empty()) {
                msg = toUtf8(isolate, getProp(ctx, rspObj, "errMsg"));
            }
            return unexpected(makeError(ErrorCategory::General,
                                        CommonErrorCode::OperationFailed,
                                        std::format("{} failed (rsp.code={}): {}", opName, rspCode, msg)));
        }
    }

    for (const std::string_view sigWrap: {"pt4tokens", "openidInfo", "sigInfo"}) {
        if (const auto sw = getProp(ctx, obj, sigWrap); !sw.IsEmpty() && sw->IsObject()) {
            if (const auto ei = getProp(ctx, sw.As<v8::Object>(), "errorInfo"); !ei.IsEmpty() && ei->IsObject()) {
                std::int64_t eCode = 0;
                if (tryParseStrictInt64(getProp(ctx, ei.As<v8::Object>(), "errCode"), eCode) && eCode != 0) {
                    const auto msg = toUtf8(isolate, getProp(ctx, ei.As<v8::Object>(), "errMsg"));
                    return unexpected(makeError(ErrorCategory::General,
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
        const auto   crObj = crVal.As<v8::Object>();
        if (std::int64_t rc = 0; tryParseStrictInt64(getProp(ctx, crObj, "retCode"), rc) && rc != 0) {
            auto msg = toUtf8(isolate, getProp(ctx, crObj, "clientWording"));
            if (msg.empty()) {
                msg = toUtf8(isolate, getProp(ctx, crObj, "retMsg"));
            }
            return unexpected(makeError(ErrorCategory::General,
                                        CommonErrorCode::OperationFailed,
                                        std::format("{} failed (retCode={}): {}", opName, rc, msg)));
        }
        return {};
    };
    for (const std::string_view directCommonKey:
         {"groupFileCommonResult", "groupSpaceResult", "groupFileInfoResult"}) {
        if (auto ok = checkCommonResult(getProp(ctx, obj, directCommonKey)); !ok) {
            return ok;
        }
    }
    for (const std::string_view wrapperKey:
         {"resultWithGroupItem", "renameGroupFileResult", "moveGroupFileResult", "transGroupFileResult"}) {
        if (const auto sub = getProp(ctx, obj, wrapperKey); !sub.IsEmpty() && sub->IsObject()) {
            const auto subObj = sub.As<v8::Object>();
            if (auto ok = checkCommonResult(getProp(ctx, subObj, "result")); !ok) {
                return ok;
            }
            if (const auto failList = getProp(ctx, subObj, "failFileIdList");
                !failList.IsEmpty() && failList->IsArray() && failList.As<v8::Array>()->Length() > 0) {
                return unexpected(makeError(ErrorCategory::General,
                                            CommonErrorCode::OperationFailed,
                                            std::format("{} failed for {} file(s)",
                                                        opName,
                                                        failList.As<v8::Array>()->Length())));
            }
        }
    }
    return {};
}

void attachV8PromiseContinuation(v8::Isolate*                                                      isolate,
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
            onRejected(toUtf8(isolate, promise->Result()));
        }
        return;
    }

    auto* holder = new PromiseContHolder{.onFulfilled = std::move(onFulfilled), .onRejected = std::move(onRejected)};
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
    }
}

auto formatProfileArea(const std::string_view country, const std::string_view province, const std::string_view city)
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

auto resolveUinFromKernelSync(v8::Isolate* isolate, const v8::Local<v8::Context> ctx, const std::string_view uid)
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
            v8Str(isolate, "CloverCore"),
            makeV8StringArray(isolate, ctx, items),
    };
    if (auto syncMap = callMethod(ctx, profSvc, "getUinByUid", args); syncMap && !syncMap->IsEmpty()) {
        std::int64_t uin = 0;
        if ((*syncMap)->IsMap()) {
            v8::Local<v8::Value> got;
            if ((*syncMap).As<v8::Map>()->Get(ctx, v8Str(isolate, uidStr)).ToLocal(&got)) {
                uin = toInt64(ctx, got, 0);
            }
        } else if ((*syncMap)->IsObject()) {
            uin = toInt64(ctx, getProp(ctx, (*syncMap).As<v8::Object>(), uidStr), 0);
        }
        if (uin > 0) {
            NtStore::instance().recordUidUin(uidStr, uin);
            return uin;
        }
    }
    if (const auto baseProf = queryCachedBaseProfileSync(isolate, ctx, uid); baseProf && baseProf->uin > 0) {
        return baseProf->uin;
    }
    return 0;
}

auto resolveUidFromKernelSync(v8::Isolate* isolate, const v8::Local<v8::Context> ctx, const std::int64_t uin)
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
            v8Str(isolate, "CloverCore"),
            makeV8StringArray(isolate, ctx, items),
    };
    if (const auto syncMap = callMethod(ctx, profSvc, "getUidByUin", args); syncMap && !syncMap->IsEmpty()) {
        std::string uid;
        if ((*syncMap)->IsMap()) {
            v8::Local<v8::Value> got;
            if (syncMap->As<v8::Map>()->Get(ctx, v8Str(isolate, uinStr)).ToLocal(&got) && got->IsString()) {
                uid = toUtf8(isolate, got);
            }
        } else if ((*syncMap)->IsObject()) {
            uid = toUtf8(isolate, getProp(ctx, (*syncMap).As<v8::Object>(), uinStr));
        }
        if (!uid.empty()) {
            NtStore::instance().recordUidUin(uid, uin);
            return uid;
        }
    }
    return {};
}

auto queryCachedBaseProfileSync(v8::Isolate* isolate, const v8::Local<v8::Context> ctx, const std::string_view uid)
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
            v8Str(isolate, "CloverCore"),
            makeV8StringArray(isolate, ctx, items),
    };
    auto pm = callMethod(ctx, profSvc, "getCoreAndBaseInfo", args);
    if (!pm || pm->IsEmpty()) {
        return std::nullopt;
    }
    v8::Local<v8::Object> entry;
    if ((*pm)->IsMap()) {
        v8::Local<v8::Value> got;
        if (pm->As<v8::Map>()->Get(ctx, v8Str(isolate, uidStr)).ToLocal(&got) && got->IsObject()) {
            entry = got.As<v8::Object>();
        }
    } else if ((*pm)->IsObject()) {
        if (const auto got = getProp(ctx, (*pm).As<v8::Object>(), uidStr); !got.IsEmpty() && got->IsObject()) {
            entry = got.As<v8::Object>();
        }
    }
    if (entry.IsEmpty()) {
        return std::nullopt;
    }
    const auto        coreVal = getProp(ctx, entry, "coreInfo");
    const auto        baseVal = getProp(ctx, entry, "baseInfo");
    CachedBaseProfile out{};
    out.uin = toInt64(ctx, getProp(ctx, entry, "uin"), 0);
    if (coreVal->IsObject()) {
        const auto core = coreVal.As<v8::Object>();
        if (out.uin <= 0) {
            out.uin = toInt64(ctx, getProp(ctx, core, "uin"), 0);
        }
        out.nickname = toUtf8(isolate, getProp(ctx, core, "nick"));
    }
    if (baseVal->IsObject()) {
        const auto base = baseVal.As<v8::Object>();
        out.sex         = toInt32(ctx, getProp(ctx, base, "sex"), 0);
        out.age         = toInt32(ctx, getProp(ctx, base, "age"), 0);
    }
    if (out.uin > 0) {
        NtStore::instance().recordUidUin(uidStr, out.uin);
    }
    return out;
}

auto NtSessionBridge::instance() noexcept -> NtSessionBridge& {
    static auto* const sInstance = new NtSessionBridge{};
    return *sInstance;
}

auto NtSessionBridge::startHeadless() -> Expected<void> {
    setServiceBackend(&NtEngineServiceBackend::instance());
    Host::setPhase("starting-nt");
    auto* const currentIso = v8::Isolate::TryGetCurrent();
    if (currentIso == nullptr || !Platform::NodeEnvironment::isPresent()) {
        return unexpected(
                makeError(ErrorCategory::Plugin, CommonErrorCode::InvalidState, "Node environment is not attached"));
    }
    const v8::Isolate::Scope     is(currentIso);
    const v8::HandleScope        hs(currentIso);
    Platform::EnvironmentContext envCtx{};
    if (!Platform::NodeEnvironment::current(envCtx) || envCtx.isolate == nullptr || envCtx.context.IsEmpty()) {
        return unexpected(
                makeError(ErrorCategory::Plugin, CommonErrorCode::InvalidState, "Node environment is not attached"));
    }
    auto* const              isolate = envCtx.isolate;
    const auto               ctx     = envCtx.context;
    const v8::Context::Scope cs(ctx);
    {
        std::lock_guard lock(mMutex);
        mIsolate.store(isolate, std::memory_order_release);
        mContext.Reset(isolate, ctx);
        mDispatcher = Alka::Dispatcher{isolate};
    }

    const auto  snapOpt         = readHeadlessSnapshot();
    const char* wrapperOverride = snapOpt && snapOpt->wrapperPath != nullptr && snapOpt->wrapperPath[0] != '\0'
                                          ? snapOpt->wrapperPath
                                          : nullptr;

    using LoadWrapperFn = CloverBool(CloverNT_KERNEL_CALL*)(const char*, char*, std::size_t);
    if (const auto loadFn = reinterpret_cast<LoadWrapperFn>(Host::resolveHostSymbol("CloverHostLoadWrapper"));
        loadFn != nullptr) {
        char errBuf[512]{};
        if (loadFn(wrapperOverride, errBuf, sizeof(errBuf)) == 0) {
            if (wrapperOverride == nullptr) {
                bridgeLogger().info("Standalone headless mode initialized (wrapper=none)");
                Host::setPhase("ready");
                return {};
            }
            return unexpected(makeError(ErrorCategory::Plugin, CommonErrorCode::OperationFailed, std::string{errBuf}));
        }
    }

    static constexpr const char* kBindWrapperSrc = "(function() {\n"
                                                   "  if (typeof process._linkedBinding === 'function') {\n"
                                                   "    try {\n"
                                                   "      const shim = process._linkedBinding('clovernt_napi_shim');\n"
                                                   "      if (shim && typeof shim.bindLoadedWrapper === 'function') {\n"
                                                   "        return shim.bindLoadedWrapper();\n"
                                                   "      }\n"
                                                   "    } catch (_) {}\n"
                                                   "  }\n"
                                                   "  return null;\n"
                                                   "})()";
    v8::Local<v8::Script>        bindScript;
    v8::Local<v8::Value>         exportsVal;
    if (!v8::Script::Compile(ctx, v8Str(isolate, kBindWrapperSrc)).ToLocal(&bindScript) ||
        !bindScript->Run(ctx).ToLocal(&exportsVal) || !exportsVal->IsObject()) {
        if (wrapperOverride == nullptr) {
            Host::setPhase("ready");
            return {};
        }
        return unexpected(
                makeError(ErrorCategory::Plugin, CommonErrorCode::InvalidState, "failed binding wrapper.node exports"));
    }

    using SetBoundFn = void(CloverNT_KERNEL_CALL*)(CloverBool);
    if (const auto setBound = reinterpret_cast<SetBoundFn>(Host::resolveHostSymbol("CloverHostSetWrapperBound"))) {
        setBound(1);
    }

    const auto exports = exportsVal.As<v8::Object>();
    onWrapperExportsAvailable(isolate, ctx, exports);

    const auto engineCls = getProp(ctx, exports, "NodeIQQNTWrapperEngine");
    if (!engineCls->IsObject()) {
        return unexpected(makeError(
                ErrorCategory::Plugin, CommonErrorCode::NotFound, "NodeIQQNTWrapperEngine missing on wrapper.node"));
    }
    auto engineVal = callMethod(ctx, engineCls.As<v8::Object>(), "get");
    if (!engineVal || !(*engineVal)->IsObject()) {
        return unexpected(makeError(
                ErrorCategory::Plugin, CommonErrorCode::OperationFailed, "NodeIQQNTWrapperEngine.get failed"));
    }
    const auto engine = (*engineVal).As<v8::Object>();
    {
        std::lock_guard lock(mMutex);
        mEngine.Reset(isolate, engine);
    }

    const auto meta = resolveHeadlessRuntimeMetadata(isolate, ctx, loginService(isolate), snapOpt);
    const auto& [dataDir, qqVer, appId, qua, hostNm, osVer, osRel, cpuName, guidMd5] = meta;
    if (qqVer.empty() || appId.empty() || qua.empty()) {
        return unexpected(
                makeError(ErrorCategory::Plugin,
                          CommonErrorCode::InvalidState,
                          "Missing client metadata (version, app_id, or qua); re-extract backend using CloverTools"));
    }

    std::error_code ec;
    const auto      ntDataRoot = std::filesystem::path{dataDir} / "nt";
    const auto      ntGlobal   = ntDataRoot / "global";
    const auto      ntAccounts = ntDataRoot / "accounts";
    const auto      ntDownload = std::filesystem::path{dataDir} / "downloads";
    std::filesystem::create_directories(ntGlobal, ec);
    std::filesystem::create_directories(ntAccounts, ec);
    std::filesystem::create_directories(ntDownload, ec);

#if defined(CloverNT_SYSTEM_MACOS)
    constexpr std::int32_t kNtPlatformType = 4; // PlatformType.kMACOS = 4
#elif defined(CloverNT_SYSTEM_LINUX)
    constexpr std::int32_t kNtPlatformType = 5; // PlatformType.kLINUX = 5
#else
    constexpr std::int32_t kNtPlatformType = 3; // PlatformType.kWINDOWS = 3
#endif
    const auto desktopCfg = v8::Object::New(isolate);
    setPropStr(ctx, desktopCfg, "base_path_prefix", "");
    setPropInt(ctx, desktopCfg, "platform_type", kNtPlatformType);
    setPropInt(ctx, desktopCfg, "app_type", 4);      // AppType.kDESKTOP = 4
    setPropStr(ctx, desktopCfg, "app_version", qqVer);
    setPropStr(ctx, desktopCfg, "os_version", osVer);
    setPropBool(ctx, desktopCfg, "use_xlog", true);
    setPropStr(ctx, desktopCfg, "qua", qua);
    const auto globalPathCfg = v8::Object::New(isolate);
    setPropStr(ctx, globalPathCfg, "desktopGlobalPath", ntGlobal.string());
    setProp(ctx, desktopCfg, "global_path_config", globalPathCfg);
    const auto thumbCfg = v8::Object::New(isolate);
    setPropInt(ctx, thumbCfg, "maxSide", 324);
    setPropInt(ctx, thumbCfg, "minSide", 48);
    setPropInt(ctx, thumbCfg, "longLimit", 6);
    setPropInt(ctx, thumbCfg, "density", 2);
    setProp(ctx, desktopCfg, "thumb_config", thumbCfg);
    setPropBool(ctx, desktopCfg, "enableEnvConfig", false);

    static constexpr auto kGlobalAdapterSrc =
            "(function(clientVer, guid, hostName, osVer, cpuName) {\n"
            "  const deviceInfo = { guid, buildVer: clientVer, localId: 2052, devName: hostName, devType: "
#if defined(CloverNT_SYSTEM_MACOS)
            "'Darwin', vendorName: '', osVer, vendorOsName: 'darwin', setMute: false, vendorType: 0 };\n"
#elif defined(CloverNT_SYSTEM_LINUX)
            "'Linux', vendorName: '', osVer, vendorOsName: 'linux', setMute: false, vendorType: 0 };\n"
#else
            "'Windows_NT', vendorName: '', osVer, vendorOsName: 'win32', setMute: false, vendorType: 0 };\n"
#endif
            "  const codecInfo = { platformChipInfo: cpuName, osVersion: osVer, deviceName: hostName };\n"
            "  const base = {\n"
            "    onLog() {},\n"
            "    onGetSrvCalTime: () => '0',\n"
            "    onShowErrUITips: () => '0',\n"
            "    async getMarkdownPlainText(reqs, cb) {\n"
            "      const results = Array.isArray(reqs) ? reqs.map((r) => ({ msgId: r?.msgId, content: "
            "Array.isArray(r?.markdownElements) ? r.markdownElements.map((x) => x?.content || '').join('').trim() : '' "
            "})) : [];\n"
            "      cb?.onResult?.(0, '', results);\n"
            "      return { errCode: 0, errMsg: '', results };\n"
            "    },\n"
            "    fixPicImgType: async () => '',\n"
            "    getAppSetting: () => ({ colorUser: false, debugVersion: false, publicVersion: false, grayVersion: "
            "false }),\n"
            "    onInstallFinished() {},\n"
            "    onSendSSORequest() {},\n"
            "    getDeviceInfo: () => ({ ...deviceInfo }),\n"
            "    getActiveIPStackType: () => 0,\n"
            "    getMSFUsedIpProtocolType: () => 0,\n"
            "    generatePicAioThumb: () => false,\n"
            "    generateThumb: () => false,\n"
            "    getRichMediaImgSize: () => ({ width: 0, height: 0 }),\n"
            "    tryErasePrivacyInfo: () => ({ results: new Map() }),\n"
            "    getFlashTransferThumbnailSavePathWithId: () => '',\n"
            "    detectPrivacyInfo: (req) => ({ path: req?.path || '', results: new Map() }),\n"
            "    getFileAssistantSwitch: () => false,\n"
            "    iOSAlbumAssetExists: () => false,\n"
            "    checkiOSAlbumPermission: () => 0,\n"
            "    onDataReport() {},\n"
            "    onDataReportWithAppKey() {},\n"
            "    onParseMarkdown: (req) => ({ result: 0, errMsg: '', parseResult: req?.markdownText || '' }),\n"
            "    onGetMqqOpentelemetryTraceReportPlan: () => ({ isOpen: false, isReport: false }),\n"
            "    onCompressVideo: () => ({ code: 1, errMsg: '' }),\n"
            "    getDeviceCodecFormatInfo: () => ({ ...codecInfo }),\n"
            "    avifTranscodeJpgAndGenAIOThumb: () => ({ transcodeStep: 1, genAioResult: false }),\n"
            "  };\n"
            "  return new Proxy(base, { get(t, p, r) { if (p in t || typeof p === 'symbol') return Reflect.get(t, p, "
            "r); return () => {}; } });\n"
            "})";
    v8::Local<v8::Value>  globalAdapter = createJsListenerProxy(isolate, ctx, v8::Object::New(isolate));
    v8::Local<v8::Script> gaScript;
    if (v8::Script::Compile(ctx, v8Str(isolate, kGlobalAdapterSrc)).ToLocal(&gaScript)) {
        v8::Local<v8::Value> gaFn;
        if (gaScript->Run(ctx).ToLocal(&gaFn) && gaFn->IsFunction()) {
            v8::Local<v8::Value> gaArgs[5] = {
                    v8Str(isolate, qqVer),
                    v8Str(isolate, guidMd5),
                    v8Str(isolate, hostNm),
                    v8Str(isolate, osVer),
                    v8Str(isolate, cpuName),
            };
            (void) gaFn.As<v8::Function>()->Call(ctx, ctx->Global(), 5, gaArgs).ToLocal(&globalAdapter);
        }
    }

    v8::Local<v8::Value> engArgs[2] = {desktopCfg, globalAdapter};
    (void) callMethod(ctx, engine, "initWithDeskTopConfig", engArgs);

    if (auto tpVal = callMethod(ctx, engine, "getThirdPartySigService"); tpVal && (*tpVal)->IsObject()) {
        const auto tpCfg = v8::Object::New(isolate);
        setPropStr(ctx, tpCfg, "commonPath", ntGlobal.string());
        setPropStr(ctx, tpCfg, "openidPath", ntGlobal.string());
        setPropStr(ctx, tpCfg, "bid", appId.empty() ? "537328836" : appId);
        v8::Local<v8::Value> tpArgs[1] = {tpCfg};
        (void) callMethod(ctx, (*tpVal).As<v8::Object>(), "initConfig", tpArgs);
    }

    if (const auto startupCls = getProp(ctx, exports, "NodeIQQNTStartupSessionWrapper"); startupCls->IsObject()) {
        if (auto startupVal = callMethod(ctx, startupCls.As<v8::Object>(), "create");
            startupVal && (*startupVal)->IsObject()) {
            const auto startupObj = startupVal->As<v8::Object>();
            {
                std::lock_guard lock(mMutex);
                mStartupSession.Reset(isolate, startupObj);
            }
            mNtSessionId   = "nt_1";
            mGproSessionId = "gpro_1";
            if (auto idListVal = callMethod(ctx, startupObj, "getSessionIdList"); idListVal && (*idListVal)->IsMap()) {
                const auto           idMap = (*idListVal).As<v8::Map>();
                v8::Local<v8::Value> ntIdVal;
                if (idMap->Get(ctx, v8Str(isolate, "nt")).ToLocal(&ntIdVal) && ntIdVal->IsString()) {
                    if (const auto s = toUtf8(isolate, ntIdVal); !s.empty())
                        mNtSessionId = s;
                }
                v8::Local<v8::Value> gpIdVal;
                if (idMap->Get(ctx, v8Str(isolate, "gpro")).ToLocal(&gpIdVal) && gpIdVal->IsString()) {
                    if (const auto s = toUtf8(isolate, gpIdVal); !s.empty())
                        mGproSessionId = s;
                }
            }
            if (const auto ntSessCls = getProp(ctx, exports, "NodeIQQNTWrapperSession"); ntSessCls->IsObject()) {
                v8::Local<v8::Value> sArgs[1] = {v8Str(isolate, mNtSessionId)};
                if (auto ntSess = callMethod(ctx, ntSessCls.As<v8::Object>(), "getNTWrapperSession", sArgs);
                    ntSess && (*ntSess)->IsObject()) {
                    std::lock_guard lock(mMutex);
                    mSession.Reset(isolate, ntSess->As<v8::Object>());
                }
            }
            if (const auto gpSessCls = getProp(ctx, exports, "NodeIQQGProWrapperSession"); gpSessCls->IsObject()) {
                v8::Local<v8::Value> gArgs[1] = {v8Str(isolate, mGproSessionId)};
                if (auto gpSess = callMethod(ctx, gpSessCls.As<v8::Object>(), "getGProWrapperSession", gArgs);
                    gpSess && (*gpSess)->IsObject()) {
                    std::lock_guard lock(mMutex);
                    mSessionGpro.Reset(isolate, gpSess->As<v8::Object>());
                }
            }
        }
    }

    O3Controller::instance().initialize(isolate, ctx, exports, appId);

    bridgeLogger().info("Wrapper engine initialized (version={}, qua={})", qqVer, qua);

    if (const auto loginSvc = loginService(isolate); !loginSvc.IsEmpty()) {
        const auto loginCfg = v8::Object::New(isolate);
        setPropStr(ctx, loginCfg, "machineId", "");
        setPropStr(ctx, loginCfg, "appid", appId);
        setPropStr(ctx, loginCfg, "platVer", osRel);
        setPropStr(ctx, loginCfg, "commonPath", ntGlobal.string());
        setPropStr(ctx, loginCfg, "clientVer", qqVer);
        setPropStr(ctx, loginCfg, "hostName", hostNm);
        setPropBool(ctx, loginCfg, "externalVersion", false);
        v8::Local<v8::Value> lCfgArgs[1] = {loginCfg};
        (void) callMethod(ctx, loginSvc, "initConfig", lCfgArgs);

        startHeadlessLoginFlow(isolate, ctx, qqVer);
    }

    return {};
}

void NtSessionBridge::stopHeadless() noexcept {
    mSessionBootstrapping.store(false, std::memory_order_release);
    mSessionReady.store(false, std::memory_order_release);
    mReadyPublished.store(false, std::memory_order_release);
    mLoginConnected.store(false, std::memory_order_release);
    NtEventRouter::instance().reset();
    NtStore::instance().setOnline(false);

    auto* const iso = mIsolate.exchange(nullptr, std::memory_order_acq_rel);
    if (iso != nullptr && v8::Isolate::TryGetCurrent() == iso) {
        const v8::HandleScope  hs(iso);
        v8::Local<v8::Context> ctx;
        v8::Local<v8::Object>  startupObj;
        {
            std::lock_guard lock(mMutex);
            if (!mContext.IsEmpty()) {
                ctx = mContext.Get(iso);
            }
            if (!mStartupSession.IsEmpty()) {
                startupObj = mStartupSession.Get(iso);
            }
        }
        if (!ctx.IsEmpty()) {
            const v8::Context::Scope cs(ctx);
            O3Controller::instance().reset(iso, ctx);
            disposeLoginAfterSessionReady(iso, ctx);
            if (!startupObj.IsEmpty()) {
                (void) callMethod(ctx, startupObj, "stop");
            }
        }
        std::lock_guard lock(mMutex);
        mSessionGpro.Reset();
        mSession.Reset();
        mStartupSession.Reset();
        mLoginListener.Reset();
        mLoginService.Reset();
        mEngine.Reset();
        mO3Service.Reset();
        mWrapperExports.Reset();
        mContext.Reset();
        mDispatcher = Alka::Dispatcher{};
    }
}

void NtSessionBridge::installDesktopObserver() {
    Modules::bridge::ModuleResolver::setWrapperObserver(
            [](v8::Isolate* isolate, v8::Local<v8::Context> context, v8::Local<v8::Object> exports) {
                instance().onWrapperExportsAvailable(isolate, context, exports);
            });
}

void NtSessionBridge::onWrapperExportsAvailable(v8::Isolate*           isolate,
                                                v8::Local<v8::Context> context,
                                                v8::Local<v8::Object>  exports) {
    if (isolate == nullptr || context.IsEmpty() || exports.IsEmpty()) {
        return;
    }
    setServiceBackend(&NtEngineServiceBackend::instance());
    {
        std::lock_guard lock(mMutex);
        mIsolate.store(isolate, std::memory_order_release);
        mContext.Reset(isolate, context);
        mWrapperExports.Reset(isolate, exports);
        mDispatcher = Alka::Dispatcher{isolate};
    }

    if (const auto engineCls = getProp(context, exports, "NodeIQQNTWrapperEngine"); engineCls->IsObject()) {
        if (auto eInst = callMethod(context, engineCls.As<v8::Object>(), "get"); eInst && (*eInst)->IsObject()) {
            std::lock_guard lock(mMutex);
            mEngine.Reset(isolate, (*eInst).As<v8::Object>());
        }
    }

    if (const auto o3Cls = getProp(context, exports, "NodeIO3MiscService"); o3Cls->IsObject()) {
        if (auto o3Inst = callMethod(context, o3Cls.As<v8::Object>(), "get"); o3Inst && (*o3Inst)->IsObject()) {
            std::lock_guard lock(mMutex);
            mO3Service.Reset(isolate, (*o3Inst).As<v8::Object>());
        }
    }

    if (const auto loginCls = getProp(context, exports, "NodeIKernelLoginService"); loginCls->IsObject()) {
        if (auto lInst = callMethod(context, loginCls.As<v8::Object>(), "get"); lInst && (*lInst)->IsObject()) {
            std::lock_guard lock(mMutex);
            mLoginService.Reset(isolate, (*lInst).As<v8::Object>());
        }
    }

    if (Host::isHeadless()) {
        return;
    }

    const auto sessClsVal = getProp(context, exports, "NodeIQQNTWrapperSession");
    if (!sessClsVal->IsObject()) {
        return;
    }
    const auto sessCls = sessClsVal.As<v8::Object>();

    static constexpr auto kHookSrc =
            "(function(exportsObj, origCls, onReady, onGproReady) {\n"
            "  const origGet = origCls.getNTWrapperSession;\n"
            "  if (typeof origGet !== 'function') return;\n"
            "  const isReady = (s) => {\n"
            "    try {\n"
            "      if (!s) return false;\n"
            "      if (s.getAccountPath?.(0)) return true;\n"
            "      return Boolean(globalThis.authData?.uid && s.getMsgService?.());\n"
            "    } catch (_) { return false; }\n"
            "  };\n"
            "  const fire = (s, cfg, uid) => {\n"
            "    try { onReady(s, cfg || null, String(uid || '')); } catch (_) {}\n"
            "  };\n"
            "  if (exportsObj.__cloverSessionObserved) return;\n"
            "  Object.defineProperty(exportsObj, '__cloverSessionObserved', { value: true });\n"
            "  const origGproCls = exportsObj.NodeIQQGProWrapperSession;\n"
            "  if (origGproCls && typeof origGproCls.getGProWrapperSession === 'function') {\n"
            "    const origGetGpro = origGproCls.getGProWrapperSession;\n"
            "    const wrapGpro = (gpSess, gpSid) => {\n"
            "      if (!gpSess || typeof gpSess !== 'object') return gpSess;\n"
            "      try { onGproReady(gpSess, String(gpSid || ''), ''); } catch (_) {}\n"
            "      if (typeof gpSess.init === 'function' && !gpSess.__cloverWrappedInit && Object.isExtensible(gpSess)) {\n"
            "        const origGpInit = gpSess.init;\n"
            "        Object.defineProperty(gpSess, '__cloverWrappedInit', { value: true });\n"
            "        Object.defineProperty(gpSess, 'init', {\n"
            "          configurable: true,\n"
            "          writable: true,\n"
            "          value: function(...gpInitArgs) {\n"
            "            const args = gpInitArgs.slice();\n"
            "            const listener = args[2];\n"
            "            if (listener && (typeof listener === 'object' || typeof listener === 'function')) {\n"
            "              args[2] = new Proxy({}, {\n"
            "                get(_t, prop) {\n"
            "                  const fn = Reflect.get(listener, prop, listener);\n"
            "                  if (prop !== 'onGetSelfTinyId') {\n"
            "                    return typeof fn === 'function' ? fn.bind(listener) : fn;\n"
            "                  }\n"
            "                  return (...cbArgs) => {\n"
            "                    const res = typeof fn === 'function' ? fn.apply(listener, cbArgs) : undefined;\n"
            "                    try { onGproReady(gpSess, String(gpSid || ''), String(cbArgs[0] ?? '')); } catch (_) {}\n"
            "                    return res;\n"
            "                  };\n"
            "                }\n"
            "              });\n"
            "            }\n"
            "            return origGpInit.apply(this, args);\n"
            "          }\n"
            "        });\n"
            "      }\n"
            "      return gpSess;\n"
            "    };\n"
            "    const hookedGetGpro = (...args) => wrapGpro(origGetGpro.apply(origGproCls, args), args[0]);\n"
            "    const gproClsProxy = new Proxy(function() {}, {\n"
            "      get(_t, prop) {\n"
            "        if (prop === 'getGProWrapperSession') return hookedGetGpro;\n"
            "        const val = Reflect.get(origGproCls, prop, origGproCls);\n"
            "        return typeof val === 'function' ? val.bind(origGproCls) : val;\n"
            "      }\n"
            "    });\n"
            "    Object.defineProperty(exportsObj, 'NodeIQQGProWrapperSession', {\n"
            "      value: gproClsProxy, writable: true, enumerable: true, configurable: true\n"
            "    });\n"
            "  }\n"
            "  const wrapSess = (sess, sid) => {\n"
            "    if (!sess || typeof sess !== 'object' || String(sid || '').startsWith('gpro')) return sess;\n"
            "    if (isReady(sess)) { fire(sess, null, ''); return sess; }\n"
            "    if (typeof sess.init === 'function' && !sess.__cloverWrappedInit && Object.isExtensible(sess)) {\n"
            "      const origInit = sess.init;\n"
            "      Object.defineProperty(sess, '__cloverWrappedInit', { value: true });\n"
            "      Object.defineProperty(sess, 'init', {\n"
            "        configurable: true,\n"
            "        writable: true,\n"
            "        value: function(...initArgs) {\n"
            "          const cfg = initArgs[0];\n"
            "          const args = initArgs.slice();\n"
            "          const listener = args[3];\n"
            "          const hasListener = Boolean(listener && (typeof listener === 'object' || typeof listener === "
            "'function'));\n"
            "          if (hasListener) {\n"
            "            args[3] = new Proxy({}, {\n"
            "              get(_t, prop) {\n"
            "                const fn = Reflect.get(listener, prop, listener);\n"
            "                if (prop !== 'onSessionInitComplete') {\n"
            "                  return typeof fn === 'function' ? fn.bind(listener) : fn;\n"
            "                }\n"
            "                return (...cbArgs) => {\n"
            "                  const res = typeof fn === 'function' ? fn.apply(listener, cbArgs) : undefined;\n"
            "                  const a0 = cbArgs[0];\n"
            "                  const code = (a0 && typeof a0 === 'object') ? Number(a0.result ?? 0) : Number(a0 ?? "
            "0);\n"
            "                  const uid = (a0 && typeof a0 === 'object') ? String(a0.uid ?? '') : String(cbArgs[2] ?? "
            "'');\n"
            "                  if (code === 0) fire(sess, cfg, uid);\n"
            "                  return res;\n"
            "                };\n"
            "              }\n"
            "            });\n"
            "          }\n"
            "          const r = origInit.apply(this, args);\n"
            "          if (!hasListener && isReady(sess)) fire(sess, cfg, '');\n"
            "          return r;\n"
            "        }\n"
            "      });\n"
            "    }\n"
            "    return sess;\n"
            "  };\n"
            "  const hookedGet = (...args) => wrapSess(origGet.apply(origCls, args), args[0]);\n"
            "  const clsProxy = new Proxy(function() {}, {\n"
            "    get(_t, prop) {\n"
            "      if (prop === 'getNTWrapperSession') return hookedGet;\n"
            "      const val = Reflect.get(origCls, prop, origCls);\n"
            "      return typeof val === 'function' ? val.bind(origCls) : val;\n"
            "    }\n"
            "  });\n"
            "  Object.defineProperty(exportsObj, 'NodeIQQNTWrapperSession', {\n"
            "    value: clsProxy, writable: true, enumerable: true, configurable: true\n"
            "  });\n"
            "})";
    v8::Local<v8::Script> script;
    if (!v8::Script::Compile(context, v8Str(isolate, kHookSrc)).ToLocal(&script)) {
        return;
    }
    v8::Local<v8::Value> hookFn;
    if (!script->Run(context).ToLocal(&hookFn) || !hookFn->IsFunction()) {
        return;
    }
    v8::Local<v8::Function> cb;
    if (!v8::Function::New(
                 context,
                 +[](const v8::FunctionCallbackInfo<v8::Value>& info) {
                     auto* const iso = info.GetIsolate();
                     const auto  ctx = iso->GetCurrentContext();
                     if (info.Length() < 1 || !info[0]->IsObject()) {
                         return;
                     }
                     const auto curSelf = NtStore::instance().getSelfAccount();
                     auto       uin     = curSelf.uin;
                     auto       uid     = curSelf.uid;
                     if (info.Length() >= 2 && info[1]->IsObject()) {
                         const auto cfg = info[1].As<v8::Object>();
                         if (const auto cfgUin = toInt64(ctx, getProp(ctx, cfg, "selfUin")); cfgUin > 0) {
                             uin = cfgUin;
                         }
                         if (const auto cfgUid = toUtf8(iso, getProp(ctx, cfg, "selfUid")); !cfgUid.empty()) {
                             uid = cfgUid;
                         }
                     }
                     if (info.Length() >= 3 && info[2]->IsString()) {
                         if (const auto cbUid = toUtf8(iso, info[2]); !cbUid.empty()) {
                             uid = cbUid;
                         }
                     }
                     if (uin > 0 || !uid.empty()) {
                         NtStore::instance().setSelfAccount(uin, uid, curSelf.nickname, true);
                     }
                     if (!NtSessionBridge::instance().isSessionReady()) {
                         NtSessionBridge::instance().onSessionInitialized(iso, ctx, info[0].As<v8::Object>());
                     }
                 })
                 .ToLocal(&cb)) {
        return;
    }
    v8::Local<v8::Function> gpCb;
    if (!v8::Function::New(
                 context,
                 +[](const v8::FunctionCallbackInfo<v8::Value>& info) {
                     auto* const iso = info.GetIsolate();
                     if (info.Length() >= 1 && info[0]->IsObject()) {
                         auto&           self = NtSessionBridge::instance();
                         std::lock_guard lock(self.mMutex);
                         self.mSessionGpro.Reset(iso, info[0].As<v8::Object>());
                         if (info.Length() >= 2 && info[1]->IsString()) {
                             if (auto sid = toUtf8(iso, info[1]); !sid.empty()) {
                                 self.mGproSessionId = std::move(sid);
                             }
                         }
                     }
                     if (info.Length() >= 3 && info[2]->IsString()) {
                         if (auto tinyId = toUtf8(iso, info[2]); !tinyId.empty() && tinyId != "0") {
                             NtStore::instance().setGuildSelfTinyId(std::move(tinyId));
                         }
                     }
                 })
                 .ToLocal(&gpCb)) {
        return;
    }
    v8::Local<v8::Value> hookArgs[4] = {
            exports,
            sessCls,
            cb,
            gpCb,
    };
    (void) hookFn.As<v8::Function>()->Call(context, context->Global(), 4, hookArgs);
}

void NtSessionBridge::onSessionInitialized(v8::Isolate*           isolate,
                                           v8::Local<v8::Context> context,
                                           v8::Local<v8::Object>  sessionObj) {
    {
        std::lock_guard lock(mMutex);
        mSession.Reset(isolate, sessionObj);
    }
    if (!Host::isHeadless()) {
        static std::atomic sTpSigInited{false};
        if (!sTpSigInited.exchange(true, std::memory_order_acq_rel)) {
            if (const auto eng = engine(isolate); !eng.IsEmpty()) {
                if (auto tpVal = callMethod(context, eng, "getThirdPartySigService"); tpVal && (*tpVal)->IsObject()) {
                    std::string          tpPath;
                    v8::Local<v8::Value> pArgs[1] = {v8::Integer::New(isolate, 0)};
                    if (auto ap = callMethod(context, sessionObj, "getAccountPath", pArgs); ap && (*ap)->IsString()) {
                        tpPath = toUtf8(isolate, *ap);
                    }
                    if (tpPath.empty()) {
                        std::error_code ec;
                        const auto fallbackDir = std::filesystem::path{Host::environment().dataDir} / "nt" / "global";
                        std::filesystem::create_directories(fallbackDir, ec);
                        tpPath = fallbackDir.string();
                    }
                    std::string defaultBid = "537328836";
                    if (const auto envAppId = Host::environment().appId; !envAppId.empty()) {
                        std::int32_t parsed  = 0;
                        const auto [ptr, ec] =
                                std::from_chars(envAppId.data(), envAppId.data() + envAppId.size(), parsed);
                        if (ec == std::errc{} && ptr == envAppId.data() + envAppId.size() && parsed > 0) {
                            defaultBid = envAppId;
                        }
                    }
                    const auto tpCfg = v8::Object::New(isolate);
                    setPropStr(context, tpCfg, "commonPath", tpPath);
                    setPropStr(context, tpCfg, "openidPath", tpPath);
                    setPropStr(context, tpCfg, "bid", defaultBid);
                    v8::Local<v8::Value> tpArgs[1] = {tpCfg};
                    (void) callMethod(context, (*tpVal).As<v8::Object>(), "initConfig", tpArgs);
                }
            }
        }
    }
    mSessionReady.store(true, std::memory_order_release);
    NtEventRouter::instance().attachToSession(isolate, context, sessionObj);

    {
        const auto   curSelf = NtStore::instance().getSelfAccount();
        std::int64_t uin     = curSelf.uin;
        std::string  uid     = curSelf.uid;
        std::string  nick    = curSelf.nickname;

        if (const auto authVal = getProp(context, context->Global(), "authData");
            !authVal.IsEmpty() && authVal->IsObject() && !authVal->IsNull()) {
            const auto authObj = authVal.As<v8::Object>();
            if (uin <= 0) {
                uin = toInt64(context, getProp(context, authObj, "uin"));
            }
            if (uid.empty()) {
                uid = toUtf8(isolate, getProp(context, authObj, "uid"));
            }
            if (nick.empty()) {
                nick = toUtf8(isolate, getProp(context, authObj, "nickName"));
                if (nick.empty()) {
                    nick = toUtf8(isolate, getProp(context, authObj, "nickname"));
                }
            }
        }

        if (uid.empty() && uin > 0) {
            uid = resolveUidFromKernelSync(isolate, context, uin);
        }
        if (!uid.empty() && (uin <= 0 || nick.empty())) {
            if (const auto base = queryCachedBaseProfileSync(isolate, context, uid)) {
                if (uin <= 0) {
                    uin = base->uin;
                }
                if (nick.empty()) {
                    nick = base->nickname;
                }
            }
            if (uin <= 0) {
                uin = resolveUinFromKernelSync(isolate, context, uid);
            }
        }

        if (uin > 0 || !uid.empty() || !nick.empty()) {
            NtStore::instance().setSelfAccount(uin, uid, nick, true);
        } else {
            NtStore::instance().setOnline(true);
        }
    }

    {
        bool        needGproLookup = false;
        std::string gproSid;
        {
            std::lock_guard lock(mMutex);
            needGproLookup = mSessionGpro.IsEmpty() && !mGproSessionId.empty();
            gproSid        = mGproSessionId;
        }
        if (needGproLookup) {
            if (const auto exp = wrapperExports(isolate); !exp.IsEmpty()) {
                if (const auto gpSessCls = getProp(context, exp, "NodeIQQGProWrapperSession"); gpSessCls->IsObject()) {
                    v8::Local<v8::Value> gArgs[1] = {v8Str(isolate, gproSid)};
                    if (auto gpSess = callMethod(context, gpSessCls.As<v8::Object>(), "getGProWrapperSession", gArgs);
                        gpSess && (*gpSess)->IsObject()) {
                        std::lock_guard lock(mMutex);
                        mSessionGpro.Reset(isolate, gpSess->As<v8::Object>());
                    }
                }
            }
        }
    }

    if (!mReadyPublished.exchange(true, std::memory_order_acq_rel)) {
        Host::setPhase("ready");
        const auto self = NtStore::instance().getSelfAccount();
        const auto env  = Host::environment();
        bridgeLogger().info("Session initialized (uin={}, mode={}, version={})", self.uin, env.mode, env.qqVersion);
        // respect
        LoggerRegistry::getInstance().getOrCreate("CloverCore")->info("アトリは、高性能ですから!");
        (void) NtEventRouterAccess::publish<CloverNT::Event::Events::Ready>(::CloverNT::Event::ReadyEvent{
                .uin         = self.uin,
                .uid         = self.uid,
                .nickname    = self.nickname,
                .runtimeMode = env.mode,
                .qqVersion   = env.qqVersion,
        });
    }
}

bool NtSessionBridge::isOnJsThread() const noexcept {
    const auto* iso = mIsolate.load(std::memory_order_acquire);
    return iso != nullptr && v8::Isolate::TryGetCurrent() == iso;
}

auto NtSessionBridge::wrapperExports(v8::Isolate* isolate) const -> v8::Local<v8::Object> {
    std::lock_guard lock(mMutex);
    return mWrapperExports.IsEmpty() ? v8::Local<v8::Object>{} : mWrapperExports.Get(isolate);
}

auto NtSessionBridge::wrapperUtil(v8::Isolate* isolate, const v8::Local<v8::Context> ctx) const
        -> v8::Local<v8::Object> {
    const auto exp = wrapperExports(isolate);
    if (exp.IsEmpty()) {
        return {};
    }
    const auto utilVal = getProp(ctx, exp, "NodeQQNTWrapperUtil");
    return utilVal->IsObject() ? utilVal.As<v8::Object>() : v8::Local<v8::Object>{};
}

auto NtSessionBridge::engine(v8::Isolate* isolate) const -> v8::Local<v8::Object> {
    {
        std::lock_guard lock(mMutex);
        if (!mEngine.IsEmpty()) {
            return mEngine.Get(isolate);
        }
    }
    if (isolate != nullptr && v8::Isolate::TryGetCurrent() == isolate) {
        const auto ctx = isolate->GetCurrentContext();
        if (const auto exp = wrapperExports(isolate); !ctx.IsEmpty() && !exp.IsEmpty()) {
            if (const auto engCls = getProp(ctx, exp, "NodeIQQNTWrapperEngine"); engCls->IsObject()) {
                if (const auto engVal = callMethod(ctx, engCls.As<v8::Object>(), "get"); engVal && (*engVal)->IsObject()) {
                    return engVal->As<v8::Object>();
                }
            }
        }
    }
    return {};
}

auto NtSessionBridge::loginService(v8::Isolate* isolate) const -> v8::Local<v8::Object> {
    {
        std::lock_guard lock(mMutex);
        if (!mLoginService.IsEmpty()) {
            return mLoginService.Get(isolate);
        }
    }
    if (isolate != nullptr && v8::Isolate::TryGetCurrent() == isolate) {
        const auto ctx = isolate->GetCurrentContext();
        const auto exp = wrapperExports(isolate);
        if (!ctx.IsEmpty() && !exp.IsEmpty()) {
            if (const auto loginCls = getProp(ctx, exp, "NodeIKernelLoginService"); loginCls->IsObject()) {
                if (auto lInst = callMethod(ctx, loginCls.As<v8::Object>(), "get"); lInst && (*lInst)->IsObject()) {
                    return (*lInst).As<v8::Object>();
                }
            }
        }
    }
    return {};
}

auto NtSessionBridge::session(v8::Isolate* isolate) const -> v8::Local<v8::Object> {
    std::lock_guard lock(mMutex);
    return mSession.IsEmpty() ? v8::Local<v8::Object>{} : mSession.Get(isolate);
}

auto NtSessionBridge::gproSession(v8::Isolate* isolate) const -> v8::Local<v8::Object> {
    std::string gproSid;
    {
        std::lock_guard lock(mMutex);
        if (!mSessionGpro.IsEmpty()) {
            return mSessionGpro.Get(isolate);
        }
        gproSid = mGproSessionId;
    }
    if (!gproSid.empty() && isolate != nullptr && v8::Isolate::TryGetCurrent() == isolate) {
        const auto ctx = isolate->GetCurrentContext();
        const auto exp = wrapperExports(isolate);
        if (!ctx.IsEmpty() && !exp.IsEmpty()) {
            if (const auto gpSessCls = getProp(ctx, exp, "NodeIQQGProWrapperSession"); gpSessCls->IsObject()) {
                v8::Local<v8::Value> gArgs[1] = {v8Str(isolate, gproSid)};
                if (auto gpSess = callMethod(ctx, gpSessCls.As<v8::Object>(), "getGProWrapperSession", gArgs);
                    gpSess && (*gpSess)->IsObject()) {
                    return (*gpSess).As<v8::Object>();
                }
            }
        }
    }
    return {};
}

auto NtSessionBridge::o3Service(v8::Isolate* isolate) const -> v8::Local<v8::Object> {
    std::lock_guard lock(mMutex);
    return mO3Service.IsEmpty() ? v8::Local<v8::Object>{} : mO3Service.Get(isolate);
}

auto NtSessionBridge::getService(v8::Isolate*                 isolate,
                                 const v8::Local<v8::Context> ctx,
                                 const std::string_view       getterName) const -> v8::Local<v8::Object> {
    const auto sess = session(isolate);
    if (sess.IsEmpty()) {
        return {};
    }
    if (auto svc = callMethod(ctx, sess, getterName); svc && !svc->IsEmpty() && (*svc)->IsObject()) {
        return (*svc).As<v8::Object>();
    }
    return {};
}

auto NtSessionBridge::getEngineService(v8::Isolate*                 isolate,
                                       const v8::Local<v8::Context> ctx,
                                       const std::string_view       getterName) const -> v8::Local<v8::Object> {
    const auto eng = engine(isolate);
    if (eng.IsEmpty()) {
        return {};
    }
    if (auto svc = callMethod(ctx, eng, getterName); svc && !svc->IsEmpty() && (*svc)->IsObject()) {
        return (*svc).As<v8::Object>();
    }
    return {};
}

auto NtSessionBridge::getGProService(v8::Isolate*                 isolate,
                                     const v8::Local<v8::Context> ctx,
                                     const std::string_view       getterName) const -> v8::Local<v8::Object> {
    if (const auto onNt = getService(isolate, ctx, getterName); !onNt.IsEmpty()) {
        return onNt;
    }
    const auto gp = gproSession(isolate);
    if (gp.IsEmpty()) {
        return {};
    }
    if (const auto svc = callMethod(ctx, gp, getterName); svc && !svc->IsEmpty() && (*svc)->IsObject()) {
        return svc->As<v8::Object>();
    }
    return {};
}

void NtSessionBridge::reportO3Action(v8::Isolate*                 isolate,
                                     const v8::Local<v8::Context> ctx,
                                     const std::string_view       action,
                                     const std::string_view       param) {
    if (action == "login") {
        O3Controller::instance().reportLoginMounted(isolate, ctx);
    } else if (action == "beforeSendMessage") {
        O3Controller::instance().beforeSendMessage(isolate, ctx, 0, param);
    } else if (action == "afterSendMessage") {
        O3Controller::instance().afterSendMessage(isolate, ctx, 0, param);
    }
}

auto NtSessionBridge::executeOnJsThread(std::function<void(v8::Isolate*, v8::Local<v8::Context>)> task) -> bool {
    auto* const iso = mIsolate.load(std::memory_order_acquire);
    if (iso == nullptr) {
        return false;
    }
    if (v8::Isolate::TryGetCurrent() == iso) {
        const v8::HandleScope  hs(iso);
        v8::Local<v8::Context> ctx;
        {
            std::lock_guard lock(mMutex);
            if (!mContext.IsEmpty()) {
                ctx = mContext.Get(iso);
            }
        }
        if (ctx.IsEmpty()) {
            ctx = iso->GetCurrentContext();
        }
        if (ctx.IsEmpty()) {
            return false;
        }
        const v8::Context::Scope cs(ctx);
        task(iso, ctx);
        return true;
    }

    Alka::Dispatcher disp;
    {
        std::lock_guard lock(mMutex);
        disp = mDispatcher;
    }
    return disp.post([this, task = std::move(task)]() mutable {
        auto* const liveIso = mIsolate.load(std::memory_order_acquire);
        if (liveIso == nullptr) {
            return;
        }
        const v8::Isolate::Scope is(liveIso);
        const v8::HandleScope    hs(liveIso);
        v8::Local<v8::Context>   ctx;
        {
            std::lock_guard lock(mMutex);
            if (!mContext.IsEmpty()) {
                ctx = mContext.Get(liveIso);
            }
        }
        if (ctx.IsEmpty()) {
            return;
        }
        const v8::Context::Scope cs(ctx);
        task(liveIso, ctx);
    });
}

void NtSessionBridge::startHeadlessLoginFlow(v8::Isolate*                 isolate,
                                             const v8::Local<v8::Context> ctx,
                                             const std::string&           qqVer) {
    const auto loginSvc = loginService(isolate);
    if (loginSvc.IsEmpty()) {
        return;
    }
    mLoginConnected.store(false, std::memory_order_release);
    const auto snapOpt  = readHeadlessSnapshot();
    const auto handlers = v8::Object::New(isolate);

    v8::Local<v8::Function> qrFn;
    if (v8::Function::New(
                ctx,
                +[](const v8::FunctionCallbackInfo<v8::Value>& info) {
                    auto* const iso = info.GetIsolate();
                    const auto  c   = iso->GetCurrentContext();
                    if (info.Length() < 1 || !info[0]->IsObject())
                        return;
                    auto obj = info[0].As<v8::Object>();
                    if (const auto inner = getProp(c, obj, "qrcodeInfo"); !inner.IsEmpty() && inner->IsObject()) {
                        obj = inner.As<v8::Object>();
                    }
                    const auto  pngB64   = toUtf8(iso, getProp(c, obj, "pngBase64QrcodeData"));
                    const auto  qrUrl    = toUtf8(iso, getProp(c, obj, "qrcodeUrl"));
                    const auto  expire   = toInt32(c, getProp(c, obj, "expireTime"), 120);
                    std::string b64Clean = pngB64;
                    if (const auto comma = b64Clean.find(','); comma != std::string::npos) {
                        b64Clean = b64Clean.substr(comma + 1);
                    }
                    const auto  pngPath = (Host::dataDirectory() / "nt" / "qrcode.png").string();
                    std::string terminalQr;
                    if (const auto pngBytes = base64Decode(b64Clean)) {
                        std::error_code ec;
                        std::filesystem::create_directories(Host::dataDirectory() / "nt", ec);
                        if (std::ofstream ofs(pngPath, std::ios::binary | std::ios::trunc); ofs && !pngBytes->empty()) {
                            ofs.write(reinterpret_cast<const char*>(pngBytes->data()),
                                      static_cast<std::streamsize>(pngBytes->size()));
                        }
                        if (const auto ascii = renderPngQrToTerminal(*pngBytes)) {
                            terminalQr = *ascii;
                            bridgeLogger().info(
                                    "QR code ready (path=\"{}\", expireSeconds={})\n{}", pngPath, expire, terminalQr);
                        }
                    }
                    Nt::QrCodeInfo qrInfo{
                            .pngBase64     = b64Clean,
                            .qrcodeUrl     = qrUrl,
                            .expireSeconds = expire,
                            .pngPath       = pngPath,
                            .terminalText  = std::move(terminalQr),
                    };
                    NtStore::instance().setLastQrCode(qrInfo);
                    NtEventRouter::instance().fulfillQrCode(qrInfo);
                    Host::setPhase("waiting-qrcode");
                    (void) NtEventRouterAccess::publish<::CloverNT::Event::Events::LoginQrCode>(
                            CloverNT::Event::LoginQrCodeEvent{
                                    .pngBase64     = b64Clean,
                                    .qrcodeUrl     = qrUrl,
                                    .expireSeconds = expire,
                                    .pngPath       = pngPath,
                            });
                })
                .ToLocal(&qrFn)) {
        setProp(ctx, handlers, "onQRCodeGetPicture", qrFn);
    }

    v8::Local<v8::Function> scanFn;
    if (v8::Function::New(
                ctx,
                +[](const v8::FunctionCallbackInfo<v8::Value>& info) {
                    auto* const iso = info.GetIsolate();
                    const auto  c   = iso->GetCurrentContext();
                    std::string avatar;
                    if (info.Length() >= 2 && info[1]->IsString()) {
                        avatar = toUtf8(iso, info[1]);
                    } else if (info.Length() >= 1 && info[0]->IsObject()) {
                        avatar = toUtf8(iso, getProp(c, info[0].As<v8::Object>(), "avatarUrl"));
                    }
                    if (const auto ls = NtSessionBridge::instance().loginService(iso); !ls.IsEmpty()) {
                        v8::Local<v8::Value> tArg[1] = {v8::Boolean::New(iso, true)};
                        (void) callMethod(c, ls, "setAutoLogin", tArg);
                        (void) callMethod(c, ls, "setRemerberPwd", tArg);
                    }
                    bridgeLogger().info("QR code scanned; awaiting mobile confirmation.");
                    (void) NtEventRouterAccess::publish<::CloverNT::Event::Events::LoginQrCodeScanned>(
                            CloverNT::Event::LoginQrCodeScannedEvent{.uin = 0, .avatarUrl = std::move(avatar)});
                })
                .ToLocal(&scanFn)) {
        setProp(ctx, handlers, "onQRCodeSessionUserScaned", scanFn);
    }

    v8::Local<v8::Function> connectedFn;
    if (v8::Function::New(
                ctx,
                +[](const v8::FunctionCallbackInfo<v8::Value>&) {
                    NtSessionBridge::instance().mLoginConnected.store(true, std::memory_order_release);
                    (void) NtEventRouterAccess::publish<::CloverNT::Event::Events::LoginConnected>(
                            CloverNT::Event::LoginConnectedEvent{.timestamp = nowUnixSeconds()});
                })
                .ToLocal(&connectedFn)) {
        setProp(ctx, handlers, "onLoginConnected", connectedFn);
    }

    v8::Local<v8::Function> loggedInFn;
    if (v8::Function::New(
                ctx,
                +[](const v8::FunctionCallbackInfo<v8::Value>& info) {
                    auto* const  iso = info.GetIsolate();
                    const auto   c   = iso->GetCurrentContext();
                    std::int64_t uin = 0;
                    std::string  uid;
                    std::string  nick;
                    if (info.Length() >= 1 && info[0]->IsString()) {
                        try {
                            uin = std::stoll(toUtf8(iso, info[0]));
                        } catch (...) {}
                    }
                    if (info.Length() >= 2 && info[1]->IsObject()) {
                        const auto uInfo = info[1].As<v8::Object>();
                        uid              = toUtf8(iso, getProp(c, uInfo, "uid"));
                        nick             = toUtf8(iso, getProp(c, uInfo, "nickName"));
                        if (uin == 0) {
                            uin = toInt64(c, getProp(c, uInfo, "uin"));
                        }
                    } else if (info.Length() >= 1 && info[0]->IsObject()) {
                        auto uInfo = info[0].As<v8::Object>();
                        if (const auto resInner = getProp(c, uInfo, "result");
                            !resInner.IsEmpty() && resInner->IsObject()) {
                            uInfo = resInner.As<v8::Object>();
                        }
                        uin  = toInt64(c, getProp(c, uInfo, "uin"));
                        uid  = toUtf8(iso, getProp(c, uInfo, "uid"));
                        nick = toUtf8(iso, getProp(c, uInfo, "nickName"));
                    }
                    if (uin > 0 && !uid.empty()) {
                        instance().bootstrapHeadlessSession(iso, c, uin, uid, nick);
                    }
                })
                .ToLocal(&loggedInFn)) {
        setProp(ctx, handlers, "onUserLoggedIn", loggedInFn);
        setProp(ctx, handlers, "onQRCodeLoginSucceed", loggedInFn);
    }

    const auto listenerProxy = createJsListenerProxy(isolate, ctx, handlers);
    {
        std::lock_guard lock(mMutex);
        mLoginListener.Reset(isolate, listenerProxy);
    }
    v8::Local<v8::Value> addArgs[1] = {listenerProxy};
    (void) callMethod(ctx, loginSvc, "addKernelLoginListener", addArgs);

    {
        const auto loginGroups = v8::Array::New(isolate, 3);
        (void) loginGroups->Set(ctx, 0, v8Str(isolate, "105490"));
        (void) loginGroups->Set(ctx, 1, v8Str(isolate, "102829"));
        (void) loginGroups->Set(ctx, 2, v8Str(isolate, "103190"));
        v8::Local<v8::Value> ugArgs[1] = {loginGroups};
        (void) callMethod(ctx, loginSvc, "registerUnitedConfigPushGroupList", ugArgs);
        v8::Local<v8::Value> ucArgs[1] = {v8Str(isolate, qqVer)};
        (void) callMethod(ctx, loginSvc, "loadNoLoginUnitedConfig", ucArgs);
    }

    (void) callMethod(ctx, loginSvc, "connect");
    O3Controller::instance().reportLoginMounted(isolate, ctx);

    if (snapOpt && snapOpt->exitOnWaiting != 0) {
        Host::setPhase("login-ready");
        bridgeLogger().info("Login service initialized (mode=exit_on_waiting, status=0)");
        Logger::flushAll();
        v8::Local<v8::Script> exitScript;
        if (v8::Script::Compile(ctx, v8Str(isolate, "process.exitCode = 0; setImmediate(() => process.exit(0));"))
                    .ToLocal(&exitScript)) {
            (void) exitScript->Run(ctx);
        }
        return;
    }

    const std::string targetUin = (snapOpt && snapOpt->uin && snapOpt->uin[0] != '\0') ? snapOpt->uin : "";
    const std::string rawPwd = (snapOpt && snapOpt->password && snapOpt->password[0] != '\0') ? snapOpt->password : "";
    std::string       pwdMd5;
    if (!rawPwd.empty()) {
        const std::string& trimmed = rawPwd;
        if (trimmed.size() >= 4 && (trimmed.starts_with("md5:") || trimmed.starts_with("MD5:"))) {
            pwdMd5 = trimmed.substr(4);
        } else {
            pwdMd5 = md5StringHex(trimmed);
        }
    }
    const bool          allowQuick = !snapOpt || snapOpt->quickLogin != 0;
    const bool          autoLogin  = !snapOpt || snapOpt->autoLogin != 0;
    const bool          qrFallback = !snapOpt || snapOpt->qrcodeFallback != 0;
    const bool          wantQr     = !snapOpt || snapOpt->fetchQrCode != 0;
    const std::uint32_t delayMs    = (snapOpt ? snapOpt->loginDelay : 0u) * 1000u;

    static constexpr auto kDriveLoginSrc =
            "(async function(loginSvc, clientVer, targetUin, pwdMd5, allowQuick, autoLogin, qrFallback, wantQr, "
            "delayMs, isConnectedFn, onSeed, onAuth, onQuickO3, onPwdO3) {\n"
            "  const deadline = Date.now() + 5000;\n"
            "  while (!isConnectedFn() && Date.now() < deadline) {\n"
            "    await new Promise((r) => setTimeout(r, 80));\n"
            "  }\n"
            "  try {\n"
            "    if (typeof loginSvc.getLoginMiscData === 'function' && typeof loginSvc.setLoginMiscData === "
            "'function') {\n"
            "      const prev = await loginSvc.getLoginMiscData('appVersion');\n"
            "      if (prev?.value !== clientVer) await loginSvc.setLoginMiscData('appVersion', clientVer);\n"
            "    }\n"
            "  } catch (_) {}\n"
            "  if (delayMs > 0) await new Promise((r) => setTimeout(r, delayMs));\n"
            "  const prepPersist = async (u) => {\n"
            "    try {\n"
            "      loginSvc.setAutoLogin?.(Boolean(autoLogin));\n"
            "      loginSvc.setRemerberPwd?.(true);\n"
            "      if (u) await loginSvc.setLoginMiscData?.(`clearPwdOnLogout-Disable-${u}`, '0')?.catch?.(() => "
            "null);\n"
            "    } catch (_) {}\n"
            "  };\n"
            "  if (allowQuick && typeof loginSvc.getLoginList === 'function') {\n"
            "    try {\n"
            "      const res = await loginSvc.getLoginList();\n"
            "      const list = Array.isArray(res?.LocalLoginInfoList) ? res.LocalLoginInfoList : [];\n"
            "      const cand = targetUin ? list.find((x) => String(x?.uin) === targetUin && (x?.isQuickLogin || "
            "x?.isAutoLogin)) : (list.find((x) => x?.isQuickLogin && x?.isAutoLogin) || list.find((x) => "
            "x?.isQuickLogin));\n"
            "      const quickUin = String(cand?.uin || '').trim();\n"
            "      if (quickUin && typeof loginSvc.quickLoginWithUin === 'function') {\n"
            "        const candUid = String(cand?.uid || '').trim();\n"
            "        const candNick = String(cand?.nickName || '').trim();\n"
            "        if (candUid || candNick) onSeed(quickUin, candUid, candNick);\n"
            "        await prepPersist(quickUin);\n"
            "        onQuickO3();\n"
            "        const ql = await loginSvc.quickLoginWithUin(quickUin);\n"
            "        const errCode = Number(ql?.loginErrorInfo?.errCode ?? ql?.result ?? -1);\n"
            "        if (errCode === 0) {\n"
            "          const uid = String(ql?.loginErrorInfo?.uid || candUid || '').trim();\n"
            "          if (uid) onAuth(quickUin, uid, candNick);\n"
            "          return;\n"
            "        }\n"
            "      }\n"
            "    } catch (_) {}\n"
            "  }\n"
            "  if (targetUin && pwdMd5 && typeof loginSvc.passwordLogin === 'function') {\n"
            "    try {\n"
            "      await prepPersist(targetUin);\n"
            "      onPwdO3();\n"
            "      const pl = await loginSvc.passwordLogin({\n"
            "        uin: targetUin,\n"
            "        passwordMd5: pwdMd5,\n"
            "        step: 0,\n"
            "        proofWaterSig: new Uint8Array(0),\n"
            "        proofWaterRand: new Uint8Array(0),\n"
            "        proofWaterSid: new Uint8Array(0),\n"
            "        newDeviceLoginSig: new Uint8Array(0),\n"
            "        unusualDeviceCheckSig: new Uint8Array(0),\n"
            "        registerSucceedSig: '',\n"
            "      });\n"
            "      if (String(pl?.result ?? '-1') === '0') return;\n"
            "      if (!qrFallback) return;\n"
            "    } catch (_) { if (!qrFallback) return; }\n"
            "  }\n"
            "  if (wantQr && typeof loginSvc.getQRCodePicture === 'function') {\n"
            "    await loginSvc.getQRCodePicture();\n"
            "  }\n"
            "})";
    v8::Local<v8::Script> driveScript;
    if (v8::Script::Compile(ctx, v8Str(isolate, kDriveLoginSrc)).ToLocal(&driveScript)) {
        v8::Local<v8::Value>    driveFn;
        v8::Local<v8::Function> isConnCb;
        v8::Local<v8::Function> seedCb;
        v8::Local<v8::Function> authCb;
        v8::Local<v8::Function> quickO3Cb;
        v8::Local<v8::Function> pwdO3Cb;
        if (driveScript->Run(ctx).ToLocal(&driveFn) && driveFn->IsFunction() &&
            v8::Function::New(
                    ctx,
                    +[](const v8::FunctionCallbackInfo<v8::Value>& info) {
                        info.GetReturnValue().Set(instance().mLoginConnected.load(std::memory_order_acquire));
                    })
                    .ToLocal(&isConnCb) &&
            v8::Function::New(
                    ctx,
                    +[](const v8::FunctionCallbackInfo<v8::Value>& info) {
                        auto* const iso = info.GetIsolate();
                        const auto  c   = iso->GetCurrentContext();
                        if (info.Length() < 3)
                            return;
                        const auto uin  = toInt64(c, info[0]);
                        const auto uid  = toUtf8(iso, info[1]);
                        const auto nick = toUtf8(iso, info[2]);
                        if (uin > 0) {
                            NtStore::instance().setSelfAccount(uin, uid, nick, false);
                        }
                    })
                    .ToLocal(&seedCb) &&
            v8::Function::New(
                    ctx,
                    +[](const v8::FunctionCallbackInfo<v8::Value>& info) {
                        auto* const iso = info.GetIsolate();
                        const auto  c   = iso->GetCurrentContext();
                        if (info.Length() < 2)
                            return;
                        const auto uin  = toInt64(c, info[0]);
                        const auto uid  = toUtf8(iso, info[1]);
                        const auto nick = info.Length() >= 3 ? toUtf8(iso, info[2]) : std::string{};
                        if (uin > 0 && !uid.empty()) {
                            instance().bootstrapHeadlessSession(iso, c, uin, uid, nick);
                        }
                    })
                    .ToLocal(&authCb) &&
            v8::Function::New(
                    ctx,
                    +[](const v8::FunctionCallbackInfo<v8::Value>& info) {
                        auto* const iso = info.GetIsolate();
                        O3Controller::instance().reportQuickLoginClick(iso, iso->GetCurrentContext());
                    })
                    .ToLocal(&quickO3Cb) &&
            v8::Function::New(
                    ctx,
                    +[](const v8::FunctionCallbackInfo<v8::Value>& info) {
                        auto* const iso = info.GetIsolate();
                        O3Controller::instance().reportPasswordLoginSequence(iso, iso->GetCurrentContext());
                    })
                    .ToLocal(&pwdO3Cb)) {
            v8::Local<v8::Value> dArgs[14] = {
                    loginSvc,
                    v8Str(isolate, qqVer),
                    v8Str(isolate, targetUin),
                    v8Str(isolate, pwdMd5),
                    v8::Boolean::New(isolate, allowQuick),
                    v8::Boolean::New(isolate, autoLogin),
                    v8::Boolean::New(isolate, qrFallback),
                    v8::Boolean::New(isolate, wantQr),
                    v8::Integer::NewFromUnsigned(isolate, delayMs),
                    isConnCb,
                    seedCb,
                    authCb,
                    quickO3Cb,
                    pwdO3Cb,
            };
            (void) driveFn.As<v8::Function>()->Call(ctx, ctx->Global(), 14, dArgs);
        }
    }
}

void NtSessionBridge::bootstrapHeadlessSession(v8::Isolate*                 isolate,
                                               const v8::Local<v8::Context> ctx,
                                               const std::int64_t           uin,
                                               const std::string&           uid,
                                               const std::string&           nick) {
    const auto prevSelf     = NtStore::instance().getSelfAccount();
    const auto resolvedNick = !nick.empty() ? nick : (prevSelf.uin == uin ? prevSelf.nickname : std::string{});
    NtStore::instance().setSelfAccount(uin, uid, resolvedNick, true);

    if (mSessionReady.load(std::memory_order_acquire) ||
        mSessionBootstrapping.exchange(true, std::memory_order_acq_rel)) {
        return;
    }

    if (!resolvedNick.empty()) {
        bridgeLogger().info(
                "Account authenticated (uin={}, uid={}, nick=\"{}\"); initializing session.", uin, uid, resolvedNick);
    } else {
        bridgeLogger().info("Account authenticated (uin={}, uid={}); initializing session.", uin, uid);
    }

    v8::Local<v8::Object> sessObj = session(isolate);
    const auto            exports = wrapperExports(isolate);
    if (sessObj.IsEmpty()) {
        const auto sessCls = getProp(ctx, exports, "NodeIQQNTWrapperSession");
        if (!sessCls->IsObject()) {
            return;
        }
        v8::Local<v8::Value> getArgs[1] = {v8Str(isolate, mNtSessionId)};
        auto                 sessVal    = callMethod(ctx, sessCls.As<v8::Object>(), "getNTWrapperSession", getArgs);
        if (!sessVal || !(*sessVal)->IsObject()) {
            return;
        }
        sessObj = sessVal->As<v8::Object>();
        std::lock_guard lock(mMutex);
        mSession.Reset(isolate, sessObj);
    }

    auto nonEmptyOr = [](const char* s, std::string fallback) -> std::string {
        return s != nullptr && s[0] != '\0' ? std::string{s} : std::move(fallback);
    };
    const auto snapOpt = readHeadlessSnapshot();
    const auto meta    = resolveHeadlessRuntimeMetadata(isolate, ctx, loginService(isolate), snapOpt);
    const auto& [dataDir, qqVer, appId, _qua, hostNm, osVer, osRel, _cpuName, guid] = meta;
    const auto      userData = (std::filesystem::path{dataDir} / "nt" / "accounts").string();
    const auto      dlPath   = (std::filesystem::path{dataDir} / "downloads").string();
    std::error_code ec;
    std::filesystem::create_directories(userData, ec);
    std::filesystem::create_directories(dlPath, ec);

#if defined(CloverNT_SYSTEM_MACOS)
    constexpr const char*  kNtDevType      = "Darwin";
    constexpr const char*  kNtVendorOsName = "darwin";
    constexpr std::int32_t kNtPlatformType = 4;
#elif defined(CloverNT_SYSTEM_LINUX)
    constexpr const char*  kNtDevType      = "Linux";
    constexpr const char*  kNtVendorOsName = "linux";
    constexpr std::int32_t kNtPlatformType = 5;
#else
    constexpr const char*  kNtDevType      = "Windows_NT";
    constexpr const char*  kNtVendorOsName = "win32";
    constexpr std::int32_t kNtPlatformType = 3;
#endif
    const auto deviceInfo = v8::Object::New(isolate);
    setPropStr(ctx, deviceInfo, "guid", guid);
    setPropStr(ctx, deviceInfo, "buildVer", qqVer);
    setPropInt(ctx, deviceInfo, "localId", 2052);
    setPropStr(ctx, deviceInfo, "devName", hostNm);
    setPropStr(ctx, deviceInfo, "devType", kNtDevType);
    setPropStr(ctx, deviceInfo, "vendorName", "");
    setPropStr(ctx, deviceInfo, "osVer", osVer);
    setPropStr(ctx, deviceInfo, "vendorOsName", kNtVendorOsName);
    setPropBool(ctx, deviceInfo, "setMute", false);
    setPropInt(ctx, deviceInfo, "vendorType", 0);

    const auto initCfg = v8::Object::New(isolate);
    setPropStr(ctx, initCfg, "selfUin", std::to_string(uin));
    setPropStr(ctx, initCfg, "selfUid", uid);
    setPropStr(ctx, initCfg, "sysPath", "");
    setPropStr(ctx, initCfg, "userPath", "");
    const auto desktopPathCfg = v8::Object::New(isolate);
    setPropStr(ctx, desktopPathCfg, "account_path", userData);
    setProp(ctx, initCfg, "desktopPathConfig", desktopPathCfg);
    setPropStr(ctx, initCfg, "clientVer", qqVer);
    setPropStr(ctx, initCfg, "a2", "");
    setPropStr(ctx, initCfg, "d2", "");
    setPropStr(ctx, initCfg, "d2Key", "");
    setPropStr(ctx, initCfg, "machineId", "");
    setPropInt(ctx, initCfg, "platform", kNtPlatformType);
    setPropStr(ctx, initCfg, "platVer", osRel);
    setPropStr(ctx, initCfg, "appid", appId);
    const auto rdelivery = v8::Object::New(isolate);
    setPropStr(ctx, rdelivery, "appKey", "");
    setPropInt(ctx, rdelivery, "systemId", 0);
    setPropStr(ctx, rdelivery, "appId", "");
    setPropStr(ctx, rdelivery, "logicEnvironment", "");
    setPropInt(ctx, rdelivery, "platform", kNtPlatformType);
    setPropStr(ctx, rdelivery, "language", "");
    setPropStr(ctx, rdelivery, "sdkVersion", "");
    setPropStr(ctx, rdelivery, "userId", "");
    setPropStr(ctx, rdelivery, "appVersion", "");
    setPropStr(ctx, rdelivery, "osVersion", "");
    setPropStr(ctx, rdelivery, "bundleId", "");
    setPropStr(ctx, rdelivery, "serverUrl", "");
    const auto hitKeys = v8::Array::New(isolate, 1);
    (void) hitKeys->Set(ctx, 0, v8Str(isolate, ""));
    setProp(ctx, rdelivery, "fixedAfterHitKeys", hitKeys);
    setProp(ctx, initCfg, "rdeliveryConfig", rdelivery);
    setPropStr(ctx, initCfg, "defaultFileDownloadPath", dlPath);
    setProp(ctx, initCfg, "deviceInfo", deviceInfo);
    setPropStr(ctx, initCfg, "deviceConfig", R"({"appearance":{"isSplitViewMode":true},"msg":{}})");
    setPropInt(ctx, initCfg, "deviceType", 3); // DeviceType.kCOMPUTER = 3
    setPropBool(ctx, initCfg, "useNewVerBuddyData", false);

    static constexpr auto kDependsSrc =
            "(function(deviceInfo) {\n"
            "  const base = {\n"
            "    getGroupCode: () => '0',\n"
            "    getAppActiveStatus: (cb) => { cb?.onResult?.(1); return 1; },\n"
            "    getA2Ticket: (_u, cb) => { cb?.onResult?.(0, '', ''); },\n"
            "    getRegisterProxyOnlineReqParam: () => ({ deviceInfo, onLineBusinessInfo: { kikPc: 0, notifySwitch: 1, "
            "bindUinNotifySwitch: 1 } }),\n"
            "  };\n"
            "  return new Proxy(base, { get(t, p, r) { if (p in t || typeof p === 'symbol') return Reflect.get(t, p, "
            "r); return () => {}; } });\n"
            "})";
    v8::Local<v8::Value>  depends = createJsListenerProxy(isolate, ctx, v8::Object::New(isolate));
    v8::Local<v8::Script> depScript;
    if (v8::Script::Compile(ctx, v8Str(isolate, kDependsSrc)).ToLocal(&depScript)) {
        v8::Local<v8::Value> depFn;
        if (depScript->Run(ctx).ToLocal(&depFn) && depFn->IsFunction()) {
            v8::Local<v8::Value> dArgs[1] = {deviceInfo};
            (void) depFn.As<v8::Function>()->Call(ctx, ctx->Global(), 1, dArgs).ToLocal(&depends);
        }
    }

    const auto dispatcher = createJsListenerProxy(isolate, ctx, v8::Object::New(isolate));
    const auto sessHand   = v8::Object::New(isolate);

    struct SessionInitCapture {
        std::string uid;
        std::string qqVer;
    };
    auto* initCap = new SessionInitCapture{.uid = uid, .qqVer = qqVer};

    v8::Local<v8::Function> onSessionInitFn;
    if (v8::Function::New(
                ctx,
                +[](const v8::FunctionCallbackInfo<v8::Value>& info) {
                    const auto* const cap = static_cast<SessionInitCapture*>(info.Data().As<v8::External>()->Value());
                    const std::string capturedUid = cap != nullptr ? cap->uid : std::string{};
                    const std::string capturedVer = cap != nullptr ? cap->qqVer : std::string{};
                    delete cap;

                    auto* const iso = info.GetIsolate();
                    const auto  c   = iso->GetCurrentContext();
                    if (info.Length() >= 1) {
                        const auto code = info[0]->IsObject()
                                                  ? toInt32(c, getProp(c, info[0].As<v8::Object>(), "result"), 0)
                                                  : toInt32(c, info[0], 0);
                        if (code != 0) {
                            instance().mSessionBootstrapping.store(false, std::memory_order_release);
                            bridgeLogger().error("Session initialization failed (status={})", code);
                            return;
                        }
                    }
                    if (const auto sess = instance().session(iso); !sess.IsEmpty()) {
                        instance().initializePostLoginFacilities(iso, c, sess, capturedUid, capturedVer);
                        instance().onSessionInitialized(iso, c, sess);
                    }
                },
                v8::External::New(isolate, initCap))
                .ToLocal(&onSessionInitFn)) {
        setProp(ctx, sessHand, "onSessionInitComplete", onSessionInitFn);
    } else {
        delete initCap;
    }

    v8::Local<v8::Value> initArgs[4] = {initCfg, depends, dispatcher, createJsListenerProxy(isolate, ctx, sessHand)};
    (void) callMethod(ctx, sessObj, "init", initArgs);

    v8::Local<v8::Object> gpObj;
    v8::Local<v8::Object> startupObj;
    {
        std::lock_guard lock(mMutex);
        if (!mSessionGpro.IsEmpty())
            gpObj = mSessionGpro.Get(isolate);
        if (!mStartupSession.IsEmpty())
            startupObj = mStartupSession.Get(isolate);
    }
    if (!gpObj.IsEmpty()) {
        const auto gpCfg = v8::Object::New(isolate);
        setPropStr(ctx, gpCfg, "selfUin", std::to_string(uin));
        setPropStr(ctx, gpCfg, "selfUid", uid);
        setPropStr(ctx, gpCfg, "gproDBName", "");
        setPropStr(ctx, gpCfg, "clientVer", qqVer);
        setPropStr(ctx, gpCfg, "a2", "");
        setPropStr(ctx, gpCfg, "d2", "");
        setPropStr(ctx, gpCfg, "d2Key", "");
        const auto              gpHandlers = v8::Object::New(isolate);
        v8::Local<v8::Function> onTinyIdFn;
        if (v8::Function::New(
                    ctx,
                    +[](const v8::FunctionCallbackInfo<v8::Value>& info) {
                        auto* const iso = info.GetIsolate();
                        if (info.Length() >= 1) {
                            if (const auto tinyId = toUtf8(iso, info[0]); !tinyId.empty() && tinyId != "0") {
                                NtStore::instance().setGuildSelfTinyId(tinyId);
                            }
                        }
                    })
                    .ToLocal(&onTinyIdFn)) {
            setProp(ctx, gpHandlers, "onGetSelfTinyId", onTinyIdFn);
        }
        v8::Local<v8::Function> onGproCreateFn;
        if (v8::Function::New(
                    ctx,
                    +[](const v8::FunctionCallbackInfo<v8::Value>& info) {
                        auto* const iso = info.GetIsolate();
                        const auto  c   = iso->GetCurrentContext();
                        if (const auto gp = NtSessionBridge::instance().gproSession(iso); !gp.IsEmpty()) {
                            (void) callMethod(c, gp, "start");
                        }
                    })
                    .ToLocal(&onGproCreateFn)) {
            setProp(ctx, gpHandlers, "onGProSessionCreate", onGproCreateFn);
        }
        v8::Local<v8::Value> gpArgs[3] = {
                gpCfg,
                depends,
                createJsListenerProxy(isolate, ctx, gpHandlers),
        };
        (void) callMethod(ctx, gpObj, "init", gpArgs);
    }

    if (!startupObj.IsEmpty()) {
        (void) callMethod(ctx, startupObj, "start");
    } else {
        initializePostLoginFacilities(isolate, ctx, sessObj, uid, qqVer);
        onSessionInitialized(isolate, ctx, sessObj);
    }
}

void NtSessionBridge::initializePostLoginFacilities(v8::Isolate*                 isolate,
                                                    const v8::Local<v8::Context> ctx,
                                                    v8::Local<v8::Object>        sessObj,
                                                    const std::string&           uid,
                                                    const std::string&           qqVer) {
    {
        v8::Local<v8::Object> eng;
        {
            std::lock_guard lock(mMutex);
            if (!mEngine.IsEmpty()) {
                eng = mEngine.Get(isolate);
            }
        }
        if (!eng.IsEmpty()) {
            (void) callMethod(ctx, eng, "readyToShow");
        }
    }

    O3Controller::instance().reportLoginClosed(isolate, ctx);
    disposeLoginAfterSessionReady(isolate, ctx);

    if (const auto nodeMisc = getService(isolate, ctx, "getNodeMiscService"); !nodeMisc.IsEmpty()) {
        std::string regVer = qqVer;
        std::ranges::replace(regVer, '-', '.');
        if (!regVer.empty()) {
            v8::Local<v8::Value> verArgs[1] = {v8Str(isolate, regVer)};
            (void) callMethod(ctx, nodeMisc, "writeVersionToRegistry", verArgs);
        }

        std::string qimei36;
        if (auto qNew = callMethod(ctx, nodeMisc, "getQimei36WithNewSdk"); qNew && (*qNew)->IsString()) {
            qimei36 = toUtf8(isolate, *qNew);
        }
        if (qimei36.empty()) {
            if (auto qOld = callMethod(ctx, nodeMisc, "getQimei36"); qOld && (*qOld)->IsString()) {
                qimei36 = toUtf8(isolate, *qOld);
            }
        }
        if (!qimei36.empty()) {
            v8::Local<v8::Value> qArgs[1] = {v8Str(isolate, qimei36)};
            (void) callMethod(ctx, sessObj, "setQimei36", qArgs);
            bridgeLogger().debug("Session QIMEI36 bound (prefix={})",
                                 qimei36.substr(0, std::min<std::size_t>(8, qimei36.size())));
        }

        (void) callMethod(ctx, nodeMisc, "mainWindowInitComplete");
    }

    (void) callMethod(ctx, sessObj, "switchToFront");
    if (const auto msgSvc = getService(isolate, ctx, "getMsgService"); !msgSvc.IsEmpty()) {
        (void) callMethod(ctx, msgSvc, "switchForeGround");
    }

    if (const auto ucSvc = getService(isolate, ctx, "getUnitedConfigService"); !ucSvc.IsEmpty()) {
        static constexpr std::string_view kSessionGroups[] = {
                "100243",
                "100836",
                "101053",
                "101342",
                "101585",
                "101644",
                "101725",
                "101850",
                "102059",
                "102776",
                "102829",
                "103190",
                "105490",
        };
        const auto arr = v8::Array::New(isolate, std::size(kSessionGroups));
        for (std::size_t i = 0; i < std::size(kSessionGroups); ++i) {
            (void) arr->Set(ctx, static_cast<std::uint32_t>(i), v8Str(isolate, kSessionGroups[i]));
        }
        v8::Local<v8::Value> ugArgs[1] = {arr};
        (void) callMethod(ctx, ucSvc, "registerUnitedConfigPushGroupList", ugArgs);
    }

    if (const auto setSvc = getService(isolate, ctx, "getSettingService"); !setSvc.IsEmpty()) {
        const auto           emptyArr   = v8::Array::New(isolate, 0);
        v8::Local<v8::Value> numArgs[1] = {emptyArr};
        (void) callMethod(ctx, setSvc, "getSettingForNum", numArgs);

        const auto strKeys = v8::Array::New(isolate, 4);
        for (int i = 0; i < 4; ++i) {
            (void) strKeys->Set(ctx, static_cast<std::uint32_t>(i), v8::Integer::New(isolate, i + 1));
        }
        v8::Local<v8::Value> strArgs[1] = {strKeys};
        (void) callMethod(ctx, setSvc, "getSettingForStr", strArgs);
    }

    if (!uid.empty()) {
        if (const auto profSvc = getService(isolate, ctx, "getProfileService"); !profSvc.IsEmpty()) {
            const auto uidArr = v8::Array::New(isolate, 1);
            (void) uidArr->Set(ctx, 0, v8Str(isolate, uid));
            v8::Local<v8::Value> baseArgs[2] = {v8Str(isolate, "clover_facilities"), uidArr};
            if (auto baseMap = callMethod(ctx, profSvc, "getCoreAndBaseInfo", baseArgs);
                baseMap && (*baseMap)->IsMap()) {
                v8::Local<v8::Value> selfEntry;
                if (baseMap->As<v8::Map>()->Get(ctx, v8Str(isolate, uid)).ToLocal(&selfEntry) &&
                    selfEntry->IsObject()) {
                    if (const auto coreObj = getProp(ctx, selfEntry.As<v8::Object>(), "coreInfo");
                        !coreObj.IsEmpty() && coreObj->IsObject()) {
                        if (const auto selfNick = toUtf8(isolate, getProp(ctx, coreObj.As<v8::Object>(), "nick"));
                            !selfNick.empty()) {
                            const auto curSelf = NtStore::instance().getSelfAccount();
                            NtStore::instance().setSelfAccount(curSelf.uin, curSelf.uid, selfNick, true);
                        }
                    }
                }
            }
            (void) callMethod(ctx, profSvc, "getSelfStatus");
            v8::Local<v8::Value> pollArgs[1] = {v8::Boolean::New(isolate, true)};
            (void) callMethod(ctx, profSvc, "startStatusPolling", pollArgs);
        }
        if (const auto avSvc = getService(isolate, ctx, "getAvatarService"); !avSvc.IsEmpty()) {
            v8::Local<v8::Value> avArgs[2] = {v8Str(isolate, uid), v8::Integer::New(isolate, 0)};
            (void) callMethod(ctx, avSvc, "getAvatarPath", avArgs);
        }
    }

    if (const auto buddySvc = getService(isolate, ctx, "getBuddyService"); !buddySvc.IsEmpty()) {
        v8::Local<v8::Value> bArgs[3] = {
                v8Str(isolate, "clover_facilities"),
                v8::Boolean::New(isolate, false),
                v8::Integer::New(isolate, 0),
        };
        (void) callMethod(ctx, buddySvc, "getBuddyListV2", bArgs);
    }
    if (const auto grpSvc = getService(isolate, ctx, "getGroupService"); !grpSvc.IsEmpty()) {
        v8::Local<v8::Value> gArgs[1] = {v8::Boolean::New(isolate, true)};
        (void) callMethod(ctx, grpSvc, "getGroupList", gArgs);
    }
    if (const auto recSvc = getService(isolate, ctx, "getRecentContactService"); !recSvc.IsEmpty()) {
        v8::Local<v8::Value> rArgs[1] = {v8::Integer::New(isolate, 20)};
        (void) callMethod(ctx, recSvc, "getRecentContactListSnapShot", rArgs);
    }

#if defined(CloverNT_SYSTEM_WINDOWS)
    if (const auto utilObj = wrapperUtil(isolate, ctx); !utilObj.IsEmpty()) {
        v8::Local<v8::Script> pidScript;
        if (v8::Script::Compile(ctx, v8Str(isolate, "process.pid")).ToLocal(&pidScript)) {
            v8::Local<v8::Value> pidVal;
            if (pidScript->Run(ctx).ToLocal(&pidVal)) {
                v8::Local<v8::Value> wsArgs[1] = {pidVal};
                (void) callMethod(ctx, utilObj, "emptyWorkingSet", wsArgs);
            }
        }
    }
#endif
}

void NtSessionBridge::disposeLoginAfterSessionReady(v8::Isolate* isolate, const v8::Local<v8::Context> ctx) noexcept {
    v8::Local<v8::Object> loginSvc;
    v8::Local<v8::Value>  listener;
    {
        std::lock_guard lock(mMutex);
        if (!mLoginService.IsEmpty()) {
            loginSvc = mLoginService.Get(isolate);
        }
        if (!mLoginListener.IsEmpty()) {
            listener = mLoginListener.Get(isolate);
        }
        mLoginListener.Reset();
        mLoginService.Reset();
    }
    if (!loginSvc.IsEmpty()) {
        if (!listener.IsEmpty() && !listener->IsUndefined() && !listener->IsNull()) {
            v8::Local<v8::Value> rmArgs[1] = {listener};
            (void) callMethod(ctx, loginSvc, "removeKernelLoginListener", rmArgs);
        }
        (void) callMethod(ctx, loginSvc, "destroy");
    }
}

auto startHeadlessSession() -> Expected<void> {
    return NtSessionBridge::instance().startHeadless();
}

void stopHeadlessSession() noexcept {
    NtSessionBridge::instance().stopHeadless();
}

} // namespace CloverNT::Core::NtEngine
