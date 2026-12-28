#include <CloverNT/Core/Subsystems/JsHookRuntime.hpp>

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <format>
#include <mutex>
#include <span>
#include <string_view>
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

namespace CloverNT::Core::Subsystems {

namespace {

    using Addr = v8::internal::Address;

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

    [[nodiscard]]
    #if defined(__clang__) || defined(__GNUC__)
    __attribute__((target("avx2")))
    #endif
    bool SimdContainsU32Avx2(const std::uint32_t* data,
                                           const std::int32_t   len,
                                           const std::uint32_t  needle) noexcept {
        const __m256i vNeedle = _mm256_set1_epi32(static_cast<int>(needle));
        std::int32_t  i       = 0;
        for (; i + 8 <= len; i += 8) {
            const __m256i v = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(data + i));
            if (_mm256_movemask_epi8(_mm256_cmpeq_epi32(v, vNeedle)) != 0) {
                return true;
            }
        }
        const __m128i vNeedle128 = _mm256_castsi256_si128(vNeedle);
        if (i + 4 <= len) {
            const __m128i v = _mm_loadu_si128(reinterpret_cast<const __m128i*>(data + i));
            if (_mm_movemask_epi8(_mm_cmpeq_epi32(v, vNeedle128)) != 0) {
                return true;
            }
            i += 4;
        }
        for (; i < len; ++i) {
            if (data[i] == needle) {
                return true;
            }
        }
        return false;
    }

    [[nodiscard]] bool SimdContainsU32Sse2(const std::uint32_t* data,
                                           const std::int32_t   len,
                                           const std::uint32_t  needle) noexcept {
        const __m128i vNeedle = _mm_set1_epi32(static_cast<int>(needle));
        std::int32_t  i       = 0;
        for (; i + 4 <= len; i += 4) {
            const __m128i v = _mm_loadu_si128(reinterpret_cast<const __m128i*>(data + i));
            if (_mm_movemask_epi8(_mm_cmpeq_epi32(v, vNeedle)) != 0) {
                return true;
            }
        }
        for (; i < len; ++i) {
            if (data[i] == needle) {
                return true;
            }
        }
        return false;
    }

    [[nodiscard]]
    #if defined(__clang__) || defined(__GNUC__)
    __attribute__((target("avx2")))
    #endif
    bool SimdContainsU64Avx2(const std::uint64_t* data,
                                           const std::int32_t   len,
                                           const std::uint64_t  needle) noexcept {
        const __m256i vNeedle = _mm256_set1_epi64x(static_cast<long long>(needle));
        std::int32_t  i       = 0;
        for (; i + 4 <= len; i += 4) {
            const __m256i v = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(data + i));
            if (_mm256_movemask_epi8(_mm256_cmpeq_epi64(v, vNeedle)) != 0) {
                return true;
            }
        }
        for (; i < len; ++i) {
            if (data[i] == needle) {
                return true;
            }
        }
        return false;
    }
#endif

    [[nodiscard]] bool SimdContainsU32(const std::uint32_t* data,
                                       const std::int32_t   len,
                                       const std::uint32_t  needle) noexcept {
#if defined(__x86_64__) || defined(_M_X64)
        return HasAvx2Support() ? SimdContainsU32Avx2(data, len, needle) : SimdContainsU32Sse2(data, len, needle);
#else
        for (std::int32_t i = 0; i < len; ++i) {
            if (data[i] == needle) {
                return true;
            }
        }
        return false;
#endif
    }

    [[nodiscard]] bool SimdContainsU64(const std::uint64_t* data,
                                       const std::int32_t   len,
                                       const std::uint64_t  needle) noexcept {
#if defined(__x86_64__) || defined(_M_X64)
        if (HasAvx2Support()) {
            return SimdContainsU64Avx2(data, len, needle);
        }
#endif
        for (std::int32_t i = 0; i < len; ++i) {
            if (data[i] == needle) {
                return true;
            }
        }
        return false;
    }

    [[nodiscard]] bool SimdContainsTagged(const JsHook::V8AbiLayout& abi,
                                          const void*                poolData,
                                          const std::int32_t         len,
                                          const Addr                 needle) noexcept {
        if (poolData == nullptr || len <= 0) {
            return false;
        }
        if (abi.pointerCompression) {
            return SimdContainsU32(
                    static_cast<const std::uint32_t*>(poolData), len, static_cast<std::uint32_t>(needle));
        }
        return SimdContainsU64(static_cast<const std::uint64_t*>(poolData), len, static_cast<std::uint64_t>(needle));
    }

    template <class T>
    [[nodiscard]] auto ReadGlobalRaw(const v8::Global<T>& g) noexcept -> Addr {
        if (g.IsEmpty()) {
            return 0;
        }
        const auto* slot = reinterpret_cast<const Addr* const*>(&g);
        return slot != nullptr && *slot != nullptr ? **slot : 0;
    }

    std::atomic<JsHookRuntime*> gCurrentRuntime{nullptr};

    [[nodiscard]] auto MakeRuntimeError(std::string message, CommonErrorCode code = CommonErrorCode::OperationFailed)
            -> Error {
        return Error{
                .category = ErrorCategory::System,
                .code     = static_cast<std::int32_t>(code),
                .message  = std::move(message),
        };
    }

    [[nodiscard]] auto FormatTopKCandidates(const std::vector<JsHook::FunctionIr>& candidates,
                                            const std::size_t                      maxK = 5) -> std::string {
        std::string out;
        const auto  n = std::min(candidates.size(), maxK);
        for (std::size_t i = 0; i < n; ++i) {
            const auto& fn = candidates[i];
            if (i > 0)
                out += "; ";
            out += std::format("[#{}] script='{}' arity={} bc={}B",
                               i + 1,
                               fn.scriptName.empty() ? "<anon>" : fn.scriptName,
                               fn.arity,
                               fn.bytecodeSize);
            if (!fn.strings.empty()) {
                out += " str0='";
                out += fn.strings.front().substr(0, 24);
                out += "'";
            }
            if (!fn.calls.empty()) {
                out += " call0='";
                out += fn.calls.front().substr(0, 24);
                out += "'";
            }
        }
        return out;
    }

    struct StoredWatchOp {
        JsHook::PatchOpKind                kind{JsHook::PatchOpKind::ReplaceStringConstant};
        std::optional<std::size_t>         opIndex;
        std::vector<JsHook::IrPatternStep> pattern;
        std::size_t                        occurrence{0};
        std::string                        matchStr;
        std::string                        replaceStr;
        double                             matchNum{0.0};
        double                             replaceNum{0.0};
        bool                               boolParam{false};
        JsHook::CallSiteDetourFn           callDetour;
        v8::Global<v8::Function>           jsCallDetour;
        JsHook::ProbeCallbackFn            probeCallback;
        v8::Global<v8::Function>           jsProbeCallback;
    };

    enum class ResourceKind : std::uint8_t {
        InlineDetour = 0,
        BytecodePatch,
    };

    struct CachedNeedle {
        v8::Global<v8::String> interned;
        std::string            text;
    };

    struct CachedRelationalCheck {
        const JsHook::TargetQuery* query{nullptr};
        std::vector<CachedNeedle>  directNeedles;
        std::vector<CachedNeedle>  anyNeedles;
        bool                       checkBoilerplates{false};
    };

    struct ManagedResource {
        JsHookRuntime::ResourceId          id{0};
        ResourceKind                       kind{ResourceKind::InlineDetour};
        std::string                        owner;
        bool                               enabled{true};
        bool                               removed{false};
        bool                               watching{false};
        bool                               hasOwnerContext{false};
        v8::Global<v8::Context>            weakOwnerContext;
        std::vector<std::uint64_t>         subIds;
        JsHook::TargetQuery                query;
        bool                               cachedNeedlesReady{false};
        std::vector<CachedNeedle>          cachedDirectNeedles;
        std::vector<CachedNeedle>          cachedAnyNeedles;
        bool                               cachedCheckBoilerplates{false};
        std::vector<CachedRelationalCheck> cachedRelationalChecks;
        std::int32_t                       priority{0};
        JsHook::NativeDetourFn             nativeDetour;
        v8::Global<v8::Function>           jsDetour;
        std::vector<StoredWatchOp>         patchOps;
    };

    void ResetManagedResourceHandles(ManagedResource& res) noexcept {
        res.nativeDetour = nullptr;
        res.weakOwnerContext.Reset();
        res.jsDetour.Reset();
        for (auto& [interned, text]: res.cachedDirectNeedles) {
            interned.Reset();
        }
        res.cachedDirectNeedles.clear();
        for (auto& [interned, text]: res.cachedAnyNeedles) {
            interned.Reset();
        }
        res.cachedAnyNeedles.clear();
        for (auto& cr: res.cachedRelationalChecks) {
            for (auto& [interned, text]: cr.directNeedles) {
                interned.Reset();
            }
            for (auto& [interned, text]: cr.anyNeedles) {
                interned.Reset();
            }
        }
        res.cachedRelationalChecks.clear();
        for (auto& op: res.patchOps) {
            op.callDetour    = nullptr;
            op.probeCallback = nullptr;
            op.jsCallDetour.Reset();
            op.jsProbeCallback.Reset();
        }
        res.patchOps.clear();
    }

} // namespace

struct JsHookRuntime::Impl {
    v8::Isolate*                       isolate{nullptr};
    v8::Global<v8::Context>            defaultContext;
    bool                               ready{false};
    std::vector<v8::Global<v8::Context>> discoveredContexts;
    std::shared_ptr<std::atomic<bool>> aliveFlag{std::make_shared<std::atomic<bool>>(false)};

    JsHook::V8AbiLayout          abi{};
    JsHook::IgnitionTable        table{};
    JsHook::ScriptCapture        capture{};
    JsHook::V8DeoptGate          deoptGate{};
    JsHook::SfiTrampolineManager trampMgr{};
    JsHook::BytecodeRewriter     rewriter{};

    mutable std::mutex                                               mutex;
    std::atomic<ResourceId>                                          nextResId{1};
    std::atomic<std::size_t>                                         activeWatchCount{0};
    std::unordered_map<ResourceId, std::shared_ptr<ManagedResource>> resources;

