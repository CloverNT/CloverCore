#include <CloverNT/Core/JsHook/ScriptCapture.hpp>
#if !defined(CloverNT_HEADLESS_MODE)
    #include <CloverNT/API/Shim/Shim.hpp>
#endif

#include <Mortis/InlineHook.hpp>

#include <algorithm>
#include <atomic>
#include <bit>
#include <mutex>
#include <optional>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#if defined(__x86_64__) || defined(_M_X64)
    #include <immintrin.h>
    #if defined(_MSC_VER)
        #include <intrin.h>
    #endif
#endif

#if defined(CloverNT_SYSTEM_WINDOWS)
    #include <Windows.h>
#else
    #include <dlfcn.h>
#endif

namespace CloverNT::Core::JsHook {

namespace {

    using Addr = v8::internal::Address;

    using CompileUnboundSig = v8::MaybeLocal<v8::UnboundScript>(v8::Isolate*,
                                                                v8::ScriptCompiler::Source*,
                                                                v8::ScriptCompiler::CompileOptions,
                                                                v8::ScriptCompiler::NoCacheReason);

    using CompileFunctionSig = v8::MaybeLocal<v8::Function>(v8::Local<v8::Context>,
                                                            v8::ScriptCompiler::Source*,
                                                            std::size_t,
                                                            v8::Local<v8::String>[],
                                                            std::size_t,
                                                            v8::Local<v8::Object>[],
                                                            v8::ScriptCompiler::CompileOptions,
                                                            v8::ScriptCompiler::NoCacheReason);

    using CompileModuleSig = v8::MaybeLocal<v8::Module>(v8::Isolate*,
                                                        v8::ScriptCompiler::Source*,
                                                        v8::ScriptCompiler::CompileOptions,
                                                        v8::ScriptCompiler::NoCacheReason);

    using CompileStreamedSig = v8::MaybeLocal<v8::Script>(v8::Local<v8::Context>,
                                                          v8::ScriptCompiler::StreamedSource*,
                                                          v8::Local<v8::String>,
                                                          const v8::ScriptOrigin&);

    using CompileModuleStreamedSig = v8::MaybeLocal<v8::Module>(v8::Local<v8::Context>,
                                                                v8::ScriptCompiler::StreamedSource*,
                                                                v8::Local<v8::String>,
                                                                const v8::ScriptOrigin&);

#if defined(CloverNT_SYSTEM_WINDOWS)
    // MSVC x64 member-function ABI for UDT returns: RCX=this, RDX=outRet, R8..=args, returns outRet in RAX.
    using ScriptRunSig = v8::MaybeLocal<v8::Value>*(v8::Script*,
                                                    v8::MaybeLocal<v8::Value>*,
                                                    v8::Local<v8::Context>,
                                                    void*);
    using BindToCurrentContextSig = v8::Local<v8::Script>*(v8::UnboundScript*, v8::Local<v8::Script>*);
#else
    using ScriptRunSig            = v8::MaybeLocal<v8::Value>(v8::Script*, v8::Local<v8::Context>, void*);
    using BindToCurrentContextSig = v8::Local<v8::Script>(v8::UnboundScript*);
#endif

    [[nodiscard]] auto ResolveCompilerSymbol(const std::string_view demangled,
                                             const char*            winMangled,
                                             const char*            nixMangled) noexcept -> void* {
#if !defined(CloverNT_HEADLESS_MODE)
        (void) winMangled;
        (void) nixMangled;
        return Shim::Resolve(demangled);
#else
        (void) demangled;
    #if defined(CloverNT_SYSTEM_WINDOWS)
        (void) nixMangled;
        if (HMODULE mod = ::GetModuleHandleW(L"libnode.dll"); mod != nullptr) {
            return reinterpret_cast<void*>(::GetProcAddress(mod, winMangled));
        }
        return nullptr;
    #else
        (void) winMangled;
        return ::dlsym(RTLD_DEFAULT, nixMangled);
    #endif
#endif
    }

    struct TrackedScriptNode {
        v8::Isolate*                         isolate{nullptr};
        std::int32_t                         scriptId{-1};
        bool                                 hadOwnerContext{false};
        v8::Global<v8::Value>                weakScript;
        std::vector<v8::Global<v8::Context>> weakOwnerContexts;
    };

    thread_local std::uint32_t tSuppressDepth = 0;

    [[nodiscard]] auto ReadWeakGlobalRaw(const v8::Global<v8::Value>& g) noexcept -> Addr {
        if (g.IsEmpty()) {
            return 0;
        }
        const auto* slot = reinterpret_cast<const Addr* const*>(&g);
        return slot != nullptr && *slot != nullptr ? **slot : 0;
    }

    [[nodiscard]] auto ReadWeakContextRaw(const v8::Global<v8::Context>& g) noexcept -> Addr {
        if (g.IsEmpty()) {
            return 0;
        }
        const auto* slot = reinterpret_cast<const Addr* const*>(&g);
        return slot != nullptr && *slot != nullptr ? **slot : 0;
    }

