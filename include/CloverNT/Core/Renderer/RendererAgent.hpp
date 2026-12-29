#pragma once

#include <CloverNT/API/Macros.hpp>

#include <memory>

namespace CloverNT::Core::Renderer {

class RendererAgent final {
public:
    static auto Instance() -> RendererAgent&;
    static void StopIfStarted(UnloadReason reason = UnloadReason::DynamicUnload) noexcept;

    [[nodiscard]] static bool IsRendererProcess() noexcept;
    [[nodiscard]] static bool IsZygoteProcess() noexcept;
    [[nodiscard]] static bool ShouldActivateInCurrentProcess() noexcept;

    void start();
    void stop(UnloadReason reason = UnloadReason::DynamicUnload) noexcept;

private:
    RendererAgent();
    ~RendererAgent();

    struct Impl;
    std::unique_ptr<Impl> mImpl;
};

} // namespace CloverNT::Core::Renderer
