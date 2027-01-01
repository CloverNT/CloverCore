#pragma once

#include <CloverNT/API/Logger.hpp>
#include <CloverNT/Core/Bridge/NativeBridgeIpc.hpp>

#include <cstddef>
#include <deque>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>

namespace CloverNT::Core::Renderer {

class CloverNT_API RendererIpcLogConsumer final : public LogConsumer {
public:
    static constexpr std::size_t kMaxBufferedEntries = 128;

    explicit RendererIpcLogConsumer(BridgeIpc::NativeBridgeClient* client) noexcept;

    void setClient(BridgeIpc::NativeBridgeClient* client) noexcept;
    void consume(LogMessage const& message, std::string_view plainLine, std::string_view coloredLine) override;
    void flush() override;
    void flushBuffered();

private:
    struct BufferedEntry {
        LogLevel    level{LogLevel::Info};
        std::string title;
        std::string text;
    };

    mutable std::mutex             mMutex;
    BridgeIpc::NativeBridgeClient* mClient{nullptr};
    std::deque<BufferedEntry>      mBuffer;
    bool                           mStdioFallback{false};
};

} // namespace CloverNT::Core::Renderer
