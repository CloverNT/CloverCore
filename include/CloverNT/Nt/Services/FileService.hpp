#pragma once

#include <CloverNT/API/Future.hpp>
#include <CloverNT/API/Macros.hpp>
#include <CloverNT/Nt/Types/CommonTypes.hpp>
#include <CloverNT/Nt/Types/GroupTypes.hpp>
#include <CloverNT/Nt/Types/MediaTypes.hpp>

#include <cstdint>
#include <string>

namespace CloverNT::Nt {

class CloverNT_API FileService {
public:
    [[nodiscard]] auto uploadGroupFile(std::int64_t groupId,
                                       std::string  file,
                                       std::string  name           = {},
                                       std::string  parentFolderId = "/") const -> Async::Future<FileUploadResult>;
    [[nodiscard]] auto uploadPrivateFile(std::int64_t userUin, std::string file, std::string name = {}) const
            -> Async::Future<FileUploadResult>;

    [[nodiscard]] auto getGroupRootFiles(std::int64_t groupId) const -> Async::Future<GroupFileListResult>;
    [[nodiscard]] auto getGroupFolderFiles(std::int64_t groupId, std::string folderId) const
            -> Async::Future<GroupFileListResult>;
    [[nodiscard]] auto getGroupFileSpace(std::int64_t groupId) const -> Async::Future<GroupFileSpaceInfo>;
    [[nodiscard]] auto createGroupFolder(std::int64_t groupId,
                                         std::string  folderName,
                                         std::string  parentFolderId = "/") const -> Async::Future<std::string>;
    [[nodiscard]] auto deleteGroupFolder(std::int64_t groupId, std::string folderId) const -> Async::Future<>;
    [[nodiscard]] auto renameGroupFolder(std::int64_t groupId, std::string folderId, std::string newName) const
            -> Async::Future<>;
    [[nodiscard]] auto deleteGroupFile(std::int64_t groupId, std::string fileId, std::int32_t busId = 102) const
            -> Async::Future<>;
    [[nodiscard]] auto renameGroupFile(std::int64_t groupId,
                                       std::string  fileId,
                                       std::string  parentFolderId,
                                       std::string  newName,
                                       std::int32_t busId = 102) const -> Async::Future<>;
    [[nodiscard]] auto transGroupFile(std::int64_t groupId, std::string fileId) const -> Async::Future<>;
    [[nodiscard]] auto moveGroupFile(std::int64_t groupId,
                                     std::string  fileId,
                                     std::string  srcFolderId,
                                     std::string  dstFolderId,
                                     std::int32_t busId = 102) const -> Async::Future<>;

    [[nodiscard]] auto getGroupFileUrl(std::int64_t groupId, std::string fileId, std::int32_t busId = 102) const
            -> Async::Future<std::string>;
    [[nodiscard]] auto getPrivateFileUrl(std::int64_t userUin, std::string fileUuid, std::string fileHash = {}) const
            -> Async::Future<std::string>;

    [[nodiscard]] auto getImageInfo(std::string fileIdOrMd5) const -> Async::Future<MediaResourceInfo>;
    [[nodiscard]] auto getImageUrl(std::string fileIdOrMd5, bool isGroup = true) const -> Async::Future<std::string>;
    [[nodiscard]] auto getRecordInfo(std::string fileId) const -> Async::Future<MediaResourceInfo>;
    [[nodiscard]] auto getVideoUrl(Peer peer, std::string msgId) const -> Async::Future<std::string>;
    [[nodiscard]] auto downloadUrl(std::string url, std::string destPath = {}) const -> Async::Future<std::string>;
    [[nodiscard]] auto cleanCache() const -> Async::Future<>;
};

} // namespace CloverNT::Nt
