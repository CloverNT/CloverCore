#include <CloverNT/API/HostEnv.hpp>
#include <CloverNT/API/Utils/String.hpp>
#include <CloverNT/Core/Utils/HttpClient.hpp>

#include <algorithm>
#include <format>
#include <fstream>
#include <mutex>
#include <system_error>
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
#elif defined(__APPLE__) || defined(CloverNT_HAS_CURL)
    #include <curl/curl.h>
    #define CLOVER_USE_CURL 1
#endif

namespace CloverNT::Core::Utils {

namespace {

    [[nodiscard]] auto DefaultUserAgent() -> std::string {
        const auto envVer = Host::GetEnvironment().qqVersion;
#if defined(_WIN32)
        return std::format("Mozilla/5.0 (Windows NT 10.0; Win64; x64) QQ/{}", envVer.empty() ? "9.9.38" : envVer);
#elif defined(__APPLE__)
        return std::format("Mozilla/5.0 (Macintosh; Intel Mac OS X 10_15_7) QQ/{}", envVer.empty() ? "7.0.6" : envVer);
#else
        return std::format("Mozilla/5.0 (X11; Linux x86_64) QQ/{}", envVer.empty() ? "3.2.15" : envVer);
#endif
    }

#if defined(_WIN32)
    [[nodiscard]] auto Utf8ToWide(const std::string_view str) -> std::wstring {
        if (str.empty()) {
            return {};
        }
        const int needed = MultiByteToWideChar(CP_UTF8, 0, str.data(), static_cast<int>(str.size()), nullptr, 0);
        if (needed <= 0) {
            return {};
        }
        std::wstring out(static_cast<std::size_t>(needed), L'\0');
        MultiByteToWideChar(CP_UTF8, 0, str.data(), static_cast<int>(str.size()), out.data(), needed);
        return out;
    }

    [[nodiscard]] auto WideToUtf8(const std::wstring_view str) -> std::string {
        if (str.empty()) {
            return {};
        }
        const int needed =
                WideCharToMultiByte(CP_UTF8, 0, str.data(), static_cast<int>(str.size()), nullptr, 0, nullptr, nullptr);
        if (needed <= 0) {
            return {};
        }
        std::string out(static_cast<std::size_t>(needed), '\0');
        WideCharToMultiByte(CP_UTF8, 0, str.data(), static_cast<int>(str.size()), out.data(), needed, nullptr, nullptr);
        return out;
    }

    struct ScopedWinHttpHandle {
        HINTERNET handle{nullptr};

        explicit ScopedWinHttpHandle(HINTERNET h = nullptr) noexcept : handle(h) {}
        ~ScopedWinHttpHandle() noexcept {
            if (handle != nullptr) {
                ::WinHttpCloseHandle(handle);
            }
        }
        ScopedWinHttpHandle(const ScopedWinHttpHandle&)            = delete;
        ScopedWinHttpHandle& operator=(const ScopedWinHttpHandle&) = delete;

        explicit operator bool() const noexcept {
            return handle != nullptr;
        }
        [[nodiscard]] auto get() const noexcept -> HINTERNET {
            return handle;
        }
    };

    class PooledWinHttpSession {
    public:
        ~PooledWinHttpSession() noexcept {
            std::lock_guard lock(mMutex);
            if (mSession != nullptr) {
                ::WinHttpCloseHandle(mSession);
                mSession = nullptr;
            }
        }

        [[nodiscard]] auto handle() -> HINTERNET {
            std::lock_guard lock(mMutex);
            if (mSession == nullptr) {
                const std::wstring ua = Utf8ToWide(DefaultUserAgent());
                mSession              = WinHttpOpen(ua.c_str(), WINHTTP_ACCESS_TYPE_DEFAULT_PROXY, nullptr, nullptr, 0);
                if (mSession != nullptr) {
                    DWORD maxConns = 16;
                    WinHttpSetOption(mSession, WINHTTP_OPTION_MAX_CONNS_PER_SERVER, &maxConns, sizeof(maxConns));
                }
            }
            return mSession;
        }

    private:
        std::mutex mMutex;
        HINTERNET  mSession{nullptr};
    };

    auto SharedWinHttpSession() -> PooledWinHttpSession& {
        static PooledWinHttpSession session{};
        return session;
    }

    struct ParsedWinUrl {
        std::wstring    host;
        std::wstring    pathAndQuery;
        INTERNET_PORT   port{};
        INTERNET_SCHEME scheme{};
    };

