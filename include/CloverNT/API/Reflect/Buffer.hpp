#pragma once
#include <CloverNT/API/Expected.hpp>
#include <CloverNT/API/Macros.hpp>
#include <CloverNT/API/Reflect/Aggregate.hpp>
#include <CloverNT/API/Reflect/TypeId.hpp>

#include <atomic>
#include <concepts>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <expected>
#include <functional>
#include <memory>
#include <mutex>
#include <span>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

namespace CloverNT::Reflect {

enum class BridgeErrorCode : std::int32_t {
    TypeMismatch = 1000,
    ArityMismatch,
    MissingField,
    IntegerOverflow,
    EnumOutOfRange,
    CircularReference,
    DepthExceeded,
    ObjectRevoked,
    BorrowExpired,
    ReadonlyViolation,
    CrossThreadSyncCallForbidden,
    PromiseReturnedToSyncCaller,
    PermissionDenied,
    MemberNotFound,
    ExecutionFailed,
    AlignmentViolation,
    BufferDetached,
    WireCorrupted,
    SchemaMismatch,
    StreamClosed,
    StreamFull,
    EndpointNotFound,
    EndpointAlreadyExists,
    InvalidArgument,
    PluginUnloading,
};

[[nodiscard]] inline auto bridgeError(const BridgeErrorCode code, std::string message) -> Error {
    return makeError(ErrorCategory::Event, std::move(message), static_cast<std::int32_t>(code));
}

[[nodiscard]] inline auto bridgeUnexpected(const BridgeErrorCode code, std::string message) -> std::unexpected<Error> {
    return unexpected(bridgeError(code, std::move(message)));
}

class CloverNT_API PluginActivity final {
public:
    class Guard final {
    public:
        Guard() noexcept = default;
        explicit Guard(PluginActivity* activity) noexcept : mActivity(activity) {}

        Guard(const Guard&)            = delete;
        Guard& operator=(const Guard&) = delete;

        Guard(Guard&& other) noexcept : mActivity(std::exchange(other.mActivity, nullptr)) {}

        auto operator=(Guard&& other) noexcept -> Guard& {
            if (this != &other) {
                release();
                mActivity = std::exchange(other.mActivity, nullptr);
            }
            return *this;
        }

        ~Guard() {
            release();
        }

        [[nodiscard]] explicit operator bool() const noexcept {
            return mActivity != nullptr;
        }

    private:
        void release() noexcept {
            if (mActivity != nullptr) {
                mActivity->leave();
                mActivity = nullptr;
            }
        }

        PluginActivity* mActivity{};
    };

    explicit PluginActivity(std::string pluginName) noexcept : mPluginName(std::move(pluginName)) {}
    PluginActivity(const PluginActivity&)            = delete;
    PluginActivity& operator=(const PluginActivity&) = delete;

    [[nodiscard]] auto pluginName() const noexcept -> std::string_view {
        return mPluginName;
    }

    [[nodiscard]] bool isClosing() const noexcept {
        return mClosing.load(std::memory_order_acquire);
    }

    [[nodiscard]] auto tryEnter() noexcept -> Guard {
        if (mClosing.load(std::memory_order_acquire)) {
            return Guard{};
        }
        mInFlight.fetch_add(1, std::memory_order_seq_cst);
        if (mClosing.load(std::memory_order_seq_cst)) {
            leave();
            return Guard{};
        }
        return Guard{this};
    }

    void beginClose() noexcept {
        mClosing.store(true, std::memory_order_seq_cst);
    }

    void reopen() noexcept {
        mClosing.store(false, std::memory_order_seq_cst);
    }

    [[nodiscard]] auto inFlight() const noexcept -> std::uint32_t {
        return mInFlight.load(std::memory_order_acquire);
    }

    [[nodiscard]] bool waitIdleFor(std::uint32_t timeoutMs);
    void               waitIdle();

private:
    void leave() noexcept;

