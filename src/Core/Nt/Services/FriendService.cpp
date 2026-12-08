#include <CloverNT/API/HostEnv.hpp>
#include <CloverNT/Core/Nt/Protocol/KernelPacketFallback.hpp>
#include <CloverNT/Core/Nt/Protocol/MediaInspector.hpp>
#include <CloverNT/Core/Nt/Services/NtEngineServiceBackend.hpp>
#include <CloverNT/Core/Nt/Session/NtEventRouter.hpp>
#include <CloverNT/Core/Nt/Session/NtKernelDispatcher.hpp>
#include <CloverNT/Core/Nt/Store/NtStore.hpp>
#include <CloverNT/Core/Nt/Store/ResourceResolver.hpp>

#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <cctype>
#include <charconv>
#include <format>
#include <span>
#include <stdexcept>
#include <utility>

namespace CloverNT::Core::NtEngine {

namespace {

    [[nodiscard]] auto parseFriendSimpleInfo(v8::Isolate*                 isolate,
                                             const v8::Local<v8::Context> ctx,
                                             const v8::Local<v8::Object>  o,
                                             const std::int32_t           catId,
                                             const std::string&           catName) -> Nt::FriendInfo {
        Nt::FriendInfo f{};
        f.uid          = toUtf8(isolate, getProp(ctx, o, "uid"));
        f.uin          = toInt64(ctx, getProp(ctx, o, "uin"));
        f.categoryId   = catId;
        f.categoryName = catName;

        if (const auto coreVal = getProp(ctx, o, "coreInfo"); !coreVal.IsEmpty() && coreVal->IsObject()) {
            const auto core = coreVal.As<v8::Object>();
            if (f.uid.empty()) {
                f.uid = toUtf8(isolate, getProp(ctx, core, "uid"));
            }
            if (f.uin <= 0) {
                f.uin = toInt64(ctx, getProp(ctx, core, "uin"));
            }
            f.nickname = toUtf8(isolate, getProp(ctx, core, "nick"));
            f.remark   = toUtf8(isolate, getProp(ctx, core, "remark"));
        }

        if (const auto baseVal = getProp(ctx, o, "baseInfo"); !baseVal.IsEmpty() && baseVal->IsObject()) {
            const auto base = baseVal.As<v8::Object>();
            f.signature     = toUtf8(isolate, getProp(ctx, base, "longNick"));
            f.qid           = toUtf8(isolate, getProp(ctx, base, "qid"));
            f.sex           = toInt32(ctx, getProp(ctx, base, "sex"));
            f.age           = toInt32(ctx, getProp(ctx, base, "age"));
            if (f.categoryId == 0) {
                f.categoryId = toInt32(ctx, getProp(ctx, base, "categoryId"), 0);
            }
        }

        if (f.uin <= 0 && !f.uid.empty()) {
            f.uin = resolveUinFromKernelSync(isolate, ctx, f.uid);
        }
        if (f.uin > 0) {
            f.avatarUrl = formatUserAvatarUrl(f.uin);
            if (!f.uid.empty()) {
                NtStore::instance().recordUidUin(f.uid, f.uin);
            }
        }
        return f;
    }

    [[nodiscard]] auto requireUserUid(NtEngineServiceBackend& backend, const std::int64_t userUin)
            -> Async::Future<std::string> {
        if (userUin <= 0) {
            co_return unexpected(makeError(ErrorCategory::Plugin, CommonErrorCode::InvalidArgument, "Invalid userUin"));
        }
        auto uid = co_await backend.resolveUid(userUin);
        if (!uid) {
            co_return unexpected(uid.error());
        }
        if (uid->empty()) {
            co_return unexpected(makeError(ErrorCategory::General,
                                           CommonErrorCode::NotFound,
                                           std::format("UID not found for user {}", userUin)));
        }
        co_return std::move(*uid);
    }

