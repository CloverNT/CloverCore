#include <CloverNT/API/HostEnv.hpp>
#include <CloverNT/Nt/Services/AuthService.hpp>
#include <CloverNT/Nt/Services/NtClient.hpp>
#include <CloverNT/Core/Nt/NtSubsystem.hpp>
#include <CloverNT/Core/Nt/Protocol/MediaInspector.hpp>
#include <CloverNT/Core/Nt/Session/NtEventRouter.hpp>
#include <CloverNT/Core/Nt/Session/NtKernelDispatcher.hpp>
#include <CloverNT/Core/Nt/Session/NtSessionBridge.hpp>
#include <CloverNT/Core/Nt/Store/NtStore.hpp>
#include <CloverNT/Core/Utils/HttpClient.hpp>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <format>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace CloverNT::Nt {

using namespace Core::Nt;

namespace {

    [[nodiscard]] auto NormalizePasswordMd5(const std::string_view pwd) -> std::string {
        if (pwd.size() == 32 &&
            std::ranges::all_of(pwd, [](const unsigned char ch) { return std::isxdigit(ch) != 0; })) {
            std::string lower;
            lower.reserve(32);
            for (const unsigned char ch: pwd) {
                lower.push_back(static_cast<char>(std::tolower(ch)));
            }
            return lower;
        }
        return Md5StringHex(pwd);
    }

    [[nodiscard]] auto AsciiEqualsIgnoreCase(const std::string_view a, const std::string_view b) noexcept -> bool {
        if (a.size() != b.size()) {
            return false;
        }
        for (std::size_t i = 0; i < a.size(); ++i) {
            if (std::tolower(static_cast<unsigned char>(a[i])) != std::tolower(static_cast<unsigned char>(b[i]))) {
                return false;
            }
        }
        return true;
    }

    [[nodiscard]] auto ExtractSkeyFromSetCookieHeaders(
            const std::vector<std::pair<std::string, std::string>>& headers) -> std::string {
        for (const auto& [name, value]: headers) {
            if (!AsciiEqualsIgnoreCase(name, "set-cookie")) {
                continue;
            }
            std::size_t pos = 0;
            while (pos < value.size()) {
                while (pos < value.size() &&
                       (value[pos] == ' ' || value[pos] == '\t' || value[pos] == ';' || value[pos] == ',')) {
                    ++pos;
                }
                const auto sep  = value.find_first_of(";,", pos);
                const auto part = sep == std::string::npos ? std::string_view{value}.substr(pos)
                                                           : std::string_view{value}.substr(pos, sep - pos);
                if (part.starts_with("skey=")) {
                    auto val = part.substr(5);
                    while (!val.empty() && (val.back() == ' ' || val.back() == '\t' || val.back() == '\r')) {
                        val.remove_suffix(1);
                    }
                    if (!val.empty()) {
                        return std::string{val};
                    }
                }
                if (sep == std::string::npos) {
                    break;
                }
                pos = sep + 1;
            }
        }
        return {};
    }

} // namespace

auto AuthService::getSelfInfo() const -> Async::Future<AccountInfo> {
    auto cached = NtStore::instance().getSelfAccount();
    if (cached.uin > 0 && !cached.nickname.empty()) {
        co_return cached;
    }
    if (!cached.uid.empty()) {
        if (auto prof = co_await Client().user().getProfileByUid(cached.uid, true); prof && *prof) {
            const auto uin  = cached.uin > 0 ? cached.uin : (*prof)->uin;
            const auto nick = !(*prof)->nickname.empty() ? (*prof)->nickname : cached.nickname;
            if (uin > 0) {
                NtStore::instance().setSelfAccount(uin, cached.uid, nick, isOnline());
                co_return NtStore::instance().getSelfAccount();
            }
        }
    }
    if (cached.uin <= 0) {
        co_return Unexpected(
                MakeError(ErrorCategory::Plugin, CommonErrorCode::InvalidState, "QQNT account is not logged in"));
    }
    if (cached.avatarUrl.empty()) {
        cached.avatarUrl = FormatUserAvatarUrl(cached.uin);
    }
    co_return cached;
}

