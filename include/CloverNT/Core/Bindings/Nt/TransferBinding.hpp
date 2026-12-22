#pragma once

#include <CloverNT/Core/Bindings/Nt/CommonBinding.hpp>

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace CloverNT::Core::Bindings {

class NtFileAssistantApi : public Alka::Trackable {
public:
    NtFileAssistantApi() = default;

    [[nodiscard]] auto getFiles(std::optional<std::int32_t> count) const
            -> Alka::Promise<std::vector<Nt::FileAssistantItem>>;
    [[nodiscard]] auto downloadFiles(std::vector<std::string> fileIds) const -> Alka::Promise<>;
    [[nodiscard]] auto deleteFiles(std::vector<std::string> fileIds) const -> Alka::Promise<>;
    [[nodiscard]] auto cancelFileAction(std::string fileId) const -> Alka::Promise<>;
    [[nodiscard]] auto saveFileAs(std::string fileId, std::string targetDir) const -> Alka::Promise<>;
};

class NtFlashTransferApi : public Alka::Trackable {
public:
    NtFlashTransferApi() = default;

    [[nodiscard]] auto getFileSetList(std::optional<std::int32_t> sceneType) const
            -> Alka::Promise<std::vector<Nt::FlashTransferFileSet>>;
    [[nodiscard]] auto getFileSetInfo(std::string fileSetId) const
            -> Alka::Promise<std::optional<Nt::FlashTransferFileSet>>;
    [[nodiscard]] auto getShareLink(std::string fileSetId) const -> Alka::Promise<std::string>;
    [[nodiscard]] auto startDownload(std::string fileSetId, std::optional<std::int32_t> sceneType) const
            -> Alka::Promise<>;
};

} // namespace CloverNT::Core::Bindings

template <>
struct Alka::Bind<CloverNT::Core::Bindings::NtFileAssistantApi>
    : Class<CloverNT::Core::Bindings::NtFileAssistantApi, "NtFileAssistantApi"> {
    using F                       = CloverNT::Core::Bindings::NtFileAssistantApi;
    static constexpr auto doc     = "QQNT File Assistant service.";
    static constexpr auto members = Alka::members(Alka::method<&F::getFiles>(arg("count")),
                                                  Alka::method<&F::downloadFiles>(arg("fileIds")),
                                                  Alka::method<&F::deleteFiles>(arg("fileIds")),
                                                  Alka::method<&F::cancelFileAction>(arg("fileId")),
                                                  Alka::method<&F::saveFileAs>(arg("fileId"), arg("targetDir")));
};

template <>
struct Alka::Bind<CloverNT::Core::Bindings::NtFlashTransferApi>
    : Class<CloverNT::Core::Bindings::NtFlashTransferApi, "NtFlashTransferApi"> {
    using F                       = CloverNT::Core::Bindings::NtFlashTransferApi;
    static constexpr auto doc     = "QQNT FlashTransfer large-file set service.";
    static constexpr auto members = Alka::members(Alka::method<&F::getFileSetList>(arg("sceneType")),
                                                  Alka::method<&F::getFileSetInfo>(arg("fileSetId")),
                                                  Alka::method<&F::getShareLink>(arg("fileSetId")),
                                                  Alka::method<&F::startDownload>(arg("fileSetId"), arg("sceneType")));
};
