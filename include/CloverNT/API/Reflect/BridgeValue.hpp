#pragma once

#include <CloverNT/API/Bridge/BridgeOwnership.hpp>
#include <CloverNT/API/Expected.hpp>
#include <CloverNT/API/Macros.hpp>
#include <CloverNT/API/Plugin/PluginActivity.hpp>
#include <CloverNT/API/Reflect/Aggregate.hpp>
#include <CloverNT/API/Reflect/Buffer.hpp>
#include <CloverNT/API/Reflect/TypeId.hpp>
#include <CloverNT/API/Utils/String.hpp>

#include <atomic>
#include <concepts>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <functional>
#include <initializer_list>
#include <memory>
#include <mutex>
#include <optional>
#include <shared_mutex>
#include <span>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

namespace CloverNT::Reflect {

struct BridgeValue;
struct ClassDescriptor;

using Bridge::BorrowedObjectHandle;
using Bridge::RegisterPluginObjectCell;
using Bridge::RevocableObjectCell;
using Plugin::AcquirePluginActivity;
using Plugin::CurrentOwnerPluginName;
using Plugin::PluginActivity;
using Plugin::ScopedOwnerPlugin;

namespace Detail {
    using Plugin::Detail::BeginClosePluginActivity;
    using Plugin::Detail::CloseAndDrainAllPluginActivities;
    using Plugin::Detail::HasAnyActiveDispatchOnThisThread;
    using Plugin::Detail::IsPluginActivelyDispatchingOnThisThread;
    using Plugin::Detail::ScopedDispatchPlugin;
    using Plugin::Detail::WaitPluginActivityIdleAndRevoke;
} // namespace Detail

class BridgeAsyncState;
using BridgeAsync = std::shared_ptr<BridgeAsyncState>;

class CloverNT_API BridgeCallableImpl {
public:
    BridgeCallableImpl()                                     = default;
    virtual ~BridgeCallableImpl()                            = default;
    BridgeCallableImpl(const BridgeCallableImpl&)            = delete;
    BridgeCallableImpl& operator=(const BridgeCallableImpl&) = delete;

    [[nodiscard]] virtual auto ownerPlugin() const noexcept -> std::string_view = 0;
    [[nodiscard]] virtual bool alive() const noexcept {
        return true;
    }
    [[nodiscard]] virtual bool canInvokeSyncHere() const noexcept = 0;

    [[nodiscard]] virtual auto nativeTag() const noexcept -> std::uint64_t {
        return 0;
    }

    [[nodiscard]] virtual auto invoke(std::span<const BridgeValue> args) -> Expected<BridgeValue> = 0;
    [[nodiscard]] virtual auto post(std::vector<BridgeValue> args) -> Expected<void>              = 0;
    [[nodiscard]] virtual auto invokeAsync(std::vector<BridgeValue> args) -> BridgeAsync          = 0;
};

using BridgeCallable = std::shared_ptr<BridgeCallableImpl>;

class CloverNT_API CoreBridgeCallable final : public BridgeCallableImpl {
public:
    using InvokeFn = auto (*)(void* rawFn, std::span<const BridgeValue> args) -> Expected<BridgeValue>;

    [[nodiscard]] static auto create(std::shared_ptr<RevocableObjectCell> cell, InvokeFn invokeFn) -> BridgeCallable;

    CoreBridgeCallable(std::shared_ptr<RevocableObjectCell> cell, InvokeFn invokeFn) noexcept;
    CoreBridgeCallable(const CoreBridgeCallable&)            = delete;
    CoreBridgeCallable& operator=(const CoreBridgeCallable&) = delete;

