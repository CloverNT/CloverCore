#include <CloverNT/API/HostEnv.hpp>
#include <CloverNT/API/Utils/String.hpp>
#include <CloverNT/Core/Nt/Protocol/MediaInspector.hpp>
#include <CloverNT/Core/Nt/Store/NtStore.hpp>
#include <CloverNT/Core/Nt/Store/ResourceResolver.hpp>
#include <CloverNT/Core/Utils/HttpClient.hpp>

#include <atomic>
#include <cctype>
#include <chrono>
#include <format>
#include <fstream>
#include <system_error>
#include <utility>
#include <vector>

namespace CloverNT::Core::Nt {

namespace {

    std::atomic<std::uint64_t> gTempCounter{1};

    [[nodiscard]] auto CleanExtension(std::string_view ext) -> std::string_view {
        while (!ext.empty() && ext.front() == '.') {
            ext.remove_prefix(1);
        }
        return ext.empty() ? std::string_view{"bin"} : ext;
    }

    [[nodiscard]] auto MakeTempResourcePath(const std::string_view ext) -> std::filesystem::path {
        const auto      tempDir = Host::GetDataDirectory() / "temp_media";
        std::error_code ec;
        std::filesystem::create_directories(tempDir, ec);
        const auto now = NowEpochMillis();
        const auto seq = gTempCounter.fetch_add(1, std::memory_order_relaxed);
        return tempDir / CloverNT::Utils::Utf8ToPath(std::format("res_{}_{}.{}", now, seq, CleanExtension(ext)));
    }

    [[nodiscard]] auto PercentDecode(const std::string_view src) -> std::string {
        std::string decoded;
        decoded.reserve(src.size());
        auto hexVal = [](const char c) noexcept -> int {
            if (c >= '0' && c <= '9') {
                return c - '0';
            }
            if (c >= 'a' && c <= 'f') {
                return c - 'a' + 10;
            }
            if (c >= 'A' && c <= 'F') {
                return c - 'A' + 10;
            }
            return -1;
        };
        for (std::size_t i = 0; i < src.size(); ++i) {
            if (src[i] == '%' && i + 2 < src.size()) {
                const int hi = hexVal(src[i + 1]);
                const int lo = hexVal(src[i + 2]);
                if (hi >= 0 && lo >= 0) {
                    decoded.push_back(static_cast<char>((hi << 4) | lo));
                    i += 2;
                    continue;
                }
            }
            decoded.push_back(src[i]);
        }
        return decoded;
    }

    [[nodiscard]] auto DecodeFileUriToPath(std::string_view uri) -> std::filesystem::path {
        if (uri.starts_with("file://localhost/")) {
            uri.remove_prefix(16);
        } else if (uri.starts_with("file:///")) {
            uri.remove_prefix(7);
        } else if (uri.starts_with("file://")) {
            uri.remove_prefix(7);
        }
        auto decoded = PercentDecode(uri);
#if defined(_WIN32)
        if (decoded.size() >= 3 && decoded[0] == '/' && std::isalpha(static_cast<unsigned char>(decoded[1])) &&
            decoded[2] == ':') {
            decoded.erase(decoded.begin());
        }
#else
        if (!decoded.empty() && decoded.front() != '/') {
            decoded.insert(decoded.begin(), '/');
        }
#endif
        return CloverNT::Utils::Utf8ToPath(decoded);
    }

    auto PopulateHashesAndMeta(ResolvedResource& res) -> Expected<void> {
        auto summary = HashFileStream(res.localPath);
        if (!summary) {
            return Unexpected(std::move(summary).error());
        }
        res.fileSize = summary->fileSize;
        res.md5Hex   = std::move(summary->md5Hex);
        res.sha1Hex  = std::move(summary->sha1Hex);
        if (res.fileName.empty()) {
            res.fileName = CloverNT::Utils::PathToUtf8(res.localPath.filename());
        }
        return {};
    }

    [[nodiscard]] auto ExtractUrlFileName(std::string_view url) -> std::string {
        if (const auto q = url.find_first_of("?#"); q != std::string_view::npos) {
            url = url.substr(0, q);
        }
        if (const auto scheme = url.find("://"); scheme != std::string_view::npos) {
            url = url.substr(scheme + 3);
            if (const auto slash = url.find('/'); slash != std::string_view::npos) {
                url = url.substr(slash + 1);
            } else {
                return {};
            }
        }
        if (const auto lastSlash = url.find_last_of('/'); lastSlash != std::string_view::npos) {
            url = url.substr(lastSlash + 1);
        }
        auto decoded = PercentDecode(url);
        for (const char ch: decoded) {
            if (ch == '/' || ch == '\\' || ch == ':' || ch == '\0') {
                return {};
            }
        }
        return decoded;
    }

