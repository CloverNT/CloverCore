#pragma once

#include <CloverNT/Core/Bindings/Nt/CommonBinding.hpp>

#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <vector>

namespace CloverNT::Core::Modules::bridge {

class NtAuthApi : public Alka::Trackable {
public:
    NtAuthApi() = default;

    [[nodiscard]] auto getSelfInfo() const -> Alka::Promise<Nt::AccountInfo>;
    [[nodiscard]] auto getLoginState() const -> Alka::Promise<Nt::LoginStateInfo>;
    [[nodiscard]] bool isOnline() const;

    [[nodiscard]] auto fetchQrCode() const -> Alka::Promise<Nt::QrCodeInfo>;
    [[nodiscard]] auto startQrPolling() const -> Alka::Promise<>;
    [[nodiscard]] auto abortQrPolling() const -> Alka::Promise<>;
    [[nodiscard]] auto cancelQrLogin() const -> Alka::Promise<>;
    [[nodiscard]] auto loginWithPassword(UinParam uin, std::string passwordMd5Hex) const -> Alka::Promise<>;
    [[nodiscard]] auto quickLogin(UinParam uin) const -> Alka::Promise<>;
    [[nodiscard]] auto getQuickLoginList() const -> Alka::Promise<std::vector<Nt::QuickLoginAccount>>;
    [[nodiscard]] auto deleteLoginAccount(UinParam uin) const -> Alka::Promise<>;
    [[nodiscard]] auto resetLoginInfo() const -> Alka::Promise<>;
    [[nodiscard]] auto submitSmsCode(std::string code) const -> Alka::Promise<>;
    [[nodiscard]] auto getMachineGuid() const -> Alka::Promise<std::string>;
    [[nodiscard]] auto setAutoLogin(bool enable) const -> Alka::Promise<>;
    [[nodiscard]] auto logout() const -> Alka::Promise<>;

    [[nodiscard]] auto getClientKey() const -> Alka::Promise<Nt::ClientKeyInfo>;
    [[nodiscard]] auto getWebCredentials(std::optional<std::string> domain) const -> Alka::Promise<Nt::WebCredentials>;
    [[nodiscard]] auto getCookies(std::optional<std::string> domain) const -> Alka::Promise<std::string>;
    [[nodiscard]] auto getCsrfToken(std::optional<std::string> domain) const -> Alka::Promise<std::int64_t>;
    [[nodiscard]] auto getSkey() const -> Alka::Promise<std::string>;
    [[nodiscard]] auto getPskey(std::string domain) const -> Alka::Promise<std::string>;
};

class NtTicketApi : public Alka::Trackable {
public:
    NtTicketApi() = default;

    [[nodiscard]] auto forceFetchClientKey() const -> Alka::Promise<Nt::ClientKeyInfo>;
    [[nodiscard]] auto getPskey(std::optional<std::string> domain) const -> Alka::Promise<std::string>;
    [[nodiscard]] auto getPskeys(std::vector<std::string> domains) const
            -> Alka::Promise<std::map<std::string, std::string>>;
    [[nodiscard]] auto getPt4Token(std::optional<std::string> domain) const -> Alka::Promise<std::string>;
    [[nodiscard]] auto getOpenId(UinParam appId, std::optional<std::string> appIdToken) const
            -> Alka::Promise<std::string>;
    [[nodiscard]] auto getThirdPartySig(std::int32_t sigType, UinParam appId) const -> Alka::Promise<std::string>;
    [[nodiscard]] auto getWebCredentials(std::optional<std::string> domain) const -> Alka::Promise<Nt::WebCredentials>;
    [[nodiscard]] auto getCookies(std::optional<std::string> domain) const -> Alka::Promise<std::string>;
    [[nodiscard]] auto getCsrfToken(std::optional<std::string> domain) const -> Alka::Promise<std::int64_t>;
};

} // namespace CloverNT::Core::Modules::bridge

template <>
struct Alka::Bind<CloverNT::Core::Modules::bridge::NtAuthApi>
    : Class<CloverNT::Core::Modules::bridge::NtAuthApi, "NtAuthApi"> {
    using A                   = CloverNT::Core::Modules::bridge::NtAuthApi;
    static constexpr auto doc = "QQNT authentication, login, and web credentials service.";
    static constexpr auto members =
            Alka::members(Alka::method<&A::getSelfInfo>(),
                          Alka::method<&A::getLoginState>(),
                          Alka::method<&A::isOnline>(),
                          Alka::method<&A::fetchQrCode>(),
                          Alka::method<&A::startQrPolling>(),
                          Alka::method<&A::abortQrPolling>(),
                          Alka::method<&A::cancelQrLogin>(),
                          Alka::method<&A::loginWithPassword>(arg("uin"), arg("passwordMd5Hex")),
                          Alka::method<&A::quickLogin>(arg("uin")),
                          Alka::method<&A::getQuickLoginList>(),
                          Alka::method<&A::deleteLoginAccount>(arg("uin")),
                          Alka::method<&A::resetLoginInfo>(),
                          Alka::method<&A::submitSmsCode>(arg("code")),
                          Alka::method<&A::getMachineGuid>(),
                          Alka::method<&A::setAutoLogin>(arg("enable")),
                          Alka::method<&A::logout>(),
                          Alka::method<&A::getClientKey>(),
                          Alka::method<&A::getWebCredentials>(arg("domain")),
                          Alka::method<&A::getCookies>(arg("domain")),
                          Alka::method<&A::getCsrfToken>(arg("domain")),
                          Alka::method<&A::getSkey>(),
                          Alka::method<&A::getPskey>(arg("domain")));
};

template <>
struct Alka::Bind<CloverNT::Core::Modules::bridge::NtTicketApi>
    : Class<CloverNT::Core::Modules::bridge::NtTicketApi, "NtTicketApi"> {
    using T                       = CloverNT::Core::Modules::bridge::NtTicketApi;
    static constexpr auto doc     = "QQNT ticket, pskey, pt4token, openid, and third-party signature service.";
    static constexpr auto members = Alka::members(Alka::method<&T::forceFetchClientKey>(),
                                                  Alka::method<&T::getPskey>(arg("domain")),
                                                  Alka::method<&T::getPskeys>(arg("domains")),
                                                  Alka::method<&T::getPt4Token>(arg("domain")),
                                                  Alka::method<&T::getOpenId>(arg("appId"), arg("appIdToken")),
                                                  Alka::method<&T::getThirdPartySig>(arg("sigType"), arg("appId")),
                                                  Alka::method<&T::getWebCredentials>(arg("domain")),
                                                  Alka::method<&T::getCookies>(arg("domain")),
                                                  Alka::method<&T::getCsrfToken>(arg("domain")));
};
