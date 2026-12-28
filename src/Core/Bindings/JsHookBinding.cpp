#include <CloverNT/Core/Bindings/JsHookBinding.hpp>
#include <CloverNT/Core/JsHook/JsHookV8Binding.hpp>
#include <CloverNT/Core/Subsystems/JsHookRuntime.hpp>

#include <Alka/Alka.hpp>

#include <cstdint>
#include <optional>
#include <utility>
#include <vector>

namespace CloverNT::Core::Bindings {

namespace {

    [[nodiscard]] auto ToFunctionDto(const JsHook::FunctionIr& ir) -> JsHookFunctionDto {
        JsHookFunctionDto dto{};
        dto.scriptName       = ir.scriptName;
        dto.arity            = static_cast<double>(ir.arity);
        dto.bytecodeSize     = static_cast<double>(ir.bytecodeSize);
        dto.isStrict         = ir.isStrict;
        dto.isArrow          = ir.isArrow;
        dto.isAsync          = ir.isAsync;
        dto.isGenerator      = ir.isGenerator;
        dto.isAsyncGenerator = ir.isAsyncGenerator;
        dto.strings          = ir.strings;
        dto.propReads        = ir.propReads;
        dto.propWrites       = ir.propWrites;
        dto.calls            = ir.calls;
        dto.numbers          = ir.numbers;
        dto.objectShapes     = ir.objectShapes;
        return dto;
    }

    [[nodiscard]] auto RequireJsHookRuntime(const Alka::CallInfo& call) -> Subsystems::JsHookRuntime* {
        auto* rt = Subsystems::JsHookRuntime::Current();
        if (rt == nullptr) {
            throw Alka::JsException("JsHookRuntime subsystem is unavailable");
        }
        if (!rt->isReady()) {
            if (auto r = rt->ensureAttached(call.mIsolate, call.mContext); !r) {
                throw Alka::JsException(r.error().message);
            }
        }
        return rt;
    }

