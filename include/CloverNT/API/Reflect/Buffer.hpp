#pragma once

#include <CloverNT/API/Buffer/Buffer.hpp>
#include <CloverNT/API/Expected.hpp>
#include <CloverNT/API/Macros.hpp>
#include <CloverNT/API/Reflect/Aggregate.hpp>
#include <CloverNT/API/Reflect/TypeId.hpp>

#include <cstdint>
#include <memory>
#include <type_traits>

namespace CloverNT::Reflect {

using Buffer::BorrowLease;
using Buffer::BorrowScopeGuard;
using Buffer::BufferBackingMode;
using Buffer::BufferControlBlock;
using Buffer::ByteBuffer;
using Buffer::ByteView;
using Buffer::ScalarElementByteSize;
using Buffer::ScalarElementKind;
using Buffer::ScalarElementName;
using Buffer::ScalarElementTraits;
using Buffer::TypedBuffer;
using Buffer::TypedScalarElement;
using Buffer::TypedView;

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
[[nodiscard]] constexpr auto Borrow(T* ptr) noexcept -> Borrowed<T> {
    return Borrowed<T>{ptr};
}

template <class T>
[[nodiscard]] constexpr auto Borrow(T& ref) noexcept -> Borrowed<T> {
    return Borrowed<T>{std::addressof(ref)};
}

template <>
struct DisableAggregate<ByteBuffer> : std::true_type {};

template <>
struct DisableAggregate<ByteView> : std::true_type {};

template <TypedScalarElement T>
struct DisableAggregate<TypedBuffer<T>> : std::true_type {};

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
    using Buffer::Detail::BufferSandboxAllocFn;
    using Buffer::Detail::RegisterPluginBufferBlock;
    using Buffer::Detail::RevokeAllPluginBufferBlocks;
    using Buffer::Detail::RevokePluginBufferBlocks;
    using Buffer::Detail::SetBufferSandboxAllocator;
} // namespace Detail

} // namespace CloverNT::Reflect
