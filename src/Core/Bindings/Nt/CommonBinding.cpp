#include <CloverNT/Core/Bindings/Nt/CommonBinding.hpp>
#include <CloverNT/Core/Nt/Session/NtSessionBridge.hpp>

#include <charconv>
#include <climits>
#include <cmath>
#include <concepts>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

namespace CloverNT::Core::Bindings {

namespace {

    [[nodiscard]] auto GetStringOrAlias(v8::Isolate*                 iso,
                                        const v8::Local<v8::Context> ctx,
                                        const v8::Local<v8::Object>  obj,
                                        const std::string_view       primary,
                                        const std::string_view       fallback = {}) -> std::string {
        auto val = Nt::ToUtf8(iso, Nt::GetProperty(ctx, obj, primary));
        if (val.empty() && !fallback.empty()) {
            val = Nt::ToUtf8(iso, Nt::GetProperty(ctx, obj, fallback));
        }
        return val;
    }

    [[nodiscard]] auto GetExtraString(v8::Isolate*                 iso,
                                      const v8::Local<v8::Context> ctx,
                                      const v8::Local<v8::Object>  obj,
                                      const std::string_view       key) -> std::string {
        const auto exVal = Nt::GetProperty(ctx, obj, "extra");
        if (exVal.IsEmpty() || !exVal->IsObject() || exVal->IsArray()) {
            return {};
        }
        return Nt::ToUtf8(iso, Nt::GetProperty(ctx, exVal.As<v8::Object>(), key));
    }

