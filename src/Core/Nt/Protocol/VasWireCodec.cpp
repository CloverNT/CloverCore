#include <CloverNT/Core/Nt/Protocol/KernelPacketFallback.hpp>
#include <CloverNT/Core/Nt/Protocol/MediaInspector.hpp>
#include <CloverNT/Core/Nt/Protocol/ProtoWire.hpp>

#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <cstring>
#include <deque>
#include <format>
#include <map>
#include <string>
#include <unordered_map>
#include <unordered_set>


namespace CloverNT::Core::NtEngine::PacketFallback {

namespace {

    constexpr std::array<std::uint32_t, 21> kVasProfile0xfe1Keys = {
            41756u, 41757u, 42240u, 42241u, 42344u, 42354u, 41812u, 27025u, 27235u, 27238u, 40530u,
            27254u, 27201u, 27375u, 42249u, 47192u, 107u,   27225u, 42122u, 27224u, 42121u,
    };

    [[nodiscard]] constexpr auto rol16(const std::uint16_t v, const unsigned int shift) noexcept -> std::uint16_t {
        const unsigned int s = shift & 15u;
        return static_cast<std::uint16_t>((v << s) | (v >> ((16u - s) & 15u)));
    }

    struct JceReader {
        std::span<const std::uint8_t> data;
        std::size_t                   pos{};

        [[nodiscard]] bool eof() const noexcept {
            return pos >= data.size();
        }

        [[nodiscard]] auto remaining() const noexcept -> std::size_t {
            return pos < data.size() ? (data.size() - pos) : 0;
        }

        [[nodiscard]] bool readHeader(std::uint8_t& tag, std::uint8_t& type) noexcept {
            if (eof()) {
                return false;
            }
            const std::uint8_t b = data[pos++];
            type                 = static_cast<std::uint8_t>(b & 0x0Fu);
            tag                  = static_cast<std::uint8_t>(b >> 4);
            if (tag == 15u) {
                if (eof()) {
                    return false;
                }
                tag = data[pos++];
            }
            return true;
        }

        [[nodiscard]] bool readIntByType(const std::uint8_t type, std::int64_t& out) noexcept {
            switch (type) {
            case 12:
                out = 0;
                return true;
            case 0: {
                if (remaining() < 1) {
                    return false;
                }
                out = static_cast<std::int8_t>(data[pos++]);
                return true;
            }
            case 1: {
                if (remaining() < 2) {
                    return false;
                }
                const auto v = static_cast<std::uint16_t>((static_cast<std::uint16_t>(data[pos]) << 8) |
                                                          static_cast<std::uint16_t>(data[pos + 1]));
                pos += 2;
                out = static_cast<std::int16_t>(v);
                return true;
            }
            case 2: {
                if (remaining() < 4) {
                    return false;
                }
                const std::uint32_t v = (static_cast<std::uint32_t>(data[pos]) << 24) |
                                        (static_cast<std::uint32_t>(data[pos + 1]) << 16) |
                                        (static_cast<std::uint32_t>(data[pos + 2]) << 8) |
                                        static_cast<std::uint32_t>(data[pos + 3]);
                pos += 4;
                out = static_cast<std::int32_t>(v);
                return true;
            }
            case 3: {
                if (remaining() < 8) {
                    return false;
                }
                std::uint64_t v = 0;
                for (int i = 0; i < 8; ++i) {
                    v = (v << 8) | static_cast<std::uint64_t>(data[pos + static_cast<std::size_t>(i)]);
                }
                pos += 8;
                out = static_cast<std::int64_t>(v);
                return true;
            }
            default:
                return false;
            }
        }

        [[nodiscard]] bool readNextInt(std::int64_t& out) noexcept {
            std::uint8_t tag  = 0;
            std::uint8_t type = 0;
            return readHeader(tag, type) && readIntByType(type, out);
        }

        [[nodiscard]] bool readStringByType(const std::uint8_t type, std::string& out) {
            std::size_t len;
            if (type == 6u) {
                if (remaining() < 1) {
                    return false;
                }
                len = data[pos++];
            } else if (type == 7u) {
                if (remaining() < 4) {
                    return false;
                }
                const std::uint32_t rawLen = (static_cast<std::uint32_t>(data[pos]) << 24) |
                                             (static_cast<std::uint32_t>(data[pos + 1]) << 16) |
                                             (static_cast<std::uint32_t>(data[pos + 2]) << 8) |
                                             static_cast<std::uint32_t>(data[pos + 3]);
                pos += 4;
                len = static_cast<std::size_t>(rawLen);
            } else {
                return false;
            }
            if (len > remaining()) {
                return false;
            }
            out.assign(reinterpret_cast<const char*>(data.data() + pos), len);
            pos += len;
            return true;
        }

        [[nodiscard]] bool skipValue(const std::uint8_t type, const int depth = 0) noexcept {
            if (depth > 16) {
                return false;
            }
            switch (type) {
            case 0:
                if (remaining() < 1)
                    return false;
                pos += 1;
                return true;
            case 1:
                if (remaining() < 2)
                    return false;
                pos += 2;
                return true;
            case 2:
            case 4:
                if (remaining() < 4)
                    return false;
                pos += 4;
                return true;
            case 3:
            case 5:
                if (remaining() < 8)
                    return false;
                pos += 8;
                return true;
            case 6: {
                if (remaining() < 1)
                    return false;
                const std::size_t len = data[pos++];
                if (len > remaining())
                    return false;
                pos += len;
                return true;
            }
            case 7: {
                if (remaining() < 4)
                    return false;
                const std::uint32_t len = (static_cast<std::uint32_t>(data[pos]) << 24) |
                                          (static_cast<std::uint32_t>(data[pos + 1]) << 16) |
                                          (static_cast<std::uint32_t>(data[pos + 2]) << 8) |
                                          static_cast<std::uint32_t>(data[pos + 3]);
                pos += 4;
                if (len > remaining())
                    return false;
                pos += static_cast<std::size_t>(len);
                return true;
            }
            case 8: { // Map
                std::int64_t cnt = 0;
                if (!readNextInt(cnt) || cnt < 0 || static_cast<std::size_t>(cnt) > remaining()) {
                    return false;
                }
                for (std::int64_t i = 0; i < cnt; ++i) {
                    std::uint8_t ky = 0, vt = 0, vy = 0;
                    if (std::uint8_t kt = 0; !readHeader(kt, ky) || !skipValue(ky, depth + 1) || !readHeader(vt, vy) ||
                                             !skipValue(vy, depth + 1)) {
                        return false;
                    }
                }
                return true;
            }
            case 9: { // List
                std::int64_t cnt = 0;
                if (!readNextInt(cnt) || cnt < 0 || static_cast<std::size_t>(cnt) > remaining()) {
                    return false;
                }
                for (std::int64_t i = 0; i < cnt; ++i) {
                    std::uint8_t et = 0;
                    if (std::uint8_t ey = 0; !readHeader(et, ey) || !skipValue(ey, depth + 1)) {
                        return false;
                    }
                }
                return true;
            }
            case 10: { // StructBegin
                while (!eof()) {
                    std::uint8_t fy = 0;
                    if (std::uint8_t ft = 0; !readHeader(ft, fy)) {
                        return false;
                    }
                    if (fy == 11u) {
                        return true;
                    }
                    if (!skipValue(fy, depth + 1)) {
                        return false;
                    }
                }
                return false;
            }
            case 11:
            case 12:
                return true;
            case 13: { // SimpleList
                if (remaining() < 1) {
                    return false;
                }
                ++pos; // element header byte (0 = byte)
                std::int64_t len = 0;
                if (!readNextInt(len) || len < 0 || static_cast<std::size_t>(len) > remaining()) {
                    return false;
                }
                pos += static_cast<std::size_t>(len);
                return true;
            }
            default:
                return false;
            }
        }
    };

