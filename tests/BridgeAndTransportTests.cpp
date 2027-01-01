#include "TestHarness.hpp"

#include <CloverNT/API/Bridge.hpp>
#include <CloverNT/API/Events/Event.hpp>
#include <CloverNT/API/Logger.hpp>
#include <CloverNT/API/Plugin/PluginManager.hpp>
#include <CloverNT/API/Reflect/Reflect.hpp>
#include <CloverNT/Core/Bridge/NativeBridgeIpc.hpp>
#include <CloverNT/Core/Plugin/PluginOwner.hpp>
#include <CloverNT/Core/Renderer/RendererNativeLibs.hpp>
#include <CloverNT/Core/Subsystems/BridgeRuntime.hpp>
#include <CloverNT/Core/Subsystems/EventRuntime.hpp>
#include <CloverNT/Core/Subsystems/SubsystemManager.hpp>

#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdint>
#include <cstring>
#include <exception>
#include <functional>
#include <iostream>
#include <latch>
#include <map>
#include <memory>
#include <mutex>
#include <numbers>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <tuple>
#include <utility>
#include <variant>
#include <vector>

namespace {
thread_local std::shared_ptr<CloverNT::Plugin::Plugin> gCurrentTestPlugin;
} // namespace

namespace CloverNT::Plugin {
auto PluginManager::currentPlugin() -> std::shared_ptr<Plugin> {
    return gCurrentTestPlugin;
}
} // namespace CloverNT::Plugin

namespace {

struct WireSubPoint {
    std::int32_t x{};
    double       y{};
};

struct WireCrossLangSample {
    std::uint32_t              seq{};
    std::string                tag;
    std::optional<std::string> note;
    std::vector<float>         weights;
};

struct WireComplexPacket {
    std::int64_t                            id{};
    bool                                    active{false};
    std::string                             name;
    CloverNT::Reflect::ByteBuffer           rawBytes;
    CloverNT::Reflect::TypedBuffer<float>   spectrum;
    WireSubPoint                            origin{};
    std::optional<std::int32_t>             optCode;
    std::optional<std::string>              optLabel;
    std::vector<double>                     samples;
    std::map<std::string, std::int32_t>     counters;
    std::variant<std::int32_t, std::string> payload;
};

struct TelemetryFrame {
    std::uint64_t seq{};
    double        cpu{};
    std::string   unit;
};

class SharedCounterService {
public:
    explicit SharedCounterService(const std::int32_t initial = 0) : mValue(initial) {}

    [[nodiscard]] auto add(const std::int32_t delta) noexcept -> std::int32_t {
        return mValue.fetch_add(delta, std::memory_order_acq_rel) + delta;
    }

    [[nodiscard]] auto current() const noexcept -> std::int32_t {
        return mValue.load(std::memory_order_acquire);
    }

private:
    std::atomic<std::int32_t> mValue{0};
};

} // namespace

template <>
struct CloverNT::Reflect::Class<SharedCounterService> {
    static constexpr bool isReflected = true;
    static constexpr auto members =
            Members(Reflect::Method<&SharedCounterService::add>(), Reflect::Method<&SharedCounterService::current>());
};

