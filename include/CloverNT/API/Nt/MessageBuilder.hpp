#pragma once

#include <CloverNT/API/Macros.hpp>
#include <CloverNT/API/Nt/Segments.hpp>

#include <concepts>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace CloverNT::Nt {

[[nodiscard]] CloverNT_API auto encodeForwardNodesJson(std::span<const ForwardNode> nodes) -> std::string;
[[nodiscard]] CloverNT_API auto decodeForwardNodesJson(std::string_view jsonText) -> std::vector<ForwardNode>;

class MessageBuilder {
public:
    MessageBuilder() = default;

    auto text(std::string value) -> MessageBuilder& {
        mSegments.push_back(toSegment(TextSeg{.text = std::move(value)}));
        return *this;
    }

    auto at(const std::int64_t uin, std::string name = {}) -> MessageBuilder& {
        mSegments.push_back(toSegment(AtSeg{.uin = uin, .uid = {}, .name = std::move(name)}));
        return *this;
    }

    auto atUid(std::string uid, std::string name = {}) -> MessageBuilder& {
        mSegments.push_back(toSegment(AtSeg{.uin = 0, .uid = std::move(uid), .name = std::move(name)}));
        return *this;
    }

    auto atAll() -> MessageBuilder& {
        mSegments.push_back(toSegment(AtAllSeg{}));
        return *this;
    }

    auto face(const std::int32_t id, const bool isLarge = false) -> MessageBuilder& {
        mSegments.push_back(toSegment(FaceSeg{.id = id, .name = {}, .isLarge = isLarge}));
        return *this;
    }

    auto marketFace(std::string emojiId, const std::int32_t emojiPackageId, std::string key, std::string summary = {})
            -> MessageBuilder& {
        mSegments.push_back(toSegment(MarketFaceSeg{
                .emojiId        = std::move(emojiId),
                .emojiPackageId = emojiPackageId,
                .key            = std::move(key),
                .summary        = std::move(summary),
        }));
        return *this;
    }

    auto reply(const std::int32_t messageId) -> MessageBuilder& {
        mSegments.push_back(toSegment(ReplySeg{.messageId = messageId}));
        return *this;
    }

    auto replyMsgId(std::string msgId, const std::int64_t msgSeq = 0) -> MessageBuilder& {
        mSegments.push_back(toSegment(ReplySeg{.messageId = 0, .msgId = std::move(msgId), .msgSeq = msgSeq}));
        return *this;
    }

    auto image(std::string file, std::string summary = {}, const std::int32_t subType = 0) -> MessageBuilder& {
        mSegments.push_back(
                toSegment(ImageSeg{.file = std::move(file), .subType = subType, .summary = std::move(summary)}));
        return *this;
    }

    auto record(std::string file, const bool magic = false) -> MessageBuilder& {
        mSegments.push_back(toSegment(RecordSeg{.file = std::move(file), .magic = magic}));
        return *this;
    }

    auto video(std::string file, std::string thumb = {}) -> MessageBuilder& {
        mSegments.push_back(toSegment(VideoSeg{.file = std::move(file), .thumb = std::move(thumb)}));
        return *this;
    }

    auto file(std::string file, std::string name = {}) -> MessageBuilder& {
        mSegments.push_back(toSegment(FileSeg{.file = std::move(file), .name = std::move(name)}));
        return *this;
    }

    auto json(std::string data) -> MessageBuilder& {
        mSegments.push_back(toSegment(JsonSeg{.data = std::move(data)}));
        return *this;
    }

    auto xml(std::string data, const std::int32_t serviceId = 60) -> MessageBuilder& {
        mSegments.push_back(toSegment(XmlSeg{.data = std::move(data), .serviceId = serviceId}));
        return *this;
    }

    auto markdown(std::string content) -> MessageBuilder& {
        mSegments.push_back(toSegment(MarkdownSeg{.content = std::move(content)}));
        return *this;
    }

    auto dice(const std::int32_t value = 0) -> MessageBuilder& {
        mSegments.push_back(toSegment(DiceSeg{.value = value}));
        return *this;
    }

    auto rps(const std::int32_t value = 0) -> MessageBuilder& {
        mSegments.push_back(toSegment(RpsSeg{.value = value}));
        return *this;
    }

    auto poke(const std::int32_t pokeType = 1, const std::int32_t pokeId = 0, const std::int32_t strength = 0)
            -> MessageBuilder& {
        mSegments.push_back(toSegment(PokeSeg{.pokeType = pokeType, .pokeId = pokeId, .strength = strength}));
        return *this;
    }