    void decodeVasNumberKey(const std::uint32_t key, const std::uint64_t val, Nt::UserVasInfo& out) noexcept {
        switch (key) {
        case 27025u:
            out.pendantId = static_cast<std::int64_t>(static_cast<std::uint32_t>(val));
            break;
        case 27201u:
            out.vipFont     = static_cast<std::int32_t>(rol16(static_cast<std::uint16_t>(val & 0xFFFFu), 8u));
            out.vipFontType = static_cast<std::int32_t>((val >> 16) & 0x0Fu);
            break;
        case 27224u:
            out.gameInfo.gameLastLoginTime = static_cast<std::int64_t>(val);
            break;
        case 27225u:
            out.gameInfo.gameNameplateId = static_cast<std::int64_t>(val);
            break;
        case 27235u:
            out.pendantDiyId = static_cast<std::int32_t>(static_cast<std::uint32_t>(val));
            break;
        case 27238u:
            out.faceId = static_cast<std::int32_t>(static_cast<std::uint32_t>(val));
            break;
        case 27254u:
            out.fontEffect = static_cast<std::int32_t>(static_cast<std::uint32_t>(val));
            break;
        case 40530u:
            out.magicFont = static_cast<std::int32_t>(static_cast<std::uint32_t>(val));
            break;
        case 41756u:
            out.vipFlag     = (val & 0x001u) != 0;
            out.yearVipFlag = (val & 0x002u) != 0;
            out.svipFlag    = (val & 0x100u) != 0;
            break;
        case 41757u: {
            std::int32_t lv = 1;
            for (unsigned int bit = 0; bit < 12u; ++bit) {
                if (((val >> bit) & 1u) != 0) {
                    lv = static_cast<std::int32_t>(bit + 2u);
                }
            }
            out.vipLevel = lv;
            break;
        }
        case 41812u:
            out.newLoverDiamondFlag = static_cast<std::int32_t>(static_cast<std::uint32_t>(val));
            break;
        case 42121u:
            out.gameInfo.gameIconShowFlag = val != 0;
            break;
        case 42122u:
            out.gameInfo.gameRank = static_cast<std::int32_t>(static_cast<std::uint32_t>(val));
            break;
        case 42240u:
            out.bigClubLevel = static_cast<std::int32_t>(static_cast<std::uint32_t>(val));
            break;
        case 42241u:
            out.bigClub = val == 1u;
            break;
        case 42249u:
            out.superVipTemplateId = static_cast<std::int32_t>(static_cast<std::uint32_t>(val));
            break;
        case 42344u:
            out.nameplateVipType = static_cast<std::int32_t>(static_cast<std::uint32_t>(val));
            break;
        case 42354u:
            out.grayNameplateFlag = static_cast<std::int32_t>(static_cast<std::uint32_t>(val));
            break;
        case 47192u:
            out.vipNameColorId = static_cast<std::int64_t>(val);
            break;
        default:
            break;
        }
    }

    void decodeJceVipInfo27375(const std::span<const std::uint8_t> raw, Nt::UserVasInfo& out) {
        JceReader r{.data = raw};
        if (!r.eof() && (raw[0] & 0x0Fu) == 10u) {
            std::uint8_t t = 0, y = 0;
            (void) r.readHeader(t, y);
        }
        while (!r.eof()) {
            std::uint8_t tag  = 0;
            std::uint8_t type = 0;
            if (!r.readHeader(tag, type)) {
                break;
            }
            if (type == 11u) {
                break;
            }
            if (tag == 5u && type == 9u) {
                std::int64_t cnt = 0;
                if (!r.readNextInt(cnt) || cnt < 0 || static_cast<std::size_t>(cnt) > r.remaining()) {
                    break;
                }
                std::vector<std::int32_t> ids;
                ids.reserve(static_cast<std::size_t>(cnt));
                bool ok = true;
                for (std::int64_t i = 0; i < cnt; ++i) {
                    std::int64_t elem = 0;
                    if (!r.readNextInt(elem)) {
                        ok = false;
                        break;
                    }
                    ids.push_back(static_cast<std::int32_t>(elem));
                }
                if (!ok) {
                    break;
                }
                if (!ids.empty() && ids.front() != -34643985) {
                    out.diyNameplateIds = std::move(ids);
                }
                continue;
            }
            if ((tag >= 1u && tag <= 4u) || tag == 6u) {
                std::int64_t v = 0;
                if (!r.readIntByType(type, v)) {
                    if (!r.skipValue(type)) {
                        break;
                    }
                    continue;
                }
                switch (tag) {
                case 1u:
                    out.extendNameplateId = static_cast<std::int32_t>(v);
                    break;
                case 2u:
                    out.diyFontId = static_cast<std::int32_t>(v);
                    break;
                case 3u:
                    out.gameInfo.gameCardId = v;
                    break;
                case 4u:
                    out.vipStartFlag = static_cast<std::int32_t>(v);
                    break;
                case 6u:
                    out.vipDataFlag = static_cast<std::int32_t>(v);
                    break;
                default:
                    break;
                }
            } else if (!r.skipValue(type)) {
                break;
            }
        }
    }

    [[nodiscard]] bool decodeJcePrivilegeIconItem(JceReader& r, Nt::VasPrivilegeIconItem& item) {
        while (!r.eof()) {
            std::uint8_t tag  = 0;
            std::uint8_t type = 0;
            if (!r.readHeader(tag, type)) {
                return false;
            }
            if (type == 11u) {
                return true;
            }
            if (tag == 1u || tag == 4u || tag == 5u || tag == 9u) {
                std::int64_t v = 0;
                if (!r.readIntByType(type, v)) {
                    return false;
                }
                if (tag == 1u) {
                    item.type = static_cast<std::int32_t>(v);
                } else if (tag == 4u) {
                    item.level = static_cast<std::int32_t>(v);
                } else if (tag == 5u) {
                    item.flag = static_cast<std::int32_t>(v);
                } else {
                    item.isOfficial = v != 0;
                }
            } else if (tag == 6u || tag == 7u || tag == 8u) {
                std::string s;
                if (!r.readStringByType(type, s)) {
                    return false;
                }
                if (tag == 6u) {
                    item.iconUrl = std::move(s);
                } else if (tag == 7u) {
                    item.deluxeIconUrl = std::move(s);
                } else {
                    item.jumpUrl = std::move(s);
                }
            } else if (!r.skipValue(type)) {
                return false;
            }
        }
        return false;
    }

