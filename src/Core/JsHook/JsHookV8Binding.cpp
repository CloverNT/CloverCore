#include <CloverNT/Core/JsHook/JsHookV8Binding.hpp>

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

    struct BindingContext {
        Subsystems::JsHookRuntime*         runtime{nullptr};
        std::shared_ptr<std::atomic<bool>> alive;
        std::string                        defaultOwner;

        [[nodiscard]] bool isAlive() const noexcept {
            return runtime != nullptr && alive && alive->load(std::memory_order_acquire) && runtime->isReady();
        }
    };

    struct HandleBinding {
        Subsystems::JsHookRuntime*         runtime{nullptr};
        std::shared_ptr<std::atomic<bool>> alive;
        std::uint64_t                      id{0};

        [[nodiscard]] bool isAlive() const noexcept {
            return runtime != nullptr && alive && alive->load(std::memory_order_acquire) && runtime->isReady();
        }
    };

    [[nodiscard]] auto MakeArgumentError(std::string message) -> Error {
        return Error{
                ErrorCategory::System, static_cast<std::int32_t>(CommonErrorCode::InvalidArgument), std::move(message)};
    }

    [[nodiscard]] auto ToV8String(v8::Isolate* isolate, const std::string_view text) -> v8::Local<v8::String> {
        return v8::String::NewFromUtf8(isolate, text.data(), v8::NewStringType::kNormal, static_cast<int>(text.size()))
                .ToLocalChecked();
    }

    [[nodiscard]] auto ToStdString(v8::Isolate* isolate, const v8::Local<v8::Value> value) -> std::string {
        if (value.IsEmpty() || value->IsNullOrUndefined()) {
            return {};
        }
        const v8::String::Utf8Value utf8(isolate, value);
        return *utf8 ? std::string(*utf8, utf8.length()) : std::string{};
    }

    template <std::size_t N>
    [[nodiscard]] auto ReadProperty(v8::Isolate*                 isolate,
                                    const v8::Local<v8::Context> context,
                                    const v8::Local<v8::Object>  object,
                                    const char (&key)[N]) -> v8::Local<v8::Value> {
        v8::Local<v8::Value> out;
        if (object.IsEmpty() || !object->Get(context, v8::String::NewFromUtf8Literal(isolate, key)).ToLocal(&out)) {
            return {};
        }
        return out;
    }

    template <std::size_t N>
    void WriteProperty(v8::Isolate*                 isolate,
                       const v8::Local<v8::Context> context,
                       const v8::Local<v8::Object>  object,
                       const char (&key)[N],
                       const v8::Local<v8::Value> value) {
        (void) object->CreateDataProperty(context, v8::String::NewFromUtf8Literal(isolate, key), value);
    }

    void ThrowError(v8::Isolate* isolate, const std::string_view message) {
        isolate->ThrowException(v8::Exception::Error(ToV8String(isolate, message)));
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
        for (const auto& [key, kind]: kMap) {
            if (key.size() == name.size() && key[0] == firstUp && key.substr(1) == tail) {
                return kind;
            }
        }
        return IrKind::Any;
    }

    [[nodiscard]] auto ParseStringArray(v8::Isolate*                 isolate,
                                        const v8::Local<v8::Context> context,
                                        const v8::Local<v8::Value>   value) -> std::vector<std::string> {
        std::vector<std::string> out;
        if (value.IsEmpty() || !value->IsArray()) {
            return out;
        }
        const auto array = value.As<v8::Array>();
        out.reserve(array->Length());
        for (std::uint32_t i = 0; i < array->Length(); ++i) {
            v8::Local<v8::Value> elem;
            if (array->Get(context, i).ToLocal(&elem) && elem->IsString()) {
                out.push_back(ToStdString(isolate, elem));
            }
        }
        return out;
    }

    [[nodiscard]] auto ParseIrPattern(v8::Isolate*                 isolate,
                                      const v8::Local<v8::Context> context,
                                      const v8::Local<v8::Value>   value) -> std::vector<IrPatternStep> {
        std::vector<IrPatternStep> steps;
        if (value.IsEmpty() || !value->IsArray()) {
            return steps;
        }
        const auto array = value.As<v8::Array>();
        steps.reserve(array->Length());
        for (std::uint32_t i = 0; i < array->Length(); ++i) {
            v8::Local<v8::Value> elem;
            if (!array->Get(context, i).ToLocal(&elem) || !elem->IsObject()) {
                continue;
            }
            const auto    object = elem.As<v8::Object>();
            IrPatternStep step{};
            if (const auto wc = ReadProperty(isolate, context, object, "wildcard");
                !wc.IsEmpty() && wc->BooleanValue(isolate)) {
                step.isWildcardGap = true;
                const auto minVal  = ReadProperty(isolate, context, object, "minSkip");
                const auto maxVal  = ReadProperty(isolate, context, object, "maxSkip");
                step.minSkip = !minVal.IsEmpty() && minVal->IsNumber() ? minVal->Uint32Value(context).FromMaybe(0) : 0;
                step.maxSkip =
                        !maxVal.IsEmpty() && maxVal->IsNumber() ? maxVal->Uint32Value(context).FromMaybe(12) : 12;
            } else {
                if (const auto kind = ReadProperty(isolate, context, object, "kind");
                    !kind.IsEmpty() && kind->IsString()) {
                    step.kind = ParseIrKind(ToStdString(isolate, kind));
                }
                if (const auto str = ReadProperty(isolate, context, object, "str"); !str.IsEmpty() && str->IsString()) {
                    step.strArg = ToStdString(isolate, str);
                } else if (const auto strArg = ReadProperty(isolate, context, object, "strArg");
                           !strArg.IsEmpty() && strArg->IsString()) {
                    step.strArg = ToStdString(isolate, strArg);
                }
                if (const auto num = ReadProperty(isolate, context, object, "num"); !num.IsEmpty() && num->IsNumber()) {
                    step.numArg = num->NumberValue(context).FromMaybe(0.0);
                }
                if (const auto arity = ReadProperty(isolate, context, object, "arity");
                    !arity.IsEmpty() && arity->IsNumber()) {
                    step.arity = arity->Int32Value(context).FromMaybe(-1);
                }
            }
            steps.push_back(std::move(step));
        }
        return steps;
    }

    [[nodiscard]] auto StringArrayToV8(v8::Isolate*                    isolate,
                                       const v8::Local<v8::Context>    context,
                                       const std::vector<std::string>& items) -> v8::Local<v8::Array> {
        const auto array = v8::Array::New(isolate, static_cast<int>(items.size()));
        for (std::size_t i = 0; i < items.size(); ++i) {
            (void) array->CreateDataProperty(context, static_cast<std::uint32_t>(i), ToV8String(isolate, items[i]));
        }
        return array;
    }

    [[nodiscard]] auto FunctionIrToV8(v8::Isolate* isolate, const v8::Local<v8::Context> context, const FunctionIr& ir)
            -> v8::Local<v8::Object> {
        const auto object = v8::Object::New(isolate);
        WriteProperty(isolate, context, object, "scriptName", ToV8String(isolate, ir.scriptName));
        WriteProperty(isolate, context, object, "arity", v8::Number::New(isolate, ir.arity));
        WriteProperty(isolate, context, object, "bytecodeSize", v8::Number::New(isolate, ir.bytecodeSize));
        WriteProperty(isolate, context, object, "isStrict", v8::Boolean::New(isolate, ir.isStrict));
        WriteProperty(isolate, context, object, "isArrow", v8::Boolean::New(isolate, ir.isArrow));
        WriteProperty(isolate, context, object, "isAsync", v8::Boolean::New(isolate, ir.isAsync));
        WriteProperty(isolate, context, object, "isGenerator", v8::Boolean::New(isolate, ir.isGenerator));
        WriteProperty(isolate, context, object, "isAsyncGenerator", v8::Boolean::New(isolate, ir.isAsyncGenerator));
        WriteProperty(isolate, context, object, "strings", StringArrayToV8(isolate, context, ir.strings));
        WriteProperty(isolate, context, object, "propReads", StringArrayToV8(isolate, context, ir.propReads));
        WriteProperty(isolate, context, object, "propWrites", StringArrayToV8(isolate, context, ir.propWrites));
        WriteProperty(isolate, context, object, "calls", StringArrayToV8(isolate, context, ir.calls));
        const auto numbers = v8::Array::New(isolate, static_cast<int>(ir.numbers.size()));
        for (std::size_t i = 0; i < ir.numbers.size(); ++i) {
            (void) numbers->CreateDataProperty(
                    context, static_cast<std::uint32_t>(i), v8::Number::New(isolate, ir.numbers[i]));
        }
        WriteProperty(isolate, context, object, "numbers", numbers);
        const auto shapes = v8::Array::New(isolate, static_cast<int>(ir.objectShapes.size()));
        for (std::size_t i = 0; i < ir.objectShapes.size(); ++i) {
            (void) shapes->CreateDataProperty(
                    context, static_cast<std::uint32_t>(i), StringArrayToV8(isolate, context, ir.objectShapes[i]));
        }
        WriteProperty(isolate, context, object, "objectShapes", shapes);
        return object;
    }

    template <typename T>
    [[nodiscard]] auto CreateWeakExternal(v8::Isolate* isolate, T* payload) -> v8::Local<v8::External> {
        struct WeakBox {
            v8::Global<v8::External> weakExternal;
            T*                       data;
        };
        const auto external = v8::External::New(isolate, payload);
        auto*      box      = new WeakBox{};
        box->data           = payload;
        box->weakExternal.Reset(isolate, external);
        box->weakExternal.SetWeak(
                box,
                [](const v8::WeakCallbackInfo<WeakBox>& info) {
                    auto* b = info.GetParameter();
                    delete b->data;
                    b->weakExternal.Reset();
                    delete b;
                },
                v8::WeakCallbackType::kParameter);
        return external;
    }

    [[nodiscard]] auto CreateHandleObject(v8::Isolate*                 isolate,
                                          const v8::Local<v8::Context> context,
                                          Subsystems::JsHookRuntime*   runtime,
                                          const std::uint64_t          id) -> v8::Local<v8::Object> {
        const auto handle = v8::Object::New(isolate);
        const auto ext    = CreateWeakExternal(
                isolate, new HandleBinding{runtime, runtime != nullptr ? runtime->aliveToken() : nullptr, id});

        WriteProperty(isolate, context, handle, "id", v8::Number::New(isolate, static_cast<double>(id)));
        WriteProperty(
                isolate,
                context,
                handle,
                "enable",
                v8::Function::New(
                        context,
                        [](const v8::FunctionCallbackInfo<v8::Value>& info) {
                            const auto* data = static_cast<HandleBinding*>(info.Data().As<v8::External>()->Value());
                            info.GetReturnValue().Set(
                                    data != nullptr && data->isAlive() && data->id != 0 &&
                                    data->runtime->enableResource(info.GetIsolate()->GetCurrentContext(), data->id)
                                            .has_value());
                        },
                        ext)
                        .ToLocalChecked());
        WriteProperty(
                isolate,
                context,
                handle,
                "disable",
                v8::Function::New(
                        context,
                        [](const v8::FunctionCallbackInfo<v8::Value>& info) {
                            const auto* data = static_cast<HandleBinding*>(info.Data().As<v8::External>()->Value());
                            info.GetReturnValue().Set(
                                    data != nullptr && data->isAlive() && data->id != 0 &&
                                    data->runtime->disableResource(info.GetIsolate()->GetCurrentContext(), data->id)
                                            .has_value());
                        },
                        ext)
                        .ToLocalChecked());
        WriteProperty(isolate,
                      context,
                      handle,
                      "remove",
                      v8::Function::New(
                              context,
                              [](const v8::FunctionCallbackInfo<v8::Value>& info) {
                                  auto* data = static_cast<HandleBinding*>(info.Data().As<v8::External>()->Value());
                                  if (data == nullptr || !data->isAlive() || data->id == 0) {
                                      info.GetReturnValue().Set(false);
                                      return;
                                  }
                                  const bool ok =
                                          data->runtime
                                                  ->removeResource(info.GetIsolate()->GetCurrentContext(), data->id)
                                                  .has_value();
                                  data->id = 0;
                                  info.GetReturnValue().Set(ok);
                              },
                              ext)
                              .ToLocalChecked());
        handle->SetAccessorProperty(
                v8::String::NewFromUtf8Literal(isolate, "enabled"),
                v8::Function::New(
                        context,
                        [](const v8::FunctionCallbackInfo<v8::Value>& info) {
                            const auto* data = static_cast<HandleBinding*>(info.Data().As<v8::External>()->Value());
                            info.GetReturnValue().Set(data != nullptr && data->isAlive() && data->id != 0 &&
                                                      data->runtime->isResourceEnabled(data->id));
                        },
                        ext)
                        .ToLocalChecked());
        return handle;
    }

    void ExtractOptions(v8::Isolate*                 isolate,
                        const v8::Local<v8::Context> context,
                        const v8::Local<v8::Value>   value,
                        const std::string&           defaultOwner,
                        std::string&                 outOwner,
                        std::int32_t&                outPriority,
                        bool&                        outEnabled,
                        bool&                        outWatch) {
        outOwner    = defaultOwner;
        outPriority = 0;
        outEnabled  = true;
        outWatch    = true;
        if (value.IsEmpty() || !value->IsObject()) {
            return;
        }
        const auto object = value.As<v8::Object>();
        if (const auto prop = ReadProperty(isolate, context, object, "owner"); !prop.IsEmpty() && prop->IsString()) {
            outOwner = ToStdString(isolate, prop);
        }
        if (const auto prop = ReadProperty(isolate, context, object, "priority"); !prop.IsEmpty() && prop->IsNumber()) {
            outPriority = prop->Int32Value(context).FromMaybe(0);
        }
        if (const auto prop = ReadProperty(isolate, context, object, "enabled"); !prop.IsEmpty() && prop->IsBoolean()) {
            outEnabled = prop->BooleanValue(isolate);
        }
        if (const auto prop = ReadProperty(isolate, context, object, "watchFutureScripts");
            !prop.IsEmpty() && prop->IsBoolean()) {
            outWatch = prop->BooleanValue(isolate);
        }
    }

} // namespace