auto AuthService::getLoginState() const -> Async::Future<LoginStateInfo> {
    const auto self   = NtStore::instance().getSelfAccount();
    const bool online = isOnline();
    return Async::Future<LoginStateInfo>::resolved(LoginStateInfo{
            .loggedIn = self.uin > 0,
            .online   = online,
            .status   = online ? NtStore::instance().selfStatus() : 0,
            .uin      = self.uin,
            .uid      = self.uid,
            .nickname = self.nickname,
            .phase    = Host::GetPhase(),
    });
}

bool AuthService::isOnline() const noexcept {
    return NtStore::instance().isOnline();
}

auto AuthService::fetchQrCode() const -> Async::Future<QrCodeInfo> {
    return NtSessionBridge::instance().runAsync<QrCodeInfo>([](v8::Isolate*                        iso,
                                                               const v8::Local<v8::Context>        ctx,
                                                               const Async::Promise<QrCodeInfo>& p) {
        const auto loginSvc = NtSessionBridge::instance().loginService(iso);
        if (loginSvc.IsEmpty()) {
            p.reject(MakeError(ErrorCategory::Plugin, CommonErrorCode::InvalidState, "LoginService unavailable"));
            return;
        }
        const auto waitFut = NtEventRouter::instance().awaitQrCode(iso, ctx, 10000);
        auto       res     = CallMethod(ctx, loginSvc, "getQRCodePicture");
        if (!res) {
            NtEventRouter::instance().cancelQrCode(res.error());
            p.reject(res.error());
            return;
        }
        if ((*res)->IsBoolean() && !(*res)->BooleanValue(iso)) {
            const auto err = MakeError(ErrorCategory::General,
                                       CommonErrorCode::OperationFailed,
                                       "LoginService.getQRCodePicture returned false");
            NtEventRouter::instance().cancelQrCode(err);
            p.reject(err);
            return;
        }
        waitFut.then([p](Expected<QrCodeInfo> qrRes) mutable {
            if (qrRes) {
                p.resolve(std::move(*qrRes));
            } else {
                p.reject(qrRes.error());
            }
        });
    });
}

auto AuthService::startQrPolling() const -> Async::Future<> {
    return NtSessionBridge::instance().runAsync<void>([](v8::Isolate*                 iso,
                                                         const v8::Local<v8::Context> ctx,
                                                         const Async::Promise<>&      p) {
        const auto loginSvc = NtSessionBridge::instance().loginService(iso);
        if (loginSvc.IsEmpty()) {
            p.reject(MakeError(ErrorCategory::Plugin, CommonErrorCode::InvalidState, "LoginService unavailable"));
            return;
        }
        const auto res = CallMethod(ctx, loginSvc, "startPolling");
        if (!res) {
            p.reject(res.error());
            return;
        }
        if ((*res)->IsBoolean() && !(*res)->BooleanValue(iso)) {
            p.reject(MakeError(ErrorCategory::General,
                               CommonErrorCode::OperationFailed,
                               "LoginService.startPolling returned false"));
            return;
        }
        p.resolve();
    });
}

auto AuthService::abortQrPolling() const -> Async::Future<> {
    return NtSessionBridge::instance().runAsync<void>([](v8::Isolate*                 iso,
                                                         const v8::Local<v8::Context> ctx,
                                                         const Async::Promise<>&      p) {
        const auto loginSvc = NtSessionBridge::instance().loginService(iso);
        if (loginSvc.IsEmpty()) {
            p.reject(MakeError(ErrorCategory::Plugin, CommonErrorCode::InvalidState, "LoginService unavailable"));
            return;
        }
        const auto res = CallMethod(ctx, loginSvc, "abortPolling");
        if (!res) {
            p.reject(res.error());
            return;
        }
        if ((*res)->IsBoolean() && !(*res)->BooleanValue(iso)) {
            p.reject(MakeError(ErrorCategory::General,
                               CommonErrorCode::OperationFailed,
                               "LoginService.abortPolling returned false"));
            return;
        }
        p.resolve();
    });
}