    [[nodiscard]] bool decodeJcePrivilegeIconList(JceReader& r, std::vector<Nt::VasPrivilegeIconItem>& listOut) {
        std::int64_t cnt = 0;
        if (!r.readNextInt(cnt) || cnt < 0 || static_cast<std::size_t>(cnt) > r.remaining()) {
            return false;
        }
        listOut.reserve(static_cast<std::size_t>(cnt));
        for (std::int64_t i = 0; i < cnt; ++i) {
            std::uint8_t ey = 0;
            if (std::uint8_t et = 0; !r.readHeader(et, ey) || ey != 10u) {
                return false;
            }
            Nt::VasPrivilegeIconItem item{};
            if (!decodeJcePrivilegeIconItem(r, item)) {
                return false;
            }
            listOut.push_back(std::move(item));
        }
        return true;
    }

    void decodeJcePrivilegeIconInner(JceReader& r, const bool stopAtStructEnd, Nt::VasPrivilegeIconInfo& out) {
        while (!r.eof()) {
            std::uint8_t tag  = 0;
            std::uint8_t type = 0;
            if (!r.readHeader(tag, type)) {
                break;
            }
            if (type == 11u) {
                if (stopAtStructEnd) {
                    break;
                }
                continue;
            }
            if (tag == 2u && (type == 6u || type == 7u)) {
                (void) r.readStringByType(type, out.jumpUrl);
            } else if (tag == 3u && type == 9u) {
                if (!decodeJcePrivilegeIconList(r, out.openIconList)) {
                    break;
                }
            } else if (tag == 4u && type == 9u) {
                if (!decodeJcePrivilegeIconList(r, out.closeIconList)) {
                    break;
                }
            } else if (!r.skipValue(type)) {
                break;
            }
        }
    }

    void decodeJcePrivilegeIcon107(const std::span<const std::uint8_t> raw, Nt::UserVasInfo& out) {
        JceReader r{.data = raw};
        while (!r.eof()) {
            std::uint8_t tag  = 0;
            std::uint8_t type = 0;
            if (!r.readHeader(tag, type)) {
                break;
            }
            if (type == 11u) {
                break;
            }
            if (tag == 3u && type == 10u) {
                decodeJcePrivilegeIconInner(r, true, out.privilegeIcon);
                return;
            }
            if (!r.skipValue(type)) {
                break;
            }
        }
    }

    void writeVas0xfe1ReqParams(ProtoWriter& req) {
        ProtoWriter keysMsg;
        for (const auto k: kVasProfile0xfe1Keys) {
            keysMsg.writeVarint(1, k);
        }
        req.writeMessage(3, keysMsg);
    }

