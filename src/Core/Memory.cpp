#include <CloverNT/API/HostEnv.hpp>
#include <CloverNT/API/Memory/Hook.hpp>
#include <CloverNT/API/Memory/Memory.hpp>
#include <CloverNT/Core/Subsystems/HookRuntime.hpp>
#include <CloverNT/Core/Subsystems/SubsystemManager.hpp>
#include <CloverNT/Runtime/Kernel.h>

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include <Mortis/MemoryScanner.hpp>
#include <Mortis/Process.hpp>

namespace CloverNT::Memory {
namespace {

    [[nodiscard]] auto RequireHookRuntime() -> Expected<Core::Subsystems::SubsystemRef<Core::Subsystems::HookRuntime>> {
        return Core::Subsystems::SubsystemManager::getInstance().requireSubsystem<Core::Subsystems::HookRuntime>();
    }

    [[nodiscard]] auto ToErrorCode(const Mortis::ErrorCode code) noexcept -> ErrorCode {
        switch (code) {
        case Mortis::ErrorCode::MemoryNotReadable:
            return ErrorCode::MemoryNotReadable;
        case Mortis::ErrorCode::MemoryNotWritable:
            return ErrorCode::MemoryNotWritable;
        case Mortis::ErrorCode::ProtectionFailed:
            return ErrorCode::ProtectionFailed;
        case Mortis::ErrorCode::HookInstallFailed:
            return ErrorCode::HookInstallFailed;
        case Mortis::ErrorCode::HookRemoveFailed:
            return ErrorCode::HookRemoveFailed;
        case Mortis::ErrorCode::NoFreeSlots:
            return ErrorCode::NoFreeSlots;
        case Mortis::ErrorCode::ImportNotFound:
            return ErrorCode::ImportNotFound;
        case Mortis::ErrorCode::ModuleNotFound:
            return ErrorCode::ModuleNotFound;
        case Mortis::ErrorCode::InvalidArgument:
            return ErrorCode::InvalidArgument;
        case Mortis::ErrorCode::Unknown:
        default:
            return ErrorCode::Unknown;
        }
    }

    [[nodiscard]] auto FromMortis(Mortis::Result<void> const& result) -> Expected<void> {
        if (result) {
            return {};
        }
        return Unexpected(MakeMemoryError(ToErrorCode(result.code()), result.error()));
    }

    [[nodiscard]] auto ToMortis(MemoryProtection const protection) noexcept -> Mortis::MemoryProtection {
        return static_cast<Mortis::MemoryProtection>(std::to_underlying(protection));
    }

    [[nodiscard]] auto FromMortis(Mortis::MemoryProtection const protection) noexcept -> MemoryProtection {
        return static_cast<MemoryProtection>(std::to_underlying(protection));
    }

    [[nodiscard]] auto ToMortis(ScanAlignment const alignment) noexcept -> Mortis::ScanAlignment {
        return static_cast<Mortis::ScanAlignment>(std::to_underlying(alignment));
    }

    [[nodiscard]] auto ToMortis(ScanHint const hint) noexcept -> Mortis::ScanHint {
        return static_cast<Mortis::ScanHint>(std::to_underlying(hint));
    }

    [[nodiscard]] auto ToMortis(ScanOptions const options) noexcept -> Mortis::ScanOptions {
        return Mortis::ScanOptions{
                .alignment = ToMortis(options.alignment),
                .hints     = ToMortis(options.hints),
        };
    }

    [[nodiscard]] auto ToMortis(SignatureView const signature) -> std::vector<Mortis::SignatureElement> {
        std::vector<Mortis::SignatureElement> elements;
        elements.reserve(signature.size());
        for (const auto& [value, mask]: signature) {
            elements.push_back(Mortis::SignatureElement{
                    .value = value,
                    .mask  = mask,
            });
        }
        return elements;
    }

    [[nodiscard]] auto FromMortis(Mortis::Signature const& signature) -> Signature {
        std::vector<SignatureElement> elements;
        elements.reserve(signature.size());
        for (const auto& [value, mask]: signature) {
            elements.push_back(SignatureElement{
                    .value = value,
                    .mask  = mask,
            });
        }
        return Signature(std::move(elements));
    }