auto AuthService::cancelQrLogin() const -> Async::Future<> {
    return NtSessionBridge::instance().runAsync<void>([](v8::Isolate*                 iso,
                                                         const v8::Local<v8::Context> ctx,
                                                         const Async::Promise<>&      p) {
        const auto loginSvc = NtSessionBridge::instance().loginService(iso);
        if (loginSvc.IsEmpty()) {
            p.reject(MakeError(ErrorCategory::Plugin, CommonErrorCode::InvalidState, "LoginService unavailable"));
            return;
        }
        if (const auto res = CallMethod(ctx, loginSvc, "cancel"); !res) {
            p.reject(res.error());
            return;
        }
        NtEventRouter::instance().cancelQrCode(
                MakeError(ErrorCategory::General, CommonErrorCode::Cancelled, "QR login cancelled"));
        p.resolve();
    });
}

auto AuthService::loginWithPassword(const std::int64_t uin, std::string passwordMd5Hex) const -> Async::Future<> {
    if (uin <= 0 || passwordMd5Hex.empty()) {
        return Async::Future<>::rejected(
                MakeError(ErrorCategory::Plugin, CommonErrorCode::InvalidArgument, "uin and password are required"));
    }
    return CallKernelVoid("LoginService",
                          "passwordLogin",
                          [uin, pwd = std::move(passwordMd5Hex)](v8::Isolate*                       iso,
                                                                 const v8::Local<v8::Context>       ctx,
                                                                 std::vector<v8::Local<v8::Value>>& args) {
                              const auto emptyBytes = MakeV8Uint8Array(iso, {});
                              const auto req        = v8::Object::New(iso);
                              SetPropertyStr(ctx, req, "uin", std::to_string(uin));
                              SetPropertyStr(ctx, req, "passwordMd5", NormalizePasswordMd5(pwd));
                              SetPropertyInt(ctx, req, "step", 0);
                              SetProperty(ctx, req, "newDeviceLoginSig", emptyBytes);
                              SetProperty(ctx, req, "unusualDeviceCheckSig", emptyBytes);
                              SetProperty(ctx, req, "proofWaterSig", emptyBytes);
                              SetProperty(ctx, req, "proofWaterRand", emptyBytes);
                              SetProperty(ctx, req, "proofWaterSid", emptyBytes);
                              SetPropertyStr(ctx, req, "registerSucceedSig", "");
                              args.emplace_back(req);
                          });
}

auto AuthService::quickLogin(const std::int64_t uin) const -> Async::Future<> {
    if (uin <= 0) {
        return Async::Future<>::rejected(
                MakeError(ErrorCategory::Plugin, CommonErrorCode::InvalidArgument, "Invalid uin for quickLogin"));
    }
    return CallKernelVoid("LoginService",
                          "quickLoginWithUin",
                          [uin](v8::Isolate* iso, v8::Local<v8::Context>, std::vector<v8::Local<v8::Value>>& args) {
                              args.emplace_back(V8Str(iso, std::to_string(uin)));
                          });
}

auto AuthService::getQuickLoginList() const -> Async::Future<std::vector<QuickLoginAccount>> {
    return CallKernel<std::vector<QuickLoginAccount>>(
            "LoginService",
            "getLoginList",
            [](v8::Isolate*, v8::Local<v8::Context>, std::vector<v8::Local<v8::Value>>&) {},
            [](v8::Isolate* iso, const v8::Local<v8::Context> c, const v8::Local<v8::Value> v) {
                std::vector<QuickLoginAccount> out;
                if (v->IsObject()) {
                    if (const auto arrVal = GetProperty(c, v.As<v8::Object>(), "LocalLoginInfoList"); arrVal->IsArray()) {
                        const auto arr = arrVal.As<v8::Array>();
                        for (std::uint32_t i = 0; i < arr->Length(); ++i) {
                            v8::Local<v8::Value> elem;
                            if (!arr->Get(c, i).ToLocal(&elem) || !elem->IsObject()) {
                                continue;
                            }
                            const auto o = elem.As<v8::Object>();
                            if (!ToBool(iso, GetProperty(c, o, "isQuickLogin"), false)) {
                                continue;
                            }
                            auto avatar = ToUtf8(iso, GetProperty(c, o, "facePath"));
                            if (avatar.empty()) {
                                avatar = ToUtf8(iso, GetProperty(c, o, "faceUrl"));
                            }
                            out.push_back(QuickLoginAccount{
                                    .uin        = ToInt64(c, GetProperty(c, o, "uin")),
                                    .uid        = ToUtf8(iso, GetProperty(c, o, "uid")),
                                    .nickname   = ToUtf8(iso, GetProperty(c, o, "nickName")),
                                    .avatarPath = std::move(avatar),
                                    .autoLogin  = ToBool(iso, GetProperty(c, o, "isAutoLogin"), false),
                            });
                        }
                    }
                }
                return out;
            });
}

