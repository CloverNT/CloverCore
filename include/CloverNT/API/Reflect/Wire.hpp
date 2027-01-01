#pragma once

#include <CloverNT/API/Expected.hpp>
#include <CloverNT/API/Reflect/Aggregate.hpp>
#include <CloverNT/API/Reflect/BridgeValue.hpp>
#include <CloverNT/API/Reflect/Buffer.hpp>
#include <CloverNT/API/Reflect/Marshal.hpp>
#include <CloverNT/API/Reflect/TypeId.hpp>

#include <algorithm>
#include <array>
#include <bit>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <type_traits>
#include <unordered_map>
#include <utility>
#include <variant>
#include <vector>

namespace CloverNT::Reflect {

static_assert(std::endian::native == std::endian::little, "CloverWire requires a little-endian target architecture");

inline constexpr std::uint8_t kWireMagic0      = 0x43; // 'C'
inline constexpr std::uint8_t kWireMagic1      = 0x57; // 'W'
inline constexpr std::uint8_t kWireVersion     = 0x01;
inline constexpr std::size_t  kWireHeaderBytes = 12;

enum class WireFrameFlags : std::uint8_t {
    None       = 0x00,
    ErrorFrame = 0x01,
    TupleArgs  = 0x02,
};

struct WireHeader {
    std::uint8_t  version{kWireVersion};
    std::uint8_t  flags{0};
    std::uint64_t schemaHash{0};
};

class WireWriter final {
public:
    explicit WireWriter(const std::size_t initialCapacity = 128) {
        mBytes.reserve(initialCapacity);
    }

    [[nodiscard]] auto size() const noexcept -> std::size_t {
        return mBytes.size();
    }

    [[nodiscard]] auto data() const noexcept -> const std::byte* {
        return mBytes.data();
    }

    [[nodiscard]] auto span() const noexcept -> std::span<const std::byte> {
        return mBytes;
    }

    void writeHeader(const std::uint8_t flags, const std::uint64_t schemaHash) {
        writeU8(kWireMagic0);
        writeU8(kWireMagic1);
        writeU8(kWireVersion);
        writeU8(flags);
        writePod(schemaHash);
    }

    void writeU8(const std::uint8_t v) {
        mBytes.push_back(static_cast<std::byte>(v));
    }

    template <class T>
        requires(std::is_trivially_copyable_v<T> && !std::same_as<T, bool>)
    void writePod(const T& v) {
        const std::size_t pos = mBytes.size();
        mBytes.resize(pos + sizeof(T));
        std::memcpy(mBytes.data() + pos, &v, sizeof(T));
    }

    void writeBytes(const void* src, const std::size_t len) {
        if (len == 0 || src == nullptr) {
            return;
        }
        const std::size_t pos = mBytes.size();
        mBytes.resize(pos + len);
        std::memcpy(mBytes.data() + pos, src, len);
    }

    void writeVarUint(std::size_t value) {
        while (value >= 0x80u) {
            writeU8(static_cast<std::uint8_t>((value & 0x7Fu) | 0x80u));
            value >>= 7u;
        }
        writeU8(static_cast<std::uint8_t>(value));
    }

    void writeString(const std::string_view sv) {
        writeVarUint(sv.size());
        writeBytes(sv.data(), sv.size());
    }

    [[nodiscard]] auto finishBuffer() const -> ByteBuffer {
        return ByteBuffer::copyOf(std::span{mBytes.data(), mBytes.size()});
    }

private:
    std::vector<std::byte> mBytes;
};

class WireReader final {
public:
    static constexpr std::size_t kMaxDepth     = 64;
    static constexpr std::size_t kMaxContainer = std::size_t{64} * 1024u * 1024u; // 64M elements guard

    explicit WireReader(const std::span<const std::byte> bytes) noexcept : mBytes(bytes) {}

    [[nodiscard]] auto remaining() const noexcept -> std::size_t {
        return mBytes.size() - mOffset;
    }

    [[nodiscard]] auto offset() const noexcept -> std::size_t {
        return mOffset;
    }

    [[nodiscard]] auto readHeader() -> Expected<WireHeader> {
        if (remaining() < kWireHeaderBytes) {
            return BridgeUnexpected(BridgeErrorCode::WireCorrupted, "CloverWire frame truncated before 12-byte header");
        }
        const auto m0 = readU8Unchecked();
        const auto m1 = readU8Unchecked();
        if (m0 != kWireMagic0 || m1 != kWireMagic1) {
            return BridgeUnexpected(BridgeErrorCode::WireCorrupted, "invalid CloverWire magic bytes");
        }
        WireHeader hdr{};
        hdr.version = readU8Unchecked();
        if (hdr.version != kWireVersion) {
            return BridgeUnexpected(BridgeErrorCode::WireCorrupted,
                                    "unsupported CloverWire protocol version " + std::to_string(hdr.version));
        }
        hdr.flags = readU8Unchecked();
        std::memcpy(&hdr.schemaHash, mBytes.data() + mOffset, sizeof(std::uint64_t));
        mOffset += sizeof(std::uint64_t);
        return hdr;
    }

    [[nodiscard]] auto readU8() -> Expected<std::uint8_t> {
        if (remaining() < 1) {
            return BridgeUnexpected(BridgeErrorCode::WireCorrupted, "unexpected end of CloverWire stream");
        }
        return readU8Unchecked();
    }

