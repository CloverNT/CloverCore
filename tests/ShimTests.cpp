#include "TestHarness.hpp"

#include <CloverNT/API/Plugin/PluginManager.hpp>
#include <CloverNT/API/Shim/Shim.hpp>
#include <CloverNT/API/Shim/Thunk.hpp>
#include <CloverNT/Core/Platform/BinaryFormat.hpp>
#include <CloverNT/Core/Shim/Internal.hpp>

#include <QQNT/v8-internal.h>
#include <QQNT/v8.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <exception>
#include <iostream>
#include <memory>
#include <span>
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

    auto getHandleTaggedAlt(const int index, const std::uint16_t tag) -> NonTrivialHandle {
        CHECK(magic == 0xCAFEBABE12345678ULL);
        lastIndex = index + 100;
        lastTag   = tag;
        return NonTrivialHandle(static_cast<std::uintptr_t>(0x200000 + index * 16 + tag));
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

void TestCanonicalization() {
    using CloverNT::Shim::Canonicalize;

    CHECK(Canonicalize("v8::String::NewFromUtf8(v8::Isolate*, const char*, v8::NewStringType, int)") ==
          Canonicalize("v8::String::NewFromUtf8(v8::Isolate *, char const *, enum v8::NewStringType, int)"));

    CHECK(Canonicalize("v8::Function::New(v8::Local<v8::Context>, void(*)(const v8::FunctionCallbackInfo<v8::Value>&), "
                       "v8::Local<v8::Data>, int, v8::ConstructorBehavior, v8::SideEffectType)") ==
          Canonicalize("v8::Function::New(class v8::Local<class v8::Context>, "
                       "void (__cdecl *)(class v8::FunctionCallbackInfo<class v8::Value> const &), "
                       "class v8::Local<class v8::Data>, int, enum v8::ConstructorBehavior, enum v8::SideEffectType)"));

    CHECK(Canonicalize("v8::HandleScope::CreateHandle(v8::Isolate*, unsigned __int64)") ==
          Canonicalize("v8::HandleScope::CreateHandle(v8::Isolate*, unsigned long)"));
    CHECK(Canonicalize("v8::HandleScope::CreateHandle(v8::Isolate*, std::uint64_t)") ==
          Canonicalize("v8::HandleScope::CreateHandle(v8::Isolate*, size_t)"));

    CHECK(Canonicalize("v8::MaybeLocal<v8::Value> node::LoadEnvironment(node::Environment*, "
                       "std::__Cr::function<v8::MaybeLocal<v8::Value>(const node::StartExecutionCallbackInfo&)>, "
                       "std::__Cr::function<void(node::Environment*, v8::Local<v8::Value>, v8::Local<v8::Value>)>)") ==
          Canonicalize("node::LoadEnvironment(node::Environment*, "
                       "std::function<v8::MaybeLocal<v8::Value>(node::StartExecutionCallbackInfo const&)>, "
                       "std::function<void(node::Environment*, v8::Local<v8::Value>, v8::Local<v8::Value>)>)"));

    CHECK(Canonicalize("void* v8::External::Value(void) const __ptr64") == Canonicalize("v8::External::Value() const"));

#if defined(CloverNT_SYSTEM_WINDOWS)
    CHECK(Canonicalize("?SlowGetAlignedPointerFromInternalField@Object@v8@@AEAAPEAXHG@Z") ==
          Canonicalize("v8::Object::SlowGetAlignedPointerFromInternalField(int, uint16_t)"));
    CHECK(Canonicalize("?LoadEnvironment@node@@YA?AV?$MaybeLocal@VValue@v8@@@v8@@PEAVEnvironment@1@"
                       "V?$function@$$A6A?AV?$MaybeLocal@VValue@v8@@@v8@@AEBUStartExecutionCallbackInfo@node@@@Z@__Cr@"
                       "std@@V?$function@$$A6AXPEAVEnvironment@node@@V?$Local@VValue@v8@@@v8@@1@Z@67@@Z") ==
          Canonicalize("node::LoadEnvironment(node::Environment*, "
                       "std::function<v8::MaybeLocal<v8::Value>(node::StartExecutionCallbackInfo const&)>, "
                       "std::function<void(node::Environment*, v8::Local<v8::Value>, v8::Local<v8::Value>)>)"));
#elif defined(CloverNT_SYSTEM_LINUX) || defined(CloverNT_SYSTEM_MACOS)
    CHECK(Canonicalize("_ZN2v86Object38SlowGetAlignedPointerFromInternalFieldEit") ==
          Canonicalize("v8::Object::SlowGetAlignedPointerFromInternalField(int, uint16_t)"));
    CHECK(Canonicalize("_ZN4node15LoadEnvironmentEPNS_11EnvironmentENSt4__Cr8functionIFN2v810MaybeLocalINS4_5ValueEEERK"
                       "NS_26StartExecutionCallbackInfoEEEENS3_IFvS1_NS4_5LocalIS6_EESE_EEE") ==
          Canonicalize("node::LoadEnvironment(node::Environment*, "
                       "std::function<v8::MaybeLocal<v8::Value>(node::StartExecutionCallbackInfo const&)>, "
                       "std::function<void(node::Environment*, v8::Local<v8::Value>, v8::Local<v8::Value>)>)"));
#endif
}

void TestMemberAndStaticSretThunks() {
    using namespace CloverNT::Shim;

    constexpr AdapterBuilder builder =
            MakeMemberAdapter<NonTrivialHandle(int),
                              NonTrivialHandle(int, std::uint16_t),
                              [](auto target, void* self, const int idx) -> NonTrivialHandle {
                                  const auto* recv = static_cast<MockReceiver*>(self);
                                  CHECK(recv->magic == 0xCAFEBABE12345678ULL);
                                  return target(idx, std::uint16_t{42});
                              }>();

    // Multi-target binding on the SAME AdapterBuilder must NOT overwrite previous slots!
    void* const targetCodeA = Detail::MemberPointerToAddress(&MockReceiver::getHandleTagged);
    void* const targetCodeB = Detail::MemberPointerToAddress(&MockReceiver::getHandleTaggedAlt);
    void* const thunkCodeA  = builder(targetCodeA);
    void* const thunkCodeB  = builder(targetCodeB);
    void* const thunkCodeA2 = builder(targetCodeA);
    CHECK(thunkCodeA != nullptr && thunkCodeB != nullptr);
    CHECK(thunkCodeA != thunkCodeB);
    CHECK(thunkCodeA == thunkCodeA2);

    using UntagMemFn        = NonTrivialHandle (MockReceiver::*)(int);
    const auto untagCallerA = Detail::AddressToMemberPointer<UntagMemFn>(thunkCodeA);
    const auto untagCallerB = Detail::AddressToMemberPointer<UntagMemFn>(thunkCodeB);

    MockReceiver receiver{};
    const auto   resultA = (receiver.*untagCallerA)(7);
    CHECK(resultA.valid());
    CHECK(resultA.slot == 0x100000u + 7u * 16u + 42u);
    CHECK(receiver.lastIndex == 7);
    CHECK(receiver.lastTag == 42u);

    const auto resultB = (receiver.*untagCallerB)(7);
    CHECK(resultB.valid());
    CHECK(resultB.slot == 0x200000u + 7u * 16u + 42u);
    CHECK(receiver.lastIndex == 107);
    CHECK(receiver.lastTag == 42u);

    static auto staticTargetA = +[](const int base, const std::uint16_t tag) -> NonTrivialHandle {
        return NonTrivialHandle(static_cast<std::uintptr_t>(base * 100 + tag));
    };
    static auto staticTargetB = +[](const int base, const std::uint16_t tag) -> NonTrivialHandle {
        return NonTrivialHandle(static_cast<std::uintptr_t>(base * 1000 + tag));
    };
    constexpr AdapterBuilder staticBuilder =
            MakeStaticAdapter<NonTrivialHandle(int),
                              NonTrivialHandle(int, std::uint16_t),
                              [](auto target, const int base) -> NonTrivialHandle { return target(base, 9u); }>();
    auto* const staticThunkA =
            reinterpret_cast<NonTrivialHandle (*)(int)>(staticBuilder(reinterpret_cast<void*>(staticTargetA)));
    auto* const staticThunkB =
            reinterpret_cast<NonTrivialHandle (*)(int)>(staticBuilder(reinterpret_cast<void*>(staticTargetB)));
    CHECK(staticThunkA != nullptr && staticThunkB != nullptr && staticThunkA != staticThunkB);

    const auto staticResA = staticThunkA(5);
    const auto staticResB = staticThunkB(5);
    CHECK(staticResA.valid() && staticResA.slot == 509u);
    CHECK(staticResB.valid() && staticResB.slot == 5009u);
}

auto MockIsolateGetCurrent() -> v8::Isolate* {
    return reinterpret_cast<v8::Isolate*>(0x1122334455660000ULL);
}

auto MockCreateHandleV14(v8::Isolate* const iso, const std::uint64_t val) -> std::uint64_t* {
    static std::uint64_t slot = 0;
    slot                      = reinterpret_cast<std::uintptr_t>(iso) ^ val;
    return &slot;
}

auto MockExceptionError2(const v8::Local<v8::String> msg, const v8::Local<v8::Value>) -> v8::Local<v8::Value> {
    std::uintptr_t raw = 0;
    std::memcpy(&raw, &msg, sizeof(raw));
    raw ^= 0xE110ULL;
    v8::Local<v8::Value> out;
    std::memcpy(&out, &raw, sizeof(out));
    return out;
}

auto MockExceptionTypeError2(const v8::Local<v8::String> msg, const v8::Local<v8::Value>) -> v8::Local<v8::Value> {
    std::uintptr_t raw = 0;
    std::memcpy(&raw, &msg, sizeof(raw));
    raw ^= 0x719EULL;
    v8::Local<v8::Value> out;
    std::memcpy(&out, &raw, sizeof(out));
    return out;
}

void TestBuiltinBidirectionalRules() {
    using namespace CloverNT::Shim;
    using CloverNT::Core::Shim::ClearSyntheticExports;
    using CloverNT::Core::Shim::RegisterSyntheticExport;

    Initialize();
    ClearSyntheticExports();

    RegisterSyntheticExport("v8::Isolate::GetCurrent()", reinterpret_cast<void*>(&MockIsolateGetCurrent));
    RegisterSyntheticExport("v8::HandleScope::CreateHandle(v8::Isolate*, uint64_t)",
                            reinterpret_cast<void*>(&MockCreateHandleV14));

    const auto aliasHit = Lookup("v8::HandleScope::CreateHandle(v8::internal::Isolate*, uint64_t)");
    CHECK(aliasHit.kind == ResolutionKind::Alias);
    auto* const createFn = reinterpret_cast<std::uint64_t* (*)(void*, std::uint64_t)>(aliasHit.address);
    CHECK(*createFn(reinterpret_cast<void*>(0x1000ULL), 0x55ULL) == (0x1000ULL ^ 0x55ULL));

    RegisterSyntheticExport("v8::Object::SlowGetAlignedPointerFromInternalField(int, uint16_t)",
                            Detail::MemberPointerToAddress(&MockReceiver::slowGetTagged));
    const auto fwdSlow = Lookup("v8::Object::SlowGetAlignedPointerFromInternalField(int)");
    CHECK(fwdSlow.kind == ResolutionKind::Adapter);
    const auto fwdMemFn = Detail::AddressToMemberPointer<void* (MockReceiver::*)(int)>(fwdSlow.address);

    MockReceiver obj{};
    CHECK((obj.*fwdMemFn)(3) == reinterpret_cast<void*>(static_cast<std::uintptr_t>(0x800000 + 3 * 8)));
    CHECK(obj.lastIndex == 3);
    CHECK(obj.lastTag == 0u);

    ClearSyntheticExports();
    RegisterSyntheticExport("v8::Isolate::GetCurrent()", reinterpret_cast<void*>(&MockIsolateGetCurrent));
    RegisterSyntheticExport("v8::Object::SlowGetAlignedPointerFromInternalField(int)",
                            Detail::MemberPointerToAddress(&MockReceiver::slowGetUntagged));
    const auto revSlow = Lookup("v8::Object::SlowGetAlignedPointerFromInternalField(int, uint16_t)");
    CHECK(revSlow.kind == ResolutionKind::Adapter);
    const auto revMemFn = Detail::AddressToMemberPointer<void* (MockReceiver::*)(int, std::uint16_t)>(revSlow.address);
    CHECK((obj.*revMemFn)(5, 99u) == reinterpret_cast<void*>(static_cast<std::uintptr_t>(0x900000 + 5 * 8)));
    CHECK(obj.lastIndex == 5);
    CHECK(obj.lastTag == 0x7777u);

    RegisterSyntheticExport("v8::External::Value(uint16_t) const",
                            Detail::MemberPointerToAddress(&MockReceiver::externalValueTagged));
    const auto extVal = Lookup("v8::External::Value() const");
    CHECK(extVal.kind == ResolutionKind::Adapter);
    const auto extMemFn = Detail::AddressToMemberPointer<void* (MockReceiver::*)() const>(extVal.address);
    CHECK((obj.*extMemFn)() == reinterpret_cast<void*>(0xABCD0000ULL));

    auto* const tagFallback = Resolve<std::uint64_t (*)(std::uint16_t)>("v8::ToExternalPointerTag(uint16_t)");
    CHECK(tagFallback != nullptr);
    CHECK(tagFallback(12u) == 0u);

    RegisterSyntheticExport("v8::String::WriteUtf8V2(v8::Isolate*, char*, size_t, int, size_t*) const",
                            Detail::MemberPointerToAddress(&MockReceiver::writeUtf8V2Mock));
    const auto writeUtf8V1 = Lookup("v8::String::WriteUtf8(v8::Isolate*, char*, int, int*, int) const");
    CHECK(writeUtf8V1.kind == ResolutionKind::Adapter);
    const auto writeV1Fn =
            Detail::AddressToMemberPointer<int (MockReceiver::*)(v8::Isolate*, char*, int, int*, int) const>(
                    writeUtf8V1.address);

    std::array<char, 16> buf{};
    int                  nchars  = -1;
    const int            written = (obj.*writeV1Fn)(nullptr, buf.data(), static_cast<int>(buf.size()), &nchars, 0);
    CHECK(written == 6); // "hello\0"
    CHECK(nchars == 5);
    CHECK(std::string_view(buf.data()) == "hello");

    RegisterSyntheticExport("v8::Exception::Error(v8::Local<v8::String>, v8::Local<v8::Value>)",
                            reinterpret_cast<void*>(&MockExceptionError2));
    RegisterSyntheticExport("v8::Exception::TypeError(v8::Local<v8::String>, v8::Local<v8::Value>)",
                            reinterpret_cast<void*>(&MockExceptionTypeError2));

    auto* const err1 =
            Resolve<v8::Local<v8::Value> (*)(v8::Local<v8::String>)>("v8::Exception::Error(v8::Local<v8::String>)");
    auto* const typeErr1 =
            Resolve<v8::Local<v8::Value> (*)(v8::Local<v8::String>)>("v8::Exception::TypeError(v8::Local<v8::String>)");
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

    const auto missing = Lookup("v8::JSON::Parse(v8::Local<v8::Context>, v8::Local<v8::String>)");
    CHECK(!missing);
    CHECK(missing.kind == ResolutionKind::Unresolved);

    ClearSyntheticExports();
}

void TestTripwireIsolateGuardAndBind() {
    using namespace CloverNT::Shim;
    using CloverNT::Core::Shim::AllocateTripwire;
    using CloverNT::Core::Shim::SetTripwireHandler;

    auto* const tripwire = reinterpret_cast<void (*)()>(
            AllocateTripwire("UnitTestPlugin", "QQNT.dll", "v8::NonExistent::Method(int)"));
    CHECK(tripwire != nullptr);

    struct ResetHandlerGuard {
        ~ResetHandlerGuard() {
            SetTripwireHandler(nullptr);
        }
    } resetGuard;

    // Install test handler (production default logs fatal + std::abort without throwing across C/noexcept frames).
    SetTripwireHandler([](const std::string_view moduleLabel,
                          const std::string_view,
                          const std::string_view symbol,
                          const std::string_view demangled) {
        throw UnresolvedSymbolException(std::string(moduleLabel), std::string(symbol), std::string(demangled));
    });

    bool caughtTyped = false;
    try {
        tripwire();
    } catch (const UnresolvedSymbolException& ex) {
        caughtTyped = true;
        CHECK(ex.moduleName() == "UnitTestPlugin");
        CHECK(ex.symbol() == "v8::NonExistent::Method(int)");
    }
    CHECK(caughtTyped);

    CHECK(!VerifyIsolateAbi(nullptr).has_value());

    alignas(16) std::array<std::uint8_t, 4096> fakeIsolate{};
    auto* scopeData = v8::internal::Internals::GetHandleScopeData(reinterpret_cast<v8::Isolate*>(fakeIsolate.data()));
    std::array<v8::internal::Address, 16> slab{};
    scopeData->next  = slab.data();
    scopeData->limit = slab.data() + slab.size();
    scopeData->level = 1;
    CHECK(VerifyIsolateAbi(reinterpret_cast<v8::Isolate*>(fakeIsolate.data())).has_value());

    scopeData->level = -42;
    CHECK(!VerifyIsolateAbi(reinterpret_cast<v8::Isolate*>(fakeIsolate.data())).has_value());

    scopeData->level = 1;
    scopeData->next  = slab.data() + 8;
    scopeData->limit = slab.data();
    CHECK(!VerifyIsolateAbi(reinterpret_cast<v8::Isolate*>(fakeIsolate.data())).has_value());

    const auto selfBound = BindModule(nullptr, {.moduleLabel = "CloverShimTests"});
    CHECK(selfBound.has_value());
}

void TestBinaryFormatWeakener() {
    using namespace CloverNT::Core::Platform::BinaryFormat;

    // Construct a minimal synthetic ELF64 with 2 undefined global symbols: 1 V8 symbol + 1 libc symbol.
    constexpr std::string_view kStrTab("\0_ZN2v87Isolate10GetCurrentEv\0printf\0", 37);
    const std::size_t          ehdrSize = sizeof(Elf64Ehdr);
    const std::size_t          symOff   = ehdrSize;
    const std::size_t          strOff   = symOff + 3 * sizeof(Elf64Sym);
    const std::size_t          shOff    = strOff + kStrTab.size();
    std::vector<std::uint8_t>  elf(shOff + 3 * sizeof(Elf64Shdr), 0);

    Elf64Ehdr ehdr{};
    ehdr.e_ident[0]  = 0x7Fu;
    ehdr.e_ident[1]  = 'E';
    ehdr.e_ident[2]  = 'L';
    ehdr.e_ident[3]  = 'F';
    ehdr.e_ident[4]  = 2; // ELFCLASS64
    ehdr.e_ident[5]  = 1; // ELFDATA2LSB
    ehdr.e_shoff     = shOff;
    ehdr.e_shentsize = sizeof(Elf64Shdr);
    ehdr.e_shnum     = 3;
    std::memcpy(elf.data(), &ehdr, sizeof(ehdr));

    Elf64Sym syms[3]{};
    syms[1].st_name  = 1; // _ZN2v87Isolate10GetCurrentEv
    syms[1].st_info  = static_cast<std::uint8_t>((kStbGlobal << 4u) | 2u);
    syms[1].st_shndx = kShnUndef;
    syms[2].st_name  = 30; // printf
    syms[2].st_info  = static_cast<std::uint8_t>((kStbGlobal << 4u) | 2u);
    syms[2].st_shndx = kShnUndef;
    std::memcpy(elf.data() + symOff, syms, sizeof(syms));
    std::memcpy(elf.data() + strOff, kStrTab.data(), kStrTab.size());

    Elf64Shdr shdrs[3]{};
    shdrs[1].sh_type    = kShtDynsym;
    shdrs[1].sh_offset  = symOff;
    shdrs[1].sh_size    = sizeof(syms);
    shdrs[1].sh_link    = 2;
    shdrs[1].sh_info    = 1;
    shdrs[1].sh_entsize = sizeof(Elf64Sym);
    shdrs[2].sh_offset  = strOff;
    shdrs[2].sh_size    = kStrTab.size();
    std::memcpy(elf.data() + shOff, shdrs, sizeof(shdrs));

    const auto elfRes = WeakenBinaryBuffer(std::span{elf});
    CHECK(elfRes.ok);
    CHECK(elfRes.modifiedCount == 1);

    Elf64Sym sym1{}, sym2{};
    std::memcpy(&sym1, elf.data() + symOff + sizeof(Elf64Sym), sizeof(sym1));
    std::memcpy(&sym2, elf.data() + symOff + 2 * sizeof(Elf64Sym), sizeof(sym2));
    CHECK((sym1.st_info >> 4u) == kStbWeak);
    CHECK((sym2.st_info >> 4u) == kStbGlobal);

    // Construct a minimal synthetic Mach-O 64 with LC_SYMTAB containing 1 V8 symbol + 1 libc symbol.
    constexpr std::string_view kMachStrTab("\0__ZN2v87Isolate10GetCurrentEv\0_printf\0", 39);
    const std::size_t          mSymOff = sizeof(MachHeader64) + sizeof(SymtabCommand);
    const std::size_t          mStrOff = mSymOff + 2 * sizeof(Nlist64);
    std::vector<std::uint8_t>  macho(mStrOff + kMachStrTab.size(), 0);

    MachHeader64 mh{};
    mh.magic      = kMhMagic64;
    mh.ncmds      = 1;
    mh.sizeofcmds = sizeof(SymtabCommand);
    std::memcpy(macho.data(), &mh, sizeof(mh));

    SymtabCommand sc{};
    sc.cmd     = kLcSymtab;
    sc.cmdsize = sizeof(SymtabCommand);
    sc.symoff  = static_cast<std::uint32_t>(mSymOff);
    sc.nsyms   = 2;
    sc.stroff  = static_cast<std::uint32_t>(mStrOff);
    sc.strsize = static_cast<std::uint32_t>(kMachStrTab.size());
    std::memcpy(macho.data() + sizeof(MachHeader64), &sc, sizeof(sc));

    Nlist64 nls[2]{};
    nls[0].n_strx = 1; // __ZN2v87Isolate10GetCurrentEv
    nls[0].n_type = kMachONExt | kMachONUndf;
    nls[1].n_strx = 31; // _printf
    nls[1].n_type = kMachONExt | kMachONUndf;
    std::memcpy(macho.data() + mSymOff, nls, sizeof(nls));
    std::memcpy(macho.data() + mStrOff, kMachStrTab.data(), kMachStrTab.size());

    const auto machRes = WeakenBinaryBuffer(std::span{macho});
    CHECK(machRes.ok);
    CHECK(machRes.modifiedCount == 1);

    Nlist64 nl0{}, nl1{};
    std::memcpy(&nl0, macho.data() + mSymOff, sizeof(nl0));
    std::memcpy(&nl1, macho.data() + mSymOff + sizeof(Nlist64), sizeof(nl1));
    CHECK((nl0.n_desc & kMachONWeakRef) != 0);
    CHECK((nl1.n_desc & kMachONWeakRef) == 0);
}

} // namespace

int main() {
    return CloverNT::Test::RunSuite("CloverShimTests", [] {
        TestCanonicalization();
        TestMemberAndStaticSretThunks();
        TestBuiltinBidirectionalRules();
        TestTripwireIsolateGuardAndBind();
        TestBinaryFormatWeakener();
    });
}
