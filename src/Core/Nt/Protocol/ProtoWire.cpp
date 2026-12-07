#include <CloverNT/Core/Nt/Protocol/KernelPacketFallback.hpp>
#include <CloverNT/Core/Nt/Protocol/ProtoWire.hpp>

#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <cstring>
#include <string>
#include <unordered_set>

namespace CloverNT::Core::NtEngine {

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
        out.bytesValue = mData.subspan(mPos, static_cast<std::size_t>(len));
        mPos += static_cast<std::size_t>(len);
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

auto encodeOidbPacket(const std::uint32_t                 cmd,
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

auto decodeOidbPacket(const std::span<const std::uint8_t> raw) -> Expected<OidbEnvelope> {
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
        return unexpected(makeError(ErrorCategory::System, CommonErrorCode::ParseFailed, "invalid OIDB protobuf wire"));
    }
    return env;
}

namespace {

    consteval auto makeCrc32Table() noexcept -> std::array<std::uint32_t, 256> {
        std::array<std::uint32_t, 256> table{};
        for (std::uint32_t i = 0; i < 256; ++i) {
            std::uint32_t c = i;
            for (int k = 0; k < 8; ++k) {
                c = (c & 1u) != 0 ? (0xEDB88320u ^ (c >> 1)) : (c >> 1);
            }
            table[i] = c;
        }
        return table;
    }

    constexpr auto kCrc32Table = makeCrc32Table();

    struct BitReader {
        std::span<const std::uint8_t> data;
        std::size_t                   bytePos{};
        std::uint32_t                 bitBuf{};
        int                           bitCount{};

        bool ensureBits(const int n) noexcept {
            while (bitCount < n) {
                if (bytePos >= data.size()) {
                    return false;
                }
                bitBuf |= static_cast<std::uint32_t>(data[bytePos++]) << bitCount;
                bitCount += 8;
            }
            return true;
        }

        bool readBits(const int n, std::uint32_t& out) noexcept {
            if (n == 0) {
                out = 0;
                return true;
            }
            if (!ensureBits(n)) {
                return false;
            }
            out = bitBuf & (1u << n) - 1u;
            bitBuf >>= n;
            bitCount -= n;
            return true;
        }

        void alignToByte() noexcept {
            const int drop = bitCount & 7;
            bitBuf >>= drop;
            bitCount -= drop;
        }

        bool readAlignedBytes(std::uint8_t* dst, const std::size_t len) noexcept {
            alignToByte();
            std::size_t idx = 0;
            while (bitCount >= 8 && idx < len) {
                dst[idx++] = static_cast<std::uint8_t>(bitBuf & 0xFFu);
                bitBuf >>= 8;
                bitCount -= 8;
            }
            const std::size_t rem = len - idx;
            if (bytePos + rem > data.size()) {
                return false;
            }
            if (rem > 0) {
                std::memcpy(dst + idx, data.data() + bytePos, rem);
                bytePos += rem;
            }
            return true;
        }
    };

    struct HuffmanTree {
        static constexpr int kMaxBits    = 15;
        static constexpr int kMaxSymbols = 288;

        std::array<int, kMaxBits + 1> counts{};
        std::array<int, kMaxSymbols>  symbols{};
        int                           maxLen{};

        bool build(const std::span<const std::uint8_t> lengths) noexcept {
            counts.fill(0);
            symbols.fill(0);
            maxLen = 0;
            for (const auto len: lengths) {
                if (len > kMaxBits) {
                    return false;
                }
                if (len > 0) {
                    ++counts[len];
                    if (len > maxLen) {
                        maxLen = len;
                    }
                }
            }
            std::array<int, kMaxBits + 1> offsets{};
            int                           sum = 0;
            for (int bits = 1; bits <= kMaxBits; ++bits) {
                offsets[bits] = sum;
                sum += counts[bits];
            }
            for (std::size_t sym = 0; sym < lengths.size(); ++sym) {
                const auto len = lengths[sym];
                if (len != 0) {
                    symbols[offsets[len]++] = static_cast<int>(sym);
                }
            }
            return true;
        }