    [[nodiscard]] auto FromMortis(const Mortis::ScanResult result) noexcept -> ScanResult {
        return ScanResult(result.get());
    }

    [[nodiscard]] auto FromMortis(std::vector<Mortis::ScanResult> const& mortisResults) -> std::vector<ScanResult> {
        std::vector<ScanResult> results;
        results.reserve(mortisResults.size());
        for (const auto& result: mortisResults) {
            results.emplace_back(FromMortis(result));
        }
        return results;
    }

    [[nodiscard]] auto FromMortis(Mortis::Module const& module) -> Module {
        return {module.name(), module.base(), module.size()};
    }

    [[nodiscard]] auto ToMortis(Module const& module) -> Mortis::Module {
        return {module.name(), module.base(), module.size()};
    }

} // namespace

Module::Module(std::string name, const Address base, const std::size_t size)
    : mName(std::move(name)), mBase(base), mSize(size) {}

auto Module::name() const noexcept -> std::string const& {
    return mName;
}

auto Module::base() const noexcept -> Address {
    return mBase;
}

auto Module::size() const noexcept -> std::size_t {
    return mSize;
}

bool Module::contains(const Address address) const noexcept {
    return address >= mBase && (address - mBase) < mSize;
}

auto Module::findExport(const std::string_view symbolName) const -> Expected<Address> {
    auto result = ToMortis(*this).findExport(symbolName);
    if (!result) {
        return Unexpected(MakeMemoryError(ErrorCode::ImportNotFound, "Export not found: " + std::string(symbolName)));
    }
    return *result;
}

auto Module::enumerateExports() const -> std::vector<std::pair<std::string, Address>> {
    std::vector<std::pair<std::string, Address>> result;
    for (auto&& [name, address]: ToMortis(*this).enumerateExports()) {
        result.emplace_back(name, address);
    }
    return result;
}

auto Module::findSection(const std::string_view sectionName) const -> Expected<std::pair<Address, std::size_t>> {
    auto result = ToMortis(*this).findSection(sectionName);
    if (!result) {
        return Unexpected(MakeMemoryError(ErrorCode::ModuleNotFound, "Section not found: " + std::string(sectionName)));
    }
    return *result;
}

Signature::Signature(std::vector<SignatureElement> elements) : mElements(std::move(elements)) {}

bool Signature::empty() const noexcept {
    return mElements.empty();
}

auto Signature::size() const noexcept -> std::size_t {
    return mElements.size();
}

auto Signature::elements() const noexcept -> SignatureView {
    return mElements;
}

auto Signature::toString() const -> std::string {
    return Mortis::Signature(ToMortis(SignatureView{mElements})).toString();
}

PatchHandle::PatchHandle(const ResourceId id) noexcept : mId(id) {}

PatchHandle::~PatchHandle() {
    try {
        (void) remove();
    } catch (...) {}
}

PatchHandle::PatchHandle(PatchHandle&& other) noexcept : mId(std::exchange(other.mId, 0)) {}

auto PatchHandle::operator=(PatchHandle&& other) noexcept -> PatchHandle& {
    if (this != &other) {
        try {
            (void) remove();
        } catch (...) {}
        mId = std::exchange(other.mId, 0);
    }
    return *this;
}

PatchHandle::operator bool() const noexcept {
    return mId != 0;
}

auto PatchHandle::id() const noexcept -> ResourceId {
    return mId;
}

bool PatchHandle::isApplied() const {
    const auto runtime = RequireHookRuntime();
    return runtime && runtime->get().isResourceEnabled(mId);
}

auto PatchHandle::apply() const -> Expected<void> {
    const auto runtime = RequireHookRuntime();
    if (!runtime) {
        return Unexpected(runtime.error());
    }
    return runtime->get().enableResource(mId);
}

auto PatchHandle::restore() const -> Expected<void> {
    const auto runtime = RequireHookRuntime();
    if (!runtime) {
        return Unexpected(runtime.error());
    }
    return runtime->get().disableResource(mId);
}

auto PatchHandle::remove() -> Expected<void> {
    if (mId == 0) {
        return {};
    }

    auto runtime = RequireHookRuntime();
    if (!runtime) {
        return Unexpected(runtime.error());
    }

    if (auto removed = runtime->get().removeResource(mId); !removed) {
        return Unexpected(removed.error());
    }

    mId = 0;
    return {};
}

auto PatchHandle::pin() -> Expected<void> {
    if (mId == 0) {
        return {};
    }

    auto runtime = RequireHookRuntime();
    if (!runtime) {
        return Unexpected(runtime.error());
    }

    if (auto pinned = runtime->get().pinResource(mId); !pinned) {
        return Unexpected(pinned.error());
    }

    mId = 0;
    return {};
}

auto FindModule(const std::string_view moduleName) -> Expected<Module> {
    const auto module = Mortis::Process::FindModule(moduleName);
    if (!module) {
        return Unexpected(MakeMemoryError(ErrorCode::ModuleNotFound, "Module not found: " + std::string(moduleName)));
    }
    return FromMortis(*module);
}

auto EnumerateModules() -> std::vector<Module> {
    const auto          mortisModules = Mortis::Process::EnumerateModules();
    std::vector<Module> modules;
    modules.reserve(mortisModules.size());
    for (const auto& module: mortisModules) {
        modules.emplace_back(FromMortis(module));
    }
    return modules;
}

auto ReadMemory(void* dest, const Address source, const std::size_t size) -> Expected<void> {
    return FromMortis(Mortis::Process::ReadMemory(dest, source, size));
}

auto WriteMemory(const Address dest, void const* source, const std::size_t size) -> Expected<void> {
    return FromMortis(Mortis::Process::WriteMemory(dest, source, size));
}

auto SetProtection(const Address address, const std::size_t size, const MemoryProtection protection)
        -> Expected<MemoryProtection> {
    const auto result = Mortis::Process::SetProtection(address, size, ToMortis(protection));
    if (!result) {
        return Unexpected(MakeMemoryError(ToErrorCode(result.code()), result.error()));
    }
    return FromMortis(result.value());
}

auto SetProtectionRaw(const Address address, const std::size_t size, const MemoryProtection protection)
        -> Expected<void> {
    return FromMortis(Mortis::Process::SetProtectionRaw(address, size, ToMortis(protection)));
}

auto QueryProtection(const Address address) -> Expected<MemoryProtection> {
    const auto result = Mortis::Process::QueryProtection(address);
    if (!result) {
        return Unexpected(MakeMemoryError(ToErrorCode(result.code()), result.error()));
    }
    return FromMortis(result.value());
}

bool IsReadable(const Address address, const std::size_t size) {
    return Mortis::Process::IsReadable(address, size);
}

bool IsWritable(const Address address, const std::size_t size) {
    return Mortis::Process::IsWritable(address, size);
}

auto ReadBytes(const Address address, const std::size_t size) -> Expected<std::vector<std::uint8_t>> {
    std::vector<std::uint8_t> bytes(size);
    if (auto result = ReadMemory(bytes.data(), address, bytes.size()); !result) {
        return Unexpected(result.error());
    }
    return bytes;
}

auto WriteBytes(const Address address, const std::span<std::uint8_t const> bytes) -> Expected<void> {
    return WriteMemory(address, bytes.data(), bytes.size());
}

auto ParseSignature(const std::string_view pattern) -> Expected<Signature> {
    const auto signature = Mortis::MemoryScanner::ParseSignature(pattern);
    if (!signature) {
        return Unexpected(
                MakeMemoryError(ErrorCode::InvalidArgument, "Invalid signature pattern: " + std::string(pattern)));
    }
    return FromMortis(*signature);
}

auto FindFirst(const std::string_view moduleName, const std::string_view pattern, const ScanOptions options)
        -> ScanResult {
    return FromMortis(Mortis::MemoryScanner::FindFirst(moduleName, pattern, ToMortis(options)));
}

auto FindFirst(const Module& module, const std::string_view pattern, const ScanOptions options) -> ScanResult {
    return FromMortis(Mortis::MemoryScanner::FindFirst(ToMortis(module), pattern, ToMortis(options)));
}

auto FindAll(const std::string_view moduleName, const std::string_view pattern, const ScanOptions options)
        -> std::vector<ScanResult> {
    return FromMortis(Mortis::MemoryScanner::FindAll(moduleName, pattern, ToMortis(options)));
}

auto FindAll(const Module& module, const std::string_view pattern, const ScanOptions options)
        -> std::vector<ScanResult> {
    return FromMortis(Mortis::MemoryScanner::FindAll(ToMortis(module), pattern, ToMortis(options)));
}

auto FindFirst(const std::string_view moduleName, const SignatureView signature, const ScanOptions options)
        -> ScanResult {
    const auto mortisSignature = ToMortis(signature);
    return FromMortis(Mortis::MemoryScanner::FindFirst(moduleName, mortisSignature, ToMortis(options)));
}

auto FindFirst(const Module& module, const SignatureView signature, const ScanOptions options) -> ScanResult {
    const auto mortisSignature = ToMortis(signature);
    return FromMortis(Mortis::MemoryScanner::FindFirst(ToMortis(module), mortisSignature, ToMortis(options)));
}

auto FindAll(const std::string_view moduleName, const SignatureView signature, const ScanOptions options)
        -> std::vector<ScanResult> {
    const auto mortisSignature = ToMortis(signature);
    return FromMortis(Mortis::MemoryScanner::FindAll(moduleName, mortisSignature, ToMortis(options)));
}

auto FindAll(const Module& module, const SignatureView signature, const ScanOptions options)
        -> std::vector<ScanResult> {
    const auto mortisSignature = ToMortis(signature);
    return FromMortis(Mortis::MemoryScanner::FindAll(ToMortis(module), mortisSignature, ToMortis(options)));
}

auto FindFirstInSection(const std::string_view moduleName,
                        const std::string_view sectionName,
                        const SignatureView    signature,
                        const ScanOptions      options) -> ScanResult {
    const auto mortisSignature = ToMortis(signature);
    return FromMortis(
            Mortis::MemoryScanner::FindInSection(moduleName, sectionName, mortisSignature, ToMortis(options)));
}

auto FindAllInSection(const std::string_view moduleName,
                      const std::string_view sectionName,
                      const SignatureView    signature,
                      const ScanOptions      options) -> std::vector<ScanResult> {
    const auto mortisSignature = ToMortis(signature);
    return FromMortis(
            Mortis::MemoryScanner::FindAllInSection(moduleName, sectionName, mortisSignature, ToMortis(options)));
}

auto CreatePatch(const Address address, std::vector<std::uint8_t> bytes, const ResourceOptions& options)
        -> Expected<PatchHandle> {
    auto runtime = RequireHookRuntime();
    if (!runtime) {
        return Unexpected(runtime.error());
    }
    return runtime->get().createPatch(address, std::move(bytes), options);
}

auto CreateNopPatch(const Address address, const std::size_t size, const ResourceOptions& options)
        -> Expected<PatchHandle> {
    auto runtime = RequireHookRuntime();
    if (!runtime) {
        return Unexpected(runtime.error());
    }
    return runtime->get().createNopPatch(address, size, options);
}

namespace Detail {