    [[nodiscard]] auto ReadScriptIdFast(const V8AbiLayout& abi, const Addr scriptAddr) noexcept -> std::int32_t {
        if (abi.scriptIdOffset < 0) {
            return -1;
        }
        const Addr val = abi.readTaggedMain(scriptAddr, abi.scriptIdOffset);
        return V8AbiLayout::isSmi(val) ? V8AbiLayout::smiToInt(val) : -1;
    }

#if defined(__x86_64__) || defined(_M_X64)
    [[nodiscard]] auto HasAvx2Support() noexcept -> bool {
        static const bool supported = []() noexcept -> bool {
    #if defined(_MSC_VER)
            int info[4]{};
            __cpuid(info, 0);
            if (info[0] < 7) {
                return false;
            }
            __cpuidex(info, 7, 0);
            return (info[1] & (1 << 5)) != 0;
    #else
            return __builtin_cpu_supports("avx2");
    #endif
        }();
        return supported;
    }

    #if defined(__clang__) || defined(__GNUC__)
    __attribute__((target("avx2")))
    #endif
    auto CollectSfisAvx2(const std::uint32_t* rawElems,
                         const std::int32_t   len,
                         const Addr           cageBase,
                         const std::uint32_t  sfiMapRaw,
                         std::vector<Addr>&   out) noexcept -> std::int32_t {
        const __m256i vCleared = _mm256_set1_epi32(static_cast<int>(V8AbiLayout::kClearedWeakHeapObjectLower32));
        std::int32_t  i        = 0;
        for (; i + 8 <= len; i += 8) {
            const __m256i v       = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(rawElems + i));
            const __m256i tags    = _mm256_slli_epi32(v, 31);
            const __m256i cleared = _mm256_cmpeq_epi32(v, vCleared);
            const __m256i valid   = _mm256_andnot_si256(cleared, tags);
            auto          mask    = static_cast<std::uint32_t>(_mm256_movemask_ps(_mm256_castsi256_ps(valid)));
            while (mask != 0) {
                const auto bit  = static_cast<std::int32_t>(std::countr_zero(mask));
                mask &= mask - 1;
                const Addr elem = cageBase + static_cast<Addr>(rawElems[i + bit] & ~2u);
                if (V8AbiLayout::readRaw<std::uint32_t>(elem, v8::internal::Internals::kHeapObjectMapOffset) ==
                    sfiMapRaw) {
                    out.push_back(elem);
                }
            }
        }
        return i;
    }
#endif

    struct IsolateCaptureState {
        v8::Isolate*                                    isolate{nullptr};
        const V8AbiLayout*                              abi{nullptr};
        ScriptCapture::ScriptCompiledCallback           onCompiled;
        std::mutex                                      scriptsMutex;
        std::vector<std::unique_ptr<TrackedScriptNode>> scripts;
        std::unordered_map<std::int32_t, TrackedScriptNode*> byScriptId;
        std::atomic<std::uint32_t>                      reentrancyDepth{0};
    };

    struct GlobalCaptureHub {
        std::mutex                                                             mutex;
        std::unordered_map<v8::Isolate*, std::shared_ptr<IsolateCaptureState>> isolates;
    };

    auto Hub() -> GlobalCaptureHub& {
        static GlobalCaptureHub hub{};
        return hub;
    }

    struct ThreadIsolateCache {
        v8::Isolate*                       isolate{nullptr};
        std::weak_ptr<IsolateCaptureState> state;
    };
    thread_local ThreadIsolateCache tIsoCache{};

    [[nodiscard]] auto LookupState(v8::Isolate* isolate) -> std::shared_ptr<IsolateCaptureState> {
        if (isolate == nullptr) {
            return nullptr;
        }
        if (tIsoCache.isolate == isolate) {
            if (auto locked = tIsoCache.state.lock()) {
                return locked;
            }
        }
        auto& [mutex, isolates] = Hub();
        std::lock_guard lock(mutex);
        if (const auto it = isolates.find(isolate); it != isolates.end()) {
            tIsoCache.isolate = isolate;
            tIsoCache.state   = it->second;
            return it->second;
        }
        return nullptr;
    }

    void PruneDeadScriptsLocked(IsolateCaptureState& state) {
        std::erase_if(state.scripts, [&](const std::unique_ptr<TrackedScriptNode>& n) {
            if (!n || n->weakScript.IsEmpty()) {
                if (n && n->scriptId >= 0) {
                    if (const auto it = state.byScriptId.find(n->scriptId);
                        it != state.byScriptId.end() && it->second == n.get()) {
                        state.byScriptId.erase(it);
                    }
                }
                return true;
            }
            return false;
        });
    }