    [[nodiscard]] auto
    ParseDoubleOrDefault(v8::Isolate* iso, const v8::Local<v8::Value> val, const double fallback = 0.0) -> double {
        if (!val.IsEmpty() && val->IsNumber()) {
            return val.As<v8::Number>()->Value();
        }
        if (!val.IsEmpty() && val->IsString()) {
            const auto str       = Nt::ToUtf8(iso, val);
            double     out       = fallback;
            const auto [ptr, ec] = std::from_chars(str.data(), str.data() + str.size(), out);
            if (ec == std::errc{} && ptr == str.data() + str.size()) {
                return out;
            }
        }
        return fallback;
    }

} // namespace

auto ParseJsMessageSegment(Alka::ConvertCtx& cx, const v8::Local<v8::Value> val)
        -> Alka::Result<CloverNT::Nt::MessageSegment> {
    auto* const iso = cx.mIsolate;
    const auto  ctx = cx.mContext;
    if (val.IsEmpty() || val->IsNull() || val->IsUndefined()) {
        return std::unexpected(Alka::ConvertError::typeMismatch("MessageSegment object", Alka::describeJsValue(val)));
    }
    if (val->IsString()) {
        return CloverNT::Nt::ToSegment(CloverNT::Nt::TextSeg{.text = Nt::ToUtf8(iso, val)});
    }
    if (!val->IsObject() || val->IsArray()) {
        return std::unexpected(Alka::ConvertError::typeMismatch("MessageSegment object", Alka::describeJsValue(val)));
    }

    const auto obj      = val.As<v8::Object>();
    const auto typeProp = Nt::GetProperty(ctx, obj, "type");
    if (typeProp.IsEmpty() || !typeProp->IsString()) {
        return std::unexpected(Alka::ConvertError{"MessageSegment requires a string 'type' property"});
    }
    const std::string type = Nt::ToUtf8(iso, typeProp);

    if (type == "text") {
        return CloverNT::Nt::ToSegment(
                CloverNT::Nt::TextSeg{.text = Nt::ToUtf8(iso, Nt::GetProperty(ctx, obj, "text"))});
    }
    if (type == "atAll") {
        return CloverNT::Nt::ToSegment(CloverNT::Nt::AtAllSeg{});
    }
    if (type == "at") {
        return CloverNT::Nt::ToSegment(CloverNT::Nt::AtSeg{
                .uin  = Nt::ToInt64(ctx, Nt::GetProperty(ctx, obj, "uin")),
                .uid  = Nt::ToUtf8(iso, Nt::GetProperty(ctx, obj, "uid")),
                .name = Nt::ToUtf8(iso, Nt::GetProperty(ctx, obj, "name")),
        });
    }
    if (type == "face") {
        return CloverNT::Nt::ToSegment(CloverNT::Nt::FaceSeg{
                .id      = Nt::ToInt32(ctx, Nt::GetProperty(ctx, obj, "id")),
                .name    = Nt::ToUtf8(iso, Nt::GetProperty(ctx, obj, "name")),
                .isLarge = Nt::ToBool(iso, Nt::GetProperty(ctx, obj, "isLarge")) ||
                           Nt::ToInt32(ctx, Nt::GetProperty(ctx, obj, "subType")) == 1,
        });
    }
    if (type == "marketFace") {
        const auto pkgId = Nt::ToInt32(
                ctx, Nt::GetProperty(ctx, obj, "emojiPackageId"), Nt::ToInt32(ctx, Nt::GetProperty(ctx, obj, "width")));
        std::int32_t imgW = 0;
        std::int32_t imgH = Nt::ToInt32(ctx, Nt::GetProperty(ctx, obj, "height"));
        if (const auto wProp = Nt::GetProperty(ctx, obj, "emojiPackageId"); !wProp.IsEmpty() && !wProp->IsUndefined()) {
            imgW = Nt::ToInt32(ctx, Nt::GetProperty(ctx, obj, "width"));
        }
        if (const auto exW = GetExtraString(iso, ctx, obj, "imageWidth"); !exW.empty()) {
            (void) std::from_chars(exW.data(), exW.data() + exW.size(), imgW);
        }
        if (const auto exH = GetExtraString(iso, ctx, obj, "imageHeight"); !exH.empty()) {
            (void) std::from_chars(exH.data(), exH.data() + exH.size(), imgH);
        }
        return CloverNT::Nt::ToSegment(CloverNT::Nt::MarketFaceSeg{
                .emojiId        = GetStringOrAlias(iso, ctx, obj, "emojiId", "id"),
                .emojiPackageId = pkgId,
                .key            = GetStringOrAlias(iso, ctx, obj, "key", "md5"),
                .summary        = Nt::ToUtf8(iso, Nt::GetProperty(ctx, obj, "summary")),
                .width          = imgW,
                .height         = imgH,
        });
    }
    if (type == "reply") {
        std::int32_t messageId = 0;
        if (const auto midProp = Nt::GetProperty(ctx, obj, "messageId");
            !midProp.IsEmpty() && !midProp->IsUndefined() && !midProp->IsNull()) {
            if (const auto parsed = Nt::ToInt64(ctx, midProp, 0); parsed > 0 && parsed <= std::numeric_limits<std::int32_t>::max()) {
                messageId = static_cast<std::int32_t>(parsed);
            }
        }
        auto msgId = Nt::ToUtf8(iso, Nt::GetProperty(ctx, obj, "msgId"));
        if (msgId.empty()) {
            msgId = GetExtraString(iso, ctx, obj, "msgId");
        }
        if (const auto idProp = Nt::GetProperty(ctx, obj, "id");
            !idProp.IsEmpty() && !idProp->IsUndefined() && !idProp->IsNull()) {
            const auto   idStr      = Nt::ToUtf8(iso, idProp);
            std::int64_t parsedId   = 0;
            bool         isExactInt = !idStr.empty();
            if (isExactInt) {
                const auto [ptr, ec] = std::from_chars(idStr.data(), idStr.data() + idStr.size(), parsedId);
                isExactInt           = ec == std::errc{} && ptr == idStr.data() + idStr.size();
            }
            if (messageId == 0 && isExactInt && parsedId > 0 && parsedId <= std::numeric_limits<std::int32_t>::max()) {
                messageId = static_cast<std::int32_t>(parsedId);
            } else if (msgId.empty() && !idStr.empty()) {
                msgId = idStr;
            }
        }
        return CloverNT::Nt::ToSegment(CloverNT::Nt::ReplySeg{
                .messageId = messageId,
                .msgId     = std::move(msgId),
                .msgSeq    = Nt::ToInt64(
                        ctx, Nt::GetProperty(ctx, obj, "msgSeq"), Nt::ToInt64(ctx, Nt::GetProperty(ctx, obj, "size"))),
                .senderUin = Nt::ToInt64(ctx,
                                         Nt::GetProperty(ctx, obj, "senderUin"),
                                         Nt::ToInt64(ctx, Nt::GetProperty(ctx, obj, "uin"))),
                .senderUid = GetStringOrAlias(iso, ctx, obj, "senderUid", "uid"),
                .text      = Nt::ToUtf8(iso, Nt::GetProperty(ctx, obj, "text")),
        });
    }
    if (type == "image") {
        auto path = Nt::ToUtf8(iso, Nt::GetProperty(ctx, obj, "path"));
        if (path.empty()) {
            path = GetExtraString(iso, ctx, obj, "path");
        }
        return CloverNT::Nt::ToSegment(CloverNT::Nt::ImageSeg{
                .file     = Nt::ToUtf8(iso, Nt::GetProperty(ctx, obj, "file")),
                .url      = Nt::ToUtf8(iso, Nt::GetProperty(ctx, obj, "url")),
                .path     = std::move(path),
                .md5      = Nt::ToUtf8(iso, Nt::GetProperty(ctx, obj, "md5")),
                .fileUuid = GetStringOrAlias(iso, ctx, obj, "fileUuid", "id"),
                .width    = Nt::ToInt32(ctx, Nt::GetProperty(ctx, obj, "width")),
                .height   = Nt::ToInt32(ctx, Nt::GetProperty(ctx, obj, "height")),
                .size     = Nt::ToInt64(ctx, Nt::GetProperty(ctx, obj, "size")),
                .subType  = Nt::ToInt32(ctx, Nt::GetProperty(ctx, obj, "subType")),
                .summary  = Nt::ToUtf8(iso, Nt::GetProperty(ctx, obj, "summary")),
        });
    }
    if (type == "voice") {
        auto path = Nt::ToUtf8(iso, Nt::GetProperty(ctx, obj, "path"));
        if (path.empty()) {
            path = GetExtraString(iso, ctx, obj, "path");
        }
        return CloverNT::Nt::ToSegment(CloverNT::Nt::VoiceSeg{
                .file     = Nt::ToUtf8(iso, Nt::GetProperty(ctx, obj, "file")),
                .url      = Nt::ToUtf8(iso, Nt::GetProperty(ctx, obj, "url")),
                .path     = std::move(path),
                .md5      = Nt::ToUtf8(iso, Nt::GetProperty(ctx, obj, "md5")),
                .fileUuid = GetStringOrAlias(iso, ctx, obj, "fileUuid", "id"),
                .duration = Nt::ToInt32(ctx, Nt::GetProperty(ctx, obj, "duration")),
                .size     = Nt::ToInt64(ctx, Nt::GetProperty(ctx, obj, "size")),
                .magic    = Nt::ToBool(iso, Nt::GetProperty(ctx, obj, "magic")) ||
                            Nt::ToInt32(ctx, Nt::GetProperty(ctx, obj, "subType")) == 1,
        });
    }
    if (type == "video") {
        auto path = Nt::ToUtf8(iso, Nt::GetProperty(ctx, obj, "path"));
        if (path.empty()) {
            path = GetExtraString(iso, ctx, obj, "path");
        }
        auto thumb = Nt::ToUtf8(iso, Nt::GetProperty(ctx, obj, "thumb"));
        if (thumb.empty()) {
            thumb = GetExtraString(iso, ctx, obj, "thumb");
        }
        return CloverNT::Nt::ToSegment(CloverNT::Nt::VideoSeg{
                .file     = Nt::ToUtf8(iso, Nt::GetProperty(ctx, obj, "file")),
                .thumb    = std::move(thumb),
                .url      = Nt::ToUtf8(iso, Nt::GetProperty(ctx, obj, "url")),
                .path     = std::move(path),
                .md5      = Nt::ToUtf8(iso, Nt::GetProperty(ctx, obj, "md5")),
                .fileUuid = GetStringOrAlias(iso, ctx, obj, "fileUuid", "id"),
                .duration = Nt::ToInt32(ctx, Nt::GetProperty(ctx, obj, "duration")),
                .width    = Nt::ToInt32(ctx, Nt::GetProperty(ctx, obj, "width")),
                .height   = Nt::ToInt32(ctx, Nt::GetProperty(ctx, obj, "height")),
                .size     = Nt::ToInt64(ctx, Nt::GetProperty(ctx, obj, "size")),
        });
    }
    if (type == "file") {
        auto path = Nt::ToUtf8(iso, Nt::GetProperty(ctx, obj, "path"));
        if (path.empty()) {
            path = GetExtraString(iso, ctx, obj, "path");
        }
        auto folderId = Nt::ToUtf8(iso, Nt::GetProperty(ctx, obj, "folderId"));
        if (folderId.empty()) {
            folderId = GetExtraString(iso, ctx, obj, "folderId");
        }
        return CloverNT::Nt::ToSegment(CloverNT::Nt::FileSeg{
                .file     = Nt::ToUtf8(iso, Nt::GetProperty(ctx, obj, "file")),
                .name     = Nt::ToUtf8(iso, Nt::GetProperty(ctx, obj, "name")),
                .url      = Nt::ToUtf8(iso, Nt::GetProperty(ctx, obj, "url")),
                .path     = std::move(path),
                .fileId   = GetStringOrAlias(iso, ctx, obj, "fileId", "id"),
                .md5      = Nt::ToUtf8(iso, Nt::GetProperty(ctx, obj, "md5")),
                .size     = Nt::ToInt64(ctx, Nt::GetProperty(ctx, obj, "size")),
                .folderId = std::move(folderId),
        });
    }
    if (type == "json") {
        return CloverNT::Nt::ToSegment(CloverNT::Nt::JsonSeg{.data = GetStringOrAlias(iso, ctx, obj, "data", "text")});
    }
    if (type == "xml") {
        const auto svcId = Nt::ToInt32(ctx,
                                       Nt::GetProperty(ctx, obj, "serviceId"),
                                       Nt::ToInt32(ctx, Nt::GetProperty(ctx, obj, "subType"), 60));
        return CloverNT::Nt::ToSegment(
                CloverNT::Nt::XmlSeg{.data = GetStringOrAlias(iso, ctx, obj, "data", "text"), .serviceId = svcId});
    }
    if (type == "markdown") {
        return CloverNT::Nt::ToSegment(
                CloverNT::Nt::MarkdownSeg{.content = GetStringOrAlias(iso, ctx, obj, "content", "text")});
    }
    if (type == "dice") {
        return CloverNT::Nt::ToSegment(
                CloverNT::Nt::DiceSeg{.value = Nt::ToInt32(ctx,
                                                           Nt::GetProperty(ctx, obj, "value"),
                                                           Nt::ToInt32(ctx, Nt::GetProperty(ctx, obj, "duration")))});
    }
    if (type == "rps") {
        return CloverNT::Nt::ToSegment(
                CloverNT::Nt::RpsSeg{.value = Nt::ToInt32(ctx,
                                                          Nt::GetProperty(ctx, obj, "value"),
                                                          Nt::ToInt32(ctx, Nt::GetProperty(ctx, obj, "duration")))});
    }
    if (type == "poke") {
        return CloverNT::Nt::ToSegment(CloverNT::Nt::PokeSeg{
                .pokeType = Nt::ToInt32(ctx,
                                        Nt::GetProperty(ctx, obj, "pokeType"),
                                        Nt::ToInt32(ctx, Nt::GetProperty(ctx, obj, "width"), 1)),
                .pokeId   = Nt::ToInt32(ctx,
                                        Nt::GetProperty(ctx, obj, "pokeId"),
                                        Nt::ToInt32(ctx, Nt::GetProperty(ctx, obj, "height"), 0)),
                .strength = Nt::ToInt32(ctx,
                                        Nt::GetProperty(ctx, obj, "strength"),
                                        Nt::ToInt32(ctx, Nt::GetProperty(ctx, obj, "duration"), 0)),
                .name     = Nt::ToUtf8(iso, Nt::GetProperty(ctx, obj, "name")),
        });
    }
    if (type == "location") {
        double lat = ParseDoubleOrDefault(iso, Nt::GetProperty(ctx, obj, "lat"), 0.0);
        double lon = ParseDoubleOrDefault(iso, Nt::GetProperty(ctx, obj, "lon"), 0.0);
        if (const auto exLat = GetExtraString(iso, ctx, obj, "lat"); !exLat.empty() && lat == 0.0) {
            (void) std::from_chars(exLat.data(), exLat.data() + exLat.size(), lat);
        }
        if (const auto exLon = GetExtraString(iso, ctx, obj, "lon"); !exLon.empty() && lon == 0.0) {
            (void) std::from_chars(exLon.data(), exLon.data() + exLon.size(), lon);
        }
        return CloverNT::Nt::ToSegment(CloverNT::Nt::LocationSeg{
                .lat     = lat,
                .lon     = lon,
                .title   = GetStringOrAlias(iso, ctx, obj, "title", "name"),
                .address = GetStringOrAlias(iso, ctx, obj, "address", "summary"),
        });
    }
    if (type == "music") {
        auto platform = Nt::ToUtf8(iso, Nt::GetProperty(ctx, obj, "platform"));
        if (platform.empty()) {
            platform = GetExtraString(iso, ctx, obj, "platform");
        }
        auto audio = Nt::ToUtf8(iso, Nt::GetProperty(ctx, obj, "audio"));
        if (audio.empty()) {
            audio = GetExtraString(iso, ctx, obj, "audio");
        }
        auto image = Nt::ToUtf8(iso, Nt::GetProperty(ctx, obj, "image"));
        if (image.empty()) {
            image = GetExtraString(iso, ctx, obj, "image");
        }
        return CloverNT::Nt::ToSegment(CloverNT::Nt::MusicSeg{
                .platform = std::move(platform),
                .id       = Nt::ToUtf8(iso, Nt::GetProperty(ctx, obj, "id")),
                .url      = Nt::ToUtf8(iso, Nt::GetProperty(ctx, obj, "url")),
                .audio    = std::move(audio),
                .title    = GetStringOrAlias(iso, ctx, obj, "title", "name"),
                .content  = GetStringOrAlias(iso, ctx, obj, "content", "summary"),
                .image    = std::move(image),
        });
    }
    if (type == "contact") {
        auto contactType = Nt::ToUtf8(iso, Nt::GetProperty(ctx, obj, "contactType"));
        if (contactType.empty()) {
            contactType = GetExtraString(iso, ctx, obj, "contactType");
        }
        return CloverNT::Nt::ToSegment(CloverNT::Nt::ContactSeg{
                .contactType = std::move(contactType),
                .id          = Nt::ToInt64(
                        ctx, Nt::GetProperty(ctx, obj, "id"), Nt::ToInt64(ctx, Nt::GetProperty(ctx, obj, "uin"))),
                .title = GetStringOrAlias(iso, ctx, obj, "title", "name"),
        });
    }
    if (type == "forward") {
        CloverNT::Nt::ForwardSeg fwd;
        fwd.resId = GetStringOrAlias(iso, ctx, obj, "resId", "resid");
        if (fwd.resId.empty()) {
            fwd.resId = Nt::ToUtf8(iso, Nt::GetProperty(ctx, obj, "id"));
        }
        fwd.prompt    = Nt::ToUtf8(iso, Nt::GetProperty(ctx, obj, "prompt"));
        fwd.summary   = Nt::ToUtf8(iso, Nt::GetProperty(ctx, obj, "summary"));
        fwd.source    = Nt::ToUtf8(iso, Nt::GetProperty(ctx, obj, "source"));
        fwd.arkJson   = Nt::ToUtf8(iso, Nt::GetProperty(ctx, obj, "arkJson"));
        fwd.nodesJson = Nt::ToUtf8(iso, Nt::GetProperty(ctx, obj, "nodesJson"));
        if (fwd.source.empty()) {
            fwd.source = GetExtraString(iso, ctx, obj, "source");
        }
        if (fwd.nodesJson.empty()) {
            fwd.nodesJson = GetExtraString(iso, ctx, obj, "nodesJson");
        }
        if (const auto textVal = Nt::ToUtf8(iso, Nt::GetProperty(ctx, obj, "text")); !textVal.empty()) {
            if (textVal.starts_with('{') && fwd.arkJson.empty()) {
                fwd.arkJson = textVal;
            } else if (fwd.prompt.empty()) {
                fwd.prompt = textVal;
            }
        }
        if (const auto nodesVal = Nt::GetProperty(ctx, obj, "nodes"); !nodesVal.IsEmpty() && nodesVal->IsArray()) {
            auto nodesRes = Alka::fromJs<std::vector<CloverNT::Nt::ForwardNode>>(cx, nodesVal);
            if (!nodesRes) {
                return std::unexpected(std::move(nodesRes).error());
            }
            fwd.nodesJson = CloverNT::Nt::EncodeForwardNodesJson(*nodesRes);
        }
        return CloverNT::Nt::ToSegment(std::move(fwd));
    }
    if (type == "raw" || type == "rawMsgBody") {
        auto kind =
                type == "rawMsgBody" ? std::string{"rawMsgBody"} : Nt::ToUtf8(iso, Nt::GetProperty(ctx, obj, "kind"));
        return CloverNT::Nt::ToSegment(CloverNT::Nt::RawSeg{
                .kind    = std::move(kind),
                .payload = GetStringOrAlias(iso, ctx, obj, "payload", "text"),
                .summary = Nt::ToUtf8(iso, Nt::GetProperty(ctx, obj, "summary")),
        });
    }

    return std::unexpected(Alka::ConvertError{"unknown MessageSegment type: '" + type + "'"});
}

auto ToJsMessageSegment(Alka::ConvertCtx& cx, const CloverNT::Nt::MessageSegment& value) -> v8::Local<v8::Value> {
    const auto obj = v8::Object::New(cx.mIsolate);
    value.visit([&]<class SegT>(const SegT& seg) {
        Nt::SetPropertyStr(cx.mContext, obj, "type", CloverNT::Nt::SegmentTypeName<SegT>());
        constexpr std::size_t kArity = Reflect::aggregateArity<SegT>;
        if constexpr (kArity > 0) {
            auto refs = Reflect::TieAggregate(seg);
            [&]<std::size_t... Is>(std::index_sequence<Is...>) {
                (
                        [&] {
                            constexpr auto kName = Reflect::aggregateFieldName<SegT, Is>;
                            const auto&    field = std::get<Is>(refs);
                            Nt::SetProperty(cx.mContext, obj, kName, Alka::toJs(cx, field));
                        }(),
                        ...);
            }(std::make_index_sequence<kArity>{});
        }
    });
    return obj;
}

auto ParseJsUin(const Alka::ConvertCtx& cx, const v8::Local<v8::Value> value) -> Alka::Result<UinParam> {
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
        const auto   str    = Nt::ToUtf8(cx.mIsolate, value);
        std::int64_t parsed = 0;
        if (!str.empty()) {
            const auto [ptr, ec] = std::from_chars(str.data(), str.data() + str.size(), parsed);
            if (ec == std::errc{} && ptr == str.data() + str.size() && parsed >= 0) {
                return UinParam{.value = parsed};
            }
        }
        return std::unexpected(Alka::ConvertError{"invalid numeric UIN string: '" + str + "'"});
    }
    return std::unexpected(Alka::ConvertError::typeMismatch("number or string", Alka::describeJsValue(value)));
}

