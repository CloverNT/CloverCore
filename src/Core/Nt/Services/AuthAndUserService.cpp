#include <CloverNT/API/HostEnv.hpp>
#include <CloverNT/Core/Nt/Protocol/KernelPacketFallback.hpp>
#include <CloverNT/Core/Nt/Protocol/MediaInspector.hpp>
#include <CloverNT/Core/Nt/Services/NtEngineServiceBackend.hpp>
#include <CloverNT/Core/Nt/Session/NtEventRouter.hpp>
#include <CloverNT/Core/Nt/Session/NtKernelDispatcher.hpp>
#include <CloverNT/Core/Nt/Store/NtStore.hpp>
#include <CloverNT/Core/Nt/Store/ResourceResolver.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <charconv>
#include <chrono>
#include <filesystem>
#include <format>
#include <memory>
#include <mutex>
#include <stdexcept>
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
            return {};
        }
        const auto s = std::to_string(uin);
        if (s.size() < 10) {
            return "o" + std::string(10 - s.size(), '0') + s;
        }
        return "o" + s;
    }

    struct CachedSkeyEntry {
        std::mutex                            mutex;
        std::int64_t                          uin{0};
        std::string                           skey;
        std::chrono::steady_clock::time_point expiresAt{};
    };

    auto skeyCache() -> CachedSkeyEntry& {
        static CachedSkeyEntry sCache;
        return sCache;
    }

    [[nodiscard]] auto getCachedSkeyForUin(const std::int64_t uin) -> std::string {
        if (uin <= 0) {
            return {};
        }
        auto&           c = skeyCache();
        std::lock_guard lock(c.mutex);
        if (c.uin == uin && !c.skey.empty() && std::chrono::steady_clock::now() < c.expiresAt) {
            return c.skey;
        }
        return {};
    }

    void storeCachedSkeyForUin(const std::int64_t uin, std::string skey) {
        if (uin <= 0 || skey.empty()) {
            return;
        }
        auto&           c = skeyCache();
        std::lock_guard lock(c.mutex);
        c.uin       = uin;
        c.skey      = std::move(skey);
        c.expiresAt = std::chrono::steady_clock::now() + std::chrono::minutes(10);
    }

    void clearCachedSkey() noexcept {
        auto&           c = skeyCache();
        std::lock_guard lock(c.mutex);
        c.uin = 0;
        c.skey.clear();
        c.expiresAt = {};
    }

    [[nodiscard]] auto computeQqLevel(const v8::Local<v8::Context> ctx, const v8::Local<v8::Object> qqLevelObj)
            -> std::int32_t {
        const auto star    = toInt32(ctx, getProp(ctx, qqLevelObj, "starNum"));
        const auto moon    = toInt32(ctx, getProp(ctx, qqLevelObj, "moonNum"));
        const auto sun     = toInt32(ctx, getProp(ctx, qqLevelObj, "sunNum"));
        const auto crown   = toInt32(ctx, getProp(ctx, qqLevelObj, "crownNum"));
        const auto penguin = toInt32(ctx, getProp(ctx, qqLevelObj, "penguinNum"));
        return star + moon * 4 + sun * 16 + crown * 64 + penguin * 256;
    }

    [[nodiscard]] bool
    queryIsBuddySync(v8::Isolate* isolate, const v8::Local<v8::Context> ctx, const std::string& uid) {
        if (uid.empty()) {
            return false;
        }
        const auto buddySvc = NtSessionBridge::instance().getService(isolate, ctx, "getBuddyService");
        if (buddySvc.IsEmpty()) {
            return false;
        }
        v8::Local<v8::Value> args[1] = {v8Str(isolate, uid)};
        if (const auto res = callMethod(ctx, buddySvc, "isBuddy", args); res && (*res)->IsBoolean()) {
            return (*res)->BooleanValue(isolate);
        }
        return false;
    }

    [[nodiscard]] auto parseUserSimpleInfo(v8::Isolate*                 isolate,
                                           const v8::Local<v8::Context> ctx,
                                           const v8::Local<v8::Object>  simpleObj) -> Nt::UserProfile {
        Nt::UserProfile prof{};
        prof.uid = toUtf8(isolate, getProp(ctx, simpleObj, "uid"));
        prof.uin = toInt64(ctx, getProp(ctx, simpleObj, "uin"));

        if (const auto coreVal = getProp(ctx, simpleObj, "coreInfo"); !coreVal.IsEmpty() && coreVal->IsObject()) {
            const auto core = coreVal.As<v8::Object>();
            if (prof.uid.empty()) {
                prof.uid = toUtf8(isolate, getProp(ctx, core, "uid"));
            }
            if (prof.uin <= 0) {
                prof.uin = toInt64(ctx, getProp(ctx, core, "uin"));
            }
            prof.nickname = toUtf8(isolate, getProp(ctx, core, "nick"));
            prof.remark   = toUtf8(isolate, getProp(ctx, core, "remark"));
        }

        if (const auto baseVal = getProp(ctx, simpleObj, "baseInfo"); !baseVal.IsEmpty() && baseVal->IsObject()) {
            const auto base    = baseVal.As<v8::Object>();
            prof.qid           = toUtf8(isolate, getProp(ctx, base, "qid"));
            prof.signature     = toUtf8(isolate, getProp(ctx, base, "longNick"));
            prof.sex           = toInt32(ctx, getProp(ctx, base, "sex"));
            prof.age           = toInt32(ctx, getProp(ctx, base, "age"));
            prof.birthdayYear  = toInt32(ctx, getProp(ctx, base, "birthday_year"));
            prof.birthdayMonth = toInt32(ctx, getProp(ctx, base, "birthday_month"));
            prof.birthdayDay   = toInt32(ctx, getProp(ctx, base, "birthday_day"));
        }

        if (const auto vasVal = getProp(ctx, simpleObj, "vasInfo"); !vasVal.IsEmpty() && vasVal->IsObject()) {
            const auto vObj = vasVal.As<v8::Object>();
            prof.isVip      = toBool(isolate, getProp(ctx, vObj, "vipFlag"), false) ||
                              toBool(isolate, getProp(ctx, vObj, "yearVipFlag"), false) ||
                              toBool(isolate, getProp(ctx, vObj, "svipFlag"), false);
        }

        return prof;
    }

    void enrichVasAndBuddySync(v8::Isolate* isolate, const v8::Local<v8::Context> ctx, Nt::UserProfile& prof) {
        if (!prof.uid.empty()) {
            prof.isBuddy = queryIsBuddySync(isolate, ctx, prof.uid);
            if (!prof.isVip) {
                if (const auto profSvc = NtSessionBridge::instance().getService(isolate, ctx, "getProfileService");
                    !profSvc.IsEmpty()) {
                    const std::array     uids     = {prof.uid};
                    v8::Local<v8::Value> vArgs[2] = {v8Str(isolate, "CloverCore"),
                                                     makeV8StringArray(isolate, ctx, uids)};
                    if (const auto vasMap = callMethod(ctx, profSvc, "getVasInfo", vArgs); vasMap) {
                        if (const auto got = lookupV8MapOrObject(isolate, ctx, *vasMap, prof.uid);
                            !got.IsEmpty() && got->IsObject()) {
                            const auto vObj = got.As<v8::Object>();
                            prof.isVip      = toBool(isolate, getProp(ctx, vObj, "vipFlag"), false) ||
                                              toBool(isolate, getProp(ctx, vObj, "yearVipFlag"), false) ||
                                              toBool(isolate, getProp(ctx, vObj, "svipFlag"), false);
                        }
                    }
                }
            }
        }
        if (prof.uin <= 0 && !prof.uid.empty()) {
            prof.uin = resolveUinFromKernelSync(isolate, ctx, prof.uid);
        }
        if (prof.uin > 0) {
            prof.avatarUrl = formatUserAvatarUrl(prof.uin);
            if (!prof.uid.empty()) {
                NtStore::instance().recordUidUin(prof.uid, prof.uin);
            }
        }
    }

    [[nodiscard]] auto parseUserDetailInfo(v8::Isolate*                 isolate,
                                           const v8::Local<v8::Context> ctx,
                                           const v8::Local<v8::Object>  detailObj) -> std::optional<Nt::UserProfile> {
        const auto simpleVal = getProp(ctx, detailObj, "simpleInfo");
        if (simpleVal.IsEmpty() || !simpleVal->IsObject()) {
            return std::nullopt;
        }
        auto prof = parseUserSimpleInfo(isolate, ctx, simpleVal.As<v8::Object>());
        if (prof.uid.empty()) {
            prof.uid = toUtf8(isolate, getProp(ctx, detailObj, "uid"));
        }
        if (prof.uin <= 0) {
            prof.uin = toInt64(ctx, getProp(ctx, detailObj, "uin"));
        }

        if (const auto extVal = getProp(ctx, detailObj, "commonExt"); !extVal.IsEmpty() && extVal->IsObject()) {
            const auto ext    = extVal.As<v8::Object>();
            prof.country      = toUtf8(isolate, getProp(ctx, ext, "country"));
            prof.province     = toUtf8(isolate, getProp(ctx, ext, "province"));
            prof.city         = toUtf8(isolate, getProp(ctx, ext, "city"));
            prof.registerTime = toInt64(ctx, getProp(ctx, ext, "regTime"));
            if (const auto lvlVal = getProp(ctx, ext, "qqLevel"); !lvlVal.IsEmpty() && lvlVal->IsObject()) {
                prof.level = computeQqLevel(ctx, lvlVal.As<v8::Object>());
            }
        }

        enrichVasAndBuddySync(isolate, ctx, prof);
        if (prof.uid.empty() && prof.uin <= 0) {
            return std::nullopt;
        }
        return prof;
    }

    [[nodiscard]] auto readUserFromDetailEnvelope(v8::Isolate*                 isolate,
                                                  const v8::Local<v8::Context> ctx,
                                                  const v8::Local<v8::Value>   envelopeVal,
                                                  const std::string&           uid) -> std::optional<Nt::UserProfile> {
        if (envelopeVal.IsEmpty() || !envelopeVal->IsObject()) {
            return std::nullopt;
        }
        const auto o = envelopeVal.As<v8::Object>();
        if (const auto detailMap = getProp(ctx, o, "detail"); !detailMap.IsEmpty()) {
            if (const auto got = lookupV8MapOrObject(isolate, ctx, detailMap, uid); !got.IsEmpty() && got->IsObject()) {
                return parseUserDetailInfo(isolate, ctx, got.As<v8::Object>());
            }
        }
        return std::nullopt;
    }

    [[nodiscard]] auto normalizePasswordMd5(const std::string_view pwd) -> std::string {
        if (pwd.size() == 32 &&
            std::ranges::all_of(pwd, [](const unsigned char ch) { return std::isxdigit(ch) != 0; })) {
            std::string lower;
            lower.reserve(32);
            for (const unsigned char ch: pwd) {
                lower.push_back(static_cast<char>(std::tolower(ch)));
            }
            return lower;
        }
        return md5StringHex(pwd);
    }

    [[nodiscard]] auto decodeSigBytesOrHex(const std::span<const std::uint8_t> bytes) -> std::string {
        if (bytes.empty()) {
            return {};
        }
        const bool allPrintableAscii =
                std::ranges::all_of(bytes, [](const std::uint8_t b) { return b >= 0x21U && b <= 0x7EU; });
        if (allPrintableAscii) {
            return std::string{reinterpret_cast<const char*>(bytes.data()), bytes.size()};
        }
        return bytesToHex(bytes);
    }

    [[nodiscard]] bool fileExistsUtf8(const std::string_view utf8Path) {
        if (utf8Path.empty()) {
            return false;
        }
        std::error_code ec;
        const auto      fsPath = utf8ToPath(utf8Path);
        return std::filesystem::exists(fsPath, ec) && std::filesystem::file_size(fsPath, ec) > 0;
    }

    [[nodiscard]] constexpr auto mapAvatarSizeEnum(const std::int32_t size) noexcept -> int {
        return size == 1 || size > 140 ? 1 : 0;
    }

    void scheduleJsTimer(v8::Isolate*                 isolate,
                         const v8::Local<v8::Context> ctx,
                         const std::uint32_t          timeoutMs,
                         std::function<void()>        callback) {
        const auto setTimeoutVal = getProp(ctx, ctx->Global(), "setTimeout");
        if (setTimeoutVal.IsEmpty() || !setTimeoutVal->IsFunction()) {
            return;
        }
        auto* const             holder = new std::function(std::move(callback));
        v8::Local<v8::Function> fn;
        if (!v8::Function::New(
                     ctx,
                     +[](const v8::FunctionCallbackInfo<v8::Value>& info) {
                         auto* const cb = static_cast<std::function<void()>*>(info.Data().As<v8::External>()->Value());
                         std::unique_ptr<std::function<void()>> guard(cb);
                         (*guard)();
                     },
                     v8::External::New(isolate, holder))
                     .ToLocal(&fn)) {
            delete holder;
            return;
        }
        v8::Local<v8::Value> args[2] = {fn, v8::Integer::NewFromUnsigned(isolate, timeoutMs)};
        (void) setTimeoutVal.As<v8::Function>()->Call(ctx, ctx->Global(), 2, args);
    }

} // namespace

