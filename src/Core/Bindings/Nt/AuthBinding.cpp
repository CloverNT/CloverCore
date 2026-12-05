#include <CloverNT/Core/Bindings/Nt/AuthBinding.hpp>

#include <utility>

namespace CloverNT::Core::Modules::bridge {

auto NtAuthApi::getSelfInfo() const -> Alka::Promise<Nt::AccountInfo> {
    return futureToJsPromise(Nt::client().auth().getSelfInfo());
}

auto NtAuthApi::getLoginState() const -> Alka::Promise<Nt::LoginStateInfo> {
    return futureToJsPromise(Nt::client().auth().getLoginState());
}

bool NtAuthApi::isOnline() const {
    return Nt::client().auth().isOnline();
}

auto NtAuthApi::fetchQrCode() const -> Alka::Promise<Nt::QrCodeInfo> {
    return futureToJsPromise(Nt::client().auth().fetchQrCode());
}

auto NtAuthApi::startQrPolling() const -> Alka::Promise<void> {
    return futureToJsPromise(Nt::client().auth().startQrPolling());
}

auto NtAuthApi::abortQrPolling() const -> Alka::Promise<void> {
    return futureToJsPromise(Nt::client().auth().abortQrPolling());
}

auto NtAuthApi::cancelQrLogin() const -> Alka::Promise<void> {
    return futureToJsPromise(Nt::client().auth().cancelQrLogin());
}

auto NtAuthApi::loginWithPassword(const UinParam uin, std::string passwordMd5Hex) const -> Alka::Promise<void> {
    return futureToJsPromise(Nt::client().auth().loginWithPassword(uin.value, std::move(passwordMd5Hex)));
}

auto NtAuthApi::quickLogin(const UinParam uin) const -> Alka::Promise<void> {
    return futureToJsPromise(Nt::client().auth().quickLogin(uin.value));
}

auto NtAuthApi::getQuickLoginList() const -> Alka::Promise<std::vector<Nt::QuickLoginAccount>> {
    return futureToJsPromise(Nt::client().auth().getQuickLoginList());
}

auto NtAuthApi::deleteLoginAccount(const UinParam uin) const -> Alka::Promise<void> {
    return futureToJsPromise(Nt::client().auth().deleteLoginAccount(uin.value));
}

auto NtAuthApi::resetLoginInfo() const -> Alka::Promise<void> {
    return futureToJsPromise(Nt::client().auth().resetLoginInfo());
}

auto NtAuthApi::submitSmsCode(std::string code) const -> Alka::Promise<void> {
    return futureToJsPromise(Nt::client().auth().submitSmsCode(std::move(code)));
}

auto NtAuthApi::getMachineGuid() const -> Alka::Promise<std::string> {
    return futureToJsPromise(Nt::client().auth().getMachineGuid());
}

auto NtAuthApi::setAutoLogin(const bool enable) const -> Alka::Promise<void> {
    return futureToJsPromise(Nt::client().auth().setAutoLogin(enable));
}

auto NtAuthApi::logout() const -> Alka::Promise<void> {
    return futureToJsPromise(Nt::client().auth().logout());
}

auto NtAuthApi::getClientKey() const -> Alka::Promise<Nt::ClientKeyInfo> {
    return futureToJsPromise(Nt::client().auth().getClientKey());
}

auto NtAuthApi::getWebCredentials(std::optional<std::string> domain) const -> Alka::Promise<Nt::WebCredentials> {
    return futureToJsPromise(Nt::client().auth().getWebCredentials(domain.value_or("qun.qq.com")));
}

auto NtAuthApi::getCookies(std::optional<std::string> domain) const -> Alka::Promise<std::string> {
    return futureToJsPromise(Nt::client().auth().getCookies(domain.value_or("qun.qq.com")));
}

auto NtAuthApi::getCsrfToken(std::optional<std::string> domain) const -> Alka::Promise<std::int64_t> {
    return futureToJsPromise(Nt::client().auth().getCsrfToken(domain.value_or("qun.qq.com")));
}

auto NtAuthApi::getSkey() const -> Alka::Promise<std::string> {
    return futureToJsPromise(Nt::client().auth().getSkey());
}

auto NtAuthApi::getPskey(std::string domain) const -> Alka::Promise<std::string> {
    return futureToJsPromise(Nt::client().auth().getPskey(std::move(domain)));
}

auto NtTicketApi::forceFetchClientKey() const -> Alka::Promise<Nt::ClientKeyInfo> {
    return futureToJsPromise(Nt::client().ticket().forceFetchClientKey());
}

auto NtTicketApi::getPskey(std::optional<std::string> domain) const -> Alka::Promise<std::string> {
    return futureToJsPromise(Nt::client().ticket().getPskey(domain.value_or("qun.qq.com")));
}

auto NtTicketApi::getPskeys(std::vector<std::string> domains) const
        -> Alka::Promise<std::map<std::string, std::string>> {
    return futureToJsPromise(Nt::client().ticket().getPskeys(std::move(domains)));
}

auto NtTicketApi::getPt4Token(std::optional<std::string> domain) const -> Alka::Promise<std::string> {
    return futureToJsPromise(Nt::client().ticket().getPt4Token(domain.value_or("qun.qq.com")));
}

auto NtTicketApi::getOpenId(const UinParam appId, std::optional<std::string> appIdToken) const
        -> Alka::Promise<std::string> {
    return futureToJsPromise(Nt::client().ticket().getOpenId(appId.value, appIdToken.value_or("")));
}

auto NtTicketApi::getThirdPartySig(const std::int32_t sigType, const UinParam appId) const
        -> Alka::Promise<std::string> {
    return futureToJsPromise(Nt::client().ticket().getThirdPartySig(sigType, appId.value));
}

auto NtTicketApi::getWebCredentials(std::optional<std::string> domain) const -> Alka::Promise<Nt::WebCredentials> {
    return futureToJsPromise(Nt::client().ticket().getWebCredentials(domain.value_or("qun.qq.com")));
}

auto NtTicketApi::getCookies(std::optional<std::string> domain) const -> Alka::Promise<std::string> {
    return futureToJsPromise(Nt::client().ticket().getCookies(domain.value_or("qun.qq.com")));
}

auto NtTicketApi::getCsrfToken(std::optional<std::string> domain) const -> Alka::Promise<std::int64_t> {
    return futureToJsPromise(Nt::client().ticket().getCsrfToken(domain.value_or("qun.qq.com")));
}

} // namespace CloverNT::Core::Modules::bridge
