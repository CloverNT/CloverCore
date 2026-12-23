#pragma once

#include <CloverNT/API/Expected.hpp>
#include <CloverNT/API/Future.hpp>
#include <CloverNT/Core/Platform/V8NodeHeaders.hpp>

#include <Alka/Runtime/Dispatcher.hpp>

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <span>
#include <string>
#include <string_view>
#include <type_traits>
#include <unordered_set>
#include <vector>

namespace CloverNT::Core::Nt {

[[nodiscard]] auto V8Str(v8::Isolate* isolate, std::string_view text) -> v8::Local<v8::String>;
[[nodiscard]] auto ToUtf8(v8::Isolate* isolate, v8::Local<v8::Value> val) -> std::string;
[[nodiscard]] auto ToInt64(v8::Local<v8::Context> ctx, v8::Local<v8::Value> val, std::int64_t fallback = 0)
        -> std::int64_t;
[[nodiscard]] auto ToInt32(v8::Local<v8::Context> ctx, v8::Local<v8::Value> val, std::int32_t fallback = 0)
        -> std::int32_t;
[[nodiscard]] bool ToBool(v8::Isolate* isolate, v8::Local<v8::Value> val, bool fallback = false);

[[nodiscard]] auto GetProperty(v8::Local<v8::Context> ctx, v8::Local<v8::Object> obj, std::string_view key)
        -> v8::Local<v8::Value>;
void SetProperty(v8::Local<v8::Context> ctx, v8::Local<v8::Object> obj, std::string_view key, v8::Local<v8::Value> val);
void SetPropertyStr(v8::Local<v8::Context> ctx, v8::Local<v8::Object> obj, std::string_view key, std::string_view val);
void SetPropertyInt(v8::Local<v8::Context> ctx, v8::Local<v8::Object> obj, std::string_view key, std::int64_t val);
void SetPropertyBool(v8::Local<v8::Context> ctx, v8::Local<v8::Object> obj, std::string_view key, bool val);

[[nodiscard]] auto CallMethod(v8::Local<v8::Context>          ctx,
                              v8::Local<v8::Object>           recv,
                              std::string_view                method,
                              std::span<v8::Local<v8::Value>> args = {}) -> Expected<v8::Local<v8::Value>>;

[[nodiscard]] auto CreateJsListenerProxy(v8::Isolate*           isolate,
                                         v8::Local<v8::Context> ctx,
                                         v8::Local<v8::Object>  handlers) -> v8::Local<v8::Value>;

[[nodiscard]] auto MakeV8StringArray(v8::Isolate*                 isolate,
                                     v8::Local<v8::Context>       ctx,
                                     std::span<const std::string> items) -> v8::Local<v8::Array>;
[[nodiscard]] auto MakeV8StringSet(v8::Isolate* isolate, v8::Local<v8::Context> ctx, std::span<const std::string> items)
        -> v8::Local<v8::Set>;
[[nodiscard]] auto MakeV8Uint8Array(v8::Isolate* isolate, std::span<const std::uint8_t> bytes)
        -> v8::Local<v8::Uint8Array>;
[[nodiscard]] auto ExtractV8Bytes(v8::Local<v8::Value> val) -> std::vector<std::uint8_t>;

[[nodiscard]] auto
CheckNtCallResult(v8::Isolate* isolate, v8::Local<v8::Context> ctx, v8::Local<v8::Value> val, std::string_view opName)
        -> Expected<void>;

void AttachV8PromiseContinuation(v8::Isolate*                                                      isolate,
                                 v8::Local<v8::Context>                                            ctx,
                                 v8::Local<v8::Value>                                              maybePromise,
                                 std::function<void(v8::Local<v8::Context>, v8::Local<v8::Value>)> onFulfilled,
                                 std::function<void(std::string)>                                  onRejected);

struct CachedBaseProfile {
    std::int64_t uin{};
    std::string  nickname;
    std::int32_t sex{};
    std::int32_t age{};
    std::int32_t level{};
    std::string  area;
};

[[nodiscard]] auto FormatProfileArea(std::string_view country, std::string_view province, std::string_view city)
        -> std::string;
[[nodiscard]] auto ResolveUinFromKernelSync(v8::Isolate* isolate, v8::Local<v8::Context> ctx, std::string_view uid)
        -> std::int64_t;
[[nodiscard]] auto ResolveUidFromKernelSync(v8::Isolate* isolate, v8::Local<v8::Context> ctx, std::int64_t uin)
        -> std::string;
[[nodiscard]] auto QueryCachedBaseProfileSync(v8::Isolate* isolate, v8::Local<v8::Context> ctx, std::string_view uid)
        -> std::optional<CachedBaseProfile>;

class NtSessionBridge {
public:
    NtSessionBridge() = default;
    ~NtSessionBridge() noexcept;

