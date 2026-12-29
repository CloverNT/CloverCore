#pragma once

#include <CloverNT/Core/Bridge/NativeBridgeIpc.hpp>

#include <atomic>
#include <memory>

#if defined(CloverNT_HEADLESS_MODE)
    #include <v8-platform.h>
    #include <v8.h>
#else
    #include <QQNT/v8-platform.h>
    #include <QQNT/v8.h>
#endif

namespace CloverNT::Core::BridgeIpc {

[[nodiscard]] auto CreateNativeBridgeV8Object(v8::Isolate*                       isolate,
                                              v8::Local<v8::Context>             context,
                                              NativeBridgeClient*                client,
                                              std::shared_ptr<v8::TaskRunner>    taskRunner,
                                              std::shared_ptr<std::atomic<bool>> clientAlive = {})
        -> v8::MaybeLocal<v8::Object>;

} // namespace CloverNT::Core::BridgeIpc