    [[nodiscard]] auto ownerPlugin() const noexcept -> std::string_view override;
    [[nodiscard]] bool alive() const noexcept override;
    [[nodiscard]] bool canInvokeSyncHere() const noexcept override;
    [[nodiscard]] auto invoke(std::span<const BridgeValue> args) -> Expected<BridgeValue> override;
    [[nodiscard]] auto post(std::vector<BridgeValue> args) -> Expected<void> override;
    [[nodiscard]] auto invokeAsync(std::vector<BridgeValue> args) -> BridgeAsync override;

private:
    std::shared_ptr<RevocableObjectCell> mCell;
    InvokeFn                             mInvokeFn{};
};

class CloverNT_API RemoteObjectImpl {
public:
    RemoteObjectImpl()                                   = default;
    virtual ~RemoteObjectImpl()                          = default;
    RemoteObjectImpl(const RemoteObjectImpl&)            = delete;
    RemoteObjectImpl& operator=(const RemoteObjectImpl&) = delete;

    [[nodiscard]] virtual bool alive() const noexcept {
        return true;
    }
    [[nodiscard]] virtual bool canAccessSyncHere() const noexcept = 0;
    [[nodiscard]] virtual auto nativeTag() const noexcept -> std::uint64_t {
        return 0;
    }

    [[nodiscard]] virtual auto hasProperty(std::string_view key) -> Expected<bool>                    = 0;
    [[nodiscard]] virtual auto getProperty(std::string_view key) -> Expected<BridgeValue>             = 0;
    [[nodiscard]] virtual auto setProperty(std::string_view key, BridgeValue value) -> Expected<void> = 0;
    [[nodiscard]] virtual auto propertyNames() -> Expected<std::vector<std::string>>                  = 0;

    [[nodiscard]] virtual auto invokeMethod(std::string_view method, std::span<const BridgeValue> args)
            -> Expected<BridgeValue>                                                                                = 0;
    [[nodiscard]] virtual auto postMethod(std::string_view method, std::vector<BridgeValue> args) -> Expected<void> = 0;
    [[nodiscard]] virtual auto invokeMethodAsync(std::string_view method, std::vector<BridgeValue> args)
            -> BridgeAsync                                                           = 0;
    [[nodiscard]] virtual auto getPropertyAsync(std::string_view key) -> BridgeAsync = 0;
};

using RemoteObject = std::shared_ptr<RemoteObjectImpl>;

struct BridgeValue {
    using Bytes = std::vector<std::uint8_t>;
    using Array = std::vector<BridgeValue>;

    class Object final {
    public:
        static constexpr std::size_t kHashIndexThreshold = 8;

        using Entry          = std::pair<std::string, BridgeValue>;
        using Entries        = std::vector<Entry>;
        using value_type     = Entry;
        using size_type      = Entries::size_type;
        using iterator       = Entries::iterator;
        using const_iterator = Entries::const_iterator;

        Object() = default;
        Object(const Object& other);
        auto operator=(const Object& other) -> Object&;
        Object(Object&& other) noexcept                    = default;
        auto operator=(Object&& other) noexcept -> Object& = default;
        ~Object()                                          = default;

        Object(std::initializer_list<Entry> init);

        [[nodiscard]] auto begin() noexcept -> iterator;
        [[nodiscard]] auto end() noexcept -> iterator;
        [[nodiscard]] auto begin() const noexcept -> const_iterator;
        [[nodiscard]] auto end() const noexcept -> const_iterator;
        [[nodiscard]] auto cbegin() const noexcept -> const_iterator;
        [[nodiscard]] auto cend() const noexcept -> const_iterator;
        [[nodiscard]] auto size() const noexcept -> size_type;
        [[nodiscard]] bool empty() const noexcept;
        void               reserve(size_type cap);
        void               clear() noexcept;
        [[nodiscard]] auto front() -> Entry&;
        [[nodiscard]] auto front() const -> const Entry&;
        [[nodiscard]] auto back() -> Entry&;
        [[nodiscard]] auto back() const -> const Entry&;
        [[nodiscard]] auto operator[](size_type idx) -> Entry&;
        [[nodiscard]] auto operator[](size_type idx) const -> const Entry&;

