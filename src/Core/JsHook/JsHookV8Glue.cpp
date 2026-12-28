#include <CloverNT/Core/JsHook/JsHookV8Glue.hpp>

#include <array>
#include <cctype>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace CloverNT::Core::JsHook {

namespace {

    struct GlueContext {
        Subsystems::JsHookRuntime*         runtime{nullptr};
        std::shared_ptr<std::atomic<bool>> alive;
        std::string                        defaultOwner;

        [[nodiscard]] bool isAlive() const noexcept {
            return runtime != nullptr && alive && alive->load(std::memory_order_acquire) && runtime->isReady();
        }
    };

    struct HandleData {
        Subsystems::JsHookRuntime*         runtime{nullptr};
        std::shared_ptr<std::atomic<bool>> alive;
        std::uint64_t                      id{0};

        [[nodiscard]] bool isAlive() const noexcept {
            return runtime != nullptr && alive && alive->load(std::memory_order_acquire) && runtime->isReady();
        }
    };

    [[nodiscard]] auto MakeArgError(std::string msg) -> Error {
        return Error{
                ErrorCategory::System, static_cast<std::int32_t>(CommonErrorCode::InvalidArgument), std::move(msg)};
    }

    [[nodiscard]] auto Str(v8::Isolate* isolate, const std::string_view sv) -> v8::Local<v8::String> {
        return v8::String::NewFromUtf8(isolate, sv.data(), v8::NewStringType::kNormal, static_cast<int>(sv.size()))
                .ToLocalChecked();
    }

    [[nodiscard]] auto ToStdString(v8::Isolate* isolate, const v8::Local<v8::Value> val) -> std::string {
        if (val.IsEmpty() || val->IsNullOrUndefined()) {
            return {};
        }
        const v8::String::Utf8Value utf8(isolate, val);
        return *utf8 ? std::string(*utf8, utf8.length()) : std::string{};
    }

    template <std::size_t N>
    [[nodiscard]] auto ReadProp(v8::Isolate*                 isolate,
                                const v8::Local<v8::Context> ctx,
                                const v8::Local<v8::Object>  obj,
                                const char (&key)[N]) -> v8::Local<v8::Value> {
        v8::Local<v8::Value> out;
        if (obj.IsEmpty() || !obj->Get(ctx, v8::String::NewFromUtf8Literal(isolate, key)).ToLocal(&out)) {
            return {};
        }
        return out;
    }

    template <std::size_t N>
    void WriteProp(v8::Isolate*                 isolate,
                   const v8::Local<v8::Context> ctx,
                   const v8::Local<v8::Object>  obj,
                   const char (&key)[N],
                   const v8::Local<v8::Value> val) {
        (void) obj->CreateDataProperty(ctx, v8::String::NewFromUtf8Literal(isolate, key), val);
    }

    void ThrowErr(v8::Isolate* isolate, const std::string_view msg) {
        isolate->ThrowException(v8::Exception::Error(Str(isolate, msg)));
    }

    [[nodiscard]] auto ParseIrKind(const std::string_view name) noexcept -> IrKind {
        if (name.empty()) {
            return IrKind::Any;
        }
        static constexpr std::array<std::pair<std::string_view, IrKind>, 36> kMap{{
                {"Any", IrKind::Any},
                {"LoadConstString", IrKind::LoadConstString},
                {"LoadConstNumber", IrKind::LoadConstNumber},
                {"LoadLiteral", IrKind::LoadLiteral},
                {"GetProp", IrKind::GetProperty},
                {"SetProp", IrKind::SetProperty},
                {"GetKeyed", IrKind::GetKeyed},
                {"SetKeyed", IrKind::SetKeyed},
                {"GetGlobal", IrKind::GetGlobal},
                {"SetGlobal", IrKind::SetGlobal},
                {"GetContext", IrKind::GetContext},
                {"SetContext", IrKind::SetContext},
                {"CreateClosure", IrKind::CreateClosure},
                {"CreateObject", IrKind::CreateObject},
                {"CreateArray", IrKind::CreateArray},
                {"CreateRegExp", IrKind::CreateRegExp},
                {"CallMethod", IrKind::CallMethod},
                {"CallDirect", IrKind::CallDirect},
                {"CallSpread", IrKind::CallSpread},
                {"Construct", IrKind::Construct},
                {"Branch", IrKind::Branch},
                {"BranchIfTrue", IrKind::BranchIfTrue},
                {"BranchIfFalse", IrKind::BranchIfFalse},
                {"BranchIfNull", IrKind::BranchIfNull},
                {"BranchIfUndefined", IrKind::BranchIfUndefined},
                {"JumpLoop", IrKind::JumpLoop},
                {"Switch", IrKind::Switch},
                {"TestEq", IrKind::TestEq},
                {"TestStrictEq", IrKind::TestStrictEq},
                {"TestCompare", IrKind::TestCompare},
                {"BinOp", IrKind::BinOp},
                {"UnaryOp", IrKind::UnaryOp},
                {"Return", IrKind::Return},
                {"Throw", IrKind::Throw},
                {"AsyncOp", IrKind::AsyncOp},
                {"GeneratorOp", IrKind::GeneratorOp},
        }};
        const char firstUp = static_cast<char>(std::toupper(static_cast<unsigned char>(name[0])));
        const auto tail    = name.substr(1);
        for (const auto& [k, kind]: kMap) {
            if (k.size() == name.size() && k[0] == firstUp && k.substr(1) == tail) {
                return kind;
            }
        }
        return IrKind::Any;
    }

