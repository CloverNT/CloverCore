#pragma once

#include <CloverNT/API/Bridge.hpp>
#include <CloverNT/Core/Bridge/BridgeCommon.hpp>

#include <atomic>
#include <cstddef>
#include <map>
#include <memory>
#include <shared_mutex>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace CloverNT::Core::Subsystems {

struct InspectStreamEntry {
    std::string            name;
    std::string            ownerKey;
    Bridge::Visibility     visibility{Bridge::Visibility::Private};
    Bridge::Exposure       exposure{Bridge::Exposure::MainOnly};
    std::size_t            capacity{0};
    std::size_t            maxBatchSize{0};
    Bridge::OverflowPolicy overflow{Bridge::OverflowPolicy::DropOldest};
    std::size_t            subscriberCount{0};
};

class StreamHub final {
public:
    explicit StreamHub(IBridgeTransport& transport, std::atomic<Bridge::BridgeHandleId>& nextHandleId) noexcept
        : mTransport(transport), mNextHandleId(nextHandleId) {}

    [[nodiscard]] auto
    createStream(std::string_view callerOwnerKey, std::string_view name, const Bridge::StreamOptions& options)
            -> Expected<Bridge::Detail::StreamChannelBackendPtr>;

    [[nodiscard]] auto openStream(std::string_view callerOwnerKey,
                                  std::string_view targetPlugin,
                                  std::string_view name) const -> Expected<Bridge::Detail::StreamChannelBackendPtr>;

    bool closeStreamByName(std::string_view callerOwnerKey, std::string_view name) noexcept;

    [[nodiscard]] auto subscribeStream(std::string_view                    callerOwnerKey,
                                       std::string_view                    targetPlugin,
                                       std::string_view                    name,
                                       Bridge::Detail::StreamSubscriberPtr subscriber)
            -> Expected<Bridge::BridgeHandleId>;

    bool unsubscribeStream(Bridge::BridgeHandleId id) noexcept;

    [[nodiscard]] auto subscribeFromRenderer(std::string_view targetPlugin, std::string_view name)
            -> Expected<Bridge::BridgeHandleId>;

    [[nodiscard]] auto subscribeFromRendererNative(std::string_view                    targetPlugin,
                                                   std::string_view                    name,
                                                   Bridge::Detail::StreamSubscriberPtr subscriber)
            -> Expected<Bridge::BridgeHandleId>;

    bool unsubscribeFromRenderer(Bridge::BridgeHandleId id) noexcept;

    void clearPlugin(std::string_view ownerKey);
    void detachAll() noexcept;

    [[nodiscard]] auto inspect() const -> std::map<std::string, std::vector<InspectStreamEntry>, std::less<>>;

private:
    class StreamChannel;

    struct SubIndexEntry {
        std::weak_ptr<StreamChannel> channel;
    };

    using ChannelMap = std::map<std::string, std::shared_ptr<StreamChannel>, std::less<>>;

    IBridgeTransport&                                         mTransport;
    std::atomic<Bridge::BridgeHandleId>&                      mNextHandleId;
    mutable std::shared_mutex                                 mMutex;
    std::map<std::string, ChannelMap, std::less<>>            mNamespaces;
    std::unordered_map<Bridge::BridgeHandleId, SubIndexEntry> mSubById;
};

} // namespace CloverNT::Core::Subsystems