bool NtEngineServiceBackend::isReady() const noexcept {
    return NtSessionBridge::instance().isSessionReady();
}

bool NtEngineServiceBackend::isOnline() const noexcept {
    return NtStore::instance().isOnline();
}

auto NtEngineServiceBackend::invokeKernel(const std::string serviceName,
                                          const std::string methodName,
                                          const std::string argsJson) -> Async::Future<std::string> {
    return invokeKernelJson(serviceName, methodName, argsJson);
}

auto NtEngineServiceBackend::getSelfInfo() -> Async::Future<Nt::AccountInfo> {
    auto cached = NtStore::instance().getSelfAccount();
    if (cached.uin > 0 && !cached.nickname.empty()) {
        co_return cached;
    }
    if (!cached.uid.empty()) {
        if (auto prof = co_await getProfileByUid(cached.uid, true); prof && *prof) {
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
    const auto self   = NtStore::instance().getSelfAccount();
    const bool online = isOnline();
    return Async::Future<Nt::LoginStateInfo>::resolved(Nt::LoginStateInfo{
            .loggedIn = self.uin > 0,
            .online   = online,
            .status   = online ? NtStore::instance().selfStatus() : 0,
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
            p.reject(makeError(ErrorCategory::Plugin, CommonErrorCode::InvalidState, "LoginService unavailable"));
            return;
        }
        const auto waitFut = NtEventRouter::instance().awaitQrCode(iso, ctx, 10000);
        auto       res     = callMethod(ctx, loginSvc, "getQRCodePicture");
        if (!res) {
            NtEventRouter::instance().cancelQrCode(res.error());
            p.reject(res.error());
            return;
        }
        if ((*res)->IsBoolean() && !(*res)->BooleanValue(iso)) {
            const auto err = makeError(ErrorCategory::General,
                                       CommonErrorCode::OperationFailed,
                                       "LoginService.getQRCodePicture returned false");
            NtEventRouter::instance().cancelQrCode(err);
            p.reject(err);
            return;
        }
        waitFut.then([p](Expected<Nt::QrCodeInfo> qrRes) mutable {
            if (qrRes) {
                p.resolve(std::move(*qrRes));
            } else {
                p.reject(qrRes.error());
            }
        });
    });
}

auto NtEngineServiceBackend::startQrPolling() -> Async::Future<void> {
    return NtSessionBridge::instance().runAsync<void>([](v8::Isolate*                 iso,
                                                         const v8::Local<v8::Context> ctx,
                                                         const Async::Promise<>&      p) {
        const auto loginSvc = NtSessionBridge::instance().loginService(iso);
        if (loginSvc.IsEmpty()) {
            p.reject(makeError(ErrorCategory::Plugin, CommonErrorCode::InvalidState, "LoginService unavailable"));
            return;
        }
        const auto res = callMethod(ctx, loginSvc, "startPolling");
        if (!res) {
            p.reject(res.error());
            return;
        }
        if ((*res)->IsBoolean() && !(*res)->BooleanValue(iso)) {
            p.reject(makeError(ErrorCategory::General,
                               CommonErrorCode::OperationFailed,
                               "LoginService.startPolling returned false"));
            return;
        }
        p.resolve();
    });
}

auto NtEngineServiceBackend::abortQrPolling() -> Async::Future<void> {
    return NtSessionBridge::instance().runAsync<void>([](v8::Isolate*                 iso,
                                                         const v8::Local<v8::Context> ctx,
                                                         const Async::Promise<>&      p) {
        const auto loginSvc = NtSessionBridge::instance().loginService(iso);
        if (loginSvc.IsEmpty()) {
            p.reject(makeError(ErrorCategory::Plugin, CommonErrorCode::InvalidState, "LoginService unavailable"));
            return;
        }
        const auto res = callMethod(ctx, loginSvc, "abortPolling");
        if (!res) {
            p.reject(res.error());
            return;
        }
        if ((*res)->IsBoolean() && !(*res)->BooleanValue(iso)) {
            p.reject(makeError(ErrorCategory::General,
                               CommonErrorCode::OperationFailed,
                               "LoginService.abortPolling returned false"));
            return;
        }
        p.resolve();
    });
}

auto NtEngineServiceBackend::cancelQrLogin() -> Async::Future<void> {
    return NtSessionBridge::instance().runAsync<void>([](v8::Isolate*                 iso,
                                                         const v8::Local<v8::Context> ctx,
                                                         const Async::Promise<>&      p) {
        const auto loginSvc = NtSessionBridge::instance().loginService(iso);
        if (loginSvc.IsEmpty()) {
            p.reject(makeError(ErrorCategory::Plugin, CommonErrorCode::InvalidState, "LoginService unavailable"));
            return;
        }
        if (const auto res = callMethod(ctx, loginSvc, "cancel"); !res) {
            p.reject(res.error());
            return;
        }
        NtEventRouter::instance().cancelQrCode(
                makeError(ErrorCategory::General, CommonErrorCode::Cancelled, "QR login cancelled"));
        p.resolve();
    });
}

auto NtEngineServiceBackend::loginWithPassword(const std::int64_t uin, std::string passwordMd5Hex)
        -> Async::Future<void> {
    if (uin <= 0 || passwordMd5Hex.empty()) {
        return Async::Future<void>::rejected(
                makeError(ErrorCategory::Plugin, CommonErrorCode::InvalidArgument, "uin and password are required"));
    }
    return callKernelVoid("LoginService",
                          "passwordLogin",
                          [uin, pwd = std::move(passwordMd5Hex)](v8::Isolate*                       iso,
                                                                 const v8::Local<v8::Context>       ctx,
                                                                 std::vector<v8::Local<v8::Value>>& args) {
                              const auto emptyBytes = makeV8Uint8Array(iso, {});
                              const auto req        = v8::Object::New(iso);
                              setPropStr(ctx, req, "uin", std::to_string(uin));
                              setPropStr(ctx, req, "passwordMd5", normalizePasswordMd5(pwd));
                              setPropInt(ctx, req, "step", 0);
                              setProp(ctx, req, "newDeviceLoginSig", emptyBytes);
                              setProp(ctx, req, "unusualDeviceCheckSig", emptyBytes);
                              setProp(ctx, req, "proofWaterSig", emptyBytes);
                              setProp(ctx, req, "proofWaterRand", emptyBytes);
                              setProp(ctx, req, "proofWaterSid", emptyBytes);
                              setPropStr(ctx, req, "registerSucceedSig", "");
                              args.emplace_back(req);
                          });
}

auto NtEngineServiceBackend::quickLogin(const std::int64_t uin) -> Async::Future<void> {
    if (uin <= 0) {
        return Async::Future<void>::rejected(
                makeError(ErrorCategory::Plugin, CommonErrorCode::InvalidArgument, "Invalid uin for quickLogin"));
    }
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
                            if (!arr->Get(c, i).ToLocal(&elem) || !elem->IsObject()) {
                                continue;
                            }
                            const auto o = elem.As<v8::Object>();
                            if (!toBool(iso, getProp(c, o, "isQuickLogin"), false)) {
                                continue;
                            }
                            auto avatar = toUtf8(iso, getProp(c, o, "facePath"));
                            if (avatar.empty()) {
                                avatar = toUtf8(iso, getProp(c, o, "faceUrl"));
                            }
                            out.push_back(Nt::QuickLoginAccount{
                                    .uin        = toInt64(c, getProp(c, o, "uin")),
                                    .uid        = toUtf8(iso, getProp(c, o, "uid")),
                                    .nickname   = toUtf8(iso, getProp(c, o, "nickName")),
                                    .avatarPath = std::move(avatar),
                                    .autoLogin  = toBool(iso, getProp(c, o, "isAutoLogin"), false),
                            });
                        }
                    }
                }
                return out;
            });
}

