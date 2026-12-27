#include <CloverNT/Core/JsHost/ReflectBridgeInternal.hpp>

#include <array>
#include <cmath>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>
#include <string>
#include <utility>
#include <variant>
#include <vector>

namespace CloverNT::Core::JsHost {

namespace Detail {

    namespace {

        [[nodiscard]] bool IsPlainJsDataObject(v8::Isolate*                 isolate,
                                               const v8::Local<v8::Context> context,
                                               const v8::Local<v8::Object>  obj) {
            if (obj.IsEmpty() || obj->InternalFieldCount() != 0 || obj->IsArray() || obj->IsFunction() ||
                obj->IsPromise() || obj->IsArrayBuffer() || obj->IsSharedArrayBuffer() || obj->IsArrayBufferView() ||
                obj->IsDate() || obj->IsRegExp() || obj->IsMap() || obj->IsSet()) {
                return false;
            }
            const auto proto = Alka::Detail::prototypeOf(obj);
            if (proto.IsEmpty() || proto->IsNull()) {
                return true;
            }
            const auto emptyObj = v8::Object::New(isolate);
            (void) context;
            return proto->StrictEquals(Alka::Detail::prototypeOf(emptyObj));
        }

        auto FromV8WithSchemaImpl(v8::Isolate*                        isolate,
                                  v8::Local<v8::Context>              context,
                                  v8::Local<v8::Value>                value,
                                  const Reflect::TypeSchema*          schema,
                                  Reflect::BorrowLease*               activeLease,
                                  bool                                snapshotPlainObjects,
                                  std::vector<v8::Local<v8::Object>>& seen,
                                  std::size_t                         depth) -> Expected<Reflect::BridgeValue>;

        [[nodiscard]] auto SnapshotPlainObjectFromV8(v8::Isolate*                        isolate,
                                                     const v8::Local<v8::Context>        context,
                                                     const v8::Local<v8::Object>         obj,
                                                     const Reflect::TypeSchema*          valueSchema,
                                                     Reflect::BorrowLease*               activeLease,
                                                     const bool                          snapshotPlainObjects,
                                                     std::vector<v8::Local<v8::Object>>& seen,
                                                     const std::size_t depth) -> Expected<Reflect::BridgeValue> {
            for (const auto& prev: seen) {
                if (prev->StrictEquals(obj)) {
                    return Reflect::BridgeUnexpected(Reflect::BridgeErrorCode::CircularReference,
                                                     "circular object reference");
                }
            }
            seen.emplace_back(obj);

            const v8::TryCatch   tryCatch(isolate);
            v8::Local<v8::Array> ownKeys;
            if (!obj->GetOwnPropertyNames(context).ToLocal(&ownKeys)) {
                seen.pop_back();
                return Reflect::BridgeUnexpected(Reflect::BridgeErrorCode::ExecutionFailed,
                                                 ExtractExceptionMessage(isolate, context, tryCatch));
            }

            Reflect::BridgeValue::Object out;
            out.reserve(ownKeys->Length());
            for (std::uint32_t i = 0; i < ownKeys->Length(); ++i) {
                v8::Local<v8::Value> keyVal;
                if (!ownKeys->Get(context, i).ToLocal(&keyVal)) {
                    seen.pop_back();
                    return Reflect::BridgeUnexpected(Reflect::BridgeErrorCode::ExecutionFailed,
                                                     ExtractExceptionMessage(isolate, context, tryCatch));
                }
                const std::string    keyStr = ToUtf8(isolate, keyVal);
                v8::Local<v8::Value> propVal;
                if (!obj->Get(context, keyVal).ToLocal(&propVal)) {
                    seen.pop_back();
                    return Reflect::BridgeUnexpected(Reflect::BridgeErrorCode::ExecutionFailed,
                                                     ExtractExceptionMessage(isolate, context, tryCatch));
                }
                if (propVal->IsUndefined()) {
                    continue;
                }
                auto converted = FromV8WithSchemaImpl(
                        isolate, context, propVal, valueSchema, activeLease, snapshotPlainObjects, seen, depth + 1);
                if (!converted) {
                    seen.pop_back();
                    return Unexpected(Reflect::PrependErrorPath(std::move(converted).error(), "." + keyStr));
                }
                out.emplace_back(keyStr, std::move(*converted));
            }

            seen.pop_back();
            return Reflect::BridgeValue{std::move(out)};
        }

