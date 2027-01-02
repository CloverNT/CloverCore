#include "TestHarness.hpp"

#include <CloverNT/API/Events/BuiltInEvents.hpp>
#include <CloverNT/API/Plugin/PluginManager.hpp>
#include <CloverNT/Core/Nt/Protocol/MediaInspector.hpp>
#include <CloverNT/Core/Nt/Protocol/OidbClient.hpp>
#include <CloverNT/Core/Nt/Protocol/OutboundMediaPrep.hpp>
#include <CloverNT/Core/Nt/Protocol/ProtoMessageCodec.hpp>
#include <CloverNT/Core/Nt/Protocol/ProtoWire.hpp>
#include <CloverNT/Core/Nt/Protocol/SsoPacketRpc.hpp>
#include <CloverNT/Core/Nt/Session/KernelCallbackCorrelator.hpp>
#include <CloverNT/Core/Nt/Store/NtStore.hpp>
#include <CloverNT/Core/Nt/Store/ResourceResolver.hpp>
#include <CloverNT/Core/Utils/Archive.hpp>
#include <CloverNT/Core/Utils/Compression.hpp>
#include <CloverNT/Core/Utils/IoPool.hpp>
#include <CloverNT/Nt/MessageBuilder.hpp>
#include <CloverNT/Nt/Segments.hpp>
#include <CloverNT/Nt/Services.hpp>
#include <CloverNT/Nt/Types.hpp>

#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <map>
#include <memory>
#include <print>
#include <span>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace CloverNT::Plugin {
auto PluginManager::currentPlugin() -> std::shared_ptr<Plugin> {
    return nullptr;
}
} // namespace CloverNT::Plugin

using namespace CloverNT;
using namespace CloverNT::Core::Nt;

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
    const auto crc = Crc32(std::span<const std::uint8_t>{png.data() + crcStart, png.size() - crcStart});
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
    CHECK(ProtoReader::findVarint(encoded, 1) == 42u);
    CHECK(ProtoReader::findString(encoded, 4) == "CloverNT Unified");

    const auto nestedBytes = ProtoReader::findBytes(encoded, 5);
    CHECK(nestedBytes.has_value());
    CHECK(ProtoReader::findString(*nestedBytes, 1) == "u_sender_123");
    CHECK(ProtoReader::findVarint(*nestedBytes, 2) == 10001u);
    CHECK(ProtoReader::findVarint(*nestedBytes, 3) == 1u);

    const auto titleBody = Protocol::EncodeSpecialTitle0x8fc_2Body(987654, "u_alice", "Architect", -1);
    CHECK(ProtoReader::findVarint(titleBody, 1) == 987654u);
    const auto titleMem = ProtoReader::findBytes(titleBody, 3);
    CHECK(titleMem.has_value());
    CHECK(ProtoReader::findString(*titleMem, 1) == "u_alice");
    CHECK(ProtoReader::findString(*titleMem, 5) == "Architect");
    CHECK(ProtoReader::findString(*titleMem, 7) == "Architect"); // uinName field 7

    const auto signBody  = Protocol::EncodeGroupSignIn0xeb7_1Body(123456789, 987654, "9.9.28-54395");
    const auto signInner = ProtoReader::findBytes(signBody, 2);
    CHECK(signInner.has_value());
    CHECK(ProtoReader::findString(*signInner, 1) == "123456789");
    CHECK(ProtoReader::findString(*signInner, 2) == "987654");
    CHECK(ProtoReader::findString(*signInner, 3) == "9.9.28-54395");

    const auto winSendClientInfo   = Protocol::EncodeLongMsgClientInfo(true);
    const auto linuxSendClientInfo = Protocol::EncodeLongMsgClientInfo(false);
    const auto winRecvClientInfo   = Protocol::EncodeLongMsgClientInfo(true, 2u);
    const auto linuxRecvClientInfo = Protocol::EncodeLongMsgClientInfo(false, 2u);
    CHECK(ProtoReader::findVarint(winSendClientInfo, 1) == 4u && ProtoReader::findVarint(winSendClientInfo, 3) == 3u);
    CHECK(ProtoReader::findVarint(linuxSendClientInfo, 1) == 4u &&
          ProtoReader::findVarint(linuxSendClientInfo, 3) == 7u);
    CHECK(ProtoReader::findVarint(winRecvClientInfo, 1) == 2u && ProtoReader::findVarint(winRecvClientInfo, 3) == 3u);
    CHECK(ProtoReader::findVarint(linuxRecvClientInfo, 1) == 2u &&
          ProtoReader::findVarint(linuxRecvClientInfo, 3) == 7u);

    const std::string sampleText = "CloverNT Unified Desktop & Headless Runtime"
                                   "Repeated text for LZ77 / Deflate check: CloverNT CloverNT CloverNT 1234567890.";
    const std::span   sampleSpan{reinterpret_cast<const std::uint8_t*>(sampleText.data()), sampleText.size()};

    const auto gz = GzipCompress(sampleSpan);
    CHECK(gz.size() > 18);
    const auto gunzipped = GzipDecompress(gz);
    CHECK(gunzipped.has_value());
    CHECK(gunzipped->size() == sampleSpan.size());
    CHECK(std::equal(gunzipped->begin(), gunzipped->end(), sampleSpan.begin()));

    const auto zlibBuf   = makeStoredZlib(sampleSpan);
    const auto unzlibbed = ZlibDecompress(zlibBuf);
    CHECK(unzlibbed.has_value());
    CHECK(std::equal(unzlibbed->begin(), unzlibbed->end(), sampleSpan.begin()));
}

void testHashesMediaAndQrRenderer() {
    constexpr std::string abc = "abc";
    const std::span       abcBytes{reinterpret_cast<const std::uint8_t*>(abc.data()), abc.size()};
    CHECK(Md5Hex(abcBytes) == "900150983cd24fb0d6963f7d28e17f72");
    CHECK(Sha1Hex(abcBytes) == "a9993e364706816aba3e25717850c26c9cd0d89d");

    const auto b64 = Base64Encode(abcBytes);
    CHECK(b64 == "YWJj");
    const auto b64Dec = Base64Decode(b64);
    CHECK(b64Dec.has_value() && b64Dec->size() == 3 && (*b64Dec)[0] == 'a' && (*b64Dec)[2] == 'c');

    CHECK(ComputeBkn("@012345678") > 0);

    const auto png = buildSyntheticQrPng();
    const auto img = InspectImage(png);
    CHECK(img.width == 4 && img.height == 4);
    CHECK(img.ntPicType == 1001);
    CHECK(img.extension == "png");
    CHECK(!img.isAnimated);

    const auto qrText = RenderPngQrToTerminal(png);
    CHECK(qrText.has_value() && !qrText->empty());

    const std::vector<std::uint8_t> gif     = {'G', 'I', 'F', '8', '9', 'a', 0x40, 0x01, 0xF0, 0x00, 0x00, 0x00, 0x00};
    const auto                      gifInfo = InspectImage(gif);
    CHECK(gifInfo.width == 320 && gifInfo.height == 240 && gifInfo.ntPicType == 2000 && gifInfo.isAnimated);

    std::vector<std::uint8_t> silk = {0x02, '#', '!', 'S', 'I', 'L', 'K', '_', 'V', '3'};
    for (int i = 0; i < 60; ++i) {
        silk.push_back(0x04);
        silk.push_back(0x00);
        silk.insert(silk.end(), {0xAA, 0xBB, 0xCC, 0xDD});
    }
    const auto silkInfo = InspectAudio(silk);
    CHECK(silkInfo.format == "silk" && silkInfo.durationSeconds >= 1);

    std::filesystem::path stagedPath;
    {
        auto resolved = ResolveMediaResource("base64://" + Base64Encode(png), ".png");
        CHECK(resolved.has_value());
        stagedPath = resolved->localPath;
        CHECK(std::filesystem::exists(stagedPath));
        CHECK(resolved->isTempFile);
        const auto uri = MakeFileUri(stagedPath);
        CHECK(uri.starts_with("file:///"));
    }
    CHECK(!std::filesystem::exists(stagedPath));

    const auto badDownload = DownloadHttpToFile("not-a-valid-url", stagedPath);
    CHECK(!badDownload.has_value() && badDownload.error().category == ErrorCategory::System);
    CHECK(!std::filesystem::exists(stagedPath));

    const auto badRequest = HttpRequestUtf8("not-a-valid-url");
    CHECK(!badRequest.has_value() && badRequest.error().category == ErrorCategory::System);
}