auto NtEngineServiceBackend::deleteLoginAccount(const std::int64_t uin) -> Async::Future<void> {
    if (uin <= 0) {
        return Async::Future<void>::rejected(makeError(
                ErrorCategory::Plugin, CommonErrorCode::InvalidArgument, "Invalid uin for deleteLoginAccount"));
    }
    return callKernelVoid("LoginService",
                          "deleteLoginInfo",
                          [uin](v8::Isolate* iso, v8::Local<v8::Context>, std::vector<v8::Local<v8::Value>>& args) {
                              args.emplace_back(v8Str(iso, std::to_string(uin)));
                          });
}

auto NtEngineServiceBackend::resetLoginInfo() -> Async::Future<void> {
    return NtSessionBridge::instance().runAsync<void>([](v8::Isolate*                 iso,
                                                         const v8::Local<v8::Context> ctx,
                                                         const Async::Promise<>&      p) {
        const auto loginSvc = NtSessionBridge::instance().loginService(iso);
        if (loginSvc.IsEmpty()) {
            p.reject(makeError(ErrorCategory::Plugin, CommonErrorCode::InvalidState, "LoginService unavailable"));
            return;
        }
        if (const auto self = NtStore::instance().getSelfAccount(); self.uin > 0) {
            v8::Local<v8::Value> args[1] = {v8Str(iso, std::to_string(self.uin))};
            if (const auto res = callMethod(ctx, loginSvc, "resetLoginInfo", args); !res) {
                p.reject(res.error());
                return;
            }
            p.resolve();
            return;
        }
        const auto listRes = callMethod(ctx, loginSvc, "getLoginList");
        if (!listRes) {
            p.reject(listRes.error());
            return;
        }
        attachV8PromiseContinuation(
                iso,
                ctx,
                *listRes,
                [iso, p](const v8::Local<v8::Context> c, const v8::Local<v8::Value> v) mutable {
                    if (auto ok = checkNtCallResult(iso, c, v, "getLoginList"); !ok) {
                        p.reject(ok.error());
                        return;
                    }
                    const auto ls = NtSessionBridge::instance().loginService(iso);
                    if (ls.IsEmpty()) {
                        p.reject(makeError(
                                ErrorCategory::Plugin, CommonErrorCode::InvalidState, "LoginService unavailable"));
                        return;
                    }
                    if (v->IsObject()) {
                        if (const auto arrVal = getProp(c, v.As<v8::Object>(), "LocalLoginInfoList");
                            arrVal->IsArray()) {
                            const auto arr = arrVal.As<v8::Array>();
                            for (std::uint32_t i = 0; i < arr->Length(); ++i) {
                                v8::Local<v8::Value> elem;
                                if (!arr->Get(c, i).ToLocal(&elem) || !elem->IsObject()) {
                                    continue;
                                }
                                const auto uinStr = toUtf8(iso, getProp(c, elem.As<v8::Object>(), "uin"));
                                if (!uinStr.empty()) {
                                    v8::Local<v8::Value> rArgs[1] = {v8Str(iso, uinStr)};
                                    (void) callMethod(c, ls, "resetLoginInfo", rArgs);
                                }
                            }
                        }
                    }
                    p.resolve();
                },
                [p](const std::string& err) mutable {
                    p.reject(makeError(ErrorCategory::General, CommonErrorCode::OperationFailed, err));
                });
    });
}

auto NtEngineServiceBackend::submitSmsCode(std::string code) -> Async::Future<void> {
    if (code.empty()) {
        return Async::Future<void>::rejected(
                makeError(ErrorCategory::Plugin, CommonErrorCode::InvalidArgument, "SMS code cannot be empty"));
    }
    auto challengeOpt = NtStore::instance().getSmsLoginChallenge();
    if (!challengeOpt) {
        return Async::Future<void>::rejected(makeError(
                ErrorCategory::Plugin, CommonErrorCode::InvalidState, "No active SMS verification challenge"));
    }
    return NtSessionBridge::instance().runAsync<void>([code = std::move(code),
                                                       ch = std::move(*challengeOpt)](v8::Isolate*                 iso,
                                                                                      const v8::Local<v8::Context> ctx,
                                                                                      const Async::Promise<>&      p) {
        const auto loginSvc = NtSessionBridge::instance().loginService(iso);
        if (loginSvc.IsEmpty()) {
            p.reject(makeError(ErrorCategory::Plugin, CommonErrorCode::InvalidState, "LoginService unavailable"));
            return;
        }
        const auto userInfo = v8::Object::New(iso);
        setPropStr(ctx, userInfo, "account", ch.account);
        setPropInt(ctx, userInfo, "accountType", ch.accountType);
        setPropStr(ctx, userInfo, "countryCode", ch.countryCode);

        const auto req = v8::Object::New(iso);
        setProp(ctx, req, "userInfo", userInfo);
        setProp(ctx, req, "loginContext", makeV8Uint8Array(iso, ch.loginContext));
        setProp(ctx, req, "longCookie", makeV8Uint8Array(iso, ch.longCookie));
        setPropStr(ctx, req, "smsCode", code);

        v8::Local<v8::Value> args[1] = {req};
        const auto           res     = callMethod(ctx, loginSvc, "checkSms", args);
        if (!res) {
            p.reject(res.error());
            return;
        }
        attachV8PromiseContinuation(
                iso,
                ctx,
                *res,
                [iso, ch, p](const v8::Local<v8::Context> c, const v8::Local<v8::Value> v) mutable {
                    if (auto ok = checkNtCallResult(iso, c, v, "checkSms"); !ok) {
                        p.reject(ok.error());
                        return;
                    }
                    if (v->IsObject()) {
                        const auto lri = getProp(c, v.As<v8::Object>(), "loginResultInfo");
                        if (const auto ls = NtSessionBridge::instance().loginService(iso);
                            !ls.IsEmpty() && !lri.IsEmpty() && lri->IsObject()) {
                            const auto optReq = v8::Object::New(iso);
                            const auto uInfo  = v8::Object::New(iso);
                            setPropStr(c, uInfo, "account", ch.account);
                            setPropInt(c, uInfo, "accountType", ch.accountType);
                            setPropStr(c, uInfo, "countryCode", ch.countryCode);
                            setProp(c, optReq, "userInfo", uInfo);
                            setProp(c, optReq, "loginResult", lri);
                            v8::Local<v8::Value> oArgs[1] = {optReq};
                            if (const auto oRes = callMethod(c, ls, "optimusLogin", oArgs); oRes) {
                                attachV8PromiseContinuation(
                                        iso,
                                        c,
                                        *oRes,
                                        [iso, p](const v8::Local<v8::Context> c2,
                                                 const v8::Local<v8::Value>   ov) mutable {
                                            if (auto ok2 = checkNtCallResult(iso, c2, ov, "optimusLogin"); !ok2) {
                                                p.reject(ok2.error());
                                            } else {
                                                p.resolve();
                                            }
                                        },
                                        [p](const std::string& err) mutable {
                                            p.reject(makeError(
                                                    ErrorCategory::General, CommonErrorCode::OperationFailed, err));
                                        });
                                return;
                            }
                        }
                    }
                    p.resolve();
                },
                [p](const std::string& err) mutable {
                    p.reject(makeError(ErrorCategory::General, CommonErrorCode::OperationFailed, err));
                });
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
                                        if (auto guid = toUtf8(iso, getProp(c, v.As<v8::Object>(), "guid"));
                                            !guid.empty()) {
                                            p.resolve(std::move(guid));
                                            return;
                                        }
                                    }
                                    p.reject(makeError(ErrorCategory::General,
                                                       CommonErrorCode::OperationFailed,
                                                       "NodeMiscService.getMachineGUID returned empty guid"));
                                },
                                [p](const std::string& err) mutable {
                                    p.reject(makeError(ErrorCategory::General, CommonErrorCode::OperationFailed, err));
                                });
                        return;
                    }
                }
                p.reject(makeError(ErrorCategory::Plugin,
                                   CommonErrorCode::InvalidState,
                                   "Neither LoginService nor NodeMiscService is available"));
            });
}

auto NtEngineServiceBackend::setAutoLogin(const bool enable) -> Async::Future<void> {
    return NtSessionBridge::instance().runAsync<void>(
            [enable](v8::Isolate* iso, const v8::Local<v8::Context> ctx, const Async::Promise<>& p) {
                const auto ls     = NtSessionBridge::instance().loginService(iso);
                const auto setSvc = resolveKernelService(iso, ctx, "SettingService");
                if (ls.IsEmpty() && setSvc.IsEmpty()) {
                    p.reject(makeError(ErrorCategory::Plugin,
                                       CommonErrorCode::InvalidState,
                                       "Neither SettingService nor LoginService is available"));
                    return;
                }
                if (!ls.IsEmpty()) {
                    v8::Local<v8::Value> args[1] = {v8::Boolean::New(iso, enable)};
                    if (const auto r = callMethod(ctx, ls, "setAutoLogin", args); !r && setSvc.IsEmpty()) {
                        p.reject(r.error());
                        return;
                    }
                }
                if (!setSvc.IsEmpty()) {
                    v8::Local<v8::Value> args[1] = {v8::Boolean::New(iso, enable)};
                    const auto           r       = callMethod(ctx, setSvc, "setAutoLoginSwitch", args);
                    if (!r) {
                        p.reject(r.error());
                        return;
                    }
                    attachV8PromiseContinuation(
                            iso,
                            ctx,
                            *r,
                            [iso, p](const v8::Local<v8::Context> c, const v8::Local<v8::Value> v) mutable {
                                if (auto ok = checkNtCallResult(iso, c, v, "setAutoLoginSwitch"); !ok) {
                                    p.reject(ok.error());
                                } else {
                                    p.resolve();
                                }
                            },
                            [p](const std::string& err) mutable {
                                p.reject(makeError(ErrorCategory::General, CommonErrorCode::OperationFailed, err));
                            });
                    return;
                }
                p.resolve();
            });
}

