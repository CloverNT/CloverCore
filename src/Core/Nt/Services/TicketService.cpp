#include <CloverNT/API/HostEnv.hpp>
#include <CloverNT/Core/Nt/Protocol/MediaInspector.hpp>
#include <CloverNT/Core/Nt/Protocol/OidbClient.hpp>
#include <CloverNT/Core/Nt/Session/NtKernelDispatcher.hpp>
#include <CloverNT/Core/Nt/Store/NtStore.hpp>
#include <CloverNT/Nt/Services/NtClient.hpp>
#include <CloverNT/Nt/Services/TicketService.hpp>

#include <algorithm>
#include <array>
#include <charconv>
#include <climits>
#include <format>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace CloverNT::Nt {

using namespace Core::Nt;

namespace {

    [[nodiscard]] auto FormatUinForQqCookies(const std::int64_t uin) -> std::string {
        if (uin <= 0) {
            return {};
        }
        const auto s = std::to_string(uin);
        if (s.size() < 10) {
            return "o" + std::string(10 - s.size(), '0') + s;
        }
        return "o" + s;
    }

    [[nodiscard]] auto DecodeSigBytesOrHex(const std::span<const std::uint8_t> bytes) -> std::string {
        if (bytes.empty()) {
            return {};
        }
        const bool allPrintableAscii =
                std::ranges::all_of(bytes, [](const std::uint8_t b) { return b >= 0x21U && b <= 0x7EU; });
        if (allPrintableAscii) {
            return std::string{reinterpret_cast<const char*>(bytes.data()), bytes.size()};
        }
        return BytesToHex(bytes);
    }

} // namespace

auto TicketService::forceFetchClientKey() const -> Async::Future<ClientKeyInfo> {
    return CallKernel<ClientKeyInfo>(
            "TicketService",
            "forceFetchClientKey",
            [](v8::Isolate* iso, v8::Local<v8::Context>, std::vector<v8::Local<v8::Value>>& args) {
                args.emplace_back(V8Str(iso, ""));
            },
            [](v8::Isolate* iso, const v8::Local<v8::Context> c, const v8::Local<v8::Value> v) {
                ClientKeyInfo out{};
                if (v->IsObject()) {
                    const auto o   = v.As<v8::Object>();
                    out.clientKey  = ToUtf8(iso, GetProperty(c, o, "clientKey"));
                    out.expireTime = ToInt64(c, GetProperty(c, o, "expireTime"));
                }
                return out;
            });
}

auto TicketService::getPskey(std::string domain) const -> Async::Future<std::string> {
    if (domain.empty()) {
        co_return Unexpected(
                MakeError(ErrorCategory::Plugin, CommonErrorCode::InvalidArgument, "domain cannot be empty"));
    }
    auto mapRes = co_await getPskeys({domain});
    if (!mapRes) {
        co_return Unexpected(mapRes.error());
    }
    if (const auto it = mapRes->find(domain); it != mapRes->end()) {
        co_return it->second;
    }
    co_return std::string{};
}

auto TicketService::getPskeys(std::vector<std::string> domains) const
        -> Async::Future<std::map<std::string, std::string>> {
    if (domains.empty()) {
        return Async::Future<std::map<std::string, std::string>>::resolved({});
    }
    return CallKernel<std::map<std::string, std::string>>(
            "TipOffService",
            "getPskey",
            [domains = std::move(domains)](
                    v8::Isolate* iso, const v8::Local<v8::Context> ctx, std::vector<v8::Local<v8::Value>>& args) {
                args.emplace_back(MakeV8StringArray(iso, ctx, domains));
                args.emplace_back(v8::Boolean::New(iso, true));
            },
            [](v8::Isolate* iso, const v8::Local<v8::Context> c, const v8::Local<v8::Value> v) {
                std::map<std::string, std::string> out;
                if (v->IsObject()) {
                    const auto mapVal = GetProperty(c, v.As<v8::Object>(), "domainPskeyMap");
                    ForEachV8MapOrObject(iso, c, mapVal, [&](std::string k, const v8::Local<v8::Value> val) {
                        if (!k.empty()) {
                            out[std::move(k)] = ToUtf8(iso, val);
                        }
                    });
                }
                return out;
            });
}

