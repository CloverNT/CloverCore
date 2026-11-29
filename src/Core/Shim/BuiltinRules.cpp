#include <CloverNT/API/Exception.hpp>
#include <CloverNT/API/Shim/Shim.hpp>
#include <CloverNT/API/Shim/Thunk.hpp>
#include <CloverNT/Core/Shim/Internal.hpp>

#include <QQNT/v8-internal.h>
#include <QQNT/v8.h>

#include <cstddef>
#include <cstdint>
#include <format>
#include <limits>
#include <optional>
#include <string_view>

namespace CloverNT::Core::Shim {

namespace {

    constexpr int kV1NoNullTermination  = 2;
    constexpr int kV1ReplaceInvalidUtf8 = 8;

    constexpr int kV2NullTerminate      = 1;
    constexpr int kV2ReplaceInvalidUtf8 = 2;

    [[nodiscard]] auto currentIsolateDynamic() noexcept -> v8::Isolate* {
        using GetCurrentFn    = v8::Isolate* (*)();
        static auto* const fn = CloverNT::Shim::resolve<GetCurrentFn>("v8::Isolate::GetCurrent()");
        return fn != nullptr ? fn() : nullptr;
    }

    [[nodiscard]] auto stringLengthDynamic(const void* const self) noexcept -> int {
        using LengthMemSig     = int() const;
        static void* const raw = CloverNT::Shim::resolve("v8::String::Length() const");
        if (raw == nullptr || self == nullptr) {
            return 0;
        }
        const auto memFn = CloverNT::Shim::Detail::addressToMemberPointer<
                CloverNT::Shim::Detail::MemberSigTraits<LengthMemSig>::MemFnPtr>(raw);
        return (static_cast<const CloverNT::Shim::Detail::AbiReceiver*>(self)->*memFn)();
    }

    void registerHandleAndTemplateAliases() {
        using ::CloverNT::Shim::registerAlias;

        // v8::HandleScope::CreateHandle: internal::Isolate* <-> v8::Isolate*
        registerAlias({
                "v8::HandleScope::CreateHandle(v8::internal::Isolate*, uint64_t)",
                "v8::HandleScope::CreateHandle(v8::Isolate*, uint64_t)",
        });

        // v8::Function::New: data Local<Value> <-> Local<Data>
        registerAlias({
                "v8::Function::New(v8::Local<v8::Context>, void (*)(v8::FunctionCallbackInfo<v8::Value> const&), "
                "v8::Local<v8::Value>, int, v8::ConstructorBehavior, v8::SideEffectType)",
                "v8::Function::New(v8::Local<v8::Context>, void (*)(v8::FunctionCallbackInfo<v8::Value> const&), "
                "v8::Local<v8::Data>, int, v8::ConstructorBehavior, v8::SideEffectType)",
        });

        // v8::FunctionTemplate::New: data Local<Value> <-> Local<Data>
        registerAlias({
                "v8::FunctionTemplate::New(v8::Isolate*, void (*)(v8::FunctionCallbackInfo<v8::Value> const&), "
                "v8::Local<v8::Value>, v8::Local<v8::Signature>, int, v8::ConstructorBehavior, v8::SideEffectType, "
                "v8::CFunction const*, uint16_t, uint16_t, uint16_t)",
                "v8::FunctionTemplate::New(v8::Isolate*, void (*)(v8::FunctionCallbackInfo<v8::Value> const&), "
                "v8::Local<v8::Data>, v8::Local<v8::Signature>, int, v8::ConstructorBehavior, v8::SideEffectType, "
                "v8::CFunction const*, uint16_t, uint16_t, uint16_t)",
        });

        // v8::FunctionTemplate::SetCallHandler: data Local<Value> <-> Local<Data>
        registerAlias({
                "v8::FunctionTemplate::SetCallHandler(void (*)(v8::FunctionCallbackInfo<v8::Value> const&), "
                "v8::Local<v8::Value>, v8::SideEffectType, v8::MemorySpan<v8::CFunction const> const&)",
                "v8::FunctionTemplate::SetCallHandler(void (*)(v8::FunctionCallbackInfo<v8::Value> const&), "
                "v8::Local<v8::Data>, v8::SideEffectType, v8::MemorySpan<v8::CFunction const> const&)",
        });

        // v8::External::Cast / CheckCast: Value* <-> Data*
        registerAlias({
                "v8::External::Cast(v8::Value*)",
                "v8::External::Cast(v8::Data*)",
        });
        registerAlias({
                "v8::External::CheckCast(v8::Value*)",
                "v8::External::CheckCast(v8::Data*)",
        });

        // v8::Context EmbedderData V1 <-> V2
        registerAlias({
                "v8::Context::GetEmbedderData(int)",
                "v8::Context::GetEmbedderDataV2(int)",
        });
        registerAlias({
                "v8::Context::SlowGetEmbedderData(int)",
                "v8::Context::SlowGetEmbedderDataV2(int)",
        });
        registerAlias({
                "v8::Context::SetEmbedderData(int, v8::Local<v8::Value>)",
                "v8::Context::SetEmbedderDataV2(int, v8::Local<v8::Data>)",
        });

        // v8::Object Prototype V1 <-> V2
        registerAlias({
                "v8::Object::GetPrototype()",
                "v8::Object::GetPrototypeV2()",
        });
        registerAlias({
                "v8::Object::SetPrototype(v8::Local<v8::Context>, v8::Local<v8::Value>)",
                "v8::Object::SetPrototypeV2(v8::Local<v8::Context>, v8::Local<v8::Value>)",
        });

        // v8::String V2 <-> future rename-back (crbug.com/373485796)
        registerAlias({
                "v8::String::WriteV2(v8::Isolate*, uint32_t, uint32_t, uint16_t*, int) const",
                "v8::String::Write(v8::Isolate*, uint32_t, uint32_t, uint16_t*, int) const",
        });
        registerAlias({
                "v8::String::WriteOneByteV2(v8::Isolate*, uint32_t, uint32_t, uint8_t*, int) const",
                "v8::String::WriteOneByte(v8::Isolate*, uint32_t, uint32_t, uint8_t*, int) const",
        });
        registerAlias({
                "v8::String::WriteUtf8V2(v8::Isolate*, char*, size_t, int, size_t*) const",
                "v8::String::WriteUtf8(v8::Isolate*, char*, size_t, int, size_t*) const",
        });
    }

