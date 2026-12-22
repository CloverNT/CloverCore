#pragma once
#include <cstdint>
#include <string>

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

} // namespace CloverNT::Nt
