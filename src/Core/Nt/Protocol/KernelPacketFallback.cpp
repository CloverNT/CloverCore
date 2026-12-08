#include <CloverNT/API/HostEnv.hpp>
#include <CloverNT/API/Logger.hpp>
#include <CloverNT/API/Nt/MessageBuilder.hpp>
#include <CloverNT/API/Nt/Packet.hpp>
#include <CloverNT/Core/Nt/Protocol/KernelPacketFallback.hpp>
#include <CloverNT/Core/Nt/Protocol/MediaInspector.hpp>
#include <CloverNT/Core/Nt/Protocol/ProtoWire.hpp>
#include <CloverNT/Core/Nt/Session/NtEventRouter.hpp>
#include <CloverNT/Core/Nt/Session/NtKernelDispatcher.hpp>
#include <CloverNT/Core/Nt/Session/NtSessionBridge.hpp>
#include <CloverNT/Core/Nt/Store/NtStore.hpp>
#include <CloverNT/Core/Nt/Store/ResourceResolver.hpp>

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

namespace CloverNT::Core::NtEngine::PacketFallback {

namespace {

    [[nodiscard]] auto ntClientVersionTag() -> std::string {
        const auto env = Host::environment();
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
        std::string               fileName;
        std::int64_t              fileSize{};
        std::int32_t              width{};
        std::int32_t              height{};
        std::int32_t              duration{};
        std::int32_t              ntPicType{1000};
        std::vector<std::uint8_t> clientMsg;
    };