    void
    RecordAndNotifyScript(v8::Isolate* isolate, const Addr scriptAddr, const v8::Local<v8::Context> explicitCtx = {}) {
        if (tSuppressDepth > 0 || isolate == nullptr || !V8AbiLayout::isHeapObject(scriptAddr)) {
            return;
        }
        const auto state = LookupState(isolate);
        if (!state || state->abi == nullptr || state->reentrancyDepth.load(std::memory_order_acquire) > 0) {
            return;
        }
        if (state->abi->instanceTypeScript != 0 &&
            state->abi->readInstanceTypeFast(scriptAddr) != state->abi->instanceTypeScript) {
            return;
        }

        const std::int32_t scriptId = ReadScriptIdFast(*state->abi, scriptAddr);
        const v8::HandleScope scope(isolate);
        const auto            ownerCtx     = !explicitCtx.IsEmpty() ? explicitCtx : isolate->GetCurrentContext();
        const Addr            rawOwnerCtx  = ownerCtx.IsEmpty() ? 0 : V8AbiLayout::unwrapData(ownerCtx);
        bool                  shouldNotify = false;
        {
            std::lock_guard    lock(state->scriptsMutex);
            TrackedScriptNode* existingNode = nullptr;
            if (scriptId >= 0) {
                if (const auto it = state->byScriptId.find(scriptId); it != state->byScriptId.end()) {
                    if (it->second != nullptr && !it->second->weakScript.IsEmpty() &&
                        ReadWeakGlobalRaw(it->second->weakScript) == scriptAddr) {
                        existingNode = it->second;
                    } else {
                        state->byScriptId.erase(it);
                    }
                }
            }
            if (existingNode == nullptr && scriptId < 0) {
                std::size_t deadFound = 0;
                for (const auto& n: state->scripts) {
                    if (!n || n->weakScript.IsEmpty()) {
                        ++deadFound;
                        continue;
                    }
                    if (ReadWeakGlobalRaw(n->weakScript) == scriptAddr) {
                        existingNode = n.get();
                        break;
                    }
                }
                if (existingNode == nullptr && deadFound >= 64) {
                    PruneDeadScriptsLocked(*state);
                }
            }

            if (existingNode != nullptr) {
                if (rawOwnerCtx != 0) {
                    bool hasCtx   = false;
                    bool hasDead  = false;
                    for (const auto& g: existingNode->weakOwnerContexts) {
                        if (g.IsEmpty()) {
                            hasDead = true;
                            continue;
                        }
                        if (ReadWeakContextRaw(g) == rawOwnerCtx) {
                            hasCtx = true;
                            break;
                        }
                    }
                    if (hasDead) {
                        std::erase_if(existingNode->weakOwnerContexts,
                                      [](const v8::Global<v8::Context>& g) { return g.IsEmpty(); });
                    }
                    if (!hasCtx) {
                        auto& slot = existingNode->weakOwnerContexts.emplace_back(isolate, ownerCtx);
                        slot.SetWeak();
                        existingNode->hadOwnerContext = true;
                        shouldNotify                  = true;
                    }
                }
            } else {
                if (state->scripts.size() >= 128 && state->scripts.size() > state->byScriptId.size() + 64) {
                    PruneDeadScriptsLocked(*state);
                }
                if (const auto wrapped = V8AbiLayout::wrapAddress(isolate, scriptAddr); !wrapped.IsEmpty()) {
                    auto node      = std::make_unique<TrackedScriptNode>();
                    node->isolate  = isolate;
                    node->scriptId = scriptId;
                    node->weakScript.Reset(isolate, wrapped);
                    node->weakScript.SetWeak();
                    if (!ownerCtx.IsEmpty()) {
                        auto& slot = node->weakOwnerContexts.emplace_back(isolate, ownerCtx);
                        slot.SetWeak();
                        node->hadOwnerContext = true;
                    }
                    auto* rawPtr = node.get();
                    state->scripts.push_back(std::move(node));
                    if (scriptId >= 0) {
                        state->byScriptId[scriptId] = rawPtr;
                    }
                    shouldNotify = true;
                }
            }
        }

        if (shouldNotify && state->onCompiled) {
            state->reentrancyDepth.fetch_add(1, std::memory_order_acq_rel);
            struct DepthGuard {
                std::atomic<std::uint32_t>* d;
                ~DepthGuard() {
                    d->fetch_sub(1, std::memory_order_release);
                }
            } guard{&state->reentrancyDepth};
            state->onCompiled(isolate, scriptAddr, ownerCtx);
        }
    }

    auto ExtractScriptFromData(const V8AbiLayout& abi, const v8::Local<v8::Data> data) noexcept -> Addr {
        if (data.IsEmpty()) {
            return 0;
        }
        const Addr obj = V8AbiLayout::unwrapData(data);
        if (!V8AbiLayout::isHeapObject(obj)) {
            return 0;
        }
        const auto itype = abi.readInstanceTypeFast(obj);
        if (itype == abi.instanceTypeSfi) {
            return abi.readSfiScript(obj);
        }
        return itype == abi.instanceTypeScript ? obj : 0;
    }

    auto DetourCompileUnbound(const Mortis::OriginalFunction<CompileUnboundSig>& orig,
                              v8::Isolate*                                       isolate,
                              v8::ScriptCompiler::Source*                        source,
                              const v8::ScriptCompiler::CompileOptions           options,
                              const v8::ScriptCompiler::NoCacheReason            noCacheReason)
            -> v8::MaybeLocal<v8::UnboundScript> {
        const auto                   result = orig(isolate, source, options, noCacheReason);
        v8::Local<v8::UnboundScript> unbound;
        if (isolate != nullptr && result.ToLocal(&unbound)) {
            if (const auto state = LookupState(isolate); state && state->abi != nullptr) {
                if (const Addr scriptAddr = ExtractScriptFromData(*state->abi, unbound); scriptAddr != 0) {
                    RecordAndNotifyScript(isolate, scriptAddr);
                }
            }
        }
        return result;
    }