namespace {

using namespace CloverNT;

void TestZeroCopyBuffersAndHotUnloadSafety() {
    auto hostBuf = Reflect::ByteBuffer::allocate(256);
    CHECK(hostBuf.valid());
    CHECK(hostBuf.size() == 256);
    CHECK(!hostBuf.isShared());
    CHECK(!hostBuf.isReadOnly());
    CHECK(reinterpret_cast<std::uintptr_t>(hostBuf.data()) % 64u == 0u);

    auto writable = hostBuf.writableSpan();
    CHECK(writable.has_value());
    for (std::size_t i = 0; i < writable->size(); ++i) {
        (*writable)[i] = static_cast<std::byte>(i & 0xFFu);
    }

    auto slice = hostBuf.slice(64, 32);
    CHECK(slice.valid());
    CHECK(slice.size() == 32);
    CHECK(slice.data() == hostBuf.data() + 64);
    CHECK(static_cast<std::uint8_t>(slice.span()[0]) == 64u);

    const auto ro = slice.asReadOnly();
    CHECK(ro.isReadOnly());
    const auto roWrite = ro.writableSpan();
    CHECK(!roWrite.has_value());
    CHECK(roWrite.error().code == static_cast<std::int32_t>(Reflect::BridgeErrorCode::ReadonlyViolation));

    auto f32 = Reflect::TypedBuffer<float>::allocate(8);
    CHECK(f32.alive());
    const float* rawPtr = f32.data();
    auto         fSpan  = f32.writableSpan();
    CHECK(fSpan.has_value());
    for (std::size_t i = 0; i < fSpan->size(); ++i) {
        (*fSpan)[i] = static_cast<float>(i) * 1.5f;
    }

    auto bridged = Reflect::ToBridge(f32);
    CHECK(bridged.has_value());
    CHECK(std::holds_alternative<Reflect::BridgeTypedBytes>(bridged->data));

    auto unbridged = Reflect::FromBridge<Reflect::TypedBuffer<float>>(*bridged);
    CHECK(unbridged.has_value());
    CHECK(unbridged->data() == rawPtr);
    CHECK(std::fabs(unbridged->span()[4] - 6.0f) < 1e-6f);

    auto                                  lease = std::make_shared<Reflect::BorrowLease>();
    constexpr std::array<std::uint8_t, 4> stackBytes{10, 20, 30, 40};
    Reflect::ByteView borrowedView{reinterpret_cast<const std::byte*>(stackBytes.data()), stackBytes.size(), lease};
    CHECK(borrowedView.span().has_value());
    lease->revoke();
    const auto expiredSpan = borrowedView.span();
    CHECK(!expiredSpan.has_value());
    CHECK(expiredSpan.error().code == static_cast<std::int32_t>(Reflect::BridgeErrorCode::BorrowExpired));

    alignas(64) std::array<std::uint8_t, 128> pluginSlab{};
    pluginSlab[0] = 0xAB;
    std::atomic deleterCalls{0};
    std::atomic detachHookCalls{0};

    Reflect::ByteBuffer extBuf;
    {
        const Reflect::ScopedOwnerPlugin ownerGuard{"HotPlugin#native"};
        extBuf = Reflect::ByteBuffer::wrapExternal(
                pluginSlab.data(), pluginSlab.size(), [&](const void* ptr, const std::size_t sz) {
                    if (ptr == pluginSlab.data() && sz == pluginSlab.size()) {
                        ++deleterCalls;
                    }
                });
        CHECK(extBuf.block() != nullptr);
        extBuf.block()->addRevokeHook([&] { ++detachHookCalls; });
    }

    CHECK(extBuf.alive());
    CHECK(extBuf.u8Span()[0] == 0xAB);

    Reflect::Detail::RevokePluginBufferBlocks("HotPlugin#ui");
    CHECK(extBuf.alive());
    CHECK(deleterCalls.load() == 0);

    Reflect::Detail::RevokePluginBufferBlocks("HotPlugin#native");
    CHECK(!extBuf.alive());
    CHECK(extBuf.empty());
    CHECK(detachHookCalls.load() == 1);
    CHECK(deleterCalls.load() == 1);
    const auto detachedWrite = extBuf.writableSpan();
    CHECK(!detachedWrite.has_value());
    CHECK(detachedWrite.error().code == static_cast<std::int32_t>(Reflect::BridgeErrorCode::BufferDetached));
}

void TestCloverWireCodecAndCrossLanguageHash() {
    const auto& sig = Reflect::WireCanonicalSignatureOf<WireCrossLangSample>();
    CHECK(sig == "struct{seq:u32;tag:str;note:opt<str>;weights:vec<f32>;}");

    const auto hash = Reflect::WireSchemaHashOf<WireCrossLangSample>();
    CHECK(hash == Reflect::Fnv1a64("struct{seq:u32;tag:str;note:opt<str>;weights:vec<f32>;}"));
    CHECK(hash != 0ULL);

    WireCrossLangSample sample{
            .seq     = 42,
            .tag     = "clover-wire",
            .note    = std::nullopt,
            .weights = {0.25f, 0.5f, 0.75f},
    };
    auto sampleFrame = Reflect::EncodeWire(sample);
    CHECK(sampleFrame.has_value());
    CHECK(sampleFrame->size() > Reflect::kWireHeaderBytes);

    auto sampleDecoded = Reflect::DecodeWire<WireCrossLangSample>(sampleFrame->span());
    CHECK(sampleDecoded.has_value());
    CHECK(sampleDecoded->seq == 42u);
    CHECK(sampleDecoded->tag == "clover-wire");
    CHECK(!sampleDecoded->note.has_value());
    CHECK(sampleDecoded->weights.size() == 3);
    CHECK(std::fabs(sampleDecoded->weights[1] - 0.5f) < 1e-6f);

    auto specRes = Reflect::TypedBuffer<float>::copyOf(std::array{1.0f, 2.0f, 4.0f, 8.0f});
    CHECK(specRes.alive());

    constexpr std::array<std::uint8_t, 3> rawArr{0xDE, 0xAD, 0xBE};
    WireComplexPacket                     pkt{
            .id       = -9876543210LL,
            .active   = true,
            .name     = "spectrum-frame",
            .rawBytes = Reflect::ByteBuffer::copyOf(std::span<const std::uint8_t>{rawArr}),
            .spectrum = std::move(specRes),
            .origin   = WireSubPoint{.x = -12, .y = std::numbers::pi},
            .optCode  = std::nullopt,
            .optLabel = std::string{"present-optional"},
            .samples  = {10.5, 20.25, 30.75},
            .counters = {{"alpha", 1}, {"beta", 2}},
            .payload  = std::string{"variant-text"},
    };

    auto encoded = Reflect::EncodeWire(pkt);
    CHECK(encoded.has_value());

    auto decoded = Reflect::DecodeWire<WireComplexPacket>(encoded->span());
    CHECK(decoded.has_value());
    CHECK(decoded->id == -9876543210LL);
    CHECK(decoded->active);
    CHECK(decoded->name == "spectrum-frame");
    CHECK(decoded->rawBytes.size() == 3);
    CHECK(decoded->rawBytes.u8Span()[1] == 0xAD);
    CHECK(decoded->spectrum.size() == 4);
    CHECK(std::fabs(decoded->spectrum.span()[3] - 8.0f) < 1e-6f);
    CHECK(decoded->origin.x == -12);
    CHECK(std::fabs(decoded->origin.y - std::numbers::pi) < 1e-9);
    CHECK(!decoded->optCode.has_value());
    CHECK(decoded->optLabel.has_value() && *decoded->optLabel == "present-optional");
    CHECK(decoded->samples.size() == 3);
    CHECK(decoded->counters.at("beta") == 2);
    CHECK(std::holds_alternative<std::string>(decoded->payload));
    CHECK(std::get<std::string>(decoded->payload) == "variant-text");

    auto wrongDecode = Reflect::DecodeWire<WireSubPoint>(encoded->span());
    CHECK(!wrongDecode.has_value());
    CHECK(wrongDecode.error().code == static_cast<std::int32_t>(Reflect::BridgeErrorCode::SchemaMismatch));

    const auto errFrame =
            Reflect::EncodeWireError(Reflect::BridgeError(Reflect::BridgeErrorCode::InvalidArgument, "bad input"));
    auto errDecode = Reflect::DecodeWire<WireSubPoint>(errFrame.span());
    CHECK(!errDecode.has_value());
    CHECK(errDecode.error().code == static_cast<std::int32_t>(Reflect::BridgeErrorCode::InvalidArgument));
    CHECK(errDecode.error().message.contains("bad input"));
}

void TestMixedPluginNamespaceVisibilityAndPeer() {
    auto counterSvc = std::make_shared<SharedCounterService>(10);

    std::vector<Bridge::ScopedHandle> handles;

    {
        const Reflect::ScopedOwnerPlugin coreOwner{"Mix#core"};
        CHECK(Bridge::Bridge::expose("counter", counterSvc).has_value());
        CHECK(Bridge::Bridge::expose("publicBanner",
                                     std::string{"CloverMixedV1"},
                                     Bridge::ExposeOptions{.visibility = Bridge::Visibility::Public})
                      .has_value());

        auto privRpc = Bridge::Bridge::handle(
                "secretCompute",
                [](const int a, const int b) { return a * 100 + b; },
                Bridge::HandleOptions{.visibility = Bridge::Visibility::Private});
        CHECK(privRpc.has_value());
        handles.push_back(std::move(*privRpc));

        auto pubRpc = Bridge::Bridge::handle(
                "publicPing",
                [](const std::string& who) { return "pong:" + who; },
                Bridge::HandleOptions{
                        .visibility = Bridge::Visibility::Public,
                        .exposure   = Bridge::Exposure::Renderer,
                });
        CHECK(pubRpc.has_value());
        handles.push_back(std::move(*pubRpc));
    }

    {
        const Reflect::ScopedOwnerPlugin uiOwner{"Mix#ui"};
        CHECK(Bridge::Bridge::has("counter"));
        auto svc = Bridge::Bridge::get<std::shared_ptr<SharedCounterService>>("counter");
        CHECK(svc.has_value() && *svc != nullptr);
        CHECK((*svc)->add(5) == 15);

        auto secretRes = Bridge::Bridge::call<int>("secretCompute", 3, 7);
        CHECK(secretRes.has_value() && *secretRes == 307);

        auto uiRpc = Bridge::Bridge::handle("uiOnly", [] { return 999; });
        CHECK(uiRpc.has_value());
        handles.push_back(std::move(*uiRpc));
    }

    CHECK(counterSvc->current() == 15);

    {
        const Reflect::ScopedOwnerPlugin outsider{"Outsider"};
        auto                             peer = Bridge::Bridge::peer("Mix");
        CHECK(!peer.has("counter"));
        CHECK(peer.has("publicBanner"));

        auto deniedGet = peer.get<std::shared_ptr<SharedCounterService>>("counter");
        CHECK(!deniedGet.has_value());
        CHECK(deniedGet.error().code == static_cast<std::int32_t>(Reflect::BridgeErrorCode::PermissionDenied));

        auto banner = peer.get<std::string>("publicBanner");
        CHECK(banner.has_value() && *banner == "CloverMixedV1");

        auto deniedRpc = peer.call<int>("secretCompute", 1, 2);
        CHECK(!deniedRpc.has_value());
        CHECK(deniedRpc.error().code == static_cast<std::int32_t>(Reflect::BridgeErrorCode::PermissionDenied));

        auto pubRes = peer.call<std::string>("publicPing", std::string{"outsider"});
        CHECK(pubRes.has_value() && *pubRes == "pong:outsider");
    }

    auto runtime = Core::Subsystems::SubsystemManager::getInstance().getSubsystem<Core::Subsystems::BridgeRuntime>();
    CHECK(static_cast<bool>(runtime));
    {
        std::vector<Reflect::BridgeValue> emptyArgs;
        const auto deniedRenderer = runtime->invokeFromRenderer("Mix", "secretCompute", emptyArgs)->wait();
        CHECK(!deniedRenderer.has_value());
        CHECK(deniedRenderer.error().code == static_cast<std::int32_t>(Reflect::BridgeErrorCode::PermissionDenied));

        std::vector pingArgs{Reflect::BridgeValue{std::string{"renderer-ui"}}};
        const auto  allowedRenderer = runtime->invokeFromRenderer("Mix", "publicPing", pingArgs)->wait();
        CHECK(allowedRenderer.has_value());
        CHECK(std::get<std::string>(allowedRenderer->data) == "pong:renderer-ui");
    }

    CHECK(Bridge::Bridge::clearPlugin("Mix#core").has_value());
    {
        const Reflect::ScopedOwnerPlugin uiOwner{"Mix#ui"};
        CHECK(!Bridge::Bridge::has("counter"));
        auto uiRes = Bridge::Bridge::call<int>("uiOnly");
        CHECK(uiRes.has_value() && *uiRes == 999);
    }

    CHECK(Bridge::Bridge::clearPlugin("Mix").has_value());
    {
        const Reflect::ScopedOwnerPlugin uiOwner{"Mix#ui"};
        auto                             gone = Bridge::Bridge::call<int>("uiOnly");
        CHECK(!gone.has_value());
        CHECK(gone.error().code == static_cast<std::int32_t>(Reflect::BridgeErrorCode::EndpointNotFound));
    }
}

void TestWorkerPoolAsyncAndAutomaticWireRpc() {
    const auto  mainThreadId = std::this_thread::get_id();
    std::atomic ranOffMainThread{false};

    std::vector<Bridge::ScopedHandle> handles;
    {
        const Reflect::ScopedOwnerPlugin owner{"ComputePlugin#native"};

        auto heavyId = Bridge::Bridge::handle(
                "heavySum",
                [&](const WireCrossLangSample& req) -> WireCrossLangSample {
                    if (std::this_thread::get_id() != mainThreadId) {
                        ranOffMainThread.store(true, std::memory_order_release);
                    }
                    float total = 0.0f;
                    for (const float w: req.weights) {
                        total += w;
                    }
                    return WireCrossLangSample{
                            .seq     = req.seq + 1,
                            .tag     = req.tag + ":done",
                            .note    = std::string{"ok"},
                            .weights = {total},
                    };
                },
                Bridge::HandleOptions{
                        .exposure  = Bridge::Exposure::Renderer,
                        .execution = Bridge::ExecutionPolicy::WorkerPool,
                });
        CHECK(heavyId.has_value());
        handles.push_back(std::move(*heavyId));

        auto asyncId = Bridge::Bridge::handle(
                "asyncMultiply",
                [](const std::int32_t a, const std::int32_t b) -> Reflect::Async<std::int32_t> {
                    auto [asyncVal, resolver] = Reflect::MakeAsync<std::int32_t>();
                    std::thread([resolver = std::move(resolver), a, b]() mutable { resolver.resolve(a * b); }).detach();
                    return std::move(asyncVal);
                },
                Bridge::HandleOptions{.exposure = Bridge::Exposure::Renderer});
        CHECK(asyncId.has_value());
        handles.push_back(std::move(*asyncId));
    }

    {
        const Reflect::ScopedOwnerPlugin caller{"ComputePlugin#ui"};
        WireCrossLangSample              req{
                .seq     = 100,
                .tag     = "job",
                .note    = std::nullopt,
                .weights = {1.5f, 2.5f, 6.0f},
        };
        auto res = Bridge::Bridge::callAsync<WireCrossLangSample>("heavySum", req).get();
        CHECK(res.has_value());
        CHECK(ranOffMainThread.load(std::memory_order_acquire));
        CHECK(res->seq == 101u);
        CHECK(res->tag == "job:done");
        CHECK(res->note.has_value() && *res->note == "ok");
        CHECK(res->weights.size() == 1 && std::fabs(res->weights[0] - 10.0f) < 1e-6f);

        auto reqFrame = Reflect::EncodeWireArgs(req);
        CHECK(reqFrame.has_value());

        auto runtime =
                Core::Subsystems::SubsystemManager::getInstance().getSubsystem<Core::Subsystems::BridgeRuntime>();
        CHECK(static_cast<bool>(runtime));
        const auto                u8 = reqFrame->u8Span();
        std::vector<std::uint8_t> frameVec{u8.begin(), u8.end()};
        auto respBv = runtime->invokeWireFromRenderer("ComputePlugin", "heavySum", std::move(frameVec))->wait();
        CHECK(respBv.has_value());
        auto respBuf = Reflect::FromBridge<Reflect::ByteBuffer>(*respBv);
        CHECK(respBuf.has_value());

        auto wireOut = Reflect::DecodeWire<WireCrossLangSample>(respBuf->span());
        CHECK(wireOut.has_value());
        CHECK(wireOut->seq == 101u);
        CHECK(std::fabs(wireOut->weights[0] - 10.0f) < 1e-6f);

        auto mulArgs = Reflect::EncodeWireArgs(std::int32_t{6}, std::int32_t{7});
        CHECK(mulArgs.has_value());
        auto mulWire = Bridge::Bridge::callWireAsync("asyncMultiply", mulArgs->u8Span()).get();
        CHECK(mulWire.has_value());
        auto mulDecoded = Reflect::DecodeWire<std::int32_t>(mulWire->span());
        CHECK(mulDecoded.has_value() && *mulDecoded == 42);
    }

    CHECK(Bridge::Bridge::clearPlugin("ComputePlugin").has_value());
    CHECK(Bridge::Bridge::waitPluginIdle("ComputePlugin").has_value());
}

void TestBoundedStreamsCoalescingAndSharedMemory() {
    auto runtime = Core::Subsystems::SubsystemManager::getInstance().getSubsystem<Core::Subsystems::BridgeRuntime>();
    CHECK(static_cast<bool>(runtime));

    std::mutex                        rxMutex;
    std::condition_variable           rxCv;
    std::vector<Reflect::BridgeValue> rendererReceived;

    struct CleanupGuard {
        Core::Subsystems::BridgeRuntime* rt{};
        ~CleanupGuard() {
            if (rt != nullptr) {
                rt->clearRendererStreamSink();
                rt->clearJsThreadDispatcher();
            }
            (void) Bridge::Bridge::clearPlugin("StreamMix");
            (void) Bridge::Bridge::waitPluginIdle("StreamMix");
        }
    } cleanup{&*runtime};

    runtime->setJsThreadDispatcher(
            [](const std::function<void()>& task) {
                if (task) {
                    task();
                }
                return true;
            },
            []() noexcept { return false; });

    runtime->setRendererStreamSink(
            [&](const Bridge::BridgeHandleId, const std::span<const Bridge::Detail::StreamItemPtr> batch) {
                std::scoped_lock lock(rxMutex);
                for (const auto& itemPtr: batch) {
                    if (!itemPtr) {
                        continue;
                    }
                    if (auto bv = itemPtr->ensureBridgeValue(); bv) {
                        rendererReceived.push_back(**bv);
                    }
                }
                rxCv.notify_all();
            });

    {
        std::vector<TelemetryFrame>      nativeReceived;
        const Reflect::ScopedOwnerPlugin coreOwner{"StreamMix#core"};
        auto                             streamRes =
                Bridge::Bridge::createStream<TelemetryFrame>("metrics",
                                                             Bridge::StreamOptions{
                                                                     .exposure     = Bridge::Exposure::Renderer,
                                                                     .capacity     = 16,
                                                                     .maxBatchSize = 8,
                                                                     .overflow     = Bridge::OverflowPolicy::DropOldest,
                                                             });
        CHECK(streamRes.has_value());

        const Reflect::ScopedOwnerPlugin uiOwner{"StreamMix#ui"};
        auto                             subId =
                Bridge::Bridge::subscribe<TelemetryFrame>("metrics", [&](const std::span<const TelemetryFrame> batch) {
                    std::scoped_lock lock(rxMutex);
                    nativeReceived.insert(nativeReceived.end(), batch.begin(), batch.end());
                    rxCv.notify_all();
                });
        CHECK(subId.has_value());

        auto rendererSubId = runtime->subscribeFromRenderer("StreamMix", "metrics");
        CHECK(rendererSubId.has_value());

        for (std::uint64_t i = 1; i <= 5; ++i) {
            CHECK(streamRes->push(TelemetryFrame{.seq = i, .cpu = static_cast<double>(i) * 10.0, .unit = "core"})
                          .has_value());
        }

        {
            std::unique_lock lock(rxMutex);
            CHECK(rxCv.wait_for(lock, std::chrono::seconds(3), [&] {
                return nativeReceived.size() == 5 && rendererReceived.size() == 5;
            }));
        }

        CHECK(nativeReceived.front().seq == 1u);
        CHECK(nativeReceived.back().seq == 5u);
        CHECK(rendererReceived.front().isObject());

        (void) runtime->unsubscribeFromRenderer(*rendererSubId);
        subId->reset();
        CHECK(Bridge::Bridge::clearPlugin("StreamMix").has_value());
        CHECK(Bridge::Bridge::waitPluginIdle("StreamMix").has_value());
    }

    {
        std::latch              firstBatchEntered{1};
        std::latch              releaseFirstBatch{1};
        std::vector<int>        coalescedItems;
        std::mutex              cMutex;
        std::condition_variable cCv;
        std::atomic             first{true};

        const Reflect::ScopedOwnerPlugin owner{"StreamMix#core"};
        auto                             latestStream =
                Bridge::Bridge::createStream<int>("latestOnly",
                                                  Bridge::StreamOptions{
                                                          .capacity = 2,
                                                          .overflow = Bridge::OverflowPolicy::CoalesceLatest,
                                                  });
        CHECK(latestStream.has_value());

        auto sub = Bridge::Bridge::subscribe<int>("latestOnly", [&](const std::span<const int> batch) {
            if (first.exchange(false)) {
                firstBatchEntered.count_down();
                releaseFirstBatch.wait();
            }
            std::scoped_lock lock(cMutex);
            coalescedItems.insert(coalescedItems.end(), batch.begin(), batch.end());
            cCv.notify_all();
        });
        CHECK(sub.has_value());

        // Trigger first batch on worker thread
        CHECK(latestStream->push(1).has_value());
        firstBatchEntered.wait();

        for (int v = 100; v <= 109; ++v) {
            CHECK(latestStream->push(v).has_value());
        }
        releaseFirstBatch.count_down();

        {
            std::unique_lock lock(cMutex);
            CHECK(cCv.wait_for(lock, std::chrono::seconds(3), [&] {
                return !coalescedItems.empty() && coalescedItems.back() == 109;
            }));
        }

        CHECK(coalescedItems.back() == 109);
        CHECK(coalescedItems.size() <= 4);

        sub->reset();
        CHECK(Bridge::Bridge::clearPlugin("StreamMix").has_value());
        CHECK(Bridge::Bridge::waitPluginIdle("StreamMix").has_value());
    }

    {
        const Reflect::ScopedOwnerPlugin coreOwner{"StreamMix#core"};
        auto                             shmCreate = Bridge::Bridge::openSharedMemory("seqlock", 4096);
        CHECK(shmCreate.has_value());
        CHECK(shmCreate->isShared());
        CHECK(shmCreate->size() == 4096);

        auto* words = reinterpret_cast<std::uint32_t*>(shmCreate->writableData());
        CHECK(words != nullptr);
        std::atomic_ref{words[0]}.store(0xCAFEBABEu, std::memory_order_release);

        const Reflect::ScopedOwnerPlugin uiOwner{"StreamMix#ui"};
        auto shmOpen = Bridge::Bridge::openSharedMemory("seqlock", 0, Bridge::SharedMemoryOptions{.create = false});
        CHECK(shmOpen.has_value());
        CHECK(shmOpen->data() == shmCreate->data());

        auto* uiWords = reinterpret_cast<std::uint32_t*>(shmOpen->writableData());
        CHECK(uiWords != nullptr);
        CHECK(std::atomic_ref{uiWords[0]}.load(std::memory_order_acquire) == 0xCAFEBABEu);
    }
}

void TestJsThreadPolicySchemaSafetyAndRingWrapAround() {
    auto runtime = Core::Subsystems::SubsystemManager::getInstance().getSubsystem<Core::Subsystems::BridgeRuntime>();
    CHECK(static_cast<bool>(runtime));

    std::atomic jsThreadExecCount{0};
    struct CleanupGuard {
        Core::Subsystems::BridgeRuntime* rt{};
        ~CleanupGuard() {
            if (rt != nullptr) {
                rt->clearJsThreadDispatcher();
            }
            (void) Bridge::Bridge::clearPlugin("PolicyPlugin");
            (void) Bridge::Bridge::waitPluginIdle("PolicyPlugin");
        }
    } cleanup{&*runtime};

    std::atomic inSimulatedJsThread{false};
    runtime->setJsThreadDispatcher(
            [&](const std::function<void()>& task) {
                ++jsThreadExecCount;
                inSimulatedJsThread.store(true, std::memory_order_release);
                if (task) {
                    task();
                }
                inSimulatedJsThread.store(false, std::memory_order_release);
                return true;
            },
            [&]() noexcept { return inSimulatedJsThread.load(std::memory_order_acquire); });

    {
        const Reflect::ScopedOwnerPlugin owner{"PolicyPlugin#ui"};
        auto                             h = Bridge::Bridge::handle(
                "jsOnlyAdd",
                [&](const std::int32_t a, const std::int32_t b) -> std::int32_t {
                    CHECK(inSimulatedJsThread.load(std::memory_order_acquire));
                    return a + b;
                },
                Bridge::HandleOptions{
                        .visibility = Bridge::Visibility::Public,
                        .exposure   = Bridge::Exposure::Renderer,
                        .execution  = Bridge::ExecutionPolicy::JsThread,
                });
        CHECK(h.has_value());

        // Value-returned schema survives unregistration without UAF.
        bool       needsSnapshot = true;
        const auto schemaCopy =
                runtime->lookupRpcSchema("PolicyPlugin#ui", "PolicyPlugin", "jsOnlyAdd", &needsSnapshot);
        CHECK(schemaCopy.has_value());
        CHECK(schemaCopy->paramTypes.size() == 2);
        CHECK(!needsSnapshot);

        auto reqFrame = Reflect::EncodeWireArgs(std::int32_t{10}, std::int32_t{25});
        CHECK(reqFrame.has_value());
        const auto syncWireRes = Bridge::Bridge::callWire("jsOnlyAdd", reqFrame->u8Span());
        CHECK(!syncWireRes.has_value());
        CHECK(syncWireRes.error().code ==
              static_cast<std::int32_t>(Reflect::BridgeErrorCode::CrossThreadSyncCallForbidden));

        const int  beforeWireAsync = jsThreadExecCount.load();
        const auto asyncWireRes    = Bridge::Bridge::callWireAsync("jsOnlyAdd", reqFrame->u8Span()).get();
        CHECK(asyncWireRes.has_value());
        CHECK(jsThreadExecCount.load() == beforeWireAsync + 1);
        const auto decodedSum = Reflect::DecodeWire<std::int32_t>(asyncWireRes->span());
        CHECK(decodedSum.has_value() && *decodedSum == 35);

        const int   beforeRenderer = jsThreadExecCount.load();
        std::vector rendererArgs{Reflect::BridgeValue{std::int64_t{4}}, Reflect::BridgeValue{std::int64_t{8}}};
        const auto  rendRes = runtime->invokeFromRenderer("PolicyPlugin", "jsOnlyAdd", rendererArgs)->wait();
        CHECK(rendRes.has_value());
        CHECK(jsThreadExecCount.load() == beforeRenderer + 1);
        CHECK(std::get<std::int64_t>(rendRes->data) == 12);

        const int                 beforeWireRenderer = jsThreadExecCount.load();
        const auto                u8                 = reqFrame->u8Span();
        std::vector<std::uint8_t> frameCopy{u8.begin(), u8.end()};
        const auto                rendWireRes =
                runtime->invokeWireFromRenderer("PolicyPlugin", "jsOnlyAdd", std::move(frameCopy))->wait();
        CHECK(rendWireRes.has_value());
        CHECK(jsThreadExecCount.load() == beforeWireRenderer + 1);

        h->reset();
        CHECK(schemaCopy->paramTypes.size() == 2);
    }

    {
        const Reflect::ScopedOwnerPlugin owner{"PolicyPlugin#core"};

        auto dropOld = Bridge::Bridge::createStream<int>("ringDropOldest",
                                                         Bridge::StreamOptions{
                                                                 .capacity     = 3,
                                                                 .maxBatchSize = 2,
                                                                 .overflow     = Bridge::OverflowPolicy::DropOldest,
                                                         });
        CHECK(dropOld.has_value());
        for (int v = 1; v <= 7; ++v) {
            CHECK(dropOld->push(v).has_value());
        }
        CHECK(dropOld->pending() == 3);
        CHECK(dropOld->droppedCount() == 4);

        std::mutex              m;
        std::condition_variable cv;
        std::vector<int>        received;
        auto subOld = Bridge::Bridge::subscribe<int>("ringDropOldest", [&](const std::span<const int> batch) {
            std::scoped_lock lock(m);
            received.insert(received.end(), batch.begin(), batch.end());
            cv.notify_all();
        });
        CHECK(subOld.has_value());
        {
            std::unique_lock lock(m);
            CHECK(cv.wait_for(lock, std::chrono::seconds(3), [&] { return received.size() == 3; }));
        }
        CHECK(received == (std::vector<int>{5, 6, 7}));
        subOld->reset();

        auto dropNew = Bridge::Bridge::createStream<int>("ringDropNewest",
                                                         Bridge::StreamOptions{
                                                                 .capacity     = 3,
                                                                 .maxBatchSize = 3,
                                                                 .overflow     = Bridge::OverflowPolicy::DropNewest,
                                                         });
        CHECK(dropNew.has_value());
        for (int v = 10; v <= 15; ++v) {
            CHECK(dropNew->push(v).has_value());
        }
        CHECK(dropNew->pending() == 3);
        CHECK(dropNew->droppedCount() == 3);

        received.clear();
        auto subNew = Bridge::Bridge::subscribe<int>("ringDropNewest", [&](const std::span<const int> batch) {
            std::scoped_lock lock(m);
            received.insert(received.end(), batch.begin(), batch.end());
            cv.notify_all();
        });
        CHECK(subNew.has_value());
        {
            std::unique_lock lock(m);
            CHECK(cv.wait_for(lock, std::chrono::seconds(3), [&] { return received.size() == 3; }));
        }
        CHECK(received == (std::vector<int>{10, 11, 12}));
        subNew->reset();
    }
}

void TestStreamHubCloseAndOverwriteSubCleanup() {
    auto bridgeRt = Core::Subsystems::SubsystemManager::getInstance().getSubsystem<Core::Subsystems::BridgeRuntime>();
    CHECK(bridgeRt != nullptr);

    {
        const Reflect::ScopedOwnerPlugin owner{"StreamCleanupA"};
        auto                             ch = Bridge::Bridge::createStream<int>("ephemeral");
        CHECK(ch.has_value());

        auto               subAlive  = std::make_shared<int>(42);
        std::weak_ptr<int> weakProbe = subAlive;
        auto sub = Bridge::Bridge::subscribe<int>("ephemeral",
                                                  [keep = std::move(subAlive)](const std::span<const int>) {});
        CHECK(sub.has_value());
        const auto subId = sub->release();
        CHECK(subId != Bridge::kInvalidBridgeHandleId);

        CHECK(bridgeRt->closeStreamByName("StreamCleanupA", "ephemeral"));
        CHECK(weakProbe.expired());
        // Already purged from mSubById on closeStreamByName().
        CHECK(!bridgeRt->unsubscribeFromRenderer(subId));
    }

    {
        const Reflect::ScopedOwnerPlugin owner{"StreamCleanupB"};
        auto                             ch1 = Bridge::Bridge::createStream<int>("replaceable");
        CHECK(ch1.has_value());

        auto               subAlive  = std::make_shared<int>(99);
        std::weak_ptr<int> weakProbe = subAlive;
        auto sub = Bridge::Bridge::subscribe<int>("replaceable",
                                                  [keep = std::move(subAlive)](const std::span<const int>) {});
        CHECK(sub.has_value());
        const auto subId = sub->release();

        auto ch2 = Bridge::Bridge::createStream<int>("replaceable", Bridge::StreamOptions{.overwrite = true});
        CHECK(ch2.has_value());
        CHECK(weakProbe.expired());
        CHECK(!bridgeRt->unsubscribeFromRenderer(subId));
        CHECK(bridgeRt->closeStreamByName("StreamCleanupB", "replaceable"));
    }

    {
        Bridge::BridgeHandleId subId = Bridge::kInvalidBridgeHandleId;
        std::weak_ptr<int>     weakProbe;
        {
            const Reflect::ScopedOwnerPlugin owner{"StreamOwnerC"};
            auto                             ch = Bridge::Bridge::createStream<int>(
                    "sharedOut", Bridge::StreamOptions{.visibility = Bridge::Visibility::Public});
            CHECK(ch.has_value());

            const Reflect::ScopedOwnerPlugin consumer{"StreamConsumerD"};
            auto                             subAlive = std::make_shared<int>(7);
            weakProbe                                 = subAlive;
            auto sub =
                    Bridge::Bridge::peer("StreamOwnerC")
                            .subscribe<int>("sharedOut", [keep = std::move(subAlive)](const std::span<const int>) {});
            CHECK(sub.has_value());
            subId = sub->release();
        }
        CHECK(Bridge::Bridge::clearPlugin("StreamOwnerC").has_value());
        CHECK(weakProbe.expired());
        CHECK(!bridgeRt->unsubscribeFromRenderer(subId));
    }
}

void TestNativeBridgeIpcFastPath() {
    auto bridgeRt = Core::Subsystems::SubsystemManager::getInstance().getSubsystem<Core::Subsystems::BridgeRuntime>();
    CHECK(bridgeRt != nullptr);

    const Reflect::ScopedOwnerPlugin owner{"NativeFastPlugin"};

    auto hAdd = Bridge::Bridge::handle(
            "addPair",
            [](const std::int32_t a, const std::int32_t b, const std::string& label) -> std::string {
                return label + "=" + std::to_string(a + b);
            },
            Bridge::HandleOptions{.visibility = Bridge::Visibility::Public, .exposure = Bridge::Exposure::Renderer});
    CHECK(hAdd.has_value());

    auto hWire = Bridge::Bridge::handle(
            "echoSample",
            [](const WireCrossLangSample& in) -> WireCrossLangSample {
                WireCrossLangSample out = in;
                out.seq += 100u;
                out.tag = "NATIVE:" + in.tag;
                return out;
            },
            Bridge::HandleOptions{
                    .visibility = Bridge::Visibility::Public,
                    .exposure   = Bridge::Exposure::Renderer,
            });
    CHECK(hWire.has_value());

    auto mainOnlyStream = Bridge::Bridge::createStream<int>(
            "secretStream",
            Bridge::StreamOptions{.visibility = Bridge::Visibility::Public, .exposure = Bridge::Exposure::MainOnly});
    CHECK(mainOnlyStream.has_value());

    auto pubStream = Bridge::Bridge::createStream<TelemetryFrame>(
            "telemetry",
            Bridge::StreamOptions{.visibility = Bridge::Visibility::Public, .exposure = Bridge::Exposure::Renderer});
    CHECK(pubStream.has_value());

    const std::string ep = Core::BridgeIpc::DefaultEndpointForPid(Core::BridgeIpc::CurrentProcessId()) + "_unit_test";
    CHECK(bridgeRt->startNativeIpcServer(ep).has_value());
    CHECK(bridgeRt->isNativeIpcServerRunning());

    auto serverShm = bridgeRt->openCrossProcessSharedMemory("NativeFastPlugin", "frameBuf", 4096, /*create=*/true);
    CHECK(serverShm.has_value());
    constexpr const char kGreeting[] = "ZERO_COPY_OS_SHM_OK";
    std::memcpy((*serverShm)->data(), kGreeting, sizeof(kGreeting));

    Core::BridgeIpc::NativeBridgeClient client;
    CHECK(client.connect(ep, 2000).has_value());
    CHECK(client.isConnected());
    auto pingPid = client.ping();
    CHECK(pingPid.has_value() && *pingPid == Core::BridgeIpc::CurrentProcessId());

    {
        std::vector<Reflect::BridgeValue> args;
        args.emplace_back(std::int64_t{19});
        args.emplace_back(std::int64_t{23});
        args.emplace_back(std::string{"sum"});
        auto res = client.callValueSync("NativeFastPlugin", "addPair", args);
        CHECK(res.has_value());
        CHECK(std::get<std::string>(res->data) == "sum=42");
    }

    {
        const WireCrossLangSample req{.seq = 7u, .tag = "fast", .note = "pipe", .weights = {1.5f, 2.5f}};
        auto                      reqBuf = Reflect::EncodeWireArgs(req);
        CHECK(reqBuf.has_value());
        const auto  sp = reqBuf->span();
        std::vector reqBytes(reinterpret_cast<const std::uint8_t*>(sp.data()),
                             reinterpret_cast<const std::uint8_t*>(sp.data()) + sp.size());

        auto respBytes = client.callWireSync("NativeFastPlugin", "echoSample", reqBytes);
        CHECK(respBytes.has_value());
        auto decoded = Reflect::DecodeWire<WireCrossLangSample>(
                std::span(reinterpret_cast<const std::byte*>(respBytes->data()), respBytes->size()));
        CHECK(decoded.has_value());
        CHECK(decoded->seq == 107u);
        CHECK(decoded->tag == "NATIVE:fast");
        CHECK(decoded->note.has_value() && *decoded->note == "pipe");

        constexpr int kInFlight = 200;
        std::atomic   okCount{0};
        std::latch    doneLatch{kInFlight};
        const auto    t0 = std::chrono::steady_clock::now();
        for (int i = 0; i < kInFlight; ++i) {
            client.callWireAsync(
                    "NativeFastPlugin", "echoSample", reqBytes, [&](Expected<std::vector<std::uint8_t>> r) {
                        if (r.has_value() && !r->empty()) {
                            okCount.fetch_add(1, std::memory_order_relaxed);
                        }
                        doneLatch.count_down();
                    });
        }
        doneLatch.wait();
        const auto us =
                std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - t0).count();
        CHECK(okCount.load() == kInFlight);
        std::cout << "[INFO] NativeBridgeIpc: " << kInFlight << " pipelined CloverWire RPCs completed in " << us
                  << " us (" << (static_cast<double>(us) / static_cast<double>(kInFlight)) << " us/call)\n";
    }