auto ParseJsSendable(Alka::ConvertCtx& cx, const v8::Local<v8::Value> value) -> Alka::Result<SendableParam> {
    if (value.IsEmpty() || value->IsNull() || value->IsUndefined()) {
        return std::unexpected(Alka::ConvertError::typeMismatch("Sendable message", Alka::describeJsValue(value)));
    }

    if (value->IsString()) {
        return SendableParam{
                .segments = {CloverNT::Nt::ToSegment(CloverNT::Nt::TextSeg{.text = Nt::ToUtf8(cx.mIsolate, value)})}};
    }

    v8::Local<v8::Value> effective = value;
    if (value->IsObject() && !value->IsArray()) {
        const auto obj      = value.As<v8::Object>();
        const auto buildFn  = Nt::GetProperty(cx.mContext, obj, "build");
        const auto segsProp = Nt::GetProperty(cx.mContext, obj, "segments");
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
            auto seg = ParseJsMessageSegment(cx, elem);
            if (!seg) {
                return std::unexpected(Alka::ConvertError::forElement(std::move(seg).error(), i));
            }
            out.segments.push_back(std::move(*seg));
        }
        return out;
    }

    auto single = ParseJsMessageSegment(cx, effective);
    if (!single) {
        return std::unexpected(std::move(single).error());
    }
    return SendableParam{.segments = {std::move(*single)}};
}