    [[nodiscard]] auto decodeGroupQuotaItem(const std::span<const std::uint8_t> raw) -> Nt::GroupUpgradeQuotaItem {
        return Nt::GroupUpgradeQuotaItem{
                .name        = ProtoReader::findString(raw, 1).value_or(""),
                .desc        = ProtoReader::findString(raw, 2).value_or(""),
                .btnDesc     = ProtoReader::findString(raw, 3).value_or(""),
                .link        = ProtoReader::findString(raw, 4).value_or(""),
                .memberCount = static_cast<std::int32_t>(ProtoReader::findVarint(raw, 5).value_or(0)),
                .toastMsg    = ProtoReader::findString(raw, 6).value_or(""),
                .btnEnable   = ProtoReader::findVarint(raw, 7).value_or(0) != 0,
                .vipIcon     = ProtoReader::findString(raw, 8).value_or(""),
        };
    }

} // namespace

auto encodeVasProfile0xfe1ByUinReq(const std::span<const std::int64_t> uins) -> std::vector<std::uint8_t> {
    ProtoWriter req;
    for (const auto uin: uins) {
        if (uin > 0) {
            req.writeVarint(1, static_cast<std::uint64_t>(uin));
        }
    }
    writeVas0xfe1ReqParams(req);
    return std::move(req).finish();
}

auto encodeVasProfile0xfe1ByUidReq(const std::span<const std::string> uids) -> std::vector<std::uint8_t> {
    ProtoWriter req;
    for (const auto& uid: uids) {
        if (!uid.empty()) {
            req.writeString(1, uid);
        }
    }
    writeVas0xfe1ReqParams(req);
    return std::move(req).finish();
}

auto decodeVasProfile0xfe1Rsp(const std::span<const std::uint8_t> rawBody) -> std::vector<Nt::UserVasInfo> {
    std::vector<Nt::UserVasInfo> out;
    for (const auto profBytes: ProtoReader::findAllBytes(rawBody, 1)) {
        Nt::UserVasInfo info{};
        info.uid = ProtoReader::findString(profBytes, 1).value_or("");
        info.uin = static_cast<std::int64_t>(ProtoReader::findVarint(profBytes, 3).value_or(0));
        if (const auto bizMap = ProtoReader::findBytes(profBytes, 2)) {
            for (const auto numEntry: ProtoReader::findAllBytes(*bizMap, 1)) {
                const auto k = ProtoReader::findVarint(numEntry, 1);
                const auto v = ProtoReader::findVarint(numEntry, 2);
                if (k) {
                    decodeVasNumberKey(static_cast<std::uint32_t>(*k), v.value_or(0), info);
                }
            }
            for (const auto strEntry: ProtoReader::findAllBytes(*bizMap, 2)) {
                const auto k = ProtoReader::findVarint(strEntry, 1);
                const auto v = ProtoReader::findBytes(strEntry, 2);
                if (!k || !v || v->empty()) {
                    continue;
                }
                if (*k == 27375u) {
                    decodeJceVipInfo27375(*v, info);
                } else if (*k == 107u) {
                    decodeJcePrivilegeIcon107(*v, info);
                }
            }
        }
        out.push_back(std::move(info));
    }
    return out;
}

auto encodeVipDataSsoGetUserDataReq(const std::span<const std::int64_t> uins, const std::string_view source)
        -> std::vector<std::uint8_t> {
    ProtoWriter req;
    for (const auto uin: uins) {
        if (uin > 0) {
            req.writeVarint(1, static_cast<std::uint64_t>(uin));
        }
    }
    if (!source.empty()) {
        req.writeString(2, source);
    }
    return std::move(req).finish();
}

auto decodeVipDataSsoGetUserDataRsp(const std::span<const std::uint8_t> rawBody) -> std::vector<Nt::VasVipUserData> {
    std::vector<Nt::VasVipUserData> out;
    for (const auto resBytes: ProtoReader::findAllBytes(rawBody, 1)) {
        Nt::VasVipUserData item{};
        item.uin = static_cast<std::int64_t>(ProtoReader::findVarint(resBytes, 1).value_or(0));
        if (const auto ud = ProtoReader::findBytes(resBytes, 2)) {
            item.vipBitflag = static_cast<std::int64_t>(ProtoReader::findVarint(*ud, 9).value_or(0));
            item.faceMaskId = static_cast<std::int32_t>(ProtoReader::findVarint(*ud, 10).value_or(0));

            if (const auto sp = ProtoReader::findBytes(*ud, 1)) {
                item.splendid.isSplendidFace = ProtoReader::findVarint(*sp, 1).value_or(0) != 0;
                item.splendid.nvalue         = static_cast<std::int64_t>(ProtoReader::findVarint(*sp, 2).value_or(0));
                item.splendid.cardItemId     = static_cast<std::int64_t>(ProtoReader::findVarint(*sp, 3).value_or(0));
                item.splendid.avatarType     = static_cast<std::int32_t>(ProtoReader::findVarint(*sp, 4).value_or(0));
                item.splendid.faceItemId     = static_cast<std::int64_t>(ProtoReader::findVarint(*sp, 5).value_or(0));
            }

            if (const auto np = ProtoReader::findBytes(*ud, 2)) {
                item.nameplate.itemId    = static_cast<std::int32_t>(ProtoReader::findVarint(*np, 1).value_or(0));
                item.nameplate.vipTypeId = static_cast<std::int32_t>(ProtoReader::findVarint(*np, 2).value_or(0));
                item.splendid.isGray     = ProtoReader::findVarint(*np, 3).value_or(0) != 0;
                item.nameplate.pendantId = static_cast<std::int32_t>(ProtoReader::findVarint(*np, 5).value_or(0));
                item.nameplate.type      = static_cast<std::int32_t>(ProtoReader::findVarint(*np, 6).value_or(0));
                item.nameplate.fgId      = static_cast<std::int32_t>(ProtoReader::findVarint(*np, 8).value_or(0));

                ProtoReader    npReader(*np);
                ProtoFieldView f;
                while (npReader.next(f)) {
                    if (f.fieldNumber != 7u) {
                        continue;
                    }
                    if (f.wireType == WireType::Varint) {
                        item.nameplate.content.push_back(static_cast<std::int32_t>(f.varintValue));
                    } else if (f.wireType == WireType::LengthDelimited) {
                        // Packed repeated int32
                        std::size_t pos = 0;
                        while (pos < f.bytesValue.size()) {
                            std::uint64_t v     = 0;
                            unsigned int  shift = 0;
                            bool          done  = false;
                            while (pos < f.bytesValue.size() && shift < 64u) {
                                const std::uint8_t b = f.bytesValue[pos++];
                                v |= static_cast<std::uint64_t>(b & 0x7Fu) << shift;
                                if ((b & 0x80u) == 0) {
                                    done = true;
                                    break;
                                }
                                shift += 7u;
                            }
                            if (!done) {
                                break;
                            }
                            item.nameplate.content.push_back(static_cast<std::int32_t>(v));
                        }
                    }
                }
            }

            const auto parseNumberEntries = [&](const std::uint32_t fieldNo) {
                for (const auto nb: ProtoReader::findAllBytes(*ud, fieldNo)) {
                    Nt::VasVipNumberItem ni{};
                    ni.numberItemId = static_cast<std::int64_t>(ProtoReader::findVarint(nb, 1).value_or(0));
                    ni.numberIdx    = static_cast<std::int32_t>(ProtoReader::findVarint(nb, 2).value_or(0));
                    if (const auto inner = ProtoReader::findBytes(nb, 3)) {
                        ni.appId  = static_cast<std::int32_t>(ProtoReader::findVarint(*inner, 1).value_or(0));
                        ni.itemId = static_cast<std::int64_t>(ProtoReader::findVarint(*inner, 2).value_or(0));
                    }
                    item.numberItems.push_back(ni);
                }
            };
            parseNumberEntries(4u);
            parseNumberEntries(12u);

            if (const auto ai = ProtoReader::findBytes(*ud, 5)) {
                item.appIconId = static_cast<std::int32_t>(ProtoReader::findVarint(*ai, 1).value_or(0));
            }
            if (const auto cn = ProtoReader::findBytes(*ud, 6)) {
                item.colourNick.itemId  = static_cast<std::int32_t>(ProtoReader::findVarint(*cn, 1).value_or(0));
                item.colourNick.isClose = ProtoReader::findVarint(*cn, 2).value_or(0) != 0;
            }
            if (const auto lcf = ProtoReader::findBytes(*ud, 7)) {
                item.loveChatFrameId = static_cast<std::int32_t>(ProtoReader::findVarint(*lcf, 1).value_or(0));
            }
            if (const auto ad = ProtoReader::findBytes(*ud, 8)) {
                item.addon.itemId  = static_cast<std::int32_t>(ProtoReader::findVarint(*ad, 1).value_or(0));
                item.addon.isClose = ProtoReader::findVarint(*ad, 2).value_or(0) != 0;
            }
            if (const auto bb = ProtoReader::findBytes(*ud, 11)) {
                item.bigBadgeId = static_cast<std::int32_t>(ProtoReader::findVarint(*bb, 1).value_or(0));
            }
        }
        out.push_back(std::move(item));
    }
    return out;
}

auto normalizeScUpdateMaterialUrl(const std::string_view rawUrl) -> std::string {
    std::string_view trimmed = rawUrl;
    while (!trimmed.empty() && std::isspace(static_cast<unsigned char>(trimmed.front()))) {
        trimmed.remove_prefix(1);
    }
    while (!trimmed.empty() && std::isspace(static_cast<unsigned char>(trimmed.back()))) {
        trimmed.remove_suffix(1);
    }
    if (trimmed.empty()) {
        return {};
    }

    std::string out{trimmed};
    if (out.starts_with("http://gxh.vip.qq.com/") || out.starts_with("http://gxh.material.qq.com/")) {
        out.replace(0, 7, "https://");
    }
    if (!out.starts_with("https://") && !out.starts_with("http://")) {
        return {};
    }

    const auto schemeEnd = out.find("://");
    const auto pathStart = out.find('/', schemeEnd + 3);
    if (pathStart == std::string::npos) {
        return {};
    }
    std::string_view pathPart{out.data() + pathStart, out.size() - pathStart};
    if (const auto q = pathPart.find_first_of("?#"); q != std::string_view::npos) {
        pathPart = pathPart.substr(0, q);
    }
    while (!pathPart.empty() && pathPart.front() == '/') {
        pathPart.remove_prefix(1);
    }
    if (pathPart.empty()) {
        return {};
    }
    return out;
}

namespace {