    [[nodiscard]] auto stringBytesSpan(const std::string_view sv) noexcept -> std::span<const std::uint8_t> {
        return {reinterpret_cast<const std::uint8_t*>(sv.data()), sv.size()};
    }

} // namespace

auto NtEngineServiceBackend::getFriendList(const bool forceRefresh) -> Async::Future<std::vector<Nt::FriendInfo>> {
    auto listRes = co_await callKernel<std::vector<Nt::FriendInfo>>(
            "BuddyService",
            "getBuddyListV2",
            [forceRefresh](v8::Isolate* iso, v8::Local<v8::Context>, std::vector<v8::Local<v8::Value>>& args) {
                args.emplace_back(v8Str(iso, "CloverCore"));
                args.emplace_back(v8::Boolean::New(iso, forceRefresh));
                args.emplace_back(v8::Integer::New(iso, 0));
            },
            [](v8::Isolate* iso, const v8::Local<v8::Context> c, const v8::Local<v8::Value> v) {
                std::vector<Nt::FriendInfo> out;
                if (!v->IsObject()) {
                    return out;
                }
                const auto catsVal = getProp(c, v.As<v8::Object>(), "data");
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
                    const auto catId   = toInt32(c, getProp(c, co, "categoryId"));
                    const auto catName = toUtf8(iso, getProp(c, co, "categroyName"));
                    if (const auto buddyUids = getProp(c, co, "buddyUids"); buddyUids->IsArray()) {
                        const auto uArr = buddyUids.As<v8::Array>();
                        for (std::uint32_t ui = 0; ui < uArr->Length(); ++ui) {
                            v8::Local<v8::Value> uv;
                            if (uArr->Get(c, ui).ToLocal(&uv) && uv->IsString()) {
                                if (auto u = toUtf8(iso, uv); !u.empty()) {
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
                                v8Str(iso, "CloverCore"),
                                makeV8StringArray(iso, c, allUids),
                        };
                        if (auto pm = callMethod(c, profSvc, "getCoreAndBaseInfo", pArgs); pm && !pm->IsEmpty()) {
                            profileMap = *pm;
                        }
                    }
                    out.reserve(uidEntries.size());
                    for (const auto& [uid, catId, catName]: uidEntries) {
                        if (!profileMap.IsEmpty()) {
                            if (const auto profVal = lookupV8MapOrObject(iso, c, profileMap, uid);
                                !profVal.IsEmpty() && profVal->IsObject()) {
                                out.push_back(parseFriendSimpleInfo(iso, c, profVal.As<v8::Object>(), catId, catName));
                                continue;
                            }
                        }
                        const auto uin = resolveUinFromKernelSync(iso, c, uid);
                        out.push_back(Nt::FriendInfo{
                                .uin          = uin,
                                .uid          = uid,
                                .categoryId   = catId,
                                .categoryName = catName,
                                .avatarUrl    = uin > 0 ? formatUserAvatarUrl(uin) : std::string{},
                        });
                    }
                }
                return out;
            });
    if (!listRes) {
        co_return unexpected(listRes.error());
    }

    auto                     friends = std::move(*listRes);
    std::vector<std::string> missingUids;
    for (const auto& f: friends) {
        if (f.uin <= 0 && !f.uid.empty()) {
            missingUids.push_back(f.uid);
        }
    }
    if (!missingUids.empty()) {
        if (auto uinMap = co_await resolveUins(missingUids); uinMap) {
            for (auto& f: friends) {
                if (f.uin <= 0 && !f.uid.empty()) {
                    if (const auto it = uinMap->find(f.uid); it != uinMap->end() && it->second > 0) {
                        f.uin       = it->second;
                        f.avatarUrl = formatUserAvatarUrl(f.uin);
                    }
                }
            }
        }
    }
    co_return friends;
}

auto NtEngineServiceBackend::getFriendCategories() -> Async::Future<std::vector<Nt::FriendCategoryInfo>> {
    return callKernel<std::vector<Nt::FriendCategoryInfo>>(
            "BuddyService",
            "getBuddyListV2",
            [](v8::Isolate* iso, v8::Local<v8::Context>, std::vector<v8::Local<v8::Value>>& args) {
                args.emplace_back(v8Str(iso, "CloverCore"));
                args.emplace_back(v8::Boolean::New(iso, false));
                args.emplace_back(v8::Integer::New(iso, 0));
            },
            [](v8::Isolate* iso, const v8::Local<v8::Context> c, const v8::Local<v8::Value> v) {
                std::vector<Nt::FriendCategoryInfo> out;
                if (!v->IsObject()) {
                    return out;
                }
                if (const auto catsVal = getProp(c, v.As<v8::Object>(), "data"); catsVal->IsArray()) {
                    const auto cats = catsVal.As<v8::Array>();
                    out.reserve(cats->Length());
                    for (std::uint32_t i = 0; i < cats->Length(); ++i) {
                        v8::Local<v8::Value> cv;
                        if (!cats->Get(c, i).ToLocal(&cv) || !cv->IsObject()) {
                            continue;
                        }
                        const auto co      = cv.As<v8::Object>();
                        const auto uidsVal = getProp(c, co, "buddyUids");
                        const auto count   = toInt32(
                                c,
                                getProp(c, co, "categroyMbCount"),
                                uidsVal->IsArray() ? static_cast<std::int32_t>(uidsVal.As<v8::Array>()->Length()) : 0);
                        out.push_back(Nt::FriendCategoryInfo{
                                .categoryId   = toInt32(c, getProp(c, co, "categoryId")),
                                .categoryName = toUtf8(iso, getProp(c, co, "categroyName")),
                                .friendCount  = count,
                                .sortId       = toInt32(c, getProp(c, co, "categorySortId")),
                        });
                    }
                }
                return out;
            });
}

auto NtEngineServiceBackend::isBuddy(const std::int64_t userUin) -> Async::Future<bool> {
    if (userUin <= 0) {
        co_return false;
    }
    auto uid = co_await resolveUid(userUin);
    if (!uid) {
        co_return unexpected(uid.error());
    }
    if (uid->empty()) {
        co_return false;
    }
    auto res = co_await callKernel<bool>(
            "BuddyService",
            "isBuddy",
            [targetUid = *uid](v8::Isolate* iso, v8::Local<v8::Context>, std::vector<v8::Local<v8::Value>>& args) {
                args.emplace_back(v8Str(iso, targetUid));
            },
            [](v8::Isolate* iso, v8::Local<v8::Context>, const v8::Local<v8::Value> val) {
                return toBool(iso, val, false);
            },
            false);
    if (!res) {
        co_return unexpected(res.error());
    }
    co_return *res;
}

auto NtEngineServiceBackend::setFriendRemark(const std::int64_t userUin, std::string remark) -> Async::Future<void> {
    auto uid = co_await requireUserUid(*this, userUin);
    if (!uid) {
        throw std::runtime_error(uid.error().message);
    }
    if (auto r = co_await callKernelVoid(
                "BuddyService",
                "setBuddyRemark",
                [targetUid = *uid, remark = std::move(remark)](
                        v8::Isolate* iso, const v8::Local<v8::Context> ctx, std::vector<v8::Local<v8::Value>>& args) {
                    const auto param = v8::Object::New(iso);
                    setPropStr(ctx, param, "uid", targetUid);
                    setPropStr(ctx, param, "remark", remark);
                    args.emplace_back(param);
                });
        !r) {
        throw std::runtime_error(r.error().message);
    }
}

auto NtEngineServiceBackend::setFriendCategory(const std::int64_t userUin, const std::int32_t categoryId)
        -> Async::Future<void> {
    auto uid = co_await requireUserUid(*this, userUin);
    if (!uid) {
        throw std::runtime_error(uid.error().message);
    }
    if (auto r = co_await callKernelVoid("BuddyService",
                                         "setBuddyCategory",
                                         [targetUid = *uid, categoryId](v8::Isolate* iso,
                                                                        v8::Local<v8::Context>,
                                                                        std::vector<v8::Local<v8::Value>>& args) {
                                             args.emplace_back(v8Str(iso, targetUid));
                                             args.emplace_back(v8::Integer::New(iso, categoryId));
                                         });
        !r) {
        throw std::runtime_error(r.error().message);
    }
}

auto NtEngineServiceBackend::addFriendCategory(std::string name) -> Async::Future<void> {
    return callKernelVoid("BuddyService",
                          "addCategory",
                          [name = std::move(name)](
                                  v8::Isolate* iso, v8::Local<v8::Context>, std::vector<v8::Local<v8::Value>>& args) {
                              args.emplace_back(v8Str(iso, name));
                          });
}

auto NtEngineServiceBackend::renameFriendCategory(const std::int32_t categoryId, std::string newName)
        -> Async::Future<void> {
    return callKernelVoid("BuddyService",
                          "renameCategory",
                          [categoryId, newName = std::move(newName)](
                                  v8::Isolate* iso, v8::Local<v8::Context>, std::vector<v8::Local<v8::Value>>& args) {
                              args.emplace_back(v8::Integer::New(iso, categoryId));
                              args.emplace_back(v8Str(iso, newName));
                          });
}

auto NtEngineServiceBackend::deleteFriendCategory(const std::int32_t categoryId) -> Async::Future<void> {
    return callKernelVoid(
            "BuddyService",
            "delCategory",
            [categoryId](v8::Isolate* iso, v8::Local<v8::Context>, std::vector<v8::Local<v8::Value>>& args) {
                args.emplace_back(v8::Integer::New(iso, categoryId));
            });
}

auto NtEngineServiceBackend::setFriendTop(const std::int64_t userUin, const bool isTop) -> Async::Future<void> {
    auto uid = co_await requireUserUid(*this, userUin);
    if (!uid) {
        throw std::runtime_error(uid.error().message);
    }
    if (auto r = co_await callKernelVoid("BuddyService",
                                         "setTop",
                                         [targetUid = *uid, isTop](v8::Isolate* iso,
                                                                   v8::Local<v8::Context>,
                                                                   std::vector<v8::Local<v8::Value>>& args) {
                                             args.emplace_back(v8Str(iso, targetUid));
                                             args.emplace_back(v8::Boolean::New(iso, isTop));
                                         });
        !r) {
        throw std::runtime_error(r.error().message);
    }
}

auto NtEngineServiceBackend::setFriendSpecialCare(const std::int64_t userUin, const bool enable)
        -> Async::Future<void> {
    auto uid = co_await requireUserUid(*this, userUin);
    if (!uid) {
        throw std::runtime_error(uid.error().message);
    }
    if (auto r = co_await callKernelVoid("BuddyService",
                                         "SetSpecialCare",
                                         [targetUid = *uid, enable](v8::Isolate*                       iso,
                                                                    const v8::Local<v8::Context>       ctx,
                                                                    std::vector<v8::Local<v8::Value>>& args) {
                                             const auto setting = v8::Object::New(iso);
                                             setPropBool(ctx, setting, "isOn", enable);
                                             setPropBool(ctx, setting, "isRingOn", enable);
                                             setPropBool(ctx, setting, "isZoneOn", enable);
                                             args.emplace_back(v8Str(iso, targetUid));
                                             args.emplace_back(setting);
                                         });
        !r) {
        throw std::runtime_error(r.error().message);
    }
}

auto NtEngineServiceBackend::setFriendMsgNotify(const std::int64_t userUin, const bool enable) -> Async::Future<void> {
    auto uid = co_await requireUserUid(*this, userUin);
    if (!uid) {
        throw std::runtime_error(uid.error().message);
    }
    if (auto r = co_await callKernelVoid("BuddyService",
                                         "setMsgNotify",
                                         [targetUid = *uid, enable](v8::Isolate* iso,
                                                                    v8::Local<v8::Context>,
                                                                    std::vector<v8::Local<v8::Value>>& args) {
                                             args.emplace_back(v8Str(iso, targetUid));
                                             args.emplace_back(v8::Boolean::New(iso, !enable));
                                         });
        !r) {
        throw std::runtime_error(r.error().message);
    }
}

auto NtEngineServiceBackend::deleteFriend(const std::int64_t userUin, const bool block) -> Async::Future<void> {
    auto uid = co_await requireUserUid(*this, userUin);
    if (!uid) {
        throw std::runtime_error(uid.error().message);
    }
    if (auto r = co_await callKernelVoid("BuddyService",
                                         "delBuddy",
                                         [targetUid = *uid, block](v8::Isolate*                       iso,
                                                                   const v8::Local<v8::Context>       ctx,
                                                                   std::vector<v8::Local<v8::Value>>& args) {
                                             const auto param = v8::Object::New(iso);
                                             setPropStr(ctx, param, "friendUid", targetUid);
                                             setPropBool(ctx, param, "tempBlock", block);
                                             setPropBool(ctx, param, "tempBothDel", true);
                                             args.emplace_back(param);
                                         });
        !r) {
        throw std::runtime_error(r.error().message);
    }
}

auto NtEngineServiceBackend::sendProfileLike(const std::int64_t userUin, const std::int32_t times)
        -> Async::Future<void> {
    auto uid = co_await requireUserUid(*this, userUin);
    if (!uid) {
        throw std::runtime_error(uid.error().message);
    }
    if (auto r = co_await callKernelVoid(
                "ProfileLikeService",
                "setBuddyProfileLike",
                [targetUid = *uid,
                 times](v8::Isolate* iso, const v8::Local<v8::Context> ctx, std::vector<v8::Local<v8::Value>>& args) {
                    bool isFriend = false;
                    if (const auto buddySvc = NtSessionBridge::instance().getService(iso, ctx, "getBuddyService");
                        !buddySvc.IsEmpty()) {
                        v8::Local<v8::Value> bArgs[1] = {v8Str(iso, targetUid)};
                        if (const auto br = callMethod(ctx, buddySvc, "isBuddy", bArgs); br && (*br)->IsBoolean()) {
                            isFriend = (*br)->BooleanValue(iso);
                        }
                    }
                    const auto info = v8::Object::New(iso);
                    setPropStr(ctx, info, "friendUid", targetUid);
                    setPropInt(ctx, info, "sourceId", isFriend ? 71 : 20);
                    setPropInt(ctx, info, "doLikeCount", times > 0 ? times : 1);
                    setPropInt(ctx, info, "doLikeTollCount", 0);
                    args.emplace_back(info);
                });
        !r) {
        throw std::runtime_error(r.error().message);
    }
}

auto NtEngineServiceBackend::isFriendBlacklisted(const std::int64_t userUin) -> Async::Future<bool> {
    if (userUin <= 0) {
        co_return false;
    }
    auto uid = co_await resolveUid(userUin);
    if (!uid) {
        co_return unexpected(uid.error());
    }
    if (uid->empty()) {
        co_return false;
    }
    const auto res = co_await callKernel<bool>(
            "BuddyService",
            "isBlocked",
            [uid = *uid](v8::Isolate* iso, v8::Local<v8::Context>, std::vector<v8::Local<v8::Value>>& args) {
                args.emplace_back(v8Str(iso, uid));
            },
            [](v8::Isolate* iso, v8::Local<v8::Context>, const v8::Local<v8::Value> val) {
                return toBool(iso, val, false);
            },
            false);
    if (!res) {
        co_return unexpected(res.error());
    }
    co_return *res;
}

auto NtEngineServiceBackend::setFriendBlock(const std::int64_t userUin, const bool block) -> Async::Future<void> {
    auto uid = co_await requireUserUid(*this, userUin);
    if (!uid) {
        throw std::runtime_error(uid.error().message);
    }
    if (auto r = co_await callKernelVoid("BuddyService",
                                         "setBlock",
                                         [targetUid = *uid, block](v8::Isolate* iso,
                                                                   v8::Local<v8::Context>,
                                                                   std::vector<v8::Local<v8::Value>>& args) {
                                             args.emplace_back(v8Str(iso, targetUid));
                                             args.emplace_back(v8::Boolean::New(iso, block));
                                         });
        !r) {
        throw std::runtime_error(r.error().message);
    }
}

auto NtEngineServiceBackend::requestAddFriend(const std::int64_t userUin,
                                              std::string        message,
                                              std::string        remark,
                                              const std::int32_t categoryId) -> Async::Future<void> {
    if (userUin <= 0) {
        throw std::runtime_error("Invalid userUin for requestAddFriend");
    }
    std::string uid;
    if (auto resolved = co_await resolveUid(userUin); resolved && !resolved->empty()) {
        uid = std::move(*resolved);
    }
    const auto uinStr = std::to_string(userUin);
    const int  catId  = categoryId >= 0 ? categoryId : 0;

    int addFriendSetting = 1; // 1 = NeedVerify default
    if (auto settingRes = co_await callKernel<int>(
                "AddBuddyService",
                "getBuddySetting",
                [uinStr,
                 uid](v8::Isolate* iso, const v8::Local<v8::Context> ctx, std::vector<v8::Local<v8::Value>>& args) {
                    const auto targetInfo = v8::Object::New(iso);
                    setPropStr(ctx, targetInfo, "uin", uinStr);
                    if (!uid.empty()) {
                        setPropStr(ctx, targetInfo, "uid", uid);
                    }
                    const auto req = v8::Object::New(iso);
                    setProp(ctx, req, "targetInfo", targetInfo);
                    setPropInt(ctx, req, "sourceId", 1);
                    setPropInt(ctx, req, "sourceSubId", 3);
                    setPropInt(ctx, req, "version", 1);
                    args.emplace_back(v8Str(iso, "CloverCore"));
                    args.emplace_back(req);
                    args.emplace_back(makeV8Uint8Array(iso, {}));
                },
                [](v8::Isolate*, const v8::Local<v8::Context> c, const v8::Local<v8::Value> v) {
                    if (v->IsObject()) {
                        if (const auto rsp = getProp(c, v.As<v8::Object>(), "rsp"); rsp->IsObject()) {
                            return toInt32(c, getProp(c, rsp.As<v8::Object>(), "querySetting"), 1);
                        }
                    }
                    return 1;
                });
        settingRes) {
        addFriendSetting = *settingRes;
    }

    auto addRes = co_await callKernel<int>(
            "AddBuddyService",
            "addBuddy",
            [uinStr, uid, addFriendSetting, message, remark, catId](
                    v8::Isolate* iso, const v8::Local<v8::Context> ctx, std::vector<v8::Local<v8::Value>>& args) {
                const auto targetInfo = v8::Object::New(iso);
                setPropStr(ctx, targetInfo, "uin", uinStr);
                if (!uid.empty()) {
                    setPropStr(ctx, targetInfo, "uid", uid);
                }
                const auto req = v8::Object::New(iso);
                setProp(ctx, req, "targetInfo", targetInfo);
                setPropInt(ctx, req, "addFriendSetting", addFriendSetting);
                setPropInt(ctx, req, "myAllowFlag", 1);
                setPropStr(ctx, req, "answer", message);
                setPropInt(ctx, req, "sourceId", 1);
                setPropInt(ctx, req, "sourceSubId", 3);
                setProp(ctx, req, "name", makeV8Uint8Array(iso, stringBytesSpan(uinStr)));
                setProp(ctx, req, "name1", makeV8Uint8Array(iso, stringBytesSpan(uinStr)));
                setPropBool(ctx, req, "isContactFriend", false);
                setProp(ctx, req, "remark", makeV8Uint8Array(iso, stringBytesSpan(remark)));
                setPropInt(ctx, req, "showMyCard", 1);
                setPropInt(ctx, req, "myFriendGroupId", catId);
                args.emplace_back(v8Str(iso, "1-3"));
                args.emplace_back(req);
                args.emplace_back(makeV8Uint8Array(iso, {}));
            },
            [](v8::Isolate* iso, const v8::Local<v8::Context> c, const v8::Local<v8::Value> v) -> Expected<int> {
                if (v->IsObject()) {
                    if (const auto rspVal = getProp(c, v.As<v8::Object>(), "rsp"); rspVal->IsObject()) {
                        const auto rspObj = rspVal.As<v8::Object>();
                        if (const auto r = toInt32(c, getProp(c, rspObj, "result"), 0); r != 0) {
                            const auto msg = toUtf8(iso, getProp(c, rspObj, "errorString"));
                            return unexpected(makeError(ErrorCategory::General,
                                                        CommonErrorCode::OperationFailed,
                                                        std::format("addBuddy failed (rsp.result={}): {}", r, msg)));
                        }
                    }
                }
                return 0;
            });
    if (addRes) {
        co_return;
    }

    if (addRes.error().code != static_cast<std::int32_t>(CommonErrorCode::InvalidState)) {
        throw std::runtime_error(addRes.error().message);
    }

    if (auto r = co_await callKernelVoid(
                "BuddyService",
                "reqToAddFriends",
                [uinStr,
                 uid = std::move(uid),
                 addFriendSetting,
                 message = std::move(message),
                 remark  = std::move(remark),
                 catId](v8::Isolate* iso, const v8::Local<v8::Context> ctx, std::vector<v8::Local<v8::Value>>& args) {
                    const auto reqInfo = v8::Object::New(iso);
                    setPropStr(ctx, reqInfo, "buddyUid", uid);
                    setPropStr(ctx, reqInfo, "buddyUin", uinStr);
                    setPropStr(ctx, reqInfo, "phoneNumber", "");
                    setPropInt(ctx, reqInfo, "addFriendSetting", addFriendSetting);
                    setPropStr(ctx, reqInfo, "answer", message);
                    setPropStr(ctx, reqInfo, "verifyInfo", message);
                    setPropStr(ctx, reqInfo, "remark", remark);
                    setPropInt(ctx, reqInfo, "defaultCatgory", catId);
                    setPropInt(ctx, reqInfo, "sourceID", 1);
                    setPropInt(ctx, reqInfo, "sourceSubID", 3);
                    setPropBool(ctx, reqInfo, "qzoneNotWatch", false);
                    setPropBool(ctx, reqInfo, "qzoneNotWatched", false);
                    setPropBool(ctx, reqInfo, "onlyChat", false);
                    args.emplace_back(reqInfo);
                });
        !r) {
        throw std::runtime_error(r.error().message);
    }
}

auto NtEngineServiceBackend::getFriendPendingRequests() -> Async::Future<std::vector<Nt::FriendRequestInfo>> {
    auto fetched = co_await NtSessionBridge::instance().runAsync<std::vector<Nt::FriendRequestInfo>>(
            [](v8::Isolate*                                              iso,
               const v8::Local<v8::Context>                              ctx,
               const Async::Promise<std::vector<Nt::FriendRequestInfo>>& p) {
                const auto buddySvc = NtSessionBridge::instance().getService(iso, ctx, "getBuddyService");
                if (buddySvc.IsEmpty()) {
                    p.reject(makeError(
                            ErrorCategory::Plugin, CommonErrorCode::InvalidState, "BuddyService unavailable"));
                    return;
                }
                auto       waitFut = NtEventRouter::instance().awaitBuddyReqChange(iso, ctx, 3000);
                const auto res     = callMethod(ctx, buddySvc, "getBuddyReq");
                if (!res) {
                    NtEventRouter::instance().cancelBuddyReqChange(res.error());
                    p.reject(res.error());
                    return;
                }
                attachV8PromiseContinuation(
                        iso,
                        ctx,
                        *res,
                        [iso, waitFut = std::move(waitFut), p](const v8::Local<v8::Context> c,
                                                               const v8::Local<v8::Value>   v) mutable {
                            if (auto ok = checkNtCallResult(iso, c, v, "getBuddyReq"); !ok) {
                                NtEventRouter::instance().cancelBuddyReqChange(ok.error());
                                p.reject(ok.error());
                                return;
                            }
                            waitFut.then([p](Expected<std::vector<Nt::FriendRequestInfo>> evRes) mutable {
                                if (evRes) {
                                    p.resolve(std::move(*evRes));
                                } else {
                                    p.resolve(NtStore::instance().listPendingFriendRequests());
                                }
                            });
                        },
                        [p](const std::string& errStr) mutable {
                            const auto err =
                                    makeError(ErrorCategory::General, CommonErrorCode::OperationFailed, errStr);
                            NtEventRouter::instance().cancelBuddyReqChange(err);
                            p.reject(err);
                        });
            });
    if (!fetched) {
        co_return unexpected(fetched.error());
    }
    auto                     list = std::move(*fetched);
    std::vector<std::string> missingUids;
    for (const auto& r: list) {
        if (r.initiatorUin == 0 && !r.initiatorUid.empty()) {
            missingUids.push_back(r.initiatorUid);
        }
    }
    if (!missingUids.empty()) {
        if (auto uinMap = co_await resolveUins(missingUids); uinMap) {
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

auto NtEngineServiceBackend::handleFriendRequest(std::string flag, const bool approve, std::string remark)
        -> Async::Future<void> {
    if (flag.starts_with("doubt:")) {
        auto res = approve ? co_await approveDoubtFriendRequest(std::move(flag), std::move(remark))
                           : co_await deleteDoubtFriendRequest(std::move(flag));
        if (!res) {
            throw std::runtime_error(res.error().message);
        }
        co_return;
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

    auto ok = co_await callKernelVoid("BuddyService",
                                      "approvalFriendRequest",
                                      [friendUid, reqTime, approve, remark](v8::Isolate*                       iso,
                                                                            const v8::Local<v8::Context>       ctx,
                                                                            std::vector<v8::Local<v8::Value>>& args) {
                                          const auto arg = v8::Object::New(iso);
                                          setPropStr(ctx, arg, "friendUid", friendUid);
                                          setPropStr(ctx, arg, "reqTime", std::to_string(reqTime));
                                          setPropBool(ctx, arg, "accept", approve);
                                          if (!approve && !remark.empty()) {
                                              setPropStr(ctx, arg, "refuseMsg", remark);
                                          }
                                          args.emplace_back(arg);
                                      });
    if (!ok) {
        throw std::runtime_error(ok.error().message);
    }
    NtStore::instance().removeFriendRequest(flag);

    if (approve && !remark.empty()) {
        if (auto remRes = co_await callKernelVoid(
                    "BuddyService",
                    "setBuddyRemark",
                    [friendUid, remark = std::move(remark)](v8::Isolate*                       iso,
                                                            const v8::Local<v8::Context>       ctx,
                                                            std::vector<v8::Local<v8::Value>>& args) {
                        const auto rp = v8::Object::New(iso);
                        setPropStr(ctx, rp, "uid", friendUid);
                        setPropStr(ctx, rp, "remark", remark);
                        args.emplace_back(rp);
                    });
            !remRes) {
            throw std::runtime_error(remRes.error().message);
        }
    }
    co_return;
}

auto NtEngineServiceBackend::getDoubtFriendRequests(const std::int32_t count)
        -> Async::Future<std::vector<Nt::FriendRequestInfo>> {
    const auto reqId  = std::to_string(nowEpochMillis());
    const int  reqNum = count > 0 ? count : 20;

    auto fetched = co_await NtSessionBridge::instance().runAsync<std::vector<Nt::FriendRequestInfo>>(
            [reqId, reqNum](v8::Isolate*                                              iso,
                            const v8::Local<v8::Context>                              ctx,
                            const Async::Promise<std::vector<Nt::FriendRequestInfo>>& p) {
                const auto buddySvc = NtSessionBridge::instance().getService(iso, ctx, "getBuddyService");
                if (buddySvc.IsEmpty()) {
                    p.reject(makeError(
                            ErrorCategory::Plugin, CommonErrorCode::InvalidState, "BuddyService unavailable"));
                    return;
                }
                auto waitFut = NtEventRouter::instance().awaitDoubtBuddyReqChange(iso, ctx, reqId, 5000);
                v8::Local<v8::Value> args[3] = {
                        v8Str(iso, reqId),
                        v8::Integer::New(iso, reqNum),
                        v8Str(iso, ""),
                };
                const auto res = callMethod(ctx, buddySvc, "getDoubtBuddyReq", args);
                if (!res) {
                    NtEventRouter::instance().cancelDoubtBuddyReqChange(reqId, res.error());
                    p.reject(res.error());
                    return;
                }
                attachV8PromiseContinuation(
                        iso,
                        ctx,
                        *res,
                        [iso, reqId, waitFut = std::move(waitFut), p](const v8::Local<v8::Context> c,
                                                                      const v8::Local<v8::Value>   v) mutable {
                            if (auto ok = checkNtCallResult(iso, c, v, "getDoubtBuddyReq"); !ok) {
                                NtEventRouter::instance().cancelDoubtBuddyReqChange(reqId, ok.error());
                                p.reject(ok.error());
                                return;
                            }
                            waitFut.then([p](Expected<std::vector<Nt::FriendRequestInfo>> evRes) mutable {
                                if (evRes) {
                                    p.resolve(std::move(*evRes));
                                } else {
                                    p.resolve(NtStore::instance().listDoubtFriendRequests());
                                }
                            });
                        },
                        [reqId, p](const std::string& errStr) mutable {
                            const auto err =
                                    makeError(ErrorCategory::General, CommonErrorCode::OperationFailed, errStr);
                            NtEventRouter::instance().cancelDoubtBuddyReqChange(reqId, err);
                            p.reject(err);
                        });
            });
    if (!fetched) {
        co_return unexpected(fetched.error());
    }

    auto                     list = std::move(*fetched);
    std::vector<std::string> missingUids;
    for (const auto& r: list) {
        if (r.initiatorUin == 0 && !r.initiatorUid.empty()) {
            missingUids.push_back(r.initiatorUid);
        }
    }
    if (!missingUids.empty()) {
        if (auto uinMap = co_await resolveUins(missingUids); uinMap) {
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

auto NtEngineServiceBackend::approveDoubtFriendRequest(std::string flagOrUid, std::string remark)
        -> Async::Future<void> {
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
    if (auto res = co_await callKernelVoid(
                "BuddyService",
                "approvalDoubtBuddyReq",
                [uid, groupCode = std::move(groupCode), remark = std::move(remark)](
                        v8::Isolate* iso, v8::Local<v8::Context>, std::vector<v8::Local<v8::Value>>& args) {
                    args.emplace_back(v8Str(iso, uid));
                    args.emplace_back(v8Str(iso, groupCode));
                    args.emplace_back(v8Str(iso, remark));
                });
        !res) {
        throw std::runtime_error(res.error().message);
    }
    NtStore::instance().removeDoubtFriendRequest(uid);
    co_return;
}

auto NtEngineServiceBackend::deleteDoubtFriendRequest(std::string flagOrUid) -> Async::Future<void> {
    std::string uid = std::move(flagOrUid);
    if (uid.starts_with("doubt:")) {
        const auto p1 = uid.find(':', 6);
        uid           = p1 != std::string::npos ? uid.substr(6, p1 - 6) : uid.substr(6);
    }
    if (uid.empty()) {
        throw std::runtime_error("empty doubt request uid");
    }
    if (auto res = co_await callKernelVoid(
                "BuddyService",
                "delDoubtBuddyReq",
                [uid](v8::Isolate* iso, v8::Local<v8::Context>, std::vector<v8::Local<v8::Value>>& args) {
                    args.emplace_back(v8Str(iso, uid));
                });
        !res) {
        throw std::runtime_error(res.error().message);
    }
    NtStore::instance().removeDoubtFriendRequest(uid);
    co_return;
}

auto NtEngineServiceBackend::getFriendShareCardArkJson(const std::int64_t userUin) -> Async::Future<std::string> {
    if (userUin <= 0) {
        co_return unexpected(makeError(ErrorCategory::Plugin, CommonErrorCode::InvalidArgument, "Invalid userUin"));
    }
    auto ark = co_await callKernel<std::string>(
            "BuddyService",
            "getBuddyRecommendContactArkJson",
            [userUin](v8::Isolate* iso, v8::Local<v8::Context>, std::vector<v8::Local<v8::Value>>& args) {
                args.emplace_back(v8Str(iso, std::to_string(userUin)));
                args.emplace_back(v8Str(iso, ""));
            },
            [](v8::Isolate* iso, const v8::Local<v8::Context> c, const v8::Local<v8::Value> v) {
                return v->IsObject() ? toUtf8(iso, getProp(c, v.As<v8::Object>(), "arkMsg")) : std::string{};
            });
    if (!ark) {
        co_return unexpected(ark.error());
    }
    co_return std::move(*ark);
}

} // namespace CloverNT::Core::NtEngine