auto ParseTargetQueryFromV8(v8::Isolate*                 isolate,
                            const v8::Local<v8::Context> context,
                            const v8::Local<v8::Value>   value,
                            const int                    depth) -> Expected<TargetQuery> {
    if (depth > 8) {
        return Unexpected(MakeArgumentError("jsHook target query nesting depth exceeds limit (8)"));
    }
    if (value.IsEmpty() || !value->IsObject() || value->IsFunction()) {
        return Unexpected(MakeArgumentError("jsHook target query must be an object"));
    }
    const auto  object = value.As<v8::Object>();
    TargetQuery query{};
    if (const auto prop = ReadProperty(isolate, context, object, "label"); !prop.IsEmpty() && prop->IsString()) {
        query.label = ToStdString(isolate, prop);
    }
    if (const auto prop = ReadProperty(isolate, context, object, "script"); !prop.IsEmpty() && prop->IsString()) {
        query.scriptPattern = ToStdString(isolate, prop);
    } else if (const auto alt = ReadProperty(isolate, context, object, "scriptPattern");
               !alt.IsEmpty() && alt->IsString()) {
        query.scriptPattern = ToStdString(isolate, alt);
    }
    if (const auto prop = ReadProperty(isolate, context, object, "arity"); !prop.IsEmpty() && prop->IsNumber()) {
        query.arity = static_cast<std::uint16_t>(prop->Uint32Value(context).FromMaybe(0));
    }
    if (const auto prop = ReadProperty(isolate, context, object, "minArity"); !prop.IsEmpty() && prop->IsNumber()) {
        query.minArity = static_cast<std::uint16_t>(prop->Uint32Value(context).FromMaybe(0));
    }
    if (const auto prop = ReadProperty(isolate, context, object, "maxArity"); !prop.IsEmpty() && prop->IsNumber()) {
        query.maxArity = static_cast<std::uint16_t>(prop->Uint32Value(context).FromMaybe(0));
    }
    if (const auto prop = ReadProperty(isolate, context, object, "isAsync"); !prop.IsEmpty() && prop->IsBoolean()) {
        query.isAsync = prop->BooleanValue(isolate);
    }
    if (const auto prop = ReadProperty(isolate, context, object, "isGenerator"); !prop.IsEmpty() && prop->IsBoolean()) {
        query.isGenerator = prop->BooleanValue(isolate);
    }
    if (const auto prop = ReadProperty(isolate, context, object, "isArrow"); !prop.IsEmpty() && prop->IsBoolean()) {
        query.isArrow = prop->BooleanValue(isolate);
    }
    if (const auto prop = ReadProperty(isolate, context, object, "isStrict"); !prop.IsEmpty() && prop->IsBoolean()) {
        query.isStrict = prop->BooleanValue(isolate);
    }
    query.hasStrings   = ParseStringArray(isolate, context, ReadProperty(isolate, context, object, "hasStrings"));
    query.readsProps   = ParseStringArray(isolate, context, ReadProperty(isolate, context, object, "readsProps"));
    query.writesProps  = ParseStringArray(isolate, context, ReadProperty(isolate, context, object, "writesProps"));
    query.callsMethods = ParseStringArray(isolate, context, ReadProperty(isolate, context, object, "callsMethods"));
    if (const auto numbers = ReadProperty(isolate, context, object, "hasNumbers");
        !numbers.IsEmpty() && numbers->IsArray()) {
        const auto array = numbers.As<v8::Array>();
        query.hasNumbers.reserve(array->Length());
        for (std::uint32_t i = 0; i < array->Length(); ++i) {
            v8::Local<v8::Value> elem;
            if (array->Get(context, i).ToLocal(&elem) && elem->IsNumber()) {
                query.hasNumbers.push_back(elem->NumberValue(context).FromMaybe(0.0));
            }
        }
    }
    if (const auto shapes = ReadProperty(isolate, context, object, "hasObjectShapes");
        !shapes.IsEmpty() && shapes->IsArray()) {
        const auto array = shapes.As<v8::Array>();
        query.hasObjectShapes.reserve(array->Length());
        for (std::uint32_t i = 0; i < array->Length(); ++i) {
            v8::Local<v8::Value> elem;
            if (array->Get(context, i).ToLocal(&elem) && elem->IsArray()) {
                query.hasObjectShapes.push_back(ParseStringArray(isolate, context, elem));
            }
        }
    }
    query.irPattern = ParseIrPattern(isolate, context, ReadProperty(isolate, context, object, "irPattern"));
    if (const auto enclosing = ReadProperty(isolate, context, object, "enclosing");
        !enclosing.IsEmpty() && enclosing->IsObject() && !enclosing->IsFunction()) {
        auto nested = ParseTargetQueryFromV8(isolate, context, enclosing, depth + 1);
        if (!nested) {
            return Unexpected(nested.error());
        }
        query.enclosing = std::make_shared<TargetQuery>(std::move(*nested));
    }
    if (const auto children = ReadProperty(isolate, context, object, "hasChildren");
        !children.IsEmpty() && children->IsArray()) {
        const auto array = children.As<v8::Array>();
        query.hasChildren.reserve(array->Length());
        for (std::uint32_t i = 0; i < array->Length(); ++i) {
            v8::Local<v8::Value> elem;
            if (array->Get(context, i).ToLocal(&elem) && elem->IsObject() && !elem->IsFunction()) {
                auto nested = ParseTargetQueryFromV8(isolate, context, elem, depth + 1);
                if (!nested) {
                    return Unexpected(nested.error());
                }
                query.hasChildren.push_back(std::move(*nested));
            }
        }
    }
    if (const auto policy = ReadProperty(isolate, context, object, "policy"); !policy.IsEmpty() && policy->IsString()) {
        if (const auto text = ToStdString(isolate, policy); text == "first") {
            query.policy = MatchPolicy::First;
        } else if (text == "all") {
            query.policy = MatchPolicy::All;
        } else {
            query.policy = MatchPolicy::Unique;
        }
    }
    return query;
}

