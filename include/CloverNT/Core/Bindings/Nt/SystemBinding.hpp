#pragma once

#include <CloverNT/Core/Bindings/Nt/AuthBinding.hpp>
#include <CloverNT/Core/Bindings/Nt/CommonBinding.hpp>
#include <CloverNT/Core/Bindings/Nt/ContentBinding.hpp>
#include <CloverNT/Core/Bindings/Nt/EmojiBinding.hpp>
#include <CloverNT/Core/Bindings/Nt/FileBinding.hpp>
#include <CloverNT/Core/Bindings/Nt/FriendBinding.hpp>
#include <CloverNT/Core/Bindings/Nt/GroupBinding.hpp>
#include <CloverNT/Core/Bindings/Nt/MessageBinding.hpp>
#include <CloverNT/Core/Bindings/Nt/OcrBinding.hpp>
#include <CloverNT/Core/Bindings/Nt/RecentBinding.hpp>
#include <CloverNT/Core/Bindings/Nt/RobotGuildBinding.hpp>
#include <CloverNT/Core/Bindings/Nt/SearchBinding.hpp>
#include <CloverNT/Core/Bindings/Nt/SettingBinding.hpp>
#include <CloverNT/Core/Bindings/Nt/TransferBinding.hpp>
#include <CloverNT/Core/Bindings/Nt/UserBinding.hpp>
#include <CloverNT/Core/Bindings/Nt/VasBinding.hpp>

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace CloverNT::Core::Bindings {

class NtSystemApi : public Alka::Trackable {
public:
    NtSystemApi() = default;

    [[nodiscard]] auto getVersionInfo() const -> Nt::VersionInfo;
    [[nodiscard]] auto getStatus() const -> Nt::RuntimeStatusInfo;
    [[nodiscard]] auto getDeviceInfo() const -> Nt::DeviceInfo;

    [[nodiscard]] bool canSendImage() const;
    [[nodiscard]] bool canSendRecord() const;

    [[nodiscard]] auto getServerTimeMs() const -> Alka::Promise<std::int64_t>;
    [[nodiscard]] auto getMsfStatus() const -> Alka::Promise<std::int32_t>;
    [[nodiscard]] auto computeFileMd5(std::string filePath) const -> Alka::Promise<std::string>;
    [[nodiscard]] auto computeFileSha1(std::string filePath) const -> Alka::Promise<std::string>;
    [[nodiscard]] auto trimWorkingSet() const -> Alka::Promise<>;

    [[nodiscard]] auto callOidb(std::uint32_t                cmd,
                                std::uint32_t                serviceType,
                                std::vector<std::uint8_t>    body,
                                std::optional<std::uint32_t> timeoutMs) const
            -> Alka::Promise<std::vector<std::uint8_t>>;
    [[nodiscard]] auto
    sendMsfRequest(std::string command, std::vector<std::uint8_t> body, std::optional<std::uint32_t> timeoutMs) const
            -> Alka::Promise<std::vector<std::uint8_t>>;
};

class NtClientApi : public Alka::Trackable {
public:
    NtClientApi() = default;

    [[nodiscard]] bool isReady() const;

    [[nodiscard]] auto auth() noexcept -> NtAuthApi& {
        return mAuth;
    }
    [[nodiscard]] auto ticket() noexcept -> NtTicketApi& {
        return mTicket;
    }
    [[nodiscard]] auto message() noexcept -> NtMessageApi& {
        return mMessage;
    }
    [[nodiscard]] auto richMedia() noexcept -> NtRichMediaApi& {
        return mRichMedia;
    }
    [[nodiscard]] auto group() noexcept -> NtGroupApi& {
        return mGroup;
    }
    [[nodiscard]] auto friendApi() noexcept -> NtFriendApi& {
        return mFriend;
    }
    [[nodiscard]] auto file() noexcept -> NtFileApi& {
        return mFile;
    }
    [[nodiscard]] auto user() noexcept -> NtUserApi& {
        return mUser;
    }
    [[nodiscard]] auto onlineStatus() noexcept -> NtOnlineStatusApi& {
        return mOnlineStatus;
    }
    [[nodiscard]] auto recent() noexcept -> NtRecentApi& {
        return mRecent;
    }
    [[nodiscard]] auto avatar() noexcept -> NtAvatarApi& {
        return mAvatar;
    }
    [[nodiscard]] auto emoji() noexcept -> NtEmojiApi& {
        return mEmoji;
    }
    [[nodiscard]] auto ocr() noexcept -> NtOcrApi& {
        return mOcr;
    }
    [[nodiscard]] auto search() noexcept -> NtSearchApi& {
        return mSearch;
    }
    [[nodiscard]] auto collection() noexcept -> NtCollectionApi& {
        return mCollection;
    }
    [[nodiscard]] auto album() noexcept -> NtAlbumApi& {
        return mAlbum;
    }
    [[nodiscard]] auto fileAssistant() noexcept -> NtFileAssistantApi& {
        return mFileAssistant;
    }
    [[nodiscard]] auto flashTransfer() noexcept -> NtFlashTransferApi& {
        return mFlashTransfer;
    }
    [[nodiscard]] auto setting() noexcept -> NtSettingApi& {
        return mSetting;
    }
    [[nodiscard]] auto cache() noexcept -> NtCacheCleanApi& {
        return mCache;
    }
    [[nodiscard]] auto robot() noexcept -> NtRobotApi& {
        return mRobot;
    }
    [[nodiscard]] auto guild() noexcept -> NtGuildApi& {
        return mGuild;
    }
    [[nodiscard]] auto vas() noexcept -> NtVasApi& {
        return mVas;
    }
    [[nodiscard]] auto system() noexcept -> NtSystemApi& {
        return mSystem;
    }

    [[nodiscard]] auto invokeKernel(std::string                serviceName,
                                    std::string                methodName,
                                    std::optional<std::string> argsJson) const -> Alka::Promise<std::string>;

    [[nodiscard]] auto callWrapperService(std::string                serviceGetter,
                                          std::string                methodName,
                                          std::optional<Alka::Value> args) const -> Alka::Value;

private:
    NtAuthApi          mAuth{};
    NtTicketApi        mTicket{};
    NtMessageApi       mMessage{};
    NtRichMediaApi     mRichMedia{};
    NtGroupApi         mGroup{};
    NtFriendApi        mFriend{};
    NtFileApi          mFile{};
    NtUserApi          mUser{};
    NtOnlineStatusApi  mOnlineStatus{};
    NtRecentApi        mRecent{};
    NtAvatarApi        mAvatar{};
    NtEmojiApi         mEmoji{};
    NtOcrApi           mOcr{};
    NtSearchApi        mSearch{};
    NtCollectionApi    mCollection{};
    NtAlbumApi         mAlbum{};
    NtFileAssistantApi mFileAssistant{};
    NtFlashTransferApi mFlashTransfer{};
    NtSettingApi       mSetting{};
    NtCacheCleanApi    mCache{};
    NtRobotApi         mRobot{};
    NtGuildApi         mGuild{};
    NtVasApi           mVas{};
    NtSystemApi        mSystem{};
};

} // namespace CloverNT::Core::Bindings

