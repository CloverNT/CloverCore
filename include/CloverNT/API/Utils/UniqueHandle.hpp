#pragma once

#include <concepts>
#include <utility>

namespace CloverNT::Utils {

template <class Traits>
concept HandleTraits = requires(typename Traits::HandleType h) {
    typename Traits::HandleType;
    { Traits::Invalid() } noexcept -> std::same_as<typename Traits::HandleType>;
    { Traits::Close(h) } noexcept;
};

template <HandleTraits Traits>
class UniqueHandle final {
public:
    using HandleType = Traits::HandleType;

    constexpr UniqueHandle() noexcept : mHandle(Traits::Invalid()) {}
    constexpr explicit UniqueHandle(HandleType handle) noexcept : mHandle(handle) {}

    UniqueHandle(const UniqueHandle&)            = delete;
    UniqueHandle& operator=(const UniqueHandle&) = delete;

    constexpr UniqueHandle(UniqueHandle&& other) noexcept : mHandle(std::exchange(other.mHandle, Traits::Invalid())) {}

    constexpr auto operator=(UniqueHandle&& other) noexcept -> UniqueHandle& {
        if (this != &other) {
            reset(other.release());
        }
        return *this;
    }

    ~UniqueHandle() noexcept {
        reset();
    }

    [[nodiscard]] constexpr auto get() const noexcept -> HandleType {
        return mHandle;
    }

    [[nodiscard]] constexpr bool valid() const noexcept {
        return mHandle != Traits::Invalid();
    }

    [[nodiscard]] constexpr explicit operator bool() const noexcept {
        return valid();
    }

    [[nodiscard]] constexpr auto release() noexcept -> HandleType {
        return std::exchange(mHandle, Traits::Invalid());
    }

    void reset(HandleType replacement = Traits::Invalid()) noexcept {
        const HandleType old = std::exchange(mHandle, replacement);
        if (old != Traits::Invalid()) {
            Traits::Close(old);
        }
    }

    [[nodiscard]] auto put() noexcept -> HandleType* {
        reset();
        return &mHandle;
    }

    constexpr void swap(UniqueHandle& other) noexcept {
        std::swap(mHandle, other.mHandle);
    }

    [[nodiscard]] constexpr bool operator==(const UniqueHandle& other) const noexcept = default;

private:
    HandleType mHandle;
};

} // namespace CloverNT::Utils