    auto DetourCompileModule(const Mortis::OriginalFunction<CompileModuleSig>& orig,
                             v8::Isolate*                                      isolate,
                             v8::ScriptCompiler::Source*                       source,
                             const v8::ScriptCompiler::CompileOptions          options,
                             const v8::ScriptCompiler::NoCacheReason noCacheReason) -> v8::MaybeLocal<v8::Module> {
        const auto            result = orig(isolate, source, options, noCacheReason);
        v8::Local<v8::Module> mod;
        if (isolate != nullptr && result.ToLocal(&mod)) {
            if (const auto state = LookupState(isolate); state && state->abi != nullptr) {
                if (const Addr scriptAddr = ExtractScriptFromData(*state->abi, mod->GetUnboundModuleScript());
                    scriptAddr != 0) {
                    RecordAndNotifyScript(isolate, scriptAddr);
                }
            }
        }
        return result;
    }

    auto DetourCompileStreamed(const Mortis::OriginalFunction<CompileStreamedSig>& orig,
                               const v8::Local<v8::Context>                        context,
                               v8::ScriptCompiler::StreamedSource*                 source,
                               const v8::Local<v8::String>                         fullSourceString,
                               const v8::ScriptOrigin& origin) -> v8::MaybeLocal<v8::Script> {
        const auto            result = orig(context, source, fullSourceString, origin);
        v8::Local<v8::Script> script;
        if (!context.IsEmpty() && result.ToLocal(&script)) {
            v8::Isolate* isolate = v8::Isolate::GetCurrent();
            if (const auto state = LookupState(isolate); state && state->abi != nullptr) {
                if (const Addr scriptAddr = ExtractScriptFromData(*state->abi, script->GetUnboundScript());
                    scriptAddr != 0) {
                    RecordAndNotifyScript(isolate, scriptAddr, context);
                }
            }
        }
        return result;
    }

    auto DetourCompileModuleStreamed(const Mortis::OriginalFunction<CompileModuleStreamedSig>& orig,
                                     const v8::Local<v8::Context>                              context,
                                     v8::ScriptCompiler::StreamedSource*                       source,
                                     const v8::Local<v8::String>                               fullSourceString,
                                     const v8::ScriptOrigin& origin) -> v8::MaybeLocal<v8::Module> {
        const auto            result = orig(context, source, fullSourceString, origin);
        v8::Local<v8::Module> mod;
        if (!context.IsEmpty() && result.ToLocal(&mod)) {
            v8::Isolate* isolate = v8::Isolate::GetCurrent();
            if (const auto state = LookupState(isolate); state && state->abi != nullptr) {
                if (const Addr scriptAddr = ExtractScriptFromData(*state->abi, mod->GetUnboundModuleScript());
                    scriptAddr != 0) {
                    RecordAndNotifyScript(isolate, scriptAddr, context);
                }
            }
        }
        return result;
    }

    auto DetourCompileFunction(const Mortis::OriginalFunction<CompileFunctionSig>& orig,
                               const v8::Local<v8::Context>                        context,
                               v8::ScriptCompiler::Source*                         source,
                               const std::size_t                                   argCount,
                               v8::Local<v8::String>                               args[],
                               const std::size_t                                   extCount,
                               v8::Local<v8::Object>                               exts[],
                               const v8::ScriptCompiler::CompileOptions            options,
                               const v8::ScriptCompiler::NoCacheReason noCacheReason) -> v8::MaybeLocal<v8::Function> {
        const auto              result = orig(context, source, argCount, args, extCount, exts, options, noCacheReason);
        v8::Local<v8::Function> fn;
        if (!context.IsEmpty() && result.ToLocal(&fn)) {
            v8::Isolate* isolate = v8::Isolate::GetCurrent();
            if (const auto state = LookupState(isolate); state && state->abi != nullptr) {
                const Addr sfi = state->abi->readJsFunctionSfi(V8AbiLayout::unwrapLocal(fn));
                if (const Addr scriptAddr = state->abi->readSfiScript(sfi); scriptAddr != 0) {
                    RecordAndNotifyScript(isolate, scriptAddr, context);
                }
            }
        }
        return result;
    }

#if defined(CloverNT_SYSTEM_WINDOWS)
    auto DetourScriptRun(const Mortis::OriginalFunction<ScriptRunSig>& orig,
                         v8::Script*                                   self,
                         v8::MaybeLocal<v8::Value>*                    outRet,
                         const v8::Local<v8::Context>                  context,
                         void*                                         hostDefinedOptions) -> v8::MaybeLocal<v8::Value>* {
        if (tSuppressDepth == 0 && self != nullptr && !context.IsEmpty()) {
            if (v8::Isolate* isolate = v8::Isolate::GetCurrent(); isolate != nullptr) {
                if (const auto state = LookupState(isolate); state && state->abi != nullptr) {
                    const v8::HandleScope hs(isolate);
                    if (const Addr scriptAddr = ExtractScriptFromData(*state->abi, self->GetUnboundScript());
                        scriptAddr != 0) {
                        RecordAndNotifyScript(isolate, scriptAddr, context);
                    }
                }
            }
        }
        return orig(self, outRet, context, hostDefinedOptions);
    }