    std::string             mPluginName;
    std::atomic<bool>       mClosing{false};
    std::atomic<uint32_t>   mInFlight{0};
    std::atomic<uint32_t>   mWaiters{0};
    std::mutex              mWaitMutex;
    std::condition_variable mWaitCv;
};

struct BorrowLease {
    std::atomic<bool>                  alive{true};
    mutable std::mutex                 hookMutex;
    std::vector<std::function<void()>> onRevokeHooks;

    void addRevokeHook(std::function<void()> hook) {
        if (!hook) {
            return;
        }
        {
            std::lock_guard lock(hookMutex);
            if (alive.load(std::memory_order_acquire)) {
                onRevokeHooks.push_back(std::move(hook));
                return;
            }
        }
        hook();
    }

    void revoke() noexcept {
        if (!alive.exchange(false, std::memory_order_acq_rel)) {
            return;
        }
        std::vector<std::function<void()>> hooks;
        {
            std::lock_guard lock(hookMutex);
            hooks.swap(onRevokeHooks);
        }
        for (auto& hook: hooks) {
            try {
                hook();
            } catch (...) {}
        }
    }
};

class BorrowScopeGuard final {
public:
    BorrowScopeGuard() : mLease(std::make_shared<BorrowLease>()) {}
    BorrowScopeGuard(const BorrowScopeGuard&)            = delete;
    BorrowScopeGuard& operator=(const BorrowScopeGuard&) = delete;
    ~BorrowScopeGuard() {
        if (mLease) {
            mLease->revoke();
        }
    }

    [[nodiscard]] auto lease() const noexcept -> const std::shared_ptr<BorrowLease>& {
        return mLease;
    }

private:
    std::shared_ptr<BorrowLease> mLease;
};

template <class T>
struct Borrowed {
    T* ptr{};

    [[nodiscard]] constexpr auto get() const noexcept -> T* {
        return ptr;
    }

    [[nodiscard]] constexpr auto operator->() const noexcept -> T* {
        return ptr;
    }

    [[nodiscard]] constexpr auto operator*() const noexcept -> T& {
        return *ptr;
    }