        bool decode(BitReader& br, int& outSym) const noexcept {
            int code  = 0;
            int first = 0;
            int index = 0;
            for (int len = 1; len <= maxLen; ++len) {
                std::uint32_t bit = 0;
                if (!br.readBits(1, bit)) {
                    return false;
                }
                code |= static_cast<int>(bit);
                const int count = counts[len];
                if (code - count < first) {
                    outSym = symbols[index + (code - first)];
                    return true;
                }
                index += count;
                first += count;
                first <<= 1;
                code <<= 1;
            }
            return false;
        }
    };

    auto inflateErr(const std::string& msg) -> std::unexpected<Error> {
        return unexpected(makeError(ErrorCategory::General, CommonErrorCode::ParseFailed, msg));
    }

} // namespace

auto crc32Checksum(const std::span<const std::uint8_t> data) noexcept -> std::uint32_t {
    std::uint32_t crc = 0xFFFFFFFFu;
    for (const auto b: data) {
        crc = kCrc32Table[(crc ^ b) & 0xFFu] ^ (crc >> 8);
    }
    return crc ^ 0xFFFFFFFFu;
}

auto gzipCompress(const std::span<const std::uint8_t> data) -> std::vector<std::uint8_t> {
    std::vector<std::uint8_t> out;
    out.reserve(data.size() + 32 + (data.size() / 65535 + 1) * 5);

    out.insert(out.end(), {0x1Fu, 0x8Bu, 0x08u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0xFFu});

    std::size_t offset = 0;
    do {
        const std::size_t chunk   = (std::min) (data.size() - offset, std::size_t{65535});
        const bool        isFinal = (offset + chunk >= data.size());
        out.push_back(isFinal ? 0x01u : 0x00u); // BFINAL + BTYPE=00 (stored)
        const auto len  = static_cast<std::uint16_t>(chunk);
        const auto nlen = static_cast<std::uint16_t>(~len);
        out.push_back(static_cast<std::uint8_t>(len & 0xFFu));
        out.push_back(static_cast<std::uint8_t>((len >> 8) & 0xFFu));
        out.push_back(static_cast<std::uint8_t>(nlen & 0xFFu));
        out.push_back(static_cast<std::uint8_t>((nlen >> 8) & 0xFFu));
        if (chunk > 0) {
            out.insert(out.end(),
                       data.begin() + static_cast<std::ptrdiff_t>(offset),
                       data.begin() + static_cast<std::ptrdiff_t>(offset + chunk));
        }
        offset += chunk;
    } while (offset < data.size());

    const std::uint32_t crc   = crc32Checksum(data);
    const auto          isize = static_cast<std::uint32_t>(data.size() & 0xFFFFFFFFu);
    for (int i = 0; i < 4; ++i) {
        out.push_back(static_cast<std::uint8_t>((crc >> (i * 8)) & 0xFFu));
    }
    for (int i = 0; i < 4; ++i) {
        out.push_back(static_cast<std::uint8_t>((isize >> (i * 8)) & 0xFFu));
    }
    return out;
}

auto deflateDecompress(const std::span<const std::uint8_t> data) -> Expected<std::vector<std::uint8_t>> {
    static constexpr std::array kLenBase   = {3,  4,  5,  6,  7,  8,  9,  10, 11,  13,  15,  17,  19,  23, 27,
                                              31, 35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258};
    static constexpr std::array kLenExtra  = {0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2,
                                              2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0};
    static constexpr std::array kDistBase  = {1,    2,    3,    4,    5,    7,    9,    13,    17,    25,
                                              33,   49,   65,   97,   129,  193,  257,  385,   513,   769,
                                              1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577};
    static constexpr std::array kDistExtra = {0, 0, 0, 0, 1, 1, 2, 2,  3,  3,  4,  4,  5,  5,  6,
                                              6, 7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13};
    static constexpr std::array kCodeOrder = {16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15};

    BitReader                 br{.data = data};
    std::vector<std::uint8_t> out;
    out.reserve(data.size() * 2 + 64);

    bool isFinal = false;
    while (!isFinal) {
        std::uint32_t bfinal = 0;
        std::uint32_t btype  = 0;
        if (!br.readBits(1, bfinal) || !br.readBits(2, btype)) {
            return inflateErr("unexpected EOF in deflate block header");
        }
        isFinal = (bfinal != 0);

        if (btype == 0) {
            std::array<std::uint8_t, 4> hdr{};
            if (!br.readAlignedBytes(hdr.data(), 4)) {
                return inflateErr("truncated stored deflate block header");
            }
            const auto len  = static_cast<std::uint16_t>(hdr[0] | (static_cast<std::uint16_t>(hdr[1]) << 8));
            const auto nlen = static_cast<std::uint16_t>(hdr[2] | (static_cast<std::uint16_t>(hdr[3]) << 8));
            if (static_cast<std::uint16_t>(len ^ 0xFFFFu) != nlen) {
                return inflateErr("stored deflate block length complement mismatch");
            }
            const auto oldSize = out.size();
            out.resize(oldSize + len);
            if (len > 0 && !br.readAlignedBytes(out.data() + oldSize, len)) {
                return inflateErr("truncated stored deflate block payload");
            }
            continue;
        }

        HuffmanTree litLenTree{};
        HuffmanTree distTree{};

        if (btype == 1) {
            std::array<std::uint8_t, 288> litLengths{};
            for (int i = 0; i <= 143; ++i)
                litLengths[i] = 8;
            for (int i = 144; i <= 255; ++i)
                litLengths[i] = 9;
            for (int i = 256; i <= 279; ++i)
                litLengths[i] = 7;
            for (int i = 280; i <= 287; ++i)
                litLengths[i] = 8;
            std::array<std::uint8_t, 32> distLengths{};
            distLengths.fill(5);
            if (!litLenTree.build(litLengths) || !distTree.build(distLengths)) {
                return inflateErr("failed to initialize fixed Huffman table");
            }
        } else if (btype == 2) {
            std::uint32_t hlitRaw  = 0;
            std::uint32_t hdistRaw = 0;
            std::uint32_t hclenRaw = 0;
            if (!br.readBits(5, hlitRaw) || !br.readBits(5, hdistRaw) || !br.readBits(4, hclenRaw)) {
                return inflateErr("truncated dynamic Huffman header");
            }
            const int hlit  = static_cast<int>(hlitRaw) + 257;
            const int hdist = static_cast<int>(hdistRaw) + 1;
            const int hclen = static_cast<int>(hclenRaw) + 4;

            std::array<std::uint8_t, 19> codeLengths{};
            for (int i = 0; i < hclen; ++i) {
                std::uint32_t v = 0;
                if (!br.readBits(3, v)) {
                    return inflateErr("truncated code-length alphabet");
                }
                codeLengths[kCodeOrder[i]] = static_cast<std::uint8_t>(v);
            }
            HuffmanTree codeTree{};
            if (!codeTree.build(codeLengths)) {
                return inflateErr("invalid code-length Huffman tree");
            }

            std::vector<std::uint8_t> unpacked(static_cast<std::size_t>(hlit + hdist), 0);
            for (int idx = 0; idx < hlit + hdist;) {
                int sym = 0;
                if (!codeTree.decode(br, sym)) {
                    return inflateErr("failed decoding dynamic Huffman lengths");
                }
                if (sym < 16) {
                    unpacked[idx++] = static_cast<std::uint8_t>(sym);
                } else if (sym == 16) {
                    std::uint32_t repRaw = 0;
                    if (idx == 0 || !br.readBits(2, repRaw)) {
                        return inflateErr("invalid repeat code 16 in dynamic Huffman header");
                    }
                    const int          rep  = static_cast<int>(repRaw) + 3;
                    const std::uint8_t prev = unpacked[idx - 1];
                    for (int r = 0; r < rep && idx < hlit + hdist; ++r) {
                        unpacked[idx++] = prev;
                    }
                } else if (sym == 17) {
                    std::uint32_t repRaw = 0;
                    if (!br.readBits(3, repRaw)) {
                        return inflateErr("invalid repeat code 17 in dynamic Huffman header");
                    }
                    const int rep = static_cast<int>(repRaw) + 3;
                    for (int r = 0; r < rep && idx < hlit + hdist; ++r) {
                        unpacked[idx++] = 0;
                    }
                } else if (sym == 18) {
                    std::uint32_t repRaw = 0;
                    if (!br.readBits(7, repRaw)) {
                        return inflateErr("invalid repeat code 18 in dynamic Huffman header");
                    }
                    const int rep = static_cast<int>(repRaw) + 11;
                    for (int r = 0; r < rep && idx < hlit + hdist; ++r) {
                        unpacked[idx++] = 0;
                    }
                } else {
                    return inflateErr("unknown symbol in dynamic Huffman header");
                }
            }

            const std::span<const std::uint8_t> litSpan{unpacked.data(), static_cast<std::size_t>(hlit)};
            const std::span<const std::uint8_t> distSpan{unpacked.data() + hlit, static_cast<std::size_t>(hdist)};
            if (!litLenTree.build(litSpan) || !distTree.build(distSpan)) {
                return inflateErr("invalid dynamic literal/distance Huffman tree");
            }
        } else {
            return inflateErr("reserved deflate block type 3");
        }

        for (;;) {
            int sym = 0;
            if (!litLenTree.decode(br, sym)) {
                return inflateErr("failed decoding literal/length symbol");
            }
            if (sym < 256) {
                out.push_back(static_cast<std::uint8_t>(sym));
            } else if (sym == 256) {
                break;
            } else {
                const int lenIdx = sym - 257;
                if (lenIdx < 0 || lenIdx >= static_cast<int>(kLenBase.size())) {
                    return inflateErr("invalid length code in deflate stream");
                }
                std::uint32_t extraLen = 0;
                if (!br.readBits(kLenExtra[lenIdx], extraLen)) {
                    return inflateErr("truncated extra length bits");
                }
                const int matchLen = kLenBase[lenIdx] + static_cast<int>(extraLen);

                int distSym = 0;
                if (!distTree.decode(br, distSym) || distSym < 0 || distSym >= static_cast<int>(kDistBase.size())) {
                    return inflateErr("invalid distance code in deflate stream");
                }
                std::uint32_t extraDist = 0;
                if (!br.readBits(kDistExtra[distSym], extraDist)) {
                    return inflateErr("truncated extra distance bits");
                }
                const auto dist = static_cast<std::size_t>(kDistBase[distSym] + static_cast<int>(extraDist));
                if (dist == 0 || dist > out.size()) {
                    return inflateErr("back-reference distance exceeds output buffer");
                }
                for (int i = 0; i < matchLen; ++i) {
                    out.push_back(out[out.size() - dist]);
                }
            }
        }
    }
    return out;
}

auto zlibDecompress(const std::span<const std::uint8_t> data) -> Expected<std::vector<std::uint8_t>> {
    if (data.size() < 6) {
        return inflateErr("zlib stream too short");
    }
    const std::uint8_t cmf = data[0];
    const std::uint8_t flg = data[1];
    if ((cmf & 0x0Fu) != 8u || (((static_cast<unsigned>(cmf) << 8) + flg) % 31u) != 0u) {
        return inflateErr("invalid zlib header");
    }
    const std::size_t headerLen = ((flg & 0x20u) != 0) ? 6u : 2u;
    if (data.size() < headerLen + 4) {
        return inflateErr("truncated zlib stream");
    }
    return deflateDecompress(data.subspan(headerLen, data.size() - headerLen - 4));
}

auto gzipDecompress(const std::span<const std::uint8_t> data) -> Expected<std::vector<std::uint8_t>> {
    if (data.size() < 18 || data[0] != 0x1Fu || data[1] != 0x8Bu || data[2] != 0x08u) {
        return inflateErr("invalid gzip header");
    }
    const std::uint8_t flg = data[3];
    std::size_t        pos = 10;
    if ((flg & 0x04u) != 0) { // FEXTRA
        if (pos + 2 > data.size())
            return inflateErr("truncated gzip FEXTRA");
        const std::size_t xlen = data[pos] | (static_cast<std::size_t>(data[pos + 1]) << 8);
        pos += 2 + xlen;
    }
    if ((flg & 0x08u) != 0) { // FNAME
        while (pos < data.size() && data[pos] != 0)
            ++pos;
        ++pos;
    }
    if ((flg & 0x10u) != 0) { // FCOMMENT
        while (pos < data.size() && data[pos] != 0)
            ++pos;
        ++pos;
    }
    if ((flg & 0x02u) != 0) { // FHCRC
        pos += 2;
    }
    if (pos + 8 > data.size()) {
        return inflateErr("truncated gzip trailer");
    }
    return deflateDecompress(data.subspan(pos, data.size() - pos - 8));
}

namespace PacketFallback {

