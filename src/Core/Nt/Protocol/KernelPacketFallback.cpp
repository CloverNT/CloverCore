#include <CloverNT/API/HostEnv.hpp>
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
#include <chrono>
#include <filesystem>
#include <format>
#include <random>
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
            const auto [durationSeconds, width, height] = inspectVideoFile(resolved->localPath);
            meta.width                                  = width;
            meta.height                                 = height;
            meta.duration                               = durationSeconds;
        } else if (defaultExt == "silk") {
            const auto aud = inspectAudioFile(resolved->localPath);
            meta.duration  = aud.durationSeconds;
        }

        const auto        transferId = nextTransferId();
        const std::string localPath  = resolved->localPath.string();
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
                    auto uploadDoneFut =
                            NtEventRouter::instance().awaitRichMediaUpload(iso, ctx, std::to_string(transferId), 30000);

                    const auto req = v8::Object::New(iso);
                    setProp(ctx, req, "transferId", v8::Integer::NewFromUnsigned(iso, transferId));
                    setPropInt(ctx, req, "bizType", bizType);
                    setPropStr(ctx, req, "filePath", localPath);
                    setPropStr(ctx, req, "peerUid", peerUid);
                    setPropBool(ctx, req, "useNTV2", true);
                    v8::Local<v8::Value> args[1] = {req};
                    auto                 callRes = callMethod(ctx, rmSvc, "uploadRMFileWithoutMsg", args);
                    if (!callRes) {
                        p.reject(callRes.error());
                        return;
                    }
                    attachV8PromiseContinuation(
                            iso,
                            ctx,
                            *callRes,
                            [iso, p, uploadDoneFut = std::move(uploadDoneFut)](const v8::Local<v8::Context> c,
                                                                               v8::Local<v8::Value>         v) mutable {
                                if (auto ok = checkNtCallResult(iso, c, v, "uploadRMFileWithoutMsg"); !ok) {
                                    p.reject(ok.error());
                                    return;
                                }
                                p.resolve(std::move(uploadDoneFut));
                            },
                            [p](const std::string& err) mutable {
                                p.reject(makeError(ErrorCategory::General, CommonErrorCode::OperationFailed, err));
                            });
                });
        if (!waitFut) {
            co_return std::move(meta);
        }
        if (auto uploaded = co_await std::move(*waitFut); uploaded && uploaded->errCode == 0) {
            meta.fileId    = uploaded->fileId;
            meta.clientMsg = std::move(uploaded->clientMsg);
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
        auto fetched = co_await callKernel<std::map<std::string, std::string>>(
                "UixConvertService",
                "getUid",
                [missing](v8::Isolate* iso, v8::Local<v8::Context> ctx, std::vector<v8::Local<v8::Value>>& args) {
                    args.emplace_back(makeV8StringArray(iso, ctx, missing));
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
        const bool isGroup = (peer.chatType == static_cast<std::int32_t>(Nt::ChatType::Group));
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
        const auto width  = uploaded && uploaded->width > 0 ? uploaded->width : seg.width.value_or(100);
        const auto height = uploaded && uploaded->height > 0 ? uploaded->height : seg.height.value_or(100);
        const auto size   = uploaded && uploaded->fileSize > 0 ? uploaded->fileSize : seg.size.value_or(0);
        const auto uuid   = uploaded && !uploaded->fileId.empty() ? uploaded->fileId : seg.id.value_or("");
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
            customFace.writeVarint(20, 1000u);
            customFace.writeVarint(22, static_cast<std::uint32_t>(width));
            customFace.writeVarint(23, static_cast<std::uint32_t>(height));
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
            if (!md5Raw.empty()) {
                notOnlineImg.writeBytes(7, md5Raw);
            }
            notOnlineImg.writeVarint(8, static_cast<std::uint32_t>(height));
            notOnlineImg.writeVarint(9, static_cast<std::uint32_t>(width));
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
            ProtoWriter       textMsg;
            const std::string display =
                    seg.type == "atAll" ? "@全体成员" : "@" + seg.name.value_or(std::to_string(seg.uin.value_or(0)));
            textMsg.writeString(1, display);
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
            if (seq > 0) {
                srcMsg.writeVarint(1, static_cast<std::uint64_t>(seq));
            }
            if (seg.uin && *seg.uin > 0) {
                srcMsg.writeVarint(2, static_cast<std::uint64_t>(*seg.uin));
            }
            srcMsg.writeVarint(3, static_cast<std::uint64_t>(nowUnixSeconds()));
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
    if (NtSessionBridge::instance().isSessionReady()) {
        return NtSessionBridge::instance().runAsync<std::vector<std::uint8_t>>(
                [command = std::move(command),
                 body    = std::move(body)](v8::Isolate*                                     iso,
                                         const v8::Local<v8::Context>                     ctx,
                                         const Async::Promise<std::vector<std::uint8_t>>& p) {
                    const auto msgSvc = NtSessionBridge::instance().getService(iso, ctx, "getMsgService");
                    if (msgSvc.IsEmpty()) {
                        p.reject(makeError(ErrorCategory::System,
                                           CommonErrorCode::InvalidState,
                                           "MsgService unavailable for SSO"));
                        return;
                    }
                    v8::Local<v8::Value> args[2] = {
                            v8Str(iso, command),
                            v8Str(iso, bytesToHex(body)),
                    };
                    auto callRes = callMethod(ctx, msgSvc, "sendSsoCmdReqByContend", args);
                    if (!callRes) {
                        p.reject(callRes.error());
                        return;
                    }
                    attachV8PromiseContinuation(
                            iso,
                            ctx,
                            *callRes,
                            [iso, command, p](v8::Local<v8::Context> c, const v8::Local<v8::Value> val) mutable {
                                if (auto ok = checkNtCallResult(iso, c, val, command); !ok) {
                                    p.reject(ok.error());
                                    return;
                                }
                                if (val->IsArrayBufferView()) {
                                    p.resolve(extractV8Bytes(val));
                                    return;
                                }
                                if (val->IsObject()) {
                                    const auto rspHex = toUtf8(iso, getProp(c, val.As<v8::Object>(), "rsp"));
                                    p.resolve(hexToBytes(rspHex));
                                    return;
                                }
                                p.resolve(hexToBytes(toUtf8(iso, val)));
                            },
                            [p](const std::string& err) mutable {
                                p.reject(makeError(ErrorCategory::System, CommonErrorCode::OperationFailed, err));
                            });
                });
    }

    if (Nt::ready()) {
        auto resp = Nt::call(command, body, std::chrono::milliseconds{timeoutMs});
        if (!resp) {
            return Async::Future<std::vector<std::uint8_t>>::rejected(makeError(
                    ErrorCategory::System, CommonErrorCode::OperationFailed, "SSO call timed out: " + command));
        }
        return Async::Future<std::vector<std::uint8_t>>::resolved(resp->body);
    }

    return Async::Future<std::vector<std::uint8_t>>::rejected(
            makeError(ErrorCategory::System, CommonErrorCode::InvalidState, "QQNT SSO transport is not ready"));
}

auto callOidb(const std::uint32_t       cmd,
              const std::uint32_t       serviceType,
              std::vector<std::uint8_t> body,
              const std::uint32_t       timeoutMs) -> Async::Future<std::vector<std::uint8_t>> {
    if (NtSessionBridge::instance().isSessionReady()) {
        co_return co_await NtSessionBridge::instance().runAsync<std::vector<std::uint8_t>>(
                [cmd, serviceType, body = std::move(body)](v8::Isolate*                                     iso,
                                                           v8::Local<v8::Context>                           ctx,
                                                           const Async::Promise<std::vector<std::uint8_t>>& p) {
                    const auto util   = NtSessionBridge::instance().wrapperUtil(iso, ctx);
                    const auto msgSvc = NtSessionBridge::instance().getService(iso, ctx, "getMsgService");
                    if (msgSvc.IsEmpty()) {
                        p.reject(makeError(ErrorCategory::System,
                                           CommonErrorCode::InvalidState,
                                           "MsgService unavailable for OIDB"));
                        return;
                    }

                    std::string               ssoCmd = oidbCommandName(cmd, serviceType);
                    std::vector<std::uint8_t> ssoBuf;
                    bool                      usedNativeUtil = false;

                    if (!util.IsEmpty()) {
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
                            ssoBuf         = extractV8Bytes(*bufVal);
                            usedNativeUtil = !ssoBuf.empty();
                        }
                    }
                    if (!usedNativeUtil) {
                        ssoBuf = encodeOidbPacket(cmd, serviceType, body, ntClientVersionTag());
                    }

                    v8::Local<v8::Value> sendArgs[2] = {
                            v8Str(iso, ssoCmd),
                            v8Str(iso, bytesToHex(ssoBuf)),
                    };
                    auto callRes = callMethod(ctx, msgSvc, "sendSsoCmdReqByContend", sendArgs);
                    if (!callRes) {
                        p.reject(callRes.error());
                        return;
                    }
                    attachV8PromiseContinuation(
                            iso,
                            ctx,
                            *callRes,
                            [iso, cmd, serviceType, p](v8::Local<v8::Context> c, v8::Local<v8::Value> val) mutable {
                                if (auto ok = checkNtCallResult(iso, c, val, "sendSsoCmdReqByContend"); !ok) {
                                    p.reject(ok.error());
                                    return;
                                }
                                std::vector<std::uint8_t> rawRsp;
                                if (val->IsArrayBufferView()) {
                                    rawRsp = extractV8Bytes(val);
                                } else if (val->IsObject()) {
                                    rawRsp = hexToBytes(toUtf8(iso, getProp(c, val.As<v8::Object>(), "rsp")));
                                } else {
                                    rawRsp = hexToBytes(toUtf8(iso, val));
                                }

                                if (const auto u = NtSessionBridge::instance().wrapperUtil(iso, c); !u.IsEmpty()) {
                                    v8::Local<v8::Value> rspArgs[1] = {makeV8Uint8Array(iso, rawRsp)};
                                    if (auto infoVal = callMethod(c, u, "getOidbRspInfo", rspArgs);
                                        infoVal && (*infoVal)->IsObject()) {
                                        const auto infoObj = infoVal->As<v8::Object>();
                                        if (const auto result = toInt32(c, getProp(c, infoObj, "result"), 0);
                                            result != 0) {
                                            auto errMsg = toUtf8(iso, getProp(c, infoObj, "errMsg"));
                                            if (errMsg.empty()) {
                                                errMsg = toUtf8(iso, getProp(c, infoObj, "tips"));
                                            }
                                            p.reject(makeError(ErrorCategory::System,
                                                               CommonErrorCode::OperationFailed,
                                                               std::format("OIDB 0x{:x}_{} failed (result={}): {}",
                                                                           cmd,
                                                                           serviceType,
                                                                           result,
                                                                           errMsg)));
                                            return;
                                        }
                                        p.resolve(extractV8Bytes(getProp(c, infoObj, "respData")));
                                        return;
                                    }
                                }

                                auto env = decodeOidbPacket(rawRsp);
                                if (!env) {
                                    p.reject(env.error());
                                    return;
                                }
                                if (env->result != 0) {
                                    p.reject(makeError(ErrorCategory::System,
                                                       CommonErrorCode::OperationFailed,
                                                       std::format("OIDB 0x{:x}_{} failed (result={}): {}",
                                                                   cmd,
                                                                   serviceType,
                                                                   env->result,
                                                                   env->errorMsg)));
                                    return;
                                }
                                p.resolve(std::move(env->body));
                            },
                            [p](const std::string& err) mutable {
                                p.reject(makeError(ErrorCategory::System, CommonErrorCode::OperationFailed, err));
                            });
                });
    }

    auto encoded = encodeOidbPacket(cmd, serviceType, body, ntClientVersionTag());
    auto raw     = co_await sendRawSso(oidbCommandName(cmd, serviceType), std::move(encoded), timeoutMs);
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

auto uploadAndBuildMultiForwardArk(const Nt::Peer&              peer,
                                   std::vector<Nt::ForwardNode> nodes,
                                   std::string                  prompt,
                                   std::string                  summary,
                                   std::string                  source) -> Async::Future<MultiForwardArkResult> {
    const auto selfInfo = NtStore::instance().getSelfAccount();
    const auto now      = nowUnixSeconds();
    const bool isGroup  = (peer.chatType == static_cast<std::int32_t>(Nt::ChatType::Group));

    std::vector<std::int64_t> uinsToResolve;
    uinsToResolve.reserve(nodes.size());
    for (const auto& node: nodes) {
        if (node.senderUid.empty() && node.senderUin > 0) {
            uinsToResolve.push_back(node.senderUin);
        }
    }
    auto       resolvedUidMapRes = co_await resolveUidsBatch(uinsToResolve);
    const auto resolvedUids = resolvedUidMapRes ? std::move(*resolvedUidMapRes) : std::map<std::string, std::string>{};

    ProtoWriter longMsgItem;
    longMsgItem.writeString(1, "MultiMsg");
    ProtoWriter              msgList;
    std::vector<std::string> previewLines;
    std::uint64_t            seq = static_cast<std::uint64_t>(now % 100000) + 1000u;
    std::mt19937_64          rng{std::random_device{}()};

    for (const auto& node: nodes) {
        const auto  senderUin  = node.senderUin > 0 ? node.senderUin : selfInfo.uin;
        const auto  senderName = !node.senderName.empty()
                                         ? node.senderName
                                         : (selfInfo.nickname.empty() ? std::to_string(senderUin) : selfInfo.nickname);
        std::string senderUid  = node.senderUid;
        if (senderUid.empty()) {
            const auto uinKey = std::to_string(senderUin);
            if (const auto it = resolvedUids.find(uinKey); it != resolvedUids.end()) {
                senderUid = it->second;
            } else {
                senderUid = NtStore::instance().getUid(senderUin);
            }
        }
        const auto ts = node.timestamp > 0 ? node.timestamp : now;

        ProtoWriter routingHead;
        routingHead.writeVarint(1, static_cast<std::uint64_t>(senderUin));
        if (!senderUid.empty()) {
            routingHead.writeString(2, senderUid);
        }
        routingHead.writeVarint(5, ++seq);
        routingHead.writeVarint(6, static_cast<std::uint64_t>(ts));
        routingHead.writeVarint(7, rng() & 0xFFFFFFFFULL);
        if (isGroup) {
            ProtoWriter grpInfo;
            try {
                grpInfo.writeVarint(1, std::stoull(peer.peerUid));
            } catch (...) {}
            grpInfo.writeString(4, senderName);
            routingHead.writeMessage(8, grpInfo);
        } else {
            ProtoWriter c2cExt;
            c2cExt.writeString(6, senderName);
            routingHead.writeMessage(14, c2cExt);
        }

        ProtoWriter contentHead;
        contentHead.writeVarint(1, isGroup ? 82u : 9u);
        contentHead.writeVarint(2, isGroup ? 0u : 4u);
        contentHead.writeVarint(5, seq);
        contentHead.writeVarint(6, static_cast<std::uint64_t>(ts));
        contentHead.writeVarint(7, 1u);

        ProtoWriter richText;
        std::string previewText;
        for (const auto& seg: node.segments) {
            if (seg.type == "image") {
                const auto mediaSrc = seg.file.value_or(seg.url.value_or(""));
                // RMBizType: 4 = kCmdTypeGroupImage, 1 = kCmdTypeC2CImage
                auto upRes = co_await uploadNodeMediaWithoutMsg(peer, mediaSrc, isGroup ? 4 : 1, "jpg");
                const UploadedNodeMedia* upPtr = (upRes && *upRes) ? &(**upRes) : nullptr;
                appendImageProtoElems(richText, peer, seg, upPtr);
                previewText += seg.summary.value_or("[图片]");
            } else if (seg.type == "video") {
                const auto mediaSrc = seg.file.value_or(seg.url.value_or(""));
                // RMBizType: 6 = kCmdTypeGroupVideo, 3 = kCmdTypeC2CVideo
                auto upRes = co_await uploadNodeMediaWithoutMsg(peer, mediaSrc, isGroup ? 6 : 3, "mp4");
                const UploadedNodeMedia* upPtr = (upRes && *upRes) ? &(**upRes) : nullptr;
                appendVideoProtoElem(richText, peer, seg, upPtr);
                previewText += "[视频]";
            } else if (seg.type == "record") {
                const auto mediaSrc = seg.file.value_or(seg.url.value_or(""));
                if (auto upRes = co_await uploadNodeMediaWithoutMsg(peer, mediaSrc, isGroup ? 5 : 2, "silk");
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
            } else if (seg.type == "forward" && seg.extra) {
                if (const auto nIt = seg.extra->find("nodesJson"); nIt != seg.extra->end() && !nIt->second.empty()) {
                    auto        childNodes = Nt::decodeForwardNodesJson(nIt->second);
                    std::string childSource;
                    if (const auto sIt = seg.extra->find("source"); sIt != seg.extra->end()) {
                        childSource = sIt->second;
                    }
                    Nt::MessageSegment nestedSeg = seg;
                    if (!childNodes.empty()) {
                        if (auto childArk = co_await uploadAndBuildMultiForwardArk(peer,
                                                                                   std::move(childNodes),
                                                                                   seg.text.value_or(""),
                                                                                   seg.summary.value_or(""),
                                                                                   std::move(childSource))) {
                            nestedSeg.text = std::move(childArk->arkJson);
                        }
                    }
                    appendNonMediaElem(richText, nestedSeg);
                } else {
                    appendNonMediaElem(richText, seg);
                }
                previewText += "[聊天记录]";
            } else {
                appendNonMediaElem(richText, seg);
                if (seg.type == "text") {
                    previewText += seg.text.value_or("");
                } else if (seg.type == "atAll") {
                    previewText += "@全体成员";
                } else if (seg.type == "at") {
                    previewText += "@" + seg.name.value_or(std::to_string(seg.uin.value_or(0)));
                } else if (seg.type == "forward") {
                    previewText += "[聊天记录]";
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
            previewLines.push_back(std::format("{}: {}", senderName, previewText));
        }

        ProtoWriter msgBody;
        msgBody.writeMessage(1, richText);

        ProtoWriter singleMsg;
        singleMsg.writeMessage(1, routingHead);
        singleMsg.writeMessage(2, contentHead);
        singleMsg.writeMessage(3, msgBody);
        msgList.writeMessage(1, singleMsg);
    }

    longMsgItem.writeMessage(2, msgList);

    ProtoWriter longMsgPayload;
    longMsgPayload.writeMessage(2, longMsgItem);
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

    const auto     uniseq        = std::to_string(rng() & 0x7FFFFFFFFFFFFFFFULL);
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
    co_return MultiForwardArkResult{.resId = std::move(resId), .arkJson = ark.dump()};
}

} // namespace CloverNT::Core::NtEngine::PacketFallback
