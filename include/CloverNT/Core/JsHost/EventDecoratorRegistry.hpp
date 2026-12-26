#pragma once

#include <CloverNT/Core/Platform/V8NodeHeaders.hpp>

#include <cstdint>
#include <functional>
#include <string_view>

namespace CloverNT::Core::JsHost {

using JsEventDecoratorId                                       = std::uint64_t;
inline constexpr JsEventDecoratorId kInvalidJsEventDecoratorId = 0;

using JsEventTopicMatcher = std::function<bool(std::string_view topic)>;
using JsEventDecoratorFn =
        std::function<void(v8::Isolate*, v8::Local<v8::Context>, std::string_view, v8::Local<v8::Value>)>;
using JsEventDecoratorDisposeFn = std::function<void(v8::Isolate*)>;

[[nodiscard]] auto RegisterJsEventDecorator(JsEventTopicMatcher       matcher,
                                            JsEventDecoratorFn        decorate,
                                            JsEventDecoratorDisposeFn onDisposeIsolate = {}) -> JsEventDecoratorId;

void UnregisterJsEventDecorator(JsEventDecoratorId id) noexcept;

void DecorateJsEvent(v8::Isolate*           isolate,
                     v8::Local<v8::Context> context,
                     std::string_view       topic,
                     v8::Local<v8::Value>   arg0);

void DisposeJsEventDecorators(v8::Isolate* isolate) noexcept;

} // namespace CloverNT::Core::JsHost
