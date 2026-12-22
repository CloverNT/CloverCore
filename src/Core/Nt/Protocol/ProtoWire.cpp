#include <CloverNT/Core/Nt/Protocol/ProtoWire.hpp>
#include <CloverNT/Core/Utils/Compression.hpp>
#include <CloverNT/Core/Utils/Crypto.hpp>

#include <utility>

namespace CloverNT::Core::Nt {

bool ProtoReader::readVarint(std::uint64_t& out) noexcept {
    out                = 0;
    unsigned int shift = 0;
    while (mPos < mData.size() && shift < 64) {
        const std::uint8_t byte = mData[mPos++];
        out |= static_cast<std::uint64_t>(byte & 0x7Fu) << shift;
        if ((byte & 0x80u) == 0) {
            return true;
        }
        shift += 7;
    }
    return false;
}

bool ProtoReader::next(ProtoFieldView& out) noexcept {
    if (eof()) {
        return false;
    }
    std::uint64_t tag = 0;
    if (!readVarint(tag) || tag == 0) {
        mPos = mData.size();
        return false;
    }
    const auto fieldNum = static_cast<std::uint32_t>(tag >> 3);
    const auto wire     = static_cast<std::uint8_t>(tag & 0x07u);
    if (fieldNum == 0) {
        mPos = mData.size();
        return false;
    }

    out             = ProtoFieldView{};
    out.fieldNumber = fieldNum;
    switch (wire) {
    case 0: {
        out.wireType = WireType::Varint;
        if (!readVarint(out.varintValue)) {
            mPos = mData.size();
            return false;
        }
        return true;
    }
    case 1: {
        out.wireType = WireType::Fixed64;
        if (remaining() < 8) {
            mPos = mData.size();
            return false;
        }
        std::uint64_t v = 0;
        for (int i = 0; i < 8; ++i) {
            v |= static_cast<std::uint64_t>(mData[mPos + i]) << (i * 8);
        }
        mPos += 8;
        out.fixed64Value = v;
        return true;
    }
    case 2: {
        out.wireType      = WireType::LengthDelimited;
        std::uint64_t len = 0;
        if (!readVarint(len) || len > remaining()) {
            mPos = mData.size();
            return false;
        }
        out.bytesValue = mData.subspan(mPos, len);
        mPos += len;
        return true;
    }
    case 5: {
        out.wireType = WireType::Fixed32;
        if (remaining() < 4) {
            mPos = mData.size();
            return false;
        }
        std::uint32_t v = 0;
        for (int i = 0; i < 4; ++i) {
            v |= static_cast<std::uint32_t>(mData[mPos + i]) << (i * 8);
        }
        mPos += 4;
        out.fixed32Value = v;
        return true;
    }
    default:
        mPos = mData.size();
        return false;
    }
}

auto ProtoReader::parseAll(const std::span<const std::uint8_t> data) -> std::vector<ProtoFieldView> {
    std::vector<ProtoFieldView> fields;
    ProtoReader                 reader(data);
    ProtoFieldView              field;
    while (reader.next(field)) {
        fields.push_back(field);
    }
    return fields;
}

auto ProtoReader::findVarint(const std::span<const std::uint8_t> data, const std::uint32_t fieldNumber) noexcept
        -> std::optional<std::uint64_t> {
    ProtoReader    reader(data);
    ProtoFieldView field;
    while (reader.next(field)) {
        if (field.fieldNumber == fieldNumber && field.wireType == WireType::Varint) {
            return field.varintValue;
        }
    }
    return std::nullopt;
}

auto ProtoReader::findString(const std::span<const std::uint8_t> data, const std::uint32_t fieldNumber)
        -> std::optional<std::string> {
    if (const auto bytes = findBytes(data, fieldNumber)) {
        return std::string{reinterpret_cast<const char*>(bytes->data()), bytes->size()};
    }
    return std::nullopt;
}

auto ProtoReader::findBytes(const std::span<const std::uint8_t> data, const std::uint32_t fieldNumber) noexcept
        -> std::optional<std::span<const std::uint8_t>> {
    ProtoReader    reader(data);
    ProtoFieldView field;
    while (reader.next(field)) {
        if (field.fieldNumber == fieldNumber && field.wireType == WireType::LengthDelimited) {
            return field.bytesValue;
        }
    }
    return std::nullopt;
}

auto ProtoReader::findAllBytes(const std::span<const std::uint8_t> data, const std::uint32_t fieldNumber)
        -> std::vector<std::span<const std::uint8_t>> {
    std::vector<std::span<const std::uint8_t>> result;
    ProtoReader                                reader(data);
    ProtoFieldView                             field;
    while (reader.next(field)) {
        if (field.fieldNumber == fieldNumber && field.wireType == WireType::LengthDelimited) {
            result.push_back(field.bytesValue);
        }
    }
    return result;
}

void ProtoWriter::appendRawVarint(std::uint64_t value) {
    while (value >= 0x80u) {
        mBuf.push_back(static_cast<std::uint8_t>((value & 0x7Fu) | 0x80u));
        value >>= 7;
    }
    mBuf.push_back(static_cast<std::uint8_t>(value));
}

void ProtoWriter::appendTag(const std::uint32_t fieldNumber, const WireType wireType) {
    appendRawVarint((static_cast<std::uint64_t>(fieldNumber) << 3) | static_cast<std::uint64_t>(wireType));
}

auto ProtoWriter::writeVarint(const std::uint32_t fieldNumber, const std::uint64_t value) -> ProtoWriter& {
    appendTag(fieldNumber, WireType::Varint);
    appendRawVarint(value);
    return *this;
}

auto ProtoWriter::writeFixed32(const std::uint32_t fieldNumber, const std::uint32_t value) -> ProtoWriter& {
    appendTag(fieldNumber, WireType::Fixed32);
    for (int i = 0; i < 4; ++i) {
        mBuf.push_back(static_cast<std::uint8_t>((value >> (i * 8)) & 0xFFu));
    }
    return *this;
}

auto ProtoWriter::writeFixed64(const std::uint32_t fieldNumber, const std::uint64_t value) -> ProtoWriter& {
    appendTag(fieldNumber, WireType::Fixed64);
    for (int i = 0; i < 8; ++i) {
        mBuf.push_back(static_cast<std::uint8_t>((value >> (i * 8)) & 0xFFu));
    }
    return *this;
}

auto ProtoWriter::writeBytes(const std::uint32_t fieldNumber, const std::span<const std::uint8_t> bytes)
        -> ProtoWriter& {
    appendTag(fieldNumber, WireType::LengthDelimited);
    appendRawVarint(bytes.size());
    mBuf.insert(mBuf.end(), bytes.begin(), bytes.end());
    return *this;
}

auto ProtoWriter::writeString(const std::uint32_t fieldNumber, const std::string_view text) -> ProtoWriter& {
    return writeBytes(fieldNumber, std::span{reinterpret_cast<const std::uint8_t*>(text.data()), text.size()});
}

auto ProtoWriter::writeMessage(const std::uint32_t fieldNumber, const ProtoWriter& nested) -> ProtoWriter& {
    return writeBytes(fieldNumber, nested.bytes());
}

auto EncodeOidbPacket(const std::uint32_t                 cmd,
                      const std::uint32_t                 serviceType,
                      const std::span<const std::uint8_t> body,
                      const std::string_view              clientVersion) -> std::vector<std::uint8_t> {
    ProtoWriter w;
    w.writeVarint(1, cmd);
    w.writeVarint(2, serviceType);
    w.writeBytes(4, body);
    if (!clientVersion.empty()) {
        w.writeString(12, clientVersion);
    }
    return std::move(w).finish();
}

auto DecodeOidbPacket(const std::span<const std::uint8_t> raw) -> Expected<OidbEnvelope> {
    OidbEnvelope   env;
    ProtoReader    reader(raw);
    ProtoFieldView field;
    bool           any = false;
    while (reader.next(field)) {
        any = true;
        if (field.fieldNumber == 1 && field.wireType == WireType::Varint) {
            env.cmd = static_cast<std::uint32_t>(field.varintValue);
        } else if (field.fieldNumber == 2 && field.wireType == WireType::Varint) {
            env.serviceType = static_cast<std::uint32_t>(field.varintValue);
        } else if (field.fieldNumber == 3 && field.wireType == WireType::Varint) {
            env.result = static_cast<std::uint32_t>(field.varintValue);
        } else if (field.fieldNumber == 4 && field.wireType == WireType::LengthDelimited) {
            env.body.assign(field.bytesValue.begin(), field.bytesValue.end());
        } else if (field.fieldNumber == 5 && field.wireType == WireType::LengthDelimited) {
            env.errorMsg = field.asString();
        }
    }
    if (!any && !raw.empty()) {
        return Unexpected(MakeError(ErrorCategory::System, CommonErrorCode::ParseFailed, "invalid OIDB protobuf wire"));
    }
    return env;
}

} // namespace CloverNT::Core::Nt
