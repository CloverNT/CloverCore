#include <CloverNT/API/HostEnv.hpp>
#include <CloverNT/Core/Nt/Protocol/MediaInspector.hpp>
#include <CloverNT/Core/Nt/Store/NtStore.hpp>
#include <CloverNT/Core/Nt/Store/ResourceResolver.hpp>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <format>
#include <fstream>
#include <system_error>
#include <utility>
#include <vector>

#if defined(_WIN32)
    #ifndef WIN32_LEAN_AND_MEAN
        #define WIN32_LEAN_AND_MEAN
    #endif
    #ifndef NOMINMAX
        #define NOMINMAX
    #endif
    #include <windows.h>
    #include <winhttp.h>
    #pragma comment(lib, "winhttp.lib")
#elif defined(__APPLE__)
    #include <curl/curl.h>
    #include <mutex>
#endif

namespace CloverNT::Core::NtEngine {

namespace {

    std::atomic<std::uint64_t> gTempCounter{1};

    [[nodiscard]] auto cleanExtension(std::string_view ext) -> std::string_view {
        while (!ext.empty() && ext.front() == '.') {
            ext.remove_prefix(1);
        }
        return ext.empty() ? std::string_view{"bin"} : ext;
    }

    [[nodiscard]] auto makeTempResourcePath(const std::string_view ext) -> std::filesystem::path {
        const auto      tempDir = Host::dataDirectory() / "temp_media";
        std::error_code ec;
        std::filesystem::create_directories(tempDir, ec);
        const auto now = nowEpochMillis();
        const auto seq = gTempCounter.fetch_add(1, std::memory_order_relaxed);
        return tempDir / utf8ToPath(std::format("res_{}_{}.{}", now, seq, cleanExtension(ext)));
    }

