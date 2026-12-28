#pragma once

#include <CloverNT/Core/Bridge/NativeBridgeIpc.hpp>

#include <memory>
#include <string_view>

#if defined(CloverNT_HEADLESS_MODE)
    #include <v8-platform.h>
    #include <v8.h>
#else
    #include <QQNT/v8-platform.h>
    #include <QQNT/v8.h>
#endif

namespace CloverNT::Core::Renderer {

[[nodiscard]] auto CreateNativeBridgeV8Object(v8::Isolate*                    isolate,
                                              v8::Local<v8::Context>          context,
                                              BridgeIpc::NativeBridgeClient*  client,
                                              std::shared_ptr<v8::TaskRunner> taskRunner = {})
        -> v8::MaybeLocal<v8::Object>;

class RendererAgent final {
public:
    static auto Instance() -> RendererAgent&;

    [[nodiscard]] static bool IsRendererProcess() noexcept;

    void start();
    void stop() noexcept;

private:
    RendererAgent();
    ~RendererAgent();

    struct Impl;
    std::unique_ptr<Impl> mImpl;
};

} // namespace CloverNT::Core::Renderer