    NtSessionBridge(const NtSessionBridge&)            = delete;
    NtSessionBridge& operator=(const NtSessionBridge&) = delete;

    static auto instance() noexcept -> NtSessionBridge&;

    [[nodiscard]] auto startHeadless() -> Expected<void>;
    void               stopHeadless() noexcept;
    void               resetV8Handles() noexcept;

    void installDesktopObserver();
    void onWrapperExportsAvailable(v8::Isolate* isolate, v8::Local<v8::Context> context, v8::Local<v8::Object> exports);
    void onSessionInitialized(v8::Isolate* isolate, v8::Local<v8::Context> context, v8::Local<v8::Object> sessionObj);

    [[nodiscard]] bool isSessionReady() const noexcept {
        return mSessionReady.load(std::memory_order_acquire);
    }

    [[nodiscard]] bool isOnJsThread() const noexcept;
    [[nodiscard]] auto isolate() const noexcept -> v8::Isolate* {
        return mIsolate.load(std::memory_order_acquire);
    }

    [[nodiscard]] auto wrapperExports(v8::Isolate* isolate) const -> v8::Local<v8::Object>;
    [[nodiscard]] auto wrapperUtil(v8::Isolate* isolate, v8::Local<v8::Context> ctx) const -> v8::Local<v8::Object>;
    [[nodiscard]] auto engine(v8::Isolate* isolate) const -> v8::Local<v8::Object>;
    [[nodiscard]] auto loginService(v8::Isolate* isolate) const -> v8::Local<v8::Object>;
    [[nodiscard]] auto session(v8::Isolate* isolate) const -> v8::Local<v8::Object>;
    [[nodiscard]] auto gproSession(v8::Isolate* isolate) const -> v8::Local<v8::Object>;
    [[nodiscard]] auto o3Service(v8::Isolate* isolate) const -> v8::Local<v8::Object>;
    [[nodiscard]] auto getService(v8::Isolate* isolate, v8::Local<v8::Context> ctx, std::string_view getterName) const
            -> v8::Local<v8::Object>;
    [[nodiscard]] auto getEngineService(v8::Isolate*           isolate,
                                        v8::Local<v8::Context> ctx,
                                        std::string_view       getterName) const -> v8::Local<v8::Object>;
    [[nodiscard]] auto getGProService(v8::Isolate*           isolate,
                                      v8::Local<v8::Context> ctx,
                                      std::string_view       getterName) const -> v8::Local<v8::Object>;

    void reportO3Action(v8::Isolate*           isolate,
                        v8::Local<v8::Context> ctx,
                        std::string_view       action,
                        std::string_view       param = {});

    auto executeOnJsThread(std::function<void(v8::Isolate*, v8::Local<v8::Context>)> task) -> bool;