    [[nodiscard]] auto percentDecode(const std::string_view src) -> std::string {
        std::string decoded;
        decoded.reserve(src.size());
        auto hexVal = [](const char c) noexcept -> int {
            if (c >= '0' && c <= '9')
                return c - '0';
            if (c >= 'a' && c <= 'f')
                return c - 'a' + 10;
            if (c >= 'A' && c <= 'F')
                return c - 'A' + 10;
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

    [[nodiscard]] auto decodeFileUriToPath(std::string_view uri) -> std::filesystem::path {
        if (uri.starts_with("file://localhost/")) {
            uri.remove_prefix(16);
        } else if (uri.starts_with("file:///")) {
            uri.remove_prefix(7);
        } else if (uri.starts_with("file://")) {
            uri.remove_prefix(7);
        }
        auto decoded = percentDecode(uri);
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
        return utf8ToPath(decoded);
    }

    auto populateHashesAndMeta(ResolvedResource& res) -> Expected<void> {
        auto summary = hashFileStream(res.localPath);
        if (!summary) {
            return unexpected(std::move(summary).error());
        }
        res.fileSize = summary->fileSize;
        res.md5Hex   = std::move(summary->md5Hex);
        res.sha1Hex  = std::move(summary->sha1Hex);
        if (res.fileName.empty()) {
            res.fileName = pathToUtf8(res.localPath.filename());
        }
        return {};
    }

    [[nodiscard]] auto extractUrlFileName(std::string_view url) -> std::string {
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
        auto decoded = percentDecode(url);
        for (const char ch: decoded) {
            if (ch == '/' || ch == '\\' || ch == ':' || ch == '\0') {
                return {};
            }
        }
        return decoded;
    }

    [[nodiscard]] auto extFromDataUriHeader(const std::string_view header) -> std::string_view {
        if (header.contains("image/png"))
            return "png";
        if (header.contains("image/gif"))
            return "gif";
        if (header.contains("image/webp"))
            return "webp";
        if (header.contains("image/bmp"))
            return "bmp";
        if (header.contains("image/jpeg") || header.contains("image/jpg"))
            return "jpg";
        if (header.contains("video/mp4"))
            return "mp4";
        if (header.contains("audio/mpeg") || header.contains("audio/mp3"))
            return "mp3";
        if (header.contains("audio/wav"))
            return "wav";
        if (header.contains("audio/ogg"))
            return "ogg";
        if (header.contains("audio/amr"))
            return "amr";
        return {};
    }

#if defined(_WIN32)
    [[nodiscard]] auto utf8ToWide(const std::string_view str) -> std::wstring {
        if (str.empty())
            return {};
        const int needed = ::MultiByteToWideChar(CP_UTF8, 0, str.data(), static_cast<int>(str.size()), nullptr, 0);
        if (needed <= 0)
            return {};
        std::wstring out(static_cast<std::size_t>(needed), L'\0');
        ::MultiByteToWideChar(CP_UTF8, 0, str.data(), static_cast<int>(str.size()), out.data(), needed);
        return out;
    }
#elif defined(__APPLE__)
    void ensureCurlInitialized() noexcept {
        static std::once_flag once;
        std::call_once(once, [] { (void) ::curl_global_init(CURL_GLOBAL_DEFAULT); });
    }

    auto curlWriteStreamCallback(char* const ptr, const std::size_t size, const std::size_t nmemb, void* const userdata)
            -> std::size_t {
        const std::size_t total = size * nmemb;
        auto* const       ofs   = static_cast<std::ofstream*>(userdata);
        if (ofs == nullptr || !(*ofs)) {
            return 0;
        }
        ofs->write(ptr, static_cast<std::streamsize>(total));
        return (*ofs) ? total : 0;
    }

    auto curlWriteStringCallback(char* const ptr, const std::size_t size, const std::size_t nmemb, void* const userdata)
            -> std::size_t {
        const std::size_t total = size * nmemb;
        auto* const       out   = static_cast<std::string*>(userdata);
        if (out == nullptr) {
            return 0;
        }
        out->append(ptr, total);
        return total;
    }
#endif

} // namespace

auto utf8ToPath(const std::string_view utf8) -> std::filesystem::path {
    if (utf8.empty()) {
        return {};
    }
    return std::filesystem::path{std::u8string_view{reinterpret_cast<const char8_t*>(utf8.data()), utf8.size()}};
}

auto pathToUtf8(const std::filesystem::path& path) -> std::string {
    if (path.empty()) {
        return {};
    }
    const auto u8 = path.u8string();
    return std::string{reinterpret_cast<const char*>(u8.data()), u8.size()};
}

auto makeFileUri(const std::filesystem::path& path) -> std::string {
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

auto stageTempFileForSend(ResolvedResource& res) -> Expected<std::filesystem::path> {
    if (!res.isTempFile) {
        return res.localPath;
    }
    const auto      stageDir = Host::dataDirectory() / "staged_outbound";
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
    const auto baseName = !res.fileName.empty() ? res.fileName : pathToUtf8(res.localPath.filename());
    const auto dest     = stageDir / utf8ToPath(std::format("{}_{}", seq, baseName.empty() ? "media.bin" : baseName));
    std::filesystem::rename(res.localPath, dest, ec);
    if (ec) {
        ec.clear();
        std::filesystem::copy_file(res.localPath, dest, std::filesystem::copy_options::overwrite_existing, ec);
        if (ec) {
            return unexpected(makeError(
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

auto downloadHttpToFile(const std::string_view url, const std::filesystem::path& destPath)
        -> Expected<std::filesystem::path> {
#if defined(_WIN32)
    const std::wstring wUrl = utf8ToWide(url);
    URL_COMPONENTS     comp{};
    comp.dwStructSize      = sizeof(comp);
    comp.dwHostNameLength  = static_cast<DWORD>(-1);
    comp.dwUrlPathLength   = static_cast<DWORD>(-1);
    comp.dwExtraInfoLength = static_cast<DWORD>(-1);
    if (!::WinHttpCrackUrl(wUrl.c_str(), static_cast<DWORD>(wUrl.size()), 0, &comp)) {
        return unexpected(makeError(ErrorCategory::System, CommonErrorCode::InvalidArgument, "invalid HTTP URL"));
    }

    const std::wstring host{comp.lpszHostName, comp.dwHostNameLength};
    std::wstring       pathAndQuery{comp.lpszUrlPath, comp.dwUrlPathLength};
    if (comp.dwExtraInfoLength > 0 && comp.lpszExtraInfo != nullptr) {
        pathAndQuery.append(comp.lpszExtraInfo, comp.dwExtraInfoLength);
    }
    if (pathAndQuery.empty()) {
        pathAndQuery = L"/";
    }

    HINTERNET hSession =
            WinHttpOpen(L"Mozilla/5.0 CloverNT/1.0", WINHTTP_ACCESS_TYPE_DEFAULT_PROXY, nullptr, nullptr, 0);
    if (!hSession) {
        return unexpected(makeError(ErrorCategory::System, CommonErrorCode::OperationFailed, "WinHttpOpen failed"));
    }
    HINTERNET hConnect = WinHttpConnect(hSession, host.c_str(), comp.nPort, 0);
    if (!hConnect) {
        WinHttpCloseHandle(hSession);
        return unexpected(makeError(ErrorCategory::System, CommonErrorCode::OperationFailed, "WinHttpConnect failed"));
    }
    const DWORD flags = comp.nScheme == INTERNET_SCHEME_HTTPS ? WINHTTP_FLAG_SECURE : 0;
    HINTERNET   hReq  = WinHttpOpenRequest(hConnect, L"GET", pathAndQuery.c_str(), nullptr, nullptr, nullptr, flags);
    if (!hReq) {
        WinHttpCloseHandle(hConnect);
        WinHttpCloseHandle(hSession);
        return unexpected(
                makeError(ErrorCategory::System, CommonErrorCode::OperationFailed, "WinHttpOpenRequest failed"));
    }

    WinHttpSetTimeouts(hReq, 10000, 15000, 30000, 60000);
    if (const BOOL sent =
                WinHttpSendRequest(hReq, nullptr, 0, nullptr, 0, 0, 0) && WinHttpReceiveResponse(hReq, nullptr);
        !sent) {
        WinHttpCloseHandle(hReq);
        WinHttpCloseHandle(hConnect);
        WinHttpCloseHandle(hSession);
        return unexpected(makeError(ErrorCategory::System, CommonErrorCode::OperationFailed, "HTTP request failed"));
    }

    DWORD statusCode = 0;
    DWORD statusSize = sizeof(statusCode);
    WinHttpQueryHeaders(
            hReq, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, nullptr, &statusCode, &statusSize, nullptr);
    if (statusCode < 200 || statusCode >= 300) {
        WinHttpCloseHandle(hReq);
        WinHttpCloseHandle(hConnect);
        WinHttpCloseHandle(hSession);
        return unexpected(makeError(
                ErrorCategory::System, CommonErrorCode::OperationFailed, std::format("HTTP status {}", statusCode)));
    }

    if (destPath.has_parent_path()) {
        std::error_code ec;
        std::filesystem::create_directories(destPath.parent_path(), ec);
    }
    std::ofstream ofs(destPath, std::ios::binary | std::ios::trunc);
    if (!ofs) {
        WinHttpCloseHandle(hReq);
        WinHttpCloseHandle(hConnect);
        WinHttpCloseHandle(hSession);
        return unexpected(
                makeError(ErrorCategory::Filesystem, CommonErrorCode::OperationFailed, "cannot open output file"));
    }

    std::vector<char> chunk(32768);
    bool              ioFailed = false;
    for (;;) {
        DWORD avail = 0;
        if (!WinHttpQueryDataAvailable(hReq, &avail)) {
            ioFailed = true;
            break;
        }
        if (avail == 0) {
            break;
        }
        const DWORD toRead = (avail < chunk.size()) ? avail : static_cast<DWORD>(chunk.size());
        DWORD       read   = 0;
        if (!WinHttpReadData(hReq, chunk.data(), toRead, &read)) {
            ioFailed = true;
            break;
        }
        if (read == 0) {
            break;
        }
        ofs.write(chunk.data(), read);
        if (!ofs) {
            ioFailed = true;
            break;
        }
    }
    ofs.flush();
    if (!ofs) {
        ioFailed = true;
    }
    ofs.close();

    WinHttpCloseHandle(hReq);
    WinHttpCloseHandle(hConnect);
    WinHttpCloseHandle(hSession);
    if (ioFailed) {
        std::error_code ec;
        std::filesystem::remove(destPath, ec);
        return unexpected(makeError(
                ErrorCategory::System, CommonErrorCode::OperationFailed, "HTTP stream truncated or disk error"));
    }
    return destPath;
#elif defined(__APPLE__)
    if (!url.starts_with("http://") && !url.starts_with("https://")) {
        return unexpected(makeError(ErrorCategory::System, CommonErrorCode::InvalidArgument, "invalid HTTP URL"));
    }
    ensureCurlInitialized();
    CURL* const curl = ::curl_easy_init();
    if (curl == nullptr) {
        return unexpected(
                makeError(ErrorCategory::System, CommonErrorCode::OperationFailed, "curl_easy_init failed"));
    }

    if (destPath.has_parent_path()) {
        std::error_code ec;
        std::filesystem::create_directories(destPath.parent_path(), ec);
    }
    std::ofstream ofs(destPath, std::ios::binary | std::ios::trunc);
    if (!ofs) {
        ::curl_easy_cleanup(curl);
        return unexpected(
                makeError(ErrorCategory::Filesystem, CommonErrorCode::OperationFailed, "cannot open output file"));
    }

    const std::string urlStr{url};
    ::curl_easy_setopt(curl, CURLOPT_URL, urlStr.c_str());
    ::curl_easy_setopt(curl, CURLOPT_USERAGENT, "Mozilla/5.0 CloverNT/1.0");
    ::curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 1L);
    ::curl_easy_setopt(curl, CURLOPT_MAXREDIRS, 8L);
    ::curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);
    ::curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT_MS, 15000L);
    ::curl_easy_setopt(curl, CURLOPT_TIMEOUT_MS, 60000L);
    ::curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, &curlWriteStreamCallback);
    ::curl_easy_setopt(curl, CURLOPT_WRITEDATA, &ofs);

    const CURLcode rc         = ::curl_easy_perform(curl);
    long           statusCode = 0;
    (void) ::curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &statusCode);
    ::curl_easy_cleanup(curl);

    ofs.flush();
    const bool diskOk = static_cast<bool>(ofs);
    ofs.close();

    if (rc != CURLE_OK) {
        std::error_code ec;
        std::filesystem::remove(destPath, ec);
        return unexpected(makeError(ErrorCategory::System,
                                    CommonErrorCode::OperationFailed,
                                    std::format("HTTP request failed: {}", ::curl_easy_strerror(rc))));
    }
    if (statusCode < 200 || statusCode >= 300) {
        std::error_code ec;
        std::filesystem::remove(destPath, ec);
        return unexpected(makeError(
                ErrorCategory::System, CommonErrorCode::OperationFailed, std::format("HTTP status {}", statusCode)));
    }
    if (!diskOk) {
        std::error_code ec;
        std::filesystem::remove(destPath, ec);
        return unexpected(makeError(
                ErrorCategory::Filesystem, CommonErrorCode::OperationFailed, "HTTP stream disk flush failed"));
    }
    return destPath;
#else
    (void) url;
    (void) destPath;
    return unexpected(makeError(ErrorCategory::System, CommonErrorCode::Unsupported, "HTTP download unsupported"));
#endif
}

auto httpRequestUtf8(const std::string_view                                     url,
                     const std::string_view                                     method,
                     const std::span<const std::pair<std::string, std::string>> headers,
                     const std::string_view                                     body) -> Expected<std::string> {
#if defined(_WIN32)
    const std::wstring wUrl = utf8ToWide(url);
    URL_COMPONENTS     comp{};
    comp.dwStructSize      = sizeof(comp);
    comp.dwHostNameLength  = static_cast<DWORD>(-1);
    comp.dwUrlPathLength   = static_cast<DWORD>(-1);
    comp.dwExtraInfoLength = static_cast<DWORD>(-1);
    if (!WinHttpCrackUrl(wUrl.c_str(), static_cast<DWORD>(wUrl.size()), 0, &comp)) {
        return unexpected(makeError(ErrorCategory::System, CommonErrorCode::InvalidArgument, "invalid HTTP URL"));
    }

    const std::wstring host{comp.lpszHostName, comp.dwHostNameLength};
    std::wstring       pathAndQuery{comp.lpszUrlPath, comp.dwUrlPathLength};
    if (comp.dwExtraInfoLength > 0 && comp.lpszExtraInfo != nullptr) {
        pathAndQuery.append(comp.lpszExtraInfo, comp.dwExtraInfoLength);
    }
    if (pathAndQuery.empty()) {
        pathAndQuery = L"/";
    }

    const auto         envVer = Host::environment().qqVersion;
    const std::wstring ua     = utf8ToWide(
            std::format("Mozilla/5.0 (Windows NT 10.0; Win64; x64) QQ/{}", envVer.empty() ? "9.9.36" : envVer));
    HINTERNET hSession = WinHttpOpen(ua.c_str(), WINHTTP_ACCESS_TYPE_DEFAULT_PROXY, nullptr, nullptr, 0);
    if (!hSession) {
        return unexpected(makeError(ErrorCategory::System, CommonErrorCode::OperationFailed, "WinHttpOpen failed"));
    }
    HINTERNET hConnect = WinHttpConnect(hSession, host.c_str(), comp.nPort, 0);
    if (!hConnect) {
        WinHttpCloseHandle(hSession);
        return unexpected(makeError(ErrorCategory::System, CommonErrorCode::OperationFailed, "WinHttpConnect failed"));
    }
    const DWORD        flags   = comp.nScheme == INTERNET_SCHEME_HTTPS ? WINHTTP_FLAG_SECURE : 0;
    const std::wstring wMethod = utf8ToWide(method.empty() ? "GET" : method);
    HINTERNET          hReq =
            WinHttpOpenRequest(hConnect, wMethod.c_str(), pathAndQuery.c_str(), nullptr, nullptr, nullptr, flags);
    if (!hReq) {
        WinHttpCloseHandle(hConnect);
        WinHttpCloseHandle(hSession);
        return unexpected(
                makeError(ErrorCategory::System, CommonErrorCode::OperationFailed, "WinHttpOpenRequest failed"));
    }

    WinHttpSetTimeouts(hReq, 10000, 15000, 30000, 30000);
    for (const auto& [hk, hv]: headers) {
        const std::wstring hLine = utf8ToWide(std::format("{}: {}\r\n", hk, hv));
        WinHttpAddRequestHeaders(hReq,
                                 hLine.c_str(),
                                 static_cast<DWORD>(hLine.size()),
                                 WINHTTP_ADDREQ_FLAG_ADD | WINHTTP_ADDREQ_FLAG_REPLACE);
    }

    const auto bodyLen = static_cast<DWORD>(body.size());
    const BOOL sent =
            WinHttpSendRequest(
                    hReq, nullptr, 0, bodyLen > 0 ? const_cast<char*>(body.data()) : nullptr, bodyLen, bodyLen, 0) &&
            WinHttpReceiveResponse(hReq, nullptr);
    if (!sent) {
        WinHttpCloseHandle(hReq);
        WinHttpCloseHandle(hConnect);
        WinHttpCloseHandle(hSession);
        return unexpected(makeError(ErrorCategory::System, CommonErrorCode::OperationFailed, "HTTP request failed"));
    }

    DWORD statusCode = 0;
    DWORD statusSize = sizeof(statusCode);
    WinHttpQueryHeaders(
            hReq, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, nullptr, &statusCode, &statusSize, nullptr);
    if (statusCode < 200 || statusCode >= 300) {
        WinHttpCloseHandle(hReq);
        WinHttpCloseHandle(hConnect);
        WinHttpCloseHandle(hSession);
        return unexpected(makeError(
                ErrorCategory::System, CommonErrorCode::OperationFailed, std::format("HTTP status {}", statusCode)));
    }

    std::string out;
    bool        netFailed = false;
    for (;;) {
        DWORD avail = 0;
        if (!WinHttpQueryDataAvailable(hReq, &avail)) {
            netFailed = true;
            break;
        }
        if (avail == 0) {
            break;
        }
        const auto prevSize = out.size();
        out.resize(prevSize + avail);
        DWORD read = 0;
        if (!WinHttpReadData(hReq, out.data() + prevSize, avail, &read)) {
            out.resize(prevSize);
            netFailed = true;
            break;
        }
        if (read == 0) {
            out.resize(prevSize);
            break;
        }
        out.resize(prevSize + read);
    }

    WinHttpCloseHandle(hReq);
    WinHttpCloseHandle(hConnect);
    WinHttpCloseHandle(hSession);
    if (netFailed) {
        return unexpected(
                makeError(ErrorCategory::System, CommonErrorCode::OperationFailed, "HTTP response truncated"));
    }
    return out;
#elif defined(__APPLE__)
    if (!url.starts_with("http://") && !url.starts_with("https://")) {
        return unexpected(makeError(ErrorCategory::System, CommonErrorCode::InvalidArgument, "invalid HTTP URL"));
    }
    ensureCurlInitialized();
    CURL* const curl = ::curl_easy_init();
    if (curl == nullptr) {
        return unexpected(
                makeError(ErrorCategory::System, CommonErrorCode::OperationFailed, "curl_easy_init failed"));
    }

    const auto        envVer    = Host::environment().qqVersion;
    const std::string ua        = std::format("Mozilla/5.0 (Macintosh; Intel Mac OS X 10_15_7) QQ/{}",
                                              envVer.empty() ? "7.0.6" : envVer);
    const std::string urlStr{url};
    const std::string methodStr{method.empty() ? "GET" : method};

    curl_slist* headerList = nullptr;
    for (const auto& [hk, hv]: headers) {
        const std::string line = std::format("{}: {}", hk, hv);
        headerList             = ::curl_slist_append(headerList, line.c_str());
    }

    std::string out;
    ::curl_easy_setopt(curl, CURLOPT_URL, urlStr.c_str());
    ::curl_easy_setopt(curl, CURLOPT_USERAGENT, ua.c_str());
    ::curl_easy_setopt(curl, CURLOPT_CUSTOMREQUEST, methodStr.c_str());
    ::curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 1L);
    ::curl_easy_setopt(curl, CURLOPT_MAXREDIRS, 8L);
    ::curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);
    ::curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT_MS, 15000L);
    ::curl_easy_setopt(curl, CURLOPT_TIMEOUT_MS, 30000L);
    ::curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, &curlWriteStringCallback);
    ::curl_easy_setopt(curl, CURLOPT_WRITEDATA, &out);
    if (headerList != nullptr) {
        ::curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headerList);
    }
    if (!body.empty()) {
        ::curl_easy_setopt(curl, CURLOPT_POSTFIELDS, body.data());
        ::curl_easy_setopt(curl, CURLOPT_POSTFIELDSIZE_LARGE, static_cast<curl_off_t>(body.size()));
    }

    const CURLcode rc         = ::curl_easy_perform(curl);
    long           statusCode = 0;
    (void) ::curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &statusCode);
    if (headerList != nullptr) {
        ::curl_slist_free_all(headerList);
    }
    ::curl_easy_cleanup(curl);

    if (rc != CURLE_OK) {
        return unexpected(makeError(ErrorCategory::System,
                                    CommonErrorCode::OperationFailed,
                                    std::format("HTTP request failed: {}", ::curl_easy_strerror(rc))));
    }
    if (statusCode < 200 || statusCode >= 300) {
        return unexpected(makeError(
                ErrorCategory::System, CommonErrorCode::OperationFailed, std::format("HTTP status {}", statusCode)));
    }
    return out;
