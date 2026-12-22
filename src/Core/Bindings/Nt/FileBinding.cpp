#include <CloverNT/Core/Bindings/Nt/FileBinding.hpp>

#include <utility>

namespace CloverNT::Core::Bindings {

auto NtFileApi::uploadGroupFile(const UinParam             groupId,
                                std::string                file,
                                std::optional<std::string> name,
                                std::optional<std::string> parentFolderId) const
        -> Alka::Promise<Nt::FileUploadResult> {
    return FutureToJsPromise(Nt::Client().file().uploadGroupFile(
            groupId.value, std::move(file), name.value_or(""), parentFolderId.value_or("/")));
}

auto NtFileApi::uploadPrivateFile(const UinParam userUin, std::string file, std::optional<std::string> name) const
        -> Alka::Promise<Nt::FileUploadResult> {
    return FutureToJsPromise(Nt::Client().file().uploadPrivateFile(userUin.value, std::move(file), name.value_or("")));
}

auto NtFileApi::getGroupRootFiles(const UinParam groupId) const -> Alka::Promise<Nt::GroupFileListResult> {
    return FutureToJsPromise(Nt::Client().file().getGroupRootFiles(groupId.value));
}

auto NtFileApi::getGroupFolderFiles(const UinParam groupId, std::string folderId) const
        -> Alka::Promise<Nt::GroupFileListResult> {
    return FutureToJsPromise(Nt::Client().file().getGroupFolderFiles(groupId.value, std::move(folderId)));
}

auto NtFileApi::getGroupFileSpace(const UinParam groupId) const -> Alka::Promise<Nt::GroupFileSpaceInfo> {
    return FutureToJsPromise(Nt::Client().file().getGroupFileSpace(groupId.value));
}

auto NtFileApi::createGroupFolder(const UinParam             groupId,
                                  std::string                folderName,
                                  std::optional<std::string> parentFolderId) const -> Alka::Promise<std::string> {
    return FutureToJsPromise(
            Nt::Client().file().createGroupFolder(groupId.value, std::move(folderName), parentFolderId.value_or("/")));
}

auto NtFileApi::deleteGroupFolder(const UinParam groupId, std::string folderId) const -> Alka::Promise<> {
    return FutureToJsPromise(Nt::Client().file().deleteGroupFolder(groupId.value, std::move(folderId)));
}

auto NtFileApi::renameGroupFolder(const UinParam groupId, std::string folderId, std::string newName) const
        -> Alka::Promise<> {
    return FutureToJsPromise(
            Nt::Client().file().renameGroupFolder(groupId.value, std::move(folderId), std::move(newName)));
}

auto NtFileApi::deleteGroupFile(const UinParam groupId, std::string fileId, std::optional<std::int32_t> busId) const
        -> Alka::Promise<> {
    return FutureToJsPromise(
            Nt::Client().file().deleteGroupFile(groupId.value, std::move(fileId), busId.value_or(102)));
}

auto NtFileApi::renameGroupFile(const UinParam              groupId,
                                std::string                 fileId,
                                std::string                 parentFolderId,
                                std::string                 newName,
                                std::optional<std::int32_t> busId) const -> Alka::Promise<> {
    return FutureToJsPromise(Nt::Client().file().renameGroupFile(
            groupId.value, std::move(fileId), std::move(parentFolderId), std::move(newName), busId.value_or(102)));
}

auto NtFileApi::transGroupFile(const UinParam groupId, std::string fileId) const -> Alka::Promise<> {
    return FutureToJsPromise(Nt::Client().file().transGroupFile(groupId.value, std::move(fileId)));
}

auto NtFileApi::moveGroupFile(const UinParam              groupId,
                              std::string                 fileId,
                              std::string                 srcFolderId,
                              std::string                 dstFolderId,
                              std::optional<std::int32_t> busId) const -> Alka::Promise<> {
    return FutureToJsPromise(Nt::Client().file().moveGroupFile(
            groupId.value, std::move(fileId), std::move(srcFolderId), std::move(dstFolderId), busId.value_or(102)));
}

auto NtFileApi::getGroupFileUrl(const UinParam groupId, std::string fileId, std::optional<std::int32_t> busId) const
        -> Alka::Promise<std::string> {
    return FutureToJsPromise(
            Nt::Client().file().getGroupFileUrl(groupId.value, std::move(fileId), busId.value_or(102)));
}

auto NtFileApi::getPrivateFileUrl(const UinParam             userUin,
                                  std::string                fileUuid,
                                  std::optional<std::string> fileHash) const -> Alka::Promise<std::string> {
    return FutureToJsPromise(
            Nt::Client().file().getPrivateFileUrl(userUin.value, std::move(fileUuid), fileHash.value_or("")));
}

auto NtFileApi::getImageInfo(std::string fileIdOrMd5) const -> Alka::Promise<Nt::MediaResourceInfo> {
    return FutureToJsPromise(Nt::Client().file().getImageInfo(std::move(fileIdOrMd5)));
}

auto NtFileApi::getImageUrl(std::string fileIdOrMd5, std::optional<bool> isGroup) const -> Alka::Promise<std::string> {
    return FutureToJsPromise(Nt::Client().file().getImageUrl(std::move(fileIdOrMd5), isGroup.value_or(true)));
}

auto NtFileApi::getRecordInfo(std::string fileId) const -> Alka::Promise<Nt::MediaResourceInfo> {
    return FutureToJsPromise(Nt::Client().file().getRecordInfo(std::move(fileId)));
}

auto NtFileApi::getVideoUrl(Nt::Peer peer, std::string msgId) const -> Alka::Promise<std::string> {
    return FutureToJsPromise(Nt::Client().file().getVideoUrl(std::move(peer), std::move(msgId)));
}

auto NtFileApi::downloadUrl(std::string url, std::optional<std::string> destPath) const -> Alka::Promise<std::string> {
    return FutureToJsPromise(Nt::Client().file().downloadUrl(std::move(url), destPath.value_or("")));
}

auto NtFileApi::cleanCache() const -> Alka::Promise<> {
    return FutureToJsPromise(Nt::Client().file().cleanCache());
}

auto NtRichMediaApi::downloadMessageMedia(Nt::Peer                    peer,
                                          std::string                 msgId,
                                          std::optional<std::string>  elementId,
                                          std::optional<std::int32_t> downloadType,
                                          std::optional<std::int32_t> thumbSize,
                                          std::optional<std::string>  savePath) const -> Alka::Promise<std::string> {
    return FutureToJsPromise(Nt::Client().richMedia().downloadMessageMedia(std::move(peer),
                                                                           std::move(msgId),
                                                                           elementId.value_or(""),
                                                                           downloadType.value_or(1),
                                                                           thumbSize.value_or(0),
                                                                           savePath.value_or("")));
}

auto NtRichMediaApi::downloadMediaByToken(std::string token, std::optional<std::string> savePath) const
        -> Alka::Promise<Nt::MediaResourceInfo> {
    return FutureToJsPromise(Nt::Client().richMedia().downloadMediaByToken(std::move(token), savePath.value_or("")));
}

auto NtRichMediaApi::uploadFileWithoutMsg(Nt::Peer                    peer,
                                          std::string                 filePath,
                                          std::optional<std::int32_t> bizType) const
        -> Alka::Promise<Nt::MediaResourceInfo> {
    return FutureToJsPromise(
            Nt::Client().richMedia().uploadFileWithoutMsg(std::move(peer), std::move(filePath), bizType.value_or(0)));
}

auto NtRichMediaApi::getVideoPlayUrl(Nt::Peer peer, std::string msgId, std::optional<std::string> elementId) const
        -> Alka::Promise<std::string> {
    return FutureToJsPromise(
            Nt::Client().richMedia().getVideoPlayUrl(std::move(peer), std::move(msgId), elementId.value_or("")));
}

auto NtRichMediaApi::downloadGroupFile(const UinParam              groupId,
                                       std::string                 fileId,
                                       std::optional<std::int32_t> busId,
                                       std::optional<std::string>  savePath) const
        -> Alka::Promise<Nt::MediaResourceInfo> {
    return FutureToJsPromise(Nt::Client().richMedia().downloadGroupFile(
            groupId.value, std::move(fileId), busId.value_or(102), savePath.value_or("")));
}

auto NtRichMediaApi::downloadPrivateFile(const UinParam              userUin,
                                         std::string                 fileUuid,
                                         std::optional<std::string>  fileName,
                                         std::optional<std::int64_t> fileSize,
                                         std::optional<std::string>  savePath) const
        -> Alka::Promise<Nt::MediaResourceInfo> {
    return FutureToJsPromise(Nt::Client().richMedia().downloadPrivateFile(
            userUin.value, std::move(fileUuid), fileName.value_or(""), fileSize.value_or(0), savePath.value_or("")));
}

auto NtRichMediaApi::renameGroupFile(const UinParam              groupId,
                                     std::string                 fileId,
                                     std::string                 parentFolderId,
                                     std::string                 newFileName,
                                     std::optional<std::int32_t> busId) const -> Alka::Promise<> {
    return FutureToJsPromise(Nt::Client().richMedia().renameGroupFile(
            groupId.value, std::move(fileId), std::move(parentFolderId), std::move(newFileName), busId.value_or(102)));
}

auto NtRichMediaApi::transGroupFile(const UinParam groupId, std::string fileId) const -> Alka::Promise<> {
    return FutureToJsPromise(Nt::Client().richMedia().transGroupFile(groupId.value, std::move(fileId)));
}

auto NtRichMediaApi::getGroupFileInfo(const UinParam groupId, std::string fileId) const
        -> Alka::Promise<std::optional<Nt::GroupFileInfo>> {
    return FutureToJsPromise(Nt::Client().richMedia().getGroupFileInfo(groupId.value, std::move(fileId)));
}

auto NtRichMediaApi::searchGroupFiles(std::vector<UinParam>       groupIds,
                                      std::string                 keyword,
                                      std::optional<std::int32_t> count) const
        -> Alka::Promise<std::vector<Nt::GroupFileInfo>> {
    std::vector<std::int64_t> gids;
    gids.reserve(groupIds.size());
    for (const auto& g: groupIds) {
        gids.push_back(g.value);
    }
    return FutureToJsPromise(
            Nt::Client().richMedia().searchGroupFiles(std::move(gids), std::move(keyword), count.value_or(50)));
}

auto NtRichMediaApi::cancelTransferTask(Nt::Peer peer, std::vector<std::string> fileModelIds) const -> Alka::Promise<> {
    return FutureToJsPromise(Nt::Client().richMedia().cancelTransferTask(std::move(peer), std::move(fileModelIds)));
}

auto NtRichMediaApi::translateImage(std::string imageFile, std::optional<std::string> targetLang) const
        -> Alka::Promise<std::string> {
    return FutureToJsPromise(Nt::Client().richMedia().translateImage(std::move(imageFile), targetLang.value_or("zh")));
}

auto NtRichMediaApi::getTempDir(std::optional<std::string> kind) const -> Alka::Promise<std::string> {
    return FutureToJsPromise(Nt::Client().richMedia().getTempDir(kind.value_or("pic")));
}

} // namespace CloverNT::Core::Bindings