    auto DetourBindToCurrentContext(const Mortis::OriginalFunction<BindToCurrentContextSig>& orig,
                                    v8::UnboundScript*                                       self,
                                    v8::Local<v8::Script>* outRet) -> v8::Local<v8::Script>* {
        auto* const res = orig(self, outRet);
        if (tSuppressDepth == 0 && res != nullptr && !res->IsEmpty()) {
            if (v8::Isolate* isolate = v8::Isolate::GetCurrent(); isolate != nullptr) {
                if (const auto state = LookupState(isolate); state && state->abi != nullptr) {
                    const v8::HandleScope hs(isolate);
                    if (const Addr scriptAddr = ExtractScriptFromData(*state->abi, (*res)->GetUnboundScript());
                        scriptAddr != 0) {
                        RecordAndNotifyScript(isolate, scriptAddr);
                    }
                }
            }
        }
        return res;
    }
#else
    auto DetourScriptRun(const Mortis::OriginalFunction<ScriptRunSig>& orig,
                         v8::Script*                                   self,
                         const v8::Local<v8::Context>                  context,
                         void*                                         hostDefinedOptions) -> v8::MaybeLocal<v8::Value> {
        if (tSuppressDepth == 0 && self != nullptr && !context.IsEmpty()) {
            if (v8::Isolate* isolate = v8::Isolate::GetCurrent(); isolate != nullptr) {
                if (const auto state = LookupState(isolate); state && state->abi != nullptr) {
                    const v8::HandleScope hs(isolate);
                    if (const Addr scriptAddr = ExtractScriptFromData(*state->abi, self->GetUnboundScript());
                        scriptAddr != 0) {
                        RecordAndNotifyScript(isolate, scriptAddr, context);
                    }
                }
            }
        }
        return orig(self, context, hostDefinedOptions);
    }

    auto DetourBindToCurrentContext(const Mortis::OriginalFunction<BindToCurrentContextSig>& orig,
                                    v8::UnboundScript*                                       self)
            -> v8::Local<v8::Script> {
        const auto res = orig(self);
        if (tSuppressDepth == 0 && !res.IsEmpty()) {
            if (v8::Isolate* isolate = v8::Isolate::GetCurrent(); isolate != nullptr) {
                if (const auto state = LookupState(isolate); state && state->abi != nullptr) {
                    const v8::HandleScope hs(isolate);
                    if (const Addr scriptAddr = ExtractScriptFromData(*state->abi, res->GetUnboundScript());
                        scriptAddr != 0) {
                        RecordAndNotifyScript(isolate, scriptAddr);
                    }
                }
            }
        }
        return res;
    }
#endif

} // namespace

struct ScriptCapture::Impl {
    std::mutex                                                        mutex;
    std::optional<Mortis::InlineHookHandle<CompileUnboundSig>>        unboundHook;
    std::optional<Mortis::InlineHookHandle<CompileFunctionSig>>       functionHook;
    std::optional<Mortis::InlineHookHandle<CompileModuleSig>>         moduleHook;
    std::optional<Mortis::InlineHookHandle<CompileStreamedSig>>       streamedHook;
    std::optional<Mortis::InlineHookHandle<CompileModuleStreamedSig>> streamedModuleHook;
    std::optional<Mortis::InlineHookHandle<ScriptRunSig>>             scriptRunHook;
    std::optional<Mortis::InlineHookHandle<BindToCurrentContextSig>>  bindContextHook;
    std::vector<v8::Isolate*>                                         attachedIsolates;
    bool                                                              hooked{false};
};

ScriptCapture::SuppressScope::SuppressScope() noexcept {
    ++tSuppressDepth;
}

ScriptCapture::SuppressScope::~SuppressScope() noexcept {
    if (tSuppressDepth > 0) {
        --tSuppressDepth;
    }
}

ScriptCapture::ScriptCapture() = default;

ScriptCapture::~ScriptCapture() {
    uninstallCompilerHooks();
    if (mImpl) {
        std::vector<v8::Isolate*> toDetach;
        {
            std::lock_guard lock(mImpl->mutex);
            toDetach.swap(mImpl->attachedIsolates);
        }
        for (v8::Isolate* iso: toDetach) {
            detachIsolate(iso);
        }
    }
}

