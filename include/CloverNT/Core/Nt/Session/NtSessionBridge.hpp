#pragma once

#include <CloverNT/API/Expected.hpp>
#include <CloverNT/API/Future.hpp>
#include <CloverNT/API/Utils/FixedString.hpp>
#include <CloverNT/Core/Platform/V8NodeHeaders.hpp>

#include <Alka/Runtime/Dispatcher.hpp>

#include <array>
#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_set>
#include <variant>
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

namespace NtPolicy {

    struct Default {};
    struct Ignore {};

    struct OkCodes {
        std::span<const std::int64_t> values;
    };

    struct ExtraCodePaths {
        std::span<const std::string_view> paths;
    };

    namespace Detail {

        template <std::int64_t... Codes>
        struct StaticOkCodes {
            static_assert(sizeof...(Codes) > 0, "NtPolicy::okCodes requires at least one code");
            static constexpr std::array<std::int64_t, sizeof...(Codes)> kValues{Codes...};
        };

        template <::CloverNT::Utils::FixedString... Paths>
        struct StaticExtraCodePaths {
            static_assert(sizeof...(Paths) > 0, "NtPolicy::extraCodePaths requires at least one path");
            static constexpr std::array<std::string_view, sizeof...(Paths)> kValues{Paths.view()...};
        };

    } // namespace Detail

    inline constexpr Default checkDefault{};
    inline constexpr Ignore  ignore{};

    template <std::int64_t... Codes>
    inline constexpr OkCodes okCodes{Detail::StaticOkCodes<Codes...>::kValues};

    template <::CloverNT::Utils::FixedString... Paths>
    inline constexpr ExtraCodePaths extraCodePaths{Detail::StaticExtraCodePaths<Paths...>::kValues};

} // namespace NtPolicy

using NtResultPolicy = std::variant<NtPolicy::Default, NtPolicy::Ignore, NtPolicy::OkCodes, NtPolicy::ExtraCodePaths>;

struct NtCallOptions {
    NtResultPolicy               policy{};
    std::optional<std::uint32_t> timeoutMs{};
};

[[nodiscard]] auto CheckNtCallResult(v8::Isolate*           isolate,
                                     v8::Local<v8::Context> ctx,
                                     v8::Local<v8::Value>   val,
                                     std::string_view       opName,
                                     const NtResultPolicy&  policy = {}) -> Expected<void>;

void AttachV8PromiseContinuation(v8::Isolate*                                                      isolate,
                                 v8::Local<v8::Context>                                            ctx,
                                 v8::Local<v8::Value>                                              maybePromise,
                                 std::function<void(v8::Local<v8::Context>, v8::Local<v8::Value>)> onFulfilled,
                                 std::function<void(std::string)>                                  onRejected,
                                 std::optional<std::uint32_t> timeoutMs = std::nullopt,
                                 std::function<void()>        onTimeout = {});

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

    struct PromiseContinuationState;

    [[nodiscard]] bool trackPromiseContinuation(std::shared_ptr<PromiseContinuationState> state);
    void               untrackPromiseContinuation(const std::shared_ptr<PromiseContinuationState>& state);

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
    Alka::Dispatcher                                              mDispatcher;
    std::unordered_set<std::shared_ptr<PromiseContinuationState>> mPendingPromiseConts;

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
