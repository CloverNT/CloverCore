#include <CloverNT/Core/Bridge/NativeBridgeIpc.hpp>

#include <CloverNT/API/Reflect/Wire.hpp>
#include <CloverNT/Core/Subsystems/BridgeRuntime.hpp>
#include <CloverNT/Core/Utils/System.hpp>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <format>
#include <future>
#include <map>
#include <mutex>
#include <ranges>
#include <shared_mutex>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_map>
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

    #include <sddl.h>
    #include <tlhelp32.h>
#else
    #include <cerrno>
    #include <cstdlib>
    #include <fcntl.h>
    #include <poll.h>
    #include <sys/mman.h>
    #include <sys/socket.h>
    #include <sys/stat.h>
    #if defined(__APPLE__)
        #include <sys/sysctl.h>
    #endif
    #include <sys/un.h>
    #include <unistd.h>
#endif

namespace CloverNT::Core::BridgeIpc {

namespace {

    constexpr std::uint32_t kFrameMagic           = 0x43424E31u;
    constexpr std::uint32_t kProtocolVersion      = 2u;
    constexpr std::uint32_t kMaxFrameBytes        = 64u * 1024u * 1024u;
    constexpr std::size_t   kMaxCodecDepth        = 64u;
    constexpr std::size_t   kMaxSharedMemoryBytes = std::size_t{256} * 1024u * 1024u;

    enum class MsgType : std::uint8_t {
        PingReq              = 0x01,
        CallWireReq          = 0x02,
        CallValueReq         = 0x03,
        SubscribeStreamReq   = 0x04,
        UnsubscribeStreamReq = 0x05,
        OpenSharedMemoryReq  = 0x06,
        GetValueReq          = 0x07,
        LogPush              = 0x08,

        PingResp              = 0x81,
        CallWireResp          = 0x82,
        CallValueResp         = 0x83,
        SubscribeStreamResp   = 0x84,
        UnsubscribeStreamResp = 0x85,
        OpenSharedMemoryResp  = 0x86,
        GetValueResp          = 0x87,

        StreamBatchPush        = 0x90,
        RendererPluginSyncPush = 0x91,
    };

    enum class ValueTag : std::uint8_t {
        Null       = 0x00,
        Bool       = 0x01,
        Int64      = 0x02,
        Uint64     = 0x03,
        Double     = 0x04,
        String     = 0x05,
        Bytes      = 0x06,
        TypedBytes = 0x07,
        Array      = 0x08,
        Object     = 0x09,
    };

    struct FrameHeader {
        std::uint32_t magic{kFrameMagic};
        std::uint32_t bodyBytes{0};
        std::uint64_t requestId{0};
    };
    static_assert(sizeof(FrameHeader) == 16);

    [[nodiscard]] auto MakeIpcError(std::string message, CommonErrorCode code = CommonErrorCode::OperationFailed)
            -> Error {
        return Error{
                .category = ErrorCategory::Bridge,
                .code     = static_cast<std::int32_t>(code),
                .message  = std::move(message),
        };
    }

    [[nodiscard]] bool NeedsJsThreadToEncode(const Reflect::BridgeValue& val, std::size_t depth = 0) noexcept {
        if (depth > kMaxCodecDepth) {
            return false;
        }
        return std::visit(
                [&]<class Alt>(const Alt& alt) -> bool {
                    if constexpr (std::same_as<Alt, Reflect::RemoteObject>) {
                        return alt && alt->alive() && !alt->canAccessSyncHere();
                    } else if constexpr (std::same_as<Alt, Reflect::BridgeValue::Array>) {
                        for (const auto& elem: alt) {
                            if (NeedsJsThreadToEncode(elem, depth + 1)) {
                                return true;
                            }
                        }
                        return false;
                    } else if constexpr (std::same_as<Alt, Reflect::BridgeValue::Object>) {
                        for (const auto& [k, v]: alt) {
                            if (NeedsJsThreadToEncode(v, depth + 1)) {
                                return true;
                            }
                        }
                        return false;
                    } else {
                        return false;
                    }
                },
                val.data);
    }

    [[nodiscard]] auto EncodeValueInto(Reflect::WireWriter& w, const Reflect::BridgeValue& val, std::size_t depth)
            -> Expected<void> {
        if (depth > kMaxCodecDepth) {
            return Unexpected(MakeIpcError("BridgeValue nesting depth exceeded (max 64)"));
        }
        return std::visit(
                [&]<class Alt>(const Alt& alt) -> Expected<void> {
                    if constexpr (std::same_as<Alt, std::nullptr_t> || std::same_as<Alt, Reflect::BridgeCallable>) {
                        w.writeU8(static_cast<std::uint8_t>(ValueTag::Null));
                        return {};
                    } else if constexpr (std::same_as<Alt, bool>) {
                        w.writeU8(static_cast<std::uint8_t>(ValueTag::Bool));
                        w.writeU8(alt ? 1u : 0u);
                        return {};
                    } else if constexpr (std::same_as<Alt, std::int64_t>) {
                        w.writeU8(static_cast<std::uint8_t>(ValueTag::Int64));
                        w.writePod(alt);
                        return {};
                    } else if constexpr (std::same_as<Alt, std::uint64_t>) {
                        w.writeU8(static_cast<std::uint8_t>(ValueTag::Uint64));
                        w.writePod(alt);
                        return {};
                    } else if constexpr (std::same_as<Alt, double>) {
                        w.writeU8(static_cast<std::uint8_t>(ValueTag::Double));
                        w.writePod(alt);
                        return {};
                    } else if constexpr (std::same_as<Alt, std::string>) {
                        w.writeU8(static_cast<std::uint8_t>(ValueTag::String));
                        w.writeString(alt);
                        return {};
                    } else if constexpr (std::same_as<Alt, Reflect::BridgeValue::Bytes>) {
                        w.writeU8(static_cast<std::uint8_t>(ValueTag::Bytes));
                        w.writeVarUint(alt.size());
                        w.writeBytes(alt.data(), alt.size());
                        return {};
                    } else if constexpr (std::same_as<Alt, Reflect::BridgeTypedBytes>) {
                        if (!alt.buffer.alive()) {
                            return Unexpected(MakeIpcError("Cannot transmit detached/revoked BridgeTypedBytes"));
                        }
                        const auto span = alt.buffer.span();
                        w.writeU8(static_cast<std::uint8_t>(ValueTag::TypedBytes));
                        w.writeU8(static_cast<std::uint8_t>(alt.elementKind));
                        w.writeU8(alt.asArrayBuffer ? 1u : 0u);
                        w.writeVarUint(span.size());
                        w.writeBytes(span.data(), span.size());
                        return {};
                    } else if constexpr (std::same_as<Alt, Reflect::BridgeValue::Array>) {
                        w.writeU8(static_cast<std::uint8_t>(ValueTag::Array));
                        w.writeVarUint(alt.size());
                        for (const auto& elem: alt) {
                            if (auto r = EncodeValueInto(w, elem, depth + 1); !r) {
                                return r;
                            }
                        }
                        return {};
                    } else if constexpr (std::same_as<Alt, Reflect::BridgeValue::Object>) {
                        w.writeU8(static_cast<std::uint8_t>(ValueTag::Object));
                        w.writeVarUint(alt.size());
                        for (const auto& [k, v]: alt) {
                            w.writeString(k);
                            if (auto r = EncodeValueInto(w, v, depth + 1); !r) {
                                return r;
                            }
                        }
                        return {};
                    } else if constexpr (std::same_as<Alt, Reflect::RemoteObject>) {
                        if (!alt || !alt->alive()) {
                            w.writeU8(static_cast<std::uint8_t>(ValueTag::Null));
                            return {};
                        }
                        auto keysRes = alt->propertyNames();
                        if (!keysRes) {
                            return Unexpected(MakeIpcError(keysRes.error().message));
                        }
                        Reflect::BridgeValue::Object materialized;
                        materialized.reserve(keysRes->size());
                        for (const auto& k: *keysRes) {
                            auto propRes = alt->getProperty(k);
                            if (!propRes) {
                                continue;
                            }
                            if (std::holds_alternative<Reflect::BridgeCallable>(propRes->data) ||
                                std::holds_alternative<Reflect::BridgeAsync>(propRes->data)) {
                                continue;
                            }
                            materialized.emplace_back(k, std::move(*propRes));
                        }
                        w.writeU8(static_cast<std::uint8_t>(ValueTag::Object));
                        w.writeVarUint(materialized.size());
                        for (const auto& [k, v]: materialized) {
                            w.writeString(k);
                            if (auto r = EncodeValueInto(w, v, depth + 1); !r) {
                                return r;
                            }
                        }
                        return {};
                    } else {
                        return Unexpected(MakeIpcError(std::format(
                                "BridgeValue kind '{}' is not serializable across processes", val.kindName())));
                    }
                },
                val.data);
    }

