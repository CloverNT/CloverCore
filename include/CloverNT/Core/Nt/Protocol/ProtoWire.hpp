#pragma once
#include <CloverNT/API/Expected.hpp>

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace CloverNT::Core::NtEngine {

enum class WireType : std::uint8_t {
    Varint          = 0,
    Fixed64         = 1,
    LengthDelimited = 2,
    Fixed32         = 5,
};

struct ProtoFieldView {
    std::uint32_t                 fieldNumber{};
    WireType                      wireType{WireType::Varint};
    std::uint64_t                 varintValue{};
    std::uint32_t                 fixed32Value{};
    std::uint64_t                 fixed64Value{};
    std::span<const std::uint8_t> bytesValue{};

    [[nodiscard]] auto asString() const -> std::string {
        return std::string{reinterpret_cast<const char*>(bytesValue.data()), bytesValue.size()};
    }

    [[nodiscard]] auto asStringView() const noexcept -> std::string_view {
        return std::string_view{reinterpret_cast<const char*>(bytesValue.data()), bytesValue.size()};
    }
};

class ProtoReader {
public:
    explicit ProtoReader(const std::span<const std::uint8_t> data) noexcept : mData(data) {}

    [[nodiscard]] bool eof() const noexcept {
        return mPos >= mData.size();
    }

    [[nodiscard]] auto remaining() const noexcept -> std::size_t {
        return mPos < mData.size() ? mData.size() - mPos : 0;
    }

    [[nodiscard]] bool next(ProtoFieldView& out) noexcept;

    [[nodiscard]] static auto parseAll(std::span<const std::uint8_t> data) -> std::vector<ProtoFieldView>;
    [[nodiscard]] static auto findVarint(std::span<const std::uint8_t> data, std::uint32_t fieldNumber) noexcept
            -> std::optional<std::uint64_t>;
    [[nodiscard]] static auto findString(std::span<const std::uint8_t> data, std::uint32_t fieldNumber)
            -> std::optional<std::string>;
    [[nodiscard]] static auto findBytes(std::span<const std::uint8_t> data, std::uint32_t fieldNumber) noexcept
            -> std::optional<std::span<const std::uint8_t>>;
    [[nodiscard]] static auto findAllBytes(std::span<const std::uint8_t> data, std::uint32_t fieldNumber)
            -> std::vector<std::span<const std::uint8_t>>;

private:
    [[nodiscard]] bool readVarint(std::uint64_t& out) noexcept;

    std::span<const std::uint8_t> mData;
    std::size_t                   mPos{};
};

class ProtoWriter {
public:
    ProtoWriter() = default;

    auto writeVarint(std::uint32_t fieldNumber, std::uint64_t value) -> ProtoWriter&;
    auto writeInt64(std::uint32_t fieldNumber, std::int64_t value) -> ProtoWriter& {
        return writeVarint(fieldNumber, static_cast<std::uint64_t>(value));
    }
    auto writeBool(std::uint32_t fieldNumber, bool value) -> ProtoWriter& {
        return writeVarint(fieldNumber, value ? 1u : 0u);
    }
    auto writeFixed32(std::uint32_t fieldNumber, std::uint32_t value) -> ProtoWriter&;
    auto writeFixed64(std::uint32_t fieldNumber, std::uint64_t value) -> ProtoWriter&;
    auto writeBytes(std::uint32_t fieldNumber, std::span<const std::uint8_t> bytes) -> ProtoWriter&;
    auto writeString(std::uint32_t fieldNumber, std::string_view text) -> ProtoWriter&;
    auto writeMessage(std::uint32_t fieldNumber, const ProtoWriter& nested) -> ProtoWriter&;

    [[nodiscard]] auto bytes() const noexcept -> const std::vector<std::uint8_t>& {
        return mBuf;
    }

    [[nodiscard]] auto finish() && noexcept -> std::vector<std::uint8_t> {
        return std::move(mBuf);
    }

private:
    void appendRawVarint(std::uint64_t value);
    void appendTag(std::uint32_t fieldNumber, WireType wireType);

    std::vector<std::uint8_t> mBuf;
};

struct OidbEnvelope {
    std::uint32_t             cmd{};
    std::uint32_t             serviceType{};
    std::uint32_t             result{};
    std::vector<std::uint8_t> body;
    std::string               errorMsg;
};

[[nodiscard]] auto encodeOidbPacket(std::uint32_t                 cmd,
                                    std::uint32_t                 serviceType,
                                    std::span<const std::uint8_t> body,
                                    std::string_view              clientVersion = {}) -> std::vector<std::uint8_t>;

[[nodiscard]] auto decodeOidbPacket(std::span<const std::uint8_t> raw) -> Expected<OidbEnvelope>;

[[nodiscard]] auto crc32Checksum(std::span<const std::uint8_t> data) noexcept -> std::uint32_t;
[[nodiscard]] auto gzipCompress(std::span<const std::uint8_t> data) -> std::vector<std::uint8_t>;
[[nodiscard]] auto deflateDecompress(std::span<const std::uint8_t> data) -> Expected<std::vector<std::uint8_t>>;
[[nodiscard]] auto zlibDecompress(std::span<const std::uint8_t> data) -> Expected<std::vector<std::uint8_t>>;
[[nodiscard]] auto gzipDecompress(std::span<const std::uint8_t> data) -> Expected<std::vector<std::uint8_t>>;

} // namespace CloverNT::Core::NtEngine
