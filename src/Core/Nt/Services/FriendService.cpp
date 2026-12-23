#include <CloverNT/API/HostEnv.hpp>
#include <CloverNT/Core/Nt/Protocol/MediaInspector.hpp>
#include <CloverNT/Core/Nt/Protocol/OidbClient.hpp>
#include <CloverNT/Core/Nt/Services/ServiceCommon.hpp>
#include <CloverNT/Core/Nt/Session/NtEventRouter.hpp>
#include <CloverNT/Core/Nt/Session/NtKernelDispatcher.hpp>
#include <CloverNT/Core/Nt/Store/NtStore.hpp>
#include <CloverNT/Core/Nt/Store/ResourceResolver.hpp>
#include <CloverNT/Nt/Services/FriendService.hpp>
#include <CloverNT/Nt/Services/NtClient.hpp>

#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <cctype>
#include <charconv>
#include <format>
#include <span>
#include <stdexcept>
#include <utility>

namespace CloverNT::Nt {

using namespace Core::Nt;

namespace {

    [[nodiscard]] auto ParseFriendSimpleInfo(v8::Isolate*                 isolate,
                                             const v8::Local<v8::Context> ctx,
                                             const v8::Local<v8::Object>  o,
                                             const std::int32_t           catId,
                                             const std::string&           catName) -> FriendInfo {
        FriendInfo f{};
        f.uid          = ToUtf8(isolate, GetProperty(ctx, o, "uid"));
        f.uin          = ToInt64(ctx, GetProperty(ctx, o, "uin"));
        f.categoryId   = catId;
        f.categoryName = catName;

        if (const auto coreVal = GetProperty(ctx, o, "coreInfo"); !coreVal.IsEmpty() && coreVal->IsObject()) {
            const auto core = coreVal.As<v8::Object>();
            if (f.uid.empty()) {
                f.uid = ToUtf8(isolate, GetProperty(ctx, core, "uid"));
            }
            if (f.uin <= 0) {
                f.uin = ToInt64(ctx, GetProperty(ctx, core, "uin"));
            }
            f.nickname = ToUtf8(isolate, GetProperty(ctx, core, "nick"));
            f.remark   = ToUtf8(isolate, GetProperty(ctx, core, "remark"));
        }

        if (const auto baseVal = GetProperty(ctx, o, "baseInfo"); !baseVal.IsEmpty() && baseVal->IsObject()) {
            const auto base = baseVal.As<v8::Object>();
            f.signature     = ToUtf8(isolate, GetProperty(ctx, base, "longNick"));
            f.qid           = ToUtf8(isolate, GetProperty(ctx, base, "qid"));
            f.sex           = ToInt32(ctx, GetProperty(ctx, base, "sex"));
            f.age           = ToInt32(ctx, GetProperty(ctx, base, "age"));
            if (f.categoryId == 0) {
                f.categoryId = ToInt32(ctx, GetProperty(ctx, base, "categoryId"), 0);
            }
        }

        if (f.uin <= 0 && !f.uid.empty()) {
            f.uin = ResolveUinFromKernelSync(isolate, ctx, f.uid);
        }
        if (f.uin > 0) {
            f.avatarUrl = FormatUserAvatarUrl(f.uin);
            if (!f.uid.empty()) {
                NtStore::instance().recordUidUin(f.uid, f.uin);
            }
        }
        return f;
    }

    [[nodiscard]] auto RequireUserUid(const std::int64_t userUin) -> Async::Future<std::string> {
        if (userUin <= 0) {
            co_return Unexpected(MakeError(ErrorCategory::Plugin, CommonErrorCode::InvalidArgument, "Invalid userUin"));
        }
        auto uid = co_await Client().user().resolveUid(userUin);
        if (!uid) {
            co_return Unexpected(uid.error());
        }
        if (uid->empty()) {
            co_return Unexpected(MakeError(ErrorCategory::General,
                                           CommonErrorCode::NotFound,
                                           std::format("UID not found for user {}", userUin)));
        }
        co_return std::move(*uid);
    }