    [[nodiscard]] auto ParseWinHttpUrl(const std::string_view url) -> Expected<ParsedWinUrl> {
        const std::wstring wUrl = Utf8ToWide(url);
        URL_COMPONENTS     comp{};
        comp.dwStructSize      = sizeof(comp);
        comp.dwHostNameLength  = static_cast<DWORD>(-1);
        comp.dwUrlPathLength   = static_cast<DWORD>(-1);
        comp.dwExtraInfoLength = static_cast<DWORD>(-1);
        if (!WinHttpCrackUrl(wUrl.c_str(), static_cast<DWORD>(wUrl.size()), 0, &comp)) {
            return Unexpected(MakeError(ErrorCategory::System, CommonErrorCode::InvalidArgument, "invalid HTTP URL"));
        }
        ParsedWinUrl parsed{};
        parsed.host.assign(comp.lpszHostName, comp.dwHostNameLength);
        parsed.pathAndQuery.assign(comp.lpszUrlPath, comp.dwUrlPathLength);
        if (comp.dwExtraInfoLength > 0 && comp.lpszExtraInfo != nullptr) {
            parsed.pathAndQuery.append(comp.lpszExtraInfo, comp.dwExtraInfoLength);
        }
        if (parsed.pathAndQuery.empty()) {
            parsed.pathAndQuery = L"/";
        }
        parsed.port   = comp.nPort;
        parsed.scheme = comp.nScheme;
        return parsed;
    }

    void CollectWinHttpResponseHeaders(HINTERNET hReq, std::vector<std::pair<std::string, std::string>>& out) {
        DWORD byteLen = 0;
        ::WinHttpQueryHeaders(
                hReq, WINHTTP_QUERY_RAW_HEADERS_CRLF, WINHTTP_HEADER_NAME_BY_INDEX, nullptr, &byteLen, nullptr);
        if (byteLen == 0) {
            return;
        }
        std::wstring raw(byteLen / sizeof(wchar_t) + 1, L'\0');
        if (!::WinHttpQueryHeaders(hReq,
                                   WINHTTP_QUERY_RAW_HEADERS_CRLF,
                                   WINHTTP_HEADER_NAME_BY_INDEX,
                                   raw.data(),
                                   &byteLen,
                                   nullptr)) {
            return;
        }
        const std::string utf8 = WideToUtf8(std::wstring_view{raw.data(), byteLen / sizeof(wchar_t)});
        std::size_t       pos  = 0;
        while (pos < utf8.size()) {
            const auto eol  = utf8.find("\r\n", pos);
            const auto line = eol == std::string::npos ? std::string_view{utf8}.substr(pos)
                                                       : std::string_view{utf8}.substr(pos, eol - pos);
            pos             = eol == std::string::npos ? utf8.size() : eol + 2;
            const auto col  = line.find(':');
            if (col == std::string_view::npos || col == 0) {
                continue;
            }
            auto key = line.substr(0, col);
            auto val = line.substr(col + 1);
            while (!val.empty() && (val.front() == ' ' || val.front() == '\t')) {
                val.remove_prefix(1);
            }
            out.emplace_back(std::string{key}, std::string{val});
        }
    }
#elif defined(CLOVER_USE_CURL)
    class CurlGlobalGuard {
    public:
        CurlGlobalGuard() noexcept {
            mOk = (::curl_global_init(CURL_GLOBAL_DEFAULT) == CURLE_OK);
        }
        ~CurlGlobalGuard() noexcept {
            if (mOk) {
                ::curl_global_cleanup();
            }
        }
        [[nodiscard]] bool ok() const noexcept {
            return mOk;
        }

    private:
        bool mOk{false};
    };

    bool EnsureCurlReady() noexcept {
        static CurlGlobalGuard guard{};
        return guard.ok();
    }

    struct CurlStringSink {
        std::string* out{};
        std::size_t  maxBytes{};
        bool         overflowed{false};
    };

    auto CurlWriteStringCallback(char* const ptr, const std::size_t size, const std::size_t nmemb, void* const userdata)
            -> std::size_t {
        const std::size_t total = size * nmemb;
        auto* const       sink  = static_cast<CurlStringSink*>(userdata);
        if (sink == nullptr || sink->out == nullptr) {
            return 0;
        }
        if (total > sink->maxBytes || sink->out->size() > sink->maxBytes - total) {
            sink->overflowed = true;
            return 0;
        }
        sink->out->append(ptr, total);
        return total;
    }

