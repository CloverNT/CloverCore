#pragma once

#include <CloverNT/API/Expected.hpp>

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace CloverNT::Core::Utils {

struct HttpRequestOptions {
    std::string_view                                     method{"GET"};
    std::span<const std::pair<std::string, std::string>> headers{};
    std::string_view                                     body{};
    std::string_view                                     userAgent{};
    std::uint32_t                                        connectTimeoutMs{15000};
    std::uint32_t                                        timeoutMs{30000};
    std::size_t                                          maxResponseBytes{64ULL * 1024ULL * 1024ULL};
    bool                                                 followRedirects{true};
};

struct HttpResponse {
    std::int32_t                                statusCode{};
    std::string                                 body;
    std::vector<std::pair<std::string, std::string>> responseHeaders;
};

[[nodiscard]] auto HttpRequest(std::string_view url, const HttpRequestOptions& options = {}) -> Expected<HttpResponse>;

[[nodiscard]] auto HttpRequestUtf8(std::string_view                                     url,
                                   std::string_view                                     method  = "GET",
                                   std::span<const std::pair<std::string, std::string>> headers = {},
                                   std::string_view                                     body    = {})
        -> Expected<std::string>;

[[nodiscard]] auto DownloadHttpToFile(std::string_view             url,
                                      const std::filesystem::path& destPath,
                                      std::uint32_t                timeoutMs = 60000)
        -> Expected<std::filesystem::path>;

} // namespace CloverNT::Core::Utils
