#include <CloverNT/API/HostEnv.hpp>
#include <CloverNT/API/Memory/Hook.hpp>
#include <CloverNT/API/Memory/Memory.hpp>
#include <CloverNT/Core/Subsystems/HookRuntime.hpp>
#include <CloverNT/Core/Subsystems/SubsystemManager.hpp>
#include <CloverNT/Runtime/Kernel.h>

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include <Mortis/MemoryScanner.hpp>
#include <Mortis/Process.hpp>

#if defined(CloverNT_SYSTEM_WINDOWS)
    #ifndef WIN32_LEAN_AND_MEAN
        #define WIN32_LEAN_AND_MEAN
    #endif
    #ifndef NOMINMAX
        #define NOMINMAX
    #endif
    #include <Windows.h>
    #include <libhat/scanner.hpp>
    #include <libhat/signature.hpp>
    #include <algorithm>
    #include <cctype>
    #include <cstring>
    #include <filesystem>
    #include <mutex>
    #include <optional>
    #include <unordered_map>
#endif

namespace CloverNT::Memory {
namespace {

    [[nodiscard]] auto RequireHookRuntime() -> Expected<Core::Subsystems::SubsystemRef<Core::Subsystems::HookRuntime>> {
        return Core::Subsystems::SubsystemManager::getInstance().requireSubsystem<Core::Subsystems::HookRuntime>();
    }

    [[nodiscard]] auto ToErrorCode(const Mortis::ErrorCode code) noexcept -> ErrorCode {
        switch (code) {
        case Mortis::ErrorCode::MemoryNotReadable:
            return ErrorCode::MemoryNotReadable;
        case Mortis::ErrorCode::MemoryNotWritable:
            return ErrorCode::MemoryNotWritable;
        case Mortis::ErrorCode::ProtectionFailed:
            return ErrorCode::ProtectionFailed;
        case Mortis::ErrorCode::HookInstallFailed:
            return ErrorCode::HookInstallFailed;
        case Mortis::ErrorCode::HookRemoveFailed:
            return ErrorCode::HookRemoveFailed;
        case Mortis::ErrorCode::NoFreeSlots:
            return ErrorCode::NoFreeSlots;
        case Mortis::ErrorCode::ImportNotFound:
            return ErrorCode::ImportNotFound;
        case Mortis::ErrorCode::ModuleNotFound:
            return ErrorCode::ModuleNotFound;
        case Mortis::ErrorCode::InvalidArgument:
            return ErrorCode::InvalidArgument;
        case Mortis::ErrorCode::Unknown:
        default:
            return ErrorCode::Unknown;
        }
    }

    [[nodiscard]] auto FromMortis(Mortis::Result<void> const& result) -> Expected<void> {
        if (result) {
            return {};
        }
        return Unexpected(MakeMemoryError(ToErrorCode(result.code()), result.error()));
    }

    [[nodiscard]] auto ToMortis(MemoryProtection const protection) noexcept -> Mortis::MemoryProtection {
        return static_cast<Mortis::MemoryProtection>(std::to_underlying(protection));
    }

    [[nodiscard]] auto FromMortis(Mortis::MemoryProtection const protection) noexcept -> MemoryProtection {
        return static_cast<MemoryProtection>(std::to_underlying(protection));
    }

    [[nodiscard]] auto ToMortis(ScanAlignment const alignment) noexcept -> Mortis::ScanAlignment {
        return static_cast<Mortis::ScanAlignment>(std::to_underlying(alignment));
    }

    [[nodiscard]] auto ToMortis(ScanHint const hint) noexcept -> Mortis::ScanHint {
        return static_cast<Mortis::ScanHint>(std::to_underlying(hint));
    }

    [[nodiscard]] auto ToMortis(ScanOptions const options) noexcept -> Mortis::ScanOptions {
        return Mortis::ScanOptions{
                .alignment = ToMortis(options.alignment),
                .hints     = ToMortis(options.hints),
        };
    }

    [[nodiscard]] auto ToMortis(SignatureView const signature) -> std::vector<Mortis::SignatureElement> {
        std::vector<Mortis::SignatureElement> elements;
        elements.reserve(signature.size());
        for (const auto& [value, mask]: signature) {
            elements.push_back(Mortis::SignatureElement{
                    .value = value,
                    .mask  = mask,
            });
        }
        return elements;
    }

    [[nodiscard]] auto FromMortis(Mortis::Signature const& signature) -> Signature {
        std::vector<SignatureElement> elements;
        elements.reserve(signature.size());
        for (const auto& [value, mask]: signature) {
            elements.push_back(SignatureElement{
                    .value = value,
                    .mask  = mask,
            });
        }
        return Signature(std::move(elements));
    }

    [[nodiscard]] auto FromMortis(const Mortis::ScanResult result) noexcept -> ScanResult {
        return ScanResult(result.get());
    }

