#include "TestHarness.hpp"

#include <CloverNT/API/Buffer/Buffer.hpp>
#include <CloverNT/API/Events/Event.hpp>
#include <CloverNT/API/Exception.hpp>
#include <CloverNT/API/Future.hpp>
#include <CloverNT/API/Logger.hpp>
#include <CloverNT/API/Plugin/PluginManager.hpp>
#include <CloverNT/API/Reflect/Reflect.hpp>
#include <CloverNT/API/Utils/UniqueHandle.hpp>
#include <CloverNT/Core/JsHost/JsErrorFormat.hpp>
#include <CloverNT/Core/Plugin/PluginOwner.hpp>
#include <CloverNT/Core/Subsystems/EventRuntime.hpp>
#include <CloverNT/Core/Subsystems/KernelPublishAccess.hpp>
#include <CloverNT/Core/Subsystems/SubsystemManager.hpp>
#include <CloverNT/Core/Utils/IoPool.hpp>

#include <atomic>
#include <cstdint>
#include <exception>
#include <functional>
#include <iostream>
#include <latch>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <ranges>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <tuple>
#include <unordered_map>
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

namespace CloverNT::Core::Event {
namespace {
    struct PacketBridgeAccess {
        [[nodiscard]] static constexpr auto token() noexcept -> CloverNT::Event::KernelPublishToken {
            return CloverNT::Event::Detail::KernelPublishAccess::token();
        }
    };
} // namespace
} // namespace CloverNT::Core::Event

namespace {

enum class SpeedMode : std::int32_t {
    Eco   = 0,
    Turbo = 1,
};

struct NestedPoint {
    int    x{};
    double y{};
};

struct ComplexAggregate {
    std::int32_t                          id{};
    std::string                           label;
    CloverNT::Reflect::BridgeValue::Bytes payload;
    SpeedMode                             mode{SpeedMode::Eco};
    NestedPoint                           origin{};
    std::optional<std::string>            note;
    std::variant<std::int64_t, double>    metric{std::int64_t{0}};
    std::vector<int>                      scores;
    std::map<std::string, int>            tags;
    std::function<int(int)>               transform;
};

class Animal {
public:
    explicit Animal(std::string speciesName) : species(std::move(speciesName)) {}

    virtual ~Animal() = default;

    [[nodiscard]] virtual auto speak() const -> std::string {
        return species;
    }

    std::string species;
};

class Dog : public Animal {
public:
    inline static std::atomic<int> liveCount{0};

    Dog(std::string dogName, const int dogAge) : Animal("canine"), name(std::move(dogName)), age(dogAge) {
        liveCount.fetch_add(1, std::memory_order_relaxed);
    }

    ~Dog() override {
        liveCount.fetch_sub(1, std::memory_order_relaxed);
    }

    [[nodiscard]] auto speak() const -> std::string override {
        return name + ":woof";
    }

    [[nodiscard]] auto energy() const noexcept -> int {
        return mEnergy;
    }

    void setEnergy(const int v) noexcept {
        mEnergy = v;
    }

    [[nodiscard]] auto barkOnce() const -> std::string_view {
        return "bark!";
    }

    [[nodiscard]] auto barkMany(const int times) const -> std::string {
        std::string out;
        for (int i = 0; i < times; ++i) {
            out += 'w';
        }
        return out;
    }

    void birthday() noexcept {
        ++age;
    }

    std::string name;
    int         age{};

private:
    int mEnergy{100};
};

struct IJsStore {
    int version{};

    auto get(std::string key) -> std::string {
        return key;
    }

    void put(std::string, std::string) {}
};

struct NoDefaultValue {
    int v;
    explicit NoDefaultValue(const int x) : v(x) {}
};

struct NonDefaultAggregate {
    NoDefaultValue token;
    std::string    tag;
};

struct AttributedRecord {
    std::string id;
    int         score{};
    std::string secretCache;
};

struct RecursiveNode {
    std::string                label;
    std::vector<RecursiveNode> children;
};

struct Agg64 {
    int f00, f01, f02, f03, f04, f05, f06, f07;
    int f08, f09, f10, f11, f12, f13, f14, f15;
    int f16, f17, f18, f19, f20, f21, f22, f23;
    int f24, f25, f26, f27, f28, f29, f30, f31;
    int f32, f33, f34, f35, f36, f37, f38, f39;
    int f40, f41, f42, f43, f44, f45, f46, f47;
    int f48, f49, f50, f51, f52, f53, f54, f55;
    int f56, f57, f58, f59, f60, f61, f62, f63;
};

} // namespace

template <>
struct CloverNT::Reflect::AggregateFieldAttributes<AttributedRecord, 0> {
    static constexpr auto attributes = std::tuple{Reflect::Attr::rename<"_id">, Reflect::Attr::doc<"primary key">};
};

template <>
struct CloverNT::Reflect::AggregateFieldAttributes<AttributedRecord, 2> {
    static constexpr auto attributes = std::tuple{Reflect::Attr::transient};
};

template <>
struct CloverNT::Reflect::Class<Animal> {
    static constexpr bool isReflected = true;
    static constexpr auto members =
            Reflect::Members(Reflect::Prop<&Animal::species>(readonly), Reflect::Method<&Animal::speak>());
};

template <>
struct CloverNT::Reflect::Class<Dog> {
    static constexpr bool isReflected = true;
    using Base                        = Animal;
    static constexpr auto members     = Members(Reflect::Ctor<std::string, int>(),
                                                Reflect::Prop<&Dog::name>(),
                                                Reflect::Prop<&Dog::age>(),
                                                Reflect::Prop<"energy", &Dog::energy, &Dog::setEnergy>(),
                                                Reflect::Method<&Dog::birthday>(),
                                                Reflect::Overload<"bark", &Dog::barkOnce, &Dog::barkMany>());
};

template <>
struct CloverNT::Reflect::Interface<IJsStore> {
    static constexpr bool isReflected = true;
    static constexpr auto members     = Members(
            Reflect::Prop<&IJsStore::version>(), Reflect::Method<&IJsStore::get>(), Reflect::Method<&IJsStore::put>());
};

namespace {

using namespace CloverNT;

class MockMethodCallable final : public Reflect::BridgeCallableImpl {
public:
    using Fn = std::function<Expected<Reflect::BridgeValue>(std::span<const Reflect::BridgeValue>)>;

    explicit MockMethodCallable(Fn fn) : mFn(std::move(fn)) {}

    [[nodiscard]] auto ownerPlugin() const noexcept -> std::string_view override {
        return "mock-js";
    }

    [[nodiscard]] bool canInvokeSyncHere() const noexcept override {
        return true;
    }

    [[nodiscard]] auto invoke(const std::span<const Reflect::BridgeValue> args)
            -> Expected<Reflect::BridgeValue> override {
        return mFn(args);
    }

    [[nodiscard]] auto post(std::vector<Reflect::BridgeValue> args) -> Expected<void> override {
        if (auto r = mFn(args); !r) {
            return Unexpected(std::move(r).error());
        }
        return {};
    }

    [[nodiscard]] auto invokeAsync(std::vector<Reflect::BridgeValue> args) -> Reflect::BridgeAsync override {
        auto st = std::make_shared<Reflect::BridgeAsyncState>();
        st->settle(mFn(args));
        return st;
    }

private:
    Fn mFn;
};

class MockJsObject final : public Reflect::RemoteObjectImpl {
public:
    std::unordered_map<std::string, Reflect::BridgeValue> props;
    std::unordered_map<std::string,
                       std::function<Expected<Reflect::BridgeValue>(std::span<const Reflect::BridgeValue>)>>
            methods;

    [[nodiscard]] bool canAccessSyncHere() const noexcept override {
        return true;
    }

    [[nodiscard]] auto hasProperty(const std::string_view key) -> Expected<bool> override {
        const std::string k{key};
        return props.contains(k) || methods.contains(k);
    }