    ResourcePayload::~ResourcePayload() = default;

    auto CreateInlineHook(const Address                        target,
                          const Address                        detour,
                          const int                            priority,
                          void**                               originalSlot,
                          const std::weak_ptr<Plugin::Plugin>& owner,
                          std::shared_ptr<ResourcePayload>     payload) -> Expected<ResourceId> {
        auto runtime = RequireHookRuntime();
        if (!runtime) {
            return Unexpected(runtime.error());
        }
        return runtime->get().createInlineHook(target, detour, priority, originalSlot, owner, std::move(payload));
    }

    auto CreateImportHook(const std::string_view               moduleName,
                          const std::string_view               importModule,
                          const std::string_view               functionName,
                          const Address                        detour,
                          const int                            priority,
                          void**                               originalSlot,
                          const std::weak_ptr<Plugin::Plugin>& owner,
                          std::shared_ptr<ResourcePayload>     payload) -> Expected<ResourceId> {
        auto runtime = RequireHookRuntime();
        if (!runtime) {
            return Unexpected(runtime.error());
        }
        return runtime->get().createImportHook(
                moduleName, importModule, functionName, detour, priority, originalSlot, owner, std::move(payload));
    }

    auto EnableResource(const ResourceId id) -> Expected<void> {
        auto runtime = RequireHookRuntime();
        if (!runtime) {
            return Unexpected(runtime.error());
        }
        return runtime->get().enableResource(id);
    }