    [[nodiscard]] auto DecodeValueFrom(Reflect::WireReader& r, std::size_t depth) -> Expected<Reflect::BridgeValue> {
        if (depth > kMaxCodecDepth) {
            return Unexpected(MakeIpcError("BridgeValue nesting depth exceeded during decode"));
        }
        auto tagRes = r.readU8();
        if (!tagRes) {
            return Unexpected(tagRes.error());
        }
        switch (static_cast<ValueTag>(*tagRes)) {
        case ValueTag::Null:
            return Reflect::BridgeValue{nullptr};
        case ValueTag::Bool: {
            auto b = r.readU8();
            if (!b)
                return Unexpected(b.error());
            return Reflect::BridgeValue{*b != 0u};
        }
        case ValueTag::Int64: {
            auto v = r.readPod<std::int64_t>();
            if (!v)
                return Unexpected(v.error());
            return Reflect::BridgeValue{*v};
        }
        case ValueTag::Uint64: {
            auto v = r.readPod<std::uint64_t>();
            if (!v)
                return Unexpected(v.error());
            return Reflect::BridgeValue{*v};
        }
        case ValueTag::Double: {
            auto v = r.readPod<double>();
            if (!v)
                return Unexpected(v.error());
            return Reflect::BridgeValue{*v};
        }
        case ValueTag::String: {
            auto s = r.readString();
            if (!s)
                return Unexpected(s.error());
            return Reflect::BridgeValue{std::move(*s)};
        }
        case ValueTag::Bytes: {
            auto len = r.readVarUint();
            if (!len)
                return Unexpected(len.error());
            auto sp = r.readBytesSpan(*len);
            if (!sp)
                return Unexpected(sp.error());
            const auto* p = reinterpret_cast<const std::uint8_t*>(sp->data());
            return Reflect::BridgeValue{Reflect::BridgeValue::Bytes{p, p + sp->size()}};
        }
        case ValueTag::TypedBytes: {
            auto ek = r.readU8();
            if (!ek)
                return Unexpected(ek.error());
            auto ab = r.readU8();
            if (!ab)
                return Unexpected(ab.error());
            auto len = r.readVarUint();
            if (!len)
                return Unexpected(len.error());
            auto sp = r.readBytesSpan(*len);
            if (!sp)
                return Unexpected(sp.error());
            Reflect::BridgeTypedBytes tb{};
            tb.buffer        = Reflect::ByteBuffer::copyOf(*sp);
            tb.elementKind   = static_cast<Reflect::ScalarElementKind>(*ek);
            tb.asArrayBuffer = (*ab != 0u);
            return Reflect::BridgeValue{std::move(tb)};
        }
        case ValueTag::Array: {
            auto cnt = r.readVarUint();
            if (!cnt)
                return Unexpected(cnt.error());
            if (*cnt > r.remaining()) {
                return Unexpected(MakeIpcError("BridgeValue array length exceeds remaining frame bytes"));
            }
            Reflect::BridgeValue::Array arr;
            arr.reserve(std::min<std::size_t>(*cnt, 4096u));
            for (std::size_t i = 0; i < *cnt; ++i) {
                auto elem = DecodeValueFrom(r, depth + 1);
                if (!elem)
                    return Unexpected(elem.error());
                arr.push_back(std::move(*elem));
            }
            return Reflect::BridgeValue{std::move(arr)};
        }
        case ValueTag::Object: {
            auto cnt = r.readVarUint();
            if (!cnt)
                return Unexpected(cnt.error());
            if (*cnt > r.remaining()) {
                return Unexpected(MakeIpcError("BridgeValue object entry count exceeds remaining frame bytes"));
            }
            Reflect::BridgeValue::Object obj;
            obj.reserve(std::min<std::size_t>(*cnt, 4096u));
            for (std::size_t i = 0; i < *cnt; ++i) {
                auto k = r.readString();
                if (!k)
                    return Unexpected(k.error());
                auto v = DecodeValueFrom(r, depth + 1);
                if (!v)
                    return Unexpected(v.error());
                obj.emplace_back(std::move(*k), std::move(*v));
            }
            return Reflect::BridgeValue{std::move(obj)};
        }
        }
        return Unexpected(MakeIpcError(std::format("Unknown BridgeValue binary tag 0x{:02x}", *tagRes)));
    }

#if defined(_WIN32)
    [[nodiscard]] auto Utf8ToWide(std::string_view s) -> std::wstring {
        if (s.empty()) {
            return {};
        }
        const int needed = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
        if (needed <= 0) {
            return {};
        }
        std::wstring out(static_cast<std::size_t>(needed), L'\0');
        MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), out.data(), needed);
        return out;
    }

    [[nodiscard]] auto CurrentUserSidString() -> std::wstring {
        HANDLE tok = nullptr;
        if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &tok)) {
            return {};
        }
        DWORD needed = 0;
        GetTokenInformation(tok, TokenUser, nullptr, 0, &needed);
        std::wstring out;
        if (needed > 0) {
            std::vector<std::uint8_t> buf(needed);
            if (GetTokenInformation(tok, TokenUser, buf.data(), needed, &needed)) {
                const auto* tu     = reinterpret_cast<const TOKEN_USER*>(buf.data());
                LPWSTR      sidStr = nullptr;
                if (tu != nullptr && tu->User.Sid != nullptr && ConvertSidToStringSidW(tu->User.Sid, &sidStr)) {
                    out = sidStr;
                    LocalFree(sidStr);
                }
            }
        }
        CloseHandle(tok);
        return out;
    }

    struct SandboxSecurityAttr {
        SECURITY_ATTRIBUTES  sa{};
        PSECURITY_DESCRIPTOR sd{nullptr};

        SandboxSecurityAttr() {
            sa.nLength                 = sizeof(SECURITY_ATTRIBUTES);
            sa.bInheritHandle          = FALSE;
            const std::wstring userSid = CurrentUserSidString();
            std::wstring       dacl    = L"D:";
            if (!userSid.empty()) {
                dacl += L"(A;;GA;;;" + userSid + L")";
            }

            dacl += L"(A;;GA;;;OW)(A;;GA;;;SY)(A;;GA;;;BA)(A;;GA;;;RC)(A;;GA;;;AC)(A;;GA;;;S-1-15-2-1)";

            const std::wstring candidates[] = {
                    dacl + L"S:(ML;;NW;;;S-1-16-0)",
                    dacl + L"S:(ML;;NW;;;LW)",
                    dacl,
            };
            for (const auto& sddl: candidates) {
                if (ConvertStringSecurityDescriptorToSecurityDescriptorW(sddl.c_str(), SDDL_REVISION_1, &sd, nullptr)) {
                    sa.lpSecurityDescriptor = sd;
                    break;
                }
            }
        }

        ~SandboxSecurityAttr() {
            if (sd != nullptr) {
                LocalFree(sd);
            }
        }

        [[nodiscard]] auto ptr() noexcept -> SECURITY_ATTRIBUTES* {
            return sd != nullptr ? &sa : nullptr;
        }
    };

    bool ReadExactOverlapped(HANDLE pipe, void* dst, const std::size_t bytes, HANDLE readEvent, HANDLE stopEvent) {
        auto*       out  = static_cast<std::uint8_t*>(dst);
        std::size_t done = 0;
        while (done < bytes) {
            ResetEvent(readEvent);
            OVERLAPPED ov{};
            ov.hEvent        = readEvent;
            const auto chunk = static_cast<DWORD>(std::min<std::size_t>(bytes - done, 1u << 20));
            DWORD      got   = 0;
            if (const BOOL ok = ReadFile(pipe, out + done, chunk, &got, &ov); !ok) {
                if (const DWORD err = GetLastError(); err == ERROR_IO_PENDING) {
                    HANDLE waits[2] = {readEvent, stopEvent};
                    if (const DWORD w = WaitForMultipleObjects(stopEvent ? 2 : 1, waits, FALSE, INFINITE);
                        w != WAIT_OBJECT_0) {
                        CancelIoEx(pipe, &ov);

                        DWORD cancelled = 0;
                        (void) GetOverlappedResult(pipe, &ov, &cancelled, TRUE);
                        return false;
                    }
                    if (!GetOverlappedResult(pipe, &ov, &got, FALSE)) {
                        return false;
                    }
                } else {
                    return false;
                }
            }
            if (got == 0) {
                return false;
            }
            done += got;
        }
        return true;
    }

    bool
    WriteExactOverlapped(HANDLE pipe, const void* src, const std::size_t bytes, HANDLE writeEvent, HANDLE stopEvent) {
        const auto* in   = static_cast<const std::uint8_t*>(src);
        std::size_t done = 0;
        while (done < bytes) {
            ResetEvent(writeEvent);
            OVERLAPPED ov{};
            ov.hEvent        = writeEvent;
            const auto chunk = static_cast<DWORD>(std::min<std::size_t>(bytes - done, 1u << 20));
            DWORD      sent  = 0;
            if (const BOOL ok = WriteFile(pipe, in + done, chunk, &sent, &ov); !ok) {
                if (const DWORD err = GetLastError(); err == ERROR_IO_PENDING) {
                    HANDLE waits[2] = {writeEvent, stopEvent};
                    if (const DWORD w = WaitForMultipleObjects(stopEvent ? 2 : 1, waits, FALSE, INFINITE);
                        w != WAIT_OBJECT_0) {
                        CancelIoEx(pipe, &ov);

                        DWORD cancelled = 0;
                        (void) GetOverlappedResult(pipe, &ov, &cancelled, TRUE);
                        return false;
                    }
                    if (!GetOverlappedResult(pipe, &ov, &sent, FALSE)) {
                        return false;
                    }
                } else {
                    return false;
                }
            }
            if (sent == 0) {
                return false;
            }
            done += sent;
        }
        return true;
    }
#else
    bool ReadExactFd(int fd, void* dst, std::size_t bytes, int stopReadFd) {
        auto*       out  = static_cast<std::uint8_t*>(dst);
        std::size_t done = 0;
        while (done < bytes) {
            struct pollfd pfds[2]{};
            pfds[0].fd     = fd;
            pfds[0].events = POLLIN;
            nfds_t nfds    = 1;
            if (stopReadFd >= 0) {
                pfds[1].fd     = stopReadFd;
                pfds[1].events = POLLIN;
                nfds           = 2;
            }
            const int pr = ::poll(pfds, nfds, -1);
            if (pr < 0) {
                if (errno == EINTR)
                    continue;
                return false;
            }
            if (nfds == 2 && (pfds[1].revents & POLLIN)) {
                return false;
            }
            if (pfds[0].revents & (POLLERR | POLLNVAL)) {
                return false;
            }
            const ssize_t n = ::read(fd, out + done, bytes - done);
            if (n < 0) {
                if (errno == EINTR)
                    continue;
                return false;
            }
            if (n == 0) {
                return false;
            }
            done += static_cast<std::size_t>(n);
        }
        return true;
    }

    bool WriteExactFd(int fd, const void* src, std::size_t bytes) {
        const auto* in   = static_cast<const std::uint8_t*>(src);
        std::size_t done = 0;
    #ifdef MSG_NOSIGNAL
        constexpr int kSendFlags = MSG_NOSIGNAL;
    #else
        constexpr int kSendFlags = 0;
    #endif
        while (done < bytes) {
            const ssize_t n = ::send(fd, in + done, bytes - done, kSendFlags);
            if (n < 0) {
                if (errno == EINTR)
                    continue;
                return false;
            }
            if (n == 0) {
                return false;
            }
            done += static_cast<std::size_t>(n);
        }
        return true;
    }
#endif

} // namespace

NativeSharedMemory::~NativeSharedMemory() noexcept {
#if defined(_WIN32)
    if (mData != nullptr) {
        UnmapViewOfFile(mData);
        mData = nullptr;
    }
    if (mMappingHandle != nullptr) {
        CloseHandle(static_cast<HANDLE>(mMappingHandle));
        mMappingHandle = nullptr;
    }
#else
    if (mData != nullptr && mSize > 0) {
        ::munmap(mData, mSize);
        mData = nullptr;
    }
    if (mFd >= 0) {
        ::close(mFd);
        mFd = -1;
    }
    if (mOwner && !mOsName.empty()) {
        ::shm_unlink(mOsName.c_str());
    }
#endif
    mSize = 0;
}

