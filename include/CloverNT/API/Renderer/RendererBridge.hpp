#pragma once

#include <CloverNT/API/Expected.hpp>
#include <CloverNT/API/Macros.hpp>
#include <CloverNT/API/Reflect/BridgeValue.hpp>
#include <CloverNT/API/Reflect/Marshal.hpp>
#include <CloverNT/API/Reflect/Wire.hpp>

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

namespace CloverNT::Core::BridgeIpc {
class NativeBridgeClient;
class NativeSharedMemory;
} // namespace CloverNT::Core::BridgeIpc

namespace CloverNT::Renderer {

class CloverNT_API SharedMemoryRegion final {
public:
    SharedMemoryRegion() noexcept = default;
    explicit SharedMemoryRegion(std::shared_ptr<Core::BridgeIpc::NativeSharedMemory> impl) noexcept;
    ~SharedMemoryRegion();

    SharedMemoryRegion(const SharedMemoryRegion&)                        = default;
    SharedMemoryRegion& operator=(const SharedMemoryRegion&)             = default;
    SharedMemoryRegion(SharedMemoryRegion&&) noexcept                    = default;
    auto operator=(SharedMemoryRegion&&) noexcept -> SharedMemoryRegion& = default;

    [[nodiscard]] bool     valid() const noexcept;
    [[nodiscard]] explicit operator bool() const noexcept {
        return valid();
    }
    [[nodiscard]] auto data() noexcept -> std::uint8_t*;
    [[nodiscard]] auto data() const noexcept -> const std::uint8_t*;
    [[nodiscard]] auto size() const noexcept -> std::size_t;
    [[nodiscard]] auto osName() const noexcept -> std::string_view;

    [[nodiscard]] auto span() const noexcept -> std::span<const std::byte> {
        return {reinterpret_cast<const std::byte*>(data()), size()};
    }

    [[nodiscard]] auto writableSpan() noexcept -> std::span<std::byte> {
        return {reinterpret_cast<std::byte*>(data()), size()};
    }

private:
    std::shared_ptr<Core::BridgeIpc::NativeSharedMemory> mImpl;
};

class CloverNT_API StreamSubscription final {
public:
    StreamSubscription() noexcept = default;
    StreamSubscription(std::string ownerKey, std::uint64_t id) noexcept;
    ~StreamSubscription();

    StreamSubscription(const StreamSubscription&)            = delete;
    StreamSubscription& operator=(const StreamSubscription&) = delete;

    StreamSubscription(StreamSubscription&& other) noexcept;
    auto operator=(StreamSubscription&& other) noexcept -> StreamSubscription&;

    [[nodiscard]] auto id() const noexcept -> std::uint64_t {
        return mId;
    }
    [[nodiscard]] bool valid() const noexcept {
        return mId != 0;
    }
    [[nodiscard]] explicit operator bool() const noexcept {
        return valid();
    }

    void reset() noexcept;
    auto release() noexcept -> std::uint64_t;

private:
    std::string   mOwnerKey;
    std::uint64_t mId{0};
};

class CloverNT_API PeerBridgeFacade final {
public:
    using ValueCallback       = std::function<void(Expected<Reflect::BridgeValue>)>;
    using WireCallback        = std::function<void(Expected<std::vector<std::uint8_t>>)>;
    using StreamBatchCallback = std::function<void(std::vector<Reflect::BridgeValue>)>;

    PeerBridgeFacade(std::string ownerKey, std::string targetPlugin) noexcept;

    [[nodiscard]] auto targetPlugin() const noexcept -> std::string_view {
        return mTargetPlugin;
    }

    [[nodiscard]] auto callValue(std::string_view method, std::span<const Reflect::BridgeValue> args) const
            -> Expected<Reflect::BridgeValue>;

    void
    callValueAsync(std::string_view method, std::vector<Reflect::BridgeValue> args, ValueCallback onComplete) const;

    [[nodiscard]] auto callWireRaw(std::string_view method, std::span<const std::uint8_t> requestFrame) const
            -> Expected<std::vector<std::uint8_t>>;

    void
    callWireRawAsync(std::string_view method, std::vector<std::uint8_t> requestFrame, WireCallback onComplete) const;

    [[nodiscard]] auto getValueRaw(std::string_view name) const -> Expected<Reflect::BridgeValue>;
    [[nodiscard]] auto hasValue(std::string_view name) const -> Expected<bool>;

    [[nodiscard]] auto subscribeRaw(std::string_view streamName, StreamBatchCallback onBatch) const
            -> Expected<StreamSubscription>;

    [[nodiscard]] auto openSharedMemory(std::string_view name, std::size_t byteLength = 0, bool create = false) const
            -> Expected<SharedMemoryRegion>;

