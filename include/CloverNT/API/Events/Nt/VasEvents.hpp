#pragma once
#include <CloverNT/API/Events/EventTopic.hpp>
#include <CloverNT/API/Nt/Types/VasTypes.hpp>

#include <cstdint>
#include <map>
#include <string>

namespace CloverNT::Event {

struct VasProfileChangedEvent {
    Nt::UserVasInfo vasInfo{};
    std::int64_t    timestamp{};
};

struct VasVipDataChangedEvent {
    std::int64_t uin{};
    std::int64_t timestamp{};
};

struct VasMaterialChangedEvent {
    std::int64_t bid{};
    std::string  scid;
    std::int64_t timestamp{};
};

struct VasThemeChangedEvent {
    Nt::SkinThemeInfo theme{};
    std::int64_t      timestamp{};
};

struct VasGroupQuotaChangedEvent {
    Nt::GroupUpgradeQuotaInfo quotas{};
    std::int64_t              timestamp{};
};

struct GuildAvatarPendantsUpdatedEvent {
    std::map<std::string, std::string> pendantUrls;
    std::int64_t                       timestamp{};
};

namespace Events {

    using VasProfileChange = EventTopic<"clovernt:vas-profile-change", VasProfileChangedEvent, false, false, true>;
    using VasVipDataChange = EventTopic<"clovernt:vas-vip-data-change", VasVipDataChangedEvent, false, false, true>;
    using VasMaterialPush  = EventTopic<"clovernt:vas-material-push", VasMaterialChangedEvent, false, false, true>;
    using VasThemeChange   = EventTopic<"clovernt:vas-theme-change", VasThemeChangedEvent, false, false, true>;
    using VasGroupQuotaChange =
            EventTopic<"clovernt:vas-group-quota-change", VasGroupQuotaChangedEvent, false, false, true>;
    using GuildPendantUpdate =
            EventTopic<"clovernt:guild-pendant-update", GuildAvatarPendantsUpdatedEvent, false, false, true>;

} // namespace Events

} // namespace CloverNT::Event