    template <class T>
        requires(std::is_trivially_copyable_v<T> && !std::same_as<T, bool>)
    [[nodiscard]] auto readPod() -> Expected<T> {
        if (remaining() < sizeof(T)) {
            return BridgeUnexpected(BridgeErrorCode::WireCorrupted, "unexpected end of CloverWire stream");
        }
        T out{};
        std::memcpy(&out, mBytes.data() + mOffset, sizeof(T));
        mOffset += sizeof(T);
        return out;
    }

    [[nodiscard]] auto readVarUint() -> Expected<std::size_t> {
        std::size_t result = 0;
        unsigned    shift  = 0;
        for (int i = 0; i < 10; ++i) {
            auto byte = readU8();
            if (!byte) {
                return Unexpected(std::move(byte).error());
            }
            if (i == 9 && (*byte & 0x7Eu) != 0) {
                return BridgeUnexpected(BridgeErrorCode::WireCorrupted, "LEB128 varint overflow in CloverWire stream");
            }
            result |= static_cast<std::size_t>(*byte & 0x7Fu) << shift;
            if ((*byte & 0x80u) == 0) {
                return result;
            }
            shift += 7u;
        }
        return BridgeUnexpected(BridgeErrorCode::WireCorrupted, "malformed LEB128 varint in CloverWire stream");
    }

    [[nodiscard]] auto readBytesSpan(const std::size_t len) -> Expected<std::span<const std::byte>> {
        if (remaining() < len) {
            return BridgeUnexpected(BridgeErrorCode::WireCorrupted,
                                    "CloverWire payload truncated (wanted " + std::to_string(len) + " bytes, have " +
                                            std::to_string(remaining()) + ")");
        }
        const auto slice = mBytes.subspan(mOffset, len);
        mOffset += len;
        return slice;
    }

    [[nodiscard]] auto readString() -> Expected<std::string> {
        auto len = readVarUint();
        if (!len) {
            return Unexpected(std::move(len).error());
        }
        auto span = readBytesSpan(*len);
        if (!span) {
            return Unexpected(std::move(span).error());
        }
        return std::string{reinterpret_cast<const char*>(span->data()), span->size()};
    }

    std::size_t depth{0};

private:
    [[nodiscard]] auto readU8Unchecked() noexcept -> std::uint8_t {
        return static_cast<std::uint8_t>(mBytes[mOffset++]);
    }

    std::span<const std::byte> mBytes;
    std::size_t                mOffset{0};
};

template <class T>
struct WireCodec;

namespace WireDetail {

    template <class T>
    [[nodiscard]] auto CanonicalWireSig() -> std::string;

    template <class T>
    inline constexpr bool kIsBulkNumericScalar =
            (std::integral<T> && !std::same_as<T, bool> &&
             (sizeof(T) == 1 || sizeof(T) == 2 || sizeof(T) == 4 || sizeof(T) == 8)) ||
            std::same_as<T, float> || std::same_as<T, double>;

    template <class T>
    [[nodiscard]] constexpr auto ScalarWireToken() noexcept -> std::string_view {
        if constexpr (std::same_as<T, bool>) {
            return "bool";
        } else if constexpr (std::same_as<T, float>) {
            return "f32";
        } else if constexpr (std::same_as<T, double>) {
            return "f64";
        } else if constexpr (std::integral<T> && std::is_signed_v<T>) {
            if constexpr (sizeof(T) == 1) {
                return "i8";
            } else if constexpr (sizeof(T) == 2) {
                return "i16";
            } else if constexpr (sizeof(T) == 4) {
                return "i32";
            } else {
                return "i64";
            }
        } else if constexpr (std::integral<T> && std::is_unsigned_v<T>) {
            if constexpr (sizeof(T) == 1) {
                return "u8";
            } else if constexpr (sizeof(T) == 2) {
                return "u16";
            } else if constexpr (sizeof(T) == 4) {
                return "u32";
            } else {
                return "u64";
            }
        } else if constexpr (std::same_as<T, std::byte>) {
            return "u8";
        } else {
            return "";
        }
    }

    template <class T>
    struct IsWireMap : std::false_type {};

    template <class V, class C, class A>
    struct IsWireMap<std::map<std::string, V, C, A>> : std::true_type {
        using ValueType = V;
    };

    template <class V, class H, class E, class A>
    struct IsWireMap<std::unordered_map<std::string, V, H, E, A>> : std::true_type {
        using ValueType = V;
    };

    template <class T>
    struct IsWireVector : std::false_type {};

    template <class U, class A>
        requires(!std::same_as<U, std::uint8_t>)
    struct IsWireVector<std::vector<U, A>> : std::true_type {
        using ElementType = U;
    };

    template <class T>
    struct IsWireStdArray : std::false_type {};

    template <class U, std::size_t N>
        requires(!std::same_as<U, std::uint8_t>)
    struct IsWireStdArray<std::array<U, N>> : std::true_type {
        using ElementType                 = U;
        static constexpr std::size_t kLen = N;
    };

    template <class T>
    struct IsWireTuple : std::false_type {};

    template <class A, class B>
    struct IsWireTuple<std::pair<A, B>> : std::true_type {
        using TupleType = std::tuple<A, B>;
    };

    template <class... Ts>
    struct IsWireTuple<std::tuple<Ts...>> : std::true_type {
        using TupleType = std::tuple<Ts...>;
    };

    template <class T>
    struct IsWireVariant : std::false_type {};

    template <class... Ts>
    struct IsWireVariant<std::variant<Ts...>> : std::true_type {};

} // namespace WireDetail

template <class T>
struct WireCodec;

namespace WireDetail {

