#include <CloverNT/API/HostEnv.hpp>
#include <CloverNT/Core/Nt/Protocol/MediaInspector.hpp>
#include <CloverNT/Core/Nt/Services/NtEngineServiceBackend.hpp>
#include <CloverNT/Core/Nt/Session/NtEventRouter.hpp>
#include <CloverNT/Core/Nt/Session/NtKernelDispatcher.hpp>
#include <CloverNT/Core/Nt/Store/NtStore.hpp>
#include <CloverNT/Core/Nt/Store/ResourceResolver.hpp>

#include <array>
#include <filesystem>
#include <format>
#include <utility>

namespace CloverNT::Core::NtEngine {

auto makeV8Peer(v8::Isolate* isolate, const v8::Local<v8::Context> ctx, const Nt::Peer& peer) -> v8::Local<v8::Object> {
    const auto obj = v8::Object::New(isolate);
    setPropInt(ctx, obj, "chatType", peer.chatType);
    setPropStr(ctx, obj, "peerUid", peer.peerUid);
    setPropStr(ctx, obj, "guildId", peer.guildId);
    return obj;
}

namespace {

    [[nodiscard]] auto formatUinForQqCookies(const std::int64_t uin) -> std::string {
        if (uin <= 0) {
            return "o0000000000";
        }
        const auto s = std::to_string(uin);
        if (s.size() < 10) {
            return "o" + std::string(10 - s.size(), '0') + s;
        }
        return "o" + s;
    }

    [[nodiscard]] auto parseUserProfile(v8::Isolate*                 isolate,
                                        const v8::Local<v8::Context> ctx,
                                        const v8::Local<v8::Object>  item) -> Nt::UserProfile {
        Nt::UserProfile prof{};
        const auto      core =
                getProp(ctx, item, "coreInfo")->IsObject() ? getProp(ctx, item, "coreInfo").As<v8::Object>() : item;
        const auto base =
                getProp(ctx, item, "baseInfo")->IsObject() ? getProp(ctx, item, "baseInfo").As<v8::Object>() : item;
        prof.uid = toUtf8(isolate, getProp(ctx, core, "uid"));
        if (prof.uid.empty()) {
            prof.uid = toUtf8(isolate, getProp(ctx, item, "uid"));
        }
        prof.uin      = toInt64(ctx, getProp(ctx, core, "uin"), toInt64(ctx, getProp(ctx, item, "uin")));
        prof.nickname = toUtf8(isolate, getProp(ctx, core, "nick"));
        if (prof.nickname.empty()) {
            prof.nickname = toUtf8(isolate, getProp(ctx, item, "nick"));
        }
        prof.remark        = toUtf8(isolate, getProp(ctx, core, "remark"));
        prof.qid           = toUtf8(isolate, getProp(ctx, base, "qid"));
        prof.signature     = toUtf8(isolate, getProp(ctx, base, "longNick"));
        prof.sex           = toInt32(ctx, getProp(ctx, base, "sex"));
        prof.age           = toInt32(ctx, getProp(ctx, base, "age"));
        prof.birthdayYear  = toInt32(ctx, getProp(ctx, base, "birthday_year"));
        prof.birthdayMonth = toInt32(ctx, getProp(ctx, base, "birthday_month"));
        prof.birthdayDay   = toInt32(ctx, getProp(ctx, base, "birthday_day"));
        if (const auto bday = getProp(ctx, base, "birthday"); bday->IsObject()) {
            const auto bObj    = bday.As<v8::Object>();
            prof.birthdayYear  = toInt32(ctx, getProp(ctx, bObj, "birthday_year"), prof.birthdayYear);
            prof.birthdayMonth = toInt32(ctx, getProp(ctx, bObj, "birthday_month"), prof.birthdayMonth);
            prof.birthdayDay   = toInt32(ctx, getProp(ctx, bObj, "birthday_day"), prof.birthdayDay);
        }
        prof.country   = toUtf8(isolate, getProp(ctx, base, "country"));
        prof.province  = toUtf8(isolate, getProp(ctx, base, "province"));
        prof.city      = toUtf8(isolate, getProp(ctx, base, "city"));
        prof.level     = toInt32(ctx, getProp(ctx, base, "qqLevel"));
        prof.loginDays = toInt32(ctx, getProp(ctx, base, "loginDays"), toInt32(ctx, getProp(ctx, item, "loginDays")));
        prof.registerTime = toInt64(ctx, getProp(ctx, base, "regTime"));
        prof.isBuddy      = toBool(isolate, getProp(ctx, item, "isBuddy"), false);
        prof.isVip = toBool(isolate, getProp(ctx, base, "isVip"), toBool(isolate, getProp(ctx, item, "isVip"), false));
        if (const auto vas = getProp(ctx, item, "vasInfo"); !vas.IsEmpty() && vas->IsObject()) {
            if (const auto vObj = vas.As<v8::Object>(); toBool(isolate, getProp(ctx, vObj, "vipFlag"), false) ||
                                                        toBool(isolate, getProp(ctx, vObj, "yearVipFlag"), false) ||
                                                        toBool(isolate, getProp(ctx, vObj, "svipFlag"), false)) {
                prof.isVip = true;
            }
        }
        if (prof.uin > 0) {
            prof.avatarUrl = formatUserAvatarUrl(prof.uin);
        }
        if (!prof.uid.empty() && prof.uin > 0) {
            NtStore::instance().recordUidUin(prof.uid, prof.uin);
        }
        return prof;
    }

    [[nodiscard]] auto readUserFromProfileMap(v8::Isolate*                 isolate,
                                              const v8::Local<v8::Context> ctx,
                                              const v8::Local<v8::Value>   mapOrObj,
                                              const std::string&           uid) -> std::optional<Nt::UserProfile> {
        if (mapOrObj.IsEmpty()) {
            return std::nullopt;
        }
        if (const auto direct = lookupV8MapOrObject(isolate, ctx, mapOrObj, uid);
            !direct.IsEmpty() && direct->IsObject()) {
            return parseUserProfile(isolate, ctx, direct.As<v8::Object>());
        }
        if (mapOrObj->IsObject()) {
            const auto o = mapOrObj.As<v8::Object>();
            if (const auto got = lookupV8MapOrObject(isolate, ctx, getProp(ctx, o, "profiles"), uid);
                !got.IsEmpty() && got->IsObject()) {
                return parseUserProfile(isolate, ctx, got.As<v8::Object>());
            }
            if (const auto got = lookupV8MapOrObject(isolate, ctx, getProp(ctx, o, "detail"), uid);
                !got.IsEmpty() && got->IsObject()) {
                const auto dObj = got.As<v8::Object>();
                if (const auto simple = getProp(ctx, dObj, "simpleInfo"); !simple.IsEmpty() && simple->IsObject()) {
                    return parseUserProfile(isolate, ctx, simple.As<v8::Object>());
                }
                return parseUserProfile(isolate, ctx, dObj);
            }
        }
        return std::nullopt;
    }