    [[nodiscard]] auto FromMortis(std::vector<Mortis::ScanResult> const& mortisResults) -> std::vector<ScanResult> {
        std::vector<ScanResult> results;
        results.reserve(mortisResults.size());
        for (const auto& result: mortisResults) {
            results.emplace_back(FromMortis(result));
        }
        return results;
    }

    [[nodiscard]] auto FromMortis(Mortis::Module const& module) -> Module {
        return {module.name(), module.base(), module.size()};
    }

    [[nodiscard]] auto ToMortis(Module const& module) -> Mortis::Module {
        return {module.name(), module.base(), module.size()};
    }

#if defined(CloverNT_SYSTEM_WINDOWS)
    constexpr std::uint32_t kSigCacheMagic   = 0x43534947u;
    constexpr std::uint32_t kSigCacheVersion = 1u;

    struct DiskSectionBuffer {
        std::wstring  modulePath;
        std::string   sectionName;
        std::uint32_t sectionRva{0};
        std::uint8_t* ptr{nullptr};
        std::size_t   size{0};
    };

    struct SigCacheState {
        std::mutex                                               mutex;
        bool                                                     loaded{false};
        bool                                                     dirty{false};
        std::unordered_map<std::uint64_t, std::vector<std::uint32_t>> entries;
        DiskSectionBuffer                                        activeSection{};

        ~SigCacheState() noexcept {
            if (activeSection.ptr != nullptr) {
                VirtualFree(activeSection.ptr, 0, MEM_RELEASE);
                activeSection.ptr  = nullptr;
                activeSection.size = 0;
            }
        }
    };

    auto GetSigCache() -> SigCacheState& {
        static SigCacheState instance;
        return instance;
    }

    [[nodiscard]] auto SigCacheFilePath() -> std::filesystem::path {
        wchar_t envBuf[1024]{};
        const DWORD len = GetEnvironmentVariableW(L"LOCALAPPDATA", envBuf, 1024u);
        if (len > 0 && len < 1024u) {
            return std::filesystem::path(std::wstring_view{envBuf, len}) / L"CloverNT" / L"sigcache-v1.bin";
        }
        const DWORD tmpLen = GetTempPathW(1024u, envBuf);
        if (tmpLen > 0 && tmpLen < 1024u) {
            return std::filesystem::path(std::wstring_view{envBuf, tmpLen}) / L"CloverNT" / L"sigcache-v1.bin";
        }
        return {};
    }

    [[nodiscard]] auto ReadFileExact(HANDLE file, void* dst, const std::size_t bytes) noexcept -> bool {
        auto*       out  = static_cast<std::uint8_t*>(dst);
        std::size_t done = 0;
        while (done < bytes) {
            const DWORD chunk = static_cast<DWORD>(std::min<std::size_t>(bytes - done, 0x40000000u));
            DWORD       got   = 0;
            if (!ReadFile(file, out + done, chunk, &got, nullptr) || got == 0) {
                return false;
            }
            done += got;
        }
        return true;
    }

    void LoadSigCacheLocked(SigCacheState& st) {
        if (st.loaded) {
            return;
        }
        st.loaded = true;
        const auto path = SigCacheFilePath();
        if (path.empty()) {
            return;
        }
        HANDLE file = CreateFileW(path.c_str(),
                                  GENERIC_READ,
                                  FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                  nullptr,
                                  OPEN_EXISTING,
                                  FILE_ATTRIBUTE_NORMAL,
                                  nullptr);
        if (file == INVALID_HANDLE_VALUE) {
            return;
        }
        LARGE_INTEGER sz{};
        if (!GetFileSizeEx(file, &sz) || sz.QuadPart < 12 || sz.QuadPart > 8 * 1024 * 1024) {
            CloseHandle(file);
            return;
        }
        std::vector<std::uint8_t> buf(static_cast<std::size_t>(sz.QuadPart));
        const bool                ok = ReadFileExact(file, buf.data(), buf.size());
        CloseHandle(file);
        if (!ok) {
            return;
        }
        std::size_t   pos     = 0;
        std::uint32_t magic   = 0;
        std::uint32_t version = 0;
        std::uint32_t count   = 0;
        std::memcpy(&magic, buf.data() + pos, 4u);
        pos += 4u;
        std::memcpy(&version, buf.data() + pos, 4u);
        pos += 4u;
        std::memcpy(&count, buf.data() + pos, 4u);
        pos += 4u;
        if (magic != kSigCacheMagic || version != kSigCacheVersion || count > 65536u) {
            return;
        }
        st.entries.reserve(count);
        for (std::uint32_t i = 0; i < count; ++i) {
            if (pos + 12u > buf.size()) {
                break;
            }
            std::uint64_t key  = 0;
            std::uint32_t nRva = 0;
            std::memcpy(&key, buf.data() + pos, 8u);
            pos += 8u;
            std::memcpy(&nRva, buf.data() + pos, 4u);
            pos += 4u;
            if (nRva > 1024u || pos + static_cast<std::size_t>(nRva) * 4u > buf.size()) {
                break;
            }
            std::vector<std::uint32_t> rvas(nRva);
            if (nRva > 0) {
                std::memcpy(rvas.data(), buf.data() + pos, static_cast<std::size_t>(nRva) * 4u);
                pos += static_cast<std::size_t>(nRva) * 4u;
            }
            st.entries.insert_or_assign(key, std::move(rvas));
        }
    }