auto AuthService::deleteLoginAccount(const std::int64_t uin) const -> Async::Future<> {
    if (uin <= 0) {
        return Async::Future<>::rejected(MakeError(
                ErrorCategory::Plugin, CommonErrorCode::InvalidArgument, "Invalid uin for deleteLoginAccount"));
    }
    return CallKernelVoid("LoginService",
                          "deleteLoginInfo",
                          [uin](v8::Isolate* iso, v8::Local<v8::Context>, std::vector<v8::Local<v8::Value>>& args) {
                              args.emplace_back(V8Str(iso, std::to_string(uin)));
                          });
}

auto AuthService::resetLoginInfo() const -> Async::Future<> {
    return NtSessionBridge::instance().runAsync<void>([](v8::Isolate*                 iso,
                                                         const v8::Local<v8::Context> ctx,
                                                         const Async::Promise<>&      p) {
        const auto loginSvc = NtSessionBridge::instance().loginService(iso);
        if (loginSvc.IsEmpty()) {
            p.reject(MakeError(ErrorCategory::Plugin, CommonErrorCode::InvalidState, "LoginService unavailable"));
            return;
        }
        if (const auto self = NtStore::instance().getSelfAccount(); self.uin > 0) {
            v8::Local<v8::Value> args[1] = {V8Str(iso, std::to_string(self.uin))};
            if (const auto res = CallMethod(ctx, loginSvc, "resetLoginInfo", args); !res) {
                p.reject(res.error());
                return;
            }
            p.resolve();
            return;
        }
        const auto listRes = CallMethod(ctx, loginSvc, "getLoginList");
        if (!listRes) {
            p.reject(listRes.error());
            return;
        }
        AttachV8PromiseContinuation(
                iso,
                ctx,
                *listRes,
                [iso, p](const v8::Local<v8::Context> c, const v8::Local<v8::Value> v) mutable {
                    if (auto ok = CheckNtCallResult(iso, c, v, "getLoginList"); !ok) {
                        p.reject(ok.error());
                        return;
                    }
                    const auto ls = NtSessionBridge::instance().loginService(iso);
                    if (ls.IsEmpty()) {
                        p.reject(MakeError(
                                ErrorCategory::Plugin, CommonErrorCode::InvalidState, "LoginService unavailable"));
                        return;
                    }
                    if (v->IsObject()) {
                        if (const auto arrVal = GetProperty(c, v.As<v8::Object>(), "LocalLoginInfoList");
                            arrVal->IsArray()) {
                            const auto arr = arrVal.As<v8::Array>();
                            for (std::uint32_t i = 0; i < arr->Length(); ++i) {
                                v8::Local<v8::Value> elem;
                                if (!arr->Get(c, i).ToLocal(&elem) || !elem->IsObject()) {
                                    continue;
                                }
                                const auto uinStr = ToUtf8(iso, GetProperty(c, elem.As<v8::Object>(), "uin"));
                                if (!uinStr.empty()) {
                                    v8::Local<v8::Value> rArgs[1] = {V8Str(iso, uinStr)};
                                    (void) CallMethod(c, ls, "resetLoginInfo", rArgs);
                                }
                            }
                        }
                    }
                    p.resolve();
                },
                [p](const std::string& err) mutable {
                    p.reject(MakeError(ErrorCategory::General, CommonErrorCode::OperationFailed, err));
                });
    });
}