auto ScriptCapture::installCompilerHooks() -> Expected<void> {
    if (!mImpl) {
        mImpl = std::make_unique<Impl>();
    }
    std::lock_guard lock(mImpl->mutex);
    if (mImpl->hooked) {
        return {};
    }

    auto tryHook = []<typename Sig>(std::optional<Mortis::InlineHookHandle<Sig>>& slot,
                                    const std::string_view                        demangled,
                                    const char*                                   winMangled,
                                    const char*                                   nixMangled,
                                    auto                                          detour) -> bool {
        if (void* fn = ResolveCompilerSymbol(demangled, winMangled, nixMangled); fn != nullptr) {
            if (auto h = Mortis::InlineHook::Create<Sig>(reinterpret_cast<Mortis::Address>(fn), detour)) {
                slot.emplace(std::move(*h));
                return true;
            }
        }
        return false;
    };

    bool any = false;
    any |= tryHook(mImpl->unboundHook,
                   "v8::ScriptCompiler::CompileUnboundInternal(v8::Isolate*, v8::ScriptCompiler::Source*, "
                   "v8::ScriptCompiler::CompileOptions, v8::ScriptCompiler::NoCacheReason)",
                   "?CompileUnboundInternal@ScriptCompiler@v8@@CA?AV?$MaybeLocal@VUnboundScript@v8@@@2@"
                   "PEAVIsolate@2@PEAVSource@12@W4CompileOptions@12@W4NoCacheReason@12@@Z",
                   "_ZN2v814ScriptCompiler22CompileUnboundInternalEPNS_7IsolateEPNS0_6SourceENS0_14CompileOptionsENS0_"
                   "13NoCacheReasonE",
                   &DetourCompileUnbound);
    any |= tryHook(
            mImpl->functionHook,
            "v8::ScriptCompiler::CompileFunction(v8::Local<v8::Context>, v8::ScriptCompiler::Source*, size_t, "
            "v8::Local<v8::String>*, size_t, v8::Local<v8::Object>*, v8::ScriptCompiler::CompileOptions, "
            "v8::ScriptCompiler::NoCacheReason)",
            "?CompileFunction@ScriptCompiler@v8@@SA?AV?$MaybeLocal@VFunction@v8@@@2@V?$Local@VContext@v8@@@2@"
            "PEAVSource@12@_KQEAV?$Local@VString@v8@@@2@2QEAV?$Local@VObject@v8@@@2@W4CompileOptions@12@"
            "W4NoCacheReason@12@@Z",
            "_ZN2v814ScriptCompiler15CompileFunctionENS_5LocalINS_7ContextEEEPNS0_6SourceEmPNS1_INS_6StringEEEmPNS1_"
            "INS_6ObjectEEENS0_14CompileOptionsENS0_13NoCacheReasonE",
            &DetourCompileFunction);
    any |= tryHook(mImpl->moduleHook,
                   "v8::ScriptCompiler::CompileModule(v8::Isolate*, v8::ScriptCompiler::Source*, "
                   "v8::ScriptCompiler::CompileOptions, v8::ScriptCompiler::NoCacheReason)",
                   "?CompileModule@ScriptCompiler@v8@@SA?AV?$MaybeLocal@VModule@v8@@@2@"
                   "PEAVIsolate@2@PEAVSource@12@W4CompileOptions@12@W4NoCacheReason@12@@Z",
                   "_ZN2v814ScriptCompiler13CompileModuleEPNS_7IsolateEPNS0_6SourceENS0_14CompileOptionsENS0_"
                   "13NoCacheReasonE",
                   &DetourCompileModule);
    any |= tryHook(
            mImpl->streamedHook,
            "v8::ScriptCompiler::Compile(v8::Local<v8::Context>, v8::ScriptCompiler::StreamedSource*, "
            "v8::Local<v8::String>, v8::ScriptOrigin const&)",
            "?Compile@ScriptCompiler@v8@@SA?AV?$MaybeLocal@VScript@v8@@@2@V?$Local@VContext@v8@@@2@"
            "PEAVStreamedSource@12@V?$Local@VString@v8@@@2@AEBVScriptOrigin@2@@Z",
            "_ZN2v814ScriptCompiler7CompileENS_5LocalINS_7ContextEEEPNS0_14StreamedSourceENS1_INS_6StringEEERKNS_"
            "12ScriptOriginE",
            &DetourCompileStreamed);
    any |= tryHook(
            mImpl->streamedModuleHook,
            "v8::ScriptCompiler::CompileModule(v8::Local<v8::Context>, v8::ScriptCompiler::StreamedSource*, "
            "v8::Local<v8::String>, v8::ScriptOrigin const&)",
            "?CompileModule@ScriptCompiler@v8@@SA?AV?$MaybeLocal@VModule@v8@@@2@V?$Local@VContext@v8@@@2@"
            "PEAVStreamedSource@12@V?$Local@VString@v8@@@2@AEBVScriptOrigin@2@@Z",
            "_ZN2v814ScriptCompiler13CompileModuleENS_5LocalINS_7ContextEEEPNS0_14StreamedSourceENS1_INS_6StringEEE"
            "RKNS_12ScriptOriginE",
            &DetourCompileModuleStreamed);
    any |= tryHook(mImpl->scriptRunHook,
                   "v8::Script::Run(v8::Local<v8::Context>, v8::Local<v8::Data>)",
                   "?Run@Script@v8@@QEAA?AV?$MaybeLocal@VValue@v8@@@2@V?$Local@VContext@v8@@@2@V?$Local@VData@v8@@@2@@Z",
                   "_ZN2v86Script3RunENS_5LocalINS_7ContextEEENS1_INS_4DataEEE",
                   &DetourScriptRun);
    any |= tryHook(mImpl->bindContextHook,
                   "v8::UnboundScript::BindToCurrentContext()",
                   "?BindToCurrentContext@UnboundScript@v8@@QEAA?AV?$Local@VScript@v8@@@2@XZ",
                   "_ZN2v813UnboundScript20BindToCurrentContextEv",
                   &DetourBindToCurrentContext);

    mImpl->hooked = any;
    if (!any) {
        return Unexpected(Error{
                .category = ErrorCategory::System,
                .code     = static_cast<std::int32_t>(CommonErrorCode::NotFound),
                .message  = "ScriptCapture: failed to hook v8::ScriptCompiler entrypoints",
        });
    }
    return {};
}

