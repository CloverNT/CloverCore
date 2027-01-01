set(_clover_platform_sys_libs "")
if (WIN32)
    list(APPEND _clover_platform_sys_libs LLVMDemangle dbghelp advapi32)
elseif (NOT APPLE)
    list(APPEND _clover_platform_sys_libs dl)
endif ()

clover_add_module(CloverFoundation
        SOURCES
        API/Buffer.cpp
        API/Exception.cpp
        API/HostEnv.cpp
        API/Logger.cpp
        API/PluginActivity.cpp
        API/Utils/DynamicLibrary.cpp
        API/Utils/System.cpp
        Core/Plugin/Plugin.cpp
        Core/Plugin/Version.cpp
        $<$<PLATFORM_ID:Windows>:API/Exception.Windows.cpp>
        $<$<PLATFORM_ID:Linux>:API/Exception.Linux.cpp>
        $<$<PLATFORM_ID:Darwin>:API/Exception.Darwin.cpp>
        $<$<PLATFORM_ID:Windows>:API/Utils/DynamicLibrary.Windows.cpp>
        $<$<PLATFORM_ID:Linux>:API/Utils/DynamicLibrary.Linux.cpp>
        $<$<PLATFORM_ID:Darwin>:API/Utils/DynamicLibrary.Darwin.cpp>
        $<$<PLATFORM_ID:Windows>:API/Utils/System.Windows.cpp>
        $<$<PLATFORM_ID:Linux>:API/Utils/System.Linux.cpp>
        $<$<PLATFORM_ID:Darwin>:API/Utils/System.Darwin.cpp>
        PUBLIC_DEPS
        CloverNT::Runtime
        ${_clover_platform_sys_libs}
)

clover_add_module(CloverUtils
        SOURCES
        Core/Utils/Crypto.cpp
        Core/Utils/Compression.cpp
        Core/Utils/Archive.cpp
        Core/Utils/HttpClient.cpp
        Core/Utils/MediaProbe.cpp
        Core/Utils/QrRenderer.cpp
        Core/Utils/IoPool.cpp
        PUBLIC_DEPS
        CloverFoundation
        PRIVATE_DEPS
        ${CLOVER_HTTP_SYS_LIBS}
)
if (CLOVER_HTTP_DEFS)
    target_compile_definitions(CloverUtils PRIVATE ${CLOVER_HTTP_DEFS})
endif ()

clover_add_module(CloverStorage
        SOURCES
        Core/Storage/Collection.cpp
        Core/Storage/DocumentEngine.cpp
        Core/Storage/JsonStorageBackend.cpp
        Core/Storage/PluginConfig.cpp
        Core/Storage/PluginStorage.cpp
        Core/Storage/SqliteDatabase.cpp
        Core/Storage/SqliteStorageBackend.cpp
        Core/Storage/StorageMigrator.cpp
        PUBLIC_DEPS
        CloverFoundation
        PRIVATE_DEPS
        nlohmann_json::nlohmann_json
        CloverNT::Sqlite3
)

clover_add_module(CloverEvent
        SOURCES
        Core/Subsystems/SubsystemManager.cpp
        Core/Subsystems/EventRuntime.cpp
        PUBLIC_DEPS
        CloverFoundation
)

clover_add_module(CloverBridge
        SOURCES
        Core/Bridge/BoundedWorkerPool.cpp
        Core/Bridge/ValueStore.cpp
        Core/Bridge/SharedMemoryTable.cpp
        Core/Bridge/StreamHub.cpp
        Core/Bridge/RpcRouter.cpp
        Core/Bridge/NativeBridgeIpc.cpp
        Core/Bridge/BridgeApi.cpp
        Core/Renderer/RendererNativeLibs.cpp
        Core/Subsystems/BridgeRuntime.cpp
        PUBLIC_DEPS
        CloverEvent
        PRIVATE_DEPS
        $<$<PLATFORM_ID:Windows>:advapi32>
)

clover_add_module(CloverHook
        SOURCES
        Core/Memory.cpp
        Core/Hook/HookTrampolinePool.cpp
        Core/Subsystems/HookRuntime.cpp
        PUBLIC_DEPS
        CloverEvent
        PRIVATE_DEPS
        libhat
        Mortis
)

