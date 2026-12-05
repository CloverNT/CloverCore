#include <CloverNT/Core/Bindings/StorageBinding.hpp>
#include <CloverNT/Core/Modules/PluginRuntime/Bridge/ReflectBridge.hpp>

#include <Alka/Alka.hpp>

#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace CloverNT::Core::Modules::bridge {

auto PluginStorageApi::filePath() const -> std::string {
    return mStorage ? mStorage->filePath().string() : std::string{};
}

bool PluginStorageApi::has(std::string key) const {
    return mStorage && mStorage->has(key);
}

auto PluginStorageApi::keys() const -> std::vector<std::string> {
    return mStorage ? mStorage->keys() : std::vector<std::string>{};
}

auto PluginStorageApi::get(const Alka::CallInfo& call, std::string key, std::optional<Alka::Value> fallback) const
        -> Alka::Value {
    v8::Isolate* const isolate = call.mIsolate != nullptr ? call.mIsolate : v8::Isolate::GetCurrent();
    const auto         context = !call.mContext.IsEmpty() ? call.mContext : isolate->GetCurrentContext();
    Alka::ConvertCtx   cx{isolate, context};

    if (mStorage) {
        if (const auto raw = mStorage->getRaw(key); raw.has_value()) {
            const auto jsVal = bridgeValueToV8(isolate, context, *raw);
            if (!jsVal) {
                throw Alka::JsException(jsVal.error().message);
            }
            return Alka::Value{cx, *jsVal};
        }
    }
    if (fallback && fallback->valid() && fallback->belongsTo(isolate)) {
        return std::move(*fallback);
    }
    return Alka::Value{cx, v8::Undefined(isolate)};
}

void PluginStorageApi::set(const Alka::CallInfo& call, std::string key, Alka::Value value) {
    if (!mStorage) {
        return;
    }
    v8::Isolate* const isolate = call.mIsolate != nullptr ? call.mIsolate : v8::Isolate::GetCurrent();
    const auto         context = !call.mContext.IsEmpty() ? call.mContext : isolate->GetCurrentContext();
    const auto         rawVal =
            value.valid() && value.belongsTo(isolate) ? value.local(isolate) : v8::Undefined(isolate).As<v8::Value>();
    if (rawVal->IsUndefined()) {
        (void) mStorage->remove(key);
        return;
    }
    auto bv = bridgeValueFromV8WithSchema(isolate, context, rawVal, nullptr, nullptr, /*snapshotPlainObjects=*/true);
    if (!bv) {
        throw Alka::JsException(bv.error().message);
    }
    if (const auto res = mStorage->setRaw(key, *bv); !res) {
        throw Alka::JsException(res.error().message);
    }
}

bool PluginStorageApi::remove(std::string key) {
    return mStorage && mStorage->remove(key);
}

void PluginStorageApi::clear() {
    if (!mStorage) {
        return;
    }
    if (const auto res = mStorage->clear(); !res) {
        throw Alka::JsException(res.error().message);
    }
}

void PluginStorageApi::reload() {
    if (!mStorage) {
        return;
    }
    if (const auto res = mStorage->reload(); !res) {
        throw Alka::JsException(res.error().message);
    }
}

void PluginStorageApi::flush() {
    if (!mStorage) {
        return;
    }
    if (const auto res = mStorage->flush(); !res) {
        throw Alka::JsException(res.error().message);
    }
}

void PluginConfigApi::setDefaults(Reflect::BridgeValue defaults) {
    if (mConfig) {
        (void) mConfig->ensureDefaults(defaults);
    }
    mDefaults = std::move(defaults);
}

auto PluginConfigApi::filePath() const -> std::string {
    return mConfig ? mConfig->filePath().string() : std::string{};
}

