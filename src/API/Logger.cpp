#include <CloverNT/API/HostEnv.hpp>
#include <CloverNT/API/Logger.hpp>
#include <CloverNT/Core/Utils/System.hpp>
#include <CloverNT/Runtime/Kernel.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <deque>
#include <format>
#include <fstream>
#include <functional>
#include <ios>
#include <iostream>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#if defined(_WIN32)
    #include <windows.h>
#else
    #include <dlfcn.h>
#endif

namespace CloverNT {
namespace {
    using ConsoleEmitFn = void(CloverNT_KERNEL_CALL*)(const char*);

    ConsoleEmitFn consoleEmit() {
        static const ConsoleEmitFn fn = []() -> ConsoleEmitFn {
#if defined(_WIN32)
            if (HMODULE kernel = ::GetModuleHandleW(L"CloverLoader.dll")) {
                if (auto* const f = ::GetProcAddress(kernel, "CloverConsoleEmit")) {
                    return reinterpret_cast<ConsoleEmitFn>(reinterpret_cast<void*>(f));
                }
            }
            if (HMODULE hostExe = ::GetModuleHandleW(nullptr)) {
                if (auto* const f = ::GetProcAddress(hostExe, "CloverConsoleEmit")) {
                    return reinterpret_cast<ConsoleEmitFn>(reinterpret_cast<void*>(f));
                }
            }
            return nullptr;
#else
            if (void* global = dlopen(nullptr, RTLD_NOW)) {
                auto* const f = reinterpret_cast<ConsoleEmitFn>(dlsym(global, "CloverConsoleEmit"));
                dlclose(global);
                return f;
            }
            return nullptr;
#endif
        }();
        return fn;
    }

    std::string formatPlain(const LogMessage& message) {
        const auto time = LogProtocol::formatTimestamp(message.time);
        const auto name = LogProtocol::levelName(message.level);
        if (message.title.empty()) {
            return std::format("[{} {}] {}", time, name, message.text);
        }
        return std::format("[{} {}] [{}] {}", time, name, message.title, message.text);
    }

    std::string formatColored(const LogMessage& message, const bool colorEnabled) {
        if (!colorEnabled) {
            return formatPlain(message);
        }
        const auto time  = LogProtocol::formatTimestamp(message.time);
        const auto name  = LogProtocol::levelName(message.level);
        const auto color = LogProtocol::levelColor(message.level);
        if (message.title.empty()) {
            return std::format("{}[{} {}]{} {}", color, time, name, LogProtocol::ColorReset, message.text);
        }
        return std::format(
                "{}[{} {}]{} [{}] {}", color, time, name, LogProtocol::ColorReset, message.title, message.text);
    }

    class ConsoleConsumer final : public LogConsumer {
    public:
        void consume(LogMessage const& message, const std::string_view, const std::string_view coloredLine) override {
            if (Host::isHeadless()) {
                using LogWriteFn = void(CloverNT_KERNEL_CALL*)(CloverLogLevel, const char*, const char*);
                static const auto hostLogWrite =
                        reinterpret_cast<LogWriteFn>(Host::resolveHostSymbol("CloverLogWrite"));
                if (hostLogWrite != nullptr) {
                    const auto mapped = static_cast<CloverLogLevel>(static_cast<int>(message.level) + 1);
                    const auto cat    = message.title.empty() ? "CloverCore" : message.title.c_str();
                    hostLogWrite(mapped, cat, message.text.c_str());
                    return;
                }
            } else if (const auto emit = consoleEmit()) {
                auto line = LogProtocol::encode(message.level, message.title, message.text);
                line.push_back('\n');
                emit(line.c_str());
                return;
            }
            if (Core::Utils::System::isProcessShuttingDown()) {
                std::unique_lock lock(mMutex, std::try_to_lock);
                if (lock.owns_lock()) {
                    std::cout << coloredLine << '\n';
                    std::cout.flush();
                }
                return;
            }
            std::lock_guard lock(mMutex);
            std::cout << coloredLine << std::endl;
        }