    [[nodiscard]] constexpr explicit operator bool() const noexcept {
        return ptr != nullptr;
    }
};

template <class T>
struct DisableAggregate<Borrowed<T>> : std::true_type {};

template <class T>
[[nodiscard]] constexpr auto borrow(T* ptr) noexcept -> Borrowed<T> {
    return Borrowed<T>{ptr};
}

template <class T>
[[nodiscard]] constexpr auto borrow(T& ref) noexcept -> Borrowed<T> {
    return Borrowed<T>{std::addressof(ref)};
}

enum class ScalarElementKind : std::uint8_t {
    Uint8 = 0,
    Int8,
    Int16,
    Uint16,
    Int32,
    Uint32,
    Int64,
    Uint64,
    Float32,
    Float64,
};

[[nodiscard]] constexpr auto scalarElementByteSize(const ScalarElementKind kind) noexcept -> std::size_t {
    switch (kind) {
    case ScalarElementKind::Uint8:
    case ScalarElementKind::Int8:
        return 1;
    case ScalarElementKind::Int16:
    case ScalarElementKind::Uint16:
        return 2;
    case ScalarElementKind::Int32:
    case ScalarElementKind::Uint32:
    case ScalarElementKind::Float32:
        return 4;
    case ScalarElementKind::Int64:
    case ScalarElementKind::Uint64:
    case ScalarElementKind::Float64:
        return 8;
    }
    return 1;
}

[[nodiscard]] constexpr auto scalarElementTsName(const ScalarElementKind kind) noexcept -> std::string_view {
    switch (kind) {
    case ScalarElementKind::Uint8:
        return "Uint8Array";
    case ScalarElementKind::Int8:
        return "Int8Array";
    case ScalarElementKind::Int16:
        return "Int16Array";
    case ScalarElementKind::Uint16:
        return "Uint16Array";
    case ScalarElementKind::Int32:
        return "Int32Array";
    case ScalarElementKind::Uint32:
        return "Uint32Array";
    case ScalarElementKind::Int64:
        return "BigInt64Array";
    case ScalarElementKind::Uint64:
        return "BigUint64Array";
    case ScalarElementKind::Float32:
        return "Float32Array";
    case ScalarElementKind::Float64:
        return "Float64Array";
    }
    return "Uint8Array";
}

template <class T>
struct ScalarElementTraits {
    static constexpr bool valid = false;
};

template <>
struct ScalarElementTraits<std::uint8_t> {
    static constexpr bool             valid  = true;
    static constexpr auto             kind   = ScalarElementKind::Uint8;
    static constexpr std::string_view tsName = "Uint8Array";
};

template <>
struct ScalarElementTraits<std::byte> {
    static constexpr bool             valid  = true;
    static constexpr auto             kind   = ScalarElementKind::Uint8;
    static constexpr std::string_view tsName = "Uint8Array";
};

template <>
struct ScalarElementTraits<std::int8_t> {
    static constexpr bool             valid  = true;
    static constexpr auto             kind   = ScalarElementKind::Int8;
    static constexpr std::string_view tsName = "Int8Array";
};

template <>
struct ScalarElementTraits<std::int16_t> {
    static constexpr bool             valid  = true;
    static constexpr auto             kind   = ScalarElementKind::Int16;
    static constexpr std::string_view tsName = "Int16Array";
};

template <>
struct ScalarElementTraits<std::uint16_t> {
    static constexpr bool             valid  = true;
    static constexpr auto             kind   = ScalarElementKind::Uint16;
    static constexpr std::string_view tsName = "Uint16Array";
};

template <>
struct ScalarElementTraits<std::int32_t> {
    static constexpr bool             valid  = true;
    static constexpr auto             kind   = ScalarElementKind::Int32;
    static constexpr std::string_view tsName = "Int32Array";
};

template <>
struct ScalarElementTraits<std::uint32_t> {
    static constexpr bool             valid  = true;
    static constexpr auto             kind   = ScalarElementKind::Uint32;
    static constexpr std::string_view tsName = "Uint32Array";
};

template <>
struct ScalarElementTraits<std::int64_t> {
    static constexpr bool             valid  = true;
    static constexpr auto             kind   = ScalarElementKind::Int64;
    static constexpr std::string_view tsName = "BigInt64Array";
};

template <>
struct ScalarElementTraits<std::uint64_t> {
    static constexpr bool             valid  = true;
    static constexpr auto             kind   = ScalarElementKind::Uint64;
    static constexpr std::string_view tsName = "BigUint64Array";
};

template <>
struct ScalarElementTraits<float> {
    static constexpr bool             valid  = true;
    static constexpr auto             kind   = ScalarElementKind::Float32;
    static constexpr std::string_view tsName = "Float32Array";
};

template <>
struct ScalarElementTraits<double> {
    static constexpr bool             valid  = true;
    static constexpr auto             kind   = ScalarElementKind::Float64;
    static constexpr std::string_view tsName = "Float64Array";
};

template <class T>
concept TypedScalarElement = ScalarElementTraits<std::remove_cv_t<T>>::valid;

enum class BufferBackingMode : std::uint8_t {
    HostAllocated = 0,
    SandboxManaged,
    ExternalOwned,
};

class CloverNT_API BufferControlBlock {
public:
    BufferControlBlock()                                     = default;
    virtual ~BufferControlBlock()                            = default;
    BufferControlBlock(const BufferControlBlock&)            = delete;
    BufferControlBlock& operator=(const BufferControlBlock&) = delete;

    [[nodiscard]] virtual auto data() noexcept -> std::byte*              = 0;
    [[nodiscard]] virtual auto size() const noexcept -> std::size_t       = 0;
    [[nodiscard]] virtual auto mode() const noexcept -> BufferBackingMode = 0;