    auto encodeSpecialTitle0x8fc_2Body(const std::int64_t     groupId,
                                       const std::string_view memberUid,
                                       const std::string_view specialTitle,
                                       const std::int64_t     expireSeconds) -> std::vector<std::uint8_t> {
        ProtoWriter memberInfo;
        memberInfo.writeString(1, memberUid);
        memberInfo.writeString(5, specialTitle);
        memberInfo.writeInt64(6, expireSeconds);
        memberInfo.writeString(7, specialTitle); // uinName field required by 0x8fc_2 server handler

        ProtoWriter body;
        body.writeVarint(1, static_cast<std::uint64_t>(groupId));
        body.writeMessage(3, memberInfo);
        return std::move(body).finish();
    }

    auto encodeGroupSignIn0xeb7_1Body(const std::int64_t     selfUin,
                                      const std::int64_t     groupId,
                                      const std::string_view qqVersion) -> std::vector<std::uint8_t> {
        ProtoWriter inner;
        inner.writeString(1, std::to_string(selfUin));
        inner.writeString(2, std::to_string(groupId));
        inner.writeString(3, qqVersion);

        ProtoWriter body;
        body.writeMessage(2, inner);
        return std::move(body).finish();
    }

    auto encodeLongMsgClientInfo(const bool isWindows, const std::uint32_t opType) -> std::vector<std::uint8_t> {
        ProtoWriter settings;
        settings.writeVarint(1, opType);
        settings.writeVarint(2, 1u);
        settings.writeVarint(3, isWindows ? 3u : 7u);
        settings.writeVarint(4, 0u);
        return std::move(settings).finish();
    }

