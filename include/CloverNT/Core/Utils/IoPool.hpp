#pragma once

#include <CloverNT/API/Expected.hpp>
#include <CloverNT/API/Future.hpp>

#include <condition_variable>
#include <cstddef>
#include <deque>
#include <exception>
#include <functional>
#include <mutex>
#include <thread>
#include <type_traits>
#include <utility>
#include <vector>

namespace CloverNT::Core::Utils {

namespace Detail {
    template <class T>
    inline constexpr bool kIsExpected = false;
    template <class V, class E>
    inline constexpr bool kIsExpected<std::expected<V, E>> = true;
} // namespace Detail

class IoPool {
public:
    explicit IoPool(std::size_t workerCount = 4);
    ~IoPool() noexcept;

    IoPool(const IoPool&)            = delete;
    IoPool& operator=(const IoPool&) = delete;

    [[nodiscard]] bool post(std::function<void()> task);
    void               shutdown() noexcept;

    template <class Fn>
    [[nodiscard]] auto submit(Fn&& fn) {
        using RawRet = std::invoke_result_t<Fn>;
        if constexpr (Detail::kIsExpected<RawRet>) {
            using ValueT = typename RawRet::value_type;
            Async::Promise<ValueT> p;
            auto                   fut    = p.future();
            const bool             posted = post([p, fn = std::forward<Fn>(fn)]() mutable {
                try {
                    auto res = fn();
                    if (!res) {
                        p.reject(std::move(res).error());
                    } else if constexpr (std::is_void_v<ValueT>) {
                        p.resolve();
                    } else {
                        p.resolve(std::move(*res));
                    }
                } catch (const ErrorException& ex) {
                    p.reject(ex.error());
                } catch (const std::exception& ex) {
                    p.reject(MakeError(ErrorCategory::General, CommonErrorCode::OperationFailed, ex.what()));
                } catch (...) {
                    p.reject(MakeError(
                            ErrorCategory::General, CommonErrorCode::OperationFailed, "background task faulted"));
                }
            });
            if (!posted) {
                p.reject(MakeError(ErrorCategory::System, CommonErrorCode::InvalidState, "IoPool is stopped"));
            }
            return fut;
        } else {
            Async::Promise<RawRet> p;
            auto                   fut    = p.future();
            const bool             posted = post([p, fn = std::forward<Fn>(fn)]() mutable {
                try {
                    if constexpr (std::is_void_v<RawRet>) {
                        fn();
                        p.resolve();
                    } else {
                        p.resolve(fn());
                    }
                } catch (const ErrorException& ex) {
                    p.reject(ex.error());
                } catch (const std::exception& ex) {
                    p.reject(MakeError(ErrorCategory::General, CommonErrorCode::OperationFailed, ex.what()));
                } catch (...) {
                    p.reject(MakeError(
                            ErrorCategory::General, CommonErrorCode::OperationFailed, "background task faulted"));
                }
            });
            if (!posted) {
                p.reject(MakeError(ErrorCategory::System, CommonErrorCode::InvalidState, "IoPool is stopped"));
            }
            return fut;
        }
    }

private:
    void workerLoop();

    std::size_t                       mTargetWorkers{4};
    std::mutex                        mMutex;
    std::condition_variable           mCv;
    std::deque<std::function<void()>> mQueue;
    std::vector<std::thread>          mWorkers;
    bool                              mStopping{false};
};

} // namespace CloverNT::Core::Utils
