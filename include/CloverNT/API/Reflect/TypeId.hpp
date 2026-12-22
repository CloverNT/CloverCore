#pragma once

#include <CloverNT/API/Utils/FixedString.hpp>

#include <array>
#include <compare>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>
#include <type_traits>

namespace CloverNT::Reflect {

using Utils::FixedString;
using Utils::Fnv1a64;

struct TypeId {
    std::uint64_t hash{};
    std::uint32_t size{};
    std::uint32_t alignment{};

    constexpr auto operator<=>(const TypeId&) const noexcept = default;

    [[nodiscard]] constexpr explicit operator bool() const noexcept {
        return hash != 0;
    }
};

namespace Detail {

    template <class T>
    [[nodiscard]] consteval auto RawTypeSig() noexcept -> std::string_view {
#if defined(__clang__) || defined(__GNUC__)
        return __PRETTY_FUNCTION__;
#elif defined(_MSC_VER)
        return __FUNCSIG__;
#else
    #error "CloverNT::Reflect: unsupported compiler"
#endif
    }

    template <auto V>
    [[nodiscard]] consteval auto RawValueSig() noexcept -> std::string_view {
#if defined(__clang__) || defined(__GNUC__)
        return __PRETTY_FUNCTION__;
#elif defined(_MSC_VER)
        return __FUNCSIG__;
#else
    #error "CloverNT::Reflect: unsupported compiler"
#endif
    }

    [[nodiscard]] consteval auto ExtractBetween(const std::string_view sig,
                                                const std::string_view openMarker,
                                                const std::string_view closeMarker) noexcept -> std::string_view {
        const std::size_t open = sig.find(openMarker);
        if (open == std::string_view::npos) {
            return {};
        }
        const auto        rest  = sig.substr(open + openMarker.size());
        const std::size_t close = rest.rfind(closeMarker);
        if (close == std::string_view::npos) {
            return {};
        }
        return rest.substr(0, close);
    }

    [[nodiscard]] consteval auto ExtractGccPayload(const std::string_view sig,
                                                   const std::string_view openMarker) noexcept -> std::string_view {
        const std::size_t open = sig.find(openMarker);
        if (open == std::string_view::npos) {
            return {};
        }
        const auto rest  = sig.substr(open + openMarker.size());
        int        depth = 0;
        for (std::size_t i = 0; i < rest.size(); ++i) {
            if (const char ch = rest[i]; ch == '<' || ch == '(' || ch == '[' || ch == '{') {
                ++depth;
            } else if (ch == '>' || ch == ')' || ch == ']' || ch == '}') {
                if (depth == 0) {
                    return ch == ']' ? rest.substr(0, i) : std::string_view{};
                }
                --depth;
            } else if (ch == ';' && depth == 0) {
                return rest.substr(0, i);
            }
        }
        return {};
    }

    template <class T>
    [[nodiscard]] consteval auto TypePayload() noexcept -> std::string_view {
#if defined(__clang__)
        return ExtractBetween(RawTypeSig<T>(), "[T = ", "]");
#elif defined(__GNUC__)
        return ExtractGccPayload(RawTypeSig<T>(), "[with T = ");
#else
        return ExtractBetween(RawTypeSig<T>(), "RawTypeSig<", ">(void)");
#endif
    }

    template <auto V>
    [[nodiscard]] consteval auto ValuePayload() noexcept -> std::string_view {
#if defined(__clang__)
        return ExtractBetween(RawValueSig<V>(), "[V = ", "]");
#elif defined(__GNUC__)
        const auto autoForm = ExtractGccPayload(RawValueSig<V>(), "[with auto V = ");
        return !autoForm.empty() ? autoForm : ExtractGccPayload(RawValueSig<V>(), "[with V = ");
#else
        return ExtractBetween(RawValueSig<V>(), "RawValueSig<", ">(void)");
#endif
    }

