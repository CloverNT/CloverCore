#include <CloverNT/API/Plugin/PluginManager.hpp>
#include <CloverNT/API/Shim/Shim.hpp>
#include <CloverNT/API/Shim/Thunk.hpp>
#include <CloverNT/Core/Shim.hpp>

#include <QQNT/v8-internal.h>
#include <QQNT/v8.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <exception>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace CloverNT::Plugin {
auto PluginManager::currentPlugin() -> std::shared_ptr<Plugin> {
    return nullptr;
}
} // namespace CloverNT::Plugin

namespace {

int gAssertions = 0;

void checkImpl(const bool cond, const char* const expr, const char* const file, const int line) {
    ++gAssertions;
    if (!cond) {
        std::cerr << "[FAIL] " << file << ":" << line << " assertion failed: " << expr << "\n";
        throw std::runtime_error(std::string("Assertion failed: ") + expr);
    }
}

#define CHECK(expr) checkImpl(static_cast<bool>(expr), #expr, __FILE__, __LINE__)

struct NonTrivialHandle {
    std::uintptr_t slot{};
    std::uint64_t  checksum{};

    NonTrivialHandle() noexcept : slot(0), checksum(0xA5A5A5A5ULL) {}
    explicit NonTrivialHandle(const std::uintptr_t s) noexcept : slot(s), checksum(s ^ 0x5A5A5A5A5A5A5A5AULL) {}
    NonTrivialHandle(const NonTrivialHandle& other) noexcept : slot(other.slot), checksum(other.checksum) {}
    auto operator=(const NonTrivialHandle& other) noexcept -> NonTrivialHandle& = default;
    ~NonTrivialHandle() {
        slot ^= 0; // non-trivial destructor
    }

    [[nodiscard]] bool valid() const noexcept {
        return checksum == (slot ^ 0x5A5A5A5A5A5A5A5AULL);
    }
};

#if defined(_MSC_VER)
struct __single_inheritance MockReceiver {
#else
struct MockReceiver {
#endif
    std::uint64_t magic{0xCAFEBABE12345678ULL};
    std::uint16_t lastTag{0xFFFFu};
    int           lastIndex{-1};

    auto getHandleTagged(const int index, const std::uint16_t tag) -> NonTrivialHandle {
        CHECK(magic == 0xCAFEBABE12345678ULL);
        lastIndex = index;
        lastTag   = tag;
        return NonTrivialHandle(static_cast<std::uintptr_t>(0x100000 + index * 16 + tag));
    }

    auto slowGetTagged(const int index, const std::uint16_t tag) -> void* {
        CHECK(magic == 0xCAFEBABE12345678ULL);
        lastIndex = index;
        lastTag   = tag;
        return reinterpret_cast<void*>(static_cast<std::uintptr_t>(0x800000 + index * 8 + tag));
    }

    auto slowGetUntagged(const int index) -> void* {
        CHECK(magic == 0xCAFEBABE12345678ULL);
        lastIndex = index;
        lastTag   = 0x7777u;
        return reinterpret_cast<void*>(static_cast<std::uintptr_t>(0x900000 + index * 8));
    }

    auto externalValueTagged(const std::uint16_t tag) const -> void* {
        CHECK(magic == 0xCAFEBABE12345678ULL);
        return reinterpret_cast<void*>(0xABCD0000ULL + tag);
    }

