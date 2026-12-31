#include <CloverNT/API/HostEnv.hpp>
#include <CloverNT/API/Logger.hpp>
#include <CloverNT/Core/Nt/NtSubsystem.hpp>
#include <CloverNT/Core/Nt/Protocol/MediaInspector.hpp>
#include <CloverNT/Core/Nt/Protocol/ProtoMessageCodec.hpp>
#include <CloverNT/Core/Nt/Protocol/ProtoWire.hpp>
#include <CloverNT/Core/Nt/Protocol/SsoPacketRpc.hpp>
#include <CloverNT/Core/Nt/Session/NtEventRouter.hpp>
#include <CloverNT/Core/Nt/Session/NtKernelDispatcher.hpp>
#include <CloverNT/Core/Nt/Session/NtSessionBridge.hpp>
#include <CloverNT/Core/Nt/Store/NtStore.hpp>
#include <CloverNT/Core/Nt/Store/ResourceResolver.hpp>
#include <CloverNT/Nt/MessageBuilder.hpp>
#include <CloverNT/Nt/Packet.hpp>

#include <nlohmann/json.hpp>

#include <atomic>
#include <charconv>
#include <chrono>
#include <filesystem>
#include <format>
#include <memory>
#include <random>
#include <thread>
#include <unordered_map>
#include <utility>

namespace CloverNT::Core::Nt::Protocol {

namespace {

    [[nodiscard]] auto ntClientVersionTag() -> std::string {
        const auto env = Host::GetEnvironment();
        if (!env.qqVersion.empty()) {
            return "NT " + env.qqVersion;
        }
        return {};
    }

    [[nodiscard]] auto oidbCommandName(const std::uint32_t cmd, const std::uint32_t serviceType) -> std::string {
        return std::format("OidbSvcTrpcTcp.0x{:x}_{}", cmd, serviceType);
    }

    [[nodiscard]] auto nextTransferId() noexcept -> std::uint32_t {
        static std::atomic sSeq{500000u};
        return sSeq.fetch_add(1u, std::memory_order_relaxed);
    }

    struct UploadedNodeMedia {
        std::string               fileId;
        std::string               md5HexStr;
        std::string               sha1HexStr;
        std::string               fileName;
        std::int64_t              fileSize{};
        std::int32_t              width{};
        std::int32_t              height{};
        std::int32_t              duration{};
        std::int32_t              ntPicType{1000};
        std::vector<std::uint8_t> clientMsg;
    };

    [[nodiscard]] auto uploadNodeMediaWithoutMsg(const CloverNT::Nt::Peer& peer,
                                                 const std::string_view    mediaInput,
                                                 const std::int32_t        bizType,
                                                 const std::string_view    defaultExt)
            -> Async::Future<UploadedNodeMedia> {
        if (mediaInput.empty()) {
            co_return Unexpected(MakeError(
                    ErrorCategory::General, CommonErrorCode::InvalidArgument, "forward node media input is empty"));
        }
        if (!NtSessionBridge::instance().isSessionReady()) {
            co_return Unexpected(
                    MakeError(ErrorCategory::Plugin, CommonErrorCode::InvalidState, "QQNT session is not ready"));
        }
        struct PreparedNodeUpload {
            ResolvedResource  resolved;
            UploadedNodeMedia meta;
        };
        auto prepRes = co_await NtSubsystem::IoPool().submit(
                [input = std::string{mediaInput}, ext = std::string{defaultExt}]() -> Expected<PreparedNodeUpload> {
                    auto resolved = ResolveMediaResource(input, ext);
                    if (!resolved) {
                        return Unexpected(std::move(resolved).error());
                    }
                    UploadedNodeMedia meta{};
                    meta.md5HexStr  = resolved->md5Hex;
                    meta.sha1HexStr = resolved->sha1Hex;
                    meta.fileName   = resolved->fileName;
                    meta.fileSize   = resolved->fileSize;
                    if (ext == "jpg") {
                        const auto img = InspectImageFile(resolved->localPath);
                        meta.width     = img.width;
                        meta.height    = img.height;
                        meta.ntPicType = img.ntPicType;
                        meta.fileName  = std::format("{}.{}", resolved->md5Hex, img.extension);
                    } else if (ext == "mp4") {
                        const auto vid = InspectVideoFile(resolved->localPath);
                        meta.width     = vid.width;
                        meta.height    = vid.height;
                        meta.duration  = vid.durationSeconds;
                    } else if (ext == "silk") {
                        const auto aud = InspectAudioFile(resolved->localPath);
                        meta.duration  = aud.durationSeconds;
                    }
                    return PreparedNodeUpload{
                            .resolved = std::move(*resolved),
                            .meta     = std::move(meta),
                    };
                });
        if (!prepRes) {
            co_return Unexpected(prepRes.error());
        }
        auto              resolved = std::move(prepRes->resolved);
        UploadedNodeMedia meta     = std::move(prepRes->meta);

        const auto        transferId = nextTransferId();
        const std::string localPath  = PathToUtf8(resolved.localPath);
        std::string       peerUid    = peer.peerUid;
        if (peer.chatType != static_cast<std::int32_t>(CloverNT::Nt::ChatType::Group) && peerUid.empty()) {
            peerUid = NtStore::instance().getSelfAccount().uid;
        }

        auto waitFut = co_await NtSessionBridge::instance().runAsync<Async::Future<UploadedRichMediaResult>>(
                [transferId, bizType, localPath, peerUid](
                        v8::Isolate*                                                  iso,
                        const v8::Local<v8::Context>                                  ctx,
                        const Async::Promise<Async::Future<UploadedRichMediaResult>>& p) {
                    const auto rmSvc = ResolveKernelService(iso, ctx, "RichMediaService");
                    if (rmSvc.IsEmpty()) {
                        p.reject(MakeError(
                                ErrorCategory::Plugin, CommonErrorCode::InvalidState, "RichMediaService unavailable"));
                        return;
                    }
                    auto [uploadFut, cancelWait] =
                            NtEventRouter::instance().awaitRichMediaUpload(iso, ctx, localPath, 30000);

                    const auto req = v8::Object::New(iso);
                    SetProperty(ctx, req, "transferId", v8::Integer::NewFromUnsigned(iso, transferId));
                    SetPropertyInt(ctx, req, "bizType", bizType);
                    SetPropertyStr(ctx, req, "filePath", localPath);
                    SetPropertyStr(ctx, req, "peerUid", peerUid);
                    SetPropertyBool(ctx, req, "useNTV2", true);
                    v8::Local<v8::Value> args[1] = {req};
                    auto                 callRes = CallMethod(ctx, rmSvc, "uploadRMFileWithoutMsg", args);
                    if (!callRes) {
                        cancelWait(callRes.error());
                        p.reject(callRes.error());
                        return;
                    }
                    AttachV8PromiseContinuation(
                            iso,
                            ctx,
                            *callRes,
                            [iso, cancelWait](const v8::Local<v8::Context> c2, const v8::Local<v8::Value> v) {
                                if (auto ok = CheckNtCallResult(iso, c2, v, "uploadRMFileWithoutMsg"); !ok) {
                                    cancelWait(ok.error());
                                }
                            },
                            [cancelWait](const std::string& err) {
                                cancelWait(MakeError(ErrorCategory::General, CommonErrorCode::OperationFailed, err));
                            });
                    p.resolve(std::move(uploadFut));
                });
        if (!waitFut) {
            co_return Unexpected(waitFut.error());
        }
        auto uploaded = co_await std::move(*waitFut);
        if (!uploaded) {
            co_return Unexpected(uploaded.error());
        }
        if (uploaded->errCode != 0) {
            co_return Unexpected(MakeError(ErrorCategory::General,
                                           CommonErrorCode::OperationFailed,
                                           std::format("RichMedia upload failed (code={}): {}",
                                                       uploaded->errCode,
                                                       uploaded->errMsg),
                                           uploaded->errCode));
        }
        if (uploaded->fileId.empty() && uploaded->clientMsg.empty()) {
            co_return Unexpected(MakeError(ErrorCategory::General,
                                           CommonErrorCode::OperationFailed,
                                           "RichMedia upload completed without fileId or clientMsg"));
        }
        meta.fileId    = uploaded->fileId;
        meta.clientMsg = std::move(uploaded->clientMsg);
        if (meta.md5HexStr.empty() && !uploaded->md5.empty()) {
            meta.md5HexStr = uploaded->md5;
        }
        if (meta.sha1HexStr.empty() && !uploaded->sha1.empty()) {
            meta.sha1HexStr = uploaded->sha1;
        }
        if (meta.fileName.empty() && !uploaded->fileName.empty()) {
            meta.fileName = uploaded->fileName;
        }
        if (meta.fileSize <= 0 && uploaded->totalSize > 0) {
            meta.fileSize = uploaded->totalSize;
        }
        co_return std::move(meta);
    }