    [[nodiscard]] auto ParseStringArray(v8::Isolate*                 isolate,
                                        const v8::Local<v8::Context> ctx,
                                        const v8::Local<v8::Value>   val) -> std::vector<std::string> {
        std::vector<std::string> out;
        if (val.IsEmpty() || !val->IsArray()) {
            return out;
        }
        const auto arr = val.As<v8::Array>();
        out.reserve(arr->Length());
        for (std::uint32_t i = 0; i < arr->Length(); ++i) {
            v8::Local<v8::Value> elem;
            if (arr->Get(ctx, i).ToLocal(&elem) && elem->IsString()) {
                out.push_back(ToStdString(isolate, elem));
            }
        }
        return out;
    }

    [[nodiscard]] auto ParseIrPattern(v8::Isolate*                 isolate,
                                      const v8::Local<v8::Context> ctx,
                                      const v8::Local<v8::Value>   val) -> std::vector<IrPatternStep> {
        std::vector<IrPatternStep> steps;
        if (val.IsEmpty() || !val->IsArray()) {
            return steps;
        }
        const auto arr = val.As<v8::Array>();
        steps.reserve(arr->Length());
        for (std::uint32_t i = 0; i < arr->Length(); ++i) {
            v8::Local<v8::Value> elem;
            if (!arr->Get(ctx, i).ToLocal(&elem) || !elem->IsObject()) {
                continue;
            }
            const auto    o = elem.As<v8::Object>();
            IrPatternStep step{};
            if (const auto wc = ReadProp(isolate, ctx, o, "wildcard"); !wc.IsEmpty() && wc->BooleanValue(isolate)) {
                step.isWildcardGap = true;
                const auto minV    = ReadProp(isolate, ctx, o, "minSkip");
                const auto maxV    = ReadProp(isolate, ctx, o, "maxSkip");
                step.minSkip       = !minV.IsEmpty() && minV->IsNumber() ? minV->Uint32Value(ctx).FromMaybe(0) : 0;
                step.maxSkip       = !maxV.IsEmpty() && maxV->IsNumber() ? maxV->Uint32Value(ctx).FromMaybe(12) : 12;
            } else {
                if (const auto k = ReadProp(isolate, ctx, o, "kind"); !k.IsEmpty() && k->IsString()) {
                    step.kind = ParseIrKind(ToStdString(isolate, k));
                }
                if (const auto s = ReadProp(isolate, ctx, o, "str"); !s.IsEmpty() && s->IsString()) {
                    step.strArg = ToStdString(isolate, s);
                } else if (const auto s2 = ReadProp(isolate, ctx, o, "strArg"); !s2.IsEmpty() && s2->IsString()) {
                    step.strArg = ToStdString(isolate, s2);
                }
                if (const auto n = ReadProp(isolate, ctx, o, "num"); !n.IsEmpty() && n->IsNumber()) {
                    step.numArg = n->NumberValue(ctx).FromMaybe(0.0);
                }
                if (const auto a = ReadProp(isolate, ctx, o, "arity"); !a.IsEmpty() && a->IsNumber()) {
                    step.arity = a->Int32Value(ctx).FromMaybe(-1);
                }
            }
            steps.push_back(std::move(step));
        }
        return steps;
    }

    [[nodiscard]] auto StringArrayToV8(v8::Isolate*                    isolate,
                                       const v8::Local<v8::Context>    ctx,
                                       const std::vector<std::string>& vec) -> v8::Local<v8::Array> {
        const auto arr = v8::Array::New(isolate, static_cast<int>(vec.size()));
        for (std::size_t i = 0; i < vec.size(); ++i) {
            (void) arr->CreateDataProperty(ctx, static_cast<std::uint32_t>(i), Str(isolate, vec[i]));
        }
        return arr;
    }

    [[nodiscard]] auto FunctionIrToV8(v8::Isolate* isolate, const v8::Local<v8::Context> ctx, const FunctionIr& ir)
            -> v8::Local<v8::Object> {
        const auto o = v8::Object::New(isolate);
        WriteProp(isolate, ctx, o, "scriptName", Str(isolate, ir.scriptName));
        WriteProp(isolate, ctx, o, "arity", v8::Number::New(isolate, ir.arity));
        WriteProp(isolate, ctx, o, "bytecodeSize", v8::Number::New(isolate, ir.bytecodeSize));
        WriteProp(isolate, ctx, o, "isStrict", v8::Boolean::New(isolate, ir.isStrict));
        WriteProp(isolate, ctx, o, "isArrow", v8::Boolean::New(isolate, ir.isArrow));
        WriteProp(isolate, ctx, o, "isAsync", v8::Boolean::New(isolate, ir.isAsync));
        WriteProp(isolate, ctx, o, "isGenerator", v8::Boolean::New(isolate, ir.isGenerator));
        WriteProp(isolate, ctx, o, "isAsyncGenerator", v8::Boolean::New(isolate, ir.isAsyncGenerator));
        WriteProp(isolate, ctx, o, "strings", StringArrayToV8(isolate, ctx, ir.strings));
        WriteProp(isolate, ctx, o, "propReads", StringArrayToV8(isolate, ctx, ir.propReads));
        WriteProp(isolate, ctx, o, "propWrites", StringArrayToV8(isolate, ctx, ir.propWrites));
        WriteProp(isolate, ctx, o, "calls", StringArrayToV8(isolate, ctx, ir.calls));
        const auto nums = v8::Array::New(isolate, static_cast<int>(ir.numbers.size()));
        for (std::size_t i = 0; i < ir.numbers.size(); ++i) {
            (void) nums->CreateDataProperty(
                    ctx, static_cast<std::uint32_t>(i), v8::Number::New(isolate, ir.numbers[i]));
        }
        WriteProp(isolate, ctx, o, "numbers", nums);
        const auto shapes = v8::Array::New(isolate, static_cast<int>(ir.objectShapes.size()));
        for (std::size_t i = 0; i < ir.objectShapes.size(); ++i) {
            (void) shapes->CreateDataProperty(
                    ctx, static_cast<std::uint32_t>(i), StringArrayToV8(isolate, ctx, ir.objectShapes[i]));
        }
        WriteProp(isolate, ctx, o, "objectShapes", shapes);
        return o;
    }

