#pragma once

#include <cstdint>
#include <string>

namespace CloverNT::Nt {

struct CollectionItemSummary {
    std::string  cid;
    std::int32_t category{};
    std::int32_t status{};
    std::int64_t createTime{};
    std::int64_t modifyTime{};
    std::int64_t authorUin{};
    std::string  authorName;
    std::string  summary;
};

struct GroupAlbumInfo {
    std::string  albumId;
    std::int64_t groupId{};
    std::string  name;
    std::string  desc;
    std::int64_t createTime{};
    std::int64_t updateTime{};
    std::int32_t totalMediaCount{};
    std::string  coverUrl;
};

struct GroupAlbumMediaInfo {
    std::string  lloc;
    std::string  albumId;
    std::string  batchId;
    std::int32_t mediaType{};
    std::string  url;
    std::int32_t width{};
    std::int32_t height{};
    std::int64_t uploadTime{};
    std::int64_t uploaderUin{};
};

struct FileAssistantItem {
    std::string  id;
    std::string  fileName;
    std::string  filePath;
    std::int64_t fileSize{};
    std::int32_t fileStatus{};
    std::int32_t progress{};
    std::int64_t sessionTime{};
    std::string  thumbPath;
};

struct FlashTransferFileSet {
    std::string  fileSetId;
    std::string  name;
    std::int64_t totalFileCount{};
    std::int64_t totalFileSize{};
    std::int64_t createTime{};
    std::int64_t expireTime{};
    std::string  shareLink;
    std::int32_t status{};
};

} // namespace CloverNT::Nt
