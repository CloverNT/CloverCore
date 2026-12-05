#pragma once
#include <CloverNT/API/Expected.hpp>
#include <CloverNT/API/Future.hpp>
#include <CloverNT/Core/Nt/Session/NtSessionBridge.hpp>

#include <nlohmann/json.hpp>

#include <functional>
#include <string>
#include <string_view>
#include <type_traits>
#include <vector>

namespace CloverNT::Core::NtEngine {

void forEachV8MapOrObject(v8::Isolate*                                                  isolate,
                          v8::Local<v8::Context>                                        ctx,
                          v8::Local<v8::Value>                                          mapOrObj,
                          const std::function<void(std::string, v8::Local<v8::Value>)>& visitor);

[[nodiscard]] auto lookupV8MapOrObject(v8::Isolate*           isolate,
                                       v8::Local<v8::Context> ctx,
                                       v8::Local<v8::Value>   mapOrObj,
                                       std::string_view       key) -> v8::Local<v8::Value>;

[[nodiscard]] auto v8ToJson(v8::Isolate* isolate, v8::Local<v8::Context> ctx, v8::Local<v8::Value> val, int depth = 0)
        -> nlohmann::json;

[[nodiscard]] auto jsonToV8(v8::Isolate* isolate, v8::Local<v8::Context> ctx, const nlohmann::json& j)
        -> v8::Local<v8::Value>;

[[nodiscard]] auto resolveKernelService(v8::Isolate* isolate, v8::Local<v8::Context> ctx, std::string_view serviceName)
        -> v8::Local<v8::Object>;

[[nodiscard]] auto invokeKernelJson(std::string_view serviceName,
                                    std::string_view methodName,
                                    std::string_view argsJson = "[]") -> Async::Future<std::string>;

template <class BuildArgsFn>
[[nodiscard]] auto callKernelVoid(const std::string_view serviceName,
                                  const std::string_view methodName,
                                  BuildArgsFn&&          buildArgs,
                                  bool                   checkResultEnvelope = true) -> Async::Future<void> {
    return NtSessionBridge::instance().runAsync<void>(
            [svcName   = std::string{serviceName},
             method    = std::string{methodName},
             buildArgs = std::forward<BuildArgsFn>(buildArgs),
             checkResultEnvelope](v8::Isolate* iso, v8::Local<v8::Context> ctx, const Async::Promise<>& p) mutable {
                const auto svc = resolveKernelService(iso, ctx, svcName);
                if (svc.IsEmpty()) {
                    p.reject(makeError(ErrorCategory::Plugin, CommonErrorCode::InvalidState, svcName + " unavailable"));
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
                auto res = callMethod(ctx, svc, method, args);
                if (!res) {
                    p.reject(res.error());
                    return;
                }
                attachV8PromiseContinuation(
                        iso,
                        ctx,
                        *res,
                        [iso, method, checkResultEnvelope, p](const v8::Local<v8::Context> c,
                                                              const v8::Local<v8::Value>   v) mutable {
                            if (checkResultEnvelope) {
                                if (auto ok = checkNtCallResult(iso, c, v, method); !ok) {
                                    p.reject(ok.error());
                                    return;
                                }
                            }
                            p.resolve();
                        },
                        [p](const std::string& err) mutable {
                            p.reject(makeError(ErrorCategory::General, CommonErrorCode::OperationFailed, err));
                        });
            });
}

template <class T, class BuildArgsFn, class ParseFn>
[[nodiscard]] auto callKernel(const std::string_view serviceName,
                              const std::string_view methodName,
                              BuildArgsFn&&          buildArgs,
                              ParseFn&&              parseResult,
                              bool                   checkResultEnvelope = true) -> Async::Future<T> {
    return NtSessionBridge::instance().runAsync<T>(
            [svcName     = std::string{serviceName},
             method      = std::string{methodName},
             buildArgs   = std::forward<BuildArgsFn>(buildArgs),
             parseResult = std::forward<ParseFn>(parseResult),
             checkResultEnvelope](v8::Isolate* iso, v8::Local<v8::Context> ctx, Async::Promise<T> p) mutable {
                const auto svc = resolveKernelService(iso, ctx, svcName);
                if (svc.IsEmpty()) {
                    p.reject(makeError(ErrorCategory::Plugin, CommonErrorCode::InvalidState, svcName + " unavailable"));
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
                auto res = callMethod(ctx, svc, method, args);
                if (!res) {
                    p.reject(res.error());
                    return;
                }
                attachV8PromiseContinuation(
                        iso,
                        ctx,
                        *res,
                        [iso, method, p, checkResultEnvelope, parseResult = std::move(parseResult)](
                                v8::Local<v8::Context> c, v8::Local<v8::Value> v) mutable {
                            if (checkResultEnvelope) {
                                if (auto ok = checkNtCallResult(iso, c, v, method); !ok) {
                                    p.reject(ok.error());
                                    return;
                                }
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
                            p.reject(makeError(ErrorCategory::General, CommonErrorCode::OperationFailed, err));
                        });
            });
}

} // namespace CloverNT::Core::NtEngine