    template <typename T>
    [[nodiscard]] auto MakeWeakExternal(v8::Isolate* isolate, T* payload) -> v8::Local<v8::External> {
        struct WeakBox {
            v8::Global<v8::External> weakExt;
            T*                       data;
        };
        const auto ext = v8::External::New(isolate, payload);
        auto*      box = new WeakBox{};
        box->data      = payload;
        box->weakExt.Reset(isolate, ext);
        box->weakExt.SetWeak(
                box,
                [](const v8::WeakCallbackInfo<WeakBox>& info) {
                    auto* b = info.GetParameter();
                    delete b->data;
                    b->weakExt.Reset();
                    delete b;
                },
                v8::WeakCallbackType::kParameter);
        return ext;
    }

    [[nodiscard]] auto MakeHandleObject(v8::Isolate*                 isolate,
                                        const v8::Local<v8::Context> ctx,
                                        Subsystems::JsHookRuntime*   rt,
                                        const std::uint64_t          id) -> v8::Local<v8::Object> {
        const auto h   = v8::Object::New(isolate);
        const auto ext = MakeWeakExternal(isolate, new HandleData{rt, rt != nullptr ? rt->aliveToken() : nullptr, id});

        WriteProp(isolate, ctx, h, "id", v8::Number::New(isolate, static_cast<double>(id)));
        WriteProp(isolate,
                  ctx,
                  h,
                  "enable",
                  v8::Function::New(
                          ctx,
                          [](const v8::FunctionCallbackInfo<v8::Value>& info) {
                              const auto* d = static_cast<HandleData*>(info.Data().As<v8::External>()->Value());
                              info.GetReturnValue().Set(
                                      d != nullptr && d->isAlive() && d->id != 0 &&
                                      d->runtime->enableResource(info.GetIsolate()->GetCurrentContext(), d->id)
                                              .has_value());
                          },
                          ext)
                          .ToLocalChecked());
        WriteProp(isolate,
                  ctx,
                  h,
                  "disable",
                  v8::Function::New(
                          ctx,
                          [](const v8::FunctionCallbackInfo<v8::Value>& info) {
                              const auto* d = static_cast<HandleData*>(info.Data().As<v8::External>()->Value());
                              info.GetReturnValue().Set(
                                      d != nullptr && d->isAlive() && d->id != 0 &&
                                      d->runtime->disableResource(info.GetIsolate()->GetCurrentContext(), d->id)
                                              .has_value());
                          },
                          ext)
                          .ToLocalChecked());
        WriteProp(isolate,
                  ctx,
                  h,
                  "remove",
                  v8::Function::New(
                          ctx,
                          [](const v8::FunctionCallbackInfo<v8::Value>& info) {
                              auto* d = static_cast<HandleData*>(info.Data().As<v8::External>()->Value());
                              if (d == nullptr || !d->isAlive() || d->id == 0) {
                                  info.GetReturnValue().Set(false);
                                  return;
                              }
                              const bool ok = d->runtime->removeResource(info.GetIsolate()->GetCurrentContext(), d->id)
                                                      .has_value();
                              d->id         = 0;
                              info.GetReturnValue().Set(ok);
                          },
                          ext)
                          .ToLocalChecked());
        h->SetAccessorProperty(v8::String::NewFromUtf8Literal(isolate, "enabled"),
                               v8::Function::New(
                                       ctx,
                                       [](const v8::FunctionCallbackInfo<v8::Value>& info) {
                                           const auto* d =
                                                   static_cast<HandleData*>(info.Data().As<v8::External>()->Value());
                                           info.GetReturnValue().Set(d != nullptr && d->isAlive() && d->id != 0 &&
                                                                     d->runtime->isResourceEnabled(d->id));
                                       },
                                       ext)
                                       .ToLocalChecked());
        return h;
    }

    void ExtractOptions(v8::Isolate*                 isolate,
                        const v8::Local<v8::Context> ctx,
                        const v8::Local<v8::Value>   val,
                        const std::string&           defaultOwner,
                        std::string&                 outOwner,
                        std::int32_t&                outPriority,
                        bool&                        outEnabled,
                        bool&                        outWatch) {
        outOwner    = defaultOwner;
        outPriority = 0;
        outEnabled  = true;
        outWatch    = true;
        if (val.IsEmpty() || !val->IsObject()) {
            return;
        }
        const auto o = val.As<v8::Object>();
        if (const auto v = ReadProp(isolate, ctx, o, "owner"); !v.IsEmpty() && v->IsString()) {
            outOwner = ToStdString(isolate, v);
        }
        if (const auto v = ReadProp(isolate, ctx, o, "priority"); !v.IsEmpty() && v->IsNumber()) {
            outPriority = v->Int32Value(ctx).FromMaybe(0);
        }
        if (const auto v = ReadProp(isolate, ctx, o, "enabled"); !v.IsEmpty() && v->IsBoolean()) {
            outEnabled = v->BooleanValue(isolate);
        }
        if (const auto v = ReadProp(isolate, ctx, o, "watchFutureScripts"); !v.IsEmpty() && v->IsBoolean()) {
            outWatch = v->BooleanValue(isolate);
        }
    }

} // namespace