    template <class T>
    concept HasCustomWireSig = requires {
        { WireCodec<T>::canonicalSig() } -> std::convertible_to<std::string>;
    };

    template <class T>
    [[nodiscard]] auto CanonicalWireSig() -> std::string {
        using Clean = std::remove_cvref_t<T>;
        if constexpr (std::is_void_v<Clean>) {
            return "void";
        } else if constexpr (!ScalarWireToken<Clean>().empty()) {
            return std::string(ScalarWireToken<Clean>());
        } else if constexpr (std::is_enum_v<Clean>) {
            return CanonicalWireSig<std::underlying_type_t<Clean>>();
        } else if constexpr (std::same_as<Clean, std::string> || std::same_as<Clean, std::string_view> ||
                             std::same_as<Clean, const char*>) {
            return "str";
        } else if constexpr (std::same_as<Clean, ByteBuffer> || std::same_as<Clean, ByteView> ||
                             std::same_as<Clean, std::vector<std::uint8_t>> ||
                             std::same_as<Clean, std::span<const std::uint8_t>>) {
            return "bytes";
        } else if constexpr (Detail::IsTypedBuffer<Clean>::value) {
            using Elem = Detail::IsTypedBuffer<Clean>::Element;
            return "typed<" + std::string(ScalarWireToken<Elem>()) + ">";
        } else if constexpr (Detail::IsTypedView<Clean>::value) {
            using Elem = Detail::IsTypedView<Clean>::Element;
            return "typed<" + std::string(ScalarWireToken<Elem>()) + ">";
        } else if constexpr (Detail::IsOptional<Clean>::value) {
            return "opt<" + CanonicalWireSig<typename Clean::value_type>() + ">";
        } else if constexpr (IsWireVector<Clean>::value) {
            return "vec<" + CanonicalWireSig<typename IsWireVector<Clean>::ElementType>() + ">";
        } else if constexpr (IsWireStdArray<Clean>::value) {
            return "arr<" + CanonicalWireSig<typename IsWireStdArray<Clean>::ElementType>() + "," +
                   std::to_string(IsWireStdArray<Clean>::kLen) + ">";
        } else if constexpr (IsWireMap<Clean>::value) {
            return "map<str," + CanonicalWireSig<typename IsWireMap<Clean>::ValueType>() + ">";
        } else if constexpr (IsWireTuple<Clean>::value) {
            using Tup       = IsWireTuple<Clean>::TupleType;
            std::string out = "tup<";
            [&]<std::size_t... Is>(std::index_sequence<Is...>) {
                (
                        [&] {
                            if constexpr (Is > 0) {
                                out += ',';
                            }
                            out += CanonicalWireSig<std::tuple_element_t<Is, Tup>>();
                        }(),
                        ...);
            }(std::make_index_sequence<std::tuple_size_v<Tup>>{});
            out += '>';
            return out;
        } else if constexpr (IsWireVariant<Clean>::value) {
            std::string out = "var<";
            [&]<std::size_t... Is>(std::index_sequence<Is...>) {
                (
                        [&] {
                            if constexpr (Is > 0) {
                                out += ',';
                            }
                            out += CanonicalWireSig<std::variant_alternative_t<Is, Clean>>();
                        }(),
                        ...);
            }(std::make_index_sequence<std::variant_size_v<Clean>>{});
            out += '>';
            return out;
        } else if constexpr (HasCustomWireSig<Clean>) {
            return std::string(WireCodec<Clean>::canonicalSig());
        } else if constexpr (ReflectedAggregate<Clean>) {
            std::string out = "struct{";
            [&]<std::size_t... Is>(std::index_sequence<Is...>) {
                (
                        [&] {
                            if constexpr (!isAggregateFieldTransient<Clean, Is>) {
                                using FT = AggregateFieldType<Clean, Is>;
                                out += aggregateFieldName<Clean, Is>;
                                out += ':';
                                out += CanonicalWireSig<FT>();
                                out += ';';
                            }
                        }(),
                        ...);
            }(std::make_index_sequence<aggregateArity<Clean>>{});
            out += '}';
            return out;
        } else {
            return "unsupported<" + std::string(qualifiedTypeNameOf<Clean>.view()) + ">";
        }
    }

} // namespace WireDetail

template <class T>
[[nodiscard]] auto WireCanonicalSignatureOf() -> const std::string& {
    static const std::string sig = WireDetail::CanonicalWireSig<std::remove_cvref_t<T>>();
    return sig;
}

template <class T>
[[nodiscard]] auto WireSchemaHashOf() -> std::uint64_t {
    static const std::uint64_t h = Fnv1a64(WireCanonicalSignatureOf<T>());
    return h;
}

template <class T>
concept WireEncodable = requires(const std::remove_cvref_t<T>& v, WireWriter& w) {
    { WireCodec<std::remove_cvref_t<T>>::encode(w, v) } -> std::same_as<Expected<void>>;
};

template <class T>
concept WireDecodable = requires(WireReader& r) {
    { WireCodec<std::remove_cvref_t<T>>::decode(r) } -> std::same_as<Expected<std::remove_cvref_t<T>>>;
};

template <>
struct WireCodec<void> {
    static auto encode(WireWriter&) -> Expected<void> {
        return {};
    }

    static auto decode(WireReader&) -> Expected<void> {
        return {};
    }
};

template <>
struct WireCodec<bool> {
    static auto encode(WireWriter& w, const bool v) -> Expected<void> {
        w.writeU8(v ? 1u : 0u);
        return {};
    }

