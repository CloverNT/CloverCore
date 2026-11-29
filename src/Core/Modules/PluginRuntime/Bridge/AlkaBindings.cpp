#include <CloverNT/API/Bridge/Bridge.hpp>
#include <CloverNT/API/Events/EventBus.hpp>
#include <CloverNT/API/Nt/Packet.hpp>
#include <CloverNT/API/Plugin/JsPlugin.hpp>
#include <CloverNT/API/Plugin/NativePlugin.hpp>
#include <CloverNT/API/Plugin/PluginManager.hpp>
#include <CloverNT/Core/Modules/BridgeRuntime.hpp>
#include <CloverNT/Core/Modules/Manager.hpp>
#include <CloverNT/Core/Modules/PluginRuntime/Bridge/AlkaBindings.hpp>
#include <CloverNT/Core/Modules/PluginRuntime/Bridge/Binding.hpp>
#include <CloverNT/Core/Modules/PluginRuntime/Bridge/Events.hpp>
#include <CloverNT/Core/Modules/PluginRuntime/Bridge/ReflectBridge.hpp>
#include <CloverNT/Core/Modules/PluginRuntime/JsRuntimeState.hpp>

#include <Alka/Alka.hpp>

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace CloverNT::Core::Modules::bridge {

void JsLogger::debug(const std::string& message) const {
    if (mLogger) {
        mLogger->debug(message);
    }
}
void JsLogger::info(const std::string& message) const {
    if (mLogger) {
        mLogger->info(message);
    }
}
void JsLogger::warn(const std::string& message) const {
    if (mLogger) {
        mLogger->warn(message);
    }
}
void JsLogger::error(const std::string& message) const {
    if (mLogger) {
        mLogger->error(message);
    }
}
void JsLogger::fatal(const std::string& message) const {
    if (mLogger) {
        mLogger->fatal(message);
    }
}
void JsLogger::log(const LogLevel level, std::string message) const {
    if (mLogger) {
        mLogger->logString(level, std::move(message));
    }
}
void JsLogger::setTitle(const std::string& title) const {
    if (mLogger) {
        mLogger->setTitle(title);
    }
}
void JsLogger::setMinLevel(const LogLevel level) const {
    if (mLogger) {
        mLogger->setMinLevel(level);
    }
}
void JsLogger::setOutputConsole(const bool enabled) const {
    if (mLogger) {
        mLogger->setOutputConsole(enabled);
    }
}
void JsLogger::setOutputColor(const bool enabled) const {
    if (mLogger) {
        mLogger->setOutputColor(enabled);
    }
}
void JsLogger::setLogFile(const std::string& filePath) const {
    if (!mLogger) {
        return;
    }
    if (auto result = mLogger->setLogFile(filePath); !result) {
        throw std::runtime_error(result.error().message);
    }
}
auto JsLogger::title() const -> std::string {
    return mLogger ? mLogger->title() : std::string{};
}
auto JsLogger::minLevel() const -> LogLevel {
    return mLogger ? mLogger->minLevel() : LogLevel::Info;
}
bool JsLogger::shouldLog(const LogLevel level) const {
    return mLogger && mLogger->shouldLog(level);
}
void JsLogger::flush() const {
    if (mLogger) {
        mLogger->flush();
    }
}

auto PluginManagerApi::list() const -> std::vector<PluginListDto> {
    std::vector<PluginListDto> out;
    if (mState == nullptr) {
        return out;
    }
    std::vector<std::shared_ptr<Plugin::JsPlugin>> snapshot;
    {
        std::lock_guard lock(mState->mMutex);
        snapshot = mState->mQueue;
    }
    for (const auto& plugin: snapshot) {
        if (!plugin) {
            continue;
        }
        PluginListDto dto;
        dto.name = std::string(plugin->name());
        if (plugin->mainEntry()) {
            dto.main = plugin->mainEntry()->string();
        }
        if (plugin->preloadEntry()) {
            dto.preload = plugin->preloadEntry()->string();
        }
        if (plugin->rendererEntry()) {
            dto.renderer = plugin->rendererEntry()->string();
        }
        out.push_back(std::move(dto));
    }
    return out;
}

auto PluginManagerApi::scan() const -> std::vector<PluginScanDto> {
    std::vector<PluginScanDto> out;
    for (const auto& [name, type, version, author, description, passive, loaded]: Plugin::PluginManager::scan()) {
        PluginScanDto dto;
        dto.name = name;
        dto.type = type;
        if (version) {
            dto.version = version->toString();
        }
        if (!author.empty()) {
            dto.author = author;
        }
        if (!description.empty()) {
            dto.description = description;
        }
        dto.passive = passive;
        dto.loaded  = loaded;
        if (loaded) {
            const auto colon = name.find(':');
            const auto bare =
                    colon == std::string::npos ? std::string_view{name} : std::string_view{name}.substr(colon + 1);
            if (const auto plugin = Plugin::PluginManager::getPlugin(bare)) {
                const auto native = std::dynamic_pointer_cast<Plugin::NativePlugin>(plugin);
                dto.unloadable    = native ? native->hasUnloadHandler() : plugin->isUnloadable();
                dto.builtin       = plugin->isBuiltin();
            }
        }
        out.push_back(std::move(dto));
    }
    return out;
}

bool PluginManagerApi::load(const std::string& name) const {
    return Plugin::PluginManager::loadPlugin(name).has_value();
}
bool PluginManagerApi::unload(const std::string& name) const {
    return Plugin::PluginManager::unloadPlugin(name).has_value();
}
bool PluginManagerApi::reload(const std::string& name) const {
    return Plugin::PluginManager::reloadPlugin(name).has_value();
}

auto PluginManagerApi::loadWithResult(const std::string& name) const -> PluginActionResultDto {
    if (const auto result = Plugin::PluginManager::loadPlugin(name); !result) {
        return {.ok = false, .error = result.error().message};
    }
    return {.ok = true};
}

auto PluginManagerApi::unloadWithResult(const std::string& name) const -> PluginActionResultDto {
    if (const auto result = Plugin::PluginManager::unloadPlugin(name); !result) {
        return {.ok = false, .error = result.error().message};
    }
    return {.ok = true};
}

auto PluginManagerApi::reloadWithResult(const std::string& name) const -> PluginActionResultDto {
    if (const auto result = Plugin::PluginManager::reloadPlugin(name); !result) {
        return {.ok = false, .error = result.error().message};
    }
    return {.ok = true};
}

auto PluginManagerApi::rescanWithResult() const -> PluginActionResultDto {
    const auto result = Plugin::PluginManager::rescan();
    if (!result) {
        return {.ok = false, .error = result.error().message};
    }
    return {.ok = true, .count = static_cast<double>(result.value())};
}

bool PluginManagerApi::registerLoader(std::string id, const PluginLoaderConfigDto& config) const {
    if (mState == nullptr || id.empty()) {
        return false;
    }
    if (!mState->registerLoaderCallbacks(id, config)) {
        return false;
    }
    if (const auto result =
                Plugin::PluginManager::registerLoader(std::make_shared<JsPluginLoader>(mState->selfCell(), id));
        !result) {
        mState->unregisterLoaderCallbacks(id);
        return false;
    }
    return true;
}

bool PluginManagerApi::unregisterLoader(std::string id) const {
    if (mState == nullptr) {
        return false;
    }
    const auto result = Plugin::PluginManager::unregisterLoader(id);
    if (result) {
        mState->unregisterLoaderCallbacks(id);
    }
    return result.has_value();
}

auto EventsApi::on(std::string name, JsEventCallback callback, const Event::EventPriority priority) -> double {
    return subscribe(name, std::move(callback), false, priority);
}

auto EventsApi::once(std::string name, JsEventCallback callback, const Event::EventPriority priority) -> double {
    return subscribe(name, std::move(callback), true, priority);
}

auto EventsApi::monitor(std::string name, JsEventCallback callback) -> double {
    return subscribe(name, std::move(callback), false, Event::EventPriority::Monitor);
}

auto EventsApi::off(const double id) -> bool {
    if (mState == nullptr || !(id > 0.0)) {
        return false;
    }
    const auto subId   = static_cast<Event::SubscriptionId>(id);
    const bool removed = Event::EventBus::off(subId);
    mState->untrackJsSubscription(subId);
    return removed;
}

auto EventsApi::emit(const Alka::CallInfo& call, std::string name, Alka::Rest<Alka::Value> args) -> bool {
    if (mState == nullptr) {
        return false;
    }
    const auto topic = Event::EventBus::normalizeEmitTopic(name, mOwnerName, /*normalizeBare=*/true);
    if (!topic) {
        throw Alka::JsException(topic.error().message);
    }

    v8::Isolate* const    isolate = call.mIsolate != nullptr ? call.mIsolate : v8::Isolate::GetCurrent();
    const v8::HandleScope handleScope(isolate);
    const auto            context = !call.mContext.IsEmpty() ? call.mContext : isolate->GetCurrentContext();

    std::vector<v8::Local<v8::Value>> rawJsArgs;
    rawJsArgs.reserve(args.size());
    for (const auto& val: args) {
        rawJsArgs.push_back(val.valid() && val.belongsTo(isolate) ? val.local(isolate)
                                                                  : v8::Undefined(isolate).As<v8::Value>());
    }

    auto materialize = [&](const Reflect::MarshalContext& mctx) -> Expected<std::vector<Reflect::BridgeValue>> {
        std::vector<Reflect::BridgeValue> out;
        out.reserve(rawJsArgs.size());
        for (std::size_t i = 0; i < rawJsArgs.size(); ++i) {
            auto converted = bridgeValueFromV8(isolate, context, rawJsArgs[i], mctx.activeLease);
            if (!converted) {
                return unexpected(
                        Reflect::prependErrorPath(std::move(converted).error(), "arg[" + std::to_string(i) + "]"));
            }
            out.push_back(std::move(*converted));
        }
        return out;
    };

    auto writeBack = [&](const std::span<const Reflect::BridgeValue> updated,
                         Reflect::MarshalContext&) -> Expected<void> {
        const std::size_t limit = std::min(rawJsArgs.size(), updated.size());
        for (std::size_t i = 0; i < limit; ++i) {
            const auto orig = rawJsArgs[i];
            if (orig.IsEmpty() || !orig->IsObject() || orig->IsFunction()) {
                continue;
            }
            if (orig->IsArray() && updated[i].isArray()) {
                const v8::TryCatch tryCatch(isolate);
                const auto         arr   = orig.As<v8::Array>();
                const auto&        items = updated[i].asArray();
                if (!arr->Set(context,
                              v8Str(isolate, "length"),
                              v8::Integer::NewFromUnsigned(isolate, static_cast<std::uint32_t>(items.size())))
                             .FromMaybe(false)) {
                    return Reflect::bridgeUnexpected(Reflect::BridgeErrorCode::ExecutionFailed,
                                                     tryCatch.HasCaught()
                                                             ? describeException(isolate, context, tryCatch)
                                                             : "failed to update array length");
                }
                for (std::size_t k = 0; k < items.size(); ++k) {
                    auto elemJs = bridgeValueToV8(isolate, context, items[k]);
                    if (!elemJs) {
                        return unexpected(elemJs.error());
                    }
                    if (!arr->Set(context, static_cast<std::uint32_t>(k), *elemJs).FromMaybe(false)) {
                        return Reflect::bridgeUnexpected(
                                Reflect::BridgeErrorCode::ExecutionFailed,
                                tryCatch.HasCaught() ? describeException(isolate, context, tryCatch)
                                                     : "failed to update array element [" + std::to_string(k) + "]");
                    }
                }
            } else if (!orig->IsArray() && !orig->IsArrayBufferView() && !orig->IsArrayBuffer() &&
                       updated[i].isObject()) {
                if (auto res = writeBridgeFieldsToV8Object(isolate, context, orig.As<v8::Object>(), updated[i]); !res) {
                    return res;
                }
            }
        }
        return {};
    };

    const v8::Local<v8::Value> dummyArg{};
    const void* const          fastPtr =
            rawJsArgs.empty() ? static_cast<const void*>(&dummyArg) : static_cast<const void*>(rawJsArgs.data());

    const Reflect::ScopedOwnerPlugin ownerGuard(mOwnerName);
    Event::EventInvocation           inv(*topic,
                                         mOwnerName,
                                         /*cancellable=*/true,
                                         /*mutablePayload=*/!rawJsArgs.empty(),
                                         /*nativeArgs=*/{},
                                         std::move(materialize),
                                         std::move(writeBack),
                                         isolate,
                                         fastPtr,
                                         rawJsArgs.size());

    const auto dispatched = Event::EventBus::dispatchPluginInvocation(inv);
    if (!dispatched) {
        throw Alka::JsException(dispatched.error().message);
    }
    return *dispatched;
}

auto EventsApi::subscribe(const std::string&         name,
                          JsEventCallback            callback,
                          const bool                 once,
                          const Event::EventPriority priority) -> double {
    if (mState == nullptr || !callback.valid()) {
        return -1.0;
    }
    const auto topic = Event::EventBus::normalizeSubscribeTopic(name, mOwnerName, /*normalizeBare=*/true);
    if (!topic) {
        throw Alka::JsException(topic.error().message);
    }

    const auto subId    = Event::EventBus::allocateSubscriptionId();
    auto       activity = Reflect::acquirePluginActivity(mOwnerName);
    auto       slot     = std::make_shared<JsListenerSlot>(subId,
                                                           priority,
                                                           once,
                                                           mOwnerName,
                                                           std::move(activity),
                                                           mState->selfCell(),
                                                           std::move(callback),
                                                           mState->mAlkaDispatcher);

    const auto added = Event::EventBus::addSlot(*topic, std::move(slot));
    if (!added) {
        throw Alka::JsException(added.error().message);
    }
    mState->trackJsSubscription(*added);
    return static_cast<double>(*added);
}

namespace {

    auto clampTimeout(const double timeoutMs) -> std::chrono::milliseconds {
        if (!(timeoutMs > 0.0)) {
            return Nt::kDefaultTimeout;
        }
        return std::chrono::milliseconds{static_cast<std::int64_t>(timeoutMs)};
    }

} // namespace

bool PacketApi::ready() const {
    return Nt::ready();
}

bool PacketApi::guardAvailable() const {
    return Nt::guardAvailable();
}

auto PacketApi::lockedFamilies() const -> std::uint32_t {
    return Nt::lockedFamilies();
}

bool PacketApi::packetLocked() const {
    return Nt::packetLocked();
}

bool PacketApi::credentialLocked() const {
    return Nt::credentialLocked();
}

auto PacketApi::patchGuardState() const -> std::uint32_t {
    return Nt::patchGuardState();
}

bool PacketApi::patchGuardActive() const {
    return Nt::patchGuardActive();
}

bool PacketApi::patchGuardEnabledNext() const {
    return Nt::patchGuardEnabledNext();
}

bool PacketApi::patchGuardRestartPending() const {
    return Nt::patchGuardRestartPending();
}

auto PacketApi::credential() const -> std::optional<Nt::Credential> {
    return Nt::credential();
}

auto PacketApi::send(std::string command, std::vector<std::uint8_t> body) const -> std::optional<std::uint32_t> {
    return Nt::send(command, body);
}

auto PacketApi::call(std::string command, std::vector<std::uint8_t> body, const double timeoutMs) const
        -> std::optional<Nt::Packet> {
    return Nt::call(command, body, clampTimeout(timeoutMs));
}

auto PacketApi::receive(std::string command, const double timeoutMs) const -> std::optional<Nt::Packet> {
    return Nt::receive(command, clampTimeout(timeoutMs));
}

auto PacketApi::receiveSeq(const double seq, const double timeoutMs) const -> std::optional<Nt::Packet> {
    return Nt::receive(static_cast<std::uint32_t>(seq), clampTimeout(timeoutMs));
}

namespace {

    [[nodiscard]] auto bridgeValueToByteBuffer(const Reflect::BridgeValue& val) -> Expected<Reflect::ByteBuffer> {
        if (const auto* tb = std::get_if<Reflect::BridgeTypedBytes>(&val.data)) {
            return tb->buffer;
        }
        if (const auto* bytes = std::get_if<Reflect::BridgeValue::Bytes>(&val.data)) {
            return Reflect::ByteBuffer::copyOf(std::span{*bytes});
        }
        return Reflect::bridgeUnexpected(Reflect::BridgeErrorCode::TypeMismatch,
                                         "expected Uint8Array return from CloverWire handler, got " +
                                                 std::string(val.kindName()));
    }

    class JsRpcEndpoint final : public Bridge::Detail::RpcEndpointImpl {
    public:
        JsRpcEndpoint(std::string             ownerKey,
                      Bridge::HandleOptions   options,
                      const bool              isWire,
                      Reflect::BridgeCallable callable) noexcept
            : mOwnerKey(std::move(ownerKey)), mOptions(options), mIsWire(isWire), mCallable(std::move(callable)) {}

        [[nodiscard]] auto ownerKey() const noexcept -> std::string_view override {
            return mOwnerKey;
        }

        [[nodiscard]] auto options() const noexcept -> const Bridge::HandleOptions& override {
            return mOptions;
        }

        [[nodiscard]] auto callableSchema() const noexcept -> const Reflect::CallableSchema* override {
            return nullptr;
        }

        [[nodiscard]] bool supportsWire() const noexcept override {
            return mIsWire;
        }

        [[nodiscard]] bool alive() const noexcept override {
            return mAlive.load(std::memory_order_acquire) && mCallable && mCallable->alive();
        }

        void revoke() noexcept override {
            mAlive.store(false, std::memory_order_release);
        }

        [[nodiscard]] auto invokeSync(const std::span<const Reflect::BridgeValue> args, Reflect::BorrowLease*)
                -> Expected<Reflect::BridgeValue> override {
            if (!alive()) {
                return Reflect::bridgeUnexpected(Reflect::BridgeErrorCode::ObjectRevoked,
                                                 "JS RPC endpoint has been unloaded");
            }
            if (!mCallable->canInvokeSyncHere()) {
                return Reflect::bridgeUnexpected(Reflect::BridgeErrorCode::CrossThreadSyncCallForbidden,
                                                 "cannot synchronously invoke JavaScript RPC endpoint from a "
                                                 "background thread; use callAsync()");
            }
            return mCallable->invoke(args);
        }

        [[nodiscard]] auto invokeAsync(std::vector<Reflect::BridgeValue> args) -> Reflect::BridgeAsync override {
            if (!alive()) {
                auto state = std::make_shared<Reflect::BridgeAsyncState>();
                state->reject(Reflect::bridgeError(Reflect::BridgeErrorCode::ObjectRevoked,
                                                   "JS RPC endpoint has been unloaded"));
                return state;
            }
            return mCallable->invokeAsync(std::move(args));
        }

        [[nodiscard]] auto invokeWire(const std::span<const std::uint8_t> requestFrame)
                -> Expected<Reflect::ByteBuffer> override {
            if (!mIsWire) {
                return Reflect::bridgeUnexpected(Reflect::BridgeErrorCode::SchemaMismatch,
                                                 "JS RPC endpoint was not registered with { wire: true }");
            }
            if (!alive()) {
                return Reflect::bridgeUnexpected(Reflect::BridgeErrorCode::ObjectRevoked,
                                                 "JS RPC endpoint has been unloaded");
            }
            if (!mCallable->canInvokeSyncHere()) {
                return Reflect::bridgeUnexpected(
                        Reflect::BridgeErrorCode::CrossThreadSyncCallForbidden,
                        "cannot synchronously invoke JavaScript CloverWire endpoint from a background thread");
            }
            auto reqBuf = Reflect::ByteBuffer::copyOf(requestFrame);
            auto reqVal = Reflect::toBridge(reqBuf);
            if (!reqVal) {
                return unexpected(std::move(reqVal).error());
            }
            std::array<Reflect::BridgeValue, 1> callArgs{std::move(*reqVal)};
            auto                                rawRet = mCallable->invoke(callArgs);
            if (!rawRet) {
                return unexpected(std::move(rawRet).error());
            }
            if (std::holds_alternative<Reflect::BridgeAsync>(rawRet->data)) {
                return Reflect::bridgeUnexpected(Reflect::BridgeErrorCode::PromiseReturnedToSyncCaller,
                                                 "JS CloverWire endpoint returned a Promise to a synchronous caller");
            }
            return bridgeValueToByteBuffer(*rawRet);
        }

        [[nodiscard]] auto invokeWireAsync(std::vector<std::uint8_t> requestFrame) -> Reflect::BridgeAsync override {
            auto outState = std::make_shared<Reflect::BridgeAsyncState>();
            if (!mIsWire) {
                outState->reject(Reflect::bridgeError(Reflect::BridgeErrorCode::SchemaMismatch,
                                                      "JS RPC endpoint was not registered with { wire: true }"));
                return outState;
            }
            if (!alive()) {
                outState->reject(Reflect::bridgeError(Reflect::BridgeErrorCode::ObjectRevoked,
                                                      "JS RPC endpoint has been unloaded"));
                return outState;
            }
            auto reqBuf = Reflect::ByteBuffer::copyOf(std::span<const std::uint8_t>{requestFrame});
            auto reqVal = Reflect::toBridge(reqBuf);
            if (!reqVal) {
                outState->reject(std::move(reqVal).error());
                return outState;
            }
            std::vector<Reflect::BridgeValue> callArgs;
            callArgs.push_back(std::move(*reqVal));
            auto inner = mCallable->invokeAsync(std::move(callArgs));
            inner->then([outState](const Expected<Reflect::BridgeValue>& outcome) {
                if (!outcome) {
                    outState->reject(outcome.error());
                    return;
                }
                auto buf = bridgeValueToByteBuffer(*outcome);
                if (!buf) {
                    outState->reject(std::move(buf).error());
                    return;
                }
                if (auto bv = Reflect::toBridge(*buf); bv) {
                    outState->resolve(std::move(*bv));
                } else {
                    outState->reject(std::move(bv).error());
                }
            });
            return outState;
        }

    private:
        std::string             mOwnerKey;
        Bridge::HandleOptions   mOptions;
        bool                    mIsWire{false};
        Reflect::BridgeCallable mCallable;
        std::atomic<bool>       mAlive{true};
    };

    class JsStreamSubscriber final : public Bridge::Detail::StreamSubscriberImpl {
    public:
        JsStreamSubscriber(JsRuntime::State::SelfCell* stateCell,
                           std::string                 ownerKey,
                           JsStreamBatchCallback       callback) noexcept
            : mStateCell(stateCell), mOwnerKey(std::move(ownerKey)), mCallback(std::move(callback)) {}

        [[nodiscard]] auto ownerKey() const noexcept -> std::string_view override {
            return mOwnerKey;
        }

        [[nodiscard]] bool wantsJsThread() const noexcept override {
            return true;
        }

        [[nodiscard]] bool alive() const noexcept override {
            return mAlive.load(std::memory_order_acquire) && mCallback.valid();
        }

        void revoke() noexcept override {
            mAlive.store(false, std::memory_order_release);
        }

        void onBatch(const std::span<const Bridge::Detail::StreamItemPtr> batch) override {
            if (!alive() || batch.empty()) {
                return;
            }
            auto* const live = mStateCell != nullptr ? mStateCell->state.load(std::memory_order_acquire) : nullptr;
            if (live == nullptr || !live->isAttached() || !live->isOnMainThread()) {
                return;
            }
            v8::Isolate* const isolate = live->mIsolate;
            if (isolate == nullptr) {
                return;
            }
            const v8::Isolate::Scope isolateScope(isolate);
            const v8::HandleScope    handleScope(isolate);
            const auto               context = live->mContext.Get(isolate);
            const v8::Context::Scope contextScope(context);
            if (!alive() || !mCallback.belongsTo(isolate)) {
                return;
            }
            const auto fnVal = mCallback.local(isolate);
            if (fnVal.IsEmpty() || !fnVal->IsFunction()) {
                return;
            }
            std::vector<v8::Local<v8::Value>> jsItems;
            jsItems.reserve(batch.size());
            for (const auto& itemPtr: batch) {
                if (!itemPtr) {
                    continue;
                }
                auto bv = itemPtr->ensureBridgeValue();
                if (!bv) {
                    continue;
                }
                if (auto jsVal = bridgeValueToV8(isolate, context, **bv); jsVal) {
                    jsItems.push_back(*jsVal);
                }
            }
            if (jsItems.empty()) {
                return;
            }
            const v8::TryCatch   tryCatch(isolate);
            v8::Local<v8::Value> argv[1]{
                    v8::Array::New(isolate, jsItems.data(), jsItems.size()),
            };
            (void) fnVal.As<v8::Function>()->Call(context, v8::Undefined(isolate), 1, argv);
        }

    private:
        JsRuntime::State::SelfCell* mStateCell{nullptr};
        std::string                 mOwnerKey;
        JsStreamBatchCallback       mCallback;
        std::atomic<bool>           mAlive{true};
    };

    [[nodiscard]] auto marshalJsCallArgs(v8::Isolate*                   isolate,
                                         const v8::Local<v8::Context>   context,
                                         const std::string_view         callerOwner,
                                         const std::string_view         targetPlugin,
                                         const std::string_view         endpointName,
                                         const Alka::Rest<Alka::Value>& jsArgs,
                                         Reflect::BorrowLease* const    activeLease,
                                         const bool forceSnapshot) -> Expected<std::vector<Reflect::BridgeValue>> {
        bool       needsSnapshot = false;
        const auto schema =
                Bridge::Detail::lookupRpcSchemaImpl(callerOwner, targetPlugin, endpointName, &needsSnapshot);
        if (forceSnapshot) {
            needsSnapshot = true;
        }

        std::vector<Reflect::BridgeValue> packed;
        packed.reserve(jsArgs.size());
        for (std::size_t i = 0; i < jsArgs.size(); ++i) {
            const auto                 rawVal = jsArgs[i].valid() && jsArgs[i].belongsTo(isolate)
                                                        ? jsArgs[i].local(isolate)
                                                        : v8::Undefined(isolate).As<v8::Value>();
            const Reflect::TypeSchema* paramSchema =
                    (schema != nullptr && i < schema->paramTypes.size()) ? schema->paramTypes[i] : nullptr;
            auto converted = (paramSchema != nullptr || needsSnapshot)
                                     ? bridgeValueFromV8WithSchema(
                                               isolate, context, rawVal, paramSchema, activeLease, needsSnapshot)
                                     : bridgeValueFromV8(isolate, context, rawVal, activeLease);
            if (!converted) {
                return unexpected(
                        Reflect::prependErrorPath(std::move(converted).error(), "arg[" + std::to_string(i) + "]"));
            }
            packed.push_back(std::move(*converted));
        }
        return packed;
    }

    [[nodiscard]] auto invokeJsGetValue(const Alka::CallInfo&  call,
                                        const std::string_view callerOwner,
                                        const std::string_view targetPlugin,
                                        const std::string_view name) -> Alka::Value {
        v8::Isolate* const isolate = call.mIsolate != nullptr ? call.mIsolate : v8::Isolate::GetCurrent();
        const auto         context = !call.mContext.IsEmpty() ? call.mContext : isolate->GetCurrentContext();
        const auto         raw     = Bridge::Detail::getValueImpl(callerOwner, targetPlugin, name);
        if (!raw) {
            throw Alka::JsException(raw.error().message);
        }
        const auto jsVal = bridgeValueToV8(isolate, context, *raw);
        if (!jsVal) {
            throw Alka::JsException(jsVal.error().message);
        }
        Alka::ConvertCtx cx{isolate, context};
        return Alka::Value{cx, *jsVal};
    }

    [[nodiscard]] auto invokeJsRpcAsync(const Alka::CallInfo&          call,
                                        const std::string_view         callerOwner,
                                        const std::string_view         targetPlugin,
                                        const std::string_view         name,
                                        const Alka::Rest<Alka::Value>& args) -> JsPromiseAny {
        v8::Isolate* const isolate = call.mIsolate != nullptr ? call.mIsolate : v8::Isolate::GetCurrent();
        const auto         context = !call.mContext.IsEmpty() ? call.mContext : isolate->GetCurrentContext();
        Alka::ConvertCtx   cx{isolate, context};

        Reflect::BridgeAsync asyncState;
        auto packed = marshalJsCallArgs(isolate, context, callerOwner, targetPlugin, name, args, nullptr, false);
        if (!packed) {
            asyncState = std::make_shared<Reflect::BridgeAsyncState>();
            asyncState->reject(std::move(packed).error());
        } else {
            asyncState = Bridge::Detail::callRpcAsyncImpl(callerOwner, targetPlugin, name, std::move(*packed));
        }
        auto jsPromise = bridgeValueToV8(isolate, context, Reflect::BridgeValue{std::move(asyncState)});
        if (!jsPromise) {
            throw Alka::JsException(jsPromise.error().message);
        }
        return JsPromiseAny{cx, *jsPromise};
    }

    [[nodiscard]] auto invokeJsRpcSync(const Alka::CallInfo&          call,
                                       const std::string_view         callerOwner,
                                       const std::string_view         targetPlugin,
                                       const std::string_view         name,
                                       const Alka::Rest<Alka::Value>& args) -> Alka::Value {
        v8::Isolate* const isolate = call.mIsolate != nullptr ? call.mIsolate : v8::Isolate::GetCurrent();
        const auto         context = !call.mContext.IsEmpty() ? call.mContext : isolate->GetCurrentContext();
        const Reflect::BorrowScopeGuard borrowScope;

        auto packed = marshalJsCallArgs(
                isolate, context, callerOwner, targetPlugin, name, args, borrowScope.lease().get(), false);
        if (!packed) {
            throw Alka::JsException(packed.error().message);
        }
        const auto ret =
                Bridge::Detail::callRpcSyncImpl(callerOwner, targetPlugin, name, *packed, borrowScope.lease().get());
        if (!ret) {
            throw Alka::JsException(ret.error().message);
        }
        if (std::holds_alternative<Reflect::BridgeAsync>(ret->data)) {
            throw Alka::JsException("RPC endpoint '" + std::string(name) +
                                    "' returned a Promise; use call() instead of callSync()");
        }
        const auto jsRet = bridgeValueToV8(isolate, context, *ret);
        if (!jsRet) {
            throw Alka::JsException(jsRet.error().message);
        }
        Alka::ConvertCtx cx{isolate, context};
        return Alka::Value{cx, *jsRet};
    }

    [[nodiscard]] auto invokeJsWireAsync(const Alka::CallInfo&  call,
                                         const std::string_view callerOwner,
                                         const std::string_view targetPlugin,
                                         const std::string_view name,
                                         const JsBytesView&     frame) -> JsPromiseBytes {
        v8::Isolate* const isolate = call.mIsolate != nullptr ? call.mIsolate : v8::Isolate::GetCurrent();
        const auto         context = !call.mContext.IsEmpty() ? call.mContext : isolate->GetCurrentContext();
        const std::span<const std::uint8_t> span{reinterpret_cast<const std::uint8_t*>(frame.data()), frame.size()};
        auto asyncState = Bridge::Detail::callRpcWireAsyncImpl(callerOwner, targetPlugin, name, span);
        auto jsPromise  = bridgeValueToV8(isolate, context, Reflect::BridgeValue{std::move(asyncState)});
        if (!jsPromise) {
            throw Alka::JsException(jsPromise.error().message);
        }
        Alka::ConvertCtx cx{isolate, context};
        return JsPromiseBytes{cx, *jsPromise};
    }

    [[nodiscard]] auto invokeJsWireSync(const Alka::CallInfo&  call,
                                        const std::string_view callerOwner,
                                        const std::string_view targetPlugin,
                                        const std::string_view name,
                                        const JsBytesView&     frame) -> JsBytesView {
        v8::Isolate* const isolate = call.mIsolate != nullptr ? call.mIsolate : v8::Isolate::GetCurrent();
        const auto         context = !call.mContext.IsEmpty() ? call.mContext : isolate->GetCurrentContext();
        const std::span<const std::uint8_t> span{reinterpret_cast<const std::uint8_t*>(frame.data()), frame.size()};
        const auto out = Bridge::Detail::callRpcWireImpl(callerOwner, targetPlugin, name, span);
        if (!out) {
            throw Alka::JsException(out.error().message);
        }
        const auto bv = Reflect::toBridge(*out);
        if (!bv) {
            throw Alka::JsException(bv.error().message);
        }
        const auto jsVal = bridgeValueToV8(isolate, context, *bv);
        if (!jsVal) {
            throw Alka::JsException(jsVal.error().message);
        }
        Alka::ConvertCtx cx{isolate, context};
        auto             view = Alka::fromJs<JsBytesView>(cx, *jsVal);
        if (!view) {
            throw Alka::JsException(view.error().message());
        }
        return std::move(*view);
    }

    void invokeJsPushStream(const Alka::CallInfo&  call,
                            const std::string_view callerOwner,
                            const std::string_view targetPlugin,
                            const std::string_view name,
                            const Alka::Value&     item) {
        v8::Isolate* const isolate = call.mIsolate != nullptr ? call.mIsolate : v8::Isolate::GetCurrent();
        const auto         context = !call.mContext.IsEmpty() ? call.mContext : isolate->GetCurrentContext();
        const auto         backend = Bridge::Detail::openStreamImpl(callerOwner, targetPlugin, name);
        if (!backend) {
            throw Alka::JsException(backend.error().message);
        }
        const auto rawVal =
                item.valid() && item.belongsTo(isolate) ? item.local(isolate) : v8::Undefined(isolate).As<v8::Value>();
        auto converted = bridgeValueFromV8WithSchema(isolate, context, rawVal, nullptr, nullptr, /*snapshot=*/true);
        if (!converted) {
            throw Alka::JsException(converted.error().message);
        }
        auto streamItem = std::make_shared<const Bridge::Detail::StreamItem>(std::move(*converted));
        if (const auto pushed = (*backend)->pushItem(std::move(streamItem)); !pushed) {
            throw Alka::JsException(pushed.error().message);
        }
    }

    [[nodiscard]] auto invokeJsSharedMemory(const Alka::CallInfo&                              call,
                                            const std::string_view                             callerOwner,
                                            const std::string_view                             targetPlugin,
                                            const std::string_view                             name,
                                            const double                                       byteLength,
                                            const std::optional<BridgeSharedMemoryOptionsDto>& options,
                                            const bool defaultCreate) -> JsSharedArrayBuffer {
        v8::Isolate* const isolate    = call.mIsolate != nullptr ? call.mIsolate : v8::Isolate::GetCurrent();
        const auto         context    = !call.mContext.IsEmpty() ? call.mContext : isolate->GetCurrentContext();
        const auto         defaultVis = targetPlugin.empty() ? Bridge::Visibility::Private : Bridge::Visibility::Public;
        Bridge::SharedMemoryOptions opts{
                .visibility = options && options->visibility ? static_cast<Bridge::Visibility>(*options->visibility)
                                                             : defaultVis,
                .create     = options && options->create ? *options->create : defaultCreate,
        };
        const std::size_t size = byteLength > 0.0 ? static_cast<std::size_t>(byteLength) : 0;
        const auto        buf  = Bridge::Detail::openSharedMemoryImpl(callerOwner, targetPlugin, name, size, opts);
        if (!buf) {
            throw Alka::JsException(buf.error().message);
        }
        const auto sab = sharedByteBufferToV8(isolate, *buf);
        if (!sab) {
            throw Alka::JsException(sab.error().message);
        }
        Alka::ConvertCtx cx{isolate, context};
        return JsSharedArrayBuffer{cx, *sab};
    }

    struct StateBindings {
        std::unique_ptr<PluginManagerApi>                               pluginManager;
        std::unique_ptr<PacketApi>                                      packet;
        std::unordered_map<std::string, std::unique_ptr<JsLogger>>      loggers;
        std::unordered_map<std::string, std::unique_ptr<EventsApi>>     events;      // keyed by owner name
        std::unordered_map<std::string, std::unique_ptr<BridgeApi>>     bridges;     // keyed by owner name
        std::unordered_map<std::string, std::unique_ptr<BridgePeerApi>> bridgePeers; // keyed by caller + '\0' + target
    };

    std::mutex gMutex;

    auto registry() -> std::unordered_map<JsRuntime::State*, StateBindings>& {
        static std::unordered_map<JsRuntime::State*, StateBindings> instances;
        return instances;
    }

    template <class Api>
    auto toJsValue(const v8::Local<v8::Context> context, Api* api) -> v8::Local<v8::Value> {
        Alka::ConvertCtx cx{v8::Isolate::GetCurrent(), context};
        return Alka::toJs(cx, api);
    }

    template <class Api, class Factory>
    auto mintSingleton(std::unique_ptr<Api> StateBindings::* slot,
                       const v8::Local<v8::Context>          context,
                       JsRuntime::State&                     state,
                       Factory&&                             make) -> v8::Local<v8::Value> {
        Api* api = nullptr;
        {
            const std::lock_guard lock(gMutex);
            auto&                 slotRef = registry()[&state].*slot;
            if (!slotRef) {
                slotRef = make();
            }
            api = slotRef.get();
        }
        return toJsValue(context, api);
    }

    template <class Api, class Factory>
    auto mintKeyed(std::unordered_map<std::string, std::unique_ptr<Api>> StateBindings::* map,
                   const v8::Local<v8::Context>                                           context,
                   JsRuntime::State&                                                      state,
                   const std::string&                                                     key,
                   Factory&& make) -> v8::Local<v8::Value> {
        Api* api = nullptr;
        {
            const std::lock_guard lock(gMutex);
            auto&                 slot = registry()[&state].*map;
            auto                  it   = slot.find(key);
            if (it == slot.end()) {
                it = slot.emplace(key, make()).first;
            }
            api = it->second.get();
        }
        return toJsValue(context, api);
    }

} // namespace

bool BridgePeerApi::has(std::string name) const {
    return Bridge::Detail::hasValueImpl(mCallerOwner, mTargetPlugin, name);
}

auto BridgePeerApi::get(const Alka::CallInfo& call, std::string name) const -> Alka::Value {
    return invokeJsGetValue(call, mCallerOwner, mTargetPlugin, name);
}

auto BridgePeerApi::call(const Alka::CallInfo& call, std::string name, Alka::Rest<Alka::Value> args) const
        -> JsPromiseAny {
    return invokeJsRpcAsync(call, mCallerOwner, mTargetPlugin, name, args);
}

auto BridgePeerApi::callSync(const Alka::CallInfo& call, std::string name, Alka::Rest<Alka::Value> args) const
        -> Alka::Value {
    return invokeJsRpcSync(call, mCallerOwner, mTargetPlugin, name, args);
}

auto BridgePeerApi::callWire(const Alka::CallInfo& call, std::string name, JsBytesView frame) const -> JsPromiseBytes {
    return invokeJsWireAsync(call, mCallerOwner, mTargetPlugin, name, frame);
}

auto BridgePeerApi::callWireSync(const Alka::CallInfo& call, std::string name, JsBytesView frame) const -> JsBytesView {
    return invokeJsWireSync(call, mCallerOwner, mTargetPlugin, name, frame);
}

void BridgePeerApi::pushStream(const Alka::CallInfo& call, std::string name, Alka::Value item) const {
    invokeJsPushStream(call, mCallerOwner, mTargetPlugin, name, item);
}

auto BridgePeerApi::subscribe(std::string name, JsStreamBatchCallback onBatch) const -> double {
    if (mState == nullptr || !onBatch.valid()) {
        return 0.0;
    }
    auto       sub = std::make_shared<JsStreamSubscriber>(mState->selfCell(), mCallerOwner, std::move(onBatch));
    const auto id  = Bridge::Detail::subscribeStreamImpl(mCallerOwner, mTargetPlugin, name, std::move(sub));
    if (!id) {
        throw Alka::JsException(id.error().message);
    }
    return static_cast<double>(*id);
}

bool BridgePeerApi::unsubscribe(const double id) const {
    if (!(id > 0.0)) {
        return false;
    }
    return Bridge::Detail::unsubscribeStreamImpl(static_cast<Bridge::BridgeHandleId>(id));
}

auto BridgePeerApi::sharedMemory(const Alka::CallInfo&                       call,
                                 std::string                                 name,
                                 const double                                byteLength,
                                 std::optional<BridgeSharedMemoryOptionsDto> options) const -> JsSharedArrayBuffer {
    return invokeJsSharedMemory(call, mCallerOwner, mTargetPlugin, name, byteLength, options, /*defaultCreate=*/false);
}

void BridgeApi::expose(const Alka::CallInfo&                 call,
                       std::string                           name,
                       Alka::Value                           value,
                       std::optional<BridgeExposeOptionsDto> options) {
    v8::Isolate* const isolate = call.mIsolate != nullptr ? call.mIsolate : v8::Isolate::GetCurrent();
    const auto         context = !call.mContext.IsEmpty() ? call.mContext : isolate->GetCurrentContext();
    const auto         rawVal =
            value.valid() && value.belongsTo(isolate) ? value.local(isolate) : v8::Undefined(isolate).As<v8::Value>();
    auto bv = bridgeValueFromV8(isolate, context, rawVal);
    if (!bv) {
        throw Alka::JsException(bv.error().message);
    }
    Bridge::ExposeOptions opts{
            .visibility = options && options->visibility ? static_cast<Bridge::Visibility>(*options->visibility)
                                                         : Bridge::Visibility::Private,
            .overwrite  = !options || !options->overwrite || *options->overwrite,
    };
    if (const auto exposed = Bridge::Detail::exposeValueImpl(mOwnerName, name, std::move(*bv), opts); !exposed) {
        throw Alka::JsException(exposed.error().message);
    }
}

bool BridgeApi::unexpose(std::string name) {
    return Bridge::Detail::unexposeValueImpl(mOwnerName, name);
}

bool BridgeApi::has(std::string name) const {
    return Bridge::Detail::hasValueImpl(mOwnerName, {}, name);
}

auto BridgeApi::get(const Alka::CallInfo& call, std::string name) const -> Alka::Value {
    return invokeJsGetValue(call, mOwnerName, {}, name);
}

auto BridgeApi::handle(std::string name, JsEventCallback callback, std::optional<BridgeHandleOptionsDto> options)
        -> double {
    if (mState == nullptr || !callback.valid()) {
        return 0.0;
    }
    v8::Isolate* const isolate = v8::Isolate::GetCurrent();
    const auto         context = isolate->GetCurrentContext();
    if (!callback.belongsTo(isolate)) {
        throw Alka::JsException("callback belongs to a different V8 Isolate");
    }
    auto bv = bridgeValueFromV8(isolate, context, callback.local(isolate));
    if (!bv || !std::holds_alternative<Reflect::BridgeCallable>(bv->data)) {
        throw Alka::JsException("expected function callback for Bridge.handle");
    }

    Bridge::HandleOptions opts{
            .visibility = options && options->visibility ? static_cast<Bridge::Visibility>(*options->visibility)
                                                         : Bridge::Visibility::Private,
            .exposure   = options && options->exposure ? static_cast<Bridge::Exposure>(*options->exposure)
                                                       : Bridge::Exposure::MainOnly,
            .execution  = options && options->execution ? static_cast<Bridge::ExecutionPolicy>(*options->execution)
                                                        : Bridge::ExecutionPolicy::JsThread,
            .overwrite  = !options || !options->overwrite || *options->overwrite,
    };
    const bool isWire = options && options->wire && *options->wire;

    auto endpoint = std::make_shared<JsRpcEndpoint>(
            mOwnerName, opts, isWire, std::get<Reflect::BridgeCallable>(std::move(bv->data)));
    const auto id = Bridge::Detail::registerRpcImpl(mOwnerName, name, std::move(endpoint));
    if (!id) {
        throw Alka::JsException(id.error().message);
    }
    return static_cast<double>(*id);
}

bool BridgeApi::unhandle(std::variant<double, std::string> idOrName) {
    if (const auto* idPtr = std::get_if<double>(&idOrName)) {
        if (!(*idPtr > 0.0)) {
            return false;
        }
        return Bridge::Detail::unregisterRpcByIdImpl(static_cast<Bridge::BridgeHandleId>(*idPtr));
    }
    return Bridge::Detail::unregisterRpcByNameImpl(mOwnerName, std::get<std::string>(idOrName));
}

auto BridgeApi::call(const Alka::CallInfo& call, std::string name, Alka::Rest<Alka::Value> args) const -> JsPromiseAny {
    return invokeJsRpcAsync(call, mOwnerName, {}, name, args);
}

auto BridgeApi::callSync(const Alka::CallInfo& call, std::string name, Alka::Rest<Alka::Value> args) const
        -> Alka::Value {
    return invokeJsRpcSync(call, mOwnerName, {}, name, args);
}

auto BridgeApi::callWire(const Alka::CallInfo& call, std::string name, JsBytesView frame) const -> JsPromiseBytes {
    return invokeJsWireAsync(call, mOwnerName, {}, name, frame);
}

auto BridgeApi::callWireSync(const Alka::CallInfo& call, std::string name, JsBytesView frame) const -> JsBytesView {
    return invokeJsWireSync(call, mOwnerName, {}, name, frame);
}

void BridgeApi::createStream(std::string name, std::optional<BridgeStreamOptionsDto> options) {
    Bridge::StreamOptions opts{
            .visibility   = options && options->visibility ? static_cast<Bridge::Visibility>(*options->visibility)
                                                           : Bridge::Visibility::Private,
            .exposure     = options && options->exposure ? static_cast<Bridge::Exposure>(*options->exposure)
                                                         : Bridge::Exposure::MainOnly,
            .capacity     = options && options->capacity && *options->capacity > 0.0
                                    ? static_cast<std::size_t>(*options->capacity)
                                    : 1024,
            .maxBatchSize = options && options->maxBatchSize && *options->maxBatchSize > 0.0
                                    ? static_cast<std::size_t>(*options->maxBatchSize)
                                    : 64,
            .overflow     = options && options->overflow ? static_cast<Bridge::OverflowPolicy>(*options->overflow)
                                                         : Bridge::OverflowPolicy::DropOldest,
            .overwrite    = !options || !options->overwrite || *options->overwrite,
    };
    if (const auto created = Bridge::Detail::createStreamImpl(mOwnerName, name, opts); !created) {
        throw Alka::JsException(created.error().message);
    }
}

void BridgeApi::pushStream(const Alka::CallInfo& call, std::string name, Alka::Value item) const {
    invokeJsPushStream(call, mOwnerName, {}, name, item);
}

bool BridgeApi::closeStream(std::string name) {
    if (auto br = Manager::getInstance().getModule<BridgeRuntime>()) {
        return br->closeStreamByName(mOwnerName, name);
    }
    return false;
}

auto BridgeApi::subscribe(std::string name, JsStreamBatchCallback onBatch) const -> double {
    if (mState == nullptr || !onBatch.valid()) {
        return 0.0;
    }
    auto       sub = std::make_shared<JsStreamSubscriber>(mState->selfCell(), mOwnerName, std::move(onBatch));
    const auto id  = Bridge::Detail::subscribeStreamImpl(mOwnerName, {}, name, std::move(sub));
    if (!id) {
        throw Alka::JsException(id.error().message);
    }
    return static_cast<double>(*id);
}

bool BridgeApi::unsubscribe(const double id) const {
    if (!(id > 0.0)) {
        return false;
    }
    return Bridge::Detail::unsubscribeStreamImpl(static_cast<Bridge::BridgeHandleId>(id));
}

auto BridgeApi::sharedMemory(const Alka::CallInfo&                       call,
                             std::string                                 name,
                             const double                                byteLength,
                             std::optional<BridgeSharedMemoryOptionsDto> options) const -> JsSharedArrayBuffer {
    return invokeJsSharedMemory(call, mOwnerName, {}, name, byteLength, options, /*defaultCreate=*/true);
}

auto BridgeApi::peer(std::string pluginName) -> BridgePeerApi* {
    if (mState == nullptr) {
        return nullptr;
    }
    if (pluginName.empty()) {
        throw Alka::JsException("peer plugin name cannot be empty");
    }
    std::string key;
    key.reserve(mOwnerName.size() + 1 + pluginName.size());
    key.append(mOwnerName);
    key.push_back('\0');
    key.append(pluginName);

    const std::lock_guard lock(gMutex);
    auto&                 peers = registry()[mState].bridgePeers;
    auto                  it    = peers.find(key);
    if (it == peers.end()) {
        it = peers.emplace(std::move(key), std::make_unique<BridgePeerApi>(mState, mOwnerName, std::move(pluginName)))
                     .first;
    }
    return it->second.get();
}

void ensureAlkaClasses(v8::Isolate* isolate) {
    const v8::HandleScope scope(isolate);
    Alka::registerClass<JsLogger, PluginManagerApi, EventsApi, BridgePeerApi, BridgeApi, PacketApi, JsEventControl>(
            isolate);
}

auto mintPluginManager(const v8::Local<v8::Context> context, JsRuntime::State& state) -> v8::Local<v8::Value> {
    return mintSingleton(
            &StateBindings::pluginManager, context, state, [&] { return std::make_unique<PluginManagerApi>(&state); });
}

auto mintPacket(const v8::Local<v8::Context> context, JsRuntime::State& state) -> v8::Local<v8::Value> {
    return mintSingleton(&StateBindings::packet, context, state, [&] { return std::make_unique<PacketApi>(&state); });
}

auto mintLogger(const v8::Local<v8::Context> context, JsRuntime::State& state, const std::string& scope)
        -> v8::Local<v8::Value> {
    return mintKeyed(&StateBindings::loggers, context, state, scope, [&] {
        return std::make_unique<JsLogger>(state.resolveLogger(scope));
    });
}

auto mintEvents(const v8::Local<v8::Context> context, JsRuntime::State& state, const std::string& ownerName)
        -> v8::Local<v8::Value> {
    return mintKeyed(&StateBindings::events, context, state, ownerName, [&] {
        return std::make_unique<EventsApi>(&state, ownerName);
    });
}

auto mintBridge(const v8::Local<v8::Context> context, JsRuntime::State& state, const std::string& ownerName)
        -> v8::Local<v8::Value> {
    return mintKeyed(&StateBindings::bridges, context, state, ownerName, [&] {
        return std::make_unique<BridgeApi>(&state, ownerName);
    });
}

void clearBindings(JsRuntime::State& state) {
    const std::lock_guard lock(gMutex);
    registry().erase(&state);
}

} // namespace CloverNT::Core::Modules::bridge
