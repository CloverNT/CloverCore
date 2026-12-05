#pragma once

#include <CloverNT/Core/Bindings/Nt/CommonBinding.hpp>

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace CloverNT::Core::Modules::bridge {

class NtFileApi : public Alka::Trackable {
public:
    NtFileApi() = default;

    [[nodiscard]] auto uploadGroupFile(UinParam                   groupId,
                                       std::string                file,
                                       std::optional<std::string> name,
                                       std::optional<std::string> parentFolderId) const
            -> Alka::Promise<Nt::FileUploadResult>;
    [[nodiscard]] auto uploadPrivateFile(UinParam userUin, std::string file, std::optional<std::string> name) const
            -> Alka::Promise<Nt::FileUploadResult>;

    [[nodiscard]] auto getGroupRootFiles(UinParam groupId) const -> Alka::Promise<Nt::GroupFileListResult>;
    [[nodiscard]] auto getGroupFolderFiles(UinParam groupId, std::string folderId) const
            -> Alka::Promise<Nt::GroupFileListResult>;
    [[nodiscard]] auto getGroupFileSpace(UinParam groupId) const -> Alka::Promise<Nt::GroupFileSpaceInfo>;
    [[nodiscard]] auto createGroupFolder(UinParam                   groupId,
                                         std::string                folderName,
                                         std::optional<std::string> parentFolderId) const -> Alka::Promise<std::string>;
    [[nodiscard]] auto deleteGroupFolder(UinParam groupId, std::string folderId) const -> Alka::Promise<>;
    [[nodiscard]] auto renameGroupFolder(UinParam groupId, std::string folderId, std::string newName) const
            -> Alka::Promise<>;
    [[nodiscard]] auto deleteGroupFile(UinParam groupId, std::string fileId, std::optional<std::int32_t> busId) const
            -> Alka::Promise<>;
    [[nodiscard]] auto renameGroupFile(UinParam                    groupId,
                                       std::string                 fileId,
                                       std::string                 parentFolderId,
                                       std::string                 newName,
                                       std::optional<std::int32_t> busId) const -> Alka::Promise<>;
    [[nodiscard]] auto transGroupFile(UinParam groupId, std::string fileId) const -> Alka::Promise<>;
    [[nodiscard]] auto moveGroupFile(UinParam                    groupId,
                                     std::string                 fileId,
                                     std::string                 srcFolderId,
                                     std::string                 dstFolderId,
                                     std::optional<std::int32_t> busId) const -> Alka::Promise<>;

    [[nodiscard]] auto getGroupFileUrl(UinParam groupId, std::string fileId, std::optional<std::int32_t> busId) const
            -> Alka::Promise<std::string>;
    [[nodiscard]] auto getPrivateFileUrl(UinParam                   userUin,
                                         std::string                fileUuid,
                                         std::optional<std::string> fileHash) const -> Alka::Promise<std::string>;

    [[nodiscard]] auto getImageInfo(std::string fileIdOrMd5) const -> Alka::Promise<Nt::MediaResourceInfo>;
    [[nodiscard]] auto getImageUrl(std::string fileIdOrMd5, std::optional<bool> isGroup) const
            -> Alka::Promise<std::string>;
    [[nodiscard]] auto getRecordInfo(std::string fileId, std::optional<std::string> outFormat) const
            -> Alka::Promise<Nt::MediaResourceInfo>;
    [[nodiscard]] auto getVideoUrl(Nt::Peer peer, std::string msgId) const -> Alka::Promise<std::string>;
    [[nodiscard]] auto downloadUrl(std::string url, std::optional<std::string> destPath) const
            -> Alka::Promise<std::string>;
    [[nodiscard]] auto cleanCache() const -> Alka::Promise<>;
};

class NtRichMediaApi : public Alka::Trackable {
public:
    NtRichMediaApi() = default;

    [[nodiscard]] auto downloadMessageMedia(Nt::Peer                    peer,
                                            std::string                 msgId,
                                            std::optional<std::string>  elementId,
                                            std::optional<std::int32_t> downloadType,
                                            std::optional<std::int32_t> thumbSize,
                                            std::optional<std::string>  savePath) const -> Alka::Promise<std::string>;
    [[nodiscard]] auto downloadMediaByToken(std::string token, std::optional<std::string> savePath) const
            -> Alka::Promise<Nt::MediaResourceInfo>;
    [[nodiscard]] auto
    uploadFileWithoutMsg(Nt::Peer peer, std::string filePath, std::optional<std::int32_t> bizType) const
            -> Alka::Promise<Nt::MediaResourceInfo>;
    [[nodiscard]] auto getVideoPlayUrl(Nt::Peer peer, std::string msgId, std::optional<std::string> elementId) const
            -> Alka::Promise<std::string>;
    [[nodiscard]] auto downloadGroupFile(UinParam                    groupId,
                                         std::string                 fileId,
                                         std::optional<std::int32_t> busId,
                                         std::optional<std::string>  savePath) const
            -> Alka::Promise<Nt::MediaResourceInfo>;
    [[nodiscard]] auto downloadPrivateFile(UinParam                    userUin,
                                           std::string                 fileUuid,
                                           std::optional<std::string>  fileName,
                                           std::optional<std::int64_t> fileSize,
                                           std::optional<std::string>  savePath) const
            -> Alka::Promise<Nt::MediaResourceInfo>;
    [[nodiscard]] auto renameGroupFile(UinParam                    groupId,
                                       std::string                 fileId,
                                       std::string                 parentFolderId,
                                       std::string                 newFileName,
                                       std::optional<std::int32_t> busId) const -> Alka::Promise<>;
    [[nodiscard]] auto transGroupFile(UinParam groupId, std::string fileId) const -> Alka::Promise<>;
    [[nodiscard]] auto getGroupFileInfo(UinParam groupId, std::string fileId) const
            -> Alka::Promise<std::optional<Nt::GroupFileInfo>>;
    [[nodiscard]] auto
    searchGroupFiles(std::vector<UinParam> groupIds, std::string keyword, std::optional<std::int32_t> count) const
            -> Alka::Promise<std::vector<Nt::GroupFileInfo>>;
    [[nodiscard]] auto cancelTransferTask(Nt::Peer peer, std::vector<std::string> fileModelIds) const
            -> Alka::Promise<>;
    [[nodiscard]] auto translateImage(std::string imageFile, std::optional<std::string> targetLang) const
            -> Alka::Promise<std::string>;
    [[nodiscard]] auto getTempDir(std::optional<std::string> kind) const -> Alka::Promise<std::string>;
};

} // namespace CloverNT::Core::Modules::bridge

