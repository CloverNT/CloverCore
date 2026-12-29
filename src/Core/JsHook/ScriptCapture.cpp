#include <CloverNT/Core/JsHook/ScriptCapture.hpp>
#if !defined(CloverNT_HEADLESS_MODE)
    #include <CloverNT/API/Shim/Shim.hpp>
#endif

#include <Mortis/InlineHook.hpp>

#include <algorithm>
#include <atomic>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <optional>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#if defined(__x86_64__) || defined(_M_X64)
    #include <immintrin.h>
#endif

namespace CloverNT::Core::JsHook {

namespace {

    using Addr = v8::internal::Address;

    using CompileScriptDirectSig = v8::MaybeLocal<v8::Script>(v8::Local<v8::Context>,
                                                              v8::Local<v8::String>,
                                                              v8::ScriptOrigin*);

    using CompileScriptSig = v8::MaybeLocal<v8::Script>(v8::Local<v8::Context>,
                                                        v8::ScriptCompiler::Source*,
                                                        v8::ScriptCompiler::CompileOptions,
                                                        v8::ScriptCompiler::NoCacheReason);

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
    using ScriptRunSig            = v8::MaybeLocal<v8::Value>*(v8::Script*,
                                                               v8::MaybeLocal<v8::Value>*,
                                                               v8::Local<v8::Context>,
                                                               v8::Local<v8::Data>);
    using BindToCurrentContextSig = v8::Local<v8::Script>*(v8::UnboundScript*, v8::Local<v8::Script>*);
#else
    using ScriptRunSig            = v8::MaybeLocal<v8::Value>(v8::Script*, v8::Local<v8::Context>, v8::Local<v8::Data>);
    using BindToCurrentContextSig = v8::Local<v8::Script>(v8::UnboundScript*);
#endif

#if defined(CloverNT_HEADLESS_MODE)
    template <class R, class C, class... Args>
    [[nodiscard]] auto MemberFnAddress(R (C::*pmf)(Args...)) noexcept -> void* {
    #if defined(CloverNT_SYSTEM_WINDOWS)
        static_assert(sizeof(pmf) == sizeof(void*));
        void* addr = nullptr;
        std::memcpy(&addr, &pmf, sizeof(addr));
        return addr;
    #else
        struct ItaniumPmf {
            std::uintptr_t ptr;
            std::ptrdiff_t adj;
        };
        static_assert(sizeof(pmf) == sizeof(ItaniumPmf));
        ItaniumPmf raw{};
        std::memcpy(&raw, &pmf, sizeof(raw));
        return (raw.ptr & 1u) == 0 ? reinterpret_cast<void*>(raw.ptr) : nullptr;
    #endif
    }
#endif

    [[nodiscard]] auto ResolveCompilerSymbol([[maybe_unused]] const std::string_view demangled,
                                             [[maybe_unused]] void* const            directAddr) noexcept -> void* {
#if !defined(CloverNT_HEADLESS_MODE)
        return Shim::Resolve(demangled);
#else
        return directAddr;
#endif
    }

    struct TrackedScriptNode {
        std::int32_t                         scriptId{-1};
        bool                                 hadOwnerContext{false};
        v8::Global<v8::Value>                weakScript;
        std::vector<v8::Global<v8::Context>> weakOwnerContexts;
    };