auto TicketService::getPt4Token(std::string domain) const -> Async::Future<std::string> {
    if (domain.empty()) {
        co_return Unexpected(
                MakeError(ErrorCategory::Plugin, CommonErrorCode::InvalidArgument, "domain cannot be empty"));
    }
    auto self = NtStore::instance().getSelfAccount();
    if (self.uin <= 0) {
        auto selfRes = co_await Client().auth().getSelfInfo();
        if (!selfRes) {
            co_return Unexpected(selfRes.error());
        }
        self = *selfRes;
    }
    const auto   env = Host::GetEnvironment();
    std::int64_t aid = 537328836;
    if (!env.appId.empty()) {
        std::int64_t parsed = 0;
        if (const auto [ptr, ec] = std::from_chars(env.appId.data(), env.appId.data() + env.appId.size(), parsed);
            ec == std::errc{} && ptr == env.appId.data() + env.appId.size() && parsed > 0) {
            aid = parsed;
        }
    }
    co_return co_await CallKernel<std::string>(
            "ThirdPartySigService",
            "getPT4tokenByUin",
            [uin = self.uin, aid, domain](
                    v8::Isolate* iso, const v8::Local<v8::Context> ctx, std::vector<v8::Local<v8::Value>>& args) {
                const std::array doms = {domain};
                args.emplace_back(V8Str(iso, std::to_string(uin)));
                args.emplace_back(v8::Number::New(iso, static_cast<double>(aid)));
                args.emplace_back(MakeV8StringArray(iso, ctx, doms));
            },
            [domain](v8::Isolate* iso, const v8::Local<v8::Context> c, const v8::Local<v8::Value> v) {
                if (!v->IsObject()) {
                    return std::string{};
                }
                const auto pt4Outer = GetProperty(c, v.As<v8::Object>(), "pt4tokens");
                if (pt4Outer.IsEmpty() || !pt4Outer->IsObject()) {
                    return std::string{};
                }
                const auto arrVal = GetProperty(c, pt4Outer.As<v8::Object>(), "pt4tokens");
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
                    if (const auto domStr = ToUtf8(iso, GetProperty(c, entry, "domain"));
                        !domStr.empty() && domStr != domain && arr->Length() > 1) {
                        continue;
                    }
                    if (const auto sigVal = GetProperty(c, entry, "sig"); sigVal->IsArrayBufferView()) {
                        return DecodeSigBytesOrHex(ExtractV8Bytes(sigVal));
                    }
                }
                return std::string{};
            });
}

auto TicketService::getOpenId(const std::int64_t appId, std::string appIdToken) const -> Async::Future<std::string> {
    auto self = NtStore::instance().getSelfAccount();
    if (self.uin <= 0) {
        auto selfRes = co_await Client().auth().getSelfInfo();
        if (!selfRes) {
            co_return Unexpected(selfRes.error());
        }
        self = *selfRes;
    }
    co_return co_await CallKernel<std::string>(
            "ThirdPartySigService",
            "getOpenIDByUin",
            [uin = self.uin, appId, token = std::move(appIdToken)](
                    v8::Isolate* iso, v8::Local<v8::Context>, std::vector<v8::Local<v8::Value>>& args) {
                args.emplace_back(V8Str(iso, std::to_string(uin)));
                args.emplace_back(v8::Number::New(iso, static_cast<double>(appId)));
                args.emplace_back(V8Str(iso, token));
            },
            [](v8::Isolate*, const v8::Local<v8::Context> c, const v8::Local<v8::Value> v) {
                if (!v->IsObject()) {
                    return std::string{};
                }
                const auto outer = GetProperty(c, v.As<v8::Object>(), "openidInfo");
                if (outer.IsEmpty() || !outer->IsObject()) {
                    return std::string{};
                }
                const auto inner = GetProperty(c, outer.As<v8::Object>(), "openidInfo");
                if (inner.IsEmpty() || !inner->IsObject()) {
                    return std::string{};
                }
                const auto openidVal = GetProperty(c, inner.As<v8::Object>(), "openid");
                if (openidVal->IsArrayBufferView()) {
                    return BytesToHex(ExtractV8Bytes(openidVal), true);
                }
                return std::string{};
            });
}