        void flush() override {
            if (Core::Utils::System::isProcessShuttingDown()) {
                std::unique_lock lock(mMutex, std::try_to_lock);
                if (lock.owns_lock()) {
                    std::cout.flush();
                }
                return;
            }
            std::lock_guard lock(mMutex);
            std::cout.flush();
        }

    private:
        std::mutex mMutex;
    };

    std::shared_ptr<LogConsumer> sharedConsoleConsumer() {
        static const std::shared_ptr<LogConsumer> consumer = std::make_shared<ConsoleConsumer>();
        return consumer;
    }

    class FileConsumer final : public LogConsumer {
    public:
        explicit FileConsumer(const std::string_view path) : mFile(std::string(path), std::ios::app) {}

        [[nodiscard]] bool isOpen() const noexcept {
            return mFile.is_open();
        }

        void consume(LogMessage const&, const std::string_view plainLine, const std::string_view) override {
            std::lock_guard lock(mMutex);
            mFile << plainLine << '\n';
            mFile.flush();
        }

        void flush() override {
            std::lock_guard lock(mMutex);
            mFile.flush();
        }

    private:
        std::mutex    mMutex;
        std::ofstream mFile;
    };

    struct DispatchItem {
        LogMessage                                message;
        std::string                               plainLine;
        std::string                               coloredLine;
        std::vector<std::shared_ptr<LogConsumer>> consumers;
    };

    class LogDispatcher {
    public:
        LogDispatcher() : mState(std::make_shared<State>()), mWorker([state = mState] { run(state); }) {}

        ~LogDispatcher() {
            if (Core::Utils::System::isProcessShuttingDown()) {
                if (std::unique_lock lock(mState->mutex, std::try_to_lock); lock.owns_lock()) {
                    mState->stopping = true;
                }
                if (mWorker.joinable()) {
                    mWorker.detach();
                }
                return;
            }
            {
                std::lock_guard lock(mState->mutex);
                mState->stopping = true;
            }
            mState->wake.notify_all();
            if (mWorker.joinable()) {
#ifdef CloverNT_SYSTEM_WINDOWS
                {
                    std::unique_lock lock(mState->mutex);
                    (void) mState->done.wait_for(
                            lock, std::chrono::milliseconds(200), [this] { return mState->exited; });
                }
                mWorker.detach();
#else
                mWorker.join();
#endif
            }
        }

        void enqueue(DispatchItem item) const {
            if (Core::Utils::System::isProcessShuttingDown()) {
                dispatchItem(item);
                return;
            }
            bool runInline = false;
            {
                std::lock_guard lock(mState->mutex);
                if (mState->stopping) {
                    runInline = true;
                } else {
                    mState->queue.emplace_back(std::move(item));
                }
            }
            if (runInline) {
                dispatchItem(item);
                return;
            }
            mState->wake.notify_one();
        }

        [[nodiscard]] bool flush() const {
            if (Core::Utils::System::isProcessShuttingDown()) {
                std::deque<DispatchItem> pending;
                if (const std::unique_lock lock(mState->mutex, std::try_to_lock); lock.owns_lock()) {
                    pending = std::move(mState->queue);
                }
                for (const auto& item: pending) {
                    dispatchItem(item);
                }
                return true;
            }
            std::unique_lock lock(mState->mutex);
            if (mState->workerThreadId == std::this_thread::get_id()) {
                return false;
            }
            mState->idle.wait(lock,
                              [this] { return mState->exited || (mState->queue.empty() && mState->active == 0); });
            return true;
        }

    private:
        struct State {
            std::mutex               mutex;
            std::condition_variable  wake;
            std::condition_variable  idle;
            std::condition_variable  done;
            std::deque<DispatchItem> queue;
            std::thread::id          workerThreadId{};
            std::size_t              active{};
            bool                     stopping{};
            bool                     exited{};
        };

        static void dispatchItem(const DispatchItem& item) {
            for (const auto& consumer: item.consumers) {
                if (!consumer) {
                    continue;
                }
                try {
                    consumer->consume(item.message, item.plainLine, item.coloredLine);
                } catch (...) {}
            }
        }