    [[nodiscard]] auto StringBytesSpan(const std::string_view sv) noexcept -> std::span<const std::uint8_t> {
        return {reinterpret_cast<const std::uint8_t*>(sv.data()), sv.size()};
    }

} // namespace

auto FriendService::getList(const bool forceRefresh) const -> Async::Future<std::vector<FriendInfo>> {
    auto listRes = co_await CallKernel<std::vector<FriendInfo>>(
            "BuddyService",
            "getBuddyListV2",
            [forceRefresh](v8::Isolate* iso, v8::Local<v8::Context>, std::vector<v8::Local<v8::Value>>& args) {
                args.emplace_back(V8Str(iso, "CloverCore"));
                args.emplace_back(v8::Boolean::New(iso, forceRefresh));
                args.emplace_back(v8::Integer::New(iso, 0));
            },
            [](v8::Isolate* iso, const v8::Local<v8::Context> c, const v8::Local<v8::Value> v) {
                std::vector<FriendInfo> out;
                if (!v->IsObject()) {
                    return out;
                }
                const auto catsVal = GetProperty(c, v.As<v8::Object>(), "data");
                if (!catsVal->IsArray()) {
                    return out;
                }
                const auto cats = catsVal.As<v8::Array>();

                struct PendingUidEntry {
                    std::string  uid;
                    std::int32_t catId{};
                    std::string  catName;
                };
                std::vector<PendingUidEntry> uidEntries;
                std::vector<std::string>     allUids;

                for (std::uint32_t ci = 0; ci < cats->Length(); ++ci) {
                    v8::Local<v8::Value> cv;
                    if (!cats->Get(c, ci).ToLocal(&cv) || !cv->IsObject()) {
                        continue;
                    }
                    const auto co      = cv.As<v8::Object>();
                    const auto catId   = ToInt32(c, GetProperty(c, co, "categoryId"));
                    const auto catName = ToUtf8(iso, GetProperty(c, co, "categroyName"));
                    if (const auto buddyUids = GetProperty(c, co, "buddyUids"); buddyUids->IsArray()) {
                        const auto uArr = buddyUids.As<v8::Array>();
                        for (std::uint32_t ui = 0; ui < uArr->Length(); ++ui) {
                            v8::Local<v8::Value> uv;
                            if (uArr->Get(c, ui).ToLocal(&uv) && uv->IsString()) {
                                if (auto u = ToUtf8(iso, uv); !u.empty()) {
                                    allUids.push_back(u);
                                    uidEntries.push_back(
                                            PendingUidEntry{.uid = std::move(u), .catId = catId, .catName = catName});
                                }
                            }
                        }
                    }
                }

                if (!allUids.empty()) {
                    v8::Local<v8::Value> profileMap;
                    if (const auto profSvc = NtSessionBridge::instance().getService(iso, c, "getProfileService");
                        !profSvc.IsEmpty()) {
                        v8::Local<v8::Value> pArgs[2] = {
                                V8Str(iso, "CloverCore"),
                                MakeV8StringArray(iso, c, allUids),
                        };
                        if (auto pm = CallMethod(c, profSvc, "getCoreAndBaseInfo", pArgs); pm && !pm->IsEmpty()) {
                            profileMap = *pm;
                        }
                    }
                    out.reserve(uidEntries.size());
                    for (const auto& [uid, catId, catName]: uidEntries) {
                        if (!profileMap.IsEmpty()) {
                            if (const auto profVal = LookupV8MapOrObject(iso, c, profileMap, uid);
                                !profVal.IsEmpty() && profVal->IsObject()) {
                                out.push_back(ParseFriendSimpleInfo(iso, c, profVal.As<v8::Object>(), catId, catName));
                                continue;
                            }
                        }
                        const auto uin = ResolveUinFromKernelSync(iso, c, uid);
                        out.push_back(FriendInfo{
                                .uin          = uin,
                                .uid          = uid,
                                .categoryId   = catId,
                                .categoryName = catName,
                                .avatarUrl    = uin > 0 ? FormatUserAvatarUrl(uin) : std::string{},
                        });
                    }
                }
                return out;
            });
    if (!listRes) {
        co_return Unexpected(listRes.error());
    }

    auto                     friends = std::move(*listRes);
    std::vector<std::string> missingUids;
    for (const auto& f: friends) {
        if (f.uin <= 0 && !f.uid.empty()) {
            missingUids.push_back(f.uid);
        }
    }
    if (!missingUids.empty()) {
        if (auto uinMap = co_await Client().user().resolveUins(missingUids); uinMap) {
            for (auto& f: friends) {
                if (f.uin <= 0 && !f.uid.empty()) {
                    if (const auto it = uinMap->find(f.uid); it != uinMap->end() && it->second > 0) {
                        f.uin       = it->second;
                        f.avatarUrl = FormatUserAvatarUrl(f.uin);
                    }
                }
            }
        }
    }
    co_return friends;
}

auto FriendService::getCategories() const -> Async::Future<std::vector<FriendCategoryInfo>> {
    return CallKernel<std::vector<FriendCategoryInfo>>(
            "BuddyService",
            "getBuddyListV2",
            [](v8::Isolate* iso, v8::Local<v8::Context>, std::vector<v8::Local<v8::Value>>& args) {
                args.emplace_back(V8Str(iso, "CloverCore"));
                args.emplace_back(v8::Boolean::New(iso, false));
                args.emplace_back(v8::Integer::New(iso, 0));
            },
            [](v8::Isolate* iso, const v8::Local<v8::Context> c, const v8::Local<v8::Value> v) {
                std::vector<FriendCategoryInfo> out;
                if (!v->IsObject()) {
                    return out;
                }
                if (const auto catsVal = GetProperty(c, v.As<v8::Object>(), "data"); catsVal->IsArray()) {
                    const auto cats = catsVal.As<v8::Array>();
                    out.reserve(cats->Length());
                    for (std::uint32_t i = 0; i < cats->Length(); ++i) {
                        v8::Local<v8::Value> cv;
                        if (!cats->Get(c, i).ToLocal(&cv) || !cv->IsObject()) {
                            continue;
                        }
                        const auto co      = cv.As<v8::Object>();
                        const auto uidsVal = GetProperty(c, co, "buddyUids");
                        const auto count   = ToInt32(
                                c,
                                GetProperty(c, co, "categroyMbCount"),
                                uidsVal->IsArray() ? static_cast<std::int32_t>(uidsVal.As<v8::Array>()->Length()) : 0);
                        out.push_back(FriendCategoryInfo{
                                .categoryId   = ToInt32(c, GetProperty(c, co, "categoryId")),
                                .categoryName = ToUtf8(iso, GetProperty(c, co, "categroyName")),
                                .friendCount  = count,
                                .sortId       = ToInt32(c, GetProperty(c, co, "categorySortId")),
                        });
                    }
                }
                return out;
            });
}

auto FriendService::getByUin(const std::int64_t userUin) const -> Async::Future<std::optional<FriendInfo>> {
    auto list = co_await getList(false);
    if (!list) {
        co_return Unexpected(list.error());
    }
    for (auto& f: *list) {
        if (f.uin == userUin) {
            co_return std::move(f);
        }
    }
    co_return std::nullopt;
}

auto FriendService::isBuddy(const std::int64_t userUin) const -> Async::Future<bool> {
    if (userUin <= 0) {
        co_return false;
    }
    auto uid = co_await Client().user().resolveUid(userUin);
    if (!uid) {
        co_return Unexpected(uid.error());
    }
    if (uid->empty()) {
        co_return false;
    }
    auto res = co_await CallKernel<bool>(
            "BuddyService",
            "isBuddy",
            [targetUid = *uid](v8::Isolate* iso, v8::Local<v8::Context>, std::vector<v8::Local<v8::Value>>& args) {
                args.emplace_back(V8Str(iso, targetUid));
            },
            [](v8::Isolate* iso, v8::Local<v8::Context>, const v8::Local<v8::Value> val) {
                return ToBool(iso, val, false);
            },
            false);
    if (!res) {
        co_return Unexpected(res.error());
    }
    co_return *res;
}

auto FriendService::setRemark(const std::int64_t userUin, std::string remark) const -> Async::Future<> {
    auto uid = co_await RequireUserUid(userUin);
    if (!uid) {
        co_return Unexpected(uid.error());
    }
    if (auto r = co_await CallKernelVoid(
                "BuddyService",
                "setBuddyRemark",
                [targetUid = *uid, remark = std::move(remark)](
                        v8::Isolate* iso, const v8::Local<v8::Context> ctx, std::vector<v8::Local<v8::Value>>& args) {
                    const auto param = v8::Object::New(iso);
                    SetPropertyStr(ctx, param, "uid", targetUid);
                    SetPropertyStr(ctx, param, "remark", remark);
                    args.emplace_back(param);
                });
        !r) {
        co_return Unexpected(r.error());
    }
    co_return {};
}

auto FriendService::setCategory(const std::int64_t userUin, const std::int32_t categoryId) const -> Async::Future<> {
    auto uid = co_await RequireUserUid(userUin);
    if (!uid) {
        co_return Unexpected(uid.error());
    }
    if (auto r = co_await CallKernelVoid("BuddyService",
                                         "setBuddyCategory",
                                         [targetUid = *uid, categoryId](v8::Isolate* iso,
                                                                        v8::Local<v8::Context>,
                                                                        std::vector<v8::Local<v8::Value>>& args) {
                                             args.emplace_back(V8Str(iso, targetUid));
                                             args.emplace_back(v8::Integer::New(iso, categoryId));
                                         });
        !r) {
        co_return Unexpected(r.error());
    }
    co_return {};
}

auto FriendService::addCategory(std::string name) const -> Async::Future<> {
    return CallKernelVoid("BuddyService",
                          "addCategory",
                          [name = std::move(name)](
                                  v8::Isolate* iso, v8::Local<v8::Context>, std::vector<v8::Local<v8::Value>>& args) {
                              args.emplace_back(V8Str(iso, name));
                          });
}

auto FriendService::renameCategory(const std::int32_t categoryId, std::string newName) const -> Async::Future<> {
    return CallKernelVoid("BuddyService",
                          "renameCategory",
                          [categoryId, newName = std::move(newName)](
                                  v8::Isolate* iso, v8::Local<v8::Context>, std::vector<v8::Local<v8::Value>>& args) {
                              args.emplace_back(v8::Integer::New(iso, categoryId));
                              args.emplace_back(V8Str(iso, newName));
                          });
}

auto FriendService::deleteCategory(const std::int32_t categoryId) const -> Async::Future<> {
    return CallKernelVoid(
            "BuddyService",
            "delCategory",
            [categoryId](v8::Isolate* iso, v8::Local<v8::Context>, std::vector<v8::Local<v8::Value>>& args) {
                args.emplace_back(v8::Integer::New(iso, categoryId));
            });
}

auto FriendService::setTop(const std::int64_t userUin, const bool isTop) const -> Async::Future<> {
    auto uid = co_await RequireUserUid(userUin);
    if (!uid) {
        co_return Unexpected(uid.error());
    }
    if (auto r = co_await CallKernelVoid("BuddyService",
                                         "setTop",
                                         [targetUid = *uid, isTop](v8::Isolate* iso,
                                                                   v8::Local<v8::Context>,
                                                                   std::vector<v8::Local<v8::Value>>& args) {
                                             args.emplace_back(V8Str(iso, targetUid));
                                             args.emplace_back(v8::Boolean::New(iso, isTop));
                                         });
        !r) {
        co_return Unexpected(r.error());
    }
    co_return {};
}

auto FriendService::setSpecialCare(const std::int64_t userUin, const bool enable) const -> Async::Future<> {
    auto uid = co_await RequireUserUid(userUin);
    if (!uid) {
        co_return Unexpected(uid.error());
    }
    if (auto r = co_await CallKernelVoid("BuddyService",
                                         "SetSpecialCare",
                                         [targetUid = *uid, enable](v8::Isolate*                       iso,
                                                                    const v8::Local<v8::Context>       ctx,
                                                                    std::vector<v8::Local<v8::Value>>& args) {
                                             const auto setting = v8::Object::New(iso);
                                             SetPropertyBool(ctx, setting, "isOn", enable);
                                             SetPropertyBool(ctx, setting, "isRingOn", enable);
                                             SetPropertyBool(ctx, setting, "isZoneOn", enable);
                                             args.emplace_back(V8Str(iso, targetUid));
                                             args.emplace_back(setting);
                                         });
        !r) {
        co_return Unexpected(r.error());
    }
    co_return {};
}

auto FriendService::setMsgNotify(const std::int64_t userUin, const bool enable) const -> Async::Future<> {
    auto uid = co_await RequireUserUid(userUin);
    if (!uid) {
        co_return Unexpected(uid.error());
    }
    if (auto r = co_await CallKernelVoid("BuddyService",
                                         "setMsgNotify",
                                         [targetUid = *uid, enable](v8::Isolate* iso,
                                                                    v8::Local<v8::Context>,
                                                                    std::vector<v8::Local<v8::Value>>& args) {
                                             args.emplace_back(V8Str(iso, targetUid));
                                             args.emplace_back(v8::Boolean::New(iso, !enable));
                                         });
        !r) {
        co_return Unexpected(r.error());
    }
    co_return {};
}

auto FriendService::deleteFriend(const std::int64_t userUin, const bool block) const -> Async::Future<> {
    auto uid = co_await RequireUserUid(userUin);
    if (!uid) {
        co_return Unexpected(uid.error());
    }
    if (auto r = co_await CallKernelVoid("BuddyService",
                                         "delBuddy",
                                         [targetUid = *uid, block](v8::Isolate*                       iso,
                                                                   const v8::Local<v8::Context>       ctx,
                                                                   std::vector<v8::Local<v8::Value>>& args) {
                                             const auto param = v8::Object::New(iso);
                                             SetPropertyStr(ctx, param, "friendUid", targetUid);
                                             SetPropertyBool(ctx, param, "tempBlock", block);
                                             SetPropertyBool(ctx, param, "tempBothDel", true);
                                             args.emplace_back(param);
                                         });
        !r) {
        co_return Unexpected(r.error());
    }
    co_return {};
}

auto FriendService::sendLike(const std::int64_t userUin, const std::int32_t times) const -> Async::Future<> {
    auto uid = co_await RequireUserUid(userUin);
    if (!uid) {
        co_return Unexpected(uid.error());
    }
    if (auto r = co_await CallKernelVoid(
                "ProfileLikeService",
                "setBuddyProfileLike",
                [targetUid = *uid,
                 times](v8::Isolate* iso, const v8::Local<v8::Context> ctx, std::vector<v8::Local<v8::Value>>& args) {
                    bool isFriend = false;
                    if (const auto buddySvc = NtSessionBridge::instance().getService(iso, ctx, "getBuddyService");
                        !buddySvc.IsEmpty()) {
                        v8::Local<v8::Value> bArgs[1] = {V8Str(iso, targetUid)};
                        if (const auto br = CallMethod(ctx, buddySvc, "isBuddy", bArgs); br && (*br)->IsBoolean()) {
                            isFriend = (*br)->BooleanValue(iso);
                        }
                    }
                    const auto info = v8::Object::New(iso);
                    SetPropertyStr(ctx, info, "friendUid", targetUid);
                    SetPropertyInt(ctx, info, "sourceId", isFriend ? 71 : 20);
                    SetPropertyInt(ctx, info, "doLikeCount", times > 0 ? times : 1);
                    SetPropertyInt(ctx, info, "doLikeTollCount", 0);
                    args.emplace_back(info);
                });
        !r) {
        co_return Unexpected(r.error());
    }
    co_return {};
}

auto FriendService::sendPoke(const std::int64_t userUin) const -> Async::Future<> {
    return Client().message().sendFriendPoke(userUin);
}

auto FriendService::isBlacklisted(const std::int64_t userUin) const -> Async::Future<bool> {
    if (userUin <= 0) {
        co_return false;
    }
    auto uid = co_await Client().user().resolveUid(userUin);
    if (!uid) {
        co_return Unexpected(uid.error());
    }
    if (uid->empty()) {
        co_return false;
    }
    const auto res = co_await CallKernel<bool>(
            "BuddyService",
            "isBlocked",
            [uid = *uid](v8::Isolate* iso, v8::Local<v8::Context>, std::vector<v8::Local<v8::Value>>& args) {
                args.emplace_back(V8Str(iso, uid));
            },
            [](v8::Isolate* iso, v8::Local<v8::Context>, const v8::Local<v8::Value> val) {
                return ToBool(iso, val, false);
            },
            false);
    if (!res) {
        co_return Unexpected(res.error());
    }
    co_return *res;
}

auto FriendService::setBlock(const std::int64_t userUin, const bool block) const -> Async::Future<> {
    auto uid = co_await RequireUserUid(userUin);
    if (!uid) {
        co_return Unexpected(uid.error());
    }
    if (auto r = co_await CallKernelVoid("BuddyService",
                                         "setBlock",
                                         [targetUid = *uid, block](v8::Isolate* iso,
                                                                   v8::Local<v8::Context>,
                                                                   std::vector<v8::Local<v8::Value>>& args) {
                                             args.emplace_back(V8Str(iso, targetUid));
                                             args.emplace_back(v8::Boolean::New(iso, block));
                                         });
        !r) {
        co_return Unexpected(r.error());
    }
    co_return {};
}

auto FriendService::requestAddFriend(const std::int64_t userUin,
                                     std::string        message,
                                     std::string        remark,
                                     const std::int32_t categoryId) const -> Async::Future<> {
    if (userUin <= 0) {
        co_return Unexpected(
                ErrorCategory::Nt, CommonErrorCode::InvalidArgument, "Invalid userUin for requestAddFriend");
    }
    std::string uid;
    if (auto resolved = co_await Client().user().resolveUid(userUin); resolved && !resolved->empty()) {
        uid = std::move(*resolved);
    }
    const auto uinStr = std::to_string(userUin);
    const int  catId  = categoryId >= 0 ? categoryId : 0;

    int addFriendSetting = 1; // 1 = NeedVerify default
    if (auto settingRes = co_await CallKernel<int>(
                "AddBuddyService",
                "getBuddySetting",
                [uinStr,
                 uid](v8::Isolate* iso, const v8::Local<v8::Context> ctx, std::vector<v8::Local<v8::Value>>& args) {
                    const auto targetInfo = v8::Object::New(iso);
                    SetPropertyStr(ctx, targetInfo, "uin", uinStr);
                    if (!uid.empty()) {
                        SetPropertyStr(ctx, targetInfo, "uid", uid);
                    }
                    const auto req = v8::Object::New(iso);
                    SetProperty(ctx, req, "targetInfo", targetInfo);
                    SetPropertyInt(ctx, req, "sourceId", 1);
                    SetPropertyInt(ctx, req, "sourceSubId", 3);
                    SetPropertyInt(ctx, req, "version", 1);
                    args.emplace_back(V8Str(iso, "CloverCore"));
                    args.emplace_back(req);
                    args.emplace_back(MakeV8Uint8Array(iso, {}));
                },
                [](v8::Isolate*, const v8::Local<v8::Context> c, const v8::Local<v8::Value> v) {
                    if (v->IsObject()) {
                        if (const auto rsp = GetProperty(c, v.As<v8::Object>(), "rsp"); rsp->IsObject()) {
                            return ToInt32(c, GetProperty(c, rsp.As<v8::Object>(), "querySetting"), 1);
                        }
                    }
                    return 1;
                });
        settingRes) {
        addFriendSetting = *settingRes;
    }

    auto addRes = co_await CallKernel<int>(
            "AddBuddyService",
            "addBuddy",
            [uinStr, uid, addFriendSetting, message, remark, catId](
                    v8::Isolate* iso, const v8::Local<v8::Context> ctx, std::vector<v8::Local<v8::Value>>& args) {
                const auto targetInfo = v8::Object::New(iso);
                SetPropertyStr(ctx, targetInfo, "uin", uinStr);
                if (!uid.empty()) {
                    SetPropertyStr(ctx, targetInfo, "uid", uid);
                }
                const auto req = v8::Object::New(iso);
                SetProperty(ctx, req, "targetInfo", targetInfo);
                SetPropertyInt(ctx, req, "addFriendSetting", addFriendSetting);
                SetPropertyInt(ctx, req, "myAllowFlag", 1);
                SetPropertyStr(ctx, req, "answer", message);
                SetPropertyInt(ctx, req, "sourceId", 1);
                SetPropertyInt(ctx, req, "sourceSubId", 3);
                SetProperty(ctx, req, "name", MakeV8Uint8Array(iso, StringBytesSpan(uinStr)));
                SetProperty(ctx, req, "name1", MakeV8Uint8Array(iso, StringBytesSpan(uinStr)));
                SetPropertyBool(ctx, req, "isContactFriend", false);
                SetProperty(ctx, req, "remark", MakeV8Uint8Array(iso, StringBytesSpan(remark)));
                SetPropertyInt(ctx, req, "showMyCard", 1);
                SetPropertyInt(ctx, req, "myFriendGroupId", catId);
                args.emplace_back(V8Str(iso, "1-3"));
                args.emplace_back(req);
                args.emplace_back(MakeV8Uint8Array(iso, {}));
            },
            [](v8::Isolate* iso, const v8::Local<v8::Context> c, const v8::Local<v8::Value> v) -> Expected<int> {
                if (v->IsObject()) {
                    if (const auto rspVal = GetProperty(c, v.As<v8::Object>(), "rsp"); rspVal->IsObject()) {
                        const auto rspObj = rspVal.As<v8::Object>();
                        if (const auto r = ToInt32(c, GetProperty(c, rspObj, "result"), 0); r != 0) {
                            const auto msg = ToUtf8(iso, GetProperty(c, rspObj, "errorString"));
                            return Unexpected(MakeError(ErrorCategory::General,
                                                        CommonErrorCode::OperationFailed,
                                                        std::format("addBuddy failed (rsp.result={}): {}", r, msg)));
                        }
                    }
                }
                return 0;
            });
    if (addRes) {
        co_return {};
    }

    if (addRes.error().code != static_cast<std::int32_t>(CommonErrorCode::InvalidState)) {
        co_return Unexpected(addRes.error());
    }

    if (auto r = co_await CallKernelVoid(
                "BuddyService",
                "reqToAddFriends",
                [uinStr,
                 uid = std::move(uid),
                 addFriendSetting,
                 message = std::move(message),
                 remark  = std::move(remark),
                 catId](v8::Isolate* iso, const v8::Local<v8::Context> ctx, std::vector<v8::Local<v8::Value>>& args) {
                    const auto reqInfo = v8::Object::New(iso);
                    SetPropertyStr(ctx, reqInfo, "buddyUid", uid);
                    SetPropertyStr(ctx, reqInfo, "buddyUin", uinStr);
                    SetPropertyStr(ctx, reqInfo, "phoneNumber", "");
                    SetPropertyInt(ctx, reqInfo, "addFriendSetting", addFriendSetting);
                    SetPropertyStr(ctx, reqInfo, "answer", message);
                    SetPropertyStr(ctx, reqInfo, "verifyInfo", message);
                    SetPropertyStr(ctx, reqInfo, "remark", remark);
                    SetPropertyInt(ctx, reqInfo, "defaultCatgory", catId);
                    SetPropertyInt(ctx, reqInfo, "sourceID", 1);
                    SetPropertyInt(ctx, reqInfo, "sourceSubID", 3);
                    SetPropertyBool(ctx, reqInfo, "qzoneNotWatch", false);
                    SetPropertyBool(ctx, reqInfo, "qzoneNotWatched", false);
                    SetPropertyBool(ctx, reqInfo, "onlyChat", false);
                    args.emplace_back(reqInfo);
                });
        !r) {
        co_return Unexpected(r.error());
    }
    co_return {};
}

auto FriendService::getPendingRequests() const -> Async::Future<std::vector<FriendRequestInfo>> {
    auto fetched = co_await NtSessionBridge::instance().runAsync<std::vector<FriendRequestInfo>>(
            [](v8::Isolate*                                          iso,
               const v8::Local<v8::Context>                          ctx,
               const Async::Promise<std::vector<FriendRequestInfo>>& p) {
                const auto buddySvc = NtSessionBridge::instance().getService(iso, ctx, "getBuddyService");
                if (buddySvc.IsEmpty()) {
                    p.reject(MakeError(
                            ErrorCategory::Plugin, CommonErrorCode::InvalidState, "BuddyService unavailable"));
                    return;
                }
                auto [waitFut, cancelWait] = NtEventRouter::instance().awaitBuddyReqChange(iso, ctx, 3000);
                const auto res             = CallMethod(ctx, buddySvc, "getBuddyReq");
                if (!res) {
                    cancelWait(res.error());
                    p.reject(res.error());
                    return;
                }
                AttachV8PromiseContinuation(
                        iso,
                        ctx,
                        *res,
                        [iso, cancelWait, waitFut = std::move(waitFut), p](const v8::Local<v8::Context> c,
                                                                           const v8::Local<v8::Value>   v) mutable {
                            if (auto ok = CheckNtCallResult(iso, c, v, "getBuddyReq"); !ok) {
                                cancelWait(ok.error());
                                p.reject(ok.error());
                                return;
                            }
                            waitFut.then([p](Expected<std::vector<FriendRequestInfo>> evRes) mutable {
                                if (evRes) {
                                    p.resolve(std::move(*evRes));
                                } else {
                                    p.resolve(NtStore::instance().listPendingFriendRequests());
                                }
                            });
                        },
                        [cancelWait, p](const std::string& errStr) mutable {
                            const auto err =
                                    MakeError(ErrorCategory::General, CommonErrorCode::OperationFailed, errStr);
                            cancelWait(err);
                            p.reject(err);
                        });
            });
    if (!fetched) {
        co_return Unexpected(fetched.error());
    }
    auto                     list = std::move(*fetched);
    std::vector<std::string> missingUids;
    for (const auto& r: list) {
        if (r.initiatorUin == 0 && !r.initiatorUid.empty()) {
            missingUids.push_back(r.initiatorUid);
        }
    }
    if (!missingUids.empty()) {
        if (auto uinMap = co_await Client().user().resolveUins(missingUids); uinMap) {
            for (auto& r: list) {
                if (r.initiatorUin == 0 && !r.initiatorUid.empty()) {
                    if (const auto it = uinMap->find(r.initiatorUid); it != uinMap->end() && it->second > 0) {
                        r.initiatorUin = it->second;
                        NtStore::instance().upsertFriendRequest(r, true);
                    }
                }
            }
        }
    }
    co_return list;
}

auto FriendService::handleRequest(std::string flag, const bool approve, std::string remark) const -> Async::Future<> {
    if (flag.starts_with("doubt:")) {
        auto res = approve ? co_await approveDoubtRequest(std::move(flag), std::move(remark))
                           : co_await deleteDoubtRequest(std::move(flag));
        if (!res) {
            throw std::runtime_error(res.error().message);
        }
        co_return {};
    }

    std::string  friendUid;
    std::int64_t reqTime = 0;
    if (const auto stored = NtStore::instance().getFriendRequest(flag)) {
        friendUid = stored->initiatorUid;
        reqTime   = stored->timestamp;
    } else if (flag.starts_with("friend:")) {
        const std::string_view rest = std::string_view{flag}.substr(7);
        if (const auto sep = rest.rfind(':'); sep != std::string_view::npos) {
            friendUid            = std::string{rest.substr(0, sep)};
            const auto reqTimeSv = rest.substr(sep + 1);
            (void) std::from_chars(reqTimeSv.data(), reqTimeSv.data() + reqTimeSv.size(), reqTime);
        }
    }
    if (friendUid.empty()) {
        throw std::runtime_error("friend request flag not found: " + flag);
    }

    auto ok = co_await CallKernelVoid("BuddyService",
                                      "approvalFriendRequest",
                                      [friendUid, reqTime, approve, remark](v8::Isolate*                       iso,
                                                                            const v8::Local<v8::Context>       ctx,
                                                                            std::vector<v8::Local<v8::Value>>& args) {
                                          const auto arg = v8::Object::New(iso);
                                          SetPropertyStr(ctx, arg, "friendUid", friendUid);
                                          SetPropertyStr(ctx, arg, "reqTime", std::to_string(reqTime));
                                          SetPropertyBool(ctx, arg, "accept", approve);
                                          if (!approve && !remark.empty()) {
                                              SetPropertyStr(ctx, arg, "refuseMsg", remark);
                                          }
                                          args.emplace_back(arg);
                                      });
    if (!ok) {
        throw std::runtime_error(ok.error().message);
    }
    NtStore::instance().removeFriendRequest(flag);

    if (approve && !remark.empty()) {
        if (auto remRes = co_await CallKernelVoid(
                    "BuddyService",
                    "setBuddyRemark",
                    [friendUid, remark = std::move(remark)](v8::Isolate*                       iso,
                                                            const v8::Local<v8::Context>       ctx,
                                                            std::vector<v8::Local<v8::Value>>& args) {
                        const auto rp = v8::Object::New(iso);
                        SetPropertyStr(ctx, rp, "uid", friendUid);
                        SetPropertyStr(ctx, rp, "remark", remark);
                        args.emplace_back(rp);
                    });
            !remRes) {
            throw std::runtime_error(remRes.error().message);
        }
    }
    co_return {};
}

auto FriendService::getDoubtPendingRequests(const std::int32_t count) const
        -> Async::Future<std::vector<FriendRequestInfo>> {
    const auto reqId  = std::to_string(NowEpochMillis());
    const int  reqNum = count > 0 ? count : 20;

    auto fetched = co_await NtSessionBridge::instance().runAsync<std::vector<FriendRequestInfo>>(
            [reqId, reqNum](v8::Isolate*                                          iso,
                            const v8::Local<v8::Context>                          ctx,
                            const Async::Promise<std::vector<FriendRequestInfo>>& p) {
                const auto buddySvc = NtSessionBridge::instance().getService(iso, ctx, "getBuddyService");
                if (buddySvc.IsEmpty()) {
                    p.reject(MakeError(
                            ErrorCategory::Plugin, CommonErrorCode::InvalidState, "BuddyService unavailable"));
                    return;
                }
                auto [waitFut, cancelWait] = NtEventRouter::instance().awaitDoubtBuddyReqChange(iso, ctx, reqId, 5000);
                v8::Local<v8::Value> args[3] = {
                        V8Str(iso, reqId),
                        v8::Integer::New(iso, reqNum),
                        V8Str(iso, ""),
                };
                const auto res = CallMethod(ctx, buddySvc, "getDoubtBuddyReq", args);
                if (!res) {
                    cancelWait(res.error());
                    p.reject(res.error());
                    return;
                }
                AttachV8PromiseContinuation(
                        iso,
                        ctx,
                        *res,
                        [iso, reqNum, cancelWait, waitFut = std::move(waitFut), p](
                                const v8::Local<v8::Context> c, const v8::Local<v8::Value> v) mutable {
                            if (auto ok = CheckNtCallResult(iso, c, v, "getDoubtBuddyReq"); !ok) {
                                cancelWait(ok.error());
                                p.reject(ok.error());
                                return;
                            }
                            waitFut.then([reqNum, p](Expected<std::vector<FriendRequestInfo>> evRes) mutable {
                                if (evRes) {
                                    p.resolve(std::move(*evRes));
                                } else {
                                    auto all = NtStore::instance().listDoubtFriendRequests();
                                    if (all.size() > static_cast<std::size_t>(reqNum)) {
                                        all.resize(static_cast<std::size_t>(reqNum));
                                    }
                                    p.resolve(std::move(all));
                                }
                            });
                        },
                        [cancelWait, p](const std::string& errStr) mutable {
                            const auto err =
                                    MakeError(ErrorCategory::General, CommonErrorCode::OperationFailed, errStr);
                            cancelWait(err);
                            p.reject(err);
                        });
            });
    if (!fetched) {
        co_return Unexpected(fetched.error());
    }

    auto                     list = std::move(*fetched);
    std::vector<std::string> missingUids;
    for (const auto& r: list) {
        if (r.initiatorUin == 0 && !r.initiatorUid.empty()) {
            missingUids.push_back(r.initiatorUid);
        }
    }
    if (!missingUids.empty()) {
        if (auto uinMap = co_await Client().user().resolveUins(missingUids); uinMap) {
            for (auto& r: list) {
                if (r.initiatorUin == 0 && !r.initiatorUid.empty()) {
                    if (const auto it = uinMap->find(r.initiatorUid); it != uinMap->end() && it->second > 0) {
                        r.initiatorUin   = it->second;
                        const auto gCode = NtStore::instance().getDoubtFriendGroupCode(r.initiatorUid);
                        NtStore::instance().upsertDoubtFriendRequest(r, gCode);
                    }
                }
            }
        }
    }
    co_return list;
}

auto FriendService::approveDoubtRequest(std::string flagOrUid, std::string remark) const -> Async::Future<> {
    std::string uid = std::move(flagOrUid);
    if (uid.starts_with("doubt:")) {
        const auto p1 = uid.find(':', 6);
        uid           = p1 != std::string::npos ? uid.substr(6, p1 - 6) : uid.substr(6);
    }
    if (uid.empty()) {
        throw std::runtime_error("empty doubt request uid");
    }
    auto groupCode = NtStore::instance().getDoubtFriendGroupCode(uid);
    if (groupCode == "0") {
        groupCode.clear();
    }
    if (auto res = co_await CallKernelVoid(
                "BuddyService",
                "approvalDoubtBuddyReq",
                [uid, groupCode = std::move(groupCode), remark = std::move(remark)](
                        v8::Isolate* iso, v8::Local<v8::Context>, std::vector<v8::Local<v8::Value>>& args) {
                    args.emplace_back(V8Str(iso, uid));
                    args.emplace_back(V8Str(iso, groupCode));
                    args.emplace_back(V8Str(iso, remark));
                });
        !res) {
        throw std::runtime_error(res.error().message);
    }
    NtStore::instance().removeDoubtFriendRequest(uid);
    co_return {};
}

auto FriendService::deleteDoubtRequest(std::string flagOrUid) const -> Async::Future<> {
    std::string uid = std::move(flagOrUid);
    if (uid.starts_with("doubt:")) {
        const auto p1 = uid.find(':', 6);
        uid           = p1 != std::string::npos ? uid.substr(6, p1 - 6) : uid.substr(6);
    }
    if (uid.empty()) {
        throw std::runtime_error("empty doubt request uid");
    }
    if (auto res = co_await CallKernelVoid(
                "BuddyService",
                "delDoubtBuddyReq",
                [uid](v8::Isolate* iso, v8::Local<v8::Context>, std::vector<v8::Local<v8::Value>>& args) {
                    args.emplace_back(V8Str(iso, uid));
                });
        !res) {
        throw std::runtime_error(res.error().message);
    }
    NtStore::instance().removeDoubtFriendRequest(uid);
    co_return {};
}

auto FriendService::getShareCardArkJson(const std::int64_t userUin) const -> Async::Future<std::string> {
    if (userUin <= 0) {
        co_return Unexpected(MakeError(ErrorCategory::Plugin, CommonErrorCode::InvalidArgument, "Invalid userUin"));
    }
    auto ark = co_await CallKernel<std::string>(
            "BuddyService",
            "getBuddyRecommendContactArkJson",
            [userUin](v8::Isolate* iso, v8::Local<v8::Context>, std::vector<v8::Local<v8::Value>>& args) {
                args.emplace_back(V8Str(iso, std::to_string(userUin)));
                args.emplace_back(V8Str(iso, ""));
            },
            [](v8::Isolate* iso, const v8::Local<v8::Context> c, const v8::Local<v8::Value> v) {
                return v->IsObject() ? ToUtf8(iso, GetProperty(c, v.As<v8::Object>(), "arkMsg")) : std::string{};
            });
    if (!ark) {
        co_return Unexpected(ark.error());
    }
    co_return std::move(*ark);
}

} // namespace CloverNT::Nt