auto ParseTargetQueryFromV8(v8::Isolate*                 isolate,
                            const v8::Local<v8::Context> ctx,
                            const v8::Local<v8::Value>   val,
                            const int                    depth) -> Expected<TargetQuery> {
    if (depth > 8) {
        return Unexpected(MakeArgError("jsHook target query nesting depth exceeds limit (8)"));
    }
    if (val.IsEmpty() || !val->IsObject() || val->IsFunction()) {
        return Unexpected(MakeArgError("jsHook target query must be an object"));
    }
    const auto  obj = val.As<v8::Object>();
    TargetQuery q{};
    if (const auto v = ReadProp(isolate, ctx, obj, "label"); !v.IsEmpty() && v->IsString()) {
        q.label = ToStdString(isolate, v);
    }
    if (const auto v = ReadProp(isolate, ctx, obj, "script"); !v.IsEmpty() && v->IsString()) {
        q.scriptPattern = ToStdString(isolate, v);
    } else if (const auto v2 = ReadProp(isolate, ctx, obj, "scriptPattern"); !v2.IsEmpty() && v2->IsString()) {
        q.scriptPattern = ToStdString(isolate, v2);
    }
    if (const auto v = ReadProp(isolate, ctx, obj, "arity"); !v.IsEmpty() && v->IsNumber()) {
        q.arity = static_cast<std::uint16_t>(v->Uint32Value(ctx).FromMaybe(0));
    }
    if (const auto v = ReadProp(isolate, ctx, obj, "minArity"); !v.IsEmpty() && v->IsNumber()) {
        q.minArity = static_cast<std::uint16_t>(v->Uint32Value(ctx).FromMaybe(0));
    }
    if (const auto v = ReadProp(isolate, ctx, obj, "maxArity"); !v.IsEmpty() && v->IsNumber()) {
        q.maxArity = static_cast<std::uint16_t>(v->Uint32Value(ctx).FromMaybe(0));
    }
    if (const auto v = ReadProp(isolate, ctx, obj, "isAsync"); !v.IsEmpty() && v->IsBoolean()) {
        q.isAsync = v->BooleanValue(isolate);
    }
    if (const auto v = ReadProp(isolate, ctx, obj, "isGenerator"); !v.IsEmpty() && v->IsBoolean()) {
        q.isGenerator = v->BooleanValue(isolate);
    }
    if (const auto v = ReadProp(isolate, ctx, obj, "isArrow"); !v.IsEmpty() && v->IsBoolean()) {
        q.isArrow = v->BooleanValue(isolate);
    }
    if (const auto v = ReadProp(isolate, ctx, obj, "isStrict"); !v.IsEmpty() && v->IsBoolean()) {
        q.isStrict = v->BooleanValue(isolate);
    }
    q.hasStrings   = ParseStringArray(isolate, ctx, ReadProp(isolate, ctx, obj, "hasStrings"));
    q.readsProps   = ParseStringArray(isolate, ctx, ReadProp(isolate, ctx, obj, "readsProps"));
    q.writesProps  = ParseStringArray(isolate, ctx, ReadProp(isolate, ctx, obj, "writesProps"));
    q.callsMethods = ParseStringArray(isolate, ctx, ReadProp(isolate, ctx, obj, "callsMethods"));
    if (const auto nums = ReadProp(isolate, ctx, obj, "hasNumbers"); !nums.IsEmpty() && nums->IsArray()) {
        const auto arr = nums.As<v8::Array>();
        q.hasNumbers.reserve(arr->Length());
        for (std::uint32_t i = 0; i < arr->Length(); ++i) {
            v8::Local<v8::Value> e;
            if (arr->Get(ctx, i).ToLocal(&e) && e->IsNumber()) {
                q.hasNumbers.push_back(e->NumberValue(ctx).FromMaybe(0.0));
            }
        }
    }
    if (const auto shapes = ReadProp(isolate, ctx, obj, "hasObjectShapes"); !shapes.IsEmpty() && shapes->IsArray()) {
        const auto arr = shapes.As<v8::Array>();
        q.hasObjectShapes.reserve(arr->Length());
        for (std::uint32_t i = 0; i < arr->Length(); ++i) {
            v8::Local<v8::Value> e;
            if (arr->Get(ctx, i).ToLocal(&e) && e->IsArray()) {
                q.hasObjectShapes.push_back(ParseStringArray(isolate, ctx, e));
            }
        }
    }
    q.irPattern = ParseIrPattern(isolate, ctx, ReadProp(isolate, ctx, obj, "irPattern"));
    if (const auto enc = ReadProp(isolate, ctx, obj, "enclosing");
        !enc.IsEmpty() && enc->IsObject() && !enc->IsFunction()) {
        auto sub = ParseTargetQueryFromV8(isolate, ctx, enc, depth + 1);
        if (!sub) {
            return Unexpected(sub.error());
        }
        q.enclosing = std::make_shared<TargetQuery>(std::move(*sub));
    }
    if (const auto kids = ReadProp(isolate, ctx, obj, "hasChildren"); !kids.IsEmpty() && kids->IsArray()) {
        const auto arr = kids.As<v8::Array>();
        q.hasChildren.reserve(arr->Length());
        for (std::uint32_t i = 0; i < arr->Length(); ++i) {
            v8::Local<v8::Value> e;
            if (arr->Get(ctx, i).ToLocal(&e) && e->IsObject() && !e->IsFunction()) {
                auto sub = ParseTargetQueryFromV8(isolate, ctx, e, depth + 1);
                if (!sub) {
                    return Unexpected(sub.error());
                }
                q.hasChildren.push_back(std::move(*sub));
            }
        }
    }
    if (const auto p = ReadProp(isolate, ctx, obj, "policy"); !p.IsEmpty() && p->IsString()) {
        if (const auto s = ToStdString(isolate, p); s == "first")
            q.policy = MatchPolicy::First;
        else if (s == "all")
            q.policy = MatchPolicy::All;
        else
            q.policy = MatchPolicy::Unique;
    }
    return q;
}