    namespace {

        [[nodiscard]] auto decodePrefixedTextPayload(const std::span<const std::uint8_t> data)
                -> std::optional<std::string> {
            if (data.empty()) {
                return std::nullopt;
            }
            std::string out;
            if (data[0] == 0x00u) {
                out.assign(reinterpret_cast<const char*>(data.data() + 1), data.size() - 1);
            } else if (data[0] == 0x01u && data.size() > 1) {
                const auto decomp = zlibDecompress(data.subspan(1));
                if (!decomp || decomp->empty()) {
                    return std::nullopt;
                }
                out.assign(reinterpret_cast<const char*>(decomp->data()), decomp->size());
            } else if (data[0] == static_cast<std::uint8_t>('{') || data[0] == static_cast<std::uint8_t>('<')) {
                out.assign(reinterpret_cast<const char*>(data.data()), data.size());
            } else {
                return std::nullopt;
            }
            while (!out.empty() && out.back() == '\0') {
                out.pop_back();
            }
            return out.empty() ? std::nullopt : std::optional<std::string>{std::move(out)};
        }

        [[nodiscard]] auto extractXmlAttrValue(const std::string_view xml, const std::string_view attrName)
                -> std::string {
            std::string needle{attrName};
            needle.push_back('=');
            std::size_t pos = 0;
            while ((pos = xml.find(needle, pos)) != std::string_view::npos) {
                if (pos == 0 || xml[pos - 1] == ' ' || xml[pos - 1] == '\t' || xml[pos - 1] == '\r' ||
                    xml[pos - 1] == '\n') {
                    const std::size_t valPos = pos + needle.size();
                    if (valPos < xml.size() && (xml[valPos] == '"' || xml[valPos] == '\'')) {
                        const char        quote  = xml[valPos];
                        const std::size_t endPos = xml.find(quote, valPos + 1);
                        if (endPos != std::string_view::npos) {
                            return std::string{xml.substr(valPos + 1, endPos - valPos - 1)};
                        }
                    }
                }
                pos += needle.size();
            }
            return {};
        }