    void registerSandboxTagAdapters() {
        using CloverNT::Shim::makeMemberAdapter;
        using CloverNT::Shim::makeStaticAdapter;
        using CloverNT::Shim::registerAdapter;

        // Object::SlowGetAlignedPointerFromInternalField(int) <-> (int, uint16_t)
        registerAdapter("v8::Object::SlowGetAlignedPointerFromInternalField(int)",
                        "v8::Object::SlowGetAlignedPointerFromInternalField(int, uint16_t)",
                        makeMemberAdapter<void*(int),
                                          void*(int, std::uint16_t),
                                          [](auto target, void*, const int index) -> void* {
                                              return target(index, std::uint16_t{0});
                                          }>());
        registerAdapter("v8::Object::SlowGetAlignedPointerFromInternalField(int, uint16_t)",
                        "v8::Object::SlowGetAlignedPointerFromInternalField(int)",
                        makeMemberAdapter<void*(int, std::uint16_t),
                                          void*(int),
                                          [](auto target, void*, const int index, const std::uint16_t) -> void* {
                                              return target(index);
                                          }>());

        // Object::SlowGetAlignedPointerFromInternalField(Isolate*, int) <-> (Isolate*, int, uint16_t)
        registerAdapter("v8::Object::SlowGetAlignedPointerFromInternalField(v8::Isolate*, int)",
                        "v8::Object::SlowGetAlignedPointerFromInternalField(v8::Isolate*, int, uint16_t)",
                        makeMemberAdapter<void*(v8::Isolate*, int),
                                          void*(v8::Isolate*, int, std::uint16_t),
                                          [](auto target, void*, v8::Isolate* isolate, const int index) -> void* {
                                              return target(isolate, index, std::uint16_t{0});
                                          }>());
        registerAdapter(
                "v8::Object::SlowGetAlignedPointerFromInternalField(v8::Isolate*, int, uint16_t)",
                "v8::Object::SlowGetAlignedPointerFromInternalField(v8::Isolate*, int)",
                makeMemberAdapter<void*(v8::Isolate*, int, std::uint16_t),
                                  void*(v8::Isolate*, int),
                                  [](auto target, void*, v8::Isolate* isolate, const int index, const std::uint16_t)
                                          -> void* { return target(isolate, index); }>());

        // Object::SetAlignedPointerInInternalField(int, void*) <-> (int, void*, uint16_t)
        registerAdapter("v8::Object::SetAlignedPointerInInternalField(int, void*)",
                        "v8::Object::SetAlignedPointerInInternalField(int, void*, uint16_t)",
                        makeMemberAdapter<void(int, void*),
                                          void(int, void*, std::uint16_t),
                                          [](auto target, void*, const int index, void* value) -> void {
                                              target(index, value, std::uint16_t{0});
                                          }>());
        registerAdapter(
                "v8::Object::SetAlignedPointerInInternalField(int, void*, uint16_t)",
                "v8::Object::SetAlignedPointerInInternalField(int, void*)",
                makeMemberAdapter<void(int, void*, std::uint16_t),
                                  void(int, void*),
                                  [](auto target, void*, const int index, void* value, const std::uint16_t) -> void {
                                      target(index, value);
                                  }>());

        // Context::SlowGetAlignedPointerFromEmbedderData(int) <-> (int, uint16_t)
        registerAdapter("v8::Context::SlowGetAlignedPointerFromEmbedderData(int)",
                        "v8::Context::SlowGetAlignedPointerFromEmbedderData(int, uint16_t)",
                        makeMemberAdapter<void*(int),
                                          void*(int, std::uint16_t),
                                          [](auto target, void*, const int index) -> void* {
                                              return target(index, std::uint16_t{0});
                                          }>());
        registerAdapter("v8::Context::SlowGetAlignedPointerFromEmbedderData(int, uint16_t)",
                        "v8::Context::SlowGetAlignedPointerFromEmbedderData(int)",
                        makeMemberAdapter<void*(int, std::uint16_t),
                                          void*(int),
                                          [](auto target, void*, const int index, const std::uint16_t) -> void* {
                                              return target(index);
                                          }>());

        // Context::SetAlignedPointerInEmbedderData(int, void*) <-> (int, void*, uint16_t)
        registerAdapter("v8::Context::SetAlignedPointerInEmbedderData(int, void*)",
                        "v8::Context::SetAlignedPointerInEmbedderData(int, void*, uint16_t)",
                        makeMemberAdapter<void(int, void*),
                                          void(int, void*, std::uint16_t),
                                          [](auto target, void*, const int index, void* value) -> void {
                                              target(index, value, std::uint16_t{0});
                                          }>());
        registerAdapter(
                "v8::Context::SetAlignedPointerInEmbedderData(int, void*, uint16_t)",
                "v8::Context::SetAlignedPointerInEmbedderData(int, void*)",
                makeMemberAdapter<void(int, void*, std::uint16_t),
                                  void(int, void*),
                                  [](auto target, void*, const int index, void* value, const std::uint16_t) -> void {
                                      target(index, value);
                                  }>());

        // External::New(Isolate*, void*) <-> External::New(Isolate*, void*, uint16_t)
        registerAdapter(
                "v8::External::New(v8::Isolate*, void*)",
                "v8::External::New(v8::Isolate*, void*, uint16_t)",
                makeStaticAdapter<v8::Local<v8::External>(v8::Isolate*, void*),
                                  v8::Local<v8::External>(v8::Isolate*, void*, std::uint16_t),
                                  [](auto target, v8::Isolate* isolate, void* value) -> v8::Local<v8::External> {
                                      return target(isolate, value, std::uint16_t{0});
                                  }>());
        registerAdapter("v8::External::New(v8::Isolate*, void*, uint16_t)",
                        "v8::External::New(v8::Isolate*, void*)",
                        makeStaticAdapter<v8::Local<v8::External>(v8::Isolate*, void*, std::uint16_t),
                                          v8::Local<v8::External>(v8::Isolate*, void*),
                                          [](auto target, v8::Isolate* isolate, void* value, const std::uint16_t)
                                                  -> v8::Local<v8::External> { return target(isolate, value); }>());

        // External::Value() const <-> External::Value(uint16_t) const
        registerAdapter("v8::External::Value() const",
                        "v8::External::Value(uint16_t) const",
                        makeMemberAdapter<void*() const, void*(std::uint16_t) const, [](auto target, void*) -> void* {
                            return target(std::uint16_t{0});
                        }>());
        registerAdapter("v8::External::Value(uint16_t) const",
                        "v8::External::Value() const",
                        makeMemberAdapter<void*(std::uint16_t) const,
                                          void*() const,
                                          [](auto target, void*, const std::uint16_t) -> void* { return target(); }>());

        // v8::ToExternalPointerTag(uint16_t) fallback for pre-14.4 runtimes lacking type tags
        registerAdapter("v8::ToExternalPointerTag(uint16_t)",
                        "v8::Isolate::GetCurrent()",
                        makeStaticAdapter<std::uint64_t(std::uint16_t),
                                          v8::Isolate*(),
                                          [](auto, const std::uint16_t) -> std::uint64_t { return 0; }>());
    }