    template <class Ret = Reflect::BridgeValue, class... Args>
    [[nodiscard]] auto call(const std::string_view method, Args&&... args) const -> Expected<Ret> {
        Reflect::MarshalContext ctx{};
        auto                    packed = Reflect::Detail::PackBridgeArgs(ctx, std::forward<Args>(args)...);
        if (!packed) {
            return Unexpected(std::move(packed).error());
        }
        auto raw = callValue(method, *packed);
        if (!raw) {
            return Unexpected(std::move(raw).error());
        }
        if constexpr (std::is_void_v<Ret>) {
            return {};
        } else if constexpr (std::same_as<std::remove_cvref_t<Ret>, Reflect::BridgeValue>) {
            return std::move(*raw);
        } else {
            return Reflect::FromBridge<Ret>(*raw);
        }
    }

    template <class Ret = Reflect::BridgeValue, class... Args>
    void callAsync(const std::string_view method, std::function<void(Expected<Ret>)> onComplete, Args&&... args) const {
        Reflect::MarshalContext ctx{};
        auto                    packed = Reflect::Detail::PackBridgeArgs(ctx, std::forward<Args>(args)...);
        if (!packed) {
            if (onComplete) {
                onComplete(Unexpected(std::move(packed).error()));
            }
            return;
        }
        callValueAsync(method, std::move(*packed), [cb = std::move(onComplete)](Expected<Reflect::BridgeValue> raw) {
            if (!cb) {
                return;
            }
            if (!raw) {
                cb(Unexpected(std::move(raw).error()));
                return;
            }
            if constexpr (std::is_void_v<Ret>) {
                cb(Expected<void>{});
            } else if constexpr (std::same_as<std::remove_cvref_t<Ret>, Reflect::BridgeValue>) {
                cb(std::move(*raw));
            } else {
                cb(Reflect::FromBridge<Ret>(*raw));
            }
        });
    }

    template <class Ret, class... Args>
    [[nodiscard]] auto callWire(const std::string_view method, Args&&... args) const -> Expected<Ret> {
        auto frame = Reflect::EncodeWireArgs(std::forward<Args>(args)...);
        if (!frame) {
            return Unexpected(std::move(frame).error());
        }
        auto resp = callWireRaw(method, frame->u8Span());
        if (!resp) {
            return Unexpected(std::move(resp).error());
        }
        if constexpr (std::is_void_v<Ret>) {
            return {};
        } else {
            return Reflect::DecodeWire<Ret>(
                    std::span<const std::byte>(reinterpret_cast<const std::byte*>(resp->data()), resp->size()));
        }
    }

    template <class Ret, class... Args>
    void
    callWireAsync(const std::string_view method, std::function<void(Expected<Ret>)> onComplete, Args&&... args) const {
        auto frame = Reflect::EncodeWireArgs(std::forward<Args>(args)...);
        if (!frame) {
            if (onComplete) {
                onComplete(Unexpected(std::move(frame).error()));
            }
            return;
        }
        const auto                u8 = frame->u8Span();
        std::vector<std::uint8_t> reqCopy(u8.begin(), u8.end());
        callWireRawAsync(
                method, std::move(reqCopy), [cb = std::move(onComplete)](Expected<std::vector<std::uint8_t>> resp) {
                    if (!cb) {
                        return;
                    }
                    if (!resp) {
                        cb(Unexpected(std::move(resp).error()));
                        return;
                    }
                    if constexpr (std::is_void_v<Ret>) {
                        cb(Expected<void>{});
                    } else {
                        cb(Reflect::DecodeWire<Ret>(
                                std::span(reinterpret_cast<const std::byte*>(resp->data()), resp->size())));
                    }
                });
    }

    template <class T = Reflect::BridgeValue>
    [[nodiscard]] auto getValue(const std::string_view name) const -> Expected<T> {
        auto raw = getValueRaw(name);
        if (!raw) {
            return Unexpected(std::move(raw).error());
        }
        if constexpr (std::same_as<std::remove_cvref_t<T>, Reflect::BridgeValue>) {
            return std::move(*raw);
        } else {
            return Reflect::FromBridge<T>(*raw);
        }
    }

    template <class T, class Fn>
    [[nodiscard]] auto subscribe(const std::string_view streamName, Fn&& onBatch) const
            -> Expected<StreamSubscription> {
        return subscribeRaw(streamName, [cb = std::forward<Fn>(onBatch)](std::vector<Reflect::BridgeValue> rawBatch) {
            if constexpr (std::same_as<std::remove_cvref_t<T>, Reflect::BridgeValue>) {
                cb(std::span<const Reflect::BridgeValue>(rawBatch));
            } else {
                std::vector<T> typed;
                typed.reserve(rawBatch.size());
                for (const auto& item: rawBatch) {
                    if (auto conv = Reflect::FromBridge<T>(item); conv) {
                        typed.push_back(std::move(*conv));
                    }
                }
                if (!typed.empty()) {
                    cb(std::span<const T>(typed));
                }
            }
        });
    }

private:
    std::string mOwnerKey;
    std::string mTargetPlugin;
};

namespace Detail {