    [[nodiscard]] auto resolveUidsBatch(const std::vector<std::int64_t>& uins)
            -> Async::Future<std::map<std::string, std::string>> {
        std::map<std::string, std::string> result;
        std::vector<std::string>           missing;
        for (const auto uin: uins) {
            if (uin <= 0) {
                continue;
            }
            const auto key = std::to_string(uin);
            if (result.contains(key)) {
                continue;
            }
            if (auto cached = NtStore::instance().getUid(uin); !cached.empty()) {
                result[key] = std::move(cached);
            } else {
                missing.push_back(key);
            }
        }
        if (missing.empty() || !NtSessionBridge::instance().isSessionReady()) {
            co_return result;
        }
        auto fetched = co_await CallKernel<std::map<std::string, std::string>>(
                "UixConvertService",
                "getUid",
                [missing](v8::Isolate* iso, v8::Local<v8::Context> ctx, std::vector<v8::Local<v8::Value>>& args) {
                    args.emplace_back(MakeV8StringSet(iso, ctx, missing));
                },
                [](v8::Isolate* iso, const v8::Local<v8::Context> ctx, const v8::Local<v8::Value> val) {
                    std::map<std::string, std::string> mapOut;
                    if (!val->IsObject()) {
                        return mapOut;
                    }
                    const auto uidInfo = GetProperty(ctx, val.As<v8::Object>(), "uidInfo");
                    ForEachV8MapOrObject(iso, ctx, uidInfo, [&](const std::string& k, const v8::Local<v8::Value> v) {
                        const auto uid = ToUtf8(iso, v);
                        if (!uid.empty()) {
                            try {
                                const auto u = std::stoll(k);
                                if (u > 0) {
                                    NtStore::instance().recordUidUin(uid, u);
                                    mapOut[std::to_string(u)] = uid;
                                }
                            } catch (...) {}
                        }
                    });
                    return mapOut;
                },
                false);
        if (fetched) {
            for (auto& [k, uid]: *fetched) {
                result[k] = std::move(uid);
            }
        }
        co_return result;
    }

    void appendImageProtoElems(ProtoWriter&                  richText,
                               const CloverNT::Nt::Peer&     peer,
                               const CloverNT::Nt::ImageSeg& seg,
                               const UploadedNodeMedia*      uploaded) {
        const bool        isGroup = peer.chatType == static_cast<std::int32_t>(CloverNT::Nt::ChatType::Group);
        const std::string md5Str  = uploaded && !uploaded->md5HexStr.empty() ? uploaded->md5HexStr : seg.md5;
        const std::string sha1Str = uploaded && !uploaded->sha1HexStr.empty() ? uploaded->sha1HexStr : std::string{};
        const auto        md5Raw  = HexToBytes(md5Str);
        const auto        width   = uploaded && uploaded->width > 0 ? uploaded->width : seg.width;
        const auto        height  = uploaded && uploaded->height > 0 ? uploaded->height : seg.height;
        const auto        picType =
                static_cast<std::uint32_t>(uploaded && uploaded->ntPicType > 0 ? uploaded->ntPicType : 1000);
        const auto size  = uploaded && uploaded->fileSize > 0 ? uploaded->fileSize : seg.size;
        const auto uuid  = uploaded && !uploaded->fileId.empty() ? uploaded->fileId : seg.fileUuid;
        const auto fname = uploaded && !uploaded->fileName.empty() ? uploaded->fileName
                                                                   : (md5Str.empty() ? "image.jpg" : (md5Str + ".jpg"));

        if (uploaded != nullptr && LooksLikeRichMediaMsgInfoProto(uploaded->clientMsg)) {
            ProtoWriter commonElem;
            commonElem.writeVarint(1, 48u);
            commonElem.writeBytes(2, uploaded->clientMsg);
            commonElem.writeVarint(3, isGroup ? 20u : 10u);
            ProtoWriter elem;
            elem.writeMessage(53, commonElem);
            richText.writeMessage(2, elem);
        } else if (!uuid.empty()) {
            const auto msgInfoBytes = EncodeMultiForwardImageMsgInfo(MultiForwardImageMsgInfoInput{
                    .isGroup   = isGroup,
                    .fileUuid  = uuid,
                    .md5Hex    = md5Str,
                    .sha1Hex   = sha1Str,
                    .fileName  = fname,
                    .fileSize  = size,
                    .width     = width,
                    .height    = height,
                    .picFormat = picType,
                    .subType   = seg.subType,
                    .summary   = seg.summary,
            });
            if (!msgInfoBytes.empty()) {
                ProtoWriter commonElem;
                commonElem.writeVarint(1, 48u);
                commonElem.writeBytes(2, msgInfoBytes);
                commonElem.writeVarint(3, isGroup ? 20u : 10u);
                ProtoWriter elem;
                elem.writeMessage(53, commonElem);
                richText.writeMessage(2, elem);
            }
        }

        if (isGroup) {
            ProtoWriter customFace;
            customFace.writeString(2, fname);
            if (!md5Raw.empty()) {
                customFace.writeBytes(13, md5Raw);
            }
            if (!uuid.empty()) {
                if (uuid.starts_with('/')) {
                    customFace.writeString(16, uuid);
                } else {
                    customFace.writeString(1, uuid);
                }
            }
            customFace.writeVarint(7, 66u);
            customFace.writeVarint(20, picType);
            if (width > 0) {
                customFace.writeVarint(22, static_cast<std::uint32_t>(width));
            }
            if (height > 0) {
                customFace.writeVarint(23, static_cast<std::uint32_t>(height));
            }
            customFace.writeVarint(25, static_cast<std::uint64_t>(size));
            customFace.writeVarint(26, 0u);
            if (!seg.summary.empty()) {
                ProtoWriter pbResv;
                pbResv.writeVarint(1, static_cast<std::uint32_t>(seg.subType));
                pbResv.writeString(8, seg.summary);
                customFace.writeMessage(34, pbResv);
            }
            ProtoWriter elem;
            elem.writeMessage(8, customFace);
            richText.writeMessage(2, elem);
        } else {
            ProtoWriter notOnlineImg;
            notOnlineImg.writeString(1, fname);
            notOnlineImg.writeVarint(2, static_cast<std::uint64_t>(size));
            if (!uuid.empty()) {
                notOnlineImg.writeString(3, uuid);
            }
            notOnlineImg.writeVarint(4, picType);
            if (!md5Raw.empty()) {
                notOnlineImg.writeBytes(7, md5Raw);
            }
            if (height > 0) {
                notOnlineImg.writeVarint(8, static_cast<std::uint32_t>(height));
            }
            if (width > 0) {
                notOnlineImg.writeVarint(9, static_cast<std::uint32_t>(width));
            }
            notOnlineImg.writeString(10, uuid);
            notOnlineImg.writeVarint(14, 0u);
            notOnlineImg.writeVarint(15, 1u);
            ProtoWriter elem;
            elem.writeMessage(4, notOnlineImg);
            richText.writeMessage(2, elem);
        }
    }

