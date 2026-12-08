#pragma once

#include <CloverNT/API/Future.hpp>
#include <CloverNT/API/Macros.hpp>
#include <CloverNT/API/Nt/MessageBuilder.hpp>
#include <CloverNT/API/Nt/Segments.hpp>
#include <CloverNT/API/Nt/Types.hpp>

#include <cstdint>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace CloverNT::Nt {

class CloverNT_API AuthService {
public:
    [[nodiscard]] auto getSelfInfo() const -> Async::Future<AccountInfo>;
    [[nodiscard]] auto getLoginState() const -> Async::Future<LoginStateInfo>;
    [[nodiscard]] bool isOnline() const noexcept;

    [[nodiscard]] auto fetchQrCode() const -> Async::Future<QrCodeInfo>;
    [[nodiscard]] auto startQrPolling() const -> Async::Future<void>;
    [[nodiscard]] auto abortQrPolling() const -> Async::Future<void>;
    [[nodiscard]] auto cancelQrLogin() const -> Async::Future<void>;
    [[nodiscard]] auto loginWithPassword(std::int64_t uin, std::string passwordMd5Hex) const -> Async::Future<void>;
    [[nodiscard]] auto quickLogin(std::int64_t uin) const -> Async::Future<void>;
    [[nodiscard]] auto getQuickLoginList() const -> Async::Future<std::vector<QuickLoginAccount>>;
    [[nodiscard]] auto deleteLoginAccount(std::int64_t uin) const -> Async::Future<void>;
    [[nodiscard]] auto resetLoginInfo() const -> Async::Future<void>;
    [[nodiscard]] auto submitSmsCode(std::string code) const -> Async::Future<void>;
    [[nodiscard]] auto getMachineGuid() const -> Async::Future<std::string>;
    [[nodiscard]] auto setAutoLogin(bool enable) const -> Async::Future<void>;
    [[nodiscard]] auto logout() const -> Async::Future<void>;

    [[nodiscard]] auto getClientKey() const -> Async::Future<ClientKeyInfo>;
    [[nodiscard]] auto getWebCredentials(std::string domain = "qun.qq.com") const -> Async::Future<WebCredentials>;
    [[nodiscard]] auto getCookies(std::string domain = "qun.qq.com") const -> Async::Future<std::string>;
    [[nodiscard]] auto getCsrfToken(std::string domain = "qun.qq.com") const -> Async::Future<std::int64_t>;
    [[nodiscard]] auto getSkey() const -> Async::Future<std::string>;
    [[nodiscard]] auto getPskey(std::string domain) const -> Async::Future<std::string>;
};

class CloverNT_API TicketService {
public:
    [[nodiscard]] auto forceFetchClientKey() const -> Async::Future<ClientKeyInfo>;
    [[nodiscard]] auto getPskey(std::string domain = "qun.qq.com") const -> Async::Future<std::string>;
    [[nodiscard]] auto getPskeys(std::vector<std::string> domains) const
            -> Async::Future<std::map<std::string, std::string>>;
    [[nodiscard]] auto getPt4Token(std::string domain = "qun.qq.com") const -> Async::Future<std::string>;
    [[nodiscard]] auto getOpenId(std::int64_t appId, std::string appIdToken = {}) const -> Async::Future<std::string>;
    [[nodiscard]] auto getThirdPartySig(std::int32_t sigType, std::int64_t appId) const -> Async::Future<std::string>;
    [[nodiscard]] auto getWebCredentials(std::string domain = "qun.qq.com") const -> Async::Future<WebCredentials>;
    [[nodiscard]] auto getCookies(std::string domain = "qun.qq.com") const -> Async::Future<std::string>;
    [[nodiscard]] auto getCsrfToken(std::string domain = "qun.qq.com") const -> Async::Future<std::int64_t>;
};

} // namespace CloverNT::Nt