auto ParsePatchPlanFromV8(v8::Isolate*                 isolate,
                          const v8::Local<v8::Context> context,
                          const v8::Local<v8::Value>   opsOrPlan,
                          const std::string&           owner,
                          const bool                   enabled) -> Expected<PatchPlan> {
    v8::Local<v8::Array> array;
    if (!opsOrPlan.IsEmpty() && opsOrPlan->IsArray()) {
        array = opsOrPlan.As<v8::Array>();
    } else if (!opsOrPlan.IsEmpty() && opsOrPlan->IsObject()) {
        if (const auto ops = ReadProperty(isolate, context, opsOrPlan.As<v8::Object>(), "ops");
            !ops.IsEmpty() && ops->IsArray()) {
            array = ops.As<v8::Array>();
        }
    }
    if (array.IsEmpty() || array->Length() == 0) {
        return Unexpected(
                MakeArgumentError("jsHook.patch expects a non-empty array of patch operations or { ops: [...] }"));
    }

    PatchPlan plan{};
    plan.owner   = owner;
    plan.enabled = enabled;
    plan.ops.reserve(array->Length());
    for (std::uint32_t i = 0; i < array->Length(); ++i) {
        v8::Local<v8::Value> elem;
        if (!array->Get(context, i).ToLocal(&elem) || !elem->IsObject()) {
            continue;
        }
        const auto object = elem.As<v8::Object>();
        const auto kind   = ToStdString(isolate, ReadProperty(isolate, context, object, "kind"));
        PatchOp    op{};
        if (const auto opIndex = ReadProperty(isolate, context, object, "opIndex");
            !opIndex.IsEmpty() && opIndex->IsNumber()) {
            op.opIndex = static_cast<std::size_t>(opIndex->Uint32Value(context).FromMaybe(0));
        }
        if (const auto occurrence = ReadProperty(isolate, context, object, "occurrence");
            !occurrence.IsEmpty() && occurrence->IsNumber()) {
            op.occurrence = static_cast<std::size_t>(occurrence->Uint32Value(context).FromMaybe(0));
        }
        op.pattern = ParseIrPattern(isolate, context, ReadProperty(isolate, context, object, "pattern"));

        if (kind == "replaceString") {
            op.kind       = PatchOpKind::ReplaceStringConstant;
            op.matchStr   = ToStdString(isolate, ReadProperty(isolate, context, object, "from"));
            op.replaceStr = ToStdString(isolate, ReadProperty(isolate, context, object, "to"));
        } else if (kind == "replaceNumber") {
            op.kind         = PatchOpKind::ReplaceNumberConstant;
            const auto from = ReadProperty(isolate, context, object, "from");
            const auto to   = ReadProperty(isolate, context, object, "to");
            if (from.IsEmpty() || !from->IsNumber() || to.IsEmpty() || !to->IsNumber()) {
                return Unexpected(MakeArgumentError("replaceNumber requires numeric 'from' and 'to' properties"));
            }
            op.matchNum   = from->NumberValue(context).FromMaybe(0.0);
            op.replaceNum = to->NumberValue(context).FromMaybe(0.0);
        } else if (kind == "forceBranch") {
            op.kind         = PatchOpKind::ForceBranch;
            const auto take = ReadProperty(isolate, context, object, "take");
            op.boolParam    = !take.IsEmpty() && take->BooleanValue(isolate);
        } else if (kind == "invertBranch") {
            op.kind = PatchOpKind::InvertBranch;
        } else if (kind == "flipBoolean") {
            op.kind = PatchOpKind::FlipBooleanLiteral;
        } else if (kind == "nopRange") {
            op.kind = PatchOpKind::NopRange;
        } else if (kind == "detourCall") {
            op.kind           = PatchOpKind::DetourCallSite;
            op.matchStr       = ToStdString(isolate, ReadProperty(isolate, context, object, "callee"));
            const auto detour = ReadProperty(isolate, context, object, "detour");
            if (detour.IsEmpty() || !detour->IsFunction()) {
                return Unexpected(MakeArgumentError("detourCall requires a detour function"));
            }
            op.jsCallDetour = detour.As<v8::Function>();
        } else if (kind == "probe") {
            op.kind             = PatchOpKind::InsertProbe;
            const auto callback = ReadProperty(isolate, context, object, "callback");
            if (callback.IsEmpty() || !callback->IsFunction()) {
                return Unexpected(MakeArgumentError("probe requires a callback function"));
            }
            op.jsProbeCallback = callback.As<v8::Function>();
        } else {
            return Unexpected(MakeArgumentError("Unknown jsHook patch op kind: " + kind));
        }
        plan.ops.push_back(std::move(op));
    }
    return plan;
}