auto AuthService::submitSmsCode(std::string code) const -> Async::Future<> {
    if (code.empty()) {
        return Async::Future<>::rejected(
                MakeError(ErrorCategory::Plugin, CommonErrorCode::InvalidArgument, "SMS code cannot be empty"));
    }
    auto challengeOpt = NtStore::instance().getSmsLoginChallenge();
    if (!challengeOpt) {
        return Async::Future<>::rejected(MakeError(
                ErrorCategory::Plugin, CommonErrorCode::InvalidState, "No active SMS verification challenge"));
    }
    return NtSessionBridge::instance().runAsync<void>([code = std::move(code),
                                                       ch = std::move(*challengeOpt)](v8::Isolate*                 iso,
                                                                                      const v8::Local<v8::Context> ctx,
                                                                                      const Async::Promise<>&      p) {
        const auto loginSvc = NtSessionBridge::instance().loginService(iso);
        if (loginSvc.IsEmpty()) {
            p.reject(MakeError(ErrorCategory::Plugin, CommonErrorCode::InvalidState, "LoginService unavailable"));
            return;
        }
        const auto userInfo = v8::Object::New(iso);
        SetPropertyStr(ctx, userInfo, "account", ch.account);
        SetPropertyInt(ctx, userInfo, "accountType", ch.accountType);
        SetPropertyStr(ctx, userInfo, "countryCode", ch.countryCode);

        const auto req = v8::Object::New(iso);
        SetProperty(ctx, req, "userInfo", userInfo);
        SetProperty(ctx, req, "loginContext", MakeV8Uint8Array(iso, ch.loginContext));
        SetProperty(ctx, req, "longCookie", MakeV8Uint8Array(iso, ch.longCookie));
        SetPropertyStr(ctx, req, "smsCode", code);

        v8::Local<v8::Value> args[1] = {req};
        const auto           res     = CallMethod(ctx, loginSvc, "checkSms", args);
        if (!res) {
            p.reject(res.error());
            return;
        }
        AttachV8PromiseContinuation(
                iso,
                ctx,
                *res,
                [iso, ch, p](const v8::Local<v8::Context> c, const v8::Local<v8::Value> v) mutable {
                    if (auto ok = CheckNtCallResult(iso, c, v, "checkSms"); !ok) {
                        p.reject(ok.error());
                        return;
                    }
                    if (v->IsObject()) {
                        const auto lri = GetProperty(c, v.As<v8::Object>(), "loginResultInfo");
                        if (const auto ls = NtSessionBridge::instance().loginService(iso);
                            !ls.IsEmpty() && !lri.IsEmpty() && lri->IsObject()) {
                            const auto optReq = v8::Object::New(iso);
                            const auto uInfo  = v8::Object::New(iso);
                            SetPropertyStr(c, uInfo, "account", ch.account);
                            SetPropertyInt(c, uInfo, "accountType", ch.accountType);
                            SetPropertyStr(c, uInfo, "countryCode", ch.countryCode);
                            SetProperty(c, optReq, "userInfo", uInfo);
                            SetProperty(c, optReq, "loginResult", lri);
                            v8::Local<v8::Value> oArgs[1] = {optReq};
                            if (const auto oRes = CallMethod(c, ls, "optimusLogin", oArgs); oRes) {
                                AttachV8PromiseContinuation(
                                        iso,
                                        c,
                                        *oRes,
                                        [iso, p](const v8::Local<v8::Context> c2,
                                                 const v8::Local<v8::Value>   ov) mutable {
                                            if (auto ok2 = CheckNtCallResult(iso, c2, ov, "optimusLogin"); !ok2) {
                                                p.reject(ok2.error());
                                            } else {
                                                p.resolve();
                                            }
                                        },
                                        [p](const std::string& err) mutable {
                                            p.reject(MakeError(
                                                    ErrorCategory::General, CommonErrorCode::OperationFailed, err));
                                        });
                                return;
                            }
                        }
                    }
                    p.resolve();
                },
                [p](const std::string& err) mutable {
                    p.reject(MakeError(ErrorCategory::General, CommonErrorCode::OperationFailed, err));
                });
    });
}

