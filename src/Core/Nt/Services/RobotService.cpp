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

namespace {

    [[nodiscard]] auto ParseRobotArray(v8::Isolate*                 iso,
                                       const v8::Local<v8::Context> ctx,
                                       const v8::Local<v8::Array>   arr) -> std::vector<RobotFriendInfo> {
        std::vector<RobotFriendInfo> out;
        out.reserve(arr->Length());
        for (std::uint32_t i = 0; i < arr->Length(); ++i) {
            v8::Local<v8::Value> item;
            if (!arr->Get(ctx, i).ToLocal(&item) || !item->IsObject()) {
                continue;
            }
            const auto ro  = item.As<v8::Object>();
            auto       uid = ToUtf8(iso, GetProperty(ctx, ro, "uid"));
            const auto uin = ToInt64(ctx, GetProperty(ctx, ro, "robotUin"));
            if (!uid.empty() && uin > 0) {
                NtStore::instance().recordUidUin(uid, uin);
            }
            out.push_back(RobotFriendInfo{
                    .uid       = std::move(uid),
                    .uin       = uin,
                    .name      = ToUtf8(iso, GetProperty(ctx, ro, "name")),
                    .desc      = ToUtf8(iso, GetProperty(ctx, ro, "desc")),
                    .avatarUrl = ToUtf8(iso, GetProperty(ctx, ro, "robotAvatar")),
            });
        }
        return out;
    }

} // namespace

auto RobotService::getAllRobots() const -> Async::Future<std::vector<RobotFriendInfo>> {
    co_return co_await NtSessionBridge::instance().runAsync<std::vector<RobotFriendInfo>>(
            [](v8::Isolate*                                        iso,
               const v8::Local<v8::Context>                        ctx,
               const Async::Promise<std::vector<RobotFriendInfo>>& p) {
                const auto robotSvc = ResolveKernelService(iso, ctx, "RobotService");
                if (robotSvc.IsEmpty()) {
                    p.reject(MakeError(
                            ErrorCategory::Plugin, CommonErrorCode::InvalidState, "RobotService unavailable"));
                    return;
                }
                if (const auto cached = CallMethod(ctx, robotSvc, "getAllRobotFriendsFromCache");
                    cached && !cached->IsEmpty() && (*cached)->IsArray()) {
                    if (auto list = ParseRobotArray(iso, ctx, cached->As<v8::Array>()); !list.empty()) {
                        p.resolve(std::move(list));
                        return;
                    }
                }

                const auto category = v8::Object::New(iso);
                SetPropertyStr(ctx, category, "categoryId", "0");
                SetPropertyStr(ctx, category, "name", "");
                SetPropertyInt(ctx, category, "pageNum", 50);
                SetPropertyStr(ctx, category, "listenerId", "");

                v8::Local<v8::Value> fArgs[2] = {v8::Boolean::New(iso, true), category};
                const auto           fRes     = CallMethod(ctx, robotSvc, "fetchAllRobots", fArgs);
                if (!fRes) {
                    p.reject(fRes.error());
                    return;
                }
                AttachV8PromiseContinuation(
                        iso,
                        ctx,
                        *fRes,
                        [iso, p](const v8::Local<v8::Context> c, const v8::Local<v8::Value> v) mutable {
                            if (auto ok = CheckNtCallResult(iso, c, v, "fetchAllRobots"); !ok) {
                                p.reject(ok.error());
                                return;
                            }
                            if (v->IsObject()) {
                                if (const auto arrVal = GetProperty(c, v.As<v8::Object>(), "Robots");
                                    arrVal->IsArray()) {
                                    p.resolve(ParseRobotArray(iso, c, arrVal.As<v8::Array>()));
                                    return;
                                }
                            }
                            p.resolve({});
                        },
                        [p](const std::string& err) mutable {
                            p.reject(MakeError(ErrorCategory::General, CommonErrorCode::OperationFailed, err));
                        });
            });
}

auto RobotService::getRobotFunctions(Peer peer, const std::int64_t robotUin) const -> Async::Future<std::string> {
    return CallKernel<std::string>(
            "RobotService",
            "getRobotFunctions",
            [peer = std::move(peer),
             robotUin](v8::Isolate* iso, const v8::Local<v8::Context> ctx, std::vector<v8::Local<v8::Value>>& args) {
                const auto clientInfo = v8::Object::New(iso);
                SetPropertyStr(ctx, clientInfo, "platform", "windows");
                SetPropertyStr(ctx, clientInfo, "version", "");
                SetPropertyInt(ctx, clientInfo, "build_num", 9999);

                const auto req = v8::Object::New(iso);
                if (robotUin > 0) {
                    const std::array uins = {std::to_string(robotUin)};
                    SetProperty(ctx, req, "uins", MakeV8StringArray(iso, ctx, uins));
                } else {
                    SetProperty(ctx, req, "uins", v8::Array::New(iso, 0));
                }
                SetPropertyInt(ctx, req, "num", 0);
                SetProperty(ctx, req, "client_info", clientInfo);
                SetProperty(ctx, req, "tinyids", v8::Array::New(iso, 0));
                SetPropertyInt(ctx, req, "page", 0);
                SetPropertyBool(ctx, req, "full_fetch", false);
                // RobotFeatureScene (nt-enum.js:bn / 53257.js:132): 1=kChannel, 2=kDM, 3=kShare, 4=GROUP, 5=C2C
                std::int32_t scene = 5;
                if (peer.chatType == 2) {
                    scene = 4;
                } else if (peer.chatType == 4) {
                    scene = 1;
                } else if (peer.chatType == 16) {
                    scene = 2;
                }
                SetPropertyInt(ctx, req, "scene", scene);
                SetPropertyInt(ctx, req, "filter", robotUin > 0 ? 0 : 1);
                SetPropertyStr(ctx, req, "bkn", "");

                args.emplace_back(MakeV8Peer(iso, ctx, peer));
                args.emplace_back(req);
            },
            [](v8::Isolate* iso, const v8::Local<v8::Context> ctx, const v8::Local<v8::Value> val) {
                return V8ToJson(iso, ctx, val).dump();
            });
}

auto RobotService::resetConversation(const std::int64_t robotUin) const -> Async::Future<void> {
    auto resolved = co_await Client().user().resolveUid(robotUin);
    if (!resolved || resolved->empty()) {
        throw std::runtime_error("Robot uid not found for resetRobotConversation");
    }
    if (auto r = co_await CallKernelVoid("RobotService",
                                         "resetConversation",
                                         [uid = std::move(*resolved)](v8::Isolate*                       iso,
                                                                      const v8::Local<v8::Context>       ctx,
                                                                      std::vector<v8::Local<v8::Value>>& args) {
                                             const auto req = v8::Object::New(iso);
                                             SetPropertyStr(ctx, req, "uid", uid);
                                             SetPropertyBool(ctx, req, "isRestHistory", true);
                                             SetPropertyInt(ctx, req, "chatType", 1);
                                             args.emplace_back(req);
                                         });
        !r) {
        throw std::runtime_error(r.error().message);
    }
    co_return {};
}

} // namespace CloverNT::Nt