auto ParsePatchPlanFromV8(v8::Isolate*                 isolate,
                          const v8::Local<v8::Context> context,
                          const v8::Local<v8::Value>   opsOrPlan,
                          const std::string&           owner,
                          const bool                   enabled) -> Expected<PatchPlan> {
    v8::Local<v8::Array> arr;
    if (!opsOrPlan.IsEmpty() && opsOrPlan->IsArray()) {
        arr = opsOrPlan.As<v8::Array>();
    } else if (!opsOrPlan.IsEmpty() && opsOrPlan->IsObject()) {
        if (const auto v = ReadProp(isolate, context, opsOrPlan.As<v8::Object>(), "ops");
            !v.IsEmpty() && v->IsArray()) {
            arr = v.As<v8::Array>();
        }
    }
    if (arr.IsEmpty() || arr->Length() == 0) {
        return Unexpected(MakeArgError("jsHook.patch expects a non-empty array of patch operations or { ops: [...] }"));
    }

    PatchPlan plan{};
    plan.owner   = owner;
    plan.enabled = enabled;
    plan.ops.reserve(arr->Length());
    for (std::uint32_t i = 0; i < arr->Length(); ++i) {
        v8::Local<v8::Value> elem;
        if (!arr->Get(context, i).ToLocal(&elem) || !elem->IsObject()) {
            continue;
        }
        const auto o    = elem.As<v8::Object>();
        const auto kind = ToStdString(isolate, ReadProp(isolate, context, o, "kind"));
        PatchOp    op{};
        if (const auto oi = ReadProp(isolate, context, o, "opIndex"); !oi.IsEmpty() && oi->IsNumber()) {
            op.opIndex = static_cast<std::size_t>(oi->Uint32Value(context).FromMaybe(0));
        }
        if (const auto occ = ReadProp(isolate, context, o, "occurrence"); !occ.IsEmpty() && occ->IsNumber()) {
            op.occurrence = static_cast<std::size_t>(occ->Uint32Value(context).FromMaybe(0));
        }
        op.pattern = ParseIrPattern(isolate, context, ReadProp(isolate, context, o, "pattern"));

        if (kind == "replaceString") {
            op.kind       = PatchOpKind::ReplaceStringConstant;
            op.matchStr   = ToStdString(isolate, ReadProp(isolate, context, o, "from"));
            op.replaceStr = ToStdString(isolate, ReadProp(isolate, context, o, "to"));
        } else if (kind == "replaceNumber") {
            op.kind         = PatchOpKind::ReplaceNumberConstant;
            const auto from = ReadProp(isolate, context, o, "from");
            const auto to   = ReadProp(isolate, context, o, "to");
            if (from.IsEmpty() || !from->IsNumber() || to.IsEmpty() || !to->IsNumber()) {
                return Unexpected(MakeArgError("replaceNumber requires numeric 'from' and 'to' properties"));
            }
            op.matchNum   = from->NumberValue(context).FromMaybe(0.0);
            op.replaceNum = to->NumberValue(context).FromMaybe(0.0);
        } else if (kind == "forceBranch") {
            op.kind         = PatchOpKind::ForceBranch;
            const auto take = ReadProp(isolate, context, o, "take");
            op.boolParam    = !take.IsEmpty() && take->BooleanValue(isolate);
        } else if (kind == "invertBranch") {
            op.kind = PatchOpKind::InvertBranch;
        } else if (kind == "flipBoolean") {
            op.kind = PatchOpKind::FlipBooleanLiteral;
        } else if (kind == "nopRange") {
            op.kind = PatchOpKind::NopRange;
        } else if (kind == "detourCall") {
            op.kind          = PatchOpKind::DetourCallSite;
            op.matchStr      = ToStdString(isolate, ReadProp(isolate, context, o, "callee"));
            const auto fnVal = ReadProp(isolate, context, o, "detour");
            if (fnVal.IsEmpty() || !fnVal->IsFunction()) {
                return Unexpected(MakeArgError("detourCall requires a detour function"));
            }
            op.jsCallDetour = fnVal.As<v8::Function>();
        } else if (kind == "probe") {
            op.kind          = PatchOpKind::InsertProbe;
            const auto fnVal = ReadProp(isolate, context, o, "callback");
            if (fnVal.IsEmpty() || !fnVal->IsFunction()) {
                return Unexpected(MakeArgError("probe requires a callback function"));
            }
            op.jsProbeCallback = fnVal.As<v8::Function>();
        } else {
            return Unexpected(MakeArgError("Unknown jsHook patch op kind: " + kind));
        }
        plan.ops.push_back(std::move(op));
    }
    return plan;
}