clover_add_module(CloverJsHook
        SOURCES
        Core/JsHook/V8AbiProbe.cpp
        Core/JsHook/V8RuntimeIntercept.cpp
        Core/JsHook/IgnitionTable.cpp
        Core/JsHook/IgnitionIr.cpp
        Core/JsHook/ScriptCapture.cpp
        Core/JsHook/V8Deoptimizer.cpp
        Core/JsHook/FunctionTrampoline.cpp
        Core/JsHook/BytecodeRewriter.cpp
        Core/JsHook/JsHookApi.cpp
        Core/JsHook/JsHookV8Binding.cpp
        Core/Subsystems/JsHookRuntime.cpp
        PUBLIC_DEPS
        CloverFoundation
        CloverEvent
        CloverHook
        PRIVATE_DEPS
        capstone
        libhat
        Mortis
        ${CLOVER_NODE_TARGET}
)

clover_add_module(CloverBridgeV8
        SOURCES
        Core/Bridge/NativeBridgeV8Binding.cpp
        PUBLIC_DEPS
        CloverFoundation
        CloverBridge
        PRIVATE_DEPS
        ${CLOVER_NODE_TARGET}
)

if (CLOVER_RUNTIME_MODE STREQUAL "desktop")
    clover_add_module(CloverShim
            SOURCES
            Core/Shim/Registry.cpp
            Core/Shim/BuiltinRules.cpp
            $<$<PLATFORM_ID:Windows>:Core/Shim/Binder.Windows.cpp>
            $<$<PLATFORM_ID:Linux>:Core/Shim/Binder.Linux.cpp>
            $<$<PLATFORM_ID:Darwin>:Core/Shim/Binder.Darwin.cpp>
            PUBLIC_DEPS
            CloverFoundation
            PRIVATE_DEPS
            Mortis
            ${CLOVER_NODE_TARGET}
            $<$<PLATFORM_ID:Windows>:delayimp>
    )

    clover_add_module(CloverRendererAgent
            SOURCES
            Renderer/RendererAgent.cpp
            Renderer/RendererIpcLogger.cpp
            Renderer/RendererPlugin.cpp
            Renderer/RendererPluginManager.cpp
            PUBLIC_DEPS
            CloverFoundation
            CloverEvent
            CloverBridge
            CloverBridgeV8
            CloverHook
            CloverJsHook
            CloverShim
            PRIVATE_DEPS
            libhat
            Mortis
            ${CLOVER_NODE_TARGET}
    )
endif ()

clover_add_module(CloverPluginModel
        SOURCES
        Core/Plugin/PluginResolver.cpp
        Core/Plugin/JsPlugin.cpp
        Core/Plugin/MixedPlugin.cpp
        Core/Plugin/NativePlugin.cpp
        Core/Plugin/PluginBase.cpp
        PUBLIC_DEPS
        CloverEvent
        CloverStorage
        PRIVATE_DEPS
        nlohmann_json::nlohmann_json
)

clover_add_module(CloverEsmResolver
        SOURCES
        Core/JsHost/EsmResolver.cpp
        PUBLIC_DEPS
        CloverFoundation
        PRIVATE_DEPS
        nlohmann_json::nlohmann_json
)

clover_add_module(CloverNtProtocol
        SOURCES
        Nt/MessageBuilder.cpp
        Core/Nt/Protocol/OutboundMediaPrep.cpp
        Core/Nt/Protocol/ProtoMessageCodec.cpp
        Core/Nt/Protocol/ProtoWire.cpp
        Core/Nt/Protocol/MultiForwardWire.cpp
        Core/Nt/Protocol/VasWireCodec.cpp
        Core/Nt/Session/KernelCallbackCorrelator.cpp
        Core/Nt/Store/NtStore.cpp
        Core/Nt/Store/ResourceResolver.cpp
        PUBLIC_DEPS
        CloverUtils
        PRIVATE_DEPS
        nlohmann_json::nlohmann_json
)