auto NtEngineServiceBackend::logout() -> Async::Future<void> {
    return NtSessionBridge::instance().runAsync<void>(
            [](v8::Isolate* iso, const v8::Local<v8::Context> ctx, const Async::Promise<>& p) {
                const auto sess = NtSessionBridge::instance().session(iso);
                if (sess.IsEmpty()) {
                    p.reject(makeError(ErrorCategory::Plugin, CommonErrorCode::InvalidState, "NT session unavailable"));
                    return;
                }
                const auto res = callMethod(ctx, sess, "logoutForAppExit");
                if (!res) {
                    p.reject(res.error());
                    return;
                }
                auto settled = std::make_shared<std::atomic<bool>>(false);
                scheduleJsTimer(iso, ctx, 1000, [settled, p]() mutable {
                    if (!settled->exchange(true, std::memory_order_acq_rel)) {
                        clearCachedSkey();
                        NtStore::instance().setOnline(false);
                        NtStore::instance().setSelfStatus(0);
                        p.resolve();
                    }
                });
                attachV8PromiseContinuation(
                        iso,
                        ctx,
                        *res,
                        [iso, settled, p](const v8::Local<v8::Context> c, const v8::Local<v8::Value> v) mutable {
                            if (settled->exchange(true, std::memory_order_acq_rel)) {
                                return;
                            }
                            if (auto ok = checkNtCallResult(iso, c, v, "logoutForAppExit"); !ok) {
                                p.reject(ok.error());
                                return;
                            }
                            clearCachedSkey();
                            NtStore::instance().setOnline(false);
                            NtStore::instance().setSelfStatus(0);
                            p.resolve();
                        },
                        [settled, p](const std::string& err) mutable {
                            if (!settled->exchange(true, std::memory_order_acq_rel)) {
                                p.reject(makeError(ErrorCategory::General, CommonErrorCode::OperationFailed, err));
                            }
                        });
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

auto NtEngineServiceBackend::getWebCredentials(std::string domain) -> Async::Future<Nt::WebCredentials> {
    if (domain.empty()) {
        domain = "qun.qq.com";
    }
    auto self = NtStore::instance().getSelfAccount();
    if (self.uin <= 0) {
        auto selfRes = co_await getSelfInfo();
        if (!selfRes) {
            co_return unexpected(selfRes.error());
        }
        self = *selfRes;
    }
    auto pskeyRes = co_await getPskey(domain);
    if (!pskeyRes) {
        co_return unexpected(pskeyRes.error());
    }
    std::string pskeyVal = std::move(*pskeyRes);
    std::string skeyVal;
    if (auto skeyRes = co_await getSkey(); skeyRes && !skeyRes->empty()) {
        skeyVal = std::move(*skeyRes);
    }
    if (pskeyVal.empty() && skeyVal.empty()) {
        co_return unexpected(makeError(
                ErrorCategory::General, CommonErrorCode::OperationFailed, "Empty p_skey and skey for " + domain));
    }
    const auto bkn       = computeBkn(!pskeyVal.empty() ? pskeyVal : skeyVal);
    const auto uinCookie = formatUinForQqCookies(self.uin);

    std::string cookies = std::format("uin={}", uinCookie);
    if (!skeyVal.empty()) {
        cookies += std::format("; skey={}", skeyVal);
    }
    cookies += std::format("; p_uin={}", uinCookie);
    if (!pskeyVal.empty()) {
        cookies += std::format("; p_skey={}", pskeyVal);
    }
    if (auto pt4 = co_await getPt4Token(domain); pt4 && !pt4->empty()) {
        cookies += std::format("; pt4_token={}", *pt4);
    }

    co_return Nt::WebCredentials{
            .uin     = std::to_string(self.uin),
            .domain  = std::move(domain),
            .skey    = std::move(skeyVal),
            .pskey   = std::move(pskeyVal),
            .bkn     = bkn,
            .cookies = std::move(cookies),
    };
}

auto NtEngineServiceBackend::getSkey() -> Async::Future<std::string> {
    auto selfRes = co_await getSelfInfo();
    if (!selfRes) {
        co_return unexpected(selfRes.error());
    }
    if (auto cached = getCachedSkeyForUin(selfRes->uin); !cached.empty()) {
        co_return cached;
    }
    auto ckRes = co_await getClientKey();
    if (!ckRes) {
        co_return unexpected(ckRes.error());
    }
    if (ckRes->clientKey.empty()) {
        co_return unexpected(makeError(
                ErrorCategory::General, CommonErrorCode::OperationFailed, "TicketService returned empty clientKey"));
    }

    const auto uin     = selfRes->uin;
    const auto jumpUrl = std::format("https://ssl.ptlogin2.qq.com/jump?ptlang=1033&clientuin={}&clientkey={}"
                                     "&u1=https%3A%2F%2Fh5.qzone.qq.com%2Fqqnt%2Fqzoneinpcqq%2Ffriend%3Frefresh%3D0%"
                                     "26clientuin%3D0%26darkMode%3D0"
                                     "&keyindex=19",
                                     uin,
                                     ckRes->clientKey);

    auto fetched = co_await NtSessionBridge::instance().runAsync<std::string>(
            [jumpUrl](v8::Isolate* iso, const v8::Local<v8::Context> ctx, const Async::Promise<std::string>& p) {
                static constexpr auto kFetchSkeySrc =
                        "(async function(url) {\n"
                        "  if (typeof globalThis.fetch !== 'function') {\n"
                        "    throw new Error('globalThis.fetch unavailable');\n"
                        "  }\n"
                        "  const res = await globalThis.fetch(url, { redirect: 'manual' });\n"
                        "  const cookies = typeof res.headers?.getSetCookie === 'function'\n"
                        "    ? res.headers.getSetCookie()\n"
                        "    : [res.headers?.get?.('set-cookie') || ''];\n"
                        "  for (const line of cookies) {\n"
                        "    const m = /(?:^|[;,]\\s*)skey=([^;\\s]+)/.exec(String(line || ''));\n"
                        "    if (m && m[1]) return m[1];\n"
                        "  }\n"
                        "  return '';\n"
                        "})";
                v8::Local<v8::Script> script;
                v8::Local<v8::Value>  fnVal;
                if (!v8::Script::Compile(ctx, v8Str(iso, kFetchSkeySrc)).ToLocal(&script) ||
                    !script->Run(ctx).ToLocal(&fnVal) || !fnVal->IsFunction()) {
                    p.reject(makeError(
                            ErrorCategory::General, CommonErrorCode::OperationFailed, "Failed to compile skey helper"));
                    return;
                }
                v8::Local<v8::Value> args[1] = {v8Str(iso, jumpUrl)};
                v8::Local<v8::Value> promVal;
                if (!fnVal.As<v8::Function>()->Call(ctx, ctx->Global(), 1, args).ToLocal(&promVal)) {
                    p.reject(makeError(ErrorCategory::General,
                                       CommonErrorCode::OperationFailed,
                                       "Failed to invoke ptlogin2 jump"));
                    return;
                }
                attachV8PromiseContinuation(
                        iso,
                        ctx,
                        promVal,
                        [iso, p](const v8::Local<v8::Context>, const v8::Local<v8::Value> v) mutable {
                            auto skey = toUtf8(iso, v);
                            if (skey.empty()) {
                                p.reject(makeError(ErrorCategory::General,
                                                   CommonErrorCode::OperationFailed,
                                                   "ptlogin2 jump did not issue an skey cookie"));
                                return;
                            }
                            p.resolve(std::move(skey));
                        },
                        [p](const std::string& err) mutable {
                            p.reject(makeError(ErrorCategory::General, CommonErrorCode::OperationFailed, err));
                        });
            });
    if (!fetched) {
        co_return unexpected(fetched.error());
    }
    storeCachedSkeyForUin(uin, *fetched);
    co_return std::move(*fetched);
}

auto NtEngineServiceBackend::getPskey(std::string domain) -> Async::Future<std::string> {
    if (domain.empty()) {
        co_return unexpected(
                makeError(ErrorCategory::Plugin, CommonErrorCode::InvalidArgument, "domain cannot be empty"));
    }
    auto mapRes = co_await getPskeys({domain});
    if (!mapRes) {
        co_return unexpected(mapRes.error());
    }
    if (const auto it = mapRes->find(domain); it != mapRes->end()) {
        co_return it->second;
    }
    co_return std::string{};
}

auto NtEngineServiceBackend::getPskeys(std::vector<std::string> domains)
        -> Async::Future<std::map<std::string, std::string>> {
    if (domains.empty()) {
        return Async::Future<std::map<std::string, std::string>>::resolved({});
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
            });
}

auto NtEngineServiceBackend::getPt4Token(std::string domain) -> Async::Future<std::string> {
    if (domain.empty()) {
        co_return unexpected(
                makeError(ErrorCategory::Plugin, CommonErrorCode::InvalidArgument, "domain cannot be empty"));
    }
    auto self = NtStore::instance().getSelfAccount();
    if (self.uin <= 0) {
        auto selfRes = co_await getSelfInfo();
        if (!selfRes) {
            co_return unexpected(selfRes.error());
        }
        self = *selfRes;
    }
    const auto   env = Host::environment();
    std::int64_t aid = 537328836;
    if (!env.appId.empty()) {
        std::int64_t parsed = 0;
        if (const auto [ptr, ec] = std::from_chars(env.appId.data(), env.appId.data() + env.appId.size(), parsed);
            ec == std::errc{} && ptr == env.appId.data() + env.appId.size() && parsed > 0) {
            aid = parsed;
        }
    }
    co_return co_await callKernel<std::string>(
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
                const auto pt4Outer = getProp(c, v.As<v8::Object>(), "pt4tokens");
                if (pt4Outer.IsEmpty() || !pt4Outer->IsObject()) {
                    return std::string{};
                }
                const auto arrVal = getProp(c, pt4Outer.As<v8::Object>(), "pt4tokens");
                if (arrVal.IsEmpty() || !arrVal->IsArray()) {
                    return std::string{};
                }
                const auto arr = arrVal.As<v8::Array>();
                for (std::uint32_t i = 0; i < arr->Length(); ++i) {
                    v8::Local<v8::Value> elem;
                    if (!arr->Get(c, i).ToLocal(&elem) || !elem->IsObject()) {
                        continue;
                    }
                    const auto entry = elem.As<v8::Object>();
                    if (const auto domStr = toUtf8(iso, getProp(c, entry, "domain"));
                        !domStr.empty() && domStr != domain && arr->Length() > 1) {
                        continue;
                    }
                    if (const auto sigVal = getProp(c, entry, "sig"); sigVal->IsArrayBufferView()) {
                        return decodeSigBytesOrHex(extractV8Bytes(sigVal));
                    }
                }
                return std::string{};
            });
}

auto NtEngineServiceBackend::getOpenId(const std::int64_t appId, std::string appIdToken) -> Async::Future<std::string> {
    auto self = NtStore::instance().getSelfAccount();
    if (self.uin <= 0) {
        auto selfRes = co_await getSelfInfo();
        if (!selfRes) {
            co_return unexpected(selfRes.error());
        }
        self = *selfRes;
    }
    co_return co_await callKernel<std::string>(
            "ThirdPartySigService",
            "getOpenIDByUin",
            [uin = self.uin, appId, token = std::move(appIdToken)](
                    v8::Isolate* iso, v8::Local<v8::Context>, std::vector<v8::Local<v8::Value>>& args) {
                args.emplace_back(v8Str(iso, std::to_string(uin)));
                args.emplace_back(v8::Number::New(iso, static_cast<double>(appId)));
                args.emplace_back(v8Str(iso, token));
            },
            [](v8::Isolate*, const v8::Local<v8::Context> c, const v8::Local<v8::Value> v) {
                if (!v->IsObject()) {
                    return std::string{};
                }
                const auto outer = getProp(c, v.As<v8::Object>(), "openidInfo");
                if (outer.IsEmpty() || !outer->IsObject()) {
                    return std::string{};
                }
                const auto inner = getProp(c, outer.As<v8::Object>(), "openidInfo");
                if (inner.IsEmpty() || !inner->IsObject()) {
                    return std::string{};
                }
                const auto openidVal = getProp(c, inner.As<v8::Object>(), "openid");
                if (openidVal->IsArrayBufferView()) {
                    return bytesToHex(extractV8Bytes(openidVal), true);
                }
                return std::string{};
            });
}

auto NtEngineServiceBackend::getThirdPartySig(const std::int32_t sigType, const std::int64_t appId)
        -> Async::Future<std::string> {
    if (appId <= 0 || appId > INT32_MAX) {
        co_return unexpected(
                makeError(ErrorCategory::Plugin, CommonErrorCode::InvalidArgument, "appId must be a positive int32"));
    }
    if (sigType < 0 || sigType > 4) {
        co_return unexpected(
                makeError(ErrorCategory::Plugin, CommonErrorCode::InvalidArgument, "sigType must be in range [0, 4]"));
    }
    std::int32_t clientBid = 537328836;
    if (const auto envAppId = Host::environment().appId; !envAppId.empty()) {
        std::int32_t parsed = 0;
        if (const auto [ptr, ec] = std::from_chars(envAppId.data(), envAppId.data() + envAppId.size(), parsed);
            ec == std::errc{} && ptr == envAppId.data() + envAppId.size() && parsed > 0) {
            clientBid = parsed;
        }
    }
    std::string guidStr;
    if (auto guidRes = co_await getMachineGuid(); guidRes) {
        guidStr = std::move(*guidRes);
    }
    co_return co_await PacketFallback::queryThirdPartySig(sigType, appId, clientBid, std::move(guidStr));
}

auto NtEngineServiceBackend::getProfileByUin(const std::int64_t userUin, const bool forceRefresh)
        -> Async::Future<std::optional<Nt::UserProfile>> {
    if (userUin <= 0) {
        co_return std::nullopt;
    }
    if (auto uid = co_await resolveUid(userUin); uid && !uid->empty()) {
        auto prof = co_await getProfileByUid(*uid, forceRefresh);
        if (prof && *prof) {
            if ((*prof)->uin <= 0) {
                (*prof)->uin       = userUin;
                (*prof)->avatarUrl = formatUserAvatarUrl(userUin);
            }
            co_return std::move(*prof);
        }
        if (!prof && !forceRefresh) {
            co_return unexpected(prof.error());
        }
    }

    auto detailByUin = co_await callKernel<std::optional<Nt::UserProfile>>(
            "ProfileService",
            "getUserDetailInfoByUin",
            [userUin](v8::Isolate* iso, v8::Local<v8::Context>, std::vector<v8::Local<v8::Value>>& args) {
                args.emplace_back(v8Str(iso, std::to_string(userUin)));
            },
            [userUin](v8::Isolate*                 iso,
                      const v8::Local<v8::Context> c,
                      const v8::Local<v8::Value>   v) -> std::optional<Nt::UserProfile> {
                if (!v->IsObject()) {
                    return std::nullopt;
                }
                const auto detailVal = getProp(c, v.As<v8::Object>(), "detail");
                if (detailVal.IsEmpty() || !detailVal->IsObject()) {
                    return std::nullopt;
                }
                auto parsed = parseUserDetailInfo(iso, c, detailVal.As<v8::Object>());
                if (parsed) {
                    if (parsed->uin <= 0) {
                        parsed->uin       = userUin;
                        parsed->avatarUrl = formatUserAvatarUrl(userUin);
                    }
                    if (!parsed->uid.empty()) {
                        NtStore::instance().recordUidUin(parsed->uid, userUin);
                    }
                }
                return parsed;
            });
    if (!detailByUin) {
        co_return unexpected(detailByUin.error());
    }
    co_return std::move(*detailByUin);
}

auto NtEngineServiceBackend::getProfileByUid(std::string uid, const bool forceRefresh)
        -> Async::Future<std::optional<Nt::UserProfile>> {
    if (uid.empty()) {
        co_return std::nullopt;
    }

    auto fetchFromSource = [&](const int source) -> Async::Future<std::optional<Nt::UserProfile>> {
        return callKernel<std::optional<Nt::UserProfile>>(
                "ProfileService",
                "fetchUserDetailInfo",
                [uid,
                 source](v8::Isolate* iso, const v8::Local<v8::Context> ctx, std::vector<v8::Local<v8::Value>>& args) {
                    const std::array uidItems = {uid};
                    const auto       bizArr   = v8::Array::New(iso, 1);
                    (void) bizArr->Set(ctx, 0, v8::Integer::New(iso, 0));
                    args.emplace_back(v8Str(iso, "CloverCore"));
                    args.emplace_back(makeV8StringArray(iso, ctx, uidItems));
                    args.emplace_back(v8::Integer::New(iso, source));
                    args.emplace_back(bizArr);
                },
                [uid](v8::Isolate* iso, const v8::Local<v8::Context> c, const v8::Local<v8::Value> v) {
                    return readUserFromDetailEnvelope(iso, c, v, uid);
                });
    };

    if (!forceRefresh) {
        if (auto dbRes = co_await fetchFromSource(0 /* Source.kDB */); dbRes && *dbRes && !(*dbRes)->nickname.empty()) {
            co_return std::move(*dbRes);
        }
    }

    auto srvRes = co_await fetchFromSource(1 /* Source.kServer */);
    if (!srvRes) {
        co_return unexpected(srvRes.error());
    }
    co_return std::move(*srvRes);
}

auto NtEngineServiceBackend::resolveUid(const std::int64_t userUin) -> Async::Future<std::string> {
    if (userUin <= 0) {
        co_return std::string{};
    }
    if (auto cached = NtStore::instance().getUid(userUin); !cached.empty()) {
        co_return cached;
    }
    auto batch = co_await resolveUids({userUin});
    if (!batch) {
        co_return unexpected(batch.error());
    }
    if (const auto it = batch->find(std::to_string(userUin)); it != batch->end()) {
        co_return it->second;
    }
    co_return std::string{};
}

auto NtEngineServiceBackend::resolveUin(std::string uid) -> Async::Future<std::int64_t> {
    if (uid.empty()) {
        co_return 0;
    }
    if (const auto cached = NtStore::instance().getUin(uid); cached > 0) {
        co_return cached;
    }
    auto batch = co_await resolveUins({uid});
    if (!batch) {
        co_return unexpected(batch.error());
    }
    if (const auto it = batch->find(uid); it != batch->end()) {
        co_return it->second;
    }
    co_return 0;
}

auto NtEngineServiceBackend::resolveUids(const std::vector<std::int64_t> uins)
        -> Async::Future<std::map<std::string, std::string>> {
    std::map<std::string, std::string> resolved;
    std::vector<std::string>           missing;
    for (const auto u: uins) {
        if (u <= 0) {
            continue;
        }
        const auto s = std::to_string(u);
        if (resolved.contains(s)) {
            continue;
        }
        if (auto cached = NtStore::instance().getUid(u); !cached.empty()) {
            resolved[s] = std::move(cached);
        } else {
            missing.push_back(s);
        }
    }
    if (missing.empty()) {
        co_return resolved;
    }

    if (auto syncHits = co_await NtSessionBridge::instance().runAsync<std::map<std::string, std::string>>(
                [missing](v8::Isolate*                                              iso,
                          const v8::Local<v8::Context>                              ctx,
                          const Async::Promise<std::map<std::string, std::string>>& p) {
                    std::map<std::string, std::string> hits;
                    if (const auto profSvc = NtSessionBridge::instance().getService(iso, ctx, "getProfileService");
                        !profSvc.IsEmpty()) {
                        v8::Local<v8::Value> pArgs[2] = {
                                v8Str(iso, "CloverCore"),
                                makeV8StringArray(iso, ctx, missing),
                        };
                        if (const auto syncMap = callMethod(ctx, profSvc, "getUidByUin", pArgs); syncMap) {
                            forEachV8MapOrObject(
                                    iso, ctx, *syncMap, [&](std::string k, const v8::Local<v8::Value> val) {
                                        auto uid = toUtf8(iso, val);
                                        if (!k.empty() && !uid.empty()) {
                                            std::int64_t parsedUin = 0;
                                            const auto [ptr, ec] =
                                                    std::from_chars(k.data(), k.data() + k.size(), parsedUin);
                                            if (ec == std::errc{} && ptr == k.data() + k.size() && parsedUin > 0) {
                                                NtStore::instance().recordUidUin(uid, parsedUin);
                                            }
                                            hits[std::move(k)] = std::move(uid);
                                        }
                                    });
                        }
                    }
                    p.resolve(std::move(hits));
                });
        syncHits) {
        for (auto& [k, v]: *syncHits) {
            resolved[k] = std::move(v);
        }
    }

    std::erase_if(missing, [&](const std::string& s) { return resolved.contains(s); });
    if (missing.empty()) {
        co_return resolved;
    }

    if (auto uixHits = co_await callKernel<std::map<std::string, std::string>>(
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
                                                     std::int64_t parsedUin = 0;
                                                     const auto [ptr, ec] =
                                                             std::from_chars(k.data(), k.data() + k.size(), parsedUin);
                                                     if (ec == std::errc{} && ptr == k.data() + k.size() &&
                                                         parsedUin > 0) {
                                                         NtStore::instance().recordUidUin(uid, parsedUin);
                                                     }
                                                     out[std::move(k)] = std::move(uid);
                                                 }
                                             });
                    }
                    return out;
                });
        uixHits) {
        for (auto& [k, v]: *uixHits) {
            resolved[k] = std::move(v);
        }
    }

    std::erase_if(missing, [&](const std::string& s) { return resolved.contains(s); });
    if (missing.empty()) {
        co_return resolved;
    }

    if (auto grpHits = co_await callKernel<std::map<std::string, std::string>>(
                "GroupService",
                "getUidByUins",
                [missing](v8::Isolate* iso, const v8::Local<v8::Context> ctx, std::vector<v8::Local<v8::Value>>& args) {
                    args.emplace_back(makeV8StringArray(iso, ctx, missing));
                },
                [](v8::Isolate* iso, const v8::Local<v8::Context> c, const v8::Local<v8::Value> v) {
                    std::map<std::string, std::string> out;
                    if (v->IsObject()) {
                        forEachV8MapOrObject(iso,
                                             c,
                                             getProp(c, v.As<v8::Object>(), "uids"),
                                             [&](std::string k, const v8::Local<v8::Value> val) {
                                                 auto uid = toUtf8(iso, val);
                                                 if (!k.empty() && !uid.empty()) {
                                                     std::int64_t parsedUin = 0;
                                                     const auto [ptr, ec] =
                                                             std::from_chars(k.data(), k.data() + k.size(), parsedUin);
                                                     if (ec == std::errc{} && ptr == k.data() + k.size() &&
                                                         parsedUin > 0) {
                                                         NtStore::instance().recordUidUin(uid, parsedUin);
                                                     }
                                                     out[std::move(k)] = std::move(uid);
                                                 }
                                             });
                    }
                    return out;
                });
        grpHits) {
        for (auto& [k, v]: *grpHits) {
            resolved[k] = std::move(v);
        }
    }

    co_return resolved;
}

