#pragma once

#include <CloverNT/API/Future.hpp>
#include <CloverNT/API/Macros.hpp>
#include <CloverNT/Nt/Types/TicketTypes.hpp>

#include <cstdint>
#include <map>
#include <string>
#include <vector>

namespace CloverNT::Nt {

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
