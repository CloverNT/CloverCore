#pragma once

#include <cstdint>
#include <string>

namespace CloverNT::Nt {

struct ClientKeyInfo {
    std::string  clientKey;
    std::int64_t expireTime{};
};

struct WebCredentials {
    std::string  uin;
    std::string  domain;
    std::string  skey;
    std::string  pskey;
    std::int64_t bkn{};
    std::string  cookies;
};

} // namespace CloverNT::Nt
