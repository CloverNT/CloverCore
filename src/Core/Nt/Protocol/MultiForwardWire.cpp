#include <CloverNT/Core/Nt/Protocol/OidbClient.hpp>
#include <CloverNT/Core/Nt/Protocol/ProtoMessageCodec.hpp>
#include <CloverNT/Core/Nt/Protocol/ProtoWire.hpp>
#include <CloverNT/Core/Nt/Protocol/SsoPacketRpc.hpp>

#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <cstring>
#include <deque>
#include <format>
#include <string>
#include <unordered_map>
#include <unordered_set>


namespace CloverNT::Core::Nt::Protocol {

auto EncodeSpecialTitle0x8fc_2Body(const std::int64_t     groupId,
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

auto EncodeGroupSignIn0xeb7_1Body(const std::int64_t     selfUin,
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

auto EncodeLongMsgClientInfo(const bool isWindows, const std::uint32_t opType) -> std::vector<std::uint8_t> {
    ProtoWriter settings;
    settings.writeVarint(1, opType);
    settings.writeVarint(2, 1u);
    settings.writeVarint(3, isWindows ? 3u : 7u);
    settings.writeVarint(4, 0u);
    return std::move(settings).finish();
}

namespace {

    [[nodiscard]] auto extractXmlAttrValue(const std::string_view xml, const std::string_view attrName) -> std::string {
        std::string needle{attrName};
        needle.push_back('=');
        std::size_t pos = 0;
        while ((pos = xml.find(needle, pos)) != std::string_view::npos) {
            if (pos == 0 || xml[pos - 1] == ' ' || xml[pos - 1] == '\t' || xml[pos - 1] == '\r' ||
                xml[pos - 1] == '\n') {
                if (const std::size_t valPos = pos + needle.size();
                    valPos < xml.size() && (xml[valPos] == '"' || xml[valPos] == '\'')) {
                    const char quote = xml[valPos];
                    if (const std::size_t endPos = xml.find(quote, valPos + 1); endPos != std::string_view::npos) {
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
                if (const std::size_t valPos = pos + needle.size();
                    valPos < xml.size() && (xml[valPos] == '"' || xml[valPos] == '\'')) {
                    const char quote = xml[valPos];
                    if (const std::size_t endPos = xml.find(quote, valPos + 1); endPos != std::string::npos) {
                        xml.replace(valPos + 1, endPos - valPos - 1, newValue);
                        return xml;
                    }
                }
            }
            pos += needle.size();
        }
        if (const auto msgPos = xml.find("<msg"); msgPos != std::string::npos) {
            if (const auto gtPos = xml.find('>', msgPos); gtPos != std::string::npos) {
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

    [[nodiscard]] auto jsonStringOrNumberField(const nlohmann::json& obj, const std::string_view key) -> std::string {
        const auto it = obj.find(key);
        if (it == obj.end()) {
            return {};
        }
        if (it->is_string()) {
            return it->get<std::string>();
        }
        if (it->is_number_unsigned()) {
            return std::to_string(it->get<std::uint64_t>());
        }
        if (it->is_number_integer()) {
            return std::to_string(it->get<std::int64_t>());
        }
        return {};
    }

    [[nodiscard]] auto tryExtractMultimsgLightApp(const std::span<const std::uint8_t> lightAppBytes)
            -> std::optional<EmbeddedMultiForwardExtract> {
        const auto laData  = ProtoReader::findBytes(lightAppBytes, 1);
        auto       jsonOpt = laData ? DecodePrefixedTextPayload(*laData) : std::nullopt;
        if (!jsonOpt) {
            return std::nullopt;
        }
        const auto parsed = nlohmann::json::parse(*jsonOpt, nullptr, false);
        if (!parsed.is_object() || parsed.value("app", "") != "com.tencent.multimsg") {
            return std::nullopt;
        }
        std::string resId;
        std::string fileName;
        if (const auto extraIt = parsed.find("extra"); extraIt != parsed.end()) {
            if (extraIt->is_string()) {
                if (const auto exParsed = nlohmann::json::parse(extraIt->get<std::string>(), nullptr, false);
                    exParsed.is_object()) {
                    fileName = jsonStringOrNumberField(exParsed, "filename");
                }
            } else if (extraIt->is_object()) {
                fileName = jsonStringOrNumberField(*extraIt, "filename");
            }
        }
        if (parsed.contains("meta") && parsed["meta"].is_object() && parsed["meta"].contains("detail") &&
            parsed["meta"]["detail"].is_object()) {
            const auto& detail = parsed["meta"]["detail"];
            resId              = jsonStringOrNumberField(detail, "resid");
            if (fileName.empty()) {
                fileName = jsonStringOrNumberField(detail, "uniseq");
            }
        }
        if (resId.empty()) {
            resId = ProtoReader::findString(lightAppBytes, 2).value_or(std::string{});
        }
        if (resId.empty() && fileName.empty()) {
            return std::nullopt;
        }
        return EmbeddedMultiForwardExtract{
                .resId      = std::move(resId),
                .fileName   = std::move(fileName),
                .arkJson    = std::move(*jsonOpt),
                .xmlContent = {},
                .isXml      = false,
        };
    }

    void copyProtoFieldView(ProtoWriter& out, const ProtoFieldView& field) {
        switch (field.wireType) {
        case WireType::Varint:
            out.writeVarint(field.fieldNumber, field.varintValue);
            break;
        case WireType::Fixed64:
            out.writeFixed64(field.fieldNumber, field.fixed64Value);
            break;
        case WireType::LengthDelimited:
            out.writeBytes(field.fieldNumber, field.bytesValue);
            break;
        case WireType::Fixed32:
            out.writeFixed32(field.fieldNumber, field.fixed32Value);
            break;
        }
    }

    [[nodiscard]] auto rewriteSingleMsgBodyToDegradedText(const std::span<const std::uint8_t> singleMsgBytes)
            -> std::vector<std::uint8_t> {
        const auto  degradedBody = EncodeDegradedMultiForwardTextMsgBody();
        ProtoWriter out;
        bool        wroteBody = false;
        for (const auto& field: ProtoReader::parseAll(singleMsgBytes)) {
            if (field.fieldNumber == 3 && field.wireType == WireType::LengthDelimited) {
                if (!wroteBody) {
                    out.writeBytes(3, degradedBody);
                    wroteBody = true;
                }
                continue;
            }
            copyProtoFieldView(out, field);
        }
        if (!wroteBody) {
            out.writeBytes(3, degradedBody);
        }
        return std::move(out).finish();
    }

    [[nodiscard]] auto
    degradeNestedForwardsInMultiMsgNew(const std::span<const std::uint8_t> msgNewBytes,
                                       const std::unordered_map<std::string, std::span<const std::uint8_t>>& itemMap,
                                       const bool degradeAllForwards) -> std::vector<std::uint8_t> {
        ProtoWriter out;
        for (const auto& field: ProtoReader::parseAll(msgNewBytes)) {
            if (field.fieldNumber == 1 && field.wireType == WireType::LengthDelimited) {
                if (const auto bodyOpt = ProtoReader::findBytes(field.bytesValue, 3)) {
                    if (const auto extracted = ExtractEmbeddedMultiForwardFromMsgBody(*bodyOpt)) {
                        const bool missingLocalTarget =
                                extracted->fileName.empty() || !itemMap.contains(extracted->fileName);
                        if (degradeAllForwards || missingLocalTarget) {
                            const auto degradedMsg = rewriteSingleMsgBodyToDegradedText(field.bytesValue);
                            out.writeBytes(1, degradedMsg);
                            continue;
                        }
                    }
                }
            }
            copyProtoFieldView(out, field);
        }
        return std::move(out).finish();
    }

} // namespace

auto EncodeDegradedMultiForwardTextMsgBody(const std::string_view text) -> std::vector<std::uint8_t> {
    ProtoWriter textMsg;
    textMsg.writeString(1, text);
    ProtoWriter elem;
    elem.writeMessage(1, textMsg);
    ProtoWriter richText;
    richText.writeMessage(2, elem);
    ProtoWriter msgBody;
    msgBody.writeMessage(1, richText);
    return std::move(msgBody).finish();
}

auto ExtractEmbeddedMultiForwardFromMsgBody(const std::span<const std::uint8_t> rawBody)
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
            const auto tmplBytes = ProtoReader::findBytes(*rm, 1);
            auto       xmlOpt    = tmplBytes ? DecodePrefixedTextPayload(*tmplBytes) : std::nullopt;
            if (!xmlOpt || xmlOpt->empty()) {
                continue;
            }
            const bool isService35 = ProtoReader::findVarint(*rm, 2).value_or(0) == 35u ||
                                     extractXmlAttrValue(*xmlOpt, "serviceID") == "35" ||
                                     extractXmlAttrValue(*xmlOpt, "action") == "viewMultiMsg";
            if (isService35) {
                std::string resId = extractXmlAttrValue(*xmlOpt, "m_resid");
                if (resId.empty()) {
                    resId = ProtoReader::findString(*rm, 3).value_or(std::string{});
                }
                if (std::string fileName = extractXmlAttrValue(*xmlOpt, "m_fileName");
                    !resId.empty() || !fileName.empty()) {
                    return EmbeddedMultiForwardExtract{
                            .resId      = std::move(resId),
                            .fileName   = std::move(fileName),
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

auto RewriteEmbeddedMultiForwardMsgBody(const EmbeddedMultiForwardExtract& extracted,
                                        const std::string_view             remapUniseq) -> std::vector<std::uint8_t> {
    if (remapUniseq.empty()) {
        return {};
    }
    if (extracted.isXml) {
        if (extracted.xmlContent.empty()) {
            return {};
        }
        const auto                updatedXml = replaceOrInsertXmlAttr(extracted.xmlContent, "m_fileName", remapUniseq);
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
        if (auto exParsed = nlohmann::json::parse(parsed["extra"].get<std::string>(), nullptr, false);
            exParsed.is_object()) {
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

auto RemapFetchedMultiMsgTransmit(const std::span<const std::uint8_t>     rawTransmit,
                                  const std::string_view                  remapUniseq,
                                  std::vector<std::vector<std::uint8_t>>& descendantItems,
                                  const std::size_t                       rootDepth) -> bool {
    if (rawTransmit.empty() || remapUniseq.empty() || rootDepth >= kMaxMultiForwardTreeDepth) {
        return false;
    }
    std::unordered_set<std::string> seenFileNames;
    seenFileNames.reserve(descendantItems.size() + 8);
    for (const auto& existing: descendantItems) {
        if (auto name = ProtoReader::findString(existing, 1); name && !name->empty()) {
            seenFileNames.insert(std::move(*name));
        }
    }

    const std::string                                              rootKey{remapUniseq};
    std::vector<std::string>                                       itemOrder;
    std::unordered_map<std::string, std::span<const std::uint8_t>> itemMap;
    bool                                                           bundledRoot = false;
    for (const auto itemBytes: ProtoReader::findAllBytes(rawTransmit, 2)) {
        const auto fname = ProtoReader::findString(itemBytes, 1).value_or(std::string{});
        const auto buf   = ProtoReader::findBytes(itemBytes, 2);
        if (!buf) {
            continue;
        }
        if (fname.empty() || fname == "MultiMsg") {
            if (!bundledRoot) {
                itemOrder.push_back(rootKey);
                itemMap.emplace(rootKey, *buf);
                bundledRoot = true;
            }
        } else if (fname != rootKey && !itemMap.contains(fname)) {
            itemOrder.push_back(fname);
            itemMap.emplace(fname, *buf);
        }
    }
    if (!bundledRoot) {
        return false;
    }

    std::unordered_set<std::string> referencedInGraph;
    for (const auto& [key, msgNewBuf]: itemMap) {
        (void) key;
        for (const auto singleMsg: ProtoReader::findAllBytes(msgNewBuf, 1)) {
            if (const auto bodyOpt = ProtoReader::findBytes(singleMsg, 3)) {
                if (const auto extracted = ExtractEmbeddedMultiForwardFromMsgBody(*bodyOpt);
                    extracted && !extracted->fileName.empty() && itemMap.contains(extracted->fileName)) {
                    referencedInGraph.insert(extracted->fileName);
                }
            }
        }
    }

    std::unordered_map<std::string, std::size_t>    reachableDepth;
    std::deque<std::pair<std::string, std::size_t>> queue;
    reachableDepth.emplace(rootKey, rootDepth);
    queue.emplace_back(rootKey, rootDepth);

    while (!queue.empty()) {
        auto [currKey, currDepth] = std::move(queue.front());
        queue.pop_front();

        if (currDepth + 1 >= kMaxMultiForwardTreeDepth) {
            continue;
        }
        const auto it = itemMap.find(currKey);
        if (it == itemMap.end()) {
            continue;
        }
        for (const auto singleMsg: ProtoReader::findAllBytes(it->second, 1)) {
            const auto bodyOpt = ProtoReader::findBytes(singleMsg, 3);
            if (!bodyOpt) {
                continue;
            }
            const auto extracted = ExtractEmbeddedMultiForwardFromMsgBody(*bodyOpt);
            if (!extracted || extracted->fileName.empty()) {
                continue;
            }
            const auto& childKey = extracted->fileName;
            if (!itemMap.contains(childKey)) {
                continue;
            }
            const std::size_t nextDepth = currDepth + 1;
            if (const auto depthIt = reachableDepth.find(childKey);
                depthIt == reachableDepth.end() || nextDepth < depthIt->second) {
                reachableDepth[childKey] = nextDepth;
                queue.emplace_back(childKey, nextDepth);
            }
        }
    }

    for (const auto& key: itemOrder) {
        if (seenFileNames.contains(key)) {
            continue;
        }
        const auto mapIt = itemMap.find(key);
        if (mapIt == itemMap.end()) {
            continue;
        }
        const auto depthIt = reachableDepth.find(key);
        if (depthIt == reachableDepth.end()) {
            if (referencedInGraph.contains(key)) {
                continue;
            }
            ProtoWriter passThroughItem;
            passThroughItem.writeString(1, key);
            passThroughItem.writeBytes(2, mapIt->second);
            descendantItems.push_back(std::move(passThroughItem).finish());
            seenFileNames.insert(key);
            continue;
        }

        const bool  atMaxDepth = depthIt->second + 1 >= kMaxMultiForwardTreeDepth;
        auto        cleanedBuf = degradeNestedForwardsInMultiMsgNew(mapIt->second, itemMap, atMaxDepth);
        ProtoWriter outItem;
        outItem.writeString(1, key);
        outItem.writeBytes(2, cleanedBuf);
        descendantItems.push_back(std::move(outItem).finish());
        seenFileNames.insert(key);
    }
    return true;
}

auto LooksLikeRichMediaMsgInfoProto(const std::span<const std::uint8_t> data) noexcept -> bool {
    if (data.empty()) {
        return false;
    }
    ProtoReader    reader(data);
    ProtoFieldView field{};
    bool           hasInfoBodyIndex = false;
    while (!reader.eof()) {
        if (!reader.next(field)) {
            return false;
        }
        if (field.fieldNumber == 1u && field.wireType == WireType::LengthDelimited && !field.bytesValue.empty()) {
            if (const auto idx = ProtoReader::findBytes(field.bytesValue, 1u); idx && !idx->empty()) {
                hasInfoBodyIndex = true;
            }
        }
    }
    return hasInfoBodyIndex;
}

auto EncodeMultiForwardImageMsgInfo(const MultiForwardImageMsgInfoInput& input) -> std::vector<std::uint8_t> {
    if (input.fileUuid.empty()) {
        return {};
    }

    ProtoWriter fileType;
    fileType.writeVarint(1, 1u); // FILE_CLASS_PICTURE
    fileType.writeVarint(2, input.picFormat > 0u ? input.picFormat : 1000u);

    ProtoWriter fileInfo;
    if (input.fileSize > 0) {
        fileInfo.writeVarint(1, static_cast<std::uint64_t>(input.fileSize));
    }
    if (!input.md5Hex.empty()) {
        fileInfo.writeString(2, input.md5Hex);
    }
    if (!input.sha1Hex.empty()) {
        fileInfo.writeString(3, input.sha1Hex);
    }
    fileInfo.writeString(4, !input.fileName.empty() ? input.fileName : std::string_view{"image.jpg"});
    fileInfo.writeMessage(5, fileType);
    if (input.width > 0) {
        fileInfo.writeVarint(6, static_cast<std::uint64_t>(input.width));
    }
    if (input.height > 0) {
        fileInfo.writeVarint(7, static_cast<std::uint64_t>(input.height));
    }
    fileInfo.writeVarint(8, 0u);
    fileInfo.writeVarint(9, 1u);

    ProtoWriter indexNode;
    indexNode.writeMessage(1, fileInfo);
    indexNode.writeString(2, input.fileUuid);
    indexNode.writeVarint(3, 1u);                                    // store_id
    indexNode.writeVarint(5, input.isGroup ? 2678400u : 157680000u); // ttl

    ProtoWriter urlExt;
    urlExt.writeString(1, "&spec=0");
    urlExt.writeString(2, "&spec=720");
    urlExt.writeString(3, "&spec=198");

    ProtoWriter picInfo;
    picInfo.writeString(1, std::format("/download?appid={}&fileid={}", input.isGroup ? 1407 : 1406, input.fileUuid));
    picInfo.writeMessage(2, urlExt);
    picInfo.writeString(3, "multimedia.nt.qq.com.cn");

    ProtoWriter infoBody;
    infoBody.writeMessage(1, indexNode);
    infoBody.writeMessage(2, picInfo);
    infoBody.writeBool(5, true);

    const auto  subType = static_cast<std::uint64_t>(input.subType > 0 ? input.subType : 0);
    ProtoWriter picExt;
    picExt.writeVarint(1, subType);
    if (!input.summary.empty()) {
        picExt.writeString(2, input.summary);
    }
    picExt.writeVarint(1001, input.isGroup ? 2u : 1u);
    picExt.writeVarint(1002, input.isGroup ? 2u : 1u);
    if (input.isGroup) {
        picExt.writeVarint(1003, 574859779u);
    }

    ProtoWriter extBiz;
    extBiz.writeMessage(1, picExt);
    extBiz.writeVarint(10, subType);

    ProtoWriter msgInfo;
    msgInfo.writeMessage(1, infoBody);
    msgInfo.writeMessage(2, extBiz);
    return std::move(msgInfo).finish();
}

} // namespace CloverNT::Core::Nt::Protocol
