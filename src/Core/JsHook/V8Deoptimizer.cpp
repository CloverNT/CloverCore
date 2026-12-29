#include <CloverNT/Core/JsHook/ScriptCapture.hpp>
#include <CloverNT/Core/JsHook/V8Deoptimizer.hpp>

#if __has_include(<QQNT/v8-profiler.h>)
    #include <QQNT/v8-profiler.h>
#elif __has_include(<v8-profiler.h>)
    #include <v8-profiler.h>
#endif

#include <atomic>
#include <unordered_set>
#include <vector>

namespace CloverNT::Core::JsHook {

namespace {

    using Addr = v8::internal::Address;

    [[nodiscard]] auto ReadDispatchEntrypoint(const V8AbiLayout& abi, const std::uint32_t handle) noexcept
            -> std::uintptr_t {
        if (!abi.jsDispatchTableValid || abi.jsDispatchTableBase == 0 || abi.jsDispatchEntrypointOffset < 0 ||
            handle == 0) {
            return 0;
        }
        const auto index     = handle >> abi.jsDispatchHandleShift;
        const auto entryAddr = abi.jsDispatchTableBase + static_cast<std::uintptr_t>(index) * abi.jsDispatchEntrySize;
        return std::atomic_ref(*reinterpret_cast<std::uintptr_t*>(entryAddr + abi.jsDispatchEntrypointOffset))
                .load(std::memory_order_acquire);
    }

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
        if (object.IsEmpty() || !object->IsFunction()) {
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

    // Always returns false so QueryObjects never allocates result vectors across module boundaries.
    class DeoptimizationQueryPredicate final : public v8::QueryObjectPredicate {
    public:
        DeoptimizationQueryPredicate(v8::Isolate*                      isolate,
                                     const V8AbiLayout*                abi,
                                     std::vector<v8::Local<v8::Value>> rootedTargetSfis,
                                     const bool                        resetJitCallers)
            : mIsolate(isolate),
              mAbi(abi),
              mRootedTargetSfis(std::move(rootedTargetSfis)),
              mResetJitCallers(resetJitCallers) {}

        bool Filter(const v8::Local<v8::Object> object) override {
            if (mIsolate == nullptr || mAbi == nullptr) {
                return false;
            }
            Addr functionAddr = 0;
            Addr sfi          = 0;
            if (!ExtractFunctionAndSfi(*mAbi, object, functionAddr, sfi)) {
                return false;
            }
            for (const auto& rootedTarget: mRootedTargetSfis) {
                if (!rootedTarget.IsEmpty() && sfi == V8AbiLayout::unwrapLocal(rootedTarget)) {
                    collectedTargetFunctions.emplace_back(mIsolate, object);
                    return false;
                }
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
        v8::Isolate*                      mIsolate{nullptr};
        const V8AbiLayout*                mAbi{nullptr};
        std::vector<v8::Local<v8::Value>> mRootedTargetSfis;
        bool                              mResetJitCallers{false};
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
        if (!entry.sfiStrong.IsEmpty() && V8AbiLayout::unwrapLocal(entry.sfiStrong.Get(mIsolate)) == sfi) {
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
    mPinnedCount.store(mPinned.size(), std::memory_order_release);
}

void V8Deoptimizer::unpinFunction(const Addr sfi) {
    std::lock_guard lock(mMutex);
    if (mIsolate == nullptr) {
        return;
    }
    const v8::HandleScope scope(mIsolate);
    std::erase_if(mPinned, [&](PinnedEntry& entry) {
        if (entry.sfiStrong.IsEmpty()) {
            return true;
        }
        if (V8AbiLayout::unwrapLocal(entry.sfiStrong.Get(mIsolate)) == sfi) {
            entry.sfiStrong.Reset();
            entry.bytecodeStrong.Reset();
            entry.feedbackMetadataStrong.Reset();
            return true;
        }
        return false;
    });
    mPinnedCount.store(mPinned.size(), std::memory_order_release);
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
    const Addr expectedFeedback = V8AbiLayout::readGlobalRaw(entry.feedbackMetadataStrong);

    bool restored = false;
    if (const Addr currentBytecode = mAbi->readSfiBytecodeArray(sfi);
        !V8AbiLayout::isHeapObject(expectedBytecode) || currentBytecode != expectedBytecode) {
        if (mAbi->sfiTrustedFunctionDataIsIndirect) {
            if (entry.indirectTrustedHandle != 0 && mAbi->readSfiTrustedDataRaw(sfi) != entry.indirectTrustedHandle) {
                mAbi->writeSfiTrustedDataRaw(sfi, entry.indirectTrustedHandle);
                restored = true;
            }
        } else if (V8AbiLayout::isHeapObject(expectedBytecode)) {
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
    }
    return restored;
}

bool V8Deoptimizer::verifyOrRestorePinnedSfi(const Addr sfi) noexcept {
    if (mPinnedCount.load(std::memory_order_acquire) == 0 || mAbi == nullptr || !mAbi->valid ||
        !V8AbiLayout::isHeapObject(sfi)) {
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
    }
}

void V8Deoptimizer::onGcCallback() noexcept {
    (void) verifyOrRestoreAllPinned();
}

void V8Deoptimizer::resetSingleClosure(const Addr function, const bool clearFeedbackCell) const noexcept {
    if (mAbi == nullptr || !mAbi->valid || !V8AbiLayout::isHeapObject(function)) {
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
    v8::Local<v8::Script>              drainScript;
    if (v8::Script::Compile(context,
                            v8::String::NewFromUtf8Literal(isolate, "(function(){ for (let i = 0; i < 1; ++i) {} })()"))
                .ToLocal(&drainScript)) {
        (void) drainScript->Run(context);
    }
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
    auto* profiler = isolate->GetHeapProfiler();
    if (profiler == nullptr) {
        return stats;
    }

    isolate->ClearCachesForTesting();

    const v8::HandleScope             scope(isolate);
    std::vector<v8::Local<v8::Value>> rootedTargets;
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
    drainPendingBaselineInstall(isolate, context);

    std::unordered_set<Addr> liveTargetSet;
    liveTargetSet.reserve(rootedTargets.size());
    for (const auto& rootedTarget: rootedTargets) {
        if (const Addr addr = V8AbiLayout::unwrapLocal(rootedTarget); V8AbiLayout::isHeapObject(addr)) {
            liveTargetSet.insert(addr);
        }
    }

    for (auto& globalObj: predicate.collectedTargetFunctions) {
        const auto localObj = globalObj.Get(isolate);
        globalObj.Reset();
        Addr functionAddr = 0;
        Addr sfi          = 0;
        if (!ExtractFunctionAndSfi(*mAbi, localObj, functionAddr, sfi) || !liveTargetSet.contains(sfi)) {
            continue;
        }
        ++stats.targetClosuresFound;
        const auto handle        = mAbi->readJsFunctionDispatchHandle(functionAddr);
        const auto entrypoint    = ReadDispatchEntrypoint(*mAbi, handle);
        const bool isCompileLazy = mAbi->compileLazyEntrypoint != 0 && entrypoint == mAbi->compileLazyEntrypoint;
        if (!isCompileLazy) {
            resetSingleClosure(functionAddr, clearTargetFeedbackCell);
            ++stats.targetClosuresReset;
        }
    }

    for (auto& globalObj: predicate.collectedJitCallers) {
        const auto localObj = globalObj.Get(isolate);
        globalObj.Reset();
        if (!resetJitCallers) {
            continue;
        }
        Addr functionAddr = 0;
        Addr sfi          = 0;
        if (!ExtractFunctionAndSfi(*mAbi, localObj, functionAddr, sfi) || mAbi->readSfiBytecodeArray(sfi) == 0) {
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
        -> std::vector<Addr> {
    std::vector<Addr> out;
    if (isolate == nullptr || context.IsEmpty() || mAbi == nullptr || !mAbi->valid) {
        return out;
    }
    auto* profiler = isolate->GetHeapProfiler();
    if (profiler == nullptr) {
        return out;
    }

    const v8::HandleScope               scope(isolate);
    ScriptDiscoveryPredicate            predicate{isolate, mAbi};
    std::vector<v8::Global<v8::Object>> unusedOutput;
    profiler->QueryObjects(context, &predicate, &unusedOutput);

    out.reserve(predicate.collectedScripts.size());
    for (auto& globalScript: predicate.collectedScripts) {
        const Addr script = V8AbiLayout::unwrapLocal(globalScript.Get(isolate));
        globalScript.Reset();
        if (V8AbiLayout::isHeapObject(script)) {
            out.push_back(script);
        }
    }
    return out;
}

} // namespace CloverNT::Core::JsHook