    [[nodiscard]] virtual bool isShared() const noexcept {
        return false;
    }

    [[nodiscard]] virtual bool isReadOnly() const noexcept {
        return false;
    }

    [[nodiscard]] virtual bool isUserResizable() const noexcept {
        return false;
    }

    [[nodiscard]] virtual bool alive() const noexcept {
        return true;
    }

    [[nodiscard]] virtual auto ownerPlugin() const noexcept -> std::string_view {
        return {};
    }

    [[nodiscard]] virtual auto nativeBackingHandle() const noexcept -> const void* {
        return nullptr;
    }

    virtual void addRevokeHook(const std::function<void()>& hook) {
        (void) hook;
    }

    virtual void revoke() noexcept {}
};

class CloverNT_API ByteBuffer final {
public:
    using ExternalDeleter = std::function<void(void*, std::size_t)>;

    ByteBuffer() noexcept = default;

    ByteBuffer(std::shared_ptr<BufferControlBlock> block,
               const std::size_t                   offset   = 0,
               const std::size_t                   length   = 0,
               const bool                          readOnly = false) noexcept
        : mBlock(std::move(block)), mOffset(offset), mLength(length), mReadOnly(readOnly) {}

    [[nodiscard]] static auto allocate(std::size_t byteLength) -> ByteBuffer;
    [[nodiscard]] static auto allocateShared(std::size_t byteLength) -> ByteBuffer;
    [[nodiscard]] static auto copyOf(std::span<const std::byte> bytes) -> ByteBuffer;
    [[nodiscard]] static auto copyOf(std::span<const std::uint8_t> bytes) -> ByteBuffer;
    [[nodiscard]] static auto
    wrapExternal(void* data, std::size_t byteLength, ExternalDeleter deleter = {}, bool readOnly = false) -> ByteBuffer;

    [[nodiscard]] bool valid() const noexcept {
        return mBlock != nullptr && mBlock->alive();
    }

    [[nodiscard]] bool alive() const noexcept {
        return mBlock == nullptr ? mLength == 0 : mBlock->alive();
    }

    [[nodiscard]] bool empty() const noexcept {
        return mLength == 0 || !alive();
    }

    [[nodiscard]] auto size() const noexcept -> std::size_t {
        return alive() ? mLength : 0;
    }

    [[nodiscard]] auto offset() const noexcept -> std::size_t {
        return mOffset;
    }

    [[nodiscard]] bool isShared() const noexcept {
        return mBlock != nullptr && mBlock->isShared();
    }

    [[nodiscard]] bool isReadOnly() const noexcept {
        return mReadOnly || (mBlock != nullptr && mBlock->isReadOnly());
    }

    [[nodiscard]] auto block() const noexcept -> const std::shared_ptr<BufferControlBlock>& {
        return mBlock;
    }

    [[nodiscard]] auto data() const noexcept -> const std::byte* {
        if (!mBlock || !mBlock->alive() || mLength == 0) {
            return nullptr;
        }
        const auto* base = mBlock->data();
        return base != nullptr ? base + mOffset : nullptr;
    }

    [[nodiscard]] auto writableData() const noexcept -> std::byte* {
        if (isReadOnly() || !mBlock || !mBlock->alive() || mLength == 0) {
            return nullptr;
        }
        auto* base = mBlock->data();
        return base != nullptr ? base + mOffset : nullptr;
    }

    [[nodiscard]] auto span() const noexcept -> std::span<const std::byte> {
        const auto* ptr = data();
        return ptr != nullptr ? std::span{ptr, mLength} : std::span<const std::byte>{};
    }

    [[nodiscard]] auto u8Span() const noexcept -> std::span<const std::uint8_t> {
        const auto* ptr = data();
        return ptr != nullptr ? std::span{reinterpret_cast<const std::uint8_t*>(ptr), mLength}
                              : std::span<const std::uint8_t>{};
    }