    void refreshActiveWatchCountLocked() noexcept {
        std::size_t n = 0;
        for (const auto& [id, res]: resources) {
            if (res && res->watching && !res->removed && res->enabled) {
                ++n;
            }
        }
        activeWatchCount.store(n, std::memory_order_release);
    }

    void snapshotOrigBytecodeMap(std::vector<std::pair<Addr, Addr>>& out) const {
        out.clear();
        rewriter.copyOrigBytecodeMap(out);
        trampMgr.copyOrigBytecodeMap(out);
    }

    struct NeedleEntry {
        Addr             internedAddr{0};
        std::string_view text;
    };

    struct RelationalCheckView {
        const JsHook::TargetQuery*         query{nullptr};
        std::vector<v8::Local<v8::String>> directHandles;
        std::vector<NeedleEntry>           directNeedles;
        std::vector<v8::Local<v8::String>> anyHandles;
        std::vector<NeedleEntry>           anyNeedles;
        bool                               checkBoilerplates{false};
        std::size_t                        maxNeedleLen{0};
    };

    struct PreparedNeedles {
        std::vector<v8::Local<v8::String>> directHandles;
        std::vector<NeedleEntry>           directNeedles;
        std::vector<v8::Local<v8::String>> anyHandles;
        std::vector<NeedleEntry>           anyNeedles;
        bool                               checkBoilerplates{false};
        std::size_t                        maxNeedleLen{0};
        std::vector<RelationalCheckView>   relationalChecks;
    };

    [[nodiscard]] auto resolveContext(const v8::Local<v8::Context> preferred) const -> v8::Local<v8::Context> {
        if (!preferred.IsEmpty()) {
            return preferred;
        }
        if (isolate != nullptr) {
            if (const auto cur = isolate->GetCurrentContext(); !cur.IsEmpty()) {
                return cur;
            }
            if (!defaultContext.IsEmpty()) {
                return defaultContext.Get(isolate);
            }
        }
        return {};
    }

    [[nodiscard]] auto resolveSemanticBytecode(const Addr sfi) const noexcept -> Addr {
        if (const Addr orig = rewriter.originalBytecodeOf(sfi); orig != 0) {
            return orig;
        }
        if (const Addr orig = trampMgr.originalBytecodeOf(sfi); orig != 0) {
            return orig;
        }
        return 0;
    }

    void internQueryNeedlesInto(const JsHook::TargetQuery&          q,
                                std::vector<v8::Local<v8::String>>& directHandles,
                                std::vector<NeedleEntry>&           directNeedles,
                                std::vector<v8::Local<v8::String>>& anyHandles,
                                std::vector<NeedleEntry>&           anyNeedles,
                                bool&                               checkBoilerplates,
                                std::size_t&                        maxNeedleLen) const {
        auto addInto = [&](const std::string&                  s,
                           std::vector<v8::Local<v8::String>>& handles,
                           std::vector<NeedleEntry>&           needles,
                           const std::vector<NeedleEntry>*     alsoCheck) {
            for (const auto& [addr, text]: needles) {
                if (text == s) {
                    return;
                }
            }
            if (alsoCheck != nullptr) {
                for (const auto& [addr, text]: *alsoCheck) {
                    if (text == s) {
                        return;
                    }
                }
            }
            v8::Local<v8::String> interned;
            if (v8::String::NewFromUtf8(isolate, s.data(), v8::NewStringType::kInternalized, static_cast<int>(s.size()))
                        .ToLocal(&interned)) {
                handles.push_back(interned);
                needles.push_back(NeedleEntry{JsHook::V8AbiLayout::unwrapLocal(interned), s});
                if (s.size() > maxNeedleLen) {
                    maxNeedleLen = s.size();
                }
            }
        };

        // Property reads/writes and method calls ALWAYS put their internalized key directly in the ConstantPool.
        for (const auto& p: q.readsProps)
            addInto(p, directHandles, directNeedles, nullptr);
        for (const auto& p: q.writesProps)
            addInto(p, directHandles, directNeedles, nullptr);
        for (const auto& c: q.callsMethods)
            addInto(c, directHandles, directNeedles, nullptr);

        for (const auto& s: q.hasStrings) {
            checkBoilerplates = true;
            addInto(s, anyHandles, anyNeedles, &directNeedles);
        }
        for (const auto& shape: q.hasObjectShapes) {
            checkBoilerplates = true;
            for (const auto& k: shape)
                addInto(k, anyHandles, anyNeedles, &directNeedles);
        }

        // Sort longest (rarest) needles first so the first SIMD scan rejects 99.9%+ of SFIs immediately.
        auto sortLongestFirst = [](std::vector<v8::Local<v8::String>>& h, std::vector<NeedleEntry>& n) {
            if (n.size() <= 1) {
                return;
            }
            std::vector<std::size_t> order(n.size());
            for (std::size_t i = 0; i < n.size(); ++i)
                order[i] = i;
            std::ranges::sort(order, [&](const std::size_t a, const std::size_t b) {
                return n[a].text.size() > n[b].text.size();
            });
            std::vector<v8::Local<v8::String>> hSorted;
            std::vector<NeedleEntry>           nSorted;
            hSorted.reserve(h.size());
            nSorted.reserve(n.size());
            for (const auto idx: order) {
                hSorted.push_back(h[idx]);
                nSorted.push_back(n[idx]);
            }
            h = std::move(hSorted);
            n = std::move(nSorted);
        };
        sortLongestFirst(directHandles, directNeedles);
        sortLongestFirst(anyHandles, anyNeedles);
    }

    void collectRelationalChecksInto(const JsHook::TargetQuery& q, std::vector<RelationalCheckView>& out) const {
        auto addSub = [&](const JsHook::TargetQuery& sub) {
            RelationalCheckView rc{};
            rc.query = &sub;
            internQueryNeedlesInto(sub,
                                   rc.directHandles,
                                   rc.directNeedles,
                                   rc.anyHandles,
                                   rc.anyNeedles,
                                   rc.checkBoilerplates,
                                   rc.maxNeedleLen);
            if (!rc.directNeedles.empty() || !rc.anyNeedles.empty() || sub.arity.has_value() ||
                sub.minArity.has_value() || sub.maxArity.has_value()) {
                out.push_back(std::move(rc));
            }
            collectRelationalChecksInto(sub, out);
        };
        if (q.enclosing)
            addSub(*q.enclosing);
        for (const auto& child: q.hasChildren)
            addSub(child);
    }

    [[nodiscard]] auto prepareNeedles(const JsHook::TargetQuery& query) const -> PreparedNeedles {
        PreparedNeedles prep{};
        internQueryNeedlesInto(query,
                               prep.directHandles,
                               prep.directNeedles,
                               prep.anyHandles,
                               prep.anyNeedles,
                               prep.checkBoilerplates,
                               prep.maxNeedleLen);
        collectRelationalChecksInto(query, prep.relationalChecks);
        std::ranges::sort(prep.relationalChecks, [](const RelationalCheckView& a, const RelationalCheckView& b) {
            return a.maxNeedleLen > b.maxNeedleLen;
        });
        return prep;
    }

    [[nodiscard]] auto materializeCachedNeedles(const ManagedResource& res) const -> PreparedNeedles {
        PreparedNeedles prep{};
        prep.checkBoilerplates = res.cachedCheckBoilerplates;
        prep.directNeedles.reserve(res.cachedDirectNeedles.size());
        for (const auto& [interned, text]: res.cachedDirectNeedles) {
            if (const Addr a = ReadGlobalRaw(interned); a != 0) {
                prep.directNeedles.push_back(NeedleEntry{a, text});
                if (text.size() > prep.maxNeedleLen)
                    prep.maxNeedleLen = text.size();
            }
        }
        prep.anyNeedles.reserve(res.cachedAnyNeedles.size());
        for (const auto& [interned, text]: res.cachedAnyNeedles) {
            if (const Addr a = ReadGlobalRaw(interned); a != 0) {
                prep.anyNeedles.push_back(NeedleEntry{a, text});
                if (text.size() > prep.maxNeedleLen)
                    prep.maxNeedleLen = text.size();
            }
        }
        prep.relationalChecks.reserve(res.cachedRelationalChecks.size());
        for (const auto& [query, directNeedles, anyNeedles, checkBoilerplates]: res.cachedRelationalChecks) {
            RelationalCheckView rc{};
            rc.query             = query;
            rc.checkBoilerplates = checkBoilerplates;
            rc.directNeedles.reserve(directNeedles.size());
            for (const auto& [interned, text]: directNeedles) {
                if (const Addr a = ReadGlobalRaw(interned); a != 0) {
                    rc.directNeedles.push_back(NeedleEntry{a, text});
                    if (text.size() > rc.maxNeedleLen)
                        rc.maxNeedleLen = text.size();
                }
            }
            rc.anyNeedles.reserve(anyNeedles.size());
            for (const auto& [interned, text]: anyNeedles) {
                if (const Addr a = ReadGlobalRaw(interned); a != 0) {
                    rc.anyNeedles.push_back(NeedleEntry{a, text});
                    if (text.size() > rc.maxNeedleLen)
                        rc.maxNeedleLen = text.size();
                }
            }
            prep.relationalChecks.push_back(std::move(rc));
        }
        return prep;
    }

