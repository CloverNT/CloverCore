#pragma once

#include <algorithm>
#include <array>
#include <atomic>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

#include <CloverNT/API/Expected.hpp>
#include <CloverNT/API/Macros.hpp>
#include <CloverNT/API/Plugin/Plugin.hpp>
#include <CloverNT/API/Utils/BitFlags.hpp>
#include <CloverNT/API/Utils/FixedString.hpp>

namespace CloverNT::Memory {

using Address    = std::uintptr_t;
using ResourceId = std::uint64_t;

enum class ErrorCode : std::uint8_t {
    Unknown = 0,
    RuntimeInactive,
    PluginUnavailable,
    InvalidArgument,
    InvalidHandle,
    NoFreeSlots,
    ModuleNotFound,
    ImportNotFound,
    MemoryNotReadable,
    MemoryNotWritable,
    ProtectionFailed,
    HookInstallFailed,
    HookRemoveFailed,
};

[[nodiscard]] inline auto MakeMemoryError(const ErrorCode code, std::string message) -> Error {
    return MakeError(ErrorCategory::Memory, std::move(message), static_cast<std::int32_t>(code));
}

enum class MemoryProtection : std::uint32_t {
    None          = 0,
    Read          = 1 << 0,
    Write         = 1 << 1,
    Execute       = 1 << 2,
    ReadWrite     = Read | Write,
    ReadExec      = Read | Execute,
    ReadWriteExec = Read | Write | Execute,
};

enum class ScanAlignment : std::uint8_t {
    X1  = 1,
    X16 = 16,
};

enum class ScanHint : std::uint64_t {
    None   = 0,
    X86_64 = 1 << 0,
    Pair0  = 1 << 1,
};

} // namespace CloverNT::Memory

template <>
struct CloverNT::Utils::EnableBitFlags<CloverNT::Memory::MemoryProtection> : std::true_type {};

template <>
struct CloverNT::Utils::EnableBitFlags<CloverNT::Memory::ScanHint> : std::true_type {};

namespace CloverNT::Memory {

using Utils::operator|;
using Utils::operator&;
using Utils::operator^;
using Utils::operator~;
using Utils::operator|=;
using Utils::operator&=;
using Utils::operator^=;

[[nodiscard]] constexpr bool HasFlag(const MemoryProtection value, const MemoryProtection flag) noexcept {
    return Utils::HasFlag(value, flag);
}

class CloverNT_API Module {
public:
    Module() = default;
    Module(std::string name, Address base, std::size_t size);

    [[nodiscard]] auto name() const noexcept -> std::string const&;
    [[nodiscard]] auto base() const noexcept -> Address;
    [[nodiscard]] auto size() const noexcept -> std::size_t;
    [[nodiscard]] bool contains(Address address) const noexcept;

    [[nodiscard]] auto findExport(std::string_view symbolName) const -> Expected<Address>;
    [[nodiscard]] auto enumerateExports() const -> std::vector<std::pair<std::string, Address>>;
    [[nodiscard]] auto findSection(std::string_view sectionName) const -> Expected<std::pair<Address, std::size_t>>;

private:
    std::string mName;
    Address     mBase{};
    std::size_t mSize{};
};

struct SignatureElement {
    std::byte value{};
    std::byte mask{};

    [[nodiscard]] static constexpr auto byte(const std::byte value) noexcept -> SignatureElement {
        return {.value = value, .mask = std::byte{0xFF}};
    }

    [[nodiscard]] static constexpr auto wildcard() noexcept -> SignatureElement {
        return {};
    }

    [[nodiscard]] constexpr bool isWildcard() const noexcept {
        return mask == std::byte{0};
    }

    [[nodiscard]] constexpr bool isConcrete() const noexcept {
        return mask == std::byte{0xFF};
    }

    [[nodiscard]] constexpr bool matches(const std::byte valueToCheck) const noexcept {
        return (valueToCheck & mask) == value;
    }
};

using SignatureView = std::span<SignatureElement const>;

class CloverNT_API Signature {
public:
    Signature() = default;
    explicit Signature(std::vector<SignatureElement> elements);

    [[nodiscard]] bool empty() const noexcept;
    [[nodiscard]] auto size() const noexcept -> std::size_t;
    [[nodiscard]] auto elements() const noexcept -> SignatureView;
    [[nodiscard]] auto toString() const -> std::string;