    [[nodiscard]] auto writableSpan() const -> Expected<std::span<std::byte>> {
        if (mBlock && !mBlock->alive()) {
            return bridgeUnexpected(BridgeErrorCode::BufferDetached, "buffer has been detached or revoked");
        }
        if (isReadOnly()) {
            return bridgeUnexpected(BridgeErrorCode::ReadonlyViolation, "buffer is read-only");
        }
        if (mLength == 0) {
            return std::span<std::byte>{};
        }
        auto* ptr = writableData();
        if (ptr == nullptr) {
            return bridgeUnexpected(BridgeErrorCode::BufferDetached, "buffer backing memory is unavailable");
        }
        return std::span{ptr, mLength};
    }

    [[nodiscard]] auto slice(const std::size_t subOffset, const std::size_t subLength) const noexcept -> ByteBuffer {
        if (!mBlock || subOffset >= mLength) {
            return ByteBuffer{};
        }
        const std::size_t clamped = subLength > mLength - subOffset ? mLength - subOffset : subLength;
        return ByteBuffer{mBlock, mOffset + subOffset, clamped, mReadOnly};
    }

    [[nodiscard]] auto asReadOnly() const noexcept -> ByteBuffer {
        return ByteBuffer{mBlock, mOffset, mLength, true};
    }

private:
    std::shared_ptr<BufferControlBlock> mBlock;
    std::size_t                         mOffset{0};
    std::size_t                         mLength{0};
    bool                                mReadOnly{false};
};

template <>
struct DisableAggregate<ByteBuffer> : std::true_type {};

class ByteView final {
public:
    ByteView() noexcept = default;

    ByteView(const std::byte* data, const std::size_t size, std::shared_ptr<BorrowLease> lease = {}) noexcept
        : mData(data), mSize(size), mLease(std::move(lease)) {}

    // ReSharper disable once CppNonExplicitConvertingConstructor
    ByteView(const std::span<const std::byte> span) noexcept : mData(span.data()), mSize(span.size()) {}

    // ReSharper disable once CppNonExplicitConvertingConstructor
    ByteView(const std::span<const std::uint8_t> span) noexcept
        : mData(reinterpret_cast<const std::byte*>(span.data())), mSize(span.size()) {}

    // ReSharper disable once CppNonExplicitConvertingConstructor
    ByteView(const ByteBuffer& buffer) noexcept : mData(buffer.data()), mSize(buffer.size()) {}

    [[nodiscard]] bool alive() const noexcept {
        return !mLease || mLease->alive.load(std::memory_order_acquire);
    }

    [[nodiscard]] auto size() const noexcept -> std::size_t {
        return alive() ? mSize : 0;
    }

    [[nodiscard]] bool empty() const noexcept {
        return size() == 0;
    }

    [[nodiscard]] auto data() const noexcept -> const std::byte* {
        return alive() ? mData : nullptr;
    }

    [[nodiscard]] auto lease() const noexcept -> const std::shared_ptr<BorrowLease>& {
        return mLease;
    }

    [[nodiscard]] auto span() const -> Expected<std::span<const std::byte>> {
        if (!alive()) {
            return bridgeUnexpected(BridgeErrorCode::BorrowExpired, "borrowed ByteView has expired");
        }
        if (mData == nullptr || mSize == 0) {
            return std::span<const std::byte>{};
        }
        return std::span{mData, mSize};
    }

    [[nodiscard]] auto u8Span() const -> Expected<std::span<const std::uint8_t>> {
        auto s = span();
        if (!s) {
            return unexpected(std::move(s).error());
        }
        return std::span{reinterpret_cast<const std::uint8_t*>(s->data()), s->size()};
    }

private:
    const std::byte*             mData{};
    std::size_t                  mSize{};
    std::shared_ptr<BorrowLease> mLease;
};

template <>
struct DisableAggregate<ByteView> : std::true_type {};

template <TypedScalarElement T>
class TypedBuffer final {
public:
    using ElementType                     = std::remove_cv_t<T>;
    static constexpr auto kElementKind    = ScalarElementTraits<ElementType>::kind;
    static constexpr auto kTsTypeName     = ScalarElementTraits<ElementType>::tsName;
    static constexpr bool kIsConstElement = std::is_const_v<T>;