        [[nodiscard]] auto replaceOrInsertXmlAttr(std::string            xml,
                                                  const std::string_view attrName,
                                                  const std::string_view newValue) -> std::string {
            std::string needle{attrName};
            needle.push_back('=');
            std::size_t pos = 0;
            while ((pos = xml.find(needle, pos)) != std::string::npos) {
                if (pos == 0 || xml[pos - 1] == ' ' || xml[pos - 1] == '\t' || xml[pos - 1] == '\r' ||
                    xml[pos - 1] == '\n') {
                    const std::size_t valPos = pos + needle.size();
                    if (valPos < xml.size() && (xml[valPos] == '"' || xml[valPos] == '\'')) {
                        const char        quote  = xml[valPos];
                        const std::size_t endPos = xml.find(quote, valPos + 1);
                        if (endPos != std::string::npos) {
                            xml.replace(valPos + 1, endPos - valPos - 1, newValue);
                            return xml;
                        }
                    }
                }
                pos += needle.size();
            }
            if (const auto msgPos = xml.find("<msg"); msgPos != std::string::npos) {
                const auto gtPos = xml.find('>', msgPos);
                if (gtPos != std::string::npos) {
                    std::string insertion = " ";
                    insertion.append(attrName);
                    insertion.append("=\"");
                    insertion.append(newValue);
                    insertion.push_back('"');
                    xml.insert(gtPos, insertion);
                }
            }
            return xml;
        }