auto NtEngineServiceBackend::resolveUins(const std::vector<std::string> uids)
        -> Async::Future<std::map<std::string, std::int64_t>> {
    std::map<std::string, std::int64_t> resolved;
    std::vector<std::string>            missing;
    for (const auto& uid: uids) {
        if (uid.empty() || resolved.contains(uid)) {
            continue;
        }
        if (const auto u = NtStore::instance().getUin(uid); u > 0) {
            resolved[uid] = u;
        } else {
            missing.push_back(uid);
        }
    }
    if (missing.empty()) {
        co_return resolved;
    }

    if (auto syncHits = co_await NtSessionBridge::instance().runAsync<std::map<std::string, std::int64_t>>(
                [missing](v8::Isolate*                                               iso,
                          const v8::Local<v8::Context>                               ctx,
                          const Async::Promise<std::map<std::string, std::int64_t>>& p) {
                    std::map<std::string, std::int64_t> hits;
                    if (const auto profSvc = NtSessionBridge::instance().getService(iso, ctx, "getProfileService");
                        !profSvc.IsEmpty()) {
                        v8::Local<v8::Value> pArgs[2] = {
                                v8Str(iso, "CloverCore"),
                                makeV8StringArray(iso, ctx, missing),
                        };
                        if (const auto syncMap = callMethod(ctx, profSvc, "getUinByUid", pArgs); syncMap) {
                            forEachV8MapOrObject(
                                    iso, ctx, *syncMap, [&](std::string k, const v8::Local<v8::Value> val) {
                                        if (const auto uin = toInt64(ctx, val); !k.empty() && uin > 0) {
                                            NtStore::instance().recordUidUin(k, uin);
                                            hits[std::move(k)] = uin;
                                        }
                                    });
                        }
                    }
                    p.resolve(std::move(hits));
                });
        syncHits) {
        for (const auto& [k, v]: *syncHits) {
            resolved[k] = v;
        }
    }

    std::erase_if(missing, [&](const std::string& s) { return resolved.contains(s); });
    if (missing.empty()) {
        co_return resolved;
    }

    if (auto uixHits = co_await callKernel<std::map<std::string, std::int64_t>>(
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
                });
        uixHits) {
        for (const auto& [k, v]: *uixHits) {
            resolved[k] = v;
        }
    }

    std::erase_if(missing, [&](const std::string& s) { return resolved.contains(s); });
    if (missing.empty()) {
        co_return resolved;
    }

    if (auto grpHits = co_await callKernel<std::map<std::string, std::int64_t>>(
                "GroupService",
                "getUinByUids",
                [missing](v8::Isolate* iso, const v8::Local<v8::Context> ctx, std::vector<v8::Local<v8::Value>>& args) {
                    args.emplace_back(makeV8StringArray(iso, ctx, missing));
                },
                [](v8::Isolate* iso, const v8::Local<v8::Context> c, const v8::Local<v8::Value> v) {
                    std::map<std::string, std::int64_t> out;
                    if (v->IsObject()) {
                        forEachV8MapOrObject(iso,
                                             c,
                                             getProp(c, v.As<v8::Object>(), "uins"),
                                             [&](std::string k, const v8::Local<v8::Value> val) {
                                                 if (const auto uin = toInt64(c, val); !k.empty() && uin > 0) {
                                                     NtStore::instance().recordUidUin(k, uin);
                                                     out[std::move(k)] = uin;
                                                 }
                                             });
                    }
                    return out;
                });
        grpHits) {
        for (const auto& [k, v]: *grpHits) {
            resolved[k] = v;
        }
    }

    co_return resolved;
}