    {
        auto denied =
                client.subscribeStream("NativeFastPlugin", "secretStream", [](std::vector<Reflect::BridgeValue>) {});
        CHECK(!denied.has_value());

        std::mutex              m;
        std::condition_variable cv;
        std::vector<int>        receivedSeqs;
        auto                    subId =
                client.subscribeStream("NativeFastPlugin", "telemetry", [&](std::vector<Reflect::BridgeValue> batch) {
                    std::lock_guard lock(m);
                    for (const auto& item: batch) {
                        if (const auto* seqField = item.findField("seq")) {
                            if (const auto* u = std::get_if<std::uint64_t>(&seqField->data)) {
                                receivedSeqs.push_back(static_cast<int>(*u));
                            } else if (const auto* s = std::get_if<std::int64_t>(&seqField->data)) {
                                receivedSeqs.push_back(static_cast<int>(*s));
                            }
                        }
                    }
                    cv.notify_all();
                });
        CHECK(subId.has_value());

        for (std::uint64_t s = 1; s <= 5; ++s) {
            CHECK(pubStream->push(TelemetryFrame{.seq = s, .cpu = 0.25 * static_cast<double>(s), .unit = "core"})
                          .has_value());
        }
        {
            std::unique_lock lock(m);
            CHECK(cv.wait_for(lock, std::chrono::seconds(2), [&] { return receivedSeqs.size() == 5; }));
        }
        CHECK(receivedSeqs == (std::vector{1, 2, 3, 4, 5}));
        CHECK(client.unsubscribeStream(*subId));
    }

