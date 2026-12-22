#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace CloverNT::Nt {

struct CustomFaceInfo {
    std::int32_t emojiId{};
    std::string  resId;
    std::string  filePath;
    std::string  url;
    std::string  md5;
    std::int32_t width{};
    std::int32_t height{};
    bool         isAnimated{};
    std::int32_t packageId{};
};

struct BaseEmojiInfo {
    std::string emojiId;
    std::string emojiName;
    std::string qzoneCode;
    std::string pngPath;
    std::string apngPath;
    std::string lottiePath;
};

struct MarketFaceDetail {
    std::string  emojiId;
    std::int32_t emojiPackageId{};
    std::string  key;
    std::string  faceName;
    std::int32_t width{200};
    std::int32_t height{200};
    std::string  path;
    std::string  url;
};

} // namespace CloverNT::Nt