auto TargetQueryToV8(v8::Isolate* isolate, const v8::Local<v8::Context> ctx, const TargetQuery& q)
        -> v8::Local<v8::Object> {
    const auto o = v8::Object::New(isolate);
    if (!q.scriptPattern.empty())
        WriteProp(isolate, ctx, o, "script", Str(isolate, q.scriptPattern));
    if (q.arity)
        WriteProp(isolate, ctx, o, "arity", v8::Number::New(isolate, *q.arity));
    if (q.isAsync)
        WriteProp(isolate, ctx, o, "isAsync", v8::Boolean::New(isolate, *q.isAsync));
    if (q.isGenerator)
        WriteProp(isolate, ctx, o, "isGenerator", v8::Boolean::New(isolate, *q.isGenerator));
    if (!q.hasStrings.empty())
        WriteProp(isolate, ctx, o, "hasStrings", StringArrayToV8(isolate, ctx, q.hasStrings));
    if (!q.readsProps.empty())
        WriteProp(isolate, ctx, o, "readsProps", StringArrayToV8(isolate, ctx, q.readsProps));
    if (!q.writesProps.empty())
        WriteProp(isolate, ctx, o, "writesProps", StringArrayToV8(isolate, ctx, q.writesProps));
    if (!q.callsMethods.empty())
        WriteProp(isolate, ctx, o, "callsMethods", StringArrayToV8(isolate, ctx, q.callsMethods));
    if (!q.irPattern.empty()) {
        const auto pat = v8::Array::New(isolate, static_cast<int>(q.irPattern.size()));
        for (std::size_t i = 0; i < q.irPattern.size(); ++i) {
            const auto& st = q.irPattern[i];
            const auto  so = v8::Object::New(isolate);
            if (st.isWildcardGap) {
                WriteProp(isolate, ctx, so, "wildcard", v8::Boolean::New(isolate, true));
                WriteProp(isolate, ctx, so, "minSkip", v8::Number::New(isolate, st.minSkip));
                WriteProp(isolate, ctx, so, "maxSkip", v8::Number::New(isolate, st.maxSkip));
            } else {
                WriteProp(isolate, ctx, so, "kind", Str(isolate, IgnitionIrLifter::irKindName(st.kind)));
                if (!st.strArg.empty())
                    WriteProp(isolate, ctx, so, "str", Str(isolate, st.strArg));
                if (st.numArg)
                    WriteProp(isolate, ctx, so, "num", v8::Number::New(isolate, *st.numArg));
                if (st.arity >= 0)
                    WriteProp(isolate, ctx, so, "arity", v8::Number::New(isolate, st.arity));
            }
            (void) pat->CreateDataProperty(ctx, static_cast<std::uint32_t>(i), so);
        }
        WriteProp(isolate, ctx, o, "irPattern", pat);
    }
    return o;
}

