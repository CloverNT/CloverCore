#pragma once

#include <condition_variable>
#include <cstddef>
#include <mutex>
#include <thread>

namespace CloverNT::Core::Storage {

class ThreadOwnerGate final {
public:
    class ScopedLock final {
    public:
        explicit ScopedLock(ThreadOwnerGate& gate) : mGate(&gate) {
            mGate->lock();
        }
        ScopedLock(const ScopedLock&)            = delete;
        ScopedLock& operator=(const ScopedLock&) = delete;
        ~ScopedLock() {
            if (mGate != nullptr) {
                mGate->unlock();
            }
        }

    private:
        ThreadOwnerGate* mGate{};
    };

    ThreadOwnerGate()                                  = default;
    ThreadOwnerGate(const ThreadOwnerGate&)            = delete;
    ThreadOwnerGate& operator=(const ThreadOwnerGate&) = delete;

    void lock() {
        const auto       tid = std::this_thread::get_id();
        std::unique_lock lk(mMutex);
        mCv.wait(lk, [&] { return mDepth == 0 || mOwner == tid; });
        mOwner = tid;
        ++mDepth;
    }

    void unlock() noexcept {
        std::unique_lock lk(mMutex);
        if (mDepth > 0) {
            --mDepth;
            if (mDepth == 0) {
                mOwner = std::thread::id{};
                lk.unlock();
                mCv.notify_one();
            }
        }
    }

private:
    std::mutex              mMutex;
    std::condition_variable mCv;
    std::thread::id         mOwner{};
    std::size_t             mDepth{0};
};

} // namespace CloverNT::Core::Storage
