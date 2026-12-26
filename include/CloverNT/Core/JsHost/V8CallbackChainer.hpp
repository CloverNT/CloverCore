#pragma once

#include <CloverNT/Core/Platform/V8NodeHeaders.hpp>

namespace CloverNT::Core::JsHost {

[[nodiscard]] auto ChainHostImportModuleDynamically(v8::Isolate*                            isolate,
                                                    v8::HostImportModuleDynamicallyCallback newCallback) noexcept
        -> v8::HostImportModuleDynamicallyCallback;

[[nodiscard]] auto
ChainHostImportModuleWithPhaseDynamically(v8::Isolate*                                     isolate,
                                          v8::HostImportModuleWithPhaseDynamicallyCallback newCallback) noexcept
        -> v8::HostImportModuleWithPhaseDynamicallyCallback;

[[nodiscard]] auto ChainHostInitializeImportMetaObject(v8::Isolate*                               isolate,
                                                       v8::HostInitializeImportMetaObjectCallback newCallback) noexcept
        -> v8::HostInitializeImportMetaObjectCallback;

} // namespace CloverNT::Core::JsHost