    auto CurlHeaderCallback(char* const ptr, const std::size_t size, const std::size_t nmemb, void* const userdata)
            -> std::size_t {
        const std::size_t total = size * nmemb;
        auto* const       out   = static_cast<std::vector<std::pair<std::string, std::string>>*>(userdata);
        if (out == nullptr) {
            return total;
        }
        std::string_view line{ptr, total};
        while (!line.empty() && (line.back() == '\r' || line.back() == '\n')) {
            line.remove_suffix(1);
        }
        if (const auto col = line.find(':'); col != std::string_view::npos && col > 0) {
            auto key = line.substr(0, col);
            auto val = line.substr(col + 1);
            while (!val.empty() && (val.front() == ' ' || val.front() == '\t')) {
                val.remove_prefix(1);
            }
            out->emplace_back(std::string{key}, std::string{val});
        }
        return total;
    }

    auto CurlWriteStreamCallback(char* const ptr, const std::size_t size, const std::size_t nmemb, void* const userdata)
            -> std::size_t {
        const std::size_t total = size * nmemb;
        auto* const       ofs   = static_cast<std::ofstream*>(userdata);
        if (ofs == nullptr || !(*ofs)) {
            return 0;
        }
        ofs->write(ptr, static_cast<std::streamsize>(total));
        return (*ofs) ? total : 0;
    }
#endif

} // namespace

auto HttpRequest(const std::string_view url, const HttpRequestOptions& options) -> Expected<HttpResponse> {
#if defined(_WIN32)
    auto parsed = ParseWinHttpUrl(url);
    if (!parsed) {
        return Unexpected(std::move(parsed).error());
    }
    HINTERNET hSession = SharedWinHttpSession().handle();
    if (hSession == nullptr) {
        return Unexpected(MakeError(ErrorCategory::System, CommonErrorCode::OperationFailed, "WinHttpOpen failed"));
    }

    const ScopedWinHttpHandle hConnect(WinHttpConnect(hSession, parsed->host.c_str(), parsed->port, 0));
    if (!hConnect) {
        return Unexpected(MakeError(ErrorCategory::System, CommonErrorCode::OperationFailed, "WinHttpConnect failed"));
    }
    const DWORD               flags   = parsed->scheme == INTERNET_SCHEME_HTTPS ? WINHTTP_FLAG_SECURE : 0;
    const std::wstring        wMethod = Utf8ToWide(options.method.empty() ? "GET" : options.method);
    const ScopedWinHttpHandle hReq(WinHttpOpenRequest(
            hConnect.get(), wMethod.c_str(), parsed->pathAndQuery.c_str(), nullptr, nullptr, nullptr, flags));
    if (!hReq) {
        return Unexpected(
                MakeError(ErrorCategory::System, CommonErrorCode::OperationFailed, "WinHttpOpenRequest failed"));
    }

    ::WinHttpSetTimeouts(hReq.get(),
                         static_cast<int>(options.connectTimeoutMs),
                         static_cast<int>(options.connectTimeoutMs),
                         static_cast<int>(options.timeoutMs),
                         static_cast<int>(options.timeoutMs));
    if (!options.followRedirects) {
        DWORD policy = WINHTTP_OPTION_REDIRECT_POLICY_NEVER;
        WinHttpSetOption(hReq.get(), WINHTTP_OPTION_REDIRECT_POLICY, &policy, sizeof(policy));
    }
    if (!options.userAgent.empty()) {
        const std::wstring uaLine = Utf8ToWide(std::format("User-Agent: {}\r\n", options.userAgent));
        WinHttpAddRequestHeaders(hReq.get(),
                                 uaLine.c_str(),
                                 static_cast<DWORD>(uaLine.size()),
                                 WINHTTP_ADDREQ_FLAG_ADD | WINHTTP_ADDREQ_FLAG_REPLACE);
    }
    for (const auto& [hk, hv]: options.headers) {
        const std::wstring hLine = Utf8ToWide(std::format("{}: {}\r\n", hk, hv));
        WinHttpAddRequestHeaders(hReq.get(),
                                 hLine.c_str(),
                                 static_cast<DWORD>(hLine.size()),
                                 WINHTTP_ADDREQ_FLAG_ADD | WINHTTP_ADDREQ_FLAG_REPLACE);
    }

    const auto bodyLen = static_cast<DWORD>(options.body.size());
    const auto sent    = WinHttpSendRequest(hReq.get(),
                                            nullptr,
                                            0,
                                            bodyLen > 0 ? const_cast<char*>(options.body.data()) : nullptr,
                                            bodyLen,
                                            bodyLen,
                                            0) &&
                         WinHttpReceiveResponse(hReq.get(), nullptr);
    if (!sent) {
        return Unexpected(MakeError(ErrorCategory::System, CommonErrorCode::OperationFailed, "HTTP request failed"));
    }

    HttpResponse response{};
    DWORD        statusCode = 0;
    DWORD        statusSize = sizeof(statusCode);
    WinHttpQueryHeaders(hReq.get(),
                        WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                        nullptr,
                        &statusCode,
                        &statusSize,
                        nullptr);
    response.statusCode = static_cast<std::int32_t>(statusCode);
    CollectWinHttpResponseHeaders(hReq.get(), response.responseHeaders);

    for (;;) {
        DWORD avail = 0;
        if (!WinHttpQueryDataAvailable(hReq.get(), &avail)) {
            return Unexpected(
                    MakeError(ErrorCategory::System, CommonErrorCode::OperationFailed, "HTTP response truncated"));
        }
        if (avail == 0) {
            break;
        }
        if (avail > options.maxResponseBytes || response.body.size() > options.maxResponseBytes - avail) {
            return Unexpected(MakeError(
                    ErrorCategory::System, CommonErrorCode::OperationFailed, "HTTP response exceeds maximum size"));
        }
        const auto prevSize = response.body.size();
        response.body.resize(prevSize + avail);
        DWORD read = 0;
        if (!WinHttpReadData(hReq.get(), response.body.data() + prevSize, avail, &read)) {
            return Unexpected(
                    MakeError(ErrorCategory::System, CommonErrorCode::OperationFailed, "HTTP response truncated"));
        }
        response.body.resize(prevSize + read);
        if (read == 0) {
            break;
        }
    }
    return response;
#elif defined(CLOVER_USE_CURL)
    if (!url.starts_with("http://") && !url.starts_with("https://")) {
        return Unexpected(MakeError(ErrorCategory::System, CommonErrorCode::InvalidArgument, "invalid HTTP URL"));
    }
    if (!EnsureCurlReady()) {
        return Unexpected(
                MakeError(ErrorCategory::System, CommonErrorCode::OperationFailed, "curl_global_init failed"));
    }
    struct ScopedCurl {
        CURL* handle{};
        ~ScopedCurl() noexcept {
            if (handle != nullptr) {
                ::curl_easy_cleanup(handle);
            }
        }
    };
    struct ScopedCurlSlist {
        curl_slist* list{};
        ~ScopedCurlSlist() noexcept {
            if (list != nullptr) {
                ::curl_slist_free_all(list);
            }
        }
    };

    ScopedCurl curlGuard{::curl_easy_init()};
    if (curlGuard.handle == nullptr) {
        return Unexpected(MakeError(ErrorCategory::System, CommonErrorCode::OperationFailed, "curl_easy_init failed"));
    }
    CURL* const curl = curlGuard.handle;

    const std::string ua = options.userAgent.empty() ? DefaultUserAgent() : std::string{options.userAgent};
    const std::string urlStr{url};
    const std::string methodStr{options.method.empty() ? "GET" : options.method};

    ScopedCurlSlist headerGuard{};
    for (const auto& [hk, hv]: options.headers) {
        const std::string line = std::format("{}: {}", hk, hv);
        curl_slist* const next = ::curl_slist_append(headerGuard.list, line.c_str());
        if (next == nullptr) {
            return Unexpected(
                    MakeError(ErrorCategory::System, CommonErrorCode::OperationFailed, "curl_slist_append failed"));
        }
        headerGuard.list = next;
    }

    HttpResponse   response{};
    CurlStringSink sink{.out = &response.body, .maxBytes = options.maxResponseBytes};

    ::curl_easy_setopt(curl, CURLOPT_URL, urlStr.c_str());
    ::curl_easy_setopt(curl, CURLOPT_USERAGENT, ua.c_str());
    ::curl_easy_setopt(curl, CURLOPT_CUSTOMREQUEST, methodStr.c_str());
    ::curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, options.followRedirects ? 1L : 0L);
    ::curl_easy_setopt(curl, CURLOPT_MAXREDIRS, 8L);
    ::curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);
    ::curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT_MS, static_cast<long>(options.connectTimeoutMs));
    ::curl_easy_setopt(curl, CURLOPT_TIMEOUT_MS, static_cast<long>(options.timeoutMs));
    ::curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, &CurlWriteStringCallback);
    ::curl_easy_setopt(curl, CURLOPT_WRITEDATA, &sink);
    ::curl_easy_setopt(curl, CURLOPT_HEADERFUNCTION, &CurlHeaderCallback);
    ::curl_easy_setopt(curl, CURLOPT_HEADERDATA, &response.responseHeaders);
    if (headerGuard.list != nullptr) {
        ::curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headerGuard.list);
    }
    if (!options.body.empty()) {
        ::curl_easy_setopt(curl, CURLOPT_POSTFIELDS, options.body.data());
        ::curl_easy_setopt(curl, CURLOPT_POSTFIELDSIZE_LARGE, static_cast<curl_off_t>(options.body.size()));
    }

    const CURLcode rc         = ::curl_easy_perform(curl);
    long           statusCode = 0;
    (void) ::curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &statusCode);

    if (sink.overflowed) {
        return Unexpected(MakeError(
                ErrorCategory::System, CommonErrorCode::OperationFailed, "HTTP response exceeds maximum size"));
    }
    if (rc != CURLE_OK) {
        return Unexpected(MakeError(ErrorCategory::System,
                                    CommonErrorCode::OperationFailed,
                                    std::format("HTTP request failed: {}", ::curl_easy_strerror(rc))));
    }
    response.statusCode = static_cast<std::int32_t>(statusCode);
    return response;
