#include <CloverNT/Core/JsHook/ScriptCapture.hpp>
#include <CloverNT/Core/JsHook/V8DeoptGate.hpp>

#if __has_include(<QQNT/v8-profiler.h>)
    #include <QQNT/v8-profiler.h>
#elif __has_include(<v8-profiler.h>)
    #include <v8-profiler.h>
#endif

#include <algorithm>
#include <atomic>
#include <cstring>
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

    [[nodiscard]] bool HasLiveFeedbackVector(const V8AbiLayout& abi, const Addr fnAddr) noexcept {
        if (abi.instanceTypeFeedbackVector == 0 || abi.feedbackCellValueOffset < 0) {
            return true;
        }
        const Addr fc = abi.readJsFunctionFeedbackCell(fnAddr);
        const Addr fv = V8AbiLayout::isHeapObject(fc) ? abi.readTaggedMain(fc, abi.feedbackCellValueOffset) : 0;
        return V8AbiLayout::isHeapObject(fv) && abi.readInstanceTypeFast(fv) == abi.instanceTypeFeedbackVector;
    }

    [[nodiscard]] bool
    BytecodeReferencesAnySfi(const V8AbiLayout& abi, const Addr bc, const std::unordered_set<Addr>& targets) noexcept {
        if (bc == 0 || targets.empty()) {
            return false;
        }
        const Addr         cp    = abi.readBytecodeConstantPool(bc);
        const std::int32_t cpLen = cp != 0 ? abi.readConstantPoolLength(cp) : 0;
        for (std::int32_t i = 0; i < cpLen; ++i) {
            if (targets.contains(abi.readConstantPoolElement(cp, i))) {
                return true;
            }
        }
        return false;
    }

    // Always returns false so QQNT.dll never allocates QueryObjects output via PartitionAlloc.
    class DeoptQueryPredicate final : public v8::QueryObjectPredicate {
    public:
        DeoptQueryPredicate(v8::Isolate*                      isolate,
                            const V8AbiLayout*                abi,
                            std::vector<v8::Local<v8::Value>> rootedTargetSfis,
                            const bool                        resetJitCallers,
                            const bool                        collectScripts)
            : mIsolate(isolate),
              mAbi(abi),
              mRootedTargetSfis(std::move(rootedTargetSfis)),
              mResetJitCallers(resetJitCallers),
              mCollectScripts(collectScripts) {}

        bool Filter(v8::Local<v8::Object> object) override {
            if (mIsolate == nullptr || mAbi == nullptr || object.IsEmpty() || !object->IsFunction()) {
                return false;
            }
            const Addr fnAddr = V8AbiLayout::unwrapLocal(object);
            if (!V8AbiLayout::isHeapObject(fnAddr) ||
                mAbi->readInstanceTypeFast(fnAddr) != mAbi->instanceTypeJsFunction) {
                return false;
            }
            const Addr sfi = mAbi->readJsFunctionSfi(fnAddr);
            if (!V8AbiLayout::isHeapObject(sfi) || mAbi->readInstanceTypeFast(sfi) != mAbi->instanceTypeSfi) {
                return false;
            }

            if (mCollectScripts) {
                if (const Addr script = mAbi->readSfiScript(sfi);
                    V8AbiLayout::isHeapObject(script) &&
                    (mAbi->instanceTypeScript == 0 || mAbi->readInstanceTypeFast(script) == mAbi->instanceTypeScript) &&
                    mSeenScripts.insert(script).second) {
                    if (const auto wrapped = V8AbiLayout::wrapAddress(mIsolate, script); !wrapped.IsEmpty()) {
                        collectedScripts.emplace_back(mIsolate, wrapped);
                    }
                }
            }

            for (const auto& rt: mRootedTargetSfis) {
                if (!rt.IsEmpty() && sfi == V8AbiLayout::unwrapLocal(rt)) {
                    collectedTargetFns.emplace_back(mIsolate, object);
                    return false;
                }
            }

            if (mResetJitCallers && mAbi->isJsFunctionJitCompiled(fnAddr) && HasLiveFeedbackVector(*mAbi, fnAddr) &&
                mAbi->readSfiBytecodeArray(sfi) != 0) {
                collectedJitCallers.emplace_back(mIsolate, object);
            }
            return false;
        }

        std::vector<v8::Global<v8::Object>> collectedTargetFns;
        std::vector<v8::Global<v8::Object>> collectedJitCallers;
        std::vector<v8::Global<v8::Value>>  collectedScripts;

    private:
        v8::Isolate*                      mIsolate{nullptr};
        const V8AbiLayout*                mAbi{nullptr};
        std::vector<v8::Local<v8::Value>> mRootedTargetSfis;
        bool                              mResetJitCallers{false};
        bool                              mCollectScripts{false};
        std::unordered_set<Addr>          mSeenScripts;
    };

    class ScriptDiscoveryPredicate final : public v8::QueryObjectPredicate {
    public:
        ScriptDiscoveryPredicate(v8::Isolate* isolate, const V8AbiLayout* abi) : mIsolate(isolate), mAbi(abi) {}

        bool Filter(const v8::Local<v8::Object> object) override {
            if (mIsolate == nullptr || mAbi == nullptr || object.IsEmpty() || !object->IsFunction()) {
                return false;
            }
            const Addr fnAddr = V8AbiLayout::unwrapLocal(object);
            if (!V8AbiLayout::isHeapObject(fnAddr) ||
                mAbi->readInstanceTypeFast(fnAddr) != mAbi->instanceTypeJsFunction) {
                return false;
            }
            const Addr sfi = mAbi->readJsFunctionSfi(fnAddr);
            if (!V8AbiLayout::isHeapObject(sfi) || mAbi->readInstanceTypeFast(sfi) != mAbi->instanceTypeSfi) {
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

V8DeoptGate::~V8DeoptGate() {
    detach();
}

void V8DeoptGate::attach(v8::Isolate* isolate, const V8AbiLayout* abi) {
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
    isolate->AddGCPrologueCallback(&V8DeoptGate::OnGcPrologue, this);
    isolate->AddGCEpilogueCallback(&V8DeoptGate::OnGcEpilogue, this);
}

void V8DeoptGate::detach() noexcept {
    std::lock_guard lock(mMutex);
    if (mAttached && mIsolate != nullptr) {
        mIsolate->RemoveGCPrologueCallback(&V8DeoptGate::OnGcPrologue, this);
        mIsolate->RemoveGCEpilogueCallback(&V8DeoptGate::OnGcEpilogue, this);
    }
    for (auto& p: mPinned) {
        p.sfiStrong.Reset();
        p.bytecodeStrong.Reset();
        p.feedbackMetadataStrong.Reset();
    }
    mPinned.clear();
    mAttached = false;
    mIsolate  = nullptr;
    mAbi      = nullptr;
}

void V8DeoptGate::pinSfi(const Addr          sfi,
                         const std::uint64_t indirectTrustedHandle,
                         const Addr          expectedBytecodeObj,
                         const Addr          expectedFeedbackMetadata) {
    std::lock_guard lock(mMutex);
    if (mIsolate == nullptr || mAbi == nullptr || !V8AbiLayout::isHeapObject(sfi)) {
        return;
    }
    const v8::HandleScope scope(mIsolate);
    auto                  updateEntry = [&](PinnedEntry& entry) {
        entry.indirectTrustedHandle = indirectTrustedHandle;
        // TrustedSpace BytecodeArrays under V8_ENABLE_SANDBOX must not enter GlobalHandles.
        if (!mAbi->sfiTrustedFunctionDataIsIndirect && V8AbiLayout::isHeapObject(expectedBytecodeObj)) {
            entry.bytecodeStrong.Reset(mIsolate, V8AbiLayout::wrapAddress(mIsolate, expectedBytecodeObj));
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
}

void V8DeoptGate::unpinSfi(const Addr sfi) {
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
}

void V8DeoptGate::OnGcPrologue(v8::Isolate*, const v8::GCType type, v8::GCCallbackFlags, void* data) {
    if ((type & v8::kGCTypeMarkSweepCompact) == 0) {
        return;
    }
    if (auto* self = static_cast<V8DeoptGate*>(data); self != nullptr) {
        self->onGcTick();
    }
}

void V8DeoptGate::OnGcEpilogue(v8::Isolate*, const v8::GCType type, v8::GCCallbackFlags, void* data) {
    if ((type & v8::kGCTypeMarkSweepCompact) == 0) {
        return;
    }
    if (auto* self = static_cast<V8DeoptGate*>(data); self != nullptr) {
        self->onGcTick();
    }
}

void V8DeoptGate::onGcTick() noexcept {
    if (mIsolate == nullptr || mAbi == nullptr || !mAbi->valid) {
        return;
    }
    const std::unique_lock lock(mMutex, std::try_to_lock);
    if (!lock.owns_lock() || mPinned.empty()) {
        return;
    }
    auto readGlobalRaw = [](const v8::Global<v8::Value>& g) noexcept -> Addr {
        if (g.IsEmpty())
            return 0;
        const auto* slot = reinterpret_cast<const Addr* const*>(&g);
        return slot != nullptr && *slot != nullptr ? **slot : 0;
    };

    for (auto& [sfiStrong, bytecodeStrong, feedbackMetadataStrong, indirectTrustedHandle]: mPinned) {
        const Addr sfi = readGlobalRaw(sfiStrong);
        if (!V8AbiLayout::isHeapObject(sfi)) {
            continue;
        }
        const Addr expectedBc = readGlobalRaw(bytecodeStrong);
        const Addr expectedFm = readGlobalRaw(feedbackMetadataStrong);
        if (mAbi->sfiTrustedFunctionDataIsIndirect) {
            if (indirectTrustedHandle != 0 && mAbi->readSfiTrustedDataRaw(sfi) != indirectTrustedHandle) {
                mAbi->writeSfiTrustedDataRaw(sfi, indirectTrustedHandle);
            }
        } else if (V8AbiLayout::isHeapObject(expectedBc)) {
            const std::uint64_t expectedRaw = mAbi->pointerCompression ? static_cast<std::uint32_t>(expectedBc)
                                                                       : static_cast<std::uint64_t>(expectedBc);
            if (mAbi->readSfiTrustedDataRaw(sfi) != expectedRaw) {
                mAbi->writeSfiTrustedDataRaw(sfi, expectedRaw);
            }
        }
        if (V8AbiLayout::isHeapObject(expectedFm) && mAbi->sfiOuterScopeOrFeedbackMetadataOffset >= 0 &&
            mAbi->readSfiFeedbackMetadata(sfi) != expectedFm) {
            mAbi->writeSfiFeedbackMetadata(sfi, expectedFm);
        }
    }
}

void V8DeoptGate::resetSingleClosure(const Addr fn, const bool clearFeedbackCell) const noexcept {
    if (mAbi == nullptr || !mAbi->valid || !V8AbiLayout::isHeapObject(fn)) {
        return;
    }
    (void) mAbi->resetFunctionDispatchToInterpreter(fn);
    if (clearFeedbackCell) {
        if (const Addr fbCell = mAbi->readJsFunctionFeedbackCell(fn); fbCell != 0) {
            mAbi->clearFeedbackCellValue(fbCell);
        }
    }
}

void V8DeoptGate::drainPendingBaselineInstall(v8::Isolate* isolate, const v8::Local<v8::Context> context) const {
    if (isolate == nullptr || context.IsEmpty()) {
        return;
    }
    const ScriptCapture::SuppressScope suppress;
    const v8::HandleScope              hs(isolate);
    const v8::Context::Scope           cs(context);
    v8::Local<v8::Script>              drainScript;
    if (v8::Script::Compile(context,
                            v8::String::NewFromUtf8Literal(isolate, "(function(){ for (let i = 0; i < 1; ++i) {} })()"))
                .ToLocal(&drainScript)) {
        (void) drainScript->Run(context);
    }
}

auto V8DeoptGate::deoptimizeForSfi(v8::Isolate*                     isolate,
                                   const v8::Local<v8::Context>     context,
                                   const Addr                       targetSfi,
                                   const bool                       resetJitCallers,
                                   const std::function<void(Addr)>& onScriptDiscovered) const -> DeoptStats {
    if (!V8AbiLayout::isHeapObject(targetSfi)) {
        return deoptimizeForSfis(isolate, context, {}, resetJitCallers, onScriptDiscovered);
    }
    const Addr single[1] = {targetSfi};
    return deoptimizeForSfis(isolate, context, single, resetJitCallers, onScriptDiscovered);
}

auto V8DeoptGate::deoptimizeForSfis(v8::Isolate*                     isolate,
                                    const v8::Local<v8::Context>     context,
                                    const std::span<const Addr>      targetSfis,
                                    const bool                       resetJitCallers,
                                    const std::function<void(Addr)>& onScriptDiscovered) const -> DeoptStats {
    DeoptStats stats{};
    if (isolate == nullptr || context.IsEmpty() || mAbi == nullptr || !mAbi->valid) {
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

    DeoptQueryPredicate predicate{isolate, mAbi, rootedTargets, resetJitCallers, static_cast<bool>(onScriptDiscovered)};
    std::vector<v8::Global<v8::Object>> unusedOut;
    profiler->QueryObjects(context, &predicate, &unusedOut);
    drainPendingBaselineInstall(isolate, context);

    if (onScriptDiscovered) {
        for (auto& gScript: predicate.collectedScripts) {
            const Addr sc = V8AbiLayout::unwrapLocal(gScript.Get(isolate));
            gScript.Reset();
            if (V8AbiLayout::isHeapObject(sc)) {
                ++stats.scriptsDiscovered;
                onScriptDiscovered(sc);
            }
        }
    }

    std::unordered_set<Addr> liveTargetSet;
    liveTargetSet.reserve(rootedTargets.size());
    for (const auto& rt: rootedTargets) {
        if (const Addr a = V8AbiLayout::unwrapLocal(rt); V8AbiLayout::isHeapObject(a)) {
            liveTargetSet.insert(a);
        }
    }

    for (auto& gObj: predicate.collectedTargetFns) {
        const auto localObj = gObj.Get(isolate);
        gObj.Reset();
        if (localObj.IsEmpty() || !localObj->IsFunction())
            continue;
        const Addr fnAddr = V8AbiLayout::unwrapLocal(localObj);
        if (!V8AbiLayout::isHeapObject(fnAddr) || mAbi->readInstanceTypeFast(fnAddr) != mAbi->instanceTypeJsFunction) {
            continue;
        }
        if (!liveTargetSet.contains(mAbi->readJsFunctionSfi(fnAddr)))
            continue;

        ++stats.targetClosuresFound;
        const auto handle        = mAbi->readJsFunctionDispatchHandle(fnAddr);
        const auto ep            = ReadDispatchEntrypoint(*mAbi, handle);
        const bool isCompileLazy = mAbi->compileLazyEntrypoint != 0 && ep == mAbi->compileLazyEntrypoint;
        const bool isJit         = ep != 0 && ep != mAbi->interpreterTrampolineEntrypoint && !isCompileLazy;
        if (HasLiveFeedbackVector(*mAbi, fnAddr) || isJit)
            ++stats.targetInvokedClosures;
        if (isJit)
            ++stats.targetJitClosures;
        if (!isCompileLazy) {
            resetSingleClosure(fnAddr, true);
            ++stats.targetClosuresReset;
        }
    }

    const bool resetAllJitCallers   = resetJitCallers && stats.targetInvokedClosures > 0;
    const bool checkDirectReference = resetJitCallers && !resetAllJitCallers && stats.targetClosuresFound == 0;

    for (auto& gObj: predicate.collectedJitCallers) {
        const auto localObj = gObj.Get(isolate);
        gObj.Reset();
        if ((!resetAllJitCallers && !checkDirectReference) || localObj.IsEmpty() || !localObj->IsFunction())
            continue;
        const Addr fnAddr = V8AbiLayout::unwrapLocal(localObj);
        if (!V8AbiLayout::isHeapObject(fnAddr) || mAbi->readInstanceTypeFast(fnAddr) != mAbi->instanceTypeJsFunction) {
            continue;
        }
        const Addr sfi = mAbi->readJsFunctionSfi(fnAddr);
        if (!V8AbiLayout::isHeapObject(sfi) || mAbi->readInstanceTypeFast(sfi) != mAbi->instanceTypeSfi)
            continue;
        const Addr bc = mAbi->readSfiBytecodeArray(sfi);
        if (bc == 0)
            continue;
        if (checkDirectReference && !BytecodeReferencesAnySfi(*mAbi, bc, liveTargetSet))
            continue;
        if (mAbi->isJsFunctionJitCompiled(fnAddr) && HasLiveFeedbackVector(*mAbi, fnAddr)) {
            if (mAbi->resetFunctionDispatchToInterpreter(fnAddr)) {
                ++stats.jitCallersReset;
            }
        }
    }

    return stats;
}

auto V8DeoptGate::discoverLiveScripts(v8::Isolate* isolate, const v8::Local<v8::Context> context) const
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
    std::vector<v8::Global<v8::Object>> unusedOut;
    profiler->QueryObjects(context, &predicate, &unusedOut);

    out.reserve(predicate.collectedScripts.size());
    for (auto& gScript: predicate.collectedScripts) {
        const Addr script = V8AbiLayout::unwrapLocal(gScript.Get(isolate));
        gScript.Reset();
        if (V8AbiLayout::isHeapObject(script)) {
            out.push_back(script);
        }
    }
    return out;
}

} // namespace CloverNT::Core::JsHook