    // NOLINTNEXTLINE(google-explicit-constructor)
    [[nodiscard]] operator SignatureView() const noexcept {
        return mElements;
    }

private:
    std::vector<SignatureElement> mElements;
};

namespace Detail {

    consteval auto SignatureHexDigit(const char c) noexcept -> std::uint8_t {
        if (c >= '0' && c <= '9') {
            return static_cast<std::uint8_t>(c - '0');
        }
        if (c >= 'A' && c <= 'F') {
            return static_cast<std::uint8_t>(c - 'A' + 10);
        }
        if (c >= 'a' && c <= 'f') {
            return static_cast<std::uint8_t>(c - 'a' + 10);
        }
        return 0xFF;
    }

    consteval auto SignatureTokenCount(const std::string_view pattern) noexcept -> std::size_t {
        std::size_t count   = 0;
        bool        inToken = false;
        for (const char c: pattern) {
            if (c == ' ') {
                inToken = false;
            } else if (!inToken) {
                inToken = true;
                ++count;
            }
        }
        return count;
    }

    template <std::size_t MaxN>
    consteval auto ParseSignatureTokens(const std::string_view pattern)
            -> std::pair<std::array<SignatureElement, MaxN>, std::size_t> {
        std::array<SignatureElement, MaxN> result{};
        std::size_t                        count = 0;

        std::size_t i = 0;
        while (i < pattern.size()) {
            if (pattern[i] == ' ') {
                ++i;
                continue;
            }
            const std::size_t start = i;
            while (i < pattern.size() && pattern[i] != ' ') {
                ++i;
            }
            const std::size_t len = i - start;

            if (len == 1) {
                if (pattern[start] != '?') {
                    throw "signature: single-character token must be '?'";
                }
                result[count++] = SignatureElement::wildcard();
            } else if (len == 2) {
                const char hi = pattern[start];
                const char lo = pattern[start + 1];
                if (hi == '?' && lo == '?') {
                    result[count++] = SignatureElement::wildcard();
                } else if (hi == '?') {
                    const auto loVal = SignatureHexDigit(lo);
                    if (loVal == 0xFF) {
                        throw "signature: invalid hex digit";
                    }
                    result[count++] = {std::byte{loVal}, std::byte{0x0F}};
                } else if (lo == '?') {
                    const auto hiVal = SignatureHexDigit(hi);
                    if (hiVal == 0xFF) {
                        throw "signature: invalid hex digit";
                    }
                    result[count++] = {static_cast<std::byte>(hiVal << 4), std::byte{0xF0}};
                } else {
                    const auto hiVal = SignatureHexDigit(hi);
                    const auto loVal = SignatureHexDigit(lo);
                    if (hiVal == 0xFF || loVal == 0xFF) {
                        throw "signature: invalid hex digit";
                    }
                    result[count++] = SignatureElement::byte(static_cast<std::byte>((hiVal << 4) | loVal));
                }
            } else {
                throw "signature: token must be 1 or 2 characters";
            }
        }

        if (count == 0) {
            throw "signature: empty pattern";
        }
        return {result, count};
    }

} // namespace Detail

template <Utils::FixedString Pattern>
[[nodiscard]] consteval auto CompileSignature() {
    constexpr auto maxN   = Detail::SignatureTokenCount(Pattern.view());
    constexpr auto parsed = Detail::ParseSignatureTokens<maxN>(Pattern.view());

    std::array<SignatureElement, parsed.second> out{};
    for (std::size_t i = 0; i < parsed.second; ++i) {
        out[i] = parsed.first[i];
    }
    return out;
}

inline namespace literals {

    /// @brief `"48 8B ? CC"_sig` -> std::array<SignatureElement, N>.
    template <Utils::FixedString Pattern>
    [[nodiscard]] consteval auto operator""_sig() {
        return CompileSignature<Pattern>();
    }

    /// @brief `"48 8B ? CC"_sigv` -> SignatureView backed by static storage.
    template <Utils::FixedString Pattern>
    [[nodiscard]] constexpr auto operator""_sigv() noexcept -> SignatureView {
        static constexpr auto storage = CompileSignature<Pattern>();
        return SignatureView{storage};
    }

} // namespace literals

struct ScanOptions {
    ScanAlignment alignment{ScanAlignment::X1};
    ScanHint      hints{ScanHint::None};
};

[[nodiscard]] CloverNT_API auto FindModule(std::string_view moduleName = {}) -> Expected<Module>;
[[nodiscard]] CloverNT_API auto EnumerateModules() -> std::vector<Module>;

[[nodiscard]] CloverNT_API auto ReadMemory(void* dest, Address source, std::size_t size) -> Expected<void>;
[[nodiscard]] CloverNT_API auto WriteMemory(Address dest, void const* source, std::size_t size) -> Expected<void>;
[[nodiscard]] CloverNT_API auto SetProtection(Address address, std::size_t size, MemoryProtection protection)
        -> Expected<MemoryProtection>;
[[nodiscard]] CloverNT_API auto SetProtectionRaw(Address address, std::size_t size, MemoryProtection protection)
        -> Expected<void>;
[[nodiscard]] CloverNT_API auto QueryProtection(Address address) -> Expected<MemoryProtection>;
[[nodiscard]] CloverNT_API bool IsReadable(Address address, std::size_t size = 1);
[[nodiscard]] CloverNT_API bool IsWritable(Address address, std::size_t size = 1);

class ScanResult {
public:
    constexpr ScanResult() noexcept = default;
    explicit constexpr ScanResult(const Address address) noexcept : mAddress(address) {}

