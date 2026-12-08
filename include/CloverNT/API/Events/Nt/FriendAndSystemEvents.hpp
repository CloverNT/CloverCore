#pragma once
#include <CloverNT/API/Events/EventTopic.hpp>
#include <CloverNT/API/Nt/Types/FriendAndUserTypes.hpp>

#include <cstdint>
#include <string>

namespace CloverNT::Event {

struct FriendAddEvent {
    std::int64_t userUin{};
    std::string  userUid;
    std::string  nickname;
    std::int64_t timestamp{};
};

struct FriendDeleteEvent {
    std::int64_t userUin{};
    std::string  userUid;
    std::int64_t timestamp{};
};

struct FriendPokeEvent {
    std::int64_t senderUin{};
    std::int64_t targetUin{};
    std::string  action;
    std::string  suffix;
    std::int64_t timestamp{};
};

struct FriendFileUploadEvent {
    std::int64_t userUin{};
    std::string  fileId;
    std::string  fileName;
    std::int64_t fileSize{};
    std::string  fileHash;
    std::int64_t timestamp{};
};

struct FriendTypingEvent {
    std::int64_t userUin{};
    std::string  userUid;
    std::int64_t timestamp{};
};

struct ProfileLikeEvent {
    std::int64_t operatorUin{};
    std::string  operatorNick;
    std::int32_t count{};
    std::int64_t timestamp{};
};

struct ContactPinChangeEvent {
    std::int32_t chatType{};
    std::string  peerUid;
    std::int64_t peerUin{};
    bool         pinned{};
    std::int64_t timestamp{};
};

namespace Events {

    using FriendAdd        = EventTopic<"clovernt:friend-add", FriendAddEvent, false, false, true>;
    using FriendDelete     = EventTopic<"clovernt:friend-delete", FriendDeleteEvent, false, false, true>;
    using FriendPoke       = EventTopic<"clovernt:friend-poke", FriendPokeEvent, false, false, true>;
    using FriendFileUpload = EventTopic<"clovernt:friend-file-upload", FriendFileUploadEvent, false, false, true>;
    using FriendTyping     = EventTopic<"clovernt:friend-typing", FriendTypingEvent, false, false, true>;
    using ProfileLike      = EventTopic<"clovernt:profile-like", ProfileLikeEvent, false, false, true>;
    using ContactPinChange = EventTopic<"clovernt:contact-pin-change", ContactPinChangeEvent, false, false, true>;

    using FriendRequest = EventTopic<"clovernt:friend-request", Nt::FriendRequestInfo, false, false, true>;

} // namespace Events

} // namespace CloverNT::Event
