#pragma once

#include <CloverNT/API/Events/BuiltInEvents.hpp>
#include <CloverNT/Core/Bindings/Common.hpp>

#include <string>
#include <utility>

namespace CloverNT::Event {
class EventInvocation;
} // namespace CloverNT::Event

namespace CloverNT::Core::Modules::bridge {

class JsEventControl : public Alka::Trackable {
public:
    JsEventControl(std::string               topic,
                   std::string               sourcePlugin,
                   const Event::DeliveryMode delivery,
                   const bool                canCancel,
                   Event::EventInvocation*   invocation) noexcept
        : mTopic(std::move(topic)),
          mSourcePlugin(std::move(sourcePlugin)),
          mDelivery(delivery),
          mCanCancel(canCancel),
          mInvocation(invocation) {}

    [[nodiscard]] auto topic() const noexcept -> const std::string& {
        return mTopic;
    }

    [[nodiscard]] auto sourcePlugin() const noexcept -> const std::string& {
        return mSourcePlugin;
    }

    [[nodiscard]] auto delivery() const noexcept -> JsDeliveryMode {
        return mDelivery;
    }

    [[nodiscard]] bool canCancel() const noexcept {
        return mCanCancel;
    }

    [[nodiscard]] bool cancelled() const noexcept;
    bool               cancel() noexcept;
    void               detach() noexcept;

private:
    std::string             mTopic;
    std::string             mSourcePlugin;
    Event::DeliveryMode     mDelivery{Event::DeliveryMode::Sync};
    bool                    mCanCancel{false};
    bool                    mCancelledSnapshot{false};
    Event::EventInvocation* mInvocation{nullptr};
};

class EventsApi : public Alka::Trackable {
public:
    EventsApi(JsRuntime::State* state, std::string ownerName) noexcept
        : mState(state), mOwnerName(std::move(ownerName)) {}

    [[nodiscard]] auto on(std::string          name,
                          JsEventCallback      callback,
                          Event::EventPriority priority = Event::EventPriority::Normal) -> double;
    [[nodiscard]] auto once(std::string          name,
                            JsEventCallback      callback,
                            Event::EventPriority priority = Event::EventPriority::Normal) -> double;
    [[nodiscard]] auto monitor(std::string name, JsEventCallback callback) -> double;
    [[nodiscard]] auto off(double id) -> bool;
    [[nodiscard]] auto emit(const Alka::CallInfo& call, std::string name, Alka::Rest<Alka::Value> args) -> bool;

private:
    [[nodiscard]] auto
    subscribe(const std::string& name, JsEventCallback callback, bool once, Event::EventPriority priority) -> double;

    JsRuntime::State* mState;
    std::string       mOwnerName;
};

} // namespace CloverNT::Core::Modules::bridge

template <>
struct Alka::Bind<CloverNT::Core::Modules::bridge::JsEventControl>
    : Class<CloverNT::Core::Modules::bridge::JsEventControl, "EventControl"> {
    using C                        = CloverNT::Core::Modules::bridge::JsEventControl;
    static constexpr auto lifetime = Lifetime::Manual;
    static constexpr auto doc =
            "Scoped delivery metadata and cancellation handle passed as the trailing argument to event listeners.";
    static constexpr auto members = Alka::members(Alka::prop<"topic", &C::topic>(readonly),
                                                  Alka::prop<"sourcePlugin", &C::sourcePlugin>(readonly),
                                                  Alka::prop<"delivery", &C::delivery>(readonly),
                                                  Alka::prop<"canCancel", &C::canCancel>(readonly),
                                                  Alka::prop<"cancelled", &C::cancelled>(readonly),
                                                  Alka::method<&C::cancel>());
};

template <>
struct Alka::Bind<CloverNT::Core::Modules::bridge::EventsApi>
    : Class<CloverNT::Core::Modules::bridge::EventsApi, "Events"> {
    using E                       = CloverNT::Core::Modules::bridge::EventsApi;
    static constexpr auto doc     = "Unified C++<->JS event bus.";
    static constexpr auto members = Alka::members(
            Alka::method<&E::on>(
                    arg("name"), arg("callback"), arg("priority") = CloverNT::Event::EventPriority::Normal),
            Alka::method<&E::once>(
                    arg("name"), arg("callback"), arg("priority") = CloverNT::Event::EventPriority::Normal),
            Alka::method<&E::monitor>(arg("name"), arg("callback")),
            Alka::method<&E::off>(arg("id")),
            Alka::method<&E::emit>(arg("name"), arg("args")));
};

template <>
struct Alka::Bind<CloverNT::Event::DllLoadInfo> : Record<CloverNT::Event::DllLoadInfo, "DllLoadInfo"> {
    using T                       = CloverNT::Event::DllLoadInfo;
    static constexpr auto doc     = "Metadata of a native module loaded into the host process.";
    static constexpr auto members = Alka::members(Alka::prop<&T::baseName>(readonly),
                                                  Alka::prop<&T::fullPath>(readonly),
                                                  Alka::prop<&T::baseAddress>(readonly, Alka::int64As<Int64Mode::Auto>),
                                                  Alka::prop<&T::imageSize>(readonly, Alka::int64As<Int64Mode::Auto>));
};