    static auto decode(WireReader& r) -> Expected<bool> {
        auto b = r.readU8();
        if (!b) {
            return Unexpected(std::move(b).error());
        }
        return *b != 0u;
    }
};

template <class Num>
    requires WireDetail::kIsBulkNumericScalar<Num>
struct WireCodec<Num> {
    using FixedType = std::conditional_t<
            std::floating_point<Num>,
            Num,
            std::conditional_t<
                    sizeof(Num) == 1,
                    std::conditional_t<std::is_signed_v<Num>, std::int8_t, std::uint8_t>,
                    std::conditional_t<
                            sizeof(Num) == 2,
                            std::conditional_t<std::is_signed_v<Num>, std::int16_t, std::uint16_t>,
                            std::conditional_t<
                                    sizeof(Num) == 4,
                                    std::conditional_t<std::is_signed_v<Num>, std::int32_t, std::uint32_t>,
                                    std::conditional_t<std::is_signed_v<Num>, std::int64_t, std::uint64_t>>>>>;

    static auto encode(WireWriter& w, const Num v) -> Expected<void> {
        const auto fixed = static_cast<FixedType>(v);
        w.writePod(fixed);
        return {};
    }

    static auto decode(WireReader& r) -> Expected<Num> {
        auto fixed = r.readPod<FixedType>();
        if (!fixed) {
            return Unexpected(std::move(fixed).error());
        }
        return static_cast<Num>(*fixed);
    }
};

template <class E>
    requires std::is_enum_v<E>
struct WireCodec<E> {
    using U = std::underlying_type_t<E>;

    static auto encode(WireWriter& w, const E v) -> Expected<void> {
        return WireCodec<U>::encode(w, static_cast<U>(v));
    }

    static auto decode(WireReader& r) -> Expected<E> {
        auto u = WireCodec<U>::decode(r);
        if (!u) {
            return Unexpected(std::move(u).error());
        }
        return static_cast<E>(*u);
    }
};

template <>
struct WireCodec<std::string> {
    static auto encode(WireWriter& w, const std::string& v) -> Expected<void> {
        w.writeString(v);
        return {};
    }

    static auto decode(WireReader& r) -> Expected<std::string> {
        return r.readString();
    }
};

template <>
struct WireCodec<std::string_view> {
    static auto encode(WireWriter& w, const std::string_view v) -> Expected<void> {
        w.writeString(v);
        return {};
    }
};

template <>
struct WireCodec<ByteBuffer> {
    static auto encode(WireWriter& w, const ByteBuffer& v) -> Expected<void> {
        if (!v.alive()) {
            return BridgeUnexpected(BridgeErrorCode::BufferDetached, "buffer has been detached or revoked");
        }
        const auto s = v.span();
        w.writeVarUint(s.size());
        w.writeBytes(s.data(), s.size());
        return {};
    }

    static auto decode(WireReader& r) -> Expected<ByteBuffer> {
        auto len = r.readVarUint();
        if (!len) {
            return Unexpected(std::move(len).error());
        }
        auto s = r.readBytesSpan(*len);
        if (!s) {
            return Unexpected(std::move(s).error());
        }
        return ByteBuffer::copyOf(*s);
    }
};

template <>
struct WireCodec<ByteView> {
    static auto encode(WireWriter& w, const ByteView& v) -> Expected<void> {
        auto s = v.span();
        if (!s) {
            return Unexpected(std::move(s).error());
        }
        w.writeVarUint(s->size());
        w.writeBytes(s->data(), s->size());
        return {};
    }
};

template <>
struct WireCodec<std::vector<std::uint8_t>> {
    static auto encode(WireWriter& w, const std::vector<std::uint8_t>& v) -> Expected<void> {
        w.writeVarUint(v.size());
        w.writeBytes(v.data(), v.size());
        return {};
    }

    static auto decode(WireReader& r) -> Expected<std::vector<std::uint8_t>> {
        auto len = r.readVarUint();
        if (!len) {
            return Unexpected(std::move(len).error());
        }
        auto s = r.readBytesSpan(*len);
        if (!s) {
            return Unexpected(std::move(s).error());
        }
        const auto* p = reinterpret_cast<const std::uint8_t*>(s->data());
        return std::vector<std::uint8_t>{p, p + s->size()};
    }
};

template <TypedScalarElement T>
struct WireCodec<TypedBuffer<T>> {
    using Elem = std::remove_cv_t<T>;

    static auto encode(WireWriter& w, const TypedBuffer<T>& v) -> Expected<void> {
        if (!v.alive()) {
            return BridgeUnexpected(BridgeErrorCode::BufferDetached, "buffer has been detached or revoked");
        }
        w.writeVarUint(v.size());
        w.writeBytes(v.data(), v.byteLength());
        return {};
    }

    static auto decode(WireReader& r) -> Expected<TypedBuffer<T>> {
        auto count = r.readVarUint();
        if (!count) {
            return Unexpected(std::move(count).error());
        }
        if (*count > WireReader::kMaxContainer || *count > r.remaining() / sizeof(Elem)) {
            return BridgeUnexpected(BridgeErrorCode::WireCorrupted, "TypedBuffer count exceeds frame or safety limit");
        }
        const std::size_t byteLen = *count * sizeof(Elem);
        auto              s       = r.readBytesSpan(byteLen);
        if (!s) {
            return Unexpected(std::move(s).error());
        }
        auto buf = ByteBuffer::copyOf(*s);
        return TypedBuffer<T>::fromBytes(std::move(buf));
    }
};

template <TypedScalarElement T>
struct WireCodec<TypedView<T>> {
    static auto encode(WireWriter& w, const TypedView<T>& v) -> Expected<void> {
        auto s = v.span();
        if (!s) {
            return Unexpected(std::move(s).error());
        }
        w.writeVarUint(s->size());
        w.writeBytes(s->data(), s->size_bytes());
        return {};
    }
};

template <class T>
struct WireCodec<std::optional<T>> {
    static auto encode(WireWriter& w, const std::optional<T>& v) -> Expected<void> {
        if (!v.has_value()) {
            w.writeU8(0u);
            return {};
        }
        w.writeU8(1u);
        return WireCodec<T>::encode(w, *v);
    }

