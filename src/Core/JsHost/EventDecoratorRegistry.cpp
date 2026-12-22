#include <CloverNT/Core/JsHost/EventDecoratorRegistry.hpp>

#include <algorithm>
#include <atomic>
#include <mutex>
#include <utility>
#include <vector>

namespace CloverNT::Core::JsHost {
namespace {

    struct DecoratorEntry {
        JsEventDecoratorId        id{};
        JsEventTopicMatcher       matcher;
        JsEventDecoratorFn        decorate;
        JsEventDecoratorDisposeFn onDisposeIsolate;
    };

    struct DecoratorRegistryState {
        std::mutex                  mutex;
        std::uint64_t               nextId{1};
        std::vector<DecoratorEntry> entries;
    };

    auto RegistryState() -> DecoratorRegistryState& {
        static DecoratorRegistryState sState{};
        return sState;
    }

} // namespace

auto RegisterJsEventDecorator(JsEventTopicMatcher       matcher,
                              JsEventDecoratorFn        decorate,
                              JsEventDecoratorDisposeFn onDisposeIsolate) -> JsEventDecoratorId {
    if (!matcher || !decorate) {
        return kInvalidJsEventDecoratorId;
    }
    auto&           reg = RegistryState();
    std::lock_guard lock(reg.mutex);
    const auto      id = reg.nextId++;
    reg.entries.push_back(DecoratorEntry{
            .id               = id,
            .matcher          = std::move(matcher),
            .decorate         = std::move(decorate),
            .onDisposeIsolate = std::move(onDisposeIsolate),
    });
    return id;
}

void UnregisterJsEventDecorator(const JsEventDecoratorId id) noexcept {
    if (id == kInvalidJsEventDecoratorId) {
        return;
    }
    auto&           reg = RegistryState();
    std::lock_guard lock(reg.mutex);
    std::erase_if(reg.entries, [id](const DecoratorEntry& entry) { return entry.id == id; });
}

void DecorateJsEvent(v8::Isolate*                 isolate,
                     const v8::Local<v8::Context> context,
                     const std::string_view       topic,
                     const v8::Local<v8::Value>   arg0) {
    if (isolate == nullptr || arg0.IsEmpty() || !arg0->IsObject()) {
        return;
    }
    std::vector<JsEventDecoratorFn> matched;
    {
        auto&           reg = RegistryState();
        std::lock_guard lock(reg.mutex);
        for (const auto& entry: reg.entries) {
            if (entry.matcher && entry.matcher(topic) && entry.decorate) {
                matched.push_back(entry.decorate);
            }
        }
    }
    for (const auto& fn: matched) {
        fn(isolate, context, topic, arg0);
    }
}

void DisposeJsEventDecorators(v8::Isolate* isolate) noexcept {
    if (isolate == nullptr) {
        return;
    }
    std::vector<JsEventDecoratorDisposeFn> disposers;
    {
        auto&           reg = RegistryState();
        std::lock_guard lock(reg.mutex);
        disposers.reserve(reg.entries.size());
        for (const auto& entry: reg.entries) {
            if (entry.onDisposeIsolate) {
                disposers.push_back(entry.onDisposeIsolate);
            }
        }
    }
    for (const auto& dispose: disposers) {
        try {
            dispose(isolate);
        } catch (...) {
        }
    }
}

} // namespace CloverNT::Core::JsHost