    void SaveSigCacheLocked(SigCacheState& st) {
        if (!st.dirty) {
            return;
        }
        const auto path = SigCacheFilePath();
        if (path.empty()) {
            st.dirty = false;
            return;
        }
        std::error_code ec;
        std::filesystem::create_directories(path.parent_path(), ec);
        std::vector<std::uint8_t> buf;
        buf.reserve(12u + st.entries.size() * 20u);
        auto appendBytes = [&](const void* src, const std::size_t n) {
            const auto* b = static_cast<const std::uint8_t*>(src);
            buf.insert(buf.end(), b, b + n);
        };
        const std::uint32_t count = static_cast<std::uint32_t>(std::min<std::size_t>(st.entries.size(), 65536u));
        appendBytes(&kSigCacheMagic, 4u);
        appendBytes(&kSigCacheVersion, 4u);
        appendBytes(&count, 4u);
        std::uint32_t writtenEntries = 0;
        for (const auto& [key, rvas]: st.entries) {
            if (writtenEntries >= count) {
                break;
            }
            const std::uint32_t nRva = static_cast<std::uint32_t>(std::min<std::size_t>(rvas.size(), 1024u));
            appendBytes(&key, 8u);
            appendBytes(&nRva, 4u);
            if (nRva > 0) {
                appendBytes(rvas.data(), static_cast<std::size_t>(nRva) * 4u);
            }
            ++writtenEntries;
        }
        auto   tmpPath = path;
        tmpPath += L".tmp";
        HANDLE file = CreateFileW(tmpPath.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (file == INVALID_HANDLE_VALUE) {
            return;
        }
        DWORD      written = 0;
        const bool ok      = WriteFile(file, buf.data(), static_cast<DWORD>(buf.size()), &written, nullptr) != 0 &&
                             written == static_cast<DWORD>(buf.size());
        CloseHandle(file);
        if (ok) {
            (void) MoveFileExW(tmpPath.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH);
            st.dirty = false;
        } else {
            DeleteFileW(tmpPath.c_str());
        }
    }

    struct ResolvedPeSection {
        std::uintptr_t base{0};
        std::wstring   modulePath;
        std::uint32_t  timeDateStamp{0};
        std::uint32_t  sizeOfImage{0};
        std::uint32_t  sectionRva{0};
        std::uint32_t  rawOffset{0};
        std::uint32_t  rawSize{0};
    };

    [[nodiscard]] auto ResolveModulePeSection(const std::string_view moduleName, const std::string_view sectionName)
            -> std::optional<ResolvedPeSection> {
        const auto mod = Mortis::Process::FindModule(moduleName);
        if (!mod || mod->base() == 0 || mod->size() < sizeof(IMAGE_DOS_HEADER)) {
            return std::nullopt;
        }
        const auto base = mod->base();
        const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
        if (dos->e_magic != IMAGE_DOS_SIGNATURE || dos->e_lfanew <= 0 ||
            static_cast<std::size_t>(dos->e_lfanew) + sizeof(IMAGE_NT_HEADERS64) > mod->size()) {
            return std::nullopt;
        }
        const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(base + static_cast<std::size_t>(dos->e_lfanew));
        if (nt->Signature != IMAGE_NT_SIGNATURE || nt->OptionalHeader.Magic != IMAGE_NT_OPTIONAL_HDR64_MAGIC) {
            return std::nullopt;
        }
        wchar_t pathBuf[1024]{};
        const DWORD pathLen = GetModuleFileNameW(reinterpret_cast<HMODULE>(base), pathBuf, 1024u);
        if (pathLen == 0 || pathLen >= 1024u) {
            return std::nullopt;
        }
        const auto* secTable = IMAGE_FIRST_SECTION(nt);
        for (WORD i = 0; i < nt->FileHeader.NumberOfSections; ++i) {
            const auto& sec = secTable[i];
            const auto  len = strnlen(reinterpret_cast<const char*>(sec.Name), 8u);
            if (std::string_view{reinterpret_cast<const char*>(sec.Name), len} == sectionName) {
                if (sec.SizeOfRawData == 0 || sec.PointerToRawData == 0) {
                    return std::nullopt;
                }
                return ResolvedPeSection{
                        .base          = base,
                        .modulePath    = std::wstring(pathBuf, pathLen),
                        .timeDateStamp = nt->FileHeader.TimeDateStamp,
                        .sizeOfImage   = nt->OptionalHeader.SizeOfImage,
                        .sectionRva    = sec.VirtualAddress,
                        .rawOffset     = sec.PointerToRawData,
                        .rawSize       = sec.SizeOfRawData,
                };
            }
        }
        return std::nullopt;
    }

    [[nodiscard]] auto ComputeSigCacheKey(const ResolvedPeSection& sec,
                                          const std::string_view   sectionName,
                                          const SignatureView      signature,
                                          const ScanOptions        options,
                                          const bool               findAll) noexcept -> std::uint64_t {
        std::uint64_t h = 14695981039346656037ull;
        auto mix = [&](const void* p, const std::size_t n) noexcept {
            const auto* b = static_cast<const std::uint8_t*>(p);
            for (std::size_t i = 0; i < n; ++i) {
                h ^= b[i];
                h *= 1099511628211ull;
            }
        };
        const auto slash = sec.modulePath.find_last_of(L"\\/");
        const auto fileName = slash == std::wstring::npos ? std::wstring_view{sec.modulePath}
                                                          : std::wstring_view{sec.modulePath}.substr(slash + 1u);
        for (const wchar_t wc: fileName) {
            const std::uint16_t lo = static_cast<std::uint16_t>(wc >= L'A' && wc <= L'Z' ? (wc + 32) : wc);
            mix(&lo, sizeof(lo));
        }
        mix(&sec.timeDateStamp, sizeof(sec.timeDateStamp));
        mix(&sec.sizeOfImage, sizeof(sec.sizeOfImage));
        mix(sectionName.data(), sectionName.size());
        const auto alignByte = static_cast<std::uint8_t>(options.alignment);
        const auto hintsVal  = static_cast<std::uint64_t>(options.hints);
        const auto allByte   = static_cast<std::uint8_t>(findAll ? 1u : 0u);
        mix(&alignByte, sizeof(alignByte));
        mix(&hintsVal, sizeof(hintsVal));
        mix(&allByte, sizeof(allByte));
        for (const auto& [v, m]: signature) {
            const std::uint8_t pair[2]{static_cast<std::uint8_t>(v), static_cast<std::uint8_t>(m)};
            mix(pair, 2u);
        }
        return h;
    }

    [[nodiscard]] auto EnsureDiskSectionLoadedLocked(SigCacheState&           st,
                                                     const ResolvedPeSection& sec,
                                                     const std::string_view   sectionName) noexcept -> bool {
        if (st.activeSection.ptr != nullptr && st.activeSection.modulePath == sec.modulePath &&
            st.activeSection.sectionName == sectionName && st.activeSection.sectionRva == sec.sectionRva &&
            st.activeSection.size == sec.rawSize) {
            return true;
        }
        if (st.activeSection.ptr != nullptr) {
            VirtualFree(st.activeSection.ptr, 0, MEM_RELEASE);
            st.activeSection = {};
        }
        HANDLE file = CreateFileW(sec.modulePath.c_str(),
                                  GENERIC_READ,
                                  FILE_SHARE_READ | FILE_SHARE_DELETE,
                                  nullptr,
                                  OPEN_EXISTING,
                                  FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN,
                                  nullptr);
        if (file == INVALID_HANDLE_VALUE) {
            return false;
        }
        LARGE_INTEGER seekPos{};
        seekPos.QuadPart = static_cast<LONGLONG>(sec.rawOffset);
        if (!SetFilePointerEx(file, seekPos, nullptr, FILE_BEGIN)) {
            CloseHandle(file);
            return false;
        }
        auto* const buf = static_cast<std::uint8_t*>(
                VirtualAlloc(nullptr, sec.rawSize, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE));
        if (buf == nullptr) {
            CloseHandle(file);
            return false;
        }
        const bool ok = ReadFileExact(file, buf, sec.rawSize);
        CloseHandle(file);
        if (!ok) {
            VirtualFree(buf, 0, MEM_RELEASE);
            return false;
        }
        st.activeSection.modulePath  = sec.modulePath;
        st.activeSection.sectionName = std::string{sectionName};
        st.activeSection.sectionRva  = sec.sectionRva;
        st.activeSection.ptr         = buf;
        st.activeSection.size        = sec.rawSize;
        return true;
    }

    [[nodiscard]] auto ScanSectionDiskBacked(const std::string_view moduleName,
                                             const std::string_view sectionName,
                                             const SignatureView    signature,
                                             const ScanOptions      options,
                                             const bool             findAll) -> std::optional<std::vector<ScanResult>> {
        const auto sec = ResolveModulePeSection(moduleName, sectionName);
        if (!sec || signature.empty()) {
            return std::nullopt;
        }
        const std::uint64_t key = ComputeSigCacheKey(*sec, sectionName, signature, options, findAll);
        auto&               st  = GetSigCache();
        std::lock_guard     lock(st.mutex);
        LoadSigCacheLocked(st);
        if (const auto it = st.entries.find(key); it != st.entries.end()) {
            std::vector<ScanResult> out;
            out.reserve(it->second.size());
            for (const std::uint32_t rva: it->second) {
                if (rva < sec->sizeOfImage) {
                    out.emplace_back(sec->base + rva);
                }
            }
            return out;
        }

        if (!EnsureDiskSectionLoadedLocked(st, *sec, sectionName)) {
            return std::nullopt;
        }

        hat::signature hatSig;
        hatSig.reserve(signature.size());
        for (const auto& [v, m]: signature) {
            hatSig.emplace_back(v, m);
        }
        const auto* beginPtr = reinterpret_cast<const std::byte*>(st.activeSection.ptr);
        const auto* endPtr   = beginPtr + st.activeSection.size;
        const auto  hatAlign = static_cast<hat::scan_alignment>(static_cast<std::uint8_t>(options.alignment));
        const auto  hatHints = static_cast<hat::scan_hint>(static_cast<std::uint64_t>(options.hints));

        std::vector<std::uint32_t> rvas;
        std::vector<ScanResult>    out;
        if (findAll) {
            const auto hits = hat::find_all_pattern(beginPtr, endPtr, hatSig, hatAlign, hatHints);
            rvas.reserve(hits.size());
            out.reserve(hits.size());
            for (const auto& h: hits) {
                if (h.has_result()) {
                    const auto off = static_cast<std::size_t>(h.get() - beginPtr);
                    const auto rva = static_cast<std::uint32_t>(sec->sectionRva + off);
                    rvas.push_back(rva);
                    out.emplace_back(sec->base + rva);
                }
            }
        } else {
            const auto hit = hat::find_pattern(beginPtr, endPtr, hatSig, hatAlign, hatHints);
            if (hit.has_result()) {
                const auto off = static_cast<std::size_t>(hit.get() - beginPtr);
                const auto rva = static_cast<std::uint32_t>(sec->sectionRva + off);
                rvas.push_back(rva);
                out.emplace_back(sec->base + rva);
            }
        }
        st.entries.insert_or_assign(key, std::move(rvas));
        st.dirty = true;
        return out;
    }
#endif

} // namespace

Module::Module(std::string name, const Address base, const std::size_t size)
    : mName(std::move(name)), mBase(base), mSize(size) {}

auto Module::name() const noexcept -> std::string const& {
    return mName;
}

auto Module::base() const noexcept -> Address {
    return mBase;
}

auto Module::size() const noexcept -> std::size_t {
    return mSize;
}

bool Module::contains(const Address address) const noexcept {
    return address >= mBase && (address - mBase) < mSize;
}

auto Module::findExport(const std::string_view symbolName) const -> Expected<Address> {
    auto result = ToMortis(*this).findExport(symbolName);
    if (!result) {
        return Unexpected(MakeMemoryError(ErrorCode::ImportNotFound, "Export not found: " + std::string(symbolName)));
    }
    return *result;
}

auto Module::enumerateExports() const -> std::vector<std::pair<std::string, Address>> {
    std::vector<std::pair<std::string, Address>> result;
    for (auto&& [name, address]: ToMortis(*this).enumerateExports()) {
        result.emplace_back(name, address);
    }
    return result;
}

auto Module::findSection(const std::string_view sectionName) const -> Expected<std::pair<Address, std::size_t>> {
    auto result = ToMortis(*this).findSection(sectionName);
    if (!result) {
        return Unexpected(MakeMemoryError(ErrorCode::ModuleNotFound, "Section not found: " + std::string(sectionName)));
    }
    return *result;
}

Signature::Signature(std::vector<SignatureElement> elements) : mElements(std::move(elements)) {}

bool Signature::empty() const noexcept {
    return mElements.empty();
}

auto Signature::size() const noexcept -> std::size_t {
    return mElements.size();
}

auto Signature::elements() const noexcept -> SignatureView {
    return mElements;
}

auto Signature::toString() const -> std::string {
    return Mortis::Signature(ToMortis(SignatureView{mElements})).toString();
}

PatchHandle::PatchHandle(const ResourceId id) noexcept : mId(id) {}

PatchHandle::~PatchHandle() {
    try {
        (void) remove();
    } catch (...) {}
}

PatchHandle::PatchHandle(PatchHandle&& other) noexcept : mId(std::exchange(other.mId, 0)) {}

auto PatchHandle::operator=(PatchHandle&& other) noexcept -> PatchHandle& {
    if (this != &other) {
        try {
            (void) remove();
        } catch (...) {}
        mId = std::exchange(other.mId, 0);
    }
    return *this;
}

PatchHandle::operator bool() const noexcept {
    return mId != 0;
}

auto PatchHandle::id() const noexcept -> ResourceId {
    return mId;
}

bool PatchHandle::isApplied() const {
    const auto runtime = RequireHookRuntime();
    return runtime && runtime->get().isResourceEnabled(mId);
}

auto PatchHandle::apply() const -> Expected<void> {
    const auto runtime = RequireHookRuntime();
    if (!runtime) {
        return Unexpected(runtime.error());
    }
    return runtime->get().enableResource(mId);
}

auto PatchHandle::restore() const -> Expected<void> {
    const auto runtime = RequireHookRuntime();
    if (!runtime) {
        return Unexpected(runtime.error());
    }
    return runtime->get().disableResource(mId);
}

auto PatchHandle::remove() -> Expected<void> {
    if (mId == 0) {
        return {};
    }

    auto runtime = RequireHookRuntime();
    if (!runtime) {
        return Unexpected(runtime.error());
    }

    if (auto removed = runtime->get().removeResource(mId); !removed) {
        return Unexpected(removed.error());
    }

    mId = 0;
    return {};
}

auto PatchHandle::pin() -> Expected<void> {
    if (mId == 0) {
        return {};
    }

    auto runtime = RequireHookRuntime();
    if (!runtime) {
        return Unexpected(runtime.error());
    }

    if (auto pinned = runtime->get().pinResource(mId); !pinned) {
        return Unexpected(pinned.error());
    }

    mId = 0;
    return {};
}

auto FindModule(const std::string_view moduleName) -> Expected<Module> {
    const auto module = Mortis::Process::FindModule(moduleName);
    if (!module) {
        return Unexpected(MakeMemoryError(ErrorCode::ModuleNotFound, "Module not found: " + std::string(moduleName)));
    }
    return FromMortis(*module);
}

auto EnumerateModules() -> std::vector<Module> {
    const auto          mortisModules = Mortis::Process::EnumerateModules();
    std::vector<Module> modules;
    modules.reserve(mortisModules.size());
    for (const auto& module: mortisModules) {
        modules.emplace_back(FromMortis(module));
    }
    return modules;
}

auto ReadMemory(void* dest, const Address source, const std::size_t size) -> Expected<void> {
    return FromMortis(Mortis::Process::ReadMemory(dest, source, size));
}

auto WriteMemory(const Address dest, void const* source, const std::size_t size) -> Expected<void> {
    return FromMortis(Mortis::Process::WriteMemory(dest, source, size));
}

auto SetProtection(const Address address, const std::size_t size, const MemoryProtection protection)
        -> Expected<MemoryProtection> {
    const auto result = Mortis::Process::SetProtection(address, size, ToMortis(protection));
    if (!result) {
        return Unexpected(MakeMemoryError(ToErrorCode(result.code()), result.error()));
    }
    return FromMortis(result.value());
}

auto SetProtectionRaw(const Address address, const std::size_t size, const MemoryProtection protection)
        -> Expected<void> {
    return FromMortis(Mortis::Process::SetProtectionRaw(address, size, ToMortis(protection)));
}

auto QueryProtection(const Address address) -> Expected<MemoryProtection> {
    const auto result = Mortis::Process::QueryProtection(address);
    if (!result) {
        return Unexpected(MakeMemoryError(ToErrorCode(result.code()), result.error()));
    }
    return FromMortis(result.value());
}

bool IsReadable(const Address address, const std::size_t size) {
    return Mortis::Process::IsReadable(address, size);
}

bool IsWritable(const Address address, const std::size_t size) {
    return Mortis::Process::IsWritable(address, size);
}

auto ReadBytes(const Address address, const std::size_t size) -> Expected<std::vector<std::uint8_t>> {
    std::vector<std::uint8_t> bytes(size);
    if (auto result = ReadMemory(bytes.data(), address, bytes.size()); !result) {
        return Unexpected(result.error());
    }
    return bytes;
}

auto WriteBytes(const Address address, const std::span<std::uint8_t const> bytes) -> Expected<void> {
    return WriteMemory(address, bytes.data(), bytes.size());
}

auto ParseSignature(const std::string_view pattern) -> Expected<Signature> {
    const auto signature = Mortis::MemoryScanner::ParseSignature(pattern);
    if (!signature) {
        return Unexpected(
                MakeMemoryError(ErrorCode::InvalidArgument, "Invalid signature pattern: " + std::string(pattern)));
    }
    return FromMortis(*signature);
}

auto FindFirst(const std::string_view moduleName, const std::string_view pattern, const ScanOptions options)
        -> ScanResult {
    return FromMortis(Mortis::MemoryScanner::FindFirst(moduleName, pattern, ToMortis(options)));
}

auto FindFirst(const Module& module, const std::string_view pattern, const ScanOptions options) -> ScanResult {
    return FromMortis(Mortis::MemoryScanner::FindFirst(ToMortis(module), pattern, ToMortis(options)));
}

auto FindAll(const std::string_view moduleName, const std::string_view pattern, const ScanOptions options)
        -> std::vector<ScanResult> {
    return FromMortis(Mortis::MemoryScanner::FindAll(moduleName, pattern, ToMortis(options)));
}

auto FindAll(const Module& module, const std::string_view pattern, const ScanOptions options)
        -> std::vector<ScanResult> {
    return FromMortis(Mortis::MemoryScanner::FindAll(ToMortis(module), pattern, ToMortis(options)));
}

auto FindFirst(const std::string_view moduleName, const SignatureView signature, const ScanOptions options)
        -> ScanResult {
    const auto mortisSignature = ToMortis(signature);
    return FromMortis(Mortis::MemoryScanner::FindFirst(moduleName, mortisSignature, ToMortis(options)));
}

auto FindFirst(const Module& module, const SignatureView signature, const ScanOptions options) -> ScanResult {
    const auto mortisSignature = ToMortis(signature);
    return FromMortis(Mortis::MemoryScanner::FindFirst(ToMortis(module), mortisSignature, ToMortis(options)));
}

auto FindAll(const std::string_view moduleName, const SignatureView signature, const ScanOptions options)
        -> std::vector<ScanResult> {
    const auto mortisSignature = ToMortis(signature);
    return FromMortis(Mortis::MemoryScanner::FindAll(moduleName, mortisSignature, ToMortis(options)));
}

auto FindAll(const Module& module, const SignatureView signature, const ScanOptions options)
        -> std::vector<ScanResult> {
    const auto mortisSignature = ToMortis(signature);
    return FromMortis(Mortis::MemoryScanner::FindAll(ToMortis(module), mortisSignature, ToMortis(options)));
}

auto FindFirstInSection(const std::string_view moduleName,
                        const std::string_view sectionName,
                        const SignatureView    signature,
                        const ScanOptions      options) -> ScanResult {
#if defined(CloverNT_SYSTEM_WINDOWS)
    if (const auto diskHits = ScanSectionDiskBacked(moduleName, sectionName, signature, options, false); diskHits) {
        return diskHits->empty() ? ScanResult{} : diskHits->front();
    }
#endif
    const auto mortisSignature = ToMortis(signature);
    return FromMortis(
            Mortis::MemoryScanner::FindInSection(moduleName, sectionName, mortisSignature, ToMortis(options)));
}

auto FindAllInSection(const std::string_view moduleName,
                      const std::string_view sectionName,
                      const SignatureView    signature,
                      const ScanOptions      options) -> std::vector<ScanResult> {
#if defined(CloverNT_SYSTEM_WINDOWS)
    if (const auto diskHits = ScanSectionDiskBacked(moduleName, sectionName, signature, options, true); diskHits) {
        return *diskHits;
    }
#endif
    const auto mortisSignature = ToMortis(signature);
    return FromMortis(
            Mortis::MemoryScanner::FindAllInSection(moduleName, sectionName, mortisSignature, ToMortis(options)));
}

void FlushAndReleaseScanCache() noexcept {
#if defined(CloverNT_SYSTEM_WINDOWS)
    try {
        auto&           st = GetSigCache();
        std::lock_guard lock(st.mutex);
        SaveSigCacheLocked(st);
        if (st.activeSection.ptr != nullptr) {
            VirtualFree(st.activeSection.ptr, 0, MEM_RELEASE);
            st.activeSection = {};
        }
    } catch (...) {}
#endif
}

auto CreatePatch(const Address address, std::vector<std::uint8_t> bytes, const ResourceOptions& options)
        -> Expected<PatchHandle> {
    auto runtime = RequireHookRuntime();
    if (!runtime) {
        return Unexpected(runtime.error());
    }
    return runtime->get().createPatch(address, std::move(bytes), options);
}

auto CreateNopPatch(const Address address, const std::size_t size, const ResourceOptions& options)
        -> Expected<PatchHandle> {
    auto runtime = RequireHookRuntime();
    if (!runtime) {
        return Unexpected(runtime.error());
    }
    return runtime->get().createNopPatch(address, size, options);
}

namespace Detail {