auto NtEngineServiceBackend::getCachedUin(const std::string_view uid) const noexcept -> std::int64_t {
    return NtStore::instance().getUin(uid);
}

auto NtEngineServiceBackend::getCachedUid(const std::int64_t userUin) const -> std::string {
    return NtStore::instance().getUid(userUin);
}

auto NtEngineServiceBackend::setSelfProfile(Nt::ProfilePatch patch) -> Async::Future<void> {
    const bool hasAnyBday =
            patch.birthdayYear.has_value() || patch.birthdayMonth.has_value() || patch.birthdayDay.has_value();
    if (hasAnyBday &&
        (!patch.birthdayYear.has_value() || !patch.birthdayMonth.has_value() || !patch.birthdayDay.has_value())) {
        if (auto selfRes = co_await getSelfInfo(); selfRes && !selfRes->uid.empty()) {
            if (auto curProf = co_await getProfileByUid(selfRes->uid, false); curProf && *curProf) {
                if (!patch.birthdayYear && (*curProf)->birthdayYear > 0) {
                    patch.birthdayYear = (*curProf)->birthdayYear;
                }
                if (!patch.birthdayMonth && (*curProf)->birthdayMonth > 0) {
                    patch.birthdayMonth = (*curProf)->birthdayMonth;
                }
                if (!patch.birthdayDay && (*curProf)->birthdayDay > 0) {
                    patch.birthdayDay = (*curProf)->birthdayDay;
                }
            }
        }
        if (!patch.birthdayYear.has_value() || !patch.birthdayMonth.has_value() || !patch.birthdayDay.has_value()) {
            throw std::runtime_error(
                    "birthdayYear, birthdayMonth, and birthdayDay must all be specified when updating birthday");
        }
    }

    if (auto res = co_await callKernelVoid("ProfileService",
                                           "modifyDesktopMiniProfile",
                                           [patch = std::move(patch)](v8::Isolate*                       iso,
                                                                      const v8::Local<v8::Context>       ctx,
                                                                      std::vector<v8::Local<v8::Value>>& args) {
                                               const auto obj = v8::Object::New(iso);
                                               if (patch.nickname) {
                                                   setPropStr(ctx, obj, "nick", *patch.nickname);
                                               }
                                               if (patch.signature) {
                                                   setPropStr(ctx, obj, "longNick", *patch.signature);
                                               }
                                               if (patch.sex) {
                                                   setPropInt(ctx, obj, "sex", *patch.sex);
                                               }
                                               if (patch.birthdayYear && patch.birthdayMonth && patch.birthdayDay) {
                                                   const auto bday = v8::Object::New(iso);
                                                   setPropInt(ctx, bday, "birthday_year", *patch.birthdayYear);
                                                   setPropInt(ctx, bday, "birthday_month", *patch.birthdayMonth);
                                                   setPropInt(ctx, bday, "birthday_day", *patch.birthdayDay);
                                                   setProp(ctx, obj, "birthday", bday);
                                               }
                                               args.emplace_back(obj);
                                           });
        !res) {
        throw std::runtime_error(res.error().message);
    }
    co_return;
}

auto NtEngineServiceBackend::setSelfAvatar(const std::string imageFile) -> Async::Future<void> {
    auto resolved = resolveMediaResource(imageFile, "jpg");
    if (!resolved) {
        throw std::runtime_error(resolved.error().message);
    }
    const auto localPath = pathToUtf8(resolved->localPath);
    if (auto res = co_await callKernelVoid(
                "ProfileService",
                "setHeader",
                [localPath](v8::Isolate* iso, v8::Local<v8::Context>, std::vector<v8::Local<v8::Value>>& args) {
                    args.emplace_back(v8Str(iso, localPath));
                });
        !res) {
        throw std::runtime_error(res.error().message);
    }
    co_return;
}