        [[nodiscard]] auto tryExtractMultimsgLightApp(const std::span<const std::uint8_t> lightAppBytes)
                -> std::optional<EmbeddedMultiForwardExtract> {
            const auto laData  = ProtoReader::findBytes(lightAppBytes, 1);
            auto       jsonOpt = laData ? decodePrefixedTextPayload(*laData) : std::nullopt;
            if (!jsonOpt) {
                return std::nullopt;
            }
            const auto parsed = nlohmann::json::parse(*jsonOpt, nullptr, false);
            if (!parsed.is_object() || parsed.value("app", "") != "com.tencent.multimsg") {
                return std::nullopt;
            }
            std::string resId;
            if (parsed.contains("meta") && parsed["meta"].is_object() && parsed["meta"].contains("detail") &&
                parsed["meta"]["detail"].is_object()) {
                resId = parsed["meta"]["detail"].value("resid", std::string{});
            }
            if (resId.empty()) {
                resId = ProtoReader::findString(lightAppBytes, 2).value_or(std::string{});
            }
            if (resId.empty()) {
                return std::nullopt;
            }
            return EmbeddedMultiForwardExtract{
                    .resId      = std::move(resId),
                    .arkJson    = std::move(*jsonOpt),
                    .xmlContent = {},
                    .isXml      = false,
            };
        }

    } // namespace

    auto extractEmbeddedMultiForwardFromMsgBody(const std::span<const std::uint8_t> rawBody)
            -> std::optional<EmbeddedMultiForwardExtract> {
        const auto rtOpt = ProtoReader::findBytes(rawBody, 1);
        if (!rtOpt) {
            return std::nullopt;
        }
        for (const auto el: ProtoReader::findAllBytes(*rtOpt, 2)) {
            if (const auto la = ProtoReader::findBytes(el, 51)) {
                if (auto extracted = tryExtractMultimsgLightApp(*la)) {
                    return extracted;
                }
            }
            if (const auto ce = ProtoReader::findBytes(el, 53)) {
                if (ProtoReader::findVarint(*ce, 1).value_or(0) == 20u) {
                    if (const auto pbElem = ProtoReader::findBytes(*ce, 2)) {
                        if (auto extracted = tryExtractMultimsgLightApp(*pbElem)) {
                            return extracted;
                        }
                    }
                }
            }
            if (const auto rm = ProtoReader::findBytes(el, 12)) {
                if (ProtoReader::findVarint(*rm, 2).value_or(0) == 35u) {
                    const auto tmplBytes = ProtoReader::findBytes(*rm, 1);
                    auto       xmlOpt    = tmplBytes ? decodePrefixedTextPayload(*tmplBytes) : std::nullopt;
                    if (!xmlOpt || xmlOpt->empty()) {
                        continue;
                    }
                    std::string resId = extractXmlAttrValue(*xmlOpt, "m_resid");
                    if (resId.empty()) {
                        resId = ProtoReader::findString(*rm, 3).value_or(std::string{});
                    }
                    if (!resId.empty()) {
                        return EmbeddedMultiForwardExtract{
                                .resId      = std::move(resId),
                                .arkJson    = {},
                                .xmlContent = std::move(*xmlOpt),
                                .isXml      = true,
                        };
                    }
                }
            }
        }
        return std::nullopt;
    }