    [[nodiscard]] auto ParseQueryOrThrow(const Alka::CallInfo& call, const v8::Local<v8::Value> val)
            -> JsHook::TargetQuery {
        auto res = JsHook::ParseTargetQueryFromV8(call.mIsolate, call.mContext, val);
        if (!res) {
            throw Alka::JsException(res.error().message);
        }
        return std::move(*res);
    }

} // namespace

bool JsHookHandleApi::enabled() const noexcept {
    if (mId == 0) {
        return false;
    }
    auto* rt = Subsystems::JsHookRuntime::Current();
    return rt != nullptr && rt->isResourceEnabled(mId);
}

bool JsHookHandleApi::enable(const Alka::CallInfo& call) const {
    if (mId == 0) {
        return false;
    }
    auto* rt = RequireJsHookRuntime(call);
    if (auto r = rt->enableResource(call.mContext, mId); !r) {
        throw Alka::JsException(r.error().message);
    }
    return true;
}

bool JsHookHandleApi::disable(const Alka::CallInfo& call) const {
    if (mId == 0) {
        return false;
    }
    const auto* rt = RequireJsHookRuntime(call);
    if (auto r = rt->disableResource(call.mContext, mId); !r) {
        throw Alka::JsException(r.error().message);
    }
    return true;
}

bool JsHookHandleApi::remove(const Alka::CallInfo& call) {
    if (mId == 0) {
        return false;
    }
    if (const auto* rt = Subsystems::JsHookRuntime::Current(); rt != nullptr) {
        (void) rt->removeResource(call.mContext, mId);
    }
    mId = 0;
    return true;
}

auto JsHookApi::status(const Alka::CallInfo& call) const -> JsHookStatusDto {
    JsHookStatusDto dto{};
    auto*           rt = Subsystems::JsHookRuntime::Current();
    if (rt == nullptr) {
        return dto;
    }
    if (!rt->isReady()) {
        (void) rt->ensureAttached(call.mIsolate, call.mContext);
    }
    const auto [ready,
                compilerHooked,
                completeSizeTable,
                calibratedSemantics,
                trackedScripts,
                hookedSfis,
                activeDetours,
                activePatches,
                activeWatches,
                abiSummary] = rt->status();
    dto.ready               = ready;
    dto.compilerHooked      = compilerHooked;
    dto.completeSizeTable   = completeSizeTable;
    dto.calibratedSemantics = static_cast<double>(calibratedSemantics);
    dto.trackedScripts      = static_cast<double>(trackedScripts);
    dto.hookedSfis          = static_cast<double>(hookedSfis);
    dto.activeDetours       = static_cast<double>(activeDetours);
    dto.activePatches       = static_cast<double>(activePatches);
    dto.activeWatches       = static_cast<double>(activeWatches);
    dto.abiSummary          = abiSummary;
    return dto;
}

auto JsHookApi::discoverScripts(const Alka::CallInfo& call) const -> double {
    return static_cast<double>(RequireJsHookRuntime(call)->discoverScripts(call.mContext));
}

auto JsHookApi::inlineHook(const Alka::CallInfo&           call,
                           JsAny                           targetOrQuery,
                           JsAny                           detourFn,
                           std::optional<JsHookOptionsDto> options) const -> JsHookHandleApi {
    const auto* rt       = RequireJsHookRuntime(call);
    const auto  detourLv = detourFn.local(call.mIsolate);
    if (detourLv.IsEmpty() || !detourLv->IsFunction()) {
        throw Alka::JsException("jsHook.inline requires a detour function as 2nd argument");
    }

    JsHook::DetourSpec spec{};
    spec.owner       = mOwnerName;
    spec.priority    = options && options->priority ? static_cast<std::int32_t>(*options->priority) : 0;
    spec.enabled     = options && options->enabled ? *options->enabled : true;
    spec.jsDetour    = detourLv.As<v8::Function>();
    const bool watch = options && options->watchFutureScripts ? *options->watchFutureScripts : true;

    const auto                                      targetLv = targetOrQuery.local(call.mIsolate);
    Expected<Subsystems::JsHookRuntime::ResourceId> res =
            (!targetLv.IsEmpty() && targetLv->IsFunction())
                    ? rt->createInlineHook(call.mContext, targetLv.As<v8::Function>(), spec)
                    : rt->createInlineHook(call.mContext, ParseQueryOrThrow(call, targetLv), spec, watch);
    if (!res) {
        throw Alka::JsException(res.error().message);
    }
    return JsHookHandleApi(*res);
}

auto JsHookApi::inlineBatch(const Alka::CallInfo& call, JsAny specsVal) const -> std::vector<JsHookHandleApi> {
    const auto* rt  = RequireJsHookRuntime(call);
    const auto  val = specsVal.local(call.mIsolate);
    if (val.IsEmpty() || !val->IsArray()) {
        throw Alka::JsException("jsHook.inlineBatch requires an array of specs");
    }
    const auto                                                     arr = val.As<v8::Array>();
    const auto                                                     len = arr->Length();
    std::vector<Subsystems::JsHookRuntime::BatchInlineHookRequest> requests;
    requests.reserve(len);

    const auto kTarget  = v8::String::NewFromUtf8Literal(call.mIsolate, "target");
    const auto kDetour  = v8::String::NewFromUtf8Literal(call.mIsolate, "detour");
    const auto kOptions = v8::String::NewFromUtf8Literal(call.mIsolate, "options");
    const auto kPrio    = v8::String::NewFromUtf8Literal(call.mIsolate, "priority");
    const auto kEnabled = v8::String::NewFromUtf8Literal(call.mIsolate, "enabled");
    const auto kWatch   = v8::String::NewFromUtf8Literal(call.mIsolate, "watchFutureScripts");

    for (std::uint32_t i = 0; i < len; ++i) {
        v8::Local<v8::Value> item;
        if (!arr->Get(call.mContext, i).ToLocal(&item) || !item->IsObject()) {
            throw Alka::JsException("jsHook.inlineBatch: each spec must be an object");
        }
        const auto           obj = item.As<v8::Object>();
        v8::Local<v8::Value> targetVal;
        v8::Local<v8::Value> detourVal;
        if (!obj->Get(call.mContext, kTarget).ToLocal(&targetVal) || targetVal.IsEmpty() || !targetVal->IsObject()) {
            throw Alka::JsException("jsHook.inlineBatch: spec.target must be a query object");
        }
        if (!obj->Get(call.mContext, kDetour).ToLocal(&detourVal) || detourVal.IsEmpty() || !detourVal->IsFunction()) {
            throw Alka::JsException("jsHook.inlineBatch: spec.detour must be a function");
        }

        Subsystems::JsHookRuntime::BatchInlineHookRequest req{};
        req.query         = ParseQueryOrThrow(call, targetVal);
        req.spec.owner    = mOwnerName;
        req.spec.jsDetour = detourVal.As<v8::Function>();

        v8::Local<v8::Value> optsVal;
        if (obj->Get(call.mContext, kOptions).ToLocal(&optsVal) && !optsVal.IsEmpty() && optsVal->IsObject()) {
            const auto           optsObj = optsVal.As<v8::Object>();
            v8::Local<v8::Value> v;
            if (optsObj->Get(call.mContext, kPrio).ToLocal(&v) && !v.IsEmpty() && v->IsNumber()) {
                req.spec.priority = v->Int32Value(call.mContext).FromMaybe(0);
            }
            if (optsObj->Get(call.mContext, kEnabled).ToLocal(&v) && !v.IsEmpty() && v->IsBoolean()) {
                req.spec.enabled = v->BooleanValue(call.mIsolate);
            }
            if (optsObj->Get(call.mContext, kWatch).ToLocal(&v) && !v.IsEmpty() && v->IsBoolean()) {
                req.watchFutureScripts = v->BooleanValue(call.mIsolate);
            }
        }
        requests.push_back(std::move(req));
    }

    auto ids = rt->createInlineHooksBatch(call.mContext, requests);
    if (!ids) {
        throw Alka::JsException(ids.error().message);
    }
    std::vector<JsHookHandleApi> handles;
    handles.reserve(ids->size());
    for (const auto id: *ids) {
        handles.emplace_back(id);
    }
    return handles;
}

auto JsHookApi::patch(const Alka::CallInfo&           call,
                      JsAny                           targetOrQuery,
                      JsAny                           opsOrPlan,
                      std::optional<JsHookOptionsDto> options) const -> JsHookHandleApi {
    auto*      rt      = RequireJsHookRuntime(call);
    const bool enabled = options && options->enabled ? *options->enabled : true;
    const bool watch   = options && options->watchFutureScripts ? *options->watchFutureScripts : true;
    auto       planRes = JsHook::ParsePatchPlanFromV8(
            call.mIsolate, call.mContext, opsOrPlan.local(call.mIsolate), mOwnerName, enabled);
    if (!planRes) {
        throw Alka::JsException(planRes.error().message);
    }

    const auto                                      targetLv = targetOrQuery.local(call.mIsolate);
    Expected<Subsystems::JsHookRuntime::ResourceId> res =
            !targetLv.IsEmpty() && targetLv->IsFunction()
                    ? rt->createBytecodePatch(call.mContext, targetLv.As<v8::Function>(), *planRes)
                    : rt->createBytecodePatch(call.mContext, ParseQueryOrThrow(call, targetLv), *planRes, watch);
    if (!res) {
        throw Alka::JsException(res.error().message);
    }
    return JsHookHandleApi(*res);
}

auto JsHookApi::search(const Alka::CallInfo& call, JsAny queryObj) const -> std::vector<JsHookFunctionDto> {
    const auto* rt  = RequireJsHookRuntime(call);
    auto        res = rt->search(call.mContext, ParseQueryOrThrow(call, queryObj.local(call.mIsolate)));
    if (!res) {
        throw Alka::JsException(res.error().message);
    }
    std::vector<JsHookFunctionDto> out;
    out.reserve(res->size());
    for (const auto& fn: *res) {
        out.push_back(ToFunctionDto(fn));
    }
    return out;
}

auto JsHookApi::inspect(const Alka::CallInfo& call, JsAny targetOrQuery) const -> JsHookInspectDto {
    const auto* rt       = RequireJsHookRuntime(call);
    const auto  targetLv = targetOrQuery.local(call.mIsolate);
    auto        res      = (!targetLv.IsEmpty() && targetLv->IsFunction())
                                   ? rt->inspectFunction(call.mContext, targetLv.As<v8::Function>())
                                   : rt->inspectQuery(call.mContext, ParseQueryOrThrow(call, targetLv));
    if (!res) {
        throw Alka::JsException(res.error().message);
    }
    Alka::ConvertCtx cx{call.mIsolate, call.mContext};
    JsHookInspectDto dto{};
    dto.irText             = std::move(res->irText);
    dto.info               = ToFunctionDto(res->ir);
    dto.suggestedSignature = JsAny(cx, JsHook::TargetQueryToV8(call.mIsolate, call.mContext, res->suggestedSignature));
    dto.corpusSize         = static_cast<double>(res->corpusSize);
    dto.signatureIsUnique  = res->signatureIsUnique;
    return dto;
}

bool JsHookApi::enable(const Alka::CallInfo& call, const double id) const {
    if (auto r = RequireJsHookRuntime(call)->enableResource(call.mContext, static_cast<std::uint64_t>(id)); !r) {
        throw Alka::JsException(r.error().message);
    }
    return true;
}

bool JsHookApi::disable(const Alka::CallInfo& call, const double id) const {
    if (auto r = RequireJsHookRuntime(call)->disableResource(call.mContext, static_cast<std::uint64_t>(id)); !r) {
        throw Alka::JsException(r.error().message);
    }
    return true;
}

bool JsHookApi::remove(const Alka::CallInfo& call, const double id) const {
    const auto* rt = Subsystems::JsHookRuntime::Current();
    if (rt == nullptr) {
        return false;
    }
    (void) rt->removeResource(call.mContext, static_cast<std::uint64_t>(id));
    return true;
}

bool JsHookApi::isEnabled(const double id) const noexcept {
    const auto* rt = Subsystems::JsHookRuntime::Current();
    return rt != nullptr && rt->isResourceEnabled(static_cast<std::uint64_t>(id));
}

} // namespace CloverNT::Core::Bindings