        template <class... Args>
        auto               emplace_back(Args&&... args) -> Entry&;
        void               push_back(const Entry& entry);
        void               push_back(Entry&& entry);
        auto               insert(const_iterator pos, const Entry& entry) -> iterator;
        auto               insert(const_iterator pos, Entry&& entry) -> iterator;
        auto               erase(const_iterator pos) -> iterator;
        auto               erase(const_iterator first, const_iterator last) -> iterator;
        auto               eraseKey(std::string_view key) -> size_type;
        [[nodiscard]] auto findField(std::string_view key) const noexcept -> const BridgeValue*;
        [[nodiscard]] auto findField(std::string_view key) noexcept -> BridgeValue*;
        [[nodiscard]] auto entries() noexcept -> Entries& {
            mIndex.reset();
            return mEntries;
        }
        [[nodiscard]] auto entries() const noexcept -> const Entries& {
            return mEntries;
        }

    private:
        void ensureIndex() const;

        Entries                                              mEntries;
        mutable std::unique_ptr<Utils::StringMap<size_type>> mIndex;
    };

    using Storage = std::variant<std::nullptr_t,
                                 bool,
                                 std::int64_t,
                                 std::uint64_t,
                                 double,
                                 std::string,
                                 Bytes,
                                 BridgeTypedBytes,
                                 Array,
                                 Object,
                                 std::shared_ptr<RevocableObjectCell>,
                                 BorrowedObjectHandle,
                                 RemoteObject,
                                 BridgeCallable,
                                 BridgeAsync>;

    Storage data{nullptr};

    BridgeValue() = default;
    // ReSharper disable once CppNonExplicitConvertingConstructor
    BridgeValue(std::nullptr_t) noexcept {}
    // ReSharper disable once CppNonExplicitConvertingConstructor
    BridgeValue(const bool v) noexcept : data(v) {}
    // ReSharper disable once CppNonExplicitConvertingConstructor
    BridgeValue(const std::int64_t v) noexcept : data(v) {}
    // ReSharper disable once CppNonExplicitConvertingConstructor
    BridgeValue(const std::uint64_t v) noexcept : data(v) {}
    // ReSharper disable once CppNonExplicitConvertingConstructor
    BridgeValue(const double v) noexcept : data(v) {}
    // ReSharper disable once CppNonExplicitConvertingConstructor
    BridgeValue(std::string v) noexcept : data(std::move(v)) {}
    // ReSharper disable once CppNonExplicitConvertingConstructor
    BridgeValue(Bytes v) noexcept : data(std::move(v)) {}
    // ReSharper disable once CppNonExplicitConvertingConstructor
    BridgeValue(BridgeTypedBytes v) noexcept : data(std::move(v)) {}
    // ReSharper disable once CppNonExplicitConvertingConstructor
    BridgeValue(Array v) noexcept : data(std::move(v)) {}
    // ReSharper disable once CppNonExplicitConvertingConstructor
    BridgeValue(Object v) noexcept : data(std::move(v)) {}
    // ReSharper disable once CppNonExplicitConvertingConstructor
    BridgeValue(std::shared_ptr<RevocableObjectCell> v) noexcept : data(std::move(v)) {}
    // ReSharper disable once CppNonExplicitConvertingConstructor
    BridgeValue(BorrowedObjectHandle v) noexcept : data(std::move(v)) {}
    // ReSharper disable once CppNonExplicitConvertingConstructor
    BridgeValue(RemoteObject v) noexcept : data(std::move(v)) {}
    // ReSharper disable once CppNonExplicitConvertingConstructor
    BridgeValue(BridgeCallable v) noexcept : data(std::move(v)) {}
    // ReSharper disable once CppNonExplicitConvertingConstructor
    BridgeValue(BridgeAsync v) noexcept : data(std::move(v)) {}

    [[nodiscard]] bool isNull() const noexcept {
        return std::holds_alternative<std::nullptr_t>(data);
    }

    [[nodiscard]] bool isArray() const noexcept {
        return std::holds_alternative<Array>(data);
    }

    [[nodiscard]] auto asArray() const noexcept -> const Array& {
        return std::get<Array>(data);
    }

    [[nodiscard]] bool isObject() const noexcept {
        return std::holds_alternative<Object>(data);
    }

    [[nodiscard]] auto asObject() const noexcept -> const Object& {
        return std::get<Object>(data);
    }

