#pragma once

#include <CloverNT/Core/Platform/V8NodeHeaders.hpp>

#include <cstdint>
#include <mutex>
#include <optional>
#include <random>
#include <string>
#include <string_view>

namespace CloverNT::Core::NtEngine {

struct O3Point {
    std::int32_t x{0};
    std::int32_t y{0};
};

struct O3Bounds {
    std::int32_t x{0};
    std::int32_t y{0};
    std::int32_t width{0};
    std::int32_t height{0};
};

enum class O3WindowId : std::uint8_t {
    Login           = 0,
    Main            = 1,
    Search          = 2,
    ContactAdder    = 3,
    SelectorForward = 4,
};

class O3Controller {
public:
    static auto instance() noexcept -> O3Controller&;

    void initialize(v8::Isolate*           isolate,
                    v8::Local<v8::Context> ctx,
                    v8::Local<v8::Object>  wrapperExports,
                    std::string            appId);

    void reset(v8::Isolate* isolate, v8::Local<v8::Context> ctx) noexcept;

    void reportLoginMounted(v8::Isolate* isolate, v8::Local<v8::Context> ctx);
    void reportQuickLoginClick(v8::Isolate* isolate, v8::Local<v8::Context> ctx);
    void reportPasswordLoginSequence(v8::Isolate* isolate, v8::Local<v8::Context> ctx);
    void reportLoginClosed(v8::Isolate* isolate, v8::Local<v8::Context> ctx);

    void beforeSendMessage(v8::Isolate*           isolate,
                           v8::Local<v8::Context> ctx,
                           std::int32_t           chatType,
                           std::string_view       peerUid);
    void
    afterSendMessage(v8::Isolate* isolate, v8::Local<v8::Context> ctx, std::int32_t chatType, std::string_view peerUid);

    void beforeSelectorOrForward(v8::Isolate* isolate, v8::Local<v8::Context> ctx);
    void afterSelectorOrForward(v8::Isolate* isolate, v8::Local<v8::Context> ctx);

    void beforeAddBuddy(v8::Isolate* isolate, v8::Local<v8::Context> ctx);
    void afterAddBuddy(v8::Isolate* isolate, v8::Local<v8::Context> ctx);
    void beforeJoinGroup(v8::Isolate* isolate, v8::Local<v8::Context> ctx);
    void afterJoinGroup(v8::Isolate* isolate, v8::Local<v8::Context> ctx);

    [[nodiscard]] auto rawService(v8::Isolate* isolate) const -> v8::Local<v8::Object>;

private:
    O3Controller();

    struct WindowState {
        O3Bounds bounds{};
        O3Point  cursor{0, 0};
        bool     isOpen{false};
        bool     isFocused{false};
        bool     hasMouseMoved{false};
    };

    struct ActiveAioState {
        std::string  key;
        std::string  peerUid;
        std::int32_t chatType{0};
        std::string  scene;
        std::int64_t lastFocusMs{0};
    };

    void handleAmgomDataPieceRequest(v8::Isolate* isolate, v8::Local<v8::Context> ctx, v8::Local<v8::Value> payload);

    auto openWindowLocked(O3WindowId id, bool allowInitialZero = false) -> O3Point;
    auto focusWindowLocked(O3WindowId id) -> O3Point;
    auto closeWindowLocked(O3WindowId id, O3WindowId fallbackFocus = O3WindowId::Main) -> O3Point;
    auto moveToHotspotLocked(O3WindowId id, std::string_view hotspot, std::string_view slotSeed = {}) -> O3Point;
    auto moveToSelectorHotspotLocked(std::string_view hotspot) -> O3Point;
    auto nudgeCursorLocked(O3WindowId id, int radiusX, int radiusY) -> O3Point;
    auto sampleWindowEntryLocked(const WindowState& win) -> O3Point;
    void syncHostDesktopStateLocked(const WindowState& win) noexcept;

    bool reportBehavior(v8::Isolate*           isolate,
                        v8::Local<v8::Context> ctx,
                        std::string_view       scene,
                        std::string_view       actionCode,
                        O3Point                point);

    void warmPeerSimpleInfo(v8::Isolate*           isolate,
                            v8::Local<v8::Context> ctx,
                            std::int32_t           chatType,
                            std::string_view       peerUid);

    [[nodiscard]] static auto resolveMessageScene(std::int32_t chatType) noexcept -> std::string_view;
    auto                      randomIntLocked(int lo, int hi) -> int;
    auto                      gaussianJitterLocked(int center, int radius, int minBound, int maxBound) -> int;

    mutable std::mutex            mMutex;
    std::mt19937                  mRng;
    v8::Global<v8::Object>        mO3Service;
    v8::Global<v8::Value>         mListenerId;
    std::string                   mAppId;
    WindowState                   mWindows[5]{};
    O3WindowId                    mFocusedWindow{O3WindowId::Login};
    std::optional<ActiveAioState> mActiveAio;
    bool                          mLoginMountedReported{false};
    bool                          mLoginClosedReported{false};
    std::int64_t                  mLastReportMs{0};
    std::uint64_t                 mHandshakeCount{0};
    std::uint64_t                 mReportCount{0};
};

} // namespace CloverNT::Core::NtEngine