auto ParseJsPeer(const Alka::ConvertCtx& cx, const v8::Local<v8::Value> value) -> Alka::Result<CloverNT::Nt::Peer> {
    if (value.IsEmpty() || !value->IsObject() || value->IsArray()) {
        return std::unexpected(Alka::ConvertError::typeMismatch("Peer object", Alka::describeJsValue(value)));
    }
    const auto obj = value.As<v8::Object>();
    const auto ct  = Nt::GetProperty(cx.mContext, obj, "chatType");
    const auto uid = Nt::GetProperty(cx.mContext, obj, "peerUid");
    if (ct.IsEmpty() || !ct->IsNumber() || uid.IsEmpty() ||
        (!uid->IsString() && !uid->IsNumber() && !uid->IsBigInt())) {
        return std::unexpected(Alka::ConvertError{"Peer requires numeric 'chatType' and 'peerUid'"});
    }
    return CloverNT::Nt::Peer{
            .chatType = Nt::ToInt32(cx.mContext, ct, 1),
            .peerUid  = Nt::ToUtf8(cx.mIsolate, uid),
            .guildId  = Nt::ToUtf8(cx.mIsolate, Nt::GetProperty(cx.mContext, obj, "guildId")),
    };
}

auto ToJsPeer(const Alka::ConvertCtx& cx, const CloverNT::Nt::Peer& value) -> v8::Local<v8::Value> {
    const auto obj = v8::Object::New(cx.mIsolate);
    Nt::SetPropertyInt(cx.mContext, obj, "chatType", value.chatType);
    Nt::SetPropertyStr(cx.mContext, obj, "peerUid", value.peerUid);
    Nt::SetPropertyStr(cx.mContext, obj, "guildId", value.guildId);
    return obj;
}