    auto DisableResource(const ResourceId id) -> Expected<void> {
        auto runtime = RequireHookRuntime();
        if (!runtime) {
            return Unexpected(runtime.error());
        }
        return runtime->get().disableResource(id);
    }

    auto RemoveResource(const ResourceId id) -> Expected<void> {
        auto runtime = RequireHookRuntime();
        if (!runtime) {
            return Unexpected(runtime.error());
        }
        return runtime->get().removeResource(id);
    }

    bool IsResourceEnabled(const ResourceId id) {
        const auto runtime = RequireHookRuntime();
        return runtime && runtime->get().isResourceEnabled(id);
    }

    void QuiesceHookTrampoline(const Address              entryAddress,
                               const std::size_t          entrySpan,
                               std::atomic<std::int32_t>& inFlight,
                               const std::int32_t         selfDepth) noexcept {
        using QuiesceFn = void(CloverNT_KERNEL_CALL*)(CloverAddress, std::size_t, std::int32_t*, std::int32_t);
        if (const auto fn = reinterpret_cast<QuiesceFn>(Host::ResolveHostSymbol("CloverHookQuiesce")); fn != nullptr) {
            static_assert(sizeof(std::atomic<std::int32_t>) == sizeof(std::int32_t) &&
                          alignof(std::atomic<std::int32_t>) == alignof(std::int32_t) &&
                          std::atomic<std::int32_t>::is_always_lock_free);
            fn(static_cast<CloverAddress>(entryAddress),
               entrySpan,
               reinterpret_cast<std::int32_t*>(&inFlight),
               selfDepth);
            return;
        }

        while (inFlight.load(std::memory_order_acquire) > selfDepth) {
            std::this_thread::yield();
        }
        if (selfDepth != 0 || entryAddress == 0 || entrySpan == 0) {
            return;
        }

        for (int y = 0; y < 8; ++y) {
            std::this_thread::yield();
        }
    }

} // namespace Detail

namespace Hook {