template <>
struct Alka::Bind<CloverNT::Core::Modules::bridge::NtFileApi>
    : Class<CloverNT::Core::Modules::bridge::NtFileApi, "NtFileApi"> {
    using F                       = CloverNT::Core::Modules::bridge::NtFileApi;
    static constexpr auto doc     = "QQNT group/private file transfer and rich-media resource service.";
    static constexpr auto members = Alka::members(
            Alka::method<&F::uploadGroupFile>(arg("groupId"), arg("file"), arg("name"), arg("parentFolderId")),
            Alka::method<&F::uploadPrivateFile>(arg("userUin"), arg("file"), arg("name")),
            Alka::method<&F::getGroupRootFiles>(arg("groupId")),
            Alka::method<&F::getGroupFolderFiles>(arg("groupId"), arg("folderId")),
            Alka::method<&F::getGroupFileSpace>(arg("groupId")),
            Alka::method<&F::createGroupFolder>(arg("groupId"), arg("folderName"), arg("parentFolderId")),
            Alka::method<&F::deleteGroupFolder>(arg("groupId"), arg("folderId")),
            Alka::method<&F::renameGroupFolder>(arg("groupId"), arg("folderId"), arg("newName")),
            Alka::method<&F::deleteGroupFile>(arg("groupId"), arg("fileId"), arg("busId")),
            Alka::method<&F::renameGroupFile>(
                    arg("groupId"), arg("fileId"), arg("parentFolderId"), arg("newName"), arg("busId")),
            Alka::method<&F::transGroupFile>(arg("groupId"), arg("fileId")),
            Alka::method<&F::moveGroupFile>(
                    arg("groupId"), arg("fileId"), arg("srcFolderId"), arg("dstFolderId"), arg("busId")),
            Alka::method<&F::getGroupFileUrl>(arg("groupId"), arg("fileId"), arg("busId")),
            Alka::method<&F::getPrivateFileUrl>(arg("userUin"), arg("fileUuid"), arg("fileHash")),
            Alka::method<&F::getImageInfo>(arg("fileIdOrMd5")),
            Alka::method<&F::getImageUrl>(arg("fileIdOrMd5"), arg("isGroup")),
            Alka::method<&F::getRecordInfo>(arg("fileId"), arg("outFormat")),
            Alka::method<&F::getVideoUrl>(arg("peer"), arg("msgId")),
            Alka::method<&F::downloadUrl>(arg("url"), arg("destPath")),
            Alka::method<&F::cleanCache>());
};

template <>
struct Alka::Bind<CloverNT::Core::Modules::bridge::NtRichMediaApi>
    : Class<CloverNT::Core::Modules::bridge::NtRichMediaApi, "NtRichMediaApi"> {
    using R                       = CloverNT::Core::Modules::bridge::NtRichMediaApi;
    static constexpr auto doc     = "QQNT native RichMedia download, upload, video URL, and image translation service.";
    static constexpr auto members = Alka::members(
            Alka::method<&R::downloadMessageMedia>(arg("peer"),
                                                   arg("msgId"),
                                                   arg("elementId"),
                                                   arg("downloadType"),
                                                   arg("thumbSize"),
                                                   arg("savePath")),
            Alka::method<&R::downloadMediaByToken>(arg("token"), arg("savePath")),
            Alka::method<&R::uploadFileWithoutMsg>(arg("peer"), arg("filePath"), arg("bizType")),
            Alka::method<&R::getVideoPlayUrl>(arg("peer"), arg("msgId"), arg("elementId")),
            Alka::method<&R::downloadGroupFile>(arg("groupId"), arg("fileId"), arg("busId"), arg("savePath")),
            Alka::method<&R::downloadPrivateFile>(
                    arg("userUin"), arg("fileUuid"), arg("fileName"), arg("fileSize"), arg("savePath")),
            Alka::method<&R::renameGroupFile>(
                    arg("groupId"), arg("fileId"), arg("parentFolderId"), arg("newFileName"), arg("busId")),
            Alka::method<&R::transGroupFile>(arg("groupId"), arg("fileId")),
            Alka::method<&R::getGroupFileInfo>(arg("groupId"), arg("fileId")),
            Alka::method<&R::searchGroupFiles>(arg("groupIds"), arg("keyword"), arg("count")),
            Alka::method<&R::cancelTransferTask>(arg("peer"), arg("fileModelIds")),
            Alka::method<&R::translateImage>(arg("imageFile"), arg("targetLang")),
            Alka::method<&R::getTempDir>(arg("kind")));
};
