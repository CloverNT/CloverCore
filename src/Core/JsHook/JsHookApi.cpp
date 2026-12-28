#include <CloverNT/API/JsHook/JsHook.hpp>
#include <CloverNT/API/Plugin/Plugin.hpp>
#include <CloverNT/API/Plugin/PluginManager.hpp>
#include <CloverNT/Core/Subsystems/JsHookRuntime.hpp>

#include <utility>

namespace CloverNT::JsHook {

namespace {

    [[nodiscard]] auto RequireRuntime(const v8::Local<v8::Context> context)
            -> Expected<Core::Subsystems::JsHookRuntime*> {
        auto* rt = Core::Subsystems::JsHookRuntime::Current();
        if (rt == nullptr) {
            return Unexpected(Error{
                    .category = ErrorCategory::System,
                    .code     = static_cast<std::int32_t>(CommonErrorCode::InvalidState),
                    .message  = "JsHookRuntime is not initialized",
            });
        }
        if (!rt->isReady()) {
            v8::Isolate* iso = v8::Isolate::GetCurrent();
            if (iso == nullptr || context.IsEmpty()) {
                return Unexpected(Error{
                        .category = ErrorCategory::System,
                        .code     = static_cast<std::int32_t>(CommonErrorCode::InvalidState),
                        .message  = "JsHookRuntime requires an active V8 Isolate & Context",
                });
            }
            if (auto r = rt->ensureAttached(iso, context); !r) {
                return Unexpected(r.error());
            }
        }
        return rt;
    }

    [[nodiscard]] auto ResolveOwnerName(const Options& options) -> std::string {
        if (!options.ownerName.empty()) {
            return options.ownerName;
        }
        if (const auto locked = options.owner.lock()) {
            return std::string(locked->name());
        }
        if (const auto cur = Plugin::PluginManager::currentPlugin()) {
            return std::string(cur->name());
        }
        return "CloverCore";
    }