    [[nodiscard]] consteval bool IsIdentChar(const char ch) noexcept {
        return (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9') || ch == '_' ||
               ch == '$';
    }

    [[nodiscard]] consteval auto MatchBalancedAngleEnd(const std::string_view sv,
                                                       const std::size_t      openAnglePos) noexcept -> std::size_t {
        if (openAnglePos >= sv.size() || sv[openAnglePos] != '<') {
            return std::string_view::npos;
        }
        int depth = 0;
        for (std::size_t i = openAnglePos; i < sv.size(); ++i) {
            if (sv[i] == '<') {
                ++depth;
            } else if (sv[i] == '>') {
                if (--depth == 0) {
                    return i;
                }
            }
        }
        return std::string_view::npos;
    }

    template <std::size_t MaxCap>
    struct CanonicalBuf {
        std::array<char, MaxCap> chars{};
        std::size_t              len{};

        consteval void push(const char ch) noexcept {
            if (len < MaxCap) {
                chars[len++] = ch;
            }
        }

        consteval void append(const std::string_view sv) noexcept {
            for (const char ch: sv) {
                push(ch);
            }
        }

        [[nodiscard]] consteval auto view() const noexcept -> std::string_view {
            return {chars.data(), len};
        }
    };

    template <std::size_t Cap>
    [[nodiscard]] consteval auto CanonicalizeTypeString(const std::string_view raw) noexcept -> CanonicalBuf<Cap> {
        CanonicalBuf<Cap> pass1{};
        std::size_t       i = 0;
        while (i < raw.size()) {
            // Strip standard library inline ABI namespaces
            bool matchedInlineNs = false;
            for (const std::string_view ns:
                 {std::string_view{"::__Cr::"}, std::string_view{"::__1::"}, std::string_view{"::__cxx11::"}}) {
                if (raw.substr(i).starts_with(ns)) {
                    pass1.append("::");
                    i += ns.size();
                    matchedInlineNs = true;
                    break;
                }
            }
            if (matchedInlineNs) {
                continue;
            }

            const bool atIdentBoundary = i == 0 || !IsIdentChar(raw[i - 1]);
            if (atIdentBoundary) {
                bool strippedKw = false;
                for (const std::string_view kw: {std::string_view{"class "},
                                                 std::string_view{"struct "},
                                                 std::string_view{"enum "},
                                                 std::string_view{"union "}}) {
                    if (raw.substr(i).starts_with(kw)) {
                        i += kw.size();
                        strippedKw = true;
                        break;
                    }
                }
                if (strippedKw) {
                    continue;
                }
            }

            pass1.push(raw[i++]);
        }

        const std::string_view s1 = pass1.view();
        CanonicalBuf<Cap>      pass2{};
        std::size_t            j = 0;
        while (j < s1.size()) {
            if (s1.substr(j).starts_with("std::basic_string<char")) {
                const std::size_t openPos  = j + std::string_view{"std::basic_string"}.size();
                const std::size_t closePos = MatchBalancedAngleEnd(s1, openPos);
                if (closePos != std::string_view::npos &&
                    (closePos == openPos + 5 || s1[openPos + 5] == ',' || s1[openPos + 5] == ' ')) {
                    pass2.append("std::string");
                    j = closePos + 1;
                    continue;
                }
            }
            if (s1.substr(j).starts_with("std::basic_string_view<char")) {
                const std::size_t openPos  = j + std::string_view{"std::basic_string_view"}.size();
                const std::size_t closePos = MatchBalancedAngleEnd(s1, openPos);
                if (closePos != std::string_view::npos &&
                    (closePos == openPos + 5 || s1[openPos + 5] == ',' || s1[openPos + 5] == ' ')) {
                    pass2.append("std::string_view");
                    j = closePos + 1;
                    continue;
                }
            }

            const char ch = s1[j];
            if (ch == ' ' || ch == '\t') {
                while (j < s1.size() && (s1[j] == ' ' || s1[j] == '\t')) {
                    ++j;
                }
                const char prev = pass2.len > 0 ? pass2.chars[pass2.len - 1] : '\0';
                const char next = j < s1.size() ? s1[j] : '\0';
                if (IsIdentChar(prev) && IsIdentChar(next)) {
                    pass2.push(' ');
                }
                continue;
            }
            pass2.push(ch);
            ++j;
        }
        return pass2;
    }

    [[nodiscard]] consteval auto DropNamespaceScope(const std::string_view qualified) noexcept -> std::string_view {
        int depth = 0;
        for (std::size_t i = qualified.size(); i > 1; --i) {
            if (const char ch = qualified[i - 1]; ch == '>') {
                ++depth;
            } else if (ch == '<') {
                --depth;
            } else if (depth == 0 && ch == ':' && qualified[i - 2] == ':') {
                return qualified.substr(i);
            }
        }
        return qualified;
    }

    [[nodiscard]] consteval auto ParseMemberValueName(std::string_view payload) noexcept -> std::string_view {
        if (payload.find("<lambda") != std::string_view::npos) {
            return {};
        }
        for (;;) {
            while (!payload.empty() && (payload.back() == '}' || payload.back() == ' ' || payload.back() == '&')) {
                payload.remove_suffix(1);
            }
            bool strippedQualifier = false;
            for (const std::string_view suffix: {" noexcept", " const", " volatile"}) {
                if (payload.ends_with(suffix)) {
                    payload.remove_suffix(suffix.size());
                    strippedQualifier = true;
                    break;
                }
            }
            if (strippedQualifier) {
                continue;
            }
            if (!payload.empty() && payload.back() == ')') {
                int         depth = 0;
                std::size_t open  = std::string_view::npos;
                for (std::size_t i = payload.size(); i > 0; --i) {
                    if (payload[i - 1] == ')') {
                        ++depth;
                    } else if (payload[i - 1] == '(' && --depth == 0) {
                        open = i - 1;
                        break;
                    }
                }
                if (open != std::string_view::npos) {
                    if (open == 0) {
                        payload = payload.substr(1, payload.size() - 2);
                    } else {
                        payload = payload.substr(0, open);
                    }
                    continue;
                }
            }
            break;
        }
        std::size_t end = payload.size();
        while (end > 0 && !IsIdentChar(payload[end - 1])) {
            --end;
        }
        std::size_t start = end;
        while (start > 0 && IsIdentChar(payload[start - 1])) {
            --start;
        }
        return payload.substr(start, end - start);
    }

    template <class T>
    inline constexpr auto qualifiedTypeNameStorage = [] {
        constexpr std::string_view raw = TypePayload<T>();
        static_assert(!raw.empty(), "CloverNT::Reflect: failed to extract compile-time type name");
        constexpr auto canonical = CanonicalizeTypeString<raw.size() + 16>(raw);
        static_assert(canonical.len > 0, "CloverNT::Reflect: canonicalized type name is empty");
        return FixedString<canonical.len>::from(canonical.view());
    }();

    template <class T>
    inline constexpr auto shortTypeNameStorage = [] {
        constexpr std::string_view text = DropNamespaceScope(qualifiedTypeNameStorage<T>.view());
        return FixedString<text.size()>::from(text);
    }();

    template <auto V>
    inline constexpr auto memberNameStorage = [] {
        constexpr std::string_view text = ParseMemberValueName(ValuePayload<V>());
        static_assert(!text.empty(),
                      "CloverNT::Reflect: failed to infer member name; pass an explicit name literal first");
        return FixedString<text.size()>::from(text);
    }();

} // namespace Detail

template <class T>
inline constexpr auto qualifiedTypeNameOf = Detail::qualifiedTypeNameStorage<std::remove_cvref_t<T>>;

template <class T>
inline constexpr auto shortTypeNameOf = Detail::shortTypeNameStorage<std::remove_cvref_t<T>>;

template <auto V>
inline constexpr auto memberNameOf = Detail::memberNameStorage<V>;

template <class T>
[[nodiscard]] consteval auto MakeTypeId() noexcept -> TypeId {
    using Clean = std::remove_cvref_t<T>;
    if constexpr (std::is_void_v<Clean>) {
        return TypeId{.hash = Fnv1a64("void"), .size = 0, .alignment = 0};
    } else {
        return TypeId{
                .hash      = Fnv1a64(qualifiedTypeNameOf<Clean>.view()),
                .size      = static_cast<std::uint32_t>(sizeof(Clean)),
                .alignment = static_cast<std::uint32_t>(alignof(Clean)),
        };
    }
}

template <class T>
inline constexpr TypeId typeIdOf = MakeTypeId<T>();

enum class SchemaKind : std::uint8_t {
    Void = 0,
    Null,
    Bool,
    Int64,
    UInt64,
    Float64,
    String,
    Bytes,
    TypedBytes,
    Enum,
    Optional,
    Variant,
    Tuple,
    Array,
    Map,
    Aggregate,
    Class,
    BorrowedClass,
    RemoteObject,
    Callable,
    Async,
    Any,
};

struct TypeSchema;
struct ClassDescriptor;

struct EnumEntryDescriptor {
    std::string_view name;
    std::int64_t     value{};
};

struct FieldSchema {
    std::string_view  name;
    const TypeSchema* type{};
    bool              readonly{false};
    bool              optional{false};
    bool              transient{false};
    std::string_view  description{};
};

struct CallableSchema {
    const TypeSchema*                  returnType{};
    std::span<const TypeSchema* const> paramTypes{};
    std::size_t                        minArgs{};
};

struct TypeSchema {
    SchemaKind                           kind{SchemaKind::Any};
    std::string_view                     name{};
    TypeId                               typeId{};
    const TypeSchema*                    elementType{};
    const TypeSchema*                    valueType{};
    std::span<const TypeSchema* const>   itemTypes{};
    std::span<const FieldSchema>         fields{};
    std::span<const EnumEntryDescriptor> enumEntries{};
    const ClassDescriptor*               classDesc{};
    const CallableSchema*                callable{};
};

} // namespace CloverNT::Reflect
