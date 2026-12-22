#pragma once

#include <CloverNT/API/Future.hpp>
#include <CloverNT/API/Macros.hpp>
#include <CloverNT/Nt/Types/ContentTypes.hpp>

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace CloverNT::Nt {

class CloverNT_API FlashTransferService {
public:
    [[nodiscard]] auto getFileSetList(std::int32_t sceneType = 0) const
            -> Async::Future<std::vector<FlashTransferFileSet>>;
    [[nodiscard]] auto getFileSetInfo(std::string fileSetId) const
            -> Async::Future<std::optional<FlashTransferFileSet>>;
    [[nodiscard]] auto getShareLink(std::string fileSetId) const -> Async::Future<std::string>;
    [[nodiscard]] auto startDownload(std::string fileSetId, std::int32_t sceneType = 11) const -> Async::Future<>;
};

} // namespace CloverNT::Nt