    TypedBuffer() noexcept = default;

    [[nodiscard]] static auto allocate(const std::size_t count) -> TypedBuffer {
        return TypedBuffer{ByteBuffer::allocate(count * sizeof(ElementType)), count};
    }

    [[nodiscard]] static auto allocateShared(const std::size_t count) -> TypedBuffer {
        return TypedBuffer{ByteBuffer::allocateShared(count * sizeof(ElementType)), count};
    }

    [[nodiscard]] static auto copyOf(const std::span<const ElementType> values) -> TypedBuffer {
        auto buf = ByteBuffer::allocate(values.size_bytes());
        if (!values.empty()) {
            if (auto* dst = buf.writableData(); dst != nullptr) {
                std::memcpy(dst, values.data(), values.size_bytes());
            }
        }
        return TypedBuffer{std::move(buf), values.size()};
    }

    [[nodiscard]] static auto fromBytes(ByteBuffer bytes) -> Expected<TypedBuffer> {
        if (!bytes.alive()) {
            return bridgeUnexpected(BridgeErrorCode::BufferDetached, "buffer has been detached or revoked");
        }
        const std::size_t byteLen = bytes.size();
        if (byteLen % sizeof(ElementType) != 0) {
            return bridgeUnexpected(BridgeErrorCode::AlignmentViolation,
                                    "buffer byte length (" + std::to_string(byteLen) + ") is not a multiple of " +
                                            std::to_string(sizeof(ElementType)) + " for " + std::string(kTsTypeName));
        }
        if (byteLen > 0) {
            if (const auto addr = reinterpret_cast<std::uintptr_t>(bytes.data()); addr % alignof(ElementType) != 0) {
                return bridgeUnexpected(BridgeErrorCode::AlignmentViolation,
                                        "buffer address is not aligned to " + std::to_string(alignof(ElementType)) +
                                                " bytes for " + std::string(kTsTypeName));
            }
        }
        if constexpr (kIsConstElement) {
            bytes = bytes.asReadOnly();
        }
        return TypedBuffer{std::move(bytes), byteLen / sizeof(ElementType)};
    }

    [[nodiscard]] bool alive() const noexcept {
        return mBytes.alive();
    }

    [[nodiscard]] auto size() const noexcept -> std::size_t {
        return mBytes.alive() ? mCount : 0;
    }

    [[nodiscard]] auto byteLength() const noexcept -> std::size_t {
        return mBytes.size();
    }

    [[nodiscard]] bool empty() const noexcept {
        return size() == 0;
    }

    [[nodiscard]] bool isShared() const noexcept {
        return mBytes.isShared();
    }

    [[nodiscard]] bool isReadOnly() const noexcept {
        return kIsConstElement || mBytes.isReadOnly();
    }

    [[nodiscard]] auto bytes() const noexcept -> const ByteBuffer& {
        return mBytes;
    }

    [[nodiscard]] auto data() const noexcept -> const ElementType* {
        const auto* raw = mBytes.data();
        return raw != nullptr ? reinterpret_cast<const ElementType*>(raw) : nullptr;
    }

    [[nodiscard]] auto writableData() const noexcept -> ElementType*
        requires(!kIsConstElement)
    {
        auto* raw = mBytes.writableData();
        return raw != nullptr ? reinterpret_cast<ElementType*>(raw) : nullptr;
    }

    [[nodiscard]] auto span() const noexcept -> std::span<const ElementType> {
        const auto* ptr = data();
        return ptr != nullptr ? std::span<const ElementType>{ptr, size()} : std::span<const ElementType>{};
    }