auto NtEngineServiceBackend::setOnlineStatus(Nt::OnlineStatusInfo status) -> Async::Future<void> {
    const bool hasCustom = !status.customText.empty();
    if (hasCustom) {
        if (status.status == 0) {
            status.status = 10;
        }
        if (status.extStatus == 0) {
            status.extStatus = 2000;
        }
    }
    const auto appliedStatus = status.status;
    auto       res           = co_await callKernelVoid(
            "MsgService",
            "setStatus",
            [status = std::move(status),
             hasCustom](v8::Isolate* iso, const v8::Local<v8::Context> ctx, std::vector<v8::Local<v8::Value>>& args) {
                const auto req = v8::Object::New(iso);
                setPropInt(ctx, req, "status", status.status);
                setPropInt(ctx, req, "extStatus", status.extStatus);
                setPropInt(ctx, req, "batteryStatus", status.batteryStatus);
                if (hasCustom) {
                    const auto cust = v8::Object::New(iso);
                    setPropStr(ctx, cust, "faceId", std::to_string(status.customFaceId));
                    setPropStr(ctx, cust, "faceType", "1");
                    setPropStr(ctx, cust, "wording", status.customText);
                    setProp(ctx, req, "customStatus", cust);
                }
                args.emplace_back(req);
            });
    if (!res) {
        throw std::runtime_error(res.error().message);
    }
    NtStore::instance().setSelfStatus(appliedStatus);
    co_return;
}

auto NtEngineServiceBackend::getSelfOnlineStatus() -> Async::Future<Nt::UserStatusDetail> {
    auto self = NtStore::instance().getSelfAccount();
    if (self.uin <= 0 && self.uid.empty()) {
        if (auto selfRes = co_await getSelfInfo(); selfRes) {
            self = *selfRes;
        }
    }
    co_return co_await NtSessionBridge::instance().runAsync<Nt::UserStatusDetail>(
            [self](v8::Isolate* iso, const v8::Local<v8::Context> ctx, const Async::Promise<Nt::UserStatusDetail>& p) {
                NtEventRouter::instance().ensureServiceListenersAttached(iso, ctx);
                const auto profSvc = resolveKernelService(iso, ctx, "ProfileService");
                if (profSvc.IsEmpty()) {
                    p.reject(makeError(
                            ErrorCategory::Plugin, CommonErrorCode::InvalidState, "ProfileService unavailable"));
                    return;
                }
                auto waitFut = NtEventRouter::instance().awaitSelfStatus(iso, ctx, 2000);
                auto res     = callMethod(ctx, profSvc, "getSelfStatus");
                if (!res) {
                    NtEventRouter::instance().cancelSelfStatus(res.error());
                    p.reject(res.error());
                    return;
                }
                attachV8PromiseContinuation(
                        iso,
                        ctx,
                        *res,
                        [iso, self, waitFut = std::move(waitFut), p](const v8::Local<v8::Context> c,
                                                                     const v8::Local<v8::Value>   v) mutable {
                            if (auto ok = checkNtCallResult(iso, c, v, "getSelfStatus"); !ok) {
                                NtEventRouter::instance().cancelSelfStatus(ok.error());
                                p.reject(ok.error());
                                return;
                            }
                            waitFut.then([self, p](Expected<Nt::UserStatusDetail> evRes) mutable {
                                if (evRes) {
                                    auto st = std::move(*evRes);
                                    if (st.uin <= 0) {
                                        st.uin = self.uin;
                                    }
                                    if (st.uid.empty()) {
                                        st.uid = self.uid;
                                    }
                                    if (st.status > 0) {
                                        NtStore::instance().setSelfStatus(st.status);
                                    }
                                    p.resolve(std::move(st));
                                    return;
                                }
                                if (self.uid.empty()) {
                                    p.reject(evRes.error());
                                    return;
                                }
                                if (!NtSessionBridge::instance().executeOnJsThread(
                                            [self, err = evRes.error(), p](v8::Isolate*                 jsIso,
                                                                           const v8::Local<v8::Context> jsCtx) mutable {
                                                const auto ps = resolveKernelService(jsIso, jsCtx, "ProfileService");
                                                if (!ps.IsEmpty()) {
                                                    const std::array     uids     = {self.uid};
                                                    v8::Local<v8::Value> sArgs[2] = {
                                                            v8Str(jsIso, "CloverCore"),
                                                            makeV8StringArray(jsIso, jsCtx, uids),
                                                    };
                                                    if (const auto syncMap =
                                                                callMethod(jsCtx, ps, "getStatusInfo", sArgs);
                                                        syncMap) {
                                                        if (const auto got = lookupV8MapOrObject(
                                                                    jsIso, jsCtx, *syncMap, self.uid);
                                                            !got.IsEmpty() && got->IsObject()) {
                                                            auto st = parseUserStatusV8(
                                                                    jsIso, jsCtx, got.As<v8::Object>());
                                                            if (st.uin <= 0) {
                                                                st.uin = self.uin;
                                                            }
                                                            if (st.uid.empty()) {
                                                                st.uid = self.uid;
                                                            }
                                                            if (st.status > 0) {
                                                                NtStore::instance().setSelfStatus(st.status);
                                                            }
                                                            p.resolve(std::move(st));
                                                            return;
                                                        }
                                                    }
                                                }
                                                p.reject(err);
                                            })) {
                                    p.reject(evRes.error());
                                }
                            });
                        },
                        [p](const std::string& errStr) mutable {
                            const auto err =
                                    makeError(ErrorCategory::General, CommonErrorCode::OperationFailed, errStr);
                            NtEventRouter::instance().cancelSelfStatus(err);
                            p.reject(err);
                        });
            });
}