void testNtStoreMediaIndexAndSnapshots() {
    auto& store = NtStore::instance();
    store.reset();

    store.setSelfAccount(123456789, "u_self_uid", "CloverBot", true);
    CHECK(store.isOnline());
    CHECK(store.getSelfAccount().uin == 123456789);
    CHECK(store.getUin("u_self_uid") == 123456789);
    CHECK(store.getUid(123456789) == "u_self_uid");

    store.recordUidUin("u_alice", 100001);
    store.recordUidUin("u_admin", 100002);

    store.cacheMessage(CachedMessageMeta{
            .chatType  = 2,
            .peerUid   = "987654",
            .groupId   = 987654,
            .msgId     = "7400000001",
            .msgSeq    = 8801,
            .msgRandom = 42,
            .senderUin = 100001,
            .senderUid = "u_alice",
            .timestamp = 1700000000,
    });
    const auto byMsgId = store.lookupMessageByMsgId(2, "987654", "7400000001");
    CHECK(byMsgId.has_value() && byMsgId->msgSeq == 8801 && byMsgId->msgRandom == 42 && byMsgId->senderUin == 100001);
    const auto bySeq = store.lookupMessageBySeq(2, "987654", 8801);
    CHECK(bySeq.has_value() && bySeq->msgId == "7400000001" && bySeq->groupId == 987654);

    store.reset();
    CHECK(!store.lookupMessageByMsgId(2, "987654", "7400000001").has_value());
    CHECK(!store.lookupMessageBySeq(2, "987654", 8801).has_value());
    store.setSelfAccount(123456789, "u_self_uid", "CloverBot", true);
    store.recordUidUin("u_alice", 100001);
    store.recordUidUin("u_admin", 100002);
    store.cacheMessage(CachedMessageMeta{
            .chatType  = 2,
            .peerUid   = "987654",
            .groupId   = 987654,
            .msgId     = "7400000001",
            .msgSeq    = 8801,
            .msgRandom = 42,
            .senderUin = 100001,
            .senderUid = "u_alice",
            .timestamp = 1700000000,
    });
    CHECK(store.lookupMessageByMsgId(2, "987654", "7400000001").has_value());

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
    CHECK(store.lookupMediaElement("uuid_img_abc").has_value());
    CHECK(store.lookupMediaElement("900150983CD24FB0D6963F7D28E17F72").has_value());
    CHECK(store.lookupMediaElement("900150983cd24fb0d6963f7d28e17f72.jpg").has_value());
    store.updateMediaElementPath("7400000001", "7400000002", "/tmp/downloaded_real.jpg");
    const auto updatedMedia = store.lookupMediaElement("uuid_img_abc");
    CHECK(updatedMedia.has_value() && updatedMedia->sourcePath == "/tmp/downloaded_real.jpg");

    const auto firstSnap = store.upsertGroupMemberSnapshot(987654,
                                                           Nt::GroupMemberInfo{
                                                                   .groupId      = 987654,
                                                                   .uin          = 100001,
                                                                   .uid          = "u_alice",
                                                                   .card         = "OldCard",
                                                                   .role         = "member",
                                                                   .specialTitle = "Newbie",
                                                           });
    CHECK(!firstSnap.has_value());
    const auto prevSnap = store.upsertGroupMemberSnapshot(987654,
                                                          Nt::GroupMemberInfo{
                                                                  .groupId      = 987654,
                                                                  .uin          = 100001,
                                                                  .uid          = "u_alice",
                                                                  .card         = "NewCard",
                                                                  .role         = "admin",
                                                                  .specialTitle = "Veteran",
                                                          });
    CHECK(prevSnap.has_value() && prevSnap->card == "OldCard" && prevSnap->role == "member");

    const auto byUinSnap = store.getGroupMemberSnapshotByUin(987654, 100001);
    CHECK(byUinSnap.has_value() && byUinSnap->uid == "u_alice" && byUinSnap->role == "admin");
    const auto freshRole = store.getFreshGroupMemberRole(987654, "u_alice", 100001, std::chrono::seconds(60));
    CHECK(freshRole.has_value() && *freshRole == "admin");
    store.updateGroupMemberRole(987654, "u_alice", "member");
    const auto updatedRole = store.getFreshGroupMemberRole(987654, "", 100001, std::chrono::seconds(60));
    CHECK(updatedRole.has_value() && *updatedRole == "member");

    const std::vector<std::tuple<std::string, std::int32_t, std::int64_t>> likes1 = {{"66", 1, 1}};
    const auto firstDiffs = store.updateMessageEmojiLikes("7400000001", likes1);
    CHECK(firstDiffs.size() == 1 && firstDiffs[0].emojiId == "66" && firstDiffs[0].added && firstDiffs[0].count == 1);
    const std::vector<std::tuple<std::string, std::int32_t, std::int64_t>> likes2 = {{"128077", 2, 1}};
    const auto nextDiffs = store.updateMessageEmojiLikes("7400000001", likes2);
    CHECK(nextDiffs.size() == 2);

    store.upsertDoubtFriendRequest(Nt::FriendRequestInfo{.flag = "doubt:u_1:100", .initiatorUid = "u_1"});
    CHECK(store.listDoubtFriendRequests().size() == 1);
    store.setRecentPinnedState(2, "987654", false);
    CHECK(store.getRecentPinnedState(2, "987654") == false);
    store.setGuildSelfTinyId("1441152180000001");
    CHECK(store.getGuildSelfTinyId() == "1441152180000001");

    store.recordForwardResId("resid_multi_99",
                             StoredForwardRef{
                                     .chatType    = 2,
                                     .peerUid     = "987654",
                                     .rootMsgId   = "7400000001",
                                     .parentMsgId = "7400000001",
                                     .senderUid   = "u_alice",
                             });
    const auto fwdRef = store.lookupForwardResId("resid_multi_99");
    CHECK(fwdRef.has_value() && fwdRef->rootMsgId == "7400000001" && fwdRef->peerUid == "987654" &&
          fwdRef->senderUid == "u_alice");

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
    CHECK(cachedGrp.has_value());
    CHECK(cachedGrp->groupName == "Clover Renamed Group" && cachedGrp->description == "Original Memo" &&
          cachedGrp->ownerUin == 100002);

    std::vector<std::uint8_t> bigPayload(150000);
    for (std::size_t i = 0; i < bigPayload.size(); ++i) {
        bigPayload[i] = static_cast<std::uint8_t>((i * 131u + 17u) & 0xFFu);
    }
    auto resBig = ResolveMediaResource("base64://" + Base64Encode(bigPayload), "bin");
    CHECK(resBig.has_value());
    CHECK(std::cmp_equal(resBig->fileSize, bigPayload.size()));
    CHECK(resBig->md5Hex == Md5Hex(bigPayload));
    CHECK(resBig->sha1Hex == Sha1Hex(bigPayload));
}

void testMessageBuilderAndDomainServices() {
    auto        msg  = Nt::MessageBuilder{}
                               .reply("7400000042", 88)
                               .at(100001, "Alice")
                               .text(" Hello CloverNT! ")
                               .face(14)
                               .image("file:///tmp/demo.png", "[Demo]")
                               .dice(6);
    const auto& segs = msg.segments();
    CHECK(segs.size() == 6);

    std::vector nodes = {
            Nt::ForwardNode{
                    .senderUin  = 100001,
                    .senderName = "Alice",
                    .timestamp  = 1700000000,
                    .segments   = Nt::MessageBuilder{}.text("Node 1").build(),
            },
            Nt::ForwardNode{
                    .peer  = Nt::Peer::groupPeer("987654"),
                    .msgId = "7400000042",
            },
    };
    const auto jsonStr  = Nt::EncodeForwardNodesJson(nodes);
    const auto unpacked = Nt::DecodeForwardNodesJson(jsonStr);
    CHECK(unpacked.size() == 2);
    CHECK(unpacked[0].segments.size() == 1);
    CHECK(unpacked[0].segments[0].is<Nt::TextSeg>());
    CHECK(unpacked[0].segments[0].as<Nt::TextSeg>().text == "Node 1");
    CHECK(unpacked[1].msgId == "7400000042");
    CHECK(unpacked[1].peer.has_value() && unpacked[1].peer->chatType == 2 && unpacked[1].peer->peerUid == "987654");

    static_assert(std::tuple_size_v<Event::Events::All> >= 44);
    static_assert(Reflect::ReflectedAggregate<Event::MessageEvent>);
    static_assert(Reflect::ReflectedAggregate<Nt::MessageRecord>);
    static_assert(Reflect::ToBridgeConvertible<Nt::MessageSegment>);
    static_assert(Reflect::FromBridgeConvertible<Nt::MessageSegment>);
    static_assert(Reflect::WireEncodable<Nt::MessageSegment>);
    static_assert(Reflect::WireDecodable<Nt::MessageSegment>);
}