    Handle::Handle(const ResourceId id) noexcept : mId(id) {}

    Handle::~Handle() {
        try {
            (void) remove();
        } catch (...) {}
    }

    Handle::Handle(Handle&& other) noexcept : mId(std::exchange(other.mId, 0)) {}

    auto Handle::operator=(Handle&& other) noexcept -> Handle& {
        if (this != &other) {
            try {
                (void) remove();
            } catch (...) {}
            mId = std::exchange(other.mId, 0);
        }
        return *this;
    }

    Handle::operator bool() const noexcept {
        return mId != 0;
    }

    auto Handle::id() const noexcept -> ResourceId {
        return mId;
    }

    bool Handle::isEnabled() const {
        const auto runtime = RequireHookRuntime();
        return runtime && runtime->get().isResourceEnabled(mId);
    }

    auto Handle::enable() const -> Expected<void> {
        const auto runtime = RequireHookRuntime();
        if (!runtime) {
            return Unexpected(runtime.error());
        }
        return runtime->get().enableResource(mId);
    }

    auto Handle::disable() const -> Expected<void> {
        auto runtime = RequireHookRuntime();
        if (!runtime) {
            return Unexpected(runtime.error());
        }
        return runtime->get().disableResource(mId);
    }

    auto Handle::remove() -> Expected<void> {
        if (mId == 0) {
            return {};
        }

        auto runtime = RequireHookRuntime();
        if (!runtime) {
            return Unexpected(runtime.error());
        }

        if (auto removed = runtime->get().removeResource(mId); !removed) {
            return Unexpected(removed.error());
        }

        mId = 0;
        return {};
    }

    auto Handle::pin() -> Expected<void> {
        if (mId == 0) {
            return {};
        }

        auto runtime = RequireHookRuntime();
        if (!runtime) {
            return Unexpected(runtime.error());
        }

        if (auto pinned = runtime->get().pinResource(mId); !pinned) {
            return Unexpected(pinned.error());
        }

        mId = 0;
        return {};
    }

} // namespace Hook

} // namespace CloverNT::Memory