    constexpr std::uint32_t    kScUpdateAndroidPlat = 109u;
    constexpr std::string_view kScUpdateAndroidQVer = "9.3.85";
    constexpr std::string_view kScUpdateAndroidOs   = "34";
    constexpr std::string_view kScUpdateFrom        = "VasUpdate";
    std::atomic<std::uint64_t> gScUpdateCookieSeq{1};

    [[nodiscard]] auto stripOptionalMsfLenPrefix(const std::span<const std::uint8_t> raw) noexcept
            -> std::span<const std::uint8_t> {
        if (raw.size() > 4) {
            const std::uint32_t beLen = (static_cast<std::uint32_t>(raw[0]) << 24) |
                                        (static_cast<std::uint32_t>(raw[1]) << 16) |
                                        (static_cast<std::uint32_t>(raw[2]) << 8) | static_cast<std::uint32_t>(raw[3]);
            if (beLen == raw.size() || beLen + 4u == raw.size()) {
                return raw.subspan(4);
            }
        }
        return raw;
    }

    [[nodiscard]] constexpr auto readZipLe16(const std::uint8_t* p) noexcept -> std::uint16_t {
        return static_cast<std::uint16_t>(p[0] | (static_cast<unsigned>(p[1]) << 8));
    }

    [[nodiscard]] constexpr auto readZipLe32(const std::uint8_t* p) noexcept -> std::uint32_t {
        return static_cast<std::uint32_t>(p[0]) | (static_cast<std::uint32_t>(p[1]) << 8) |
               (static_cast<std::uint32_t>(p[2]) << 16) | (static_cast<std::uint32_t>(p[3]) << 24);
    }

    [[nodiscard]] auto toLowerAscii(const std::string_view sv) -> std::string {
        std::string out;
        out.reserve(sv.size());
        for (const unsigned char ch: sv) {
            out.push_back(static_cast<char>(std::tolower(ch)));
        }
        return out;
    }

    [[nodiscard]] auto unwrapOuterCompression(std::span<const std::uint8_t> raw, std::vector<std::uint8_t>& scratch)
            -> std::span<const std::uint8_t> {
        std::span<const std::uint8_t> cur = raw;
        for (int depth = 0; depth < 2; ++depth) {
            if (cur.size() >= 18 && cur[0] == 0x1Fu && cur[1] == 0x8Bu) {
                if (auto ungz = gzipDecompress(cur); ungz) {
                    scratch = std::move(*ungz);
                    cur     = scratch;
                    continue;
                }
                break;
            }
            if (cur.size() >= 6 && cur[0] == 0x78u &&
                (cur[1] == 0x01u || cur[1] == 0x5Eu || cur[1] == 0x9Cu || cur[1] == 0xDAu)) {
                if (auto unz = zlibDecompress(cur); unz) {
                    scratch = std::move(*unz);
                    cur     = scratch;
                    continue;
                }
                break;
            }
            break;
        }
        return cur;
    }

    [[nodiscard]] auto parsePkZipEntries(const std::span<const std::uint8_t> raw)
            -> std::map<std::string, std::vector<std::uint8_t>> {
        std::map<std::string, std::vector<std::uint8_t>> files;
        if (raw.size() < 22 || raw[0] != 0x50u || raw[1] != 0x4Bu) {
            return files;
        }

        std::size_t       eocdPos   = std::string::npos;
        const std::size_t minSearch = raw.size() > 65558 ? (raw.size() - 65558) : 0;
        for (std::size_t i = raw.size() - 22; i >= minSearch; --i) {
            if (readZipLe32(raw.data() + i) == 0x06054B50u) {
                eocdPos = i;
                break;
            }
            if (i == minSearch) {
                break;
            }
        }
        if (eocdPos == std::string::npos) {
            return files;
        }

        const auto        totalEntries = readZipLe16(raw.data() + eocdPos + 10);
        const std::size_t cdSize       = readZipLe32(raw.data() + eocdPos + 12);
        const std::size_t cdOffset     = readZipLe32(raw.data() + eocdPos + 16);
        if (cdOffset > raw.size() || cdSize > raw.size() - cdOffset) {
            return files;
        }

        std::size_t pos = cdOffset;
        for (std::uint16_t idx = 0; idx < totalEntries && pos + 46 <= raw.size(); ++idx) {
            if (readZipLe32(raw.data() + pos) != 0x02014B50u) {
                break;
            }
            const auto        method      = readZipLe16(raw.data() + pos + 10);
            const std::size_t compSize    = readZipLe32(raw.data() + pos + 20);
            const std::size_t nameLen     = readZipLe16(raw.data() + pos + 28);
            const std::size_t extraLen    = readZipLe16(raw.data() + pos + 30);
            const std::size_t commentLen  = readZipLe16(raw.data() + pos + 32);
            const std::size_t localOffset = readZipLe32(raw.data() + pos + 42);
            if (pos + 46 + nameLen + extraLen + commentLen > raw.size()) {
                break;
            }

            std::string entryName{reinterpret_cast<const char*>(raw.data() + pos + 46), nameLen};
            std::ranges::replace(entryName, '\\', '/');
            while (!entryName.empty() && entryName.front() == '/') {
                entryName.erase(entryName.begin());
            }
            pos += 46 + nameLen + extraLen + commentLen;

            if (entryName.empty() || entryName.back() == '/' || localOffset + 30 > raw.size()) {
                continue;
            }
            if (readZipLe32(raw.data() + localOffset) != 0x04034B50u) {
                continue;
            }
            const std::size_t localNameLen  = readZipLe16(raw.data() + localOffset + 26);
            const std::size_t localExtraLen = readZipLe16(raw.data() + localOffset + 28);
            const std::size_t dataStart     = localOffset + 30 + localNameLen + localExtraLen;
            if (dataStart > raw.size() || compSize > raw.size() - dataStart) {
                continue;
            }

            const auto compSpan = raw.subspan(dataStart, compSize);
            if (method == 0u) {
                files.emplace(std::move(entryName), std::vector<std::uint8_t>{compSpan.begin(), compSpan.end()});
            } else if (method == 8u) {
                if (auto inflated = deflateDecompress(compSpan); inflated) {
                    files.emplace(std::move(entryName), std::move(*inflated));
                }
            }
        }
        return files;
    }

