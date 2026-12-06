#pragma once
#include <CloverNT/API/Expected.hpp>

#include <cstdint>
#include <filesystem>
#include <span>
#include <string>
#include <string_view>
#include <utility>

namespace CloverNT::Core::NtEngine {

struct ResolvedResource {
    std::filesystem::path localPath;
    std::string           fileName;
    std::string           md5Hex;
    std::string           sha1Hex;
    std::int64_t          fileSize{};
    bool                  isTempFile{false};

    ~ResolvedResource();
    ResolvedResource()                                   = default;
    ResolvedResource(const ResolvedResource&)            = delete;
    ResolvedResource& operator=(const ResolvedResource&) = delete;
    ResolvedResource(ResolvedResource&& other) noexcept;
    ResolvedResource& operator=(ResolvedResource&& other) noexcept;
};

[[nodiscard]] auto utf8ToPath(std::string_view utf8) -> std::filesystem::path;
[[nodiscard]] auto pathToUtf8(const std::filesystem::path& path) -> std::string;

[[nodiscard]] auto makeFileUri(const std::filesystem::path& path) -> std::string;
[[nodiscard]] auto stageTempFileForSend(ResolvedResource& res) -> Expected<std::filesystem::path>;

[[nodiscard]] auto resolveMediaResource(std::string_view input, std::string_view defaultExt = "bin")
        -> Expected<ResolvedResource>;

[[nodiscard]] auto downloadHttpToFile(std::string_view url, const std::filesystem::path& destPath)
        -> Expected<std::filesystem::path>;

[[nodiscard]] auto httpRequestUtf8(std::string_view                                     url,
                                   std::string_view                                     method  = "GET",
                                   std::span<const std::pair<std::string, std::string>> headers = {},
                                   std::string_view body = {}) -> Expected<std::string>;

} // namespace CloverNT::Core::NtEngine