    [[nodiscard]] auto writableSpan() const -> Expected<std::span<ElementType>>
        requires(!kIsConstElement)
    {
        auto raw = mBytes.writableSpan();
        if (!raw) {
            return unexpected(std::move(raw).error());
        }
        if (raw->empty()) {
            return std::span<ElementType>{};
        }
        return std::span<ElementType>{reinterpret_cast<ElementType*>(raw->data()), mCount};
    }

    [[nodiscard]] auto operator[](const std::size_t index) const noexcept -> const ElementType& {
        return data()[index];
    }

private:
    TypedBuffer(ByteBuffer bytes, const std::size_t count) noexcept : mBytes(std::move(bytes)), mCount(count) {}

    ByteBuffer  mBytes;
    std::size_t mCount{0};
};

template <TypedScalarElement T>
struct DisableAggregate<TypedBuffer<T>> : std::true_type {};

template <TypedScalarElement T>
class TypedView final {
public:
    using ElementType                  = std::remove_cv_t<T>;
    static constexpr auto kElementKind = ScalarElementTraits<ElementType>::kind;
    static constexpr auto kTsTypeName  = ScalarElementTraits<ElementType>::tsName;

    TypedView() noexcept = default;

    TypedView(const ElementType* data, const std::size_t count, std::shared_ptr<BorrowLease> lease = {}) noexcept
        : mData(data), mCount(count), mLease(std::move(lease)) {}

    // ReSharper disable once CppNonExplicitConvertingConstructor
    TypedView(const std::span<const ElementType> values) noexcept : mData(values.data()), mCount(values.size()) {}

    // ReSharper disable once CppNonExplicitConvertingConstructor
    TypedView(const TypedBuffer<T>& buf) noexcept : mData(buf.data()), mCount(buf.size()) {}

    [[nodiscard]] bool alive() const noexcept {
        return !mLease || mLease->alive.load(std::memory_order_acquire);
    }

    [[nodiscard]] auto size() const noexcept -> std::size_t {
        return alive() ? mCount : 0;
    }

    [[nodiscard]] bool empty() const noexcept {
        return size() == 0;
    }

    [[nodiscard]] auto data() const noexcept -> const ElementType* {
        return alive() ? mData : nullptr;
    }

    [[nodiscard]] auto lease() const noexcept -> const std::shared_ptr<BorrowLease>& {
        return mLease;
    }

    [[nodiscard]] auto span() const -> Expected<std::span<const ElementType>> {
        if (!alive()) {
            return bridgeUnexpected(BridgeErrorCode::BorrowExpired,
                                    "borrowed " + std::string(kTsTypeName) + " view has expired");
        }
        if (mData == nullptr || mCount == 0) {
            return std::span<const ElementType>{};
        }
        return std::span<const ElementType>{mData, mCount};
    }

private:
    const ElementType*           mData{};
    std::size_t                  mCount{};
    std::shared_ptr<BorrowLease> mLease;
};

template <TypedScalarElement T>
struct DisableAggregate<TypedView<T>> : std::true_type {};

struct BridgeTypedBytes {
    ByteBuffer        buffer;
    ScalarElementKind elementKind{ScalarElementKind::Uint8};
    bool              asArrayBuffer{false};
};

template <>
struct DisableAggregate<BridgeTypedBytes> : std::true_type {};

namespace Detail {
    using BufferSandboxAllocFn = auto (*)(std::size_t size, bool shared) -> std::shared_ptr<BufferControlBlock>;

    CloverNT_API void setBufferSandboxAllocator(BufferSandboxAllocFn fn) noexcept;
    CloverNT_API void registerPluginBufferBlock(std::string_view pluginName, std::weak_ptr<BufferControlBlock> block);
    CloverNT_API void revokePluginBufferBlocks(std::string_view pluginName) noexcept;
    CloverNT_API void revokeAllPluginBufferBlocks() noexcept;
} // namespace Detail

} // namespace CloverNT::Reflect