    static auto decode(WireReader& r) -> Expected<std::optional<T>> {
        auto present = r.readU8();
        if (!present) {
            return Unexpected(std::move(present).error());
        }
        if (*present == 0u) {
            return std::optional<T>{std::nullopt};
        }
        auto val = WireCodec<T>::decode(r);
        if (!val) {
            return Unexpected(std::move(val).error());
        }
        return std::optional<T>{std::move(*val)};
    }
};

template <class T>
    requires(!std::same_as<T, std::uint8_t>)
struct WireCodec<std::vector<T>> {
    static auto encode(WireWriter& w, const std::vector<T>& v) -> Expected<void> {
        w.writeVarUint(v.size());
        if constexpr (WireDetail::kIsBulkNumericScalar<T>) {
            w.writeBytes(v.data(), v.size() * sizeof(T));
            return {};
        } else {
            for (std::size_t i = 0; i < v.size(); ++i) {
                if (auto res = WireCodec<T>::encode(w, v[i]); !res) {
                    return Unexpected(PrependErrorPath(std::move(res).error(), "[" + std::to_string(i) + "]"));
                }
            }
            return {};
        }
    }

    static auto decode(WireReader& r) -> Expected<std::vector<T>> {
        if (r.depth >= WireReader::kMaxDepth) {
            return BridgeUnexpected(BridgeErrorCode::DepthExceeded, "CloverWire nesting depth exceeded");
        }
        auto count = r.readVarUint();
        if (!count) {
            return Unexpected(std::move(count).error());
        }
        if (*count > WireReader::kMaxContainer) {
            return BridgeUnexpected(BridgeErrorCode::WireCorrupted, "CloverWire vector length exceeds safety limit");
        }
        if constexpr (WireDetail::kIsBulkNumericScalar<T>) {
            if (*count > r.remaining() / sizeof(T)) {
                return BridgeUnexpected(BridgeErrorCode::WireCorrupted, "CloverWire vector payload truncated");
            }
            const std::size_t byteLen = *count * sizeof(T);
            auto              span    = r.readBytesSpan(byteLen);
            if (!span) {
                return Unexpected(std::move(span).error());
            }
            std::vector<T> out(*count);
            if (!out.empty()) {
                std::memcpy(out.data(), span->data(), byteLen);
            }
            return out;
        } else {
            // Cap initial reservation against remaining frame bytes to prevent OOM DoS on truncated frames!
            if (*count > r.remaining()) {
                return BridgeUnexpected(BridgeErrorCode::WireCorrupted,
                                        "CloverWire vector count exceeds remaining frame bytes");
            }
            ++r.depth;
            std::vector<T> out;
            out.reserve(std::min<std::size_t>({*count, r.remaining(), static_cast<unsigned long long>(4096u)}));
            for (std::size_t i = 0; i < *count; ++i) {
                auto elem = WireCodec<T>::decode(r);
                if (!elem) {
                    --r.depth;
                    return Unexpected(PrependErrorPath(std::move(elem).error(), "[" + std::to_string(i) + "]"));
                }
                out.push_back(std::move(*elem));
            }
            --r.depth;
            return out;
        }
    }
};

template <class T, std::size_t N>
    requires(!std::same_as<T, std::uint8_t>)
struct WireCodec<std::array<T, N>> {
    static auto encode(WireWriter& w, const std::array<T, N>& v) -> Expected<void> {
        if constexpr (WireDetail::kIsBulkNumericScalar<T>) {
            w.writeBytes(v.data(), N * sizeof(T));
            return {};
        } else {
            for (std::size_t i = 0; i < N; ++i) {
                if (auto res = WireCodec<T>::encode(w, v[i]); !res) {
                    return Unexpected(PrependErrorPath(std::move(res).error(), "[" + std::to_string(i) + "]"));
                }
            }
            return {};
        }
    }

    static auto decode(WireReader& r) -> Expected<std::array<T, N>> {
        std::array<T, N> out{};
        if constexpr (WireDetail::kIsBulkNumericScalar<T>) {
            auto span = r.readBytesSpan(N * sizeof(T));
            if (!span) {
                return Unexpected(std::move(span).error());
            }
            if constexpr (N > 0) {
                std::memcpy(out.data(), span->data(), N * sizeof(T));
            }
            return out;
        } else {
            for (std::size_t i = 0; i < N; ++i) {
                auto elem = WireCodec<T>::decode(r);
                if (!elem) {
                    return Unexpected(PrependErrorPath(std::move(elem).error(), "[" + std::to_string(i) + "]"));
                }
                out[i] = std::move(*elem);
            }
            return out;
        }
    }
};

template <class MapT>
    requires WireDetail::IsWireMap<MapT>::value
struct WireCodec<MapT> {
    using V = WireDetail::IsWireMap<MapT>::ValueType;

