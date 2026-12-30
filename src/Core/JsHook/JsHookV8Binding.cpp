#include <CloverNT/Core/JsHook/JsHookV8Binding.hpp>

#include <array>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <limits>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace CloverNT::Core::JsHook {

namespace {

    constexpr std::uint32_t kMaxBindingArrayLen = 4096;
    constexpr double        kMaxSafeJsInt       = 9007199254740991.0;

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
        if (text.size() > static_cast<std::size_t>(std::numeric_limits<int>::max())) {
            return v8::String::Empty(isolate);
        }
        return v8::String::NewFromUtf8(isolate, text.data(), v8::NewStringType::kNormal, static_cast<int>(text.size()))
                .FromMaybe(v8::String::Empty(isolate));
    }

    [[nodiscard]] auto ToStdString(v8::Isolate* isolate, const v8::Local<v8::Value> value) -> std::string {
        if (value.IsEmpty() || value->IsNullOrUndefined()) {
            return {};
        }
        const v8::String::Utf8Value utf8(isolate, value);
        return *utf8 ? std::string(*utf8, utf8.length()) : std::string{};
    }

    template <std::size_t N>
    [[nodiscard]] bool TryReadProperty(v8::Isolate*                 isolate,
                                       const v8::Local<v8::Context> context,
                                       const v8::Local<v8::Object>  object,
                                       const char (&key)[N],
                                       v8::Local<v8::Value>& out) {
        if (object.IsEmpty()) {
            out = {};
            return true;
        }
        return object->Get(context, v8::String::NewFromUtf8Literal(isolate, key, v8::NewStringType::kInternalized))
                .ToLocal(&out);
    }

    template <std::size_t N>
    void WriteProperty(v8::Isolate*                 isolate,
                       const v8::Local<v8::Context> context,
                       const v8::Local<v8::Object>  object,
                       const char (&key)[N],
                       const v8::Local<v8::Value> value) {
        (void) object->CreateDataProperty(
                context, v8::String::NewFromUtf8Literal(isolate, key, v8::NewStringType::kInternalized), value);
    }

    void ThrowError(v8::Isolate* isolate, const std::string_view message) {
        if (!isolate->HasPendingException()) {
            isolate->ThrowException(v8::Exception::Error(ToV8String(isolate, message)));
        }
    }

    [[nodiscard]] auto ExtractSafeNonNegativeInt(const v8::Local<v8::Context> context,
                                                 const v8::Local<v8::Value>   value,
                                                 const std::uint64_t maxValue) -> std::optional<std::uint64_t> {
        if (value.IsEmpty() || !value->IsNumber()) {
            return std::nullopt;
        }
        double d = 0.0;
        if (!value->NumberValue(context).To(&d) || !std::isfinite(d) || d < 0.0 || d > kMaxSafeJsInt ||
            std::trunc(d) != d) {
            return std::nullopt;
        }
        const auto u = static_cast<std::uint64_t>(d);
        if (u > maxValue) {
            return std::nullopt;
        }
        return u;
    }

    [[nodiscard]] auto ExtractResourceId(const v8::Local<v8::Context> context, const v8::Local<v8::Value> value)
            -> std::uint64_t {
        const auto v = ExtractSafeNonNegativeInt(context, value, static_cast<std::uint64_t>(kMaxSafeJsInt));
        return v && *v >= 1 ? *v : 0;
    }

    [[nodiscard]] auto ParseIrKind(const std::string_view name) noexcept -> Expected<IrKind> {
        if (name.empty()) {
            return IrKind::Any;
        }
        static constexpr std::array<std::pair<std::string_view, IrKind>, 39> kMap{{
                {"Any", IrKind::Any},
                {"LoadConstString", IrKind::LoadConstString},
                {"LoadConstNumber", IrKind::LoadConstNumber},
                {"LoadLiteral", IrKind::LoadLiteral},
                {"GetProp", IrKind::GetProperty},
                {"GetProperty", IrKind::GetProperty},
                {"SetProp", IrKind::SetProperty},
                {"SetProperty", IrKind::SetProperty},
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
                {"Other", IrKind::Other},
        }};
        const char firstUp = static_cast<char>(std::toupper(static_cast<unsigned char>(name[0])));
        const auto tail    = name.substr(1);
        for (const auto& [key, kind]: kMap) {
            if (key.size() == name.size() && key[0] == firstUp && key.substr(1) == tail) {
                return kind;
            }
        }
        return Unexpected(MakeArgumentError("Unknown jsHook IR kind: " + std::string(name)));
    }

    [[nodiscard]] auto ParseStringArray(v8::Isolate*                 isolate,
                                        const v8::Local<v8::Context> context,
                                        const v8::Local<v8::Value>   value) -> Expected<std::vector<std::string>> {
        std::vector<std::string> out;
        if (value.IsEmpty() || value->IsNullOrUndefined()) {
            return out;
        }
        if (!value->IsArray()) {
            return out;
        }
        const auto          array = value.As<v8::Array>();
        const std::uint32_t len   = array->Length();
        if (len > kMaxBindingArrayLen) {
            return Unexpected(MakeArgumentError("jsHook string array length exceeds limit"));
        }
        out.reserve(len);
        for (std::uint32_t i = 0; i < len; ++i) {
            v8::Local<v8::Value> elem;
            if (!array->Get(context, i).ToLocal(&elem)) {
                return Unexpected(MakeArgumentError("Failed to read jsHook string array element"));
            }
            if (elem->IsString()) {
                out.push_back(ToStdString(isolate, elem));
            }
        }
        return out;
    }

    [[nodiscard]] auto ParseIrPattern(v8::Isolate*                 isolate,
                                      const v8::Local<v8::Context> context,
                                      const v8::Local<v8::Value>   value) -> Expected<std::vector<IrPatternStep>> {
        std::vector<IrPatternStep> steps;
        if (value.IsEmpty() || !value->IsArray()) {
            return steps;
        }
        const auto          array = value.As<v8::Array>();
        const std::uint32_t len   = array->Length();
        if (len > kMaxBindingArrayLen) {
            return Unexpected(MakeArgumentError("jsHook irPattern length exceeds limit"));
        }
        steps.reserve(len);
        for (std::uint32_t i = 0; i < len; ++i) {
            v8::Local<v8::Value> elem;
            if (!array->Get(context, i).ToLocal(&elem)) {
                return Unexpected(MakeArgumentError("Failed to read jsHook irPattern element"));
            }
            if (!elem->IsObject()) {
                continue;
            }
            const auto           object = elem.As<v8::Object>();
            IrPatternStep        step{};
            v8::Local<v8::Value> wc;
            if (!TryReadProperty(isolate, context, object, "wildcard", wc)) {
                return Unexpected(MakeArgumentError("Failed to read irPattern.wildcard"));
            }
            if (!wc.IsEmpty() && wc->BooleanValue(isolate)) {
                step.isWildcardGap = true;
                v8::Local<v8::Value> minVal;
                v8::Local<v8::Value> maxVal;
                if (!TryReadProperty(isolate, context, object, "minSkip", minVal) ||
                    !TryReadProperty(isolate, context, object, "maxSkip", maxVal)) {
                    return Unexpected(MakeArgumentError("Failed to read irPattern wildcard bounds"));
                }
                step.minSkip = !minVal.IsEmpty() && minVal->IsNumber() ? minVal->Uint32Value(context).FromMaybe(0) : 0;
                step.maxSkip =
                        !maxVal.IsEmpty() && maxVal->IsNumber() ? maxVal->Uint32Value(context).FromMaybe(12) : 12;
            } else {
                v8::Local<v8::Value> kind;
                if (!TryReadProperty(isolate, context, object, "kind", kind)) {
                    return Unexpected(MakeArgumentError("Failed to read irPattern.kind"));
                }
                if (!kind.IsEmpty() && kind->IsString()) {
                    auto parsedKind = ParseIrKind(ToStdString(isolate, kind));
                    if (!parsedKind) {
                        return Unexpected(parsedKind.error());
                    }
                    step.kind = *parsedKind;
                }
                v8::Local<v8::Value> str;
                if (!TryReadProperty(isolate, context, object, "str", str)) {
                    return Unexpected(MakeArgumentError("Failed to read irPattern.str"));
                }
                if (!str.IsEmpty() && str->IsString()) {
                    step.strArg = ToStdString(isolate, str);
                } else {
                    v8::Local<v8::Value> strArg;
                    if (!TryReadProperty(isolate, context, object, "strArg", strArg)) {
                        return Unexpected(MakeArgumentError("Failed to read irPattern.strArg"));
                    }
                    if (!strArg.IsEmpty() && strArg->IsString()) {
                        step.strArg = ToStdString(isolate, strArg);
                    }
                }
                v8::Local<v8::Value> num;
                if (!TryReadProperty(isolate, context, object, "num", num)) {
                    return Unexpected(MakeArgumentError("Failed to read irPattern.num"));
                }
                if (!num.IsEmpty() && num->IsNumber()) {
                    step.numArg = num->NumberValue(context).FromMaybe(0.0);
                }
                v8::Local<v8::Value> arity;
                if (!TryReadProperty(isolate, context, object, "arity", arity)) {
                    return Unexpected(MakeArgumentError("Failed to read irPattern.arity"));
                }
                if (!arity.IsEmpty() && arity->IsNumber()) {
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
        auto bindHandleMethod = [&]<std::size_t N>(const char (&name)[N], const v8::FunctionCallback cb) {
            if (v8::Local<v8::Function> fn; v8::Function::New(context, cb, ext).ToLocal(&fn)) {
                WriteProperty(isolate, context, handle, name, fn);
            }
        };
        bindHandleMethod("enable", [](const v8::FunctionCallbackInfo<v8::Value>& info) {
            const auto* data = static_cast<HandleBinding*>(info.Data().As<v8::External>()->Value());
            info.GetReturnValue().Set(
                    data != nullptr && data->isAlive() && data->id != 0 &&
                    data->runtime->enableResource(info.GetIsolate()->GetCurrentContext(), data->id).has_value());
        });
        bindHandleMethod("disable", [](const v8::FunctionCallbackInfo<v8::Value>& info) {
            const auto* data = static_cast<HandleBinding*>(info.Data().As<v8::External>()->Value());
            info.GetReturnValue().Set(
                    data != nullptr && data->isAlive() && data->id != 0 &&
                    data->runtime->disableResource(info.GetIsolate()->GetCurrentContext(), data->id).has_value());
        });
        bindHandleMethod("remove", [](const v8::FunctionCallbackInfo<v8::Value>& info) {
            auto* data = static_cast<HandleBinding*>(info.Data().As<v8::External>()->Value());
            if (data == nullptr || !data->isAlive() || data->id == 0) {
                info.GetReturnValue().Set(false);
                return;
            }
            const bool ok = data->runtime->removeResource(info.GetIsolate()->GetCurrentContext(), data->id).has_value();
            data->id      = 0;
            info.GetReturnValue().Set(ok);
        });
        if (v8::Local<v8::Function> enabledGetter;
            v8::Function::New(
                    context,
                    [](const v8::FunctionCallbackInfo<v8::Value>& info) {
                        const auto* data = static_cast<HandleBinding*>(info.Data().As<v8::External>()->Value());
                        info.GetReturnValue().Set(data != nullptr && data->isAlive() && data->id != 0 &&
                                                  data->runtime->isResourceEnabled(data->id));
                    },
                    ext)
                    .ToLocal(&enabledGetter)) {
            handle->SetAccessorProperty(
                    v8::String::NewFromUtf8Literal(isolate, "enabled", v8::NewStringType::kInternalized),
                    enabledGetter);
        }
        return handle;
    }

    [[nodiscard]] bool ExtractOptions(v8::Isolate*                 isolate,
                                      const v8::Local<v8::Context> context,
                                      const v8::Local<v8::Value>   value,
                                      const std::string&           defaultOwner,
                                      std::string&                 outOwner,
                                      std::int32_t*                outPriority,
                                      bool&                        outEnabled,
                                      bool&                        outWatch) {
        outOwner   = defaultOwner;
        outEnabled = true;
        outWatch   = true;
        if (outPriority != nullptr) {
            *outPriority = 0;
        }
        if (value.IsEmpty() || !value->IsObject()) {
            return true;
        }
        const auto           object = value.As<v8::Object>();
        v8::Local<v8::Value> prop;
        if (!TryReadProperty(isolate, context, object, "owner", prop)) {
            return false;
        }
        if (!prop.IsEmpty() && prop->IsString()) {
            outOwner = ToStdString(isolate, prop);
        }
        if (outPriority != nullptr) {
            if (!TryReadProperty(isolate, context, object, "priority", prop)) {
                return false;
            }
            if (!prop.IsEmpty() && prop->IsNumber()) {
                *outPriority = prop->Int32Value(context).FromMaybe(0);
            }
        }
        if (!TryReadProperty(isolate, context, object, "enabled", prop)) {
            return false;
        }
        if (!prop.IsEmpty() && prop->IsBoolean()) {
            outEnabled = prop->BooleanValue(isolate);
        }
        if (!TryReadProperty(isolate, context, object, "watchFutureScripts", prop)) {
            return false;
        }
        if (!prop.IsEmpty() && prop->IsBoolean()) {
            outWatch = prop->BooleanValue(isolate);
        }
        return true;
    }

} // namespace

auto ParseTargetQueryFromV8(v8::Isolate*                 isolate,
                            const v8::Local<v8::Context> context,
                            const v8::Local<v8::Value>   value,
                            const int                    depth) -> Expected<TargetQuery> {
    if (depth > 8) {
        return Unexpected(MakeArgumentError("jsHook target query nesting depth exceeds limit (8)"));
    }
    if (value.IsEmpty() || !value->IsObject() || value->IsFunction() || value->IsArray()) {
        return Unexpected(MakeArgumentError("jsHook target query must be a plain object"));
    }
    const auto           object = value.As<v8::Object>();
    TargetQuery          query{};
    v8::Local<v8::Value> prop;

    if (!TryReadProperty(isolate, context, object, "label", prop)) {
        return Unexpected(MakeArgumentError("Failed to read query.label"));
    }
    if (!prop.IsEmpty() && prop->IsString()) {
        query.label = ToStdString(isolate, prop);
    }

    if (!TryReadProperty(isolate, context, object, "script", prop)) {
        return Unexpected(MakeArgumentError("Failed to read query.script"));
    }
    if (!prop.IsEmpty() && prop->IsString()) {
        query.scriptPattern = ToStdString(isolate, prop);
    } else {
        if (!TryReadProperty(isolate, context, object, "scriptPattern", prop)) {
            return Unexpected(MakeArgumentError("Failed to read query.scriptPattern"));
        }
        if (!prop.IsEmpty() && prop->IsString()) {
            query.scriptPattern = ToStdString(isolate, prop);
        }
    }

    auto readArityField = [&]<std::size_t N>(const char (&field)[N],
                                             std::optional<std::uint16_t>& dest) -> Expected<void> {
        v8::Local<v8::Value> val;
        if (!TryReadProperty(isolate, context, object, field, val)) {
            return Unexpected(MakeArgumentError(std::string("Failed to read query.") + field));
        }
        if (!val.IsEmpty() && !val->IsUndefined() && !val->IsNull()) {
            const auto parsed = ExtractSafeNonNegativeInt(context, val, 65535u);
            if (!parsed) {
                return Unexpected(
                        MakeArgumentError(std::string("query.") + field + " must be an integer in [0, 65535]"));
            }
            dest = static_cast<std::uint16_t>(*parsed);
        }
        return {};
    };
    if (auto r = readArityField("arity", query.arity); !r)
        return Unexpected(r.error());
    if (auto r = readArityField("minArity", query.minArity); !r)
        return Unexpected(r.error());
    if (auto r = readArityField("maxArity", query.maxArity); !r)
        return Unexpected(r.error());

    auto readBoolField = [&]<std::size_t N>(const char (&field)[N], std::optional<bool>& dest) -> Expected<void> {
        v8::Local<v8::Value> val;
        if (!TryReadProperty(isolate, context, object, field, val)) {
            return Unexpected(MakeArgumentError(std::string("Failed to read query.") + field));
        }
        if (!val.IsEmpty() && val->IsBoolean()) {
            dest = val->BooleanValue(isolate);
        }
        return {};
    };
    if (auto r = readBoolField("isAsync", query.isAsync); !r)
        return Unexpected(r.error());
    if (auto r = readBoolField("isGenerator", query.isGenerator); !r)
        return Unexpected(r.error());
    if (auto r = readBoolField("isArrow", query.isArrow); !r)
        return Unexpected(r.error());
    if (auto r = readBoolField("isStrict", query.isStrict); !r)
        return Unexpected(r.error());

    auto readStrArrField = [&]<std::size_t N>(const char (&field)[N],
                                              std::vector<std::string>& dest) -> Expected<void> {
        v8::Local<v8::Value> val;
        if (!TryReadProperty(isolate, context, object, field, val)) {
            return Unexpected(MakeArgumentError(std::string("Failed to read query.") + field));
        }
        auto arr = ParseStringArray(isolate, context, val);
        if (!arr) {
            return Unexpected(arr.error());
        }
        dest = std::move(*arr);
        return {};
    };
    if (auto r = readStrArrField("hasStrings", query.hasStrings); !r)
        return Unexpected(r.error());
    if (auto r = readStrArrField("readsProps", query.readsProps); !r)
        return Unexpected(r.error());
    if (auto r = readStrArrField("writesProps", query.writesProps); !r)
        return Unexpected(r.error());
    if (auto r = readStrArrField("callsMethods", query.callsMethods); !r)
        return Unexpected(r.error());

    if (!TryReadProperty(isolate, context, object, "hasNumbers", prop)) {
        return Unexpected(MakeArgumentError("Failed to read query.hasNumbers"));
    }
    if (!prop.IsEmpty() && prop->IsArray()) {
        const auto          array = prop.As<v8::Array>();
        const std::uint32_t len   = array->Length();
        if (len > kMaxBindingArrayLen) {
            return Unexpected(MakeArgumentError("query.hasNumbers length exceeds limit"));
        }
        query.hasNumbers.reserve(len);
        for (std::uint32_t i = 0; i < len; ++i) {
            v8::Local<v8::Value> elem;
            if (!array->Get(context, i).ToLocal(&elem)) {
                return Unexpected(MakeArgumentError("Failed to read query.hasNumbers element"));
            }
            if (elem->IsNumber()) {
                query.hasNumbers.push_back(elem->NumberValue(context).FromMaybe(0.0));
            }
        }
    }

    if (!TryReadProperty(isolate, context, object, "hasObjectShapes", prop)) {
        return Unexpected(MakeArgumentError("Failed to read query.hasObjectShapes"));
    }
    if (!prop.IsEmpty() && prop->IsArray()) {
        const auto          array = prop.As<v8::Array>();
        const std::uint32_t len   = array->Length();
        if (len > kMaxBindingArrayLen) {
            return Unexpected(MakeArgumentError("query.hasObjectShapes length exceeds limit"));
        }
        query.hasObjectShapes.reserve(len);
        for (std::uint32_t i = 0; i < len; ++i) {
            v8::Local<v8::Value> elem;
            if (!array->Get(context, i).ToLocal(&elem)) {
                return Unexpected(MakeArgumentError("Failed to read query.hasObjectShapes element"));
            }
            if (elem->IsArray()) {
                auto shape = ParseStringArray(isolate, context, elem);
                if (!shape) {
                    return Unexpected(shape.error());
                }
                query.hasObjectShapes.push_back(std::move(*shape));
            }
        }
    }

    if (!TryReadProperty(isolate, context, object, "irPattern", prop)) {
        return Unexpected(MakeArgumentError("Failed to read query.irPattern"));
    }
    if (auto pat = ParseIrPattern(isolate, context, prop); pat) {
        query.irPattern = std::move(*pat);
    } else {
        return Unexpected(pat.error());
    }

    if (!TryReadProperty(isolate, context, object, "enclosing", prop)) {
        return Unexpected(MakeArgumentError("Failed to read query.enclosing"));
    }
    if (!prop.IsEmpty() && prop->IsObject() && !prop->IsFunction() && !prop->IsArray()) {
        auto nested = ParseTargetQueryFromV8(isolate, context, prop, depth + 1);
        if (!nested) {
            return Unexpected(nested.error());
        }
        query.enclosing = std::make_shared<TargetQuery>(std::move(*nested));
    }

    if (!TryReadProperty(isolate, context, object, "hasChildren", prop)) {
        return Unexpected(MakeArgumentError("Failed to read query.hasChildren"));
    }
    if (!prop.IsEmpty() && prop->IsArray()) {
        const auto          array = prop.As<v8::Array>();
        const std::uint32_t len   = array->Length();
        if (len > kMaxBindingArrayLen) {
            return Unexpected(MakeArgumentError("query.hasChildren length exceeds limit"));
        }
        query.hasChildren.reserve(len);
        for (std::uint32_t i = 0; i < len; ++i) {
            v8::Local<v8::Value> elem;
            if (!array->Get(context, i).ToLocal(&elem)) {
                return Unexpected(MakeArgumentError("Failed to read query.hasChildren element"));
            }
            if (elem->IsObject() && !elem->IsFunction() && !elem->IsArray()) {
                auto nested = ParseTargetQueryFromV8(isolate, context, elem, depth + 1);
                if (!nested) {
                    return Unexpected(nested.error());
                }
                query.hasChildren.push_back(std::move(*nested));
            }
        }
    }

    if (!TryReadProperty(isolate, context, object, "policy", prop)) {
        return Unexpected(MakeArgumentError("Failed to read query.policy"));
    }
    if (!prop.IsEmpty() && prop->IsString()) {
        if (const auto text = ToStdString(isolate, prop); text == "first") {
            query.policy = MatchPolicy::First;
        } else if (text == "all") {
            query.policy = MatchPolicy::All;
        } else if (text == "unique") {
            query.policy = MatchPolicy::Unique;
        } else {
            return Unexpected(MakeArgumentError("Unknown jsHook query policy: " + text));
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
        v8::Local<v8::Value> ops;
        if (!TryReadProperty(isolate, context, opsOrPlan.As<v8::Object>(), "ops", ops)) {
            return Unexpected(MakeArgumentError("Failed to read patch plan ops"));
        }
        if (!ops.IsEmpty() && ops->IsArray()) {
            array = ops.As<v8::Array>();
        }
    }
    if (array.IsEmpty() || array->Length() == 0) {
        return Unexpected(
                MakeArgumentError("jsHook.patch expects a non-empty array of patch operations or { ops: [...] }"));
    }
    const std::uint32_t len = array->Length();
    if (len > kMaxBindingArrayLen) {
        return Unexpected(MakeArgumentError("jsHook.patch operation count exceeds limit"));
    }

    PatchPlan plan{};
    plan.owner   = owner;
    plan.enabled = enabled;
    plan.ops.reserve(len);
    for (std::uint32_t i = 0; i < len; ++i) {
        v8::Local<v8::Value> elem;
        if (!array->Get(context, i).ToLocal(&elem)) {
            return Unexpected(MakeArgumentError("Failed to read patch operation"));
        }
        if (!elem->IsObject()) {
            return Unexpected(MakeArgumentError("jsHook.patch operation must be an object"));
        }
        const auto           object = elem.As<v8::Object>();
        v8::Local<v8::Value> kindVal;
        if (!TryReadProperty(isolate, context, object, "kind", kindVal)) {
            return Unexpected(MakeArgumentError("Failed to read patch operation kind"));
        }
        const auto kind = ToStdString(isolate, kindVal);
        PatchOp    op{};

        v8::Local<v8::Value> prop;
        if (!TryReadProperty(isolate, context, object, "opIndex", prop)) {
            return Unexpected(MakeArgumentError("Failed to read patch opIndex"));
        }
        if (!prop.IsEmpty() && !prop->IsUndefined() && !prop->IsNull()) {
            const auto idx = ExtractSafeNonNegativeInt(context, prop, std::numeric_limits<std::uint32_t>::max());
            if (!idx) {
                return Unexpected(MakeArgumentError("patch opIndex must be a non-negative integer"));
            }
            op.opIndex = *idx;
        }

        if (!TryReadProperty(isolate, context, object, "occurrence", prop)) {
            return Unexpected(MakeArgumentError("Failed to read patch occurrence"));
        }
        if (!prop.IsEmpty() && !prop->IsUndefined() && !prop->IsNull()) {
            const auto occ = ExtractSafeNonNegativeInt(context, prop, std::numeric_limits<std::uint32_t>::max());
            if (!occ) {
                return Unexpected(MakeArgumentError("patch occurrence must be a non-negative integer"));
            }
            op.occurrence = static_cast<std::size_t>(*occ);
        }

        if (!TryReadProperty(isolate, context, object, "pattern", prop)) {
            return Unexpected(MakeArgumentError("Failed to read patch pattern"));
        }
        if (auto pat = ParseIrPattern(isolate, context, prop); pat) {
            op.pattern = std::move(*pat);
        } else {
            return Unexpected(pat.error());
        }

        if (kind == "replaceString") {
            op.kind = PatchOpKind::ReplaceStringConstant;
            v8::Local<v8::Value> from;
            v8::Local<v8::Value> to;
            if (!TryReadProperty(isolate, context, object, "from", from) ||
                !TryReadProperty(isolate, context, object, "to", to)) {
                return Unexpected(MakeArgumentError("Failed to read replaceString properties"));
            }
            if (from.IsEmpty() || !from->IsString() || to.IsEmpty() || !to->IsString()) {
                return Unexpected(MakeArgumentError("replaceString requires string 'from' and 'to' properties"));
            }
            op.matchStr   = ToStdString(isolate, from);
            op.replaceStr = ToStdString(isolate, to);
        } else if (kind == "replaceNumber") {
            op.kind = PatchOpKind::ReplaceNumberConstant;
            v8::Local<v8::Value> from;
            v8::Local<v8::Value> to;
            if (!TryReadProperty(isolate, context, object, "from", from) ||
                !TryReadProperty(isolate, context, object, "to", to)) {
                return Unexpected(MakeArgumentError("Failed to read replaceNumber properties"));
            }
            if (from.IsEmpty() || !from->IsNumber() || to.IsEmpty() || !to->IsNumber()) {
                return Unexpected(MakeArgumentError("replaceNumber requires numeric 'from' and 'to' properties"));
            }
            op.matchNum   = from->NumberValue(context).FromMaybe(0.0);
            op.replaceNum = to->NumberValue(context).FromMaybe(0.0);
        } else if (kind == "forceBranch") {
            op.kind = PatchOpKind::ForceBranch;
            v8::Local<v8::Value> take;
            if (!TryReadProperty(isolate, context, object, "take", take)) {
                return Unexpected(MakeArgumentError("Failed to read forceBranch.take"));
            }
            op.boolParam = !take.IsEmpty() && take->BooleanValue(isolate);
        } else if (kind == "invertBranch") {
            op.kind = PatchOpKind::InvertBranch;
        } else if (kind == "flipBoolean") {
            op.kind = PatchOpKind::FlipBooleanLiteral;
        } else if (kind == "nopRange") {
            op.kind = PatchOpKind::NopRange;
        } else if (kind == "detourCall") {
            op.kind = PatchOpKind::DetourCallSite;
            v8::Local<v8::Value> callee;
            v8::Local<v8::Value> detour;
            if (!TryReadProperty(isolate, context, object, "callee", callee) ||
                !TryReadProperty(isolate, context, object, "detour", detour)) {
                return Unexpected(MakeArgumentError("Failed to read detourCall properties"));
            }
            if (!callee.IsEmpty() && callee->IsString()) {
                op.matchStr = ToStdString(isolate, callee);
            }
            if (detour.IsEmpty() || !detour->IsFunction()) {
                return Unexpected(MakeArgumentError("detourCall requires a detour function"));
            }
            op.jsCallDetour = detour.As<v8::Function>();
        } else if (kind == "probe") {
            op.kind = PatchOpKind::InsertProbe;
            v8::Local<v8::Value> callback;
            if (!TryReadProperty(isolate, context, object, "callback", callback)) {
                return Unexpected(MakeArgumentError("Failed to read probe.callback"));
            }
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
    if (!query.label.empty()) {
        WriteProperty(isolate, context, object, "label", ToV8String(isolate, query.label));
    }
    if (!query.scriptPattern.empty()) {
        WriteProperty(isolate, context, object, "script", ToV8String(isolate, query.scriptPattern));
    }
    if (query.arity) {
        WriteProperty(isolate, context, object, "arity", v8::Number::New(isolate, *query.arity));
    }
    if (query.minArity) {
        WriteProperty(isolate, context, object, "minArity", v8::Number::New(isolate, *query.minArity));
    }
    if (query.maxArity) {
        WriteProperty(isolate, context, object, "maxArity", v8::Number::New(isolate, *query.maxArity));
    }
    if (query.isAsync) {
        WriteProperty(isolate, context, object, "isAsync", v8::Boolean::New(isolate, *query.isAsync));
    }
    if (query.isGenerator) {
        WriteProperty(isolate, context, object, "isGenerator", v8::Boolean::New(isolate, *query.isGenerator));
    }
    if (query.isArrow) {
        WriteProperty(isolate, context, object, "isArrow", v8::Boolean::New(isolate, *query.isArrow));
    }
    if (query.isStrict) {
        WriteProperty(isolate, context, object, "isStrict", v8::Boolean::New(isolate, *query.isStrict));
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
    if (!query.hasNumbers.empty()) {
        const auto numbers = v8::Array::New(isolate, static_cast<int>(query.hasNumbers.size()));
        for (std::size_t i = 0; i < query.hasNumbers.size(); ++i) {
            (void) numbers->CreateDataProperty(
                    context, static_cast<std::uint32_t>(i), v8::Number::New(isolate, query.hasNumbers[i]));
        }
        WriteProperty(isolate, context, object, "hasNumbers", numbers);
    }
    if (!query.hasObjectShapes.empty()) {
        const auto shapes = v8::Array::New(isolate, static_cast<int>(query.hasObjectShapes.size()));
        for (std::size_t i = 0; i < query.hasObjectShapes.size(); ++i) {
            (void) shapes->CreateDataProperty(context,
                                              static_cast<std::uint32_t>(i),
                                              StringArrayToV8(isolate, context, query.hasObjectShapes[i]));
        }
        WriteProperty(isolate, context, object, "hasObjectShapes", shapes);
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
    if (query.enclosing) {
        WriteProperty(isolate, context, object, "enclosing", TargetQueryToV8(isolate, context, *query.enclosing));
    }
    if (!query.hasChildren.empty()) {
        const auto children = v8::Array::New(isolate, static_cast<int>(query.hasChildren.size()));
        for (std::size_t i = 0; i < query.hasChildren.size(); ++i) {
            (void) children->CreateDataProperty(
                    context, static_cast<std::uint32_t>(i), TargetQueryToV8(isolate, context, query.hasChildren[i]));
        }
        WriteProperty(isolate, context, object, "hasChildren", children);
    }
    if (query.policy != MatchPolicy::Unique) {
        WriteProperty(isolate,
                      context,
                      object,
                      "policy",
                      ToV8String(isolate, query.policy == MatchPolicy::First ? "first" : "all"));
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
        if (!ExtractOptions(iso,
                            ctx,
                            info.Length() >= 3 ? info[2] : v8::Local<v8::Value>{},
                            bc->defaultOwner,
                            owner,
                            &priority,
                            enabled,
                            watch)) {
            return;
        }

        DetourSpec spec{};
        spec.owner    = std::move(owner);
        spec.priority = priority;
        spec.enabled  = enabled;
        spec.jsDetour = info[1].As<v8::Function>();

        auto result = [&]() -> Expected<std::uint64_t> {
            if (info[0]->IsFunction()) {
                return bc->runtime->createInlineHook(ctx, info[0].As<v8::Function>(), spec);
            }
            auto query = ParseTargetQueryFromV8(iso, ctx, info[0]);
            if (!query) {
                return Unexpected(query.error());
            }
            return bc->runtime->createInlineHook(ctx, *query, spec, watch);
        }();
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
        const auto array = info[0].As<v8::Array>();
        const auto len   = array->Length();
        if (len > kMaxBindingArrayLen) {
            ThrowError(iso, "jsHook.inlineBatch: batch size exceeds limit");
            return;
        }
        std::vector<Subsystems::JsHookRuntime::BatchInlineHookRequest> requests;
        requests.reserve(len);
        for (std::uint32_t i = 0; i < len; ++i) {
            v8::Local<v8::Value> elem;
            if (!array->Get(ctx, i).ToLocal(&elem)) {
                return;
            }
            if (!elem->IsObject()) {
                ThrowError(iso, "jsHook.inlineBatch: each entry must be an object");
                return;
            }
            const auto           entry = elem.As<v8::Object>();
            v8::Local<v8::Value> targetVal;
            v8::Local<v8::Value> detourVal;
            v8::Local<v8::Value> optsVal;
            if (!TryReadProperty(iso, ctx, entry, "target", targetVal) ||
                !TryReadProperty(iso, ctx, entry, "detour", detourVal) ||
                !TryReadProperty(iso, ctx, entry, "options", optsVal)) {
                return;
            }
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
            if (!ExtractOptions(iso, ctx, optsVal, bc->defaultOwner, owner, &priority, enabled, watch)) {
                return;
            }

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
        std::string owner;
        bool        enabled = true;
        bool        watch   = true;
        if (!ExtractOptions(iso,
                            ctx,
                            info.Length() >= 3 ? info[2] : v8::Local<v8::Value>{},
                            bc->defaultOwner,
                            owner,
                            nullptr,
                            enabled,
                            watch)) {
            return;
        }

        auto plan = ParsePatchPlanFromV8(iso, ctx, info[1], owner, enabled);
        if (!plan) {
            ThrowError(iso, plan.error().message);
            return;
        }

        auto result = [&]() -> Expected<std::uint64_t> {
            if (info[0]->IsFunction()) {
                return bc->runtime->createBytecodePatch(ctx, info[0].As<v8::Function>(), *plan);
            }
            auto query = ParseTargetQueryFromV8(iso, ctx, info[0]);
            if (!query) {
                return Unexpected(query.error());
            }
            return bc->runtime->createBytecodePatch(ctx, *query, *plan, watch);
        }();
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
        auto report = [&]() -> Expected<InspectReport> {
            if (info[0]->IsFunction()) {
                return bc->runtime->inspectFunction(ctx, info[0].As<v8::Function>());
            }
            auto query = ParseTargetQueryFromV8(iso, ctx, info[0]);
            if (!query) {
                return Unexpected(query.error());
            }
            return bc->runtime->inspectQuery(ctx, *query);
        }();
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
        const auto  ctx = iso->GetCurrentContext();
        const auto* bc  = static_cast<BindingContext*>(info.Data().As<v8::External>()->Value());
        const auto  id  = info.Length() >= 1 ? ExtractResourceId(ctx, info[0]) : 0;
        info.GetReturnValue().Set(bc != nullptr && bc->isAlive() && id != 0 &&
                                  bc->runtime->enableResource(ctx, id).has_value());
    });

    bindMethod("disable", [](const v8::FunctionCallbackInfo<v8::Value>& info) {
        auto*       iso = info.GetIsolate();
        const auto  ctx = iso->GetCurrentContext();
        const auto* bc  = static_cast<BindingContext*>(info.Data().As<v8::External>()->Value());
        const auto  id  = info.Length() >= 1 ? ExtractResourceId(ctx, info[0]) : 0;
        info.GetReturnValue().Set(bc != nullptr && bc->isAlive() && id != 0 &&
                                  bc->runtime->disableResource(ctx, id).has_value());
    });

    bindMethod("remove", [](const v8::FunctionCallbackInfo<v8::Value>& info) {
        auto*       iso = info.GetIsolate();
        const auto  ctx = iso->GetCurrentContext();
        const auto* bc  = static_cast<BindingContext*>(info.Data().As<v8::External>()->Value());
        const auto  id  = info.Length() >= 1 ? ExtractResourceId(ctx, info[0]) : 0;
        info.GetReturnValue().Set(bc != nullptr && bc->isAlive() && id != 0 &&
                                  bc->runtime->removeResource(ctx, id).has_value());
    });

    bindMethod("isEnabled", [](const v8::FunctionCallbackInfo<v8::Value>& info) {
        auto*       iso = info.GetIsolate();
        const auto  ctx = iso->GetCurrentContext();
        const auto* bc  = static_cast<BindingContext*>(info.Data().As<v8::External>()->Value());
        const auto  id  = info.Length() >= 1 ? ExtractResourceId(ctx, info[0]) : 0;
        info.GetReturnValue().Set(bc != nullptr && bc->isAlive() && id != 0 && bc->runtime->isResourceEnabled(id));
    });

    bindMethod("clearOwner", [](const v8::FunctionCallbackInfo<v8::Value>& info) {
        auto* iso = info.GetIsolate();
        if (const auto* bc = static_cast<BindingContext*>(info.Data().As<v8::External>()->Value());
            bc != nullptr && bc->isAlive() && info.Length() >= 1 && info[0]->IsString()) {
            bc->runtime->clearPluginResources(iso->GetCurrentContext(), ToStdString(iso, info[0]));
        }
    });

    bindMethod("clearContext", [](const v8::FunctionCallbackInfo<v8::Value>& info) {
        auto* iso = info.GetIsolate();
        if (const auto* bc = static_cast<BindingContext*>(info.Data().As<v8::External>()->Value());
            bc != nullptr && bc->isAlive()) {
            bc->runtime->clearContextResources(iso->GetCurrentContext());
        }
    });

    return object;
}

} // namespace CloverNT::Core::JsHook