    void populateCachedNeedles(ManagedResource& res) const {
        const auto prep             = prepareNeedles(res.query);
        res.cachedNeedlesReady      = true;
        res.cachedCheckBoilerplates = prep.checkBoilerplates;
        res.cachedDirectNeedles.clear();
        res.cachedDirectNeedles.reserve(prep.directHandles.size());
        for (std::size_t i = 0; i < prep.directHandles.size() && i < prep.directNeedles.size(); ++i) {
            CachedNeedle cn{};
            cn.interned.Reset(isolate, prep.directHandles[i]);
            cn.text = std::string(prep.directNeedles[i].text);
            res.cachedDirectNeedles.push_back(std::move(cn));
        }
        res.cachedAnyNeedles.clear();
        res.cachedAnyNeedles.reserve(prep.anyHandles.size());
        for (std::size_t i = 0; i < prep.anyHandles.size() && i < prep.anyNeedles.size(); ++i) {
            CachedNeedle cn{};
            cn.interned.Reset(isolate, prep.anyHandles[i]);
            cn.text = std::string(prep.anyNeedles[i].text);
            res.cachedAnyNeedles.push_back(std::move(cn));
        }
        res.cachedRelationalChecks.clear();
        res.cachedRelationalChecks.reserve(prep.relationalChecks.size());
        for (const auto& rc: prep.relationalChecks) {
            CachedRelationalCheck cr{};
            cr.query             = rc.query;
            cr.checkBoilerplates = rc.checkBoilerplates;
            cr.directNeedles.reserve(rc.directHandles.size());
            for (std::size_t i = 0; i < rc.directHandles.size() && i < rc.directNeedles.size(); ++i) {
                CachedNeedle cn{};
                cn.interned.Reset(isolate, rc.directHandles[i]);
                cn.text = std::string(rc.directNeedles[i].text);
                cr.directNeedles.push_back(std::move(cn));
            }
            cr.anyNeedles.reserve(rc.anyHandles.size());
            for (std::size_t i = 0; i < rc.anyHandles.size() && i < rc.anyNeedles.size(); ++i) {
                CachedNeedle cn{};
                cn.interned.Reset(isolate, rc.anyHandles[i]);
                cn.text = std::string(rc.anyNeedles[i].text);
                cr.anyNeedles.push_back(std::move(cn));
            }
            res.cachedRelationalChecks.push_back(std::move(cr));
        }
    }

    struct ScriptSfiMeta {
        Addr          sfi{0};
        Addr          bc{0};
        Addr          cp{0};
        const void*   cpData{nullptr};
        std::int32_t  cpLen{0};
        std::uint16_t arity{0};
        std::uint32_t flags{0};
    };

    void buildScriptSfiMetas(const std::span<const Addr>                  sfis,
                             const std::span<const std::pair<Addr, Addr>> origBcMap,
                             std::vector<ScriptSfiMeta>&                  outMetas) const noexcept {
        outMetas.clear();
        if (sfis.empty()) {
            return;
        }
        if (outMetas.capacity() < sfis.size()) {
            outMetas.reserve(sfis.size());
        }

        const bool hasFlagsField = abi.sfiFlagsOffset >= 0 && abi.sfiFlagKindMask != 0;
        const bool hasOverrides  = !origBcMap.empty();

        for (const Addr sfi: sfis) {
            if (!JsHook::V8AbiLayout::isHeapObject(sfi)) {
                continue;
            }
            Addr bc = 0;
            if (hasOverrides) {
                for (const auto& [ovSfi, ovBc]: origBcMap) {
                    if (ovSfi == sfi) {
                        bc = ovBc;
                        break;
                    }
                }
            }
            if (bc == 0) {
                bc = abi.readSfiBytecodeArrayFast(sfi);
            }
            if (!JsHook::V8AbiLayout::isHeapObject(bc)) {
                continue;
            }

            ScriptSfiMeta meta{};
            meta.sfi   = sfi;
            meta.bc    = bc;
            meta.arity = abi.readSfiFormalParamCount(sfi);
            if (hasFlagsField) {
                meta.flags = JsHook::V8AbiLayout::readRaw<std::uint32_t>(sfi, abi.sfiFlagsOffset);
            }
            meta.cp = abi.readBytecodeConstantPool(bc);
            if (meta.cp != 0) {
                meta.cpLen  = abi.readConstantPoolLength(meta.cp);
                meta.cpData = meta.cpLen > 0 ? abi.readConstantPoolData(meta.cp) : nullptr;
            }
            outMetas.push_back(meta);
        }
    }

    [[nodiscard]] bool metaPassesFastPreFilter(const ScriptSfiMeta&               meta,
                                               const JsHook::TargetQuery&         query,
                                               const std::span<const NeedleEntry> directNeedles,
                                               const std::span<const NeedleEntry> anyNeedles,
                                               const bool                         checkBoilerplates) const {
        if (query.arity.has_value() && meta.arity != *query.arity)
            return false;
        if (query.minArity.has_value() && meta.arity < *query.minArity)
            return false;
        if (query.maxArity.has_value() && meta.arity > *query.maxArity)
            return false;
        if ((query.isAsync.has_value() || query.isGenerator.has_value() || query.isArrow.has_value() ||
             query.isStrict.has_value()) &&
            abi.sfiFlagsOffset >= 0 && abi.sfiFlagKindMask != 0) {
            const auto kind = (meta.flags & abi.sfiFlagKindMask) >> abi.sfiFlagKindShift;
            if (query.isStrict.has_value() && ((meta.flags & abi.sfiFlagStrictMask) != 0) != *query.isStrict)
                return false;
            if (query.isArrow.has_value() && abi.isArrowKind(kind) != *query.isArrow)
                return false;
            if (query.isAsync.has_value() && abi.isAsyncKind(kind) != *query.isAsync)
                return false;
            if (query.isGenerator.has_value() && abi.isGeneratorKind(kind) != *query.isGenerator)
                return false;
        }

        const std::size_t nDirect = directNeedles.size();
        const std::size_t nAny    = anyNeedles.size();
        if (nDirect == 0 && nAny == 0) {
            return true;
        }
        if (meta.cpData == nullptr || meta.cpLen <= 0) {
            return false;
        }

        for (std::size_t k = 0; k < nDirect; ++k) {
            if (!SimdContainsTagged(abi, meta.cpData, meta.cpLen, directNeedles[k].internedAddr)) {
                return false;
            }
        }
        if (nAny == 0) {
            return true;
        }

        std::uint64_t             missingMask = 0;
        std::vector<std::uint8_t> missingVec;
        std::size_t               missingCount = 0;
        if (nAny > 64) {
            missingVec.assign(nAny, 0);
        }
        for (std::size_t k = 0; k < nAny; ++k) {
            if (!SimdContainsTagged(abi, meta.cpData, meta.cpLen, anyNeedles[k].internedAddr)) {
                if (nAny <= 64) {
                    missingMask |= (1ULL << k);
                } else {
                    missingVec[k] = 1;
                }
                ++missingCount;
            }
        }
        if (missingCount == 0) {
            return true;
        }

        auto isMissing = [&](const std::size_t idx) noexcept -> bool {
            return nAny <= 64 ? ((missingMask & (1ULL << idx)) != 0) : (missingVec[idx] != 0);
        };
        auto clearMissing = [&](const std::size_t idx) noexcept {
            if (isMissing(idx)) {
                if (nAny <= 64)
                    missingMask &= ~(1ULL << idx);
                else
                    missingVec[idx] = 0;
                --missingCount;
            }
        };

        const auto          firstNonStr  = static_cast<std::uint16_t>(v8::internal::Internals::kFirstNonstringType);
        const std::uint32_t bpMapWord    = abi.objectBoilerplateMapWord;
        const std::uint16_t nonInternBit = abi.stringNotInternalizedBit;
        auto                scanBp       = [&](const Addr bpObj) {
            const std::int32_t bpLen = abi.readObjectBoilerplateElementCount(bpObj);
            if (bpLen <= 0) {
                return;
            }
            const void* bpData = abi.readObjectBoilerplateData(bpObj);
            for (std::size_t k = 0; k < nAny && missingCount > 0; ++k) {
                if (isMissing(k) && SimdContainsTagged(abi, bpData, bpLen, anyNeedles[k].internedAddr)) {
                    clearMissing(k);
                }
            }
        };

        if (abi.pointerCompression) {
            const auto* cpElems  = static_cast<const std::uint32_t*>(meta.cpData);
            const Addr  cageBase = abi.mainCageBase;
            for (std::int32_t i = 0; i < meta.cpLen && missingCount > 0; ++i) {
                const std::uint32_t raw = cpElems[i];
                if ((raw & 1u) == 0u) {
                    continue;
                }
                const Addr          elem    = cageBase + static_cast<Addr>(raw);
                const std::uint32_t elemMap = JsHook::V8AbiLayout::readRaw<std::uint32_t>(
                        elem, v8::internal::Internals::kHeapObjectMapOffset);
                if (checkBoilerplates && bpMapWord != 0 && elemMap == bpMapWord) {
                    scanBp(elem);
                    continue;
                }
                if ((elemMap & 3u) != 1u) {
                    continue;
                }
                const auto itype = JsHook::V8AbiLayout::readRaw<std::uint16_t>(
                        cageBase + static_cast<Addr>(elemMap), v8::internal::Internals::kMapInstanceTypeOffset);
                if (itype < firstNonStr) {
                    if (nonInternBit == 0 || (itype & nonInternBit) != 0) {
                        if (const auto s = abi.tryReadString(isolate, elem)) {
                            for (std::size_t k = 0; k < nAny && missingCount > 0; ++k) {
                                if (isMissing(k) && *s == anyNeedles[k].text) {
                                    clearMissing(k);
                                }
                            }
                        }
                    }
                } else if (checkBoilerplates && bpMapWord == 0 && abi.instanceTypeObjectBoilerplate != 0 &&
                           itype == abi.instanceTypeObjectBoilerplate) {
                    scanBp(elem);
                }
            }
        } else {
            for (std::int32_t i = 0; i < meta.cpLen && missingCount > 0; ++i) {
                const Addr elem = abi.readConstantPoolElement(meta.cp, i);
                if (!JsHook::V8AbiLayout::isHeapObject(elem)) {
                    continue;
                }
                const auto itype = abi.readInstanceTypeFast(elem);
                if (itype == JsHook::V8AbiLayout::kInvalidInstanceType) {
                    continue;
                }
                if (itype < firstNonStr) {
                    if (nonInternBit == 0 || (itype & nonInternBit) != 0) {
                        if (const auto s = abi.tryReadString(isolate, elem)) {
                            for (std::size_t k = 0; k < nAny && missingCount > 0; ++k) {
                                if (isMissing(k) && *s == anyNeedles[k].text) {
                                    clearMissing(k);
                                }
                            }
                        }
                    }
                } else if (checkBoilerplates && abi.instanceTypeObjectBoilerplate != 0 &&
                           itype == abi.instanceTypeObjectBoilerplate) {
                    scanBp(elem);
                }
            }
        }
        return missingCount == 0;
    }