    auto location(const double lat, const double lon, std::string title = {}, std::string address = {})
            -> MessageBuilder& {
        mSegments.push_back(toSegment(
                LocationSeg{.lat = lat, .lon = lon, .title = std::move(title), .address = std::move(address)}));
        return *this;
    }

    auto music(std::string platform, std::string id) -> MessageBuilder& {
        mSegments.push_back(toSegment(MusicSeg{.platform = std::move(platform), .id = std::move(id)}));
        return *this;
    }

    auto
    customMusic(std::string url, std::string audio, std::string title, std::string content = {}, std::string image = {})
            -> MessageBuilder& {
        mSegments.push_back(toSegment(MusicSeg{
                .platform = "custom",
                .url      = std::move(url),
                .audio    = std::move(audio),
                .title    = std::move(title),
                .content  = std::move(content),
                .image    = std::move(image),
        }));
        return *this;
    }

    auto contact(std::string contactType, const std::int64_t id) -> MessageBuilder& {
        mSegments.push_back(toSegment(ContactSeg{.contactType = std::move(contactType), .id = id}));
        return *this;
    }

    auto forward(std::span<const ForwardNode> nodes,
                 std::string                  prompt  = {},
                 std::string                  summary = {},
                 std::string                  source  = {}) -> MessageBuilder& {
        MessageSegment seg;
        seg.type = "forward";
        if (!prompt.empty()) {
            seg.text = std::move(prompt);
        }
        if (!summary.empty()) {
            seg.summary = std::move(summary);
        }
        std::map<std::string, std::string> ex{{"nodesJson", encodeForwardNodesJson(nodes)}};
        if (!source.empty()) {
            ex["source"] = std::move(source);
        }
        seg.extra = std::move(ex);
        mSegments.push_back(std::move(seg));
        return *this;
    }

    auto forwardResId(std::string resid) -> MessageBuilder& {
        MessageSegment seg;
        seg.type = "forward";
        seg.id   = std::move(resid);
        mSegments.push_back(std::move(seg));
        return *this;
    }

    auto add(MessageSegment segment) -> MessageBuilder& {
        mSegments.push_back(std::move(segment));
        return *this;
    }

    template <class SegT>
        requires requires(SegT&& s) {
            { toSegment(std::forward<SegT>(s)) } -> std::same_as<MessageSegment>;
        }
    auto add(SegT&& seg) -> MessageBuilder& {
        mSegments.push_back(toSegment(std::forward<SegT>(seg)));
        return *this;
    }

    [[nodiscard]] auto segments() const noexcept -> const std::vector<MessageSegment>& {
        return mSegments;
    }

    [[nodiscard]] auto build() const -> std::vector<MessageSegment> {
        return mSegments;
    }

    void clear() noexcept {
        mSegments.clear();
    }

    [[nodiscard]] auto size() const noexcept -> std::size_t {
        return mSegments.size();
    }

    [[nodiscard]] bool empty() const noexcept {
        return mSegments.empty();
    }

private:
    std::vector<MessageSegment> mSegments;
};

class SendableMessage {
public:
    SendableMessage() = default;

    // ReSharper disable CppNonExplicitConvertingConstructor
    SendableMessage(const char* text)
        : mSegments{toSegment(TextSeg{.text = text != nullptr ? std::string{text} : std::string{}})} {}
    SendableMessage(std::string_view text) : mSegments{toSegment(TextSeg{.text = std::string{text}})} {}
    SendableMessage(std::string text) : mSegments{toSegment(TextSeg{.text = std::move(text)})} {}
    SendableMessage(MessageSegment seg) : mSegments{std::move(seg)} {}
    SendableMessage(std::vector<MessageSegment> segs) : mSegments(std::move(segs)) {}
    SendableMessage(const MessageBuilder& builder) : mSegments(builder.build()) {}
    SendableMessage(MessageBuilder&& builder) : mSegments(builder.build()) {}

    template <class SegT>
        requires requires(SegT&& s) {
            { toSegment(std::forward<SegT>(s)) } -> std::same_as<MessageSegment>;
        }
    SendableMessage(SegT&& seg) : mSegments{toSegment(std::forward<SegT>(seg))} {}
    // ReSharper restore CppNonExplicitConvertingConstructor

    [[nodiscard]] auto segments() const noexcept -> const std::vector<MessageSegment>& {
        return mSegments;
    }

    [[nodiscard]] auto take() && noexcept -> std::vector<MessageSegment> {
        return std::move(mSegments);
    }

private:
    std::vector<MessageSegment> mSegments;
};

} // namespace CloverNT::Nt