    void registerMethodEvolutionAdapters() {
        using CloverNT::Shim::makeMemberAdapter;
        using CloverNT::Shim::makeStaticAdapter;
        using CloverNT::Shim::registerAdapter;

        // Object::GetCreationContext() <-> Object::GetCreationContext(Isolate*)
        registerAdapter("v8::Object::GetCreationContext()",
                        "v8::Object::GetCreationContext(v8::Isolate*)",
                        makeMemberAdapter<v8::MaybeLocal<v8::Context>(),
                                          v8::MaybeLocal<v8::Context>(v8::Isolate*),
                                          [](auto target, void*) -> v8::MaybeLocal<v8::Context> {
                                              return target(currentIsolateDynamic());
                                          }>());
        registerAdapter("v8::Object::GetCreationContext(v8::Isolate*)",
                        "v8::Object::GetCreationContext()",
                        makeMemberAdapter<v8::MaybeLocal<v8::Context>(v8::Isolate*),
                                          v8::MaybeLocal<v8::Context>(),
                                          [](auto target, void*, v8::Isolate*) -> v8::MaybeLocal<v8::Context> {
                                              return target();
                                          }>());

        // String::Utf8Length(Isolate*) const <-> String::Utf8LengthV2(Isolate*) const
        registerAdapter("v8::String::Utf8Length(v8::Isolate*) const",
                        "v8::String::Utf8LengthV2(v8::Isolate*) const",
                        makeMemberAdapter<int(v8::Isolate*) const,
                                          std::size_t(v8::Isolate*) const,
                                          [](auto target, void*, v8::Isolate* isolate) -> int {
                                              const std::size_t len = target(isolate);
                                              return len > static_cast<std::size_t>(std::numeric_limits<int>::max())
                                                             ? std::numeric_limits<int>::max()
                                                             : static_cast<int>(len);
                                          }>());
        registerAdapter("v8::String::Utf8LengthV2(v8::Isolate*) const",
                        "v8::String::Utf8Length(v8::Isolate*) const",
                        makeMemberAdapter<std::size_t(v8::Isolate*) const,
                                          int(v8::Isolate*) const,
                                          [](auto target, void*, v8::Isolate* isolate) -> std::size_t {
                                              const int len = target(isolate);
                                              return len < 0 ? 0u : static_cast<std::size_t>(len);
                                          }>());

        // String::Write V1 <-> WriteV2
        registerAdapter("v8::String::Write(v8::Isolate*, uint16_t*, int, int, int) const",
                        "v8::String::WriteV2(v8::Isolate*, uint32_t, uint32_t, uint16_t*, int) const",
                        makeMemberAdapter<int(v8::Isolate*, std::uint16_t*, int, int, int) const,
                                          void(v8::Isolate*, std::uint32_t, std::uint32_t, std::uint16_t*, int) const,
                                          [](auto           target,
                                             void*          self,
                                             v8::Isolate*   isolate,
                                             std::uint16_t* buffer,
                                             const int      start,
                                             const int      length,
                                             const int      options) -> int {
                                              const int strLen       = stringLengthDynamic(self);
                                              const int clampedStart = start < 0 ? 0 : start > strLen ? strLen : start;
                                              const int avail        = strLen - clampedStart;
                                              const int toCopy       = length < 0 || length > avail ? avail : length;
                                              const int v2Flags =
                                                      (options & kV1NoNullTermination) == 0 ? kV2NullTerminate : 0;
                                              target(isolate,
                                                     static_cast<std::uint32_t>(clampedStart),
                                                     static_cast<std::uint32_t>(toCopy),
                                                     buffer,
                                                     v2Flags);
                                              return toCopy;
                                          }>());
        registerAdapter("v8::String::WriteV2(v8::Isolate*, uint32_t, uint32_t, uint16_t*, int) const",
                        "v8::String::Write(v8::Isolate*, uint16_t*, int, int, int) const",
                        makeMemberAdapter<void(v8::Isolate*, std::uint32_t, std::uint32_t, std::uint16_t*, int) const,
                                          int(v8::Isolate*, std::uint16_t*, int, int, int) const,
                                          [](auto target,
                                             void*,
                                             v8::Isolate*        isolate,
                                             const std::uint32_t offset,
                                             const std::uint32_t length,
                                             std::uint16_t*      buffer,
                                             const int           flags) -> void {
                                              const int v1Opts =
                                                      (flags & kV2NullTerminate) == 0 ? kV1NoNullTermination : 0;
                                              (void) target(isolate,
                                                            buffer,
                                                            static_cast<int>(offset),
                                                            static_cast<int>(length),
                                                            v1Opts);
                                          }>());

        // String::WriteOneByte V1 <-> WriteOneByteV2
        registerAdapter("v8::String::WriteOneByte(v8::Isolate*, uint8_t*, int, int, int) const",
                        "v8::String::WriteOneByteV2(v8::Isolate*, uint32_t, uint32_t, uint8_t*, int) const",
                        makeMemberAdapter<int(v8::Isolate*, std::uint8_t*, int, int, int) const,
                                          void(v8::Isolate*, std::uint32_t, std::uint32_t, std::uint8_t*, int) const,
                                          [](auto          target,
                                             void*         self,
                                             v8::Isolate*  isolate,
                                             std::uint8_t* buffer,
                                             const int     start,
                                             const int     length,
                                             const int     options) -> int {
                                              const int strLen       = stringLengthDynamic(self);
                                              const int clampedStart = start < 0 ? 0 : start > strLen ? strLen : start;
                                              const int avail        = strLen - clampedStart;
                                              const int toCopy       = length < 0 || length > avail ? avail : length;
                                              const int v2Flags =
                                                      (options & kV1NoNullTermination) == 0 ? kV2NullTerminate : 0;
                                              target(isolate,
                                                     static_cast<std::uint32_t>(clampedStart),
                                                     static_cast<std::uint32_t>(toCopy),
                                                     buffer,
                                                     v2Flags);
                                              return toCopy;
                                          }>());
        registerAdapter("v8::String::WriteOneByteV2(v8::Isolate*, uint32_t, uint32_t, uint8_t*, int) const",
                        "v8::String::WriteOneByte(v8::Isolate*, uint8_t*, int, int, int) const",
                        makeMemberAdapter<void(v8::Isolate*, std::uint32_t, std::uint32_t, std::uint8_t*, int) const,
                                          int(v8::Isolate*, std::uint8_t*, int, int, int) const,
                                          [](auto target,
                                             void*,
                                             v8::Isolate*        isolate,
                                             const std::uint32_t offset,
                                             const std::uint32_t length,
                                             std::uint8_t*       buffer,
                                             const int           flags) -> void {
                                              const int v1Opts =
                                                      (flags & kV2NullTerminate) == 0 ? kV1NoNullTermination : 0;
                                              (void) target(isolate,
                                                            buffer,
                                                            static_cast<int>(offset),
                                                            static_cast<int>(length),
                                                            v1Opts);
                                          }>());

        // String::WriteUtf8 V1 <-> WriteUtf8V2
        registerAdapter("v8::String::WriteUtf8(v8::Isolate*, char*, int, int*, int) const",
                        "v8::String::WriteUtf8V2(v8::Isolate*, char*, size_t, int, size_t*) const",
                        makeMemberAdapter<int(v8::Isolate*, char*, int, int*, int) const,
                                          std::size_t(v8::Isolate*, char*, std::size_t, int, std::size_t*) const,
                                          [](auto target,
                                             void*,
                                             v8::Isolate* isolate,
                                             char*        buffer,
                                             const int    length,
                                             int*         ncharsRef,
                                             const int    options) -> int {
                                              int v2Flags = 0;
                                              if ((options & kV1NoNullTermination) == 0) {
                                                  v2Flags |= kV2NullTerminate;
                                              }
                                              if ((options & kV1ReplaceInvalidUtf8) != 0) {
                                                  v2Flags |= kV2ReplaceInvalidUtf8;
                                              }
                                              const std::size_t cap = length < 0
                                                                              ? std::numeric_limits<std::size_t>::max()
                                                                              : static_cast<std::size_t>(length);
                                              std::size_t       processed = 0;
                                              const std::size_t written   = target(
                                                      isolate, buffer, cap, v2Flags, ncharsRef ? &processed : nullptr);
                                              if (ncharsRef != nullptr) {
                                                  *ncharsRef = static_cast<int>(processed);
                                              }
                                              return static_cast<int>(written);
                                          }>());
        registerAdapter("v8::String::WriteUtf8V2(v8::Isolate*, char*, size_t, int, size_t*) const",
                        "v8::String::WriteUtf8(v8::Isolate*, char*, int, int*, int) const",
                        makeMemberAdapter<std::size_t(v8::Isolate*, char*, std::size_t, int, std::size_t*) const,
                                          int(v8::Isolate*, char*, int, int*, int) const,
                                          [](auto target,
                                             void*,
                                             v8::Isolate*      isolate,
                                             char*             buffer,
                                             const std::size_t capacity,
                                             const int         flags,
                                             std::size_t*      processedOut) -> std::size_t {
                                              int v1Opts = 0;
                                              if ((flags & kV2NullTerminate) == 0) {
                                                  v1Opts |= kV1NoNullTermination;
                                              }
                                              if ((flags & kV2ReplaceInvalidUtf8) != 0) {
                                                  v1Opts |= kV1ReplaceInvalidUtf8;
                                              }
                                              const int cap     = capacity > static_cast<std::size_t>(
                                                                                     std::numeric_limits<int>::max())
                                                                          ? std::numeric_limits<int>::max()
                                                                          : static_cast<int>(capacity);
                                              int       nchars  = 0;
                                              const int written = target(
                                                      isolate, buffer, cap, processedOut ? &nchars : nullptr, v1Opts);
                                              if (processedOut != nullptr) {
                                                  *processedOut = nchars < 0 ? 0u : static_cast<std::size_t>(nchars);
                                              }
                                              return written < 0 ? 0u : static_cast<std::size_t>(written);
                                          }>());

        // JSON::Parse(ctx, str) <-> JSON::Parse(ctx, str, std::optional<ScriptOrigin>)
        registerAdapter(
                "v8::JSON::Parse(v8::Local<v8::Context>, v8::Local<v8::String>)",
                "v8::JSON::Parse(v8::Local<v8::Context>, v8::Local<v8::String>, "
                "std::optional<v8::ScriptOrigin>)",
                makeStaticAdapter<v8::MaybeLocal<v8::Value>(v8::Local<v8::Context>, v8::Local<v8::String>),
                                  v8::MaybeLocal<v8::Value>(v8::Local<v8::Context>,
                                                            v8::Local<v8::String>,
                                                            std::optional<v8::ScriptOrigin>),
                                  [](auto target, v8::Local<v8::Context> ctx, v8::Local<v8::String> json)
                                          -> v8::MaybeLocal<v8::Value> { return target(ctx, json, std::nullopt); }>());
        registerAdapter("v8::JSON::Parse(v8::Local<v8::Context>, v8::Local<v8::String>, "
                        "std::optional<v8::ScriptOrigin>)",
                        "v8::JSON::Parse(v8::Local<v8::Context>, v8::Local<v8::String>)",
                        makeStaticAdapter<v8::MaybeLocal<v8::Value>(v8::Local<v8::Context>,
                                                                    v8::Local<v8::String>,
                                                                    std::optional<v8::ScriptOrigin>),
                                          v8::MaybeLocal<v8::Value>(v8::Local<v8::Context>, v8::Local<v8::String>),
                                          [](auto                   target,
                                             v8::Local<v8::Context> ctx,
                                             v8::Local<v8::String>  json,
                                             std::optional<v8::ScriptOrigin>) -> v8::MaybeLocal<v8::Value> {
                                              return target(ctx, json);
                                          }>());

        // Exception::{Error, TypeError, RangeError, SyntaxError, ReferenceError} 1-arg <-> 2-arg (options)
        const auto registerExceptionPair = []<auto Tag>(const std::string_view method) {
            (void) Tag;
            const std::string oneArg = std::format("v8::Exception::{}(v8::Local<v8::String>)", method);
            const std::string twoArg =
                    std::format("v8::Exception::{}(v8::Local<v8::String>, v8::Local<v8::Value>)", method);
            registerAdapter(oneArg,
                            twoArg,
                            makeStaticAdapter<v8::Local<v8::Value>(v8::Local<v8::String>),
                                              v8::Local<v8::Value>(v8::Local<v8::String>, v8::Local<v8::Value>),
                                              [](auto target, v8::Local<v8::String> msg) -> v8::Local<v8::Value> {
                                                  (void) Tag;
                                                  return target(msg, v8::Local<v8::Value>{});
                                              }>());
            registerAdapter(twoArg,
                            oneArg,
                            makeStaticAdapter<v8::Local<v8::Value>(v8::Local<v8::String>, v8::Local<v8::Value>),
                                              v8::Local<v8::Value>(v8::Local<v8::String>),
                                              [](auto target, v8::Local<v8::String> msg, v8::Local<v8::Value>)
                                                      -> v8::Local<v8::Value> {
                                                  (void) Tag;
                                                  return target(msg);
                                              }>());
        };
        registerExceptionPair.operator()<0>("Error");
        registerExceptionPair.operator()<1>("TypeError");
        registerExceptionPair.operator()<2>("RangeError");
        registerExceptionPair.operator()<3>("SyntaxError");
        registerExceptionPair.operator()<4>("ReferenceError");
    }

} // namespace

void registerBuiltinRules() {
    registerHandleAndTemplateAliases();
    registerSandboxTagAdapters();
    registerMethodEvolutionAdapters();
}

} // namespace CloverNT::Core::Shim

