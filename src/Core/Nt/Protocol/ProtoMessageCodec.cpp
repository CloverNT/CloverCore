#include <CloverNT/Core/Nt/Protocol/OidbClient.hpp>
#include <CloverNT/Core/Nt/Protocol/ProtoMessageCodec.hpp>
#include <CloverNT/Core/Nt/Protocol/ProtoWire.hpp>
#include <CloverNT/Core/Utils/Compression.hpp>
#include <CloverNT/Core/Utils/Crypto.hpp>

#include <nlohmann/json.hpp>

#include <format>
#include <string>
#include <utility>

namespace CloverNT::Core::Nt::Protocol {

auto DecodePrefixedTextPayload(const std::span<const std::uint8_t> data) -> std::optional<std::string> {
    if (data.empty()) {
        return std::nullopt;
    }
    std::string out;
    if (data[0] == 0x00u) {
        out.assign(reinterpret_cast<const char*>(data.data() + 1), data.size() - 1);
    } else if (data[0] == 0x01u && data.size() > 1) {
        const auto decomp = ZlibDecompress(data.subspan(1));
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
    return out.empty() ? std::nullopt : std::optional{std::move(out)};
}

auto DecodeProtoMsgBody(const std::span<const std::uint8_t> rawBody) -> DecodedProtoMsgBody {
    DecodedProtoMsgBody out;
    const auto          rt = ProtoReader::findBytes(rawBody, 1);
    if (!rt) {
        return out;
    }

    const auto elems              = ProtoReader::findAllBytes(*rt, 2);
    bool       skipReplyLeadingAt = false;
    for (const auto el: elems) {
        if (ProtoReader::findBytes(el, 45).has_value()) {
            skipReplyLeadingAt = true;
            break;
        }
    }

    for (const auto el: elems) {
        if (const auto txt = ProtoReader::findBytes(el, 1)) {
            const auto s = ProtoReader::findString(*txt, 1).value_or("");
            if (skipReplyLeadingAt && txt->size() > s.size() && s.starts_with('@')) {
                skipReplyLeadingAt = false;
                continue;
            }
            if (const auto pbResv = ProtoReader::findBytes(*txt, 12)) {
                const auto atFlag = ProtoReader::findVarint(*pbResv, 3).value_or(0);
                if (atFlag == 1u) {
                    out.segments.push_back(CloverNT::Nt::ToSegment(CloverNT::Nt::AtAllSeg{}));
                    out.rawText += s.empty() ? "@全体成员" : s;
                    continue;
                }
                if (atFlag == 2u) {
                    out.segments.push_back(CloverNT::Nt::ToSegment(CloverNT::Nt::AtSeg{
                            .uin  = static_cast<std::int64_t>(ProtoReader::findVarint(*pbResv, 4).value_or(0)),
                            .uid  = ProtoReader::findString(*pbResv, 9).value_or(""),
                            .name = s,
                    }));
                    out.rawText += s;
                    continue;
                }
            }
            out.segments.push_back(CloverNT::Nt::ToSegment(CloverNT::Nt::TextSeg{.text = s}));
            out.rawText += s;
        } else if (const auto face = ProtoReader::findBytes(el, 2)) {
            const auto fid = static_cast<std::int32_t>(ProtoReader::findVarint(*face, 1).value_or(0));
            out.segments.push_back(CloverNT::Nt::ToSegment(CloverNT::Nt::FaceSeg{.id = fid}));
            out.rawText += std::format("[表情:{}]", fid);
        } else if (const auto mf = ProtoReader::findBytes(el, 6)) {
            const auto summary  = ProtoReader::findString(*mf, 1).value_or("[商城表情]");
            const auto emojiRaw = ProtoReader::findBytes(*mf, 4);
            out.segments.push_back(CloverNT::Nt::ToSegment(CloverNT::Nt::MarketFaceSeg{
                    .emojiId        = emojiRaw ? Core::Utils::BytesToHex(*emojiRaw) : std::string{},
                    .emojiPackageId = static_cast<std::int32_t>(ProtoReader::findVarint(*mf, 5).value_or(0)),
                    .key            = ProtoReader::findString(*mf, 7).value_or(""),
                    .summary        = summary,
                    .width          = static_cast<std::int32_t>(ProtoReader::findVarint(*mf, 10).value_or(0)),
                    .height         = static_cast<std::int32_t>(ProtoReader::findVarint(*mf, 11).value_or(0)),
            }));
            out.rawText += summary;
        } else if (const auto cf = ProtoReader::findBytes(el, 8)) {
            const auto fname = ProtoReader::findString(*cf, 2).value_or("");
            const auto md5B  = ProtoReader::findBytes(*cf, 13);
            const auto md5S  = md5B ? Utils::BytesToHex(*md5B) : std::string{};
            auto       url   = ProtoReader::findString(*cf, 16).value_or("");
            if (!url.empty() && url.starts_with('/')) {
                url.insert(0, "https://gchat.qpic.cn");
            }
            out.segments.push_back(CloverNT::Nt::ToSegment(CloverNT::Nt::ImageSeg{
                    .file   = !fname.empty() ? fname : md5S,
                    .url    = std::move(url),
                    .md5    = md5S,
                    .width  = static_cast<std::int32_t>(ProtoReader::findVarint(*cf, 22).value_or(0)),
                    .height = static_cast<std::int32_t>(ProtoReader::findVarint(*cf, 23).value_or(0)),
                    .size   = static_cast<std::int64_t>(ProtoReader::findVarint(*cf, 25).value_or(0)),
            }));
            out.rawText += "[图片]";
        } else if (const auto noi = ProtoReader::findBytes(el, 4)) {
            const auto fname = ProtoReader::findString(*noi, 1).value_or("");
            const auto md5B  = ProtoReader::findBytes(*noi, 7);
            const auto md5S  = md5B ? Utils::BytesToHex(*md5B) : std::string{};
            auto       url   = ProtoReader::findString(*noi, 10).value_or("");
            if (!url.empty() && url.starts_with('/')) {
                url.insert(0, "https://c2cpicdw.qpic.cn");
            }
            out.segments.push_back(CloverNT::Nt::ToSegment(CloverNT::Nt::ImageSeg{
                    .file   = !fname.empty() ? fname : md5S,
                    .url    = std::move(url),
                    .md5    = md5S,
                    .width  = static_cast<std::int32_t>(ProtoReader::findVarint(*noi, 9).value_or(0)),
                    .height = static_cast<std::int32_t>(ProtoReader::findVarint(*noi, 8).value_or(0)),
                    .size   = static_cast<std::int64_t>(ProtoReader::findVarint(*noi, 2).value_or(0)),
            }));
            out.rawText += "[图片]";
        } else if (const auto vf = ProtoReader::findBytes(el, 19)) {
            const auto md5B = ProtoReader::findBytes(*vf, 2);
            out.segments.push_back(CloverNT::Nt::ToSegment(CloverNT::Nt::VideoSeg{
                    .file     = ProtoReader::findString(*vf, 3).value_or(""),
                    .md5      = md5B ? Utils::BytesToHex(*md5B) : std::string{},
                    .fileUuid = ProtoReader::findString(*vf, 1).value_or(""),
                    .duration = static_cast<std::int32_t>(ProtoReader::findVarint(*vf, 5).value_or(0)),
                    .width    = static_cast<std::int32_t>(ProtoReader::findVarint(*vf, 7).value_or(0)),
                    .height   = static_cast<std::int32_t>(ProtoReader::findVarint(*vf, 8).value_or(0)),
                    .size     = static_cast<std::int64_t>(ProtoReader::findVarint(*vf, 6).value_or(0)),
            }));
            out.rawText += "[视频]";
        } else if (const auto rm = ProtoReader::findBytes(el, 12)) {
            if (const auto rawRm = ProtoReader::findBytes(*rm, 1)) {
                if (auto xmlStr = DecodePrefixedTextPayload(*rawRm)) {
                    const auto svcId = static_cast<std::int32_t>(ProtoReader::findVarint(*rm, 2).value_or(60u));
                    out.segments.push_back(CloverNT::Nt::ToSegment(
                            CloverNT::Nt::XmlSeg{.data = std::move(*xmlStr), .serviceId = svcId}));
                    out.rawText += "[XML消息]";
                }
            }
        } else if (const auto la = ProtoReader::findBytes(el, 51)) {
            if (const auto rawLa = ProtoReader::findBytes(*la, 1)) {
                if (auto jsonStr = DecodePrefixedTextPayload(*rawLa)) {
                    const auto j = nlohmann::json::parse(*jsonStr, nullptr, false);
                    if (j.is_object() && j.value("app", "") == "com.tencent.multimsg" && j.contains("meta") &&
                        j["meta"].contains("detail")) {
                        const auto& detail = j["meta"]["detail"];
                        out.segments.push_back(CloverNT::Nt::ToSegment(CloverNT::Nt::ForwardSeg{
                                .resId   = detail.value("resid", ""),
                                .prompt  = j.value("prompt", "[聊天记录]"),
                                .summary = detail.value("summary", ""),
                                .source  = detail.value("source", ""),
                                .arkJson = std::move(*jsonStr),
                        }));
                        out.rawText += "[合并转发]";
                    } else {
                        const auto prompt = j.is_object() ? j.value("prompt", "[卡片消息]") : std::string{"[卡片消息]"};
                        out.segments.push_back(
                                CloverNT::Nt::ToSegment(CloverNT::Nt::JsonSeg{.data = std::move(*jsonStr)}));
                        out.rawText += prompt;
                    }
                }
            }
        } else if (const auto ce = ProtoReader::findBytes(el, 53)) {
            const auto svc = ProtoReader::findVarint(*ce, 1).value_or(0);
            const auto biz = ProtoReader::findVarint(*ce, 3).value_or(0);
            if (svc == 33u || svc == 37u) {
                if (const auto qf = ProtoReader::findBytes(*ce, 2)) {
                    const auto fid = static_cast<std::int32_t>(ProtoReader::findVarint(*qf, 1).value_or(0));
                    out.segments.push_back(CloverNT::Nt::ToSegment(CloverNT::Nt::FaceSeg{
                            .id      = fid,
                            .name    = ProtoReader::findString(*qf, 4).value_or(""),
                            .isLarge = (svc == 37u),
                    }));
                }
                out.rawText += "[表情]";
            } else if (svc == 45u) {
                if (const auto md = ProtoReader::findBytes(*ce, 2)) {
                    const auto content = ProtoReader::findString(*md, 1).value_or("");
                    out.segments.push_back(CloverNT::Nt::ToSegment(CloverNT::Nt::MarkdownSeg{.content = content}));
                    out.rawText += content.empty() ? "[Markdown]" : content;
                }
            } else if (svc == 48u && (biz == 12u || biz == 22u)) {
                out.segments.push_back(CloverNT::Nt::ToSegment(CloverNT::Nt::VoiceSeg{}));
                out.rawText += "[语音]";
            }
        }
    }

    if (out.rawText.empty()) {
        if (ProtoReader::findBytes(*rt, 3).has_value()) {
            out.rawText += "[文件]";
        } else if (ProtoReader::findBytes(*rt, 4).has_value()) {
            out.rawText += "[语音]";
        }
    }

    out.vasInfo = ExtractMessageVasInfoFromMsgBody(rawBody);
    return out;
}

auto SummarizeProtoMsgBodyPreview(const std::span<const std::uint8_t> rawBody) -> std::string {
    if (ExtractEmbeddedMultiForwardFromMsgBody(rawBody).has_value()) {
        return "[聊天记录]";
    }
    auto decoded = DecodeProtoMsgBody(rawBody);
    return decoded.rawText.empty() ? std::string{"[消息]"} : std::move(decoded.rawText);
}

auto DecodeProtoMultiMsgRecord(const std::span<const std::uint8_t> msgBytes) -> CloverNT::Nt::MessageRecord {
    CloverNT::Nt::MessageRecord rec{};
    if (const auto head = ProtoReader::findBytes(msgBytes, 1)) {
        rec.senderUin = static_cast<std::int64_t>(ProtoReader::findVarint(*head, 1).value_or(0));
        rec.senderUid = ProtoReader::findString(*head, 2).value_or("");
        rec.msgSeq    = static_cast<std::int64_t>(ProtoReader::findVarint(*head, 5).value_or(0));
        rec.timestamp = static_cast<std::int64_t>(ProtoReader::findVarint(*head, 6).value_or(0));
        if (const auto grp = ProtoReader::findBytes(*head, 8)) {
            rec.chatType   = 2;
            rec.subType    = "group";
            rec.groupId    = static_cast<std::int64_t>(ProtoReader::findVarint(*grp, 1).value_or(0));
            rec.peerUid    = rec.groupId > 0 ? std::to_string(rec.groupId) : std::string{};
            rec.senderName = ProtoReader::findString(*grp, 4).value_or("");
        } else {
            rec.chatType = 1;
            rec.subType  = "friend";
            if (const auto c2c = ProtoReader::findBytes(*head, 7)) {
                rec.senderName = ProtoReader::findString(*c2c, 6).value_or("");
            } else if (const auto c2cLegacy = ProtoReader::findBytes(*head, 14)) {
                rec.senderName = ProtoReader::findString(*c2cLegacy, 6).value_or("");
            }
        }
    }
    if (const auto ch = ProtoReader::findBytes(msgBytes, 2)) {
        if (rec.msgSeq <= 0) {
            rec.msgSeq = static_cast<std::int64_t>(ProtoReader::findVarint(*ch, 5).value_or(0));
        }
        if (rec.timestamp <= 0) {
            rec.timestamp = static_cast<std::int64_t>(ProtoReader::findVarint(*ch, 6).value_or(0));
        }
    }
    if (const auto body = ProtoReader::findBytes(msgBytes, 3)) {
        auto decoded = DecodeProtoMsgBody(*body);
        rec.segments = std::move(decoded.segments);
        rec.rawText  = std::move(decoded.rawText);
        rec.vasInfo  = std::move(decoded.vasInfo);
    }
    return rec;
}

} // namespace CloverNT::Core::Nt::Protocol