    auto rewriteEmbeddedMultiForwardMsgBody(const EmbeddedMultiForwardExtract& extracted,
                                            const std::string_view remapUniseq) -> std::vector<std::uint8_t> {
        if (remapUniseq.empty()) {
            return {};
        }
        if (extracted.isXml) {
            if (extracted.xmlContent.empty()) {
                return {};
            }
            const auto updatedXml = replaceOrInsertXmlAttr(extracted.xmlContent, "m_fileName", remapUniseq);
            std::vector<std::uint8_t> xmlBytes;
            xmlBytes.reserve(updatedXml.size() + 1);
            xmlBytes.push_back(0x00u);
            xmlBytes.insert(xmlBytes.end(), updatedXml.begin(), updatedXml.end());

            ProtoWriter richMsg;
            richMsg.writeBytes(1, xmlBytes);
            richMsg.writeVarint(2, 35u);
            if (!extracted.resId.empty()) {
                richMsg.writeString(3, extracted.resId);
            }
            ProtoWriter elem;
            elem.writeMessage(12, richMsg);
            ProtoWriter richText;
            richText.writeMessage(2, elem);
            ProtoWriter msgBody;
            msgBody.writeMessage(1, richText);
            return std::move(msgBody).finish();
        }

        auto parsed = nlohmann::json::parse(extracted.arkJson, nullptr, false);
        if (!parsed.is_object()) {
            return {};
        }
        if (!parsed.contains("meta") || !parsed["meta"].is_object()) {
            parsed["meta"] = nlohmann::json::object();
        }
        if (!parsed["meta"].contains("detail") || !parsed["meta"]["detail"].is_object()) {
            parsed["meta"]["detail"] = nlohmann::json::object();
        }
        parsed["meta"]["detail"]["uniseq"] = std::string{remapUniseq};
        if (!extracted.resId.empty() && parsed["meta"]["detail"].value("resid", std::string{}).empty()) {
            parsed["meta"]["detail"]["resid"] = extracted.resId;
        }

        nlohmann::json extraObj = nlohmann::json::object();
        if (parsed.contains("extra") && parsed["extra"].is_string()) {
            auto exParsed = nlohmann::json::parse(parsed["extra"].get<std::string>(), nullptr, false);
            if (exParsed.is_object()) {
                extraObj = std::move(exParsed);
            }
        }
        extraObj["filename"] = std::string{remapUniseq};
        parsed["extra"]      = extraObj.dump();

        const auto                newJson = parsed.dump();
        std::vector<std::uint8_t> lightBytes;
        lightBytes.reserve(newJson.size() + 1);
        lightBytes.push_back(0x00u);
        lightBytes.insert(lightBytes.end(), newJson.begin(), newJson.end());

        ProtoWriter lightApp;
        lightApp.writeBytes(1, lightBytes);
        ProtoWriter elem;
        elem.writeMessage(51, lightApp);
        ProtoWriter richText;
        richText.writeMessage(2, elem);
        ProtoWriter msgBody;
        msgBody.writeMessage(1, richText);
        return std::move(msgBody).finish();
    }

    auto remapFetchedMultiMsgTransmit(const std::span<const std::uint8_t>     rawTransmit,
                                      const std::string_view                  remapUniseq,
                                      std::vector<std::vector<std::uint8_t>>& descendantItems) -> bool {
        if (rawTransmit.empty() || remapUniseq.empty()) {
            return false;
        }
        std::unordered_set<std::string> seenFileNames;
        seenFileNames.reserve(descendantItems.size() + 8);
        for (const auto& existing: descendantItems) {
            if (auto name = ProtoReader::findString(existing, 1); name && !name->empty()) {
                seenFileNames.insert(std::move(*name));
            }
        }

        bool bundledRoot = false;
        for (const auto itemBytes: ProtoReader::findAllBytes(rawTransmit, 2)) {
            const auto fname = ProtoReader::findString(itemBytes, 1).value_or(std::string{});
            const auto buf   = ProtoReader::findBytes(itemBytes, 2);
            if (!buf) {
                continue;
            }
            if (fname.empty() || fname == "MultiMsg") {
                if (!bundledRoot) {
                    ProtoWriter remappedItem;
                    remappedItem.writeString(1, remapUniseq);
                    remappedItem.writeBytes(2, *buf);
                    descendantItems.push_back(std::move(remappedItem).finish());
                    seenFileNames.emplace(remapUniseq);
                    bundledRoot = true;
                }
            } else if (fname != remapUniseq && !seenFileNames.contains(fname)) {
                descendantItems.emplace_back(itemBytes.begin(), itemBytes.end());
                seenFileNames.insert(fname);
            }
        }
        return bundledRoot;
    }

} // namespace PacketFallback

} // namespace CloverNT::Core::NtEngine