    ResourcePayload::~ResourcePayload() = default;

    auto CreateInlineHook(const Address                        target,
                          const Address                        detour,
                          const int                            priority,
                          void**                               originalSlot,
                          const std::weak_ptr<Plugin::Plugin>& owner,
                          std::shared_ptr<ResourcePayload>     payload) -> Expected<ResourceId> {
        auto runtime = RequireHookRuntime();
        if (!runtime) {
            return Unexpected(runtime.error());
        }
        return runtime->get().createInlineHook(target, detour, priority, originalSlot, owner, std::move(payload));
    }

    auto CreateImportHook(const std::string_view               moduleName,
                          const std::string_view               importModule,
                          const std::string_view               functionName,
                          const Address                        detour,
                          const int                            priority,
                          void**                               originalSlot,
                          const std::weak_ptr<Plugin::Plugin>& owner,
                          std::shared_ptr<ResourcePayload>     payload) -> Expected<ResourceId> {
        auto runtime = RequireHookRuntime();
        if (!runtime) {
            return Unexpected(runtime.error());
        }
        return runtime->get().createImportHook(
                moduleName, importModule, functionName, detour, priority, originalSlot, owner, std::move(payload));
    }

    auto EnableResource(const ResourceId id) -> Expected<void> {
        auto runtime = RequireHookRuntime();
        if (!runtime) {
            return Unexpected(runtime.error());
        }
        return runtime->get().enableResource(id);
    }