    void appendVideoProtoElem(ProtoWriter&                  richText,
                              const CloverNT::Nt::Peer&     peer,
                              const CloverNT::Nt::VideoSeg& seg,
                              const UploadedNodeMedia*      uploaded) {
        const bool isGroup = peer.chatType == static_cast<std::int32_t>(CloverNT::Nt::ChatType::Group);
        if (uploaded != nullptr && !uploaded->clientMsg.empty()) {
            ProtoWriter commonElem;
            commonElem.writeVarint(1, 48u);
            commonElem.writeBytes(2, uploaded->clientMsg);
            commonElem.writeVarint(3, isGroup ? 21u : 11u);
            ProtoWriter elem;
            elem.writeMessage(53, commonElem);
            richText.writeMessage(2, elem);
        }
        ProtoWriter videoFile;
        const auto  uuid   = uploaded && !uploaded->fileId.empty() ? uploaded->fileId : seg.fileUuid;
        const auto  md5Raw = HexToBytes((uploaded && !uploaded->md5HexStr.empty()) ? uploaded->md5HexStr : seg.md5);
        if (!uuid.empty()) {
            videoFile.writeString(1, uuid);
        }
        if (!md5Raw.empty()) {
            videoFile.writeBytes(2, md5Raw);
        }
        videoFile.writeString(3, (uploaded && !uploaded->fileName.empty()) ? uploaded->fileName : "video.mp4");
        videoFile.writeVarint(4, 2u);
        videoFile.writeVarint(5,
                              static_cast<std::uint32_t>(uploaded && uploaded->duration > 0
                                                                 ? uploaded->duration
                                                                 : (seg.duration > 0 ? seg.duration : 1)));
        videoFile.writeVarint(
                6, static_cast<std::uint64_t>(uploaded && uploaded->fileSize > 0 ? uploaded->fileSize : seg.size));
        videoFile.writeVarint(
                7, static_cast<std::uint32_t>(uploaded && uploaded->width > 0 ? uploaded->width : seg.width));
        videoFile.writeVarint(
                8, static_cast<std::uint32_t>(uploaded && uploaded->height > 0 ? uploaded->height : seg.height));
        ProtoWriter elem;
        elem.writeMessage(19, videoFile);
        richText.writeMessage(2, elem);
    }