    {
        auto clientShm = client.openSharedMemory("NativeFastPlugin", "frameBuf", 4096, /*create=*/false);
        CHECK(clientShm.has_value());
        CHECK(std::string_view(reinterpret_cast<const char*>((*clientShm)->data())) == kGreeting);

        constexpr const char kReply[] = "MUTATED_IN_RENDERER";
        std::memcpy((*clientShm)->data(), kReply, sizeof(kReply));
        CHECK(std::string_view(reinterpret_cast<const char*>((*serverShm)->data())) == kReply);
    }

    const auto st = client.stats();
    CHECK(st.connected);
    CHECK(st.protocolVersion == 2u);
    CHECK(st.callsCompleted >= 1);
    CHECK(st.wireCallsCompleted >= 201);
    CHECK(st.streamBatchesReceived >= 1);
    CHECK(st.shmSegmentsMapped >= 1);

    // Protocol v2: GetValue / HasValue respecting visibility
    CHECK(Bridge::Bridge::expose(
                  "publicVal", std::string{"hello_v2"}, Bridge::ExposeOptions{.visibility = Bridge::Visibility::Public})
                  .has_value());
    CHECK(Bridge::Bridge::expose(
                  "privateVal", std::int64_t{99}, Bridge::ExposeOptions{.visibility = Bridge::Visibility::Private})
                  .has_value());