auto AuthService::getMachineGuid() const -> Async::Future<std::string> {
    return NtSessionBridge::instance().runAsync<std::string>(
            [](v8::Isolate* iso, const v8::Local<v8::Context> ctx, const Async::Promise<std::string>& p) {
                if (const auto ls = NtSessionBridge::instance().loginService(iso); !ls.IsEmpty()) {
                    if (const auto r = CallMethod(ctx, ls, "getMachineGuid"); r && (*r)->IsString()) {
                        if (auto guid = ToUtf8(iso, *r); !guid.empty()) {
                            p.resolve(std::move(guid));
                            return;
                        }
                    }
                }
                if (const auto misc = ResolveKernelService(iso, ctx, "NodeMiscService"); !misc.IsEmpty()) {
                    if (const auto r = CallMethod(ctx, misc, "getMachineGUID"); r) {
                        AttachV8PromiseContinuation(
                                iso,
                                ctx,
                                *r,
                                [iso, p](const v8::Local<v8::Context> c, const v8::Local<v8::Value> v) mutable {
                                    if (v->IsObject()) {
                                        if (auto guid = ToUtf8(iso, GetProperty(c, v.As<v8::Object>(), "guid"));
                                            !guid.empty()) {
                                            p.resolve(std::move(guid));
                                            return;
                                        }
                                    }
                                    p.reject(MakeError(ErrorCategory::General,
                                                       CommonErrorCode::OperationFailed,
                                                       "NodeMiscService.getMachineGUID returned empty guid"));
                                },
                                [p](const std::string& err) mutable {
                                    p.reject(MakeError(ErrorCategory::General, CommonErrorCode::OperationFailed, err));
                                });
                        return;
                    }
                }
                p.reject(MakeError(ErrorCategory::Plugin,
                                   CommonErrorCode::InvalidState,
                                   "Neither LoginService nor NodeMiscService is available"));
            });
}

auto AuthService::setAutoLogin(const bool enable) const -> Async::Future<> {
    return NtSessionBridge::instance().runAsync<void>(
            [enable](v8::Isolate* iso, const v8::Local<v8::Context> ctx, const Async::Promise<>& p) {
                const auto ls     = NtSessionBridge::instance().loginService(iso);
                const auto setSvc = ResolveKernelService(iso, ctx, "SettingService");
                if (ls.IsEmpty() && setSvc.IsEmpty()) {
                    p.reject(MakeError(ErrorCategory::Plugin,
                                       CommonErrorCode::InvalidState,
                                       "Neither SettingService nor LoginService is available"));
                    return;
                }
                if (!ls.IsEmpty()) {
                    v8::Local<v8::Value> args[1] = {v8::Boolean::New(iso, enable)};
                    if (const auto r = CallMethod(ctx, ls, "setAutoLogin", args); !r && setSvc.IsEmpty()) {
                        p.reject(r.error());
                        return;
                    }
                }
                if (!setSvc.IsEmpty()) {
                    v8::Local<v8::Value> args[1] = {v8::Boolean::New(iso, enable)};
                    const auto           r       = CallMethod(ctx, setSvc, "setAutoLoginSwitch", args);
                    if (!r) {
                        p.reject(r.error());
                        return;
                    }
                    AttachV8PromiseContinuation(
                            iso,
                            ctx,
                            *r,
                            [iso, p](const v8::Local<v8::Context> c, const v8::Local<v8::Value> v) mutable {
                                if (auto ok = CheckNtCallResult(iso, c, v, "setAutoLoginSwitch"); !ok) {
                                    p.reject(ok.error());
                                } else {
                                    p.resolve();
                                }
                            },
                            [p](const std::string& err) mutable {
                                p.reject(MakeError(ErrorCategory::General, CommonErrorCode::OperationFailed, err));
                            });
                    return;
                }
                p.resolve();
            });
}