    [[nodiscard]] auto parseUserStatusObj(v8::Isolate*                 isolate,
                                          const v8::Local<v8::Context> ctx,
                                          const v8::Local<v8::Object>  o) -> Nt::UserStatusDetail {
        Nt::UserStatusDetail st{};
        const auto inner = getProp(ctx, o, "status")->IsObject() ? getProp(ctx, o, "status").As<v8::Object>() : o;
        st.uid           = toUtf8(isolate, getProp(ctx, inner, "uid"));
        if (st.uid.empty())
            st.uid = toUtf8(isolate, getProp(ctx, o, "uid"));
        st.uin = toInt64(ctx, getProp(ctx, inner, "uin"), toInt64(ctx, getProp(ctx, o, "uin")));
        if (st.uin <= 0 && !st.uid.empty()) {
            st.uin = resolveUinFromKernelSync(isolate, ctx, st.uid);
        }
        st.status        = toInt32(ctx, getProp(ctx, inner, "status"), 0);
        st.extStatus     = toInt32(ctx, getProp(ctx, inner, "extStatus"), 0);
        st.batteryStatus = toInt32(ctx, getProp(ctx, inner, "batteryStatus"), 0);
        st.termDesc      = toUtf8(isolate, getProp(ctx, inner, "termDesc"));
        if (const auto cust = getProp(ctx, inner, "customStatus"); cust->IsObject()) {
            const auto cObj = cust.As<v8::Object>();
            st.customText   = toUtf8(isolate, getProp(ctx, cObj, "wording"));
            st.customFaceId = toInt32(ctx, getProp(ctx, cObj, "faceId"));
        }
        return st;
    }

} // namespace

bool NtEngineServiceBackend::isReady() const noexcept {
    return NtSessionBridge::instance().isSessionReady();
}

bool NtEngineServiceBackend::isOnline() const noexcept {
    return NtStore::instance().isOnline() || NtSessionBridge::instance().isSessionReady();
}

auto NtEngineServiceBackend::invokeKernel(std::string serviceName, std::string methodName, std::string argsJson)
        -> Async::Future<std::string> {
    return invokeKernelJson(std::move(serviceName), std::move(methodName), std::move(argsJson));
}

auto NtEngineServiceBackend::getSelfInfo() -> Async::Future<Nt::AccountInfo> {
    auto cached = NtStore::instance().getSelfAccount();
    if (cached.uin > 0 && !cached.nickname.empty()) {
        co_return cached;
    }
    if (!cached.uid.empty()) {
        if (auto prof = co_await getProfileByUid(cached.uid, false); prof && *prof) {
            const auto uin  = cached.uin > 0 ? cached.uin : (*prof)->uin;
            const auto nick = !(*prof)->nickname.empty() ? (*prof)->nickname : cached.nickname;
            if (uin > 0) {
                NtStore::instance().setSelfAccount(uin, cached.uid, nick, isOnline());
                co_return NtStore::instance().getSelfAccount();
            }
        }
    }
    if (cached.uin <= 0) {
        co_return unexpected(
                makeError(ErrorCategory::Plugin, CommonErrorCode::InvalidState, "QQNT account is not logged in"));
    }
    if (cached.avatarUrl.empty()) {
        cached.avatarUrl = formatUserAvatarUrl(cached.uin);
    }
    co_return cached;
}

auto NtEngineServiceBackend::getLoginState() -> Async::Future<Nt::LoginStateInfo> {
    const auto self = NtStore::instance().getSelfAccount();
    return Async::Future<Nt::LoginStateInfo>::resolved(Nt::LoginStateInfo{
            .loggedIn = self.uin > 0 || NtSessionBridge::instance().isSessionReady(),
            .online   = isOnline(),
            .status   = isOnline() ? 10 : 0,
            .uin      = self.uin,
            .uid      = self.uid,
            .nickname = self.nickname,
            .phase    = Host::phase(),
    });
}

auto NtEngineServiceBackend::fetchQrCode() -> Async::Future<Nt::QrCodeInfo> {
    return NtSessionBridge::instance().runAsync<Nt::QrCodeInfo>([](v8::Isolate*                          iso,
                                                                   const v8::Local<v8::Context>          ctx,
                                                                   const Async::Promise<Nt::QrCodeInfo>& p) {
        const auto loginSvc = NtSessionBridge::instance().loginService(iso);
        if (loginSvc.IsEmpty()) {
            if (const auto cached = NtStore::instance().getLastQrCode()) {
                p.resolve(*cached);
                return;
            }
            p.reject(makeError(ErrorCategory::Plugin, CommonErrorCode::InvalidState, "Login service unavailable"));
            return;
        }
        const auto waitFut = NtEventRouter::instance().awaitQrCode(iso, ctx, 10000);
        if (auto res = callMethod(ctx, loginSvc, "getQRCodePicture"); !res) {
            p.reject(res.error());
            return;
        }
        waitFut.then([p](Expected<Nt::QrCodeInfo> qrRes) mutable {
            if (qrRes) {
                p.resolve(std::move(*qrRes));
            } else if (const auto cached = NtStore::instance().getLastQrCode()) {
                p.resolve(*cached);
            } else {
                p.reject(qrRes.error());
            }
        });
    });
}

auto NtEngineServiceBackend::startQrPolling() -> Async::Future<void> {
    return callKernelVoid("LoginService",
                          "getQRCodePicture",
                          [](v8::Isolate*, v8::Local<v8::Context>, std::vector<v8::Local<v8::Value>>&) {});
}

auto NtEngineServiceBackend::abortQrPolling() -> Async::Future<void> {
    return callKernelVoid("LoginService",
                          "abortPolling",
                          [](v8::Isolate*, v8::Local<v8::Context>, std::vector<v8::Local<v8::Value>>&) {});
}

auto NtEngineServiceBackend::cancelQrLogin() -> Async::Future<void> {
    return abortQrPolling();
}

auto NtEngineServiceBackend::loginWithPassword(const std::int64_t uin, std::string passwordMd5Hex)
        -> Async::Future<void> {
    return callKernelVoid("LoginService",
                          "passwordLogin",
                          [uin, pwd = std::move(passwordMd5Hex)](v8::Isolate*                       iso,
                                                                 const v8::Local<v8::Context>       ctx,
                                                                 std::vector<v8::Local<v8::Value>>& args) {
                              const auto emptyBytes = makeV8Uint8Array(iso, {});
                              const auto req        = v8::Object::New(iso);
                              setPropStr(ctx, req, "uin", std::to_string(uin));
                              setPropStr(ctx, req, "passwordMd5", pwd.size() == 32 ? pwd : md5StringHex(pwd));
                              setPropInt(ctx, req, "step", 0);
                              setProp(ctx, req, "newDeviceLoginSig", emptyBytes);
                              setProp(ctx, req, "unusualDeviceCheckSig", emptyBytes);
                              setProp(ctx, req, "proofWaterSig", emptyBytes);
                              setProp(ctx, req, "proofWaterRand", emptyBytes);
                              setProp(ctx, req, "proofWaterSid", emptyBytes);
                              setPropStr(ctx, req, "registerSucceedSig", "");
                              setPropBool(ctx, req, "isAutoLogin", true);
                              args.emplace_back(req);
                          });
}

auto NtEngineServiceBackend::quickLogin(const std::int64_t uin) -> Async::Future<void> {
    return callKernelVoid("LoginService",
                          "quickLoginWithUin",
                          [uin](v8::Isolate* iso, v8::Local<v8::Context>, std::vector<v8::Local<v8::Value>>& args) {
                              args.emplace_back(v8Str(iso, std::to_string(uin)));
                          });
}

auto NtEngineServiceBackend::getQuickLoginList() -> Async::Future<std::vector<Nt::QuickLoginAccount>> {
    return callKernel<std::vector<Nt::QuickLoginAccount>>(
            "LoginService",
            "getLoginList",
            [](v8::Isolate*, v8::Local<v8::Context>, std::vector<v8::Local<v8::Value>>&) {},
            [](v8::Isolate* iso, const v8::Local<v8::Context> c, const v8::Local<v8::Value> v) {
                std::vector<Nt::QuickLoginAccount> out;
                if (v->IsObject()) {
                    if (const auto arrVal = getProp(c, v.As<v8::Object>(), "LocalLoginInfoList"); arrVal->IsArray()) {
                        const auto arr = arrVal.As<v8::Array>();
                        for (std::uint32_t i = 0; i < arr->Length(); ++i) {
                            v8::Local<v8::Value> elem;
                            if (!arr->Get(c, i).ToLocal(&elem) || !elem->IsObject())
                                continue;
                            const auto o = elem.As<v8::Object>();
                            out.push_back(Nt::QuickLoginAccount{
                                    .uin        = toInt64(c, getProp(c, o, "uin")),
                                    .uid        = toUtf8(iso, getProp(c, o, "uid")),
                                    .nickname   = toUtf8(iso, getProp(c, o, "nickName")),
                                    .avatarPath = toUtf8(iso, getProp(c, o, "facePath")),
                                    .autoLogin  = toBool(iso, getProp(c, o, "isAutoLogin")),
                            });
                        }
                    }
                }
                return out;
            },
            false);
}

auto NtEngineServiceBackend::deleteLoginAccount(const std::int64_t uin) -> Async::Future<void> {
    return callKernelVoid("LoginService",
                          "deleteLoginInfo",
                          [uin](v8::Isolate* iso, v8::Local<v8::Context>, std::vector<v8::Local<v8::Value>>& args) {
                              args.emplace_back(v8Str(iso, std::to_string(uin)));
                          });
}

auto NtEngineServiceBackend::resetLoginInfo() -> Async::Future<void> {
    return callKernelVoid("LoginService",
                          "resetLoginInfo",
                          [](v8::Isolate*, v8::Local<v8::Context>, std::vector<v8::Local<v8::Value>>&) {});
}

auto NtEngineServiceBackend::submitSmsCode(std::string code) -> Async::Future<void> {
    return callKernelVoid("LoginService",
                          "checkSms",
                          [code = std::move(code)](v8::Isolate*                       iso,
                                                   const v8::Local<v8::Context>       ctx,
                                                   std::vector<v8::Local<v8::Value>>& args) {
                              const auto req = v8::Object::New(iso);
                              setPropStr(ctx, req, "smsCode", code);
                              args.emplace_back(req);
                          });
}

auto NtEngineServiceBackend::getMachineGuid() -> Async::Future<std::string> {
    return NtSessionBridge::instance().runAsync<std::string>(
            [](v8::Isolate* iso, const v8::Local<v8::Context> ctx, const Async::Promise<std::string>& p) {
                if (const auto ls = NtSessionBridge::instance().loginService(iso); !ls.IsEmpty()) {
                    if (const auto r = callMethod(ctx, ls, "getMachineGuid"); r && (*r)->IsString()) {
                        if (auto guid = toUtf8(iso, *r); !guid.empty()) {
                            p.resolve(std::move(guid));
                            return;
                        }
                    }
                }
                if (const auto misc = resolveKernelService(iso, ctx, "NodeMiscService"); !misc.IsEmpty()) {
                    if (const auto r = callMethod(ctx, misc, "getMachineGUID"); r) {
                        attachV8PromiseContinuation(
                                iso,
                                ctx,
                                *r,
                                [iso, p](const v8::Local<v8::Context> c, const v8::Local<v8::Value> v) mutable {
                                    if (v->IsObject()) {
                                        p.resolve(toUtf8(iso, getProp(c, v.As<v8::Object>(), "guid")));
                                    } else {
                                        p.resolve(toUtf8(iso, v));
                                    }
                                },
                                [p](const std::string&) mutable { p.resolve(std::string{}); });
                        return;
                    }
                }
                p.resolve(std::string{});
            });
}

auto NtEngineServiceBackend::setAutoLogin(const bool enable) -> Async::Future<void> {
    return NtSessionBridge::instance().runAsync<void>(
            [enable](v8::Isolate* iso, const v8::Local<v8::Context> ctx, const Async::Promise<>& p) {
                if (const auto ls = NtSessionBridge::instance().loginService(iso); !ls.IsEmpty()) {
                    v8::Local<v8::Value> args[1] = {v8::Boolean::New(iso, enable)};
                    (void) callMethod(ctx, ls, "setAutoLogin", args);
                }
                if (const auto setSvc = resolveKernelService(iso, ctx, "SettingService"); !setSvc.IsEmpty()) {
                    v8::Local<v8::Value> args[1] = {v8::Boolean::New(iso, enable)};
                    if (const auto r = callMethod(ctx, setSvc, "setAutoLoginSwitch", args); r) {
                        attachV8PromiseContinuation(
                                iso,
                                ctx,
                                *r,
                                [p](v8::Local<v8::Context>, v8::Local<v8::Value>) mutable { p.resolve(); },
                                [p](const std::string&) mutable { p.resolve(); });
                        return;
                    }
                }
                p.resolve();
            });
}

auto NtEngineServiceBackend::logout() -> Async::Future<void> {
    return NtSessionBridge::instance().runAsync<void>(
            [](v8::Isolate* iso, const v8::Local<v8::Context> ctx, const Async::Promise<>& p) {
                const auto sess = NtSessionBridge::instance().session(iso);
                if (sess.IsEmpty()) {
                    NtStore::instance().setOnline(false);
                    p.resolve();
                    return;
                }
                if (const auto res = callMethod(ctx, sess, "logoutForAppExit"); res) {
                    attachV8PromiseContinuation(
                            iso,
                            ctx,
                            *res,
                            [p](v8::Local<v8::Context>, v8::Local<v8::Value>) mutable {
                                NtStore::instance().setOnline(false);
                                p.resolve();
                            },
                            [p](const std::string&) mutable {
                                NtStore::instance().setOnline(false);
                                p.resolve();
                            });
                    return;
                }
                v8::Local<v8::Value> closeArgs[1] = {v8Str(iso, "logout")};
                (void) callMethod(ctx, sess, "close", closeArgs);
                NtStore::instance().setOnline(false);
                p.resolve();
            });
}

auto NtEngineServiceBackend::getClientKey() -> Async::Future<Nt::ClientKeyInfo> {
    return callKernel<Nt::ClientKeyInfo>(
            "TicketService",
            "forceFetchClientKey",
            [](v8::Isolate* iso, v8::Local<v8::Context>, std::vector<v8::Local<v8::Value>>& args) {
                args.emplace_back(v8Str(iso, ""));
            },
            [](v8::Isolate* iso, const v8::Local<v8::Context> c, const v8::Local<v8::Value> v) {
                Nt::ClientKeyInfo out{};
                if (v->IsObject()) {
                    const auto o   = v.As<v8::Object>();
                    out.clientKey  = toUtf8(iso, getProp(c, o, "clientKey"));
                    out.expireTime = toInt64(c, getProp(c, o, "expireTime"));
                }
                return out;
            });
}

auto NtEngineServiceBackend::getSkey() -> Async::Future<std::string> {
    const auto pskey = co_await getPskey("qun.qq.com");
    co_return pskey.value_or("");
}

auto NtEngineServiceBackend::getPskeys(std::vector<std::string> domains)
        -> Async::Future<std::map<std::string, std::string>> {
    if (domains.empty()) {
        domains.emplace_back("qun.qq.com");
    }
    return callKernel<std::map<std::string, std::string>>(
            "TipOffService",
            "getPskey",
            [domains = std::move(domains)](
                    v8::Isolate* iso, const v8::Local<v8::Context> ctx, std::vector<v8::Local<v8::Value>>& args) {
                args.emplace_back(makeV8StringArray(iso, ctx, domains));
                args.emplace_back(v8::Boolean::New(iso, true));
            },
            [](v8::Isolate* iso, const v8::Local<v8::Context> c, const v8::Local<v8::Value> v) {
                std::map<std::string, std::string> out;
                if (v->IsObject()) {
                    const auto mapVal = getProp(c, v.As<v8::Object>(), "domainPskeyMap");
                    forEachV8MapOrObject(iso, c, mapVal, [&](std::string k, const v8::Local<v8::Value> val) {
                        if (!k.empty()) {
                            out[std::move(k)] = toUtf8(iso, val);
                        }
                    });
                }
                return out;
            },
            false);
}

auto NtEngineServiceBackend::getPskey(std::string domain) -> Async::Future<std::string> {
    if (domain.empty()) {
        domain = "qun.qq.com";
    }
    auto mapRes = co_await getPskeys({domain});
    if (!mapRes) {
        co_return std::string{};
    }
    if (const auto it = mapRes->find(domain); it != mapRes->end()) {
        co_return it->second;
    }
    co_return std::string{};
}

auto NtEngineServiceBackend::getPt4Token(std::string domain) -> Async::Future<std::string> {
    if (domain.empty()) {
        domain = "qun.qq.com";
    }
    const auto   self = NtStore::instance().getSelfAccount();
    const auto   env  = Host::environment();
    std::int64_t aid  = 16;
    if (!env.appId.empty()) {
        try {
            aid = std::stoll(env.appId);
        } catch (...) {}
    }
    return callKernel<std::string>(
            "ThirdPartySigService",
            "getPT4tokenByUin",
            [uin = self.uin, aid, domain](
                    v8::Isolate* iso, const v8::Local<v8::Context> ctx, std::vector<v8::Local<v8::Value>>& args) {
                const std::array doms = {domain};
                args.emplace_back(v8Str(iso, std::to_string(uin)));
                args.emplace_back(v8::Number::New(iso, static_cast<double>(aid)));
                args.emplace_back(makeV8StringArray(iso, ctx, doms));
            },
            [domain](v8::Isolate* iso, const v8::Local<v8::Context> c, const v8::Local<v8::Value> v) {
                if (!v->IsObject()) {
                    return std::string{};
                }
                const auto o = v.As<v8::Object>();
                if (const auto m = getProp(c, o, "domainPt4tokenMap"); !m.IsEmpty()) {
                    if (const auto got = lookupV8MapOrObject(iso, c, m, domain); !got.IsEmpty()) {
                        if (got->IsObject()) {
                            return toUtf8(iso, getProp(c, got.As<v8::Object>(), "pt4token"));
                        }
                        return toUtf8(iso, got);
                    }
                }
                return toUtf8(iso, getProp(c, o, "pt4token"));
            },
            false);
}

auto NtEngineServiceBackend::getOpenId(const std::int64_t appId, std::string appIdToken) -> Async::Future<std::string> {
    const auto self = NtStore::instance().getSelfAccount();
    return callKernel<std::string>(
            "ThirdPartySigService",
            "getOpenIDByUin",
            [uin = self.uin, appId, token = std::move(appIdToken)](
                    v8::Isolate* iso, v8::Local<v8::Context>, std::vector<v8::Local<v8::Value>>& args) {
                args.emplace_back(v8Str(iso, std::to_string(uin)));
                args.emplace_back(v8::Number::New(iso, static_cast<double>(appId)));
                args.emplace_back(v8Str(iso, token));
            },
            [](v8::Isolate* iso, const v8::Local<v8::Context> c, const v8::Local<v8::Value> v) {
                if (v->IsObject()) {
                    return toUtf8(iso, getProp(c, v.As<v8::Object>(), "openId"));
                }
                return toUtf8(iso, v);
            },
            false);
}

auto NtEngineServiceBackend::getThirdPartySig(const std::int32_t sigType, const std::int64_t appId)
        -> Async::Future<std::string> {
    const auto self = NtStore::instance().getSelfAccount();
    return callKernel<std::string>(
            "ThirdPartySigService",
            "getThirdPartySigByUin",
            [uin = self.uin, sigType, appId](
                    v8::Isolate* iso, v8::Local<v8::Context>, std::vector<v8::Local<v8::Value>>& args) {
                args.emplace_back(v8Str(iso, std::to_string(uin)));
                args.emplace_back(v8::Integer::New(iso, 1));
                args.emplace_back(v8::Integer::New(iso, sigType));
                args.emplace_back(v8::Number::New(iso, static_cast<double>(appId)));
                args.emplace_back(v8Str(iso, ""));
                args.emplace_back(v8Str(iso, ""));
            },
            [](v8::Isolate* iso, const v8::Local<v8::Context> c, const v8::Local<v8::Value> v) {
                if (v->IsObject()) {
                    const auto sigInfo = getProp(c, v.As<v8::Object>(), "sigInfo");
                    const auto target  = sigInfo->IsObject() ? sigInfo.As<v8::Object>() : v.As<v8::Object>();
                    const auto sigVal  = getProp(c, target, "sig");
                    if (sigVal->IsArrayBufferView()) {
                        return bytesToHex(extractV8Bytes(sigVal));
                    }
                    return toUtf8(iso, sigVal);
                }
                return std::string{};
            },
            false);
}

auto NtEngineServiceBackend::getWebCredentials(std::string domain) -> Async::Future<Nt::WebCredentials> {
    if (domain.empty()) {
        domain = "qun.qq.com";
    }
    const auto self      = NtStore::instance().getSelfAccount();
    auto       pskeyRes  = co_await getPskey(domain);
    const auto pskeyVal  = pskeyRes.value_or("");
    const auto bkn       = computeBkn(pskeyVal);
    const auto uinCookie = formatUinForQqCookies(self.uin);

    std::string cookies = std::format("uin={}; p_uin={}", uinCookie, uinCookie);
    if (!pskeyVal.empty()) {
        cookies += std::format("; skey={}; p_skey={}", pskeyVal, pskeyVal);
        if (auto pt4 = co_await getPt4Token(domain); pt4 && !pt4->empty()) {
            cookies += std::format("; pt4_token={}", *pt4);
        }
    }

    co_return Nt::WebCredentials{
            .uin     = std::to_string(self.uin),
            .domain  = std::move(domain),
            .skey    = pskeyVal,
            .pskey   = pskeyVal,
            .bkn     = bkn,
            .cookies = std::move(cookies),
    };
}

auto NtEngineServiceBackend::getCachedUin(const std::string_view uid) const noexcept -> std::int64_t {
    return NtStore::instance().getUin(uid);
}

auto NtEngineServiceBackend::getCachedUid(const std::int64_t userUin) const -> std::string {
    return NtStore::instance().getUid(userUin);
}

auto NtEngineServiceBackend::resolveUids(const std::vector<std::int64_t> uins)
        -> Async::Future<std::map<std::string, std::string>> {
    std::map<std::string, std::string> cachedOut;
    std::vector<std::string>           missing;
    for (const auto u: uins) {
        if (u <= 0)
            continue;
        const auto s = std::to_string(u);
        if (auto cached = NtStore::instance().getUid(u); !cached.empty()) {
            cachedOut[s] = std::move(cached);
        } else {
            missing.push_back(s);
        }
    }
    if (missing.empty()) {
        co_return cachedOut;
    }
    auto fetched = co_await callKernel<std::map<std::string, std::string>>(
            "UixConvertService",
            "getUid",
            [missing](v8::Isolate* iso, const v8::Local<v8::Context> ctx, std::vector<v8::Local<v8::Value>>& args) {
                args.emplace_back(makeV8StringSet(iso, ctx, missing));
            },
            [](v8::Isolate* iso, const v8::Local<v8::Context> c, const v8::Local<v8::Value> v) {
                std::map<std::string, std::string> out;
                if (v->IsObject()) {
                    forEachV8MapOrObject(iso,
                                         c,
                                         getProp(c, v.As<v8::Object>(), "uidInfo"),
                                         [&](std::string k, const v8::Local<v8::Value> val) {
                                             auto uid = toUtf8(iso, val);
                                             if (!k.empty() && !uid.empty()) {
                                                 try {
                                                     NtStore::instance().recordUidUin(uid, std::stoll(k));
                                                 } catch (...) {}
                                                 out[std::move(k)] = std::move(uid);
                                             }
                                         });
                }
                return out;
            },
            false);
    if (fetched) {
        for (auto& [k, v]: *fetched) {
            cachedOut[k] = std::move(v);
        }
    }
    co_return cachedOut;
}

auto NtEngineServiceBackend::resolveUins(const std::vector<std::string> uids)
        -> Async::Future<std::map<std::string, std::int64_t>> {
    std::map<std::string, std::int64_t> cachedOut;
    std::vector<std::string>            missing;
    for (const auto& uid: uids) {
        if (uid.empty())
            continue;
        if (const auto u = NtStore::instance().getUin(uid); u > 0) {
            cachedOut[uid] = u;
        } else {
            missing.push_back(uid);
        }
    }
    if (missing.empty()) {
        co_return cachedOut;
    }
    auto fetched = co_await callKernel<std::map<std::string, std::int64_t>>(
            "UixConvertService",
            "getUin",
            [missing](v8::Isolate* iso, const v8::Local<v8::Context> ctx, std::vector<v8::Local<v8::Value>>& args) {
                args.emplace_back(makeV8StringSet(iso, ctx, missing));
            },
            [](v8::Isolate* iso, const v8::Local<v8::Context> c, const v8::Local<v8::Value> v) {
                std::map<std::string, std::int64_t> out;
                if (v->IsObject()) {
                    forEachV8MapOrObject(iso,
                                         c,
                                         getProp(c, v.As<v8::Object>(), "uinInfo"),
                                         [&](std::string k, const v8::Local<v8::Value> val) {
                                             if (const auto uin = toInt64(c, val); !k.empty() && uin > 0) {
                                                 NtStore::instance().recordUidUin(k, uin);
                                                 out[std::move(k)] = uin;
                                             }
                                         });
                }
                return out;
            },
            false);
    if (fetched) {
        for (auto& [k, v]: *fetched) {
            cachedOut[k] = v;
        }
    }
    co_return cachedOut;
}

auto NtEngineServiceBackend::resolveUid(const std::int64_t userUin) -> Async::Future<std::string> {
    if (userUin <= 0) {
        return Async::Future<std::string>::resolved(std::string{});
    }
    if (const auto cached = NtStore::instance().getUid(userUin); !cached.empty()) {
        return Async::Future<std::string>::resolved(cached);
    }
    return NtSessionBridge::instance().runAsync<std::string>([userUin](v8::Isolate*                       iso,
                                                                       v8::Local<v8::Context>             ctx,
                                                                       const Async::Promise<std::string>& p) {
        const auto       uinStr   = std::to_string(userUin);
        const std::array uinItems = {uinStr};

        if (const auto profSvc = NtSessionBridge::instance().getService(iso, ctx, "getProfileService");
            !profSvc.IsEmpty()) {
            v8::Local<v8::Value> pArgs[2] = {
                    v8Str(iso, "CloverCore"),
                    makeV8StringArray(iso, ctx, uinItems),
            };
            if (auto syncMap = callMethod(ctx, profSvc, "getUidByUin", pArgs); syncMap) {
                if (const auto got = lookupV8MapOrObject(iso, ctx, *syncMap, uinStr);
                    !got.IsEmpty() && got->IsString()) {
                    auto uid = toUtf8(iso, got);
                    if (!uid.empty()) {
                        NtStore::instance().recordUidUin(uid, userUin);
                        p.resolve(std::move(uid));
                        return;
                    }
                }
            }
        }

        if (const auto uixSvc = NtSessionBridge::instance().getService(iso, ctx, "getUixConvertService");
            !uixSvc.IsEmpty()) {
            v8::Local<v8::Value> uArgs[1] = {makeV8StringSet(iso, ctx, uinItems)};
            if (auto res = callMethod(ctx, uixSvc, "getUid", uArgs); res) {
                attachV8PromiseContinuation(
                        iso,
                        ctx,
                        *res,
                        [iso, userUin, uinStr, p](const v8::Local<v8::Context> c,
                                                  const v8::Local<v8::Value>   v) mutable {
                            std::string uid;
                            if (v->IsObject()) {
                                const auto got =
                                        lookupV8MapOrObject(iso, c, getProp(c, v.As<v8::Object>(), "uidInfo"), uinStr);
                                uid = toUtf8(iso, got);
                            }
                            if (!uid.empty()) {
                                NtStore::instance().recordUidUin(uid, userUin);
                                p.resolve(std::move(uid));
                                return;
                            }
                            const auto grpSvc = NtSessionBridge::instance().getService(iso, c, "getGroupService");
                            if (grpSvc.IsEmpty()) {
                                p.resolve(std::string{});
                                return;
                            }
                            const std::array     items    = {uinStr};
                            v8::Local<v8::Value> gArgs[1] = {makeV8StringArray(iso, c, items)};
                            const auto           gRes     = callMethod(c, grpSvc, "getUidByUins", gArgs);
                            if (!gRes) {
                                p.resolve(std::string{});
                                return;
                            }
                            attachV8PromiseContinuation(
                                    iso,
                                    c,
                                    *gRes,
                                    [iso, userUin, uinStr, p](const v8::Local<v8::Context> c2,
                                                              const v8::Local<v8::Value>   gv) mutable {
                                        std::string resolved;
                                        if (gv->IsObject()) {
                                            resolved = toUtf8(
                                                    iso,
                                                    lookupV8MapOrObject(
                                                            iso, c2, getProp(c2, gv.As<v8::Object>(), "uids"), uinStr));
                                        }
                                        if (!resolved.empty()) {
                                            NtStore::instance().recordUidUin(resolved, userUin);
                                        }
                                        p.resolve(std::move(resolved));
                                    },
                                    [p](const std::string&) mutable { p.resolve(std::string{}); });
                        },
                        [p](const std::string&) mutable { p.resolve(std::string{}); });
                return;
            }
        }
        p.resolve(std::string{});
    });
}

auto NtEngineServiceBackend::resolveUin(std::string uid) -> Async::Future<std::int64_t> {
    if (uid.empty()) {
        return Async::Future<std::int64_t>::resolved(0);
    }
    if (const auto cached = NtStore::instance().getUin(uid); cached > 0) {
        return Async::Future<std::int64_t>::resolved(cached);
    }
    return NtSessionBridge::instance().runAsync<std::int64_t>([uid = std::move(uid)](
                                                                      v8::Isolate*                        iso,
                                                                      const v8::Local<v8::Context>        ctx,
                                                                      const Async::Promise<std::int64_t>& p) {
        const std::array uidItems = {uid};

        if (const auto profSvc = NtSessionBridge::instance().getService(iso, ctx, "getProfileService");
            !profSvc.IsEmpty()) {
            v8::Local<v8::Value> pArgs[2] = {
                    v8Str(iso, "CloverCore"),
                    makeV8StringArray(iso, ctx, uidItems),
            };
            if (const auto syncMap = callMethod(ctx, profSvc, "getUinByUid", pArgs); syncMap) {
                if (const auto uin = toInt64(ctx, lookupV8MapOrObject(iso, ctx, *syncMap, uid)); uin > 0) {
                    NtStore::instance().recordUidUin(uid, uin);
                    p.resolve(uin);
                    return;
                }
            }
        }

        if (const auto uixSvc = NtSessionBridge::instance().getService(iso, ctx, "getUixConvertService");
            !uixSvc.IsEmpty()) {
            v8::Local<v8::Value> uArgs[1] = {makeV8StringSet(iso, ctx, uidItems)};
            if (const auto res = callMethod(ctx, uixSvc, "getUin", uArgs); res) {
                attachV8PromiseContinuation(
                        iso,
                        ctx,
                        *res,
                        [iso, uid, p](const v8::Local<v8::Context> c, const v8::Local<v8::Value> v) mutable {
                            std::int64_t uin = 0;
                            if (v->IsObject()) {
                                uin = toInt64(
                                        c, lookupV8MapOrObject(iso, c, getProp(c, v.As<v8::Object>(), "uinInfo"), uid));
                            }
                            if (uin > 0) {
                                NtStore::instance().recordUidUin(uid, uin);
                                p.resolve(uin);
                                return;
                            }
                            const auto grpSvc = NtSessionBridge::instance().getService(iso, c, "getGroupService");
                            if (grpSvc.IsEmpty()) {
                                p.resolve(0);
                                return;
                            }
                            const std::array     items    = {uid};
                            v8::Local<v8::Value> gArgs[1] = {makeV8StringArray(iso, c, items)};
                            const auto           gRes     = callMethod(c, grpSvc, "getUinByUids", gArgs);
                            if (!gRes) {
                                p.resolve(0);
                                return;
                            }
                            attachV8PromiseContinuation(
                                    iso,
                                    c,
                                    *gRes,
                                    [iso, uid, p](const v8::Local<v8::Context> c2,
                                                  const v8::Local<v8::Value>   gv) mutable {
                                        std::int64_t resolved = 0;
                                        if (gv->IsObject()) {
                                            resolved = toInt64(
                                                    c2,
                                                    lookupV8MapOrObject(
                                                            iso, c2, getProp(c2, gv.As<v8::Object>(), "uins"), uid));
                                        }
                                        if (resolved > 0) {
                                            NtStore::instance().recordUidUin(uid, resolved);
                                        }
                                        p.resolve(resolved);
                                    },
                                    [p](const std::string&) mutable { p.resolve(0); });
                        },
                        [p](const std::string&) mutable { p.resolve(0); });
                return;
            }
        }
        p.resolve(0);
    });
}

auto NtEngineServiceBackend::getProfileByUid(std::string uid, const bool forceRefresh)
        -> Async::Future<std::optional<Nt::UserProfile>> {
    if (uid.empty()) {
        return Async::Future<std::optional<Nt::UserProfile>>::resolved(std::nullopt);
    }
    return NtSessionBridge::instance().runAsync<std::optional<Nt::UserProfile>>(
            [uid = std::move(uid), forceRefresh](v8::Isolate*                                          iso,
                                                 const v8::Local<v8::Context>                          ctx,
                                                 const Async::Promise<std::optional<Nt::UserProfile>>& p) {
                const auto profSvc = NtSessionBridge::instance().getService(iso, ctx, "getProfileService");
                if (profSvc.IsEmpty()) {
                    p.resolve(std::nullopt);
                    return;
                }
                const std::array uidItems = {uid};
                const auto       uidArr   = makeV8StringArray(iso, ctx, uidItems);

                if (!forceRefresh) {
                    v8::Local<v8::Value> cacheArgs[2] = {v8Str(iso, "CloverCore"), uidArr};
                    if (const auto syncRes = callMethod(ctx, profSvc, "getCoreAndBaseInfo", cacheArgs); syncRes) {
                        if (auto parsed = readUserFromProfileMap(iso, ctx, *syncRes, uid);
                            parsed && (!parsed->nickname.empty() || parsed->uin > 0)) {
                            p.resolve(std::move(parsed));
                            return;
                        }
                    }
                }

                const auto bizArr = v8::Array::New(iso, 1);
                (void) bizArr->Set(ctx, 0, v8::Integer::New(iso, 0));
                v8::Local<v8::Value> fetchArgs[4] = {
                        v8Str(iso, "CloverCore"),
                        uidArr,
                        v8::Integer::New(iso, 1),
                        bizArr,
                };
                auto fetchRes = callMethod(ctx, profSvc, "fetchUserDetailInfo", fetchArgs);
                if (!fetchRes) {
                    v8::Local<v8::Value> simpleArgs[2] = {v8::Boolean::New(iso, true), uidArr};
                    fetchRes                           = callMethod(ctx, profSvc, "getUserSimpleInfo", simpleArgs);
                }
                if (!fetchRes) {
                    p.resolve(std::nullopt);
                    return;
                }
                attachV8PromiseContinuation(
                        iso,
                        ctx,
                        *fetchRes,
                        [iso, uid, p](const v8::Local<v8::Context> c, const v8::Local<v8::Value> v) mutable {
                            if (auto direct = readUserFromProfileMap(iso, c, v, uid);
                                direct && (!direct->nickname.empty() || direct->uin > 0)) {
                                p.resolve(std::move(direct));
                                return;
                            }
                            if (const auto ps = NtSessionBridge::instance().getService(iso, c, "getProfileService");
                                !ps.IsEmpty()) {
                                const std::array     items    = {uid};
                                v8::Local<v8::Value> cArgs[2] = {
                                        v8Str(iso, "CloverCore"),
                                        makeV8StringArray(iso, c, items),
                                };
                                if (const auto after = callMethod(c, ps, "getCoreAndBaseInfo", cArgs); after) {
                                    p.resolve(readUserFromProfileMap(iso, c, *after, uid));
                                    return;
                                }
                            }
                            p.resolve(std::nullopt);
                        },
                        [p](const std::string&) mutable { p.resolve(std::nullopt); });
            });
}

auto NtEngineServiceBackend::getProfileByUin(const std::int64_t userUin, const bool forceRefresh)
        -> Async::Future<std::optional<Nt::UserProfile>> {
    auto uid = co_await resolveUid(userUin);
    if (!uid || uid->empty()) {
        co_return std::nullopt;
    }
    auto prof = co_await getProfileByUid(*uid, forceRefresh);
    if (!prof) {
        co_return unexpected(prof.error());
    }
    if (*prof && (*prof)->uin == 0) {
        (*prof)->uin       = userUin;
        (*prof)->avatarUrl = formatUserAvatarUrl(userUin);
    }
    co_return std::move(*prof);
}

auto NtEngineServiceBackend::setSelfProfile(Nt::ProfilePatch patch) -> Async::Future<void> {
    return callKernelVoid("ProfileService",
                          "modifyDesktopMiniProfile",
                          [patch = std::move(patch)](v8::Isolate*                       iso,
                                                     const v8::Local<v8::Context>       ctx,
                                                     std::vector<v8::Local<v8::Value>>& args) {
                              const auto obj = v8::Object::New(iso);
                              if (patch.nickname)
                                  setPropStr(ctx, obj, "nick", *patch.nickname);
                              if (patch.signature)
                                  setPropStr(ctx, obj, "longNick", *patch.signature);
                              if (patch.sex)
                                  setPropInt(ctx, obj, "sex", *patch.sex);
                              if (patch.birthdayYear || patch.birthdayMonth || patch.birthdayDay) {
                                  const auto bday = v8::Object::New(iso);
                                  setPropInt(ctx, bday, "birthday_year", patch.birthdayYear.value_or(2000));
                                  setPropInt(ctx, bday, "birthday_month", patch.birthdayMonth.value_or(1));
                                  setPropInt(ctx, bday, "birthday_day", patch.birthdayDay.value_or(1));
                                  setProp(ctx, obj, "birthday", bday);
                              }
                              args.emplace_back(obj);
                          });
}

auto NtEngineServiceBackend::setSelfAvatar(const std::string imageFile) -> Async::Future<void> {
    auto resolved = resolveMediaResource(imageFile, "jpg");
    if (!resolved) {
        return Async::Future<void>::rejected(resolved.error());
    }
    const std::string localPath = resolved->localPath.string();
    return callKernelVoid(
            "ProfileService",
            "setHeader",
            [localPath](v8::Isolate* iso, v8::Local<v8::Context>, std::vector<v8::Local<v8::Value>>& args) {
                args.emplace_back(v8Str(iso, localPath));
            });
}

auto NtEngineServiceBackend::setOnlineStatus(Nt::OnlineStatusInfo status) -> Async::Future<void> {
    return callKernelVoid("MsgService",
                          "setStatus",
                          [status = std::move(status)](v8::Isolate*                       iso,
                                                       const v8::Local<v8::Context>       ctx,
                                                       std::vector<v8::Local<v8::Value>>& args) {
                              const auto req = v8::Object::New(iso);
                              setPropInt(ctx, req, "status", status.status);
                              setPropInt(ctx, req, "extStatus", status.extStatus);
                              setPropInt(ctx, req, "batteryStatus", status.batteryStatus);
                              if (!status.customText.empty()) {
                                  const auto cust = v8::Object::New(iso);
                                  setPropInt(ctx, cust, "faceId", status.customFaceId);
                                  setPropInt(ctx, cust, "faceType", 1);
                                  setPropStr(ctx, cust, "wording", status.customText);
                                  setProp(ctx, req, "customStatus", cust);
                              }
                              args.emplace_back(req);
                          });
}

auto NtEngineServiceBackend::getSelfOnlineStatus() -> Async::Future<Nt::UserStatusDetail> {
    const auto self = NtStore::instance().getSelfAccount();
    return callKernel<Nt::UserStatusDetail>(
            "ProfileService",
            "getSelfStatus",
            [](v8::Isolate*, v8::Local<v8::Context>, std::vector<v8::Local<v8::Value>>&) {},
            [self](v8::Isolate* iso, const v8::Local<v8::Context> c, const v8::Local<v8::Value> v) {
                Nt::UserStatusDetail st{};
                if (v->IsObject()) {
                    st = parseUserStatusObj(iso, c, v.As<v8::Object>());
                }
                if (st.uin <= 0)
                    st.uin = self.uin;
                if (st.uid.empty())
                    st.uid = self.uid;
                return st;
            },
            false);
}

auto NtEngineServiceBackend::getUserOnlineStatus(const std::int64_t userUin, const bool forceRefresh)
        -> Async::Future<Nt::UserStatusDetail> {
    auto uid = co_await resolveUid(userUin);
    if (!uid || uid->empty()) {
        co_return Nt::UserStatusDetail{.uin = userUin};
    }
    co_return co_await NtSessionBridge::instance().runAsync<Nt::UserStatusDetail>(
            [userUin, uid = *uid, forceRefresh](
                    v8::Isolate* iso, v8::Local<v8::Context> ctx, const Async::Promise<Nt::UserStatusDetail>& p) {
                const auto profSvc = resolveKernelService(iso, ctx, "ProfileService");
                if (profSvc.IsEmpty()) {
                    p.resolve(Nt::UserStatusDetail{.uid = uid, .uin = userUin});
                    return;
                }
                if (!forceRefresh) {
                    const std::array     uids     = {uid};
                    v8::Local<v8::Value> sArgs[2] = {v8Str(iso, "CloverCore"), makeV8StringArray(iso, ctx, uids)};
                    if (auto syncMap = callMethod(ctx, profSvc, "getStatusInfo", sArgs); syncMap) {
                        if (const auto got = lookupV8MapOrObject(iso, ctx, *syncMap, uid);
                            !got.IsEmpty() && got->IsObject()) {
                            auto parsed = parseUserStatusObj(iso, ctx, got.As<v8::Object>());
                            if (parsed.uin <= 0)
                                parsed.uin = userUin;
                            p.resolve(std::move(parsed));
                            return;
                        }
                    }
                }
                v8::Local<v8::Value> args[2] = {v8Str(iso, uid), v8::Boolean::New(iso, forceRefresh)};
                auto                 res     = callMethod(ctx, profSvc, "getStatus", args);
                if (!res) {
                    p.resolve(Nt::UserStatusDetail{.uid = uid, .uin = userUin});
                    return;
                }
                attachV8PromiseContinuation(
                        iso,
                        ctx,
                        *res,
                        [iso, uid, userUin, p](const v8::Local<v8::Context> c, const v8::Local<v8::Value> v) mutable {
                            if (v->IsObject()) {
                                auto parsed = parseUserStatusObj(iso, c, v.As<v8::Object>());
                                if (parsed.uin <= 0)
                                    parsed.uin = userUin;
                                if (parsed.uid.empty())
                                    parsed.uid = uid;
                                p.resolve(std::move(parsed));
                                return;
                            }
                            p.resolve(Nt::UserStatusDetail{.uid = uid, .uin = userUin});
                        },
                        [uid, userUin, p](const std::string&) mutable {
                            p.resolve(Nt::UserStatusDetail{.uid = uid, .uin = userUin});
                        });
            });
}

auto NtEngineServiceBackend::getOnlineFriendStatuses() -> Async::Future<std::vector<Nt::UserStatusDetail>> {
    return callKernel<std::vector<Nt::UserStatusDetail>>(
            "OnlineStatusService",
            "getOnlineFrdStatusInfos",
            [](v8::Isolate*, v8::Local<v8::Context>, std::vector<v8::Local<v8::Value>>&) {},
            [](v8::Isolate* iso, const v8::Local<v8::Context> c, const v8::Local<v8::Value> v) {
                std::vector<Nt::UserStatusDetail> out;
                if (v->IsObject()) {
                    const auto list = getProp(c, v.As<v8::Object>(), "statusInfos");
                    forEachV8MapOrObject(iso, c, list, [&](const std::string& k, const v8::Local<v8::Value> val) {
                        if (val->IsObject()) {
                            auto item = parseUserStatusObj(iso, c, val.As<v8::Object>());
                            if (item.uid.empty())
                                item.uid = k;
                            if (item.uin <= 0 && !item.uid.empty()) {
                                item.uin = resolveUinFromKernelSync(iso, c, item.uid);
                            }
                            out.push_back(std::move(item));
                        }
                    });
                    if (list->IsArray()) {
                        const auto arr = list.As<v8::Array>();
                        for (std::uint32_t i = 0; i < arr->Length(); ++i) {
                            v8::Local<v8::Value> elem;
                            if (arr->Get(c, i).ToLocal(&elem) && elem->IsObject()) {
                                out.push_back(parseUserStatusObj(iso, c, elem.As<v8::Object>()));
                            }
                        }
                    }
                }
                return out;
            },
            false);
}

auto NtEngineServiceBackend::setLikeStatus(const std::int64_t userUin, const std::int32_t businessType, const bool like)
        -> Async::Future<void> {
    return callKernelVoid("OnlineStatusService",
                          "setLikeStatus",
                          [userUin, businessType, like](v8::Isolate*                       iso,
                                                        const v8::Local<v8::Context>       ctx,
                                                        std::vector<v8::Local<v8::Value>>& args) {
                              const auto req = v8::Object::New(iso);
                              setPropStr(ctx, req, "uin", std::to_string(userUin));
                              setPropInt(ctx, req, "businessType", businessType);
                              setPropBool(ctx, req, "isLike", like);
                              args.emplace_back(req);
                          });
}

auto NtEngineServiceBackend::getUserAvatarPath(const std::int64_t userUin,
                                               const std::int32_t size,
                                               const bool         forceDownload) -> Async::Future<std::string> {
    const auto uid = co_await resolveUid(userUin);
    co_return co_await NtSessionBridge::instance().runAsync<std::string>(
            [userUin, uid = uid.value_or(""), size, forceDownload](
                    v8::Isolate* iso, const v8::Local<v8::Context> ctx, const Async::Promise<std::string>& p) {
                const auto avSvc = resolveKernelService(iso, ctx, "AvatarService");
                if (avSvc.IsEmpty()) {
                    p.resolve(std::string{});
                    return;
                }
                const int szEnum = size >= 640 ? 640 : size >= 140 ? 140 : size >= 100 ? 100 : 40;
                if (forceDownload) {
                    if (!uid.empty()) {
                        v8::Local<v8::Value> fArgs[2] = {v8Str(iso, uid), v8::Integer::New(iso, szEnum)};
                        (void) callMethod(ctx, avSvc, "forceDownloadAvatar", fArgs);
                    } else {
                        v8::Local<v8::Value> fArgs[2] = {v8Str(iso, std::to_string(userUin)),
                                                         v8::Integer::New(iso, szEnum)};
                        (void) callMethod(ctx, avSvc, "forceDownloadAvatarByUin", fArgs);
                    }
                }
                if (!uid.empty()) {
                    v8::Local<v8::Value> gArgs[2] = {v8Str(iso, uid), v8::Integer::New(iso, szEnum)};
                    if (const auto r = callMethod(ctx, avSvc, "getAvatarPath", gArgs); r && (*r)->IsString()) {
                        p.resolve(toUtf8(iso, *r));
                        return;
                    }
                }
                v8::Local<v8::Value> uArgs[2] = {v8Str(iso, std::to_string(userUin)), v8::Integer::New(iso, szEnum)};
                if (const auto r = callMethod(ctx, avSvc, "getAvatarPathByUin", uArgs); r && (*r)->IsString()) {
                    p.resolve(toUtf8(iso, *r));
                    return;
                }
                p.resolve(std::string{});
            });
}

auto NtEngineServiceBackend::getGroupAvatarPath(const std::int64_t groupId,
                                                const std::int32_t size,
                                                const bool         forceDownload) -> Async::Future<std::string> {
    return NtSessionBridge::instance().runAsync<std::string>(
            [groupId, size, forceDownload](
                    v8::Isolate* iso, const v8::Local<v8::Context> ctx, const Async::Promise<std::string>& p) {
                const auto avSvc = resolveKernelService(iso, ctx, "AvatarService");
                if (avSvc.IsEmpty()) {
                    p.resolve(std::string{});
                    return;
                }
                const auto grpCode = std::to_string(groupId);
                const int  szEnum  = size >= 640 ? 640 : size >= 140 ? 140 : 100;
                if (forceDownload) {
                    v8::Local<v8::Value> fArgs[2] = {v8Str(iso, grpCode), v8::Integer::New(iso, szEnum)};
                    (void) callMethod(ctx, avSvc, "forceDownloadGroupAvatar", fArgs);
                }
                v8::Local<v8::Value> gArgs[2] = {v8Str(iso, grpCode), v8::Integer::New(iso, szEnum)};
                if (const auto r = callMethod(ctx, avSvc, "getGroupAvatarPath", gArgs); r && (*r)->IsString()) {
                    p.resolve(toUtf8(iso, *r));
                    return;
                }
                p.resolve(std::string{});
            });
}

} // namespace CloverNT::Core::NtEngine