    void
    appendNonMediaElem(ProtoWriter& richText, const CloverNT::Nt::Peer& peer, const CloverNT::Nt::MessageSegment& seg) {
        seg.visit([&]<class SegT>(const SegT& s) {
            if constexpr (std::same_as<SegT, CloverNT::Nt::TextSeg>) {
                ProtoWriter textMsg;
                textMsg.writeString(1, s.text);
                ProtoWriter elem;
                elem.writeMessage(1, textMsg);
                richText.writeMessage(2, elem);
            } else if constexpr (std::same_as<SegT, CloverNT::Nt::AtAllSeg>) {
                ProtoWriter textMsg;
                textMsg.writeString(1, "@全体成员");
                ProtoWriter pbResv;
                pbResv.writeVarint(3, 1u);
                pbResv.writeString(9, "all");
                textMsg.writeMessage(12, pbResv);
                ProtoWriter elem;
                elem.writeMessage(1, textMsg);
                richText.writeMessage(2, elem);
            } else if constexpr (std::same_as<SegT, CloverNT::Nt::AtSeg>) {
                std::string display = !s.name.empty() ? s.name : std::to_string(s.uin);
                if (!display.starts_with('@')) {
                    display = "@" + display;
                }
                ProtoWriter textMsg;
                textMsg.writeString(1, display);
                ProtoWriter pbResv;
                pbResv.writeVarint(3, 2u);
                if (s.uin > 0) {
                    pbResv.writeVarint(4, static_cast<std::uint64_t>(s.uin));
                }
                if (!s.uid.empty()) {
                    pbResv.writeString(9, s.uid);
                } else if (s.uin > 0) {
                    if (const auto uid = NtStore::instance().getUid(s.uin); !uid.empty()) {
                        pbResv.writeString(9, uid);
                    }
                }
                textMsg.writeMessage(12, pbResv);
                ProtoWriter elem;
                elem.writeMessage(1, textMsg);
                richText.writeMessage(2, elem);
            } else if constexpr (std::same_as<SegT, CloverNT::Nt::FaceSeg>) {
                if (s.id >= 260) {
                    ProtoWriter qFace;
                    qFace.writeVarint(1, static_cast<std::uint32_t>(s.id));
                    qFace.writeVarint(2, static_cast<std::uint32_t>(s.id));
                    if (!s.name.empty()) {
                        qFace.writeString(4, s.name);
                    }
                    ProtoWriter commonElem;
                    commonElem.writeVarint(1, s.isLarge ? 37u : 33u);
                    commonElem.writeMessage(2, qFace);
                    commonElem.writeVarint(3, 1u);
                    ProtoWriter elem;
                    elem.writeMessage(53, commonElem);
                    richText.writeMessage(2, elem);
                } else {
                    ProtoWriter faceMsg;
                    faceMsg.writeVarint(1, static_cast<std::uint32_t>(s.id));
                    ProtoWriter elem;
                    elem.writeMessage(2, faceMsg);
                    richText.writeMessage(2, elem);
                }
            } else if constexpr (std::same_as<SegT, CloverNT::Nt::MarketFaceSeg>) {
                ProtoWriter mf;
                mf.writeString(1, s.summary.empty() ? "[商城表情]" : s.summary);
                mf.writeVarint(2, 6u);
                mf.writeVarint(3, 1u);
                if (!s.emojiId.empty()) {
                    mf.writeBytes(4, HexToBytes(s.emojiId));
                }
                mf.writeVarint(5, static_cast<std::uint32_t>(s.emojiPackageId));
                mf.writeVarint(6, 3u);
                if (!s.key.empty()) {
                    mf.writeString(7, s.key);
                }
                mf.writeVarint(10, static_cast<std::uint32_t>(s.width > 0 ? s.width : 200));
                mf.writeVarint(11, static_cast<std::uint32_t>(s.height > 0 ? s.height : 200));
                ProtoWriter elem;
                elem.writeMessage(6, mf);
                richText.writeMessage(2, elem);
            } else if constexpr (std::same_as<SegT, CloverNT::Nt::MarkdownSeg>) {
                ProtoWriter md;
                md.writeString(1, s.content);
                ProtoWriter commonElem;
                commonElem.writeVarint(1, 45u); // Markdown Elem service_type = 45
                commonElem.writeMessage(2, md);
                commonElem.writeVarint(3, 1u);
                ProtoWriter elem;
                elem.writeMessage(53, commonElem);
                richText.writeMessage(2, elem);
            } else if constexpr (std::same_as<SegT, CloverNT::Nt::JsonSeg>) {
                std::vector<std::uint8_t> lightBytes;
                lightBytes.reserve(s.data.size() + 1);
                lightBytes.push_back(0x00);
                lightBytes.insert(lightBytes.end(), s.data.begin(), s.data.end());
                ProtoWriter lightApp;
                lightApp.writeBytes(1, lightBytes);
                ProtoWriter elem;
                elem.writeMessage(51, lightApp);
                richText.writeMessage(2, elem);
            } else if constexpr (std::same_as<SegT, CloverNT::Nt::ForwardSeg>) {
                std::string jsonStr = s.arkJson;
                if (!jsonStr.starts_with('{')) {
                    nlohmann::json nestedArk{
                            {"app", "com.tencent.multimsg"},
                            {"config",
                             {{"autosize", 1}, {"forward", 1}, {"round", 1}, {"type", "normal"}, {"width", 300}}},
                            {"desc", "[聊天记录]"},
                            {"meta",
                             {{"detail",
                               {
                                       {"news", nlohmann::json::array({{{"text", "[聊天记录]"}}})},
                                       {"resid", s.resId},
                                       {"source", s.source.empty() ? "聊天记录" : s.source},
                                       {"summary", s.summary.empty() ? "查看转发消息" : s.summary},
                                       {"uniseq", s.resId},
                               }}}},
                            {"prompt", s.prompt.empty() ? "[聊天记录]" : s.prompt},
                            {"ver", "0.0.0.5"},
                            {"view", "contact"},
                    };
                    jsonStr = nestedArk.dump();
                }
                std::vector<std::uint8_t> lightBytes;
                lightBytes.reserve(jsonStr.size() + 1);
                lightBytes.push_back(0x00);
                lightBytes.insert(lightBytes.end(), jsonStr.begin(), jsonStr.end());
                ProtoWriter lightApp;
                lightApp.writeBytes(1, lightBytes);
                ProtoWriter elem;
                elem.writeMessage(51, lightApp);
                richText.writeMessage(2, elem);
            } else if constexpr (std::same_as<SegT, CloverNT::Nt::XmlSeg>) {
                std::vector<std::uint8_t> xmlBytes;
                xmlBytes.reserve(s.data.size() + 1);
                xmlBytes.push_back(0x00);
                xmlBytes.insert(xmlBytes.end(), s.data.begin(), s.data.end());
                ProtoWriter richMsg;
                richMsg.writeBytes(1, xmlBytes);
                richMsg.writeVarint(2, static_cast<std::uint32_t>(s.serviceId > 0 ? s.serviceId : 60));
                ProtoWriter elem;
                elem.writeMessage(12, richMsg);
                richText.writeMessage(2, elem);
            } else if constexpr (std::same_as<SegT, CloverNT::Nt::ReplySeg>) {
                ProtoWriter                      srcMsg;
                std::int64_t                     seq = s.msgSeq;
                std::int64_t                     uin = s.senderUin;
                std::int64_t                     ts  = 0;
                std::optional<CachedMessageMeta> stored;
                if (!s.msgId.empty()) {
                    stored = NtStore::instance().lookupMessageByMsgId(peer.chatType, peer.peerUid, s.msgId);
                }
                if (!stored && seq > 0) {
                    stored = NtStore::instance().lookupMessageBySeq(peer.chatType, peer.peerUid, seq);
                }
                if (stored) {
                    if (seq <= 0) {
                        seq = stored->msgSeq;
                    }
                    if (uin <= 0) {
                        uin = stored->senderUin;
                    }
                    ts = stored->timestamp;
                }
                if (seq > 0) {
                    srcMsg.writeVarint(1, static_cast<std::uint64_t>(seq));
                }
                if (uin > 0) {
                    srcMsg.writeVarint(2, static_cast<std::uint64_t>(uin));
                }
                if (ts > 0) {
                    srcMsg.writeVarint(3, static_cast<std::uint64_t>(ts));
                }
                if (!s.text.empty()) {
                    ProtoWriter origText;
                    origText.writeString(1, s.text);
                    ProtoWriter origElem;
                    origElem.writeMessage(1, origText);
                    srcMsg.writeMessage(5, origElem);
                }
                ProtoWriter elem;
                elem.writeMessage(45, srcMsg);
                richText.writeMessage(2, elem);
            } else {
                ProtoWriter textMsg;
                textMsg.writeString(1, "[" + std::string{CloverNT::Nt::SegmentTypeName<SegT>()} + "]");
                ProtoWriter elem;
                elem.writeMessage(1, textMsg);
                richText.writeMessage(2, elem);
            }
        });
    }

} // namespace

auto SendRawSso(std::string command, std::vector<std::uint8_t> body, const std::uint32_t timeoutMs)
        -> Async::Future<std::vector<std::uint8_t>> {
    if (!CloverNT::Nt::Ready()) {
        return Async::Future<std::vector<std::uint8_t>>::rejected(
                MakeError(ErrorCategory::System, CommonErrorCode::InvalidState, "QQNT SSO transport is not ready"));
    }
    const auto effectiveTimeout = std::chrono::milliseconds{timeoutMs > 0 ? timeoutMs : 10000u};
    return NtSubsystem::IoPool().submit([cmd     = std::move(command),
                                         payload = std::move(body),
                                         effectiveTimeout]() -> Expected<std::vector<std::uint8_t>> {
        auto resp = CloverNT::Nt::Call(cmd, payload, effectiveTimeout);
        if (!resp) {
            return Unexpected(MakeError(ErrorCategory::System, CommonErrorCode::Timeout, "SSO call timed out: " + cmd));
        }
        return std::move(resp->body);
    });
}

auto CallOidb(const std::uint32_t       cmd,
              const std::uint32_t       serviceType,
              std::vector<std::uint8_t> body,
              const std::uint32_t       timeoutMs) -> Async::Future<std::vector<std::uint8_t>> {
    std::string               ssoCmd = oidbCommandName(cmd, serviceType);
    std::vector<std::uint8_t> ssoBuf;
    if (NtSessionBridge::instance().isSessionReady()) {
        auto built = co_await NtSessionBridge::instance().runAsync<std::pair<std::string, std::vector<std::uint8_t>>>(
                [cmd, serviceType, body = std::move(body), ssoCmd](
                        v8::Isolate*                                                       iso,
                        v8::Local<v8::Context>                                             ctx,
                        Async::Promise<std::pair<std::string, std::vector<std::uint8_t>>>& p) mutable {
                    std::vector<std::uint8_t> outBuf;
                    if (const auto util = NtSessionBridge::instance().wrapperUtil(iso, ctx); !util.IsEmpty()) {
                        v8::Local<v8::Value> cmdArgs[2] = {
                                v8::Integer::NewFromUnsigned(iso, cmd),
                                v8::Integer::NewFromUnsigned(iso, serviceType),
                        };
                        if (auto cmdVal = CallMethod(ctx, util, "getSsoCmdOfOidbReq", cmdArgs);
                            cmdVal && (*cmdVal)->IsString()) {
                            if (const auto s = ToUtf8(iso, *cmdVal); !s.empty()) {
                                ssoCmd = s;
                            }
                        }
                        v8::Local<v8::Value> bufArgs[3] = {
                                v8::Integer::NewFromUnsigned(iso, cmd),
                                v8::Integer::NewFromUnsigned(iso, serviceType),
                                MakeV8Uint8Array(iso, body),
                        };
                        if (auto bufVal = CallMethod(ctx, util, "getSsoBufferOfOidbReq", bufArgs);
                            bufVal && (*bufVal)->IsArrayBufferView()) {
                            outBuf = ExtractV8Bytes(*bufVal);
                        }
                    }
                    if (outBuf.empty()) {
                        outBuf = EncodeOidbPacket(cmd, serviceType, body, ntClientVersionTag());
                    }
                    p.resolve({std::move(ssoCmd), std::move(outBuf)});
                });
        if (!built) {
            co_return Unexpected(built.error());
        }
        ssoCmd = std::move(built->first);
        ssoBuf = std::move(built->second);
    } else {
        ssoBuf = EncodeOidbPacket(cmd, serviceType, body, ntClientVersionTag());
    }

    auto raw = co_await SendRawSso(std::move(ssoCmd), std::move(ssoBuf), timeoutMs);
    if (!raw) {
        co_return Unexpected(raw.error());
    }
    auto env = DecodeOidbPacket(*raw);
    if (!env) {
        co_return Unexpected(env.error());
    }
    if (env->result != 0) {
        co_return Unexpected(MakeError(
                ErrorCategory::System,
                CommonErrorCode::OperationFailed,
                std::format("OIDB 0x{:x}_{} failed (result={}): {}", cmd, serviceType, env->result, env->errorMsg)));
    }
    co_return std::move(env->body);
}

namespace {