    template <class T, class Fn>
    [[nodiscard]] auto runAsync(Fn&& fn) -> Async::Future<T> {
        auto       promise = std::make_shared<Async::Promise<T>>();
        auto       future  = promise->future();
        const bool posted = executeOnJsThread([promise, fn = std::forward<Fn>(fn)](v8::Isolate*           iso,
                                                                                   v8::Local<v8::Context> ctx) mutable {
            try {
                fn(iso, ctx, *promise);
            } catch (const ErrorException& ex) {
                promise->reject(ex.error());
            } catch (const std::exception& ex) {
                promise->reject(MakeError(ErrorCategory::General, CommonErrorCode::OperationFailed, ex.what()));
            } catch (...) {
                promise->reject(MakeError(
                        ErrorCategory::General, CommonErrorCode::OperationFailed, "NT async operation faulted"));
            }
        });
        if (!posted) {
            promise->reject(
                    MakeError(ErrorCategory::Plugin, CommonErrorCode::InvalidState, "JS/NT runtime is not attached"));
        }
        return future;
    }

    template <class BuildArgsFn>
    [[nodiscard]] auto callServiceVoid(const std::string_view serviceGetter,
                                       const std::string_view methodName,
                                       BuildArgsFn&&          buildArgs) -> Async::Future<void> {
        return runAsync<void>([this,
                               svcGetter = std::string{serviceGetter},
                               method    = std::string{methodName},
                               buildArgs = std::forward<BuildArgsFn>(buildArgs)](
                                      v8::Isolate* iso, v8::Local<v8::Context> ctx, const Async::Promise<>& p) mutable {
            const auto svc = getService(iso, ctx, svcGetter);
            if (svc.IsEmpty()) {
                p.reject(MakeError(ErrorCategory::Plugin, CommonErrorCode::InvalidState, svcGetter + " unavailable"));
                return;
            }
            std::vector<v8::Local<v8::Value>> args;
            if constexpr (std::is_void_v<std::invoke_result_t<BuildArgsFn&,
                                                              v8::Isolate*,
                                                              v8::Local<v8::Context>,
                                                              std::vector<v8::Local<v8::Value>>&>>) {
                buildArgs(iso, ctx, args);
            } else {
                if (auto prep = buildArgs(iso, ctx, args); !prep) {
                    p.reject(prep.error());
                    return;
                }
            }
            auto res = CallMethod(ctx, svc, method, args);
            if (!res) {
                p.reject(res.error());
                return;
            }
            AttachV8PromiseContinuation(
                    iso,
                    ctx,
                    *res,
                    [iso, method, p](v8::Local<v8::Context> c, v8::Local<v8::Value> v) mutable {
                        if (auto ok = CheckNtCallResult(iso, c, v, method); !ok) {
                            p.reject(ok.error());
                        } else {
                            p.resolve();
                        }
                    },
                    [p](const std::string& err) mutable {
                        p.reject(MakeError(ErrorCategory::General, CommonErrorCode::OperationFailed, err));
                    });
        });
    }

