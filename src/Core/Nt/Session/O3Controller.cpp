#include <CloverNT/API/HostEnv.hpp>
#include <CloverNT/API/Logger.hpp>
#include <CloverNT/Core/Nt/Protocol/MediaInspector.hpp>
#include <CloverNT/Core/Nt/Session/NtSessionBridge.hpp>
#include <CloverNT/Core/Nt/Session/O3Controller.hpp>
#include <CloverNT/Runtime/Host.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstring>
#include <format>

namespace CloverNT::Core::NtEngine {

namespace {

    auto o3Logger() -> Logger& {
        static auto inst = LoggerRegistry::getInstance().getOrCreate("O3");
        return *inst;
    }

    constexpr std::array<std::uint8_t, 32> kDefaultAmgomSeed = {
            0xEBu, 0x1Fu, 0xD6u, 0xACu, 0x25u, 0x74u, 0x61u, 0x58u, 0x0Du, 0xC7u, 0x43u,
            0x8Eu, 0xB0u, 0x99u, 0xF2u, 0x3Au, 0xAEu, 0x04u, 0xCAu, 0x67u, 0x9Fu, 0x4Du,
            0x88u, 0xF5u, 0x30u, 0x72u, 0xDCu, 0x56u, 0xE3u, 0xBBu, 0x11u, 0x29u,
    };

    struct HotspotRect {
        std::string_view name;
        int              cx;
        int              cy;
        int              rx;
        int              ry;
    };

    constexpr int kSelectorDialogWidth  = 542;
    constexpr int kSelectorDialogHeight = 542;

    // Calibrated against QQNT 9.9.37-54395 BrowserWindow CSS logical dimensions & UI screenshots.
    constexpr HotspotRect kLoginHotspots[] = {
            {.name = "quickLoginBtn", .cx = 320, .cy = 348, .rx = 86, .ry = 12},
            {.name = "switchPasswordBtn", .cx = 284, .cy = 388, .rx = 24, .ry = 5},
            {.name = "uinInput", .cx = 187, .cy = 162, .rx = 80, .ry = 14},
            {.name = "passwordInput", .cx = 164, .cy = 222, .rx = 68, .ry = 14},
            {.name = "submitLoginBtn", .cx = 187, .cy = 318, .rx = 86, .ry = 12},
            {.name = "closeBtn", .cx = 620, .cy = 20, .rx = 6, .ry = 6},
    };

    constexpr HotspotRect kMainHotspots[] = {
            {.name = "sessionListItem", .cx = 181, .cy = 252, .rx = 72, .ry = 110},
            {.name = "aioMessageArea", .cx = 633, .cy = 288, .rx = 150, .ry = 110},
            {.name = "aioEditor", .cx = 631, .cy = 555, .rx = 140, .ry = 22},
            {.name = "aioSendBtn", .cx = 876, .cy = 608, .rx = 20, .ry = 9},
            {.name = "searchBarTrigger", .cx = 166, .cy = 66, .rx = 56, .ry = 9},
            {.name = "plusMenuBtn", .cx = 284, .cy = 66, .rx = 8, .ry = 8},
    };

    constexpr HotspotRect kSearchHotspots[] = {
            {.name = "searchInput", .cx = 298, .cy = 56, .rx = 150, .ry = 9},
            {.name = "searchSubmitBtn", .cx = 622, .cy = 56, .rx = 24, .ry = 9},
            {.name = "resultStrangerItem", .cx = 220, .cy = 211, .rx = 110, .ry = 12},
            {.name = "resultAddActionBtn", .cx = 632, .cy = 211, .rx = 18, .ry = 8},
            {.name = "closeBtn", .cx = 661, .cy = 16, .rx = 5, .ry = 5},
    };

    constexpr HotspotRect kContactAdderHotspots[] = {
            {.name = "verifyInput", .cx = 160, .cy = 180, .rx = 90, .ry = 24},
            {.name = "remarkInput", .cx = 160, .cy = 272, .rx = 90, .ry = 10},
            {.name = "confirmSendBtn", .cx = 176, .cy = 456, .rx = 24, .ry = 10},
            {.name = "cancelBtn", .cx = 262, .cy = 456, .rx = 24, .ry = 10},
            {.name = "cancelCloseBtn", .cx = 301, .cy = 16, .rx = 5, .ry = 5},
    };

    // Relative to the centered 542x542 <q-dialog class="selector-dialog"> inside MainWindow.
    constexpr HotspotRect kSelectorForwardHotspots[] = {
            {.name = "selectorSearchInput", .cx = 129, .cy = 33, .rx = 68, .ry = 8},
            {.name = "candidateItem", .cx = 135, .cy = 310, .rx = 68, .ry = 80},
            {.name = "confirmBtn", .cx = 392, .cy = 502, .rx = 24, .ry = 9},
            {.name = "cancelBtn", .cx = 478, .cy = 502, .rx = 24, .ry = 9},
    };