    const auto hasPub = client.hasValueSync("OtherPlugin", "NativeFastPlugin", "publicVal");
    CHECK(hasPub.has_value() && *hasPub);
    const auto gotPub = client.getValueSync("OtherPlugin", "NativeFastPlugin", "publicVal");
    CHECK(gotPub.has_value() && std::get<std::string>(gotPub->data) == "hello_v2");

    const auto hasPrivOther = client.hasValueSync("OtherPlugin", "NativeFastPlugin", "privateVal");
    CHECK(hasPrivOther.has_value() && !*hasPrivOther);
    const auto gotPrivOther = client.getValueSync("OtherPlugin", "NativeFastPlugin", "privateVal");
    CHECK(!gotPrivOther.has_value());

    const auto gotPrivSelf = client.getValueSync("NativeFastPlugin#renderer", "NativeFastPlugin", "privateVal");
    CHECK(gotPrivSelf.has_value() && std::get<std::int64_t>(gotPrivSelf->data) == 99);

    {
        struct CaptureConsumer final : LogConsumer {
            std::mutex              mtx;
            std::condition_variable cv;
            bool                    got{false};
            std::string             title;
            std::string             text;
            LogLevel                level{LogLevel::Debug};

            void consume(LogMessage const& msg, std::string_view, std::string_view) override {
                if (msg.title == "RendererIpcTestTitle") {
                    std::lock_guard lock(mtx);
                    got   = true;
                    title = msg.title;
                    text  = msg.text;
                    level = msg.level;
                    cv.notify_all();
                }
            }
        };
        auto consumer   = std::make_shared<CaptureConsumer>();
        auto consumerId = LoggerRegistry::getInstance().addGlobalConsumer(consumer);
        CHECK(consumerId.has_value());

        CHECK(client.sendLog(LogLevel::Warning, "RendererIpcTestTitle", "ipc log payload ok"));
        {
            std::unique_lock lock(consumer->mtx);
            CHECK(consumer->cv.wait_for(lock, std::chrono::seconds(2), [&] { return consumer->got; }));
        }
        CHECK(consumer->level == LogLevel::Warning);
        CHECK(consumer->text == "ipc log payload ok");
        CHECK(LoggerRegistry::getInstance().removeGlobalConsumer(*consumerId).has_value());
    }

