#include <CloverNT/Core/Bindings/Nt/AuthBinding.hpp>

#include <utility>

namespace CloverNT::Core::Bindings {

auto NtAuthApi::getSelfInfo() const -> Alka::Promise<Nt::AccountInfo> {
    return FutureToJsPromise(Nt::Client().auth().getSelfInfo());
}

auto NtAuthApi::getLoginState() const -> Alka::Promise<Nt::LoginStateInfo> {
    return FutureToJsPromise(Nt::Client().auth().getLoginState());
}

bool NtAuthApi::isOnline() const {
    return Nt::Client().auth().isOnline();
}

auto NtAuthApi::fetchQrCode() const -> Alka::Promise<Nt::QrCodeInfo> {
    return FutureToJsPromise(Nt::Client().auth().fetchQrCode());
}

auto NtAuthApi::startQrPolling() const -> Alka::Promise<> {
    return FutureToJsPromise(Nt::Client().auth().startQrPolling());
}

auto NtAuthApi::abortQrPolling() const -> Alka::Promise<> {
    return FutureToJsPromise(Nt::Client().auth().abortQrPolling());
}

auto NtAuthApi::cancelQrLogin() const -> Alka::Promise<> {
    return FutureToJsPromise(Nt::Client().auth().cancelQrLogin());
}

auto NtAuthApi::loginWithPassword(const UinParam uin, std::string passwordMd5Hex) const -> Alka::Promise<> {
    return FutureToJsPromise(Nt::Client().auth().loginWithPassword(uin.value, std::move(passwordMd5Hex)));
}

auto NtAuthApi::quickLogin(const UinParam uin) const -> Alka::Promise<> {
    return FutureToJsPromise(Nt::Client().auth().quickLogin(uin.value));
}

auto NtAuthApi::getQuickLoginList() const -> Alka::Promise<std::vector<Nt::QuickLoginAccount>> {
    return FutureToJsPromise(Nt::Client().auth().getQuickLoginList());
}

auto NtAuthApi::deleteLoginAccount(const UinParam uin) const -> Alka::Promise<> {
    return FutureToJsPromise(Nt::Client().auth().deleteLoginAccount(uin.value));
}

auto NtAuthApi::resetLoginInfo() const -> Alka::Promise<> {
    return FutureToJsPromise(Nt::Client().auth().resetLoginInfo());
}

auto NtAuthApi::submitSmsCode(std::string code) const -> Alka::Promise<> {
    return FutureToJsPromise(Nt::Client().auth().submitSmsCode(std::move(code)));
}

auto NtAuthApi::getMachineGuid() const -> Alka::Promise<std::string> {
    return FutureToJsPromise(Nt::Client().auth().getMachineGuid());
}

auto NtAuthApi::setAutoLogin(const bool enable) const -> Alka::Promise<> {
    return FutureToJsPromise(Nt::Client().auth().setAutoLogin(enable));
}

auto NtAuthApi::logout() const -> Alka::Promise<> {
    return FutureToJsPromise(Nt::Client().auth().logout());
}

auto NtAuthApi::getClientKey() const -> Alka::Promise<Nt::ClientKeyInfo> {
    return FutureToJsPromise(Nt::Client().auth().getClientKey());
}

auto NtAuthApi::getWebCredentials(std::optional<std::string> domain) const -> Alka::Promise<Nt::WebCredentials> {
    return FutureToJsPromise(Nt::Client().auth().getWebCredentials(domain.value_or("qun.qq.com")));
}

auto NtAuthApi::getCookies(std::optional<std::string> domain) const -> Alka::Promise<std::string> {
    return FutureToJsPromise(Nt::Client().auth().getCookies(domain.value_or("qun.qq.com")));
}

auto NtAuthApi::getCsrfToken(std::optional<std::string> domain) const -> Alka::Promise<std::int64_t> {
    return FutureToJsPromise(Nt::Client().auth().getCsrfToken(domain.value_or("qun.qq.com")));
}

auto NtAuthApi::getSkey() const -> Alka::Promise<std::string> {
    return FutureToJsPromise(Nt::Client().auth().getSkey());
}

auto NtAuthApi::getPskey(std::string domain) const -> Alka::Promise<std::string> {
    return FutureToJsPromise(Nt::Client().auth().getPskey(std::move(domain)));
}

auto NtTicketApi::forceFetchClientKey() const -> Alka::Promise<Nt::ClientKeyInfo> {
    return FutureToJsPromise(Nt::Client().ticket().forceFetchClientKey());
}

auto NtTicketApi::getPskey(std::optional<std::string> domain) const -> Alka::Promise<std::string> {
    return FutureToJsPromise(Nt::Client().ticket().getPskey(domain.value_or("qun.qq.com")));
}

auto NtTicketApi::getPskeys(std::vector<std::string> domains) const
        -> Alka::Promise<std::map<std::string, std::string>> {
    return FutureToJsPromise(Nt::Client().ticket().getPskeys(std::move(domains)));
}

auto NtTicketApi::getPt4Token(std::optional<std::string> domain) const -> Alka::Promise<std::string> {
    return FutureToJsPromise(Nt::Client().ticket().getPt4Token(domain.value_or("qun.qq.com")));
}

auto NtTicketApi::getOpenId(const UinParam appId, std::optional<std::string> appIdToken) const
        -> Alka::Promise<std::string> {
    return FutureToJsPromise(Nt::Client().ticket().getOpenId(appId.value, appIdToken.value_or("")));
}

auto NtTicketApi::getThirdPartySig(const std::int32_t sigType, const UinParam appId) const
        -> Alka::Promise<std::string> {
    return FutureToJsPromise(Nt::Client().ticket().getThirdPartySig(sigType, appId.value));
}

auto NtTicketApi::getWebCredentials(std::optional<std::string> domain) const -> Alka::Promise<Nt::WebCredentials> {
    return FutureToJsPromise(Nt::Client().ticket().getWebCredentials(domain.value_or("qun.qq.com")));
}

auto NtTicketApi::getCookies(std::optional<std::string> domain) const -> Alka::Promise<std::string> {
    return FutureToJsPromise(Nt::Client().ticket().getCookies(domain.value_or("qun.qq.com")));
}

auto NtTicketApi::getCsrfToken(std::optional<std::string> domain) const -> Alka::Promise<std::int64_t> {
    return FutureToJsPromise(Nt::Client().ticket().getCsrfToken(domain.value_or("qun.qq.com")));
}

} // namespace CloverNT::Core::Bindings
