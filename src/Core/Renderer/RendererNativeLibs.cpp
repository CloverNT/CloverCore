#include <CloverNT/Core/Renderer/RendererNativeLibs.hpp>

#include <CloverNT/API/Utils/String.hpp>
#include <CloverNT/Core/Bridge/NativeBridgeIpc.hpp>

#include <atomic>
#include <cstdlib>
#include <cstring>
#include <format>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <unordered_set>
#include <vector>

#if defined(_WIN32)
    #ifndef WIN32_LEAN_AND_MEAN
        #define WIN32_LEAN_AND_MEAN
    #endif
    #ifndef NOMINMAX
        #define NOMINMAX
    #endif
    #include <windows.h>
#else
    #include <unistd.h>
#endif

namespace CloverNT::Core::Renderer {
namespace {

    constexpr std::uint32_t kHeaderMagic   = 0x43524E4Cu; // 'CRNL'
    constexpr std::uint32_t kHeaderVersion = 1u;

    struct alignas(8) ShmHeader {
        std::uint32_t magic;
        std::uint32_t version;
        std::uint32_t seq; // atomic seqlock: odd = writer active, even = consistent
        std::uint32_t payloadBytes;
    };
    static_assert(sizeof(ShmHeader) == 16);

    constexpr std::size_t kMaxPayloadBytes = kRendererNativeLibsShmSize - sizeof(ShmHeader);

#if defined(_WIN32)
    constexpr wchar_t kEnvVarWide[] = L"CLOVERNT_RENDERER_NATIVE_LIBS";
    constexpr char    kEnvSep       = ';';
#else
    constexpr char kEnvVar[] = "CLOVERNT_RENDERER_NATIVE_LIBS";
    constexpr char kEnvSep   = ':';
#endif

    struct PublisherState {
        std::mutex                                     mutex;
        std::shared_ptr<BridgeIpc::NativeSharedMemory> shm;
        std::uint32_t                                  seq{0};
    };

    auto GetPublisherState() -> PublisherState& {
        static PublisherState state;
        return state;
    }

    [[nodiscard]] auto ResolveMainPid(const std::uint32_t overridePid) noexcept -> std::uint32_t {
        if (overridePid != 0) {
            return overridePid;
        }
        std::uint32_t targetPid = 0;
#if defined(_WIN32)
        char envBuf[32]{};
        if (GetEnvironmentVariableA("CLOVERNT_MAIN_PID", envBuf, sizeof(envBuf)) > 0 && envBuf[0] != '\0') {
            targetPid = static_cast<std::uint32_t>(std::strtoul(envBuf, nullptr, 10));
        }
#else
        if (const char* envPid = std::getenv("CLOVERNT_MAIN_PID"); envPid != nullptr && envPid[0] != '\0') {
            targetPid = static_cast<std::uint32_t>(std::strtoul(envPid, nullptr, 10));
        }
#endif
        if (targetPid == 0) {
            targetPid = BridgeIpc::ParentProcessId();
        }
        return targetPid;
    }

    void SetEnvList(const std::vector<std::string>& utf8Paths) noexcept {
        try {
            std::string joined;
            for (const auto& p: utf8Paths) {
                if (!joined.empty()) {
                    joined.push_back(kEnvSep);
                }
                joined += p;
            }
#if defined(_WIN32)
            if (joined.empty()) {
                SetEnvironmentVariableW(kEnvVarWide, nullptr);
            } else {
                const int needed =
                        MultiByteToWideChar(CP_UTF8, 0, joined.data(), static_cast<int>(joined.size()), nullptr, 0);
                if (needed > 0) {
                    std::wstring wide(static_cast<std::size_t>(needed), L'\0');
                    MultiByteToWideChar(
                            CP_UTF8, 0, joined.data(), static_cast<int>(joined.size()), wide.data(), needed);
                    SetEnvironmentVariableW(kEnvVarWide, wide.c_str());
                }
            }
#else
            if (joined.empty()) {
                (void) ::unsetenv(kEnvVar);
            } else {
                (void) ::setenv(kEnvVar, joined.c_str(), 1);
            }
#endif
        } catch (...) {}
    }

    [[nodiscard]] auto ParseNulPayload(const std::span<const char> payload) -> std::vector<std::filesystem::path> {
        std::vector<std::filesystem::path> out;
        std::unordered_set<std::string>    seen;
        std::size_t                        pos = 0;
        while (pos < payload.size()) {
            const void* nul = std::memchr(payload.data() + pos, '\0', payload.size() - pos);
            const auto  end = nul != nullptr ? static_cast<std::size_t>(static_cast<const char*>(nul) - payload.data())
                                             : payload.size();
            if (end > pos) {
                std::string entry(payload.data() + pos, end - pos);
                if (seen.emplace(entry).second) {
                    out.push_back(Utils::Utf8ToPath(entry));
                }
            }
            pos = end + 1u;
        }
        return out;
    }

    [[nodiscard]] auto ReadEnvFallback() -> std::vector<std::filesystem::path> {
        std::vector<std::filesystem::path> out;
        std::unordered_set<std::string>    seen;
        std::string                        raw;
#if defined(_WIN32)
        const DWORD len = GetEnvironmentVariableW(kEnvVarWide, nullptr, 0);
        if (len <= 1) {
            return out;
        }
        std::wstring wide(len, L'\0');
        const DWORD  got = GetEnvironmentVariableW(kEnvVarWide, wide.data(), len);
        if (got == 0) {
            return out;
        }
        wide.resize(got);
        const int utf8Len = WideCharToMultiByte(
                CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()), nullptr, 0, nullptr, nullptr);
        if (utf8Len <= 0) {
            return out;
        }
        raw.resize(static_cast<std::size_t>(utf8Len));
        WideCharToMultiByte(
                CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()), raw.data(), utf8Len, nullptr, nullptr);
#else
        const char* envVal = std::getenv(kEnvVar);
        if (envVal == nullptr || envVal[0] == '\0') {
            return out;
        }
        raw.assign(envVal);
#endif
        std::size_t pos = 0;
        while (pos < raw.size()) {
            const auto sep = raw.find(kEnvSep, pos);
            const auto end = sep == std::string::npos ? raw.size() : sep;
            if (end > pos) {
                std::string entry = raw.substr(pos, end - pos);
                if (seen.emplace(entry).second) {
                    out.push_back(Utils::Utf8ToPath(entry));
                }
            }
            pos = sep == std::string::npos ? raw.size() : sep + 1u;
        }
        return out;
    }

} // namespace