    thread_local std::uint32_t tSuppressDepth = 0;

#if defined(__x86_64__) || defined(_M_X64)
    #if defined(__clang__) || defined(__GNUC__)
    __attribute__((target("avx2")))
    #endif
    auto CollectSfisAvx2(const std::uint32_t* rawElems,
                         const std::int32_t   len,
                         const Addr           cageBase,
                         const std::uint32_t  sfiMapRaw,
                         std::vector<Addr>&   out) -> std::int32_t {
        const __m256i vCleared = _mm256_set1_epi32(V8AbiLayout::kClearedWeakHeapObjectLower32);
        std::int32_t  i        = 0;
        for (; i + 8 <= len; i += 8) {
            const __m256i v       = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(rawElems + i));
            const __m256i tags    = _mm256_slli_epi32(v, 31);
            const __m256i cleared = _mm256_cmpeq_epi32(v, vCleared);
            const __m256i valid   = _mm256_andnot_si256(cleared, tags);
            auto          mask    = static_cast<std::uint32_t>(_mm256_movemask_ps(_mm256_castsi256_ps(valid)));
            while (mask != 0) {
                const auto bit = std::countr_zero(mask);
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
        v8::Isolate*                                         isolate{nullptr};
        const V8AbiLayout*                                   abi{nullptr};
        ScriptCapture::ScriptCompiledCallback                onCompiled;
        std::atomic<bool>                                    active{true};
        std::mutex                                           scriptsMutex;
        std::vector<std::unique_ptr<TrackedScriptNode>>      scripts;
        std::unordered_map<std::int32_t, TrackedScriptNode*> byScriptId;
        std::size_t                                          insertsSincePrune{0};
        std::atomic<std::uint32_t>                           reentrancyDepth{0};
    };

    struct GlobalCaptureHub {
        std::mutex                                                             mutex;
        std::unordered_map<v8::Isolate*, std::shared_ptr<IsolateCaptureState>> isolates;
    };

    auto Hub() -> GlobalCaptureHub& {
        static auto* hub = new GlobalCaptureHub();
        return *hub;
    }

    struct ThreadIsolateCache {
        v8::Isolate*                       isolate{nullptr};
        std::weak_ptr<IsolateCaptureState> state;
    };
    thread_local ThreadIsolateCache tIsoCache{};

    struct LastTrackedScript {
        const IsolateCaptureState* state{nullptr};
        Addr                       scriptAddr{0};
        std::int32_t               scriptId{-1};
        Addr                       rawOwnerCtx{0};
    };
    thread_local LastTrackedScript tLastTracked{};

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
        state.insertsSincePrune = 0;
    }

