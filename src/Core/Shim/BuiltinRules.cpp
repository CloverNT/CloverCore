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

    [[nodiscard]] auto CurrentIsolateDynamic() noexcept -> v8::Isolate* {
        using GetCurrentFn    = v8::Isolate* (*)();
        static auto* const fn = CloverNT::Shim::Resolve<GetCurrentFn>("v8::Isolate::GetCurrent()");
        return fn != nullptr ? fn() : nullptr;
    }

    [[nodiscard]] auto StringLengthDynamic(const void* const self) noexcept -> int {
        using LengthMemSig     = int() const;
        static void* const raw = CloverNT::Shim::Resolve("v8::String::Length() const");
        if (raw == nullptr || self == nullptr) {
            return 0;
        }
        const auto memFn = CloverNT::Shim::Detail::AddressToMemberPointer<
                CloverNT::Shim::Detail::MemberSigTraits<LengthMemSig>::MemFnPtr>(raw);
        return (static_cast<const CloverNT::Shim::Detail::AbiReceiver*>(self)->*memFn)();
    }

    void RegisterHandleAndTemplateAliases() {
        using CloverNT::Shim::RegisterAlias;

        // v8::HandleScope::CreateHandle: internal::Isolate* <-> v8::Isolate*
        RegisterAlias({
                "v8::HandleScope::CreateHandle(v8::internal::Isolate*, uint64_t)",
                "v8::HandleScope::CreateHandle(v8::Isolate*, uint64_t)",
        });

        // v8::Function::New: data Local<Value> <-> Local<Data>
        RegisterAlias({
                "v8::Function::New(v8::Local<v8::Context>, void (*)(v8::FunctionCallbackInfo<v8::Value> const&), "
                "v8::Local<v8::Value>, int, v8::ConstructorBehavior, v8::SideEffectType)",
                "v8::Function::New(v8::Local<v8::Context>, void (*)(v8::FunctionCallbackInfo<v8::Value> const&), "
                "v8::Local<v8::Data>, int, v8::ConstructorBehavior, v8::SideEffectType)",
        });

        // v8::FunctionTemplate::New: data Local<Value> <-> Local<Data>
        RegisterAlias({
                "v8::FunctionTemplate::New(v8::Isolate*, void (*)(v8::FunctionCallbackInfo<v8::Value> const&), "
                "v8::Local<v8::Value>, v8::Local<v8::Signature>, int, v8::ConstructorBehavior, v8::SideEffectType, "
                "v8::CFunction const*, uint16_t, uint16_t, uint16_t)",
                "v8::FunctionTemplate::New(v8::Isolate*, void (*)(v8::FunctionCallbackInfo<v8::Value> const&), "
                "v8::Local<v8::Data>, v8::Local<v8::Signature>, int, v8::ConstructorBehavior, v8::SideEffectType, "
                "v8::CFunction const*, uint16_t, uint16_t, uint16_t)",
        });

        // v8::FunctionTemplate::SetCallHandler: data Local<Value> <-> Local<Data>
        RegisterAlias({
                "v8::FunctionTemplate::SetCallHandler(void (*)(v8::FunctionCallbackInfo<v8::Value> const&), "
                "v8::Local<v8::Value>, v8::SideEffectType, v8::MemorySpan<v8::CFunction const> const&)",
                "v8::FunctionTemplate::SetCallHandler(void (*)(v8::FunctionCallbackInfo<v8::Value> const&), "
                "v8::Local<v8::Data>, v8::SideEffectType, v8::MemorySpan<v8::CFunction const> const&)",
        });

        // v8::External::Cast / CheckCast: Value* <-> Data*
        RegisterAlias({
                "v8::External::Cast(v8::Value*)",
                "v8::External::Cast(v8::Data*)",
        });
        RegisterAlias({
                "v8::External::CheckCast(v8::Value*)",
                "v8::External::CheckCast(v8::Data*)",
        });

        // v8::Context EmbedderData V1 <-> V2
        RegisterAlias({
                "v8::Context::GetEmbedderData(int)",
                "v8::Context::GetEmbedderDataV2(int)",
        });
        RegisterAlias({
                "v8::Context::SlowGetEmbedderData(int)",
                "v8::Context::SlowGetEmbedderDataV2(int)",
        });
        RegisterAlias({
                "v8::Context::SetEmbedderData(int, v8::Local<v8::Value>)",
                "v8::Context::SetEmbedderDataV2(int, v8::Local<v8::Data>)",
        });

        // v8::Object Prototype V1 <-> V2
        RegisterAlias({
                "v8::Object::GetPrototype()",
                "v8::Object::GetPrototypeV2()",
        });
        RegisterAlias({
                "v8::Object::SetPrototype(v8::Local<v8::Context>, v8::Local<v8::Value>)",
                "v8::Object::SetPrototypeV2(v8::Local<v8::Context>, v8::Local<v8::Value>)",
        });

        // v8::String V2 <-> future rename-back (crbug.com/373485796)
        RegisterAlias({
                "v8::String::WriteV2(v8::Isolate*, uint32_t, uint32_t, uint16_t*, int) const",
                "v8::String::Write(v8::Isolate*, uint32_t, uint32_t, uint16_t*, int) const",
        });
        RegisterAlias({
                "v8::String::WriteOneByteV2(v8::Isolate*, uint32_t, uint32_t, uint8_t*, int) const",
                "v8::String::WriteOneByte(v8::Isolate*, uint32_t, uint32_t, uint8_t*, int) const",
        });
        RegisterAlias({
                "v8::String::WriteUtf8V2(v8::Isolate*, char*, size_t, int, size_t*) const",
                "v8::String::WriteUtf8(v8::Isolate*, char*, size_t, int, size_t*) const",
        });
    }

    void RegisterSandboxTagAdapters() {
        using CloverNT::Shim::MakeMemberAdapter;
        using CloverNT::Shim::MakeStaticAdapter;
        using CloverNT::Shim::RegisterAdapter;

        // Object::SlowGetAlignedPointerFromInternalField(int) <-> (int, uint16_t)
        RegisterAdapter("v8::Object::SlowGetAlignedPointerFromInternalField(int)",
                        "v8::Object::SlowGetAlignedPointerFromInternalField(int, uint16_t)",
                        MakeMemberAdapter<void*(int),
                                          void*(int, std::uint16_t),
                                          [](auto target, void*, const int index) -> void* {
                                              return target(index, std::uint16_t{0});
                                          }>());
        RegisterAdapter("v8::Object::SlowGetAlignedPointerFromInternalField(int, uint16_t)",
                        "v8::Object::SlowGetAlignedPointerFromInternalField(int)",
                        MakeMemberAdapter<void*(int, std::uint16_t),
                                          void*(int),
                                          [](auto target, void*, const int index, const std::uint16_t) -> void* {
                                              return target(index);
                                          }>());

        // Object::SlowGetAlignedPointerFromInternalField(Isolate*, int) <-> (Isolate*, int, uint16_t)
        RegisterAdapter("v8::Object::SlowGetAlignedPointerFromInternalField(v8::Isolate*, int)",
                        "v8::Object::SlowGetAlignedPointerFromInternalField(v8::Isolate*, int, uint16_t)",
                        MakeMemberAdapter<void*(v8::Isolate*, int),
                                          void*(v8::Isolate*, int, std::uint16_t),
                                          [](auto target, void*, v8::Isolate* isolate, const int index) -> void* {
                                              return target(isolate, index, std::uint16_t{0});
                                          }>());
        RegisterAdapter(
                "v8::Object::SlowGetAlignedPointerFromInternalField(v8::Isolate*, int, uint16_t)",
                "v8::Object::SlowGetAlignedPointerFromInternalField(v8::Isolate*, int)",
                MakeMemberAdapter<void*(v8::Isolate*, int, std::uint16_t),
                                  void*(v8::Isolate*, int),
                                  [](auto target, void*, v8::Isolate* isolate, const int index, const std::uint16_t)
                                          -> void* { return target(isolate, index); }>());

        // Object::SetAlignedPointerInInternalField(int, void*) <-> (int, void*, uint16_t)
        RegisterAdapter("v8::Object::SetAlignedPointerInInternalField(int, void*)",
                        "v8::Object::SetAlignedPointerInInternalField(int, void*, uint16_t)",
                        MakeMemberAdapter<void(int, void*),
                                          void(int, void*, std::uint16_t),
                                          [](auto target, void*, const int index, void* value) -> void {
                                              target(index, value, std::uint16_t{0});
                                          }>());
        RegisterAdapter(
                "v8::Object::SetAlignedPointerInInternalField(int, void*, uint16_t)",
                "v8::Object::SetAlignedPointerInInternalField(int, void*)",
                MakeMemberAdapter<void(int, void*, std::uint16_t),
                                  void(int, void*),
                                  [](auto target, void*, const int index, void* value, const std::uint16_t) -> void {
                                      target(index, value);
                                  }>());

        // Context::SlowGetAlignedPointerFromEmbedderData(int) <-> (int, uint16_t)
        RegisterAdapter("v8::Context::SlowGetAlignedPointerFromEmbedderData(int)",
                        "v8::Context::SlowGetAlignedPointerFromEmbedderData(int, uint16_t)",
                        MakeMemberAdapter<void*(int),
                                          void*(int, std::uint16_t),
                                          [](auto target, void*, const int index) -> void* {
                                              return target(index, std::uint16_t{0});
                                          }>());
        RegisterAdapter("v8::Context::SlowGetAlignedPointerFromEmbedderData(int, uint16_t)",
                        "v8::Context::SlowGetAlignedPointerFromEmbedderData(int)",
                        MakeMemberAdapter<void*(int, std::uint16_t),
                                          void*(int),
                                          [](auto target, void*, const int index, const std::uint16_t) -> void* {
                                              return target(index);
                                          }>());

        // Context::SetAlignedPointerInEmbedderData(int, void*) <-> (int, void*, uint16_t)
        RegisterAdapter("v8::Context::SetAlignedPointerInEmbedderData(int, void*)",
                        "v8::Context::SetAlignedPointerInEmbedderData(int, void*, uint16_t)",
                        MakeMemberAdapter<void(int, void*),
                                          void(int, void*, std::uint16_t),
                                          [](auto target, void*, const int index, void* value) -> void {
                                              target(index, value, std::uint16_t{0});
                                          }>());
        RegisterAdapter(
                "v8::Context::SetAlignedPointerInEmbedderData(int, void*, uint16_t)",
                "v8::Context::SetAlignedPointerInEmbedderData(int, void*)",
                MakeMemberAdapter<void(int, void*, std::uint16_t),
                                  void(int, void*),
                                  [](auto target, void*, const int index, void* value, const std::uint16_t) -> void {
                                      target(index, value);
                                  }>());

        // External::New(Isolate*, void*) <-> External::New(Isolate*, void*, uint16_t)
        RegisterAdapter(
                "v8::External::New(v8::Isolate*, void*)",
                "v8::External::New(v8::Isolate*, void*, uint16_t)",
                MakeStaticAdapter<v8::Local<v8::External>(v8::Isolate*, void*),
                                  v8::Local<v8::External>(v8::Isolate*, void*, std::uint16_t),
                                  [](auto target, v8::Isolate* isolate, void* value) -> v8::Local<v8::External> {
                                      return target(isolate, value, std::uint16_t{0});
                                  }>());
        RegisterAdapter("v8::External::New(v8::Isolate*, void*, uint16_t)",
                        "v8::External::New(v8::Isolate*, void*)",
                        MakeStaticAdapter<v8::Local<v8::External>(v8::Isolate*, void*, std::uint16_t),
                                          v8::Local<v8::External>(v8::Isolate*, void*),
                                          [](auto target, v8::Isolate* isolate, void* value, const std::uint16_t)
                                                  -> v8::Local<v8::External> { return target(isolate, value); }>());

        // External::Value() const <-> External::Value(uint16_t) const
        RegisterAdapter("v8::External::Value() const",
                        "v8::External::Value(uint16_t) const",
                        MakeMemberAdapter<void*() const, void*(std::uint16_t) const, [](auto target, void*) -> void* {
                            return target(std::uint16_t{0});
                        }>());
        RegisterAdapter("v8::External::Value(uint16_t) const",
                        "v8::External::Value() const",
                        MakeMemberAdapter<void*(std::uint16_t) const,
                                          void*() const,
                                          [](auto target, void*, const std::uint16_t) -> void* { return target(); }>());

        // v8::ToExternalPointerTag(uint16_t) fallback for pre-14.4 runtimes lacking type tags
        RegisterAdapter("v8::ToExternalPointerTag(uint16_t)",
                        "v8::Isolate::GetCurrent()",
                        MakeStaticAdapter<std::uint64_t(std::uint16_t),
                                          v8::Isolate*(),
                                          [](auto, const std::uint16_t) -> std::uint64_t { return 0; }>());
    }

    void RegisterMethodEvolutionAdapters() {
        using CloverNT::Shim::MakeMemberAdapter;
        using CloverNT::Shim::MakeStaticAdapter;
        using CloverNT::Shim::RegisterAdapter;

        // Object::GetCreationContext() <-> Object::GetCreationContext(Isolate*)
        RegisterAdapter("v8::Object::GetCreationContext()",
                        "v8::Object::GetCreationContext(v8::Isolate*)",
                        MakeMemberAdapter<v8::MaybeLocal<v8::Context>(),
                                          v8::MaybeLocal<v8::Context>(v8::Isolate*),
                                          [](auto target, void*) -> v8::MaybeLocal<v8::Context> {
                                              return target(CurrentIsolateDynamic());
                                          }>());
        RegisterAdapter("v8::Object::GetCreationContext(v8::Isolate*)",
                        "v8::Object::GetCreationContext()",
                        MakeMemberAdapter<v8::MaybeLocal<v8::Context>(v8::Isolate*),
                                          v8::MaybeLocal<v8::Context>(),
                                          [](auto target, void*, v8::Isolate*) -> v8::MaybeLocal<v8::Context> {
                                              return target();
                                          }>());

        // String::Utf8Length(Isolate*) const <-> String::Utf8LengthV2(Isolate*) const
        RegisterAdapter("v8::String::Utf8Length(v8::Isolate*) const",
                        "v8::String::Utf8LengthV2(v8::Isolate*) const",
                        MakeMemberAdapter<int(v8::Isolate*) const,
                                          std::size_t(v8::Isolate*) const,
                                          [](auto target, void*, v8::Isolate* isolate) -> int {
                                              const std::size_t len = target(isolate);
                                              return len > static_cast<std::size_t>(std::numeric_limits<int>::max())
                                                             ? std::numeric_limits<int>::max()
                                                             : static_cast<int>(len);
                                          }>());
        RegisterAdapter("v8::String::Utf8LengthV2(v8::Isolate*) const",
                        "v8::String::Utf8Length(v8::Isolate*) const",
                        MakeMemberAdapter<std::size_t(v8::Isolate*) const,
                                          int(v8::Isolate*) const,
                                          [](auto target, void*, v8::Isolate* isolate) -> std::size_t {
                                              const int len = target(isolate);
                                              return len < 0 ? 0u : static_cast<std::size_t>(len);
                                          }>());

        // String::Write V1 <-> WriteV2
        RegisterAdapter("v8::String::Write(v8::Isolate*, uint16_t*, int, int, int) const",
                        "v8::String::WriteV2(v8::Isolate*, uint32_t, uint32_t, uint16_t*, int) const",
                        MakeMemberAdapter<int(v8::Isolate*, std::uint16_t*, int, int, int) const,
                                          void(v8::Isolate*, std::uint32_t, std::uint32_t, std::uint16_t*, int) const,
                                          [](auto           target,
                                             const void*    self,
                                             v8::Isolate*   isolate,
                                             std::uint16_t* buffer,
                                             const int      start,
                                             const int      length,
                                             const int      options) -> int {
                                              const int strLen       = StringLengthDynamic(self);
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
        RegisterAdapter("v8::String::WriteV2(v8::Isolate*, uint32_t, uint32_t, uint16_t*, int) const",
                        "v8::String::Write(v8::Isolate*, uint16_t*, int, int, int) const",
                        MakeMemberAdapter<void(v8::Isolate*, std::uint32_t, std::uint32_t, std::uint16_t*, int) const,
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
        RegisterAdapter("v8::String::WriteOneByte(v8::Isolate*, uint8_t*, int, int, int) const",
                        "v8::String::WriteOneByteV2(v8::Isolate*, uint32_t, uint32_t, uint8_t*, int) const",
                        MakeMemberAdapter<int(v8::Isolate*, std::uint8_t*, int, int, int) const,
                                          void(v8::Isolate*, std::uint32_t, std::uint32_t, std::uint8_t*, int) const,
                                          [](auto          target,
                                             const void*   self,
                                             v8::Isolate*  isolate,
                                             std::uint8_t* buffer,
                                             const int     start,
                                             const int     length,
                                             const int     options) -> int {
                                              const int strLen       = StringLengthDynamic(self);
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
        RegisterAdapter("v8::String::WriteOneByteV2(v8::Isolate*, uint32_t, uint32_t, uint8_t*, int) const",
                        "v8::String::WriteOneByte(v8::Isolate*, uint8_t*, int, int, int) const",
                        MakeMemberAdapter<void(v8::Isolate*, std::uint32_t, std::uint32_t, std::uint8_t*, int) const,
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
        RegisterAdapter("v8::String::WriteUtf8(v8::Isolate*, char*, int, int*, int) const",
                        "v8::String::WriteUtf8V2(v8::Isolate*, char*, size_t, int, size_t*) const",
                        MakeMemberAdapter<int(v8::Isolate*, char*, int, int*, int) const,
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
        RegisterAdapter("v8::String::WriteUtf8V2(v8::Isolate*, char*, size_t, int, size_t*) const",
                        "v8::String::WriteUtf8(v8::Isolate*, char*, int, int*, int) const",
                        MakeMemberAdapter<std::size_t(v8::Isolate*, char*, std::size_t, int, std::size_t*) const,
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
        RegisterAdapter(
                "v8::JSON::Parse(v8::Local<v8::Context>, v8::Local<v8::String>)",
                "v8::JSON::Parse(v8::Local<v8::Context>, v8::Local<v8::String>, "
                "std::optional<v8::ScriptOrigin>)",
                MakeStaticAdapter<v8::MaybeLocal<v8::Value>(v8::Local<v8::Context>, v8::Local<v8::String>),
                                  v8::MaybeLocal<v8::Value>(v8::Local<v8::Context>,
                                                            v8::Local<v8::String>,
                                                            std::optional<v8::ScriptOrigin>),
                                  [](auto target, v8::Local<v8::Context> ctx, v8::Local<v8::String> json)
                                          -> v8::MaybeLocal<v8::Value> { return target(ctx, json, std::nullopt); }>());
        RegisterAdapter("v8::JSON::Parse(v8::Local<v8::Context>, v8::Local<v8::String>, "
                        "std::optional<v8::ScriptOrigin>)",
                        "v8::JSON::Parse(v8::Local<v8::Context>, v8::Local<v8::String>)",
                        MakeStaticAdapter<v8::MaybeLocal<v8::Value>(v8::Local<v8::Context>,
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
        // Multi-slot StaticThunkCell supports binding all 5 distinct targets on the same AdapterBuilder.
        const auto registerExceptionPair = [](const std::string_view method) {
            const std::string oneArg = std::format("v8::Exception::{}(v8::Local<v8::String>)", method);
            const std::string twoArg =
                    std::format("v8::Exception::{}(v8::Local<v8::String>, v8::Local<v8::Value>)", method);
            RegisterAdapter(oneArg,
                            twoArg,
                            MakeStaticAdapter<v8::Local<v8::Value>(v8::Local<v8::String>),
                                              v8::Local<v8::Value>(v8::Local<v8::String>, v8::Local<v8::Value>),
                                              [](auto target, v8::Local<v8::String> msg) -> v8::Local<v8::Value> {
                                                  return target(msg, v8::Local<v8::Value>{});
                                              }>());
            RegisterAdapter(twoArg,
                            oneArg,
                            MakeStaticAdapter<v8::Local<v8::Value>(v8::Local<v8::String>, v8::Local<v8::Value>),
                                              v8::Local<v8::Value>(v8::Local<v8::String>),
                                              [](auto target, v8::Local<v8::String> msg, v8::Local<v8::Value>)
                                                      -> v8::Local<v8::Value> { return target(msg); }>());
        };
        registerExceptionPair("Error");
        registerExceptionPair("TypeError");
        registerExceptionPair("RangeError");
        registerExceptionPair("SyntaxError");
        registerExceptionPair("ReferenceError");
    }

} // namespace

void RegisterBuiltinRules() {
    RegisterHandleAndTemplateAliases();
    RegisterSandboxTagAdapters();
    RegisterMethodEvolutionAdapters();
}

} // namespace CloverNT::Core::Shim

namespace CloverNT::Shim {

auto VerifyIsolateAbi(v8::Isolate* const isolate) -> Expected<void> {
    if (isolate == nullptr) {
        return Unexpected(ErrorCategory::Argument, CommonErrorCode::InvalidArgument, "v8::Isolate pointer is null");
    }
    try {
        return GuardHardwareFault([&]() -> Expected<void> {
            const auto* const scopeData = v8::internal::Internals::GetHandleScopeData(isolate);
            if (scopeData == nullptr) {
                return Unexpected(
                        ErrorCategory::System, CommonErrorCode::Unsupported, "V8 HandleScopeData pointer is null");
            }
            if (scopeData->level < 0 || scopeData->level > 65536) {
                return Unexpected(
                        ErrorCategory::System,
                        CommonErrorCode::Unsupported,
                        std::format("V8 IsolateData layout mismatch (HandleScopeData::level={})", scopeData->level));
            }
            const bool bothNull  = scopeData->next == nullptr && scopeData->limit == nullptr;
            const bool validSpan = scopeData->next != nullptr && scopeData->limit != nullptr &&
                                   scopeData->next <= scopeData->limit && scopeData->limit - scopeData->next <= 1 << 20;
            if (!bothNull && !validSpan) {
                return Unexpected(ErrorCategory::System,
                                  CommonErrorCode::Unsupported,
                                  "V8 IsolateData layout mismatch (HandleScopeData next/limit pointers invalid)");
            }
            return {};
        });
    } catch (const StructuredException& fault) {
        return Unexpected(ErrorCategory::System,
                          CommonErrorCode::Unsupported,
                          std::format("V8 IsolateData probe faulted: {}", fault.what()));
    }
}

} // namespace CloverNT::Shim