auto RendererNativeLibsShmName(const std::uint32_t mainPid) -> std::string {
#if defined(_WIN32)
    return std::format(R"(Local\CloverNT_RendererNativeLibs_{})", mainPid);
#else
    return std::format("/clovernt_rnl_{}_{}", static_cast<unsigned>(::getuid()), mainPid);
#endif
}

void PublishRendererNativeLibs(const std::span<const std::filesystem::path> paths) {
    std::vector<std::string>        uniqueUtf8;
    std::unordered_set<std::string> seen;
    uniqueUtf8.reserve(paths.size());
    for (const auto& p: paths) {
        if (p.empty()) {
            continue;
        }
        std::string u8 = Utils::PathToUtf8(p);
        if (!u8.empty() && seen.emplace(u8).second) {
            uniqueUtf8.push_back(std::move(u8));
        }
    }

    std::vector<char> payload;
    for (const auto& entry: uniqueUtf8) {
        if (payload.size() + entry.size() + 1u > kMaxPayloadBytes) {
            break;
        }
        payload.insert(payload.end(), entry.begin(), entry.end());
        payload.push_back('\0');
    }

    auto& [mutex, shm, seq] = GetPublisherState();
    std::lock_guard lock(mutex);

    SetEnvList(uniqueUtf8);

    if (!shm) {
        const auto osName  = RendererNativeLibsShmName(BridgeIpc::CurrentProcessId());
        auto       created = BridgeIpc::NativeSharedMemory::create(osName, kRendererNativeLibsShmSize);
        if (!created) {
            return;
        }
        shm = std::move(*created);
        std::memset(shm->data(), 0, sizeof(ShmHeader));
    }

    auto* const hdr = reinterpret_cast<ShmHeader*>(shm->data());
    auto* const dst = reinterpret_cast<char*>(shm->data() + sizeof(ShmHeader));

    seq = seq + 1u | 1u; // odd = write in progress
    std::atomic_ref(hdr->seq).store(seq, std::memory_order_release);
    std::atomic_thread_fence(std::memory_order_acq_rel);

    hdr->magic        = kHeaderMagic;
    hdr->version      = kHeaderVersion;
    hdr->payloadBytes = static_cast<std::uint32_t>(payload.size());
    if (!payload.empty()) {
        std::memcpy(dst, payload.data(), payload.size());
    }

    std::atomic_thread_fence(std::memory_order_release);
    ++seq; // even = consistent
    std::atomic_ref(hdr->seq).store(seq, std::memory_order_release);
}

void ClearRendererNativeLibs() noexcept {
    try {
        auto& [mutex, shm, seq] = GetPublisherState();
        std::lock_guard lock(mutex);
        SetEnvList({});
        if (shm && shm->valid()) {
            auto* const hdr = reinterpret_cast<ShmHeader*>(shm->data());
            seq             = (seq + 1u) | 1u;
            std::atomic_ref(hdr->seq).store(seq, std::memory_order_release);
            hdr->magic        = kHeaderMagic;
            hdr->version      = kHeaderVersion;
            hdr->payloadBytes = 0u;
            ++seq;
            std::atomic_ref(hdr->seq).store(seq, std::memory_order_release);
        }
        shm.reset();
    } catch (...) {}
}

auto ReadRendererNativeLibs(const std::uint32_t mainPidOverride) -> std::vector<std::filesystem::path> {
    if (const std::uint32_t mainPid = ResolveMainPid(mainPidOverride); mainPid != 0) {
        const auto osName = RendererNativeLibsShmName(mainPid);
        if (const auto opened = BridgeIpc::NativeSharedMemory::open(osName, kRendererNativeLibsShmSize);
            opened && (*opened)->valid()) {
            auto* const       hdr = reinterpret_cast<ShmHeader*>((*opened)->data());
            const auto* const src = reinterpret_cast<const char*>((*opened)->data() + sizeof(ShmHeader));

            std::vector<char> copy;
            for (int attempt = 0; attempt < 8; ++attempt) {
                const std::uint32_t seq1 = std::atomic_ref(hdr->seq).load(std::memory_order_acquire);
                if ((seq1 & 1u) != 0u) {
                    continue;
                }
                const std::uint32_t magic   = hdr->magic;
                const std::uint32_t version = hdr->version;
                const std::uint32_t bytes   = hdr->payloadBytes;
                if (magic != kHeaderMagic || version != kHeaderVersion || bytes > kMaxPayloadBytes) {
                    break;
                }
                copy.resize(bytes);
                if (bytes > 0) {
                    std::memcpy(copy.data(), src, bytes);
                }
                std::atomic_thread_fence(std::memory_order_acquire);
                if (const std::uint32_t seq2 = std::atomic_ref(hdr->seq).load(std::memory_order_acquire);
                    seq1 == seq2) {
                    return ParseNulPayload(copy);
                }
            }
        }
    }
    return ReadEnvFallback();
}

} // namespace CloverNT::Core::Renderer
