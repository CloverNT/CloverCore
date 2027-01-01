#include <CloverNT/API/HostEnv.hpp>
#include <CloverNT/Core/JsHost/EventDecoratorRegistry.hpp>
#include <CloverNT/Core/JsHost/ModuleResolver.hpp>
#include <CloverNT/Core/Nt/NtSubsystem.hpp>
#include <CloverNT/Core/Nt/Store/NtStore.hpp>
#include <CloverNT/Core/Platform/NodeEnvironment.hpp>
#include <CloverNT/Core/Utils/System.hpp>

#include <Alka/Js/Value.hpp>

#include <exception>
#include <mutex>
#include <string_view>
#include <unordered_map>

namespace CloverNT::Core::Nt {

namespace {

    constexpr std::string_view kNtMessageDecoratorSrc =
            "(function(ev) {\n"
            "  if (!ev || typeof ev !== 'object' || typeof ev.reply === 'function') return;\n"
            "  const peerOf = () => ({ chatType: ev.chatType, peerUid: ev.peerUid, guildId: '' });\n"
            "  Object.defineProperties(ev, {\n"
            "    reply: {\n"
            "      enumerable: false,\n"
            "      value: function(content, quoteSource = true) {\n"
            "        const msgApi = globalThis.clovernt && globalThis.clovernt.nt && globalThis.clovernt.nt.message;\n"
            "        if (!msgApi) return Promise.reject(new Error('QQNT message service unavailable'));\n"
            "        if (!quoteSource || !ev.msgId) {\n"
            "          return msgApi.sendMessage(peerOf(), content);\n"
            "        }\n"
            "        const replySeg = { type: 'reply', msgId: ev.msgId, msgSeq: ev.msgSeq };\n"
            "        const body = typeof content === 'string'\n"
            "          ? [{ type: 'text', text: content }]\n"
            "          : Array.isArray(content)\n"
            "            ? content\n"
            "            : (content && typeof content.build === 'function') ? content.build() : [content];\n"
            "        return msgApi.sendMessage(peerOf(), [replySeg, ...body]);\n"
            "      }\n"
            "    },\n"
            "    recall: {\n"
            "      enumerable: false,\n"
            "      value: function() {\n"
            "        const msgApi = globalThis.clovernt && globalThis.clovernt.nt && globalThis.clovernt.nt.message;\n"
            "        if (!msgApi) return Promise.reject(new Error('QQNT message service unavailable'));\n"
            "        return msgApi.recallMessage(peerOf(), ev.msgId);\n"
            "      }\n"
            "    },\n"
            "    react: {\n"
            "      enumerable: false,\n"
            "      value: function(emojiId, set = true) {\n"
            "        const msgApi = globalThis.clovernt && globalThis.clovernt.nt && globalThis.clovernt.nt.message;\n"
            "        if (!msgApi) return Promise.reject(new Error('QQNT message service unavailable'));\n"
            "        return msgApi.setEmojiLike(peerOf(), ev.msgId, String(emojiId), set);\n"
            "      }\n"
            "    }\n"
            "  });\n"
            "})";

    struct NtDecoratorCache {
        std::mutex                                    mutex;
        std::unordered_map<v8::Isolate*, Alka::Value> compiled;
    };

    auto MessageDecoratorCache() -> NtDecoratorCache& {
        static NtDecoratorCache sCache{};
        return sCache;
    }

    [[nodiscard]] bool IsNtMessageEventTopic(const std::string_view topic) noexcept {
        return topic == "clovernt:message" || topic == "clovernt:private-message" ||
               topic == "clovernt:group-message" || topic == "clovernt:temp-message";
    }

    void DecorateNtMessageEvent(v8::Isolate*                 isolate,
                                const v8::Local<v8::Context> context,
                                const std::string_view,
                                const v8::Local<v8::Value> arg0) {
        if (isolate == nullptr || arg0.IsEmpty() || !arg0->IsObject()) {
            return;
        }
        v8::Local<v8::Function> fn;
        {
            auto& [mutex, compiled] = MessageDecoratorCache();
            std::lock_guard lock(mutex);
            if (const auto it = compiled.find(isolate); it != compiled.end()) {
                if (const auto local = it->second.local(isolate); !local.IsEmpty() && local->IsFunction()) {
                    fn = local.As<v8::Function>();
                }
            }
        }
        if (fn.IsEmpty()) {
            const v8::TryCatch    tryCatch(isolate);
            v8::Local<v8::String> src;
            if (!v8::String::NewFromUtf8(isolate,
                                         kNtMessageDecoratorSrc.data(),
                                         v8::NewStringType::kNormal,
                                         kNtMessageDecoratorSrc.size())
                         .ToLocal(&src)) {
                return;
            }
            v8::Local<v8::Script> script;
            if (!v8::Script::Compile(context, src).ToLocal(&script)) {
                return;
            }
            v8::Local<v8::Value> fnVal;
            if (!script->Run(context).ToLocal(&fnVal) || !fnVal->IsFunction()) {
                return;
            }
            fn = fnVal.As<v8::Function>();
            Alka::ConvertCtx cx{isolate, context};
            Alka::Value      wrapped{cx, fn};
            auto& [mutex, compiled] = MessageDecoratorCache();
            std::lock_guard lock(mutex);
            compiled[isolate] = std::move(wrapped);
        }
        const v8::TryCatch   tryCatch(isolate);
        v8::Local<v8::Value> argv[1] = {arg0};
        (void) fn->Call(context, context->Global(), 1, argv);
    }