    template <class T, class BuildArgsFn, class ParseFn>
    [[nodiscard]] auto callService(std::string_view serviceGetter,
                                   std::string_view methodName,
                                   BuildArgsFn&&    buildArgs,
                                   ParseFn&&        parseResult) -> Async::Future<T> {
        return runAsync<T>([this,
                            svcGetter   = std::string{serviceGetter},
                            method      = std::string{methodName},
                            buildArgs   = std::forward<BuildArgsFn>(buildArgs),
                            parseResult = std::forward<ParseFn>(parseResult)](
                                   v8::Isolate* iso, v8::Local<v8::Context> ctx, Async::Promise<T> p) mutable {
            const auto svc = getService(iso, ctx, svcGetter);
            if (svc.IsEmpty()) {
                p.reject(MakeError(ErrorCategory::Plugin, CommonErrorCode::InvalidState, svcGetter + " unavailable"));
                return;
            }
            std::vector<v8::Local<v8::Value>> args;
            if constexpr (std::is_void_v<std::invoke_result_t<BuildArgsFn&,
                                                              v8::Isolate*,
                                                              v8::Local<v8::Context>,
                                                              std::vector<v8::Local<v8::Value>>&>>) {
                buildArgs(iso, ctx, args);
            } else {
                if (auto prep = buildArgs(iso, ctx, args); !prep) {
                    p.reject(prep.error());
                    return;
                }
            }
            auto res = CallMethod(ctx, svc, method, args);
            if (!res) {
                p.reject(res.error());
                return;
            }
            AttachV8PromiseContinuation(
                    iso,
                    ctx,
                    *res,
                    [iso, method, p, parseResult = std::move(parseResult)](v8::Local<v8::Context> c,
                                                                           v8::Local<v8::Value>   v) mutable {
                        if (auto ok = CheckNtCallResult(iso, c, v, method); !ok) {
                            p.reject(ok.error());
                            return;
                        }
                        if constexpr (std::is_same_v<std::invoke_result_t<ParseFn&,
                                                                          v8::Isolate*,
                                                                          v8::Local<v8::Context>,
                                                                          v8::Local<v8::Value>>,
                                                     Expected<T>>) {
                            auto parsed = parseResult(iso, c, v);
                            if (!parsed) {
                                p.reject(parsed.error());
                            } else {
                                p.resolve(std::move(*parsed));
                            }
                        } else {
                            p.resolve(parseResult(iso, c, v));
                        }
                    },
                    [p](const std::string& err) mutable {
                        p.reject(MakeError(ErrorCategory::General, CommonErrorCode::OperationFailed, err));
                    });
        });
    }

    struct TrackedPromiseCont {
        NtSessionBridge*                                                  owner{};
        std::function<void(v8::Local<v8::Context>, v8::Local<v8::Value>)> onFulfilled;
        std::function<void(std::string)>                                  onRejected;
        v8::Global<v8::External>                                          weakExt;
        bool                                                              done{false};
    };

    void trackPromiseContinuation(TrackedPromiseCont* holder);
    void untrackPromiseContinuation(TrackedPromiseCont* holder);

private:
    static void onNodeCleanup(void* arg);
    void        installCleanupHookLocked(v8::Isolate* isolate);

    void startHeadlessLoginFlow(v8::Isolate* isolate, v8::Local<v8::Context> ctx, const std::string& qqVer);
    void bootstrapHeadlessSession(v8::Isolate*           isolate,
                                  v8::Local<v8::Context> ctx,
                                  std::int64_t           uin,
                                  const std::string&     uid,
                                  const std::string&     nick);
    void initializePostLoginFacilities(v8::Isolate*           isolate,
                                       v8::Local<v8::Context> ctx,
                                       v8::Local<v8::Object>  sessObj,
                                       const std::string&     uid,
                                       const std::string&     qqVer);
    void disposeLoginAfterSessionReady(v8::Isolate* isolate, v8::Local<v8::Context> ctx) noexcept;

    mutable std::mutex                      mMutex;
    std::atomic<v8::Isolate*>               mIsolate{nullptr};
    v8::Isolate*                            mCleanupHookIsolate{nullptr};
    std::atomic<bool>                       mSessionBootstrapping{false};
    std::atomic<bool>                       mSessionReady{false};
    std::atomic<bool>                       mReadyPublished{false};
    std::atomic<bool>                       mLoginConnected{false};
    Alka::Dispatcher                        mDispatcher;
    std::unordered_set<TrackedPromiseCont*> mPendingPromiseConts;

    v8::Global<v8::Context> mContext;
    v8::Global<v8::Object>  mWrapperExports;
    v8::Global<v8::Object>  mEngine;
    v8::Global<v8::Object>  mStartupSession;
    v8::Global<v8::Object>  mLoginService;
    v8::Global<v8::Value>   mLoginListener;
    v8::Global<v8::Object>  mSession;
    v8::Global<v8::Object>  mSessionGpro;
    v8::Global<v8::Object>  mO3Service;
    std::string             mNtSessionId;
    std::string             mGproSessionId;
};

[[nodiscard]] auto StartHeadlessSession() -> Expected<void>;
void               StopHeadlessSession() noexcept;

} // namespace CloverNT::Core::Nt