void TestMessageSegmentVariantAndProtoCodec() {
    const std::vector sample = {
            Nt::ToSegment(Nt::TextSeg{.text = "hello"}),
            Nt::ToSegment(Nt::AtSeg{.uin = 10001, .uid = "u_10001", .name = "Alice"}),
            Nt::ToSegment(Nt::AtAllSeg{}),
            Nt::ToSegment(Nt::FaceSeg{.id = 178, .name = "ok", .isLarge = true}),
            Nt::ToSegment(Nt::MarketFaceSeg{.emojiId        = "aabbcc",
                                            .emojiPackageId = 42,
                                            .key            = "k1",
                                            .summary        = "sticker",
                                            .width          = 200,
                                            .height         = 200}),
            Nt::ToSegment(
                    Nt::ReplySeg{.msgId = "999", .msgSeq = 55, .senderUin = 10002, .senderUid = "u_2", .text = "hi"}),
            Nt::ToSegment(Nt::ImageSeg{.file    = "a.png",
                                       .url     = "https://x/a.png",
                                       .width   = 640,
                                       .height  = 480,
                                       .size    = 1234,
                                       .subType = 1,
                                       .summary = "[pic]"}),
            Nt::ToSegment(Nt::VoiceSeg{.file = "v.silk", .duration = 12, .size = 2048, .magic = true}),
            Nt::ToSegment(
                    Nt::VideoSeg{.file = "v.mp4", .thumb = "t.jpg", .duration = 30, .width = 1280, .height = 720}),
            Nt::ToSegment(
                    Nt::FileSeg{.file = "f.zip", .name = "f.zip", .fileId = "/fid", .size = 4096, .folderId = "/sub"}),
            Nt::ToSegment(Nt::JsonSeg{.data = R"({"app":"test"})"}),
            Nt::ToSegment(Nt::XmlSeg{.data = "<msg/>", .serviceId = 35}),
            Nt::ToSegment(Nt::MarkdownSeg{.content = "**bold**"}),
            Nt::ToSegment(Nt::DiceSeg{.value = 6}),
            Nt::ToSegment(Nt::RpsSeg{.value = 2}),
            Nt::ToSegment(Nt::PokeSeg{.pokeType = 2, .pokeId = 3, .strength = 4, .name = "poke"}),
            Nt::ToSegment(Nt::LocationSeg{.lat = 31.23, .lon = 121.47, .title = "SH", .address = "Road"}),
            Nt::ToSegment(
                    Nt::MusicSeg{.platform = "custom", .url = "https://u", .audio = "https://a", .title = "Song"}),
            Nt::ToSegment(Nt::ContactSeg{.contactType = "group", .id = 123456, .title = "G"}),
            Nt::ToSegment(Nt::ForwardSeg{.resId = "r1", .prompt = "[fwd]", .summary = "2 msgs", .source = "chat"}),
            Nt::ToSegment(Nt::RawSeg{.kind = "rawMsgBody", .payload = "0a00", .summary = "raw"}),
    };

    for (const auto& seg: sample) {
        const auto bv = Reflect::ToBridge(seg);
        CHECK(bv.has_value());
        const auto roundTrip = Reflect::FromBridge<Nt::MessageSegment>(*bv);
        CHECK(roundTrip.has_value());
        CHECK(roundTrip->typeName() == seg.typeName());

        Reflect::WireWriter writer;
        CHECK(Reflect::WireCodec<Nt::MessageSegment>::encode(writer, seg).has_value());
        Reflect::WireReader reader(writer.span());
        const auto          decoded = Reflect::WireCodec<Nt::MessageSegment>::decode(reader);
        CHECK(decoded.has_value());
        CHECK(decoded->typeName() == seg.typeName());
    }

    // ProtoMessageCodec canonical protobuf message body decoding
    ProtoWriter textPb;
    textPb.writeString(1, "proto-hi");
    ProtoWriter elem1;
    elem1.writeMessage(1, textPb);
    ProtoWriter facePb;
    facePb.writeVarint(1, 14u);
    ProtoWriter elem2;
    elem2.writeMessage(2, facePb);
    ProtoWriter rt;
    rt.writeMessage(2, elem1).writeMessage(2, elem2);
    ProtoWriter msgBody;
    msgBody.writeMessage(1, rt);

    const auto decodedBody = Protocol::DecodeProtoMsgBody(msgBody.bytes());
    CHECK(decodedBody.segments.size() == 2);
    CHECK(decodedBody.segments[0].is<Nt::TextSeg>());
    CHECK(decodedBody.segments[0].as<Nt::TextSeg>().text == "proto-hi");
    CHECK(decodedBody.segments[1].is<Nt::FaceSeg>());
    CHECK(decodedBody.segments[1].as<Nt::FaceSeg>().id == 14);
    CHECK(Protocol::SummarizeProtoMsgBodyPreview(msgBody.bytes()).contains("proto-hi"));

    // Core::Utils zip-bomb cap guard & Archive path traversal guard & IoPool
    const std::vector<std::uint8_t> bigPayload(4096, static_cast<std::uint8_t>('A'));
    const auto                      gz = Core::Utils::GzipCompress(bigPayload);
    const auto                      ok = Core::Utils::GzipDecompress(gz, 8192);
    CHECK(ok.has_value() && ok->size() == 4096);
    const auto capped = Core::Utils::GzipDecompress(gz, 512);
    CHECK(!capped.has_value());

    // TAR path-traversal ("../evil.txt") rejection
    std::vector<std::uint8_t>  maliciousTar(1024, 0);
    constexpr std::string_view kEvilName = "../evil.txt";
    std::memcpy(maliciousTar.data(), kEvilName.data(), kEvilName.size());
    constexpr std::string_view kZeroSize = "00000000000";
    std::memcpy(maliciousTar.data() + 124, kZeroSize.data(), kZeroSize.size());
    maliciousTar[156]     = '0';
    const auto tarEntries = Core::Utils::ParseTarEntries(maliciousTar);
    CHECK(tarEntries.empty());

    Core::Utils::IoPool pool(2);
    auto                fut1 = pool.submit([]() -> Expected<int> { return 21; });
    auto                fut2 = pool.submit([]() -> Expected<int> { return 21; });
    const auto          r1   = fut1.get();
    const auto          r2   = fut2.get();
    CHECK(r1.has_value() && r2.has_value() && (*r1 + *r2) == 42);

    // Offloaded outbound media preparation on IoPool (V8-free)
    const auto textOnly = Nt::MessageBuilder{}.text("plain").build();
    CHECK(!Codec::HasOutboundMediaSegments(textOnly));
    const auto pngBytes = buildSyntheticQrPng();
    const auto imgSegs =
            Nt::MessageBuilder{}.text("caption").image("base64://" + Core::Utils::Base64Encode(pngBytes)).build();
    CHECK(Codec::HasOutboundMediaSegments(imgSegs));
    auto       prepFut = pool.submit([segs = imgSegs]() { return Codec::PrepareOutboundMedia(segs); });
    const auto prepRes = prepFut.get();
    CHECK(prepRes.has_value() && *prepRes != nullptr);
    CHECK((*prepRes)->entries.size() == 2);
    CHECK(!(*prepRes)->entries[0].has_value());
    CHECK((*prepRes)->entries[1].has_value());
    CHECK((*prepRes)->entries[1]->imageMeta.valid);
    CHECK((*prepRes)->entries[1]->imageMeta.width == 4 && (*prepRes)->entries[1]->imageMeta.height == 4);
    CHECK(!(*prepRes)->entries[1]->resource.md5Hex.empty());
    pool.shutdown();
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

    const auto extracted = Protocol::ExtractEmbeddedMultiForwardFromMsgBody(wireBody.bytes());
    CHECK(extracted.has_value());
    CHECK(!extracted->isXml);
    CHECK(extracted->resId == "res_orig_466958053");

    constexpr std::string_view kRemapUniseq  = "7777777777777777777";
    const auto                 rewrittenBody = Protocol::RewriteEmbeddedMultiForwardMsgBody(*extracted, kRemapUniseq);
    CHECK(!rewrittenBody.empty());

    const auto rewrittenRt = ProtoReader::findBytes(rewrittenBody, 1);
    CHECK(rewrittenRt.has_value());
    const auto rewrittenElems = ProtoReader::findAllBytes(*rewrittenRt, 2);
    CHECK(rewrittenElems.size() == 1); // GeneralFlags & ExtraInfo stripped cleanly
    const auto rewrittenLa = ProtoReader::findBytes(rewrittenElems.front(), 51);
    CHECK(rewrittenLa.has_value());
    const auto rewrittenLaData = ProtoReader::findBytes(*rewrittenLa, 1);
    CHECK(rewrittenLaData.has_value() && rewrittenLaData->size() > 2 && (*rewrittenLaData)[0] == 0x00u);
    const std::string rewrittenJsonStr{reinterpret_cast<const char*>(rewrittenLaData->data() + 1),
                                       rewrittenLaData->size() - 1};
    const auto        rewrittenJson = nlohmann::json::parse(rewrittenJsonStr);
    CHECK(rewrittenJson["meta"]["detail"]["resid"].get<std::string>() == "res_orig_466958053");
    CHECK(rewrittenJson["meta"]["detail"]["uniseq"].get<std::string>() == kRemapUniseq);
    CHECK(rewrittenJson["meta"]["detail"]["summary"].get<std::string>() == "查看4条转发消息");
    const auto rewrittenExtra = nlohmann::json::parse(rewrittenJson["extra"].get<std::string>());
    CHECK(rewrittenExtra["filename"].get<std::string>() == kRemapUniseq);
    CHECK(rewrittenExtra["tsum"] == 4);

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
    const auto extractedCe20 = Protocol::ExtractEmbeddedMultiForwardFromMsgBody(bodyCe20.bytes());
    CHECK(extractedCe20.has_value() && extractedCe20->resId == "res_orig_466958053");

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
    const auto extractedXml = Protocol::ExtractEmbeddedMultiForwardFromMsgBody(bodyRm35.bytes());
    CHECK(extractedXml.has_value() && extractedXml->isXml && extractedXml->resId == "res_xml_99");
    const auto rewrittenXmlBody = Protocol::RewriteEmbeddedMultiForwardMsgBody(*extractedXml, "8888888888888888888");
    const auto reExtractedXml   = Protocol::ExtractEmbeddedMultiForwardFromMsgBody(rewrittenXmlBody);
    CHECK(reExtractedXml.has_value() && reExtractedXml->xmlContent.contains("m_fileName=\"8888888888888888888\""));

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
    const bool ok = Protocol::RemapFetchedMultiMsgTransmit(transmit.bytes(), kRemapUniseq, descendantItems);
    CHECK(ok);
    CHECK(descendantItems.size() == 3);
    CHECK(ProtoReader::findString(descendantItems[0], 1) == "1111111111111111111");
    CHECK(ProtoReader::findString(descendantItems[1], 1) == kRemapUniseq);
    CHECK(ProtoReader::findString(descendantItems[2], 1) == "2222222222222222222");

    auto makeXmlForwardBody = [](const std::string_view targetFileName) -> std::vector<std::uint8_t> {
        const std::string xml = "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>"
                                "<msg serviceID=\"35\" templateID=\"1\" action=\"viewMultiMsg\" brief=\"[聊天记录]\" "
                                "m_fileName=\"" +
                                std::string{targetFileName} +
                                "\" m_resid=\"\" tSum=\"2\" flag=\"3\"><item layout=\"1\"/></msg>";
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
        return Protocol::EncodeDegradedMultiForwardTextMsgBody(str);
    };

    auto extractFirstTextStr = [](const std::span<const std::uint8_t> bodyBytes) -> std::string {
        const auto rtOpt = ProtoReader::findBytes(bodyBytes, 1);
        CHECK(rtOpt.has_value());
        const auto elems = ProtoReader::findAllBytes(*rtOpt, 2);
        CHECK(!elems.empty());
        const auto txtOpt = ProtoReader::findBytes(elems.front(), 1);
        CHECK(txtOpt.has_value());
        return ProtoReader::findString(*txtOpt, 1).value_or("");
    };

    auto makeSingleMsg =
            [](const std::uint64_t uin, const std::uint64_t seq, const std::span<const std::uint8_t> body) {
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
    const auto nestedNoResExtract = Protocol::ExtractEmbeddedMultiForwardFromMsgBody(nestedNoResXmlBody);
    CHECK(nestedNoResExtract.has_value());
    CHECK(nestedNoResExtract->isXml);
    CHECK(nestedNoResExtract->resId.empty());
    CHECK(nestedNoResExtract->fileName == "3249869419166130598");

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
    const bool                             clampedOk =
            Protocol::RemapFetchedMultiMsgTransmit(deepTransmit.bytes(), "remap_depth1", clampedItems, 1);
    CHECK(clampedOk);
    CHECK(clampedItems.size() == 3);

    std::map<std::string, std::vector<std::uint8_t>> byItemName;
    for (const auto& itemBytes: clampedItems) {
        const auto fname = ProtoReader::findString(itemBytes, 1).value_or("");
        const auto newPb = ProtoReader::findBytes(itemBytes, 2);
        CHECK(!fname.empty() && newPb.has_value());
        byItemName.emplace(fname, std::vector<std::uint8_t>{newPb->begin(), newPb->end()});
    }
    CHECK(byItemName.contains("remap_depth1"));
    CHECK(byItemName.contains("item_depth2"));
    CHECK(byItemName.contains("item_depth3"));
    CHECK(!byItemName.contains("item_depth4_unopenable"));
    CHECK(!byItemName.contains("item_depth5_unopenable"));

    const auto d1Msgs = ProtoReader::findAllBytes(byItemName["remap_depth1"], 1);
    CHECK(d1Msgs.size() == 1);
    CHECK(Protocol::ExtractEmbeddedMultiForwardFromMsgBody(*ProtoReader::findBytes(d1Msgs[0], 3)).has_value());

    const auto d2Msgs = ProtoReader::findAllBytes(byItemName["item_depth2"], 1);
    CHECK(d2Msgs.size() == 1);
    CHECK(Protocol::ExtractEmbeddedMultiForwardFromMsgBody(*ProtoReader::findBytes(d2Msgs[0], 3)).has_value());

    const auto d3Msgs = ProtoReader::findAllBytes(byItemName["item_depth3"], 1);
    CHECK(d3Msgs.size() == 2);
    CHECK(extractFirstTextStr(*ProtoReader::findBytes(d3Msgs[0], 3)) == "window4_normal_msg");

    const auto degradedHead1 = ProtoReader::findBytes(d3Msgs[1], 1);
    const auto degradedHead2 = ProtoReader::findBytes(d3Msgs[1], 2);
    const auto degradedBody3 = ProtoReader::findBytes(d3Msgs[1], 3);
    CHECK(degradedHead1.has_value() && ProtoReader::findVarint(*degradedHead1, 1) == 10004u);
    CHECK(degradedHead2.has_value() && ProtoReader::findVarint(*degradedHead2, 5) == 31u);
    CHECK(degradedBody3.has_value());
    CHECK(!Protocol::ExtractEmbeddedMultiForwardFromMsgBody(*degradedBody3).has_value());
    CHECK(extractFirstTextStr(*degradedBody3) == Protocol::kDegradedMultiForwardMsgText);

    std::vector<std::vector<std::uint8_t>> rejectedItems;
    CHECK(!Protocol::RemapFetchedMultiMsgTransmit(deepTransmit.bytes(), "remap_too_deep", rejectedItems, 4));
    CHECK(rejectedItems.empty());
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

    CHECK(Protocol::BuildAvatarPendantPreviewUrl(0).empty());
    CHECK(Protocol::BuildAvatarPendantPreviewUrl(5) ==
          "https://gxh.vip.qq.com/qqshow/admindata/comdata/vipFaceAddon_5/aio_50.png");
    CHECK(Protocol::BuildAvatarPendantPreviewUrl(45678) ==
          "https://gxh.vip.qq.com/qqshow/admindata/comdata/vipFaceAddon_45678/aio_50.png");

    CHECK(Protocol::NormalizeScUpdateMaterialUrl("https://gxh.material.qq.com/").empty());
    CHECK(Protocol::NormalizeScUpdateMaterialUrl("http://gxh.vip.qq.com/qqshow/item.zip") ==
          "https://gxh.vip.qq.com/qqshow/item.zip");

    const auto [stdBid, stdScid] = Protocol::BuildNameplateScid(1024, false, true);
    CHECK(stdBid == 34 && stdScid == "namePlate.1024.avif.zip");

    const auto [newBid, newScid] = Protocol::BuildNameplateScid(20713, false, false);
    CHECK(newBid == 34 && newScid == "newStandard202503.namePlate.20713.zip");

    const auto [diyBid, diyScid] = Protocol::BuildNameplateScid(88, true, true);
    CHECK(diyBid == 56 && diyScid == "qqcustomnameplate.88.zip");

    CHECK(Protocol::BuildGuildFullAvatarPendantUrl("abc/123.png") ==
          "https://downv6.qq.com/innovate/guild/avatarPendant/abc/123.png");
    CHECK(Protocol::BuildGuildFullAvatarPendantUrl("https://cdn.example.com/p.png") == "https://cdn.example.com/p.png");

    constexpr std::array reqUins = {std::int64_t{123456789}};
    const auto           fe1Req  = Protocol::EncodeVasProfile0xfe1ByUinReq(reqUins);
    CHECK(ProtoReader::findVarint(fe1Req, 1) == 123456789ULL);
    const auto reqParams = ProtoReader::findBytes(fe1Req, 3);
    CHECK(reqParams.has_value());
    std::size_t keyCount = 0;
    for (const auto& f: ProtoReader::parseAll(*reqParams)) {
        if (f.fieldNumber == 1 && f.wireType == WireType::Varint) {
            ++keyCount;
        }
    }
    CHECK(keyCount == 21);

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
    addNumEntry(bizMap, 27025u, 998877u);                  // pendantId
    addNumEntry(bizMap, 27235u, 42u);                      // pendantDiyId
    addNumEntry(bizMap, 27238u, 314u);                     // faceId
    addNumEntry(bizMap, 27201u, (3ULL << 16) | 0x3412ULL); // vipFont = 0x1234 (4660), vipFontType = 3
    addNumEntry(bizMap, 40530u, 7u);                       // magicFont
    addNumEntry(bizMap, 27254u, 2001u);                    // fontEffect
    addNumEntry(bizMap, 41756u, 0x103u);                   // vip + yearVip + svip
    addNumEntry(bizMap, 41757u, 1ULL << 7);                // bit 7 -> vipLevel = 9
    addNumEntry(bizMap, 42241u, 1u);                       // bigClub = true
    addNumEntry(bizMap, 42240u, 6u);                       // bigClubLevel = 6
    addNumEntry(bizMap, 42344u, 258u);                     // nameplateVipType
    addNumEntry(bizMap, 42354u, 1u);                       // grayNameplateFlag
    addNumEntry(bizMap, 47192u, 6677u);                    // vipNameColorId
    addNumEntry(bizMap, 27225u, 5001u);                    // gameNameplateId
    addNumEntry(bizMap, 42121u, 1u);                       // gameIconShowFlag

    const std::vector<std::uint8_t> jce27375 = {
            0x11, 0x03, 0x09,             // tag 1, Int2 = 777
            0x20, 55,                     // tag 2, Int1 = 55
            0x32, 0x00, 0x00, 0x22, 0xB8, // tag 3, Int4 = 8888
            0x40, 1,                      // tag 4, Int1 = 1
            0x59, 0x00, 2,                // tag 5, List, count (tag 0 Int1) = 2
            0x01, 0x03, 0xE9,             // elem 0: tag 0 Int2 = 1001
            0x01, 0x03, 0xEA,             // elem 1: tag 0 Int2 = 1002
            0x60, 9,                      // tag 6, Int1 = 9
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

    const auto decodedVas = Protocol::DecodeVasProfile0xfe1Rsp(fe1Rsp.bytes());
    CHECK(decodedVas.size() == 1);
    const auto& v = decodedVas[0];
    CHECK(v.uin == 123456789LL && v.uid == "u_vas_test");
    CHECK(v.pendantId == 998877LL && v.pendantDiyId == 42 && v.faceId == 314);
    CHECK(v.vipFont == 0x1234 && v.vipFontType == 3 && v.magicFont == 7 && v.fontEffect == 2001);
    CHECK(v.vipFlag && v.yearVipFlag && v.svipFlag && v.vipLevel == 9);
    CHECK(v.bigClub && v.bigClubLevel == 6 && v.nameplateVipType == 258 && v.grayNameplateFlag == 1);
    CHECK(v.vipNameColorId == 6677LL);
    CHECK(v.extendNameplateId == 777 && v.diyFontId == 55 && v.vipStartFlag == 1 && v.vipDataFlag == 9);
    CHECK(v.gameInfo.gameCardId == 8888LL && v.gameInfo.gameNameplateId == 5001LL && v.gameInfo.gameIconShowFlag);
    CHECK((v.diyNameplateIds == std::vector<std::int32_t>{1001, 1002}));
    CHECK(v.privilegeIcon.jumpUrl == "https://qq.com");
    CHECK(v.privilegeIcon.openIconList.size() == 1);
    CHECK(v.privilegeIcon.openIconList[0].type == 12 && v.privilegeIcon.openIconList[0].level == 5);
    CHECK(v.privilegeIcon.openIconList[0].isOfficial && v.privilegeIcon.openIconList[0].iconUrl == icon);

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

    const auto vipList = Protocol::DecodeVipDataSsoGetUserDataRsp(vipRsp.bytes());
    CHECK(vipList.size() == 1);
    CHECK(vipList[0].uin == 123456789LL && vipList[0].vipBitflag == 0xFF && vipList[0].faceMaskId == 44);
    CHECK(vipList[0].splendid.isSplendidFace && vipList[0].splendid.faceItemId == 333);
    CHECK(vipList[0].nameplate.itemId == 77 && vipList[0].nameplate.fgId == 12);
    CHECK((vipList[0].nameplate.content == std::vector<std::int32_t>{65, 66, 67}));
    CHECK(vipList[0].colourNick.itemId == 512 && !vipList[0].colourNick.isClose);

    const std::array<Nt::VasMaterialQueryItem, 1> scQueries = {
            Nt::VasMaterialQueryItem{.bid = 4, .scid = "pendant.157045.other.avif.zip", .curVersion = {}},
    };
    const auto scReq = Protocol::EncodeScUpdateUrlQueryReq(scQueries, 123456789LL);
    CHECK(ProtoReader::findVarint(scReq, 1) == 2u);
    const auto scComm = ProtoReader::findBytes(scReq, 2);
    CHECK(scComm.has_value());
    CHECK(ProtoReader::findVarint(*scComm, 1) == 109u);
    CHECK(ProtoReader::findVarint(*scComm, 8) == 123456789ULL);
    CHECK(ProtoReader::findVarint(*scComm, 9) == 1u);
    const auto scReq2 = ProtoReader::findBytes(scReq, 4);
    CHECK(scReq2.has_value());
    CHECK(ProtoReader::findVarint(*scReq2, 2) == 1u);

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
    scItemMissing.writeVarint(1, 4u).writeString(2, "pendant.157045.static.png").writeInt64(11, -20002);
    ProtoWriter scRsp2;
    scRsp2.writeMessage(2, scItemOk).writeMessage(2, scItemBare).writeMessage(2, scItemMissing);
    ProtoWriter scRsp;
    scRsp.writeVarint(1, 0u).writeMessage(6, scRsp2);

    const auto scDecoded = Protocol::DecodeScUpdateUrlQueryRsp(scRsp.bytes());
    CHECK(scDecoded.size() == 3);
    CHECK(scDecoded[0].bid == 4 && scDecoded[0].scid == "pendant.157045.other.avif.zip");
    CHECK(scDecoded[0].url == "https://gxh.material.qq.com/pendant/157045/other.avif.zip" &&
          scDecoded[0].fileSize == 4096 && scDecoded[0].code == 0);
    CHECK(scDecoded[1].url.empty() && scDecoded[1].code == 0);
    CHECK(scDecoded[2].code == -20002);

    std::vector<std::uint8_t> syntheticAvis = {
            0x00, 0x00, 0x00, 0x14, 'f',  't',  'y',  'p',  'a',  'v',  'i',  's',  0x00, 0x00,
            0x00, 0x00, 'a',  'v',  'i',  'f',  0x00, 0x00, 0x00, 0x14, 'i',  's',  'p',  'e',
            0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x2C, 0x00, 0x00, 0x01, 0x2C,
    };
    const auto avisInfo = InspectImage(syntheticAvis);
    CHECK(avisInfo.valid && avisInfo.extension == "avif" && avisInfo.isAnimated);
    CHECK(avisInfo.width == 300 && avisInfo.height == 300);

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
        const auto                crc = Crc32(payload);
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

    const auto avifZip = buildStoredZip("special-avif-image.avif", syntheticAvis);
    const auto exAvif  = Protocol::ExtractAvatarPendantImageFromArchive(avifZip);
    CHECK(exAvif.has_value() && exAvif->extension == "avif" && exAvif->data == syntheticAvis);

    const auto samplePng   = buildSyntheticQrPng();
    const auto innerPngZip = buildStoredZip("1.png", samplePng);
    const auto outerPngZip = buildStoredZip("special_shape_aio_file.zip", innerPngZip);
    const auto exNestedPng = Protocol::ExtractAvatarPendantImageFromArchive(outerPngZip);
    CHECK(exNestedPng.has_value() && exNestedPng->extension == "png" && exNestedPng->data == samplePng);

    ProtoWriter grpDetail;
    grpDetail.writeVarint(30, 1700000001u)
            .writeString(32, "https://gxh.vip.qq.com/aio_skin.png")
            .writeString(35, "https://gxh.vip.qq.com/cover_skin.png");
    ProtoWriter rspGrp;
    rspGrp.writeVarint(1, 888999000ULL).writeVarint(2, 0u).writeMessage(3, grpDetail);
    ProtoWriter grpRsp;
    grpRsp.writeMessage(1, rspGrp);
    const auto skin = Protocol::DecodeGroupSkinInfo0x88d_0Rsp(grpRsp.bytes(), 0);
    CHECK(skin.groupId == 888999000LL);
    CHECK(skin.aioSkinTimestamp == 1700000001LL && skin.aioSkinUrl == "https://gxh.vip.qq.com/aio_skin.png");
    CHECK(skin.coverSkinUrl == "https://gxh.vip.qq.com/cover_skin.png");

    CHECK(!Protocol::ExtractMessageVasInfoFromMsgBody(Protocol::EncodeDegradedMultiForwardTextMsgBody("hello"))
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

    const auto msgVas = Protocol::ExtractMessageVasInfoFromMsgBody(vasMsgBody.bytes());
    CHECK(msgVas.has_value());
    CHECK(msgVas->bubbleId == 305 && msgVas->bubbleDiyTextId == 11 && msgVas->subBubbleId == 2);
    CHECK(msgVas->pendantId == 998877LL && msgVas->pendantDiyInfoId == 19 && msgVas->avatarId == 88);
    CHECK(msgVas->fontId == 0x5678 && msgVas->magicFontType == 2 && msgVas->fontEffectId == 2002);
    CHECK(msgVas->msgVipType == 2 && msgVas->msgVipLevel == 8);
}

void TestNtStoreSkeyAndCorrelator() {
    auto& store = NtStore::instance();
    store.reset();
    store.setSelfAccount(246810, "u_skey_test", "Tester", true);
    store.setCachedSkey(246810, "@SkeyTest123");
    CHECK(store.getCachedSkey(246810) == "@SkeyTest123");
    CHECK(store.getCachedSkey(999999).empty());
    // Going offline must clear cached skey so stale sessions cannot reuse credentials
    store.setOnline(false);
    CHECK(store.getCachedSkey(246810).empty());
    store.setCachedSkey(246810, "@SkeyAgain");
    store.reset();
    CHECK(store.getCachedSkey(246810).empty());

    KernelCallbackCorrelator corr;

    // 1. Keyed group file list correlation + nativeCode error propagation
    auto                 f1 = corr.awaitGroupFileList(101, 2000).future;
    auto                 f2 = corr.awaitGroupFileList(102, 2000).future;
    GroupFileBatchResult b2{};
    b2.nextIndex = 42;
    corr.settleGroupFileUpdate(102, b2);
    auto r2 = f2.get();
    CHECK(r2.has_value() && r2->nextIndex == 42);

    corr.settleGroupFileUpdate(
            101, Unexpected(MakeError(ErrorCategory::General, CommonErrorCode::OperationFailed, "denied", -1001)));
    auto r1 = f1.get();
    CHECK(!r1.has_value() && r1.error().nativeCode == -1001);

    // 2. Group file search: exact match isolation, -1 fallback, and searchId < 0 single-bucket fallback
    {
        auto gfsId1 = corr.awaitGroupFileSearch(51, 2000).future;
        auto gfsId2 = corr.awaitGroupFileSearch(52, 2000).future;
        corr.settleGroupFileSearch(52, std::vector<Nt::GroupFileInfo>{Nt::GroupFileInfo{.fileId = "gf-52"}});
        CHECK(gfsId2.ready() && !gfsId1.ready());
        auto res52 = gfsId2.get();
        CHECK(res52.has_value() && res52->size() == 1 && (*res52)[0].fileId == "gf-52");

        corr.settleGroupFileSearch(51, std::vector<Nt::GroupFileInfo>{Nt::GroupFileInfo{.fileId = "gf-51"}});
        auto res51 = gfsId1.get();
        CHECK(res51.has_value() && res51->size() == 1 && (*res51)[0].fileId == "gf-51");

        auto                           gfsFallback = corr.awaitGroupFileSearch(-1, 2000).future;
        std::vector<Nt::GroupFileInfo> files;
        files.push_back(Nt::GroupFileInfo{.fileId = "gf-1"});
        corr.settleGroupFileSearch(77, files);
        auto res = gfsFallback.get();
        CHECK(res.has_value() && res->size() == 1 && (*res)[0].fileId == "gf-1");

        auto gfsSingle = corr.awaitGroupFileSearch(88, 2000).future;
        corr.settleGroupFileSearch(
                -1, Unexpected(MakeError(ErrorCategory::General, CommonErrorCode::OperationFailed, "search err", 500)));
        auto errRes = gfsSingle.get();
        CHECK(!errRes.has_value() && errRes.error().nativeCode == 500);
    }

    // 3. Per-waiter WaitCanceller isolation & timeout isolation on the same key
    auto shortWait             = corr.awaitGroupAnnouncements(888001, 40).future;
    auto [cancelMe, cancelAnn] = corr.awaitGroupAnnouncements(888001, 2000);
    auto longWait              = corr.awaitGroupAnnouncements(888001, 2000).future;
    cancelAnn(MakeError(ErrorCategory::General, CommonErrorCode::Cancelled, "cancel one only"));
    auto cancelAnnRes = cancelMe.get();
    CHECK(!cancelAnnRes.has_value() &&
          cancelAnnRes.error().code == static_cast<std::int32_t>(CommonErrorCode::Cancelled));
    auto shortRes = shortWait.get();
    CHECK(!shortRes.has_value() && shortRes.error().code == static_cast<std::int32_t>(CommonErrorCode::Timeout));
    std::vector<Nt::GroupAnnouncementInfo> feeds;
    feeds.push_back(Nt::GroupAnnouncementInfo{.noticeId = "n-ok", .content = "hello"});
    corr.fulfillGroupAnnouncements(888001, feeds);
    auto longRes = longWait.get();
    CHECK(longRes.has_value() && longRes->size() == 1 && (*longRes)[0].noticeId == "n-ok");

    // 4. Per-waiter cancel on PTT translation
    auto [pttWait, cancelPtt] = corr.awaitPttTextTranslation("msg-cancel-1", 5000);
    cancelPtt(MakeError(ErrorCategory::General, CommonErrorCode::Cancelled, "manual cancel"));
    auto cancelRes = pttWait.get();
    CHECK(!cancelRes.has_value() && cancelRes.error().code == static_cast<std::int32_t>(CommonErrorCode::Cancelled));

    // 5. Idle-timeout refresh (download + upload), idle waiter cancel, activeRichMediaWaiters & path normalization
    {
        CHECK(corr.activeRichMediaWaiters() == std::pair<bool, bool>{false, false});
        constexpr std::uint32_t kIdleWindowMs = 500;
        constexpr std::uint32_t kStaleMs      = 50;
        constexpr std::uint32_t kCancelMs     = 150;

        auto dlKeepAlive          = corr.awaitRichMediaDownload("m_idle", "e1", kIdleWindowMs).future;
        auto dlStale              = corr.awaitRichMediaDownload("m_stale", "e2", kStaleMs).future;
        auto [dlCancel, cancelDl] = corr.awaitRichMediaDownload("m_idle", "e1", kCancelMs);
        auto ulKeepAlive          = corr.awaitRichMediaUpload(R"(C:\temp\demo.png)", kIdleWindowMs).future;
        auto ulStale              = corr.awaitRichMediaUpload(R"(C:\temp\stale.png)", kStaleMs).future;
        auto [ulCancel, cancelUl] = corr.awaitRichMediaUpload(R"(C:\temp\cancel.png)", kCancelMs);
        CHECK(corr.activeRichMediaWaiters() == std::pair<bool, bool>{true, true});

        cancelDl(MakeError(ErrorCategory::General, CommonErrorCode::Cancelled, "cancel idle dl"));
        cancelUl(MakeError(ErrorCategory::General, CommonErrorCode::Cancelled, "cancel idle ul"));
        CHECK(dlCancel.ready() && ulCancel.ready());
        auto cancelDlRes = dlCancel.get();
        auto cancelUlRes = ulCancel.get();
        CHECK(!cancelDlRes.has_value() &&
              cancelDlRes.error().code == static_cast<std::int32_t>(CommonErrorCode::Cancelled) &&
              cancelDlRes.error().message == "cancel idle dl");
        CHECK(!cancelUlRes.has_value() &&
              cancelUlRes.error().code == static_cast<std::int32_t>(CommonErrorCode::Cancelled) &&
              cancelUlRes.error().message == "cancel idle ul");

        const std::vector<std::string> keepDlKeys = {"m_idle:e1"};
        const std::vector<std::string> keepUlKeys = {R"(C:\temp\demo.png)"};
        auto                           staleDlRes = dlStale.get();
        auto                           staleUlRes = ulStale.get();
        CHECK(!staleDlRes.has_value() &&
              staleDlRes.error().code == static_cast<std::int32_t>(CommonErrorCode::Timeout));
        CHECK(!staleUlRes.has_value() &&
              staleUlRes.error().code == static_cast<std::int32_t>(CommonErrorCode::Timeout));

        // Keep both download and upload waiters alive past their initial 500ms window and past cancelled deadlines
        corr.touchRichMediaDownload(keepDlKeys);
        corr.touchRichMediaUpload(keepUlKeys);
        for (int i = 0; i < 4; ++i) {
            std::this_thread::sleep_for(std::chrono::milliseconds{160});
            corr.touchRichMediaDownload(keepDlKeys);
            corr.touchRichMediaUpload(keepUlKeys);
        }
        CHECK(!dlKeepAlive.ready());
        CHECK(!ulKeepAlive.ready());

        corr.settleRichMediaDownload(keepDlKeys, std::string{"/tmp/ok.png"});
        auto keepDlRes = dlKeepAlive.get();
        CHECK(keepDlRes.has_value() && *keepDlRes == "/tmp/ok.png");

        corr.settleRichMediaUpload(keepUlKeys, UploadedRichMediaResult{.fileId = "fid_ok"});
        auto keepUlRes = ulKeepAlive.get();
        CHECK(keepUlRes.has_value() && keepUlRes->fileId == "fid_ok");
        CHECK(corr.activeRichMediaWaiters() == std::pair<bool, bool>{false, false});
    }

    // 6. Predicate-matched onAddSendMsg
    {
        auto fwdFut = corr.awaitAddedSendMsgIf(
                                  2,
                                  "987654",
                                  [](const Nt::MessageRecord& r) {
                                      return std::ranges::any_of(r.segments, [](const Nt::MessageSegment& s) {
                                          return s.is<Nt::ForwardSeg>();
                                      });
                                  },
                                  2000)
                              .future;
        auto txtFut = corr.awaitAddedSendMsgIf(2, "987654", {}, 2000).future;

        Nt::MessageRecord textRec{.msgId = "m-text", .chatType = 2, .peerUid = "987654"};
        textRec.segments.push_back(Nt::ToSegment(Nt::TextSeg{.text = "hi"}));
        corr.fulfillAddedSendMsg(textRec);
        CHECK(txtFut.ready() && !fwdFut.ready());
        auto gotTxt = txtFut.get();
        CHECK(gotTxt.has_value() && gotTxt->msgId == "m-text");

        Nt::MessageRecord fwdRec{.msgId = "m-fwd", .chatType = 2, .peerUid = "987654"};
        fwdRec.segments.push_back(Nt::ToSegment(Nt::ForwardSeg{.resId = "r-1"}));
        corr.fulfillAddedSendMsg(fwdRec);
        auto gotFwd = fwdFut.get();
        CHECK(gotFwd.has_value() && gotFwd->msgId == "m-fwd");
    }

    // 7. Exact sceneId matching on GroupMemberSearch & reqId guards on DoubtBuddyReq
    {
        auto gmsFut = corr.awaitGroupMemberSearch("scene-A", 2000).future;
        corr.fulfillGroupMemberSearch("scene-B", {});
        CHECK(!gmsFut.ready());
        std::vector<Nt::GroupMemberInfo> gms;
        gms.push_back(Nt::GroupMemberInfo{.uin = 10001});
        corr.fulfillGroupMemberSearch("scene-A", gms);
        auto gotGms = gmsFut.get();
        CHECK(gotGms.has_value() && gotGms->size() == 1 && (*gotGms)[0].uin == 10001);

        auto dbFut1 = corr.awaitDoubtBuddyReqChange("req-1", 2000).future;
        CHECK(corr.hasDoubtBuddyReqWaiter("req-1"));
        CHECK(!corr.hasDoubtBuddyReqWaiter("req-other"));
        CHECK(corr.hasDoubtBuddyReqWaiter(""));
        corr.fulfillDoubtBuddyReqChange("req-other", {});
        CHECK(!dbFut1.ready());
        auto dbFut2 = corr.awaitDoubtBuddyReqChange("req-2", 2000).future;
        CHECK(!corr.hasDoubtBuddyReqWaiter(""));
        corr.fulfillDoubtBuddyReqChange("req-1", {Nt::FriendRequestInfo{.flag = "f1"}});
        corr.fulfillDoubtBuddyReqChange("req-2", {Nt::FriendRequestInfo{.flag = "f2"}});
        CHECK(dbFut1.get()->front().flag == "f1");
        CHECK(dbFut2.get()->front().flag == "f2");
    }

    // 8. GroupSearch keyword correlation + FIFO fallback
    {
        auto gsA = corr.awaitGroupSearch("alpha", 2000).future;
        auto gsB = corr.awaitGroupSearch("beta", 2000).future;
        corr.settleGroupSearch("beta", std::vector<Nt::SearchGroupResult>{Nt::SearchGroupResult{.groupId = 222}});
        CHECK(gsB.ready() && !gsA.ready());
        CHECK(gsB.get()->front().groupId == 222);
        corr.settleGroupSearch(
                "", Unexpected(MakeError(ErrorCategory::General, CommonErrorCode::OperationFailed, "fatal", 257)));
        auto gsARes = gsA.get();
        CHECK(!gsARes.has_value() && gsARes.error().nativeCode == 257);
    }

    // 9. LocalInfoSearch single-type immediate resolve, multi-chunk debounce, and same-id superseding
    {
        CHECK(!corr.hasLocalInfoSearchWaiters());
        auto oldWait    = corr.awaitLocalInfoSearch(42, 5, 2000).future;
        auto singleWait = corr.awaitLocalInfoSearch(42, 5, 2000).future;
        auto oldRes     = oldWait.get();
        CHECK(!oldRes.has_value() && oldRes.error().code == static_cast<std::int32_t>(CommonErrorCode::Cancelled));
        CHECK(corr.hasLocalInfoSearchWaiters() && corr.hasLocalInfoSearchWaiter(42));
        corr.appendLocalInfoSearch(42, 1, nlohmann::json{{"count", 3}});
        auto singleRes = singleWait.get();
        CHECK(singleRes.has_value());
        const auto singleJson = nlohmann::json::parse(*singleRes);
        CHECK(singleJson["id"] == 42 && singleJson["results"]["1"]["count"] == 3);

        auto multiWait = corr.awaitLocalInfoSearch(43, 4, 2000).future;
        corr.appendLocalInfoSearch(43, 1, nlohmann::json{{"buddies", 2}});
        corr.appendLocalInfoSearch(43, 2, nlohmann::json{{"groups", 5}});
        auto multiRes = multiWait.get();
        CHECK(multiRes.has_value());
        const auto multiJson = nlohmann::json::parse(*multiRes);
        CHECK(multiJson["id"] == 43 && multiJson["results"]["1"]["buddies"] == 2 &&
              multiJson["results"]["2"]["groups"] == 5);
    }

    // 10. CollectionCreated FIFO single settlement
    {
        auto col1 = corr.awaitCollectionCreated(2000).future;
        auto col2 = corr.awaitCollectionCreated(2000).future;
        corr.settleCollectionCreated(std::string{"cid-1"});
        CHECK(col1.ready() && !col2.ready());
        CHECK(*col1.get() == "cid-1");
        corr.settleCollectionCreated(std::string{"cid-2"});
        CHECK(*col2.get() == "cid-2");
    }

    // 11. NumSettings: updateCachedNumSettings does not settle waiter; timeout resolves; cancel rejects
    {
        auto nsTimeout = corr.awaitNumSettings(300).future;
        corr.updateCachedNumSettings({{100, 7}});
        CHECK(!nsTimeout.ready());
        CHECK(corr.getCachedNumSettings().at(100) == 7);
        CHECK(nsTimeout.get().has_value());

        auto [nsCancel, cancelNs] = corr.awaitNumSettings(2000);
        cancelNs(MakeError(ErrorCategory::General, CommonErrorCode::OperationFailed, "setting err"));
        CHECK(!nsCancel.get().has_value());

        auto nsFulfill = corr.awaitNumSettings(2000).future;
        corr.fulfillNumSettings({{101, 9}});
        CHECK(nsFulfill.get().has_value());
        CHECK(corr.getCachedNumSettings().at(101) == 9);
    }

    // 12. reset() cancels all pending waiters across standard, idle, and custom tables
    auto pendingQr    = corr.awaitQrCode(5000).future;
    auto pendingMedia = corr.awaitRichMediaDownload("m1", "e1", 5000).future;
    auto pendingSend  = corr.awaitAddedSendMsgIf(1, "u_1", {}, 5000).future;
    auto pendingGs    = corr.awaitGroupSearch("kw", 5000).future;
    auto pendingLoc   = corr.awaitLocalInfoSearch(99, 4, 5000).future;
    corr.reset("session shutdown");
    CHECK(!pendingQr.get().has_value());
    CHECK(!pendingMedia.get().has_value());
    CHECK(!pendingSend.get().has_value());
    CHECK(!pendingGs.get().has_value());
    CHECK(!pendingLoc.get().has_value());
    corr.shutdown();

    // 13. Registering waiters after shutdown() immediately returns ready Cancelled futures
    {
        KernelCallbackCorrelator stopped;
        stopped.shutdown();

        auto checkShutdownRejected = [](auto handle) {
            CHECK(handle.future.ready());
            auto res = handle.future.get();
            CHECK(!res.has_value());
            CHECK(res.error().category == ErrorCategory::System);
            CHECK(res.error().code == static_cast<std::int32_t>(CommonErrorCode::Cancelled));
            CHECK(res.error().message == "QQNT correlator shutting down");
            handle.cancel(MakeError(ErrorCategory::General, CommonErrorCode::Cancelled, "noop"));
        };

        checkShutdownRejected(stopped.awaitQrCode(2000));
        checkShutdownRejected(stopped.awaitGroupFileList(999, 2000));
        checkShutdownRejected(stopped.awaitRichMediaDownload("m_down", "e_down", 2000));
        checkShutdownRejected(stopped.awaitRichMediaUpload(R"(C:\temp\down.png)", 2000));
        checkShutdownRejected(stopped.awaitLocalInfoSearch(777, 4, 2000));
        checkShutdownRejected(stopped.awaitNumSettings(2000));
    }
}

void TestNtStoreAndCorrelatorLeakRegressions() {
    auto& store = NtStore::instance();
    store.reset();

    for (int i = 0; i < 1200; ++i) {
        store.upsertGroupRequest(Nt::GroupRequestInfo{
                .flag    = "group:100:" + std::to_string(i) + ":7:0",
                .seq     = std::to_string(i),
                .groupId = 100,
        });
        store.upsertDoubtFriendRequest(
                Nt::FriendRequestInfo{
                        .flag         = "doubt:" + std::to_string(i),
                        .initiatorUid = "u_doubt_" + std::to_string(i),
                },
                "999");
        store.upsertFriendRequest(
                Nt::FriendRequestInfo{
                        .flag         = "friend:" + std::to_string(i),
                        .initiatorUid = "u_friend_" + std::to_string(i),
                },
                true);
    }
    CHECK(store.listGroupRequests().size() <= 1024);
    CHECK(!store.getGroupRequest("group:100:0:7:0").has_value());
    CHECK(store.getGroupRequest("group:100:1199:7:0").has_value());
    CHECK(store.listDoubtFriendRequests().size() <= 1024);
    CHECK(store.getDoubtFriendGroupCode("u_doubt_0").empty());
    CHECK(store.getDoubtFriendGroupCode("u_doubt_1199") == "999");
    CHECK(store.listFriendRequests().size() <= 1024);

    for (std::int64_t gid = 1; gid <= 200; ++gid) {
        Nt::GroupMemberInfo muted{.groupId = gid, .uid = "u_m", .shutUpTimestamp = 999999};
        (void) store.syncGroupShutUpMembers(gid, {muted});
        (void) store.upsertGroupMemberSnapshot(gid, muted);
    }
    CHECK(!store.getGroupMemberSnapshot(1, "u_m").has_value());
    CHECK(store.getGroupMemberSnapshot(200, "u_m").has_value());

    store.removeGroupMemberSnapshot(200, "u_m");
    CHECK(!store.getGroupMemberSnapshot(200, "u_m").has_value());
    store.setGroupAnnouncements(200, {Nt::GroupAnnouncementInfo{.noticeId = "a1", .content = "hi"}});
    CHECK(store.getGroupAnnouncements(200).has_value());
    store.clearGroups();
    CHECK(!store.getGroupAnnouncements(200).has_value());
    CHECK(!store.getGroupMemberSnapshot(199, "u_m").has_value());

    store.recordUidUin("u_old_id", 555001);
    store.recordUidUin("u_new_id", 555001);
    CHECK(store.getUin("u_old_id") == 0);
    CHECK(store.getUin("u_new_id") == 555001);
    CHECK(store.getUid(555001) == "u_new_id");

    store.recordMediaElement(StoredMediaElement{
            .msgId       = "m_sec",
            .elementId   = "e_sec",
            .elementType = 2,
            .fileUuid    = "uuid_v1",
            .fileName    = "old_name.png",
            .md5         = "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa",
    });
    store.recordMediaElement(StoredMediaElement{
            .msgId       = "m_sec",
            .elementId   = "e_sec",
            .elementType = 2,
            .fileUuid    = "uuid_v1",
            .fileName    = "new_name.png",
            .md5         = "bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb",
    });
    CHECK(!store.lookupMediaElement("old_name.png").has_value());
    CHECK(!store.lookupMediaElement("aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa").has_value());
    CHECK(store.lookupMediaElement("new_name.png").has_value());
    CHECK(store.lookupMediaElement("bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb").has_value());

    store.setSelfAccount(111111, "u_acc_1", "Acc1", true);
    store.upsertGroup(Nt::GroupInfo{.groupId = 7777, .groupCode = "7777", .groupName = "G1"});
    CHECK(store.getGroup(7777).has_value());
    store.setSelfAccount(222222, "u_acc_2", "Acc2", true);
    CHECK(!store.getGroup(7777).has_value());
    CHECK(store.getSelfAccount().uin == 222222);

    {
        DeadlineTimer timer;
        const auto    longId = timer.schedule(60'000, [] {});
        for (int i = 0; i < 300; ++i) {
            const auto id = timer.schedule(30'000, [] {});
            timer.cancel(id);
        }
        timer.cancel(longId);
        timer.shutdown();
    }

    store.reset();
}

void testRmFileBizTypesAndMultiForwardImageMsgInfo() {
    CHECK(static_cast<std::int32_t>(Protocol::ResolveRmFileBizType(false, Protocol::RmFileMediaKind::File)) == 1);
    CHECK(static_cast<std::int32_t>(Protocol::ResolveRmFileBizType(true, Protocol::RmFileMediaKind::File)) == 2);
    CHECK(static_cast<std::int32_t>(Protocol::ResolveRmFileBizType(false, Protocol::RmFileMediaKind::Image)) == 3);
    CHECK(static_cast<std::int32_t>(Protocol::ResolveRmFileBizType(true, Protocol::RmFileMediaKind::Image)) == 4);
    CHECK(static_cast<std::int32_t>(Protocol::ResolveRmFileBizType(false, Protocol::RmFileMediaKind::Video)) == 6);
    CHECK(static_cast<std::int32_t>(Protocol::ResolveRmFileBizType(true, Protocol::RmFileMediaKind::Video)) == 7);
    CHECK(static_cast<std::int32_t>(Protocol::ResolveRmFileBizType(false, Protocol::RmFileMediaKind::Voice)) == 8);
    CHECK(static_cast<std::int32_t>(Protocol::ResolveRmFileBizType(true, Protocol::RmFileMediaKind::Voice)) == 9);

    CHECK(Protocol::EncodeMultiForwardImageMsgInfo(Protocol::MultiForwardImageMsgInfoInput{}).empty());
    CHECK(!Protocol::LooksLikeRichMediaMsgInfoProto({}));
    const std::string asciiOk = "ok";
    CHECK(!Protocol::LooksLikeRichMediaMsgInfoProto(
            std::span<const std::uint8_t>{reinterpret_cast<const std::uint8_t*>(asciiOk.data()), asciiOk.size()}));
    const std::string asciiSuccess = "success";
    CHECK(!Protocol::LooksLikeRichMediaMsgInfoProto(std::span<const std::uint8_t>{
            reinterpret_cast<const std::uint8_t*>(asciiSuccess.data()), asciiSuccess.size()}));
    const std::array<std::uint8_t, 3> malformed{0x0Au, 0x10u, 0x01u};
    CHECK(!Protocol::LooksLikeRichMediaMsgInfoProto(malformed));

    const auto grpEncoded = Protocol::EncodeMultiForwardImageMsgInfo(Protocol::MultiForwardImageMsgInfoInput{
            .isGroup   = true,
            .fileUuid  = "grp-uuid-1",
            .md5Hex    = "0123456789abcdef0123456789abcdef",
            .sha1Hex   = "0123456789abcdef0123456789abcdef01234567",
            .fileName  = "card.png",
            .fileSize  = 123456,
            .width     = 1200,
            .height    = 2400,
            .picFormat = 1001,
            .subType   = 0,
            .summary   = "[卡片]",
    });
    CHECK(Protocol::LooksLikeRichMediaMsgInfoProto(grpEncoded));
    const auto grpBody = ProtoReader::findBytes(grpEncoded, 1);
    CHECK(grpBody.has_value());
    const auto grpIdx = ProtoReader::findBytes(*grpBody, 1);
    CHECK(grpIdx.has_value());
    CHECK(ProtoReader::findString(*grpIdx, 2) == "grp-uuid-1");
    CHECK(ProtoReader::findVarint(*grpIdx, 3) == 1u);
    CHECK(ProtoReader::findVarint(*grpIdx, 5) == 2678400u);
    const auto grpInfo = ProtoReader::findBytes(*grpIdx, 1);
    CHECK(grpInfo.has_value());
    CHECK(ProtoReader::findVarint(*grpInfo, 1) == 123456u);
    CHECK(ProtoReader::findString(*grpInfo, 2) == "0123456789abcdef0123456789abcdef");
    CHECK(ProtoReader::findString(*grpInfo, 3) == "0123456789abcdef0123456789abcdef01234567");
    CHECK(ProtoReader::findString(*grpInfo, 4) == "card.png");
    const auto grpType = ProtoReader::findBytes(*grpInfo, 5);
    CHECK(grpType.has_value());
    CHECK(ProtoReader::findVarint(*grpType, 1) == 1u);
    CHECK(ProtoReader::findVarint(*grpType, 2) == 1001u);
    CHECK(ProtoReader::findVarint(*grpInfo, 6) == 1200u);
    CHECK(ProtoReader::findVarint(*grpInfo, 7) == 2400u);
    CHECK(ProtoReader::findVarint(*grpInfo, 9) == 1u);
    const auto grpPic = ProtoReader::findBytes(*grpBody, 2);
    CHECK(grpPic.has_value());
    CHECK(ProtoReader::findString(*grpPic, 1) == "/download?appid=1407&fileid=grp-uuid-1");
    CHECK(ProtoReader::findString(*grpPic, 3) == "multimedia.nt.qq.com.cn");
    CHECK(ProtoReader::findVarint(*grpBody, 5) == 1u);
    const auto grpExtBiz = ProtoReader::findBytes(grpEncoded, 2);
    CHECK(grpExtBiz.has_value());
    CHECK(ProtoReader::findVarint(*grpExtBiz, 10) == 0u);
    const auto grpPicExt = ProtoReader::findBytes(*grpExtBiz, 1);
    CHECK(grpPicExt.has_value());
    CHECK(ProtoReader::findVarint(*grpPicExt, 1) == 0u);
    CHECK(ProtoReader::findString(*grpPicExt, 2) == "[卡片]");
    CHECK(ProtoReader::findVarint(*grpPicExt, 1001) == 2u);
    CHECK(ProtoReader::findVarint(*grpPicExt, 1002) == 2u);
    CHECK(ProtoReader::findVarint(*grpPicExt, 1003) == 574859779u);

    const auto c2cEncoded = Protocol::EncodeMultiForwardImageMsgInfo(Protocol::MultiForwardImageMsgInfoInput{
            .isGroup   = false,
            .fileUuid  = "c2c-uuid-1",
            .md5Hex    = "abcdefabcdefabcdefabcdefabcdefab",
            .sha1Hex   = "abcdefabcdefabcdefabcdefabcdefabcdefabcd",
            .fileName  = "photo.jpg",
            .fileSize  = 65432,
            .width     = 800,
            .height    = 600,
            .picFormat = 1000,
            .subType   = 1,
            .summary   = "",
    });
    CHECK(Protocol::LooksLikeRichMediaMsgInfoProto(c2cEncoded));
    const auto c2cBody = ProtoReader::findBytes(c2cEncoded, 1);
    CHECK(c2cBody.has_value());
    const auto c2cIdx = ProtoReader::findBytes(*c2cBody, 1);
    CHECK(c2cIdx.has_value());
    CHECK(ProtoReader::findVarint(*c2cIdx, 5) == 157680000u);
    const auto c2cPic = ProtoReader::findBytes(*c2cBody, 2);
    CHECK(c2cPic.has_value());
    CHECK(ProtoReader::findString(*c2cPic, 1) == "/download?appid=1406&fileid=c2c-uuid-1");
    const auto c2cExtBiz = ProtoReader::findBytes(c2cEncoded, 2);
    CHECK(c2cExtBiz.has_value());
    CHECK(ProtoReader::findVarint(*c2cExtBiz, 10) == 1u);
    const auto c2cPicExt = ProtoReader::findBytes(*c2cExtBiz, 1);
    CHECK(c2cPicExt.has_value());
    CHECK(ProtoReader::findVarint(*c2cPicExt, 1) == 1u);
    CHECK(ProtoReader::findVarint(*c2cPicExt, 1001) == 1u);
    CHECK(ProtoReader::findVarint(*c2cPicExt, 1002) == 1u);
    CHECK(!ProtoReader::findVarint(*c2cPicExt, 1003).has_value());
}

void testNtStoreRequestUinPatching() {
    auto& store = NtStore::instance();
    store.reset();

    constexpr std::string_view kGroupFlag = "group:684302733:123:7:0";
    store.upsertGroupRequest(CloverNT::Nt::GroupRequestInfo{
            .flag         = std::string{kGroupFlag},
            .seq          = "123",
            .groupId      = 684302733,
            .subType      = "add",
            .initiatorUid = "u_stranger_1",
            .initiatorUin = 0,
            .invitorUid   = "u_invitor_1",
            .invitorUin   = 0,
            .actorUin     = 0,
            .state        = 1,
    });
    CHECK(store.patchGroupRequestUins(kGroupFlag, 123456, 0, 0));
    auto groupReq = store.getGroupRequest(kGroupFlag);
    CHECK(groupReq.has_value());
    CHECK(groupReq->initiatorUin == 123456);
    CHECK(groupReq->invitorUin == 0);
    CHECK(groupReq->actorUin == 0);
    CHECK(groupReq->state == 1);

    CHECK(store.patchGroupRequestUins(kGroupFlag, 999999, 654321, 777777));
    groupReq = store.getGroupRequest(kGroupFlag);
    CHECK(groupReq.has_value());
    CHECK(groupReq->initiatorUin == 123456);
    CHECK(groupReq->invitorUin == 654321);
    CHECK(groupReq->actorUin == 777777);

    CHECK(!store.patchGroupRequestUins(kGroupFlag, 888888, 888888, 888888));
    store.removeGroupRequest(kGroupFlag);
    CHECK(!store.patchGroupRequestUins(kGroupFlag, 111111, 222222, 333333));
    CHECK(!store.getGroupRequest(kGroupFlag).has_value());

    constexpr std::string_view kPendingFriendFlag    = "friend:u_friend_pending:100";
    constexpr std::string_view kNonPendingFriendFlag = "friend:u_friend_done:101";
    store.upsertFriendRequest(
            CloverNT::Nt::FriendRequestInfo{
                    .flag         = std::string{kPendingFriendFlag},
                    .initiatorUid = "u_friend_pending",
                    .initiatorUin = 0,
                    .state        = 1,
            },
            true);
    store.upsertFriendRequest(
            CloverNT::Nt::FriendRequestInfo{
                    .flag         = std::string{kNonPendingFriendFlag},
                    .initiatorUid = "u_friend_done",
                    .initiatorUin = 0,
                    .state        = 2,
            },
            false);

    CHECK(store.patchFriendRequestUin(kPendingFriendFlag, 234567));
    CHECK(store.patchFriendRequestUin(kNonPendingFriendFlag, 345678));
    CHECK(!store.patchFriendRequestUin(kPendingFriendFlag, 999999));

    const auto pending = store.listPendingFriendRequests();
    CHECK(pending.size() == 1u);
    CHECK(pending[0].flag == kPendingFriendFlag);
    CHECK(pending[0].initiatorUin == 234567);

    const auto nonPending = store.getFriendRequest(kNonPendingFriendFlag);
    CHECK(nonPending.has_value());
    CHECK(nonPending->initiatorUin == 345678);

    store.removeFriendRequest(kPendingFriendFlag);
    CHECK(!store.patchFriendRequestUin(kPendingFriendFlag, 444444));
    CHECK(!store.getFriendRequest(kPendingFriendFlag).has_value());

    store.reset();
}

} // namespace

int main() {
    return Test::RunSuite("CloverNtProtocolTests", [] {
        testProtoWireAndControlledFallbacks();
        testHashesMediaAndQrRenderer();
        testNtStoreMediaIndexAndSnapshots();
        testMessageBuilderAndDomainServices();
        TestMessageSegmentVariantAndProtoCodec();
        testEmbeddedMultiForwardExtractionAndRemapping();
        testVasProtocolCodecsAndHelpers();
        TestNtStoreSkeyAndCorrelator();
        TestNtStoreAndCorrelatorLeakRegressions();
        testNtStoreRequestUinPatching();
        testRmFileBizTypesAndMultiForwardImageMsgInfo();
    });
}