    [[nodiscard]] auto parseTarEntries(const std::span<const std::uint8_t> raw)
            -> std::map<std::string, std::vector<std::uint8_t>> {
        std::map<std::string, std::vector<std::uint8_t>> files;
        if (raw.size() < 512 || (raw.size() % 512) != 0) {
            return files;
        }
        std::size_t pos = 0;
        while (pos + 512 <= raw.size()) {
            const auto header  = raw.subspan(pos, 512);
            bool       allZero = true;
            for (const auto b: header) {
                if (b != 0) {
                    allZero = false;
                    break;
                }
            }
            if (allZero) {
                break;
            }

            std::size_t nameEnd = 0;
            while (nameEnd < 100 && header[nameEnd] != 0) {
                ++nameEnd;
            }
            std::string entryName{reinterpret_cast<const char*>(header.data()), nameEnd};
            std::ranges::replace(entryName, '\\', '/');
            if (entryName.starts_with("./")) {
                entryName.erase(0, 2);
            }
            while (!entryName.empty() && entryName.front() == '/') {
                entryName.erase(entryName.begin());
            }

            std::size_t fileSize = 0;
            bool        sawDigit = false;
            for (std::size_t i = 124; i < 136; ++i) {
                const auto ch = header[i];
                if (ch == 0 || ch == ' ') {
                    if (sawDigit) {
                        break;
                    }
                    continue;
                }
                if (ch < '0' || ch > '7') {
                    return {};
                }
                sawDigit = true;
                fileSize = (fileSize << 3) + static_cast<std::size_t>(ch - '0');
            }
            if (!sawDigit) {
                return {};
            }

            const std::size_t dataStart = pos + 512;
            if (fileSize > raw.size() - dataStart) {
                break;
            }
            const auto typeFlag = header[156];
            if (!entryName.empty() && (typeFlag == 0 || typeFlag == '0')) {
                const auto slice = raw.subspan(dataStart, fileSize);
                files.emplace(std::move(entryName), std::vector<std::uint8_t>{slice.begin(), slice.end()});
            }

            const std::size_t padded = ((fileSize + 511u) / 512u) * 512u;
            pos                      = dataStart + padded;
        }
        return files;
    }