    void matchQueryInMetas(const std::span<const ScriptSfiMeta> metas,
                           const JsHook::TargetQuery&           query,
                           const PreparedNeedles&               prep,
                           const bool                           stopOnFirst,
                           std::unordered_set<Addr>*            seenSfis,
                           std::vector<JsHook::FunctionIr>&     matches) const {
        if (metas.empty()) {
            return;
        }
        const bool hasRelations = static_cast<bool>(query.enclosing) || !query.hasChildren.empty();
        const bool runRelationsFirst =
                hasRelations && !prep.relationalChecks.empty() &&
                prep.relationalChecks.front().maxNeedleLen > prep.maxNeedleLen;

        auto checkAllRelations = [&]() -> bool {
            for (const auto& rc: prep.relationalChecks) {
                if (rc.query == nullptr)
                    continue;
                bool foundOne = false;
                for (const auto& m: metas) {
                    if (metaPassesFastPreFilter(m, *rc.query, rc.directNeedles, rc.anyNeedles, rc.checkBoilerplates)) {
                        foundOne = true;
                        break;
                    }
                }
                if (!foundOne) {
                    return false;
                }
            }
            return true;
        };

        if (runRelationsFirst && !checkAllRelations()) {
            return;
        }

        std::vector<const ScriptSfiMeta*> candidates;
        for (const auto& m: metas) {
            if (metaPassesFastPreFilter(m, query, prep.directNeedles, prep.anyNeedles, prep.checkBoilerplates) &&
                (seenSfis == nullptr || seenSfis->insert(m.sfi).second)) {
                candidates.push_back(&m);
            }
        }
        if (candidates.empty()) {
            return;
        }

        if (!hasRelations) {
            for (const auto* m: candidates) {
                if (auto r = JsHook::IgnitionIrLifter::lift(isolate, abi, table, m->sfi, m->bc)) {
                    if (JsHook::SemanticMatcher::matchesQuery(*r, query)) {
                        matches.push_back(std::move(*r));
                        if (stopOnFirst)
                            return;
                    }
                }
            }
            return;
        }

        if (!runRelationsFirst && !checkAllRelations()) {
            return;
        }

        JsHook::TargetQuery localQuery = query;
        localQuery.enclosing.reset();
        localQuery.hasChildren.clear();

        std::vector<JsHook::FunctionIr> localMatches;
        for (const auto* m: candidates) {
            if (auto r = JsHook::IgnitionIrLifter::lift(isolate, abi, table, m->sfi, m->bc)) {
                if (JsHook::SemanticMatcher::matchesQuery(*r, localQuery)) {
                    localMatches.push_back(std::move(*r));
                }
            }
        }
        if (localMatches.empty()) {
            return;
        }

        std::vector<JsHook::FunctionIr>    scriptCorpus;
        std::vector<std::pair<Addr, Addr>> scriptParentMap;
        scriptCorpus.reserve(metas.size());
        for (const auto& m: metas) {
            if (auto r = JsHook::IgnitionIrLifter::lift(isolate, abi, table, m.sfi, m.bc)) {
                for (const Addr child: r->childSfis) {
                    scriptParentMap.emplace_back(child, r->sfi);
                }
                scriptCorpus.push_back(std::move(*r));
            }
        }
        for (auto& fn: localMatches) {
            if (JsHook::SemanticMatcher::matchesQuery(fn, query, scriptCorpus, scriptParentMap)) {
                matches.push_back(std::move(fn));
                if (stopOnFirst)
                    return;
            }
        }
    }

    [[nodiscard]] auto matchQueryInScripts(const std::vector<Addr>&   scripts,
                                           const JsHook::TargetQuery& query,
                                           const PreparedNeedles&     prep,
                                           const bool stopOnFirst) const -> std::vector<JsHook::FunctionIr> {
        std::vector<JsHook::FunctionIr>    matches;
        std::unordered_set<Addr>           seenSfis;
        auto* const                        seenPtr = scripts.size() > 1 ? &seenSfis : nullptr;
        std::vector<std::pair<Addr, Addr>> origBcMap;
        snapshotOrigBytecodeMap(origBcMap);
        std::vector<Addr>          sfisBuf;
        std::vector<ScriptSfiMeta> metasBuf;
        sfisBuf.reserve(256);
        metasBuf.reserve(256);
        for (const Addr scriptAddr: scripts) {
            if (!JsHook::V8AbiLayout::isHeapObject(scriptAddr)) {
                continue;
            }
            if (!query.scriptPattern.empty()) {
                if (!JsHook::SemanticMatcher::matchesGlob(abi.readScriptName(isolate, scriptAddr),
                                                          query.scriptPattern)) {
                    continue;
                }
            }
            JsHook::ScriptCapture::collectSfisFromScriptInto(abi, scriptAddr, sfisBuf);
            buildScriptSfiMetas(sfisBuf, origBcMap, metasBuf);
            matchQueryInMetas(metasBuf, query, prep, stopOnFirst, seenPtr, matches);
            if (stopOnFirst && !matches.empty()) {
                return matches;
            }
        }
        return matches;
    }

    void ensureInitialScriptsDiscovered(v8::Local<v8::Context> context) {
        // When compiler + Script::Run + BindToCurrentContext hooks are active, all scripts are captured
        // automatically at zero cost; never trigger a multi-second HeapProfiler::QueryObjects fallback.
        if (capture.isCompilerHooked() || context.IsEmpty()) {
            return;
        }
        std::erase_if(discoveredContexts, [](const v8::Global<v8::Context>& g) { return g.IsEmpty(); });
        for (const auto& g: discoveredContexts) {
            if (g.Get(isolate) == context) {
                return;
            }
        }
        auto& slot = discoveredContexts.emplace_back(isolate, context);
        slot.SetWeak();
        for (const Addr sc: deoptGate.discoverLiveScripts(isolate, context)) {
            capture.trackScript(isolate, sc, context);
        }
    }

    [[nodiscard]] auto buildCorpus(const v8::Local<v8::Context>        context,
                                   std::vector<std::pair<Addr, Addr>>& outParentMap)
            -> std::vector<JsHook::FunctionIr> {
        ensureInitialScriptsDiscovered(context);
        const auto                      sfis = capture.collectAllSfis(isolate, abi, context);
        std::vector<JsHook::FunctionIr> corpus;
        corpus.reserve(sfis.size());
        for (const Addr sfi: sfis) {
            if (auto r = JsHook::IgnitionIrLifter::lift(isolate, abi, table, sfi, resolveSemanticBytecode(sfi))) {
                for (const Addr child: r->childSfis) {
                    outParentMap.emplace_back(child, r->sfi);
                }
                corpus.push_back(std::move(*r));
            }
        }
        return corpus;
    }

    [[nodiscard]] auto materializePatchPlan(const std::shared_ptr<ManagedResource>& res) const -> JsHook::PatchPlan {
        JsHook::PatchPlan plan{};
        plan.owner   = res->owner;
        plan.enabled = res->enabled;
        plan.ops.reserve(res->patchOps.size());
        for (const auto& s: res->patchOps) {
            JsHook::PatchOp op{};
            op.kind          = s.kind;
            op.opIndex       = s.opIndex;
            op.pattern       = s.pattern;
            op.occurrence    = s.occurrence;
            op.matchStr      = s.matchStr;
            op.replaceStr    = s.replaceStr;
            op.matchNum      = s.matchNum;
            op.replaceNum    = s.replaceNum;
            op.boolParam     = s.boolParam;
            op.callDetour    = s.callDetour;
            op.probeCallback = s.probeCallback;
            if (!s.jsCallDetour.IsEmpty())
                op.jsCallDetour = s.jsCallDetour.Get(isolate);
            if (!s.jsProbeCallback.IsEmpty())
                op.jsProbeCallback = s.jsProbeCallback.Get(isolate);
            plan.ops.push_back(std::move(op));
        }
        return plan;
    }

