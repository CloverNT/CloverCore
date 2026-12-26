#pragma once

#include <CloverNT/API/Events/Listener.hpp>
#include <CloverNT/Core/JsHost/JsRuntimeState.hpp>

#include <Alka/Js/Value.hpp>
#include <Alka/Runtime/Dispatcher.hpp>

#include <memory>
#include <string>
#include <utility>

namespace CloverNT::Core::JsHost {

class JsListenerSlot final : public Event::ListenerSlot {
public:
    JsListenerSlot(const Event::SubscriptionId              id,
                   const Event::EventPriority               priority,
                   const bool                               once,
                   std::string                              ownerPlugin,
                   std::shared_ptr<Reflect::PluginActivity> activity,
                   JsRuntimeState::SelfCell*                stateCell,
                   Alka::Value                              fn,
                   Alka::Dispatcher                         dispatcher) noexcept
        : ListenerSlot(id, priority, once, std::move(ownerPlugin), std::move(activity)),
          mStateCell(stateCell),
          mFn(std::move(fn)),
          mDispatcher(std::move(dispatcher)) {}

    void dispatch(Event::EventInvocation& inv) override;

private:
    JsRuntimeState::SelfCell* mStateCell{};
    Alka::Value               mFn;
    Alka::Dispatcher          mDispatcher;
};

} // namespace CloverNT::Core::JsHost
