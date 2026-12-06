#include <CloverNT/Core/Bindings/Nt/CommonBinding.hpp>
#include <CloverNT/Core/Nt/Session/NtSessionBridge.hpp>

#include <charconv>
#include <cmath>
#include <map>
#include <string>
#include <utility>
#include <vector>

namespace CloverNT::Core::Modules::bridge {

namespace {

    [[nodiscard]] auto parseSingleJsSegment(Alka::ConvertCtx& cx, const v8::Local<v8::Value> val)
            -> Alka::Result<Nt::MessageSegment> {
        auto* const iso = cx.mIsolate;
        const auto  ctx = cx.mContext;
        if (val->IsString()) {
            return Nt::toSegment(Nt::TextSeg{.text = NtEngine::toUtf8(iso, val)});
        }
        if (!val->IsObject() || val->IsArray()) {
            return std::unexpected(
                    Alka::ConvertError::typeMismatch("MessageSegment object", Alka::describeJsValue(val)));
        }

        const auto obj      = val.As<v8::Object>();
        const auto typeProp = NtEngine::getProp(ctx, obj, "type");
        if (typeProp.IsEmpty() || !typeProp->IsString()) {
            return std::unexpected(Alka::ConvertError{"MessageSegment requires a string 'type' property"});
        }
        const std::string type = NtEngine::toUtf8(iso, typeProp);

        if (type == "text") {
            return Nt::toSegment(Nt::TextSeg{.text = NtEngine::toUtf8(iso, NtEngine::getProp(ctx, obj, "text"))});
        }
        if (type == "atAll") {
            return Nt::toSegment(Nt::AtAllSeg{});
        }
        if (type == "at") {
            return Nt::toSegment(Nt::AtSeg{
                    .uin  = NtEngine::toInt64(ctx, NtEngine::getProp(ctx, obj, "uin")),
                    .uid  = NtEngine::toUtf8(iso, NtEngine::getProp(ctx, obj, "uid")),
                    .name = NtEngine::toUtf8(iso, NtEngine::getProp(ctx, obj, "name")),
            });
        }
        if (type == "face") {
            return Nt::toSegment(Nt::FaceSeg{
                    .id      = NtEngine::toInt32(ctx, NtEngine::getProp(ctx, obj, "id")),
                    .name    = NtEngine::toUtf8(iso, NtEngine::getProp(ctx, obj, "name")),
                    .isLarge = NtEngine::toBool(iso, NtEngine::getProp(ctx, obj, "isLarge")) ||
                               NtEngine::toInt32(ctx, NtEngine::getProp(ctx, obj, "subType")) == 1,
            });
        }
        if (type == "marketFace") {
            auto emojiId = NtEngine::toUtf8(iso, NtEngine::getProp(ctx, obj, "emojiId"));
            if (emojiId.empty())
                emojiId = NtEngine::toUtf8(iso, NtEngine::getProp(ctx, obj, "id"));
            auto key = NtEngine::toUtf8(iso, NtEngine::getProp(ctx, obj, "key"));
            if (key.empty())
                key = NtEngine::toUtf8(iso, NtEngine::getProp(ctx, obj, "md5"));
            const auto pkgId = NtEngine::toInt32(ctx,
                                                 NtEngine::getProp(ctx, obj, "emojiPackageId"),
                                                 NtEngine::toInt32(ctx, NtEngine::getProp(ctx, obj, "width")));
            return Nt::toSegment(Nt::MarketFaceSeg{
                    .emojiId        = std::move(emojiId),
                    .emojiPackageId = pkgId,
                    .key            = std::move(key),
                    .summary        = NtEngine::toUtf8(iso, NtEngine::getProp(ctx, obj, "summary")),
            });
        }
        if (type == "reply") {
            std::int32_t messageId = 0;
            if (const auto midProp = NtEngine::getProp(ctx, obj, "messageId");
                !midProp.IsEmpty() && !midProp->IsUndefined() && !midProp->IsNull()) {
                if (const auto parsed = NtEngine::toInt64(ctx, midProp, 0); parsed > 0 && parsed <= INT32_MAX) {
                    messageId = static_cast<std::int32_t>(parsed);
                }
            }
            auto msgId = NtEngine::toUtf8(iso, NtEngine::getProp(ctx, obj, "msgId"));
            if (const auto idProp = NtEngine::getProp(ctx, obj, "id");
                !idProp.IsEmpty() && !idProp->IsUndefined() && !idProp->IsNull()) {
                const auto   idStr      = NtEngine::toUtf8(iso, idProp);
                std::int64_t parsedId   = 0;
                bool         isExactInt = !idStr.empty();
                if (isExactInt) {
                    const auto* begin    = idStr.data();
                    const auto* end      = idStr.data() + idStr.size();
                    const auto [ptr, ec] = std::from_chars(begin, end, parsedId);
                    isExactInt           = ec == std::errc{} && ptr == end;
                }
                if (messageId == 0 && isExactInt && parsedId > 0 && parsedId <= INT32_MAX) {
                    messageId = static_cast<std::int32_t>(parsedId);
                } else if (msgId.empty() && !idStr.empty()) {
                    msgId = idStr;
                }
            }
            return Nt::toSegment(Nt::ReplySeg{
                    .messageId = messageId,
                    .msgId     = std::move(msgId),
                    .msgSeq    = NtEngine::toInt64(ctx,
                                                   NtEngine::getProp(ctx, obj, "msgSeq"),
                                                   NtEngine::toInt64(ctx, NtEngine::getProp(ctx, obj, "size"))),
                    .senderUin = NtEngine::toInt64(ctx, NtEngine::getProp(ctx, obj, "uin")),
                    .senderUid = NtEngine::toUtf8(iso, NtEngine::getProp(ctx, obj, "uid")),
            });
        }
        if (type == "json") {
            auto data = NtEngine::toUtf8(iso, NtEngine::getProp(ctx, obj, "data"));
            if (data.empty())
                data = NtEngine::toUtf8(iso, NtEngine::getProp(ctx, obj, "text"));
            return Nt::toSegment(Nt::JsonSeg{.data = std::move(data)});
        }
        if (type == "xml") {
            auto data = NtEngine::toUtf8(iso, NtEngine::getProp(ctx, obj, "data"));
            if (data.empty())
                data = NtEngine::toUtf8(iso, NtEngine::getProp(ctx, obj, "text"));
            const auto svcId = NtEngine::toInt32(ctx,
                                                 NtEngine::getProp(ctx, obj, "serviceId"),
                                                 NtEngine::toInt32(ctx, NtEngine::getProp(ctx, obj, "subType"), 60));
            return Nt::toSegment(Nt::XmlSeg{.data = std::move(data), .serviceId = svcId});
        }
        if (type == "markdown") {
            auto content = NtEngine::toUtf8(iso, NtEngine::getProp(ctx, obj, "content"));
            if (content.empty())
                content = NtEngine::toUtf8(iso, NtEngine::getProp(ctx, obj, "text"));
            return Nt::toSegment(Nt::MarkdownSeg{.content = std::move(content)});
        }
        if (type == "dice") {
            return Nt::toSegment(Nt::DiceSeg{
                    .value = NtEngine::toInt32(ctx,
                                               NtEngine::getProp(ctx, obj, "value"),
                                               NtEngine::toInt32(ctx, NtEngine::getProp(ctx, obj, "duration")))});
        }
        if (type == "rps") {
            return Nt::toSegment(Nt::RpsSeg{
                    .value = NtEngine::toInt32(ctx,
                                               NtEngine::getProp(ctx, obj, "value"),
                                               NtEngine::toInt32(ctx, NtEngine::getProp(ctx, obj, "duration")))});
        }
        if (type == "poke") {
            return Nt::toSegment(Nt::PokeSeg{
                    .pokeType = NtEngine::toInt32(ctx,
                                                  NtEngine::getProp(ctx, obj, "pokeType"),
                                                  NtEngine::toInt32(ctx, NtEngine::getProp(ctx, obj, "width"), 1)),
                    .pokeId   = NtEngine::toInt32(ctx,
                                                  NtEngine::getProp(ctx, obj, "pokeId"),
                                                  NtEngine::toInt32(ctx, NtEngine::getProp(ctx, obj, "height"), 0)),
                    .strength = NtEngine::toInt32(ctx,
                                                  NtEngine::getProp(ctx, obj, "strength"),
                                                  NtEngine::toInt32(ctx, NtEngine::getProp(ctx, obj, "duration"), 0)),
                    .name     = NtEngine::toUtf8(iso, NtEngine::getProp(ctx, obj, "name")),
            });
        }
        if (type == "location") {
            const auto latVal = NtEngine::getProp(ctx, obj, "lat");
            if (const auto lonVal = NtEngine::getProp(ctx, obj, "lon");
                !latVal.IsEmpty() && latVal->IsNumber() && !lonVal.IsEmpty() && lonVal->IsNumber()) {
                auto title = NtEngine::toUtf8(iso, NtEngine::getProp(ctx, obj, "title"));
                if (title.empty())
                    title = NtEngine::toUtf8(iso, NtEngine::getProp(ctx, obj, "name"));
                auto addr = NtEngine::toUtf8(iso, NtEngine::getProp(ctx, obj, "address"));
                if (addr.empty())
                    addr = NtEngine::toUtf8(iso, NtEngine::getProp(ctx, obj, "summary"));
                return Nt::toSegment(Nt::LocationSeg{
                        .lat     = latVal.As<v8::Number>()->Value(),
                        .lon     = lonVal.As<v8::Number>()->Value(),
                        .title   = std::move(title),
                        .address = std::move(addr),
                });
            }
        }
        if (type == "music") {
            if (const auto platVal = NtEngine::getProp(ctx, obj, "platform");
                !platVal.IsEmpty() && platVal->IsString()) {
                return Nt::toSegment(Nt::MusicSeg{
                        .platform = NtEngine::toUtf8(iso, platVal),
                        .id       = NtEngine::toUtf8(iso, NtEngine::getProp(ctx, obj, "id")),
                        .url      = NtEngine::toUtf8(iso, NtEngine::getProp(ctx, obj, "url")),
                        .audio    = NtEngine::toUtf8(iso, NtEngine::getProp(ctx, obj, "audio")),
                        .title    = NtEngine::toUtf8(iso, NtEngine::getProp(ctx, obj, "title")),
                        .content  = NtEngine::toUtf8(iso, NtEngine::getProp(ctx, obj, "content")),
                        .image    = NtEngine::toUtf8(iso, NtEngine::getProp(ctx, obj, "image")),
                });
            }
        }
        if (type == "contact") {
            if (const auto ctVal = NtEngine::getProp(ctx, obj, "contactType"); !ctVal.IsEmpty() && ctVal->IsString()) {
                return Nt::toSegment(Nt::ContactSeg{
                        .contactType = NtEngine::toUtf8(iso, ctVal),
                        .id          = NtEngine::toInt64(ctx,
                                                         NtEngine::getProp(ctx, obj, "id"),
                                                         NtEngine::toInt64(ctx, NtEngine::getProp(ctx, obj, "uin"))),
                        .title       = NtEngine::toUtf8(iso, NtEngine::getProp(ctx, obj, "title")),
                });
            }
        }
        if (type == "forward") {
            if (const auto nodesVal = NtEngine::getProp(ctx, obj, "nodes");
                !nodesVal.IsEmpty() && nodesVal->IsArray()) {
                auto nodesRes = Alka::fromJs<std::vector<Nt::ForwardNode>>(cx, nodesVal);
                if (!nodesRes) {
                    return std::unexpected(std::move(nodesRes).error());
                }
                Nt::MessageBuilder b;
                b.forward(*nodesRes,
                          NtEngine::toUtf8(iso, NtEngine::getProp(ctx, obj, "prompt")),
                          NtEngine::toUtf8(iso, NtEngine::getProp(ctx, obj, "summary")),
                          NtEngine::toUtf8(iso, NtEngine::getProp(ctx, obj, "source")));
                return b.segments().front();
            }
            if (const auto resid = NtEngine::toUtf8(iso, NtEngine::getProp(ctx, obj, "resid")); !resid.empty()) {
                Nt::MessageSegment seg;
                seg.type = "forward";
                seg.id   = resid;
                return seg;
            }
        }

        // Standard bound Record conversion for image / record / video / file / MessageSegment
        return Alka::fromJs<Nt::MessageSegment>(cx, val);
    }

} // namespace

auto parseJsUin(const Alka::ConvertCtx& cx, const v8::Local<v8::Value> value) -> Alka::Result<UinParam> {
    if (value.IsEmpty() || value->IsNull() || value->IsUndefined()) {
        return std::unexpected(
                Alka::ConvertError::typeMismatch("number or numeric string", Alka::describeJsValue(value)));
    }
    if (value->IsNumber()) {
        const double d = value.As<v8::Number>()->Value();
        if (!std::isfinite(d) || d < 0) {
            return std::unexpected(Alka::ConvertError{"UIN must be a non-negative integer"});
        }
        return UinParam{.value = static_cast<std::int64_t>(d)};
    }
    if (value->IsBigInt()) {
        bool       lossless = false;
        const auto v        = value.As<v8::BigInt>()->Int64Value(&lossless);
        return UinParam{.value = v};
    }
    if (value->IsString()) {
        const auto str = NtEngine::toUtf8(cx.mIsolate, value);
        try {
            std::size_t idx = 0;
            if (const auto parsed = std::stoll(str, &idx, 10); idx == str.size() && parsed >= 0) {
                return UinParam{.value = parsed};
            }
        } catch (...) {}
        return std::unexpected(Alka::ConvertError{"invalid numeric UIN string: '" + str + "'"});
    }
    return std::unexpected(Alka::ConvertError::typeMismatch("number or string", Alka::describeJsValue(value)));
}

auto parseJsSendable(Alka::ConvertCtx& cx, const v8::Local<v8::Value> value) -> Alka::Result<SendableParam> {
    if (value.IsEmpty() || value->IsNull() || value->IsUndefined()) {
        return std::unexpected(Alka::ConvertError::typeMismatch("Sendable message", Alka::describeJsValue(value)));
    }

    if (value->IsString()) {
        return SendableParam{.segments = {Nt::toSegment(Nt::TextSeg{.text = NtEngine::toUtf8(cx.mIsolate, value)})}};
    }

    v8::Local<v8::Value> effective = value;
    if (value->IsObject() && !value->IsArray()) {
        const auto obj      = value.As<v8::Object>();
        const auto buildFn  = NtEngine::getProp(cx.mContext, obj, "build");
        const auto segsProp = NtEngine::getProp(cx.mContext, obj, "segments");
        if (!buildFn.IsEmpty() && buildFn->IsFunction()) {
            v8::Local<v8::Value> built;
            if (buildFn.As<v8::Function>()->Call(cx.mContext, obj, 0, nullptr).ToLocal(&built)) {
                effective = built;
            }
        } else if (!segsProp.IsEmpty() && segsProp->IsArray()) {
            effective = segsProp;
        }
    }

    if (effective->IsArray()) {
        const auto    arr = effective.As<v8::Array>();
        SendableParam out;
        out.segments.reserve(arr->Length());
        for (std::uint32_t i = 0; i < arr->Length(); ++i) {
            v8::Local<v8::Value> elem;
            if (!arr->Get(cx.mContext, i).ToLocal(&elem)) {
                continue;
            }
            auto seg = parseSingleJsSegment(cx, elem);
            if (!seg) {
                return std::unexpected(Alka::ConvertError::forElement(std::move(seg).error(), i));
            }
            out.segments.push_back(std::move(*seg));
        }
        return out;
    }

    auto single = parseSingleJsSegment(cx, effective);
    if (!single) {
        return std::unexpected(std::move(single).error());
    }
    return SendableParam{.segments = {std::move(*single)}};
}

auto parseJsPeer(const Alka::ConvertCtx& cx, const v8::Local<v8::Value> value) -> Alka::Result<Nt::Peer> {
    if (value.IsEmpty() || !value->IsObject() || value->IsArray()) {
        return std::unexpected(Alka::ConvertError::typeMismatch("Peer object", Alka::describeJsValue(value)));
    }
    const auto obj = value.As<v8::Object>();
    const auto ct  = NtEngine::getProp(cx.mContext, obj, "chatType");
    const auto uid = NtEngine::getProp(cx.mContext, obj, "peerUid");
    if (ct.IsEmpty() || !ct->IsNumber() || uid.IsEmpty() ||
        (!uid->IsString() && !uid->IsNumber() && !uid->IsBigInt())) {
        return std::unexpected(Alka::ConvertError{"Peer requires numeric 'chatType' and 'peerUid'"});
    }
    return Nt::Peer{
            .chatType = NtEngine::toInt32(cx.mContext, ct, 1),
            .peerUid  = NtEngine::toUtf8(cx.mIsolate, uid),
            .guildId  = NtEngine::toUtf8(cx.mIsolate, NtEngine::getProp(cx.mContext, obj, "guildId")),
    };
}

auto toJsPeer(const Alka::ConvertCtx& cx, const Nt::Peer& value) -> v8::Local<v8::Value> {
    const auto obj = v8::Object::New(cx.mIsolate);
    NtEngine::setPropInt(cx.mContext, obj, "chatType", value.chatType);
    NtEngine::setPropStr(cx.mContext, obj, "peerUid", value.peerUid);
    NtEngine::setPropStr(cx.mContext, obj, "guildId", value.guildId);
    return obj;
}

auto parseJsForwardNode(Alka::ConvertCtx& cx, const v8::Local<v8::Value> value) -> Alka::Result<Nt::ForwardNode> {
    if (value.IsEmpty() || !value->IsObject() || value->IsArray()) {
        return std::unexpected(Alka::ConvertError::typeMismatch("ForwardNode object", Alka::describeJsValue(value)));
    }
    const auto      obj = value.As<v8::Object>();
    Nt::ForwardNode out;
    if (const auto uinVal = NtEngine::getProp(cx.mContext, obj, "senderUin");
        !uinVal.IsEmpty() && !uinVal->IsUndefined() && !uinVal->IsNull()) {
        if (auto uin = parseJsUin(cx, uinVal)) {
            out.senderUin = uin->value;
        }
    }
    out.senderUid  = NtEngine::toUtf8(cx.mIsolate, NtEngine::getProp(cx.mContext, obj, "senderUid"));
    out.senderName = NtEngine::toUtf8(cx.mIsolate, NtEngine::getProp(cx.mContext, obj, "senderName"));
    out.timestamp  = NtEngine::toInt64(cx.mContext, NtEngine::getProp(cx.mContext, obj, "timestamp"));
    out.messageId  = NtEngine::toInt32(cx.mContext, NtEngine::getProp(cx.mContext, obj, "messageId"));
    out.msgId      = NtEngine::toUtf8(cx.mIsolate, NtEngine::getProp(cx.mContext, obj, "msgId"));

    const auto segsVal = NtEngine::getProp(cx.mContext, obj, "segments");
    const auto contentVal =
            !segsVal.IsEmpty() && !segsVal->IsUndefined() ? segsVal : NtEngine::getProp(cx.mContext, obj, "content");
    if (!contentVal.IsEmpty() && !contentVal->IsUndefined() && !contentVal->IsNull()) {
        auto parsed = parseJsSendable(cx, contentVal);
        if (!parsed) {
            return std::unexpected(std::move(parsed).error());
        }
        out.segments = std::move(parsed->segments);
    }
    return out;
}

auto toJsForwardNode(Alka::ConvertCtx& cx, const Nt::ForwardNode& value) -> v8::Local<v8::Value> {
    const auto obj = v8::Object::New(cx.mIsolate);
    NtEngine::setPropInt(cx.mContext, obj, "senderUin", value.senderUin);
    NtEngine::setPropStr(cx.mContext, obj, "senderUid", value.senderUid);
    NtEngine::setPropStr(cx.mContext, obj, "senderName", value.senderName);
    NtEngine::setPropInt(cx.mContext, obj, "timestamp", value.timestamp);
    NtEngine::setPropInt(cx.mContext, obj, "messageId", value.messageId);
    NtEngine::setPropStr(cx.mContext, obj, "msgId", value.msgId);
    NtEngine::setProp(cx.mContext, obj, "segments", Alka::toJs(cx, value.segments));
    return obj;
}

auto parseJsOnlineStatus(const Alka::ConvertCtx& cx, const v8::Local<v8::Value> value)
        -> Alka::Result<Nt::OnlineStatusInfo> {
    if (value.IsEmpty() || !value->IsObject() || value->IsArray()) {
        return std::unexpected(
                Alka::ConvertError::typeMismatch("OnlineStatusInfo object", Alka::describeJsValue(value)));
    }
    const auto obj = value.As<v8::Object>();
    return Nt::OnlineStatusInfo{
            .status        = NtEngine::toInt32(cx.mContext, NtEngine::getProp(cx.mContext, obj, "status"), 10),
            .extStatus     = NtEngine::toInt32(cx.mContext, NtEngine::getProp(cx.mContext, obj, "extStatus"), 0),
            .batteryStatus = NtEngine::toInt32(cx.mContext, NtEngine::getProp(cx.mContext, obj, "batteryStatus"), 0),
            .customText    = NtEngine::toUtf8(cx.mIsolate, NtEngine::getProp(cx.mContext, obj, "customText")),
            .customFaceId  = NtEngine::toInt32(cx.mContext, NtEngine::getProp(cx.mContext, obj, "customFaceId"), 0),
    };
}

auto toJsOnlineStatus(const Alka::ConvertCtx& cx, const Nt::OnlineStatusInfo& value) -> v8::Local<v8::Value> {
    const auto obj = v8::Object::New(cx.mIsolate);
    NtEngine::setPropInt(cx.mContext, obj, "status", value.status);
    NtEngine::setPropInt(cx.mContext, obj, "extStatus", value.extStatus);
    NtEngine::setPropInt(cx.mContext, obj, "batteryStatus", value.batteryStatus);
    NtEngine::setPropStr(cx.mContext, obj, "customText", value.customText);
    NtEngine::setPropInt(cx.mContext, obj, "customFaceId", value.customFaceId);
    return obj;
}

} // namespace CloverNT::Core::Modules::bridge