    void onScriptCompiled(v8::Isolate* iso, const Addr scriptAddr, const v8::Local<v8::Context> scriptCtx) {
        if (!ready || iso != isolate || activeWatchCount.load(std::memory_order_acquire) == 0) {
            return;
        }
        const Addr                                    rawScriptCtx = scriptCtx.IsEmpty() ? 0 : JsHook::V8AbiLayout::unwrapData(scriptCtx);
        std::vector<std::shared_ptr<ManagedResource>> watchers;
        bool                                          anyScriptPattern = false;
        bool                                          diedAny          = false;
        {
            std::lock_guard lock(mutex);
            for (const auto& [id, res]: resources) {
                if (!res || !res->watching || res->removed || !res->enabled) {
                    continue;
                }
                if (res->hasOwnerContext) {
                    const Addr rawOwner = ReadGlobalRaw(res->weakOwnerContext);
                    if (rawOwner == 0) {
                        res->watching = false;
                        diedAny       = true;
                        continue;
                    }
                    if (rawScriptCtx != 0 && rawOwner != rawScriptCtx) {
                        continue;
                    }
                }
                if ((res->query.policy == JsHook::MatchPolicy::Unique ||
                     res->query.policy == JsHook::MatchPolicy::First) &&
                    !res->subIds.empty()) {
                    continue;
                }
                if (!res->query.scriptPattern.empty()) {
                    anyScriptPattern = true;
                }
                watchers.push_back(res);
            }
            if (diedAny) {
                refreshActiveWatchCountLocked();
            }
        }
        if (watchers.empty()) {
            return;
        }

        const v8::HandleScope scope(iso);
        const auto            context = resolveContext(scriptCtx);
        if (context.IsEmpty()) {
            return;
        }
        const v8::Context::Scope ctxScope(context);

        if (anyScriptPattern) {
            const std::string scriptName = abi.readScriptName(iso, scriptAddr);
            std::erase_if(watchers, [&](const std::shared_ptr<ManagedResource>& res) {
                return !res->query.scriptPattern.empty() &&
                       !JsHook::SemanticMatcher::matchesGlob(scriptName, res->query.scriptPattern);
            });
            if (watchers.empty()) {
                return;
            }
        }

        const auto rootedScript = JsHook::V8AbiLayout::wrapAddress(iso, scriptAddr);
        if (rootedScript.IsEmpty()) {
            return;
        }

        std::vector<PreparedNeedles> watcherPreps;
        watcherPreps.reserve(watchers.size());
        for (const auto& res: watchers) {
            watcherPreps.push_back(res->cachedNeedlesReady ? materializeCachedNeedles(*res) : prepareNeedles(res->query));
        }

        std::vector<std::pair<Addr, Addr>> origBcMap;
        std::vector<Addr>                  sfisBuf;
        std::vector<ScriptSfiMeta>         metasBuf;
        auto rebuildMetas = [&](const Addr curScript) -> bool {
            metasBuf.clear();
            snapshotOrigBytecodeMap(origBcMap);
            JsHook::ScriptCapture::collectSfisFromScriptInto(abi, curScript, sfisBuf);
            buildScriptSfiMetas(sfisBuf, origBcMap, metasBuf);
            return !metasBuf.empty();
        };

        if (!rebuildMetas(scriptAddr)) {
            return;
        }
        bool sfisStale = false;

        for (std::size_t wi = 0; wi < watchers.size(); ++wi) {
            const auto& res = watchers[wi];
            if (sfisStale) {
                const Addr liveScript = JsHook::V8AbiLayout::unwrapLocal(rootedScript);
                if (!JsHook::V8AbiLayout::isHeapObject(liveScript) || !rebuildMetas(liveScript)) {
                    return;
                }
                sfisStale = false;
            }

            std::vector<JsHook::FunctionIr> matchedFns;
            matchQueryInMetas(
                    metasBuf,
                    res->query,
                    watcherPreps[wi],
                    res->query.policy == JsHook::MatchPolicy::First,
                    nullptr,
                    matchedFns);
            if (matchedFns.empty()) {
                continue;
            }
            if (res->query.policy == JsHook::MatchPolicy::Unique && matchedFns.size() > 1) {
                continue;
            }

            std::vector<v8::Global<v8::Value>> rootedSfis;
            rootedSfis.reserve(matchedFns.size());
            for (const auto& fn: matchedFns) {
                rootedSfis.emplace_back(iso, JsHook::V8AbiLayout::wrapAddress(iso, fn.sfi));
            }

            for (auto& gSfi: rootedSfis) {
                const Addr liveSfi = JsHook::V8AbiLayout::unwrapLocal(gSfi.Get(iso));
                gSfi.Reset();
                if (!JsHook::V8AbiLayout::isHeapObject(liveSfi)) {
                    continue;
                }
                sfisStale = true;
                if (res->kind == ResourceKind::InlineDetour) {
                    JsHook::DetourSpec spec{};
                    spec.owner        = res->owner;
                    spec.priority     = res->priority;
                    spec.enabled      = res->enabled;
                    spec.nativeDetour = res->nativeDetour;
                    spec.ownerContext = context;
                    if (!res->jsDetour.IsEmpty()) {
                        spec.jsDetour = res->jsDetour.Get(iso);
                    }
                    if (auto id = trampMgr.addDetour(context, liveSfi, spec, {}, /*deoptExisting=*/false)) {
                        std::lock_guard lock(mutex);
                        res->subIds.push_back(*id);
                    }
                } else {
                    const auto plan = materializePatchPlan(res);
                    if (auto id = rewriter.addPatch(context, liveSfi, plan, {}, /*deoptExisting=*/false)) {
                        std::lock_guard lock(mutex);
                        res->subIds.push_back(*id);
                    }
                }
            }
        }
    }
};

JsHookRuntime::JsHookRuntime() : mImpl(std::make_unique<Impl>()) {}

JsHookRuntime::~JsHookRuntime() {
    detachIsolate();
    if (gCurrentRuntime.load(std::memory_order_acquire) == this) {
        gCurrentRuntime.store(nullptr, std::memory_order_release);
    }
}

auto JsHookRuntime::Current() noexcept -> JsHookRuntime* {
    return gCurrentRuntime.load(std::memory_order_acquire);
}

void JsHookRuntime::SetCurrent(JsHookRuntime* instance) noexcept {
    gCurrentRuntime.store(instance, std::memory_order_release);
}

auto JsHookRuntime::onLoad() -> Expected<void> {
    SetCurrent(this);
    return {};
}

auto JsHookRuntime::onUnload() -> Expected<void> {
    detachIsolate();
    if (gCurrentRuntime.load(std::memory_order_acquire) == this) {
        gCurrentRuntime.store(nullptr, std::memory_order_release);
    }
    return {};
}

auto JsHookRuntime::onEnable() -> Expected<void> {
    return {};
}

auto JsHookRuntime::onDisable() -> Expected<void> {
    detachIsolate();
    return {};
}

auto JsHookRuntime::ensureAttached(v8::Isolate*                 isolate,
                                   const v8::Local<v8::Context> context,
                                   const bool                   installCompilerHooks) -> Expected<void> {
    if (isolate == nullptr || context.IsEmpty()) {
        return Unexpected(MakeRuntimeError("JsHookRuntime::ensureAttached: isolate or context is null",
                                           CommonErrorCode::InvalidArgument));
    }
    if (mImpl->ready && mImpl->isolate == isolate) {
        return {};
    }

    const v8::HandleScope    scope(isolate);
    const v8::Context::Scope ctxScope(context);

    auto abiRes = JsHook::V8AbiProbe::calibrate(isolate, context);
    if (!abiRes)
        return Unexpected(abiRes.error());
    auto tblRes = JsHook::IgnitionTable::calibrate(isolate, context, *abiRes);
    if (!tblRes)
        return Unexpected(tblRes.error());

    mImpl->isolate = isolate;
    mImpl->defaultContext.Reset(isolate, context);
    mImpl->abi   = std::move(*abiRes);
    mImpl->table = std::move(*tblRes);

    mImpl->deoptGate.attach(isolate, &mImpl->abi);

    if (auto r = mImpl->trampMgr.initialize(isolate, context, &mImpl->abi, &mImpl->deoptGate, &mImpl->table, false);
        !r) {
        mImpl->deoptGate.detach();
        return Unexpected(r.error());
    }
    if (auto r = mImpl->rewriter.initialize(
                isolate, context, &mImpl->abi, &mImpl->table, &mImpl->deoptGate, &mImpl->trampMgr, false);
        !r) {
        mImpl->trampMgr.shutdown();
        mImpl->deoptGate.detach();
        return Unexpected(r.error());
    }

    isolate->LowMemoryNotification();

    mImpl->capture.attachIsolate(
            isolate,
            &mImpl->abi,
            [impl = mImpl.get()](v8::Isolate* iso, const Addr scriptAddr, const v8::Local<v8::Context> scriptCtx) {
                impl->onScriptCompiled(iso, scriptAddr, scriptCtx);
            });
    if (installCompilerHooks) {
        (void) mImpl->capture.installCompilerHooks();
    }

    mImpl->ready = true;
    mImpl->aliveFlag->store(true, std::memory_order_release);
    SetCurrent(this);
    return {};
}

void JsHookRuntime::detachIsolate() const noexcept {
    if (!mImpl) {
        return;
    }
    if (mImpl->aliveFlag) {
        mImpl->aliveFlag->store(false, std::memory_order_release);
    }
    if (!mImpl->ready) {
        return;
    }
    mImpl->ready = false;
    mImpl->capture.uninstallCompilerHooks();
    if (mImpl->isolate != nullptr) {
        mImpl->capture.detachIsolate(mImpl->isolate);
    }
    {
        std::lock_guard lock(mImpl->mutex);
        for (auto& res: mImpl->resources | std::views::values) {
            if (res) {
                res->removed  = true;
                res->watching = false;
                ResetManagedResourceHandles(*res);
            }
        }
        mImpl->resources.clear();
        mImpl->activeWatchCount.store(0, std::memory_order_release);
    }
    mImpl->rewriter.shutdown();
    mImpl->trampMgr.shutdown();
    mImpl->deoptGate.detach();
    mImpl->defaultContext.Reset();
    for (auto& g: mImpl->discoveredContexts) {
        g.Reset();
    }
    mImpl->discoveredContexts.clear();
    mImpl->isolate = nullptr;
}

bool JsHookRuntime::isReady() const noexcept {
    return mImpl && mImpl->ready;
}

auto JsHookRuntime::status() const -> JsHookRuntimeStatus {
    JsHookRuntimeStatus st{};
    if (!mImpl || !mImpl->ready) {
        return st;
    }
    st.ready               = true;
    st.compilerHooked      = mImpl->capture.isCompilerHooked();
    st.completeSizeTable   = mImpl->table.hasCompleteSizeTable();
    st.calibratedSemantics = mImpl->table.calibratedSemanticCount();
    st.trackedScripts      = mImpl->capture.snapshotLiveScripts(mImpl->isolate).size();
    st.hookedSfis          = mImpl->trampMgr.activeHookedSfiCount();
    st.activeDetours       = mImpl->trampMgr.totalDetourCount();
    st.activePatches       = mImpl->rewriter.activePatchCount();
    st.abiSummary          = mImpl->abi.summary();
    {
        std::lock_guard lock(mImpl->mutex);
        for (const auto& [id, res]: mImpl->resources) {
            if (res && res->watching && !res->removed && res->enabled) {
                ++st.activeWatches;
            }
        }
    }
    return st;
}

auto JsHookRuntime::discoverScripts(const v8::Local<v8::Context> context) const -> std::size_t {
    if (!mImpl || !mImpl->ready) {
        return 0;
    }
    const auto ctx = mImpl->resolveContext(context);
    if (ctx.IsEmpty()) {
        return 0;
    }
    std::erase_if(mImpl->discoveredContexts, [](const v8::Global<v8::Context>& g) { return g.IsEmpty(); });
    bool seenCtx = false;
    for (const auto& g: mImpl->discoveredContexts) {
        if (g.Get(mImpl->isolate) == ctx) {
            seenCtx = true;
            break;
        }
    }
    if (!seenCtx) {
        auto& slot = mImpl->discoveredContexts.emplace_back(mImpl->isolate, ctx);
        slot.SetWeak();
    }
    const auto scripts = mImpl->deoptGate.discoverLiveScripts(mImpl->isolate, ctx);
    for (const Addr sc: scripts) {
        mImpl->capture.trackScript(mImpl->isolate, sc, ctx);
    }
    return scripts.size();
}