    {
        std::mutex              syncMtx;
        std::condition_variable syncCv;
        std::uint64_t           receivedGen{0};
        client.setRendererPluginSyncCallback([&](const std::uint64_t gen) {
            std::lock_guard lock(syncMtx);
            receivedGen = gen;
            syncCv.notify_all();
        });
        bridgeRt->broadcastRendererPluginSync(777u);
        {
            std::unique_lock lock(syncMtx);
            CHECK(syncCv.wait_for(lock, std::chrono::seconds(2), [&] { return receivedGen == 777u; }));
        }
        client.setRendererPluginSyncCallback({});
    }

    client.disconnect();
    bridgeRt->stopNativeIpcServer();
    CHECK(Bridge::Bridge::clearPlugin("NativeFastPlugin").has_value());
}

void TestRendererNativeLibsSharedManifest() {
    using namespace CloverNT::Core::Renderer;
    const auto selfPid = Core::BridgeIpc::CurrentProcessId();

    const auto ancestors = Core::BridgeIpc::AncestorProcessIds(4);
    CHECK(!ancestors.empty());
    CHECK(ancestors.front() == Core::BridgeIpc::ParentProcessId());

    RendererNativeManifest initial{};
    initial.host = RendererHostSnapshot{
            .mainPid    = selfPid,
            .mode       = "desktop",
            .platform   = "windows",
            .arch       = "x64",
            .qqVersion  = "9.9.18",
            .coreDir    = "C:/CloverCore",
            .pluginsDir = "C:/Plugins",
            .configDir  = "C:/Config",
            .dataDir    = "C:/Data",
            .logsDir    = "C:/Logs",
    };
    initial.plugins = {
            RendererPluginRecord{
                    .name       = "Alpha",
                    .ownerKey   = "Alpha",
                    .version    = "1.2.3",
                    .entryPath  = "C:/Plugins/Alpha/AlphaRenderer.dll",
                    .stagedPath = "C:/Temp/AlphaRenderer.dll",
                    .pluginDir  = "C:/Plugins/Alpha",
                    .loadStage  = RendererLoadStage::Early,
                    .flags      = kRendererPluginFlagBindShim,
                    .generation = 1u,
            },
            RendererPluginRecord{
                    .name       = "Beta",
                    .ownerKey   = "Beta#ui",
                    .version    = "2.0.0",
                    .entryPath  = "C:/Plugins/Beta/BetaRenderer.dll",
                    .stagedPath = "C:/Temp/BetaRenderer.dll",
                    .pluginDir  = "C:/Plugins/Beta",
                    .loadStage  = RendererLoadStage::Ready,
                    .flags      = 0u,
                    .generation = 2u,
            },
            RendererPluginRecord{
                    .name       = "Alpha",
                    .ownerKey   = "Alpha", // duplicate ownerKey should be deduped
                    .version    = "1.2.3",
                    .entryPath  = "C:/Plugins/Alpha/AlphaRenderer.dll",
                    .stagedPath = "C:/Temp/AlphaRenderer.dll",
                    .pluginDir  = "C:/Plugins/Alpha",
                    .loadStage  = RendererLoadStage::Early,
                    .flags      = kRendererPluginFlagBindShim,
                    .generation = 1u,
            },
    };
    const auto gen1 = PublishRendererNativeManifest(initial);
    CHECK(gen1 >= 1u);

    const auto read1 = ReadRendererNativeManifest(selfPid);
    CHECK(read1.has_value());
    CHECK(read1->generation == gen1);
    CHECK(read1->host.mainPid == selfPid);
    CHECK(read1->host.qqVersion == "9.9.18");
    CHECK(read1->plugins.size() == 2);
    CHECK(read1->plugins[0].name == "Alpha");
    CHECK(read1->plugins[0].loadStage == RendererLoadStage::Early);
    CHECK(read1->plugins[0].stagedPath == std::filesystem::path("C:/Temp/AlphaRenderer.dll"));
    CHECK(read1->plugins[1].ownerKey == "Beta#ui");
    CHECK(read1->plugins[1].loadStage == RendererLoadStage::Ready);
    CHECK(read1->plugins[1].flags == 0u);

    RendererNativeManifest updated = initial;
    updated.plugins                = {
            RendererPluginRecord{
                    .name       = "Gamma",
                    .ownerKey   = "Gamma",
                    .version    = "0.1.0",
                    .entryPath  = "C:/Plugins/Gamma/GammaRenderer.dll",
                    .stagedPath = "C:/Plugins/Gamma/GammaRenderer.dll",
                    .pluginDir  = "C:/Plugins/Gamma",
                    .loadStage  = RendererLoadStage::Ready,
                    .flags      = kRendererPluginFlagBindShim,
                    .generation = 3u,
            },
    };
    const auto gen2 = PublishRendererNativeManifest(updated);
    CHECK(gen2 > gen1);
    const auto read2 = ReadRendererNativeManifest(selfPid);
    CHECK(read2.has_value());
    CHECK(read2->generation == gen2);
    CHECK(read2->plugins.size() == 1);
    CHECK(read2->plugins[0].name == "Gamma");
    CHECK(read2->plugins[0].generation == 3u);

    ClearRendererNativeManifest();
    const auto read3 = ReadRendererNativeManifest(selfPid);
    CHECK(!read3.has_value() || read3->plugins.empty());
}

} // namespace

