#pragma once
#include <CloverNT/Core/Bindings/BridgeBinding.hpp>
#include <CloverNT/Core/Bindings/EventBinding.hpp>
#include <CloverNT/Core/Bindings/Nt/SystemBinding.hpp>
#include <CloverNT/Core/Bindings/PacketBinding.hpp>
#include <CloverNT/Core/Bindings/RuntimeBinding.hpp>
#include <CloverNT/Core/Bindings/StorageBinding.hpp>

#include <optional>
#include <string>

namespace CloverNT::Core::Modules::bridge {

void ensureAlkaClasses(v8::Isolate* isolate);

[[nodiscard]] auto mintHostEnv(v8::Local<v8::Context> context, const JsRuntime::State& state) -> v8::Local<v8::Value>;
[[nodiscard]] auto mintPluginManager(v8::Local<v8::Context> context, JsRuntime::State& state) -> v8::Local<v8::Value>;
[[nodiscard]] auto mintLogger(v8::Local<v8::Context> context, JsRuntime::State& state, const std::string& scope)
        -> v8::Local<v8::Value>;
[[nodiscard]] auto mintEvents(v8::Local<v8::Context> context, JsRuntime::State& state, const std::string& ownerName)
        -> v8::Local<v8::Value>;
[[nodiscard]] auto mintBridge(v8::Local<v8::Context> context, JsRuntime::State& state, const std::string& ownerName)
        -> v8::Local<v8::Value>;
[[nodiscard]] auto mintPacket(v8::Local<v8::Context> context, JsRuntime::State& state) -> v8::Local<v8::Value>;
[[nodiscard]] auto mintNtClient(v8::Local<v8::Context> context, JsRuntime::State& state) -> v8::Local<v8::Value>;
[[nodiscard]] auto mintStorage(v8::Local<v8::Context>         context,
                               JsRuntime::State&              state,
                               const std::string&             pluginName,
                               const Storage::StorageOptions& options = {}) -> v8::Local<v8::Value>;
[[nodiscard]] auto mintSqlite(v8::Local<v8::Context> context,
                              JsRuntime::State&      state,
                              const std::string&     pluginName,
                              const std::string&     filename = {},
                              bool                   readOnly = false) -> v8::Local<v8::Value>;
[[nodiscard]] auto mintConfig(v8::Local<v8::Context>                     context,
                              JsRuntime::State&                          state,
                              const std::string&                         pluginName,
                              const std::optional<Reflect::BridgeValue>& defaults = std::nullopt)
        -> v8::Local<v8::Value>;

[[nodiscard]] auto acquireBridgePeer(JsRuntime::State* state, const std::string& callerOwner, std::string targetPlugin)
        -> BridgePeerApi*;

void clearBindings(JsRuntime::State& state);

struct CloverntModule {};

} // namespace CloverNT::Core::Modules::bridge

