#pragma once

#include <CloverNT/API/Future.hpp>
#include <CloverNT/API/Macros.hpp>
#include <CloverNT/Nt/Types/ContentTypes.hpp>

#include <cstdint>
#include <string>
#include <vector>

namespace CloverNT::Nt {

class CloverNT_API FileAssistantService {
public:
    [[nodiscard]] auto getFiles(std::int32_t count = 50) const -> Async::Future<std::vector<FileAssistantItem>>;
    [[nodiscard]] auto downloadFiles(std::vector<std::string> fileIds) const -> Async::Future<void>;
    [[nodiscard]] auto deleteFiles(std::vector<std::string> fileIds) const -> Async::Future<void>;
    [[nodiscard]] auto cancelFileAction(std::string fileId) const -> Async::Future<void>;
    [[nodiscard]] auto saveFileAs(std::string fileId, std::string targetDir) const -> Async::Future<void>;
};

} // namespace CloverNT::Nt
