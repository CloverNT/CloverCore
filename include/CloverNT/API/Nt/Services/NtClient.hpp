#pragma once

#include <CloverNT/API/Nt/Services/AuthAndTicketService.hpp>
#include <CloverNT/API/Nt/Services/ExtendedServices.hpp>
#include <CloverNT/API/Nt/Services/FileAndUserServices.hpp>
#include <CloverNT/API/Nt/Services/GroupAndFriendService.hpp>
#include <CloverNT/API/Nt/Services/MsgAndMediaService.hpp>
#include <CloverNT/API/Nt/Services/SystemService.hpp>
#include <CloverNT/API/Nt/Services/VasService.hpp>

namespace CloverNT::Nt {

class CloverNT_API NtClient {
public:
    [[nodiscard]] bool isReady() const noexcept;

    [[nodiscard]] auto invokeKernel(std::string serviceName, std::string methodName, std::string argsJson = "[]") const
            -> Async::Future<std::string>;

    [[nodiscard]] auto auth() const noexcept -> const AuthService& {
        return mAuth;
    }
    [[nodiscard]] auto ticket() const noexcept -> const TicketService& {
        return mTicket;
    }
    [[nodiscard]] auto msg() const noexcept -> const MsgService& {
        return mMsg;
    }
    [[nodiscard]] auto richMedia() const noexcept -> const RichMediaService& {
        return mRichMedia;
    }
    [[nodiscard]] auto group() const noexcept -> const GroupService& {
        return mGroup;
    }
    [[nodiscard]] auto friends() const noexcept -> const FriendService& {
        return mFriend;
    }
    [[nodiscard]] auto file() const noexcept -> const FileService& {
        return mFile;
    }
    [[nodiscard]] auto user() const noexcept -> const UserService& {
        return mUser;
    }
    [[nodiscard]] auto profile() const noexcept -> const UserService& {
        return mUser;
    }
    [[nodiscard]] auto onlineStatus() const noexcept -> const OnlineStatusService& {
        return mOnlineStatus;
    }
    [[nodiscard]] auto recent() const noexcept -> const RecentService& {
        return mRecent;
    }
    [[nodiscard]] auto avatar() const noexcept -> const AvatarService& {
        return mAvatar;
    }
    [[nodiscard]] auto emoji() const noexcept -> const EmojiService& {
        return mEmoji;
    }
    [[nodiscard]] auto search() const noexcept -> const SearchService& {
        return mSearch;
    }
    [[nodiscard]] auto collection() const noexcept -> const CollectionService& {
        return mCollection;
    }
    [[nodiscard]] auto album() const noexcept -> const AlbumService& {
        return mAlbum;
    }
    [[nodiscard]] auto fileAssistant() const noexcept -> const FileAssistantService& {
        return mFileAssistant;
    }
    [[nodiscard]] auto flashTransfer() const noexcept -> const FlashTransferService& {
        return mFlashTransfer;
    }
    [[nodiscard]] auto setting() const noexcept -> const SettingService& {
        return mSetting;
    }
    [[nodiscard]] auto storage() const noexcept -> const StorageCleanService& {
        return mStorage;
    }
    [[nodiscard]] auto robot() const noexcept -> const RobotService& {
        return mRobot;
    }
    [[nodiscard]] auto guild() const noexcept -> const GuildService& {
        return mGuild;
    }
    [[nodiscard]] auto vas() const noexcept -> const VasService& {
        return mVas;
    }
    [[nodiscard]] auto system() const noexcept -> const SystemService& {
        return mSystem;
    }

private:
    AuthService          mAuth{};
    TicketService        mTicket{};
    MsgService           mMsg{};
    RichMediaService     mRichMedia{};
    GroupService         mGroup{};
    FriendService        mFriend{};
    FileService          mFile{};
    UserService          mUser{};
    OnlineStatusService  mOnlineStatus{};
    RecentService        mRecent{};
    AvatarService        mAvatar{};
    EmojiService         mEmoji{};
    SearchService        mSearch{};
    CollectionService    mCollection{};
    AlbumService         mAlbum{};
    FileAssistantService mFileAssistant{};
    FlashTransferService mFlashTransfer{};
    SettingService       mSetting{};
    StorageCleanService  mStorage{};
    RobotService         mRobot{};
    GuildService         mGuild{};
    VasService           mVas{};
    SystemService        mSystem{};
};

[[nodiscard]] CloverNT_API auto client() noexcept -> NtClient&;

} // namespace CloverNT::Nt