auto NtEngineServiceBackend::getUserOnlineStatus(const std::int64_t userUin, const bool forceRefresh)
        -> Async::Future<Nt::UserStatusDetail> {
    if (userUin <= 0) {
        co_return unexpected(makeError(ErrorCategory::Plugin, CommonErrorCode::InvalidArgument, "Invalid userUin"));
    }
    auto uidRes = co_await resolveUid(userUin);
    if (!uidRes) {
        co_return unexpected(uidRes.error());
    }
    if (uidRes->empty()) {
        co_return unexpected(
                makeError(ErrorCategory::General, CommonErrorCode::NotFound, "Unable to resolve UID for userUin"));
    }
    co_return co_await NtSessionBridge::instance().runAsync<Nt::UserStatusDetail>(
            [userUin, uid = std::move(*uidRes), forceRefresh](
                    v8::Isolate* iso, const v8::Local<v8::Context> ctx, const Async::Promise<Nt::UserStatusDetail>& p) {
                NtEventRouter::instance().ensureServiceListenersAttached(iso, ctx);
                const auto profSvc = resolveKernelService(iso, ctx, "ProfileService");
                if (profSvc.IsEmpty()) {
                    p.reject(makeError(
                            ErrorCategory::Plugin, CommonErrorCode::InvalidState, "ProfileService unavailable"));
                    return;
                }
                if (!forceRefresh) {
                    const std::array     uids     = {uid};
                    v8::Local<v8::Value> sArgs[2] = {v8Str(iso, "CloverCore"), makeV8StringArray(iso, ctx, uids)};
                    if (const auto syncMap = callMethod(ctx, profSvc, "getStatusInfo", sArgs); syncMap) {
                        if (const auto got = lookupV8MapOrObject(iso, ctx, *syncMap, uid);
                            !got.IsEmpty() && got->IsObject()) {
                            auto parsed = parseUserStatusV8(iso, ctx, got.As<v8::Object>());
                            if (parsed.uin <= 0) {
                                parsed.uin = userUin;
                            }
                            if (parsed.uid.empty()) {
                                parsed.uid = uid;
                            }
                            p.resolve(std::move(parsed));
                            return;
                        }
                    }
                }
                auto                 waitFut = NtEventRouter::instance().awaitUserStatus(iso, ctx, uid, 2500);
                v8::Local<v8::Value> args[2] = {v8Str(iso, uid), v8::Boolean::New(iso, forceRefresh)};
                const auto           res     = callMethod(ctx, profSvc, "getStatus", args);
                if (!res) {
                    NtEventRouter::instance().cancelUserStatus(uid, res.error());
                    p.reject(res.error());
                    return;
                }
                attachV8PromiseContinuation(
                        iso,
                        ctx,
                        *res,
                        [iso, uid, userUin, waitFut = std::move(waitFut), p](const v8::Local<v8::Context> c,
                                                                             const v8::Local<v8::Value>   v) mutable {
                            if (auto ok = checkNtCallResult(iso, c, v, "getStatus"); !ok) {
                                NtEventRouter::instance().cancelUserStatus(uid, ok.error());
                                p.reject(ok.error());
                                return;
                            }
                            waitFut.then([uid, userUin, p](Expected<Nt::UserStatusDetail> evRes) mutable {
                                if (evRes) {
                                    auto st = std::move(*evRes);
                                    if (st.uin <= 0) {
                                        st.uin = userUin;
                                    }
                                    if (st.uid.empty()) {
                                        st.uid = uid;
                                    }
                                    p.resolve(std::move(st));
                                    return;
                                }
                                if (!NtSessionBridge::instance().executeOnJsThread(
                                            [uid, userUin, err = evRes.error(), p](
                                                    v8::Isolate* jsIso, const v8::Local<v8::Context> jsCtx) mutable {
                                                const auto ps = resolveKernelService(jsIso, jsCtx, "ProfileService");
                                                if (!ps.IsEmpty()) {
                                                    const std::array     uids     = {uid};
                                                    v8::Local<v8::Value> sArgs[2] = {
                                                            v8Str(jsIso, "CloverCore"),
                                                            makeV8StringArray(jsIso, jsCtx, uids),
                                                    };
                                                    if (const auto syncMap =
                                                                callMethod(jsCtx, ps, "getStatusInfo", sArgs);
                                                        syncMap) {
                                                        if (const auto got =
                                                                    lookupV8MapOrObject(jsIso, jsCtx, *syncMap, uid);
                                                            !got.IsEmpty() && got->IsObject()) {
                                                            auto st = parseUserStatusV8(
                                                                    jsIso, jsCtx, got.As<v8::Object>());
                                                            if (st.uin <= 0) {
                                                                st.uin = userUin;
                                                            }
                                                            if (st.uid.empty()) {
                                                                st.uid = uid;
                                                            }
                                                            p.resolve(std::move(st));
                                                            return;
                                                        }
                                                    }
                                                }
                                                p.reject(err);
                                            })) {
                                    p.reject(evRes.error());
                                }
                            });
                        },
                        [uid, p](const std::string& errStr) mutable {
                            const auto err =
                                    makeError(ErrorCategory::General, CommonErrorCode::OperationFailed, errStr);
                            NtEventRouter::instance().cancelUserStatus(uid, err);
                            p.reject(err);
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
                    if (const auto list = getProp(c, v.As<v8::Object>(), "statusInfos"); list->IsArray()) {
                        const auto arr = list.As<v8::Array>();
                        out.reserve(arr->Length());
                        for (std::uint32_t i = 0; i < arr->Length(); ++i) {
                            v8::Local<v8::Value> elem;
                            if (arr->Get(c, i).ToLocal(&elem) && elem->IsObject()) {
                                out.push_back(parseUserStatusV8(iso, c, elem.As<v8::Object>()));
                            }
                        }
                    }
                }
                return out;
            });
}

auto NtEngineServiceBackend::setLikeStatus(const std::int64_t userUin, const std::int32_t businessType, const bool like)
        -> Async::Future<void> {
    if (userUin <= 0) {
        return Async::Future<void>::rejected(
                makeError(ErrorCategory::Plugin, CommonErrorCode::InvalidArgument, "Invalid userUin"));
    }
    return callKernelVoid("OnlineStatusService",
                          "setLikeStatus",
                          [userUin, businessType, like](v8::Isolate*                       iso,
                                                        const v8::Local<v8::Context>       ctx,
                                                        std::vector<v8::Local<v8::Value>>& args) {
                              const auto req   = v8::Object::New(iso);
                              const auto items = v8::Array::New(iso, like ? 1 : 0);
                              if (like) {
                                  const auto item = v8::Object::New(iso);
                                  setPropInt(ctx, item, "likeType", 1);
                                  (void) items->Set(ctx, 0, item);
                              }
                              setPropInt(ctx, req, "businessType", businessType > 0 ? businessType : 1);
                              setPropStr(ctx, req, "uin", std::to_string(userUin));
                              setProp(ctx, req, "likeItems", items);
                              setPropStr(ctx, req, "isCancel", like ? "0" : "1");
                              args.emplace_back(req);
                          });
}

auto NtEngineServiceBackend::getUserAvatarPath(const std::int64_t userUin,
                                               const std::int32_t size,
                                               const bool         forceDownload) -> Async::Future<std::string> {
    if (userUin <= 0) {
        co_return unexpected(makeError(ErrorCategory::Plugin, CommonErrorCode::InvalidArgument, "Invalid userUin"));
    }
    auto              uidRes = co_await resolveUid(userUin);
    const std::string uid    = uidRes ? std::move(*uidRes) : std::string{};

    co_return co_await NtSessionBridge::instance().runAsync<std::string>([userUin, uid, size, forceDownload](
                                                                                 v8::Isolate*                       iso,
                                                                                 const v8::Local<v8::Context>       ctx,
                                                                                 const Async::Promise<std::string>& p) {
        const auto avSvc = resolveKernelService(iso, ctx, "AvatarService");
        if (avSvc.IsEmpty()) {
            p.reject(makeError(ErrorCategory::Plugin, CommonErrorCode::InvalidState, "AvatarService unavailable"));
            return;
        }
        const int  szEnum = mapAvatarSizeEnum(size);
        const auto uinStr = std::to_string(userUin);

        auto queryAvatarPath = [&](const v8::Local<v8::Context> c, const v8::Local<v8::Object> svc) -> std::string {
            if (!uid.empty()) {
                v8::Local<v8::Value> gArgs[2] = {v8Str(iso, uid), v8::Integer::New(iso, szEnum)};
                if (const auto r = callMethod(c, svc, "getAvatarPath", gArgs); r && (*r)->IsString()) {
                    if (auto s = toUtf8(iso, *r); !s.empty()) {
                        return s;
                    }
                }
            }
            v8::Local<v8::Value> uArgs[2] = {v8Str(iso, uinStr), v8::Integer::New(iso, szEnum)};
            if (const auto r = callMethod(c, svc, "getAvatarPathByUin", uArgs); r && (*r)->IsString()) {
                return toUtf8(iso, *r);
            }
            return {};
        };

        auto curPath = queryAvatarPath(ctx, avSvc);
        if (!forceDownload && fileExistsUtf8(curPath)) {
            p.resolve(std::move(curPath));
            return;
        }

        v8::Local<v8::Value> fArgs[2] = {
                v8Str(iso, !uid.empty() ? uid : uinStr),
                v8::Integer::New(iso, szEnum),
        };
        const auto dlMethod = !uid.empty() ? "forceDownloadAvatar" : "forceDownloadAvatarByUin";
        const auto dlRes    = callMethod(ctx, avSvc, dlMethod, fArgs);
        if (!dlRes) {
            if (!curPath.empty() && fileExistsUtf8(curPath)) {
                p.resolve(std::move(curPath));
            } else {
                p.reject(dlRes.error());
            }
            return;
        }
        attachV8PromiseContinuation(
                iso,
                ctx,
                *dlRes,
                [iso, uid, uinStr, szEnum, dlMethod, curPath = std::move(curPath), p](
                        const v8::Local<v8::Context> c, const v8::Local<v8::Value> v) mutable {
                    const auto resCode = v->IsObject() ? toInt32(c, getProp(c, v.As<v8::Object>(), "result"), 0) : 0;
                    if (resCode != 2008000) {
                        if (auto ok = checkNtCallResult(iso, c, v, dlMethod); !ok) {
                            p.reject(ok.error());
                            return;
                        }
                    }
                    if (const auto svc = resolveKernelService(iso, c, "AvatarService"); !svc.IsEmpty()) {
                        if (!uid.empty()) {
                            v8::Local<v8::Value> gArgs[2] = {v8Str(iso, uid), v8::Integer::New(iso, szEnum)};
                            if (const auto r = callMethod(c, svc, "getAvatarPath", gArgs); r && (*r)->IsString()) {
                                if (auto s = toUtf8(iso, *r); !s.empty()) {
                                    curPath = std::move(s);
                                }
                            }
                        }
                        if (curPath.empty()) {
                            v8::Local<v8::Value> uArgs[2] = {v8Str(iso, uinStr), v8::Integer::New(iso, szEnum)};
                            if (const auto r = callMethod(c, svc, "getAvatarPathByUin", uArgs); r && (*r)->IsString()) {
                                curPath = toUtf8(iso, *r);
                            }
                        }
                    }
                    p.resolve(std::move(curPath));
                },
                [p](const std::string& err) mutable {
                    p.reject(makeError(ErrorCategory::General, CommonErrorCode::OperationFailed, err));
                });
    });
}

auto NtEngineServiceBackend::getGroupAvatarPath(const std::int64_t groupId,
                                                const std::int32_t size,
                                                const bool         forceDownload) -> Async::Future<std::string> {
    if (groupId <= 0) {
        return Async::Future<std::string>::rejected(
                makeError(ErrorCategory::Plugin, CommonErrorCode::InvalidArgument, "Invalid groupId"));
    }
    return NtSessionBridge::instance().runAsync<std::string>([groupId, size, forceDownload](
                                                                     v8::Isolate*                       iso,
                                                                     const v8::Local<v8::Context>       ctx,
                                                                     const Async::Promise<std::string>& p) {
        const auto avSvc = resolveKernelService(iso, ctx, "AvatarService");
        if (avSvc.IsEmpty()) {
            p.reject(makeError(ErrorCategory::Plugin, CommonErrorCode::InvalidState, "AvatarService unavailable"));
            return;
        }
        const auto grpCode = std::to_string(groupId);
        const int  szEnum  = mapAvatarSizeEnum(size);

        v8::Local<v8::Value> gArgs[2] = {v8Str(iso, grpCode), v8::Integer::New(iso, szEnum)};
        std::string          curPath;
        if (const auto r = callMethod(ctx, avSvc, "getGroupAvatarPath", gArgs); r && (*r)->IsString()) {
            curPath = toUtf8(iso, *r);
        }
        if (!forceDownload && fileExistsUtf8(curPath)) {
            p.resolve(std::move(curPath));
            return;
        }

        v8::Local<v8::Value> fArgs[2] = {v8Str(iso, grpCode), v8::Integer::New(iso, szEnum)};
        const auto           dlRes    = callMethod(ctx, avSvc, "forceDownloadGroupAvatar", fArgs);
        if (!dlRes) {
            if (!curPath.empty() && fileExistsUtf8(curPath)) {
                p.resolve(std::move(curPath));
            } else {
                p.reject(dlRes.error());
            }
            return;
        }
        attachV8PromiseContinuation(
                iso,
                ctx,
                *dlRes,
                [iso, grpCode, szEnum, curPath = std::move(curPath), p](const v8::Local<v8::Context> c,
                                                                        const v8::Local<v8::Value>   v) mutable {
                    const auto resCode = v->IsObject() ? toInt32(c, getProp(c, v.As<v8::Object>(), "result"), 0) : 0;
                    if (resCode != 2008000) {
                        if (auto ok = checkNtCallResult(iso, c, v, "forceDownloadGroupAvatar"); !ok) {
                            p.reject(ok.error());
                            return;
                        }
                    }
                    if (const auto svc = resolveKernelService(iso, c, "AvatarService"); !svc.IsEmpty()) {
                        v8::Local<v8::Value> qArgs[2] = {v8Str(iso, grpCode), v8::Integer::New(iso, szEnum)};
                        if (const auto r = callMethod(c, svc, "getGroupAvatarPath", qArgs); r && (*r)->IsString()) {
                            if (auto s = toUtf8(iso, *r); !s.empty()) {
                                curPath = std::move(s);
                            }
                        }
                    }
                    p.resolve(std::move(curPath));
                },
                [p](const std::string& err) mutable {
                    p.reject(makeError(ErrorCategory::General, CommonErrorCode::OperationFailed, err));
                });
    });
}

} // namespace CloverNT::Core::NtEngine
