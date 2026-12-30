#pragma once

#include <CloverNT/Core/JsHook/V8AbiProbe.hpp>

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <span>
#include <vector>

namespace CloverNT::Core::JsHook {

class V8Deoptimizer {
public:
    V8Deoptimizer() = default;
    ~V8Deoptimizer();

    V8Deoptimizer(const V8Deoptimizer&)            = delete;
    V8Deoptimizer& operator=(const V8Deoptimizer&) = delete;

    void attach(v8::Isolate* isolate, const V8AbiLayout* abi);
    void detach() noexcept;

    void pinFunction(v8::internal::Address sfi,
                     std::uint64_t         indirectTrustedHandle,
                     v8::internal::Address expectedBytecode,
                     v8::internal::Address expectedFeedbackMetadata);
    void unpinFunction(v8::internal::Address sfi);

    [[nodiscard]] bool hasPinnedFunctions() const noexcept;
    [[nodiscard]] bool verifyOrRestorePinnedSfi(v8::internal::Address sfi) noexcept;
    [[nodiscard]] bool verifyOrRestoreAllPinned() noexcept;
    [[nodiscard]] bool hasStaleOptimizedWatch() const noexcept;
    void               evictStaleOptimizedCode(bool includeSparkplug = false) const noexcept;

    struct DeoptimizationStats {
        std::size_t targetClosuresFound{0};
        std::size_t targetClosuresReset{0};
        std::size_t jitCallersReset{0};
    };

    [[nodiscard]] auto deoptimizeForFunction(v8::Isolate*           isolate,
                                             v8::Local<v8::Context> context,
                                             v8::internal::Address  targetSfi,
                                             bool                   resetJitCallers = true,
                                             bool clearTargetFeedbackCell = false) const -> DeoptimizationStats;

    [[nodiscard]] auto deoptimizeForFunctions(v8::Isolate*                           isolate,
                                              v8::Local<v8::Context>                 context,
                                              std::span<const v8::internal::Address> targetSfis,
                                              bool                                   resetJitCallers = true,
                                              bool clearTargetFeedbackCell = false) const -> DeoptimizationStats;

    void resetSingleClosure(v8::internal::Address function, bool clearFeedbackCell = false) const noexcept;
    void drainPendingBaselineInstall(v8::Isolate* isolate, v8::Local<v8::Context> context) const;

    [[nodiscard]] auto discoverLiveScripts(v8::Isolate* isolate, v8::Local<v8::Context> context) const
            -> std::vector<v8::Global<v8::Value>>;

private:
    struct PinnedEntry {
        v8::Global<v8::Value> sfiStrong;
        v8::Global<v8::Value> bytecodeStrong;
        v8::Global<v8::Value> feedbackMetadataStrong;
        std::uint64_t         indirectTrustedHandle{0};
    };

    static void OnGcPrologue(v8::Isolate* isolate, v8::GCType type, v8::GCCallbackFlags flags, void* data);
    static void OnGcEpilogue(v8::Isolate* isolate, v8::GCType type, v8::GCCallbackFlags flags, void* data);

    void               onGcCallback() noexcept;
    void               rebuildPinnedBloomLocked() noexcept;
    static void        computePinnedBloomBits(v8::internal::Address sfi,
                                              std::uint64_t&        outLo,
                                              std::uint64_t&        outHi) noexcept;
    [[nodiscard]] bool restoreEntryIfStale(const PinnedEntry& entry) const noexcept;

    v8::Isolate*               mIsolate{nullptr};
    const V8AbiLayout*         mAbi{nullptr};
    bool                       mAttached{false};
    mutable std::mutex         mMutex;
    std::vector<PinnedEntry>   mPinned;
    std::atomic<std::size_t>   mPinnedCount{0};
    std::atomic<std::uint64_t>                mPinnedBloomLo{0};
    std::atomic<std::uint64_t>                mPinnedBloomHi{0};
    mutable std::vector<v8::internal::Address> mStaleBytecodes;
    mutable std::atomic<std::size_t>          mStaleBytecodeCount{0};
    mutable std::atomic<std::int32_t>         mStaleOptIdCutoff{0};
    mutable std::atomic<std::int64_t>         mStaleWatchUntilNs{0};
    v8::Global<v8::Private>                   mDrainKey;
};

} // namespace CloverNT::Core::JsHook