    [[nodiscard]] auto findArchiveEntry(const std::map<std::string, std::vector<std::uint8_t>>& entries,
                                        const std::initializer_list<std::string_view>           wantedLower)
            -> const std::vector<std::uint8_t>* {
        for (const auto wanted: wantedLower) {
            for (const auto& [path, bytes]: entries) {
                const auto lower = toLowerAscii(path);
                const auto slash = lower.find_last_of('/');
                const auto base  = slash != std::string::npos ? std::string_view{lower}.substr(slash + 1)
                                                              : std::string_view{lower};
                if (lower == wanted || base == wanted) {
                    return &bytes;
                }
            }
        }
        return nullptr;
    }

} // namespace

auto encodeScUpdateUrlQueryReq(const std::span<const Nt::VasMaterialQueryItem> items,
                               const std::int64_t                              selfUin,
                               const std::string_view                          qqVersion,
                               const std::uint32_t                             compressMode)
        -> std::vector<std::uint8_t> {
    (void) qqVersion;
    const auto cookie = gScUpdateCookieSeq.fetch_add(1, std::memory_order_relaxed);

    ProtoWriter comm;
    comm.writeVarint(1, kScUpdateAndroidPlat);
    comm.writeString(2, kScUpdateAndroidQVer);
    comm.writeString(3, kScUpdateAndroidOs);
    comm.writeVarint(4, 1u);
    comm.writeString(5, kScUpdateFrom);
    comm.writeVarint(6, cookie);
    if (selfUin > 0) {
        comm.writeVarint(8, static_cast<std::uint64_t>(selfUin));
    }
    comm.writeVarint(9, 1u);
    comm.writeString(10, kScUpdateAndroidQVer);
    comm.writeString(11, kScUpdateFrom);

    ProtoWriter req2;
    req2.writeVarint(1, 0u);
    req2.writeVarint(2, 1u);
    req2.writeVarint(3, compressMode);
    for (const auto& [bid, scid, curVersion]: items) {
        if (scid.empty()) {
            continue;
        }
        ProtoWriter resItem;
        if (bid > 0) {
            resItem.writeVarint(1, static_cast<std::uint32_t>(bid));
        }
        resItem.writeString(2, scid);
        resItem.writeString(3, curVersion);
        req2.writeMessage(4, resItem);
    }
    req2.writeVarint(5, 0u);

    ProtoWriter req;
    req.writeVarint(1, 2u);
    req.writeMessage(2, comm);
    req.writeMessage(4, req2);
    return std::move(req).finish();
}

auto decodeScUpdateUrlQueryRsp(const std::span<const std::uint8_t> rawBody) -> std::vector<Nt::VasMaterialUrlInfo> {
    std::vector<Nt::VasMaterialUrlInfo> out;
    const auto                          body = stripOptionalMsfLenPrefix(rawBody);
    if (const auto ret = ProtoReader::findVarint(body, 1); ret && static_cast<std::int64_t>(*ret) != 0) {
        return out;
    }
    const auto rsp2 = ProtoReader::findBytes(body, 6);
    if (!rsp2) {
        return out;
    }
    for (const auto ub: ProtoReader::findAllBytes(*rsp2, 2)) {
        const auto rawCode = ProtoReader::findVarint(ub, 11).value_or(0);
        const auto rawUrl  = ProtoReader::findString(ub, 8).value_or("");
        out.push_back(Nt::VasMaterialUrlInfo{
                .bid        = static_cast<std::int64_t>(ProtoReader::findVarint(ub, 1).value_or(0)),
                .scid       = ProtoReader::findString(ub, 2).value_or(""),
                .url        = normalizeScUpdateMaterialUrl(rawUrl),
                .dstVersion = ProtoReader::findString(ub, 3).value_or(""),
                .fileSize   = static_cast<std::int64_t>(ProtoReader::findVarint(ub, 9).value_or(0)),
                .code       = static_cast<std::int32_t>(static_cast<std::uint32_t>(rawCode)),
        });
    }
    return out;
}

auto extractAvatarPendantImageFromArchive(const std::span<const std::uint8_t> archiveBytes)
        -> std::optional<ExtractedPendantImage> {
    if (archiveBytes.size() < 16) {
        return std::nullopt;
    }
    std::vector<std::uint8_t> scratch;
    const auto                unwrapped = unwrapOuterCompression(archiveBytes, scratch);

    if (const auto directImg = inspectImage(unwrapped);
        directImg.valid && (directImg.extension == "avif" || directImg.extension == "png")) {
        return ExtractedPendantImage{
                .extension = directImg.extension,
                .data      = std::vector<std::uint8_t>{unwrapped.begin(), unwrapped.end()},
        };
    }

    auto entries = parsePkZipEntries(unwrapped);
    if (entries.empty()) {
        entries = parseTarEntries(unwrapped);
    }
    if (entries.empty()) {
        return std::nullopt;
    }

    if (const auto* avif = findArchiveEntry(entries, {"special-avif-image.avif", "avif-image.avif"});
        avif != nullptr && inspectImage(*avif).extension == "avif") {
        return ExtractedPendantImage{.extension = "avif", .data = *avif};
    }
    for (const auto& [name, bytes]: entries) {
        if (toLowerAscii(name).ends_with(".avif") && inspectImage(bytes).extension == "avif") {
            return ExtractedPendantImage{.extension = "avif", .data = bytes};
        }
    }

    if (const auto* png = findArchiveEntry(
                entries,
                {"preview_50.png", "aio_50.png", "special_shape_aio_file/1.png", "aio_file/1.png", "1.png"});
        png != nullptr && inspectImage(*png).extension == "png") {
        return ExtractedPendantImage{.extension = "png", .data = *png};
    }

    if (const auto* nestedZip = findArchiveEntry(entries, {"special_shape_aio_file.zip", "aio_file.zip"});
        nestedZip != nullptr) {
        std::vector<std::uint8_t> nestedScratch;
        const auto                nestedRaw     = unwrapOuterCompression(*nestedZip, nestedScratch);
        auto                      nestedEntries = parsePkZipEntries(nestedRaw);
        if (nestedEntries.empty()) {
            nestedEntries = parseTarEntries(nestedRaw);
        }
        if (const auto* frame = findArchiveEntry(nestedEntries, {"1.png", "0001.png", "01.png"});
            frame != nullptr && inspectImage(*frame).extension == "png") {
            return ExtractedPendantImage{.extension = "png", .data = *frame};
        }
        for (const auto& [name, bytes]: nestedEntries) {
            if (toLowerAscii(name).ends_with(".png") && inspectImage(bytes).extension == "png") {
                return ExtractedPendantImage{.extension = "png", .data = bytes};
            }
        }
    }

    for (const auto& [name, bytes]: entries) {
        if (toLowerAscii(name).ends_with(".png") && inspectImage(bytes).extension == "png") {
            return ExtractedPendantImage{.extension = "png", .data = bytes};
        }
    }
    return std::nullopt;
}

auto buildAvatarPendantPreviewUrl(const std::int64_t pendantId) -> std::string {
    if (pendantId <= 0) {
        return {};
    }
    return std::format("https://gxh.vip.qq.com/qqshow/admindata/comdata/vipFaceAddon_{}/aio_50.png", pendantId);
}

auto buildNameplateScid(const std::int32_t nameplateId, const bool isAlphabetDiy, const bool preferAvif)
        -> std::pair<std::int64_t, std::string> {
    if (nameplateId <= 0) {
        return {0, {}};
    }
    if (isAlphabetDiy) {
        return {56, std::format("qqcustomnameplate.{}.zip", nameplateId)};
    }
    const std::string_view prefix = nameplateId > 20712 ? "newStandard202503.namePlate" : "namePlate";
    const std::string_view suffix = preferAvif ? ".avif.zip" : ".zip";
    return {34, std::format("{}.{}{}", prefix, nameplateId, suffix)};
}

auto buildGuildFullAvatarPendantUrl(const std::string_view avatarPendant) -> std::string {
    if (avatarPendant.empty()) {
        return {};
    }
    if (avatarPendant.starts_with("http://") || avatarPendant.starts_with("https://")) {
        return std::string{avatarPendant};
    }
    std::string_view trimmed = avatarPendant;
    while (!trimmed.empty() && trimmed.front() == '/') {
        trimmed.remove_prefix(1);
    }
    if (trimmed.empty()) {
        return {};
    }
    return std::format("https://downv6.qq.com/innovate/guild/avatarPendant/{}", trimmed);
}

auto encodeZplanAvatar0x114b_0Req(const std::span<const std::string> uids) -> std::vector<std::uint8_t> {
    ProtoWriter req;
    for (const auto& uid: uids) {
        if (!uid.empty()) {
            req.writeString(1, uid);
        }
    }
    return std::move(req).finish();
}

auto decodeZplanAvatar0x114b_0Rsp(const std::span<const std::uint8_t> rawBody) -> std::vector<Nt::ZplanAvatarInfo> {
    std::vector<Nt::ZplanAvatarInfo> out;
    for (const auto eb: ProtoReader::findAllBytes(rawBody, 1)) {
        out.push_back(Nt::ZplanAvatarInfo{
                .uin         = 0,
                .uid         = ProtoReader::findString(eb, 1).value_or(""),
                .rawInfoJson = ProtoReader::findString(eb, 2).value_or(""),
        });
    }
    return out;
}

auto encodeProfileLikeResource0xd14_1Req(const std::span<const std::string> scids,
                                         const std::int64_t                 selfUin,
                                         const std::string_view             qqVersion) -> std::vector<std::uint8_t> {
    (void) qqVersion;
    const auto cookie = gScUpdateCookieSeq.fetch_add(1, std::memory_order_relaxed);

    ProtoWriter comm;
    comm.writeVarint(1, kScUpdateAndroidPlat);
    comm.writeString(2, kScUpdateAndroidQVer);
    comm.writeString(3, kScUpdateAndroidOs);
    comm.writeVarint(4, 1u);
    comm.writeString(5, kScUpdateFrom);
    comm.writeVarint(6, cookie);
    if (selfUin > 0) {
        comm.writeVarint(8, static_cast<std::uint64_t>(selfUin));
    }
    comm.writeVarint(9, 1u);
    comm.writeString(10, kScUpdateAndroidQVer);
    comm.writeString(11, kScUpdateFrom);

    ProtoWriter req2;
    req2.writeVarint(1, 0u);
    req2.writeVarint(2, 1u);
    req2.writeVarint(3, 0u);
    for (const auto& scid: scids) {
        if (scid.empty()) {
            continue;
        }
        ProtoWriter item;
        item.writeString(2, scid);
        req2.writeMessage(4, item);
    }
    req2.writeVarint(5, 0u);

    ProtoWriter req;
    req.writeVarint(1, 2u);
    req.writeMessage(2, comm);
    req.writeMessage(4, req2);
    return std::move(req).finish();
}

auto decodeProfileLikeResource0xd14_1Rsp(const std::span<const std::uint8_t> rawBody)
        -> std::vector<Nt::ProfileLikeResourceInfo> {
    std::vector<Nt::ProfileLikeResourceInfo> out;
    const auto                               body = stripOptionalMsfLenPrefix(rawBody);
    const auto                               upd  = ProtoReader::findBytes(body, 6);
    if (!upd) {
        return out;
    }
    for (const auto ib: ProtoReader::findAllBytes(*upd, 2)) {
        const auto rawCode = ProtoReader::findVarint(ib, 11).value_or(0);
        const auto rawUrl  = ProtoReader::findString(ib, 8).value_or("");
        out.push_back(Nt::ProfileLikeResourceInfo{
                .scid       = ProtoReader::findString(ib, 2).value_or(""),
                .dstVersion = ProtoReader::findString(ib, 3).value_or(""),
                .url        = normalizeScUpdateMaterialUrl(rawUrl),
                .updateRet  = static_cast<std::int32_t>(static_cast<std::uint32_t>(rawCode)),
        });
    }
    return out;
}

auto decodeVasGroupQuotas0x96a7_1Rsp(const std::span<const std::uint8_t> rawBody) -> Nt::GroupUpgradeQuotaInfo {
    Nt::GroupUpgradeQuotaInfo out{};
    for (const auto qb: ProtoReader::findAllBytes(rawBody, 1)) {
        out.quotas.push_back(decodeGroupQuotaItem(qb));
    }
    for (const auto lqb: ProtoReader::findAllBytes(rawBody, 2)) {
        out.lhQuotas.push_back(decodeGroupQuotaItem(lqb));
    }
    return out;
}

auto encodeGroupSkinInfo0x88d_0Req(const std::int64_t groupId) -> std::vector<std::uint8_t> {
    ProtoWriter filter;
    filter.writeVarint(21, 0u); // group_uin
    filter.writeVarint(30, 0u); // group_aio_skin_timestamp
    filter.writeVarint(31, 0u); // group_board_skin_timestamp
    filter.writeString(32, ""); // group_aio_skin_url
    filter.writeString(33, ""); // group_board_skin_url
    filter.writeVarint(34, 0u); // group_cover_skin_timestamp
    filter.writeString(35, ""); // group_cover_skin_url

    ProtoWriter reqGroup;
    reqGroup.writeVarint(1, static_cast<std::uint64_t>(groupId));
    reqGroup.writeMessage(2, filter);

    ProtoWriter req;
    req.writeVarint(1, 537000000u);
    req.writeMessage(2, reqGroup);
    return std::move(req).finish();
}

auto decodeGroupSkinInfo0x88d_0Rsp(const std::span<const std::uint8_t> rawBody, const std::int64_t fallbackGroupId)
        -> Nt::GroupSkinInfo {
    Nt::GroupSkinInfo out{.groupId = fallbackGroupId};
    for (const auto rspGrp: ProtoReader::findAllBytes(rawBody, 1)) {
        if (const auto code = ProtoReader::findVarint(rspGrp, 1); code && *code > 0) {
            out.groupId = static_cast<std::int64_t>(*code);
        }
        const auto detail = ProtoReader::findBytes(rspGrp, 3);
        if (!detail) {
            continue;
        }
        out.aioSkinTimestamp   = static_cast<std::int64_t>(ProtoReader::findVarint(*detail, 30).value_or(0));
        out.boardSkinTimestamp = static_cast<std::int64_t>(ProtoReader::findVarint(*detail, 31).value_or(0));
        out.aioSkinUrl         = ProtoReader::findString(*detail, 32).value_or("");
        out.boardSkinUrl       = ProtoReader::findString(*detail, 33).value_or("");
        out.coverSkinTimestamp = static_cast<std::int64_t>(ProtoReader::findVarint(*detail, 34).value_or(0));
        out.coverSkinUrl       = ProtoReader::findString(*detail, 35).value_or("");
        break;
    }
    return out;
}

auto extractMessageVasInfoFromMsgBody(const std::span<const std::uint8_t> rawBody)
        -> std::optional<Nt::MessageVasInfo> {
    const auto rtOpt = ProtoReader::findBytes(rawBody, 1);
    if (!rtOpt) {
        return std::nullopt;
    }
    Nt::MessageVasInfo info{};
    bool               hasAny  = false;
    const auto         markInt = [&]<typename T>(T& dst, const std::int64_t val) {
        if (val != 0) {
            dst    = static_cast<std::remove_cvref_t<T>>(val);
            hasAny = true;
        }
    };

    for (const auto el: ProtoReader::findAllBytes(*rtOpt, 2)) {
        if (const auto ef2 = ProtoReader::findBytes(el, 9)) {
            if (const auto bubble = ProtoReader::findVarint(*ef2, 1)) {
                markInt(info.bubbleId, static_cast<std::int64_t>(*bubble));
            }
            if (const auto cfont = ProtoReader::findVarint(*ef2, 12); cfont && *cfont != 0) {
                const auto decodedFont = rol16(static_cast<std::uint16_t>(*cfont & 0xFFFFu), 8u);
                markInt(info.fontId, decodedFont);
                markInt(info.magicFontType, static_cast<std::int64_t>((*cfont >> 16) & 0x0Fu));
            }
        }
        if (const auto gf = ProtoReader::findBytes(el, 37)) {
            if (const auto diyTxt = ProtoReader::findVarint(*gf, 1)) {
                markInt(info.bubbleDiyTextId, static_cast<std::int64_t>(*diyTxt));
            }
            if (const auto subBub = ProtoReader::findVarint(*gf, 16)) {
                markInt(info.subBubbleId, static_cast<std::int64_t>(*subBub));
            }
            if (const auto pend = ProtoReader::findVarint(*gf, 17)) {
                markInt(info.pendantId, static_cast<std::int64_t>(*pend));
            }
            if (const auto pbr = ProtoReader::findBytes(*gf, 19)) {
                if (const auto cfont = ProtoReader::findVarint(*pbr, 15); cfont && *cfont != 0) {
                    const auto decodedFont = rol16(static_cast<std::uint16_t>(*cfont & 0xFFFFu), 8u);
                    markInt(info.fontId, decodedFont);
                    markInt(info.magicFontType, static_cast<std::int64_t>((*cfont >> 16) & 0x0Fu));
                }
                if (const auto pdiy = ProtoReader::findVarint(*pbr, 25)) {
                    markInt(info.pendantDiyInfoId, static_cast<std::int64_t>(*pdiy));
                }
                if (const auto fid = ProtoReader::findVarint(*pbr, 30)) {
                    markInt(info.avatarId, static_cast<std::int64_t>(*fid));
                }
                if (const auto fts = ProtoReader::findVarint(*pbr, 31)) {
                    markInt(info.diyFontCfgUpdateTime, static_cast<std::int64_t>(*fts));
                }
                if (const auto feff = ProtoReader::findVarint(*pbr, 34)) {
                    markInt(info.fontEffectId, static_cast<std::int64_t>(*feff));
                }
                if (const auto subf = ProtoReader::findVarint(*pbr, 41)) {
                    markInt(info.subFontId, static_cast<std::int64_t>(*subf));
                }
                if (const auto vt = ProtoReader::findVarint(*pbr, 51)) {
                    markInt(info.msgVipType, static_cast<std::int64_t>(*vt));
                }
                if (const auto vl = ProtoReader::findVarint(*pbr, 52)) {
                    markInt(info.msgVipLevel, static_cast<std::int64_t>(*vl));
                }
                if (const auto bcl = ProtoReader::findVarint(*pbr, 54)) {
                    markInt(info.msgBigClubLevel, static_cast<std::int64_t>(*bcl));
                }
                if (const auto bcf = ProtoReader::findVarint(*pbr, 55)) {
                    markInt(info.msgBigClubFlag, static_cast<std::int64_t>(*bcf));
                }
                if (const auto gnp = ProtoReader::findVarint(*pbr, 72)) {
                    markInt(info.grayNamePlate, static_cast<std::int64_t>(*gnp));
                }
            }
        }
    }
    return hasAny ? std::optional{std::move(info)} : std::nullopt;
}

} // namespace CloverNT::Core::NtEngine::PacketFallback
