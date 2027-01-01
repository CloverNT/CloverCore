#pragma once

#include <CloverNT/API/Expected.hpp>
#include <CloverNT/API/Macros.hpp>
#include <CloverNT/API/Reflect/BridgeValue.hpp>

#include <concepts>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>

#if __has_include(<QQNT/v8.h>)
    #include <QQNT/v8.h>
    #define CloverNT_RENDERER_HAS_V8 1
#elif __has_include(<v8.h>)
    #include <v8.h>
    #define CloverNT_RENDERER_HAS_V8 1
#else
    #define CloverNT_RENDERER_HAS_V8 0
namespace v8 {
class Isolate;
class Context;
class Object;
class Value;
template <class T>
class Local;
template <class T>
class FunctionCallbackInfo;
} // namespace v8
#endif

namespace CloverNT::Renderer {

class RendererPlugin;

namespace Detail {
    struct ContextViewState;
} // namespace Detail

class CloverNT_API ContextView final {
public:
    explicit ContextView(std::shared_ptr<Detail::ContextViewState> state) noexcept;
    ~ContextView();

    ContextView(const ContextView&)            = delete;
    ContextView& operator=(const ContextView&) = delete;
    ContextView(ContextView&&) noexcept;
    auto operator=(ContextView&&) noexcept -> ContextView&;

    [[nodiscard]] auto id() const noexcept -> std::uint64_t;
    [[nodiscard]] auto origin() const noexcept -> std::string_view;
    [[nodiscard]] auto url() const noexcept -> std::string_view;
    [[nodiscard]] bool isMainWorld() const noexcept;
    [[nodiscard]] auto isolate() const noexcept -> v8::Isolate*;

#if CloverNT_RENDERER_HAS_V8
    [[nodiscard]] auto context() const noexcept -> v8::Local<v8::Context>;
    [[nodiscard]] auto global() const noexcept -> v8::Local<v8::Object>;
    [[nodiscard]] auto evalScriptV8(std::string_view source, std::string_view scriptName = {}) const
            -> Expected<v8::Local<v8::Value>>;
#endif

    [[nodiscard]] auto evalScript(std::string_view source, std::string_view scriptName = {}) const
            -> Expected<Reflect::BridgeValue>;

    [[nodiscard]] bool postTask(std::function<void()> task) const;

    void retain(std::function<void()> cleanup) const;

    template <class HandleT>
        requires(!std::invocable<HandleT>) && std::movable<std::remove_cvref_t<HandleT>>
    void retain(HandleT&& handle) const {
        auto holder = std::make_shared<std::remove_cvref_t<HandleT>>(std::forward<HandleT>(handle));
        retain([kept = std::move(holder)]() mutable { kept.reset(); });
    }

private:
    std::shared_ptr<Detail::ContextViewState> mState;
};

} // namespace CloverNT::Renderer
