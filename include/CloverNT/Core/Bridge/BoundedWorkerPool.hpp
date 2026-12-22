#pragma once

#include <condition_variable>
#include <cstddef>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

namespace CloverNT::Core::Subsystems {

class BoundedWorkerPool final {
public:
    static constexpr std::size_t kMaxWorkerQueueTasks = 16384;

    BoundedWorkerPool()                                    = default;
    ~BoundedWorkerPool() noexcept                          { stop(); }
    BoundedWorkerPool(const BoundedWorkerPool&)            = delete;
    BoundedWorkerPool& operator=(const BoundedWorkerPool&) = delete;

    void               start();
    void               stop() noexcept;
    [[nodiscard]] bool post(std::function<void()> task);

private:
    struct State {
        std::mutex                        mutex;
        std::condition_variable           cv;
        std::deque<std::function<void()>> tasks;
        bool                              running{false};
    };

    static void workerLoop(std::shared_ptr<State> pool);

    std::mutex               mLifecycleMutex;
    std::shared_ptr<State>   mPool;
    std::vector<std::thread> mWorkers;
};

} // namespace CloverNT::Core::Subsystems
