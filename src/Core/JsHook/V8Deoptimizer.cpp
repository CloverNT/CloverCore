#include <CloverNT/Core/JsHook/ScriptCapture.hpp>
#include <CloverNT/Core/JsHook/V8Deoptimizer.hpp>

#if __has_include(<QQNT/v8-profiler.h>)
    #include <QQNT/v8-profiler.h>
#elif __has_include(<v8-profiler.h>)
    #include <v8-profiler.h>
#endif

#include <atomic>
#include <chrono>
#include <cstring>
#include <thread>
#include <unordered_set>
#include <vector>

#if defined(CloverNT_SYSTEM_WINDOWS)
    #ifndef WIN32_LEAN_AND_MEAN
        #define WIN32_LEAN_AND_MEAN
    #endif
    #ifndef NOMINMAX
        #define NOMINMAX
    #endif
    #include <Windows.h>
#elif defined(CloverNT_SYSTEM_MACOS)
    #include <mach/mach.h>
    #include <mach/mach_vm.h>
#elif defined(CloverNT_SYSTEM_LINUX)
    #include <fcntl.h>
    #include <string>
    #include <string_view>
    #include <unistd.h>
#endif

namespace CloverNT::Core::JsHook {

namespace {

    using Addr = v8::internal::Address;

    [[nodiscard]] bool HasLiveFeedbackVector(const V8AbiLayout& abi, const Addr functionAddr) noexcept {
        if (abi.instanceTypeFeedbackVector == 0 || abi.feedbackCellValueOffset < 0) {
            return true;
        }
        const Addr cell = abi.readJsFunctionFeedbackCell(functionAddr);
        const Addr val  = V8AbiLayout::isHeapObject(cell) ? abi.readTaggedMain(cell, abi.feedbackCellValueOffset) : 0;
        return V8AbiLayout::isHeapObject(val) && abi.readInstanceTypeFast(val) == abi.instanceTypeFeedbackVector;
    }

    [[nodiscard]] bool ExtractFunctionAndSfi(const V8AbiLayout&          abi,
                                             const v8::Local<v8::Object> object,
                                             Addr&                       outFunction,
                                             Addr&                       outSfi) noexcept {
        if (object.IsEmpty()) {
            return false;
        }
        const Addr functionAddr = V8AbiLayout::unwrapLocal(object);
        if (!V8AbiLayout::isHeapObject(functionAddr) ||
            abi.readInstanceTypeFast(functionAddr) != abi.instanceTypeJsFunction) {
            return false;
        }
        const Addr sfi = abi.readJsFunctionSfi(functionAddr);
        if (!V8AbiLayout::isHeapObject(sfi) || abi.readInstanceTypeFast(sfi) != abi.instanceTypeSfi) {
            return false;
        }
        outFunction = functionAddr;
        outSfi      = sfi;
        return true;
    }

    class DeoptimizationQueryPredicate final : public v8::QueryObjectPredicate {
    public:
        DeoptimizationQueryPredicate(v8::Isolate*                      isolate,
                                     const V8AbiLayout*                abi,
                                     const v8::LocalVector<v8::Value>& rootedTargetSfis,
                                     const bool                        resetJitCallers)
            : mIsolate(isolate), mAbi(abi), mResetJitCallers(resetJitCallers) {
            mTargetSfiSet.reserve(rootedTargetSfis.size() * 2 + 1);
            for (const auto& rootedTarget: rootedTargetSfis) {
                if (!rootedTarget.IsEmpty()) {
                    const Addr sfi = V8AbiLayout::unwrapLocal(rootedTarget);
                    if (V8AbiLayout::isHeapObject(sfi)) {
                        mTargetSfiSet.insert(sfi);
                    }
                }
            }
        }

        bool Filter(const v8::Local<v8::Object> object) override {
            if (mIsolate == nullptr || mAbi == nullptr) {
                return false;
            }
            Addr functionAddr = 0;
            Addr sfi          = 0;
            if (!ExtractFunctionAndSfi(*mAbi, object, functionAddr, sfi)) {
                return false;
            }
            if (mTargetSfiSet.contains(sfi)) {
                collectedTargetFunctions.emplace_back(mIsolate, object);
                return false;
            }
            if (mResetJitCallers && mAbi->isJsFunctionJitCompiled(functionAddr) &&
                HasLiveFeedbackVector(*mAbi, functionAddr) && mAbi->readSfiBytecodeArray(sfi) != 0) {
                collectedJitCallers.emplace_back(mIsolate, object);
            }
            return false;
        }

        std::vector<v8::Global<v8::Object>> collectedTargetFunctions;
        std::vector<v8::Global<v8::Object>> collectedJitCallers;

    private:
        v8::Isolate*             mIsolate{nullptr};
        const V8AbiLayout*       mAbi{nullptr};
        std::unordered_set<Addr> mTargetSfiSet;
        bool                     mResetJitCallers{false};
    };

    class ScriptDiscoveryPredicate final : public v8::QueryObjectPredicate {
    public:
        ScriptDiscoveryPredicate(v8::Isolate* isolate, const V8AbiLayout* abi) : mIsolate(isolate), mAbi(abi) {}

        bool Filter(const v8::Local<v8::Object> object) override {
            if (mIsolate == nullptr || mAbi == nullptr) {
                return false;
            }
            Addr functionAddr = 0;
            Addr sfi          = 0;
            if (!ExtractFunctionAndSfi(*mAbi, object, functionAddr, sfi)) {
                return false;
            }
            if (const Addr script = mAbi->readSfiScript(sfi);
                V8AbiLayout::isHeapObject(script) &&
                (mAbi->instanceTypeScript == 0 || mAbi->readInstanceTypeFast(script) == mAbi->instanceTypeScript) &&
                mSeenScripts.insert(script).second) {
                if (const auto wrapped = V8AbiLayout::wrapAddress(mIsolate, script); !wrapped.IsEmpty()) {
                    collectedScripts.emplace_back(mIsolate, wrapped);
                }
            }
            return false;
        }

        std::vector<v8::Global<v8::Value>> collectedScripts;

