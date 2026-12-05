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

    const auto winClientInfo   = PacketFallback::encodeLongMsgClientInfo(true);
    const auto linuxClientInfo = PacketFallback::encodeLongMsgClientInfo(false);
    assert(ProtoReader::findVarint(winClientInfo, 1) == 3u && ProtoReader::findVarint(winClientInfo, 3) == 3u);
    assert(ProtoReader::findVarint(linuxClientInfo, 1) == 4u && ProtoReader::findVarint(linuxClientInfo, 3) == 7u);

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

} // namespace

int main() {
    testProtoWireAndControlledFallbacks();
    testHashesMediaAndQrRenderer();
    testNtStoreMediaIndexAndSnapshots();
    testMessageBuilderAndDomainServices();
    std::println("[CloverNtProtocolTests] All protocol, media, store, snapshot, and 20-domain service tests passed.");
    return 0;
}