    [[nodiscard]] bool isBorrowedObject() const noexcept {
        return std::holds_alternative<BorrowedObjectHandle>(data);
    }

    [[nodiscard]] auto kindName() const noexcept -> std::string_view {
        return std::visit(
                []<class Alt>(const Alt& alt) -> std::string_view {
                    if constexpr (std::same_as<Alt, std::nullptr_t>) {
                        return "null";
                    } else if constexpr (std::same_as<Alt, bool>) {
                        return "boolean";
                    } else if constexpr (std::same_as<Alt, std::int64_t> || std::same_as<Alt, std::uint64_t> ||
                                         std::same_as<Alt, double>) {
                        return "number";
                    } else if constexpr (std::same_as<Alt, std::string>) {
                        return "string";
                    } else if constexpr (std::same_as<Alt, Bytes>) {
                        return "bytes";
                    } else if constexpr (std::same_as<Alt, BridgeTypedBytes>) {
                        if (alt.asArrayBuffer) {
                            return alt.buffer.isShared() ? "shared-buffer" : "buffer";
                        }
                        return ScalarElementName(alt.elementKind);
                    } else if constexpr (std::same_as<Alt, Array>) {
                        return "array";
                    } else if constexpr (std::same_as<Alt, Object>) {
                        return "object";
                    } else if constexpr (std::same_as<Alt, std::shared_ptr<RevocableObjectCell>> ||
                                         std::same_as<Alt, BorrowedObjectHandle>) {
                        return "native object";
                    } else if constexpr (std::same_as<Alt, RemoteObject>) {
                        return "remote object";
                    } else if constexpr (std::same_as<Alt, BridgeCallable>) {
                        return "function";
                    } else {
                        return "async";
                    }
                },
                data);
    }