auto TargetQueryToV8(v8::Isolate* isolate, const v8::Local<v8::Context> context, const TargetQuery& query)
        -> v8::Local<v8::Object> {
    const auto object = v8::Object::New(isolate);
    if (!query.scriptPattern.empty()) {
        WriteProperty(isolate, context, object, "script", ToV8String(isolate, query.scriptPattern));
    }
    if (query.arity) {
        WriteProperty(isolate, context, object, "arity", v8::Number::New(isolate, *query.arity));
    }
    if (query.isAsync) {
        WriteProperty(isolate, context, object, "isAsync", v8::Boolean::New(isolate, *query.isAsync));
    }
    if (query.isGenerator) {
        WriteProperty(isolate, context, object, "isGenerator", v8::Boolean::New(isolate, *query.isGenerator));
    }
    if (!query.hasStrings.empty()) {
        WriteProperty(isolate, context, object, "hasStrings", StringArrayToV8(isolate, context, query.hasStrings));
    }
    if (!query.readsProps.empty()) {
        WriteProperty(isolate, context, object, "readsProps", StringArrayToV8(isolate, context, query.readsProps));
    }
    if (!query.writesProps.empty()) {
        WriteProperty(isolate, context, object, "writesProps", StringArrayToV8(isolate, context, query.writesProps));
    }
    if (!query.callsMethods.empty()) {
        WriteProperty(isolate, context, object, "callsMethods", StringArrayToV8(isolate, context, query.callsMethods));
    }
    if (!query.irPattern.empty()) {
        const auto pattern = v8::Array::New(isolate, static_cast<int>(query.irPattern.size()));
        for (std::size_t i = 0; i < query.irPattern.size(); ++i) {
            const auto& step    = query.irPattern[i];
            const auto  stepObj = v8::Object::New(isolate);
            if (step.isWildcardGap) {
                WriteProperty(isolate, context, stepObj, "wildcard", v8::Boolean::New(isolate, true));
                WriteProperty(isolate, context, stepObj, "minSkip", v8::Number::New(isolate, step.minSkip));
                WriteProperty(isolate, context, stepObj, "maxSkip", v8::Number::New(isolate, step.maxSkip));
            } else {
                WriteProperty(isolate,
                              context,
                              stepObj,
                              "kind",
                              ToV8String(isolate, IgnitionIrLifter::irKindName(step.kind)));
                if (!step.strArg.empty()) {
                    WriteProperty(isolate, context, stepObj, "str", ToV8String(isolate, step.strArg));
                }
                if (step.numArg) {
                    WriteProperty(isolate, context, stepObj, "num", v8::Number::New(isolate, *step.numArg));
                }
                if (step.arity >= 0) {
                    WriteProperty(isolate, context, stepObj, "arity", v8::Number::New(isolate, step.arity));
                }
            }
            (void) pattern->CreateDataProperty(context, static_cast<std::uint32_t>(i), stepObj);
        }
        WriteProperty(isolate, context, object, "irPattern", pattern);
    }
    return object;
}