    void RecordAndNotifyScriptWithState(const std::shared_ptr<IsolateCaptureState>& state,
                                        v8::Isolate*                                isolate,
                                        const Addr                                  scriptAddr,
                                        const v8::Local<v8::Context>                explicitCtx = {},
                                        const bool                                  notify      = true) {
        if (tSuppressDepth > 0 || !state || !state->active.load(std::memory_order_acquire) || state->abi == nullptr ||
            isolate == nullptr || !V8AbiLayout::isHeapObject(scriptAddr)) {
            return;
        }
        if (state->abi->instanceTypeScript != 0 &&
            state->abi->readInstanceTypeFast(scriptAddr) != state->abi->instanceTypeScript) {
            return;
        }

        const std::int32_t    scriptId = state->abi->readScriptIdFast(scriptAddr);
        const v8::HandleScope scope(isolate);
        const auto            ownerCtx    = !explicitCtx.IsEmpty() ? explicitCtx : isolate->GetCurrentContext();
        const Addr            rawOwnerCtx = ownerCtx.IsEmpty() ? 0 : V8AbiLayout::unwrapData(ownerCtx);
        if (scriptId >= 0 && tLastTracked.state == state.get() && tLastTracked.scriptId == scriptId &&
            tLastTracked.scriptAddr == scriptAddr && tLastTracked.rawOwnerCtx == rawOwnerCtx) {
            return;
        }

        bool shouldNotify = false;
        {
            std::lock_guard lock(state->scriptsMutex);
            if (!state->active.load(std::memory_order_acquire)) {
                return;
            }
            TrackedScriptNode* existingNode = nullptr;
            if (scriptId >= 0) {
                if (const auto it = state->byScriptId.find(scriptId); it != state->byScriptId.end()) {
                    if (it->second != nullptr && !it->second->weakScript.IsEmpty() &&
                        V8AbiLayout::readGlobalRaw(it->second->weakScript) == scriptAddr) {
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
                    if (V8AbiLayout::readGlobalRaw(n->weakScript) == scriptAddr) {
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
                    bool hasCtx  = false;
                    bool hasDead = false;
                    for (const auto& g: existingNode->weakOwnerContexts) {
                        if (g.IsEmpty()) {
                            hasDead = true;
                            continue;
                        }
                        if (V8AbiLayout::readGlobalRaw(g) == rawOwnerCtx) {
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
                if (++state->insertsSincePrune >= 256) {
                    PruneDeadScriptsLocked(*state);
                }
                if (const auto wrapped = V8AbiLayout::wrapAddress(isolate, scriptAddr); !wrapped.IsEmpty()) {
                    auto node      = std::make_unique<TrackedScriptNode>();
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

        if (scriptId >= 0) {
            tLastTracked = LastTrackedScript{state.get(), scriptAddr, scriptId, rawOwnerCtx};
        }

        if (notify && shouldNotify && state->onCompiled &&
            state->reentrancyDepth.load(std::memory_order_acquire) == 0) {
            state->reentrancyDepth.fetch_add(1, std::memory_order_acq_rel);
            struct DepthGuard {
                std::atomic<std::uint32_t>* d;
                ~DepthGuard() {
                    d->fetch_sub(1, std::memory_order_release);
                }
            } guard{&state->reentrancyDepth};
            const v8::TryCatch tc(isolate);
            state->onCompiled(isolate, scriptAddr, ownerCtx);
        }
    }

    void RecordAndNotifyScript(v8::Isolate*                 isolate,
                               const Addr                   scriptAddr,
                               const v8::Local<v8::Context> explicitCtx = {},
                               const bool                   notify      = true) {
        if (tSuppressDepth > 0 || isolate == nullptr || !V8AbiLayout::isHeapObject(scriptAddr)) {
            return;
        }
        if (const auto state = LookupState(isolate)) {
            RecordAndNotifyScriptWithState(state, isolate, scriptAddr, explicitCtx, notify);
        }
    }

    auto ExtractScriptFromDataPtr(const V8AbiLayout& abi, const v8::Data* data) noexcept -> Addr {
        if (data == nullptr) {
            return 0;
        }
        const Addr obj = v8::internal::ValueHelper::ValueAsAddress(data);
        if (!V8AbiLayout::isHeapObject(obj)) {
            return 0;
        }
        const auto itype = abi.readInstanceTypeFast(obj);
        if (itype == abi.instanceTypeSfi) {
            return abi.readSfiScript(obj);
        }
        return itype == abi.instanceTypeScript ? obj : 0;
    }

    auto ExtractScriptFromData(const V8AbiLayout& abi, const v8::Local<v8::Data> data) noexcept -> Addr {
        return data.IsEmpty() ? 0 : ExtractScriptFromDataPtr(abi, *data);
    }

    auto DetourCompileScriptDirect(const Mortis::OriginalFunction<CompileScriptDirectSig>& orig,
                                   const v8::Local<v8::Context>                            context,
                                   const v8::Local<v8::String>                             source,
                                   v8::ScriptOrigin* origin) -> v8::MaybeLocal<v8::Script> {
        const auto            result = orig(context, source, origin);
        v8::Local<v8::Script> script;
        if (tSuppressDepth == 0 && !context.IsEmpty() && result.ToLocal(&script)) {
            v8::Isolate* isolate = v8::Isolate::GetCurrent();
            if (const auto state = LookupState(isolate); state && state->abi != nullptr) {
                const v8::HandleScope hs(isolate);
                if (const Addr scriptAddr = ExtractScriptFromData(*state->abi, script->GetUnboundScript());
                    scriptAddr != 0) {
                    RecordAndNotifyScriptWithState(state, isolate, scriptAddr, context);
                }
            }
        }
        return result;
    }

    auto DetourCompileScript(const Mortis::OriginalFunction<CompileScriptSig>& orig,
                             const v8::Local<v8::Context>                      context,
                             v8::ScriptCompiler::Source*                       source,
                             const v8::ScriptCompiler::CompileOptions          options,
                             const v8::ScriptCompiler::NoCacheReason noCacheReason) -> v8::MaybeLocal<v8::Script> {
        const auto            result = orig(context, source, options, noCacheReason);
        v8::Local<v8::Script> script;
        if (tSuppressDepth == 0 && !context.IsEmpty() && result.ToLocal(&script)) {
            v8::Isolate* isolate = v8::Isolate::GetCurrent();
            if (const auto state = LookupState(isolate); state && state->abi != nullptr) {
                const v8::HandleScope hs(isolate);
                if (const Addr scriptAddr = ExtractScriptFromData(*state->abi, script->GetUnboundScript());
                    scriptAddr != 0) {
                    RecordAndNotifyScriptWithState(state, isolate, scriptAddr, context);
                }
            }
        }
        return result;
    }

    auto DetourCompileUnbound(const Mortis::OriginalFunction<CompileUnboundSig>& orig,
                              v8::Isolate*                                       isolate,
                              v8::ScriptCompiler::Source*                        source,
                              const v8::ScriptCompiler::CompileOptions           options,
                              const v8::ScriptCompiler::NoCacheReason            noCacheReason)
            -> v8::MaybeLocal<v8::UnboundScript> {
        const auto                   result = orig(isolate, source, options, noCacheReason);
        v8::Local<v8::UnboundScript> unbound;
        if (tSuppressDepth == 0 && isolate != nullptr && result.ToLocal(&unbound)) {
            if (const auto state = LookupState(isolate); state && state->abi != nullptr) {
                if (const Addr scriptAddr = ExtractScriptFromData(*state->abi, unbound); scriptAddr != 0) {
                    RecordAndNotifyScriptWithState(state, isolate, scriptAddr);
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
        if (tSuppressDepth == 0 && isolate != nullptr && result.ToLocal(&mod)) {
            if (const auto state = LookupState(isolate); state && state->abi != nullptr) {
                const v8::HandleScope hs(isolate);
                if (const Addr scriptAddr = ExtractScriptFromData(*state->abi, mod->GetUnboundModuleScript());
                    scriptAddr != 0) {
                    RecordAndNotifyScriptWithState(state, isolate, scriptAddr);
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
        if (tSuppressDepth == 0 && !context.IsEmpty() && result.ToLocal(&script)) {
            v8::Isolate* isolate = v8::Isolate::GetCurrent();
            if (const auto state = LookupState(isolate); state && state->abi != nullptr) {
                const v8::HandleScope hs(isolate);
                if (const Addr scriptAddr = ExtractScriptFromData(*state->abi, script->GetUnboundScript());
                    scriptAddr != 0) {
                    RecordAndNotifyScriptWithState(state, isolate, scriptAddr, context);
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
        if (tSuppressDepth == 0 && !context.IsEmpty() && result.ToLocal(&mod)) {
            v8::Isolate* isolate = v8::Isolate::GetCurrent();
            if (const auto state = LookupState(isolate); state && state->abi != nullptr) {
                const v8::HandleScope hs(isolate);
                if (const Addr scriptAddr = ExtractScriptFromData(*state->abi, mod->GetUnboundModuleScript());
                    scriptAddr != 0) {
                    RecordAndNotifyScriptWithState(state, isolate, scriptAddr, context);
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
        if (tSuppressDepth == 0 && !context.IsEmpty() && result.ToLocal(&fn)) {
            v8::Isolate* isolate = v8::Isolate::GetCurrent();
            if (const auto state = LookupState(isolate); state && state->abi != nullptr) {
                const Addr sfi = state->abi->readJsFunctionSfi(V8AbiLayout::unwrapLocal(fn));
                if (const Addr scriptAddr = state->abi->readSfiScript(sfi); scriptAddr != 0) {
                    RecordAndNotifyScriptWithState(state, isolate, scriptAddr, context);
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
                         const v8::Local<v8::Data> hostDefinedOptions) -> v8::MaybeLocal<v8::Value>* {
        if (tSuppressDepth == 0 && self != nullptr && !context.IsEmpty()) {
            if (v8::Isolate* isolate = v8::Isolate::GetCurrent(); isolate != nullptr) {
                if (const auto state = LookupState(isolate); state && state->abi != nullptr) {
                    const v8::HandleScope hs(isolate);
                    if (const Addr scriptAddr = ExtractScriptFromData(*state->abi, self->GetUnboundScript());
                        scriptAddr != 0) {
                        RecordAndNotifyScriptWithState(state, isolate, scriptAddr, context);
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
        if (tSuppressDepth == 0 && self != nullptr && res != nullptr && !res->IsEmpty()) {
            if (v8::Isolate* isolate = v8::Isolate::GetCurrent(); isolate != nullptr) {
                if (const auto state = LookupState(isolate); state && state->abi != nullptr) {
                    if (const Addr scriptAddr = ExtractScriptFromDataPtr(*state->abi, self); scriptAddr != 0) {
                        RecordAndNotifyScriptWithState(state, isolate, scriptAddr);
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
                         const v8::Local<v8::Data> hostDefinedOptions) -> v8::MaybeLocal<v8::Value> {
        if (tSuppressDepth == 0 && self != nullptr && !context.IsEmpty()) {
            if (v8::Isolate* isolate = v8::Isolate::GetCurrent(); isolate != nullptr) {
                if (const auto state = LookupState(isolate); state && state->abi != nullptr) {
                    const v8::HandleScope hs(isolate);
                    if (const Addr scriptAddr = ExtractScriptFromData(*state->abi, self->GetUnboundScript());
                        scriptAddr != 0) {
                        RecordAndNotifyScriptWithState(state, isolate, scriptAddr, context);
                    }
                }
            }
        }
        return orig(self, context, hostDefinedOptions);
    }

    auto DetourBindToCurrentContext(const Mortis::OriginalFunction<BindToCurrentContextSig>& orig,
                                    v8::UnboundScript* self) -> v8::Local<v8::Script> {
        const auto res = orig(self);
        if (tSuppressDepth == 0 && self != nullptr && !res.IsEmpty()) {
            if (v8::Isolate* isolate = v8::Isolate::GetCurrent(); isolate != nullptr) {
                if (const auto state = LookupState(isolate); state && state->abi != nullptr) {
                    if (const Addr scriptAddr = ExtractScriptFromDataPtr(*state->abi, self); scriptAddr != 0) {
                        RecordAndNotifyScriptWithState(state, isolate, scriptAddr);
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
    std::optional<Mortis::InlineHookHandle<CompileScriptDirectSig>>   scriptDirectHook;
    std::optional<Mortis::InlineHookHandle<CompileScriptSig>>         scriptHook;
    std::optional<Mortis::InlineHookHandle<CompileUnboundSig>>        unboundHook;
    std::optional<Mortis::InlineHookHandle<CompileFunctionSig>>       functionHook;
    std::optional<Mortis::InlineHookHandle<CompileModuleSig>>         moduleHook;
    std::optional<Mortis::InlineHookHandle<CompileStreamedSig>>       streamedHook;
    std::optional<Mortis::InlineHookHandle<CompileModuleStreamedSig>> streamedModuleHook;
    std::optional<Mortis::InlineHookHandle<ScriptRunSig>>             scriptRunHook;
    std::optional<Mortis::InlineHookHandle<BindToCurrentContextSig>>  bindContextHook;
    std::vector<v8::Isolate*>                                         attachedIsolates;
    std::atomic<bool>                                                 hooked{false};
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
    if (mImpl->hooked.load(std::memory_order_acquire)) {
        return {};
    }

    auto tryHook = []<typename Sig>(std::optional<Mortis::InlineHookHandle<Sig>>& slot,
                                    const std::string_view                        demangled,
                                    void* const                                   directAddr,
                                    auto                                          detour) -> bool {
        if (void* fn = ResolveCompilerSymbol(demangled, directAddr); fn != nullptr) {
            if (auto h = Mortis::InlineHook::Create<Sig>(reinterpret_cast<Mortis::Address>(fn), detour)) {
                slot.emplace(std::move(*h));
                return true;
            }
        }
        return false;
    };

#if defined(CloverNT_HEADLESS_MODE)
    void* const kScriptDirectAddr = reinterpret_cast<void*>(static_cast<CompileScriptDirectSig*>(&v8::Script::Compile));
    void* const kScriptAddr = reinterpret_cast<void*>(static_cast<CompileScriptSig*>(&v8::ScriptCompiler::Compile));
    void* const kUnboundAddr =
            reinterpret_cast<void*>(static_cast<CompileUnboundSig*>(&v8::ScriptCompiler::CompileUnboundScript));
    void* const kFunctionAddr =
            reinterpret_cast<void*>(static_cast<CompileFunctionSig*>(&v8::ScriptCompiler::CompileFunction));
    void* const kModuleAddr =
            reinterpret_cast<void*>(static_cast<CompileModuleSig*>(&v8::ScriptCompiler::CompileModule));
    void* const kStreamedAddr = reinterpret_cast<void*>(static_cast<CompileStreamedSig*>(&v8::ScriptCompiler::Compile));
    void* const kStreamedModuleAddr =
            reinterpret_cast<void*>(static_cast<CompileModuleStreamedSig*>(&v8::ScriptCompiler::CompileModule));
    void* const kScriptRunAddr = MemberFnAddress(
            static_cast<v8::MaybeLocal<v8::Value> (v8::Script::*)(v8::Local<v8::Context>, v8::Local<v8::Data>)>(
                    &v8::Script::Run));
    void* const kBindContextAddr = MemberFnAddress(
            static_cast<v8::Local<v8::Script> (v8::UnboundScript::*)()>(&v8::UnboundScript::BindToCurrentContext));
#else
    constexpr void* kScriptDirectAddr   = nullptr;
    constexpr void* kScriptAddr         = nullptr;
    constexpr void* kUnboundAddr        = nullptr;
    constexpr void* kFunctionAddr       = nullptr;
    constexpr void* kModuleAddr         = nullptr;
    constexpr void* kStreamedAddr       = nullptr;
    constexpr void* kStreamedModuleAddr = nullptr;
    constexpr void* kScriptRunAddr      = nullptr;
    constexpr void* kBindContextAddr    = nullptr;
#endif

    bool any = false;
    any |= tryHook(mImpl->scriptDirectHook,
                   "v8::Script::Compile(v8::Local<v8::Context>, v8::Local<v8::String>, v8::ScriptOrigin*)",
                   kScriptDirectAddr,
                   &DetourCompileScriptDirect);
    any |= tryHook(mImpl->scriptHook,
                   "v8::ScriptCompiler::Compile(v8::Local<v8::Context>, v8::ScriptCompiler::Source*, "
                   "v8::ScriptCompiler::CompileOptions, v8::ScriptCompiler::NoCacheReason)",
                   kScriptAddr,
                   &DetourCompileScript);
    any |= tryHook(mImpl->unboundHook,
                   "v8::ScriptCompiler::CompileUnboundScript(v8::Isolate*, v8::ScriptCompiler::Source*, "
                   "v8::ScriptCompiler::CompileOptions, v8::ScriptCompiler::NoCacheReason)",
                   kUnboundAddr,
                   &DetourCompileUnbound);
    any |= tryHook(mImpl->functionHook,
                   "v8::ScriptCompiler::CompileFunction(v8::Local<v8::Context>, v8::ScriptCompiler::Source*, size_t, "
                   "v8::Local<v8::String>*, size_t, v8::Local<v8::Object>*, v8::ScriptCompiler::CompileOptions, "
                   "v8::ScriptCompiler::NoCacheReason)",
                   kFunctionAddr,
                   &DetourCompileFunction);
    any |= tryHook(mImpl->moduleHook,
                   "v8::ScriptCompiler::CompileModule(v8::Isolate*, v8::ScriptCompiler::Source*, "
                   "v8::ScriptCompiler::CompileOptions, v8::ScriptCompiler::NoCacheReason)",
                   kModuleAddr,
                   &DetourCompileModule);
    any |= tryHook(mImpl->streamedHook,
                   "v8::ScriptCompiler::Compile(v8::Local<v8::Context>, v8::ScriptCompiler::StreamedSource*, "
                   "v8::Local<v8::String>, v8::ScriptOrigin const&)",
                   kStreamedAddr,
                   &DetourCompileStreamed);
    any |= tryHook(mImpl->streamedModuleHook,
                   "v8::ScriptCompiler::CompileModule(v8::Local<v8::Context>, v8::ScriptCompiler::StreamedSource*, "
                   "v8::Local<v8::String>, v8::ScriptOrigin const&)",
                   kStreamedModuleAddr,
                   &DetourCompileModuleStreamed);
    any |= tryHook(mImpl->scriptRunHook,
                   "v8::Script::Run(v8::Local<v8::Context>, v8::Local<v8::Data>)",
                   kScriptRunAddr,
                   &DetourScriptRun);
    any |= tryHook(mImpl->bindContextHook,
                   "v8::UnboundScript::BindToCurrentContext()",
                   kBindContextAddr,
                   &DetourBindToCurrentContext);

    mImpl->hooked.store(any, std::memory_order_release);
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
    mImpl->scriptDirectHook.reset();
    mImpl->scriptHook.reset();
    mImpl->unboundHook.reset();
    mImpl->functionHook.reset();
    mImpl->moduleHook.reset();
    mImpl->streamedHook.reset();
    mImpl->streamedModuleHook.reset();
    mImpl->scriptRunHook.reset();
    mImpl->bindContextHook.reset();
    mImpl->hooked.store(false, std::memory_order_release);
}

bool ScriptCapture::isCompilerHooked() const noexcept {
    return mImpl && mImpl->hooked.load(std::memory_order_acquire);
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
        removed->active.store(false, std::memory_order_release);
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
        if (tLastTracked.state == removed.get()) {
            tLastTracked = {};
        }
    }
    if (tIsoCache.isolate == isolate) {
        tIsoCache.isolate = nullptr;
        tIsoCache.state.reset();
    }
}

void ScriptCapture::trackScript(v8::Isolate*                 isolate,
                                const Addr                   scriptAddr,
                                const v8::Local<v8::Context> ownerContext,
                                const bool                   notify) {
    RecordAndNotifyScript(isolate, scriptAddr, ownerContext, notify);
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
        RecordAndNotifyScriptWithState(state, isolate, scriptAddr, ownerContext);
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
        RecordAndNotifyScriptWithState(state, isolate, scriptAddr, ownerContext);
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
                if (V8AbiLayout::readGlobalRaw(g) == rawFilterCtx) {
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
        if (const Addr addr = V8AbiLayout::readGlobalRaw(node->weakScript); V8AbiLayout::isHeapObject(addr)) {
            out.push_back(addr);
        }
    }
    return out;
}

auto ScriptCapture::collectAllSfis(v8::Isolate*                 isolate,
                                   const V8AbiLayout&           abi,
                                   const v8::Local<v8::Context> filterContext) -> std::vector<Addr> {
    std::vector<Addr>        out;
    std::vector<Addr>        scratch;
    std::unordered_set<Addr> seen;
    for (const Addr scriptAddr: snapshotLiveScripts(isolate, filterContext)) {
        collectSfisFromScriptInto(abi, scriptAddr, scratch);
        for (const Addr sfi: scratch) {
            if (seen.insert(sfi).second) {
                out.push_back(sfi);
            }
        }
    }
    return out;
}

void ScriptCapture::collectSfisFromScriptInto(const V8AbiLayout& abi, const Addr scriptAddr, std::vector<Addr>& out) {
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

auto EvalEagerScript(v8::Isolate* isolate, const v8::Local<v8::Context> context, const std::string_view sourceUtf8)
        -> v8::MaybeLocal<v8::Value> {
    const ScriptCapture::SuppressScope suppressScripts;
    v8::Local<v8::String>              source;
    if (!v8::String::NewFromUtf8(
                 isolate, sourceUtf8.data(), v8::NewStringType::kNormal, static_cast<int>(sourceUtf8.size()))
                 .ToLocal(&source)) {
        return {};
    }
    v8::ScriptCompiler::Source compilerSource(source);
    v8::Local<v8::Script>      script;
    if (!v8::ScriptCompiler::Compile(context, &compilerSource, v8::ScriptCompiler::kEagerCompile).ToLocal(&script)) {
        return {};
    }
    return script->Run(context);
}

} // namespace CloverNT::Core::JsHook