        static void run(const std::shared_ptr<State>& state) {
            {
                std::lock_guard lock(state->mutex);
                state->workerThreadId = std::this_thread::get_id();
            }
            for (;;) {
                DispatchItem item;
                {
                    std::unique_lock lock(state->mutex);
                    state->wake.wait(lock, [&state] { return state->stopping || !state->queue.empty(); });
                    if (state->stopping && state->queue.empty()) {
                        state->exited = true;
                        state->idle.notify_all();
                        state->done.notify_all();
                        break;
                    }
                    item = std::move(state->queue.front());
                    state->queue.pop_front();
                    ++state->active;
                }

                dispatchItem(item);

                {
                    std::lock_guard lock(state->mutex);
                    --state->active;
                    if (state->queue.empty() && state->active == 0) {
                        state->idle.notify_all();
                    }
                }
            }
        }

        std::shared_ptr<State> mState;
        std::thread            mWorker;
    };

    LogDispatcher& dispatcher() {
        static LogDispatcher instance;
        return instance;
    }

} // namespace

LogConsumer::~LogConsumer() = default;

void LogConsumer::flush() {}

Logger::Logger(const std::string_view title) : mTitle(title) {
#ifdef CloverNT_DEBUG
    mMinLevel = LogLevel::Debug;
#else
    if (Host::isHeadless()) {
        mMinLevel = LogLevel::Debug;
    }
#endif
    (void) dispatcher();
    setOutputConsole(true);
}

Logger::~Logger() = default;

std::string Logger::title() const {
    std::lock_guard lock(mMutex);
    return mTitle;
}

LogLevel Logger::minLevel() const noexcept {
    return mMinLevel.load(std::memory_order_relaxed);
}

bool Logger::shouldLog(LogLevel level) const noexcept {
    return static_cast<int>(level) >= static_cast<int>(mMinLevel.load(std::memory_order_relaxed));
}

void Logger::setTitle(const std::string_view title) {
    std::lock_guard lock(mMutex);
    mTitle = title;
}

void Logger::setMinLevel(const LogLevel level) noexcept {
    mMinLevel.store(level, std::memory_order_relaxed);
}

void Logger::setOutputConsole(const bool enabled) {
    std::lock_guard lock(mMutex);
    if (enabled) {
        if (mConsoleConsumerId == 0) {
            mConsoleConsumerId = addConsumerLocked(sharedConsoleConsumer());
        }
    } else if (mConsoleConsumerId != 0) {
        removeConsumerLocked(mConsoleConsumerId);
        mConsoleConsumerId = 0;
    }
}

void Logger::setOutputColor(const bool enabled) noexcept {
    std::lock_guard lock(mMutex);
    mOutputColor = enabled;
}

auto Logger::setLogFile(std::string_view filePath) -> Expected<void> {
    std::lock_guard lock(mMutex);
    if (mFileConsumerId != 0) {
        removeConsumerLocked(mFileConsumerId);
        mFileConsumerId = 0;
    }
    if (!filePath.empty()) {
        auto consumer = std::make_shared<FileConsumer>(filePath);
        if (!consumer->isOpen()) {
            return unexpected(ErrorCategory::Logger,
                              CommonErrorCode::OperationFailed,
                              "Failed to open log file: '" + std::string(filePath) + "'.");
        }
        mFileConsumerId = addConsumerLocked(std::move(consumer));
    }
    return {};
}

auto Logger::addConsumer(std::shared_ptr<LogConsumer> consumer) -> Expected<LogConsumerId> {
    std::lock_guard lock(mMutex);
    const auto      id = addConsumerLocked(std::move(consumer));
    if (id == 0) {
        return unexpected(ErrorCategory::Logger, CommonErrorCode::InvalidArgument, "Log consumer is null");
    }
    return id;
}

auto Logger::removeConsumer(const LogConsumerId id) -> Expected<void> {
    std::lock_guard lock(mMutex);
    const auto      oldSize = mConsumers.size();
    removeConsumerLocked(id);
    if (mConsoleConsumerId == id) {
        mConsoleConsumerId = 0;
    }
    if (mFileConsumerId == id) {
        mFileConsumerId = 0;
    }
    if (mConsumers.size() == oldSize) {
        return unexpected(ErrorCategory::Logger, CommonErrorCode::NotFound, "Log consumer was not found");
    }
    return {};
}

void Logger::clearConsumers() {
    std::lock_guard lock(mMutex);
    mConsumers.clear();
    mConsoleConsumerId = 0;
    mFileConsumerId    = 0;
}

std::vector<std::shared_ptr<LogConsumer>> Logger::consumers() const {
    std::lock_guard                           lock(mMutex);
    std::vector<std::shared_ptr<LogConsumer>> result;
    result.reserve(mConsumers.size());
    for (const auto& [id, consumer]: mConsumers) {
        result.emplace_back(consumer);
    }
    return result;
}

void Logger::flush() const {
    if (!dispatcher().flush()) {
        return;
    }
    for (auto& consumer: consumers()) {
        if (consumer) {
            consumer->flush();
        }
    }
}

void Logger::flushAll() {
    (void) dispatcher().flush();
}

void Logger::logString(LogLevel level, std::string message) const noexcept {
    try {
        if (!shouldLog(level)) {
            return;
        }

        std::vector<std::shared_ptr<LogConsumer>> consumerSnapshot;
        std::string                               titleSnapshot;
        bool                                      colorSnapshot{};
        {
            std::lock_guard lock(mMutex);
            titleSnapshot = mTitle;
            colorSnapshot = mOutputColor;
            consumerSnapshot.reserve(mConsumers.size());
            for (const auto& [id, consumer]: mConsumers) {
                if (consumer) {
                    consumerSnapshot.emplace_back(consumer);
                }
            }
        }

        LogMessage logMessage{
                .level = level,
                .title = std::move(titleSnapshot),
                .text  = std::move(message),
                .time  = Utils::System::GetCurrentTimeWithMs(),
        };
        LoggerRegistry::getInstance().recordAndAppendGlobalConsumers(logMessage, consumerSnapshot);

        if (consumerSnapshot.empty()) {
            return;
        }

        auto plainLine   = formatPlain(logMessage);
        auto coloredLine = formatColored(logMessage, colorSnapshot);

        dispatcher().enqueue(DispatchItem{
                .message     = std::move(logMessage),
                .plainLine   = std::move(plainLine),
                .coloredLine = std::move(coloredLine),
                .consumers   = std::move(consumerSnapshot),
        });
    } catch (...) {}
}

LogConsumerId Logger::addConsumerLocked(std::shared_ptr<LogConsumer> consumer) {
    if (!consumer) {
        return 0;
    }
    const auto id = mNextConsumerId++;
    mConsumers.emplace_back(ConsumerEntry{.id = id, .consumer = std::move(consumer)});
    return id;
}

void Logger::removeConsumerLocked(LogConsumerId id) {
    std::erase_if(mConsumers, [id](ConsumerEntry const& entry) { return entry.id == id; });
}

class LoggerRegistry::Impl {
public:
    static constexpr std::size_t kMaxRecentLogs = 500;