void ScriptCapture::uninstallCompilerHooks() const noexcept {
    if (!mImpl) {
        return;
    }
    std::lock_guard lock(mImpl->mutex);
    mImpl->unboundHook.reset();
    mImpl->functionHook.reset();
    mImpl->moduleHook.reset();
    mImpl->streamedHook.reset();
    mImpl->streamedModuleHook.reset();
    mImpl->scriptRunHook.reset();
    mImpl->bindContextHook.reset();
    mImpl->hooked = false;
}

bool ScriptCapture::isCompilerHooked() const noexcept {
    return mImpl && mImpl->hooked;
}

void ScriptCapture::attachIsolate(v8::Isolate* isolate, const V8AbiLayout* abi, ScriptCompiledCallback onCompiled) {
    if (isolate == nullptr || abi == nullptr) {
        return;
    }
    if (!mImpl) {
        mImpl = std::make_unique<Impl>();
    }
    auto state        = std::make_shared<IsolateCaptureState>();
    state->isolate    = isolate;
    state->abi        = abi;
    state->onCompiled = std::move(onCompiled);

    {
        auto& [mutex, isolates] = Hub();
        std::lock_guard lock(mutex);
        isolates.insert_or_assign(isolate, std::move(state));
    }
    {
        std::lock_guard lock(mImpl->mutex);
        if (std::ranges::find(mImpl->attachedIsolates, isolate) == mImpl->attachedIsolates.end()) {
            mImpl->attachedIsolates.push_back(isolate);
        }
    }
}

void ScriptCapture::detachIsolate(v8::Isolate* isolate) noexcept {
    if (isolate == nullptr) {
        return;
    }
    std::shared_ptr<IsolateCaptureState> removed;
    {
        auto& [mutex, isolates] = Hub();
        std::lock_guard lock(mutex);
        if (const auto it = isolates.find(isolate); it != isolates.end()) {
            removed = std::move(it->second);
            isolates.erase(it);
        }
    }
    if (removed) {
        std::lock_guard lock(removed->scriptsMutex);
        removed->byScriptId.clear();
        for (auto& node: removed->scripts) {
            if (node) {
                node->weakScript.Reset();
                for (auto& g: node->weakOwnerContexts) {
                    g.Reset();
                }
                node->weakOwnerContexts.clear();
            }
        }
        removed->scripts.clear();
    }
    if (tIsoCache.isolate == isolate) {
        tIsoCache.isolate = nullptr;
        tIsoCache.state.reset();
    }
}

void ScriptCapture::trackScript(v8::Isolate*                 isolate,
                                const Addr                   scriptAddr,
                                const v8::Local<v8::Context> ownerContext) {
    RecordAndNotifyScript(isolate, scriptAddr, ownerContext);
}

void ScriptCapture::trackFunction(v8::Isolate*                  isolate,
                                  const v8::Local<v8::Function> fn,
                                  const v8::Local<v8::Context>  ownerContext) {
    if (isolate == nullptr || fn.IsEmpty()) {
        return;
    }
    const auto state = LookupState(isolate);
    if (!state || state->abi == nullptr) {
        return;
    }
    const Addr sfi = state->abi->readJsFunctionSfi(V8AbiLayout::unwrapLocal(fn));
    if (const Addr scriptAddr = state->abi->readSfiScript(sfi); scriptAddr != 0) {
        RecordAndNotifyScript(isolate, scriptAddr, ownerContext);
    }
}

void ScriptCapture::trackUnboundScript(v8::Isolate*                       isolate,
                                       const v8::Local<v8::UnboundScript> unbound,
                                       const v8::Local<v8::Context>       ownerContext) {
    if (isolate == nullptr || unbound.IsEmpty()) {
        return;
    }
    const auto state = LookupState(isolate);
    if (!state || state->abi == nullptr) {
        return;
    }
    if (const Addr scriptAddr = ExtractScriptFromData(*state->abi, unbound); scriptAddr != 0) {
        RecordAndNotifyScript(isolate, scriptAddr, ownerContext);
    }
}