        auto FromV8WithSchemaImpl(v8::Isolate*                        isolate,
                                  const v8::Local<v8::Context>        context,
                                  const v8::Local<v8::Value>          value,
                                  const Reflect::TypeSchema*          schema,
                                  Reflect::BorrowLease*               activeLease,
                                  const bool                          snapshotPlainObjects,
                                  std::vector<v8::Local<v8::Object>>& seen,
                                  const std::size_t                   depth) -> Expected<Reflect::BridgeValue> {
            if (depth > kMaxBridgeDepth) {
                return Reflect::BridgeUnexpected(Reflect::BridgeErrorCode::DepthExceeded,
                                                 "maximum object nesting depth (64) exceeded");
            }
            if (value.IsEmpty() || value->IsUndefined() || value->IsNull()) {
                return Reflect::BridgeValue{nullptr};
            }

            if (schema != nullptr) {
                if (schema->kind == Reflect::SchemaKind::Optional) {
                    return FromV8WithSchemaImpl(isolate,
                                                context,
                                                value,
                                                schema->elementType,
                                                activeLease,
                                                snapshotPlainObjects,
                                                seen,
                                                depth + 1);
                }

                if (schema->kind == Reflect::SchemaKind::Aggregate && value->IsObject() && !value->IsArray() &&
                    !value->IsFunction()) {
                    if (const auto obj = value.As<v8::Object>(); UnwrapNativeRecord(isolate, context, obj) == nullptr) {
                        for (const auto& prev: seen) {
                            if (prev->StrictEquals(obj)) {
                                return Reflect::BridgeUnexpected(Reflect::BridgeErrorCode::CircularReference,
                                                                 "circular object reference");
                            }
                        }
                        seen.emplace_back(obj);

                        Reflect::BridgeValue::Object out;
                        out.reserve(schema->fields.size());
                        const v8::TryCatch tryCatch(isolate);

                        for (const auto& field: schema->fields) {
                            const auto           keyHandle = InternKey(isolate, field.name);
                            v8::Local<v8::Value> rawField;
                            if (!obj->Get(context, keyHandle).ToLocal(&rawField)) {
                                seen.pop_back();
                                return Reflect::BridgeUnexpected(Reflect::BridgeErrorCode::ExecutionFailed,
                                                                 ExtractExceptionMessage(isolate, context, tryCatch));
                            }
                            if (rawField->IsUndefined()) {
                                if (field.optional) {
                                    continue;
                                }
                                seen.pop_back();
                                return Reflect::BridgeUnexpected(Reflect::BridgeErrorCode::MissingField,
                                                                 "." + std::string(field.name) +
                                                                         ": missing required field");
                            }
                            auto converted = FromV8WithSchemaImpl(isolate,
                                                                  context,
                                                                  rawField,
                                                                  field.type,
                                                                  activeLease,
                                                                  snapshotPlainObjects,
                                                                  seen,
                                                                  depth + 1);
                            if (!converted) {
                                seen.pop_back();
                                return Unexpected(Reflect::PrependErrorPath(std::move(converted).error(),
                                                                            "." + std::string(field.name)));
                            }
                            out.emplace_back(std::string(field.name), std::move(*converted));
                        }

                        seen.pop_back();
                        return Reflect::BridgeValue{std::move(out)};
                    }
                }

                if (schema->kind == Reflect::SchemaKind::Map && value->IsObject() && !value->IsArray() &&
                    !value->IsFunction()) {
                    if (const auto obj = value.As<v8::Object>(); UnwrapNativeRecord(isolate, context, obj) == nullptr) {
                        return SnapshotPlainObjectFromV8(isolate,
                                                         context,
                                                         obj,
                                                         schema->valueType,
                                                         activeLease,
                                                         snapshotPlainObjects,
                                                         seen,
                                                         depth);
                    }
                }

                if (schema->kind == Reflect::SchemaKind::Array && value->IsArray()) {
                    const auto arr = value.As<v8::Array>();
                    for (const auto& prev: seen) {
                        if (prev->StrictEquals(arr)) {
                            return Reflect::BridgeUnexpected(Reflect::BridgeErrorCode::CircularReference,
                                                             "circular array reference");
                        }
                    }
                    seen.emplace_back(arr);
                    Reflect::BridgeValue::Array out;
                    out.reserve(arr->Length());
                    for (std::uint32_t i = 0; i < arr->Length(); ++i) {
                        v8::Local<v8::Value> elem;
                        if (!arr->Get(context, i).ToLocal(&elem)) {
                            seen.pop_back();
                            return Reflect::BridgeUnexpected(Reflect::BridgeErrorCode::ExecutionFailed,
                                                             "failed reading array element [" + std::to_string(i) +
                                                                     "]");
                        }
                        auto converted = FromV8WithSchemaImpl(isolate,
                                                              context,
                                                              elem,
                                                              schema->elementType,
                                                              activeLease,
                                                              snapshotPlainObjects,
                                                              seen,
                                                              depth + 1);
                        if (!converted) {
                            seen.pop_back();
                            return Unexpected(Reflect::PrependErrorPath(std::move(converted).error(),
                                                                        "[" + std::to_string(i) + "]"));
                        }
                        out.push_back(std::move(*converted));
                    }
                    seen.pop_back();
                    return Reflect::BridgeValue{std::move(out)};
                }

                if (schema->kind == Reflect::SchemaKind::Tuple && value->IsArray()) {
                    const auto arr = value.As<v8::Array>();
                    for (const auto& prev: seen) {
                        if (prev->StrictEquals(arr)) {
                            return Reflect::BridgeUnexpected(Reflect::BridgeErrorCode::CircularReference,
                                                             "circular array reference");
                        }
                    }
                    seen.emplace_back(arr);
                    Reflect::BridgeValue::Array out;
                    out.reserve(arr->Length());
                    for (std::uint32_t i = 0; i < arr->Length(); ++i) {
                        v8::Local<v8::Value> elem;
                        if (!arr->Get(context, i).ToLocal(&elem)) {
                            seen.pop_back();
                            return Reflect::BridgeUnexpected(Reflect::BridgeErrorCode::ExecutionFailed,
                                                             "failed reading tuple element [" + std::to_string(i) +
                                                                     "]");
                        }
                        const Reflect::TypeSchema* itemSchema =
                                i < schema->itemTypes.size() ? schema->itemTypes[i] : nullptr;
                        auto converted = FromV8WithSchemaImpl(
                                isolate, context, elem, itemSchema, activeLease, snapshotPlainObjects, seen, depth + 1);
                        if (!converted) {
                            seen.pop_back();
                            return Unexpected(Reflect::PrependErrorPath(std::move(converted).error(),
                                                                        "[" + std::to_string(i) + "]"));
                        }
                        out.push_back(std::move(*converted));
                    }
                    seen.pop_back();
                    return Reflect::BridgeValue{std::move(out)};
                }

                if (schema->kind == Reflect::SchemaKind::Variant && value->IsObject() && !value->IsArray() &&
                    !value->IsFunction()) {
                    if (const auto obj = value.As<v8::Object>(); IsPlainJsDataObject(isolate, context, obj)) {
                        return SnapshotPlainObjectFromV8(
                                isolate, context, obj, nullptr, activeLease, true, seen, depth);
                    }
                }
            }

            if (snapshotPlainObjects && value->IsArray()) {
                const auto arr = value.As<v8::Array>();
                for (const auto& prev: seen) {
                    if (prev->StrictEquals(arr)) {
                        return Reflect::BridgeUnexpected(Reflect::BridgeErrorCode::CircularReference,
                                                         "circular array reference");
                    }
                }
                seen.emplace_back(arr);
                Reflect::BridgeValue::Array out;
                out.reserve(arr->Length());
                for (std::uint32_t i = 0; i < arr->Length(); ++i) {
                    v8::Local<v8::Value> elem;
                    if (!arr->Get(context, i).ToLocal(&elem)) {
                        seen.pop_back();
                        return Reflect::BridgeUnexpected(Reflect::BridgeErrorCode::ExecutionFailed,
                                                         "failed reading array element [" + std::to_string(i) + "]");
                    }
                    auto converted = FromV8WithSchemaImpl(
                            isolate, context, elem, nullptr, activeLease, snapshotPlainObjects, seen, depth + 1);
                    if (!converted) {
                        seen.pop_back();
                        return Unexpected(
                                Reflect::PrependErrorPath(std::move(converted).error(), "[" + std::to_string(i) + "]"));
                    }
                    out.push_back(std::move(*converted));
                }
                seen.pop_back();
                return Reflect::BridgeValue{std::move(out)};
            }

            if (snapshotPlainObjects && value->IsObject()) {
                if (const auto obj = value.As<v8::Object>(); IsPlainJsDataObject(isolate, context, obj)) {
                    return SnapshotPlainObjectFromV8(
                            isolate, context, obj, nullptr, activeLease, snapshotPlainObjects, seen, depth);
                }
            }

            return FromV8Impl(isolate, context, value, activeLease, seen, depth);
        }

    } // namespace