#else
    (void) url;
    (void) options;
    return Unexpected(MakeError(ErrorCategory::System, CommonErrorCode::Unsupported, "HTTP client unsupported"));
#endif
}

auto HttpRequestUtf8(const std::string_view                                     url,
                     const std::string_view                                     method,
                     const std::span<const std::pair<std::string, std::string>> headers,
                     const std::string_view                                     body) -> Expected<std::string> {
    auto res = HttpRequest(url,
                           HttpRequestOptions{
                                   .method  = method,
                                   .headers = headers,
                                   .body    = body,
                           });
    if (!res) {
        return Unexpected(std::move(res).error());
    }
    if (res->statusCode < 200 || res->statusCode >= 300) {
        return Unexpected(MakeError(ErrorCategory::System,
                                    CommonErrorCode::OperationFailed,
                                    std::format("HTTP status {}", res->statusCode)));
    }
    return std::move(res->body);
}

auto DownloadHttpToFile(const std::string_view       url,
                        const std::filesystem::path& destPath,
                        const std::uint32_t          timeoutMs) -> Expected<std::filesystem::path> {
#if defined(_WIN32)
    auto parsed = ParseWinHttpUrl(url);
    if (!parsed) {
        return Unexpected(std::move(parsed).error());
    }
    HINTERNET hSession = SharedWinHttpSession().handle();
    if (hSession == nullptr) {
        return Unexpected(MakeError(ErrorCategory::System, CommonErrorCode::OperationFailed, "WinHttpOpen failed"));
    }
    const ScopedWinHttpHandle hConnect(WinHttpConnect(hSession, parsed->host.c_str(), parsed->port, 0));
    if (!hConnect) {
        return Unexpected(MakeError(ErrorCategory::System, CommonErrorCode::OperationFailed, "WinHttpConnect failed"));
    }
    const DWORD               flags = parsed->scheme == INTERNET_SCHEME_HTTPS ? WINHTTP_FLAG_SECURE : 0;
    const ScopedWinHttpHandle hReq(
            WinHttpOpenRequest(hConnect.get(), L"GET", parsed->pathAndQuery.c_str(), nullptr, nullptr, nullptr, flags));
    if (!hReq) {
        return Unexpected(
                MakeError(ErrorCategory::System, CommonErrorCode::OperationFailed, "WinHttpOpenRequest failed"));
    }

    WinHttpSetTimeouts(hReq.get(), 10000, 15000, static_cast<int>(timeoutMs), static_cast<int>(timeoutMs));
    if (const BOOL sent = WinHttpSendRequest(hReq.get(), nullptr, 0, nullptr, 0, 0, 0) &&
                          ::WinHttpReceiveResponse(hReq.get(), nullptr);
        !sent) {
        return Unexpected(MakeError(ErrorCategory::System, CommonErrorCode::OperationFailed, "HTTP request failed"));
    }

    DWORD statusCode = 0;
    DWORD statusSize = sizeof(statusCode);
    WinHttpQueryHeaders(hReq.get(),
                        WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                        nullptr,
                        &statusCode,
                        &statusSize,
                        nullptr);
    if (statusCode < 200 || statusCode >= 300) {
        return Unexpected(MakeError(
                ErrorCategory::System, CommonErrorCode::OperationFailed, std::format("HTTP status {}", statusCode)));
    }

    if (destPath.has_parent_path()) {
        std::error_code ec;
        std::filesystem::create_directories(destPath.parent_path(), ec);
    }
    std::ofstream ofs(destPath, std::ios::binary | std::ios::trunc);
    if (!ofs) {
        return Unexpected(
                MakeError(ErrorCategory::Filesystem, CommonErrorCode::OperationFailed, "cannot open output file"));
    }

    std::vector<char> chunk(32768);
    bool              ioFailed = false;
    for (;;) {
        DWORD avail = 0;
        if (!WinHttpQueryDataAvailable(hReq.get(), &avail)) {
            ioFailed = true;
            break;
        }
        if (avail == 0) {
            break;
        }
        const DWORD toRead = (avail < chunk.size()) ? avail : static_cast<DWORD>(chunk.size());
        DWORD       read   = 0;
        if (!WinHttpReadData(hReq.get(), chunk.data(), toRead, &read)) {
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

    if (ioFailed) {
        std::error_code ec;
        std::filesystem::remove(destPath, ec);
        return Unexpected(MakeError(
                ErrorCategory::System, CommonErrorCode::OperationFailed, "HTTP stream truncated or disk error"));
    }
    return destPath;
#elif defined(CLOVER_USE_CURL)
    if (!url.starts_with("http://") && !url.starts_with("https://")) {
        return Unexpected(MakeError(ErrorCategory::System, CommonErrorCode::InvalidArgument, "invalid HTTP URL"));
    }
    if (!EnsureCurlReady()) {
        return Unexpected(
                MakeError(ErrorCategory::System, CommonErrorCode::OperationFailed, "curl_global_init failed"));
    }
    CURL* const curl = ::curl_easy_init();
    if (curl == nullptr) {
        return Unexpected(MakeError(ErrorCategory::System, CommonErrorCode::OperationFailed, "curl_easy_init failed"));
    }

    if (destPath.has_parent_path()) {
        std::error_code ec;
        std::filesystem::create_directories(destPath.parent_path(), ec);
    }
    std::ofstream ofs(destPath, std::ios::binary | std::ios::trunc);
    if (!ofs) {
        ::curl_easy_cleanup(curl);
        return Unexpected(
                MakeError(ErrorCategory::Filesystem, CommonErrorCode::OperationFailed, "cannot open output file"));
    }

    const std::string urlStr{url};
    const std::string ua = DefaultUserAgent();
    ::curl_easy_setopt(curl, CURLOPT_URL, urlStr.c_str());
    ::curl_easy_setopt(curl, CURLOPT_USERAGENT, ua.c_str());
    ::curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 1L);
    ::curl_easy_setopt(curl, CURLOPT_MAXREDIRS, 8L);
    ::curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);
    ::curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT_MS, 15000L);
    ::curl_easy_setopt(curl, CURLOPT_TIMEOUT_MS, static_cast<long>(timeoutMs));
    ::curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, &CurlWriteStreamCallback);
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
        return Unexpected(MakeError(ErrorCategory::System,
                                    CommonErrorCode::OperationFailed,
                                    std::format("HTTP request failed: {}", ::curl_easy_strerror(rc))));
    }
    if (statusCode < 200 || statusCode >= 300) {
        std::error_code ec;
        std::filesystem::remove(destPath, ec);
        return Unexpected(MakeError(
                ErrorCategory::System, CommonErrorCode::OperationFailed, std::format("HTTP status {}", statusCode)));
    }
    if (!diskOk) {
        std::error_code ec;
        std::filesystem::remove(destPath, ec);
        return Unexpected(MakeError(
                ErrorCategory::Filesystem, CommonErrorCode::OperationFailed, "HTTP stream disk flush failed"));
    }
    return destPath;
#else
    (void) url;
    (void) destPath;
    (void) timeoutMs;
    return Unexpected(MakeError(ErrorCategory::System, CommonErrorCode::Unsupported, "HTTP download unsupported"));
#endif
}

} // namespace CloverNT::Core::Utils
