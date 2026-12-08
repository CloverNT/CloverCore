#pragma once
#include <CloverNT/API/Events/EventTopic.hpp>
#include <CloverNT/API/Nt/Types/FriendAndUserTypes.hpp>

#include <cstdint>
#include <string>

namespace CloverNT::Event {

struct GroupMemberIncreaseEvent {
    std::int64_t groupId{};
    std::int64_t userUin{};
    std::string  userUid;
    std::int64_t operatorUin{};
    std::string  operatorUid;
    std::string  subType; // "approve" | "invite"
    std::int64_t timestamp{};
};

struct GroupMemberDecreaseEvent {
    std::int64_t groupId{};
    std::int64_t userUin{};
    std::string  userUid;
    std::int64_t operatorUin{};
    std::string  operatorUid;
    std::string  subType; // "leave" | "kick" | "kick_me"
    std::int64_t timestamp{};
};

struct GroupAdminChangeEvent {
    std::int64_t groupId{};
    std::int64_t userUin{};
    std::string  userUid;
    bool         enabled{};
    std::int64_t timestamp{};
};

struct GroupMuteEvent {
    std::int64_t groupId{};
    std::int64_t userUin{};
    std::string  userUid;
    std::int64_t operatorUin{};
    std::string  operatorUid;
    std::int64_t durationSeconds{};
    std::int64_t timestamp{};
};

struct GroupWholeMuteEvent {
    std::int64_t groupId{};
    std::int64_t operatorUin{};
    std::string  operatorUid;
    bool         enabled{};
    std::int64_t timestamp{};
};

struct GroupNameChangeEvent {
    std::int64_t groupId{};
    std::int64_t operatorUin{};
    std::string  newName;
    std::int64_t timestamp{};
};

struct GroupCardChangeEvent {
    std::int64_t groupId{};
    std::int64_t userUin{};
    std::string  oldCard;
    std::string  newCard;
    std::int64_t timestamp{};
};

struct GroupTitleChangeEvent {
    std::int64_t groupId{};
    std::int64_t userUin{};
    std::string  title;
    std::int64_t timestamp{};
};

struct GroupEssenceChangeEvent {
    std::int64_t groupId{};
    std::int32_t messageId{};
    std::int64_t msgSeq{};
    std::int64_t senderUin{};
    std::int64_t operatorUin{};
    bool         added{};
    std::int64_t timestamp{};
};

struct GroupReactionEvent {
    std::int64_t groupId{};
    std::int32_t messageId{};
    std::string  msgId;
    std::int64_t msgSeq{};
    std::int64_t operatorUin{};
    std::string  operatorUid;
    std::string  emojiId;
    std::int32_t emojiType{1};
    bool         added{true};
    std::int32_t count{1};
    std::int64_t timestamp{};
};

struct GroupPokeEvent {
    std::int64_t groupId{};
    std::int64_t senderUin{};
    std::int64_t targetUin{};
    std::string  action;
    std::string  suffix;
    std::int64_t timestamp{};
};

struct GroupFileUploadEvent {
    std::int64_t groupId{};
    std::int64_t userUin{};
    std::string  fileId;
    std::string  fileName;
    std::int64_t fileSize{};
    std::int32_t busId{102};
    std::int64_t timestamp{};
};

struct GroupLuckyKingEvent {
    std::int64_t groupId{};
    std::int64_t senderUin{};
    std::int64_t targetUin{};
    std::int64_t timestamp{};
};

struct GroupHonorChangeEvent {
    std::int64_t groupId{};
    std::int64_t userUin{};
    std::string  honorType; // "talkative" | "performer" | "emotion"
    std::int64_t timestamp{};
};

struct GroupDisbandEvent {
    std::int64_t groupId{};
    std::int64_t operatorUin{};
    std::int64_t timestamp{};
};

namespace Events {

    using GroupMemberIncrease =
            EventTopic<"clovernt:group-member-increase", GroupMemberIncreaseEvent, false, false, true>;
    using GroupMemberDecrease =
            EventTopic<"clovernt:group-member-decrease", GroupMemberDecreaseEvent, false, false, true>;
    using GroupAdminChange   = EventTopic<"clovernt:group-admin-change", GroupAdminChangeEvent, false, false, true>;
    using GroupMute          = EventTopic<"clovernt:group-mute", GroupMuteEvent, false, false, true>;
    using GroupWholeMute     = EventTopic<"clovernt:group-whole-mute", GroupWholeMuteEvent, false, false, true>;
    using GroupNameChange    = EventTopic<"clovernt:group-name-change", GroupNameChangeEvent, false, false, true>;
    using GroupCardChange    = EventTopic<"clovernt:group-card-change", GroupCardChangeEvent, false, false, true>;
    using GroupTitleChange   = EventTopic<"clovernt:group-title-change", GroupTitleChangeEvent, false, false, true>;
    using GroupEssenceChange = EventTopic<"clovernt:group-essence-change", GroupEssenceChangeEvent, false, false, true>;
    using GroupReaction      = EventTopic<"clovernt:group-reaction", GroupReactionEvent, false, false, true>;
    using GroupPoke          = EventTopic<"clovernt:group-poke", GroupPokeEvent, false, false, true>;
    using GroupFileUpload    = EventTopic<"clovernt:group-file-upload", GroupFileUploadEvent, false, false, true>;
    using GroupLuckyKing     = EventTopic<"clovernt:group-lucky-king", GroupLuckyKingEvent, false, false, true>;
    using GroupHonorChange   = EventTopic<"clovernt:group-honor-change", GroupHonorChangeEvent, false, false, true>;
    using GroupDisband       = EventTopic<"clovernt:group-disband", GroupDisbandEvent, false, false, true>;
    using GroupRequest       = EventTopic<"clovernt:group-request", Nt::GroupRequestInfo, false, false, true>;

} // namespace Events

} // namespace CloverNT::Event