    [[nodiscard]] auto findField(const std::string_view key) const noexcept -> const BridgeValue* {
        if (const auto* obj = std::get_if<Object>(&data)) {
            return obj->findField(key);
        }
        return nullptr;
    }
};

inline BridgeValue::Object::Object(const Object& other) : mEntries(other.mEntries) {}

inline auto BridgeValue::Object::operator=(const Object& other) -> Object& {
    if (this != &other) {
        mEntries = other.mEntries;
        mIndex.reset();
    }
    return *this;
}

inline BridgeValue::Object::Object(const std::initializer_list<Entry> init) : mEntries(init) {}

inline auto BridgeValue::Object::begin() noexcept -> iterator {
    return mEntries.begin();
}

inline auto BridgeValue::Object::end() noexcept -> iterator {
    return mEntries.end();
}

inline auto BridgeValue::Object::begin() const noexcept -> const_iterator {
    return mEntries.begin();
}

inline auto BridgeValue::Object::end() const noexcept -> const_iterator {
    return mEntries.end();
}

inline auto BridgeValue::Object::cbegin() const noexcept -> const_iterator {
    return mEntries.cbegin();
}

inline auto BridgeValue::Object::cend() const noexcept -> const_iterator {
    return mEntries.cend();
}

inline auto BridgeValue::Object::size() const noexcept -> size_type {
    return mEntries.size();
}

inline bool BridgeValue::Object::empty() const noexcept {
    return mEntries.empty();
}

inline void BridgeValue::Object::reserve(const size_type cap) {
    mEntries.reserve(cap);
}

inline void BridgeValue::Object::clear() noexcept {
    mEntries.clear();
    mIndex.reset();
}

inline auto BridgeValue::Object::front() -> Entry& {
    return mEntries.front();
}

inline auto BridgeValue::Object::front() const -> const Entry& {
    return mEntries.front();
}

inline auto BridgeValue::Object::back() -> Entry& {
    return mEntries.back();
}

inline auto BridgeValue::Object::back() const -> const Entry& {
    return mEntries.back();
}

inline auto BridgeValue::Object::operator[](const size_type idx) -> Entry& {
    return mEntries[idx];
}

inline auto BridgeValue::Object::operator[](const size_type idx) const -> const Entry& {
    return mEntries[idx];
}

template <class... Args>
inline auto BridgeValue::Object::emplace_back(Args&&... args) -> Entry& {
    auto& entry = mEntries.emplace_back(std::forward<Args>(args)...);
    if (mIndex) {
        mIndex->try_emplace(entry.first, mEntries.size() - 1);
    }
    return entry;
}

inline void BridgeValue::Object::push_back(const Entry& entry) {
    mEntries.push_back(entry);
    if (mIndex) {
        mIndex->try_emplace(mEntries.back().first, mEntries.size() - 1);
    }
}

inline void BridgeValue::Object::push_back(Entry&& entry) {
    mEntries.push_back(std::move(entry));
    if (mIndex) {
        mIndex->try_emplace(mEntries.back().first, mEntries.size() - 1);
    }
}

inline auto BridgeValue::Object::insert(const const_iterator pos, const Entry& entry) -> iterator {
    mIndex.reset();
    return mEntries.insert(pos, entry);
}

inline auto BridgeValue::Object::insert(const const_iterator pos, Entry&& entry) -> iterator {
    mIndex.reset();
    return mEntries.insert(pos, std::move(entry));
}

inline auto BridgeValue::Object::erase(const const_iterator pos) -> iterator {
    mIndex.reset();
    return mEntries.erase(pos);
}

inline auto BridgeValue::Object::erase(const const_iterator first, const const_iterator last) -> iterator {
    mIndex.reset();
    return mEntries.erase(first, last);
}

inline auto BridgeValue::Object::eraseKey(const std::string_view key) -> size_type {
    const auto erased = std::erase_if(mEntries, [&](const Entry& kv) { return kv.first == key; });
    if (erased > 0) {
        mIndex.reset();
    }
    return erased;
}

inline void BridgeValue::Object::ensureIndex() const {
    if (mIndex || mEntries.size() <= kHashIndexThreshold) {
        return;
    }
    try {
        auto idx = std::make_unique<Utils::StringMap<size_type>>();
        idx->reserve(mEntries.size());
        for (size_type i = 0; i < mEntries.size(); ++i) {
            idx->try_emplace(mEntries[i].first, i);
        }
        mIndex = std::move(idx);
    } catch (...) {
        mIndex.reset();
    }
}

inline auto BridgeValue::Object::findField(const std::string_view key) const noexcept -> const BridgeValue* {
    if (mEntries.size() > kHashIndexThreshold) {
        ensureIndex();
        if (mIndex) {
            if (const auto it = mIndex->find(key); it != mIndex->end() && it->second < mEntries.size()) {
                return &mEntries[it->second].second;
            }
            return nullptr;
        }
    }
    for (const auto& [k, v]: mEntries) {
        if (k == key) {
            return &v;
        }
    }
    return nullptr;
}

inline auto BridgeValue::Object::findField(const std::string_view key) noexcept -> BridgeValue* {
    return const_cast<BridgeValue*>(std::as_const(*this).findField(key));
}

template <>
struct DisableAggregate<BridgeValue> : std::true_type {};

class CloverNT_API BridgeAsyncState final : public std::enable_shared_from_this<BridgeAsyncState> {
public:
    using Continuation = std::function<void(const Expected<BridgeValue>&)>;

    [[nodiscard]] static auto create() -> BridgeAsync;

    BridgeAsyncState()                                   = default;
    ~BridgeAsyncState() noexcept;
    BridgeAsyncState(const BridgeAsyncState&)            = delete;
    BridgeAsyncState& operator=(const BridgeAsyncState&) = delete;

    void               resolve(BridgeValue value);
    void               reject(Error error);
    void               settle(Expected<BridgeValue> outcome);
    void               then(Continuation continuation);
    [[nodiscard]] bool ready() const;
    [[nodiscard]] auto wait() -> const Expected<BridgeValue>&;

private:
    mutable std::mutex                   mMutex;
    std::condition_variable              mCv;
    std::optional<Expected<BridgeValue>> mOutcome;
    std::vector<Continuation>            mContinuations;
};

} // namespace CloverNT::Reflect
