#pragma once

#include <CloverNT/API/Events/EventBus.hpp>
#include <CloverNT/API/Events/NtEvents.hpp>
#include <CloverNT/API/Future.hpp>
#include <CloverNT/API/Nt/Types.hpp>
#include <CloverNT/Core/Platform/V8NodeHeaders.hpp>

#include <cstdint>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

namespace CloverNT::Core::NtEngine {

struct NtEventRouterAccess {
    template <CloverNT::Event::Detail::IsEventTopic Topic>
    static auto publish(const Topic::Payload& payload) -> Expected<bool> {
        return CloverNT::Event::EventBus::emit<Topic>(payload, CloverNT::Event::KernelPublishToken{});
    }

    template <CloverNT::Event::Detail::IsEventTopic Topic>
    static auto publishMutable(Topic::Payload& payload) -> Expected<bool> {
        return CloverNT::Event::EventBus::emit<Topic>(payload, CloverNT::Event::KernelPublishToken{});
    }
};

struct UploadedRichMediaResult {
    std::int32_t              errCode{};
    std::string               errMsg;
    std::string               fileId;
    std::string               filePath;
    std::int64_t              totalSize{};
    std::vector<std::uint8_t> clientMsg;
};

[[nodiscard]] auto parseGroupObject(v8::Isolate* isolate, v8::Local<v8::Context> ctx, v8::Local<v8::Object> obj)
        -> Nt::GroupInfo;
[[nodiscard]] auto parseGroupBulletinFeed(v8::Isolate* isolate, v8::Local<v8::Context> ctx, v8::Local<v8::Object> f)
        -> Nt::GroupAnnouncementInfo;

class NtEventRouter {
public:
    static auto instance() noexcept -> NtEventRouter&;

    void attachToSession(v8::Isolate* isolate, v8::Local<v8::Context> ctx, v8::Local<v8::Object> sessionObj);
    void reset() noexcept;

    [[nodiscard]] auto awaitGroupFileList(v8::Isolate*           isolate,
                                          v8::Local<v8::Context> ctx,
                                          std::int32_t           reqId,
                                          std::uint32_t timeoutMs = 8000) -> Async::Future<Nt::GroupFileListResult>;

    [[nodiscard]] auto awaitGroupAnnouncements(v8::Isolate*           isolate,
                                               v8::Local<v8::Context> ctx,
                                               std::int64_t           groupId,
                                               std::uint32_t          timeoutMs = 8000)
            -> Async::Future<std::vector<Nt::GroupAnnouncementInfo>>;

    [[nodiscard]] auto awaitRichMediaDownload(v8::Isolate*           isolate,
                                              v8::Local<v8::Context> ctx,
                                              std::string            msgId,
                                              std::string            elementId,
                                              std::uint32_t          timeoutMs = 15000) -> Async::Future<std::string>;

    [[nodiscard]] auto awaitRichMediaUpload(v8::Isolate*           isolate,
                                            v8::Local<v8::Context> ctx,
                                            std::string            transferKey,
                                            std::uint32_t timeoutMs = 30000) -> Async::Future<UploadedRichMediaResult>;

    [[nodiscard]] auto awaitEmojiDownload(v8::Isolate*           isolate,
                                          v8::Local<v8::Context> ctx,
                                          std::string            emojiKey,
                                          std::uint32_t          timeoutMs = 15000) -> Async::Future<std::string>;

    [[nodiscard]] auto awaitPttTextTranslation(v8::Isolate*           isolate,
                                               v8::Local<v8::Context> ctx,
                                               std::string            msgId,
                                               std::uint32_t          timeoutMs = 15000) -> Async::Future<std::string>;

    [[nodiscard]] auto awaitQrCode(v8::Isolate* isolate, v8::Local<v8::Context> ctx, std::uint32_t timeoutMs = 10000)
            -> Async::Future<Nt::QrCodeInfo>;

    void fulfillGroupFileUpdate(std::int32_t reqId, Nt::GroupFileListResult partial, bool isEnd);
    void fulfillGroupAnnouncements(std::int64_t groupId, std::vector<Nt::GroupAnnouncementInfo> list);
    void fulfillRichMediaDownload(std::string_view msgId, std::string_view elementId, std::string filePath);
    void fulfillRichMediaUpload(std::span<const std::string> keys, const UploadedRichMediaResult& result);
    void fulfillEmojiDownload(std::string_view emojiKey, std::string filePath);
    void fulfillPttTextTranslation(std::string_view msgId, std::string text);
    void fulfillQrCode(const Nt::QrCodeInfo& info);

private:
    NtEventRouter() = default;

    struct GroupFileWaiter {
        Async::Promise<Nt::GroupFileListResult> promise;
        Nt::GroupFileListResult                 accumulated;
    };

    mutable std::mutex                                mWaitMutex;
    std::unordered_map<std::int32_t, GroupFileWaiter> mGroupFileWaiters;
    std::unordered_map<std::int64_t, std::vector<Async::Promise<std::vector<Nt::GroupAnnouncementInfo>>>>
                                                                                          mBulletinWaiters;
    std::unordered_map<std::string, std::vector<Async::Promise<std::string>>>             mDownloadWaiters;
    std::unordered_map<std::string, std::vector<Async::Promise<UploadedRichMediaResult>>> mUploadWaiters;
    std::unordered_map<std::string, std::vector<Async::Promise<std::string>>>             mEmojiWaiters;
    std::unordered_map<std::string, std::vector<Async::Promise<std::string>>>             mPttWaiters;
    std::vector<Async::Promise<Nt::QrCodeInfo>>                                           mQrWaiters;
    bool                                                                                  mAttached{false};
};

} // namespace CloverNT::Core::NtEngine