    auto DisableResource(const ResourceId id) -> Expected<void> {
        auto runtime = RequireHookRuntime();
        if (!runtime) {
            return Unexpected(runtime.error());
        }
        return runtime->get().disableResource(id);
    }

    auto RemoveResource(const ResourceId id) -> Expected<void> {
        auto runtime = RequireHookRuntime();
        if (!runtime) {
            return Unexpected(runtime.error());
        }
        return runtime->get().removeResource(id);
    }

    bool IsResourceEnabled(const ResourceId id) {
        const auto runtime = RequireHookRuntime();
        return runtime && runtime->get().isResourceEnabled(id);
    }

    void QuiesceHookTrampoline(const Address              entryAddress,
                               const std::size_t          entrySpan,
                               std::atomic<std::int32_t>& inFlight,
                               const std::int32_t         selfDepth) noexcept {
        using QuiesceFn = void(CloverNT_KERNEL_CALL*)(CloverAddress, std::size_t, std::int32_t*, std::int32_t);
        if (const auto fn = reinterpret_cast<QuiesceFn>(Host::ResolveHostSymbol("CloverHookQuiesce")); fn != nullptr) {
            static_assert(sizeof(std::atomic<std::int32_t>) == sizeof(std::int32_t) &&
                          alignof(std::atomic<std::int32_t>) == alignof(std::int32_t) &&
                          std::atomic<std::int32_t>::is_always_lock_free);
            fn(static_cast<CloverAddress>(entryAddress),
               entrySpan,
               reinterpret_cast<std::int32_t*>(&inFlight),
               selfDepth);
            return;
        }

        while (inFlight.load(std::memory_order_acquire) > selfDepth) {
            std::this_thread::yield();
        }
        if (selfDepth != 0 || entryAddress == 0 || entrySpan == 0) {
            return;
        }

        for (int y = 0; y < 8; ++y) {
            std::this_thread::yield();
        }
    }

} // namespace Detail

namespace Hook {