    struct InternalForwardBuildResult {
        std::string                            resId;
        std::string                            arkJson;
        std::vector<std::uint8_t>              namedItemBytes;
        std::vector<std::vector<std::uint8_t>> descendantItemBytes;
    };

    [[nodiscard]] auto truncatePreviewSingleLine(const std::string_view text, const std::size_t maxBytes = 96)
            -> std::string {
        std::string flat;
        flat.reserve(std::min(text.size(), maxBytes + 4));
        bool prevSpace = false;
        for (const char ch: text) {
            if (ch == '\r' || ch == '\n' || ch == '\t') {
                if (!prevSpace && !flat.empty()) {
                    flat.push_back(' ');
                    prevSpace = true;
                }
                continue;
            }
            prevSpace = ch == ' ';
            flat.push_back(ch);
            if (flat.size() >= maxBytes + 8) {
                break;
            }
        }
        if (flat.size() <= maxBytes) {
            return flat;
        }
        std::size_t cut = maxBytes;
        while (cut > 0 && (static_cast<unsigned char>(flat[cut]) & 0xC0u) == 0x80u) {
            --cut;
        }
        flat.resize(cut);
        flat.append("...");
        return flat;
    }

    [[nodiscard]] auto fetchRawLongMsgTransmit(const CloverNT::Nt::Peer& peer,
                                               const std::string&        hintSenderUid,
                                               const std::string&        resId,
                                               const std::uint32_t       timeoutMs = 15000u)
            -> Async::Future<std::optional<std::vector<std::uint8_t>>> {
        if (resId.empty()) {
            co_return std::nullopt;
        }
        const auto self   = NtStore::instance().getSelfAccount();
        const auto fwdRef = NtStore::instance().lookupForwardResId(resId);

        std::uint32_t primaryChatType = 3u;
        if (fwdRef && fwdRef->chatType > 0) {
            primaryChatType = fwdRef->chatType == static_cast<std::int32_t>(CloverNT::Nt::ChatType::Group) ? 3u : 1u;
        } else if (peer.chatType > 0) {
            primaryChatType = peer.chatType == static_cast<std::int32_t>(CloverNT::Nt::ChatType::Group) ? 3u : 1u;
        }
        const std::uint32_t altChatType = (primaryChatType == 3u) ? 1u : 3u;

        std::vector<std::pair<std::uint32_t, std::string>> candidates;
        auto addCandidate = [&](const std::uint32_t ct, const std::string& uid) {
            if (uid.empty()) {
                return;
            }
            for (const auto& [existingCt, existingUid]: candidates) {
                if (existingCt == ct && existingUid == uid) {
                    return;
                }
            }
            candidates.emplace_back(ct, uid);
        };

        if (fwdRef) {
            addCandidate(primaryChatType, fwdRef->senderUid);
        }
        addCandidate(primaryChatType, hintSenderUid);
        addCandidate(primaryChatType, self.uid);
        if (fwdRef) {
            addCandidate(altChatType, fwdRef->senderUid);
        }
        addCandidate(altChatType, hintSenderUid);
        addCandidate(altChatType, self.uid);
        if (candidates.empty()) {
            candidates.emplace_back(primaryChatType, std::string{});
        }

#if defined(CloverNT_SYSTEM_WINDOWS)
        constexpr bool kIsWindows = true;
#else
        constexpr bool kIsWindows = false;
#endif
        const auto recvClientInfo = EncodeLongMsgClientInfo(kIsWindows, 2u);

        for (const auto& [candChatType, candUid]: candidates) {
            ProtoWriter recvInfo;
            if (!candUid.empty()) {
                ProtoWriter peerInfo;
                peerInfo.writeString(2, candUid);
                recvInfo.writeMessage(1, peerInfo);
            }
            recvInfo.writeString(2, resId);
            recvInfo.writeVarint(3, candChatType);

            ProtoWriter ssoReq;
            ssoReq.writeMessage(1, recvInfo);
            ssoReq.writeBytes(15, recvClientInfo);

            auto rsp = co_await SendRawSso(
                    "trpc.group.long_msg_interface.MsgService.SsoRecvLongMsg", std::move(ssoReq).finish(), timeoutMs);
            if (!rsp) {
                continue;
            }
            const auto recvRsp = ProtoReader::findBytes(*rsp, 1);
            if (!recvRsp) {
                continue;
            }
            const auto secureRes = static_cast<std::int32_t>(ProtoReader::findVarint(*recvRsp, 1).value_or(0));
            const auto serverRes = static_cast<std::int32_t>(ProtoReader::findVarint(*recvRsp, 2).value_or(0));
            const auto gzBytes   = ProtoReader::findBytes(*recvRsp, 4);
            if (secureRes != 0 || serverRes != 0 || !gzBytes || gzBytes->empty()) {
                continue;
            }
            auto decompressed = GzipDecompress(*gzBytes);
            if (!decompressed) {
                decompressed = ZlibDecompress(*gzBytes);
            }
            if (decompressed && !decompressed->empty()) {
                co_return std::move(*decompressed);
            }
        }

        if (const auto log = LoggerRegistry::getInstance().getOrCreate("Protocol")) {
            log->warn("SsoRecvLongMsg failed to fetch embedded forward payload (resId={}, candidates={})",
                      resId,
                      candidates.size());
        }
        co_return std::nullopt;
    }

    [[nodiscard]] auto buildSingleNonMediaMsgBody(const CloverNT::Nt::Peer&           peer,
                                                  const CloverNT::Nt::MessageSegment& seg)
            -> std::vector<std::uint8_t> {
        ProtoWriter tmpRt;
        appendNonMediaElem(tmpRt, peer, seg);
        ProtoWriter tmpBody;
        tmpBody.writeMessage(1, tmpRt);
        return std::move(tmpBody).finish();
    }

    void appendRichTextElemsFromMsgBody(ProtoWriter& dstRichText, const std::span<const std::uint8_t> msgBodyBytes) {
        if (const auto rtOpt = ProtoReader::findBytes(msgBodyBytes, 1)) {
            for (const auto el: ProtoReader::findAllBytes(*rtOpt, 2)) {
                dstRichText.writeBytes(2, el);
            }
        }
    }