clover_add_module(CloverCommand
        SOURCES
        Core/Command/Tokenizer.cpp
        Core/Command/BuiltinParsers.cpp
        Core/Command/CommandConfig.cpp
        Core/Command/CommandTree.cpp
        Core/Command/CommandDispatcher.cpp
        Core/Command/BuiltinHelp.cpp
        Core/Subsystems/CommandRuntime.cpp
        PUBLIC_DEPS
        CloverEvent
        CloverStorage
        CloverNtProtocol
        PRIVATE_DEPS
        nlohmann_json::nlohmann_json
)

clover_add_module(CloverNtRuntime
        SOURCES
        Core/Nt/NtSubsystem.cpp
        Core/Nt/Transport/PacketEventAdapter.cpp
        Core/Nt/Protocol/SsoPacketRpc.cpp
        Core/Nt/Protocol/OidbClient.cpp
        Core/Nt/Protocol/MessageCodec.cpp
        Core/Nt/Session/UiTelemetrySimulator.cpp
        Core/Nt/Session/V8Interop.cpp
        Core/Nt/Session/WrapperSessionHook.cpp
        Core/Nt/Session/KernelServiceLocator.cpp
        Core/Nt/Session/HeadlessSessionDriver.cpp
        Core/Nt/Session/NtSessionBridge.cpp
        Core/Nt/Session/NtKernelDispatcher.cpp
        Core/Nt/Session/NtEventRouter.cpp
        Core/Nt/Session/NtEventRouterMsgCallbacks.cpp
        Core/Nt/Session/NtEventRouterExtCallbacks.cpp
        Core/Nt/Services/NtClient.cpp
        Core/Nt/Services/AuthService.cpp
        Core/Nt/Services/TicketService.cpp
        Core/Nt/Services/UserService.cpp
        Core/Nt/Services/OnlineStatusService.cpp
        Core/Nt/Services/AvatarService.cpp
        Core/Nt/Services/MessageService.cpp
        Core/Nt/Services/MessageForwardService.cpp
        Core/Nt/Services/MessageInteractService.cpp
        Core/Nt/Services/GroupMemberService.cpp
        Core/Nt/Services/GroupContentService.cpp
        Core/Nt/Services/FriendService.cpp
        Core/Nt/Services/RichMediaService.cpp
        Core/Nt/Services/FileService.cpp
        Core/Nt/Services/RecentService.cpp
        Core/Nt/Services/EmojiService.cpp
        Core/Nt/Services/OcrService.cpp
        Core/Nt/Services/SystemService.cpp
        Core/Nt/Services/SearchService.cpp
        Core/Nt/Services/CollectionService.cpp
        Core/Nt/Services/AlbumService.cpp
        Core/Nt/Services/TransferService.cpp
        Core/Nt/Services/SettingService.cpp
        Core/Nt/Services/RobotService.cpp
        Core/Nt/Services/GuildService.cpp
        Core/Nt/Services/VasProfileService.cpp
        Core/Nt/Services/VasThemeService.cpp
        PUBLIC_DEPS
        CloverNtProtocol
        CloverEvent
        CloverBridge
        PRIVATE_DEPS
        nlohmann_json::nlohmann_json
        ${CLOVER_NODE_TARGET}
        Alka::Alka
)

set(_clover_mode_host_sources "")
if (CLOVER_RUNTIME_MODE STREQUAL "desktop")
    list(APPEND _clover_mode_host_sources
            Core/Library.cpp
            Core/JsHost/Electron.cpp
            Core/JsHost/DesktopElectronHost.cpp
            Core/Platform/NodeBootstrapHook.cpp
            $<$<PLATFORM_ID:Windows>:Core/Platform/NodeBootstrapHook.Windows.cpp>
            $<$<PLATFORM_ID:Linux>:Core/Platform/NodeBootstrapHook.Linux.cpp>
            $<$<PLATFORM_ID:Darwin>:Core/Platform/NodeBootstrapHook.Darwin.cpp>
    )
else ()
    list(APPEND _clover_mode_host_sources
            Core/HeadlessBoot.cpp
            Core/HeadlessConsoleBridge.cpp
            Core/JsHost/HeadlessNodeHost.cpp
    )
endif ()