namespace CloverNT::Shim {

auto verifyIsolateAbi(v8::Isolate* const isolate) -> Expected<void> {
    if (isolate == nullptr) {
        return unexpected(ErrorCategory::Argument, CommonErrorCode::InvalidArgument, "v8::Isolate pointer is null");
    }
    try {
        return guardVeh([&]() -> Expected<void> {
            const auto* const scopeData = v8::internal::Internals::GetHandleScopeData(isolate);
            if (scopeData == nullptr) {
                return unexpected(
                        ErrorCategory::System, CommonErrorCode::Unsupported, "V8 HandleScopeData pointer is null");
            }
            if (scopeData->level < 0 || scopeData->level > 65536) {
                return unexpected(
                        ErrorCategory::System,
                        CommonErrorCode::Unsupported,
                        std::format("V8 IsolateData layout mismatch (HandleScopeData::level={})", scopeData->level));
            }
            const bool bothNull  = scopeData->next == nullptr && scopeData->limit == nullptr;
            const bool validSpan = scopeData->next != nullptr && scopeData->limit != nullptr &&
                                   scopeData->next <= scopeData->limit && scopeData->limit - scopeData->next <= 1 << 20;
            if (!bothNull && !validSpan) {
                return unexpected(ErrorCategory::System,
                                  CommonErrorCode::Unsupported,
                                  "V8 IsolateData layout mismatch (HandleScopeData next/limit pointers invalid)");
            }
            return {};
        });
    } catch (const StructuredException& fault) {
        return unexpected(ErrorCategory::System,
                          CommonErrorCode::Unsupported,
                          std::format("V8 IsolateData probe faulted: {}", fault.what()));
    }
}

} // namespace CloverNT::Shim
