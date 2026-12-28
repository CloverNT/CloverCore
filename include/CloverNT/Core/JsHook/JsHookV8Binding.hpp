#pragma once

#include <CloverNT/API/Expected.hpp>
#include <CloverNT/Core/Subsystems/JsHookRuntime.hpp>

#include <string>
#include <string_view>

namespace CloverNT::Core::JsHook {

[[nodiscard]] auto
ParseTargetQueryFromV8(v8::Isolate* isolate, v8::Local<v8::Context> context, v8::Local<v8::Value> value, int depth = 0)
        -> Expected<TargetQuery>;

[[nodiscard]] auto ParsePatchPlanFromV8(v8::Isolate*           isolate,
                                        v8::Local<v8::Context> context,
                                        v8::Local<v8::Value>   opsOrPlan,
                                        const std::string&     owner,
                                        bool                   enabled) -> Expected<PatchPlan>;

[[nodiscard]] auto TargetQueryToV8(v8::Isolate* isolate, v8::Local<v8::Context> context, const TargetQuery& query)
        -> v8::Local<v8::Object>;

[[nodiscard]] auto CreateJsHookV8Object(v8::Isolate*               isolate,
                                        v8::Local<v8::Context>     context,
                                        Subsystems::JsHookRuntime* runtime,
                                        std::string_view defaultOwner = "renderer") -> v8::MaybeLocal<v8::Object>;

} // namespace CloverNT::Core::JsHook
