#pragma once

#include <CloverNT/Core/Platform/V8NodeHeaders.hpp>

#include <Alka/Js/Value.hpp>

#include <cstdint>
#include <mutex>
#include <optional>
#include <random>
#include <string>
#include <string_view>

namespace CloverNT::Core::Nt {

struct TelemetryPoint {
    std::int32_t x{0};
    std::int32_t y{0};
};

struct TelemetryBounds {
    std::int32_t x{0};
    std::int32_t y{0};
    std::int32_t width{0};
    std::int32_t height{0};
};

enum class TelemetryWindowId : std::uint8_t {
    Login           = 0,
    Main            = 1,
    Search          = 2,
    ContactAdder    = 3,
    SelectorForward = 4,
};

class UiTelemetrySimulator {
public:
    UiTelemetrySimulator();
    ~UiTelemetrySimulator() noexcept = default;

    UiTelemetrySimulator(const UiTelemetrySimulator&)            = delete;
    UiTelemetrySimulator& operator=(const UiTelemetrySimulator&) = delete;

    static auto instance() noexcept -> UiTelemetrySimulator&;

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
    void afterSelectorOrForwardIfCurrent(v8::Isolate* isolate);

    [[nodiscard]] auto rawService(v8::Isolate* isolate) const -> v8::Local<v8::Object>;

private:
    struct WindowState {
        TelemetryBounds bounds{};
        TelemetryPoint  cursor{.x = 0, .y = 0};
        bool            isOpen{false};
        bool            isFocused{false};
        bool            hasMouseMoved{false};
    };

    struct ActiveAioState {
        std::string  key;
        std::string  peerUid;
        std::int32_t chatType{0};
        std::string  scene;
        std::int64_t lastFocusMs{0};
    };

    void handleAmgomDataPieceRequest(v8::Isolate* isolate, v8::Local<v8::Context> ctx, v8::Local<v8::Value> payload);

    auto openWindowLocked(TelemetryWindowId id, bool allowInitialZero = false) -> TelemetryPoint;
    auto focusWindowLocked(TelemetryWindowId id) -> TelemetryPoint;
    auto closeWindowLocked(TelemetryWindowId id, TelemetryWindowId fallbackFocus = TelemetryWindowId::Main)
            -> TelemetryPoint;
    auto moveToHotspotLocked(TelemetryWindowId id, std::string_view hotspot, std::string_view slotSeed = {})
            -> TelemetryPoint;
    auto moveToSelectorHotspotLocked(std::string_view hotspot) -> TelemetryPoint;
    auto nudgeCursorLocked(TelemetryWindowId id, int radiusX, int radiusY) -> TelemetryPoint;
    auto sampleWindowEntryLocked(const WindowState& win) -> TelemetryPoint;
    void syncHostDesktopStateLocked(const WindowState& win) noexcept;

    bool reportBehavior(v8::Isolate*           isolate,
                        v8::Local<v8::Context> ctx,
                        std::string_view       scene,
                        std::string_view       actionCode,
                        TelemetryPoint         point);

    void warmPeerSimpleInfo(v8::Isolate*           isolate,
                            v8::Local<v8::Context> ctx,
                            std::int32_t           chatType,
                            std::string_view       peerUid);

    [[nodiscard]] static auto resolveMessageScene(std::int32_t chatType) noexcept -> std::string_view;
    auto                      randomIntLocked(int lo, int hi) -> int;
    auto                      gaussianJitterLocked(int center, int radius, int minBound, int maxBound) -> int;

    mutable std::mutex            mMutex;
    std::mt19937                  mRng;
    Alka::Value                   mO3Service;
    Alka::Value                   mListenerId;
    std::string                   mAppId;
    WindowState                   mWindows[5]{};
    TelemetryWindowId             mFocusedWindow{TelemetryWindowId::Login};
    std::optional<ActiveAioState> mActiveAio;
    bool                          mLoginMountedReported{false};
    bool                          mLoginClosedReported{false};
    std::int64_t                  mLastReportMs{0};
    std::uint64_t                 mHandshakeCount{0};
    std::uint64_t                 mReportCount{0};
};

} // namespace CloverNT::Core::Nt