    auto lookupHotspot(const O3WindowId winId, const O3Bounds& bounds, const std::string_view name) noexcept
            -> HotspotRect {
        std::span<const HotspotRect> table;
        switch (winId) {
        case O3WindowId::Login:
            table = kLoginHotspots;
            break;
        case O3WindowId::Main:
            table = kMainHotspots;
            break;
        case O3WindowId::Search:
            table = kSearchHotspots;
            break;
        case O3WindowId::ContactAdder:
            table = kContactAdderHotspots;
            break;
        case O3WindowId::SelectorForward:
            table = kSelectorForwardHotspots;
            break;
        }
        for (const auto& hs: table) {
            if (hs.name == name) {
                if (winId == O3WindowId::SelectorForward) {
                    const int dlgX = std::max(0, (bounds.width - kSelectorDialogWidth) / 2);
                    const int dlgY = std::max(0, (bounds.height - kSelectorDialogHeight) / 2);
                    return HotspotRect{hs.name, dlgX + hs.cx, dlgY + hs.cy, hs.rx, hs.ry};
                }
                return hs;
            }
        }
        return HotspotRect{name, bounds.width / 2, bounds.height / 2, 24, 14};
    }

} // namespace

O3Controller::O3Controller() : mRng(std::random_device{}()) {
    const int dx                                                 = randomIntLocked(-36, 36);
    const int dy                                                 = randomIntLocked(-24, 24);
    mWindows[static_cast<std::size_t>(O3WindowId::Login)].bounds = {
            .x = 640 + randomIntLocked(-28, 28), .y = 308 + randomIntLocked(-20, 20), .width = 640, .height = 424};
    mWindows[static_cast<std::size_t>(O3WindowId::Main)].bounds = {
            .x = 480 + dx, .y = 200 + dy, .width = 960, .height = 640};
    mWindows[static_cast<std::size_t>(O3WindowId::Search)].bounds = {
            .x = 620 + randomIntLocked(-24, 24), .y = 160 + randomIntLocked(-18, 18), .width = 680, .height = 720};
    mWindows[static_cast<std::size_t>(O3WindowId::ContactAdder)].bounds = {
            .x = 800 + randomIntLocked(-24, 24), .y = 274 + randomIntLocked(-18, 18), .width = 320, .height = 492};
    // SelectorForward is a 542x542 modal hosted inside MainWindow and shares its viewport coordinates.
    mWindows[static_cast<std::size_t>(O3WindowId::SelectorForward)].bounds =
            mWindows[static_cast<std::size_t>(O3WindowId::Main)].bounds;
}

auto O3Controller::instance() noexcept -> O3Controller& {
    static auto* const sInstance = new O3Controller{};
    return *sInstance;
}

auto O3Controller::rawService(v8::Isolate* isolate) const -> v8::Local<v8::Object> {
    std::lock_guard lock(mMutex);
    return mO3Service.IsEmpty() ? v8::Local<v8::Object>{} : mO3Service.Get(isolate);
}

void O3Controller::initialize(v8::Isolate*           isolate,
                              v8::Local<v8::Context> ctx,
                              v8::Local<v8::Object>  wrapperExports,
                              std::string            appId) {
    if (!Host::isHeadless() || isolate == nullptr || ctx.IsEmpty() || wrapperExports.IsEmpty()) {
        return;
    }

    v8::Local<v8::Object> svcObj;
    if (const auto o3Cls = getProp(ctx, wrapperExports, "NodeIO3MiscService"); !o3Cls.IsEmpty() && o3Cls->IsObject()) {
        if (const auto o3Inst = callMethod(ctx, o3Cls.As<v8::Object>(), "get"); o3Inst && (*o3Inst)->IsObject()) {
            svcObj = o3Inst->As<v8::Object>();
        }
    }
    if (svcObj.IsEmpty()) {
        o3Logger().warn("NodeIO3MiscService unavailable on wrapper.node.");
        return;
    }

    {
        std::lock_guard lock(mMutex);
        mAppId = std::move(appId);
        if (!mO3Service.IsEmpty() && !mListenerId.IsEmpty()) {
            return;
        }
        mO3Service.Reset(isolate, svcObj);
        mLoginMountedReported = false;
        mLoginClosedReported  = false;
        mActiveAio.reset();
    }

    const auto              handlers = v8::Object::New(isolate);
    v8::Local<v8::Function> amgomCb;
    if (v8::Function::New(
                ctx,
                +[](const v8::FunctionCallbackInfo<v8::Value>& info) {
                    auto* const iso = info.GetIsolate();
                    const auto  c   = iso->GetCurrentContext();
                    const auto  arg = info.Length() >= 1 ? info[0] : v8::Local<v8::Value>{v8::Undefined(iso)};
                    instance().handleAmgomDataPieceRequest(iso, c, arg);
                })
                .ToLocal(&amgomCb)) {
        setProp(ctx, handlers, "getOnAmgomDataPiece", amgomCb);
    }

    v8::Local<v8::Value> addArgs[1] = {createJsListenerProxy(isolate, ctx, handlers)};
    if (const auto idRes = callMethod(ctx, svcObj, "addO3MiscListener", addArgs); idRes && !(*idRes).IsEmpty()) {
        std::lock_guard lock(mMutex);
        mListenerId.Reset(isolate, *idRes);
        o3Logger().debug("O3 listener registered (listenerId={})", toUtf8(isolate, *idRes));
    }
}

void O3Controller::reset(v8::Isolate* isolate, v8::Local<v8::Context> ctx) noexcept {
    v8::Local<v8::Object> svcObj;
    v8::Local<v8::Value>  listenerId;
    {
        std::lock_guard lock(mMutex);
        if (isolate != nullptr) {
            if (!mO3Service.IsEmpty()) {
                svcObj = mO3Service.Get(isolate);
            }
            if (!mListenerId.IsEmpty()) {
                listenerId = mListenerId.Get(isolate);
            }
        }
        mListenerId.Reset();
        mO3Service.Reset();
        mActiveAio.reset();
        mLoginMountedReported = false;
        mLoginClosedReported  = false;
    }
    if (isolate != nullptr && !ctx.IsEmpty() && !svcObj.IsEmpty() && !listenerId.IsEmpty() &&
        !listenerId->IsUndefined() && !listenerId->IsNull()) {
        v8::Local<v8::Value> rmArgs[1] = {listenerId};
        (void) callMethod(ctx, svcObj, "removeO3MiscListener", rmArgs);
    }
}

void O3Controller::handleAmgomDataPieceRequest(v8::Isolate*           isolate,
                                               v8::Local<v8::Context> ctx,
                                               v8::Local<v8::Value>   payload) {
    v8::Local<v8::Object> svcObj;
    std::string           appId;
    std::uint64_t         count;
    {
        std::lock_guard lock(mMutex);
        if (mO3Service.IsEmpty() || mAppId.empty()) {
            return;
        }
        svcObj = mO3Service.Get(isolate);
        appId  = mAppId;
        count  = ++mHandshakeCount;
    }

    std::string reqId;
    if (!payload.IsEmpty()) {
        if (payload->IsString()) {
            reqId = toUtf8(isolate, payload);
        } else if (payload->IsObject()) {
            reqId = toUtf8(isolate, getProp(ctx, payload.As<v8::Object>(), "amgom"));
        }
    }

    const auto ab = v8::ArrayBuffer::New(isolate, kDefaultAmgomSeed.size());
    if (ab->GetBackingStore() && ab->GetBackingStore()->Data()) {
        std::memcpy(ab->GetBackingStore()->Data(), kDefaultAmgomSeed.data(), kDefaultAmgomSeed.size());
    }
    const auto seedArr = v8::Uint8Array::New(ab, 0, kDefaultAmgomSeed.size());

    v8::Local<v8::Value> args[2] = {v8Str(isolate, appId), seedArr};
    if (auto res = callMethod(ctx, svcObj, "setAmgomDataPiece", args); !res) {
        o3Logger().warn("setAmgomDataPiece failed (error={})", res.error().message);
    } else {
        o3Logger().debug(
                "Amgom piece supplied (req={}, appId={}, count={})", reqId.empty() ? "default" : reqId, appId, count);
    }
}

void O3Controller::syncHostDesktopStateLocked(const WindowState& win) noexcept {
    using SetBoundsFn = void(CloverNT_KERNEL_CALL*)(std::int32_t, std::int32_t, std::int32_t, std::int32_t);
    using SetCursorFn = void(CloverNT_KERNEL_CALL*)(std::int32_t, std::int32_t);
    static const auto setBounds =
            reinterpret_cast<SetBoundsFn>(Host::resolveHostSymbol("CloverHostSetVirtualWindowBounds"));
    static const auto setCursor =
            reinterpret_cast<SetCursorFn>(Host::resolveHostSymbol("CloverHostSetVirtualCursorPos"));

    if (setBounds != nullptr) {
        setBounds(win.bounds.x, win.bounds.y, win.bounds.width, win.bounds.height);
    }
    if (setCursor != nullptr && win.hasMouseMoved) {
        setCursor(win.bounds.x + win.cursor.x, win.bounds.y + win.cursor.y);
    }
}

auto O3Controller::sampleWindowEntryLocked(const WindowState& win) -> O3Point {
    constexpr int minX = 18;
    const int     maxX = std::max(minX + 8, win.bounds.width - 18);
    constexpr int minY = 24;
    const int     maxY = std::max(minY + 8, win.bounds.height - 18);

    const auto& prevWin = mWindows[static_cast<std::size_t>(mFocusedWindow)];
    if (prevWin.isOpen && prevWin.hasMouseMoved) {
        const int screenX = prevWin.bounds.x + prevWin.cursor.x;
        const int screenY = prevWin.bounds.y + prevWin.cursor.y;
        const int relX    = screenX - win.bounds.x;
        const int relY    = screenY - win.bounds.y;
        if (relX >= minX && relX <= maxX && relY >= minY && relY <= maxY) {
            return O3Point{
                    .x = gaussianJitterLocked(relX, 18, minX, maxX),
                    .y = gaussianJitterLocked(relY, 14, minY, maxY),
            };
        }
    }

    const int cx = win.bounds.width / 2 + randomIntLocked(-win.bounds.width / 5, win.bounds.width / 5);
    const int cy = win.bounds.height / 2 + randomIntLocked(-win.bounds.height / 5, win.bounds.height / 5);
    return O3Point{
            .x = gaussianJitterLocked(cx, std::max(16, win.bounds.width / 7), minX, maxX),
            .y = gaussianJitterLocked(cy, std::max(14, win.bounds.height / 7), minY, maxY),
    };
}

auto O3Controller::nudgeCursorLocked(const O3WindowId id, const int radiusX, const int radiusY) -> O3Point {
    auto& win = mWindows[static_cast<std::size_t>(id)];
    if (!win.hasMouseMoved || (win.cursor.x <= 0 && win.cursor.y <= 0)) {
        win.cursor        = sampleWindowEntryLocked(win);
        win.hasMouseMoved = true;
    } else {
        constexpr int minX = 6;
        const int     maxX = std::max(6, win.bounds.width - 6);
        constexpr int minY = 6;
        const int     maxY = std::max(6, win.bounds.height - 6);
        int           nx   = gaussianJitterLocked(win.cursor.x, std::max(2, radiusX), minX, maxX);
        int           ny   = gaussianJitterLocked(win.cursor.y, std::max(2, radiusY), minY, maxY);
        if (nx == win.cursor.x && ny == win.cursor.y) {
            const int stepX = randomIntLocked(0, 1) == 0 ? -1 : 1;
            const int stepY = randomIntLocked(0, 1) == 0 ? -1 : 1;
            nx              = std::clamp(nx + stepX * randomIntLocked(1, 3), minX, maxX);
            ny              = std::clamp(ny + stepY * randomIntLocked(1, 2), minY, maxY);
        }
        win.cursor = {.x = nx, .y = ny};
    }
    syncHostDesktopStateLocked(win);
    return win.cursor;
}

auto O3Controller::openWindowLocked(const O3WindowId id, const bool allowInitialZero) -> O3Point {
    auto& target = mWindows[static_cast<std::size_t>(id)];
    if (!target.isOpen) {
        if (allowInitialZero) {
            target.cursor        = {.x = 0, .y = 0};
            target.hasMouseMoved = false;
        } else {
            target.cursor        = sampleWindowEntryLocked(target);
            target.hasMouseMoved = true;
        }
        target.isOpen = true;
    } else if (target.hasMouseMoved) {
        (void) nudgeCursorLocked(id, 10, 8);
    }
    for (std::size_t i = 0; i < std::size(mWindows); ++i) {
        mWindows[i].isFocused = (static_cast<O3WindowId>(i) == id);
    }
    mFocusedWindow = id;
    syncHostDesktopStateLocked(target);
    return target.cursor;
}

auto O3Controller::focusWindowLocked(const O3WindowId id) -> O3Point {
    auto& target = mWindows[static_cast<std::size_t>(id)];
    if (!target.isOpen) {
        return openWindowLocked(id);
    }
    for (std::size_t i = 0; i < std::size(mWindows); ++i) {
        mWindows[i].isFocused = (static_cast<O3WindowId>(i) == id);
    }
    mFocusedWindow = id;
    if (!target.hasMouseMoved || (target.cursor.x <= 0 && target.cursor.y <= 0)) {
        target.cursor        = sampleWindowEntryLocked(target);
        target.hasMouseMoved = true;
    }
    syncHostDesktopStateLocked(target);
    return target.cursor;
}

auto O3Controller::closeWindowLocked(const O3WindowId id, const O3WindowId fallbackFocus) -> O3Point {
    auto&         target  = mWindows[static_cast<std::size_t>(id)];
    const O3Point lastPos = target.hasMouseMoved ? nudgeCursorLocked(id, 4, 3) : O3Point{.x = 0, .y = 0};
    target.isOpen         = false;
    target.isFocused      = false;
    target.hasMouseMoved  = false;
    target.cursor         = {.x = 0, .y = 0};
    if (mFocusedWindow == id) {
        auto& fb = mWindows[static_cast<std::size_t>(fallbackFocus)];
        if (fb.isOpen) {
            fb.isFocused   = true;
            mFocusedWindow = fallbackFocus;
            (void) nudgeCursorLocked(fallbackFocus, 12, 9);
        }
    } else if (const auto& cur = mWindows[static_cast<std::size_t>(mFocusedWindow)]; cur.isOpen) {
        syncHostDesktopStateLocked(cur);
    }
    return lastPos;
}

auto O3Controller::randomIntLocked(const int lo, const int hi) -> int {
    if (hi <= lo) {
        return lo;
    }
    std::uniform_int_distribution dist(lo, hi);
    return dist(mRng);
}

auto O3Controller::gaussianJitterLocked(const int center, const int radius, const int minBound, const int maxBound)
        -> int {
    if (radius <= 0) {
        return std::clamp(center, minBound, maxBound);
    }
    const int s1     = randomIntLocked(-radius, radius);
    const int s2     = randomIntLocked(-radius, radius);
    const int s3     = randomIntLocked(-radius, radius);
    const int offset = (s1 + s2 + s3) / 3;
    return std::clamp(center + offset, minBound, maxBound);
}

auto O3Controller::moveToHotspotLocked(const O3WindowId       id,
                                       const std::string_view hotspot,
                                       const std::string_view slotSeed) -> O3Point {
    auto& win = mWindows[static_cast<std::size_t>(id)];
    if (!win.isOpen) {
        (void) openWindowLocked(id);
    } else if (!win.isFocused) {
        (void) focusWindowLocked(id);
    }

    const auto box     = lookupHotspot(id, win.bounds, hotspot);
    int        centerY = box.cy;
    if (!slotSeed.empty() && hotspot == "sessionListItem") {
        std::uint32_t hash = 2166136261u;
        for (const unsigned char ch: slotSeed) {
            hash = (hash ^ ch) * 16777619u;
        }
        const int slotIdx = static_cast<int>(hash % 7u);
        centerY           = 124 + slotIdx * 64 + randomIntLocked(-5, 5);
    }

    const int minX = 6;
    const int maxX = std::max(6, win.bounds.width - 6);
    const int minY = 6;
    const int maxY = std::max(6, win.bounds.height - 6);
    int       dstX = gaussianJitterLocked(box.cx, std::max(3, box.rx), minX, maxX);
    int       dstY = gaussianJitterLocked(centerY, hotspot == "sessionListItem" ? 16 : std::max(3, box.ry), minY, maxY);

    if (win.hasMouseMoved && dstX == win.cursor.x && dstY == win.cursor.y) {
        dstX = std::clamp(dstX + (randomIntLocked(0, 1) == 0 ? -2 : 2), minX, maxX);
        dstY = std::clamp(dstY + (randomIntLocked(0, 1) == 0 ? -1 : 1), minY, maxY);
    }

    win.cursor        = {.x = dstX, .y = dstY};
    win.hasMouseMoved = true;
    syncHostDesktopStateLocked(win);
    return win.cursor;
}

auto O3Controller::moveToSelectorHotspotLocked(const std::string_view hotspot) -> O3Point {
    auto& mainWin = mWindows[static_cast<std::size_t>(O3WindowId::Main)];
    if (!mainWin.isOpen) {
        (void) openWindowLocked(O3WindowId::Main);
    } else if (!mainWin.isFocused) {
        (void) focusWindowLocked(O3WindowId::Main);
    }

    const auto box  = lookupHotspot(O3WindowId::SelectorForward, mainWin.bounds, hotspot);
    const int  minX = 6;
    const int  maxX = std::max(6, mainWin.bounds.width - 6);
    const int  minY = 6;
    const int  maxY = std::max(6, mainWin.bounds.height - 6);
    int        dstX = gaussianJitterLocked(box.cx, std::max(3, box.rx), minX, maxX);
    int        dstY = gaussianJitterLocked(box.cy, std::max(3, box.ry), minY, maxY);

    if (mainWin.hasMouseMoved && dstX == mainWin.cursor.x && dstY == mainWin.cursor.y) {
        dstX = std::clamp(dstX + (randomIntLocked(0, 1) == 0 ? -2 : 2), minX, maxX);
        dstY = std::clamp(dstY + (randomIntLocked(0, 1) == 0 ? -1 : 1), minY, maxY);
    }

    mainWin.cursor        = {.x = dstX, .y = dstY};
    mainWin.hasMouseMoved = true;
    syncHostDesktopStateLocked(mainWin);
    return mainWin.cursor;
}

bool O3Controller::reportBehavior(v8::Isolate*           isolate,
                                  v8::Local<v8::Context> ctx,
                                  const std::string_view scene,
                                  const std::string_view actionCode,
                                  const O3Point          point) {
    if (!Host::isHeadless() || isolate == nullptr || ctx.IsEmpty()) {
        return false;
    }
    v8::Local<v8::Object> svcObj;
    std::int64_t          reportTsMs = nowEpochMillis();
    {
        std::lock_guard lock(mMutex);
        if (mO3Service.IsEmpty()) {
            return false;
        }
        svcObj = mO3Service.Get(isolate);
        if (reportTsMs <= mLastReportMs) {
            reportTsMs = mLastReportMs + randomIntLocked(14, 52);
        }
        mLastReportMs = reportTsMs;
        ++mReportCount;
    }

    const int  cx    = std::max(0, static_cast<int>(point.x));
    const int  cy    = std::max(0, static_cast<int>(point.y));
    const auto tsStr = std::to_string(reportTsMs);
    const auto cxStr = std::to_string(cx);
    const auto cyStr = std::to_string(cy);

    const auto tuple = v8::Array::New(isolate, 3);
    (void) tuple->Set(ctx, 0, v8Str(isolate, tsStr));
    (void) tuple->Set(ctx, 1, v8Str(isolate, cxStr));
    (void) tuple->Set(ctx, 2, v8Str(isolate, cyStr));

    v8::Local<v8::Value> args[3] = {
            v8Str(isolate, scene),
            v8Str(isolate, actionCode),
            tuple,
    };
    if (const auto res = callMethod(ctx, svcObj, "reportAmgomWeather", args); !res) {
        o3Logger().debug(
                "reportAmgomWeather failed (scene={}, action={}, error={})", scene, actionCode, res.error().message);
        return false;
    }
    o3Logger().debug("Behavior reported (scene={}, action={}, x={}, y={})", scene, actionCode, cx, cy);
    return true;
}

auto O3Controller::resolveMessageScene(const std::int32_t chatType) noexcept -> std::string_view {
    if (chatType == 1) {
        return "c_message";
    }
    if (chatType == 2) {
        return "g_message";
    }
    if (chatType >= 99 && chatType <= 110) {
        return "t_message";
    }
    return "message";
}

void O3Controller::warmPeerSimpleInfo(v8::Isolate*           isolate,
                                      v8::Local<v8::Context> ctx,
                                      const std::int32_t     chatType,
                                      const std::string_view peerUid) {
    if (chatType == 2 || peerUid.empty()) {
        return;
    }
    const auto profSvc = NtSessionBridge::instance().getService(isolate, ctx, "getProfileService");
    if (profSvc.IsEmpty()) {
        return;
    }
    const auto uids = v8::Array::New(isolate, 1);
    (void) uids->Set(ctx, 0, v8Str(isolate, peerUid));
    v8::Local<v8::Value> args[2] = {v8::Boolean::New(isolate, false), uids};
    (void) callMethod(ctx, profSvc, "getUserSimpleInfo", args);
}

void O3Controller::reportLoginMounted(v8::Isolate* isolate, v8::Local<v8::Context> ctx) {
    if (!Host::isHeadless()) {
        return;
    }
    O3Point initPos;
    {
        std::lock_guard lock(mMutex);
        if (mLoginMountedReported) {
            return;
        }
        mLoginMountedReported = true;
        mLoginClosedReported  = false;
        initPos               = openWindowLocked(O3WindowId::Login, /*allowInitialZero=*/true);
    }
    (void) reportBehavior(isolate, ctx, "login", "a1", initPos);
}

void O3Controller::reportQuickLoginClick(v8::Isolate* isolate, v8::Local<v8::Context> ctx) {
    if (!Host::isHeadless()) {
        return;
    }
    reportLoginMounted(isolate, ctx);
    O3Point pt;
    {
        std::lock_guard lock(mMutex);
        pt = moveToHotspotLocked(O3WindowId::Login, "quickLoginBtn");
    }
    (void) reportBehavior(isolate, ctx, "login", "a6", pt);
}

void O3Controller::reportPasswordLoginSequence(v8::Isolate* isolate, v8::Local<v8::Context> ctx) {
    if (!Host::isHeadless()) {
        return;
    }
    reportLoginMounted(isolate, ctx);
    O3Point switchPt;
    O3Point uinPt;
    O3Point pwdPt;
    {
        std::lock_guard lock(mMutex);
        switchPt = moveToHotspotLocked(O3WindowId::Login, "switchPasswordBtn");
    }
    (void) reportBehavior(isolate, ctx, "login", "a5", switchPt);
    {
        std::lock_guard lock(mMutex);
        uinPt = moveToHotspotLocked(O3WindowId::Login, "uinInput");
    }
    (void) reportBehavior(isolate, ctx, "login", "a3", uinPt);
    {
        std::lock_guard lock(mMutex);
        pwdPt = moveToHotspotLocked(O3WindowId::Login, "passwordInput");
    }
    (void) reportBehavior(isolate, ctx, "login", "a4", pwdPt);
    {
        std::lock_guard lock(mMutex);
        (void) moveToHotspotLocked(O3WindowId::Login, "submitLoginBtn");
    }
}

void O3Controller::reportLoginClosed(v8::Isolate* isolate, v8::Local<v8::Context> ctx) {
    if (!Host::isHeadless()) {
        return;
    }
    O3Point lastLoginCursor;
    {
        std::lock_guard lock(mMutex);
        if (!mLoginMountedReported || mLoginClosedReported) {
            return;
        }
        mLoginClosedReported = true;
        lastLoginCursor      = closeWindowLocked(O3WindowId::Login, O3WindowId::Main);
    }
    (void) reportBehavior(isolate, ctx, "login", "a2", lastLoginCursor);
    {
        std::lock_guard lock(mMutex);
        (void) openWindowLocked(O3WindowId::Main);
    }
}

void O3Controller::beforeSendMessage(v8::Isolate*           isolate,
                                     v8::Local<v8::Context> ctx,
                                     const std::int32_t     chatType,
                                     const std::string_view peerUid) {
    if (!Host::isHeadless()) {
        return;
    }
    const auto         scene = resolveMessageScene(chatType);
    const std::string  key   = std::format("{}:{}", chatType, peerUid);
    const std::int64_t now   = nowEpochMillis();

    enum class AioTransition { FirstOpen, SwitchSession, RefocusEditor, None };
    AioTransition transition = AioTransition::None;
    std::string   oldScene;
    O3Point       leavePt{};
    O3Point       listPt{};
    O3Point       editorPt{};

    {
        std::lock_guard lock(mMutex);
        if (mO3Service.IsEmpty()) {
            return;
        }
        (void) focusWindowLocked(O3WindowId::Main);
        if (!mActiveAio.has_value()) {
            transition = AioTransition::FirstOpen;
            listPt     = moveToHotspotLocked(O3WindowId::Main, "sessionListItem", key);
            // Switching/opening an AIO programmatically focuses the editor while the cursor is still on the list item.
            editorPt   = nudgeCursorLocked(O3WindowId::Main, 2, 1);
            mActiveAio = ActiveAioState{
                    .key         = key,
                    .peerUid     = std::string{peerUid},
                    .chatType    = chatType,
                    .scene       = std::string{scene},
                    .lastFocusMs = now,
            };
        } else if (mActiveAio->key != key) {
            transition = AioTransition::SwitchSession;
            oldScene   = mActiveAio->scene;
            // Clicking the target session item fires old b2, new b1, and auto-focused b3 in the same tick.
            leavePt    = moveToHotspotLocked(O3WindowId::Main, "sessionListItem", key);
            listPt     = nudgeCursorLocked(O3WindowId::Main, 2, 1);
            editorPt   = nudgeCursorLocked(O3WindowId::Main, 2, 1);
            mActiveAio = ActiveAioState{
                    .key         = key,
                    .peerUid     = std::string{peerUid},
                    .chatType    = chatType,
                    .scene       = std::string{scene},
                    .lastFocusMs = now,
            };
        } else if (now - mActiveAio->lastFocusMs > 45000) {
            transition              = AioTransition::RefocusEditor;
            editorPt                = moveToHotspotLocked(O3WindowId::Main, "aioEditor");
            mActiveAio->lastFocusMs = now;
        } else {
            if (randomIntLocked(0, 99) < 25) {
                (void) moveToHotspotLocked(O3WindowId::Main, "aioEditor");
            } else {
                (void) nudgeCursorLocked(O3WindowId::Main, 10, 7);
            }
        }
    }

    switch (transition) {
    case AioTransition::FirstOpen:
        warmPeerSimpleInfo(isolate, ctx, chatType, peerUid);
        (void) reportBehavior(isolate, ctx, scene, "b1", listPt);
        (void) reportBehavior(isolate, ctx, scene, "b3", editorPt);
        break;
    case AioTransition::SwitchSession:
        (void) reportBehavior(isolate, ctx, oldScene, "b2", leavePt);
        warmPeerSimpleInfo(isolate, ctx, chatType, peerUid);
        (void) reportBehavior(isolate, ctx, scene, "b1", listPt);
        (void) reportBehavior(isolate, ctx, scene, "b3", editorPt);
        break;
    case AioTransition::RefocusEditor:
        (void) reportBehavior(isolate, ctx, scene, "b3", editorPt);
        break;
    case AioTransition::None:
        break;
    }
}

void O3Controller::afterSendMessage(v8::Isolate*           isolate,
                                    v8::Local<v8::Context> ctx,
                                    const std::int32_t     chatType,
                                    const std::string_view /*peerUid*/) {
    if (!Host::isHeadless()) {
        return;
    }
    const auto scene = resolveMessageScene(chatType);
    O3Point    pt;
    {
        std::lock_guard lock(mMutex);
        if (mO3Service.IsEmpty()) {
            return;
        }
        const bool useButton = randomIntLocked(0, 99) < 35;
        pt                   = useButton ? moveToHotspotLocked(O3WindowId::Main, "aioSendBtn")
                                         : nudgeCursorLocked(O3WindowId::Main, 8, 5);
    }
    (void) reportBehavior(isolate, ctx, scene, "b4", pt);
}

void O3Controller::beforeSelectorOrForward(v8::Isolate* isolate, const v8::Local<v8::Context> ctx) {
    if (!Host::isHeadless()) {
        return;
    }
    O3Point openPt;
    O3Point confirmPt;
    {
        std::lock_guard lock(mMutex);
        if (mO3Service.IsEmpty()) {
            return;
        }
        (void) focusWindowLocked(O3WindowId::Main);
        openPt = moveToHotspotLocked(O3WindowId::Main, "aioMessageArea");
        (void) moveToSelectorHotspotLocked("candidateItem");
        confirmPt = moveToSelectorHotspotLocked("confirmBtn");
    }
    (void) reportBehavior(isolate, ctx, "g_new", "d1", openPt);
    (void) reportBehavior(isolate, ctx, "g_new", "d4", confirmPt);
}

void O3Controller::afterSelectorOrForward(v8::Isolate* isolate, const v8::Local<v8::Context> ctx) {
    if (!Host::isHeadless()) {
        return;
    }
    O3Point closePt;
    {
        std::lock_guard lock(mMutex);
        if (mO3Service.IsEmpty()) {
            return;
        }
        closePt = nudgeCursorLocked(O3WindowId::Main, 3, 2);
    }
    (void) reportBehavior(isolate, ctx, "g_new", "d2", closePt);
}

void O3Controller::beforeAddBuddy(v8::Isolate* isolate, v8::Local<v8::Context> ctx) {
    if (!Host::isHeadless()) {
        return;
    }
    O3Point searchPt;
    O3Point openPt;
    O3Point inputPt;
    O3Point confirmPt;
    {
        std::lock_guard lock(mMutex);
        if (mO3Service.IsEmpty()) {
            return;
        }
        (void) openWindowLocked(O3WindowId::Search);
        searchPt  = moveToHotspotLocked(O3WindowId::Search, "resultAddActionBtn");
        openPt    = openWindowLocked(O3WindowId::ContactAdder, /*allowInitialZero=*/true);
        inputPt   = moveToHotspotLocked(O3WindowId::ContactAdder, "verifyInput");
        confirmPt = moveToHotspotLocked(O3WindowId::ContactAdder, "confirmSendBtn");
    }
    (void) reportBehavior(isolate, ctx, "s_add", "c6", searchPt);
    (void) reportBehavior(isolate, ctx, "c_add", "c7", openPt);
    (void) reportBehavior(isolate, ctx, "c_add", "c9", inputPt);
    (void) reportBehavior(isolate, ctx, "c_add", "c10", confirmPt);
}

void O3Controller::afterAddBuddy(v8::Isolate* isolate, v8::Local<v8::Context> ctx) {
    if (!Host::isHeadless()) {
        return;
    }
    O3Point closePt;
    {
        std::lock_guard lock(mMutex);
        if (mO3Service.IsEmpty()) {
            return;
        }
        closePt = closeWindowLocked(O3WindowId::ContactAdder, O3WindowId::Main);
        (void) closeWindowLocked(O3WindowId::Search, O3WindowId::Main);
    }
    (void) reportBehavior(isolate, ctx, "c_add", "c8", closePt);
}

void O3Controller::beforeJoinGroup(v8::Isolate* isolate, v8::Local<v8::Context> ctx) {
    if (!Host::isHeadless()) {
        return;
    }
    O3Point searchPt;
    O3Point openPt;
    O3Point inputPt;
    O3Point confirmPt;
    {
        std::lock_guard lock(mMutex);
        if (mO3Service.IsEmpty()) {
            return;
        }
        (void) openWindowLocked(O3WindowId::Search);
        searchPt  = moveToHotspotLocked(O3WindowId::Search, "resultAddActionBtn");
        openPt    = openWindowLocked(O3WindowId::ContactAdder, /*allowInitialZero=*/true);
        inputPt   = moveToHotspotLocked(O3WindowId::ContactAdder, "verifyInput");
        confirmPt = moveToHotspotLocked(O3WindowId::ContactAdder, "confirmSendBtn");
    }
    (void) reportBehavior(isolate, ctx, "s_add", "c6", searchPt);
    (void) reportBehavior(isolate, ctx, "c_add", "c7", openPt);
    (void) reportBehavior(isolate, ctx, "g_add", "c9", inputPt);
    (void) reportBehavior(isolate, ctx, "g_add", "c10", confirmPt);
}

void O3Controller::afterJoinGroup(v8::Isolate* isolate, v8::Local<v8::Context> ctx) {
    if (!Host::isHeadless()) {
        return;
    }
    O3Point closePt;
    {
        std::lock_guard lock(mMutex);
        if (mO3Service.IsEmpty()) {
            return;
        }
        closePt = closeWindowLocked(O3WindowId::ContactAdder, O3WindowId::Main);
        (void) closeWindowLocked(O3WindowId::Search, O3WindowId::Main);
    }
    (void) reportBehavior(isolate, ctx, "c_add", "c8", closePt);
}

} // namespace CloverNT::Core::NtEngine