clover_add_module(CloverJsHost
        SOURCES
        Core/Bindings/Nt/SystemBinding.cpp
        Core/Bindings/Registry.cpp
        ${_clover_mode_host_sources}
        Core/Bootstrap.cpp
        Core/Plugin/ManifestScanner.cpp
        Core/Plugin/NativePluginLoader.cpp
        Core/Plugin/MixedPluginLoader.cpp
        Core/Plugin/PluginTeardown.cpp
        Core/Plugin/PluginLifecycleOps.cpp
        Core/Plugin/PluginManagerApi.cpp
        Core/Plugin/PluginRuntime.cpp
        Core/JsHost/JsRuntime.cpp
        Core/JsHost/Binding.cpp
        Core/JsHost/EsmLoader.cpp
        Core/JsHost/Lifecycle.cpp
        Core/JsHost/ModuleResolver.cpp
        Core/JsHost/Events.cpp
        Core/JsHost/EventDecoratorRegistry.cpp
        Core/JsHost/ReflectBridge.cpp
        Core/JsHost/V8SandboxAllocator.cpp
        Core/JsHost/V8RemoteProxies.cpp
        Core/JsHost/V8FastCallAdapter.cpp
        Core/JsHost/V8ClassBinder.cpp
        Core/JsHost/V8PromiseBridge.cpp
        Core/JsHost/V8ValueCodec.cpp
        Core/JsHost/V8CallbackChainer.cpp
        Core/Platform/DllEventSource.cpp
        Core/Platform/NodeEnvironment.cpp
        $<$<PLATFORM_ID:Windows>:Core/Platform/NativeImage.Windows.cpp>
        $<$<PLATFORM_ID:Linux>:Core/Platform/NativeImage.Linux.cpp>
        $<$<PLATFORM_ID:Darwin>:Core/Platform/NativeImage.Darwin.cpp>
        Core/Bindings/RuntimeBinding.cpp
        Core/Bindings/EventBinding.cpp
        Core/Bindings/CommandBinding.cpp
        Core/Bindings/BridgeBinding.cpp
        Core/Bindings/JsHookBinding.cpp
        Core/Bindings/PacketBinding.cpp
        Core/Bindings/StorageBinding.cpp
        Core/Bindings/Nt/CommonBinding.cpp
        Core/Bindings/Nt/AuthBinding.cpp
        Core/Bindings/Nt/MessageBinding.cpp
        Core/Bindings/Nt/GroupBinding.cpp
        Core/Bindings/Nt/FriendBinding.cpp
        Core/Bindings/Nt/FileBinding.cpp
        Core/Bindings/Nt/UserBinding.cpp
        Core/Bindings/Nt/RecentBinding.cpp
        Core/Bindings/Nt/EmojiBinding.cpp
        Core/Bindings/Nt/OcrBinding.cpp
        Core/Bindings/Nt/SearchBinding.cpp
        Core/Bindings/Nt/ContentBinding.cpp
        Core/Bindings/Nt/TransferBinding.cpp
        Core/Bindings/Nt/SettingBinding.cpp
        Core/Bindings/Nt/RobotGuildBinding.cpp
        Core/Bindings/Nt/VasBinding.cpp
        PUBLIC_DEPS
        CloverPluginModel
        CloverEsmResolver
        CloverBridge
        CloverHook
        CloverJsHook
        CloverCommand
        CloverNtRuntime
        PRIVATE_DEPS
        libhat
        Mortis
        nlohmann_json::nlohmann_json
        CloverNT::Sqlite3
        ${CLOVER_NODE_TARGET}
        Alka::Alka
)

set(_clover_core_modules
        CloverFoundation
        CloverUtils
        CloverStorage
        CloverEvent
        CloverBridge
        CloverHook
        CloverJsHook
        CloverPluginModel
        CloverEsmResolver
        CloverNtProtocol
        CloverCommand
        CloverNtRuntime
        CloverJsHost
)
if (CLOVER_RUNTIME_MODE STREQUAL "desktop")
    list(APPEND _clover_core_modules CloverShim)
endif ()

set(_clover_core_objects "")
foreach (_mod IN LISTS _clover_core_modules)
    list(APPEND _clover_core_objects "$<TARGET_OBJECTS:${_mod}>")
endforeach ()

add_library(CloverCore SHARED ${_clover_core_objects})
add_library(CloverNT::Core ALIAS CloverCore)

clover_configure_target_visibility(CloverCore)
set_target_properties(CloverCore PROPERTIES PREFIX "")