template <>
struct Alka::Bind<CloverNT::Core::Modules::bridge::CloverntModule> : Module<"clovernt"> {
    static constexpr auto doc = "CloverNT plugin runtime API.";
    static constexpr auto members =
            Alka::members(Alka::enumType<CloverNT::LogLevel>(),
                          Alka::enumType<CloverNT::Nt::Encryption>(),
                          Alka::enumType<CloverNT::Nt::ChatType>(),
                          Alka::enumType<CloverNT::Event::EventPriority>(),
                          Alka::type<CloverNT::Host::EnvironmentInfo>,
                          Alka::type<CloverNT::Core::Modules::bridge::JsLogger>,
                          Alka::type<CloverNT::Core::Modules::bridge::PluginManagerApi>,
                          Alka::type<CloverNT::Core::Modules::bridge::EventsApi>,
                          Alka::type<CloverNT::Core::Modules::bridge::BridgeExposeOptionsDto>,
                          Alka::type<CloverNT::Core::Modules::bridge::BridgeHandleOptionsDto>,
                          Alka::type<CloverNT::Core::Modules::bridge::BridgeStreamOptionsDto>,
                          Alka::type<CloverNT::Core::Modules::bridge::BridgeSharedMemoryOptionsDto>,
                          Alka::type<CloverNT::Core::Modules::bridge::BridgePeerApi>,
                          Alka::type<CloverNT::Core::Modules::bridge::BridgeApi>,
                          Alka::type<CloverNT::Core::Modules::bridge::PacketApi>,
                          Alka::type<CloverNT::Core::Modules::bridge::StorageOpenOptionsDto>,
                          Alka::type<CloverNT::Core::Modules::bridge::StorageSortFieldDto>,
                          Alka::type<CloverNT::Core::Modules::bridge::StorageFindOptionsDto>,
                          Alka::type<CloverNT::Core::Modules::bridge::StorageIndexOptionsDto>,
                          Alka::type<CloverNT::Core::Modules::bridge::StorageIndexInfoDto>,
                          Alka::type<CloverNT::Core::Modules::bridge::StorageUpdateResultDto>,
                          Alka::type<CloverNT::Core::Modules::bridge::SqliteRunResultDto>,
                          Alka::type<CloverNT::Core::Modules::bridge::StorageCollectionApi>,
                          Alka::type<CloverNT::Core::Modules::bridge::SqliteDatabaseApi>,
                          Alka::type<CloverNT::Core::Modules::bridge::PluginStorageApi>,
                          Alka::type<CloverNT::Core::Modules::bridge::PluginConfigApi>,
                          Alka::type<CloverNT::Core::Modules::bridge::JsEventControl>,
                          Alka::type<CloverNT::Core::Modules::bridge::PluginListDto>,
                          Alka::type<CloverNT::Core::Modules::bridge::PluginScanDto>,
                          Alka::type<CloverNT::Core::Modules::bridge::PluginActionResultDto>,
                          Alka::type<CloverNT::Core::Modules::bridge::GuardSetResultDto>,
                          Alka::type<CloverNT::Core::Modules::bridge::PluginUnitDescriptorDto>,
                          Alka::type<CloverNT::Core::Modules::bridge::PluginLifecycleResultDto>,
                          Alka::type<CloverNT::Core::Modules::bridge::PluginLoaderConfigDto>,
                          Alka::type<CloverNT::Nt::Packet>,
                          Alka::type<CloverNT::Nt::O3Packet>,
                          Alka::type<CloverNT::Nt::Credential>,
                          Alka::type<CloverNT::Event::DllLoadInfo>,
                          Alka::type<CloverNT::Nt::Peer>,
                          Alka::type<CloverNT::Nt::AccountInfo>,
                          Alka::type<CloverNT::Nt::QrCodeInfo>,
                          Alka::type<CloverNT::Nt::LoginStateInfo>,
                          Alka::type<CloverNT::Nt::QuickLoginAccount>,
                          Alka::type<CloverNT::Nt::ClientKeyInfo>,
                          Alka::type<CloverNT::Nt::WebCredentials>,
                          Alka::type<CloverNT::Nt::SendMessageResult>,
                          Alka::type<CloverNT::Nt::QuotedMessage>,
                          Alka::type<CloverNT::Nt::EmojiLikeUserInfo>,
                          Alka::type<CloverNT::Nt::UrlPreviewInfo>,
                          Alka::type<CloverNT::Nt::MessageSegment>,
                          Alka::type<CloverNT::Nt::ForwardNode>,
                          Alka::type<CloverNT::Nt::ForwardMessageItem>,
                          Alka::type<CloverNT::Nt::MessageVasInfo>,
                          Alka::type<CloverNT::Nt::MessageRecord>,
                          Alka::type<CloverNT::Nt::GroupInfo>,
                          Alka::type<CloverNT::Nt::GroupMemberInfo>,
                          Alka::type<CloverNT::Nt::GroupAtAllRemainInfo>,
                          Alka::type<CloverNT::Nt::GroupHonorMember>,
                          Alka::type<CloverNT::Nt::GroupHonorInfo>,
                          Alka::type<CloverNT::Nt::GroupAnnouncementInfo>,
                          Alka::type<CloverNT::Nt::GroupEssenceMessage>,
                          Alka::type<CloverNT::Nt::GroupFileInfo>,
                          Alka::type<CloverNT::Nt::GroupFolderInfo>,
                          Alka::type<CloverNT::Nt::GroupFileListResult>,
                          Alka::type<CloverNT::Nt::GroupFileSpaceInfo>,
                          Alka::type<CloverNT::Nt::FileUploadResult>,
                          Alka::type<CloverNT::Nt::FriendInfo>,
                          Alka::type<CloverNT::Nt::FriendCategoryInfo>,
                          Alka::type<CloverNT::Nt::FriendRequestInfo>,
                          Alka::type<CloverNT::Nt::GroupRequestInfo>,
                          Alka::type<CloverNT::Nt::UserProfile>,
                          Alka::type<CloverNT::Nt::ProfilePatch>,
                          Alka::type<CloverNT::Nt::OnlineStatusInfo>,
                          Alka::type<CloverNT::Nt::UserStatusDetail>,
                          Alka::type<CloverNT::Nt::CustomFaceInfo>,
                          Alka::type<CloverNT::Nt::BaseEmojiInfo>,
                          Alka::type<CloverNT::Nt::MarketFaceDetail>,
                          Alka::type<CloverNT::Nt::OcrTextDetection>,
                          Alka::type<CloverNT::Nt::OcrResult>,
                          Alka::type<CloverNT::Nt::RecentContactItem>,
                          Alka::type<CloverNT::Nt::VersionInfo>,
                          Alka::type<CloverNT::Nt::RuntimeStatusInfo>,
                          Alka::type<CloverNT::Nt::DeviceInfo>,
                          Alka::type<CloverNT::Nt::MediaResourceInfo>,
                          Alka::type<CloverNT::Nt::SearchUserResult>,
                          Alka::type<CloverNT::Nt::SearchGroupResult>,
                          Alka::type<CloverNT::Nt::CollectionItemSummary>,
                          Alka::type<CloverNT::Nt::GroupAlbumInfo>,
                          Alka::type<CloverNT::Nt::GroupAlbumMediaInfo>,
                          Alka::type<CloverNT::Nt::FileAssistantItem>,
                          Alka::type<CloverNT::Nt::FlashTransferFileSet>,
                          Alka::type<CloverNT::Nt::RobotFriendInfo>,
                          Alka::type<CloverNT::Nt::GuildSelfProfile>,
                          Alka::type<CloverNT::Nt::GuildSummaryInfo>,
                          Alka::type<CloverNT::Nt::GuildChannelInfo>,
                          Alka::type<CloverNT::Nt::VasPrivilegeIconItem>,
                          Alka::type<CloverNT::Nt::VasPrivilegeIconInfo>,
                          Alka::type<CloverNT::Nt::VasGameInfo>,
                          Alka::type<CloverNT::Nt::UserVasInfo>,
                          Alka::type<CloverNT::Nt::VasVipSplendidInfo>,
                          Alka::type<CloverNT::Nt::VasVipNameplateInfo>,
                          Alka::type<CloverNT::Nt::VasVipColourNickInfo>,
                          Alka::type<CloverNT::Nt::VasVipAddonInfo>,
                          Alka::type<CloverNT::Nt::VasVipNumberItem>,
                          Alka::type<CloverNT::Nt::VasVipUserData>,
                          Alka::type<CloverNT::Nt::VasMaterialQueryItem>,
                          Alka::type<CloverNT::Nt::VasMaterialUrlInfo>,
                          Alka::type<CloverNT::Nt::VasMaterialLocalInfo>,
                          Alka::type<CloverNT::Nt::AvatarPendantResourceInfo>,
                          Alka::type<CloverNT::Nt::BubbleResourceInfo>,
                          Alka::type<CloverNT::Nt::NameplateResourceInfo>,
                          Alka::type<CloverNT::Nt::ZplanAvatarInfo>,
                          Alka::type<CloverNT::Nt::ProfileLikeResourceInfo>,
                          Alka::type<CloverNT::Nt::SelfVasSettings>,
                          Alka::type<CloverNT::Nt::SkinThemeInfo>,
                          Alka::type<CloverNT::Nt::SkinPackageInfo>,
                          Alka::type<CloverNT::Nt::GroupUpgradeQuotaItem>,
                          Alka::type<CloverNT::Nt::GroupUpgradeQuotaInfo>,
                          Alka::type<CloverNT::Nt::GroupSkinInfo>,
                          Alka::type<CloverNT::Core::Modules::bridge::NtAuthApi>,
                          Alka::type<CloverNT::Core::Modules::bridge::NtTicketApi>,
                          Alka::type<CloverNT::Core::Modules::bridge::NtMsgApi>,
                          Alka::type<CloverNT::Core::Modules::bridge::NtRichMediaApi>,
                          Alka::type<CloverNT::Core::Modules::bridge::NtGroupApi>,
                          Alka::type<CloverNT::Core::Modules::bridge::NtFriendApi>,
                          Alka::type<CloverNT::Core::Modules::bridge::NtFileApi>,
                          Alka::type<CloverNT::Core::Modules::bridge::NtUserApi>,
                          Alka::type<CloverNT::Core::Modules::bridge::NtOnlineStatusApi>,
                          Alka::type<CloverNT::Core::Modules::bridge::NtRecentApi>,
                          Alka::type<CloverNT::Core::Modules::bridge::NtAvatarApi>,
                          Alka::type<CloverNT::Core::Modules::bridge::NtEmojiApi>,
                          Alka::type<CloverNT::Core::Modules::bridge::NtSearchApi>,
                          Alka::type<CloverNT::Core::Modules::bridge::NtCollectionApi>,
                          Alka::type<CloverNT::Core::Modules::bridge::NtAlbumApi>,
                          Alka::type<CloverNT::Core::Modules::bridge::NtFileAssistantApi>,
                          Alka::type<CloverNT::Core::Modules::bridge::NtFlashTransferApi>,
                          Alka::type<CloverNT::Core::Modules::bridge::NtSettingApi>,
                          Alka::type<CloverNT::Core::Modules::bridge::NtStorageApi>,
                          Alka::type<CloverNT::Core::Modules::bridge::NtRobotApi>,
                          Alka::type<CloverNT::Core::Modules::bridge::NtGuildApi>,
                          Alka::type<CloverNT::Core::Modules::bridge::NtVasApi>,
                          Alka::type<CloverNT::Core::Modules::bridge::NtSystemApi>,
                          Alka::type<CloverNT::Core::Modules::bridge::NtClientApi>);
};