    private:
        v8::Isolate*             mIsolate{nullptr};
        const V8AbiLayout*       mAbi{nullptr};
        std::unordered_set<Addr> mSeenScripts;
    };

} // namespace

V8Deoptimizer::~V8Deoptimizer() {
    detach();
}

void V8Deoptimizer::attach(v8::Isolate* isolate, const V8AbiLayout* abi) {
    if (isolate == nullptr || abi == nullptr) {
        return;
    }
    std::lock_guard lock(mMutex);
    if (mAttached) {
        return;
    }
    mIsolate  = isolate;
    mAbi      = abi;
    mAttached = true;
    {
        const v8::HandleScope hs(isolate);
        mDrainKey.Reset(isolate, v8::Private::New(isolate));
    }
    isolate->AddGCPrologueCallback(&V8Deoptimizer::OnGcPrologue, this);
    isolate->AddGCEpilogueCallback(&V8Deoptimizer::OnGcEpilogue, this);
}

void V8Deoptimizer::detach() noexcept {
    std::lock_guard lock(mMutex);
    if (mAttached && mIsolate != nullptr) {
        mIsolate->RemoveGCPrologueCallback(&V8Deoptimizer::OnGcPrologue, this);
        mIsolate->RemoveGCEpilogueCallback(&V8Deoptimizer::OnGcEpilogue, this);
    }
    for (auto& entry: mPinned) {
        entry.sfiStrong.Reset();
        entry.bytecodeStrong.Reset();
        entry.feedbackMetadataStrong.Reset();
    }
    mPinned.clear();
    mPinnedCount.store(0, std::memory_order_release);
    mPinnedBloomLo.store(0, std::memory_order_release);
    mPinnedBloomHi.store(0, std::memory_order_release);
    mStaleBytecodes.clear();
    mStaleBytecodeCount.store(0, std::memory_order_release);
    mStaleOptIdCutoff.store(0, std::memory_order_release);
    mStaleWatchUntilNs.store(0, std::memory_order_release);
    mDrainKey.Reset();
    mAttached = false;
    mIsolate  = nullptr;
    mAbi      = nullptr;
}

void V8Deoptimizer::pinFunction(const Addr          sfi,
                                const std::uint64_t indirectTrustedHandle,
                                const Addr          expectedBytecode,
                                const Addr          expectedFeedbackMetadata) {
    std::lock_guard lock(mMutex);
    if (mIsolate == nullptr || mAbi == nullptr || !V8AbiLayout::isHeapObject(sfi)) {
        return;
    }
    const v8::HandleScope scope(mIsolate);
    auto                  updateEntry = [&](PinnedEntry& entry) {
        entry.indirectTrustedHandle = indirectTrustedHandle;
        // TrustedSpace BytecodeArrays under V8 sandbox cannot enter GlobalHandles.
        if (!mAbi->sfiTrustedFunctionDataIsIndirect && V8AbiLayout::isHeapObject(expectedBytecode)) {
            entry.bytecodeStrong.Reset(mIsolate, V8AbiLayout::wrapAddress(mIsolate, expectedBytecode));
        } else {
            entry.bytecodeStrong.Reset();
        }
        if (V8AbiLayout::isHeapObject(expectedFeedbackMetadata)) {
            entry.feedbackMetadataStrong.Reset(mIsolate, V8AbiLayout::wrapAddress(mIsolate, expectedFeedbackMetadata));
        } else {
            entry.feedbackMetadataStrong.Reset();
        }
    };
    for (auto& entry: mPinned) {
        if (V8AbiLayout::readGlobalRaw(entry.sfiStrong) == sfi) {
            updateEntry(entry);
            return;
        }
    }
    const auto wrapped = V8AbiLayout::wrapAddress(mIsolate, sfi);
    if (wrapped.IsEmpty()) {
        return;
    }
    PinnedEntry entry{};
    entry.sfiStrong.Reset(mIsolate, wrapped);
    updateEntry(entry);
    mPinned.push_back(std::move(entry));
    rebuildPinnedBloomLocked();
    mPinnedCount.store(mPinned.size(), std::memory_order_release);
}

void V8Deoptimizer::unpinFunction(const Addr sfi) {
    std::lock_guard lock(mMutex);
    if (mIsolate == nullptr) {
        return;
    }
    std::erase_if(mPinned, [&](PinnedEntry& entry) {
        if (entry.sfiStrong.IsEmpty() || V8AbiLayout::readGlobalRaw(entry.sfiStrong) == sfi) {
            entry.sfiStrong.Reset();
            entry.bytecodeStrong.Reset();
            entry.feedbackMetadataStrong.Reset();
            return true;
        }
        return false;
    });
    rebuildPinnedBloomLocked();
    mPinnedCount.store(mPinned.size(), std::memory_order_release);
}

void V8Deoptimizer::computePinnedBloomBits(const Addr sfi, std::uint64_t& outLo, std::uint64_t& outHi) noexcept {
    std::uint64_t h   = static_cast<std::uint64_t>(sfi >> 3) + 0x9e3779b97f4a7c15ULL;
    h                 = (h ^ (h >> 30)) * 0xbf58476d1ce4e5b9ULL;
    h                 = (h ^ (h >> 27)) * 0x94d049bb133111ebULL;
    h                 = h ^ (h >> 31);
    const unsigned b0 = static_cast<unsigned>(h & 63u);
    const unsigned b1 = static_cast<unsigned>((h >> 8) & 63u);
    const unsigned b2 = static_cast<unsigned>((h >> 16) & 63u);
    const unsigned b3 = static_cast<unsigned>((h >> 24) & 63u);
    outLo             = (1ULL << b0) | (1ULL << b1);
    outHi             = (1ULL << b2) | (1ULL << b3);
}

void V8Deoptimizer::rebuildPinnedBloomLocked() noexcept {
    std::uint64_t lo = 0;
    std::uint64_t hi = 0;
    for (const auto& entry: mPinned) {
        const Addr sfi = V8AbiLayout::readGlobalRaw(entry.sfiStrong);
        if (V8AbiLayout::isHeapObject(sfi)) {
            std::uint64_t eLo = 0;
            std::uint64_t eHi = 0;
            computePinnedBloomBits(sfi, eLo, eHi);
            lo |= eLo;
            hi |= eHi;
        }
    }
    mPinnedBloomLo.store(lo, std::memory_order_release);
    mPinnedBloomHi.store(hi, std::memory_order_release);
}

bool V8Deoptimizer::hasPinnedFunctions() const noexcept {
    return mPinnedCount.load(std::memory_order_acquire) != 0;
}

bool V8Deoptimizer::restoreEntryIfStale(const PinnedEntry& entry) const noexcept {
    const Addr sfi = V8AbiLayout::readGlobalRaw(entry.sfiStrong);
    if (!V8AbiLayout::isHeapObject(sfi)) {
        return false;
    }
    const Addr expectedBytecode = mAbi->sfiTrustedFunctionDataIsIndirect
                                          ? (entry.indirectTrustedHandle != 0
                                                     ? mAbi->resolveTrustedPointerHandle(
                                                               static_cast<std::uint32_t>(entry.indirectTrustedHandle))
                                                     : 0)
                                          : V8AbiLayout::readGlobalRaw(entry.bytecodeStrong);
    if (!V8AbiLayout::isHeapObject(expectedBytecode) ||
        mAbi->readInstanceTypeFast(expectedBytecode) != mAbi->instanceTypeBytecodeArray) {
        return false;
    }
    const Addr expectedFeedback = V8AbiLayout::readGlobalRaw(entry.feedbackMetadataStrong);

    bool restored = false;
    if (mAbi->readSfiBytecodeArray(sfi) != expectedBytecode) {
        if (mAbi->sfiTrustedFunctionDataIsIndirect) {
            if (entry.indirectTrustedHandle != 0 && mAbi->readSfiTrustedDataRaw(sfi) != entry.indirectTrustedHandle) {
                mAbi->writeSfiTrustedDataRaw(sfi, entry.indirectTrustedHandle);
                restored = true;
            }
        } else {
            const std::uint64_t expectedRaw = mAbi->pointerCompression ? static_cast<std::uint32_t>(expectedBytecode)
                                                                       : static_cast<std::uint64_t>(expectedBytecode);
            if (mAbi->readSfiTrustedDataRaw(sfi) != expectedRaw) {
                mAbi->writeSfiTrustedDataRaw(sfi, expectedRaw);
                restored = true;
            }
        }
    }
    if (V8AbiLayout::isHeapObject(expectedFeedback) && mAbi->sfiOuterScopeOrFeedbackMetadataOffset >= 0 &&
        mAbi->readSfiFeedbackMetadata(sfi) != expectedFeedback) {
        mAbi->writeSfiFeedbackMetadata(sfi, expectedFeedback);
        restored = true;
    }
    return restored;
}

bool V8Deoptimizer::verifyOrRestorePinnedSfi(const Addr sfi) noexcept {
    if (mPinnedCount.load(std::memory_order_acquire) == 0 || mAbi == nullptr || !mAbi->valid ||
        !V8AbiLayout::isHeapObject(sfi)) {
        return false;
    }
    std::uint64_t loMask = 0;
    std::uint64_t hiMask = 0;
    computePinnedBloomBits(sfi, loMask, hiMask);
    if ((mPinnedBloomLo.load(std::memory_order_acquire) & loMask) != loMask ||
        (mPinnedBloomHi.load(std::memory_order_acquire) & hiMask) != hiMask) {
        return false;
    }
    const std::unique_lock lock(mMutex, std::try_to_lock);
    if (!lock.owns_lock()) {
        return false;
    }
    for (const auto& entry: mPinned) {
        if (V8AbiLayout::readGlobalRaw(entry.sfiStrong) == sfi) {
            return restoreEntryIfStale(entry);
        }
    }
    return false;
}

bool V8Deoptimizer::verifyOrRestoreAllPinned() noexcept {
    if (mPinnedCount.load(std::memory_order_acquire) == 0 || mAbi == nullptr || !mAbi->valid) {
        return false;
    }
    const std::unique_lock lock(mMutex, std::try_to_lock);
    if (!lock.owns_lock()) {
        return false;
    }
    bool any = false;
    for (const auto& entry: mPinned) {
        any |= restoreEntryIfStale(entry);
    }
    return any;
}

void V8Deoptimizer::OnGcPrologue(v8::Isolate*, const v8::GCType type, v8::GCCallbackFlags, void* data) {
    if ((type & v8::kGCTypeMarkSweepCompact) == 0) {
        return;
    }
    if (auto* self = static_cast<V8Deoptimizer*>(data); self != nullptr) {
        self->onGcCallback();
    }
}

void V8Deoptimizer::OnGcEpilogue(v8::Isolate*, const v8::GCType type, v8::GCCallbackFlags, void* data) {
    if ((type & v8::kGCTypeMarkSweepCompact) == 0) {
        return;
    }
    if (auto* self = static_cast<V8Deoptimizer*>(data); self != nullptr) {
        self->onGcCallback();
        // Full Mark-Sweep-Compact GC aborts all in-flight concurrent compiler jobs and
        // may move/collect old BytecodeArrays, so stale-bytecode watch entries are obsolete.
        if (self->mStaleWatchUntilNs.load(std::memory_order_acquire) != 0 ||
            self->mStaleBytecodeCount.load(std::memory_order_acquire) != 0) {
            if (const std::unique_lock lock(self->mMutex, std::try_to_lock); lock.owns_lock()) {
                self->mStaleBytecodes.clear();
                self->mStaleBytecodeCount.store(0, std::memory_order_release);
                self->mStaleWatchUntilNs.store(0, std::memory_order_release);
            }
        }
    }
}

void V8Deoptimizer::onGcCallback() noexcept {
    if (mPinnedCount.load(std::memory_order_acquire) == 0 || mAbi == nullptr || !mAbi->valid) {
        return;
    }
    const std::unique_lock lock(mMutex, std::try_to_lock);
    if (!lock.owns_lock()) {
        return;
    }
    for (const auto& entry: mPinned) {
        (void) restoreEntryIfStale(entry);
    }
    rebuildPinnedBloomLocked();
}

void V8Deoptimizer::resetSingleClosure(const Addr function, const bool clearFeedbackCell) const noexcept {
    if (mAbi == nullptr || !mAbi->valid || !V8AbiLayout::isHeapObject(function)) {
        return;
    }
    const Addr sfi = mAbi->readJsFunctionSfi(function);
    if (!V8AbiLayout::isHeapObject(sfi) || mAbi->readSfiBytecodeArray(sfi) == 0) {
        return;
    }
    if (mAbi->compileLazyEntrypoint != 0 &&
        mAbi->readDispatchEntrypoint(mAbi->readJsFunctionDispatchHandle(function)) == mAbi->compileLazyEntrypoint) {
        return;
    }
    (void) mAbi->resetFunctionDispatchToInterpreter(function);
    if (const Addr feedbackCell = mAbi->readJsFunctionFeedbackCell(function); feedbackCell != 0) {
        if (clearFeedbackCell) {
            mAbi->clearFeedbackCellValue(feedbackCell);
        } else {
            mAbi->resetFeedbackCellInterruptBudget(feedbackCell);
        }
    }
}

void V8Deoptimizer::drainPendingBaselineInstall(v8::Isolate* isolate, const v8::Local<v8::Context> context) const {
    if (isolate == nullptr || context.IsEmpty()) {
        return;
    }
    const ScriptCapture::SuppressScope suppress;
    const v8::HandleScope              handleScope(isolate);
    const v8::Context::Scope           contextScope(context);
    const v8::TryCatch                 tryCatch(isolate);

    v8::Local<v8::Function> drainFn;
    v8::Local<v8::Value>    cached;
    if (!mDrainKey.IsEmpty() && context->Global()->GetPrivate(context, mDrainKey.Get(isolate)).ToLocal(&cached) &&
        cached->IsFunction()) {
        drainFn = cached.As<v8::Function>();
    } else {
        v8::Local<v8::Script> script;
        v8::Local<v8::Value>  fnVal;
        if (v8::Script::Compile(
                    context, v8::String::NewFromUtf8Literal(isolate, "(function(){ for (let i = 0; i < 1; ++i) {} })"))
                    .ToLocal(&script) &&
            script->Run(context).ToLocal(&fnVal) && fnVal->IsFunction()) {
            drainFn = fnVal.As<v8::Function>();
            if (!mDrainKey.IsEmpty()) {
                (void) context->Global()->SetPrivate(context, mDrainKey.Get(isolate), drainFn);
            }
        }
    }
    if (!drainFn.IsEmpty()) {
        (void) drainFn->Call(context, v8::Undefined(isolate), 0, nullptr);
        if (isolate->HasPendingBackgroundTasks()) {
            const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(20);
            while (isolate->HasPendingBackgroundTasks() && std::chrono::steady_clock::now() < deadline) {
                std::this_thread::yield();
                (void) drainFn->Call(context, v8::Undefined(isolate), 0, nullptr);
            }
            (void) drainFn->Call(context, v8::Undefined(isolate), 0, nullptr);
        }
    }
}

bool V8Deoptimizer::hasStaleOptimizedWatch() const noexcept {
    const auto untilNs = mStaleWatchUntilNs.load(std::memory_order_acquire);
    if (untilNs == 0) {
        return false;
    }
    if (mStaleBytecodeCount.load(std::memory_order_acquire) == 0 &&
        mStaleOptIdCutoff.load(std::memory_order_acquire) <= 0) {
        return false;
    }
    const auto nowNs =
            std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch())
                    .count();
    return nowNs < untilNs;
}

