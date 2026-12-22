#include <CloverNT/Core/Bindings/Nt/TransferBinding.hpp>

#include <utility>

namespace CloverNT::Core::Bindings {

auto NtFileAssistantApi::getFiles(std::optional<std::int32_t> count) const
        -> Alka::Promise<std::vector<Nt::FileAssistantItem>> {
    return FutureToJsPromise(Nt::Client().fileAssistant().getFiles(count.value_or(50)));
}

auto NtFileAssistantApi::downloadFiles(std::vector<std::string> fileIds) const -> Alka::Promise<> {
    return FutureToJsPromise(Nt::Client().fileAssistant().downloadFiles(std::move(fileIds)));
}

auto NtFileAssistantApi::deleteFiles(std::vector<std::string> fileIds) const -> Alka::Promise<> {
    return FutureToJsPromise(Nt::Client().fileAssistant().deleteFiles(std::move(fileIds)));
}

auto NtFileAssistantApi::cancelFileAction(std::string fileId) const -> Alka::Promise<> {
    return FutureToJsPromise(Nt::Client().fileAssistant().cancelFileAction(std::move(fileId)));
}

auto NtFileAssistantApi::saveFileAs(std::string fileId, std::string targetDir) const -> Alka::Promise<> {
    return FutureToJsPromise(Nt::Client().fileAssistant().saveFileAs(std::move(fileId), std::move(targetDir)));
}

auto NtFlashTransferApi::getFileSetList(std::optional<std::int32_t> sceneType) const
        -> Alka::Promise<std::vector<Nt::FlashTransferFileSet>> {
    return FutureToJsPromise(Nt::Client().flashTransfer().getFileSetList(sceneType.value_or(0)));
}

auto NtFlashTransferApi::getFileSetInfo(std::string fileSetId) const
        -> Alka::Promise<std::optional<Nt::FlashTransferFileSet>> {
    return FutureToJsPromise(Nt::Client().flashTransfer().getFileSetInfo(std::move(fileSetId)));
}

auto NtFlashTransferApi::getShareLink(std::string fileSetId) const -> Alka::Promise<std::string> {
    return FutureToJsPromise(Nt::Client().flashTransfer().getShareLink(std::move(fileSetId)));
}

auto NtFlashTransferApi::startDownload(std::string fileSetId, std::optional<std::int32_t> sceneType) const
        -> Alka::Promise<> {
    return FutureToJsPromise(Nt::Client().flashTransfer().startDownload(std::move(fileSetId), sceneType.value_or(11)));
}

} // namespace CloverNT::Core::Bindings