    struct GlobalConsumerEntry {
        LogConsumerId                id{};
        std::shared_ptr<LogConsumer> consumer;
    };

    mutable std::mutex                                        mutex;
    std::map<std::string, std::weak_ptr<Logger>, std::less<>> loggers;
    mutable std::mutex                                        globalMutex;
    LogConsumerId                                             nextGlobalConsumerId{1};
    std::vector<GlobalConsumerEntry>                          globalConsumers;
    std::uint64_t                                             nextSeq{1};
    std::deque<LogRecord>                                     recent;
};

LoggerRegistry::LoggerRegistry() : mImpl(std::make_unique<Impl>()) {}

LoggerRegistry::~LoggerRegistry() = default;

LoggerRegistry& LoggerRegistry::getInstance() {
    static LoggerRegistry instance;
    return instance;
}

std::shared_ptr<Logger> LoggerRegistry::getOrCreate(const std::string_view title) const {
    std::lock_guard lock(mImpl->mutex);
    auto&           weak   = mImpl->loggers[std::string(title)];
    auto            shared = weak.lock();
    if (!shared) {
        shared = std::make_shared<Logger>(title);
        weak   = shared;
    }
    return shared;
}

std::shared_ptr<Logger> LoggerRegistry::tryGet(const std::string_view title) const {
    std::lock_guard lock(mImpl->mutex);
    const auto      it = mImpl->loggers.find(title);
    return it == mImpl->loggers.end() ? nullptr : it->second.lock();
}

bool LoggerRegistry::erase(const std::string_view title) const {
    std::lock_guard lock(mImpl->mutex);
    return mImpl->loggers.erase(std::string(title)) != 0;
}

std::vector<std::shared_ptr<Logger>> LoggerRegistry::loggers() const {
    std::lock_guard                      lock(mImpl->mutex);
    std::vector<std::shared_ptr<Logger>> result;
    for (auto it = mImpl->loggers.begin(); it != mImpl->loggers.end();) {
        if (auto logger = it->second.lock()) {
            result.emplace_back(std::move(logger));
            ++it;
        } else {
            it = mImpl->loggers.erase(it);
        }
    }
    return result;
}

auto LoggerRegistry::addGlobalConsumer(std::shared_ptr<LogConsumer> consumer) const -> Expected<LogConsumerId> {
    if (!consumer) {
        return unexpected(ErrorCategory::Logger, CommonErrorCode::InvalidArgument, "Log consumer is null");
    }
    std::lock_guard lock(mImpl->globalMutex);
    const auto      id = mImpl->nextGlobalConsumerId++;
    mImpl->globalConsumers.push_back(Impl::GlobalConsumerEntry{.id = id, .consumer = std::move(consumer)});
    return id;
}

auto LoggerRegistry::removeGlobalConsumer(const LogConsumerId id) const -> Expected<void> {
    std::lock_guard lock(mImpl->globalMutex);
    const auto      oldSize = mImpl->globalConsumers.size();
    std::erase_if(mImpl->globalConsumers, [id](Impl::GlobalConsumerEntry const& entry) { return entry.id == id; });
    if (mImpl->globalConsumers.size() == oldSize) {
        return unexpected(ErrorCategory::Logger, CommonErrorCode::NotFound, "Global log consumer was not found");
    }
    return {};
}

auto LoggerRegistry::recentLogs(const std::size_t maxCount) const -> std::vector<LogRecord> {
    std::lock_guard        lock(mImpl->globalMutex);
    const std::size_t      total = mImpl->recent.size();
    const std::size_t      count = maxCount == 0 ? total : std::min(maxCount, total);
    std::vector<LogRecord> result;
    result.reserve(count);
    const auto start = mImpl->recent.begin() + static_cast<std::ptrdiff_t>(total - count);
    result.insert(result.end(), start, mImpl->recent.end());
    return result;
}

void LoggerRegistry::recordAndAppendGlobalConsumers(LogMessage const&                          message,
                                                    std::vector<std::shared_ptr<LogConsumer>>& outConsumers) const {
    const auto nowMs = std::chrono::duration_cast<std::chrono::milliseconds>(
                               std::chrono::system_clock::now().time_since_epoch())
                               .count();
    std::lock_guard lock(mImpl->globalMutex);
    mImpl->recent.push_back(LogRecord{
            .seq         = mImpl->nextSeq++,
            .timestampMs = static_cast<std::int64_t>(nowMs),
            .level       = message.level,
            .title       = message.title,
            .text        = message.text,
            .time        = message.time,
    });
    while (mImpl->recent.size() > Impl::kMaxRecentLogs) {
        mImpl->recent.pop_front();
    }
    for (const auto& entry: mImpl->globalConsumers) {
        if (entry.consumer) {
            outConsumers.emplace_back(entry.consumer);
        }
    }
}

} // namespace CloverNT