auto CreateJsHookV8Object(v8::Isolate*                 isolate,
                          const v8::Local<v8::Context> context,
                          Subsystems::JsHookRuntime*   runtime,
                          const std::string_view       defaultOwner) -> v8::MaybeLocal<v8::Object> {
    if (isolate == nullptr || context.IsEmpty() || runtime == nullptr) {
        return {};
    }
    const auto object = v8::Object::New(isolate);
    const auto ext =
            CreateWeakExternal(isolate, new BindingContext{runtime, runtime->aliveToken(), std::string(defaultOwner)});

    auto bindMethod = [&]<std::size_t N>(const char (&name)[N], v8::FunctionCallback callback) {
        if (v8::Local<v8::Function> fn; v8::Function::New(context, callback, ext).ToLocal(&fn)) {
            WriteProperty(isolate, context, object, name, fn);
        }
    };

    bindMethod("status", [](const v8::FunctionCallbackInfo<v8::Value>& info) {
        auto*       iso = info.GetIsolate();
        const auto  ctx = iso->GetCurrentContext();
        const auto* bc  = static_cast<BindingContext*>(info.Data().As<v8::External>()->Value());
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
                (bc != nullptr && bc->isAlive()) ? bc->runtime->status() : Subsystems::JsHookRuntimeStatus{};
        const auto out = v8::Object::New(iso);
        WriteProperty(iso, ctx, out, "ready", v8::Boolean::New(iso, ready));
        WriteProperty(iso, ctx, out, "compilerHooked", v8::Boolean::New(iso, compilerHooked));
        WriteProperty(iso, ctx, out, "completeSizeTable", v8::Boolean::New(iso, completeSizeTable));
        WriteProperty(
                iso, ctx, out, "calibratedSemantics", v8::Number::New(iso, static_cast<double>(calibratedSemantics)));
        WriteProperty(iso, ctx, out, "trackedScripts", v8::Number::New(iso, static_cast<double>(trackedScripts)));
        WriteProperty(iso, ctx, out, "hookedSfis", v8::Number::New(iso, static_cast<double>(hookedSfis)));
        WriteProperty(iso, ctx, out, "activeDetours", v8::Number::New(iso, static_cast<double>(activeDetours)));
        WriteProperty(iso, ctx, out, "activePatches", v8::Number::New(iso, static_cast<double>(activePatches)));
        WriteProperty(iso, ctx, out, "activeWatches", v8::Number::New(iso, static_cast<double>(activeWatches)));
        WriteProperty(iso, ctx, out, "abiSummary", ToV8String(iso, abiSummary));
        info.GetReturnValue().Set(out);
    });

    bindMethod("discoverScripts", [](const v8::FunctionCallbackInfo<v8::Value>& info) {
        auto*       iso = info.GetIsolate();
        const auto* bc  = static_cast<BindingContext*>(info.Data().As<v8::External>()->Value());
        info.GetReturnValue().Set((bc != nullptr && bc->isAlive())
                                          ? static_cast<double>(bc->runtime->discoverScripts(iso->GetCurrentContext()))
                                          : 0.0);
    });

    bindMethod("inline", [](const v8::FunctionCallbackInfo<v8::Value>& info) {
        auto*       iso = info.GetIsolate();
        const auto  ctx = iso->GetCurrentContext();
        const auto* bc  = static_cast<BindingContext*>(info.Data().As<v8::External>()->Value());
        if (bc == nullptr || !bc->isAlive()) {
            ThrowError(iso, "JsHookRuntime is not attached");
            return;
        }
        if (info.Length() < 2 || !info[1]->IsFunction()) {
            ThrowError(iso, "jsHook.inline(target, detour, options?) requires a detour function");
            return;
        }
        std::string  owner;
        std::int32_t priority = 0;
        bool         enabled  = true;
        bool         watch    = true;
        ExtractOptions(iso,
                       ctx,
                       info.Length() >= 3 ? info[2] : v8::Local<v8::Value>{},
                       bc->defaultOwner,
                       owner,
                       priority,
                       enabled,
                       watch);

        DetourSpec spec{};
        spec.owner    = std::move(owner);
        spec.priority = priority;
        spec.enabled  = enabled;
        spec.jsDetour = info[1].As<v8::Function>();

        Expected<std::uint64_t> result = Unexpected(MakeArgumentError("Invalid target"));
        if (info[0]->IsFunction()) {
            result = bc->runtime->createInlineHook(ctx, info[0].As<v8::Function>(), spec);
        } else {
            auto query = ParseTargetQueryFromV8(iso, ctx, info[0]);
            if (!query) {
                ThrowError(iso, query.error().message);
                return;
            }
            result = bc->runtime->createInlineHook(ctx, *query, spec, watch);
        }
        if (!result) {
            ThrowError(iso, result.error().message);
            return;
        }
        info.GetReturnValue().Set(CreateHandleObject(iso, ctx, bc->runtime, *result));
    });

    bindMethod("inlineBatch", [](const v8::FunctionCallbackInfo<v8::Value>& info) {
        auto*       iso = info.GetIsolate();
        const auto  ctx = iso->GetCurrentContext();
        const auto* bc  = static_cast<BindingContext*>(info.Data().As<v8::External>()->Value());
        if (bc == nullptr || !bc->isAlive()) {
            ThrowError(iso, "JsHookRuntime is not attached");
            return;
        }
        if (info.Length() < 1 || !info[0]->IsArray()) {
            ThrowError(iso, "jsHook.inlineBatch(specs) requires an array of { target, detour, options? }");
            return;
        }
        const auto                                                     array = info[0].As<v8::Array>();
        const auto                                                     len   = array->Length();
        std::vector<Subsystems::JsHookRuntime::BatchInlineHookRequest> requests;
        requests.reserve(len);
        for (std::uint32_t i = 0; i < len; ++i) {
            v8::Local<v8::Value> elem;
            if (!array->Get(ctx, i).ToLocal(&elem) || !elem->IsObject()) {
                ThrowError(iso, "jsHook.inlineBatch: each entry must be an object");
                return;
            }
            const auto entry     = elem.As<v8::Object>();
            const auto targetVal = ReadProperty(iso, ctx, entry, "target");
            const auto detourVal = ReadProperty(iso, ctx, entry, "detour");
            const auto optsVal   = ReadProperty(iso, ctx, entry, "options");
            if (detourVal.IsEmpty() || !detourVal->IsFunction()) {
                ThrowError(iso, "jsHook.inlineBatch: each entry requires a detour function");
                return;
            }
            auto query = ParseTargetQueryFromV8(iso, ctx, targetVal);
            if (!query) {
                ThrowError(iso, query.error().message);
                return;
            }
            std::string  owner;
            std::int32_t priority = 0;
            bool         enabled  = true;
            bool         watch    = true;
            ExtractOptions(iso, ctx, optsVal, bc->defaultOwner, owner, priority, enabled, watch);

            Subsystems::JsHookRuntime::BatchInlineHookRequest req{};
            req.query              = std::move(*query);
            req.spec.owner         = std::move(owner);
            req.spec.priority      = priority;
            req.spec.enabled       = enabled;
            req.spec.jsDetour      = detourVal.As<v8::Function>();
            req.watchFutureScripts = watch;
            requests.push_back(std::move(req));
        }

        auto result = bc->runtime->createInlineHooksBatch(ctx, requests);
        if (!result) {
            ThrowError(iso, result.error().message);
            return;
        }
        const auto out = v8::Array::New(iso, static_cast<int>(result->size()));
        for (std::size_t i = 0; i < result->size(); ++i) {
            (void) out->CreateDataProperty(
                    ctx, static_cast<std::uint32_t>(i), CreateHandleObject(iso, ctx, bc->runtime, (*result)[i]));
        }
        info.GetReturnValue().Set(out);
    });

    bindMethod("patch", [](const v8::FunctionCallbackInfo<v8::Value>& info) {
        auto*       iso = info.GetIsolate();
        const auto  ctx = iso->GetCurrentContext();
        const auto* bc  = static_cast<BindingContext*>(info.Data().As<v8::External>()->Value());
        if (bc == nullptr || !bc->isAlive()) {
            ThrowError(iso, "JsHookRuntime is not attached");
            return;
        }
        if (info.Length() < 2) {
            ThrowError(iso, "jsHook.patch(target, ops, options?) requires target and patch ops");
            return;
        }
        std::string  owner;
        std::int32_t priority = 0;
        bool         enabled  = true;
        bool         watch    = true;
        ExtractOptions(iso,
                       ctx,
                       info.Length() >= 3 ? info[2] : v8::Local<v8::Value>{},
                       bc->defaultOwner,
                       owner,
                       priority,
                       enabled,
                       watch);

        auto plan = ParsePatchPlanFromV8(iso, ctx, info[1], owner, enabled);
        if (!plan) {
            ThrowError(iso, plan.error().message);
            return;
        }

        Expected<std::uint64_t> result = Unexpected(MakeArgumentError("Invalid target"));
        if (info[0]->IsFunction()) {
            result = bc->runtime->createBytecodePatch(ctx, info[0].As<v8::Function>(), *plan);
        } else {
            auto query = ParseTargetQueryFromV8(iso, ctx, info[0]);
            if (!query) {
                ThrowError(iso, query.error().message);
                return;
            }
            result = bc->runtime->createBytecodePatch(ctx, *query, *plan, watch);
        }
        if (!result) {
            ThrowError(iso, result.error().message);
            return;
        }
        info.GetReturnValue().Set(CreateHandleObject(iso, ctx, bc->runtime, *result));
    });

    bindMethod("search", [](const v8::FunctionCallbackInfo<v8::Value>& info) {
        auto*       iso = info.GetIsolate();
        const auto  ctx = iso->GetCurrentContext();
        const auto* bc  = static_cast<BindingContext*>(info.Data().As<v8::External>()->Value());
        if (bc == nullptr || !bc->isAlive()) {
            ThrowError(iso, "JsHookRuntime is not attached");
            return;
        }
        auto query = info.Length() >= 1 ? ParseTargetQueryFromV8(iso, ctx, info[0])
                                        : Unexpected(MakeArgumentError("jsHook.search(query) requires a query object"));
        if (!query) {
            ThrowError(iso, query.error().message);
            return;
        }
        auto result = bc->runtime->search(ctx, *query);
        if (!result) {
            ThrowError(iso, result.error().message);
            return;
        }
        const auto out = v8::Array::New(iso, static_cast<int>(result->size()));
        for (std::size_t i = 0; i < result->size(); ++i) {
            (void) out->CreateDataProperty(ctx, static_cast<std::uint32_t>(i), FunctionIrToV8(iso, ctx, (*result)[i]));
        }
        info.GetReturnValue().Set(out);
    });

    bindMethod("inspect", [](const v8::FunctionCallbackInfo<v8::Value>& info) {
        auto*       iso = info.GetIsolate();
        const auto  ctx = iso->GetCurrentContext();
        const auto* bc  = static_cast<BindingContext*>(info.Data().As<v8::External>()->Value());
        if (bc == nullptr || !bc->isAlive()) {
            ThrowError(iso, "JsHookRuntime is not attached");
            return;
        }
        if (info.Length() < 1) {
            ThrowError(iso, "jsHook.inspect(target) requires a Function or query object");
            return;
        }
        Expected<InspectReport> report = Unexpected(MakeArgumentError("Invalid target"));
        if (info[0]->IsFunction()) {
            report = bc->runtime->inspectFunction(ctx, info[0].As<v8::Function>());
        } else {
            auto query = ParseTargetQueryFromV8(iso, ctx, info[0]);
            if (!query) {
                ThrowError(iso, query.error().message);
                return;
            }
            report = bc->runtime->inspectQuery(ctx, *query);
        }
        if (!report) {
            ThrowError(iso, report.error().message);
            return;
        }
        const auto out = v8::Object::New(iso);
        WriteProperty(iso, ctx, out, "irText", ToV8String(iso, report->irText));
        WriteProperty(iso, ctx, out, "info", FunctionIrToV8(iso, ctx, report->ir));
        WriteProperty(iso, ctx, out, "suggestedSignature", TargetQueryToV8(iso, ctx, report->suggestedSignature));
        WriteProperty(iso, ctx, out, "corpusSize", v8::Number::New(iso, static_cast<double>(report->corpusSize)));
        WriteProperty(iso, ctx, out, "signatureIsUnique", v8::Boolean::New(iso, report->signatureIsUnique));
        info.GetReturnValue().Set(out);
    });

    bindMethod("enable", [](const v8::FunctionCallbackInfo<v8::Value>& info) {
        auto*       iso = info.GetIsolate();
        const auto* bc  = static_cast<BindingContext*>(info.Data().As<v8::External>()->Value());
        const auto  id =
                info.Length() >= 1
                        ? static_cast<std::uint64_t>(info[0]->NumberValue(iso->GetCurrentContext()).FromMaybe(0.0))
                        : 0;
        info.GetReturnValue().Set(bc != nullptr && bc->isAlive() && id != 0 &&
                                  bc->runtime->enableResource(iso->GetCurrentContext(), id).has_value());
    });

    bindMethod("disable", [](const v8::FunctionCallbackInfo<v8::Value>& info) {
        auto*       iso = info.GetIsolate();
        const auto* bc  = static_cast<BindingContext*>(info.Data().As<v8::External>()->Value());
        const auto  id =
                info.Length() >= 1
                        ? static_cast<std::uint64_t>(info[0]->NumberValue(iso->GetCurrentContext()).FromMaybe(0.0))
                        : 0;
        info.GetReturnValue().Set(bc != nullptr && bc->isAlive() && id != 0 &&
                                  bc->runtime->disableResource(iso->GetCurrentContext(), id).has_value());
    });

    bindMethod("remove", [](const v8::FunctionCallbackInfo<v8::Value>& info) {
        auto*       iso = info.GetIsolate();
        const auto* bc  = static_cast<BindingContext*>(info.Data().As<v8::External>()->Value());
        const auto  id =
                info.Length() >= 1
                        ? static_cast<std::uint64_t>(info[0]->NumberValue(iso->GetCurrentContext()).FromMaybe(0.0))
                        : 0;
        info.GetReturnValue().Set(bc != nullptr && bc->isAlive() && id != 0 &&
                                  bc->runtime->removeResource(iso->GetCurrentContext(), id).has_value());
    });

    bindMethod("isEnabled", [](const v8::FunctionCallbackInfo<v8::Value>& info) {
        auto*       iso = info.GetIsolate();
        const auto* bc  = static_cast<BindingContext*>(info.Data().As<v8::External>()->Value());
        const auto  id =
                info.Length() >= 1
                        ? static_cast<std::uint64_t>(info[0]->NumberValue(iso->GetCurrentContext()).FromMaybe(0.0))
                        : 0;
        info.GetReturnValue().Set(bc != nullptr && bc->isAlive() && id != 0 && bc->runtime->isResourceEnabled(id));
    });

    bindMethod("clearOwner", [](const v8::FunctionCallbackInfo<v8::Value>& info) {
        auto*       iso = info.GetIsolate();
        const auto* bc  = static_cast<BindingContext*>(info.Data().As<v8::External>()->Value());
        if (bc != nullptr && bc->isAlive() && info.Length() >= 1 && info[0]->IsString()) {
            bc->runtime->clearPluginResources(iso->GetCurrentContext(), ToStdString(iso, info[0]));
        }
    });

    return object;
}

} // namespace CloverNT::Core::JsHook