#else
    (void) url;
    (void) method;
    (void) headers;
    (void) body;
    return unexpected(makeError(ErrorCategory::System, CommonErrorCode::Unsupported, "HTTP client unsupported"));
#endif
}

auto resolveMediaResource(const std::string_view input, const std::string_view defaultExt)
        -> Expected<ResolvedResource> {
    if (input.empty()) {
        return unexpected(makeError(ErrorCategory::General, CommonErrorCode::InvalidArgument, "media input is empty"));
    }

    const auto normDefaultExt = cleanExtension(defaultExt);
    if (input.starts_with("base64://") || input.starts_with("data:")) {
        std::string_view b64Payload;
        std::string_view mimeExt;
        if (input.starts_with("base64://")) {
            b64Payload = input.substr(9);
        } else {
            const auto comma = input.find(',');
            if (comma == std::string_view::npos) {
                return unexpected(
                        makeError(ErrorCategory::General, CommonErrorCode::InvalidArgument, "malformed data URI"));
            }
            mimeExt    = extFromDataUriHeader(input.substr(5, comma - 5));
            b64Payload = input.substr(comma + 1);
        }
        auto decoded = base64Decode(b64Payload);
        if (!decoded) {
            return unexpected(std::move(decoded).error());
        }
        std::string ext{!mimeExt.empty() ? mimeExt : normDefaultExt};
        if (const auto img = inspectImage(*decoded); img.valid) {
            if (normDefaultExt == "jpg" || normDefaultExt == "png" || normDefaultExt == "img" ||
                normDefaultExt == "bin") {
                ext = img.extension;
            }
        }
        auto tempPath = makeTempResourcePath(ext);
        {
            std::ofstream ofs(tempPath, std::ios::binary | std::ios::trunc);
            if (!ofs) {
                return unexpected(makeError(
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
                return unexpected(makeError(
                        ErrorCategory::Filesystem, CommonErrorCode::OperationFailed, "failed flushing temp media"));
            }
        }
        ResolvedResource res;
        res.localPath  = std::move(tempPath);
        res.fileName   = pathToUtf8(res.localPath.filename());
        res.fileSize   = static_cast<std::int64_t>(decoded->size());
        res.md5Hex     = md5Hex(*decoded);
        res.sha1Hex    = sha1Hex(*decoded);
        res.isTempFile = true;
        return res;
    }

    if (input.starts_with("http://") || input.starts_with("https://")) {
        auto        urlFileName = extractUrlFileName(input);
        std::string ext{normDefaultExt};
        if (!urlFileName.empty()) {
            if (const auto dot = urlFileName.find_last_of('.');
                dot != std::string::npos && dot + 1 < urlFileName.size()) {
                if (normDefaultExt == "bin") {
                    ext = urlFileName.substr(dot + 1);
                }
            }
        }
        auto tempPath   = makeTempResourcePath(ext);
        auto downloaded = downloadHttpToFile(input, tempPath);
        if (!downloaded) {
            return unexpected(std::move(downloaded).error());
        }
        ResolvedResource res;
        res.localPath  = std::move(*downloaded);
        res.isTempFile = true;
        if (!urlFileName.empty()) {
            res.fileName = std::move(urlFileName);
        }
        if (normDefaultExt == "jpg" || normDefaultExt == "png" || normDefaultExt == "img") {
            if (const auto img = inspectImageFile(res.localPath); img.valid) {
                res.fileName = std::format("res_{}.{}", nowEpochMillis(), img.extension);
            }
        }
        if (auto ok = populateHashesAndMeta(res); !ok) {
            return unexpected(std::move(ok).error());
        }
        return res;
    }

    ResolvedResource res;
    res.localPath  = input.starts_with("file://") ? decodeFileUriToPath(input) : utf8ToPath(input);
    res.isTempFile = false;
    auto firstOk   = populateHashesAndMeta(res);
    if (firstOk) {
        return res;
    }

    if (const auto cached = NtStore::instance().lookupMediaElement(input)) {
        if (!cached->sourcePath.empty()) {
            res.localPath = utf8ToPath(cached->sourcePath);
            if (auto ok = populateHashesAndMeta(res); ok) {
                return res;
            }
        }
    }

    return unexpected(std::move(firstOk).error());
}

} // namespace CloverNT::Core::NtEngine