void V8Deoptimizer::evictStaleOptimizedCode(const bool includeSparkplug) const noexcept {
    if (mIsolate == nullptr || mAbi == nullptr || !mAbi->canFastScanDispatchTable() ||
        (!mAbi->canInspectDeoptBytecodes() && !mAbi->canInspectOptimizationId()) || !hasStaleOptimizedWatch()) {
        return;
    }
    const std::int32_t optCutoff  = mStaleOptIdCutoff.load(std::memory_order_acquire);
    const bool         checkOptId = mAbi->canInspectOptimizationId() && optCutoff > 0;
    std::vector<Addr>  staleSnapshot;
    if ((!checkOptId || includeSparkplug) && mStaleBytecodeCount.load(std::memory_order_acquire) != 0) {
        const std::unique_lock lock(mMutex, std::try_to_lock);
        if (lock.owns_lock()) {
            staleSnapshot = mStaleBytecodes;
        }
    }
    const bool checkBc = !staleSnapshot.empty();
    if (!checkOptId && !checkBc) {
        return;
    }

    void*       codeStartPtr = nullptr;
    std::size_t codeSize     = 0;
    mIsolate->GetCodeRange(&codeStartPtr, &codeSize);
    const auto codeStart = reinterpret_cast<std::uintptr_t>(codeStartPtr);
    const auto codeEnd   = codeStart + codeSize;

    const void* embStartPtr = nullptr;
    std::size_t embSize     = 0;
    mIsolate->GetEmbeddedCodeRange(&embStartPtr, &embSize);
    const auto embStart = reinterpret_cast<std::uintptr_t>(embStartPtr);
    const auto embEnd   = embStart + embSize;

    const std::uintptr_t tableBase    = mAbi->jsDispatchTableBase;
    const std::size_t    entrySize    = mAbi->jsDispatchEntrySize;
    const std::int32_t   epOff        = mAbi->jsDispatchEntrypointOffset;
    const std::uintptr_t interpEp     = mAbi->interpreterTrampolineEntrypoint;
    const std::uintptr_t lazyEp       = mAbi->compileLazyEntrypoint;
    const bool           checkTrusted = mAbi->sandboxEnabled && mAbi->trustedCageBase != 0;
    const std::uint64_t  trustedHi    = mAbi->trustedCageBase & ~0xFFFFFFFFULL;

    auto scanRegion = [&](const std::uintptr_t regStart, const std::uintptr_t regEnd) {
        std::uintptr_t p = regStart;
        if (p <= tableBase) {
            p = tableBase + entrySize;
        } else if (const std::size_t rem = (p - tableBase) % entrySize; rem != 0) {
            p += (entrySize - rem);
        }
        for (; p + entrySize <= regEnd; p += entrySize) {
            const auto ep =
                    std::atomic_ref(*reinterpret_cast<std::uintptr_t*>(p + epOff)).load(std::memory_order_acquire);
            if (ep == 0 || (ep & 1u) != 0 || ep == interpEp || (lazyEp != 0 && ep == lazyEp)) {
                continue;
            }
            if (embSize != 0 && ep >= embStart && ep < embEnd) {
                continue;
            }
            if (codeSize != 0 && (ep < codeStart || ep >= codeEnd)) {
                continue;
            }
            const Addr codeObj = mAbi->readDispatchCodeFromEntry(p);
            if (!V8AbiLayout::isHeapObject(codeObj)) {
                continue;
            }
            if (checkTrusted && (codeObj & ~0xFFFFFFFFULL) != trustedHi) {
                continue;
            }
            bool isStale = false;
            if (checkOptId) {
                if (const std::int32_t codeOptId = mAbi->readCodeOptimizationId(codeObj); codeOptId >= 0) {
                    isStale = codeOptId < optCutoff;
                } else if (includeSparkplug && checkBc) {
                    if (const Addr directBc = mAbi->extractBytecodeFromCodeOrData(codeObj);
                        directBc != 0 && std::ranges::find(staleSnapshot, directBc) != staleSnapshot.end()) {
                        isStale = true;
                    }
                }
            } else if (checkBc && mAbi->codeReferencesAnyBytecode(codeObj, staleSnapshot)) {
                isStale = true;
            }
            if (isStale) {
                (void) mAbi->resetDispatchEntryToInterpreter(p);
            }
        }
    };

    constexpr std::size_t kTailStop = 4ULL * 1024ULL * 1024ULL;
#if defined(CloverNT_SYSTEM_WINDOWS)
    MEMORY_BASIC_INFORMATION firstMbi{};
    if (VirtualQuery(reinterpret_cast<LPCVOID>(tableBase), &firstMbi, sizeof(firstMbi)) != 0 &&
        firstMbi.Type == MEM_PRIVATE && (firstMbi.State == MEM_COMMIT || firstMbi.State == MEM_RESERVE)) {
        std::uintptr_t       cur    = tableBase;
        const std::uintptr_t maxEnd = tableBase + (512ULL * 1024ULL * 1024ULL);
        constexpr DWORD      kBad   = PAGE_NOACCESS | PAGE_GUARD;
        constexpr DWORD      kRw    = PAGE_READWRITE | PAGE_EXECUTE_READWRITE;
        constexpr DWORD      kRo    = PAGE_READONLY | PAGE_EXECUTE_READ;
        while (cur < maxEnd) {
            MEMORY_BASIC_INFORMATION mbi{};
            if (VirtualQuery(reinterpret_cast<LPCVOID>(cur), &mbi, sizeof(mbi)) == 0 || mbi.RegionSize == 0 ||
                mbi.State == MEM_FREE || mbi.Type != MEM_PRIVATE) {
                break;
            }
            const auto regBase = reinterpret_cast<std::uintptr_t>(mbi.BaseAddress);
            const auto regEnd  = std::min(maxEnd, regBase + mbi.RegionSize);
            if (mbi.State == MEM_RESERVE) {
                if (mbi.RegionSize >= kTailStop) {
                    break;
                }
            } else if (mbi.State == MEM_COMMIT && (mbi.Protect & kBad) == 0) {
                if (cur > tableBase && (mbi.Protect & kRo) != 0) {
                    break;
                }
                if ((mbi.Protect & kRw) != 0 && regEnd > cur) {
                    scanRegion(cur, regEnd);
                }
            }
            const auto nextCur = regBase + mbi.RegionSize;
            if (nextCur <= cur) {
                break;
            }
            cur = nextCur;
        }
    }
#elif defined(CloverNT_SYSTEM_MACOS)
    {
        std::uintptr_t       cur    = tableBase;
        const std::uintptr_t maxEnd = tableBase + (512ULL * 1024ULL * 1024ULL);
        while (cur < maxEnd) {
            mach_vm_address_t              regionAddr = cur;
            mach_vm_size_t                 regionSize = 0;
            vm_region_basic_info_data_64_t info{};
            mach_msg_type_number_t         infoCount  = VM_REGION_BASIC_INFO_COUNT_64;
            mach_port_t                    objectName = MACH_PORT_NULL;
            if (::mach_vm_region(::mach_task_self(),
                                 &regionAddr,
                                 &regionSize,
                                 VM_REGION_BASIC_INFO_64,
                                 reinterpret_cast<vm_region_info_t>(&info),
                                 &infoCount,
                                 &objectName) != KERN_SUCCESS ||
                regionSize == 0 || regionAddr > cur || regionAddr >= maxEnd) {
                break;
            }
            const auto regStart = std::max<std::uintptr_t>(cur, static_cast<std::uintptr_t>(regionAddr));
            const auto regEnd = std::min<std::uintptr_t>(maxEnd, static_cast<std::uintptr_t>(regionAddr + regionSize));
            const bool isRo   = (info.protection & (VM_PROT_READ | VM_PROT_WRITE)) == VM_PROT_READ;
            const bool isRw   = (info.protection & (VM_PROT_READ | VM_PROT_WRITE)) == (VM_PROT_READ | VM_PROT_WRITE);
            if ((info.protection == VM_PROT_NONE && regionSize >= kTailStop) || (cur > tableBase && isRo)) {
                break;
            }
            if (isRw && regEnd > regStart) {
                scanRegion(regStart, regEnd);
            }
            const auto nextCur = static_cast<std::uintptr_t>(regionAddr + regionSize);
            if (nextCur <= cur) {
                break;
            }
            cur = nextCur;
        }
    }
#elif defined(CloverNT_SYSTEM_LINUX)
    {
        const int fd = ::open("/proc/self/maps", O_RDONLY);
        if (fd >= 0) {
            std::string buf;
            char        chunk[4096];
            for (;;) {
                const ssize_t n = ::read(fd, chunk, sizeof(chunk));
                if (n <= 0) {
                    break;
                }
                buf.append(chunk, static_cast<std::size_t>(n));
            }
            ::close(fd);
            const std::uintptr_t maxEnd   = tableBase + (512ULL * 1024ULL * 1024ULL);
            std::uintptr_t       prevEnd  = tableBase;
            auto                 parseHex = [](const std::string_view sv) noexcept -> std::uintptr_t {
                std::uintptr_t v = 0;
                for (const char c: sv) {
                    std::uintptr_t d = 0;
                    if (c >= '0' && c <= '9')
                        d = static_cast<std::uintptr_t>(c - '0');
                    else if (c >= 'a' && c <= 'f')
                        d = static_cast<std::uintptr_t>(c - 'a' + 10);
                    else if (c >= 'A' && c <= 'F')
                        d = static_cast<std::uintptr_t>(c - 'A' + 10);
                    else
                        break;
                    v = (v << 4) | d;
                }
                return v;
            };
            std::size_t pos = 0;
            while (pos < buf.size()) {
                const std::size_t nl   = buf.find('\n', pos);
                const std::size_t endL = nl == std::string::npos ? buf.size() : nl;
                const auto        line = std::string_view(buf).substr(pos, endL - pos);
                pos                    = nl == std::string::npos ? buf.size() : nl + 1;
                const auto dash        = line.find('-');
                const auto space       = line.find(' ');
                if (dash == std::string_view::npos || space == std::string_view::npos || space + 2 >= line.size()) {
                    continue;
                }
                const auto s = parseHex(line.substr(0, dash));
                const auto e = parseHex(line.substr(dash + 1, space - dash - 1));
                if (e <= tableBase) {
                    continue;
                }
                if (s >= maxEnd || s > prevEnd) {
                    break;
                }
                const char r = line[space + 1];
                const char w = line[space + 2];
                if ((r == '-' && w == '-' && (e - s) >= kTailStop) || (s > tableBase && r == 'r' && w == '-')) {
                    break;
                }
                if (r == 'r' && w == 'w') {
                    scanRegion(std::max(s, tableBase), std::min(e, maxEnd));
                }
                prevEnd = e;
            }
        }
    }
#endif
}