    void DisposeNtMessageDecorator(v8::Isolate* isolate) noexcept {
        {
            auto& [mutex, compiled] = MessageDecoratorCache();
            std::lock_guard lock(mutex);
            if (const auto it = compiled.find(isolate); it != compiled.end()) {
                Alka::Value doomed = std::move(it->second);
                compiled.erase(it);
            }
        }
    }

    void DisposeAllNtMessageDecorators() noexcept {
        std::unordered_map<v8::Isolate*, Alka::Value> doomed;
        {
            auto& [mutex, compiled] = MessageDecoratorCache();
            std::lock_guard lock(mutex);
            doomed.swap(compiled);
        }
    }

} // namespace

std::atomic<NtSubsystem*> NtSubsystem::sActive{nullptr};

NtSubsystem::NtSubsystem() : mIoPool(2), mEventRouter(mCorrelator), mSessionBridge(this) {}

NtSubsystem::~NtSubsystem() noexcept {
    if (mMessageEventDecoratorId != 0) {
        JsHost::UnregisterJsEventDecorator(mMessageEventDecoratorId);
        mMessageEventDecoratorId = 0;
    }
    DisposeAllNtMessageDecorators();
    JsHost::ModuleResolver::clearModuleObserversForName("wrapper.node");
    mPacketAdapter.stop();
    mSessionBridge.stopHeadless();
    mCorrelator.shutdown();
    mIoPool.shutdown();
    NtSubsystem* expected = this;
    (void) sActive.compare_exchange_strong(expected, nullptr, std::memory_order_acq_rel);
}

auto NtSubsystem::onLoad() -> Expected<void> {
    sActive.store(this, std::memory_order_release);
    if (mMessageEventDecoratorId == 0) {
        mMessageEventDecoratorId = JsHost::RegisterJsEventDecorator(
                &IsNtMessageEventTopic, &DecorateNtMessageEvent, &DisposeNtMessageDecorator);
    }
    return {};
}

auto NtSubsystem::onEnable() -> Expected<void> {
    if (Platform::NodeEnvironment::isPresent()) {
        onNodeEnvironmentAttached();
    }
    return {};
}

auto NtSubsystem::onDisable() -> Expected<void> {
    onNodeEnvironmentDetaching();
    mCorrelator.reset("NtSubsystem disabled");
    if (!Utils::System::IsProcessShuttingDown()) {
        NtStore::instance().reset();
    }
    return {};
}

auto NtSubsystem::onUnload() -> Expected<void> {
    if (mMessageEventDecoratorId != 0) {
        JsHost::UnregisterJsEventDecorator(mMessageEventDecoratorId);
        mMessageEventDecoratorId = 0;
    }
    DisposeAllNtMessageDecorators();
    JsHost::ModuleResolver::clearModuleObserversForName("wrapper.node");
    mPacketAdapter.stop();
    mSessionBridge.stopHeadless();
    mCorrelator.shutdown();
    mIoPool.shutdown();
    if (!Utils::System::IsProcessShuttingDown()) {
        NtStore::instance().reset();
    }
    NtSubsystem* expected = this;
    (void) sActive.compare_exchange_strong(expected, nullptr, std::memory_order_acq_rel);
    return {};
}

void NtSubsystem::onNodeEnvironmentAttached() {
    if (!Host::IsHeadless()) {
        mSessionBridge.installDesktopObserver();
    }
    mPacketAdapter.start();
}

void NtSubsystem::onNodeEnvironmentDetaching() noexcept {
    JsHost::ModuleResolver::clearModuleObserversForName("wrapper.node");
    mPacketAdapter.stop();
    mSessionBridge.stopHeadless();
}

auto NtSubsystem::Current() noexcept -> NtSubsystem* {
    return sActive.load(std::memory_order_acquire);
}

namespace {
    auto FallbackSubsystem() noexcept -> NtSubsystem& {
        static NtSubsystem sFallback{};
        return sFallback;
    }

    auto ActiveOrFallback() noexcept -> NtSubsystem& {
        if (auto* const active = NtSubsystem::Current(); active != nullptr) {
            return *active;
        }
        return FallbackSubsystem();
    }

} // namespace

auto NtSubsystem::IoPool() noexcept -> Utils::IoPool& {
    return ActiveOrFallback().ioPool();
}

auto NtSubsystem::Correlator() noexcept -> KernelCallbackCorrelator& {
    return ActiveOrFallback().correlator();
}

auto NtSubsystem::EventRouter() noexcept -> NtEventRouter& {
    return ActiveOrFallback().eventRouter();
}

auto NtSubsystem::SessionBridge() noexcept -> NtSessionBridge& {
    return ActiveOrFallback().sessionBridge();
}

auto NtSubsystem::Telemetry() noexcept -> UiTelemetrySimulator& {
    return ActiveOrFallback().telemetry();
}

} // namespace CloverNT::Core::Nt
