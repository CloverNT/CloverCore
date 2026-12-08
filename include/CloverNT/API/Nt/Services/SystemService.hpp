#pragma once
#include <CloverNT/API/Future.hpp>
#include <CloverNT/API/Macros.hpp>
#include <CloverNT/API/Nt/MessageBuilder.hpp>
#include <CloverNT/API/Nt/Segments.hpp>
#include <CloverNT/API/Nt/Types.hpp>

#include <cstdint>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace CloverNT::Nt {

class CloverNT_API SystemService {
public:
    [[nodiscard]] auto getVersionInfo() const -> VersionInfo;
    [[nodiscard]] auto getStatus() const -> RuntimeStatusInfo;
    [[nodiscard]] auto getDeviceInfo() const -> DeviceInfo;

    [[nodiscard]] bool canSendImage() const noexcept;
    [[nodiscard]] bool canSendRecord() const noexcept;

    [[nodiscard]] auto getServerTimeMs() const -> Async::Future<std::int64_t>;
    [[nodiscard]] auto getMsfStatus() const -> Async::Future<std::int32_t>;
    [[nodiscard]] auto computeFileMd5(std::string filePath) const -> Async::Future<std::string>;
    [[nodiscard]] auto computeFileSha1(std::string filePath) const -> Async::Future<std::string>;
    [[nodiscard]] auto trimWorkingSet() const -> Async::Future<void>;

    [[nodiscard]] auto callOidb(std::uint32_t             cmd,
                                std::uint32_t             serviceType,
                                std::vector<std::uint8_t> body,
                                std::uint32_t timeoutMs = 10000) const -> Async::Future<std::vector<std::uint8_t>>;
    [[nodiscard]] auto
    sendMsfRequest(std::string command, std::vector<std::uint8_t> body, std::uint32_t timeoutMs = 10000) const
            -> Async::Future<std::vector<std::uint8_t>>;
};

} // namespace CloverNT::Nt