auto CreateJsHookV8Object(v8::Isolate*                 isolate,
                          const v8::Local<v8::Context> context,
                          Subsystems::JsHookRuntime*   runtime,
                          const std::string_view       defaultOwner) -> v8::MaybeLocal<v8::Object> {
    if (isolate == nullptr || context.IsEmpty() || runtime == nullptr) {
        return {};
    }
    const auto obj = v8::Object::New(isolate);
    const auto ext =
            MakeWeakExternal(isolate, new GlueContext{runtime, runtime->aliveToken(), std::string(defaultOwner)});

    auto bindFn = [&]<std::size_t N>(const char (&name)[N], v8::FunctionCallback cb) {
        if (v8::Local<v8::Function> fn; v8::Function::New(context, cb, ext).ToLocal(&fn)) {
            WriteProp(isolate, context, obj, name, fn);
        }
    };

    bindFn("status", [](const v8::FunctionCallbackInfo<v8::Value>& info) {
        auto*      iso = info.GetIsolate();
        const auto ctx = iso->GetCurrentContext();
        auto*      g   = static_cast<GlueContext*>(info.Data().As<v8::External>()->Value());
        const auto [ready,
                    compilerHooked,
                    completeSizeTable,
                    calibratedSemantics,
                    trackedScripts,
                    hookedSfis,
                    activeDetours,
                    activePatches,
                    activeWatches,
                    abiSummary] =
                (g != nullptr && g->isAlive()) ? g->runtime->status() : Subsystems::JsHookRuntimeStatus{};
        const auto o = v8::Object::New(iso);
        WriteProp(iso, ctx, o, "ready", v8::Boolean::New(iso, ready));
        WriteProp(iso, ctx, o, "compilerHooked", v8::Boolean::New(iso, compilerHooked));
        WriteProp(iso, ctx, o, "completeSizeTable", v8::Boolean::New(iso, completeSizeTable));
        WriteProp(iso, ctx, o, "calibratedSemantics", v8::Number::New(iso, static_cast<double>(calibratedSemantics)));
        WriteProp(iso, ctx, o, "trackedScripts", v8::Number::New(iso, static_cast<double>(trackedScripts)));
        WriteProp(iso, ctx, o, "hookedSfis", v8::Number::New(iso, static_cast<double>(hookedSfis)));
        WriteProp(iso, ctx, o, "activeDetours", v8::Number::New(iso, static_cast<double>(activeDetours)));
        WriteProp(iso, ctx, o, "activePatches", v8::Number::New(iso, static_cast<double>(activePatches)));
        WriteProp(iso, ctx, o, "activeWatches", v8::Number::New(iso, static_cast<double>(activeWatches)));
        WriteProp(iso, ctx, o, "abiSummary", Str(iso, abiSummary));
        info.GetReturnValue().Set(o);
    });

    bindFn("discoverScripts", [](const v8::FunctionCallbackInfo<v8::Value>& info) {
        auto* iso = info.GetIsolate();
        auto* g   = static_cast<GlueContext*>(info.Data().As<v8::External>()->Value());
        info.GetReturnValue().Set((g != nullptr && g->isAlive())
                                          ? static_cast<double>(g->runtime->discoverScripts(iso->GetCurrentContext()))
                                          : 0.0);
    });

    bindFn("inline", [](const v8::FunctionCallbackInfo<v8::Value>& info) {
        auto* iso = info.GetIsolate();
        auto  ctx = iso->GetCurrentContext();
        auto* g   = static_cast<GlueContext*>(info.Data().As<v8::External>()->Value());
        if (g == nullptr || !g->isAlive()) {
            ThrowErr(iso, "JsHookRuntime is not attached");
            return;
        }
        if (info.Length() < 2 || !info[1]->IsFunction()) {
            ThrowErr(iso, "jsHook.inline(target, detour, options?) requires a detour function");
            return;
        }
        std::string  owner;
        std::int32_t priority = 0;
        bool         enabled  = true;
        bool         watch    = true;
        ExtractOptions(iso,
                       ctx,
                       info.Length() >= 3 ? info[2] : v8::Local<v8::Value>{},
                       g->defaultOwner,
                       owner,
                       priority,
                       enabled,
                       watch);

        DetourSpec spec{};
        spec.owner    = std::move(owner);
        spec.priority = priority;
        spec.enabled  = enabled;
        spec.jsDetour = info[1].As<v8::Function>();

        Expected<std::uint64_t> res = Unexpected(MakeArgError("Invalid target"));
        if (info[0]->IsFunction()) {
            res = g->runtime->createInlineHook(ctx, info[0].As<v8::Function>(), spec);
        } else {
            auto q = ParseTargetQueryFromV8(iso, ctx, info[0]);
            if (!q) {
                ThrowErr(iso, q.error().message);
                return;
            }
            res = g->runtime->createInlineHook(ctx, *q, spec, watch);
        }
        if (!res) {
            ThrowErr(iso, res.error().message);
            return;
        }
        info.GetReturnValue().Set(MakeHandleObject(iso, ctx, g->runtime, *res));
    });

    bindFn("inlineBatch", [](const v8::FunctionCallbackInfo<v8::Value>& info) {
        auto* iso = info.GetIsolate();
        auto  ctx = iso->GetCurrentContext();
        auto* g   = static_cast<GlueContext*>(info.Data().As<v8::External>()->Value());
        if (g == nullptr || !g->isAlive()) {
            ThrowErr(iso, "JsHookRuntime is not attached");
            return;
        }
        if (info.Length() < 1 || !info[0]->IsArray()) {
            ThrowErr(iso, "jsHook.inlineBatch(specs) requires an array of { target, detour, options? }");
            return;
        }
        const auto                                                     arr = info[0].As<v8::Array>();
        const auto                                                     len = arr->Length();
        std::vector<Subsystems::JsHookRuntime::BatchInlineHookRequest> reqs;
        reqs.reserve(len);
        for (std::uint32_t i = 0; i < len; ++i) {
            v8::Local<v8::Value> elem;
            if (!arr->Get(ctx, i).ToLocal(&elem) || !elem->IsObject()) {
                ThrowErr(iso, "jsHook.inlineBatch: each entry must be an object");
                return;
            }
            const auto o         = elem.As<v8::Object>();
            const auto targetVal = ReadProp(iso, ctx, o, "target");
            const auto detourVal = ReadProp(iso, ctx, o, "detour");
            const auto optsVal   = ReadProp(iso, ctx, o, "options");
            if (detourVal.IsEmpty() || !detourVal->IsFunction()) {
                ThrowErr(iso, "jsHook.inlineBatch: each entry requires a detour function");
                return;
            }
            auto q = ParseTargetQueryFromV8(iso, ctx, targetVal);
            if (!q) {
                ThrowErr(iso, q.error().message);
                return;
            }
            std::string  owner;
            std::int32_t priority = 0;
            bool         enabled  = true;
            bool         watch    = true;
            ExtractOptions(iso, ctx, optsVal, g->defaultOwner, owner, priority, enabled, watch);

            Subsystems::JsHookRuntime::BatchInlineHookRequest req{};
            req.query              = std::move(*q);
            req.spec.owner         = std::move(owner);
            req.spec.priority      = priority;
            req.spec.enabled       = enabled;
            req.spec.jsDetour      = detourVal.As<v8::Function>();
            req.watchFutureScripts = watch;
            reqs.push_back(std::move(req));
        }

        auto res = g->runtime->createInlineHooksBatch(ctx, reqs);
        if (!res) {
            ThrowErr(iso, res.error().message);
            return;
        }
        const auto out = v8::Array::New(iso, static_cast<int>(res->size()));
        for (std::size_t i = 0; i < res->size(); ++i) {
            (void) out->CreateDataProperty(
                    ctx, static_cast<std::uint32_t>(i), MakeHandleObject(iso, ctx, g->runtime, (*res)[i]));
        }
        info.GetReturnValue().Set(out);
    });

    bindFn("patch", [](const v8::FunctionCallbackInfo<v8::Value>& info) {
        auto* iso = info.GetIsolate();
        auto  ctx = iso->GetCurrentContext();
        auto* g   = static_cast<GlueContext*>(info.Data().As<v8::External>()->Value());
        if (g == nullptr || !g->isAlive()) {
            ThrowErr(iso, "JsHookRuntime is not attached");
            return;
        }
        if (info.Length() < 2) {
            ThrowErr(iso, "jsHook.patch(target, ops, options?) requires target and patch ops");
            return;
        }
        std::string  owner;
        std::int32_t priority = 0;
        bool         enabled  = true;
        bool         watch    = true;
        ExtractOptions(iso,
                       ctx,
                       info.Length() >= 3 ? info[2] : v8::Local<v8::Value>{},
                       g->defaultOwner,
                       owner,
                       priority,
                       enabled,
                       watch);

        auto plan = ParsePatchPlanFromV8(iso, ctx, info[1], owner, enabled);
        if (!plan) {
            ThrowErr(iso, plan.error().message);
            return;
        }

        Expected<std::uint64_t> res = Unexpected(MakeArgError("Invalid target"));
        if (info[0]->IsFunction()) {
            res = g->runtime->createBytecodePatch(ctx, info[0].As<v8::Function>(), *plan);
        } else {
            auto q = ParseTargetQueryFromV8(iso, ctx, info[0]);
            if (!q) {
                ThrowErr(iso, q.error().message);
                return;
            }
            res = g->runtime->createBytecodePatch(ctx, *q, *plan, watch);
        }
        if (!res) {
            ThrowErr(iso, res.error().message);
            return;
        }
        info.GetReturnValue().Set(MakeHandleObject(iso, ctx, g->runtime, *res));
    });

    bindFn("search", [](const v8::FunctionCallbackInfo<v8::Value>& info) {
        auto*      iso = info.GetIsolate();
        const auto ctx = iso->GetCurrentContext();
        auto*      g   = static_cast<GlueContext*>(info.Data().As<v8::External>()->Value());
        if (g == nullptr || !g->isAlive()) {
            ThrowErr(iso, "JsHookRuntime is not attached");
            return;
        }
        auto q = info.Length() >= 1 ? ParseTargetQueryFromV8(iso, ctx, info[0])
                                    : Unexpected(MakeArgError("jsHook.search(query) requires a query object"));
        if (!q) {
            ThrowErr(iso, q.error().message);
            return;
        }
        auto res = g->runtime->search(ctx, *q);
        if (!res) {
            ThrowErr(iso, res.error().message);
            return;
        }
        const auto arr = v8::Array::New(iso, static_cast<int>(res->size()));
        for (std::size_t i = 0; i < res->size(); ++i) {
            (void) arr->CreateDataProperty(ctx, static_cast<std::uint32_t>(i), FunctionIrToV8(iso, ctx, (*res)[i]));
        }
        info.GetReturnValue().Set(arr);
    });

    bindFn("inspect", [](const v8::FunctionCallbackInfo<v8::Value>& info) {
        auto* iso = info.GetIsolate();
        auto  ctx = iso->GetCurrentContext();
        auto* g   = static_cast<GlueContext*>(info.Data().As<v8::External>()->Value());
        if (g == nullptr || !g->isAlive()) {
            ThrowErr(iso, "JsHookRuntime is not attached");
            return;
        }
        if (info.Length() < 1) {
            ThrowErr(iso, "jsHook.inspect(target) requires a Function or query object");
            return;
        }
        Expected<InspectReport> rep = Unexpected(MakeArgError("Invalid target"));
        if (info[0]->IsFunction()) {
            rep = g->runtime->inspectFunction(ctx, info[0].As<v8::Function>());
        } else {
            auto q = ParseTargetQueryFromV8(iso, ctx, info[0]);
            if (!q) {
                ThrowErr(iso, q.error().message);
                return;
            }
            rep = g->runtime->inspectQuery(ctx, *q);
        }
        if (!rep) {
            ThrowErr(iso, rep.error().message);
            return;
        }
        const auto o = v8::Object::New(iso);
        WriteProp(iso, ctx, o, "irText", Str(iso, rep->irText));
        WriteProp(iso, ctx, o, "info", FunctionIrToV8(iso, ctx, rep->ir));
        WriteProp(iso, ctx, o, "suggestedSignature", TargetQueryToV8(iso, ctx, rep->suggestedSignature));
        WriteProp(iso, ctx, o, "corpusSize", v8::Number::New(iso, static_cast<double>(rep->corpusSize)));
        WriteProp(iso, ctx, o, "signatureIsUnique", v8::Boolean::New(iso, rep->signatureIsUnique));
        info.GetReturnValue().Set(o);
    });

    bindFn("enable", [](const v8::FunctionCallbackInfo<v8::Value>& info) {
        auto*       iso = info.GetIsolate();
        const auto* g   = static_cast<GlueContext*>(info.Data().As<v8::External>()->Value());
        const auto  id =
                info.Length() >= 1
                        ? static_cast<std::uint64_t>(info[0]->NumberValue(iso->GetCurrentContext()).FromMaybe(0.0))
                        : 0;
        info.GetReturnValue().Set(g != nullptr && g->isAlive() && id != 0 &&
                                  g->runtime->enableResource(iso->GetCurrentContext(), id).has_value());
    });

    bindFn("disable", [](const v8::FunctionCallbackInfo<v8::Value>& info) {
        auto*       iso = info.GetIsolate();
        const auto* g   = static_cast<GlueContext*>(info.Data().As<v8::External>()->Value());
        const auto  id =
                info.Length() >= 1
                        ? static_cast<std::uint64_t>(info[0]->NumberValue(iso->GetCurrentContext()).FromMaybe(0.0))
                        : 0;
        info.GetReturnValue().Set(g != nullptr && g->isAlive() && id != 0 &&
                                  g->runtime->disableResource(iso->GetCurrentContext(), id).has_value());
    });

    bindFn("remove", [](const v8::FunctionCallbackInfo<v8::Value>& info) {
        auto*       iso = info.GetIsolate();
        const auto* g   = static_cast<GlueContext*>(info.Data().As<v8::External>()->Value());
        const auto  id =
                info.Length() >= 1
                        ? static_cast<std::uint64_t>(info[0]->NumberValue(iso->GetCurrentContext()).FromMaybe(0.0))
                        : 0;
        info.GetReturnValue().Set(g != nullptr && g->isAlive() && id != 0 &&
                                  g->runtime->removeResource(iso->GetCurrentContext(), id).has_value());
    });

    bindFn("isEnabled", [](const v8::FunctionCallbackInfo<v8::Value>& info) {
        auto*       iso = info.GetIsolate();
        const auto* g   = static_cast<GlueContext*>(info.Data().As<v8::External>()->Value());
        const auto  id =
                info.Length() >= 1
                        ? static_cast<std::uint64_t>(info[0]->NumberValue(iso->GetCurrentContext()).FromMaybe(0.0))
                        : 0;
        info.GetReturnValue().Set(g != nullptr && g->isAlive() && id != 0 && g->runtime->isResourceEnabled(id));
    });

    bindFn("clearOwner", [](const v8::FunctionCallbackInfo<v8::Value>& info) {
        auto*       iso = info.GetIsolate();
        const auto* g   = static_cast<GlueContext*>(info.Data().As<v8::External>()->Value());
        if (g != nullptr && g->isAlive() && info.Length() >= 1 && info[0]->IsString()) {
            g->runtime->clearPluginResources(iso->GetCurrentContext(), ToStdString(iso, info[0]));
        }
    });

    return obj;
}

} // namespace CloverNT::Core::JsHook