    [[nodiscard]] auto prepareRawMsgBodyForMultiForward(const CloverNT::Nt::Peer&               peer,
                                                        const std::string&                      senderUid,
                                                        const std::span<const std::uint8_t>     rawBody,
                                                        std::mt19937_64&                        rng,
                                                        std::vector<std::vector<std::uint8_t>>& descendantItems,
                                                        const std::size_t                       currentDepth = 0)
            -> Async::Future<std::vector<std::uint8_t>> {
        std::vector<std::uint8_t> verbatim{rawBody.begin(), rawBody.end()};
        const auto                extracted = ExtractEmbeddedMultiForwardFromMsgBody(rawBody);
        if (!extracted) {
            co_return verbatim;
        }
        if (currentDepth + 1 >= kMaxMultiForwardTreeDepth || extracted->resId.empty()) {
            co_return EncodeDegradedMultiForwardTextMsgBody();
        }

        const auto transmitRes = co_await fetchRawLongMsgTransmit(peer, senderUid, extracted->resId);
        if (!transmitRes || !*transmitRes || (*transmitRes)->empty()) {
            co_return verbatim;
        }

        const auto remapUniseq = std::to_string(1000000000000000000ULL + (rng() % 8000000000000000000ULL));
        if (!RemapFetchedMultiMsgTransmit(**transmitRes, remapUniseq, descendantItems, currentDepth + 1)) {
            co_return verbatim;
        }

        auto rewritten = RewriteEmbeddedMultiForwardMsgBody(*extracted, remapUniseq);
        if (rewritten.empty()) {
            co_return verbatim;
        }
        co_return std::move(rewritten);
    }