    [[nodiscard]] auto uploadNodeMediaWithoutMsg(const Nt::Peer&        peer,
                                                 const std::string_view mediaInput,
                                                 const std::int32_t     bizType,
                                                 const std::string_view defaultExt)
            -> Async::Future<std::optional<UploadedNodeMedia>> {
        if (mediaInput.empty() || !NtSessionBridge::instance().isSessionReady()) {
            co_return std::nullopt;
        }
        auto resolved = resolveMediaResource(mediaInput, defaultExt);
        if (!resolved) {
            co_return std::nullopt;
        }

        UploadedNodeMedia meta{};
        meta.md5HexStr = resolved->md5Hex;
        meta.fileName  = resolved->fileName;
        meta.fileSize  = resolved->fileSize;
        if (defaultExt == "jpg") {
            const auto img = inspectImageFile(resolved->localPath);
            meta.width     = img.width;
            meta.height    = img.height;
            meta.ntPicType = img.ntPicType;
            meta.fileName  = std::format("{}.{}", resolved->md5Hex, img.extension);
        } else if (defaultExt == "mp4") {
            const auto vid = inspectVideoFile(resolved->localPath);
            meta.width     = vid.width;
            meta.height    = vid.height;
            meta.duration  = vid.durationSeconds;
        } else if (defaultExt == "silk") {
            const auto aud = inspectAudioFile(resolved->localPath);
            meta.duration  = aud.durationSeconds;
        }

        const auto        transferId = nextTransferId();
        const std::string localPath  = pathToUtf8(resolved->localPath);
        const std::string peerUid    = peer.peerUid;

        auto waitFut = co_await NtSessionBridge::instance().runAsync<Async::Future<UploadedRichMediaResult>>(
                [transferId, bizType, localPath, peerUid](
                        v8::Isolate*                                                  iso,
                        const v8::Local<v8::Context>                                  ctx,
                        const Async::Promise<Async::Future<UploadedRichMediaResult>>& p) {
                    const auto rmSvc = resolveKernelService(iso, ctx, "RichMediaService");
                    if (rmSvc.IsEmpty()) {
                        p.reject(makeError(
                                ErrorCategory::Plugin, CommonErrorCode::InvalidState, "RichMediaService unavailable"));
                        return;
                    }
                    auto uploadDoneFut = NtEventRouter::instance().awaitRichMediaUpload(iso, ctx, localPath, 30000);

                    const auto req = v8::Object::New(iso);
                    setProp(ctx, req, "transferId", v8::Integer::NewFromUnsigned(iso, transferId));
                    setPropInt(ctx, req, "bizType", bizType);
                    setPropStr(ctx, req, "filePath", localPath);
                    setPropStr(ctx, req, "peerUid", peerUid);
                    setPropBool(ctx, req, "useNTV2", true);
                    v8::Local<v8::Value> args[1] = {req};
                    if (auto callRes = callMethod(ctx, rmSvc, "uploadRMFileWithoutMsg", args); !callRes) {
                        NtEventRouter::instance().cancelRichMediaUpload(localPath, callRes.error());
                        p.reject(callRes.error());
                        return;
                    }
                    p.resolve(std::move(uploadDoneFut));
                });
        if (!waitFut) {
            co_return std::nullopt;
        }
        auto uploaded = co_await std::move(*waitFut);
        if (!uploaded || uploaded->errCode != 0) {
            co_return std::nullopt;
        }
        meta.fileId    = uploaded->fileId;
        meta.clientMsg = std::move(uploaded->clientMsg);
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
        auto fetched = co_await callKernel<std::map<std::string, std::string>>(
                "UixConvertService",
                "getUid",
                [missing](v8::Isolate* iso, v8::Local<v8::Context> ctx, std::vector<v8::Local<v8::Value>>& args) {
                    args.emplace_back(makeV8StringSet(iso, ctx, missing));
                },
                [](v8::Isolate* iso, const v8::Local<v8::Context> ctx, const v8::Local<v8::Value> val) {
                    std::map<std::string, std::string> mapOut;
                    if (!val->IsObject()) {
                        return mapOut;
                    }
                    const auto uidInfo = getProp(ctx, val.As<v8::Object>(), "uidInfo");
                    forEachV8MapOrObject(iso, ctx, uidInfo, [&](const std::string& k, const v8::Local<v8::Value> v) {
                        const auto uid = toUtf8(iso, v);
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

    void appendImageProtoElems(ProtoWriter&              richText,
                               const Nt::Peer&           peer,
                               const Nt::MessageSegment& seg,
                               const UploadedNodeMedia*  uploaded) {
        const bool isGroup = peer.chatType == static_cast<std::int32_t>(Nt::ChatType::Group);
        if (uploaded != nullptr && !uploaded->clientMsg.empty()) {
            ProtoWriter commonElem;
            commonElem.writeVarint(1, 48u);
            commonElem.writeBytes(2, uploaded->clientMsg);
            commonElem.writeVarint(3, isGroup ? 20u : 10u);
            ProtoWriter elem;
            elem.writeMessage(53, commonElem);
            richText.writeMessage(2, elem);
        }

        const std::string md5Str =
                uploaded && !uploaded->md5HexStr.empty() ? uploaded->md5HexStr : seg.md5.value_or("");
        const auto md5Raw = hexToBytes(md5Str);
        const auto width  = uploaded && uploaded->width > 0 ? uploaded->width : seg.width.value_or(0);
        const auto height = uploaded && uploaded->height > 0 ? uploaded->height : seg.height.value_or(0);
        const auto picType =
                static_cast<std::uint32_t>(uploaded && uploaded->ntPicType > 0 ? uploaded->ntPicType : 1000);
        const auto size  = uploaded && uploaded->fileSize > 0 ? uploaded->fileSize : seg.size.value_or(0);
        const auto uuid  = uploaded && !uploaded->fileId.empty() ? uploaded->fileId : seg.id.value_or("");
        const auto fname = uploaded && !uploaded->fileName.empty() ? uploaded->fileName
                                                                   : (md5Str.empty() ? "image.jpg" : (md5Str + ".jpg"));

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
            if (seg.summary && !seg.summary->empty()) {
                ProtoWriter pbResv;
                pbResv.writeVarint(1, static_cast<std::uint32_t>(seg.subType.value_or(0)));
                pbResv.writeString(8, *seg.summary);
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

    void appendVideoProtoElem(ProtoWriter&              richText,
                              const Nt::Peer&           peer,
                              const Nt::MessageSegment& seg,
                              const UploadedNodeMedia*  uploaded) {
        const bool isGroup = peer.chatType == static_cast<std::int32_t>(Nt::ChatType::Group);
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
        const auto  uuid = uploaded && !uploaded->fileId.empty() ? uploaded->fileId : seg.id.value_or("");
        const auto  md5Raw =
                hexToBytes((uploaded && !uploaded->md5HexStr.empty()) ? uploaded->md5HexStr : seg.md5.value_or(""));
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
                                                                 : seg.duration.value_or(1)));
        videoFile.writeVarint(6,
                              static_cast<std::uint64_t>(uploaded && uploaded->fileSize > 0 ? uploaded->fileSize
                                                                                            : seg.size.value_or(0)));
        videoFile.writeVarint(
                7,
                static_cast<std::uint32_t>(uploaded && uploaded->width > 0 ? uploaded->width : seg.width.value_or(0)));
        videoFile.writeVarint(8,
                              static_cast<std::uint32_t>(uploaded && uploaded->height > 0 ? uploaded->height
                                                                                          : seg.height.value_or(0)));
        ProtoWriter elem;
        elem.writeMessage(19, videoFile);
        richText.writeMessage(2, elem);
    }

    void appendNonMediaElem(ProtoWriter& richText, const Nt::MessageSegment& seg) {
        if (seg.type == "text") {
            ProtoWriter textMsg;
            textMsg.writeString(1, seg.text.value_or(""));
            ProtoWriter elem;
            elem.writeMessage(1, textMsg);
            richText.writeMessage(2, elem);
        } else if (seg.type == "at" || seg.type == "atAll") {
            ProtoWriter textMsg;
            std::string display;
            if (seg.type == "atAll") {
                display = "@全体成员";
            } else {
                display = seg.name.value_or(std::to_string(seg.uin.value_or(0)));
                if (!display.starts_with('@')) {
                    display = "@" + display;
                }
            }
            textMsg.writeString(1, display);
            ProtoWriter pbResv;
            pbResv.writeVarint(3, seg.type == "atAll" ? 1u : 2u);
            if (seg.type == "at") {
                if (seg.uin && *seg.uin > 0) {
                    pbResv.writeVarint(4, static_cast<std::uint64_t>(*seg.uin));
                }
                if (seg.uid && !seg.uid->empty()) {
                    pbResv.writeString(9, *seg.uid);
                } else if (seg.uin && *seg.uin > 0) {
                    if (const auto uid = NtStore::instance().getUid(*seg.uin); !uid.empty()) {
                        pbResv.writeString(9, uid);
                    }
                }
            } else {
                pbResv.writeString(9, "all");
            }
            textMsg.writeMessage(12, pbResv);
            ProtoWriter elem;
            elem.writeMessage(1, textMsg);
            richText.writeMessage(2, elem);
        } else if (seg.type == "face") {
            std::int32_t faceId = 0;
            if (seg.id) {
                try {
                    faceId = std::stoi(*seg.id);
                } catch (...) {}
            }
            if (faceId >= 260) {
                ProtoWriter qFace;
                qFace.writeVarint(1, static_cast<std::uint32_t>(faceId));
                qFace.writeVarint(2, static_cast<std::uint32_t>(faceId));
                if (seg.name && !seg.name->empty()) {
                    qFace.writeString(4, *seg.name);
                }
                ProtoWriter commonElem;
                commonElem.writeVarint(1, seg.subType.value_or(0) == 1 ? 37u : 33u);
                commonElem.writeMessage(2, qFace);
                commonElem.writeVarint(3, 1u);
                ProtoWriter elem;
                elem.writeMessage(53, commonElem);
                richText.writeMessage(2, elem);
            } else {
                ProtoWriter faceMsg;
                faceMsg.writeVarint(1, static_cast<std::uint32_t>(faceId));
                ProtoWriter elem;
                elem.writeMessage(2, faceMsg);
                richText.writeMessage(2, elem);
            }
        } else if (seg.type == "marketFace") {
            ProtoWriter mf;
            mf.writeString(1, seg.summary.value_or("[商城表情]"));
            mf.writeVarint(2, 6u);
            mf.writeVarint(3, 1u);
            if (seg.id) {
                mf.writeBytes(4, hexToBytes(*seg.id));
            }
            mf.writeVarint(5, static_cast<std::uint32_t>(seg.width.value_or(0)));
            mf.writeVarint(6, 3u);
            if (seg.md5) {
                mf.writeString(7, *seg.md5);
            }
            mf.writeVarint(10, 200u);
            mf.writeVarint(11, 200u);
            ProtoWriter elem;
            elem.writeMessage(6, mf);
            richText.writeMessage(2, elem);
        } else if (seg.type == "markdown") {
            ProtoWriter md;
            md.writeString(1, seg.text.value_or(""));
            ProtoWriter commonElem;
            commonElem.writeVarint(1, 45u); // Markdown Elem service_type = 45
            commonElem.writeMessage(2, md);
            commonElem.writeVarint(3, 1u);
            ProtoWriter elem;
            elem.writeMessage(53, commonElem);
            richText.writeMessage(2, elem);
        } else if (seg.type == "json" || seg.type == "forward") {
            std::string jsonStr = seg.text.value_or("");
            if (seg.type == "forward" && !jsonStr.starts_with('{')) {
                const auto     resId = seg.id.value_or("");
                nlohmann::json nestedArk{
                        {"app", "com.tencent.multimsg"},
                        {"config", {{"autosize", 1}, {"forward", 1}, {"round", 1}, {"type", "normal"}, {"width", 300}}},
                        {"desc", "[聊天记录]"},
                        {"meta",
                         {{"detail",
                           {
                                   {"news", nlohmann::json::array({{{"text", "[聊天记录]"}}})},
                                   {"resid", resId},
                                   {"source", "聊天记录"},
                                   {"summary", seg.summary.value_or("查看转发消息")},
                                   {"uniseq", resId},
                           }}}},
                        {"prompt", "[聊天记录]"},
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
        } else if (seg.type == "xml") {
            const auto                xmlStr = seg.text.value_or("");
            std::vector<std::uint8_t> xmlBytes;
            xmlBytes.reserve(xmlStr.size() + 1);
            xmlBytes.push_back(0x00);
            xmlBytes.insert(xmlBytes.end(), xmlStr.begin(), xmlStr.end());
            ProtoWriter richMsg;
            richMsg.writeBytes(1, xmlBytes);
            richMsg.writeVarint(2, static_cast<std::uint32_t>(seg.subType.value_or(60)));
            ProtoWriter elem;
            elem.writeMessage(12, richMsg);
            richText.writeMessage(2, elem);
        } else if (seg.type == "reply") {
            ProtoWriter  srcMsg;
            std::int64_t seq = seg.size.value_or(0);
            std::int64_t uin = seg.uin.value_or(0);
            std::int64_t ts  = 0;
            if (seg.id && !seg.id->empty()) {
                std::int64_t parsed  = 0;
                const auto [ptr, ec] = std::from_chars(seg.id->data(), seg.id->data() + seg.id->size(), parsed);
                std::optional<StoredMessageRef> stored;
                if (ec == std::errc{} && ptr == seg.id->data() + seg.id->size() && parsed > 0 && parsed <= INT32_MAX) {
                    stored = NtStore::instance().lookupMessageById(static_cast<std::int32_t>(parsed));
                }
                if (!stored) {
                    stored = NtStore::instance().lookupMessageByRawMsgId(*seg.id);
                }
                if (stored) {
                    if (seq <= 0)
                        seq = stored->msgSeq;
                    if (uin <= 0)
                        uin = stored->senderUin;
                    ts = stored->timestamp;
                }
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
            if (seg.text && !seg.text->empty()) {
                ProtoWriter origText;
                origText.writeString(1, *seg.text);
                ProtoWriter origElem;
                origElem.writeMessage(1, origText);
                srcMsg.writeMessage(5, origElem);
            }
            ProtoWriter elem;
            elem.writeMessage(45, srcMsg);
            richText.writeMessage(2, elem);
        } else {
            ProtoWriter textMsg;
            textMsg.writeString(1, seg.summary.value_or("[" + seg.type + "]"));
            ProtoWriter elem;
            elem.writeMessage(1, textMsg);
            richText.writeMessage(2, elem);
        }
    }

} // namespace

auto sendRawSso(std::string command, std::vector<std::uint8_t> body, const std::uint32_t timeoutMs)
        -> Async::Future<std::vector<std::uint8_t>> {
    if (!Nt::ready()) {
        return Async::Future<std::vector<std::uint8_t>>::rejected(
                makeError(ErrorCategory::System, CommonErrorCode::InvalidState, "QQNT SSO transport is not ready"));
    }
    const auto effectiveTimeout = std::chrono::milliseconds{timeoutMs > 0 ? timeoutMs : 10000u};
    Async::Promise<std::vector<std::uint8_t>> promise;
    auto                                      future = promise.future();
    std::thread([p       = std::move(promise),
                 cmd     = std::move(command),
                 payload = std::move(body),
                 effectiveTimeout]() mutable {
        auto resp = Nt::call(cmd, payload, effectiveTimeout);
        if (!resp) {
            p.reject(makeError(ErrorCategory::System, CommonErrorCode::Timeout, "SSO call timed out: " + cmd));
            return;
        }
        p.resolve(std::move(resp->body));
    }).detach();
    return future;
}

auto callOidb(const std::uint32_t       cmd,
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
                        if (auto cmdVal = callMethod(ctx, util, "getSsoCmdOfOidbReq", cmdArgs);
                            cmdVal && (*cmdVal)->IsString()) {
                            if (const auto s = toUtf8(iso, *cmdVal); !s.empty()) {
                                ssoCmd = s;
                            }
                        }
                        v8::Local<v8::Value> bufArgs[3] = {
                                v8::Integer::NewFromUnsigned(iso, cmd),
                                v8::Integer::NewFromUnsigned(iso, serviceType),
                                makeV8Uint8Array(iso, body),
                        };
                        if (auto bufVal = callMethod(ctx, util, "getSsoBufferOfOidbReq", bufArgs);
                            bufVal && (*bufVal)->IsArrayBufferView()) {
                            outBuf = extractV8Bytes(*bufVal);
                        }
                    }
                    if (outBuf.empty()) {
                        outBuf = encodeOidbPacket(cmd, serviceType, body, ntClientVersionTag());
                    }
                    p.resolve({std::move(ssoCmd), std::move(outBuf)});
                });
        if (!built) {
            co_return unexpected(built.error());
        }
        ssoCmd = std::move(built->first);
        ssoBuf = std::move(built->second);
    } else {
        ssoBuf = encodeOidbPacket(cmd, serviceType, body, ntClientVersionTag());
    }

    auto raw = co_await sendRawSso(std::move(ssoCmd), std::move(ssoBuf), timeoutMs);
    if (!raw) {
        co_return unexpected(raw.error());
    }
    auto env = decodeOidbPacket(*raw);
    if (!env) {
        co_return unexpected(env.error());
    }
    if (env->result != 0) {
        co_return unexpected(makeError(
                ErrorCategory::System,
                CommonErrorCode::OperationFailed,
                std::format("OIDB 0x{:x}_{} failed (result={}): {}", cmd, serviceType, env->result, env->errorMsg)));
    }
    co_return std::move(env->body);
}

auto setGroupSpecialTitle0x8fc_2(const std::int64_t groupId,
                                 std::string        memberUid,
                                 std::string        specialTitle,
                                 const std::int64_t expireSeconds) -> Async::Future<void> {
    auto body = encodeSpecialTitle0x8fc_2Body(groupId, memberUid, specialTitle, expireSeconds);
    if (auto rsp = co_await callOidb(0x8fc, 2, std::move(body)); !rsp) {
        throw std::runtime_error(rsp.error().message);
    }
    co_return;
}

auto groupSignIn0xeb7_1(const std::int64_t selfUin, const std::int64_t groupId, std::string qqVersion)
        -> Async::Future<void> {
    if (qqVersion.empty()) {
        qqVersion = Host::environment().qqVersion;
    }
    auto body = encodeGroupSignIn0xeb7_1Body(selfUin, groupId, qqVersion);
    if (auto rsp = co_await callOidb(0xeb7, 1, std::move(body)); !rsp) {
        throw std::runtime_error(rsp.error().message);
    }
    co_return;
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

    [[nodiscard]] auto decodeLightAppJsonPayload(const std::span<const std::uint8_t> data)
            -> std::optional<std::string> {
        if (data.empty()) {
            return std::nullopt;
        }
        if (data[0] == 0x00u) {
            return std::string{reinterpret_cast<const char*>(data.data() + 1), data.size() - 1};
        }
        if (data[0] == 0x01u && data.size() > 1) {
            if (const auto decomp = zlibDecompress(data.subspan(1)); decomp && !decomp->empty()) {
                return std::string{reinterpret_cast<const char*>(decomp->data()), decomp->size()};
            }
            return std::nullopt;
        }
        if (data[0] == static_cast<std::uint8_t>('{')) {
            return std::string{reinterpret_cast<const char*>(data.data()), data.size()};
        }
        return std::nullopt;
    }

    [[nodiscard]] auto fetchRawLongMsgTransmit(const Nt::Peer&     peer,
                                               const std::string&  hintSenderUid,
                                               const std::string&  resId,
                                               const std::uint32_t timeoutMs = 15000u)
            -> Async::Future<std::optional<std::vector<std::uint8_t>>> {
        if (resId.empty()) {
            co_return std::nullopt;
        }
        const auto self      = NtStore::instance().getSelfAccount();
        const auto storedMsg = NtStore::instance().lookupMessageByForwardResId(resId);
        const auto fwdRef    = NtStore::instance().lookupForwardResId(resId);

        std::uint32_t primaryChatType = 3u;
        if (storedMsg && storedMsg->chatType > 0) {
            primaryChatType = storedMsg->chatType == static_cast<std::int32_t>(Nt::ChatType::Group) ? 3u : 1u;
        } else if (fwdRef && fwdRef->chatType > 0) {
            primaryChatType = fwdRef->chatType == static_cast<std::int32_t>(Nt::ChatType::Group) ? 3u : 1u;
        } else if (peer.chatType > 0) {
            primaryChatType = peer.chatType == static_cast<std::int32_t>(Nt::ChatType::Group) ? 3u : 1u;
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

        if (storedMsg) {
            addCandidate(primaryChatType, storedMsg->senderUid);
        }
        addCandidate(primaryChatType, hintSenderUid);
        addCandidate(primaryChatType, self.uid);
        if (storedMsg) {
            addCandidate(altChatType, storedMsg->senderUid);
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
        const auto recvClientInfo = encodeLongMsgClientInfo(kIsWindows, 2u);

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

            auto rsp = co_await sendRawSso(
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
            auto decompressed = gzipDecompress(*gzBytes);
            if (!decompressed) {
                decompressed = zlibDecompress(*gzBytes);
            }
            if (decompressed && !decompressed->empty()) {
                co_return std::move(*decompressed);
            }
        }

        if (const auto log = LoggerRegistry::getInstance().getOrCreate("PacketFallback")) {
            log->warn("SsoRecvLongMsg failed to fetch embedded forward payload (resId={}, candidates={})",
                      resId,
                      candidates.size());
        }
        co_return std::nullopt;
    }

    [[nodiscard]] auto summarizeRawMsgBodyPreview(const std::span<const std::uint8_t> rawBody) -> std::string {
        if (extractEmbeddedMultiForwardFromMsgBody(rawBody).has_value()) {
            return "[聊天记录]";
        }
        std::string out;
        if (const auto rt = ProtoReader::findBytes(rawBody, 1)) {
            bool skipReplyLeadingAt = false;
            for (const auto el: ProtoReader::findAllBytes(*rt, 2)) {
                if (ProtoReader::findBytes(el, 45).has_value()) {
                    skipReplyLeadingAt = true;
                    break;
                }
            }
            for (const auto el: ProtoReader::findAllBytes(*rt, 2)) {
                if (const auto txt = ProtoReader::findBytes(el, 1)) {
                    const auto s = ProtoReader::findString(*txt, 1).value_or("");
                    if (skipReplyLeadingAt && txt->size() > s.size() && s.starts_with('@')) {
                        skipReplyLeadingAt = false;
                        continue;
                    }
                    out += s;
                } else if (ProtoReader::findBytes(el, 2).has_value()) {
                    out += "[表情]";
                } else if (ProtoReader::findBytes(el, 4).has_value() || ProtoReader::findBytes(el, 8).has_value()) {
                    out += "[图片]";
                } else if (const auto mf = ProtoReader::findBytes(el, 6)) {
                    out += ProtoReader::findString(*mf, 1).value_or("[商城表情]");
                } else if (ProtoReader::findBytes(el, 19).has_value()) {
                    out += "[视频]";
                } else if (const auto la = ProtoReader::findBytes(el, 51)) {
                    if (const auto laBytes = ProtoReader::findBytes(*la, 1)) {
                        if (const auto js = decodeLightAppJsonPayload(*laBytes)) {
                            const auto parsed = nlohmann::json::parse(*js, nullptr, false);
                            if (parsed.is_object()) {
                                if (parsed.value("app", "") == "com.tencent.multimsg") {
                                    out += "[聊天记录]";
                                } else {
                                    out += parsed.value("prompt", "[卡片消息]");
                                }
                                continue;
                            }
                        }
                    }
                    out += "[卡片消息]";
                } else if (const auto ce = ProtoReader::findBytes(el, 53)) {
                    const auto svcType = ProtoReader::findVarint(*ce, 1).value_or(0);
                    const auto bizType = ProtoReader::findVarint(*ce, 3).value_or(0);
                    if (svcType == 33u || svcType == 37u) {
                        out += "[表情]";
                    } else if (svcType == 45u) {
                        if (const auto md = ProtoReader::findBytes(*ce, 2)) {
                            out += ProtoReader::findString(*md, 1).value_or("[Markdown]");
                        } else {
                            out += "[Markdown]";
                        }
                    } else if (svcType == 48u && (bizType == 12u || bizType == 22u)) {
                        out += "[语音]";
                    }
                }
            }
            if (ProtoReader::findBytes(*rt, 3).has_value() && out.empty()) {
                out += "[文件]";
            }
            if (ProtoReader::findBytes(*rt, 4).has_value() && out.empty()) {
                out += "[语音]";
            }
        }
        return out.empty() ? std::string{"[消息]"} : out;
    }

    [[nodiscard]] auto buildSingleNonMediaMsgBody(const Nt::MessageSegment& seg) -> std::vector<std::uint8_t> {
        ProtoWriter tmpRt;
        appendNonMediaElem(tmpRt, seg);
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

    [[nodiscard]] auto prepareRawMsgBodyForMultiForward(const Nt::Peer&                         peer,
                                                        const std::string&                      senderUid,
                                                        const std::span<const std::uint8_t>     rawBody,
                                                        std::mt19937_64&                        rng,
                                                        std::vector<std::vector<std::uint8_t>>& descendantItems,
                                                        const std::size_t                       currentDepth = 0)
            -> Async::Future<std::vector<std::uint8_t>> {
        std::vector<std::uint8_t> verbatim{rawBody.begin(), rawBody.end()};
        const auto                extracted = extractEmbeddedMultiForwardFromMsgBody(rawBody);
        if (!extracted) {
            co_return verbatim;
        }
        if (currentDepth + 1 >= kMaxMultiForwardTreeDepth || extracted->resId.empty()) {
            co_return encodeDegradedMultiForwardTextMsgBody();
        }

        const auto transmitRes = co_await fetchRawLongMsgTransmit(peer, senderUid, extracted->resId);
        if (!transmitRes || !*transmitRes || (*transmitRes)->empty()) {
            co_return verbatim;
        }

        const auto remapUniseq = std::to_string(1000000000000000000ULL + (rng() % 8000000000000000000ULL));
        if (!remapFetchedMultiMsgTransmit(**transmitRes, remapUniseq, descendantItems, currentDepth + 1)) {
            co_return verbatim;
        }

        auto rewritten = rewriteEmbeddedMultiForwardMsgBody(*extracted, remapUniseq);
        if (rewritten.empty()) {
            co_return verbatim;
        }
        co_return std::move(rewritten);
    }

    auto uploadMultiForwardArkInternal(const Nt::Peer&              peer,
                                       std::vector<Nt::ForwardNode> nodes,
                                       std::string                  prompt,
                                       std::string                  summary,
                                       std::string                  source,
                                       std::string                  itemFileName,
                                       const std::size_t            currentDepth = 0)
            -> Async::Future<InternalForwardBuildResult> {
        static std::atomic<std::uint64_t> gSeqCounter{10000};

        const auto selfInfo   = NtStore::instance().getSelfAccount();
        const auto now        = nowUnixSeconds();
        const bool isGroup    = peer.chatType == static_cast<std::int32_t>(Nt::ChatType::Group);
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

            if (node.segments.size() == 1 && node.segments.front().type == "rawMsgBody") {
                const auto& rawSeg       = node.segments.front();
                const auto  rawBodyBytes = hexToBytes(rawSeg.text.value_or(""));
                if (!rawBodyBytes.empty()) {
                    const bool wasEmbeddedForward = extractEmbeddedMultiForwardFromMsgBody(rawBodyBytes).has_value();
                    const auto preparedBodyRes    = co_await prepareRawMsgBodyForMultiForward(
                            peer, senderUid, rawBodyBytes, rng, descendantItems, currentDepth);
                    const auto& finalBodyBytes =
                            (preparedBodyRes && !preparedBodyRes->empty()) ? *preparedBodyRes : rawBodyBytes;
                    const bool degradedToText =
                            wasEmbeddedForward && !extractEmbeddedMultiForwardFromMsgBody(finalBodyBytes).has_value();
                    const std::string rawPreview = (!degradedToText && rawSeg.summary && !rawSeg.summary->empty())
                                                           ? *rawSeg.summary
                                                           : summarizeRawMsgBodyPreview(finalBodyBytes);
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

            ProtoWriter richText;
            std::string previewText;
            for (const auto& seg: node.segments) {
                if (seg.type == "image") {
                    const auto mediaSrc = seg.file.value_or(seg.url.value_or(""));
                    // RMFileBizType: 6 = GroupPic, 5 = C2CPic
                    auto upRes = co_await uploadNodeMediaWithoutMsg(peer, mediaSrc, isGroup ? 6 : 5, "jpg");
                    const UploadedNodeMedia* upPtr = (upRes && *upRes) ? &(**upRes) : nullptr;
                    appendImageProtoElems(richText, peer, seg, upPtr);
                    previewText += seg.summary.value_or("[图片]");
                } else if (seg.type == "video") {
                    const auto mediaSrc = seg.file.value_or(seg.url.value_or(""));
                    // RMFileBizType: 9 = GroupVideo, 8 = C2CVideo
                    auto upRes = co_await uploadNodeMediaWithoutMsg(peer, mediaSrc, isGroup ? 9 : 8, "mp4");
                    const UploadedNodeMedia* upPtr = upRes && *upRes ? &**upRes : nullptr;
                    appendVideoProtoElem(richText, peer, seg, upPtr);
                    previewText += "[视频]";
                } else if (seg.type == "record") {
                    const auto mediaSrc = seg.file.value_or(seg.url.value_or(""));
                    // RMFileBizType: 11 = GroupPtt, 10 = C2CPtt
                    if (auto upRes = co_await uploadNodeMediaWithoutMsg(peer, mediaSrc, isGroup ? 11 : 10, "silk");
                        upRes && *upRes && !(*upRes)->clientMsg.empty()) {
                        ProtoWriter commonElem;
                        commonElem.writeVarint(1, 48u);
                        commonElem.writeBytes(2, (*upRes)->clientMsg);
                        commonElem.writeVarint(3, isGroup ? 22u : 12u);
                        ProtoWriter elem;
                        elem.writeMessage(53, commonElem);
                        richText.writeMessage(2, elem);
                    } else {
                        appendNonMediaElem(richText, seg);
                    }
                    previewText += "[语音]";
                } else if (seg.type == "forward") {
                    if (atMaxDepth) {
                        Nt::MessageSegment degradedSeg;
                        degradedSeg.type = "text";
                        degradedSeg.text = std::string{kDegradedMultiForwardMsgText};
                        appendNonMediaElem(richText, degradedSeg);
                        previewText += kDegradedMultiForwardMsgText;
                    } else if (const auto nIt = seg.extra ? seg.extra->find("nodesJson") : decltype(seg.extra->end()){};
                               seg.extra && nIt != seg.extra->end() && !nIt->second.empty()) {
                        auto        childNodes = Nt::decodeForwardNodesJson(nIt->second);
                        std::string childSource;
                        if (const auto sIt = seg.extra->find("source"); sIt != seg.extra->end()) {
                            childSource = sIt->second;
                        }
                        Nt::MessageSegment nestedSeg = seg;
                        if (!childNodes.empty()) {
                            const auto childUniseq =
                                    std::to_string(1000000000000000000ULL + (rng() % 8000000000000000000ULL));
                            if (auto childBuilt = co_await uploadMultiForwardArkInternal(peer,
                                                                                         std::move(childNodes),
                                                                                         seg.text.value_or(""),
                                                                                         seg.summary.value_or(""),
                                                                                         std::move(childSource),
                                                                                         childUniseq,
                                                                                         currentDepth + 1)) {
                                nestedSeg.text = std::move(childBuilt->arkJson);
                                if (!childBuilt->namedItemBytes.empty()) {
                                    descendantItems.push_back(std::move(childBuilt->namedItemBytes));
                                }
                                for (auto& subItem: childBuilt->descendantItemBytes) {
                                    descendantItems.push_back(std::move(subItem));
                                }
                            }
                        }
                        appendNonMediaElem(richText, nestedSeg);
                        previewText += "[聊天记录]";
                    } else {
                        const auto segBody         = buildSingleNonMediaMsgBody(seg);
                        const auto preparedBodyRes = co_await prepareRawMsgBodyForMultiForward(
                                peer, senderUid, segBody, rng, descendantItems, currentDepth);
                        const auto& finalSegBody =
                                (preparedBodyRes && !preparedBodyRes->empty()) ? *preparedBodyRes : segBody;
                        appendRichTextElemsFromMsgBody(richText, finalSegBody);
                        previewText += summarizeRawMsgBodyPreview(finalSegBody);
                    }
                } else if (seg.type == "json" || seg.type == "xml") {
                    const auto segBody = buildSingleNonMediaMsgBody(seg);
                    if (extractEmbeddedMultiForwardFromMsgBody(segBody).has_value()) {
                        const auto preparedBodyRes = co_await prepareRawMsgBodyForMultiForward(
                                peer, senderUid, segBody, rng, descendantItems, currentDepth);
                        const auto& finalSegBody =
                                (preparedBodyRes && !preparedBodyRes->empty()) ? *preparedBodyRes : segBody;
                        appendRichTextElemsFromMsgBody(richText, finalSegBody);
                        previewText += summarizeRawMsgBodyPreview(finalSegBody);
                    } else {
                        appendNonMediaElem(richText, seg);
                        previewText += "[" + seg.type + "]";
                    }
                } else {
                    appendNonMediaElem(richText, seg);
                    if (seg.type == "text") {
                        previewText += seg.text.value_or("");
                    } else if (seg.type == "atAll") {
                        previewText += "@全体成员";
                    } else if (seg.type == "at") {
                        auto atDisp = seg.name.value_or(std::to_string(seg.uin.value_or(0)));
                        if (!atDisp.starts_with('@')) {
                            atDisp = "@" + atDisp;
                        }
                        previewText += atDisp;
                    } else if (seg.type == "face") {
                        previewText += seg.name.value_or("[表情]");
                    } else if (seg.type == "marketFace") {
                        previewText += seg.summary.value_or("[商城表情]");
                    } else {
                        previewText += "[" + seg.type + "]";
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
        const auto compressed = gzipCompress(longMsgPayload.bytes());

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
        const auto clientInfoBytes = encodeLongMsgClientInfo(kIsWindows);

        ProtoWriter ssoReq;
        ssoReq.writeMessage(2, sendInfo);
        ssoReq.writeBytes(15, clientInfoBytes);

        const auto count = nodes.size();
        auto       rsp   = co_await sendRawSso(
                "trpc.group.long_msg_interface.MsgService.SsoSendLongMsg", std::move(ssoReq).finish(), 180000u);
        if (!rsp) {
            co_return unexpected(rsp.error());
        }
        std::string resId;
        if (const auto sendRsp = ProtoReader::findBytes(*rsp, 2)) {
            resId = ProtoReader::findString(*sendRsp, 3).value_or("");
        }
        if (resId.empty()) {
            co_return unexpected(makeError(
                    ErrorCategory::System, CommonErrorCode::OperationFailed, "SsoSendLongMsg returned empty resid"));
        }

        nlohmann::json newsArr = nlohmann::json::array();
        for (const auto& line: previewLines) {
            newsArr.push_back(nlohmann::json{{"text", line}});
        }

        const auto     uniseq = !itemFileName.empty()
                                        ? itemFileName
                                        : std::to_string(1000000000000000000ULL + (rng() % 8000000000000000000ULL));
        const auto     defaultSource = isGroup ? "群聊的聊天记录" : "聊天记录";
        nlohmann::json ark{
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

auto uploadAndBuildMultiForwardArk(const Nt::Peer&              peer,
                                   std::vector<Nt::ForwardNode> nodes,
                                   std::string                  prompt,
                                   std::string                  summary,
                                   std::string                  source) -> Async::Future<MultiForwardArkResult> {
    auto res = co_await uploadMultiForwardArkInternal(
            peer, std::move(nodes), std::move(prompt), std::move(summary), std::move(source), {});
    if (!res) {
        co_return unexpected(res.error());
    }
    co_return MultiForwardArkResult{
            .resId   = std::move(res->resId),
            .arkJson = std::move(res->arkJson),
    };
}

auto fetchMultiForwardByResId(std::string resId) -> Async::Future<std::vector<Nt::MessageRecord>> {
    if (resId.empty()) {
        co_return unexpected(makeError(ErrorCategory::General, CommonErrorCode::InvalidArgument, "resId is empty"));
    }
    const auto transmitRes = co_await fetchRawLongMsgTransmit(Nt::Peer{}, {}, resId, 30000u);
    if (!transmitRes) {
        co_return unexpected(transmitRes.error());
    }
    if (!*transmitRes || (*transmitRes)->empty()) {
        co_return unexpected(
                makeError(ErrorCategory::System, CommonErrorCode::ParseFailed, "SsoRecvLongMsg empty payload"));
    }

    std::vector<Nt::MessageRecord> out;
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
            Nt::MessageRecord rec{};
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
                if (const auto rt = ProtoReader::findBytes(*body, 1)) {
                    for (const auto el: ProtoReader::findAllBytes(*rt, 2)) {
                        if (const auto txt = ProtoReader::findBytes(el, 1)) {
                            const auto s = ProtoReader::findString(*txt, 1).value_or("");
                            rec.segments.push_back(Nt::toSegment(Nt::TextSeg{.text = s}));
                            rec.rawText += s;
                        } else if (const auto face = ProtoReader::findBytes(el, 2)) {
                            const auto fid = static_cast<std::int32_t>(ProtoReader::findVarint(*face, 1).value_or(0));
                            rec.segments.push_back(Nt::toSegment(Nt::FaceSeg{.id = fid}));
                            rec.rawText += std::format("[表情:{}]", fid);
                        } else if (const auto cf = ProtoReader::findBytes(el, 8)) {
                            const auto fname = ProtoReader::findString(*cf, 2).value_or("");
                            const auto md5B  = ProtoReader::findBytes(*cf, 13);
                            const auto md5S  = md5B ? bytesToHex(*md5B) : std::string{};
                            auto       url   = ProtoReader::findString(*cf, 16).value_or("");
                            if (!url.empty() && url.starts_with('/')) {
                                url = "https://gchat.qpic.cn" + url;
                            }
                            rec.segments.push_back(Nt::toSegment(Nt::ImageSeg{
                                    .file   = !fname.empty() ? fname : md5S,
                                    .url    = std::move(url),
                                    .md5    = md5S,
                                    .width  = static_cast<std::int32_t>(ProtoReader::findVarint(*cf, 22).value_or(0)),
                                    .height = static_cast<std::int32_t>(ProtoReader::findVarint(*cf, 23).value_or(0)),
                                    .size   = static_cast<std::int64_t>(ProtoReader::findVarint(*cf, 25).value_or(0)),
                            }));
                            rec.rawText += "[图片]";
                        } else if (const auto noi = ProtoReader::findBytes(el, 4)) {
                            const auto fname = ProtoReader::findString(*noi, 1).value_or("");
                            const auto md5B  = ProtoReader::findBytes(*noi, 7);
                            const auto md5S  = md5B ? bytesToHex(*md5B) : std::string{};
                            auto       url   = ProtoReader::findString(*noi, 10).value_or("");
                            if (!url.empty() && url.starts_with('/')) {
                                url = "https://c2cpicdw.qpic.cn" + url;
                            }
                            rec.segments.push_back(Nt::toSegment(Nt::ImageSeg{
                                    .file   = !fname.empty() ? fname : md5S,
                                    .url    = std::move(url),
                                    .md5    = md5S,
                                    .width  = static_cast<std::int32_t>(ProtoReader::findVarint(*noi, 9).value_or(0)),
                                    .height = static_cast<std::int32_t>(ProtoReader::findVarint(*noi, 8).value_or(0)),
                                    .size   = static_cast<std::int64_t>(ProtoReader::findVarint(*noi, 2).value_or(0)),
                            }));
                            rec.rawText += "[图片]";
                        } else if (const auto la = ProtoReader::findBytes(el, 51)) {
                            if (const auto rawLa = ProtoReader::findBytes(*la, 1); rawLa && rawLa->size() > 1) {
                                std::string jsonStr;
                                if ((*rawLa)[0] == 0x01) {
                                    if (auto uz = zlibDecompress(rawLa->subspan(1))) {
                                        jsonStr.assign(reinterpret_cast<const char*>(uz->data()), uz->size());
                                    }
                                } else {
                                    jsonStr.assign(reinterpret_cast<const char*>(rawLa->data() + 1), rawLa->size() - 1);
                                }
                                const auto j = nlohmann::json::parse(jsonStr, nullptr, false);
                                if (j.is_object() && j.value("app", "") == "com.tencent.multimsg" &&
                                    j.contains("meta") && j["meta"].contains("detail")) {
                                    Nt::MessageSegment fwd;
                                    fwd.type = "forward";
                                    fwd.id   = j["meta"]["detail"].value("resid", "");
                                    fwd.text = j.value("prompt", "[聊天记录]");
                                    rec.segments.push_back(std::move(fwd));
                                    rec.rawText += "[合并转发]";
                                } else {
                                    rec.segments.push_back(Nt::toSegment(Nt::JsonSeg{.data = std::move(jsonStr)}));
                                    rec.rawText += "[卡片消息]";
                                }
                            }
                        } else if (const auto ce = ProtoReader::findBytes(el, 53)) {
                            const auto svc = ProtoReader::findVarint(*ce, 1).value_or(0);
                            if (svc == 45) {
                                if (const auto md = ProtoReader::findBytes(*ce, 2)) {
                                    const auto c = ProtoReader::findString(*md, 1).value_or("");
                                    rec.segments.push_back(Nt::toSegment(Nt::MarkdownSeg{.content = c}));
                                    rec.rawText += c;
                                }
                            }
                        }
                    }
                    rec.vasInfo = extractMessageVasInfoFromMsgBody(*body);
                }
            }
            out.push_back(std::move(rec));
        }
        break;
    }
    co_return out;
}

} // namespace CloverNT::Core::NtEngine::PacketFallback