    [[nodiscard]] constexpr bool hasResult() const noexcept {
        return mAddress != 0;
    }

    [[nodiscard]] explicit constexpr operator bool() const noexcept {
        return hasResult();
    }

    [[nodiscard]] constexpr auto get() const noexcept -> Address {
        return mAddress;
    }

    template <std::integral Int>
    [[nodiscard]] auto read(const std::size_t offset = 0) const -> Expected<Int> {
        if (!hasResult()) {
            return Unexpected(MakeMemoryError(ErrorCode::InvalidHandle, "Scan produced no result"));
        }
        Int value{};
        if (auto result = ReadMemory(&value, mAddress + offset, sizeof(Int)); !result) {
            return Unexpected(result.error());
        }
        return value;
    }

    [[nodiscard]] auto rel(const std::size_t offset, const std::size_t remaining = 0) const -> Expected<Address> {
        auto displacement = read<std::int32_t>(offset);
        if (!displacement) {
            return Unexpected(displacement.error());
        }
        return mAddress + offset + sizeof(std::int32_t) + remaining + static_cast<Address>(*displacement);
    }

private:
    Address mAddress{};
};

struct ResourceOptions {
    std::weak_ptr<Plugin::Plugin> owner;
};

class CloverNT_API PatchHandle {
public:
    PatchHandle() = default;
    explicit PatchHandle(ResourceId id) noexcept;
    ~PatchHandle();

    PatchHandle(PatchHandle const&)            = delete;
    PatchHandle& operator=(PatchHandle const&) = delete;

    PatchHandle(PatchHandle&& other) noexcept;
    auto operator=(PatchHandle&& other) noexcept -> PatchHandle&;

    [[nodiscard]] explicit operator bool() const noexcept;
    [[nodiscard]] auto     id() const noexcept -> ResourceId;
    [[nodiscard]] bool     isApplied() const;