auto ParseJsForwardNode(Alka::ConvertCtx& cx, const v8::Local<v8::Value> value)
        -> Alka::Result<CloverNT::Nt::ForwardNode> {
    if (value.IsEmpty() || !value->IsObject() || value->IsArray()) {
        return std::unexpected(Alka::ConvertError::typeMismatch("ForwardNode object", Alka::describeJsValue(value)));
    }
    const auto                obj = value.As<v8::Object>();
    CloverNT::Nt::ForwardNode out;
    if (const auto uinVal = Nt::GetProperty(cx.mContext, obj, "senderUin");
        !uinVal.IsEmpty() && !uinVal->IsUndefined() && !uinVal->IsNull()) {
        if (auto uin = ParseJsUin(cx, uinVal)) {
            out.senderUin = uin->value;
        }
    }
    out.senderUid  = Nt::ToUtf8(cx.mIsolate, Nt::GetProperty(cx.mContext, obj, "senderUid"));
    out.senderName = Nt::ToUtf8(cx.mIsolate, Nt::GetProperty(cx.mContext, obj, "senderName"));
    out.timestamp  = Nt::ToInt64(cx.mContext, Nt::GetProperty(cx.mContext, obj, "timestamp"));
    out.messageId  = Nt::ToInt32(cx.mContext, Nt::GetProperty(cx.mContext, obj, "messageId"));
    out.msgId      = Nt::ToUtf8(cx.mIsolate, Nt::GetProperty(cx.mContext, obj, "msgId"));

    const auto segsVal = Nt::GetProperty(cx.mContext, obj, "segments");
    const auto contentVal =
            !segsVal.IsEmpty() && !segsVal->IsUndefined() ? segsVal : Nt::GetProperty(cx.mContext, obj, "content");
    if (!contentVal.IsEmpty() && !contentVal->IsUndefined() && !contentVal->IsNull()) {
        auto parsed = ParseJsSendable(cx, contentVal);
        if (!parsed) {
            return std::unexpected(std::move(parsed).error());
        }
        out.segments = std::move(parsed->segments);
    }
    return out;
}