auto AuthService::logout() const -> Async::Future<> {
    return NtSessionBridge::instance().runAsync<void>(
            [](v8::Isolate* iso, const v8::Local<v8::Context> ctx, const Async::Promise<>& p) {
                const auto sess = NtSessionBridge::instance().session(iso);
                if (sess.IsEmpty()) {
                    p.reject(MakeError(ErrorCategory::Plugin, CommonErrorCode::InvalidState, "NT session unavailable"));
                    return;
                }
                const auto res = CallMethod(ctx, sess, "logoutForAppExit");
                if (!res) {
                    p.reject(res.error());
                    return;
                }
                auto       settled = std::make_shared<std::atomic<bool>>(false);
                const auto timerId = NtSubsystem::Correlator().timer().schedule(1000, [settled, p]() mutable {
                    if (!settled->exchange(true, std::memory_order_acq_rel)) {
                        NtStore::instance().clearCachedSkey();
                        NtStore::instance().setOnline(false);
                        NtStore::instance().setSelfStatus(0);
                        p.resolve();
                    }
                });
                AttachV8PromiseContinuation(
                        iso,
                        ctx,
                        *res,
                        [iso, settled, timerId, p](const v8::Local<v8::Context> c,
                                                   const v8::Local<v8::Value>   v) mutable {
                            NtSubsystem::Correlator().timer().cancel(timerId);
                            if (settled->exchange(true, std::memory_order_acq_rel)) {
                                return;
                            }
                            if (auto ok = CheckNtCallResult(iso, c, v, "logoutForAppExit"); !ok) {
                                p.reject(ok.error());
                                return;
                            }
                            NtStore::instance().clearCachedSkey();
                            NtStore::instance().setOnline(false);
                            NtStore::instance().setSelfStatus(0);
                            p.resolve();
                        },
                        [settled, timerId, p](const std::string& err) mutable {
                            NtSubsystem::Correlator().timer().cancel(timerId);
                            if (!settled->exchange(true, std::memory_order_acq_rel)) {
                                p.reject(MakeError(ErrorCategory::General, CommonErrorCode::OperationFailed, err));
                            }
                        });
            });
}

auto AuthService::getClientKey() const -> Async::Future<ClientKeyInfo> {
    return Client().ticket().forceFetchClientKey();
}

auto AuthService::getWebCredentials(std::string domain) const -> Async::Future<WebCredentials> {
    return Client().ticket().getWebCredentials(std::move(domain));
}

auto AuthService::getCookies(std::string domain) const -> Async::Future<std::string> {
    return Client().ticket().getCookies(std::move(domain));
}

auto AuthService::getCsrfToken(std::string domain) const -> Async::Future<std::int64_t> {
    return Client().ticket().getCsrfToken(std::move(domain));
}

auto AuthService::getSkey() const -> Async::Future<std::string> {
    auto selfRes = co_await getSelfInfo();
    if (!selfRes) {
        co_return Unexpected(selfRes.error());
    }
    if (auto cached = NtStore::instance().getCachedSkey(selfRes->uin); !cached.empty()) {
        co_return cached;
    }
    auto ckRes = co_await Client().ticket().forceFetchClientKey();
    if (!ckRes) {
        co_return Unexpected(ckRes.error());
    }
    if (ckRes->clientKey.empty()) {
        co_return Unexpected(MakeError(
                ErrorCategory::General, CommonErrorCode::OperationFailed, "TicketService returned empty clientKey"));
    }

    const auto uin     = selfRes->uin;
    const auto jumpUrl = std::format("https://ssl.ptlogin2.qq.com/jump?ptlang=1033&clientuin={}&clientkey={}"
                                     "&u1=https%3A%2F%2Fh5.qzone.qq.com%2Fqqnt%2Fqzoneinpcqq%2Ffriend%3Frefresh%3D0%"
                                     "26clientuin%3D0%26darkMode%3D0"
                                     "&keyindex=19",
                                     uin,
                                     ckRes->clientKey);

    auto fetched = co_await NtSubsystem::IoPool().submit([jumpUrl]() -> Expected<std::string> {
        Core::Utils::HttpRequestOptions opts{};
        opts.followRedirects  = false;
        opts.maxResponseBytes = 256ULL * 1024ULL;
        auto res              = Core::Utils::HttpRequest(jumpUrl, opts);
        if (!res) {
            return Unexpected(res.error());
        }
        auto skey = ExtractSkeyFromSetCookieHeaders(res->responseHeaders);
        if (skey.empty()) {
            return Unexpected(MakeError(ErrorCategory::General,
                                        CommonErrorCode::OperationFailed,
                                        "ptlogin2 jump did not issue an skey cookie"));
        }
        return skey;
    });
    if (!fetched) {
        co_return Unexpected(fetched.error());
    }
    NtStore::instance().setCachedSkey(uin, *fetched);
    co_return std::move(*fetched);
}

auto AuthService::getPskey(std::string domain) const -> Async::Future<std::string> {
    return Client().ticket().getPskey(std::move(domain));
}

} // namespace CloverNT::Nt