auto TicketService::getThirdPartySig(const std::int32_t sigType, const std::int64_t appId) const
        -> Async::Future<std::string> {
    if (appId <= 0 || appId > std::numeric_limits<std::int32_t>::max()) {
        co_return Unexpected(
                MakeError(ErrorCategory::Plugin, CommonErrorCode::InvalidArgument, "appId must be a positive int32"));
    }
    if (sigType < 0 || sigType > 4) {
        co_return Unexpected(
                MakeError(ErrorCategory::Plugin, CommonErrorCode::InvalidArgument, "sigType must be in range [0, 4]"));
    }
    std::int32_t clientBid = 537328836;
    if (const auto envAppId = Host::GetEnvironment().appId; !envAppId.empty()) {
        std::int32_t parsed = 0;
        if (const auto [ptr, ec] = std::from_chars(envAppId.data(), envAppId.data() + envAppId.size(), parsed);
            ec == std::errc{} && ptr == envAppId.data() + envAppId.size() && parsed > 0) {
            clientBid = parsed;
        }
    }
    std::string guidStr;
    if (auto guidRes = co_await Client().auth().getMachineGuid(); guidRes) {
        guidStr = std::move(*guidRes);
    }
    co_return co_await Protocol::QueryThirdPartySig(sigType, appId, clientBid, std::move(guidStr));
}

auto TicketService::getWebCredentials(std::string domain) const -> Async::Future<WebCredentials> {
    if (domain.empty()) {
        domain = "qun.qq.com";
    }
    auto self = NtStore::instance().getSelfAccount();
    if (self.uin <= 0) {
        auto selfRes = co_await Client().auth().getSelfInfo();
        if (!selfRes) {
            co_return Unexpected(selfRes.error());
        }
        self = *selfRes;
    }
    auto pskeyRes = co_await getPskey(domain);
    if (!pskeyRes) {
        co_return Unexpected(pskeyRes.error());
    }
    std::string pskeyVal = std::move(*pskeyRes);
    std::string skeyVal;
    if (auto skeyRes = co_await Client().auth().getSkey(); skeyRes && !skeyRes->empty()) {
        skeyVal = std::move(*skeyRes);
    }
    if (pskeyVal.empty() && skeyVal.empty()) {
        co_return Unexpected(MakeError(
                ErrorCategory::General, CommonErrorCode::OperationFailed, "Empty p_skey and skey for " + domain));
    }
    const auto bkn       = ComputeBkn(!pskeyVal.empty() ? pskeyVal : skeyVal);
    const auto uinCookie = FormatUinForQqCookies(self.uin);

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

    co_return WebCredentials{
            .uin     = std::to_string(self.uin),
            .domain  = std::move(domain),
            .skey    = std::move(skeyVal),
            .pskey   = std::move(pskeyVal),
            .bkn     = bkn,
            .cookies = std::move(cookies),
    };
}

auto TicketService::getCookies(std::string domain) const -> Async::Future<std::string> {
    auto creds = co_await getWebCredentials(std::move(domain));
    if (!creds) {
        co_return Unexpected(creds.error());
    }
    co_return std::move(creds->cookies);
}

auto TicketService::getCsrfToken(std::string domain) const -> Async::Future<std::int64_t> {
    auto creds = co_await getWebCredentials(std::move(domain));
    if (!creds) {
        co_return Unexpected(creds.error());
    }
    co_return creds->bkn;
}

} // namespace CloverNT::Nt
