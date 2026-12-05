#include <CloverNT/Core/Nt/Protocol/MediaInspector.hpp>
#include <CloverNT/Core/Nt/Session/NtKernelDispatcher.hpp>

#include <cmath>
#include <format>

namespace CloverNT::Core::NtEngine {

namespace {

    [[nodiscard]] auto stripServicePrefix(std::string_view name) -> std::string {
        if (name.starts_with("nodeIKernel")) {
            name.remove_prefix(11);
        } else if (name.starts_with("NodeIKernel")) {
            name.remove_prefix(11);
        } else if (name.starts_with("IKernel")) {
            name.remove_prefix(7);
        } else if (name.starts_with("get") && name.size() > 3 && name[3] >= 'A' && name[3] <= 'Z') {
            name.remove_prefix(3);
        }
        return std::string{name};
    }

} // namespace

void forEachV8MapOrObject(v8::Isolate*                                                  isolate,
                          const v8::Local<v8::Context>                                  ctx,
                          const v8::Local<v8::Value>                                    mapOrObj,
                          const std::function<void(std::string, v8::Local<v8::Value>)>& visitor) {
    if (mapOrObj.IsEmpty() || !visitor) {
        return;
    }
    if (mapOrObj->IsMap()) {
        const auto flat = mapOrObj.As<v8::Map>()->AsArray();
        const auto len  = flat->Length();
        for (std::uint32_t i = 0; i + 1 < len; i += 2) {
            v8::Local<v8::Value> kVal;
            v8::Local<v8::Value> vVal;
            if (flat->Get(ctx, i).ToLocal(&kVal) && flat->Get(ctx, i + 1).ToLocal(&vVal)) {
                visitor(toUtf8(isolate, kVal), vVal);
            }
        }
        return;
    }
    if (mapOrObj->IsObject() && !mapOrObj->IsArray()) {
        const auto           obj = mapOrObj.As<v8::Object>();
        v8::Local<v8::Array> names;
        if (!obj->GetOwnPropertyNames(ctx).ToLocal(&names)) {
            return;
        }
        for (std::uint32_t i = 0; i < names->Length(); ++i) {
            v8::Local<v8::Value> kVal;
            v8::Local<v8::Value> vVal;
            if (names->Get(ctx, i).ToLocal(&kVal) && obj->Get(ctx, kVal).ToLocal(&vVal)) {
                if (!vVal->IsFunction()) {
                    visitor(toUtf8(isolate, kVal), vVal);
                }
            }
        }
    }
}

auto lookupV8MapOrObject(v8::Isolate*                 isolate,
                         const v8::Local<v8::Context> ctx,
                         const v8::Local<v8::Value>   mapOrObj,
                         const std::string_view       key) -> v8::Local<v8::Value> {
    if (mapOrObj.IsEmpty() || key.empty()) {
        return {};
    }
    if (mapOrObj->IsMap()) {
        const auto           mapObj = mapOrObj.As<v8::Map>();
        v8::Local<v8::Value> got;
        if (mapObj->Get(ctx, v8Str(isolate, key)).ToLocal(&got) && !got.IsEmpty() && !got->IsUndefined()) {
            return got;
        }
        try {
            if (const auto numKey = std::stoll(std::string{key});
                mapObj->Get(ctx, v8::Number::New(isolate, static_cast<double>(numKey))).ToLocal(&got) &&
                !got.IsEmpty() && !got->IsUndefined()) {
                return got;
            }
        } catch (...) {}
        return {};
    }
    if (mapOrObj->IsObject()) {
        return getProp(ctx, mapOrObj.As<v8::Object>(), key);
    }
    return {};
}

auto v8ToJson(v8::Isolate* isolate, const v8::Local<v8::Context> ctx, const v8::Local<v8::Value> val, const int depth)
        -> nlohmann::json {
    if (val.IsEmpty() || val->IsUndefined() || val->IsNull() || depth > 16) {
        return nullptr;
    }
    if (val->IsBoolean()) {
        return val->BooleanValue(isolate);
    }
    if (val->IsInt32()) {
        return val.As<v8::Int32>()->Value();
    }
    if (val->IsUint32()) {
        return val.As<v8::Uint32>()->Value();
    }
    if (val->IsNumber()) {
        const double d = val.As<v8::Number>()->Value();
        if (!std::isfinite(d)) {
            return nullptr;
        }
        double intPart = 0.0;
        if (std::modf(d, &intPart) == 0.0 && d >= -9007199254740991.0 && d <= 9007199254740991.0) {
            return static_cast<std::int64_t>(d);
        }
        return d;
    }
    if (val->IsBigInt()) {
        bool       lossless = false;
        const auto i64      = val.As<v8::BigInt>()->Int64Value(&lossless);
        if (lossless) {
            return i64;
        }
        return toUtf8(isolate, val);
    }
    if (val->IsString()) {
        return toUtf8(isolate, val);
    }
    if (val->IsArrayBufferView()) {
        return nlohmann::json{{"$bytes", bytesToHex(extractV8Bytes(val))}};
    }
    if (val->IsArrayBuffer()) {
        const auto      ab = val.As<v8::ArrayBuffer>();
        const std::span sp{static_cast<const std::uint8_t*>(ab->Data()), ab->ByteLength()};
        return nlohmann::json{{"$bytes", bytesToHex(sp)}};
    }
    if (val->IsMap()) {
        nlohmann::json out  = nlohmann::json::object();
        const auto     flat = val.As<v8::Map>()->AsArray();
        const auto     len  = flat->Length();
        for (std::uint32_t i = 0; i + 1 < len; i += 2) {
            v8::Local<v8::Value> kVal;
            v8::Local<v8::Value> vVal;
            if (flat->Get(ctx, i).ToLocal(&kVal) && flat->Get(ctx, i + 1).ToLocal(&vVal)) {
                if (!vVal->IsFunction()) {
                    out[toUtf8(isolate, kVal)] = v8ToJson(isolate, ctx, vVal, depth + 1);
                }
            }
        }
        return out;
    }
    if (val->IsSet()) {
        nlohmann::json out  = nlohmann::json::array();
        const auto     flat = val.As<v8::Set>()->AsArray();
        for (std::uint32_t i = 0; i < flat->Length(); ++i) {
            v8::Local<v8::Value> elem;
            if (flat->Get(ctx, i).ToLocal(&elem) && !elem->IsFunction()) {
                out.push_back(v8ToJson(isolate, ctx, elem, depth + 1));
            }
        }
        return out;
    }
    if (val->IsArray()) {
        nlohmann::json out = nlohmann::json::array();
        const auto     arr = val.As<v8::Array>();
        for (std::uint32_t i = 0; i < arr->Length(); ++i) {
            v8::Local<v8::Value> elem;
            if (arr->Get(ctx, i).ToLocal(&elem)) {
                out.push_back(v8ToJson(isolate, ctx, elem, depth + 1));
            }
        }
        return out;
    }
    if (val->IsObject() && !val->IsFunction()) {
        nlohmann::json       out = nlohmann::json::object();
        const auto           obj = val.As<v8::Object>();
        v8::Local<v8::Array> names;
        if (obj->GetOwnPropertyNames(ctx).ToLocal(&names)) {
            for (std::uint32_t i = 0; i < names->Length(); ++i) {
                v8::Local<v8::Value> kVal;
                v8::Local<v8::Value> vVal;
                if (names->Get(ctx, i).ToLocal(&kVal) && obj->Get(ctx, kVal).ToLocal(&vVal)) {
                    if (!vVal->IsFunction() && !vVal->IsUndefined()) {
                        out[toUtf8(isolate, kVal)] = v8ToJson(isolate, ctx, vVal, depth + 1);
                    }
                }
            }
        }
        return out;
    }
    return nullptr;
}

auto jsonToV8(v8::Isolate* isolate, const v8::Local<v8::Context> ctx, const nlohmann::json& j) -> v8::Local<v8::Value> {
    if (j.is_null()) {
        return v8::Null(isolate);
    }
    if (j.is_boolean()) {
        return v8::Boolean::New(isolate, j.get<bool>());
    }
    if (j.is_number_integer()) {
        const auto v = j.get<std::int64_t>();
        if (v >= -9007199254740991LL && v <= 9007199254740991LL) {
            return v8::Number::New(isolate, static_cast<double>(v));
        }
        return v8::BigInt::New(isolate, v);
    }
    if (j.is_number_unsigned()) {
        const auto v = j.get<std::uint64_t>();
        if (v <= 9007199254740991ULL) {
            return v8::Number::New(isolate, static_cast<double>(v));
        }
        return v8::BigInt::NewFromUnsigned(isolate, v);
    }
    if (j.is_number_float()) {
        return v8::Number::New(isolate, j.get<double>());
    }
    if (j.is_string()) {
        return v8Str(isolate, j.get_ref<const std::string&>());
    }
    if (j.is_array()) {
        const auto arr = v8::Array::New(isolate, static_cast<int>(j.size()));
        for (std::size_t i = 0; i < j.size(); ++i) {
            (void) arr->Set(ctx, static_cast<std::uint32_t>(i), jsonToV8(isolate, ctx, j[i]));
        }
        return arr;
    }
    if (j.is_object()) {
        if (j.size() == 1) {
            if (const auto it = j.find("$bytes"); it != j.end() && it->is_string()) {
                return makeV8Uint8Array(isolate, hexToBytes(it->get_ref<const std::string&>()));
            }
            if (const auto it = j.find("$base64"); it != j.end() && it->is_string()) {
                if (const auto decoded = base64Decode(it->get_ref<const std::string&>())) {
                    return makeV8Uint8Array(isolate, *decoded);
                }
                return makeV8Uint8Array(isolate, {});
            }
            if (const auto it = j.find("$set"); it != j.end() && it->is_array()) {
                auto set = v8::Set::New(isolate);
                for (const auto& item: *it) {
                    (void) set->Add(ctx, jsonToV8(isolate, ctx, item)).ToLocal(&set);
                }
                return set;
            }
            if (const auto it = j.find("$map"); it != j.end() && it->is_object()) {
                auto map = v8::Map::New(isolate);
                for (const auto& [k, v]: it->items()) {
                    (void) map->Set(ctx, v8Str(isolate, k), jsonToV8(isolate, ctx, v)).ToLocal(&map);
                }
                return map;
            }
            if (const auto it = j.find("$bigint"); it != j.end()) {
                if (it->is_number_integer()) {
                    return v8::BigInt::New(isolate, it->get<std::int64_t>());
                }
                if (it->is_string()) {
                    try {
                        return v8::BigInt::New(isolate, std::stoll(it->get<std::string>()));
                    } catch (...) {}
                }
            }
        }
        const auto obj = v8::Object::New(isolate);
        for (const auto& [k, v]: j.items()) {
            setProp(ctx, obj, k, jsonToV8(isolate, ctx, v));
        }
        return obj;
    }
    return v8::Undefined(isolate);
}

auto resolveKernelService(v8::Isolate* isolate, const v8::Local<v8::Context> ctx, const std::string_view serviceName)
        -> v8::Local<v8::Object> {
    auto& bridge = NtSessionBridge::instance();
    if (serviceName.empty()) {
        return {};
    }

    if (serviceName == "WrapperUtil" || serviceName == "NodeQQNTWrapperUtil" || serviceName == "nodeQQNTWrapperUtil") {
        return bridge.wrapperUtil(isolate, ctx);
    }
    if (serviceName == "Session" || serviceName == "NodeIQQNTWrapperSession") {
        return bridge.session(isolate);
    }
    if (serviceName == "GProSession" || serviceName == "NodeIQQGProWrapperSession") {
        return bridge.gproSession(isolate);
    }
    if (serviceName == "Engine" || serviceName == "NodeIQQNTWrapperEngine") {
        return bridge.engine(isolate);
    }
    if (serviceName == "O3MiscService" || serviceName == "NodeIO3MiscService") {
        return bridge.o3Service(isolate);
    }

    const auto baseName = stripServicePrefix(serviceName);
    if (baseName == "LoginService") {
        return bridge.loginService(isolate);
    }

    const std::string getter = serviceName.starts_with("get") ? std::string{serviceName} : ("get" + baseName);

    if (baseName == "ThirdPartySigService" || baseName == "ECDHService") {
        if (const auto engSvc = bridge.getEngineService(isolate, ctx, getter); !engSvc.IsEmpty()) {
            return engSvc;
        }
    }

    if (baseName == "GuildService" || baseName == "GProGuildMsgService" || baseName == "FeedChannelService" ||
        baseName == "DirectSessionService" || baseName == "GuildFileTransferService") {
        if (const auto gpSvc = bridge.getGProService(isolate, ctx, getter); !gpSvc.IsEmpty()) {
            return gpSvc;
        }
    }

    if (const auto sessSvc = bridge.getService(isolate, ctx, getter); !sessSvc.IsEmpty()) {
        return sessSvc;
    }

    if (const auto engSvc = bridge.getEngineService(isolate, ctx, getter); !engSvc.IsEmpty()) {
        return engSvc;
    }
    if (const auto gpSvc = bridge.getGProService(isolate, ctx, getter); !gpSvc.IsEmpty()) {
        return gpSvc;
    }
    return {};
}

auto invokeKernelJson(const std::string_view serviceName,
                      const std::string_view methodName,
                      const std::string_view argsJson) -> Async::Future<std::string> {
    nlohmann::json parsedArgs = nlohmann::json::array();
    if (!argsJson.empty()) {
        parsedArgs = nlohmann::json::parse(argsJson, nullptr, false);
        if (parsedArgs.is_discarded()) {
            return Async::Future<std::string>::rejected(makeError(ErrorCategory::General,
                                                                  CommonErrorCode::InvalidArgument,
                                                                  "invokeKernel argsJson is not valid JSON"));
        }
    }

    return callKernel<std::string>(
            serviceName,
            methodName,
            [parsedArgs = std::move(parsedArgs)](
                    v8::Isolate* iso, const v8::Local<v8::Context> ctx, std::vector<v8::Local<v8::Value>>& outArgs) {
                if (parsedArgs.is_array()) {
                    outArgs.reserve(parsedArgs.size());
                    for (const auto& item: parsedArgs) {
                        outArgs.push_back(jsonToV8(iso, ctx, item));
                    }
                } else if (!parsedArgs.is_null()) {
                    outArgs.push_back(jsonToV8(iso, ctx, parsedArgs));
                }
            },
            [](v8::Isolate* iso, const v8::Local<v8::Context> ctx, const v8::Local<v8::Value> resVal) -> std::string {
                return v8ToJson(iso, ctx, resVal).dump();
            },
            false);
}

} // namespace CloverNT::Core::NtEngine
