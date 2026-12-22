#pragma once

#include <CloverNT/API/Events/EventTopic.hpp>

namespace CloverNT::Event::Detail {

struct KernelPublishAccess {
    [[nodiscard]] static constexpr auto token() noexcept -> KernelPublishToken {
        return KernelPublishToken{};
    }
};

} // namespace CloverNT::Event::Detail
