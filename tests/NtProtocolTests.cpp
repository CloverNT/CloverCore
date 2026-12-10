#include <CloverNT/API/Events/BuiltInEvents.hpp>
#include <CloverNT/API/Nt/MessageBuilder.hpp>
#include <CloverNT/API/Nt/Segments.hpp>
#include <CloverNT/API/Nt/Services.hpp>
#include <CloverNT/API/Nt/Types.hpp>
#include <CloverNT/API/Plugin/PluginManager.hpp>
#include <CloverNT/Core/Nt/Protocol/KernelPacketFallback.hpp>
#include <CloverNT/Core/Nt/Protocol/MediaInspector.hpp>
#include <CloverNT/Core/Nt/Protocol/ProtoWire.hpp>
#include <CloverNT/Core/Nt/Store/NtStore.hpp>
#include <CloverNT/Core/Nt/Store/ResourceResolver.hpp>

#include <nlohmann/json.hpp>

#include <array>
#include <cassert>
#include <cstdint>
#include <filesystem>
#include <map>
#include <memory>
#include <print>
#include <span>
#include <string>
#include <vector>

namespace CloverNT::Plugin {
auto PluginManager::currentPlugin() -> std::shared_ptr<Plugin> {
    return nullptr;
}
} // namespace CloverNT::Plugin

using namespace CloverNT;
using namespace CloverNT::Core::NtEngine;

