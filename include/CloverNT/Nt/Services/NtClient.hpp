#pragma once

#include <CloverNT/Nt/Services/AlbumService.hpp>
#include <CloverNT/Nt/Services/AuthService.hpp>
#include <CloverNT/Nt/Services/AvatarService.hpp>
#include <CloverNT/Nt/Services/CacheCleanService.hpp>
#include <CloverNT/Nt/Services/CollectionService.hpp>
#include <CloverNT/Nt/Services/EmojiService.hpp>
#include <CloverNT/Nt/Services/FileAssistantService.hpp>
#include <CloverNT/Nt/Services/FileService.hpp>
#include <CloverNT/Nt/Services/FlashTransferService.hpp>
#include <CloverNT/Nt/Services/FriendService.hpp>
#include <CloverNT/Nt/Services/GroupService.hpp>
#include <CloverNT/Nt/Services/GuildService.hpp>
#include <CloverNT/Nt/Services/MessageService.hpp>
#include <CloverNT/Nt/Services/OcrService.hpp>
#include <CloverNT/Nt/Services/OnlineStatusService.hpp>
#include <CloverNT/Nt/Services/RecentService.hpp>
#include <CloverNT/Nt/Services/RichMediaService.hpp>
#include <CloverNT/Nt/Services/RobotService.hpp>
#include <CloverNT/Nt/Services/SearchService.hpp>
#include <CloverNT/Nt/Services/SettingService.hpp>
#include <CloverNT/Nt/Services/SystemService.hpp>
#include <CloverNT/Nt/Services/TicketService.hpp>
#include <CloverNT/Nt/Services/UserService.hpp>
#include <CloverNT/Nt/Services/VasService.hpp>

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
    [[nodiscard]] auto message() const noexcept -> const MessageService& {
        return mMessage;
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
    [[nodiscard]] auto ocr() const noexcept -> const OcrService& {
        return mOcr;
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
    [[nodiscard]] auto cache() const noexcept -> const CacheCleanService& {
        return mCache;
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
    MessageService       mMessage{};
    RichMediaService     mRichMedia{};
    GroupService         mGroup{};
    FriendService        mFriend{};
    FileService          mFile{};
    UserService          mUser{};
    OnlineStatusService  mOnlineStatus{};
    RecentService        mRecent{};
    AvatarService        mAvatar{};
    EmojiService         mEmoji{};
    OcrService           mOcr{};
    SearchService        mSearch{};
    CollectionService    mCollection{};
    AlbumService         mAlbum{};
    FileAssistantService mFileAssistant{};
    FlashTransferService mFlashTransfer{};
    SettingService       mSetting{};
    CacheCleanService    mCache{};
    RobotService         mRobot{};
    GuildService         mGuild{};
    VasService           mVas{};
    SystemService        mSystem{};
};

[[nodiscard]] CloverNT_API auto Client() noexcept -> NtClient&;

} // namespace CloverNT::Nt