    static auto encode(WireWriter& w, const MapT& m) -> Expected<void> {
        w.writeVarUint(m.size());
        for (const auto& [k, v]: m) {
            w.writeString(k);
            if (auto res = WireCodec<V>::encode(w, v); !res) {
                return Unexpected(PrependErrorPath(std::move(res).error(), "." + k));
            }
        }
        return {};
    }

    static auto decode(WireReader& r) -> Expected<MapT> {
        if (r.depth >= WireReader::kMaxDepth) {
            return BridgeUnexpected(BridgeErrorCode::DepthExceeded, "CloverWire nesting depth exceeded");
        }
        auto count = r.readVarUint();
        if (!count) {
            return Unexpected(std::move(count).error());
        }
        if (*count > WireReader::kMaxContainer || *count > r.remaining()) {
            return BridgeUnexpected(BridgeErrorCode::WireCorrupted,
                                    "CloverWire map size exceeds frame or safety limit");
        }
        ++r.depth;
        MapT out;
        for (std::size_t i = 0; i < *count; ++i) {
            auto k = r.readString();
            if (!k) {
                --r.depth;
                return Unexpected(std::move(k).error());
            }
            auto v = WireCodec<V>::decode(r);
            if (!v) {
                --r.depth;
                return Unexpected(PrependErrorPath(std::move(v).error(), "." + *k));
            }
            out.emplace(std::move(*k), std::move(*v));
        }
        --r.depth;
        return out;
    }
};

template <class A, class B>
struct WireCodec<std::pair<A, B>> {
    static auto encode(WireWriter& w, const std::pair<A, B>& v) -> Expected<void> {
        if (auto r0 = WireCodec<A>::encode(w, v.first); !r0) {
            return Unexpected(PrependErrorPath(std::move(r0).error(), "[0]"));
        }
        if (auto r1 = WireCodec<B>::encode(w, v.second); !r1) {
            return Unexpected(PrependErrorPath(std::move(r1).error(), "[1]"));
        }
        return {};
    }

    static auto decode(WireReader& r) -> Expected<std::pair<A, B>> {
        auto v0 = WireCodec<A>::decode(r);
        if (!v0) {
            return Unexpected(PrependErrorPath(std::move(v0).error(), "[0]"));
        }
        auto v1 = WireCodec<B>::decode(r);
        if (!v1) {
            return Unexpected(PrependErrorPath(std::move(v1).error(), "[1]"));
        }
        return std::pair<A, B>{std::move(*v0), std::move(*v1)};
    }
};

template <class... Ts>
struct WireCodec<std::tuple<Ts...>> {
    static auto encode(WireWriter& w, const std::tuple<Ts...>& v) -> Expected<void> {
        std::optional<Error> err;
        [&]<std::size_t... Is>(std::index_sequence<Is...>) {
            (
                    [&] {
                        if (err) {
                            return;
                        }
                        using Elem = std::remove_cvref_t<std::tuple_element_t<Is, std::tuple<Ts...>>>;
                        if (auto res = WireCodec<Elem>::encode(w, std::get<Is>(v)); !res) {
                            err = PrependErrorPath(std::move(res).error(), "[" + std::to_string(Is) + "]");
                        }
                    }(),
                    ...);
        }(std::index_sequence_for<Ts...>{});
        if (err) {
            return Unexpected(*err);
        }
        return {};
    }

    static auto decode(WireReader& r) -> Expected<std::tuple<Ts...>> {
        std::tuple<std::remove_cvref_t<Ts>...> out{};
        std::optional<Error>                   err;
        [&]<std::size_t... Is>(std::index_sequence<Is...>) {
            (
                    [&] {
                        if (err) {
                            return;
                        }
                        using Elem = std::remove_cvref_t<std::tuple_element_t<Is, std::tuple<Ts...>>>;
                        auto res   = WireCodec<Elem>::decode(r);
                        if (!res) {
                            err = PrependErrorPath(std::move(res).error(), "[" + std::to_string(Is) + "]");
                            return;
                        }
                        std::get<Is>(out) = std::move(*res);
                    }(),
                    ...);
        }(std::index_sequence_for<Ts...>{});
        if (err) {
            return Unexpected(*err);
        }
        return out;
    }
};

template <class... Ts>
struct WireCodec<std::variant<Ts...>> {
    static auto encode(WireWriter& w, const std::variant<Ts...>& v) -> Expected<void> {
        w.writeVarUint(v.index());
        return std::visit(
                [&]<class Alt>(const Alt& alt) -> Expected<void> {
                    return WireCodec<std::remove_cvref_t<Alt>>::encode(w, alt);
                },
                v);
    }

    static auto decode(WireReader& r) -> Expected<std::variant<Ts...>> {
        auto idx = r.readVarUint();
        if (!idx) {
            return Unexpected(std::move(idx).error());
        }
        if (*idx >= sizeof...(Ts)) {
            return BridgeUnexpected(BridgeErrorCode::WireCorrupted,
                                    "variant index " + std::to_string(*idx) + " out of bounds");
        }
        std::optional<Expected<std::variant<Ts...>>> result;
        [&]<std::size_t... Is>(std::index_sequence<Is...>) {
            (
                    [&] {
                        if (*idx == Is) {
                            using Alt = std::variant_alternative_t<Is, std::variant<Ts...>>;
                            auto v    = WireCodec<Alt>::decode(r);
                            if (!v) {
                                result.emplace(Unexpected(std::move(v).error()));
                            } else {
                                result.emplace(std::variant<Ts...>{std::in_place_index<Is>, std::move(*v)});
                            }
                        }
                    }(),
                    ...);
        }(std::index_sequence_for<Ts...>{});
        return std::move(*result);
    }
};

template <ReflectedAggregate T>
struct WireCodec<T> {
    static constexpr std::size_t kArity = aggregateArity<T>;