namespace {

void appendBe32(std::vector<std::uint8_t>& buf, const std::uint32_t v) {
    buf.push_back(static_cast<std::uint8_t>((v >> 24) & 0xFFu));
    buf.push_back(static_cast<std::uint8_t>((v >> 16) & 0xFFu));
    buf.push_back(static_cast<std::uint8_t>((v >> 8) & 0xFFu));
    buf.push_back(static_cast<std::uint8_t>(v & 0xFFu));
}

void appendPngChunk(std::vector<std::uint8_t>& png, const char type[4], const std::span<const std::uint8_t> data) {
    appendBe32(png, static_cast<std::uint32_t>(data.size()));
    const std::size_t crcStart = png.size();
    png.push_back(static_cast<std::uint8_t>(type[0]));
    png.push_back(static_cast<std::uint8_t>(type[1]));
    png.push_back(static_cast<std::uint8_t>(type[2]));
    png.push_back(static_cast<std::uint8_t>(type[3]));
    png.insert(png.end(), data.begin(), data.end());
    const auto crc = crc32Checksum(std::span<const std::uint8_t>{png.data() + crcStart, png.size() - crcStart});
    appendBe32(png, crc);
}

[[nodiscard]] auto computeAdler32(const std::span<const std::uint8_t> data) noexcept -> std::uint32_t {
    std::uint32_t a = 1;
    std::uint32_t b = 0;
    for (const auto byte: data) {
        a = (a + byte) % 65521u;
        b = (b + a) % 65521u;
    }
    return (b << 16) | a;
}

[[nodiscard]] auto makeStoredZlib(const std::span<const std::uint8_t> raw) -> std::vector<std::uint8_t> {
    std::vector<std::uint8_t> z;
    z.push_back(0x78u);
    z.push_back(0x01u);
    z.push_back(0x01u); // BFINAL=1, BTYPE=00 (stored)
    const auto len  = static_cast<std::uint16_t>(raw.size());
    const auto nlen = static_cast<std::uint16_t>(~len);
    z.push_back(static_cast<std::uint8_t>(len & 0xFFu));
    z.push_back(static_cast<std::uint8_t>((len >> 8) & 0xFFu));
    z.push_back(static_cast<std::uint8_t>(nlen & 0xFFu));
    z.push_back(static_cast<std::uint8_t>((nlen >> 8) & 0xFFu));
    z.insert(z.end(), raw.begin(), raw.end());
    appendBe32(z, computeAdler32(raw));
    return z;
}

[[nodiscard]] auto buildSyntheticQrPng() -> std::vector<std::uint8_t> {
    std::vector<std::uint8_t> png = {0x89u, 'P', 'N', 'G', 0x0Du, 0x0Au, 0x1Au, 0x0Au};
    std::vector<std::uint8_t> ihdr;
    appendBe32(ihdr, 4);
    appendBe32(ihdr, 4);
    ihdr.push_back(8);
    ihdr.push_back(0);
    ihdr.push_back(0);
    ihdr.push_back(0);
    ihdr.push_back(0);
    appendPngChunk(png, "IHDR", ihdr);

    const std::vector<std::uint8_t> scanlines = {
            0x00, 0x00, 0xFF, 0x00, 0xFF, 0x00, 0xFF, 0x00, 0xFF, 0x00,
            0x00, 0x00, 0x00, 0xFF, 0xFF, 0x00, 0xFF, 0xFF, 0x00, 0x00,
    };
    const auto idat = makeStoredZlib(scanlines);
    appendPngChunk(png, "IDAT", idat);
    appendPngChunk(png, "IEND", {});
    return png;
}

void testProtoWireAndControlledFallbacks() {
    ProtoWriter nested;
    nested.writeString(1, "u_sender_123").writeVarint(2, 10001).writeBool(3, true);

    ProtoWriter outer;
    outer.writeVarint(1, 42)
            .writeFixed32(2, 0xDEADBEEFu)
            .writeFixed64(3, 0x0123456789ABCDEFull)
            .writeString(4, "CloverNT Unified")
            .writeMessage(5, nested);

    const auto encoded = outer.bytes();
    assert(ProtoReader::findVarint(encoded, 1) == 42u);
    assert(ProtoReader::findString(encoded, 4) == "CloverNT Unified");

    const auto nestedBytes = ProtoReader::findBytes(encoded, 5);
    assert(nestedBytes.has_value());
    assert(ProtoReader::findString(*nestedBytes, 1) == "u_sender_123");
    assert(ProtoReader::findVarint(*nestedBytes, 2) == 10001u);
    assert(ProtoReader::findVarint(*nestedBytes, 3) == 1u);

    const auto titleBody = PacketFallback::encodeSpecialTitle0x8fc_2Body(987654, "u_alice", "Architect", -1);
    assert(ProtoReader::findVarint(titleBody, 1) == 987654u);
    const auto titleMem = ProtoReader::findBytes(titleBody, 3);
    assert(titleMem.has_value());
    assert(ProtoReader::findString(*titleMem, 1) == "u_alice");
    assert(ProtoReader::findString(*titleMem, 5) == "Architect");
    assert(ProtoReader::findString(*titleMem, 7) == "Architect"); // uinName field 7

    const auto signBody  = PacketFallback::encodeGroupSignIn0xeb7_1Body(123456789, 987654, "9.9.28-54395");
    const auto signInner = ProtoReader::findBytes(signBody, 2);
    assert(signInner.has_value());
    assert(ProtoReader::findString(*signInner, 1) == "123456789");
    assert(ProtoReader::findString(*signInner, 2) == "987654");
    assert(ProtoReader::findString(*signInner, 3) == "9.9.28-54395");

    const auto winSendClientInfo   = PacketFallback::encodeLongMsgClientInfo(true);
    const auto linuxSendClientInfo = PacketFallback::encodeLongMsgClientInfo(false);
    const auto winRecvClientInfo   = PacketFallback::encodeLongMsgClientInfo(true, 2u);
    const auto linuxRecvClientInfo = PacketFallback::encodeLongMsgClientInfo(false, 2u);
    assert(ProtoReader::findVarint(winSendClientInfo, 1) == 4u && ProtoReader::findVarint(winSendClientInfo, 3) == 3u);
    assert(ProtoReader::findVarint(linuxSendClientInfo, 1) == 4u &&
           ProtoReader::findVarint(linuxSendClientInfo, 3) == 7u);
    assert(ProtoReader::findVarint(winRecvClientInfo, 1) == 2u && ProtoReader::findVarint(winRecvClientInfo, 3) == 3u);
    assert(ProtoReader::findVarint(linuxRecvClientInfo, 1) == 2u &&
           ProtoReader::findVarint(linuxRecvClientInfo, 3) == 7u);

    const std::string sampleText = "CloverNT Unified Desktop & Headless Runtime"
                                   "Repeated text for LZ77 / Deflate check: CloverNT CloverNT CloverNT 1234567890.";
    const std::span   sampleSpan{reinterpret_cast<const std::uint8_t*>(sampleText.data()), sampleText.size()};

    const auto gz = gzipCompress(sampleSpan);
    assert(gz.size() > 18);
    const auto gunzipped = gzipDecompress(gz);
    assert(gunzipped.has_value());
    assert(gunzipped->size() == sampleSpan.size());
    assert(std::equal(gunzipped->begin(), gunzipped->end(), sampleSpan.begin()));

    const auto zlibBuf   = makeStoredZlib(sampleSpan);
    const auto unzlibbed = zlibDecompress(zlibBuf);
    assert(unzlibbed.has_value());
    assert(std::equal(unzlibbed->begin(), unzlibbed->end(), sampleSpan.begin()));
}

void testHashesMediaAndQrRenderer() {
    constexpr std::string abc = "abc";
    const std::span       abcBytes{reinterpret_cast<const std::uint8_t*>(abc.data()), abc.size()};
    assert(md5Hex(abcBytes) == "900150983cd24fb0d6963f7d28e17f72");
    assert(sha1Hex(abcBytes) == "a9993e364706816aba3e25717850c26c9cd0d89d");

    const auto b64 = base64Encode(abcBytes);
    assert(b64 == "YWJj");
    const auto b64Dec = base64Decode(b64);
    assert(b64Dec.has_value() && b64Dec->size() == 3 && (*b64Dec)[0] == 'a' && (*b64Dec)[2] == 'c');

    assert(computeBkn("@012345678") > 0);

    const auto png = buildSyntheticQrPng();
    const auto img = inspectImage(png);
    assert(img.width == 4 && img.height == 4);
    assert(img.ntPicType == 1001);
    assert(img.extension == "png");
    assert(!img.isAnimated);

    const auto qrText = renderPngQrToTerminal(png);
    assert(qrText.has_value() && !qrText->empty());

    const std::vector<std::uint8_t> gif     = {'G', 'I', 'F', '8', '9', 'a', 0x40, 0x01, 0xF0, 0x00, 0x00, 0x00, 0x00};
    const auto                      gifInfo = inspectImage(gif);
    assert(gifInfo.width == 320 && gifInfo.height == 240 && gifInfo.ntPicType == 2000 && gifInfo.isAnimated);

    std::vector<std::uint8_t> silk = {0x02, '#', '!', 'S', 'I', 'L', 'K', '_', 'V', '3'};
    for (int i = 0; i < 60; ++i) {
        silk.push_back(0x04);
        silk.push_back(0x00);
        silk.insert(silk.end(), {0xAA, 0xBB, 0xCC, 0xDD});
    }
    const auto silkInfo = inspectAudio(silk);
    assert(silkInfo.format == "silk" && silkInfo.durationSeconds >= 1);

    {
        std::filesystem::path stagedPath;
        auto                  resolved = resolveMediaResource("base64://" + base64Encode(png), ".png");
        assert(resolved.has_value());
        stagedPath = resolved->localPath;
        assert(std::filesystem::exists(stagedPath));
        assert(resolved->isTempFile);
        const auto uri = makeFileUri(stagedPath);
        assert(uri.starts_with("file:///"));
    }
    assert(!std::filesystem::exists(stagedPath));
}

void testNtStoreMediaIndexAndSnapshots() {
    auto& store = NtStore::instance();
    store.reset();

    store.setSelfAccount(123456789, "u_self_uid", "CloverBot", true);
    assert(store.isOnline());
    assert(store.getSelfAccount().uin == 123456789);
    assert(store.getUin("u_self_uid") == 123456789);
    assert(store.getUid(123456789) == "u_self_uid");

    store.recordUidUin("u_alice", 100001);
    store.recordUidUin("u_admin", 100002);

    const auto id1 = store.internMessage(2, "987654", 987654, "7400000001", 8801, 42, 100001, "u_alice", 1700000000);
    const auto id2 = store.internMessage(2, "987654", 987654, "7400000001", 8801, 42, 100001, "u_alice", 1700000000);
    assert(id1 == id2 && id1 >= 1000000);

    store.reset();
    store.setSelfAccount(123456789, "u_self_uid", "CloverBot", true);
    store.recordUidUin("u_alice", 100001);
    store.recordUidUin("u_admin", 100002);
    const auto idAfterReset =
            store.internMessage(2, "987654", 987654, "7400000001", 8801, 42, 100001, "u_alice", 1700000000);
    assert(idAfterReset == id1);

    store.recordMediaElement(StoredMediaElement{
            .chatType    = 2,
            .peerUid     = "987654",
            .msgId       = "7400000001",
            .elementId   = "7400000002",
            .elementType = 2,
            .fileUuid    = "uuid_img_abc",
            .fileName    = "900150983cd24fb0d6963f7d28e17f72.jpg",
            .md5         = "900150983cd24fb0d6963f7d28e17f72",
            .fileSize    = 4096,
            .width       = 800,
            .height      = 600,
    });
    assert(store.lookupMediaElement("uuid_img_abc").has_value());
    assert(store.lookupMediaElement("900150983CD24FB0D6963F7D28E17F72").has_value());
    assert(store.lookupMediaElement("900150983cd24fb0d6963f7d28e17f72.jpg").has_value());
    store.updateMediaElementPath("7400000001", "7400000002", "/tmp/downloaded_real.jpg");
    const auto updatedMedia = store.lookupMediaElement("uuid_img_abc");
    assert(updatedMedia.has_value() && updatedMedia->sourcePath == "/tmp/downloaded_real.jpg");

    const auto firstSnap = store.upsertGroupMemberSnapshot(987654,
                                                           Nt::GroupMemberInfo{
                                                                   .groupId      = 987654,
                                                                   .uin          = 100001,
                                                                   .uid          = "u_alice",
                                                                   .card         = "OldCard",
                                                                   .role         = "member",
                                                                   .specialTitle = "Newbie",
                                                           });
    assert(!firstSnap.has_value());
    const auto prevSnap = store.upsertGroupMemberSnapshot(987654,
                                                          Nt::GroupMemberInfo{
                                                                  .groupId      = 987654,
                                                                  .uin          = 100001,
                                                                  .uid          = "u_alice",
                                                                  .card         = "NewCard",
                                                                  .role         = "admin",
                                                                  .specialTitle = "Veteran",
                                                          });
    assert(prevSnap.has_value() && prevSnap->card == "OldCard" && prevSnap->role == "member");

    const std::vector<std::tuple<std::string, std::int32_t, std::int64_t>> likes1 = {{"66", 1, 1}};
    const auto firstDiffs = store.updateMessageEmojiLikes("7400000001", likes1);
    assert(firstDiffs.size() == 1 && firstDiffs[0].emojiId == "66" && firstDiffs[0].added && firstDiffs[0].count == 1);
    const std::vector<std::tuple<std::string, std::int32_t, std::int64_t>> likes2 = {{"128077", 2, 1}};
    const auto nextDiffs = store.updateMessageEmojiLikes("7400000001", likes2);
    assert(nextDiffs.size() == 2);

    store.upsertDoubtFriendRequest(Nt::FriendRequestInfo{.flag = "doubt:u_1:100", .initiatorUid = "u_1"});
    assert(store.listDoubtFriendRequests().size() == 1);
    store.setRecentPinnedState(2, "987654", false);
    assert(store.getRecentPinnedState(2, "987654") == false);
    store.setGuildSelfTinyId("1441152180000001");
    assert(store.getGuildSelfTinyId() == "1441152180000001");

    store.recordForwardResId("resid_multi_99", id1);
    const auto fwdRef = store.lookupMessageByForwardResId("resid_multi_99");
    assert(fwdRef.has_value() && fwdRef->msgId == "7400000001" && fwdRef->groupId == 987654);

    store.upsertGroup(Nt::GroupInfo{
            .groupId        = 987654,
            .groupCode      = "987654",
            .groupName      = "Clover Test Group",
            .memberCount    = 42,
            .maxMemberCount = 500,
            .ownerUin       = 100002,
            .description    = "Original Memo",
    });
    store.upsertGroup(Nt::GroupInfo{
            .groupId     = 987654,
            .groupCode   = "987654",
            .groupName   = "Clover Renamed Group",
            .memberCount = 43,
    });
    const auto cachedGrp = store.getGroup(987654);
    assert(cachedGrp.has_value());
    assert(cachedGrp->groupName == "Clover Renamed Group" && cachedGrp->description == "Original Memo" &&
           cachedGrp->ownerUin == 100002);

    std::vector<std::uint8_t> bigPayload(150000);
    for (std::size_t i = 0; i < bigPayload.size(); ++i) {
        bigPayload[i] = static_cast<std::uint8_t>((i * 131u + 17u) & 0xFFu);
    }
    auto resBig = resolveMediaResource("base64://" + base64Encode(bigPayload), "bin");
    assert(resBig.has_value());
    assert(resBig->fileSize == static_cast<std::int64_t>(bigPayload.size()));
    assert(resBig->md5Hex == md5Hex(bigPayload));
    assert(resBig->sha1Hex == sha1Hex(bigPayload));
}

void testMessageBuilderAndDomainServices() {
    auto       msg  = Nt::MessageBuilder{}
                              .reply(42)
                              .at(100001, "Alice")
                              .text(" Hello CloverNT! ")
                              .face(14)
                              .image("file:///tmp/demo.png", "[Demo]")
                              .dice(6);
    const auto segs = msg.segments();
    assert(segs.size() == 6);

    std::vector nodes = {
            Nt::ForwardNode{
                    .senderUin  = 100001,
                    .senderName = "Alice",
                    .timestamp  = 1700000000,
                    .segments   = Nt::MessageBuilder{}.text("Node 1").build(),
            },
            Nt::ForwardNode{
                    .messageId = 42,
            },
    };
    const auto jsonStr  = Nt::encodeForwardNodesJson(nodes);
    const auto unpacked = Nt::decodeForwardNodesJson(jsonStr);
    assert(unpacked.size() == 2);

    const auto& c = Nt::client();
    (void) c.auth();
    (void) c.ticket();
    (void) c.msg();
    (void) c.richMedia();
    (void) c.group();
    (void) c.friends();
    (void) c.file();
    (void) c.user();
    (void) c.profile();
    (void) c.onlineStatus();
    (void) c.recent();
    (void) c.avatar();
    (void) c.emoji();
    (void) c.search();
    (void) c.collection();
    (void) c.album();
    (void) c.fileAssistant();
    (void) c.flashTransfer();
    (void) c.setting();
    (void) c.storage();
    (void) c.robot();
    (void) c.guild();
    (void) c.system();

    static_assert(std::tuple_size_v<Event::Events::All> >= 44);
    static_assert(Reflect::ReflectedAggregate<Event::MessageEvent>);
    static_assert(Reflect::ReflectedAggregate<Nt::MessageRecord>);
    static_assert(Reflect::ReflectedAggregate<Nt::MessageSegment>);
}

void testEmbeddedMultiForwardExtractionAndRemapping() {
    const nlohmann::json origArk = {
            {"app", "com.tencent.multimsg"},
            {"desc", "[聊天记录]"},
            {"extra", nlohmann::json{{"filename", "1234567890123456789"}, {"tsum", 4}}.dump()},
            {"meta",
             {{"detail",
               {
                       {"news", nlohmann::json::array({{{"text", "Singl*: /getProtobuf"}}})},
                       {"resid", "res_orig_466958053"},
                       {"source", "群聊的聊天记录"},
                       {"summary", "查看4条转发消息"},
                       {"uniseq", "1234567890123456789"},
               }}}},
            {"prompt", "[聊天记录]"},
            {"ver", "0.0.0.5"},
            {"view", "contact"},
    };
    const auto arkStr  = origArk.dump();
    const auto arkZlib = makeStoredZlib(std::span{reinterpret_cast<const std::uint8_t*>(arkStr.data()), arkStr.size()});
    std::vector<std::uint8_t> compressedLaData;
    compressedLaData.reserve(arkZlib.size() + 1);
    compressedLaData.push_back(0x01u);
    compressedLaData.insert(compressedLaData.end(), arkZlib.begin(), arkZlib.end());

    ProtoWriter la;
    la.writeBytes(1, compressedLaData);
    ProtoWriter elemLa;
    elemLa.writeMessage(51, la);

    ProtoWriter genFlags;
    genFlags.writeVarint(6, 1u);
    genFlags.writeString(7, "res_orig_466958053");
    ProtoWriter elemGf;
    elemGf.writeMessage(37, genFlags);

    ProtoWriter extraInfo;
    extraInfo.writeString(1, "Singl&");
    ProtoWriter elemEi;
    elemEi.writeMessage(16, extraInfo);

    ProtoWriter rt;
    rt.writeMessage(2, elemLa);
    rt.writeMessage(2, elemGf);
    rt.writeMessage(2, elemEi);

    ProtoWriter wireBody;
    wireBody.writeMessage(1, rt);

    const auto extracted = PacketFallback::extractEmbeddedMultiForwardFromMsgBody(wireBody.bytes());
    assert(extracted.has_value());
    assert(!extracted->isXml);
    assert(extracted->resId == "res_orig_466958053");

    constexpr std::string_view kRemapUniseq = "7777777777777777777";
    const auto rewrittenBody = PacketFallback::rewriteEmbeddedMultiForwardMsgBody(*extracted, kRemapUniseq);
    assert(!rewrittenBody.empty());

    const auto rewrittenRt = ProtoReader::findBytes(rewrittenBody, 1);
    assert(rewrittenRt.has_value());
    const auto rewrittenElems = ProtoReader::findAllBytes(*rewrittenRt, 2);
    assert(rewrittenElems.size() == 1); // GeneralFlags & ExtraInfo stripped cleanly
    const auto rewrittenLa = ProtoReader::findBytes(rewrittenElems.front(), 51);
    assert(rewrittenLa.has_value());
    const auto rewrittenLaData = ProtoReader::findBytes(*rewrittenLa, 1);
    assert(rewrittenLaData.has_value() && rewrittenLaData->size() > 2 && (*rewrittenLaData)[0] == 0x00u);
    const std::string rewrittenJsonStr{reinterpret_cast<const char*>(rewrittenLaData->data() + 1),
                                       rewrittenLaData->size() - 1};
    const auto        rewrittenJson = nlohmann::json::parse(rewrittenJsonStr);
    assert(rewrittenJson["meta"]["detail"]["resid"] == "res_orig_466958053");
    assert(rewrittenJson["meta"]["detail"]["uniseq"] == kRemapUniseq);
    assert(rewrittenJson["meta"]["detail"]["summary"] == "查看4条转发消息");
    const auto rewrittenExtra = nlohmann::json::parse(rewrittenJson["extra"].get<std::string>());
    assert(rewrittenExtra["filename"] == kRemapUniseq);
    assert(rewrittenExtra["tsum"] == 4);

    // CommonElem service_type = 20 variant
    ProtoWriter ce20;
    ce20.writeVarint(1, 20u);
    ce20.writeMessage(2, la);
    ProtoWriter elemCe20;
    elemCe20.writeMessage(53, ce20);
    ProtoWriter rtCe20;
    rtCe20.writeMessage(2, elemCe20);
    ProtoWriter bodyCe20;
    bodyCe20.writeMessage(1, rtCe20);
    const auto extractedCe20 = PacketFallback::extractEmbeddedMultiForwardFromMsgBody(bodyCe20.bytes());
    assert(extractedCe20.has_value() && extractedCe20->resId == "res_orig_466958053");

    // Legacy XML service_id = 35 variant
    const std::string legacyXml =
            R"(<?xml version="1.0" encoding="utf-8"?><msg serviceID="35" m_resid="res_xml_99" m_fileName="MultiMsg"><item layout="1"/></msg>)";
    std::vector<std::uint8_t> xmlData = {0x00u};
    xmlData.insert(xmlData.end(), legacyXml.begin(), legacyXml.end());
    ProtoWriter rm35;
    rm35.writeBytes(1, xmlData);
    rm35.writeVarint(2, 35u);
    ProtoWriter elemRm35;
    elemRm35.writeMessage(12, rm35);
    ProtoWriter rtRm35;
    rtRm35.writeMessage(2, elemRm35);
    ProtoWriter bodyRm35;
    bodyRm35.writeMessage(1, rtRm35);
    const auto extractedXml = PacketFallback::extractEmbeddedMultiForwardFromMsgBody(bodyRm35.bytes());
    assert(extractedXml.has_value() && extractedXml->isXml && extractedXml->resId == "res_xml_99");
    const auto rewrittenXmlBody =
            PacketFallback::rewriteEmbeddedMultiForwardMsgBody(*extractedXml, "8888888888888888888");
    const auto reExtractedXml = PacketFallback::extractEmbeddedMultiForwardFromMsgBody(rewrittenXmlBody);
    assert(reExtractedXml.has_value() && reExtractedXml->xmlContent.contains("m_fileName=\"8888888888888888888\""));

    // PbMultiMsgTransmit remapping & deduplication
    ProtoWriter fakeMsgNewRoot;
    fakeMsgNewRoot.writeString(1, "msg_root_payload");
    ProtoWriter fakeMsgNewChildA;
    fakeMsgNewChildA.writeString(1, "msg_child_a_payload");
    ProtoWriter fakeMsgNewChildB;
    fakeMsgNewChildB.writeString(1, "msg_child_b_payload");

    ProtoWriter itemRoot;
    itemRoot.writeString(1, "MultiMsg");
    itemRoot.writeMessage(2, fakeMsgNewRoot);
    ProtoWriter itemChildA;
    itemChildA.writeString(1, "1111111111111111111");
    itemChildA.writeMessage(2, fakeMsgNewChildA);
    ProtoWriter itemChildB;
    itemChildB.writeString(1, "2222222222222222222");
    itemChildB.writeMessage(2, fakeMsgNewChildB);

    ProtoWriter transmit;
    transmit.writeMessage(2, itemRoot);
    transmit.writeMessage(2, itemChildA);
    transmit.writeMessage(2, itemChildB);

    std::vector<std::vector<std::uint8_t>> descendantItems;
    descendantItems.push_back(itemChildA.bytes()); // pre-existing item to verify deduplication
    const bool ok = PacketFallback::remapFetchedMultiMsgTransmit(transmit.bytes(), kRemapUniseq, descendantItems);
    assert(ok);
    assert(descendantItems.size() == 3);
    assert(ProtoReader::findString(descendantItems[0], 1) == "1111111111111111111");
    assert(ProtoReader::findString(descendantItems[1], 1) == kRemapUniseq);
    assert(ProtoReader::findString(descendantItems[2], 1) == "2222222222222222222");

    auto makeXmlForwardBody = [](const std::string_view targetFileName) -> std::vector<std::uint8_t> {
        const std::string xml = "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>"
                                "<msg serviceID=\"35\" templateID=\"1\" action=\"viewMultiMsg\" brief=\"[聊天记录]\" "
                                "m_fileName=\"" +
                                std::string{targetFileName} + "\" m_resid=\"\" tSum=\"2\" flag=\"3\"><item layout=\"1\"/></msg>";
        std::vector<std::uint8_t> prefixed = {0x00u};
        prefixed.insert(prefixed.end(), xml.begin(), xml.end());
        ProtoWriter rm;
        rm.writeBytes(1, prefixed);
        rm.writeVarint(2, 35u);
        ProtoWriter el;
        el.writeMessage(12, rm);
        ProtoWriter rich;
        rich.writeMessage(2, el);
        ProtoWriter body;
        body.writeMessage(1, rich);
        return std::move(body).finish();
    };

    auto makeTextBody = [](const std::string_view str) -> std::vector<std::uint8_t> {
        return PacketFallback::encodeDegradedMultiForwardTextMsgBody(str);
    };

    auto extractFirstTextStr = [](const std::span<const std::uint8_t> bodyBytes) -> std::string {
        const auto rtOpt = ProtoReader::findBytes(bodyBytes, 1);
        assert(rtOpt.has_value());
        const auto elems = ProtoReader::findAllBytes(*rtOpt, 2);
        assert(!elems.empty());
        const auto txtOpt = ProtoReader::findBytes(elems.front(), 1);
        assert(txtOpt.has_value());
        return ProtoReader::findString(*txtOpt, 1).value_or("");
    };

    auto makeSingleMsg = [](const std::uint64_t uin, const std::uint64_t seq, const std::span<const std::uint8_t> body) {
        ProtoWriter rh;
        rh.writeVarint(1, uin);
        ProtoWriter ch;
        ch.writeVarint(1, 82u);
        ch.writeVarint(5, seq);
        ProtoWriter msg;
        msg.writeMessage(1, rh);
        msg.writeMessage(2, ch);
        msg.writeBytes(3, body);
        return std::move(msg).finish();
    };

    const auto nestedNoResXmlBody = makeXmlForwardBody("3249869419166130598");
    const auto nestedNoResExtract = PacketFallback::extractEmbeddedMultiForwardFromMsgBody(nestedNoResXmlBody);
    assert(nestedNoResExtract.has_value());
    assert(nestedNoResExtract->isXml);
    assert(nestedNoResExtract->resId.empty());
    assert(nestedNoResExtract->fileName == "3249869419166130598");

    ProtoWriter msgNewDepth1;
    msgNewDepth1.writeBytes(1, makeSingleMsg(10001, 1, makeXmlForwardBody("item_depth2")));

    ProtoWriter msgNewDepth2;
    msgNewDepth2.writeBytes(1, makeSingleMsg(10002, 2, makeXmlForwardBody("item_depth3")));

    ProtoWriter msgNewDepth3;
    msgNewDepth3.writeBytes(1, makeSingleMsg(10003, 30, makeTextBody("window4_normal_msg")));
    msgNewDepth3.writeBytes(1, makeSingleMsg(10004, 31, makeXmlForwardBody("item_depth4_unopenable")));

    ProtoWriter msgNewDepth4;
    msgNewDepth4.writeBytes(1, makeSingleMsg(10005, 4, makeXmlForwardBody("item_depth5_unopenable")));

    ProtoWriter msgNewDepth5;
    msgNewDepth5.writeBytes(1, makeSingleMsg(10006, 5, makeTextBody("deep_leaf_payload")));

    auto makeTransmitItem = [](const std::string_view name, const ProtoWriter& msgNew) {
        ProtoWriter it;
        it.writeString(1, name);
        it.writeMessage(2, msgNew);
        return it;
    };

    ProtoWriter deepTransmit;
    deepTransmit.writeMessage(2, makeTransmitItem("MultiMsg", msgNewDepth1));
    deepTransmit.writeMessage(2, makeTransmitItem("item_depth2", msgNewDepth2));
    deepTransmit.writeMessage(2, makeTransmitItem("item_depth3", msgNewDepth3));
    deepTransmit.writeMessage(2, makeTransmitItem("item_depth4_unopenable", msgNewDepth4));
    deepTransmit.writeMessage(2, makeTransmitItem("item_depth5_unopenable", msgNewDepth5));

    std::vector<std::vector<std::uint8_t>> clampedItems;
    const bool clampedOk =
            PacketFallback::remapFetchedMultiMsgTransmit(deepTransmit.bytes(), "remap_depth1", clampedItems, 1);
    assert(clampedOk);
    assert(clampedItems.size() == 3);

    std::map<std::string, std::vector<std::uint8_t>> byItemName;
    for (const auto& itemBytes: clampedItems) {
        const auto fname = ProtoReader::findString(itemBytes, 1).value_or("");
        const auto newPb = ProtoReader::findBytes(itemBytes, 2);
        assert(!fname.empty() && newPb.has_value());
        byItemName.emplace(fname, std::vector<std::uint8_t>{newPb->begin(), newPb->end()});
    }
    assert(byItemName.contains("remap_depth1"));
    assert(byItemName.contains("item_depth2"));
    assert(byItemName.contains("item_depth3"));
    assert(!byItemName.contains("item_depth4_unopenable"));
    assert(!byItemName.contains("item_depth5_unopenable"));

    const auto d1Msgs = ProtoReader::findAllBytes(byItemName["remap_depth1"], 1);
    assert(d1Msgs.size() == 1);
    assert(PacketFallback::extractEmbeddedMultiForwardFromMsgBody(*ProtoReader::findBytes(d1Msgs[0], 3)).has_value());

    const auto d2Msgs = ProtoReader::findAllBytes(byItemName["item_depth2"], 1);
    assert(d2Msgs.size() == 1);
    assert(PacketFallback::extractEmbeddedMultiForwardFromMsgBody(*ProtoReader::findBytes(d2Msgs[0], 3)).has_value());

    const auto d3Msgs = ProtoReader::findAllBytes(byItemName["item_depth3"], 1);
    assert(d3Msgs.size() == 2);
    assert(extractFirstTextStr(*ProtoReader::findBytes(d3Msgs[0], 3)) == "window4_normal_msg");

    const auto degradedHead1 = ProtoReader::findBytes(d3Msgs[1], 1);
    const auto degradedHead2 = ProtoReader::findBytes(d3Msgs[1], 2);
    const auto degradedBody3 = ProtoReader::findBytes(d3Msgs[1], 3);
    assert(degradedHead1.has_value() && ProtoReader::findVarint(*degradedHead1, 1) == 10004u);
    assert(degradedHead2.has_value() && ProtoReader::findVarint(*degradedHead2, 5) == 31u);
    assert(degradedBody3.has_value());
    assert(!PacketFallback::extractEmbeddedMultiForwardFromMsgBody(*degradedBody3).has_value());
    assert(extractFirstTextStr(*degradedBody3) == PacketFallback::kDegradedMultiForwardMsgText);

    std::vector<std::vector<std::uint8_t>> rejectedItems;
    assert(!PacketFallback::remapFetchedMultiMsgTransmit(deepTransmit.bytes(), "remap_too_deep", rejectedItems, 4));
    assert(rejectedItems.empty());
}

void testVasProtocolCodecsAndHelpers() {
    static_assert(Reflect::ReflectedAggregate<Nt::UserVasInfo>);
    static_assert(Reflect::ReflectedAggregate<Nt::VasVipUserData>);
    static_assert(Reflect::ReflectedAggregate<Nt::MessageVasInfo>);
    static_assert(Reflect::ReflectedAggregate<Nt::MessageRecord>);
    static_assert(Reflect::ReflectedAggregate<Event::MessageEvent>);
    static_assert(Reflect::ReflectedAggregate<Event::VasProfileChangedEvent>);
    static_assert(Reflect::ReflectedAggregate<Event::VasVipDataChangedEvent>);
    static_assert(Reflect::ReflectedAggregate<Event::VasMaterialChangedEvent>);
    static_assert(Reflect::ReflectedAggregate<Event::VasThemeChangedEvent>);
    static_assert(Reflect::ReflectedAggregate<Event::VasGroupQuotaChangedEvent>);
    static_assert(Reflect::ReflectedAggregate<Event::GuildAvatarPendantsUpdatedEvent>);

    assert(PacketFallback::buildAvatarPendantPreviewUrl(0).empty());
    assert(PacketFallback::buildAvatarPendantPreviewUrl(5) ==
           "https://gxh.vip.qq.com/qqshow/admindata/comdata/vipFaceAddon_5/aio_50.png");
    assert(PacketFallback::buildAvatarPendantPreviewUrl(45678) ==
           "https://gxh.vip.qq.com/qqshow/admindata/comdata/vipFaceAddon_45678/aio_50.png");

    assert(PacketFallback::normalizeScUpdateMaterialUrl("https://gxh.material.qq.com/").empty());
    assert(PacketFallback::normalizeScUpdateMaterialUrl("http://gxh.vip.qq.com/qqshow/item.zip") ==
           "https://gxh.vip.qq.com/qqshow/item.zip");

    const auto [stdBid, stdScid] = PacketFallback::buildNameplateScid(1024, false, true);
    assert(stdBid == 34 && stdScid == "namePlate.1024.avif.zip");

    const auto [newBid, newScid] = PacketFallback::buildNameplateScid(20713, false, false);
    assert(newBid == 34 && newScid == "newStandard202503.namePlate.20713.zip");

    const auto [diyBid, diyScid] = PacketFallback::buildNameplateScid(88, true, true);
    assert(diyBid == 56 && diyScid == "qqcustomnameplate.88.zip");

    assert(PacketFallback::buildGuildFullAvatarPendantUrl("abc/123.png") ==
           "https://downv6.qq.com/innovate/guild/avatarPendant/abc/123.png");
    assert(PacketFallback::buildGuildFullAvatarPendantUrl("https://cdn.example.com/p.png") ==
           "https://cdn.example.com/p.png");

    constexpr std::array reqUins = {std::int64_t{123456789}};
    const auto       fe1Req  = PacketFallback::encodeVasProfile0xfe1ByUinReq(reqUins);
    assert(ProtoReader::findVarint(fe1Req, 1) == 123456789ULL);
    const auto reqParams = ProtoReader::findBytes(fe1Req, 3);
    assert(reqParams.has_value());
    std::size_t keyCount = 0;
    for (const auto& f: ProtoReader::parseAll(*reqParams)) {
        if (f.fieldNumber == 1 && f.wireType == WireType::Varint) {
            ++keyCount;
        }
    }
    assert(keyCount == 21);

    auto addNumEntry = [](ProtoWriter& bizMap, const std::uint32_t k, const std::uint64_t v) {
        ProtoWriter e;
        e.writeVarint(1, k).writeVarint(2, v);
        bizMap.writeMessage(1, e);
    };
    auto addStrEntry = [](ProtoWriter& bizMap, const std::uint32_t k, const std::span<const std::uint8_t> v) {
        ProtoWriter e;
        e.writeVarint(1, k).writeBytes(2, v);
        bizMap.writeMessage(2, e);
    };

    ProtoWriter bizMap;
    addNumEntry(bizMap, 27025u, 998877u);                   // pendantId
    addNumEntry(bizMap, 27235u, 42u);                       // pendantDiyId
    addNumEntry(bizMap, 27238u, 314u);                      // faceId
    addNumEntry(bizMap, 27201u, (3ULL << 16) | 0x3412ULL);  // vipFont = 0x1234 (4660), vipFontType = 3
    addNumEntry(bizMap, 40530u, 7u);                        // magicFont
    addNumEntry(bizMap, 27254u, 2001u);                     // fontEffect
    addNumEntry(bizMap, 41756u, 0x103u);                    // vip + yearVip + svip
    addNumEntry(bizMap, 41757u, 1ULL << 7);                 // bit 7 -> vipLevel = 9
    addNumEntry(bizMap, 42241u, 1u);                        // bigClub = true
    addNumEntry(bizMap, 42240u, 6u);                        // bigClubLevel = 6
    addNumEntry(bizMap, 42344u, 258u);                      // nameplateVipType
    addNumEntry(bizMap, 42354u, 1u);                        // grayNameplateFlag
    addNumEntry(bizMap, 47192u, 6677u);                     // vipNameColorId
    addNumEntry(bizMap, 27225u, 5001u);                     // gameNameplateId
    addNumEntry(bizMap, 42121u, 1u);                        // gameIconShowFlag

    const std::vector<std::uint8_t> jce27375 = {
            0x11, 0x03, 0x09,                   // tag 1, Int2 = 777
            0x20, 55,                           // tag 2, Int1 = 55
            0x32, 0x00, 0x00, 0x22, 0xB8,       // tag 3, Int4 = 8888
            0x40, 1,                            // tag 4, Int1 = 1
            0x59, 0x00, 2,                      // tag 5, List, count (tag 0 Int1) = 2
            0x01, 0x03, 0xE9,                   // elem 0: tag 0 Int2 = 1001
            0x01, 0x03, 0xEA,                   // elem 1: tag 0 Int2 = 1002
            0x60, 9,                            // tag 6, Int1 = 9
    };
    addStrEntry(bizMap, 27375u, jce27375);

    std::vector<std::uint8_t> jce107 = {0x3A, 0x26, 14};
    const std::string_view    jump   = "https://qq.com";
    jce107.insert(jce107.end(), jump.begin(), jump.end());
    jce107.insert(jce107.end(), {0x39, 0x00, 0x01, 0x0A, 0x10, 12, 0x40, 5, 0x66, 22});
    const std::string_view icon = "https://i.qq.com/a.png";
    jce107.insert(jce107.end(), icon.begin(), icon.end());
    jce107.insert(jce107.end(), {0x90, 1, 0x0B, 0x0B});
    addStrEntry(bizMap, 107u, jce107);

    ProtoWriter profEntry;
    profEntry.writeString(1, "u_vas_test").writeMessage(2, bizMap).writeVarint(3, 123456789ULL);
    ProtoWriter fe1Rsp;
    fe1Rsp.writeMessage(1, profEntry);

    const auto decodedVas = PacketFallback::decodeVasProfile0xfe1Rsp(fe1Rsp.bytes());
    assert(decodedVas.size() == 1);
    const auto& v = decodedVas[0];
    assert(v.uin == 123456789LL && v.uid == "u_vas_test");
    assert(v.pendantId == 998877LL && v.pendantDiyId == 42 && v.faceId == 314);
    assert(v.vipFont == 0x1234 && v.vipFontType == 3 && v.magicFont == 7 && v.fontEffect == 2001);
    assert(v.vipFlag && v.yearVipFlag && v.svipFlag && v.vipLevel == 9);
    assert(v.bigClub && v.bigClubLevel == 6 && v.nameplateVipType == 258 && v.grayNameplateFlag == 1);
    assert(v.vipNameColorId == 6677LL);
    assert(v.extendNameplateId == 777 && v.diyFontId == 55 && v.vipStartFlag == 1 && v.vipDataFlag == 9);
    assert(v.gameInfo.gameCardId == 8888LL && v.gameInfo.gameNameplateId == 5001LL && v.gameInfo.gameIconShowFlag);
    assert((v.diyNameplateIds == std::vector<std::int32_t>{1001, 1002}));
    assert(v.privilegeIcon.jumpUrl == "https://qq.com");
    assert(v.privilegeIcon.openIconList.size() == 1);
    assert(v.privilegeIcon.openIconList[0].type == 12 && v.privilegeIcon.openIconList[0].level == 5);
    assert(v.privilegeIcon.openIconList[0].isOfficial && v.privilegeIcon.openIconList[0].iconUrl == icon);

    ProtoWriter sp;
    sp.writeVarint(1, 1u).writeVarint(2, 9001u).writeVarint(5, 333u);
    ProtoWriter np;
    np.writeVarint(1, 77u).writeVarint(2, 2u).writeVarint(5, 9u).writeVarint(6, 1u).writeVarint(8, 12u);
    const std::array<std::uint8_t, 3> packedLetters = {65u, 66u, 67u};
    np.writeBytes(7, packedLetters);
    ProtoWriter cn;
    cn.writeVarint(1, 512u).writeVarint(2, 0u);
    ProtoWriter ud;
    ud.writeMessage(1, sp).writeMessage(2, np).writeMessage(6, cn).writeVarint(9, 0xFFu).writeVarint(10, 44u);
    ProtoWriter vipRes;
    vipRes.writeVarint(1, 123456789ULL).writeMessage(2, ud);
    ProtoWriter vipRsp;
    vipRsp.writeMessage(1, vipRes);

    const auto vipList = PacketFallback::decodeVipDataSsoGetUserDataRsp(vipRsp.bytes());
    assert(vipList.size() == 1);
    assert(vipList[0].uin == 123456789LL && vipList[0].vipBitflag == 0xFF && vipList[0].faceMaskId == 44);
    assert(vipList[0].splendid.isSplendidFace && vipList[0].splendid.faceItemId == 333);
    assert(vipList[0].nameplate.itemId == 77 && vipList[0].nameplate.fgId == 12);
    assert((vipList[0].nameplate.content == std::vector<std::int32_t>{65, 66, 67}));
    assert(vipList[0].colourNick.itemId == 512 && !vipList[0].colourNick.isClose);

    const std::array<Nt::VasMaterialQueryItem, 1> scQueries = {
            Nt::VasMaterialQueryItem{.bid = 4, .scid = "pendant.157045.other.avif.zip", .curVersion = {}},
    };
    const auto scReq = PacketFallback::encodeScUpdateUrlQueryReq(scQueries, 123456789LL, "9.9.26");
    assert(ProtoReader::findVarint(scReq, 1) == 2u);
    const auto scComm = ProtoReader::findBytes(scReq, 2);
    assert(scComm.has_value());
    assert(ProtoReader::findVarint(*scComm, 1) == 109u);
    assert(ProtoReader::findVarint(*scComm, 8) == 123456789ULL);
    assert(ProtoReader::findVarint(*scComm, 9) == 1u);
    const auto scReq2 = ProtoReader::findBytes(scReq, 4);
    assert(scReq2.has_value());
    assert(ProtoReader::findVarint(*scReq2, 2) == 1u);

    ProtoWriter scItemOk;
    scItemOk.writeVarint(1, 4u)
            .writeString(2, "pendant.157045.other.avif.zip")
            .writeString(3, "v2")
            .writeString(8, "http://gxh.material.qq.com/pendant/157045/other.avif.zip")
            .writeVarint(9, 4096u)
            .writeVarint(11, 0u);
    ProtoWriter scItemBare;
    scItemBare.writeVarint(1, 4u)
            .writeString(2, "pendant.157045.other.zip")
            .writeString(8, "https://gxh.material.qq.com/")
            .writeVarint(11, 0u);
    ProtoWriter scItemMissing;
    scItemMissing.writeVarint(1, 4u)
            .writeString(2, "pendant.157045.static.png")
            .writeInt64(11, -20002);
    ProtoWriter scRsp2;
    scRsp2.writeMessage(2, scItemOk).writeMessage(2, scItemBare).writeMessage(2, scItemMissing);
    ProtoWriter scRsp;
    scRsp.writeVarint(1, 0u).writeMessage(6, scRsp2);

    const auto scDecoded = PacketFallback::decodeScUpdateUrlQueryRsp(scRsp.bytes());
    assert(scDecoded.size() == 3);
    assert(scDecoded[0].bid == 4 && scDecoded[0].scid == "pendant.157045.other.avif.zip");
    assert(scDecoded[0].url == "https://gxh.material.qq.com/pendant/157045/other.avif.zip" &&
           scDecoded[0].fileSize == 4096 && scDecoded[0].code == 0);
    assert(scDecoded[1].url.empty() && scDecoded[1].code == 0);
    assert(scDecoded[2].code == -20002);

    std::vector<std::uint8_t> syntheticAvis = {
            0x00, 0x00, 0x00, 0x14, 'f',  't',  'y',  'p',  'a',  'v',  'i',  's',  0x00, 0x00, 0x00, 0x00,
            'a',  'v',  'i',  'f',  0x00, 0x00, 0x00, 0x14, 'i',  's',  'p',  'e',  0x00, 0x00, 0x00, 0x00,
            0x00, 0x00, 0x01, 0x2C, 0x00, 0x00, 0x01, 0x2C,
    };
    const auto avisInfo = inspectImage(syntheticAvis);
    assert(avisInfo.valid && avisInfo.extension == "avif" && avisInfo.isAnimated);
    assert(avisInfo.width == 300 && avisInfo.height == 300);

    auto buildStoredZip = [](const std::string_view name, const std::span<const std::uint8_t> payload) {
        auto pushLe16 = [](std::vector<std::uint8_t>& out, const std::uint16_t v) {
            out.push_back(static_cast<std::uint8_t>(v & 0xFFu));
            out.push_back(static_cast<std::uint8_t>((v >> 8) & 0xFFu));
        };
        auto pushLe32 = [](std::vector<std::uint8_t>& out, const std::uint32_t v) {
            out.push_back(static_cast<std::uint8_t>(v & 0xFFu));
            out.push_back(static_cast<std::uint8_t>((v >> 8) & 0xFFu));
            out.push_back(static_cast<std::uint8_t>((v >> 16) & 0xFFu));
            out.push_back(static_cast<std::uint8_t>((v >> 24) & 0xFFu));
        };
        const auto                crc = crc32Checksum(payload);
        std::vector<std::uint8_t> z;
        pushLe32(z, 0x04034B50u);
        pushLe16(z, 20u);
        pushLe16(z, 0u);
        pushLe16(z, 0u);
        pushLe16(z, 0u);
        pushLe16(z, 0u);
        pushLe32(z, crc);
        pushLe32(z, static_cast<std::uint32_t>(payload.size()));
        pushLe32(z, static_cast<std::uint32_t>(payload.size()));
        pushLe16(z, static_cast<std::uint16_t>(name.size()));
        pushLe16(z, 0u);
        z.insert(z.end(), name.begin(), name.end());
        z.insert(z.end(), payload.begin(), payload.end());

        const auto cdOff = static_cast<std::uint32_t>(z.size());
        pushLe32(z, 0x02014B50u);
        pushLe16(z, 20u);
        pushLe16(z, 20u);
        pushLe16(z, 0u);
        pushLe16(z, 0u);
        pushLe16(z, 0u);
        pushLe16(z, 0u);
        pushLe32(z, crc);
        pushLe32(z, static_cast<std::uint32_t>(payload.size()));
        pushLe32(z, static_cast<std::uint32_t>(payload.size()));
        pushLe16(z, static_cast<std::uint16_t>(name.size()));
        pushLe16(z, 0u);
        pushLe16(z, 0u);
        pushLe16(z, 0u);
        pushLe16(z, 0u);
        pushLe32(z, 0u);
        pushLe32(z, 0u);
        z.insert(z.end(), name.begin(), name.end());
        const auto cdSize = static_cast<std::uint32_t>(z.size()) - cdOff;

        pushLe32(z, 0x06054B50u);
        pushLe16(z, 0u);
        pushLe16(z, 0u);
        pushLe16(z, 1u);
        pushLe16(z, 1u);
        pushLe32(z, cdSize);
        pushLe32(z, cdOff);
        pushLe16(z, 0u);
        return z;
    };

    const auto avifZip     = buildStoredZip("special-avif-image.avif", syntheticAvis);
    const auto exAvif      = PacketFallback::extractAvatarPendantImageFromArchive(avifZip);
    assert(exAvif.has_value() && exAvif->extension == "avif" && exAvif->data == syntheticAvis);

    const auto samplePng   = buildSyntheticQrPng();
    const auto innerPngZip = buildStoredZip("1.png", samplePng);
    const auto outerPngZip = buildStoredZip("special_shape_aio_file.zip", innerPngZip);
    const auto exNestedPng = PacketFallback::extractAvatarPendantImageFromArchive(outerPngZip);
    assert(exNestedPng.has_value() && exNestedPng->extension == "png" && exNestedPng->data == samplePng);

    ProtoWriter grpDetail;
    grpDetail.writeVarint(30, 1700000001u)
            .writeString(32, "https://gxh.vip.qq.com/aio_skin.png")
            .writeString(35, "https://gxh.vip.qq.com/cover_skin.png");
    ProtoWriter rspGrp;
    rspGrp.writeVarint(1, 888999000ULL).writeVarint(2, 0u).writeMessage(3, grpDetail);
    ProtoWriter grpRsp;
    grpRsp.writeMessage(1, rspGrp);
    const auto skin = PacketFallback::decodeGroupSkinInfo0x88d_0Rsp(grpRsp.bytes(), 0);
    assert(skin.groupId == 888999000LL);
    assert(skin.aioSkinTimestamp == 1700000001LL && skin.aioSkinUrl == "https://gxh.vip.qq.com/aio_skin.png");
    assert(skin.coverSkinUrl == "https://gxh.vip.qq.com/cover_skin.png");

    assert(!PacketFallback::extractMessageVasInfoFromMsgBody(
                    PacketFallback::encodeDegradedMultiForwardTextMsgBody("hello"))
                    .has_value());

    ProtoWriter ef2;
    ef2.writeVarint(1, 305u); // bubbleId
    ProtoWriter pbr;
    pbr.writeVarint(15, (2ULL << 16) | 0x7856ULL) // fontId = 0x5678, magicFontType = 2
            .writeVarint(25, 19u)                 // pendantDiyInfoId
            .writeVarint(30, 88u)                 // avatarId
            .writeVarint(34, 2002u)               // fontEffectId
            .writeVarint(51, 2u)                  // msgVipType
            .writeVarint(52, 8u);                 // msgVipLevel
    ProtoWriter gf;
    gf.writeVarint(1, 11u).writeVarint(16, 2u).writeVarint(17, 998877ULL).writeMessage(19, pbr);
    ProtoWriter vasElem;
    vasElem.writeMessage(9, ef2).writeMessage(37, gf);
    ProtoWriter vasRt;
    vasRt.writeMessage(2, vasElem);
    ProtoWriter vasMsgBody;
    vasMsgBody.writeMessage(1, vasRt);

    const auto msgVas = PacketFallback::extractMessageVasInfoFromMsgBody(vasMsgBody.bytes());
    assert(msgVas.has_value());
    assert(msgVas->bubbleId == 305 && msgVas->bubbleDiyTextId == 11 && msgVas->subBubbleId == 2);
    assert(msgVas->pendantId == 998877LL && msgVas->pendantDiyInfoId == 19 && msgVas->avatarId == 88);
    assert(msgVas->fontId == 0x5678 && msgVas->magicFontType == 2 && msgVas->fontEffectId == 2002);
    assert(msgVas->msgVipType == 2 && msgVas->msgVipLevel == 8);

    assert(!Nt::client().vas().getUserVasInfo(12345).get().has_value());
    assert(!Nt::client().guild().getFullAvatarPendantUrl("a.png").get().has_value());
}

} // namespace

int main() {
    testProtoWireAndControlledFallbacks();
    testHashesMediaAndQrRenderer();
    testNtStoreMediaIndexAndSnapshots();
    testMessageBuilderAndDomainServices();
    testEmbeddedMultiForwardExtractionAndRemapping();
    testVasProtocolCodecsAndHelpers();
    std::println("[CloverNtProtocolTests] All protocol, media, store, snapshot, VAS, and domain service tests passed.");
    return 0;
}