int main() {
    auto& mgr = Core::Subsystems::SubsystemManager::getInstance();
    struct Guard {
        Core::Subsystems::SubsystemManager& m;
        bool                                active{false};
        ~Guard() {
            if (active) {
                (void) m.destroy();
            }
        }
    } guard{.m = mgr};

    return Test::RunSuite("CloverBridgeTests", [&] {
        const auto init = mgr.initialize();
        CHECK(init.has_value());
        guard.active = true;
        CHECK(mgr.registerSubsystem<Core::Subsystems::EventRuntime>("EventRuntime", "Test EventRuntime").has_value());
        CHECK(mgr.registerSubsystem<Core::Subsystems::BridgeRuntime>(
                         "BridgeRuntime",
                         "Test BridgeRuntime",
                         Core::Subsystems::SubsystemDeps<Core::Subsystems::EventRuntime>())
                      .has_value());
        CHECK(mgr.loadAll().has_value());
        CHECK(mgr.enableAll().has_value());

        TestZeroCopyBuffersAndHotUnloadSafety();
        TestCloverWireCodecAndCrossLanguageHash();
        TestMixedPluginNamespaceVisibilityAndPeer();
        TestWorkerPoolAsyncAndAutomaticWireRpc();
        TestBoundedStreamsCoalescingAndSharedMemory();
        TestJsThreadPolicySchemaSafetyAndRingWrapAround();
        TestStreamHubCloseAndOverwriteSubCleanup();
        TestNativeBridgeIpcFastPath();
        TestRendererNativeLibsSharedManifest();

        guard.active = false;
        CHECK(mgr.destroy().has_value());
    });
}