auto PluginConfigApi::all(const Alka::CallInfo& call) const -> Alka::Value {
    v8::Isolate* const isolate = call.mIsolate != nullptr ? call.mIsolate : v8::Isolate::GetCurrent();
    const auto         context = !call.mContext.IsEmpty() ? call.mContext : isolate->GetCurrentContext();
    Alka::ConvertCtx   cx{isolate, context};
    if (!mConfig) {
        return Alka::Value{cx, v8::Object::New(isolate)};
    }
    const auto merged = mConfig->getAll(mDefaults ? &*mDefaults : nullptr);
    const auto jsVal  = bridgeValueToV8(isolate, context, merged);
    if (!jsVal) {
        throw Alka::JsException(jsVal.error().message);
    }
    return Alka::Value{cx, *jsVal};
}

auto PluginConfigApi::get(const Alka::CallInfo& call, std::string key, std::optional<Alka::Value> fallback) const
        -> Alka::Value {
    v8::Isolate* const isolate = call.mIsolate != nullptr ? call.mIsolate : v8::Isolate::GetCurrent();
    const auto         context = !call.mContext.IsEmpty() ? call.mContext : isolate->GetCurrentContext();
    Alka::ConvertCtx   cx{isolate, context};

    if (mConfig) {
        if (const auto field = mConfig->getField(key, mDefaults ? &*mDefaults : nullptr); field.has_value()) {
            const auto jsVal = bridgeValueToV8(isolate, context, *field);
            if (!jsVal) {
                throw Alka::JsException(jsVal.error().message);
            }
            return Alka::Value{cx, *jsVal};
        }
    }
    if (fallback && fallback->valid() && fallback->belongsTo(isolate)) {
        return std::move(*fallback);
    }
    return Alka::Value{cx, v8::Undefined(isolate)};
}

void PluginConfigApi::set(const Alka::CallInfo& call, std::string key, Alka::Value value) {
    if (!mConfig) {
        return;
    }
    v8::Isolate* const isolate = call.mIsolate != nullptr ? call.mIsolate : v8::Isolate::GetCurrent();
    const auto         context = !call.mContext.IsEmpty() ? call.mContext : isolate->GetCurrentContext();
    const auto         rawVal =
            value.valid() && value.belongsTo(isolate) ? value.local(isolate) : v8::Undefined(isolate).As<v8::Value>();
    auto bv = bridgeValueFromV8WithSchema(isolate, context, rawVal, nullptr, nullptr, /*snapshotPlainObjects=*/true);
    if (!bv) {
        throw Alka::JsException(bv.error().message);
    }
    if (const auto res = mConfig->setField(key, *bv); !res) {
        throw Alka::JsException(res.error().message);
    }
}

void PluginConfigApi::patch(const Alka::CallInfo& call, Alka::Value partial) {
    if (!mConfig) {
        return;
    }
    v8::Isolate* const isolate = call.mIsolate != nullptr ? call.mIsolate : v8::Isolate::GetCurrent();
    const auto         context = !call.mContext.IsEmpty() ? call.mContext : isolate->GetCurrentContext();
    const auto         rawVal  = partial.valid() && partial.belongsTo(isolate) ? partial.local(isolate)
                                                                               : v8::Undefined(isolate).As<v8::Value>();
    auto bv = bridgeValueFromV8WithSchema(isolate, context, rawVal, nullptr, nullptr, /*snapshotPlainObjects=*/true);
    if (!bv) {
        throw Alka::JsException(bv.error().message);
    }
    if (const auto res = mConfig->patch(*bv); !res) {
        throw Alka::JsException(res.error().message);
    }
}

void PluginConfigApi::reload() {
    if (!mConfig) {
        return;
    }
    if (const auto res = mConfig->reload(); !res) {
        throw Alka::JsException(res.error().message);
    }
}

void PluginConfigApi::save() {
    if (!mConfig) {
        return;
    }
    if (const auto res = mConfig->save(); !res) {
        throw Alka::JsException(res.error().message);
    }
}

} // namespace CloverNT::Core::Modules::bridge