    auto uploadMultiForwardArkInternal(const CloverNT::Nt::Peer&              peer,
                                       std::vector<CloverNT::Nt::ForwardNode> nodes,
                                       std::string                            prompt,
                                       std::string                            summary,
                                       std::string                            source,
                                       std::string                            itemFileName,
                                       const std::size_t                      currentDepth = 0)
            -> Async::Future<InternalForwardBuildResult> {
        static std::atomic<std::uint64_t> gSeqCounter{10000};

        const auto selfInfo   = NtStore::instance().getSelfAccount();
        const auto now        = NowUnixSeconds();
        const bool isGroup    = peer.chatType == static_cast<std::int32_t>(CloverNT::Nt::ChatType::Group);
        const bool atMaxDepth = (currentDepth + 1 >= kMaxMultiForwardTreeDepth);

        std::vector<std::int64_t> uinsToResolve;
        uinsToResolve.reserve(nodes.size());
        for (const auto& node: nodes) {
            if (node.senderUid.empty() && node.senderUin > 0) {
                uinsToResolve.push_back(node.senderUin);
            }
        }
        auto       resolvedUidMapRes = co_await resolveUidsBatch(uinsToResolve);
        const auto resolvedUids =
                resolvedUidMapRes ? std::move(*resolvedUidMapRes) : std::map<std::string, std::string>{};

        ProtoWriter                            msgList;
        std::vector<std::vector<std::uint8_t>> descendantItems;
        std::vector<std::string>               previewLines;
        std::mt19937_64                        rng{std::random_device{}()};

        for (const auto& node: nodes) {
            const auto  senderUin  = node.senderUin > 0 ? node.senderUin : selfInfo.uin;
            const auto  senderName = !node.senderName.empty() ? node.senderName
                                                              : (selfInfo.nickname.empty() ? std::to_string(senderUin)
                                                                                           : selfInfo.nickname);
            std::string senderUid  = node.senderUid;
            if (senderUid.empty()) {
                const auto uinKey = std::to_string(senderUin);
                if (const auto it = resolvedUids.find(uinKey); it != resolvedUids.end()) {
                    senderUid = it->second;
                } else {
                    senderUid = NtStore::instance().getUid(senderUin);
                }
            }
            const auto          ts        = node.timestamp > 0 ? node.timestamp : now;
            const std::uint64_t nodeSeq   = gSeqCounter.fetch_add(1, std::memory_order_relaxed);
            const std::uint64_t msgRandom = (rng() & 0x7FFFFFFFULL) | 1ULL;
            const std::uint64_t msgUid    = (0x01000000ULL << 32) | msgRandom;

            // trpc.msg.olpush.RoutingHead
            ProtoWriter routingHead;
            routingHead.writeVarint(1, static_cast<std::uint64_t>(senderUin));
            if (!senderUid.empty()) {
                routingHead.writeString(2, senderUid);
            }
            if (isGroup) {
                ProtoWriter grpInfo;
                try {
                    grpInfo.writeVarint(1, std::stoull(peer.peerUid));
                } catch (...) {}
                grpInfo.writeString(4, senderName);
                routingHead.writeMessage(8, grpInfo);
            } else {
                if (selfInfo.uin > 0) {
                    routingHead.writeVarint(5, static_cast<std::uint64_t>(selfInfo.uin));
                }
                if (!selfInfo.uid.empty()) {
                    routingHead.writeString(6, selfInfo.uid);
                }
                ProtoWriter c2cExt;
                c2cExt.writeString(6, senderName);
                routingHead.writeMessage(7, c2cExt);
            }

            // trpc.msg.olpush.ContentHead
            ProtoWriter contentHead;
            contentHead.writeVarint(1, isGroup ? 82u : 9u);
            contentHead.writeVarint(2, isGroup ? 0u : 4u);
            contentHead.writeVarint(4, msgRandom);
            contentHead.writeVarint(5, nodeSeq);
            contentHead.writeVarint(6, static_cast<std::uint64_t>(ts));
            contentHead.writeVarint(7, 1u);
            contentHead.writeVarint(8, 0u);
            contentHead.writeVarint(9, 0u);
            contentHead.writeVarint(11, nodeSeq);
            contentHead.writeVarint(12, msgUid);

            if (node.segments.size() == 1) {
                if (const auto* rawSeg = node.segments.front().asIf<CloverNT::Nt::RawSeg>();
                    rawSeg != nullptr && rawSeg->kind == "rawMsgBody") {
                    const auto rawBodyBytes = HexToBytes(rawSeg->payload);
                    if (!rawBodyBytes.empty()) {
                        const bool wasEmbeddedForward =
                                ExtractEmbeddedMultiForwardFromMsgBody(rawBodyBytes).has_value();
                        const auto preparedBodyRes = co_await prepareRawMsgBodyForMultiForward(
                                peer, senderUid, rawBodyBytes, rng, descendantItems, currentDepth);
                        const auto& finalBodyBytes =
                                (preparedBodyRes && !preparedBodyRes->empty()) ? *preparedBodyRes : rawBodyBytes;
                        const bool degradedToText = wasEmbeddedForward &&
                                                    !ExtractEmbeddedMultiForwardFromMsgBody(finalBodyBytes).has_value();
                        const std::string rawPreview = (!degradedToText && !rawSeg->summary.empty())
                                                               ? rawSeg->summary
                                                               : SummarizeProtoMsgBodyPreview(finalBodyBytes);
                        if (previewLines.size() < 4) {
                            previewLines.push_back(
                                    std::format("{}: {}", senderName, truncatePreviewSingleLine(rawPreview)));
                        }

                        ProtoWriter singleMsg;
                        singleMsg.writeMessage(1, routingHead);
                        singleMsg.writeMessage(2, contentHead);
                        singleMsg.writeBytes(3, finalBodyBytes);
                        msgList.writeMessage(1, singleMsg);
                        continue;
                    }
                }
            }

            ProtoWriter richText;
            std::string previewText;
            for (const auto& seg: node.segments) {
                if (const auto* img = seg.asIf<CloverNT::Nt::ImageSeg>()) {
                    const auto& mediaSrc =
                            !img->file.empty() ? img->file : (!img->path.empty() ? img->path : img->url);
                    const bool hasServerMeta = !img->fileUuid.empty() || !img->md5.empty();
                    if (!mediaSrc.empty()) {
                        const auto bizType =
                                static_cast<std::int32_t>(ResolveRmFileBizType(isGroup, RmFileMediaKind::Image));
                        auto upRes = co_await uploadNodeMediaWithoutMsg(peer, mediaSrc, bizType, "jpg");
                        if (upRes) {
                            appendImageProtoElems(richText, peer, *img, &*upRes);
                        } else if (hasServerMeta) {
                            if (const auto log = LoggerRegistry::getInstance().getOrCreate("Protocol")) {
                                log->warn(
                                        "Multi-forward image upload failed; falling back to existing metadata: {}",
                                        upRes.error().message);
                            }
                            appendImageProtoElems(richText, peer, *img, nullptr);
                        } else {
                            if (const auto log = LoggerRegistry::getInstance().getOrCreate("Protocol")) {
                                log->error("Multi-forward image upload failed: {}", upRes.error().message);
                            }
                            co_return Unexpected(upRes.error());
                        }
                    } else if (hasServerMeta) {
                        appendImageProtoElems(richText, peer, *img, nullptr);
                    } else {
                        co_return Unexpected(MakeError(ErrorCategory::General,
                                                       CommonErrorCode::InvalidArgument,
                                                       "forward image node has no media source or server metadata"));
                    }
                    previewText += img->summary.empty() ? "[图片]" : img->summary;
                } else if (const auto* vid = seg.asIf<CloverNT::Nt::VideoSeg>()) {
                    const auto& mediaSrc =
                            !vid->file.empty() ? vid->file : (!vid->path.empty() ? vid->path : vid->url);
                    const bool hasServerMeta = !vid->fileUuid.empty() || !vid->md5.empty();
                    if (!mediaSrc.empty()) {
                        const auto bizType =
                                static_cast<std::int32_t>(ResolveRmFileBizType(isGroup, RmFileMediaKind::Video));
                        auto upRes = co_await uploadNodeMediaWithoutMsg(peer, mediaSrc, bizType, "mp4");
                        if (upRes) {
                            appendVideoProtoElem(richText, peer, *vid, &*upRes);
                        } else if (hasServerMeta) {
                            if (const auto log = LoggerRegistry::getInstance().getOrCreate("Protocol")) {
                                log->warn(
                                        "Multi-forward video upload failed; falling back to existing metadata: {}",
                                        upRes.error().message);
                            }
                            appendVideoProtoElem(richText, peer, *vid, nullptr);
                        } else {
                            if (const auto log = LoggerRegistry::getInstance().getOrCreate("Protocol")) {
                                log->error("Multi-forward video upload failed: {}", upRes.error().message);
                            }
                            co_return Unexpected(upRes.error());
                        }
                    } else if (hasServerMeta) {
                        appendVideoProtoElem(richText, peer, *vid, nullptr);
                    } else {
                        co_return Unexpected(MakeError(ErrorCategory::General,
                                                       CommonErrorCode::InvalidArgument,
                                                       "forward video node has no media source or server metadata"));
                    }
                    previewText += "[视频]";
                } else if (const auto* rec = seg.asIf<CloverNT::Nt::VoiceSeg>()) {
                    const auto& mediaSrc = !rec->file.empty() ? rec->file : (!rec->path.empty() ? rec->path : rec->url);
                    if (!mediaSrc.empty()) {
                        const auto bizType =
                                static_cast<std::int32_t>(ResolveRmFileBizType(isGroup, RmFileMediaKind::Voice));
                        auto upRes = co_await uploadNodeMediaWithoutMsg(peer, mediaSrc, bizType, "silk");
                        if (!upRes) {
                            if (const auto log = LoggerRegistry::getInstance().getOrCreate("Protocol")) {
                                log->error("Multi-forward voice upload failed: {}", upRes.error().message);
                            }
                            co_return Unexpected(upRes.error());
                        }
                        if (!upRes->clientMsg.empty()) {
                            ProtoWriter commonElem;
                            commonElem.writeVarint(1, 48u);
                            commonElem.writeBytes(2, upRes->clientMsg);
                            commonElem.writeVarint(3, isGroup ? 22u : 12u);
                            ProtoWriter elem;
                            elem.writeMessage(53, commonElem);
                            richText.writeMessage(2, elem);
                        } else {
                            appendNonMediaElem(richText, peer, seg);
                        }
                    } else {
                        appendNonMediaElem(richText, peer, seg);
                    }
                    previewText += "[语音]";
                } else if (const auto* fwd = seg.asIf<CloverNT::Nt::ForwardSeg>()) {
                    if (atMaxDepth) {
                        appendNonMediaElem(richText,
                                           peer,
                                           CloverNT::Nt::ToSegment(CloverNT::Nt::TextSeg{
                                                   .text = std::string{kDegradedMultiForwardMsgText}}));
                        previewText += kDegradedMultiForwardMsgText;
                    } else if (!fwd->nodesJson.empty()) {
                        auto                     childNodes = CloverNT::Nt::DecodeForwardNodesJson(fwd->nodesJson);
                        CloverNT::Nt::ForwardSeg nestedFwd  = *fwd;
                        if (!childNodes.empty()) {
                            const auto childUniseq =
                                    std::to_string(1000000000000000000ULL + (rng() % 8000000000000000000ULL));
                            if (auto childBuilt = co_await uploadMultiForwardArkInternal(peer,
                                                                                         std::move(childNodes),
                                                                                         fwd->prompt,
                                                                                         fwd->summary,
                                                                                         fwd->source,
                                                                                         childUniseq,
                                                                                         currentDepth + 1)) {
                                nestedFwd.arkJson = std::move(childBuilt->arkJson);
                                if (!childBuilt->namedItemBytes.empty()) {
                                    descendantItems.push_back(std::move(childBuilt->namedItemBytes));
                                }
                                for (auto& subItem: childBuilt->descendantItemBytes) {
                                    descendantItems.push_back(std::move(subItem));
                                }
                            }
                        }
                        appendNonMediaElem(richText, peer, CloverNT::Nt::ToSegment(std::move(nestedFwd)));
                        previewText += "[聊天记录]";
                    } else {
                        const auto segBody         = buildSingleNonMediaMsgBody(peer, seg);
                        const auto preparedBodyRes = co_await prepareRawMsgBodyForMultiForward(
                                peer, senderUid, segBody, rng, descendantItems, currentDepth);
                        const auto& finalSegBody =
                                (preparedBodyRes && !preparedBodyRes->empty()) ? *preparedBodyRes : segBody;
                        appendRichTextElemsFromMsgBody(richText, finalSegBody);
                        previewText += SummarizeProtoMsgBodyPreview(finalSegBody);
                    }
                } else if (seg.is<CloverNT::Nt::JsonSeg>() || seg.is<CloverNT::Nt::XmlSeg>()) {
                    const auto segBody = buildSingleNonMediaMsgBody(peer, seg);
                    if (ExtractEmbeddedMultiForwardFromMsgBody(segBody).has_value()) {
                        const auto preparedBodyRes = co_await prepareRawMsgBodyForMultiForward(
                                peer, senderUid, segBody, rng, descendantItems, currentDepth);
                        const auto& finalSegBody =
                                (preparedBodyRes && !preparedBodyRes->empty()) ? *preparedBodyRes : segBody;
                        appendRichTextElemsFromMsgBody(richText, finalSegBody);
                        previewText += SummarizeProtoMsgBodyPreview(finalSegBody);
                    } else {
                        appendNonMediaElem(richText, peer, seg);
                        previewText += "[" + std::string{seg.typeName()} + "]";
                    }
                } else {
                    appendNonMediaElem(richText, peer, seg);
                    if (const auto* txt = seg.asIf<CloverNT::Nt::TextSeg>()) {
                        previewText += txt->text;
                    } else if (seg.is<CloverNT::Nt::AtAllSeg>()) {
                        previewText += "@全体成员";
                    } else if (const auto* at = seg.asIf<CloverNT::Nt::AtSeg>()) {
                        auto atDisp = !at->name.empty() ? at->name : std::to_string(at->uin);
                        if (!atDisp.starts_with('@')) {
                            atDisp.insert(0, 1, '@');
                        }
                        previewText += atDisp;
                    } else if (const auto* face = seg.asIf<CloverNT::Nt::FaceSeg>()) {
                        previewText += face->name.empty() ? "[表情]" : face->name;
                    } else if (const auto* mf = seg.asIf<CloverNT::Nt::MarketFaceSeg>()) {
                        previewText += mf->summary.empty() ? "[商城表情]" : mf->summary;
                    } else {
                        previewText += "[" + std::string{seg.typeName()} + "]";
                    }
                }
            }
            if (previewLines.size() < 4) {
                previewLines.push_back(std::format("{}: {}", senderName, truncatePreviewSingleLine(previewText)));
            }

            ProtoWriter msgBody;
            msgBody.writeMessage(1, richText);

            ProtoWriter singleMsg;
            singleMsg.writeMessage(1, routingHead);
            singleMsg.writeMessage(2, contentHead);
            singleMsg.writeMessage(3, msgBody);
            msgList.writeMessage(1, singleMsg);
        }

        ProtoWriter rootMsgItem;
        rootMsgItem.writeString(1, "MultiMsg");
        rootMsgItem.writeMessage(2, msgList);

        std::vector<std::uint8_t> namedItemBytes;
        if (!itemFileName.empty() && itemFileName != "MultiMsg") {
            ProtoWriter namedItem;
            namedItem.writeString(1, itemFileName);
            namedItem.writeMessage(2, msgList);
            namedItemBytes = namedItem.bytes();
        }

        // PbMultiMsgTransmit
        ProtoWriter longMsgPayload;
        longMsgPayload.writeMessage(2, rootMsgItem);
        if (!namedItemBytes.empty()) {
            longMsgPayload.writeBytes(2, namedItemBytes);
        }
        for (const auto& subItemBytes: descendantItems) {
            longMsgPayload.writeBytes(2, subItemBytes);
        }
        const auto compressed = GzipCompress(longMsgPayload.bytes());

        ProtoWriter sendInfo;
        ProtoWriter peerInfo;
        if (!peer.peerUid.empty() && !isGroup) {
            peerInfo.writeString(2, peer.peerUid);
        }
        sendInfo.writeVarint(1, isGroup ? 3u : 1u);
        sendInfo.writeMessage(2, peerInfo);
        if (isGroup) {
            try {
                sendInfo.writeVarint(3, std::stoull(peer.peerUid));
            } catch (...) {}
        }
        sendInfo.writeBytes(4, compressed);

#if defined(CloverNT_SYSTEM_WINDOWS)
        constexpr bool kIsWindows = true;
#else
        constexpr bool kIsWindows = false;
#endif
        const auto clientInfoBytes = EncodeLongMsgClientInfo(kIsWindows);

        ProtoWriter ssoReq;
        ssoReq.writeMessage(2, sendInfo);
        ssoReq.writeBytes(15, clientInfoBytes);

        const auto count = nodes.size();
        auto       rsp   = co_await SendRawSso(
                "trpc.group.long_msg_interface.MsgService.SsoSendLongMsg", std::move(ssoReq).finish(), 180000u);
        if (!rsp) {
            co_return Unexpected(rsp.error());
        }
        std::string resId;
        if (const auto sendRsp = ProtoReader::findBytes(*rsp, 2)) {
            resId = ProtoReader::findString(*sendRsp, 3).value_or("");
        }
        if (resId.empty()) {
            co_return Unexpected(MakeError(
                    ErrorCategory::System, CommonErrorCode::OperationFailed, "SsoSendLongMsg returned empty resid"));
        }

        nlohmann::json newsArr = nlohmann::json::array();
        for (const auto& line: previewLines) {
            newsArr.push_back(nlohmann::json{{"text", line}});
        }

        const auto        uniseq = !itemFileName.empty()
                                           ? itemFileName
                                           : std::to_string(1000000000000000000ULL + (rng() % 8000000000000000000ULL));
        const auto* const defaultSource = isGroup ? "群聊的聊天记录" : "聊天记录";
        nlohmann::json    ark{
                {"app", "com.tencent.multimsg"},
                {"config",
                 {
                         {"autosize", 1},
                         {"forward", 1},
                         {"round", 1},
                         {"type", "normal"},
                         {"width", 300},
                 }},
                {"desc", "[聊天记录]"},
                {"extra", nlohmann::json{{"filename", uniseq}, {"tsum", count}}.dump()},
                {"meta",
                 {
                         {"detail",
                          {
                                  {"news", std::move(newsArr)},
                                  {"resid", resId},
                                  {"source", source.empty() ? defaultSource : source},
                                  {"summary", summary.empty() ? std::format("查看{}条转发消息", count) : summary},
                                  {"uniseq", uniseq},
                          }},
                 }},
                {"prompt", prompt.empty() ? "[聊天记录]" : prompt},
                {"ver", "0.0.0.5"},
                {"view", "contact"},
        };
        co_return InternalForwardBuildResult{
                .resId               = std::move(resId),
                .arkJson             = ark.dump(),
                .namedItemBytes      = std::move(namedItemBytes),
                .descendantItemBytes = std::move(descendantItems),
        };
    }

} // namespace

auto UploadAndBuildMultiForwardArk(const CloverNT::Nt::Peer&              peer,
                                   std::vector<CloverNT::Nt::ForwardNode> nodes,
                                   std::string                            prompt,
                                   std::string                            summary,
                                   std::string source) -> Async::Future<MultiForwardArkResult> {
    auto res = co_await uploadMultiForwardArkInternal(
            peer, std::move(nodes), std::move(prompt), std::move(summary), std::move(source), {});
    if (!res) {
        co_return Unexpected(res.error());
    }
    co_return MultiForwardArkResult{
            .resId   = std::move(res->resId),
            .arkJson = std::move(res->arkJson),
    };
}

auto FetchMultiForwardByResId(std::string resId) -> Async::Future<std::vector<CloverNT::Nt::MessageRecord>> {
    if (resId.empty()) {
        co_return Unexpected(MakeError(ErrorCategory::General, CommonErrorCode::InvalidArgument, "resId is empty"));
    }
    const auto transmitRes = co_await fetchRawLongMsgTransmit(CloverNT::Nt::Peer{}, {}, resId, 30000u);
    if (!transmitRes) {
        co_return Unexpected(transmitRes.error());
    }
    if (!*transmitRes || (*transmitRes)->empty()) {
        co_return Unexpected(
                MakeError(ErrorCategory::System, CommonErrorCode::ParseFailed, "SsoRecvLongMsg empty payload"));
    }

    std::vector<CloverNT::Nt::MessageRecord> out;
    for (const auto actionBytes: ProtoReader::findAllBytes(**transmitRes, 2)) {
        const auto actionName = ProtoReader::findString(actionBytes, 1).value_or("");
        if (!actionName.empty() && actionName != "MultiMsg") {
            continue;
        }
        const auto actionData = ProtoReader::findBytes(actionBytes, 2);
        if (!actionData) {
            continue;
        }
        for (const auto msgBytes: ProtoReader::findAllBytes(*actionData, 1)) {
            out.push_back(DecodeProtoMultiMsgRecord(msgBytes));
        }
        break;
    }
    co_return out;
}

} // namespace CloverNT::Core::Nt::Protocol