    [[nodiscard]] auto CurrentContextFallback() -> v8::Local<v8::Context> {
        if (auto* iso = v8::Isolate::GetCurrent(); iso != nullptr) {
            return iso->GetCurrentContext();
        }
        return {};
    }

} // namespace

Handle::Handle(const ResourceId id) noexcept : mId(id) {}

Handle::~Handle() {
    if (mId != 0) {
        (void) remove();
    }
}

Handle::Handle(Handle&& other) noexcept : mId(std::exchange(other.mId, 0)) {}

auto Handle::operator=(Handle&& other) noexcept -> Handle& {
    if (this != &other) {
        if (mId != 0) {
            (void) remove();
        }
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
    if (mId == 0) {
        return false;
    }
    auto* rt = Core::Subsystems::JsHookRuntime::Current();
    return rt != nullptr && rt->isResourceEnabled(mId);
}

auto Handle::enable() const -> Expected<void> {
    if (mId == 0) {
        return Unexpected(Error{
                .category = ErrorCategory::System,
                .code     = static_cast<std::int32_t>(CommonErrorCode::InvalidArgument),
                .message  = "JsHook::Handle is empty",
        });
    }
    const auto* rt = Core::Subsystems::JsHookRuntime::Current();
    if (rt == nullptr) {
        return Unexpected(Error{
                .category = ErrorCategory::System,
                .code     = static_cast<std::int32_t>(CommonErrorCode::InvalidState),
                .message  = "JsHookRuntime is unavailable",
        });
    }
    return rt->enableResource(CurrentContextFallback(), mId);
}

auto Handle::disable() const -> Expected<void> {
    if (mId == 0) {
        return Unexpected(Error{
                .category = ErrorCategory::System,
                .code     = static_cast<std::int32_t>(CommonErrorCode::InvalidArgument),
                .message  = "JsHook::Handle is empty",
        });
    }
    const auto* rt = Core::Subsystems::JsHookRuntime::Current();
    if (rt == nullptr) {
        return Unexpected(Error{
                .category = ErrorCategory::System,
                .code     = static_cast<std::int32_t>(CommonErrorCode::InvalidState),
                .message  = "JsHookRuntime is unavailable",
        });
    }
    return rt->disableResource(CurrentContextFallback(), mId);
}

auto Handle::remove() -> Expected<void> {
    const auto id = std::exchange(mId, 0);
    if (id == 0) {
        return {};
    }
    const auto* rt = Core::Subsystems::JsHookRuntime::Current();
    if (rt == nullptr) {
        return {};
    }
    return rt->removeResource(CurrentContextFallback(), id);
}

auto Handle::release() noexcept -> ResourceId {
    return std::exchange(mId, 0);
}

auto Inline::Create(const v8::Local<v8::Context>  context,
                    const v8::Local<v8::Function> targetFn,
                    DetourFn                      detour,
                    const Options&                options) -> Expected<Handle> {
    auto rt = RequireRuntime(context);
    if (!rt) {
        return Unexpected(rt.error());
    }
    Core::JsHook::DetourSpec spec{};
    spec.owner        = ResolveOwnerName(options);
    spec.priority     = options.priority;
    spec.enabled      = options.enabled;
    spec.nativeDetour = std::move(detour);
    auto id           = (*rt)->createInlineHook(context, targetFn, spec);
    if (!id) {
        return Unexpected(id.error());
    }
    return Handle(*id);
}

auto Inline::Create(const v8::Local<v8::Context> context,
                    const TargetQuery&           query,
                    DetourFn                     detour,
                    const Options&               options) -> Expected<Handle> {
    auto rt = RequireRuntime(context);
    if (!rt) {
        return Unexpected(rt.error());
    }
    Core::JsHook::DetourSpec spec{};
    spec.owner        = ResolveOwnerName(options);
    spec.priority     = options.priority;
    spec.enabled      = options.enabled;
    spec.nativeDetour = std::move(detour);
    auto id           = (*rt)->createInlineHook(context, query, spec, options.watchFutureScripts);
    if (!id) {
        return Unexpected(id.error());
    }
    return Handle(*id);
}

auto Patch::Create(const v8::Local<v8::Context>  context,
                   const v8::Local<v8::Function> targetFn,
                   const PatchBuilder&           builder,
                   const Options&                options) -> Expected<Handle> {
    auto rt = RequireRuntime(context);
    if (!rt) {
        return Unexpected(rt.error());
    }
    PatchPlan plan{};
    plan.owner   = ResolveOwnerName(options);
    plan.enabled = options.enabled;
    plan.ops     = builder.ops();
    auto id      = (*rt)->createBytecodePatch(context, targetFn, plan);
    if (!id) {
        return Unexpected(id.error());
    }
    return Handle(*id);
}

auto Patch::Create(const v8::Local<v8::Context> context,
                   const TargetQuery&           query,
                   const PatchBuilder&          builder,
                   const Options&               options) -> Expected<Handle> {
    auto rt = RequireRuntime(context);
    if (!rt) {
        return Unexpected(rt.error());
    }
    PatchPlan plan{};
    plan.owner   = ResolveOwnerName(options);
    plan.enabled = options.enabled;
    plan.ops     = builder.ops();
    auto id      = (*rt)->createBytecodePatch(context, query, plan, options.watchFutureScripts);
    if (!id) {
        return Unexpected(id.error());
    }
    return Handle(*id);
}

auto Search(const v8::Local<v8::Context> context, const TargetQuery& query) -> Expected<std::vector<FunctionIr>> {
    auto rt = RequireRuntime(context);
    if (!rt) {
        return Unexpected(rt.error());
    }
    return (*rt)->search(context, query);
}

auto Inspect(const v8::Local<v8::Context> context, const v8::Local<v8::Function> fn) -> Expected<InspectReport> {
    auto rt = RequireRuntime(context);
    if (!rt) {
        return Unexpected(rt.error());
    }
    return (*rt)->inspectFunction(context, fn);
}

auto Inspect(const v8::Local<v8::Context> context, const TargetQuery& query) -> Expected<InspectReport> {
    auto rt = RequireRuntime(context);
    if (!rt) {
        return Unexpected(rt.error());
    }
    return (*rt)->inspectQuery(context, query);
}

} // namespace CloverNT::JsHook