auto JsHookRuntime::search(const v8::Local<v8::Context> context, const JsHook::TargetQuery& query) const
        -> Expected<std::vector<JsHook::FunctionIr>> {
    if (!mImpl || !mImpl->ready) {
        return Unexpected(MakeRuntimeError("JsHookRuntime is not attached to a V8 isolate"));
    }
    const v8::HandleScope scope(mImpl->isolate);
    const auto            ctx = mImpl->resolveContext(context);
    mImpl->ensureInitialScriptsDiscovered(ctx);
    const auto prep    = mImpl->prepareNeedles(query);
    const auto scripts = mImpl->capture.snapshotLiveScripts(mImpl->isolate, ctx);
    return mImpl->matchQueryInScripts(scripts, query, prep, false);
}

auto JsHookRuntime::inspectFunction(const v8::Local<v8::Context> context, const v8::Local<v8::Function> fn) const
        -> Expected<JsHook::InspectReport> {
    if (!mImpl || !mImpl->ready) {
        return Unexpected(MakeRuntimeError("JsHookRuntime is not attached to a V8 isolate"));
    }
    if (fn.IsEmpty()) {
        return Unexpected(MakeRuntimeError("JsHookRuntime::inspectFunction: function is empty",
                                           CommonErrorCode::InvalidArgument));
    }
    const v8::HandleScope scope(mImpl->isolate);
    const auto            ctx = mImpl->resolveContext(context);
    mImpl->capture.trackFunction(mImpl->isolate, fn);

    const Addr sfi   = mImpl->abi.readJsFunctionSfi(JsHook::V8AbiLayout::unwrapLocal(fn));
    auto       irRes = JsHook::IgnitionIrLifter::lift(
            mImpl->isolate, mImpl->abi, mImpl->table, sfi, mImpl->resolveSemanticBytecode(sfi));
    if (!irRes) {
        return Unexpected(irRes.error());
    }

    std::vector<std::pair<Addr, Addr>> parentMap;
    const auto                         corpus = mImpl->buildCorpus(ctx, parentMap);
    const auto                         sig    = JsHook::SemanticMatcher::suggestUniqueSignature(*irRes, corpus);
    std::size_t                        hits   = 0;
    for (const auto& c: corpus) {
        if (JsHook::SemanticMatcher::matchesQuery(c, sig, corpus, parentMap))
            ++hits;
    }

    JsHook::InspectReport report{};
    report.ir                 = std::move(*irRes);
    report.irText             = JsHook::IgnitionIrLifter::formatText(report.ir);
    report.suggestedSignature = sig;
    report.corpusSize         = corpus.size();
    report.signatureIsUnique  = hits == 1;
    return report;
}

auto JsHookRuntime::inspectQuery(const v8::Local<v8::Context> context, const JsHook::TargetQuery& query) const
        -> Expected<JsHook::InspectReport> {
    if (!mImpl || !mImpl->ready) {
        return Unexpected(MakeRuntimeError("JsHookRuntime is not attached to a V8 isolate"));
    }
    const v8::HandleScope              scope(mImpl->isolate);
    const auto                         ctx = mImpl->resolveContext(context);
    std::vector<std::pair<Addr, Addr>> parentMap;
    const auto                         corpus = mImpl->buildCorpus(ctx, parentMap);

    const JsHook::FunctionIr* target = nullptr;
    for (const auto& fn: corpus) {
        if (JsHook::SemanticMatcher::matchesQuery(fn, query, corpus, parentMap)) {
            target = &fn;
            break;
        }
    }
    if (target == nullptr) {
        return Unexpected(
                MakeRuntimeError("JsHookRuntime::inspectQuery: no matching function found", CommonErrorCode::NotFound));
    }

    const auto  sig  = JsHook::SemanticMatcher::suggestUniqueSignature(*target, corpus);
    std::size_t hits = 0;
    for (const auto& c: corpus) {
        if (JsHook::SemanticMatcher::matchesQuery(c, sig, corpus, parentMap))
            ++hits;
    }

    JsHook::InspectReport report{};
    report.ir                 = *target;
    report.irText             = JsHook::IgnitionIrLifter::formatText(*target);
    report.suggestedSignature = sig;
    report.corpusSize         = corpus.size();
    report.signatureIsUnique  = (hits == 1);
    return report;
}

auto JsHookRuntime::createInlineHook(const v8::Local<v8::Context>  context,
                                     const v8::Local<v8::Function> targetFn,
                                     const JsHook::DetourSpec&     spec) const -> Expected<ResourceId> {
    if (!mImpl || !mImpl->ready) {
        return Unexpected(MakeRuntimeError("JsHookRuntime is not attached to a V8 isolate"));
    }
    if (targetFn.IsEmpty()) {
        return Unexpected(MakeRuntimeError("JsHookRuntime::createInlineHook: target function is empty",
                                           CommonErrorCode::InvalidArgument));
    }
    const v8::HandleScope scope(mImpl->isolate);
    const auto            ctx = mImpl->resolveContext(context);
    mImpl->capture.trackFunction(mImpl->isolate, targetFn);

    const Addr sfi = mImpl->abi.readJsFunctionSfi(JsHook::V8AbiLayout::unwrapLocal(targetFn));
    auto       sub = mImpl->trampMgr.addDetour(ctx, sfi, spec, targetFn, true);
    if (!sub) {
        return Unexpected(sub.error());
    }

    auto res      = std::make_shared<ManagedResource>();
    res->id       = mImpl->nextResId.fetch_add(1, std::memory_order_acq_rel);
    res->kind     = ResourceKind::InlineDetour;
    res->owner    = spec.owner;
    res->enabled  = spec.enabled;
    res->watching = false;
    res->subIds.push_back(*sub);

    std::lock_guard lock(mImpl->mutex);
    mImpl->resources.emplace(res->id, res);
    return res->id;
}

auto JsHookRuntime::createInlineHook(const v8::Local<v8::Context> context,
                                     const JsHook::TargetQuery&   query,
                                     const JsHook::DetourSpec&    spec,
                                     const bool                   watchFutureScripts) const -> Expected<ResourceId> {
    if (!mImpl || !mImpl->ready) {
        return Unexpected(MakeRuntimeError("JsHookRuntime is not attached to a V8 isolate"));
    }
    const v8::HandleScope scope(mImpl->isolate);
    const auto            ctx = mImpl->resolveContext(context);
    mImpl->ensureInitialScriptsDiscovered(ctx);
    const auto prep    = mImpl->prepareNeedles(query);
    const auto scripts = mImpl->capture.snapshotLiveScripts(mImpl->isolate, ctx);
    const auto matchedIrs =
            mImpl->matchQueryInScripts(scripts, query, prep, query.policy == JsHook::MatchPolicy::First);

    if (query.policy == JsHook::MatchPolicy::Unique && matchedIrs.size() > 1) {
        return Unexpected(MakeRuntimeError(std::format(
                "JsHookRuntime::createInlineHook: query '{}' matched {} functions (expected Unique=1); candidates: {}",
                query.label,
                matchedIrs.size(),
                FormatTopKCandidates(matchedIrs))));
    }
    if (matchedIrs.empty() && !watchFutureScripts) {
        return Unexpected(MakeRuntimeError(
                std::format("JsHookRuntime::createInlineHook: no live function matched query '{}'", query.label),
                CommonErrorCode::NotFound));
    }

    std::vector<v8::Global<v8::Value>> rooted;
    rooted.reserve(matchedIrs.size());
    for (const auto& fn: matchedIrs) {
        rooted.emplace_back(mImpl->isolate, JsHook::V8AbiLayout::wrapAddress(mImpl->isolate, fn.sfi));
    }

    bool batchDeopted = false;
    if (rooted.size() > 1 && !ctx.IsEmpty()) {
        mImpl->deoptGate.drainPendingBaselineInstall(mImpl->isolate, ctx);
        std::vector<Addr> batchSfis;
        batchSfis.reserve(rooted.size());
        for (const auto& gSfi: rooted) {
            if (const Addr a = JsHook::V8AbiLayout::unwrapLocal(gSfi.Get(mImpl->isolate));
                JsHook::V8AbiLayout::isHeapObject(a) && mImpl->trampMgr.needsHeapDeoptForSfi(a)) {
                batchSfis.push_back(a);
            }
        }
        if (batchSfis.size() > 1) {
            (void) mImpl->deoptGate.deoptimizeForSfis(mImpl->isolate, ctx, batchSfis, true);
            batchDeopted = true;
        }
    }

    JsHook::DetourSpec effectiveSpec = spec;
    if (effectiveSpec.ownerContext.IsEmpty() && !ctx.IsEmpty()) {
        effectiveSpec.ownerContext = ctx;
    }

    std::vector<std::uint64_t> installedIds;
    installedIds.reserve(rooted.size());
    for (auto& gSfi: rooted) {
        const Addr liveSfi = JsHook::V8AbiLayout::unwrapLocal(gSfi.Get(mImpl->isolate));
        gSfi.Reset();
        auto id = mImpl->trampMgr.addDetour(ctx, liveSfi, effectiveSpec, {}, !batchDeopted);
        if (!id) {
            for (const auto prev: installedIds) {
                (void) mImpl->trampMgr.removeDetour(ctx, prev);
            }
            return Unexpected(id.error());
        }
        installedIds.push_back(*id);
    }

    auto res          = std::make_shared<ManagedResource>();
    res->id           = mImpl->nextResId.fetch_add(1, std::memory_order_acq_rel);
    res->kind         = ResourceKind::InlineDetour;
    res->owner        = spec.owner;
    res->enabled      = spec.enabled;
    res->watching     = watchFutureScripts;
    res->subIds       = std::move(installedIds);
    res->query        = query;
    res->priority     = spec.priority;
    res->nativeDetour = spec.nativeDetour;
    if (!ctx.IsEmpty()) {
        res->hasOwnerContext = true;
        res->weakOwnerContext.Reset(mImpl->isolate, ctx);
        res->weakOwnerContext.SetWeak();
    }
    if (watchFutureScripts) {
        mImpl->populateCachedNeedles(*res);
    }
    if (!spec.jsDetour.IsEmpty()) {
        res->jsDetour.Reset(mImpl->isolate, spec.jsDetour);
    }

    std::lock_guard lock(mImpl->mutex);
    mImpl->resources.emplace(res->id, res);
    mImpl->refreshActiveWatchCountLocked();
    return res->id;
}

