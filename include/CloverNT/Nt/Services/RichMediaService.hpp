#pragma once

#include <CloverNT/API/Future.hpp>
#include <CloverNT/API/Macros.hpp>
#include <CloverNT/Nt/Types/CommonTypes.hpp>
#include <CloverNT/Nt/Types/GroupTypes.hpp>
#include <CloverNT/Nt/Types/MediaTypes.hpp>

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace CloverNT::Nt {

class CloverNT_API RichMediaService {
public:
    [[nodiscard]] auto downloadMessageMedia(Peer         peer,
                                            std::string  msgId,
                                            std::string  elementId    = {},
                                            std::int32_t downloadType = 1,
                                            std::int32_t thumbSize    = 0,
                                            std::string  savePath     = {}) const -> Async::Future<std::string>;
    [[nodiscard]] auto downloadMediaByToken(std::string token, std::string savePath = {}) const
            -> Async::Future<MediaResourceInfo>;
    [[nodiscard]] auto uploadFileWithoutMsg(Peer peer, std::string filePath, std::int32_t bizType = 0) const
            -> Async::Future<MediaResourceInfo>;
    [[nodiscard]] auto getVideoPlayUrl(Peer peer, std::string msgId, std::string elementId = {}) const
            -> Async::Future<std::string>;
    [[nodiscard]] auto downloadGroupFile(std::int64_t groupId,
                                         std::string  fileId,
                                         std::int32_t busId    = 102,
                                         std::string  savePath = {}) const -> Async::Future<MediaResourceInfo>;
    [[nodiscard]] auto downloadPrivateFile(std::int64_t userUin,
                                           std::string  fileUuid,
                                           std::string  fileName = {},
                                           std::int64_t fileSize = 0,
                                           std::string  savePath = {}) const -> Async::Future<MediaResourceInfo>;
    [[nodiscard]] auto renameGroupFile(std::int64_t groupId,
                                       std::string  fileId,
                                       std::string  parentFolderId,
                                       std::string  newFileName,
                                       std::int32_t busId = 102) const -> Async::Future<void>;
    [[nodiscard]] auto transGroupFile(std::int64_t groupId, std::string fileId) const -> Async::Future<void>;
    [[nodiscard]] auto getGroupFileInfo(std::int64_t groupId, std::string fileId) const
            -> Async::Future<std::optional<GroupFileInfo>>;
    [[nodiscard]] auto searchGroupFiles(std::vector<std::int64_t> groupIds,
                                        std::string               keyword,
                                        std::int32_t count = 50) const -> Async::Future<std::vector<GroupFileInfo>>;
    [[nodiscard]] auto cancelTransferTask(Peer peer, std::vector<std::string> fileModelIds) const
            -> Async::Future<void>;
    [[nodiscard]] auto translateImage(std::string imageFile, std::string targetLang = "zh") const
            -> Async::Future<std::string>;
    [[nodiscard]] auto getTempDir(std::string kind = "pic") const -> Async::Future<std::string>;
};

} // namespace CloverNT::Nt