    [[nodiscard]] auto getProperty(const std::string_view key) -> Expected<Reflect::BridgeValue> override {
        const std::string k{key};
        if (const auto it = props.find(k); it != props.end()) {
            return it->second;
        }
        if (const auto mit = methods.find(k); mit != methods.end()) {
            return Reflect::BridgeValue{std::static_pointer_cast<Reflect::BridgeCallableImpl>(
                    std::make_shared<MockMethodCallable>(mit->second))};
        }
        return Reflect::BridgeUnexpected(Reflect::BridgeErrorCode::MemberNotFound, "missing prop");
    }

    [[nodiscard]] auto setProperty(const std::string_view key, Reflect::BridgeValue value) -> Expected<void> override {
        props[std::string(key)] = std::move(value);
        return {};
    }

    [[nodiscard]] auto propertyNames() -> Expected<std::vector<std::string>> override {
        std::vector<std::string> out;
        out.reserve(props.size());
        for (const auto& k: props | std::views::keys) {
            out.push_back(k);
        }
        return out;
    }

    [[nodiscard]] auto invokeMethod(const std::string_view method, const std::span<const Reflect::BridgeValue> args)
            -> Expected<Reflect::BridgeValue> override {
        const auto it = methods.find(std::string(method));
        if (it == methods.end()) {
            return Reflect::BridgeUnexpected(Reflect::BridgeErrorCode::MemberNotFound, "missing method");
        }
        return it->second(args);
    }

    [[nodiscard]] auto postMethod(const std::string_view method, std::vector<Reflect::BridgeValue> args)
            -> Expected<void> override {
        if (auto r = invokeMethod(method, args); !r) {
            return Unexpected(std::move(r).error());
        }
        return {};
    }

    [[nodiscard]] auto invokeMethodAsync(const std::string_view method, std::vector<Reflect::BridgeValue> args)
            -> Reflect::BridgeAsync override {
        auto state = std::make_shared<Reflect::BridgeAsyncState>();
        state->settle(invokeMethod(method, args));
        return state;
    }

    [[nodiscard]] auto getPropertyAsync(const std::string_view key) -> Reflect::BridgeAsync override {
        auto state = std::make_shared<Reflect::BridgeAsyncState>();
        state->settle(getProperty(key));
        return state;
    }
};

class MockDynamicJsSlot final : public Event::ListenerSlot {
public:
    using Handler = std::function<void(Event::EventInvocation&)>;

    MockDynamicJsSlot(const Event::SubscriptionId id,
                      const Event::EventPriority  prio,
                      const std::string&          owner,
                      Handler                     fn)
        : ListenerSlot(id, prio, /*once=*/false, std::string(owner), Reflect::AcquirePluginActivity(owner)),
          mFn(std::move(fn)) {}

