#pragma once

#include <CloverNT/API/Future.hpp>
#include <CloverNT/API/Macros.hpp>
#include <CloverNT/Nt/Types/AuthTypes.hpp>
#include <CloverNT/Nt/Types/TicketTypes.hpp>

#include <cstdint>
#include <string>
#include <vector>

namespace CloverNT::Nt {

class CloverNT_API AuthService {
public:
    [[nodiscard]] auto getSelfInfo() const -> Async::Future<AccountInfo>;
    [[nodiscard]] auto getLoginState() const -> Async::Future<LoginStateInfo>;
    [[nodiscard]] bool isOnline() const noexcept;

    [[nodiscard]] auto fetchQrCode() const -> Async::Future<QrCodeInfo>;
    [[nodiscard]] auto startQrPolling() const -> Async::Future<>;
    [[nodiscard]] auto abortQrPolling() const -> Async::Future<>;
    [[nodiscard]] auto cancelQrLogin() const -> Async::Future<>;
    [[nodiscard]] auto loginWithPassword(std::int64_t uin, std::string passwordMd5Hex) const -> Async::Future<>;
    [[nodiscard]] auto quickLogin(std::int64_t uin) const -> Async::Future<>;
    [[nodiscard]] auto getQuickLoginList() const -> Async::Future<std::vector<QuickLoginAccount>>;
    [[nodiscard]] auto deleteLoginAccount(std::int64_t uin) const -> Async::Future<>;
    [[nodiscard]] auto resetLoginInfo() const -> Async::Future<>;
    [[nodiscard]] auto submitSmsCode(std::string code) const -> Async::Future<>;
    [[nodiscard]] auto getMachineGuid() const -> Async::Future<std::string>;
    [[nodiscard]] auto setAutoLogin(bool enable) const -> Async::Future<>;
    [[nodiscard]] auto logout() const -> Async::Future<>;

    [[nodiscard]] auto getClientKey() const -> Async::Future<ClientKeyInfo>;
    [[nodiscard]] auto getWebCredentials(std::string domain = "qun.qq.com") const -> Async::Future<WebCredentials>;
    [[nodiscard]] auto getCookies(std::string domain = "qun.qq.com") const -> Async::Future<std::string>;
    [[nodiscard]] auto getCsrfToken(std::string domain = "qun.qq.com") const -> Async::Future<std::int64_t>;
    [[nodiscard]] auto getSkey() const -> Async::Future<std::string>;
    [[nodiscard]] auto getPskey(std::string domain) const -> Async::Future<std::string>;
};

} // namespace CloverNT::Nt
