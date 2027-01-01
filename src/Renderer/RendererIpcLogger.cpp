#include <CloverNT/Core/Renderer/RendererIpcLogger.hpp>

#include <cstdlib>
#include <iostream>
#include <mutex>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#if defined(CloverNT_SYSTEM_WINDOWS)
    #ifndef WIN32_LEAN_AND_MEAN
        #define WIN32_LEAN_AND_MEAN
    #endif
    #ifndef NOMINMAX
        #define NOMINMAX
    #endif
    #include <Windows.h>
#endif

namespace CloverNT::Core::Renderer {
namespace {

    [[nodiscard]] bool IsStdioLogEnabled() noexcept {
#if defined(CloverNT_SYSTEM_WINDOWS)
        char buf[8]{};
        if (GetEnvironmentVariableA("CLOVERNT_RENDERER_STDIO_LOG", buf, sizeof(buf)) > 0) {
            return buf[0] == '1';
        }
        return false;
#else
        const char* val = std::getenv("CLOVERNT_RENDERER_STDIO_LOG");
        return val != nullptr && val[0] == '1';
#endif
    }

} // namespace

RendererIpcLogConsumer::RendererIpcLogConsumer(BridgeIpc::NativeBridgeClient* const client) noexcept
    : mClient(client), mStdioFallback(IsStdioLogEnabled()) {}

void RendererIpcLogConsumer::setClient(BridgeIpc::NativeBridgeClient* const client) noexcept {
    std::lock_guard lock(mMutex);
    mClient = client;
}

void RendererIpcLogConsumer::consume(LogMessage const&      message,
                                     const std::string_view plainLine,
                                     const std::string_view) {
    BridgeIpc::NativeBridgeClient* clientSnapshot = nullptr;
    bool                           stdioFallback  = false;
    {
        std::lock_guard lock(mMutex);
        clientSnapshot = mClient;
        stdioFallback  = mStdioFallback;
    }

    if (stdioFallback && !plainLine.empty()) {
        std::cerr << plainLine << '\n';
        std::cerr.flush();
    }

    const std::string_view title =
            message.title.empty() ? std::string_view{"Renderer"} : std::string_view{message.title};
    if (clientSnapshot != nullptr && clientSnapshot->sendLog(message.level, title, message.text)) {
        return;
    }

    std::lock_guard lock(mMutex);
    if (mBuffer.size() >= kMaxBufferedEntries) {
        mBuffer.pop_front();
    }
    mBuffer.push_back(BufferedEntry{
            .level = message.level,
            .title = std::string(title),
            .text  = message.text,
    });
}

void RendererIpcLogConsumer::flush() {
    flushBuffered();
}

void RendererIpcLogConsumer::flushBuffered() {
    std::vector<BufferedEntry>     pending;
    BridgeIpc::NativeBridgeClient* clientSnapshot = nullptr;
    {
        std::lock_guard lock(mMutex);
        clientSnapshot = mClient;
        if (clientSnapshot == nullptr || !clientSnapshot->isConnected() || mBuffer.empty()) {
            return;
        }
        pending.assign(std::make_move_iterator(mBuffer.begin()), std::make_move_iterator(mBuffer.end()));
        mBuffer.clear();
    }

    for (std::size_t i = 0; i < pending.size(); ++i) {
        if (!clientSnapshot->sendLog(pending[i].level, pending[i].title, pending[i].text)) {
            std::lock_guard lock(mMutex);
            for (std::size_t j = pending.size(); j > i; --j) {
                if (mBuffer.size() >= kMaxBufferedEntries) {
                    break;
                }
                mBuffer.push_front(std::move(pending[j - 1]));
            }
            break;
        }
    }
}

} // namespace CloverNT::Core::Renderer