auto ToJsForwardNode(Alka::ConvertCtx& cx, const CloverNT::Nt::ForwardNode& value) -> v8::Local<v8::Value> {
    const auto obj = v8::Object::New(cx.mIsolate);
    Nt::SetPropertyInt(cx.mContext, obj, "senderUin", value.senderUin);
    Nt::SetPropertyStr(cx.mContext, obj, "senderUid", value.senderUid);
    Nt::SetPropertyStr(cx.mContext, obj, "senderName", value.senderName);
    Nt::SetPropertyInt(cx.mContext, obj, "timestamp", value.timestamp);
    Nt::SetPropertyInt(cx.mContext, obj, "messageId", value.messageId);
    Nt::SetPropertyStr(cx.mContext, obj, "msgId", value.msgId);
    Nt::SetProperty(cx.mContext, obj, "segments", Alka::toJs(cx, value.segments));
    return obj;
}

auto ParseJsOnlineStatus(const Alka::ConvertCtx& cx, const v8::Local<v8::Value> value)
        -> Alka::Result<CloverNT::Nt::OnlineStatusInfo> {
    if (value.IsEmpty() || !value->IsObject() || value->IsArray()) {
        return std::unexpected(
                Alka::ConvertError::typeMismatch("OnlineStatusInfo object", Alka::describeJsValue(value)));
    }
    const auto obj = value.As<v8::Object>();
    return CloverNT::Nt::OnlineStatusInfo{
            .status        = Nt::ToInt32(cx.mContext, Nt::GetProperty(cx.mContext, obj, "status"), 10),
            .extStatus     = Nt::ToInt32(cx.mContext, Nt::GetProperty(cx.mContext, obj, "extStatus"), 0),
            .batteryStatus = Nt::ToInt32(cx.mContext, Nt::GetProperty(cx.mContext, obj, "batteryStatus"), 0),
            .customText    = Nt::ToUtf8(cx.mIsolate, Nt::GetProperty(cx.mContext, obj, "customText")),
            .customFaceId  = Nt::ToInt32(cx.mContext, Nt::GetProperty(cx.mContext, obj, "customFaceId"), 0),
    };
}

auto ToJsOnlineStatus(const Alka::ConvertCtx& cx, const CloverNT::Nt::OnlineStatusInfo& value) -> v8::Local<v8::Value> {
    const auto obj = v8::Object::New(cx.mIsolate);
    Nt::SetPropertyInt(cx.mContext, obj, "status", value.status);
    Nt::SetPropertyInt(cx.mContext, obj, "extStatus", value.extStatus);
    Nt::SetPropertyInt(cx.mContext, obj, "batteryStatus", value.batteryStatus);
    Nt::SetPropertyStr(cx.mContext, obj, "customText", value.customText);
    Nt::SetPropertyInt(cx.mContext, obj, "customFaceId", value.customFaceId);
    return obj;
}

} // namespace CloverNT::Core::Bindings