    [[nodiscard]] auto apply() const -> Expected<void>;
    [[nodiscard]] auto restore() const -> Expected<void>;
    [[nodiscard]] auto remove() -> Expected<void>;
    [[nodiscard]] auto pin() -> Expected<void>;

private:
    ResourceId mId{};
};

template <class T>
    requires std::is_trivially_copyable_v<T>
[[nodiscard]] auto Read(const Address address) -> Expected<T> {
    T value{};
    if (auto result = ReadMemory(&value, address, sizeof(T)); !result) {
        return Unexpected(result.error());
    }
    return value;
}

template <class T>
    requires std::is_trivially_copyable_v<T>
[[nodiscard]] auto Write(const Address address, T const& value) -> Expected<void> {
    return WriteMemory(address, &value, sizeof(T));
}

[[nodiscard]] CloverNT_API auto ReadBytes(Address address, std::size_t size) -> Expected<std::vector<std::uint8_t>>;
[[nodiscard]] CloverNT_API auto WriteBytes(Address address, std::span<std::uint8_t const> bytes) -> Expected<void>;

[[nodiscard]] CloverNT_API auto ParseSignature(std::string_view pattern) -> Expected<Signature>;

[[nodiscard]] CloverNT_API auto
FindFirst(std::string_view moduleName, std::string_view pattern, ScanOptions options = {}) -> ScanResult;
[[nodiscard]] CloverNT_API auto FindFirst(Module const& module, std::string_view pattern, ScanOptions options = {})
        -> ScanResult;
[[nodiscard]] CloverNT_API auto FindAll(std::string_view moduleName, std::string_view pattern, ScanOptions options = {})
        -> std::vector<ScanResult>;
[[nodiscard]] CloverNT_API auto FindAll(Module const& module, std::string_view pattern, ScanOptions options = {})
        -> std::vector<ScanResult>;

[[nodiscard]] CloverNT_API auto
FindFirst(std::string_view moduleName, SignatureView signature, ScanOptions options = {}) -> ScanResult;
[[nodiscard]] CloverNT_API auto FindFirst(Module const& module, SignatureView signature, ScanOptions options = {})
        -> ScanResult;
[[nodiscard]] CloverNT_API auto FindAll(std::string_view moduleName, SignatureView signature, ScanOptions options = {})
        -> std::vector<ScanResult>;
[[nodiscard]] CloverNT_API auto FindAll(Module const& module, SignatureView signature, ScanOptions options = {})
        -> std::vector<ScanResult>;
[[nodiscard]] CloverNT_API auto FindFirstInSection(std::string_view moduleName,
                                                   std::string_view sectionName,
                                                   SignatureView    signature,
                                                   ScanOptions      options = {}) -> ScanResult;
[[nodiscard]] CloverNT_API auto FindAllInSection(std::string_view moduleName,
                                                 std::string_view sectionName,
                                                 SignatureView    signature,
                                                 ScanOptions      options = {}) -> std::vector<ScanResult>;

[[nodiscard]] CloverNT_API auto CreatePatch(Address                   address,
                                            std::vector<std::uint8_t> bytes,
                                            const ResourceOptions&    options = {}) -> Expected<PatchHandle>;
[[nodiscard]] CloverNT_API auto CreateNopPatch(Address address, std::size_t size, const ResourceOptions& options = {})
        -> Expected<PatchHandle>;

namespace Detail {

    class CloverNT_API ResourcePayload {
    public:
        virtual ~ResourcePayload();

        virtual void quiesce() noexcept {}
    };

    [[nodiscard]] CloverNT_API auto CreateInlineHook(Address                              target,
                                                     Address                              detour,
                                                     int                                  priority,
                                                     void**                               originalSlot,
                                                     const std::weak_ptr<Plugin::Plugin>& owner,
                                                     std::shared_ptr<ResourcePayload> payload) -> Expected<ResourceId>;
    [[nodiscard]] CloverNT_API auto CreateImportHook(std::string_view                     moduleName,
                                                     std::string_view                     importModule,
                                                     std::string_view                     functionName,
                                                     Address                              detour,
                                                     int                                  priority,
                                                     void**                               originalSlot,
                                                     const std::weak_ptr<Plugin::Plugin>& owner,
                                                     std::shared_ptr<ResourcePayload> payload) -> Expected<ResourceId>;

    [[nodiscard]] CloverNT_API auto EnableResource(ResourceId id) -> Expected<void>;
    [[nodiscard]] CloverNT_API auto DisableResource(ResourceId id) -> Expected<void>;
    [[nodiscard]] CloverNT_API auto RemoveResource(ResourceId id) -> Expected<void>;
    [[nodiscard]] CloverNT_API bool IsResourceEnabled(ResourceId id);

    struct CoreRelayHandle {
        Address     entryAddress{};
        void**      targetSlot{};
        std::size_t entrySpan{};

        [[nodiscard]] constexpr explicit operator bool() const noexcept {
            return entryAddress != 0 && targetSlot != nullptr;
        }
    };

    [[nodiscard]] CloverNT_API auto AllocateCoreRelay(void* initialTarget) noexcept -> CoreRelayHandle;
    CloverNT_API void               RedirectCoreRelay(CoreRelayHandle relay, void* newTarget) noexcept;
    CloverNT_API void               ReleaseCoreRelay(CoreRelayHandle relay) noexcept;

    CloverNT_API void QuiesceHookTrampoline(Address                    entryAddress,
                                            std::size_t                entrySpan,
                                            std::atomic<std::int32_t>& inFlight,
                                            std::int32_t               selfDepth) noexcept;

} // namespace Detail

} // namespace CloverNT::Memory