    static consteval auto countOptionals() noexcept -> std::size_t {
        std::size_t count = 0;
        [&]<std::size_t... Is>(std::index_sequence<Is...>) {
            ((count +=
              (!isAggregateFieldTransient<T, Is> && Detail::IsOptional<AggregateFieldType<T, Is>>::value) ? 1u : 0u),
             ...);
        }(std::make_index_sequence<kArity>{});
        return count;
    }

    static constexpr std::size_t kOptionalCount = countOptionals();
    static constexpr std::size_t kBitmaskBytes  = (kOptionalCount + 7u) / 8u;

    static auto encode(WireWriter& w, const T& v) -> Expected<void> {
        const auto refs = TieAggregate(v);
        if constexpr (kBitmaskBytes > 0) {
            std::array<std::uint8_t, kBitmaskBytes> mask{};
            std::size_t                             optIdx = 0;
            [&]<std::size_t... Is>(std::index_sequence<Is...>) {
                (
                        [&] {
                            if constexpr (!isAggregateFieldTransient<T, Is>) {
                                using FT = std::remove_cvref_t<decltype(std::get<Is>(refs))>;
                                if constexpr (Detail::IsOptional<FT>::value) {
                                    if (std::get<Is>(refs).has_value()) {
                                        mask[optIdx / 8u] |= static_cast<std::uint8_t>(1u << (optIdx % 8u));
                                    }
                                    ++optIdx;
                                }
                            }
                        }(),
                        ...);
            }(std::make_index_sequence<kArity>{});
            w.writeBytes(mask.data(), mask.size());
        }

        std::optional<Error> err;
        [&]<std::size_t... Is>(std::index_sequence<Is...>) {
            (
                    [&] {
                        if constexpr (!isAggregateFieldTransient<T, Is>) {
                            if (err) {
                                return;
                            }
                            using FT                  = std::remove_cvref_t<decltype(std::get<Is>(refs))>;
                            constexpr auto kFieldName = aggregateFieldName<T, Is>;
                            if constexpr (Detail::IsOptional<FT>::value) {
                                if (!std::get<Is>(refs).has_value()) {
                                    return;
                                }
                                using Inner = FT::value_type;
                                if (auto res = WireCodec<Inner>::encode(w, *std::get<Is>(refs)); !res) {
                                    err = PrependErrorPath(std::move(res).error(), "." + std::string(kFieldName));
                                }
                            } else {
                                if (auto res = WireCodec<FT>::encode(w, std::get<Is>(refs)); !res) {
                                    err = PrependErrorPath(std::move(res).error(), "." + std::string(kFieldName));
                                }
                            }
                        }
                    }(),
                    ...);
        }(std::make_index_sequence<kArity>{});

        if (err) {
            return Unexpected(*err);
        }
        return {};
    }