template <>
struct Alka::Bind<CloverNT::Core::Bindings::NtSystemApi> : Class<CloverNT::Core::Bindings::NtSystemApi, "NtSystemApi"> {
    using S = CloverNT::Core::Bindings::NtSystemApi;
    static constexpr auto doc =
            "QQNT runtime status, version, server clock, file hash, and controlled OIDB/MSF gateway.";
    static constexpr auto members =
            Alka::members(Alka::method<&S::getVersionInfo>(),
                          Alka::method<&S::getStatus>(),
                          Alka::method<&S::getDeviceInfo>(),
                          Alka::method<&S::canSendImage>(),
                          Alka::method<&S::canSendRecord>(),
                          Alka::method<&S::getServerTimeMs>(),
                          Alka::method<&S::getMsfStatus>(),
                          Alka::method<&S::computeFileMd5>(arg("filePath")),
                          Alka::method<&S::computeFileSha1>(arg("filePath")),
                          Alka::method<&S::trimWorkingSet>(),
                          Alka::method<&S::callOidb>(arg("cmd"), arg("serviceType"), arg("body"), arg("timeoutMs")),
                          Alka::method<&S::sendMsfRequest>(arg("command"), arg("body"), arg("timeoutMs")));
};

template <>
struct Alka::Bind<CloverNT::Core::Bindings::NtClientApi> : Class<CloverNT::Core::Bindings::NtClientApi, "NtClientApi"> {
    using C                   = CloverNT::Core::Bindings::NtClientApi;
    static constexpr auto doc = "Unified high-level QQNT client API shared across desktop and headless runtimes.";
    static constexpr auto members =
            Alka::members(Alka::method<&C::isReady>(),
                          Alka::prop<"auth", &C::auth>(),
                          Alka::prop<"ticket", &C::ticket>(),
                          Alka::prop<"message", &C::message>(),
                          Alka::prop<"richMedia", &C::richMedia>(),
                          Alka::prop<"group", &C::group>(),
                          Alka::prop<"friend", &C::friendApi>(),
                          Alka::prop<"file", &C::file>(),
                          Alka::prop<"user", &C::user>(),
                          Alka::prop<"onlineStatus", &C::onlineStatus>(),
                          Alka::prop<"recent", &C::recent>(),
                          Alka::prop<"avatar", &C::avatar>(),
                          Alka::prop<"emoji", &C::emoji>(),
                          Alka::prop<"ocr", &C::ocr>(),
                          Alka::prop<"search", &C::search>(),
                          Alka::prop<"collection", &C::collection>(),
                          Alka::prop<"album", &C::album>(),
                          Alka::prop<"fileAssistant", &C::fileAssistant>(),
                          Alka::prop<"flashTransfer", &C::flashTransfer>(),
                          Alka::prop<"setting", &C::setting>(),
                          Alka::prop<"cache", &C::cache>(),
                          Alka::prop<"robot", &C::robot>(),
                          Alka::prop<"guild", &C::guild>(),
                          Alka::prop<"vas", &C::vas>(),
                          Alka::prop<"system", &C::system>(),
                          Alka::method<&C::invokeKernel>(arg("serviceName"), arg("methodName"), arg("argsJson")),
                          Alka::method<&C::callWrapperService>(arg("serviceGetter"), arg("methodName"), arg("args")));
};