auto JsHookRuntime::createInlineHooksBatch(const v8::Local<v8::Context>               context,
                                           const std::vector<BatchInlineHookRequest>& requests) const
        -> Expected<std::vector<ResourceId>> {
    if (!mImpl || !mImpl->ready) {
        return Unexpected(MakeRuntimeError("JsHookRuntime is not attached to a V8 isolate"));
    }
    if (requests.empty()) {
        return std::vector<ResourceId>{};
    }

    const v8::HandleScope scope(mImpl->isolate);
    const auto            ctx = mImpl->resolveContext(context);
    mImpl->ensureInitialScriptsDiscovered(ctx);

    const std::size_t                            nReq = requests.size();
    std::vector<Impl::PreparedNeedles>           preps;
    std::vector<std::vector<JsHook::FunctionIr>> allMatches(nReq);
    std::vector<std::unordered_set<Addr>>        seenPerReq(nReq);
    preps.reserve(nReq);
    for (const auto& req: requests) {
        preps.push_back(mImpl->prepareNeedles(req.query));
    }

    std::vector<std::pair<Addr, Addr>> origBcMap;
    mImpl->snapshotOrigBytecodeMap(origBcMap);
    const auto                       scripts = mImpl->capture.snapshotLiveScripts(mImpl->isolate, ctx);
    std::vector<Addr>                sfisBuf;
    std::vector<Impl::ScriptSfiMeta> metasBuf;
    sfisBuf.reserve(256);
    metasBuf.reserve(256);
    for (const Addr scriptAddr: scripts) {
        if (!JsHook::V8AbiLayout::isHeapObject(scriptAddr)) {
            continue;
        }
        std::string cachedScriptName;
        bool        readName = false;
        JsHook::ScriptCapture::collectSfisFromScriptInto(mImpl->abi, scriptAddr, sfisBuf);
        mImpl->buildScriptSfiMetas(sfisBuf, origBcMap, metasBuf);
        if (metasBuf.empty()) {
            continue;
        }
        for (std::size_t i = 0; i < nReq; ++i) {
            const auto& req = requests[i];
            if (req.query.policy == JsHook::MatchPolicy::First && !allMatches[i].empty()) {
                continue;
            }
            if (!req.query.scriptPattern.empty()) {
                if (!readName) {
                    cachedScriptName = mImpl->abi.readScriptName(mImpl->isolate, scriptAddr);
                    readName         = true;
                }
                if (!JsHook::SemanticMatcher::matchesGlob(cachedScriptName, req.query.scriptPattern)) {
                    continue;
                }
            }
            auto* const seenPtr = scripts.size() > 1 ? &seenPerReq[i] : nullptr;
            mImpl->matchQueryInMetas(metasBuf,
                                     req.query,
                                     preps[i],
                                     req.query.policy == JsHook::MatchPolicy::First,
                                     seenPtr,
                                     allMatches[i]);
        }
    }

    for (std::size_t i = 0; i < nReq; ++i) {
        const auto& req = requests[i];
        if (req.query.policy == JsHook::MatchPolicy::Unique && allMatches[i].size() > 1) {
            return Unexpected(MakeRuntimeError(std::format(
                    "JsHookRuntime::createInlineHooksBatch: query '{}' matched {} functions (expected Unique=1); "
                    "candidates: {}",
                    req.query.label,
                    allMatches[i].size(),
                    FormatTopKCandidates(allMatches[i]))));
        }
        if (allMatches[i].empty() && !req.watchFutureScripts) {
            return Unexpected(MakeRuntimeError(
                    std::format("JsHookRuntime::createInlineHooksBatch: no live function matched query '{}'",
                                req.query.label),
                    CommonErrorCode::NotFound));
        }
    }

    std::vector<std::vector<v8::Global<v8::Value>>> rootedPerReq(nReq);
    bool                                            anyMatched = false;
    for (std::size_t i = 0; i < nReq; ++i) {
        rootedPerReq[i].reserve(allMatches[i].size());
        for (const auto& fn: allMatches[i]) {
            rootedPerReq[i].emplace_back(mImpl->isolate, JsHook::V8AbiLayout::wrapAddress(mImpl->isolate, fn.sfi));
            anyMatched = true;
        }
    }

    if (anyMatched && !ctx.IsEmpty()) {
        mImpl->deoptGate.drainPendingBaselineInstall(mImpl->isolate, ctx);
        std::vector<Addr>        batchHotSfis;
        std::unordered_set<Addr> seenHotSfis;
        for (std::size_t i = 0; i < nReq; ++i) {
            for (const auto& gSfi: rootedPerReq[i]) {
                if (const Addr live = JsHook::V8AbiLayout::unwrapLocal(gSfi.Get(mImpl->isolate));
                    JsHook::V8AbiLayout::isHeapObject(live) && seenHotSfis.insert(live).second &&
                    mImpl->trampMgr.needsHeapDeoptForSfi(live)) {
                    batchHotSfis.push_back(live);
                }
            }
        }
        if (!batchHotSfis.empty()) {
            (void) mImpl->deoptGate.deoptimizeForSfis(mImpl->isolate, ctx, batchHotSfis, true);
        }
    }

    std::vector<ResourceId>                       outIds;
    std::vector<std::shared_ptr<ManagedResource>> createdResources;
    outIds.reserve(nReq);
    createdResources.reserve(nReq);

    auto rollbackAll = [&]() {
        for (const auto& r: createdResources) {
            for (const auto subId: r->subIds) {
                (void) mImpl->trampMgr.removeDetour(ctx, subId);
            }
            ResetManagedResourceHandles(*r);
        }
        for (auto& vec: rootedPerReq) {
            for (auto& g: vec) {
                g.Reset();
            }
        }
    };

    for (std::size_t i = 0; i < nReq; ++i) {
        const auto&        req           = requests[i];
        JsHook::DetourSpec effectiveSpec = req.spec;
        if (effectiveSpec.ownerContext.IsEmpty() && !ctx.IsEmpty()) {
            effectiveSpec.ownerContext = ctx;
        }

        std::vector<std::uint64_t> installedIds;
        installedIds.reserve(rootedPerReq[i].size());
        for (auto& gSfi: rootedPerReq[i]) {
            const Addr liveSfi = JsHook::V8AbiLayout::unwrapLocal(gSfi.Get(mImpl->isolate));
            gSfi.Reset();
            if (!JsHook::V8AbiLayout::isHeapObject(liveSfi)) {
                continue;
            }
            auto id = mImpl->trampMgr.addDetour(ctx, liveSfi, effectiveSpec, {}, false);
            if (!id) {
                for (const auto prev: installedIds) {
                    (void) mImpl->trampMgr.removeDetour(ctx, prev);
                }
                rollbackAll();
                return Unexpected(id.error());
            }
            installedIds.push_back(*id);
        }

        auto res          = std::make_shared<ManagedResource>();
        res->id           = mImpl->nextResId.fetch_add(1, std::memory_order_acq_rel);
        res->kind         = ResourceKind::InlineDetour;
        res->owner        = req.spec.owner;
        res->enabled      = req.spec.enabled;
        res->watching     = req.watchFutureScripts;
        res->subIds       = std::move(installedIds);
        res->query        = req.query;
        res->priority     = req.spec.priority;
        res->nativeDetour = req.spec.nativeDetour;
        if (!ctx.IsEmpty()) {
            res->hasOwnerContext = true;
            res->weakOwnerContext.Reset(mImpl->isolate, ctx);
            res->weakOwnerContext.SetWeak();
        }
        if (req.watchFutureScripts) {
            mImpl->populateCachedNeedles(*res);
        }
        if (!req.spec.jsDetour.IsEmpty()) {
            res->jsDetour.Reset(mImpl->isolate, req.spec.jsDetour);
        }
        outIds.push_back(res->id);
        createdResources.push_back(std::move(res));
    }

    {
        std::lock_guard lock(mImpl->mutex);
        for (auto& res: createdResources) {
            mImpl->resources.emplace(res->id, std::move(res));
        }
        mImpl->refreshActiveWatchCountLocked();
    }
    return outIds;
}

auto JsHookRuntime::createBytecodePatch(const v8::Local<v8::Context>  context,
                                        const v8::Local<v8::Function> targetFn,
                                        const JsHook::PatchPlan&      plan) const -> Expected<ResourceId> {
    if (!mImpl || !mImpl->ready) {
        return Unexpected(MakeRuntimeError("JsHookRuntime is not attached to a V8 isolate"));
    }
    if (targetFn.IsEmpty()) {
        return Unexpected(MakeRuntimeError("JsHookRuntime::createBytecodePatch: target function is empty",
                                           CommonErrorCode::InvalidArgument));
    }
    const v8::HandleScope scope(mImpl->isolate);
    const auto            ctx = mImpl->resolveContext(context);
    mImpl->capture.trackFunction(mImpl->isolate, targetFn);

    const Addr sfi = mImpl->abi.readJsFunctionSfi(JsHook::V8AbiLayout::unwrapLocal(targetFn));
    auto       sub = mImpl->rewriter.addPatch(ctx, sfi, plan, targetFn, true);
    if (!sub) {
        return Unexpected(sub.error());
    }

    auto res      = std::make_shared<ManagedResource>();
    res->id       = mImpl->nextResId.fetch_add(1, std::memory_order_acq_rel);
    res->kind     = ResourceKind::BytecodePatch;
    res->owner    = plan.owner;
    res->enabled  = plan.enabled;
    res->watching = false;
    res->subIds.push_back(*sub);

    std::lock_guard lock(mImpl->mutex);
    mImpl->resources.emplace(res->id, res);
    return res->id;
}