target_include_directories(CloverCore PUBLIC
        $<BUILD_INTERFACE:${PROJECT_SOURCE_DIR}/include>
        $<INSTALL_INTERFACE:include>)

target_link_libraries(CloverCore
        PUBLIC
        CloverNT::CompileOptions
        PRIVATE
        CloverNT::Libcxx
        libhat
        Mortis
        nlohmann_json::nlohmann_json
        CloverNT::Sqlite3
        ${CLOVER_NODE_TARGET}
        Alka::Alka
        CloverNT::Runtime
        ${_clover_platform_sys_libs}
        ${CLOVER_HTTP_SYS_LIBS}
)

if (WIN32)
    target_link_libraries(CloverCore PRIVATE delayimp)
    target_link_options(CloverCore PRIVATE "/DELAYLOAD:dbghelp.dll")
endif ()

if (CLOVER_RUNTIME_MODE STREQUAL "desktop")
    clovernt_target_enable_shim(CloverCore)
endif ()

if (APPLE)
    set_target_properties(CloverCore PROPERTIES BUILD_RPATH "@loader_path" INSTALL_RPATH "@loader_path")
    target_link_options(CloverCore PRIVATE
            "LINKER:-undefined,dynamic_lookup"
            $<$<NOT:$<CONFIG:Debug>>:LINKER:-dead_strip>)
elseif (NOT WIN32)
    target_link_options(CloverCore PRIVATE
            "LINKER:--exclude-libs,libc++.a:libc++abi.a:libhat.a:libMortis.a:libAlka.a:libclover_sqlite3.a")
endif ()

if (CLOVER_RUNTIME_MODE STREQUAL "desktop")
    set(_clover_renderer_modules
            CloverFoundation
            CloverEvent
            CloverBridge
            CloverBridgeV8
            CloverHook
            CloverJsHook
            CloverShim
            CloverRendererAgent
    )
    set(_clover_renderer_objects "")
    foreach (_mod IN LISTS _clover_renderer_modules)
        list(APPEND _clover_renderer_objects "$<TARGET_OBJECTS:${_mod}>")
    endforeach ()

    add_library(CloverRenderer SHARED Renderer/Entry.cpp ${_clover_renderer_objects})
    add_library(CloverNT::Renderer ALIAS CloverRenderer)

    clover_configure_target_visibility(CloverRenderer)
    set_target_properties(CloverRenderer PROPERTIES PREFIX "")
    target_compile_definitions(CloverRenderer PRIVATE CloverNT_EXPORTS CloverNT_CORE_BUILD)
    target_include_directories(CloverRenderer PUBLIC
            $<BUILD_INTERFACE:${PROJECT_SOURCE_DIR}/include>
            $<INSTALL_INTERFACE:include>)
    target_link_libraries(CloverRenderer
            PUBLIC
            CloverNT::CompileOptions
            PRIVATE
            CloverNT::Libcxx
            libhat
            Mortis
            ${CLOVER_NODE_TARGET}
            CloverNT::Runtime
            ${_clover_platform_sys_libs}
    )
    if (WIN32)
        target_link_libraries(CloverRenderer PRIVATE delayimp)
        target_link_options(CloverRenderer PRIVATE
                "/DELAYLOAD:dbghelp.dll"
                "/DELAYLOAD:CloverLoader.dll")
    endif ()
    clovernt_target_enable_shim(CloverRenderer)
    if (APPLE)
        set_target_properties(CloverRenderer PROPERTIES
                INSTALL_NAME_DIR "@rpath"
                BUILD_RPATH "@loader_path"
                INSTALL_RPATH "@loader_path")
        target_link_options(CloverRenderer PRIVATE
                "LINKER:-undefined,dynamic_lookup"
                $<$<NOT:$<CONFIG:Debug>>:LINKER:-dead_strip>)
    elseif (NOT WIN32)
        target_link_options(CloverRenderer PRIVATE
                "LINKER:-soname,CloverRenderer.so"
                "LINKER:--exclude-libs,libc++.a:libc++abi.a:libhat.a:libMortis.a")
    endif ()
endif ()

include("${PROJECT_SOURCE_DIR}/cmake/StageDist.cmake")
