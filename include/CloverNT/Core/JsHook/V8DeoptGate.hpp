#pragma once

#include <CloverNT/Core/JsHook/V8AbiProbe.hpp>

#include <cstddef>
#include <cstdint>
#include <functional>
#include <mutex>
#include <span>
#include <unordered_map>
#include <vector>

namespace CloverNT::Core::JsHook {

class V8DeoptGate {
public:
    V8DeoptGate() = default;
    ~V8DeoptGate();

    V8DeoptGate(const V8DeoptGate&)            = delete;
    V8DeoptGate& operator=(const V8DeoptGate&) = delete;

    void attach(v8::Isolate* isolate, const V8AbiLayout* abi);
    void detach() noexcept;

    void pinSfi(v8::internal::Address sfi,
                std::uint64_t         indirectTrustedHandle,
                v8::internal::Address expectedBytecodeObj,
                v8::internal::Address expectedFeedbackMetadata);
    void unpinSfi(v8::internal::Address sfi);

    struct DeoptStats {
        std::size_t targetClosuresFound{0};
        std::size_t targetClosuresReset{0};
        std::size_t targetInvokedClosures{0};
        std::size_t targetJitClosures{0};
        std::size_t jitCallersReset{0};
        std::size_t scriptsDiscovered{0};
        bool        usedInspectorDeopt{false};
    };

    [[nodiscard]] auto deoptimizeForSfi(v8::Isolate*                                      isolate,
                                        v8::Local<v8::Context>                            context,
                                        v8::internal::Address                             targetSfi,
                                        bool                                              resetJitCallers    = true,
                                        const std::function<void(v8::internal::Address)>& onScriptDiscovered = {}) const
            -> DeoptStats;

    [[nodiscard]] auto
    deoptimizeForSfis(v8::Isolate*                                      isolate,
                      v8::Local<v8::Context>                            context,
                      std::span<const v8::internal::Address>            targetSfis,
                      bool                                              resetJitCallers    = true,
                      const std::function<void(v8::internal::Address)>& onScriptDiscovered = {}) const -> DeoptStats;

    void resetSingleClosure(v8::internal::Address fn, bool clearFeedbackCell = true) const noexcept;
    void drainPendingBaselineInstall(v8::Isolate* isolate, v8::Local<v8::Context> context) const;

    [[nodiscard]] auto discoverLiveScripts(v8::Isolate* isolate, v8::Local<v8::Context> context) const
            -> std::vector<v8::internal::Address>;

private:
    struct PinnedEntry {
        v8::Global<v8::Value> sfiStrong;
        v8::Global<v8::Value> bytecodeStrong;
        v8::Global<v8::Value> feedbackMetadataStrong;
        std::uint64_t         indirectTrustedHandle{0};
    };

    static void OnGcPrologue(v8::Isolate* isolate, v8::GCType type, v8::GCCallbackFlags flags, void* data);
    static void OnGcEpilogue(v8::Isolate* isolate, v8::GCType type, v8::GCCallbackFlags flags, void* data);

    void onGcTick() noexcept;

    v8::Isolate*             mIsolate{nullptr};
    const V8AbiLayout*       mAbi{nullptr};
    bool                     mAttached{false};
    mutable std::mutex       mMutex;
    std::vector<PinnedEntry> mPinned;
};

} // namespace CloverNT::Core::JsHook