    inline void MergeBridgeObjects(Reflect::BridgeValue& target, const Reflect::BridgeValue& patch) {
        auto*       dstObj = std::get_if<Reflect::BridgeValue::Object>(&target.data);
        const auto* srcObj = std::get_if<Reflect::BridgeValue::Object>(&patch.data);
        if (dstObj == nullptr || srcObj == nullptr) {
            return;
        }
        for (const auto& [k, v]: *srcObj) {
            bool updated = false;
            for (auto& [dk, dv]: *dstObj) {
                if (dk == k) {
                    if (std::holds_alternative<Reflect::BridgeValue::Object>(dv.data) &&
                        std::holds_alternative<Reflect::BridgeValue::Object>(v.data)) {
                        MergeBridgeObjects(dv, v);
                    } else {
                        dv = v;
                    }
                    updated = true;
                    break;
                }
            }
            if (!updated) {
                dstObj->emplace_back(k, v);
            }
        }
    }

} // namespace Detail

class CloverNT_API RendererBridgeFacade final {
public:
    RendererBridgeFacade(std::string ownerKey, std::string pluginName) noexcept;

    [[nodiscard]] bool isConnected() const noexcept;
    [[nodiscard]] auto mainPid() const noexcept -> std::uint32_t;

    [[nodiscard]] auto self() const -> PeerBridgeFacade {
        return PeerBridgeFacade{mOwnerKey, mPluginName};
    }

    [[nodiscard]] auto peer(const std::string_view targetPlugin) const -> PeerBridgeFacade {
        return PeerBridgeFacade{mOwnerKey, std::string(targetPlugin)};
    }

    template <class Ret = Reflect::BridgeValue, class... Args>
    [[nodiscard]] auto call(const std::string_view method, Args&&... args) const -> Expected<Ret> {
        return self().call<Ret>(method, std::forward<Args>(args)...);
    }

    template <class Ret = Reflect::BridgeValue, class... Args>
    void callAsync(const std::string_view method, std::function<void(Expected<Ret>)> onComplete, Args&&... args) const {
        self().callAsync<Ret>(method, std::move(onComplete), std::forward<Args>(args)...);
    }

    template <class Ret, class... Args>
    [[nodiscard]] auto callWire(const std::string_view method, Args&&... args) const -> Expected<Ret> {
        return self().callWire<Ret>(method, std::forward<Args>(args)...);
    }

    template <class Ret, class... Args>
    void
    callWireAsync(const std::string_view method, std::function<void(Expected<Ret>)> onComplete, Args&&... args) const {
        self().callWireAsync<Ret>(method, std::move(onComplete), std::forward<Args>(args)...);
    }

    template <class T = Reflect::BridgeValue>
    [[nodiscard]] auto getValue(const std::string_view name) const -> Expected<T> {
        return self().getValue<T>(name);
    }

    [[nodiscard]] auto hasValue(const std::string_view name) const -> Expected<bool> {
        return self().hasValue(name);
    }

    template <class T, class Fn>
    [[nodiscard]] auto subscribe(const std::string_view streamName, Fn&& onBatch) const
            -> Expected<StreamSubscription> {
        return self().subscribe<T>(streamName, std::forward<Fn>(onBatch));
    }

    [[nodiscard]] auto openSharedMemory(const std::string_view name,
                                        const std::size_t      byteLength = 0,
                                        const bool             create = false) const -> Expected<SharedMemoryRegion> {
        return self().openSharedMemory(name, byteLength, create);
    }

    [[nodiscard]] auto fetchConfigRaw(std::string_view targetPlugin = {}) const -> Expected<Reflect::BridgeValue>;

    template <class T>
    [[nodiscard]] auto fetchConfig(T defaults = {}, const std::string_view targetPlugin = {}) const -> Expected<T> {
        auto remote = fetchConfigRaw(targetPlugin);
        if (!remote) {
            return Unexpected(std::move(remote).error());
        }
        auto base = Reflect::ToBridge(defaults);
        if (base && std::holds_alternative<Reflect::BridgeValue::Object>(base->data) &&
            std::holds_alternative<Reflect::BridgeValue::Object>(remote->data)) {
            Detail::MergeBridgeObjects(*base, *remote);
            return Reflect::FromBridge<T>(*base);
        }
        return Reflect::FromBridge<T>(*remote);
    }

private:
    std::string mOwnerKey;
    std::string mPluginName;
};

} // namespace CloverNT::Renderer