auto V8Deoptimizer::deoptimizeForFunction(v8::Isolate*                 isolate,
                                          const v8::Local<v8::Context> context,
                                          const Addr                   targetSfi,
                                          const bool                   resetJitCallers,
                                          const bool clearTargetFeedbackCell) const -> DeoptimizationStats {
    if (!V8AbiLayout::isHeapObject(targetSfi)) {
        return {};
    }
    const Addr single[1] = {targetSfi};
    return deoptimizeForFunctions(isolate, context, single, resetJitCallers, clearTargetFeedbackCell);
}

auto V8Deoptimizer::deoptimizeForFunctions(v8::Isolate*                 isolate,
                                           const v8::Local<v8::Context> context,
                                           const std::span<const Addr>  targetSfis,
                                           const bool                   resetJitCallers,
                                           const bool clearTargetFeedbackCell) const -> DeoptimizationStats {
    DeoptimizationStats stats{};
    if (isolate == nullptr || context.IsEmpty() || mAbi == nullptr || !mAbi->valid || targetSfis.empty()) {
        return stats;
    }

    if (!clearTargetFeedbackCell && mAbi->canFastScanDispatchTable()) {
        if (mAbi->canInspectDeoptBytecodes() || mAbi->canInspectOptimizationId()) {
            if (resetJitCallers && mAbi->canInspectOptimizationId()) {
                if (const std::int32_t curNextOptId = mAbi->readIsolateNextOptimizationId(isolate); curNextOptId > 0) {
                    std::int32_t prev = mStaleOptIdCutoff.load(std::memory_order_acquire);
                    while (curNextOptId > prev &&
                           !mStaleOptIdCutoff.compare_exchange_weak(
                                   prev, curNextOptId, std::memory_order_acq_rel, std::memory_order_acquire)) {}
                }
            }
            {
                std::lock_guard lock(mMutex);
                for (const Addr sfi: targetSfis) {
                    if (const Addr bc = mAbi->readSfiBytecodeArray(sfi);
                        V8AbiLayout::isHeapObject(bc) &&
                        std::ranges::find(mStaleBytecodes, bc) == mStaleBytecodes.end()) {
                        if (mStaleBytecodes.size() >= 256) {
                            mStaleBytecodes.erase(mStaleBytecodes.begin());
                        }
                        mStaleBytecodes.push_back(bc);
                    }
                }
                mStaleBytecodeCount.store(mStaleBytecodes.size(), std::memory_order_release);
            }
            const auto untilNs =
                    std::chrono::duration_cast<std::chrono::nanoseconds>(
                            (std::chrono::steady_clock::now() + std::chrono::milliseconds(2000)).time_since_epoch())
                            .count();
            mStaleWatchUntilNs.store(untilNs, std::memory_order_release);
        }

        void*       codeStartPtr = nullptr;
        std::size_t codeSize     = 0;
        isolate->GetCodeRange(&codeStartPtr, &codeSize);
        const auto codeStart = reinterpret_cast<std::uintptr_t>(codeStartPtr);
        const auto codeEnd   = codeStart + codeSize;

        const void* embStartPtr = nullptr;
        std::size_t embSize     = 0;
        isolate->GetEmbeddedCodeRange(&embStartPtr, &embSize);
        const auto embStart = reinterpret_cast<std::uintptr_t>(embStartPtr);
        const auto embEnd   = embStart + embSize;

        std::unordered_set<Addr> targetBytecodes;
        if (!resetJitCallers) {
            targetBytecodes.reserve(targetSfis.size() * 2 + 1);
            for (const Addr sfi: targetSfis) {
                if (const Addr bc = mAbi->readSfiBytecodeArray(sfi); V8AbiLayout::isHeapObject(bc)) {
                    targetBytecodes.insert(bc);
                }
            }
        }

        const std::uintptr_t tableBase    = mAbi->jsDispatchTableBase;
        const std::size_t    entrySize    = mAbi->jsDispatchEntrySize;
        const std::int32_t   epOff        = mAbi->jsDispatchEntrypointOffset;
        const std::uintptr_t interpEp     = mAbi->interpreterTrampolineEntrypoint;
        const std::uintptr_t lazyEp       = mAbi->compileLazyEntrypoint;
        const bool           checkTrusted = mAbi->sandboxEnabled && mAbi->trustedCageBase != 0;
        const std::uint64_t  trustedHi    = mAbi->trustedCageBase & ~0xFFFFFFFFULL;

        auto scanRegion = [&](const std::uintptr_t regStart, const std::uintptr_t regEnd) {
            std::uintptr_t p = regStart;
            if (p <= tableBase) {
                p = tableBase + entrySize; // skip sentinel entry 0
            } else if (const std::size_t rem = (p - tableBase) % entrySize; rem != 0) {
                p += (entrySize - rem);
            }
            for (; p + entrySize <= regEnd; p += entrySize) {
                const auto ep =
                        std::atomic_ref(*reinterpret_cast<std::uintptr_t*>(p + epOff)).load(std::memory_order_acquire);
                if (ep == 0 || (ep & 1u) != 0 || ep == interpEp || (lazyEp != 0 && ep == lazyEp)) {
                    continue;
                }
                if (embSize != 0 && ep >= embStart && ep < embEnd) {
                    continue;
                }
                if (codeSize != 0 && (ep < codeStart || ep >= codeEnd)) {
                    continue;
                }
                const Addr codeObj = mAbi->readDispatchCodeFromEntry(p);
                if (!V8AbiLayout::isHeapObject(codeObj)) {
                    continue;
                }
                if (checkTrusted && (codeObj & ~0xFFFFFFFFULL) != trustedHi) {
                    continue;
                }
                if (!mAbi->isJsBaselineOrOptimizedCode(codeObj)) {
                    continue;
                }
                if (!resetJitCallers) {
                    if (const Addr bc = mAbi->extractBytecodeFromCodeOrData(codeObj);
                        bc != 0 && !targetBytecodes.contains(bc)) {
                        continue;
                    }
                }
                if (mAbi->resetDispatchEntryToInterpreter(p)) {
                    ++stats.jitCallersReset;
                }
            }
        };

        bool                  scanned   = false;
        constexpr std::size_t kTailStop = 4ULL * 1024ULL * 1024ULL;
#if defined(CloverNT_SYSTEM_WINDOWS)
        MEMORY_BASIC_INFORMATION firstMbi{};
        if (VirtualQuery(reinterpret_cast<LPCVOID>(tableBase), &firstMbi, sizeof(firstMbi)) != 0 &&
            firstMbi.Type == MEM_PRIVATE && (firstMbi.State == MEM_COMMIT || firstMbi.State == MEM_RESERVE)) {
            std::uintptr_t       cur    = tableBase;
            const std::uintptr_t maxEnd = tableBase + (512ULL * 1024ULL * 1024ULL);
            constexpr DWORD      kBad   = PAGE_NOACCESS | PAGE_GUARD;
            constexpr DWORD      kRw    = PAGE_READWRITE | PAGE_EXECUTE_READWRITE;
            constexpr DWORD      kRo    = PAGE_READONLY | PAGE_EXECUTE_READ;

            while (cur < maxEnd) {
                MEMORY_BASIC_INFORMATION mbi{};
                if (::VirtualQuery(reinterpret_cast<LPCVOID>(cur), &mbi, sizeof(mbi)) == 0 || mbi.RegionSize == 0 ||
                    mbi.State == MEM_FREE || mbi.Type != MEM_PRIVATE) {
                    break;
                }
                const auto regBase = reinterpret_cast<std::uintptr_t>(mbi.BaseAddress);
                const auto regEnd  = std::min(maxEnd, regBase + mbi.RegionSize);
                if (mbi.State == MEM_RESERVE) {
                    if (mbi.RegionSize >= kTailStop) {
                        break;
                    }
                } else if (mbi.State == MEM_COMMIT && (mbi.Protect & kBad) == 0) {
                    if (cur > tableBase && (mbi.Protect & kRo) != 0) {
                        break;
                    }
                    if ((mbi.Protect & kRw) != 0 && regEnd > cur) {
                        scanRegion(cur, regEnd);
                        scanned = true;
                    } else if (cur == tableBase && (mbi.Protect & kRo) != 0) {
                        scanned = true;
                    }
                }
                const auto nextCur = regBase + mbi.RegionSize;
                if (nextCur <= cur) {
                    break;
                }
                cur = nextCur;
            }
        }
#elif defined(CloverNT_SYSTEM_MACOS)
        {
            std::uintptr_t       cur    = tableBase;
            const std::uintptr_t maxEnd = tableBase + (512ULL * 1024ULL * 1024ULL);
            while (cur < maxEnd) {
                mach_vm_address_t              regionAddr = cur;
                mach_vm_size_t                 regionSize = 0;
                vm_region_basic_info_data_64_t info{};
                mach_msg_type_number_t         infoCount  = VM_REGION_BASIC_INFO_COUNT_64;
                mach_port_t                    objectName = MACH_PORT_NULL;
                if (::mach_vm_region(::mach_task_self(),
                                     &regionAddr,
                                     &regionSize,
                                     VM_REGION_BASIC_INFO_64,
                                     reinterpret_cast<vm_region_info_t>(&info),
                                     &infoCount,
                                     &objectName) != KERN_SUCCESS ||
                    regionSize == 0) {
                    break;
                }
                if (regionAddr > cur || regionAddr >= maxEnd) {
                    break;
                }
                const auto regStart = std::max<std::uintptr_t>(cur, static_cast<std::uintptr_t>(regionAddr));
                const auto regEnd =
                        std::min<std::uintptr_t>(maxEnd, static_cast<std::uintptr_t>(regionAddr + regionSize));
                const bool isRo = (info.protection & (VM_PROT_READ | VM_PROT_WRITE)) == VM_PROT_READ;
                const bool isRw = (info.protection & (VM_PROT_READ | VM_PROT_WRITE)) == (VM_PROT_READ | VM_PROT_WRITE);
                if (info.protection == VM_PROT_NONE && regionSize >= kTailStop) {
                    break;
                }
                if (cur > tableBase && isRo) {
                    break;
                }
                if (isRw && regEnd > regStart) {
                    scanRegion(regStart, regEnd);
                    scanned = true;
                } else if (cur == tableBase && isRo) {
                    scanned = true;
                }
                const auto nextCur = static_cast<std::uintptr_t>(regionAddr + regionSize);
                if (nextCur <= cur) {
                    break;
                }
                cur = nextCur;
            }
        }
#elif defined(CloverNT_SYSTEM_LINUX)
        {
            const int fd = ::open("/proc/self/maps", O_RDONLY);
            if (fd >= 0) {
                std::string buf;
                char        chunk[4096];
                for (;;) {
                    const ssize_t n = ::read(fd, chunk, sizeof(chunk));
                    if (n <= 0) {
                        break;
                    }
                    buf.append(chunk, static_cast<std::size_t>(n));
                }
                ::close(fd);
                const std::uintptr_t maxEnd   = tableBase + (512ULL * 1024ULL * 1024ULL);
                std::uintptr_t       prevEnd  = tableBase;
                auto                 parseHex = [](const std::string_view sv) noexcept -> std::uintptr_t {
                    std::uintptr_t v = 0;
                    for (const char c: sv) {
                        std::uintptr_t d = 0;
                        if (c >= '0' && c <= '9')
                            d = static_cast<std::uintptr_t>(c - '0');
                        else if (c >= 'a' && c <= 'f')
                            d = static_cast<std::uintptr_t>(c - 'a' + 10);
                        else if (c >= 'A' && c <= 'F')
                            d = static_cast<std::uintptr_t>(c - 'A' + 10);
                        else
                            break;
                        v = (v << 4) | d;
                    }
                    return v;
                };
                std::size_t pos = 0;
                while (pos < buf.size()) {
                    const std::size_t nl   = buf.find('\n', pos);
                    const std::size_t endL = nl == std::string::npos ? buf.size() : nl;
                    const auto        line = std::string_view(buf).substr(pos, endL - pos);
                    pos                    = nl == std::string::npos ? buf.size() : nl + 1;
                    const auto dash        = line.find('-');
                    const auto space       = line.find(' ');
                    if (dash == std::string_view::npos || space == std::string_view::npos || space + 2 >= line.size()) {
                        continue;
                    }
                    const auto s = parseHex(line.substr(0, dash));
                    const auto e = parseHex(line.substr(dash + 1, space - dash - 1));
                    if (e <= tableBase) {
                        continue;
                    }
                    if (s >= maxEnd || s > prevEnd) {
                        break;
                    }
                    const char r      = line[space + 1];
                    const char w      = line[space + 2];
                    const bool isRw   = (r == 'r' && w == 'w');
                    const bool isRo   = (r == 'r' && w == '-');
                    const bool isNone = (r == '-' && w == '-');
                    if (isNone && (e - s) >= kTailStop) {
                        break;
                    }
                    if (s > tableBase && isRo) {
                        break;
                    }
                    if (isRw) {
                        scanRegion(std::max(s, tableBase), std::min(e, maxEnd));
                        scanned = true;
                    } else if (s <= tableBase && isRo) {
                        scanned = true;
                    }
                    prevEnd = e;
                }
            }
        }
#endif
        if (scanned) {
            return stats;
        }
    }

    auto* profiler = isolate->GetHeapProfiler();
    if (profiler == nullptr) {
        return stats;
    }

    isolate->ClearCachesForTesting();

    const v8::HandleScope      scope(isolate);
    v8::LocalVector<v8::Value> rootedTargets(isolate);
    rootedTargets.reserve(targetSfis.size());
    for (const Addr sfi: targetSfis) {
        if (V8AbiLayout::isHeapObject(sfi)) {
            if (const auto wrapped = V8AbiLayout::wrapAddress(isolate, sfi); !wrapped.IsEmpty()) {
                rootedTargets.push_back(wrapped);
            }
        }
    }
    if (rootedTargets.empty()) {
        return stats;
    }

    DeoptimizationQueryPredicate        predicate{isolate, mAbi, rootedTargets, resetJitCallers};
    std::vector<v8::Global<v8::Object>> unusedOutput;
    profiler->QueryObjects(context, &predicate, &unusedOutput);
    if (clearTargetFeedbackCell) {
        drainPendingBaselineInstall(isolate, context);
    }

    for (auto& globalObj: predicate.collectedTargetFunctions) {
        const Addr functionAddr = V8AbiLayout::readGlobalRaw(globalObj);
        globalObj.Reset();
        if (!V8AbiLayout::isHeapObject(functionAddr) ||
            mAbi->readInstanceTypeFast(functionAddr) != mAbi->instanceTypeJsFunction) {
            continue;
        }
        ++stats.targetClosuresFound;
        const auto handle        = mAbi->readJsFunctionDispatchHandle(functionAddr);
        const auto entrypoint    = mAbi->readDispatchEntrypoint(handle);
        const bool isCompileLazy = mAbi->compileLazyEntrypoint != 0 && entrypoint == mAbi->compileLazyEntrypoint;
        if (!isCompileLazy) {
            resetSingleClosure(functionAddr, clearTargetFeedbackCell);
            ++stats.targetClosuresReset;
        }
    }

    for (auto& globalObj: predicate.collectedJitCallers) {
        const Addr functionAddr = V8AbiLayout::readGlobalRaw(globalObj);
        globalObj.Reset();
        if (!V8AbiLayout::isHeapObject(functionAddr) ||
            mAbi->readInstanceTypeFast(functionAddr) != mAbi->instanceTypeJsFunction) {
            continue;
        }
        const Addr sfi = mAbi->readJsFunctionSfi(functionAddr);
        if (!V8AbiLayout::isHeapObject(sfi) || mAbi->readSfiBytecodeArray(sfi) == 0) {
            continue;
        }
        if (mAbi->isJsFunctionJitCompiled(functionAddr)) {
            resetSingleClosure(functionAddr, false);
            ++stats.jitCallersReset;
        }
    }

    return stats;
}

auto V8Deoptimizer::discoverLiveScripts(v8::Isolate* isolate, const v8::Local<v8::Context> context) const
        -> std::vector<v8::Global<v8::Value>> {
    if (isolate == nullptr || context.IsEmpty() || mAbi == nullptr || !mAbi->valid) {
        return {};
    }
    auto* profiler = isolate->GetHeapProfiler();
    if (profiler == nullptr) {
        return {};
    }

    const v8::HandleScope               scope(isolate);
    ScriptDiscoveryPredicate            predicate{isolate, mAbi};
    std::vector<v8::Global<v8::Object>> unusedOutput;
    profiler->QueryObjects(context, &predicate, &unusedOutput);
    return std::move(predicate.collectedScripts);
}

} // namespace CloverNT::Core::JsHook