    auto FromV8Impl(v8::Isolate*                        isolate,
                    const v8::Local<v8::Context>        context,
                    const v8::Local<v8::Value>          value,
                    Reflect::BorrowLease*               activeLease,
                    std::vector<v8::Local<v8::Object>>& seen,
                    const std::size_t                   depth) -> Expected<Reflect::BridgeValue> {
        if (depth > kMaxBridgeDepth) {
            return Reflect::BridgeUnexpected(Reflect::BridgeErrorCode::DepthExceeded,
                                             "maximum object nesting depth (64) exceeded");
        }
        if (value.IsEmpty() || value->IsUndefined() || value->IsNull()) {
            return Reflect::BridgeValue{nullptr};
        }
        if (value->IsBoolean()) {
            return Reflect::BridgeValue{value->BooleanValue(isolate)};
        }
        if (value->IsInt32()) {
            return Reflect::BridgeValue{static_cast<std::int64_t>(value.As<v8::Int32>()->Value())};
        }
        if (value->IsUint32()) {
            return Reflect::BridgeValue{static_cast<std::uint64_t>(value.As<v8::Uint32>()->Value())};
        }
        if (value->IsNumber()) {
            const double d = value.As<v8::Number>()->Value();
            if (std::isfinite(d) && std::trunc(d) == d && d >= static_cast<double>(kMinSafeJsInt) &&
                d <= static_cast<double>(kMaxSafeJsInt)) {
                return Reflect::BridgeValue{static_cast<std::int64_t>(d)};
            }
            return Reflect::BridgeValue{d};
        }
        if (value->IsBigInt()) {
            const auto bg       = value.As<v8::BigInt>();
            bool       lossless = false;
            const auto signedV  = bg->Int64Value(&lossless);
            if (lossless) {
                return Reflect::BridgeValue{signedV};
            }
            const auto unsignedV = bg->Uint64Value(&lossless);
            if (lossless) {
                return Reflect::BridgeValue{unsignedV};
            }
            return Reflect::BridgeUnexpected(Reflect::BridgeErrorCode::IntegerOverflow,
                                             "BigInt value exceeds 64-bit integer range");
        }
        if (value->IsString()) {
            return Reflect::BridgeValue{ToUtf8(isolate, value)};
        }

        if (value->IsArrayBufferView()) {
            return WrapArrayBufferViewToBridge(value.As<v8::ArrayBufferView>());
        }
        if (value->IsArrayBuffer()) {
            return WrapArrayBufferToBridge(value.As<v8::ArrayBuffer>());
        }
        if (value->IsSharedArrayBuffer()) {
            return WrapSharedArrayBufferToBridge(value.As<v8::SharedArrayBuffer>());
        }
        if (value->IsPromise()) {
            return WrapV8PromiseToBridgeAsync(isolate, context, value.As<v8::Promise>(), activeLease, seen, depth);
        }

        if (value->IsFunction()) {
            const auto fn      = value.As<v8::Function>();
            const auto privKey = CallablePrivateKey(isolate);
            bool       hasPriv = false;
            if (fn->HasPrivate(context, privKey).To(&hasPriv) && hasPriv) {
                v8::Local<v8::Value> extVal;
                if (fn->GetPrivate(context, privKey).ToLocal(&extVal) && extVal->IsExternal()) {
                    if (const auto* rec = static_cast<CppCallableRecord*>(extVal.As<v8::External>()->Value());
                        rec != nullptr && rec->callable) {
                        return Reflect::BridgeValue{rec->callable};
                    }
                }
            }
            return Reflect::BridgeValue{MakeJsBridgeCallable(isolate, context, fn)};
        }

        if (value->IsArray()) {
            const auto arr = value.As<v8::Array>();
            for (const auto& prev: seen) {
                if (prev->StrictEquals(arr)) {
                    return Reflect::BridgeUnexpected(Reflect::BridgeErrorCode::CircularReference,
                                                     "circular array reference");
                }
            }
            seen.emplace_back(arr);
            Reflect::BridgeValue::Array out;
            out.reserve(arr->Length());
            for (std::uint32_t i = 0; i < arr->Length(); ++i) {
                v8::Local<v8::Value> elem;
                if (!arr->Get(context, i).ToLocal(&elem)) {
                    seen.pop_back();
                    return Reflect::BridgeUnexpected(Reflect::BridgeErrorCode::ExecutionFailed,
                                                     "failed reading array element [" + std::to_string(i) + "]");
                }
                auto converted = FromV8Impl(isolate, context, elem, activeLease, seen, depth + 1);
                if (!converted) {
                    seen.pop_back();
                    return Unexpected(
                            Reflect::PrependErrorPath(std::move(converted).error(), "[" + std::to_string(i) + "]"));
                }
                out.push_back(std::move(*converted));
            }
            seen.pop_back();
            return Reflect::BridgeValue{std::move(out)};
        }

        if (value->IsObject()) {
            const auto obj = value.As<v8::Object>();
            if (const auto* rec = UnwrapNativeRecord(isolate, context, obj); rec != nullptr) {
                if (rec->sharedCell) {
                    return Reflect::BridgeValue{rec->sharedCell};
                }
                if (rec->borrowed.has_value()) {
                    return Reflect::BridgeValue{*rec->borrowed};
                }
                return Reflect::BridgeUnexpected(Reflect::BridgeErrorCode::ObjectRevoked,
                                                 "object is no longer available");
            }
            return Reflect::BridgeValue{MakeJsRemoteObject(isolate, context, obj)};
        }

        return Reflect::BridgeValue{nullptr};
    }

} // namespace Detail

auto BridgeValueToV8(v8::Isolate*                 isolate,
                     const v8::Local<v8::Context> context,
                     const Reflect::BridgeValue&  value,
                     const std::size_t            depth) -> Expected<v8::Local<v8::Value>> {
    if (depth > Detail::kMaxBridgeDepth) {
        return Reflect::BridgeUnexpected(Reflect::BridgeErrorCode::DepthExceeded,
                                         "maximum object nesting depth (64) exceeded");
    }

    return std::visit(
            [&]<class Alt>(const Alt& alt) -> Expected<v8::Local<v8::Value>> {
                if constexpr (std::same_as<Alt, std::nullptr_t>) {
                    return v8::Local<v8::Value>{v8::Null(isolate)};
                } else if constexpr (std::same_as<Alt, bool>) {
                    return v8::Local<v8::Value>{v8::Boolean::New(isolate, alt)};
                } else if constexpr (std::same_as<Alt, std::int64_t>) {
                    if (alt >= Detail::kMinSafeJsInt && alt <= Detail::kMaxSafeJsInt) {
                        return v8::Local<v8::Value>{v8::Number::New(isolate, static_cast<double>(alt))};
                    }
                    return v8::Local<v8::Value>{v8::BigInt::New(isolate, alt)};
                } else if constexpr (std::same_as<Alt, std::uint64_t>) {
                    if (alt <= Detail::kMaxSafeJsUint) {
                        return v8::Local<v8::Value>{v8::Number::New(isolate, static_cast<double>(alt))};
                    }
                    return v8::Local<v8::Value>{v8::BigInt::NewFromUnsigned(isolate, alt)};
                } else if constexpr (std::same_as<Alt, double>) {
                    return v8::Local<v8::Value>{v8::Number::New(isolate, alt)};
                } else if constexpr (std::same_as<Alt, std::string>) {
                    return v8::Local<v8::Value>{V8Str(isolate, alt)};
                } else if constexpr (std::same_as<Alt, Reflect::BridgeValue::Bytes>) {
                    const auto ab = v8::ArrayBuffer::New(isolate, alt.size());
                    if (!alt.empty()) {
                        if (const auto store = ab->GetBackingStore(); store && store->Data() != nullptr) {
                            std::memcpy(store->Data(), alt.data(), alt.size());
                        }
                    }
                    return v8::Local<v8::Value>{v8::Uint8Array::New(ab, 0, alt.size())};
                } else if constexpr (std::same_as<Alt, Reflect::BridgeTypedBytes>) {
                    return Detail::TypedBytesToV8(isolate, alt);
                } else if constexpr (std::same_as<Alt, Reflect::BridgeValue::Array>) {
                    std::vector<v8::Local<v8::Value>> elems;
                    elems.reserve(alt.size());
                    for (std::size_t i = 0; i < alt.size(); ++i) {
                        auto elem = BridgeValueToV8(isolate, context, alt[i], depth + 1);
                        if (!elem) {
                            return Unexpected(
                                    Reflect::PrependErrorPath(std::move(elem).error(), "[" + std::to_string(i) + "]"));
                        }
                        elems.push_back(*elem);
                    }
                    return v8::Local<v8::Value>{
                            v8::Array::New(isolate, elems.empty() ? nullptr : elems.data(), elems.size())};
                } else if constexpr (std::same_as<Alt, Reflect::BridgeValue::Object>) {
                    if (alt.empty()) {
                        return v8::Local<v8::Value>{v8::Object::New(isolate)};
                    }
                    bool uniqueKeys = alt.size() <= 32;
                    if (uniqueKeys) {
                        for (std::size_t i = 1; i < alt.size() && uniqueKeys; ++i) {
                            for (std::size_t j = 0; j < i; ++j) {
                                if (alt[i].first == alt[j].first) {
                                    uniqueKeys = false;
                                    break;
                                }
                            }
                        }
                    }
                    if (uniqueKeys) {
                        std::array<v8::Local<v8::Name>, 32>  names{};
                        std::array<v8::Local<v8::Value>, 32> values{};
                        for (std::size_t i = 0; i < alt.size(); ++i) {
                            auto prop = BridgeValueToV8(isolate, context, alt[i].second, depth + 1);
                            if (!prop) {
                                return Unexpected(
                                        Reflect::PrependErrorPath(std::move(prop).error(), "." + alt[i].first));
                            }
                            names[i]  = Detail::InternKey(isolate, alt[i].first);
                            values[i] = *prop;
                        }
                        const auto objectProto = Alka::Detail::prototypeOf(v8::Object::New(isolate));
                        return v8::Local<v8::Value>{
                                v8::Object::New(isolate, objectProto, names.data(), values.data(), alt.size())};
                    }

                    const auto obj = v8::Object::New(isolate);
                    for (const auto& [k, v]: alt) {
                        auto prop = BridgeValueToV8(isolate, context, v, depth + 1);
                        if (!prop) {
                            return Unexpected(Reflect::PrependErrorPath(std::move(prop).error(), "." + k));
                        }
                        if (!obj->CreateDataProperty(context, Detail::InternKey(isolate, k), *prop).FromMaybe(false)) {
                            return Reflect::BridgeUnexpected(Reflect::BridgeErrorCode::ExecutionFailed,
                                                             "failed to define property '" + k + "'");
                        }
                    }
                    return v8::Local<v8::Value>{obj};
                } else if constexpr (std::same_as<Alt, std::shared_ptr<Reflect::RevocableObjectCell>>) {
                    if (!alt) {
                        return v8::Local<v8::Value>{v8::Null(isolate)};
                    }
                    const auto* desc = alt->descriptor();
                    if (!alt->alive() || desc == nullptr) {
                        return Reflect::BridgeUnexpected(Reflect::BridgeErrorCode::ObjectRevoked,
                                                         "object '" + std::string(alt->typeName()) +
                                                                 "' is no longer available");
                    }
                    const Detail::IdentityCacheKey key{desc, alt->identityKey(), alt->isConst()};
                    if (auto* st = Detail::TryGetIsolateState(isolate); st != nullptr) {
                        if (const auto cacheIt = st->identityCache.find(key); cacheIt != st->identityCache.end()) {
                            auto* cachedRec = cacheIt->second;
                            if (cachedRec != nullptr && !cachedRec->weakSelf.IsEmpty() && cachedRec->sharedCell &&
                                cachedRec->sharedCell->alive()) {
                                return v8::Local<v8::Value>{cachedRec->weakSelf.Get(isolate)};
                            }
                            if (cachedRec != nullptr) {
                                cachedRec->inCache = false;
                            }
                            st->identityCache.erase(cacheIt);
                        }
                    }
                    auto rec        = std::make_unique<Detail::NativeWrapperRecord>();
                    rec->isolate    = isolate;
                    rec->sharedCell = alt;
                    rec->cacheKey   = key;
                    rec->inCache    = true;
                    return Detail::InstantiateNativeWrapper(isolate, context, desc, std::move(rec));
                } else if constexpr (std::same_as<Alt, Reflect::BorrowedObjectHandle>) {
                    if (alt.rawPtr == nullptr) {
                        return v8::Local<v8::Value>{v8::Null(isolate)};
                    }
                    if (!alt.alive() || alt.descriptor == nullptr) {
                        return Reflect::BridgeUnexpected(Reflect::BridgeErrorCode::BorrowExpired,
                                                         "borrowed object has expired");
                    }
                    auto rec      = std::make_unique<Detail::NativeWrapperRecord>();
                    rec->isolate  = isolate;
                    rec->borrowed = alt;
                    rec->inCache  = false;
                    return Detail::InstantiateNativeWrapper(isolate, context, alt.descriptor, std::move(rec));
                } else if constexpr (std::same_as<Alt, Reflect::RemoteObject>) {
                    if (!alt) {
                        return v8::Local<v8::Value>{v8::Null(isolate)};
                    }
                    if (auto unwrapped = Detail::TryUnwrapJsRemoteObject(isolate, alt); unwrapped.has_value()) {
                        return v8::Local<v8::Value>{*unwrapped};
                    }
                    auto keys = alt->propertyNames();
                    if (!keys) {
                        return Unexpected(std::move(keys).error());
                    }
                    const auto obj = v8::Object::New(isolate);
                    for (const auto& k: *keys) {
                        auto v = alt->getProperty(k);
                        if (!v) {
                            return Unexpected(Reflect::PrependErrorPath(std::move(v).error(), "." + k));
                        }
                        auto jsV = BridgeValueToV8(isolate, context, *v, depth + 1);
                        if (!jsV) {
                            return Unexpected(Reflect::PrependErrorPath(std::move(jsV).error(), "." + k));
                        }
                        if (!obj->CreateDataProperty(context, Detail::InternKey(isolate, k), *jsV).FromMaybe(false)) {
                            return Reflect::BridgeUnexpected(Reflect::BridgeErrorCode::ExecutionFailed,
                                                             "failed to define property '" + k + "'");
                        }
                    }
                    return v8::Local<v8::Value>{obj};
                } else if constexpr (std::same_as<Alt, Reflect::BridgeCallable>) {
                    if (!alt) {
                        return v8::Local<v8::Value>{v8::Null(isolate)};
                    }
                    if (auto unwrapped = Detail::TryUnwrapJsBridgeCallable(isolate, alt); unwrapped.has_value()) {
                        return v8::Local<v8::Value>{*unwrapped};
                    }
                    auto rec          = std::make_unique<Detail::CppCallableRecord>();
                    rec->isolate      = isolate;
                    rec->callable     = alt;
                    auto*      rawRec = rec.get();
                    const auto fn =
                            MakeFn(context, &Detail::CppCallableV8Trampoline, v8::External::New(isolate, rawRec));
                    if (fn.IsEmpty() || !fn->SetPrivate(context,
                                                        Detail::CallablePrivateKey(isolate),
                                                        v8::External::New(isolate, rawRec))
                                                 .FromMaybe(false)) {
                        return Reflect::BridgeUnexpected(Reflect::BridgeErrorCode::ExecutionFailed,
                                                         "failed to wrap callback");
                    }
                    rawRec->weakFn.Reset(isolate, fn);
                    rawRec->weakFn.SetWeak(rawRec, &Detail::OnCallableWeakCallback, v8::WeakCallbackType::kParameter);
                    Detail::StateForIsolate(isolate).callables.emplace(rawRec, std::move(rec));
                    return v8::Local<v8::Value>{fn};
                } else if constexpr (std::same_as<Alt, Reflect::BridgeAsync>) {
                    return Detail::BridgeAsyncToV8Promise(isolate, context, alt);
                } else {
                    static_assert(sizeof(Alt) == 0, "Unhandled BridgeValue alternative");
                }
            },
            value.data);
}

auto BridgeValueFromV8(v8::Isolate*                 isolate,
                       const v8::Local<v8::Context> context,
                       const v8::Local<v8::Value>   value,
                       Reflect::BorrowLease*        activeLease) -> Expected<Reflect::BridgeValue> {
    std::vector<v8::Local<v8::Object>> seen;
    return Detail::FromV8Impl(isolate, context, value, activeLease, seen, 0);
}

auto BridgeValueFromV8WithSchema(v8::Isolate*                 isolate,
                                 const v8::Local<v8::Context> context,
                                 const v8::Local<v8::Value>   value,
                                 const Reflect::TypeSchema*   schema,
                                 Reflect::BorrowLease*        activeLease,
                                 const bool                   snapshotPlainObjects) -> Expected<Reflect::BridgeValue> {
    std::vector<v8::Local<v8::Object>> seen;
    return Detail::FromV8WithSchemaImpl(isolate, context, value, schema, activeLease, snapshotPlainObjects, seen, 0);
}

auto WriteBridgeFieldsToV8Object(v8::Isolate*                 isolate,
                                 const v8::Local<v8::Context> context,
                                 const v8::Local<v8::Object>  target,
                                 const Reflect::BridgeValue&  updated) -> Expected<void> {
    const auto* fields = std::get_if<Reflect::BridgeValue::Object>(&updated.data);
    if (fields == nullptr) {
        return {};
    }
    const v8::TryCatch tryCatch(isolate);
    for (const auto& [k, v]: *fields) {
        auto jsVal = BridgeValueToV8(isolate, context, v);
        if (!jsVal) {
            return Unexpected(Reflect::PrependErrorPath(std::move(jsVal).error(), "." + k));
        }
        bool ok = false;
        if (!target->Set(context, Detail::InternKey(isolate, k), *jsVal).To(&ok) || !ok) {
            return Reflect::BridgeUnexpected(Reflect::BridgeErrorCode::ExecutionFailed,
                                             tryCatch.HasCaught() ? ExtractExceptionMessage(isolate, context, tryCatch)
                                                                  : "failed to update field '" + k + "'");
        }
    }
    return {};
}

} // namespace CloverNT::Core::JsHost
