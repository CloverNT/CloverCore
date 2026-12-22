#include <CloverNT/Core/Utils/IoPool.hpp>

#include <algorithm>

namespace CloverNT::Core::Utils {

IoPool::IoPool(const std::size_t workerCount) : mTargetWorkers(std::max<std::size_t>(1, workerCount)) {}

IoPool::~IoPool() noexcept {
    shutdown();
}

bool IoPool::post(std::function<void()> task) {
    if (!task) {
        return false;
    }
    std::lock_guard lock(mMutex);
    if (mStopping) {
        return false;
    }
    if (mWorkers.size() < mTargetWorkers && (mWorkers.empty() || !mQueue.empty())) {
        mWorkers.emplace_back([this] { workerLoop(); });
    }
    mQueue.push_back(std::move(task));
    mCv.notify_one();
    return true;
}

void IoPool::shutdown() noexcept {
    std::vector<std::thread> workers;
    {
        std::lock_guard lock(mMutex);
        if (mStopping && mWorkers.empty()) {
            return;
        }
        mStopping = true;
        mQueue.clear();
        workers = std::move(mWorkers);
    }
    mCv.notify_all();
    for (auto& w: workers) {
        if (w.joinable()) {
            if (w.get_id() == std::this_thread::get_id()) {
                w.detach();
            } else {
                w.join();
            }
        }
    }
}

void IoPool::workerLoop() {
    for (;;) {
        std::function<void()> task;
        {
            std::unique_lock lock(mMutex);
            mCv.wait(lock, [this] { return mStopping || !mQueue.empty(); });
            if (mStopping && mQueue.empty()) {
                return;
            }
            task = std::move(mQueue.front());
            mQueue.pop_front();
        }
        try {
            if (task) {
                task();
            }
        } catch (...) {}
    }
}

} // namespace CloverNT::Core::Utils
