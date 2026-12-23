#pragma once

#include <CloverNT/API/Expected.hpp>
#include <CloverNT/API/Future.hpp>
#include <CloverNT/Core/Nt/Session/NtSessionBridge.hpp>

#include <nlohmann/json.hpp>

#include <format>
#include <functional>
#include <string>
#include <string_view>
#include <type_traits>
#include <vector>

namespace CloverNT::Core::Nt {

void ForEachV8MapOrObject(v8::Isolate*                                                  isolate,
                          v8::Local<v8::Context>                                        ctx,
                          v8::Local<v8::Value>                                          mapOrObj,
                          const std::function<void(std::string, v8::Local<v8::Value>)>& visitor);

[[nodiscard]] auto LookupV8MapOrObject(v8::Isolate*           isolate,
                                       v8::Local<v8::Context> ctx,
                                       v8::Local<v8::Value>   mapOrObj,
                                       std::string_view       key) -> v8::Local<v8::Value>;

[[nodiscard]] auto V8ToJson(v8::Isolate* isolate, v8::Local<v8::Context> ctx, v8::Local<v8::Value> val, int depth = 0)
        -> nlohmann::json;

[[nodiscard]] auto JsonToV8(v8::Isolate* isolate, v8::Local<v8::Context> ctx, const nlohmann::json& j)
        -> v8::Local<v8::Value>;

[[nodiscard]] auto ResolveKernelService(v8::Isolate* isolate, v8::Local<v8::Context> ctx, std::string_view serviceName)
        -> v8::Local<v8::Object>;

[[nodiscard]] auto InvokeKernelJson(std::string_view serviceName,
                                    std::string_view methodName,
                                    std::string_view argsJson = "[]") -> Async::Future<std::string>;

namespace Detail {

    template <class T, class BuildArgsFn, class OnResultFn>
    [[nodiscard]] auto CallKernelImpl(const std::string_view serviceName,
                                      const std::string_view methodName,
                                      BuildArgsFn&&          buildArgs,
                                      OnResultFn&&           onResult,
                                      const NtCallOptions    options) -> Async::Future<T> {
        const auto policy = options.policy;
        return NtSessionBridge::instance().runAsync<T>([svcName   = std::string{serviceName},
                                                        method    = std::string{methodName},
                                                        buildArgs = std::forward<BuildArgsFn>(buildArgs),
                                                        onResult  = std::forward<OnResultFn>(onResult),
                                                        policy,
                                                        timeoutMs =
                                                                options.timeoutMs](v8::Isolate*             iso,
                                                                                   v8::Local<v8::Context>   ctx,
                                                                                   const Async::Promise<T>& p) mutable {
            const auto svc = ResolveKernelService(iso, ctx, svcName);
            if (svc.IsEmpty()) {
                p.reject(MakeError(ErrorCategory::Plugin, CommonErrorCode::InvalidState, svcName + " unavailable"));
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
            auto onFulfilled = [iso, method, policy, p, onResult = std::move(onResult)](
                                       const v8::Local<v8::Context> c, const v8::Local<v8::Value> v) mutable {
                if (auto ok = CheckNtCallResult(iso, c, v, method, policy); !ok) {
                    p.reject(ok.error());
                    return;
                }
                try {
                    onResult(iso, c, v, p);
                } catch (...) {
                    p.reject(FromCurrentException());
                }
            };
            std::function<void()> onTimeout;
            if (timeoutMs && *timeoutMs > 0) {
                onTimeout = [method, timeoutMs, p]() mutable {
                    p.reject(MakeError(ErrorCategory::General,
                                       CommonErrorCode::Timeout,
                                       std::format("{} timed out after {}ms", method, *timeoutMs)));
                };
            }
            AttachV8PromiseContinuation(
                    iso,
                    ctx,
                    *res,
                    std::move(onFulfilled),
                    [p](const std::string& err) mutable {
                        p.reject(MakeError(ErrorCategory::General, CommonErrorCode::OperationFailed, err));
                    },
                    timeoutMs,
                    std::move(onTimeout));
        });
    }

} // namespace Detail

template <class BuildArgsFn>
[[nodiscard]] auto CallKernelVoid(const std::string_view serviceName,
                                  const std::string_view methodName,
                                  BuildArgsFn&&          buildArgs,
                                  const NtCallOptions    options) -> Async::Future<> {
    return Detail::CallKernelImpl<void>(
            serviceName,
            methodName,
            std::forward<BuildArgsFn>(buildArgs),
            [](v8::Isolate*, v8::Local<v8::Context>, v8::Local<v8::Value>, const Async::Promise<>& p) { p.resolve(); },
            options);
}

template <class BuildArgsFn>
[[nodiscard]] auto CallKernelVoid(const std::string_view serviceName,
                                  const std::string_view methodName,
                                  BuildArgsFn&&          buildArgs,
                                  const bool             checkResultEnvelope = true) -> Async::Future<> {
    return CallKernelVoid(serviceName,
                          methodName,
                          std::forward<BuildArgsFn>(buildArgs),
                          NtCallOptions{.policy = checkResultEnvelope ? NtResultPolicy{NtPolicy::checkDefault}
                                                                      : NtResultPolicy{NtPolicy::ignore}});
}

template <class T, class BuildArgsFn, class ParseFn>
[[nodiscard]] auto CallKernel(const std::string_view serviceName,
                              const std::string_view methodName,
                              BuildArgsFn&&          buildArgs,
                              ParseFn&&              parseResult,
                              const NtCallOptions    options) -> Async::Future<T> {
    return Detail::CallKernelImpl<T>(
            serviceName,
            methodName,
            std::forward<BuildArgsFn>(buildArgs),
            [parseResult = std::forward<ParseFn>(parseResult)](v8::Isolate*                 iso,
                                                               const v8::Local<v8::Context> c,
                                                               const v8::Local<v8::Value>   v,
                                                               const Async::Promise<T>&     p) mutable {
                if constexpr (std::is_same_v<std::invoke_result_t<ParseFn&,
                                                                  v8::Isolate*,
                                                                  v8::Local<v8::Context>,
                                                                  v8::Local<v8::Value>>,
                                             Expected<T>>) {
                    p.settle(parseResult(iso, c, v));
                } else {
                    p.resolve(parseResult(iso, c, v));
                }
            },
            options);
}

template <class T, class BuildArgsFn, class ParseFn>
[[nodiscard]] auto CallKernel(const std::string_view serviceName,
                              const std::string_view methodName,
                              BuildArgsFn&&          buildArgs,
                              ParseFn&&              parseResult,
                              const bool             checkResultEnvelope = true) -> Async::Future<T> {
    return CallKernel<T>(serviceName,
                         methodName,
                         std::forward<BuildArgsFn>(buildArgs),
                         std::forward<ParseFn>(parseResult),
                         NtCallOptions{.policy = checkResultEnvelope ? NtResultPolicy{NtPolicy::checkDefault}
                                                                     : NtResultPolicy{NtPolicy::ignore}});
}

} // namespace CloverNT::Core::Nt
