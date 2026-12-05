#include <CloverNT/API/HostEnv.hpp>
#include <CloverNT/Core/Nt/Protocol/MediaInspector.hpp>
#include <CloverNT/Core/Nt/Store/NtStore.hpp>
#include <CloverNT/Core/Nt/Store/ResourceResolver.hpp>

#include <algorithm>
#include <atomic>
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
#endif

namespace CloverNT::Core::NtEngine {

namespace {

    std::atomic<std::uint64_t> gTempCounter{1};

    [[nodiscard]] auto makeTempResourcePath(const std::string_view ext) -> std::filesystem::path {
        const auto      tempDir = Host::dataDirectory() / "temp_media";
        std::error_code ec;
        std::filesystem::create_directories(tempDir, ec);
        const auto now = nowEpochMillis();
        const auto seq = gTempCounter.fetch_add(1, std::memory_order_relaxed);
        return tempDir / std::format("res_{}_{}.{}", now, seq, ext.empty() ? "bin" : ext);
    }

    [[nodiscard]] auto decodeFileUriToPath(std::string_view uri) -> std::filesystem::path {
        if (uri.starts_with("file:///")) {
            uri.remove_prefix(8);
#if !defined(_WIN32)
            return std::filesystem::path{"/" + std::string{uri}};
#else
            if (uri.size() >= 2 && uri[1] == ':') {
                return std::filesystem::path{std::string{uri}};
            }
            return std::filesystem::path{"/" + std::string{uri}};
#endif
        }
        if (uri.starts_with("file://")) {
            uri.remove_prefix(7);
        }
        std::string decoded;
        decoded.reserve(uri.size());
        auto hexVal = [](const char c) noexcept -> int {
            if (c >= '0' && c <= '9')
                return c - '0';
            if (c >= 'a' && c <= 'f')
                return c - 'a' + 10;
            if (c >= 'A' && c <= 'F')
                return c - 'A' + 10;
            return -1;
        };
        for (std::size_t i = 0; i < uri.size(); ++i) {
            if (uri[i] == '%' && i + 2 < uri.size()) {
                const int hi = hexVal(uri[i + 1]);
                const int lo = hexVal(uri[i + 2]);
                if (hi >= 0 && lo >= 0) {
                    decoded.push_back(static_cast<char>((hi << 4) | lo));
                    i += 2;
                    continue;
                }
            }
            decoded.push_back(uri[i]);
        }
        return std::filesystem::path{decoded};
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
            res.fileName = res.localPath.filename().string();
        }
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
#endif

} // namespace

auto makeFileUri(const std::filesystem::path& path) -> std::string {
    if (path.empty()) {
        return {};
    }
    std::error_code ec;
    auto            absPath = std::filesystem::absolute(path, ec);
    if (ec) {
        absPath = path;
    }
    std::string generic = absPath.generic_string();
    if (generic.empty()) {
        return {};
    }
    if (generic.front() == '/') {
        return "file://" + generic;
    }
    return "file:///" + generic;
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

    const BOOL sent = WinHttpSendRequest(hReq, nullptr, 0, nullptr, 0, 0, 0) && WinHttpReceiveResponse(hReq, nullptr);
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
    for (;;) {
        DWORD avail = 0;
        if (!WinHttpQueryDataAvailable(hReq, &avail) || avail == 0) {
            break;
        }
        const DWORD toRead = (avail < chunk.size()) ? avail : static_cast<DWORD>(chunk.size());
        DWORD       read   = 0;
        if (!WinHttpReadData(hReq, chunk.data(), toRead, &read) || read == 0) {
            break;
        }
        ofs.write(chunk.data(), read);
    }
    ofs.close();

    WinHttpCloseHandle(hReq);
    WinHttpCloseHandle(hConnect);
    WinHttpCloseHandle(hSession);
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

    HINTERNET hSession = WinHttpOpen(L"Mozilla/5.0 (Windows NT 10.0; Win64; x64) QQ/9.9.28",
                                     WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
                                     nullptr,
                                     nullptr,
                                     0);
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
    HINTERNET          hReq    = WinHttpOpenRequest(hConnect,
                                                    wMethod.c_str(),
                                                    pathAndQuery.c_str(),
                                                    nullptr,
                                                    WINHTTP_NO_REFERER,
                                                    WINHTTP_DEFAULT_ACCEPT_TYPES,
                                                    flags);
    if (!hReq) {
        WinHttpCloseHandle(hConnect);
        WinHttpCloseHandle(hSession);
        return unexpected(
                makeError(ErrorCategory::System, CommonErrorCode::OperationFailed, "WinHttpOpenRequest failed"));
    }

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
    for (;;) {
        DWORD avail = 0;
        if (!WinHttpQueryDataAvailable(hReq, &avail) || avail == 0) {
            break;
        }
        const auto prevSize = out.size();
        out.resize(prevSize + avail);
        DWORD read = 0;
        if (!WinHttpReadData(hReq, out.data() + prevSize, avail, &read) || read == 0) {
            out.resize(prevSize);
            break;
        }
        out.resize(prevSize + read);
    }

    WinHttpCloseHandle(hReq);
    WinHttpCloseHandle(hConnect);
    WinHttpCloseHandle(hSession);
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

    std::string_view b64Payload;
    if (input.starts_with("base64://")) {
        b64Payload = input.substr(9);
    } else if (input.starts_with("data:")) {
        if (const auto comma = input.find(','); comma != std::string_view::npos) {
            b64Payload = input.substr(comma + 1);
        }
    }
    if (!b64Payload.empty()) {
        auto decoded = base64Decode(b64Payload);
        if (!decoded) {
            return unexpected(std::move(decoded).error());
        }
        std::string ext{defaultExt};
        if (defaultExt == "jpg" || defaultExt == "png" || defaultExt == "img") {
            ext = inspectImage(*decoded).extension;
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
        }
        ResolvedResource res;
        res.localPath  = std::move(tempPath);
        res.fileName   = res.localPath.filename().string();
        res.fileSize   = static_cast<std::int64_t>(decoded->size());
        res.md5Hex     = md5Hex(*decoded);
        res.sha1Hex    = sha1Hex(*decoded);
        res.isTempFile = true;
        return res;
    }

    if (input.starts_with("http://") || input.starts_with("https://")) {
        auto tempPath   = makeTempResourcePath(defaultExt);
        auto downloaded = downloadHttpToFile(input, tempPath);
        if (!downloaded) {
            return unexpected(std::move(downloaded).error());
        }
        ResolvedResource res;
        res.localPath  = std::move(*downloaded);
        res.isTempFile = true;
        if (auto ok = populateHashesAndMeta(res); !ok) {
            return unexpected(std::move(ok).error());
        }
        return res;
    }

    ResolvedResource res;
    res.localPath =
            input.starts_with("file://") ? decodeFileUriToPath(input) : std::filesystem::path{std::string{input}};
    res.isTempFile = false;
    if (auto ok = populateHashesAndMeta(res); ok) {
        return res;
    }

    if (const auto cached = NtStore::instance().lookupMediaElement(input)) {
        if (!cached->sourcePath.empty()) {
            res.localPath = std::filesystem::path{cached->sourcePath};
            if (auto ok = populateHashesAndMeta(res); ok) {
                return res;
            }
        }
    }

    return populateHashesAndMeta(res).transform([&] { return std::move(res); });
}

} // namespace CloverNT::Core::NtEngine
