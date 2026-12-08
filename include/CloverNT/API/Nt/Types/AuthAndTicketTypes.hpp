#pragma once
#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace CloverNT::Nt {

struct AccountInfo {
    std::int64_t uin{};
    std::string  uid;
    std::string  nickname;
    std::string  avatarUrl;
    bool         online{};
};

struct QrCodeInfo {
    std::string  pngBase64;
    std::string  qrcodeUrl;
    std::int32_t expireSeconds{120};
    std::string  pngPath;
    std::string  terminalText;
};

struct LoginStateInfo {
    bool         loggedIn{};
    bool         online{};
    std::int32_t status{};
    std::int64_t uin{};
    std::string  uid;
    std::string  nickname;
    std::string  phase;
};

struct QuickLoginAccount {
    std::int64_t uin{};
    std::string  uid;
    std::string  nickname;
    std::string  avatarPath;
    bool         autoLogin{};
};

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