auto JsHookRuntime::createBytecodePatch(const v8::Local<v8::Context> context,
                                        const JsHook::TargetQuery&   query,
                                        const JsHook::PatchPlan&     plan,
                                        const bool                   watchFutureScripts) const -> Expected<ResourceId> {
    if (!mImpl || !mImpl->ready) {
        return Unexpected(MakeRuntimeError("JsHookRuntime is not attached to a V8 isolate"));
    }
    const v8::HandleScope scope(mImpl->isolate);
    const auto            ctx = mImpl->resolveContext(context);
    mImpl->ensureInitialScriptsDiscovered(ctx);
    const auto prep    = mImpl->prepareNeedles(query);
    const auto scripts = mImpl->capture.snapshotLiveScripts(mImpl->isolate, ctx);
    const auto matchedIrs =
            mImpl->matchQueryInScripts(scripts, query, prep, query.policy == JsHook::MatchPolicy::First);

    if (query.policy == JsHook::MatchPolicy::Unique && matchedIrs.size() > 1) {
        return Unexpected(MakeRuntimeError(std::format("JsHookRuntime::createBytecodePatch: query '{}' matched {} "
                                                       "functions (expected Unique=1); candidates: {}",
                                                       query.label,
                                                       matchedIrs.size(),
                                                       FormatTopKCandidates(matchedIrs))));
    }
    if (matchedIrs.empty() && !watchFutureScripts) {
        return Unexpected(MakeRuntimeError(
                std::format("JsHookRuntime::createBytecodePatch: no live function matched query '{}'", query.label),
                CommonErrorCode::NotFound));
    }

    std::vector<v8::Global<v8::Value>> rooted;
    rooted.reserve(matchedIrs.size());
    for (const auto& fn: matchedIrs) {
        rooted.emplace_back(mImpl->isolate, JsHook::V8AbiLayout::wrapAddress(mImpl->isolate, fn.sfi));
    }

    std::vector<std::uint64_t> installedIds;
    installedIds.reserve(rooted.size());
    for (auto& gSfi: rooted) {
        const Addr liveSfi = JsHook::V8AbiLayout::unwrapLocal(gSfi.Get(mImpl->isolate));
        gSfi.Reset();
        auto id = mImpl->rewriter.addPatch(ctx, liveSfi, plan, {}, true);
        if (!id) {
            for (const auto prev: installedIds) {
                (void) mImpl->rewriter.removePatch(ctx, prev);
            }
            return Unexpected(id.error());
        }
        installedIds.push_back(*id);
    }

    auto res      = std::make_shared<ManagedResource>();
    res->id       = mImpl->nextResId.fetch_add(1, std::memory_order_acq_rel);
    res->kind     = ResourceKind::BytecodePatch;
    res->owner    = plan.owner;
    res->enabled  = plan.enabled;
    res->watching = watchFutureScripts;
    res->subIds   = std::move(installedIds);
    res->query    = query;
    if (!ctx.IsEmpty()) {
        res->hasOwnerContext = true;
        res->weakOwnerContext.Reset(mImpl->isolate, ctx);
        res->weakOwnerContext.SetWeak();
    }

    if (watchFutureScripts) {
        mImpl->populateCachedNeedles(*res);
        res->patchOps.reserve(plan.ops.size());
        for (const auto& [kind,
                          opIndex,
                          pattern,
                          occurrence,
                          matchStr,
                          replaceStr,
                          matchNum,
                          replaceNum,
                          boolParam,
                          callDetour,
                          jsCallDetour,
                          probeCallback,
                          jsProbeCallback]: plan.ops) {
            StoredWatchOp sw{};
            sw.kind          = kind;
            sw.opIndex       = opIndex;
            sw.pattern       = pattern;
            sw.occurrence    = occurrence;
            sw.matchStr      = matchStr;
            sw.replaceStr    = replaceStr;
            sw.matchNum      = matchNum;
            sw.replaceNum    = replaceNum;
            sw.boolParam     = boolParam;
            sw.callDetour    = callDetour;
            sw.probeCallback = probeCallback;
            if (!jsCallDetour.IsEmpty())
                sw.jsCallDetour.Reset(mImpl->isolate, jsCallDetour);
            if (!jsProbeCallback.IsEmpty())
                sw.jsProbeCallback.Reset(mImpl->isolate, jsProbeCallback);
            res->patchOps.push_back(std::move(sw));
        }
    }

    std::lock_guard lock(mImpl->mutex);
    mImpl->resources.emplace(res->id, res);
    mImpl->refreshActiveWatchCountLocked();
    return res->id;
}

auto JsHookRuntime::enableResource(const v8::Local<v8::Context> context, const ResourceId id) const -> Expected<void> {
    if (!mImpl || !mImpl->ready) {
        return Unexpected(MakeRuntimeError("JsHookRuntime is not ready"));
    }
    std::shared_ptr<ManagedResource> res;
    std::vector<std::uint64_t>       subs;
    {
        std::lock_guard lock(mImpl->mutex);
        const auto      it = mImpl->resources.find(id);
        if (it == mImpl->resources.end() || !it->second || it->second->removed) {
            return Unexpected(MakeRuntimeError("Invalid JS hook resource handle", CommonErrorCode::InvalidArgument));
        }
        res          = it->second;
        res->enabled = true;
        subs         = res->subIds;
        mImpl->refreshActiveWatchCountLocked();
    }
    const v8::HandleScope scope(mImpl->isolate);
    const auto            ctx = mImpl->resolveContext(context);
    for (const auto subId: subs) {
        auto r = res->kind == ResourceKind::InlineDetour ? mImpl->trampMgr.enableDetour(ctx, subId)
                                                         : mImpl->rewriter.enablePatch(ctx, subId);
        if (!r)
            return r;
    }
    return {};
}

auto JsHookRuntime::disableResource(const v8::Local<v8::Context> context, const ResourceId id) const -> Expected<void> {
    if (!mImpl || !mImpl->ready) {
        return Unexpected(MakeRuntimeError("JsHookRuntime is not ready"));
    }
    std::shared_ptr<ManagedResource> res;
    std::vector<std::uint64_t>       subs;
    {
        std::lock_guard lock(mImpl->mutex);
        const auto      it = mImpl->resources.find(id);
        if (it == mImpl->resources.end() || !it->second || it->second->removed) {
            return Unexpected(MakeRuntimeError("Invalid JS hook resource handle", CommonErrorCode::InvalidArgument));
        }
        res          = it->second;
        res->enabled = false;
        subs         = res->subIds;
        mImpl->refreshActiveWatchCountLocked();
    }
    const v8::HandleScope scope(mImpl->isolate);
    const auto            ctx = mImpl->resolveContext(context);
    for (const auto subId: subs) {
        auto r = res->kind == ResourceKind::InlineDetour ? mImpl->trampMgr.disableDetour(ctx, subId)
                                                         : mImpl->rewriter.disablePatch(ctx, subId);
        if (!r)
            return r;
    }
    return {};
}

auto JsHookRuntime::removeResource(const v8::Local<v8::Context> context, const ResourceId id) const -> Expected<void> {
    if (!mImpl || !mImpl->ready) {
        return {};
    }
    std::shared_ptr<ManagedResource> res;
    std::vector<std::uint64_t>       subs;
    {
        std::lock_guard lock(mImpl->mutex);
        const auto      it = mImpl->resources.find(id);
        if (it == mImpl->resources.end())
            return {};
        res = std::move(it->second);
        mImpl->resources.erase(it);
        if (res) {
            res->enabled  = false;
            res->removed  = true;
            res->watching = false;
            subs.swap(res->subIds);
        }
        mImpl->refreshActiveWatchCountLocked();
    }
    if (!res)
        return {};
    const v8::HandleScope scope(mImpl->isolate);
    const auto            ctx = mImpl->resolveContext(context);
    for (const auto subId: subs) {
        if (res->kind == ResourceKind::InlineDetour)
            (void) mImpl->trampMgr.removeDetour(ctx, subId);
        else
            (void) mImpl->rewriter.removePatch(ctx, subId);
    }
    ResetManagedResourceHandles(*res);
    return {};
}

bool JsHookRuntime::isResourceEnabled(const ResourceId id) const noexcept {
    if (!mImpl || !mImpl->ready) {
        return false;
    }
    std::lock_guard lock(mImpl->mutex);
    if (const auto it = mImpl->resources.find(id); it != mImpl->resources.end() && it->second) {
        return !it->second->removed && it->second->enabled;
    }
    return false;
}

void JsHookRuntime::clearPluginResources(const std::string_view owner) {
    if (!mImpl || !mImpl->ready || owner.empty()) {
        return;
    }
    const v8::HandleScope scope(mImpl->isolate);
    clearPluginResources(mImpl->resolveContext({}), owner);
}

void JsHookRuntime::clearPluginResources(const v8::Local<v8::Context> context, const std::string_view owner) const {
    if (!mImpl || !mImpl->ready || owner.empty()) {
        return;
    }
    std::vector<ResourceId> ids;
    {
        std::lock_guard lock(mImpl->mutex);
        for (const auto& [id, res]: mImpl->resources) {
            if (res && res->owner == owner)
                ids.push_back(id);
        }
    }
    for (const auto id: ids) {
        (void) removeResource(context, id);
    }
    const v8::HandleScope scope(mImpl->isolate);
    const auto            ctx = mImpl->resolveContext(context);
    mImpl->trampMgr.removeAllForOwner(ctx, owner);
    mImpl->rewriter.removeAllForOwner(ctx, owner);
}

auto JsHookRuntime::abi() const noexcept -> const JsHook::V8AbiLayout* {
    return (mImpl && mImpl->ready) ? &mImpl->abi : nullptr;
}

auto JsHookRuntime::ignitionTable() const noexcept -> const JsHook::IgnitionTable* {
    return (mImpl && mImpl->ready) ? &mImpl->table : nullptr;
}

auto JsHookRuntime::aliveToken() const noexcept -> std::shared_ptr<std::atomic<bool>> {
    return mImpl ? mImpl->aliveFlag : nullptr;
}

} // namespace CloverNT::Core::Subsystems