    void dispatch(Event::EventInvocation& inv) override {
        mFn(inv);
    }

private:
    Handler mFn;
};

void testValueAndAggregateMarshaling() {
    static_assert(Reflect::ReflectedAggregate<ComplexAggregate>);
    static_assert(Reflect::aggregateArity<ComplexAggregate> == 10);
    constexpr auto names = Reflect::aggregateFieldNames<ComplexAggregate>;
    static_assert(names[0] == "id");
    static_assert(names[1] == "label");
    static_assert(names[2] == "payload");
    static_assert(names[9] == "transform");

    ComplexAggregate src{
            .id        = 99,
            .label     = "alpha",
            .payload   = {0xDE, 0xAD, 0xBE, 0xEF},
            .mode      = SpeedMode::Turbo,
            .origin    = NestedPoint{.x = -7, .y = 3.5},
            .note      = "hello-reflect",
            .metric    = 42.25,
            .scores    = {10, 20, 30},
            .tags      = {{"k1", 1}, {"k2", 2}},
            .transform = [](const int v) { return v * 3 + 1; },
    };

    Reflect::MarshalContext ctx{};
    auto                    bridged = Reflect::ToBridge(src, ctx);
    CHECK(bridged.has_value());
    CHECK(bridged->isObject());

    auto restored = Reflect::FromBridge<ComplexAggregate>(*bridged, ctx);
    CHECK(restored.has_value());
    CHECK(restored->id == 99);
    CHECK(restored->label == "alpha");
    CHECK((restored->payload == Reflect::BridgeValue::Bytes{0xDE, 0xAD, 0xBE, 0xEF}));
    CHECK(restored->mode == SpeedMode::Turbo);
    CHECK(restored->origin.x == -7);
    CHECK(restored->origin.y == 3.5);
    CHECK(restored->note.has_value() && *restored->note == "hello-reflect");
    CHECK(std::holds_alternative<double>(restored->metric));
    CHECK(std::get<double>(restored->metric) == 42.25);
    CHECK((restored->scores == std::vector{10, 20, 30}));
    CHECK(restored->tags.at("k2") == 2);
    CHECK(static_cast<bool>(restored->transform));
    CHECK(restored->transform(10) == 31);

    const Reflect::BridgeValue hugeInt{std::int64_t{5'000'000'000LL}};
    auto                       narrow = Reflect::FromBridge<std::int32_t>(hugeInt, ctx);
    CHECK(!narrow.has_value());
    CHECK(narrow.error().code == static_cast<std::int32_t>(Reflect::BridgeErrorCode::IntegerOverflow));
}

void testSharedObjectAndProxy() {
    CHECK(Dog::liveCount.load() == 0);

    Reflect::MarshalContext ctx{};
    Reflect::BridgeValue    escapedCell;

    {
        const Reflect::ScopedOwnerPlugin ownerScope{"plugin-dog"};
        const auto*                      desc = Reflect::ClassDescriptorOf<Dog>();
        CHECK(desc != nullptr);
        CHECK(!desc->ctors.empty());

        std::vector ctorArgs{
                Reflect::BridgeValue{std::string("Rex")},
                Reflect::BridgeValue{std::int64_t{4}},
        };
        auto constructedCell = desc->ctors[0].construct(ctorArgs);
        CHECK(constructedCell.has_value());
        CHECK(Dog::liveCount.load() == 1);

        escapedCell = Reflect::BridgeValue{*constructedCell};

        auto dogPtr = Reflect::FromBridge<std::shared_ptr<Dog>>(escapedCell, ctx);
        CHECK(dogPtr.has_value() && *dogPtr != nullptr);
        CHECK((*dogPtr)->name == "Rex");
        CHECK((*dogPtr)->age == 4);

        auto animalPtr = Reflect::FromBridge<std::shared_ptr<Animal>>(escapedCell, ctx);
        CHECK(animalPtr.has_value() && *animalPtr != nullptr);
        CHECK((*animalPtr)->speak() == "Rex:woof");
        CHECK(animalPtr->get() == static_cast<Animal*>(dogPtr->get()));

        std::weak_ptr weakDog = *dogPtr;
        auto          wb      = Reflect::ToBridge(weakDog, ctx);
        CHECK(wb.has_value());
        auto weakRestored = Reflect::FromBridge<std::weak_ptr<Dog>>(*wb, ctx);
        CHECK(weakRestored.has_value());
        CHECK(!weakRestored->expired());

        const auto* barkMethod = desc->findMethod("bark");
        CHECK(barkMethod != nullptr);
        auto bark0 = barkMethod->invoke(dogPtr->get(), false, {}, nullptr);
        CHECK(bark0.has_value() && std::get<std::string>(bark0->data) == "bark!");
        std::vector barkArgs{Reflect::BridgeValue{std::int64_t{3}}};
        auto        bark3 = barkMethod->invoke(dogPtr->get(), false, barkArgs, nullptr);
        CHECK(bark3.has_value() && std::get<std::string>(bark3->data) == "www");

        const auto* bdayMethod = desc->findMethod("birthday");
        CHECK(bdayMethod != nullptr);
        auto constViolation = bdayMethod->invoke(dogPtr->get(), /*isConstReceiver=*/true, {}, nullptr);
        CHECK(!constViolation.has_value());
        CHECK(constViolation.error().code == static_cast<std::int32_t>(Reflect::BridgeErrorCode::ReadonlyViolation));
    }

    CHECK(Dog::liveCount.load() == 1);

    CHECK(Event::EventBus::clearPlugin("plugin-dog").has_value());
    CHECK(Event::EventBus::waitPluginIdle("plugin-dog").has_value());
    CHECK(Dog::liveCount.load() == 0);

    auto afterUnload = Reflect::FromBridge<std::shared_ptr<Dog>>(escapedCell, ctx);
    CHECK(!afterUnload.has_value());
    CHECK(afterUnload.error().code == static_cast<std::int32_t>(Reflect::BridgeErrorCode::ObjectRevoked));

    auto mockJs              = std::make_shared<MockJsObject>();
    mockJs->props["version"] = Reflect::BridgeValue{std::int64_t{7}};
    mockJs->methods["get"] =
            [raw = mockJs.get()](const std::span<const Reflect::BridgeValue> a) -> Expected<Reflect::BridgeValue> {
        const auto key = std::get<std::string>(a[0].data);
        const auto it  = raw->props.find("data:" + key);
        return it != raw->props.end() ? it->second : Reflect::BridgeValue{std::string("<none>")};
    };
    mockJs->methods["put"] =
            [raw = mockJs.get()](const std::span<const Reflect::BridgeValue> a) -> Expected<Reflect::BridgeValue> {
        raw->props["data:" + std::get<std::string>(a[0].data)] = a[1];
        return Reflect::BridgeValue{nullptr};
    };

    const Reflect::BridgeValue remoteVal{std::static_pointer_cast<Reflect::RemoteObjectImpl>(mockJs)};
    auto                       proxy = Reflect::FromBridge<Reflect::Proxy<IJsStore>>(remoteVal, ctx);
    CHECK(proxy.has_value());
    CHECK(proxy->get<&IJsStore::version>().value() == 7);
    CHECK(proxy->set<&IJsStore::version>(8).has_value());
    CHECK(proxy->get<&IJsStore::version>().value() == 8);
    CHECK(proxy->call<&IJsStore::put>(std::string("greeting"), std::string("hi!")).has_value());
    auto got = proxy->call<&IJsStore::get>(std::string("greeting"));
    CHECK(got.has_value() && *got == "hi!");

    auto incompleteJs              = std::make_shared<MockJsObject>();
    incompleteJs->props["version"] = Reflect::BridgeValue{std::int64_t{1}};
    const Reflect::BridgeValue badRemoteVal{std::static_pointer_cast<Reflect::RemoteObjectImpl>(incompleteJs)};
    auto                       badProxy = Reflect::FromBridge<Reflect::Proxy<IJsStore>>(badRemoteVal, ctx);
    CHECK(!badProxy.has_value());
    CHECK(badProxy.error().code == static_cast<std::int32_t>(Reflect::BridgeErrorCode::MissingField));
}

void testScopedBorrow() {
    Dog                  stackDog{"Bolt", 2};
    Reflect::BridgeValue escapedBorrow;

    {
        Reflect::BorrowScopeGuard borrowGuard;
        Reflect::MarshalContext   ctx{.activeLease = borrowGuard.lease().get()};

        auto bv = Reflect::ToBridge(Reflect::Borrow(&stackDog), ctx);
        CHECK(bv.has_value());
        CHECK(bv->isBorrowedObject());
        escapedBorrow = *bv;

        auto borrowedDog = Reflect::FromBridge<Reflect::Borrowed<Dog>>(escapedBorrow, ctx);
        CHECK(borrowedDog.has_value() && static_cast<bool>(*borrowedDog));
        (*borrowedDog)->birthday();
        CHECK(stackDog.age == 3);

        auto borrowedAnimal = Reflect::FromBridge<Reflect::Borrowed<const Animal>>(escapedBorrow, ctx);
        CHECK(borrowedAnimal.has_value());
        CHECK((*borrowedAnimal)->speak() == "Bolt:woof");
    }

    Reflect::MarshalContext afterCtx{};
    auto                    expired = Reflect::FromBridge<Reflect::Borrowed<Dog>>(escapedBorrow, afterCtx);
    CHECK(!expired.has_value());
    CHECK(expired.error().code == static_cast<std::int32_t>(Reflect::BridgeErrorCode::BorrowExpired));
}

auto asyncStepAdd(const int base) -> Reflect::Async<int> {
    auto [f1, r1] = Reflect::MakeAsync<int>();
    r1.resolve(base + 10);

    const auto v1 = co_await f1;
    if (!v1) {
        co_return Unexpected(v1.error());
    }

    auto [f2, r2] = Reflect::MakeAsync<int>();
    r2.resolve(*v1 * 2);

    const auto v2 = co_await f2;
    co_return v2;
}

auto asyncStepFail() -> Reflect::Async<int> {
    auto [f, r] = Reflect::MakeAsync<int>();
    r.reject(Reflect::BridgeError(Reflect::BridgeErrorCode::ExecutionFailed, "boom"));
    const auto v = co_await f;
    co_return v;
}

auto asyncVoidFailWithError() -> Reflect::Async<void> {
    auto [f, r] = Reflect::MakeAsync<void>();
    r.reject(MakeError(ErrorCategory::General, CommonErrorCode::Timeout, "kernel timed out", 20010));
    if (const auto res = co_await f; !res) {
        throw ErrorException(res.error());
    }
    co_return {};
}

auto asyncVoidFailWithInvalidArg() -> Reflect::Async<void> {
    auto [f, r] = Reflect::MakeAsync<void>();
    r.resolve();
    (void) co_await f;
    throw InvalidArgumentException("bad input");
}

auto asyncVoidFailWithException() -> Reflect::Async<void> {
    auto [f, r] = Reflect::MakeAsync<void>();
    r.resolve();
    (void) co_await f;
    throw Exception(MakeError(ErrorCategory::System, CommonErrorCode::Timeout, "disk stalled", std::int64_t{408}));
}

auto futureVoidFailWithError(const ErrorDomain& domain) -> Async::Future<void> {
    auto [f, p] = Async::MakePromise<void>();
    p.reject(MakeError(domain, 77, "future kernel timed out", std::int64_t{20011}));
    if (const auto res = co_await f; !res) {
        throw ErrorException(res.error());
    }
    co_return {};
}

auto futureVoidFailWithException() -> Async::Future<void> {
    auto [f, p] = Async::MakePromise<void>();
    p.resolve();
    (void) co_await f;
    throw InvalidArgumentException("bad future input");
}

void testCallableAndAsync() {
    Reflect::MarshalContext ctx{};
    Reflect::BridgeValue    escapedFn;

    {
        const Reflect::ScopedOwnerPlugin ownerScope{"plugin-fn"};
        auto lambda = [prefix = std::string("res=")](const int a, const std::string& b) -> std::string {
            return prefix + std::to_string(a) + ":" + b;
        };
        auto bridged = Reflect::ToBridge(lambda, ctx);
        CHECK(bridged.has_value());
        escapedFn = *bridged;

        auto callable = Reflect::FromBridge<Reflect::Callable<std::string(int, std::string)>>(escapedFn, ctx);
        CHECK(callable.has_value());
        CHECK((*callable)(42, "ok") == "res=42:ok");
        auto tried = callable->tryInvoke(7, "hi");
        CHECK(tried.has_value() && *tried == "res=7:hi");
    }

    CHECK(Event::EventBus::clearPlugin("plugin-fn").has_value());
    CHECK(Event::EventBus::waitPluginIdle("plugin-fn").has_value());
    auto callableAfter = Reflect::FromBridge<Reflect::Callable<std::string(int, std::string)>>(escapedFn, ctx);
    CHECK(callableAfter.has_value());
    auto revokedRes = callableAfter->tryInvoke(1, "x");
    CHECK(!revokedRes.has_value());
    CHECK(revokedRes.error().code == static_cast<std::int32_t>(Reflect::BridgeErrorCode::ObjectRevoked));

    auto okTask    = asyncStepAdd(5);
    bool settledOk = false;
    okTask.then([&](const Expected<int>& res) {
        CHECK(res.has_value() && *res == 30);
        settledOk = true;
    });
    CHECK(settledOk);

    auto failTask    = asyncStepFail();
    bool settledFail = false;
    failTask.then([&](const Expected<int>& res) {
        CHECK(!res.has_value());
        CHECK(res.error().message == "boom");
        settledFail = true;
    });
    CHECK(settledFail);

    auto voidFailTask    = asyncVoidFailWithError();
    bool settledVoidFail = false;
    voidFailTask.then([&](const Expected<void>& res) {
        CHECK(!res.has_value());
        CHECK(res.error().category == ErrorCategory::General);
        CHECK(res.error().code == static_cast<std::int32_t>(CommonErrorCode::Timeout));
        CHECK(res.error().message == "kernel timed out");
        CHECK(res.error().nativeCode == 20010);
        settledVoidFail = true;
    });
    CHECK(settledVoidFail);

    auto invalidArgTask    = asyncVoidFailWithInvalidArg();
    bool settledInvalidArg = false;
    invalidArgTask.then([&](const Expected<void>& res) {
        CHECK(!res.has_value());
        CHECK(res.error().category == ErrorCategory::Argument);
        CHECK(res.error().code == static_cast<std::int32_t>(CommonErrorCode::InvalidArgument));
        CHECK(res.error().message == "invalid argument: bad input");
        CHECK(!res.error().nativeCode.has_value());
        settledInvalidArg = true;
    });
    CHECK(settledInvalidArg);

    auto exceptionTask    = asyncVoidFailWithException();
    bool settledException = false;
    exceptionTask.then([&](const Expected<void>& res) {
        CHECK(!res.has_value());
        CHECK(res.error().category == ErrorCategory::System);
        CHECK(res.error().code == static_cast<std::int32_t>(CommonErrorCode::Timeout));
        CHECK(res.error().message == "disk stalled");
        CHECK(res.error().nativeCode == 408);
        settledException = true;
    });
    CHECK(settledException);

    static constexpr auto kFutureErrDomain = ErrorDomain::Make("test.future.err");
    auto                  futErrRes        = futureVoidFailWithError(kFutureErrDomain).get();
    CHECK(!futErrRes.has_value());
    CHECK(futErrRes.error().category == ErrorCategory::Custom);
    CHECK(futErrRes.error().code == 77);
    CHECK(futErrRes.error().message == "future kernel timed out");
    CHECK(futErrRes.error().nativeCode == 20011);
    CHECK(futErrRes.error().inDomain(kFutureErrDomain));

    auto futExRes = futureVoidFailWithException().get();
    CHECK(!futExRes.has_value());
    CHECK(futExRes.error().category == ErrorCategory::Argument);
    CHECK(futExRes.error().code == static_cast<std::int32_t>(CommonErrorCode::InvalidArgument));
    CHECK(futExRes.error().message == "invalid argument: bad future input");
    CHECK(!futExRes.error().nativeCode.has_value());

    {
        Core::Utils::IoPool pool{1};
        auto                expRes =
                pool.submit([]() -> Expected<int> {
                        throw ErrorException(MakeError(
                                ErrorCategory::Nt, CommonErrorCode::Timeout, "io expected err", std::int64_t{301}));
                    }).get();
        CHECK(!expRes.has_value());
        CHECK(expRes.error().category == ErrorCategory::Nt);
        CHECK(expRes.error().code == static_cast<std::int32_t>(CommonErrorCode::Timeout));
        CHECK(expRes.error().message == "io expected err");
        CHECK(expRes.error().nativeCode == 301);

        auto rawRes = pool.submit([]() -> int { throw InvalidArgumentException("io raw err"); }).get();
        CHECK(!rawRes.has_value());
        CHECK(rawRes.error().category == ErrorCategory::Argument);
        CHECK(rawRes.error().code == static_cast<std::int32_t>(CommonErrorCode::InvalidArgument));
        CHECK(rawRes.error().message == "invalid argument: io raw err");
    }
}

void testErrorNormalizationAndNoNesting() {
    CHECK(Core::JsHost::NormalizeErrorMessage("Error: Error: TypeError: invalid token") == "invalid token");
    CHECK(Core::JsHost::NormalizeErrorMessage(
                  "Error invoking remote method 'clovernt:plugin-action': Error: Error: bad config") == "bad config");
    CHECK(Core::JsHost::NormalizeErrorMessage("   RangeError:  Error: out of bounds") == "out of bounds");
    CHECK(Core::JsHost::NormalizeErrorMessage("Error:") == "Error:");
    CHECK(Core::JsHost::NormalizeErrorMessage("plain failure") == "plain failure");

    // Core MakeError preserves the exact C++ message without JS/Electron prefix stripping
    const auto err = MakeError(
            ErrorCategory::Plugin, CommonErrorCode::OperationFailed, "Error: TypeError: Error: nested failure");
    CHECK(err.message == "Error: TypeError: Error: nested failure");
    CHECK(err.domainName() == "Plugin");

    // Extensible custom ErrorDomain
    static constexpr auto kCustomDomain = ErrorDomain::Make("demo.custom");
    const auto            customErr     = MakeError(kCustomDomain, 42, "domain failure");
    CHECK(customErr.category == ErrorCategory::Custom);
    CHECK(customErr.code == 42);
    CHECK(customErr.domainName() == "demo.custom");
    CHECK(customErr.inDomain(kCustomDomain));

    try {
        throw ErrorException(MakeError(kCustomDomain, 99, "domain throw", std::int64_t{196}));
    } catch (...) {
        const auto captured = FromCurrentException();
        CHECK(captured.category == ErrorCategory::Custom);
        CHECK(captured.code == 99);
        CHECK(captured.message == "domain throw");
        CHECK(captured.nativeCode == 196);
        CHECK(captured.inDomain(kCustomDomain));
    }

    try {
        throw InvalidArgumentException("missing uid");
    } catch (const std::exception& ex) {
        const auto fromEx  = FromException(ex);
        const auto fromCur = FromCurrentException();
        CHECK(fromEx.category == ErrorCategory::Argument);
        CHECK(fromEx.code == static_cast<std::int32_t>(CommonErrorCode::InvalidArgument));
        CHECK(fromEx.message == "invalid argument: missing uid");
        CHECK(!fromEx.nativeCode.has_value());
        CHECK(fromCur.category == fromEx.category);
        CHECK(fromCur.code == fromEx.code);
        CHECK(fromCur.message == fromEx.message);
    }

    try {
        throw Exception(
                MakeError(ErrorCategory::System, CommonErrorCode::Timeout, "channel stalled", std::int64_t{504}));
    } catch (...) {
        const auto captured = FromCurrentException();
        CHECK(captured.category == ErrorCategory::System);
        CHECK(captured.code == static_cast<std::int32_t>(CommonErrorCode::Timeout));
        CHECK(captured.message == "channel stalled");
        CHECK(captured.nativeCode == 504);
    }

    // UniqueHandle RAII test
    static int closedCount = 0;
    struct TestHandleTraits {
        using HandleType = int;
        static constexpr auto Invalid() noexcept -> int {
            return -1;
        }
        static void Close(int) noexcept {
            ++closedCount;
        }
    };
    {
        Utils::UniqueHandle<TestHandleTraits> h1{7};
        CHECK(h1.valid() && h1.get() == 7);
        Utils::UniqueHandle h2{std::move(h1)};
        CHECK(!h1.valid() && h2.get() == 7); // NOLINT(bugprone-use-after-move)
    }
    CHECK(closedCount == 1);

    // BridgeValue::Object indexed lookup (> 8 fields)
    Reflect::BridgeValue::Object bigObj;
    for (int i = 0; i < 20; ++i) {
        bigObj.emplace_back("field_" + std::to_string(i), Reflect::BridgeValue{static_cast<std::int64_t>(i * 10)});
    }
    Reflect::BridgeValue bigVal{std::move(bigObj)};
    const auto*          found15 = bigVal.findField("field_15");
    CHECK(found15 != nullptr && std::get<std::int64_t>(found15->data) == 150);
    CHECK(bigVal.findField("missing_field") == nullptr);

    Reflect::MarshalContext          ctx{};
    const Reflect::ScopedOwnerPlugin ownerScope{"plugin-err"};

    auto inner = []() -> int { throw std::runtime_error("disk full"); };
    auto b1    = Reflect::ToBridge(inner, ctx);
    CHECK(b1.has_value());
    auto c1 = Reflect::FromBridge<std::function<int()>>(*b1, ctx);
    CHECK(c1.has_value());

    auto outer = [fn = *c1]() -> int { return fn(); };
    auto b2    = Reflect::ToBridge(outer, ctx);
    CHECK(b2.has_value());
    auto c2 = Reflect::FromBridge<Reflect::Callable<int()>>(*b2, ctx);
    CHECK(c2.has_value());

    auto res = c2->tryInvoke();
    CHECK(!res.has_value());
    CHECK(res.error().message == "disk full");

    CHECK(Event::EventBus::clearPlugin("plugin-err").has_value());
    CHECK(Event::EventBus::waitPluginIdle("plugin-err").has_value());
}

void testSingleChannelEventBus() {
    constexpr auto kernelToken = Core::Event::PacketBridgeAccess::token();

    Nt::Packet emittedPkt{
            .seq        = 1,
            .command    = "trpc.test.Echo",
            .uin        = "10001",
            .uid        = "u_10001",
            .encryption = Nt::Encryption::D2Key,
            .body       = {1, 2, 3},
            .injected   = false,
    };

    {
        const Nt::Packet* observedAddress = nullptr;
        auto              sub             = Event::EventBus::on<Event::Events::PacketSend>(
                [&](const Nt::Packet& pkt) { observedAddress = &pkt; }, Event::EventPriority::Highest, "CloverCore");
        CHECK(sub.has_value());

        auto cancelled = Event::EventBus::emit<Event::Events::PacketSend>(emittedPkt, kernelToken);
        CHECK(cancelled.has_value() && !*cancelled);
        CHECK(observedAddress == &emittedPkt);
    }

    std::vector<std::string> order;
    bool                     monitorSawCancel = false;
    std::string              monitorSawCmd;

    auto subHighest = Event::EventBus::on<Event::Events::PacketSend>(
            [&](Nt::Packet& pkt) {
                order.emplace_back("highest-cpp");
                pkt.seq = 777;
            },
            Event::EventPriority::Highest,
            "plugin-a");
    CHECK(subHighest.has_value());

    const auto dynId   = Event::EventBus::allocateSubscriptionId();
    auto       dynSlot = std::make_shared<MockDynamicJsSlot>(
            dynId, Event::EventPriority::Normal, "plugin-js", [&](Event::EventInvocation& inv) {
                order.emplace_back("normal-js");
                auto args = inv.bridgeArgs();
                CHECK(args.has_value() && args->size() == 1);

                Reflect::MarshalContext mctx{};
                auto                    seen = Reflect::FromBridge<Nt::Packet>((*args)[0], mctx);
                CHECK(seen.has_value());
                CHECK(seen->seq == 777);

                seen->command = "trpc.modified.ByJs";
                seen->body.push_back(0x99);
                auto updatedVal = Reflect::ToBridge(*seen, mctx);
                CHECK(updatedVal.has_value());
                std::vector updatedVec{std::move(*updatedVal)};
                CHECK(inv.commitBridgeMutation(updatedVec).has_value());
            });
    CHECK(Event::EventBus::addSlot(Event::Events::PacketSend::topic, dynSlot).has_value());
    Event::ScopedSubscription subNormalJs{dynId};

    auto subLowCancel = Event::EventBus::on<Event::Events::PacketSend>(
            [&](const Nt::Packet& pkt, const Event::InterceptEventContext<true>& ctx) {
                order.emplace_back("low-cpp-cancel");
                CHECK(pkt.seq == 777);
                CHECK(pkt.command == "trpc.modified.ByJs");
                CHECK((pkt.body == std::vector<std::uint8_t>{1, 2, 3, 0x99}));
                CHECK(ctx.cancel());
            },
            Event::EventPriority::Low,
            "plugin-b");
    CHECK(subLowCancel.has_value());

    auto subLowestSkipped = Event::EventBus::on<Event::Events::PacketSend>(
            [&](const Nt::Packet&) { order.emplace_back("lowest-should-not-run"); },
            Event::EventPriority::Lowest,
            "plugin-c");
    CHECK(subLowestSkipped.has_value());

    static_assert(std::is_signed_v<std::underlying_type_t<Event::EventPriority>>);
    static_assert(static_cast<int>(Event::EventPriority::Monitor) == -128);
    static_assert(Event::EventPriority::Monitor < Event::EventPriority::Lowest);
    static_assert(Event::EventPriority::Lowest < Event::EventPriority::Low);
    static_assert(Event::EventPriority::Low < Event::EventPriority::Normal);
    static_assert(Event::EventPriority::Normal < Event::EventPriority::High);
    static_assert(Event::EventPriority::High < Event::EventPriority::Highest);

    auto rejectMonitorMutable = Event::EventBus::on<Event::Events::PacketSend>(
            [](Nt::Packet&) {}, Event::EventPriority::Monitor, "plugin-bad");
    CHECK(!rejectMonitorMutable.has_value());
    CHECK(rejectMonitorMutable.error().code == static_cast<std::int32_t>(Reflect::BridgeErrorCode::ReadonlyViolation));

    auto rejectMonitorCancel = Event::EventBus::once<Event::Events::PacketSend>(
            [](const Nt::Packet&, Event::InterceptEventContext<true>&) {}, Event::EventPriority::Monitor, "plugin-bad");
    CHECK(!rejectMonitorCancel.has_value());
    CHECK(rejectMonitorCancel.error().code == static_cast<std::int32_t>(Reflect::BridgeErrorCode::ReadonlyViolation));

    bool monitorSawCancellable = true;
    auto subMonitor            = Event::EventBus::monitor<Event::Events::PacketSend>(
            [&](const Nt::Packet& pkt, const Event::ReadOnlyEventContext& ctx) {
                order.emplace_back("monitor");
                monitorSawCancel      = ctx.isCancelled();
                monitorSawCancellable = ctx.isCancellable();
                monitorSawCmd         = pkt.command;
            },
            "plugin-monitor");
    CHECK(subMonitor.has_value());

    bool onceMonitorFired = false;
    auto subOnceMonitor   = Event::EventBus::once<Event::Events::PacketSend>(
            [&](const Nt::Packet&, const Event::ReadOnlyEventContext& ctx) {
                order.emplace_back("monitor-once");
                onceMonitorFired = ctx.isCancelled() && !ctx.isCancellable();
            },
            Event::EventPriority::Monitor,
            "plugin-monitor-once");
    CHECK(subOnceMonitor.has_value());

    auto emitRes = Event::EventBus::emit<Event::Events::PacketSend>(emittedPkt, kernelToken);
    CHECK(emitRes.has_value() && *emitRes == true);
    CHECK((order == std::vector<std::string>{"highest-cpp", "normal-js", "low-cpp-cancel", "monitor", "monitor-once"}));
    CHECK(monitorSawCancel);
    CHECK(!monitorSawCancellable);
    CHECK(onceMonitorFired);
    CHECK(monitorSawCmd == "trpc.modified.ByJs");
    CHECK(emittedPkt.seq == 777);
    CHECK(emittedPkt.command == "trpc.modified.ByJs");

    {
        const Reflect::ScopedOwnerPlugin chatScope{"chat-helper"};

        auto spoofKernel = Event::EventBus::emit("clovernt:packet-send", 123);
        CHECK(!spoofKernel.has_value());
        CHECK(spoofKernel.error().code == static_cast<std::int32_t>(Reflect::BridgeErrorCode::PermissionDenied));

        auto spoofForeign = Event::EventBus::emit("other-plugin:secret", 123);
        CHECK(!spoofForeign.has_value());
        CHECK(spoofForeign.error().code == static_cast<std::int32_t>(Reflect::BridgeErrorCode::PermissionDenied));

        bool readyFired = false;
        auto subReady   = Event::EventBus::on("ready", [&] { readyFired = true; });
        CHECK(subReady.has_value());
        CHECK(Event::EventBus::listenerCount("chat-helper:ready") == 1);

        auto readyEmit = Event::EventBus::emit("ready");
        CHECK(readyEmit.has_value());
        CHECK(readyFired);

        auto subRpc = Event::EventBus::on(
                "chat-helper:rpc",
                [](const int                                 code,
                   std::string&                              tag,
                   const Reflect::Callable<int(int)>&        compute,
                   const Event::InterceptEventContext<true>& ctx) {
                    CHECK(ctx.sourcePlugin() == "chat-helper");
                    const auto computed = compute.tryInvoke(code);
                    CHECK(computed.has_value());
                    tag += ":" + std::to_string(*computed);
                },
                Event::EventPriority::Normal,
                "consumer-plugin");
        CHECK(subRpc.has_value());

        std::string rpcTag = "out";
        auto        rpcRes = Event::EventBus::emit("rpc", 6, rpcTag, [](const int x) { return x * 7; });
        CHECK(rpcRes.has_value() && !*rpcRes);
        CHECK(rpcTag == "out:42");
    }

    {
        const Reflect::ScopedOwnerPlugin concScope{"conc-plugin"};
        std::atomic                      onceCount{0};
        auto                             subOnce =
                Event::EventBus::once("conc-plugin:ping", [&] { onceCount.fetch_add(1, std::memory_order_relaxed); });
        CHECK(subOnce.has_value());

        constexpr int            kThreads = 8;
        std::latch               startGate{kThreads};
        std::vector<std::thread> workers;
        workers.reserve(kThreads);
        for (int i = 0; i < kThreads; ++i) {
            workers.emplace_back([&] {
                const Reflect::ScopedOwnerPlugin workerScope{"conc-plugin"};
                startGate.arrive_and_wait();
                (void) Event::EventBus::emit("conc-plugin:ping");
            });
        }
        for (auto& t: workers) {
            t.join();
        }
        CHECK(onceCount.load() == 1);
    }
}

void testMixedSubUnitOwnerKeyIsolation() {
    using Core::Plugin::LogicalNameOf;
    using Core::Plugin::MakeUnitOwnerKey;
    using Core::Plugin::SetOwnerKey;

    const auto coreOwner = MakeUnitOwnerKey("Hybrid", "core");
    const auto uiOwner   = MakeUnitOwnerKey("Hybrid", "ui");
    CHECK(coreOwner == "Hybrid#core");
    CHECK(uiOwner == "Hybrid#ui");
    CHECK(LogicalNameOf(coreOwner) == "Hybrid");
    CHECK(LogicalNameOf(uiOwner) == "Hybrid");

    int         coreHits = 0;
    int         uiHits   = 0;
    std::string seenSource;
    auto        subCore = Event::EventBus::on(
            "ready",
            [&](const Event::ReadOnlyEventContext& ctx) {
                ++coreHits;
                seenSource = std::string(ctx.sourcePlugin());
            },
            Event::EventPriority::Normal,
            coreOwner);
    auto subUi = Event::EventBus::on("ready", [&] { ++uiHits; }, Event::EventPriority::Normal, uiOwner);
    CHECK(subCore.has_value());
    CHECK(subUi.has_value());
    CHECK(Event::EventBus::listenerCount("Hybrid:ready") == 2);

    Plugin::Manifest unitManifest;
    unitManifest.name = "Hybrid";
    unitManifest.type = "native";
    auto nativeSub    = std::make_shared<Plugin::Plugin>(unitManifest, true);
    SetOwnerKey(nativeSub.get(), coreOwner);
    {
        gCurrentTestPlugin = std::move(nativeSub);
        CHECK(Reflect::CurrentOwnerPluginName() == "Hybrid#core");
        const auto emitted = Event::EventBus::emit("ready");
        gCurrentTestPlugin.reset();
        CHECK(emitted.has_value());
    }
    CHECK(coreHits == 1);
    CHECK(uiHits == 1);
    CHECK(seenSource == "Hybrid");

    {
        const Reflect::ScopedOwnerPlugin foreignScope{"Other#ui"};
        const auto                       denied = Event::EventBus::emit("Hybrid:ready");
        CHECK(!denied.has_value());
        CHECK(denied.error().code == static_cast<std::int32_t>(Reflect::BridgeErrorCode::PermissionDenied));
    }

    CHECK(Event::EventBus::clearPlugin(coreOwner).has_value());
    CHECK(Event::EventBus::waitPluginIdle(coreOwner).has_value());
    CHECK(Event::EventBus::listenerCount("Hybrid:ready") == 1);

    {
        const Reflect::ScopedOwnerPlugin uiScope{uiOwner};
        const auto                       emitted = Event::EventBus::emit("ready");
        CHECK(emitted.has_value());
    }
    CHECK(uiHits == 2);

    CHECK(Event::EventBus::clearPlugin(uiOwner).has_value());
    CHECK(Event::EventBus::waitPluginIdle(uiOwner).has_value());
    CHECK(Event::EventBus::listenerCount("Hybrid:ready") == 0);
}

void testVoidEventTopicAndLoggerFlush() {
    static_assert(std::tuple_size_v<Event::Events::All> == 51);

    using VoidPing = Event::EventTopic<"void-plugin:ping", void, false, true>;
    const Reflect::ScopedOwnerPlugin ownerScope{"void-plugin"};

    int  hits        = 0;
    bool monitorSeen = false;

    auto subNormal = Event::EventBus::on<VoidPing>(
            [&](const Event::InterceptEventContext<true>& ctx) {
                ++hits;
                if (hits == 2) {
                    CHECK(ctx.cancel());
                }
            },
            Event::EventPriority::Normal);
    CHECK(subNormal.has_value());

    auto subLow = Event::EventBus::on<VoidPing>([&] { ++hits; }, Event::EventPriority::Low);
    CHECK(subLow.has_value());

    auto subMon = Event::EventBus::monitor<VoidPing>(
            [&](const Event::ReadOnlyEventContext& ctx) { monitorSeen = ctx.isCancelled(); });
    CHECK(subMon.has_value());

    auto first = Event::EventBus::emit<VoidPing>();
    CHECK(first.has_value() && !*first);
    CHECK(hits == 2);
    CHECK(!monitorSeen);

    hits        = 1;
    auto second = Event::EventBus::emit<VoidPing>();
    CHECK(second.has_value() && *second);
    CHECK(hits == 2);
    CHECK(monitorSeen);

    struct ReentrantFlushConsumer final : LogConsumer {
        explicit ReentrantFlushConsumer(std::shared_ptr<Logger> logRef) : logger(std::move(logRef)) {}

        void consume(LogMessage const&, std::string_view, std::string_view) override {
            std::lock_guard lock(mutex);
            logger->flush();
            ++consumed;
        }

        void flush() override {
            std::lock_guard lock(mutex);
            ++flushed;
        }

        std::shared_ptr<Logger> logger;
        std::mutex              mutex;
        std::atomic<int>        consumed{0};
        std::atomic<int>        flushed{0};
    };

    auto log = LoggerRegistry::getInstance().getOrCreate("TestReentrantFlush");
    log->setOutputConsole(false);
    auto consumer   = std::make_shared<ReentrantFlushConsumer>(log);
    auto consumerId = log->addConsumer(consumer);
    CHECK(consumerId.has_value());
    log->info("hello reentrant flush");
    log->flush();
    CHECK(consumer->consumed.load() == 1);
    CHECK(consumer->flushed.load() == 1);
    CHECK(log->removeConsumer(*consumerId).has_value());
}

auto CoroMoveOnlyPtr(const int v) -> Async::Future<std::unique_ptr<int>> {
    co_return std::make_unique<int>(v * 3);
}

auto CoroVoidFail(const bool fail) -> Async::Future<void> {
    if (fail) {
        co_return Unexpected(ErrorCategory::General, CommonErrorCode::InvalidArgument, "void-coro-rejected");
    }
    co_return {};
}

void TestGenericReflectionAndNativeFuture() {
    static_assert(Reflect::qualifiedTypeNameOf<std::string>.view() == "std::string");
    static_assert(Reflect::qualifiedTypeNameOf<std::string_view>.view() == "std::string_view");
    static_assert(!Reflect::qualifiedTypeNameOf<std::vector<std::string>>.view().contains("__Cr"));

    static_assert(Reflect::EnumNameOf(SpeedMode::Eco) == "Eco");
    static_assert(Reflect::EnumNameOf(SpeedMode::Turbo) == "Turbo");
    static_assert(Reflect::EnumFromName<SpeedMode>("Turbo") == SpeedMode::Turbo);
    static_assert(Reflect::IsKnownEnumValue(SpeedMode::Eco));
    const auto* enumSchema = Reflect::SchemaOf<SpeedMode>();
    CHECK(enumSchema->kind == Reflect::SchemaKind::Enum);
    CHECK(enumSchema->enumEntries.size() == 2);
    auto parsedEnum = Reflect::FromBridge<SpeedMode>(Reflect::BridgeValue{std::string("Turbo")});
    CHECK(parsedEnum.has_value() && *parsedEnum == SpeedMode::Turbo);

    static_assert(Reflect::aggregateArity<Agg64> == 64);
    static_assert(Reflect::rawAggregateFieldName<Agg64, 0> == "f00");
    static_assert(Reflect::rawAggregateFieldName<Agg64, 63> == "f63");
    static_assert(Reflect::aggregateArity<NonDefaultAggregate> == 2);
    const auto* nonDefSchema = Reflect::SchemaOf<NonDefaultAggregate>();
    CHECK(nonDefSchema->kind == Reflect::SchemaKind::Aggregate);
    CHECK(nonDefSchema->fields.size() == 2);
    CHECK(nonDefSchema->fields[0].name == "token");
    CHECK(nonDefSchema->fields[1].name == "tag");

    AttributedRecord         rec{.id = "doc-1", .score = 99, .secretCache = "do-not-serialize"};
    std::vector<std::string> visitedFields;
    Reflect::ForEachField(rec, [&](const std::string_view name, auto& val) {
        visitedFields.emplace_back(name);
        if constexpr (std::same_as<std::remove_cvref_t<decltype(val)>, int>) {
            val += 1;
        }
    });
    CHECK((visitedFields == std::vector<std::string>{"_id", "score"}));
    CHECK(rec.score == 100);

    auto recBv = Reflect::ToBridge(rec);
    CHECK(recBv.has_value());
    CHECK(recBv->findField("_id") != nullptr);
    CHECK(recBv->findField("secretCache") == nullptr);
    auto recRoundtrip = Reflect::FromBridge<AttributedRecord>(*recBv);
    CHECK(recRoundtrip.has_value());
    CHECK(recRoundtrip->id == "doc-1" && recRoundtrip->score == 100 && recRoundtrip->secretCache.empty());

    auto recWire = Reflect::EncodeWire(rec);
    CHECK(recWire.has_value());
    auto recWireDecoded = Reflect::DecodeWire<AttributedRecord>(recWire->span());
    CHECK(recWireDecoded.has_value());
    CHECK(recWireDecoded->id == "doc-1" && recWireDecoded->score == 100 && recWireDecoded->secretCache.empty());

    Dog         rex{"Rex", 4};
    const auto* dogDesc = Reflect::ClassDescriptorOf<Dog>();
    const auto* ageProp = dogDesc->findProperty("age");
    CHECK(ageProp != nullptr && ageProp->rawConst != nullptr && ageProp->rawMut != nullptr);
    if (auto mutRef = ageProp->rawMut(&rex); int* pAge = mutRef.as<int>()) {
        *pAge = 9;
    }
    CHECK(rex.age == 9);
    CHECK(*ageProp->rawConst(&rex).as<int>() == 9);

    CHECK(Reflect::SchemaOf<std::shared_ptr<Dog>>()->kind == Reflect::SchemaKind::Class);
    CHECK(Reflect::SchemaOf<Reflect::Borrowed<Dog>>()->kind == Reflect::SchemaKind::BorrowedClass);
    CHECK(Reflect::SchemaOf<Reflect::Callable<int(std::string)>>()->kind == Reflect::SchemaKind::Callable);
    CHECK(Reflect::SchemaOf<Async::Future<int>>()->kind == Reflect::SchemaKind::Async);
    const auto* recNodeSchema = Reflect::SchemaOf<RecursiveNode>();
    CHECK(recNodeSchema->kind == Reflect::SchemaKind::Aggregate);
    CHECK(recNodeSchema->fields.size() == 2);

    {
        const Reflect::ScopedOwnerPlugin tempOwner{std::string("ephemeral-") + "owner"};
        CHECK(Reflect::CurrentOwnerPluginName() == "ephemeral-owner");
    }

    auto ptrRes = CoroMoveOnlyPtr(14).get();
    CHECK(ptrRes.has_value() && **ptrRes == 42);

    auto voidErr = CoroVoidFail(true).get();
    CHECK(!voidErr.has_value() && voidErr.error().message == "void-coro-rejected");
    CHECK(CoroVoidFail(false).get().has_value());

    struct InlineExecutor final : Async::IExecutor {
        int  dispatches{0};
        void execute(std::function<void()> task) override {
            ++dispatches;
            task();
        }
    } exec;
    auto [fut, prom]     = Async::MakePromise<std::unique_ptr<int>>();
    int observedMoveOnly = 0;
    std::move(fut).then(exec, [&](Expected<std::unique_ptr<int>> out) {
        if (out && *out) {
            observedMoveOnly = **out;
        }
    });
    prom.resolve(std::make_unique<int>(77));
    CHECK(exec.dispatches == 1 && observedMoveOnly == 77);

    Reflect::WireWriter ww;
    static_assert(std::same_as<decltype(ww.span()), std::span<const std::byte>>);
    ww.writeHeader(static_cast<std::uint8_t>(Reflect::WireFrameFlags::None),
                   Reflect::WireSchemaHashOf<std::vector<std::string>>());
    ww.writeVarUint(50'000'000u); // claims 50M strings in a 16-byte frame!
    auto rejectedTruncated = Reflect::DecodeWire<std::vector<std::string>>(ww.span());
    CHECK(!rejectedTruncated.has_value());
    CHECK(rejectedTruncated.error().code == static_cast<std::int32_t>(Reflect::BridgeErrorCode::WireCorrupted));

    {
        std::vector<std::string> propNames;
        Reflect::ForEachPropertyDesc<Dog>([&](const auto& desc) { propNames.emplace_back(desc.name); });
        CHECK(!propNames.empty());
        CHECK(std::ranges::find(propNames, "age") != propNames.end());

        std::vector<std::string> methodNames;
        Reflect::ForEachMethodDesc<Dog>([&](const auto& desc) { methodNames.emplace_back(desc.name); });
        CHECK(!methodNames.empty());

        std::vector<std::string> visitedPropNames;
        int                      observedAge = -1;
        Reflect::VisitProperties(rex, [&](const std::string_view name, const auto& val) {
            visitedPropNames.emplace_back(name);
            if constexpr (std::same_as<std::remove_cvref_t<decltype(val)>, int>) {
                if (name == "age") {
                    observedAge = val;
                }
            }
        });
        CHECK(observedAge == 9);
        CHECK(std::ranges::find(visitedPropNames, "age") != visitedPropNames.end());
    }

    {
        Reflect::BridgeValue::Object obj;
        for (int i = 0; i < 16; ++i) {
            obj.emplace_back("field_" + std::to_string(i), Reflect::BridgeValue{static_cast<std::int64_t>(i * 10)});
        }
        CHECK(obj.size() == 16);
        for (int i = 0; i < 16; ++i) {
            const auto  key = "field_" + std::to_string(i);
            const auto* v   = obj.findField(key);
            CHECK(v != nullptr && std::get<std::int64_t>(v->data) == static_cast<std::int64_t>(i) * 10);
        }
        if (auto* f12 = obj.findField("field_12")) {
            *f12 = Reflect::BridgeValue{std::int64_t{12345}};
        }
        CHECK(obj.size() == 16);
        CHECK(obj.findField("field_12") != nullptr && std::get<std::int64_t>(obj.findField("field_12")->data) == 12345);
        CHECK(obj.findField("nonexistent_key") == nullptr);
    }

    {
        static constexpr auto kPluginDomain = ErrorDomain::Make("DemoPlugin.Network");
        static constexpr auto kOtherDomain  = ErrorDomain::Make("DemoPlugin.Other");
        const auto            err           = MakeError(kPluginDomain, 404, "route not found");
        CHECK(err.category == ErrorCategory::Custom);
        CHECK(err.domainName() == "DemoPlugin.Network");
        CHECK(err.inDomain(kPluginDomain));
        CHECK(!err.inDomain(kOtherDomain));
        CHECK(err.code == 404);
    }
}

void TestSubsystemManagerDependencyOrderAndCycles() {
    using namespace Core::Subsystems;

    auto& mgr = SubsystemManager::getInstance();

    {
        std::vector<std::string> log;

        struct TraceSubsystem : ISubsystem {
            std::string               tag;
            std::vector<std::string>* out{};

            TraceSubsystem(std::string t, std::vector<std::string>* o) : tag(std::move(t)), out(o) {}

            auto onLoad() -> Expected<void> override {
                out->push_back("load:" + tag);
                return {};
            }
            auto onEnable() -> Expected<void> override {
                out->push_back("enable:" + tag);
                return {};
            }
            auto onDisable() -> Expected<void> override {
                out->push_back("disable:" + tag);
                return {};
            }
            auto onUnload() -> Expected<void> override {
                out->push_back("unload:" + tag);
                return {};
            }
        };

        struct SubC final : TraceSubsystem {
            using TraceSubsystem::TraceSubsystem;
        };
        struct SubB final : TraceSubsystem {
            using TraceSubsystem::TraceSubsystem;
        };
        struct SubA final : TraceSubsystem {
            using TraceSubsystem::TraceSubsystem;
        };

        CHECK(mgr.initialize().has_value());
        CHECK(mgr.registerSubsystem<SubC>(
                         "SubC",
                         "Consumer",
                         [&log] { return std::make_unique<SubC>("C", &log); },
                         SubsystemDeps<SubB>())
                      .has_value());
        CHECK(mgr.registerSubsystem<SubB>(
                         "SubB", "Middle", [&log] { return std::make_unique<SubB>("B", &log); }, SubsystemDeps<SubA>())
                      .has_value());
        CHECK(mgr.registerSubsystem<SubA>("SubA", "Base", [&log] {
                     return std::make_unique<SubA>("A", &log);
                 }).has_value());

        CHECK(mgr.loadAll().has_value());
        CHECK(mgr.enableAll().has_value());
        CHECK(mgr.disableAll().has_value());
        CHECK(mgr.unloadAll().has_value());
        CHECK(mgr.destroy().has_value());

        const std::vector<std::string> expected{
                "load:A",
                "load:B",
                "load:C",
                "enable:A",
                "enable:B",
                "enable:C",
                "disable:C",
                "disable:B",
                "disable:A",
                "unload:C",
                "unload:B",
                "unload:A",
        };
        CHECK(log == expected);
    }

    struct NoopSubsystem : ISubsystem {
        auto onEnable() -> Expected<void> override {
            return {};
        }
        auto onDisable() -> Expected<void> override {
            return {};
        }
    };

    {
        struct CycleX final : NoopSubsystem {};
        struct CycleY final : NoopSubsystem {};

        CHECK(mgr.initialize().has_value());
        CHECK(mgr.registerSubsystem<CycleX>("CycleX", "X", SubsystemDeps<CycleY>()).has_value());
        CHECK(mgr.registerSubsystem<CycleY>("CycleY", "Y", SubsystemDeps<CycleX>()).has_value());
        const auto res = mgr.loadAll();
        CHECK(!res.has_value());
        CHECK(res.error().code == static_cast<std::int32_t>(CommonErrorCode::InvalidState));
        CHECK(mgr.destroy().has_value());
    }

    {
        struct MissingDep final : NoopSubsystem {};
        struct Dependent final : NoopSubsystem {};

        CHECK(mgr.initialize().has_value());
        CHECK(mgr.registerSubsystem<Dependent>("Dependent", "D", SubsystemDeps<MissingDep>()).has_value());
        const auto res = mgr.loadAll();
        CHECK(!res.has_value());
        CHECK(res.error().code == static_cast<std::int32_t>(CommonErrorCode::NotFound));
        CHECK(mgr.destroy().has_value());
    }
}

void TestMemoryLeakRegressions() {
    {
        auto [futInt, promInt] = Async::MakePromise<int>();
        std::atomic<bool> guardDestroyed{false};
        struct ScopeProbe {
            std::atomic<bool>& flag;
            ~ScopeProbe() noexcept {
                flag.store(true, std::memory_order_release);
            }
        };

        auto coro = [&guardDestroyed](Async::Future<int> inner) -> Async::Future<int> {
            const ScopeProbe probe{guardDestroyed};
            const auto       res = co_await std::move(inner);
            if (!res) {
                co_return Unexpected(res.error());
            }
            co_return *res + 1;
        };

        auto outerFut = coro(std::move(futInt));
        CHECK(!outerFut.ready());
        CHECK(!guardDestroyed.load(std::memory_order_acquire));

        {
            auto dropped = std::move(promInt);
            (void) dropped;
        }

        CHECK(outerFut.ready());
        CHECK(guardDestroyed.load(std::memory_order_acquire));
        const auto res = outerFut.get();
        CHECK(!res.has_value());
    }

    {
        auto [futVoid, promVoid] = Async::MakePromise<void>();
        auto copyProm            = promVoid;
        {
            auto tmp = std::move(promVoid);
            (void) tmp;
        }
        // Still one producer alive (copyProm), must stay pending.
        CHECK(!futVoid.ready());
        {
            auto tmp = std::move(copyProm);
            (void) tmp;
        }
        CHECK(futVoid.ready());
        CHECK(!futVoid.get().has_value());
    }

    {
        bool rejected = false;
        {
            auto asyncState = Reflect::BridgeAsyncState::create();
            asyncState->then(
                    [&rejected](const Expected<Reflect::BridgeValue>& outcome) { rejected = !outcome.has_value(); });
            CHECK(!rejected);
        }
        CHECK(rejected);
    }

    {
        std::array<std::byte, 16> rawBytes{};
        auto                      buf = Reflect::ByteBuffer::wrapExternal(rawBytes.data(), rawBytes.size());
        CHECK(buf.block() != nullptr);
        int removedCalled = 0;
        int keptCalled    = 0;
        for (int i = 0; i < 64; ++i) {
            const auto token = buf.block()->addRevokeHook([&removedCalled] { ++removedCalled; });
            CHECK(token != 0);
            buf.block()->removeRevokeHook(token);
        }
        const auto keptToken = buf.block()->addRevokeHook([&keptCalled] { ++keptCalled; });
        CHECK(keptToken != 0);
        buf.block()->revoke();
        CHECK(removedCalled == 0);
        CHECK(keptCalled == 1);
    }

    {
        std::vector<Event::SubscriptionId> onceIds;
        int                                fired = 0;
        for (int i = 0; i < 16; ++i) {
            auto sub = Event::EventBus::once(
                    "leaktest:once", [&](const std::string&) { ++fired; }, Event::EventPriority::Normal, "CloverCore");
            CHECK(sub.has_value());
            onceIds.push_back(sub->release());
        }
        CHECK(Event::EventBus::emit("leaktest:once", std::string{"ping"}).has_value());
        CHECK(fired == 16);
        auto keep = Event::EventBus::on(
                "leaktest:once", [](const std::string&) {}, Event::EventPriority::Normal, "CloverCore");
        CHECK(keep.has_value());
        for (const auto id: onceIds) {
            CHECK(!Event::EventBus::hasSubscription(id));
        }
        keep->unsubscribe();
    }
}

} // namespace

int main() {
    return Test::RunSuite("CloverEventTests", [] {
        auto&      mgr  = Core::Subsystems::SubsystemManager::getInstance();
        const auto init = mgr.initialize();
        CHECK(init.has_value());
        CHECK(mgr.registerSubsystem<Core::Subsystems::EventRuntime>("EventRuntime", "Test EventRuntime").has_value());
        CHECK(mgr.loadAll().has_value());
        CHECK(mgr.enableAll().has_value());

        testValueAndAggregateMarshaling();
        testSharedObjectAndProxy();
        testScopedBorrow();
        testCallableAndAsync();
        testErrorNormalizationAndNoNesting();
        testSingleChannelEventBus();
        testMixedSubUnitOwnerKeyIsolation();
        testVoidEventTopicAndLoggerFlush();
        TestGenericReflectionAndNativeFuture();
        TestMemoryLeakRegressions();

        CHECK(mgr.destroy().has_value());
        TestSubsystemManagerDependencyOrderAndCycles();
    });
}
