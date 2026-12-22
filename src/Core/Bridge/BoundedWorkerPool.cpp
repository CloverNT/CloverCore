#include <CloverNT/API/Logger.hpp>
#include <CloverNT/Core/Bridge/BoundedWorkerPool.hpp>
#include <CloverNT/Core/Utils/CoreLogger.hpp>
#include <CloverNT/Core/Utils/System.hpp>

#include <algorithm>
#include <exception>
#include <memory>
#include <mutex>
#include <thread>
#include <utility>
#include <vector>

namespace CloverNT::Core::Subsystems {

void BoundedWorkerPool::start() {
    std::lock_guard lifecycleLock(mLifecycleMutex);
    if (!mPool) {
        mPool = std::make_shared<State>();
    }
    std::lock_guard poolLock(mPool->mutex);
    if (mPool->running) {
        return;
    }
    mPool->running       = true;
    const unsigned hc    = std::thread::hardware_concurrency();
    const unsigned count = std::clamp(hc > 0 ? hc / 2 : 2u, 2u, 8u);
    mWorkers.reserve(count);
    for (unsigned i = 0; i < count; ++i) {
        mWorkers.emplace_back([pool = mPool] { workerLoop(pool); });
    }
}

void BoundedWorkerPool::stop() noexcept {
    std::shared_ptr<State>   pool;
    std::vector<std::thread> workers;
    const bool               shuttingDown = Utils::System::IsProcessShuttingDown();
    {
        std::lock_guard lifecycleLock(mLifecycleMutex);
        pool    = mPool;
        workers = std::move(mWorkers);
        if (shuttingDown) {
            mPool = std::make_shared<State>();
        }
    }
    if (!pool) {
        return;
    }

    if (shuttingDown) {
        if (const std::unique_lock poolLock(pool->mutex, std::try_to_lock); poolLock.owns_lock()) {
            pool->running = false;
            pool->tasks.clear();
        }
        for (auto& worker: workers) {
            if (worker.joinable()) {
                worker.detach();
            }
        }
        return;
    }

    {
        std::lock_guard poolLock(pool->mutex);
        if (!pool->running && workers.empty()) {
            return;
        }
        pool->running = false;
    }
    pool->cv.notify_all();
    const auto selfId = std::this_thread::get_id();
    for (auto& worker: workers) {
        if (!worker.joinable()) {
            continue;
        }
        if (worker.get_id() == selfId) {
            worker.detach();
        } else {
            worker.join();
        }
    }
    std::lock_guard poolLock(pool->mutex);
    pool->tasks.clear();
}

bool BoundedWorkerPool::post(std::function<void()> task) {
    if (!task) {
        return false;
    }
    std::shared_ptr<State> pool;
    {
        std::lock_guard lifecycleLock(mLifecycleMutex);
        pool = mPool;
    }
    if (!pool) {
        return false;
    }
    {
        std::lock_guard poolLock(pool->mutex);
        if (!pool->running || pool->tasks.size() >= kMaxWorkerQueueTasks) {
            return false;
        }
        pool->tasks.push_back(std::move(task));
    }
    pool->cv.notify_one();
    return true;
}

void BoundedWorkerPool::workerLoop(std::shared_ptr<State> pool) {
    if (!pool) {
        return;
    }
    for (;;) {
        std::function<void()> task;
        {
            std::unique_lock lock(pool->mutex);
            pool->cv.wait(lock, [&pool] { return !pool->running || !pool->tasks.empty(); });
            if (pool->tasks.empty()) {
                if (!pool->running) {
                    return;
                }
                continue;
            }
            task = std::move(pool->tasks.front());
            pool->tasks.pop_front();
        }
        try {
            if (task) {
                task();
            }
        } catch (const std::exception& ex) {
            CoreLogger().error("Unhandled exception in Bridge worker task: {}", ex.what());
        } catch (...) {
            CoreLogger().error("Unhandled unknown exception in Bridge worker task");
        }
    }
}

} // namespace CloverNT::Core::Subsystems