auto NativeSharedMemory::create(const std::string_view osName, const std::size_t byteLength)
        -> Expected<std::shared_ptr<NativeSharedMemory>> {
    if (osName.empty() || byteLength == 0 || byteLength > kMaxSharedMemoryBytes) {
        return Unexpected(MakeIpcError("Invalid NativeSharedMemory name or size", CommonErrorCode::InvalidArgument));
    }
    auto shm     = std::make_shared<NativeSharedMemory>();
    shm->mOsName = std::string(osName);
    shm->mSize   = byteLength;
    shm->mOwner  = true;

#if defined(_WIN32)
    SandboxSecurityAttr sa;
    const auto          wideName = Utf8ToWide(osName);
    const auto          size64   = static_cast<std::uint64_t>(byteLength);
    HANDLE              h        = CreateFileMappingW(INVALID_HANDLE_VALUE,
                                                      sa.ptr(),
                                                      PAGE_READWRITE,
                                                      static_cast<DWORD>(size64 >> 32u),
                                                      static_cast<DWORD>(size64 & 0xFFFFFFFFull),
                                                      wideName.c_str());
    if (h == nullptr) {
        return Unexpected(MakeIpcError(std::format("CreateFileMappingW('{}') failed ({})", osName, GetLastError())));
    }
    void* view = MapViewOfFile(h, FILE_MAP_ALL_ACCESS, 0, 0, byteLength);
    if (view == nullptr) {
        const DWORD err = GetLastError();
        CloseHandle(h);
        return Unexpected(MakeIpcError(std::format("MapViewOfFile('{}') failed ({})", osName, err)));
    }
    shm->mMappingHandle = h;
    shm->mData          = static_cast<std::uint8_t*>(view);
#else
    const int fd = ::shm_open(shm->mOsName.c_str(), O_CREAT | O_RDWR, 0600);
    if (fd < 0) {
        return Unexpected(MakeIpcError(std::format("shm_open('{}') failed ({})", osName, errno)));
    }
    if (::ftruncate(fd, static_cast<off_t>(byteLength)) != 0) {
        const int err = errno;
        ::close(fd);
        ::shm_unlink(shm->mOsName.c_str());
        return Unexpected(MakeIpcError(std::format("ftruncate('{}') failed ({})", osName, err)));
    }
    void* view = ::mmap(nullptr, byteLength, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (view == MAP_FAILED) {
        const int err = errno;
        ::close(fd);
        ::shm_unlink(shm->mOsName.c_str());
        return Unexpected(MakeIpcError(std::format("mmap('{}') failed ({})", osName, err)));
    }
    shm->mFd   = fd;
    shm->mData = static_cast<std::uint8_t*>(view);
#endif
    return shm;
}

auto NativeSharedMemory::open(const std::string_view osName, const std::size_t byteLength)
        -> Expected<std::shared_ptr<NativeSharedMemory>> {
    if (osName.empty() || byteLength == 0 || byteLength > kMaxSharedMemoryBytes) {
        return Unexpected(MakeIpcError("Invalid NativeSharedMemory open args", CommonErrorCode::InvalidArgument));
    }
    auto shm     = std::make_shared<NativeSharedMemory>();
    shm->mOsName = std::string(osName);
    shm->mSize   = byteLength;
    shm->mOwner  = false;

#if defined(_WIN32)
    const auto wideName = Utf8ToWide(osName);
    HANDLE     h        = OpenFileMappingW(FILE_MAP_READ | FILE_MAP_WRITE, FALSE, wideName.c_str());
    if (h == nullptr) {
        return Unexpected(MakeIpcError(std::format("OpenFileMappingW('{}') failed ({})", osName, GetLastError())));
    }
    void* view = MapViewOfFile(h, FILE_MAP_READ | FILE_MAP_WRITE, 0, 0, byteLength);
    if (view == nullptr) {
        const DWORD err = GetLastError();
        CloseHandle(h);
        return Unexpected(MakeIpcError(std::format("MapViewOfFile('{}') failed ({})", osName, err)));
    }
    shm->mMappingHandle = h;
    shm->mData          = static_cast<std::uint8_t*>(view);
#else
    const int fd = ::shm_open(shm->mOsName.c_str(), O_RDWR, 0);
    if (fd < 0) {
        return Unexpected(MakeIpcError(std::format("shm_open('{}') failed ({})", osName, errno)));
    }
    void* view = ::mmap(nullptr, byteLength, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (view == MAP_FAILED) {
        const int err = errno;
        ::close(fd);
        return Unexpected(MakeIpcError(std::format("mmap('{}') failed ({})", osName, err)));
    }
    shm->mFd   = fd;
    shm->mData = static_cast<std::uint8_t*>(view);
#endif
    return shm;
}

auto EncodeBridgeValue(const Reflect::BridgeValue& value) -> Expected<std::vector<std::uint8_t>> {
    Reflect::WireWriter w(128);
    if (auto r = EncodeValueInto(w, value, 0); !r) {
        return Unexpected(r.error());
    }
    const auto  sp = w.span();
    const auto* p  = reinterpret_cast<const std::uint8_t*>(sp.data());
    return std::vector(p, p + sp.size());
}

auto DecodeBridgeValue(const std::span<const std::uint8_t> bytes) -> Expected<Reflect::BridgeValue> {
    Reflect::WireReader r(std::span(reinterpret_cast<const std::byte*>(bytes.data()), bytes.size()));
    return DecodeValueFrom(r, 0);
}

auto CurrentProcessId() noexcept -> std::uint32_t {
#if defined(_WIN32)
    return static_cast<std::uint32_t>(GetCurrentProcessId());
#else
    return static_cast<std::uint32_t>(::getpid());
#endif
}

auto AncestorProcessIds(const std::size_t maxDepth) -> std::vector<std::uint32_t> {
    std::vector<std::uint32_t> ancestors;
    if (maxDepth == 0) {
        return ancestors;
    }
    const std::uint32_t selfPid = CurrentProcessId();
    if (selfPid == 0) {
        return ancestors;
    }

#if defined(_WIN32)
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) {
        return ancestors;
    }
    std::unordered_map<std::uint32_t, std::uint32_t> parentOf;
    PROCESSENTRY32W                                  entry{.dwSize = sizeof(entry)};
    if (Process32FirstW(snap, &entry)) {
        do {
            parentOf.emplace(static_cast<std::uint32_t>(entry.th32ProcessID),
                             static_cast<std::uint32_t>(entry.th32ParentProcessID));
        } while (Process32NextW(snap, &entry));
    }
    CloseHandle(snap);

    std::uint32_t cur = selfPid;
    for (std::size_t depth = 0; depth < maxDepth; ++depth) {
        const auto it = parentOf.find(cur);
        if (it == parentOf.end()) {
            break;
        }
        const std::uint32_t ppid = it->second;
        if (ppid == 0 || ppid == cur || ppid == selfPid || std::ranges::contains(ancestors, ppid)) {
            break;
        }
        ancestors.push_back(ppid);
        cur = ppid;
    }
#elif defined(__APPLE__)
    auto queryParent = [](const std::uint32_t pid) noexcept -> std::uint32_t {
        int               mib[4] = {CTL_KERN, KERN_PROC, KERN_PROC_PID, static_cast<int>(pid)};
        struct kinfo_proc info{};
        std::size_t       len = sizeof(info);
        if (::sysctl(mib, 4, &info, &len, nullptr, 0) != 0 || len < sizeof(info)) {
            return 0;
        }
        return info.kp_eproc.e_ppid > 0 ? static_cast<std::uint32_t>(info.kp_eproc.e_ppid) : 0u;
    };
    std::uint32_t cur = selfPid;
    for (std::size_t depth = 0; depth < maxDepth; ++depth) {
        const std::uint32_t ppid = (depth == 0) ? static_cast<std::uint32_t>(::getppid()) : queryParent(cur);
        if (ppid <= 1 || ppid == cur || ppid == selfPid || std::ranges::contains(ancestors, ppid)) {
            break;
        }
        ancestors.push_back(ppid);
        cur = ppid;
    }
#else
    auto queryParent = [](const std::uint32_t pid) noexcept -> std::uint32_t {
        const std::string path = std::format("/proc/{}/stat", pid);
        const int         fd   = ::open(path.c_str(), O_RDONLY);
        if (fd < 0) {
            return 0;
        }
        char          buf[1024]{};
        const ssize_t n = ::read(fd, buf, sizeof(buf) - 1);
        ::close(fd);
        if (n <= 0) {
            return 0;
        }
        buf[n]             = '\0';
        const char* rparen = std::strrchr(buf, ')');
        if (rparen == nullptr) {
            return 0;
        }
        const char* p = rparen + 1;
        while (*p == ' ') {
            ++p;
        }
        if (*p == '\0') {
            return 0;
        }
        ++p; // skip process state char
        while (*p == ' ') {
            ++p;
        }
        char*               end  = nullptr;
        const unsigned long ppid = std::strtoul(p, &end, 10);
        return (end != p && ppid > 0) ? static_cast<std::uint32_t>(ppid) : 0u;
    };
    std::uint32_t cur = selfPid;
    for (std::size_t depth = 0; depth < maxDepth; ++depth) {
        const std::uint32_t ppid = (depth == 0) ? static_cast<std::uint32_t>(::getppid()) : queryParent(cur);
        if (ppid <= 1 || ppid == cur || ppid == selfPid || std::ranges::contains(ancestors, ppid)) {
            break;
        }
        ancestors.push_back(ppid);
        cur = ppid;
    }
#endif
    return ancestors;
}

auto ParentProcessId() noexcept -> std::uint32_t {
#if defined(_WIN32)
    try {
        const auto ancestors = AncestorProcessIds(1);
        return ancestors.empty() ? 0u : ancestors.front();
    } catch (...) {
        return 0u;
    }
#else
    return static_cast<std::uint32_t>(::getppid());
#endif
}

auto DefaultEndpointForPid(const std::uint32_t mainPid) -> std::string {
#if defined(_WIN32)
    return std::format(R"(\\.\pipe\CloverNT_NativeBridge_{})", mainPid);
#else
    return std::format("/tmp/clovernt_bridge_{}_{}.sock", static_cast<unsigned>(::getuid()), mainPid);
#endif
}

struct NativeBridgeServer::Impl {
    Subsystems::BridgeRuntime* runtime{nullptr};
    std::string                endpoint;
    std::atomic<bool>          running{false};
    std::atomic<std::uint64_t> nextShmSeq{1};

    mutable std::shared_mutex                                               shmMutex;
    std::map<std::string, std::shared_ptr<NativeSharedMemory>, std::less<>> shmByKey;

    struct ClientSession;
    std::mutex                                  sessionsMutex;
    std::vector<std::shared_ptr<ClientSession>> sessions;
    std::thread                                 acceptThread;

#if defined(_WIN32)
    HANDLE stopEvent{nullptr};
#else
    int listenFd{-1};
    int stopPipe[2]{-1, -1};
#endif

    struct ClientSession : std::enable_shared_from_this<ClientSession> {
        Impl*                               server{nullptr};
        std::atomic<bool>                   alive{true};
        std::mutex                          writeMutex;
        std::mutex                          subMutex;
        std::vector<Bridge::BridgeHandleId> activeSubs;
        std::thread                         readerThread;

#if defined(_WIN32)
        HANDLE pipe{INVALID_HANDLE_VALUE};
        HANDLE readEvent{nullptr};
        HANDLE writeEvent{nullptr};
        HANDLE stopEvent{nullptr};
#else
        int fd{-1};
        int stopPipe[2]{-1, -1};
#endif

        ~ClientSession() {
            closeHandles();
        }

        void closeHandles() noexcept {
#if defined(_WIN32)
            if (pipe != INVALID_HANDLE_VALUE) {
                DisconnectNamedPipe(pipe);
                CloseHandle(pipe);
                pipe = INVALID_HANDLE_VALUE;
            }
            if (readEvent != nullptr) {
                CloseHandle(readEvent);
                readEvent = nullptr;
            }
            if (writeEvent != nullptr) {
                CloseHandle(writeEvent);
                writeEvent = nullptr;
            }
            if (stopEvent != nullptr) {
                CloseHandle(stopEvent);
                stopEvent = nullptr;
            }
#else
            if (fd >= 0) {
                ::shutdown(fd, SHUT_RDWR);
                ::close(fd);
                fd = -1;
            }
            if (stopPipe[0] >= 0) {
                ::close(stopPipe[0]);
                stopPipe[0] = -1;
            }
            if (stopPipe[1] >= 0) {
                ::close(stopPipe[1]);
                stopPipe[1] = -1;
            }
#endif
        }

        void signalStop() noexcept {
            alive.store(false, std::memory_order_release);
#if defined(_WIN32)
            if (stopEvent != nullptr) {
                SetEvent(stopEvent);
            }
#else
            if (stopPipe[1] >= 0) {
                const char b = 1;
                (void) ::write(stopPipe[1], &b, 1);
            }
#endif
        }

        bool writeFrame(const std::uint64_t requestId, const std::span<const std::byte> body) {
            if (!alive.load(std::memory_order_acquire) || body.size() > kMaxFrameBytes) {
                return false;
            }
            FrameHeader hdr;
            hdr.magic     = kFrameMagic;
            hdr.bodyBytes = static_cast<std::uint32_t>(body.size());
            hdr.requestId = requestId;

            std::lock_guard lock(writeMutex);
            if (!alive.load(std::memory_order_acquire)) {
                return false;
            }
#if defined(_WIN32)
            if (!WriteExactOverlapped(pipe, &hdr, sizeof(hdr), writeEvent, stopEvent)) {
                return false;
            }
            if (!body.empty() && !WriteExactOverlapped(pipe, body.data(), body.size(), writeEvent, stopEvent)) {
                return false;
            }
            return true;
#else
            if (!WriteExactFd(fd, &hdr, sizeof(hdr))) {
                return false;
            }
            if (!body.empty() && !WriteExactFd(fd, body.data(), body.size())) {
                return false;
            }
            return true;
#endif
        }

        void unsubscribeAll() noexcept {
            std::vector<Bridge::BridgeHandleId> subs;
            {
                std::lock_guard lock(subMutex);
                subs.swap(activeSubs);
            }
            if (server != nullptr && server->runtime != nullptr) {
                for (const auto id: subs) {
                    (void) server->runtime->unsubscribeFromRenderer(id);
                }
            }
        }
    };

    class PipeStreamSubscriber final : public Bridge::Detail::StreamSubscriberImpl {
    public:
        PipeStreamSubscriber(std::weak_ptr<ClientSession> session, std::string ownerKey) noexcept
            : mSession(std::move(session)), mOwnerKey(std::move(ownerKey)) {}

        void activate(const Bridge::BridgeHandleId id) {
            std::vector<std::vector<Bridge::Detail::StreamItemPtr>> early;
            {
                std::lock_guard lock(mMutex);
                mSubId     = id;
                mActivated = true;
                early.swap(mEarlyBatches);
            }
            for (const auto& b: early) {
                sendBatch(id, b);
            }
        }

        [[nodiscard]] auto ownerKey() const noexcept -> std::string_view override {
            return mOwnerKey;
        }

        [[nodiscard]] bool wantsJsThread() const noexcept override {
            return false;
        }

        [[nodiscard]] bool alive() const noexcept override {
            return mAlive.load(std::memory_order_acquire) && !mSession.expired();
        }

        void revoke() noexcept override {
            mAlive.store(false, std::memory_order_release);
        }

        void onBatch(const std::span<const Bridge::Detail::StreamItemPtr> batch) override {
            if (!alive() || batch.empty()) {
                return;
            }
            Bridge::BridgeHandleId id;
            {
                std::lock_guard lock(mMutex);
                if (!mActivated) {
                    mEarlyBatches.emplace_back(batch.begin(), batch.end());
                    return;
                }
                id = mSubId;
            }
            sendBatch(id, batch);
        }

    private:
        void sendBatch(const Bridge::BridgeHandleId                         subId,
                       const std::span<const Bridge::Detail::StreamItemPtr> batch) const {
            if (!alive() || batch.empty() || subId == Bridge::kInvalidBridgeHandleId) {
                return;
            }
            const auto sess = mSession.lock();
            if (!sess || !sess->alive.load(std::memory_order_acquire)) {
                return;
            }
            bool needsJs = false;
            for (const auto& item: batch) {
                if (item) {
                    if (auto bv = item->ensureBridgeValue(); bv && *bv != nullptr && NeedsJsThreadToEncode(**bv)) {
                        needsJs = true;
                        break;
                    }
                }
            }
            auto encodeAndSend = [](const std::shared_ptr<ClientSession>&                s,
                                    const Bridge::BridgeHandleId                         sid,
                                    const std::span<const Bridge::Detail::StreamItemPtr> items) {
                if (!s || !s->alive.load(std::memory_order_acquire)) {
                    return;
                }
                Reflect::WireWriter w(256);
                w.writeU8(static_cast<std::uint8_t>(MsgType::StreamBatchPush));
                w.writePod<std::uint64_t>(sid);
                w.writeVarUint(items.size());
                for (const auto& item: items) {
                    if (!item) {
                        w.writeU8(static_cast<std::uint8_t>(ValueTag::Null));
                        continue;
                    }
                    auto bv = item->ensureBridgeValue();
                    if (!bv || *bv == nullptr) {
                        w.writeU8(static_cast<std::uint8_t>(ValueTag::Null));
                        continue;
                    }
                    if (auto r = EncodeValueInto(w, **bv, 0); !r) {
                        w.writeU8(static_cast<std::uint8_t>(ValueTag::Null));
                    }
                }
                (void) s->writeFrame(0, w.span());
            };
            if (needsJs && sess->server != nullptr && sess->server->runtime != nullptr) {
                auto copied = std::make_shared<std::vector<Bridge::Detail::StreamItemPtr>>(batch.begin(), batch.end());
                std::weak_ptr<ClientSession> weakS = sess;
                if (sess->server->runtime->postToJsThread([weakS, subId, copied, encodeAndSend]() {
                        if (auto s = weakS.lock()) {
                            encodeAndSend(s, subId, *copied);
                        }
                    })) {
                    return;
                }
            }
            encodeAndSend(sess, subId, batch);
        }

        std::weak_ptr<ClientSession>                            mSession;
        std::string                                             mOwnerKey;
        std::mutex                                              mMutex;
        Bridge::BridgeHandleId                                  mSubId{Bridge::kInvalidBridgeHandleId};
        bool                                                    mActivated{false};
        std::vector<std::vector<Bridge::Detail::StreamItemPtr>> mEarlyBatches;
        std::atomic<bool>                                       mAlive{true};
    };

    void handleRequest(const std::shared_ptr<ClientSession>& sess,
                       const std::uint64_t                   reqId,
                       const std::span<const std::byte>      body) {
        if (body.empty()) {
            return;
        }
        Reflect::WireReader r(body);
        auto                typeRes = r.readU8();
        if (!typeRes) {
            return;
        }
        const auto type = static_cast<MsgType>(*typeRes);

        switch (type) {
        case MsgType::PingReq: {
            Reflect::WireWriter w(32);
            w.writeU8(static_cast<std::uint8_t>(MsgType::PingResp));
            w.writePod<std::uint32_t>(CurrentProcessId());
            w.writePod<std::uint32_t>(kProtocolVersion);
            (void) sess->writeFrame(reqId, w.span());
            break;
        }
        case MsgType::CallWireReq: {
            auto plugin   = r.readString();
            auto method   = r.readString();
            auto frameLen = r.readVarUint();
            if (!plugin || !method || !frameLen) {
                Reflect::WireWriter w(64);
                w.writeU8(static_cast<std::uint8_t>(MsgType::CallWireResp));
                w.writeU8(0u);
                w.writeString("Malformed CallWireReq frame");
                (void) sess->writeFrame(reqId, w.span());
                return;
            }
            auto frameSpan = r.readBytesSpan(*frameLen);
            if (!frameSpan) {
                Reflect::WireWriter w(64);
                w.writeU8(static_cast<std::uint8_t>(MsgType::CallWireResp));
                w.writeU8(0u);
                w.writeString("Truncated CallWireReq payload");
                (void) sess->writeFrame(reqId, w.span());
                return;
            }
            const auto* p = reinterpret_cast<const std::uint8_t*>(frameSpan->data());
            std::vector reqFrame(p, p + frameSpan->size());
            auto        async = runtime->invokeWireFromRenderer(*plugin, *method, std::move(reqFrame));
            if (!async) {
                Reflect::WireWriter w(64);
                w.writeU8(static_cast<std::uint8_t>(MsgType::CallWireResp));
                w.writeU8(0u);
                w.writeString("BridgeRuntime returned null async handle");
                (void) sess->writeFrame(reqId, w.span());
                return;
            }
            std::weak_ptr weakSess = sess;
            async->then([weakSess, reqId](const Expected<Reflect::BridgeValue>& outcome) {
                const auto s = weakSess.lock();
                if (!s || !s->alive.load(std::memory_order_acquire)) {
                    return;
                }
                Reflect::WireWriter w(128);
                w.writeU8(static_cast<std::uint8_t>(MsgType::CallWireResp));
                if (!outcome) {
                    w.writeU8(0u);
                    w.writeString(outcome.error().message);
                } else if (const auto* bytes = std::get_if<Reflect::BridgeValue::Bytes>(&outcome->data)) {
                    w.writeU8(1u);
                    w.writeVarUint(bytes->size());
                    w.writeBytes(bytes->data(), bytes->size());
                } else if (const auto* tb = std::get_if<Reflect::BridgeTypedBytes>(&outcome->data);
                           tb != nullptr && tb->buffer.alive()) {
                    const auto sp = tb->buffer.span();
                    w.writeU8(1u);
                    w.writeVarUint(sp.size());
                    w.writeBytes(sp.data(), sp.size());
                } else {
                    w.writeU8(0u);
                    w.writeString("Wire RPC did not return binary frame bytes");
                }
                (void) s->writeFrame(reqId, w.span());
            });
            break;
        }
        case MsgType::CallValueReq: {
            auto plugin   = r.readString();
            auto method   = r.readString();
            auto argCount = r.readVarUint();
            if (!plugin || !method || !argCount || *argCount > 256u) {
                Reflect::WireWriter w(64);
                w.writeU8(static_cast<std::uint8_t>(MsgType::CallValueResp));
                w.writeU8(0u);
                w.writeString("Malformed CallValueReq frame");
                (void) sess->writeFrame(reqId, w.span());
                return;
            }
            std::vector<Reflect::BridgeValue> args;
            args.reserve(*argCount);
            for (std::size_t i = 0; i < *argCount; ++i) {
                auto v = DecodeValueFrom(r, 0);
                if (!v) {
                    Reflect::WireWriter w(64);
                    w.writeU8(static_cast<std::uint8_t>(MsgType::CallValueResp));
                    w.writeU8(0u);
                    w.writeString(v.error().message);
                    (void) sess->writeFrame(reqId, w.span());
                    return;
                }
                args.push_back(std::move(*v));
            }
            auto async = runtime->invokeFromRenderer(*plugin, *method, std::move(args));
            if (!async) {
                Reflect::WireWriter w(64);
                w.writeU8(static_cast<std::uint8_t>(MsgType::CallValueResp));
                w.writeU8(0u);
                w.writeString("BridgeRuntime returned null async handle");
                (void) sess->writeFrame(reqId, w.span());
                return;
            }
            std::weak_ptr weakSess  = sess;
            auto* const   rt        = runtime;
            auto          sendReply = [weakSess, reqId](const Expected<Reflect::BridgeValue>& outcome) {
                const auto s = weakSess.lock();
                if (!s || !s->alive.load(std::memory_order_acquire)) {
                    return;
                }
                Reflect::WireWriter w(128);
                w.writeU8(static_cast<std::uint8_t>(MsgType::CallValueResp));
                if (!outcome) {
                    w.writeU8(0u);
                    w.writeString(outcome.error().message);
                } else {
                    Reflect::WireWriter valW(128);
                    if (auto enc = EncodeValueInto(valW, *outcome, 0); !enc) {
                        w.writeU8(0u);
                        w.writeString(enc.error().message);
                    } else {
                        w.writeU8(1u);
                        const auto sp = valW.span();
                        w.writeBytes(sp.data(), sp.size());
                    }
                }
                (void) s->writeFrame(reqId, w.span());
            };
            async->then([sendReply, rt](const Expected<Reflect::BridgeValue>& outcome) {
                if (outcome && NeedsJsThreadToEncode(*outcome) && rt != nullptr) {
                    auto box = std::make_shared<Expected<Reflect::BridgeValue>>(outcome);
                    if (rt->postToJsThread([sendReply, box]() { sendReply(*box); })) {
                        return;
                    }
                }
                sendReply(outcome);
            });
            break;
        }
        case MsgType::SubscribeStreamReq: {
            auto                plugin     = r.readString();
            auto                streamName = r.readString();
            Reflect::WireWriter w(64);
            w.writeU8(static_cast<std::uint8_t>(MsgType::SubscribeStreamResp));
            if (!plugin || !streamName) {
                w.writeU8(0u);
                w.writeString("Malformed SubscribeStreamReq");
                (void) sess->writeFrame(reqId, w.span());
                return;
            }
            auto sub   = std::make_shared<PipeStreamSubscriber>(sess, *plugin);
            auto subId = runtime->subscribeFromRendererNative(*plugin, *streamName, sub);
            if (!subId) {
                w.writeU8(0u);
                w.writeString(subId.error().message);
                (void) sess->writeFrame(reqId, w.span());
                return;
            }
            {
                std::lock_guard lock(sess->subMutex);
                sess->activeSubs.push_back(*subId);
            }
            w.writeU8(1u);
            w.writePod<std::uint64_t>(*subId);
            (void) sess->writeFrame(reqId, w.span());
            sub->activate(*subId);
            break;
        }
        case MsgType::UnsubscribeStreamReq: {
            auto subId = r.readPod<std::uint64_t>();
            bool ok    = false;
            if (subId) {
                {
                    std::lock_guard lock(sess->subMutex);
                    std::erase(sess->activeSubs, *subId);
                }
                ok = runtime->unsubscribeFromRenderer(*subId);
            }
            Reflect::WireWriter w(16);
            w.writeU8(static_cast<std::uint8_t>(MsgType::UnsubscribeStreamResp));
            w.writeU8(ok ? 1u : 0u);
            (void) sess->writeFrame(reqId, w.span());
            break;
        }
        case MsgType::OpenSharedMemoryReq: {
            auto                plugin     = r.readString();
            auto                shmName    = r.readString();
            auto                byteLen    = r.readVarUint();
            auto                createFlag = r.readU8();
            Reflect::WireWriter w(128);
            w.writeU8(static_cast<std::uint8_t>(MsgType::OpenSharedMemoryResp));
            if (!plugin || !shmName || !byteLen || !createFlag) {
                w.writeU8(0u);
                w.writeString("Malformed OpenSharedMemoryReq");
                (void) sess->writeFrame(reqId, w.span());
                return;
            }
            auto shm = openSharedMemory(*plugin, *shmName, *byteLen, *createFlag != 0u);
            if (!shm) {
                w.writeU8(0u);
                w.writeString(shm.error().message);
            } else {
                w.writeU8(1u);
                w.writeString((*shm)->osName());
                w.writeVarUint((*shm)->size());
            }
            (void) sess->writeFrame(reqId, w.span());
            break;
        }
        case MsgType::GetValueReq: {
            auto caller    = r.readString();
            auto plugin    = r.readString();
            auto name      = r.readString();
            auto checkOnly = r.readU8();
            if (!caller || !plugin || !name || !checkOnly) {
                Reflect::WireWriter w(64);
                w.writeU8(static_cast<std::uint8_t>(MsgType::GetValueResp));
                w.writeU8(0u);
                w.writeString("Malformed GetValueReq");
                (void) sess->writeFrame(reqId, w.span());
                return;
            }
            const std::string_view effectiveCaller = caller->empty() ? std::string_view{"renderer"} : *caller;
            if (*checkOnly != 0u) {
                const bool          exists = runtime->hasValue(effectiveCaller, *plugin, *name);
                Reflect::WireWriter w(16);
                w.writeU8(static_cast<std::uint8_t>(MsgType::GetValueResp));
                w.writeU8(1u);
                w.writeU8(exists ? 1u : 0u);
                (void) sess->writeFrame(reqId, w.span());
                break;
            }
            auto val       = runtime->getValue(effectiveCaller, *plugin, *name);
            auto sendReply = [weakSess = std::weak_ptr(sess), reqId](const Expected<Reflect::BridgeValue>& outcome) {
                const auto s = weakSess.lock();
                if (!s || !s->alive.load(std::memory_order_acquire)) {
                    return;
                }
                Reflect::WireWriter w(128);
                w.writeU8(static_cast<std::uint8_t>(MsgType::GetValueResp));
                if (!outcome) {
                    w.writeU8(0u);
                    w.writeString(outcome.error().message);
                } else {
                    Reflect::WireWriter valW(128);
                    if (auto enc = EncodeValueInto(valW, *outcome, 0); !enc) {
                        w.writeU8(0u);
                        w.writeString(enc.error().message);
                    } else {
                        w.writeU8(1u);
                        const auto sp = valW.span();
                        w.writeBytes(sp.data(), sp.size());
                    }
                }
                (void) s->writeFrame(reqId, w.span());
            };
            if (val && NeedsJsThreadToEncode(*val) && runtime != nullptr) {
                auto box = std::make_shared<Expected<Reflect::BridgeValue>>(std::move(val));
                if (runtime->postToJsThread([sendReply, box]() { sendReply(*box); })) {
                    break;
                }
                sendReply(*box);
                break;
            }
            sendReply(val);
            break;
        }
        case MsgType::LogPush: {
            auto rawLevel = r.readU8();
            auto title    = r.readString();
            auto text     = r.readString();
            if (!rawLevel || !title || !text) {
                break;
            }
            const auto  clamped   = std::min<std::uint8_t>(*rawLevel, static_cast<std::uint8_t>(LogLevel::Fatal));
            const auto  level     = static_cast<LogLevel>(clamped);
            std::string safeTitle = title->empty() ? std::string{"Renderer"} : std::move(*title);
            if (safeTitle.size() > 128u) {
                safeTitle.resize(128u);
            }
            std::string safeText = std::move(*text);
            if (safeText.size() > 32768u) {
                safeText.resize(32768u);
            }
            if (auto logger = LoggerRegistry::getInstance().getOrCreate(safeTitle)) {
                logger->logString(level, std::move(safeText));
            }
            break;
        }
        default:
            break;
        }
    }

    auto openSharedMemory(std::string_view plugin, std::string_view name, std::size_t byteLength, bool create)
            -> Expected<std::shared_ptr<NativeSharedMemory>> {
        if (plugin.empty() || name.empty()) {
            return Unexpected(
                    MakeIpcError("Shared memory plugin and name must be non-empty", CommonErrorCode::InvalidArgument));
        }
        std::string key;
        key.reserve(plugin.size() + 1 + name.size());
        key.append(plugin);
        key.push_back('\0');
        key.append(name);

        {
            std::shared_lock lock(shmMutex);
            if (const auto it = shmByKey.find(key); it != shmByKey.end() && it->second) {
                if (byteLength != 0 && it->second->size() != byteLength) {
                    return Unexpected(MakeIpcError(std::format("Shared memory '{}' exists with size {} (requested {})",
                                                               name,
                                                               it->second->size(),
                                                               byteLength),
                                                   CommonErrorCode::InvalidArgument));
                }
                return it->second;
            }
        }
        if (!create) {
            return Unexpected(MakeIpcError(std::format("Cross-process shared memory '{}:{}' not found", plugin, name),
                                           CommonErrorCode::NotFound));
        }
        const auto seq = nextShmSeq.fetch_add(1, std::memory_order_relaxed);
#if defined(_WIN32)
        const std::string osName = std::format(R"(Local\CloverNT_Shm_{}_{})", CurrentProcessId(), seq);
#else
        const std::string osName = std::format("/clovernt_shm_{}_{}", CurrentProcessId(), seq);
#endif
        auto created = NativeSharedMemory::create(osName, byteLength);
        if (!created) {
            return Unexpected(created.error());
        }
        std::unique_lock lock(shmMutex);
        auto [it, inserted] = shmByKey.emplace(std::move(key), *created);
        return it->second;
    }

    void runClientSession(const std::shared_ptr<ClientSession>& sess) {
        std::vector<std::byte> body;
        while (sess->alive.load(std::memory_order_acquire) && running.load(std::memory_order_acquire)) {
            FrameHeader hdr{};
#if defined(_WIN32)
            if (!ReadExactOverlapped(sess->pipe, &hdr, sizeof(hdr), sess->readEvent, sess->stopEvent)) {
                break;
            }
#else
            if (!ReadExactFd(sess->fd, &hdr, sizeof(hdr), sess->stopPipe[0])) {
                break;
            }
#endif
            if (hdr.magic != kFrameMagic || hdr.bodyBytes > kMaxFrameBytes) {
                break;
            }
            body.resize(hdr.bodyBytes);
            if (hdr.bodyBytes > 0) {
#if defined(_WIN32)
                if (!ReadExactOverlapped(sess->pipe, body.data(), hdr.bodyBytes, sess->readEvent, sess->stopEvent)) {
                    break;
                }
#else
                if (!ReadExactFd(sess->fd, body.data(), hdr.bodyBytes, sess->stopPipe[0])) {
                    break;
                }
#endif
            }
            handleRequest(sess, hdr.requestId, body);
        }
        sess->alive.store(false, std::memory_order_release);
        sess->unsubscribeAll();
    }

    void runAcceptLoop() {
#if defined(_WIN32)
        const auto          wideEp = Utf8ToWide(endpoint);
        SandboxSecurityAttr sa;
        HANDLE              connEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        if (connEvent == nullptr) {
            return;
        }
        while (running.load(std::memory_order_acquire)) {
            auto* const pipe = CreateNamedPipeW(wideEp.c_str(),
                                                PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED,
                                                PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT,
                                                PIPE_UNLIMITED_INSTANCES,
                                                256u * 1024u,
                                                256u * 1024u,
                                                0,
                                                sa.ptr());
            if (pipe == INVALID_HANDLE_VALUE) {
                std::this_thread::sleep_for(std::chrono::milliseconds(50));
                continue;
            }
            ResetEvent(connEvent);
            OVERLAPPED ov{};
            ov.hEvent      = connEvent;
            bool connected = false;
            if (ConnectNamedPipe(pipe, &ov)) {
                connected = true;
            } else {
                if (const DWORD err = GetLastError(); err == ERROR_PIPE_CONNECTED) {
                    connected = true;
                } else if (err == ERROR_IO_PENDING) {
                    HANDLE waits[2] = {connEvent, stopEvent};
                    if (const DWORD w = WaitForMultipleObjects(2, waits, FALSE, INFINITE); w == WAIT_OBJECT_0) {
                        DWORD dummy = 0;
                        connected   = GetOverlappedResult(pipe, &ov, &dummy, FALSE) != FALSE;
                    } else {
                        CancelIoEx(pipe, &ov);

                        DWORD cancelled = 0;
                        (void) GetOverlappedResult(pipe, &ov, &cancelled, TRUE);
                        CloseHandle(pipe);
                        break;
                    }
                }
            }
            if (!connected) {
                CloseHandle(pipe);
                continue;
            }

            auto sess        = std::make_shared<ClientSession>();
            sess->server     = this;
            sess->pipe       = pipe;
            sess->readEvent  = CreateEventW(nullptr, TRUE, FALSE, nullptr);
            sess->writeEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
            sess->stopEvent  = CreateEventW(nullptr, TRUE, FALSE, nullptr);

            {
                std::lock_guard lock(sessionsMutex);

                std::erase_if(sessions, [](const std::shared_ptr<ClientSession>& s) {
                    if (!s->alive.load(std::memory_order_acquire)) {
                        if (s->readerThread.joinable()) {
                            s->readerThread.join();
                        }
                        return true;
                    }
                    return false;
                });
                sessions.push_back(sess);
            }
            sess->readerThread = std::thread([this, sess] { runClientSession(sess); });
        }
        CloseHandle(connEvent);
#else
        while (running.load(std::memory_order_acquire)) {
            struct pollfd pfds[2]{};
            pfds[0].fd     = listenFd;
            pfds[0].events = POLLIN;
            pfds[1].fd     = stopPipe[0];
            pfds[1].events = POLLIN;
            const int pr   = ::poll(pfds, 2, -1);
            if (pr < 0) {
                if (errno == EINTR)
                    continue;
                break;
            }
            if (pfds[1].revents & POLLIN) {
                break;
            }
            if (!(pfds[0].revents & POLLIN)) {
                continue;
            }
            const int cfd = ::accept(listenFd, nullptr, nullptr);
            if (cfd < 0) {
                continue;
            }
    #ifdef SO_NOSIGPIPE
            {
                const int one = 1;
                (void) ::setsockopt(cfd, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof(one));
            }
    #endif
            auto sess    = std::make_shared<ClientSession>();
            sess->server = this;
            sess->fd     = cfd;
            if (::pipe(sess->stopPipe) != 0) {
                ::close(cfd);
                continue;
            }
            {
                std::lock_guard lock(sessionsMutex);
                std::erase_if(sessions, [](const std::shared_ptr<ClientSession>& s) {
                    if (!s->alive.load(std::memory_order_acquire)) {
                        if (s->readerThread.joinable()) {
                            s->readerThread.join();
                        }
                        return true;
                    }
                    return false;
                });
                sessions.push_back(sess);
            }
            sess->readerThread = std::thread([this, sess] { runClientSession(sess); });
        }
#endif
    }
};

NativeBridgeServer::NativeBridgeServer(Subsystems::BridgeRuntime* runtime) : mImpl(std::make_unique<Impl>()) {
    mImpl->runtime = runtime;
}

NativeBridgeServer::~NativeBridgeServer() noexcept {
    stop();
    if (Utils::System::IsProcessShuttingDown()) {
        (void) mImpl.release();
    }
}

auto NativeBridgeServer::start(const std::string_view endpointOverride) -> Expected<void> {
    if (!mImpl || mImpl->runtime == nullptr) {
        return Unexpected(MakeIpcError("NativeBridgeServer requires a non-null BridgeRuntime"));
    }
    const std::string desiredEndpoint =
            endpointOverride.empty() ? DefaultEndpointForPid(CurrentProcessId()) : std::string(endpointOverride);
    if (mImpl->running.load(std::memory_order_acquire)) {
        if (mImpl->endpoint == desiredEndpoint) {
            return {};
        }
        stop();
    }
    mImpl->endpoint = desiredEndpoint;

#if defined(_WIN32)
    mImpl->stopEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (mImpl->stopEvent == nullptr) {
        return Unexpected(MakeIpcError("CreateEventW failed for NativeBridgeServer"));
    }
#else
    if (::pipe(mImpl->stopPipe) != 0) {
        return Unexpected(MakeIpcError("pipe() failed for NativeBridgeServer"));
    }
    mImpl->listenFd = ::socket(AF_UNIX, SOCK_STREAM, 0);
    if (mImpl->listenFd < 0) {
        return Unexpected(MakeIpcError("socket(AF_UNIX) failed"));
    }
    ::unlink(mImpl->endpoint.c_str());
    sockaddr_un addr{};
    addr.sun_family = AF_UNIX;
    if (mImpl->endpoint.size() >= sizeof(addr.sun_path)) {
        ::close(mImpl->listenFd);
        mImpl->listenFd = -1;
        return Unexpected(MakeIpcError("Unix socket path too long"));
    }
    std::memcpy(addr.sun_path, mImpl->endpoint.c_str(), mImpl->endpoint.size() + 1);
    if (::bind(mImpl->listenFd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0) {
        const int err = errno;
        ::close(mImpl->listenFd);
        mImpl->listenFd = -1;
        return Unexpected(MakeIpcError(std::format("bind('{}') failed ({})", mImpl->endpoint, err)));
    }
    ::chmod(mImpl->endpoint.c_str(), 0600);
    if (::listen(mImpl->listenFd, 32) != 0) {
        const int err = errno;
        ::close(mImpl->listenFd);
        mImpl->listenFd = -1;
        ::unlink(mImpl->endpoint.c_str());
        return Unexpected(MakeIpcError(std::format("listen() failed ({})", err)));
    }
#endif

    mImpl->running.store(true, std::memory_order_release);
    mImpl->acceptThread = std::thread([impl = mImpl.get()] { impl->runAcceptLoop(); });
    return {};
}

void NativeBridgeServer::stop() noexcept {
    if (!mImpl || !mImpl->running.exchange(false, std::memory_order_acq_rel)) {
        return;
    }
#if defined(_WIN32)
    if (mImpl->stopEvent != nullptr) {
        SetEvent(mImpl->stopEvent);
    }
#else
    if (mImpl->stopPipe[1] >= 0) {
        const char b = 1;
        (void) ::write(mImpl->stopPipe[1], &b, 1);
    }
#endif
    if (Utils::System::IsProcessShuttingDown()) {
        if (mImpl->acceptThread.joinable()) {
            mImpl->acceptThread.detach();
        }
        if (std::unique_lock lock(mImpl->sessionsMutex, std::try_to_lock); lock.owns_lock()) {
            for (const auto& s: mImpl->sessions) {
                if (s) {
                    s->signalStop();
                    if (s->readerThread.joinable()) {
                        s->readerThread.detach();
                    }
                }
            }
        }
#if !defined(_WIN32)
        if (!mImpl->endpoint.empty()) {
            ::unlink(mImpl->endpoint.c_str());
        }
#endif
        return;
    }
    if (mImpl->acceptThread.joinable()) {
        mImpl->acceptThread.join();
    }

    std::vector<std::shared_ptr<Impl::ClientSession>> active;
    {
        std::lock_guard lock(mImpl->sessionsMutex);
        active.swap(mImpl->sessions);
    }
    for (const auto& s: active) {
        if (s) {
            s->signalStop();
        }
    }
    for (const auto& s: active) {
        if (s && s->readerThread.joinable()) {
            s->readerThread.join();
        }
    }
#if defined(_WIN32)
    if (mImpl->stopEvent != nullptr) {
        CloseHandle(mImpl->stopEvent);
        mImpl->stopEvent = nullptr;
    }
#else
    if (mImpl->listenFd >= 0) {
        ::close(mImpl->listenFd);
        mImpl->listenFd = -1;
    }
    if (!mImpl->endpoint.empty()) {
        ::unlink(mImpl->endpoint.c_str());
    }
    if (mImpl->stopPipe[0] >= 0) {
        ::close(mImpl->stopPipe[0]);
        mImpl->stopPipe[0] = -1;
    }
    if (mImpl->stopPipe[1] >= 0) {
        ::close(mImpl->stopPipe[1]);
        mImpl->stopPipe[1] = -1;
    }
#endif
    std::unique_lock lock(mImpl->shmMutex);
    mImpl->shmByKey.clear();
}

bool NativeBridgeServer::isRunning() const noexcept {
    return mImpl && mImpl->running.load(std::memory_order_acquire);
}

auto NativeBridgeServer::endpoint() const -> std::string {
    return mImpl ? mImpl->endpoint : std::string{};
}

auto NativeBridgeServer::openSharedMemory(const std::string_view plugin,
                                          const std::string_view name,
                                          const std::size_t      byteLength,
                                          const bool create) const -> Expected<std::shared_ptr<NativeSharedMemory>> {
    if (!mImpl) {
        return Unexpected(MakeIpcError("NativeBridgeServer not initialized"));
    }
    return mImpl->openSharedMemory(plugin, name, byteLength, create);
}

void NativeBridgeServer::clearPluginSharedMemory(const std::string_view ownerKey) const {
    if (!mImpl || ownerKey.empty()) {
        return;
    }
    const auto       logical = Subsystems::LogicalPluginOf(ownerKey);
    std::unique_lock lock(mImpl->shmMutex);
    for (auto it = mImpl->shmByKey.begin(); it != mImpl->shmByKey.end();) {
        const auto nul = it->first.find('\0');
        const auto p = nul == std::string::npos ? std::string_view(it->first) : std::string_view(it->first.data(), nul);
        if (p == logical) {
            it = mImpl->shmByKey.erase(it);
        } else {
            ++it;
        }
    }
}

void NativeBridgeServer::broadcastRendererPluginSync(const std::uint64_t generation) const {
    if (!mImpl || !mImpl->running.load(std::memory_order_acquire)) {
        return;
    }
    Reflect::WireWriter w(16);
    w.writeU8(static_cast<std::uint8_t>(MsgType::RendererPluginSyncPush));
    w.writePod<std::uint64_t>(generation);
    const auto frameSpan = w.span();

    std::vector<std::shared_ptr<Impl::ClientSession>> snapshot;
    {
        std::lock_guard lock(mImpl->sessionsMutex);
        snapshot = mImpl->sessions;
    }
    for (const auto& sess: snapshot) {
        if (sess && sess->alive.load(std::memory_order_acquire)) {
            (void) sess->writeFrame(0, frameSpan);
        }
    }
}

struct NativeBridgeClient::Impl {
    std::string                endpoint;
    std::atomic<bool>          connected{false};
    std::atomic<bool>          connectionNotified{false};
    std::atomic<std::uint64_t> nextReqId{1};
    std::atomic<std::uint32_t> mainPid{0};
    std::atomic<std::uint64_t> callsCompleted{0};
    std::atomic<std::uint64_t> wireCallsCompleted{0};
    std::atomic<std::uint64_t> bytesSent{0};
    std::atomic<std::uint64_t> bytesReceived{0};
    std::atomic<std::uint64_t> streamBatchesReceived{0};
    std::atomic<std::uint64_t> shmSegmentsMapped{0};

    using RawResponseHandler = std::function<void(Expected<std::vector<std::byte>>)>;

    std::mutex                                             writeMutex;
    std::mutex                                             pendingMutex;
    std::unordered_map<std::uint64_t, RawResponseHandler>  pending;
    std::mutex                                             streamMutex;
    std::unordered_map<std::uint64_t, StreamBatchCallback> streams;
    std::mutex                                             callbacksMutex;
    RendererPluginSyncCallback                             rendererSyncCallback;
    ConnectionStateCallback                                connectionStateCallback;
    std::thread                                            readerThread;

#if defined(_WIN32)
    HANDLE pipe{INVALID_HANDLE_VALUE};
    HANDLE readEvent{nullptr};
    HANDLE writeEvent{nullptr};
    HANDLE stopEvent{nullptr};
#else
    int fd{-1};
    int stopPipe[2]{-1, -1};
#endif

    void closeHandles() noexcept {
#if defined(_WIN32)
        if (pipe != INVALID_HANDLE_VALUE) {
            CloseHandle(pipe);
            pipe = INVALID_HANDLE_VALUE;
        }
        if (readEvent != nullptr) {
            CloseHandle(readEvent);
            readEvent = nullptr;
        }
        if (writeEvent != nullptr) {
            CloseHandle(writeEvent);
            writeEvent = nullptr;
        }
        if (stopEvent != nullptr) {
            CloseHandle(stopEvent);
            stopEvent = nullptr;
        }
#else
        if (fd >= 0) {
            ::shutdown(fd, SHUT_RDWR);
            ::close(fd);
            fd = -1;
        }
        if (stopPipe[0] >= 0) {
            ::close(stopPipe[0]);
            stopPipe[0] = -1;
        }
        if (stopPipe[1] >= 0) {
            ::close(stopPipe[1]);
            stopPipe[1] = -1;
        }
#endif
    }

    void failAllPending(const std::string& reason) {
        std::unordered_map<std::uint64_t, RawResponseHandler> lost;
        {
            std::lock_guard lock(pendingMutex);
            lost.swap(pending);
        }
        for (auto& cb: lost | std::views::values) {
            if (cb) {
                cb(Unexpected(MakeIpcError(reason)));
            }
        }
    }

    void notifyConnectionState(const bool isConnected) {
        if (bool expected = !isConnected;
            !connectionNotified.compare_exchange_strong(expected, isConnected, std::memory_order_acq_rel)) {
            return;
        }
        ConnectionStateCallback cb;
        {
            std::lock_guard lock(callbacksMutex);
            cb = connectionStateCallback;
        }
        if (cb) {
            try {
                cb(isConnected);
            } catch (...) {}
        }
    }

    bool sendOneWay(const std::span<const std::byte> body) {
        if (!connected.load(std::memory_order_acquire) || body.size() > kMaxFrameBytes) {
            return false;
        }
        FrameHeader hdr;
        hdr.magic     = kFrameMagic;
        hdr.bodyBytes = static_cast<std::uint32_t>(body.size());
        hdr.requestId = 0;

        bool ok = false;
        {
            std::lock_guard lock(writeMutex);
            if (connected.load(std::memory_order_acquire)) {
#if defined(_WIN32)
                ok = WriteExactOverlapped(pipe, &hdr, sizeof(hdr), writeEvent, stopEvent) &&
                     (body.empty() || WriteExactOverlapped(pipe, body.data(), body.size(), writeEvent, stopEvent));
#else
                ok = WriteExactFd(fd, &hdr, sizeof(hdr)) &&
                     (body.empty() || WriteExactFd(fd, body.data(), body.size()));
#endif
            }
        }
        if (ok) {
            bytesSent.fetch_add(sizeof(hdr) + body.size(), std::memory_order_relaxed);
        }
        return ok;
    }

    bool sendRequest(const std::span<const std::byte> body, RawResponseHandler handler) {
        if (!connected.load(std::memory_order_acquire) || body.size() > kMaxFrameBytes) {
            if (handler) {
                handler(Unexpected(MakeIpcError("NativeBridgeClient is not connected")));
            }
            return false;
        }
        const auto reqId = nextReqId.fetch_add(1, std::memory_order_relaxed);
        {
            std::lock_guard lock(pendingMutex);
            pending.emplace(reqId, std::move(handler));
        }

        FrameHeader hdr;
        hdr.magic     = kFrameMagic;
        hdr.bodyBytes = static_cast<std::uint32_t>(body.size());
        hdr.requestId = reqId;

        bool ok = false;
        {
            std::lock_guard lock(writeMutex);
            if (connected.load(std::memory_order_acquire)) {
#if defined(_WIN32)
                ok = WriteExactOverlapped(pipe, &hdr, sizeof(hdr), writeEvent, stopEvent) &&
                     (body.empty() || WriteExactOverlapped(pipe, body.data(), body.size(), writeEvent, stopEvent));
#else
                ok = WriteExactFd(fd, &hdr, sizeof(hdr)) &&
                     (body.empty() || WriteExactFd(fd, body.data(), body.size()));
#endif
            }
        }
        if (!ok) {
            RawResponseHandler cb;
            {
                std::lock_guard lock(pendingMutex);
                if (const auto it = pending.find(reqId); it != pending.end()) {
                    cb = std::move(it->second);
                    pending.erase(it);
                }
            }
            if (cb) {
                cb(Unexpected(MakeIpcError("Failed to write request frame to NativeBridge pipe")));
            }
            return false;
        }
        bytesSent.fetch_add(sizeof(hdr) + body.size(), std::memory_order_relaxed);
        return true;
    }

    auto sendRequestSync(const std::span<const std::byte> body) -> Expected<std::vector<std::byte>> {
        auto prom = std::make_shared<std::promise<Expected<std::vector<std::byte>>>>();
        auto fut  = prom->get_future();
        sendRequest(body, [prom](Expected<std::vector<std::byte>> resp) { prom->set_value(std::move(resp)); });
        return fut.get();
    }

    void runReaderLoop() {
        while (connected.load(std::memory_order_acquire)) {
            FrameHeader hdr{};
#if defined(_WIN32)
            if (!ReadExactOverlapped(pipe, &hdr, sizeof(hdr), readEvent, stopEvent)) {
                break;
            }
#else
            if (!ReadExactFd(fd, &hdr, sizeof(hdr), stopPipe[0])) {
                break;
            }
#endif
            if (hdr.magic != kFrameMagic || hdr.bodyBytes > kMaxFrameBytes) {
                break;
            }
            std::vector<std::byte> body(hdr.bodyBytes);
            if (hdr.bodyBytes > 0) {
#if defined(_WIN32)
                if (!ReadExactOverlapped(pipe, body.data(), hdr.bodyBytes, readEvent, stopEvent)) {
                    break;
                }
#else
                if (!ReadExactFd(fd, body.data(), hdr.bodyBytes, stopPipe[0])) {
                    break;
                }
#endif
            }
            bytesReceived.fetch_add(sizeof(hdr) + hdr.bodyBytes, std::memory_order_relaxed);

            if (hdr.requestId == 0) {
                Reflect::WireReader r(body);
                const auto          t = r.readU8();
                if (!t) {
                    continue;
                }
                const auto msgType = static_cast<MsgType>(*t);
                if (msgType == MsgType::StreamBatchPush) {
                    auto subId = r.readPod<std::uint64_t>();
                    auto count = r.readVarUint();
                    if (!subId || !count) {
                        continue;
                    }
                    std::vector<Reflect::BridgeValue> batch;
                    batch.reserve(std::min<std::size_t>(*count, 4096u));
                    for (std::size_t i = 0; i < *count; ++i) {
                        if (auto v = DecodeValueFrom(r, 0)) {
                            batch.push_back(std::move(*v));
                        }
                    }
                    StreamBatchCallback cb;
                    {
                        std::lock_guard lock(streamMutex);
                        if (const auto it = streams.find(*subId); it != streams.end()) {
                            cb = it->second;
                        }
                    }
                    if (cb && !batch.empty()) {
                        streamBatchesReceived.fetch_add(1, std::memory_order_relaxed);
                        cb(std::move(batch));
                    }
                } else if (msgType == MsgType::RendererPluginSyncPush) {
                    if (const auto gen = r.readPod<std::uint64_t>(); gen) {
                        RendererPluginSyncCallback cb;
                        {
                            std::lock_guard lock(callbacksMutex);
                            cb = rendererSyncCallback;
                        }
                        if (cb) {
                            try {
                                cb(*gen);
                            } catch (...) {}
                        }
                    }
                }
            } else {
                RawResponseHandler handler;
                {
                    std::lock_guard lock(pendingMutex);
                    if (const auto it = pending.find(hdr.requestId); it != pending.end()) {
                        handler = std::move(it->second);
                        pending.erase(it);
                    }
                }
                if (handler) {
                    handler(std::move(body));
                }
            }
        }
        connected.store(false, std::memory_order_release);
        failAllPending("NativeBridge pipe disconnected");
        notifyConnectionState(false);
    }
};

NativeBridgeClient::NativeBridgeClient() : mImpl(std::make_unique<Impl>()) {}

NativeBridgeClient::~NativeBridgeClient() noexcept {
    disconnect();
    if (Utils::System::IsProcessShuttingDown()) {
        (void) mImpl.release();
    }
}

auto NativeBridgeClient::connect(const std::string_view endpointOverride, const std::uint32_t timeoutMs)
        -> Expected<void> {
    if (!mImpl) {
        return Unexpected(MakeIpcError("NativeBridgeClient uninitialized"));
    }
    if (mImpl->connected.load(std::memory_order_acquire)) {
        return {};
    }

    std::vector<std::string> candidateEndpoints;
    if (!endpointOverride.empty()) {
        candidateEndpoints.emplace_back(endpointOverride);
    } else {
        const auto ancestors = AncestorProcessIds(4);
        for (const auto pid: ancestors) {
            candidateEndpoints.push_back(DefaultEndpointForPid(pid));
        }
        if (candidateEndpoints.empty()) {
            return Unexpected(MakeIpcError("Unable to determine ancestor process PID for NativeBridge connection"));
        }
    }

    const auto  deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeoutMs);
    std::string connectedEp;

#if defined(_WIN32)
    HANDLE h       = INVALID_HANDLE_VALUE;
    DWORD  lastErr = ERROR_FILE_NOT_FOUND;
    for (;;) {
        bool anyBusy = false;
        for (const auto& ep: candidateEndpoints) {
            const auto wideEp = Utf8ToWide(ep);
            h                 = CreateFileW(wideEp.c_str(),
                                            GENERIC_READ | GENERIC_WRITE,
                                            0,
                                            nullptr,
                                            OPEN_EXISTING,
                                            FILE_FLAG_OVERLAPPED,
                                            nullptr);
            if (h != INVALID_HANDLE_VALUE) {
                connectedEp = ep;
                break;
            }
            lastErr = GetLastError();
            if (lastErr == ERROR_PIPE_BUSY) {
                anyBusy = true;
                (void) WaitNamedPipeW(wideEp.c_str(), 50);
            }
        }
        if (h != INVALID_HANDLE_VALUE) {
            break;
        }
        if (std::chrono::steady_clock::now() >= deadline) {
            return Unexpected(MakeIpcError(
                    std::format("Failed to connect NativeBridge pipe '{}' ({})", candidateEndpoints.front(), lastErr)));
        }
        if (!anyBusy) {
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
        }
    }
    mImpl->endpoint   = connectedEp;
    mImpl->pipe       = h;
    mImpl->readEvent  = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    mImpl->writeEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    mImpl->stopEvent  = CreateEventW(nullptr, TRUE, FALSE, nullptr);
#else
    if (::pipe(mImpl->stopPipe) != 0) {
        return Unexpected(MakeIpcError("pipe() failed for NativeBridgeClient"));
    }
    int sfd = -1;
    for (;;) {
        for (const auto& ep: candidateEndpoints) {
            sockaddr_un addr{};
            addr.sun_family = AF_UNIX;
            if (ep.size() >= sizeof(addr.sun_path)) {
                continue;
            }
            std::memcpy(addr.sun_path, ep.c_str(), ep.size() + 1);
            const int candidateFd = ::socket(AF_UNIX, SOCK_STREAM, 0);
            if (candidateFd >= 0 && ::connect(candidateFd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == 0) {
                sfd         = candidateFd;
                connectedEp = ep;
                break;
            }
            if (candidateFd >= 0) {
                ::close(candidateFd);
            }
        }
        if (sfd >= 0) {
            break;
        }
        if (std::chrono::steady_clock::now() >= deadline) {
            mImpl->closeHandles();
            return Unexpected(
                    MakeIpcError(std::format("Failed to connect Unix socket '{}'", candidateEndpoints.front())));
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    #ifdef SO_NOSIGPIPE
    {
        const int one = 1;
        (void) ::setsockopt(sfd, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof(one));
    }
    #endif
    mImpl->endpoint = connectedEp;
    mImpl->fd       = sfd;
#endif

    mImpl->connected.store(true, std::memory_order_release);
    mImpl->readerThread = std::thread([impl = mImpl.get()] { impl->runReaderLoop(); });

    auto pingRes = ping();
    if (!pingRes) {
        disconnect();
        return Unexpected(pingRes.error());
    }
    mImpl->mainPid.store(*pingRes, std::memory_order_release);
    mImpl->notifyConnectionState(true);
    return {};
}

void NativeBridgeClient::disconnect() noexcept {
    if (!mImpl) {
        return;
    }
    mImpl->connected.store(false, std::memory_order_release);
#if defined(_WIN32)
    if (mImpl->stopEvent != nullptr) {
        SetEvent(mImpl->stopEvent);
    }
#else
    if (mImpl->stopPipe[1] >= 0) {
        const char b = 1;
        (void) ::write(mImpl->stopPipe[1], &b, 1);
    }
#endif
    if (Utils::System::IsProcessShuttingDown()) {
        if (mImpl->readerThread.joinable()) {
            mImpl->readerThread.detach();
        }
        return;
    }
    if (mImpl->readerThread.joinable()) {
        mImpl->readerThread.join();
    }
    mImpl->closeHandles();
    mImpl->failAllPending("NativeBridgeClient disconnected");
    {
        std::lock_guard lock(mImpl->streamMutex);
        mImpl->streams.clear();
    }
    mImpl->notifyConnectionState(false);
}

bool NativeBridgeClient::isConnected() const noexcept {
    return mImpl && mImpl->connected.load(std::memory_order_acquire);
}

auto NativeBridgeClient::mainPid() const noexcept -> std::uint32_t {
    return mImpl ? mImpl->mainPid.load(std::memory_order_acquire) : 0u;
}

void NativeBridgeClient::setRendererPluginSyncCallback(RendererPluginSyncCallback callback) {
    if (!mImpl) {
        return;
    }
    std::lock_guard lock(mImpl->callbacksMutex);
    mImpl->rendererSyncCallback = std::move(callback);
}

void NativeBridgeClient::setConnectionStateCallback(ConnectionStateCallback callback) {
    if (!mImpl) {
        return;
    }
    std::lock_guard lock(mImpl->callbacksMutex);
    mImpl->connectionStateCallback = std::move(callback);
}

auto NativeBridgeClient::stats() const -> NativeBridgeStats {
    NativeBridgeStats st{};
    if (!mImpl) {
        return st;
    }
    st.connected             = mImpl->connected.load(std::memory_order_acquire);
    st.mainPid               = mImpl->mainPid.load(std::memory_order_acquire);
    st.protocolVersion       = kProtocolVersion;
    st.callsCompleted        = mImpl->callsCompleted.load(std::memory_order_relaxed);
    st.wireCallsCompleted    = mImpl->wireCallsCompleted.load(std::memory_order_relaxed);
    st.bytesSent             = mImpl->bytesSent.load(std::memory_order_relaxed);
    st.bytesReceived         = mImpl->bytesReceived.load(std::memory_order_relaxed);
    st.streamBatchesReceived = mImpl->streamBatchesReceived.load(std::memory_order_relaxed);
    st.shmSegmentsMapped     = mImpl->shmSegmentsMapped.load(std::memory_order_relaxed);
    st.endpoint              = mImpl->endpoint;
    return st;
}

auto NativeBridgeClient::ping() const -> Expected<std::uint32_t> {
    Reflect::WireWriter w(8);
    w.writeU8(static_cast<std::uint8_t>(MsgType::PingReq));
    auto resp = mImpl->sendRequestSync(w.span());
    if (!resp) {
        return Unexpected(resp.error());
    }
    Reflect::WireReader r(*resp);
    auto                t   = r.readU8();
    auto                pid = r.readPod<std::uint32_t>();
    if (!t || static_cast<MsgType>(*t) != MsgType::PingResp || !pid) {
        return Unexpected(MakeIpcError("Invalid PingResp from NativeBridgeServer"));
    }
    return *pid;
}

auto NativeBridgeClient::callWireSync(const std::string_view              targetPlugin,
                                      const std::string_view              name,
                                      const std::span<const std::uint8_t> requestFrame)
        -> Expected<std::vector<std::uint8_t>> {
    auto prom = std::make_shared<std::promise<Expected<std::vector<std::uint8_t>>>>();
    auto fut  = prom->get_future();
    callWireAsync(targetPlugin, name, requestFrame, [prom](Expected<std::vector<std::uint8_t>> r) {
        prom->set_value(std::move(r));
    });
    return fut.get();
}

auto NativeBridgeClient::callValueSync(const std::string_view                      targetPlugin,
                                       const std::string_view                      name,
                                       const std::span<const Reflect::BridgeValue> args)
        -> Expected<Reflect::BridgeValue> {
    auto prom = std::make_shared<std::promise<Expected<Reflect::BridgeValue>>>();
    auto fut  = prom->get_future();
    callValueAsync(
            targetPlugin, name, args, [prom](Expected<Reflect::BridgeValue> r) { prom->set_value(std::move(r)); });
    return fut.get();
}

void NativeBridgeClient::callWireAsync(const std::string_view              targetPlugin,
                                       const std::string_view              name,
                                       const std::span<const std::uint8_t> requestFrame,
                                       WireCallback                        onComplete) const {
    Reflect::WireWriter w(64 + requestFrame.size());
    w.writeU8(static_cast<std::uint8_t>(MsgType::CallWireReq));
    w.writeString(targetPlugin);
    w.writeString(name);
    w.writeVarUint(requestFrame.size());
    w.writeBytes(requestFrame.data(), requestFrame.size());

    mImpl->sendRequest(w.span(),
                       [impl = mImpl.get(), cb = std::move(onComplete)](Expected<std::vector<std::byte>> resp) {
                           if (!cb)
                               return;
                           if (!resp) {
                               cb(Unexpected(resp.error()));
                               return;
                           }
                           Reflect::WireReader r(*resp);
                           auto                t  = r.readU8();
                           auto                ok = r.readU8();
                           if (!t || static_cast<MsgType>(*t) != MsgType::CallWireResp || !ok) {
                               cb(Unexpected(MakeIpcError("Malformed CallWireResp")));
                               return;
                           }
                           if (*ok == 0u) {
                               auto msg = r.readString();
                               cb(Unexpected(MakeIpcError(msg ? *msg : "Remote callWire error")));
                               return;
                           }
                           auto len = r.readVarUint();
                           if (!len) {
                               cb(Unexpected(len.error()));
                               return;
                           }
                           auto sp = r.readBytesSpan(*len);
                           if (!sp) {
                               cb(Unexpected(sp.error()));
                               return;
                           }
                           impl->wireCallsCompleted.fetch_add(1, std::memory_order_relaxed);
                           const auto* p = reinterpret_cast<const std::uint8_t*>(sp->data());
                           cb(std::vector(p, p + sp->size()));
                       });
}

void NativeBridgeClient::callValueAsync(const std::string_view                      targetPlugin,
                                        const std::string_view                      name,
                                        const std::span<const Reflect::BridgeValue> args,
                                        ValueCallback                               onComplete) const {
    Reflect::WireWriter w(128);
    w.writeU8(static_cast<std::uint8_t>(MsgType::CallValueReq));
    w.writeString(targetPlugin);
    w.writeString(name);
    w.writeVarUint(args.size());
    for (const auto& a: args) {
        if (auto r = EncodeValueInto(w, a, 0); !r) {
            if (onComplete) {
                onComplete(Unexpected(r.error()));
            }
            return;
        }
    }

    mImpl->sendRequest(w.span(),
                       [impl = mImpl.get(), cb = std::move(onComplete)](Expected<std::vector<std::byte>> resp) {
                           if (!cb)
                               return;
                           if (!resp) {
                               cb(Unexpected(resp.error()));
                               return;
                           }
                           Reflect::WireReader r(*resp);
                           auto                t  = r.readU8();
                           auto                ok = r.readU8();
                           if (!t || static_cast<MsgType>(*t) != MsgType::CallValueResp || !ok) {
                               cb(Unexpected(MakeIpcError("Malformed CallValueResp")));
                               return;
                           }
                           if (*ok == 0u) {
                               auto msg = r.readString();
                               cb(Unexpected(MakeIpcError(msg ? *msg : "Remote call error")));
                               return;
                           }
                           auto val = DecodeValueFrom(r, 0);
                           if (!val) {
                               cb(Unexpected(val.error()));
                               return;
                           }
                           impl->callsCompleted.fetch_add(1, std::memory_order_relaxed);
                           cb(std::move(*val));
                       });
}

auto NativeBridgeClient::getValueSync(const std::string_view callerOwnerKey,
                                      const std::string_view targetPlugin,
                                      const std::string_view name) const -> Expected<Reflect::BridgeValue> {
    auto prom = std::make_shared<std::promise<Expected<Reflect::BridgeValue>>>();
    auto fut  = prom->get_future();
    getValueAsync(callerOwnerKey, targetPlugin, name, [prom](Expected<Reflect::BridgeValue> r) {
        prom->set_value(std::move(r));
    });
    return fut.get();
}

void NativeBridgeClient::getValueAsync(const std::string_view callerOwnerKey,
                                       const std::string_view targetPlugin,
                                       const std::string_view name,
                                       ValueCallback          onComplete) const {
    Reflect::WireWriter w(96);
    w.writeU8(static_cast<std::uint8_t>(MsgType::GetValueReq));
    w.writeString(callerOwnerKey);
    w.writeString(targetPlugin);
    w.writeString(name);
    w.writeU8(0u);

    mImpl->sendRequest(w.span(),
                       [impl = mImpl.get(), cb = std::move(onComplete)](Expected<std::vector<std::byte>> resp) {
                           if (!cb) {
                               return;
                           }
                           if (!resp) {
                               cb(Unexpected(resp.error()));
                               return;
                           }
                           Reflect::WireReader r(*resp);
                           auto                t  = r.readU8();
                           auto                ok = r.readU8();
                           if (!t || static_cast<MsgType>(*t) != MsgType::GetValueResp || !ok) {
                               cb(Unexpected(MakeIpcError("Malformed GetValueResp")));
                               return;
                           }
                           if (*ok == 0u) {
                               auto msg = r.readString();
                               cb(Unexpected(MakeIpcError(msg ? *msg : "Remote getValue error")));
                               return;
                           }
                           auto val = DecodeValueFrom(r, 0);
                           if (!val) {
                               cb(Unexpected(val.error()));
                               return;
                           }
                           impl->callsCompleted.fetch_add(1, std::memory_order_relaxed);
                           cb(std::move(*val));
                       });
}

auto NativeBridgeClient::hasValueSync(const std::string_view callerOwnerKey,
                                      const std::string_view targetPlugin,
                                      const std::string_view name) const -> Expected<bool> {
    Reflect::WireWriter w(96);
    w.writeU8(static_cast<std::uint8_t>(MsgType::GetValueReq));
    w.writeString(callerOwnerKey);
    w.writeString(targetPlugin);
    w.writeString(name);
    w.writeU8(1u);

    auto resp = mImpl->sendRequestSync(w.span());
    if (!resp) {
        return Unexpected(resp.error());
    }
    Reflect::WireReader r(*resp);
    auto                t  = r.readU8();
    auto                ok = r.readU8();
    if (!t || static_cast<MsgType>(*t) != MsgType::GetValueResp || !ok) {
        return Unexpected(MakeIpcError("Malformed GetValueResp"));
    }
    if (*ok == 0u) {
        auto msg = r.readString();
        return Unexpected(MakeIpcError(msg ? *msg : "Remote hasValue error"));
    }
    auto exists = r.readU8();
    if (!exists) {
        return Unexpected(MakeIpcError("Truncated hasValue response"));
    }
    return *exists != 0u;
}

bool NativeBridgeClient::sendLog(const LogLevel         level,
                                 const std::string_view title,
                                 const std::string_view text) const {
    if (!mImpl || !mImpl->connected.load(std::memory_order_acquire)) {
        return false;
    }
    Reflect::WireWriter w(32 + title.size() + text.size());
    w.writeU8(static_cast<std::uint8_t>(MsgType::LogPush));
    w.writeU8(static_cast<std::uint8_t>(level));
    w.writeString(title);
    w.writeString(text);
    return mImpl->sendOneWay(w.span());
}

auto NativeBridgeClient::subscribeStream(const std::string_view targetPlugin,
                                         const std::string_view name,
                                         StreamBatchCallback    onBatch) const -> Expected<std::uint64_t> {
    if (!onBatch) {
        return Unexpected(MakeIpcError("Stream callback cannot be null", CommonErrorCode::InvalidArgument));
    }
    Reflect::WireWriter w(64);
    w.writeU8(static_cast<std::uint8_t>(MsgType::SubscribeStreamReq));
    w.writeString(targetPlugin);
    w.writeString(name);

    auto resp = mImpl->sendRequestSync(w.span());
    if (!resp) {
        return Unexpected(resp.error());
    }
    Reflect::WireReader r(*resp);
    auto                t  = r.readU8();
    auto                ok = r.readU8();
    if (!t || static_cast<MsgType>(*t) != MsgType::SubscribeStreamResp || !ok) {
        return Unexpected(MakeIpcError("Malformed SubscribeStreamResp"));
    }
    if (*ok == 0u) {
        auto msg = r.readString();
        return Unexpected(MakeIpcError(msg ? *msg : "subscribeStream failed"));
    }
    auto subId = r.readPod<std::uint64_t>();
    if (!subId) {
        return Unexpected(subId.error());
    }
    {
        std::lock_guard lock(mImpl->streamMutex);
        mImpl->streams.emplace(*subId, std::move(onBatch));
    }
    return *subId;
}

bool NativeBridgeClient::unsubscribeStream(const std::uint64_t subscriptionId) const {
    {
        std::lock_guard lock(mImpl->streamMutex);
        mImpl->streams.erase(subscriptionId);
    }
    if (!isConnected()) {
        return false;
    }
    Reflect::WireWriter w(16);
    w.writeU8(static_cast<std::uint8_t>(MsgType::UnsubscribeStreamReq));
    w.writePod<std::uint64_t>(subscriptionId);
    auto resp = mImpl->sendRequestSync(w.span());
    if (!resp) {
        return false;
    }
    Reflect::WireReader r(*resp);
    auto                t  = r.readU8();
    auto                ok = r.readU8();
    return t && static_cast<MsgType>(*t) == MsgType::UnsubscribeStreamResp && ok && *ok != 0u;
}

void NativeBridgeClient::unsubscribeStreamAsync(const std::uint64_t subscriptionId) const {
    {
        std::lock_guard lock(mImpl->streamMutex);
        mImpl->streams.erase(subscriptionId);
    }
    if (!isConnected()) {
        return;
    }
    Reflect::WireWriter w(16);
    w.writeU8(static_cast<std::uint8_t>(MsgType::UnsubscribeStreamReq));
    w.writePod<std::uint64_t>(subscriptionId);
    (void) mImpl->sendRequest(w.span(), nullptr);
}

auto NativeBridgeClient::openSharedMemory(const std::string_view targetPlugin,
                                          const std::string_view name,
                                          const std::size_t      byteLength,
                                          const bool create) const -> Expected<std::shared_ptr<NativeSharedMemory>> {
    Reflect::WireWriter w(64);
    w.writeU8(static_cast<std::uint8_t>(MsgType::OpenSharedMemoryReq));
    w.writeString(targetPlugin);
    w.writeString(name);
    w.writeVarUint(byteLength);
    w.writeU8(create ? 1u : 0u);

    auto resp = mImpl->sendRequestSync(w.span());
    if (!resp) {
        return Unexpected(resp.error());
    }
    Reflect::WireReader r(*resp);
    auto                t  = r.readU8();
    auto                ok = r.readU8();
    if (!t || static_cast<MsgType>(*t) != MsgType::OpenSharedMemoryResp || !ok) {
        return Unexpected(MakeIpcError("Malformed OpenSharedMemoryResp"));
    }
    if (*ok == 0u) {
        auto msg = r.readString();
        return Unexpected(MakeIpcError(msg ? *msg : "openSharedMemory failed"));
    }
    auto osName = r.readString();
    auto actual = r.readVarUint();
    if (!osName || !actual) {
        return Unexpected(MakeIpcError("Truncated OpenSharedMemoryResp"));
    }
    auto mapped = NativeSharedMemory::open(*osName, *actual);
    if (!mapped) {
        return Unexpected(mapped.error());
    }
    mImpl->shmSegmentsMapped.fetch_add(1, std::memory_order_relaxed);
    return mapped;
}

} // namespace CloverNT::Core::BridgeIpc