    [[nodiscard]] auto ExtFromDataUriHeader(const std::string_view header) -> std::string_view {
        if (header.contains("image/png")) {
            return "png";
        }
        if (header.contains("image/gif")) {
            return "gif";
        }
        if (header.contains("image/webp")) {
            return "webp";
        }
        if (header.contains("image/bmp")) {
            return "bmp";
        }
        if (header.contains("image/jpeg") || header.contains("image/jpg")) {
            return "jpg";
        }
        if (header.contains("video/mp4")) {
            return "mp4";
        }
        if (header.contains("audio/mpeg") || header.contains("audio/mp3")) {
            return "mp3";
        }
        if (header.contains("audio/wav")) {
            return "wav";
        }
        if (header.contains("audio/ogg")) {
            return "ogg";
        }
        if (header.contains("audio/amr")) {
            return "amr";
        }
        return {};
    }

} // namespace

auto Utf8ToPath(const std::string_view utf8) -> std::filesystem::path {
    return CloverNT::Utils::Utf8ToPath(utf8);
}

auto PathToUtf8(const std::filesystem::path& path) -> std::string {
    return CloverNT::Utils::PathToUtf8(path);
}

auto MakeFileUri(const std::filesystem::path& path) -> std::string {
    if (path.empty()) {
        return {};
    }
    std::error_code ec;
    auto            absPath = std::filesystem::absolute(path, ec);
    if (ec) {
        absPath = path;
    }
    const auto u8 = absPath.generic_u8string();
    if (u8.empty()) {
        return {};
    }
    const std::string_view generic{reinterpret_cast<const char*>(u8.data()), u8.size()};
    std::string            encoded;
    encoded.reserve(generic.size() + 16);
    static constexpr char kHex[] = "0123456789ABCDEF";
    for (std::size_t i = 0; i < generic.size(); ++i) {
        const auto ch           = static_cast<unsigned char>(generic[i]);
        const bool isUnreserved = std::isalnum(ch) || ch == '-' || ch == '_' || ch == '.' || ch == '~' || ch == '/' ||
                                  (i == 1 && ch == ':');
        if (isUnreserved) {
            encoded.push_back(static_cast<char>(ch));
        } else {
            encoded.push_back('%');
            encoded.push_back(kHex[(ch >> 4) & 0x0F]);
            encoded.push_back(kHex[ch & 0x0F]);
        }
    }
    if (encoded.front() == '/') {
        return "file://" + encoded;
    }
    return "file:///" + encoded;
}

auto StageTempFileForSend(ResolvedResource& res) -> Expected<std::filesystem::path> {
    if (!res.isTempFile) {
        return res.localPath;
    }
    const auto      stageDir = Host::GetDataDirectory() / "staged_outbound";
    std::error_code ec;
    std::filesystem::create_directories(stageDir, ec);

    const auto cutoff = std::filesystem::file_time_type::clock::now() - std::chrono::minutes(15);
    for (const auto& entry: std::filesystem::directory_iterator(stageDir, ec)) {
        if (std::error_code tec; entry.is_regular_file(tec) && !tec) {
            if (const auto mtime = entry.last_write_time(tec); !tec && mtime < cutoff) {
                std::filesystem::remove(entry.path(), tec);
            }
        }
    }

    const auto seq      = gTempCounter.fetch_add(1, std::memory_order_relaxed);
    const auto baseName = !res.fileName.empty() ? res.fileName : CloverNT::Utils::PathToUtf8(res.localPath.filename());
    const auto dest = stageDir /
                      CloverNT::Utils::Utf8ToPath(std::format("{}_{}", seq, baseName.empty() ? "media.bin" : baseName));
    std::filesystem::rename(res.localPath, dest, ec);
    if (ec) {
        ec.clear();
        std::filesystem::copy_file(res.localPath, dest, std::filesystem::copy_options::overwrite_existing, ec);
        if (ec) {
            return Unexpected(MakeError(
                    ErrorCategory::Filesystem, CommonErrorCode::OperationFailed, "failed staging outbound media file"));
        }
        std::error_code remEc;
        std::filesystem::remove(res.localPath, remEc);
    }
    res.localPath  = dest;
    res.isTempFile = false;
    return res.localPath;
}

ResolvedResource::~ResolvedResource() {
    if (isTempFile && !localPath.empty()) {
        std::error_code ec;
        std::filesystem::remove(localPath, ec);
    }
}

ResolvedResource::ResolvedResource(ResolvedResource&& other) noexcept
    : localPath(std::move(other.localPath)),
      fileName(std::move(other.fileName)),
      md5Hex(std::move(other.md5Hex)),
      sha1Hex(std::move(other.sha1Hex)),
      fileSize(other.fileSize),
      isTempFile(std::exchange(other.isTempFile, false)) {}

ResolvedResource& ResolvedResource::operator=(ResolvedResource&& other) noexcept {
    if (this != &other) {
        if (isTempFile && !localPath.empty()) {
            std::error_code ec;
            std::filesystem::remove(localPath, ec);
        }
        localPath  = std::move(other.localPath);
        fileName   = std::move(other.fileName);
        md5Hex     = std::move(other.md5Hex);
        sha1Hex    = std::move(other.sha1Hex);
        fileSize   = other.fileSize;
        isTempFile = std::exchange(other.isTempFile, false);
    }
    return *this;
}

auto DownloadHttpToFile(const std::string_view url, const std::filesystem::path& destPath)
        -> Expected<std::filesystem::path> {
    return Core::Utils::DownloadHttpToFile(url, destPath);
}

auto HttpRequestUtf8(const std::string_view                                     url,
                     const std::string_view                                     method,
                     const std::span<const std::pair<std::string, std::string>> headers,
                     const std::string_view                                     body) -> Expected<std::string> {
    return Core::Utils::HttpRequestUtf8(url, method, headers, body);
}

auto ResolveMediaResource(const std::string_view input, const std::string_view defaultExt)
        -> Expected<ResolvedResource> {
    if (input.empty()) {
        return Unexpected(MakeError(ErrorCategory::General, CommonErrorCode::InvalidArgument, "media input is empty"));
    }

    const auto normDefaultExt = CleanExtension(defaultExt);
    if (input.starts_with("base64://") || input.starts_with("data:")) {
        std::string_view b64Payload;
        std::string_view mimeExt;
        if (input.starts_with("base64://")) {
            b64Payload = input.substr(9);
        } else {
            const auto comma = input.find(',');
            if (comma == std::string_view::npos) {
                return Unexpected(
                        MakeError(ErrorCategory::General, CommonErrorCode::InvalidArgument, "malformed data URI"));
            }
            mimeExt    = ExtFromDataUriHeader(input.substr(5, comma - 5));
            b64Payload = input.substr(comma + 1);
        }
        auto decoded = Base64Decode(b64Payload);
        if (!decoded) {
            return Unexpected(std::move(decoded).error());
        }
        std::string ext{!mimeExt.empty() ? mimeExt : normDefaultExt};
        if (const auto img = InspectImage(*decoded); img.valid) {
            if (normDefaultExt == "jpg" || normDefaultExt == "png" || normDefaultExt == "img" ||
                normDefaultExt == "bin") {
                ext = img.extension;
            }
        }
        auto tempPath = MakeTempResourcePath(ext);
        {
            std::ofstream ofs(tempPath, std::ios::binary | std::ios::trunc);
            if (!ofs) {
                return Unexpected(MakeError(
                        ErrorCategory::Filesystem, CommonErrorCode::OperationFailed, "cannot write temp media"));
            }
            if (!decoded->empty()) {
                ofs.write(reinterpret_cast<const char*>(decoded->data()),
                          static_cast<std::streamsize>(decoded->size()));
            }
            ofs.flush();
            if (!ofs) {
                ofs.close();
                std::error_code ec;
                std::filesystem::remove(tempPath, ec);
                return Unexpected(MakeError(
                        ErrorCategory::Filesystem, CommonErrorCode::OperationFailed, "failed flushing temp media"));
            }
        }
        ResolvedResource res;
        res.localPath  = std::move(tempPath);
        res.fileName   = CloverNT::Utils::PathToUtf8(res.localPath.filename());
        res.fileSize   = static_cast<std::int64_t>(decoded->size());
        res.md5Hex     = Md5Hex(*decoded);
        res.sha1Hex    = Sha1Hex(*decoded);
        res.isTempFile = true;
        return res;
    }

    if (input.starts_with("http://") || input.starts_with("https://")) {
        auto        urlFileName = ExtractUrlFileName(input);
        std::string ext{normDefaultExt};
        if (!urlFileName.empty()) {
            if (const auto dot = urlFileName.find_last_of('.');
                dot != std::string::npos && dot + 1 < urlFileName.size()) {
                if (normDefaultExt == "bin") {
                    ext = urlFileName.substr(dot + 1);
                }
            }
        }
        auto tempPath   = MakeTempResourcePath(ext);
        auto downloaded = DownloadHttpToFile(input, tempPath);
        if (!downloaded) {
            return Unexpected(std::move(downloaded).error());
        }
        ResolvedResource res;
        res.localPath  = std::move(*downloaded);
        res.isTempFile = true;
        if (!urlFileName.empty()) {
            res.fileName = std::move(urlFileName);
        }
        if (normDefaultExt == "jpg" || normDefaultExt == "png" || normDefaultExt == "img") {
            if (const auto img = InspectImageFile(res.localPath); img.valid) {
                res.fileName = std::format("res_{}.{}", NowEpochMillis(), img.extension);
            }
        }
        if (auto ok = PopulateHashesAndMeta(res); !ok) {
            return Unexpected(std::move(ok).error());
        }
        return res;
    }

    ResolvedResource res;
    res.localPath  = input.starts_with("file://") ? DecodeFileUriToPath(input) : CloverNT::Utils::Utf8ToPath(input);
    res.isTempFile = false;
    auto firstOk   = PopulateHashesAndMeta(res);
    if (firstOk) {
        return res;
    }

    if (const auto cached = NtStore::instance().lookupMediaElement(input)) {
        if (!cached->sourcePath.empty()) {
            res.localPath = CloverNT::Utils::Utf8ToPath(cached->sourcePath);
            if (auto ok = PopulateHashesAndMeta(res); ok) {
                return res;
            }
        }
    }

    return Unexpected(std::move(firstOk).error());
}

} // namespace CloverNT::Core::Nt