auto ScriptCapture::snapshotLiveScripts(v8::Isolate* isolate, const v8::Local<v8::Context> filterContext)
        -> std::vector<Addr> {
    std::vector<Addr> out;
    const auto        state = LookupState(isolate);
    if (!state) {
        return out;
    }
    const Addr      rawFilterCtx = filterContext.IsEmpty() ? 0 : V8AbiLayout::unwrapData(filterContext);
    std::lock_guard lock(state->scriptsMutex);
    PruneDeadScriptsLocked(*state);
    out.reserve(state->scripts.size());
    for (const auto& node: state->scripts) {
        if (rawFilterCtx != 0 && node->hadOwnerContext) {
            bool belongsToFilter = false;
            bool hasDead         = false;
            for (const auto& g: node->weakOwnerContexts) {
                if (g.IsEmpty()) {
                    hasDead = true;
                    continue;
                }
                if (ReadWeakContextRaw(g) == rawFilterCtx) {
                    belongsToFilter = true;
                    break;
                }
            }
            if (hasDead) {
                std::erase_if(node->weakOwnerContexts, [](const v8::Global<v8::Context>& g) { return g.IsEmpty(); });
            }
            if (!belongsToFilter) {
                continue;
            }
        }
        if (const Addr addr = ReadWeakGlobalRaw(node->weakScript); V8AbiLayout::isHeapObject(addr)) {
            out.push_back(addr);
        }
    }
    return out;
}

auto ScriptCapture::collectAllSfis(v8::Isolate*                 isolate,
                                   const V8AbiLayout&           abi,
                                   const v8::Local<v8::Context> filterContext) -> std::vector<Addr> {
    std::vector<Addr>        out;
    std::unordered_set<Addr> seen;
    for (const Addr scriptAddr: snapshotLiveScripts(isolate, filterContext)) {
        for (const Addr sfi: collectSfisFromScript(abi, scriptAddr)) {
            if (seen.insert(sfi).second) {
                out.push_back(sfi);
            }
        }
    }
    return out;
}

void ScriptCapture::collectSfisFromScriptInto(const V8AbiLayout& abi,
                                              const Addr         scriptAddr,
                                              std::vector<Addr>& out) noexcept {
    out.clear();
    if (!abi.valid || !V8AbiLayout::isHeapObject(scriptAddr)) {
        return;
    }
    if (abi.instanceTypeScript != 0 && abi.readInstanceTypeFast(scriptAddr) != abi.instanceTypeScript) {
        return;
    }
    const Addr infos = abi.readScriptInfos(scriptAddr);
    if (!V8AbiLayout::isHeapObject(infos)) {
        return;
    }
    const auto infosType = abi.readInstanceTypeFast(infos);
    if (infosType == V8AbiLayout::kInvalidInstanceType) {
        return;
    }
    if (abi.instanceTypeWeakFixedArray != 0 && infosType != abi.instanceTypeWeakFixedArray) {
        return;
    }
    const std::int32_t len = abi.readFixedArrayLength(infos);
    if (len <= 0 || len > 500'000) {
        return;
    }
    if (out.capacity() < static_cast<std::size_t>(std::min<std::int32_t>(len, 4096))) {
        out.reserve(static_cast<std::size_t>(std::min<std::int32_t>(len, 4096)));
    }
    const auto expectedSfiType = abi.instanceTypeSfi;
    if (abi.pointerCompression) {
        const auto*         rawElems  = static_cast<const std::uint32_t*>(abi.readFixedArrayData(infos));
        const Addr          cageBase  = abi.mainCageBase;
        const std::uint32_t sfiMapRaw = abi.sfiMapWord;
        if (sfiMapRaw != 0) {
            std::int32_t i = 0;
#if defined(__x86_64__) || defined(_M_X64)
            if (HasAvx2Support()) {
                i = CollectSfisAvx2(rawElems, len, cageBase, sfiMapRaw, out);
            }
#endif
            for (; i < len; ++i) {
                const std::uint32_t raw = rawElems[i];
                if ((raw & 1u) == 0u || raw == V8AbiLayout::kClearedWeakHeapObjectLower32) {
                    continue;
                }
                const Addr elem = cageBase + static_cast<Addr>(raw & ~2u);
                if (V8AbiLayout::readRaw<std::uint32_t>(elem, v8::internal::Internals::kHeapObjectMapOffset) ==
                    sfiMapRaw) {
                    out.push_back(elem);
                }
            }
        } else {
            for (std::int32_t i = 0; i < len; ++i) {
                const std::uint32_t raw = rawElems[i];
                if ((raw & 1u) == 0u || raw == V8AbiLayout::kClearedWeakHeapObjectLower32) {
                    continue;
                }
                const Addr elem = cageBase + static_cast<Addr>(raw & ~2u);
                if (abi.readInstanceTypeFast(elem) == expectedSfiType) {
                    out.push_back(elem);
                }
            }
        }
    } else {
        for (std::int32_t i = 0; i < len; ++i) {
            if (const Addr elem = V8AbiLayout::clearWeak(abi.readFixedArrayElement(infos, i));
                V8AbiLayout::isHeapObject(elem) && abi.readInstanceTypeFast(elem) == expectedSfiType) {
                out.push_back(elem);
            }
        }
    }
}

auto ScriptCapture::collectSfisFromScript(const V8AbiLayout& abi, const Addr scriptAddr) -> std::vector<Addr> {
    std::vector<Addr> out;
    collectSfisFromScriptInto(abi, scriptAddr, out);
    return out;
}

} // namespace CloverNT::Core::JsHook