    Handle::Handle(const ResourceId id) noexcept : mId(id) {}

    Handle::~Handle() {
        try {
            (void) remove();
        } catch (...) {}
    }

    Handle::Handle(Handle&& other) noexcept : mId(std::exchange(other.mId, 0)) {}

    auto Handle::operator=(Handle&& other) noexcept -> Handle& {
        if (this != &other) {
            try {
                (void) remove();
            } catch (...) {}
            mId = std::exchange(other.mId, 0);
        }
        return *this;
    }

    Handle::operator bool() const noexcept {
        return mId != 0;
    }

    auto Handle::id() const noexcept -> ResourceId {
        return mId;
    }

    bool Handle::isEnabled() const {
        const auto runtime = RequireHookRuntime();
        return runtime && runtime->get().isResourceEnabled(mId);
    }

    auto Handle::enable() const -> Expected<void> {
        const auto runtime = RequireHookRuntime();
        if (!runtime) {
            return Unexpected(runtime.error());
        }
        return runtime->get().enableResource(mId);
    }

    auto Handle::disable() const -> Expected<void> {
        auto runtime = RequireHookRuntime();
        if (!runtime) {
            return Unexpected(runtime.error());
        }
        return runtime->get().disableResource(mId);
    }

    auto Handle::remove() -> Expected<void> {
        if (mId == 0) {
            return {};
        }

        auto runtime = RequireHookRuntime();
        if (!runtime) {
            return Unexpected(runtime.error());
        }

        if (auto removed = runtime->get().removeResource(mId); !removed) {
            return Unexpected(removed.error());
        }

        mId = 0;
        return {};
    }

    auto Handle::pin() -> Expected<void> {
        if (mId == 0) {
            return {};
        }

        auto runtime = RequireHookRuntime();
        if (!runtime) {
            return Unexpected(runtime.error());
        }

        if (auto pinned = runtime->get().pinResource(mId); !pinned) {
            return Unexpected(pinned.error());
        }

        mId = 0;
        return {};
    }

} // namespace Hook

} // namespace CloverNT::Memory