    auto writeUtf8V2Mock(v8::Isolate*,
                         char* const        buffer,
                         const std::size_t  capacity,
                         const int          flags,
                         std::size_t* const processedOut) const -> std::size_t {
        CHECK(magic == 0xCAFEBABE12345678ULL);
        constexpr std::string_view kPayload = "hello";
        const bool                 nullTerm = (flags & 1) != 0;
        const std::size_t toCopy = std::min(kPayload.size(), nullTerm && capacity > 0 ? capacity - 1 : capacity);
        if (buffer != nullptr && toCopy > 0) {
            std::memcpy(buffer, kPayload.data(), toCopy);
        }
        if (nullTerm && buffer != nullptr && capacity > toCopy) {
            buffer[toCopy] = '\0';
        }
        if (processedOut != nullptr) {
            *processedOut = toCopy;
        }
        return nullTerm ? toCopy + 1 : toCopy;
    }
};

void testCanonicalization() {
    using CloverNT::Shim::canonicalize;

    CHECK(canonicalize("v8::String::NewFromUtf8(v8::Isolate*, const char*, v8::NewStringType, int)") ==
          canonicalize("v8::String::NewFromUtf8(v8::Isolate *, char const *, enum v8::NewStringType, int)"));

    CHECK(canonicalize("v8::Function::New(v8::Local<v8::Context>, void(*)(const v8::FunctionCallbackInfo<v8::Value>&), "
                       "v8::Local<v8::Data>, int, v8::ConstructorBehavior, v8::SideEffectType)") ==
          canonicalize("v8::Function::New(class v8::Local<class v8::Context>, "
                       "void (__cdecl *)(class v8::FunctionCallbackInfo<class v8::Value> const &), "
                       "class v8::Local<class v8::Data>, int, enum v8::ConstructorBehavior, enum v8::SideEffectType)"));

    CHECK(canonicalize("v8::HandleScope::CreateHandle(v8::Isolate*, unsigned __int64)") ==
          canonicalize("v8::HandleScope::CreateHandle(v8::Isolate*, unsigned long)"));
    CHECK(canonicalize("v8::HandleScope::CreateHandle(v8::Isolate*, std::uint64_t)") ==
          canonicalize("v8::HandleScope::CreateHandle(v8::Isolate*, size_t)"));

    CHECK(canonicalize("v8::MaybeLocal<v8::Value> node::LoadEnvironment(node::Environment*, "
                       "std::__Cr::function<v8::MaybeLocal<v8::Value>(const node::StartExecutionCallbackInfo&)>, "
                       "std::__Cr::function<void(node::Environment*, v8::Local<v8::Value>, v8::Local<v8::Value>)>)") ==
          canonicalize("node::LoadEnvironment(node::Environment*, "
                       "std::function<v8::MaybeLocal<v8::Value>(node::StartExecutionCallbackInfo const&)>, "
                       "std::function<void(node::Environment*, v8::Local<v8::Value>, v8::Local<v8::Value>)>)"));

    CHECK(canonicalize("void* v8::External::Value(void) const __ptr64") == canonicalize("v8::External::Value() const"));

#if defined(CloverNT_SYSTEM_WINDOWS)
    CHECK(canonicalize("?SlowGetAlignedPointerFromInternalField@Object@v8@@AEAAPEAXHG@Z") ==
          canonicalize("v8::Object::SlowGetAlignedPointerFromInternalField(int, uint16_t)"));
    CHECK(canonicalize("?LoadEnvironment@node@@YA?AV?$MaybeLocal@VValue@v8@@@v8@@PEAVEnvironment@1@"
                       "V?$function@$$A6A?AV?$MaybeLocal@VValue@v8@@@v8@@AEBUStartExecutionCallbackInfo@node@@@Z@__Cr@"
                       "std@@V?$function@$$A6AXPEAVEnvironment@node@@V?$Local@VValue@v8@@@v8@@1@Z@67@@Z") ==
          canonicalize("node::LoadEnvironment(node::Environment*, "
                       "std::function<v8::MaybeLocal<v8::Value>(node::StartExecutionCallbackInfo const&)>, "
                       "std::function<void(node::Environment*, v8::Local<v8::Value>, v8::Local<v8::Value>)>)"));
#elif defined(CloverNT_SYSTEM_LINUX) || defined(CloverNT_SYSTEM_MACOS)
    CHECK(canonicalize("_ZN2v86Object38SlowGetAlignedPointerFromInternalFieldEit") ==
          canonicalize("v8::Object::SlowGetAlignedPointerFromInternalField(int, uint16_t)"));
    CHECK(canonicalize("_ZN4node15LoadEnvironmentEPNS_11EnvironmentENSt4__Cr8functionIFN2v810MaybeLocalINS4_5ValueEEERK"
                       "NS_26StartExecutionCallbackInfoEEEENS3_IFvS1_NS4_5LocalIS6_EESE_EEE") ==
          canonicalize("node::LoadEnvironment(node::Environment*, "
                       "std::function<v8::MaybeLocal<v8::Value>(node::StartExecutionCallbackInfo const&)>, "
                       "std::function<void(node::Environment*, v8::Local<v8::Value>, v8::Local<v8::Value>)>)"));
#endif
}

void testMemberAndStaticSretThunks() {
    using namespace CloverNT::Shim;

    constexpr AdapterBuilder builder =
            makeMemberAdapter<NonTrivialHandle(int),
                              NonTrivialHandle(int, std::uint16_t),
                              [](auto target, void* self, const int idx) -> NonTrivialHandle {
                                  const auto* recv = static_cast<MockReceiver*>(self);
                                  CHECK(recv->magic == 0xCAFEBABE12345678ULL);
                                  return target(idx, std::uint16_t{42});
                              }>();

    void* const targetCode = Detail::memberPointerToAddress(&MockReceiver::getHandleTagged);
    void* const thunkCode  = builder(targetCode);
    CHECK(thunkCode != nullptr);

    using UntagMemFn       = NonTrivialHandle (MockReceiver::*)(int);
    const auto untagCaller = Detail::addressToMemberPointer<UntagMemFn>(thunkCode);

    MockReceiver receiver{};
    const auto   result = (receiver.*untagCaller)(7);
    CHECK(result.valid());
    CHECK(result.slot == 0x100000u + 7u * 16u + 42u);
    CHECK(receiver.lastIndex == 7);
    CHECK(receiver.lastTag == 42u);

    static auto staticTarget = +[](const int base, const std::uint16_t tag) -> NonTrivialHandle {
        return NonTrivialHandle(static_cast<std::uintptr_t>(base * 100 + tag));
    };
    constexpr AdapterBuilder staticBuilder =
            makeStaticAdapter<NonTrivialHandle(int),
                              NonTrivialHandle(int, std::uint16_t),
                              [](auto target, const int base) -> NonTrivialHandle { return target(base, 9u); }>();
    auto* const staticThunk =
            reinterpret_cast<NonTrivialHandle (*)(int)>(staticBuilder(reinterpret_cast<void*>(staticTarget)));
    CHECK(staticThunk != nullptr);
    const auto staticRes = staticThunk(5);
    CHECK(staticRes.valid());
    CHECK(staticRes.slot == 509u);
}

auto mockIsolateGetCurrent() -> v8::Isolate* {
    return reinterpret_cast<v8::Isolate*>(0x1122334455660000ULL);
}

auto mockCreateHandleV14(v8::Isolate* const iso, const std::uint64_t val) -> std::uint64_t* {
    static std::uint64_t slot = 0;
    slot                      = reinterpret_cast<std::uintptr_t>(iso) ^ val;
    return &slot;
}

auto mockExceptionError2(const v8::Local<v8::String> msg, const v8::Local<v8::Value>) -> v8::Local<v8::Value> {
    std::uintptr_t raw = 0;
    std::memcpy(&raw, &msg, sizeof(raw));
    raw ^= 0xE110ULL;
    v8::Local<v8::Value> out;
    std::memcpy(&out, &raw, sizeof(out));
    return out;
}

auto mockExceptionTypeError2(const v8::Local<v8::String> msg, const v8::Local<v8::Value>) -> v8::Local<v8::Value> {
    std::uintptr_t raw = 0;
    std::memcpy(&raw, &msg, sizeof(raw));
    raw ^= 0x719EULL;
    v8::Local<v8::Value> out;
    std::memcpy(&out, &raw, sizeof(out));
    return out;
}

void testBuiltinBidirectionalRules() {
    using namespace CloverNT::Shim;
    using CloverNT::Core::Shim::clearSyntheticExports;
    using CloverNT::Core::Shim::registerSyntheticExport;

    initialize();
    clearSyntheticExports();

    registerSyntheticExport("v8::Isolate::GetCurrent()", reinterpret_cast<void*>(&mockIsolateGetCurrent));
    registerSyntheticExport("v8::HandleScope::CreateHandle(v8::Isolate*, uint64_t)",
                            reinterpret_cast<void*>(&mockCreateHandleV14));

    const auto aliasHit = lookup("v8::HandleScope::CreateHandle(v8::internal::Isolate*, uint64_t)");
    CHECK(aliasHit.kind == ResolutionKind::Alias);
    auto* const createFn = reinterpret_cast<std::uint64_t* (*)(void*, std::uint64_t)>(aliasHit.address);
    CHECK(*createFn(reinterpret_cast<void*>(0x1000ULL), 0x55ULL) == (0x1000ULL ^ 0x55ULL));

    registerSyntheticExport("v8::Object::SlowGetAlignedPointerFromInternalField(int, uint16_t)",
                            Detail::memberPointerToAddress(&MockReceiver::slowGetTagged));
    const auto fwdSlow = lookup("v8::Object::SlowGetAlignedPointerFromInternalField(int)");
    CHECK(fwdSlow.kind == ResolutionKind::Adapter);
    const auto fwdMemFn = Detail::addressToMemberPointer<void* (MockReceiver::*)(int)>(fwdSlow.address);

    MockReceiver obj{};
    CHECK((obj.*fwdMemFn)(3) == reinterpret_cast<void*>(static_cast<std::uintptr_t>(0x800000 + 3 * 8)));
    CHECK(obj.lastIndex == 3);
    CHECK(obj.lastTag == 0u);

    clearSyntheticExports();
    registerSyntheticExport("v8::Isolate::GetCurrent()", reinterpret_cast<void*>(&mockIsolateGetCurrent));
    registerSyntheticExport("v8::Object::SlowGetAlignedPointerFromInternalField(int)",
                            Detail::memberPointerToAddress(&MockReceiver::slowGetUntagged));
    const auto revSlow = lookup("v8::Object::SlowGetAlignedPointerFromInternalField(int, uint16_t)");
    CHECK(revSlow.kind == ResolutionKind::Adapter);
    const auto revMemFn = Detail::addressToMemberPointer<void* (MockReceiver::*)(int, std::uint16_t)>(revSlow.address);
    CHECK((obj.*revMemFn)(5, 99u) == reinterpret_cast<void*>(static_cast<std::uintptr_t>(0x900000 + 5 * 8)));
    CHECK(obj.lastIndex == 5);
    CHECK(obj.lastTag == 0x7777u);

    registerSyntheticExport("v8::External::Value(uint16_t) const",
                            Detail::memberPointerToAddress(&MockReceiver::externalValueTagged));
    const auto extVal = lookup("v8::External::Value() const");
    CHECK(extVal.kind == ResolutionKind::Adapter);
    const auto extMemFn = Detail::addressToMemberPointer<void* (MockReceiver::*)() const>(extVal.address);
    CHECK((obj.*extMemFn)() == reinterpret_cast<void*>(0xABCD0000ULL));

    auto* const tagFallback = resolve<std::uint64_t (*)(std::uint16_t)>("v8::ToExternalPointerTag(uint16_t)");
    CHECK(tagFallback != nullptr);
    CHECK(tagFallback(12u) == 0u);

    registerSyntheticExport("v8::String::WriteUtf8V2(v8::Isolate*, char*, size_t, int, size_t*) const",
                            Detail::memberPointerToAddress(&MockReceiver::writeUtf8V2Mock));
    const auto writeUtf8V1 = lookup("v8::String::WriteUtf8(v8::Isolate*, char*, int, int*, int) const");
    CHECK(writeUtf8V1.kind == ResolutionKind::Adapter);
    const auto writeV1Fn =
            Detail::addressToMemberPointer<int (MockReceiver::*)(v8::Isolate*, char*, int, int*, int) const>(
                    writeUtf8V1.address);

    std::array<char, 16> buf{};
    int                  nchars  = -1;
    const int            written = (obj.*writeV1Fn)(nullptr, buf.data(), static_cast<int>(buf.size()), &nchars, 0);
    CHECK(written == 6); // "hello\0"
    CHECK(nchars == 5);
    CHECK(std::string_view(buf.data()) == "hello");

    registerSyntheticExport("v8::Exception::Error(v8::Local<v8::String>, v8::Local<v8::Value>)",
                            reinterpret_cast<void*>(&mockExceptionError2));
    registerSyntheticExport("v8::Exception::TypeError(v8::Local<v8::String>, v8::Local<v8::Value>)",
                            reinterpret_cast<void*>(&mockExceptionTypeError2));

    auto* const err1 =
            resolve<v8::Local<v8::Value> (*)(v8::Local<v8::String>)>("v8::Exception::Error(v8::Local<v8::String>)");
    auto* const typeErr1 =
            resolve<v8::Local<v8::Value> (*)(v8::Local<v8::String>)>("v8::Exception::TypeError(v8::Local<v8::String>)");
    CHECK(err1 != nullptr && typeErr1 != nullptr && err1 != typeErr1);

    v8::Local<v8::String>    fakeStr;
    constexpr std::uintptr_t seed = 0x12340000ULL;
    std::memcpy(&fakeStr, &seed, sizeof(fakeStr));
    const auto     errOut     = err1(fakeStr);
    const auto     typeErrOut = typeErr1(fakeStr);
    std::uintptr_t errRaw = 0, typeErrRaw = 0;
    std::memcpy(&errRaw, &errOut, sizeof(errRaw));
    std::memcpy(&typeErrRaw, &typeErrOut, sizeof(typeErrRaw));
    CHECK(errRaw == (seed ^ 0xE110ULL));
    CHECK(typeErrRaw == (seed ^ 0x719EULL));

    const auto missing = lookup("v8::JSON::Parse(v8::Local<v8::Context>, v8::Local<v8::String>)");
    CHECK(!missing);
    CHECK(missing.kind == ResolutionKind::Unresolved);

    clearSyntheticExports();
}

void testTripwireIsolateGuardAndBind() {
    using namespace CloverNT::Shim;
    using CloverNT::Core::Shim::allocateTripwire;

    auto* const tripwire = reinterpret_cast<void (*)()>(
            allocateTripwire("UnitTestPlugin", "QQNT.dll", "v8::NonExistent::Method(int)"));
    CHECK(tripwire != nullptr);

    bool caughtTyped = false;
    try {
        tripwire();
    } catch (const UnresolvedSymbolException& ex) {
        caughtTyped = true;
        CHECK(ex.moduleName() == "UnitTestPlugin");
        CHECK(ex.symbol() == "v8::NonExistent::Method(int)");
    }
    CHECK(caughtTyped);

    CHECK(!verifyIsolateAbi(nullptr).has_value());

    alignas(16) std::array<std::uint8_t, 4096> fakeIsolate{};
    auto* scopeData = v8::internal::Internals::GetHandleScopeData(reinterpret_cast<v8::Isolate*>(fakeIsolate.data()));
    std::array<v8::internal::Address, 16> slab{};
    scopeData->next  = slab.data();
    scopeData->limit = slab.data() + slab.size();
    scopeData->level = 1;
    CHECK(verifyIsolateAbi(reinterpret_cast<v8::Isolate*>(fakeIsolate.data())).has_value());

    scopeData->level = -42;
    CHECK(!verifyIsolateAbi(reinterpret_cast<v8::Isolate*>(fakeIsolate.data())).has_value());

    scopeData->level = 1;
    scopeData->next  = slab.data() + 8;
    scopeData->limit = slab.data();
    CHECK(!verifyIsolateAbi(reinterpret_cast<v8::Isolate*>(fakeIsolate.data())).has_value());

    const auto selfBound = bindModule(nullptr, {.moduleLabel = "CloverShimTests"});
    CHECK(selfBound.has_value());
}

} // namespace

int main() {
    try {
        testCanonicalization();
        testMemberAndStaticSretThunks();
        testBuiltinBidirectionalRules();
        testTripwireIsolateGuardAndBind();
        std::cout << "[PASS] CloverShimTests (" << gAssertions << " assertions)\n";
        return 0;
    } catch (const std::exception& e) {
        std::cerr << "[FATAL] CloverShimTests failed: " << e.what() << "\n";
        return 1;
    }
}