    static auto decode(WireReader& r) -> Expected<T>
        requires std::default_initializable<T>
    {
        if (r.depth >= WireReader::kMaxDepth) {
            return BridgeUnexpected(BridgeErrorCode::DepthExceeded, "CloverWire nesting depth exceeded");
        }
        std::array<std::uint8_t, (kBitmaskBytes > 0 ? kBitmaskBytes : 1)> mask{};
        if constexpr (kBitmaskBytes > 0) {
            auto maskSpan = r.readBytesSpan(kBitmaskBytes);
            if (!maskSpan) {
                return Unexpected(std::move(maskSpan).error());
            }
            std::memcpy(mask.data(), maskSpan->data(), kBitmaskBytes);
        }

        ++r.depth;
        T                    out{};
        auto                 refs   = TieAggregate(out);
        std::size_t          optIdx = 0;
        std::optional<Error> err;
        [&]<std::size_t... Is>(std::index_sequence<Is...>) {
            (
                    [&] {
                        if constexpr (!isAggregateFieldTransient<T, Is>) {
                            using FT                  = std::remove_cvref_t<decltype(std::get<Is>(refs))>;
                            constexpr auto kFieldName = aggregateFieldName<T, Is>;
                            if constexpr (Detail::IsOptional<FT>::value) {
                                const bool present = (mask[optIdx / 8u] & (1u << (optIdx % 8u))) != 0u;
                                ++optIdx;
                                if (err) {
                                    return;
                                }
                                if (!present) {
                                    std::get<Is>(refs) = std::nullopt;
                                    return;
                                }
                                using Inner = FT::value_type;
                                auto res    = WireCodec<Inner>::decode(r);
                                if (!res) {
                                    err = PrependErrorPath(std::move(res).error(), "." + std::string(kFieldName));
                                    return;
                                }
                                std::get<Is>(refs) = std::move(*res);
                            } else {
                                if (err) {
                                    return;
                                }
                                auto res = WireCodec<FT>::decode(r);
                                if (!res) {
                                    err = PrependErrorPath(std::move(res).error(), "." + std::string(kFieldName));
                                    return;
                                }
                                std::get<Is>(refs) = std::move(*res);
                            }
                        }
                    }(),
                    ...);
        }(std::make_index_sequence<kArity>{});
        --r.depth;

        if (err) {
            return Unexpected(*err);
        }
        return out;
    }
};

template <class T>
    requires(!std::is_void_v<T> && WireEncodable<T>)
[[nodiscard]] auto EncodeWire(const T& value) -> Expected<ByteBuffer> {
    WireWriter w{128};
    w.writeHeader(static_cast<std::uint8_t>(WireFrameFlags::None), WireSchemaHashOf<T>());
    if (auto res = WireCodec<std::remove_cvref_t<T>>::encode(w, value); !res) {
        return Unexpected(std::move(res).error());
    }
    return w.finishBuffer();
}

[[nodiscard]] inline auto EncodeWireVoid() -> ByteBuffer {
    WireWriter w{kWireHeaderBytes};
    w.writeHeader(static_cast<std::uint8_t>(WireFrameFlags::None), WireSchemaHashOf<void>());
    return w.finishBuffer();
}

[[nodiscard]] inline auto EncodeWireError(const Error& err) -> ByteBuffer {
    WireWriter w{64 + err.message.size()};
    w.writeHeader(static_cast<std::uint8_t>(WireFrameFlags::ErrorFrame), 0);
    w.writePod(err.code);
    w.writeU8(static_cast<std::uint8_t>(err.category));
    w.writeString(err.message);
    return w.finishBuffer();
}

[[nodiscard]] inline auto DecodeWireErrorPayload(WireReader& r) -> Error {
    const auto code     = r.readPod<std::int32_t>().value_or(static_cast<std::int32_t>(CommonErrorCode::Unknown));
    const auto category = static_cast<ErrorCategory>(r.readU8().value_or(0));
    const auto msg      = r.readString().value_or("CloverWire error");
    return MakeError(category, msg, code);
}

template <class T>
    requires(std::is_void_v<T> || WireDecodable<T>)
[[nodiscard]] auto DecodeWire(const std::span<const std::byte> frame) -> Expected<std::remove_cvref_t<T>> {
    WireReader r{frame};
    auto       hdr = r.readHeader();
    if (!hdr) {
        return Unexpected(std::move(hdr).error());
    }
    if ((hdr->flags & static_cast<std::uint8_t>(WireFrameFlags::ErrorFrame)) != 0u) {
        return Unexpected(DecodeWireErrorPayload(r));
    }
    if (const std::uint64_t expectedHash = WireSchemaHashOf<T>();
        hdr->schemaHash != 0 && hdr->schemaHash != expectedHash) {
        return BridgeUnexpected(BridgeErrorCode::SchemaMismatch,
                                "CloverWire schema hash mismatch for '" + std::string(shortTypeNameOf<T>.view()) + "'");
    }
    if constexpr (std::is_void_v<T>) {
        return {};
    } else {
        return WireCodec<std::remove_cvref_t<T>>::decode(r);
    }
}

template <class... Args>
    requires(WireEncodable<Args> && ...)
[[nodiscard]] auto EncodeWireArgs(const Args&... args) -> Expected<ByteBuffer> {
    using Tup = std::tuple<std::remove_cvref_t<Args>...>;
    WireWriter w{128};
    w.writeHeader(static_cast<std::uint8_t>(WireFrameFlags::TupleArgs), WireSchemaHashOf<Tup>());
    std::optional<Error> err;
    std::size_t          idx = 0;
    (
            [&] {
                if (err) {
                    return;
                }
                if (auto res = WireCodec<std::remove_cvref_t<Args>>::encode(w, args); !res) {
                    err = PrependErrorPath(std::move(res).error(), "arg[" + std::to_string(idx) + "]");
                }
                ++idx;
            }(),
            ...);
    if (err) {
        return Unexpected(*err);
    }
    return w.finishBuffer();
}

namespace WireDetail {
    template <class Tup>
    struct DecayTupleElements;

    template <class... Ts>
    struct DecayTupleElements<std::tuple<Ts...>> {
        using Type = std::tuple<std::remove_cvref_t<Ts>...>;
    };
} // namespace WireDetail

template <class ArgsTuple>
[[nodiscard]] auto DecodeWireArgs(const std::span<const std::byte> frame)
        -> Expected<typename WireDetail::DecayTupleElements<ArgsTuple>::Type> {
    using ValueTuple = WireDetail::DecayTupleElements<ArgsTuple>::Type;
    if constexpr (std::tuple_size_v<ValueTuple> == 0) {
        if (frame.empty()) {
            return ValueTuple{};
        }
        WireReader r{frame};
        auto       hdr = r.readHeader();
        if (!hdr) {
            return Unexpected(std::move(hdr).error());
        }
        if ((hdr->flags & static_cast<std::uint8_t>(WireFrameFlags::ErrorFrame)) != 0u) {
            return Unexpected(DecodeWireErrorPayload(r));
        }
        return ValueTuple{};
    } else {
        WireReader r{frame};
        auto       hdr = r.readHeader();
        if (!hdr) {
            return Unexpected(std::move(hdr).error());
        }
        if ((hdr->flags & static_cast<std::uint8_t>(WireFrameFlags::ErrorFrame)) != 0u) {
            return Unexpected(DecodeWireErrorPayload(r));
        }
        if (const std::uint64_t expectedHash = WireSchemaHashOf<ValueTuple>();
            hdr->schemaHash != 0 && hdr->schemaHash != expectedHash) {
            return BridgeUnexpected(BridgeErrorCode::SchemaMismatch, "CloverWire argument tuple schema hash mismatch");
        }
        return WireCodec<ValueTuple>::decode(r);
    }
}

} // namespace CloverNT::Reflect
