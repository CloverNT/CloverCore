#include <CloverNT/Core/Nt/Protocol/MediaInspector.hpp>
#include <CloverNT/Core/Nt/Protocol/OidbClient.hpp>
#include <CloverNT/Core/Nt/Services/ServiceCommon.hpp>
#include <CloverNT/Core/Nt/Session/NtEventRouter.hpp>
#include <CloverNT/Core/Nt/Session/NtKernelDispatcher.hpp>
#include <CloverNT/Core/Nt/Session/NtSessionBridge.hpp>
#include <CloverNT/Core/Nt/Store/NtStore.hpp>
#include <CloverNT/Nt/Services.hpp>

#include <array>
#include <atomic>
#include <format>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace CloverNT::Nt {

using namespace Core::Nt;

auto SettingService::getAutoLoginSwitch() const -> Async::Future<bool> {
    return CallKernel<bool>(
            "SettingService",
            "getAutoLoginSwitch",
            [](v8::Isolate*, v8::Local<v8::Context>, std::vector<v8::Local<v8::Value>>&) {},
            [](v8::Isolate* iso, const v8::Local<v8::Context> ctx, const v8::Local<v8::Value> val) {
                return val->IsObject() ? ToBool(iso, GetProperty(ctx, val.As<v8::Object>(), "state"), false) : false;
            });
}

auto SettingService::setAutoLoginSwitch(const bool enable) const -> Async::Future<> {
    return CallKernelVoid("SettingService",
                          "setAutoLoginSwitch",
                          [enable](v8::Isolate* iso, v8::Local<v8::Context>, std::vector<v8::Local<v8::Value>>& args) {
                              args.emplace_back(v8::Boolean::New(iso, enable));
                          });
}

auto SettingService::loadUnitedConfig(std::string group) const -> Async::Future<std::string> {
    return CallKernel<std::string>(
            "UnitedConfigService",
            "loadUnitedConfig",
            [group = std::move(group)](
                    v8::Isolate* iso, v8::Local<v8::Context>, std::vector<v8::Local<v8::Value>>& args) {
                args.emplace_back(V8Str(iso, group));
            },
            [](v8::Isolate* iso, const v8::Local<v8::Context> ctx, const v8::Local<v8::Value> val) {
                if (val->IsObject()) {
                    if (const auto cfg = GetProperty(ctx, val.As<v8::Object>(), "configData"); cfg->IsObject()) {
                        if (const auto content = GetProperty(ctx, cfg.As<v8::Object>(), "content");
                            content->IsString()) {
                            return ToUtf8(iso, content);
                        }
                        return V8ToJson(iso, ctx, cfg).dump();
                    }
                }
                return std::string{"{}"};
            });
}

auto SettingService::isUnitedConfigSwitchOn(std::string group) const -> Async::Future<bool> {
    return CallKernel<bool>(
            "UnitedConfigService",
            "isUnitedConfigSwitchOn",
            [group = std::move(group)](
                    v8::Isolate* iso, v8::Local<v8::Context>, std::vector<v8::Local<v8::Value>>& args) {
                args.emplace_back(V8Str(iso, group));
            },
            [](v8::Isolate* iso, const v8::Local<v8::Context> ctx, const v8::Local<v8::Value> val) {
                return val->IsObject() ? ToBool(iso, GetProperty(ctx, val.As<v8::Object>(), "isSwitchOn"), false)
                                       : false;
            });
}

auto CacheCleanService::scanCache() const -> Async::Future<std::int64_t> {
    return CallKernel<std::int64_t>(
            "SettingService",
            "scanCache",
            [](v8::Isolate*, v8::Local<v8::Context>, std::vector<v8::Local<v8::Value>>&) {},
            [](v8::Isolate*, const v8::Local<v8::Context> ctx, const v8::Local<v8::Value> val) {
                std::int64_t totalBytes = 0;
                if (val->IsObject()) {
                    if (const auto sizesVal = GetProperty(ctx, val.As<v8::Object>(), "size"); sizesVal->IsArray()) {
                        const auto arr = sizesVal.As<v8::Array>();
                        for (std::uint32_t i = 0; i < arr->Length(); ++i) {
                            v8::Local<v8::Value> slot;
                            if (arr->Get(ctx, i).ToLocal(&slot)) {
                                totalBytes += ToInt64(ctx, slot, 0);
                            }
                        }
                    }
                }
                return totalBytes;
            },
            false);
}

auto CacheCleanService::clearChatCache(std::vector<Peer> peers) const -> Async::Future<> {
    if (peers.empty()) {
        return CallKernelVoid("StorageCleanService",
                              "clearAllChatCacheInfo",
                              [](v8::Isolate*, v8::Local<v8::Context>, std::vector<v8::Local<v8::Value>>&) {});
    }
    return CallKernelVoid("StorageCleanService",
                          "clearChatCacheInfo",
                          [peers = std::move(peers)](v8::Isolate*                       iso,
                                                     const v8::Local<v8::Context>       ctx,
                                                     std::vector<v8::Local<v8::Value>>& args) {
                              const auto chats = v8::Array::New(iso, static_cast<int>(peers.size()));
                              for (std::uint32_t i = 0; i < peers.size(); ++i) {
                                  const auto cObj = v8::Object::New(iso);
                                  SetPropertyInt(ctx, cObj, "chatType", peers[i].chatType);
                                  SetPropertyStr(ctx, cObj, "chatSize", "0");
                                  SetPropertyStr(ctx, cObj, "uid", peers[i].peerUid);
                                  (void) chats->Set(ctx, i, cObj);
                              }
                              args.emplace_back(chats);
                              args.emplace_back(v8::Array::New(iso, 0));
                          });
}

auto CacheCleanService::clearAllCache() const -> Async::Future<> {
    return Client().file().cleanCache();
}

} // namespace CloverNT::Nt
