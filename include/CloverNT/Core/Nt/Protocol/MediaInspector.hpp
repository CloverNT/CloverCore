#pragma once

#include <CloverNT/API/Expected.hpp>
#include <CloverNT/Core/Utils/Crypto.hpp>
#include <CloverNT/Core/Utils/MediaProbe.hpp>
#include <CloverNT/Core/Utils/QrRenderer.hpp>

#include <chrono>
#include <cstdint>
#include <format>
#include <string>
#include <string_view>

namespace CloverNT::Core::Nt {

using Utils::AudioInspection;
using Utils::Base64Decode;
using Utils::Base64Encode;
using Utils::BytesToHex;
using Utils::FileHashSummary;
using Utils::HashFileStream;
using Utils::HexToBytes;
using Utils::ImageInspection;
using Utils::InspectAudio;
using Utils::InspectAudioFile;
using Utils::InspectImage;
using Utils::InspectImageFile;
using Utils::InspectVideo;
using Utils::InspectVideoFile;
using Utils::Md5Bytes;
using Utils::Md5FileHex;
using Utils::Md5Hex;
using Utils::Md5StringHex;
using Utils::RenderPngQrToTerminal;
using Utils::Sha1Bytes;
using Utils::Sha1FileHex;
using Utils::Sha1Hex;
using Utils::VideoInspection;

[[nodiscard]] inline auto NowUnixSeconds() noexcept -> std::int64_t {
    return std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch())
            .count();
}

[[nodiscard]] inline auto NowEpochMillis() noexcept -> std::int64_t {
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch())
            .count();
}

[[nodiscard]] inline auto FormatUserAvatarUrl(const std::int64_t userUin, const std::int32_t size = 640)
        -> std::string {
    return std::format("https://q1.qlogo.cn/g?b=qq&nk={}&s={}", userUin, size);
}

[[nodiscard]] inline auto FormatGroupAvatarUrl(const std::int64_t groupId, const std::int32_t size = 640)
        -> std::string {
    return std::format("https://p.qlogo.cn/gh/{}/{}/{}/", groupId, groupId, size);
}

[[nodiscard]] inline auto ComputeBkn(const std::string_view skey) noexcept -> std::int64_t {
    std::int64_t hash = 5381;
    for (const unsigned char ch: skey) {
        hash += (hash << 5) + static_cast<std::int64_t>(ch);
    }
    return hash & 0x7FFFFFFFLL;
}

} // namespace CloverNT::Core::Nt
