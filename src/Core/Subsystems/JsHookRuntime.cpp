#include <CloverNT/Core/JsHook/V8RuntimeIntercept.hpp>
#include <CloverNT/Core/Subsystems/JsHookRuntime.hpp>
#include <CloverNT/Core/Utils/System.hpp>

#include <algorithm>
#include <atomic>
#include <bit>
#include <cstdint>
#include <cstring>
#include <format>
#include <mutex>
#include <ranges>
#include <span>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#if defined(__x86_64__) || defined(_M_X64)
    #include <immintrin.h>
#endif

namespace CloverNT::Core::Subsystems {

namespace {

    using Addr = v8::internal::Address;

#if defined(__x86_64__) || defined(_M_X64)
    [[nodiscard]]
    #if defined(__clang__) || defined(__GNUC__)
    __attribute__((target("avx2")))
    #endif
    bool SimdContainsU32Avx2(const std::uint32_t* data, const std::int32_t len, const std::uint32_t needle) noexcept {
        const __m256i vNeedle = _mm256_set1_epi32(static_cast<int>(needle));
        std::int32_t  i       = 0;
        for (; i + 8 <= len; i += 8) {
            if (const __m256i v = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(data + i));
                _mm256_movemask_epi8(_mm256_cmpeq_epi32(v, vNeedle)) != 0) {
                return true;
            }
        }
        const __m128i vNeedle128 = _mm256_castsi256_si128(vNeedle);
        if (i + 4 <= len) {
            if (const __m128i v = _mm_loadu_si128(reinterpret_cast<const __m128i*>(data + i));
                _mm_movemask_epi8(_mm_cmpeq_epi32(v, vNeedle128)) != 0) {
                return true;
            }
            i += 4;
        }
        for (; i < len; ++i) {
            if (data[i] == needle) {
                return true;
            }
        }
        return false;
    }

    [[nodiscard]] bool
    SimdContainsU32Sse2(const std::uint32_t* data, const std::int32_t len, const std::uint32_t needle) noexcept {
        const __m128i vNeedle = _mm_set1_epi32(static_cast<int>(needle));
        std::int32_t  i       = 0;
        for (; i + 4 <= len; i += 4) {
            if (const __m128i v = _mm_loadu_si128(reinterpret_cast<const __m128i*>(data + i));
                _mm_movemask_epi8(_mm_cmpeq_epi32(v, vNeedle)) != 0) {
                return true;
            }
        }
        for (; i < len; ++i) {
            if (data[i] == needle) {
                return true;
            }
        }
        return false;
    }

    [[nodiscard]]
    #if defined(__clang__) || defined(__GNUC__)
    __attribute__((target("avx2")))
    #endif
    bool SimdContainsU64Avx2(const std::uint64_t* data, const std::int32_t len, const std::uint64_t needle) noexcept {
        const __m256i vNeedle = _mm256_set1_epi64x(static_cast<long long>(needle));
        std::int32_t  i       = 0;
        for (; i + 4 <= len; i += 4) {
            if (const __m256i v = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(data + i));
                _mm256_movemask_epi8(_mm256_cmpeq_epi64(v, vNeedle)) != 0) {
                return true;
            }
        }
        for (; i < len; ++i) {
            if (data[i] == needle) {
                return true;
            }
        }
        return false;
    }
#endif

    [[nodiscard]] bool
    SimdContainsU32(const std::uint32_t* data, const std::int32_t len, const std::uint32_t needle) noexcept {
#if defined(__x86_64__) || defined(_M_X64)
        static const bool kAvx2 = JsHook::HasAvx2Support();
        return kAvx2 ? SimdContainsU32Avx2(data, len, needle) : SimdContainsU32Sse2(data, len, needle);
#else
        for (std::int32_t i = 0; i < len; ++i) {
            if (data[i] == needle) {
                return true;
            }
        }
        return false;
#endif
    }

    [[nodiscard]] bool
    SimdContainsU64(const std::uint64_t* data, const std::int32_t len, const std::uint64_t needle) noexcept {
#if defined(__x86_64__) || defined(_M_X64)
        static const bool kAvx2 = JsHook::HasAvx2Support();
        if (kAvx2) {
            return SimdContainsU64Avx2(data, len, needle);
        }
#endif
        for (std::int32_t i = 0; i < len; ++i) {
            if (data[i] == needle) {
                return true;
            }
        }
        return false;
    }

    [[nodiscard]] bool SimdContainsTagged(const JsHook::V8AbiLayout& abi,
                                          const void*                poolData,
                                          const std::int32_t         len,
                                          const Addr                 needle) noexcept {
        if (poolData == nullptr || len <= 0) {
            return false;
        }
        if (abi.pointerCompression) {
            return SimdContainsU32(
                    static_cast<const std::uint32_t*>(poolData), len, static_cast<std::uint32_t>(needle));
        }
        return SimdContainsU64(static_cast<const std::uint64_t*>(poolData), len, static_cast<std::uint64_t>(needle));
    }

    [[nodiscard]] bool IsCleanAsciiNeedle(const std::string_view s) noexcept {
        if (s.empty()) {
            return false;
        }
        for (const unsigned char c: s) {
            if (c < 0x20 || c > 0x7E || c == '\\' || c == '\'' || c == '"' || c == '`') {
                return false;
            }
        }
        return true;
    }

    [[nodiscard]] bool IsCleanUnicodeNeedle(const std::string_view s) noexcept {
        if (s.empty()) {
            return false;
        }
        bool hasNonAscii = false;
        for (const unsigned char c: s) {
            if (c < 0x20 || c == 0x7F || c == '\\' || c == '\'' || c == '"' || c == '`') {
                return false;
            }
            if (c >= 0x80) {
                hasNonAscii = true;
            }
        }
        return hasNonAscii;
    }

    [[nodiscard]] auto Utf8ToUtf16(const std::string_view s) -> std::u16string {
        std::u16string out;
        out.reserve(s.size());
        std::size_t i = 0;
        while (i < s.size()) {
            const auto b0 = static_cast<std::uint8_t>(s[i]);
            if (b0 < 0x80) {
                out.push_back(static_cast<char16_t>(b0));
                ++i;
            } else if ((b0 & 0xE0) == 0xC0 && i + 1 < s.size()) {
                const std::uint32_t cp = ((b0 & 0x1Fu) << 6) | (static_cast<std::uint8_t>(s[i + 1]) & 0x3Fu);
                out.push_back(static_cast<char16_t>(cp));
                i += 2;
            } else if ((b0 & 0xF0) == 0xE0 && i + 2 < s.size()) {
                const std::uint32_t cp = ((b0 & 0x0Fu) << 12) | ((static_cast<std::uint8_t>(s[i + 1]) & 0x3Fu) << 6) |
                                         (static_cast<std::uint8_t>(s[i + 2]) & 0x3Fu);
                out.push_back(static_cast<char16_t>(cp));
                i += 3;
            } else if ((b0 & 0xF8) == 0xF0 && i + 3 < s.size()) {
                std::uint32_t cp = ((b0 & 0x07u) << 18) | ((static_cast<std::uint8_t>(s[i + 1]) & 0x3Fu) << 12) |
                                   ((static_cast<std::uint8_t>(s[i + 2]) & 0x3Fu) << 6) |
                                   (static_cast<std::uint8_t>(s[i + 3]) & 0x3Fu);
                cp -= 0x10000u;
                out.push_back(static_cast<char16_t>(0xD800u + (cp >> 10)));
                out.push_back(static_cast<char16_t>(0xDC00u + (cp & 0x3FFu)));
                i += 4;
            } else {
                ++i;
            }
        }
        return out;
    }

#if defined(__x86_64__) || defined(_M_X64)
    [[nodiscard]]
    #if defined(__clang__) || defined(__GNUC__)
    __attribute__((target("avx2")))
    #endif
    auto FindAsciiOneByteAvx2(const std::uint8_t*    hay,
                              const std::size_t      start,
                              const std::size_t      end,
                              const std::string_view needle) noexcept -> std::size_t {
        const std::size_t nLen = needle.size();
        if (nLen == 0 || start + nLen > end) {
            return std::string_view::npos;
        }
        const auto        first  = static_cast<char>(needle[0]);
        const auto        last   = static_cast<char>(needle[nLen - 1]);
        const __m256i     vFirst = _mm256_set1_epi8(first);
        const __m256i     vLast  = _mm256_set1_epi8(last);
        const std::size_t lim    = end - nLen + 1;
        std::size_t       i      = start;
        for (; i + 32 <= lim; i += 32) {
            const __m256i blkFirst = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(hay + i));
            const __m256i blkLast  = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(hay + i + nLen - 1));
            auto          mask     = static_cast<std::uint32_t>(_mm256_movemask_epi8(
                    _mm256_and_si256(_mm256_cmpeq_epi8(blkFirst, vFirst), _mm256_cmpeq_epi8(blkLast, vLast))));
            while (mask != 0) {
                const auto bit = static_cast<std::size_t>(std::countr_zero(mask));
                mask &= mask - 1;
                if (nLen <= 2 || std::memcmp(hay + i + bit + 1, needle.data() + 1, nLen - 2) == 0) {
                    return i + bit;
                }
            }
        }
        for (; i < lim; ++i) {
            if (hay[i] == static_cast<std::uint8_t>(first) && hay[i + nLen - 1] == static_cast<std::uint8_t>(last) &&
                (nLen <= 2 || std::memcmp(hay + i + 1, needle.data() + 1, nLen - 2) == 0)) {
                return i;
            }
        }
        return std::string_view::npos;
    }

    [[nodiscard]]
    #if defined(__clang__) || defined(__GNUC__)
    __attribute__((target("avx2")))
    #endif
    auto FindU16TwoByteAvx2(const std::uint16_t* hay,
                            const std::size_t    start,
                            const std::size_t    end,
                            const std::uint16_t* needle,
                            const std::size_t    nLen) noexcept -> std::size_t {
        if (nLen == 0 || start + nLen > end) {
            return std::string_view::npos;
        }
        const std::uint16_t first  = needle[0];
        const std::uint16_t last   = needle[nLen - 1];
        const __m256i       vFirst = _mm256_set1_epi16(static_cast<short>(first));
        const __m256i       vLast  = _mm256_set1_epi16(static_cast<short>(last));
        const std::size_t   lim    = end - nLen + 1;
        std::size_t         i      = start;
        for (; i + 16 <= lim; i += 16) {
            const __m256i blkFirst = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(hay + i));
            const __m256i blkLast  = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(hay + i + nLen - 1));
            auto          mask     = static_cast<std::uint32_t>(_mm256_movemask_epi8(
                    _mm256_and_si256(_mm256_cmpeq_epi16(blkFirst, vFirst), _mm256_cmpeq_epi16(blkLast, vLast))));
            while (mask != 0) {
                const auto bit = static_cast<std::size_t>(std::countr_zero(mask)) >> 1;
                mask &= ~(3u << (bit * 2));
                if (nLen <= 2 || std::memcmp(hay + i + bit + 1, needle + 1, (nLen - 2) * sizeof(std::uint16_t)) == 0) {
                    return i + bit;
                }
            }
        }
        for (; i < lim; ++i) {
            if (hay[i] == first && hay[i + nLen - 1] == last &&
                (nLen <= 2 || std::memcmp(hay + i + 1, needle + 1, (nLen - 2) * sizeof(std::uint16_t)) == 0)) {
                return i;
            }
        }
        return std::string_view::npos;
    }
#endif

    [[nodiscard]] auto FindAsciiOneByte(const std::uint8_t*    hay,
                                        const std::size_t      start,
                                        const std::size_t      end,
                                        const std::string_view needle) noexcept -> std::size_t {
        if (needle.empty() || start + needle.size() > end) {
            return std::string_view::npos;
        }
#if defined(__x86_64__) || defined(_M_X64)
        static const bool kAvx2 = JsHook::HasAvx2Support();
        if (kAvx2) {
            return FindAsciiOneByteAvx2(hay, start, end, needle);
        }
#endif
        const std::string_view view(reinterpret_cast<const char*>(hay + start), end - start);
        const auto             pos = view.find(needle);
        return pos == std::string_view::npos ? pos : start + pos;
    }

    [[nodiscard]] auto FindU16TwoByte(const std::uint16_t* hay,
                                      const std::size_t    start,
                                      const std::size_t    end,
                                      const std::uint16_t* needle,
                                      const std::size_t    nLen) noexcept -> std::size_t {
        if (nLen == 0 || start + nLen > end) {
            return std::string_view::npos;
        }
#if defined(__x86_64__) || defined(_M_X64)
        static const bool kAvx2 = JsHook::HasAvx2Support();
        if (kAvx2) {
            return FindU16TwoByteAvx2(hay, start, end, needle, nLen);
        }
#endif
        const std::uint16_t first = needle[0];
        const std::uint16_t last  = needle[nLen - 1];
        const std::size_t   lim   = end - nLen + 1;
        for (std::size_t i = start; i < lim; ++i) {
            if (hay[i] == first && hay[i + nLen - 1] == last &&
                (nLen <= 2 || std::memcmp(hay + i + 1, needle + 1, (nLen - 2) * sizeof(std::uint16_t)) == 0)) {
                return i;
            }
        }
        return std::string_view::npos;
    }

    struct SourceView {
        JsHook::V8AbiLayout::StringViewSpan span{};
        std::vector<std::uint16_t>          ownedTwoByte;

        [[nodiscard]] bool load(v8::Isolate* isolate, const JsHook::V8AbiLayout& abi, const Addr scriptAddr) {
            span = {};
            ownedTwoByte.clear();
            const Addr srcObj = abi.readScriptSource(scriptAddr);
            if (srcObj == 0) {
                return false;
            }
            if (!abi.tryViewFlatString(isolate, srcObj, span)) {
                const v8::HandleScope hs(isolate);
                const auto            val = JsHook::V8AbiLayout::wrapAddress(isolate, srcObj);
                if (val.IsEmpty() || !val->IsString()) {
                    return false;
                }
                const auto str = val.As<v8::String>();
                const auto len = static_cast<std::size_t>(std::max(0, str->Length()));
                if (len == 0) {
                    return false;
                }
                ownedTwoByte.resize(len);
#if defined(V8_MAJOR_VERSION) && (V8_MAJOR_VERSION > 13 || (V8_MAJOR_VERSION == 13 && V8_MINOR_VERSION >= 3))
                str->WriteV2(isolate, 0, static_cast<std::uint32_t>(len), ownedTwoByte.data());
#else
                str->Write(isolate, ownedTwoByte.data(), 0, static_cast<int>(len), v8::String::NO_NULL_TERMINATION);
#endif
                span.twoByte = ownedTwoByte.data();
                span.length  = len;
            }
            return isRealSource();
        }

        [[nodiscard]] bool isRealSource() const noexcept {
            if (span.length == 0) {
                return false;
            }
            auto isWs = [](const std::uint32_t ch) noexcept -> bool {
                return ch == ' ' || ch == '\t' || ch == '\n' || ch == '\r';
            };
            const std::size_t probe = std::min<std::size_t>(span.length, 64);
            if (span.oneByte != nullptr) {
                for (std::size_t i = 0; i < probe; ++i) {
                    if (!isWs(span.oneByte[i])) {
                        return true;
                    }
                }
                for (std::size_t i = span.length - probe; i < span.length; ++i) {
                    if (!isWs(span.oneByte[i])) {
                        return true;
                    }
                }
                for (std::size_t i = probe; i + probe < span.length; ++i) {
                    if (!isWs(span.oneByte[i])) {
                        return true;
                    }
                }
                return false;
            }
            if (span.twoByte != nullptr) {
                for (std::size_t i = 0; i < probe; ++i) {
                    if (!isWs(span.twoByte[i])) {
                        return true;
                    }
                }
                for (std::size_t i = span.length - probe; i < span.length; ++i) {
                    if (!isWs(span.twoByte[i])) {
                        return true;
                    }
                }
                for (std::size_t i = probe; i + probe < span.length; ++i) {
                    if (!isWs(span.twoByte[i])) {
                        return true;
                    }
                }
            }
            return false;
        }

        [[nodiscard]] auto findAscii(const std::string_view needle,
                                     const std::size_t      startPos = 0,
                                     const std::size_t      endPos   = std::string_view::npos) const -> std::size_t {
            const std::size_t end = std::min(endPos, span.length);
            if (startPos >= end || needle.empty()) {
                return std::string_view::npos;
            }
            if (span.oneByte != nullptr) {
                return FindAsciiOneByte(span.oneByte, startPos, end, needle);
            }
            if (span.twoByte != nullptr) {
                std::uint16_t              stackBuf[128];
                std::vector<std::uint16_t> heapBuf;
                std::uint16_t*             ptr = stackBuf;
                if (needle.size() > std::size(stackBuf)) {
                    heapBuf.resize(needle.size());
                    ptr = heapBuf.data();
                }
                for (std::size_t i = 0; i < needle.size(); ++i) {
                    ptr[i] = static_cast<std::uint8_t>(needle[i]);
                }
                return FindU16TwoByte(span.twoByte, startPos, end, ptr, needle.size());
            }
            return std::string_view::npos;
        }

        [[nodiscard]] auto findUnicode(const std::string_view utf8Needle,
                                       const std::size_t      startPos = 0,
                                       const std::size_t      endPos   = std::string_view::npos) const -> std::size_t {
            const std::size_t end = std::min(endPos, span.length);
            if (startPos >= end || utf8Needle.empty()) {
                return std::string_view::npos;
            }
            const auto u16 = Utf8ToUtf16(utf8Needle);
            if (u16.empty()) {
                return std::string_view::npos;
            }
            if (span.twoByte != nullptr) {
                if (const auto p = FindU16TwoByte(span.twoByte,
                                                  startPos,
                                                  end,
                                                  reinterpret_cast<const std::uint16_t*>(u16.data()),
                                                  u16.size());
                    p != std::string_view::npos) {
                    return p;
                }
                for (const char16_t ch: u16) {
                    if (ch > 0x7F) {
                        const auto escLo = std::format("\\u{:04x}", static_cast<std::uint16_t>(ch));
                        if (const auto p = findAscii(escLo, startPos, end); p != std::string_view::npos) {
                            return p;
                        }
                        const auto escHi = std::format("\\u{:04X}", static_cast<std::uint16_t>(ch));
                        return findAscii(escHi, startPos, end);
                    }
                }
                return std::string_view::npos;
            }
            if (span.oneByte != nullptr) {
                bool        allLatin1 = true;
                std::string latin1;
                latin1.reserve(u16.size());
                for (const char16_t ch: u16) {
                    if (ch > 0xFF) {
                        allLatin1 = false;
                        break;
                    }
                    latin1.push_back(static_cast<char>(ch));
                }
                if (allLatin1) {
                    return FindAsciiOneByte(span.oneByte, startPos, end, latin1);
                }
                for (const char16_t ch: u16) {
                    if (ch > 0x7F) {
                        const auto escLo = std::format("\\u{:04x}", static_cast<std::uint16_t>(ch));
                        if (const auto p = FindAsciiOneByte(span.oneByte, startPos, end, escLo);
                            p != std::string_view::npos) {
                            return p;
                        }
                        const auto escHi = std::format("\\u{:04X}", static_cast<std::uint16_t>(ch));
                        return FindAsciiOneByte(span.oneByte, startPos, end, escHi);
                    }
                }
            }
            return std::string_view::npos;
        }
    };

    struct SourceFilter {
        std::vector<std::string> asciiNeedles;
        std::vector<std::string> unicodeNeedles;
        bool                     matchAllScripts{false};
    };

    void CollectSourceNeedlesInto(const JsHook::TargetQuery& q, const bool includeRelations, SourceFilter& out) {
        auto addAscii = [&](const std::string& s) {
            if (IsCleanAsciiNeedle(s) && std::ranges::find(out.asciiNeedles, s) == out.asciiNeedles.end()) {
                out.asciiNeedles.push_back(s);
            }
        };
        for (const auto& p: q.readsProps) {
            addAscii(p);
        }
        for (const auto& p: q.writesProps) {
            addAscii(p);
        }
        for (const auto& c: q.callsMethods) {
            addAscii(c);
        }
        for (const auto& shape: q.hasObjectShapes) {
            for (const auto& k: shape) {
                addAscii(k);
            }
        }
        for (const auto& s: q.hasStrings) {
            if (IsCleanAsciiNeedle(s)) {
                addAscii(s);
            } else if (IsCleanUnicodeNeedle(s) &&
                       std::ranges::find(out.unicodeNeedles, s) == out.unicodeNeedles.end()) {
                out.unicodeNeedles.push_back(s);
            }
        }
        if (includeRelations) {
            if (q.enclosing) {
                CollectSourceNeedlesInto(*q.enclosing, true, out);
            }
            for (const auto& child: q.hasChildren) {
                CollectSourceNeedlesInto(child, true, out);
            }
        }
    }

    [[nodiscard]] auto ExtractSourceFilter(const JsHook::TargetQuery& q, const bool includeRelations) -> SourceFilter {
        SourceFilter f{};
        CollectSourceNeedlesInto(q, includeRelations, f);
        std::ranges::sort(f.asciiNeedles,
                          [](const std::string& a, const std::string& b) { return a.size() > b.size(); });
        std::ranges::sort(f.unicodeNeedles,
                          [](const std::string& a, const std::string& b) { return a.size() > b.size(); });
        f.matchAllScripts = f.asciiNeedles.empty() && f.unicodeNeedles.empty();
        return f;
    }

    [[nodiscard]] bool MatchesSourceFilter(const SourceView&   src,
                                           const SourceFilter& f,
                                           const std::size_t   startPos  = 0,
                                           const std::size_t   endPos    = std::string_view::npos,
                                           std::size_t*        outHitPos = nullptr) {
        if (f.matchAllScripts) {
            if (outHitPos != nullptr) {
                *outHitPos = startPos;
            }
            return true;
        }
        if (!f.asciiNeedles.empty()) {
            const auto firstPos = src.findAscii(f.asciiNeedles[0], startPos, endPos);
            if (firstPos == std::string_view::npos) {
                return false;
            }
            for (std::size_t i = 1; i < f.asciiNeedles.size(); ++i) {
                if (src.findAscii(f.asciiNeedles[i], startPos, endPos) == std::string_view::npos) {
                    return false;
                }
            }
            if (outHitPos != nullptr) {
                *outHitPos = firstPos;
            }
            return true;
        }
        const auto pos = src.findUnicode(f.unicodeNeedles[0], startPos, endPos);
        if (pos == std::string_view::npos) {
            return false;
        }
        if (outHitPos != nullptr) {
            *outHitPos = pos;
        }
        return true;
    }

    void CollectAnchorHits(const SourceView&         src,
                           const SourceFilter&       f,
                           std::vector<std::size_t>& outHits,
                           const std::size_t         maxHits = 256) {
        outHits.clear();
        if (f.matchAllScripts) {
            return;
        }
        std::size_t cursor = 0;
        if (!f.asciiNeedles.empty()) {
            const auto& anchor = f.asciiNeedles[0];
            while (outHits.size() < maxHits && cursor < src.span.length) {
                const auto pos = src.findAscii(anchor, cursor);
                if (pos == std::string_view::npos) {
                    break;
                }
                outHits.push_back(pos);
                cursor = pos + std::max<std::size_t>(1, anchor.size());
            }
        } else if (!f.unicodeNeedles.empty()) {
            const auto& anchor = f.unicodeNeedles[0];
            while (outHits.size() < maxHits && cursor < src.span.length) {
                const auto pos = src.findUnicode(anchor, cursor);
                if (pos == std::string_view::npos) {
                    break;
                }
                outHits.push_back(pos);
                cursor = pos + 1;
            }
        }
    }

    std::atomic<JsHookRuntime*> gCurrentRuntime{nullptr};

    [[nodiscard]] auto MakeRuntimeError(std::string message, CommonErrorCode code = CommonErrorCode::OperationFailed)
            -> Error {
        return Error{
                .category = ErrorCategory::System,
                .code     = static_cast<std::int32_t>(code),
                .message  = std::move(message),
        };
    }

    [[nodiscard]] auto FormatTopKCandidates(const std::vector<JsHook::FunctionIr>& candidates,
                                            const std::size_t                      maxK = 5) -> std::string {
        std::string out;
        const auto  n = std::min(candidates.size(), maxK);
        for (std::size_t i = 0; i < n; ++i) {
            const auto& fn = candidates[i];
            if (i > 0)
                out += "; ";
            out += std::format("[#{}] script='{}' arity={} bc={}B",
                               i + 1,
                               fn.scriptName.empty() ? "<anon>" : fn.scriptName,
                               fn.arity,
                               fn.bytecodeSize);
            if (!fn.strings.empty()) {
                out += " str0='";
                out += fn.strings.front().substr(0, 24);
                out += "'";
            }
            if (!fn.calls.empty()) {
                out += " call0='";
                out += fn.calls.front().substr(0, 24);
                out += "'";
            }
        }
        return out;
    }

    struct StoredWatchOp {
        JsHook::PatchOpKind                kind{JsHook::PatchOpKind::ReplaceStringConstant};
        std::optional<std::size_t>         opIndex;
        std::vector<JsHook::IrPatternStep> pattern;
        std::size_t                        occurrence{0};
        std::string                        matchStr;
        std::string                        replaceStr;
        double                             matchNum{0.0};
        double                             replaceNum{0.0};
        bool                               boolParam{false};
        JsHook::CallSiteDetourFn           callDetour;
        v8::Global<v8::Function>           jsCallDetour;
        JsHook::ProbeCallbackFn            probeCallback;
        v8::Global<v8::Function>           jsProbeCallback;
    };

    enum class ResourceKind : std::uint8_t {
        InlineDetour = 0,
        BytecodePatch,
    };

    struct CachedNeedle {
        v8::Global<v8::String> interned;
        std::string            text;
    };

    struct CachedRelationalCheck {
        const JsHook::TargetQuery* query{nullptr};
        std::vector<CachedNeedle>  directNeedles;
        std::vector<CachedNeedle>  anyNeedles;
        bool                       checkBoilerplates{false};
    };

    struct ManagedResource {
        JsHookRuntime::ResourceId          id{0};
        ResourceKind                       kind{ResourceKind::InlineDetour};
        std::string                        owner;
        bool                               enabled{true};
        bool                               removed{false};
        bool                               watching{false};
        bool                               hasOwnerContext{false};
        v8::Global<v8::Context>            weakOwnerContext;
        std::vector<std::uint64_t>         subIds;
        JsHook::TargetQuery                query;
        std::vector<CachedNeedle>          cachedDirectNeedles;
        std::vector<CachedNeedle>          cachedAnyNeedles;
        bool                               cachedCheckBoilerplates{false};
        std::vector<CachedRelationalCheck> cachedRelationalChecks;
        SourceFilter                       cachedSourceFilter;
        std::int32_t                       priority{0};
        JsHook::NativeDetourFn             nativeDetour;
        v8::Global<v8::Function>           jsDetour;
        std::vector<StoredWatchOp>         patchOps;
    };

    void ResetManagedResourceHandles(ManagedResource& res) noexcept {
        res.nativeDetour = nullptr;
        res.weakOwnerContext.Reset();
        res.jsDetour.Reset();
        for (auto& [interned, text]: res.cachedDirectNeedles) {
            interned.Reset();
        }
        res.cachedDirectNeedles.clear();
        for (auto& [interned, text]: res.cachedAnyNeedles) {
            interned.Reset();
        }
        res.cachedAnyNeedles.clear();
        for (auto& cr: res.cachedRelationalChecks) {
            for (auto& [interned, text]: cr.directNeedles) {
                interned.Reset();
            }
            for (auto& [interned, text]: cr.anyNeedles) {
                interned.Reset();
            }
        }
        res.cachedRelationalChecks.clear();
        for (auto& op: res.patchOps) {
            op.callDetour    = nullptr;
            op.probeCallback = nullptr;
            op.jsCallDetour.Reset();
            op.jsProbeCallback.Reset();
        }
        res.patchOps.clear();
    }

} // namespace

struct JsHookRuntime::Impl {
    v8::Isolate*                         isolate{nullptr};
    v8::Global<v8::Context>              defaultContext;
    std::atomic<bool>                    ready{false};
    std::vector<v8::Global<v8::Context>> discoveredContexts;
    std::shared_ptr<std::atomic<bool>>   aliveFlag{std::make_shared<std::atomic<bool>>(false)};

    JsHook::V8AbiLayout               abi{};
    JsHook::IgnitionTable             table{};
    JsHook::ScriptCapture             capture{};
    JsHook::V8Deoptimizer             deoptimizer{};
    JsHook::V8RuntimeIntercept        runtimeIntercept{};
    JsHook::FunctionTrampolineManager trampolineManager{};
    JsHook::BytecodeRewriter          rewriter{};

    mutable std::mutex                                               mutex;
    std::atomic<ResourceId>                                          nextResourceId{1};
    std::atomic<std::size_t>                                         activeWatchCount{0};
    std::atomic<bool>                                                hasLazyWatchAll{false};
    std::atomic<std::uint64_t>                                       lazyWatchIndexGen{1};
    std::unordered_map<ResourceId, std::shared_ptr<ManagedResource>> resources;
    std::unordered_map<std::int32_t, std::vector<ResourceId>>        lazyWatchByScriptId;
    std::vector<ResourceId>                                          lazyWatchAllScripts;
    std::unordered_set<std::int32_t>                                 screenedScriptIds;
    mutable std::unordered_map<std::int32_t, std::string>            scriptNameCache;

    [[nodiscard]] auto readScriptNameCached(const Addr scriptAddr, std::int32_t scriptId = -1) const -> std::string {
        if (scriptId < 0) {
            scriptId = abi.readScriptIdFast(scriptAddr);
        }
        if (scriptId >= 0) {
            std::lock_guard lock(mutex);
            if (const auto it = scriptNameCache.find(scriptId); it != scriptNameCache.end()) {
                return it->second;
            }
        }
        std::string name = abi.readScriptName(isolate, scriptAddr);
        if (scriptId >= 0) {
            std::lock_guard lock(mutex);
            if (scriptNameCache.size() < 16384) {
                scriptNameCache.emplace(scriptId, name);
            }
        }
        return name;
    }

    [[nodiscard]] bool isReady() const noexcept {
        return ready.load(std::memory_order_acquire);
    }

    [[nodiscard]] static bool isResourceActivelyWatchingLocked(const ManagedResource& res) noexcept {
        if (!res.watching || res.removed || !res.enabled) {
            return false;
        }
        if ((res.query.policy == JsHook::MatchPolicy::Unique || res.query.policy == JsHook::MatchPolicy::First) &&
            !res.subIds.empty()) {
            return false;
        }
        if (res.hasOwnerContext && JsHook::V8AbiLayout::readGlobalRaw(res.weakOwnerContext) == 0) {
            return false;
        }
        return true;
    }

    void refreshActiveWatchCountLocked() noexcept {
        std::size_t n = 0;
        for (const auto& res: resources | std::views::values) {
            if (res && isResourceActivelyWatchingLocked(*res)) {
                ++n;
            }
        }
        activeWatchCount.store(n, std::memory_order_release);
    }

    void rebuildLazyWatchIndexLocked() {
        std::erase_if(lazyWatchAllScripts, [&](const ResourceId id) {
            const auto it = resources.find(id);
            return it == resources.end() || !it->second || !isResourceActivelyWatchingLocked(*it->second);
        });
        for (auto it = lazyWatchByScriptId.begin(); it != lazyWatchByScriptId.end();) {
            std::erase_if(it->second, [&](const ResourceId id) {
                const auto rit = resources.find(id);
                return rit == resources.end() || !rit->second || !isResourceActivelyWatchingLocked(*rit->second);
            });
            if (it->second.empty()) {
                it = lazyWatchByScriptId.erase(it);
            } else {
                ++it;
            }
        }
        hasLazyWatchAll.store(!lazyWatchAllScripts.empty(), std::memory_order_release);
        lazyWatchIndexGen.fetch_add(1, std::memory_order_release);
    }

    [[nodiscard]] bool shouldInspectLazyScript(const std::int32_t scriptId) const {
        if (activeWatchCount.load(std::memory_order_acquire) == 0) {
            return false;
        }
        if (scriptId < 0 || hasLazyWatchAll.load(std::memory_order_acquire)) {
            return true;
        }
        struct LazyScriptCacheSlot {
            const Impl*   owner{nullptr};
            std::uint64_t gen{0};
            std::int32_t  scriptId{-1};
            bool          inspect{false};
        };
        static constexpr std::size_t     kCacheSize = 64;
        thread_local LazyScriptCacheSlot tCache[kCacheSize]{};
        const std::uint64_t              gen  = lazyWatchIndexGen.load(std::memory_order_acquire);
        auto&                            slot = tCache[static_cast<std::uint32_t>(scriptId) & (kCacheSize - 1u)];
        if (slot.owner == this && slot.gen == gen && slot.scriptId == scriptId) {
            return slot.inspect;
        }

        bool inspect  = true;
        bool screened = false;
        {
            std::lock_guard lock(mutex);
            if (!lazyWatchAllScripts.empty()) {
                inspect = true;
            } else if (!screenedScriptIds.contains(scriptId)) {
                inspect = true;
            } else {
                screened = true;
                inspect  = lazyWatchByScriptId.contains(scriptId);
            }
        }
        if (screened) {
            slot.owner    = this;
            slot.gen      = gen;
            slot.scriptId = scriptId;
            slot.inspect  = inspect;
        }
        return inspect;
    }

    void screenScriptForWatchers(const Addr                                           scriptAddr,
                                 const std::vector<std::shared_ptr<ManagedResource>>& watchers,
                                 const std::string_view                               preloadedName = {},
                                 const bool                                           markScreened  = true) {
        if (watchers.empty() || !JsHook::V8AbiLayout::isHeapObject(scriptAddr)) {
            return;
        }
        const std::int32_t scriptId = abi.readScriptIdFast(scriptAddr);
        if (scriptId < 0) {
            return;
        }

        std::string cachedName;
        bool        hasName = false;
        if (!preloadedName.empty()) {
            cachedName.assign(preloadedName);
            hasName = true;
        }

        std::vector<const ManagedResource*> patternMatched;
        patternMatched.reserve(watchers.size());
        bool needSource = false;
        for (const auto& res: watchers) {
            if (!res) {
                continue;
            }
            if (!res->query.scriptPattern.empty()) {
                if (!hasName) {
                    cachedName = readScriptNameCached(scriptAddr, scriptId);
                    hasName    = true;
                }
                if (!JsHook::SemanticMatcher::matchesGlob(cachedName, res->query.scriptPattern)) {
                    continue;
                }
            }
            patternMatched.push_back(res.get());
            if (!res->cachedSourceFilter.matchAllScripts) {
                needSource = true;
            }
        }

        if (patternMatched.empty()) {
            if (markScreened) {
                std::lock_guard lock(mutex);
                if (screenedScriptIds.insert(scriptId).second) {
                    lazyWatchIndexGen.fetch_add(1, std::memory_order_release);
                }
            }
            return;
        }

        SourceView src{};
        const bool hasRealSource = needSource && src.load(isolate, abi, scriptAddr);

        std::vector<ResourceId> matchedIds;
        std::vector<ResourceId> matchAllIds;
        for (const auto* res: patternMatched) {
            if (res->cachedSourceFilter.matchAllScripts) {
                if (!res->query.scriptPattern.empty()) {
                    matchedIds.push_back(res->id);
                } else {
                    matchAllIds.push_back(res->id);
                }
            } else if (!hasRealSource || MatchesSourceFilter(src, res->cachedSourceFilter)) {
                matchedIds.push_back(res->id);
            }
        }

        std::lock_guard lock(mutex);
        bool            changed = false;
        if (markScreened) {
            changed |= screenedScriptIds.insert(scriptId).second;
        }
        if (!matchedIds.empty()) {
            auto& bucket = lazyWatchByScriptId[scriptId];
            for (const auto id: matchedIds) {
                if (std::ranges::find(bucket, id) == bucket.end()) {
                    bucket.push_back(id);
                    changed = true;
                }
            }
        }
        for (const auto id: matchAllIds) {
            if (std::ranges::find(lazyWatchAllScripts, id) == lazyWatchAllScripts.end()) {
                lazyWatchAllScripts.push_back(id);
                changed = true;
            }
        }
        hasLazyWatchAll.store(!lazyWatchAllScripts.empty(), std::memory_order_release);
        if (changed) {
            lazyWatchIndexGen.fetch_add(1, std::memory_order_release);
        }
    }

    [[nodiscard]] auto extractJsFunctionSfi(const v8::Local<v8::Function> fn, const std::string_view caller) const
            -> Expected<Addr> {
        if (fn.IsEmpty()) {
            return Unexpected(MakeRuntimeError(std::format("{}: target function is empty", caller),
                                               CommonErrorCode::InvalidArgument));
        }
        const Addr fnAddr = JsHook::V8AbiLayout::unwrapLocal(fn);
        if (!JsHook::V8AbiLayout::isHeapObject(fnAddr)) {
            return Unexpected(MakeRuntimeError(std::format("{}: target is not a heap object", caller),
                                               CommonErrorCode::InvalidArgument));
        }
        if (abi.instanceTypeJsFunction != 0 && abi.readInstanceTypeFast(fnAddr) != abi.instanceTypeJsFunction) {
            return Unexpected(MakeRuntimeError(std::format("{}: target is not a plain JSFunction (bound functions and "
                                                           "proxies cannot be hooked directly)",
                                                           caller),
                                               CommonErrorCode::InvalidArgument));
        }
        const Addr sfi = abi.readJsFunctionSfi(fnAddr);
        if (!JsHook::V8AbiLayout::isHeapObject(sfi) ||
            (abi.instanceTypeSfi != 0 && abi.readInstanceTypeFast(sfi) != abi.instanceTypeSfi)) {
            return Unexpected(
                    MakeRuntimeError(std::format("{}: target function has invalid SharedFunctionInfo", caller),
                                     CommonErrorCode::InvalidArgument));
        }
        return sfi;
    }

    void registerWatchersOnTrackedScripts(const v8::Local<v8::Context>                         ctx,
                                          const std::vector<std::shared_ptr<ManagedResource>>& watchers) {
        if (watchers.empty() || !runtimeIntercept.isCompileLazyHooked()) {
            return;
        }
        const auto scripts = capture.snapshotLiveScripts(isolate, ctx);
        for (const Addr sc: scripts) {
            screenScriptForWatchers(sc, watchers, {}, false);
        }
    }

    void snapshotOriginalBytecodeMap(std::vector<std::pair<Addr, Addr>>& out) const {
        out.clear();
        rewriter.copyOriginalBytecodeMap(out);
        trampolineManager.copyOriginalBytecodeMap(out);
    }

    struct NeedleEntry {
        Addr             internedAddr{0};
        std::string_view text;
    };

    struct RelationalCheckView {
        const JsHook::TargetQuery*  query{nullptr};
        v8::LocalVector<v8::String> directHandles;
        std::vector<NeedleEntry>    directNeedles;
        v8::LocalVector<v8::String> anyHandles;
        std::vector<NeedleEntry>    anyNeedles;
        bool                        checkBoilerplates{false};
        std::size_t                 maxNeedleLen{0};

        explicit RelationalCheckView(v8::Isolate* iso) : directHandles(iso), anyHandles(iso) {}

        void refreshAddrs() noexcept {
            for (std::size_t i = 0; i < directHandles.size() && i < directNeedles.size(); ++i) {
                directNeedles[i].internedAddr = JsHook::V8AbiLayout::unwrapLocal(directHandles[i]);
            }
            for (std::size_t i = 0; i < anyHandles.size() && i < anyNeedles.size(); ++i) {
                anyNeedles[i].internedAddr = JsHook::V8AbiLayout::unwrapLocal(anyHandles[i]);
            }
        }
    };

    struct PreparedNeedles {
        v8::LocalVector<v8::String>      directHandles;
        std::vector<NeedleEntry>         directNeedles;
        v8::LocalVector<v8::String>      anyHandles;
        std::vector<NeedleEntry>         anyNeedles;
        bool                             checkBoilerplates{false};
        std::size_t                      maxNeedleLen{0};
        std::vector<RelationalCheckView> relationalChecks;

        explicit PreparedNeedles(v8::Isolate* iso) : directHandles(iso), anyHandles(iso) {}

        void refreshAddrs() noexcept {
            for (std::size_t i = 0; i < directHandles.size() && i < directNeedles.size(); ++i) {
                directNeedles[i].internedAddr = JsHook::V8AbiLayout::unwrapLocal(directHandles[i]);
            }
            for (std::size_t i = 0; i < anyHandles.size() && i < anyNeedles.size(); ++i) {
                anyNeedles[i].internedAddr = JsHook::V8AbiLayout::unwrapLocal(anyHandles[i]);
            }
            for (auto& rc: relationalChecks) {
                rc.refreshAddrs();
            }
        }
    };

    [[nodiscard]] auto resolveContext(const v8::Local<v8::Context> preferred) const -> v8::Local<v8::Context> {
        if (!preferred.IsEmpty()) {
            return preferred;
        }
        if (isolate != nullptr) {
            if (const auto cur = isolate->GetCurrentContext(); !cur.IsEmpty()) {
                return cur;
            }
            if (!defaultContext.IsEmpty()) {
                return defaultContext.Get(isolate);
            }
        }
        return {};
    }

    [[nodiscard]] auto resolveSemanticBytecode(const Addr sfi) const noexcept -> Addr {
        if (const Addr orig = rewriter.originalBytecodeOf(sfi); orig != 0) {
            return orig;
        }
        if (const Addr orig = trampolineManager.originalBytecodeOf(sfi); orig != 0) {
            return orig;
        }
        return 0;
    }

    void internQueryNeedlesInto(const JsHook::TargetQuery&   q,
                                v8::LocalVector<v8::String>& directHandles,
                                std::vector<NeedleEntry>&    directNeedles,
                                v8::LocalVector<v8::String>& anyHandles,
                                std::vector<NeedleEntry>&    anyNeedles,
                                bool&                        checkBoilerplates,
                                std::size_t&                 maxNeedleLen) const {
        auto addInto = [&](const std::string&              s,
                           v8::LocalVector<v8::String>&    handles,
                           std::vector<NeedleEntry>&       needles,
                           const std::vector<NeedleEntry>* alsoCheck) {
            for (const auto& [addr, text]: needles) {
                if (text == s) {
                    return;
                }
            }
            if (alsoCheck != nullptr) {
                for (const auto& [addr, text]: *alsoCheck) {
                    if (text == s) {
                        return;
                    }
                }
            }
            v8::Local<v8::String> interned;
            if (v8::String::NewFromUtf8(isolate, s.data(), v8::NewStringType::kInternalized, static_cast<int>(s.size()))
                        .ToLocal(&interned)) {
                handles.push_back(interned);
                needles.push_back(NeedleEntry{JsHook::V8AbiLayout::unwrapLocal(interned), s});
                if (s.size() > maxNeedleLen) {
                    maxNeedleLen = s.size();
                }
            }
        };

        for (const auto& p: q.readsProps)
            addInto(p, directHandles, directNeedles, nullptr);
        for (const auto& p: q.writesProps)
            addInto(p, directHandles, directNeedles, nullptr);
        for (const auto& c: q.callsMethods)
            addInto(c, directHandles, directNeedles, nullptr);

        for (const auto& s: q.hasStrings) {
            checkBoilerplates = true;
            addInto(s, anyHandles, anyNeedles, &directNeedles);
        }
        for (const auto& shape: q.hasObjectShapes) {
            checkBoilerplates = true;
            for (const auto& k: shape)
                addInto(k, anyHandles, anyNeedles, &directNeedles);
        }

        auto sortLongestFirst = [&](v8::LocalVector<v8::String>& h, std::vector<NeedleEntry>& n) {
            if (n.size() <= 1) {
                return;
            }
            std::vector<std::size_t> order(n.size());
            for (std::size_t i = 0; i < n.size(); ++i)
                order[i] = i;
            std::ranges::sort(order, [&](const std::size_t a, const std::size_t b) {
                return n[a].text.size() > n[b].text.size();
            });
            v8::LocalVector<v8::String> hSorted(isolate);
            std::vector<NeedleEntry>    nSorted;
            hSorted.reserve(h.size());
            nSorted.reserve(n.size());
            for (const auto idx: order) {
                hSorted.push_back(h[idx]);
                nSorted.push_back(n[idx]);
            }
            h = std::move(hSorted);
            n = std::move(nSorted);
        };
        sortLongestFirst(directHandles, directNeedles);
        sortLongestFirst(anyHandles, anyNeedles);
    }

    void collectRelationalChecksInto(const JsHook::TargetQuery& q, std::vector<RelationalCheckView>& out) const {
        auto addSub = [&](const JsHook::TargetQuery& sub) {
            RelationalCheckView rc(isolate);
            rc.query = &sub;
            internQueryNeedlesInto(sub,
                                   rc.directHandles,
                                   rc.directNeedles,
                                   rc.anyHandles,
                                   rc.anyNeedles,
                                   rc.checkBoilerplates,
                                   rc.maxNeedleLen);
            if (!rc.directNeedles.empty() || !rc.anyNeedles.empty() || sub.arity.has_value() ||
                sub.minArity.has_value() || sub.maxArity.has_value()) {
                out.push_back(std::move(rc));
            }
            collectRelationalChecksInto(sub, out);
        };
        if (q.enclosing)
            addSub(*q.enclosing);
        for (const auto& child: q.hasChildren)
            addSub(child);
    }

    [[nodiscard]] auto prepareNeedles(const JsHook::TargetQuery& query, const bool includeRelations = true) const
            -> PreparedNeedles {
        PreparedNeedles prep(isolate);
        internQueryNeedlesInto(query,
                               prep.directHandles,
                               prep.directNeedles,
                               prep.anyHandles,
                               prep.anyNeedles,
                               prep.checkBoilerplates,
                               prep.maxNeedleLen);
        if (includeRelations) {
            collectRelationalChecksInto(query, prep.relationalChecks);
            std::ranges::sort(prep.relationalChecks, [](const RelationalCheckView& a, const RelationalCheckView& b) {
                return a.maxNeedleLen > b.maxNeedleLen;
            });
        }
        return prep;
    }

    [[nodiscard]] auto materializeCachedNeedles(const ManagedResource& res) const -> PreparedNeedles {
        PreparedNeedles prep(isolate);
        prep.checkBoilerplates = res.cachedCheckBoilerplates;
        prep.directNeedles.reserve(res.cachedDirectNeedles.size());
        for (const auto& [interned, text]: res.cachedDirectNeedles) {
            if (const Addr a = JsHook::V8AbiLayout::readGlobalRaw(interned); a != 0) {
                prep.directNeedles.push_back(NeedleEntry{a, text});
                if (text.size() > prep.maxNeedleLen)
                    prep.maxNeedleLen = text.size();
            }
        }
        prep.anyNeedles.reserve(res.cachedAnyNeedles.size());
        for (const auto& [interned, text]: res.cachedAnyNeedles) {
            if (const Addr a = JsHook::V8AbiLayout::readGlobalRaw(interned); a != 0) {
                prep.anyNeedles.push_back(NeedleEntry{a, text});
                if (text.size() > prep.maxNeedleLen)
                    prep.maxNeedleLen = text.size();
            }
        }
        prep.relationalChecks.reserve(res.cachedRelationalChecks.size());
        for (const auto& [query, directNeedles, anyNeedles, checkBoilerplates]: res.cachedRelationalChecks) {
            RelationalCheckView rc(isolate);
            rc.query             = query;
            rc.checkBoilerplates = checkBoilerplates;
            rc.directNeedles.reserve(directNeedles.size());
            for (const auto& [interned, text]: directNeedles) {
                if (const Addr a = JsHook::V8AbiLayout::readGlobalRaw(interned); a != 0) {
                    rc.directNeedles.push_back(NeedleEntry{a, text});
                    if (text.size() > rc.maxNeedleLen)
                        rc.maxNeedleLen = text.size();
                }
            }
            rc.anyNeedles.reserve(anyNeedles.size());
            for (const auto& [interned, text]: anyNeedles) {
                if (const Addr a = JsHook::V8AbiLayout::readGlobalRaw(interned); a != 0) {
                    rc.anyNeedles.push_back(NeedleEntry{a, text});
                    if (text.size() > rc.maxNeedleLen)
                        rc.maxNeedleLen = text.size();
                }
            }
            prep.relationalChecks.push_back(std::move(rc));
        }
        return prep;
    }

    void populateCachedNeedles(ManagedResource& res) const {
        const auto prep             = prepareNeedles(res.query);
        res.cachedCheckBoilerplates = prep.checkBoilerplates;
        res.cachedSourceFilter      = ExtractSourceFilter(res.query, true);
        res.cachedDirectNeedles.clear();
        res.cachedDirectNeedles.reserve(prep.directHandles.size());
        for (std::size_t i = 0; i < prep.directHandles.size() && i < prep.directNeedles.size(); ++i) {
            CachedNeedle cn{};
            cn.interned.Reset(isolate, prep.directHandles[i]);
            cn.text = std::string(prep.directNeedles[i].text);
            res.cachedDirectNeedles.push_back(std::move(cn));
        }
        res.cachedAnyNeedles.clear();
        res.cachedAnyNeedles.reserve(prep.anyHandles.size());
        for (std::size_t i = 0; i < prep.anyHandles.size() && i < prep.anyNeedles.size(); ++i) {
            CachedNeedle cn{};
            cn.interned.Reset(isolate, prep.anyHandles[i]);
            cn.text = std::string(prep.anyNeedles[i].text);
            res.cachedAnyNeedles.push_back(std::move(cn));
        }
        res.cachedRelationalChecks.clear();
        res.cachedRelationalChecks.reserve(prep.relationalChecks.size());
        for (const auto& rc: prep.relationalChecks) {
            CachedRelationalCheck cr{};
            cr.query             = rc.query;
            cr.checkBoilerplates = rc.checkBoilerplates;
            cr.directNeedles.reserve(rc.directHandles.size());
            for (std::size_t i = 0; i < rc.directHandles.size() && i < rc.directNeedles.size(); ++i) {
                CachedNeedle cn{};
                cn.interned.Reset(isolate, rc.directHandles[i]);
                cn.text = std::string(rc.directNeedles[i].text);
                cr.directNeedles.push_back(std::move(cn));
            }
            cr.anyNeedles.reserve(rc.anyHandles.size());
            for (std::size_t i = 0; i < rc.anyHandles.size() && i < rc.anyNeedles.size(); ++i) {
                CachedNeedle cn{};
                cn.interned.Reset(isolate, rc.anyHandles[i]);
                cn.text = std::string(rc.anyNeedles[i].text);
                cr.anyNeedles.push_back(std::move(cn));
            }
            res.cachedRelationalChecks.push_back(std::move(cr));
        }
    }

    struct ScriptFunctionMeta {
        Addr          sfi{0};
        Addr          bytecode{0};
        Addr          constantPool{0};
        const void*   constantPoolData{nullptr};
        std::int32_t  constantPoolLength{0};
        std::uint16_t arity{0};
        std::uint32_t flags{0};
    };

    void buildScriptFunctionMetas(const std::span<const Addr>                  sfis,
                                  const std::span<const std::pair<Addr, Addr>> originalBytecodes,
                                  std::vector<ScriptFunctionMeta>&             outMetas) const noexcept {
        outMetas.clear();
        if (sfis.empty()) {
            return;
        }
        if (outMetas.capacity() < sfis.size()) {
            outMetas.reserve(sfis.size());
        }

        const bool hasFlagsField = abi.sfiFlagsOffset >= 0 && abi.sfiFlagKindMask != 0;
        const bool hasOverrides  = !originalBytecodes.empty();

        for (const Addr sfi: sfis) {
            if (!JsHook::V8AbiLayout::isHeapObject(sfi)) {
                continue;
            }
            Addr bc = 0;
            if (hasOverrides) {
                for (const auto& [ovSfi, ovBc]: originalBytecodes) {
                    if (ovSfi == sfi) {
                        bc = ovBc;
                        break;
                    }
                }
            }
            if (bc == 0) {
                bc = abi.readSfiBytecodeArrayFast(sfi);
            }
            if (!JsHook::V8AbiLayout::isHeapObject(bc)) {
                continue;
            }

            ScriptFunctionMeta meta{};
            meta.sfi      = sfi;
            meta.bytecode = bc;
            meta.arity    = abi.readSfiFormalParamCount(sfi);
            if (hasFlagsField) {
                meta.flags = JsHook::V8AbiLayout::readRaw<std::uint32_t>(sfi, abi.sfiFlagsOffset);
            }
            meta.constantPool = abi.readBytecodeConstantPool(bc);
            if (meta.constantPool != 0) {
                meta.constantPoolLength = abi.readConstantPoolLength(meta.constantPool);
                meta.constantPoolData =
                        meta.constantPoolLength > 0 ? abi.readConstantPoolData(meta.constantPool) : nullptr;
            }
            outMetas.push_back(meta);
        }
    }

    [[nodiscard]] bool buildSingleSfiMeta(const Addr sfi, ScriptFunctionMeta& outMeta) const {
        if (!JsHook::V8AbiLayout::isHeapObject(sfi)) {
            return false;
        }
        Addr bc = resolveSemanticBytecode(sfi);
        if (bc == 0) {
            bc = abi.readSfiBytecodeArrayFast(sfi);
        }
        if (!JsHook::V8AbiLayout::isHeapObject(bc)) {
            return false;
        }
        outMeta          = ScriptFunctionMeta{};
        outMeta.sfi      = sfi;
        outMeta.bytecode = bc;
        outMeta.arity    = abi.readSfiFormalParamCount(sfi);
        if (abi.sfiFlagsOffset >= 0) {
            outMeta.flags = JsHook::V8AbiLayout::readRaw<std::uint32_t>(sfi, abi.sfiFlagsOffset);
        }
        outMeta.constantPool = abi.readBytecodeConstantPool(bc);
        if (outMeta.constantPool != 0) {
            outMeta.constantPoolLength = abi.readConstantPoolLength(outMeta.constantPool);
            outMeta.constantPoolData =
                    outMeta.constantPoolLength > 0 ? abi.readConstantPoolData(outMeta.constantPool) : nullptr;
        }
        return true;
    }

    [[nodiscard]] bool metaPassesFastPreFilter(const ScriptFunctionMeta&          meta,
                                               const JsHook::TargetQuery&         query,
                                               const std::span<const NeedleEntry> directNeedles,
                                               const std::span<const NeedleEntry> anyNeedles,
                                               const bool                         checkBoilerplates) const {
        if (query.arity.has_value() && meta.arity != *query.arity)
            return false;
        if (query.minArity.has_value() && meta.arity < *query.minArity)
            return false;
        if (query.maxArity.has_value() && meta.arity > *query.maxArity)
            return false;
        if ((query.isAsync.has_value() || query.isGenerator.has_value() || query.isArrow.has_value() ||
             query.isStrict.has_value()) &&
            abi.sfiFlagsOffset >= 0 && abi.sfiFlagKindMask != 0) {
            const auto kind = (meta.flags & abi.sfiFlagKindMask) >> abi.sfiFlagKindShift;
            if (query.isStrict.has_value() && ((meta.flags & abi.sfiFlagStrictMask) != 0) != *query.isStrict)
                return false;
            if (query.isArrow.has_value() && abi.isArrowKind(kind) != *query.isArrow)
                return false;
            if (query.isAsync.has_value() && abi.isAsyncKind(kind) != *query.isAsync)
                return false;
            if (query.isGenerator.has_value() && abi.isGeneratorKind(kind) != *query.isGenerator)
                return false;
        }

        const std::size_t nDirect = directNeedles.size();
        const std::size_t nAny    = anyNeedles.size();
        if (nDirect == 0 && nAny == 0) {
            return true;
        }
        if (meta.constantPoolData == nullptr || meta.constantPoolLength <= 0) {
            return false;
        }

        for (std::size_t k = 0; k < nDirect; ++k) {
            if (!SimdContainsTagged(
                        abi, meta.constantPoolData, meta.constantPoolLength, directNeedles[k].internedAddr)) {
                return false;
            }
        }
        if (nAny == 0) {
            return true;
        }

        std::uint64_t             missingMask = 0;
        std::vector<std::uint8_t> missingVec;
        std::size_t               missingCount = 0;
        if (nAny > 64) {
            missingVec.assign(nAny, 0);
        }
        for (std::size_t k = 0; k < nAny; ++k) {
            if (!SimdContainsTagged(abi, meta.constantPoolData, meta.constantPoolLength, anyNeedles[k].internedAddr)) {
                if (nAny <= 64) {
                    missingMask |= (1ULL << k);
                } else {
                    missingVec[k] = 1;
                }
                ++missingCount;
            }
        }
        if (missingCount == 0) {
            return true;
        }

        auto isMissing = [&](const std::size_t idx) noexcept -> bool {
            return nAny <= 64 ? ((missingMask & (1ULL << idx)) != 0) : (missingVec[idx] != 0);
        };
        auto clearMissing = [&](const std::size_t idx) noexcept {
            if (isMissing(idx)) {
                if (nAny <= 64)
                    missingMask &= ~(1ULL << idx);
                else
                    missingVec[idx] = 0;
                --missingCount;
            }
        };

        const auto          firstNonStr     = static_cast<std::uint16_t>(v8::internal::Internals::kFirstNonstringType);
        const std::uint32_t bpMapWord       = abi.objectBoilerplateMapWord;
        const std::uint16_t nonInternBit    = abi.stringNotInternalizedBit;
        auto                scanBoilerplate = [&](const Addr bpObj) {
            const std::int32_t bpLen = abi.readObjectBoilerplateElementCount(bpObj);
            if (bpLen <= 0) {
                return;
            }
            const void* bpData = abi.readObjectBoilerplateData(bpObj);
            for (std::size_t k = 0; k < nAny && missingCount > 0; ++k) {
                if (isMissing(k) && SimdContainsTagged(abi, bpData, bpLen, anyNeedles[k].internedAddr)) {
                    clearMissing(k);
                }
            }
            if (missingCount > 0 && bpData != nullptr) {
                for (std::int32_t j = 0; j < bpLen && missingCount > 0; ++j) {
                    Addr bpElem;
                    if (abi.pointerCompression) {
                        const std::uint32_t r = static_cast<const std::uint32_t*>(bpData)[j];
                        if ((r & 3u) != 1u) {
                            continue;
                        }
                        bpElem = abi.mainCageBase + static_cast<Addr>(r);
                    } else {
                        bpElem = static_cast<const Addr*>(bpData)[j];
                        if (!JsHook::V8AbiLayout::isHeapObject(bpElem)) {
                            continue;
                        }
                    }
                    const auto bpType = abi.readInstanceTypeFast(bpElem);
                    if (bpType < firstNonStr && (nonInternBit == 0 || (bpType & nonInternBit) != 0)) {
                        if (const auto s = abi.tryReadString(isolate, bpElem)) {
                            for (std::size_t k = 0; k < nAny && missingCount > 0; ++k) {
                                if (isMissing(k) && *s == anyNeedles[k].text) {
                                    clearMissing(k);
                                }
                            }
                        }
                    }
                }
            }
        };

        if (abi.pointerCompression) {
            const auto* cpElems  = static_cast<const std::uint32_t*>(meta.constantPoolData);
            const Addr  cageBase = abi.mainCageBase;
            for (std::int32_t i = 0; i < meta.constantPoolLength && missingCount > 0; ++i) {
                const std::uint32_t raw = cpElems[i];
                if ((raw & 3u) != 1u) {
                    continue;
                }
                const Addr          elem    = cageBase + static_cast<Addr>(raw);
                const std::uint32_t elemMap = JsHook::V8AbiLayout::readRaw<std::uint32_t>(
                        elem, v8::internal::Internals::kHeapObjectMapOffset);
                if (checkBoilerplates && bpMapWord != 0 && elemMap == bpMapWord) {
                    scanBoilerplate(elem);
                    continue;
                }
                if ((elemMap & 3u) != 1u) {
                    continue;
                }
                const auto itype = JsHook::V8AbiLayout::readRaw<std::uint16_t>(
                        cageBase + static_cast<Addr>(elemMap), v8::internal::Internals::kMapInstanceTypeOffset);
                if (itype < firstNonStr) {
                    if (nonInternBit == 0 || (itype & nonInternBit) != 0) {
                        if (const auto s = abi.tryReadString(isolate, elem)) {
                            for (std::size_t k = 0; k < nAny && missingCount > 0; ++k) {
                                if (isMissing(k) && *s == anyNeedles[k].text) {
                                    clearMissing(k);
                                }
                            }
                        }
                    }
                } else if (checkBoilerplates && bpMapWord == 0 && abi.instanceTypeObjectBoilerplate != 0 &&
                           itype == abi.instanceTypeObjectBoilerplate) {
                    scanBoilerplate(elem);
                }
            }
        } else {
            for (std::int32_t i = 0; i < meta.constantPoolLength && missingCount > 0; ++i) {
                const Addr elem = abi.readConstantPoolElement(meta.constantPool, i);
                if (!JsHook::V8AbiLayout::isHeapObject(elem)) {
                    continue;
                }
                const auto itype = abi.readInstanceTypeFast(elem);
                if (itype == JsHook::V8AbiLayout::kInvalidInstanceType) {
                    continue;
                }
                if (itype < firstNonStr) {
                    if (nonInternBit == 0 || (itype & nonInternBit) != 0) {
                        if (const auto s = abi.tryReadString(isolate, elem)) {
                            for (std::size_t k = 0; k < nAny && missingCount > 0; ++k) {
                                if (isMissing(k) && *s == anyNeedles[k].text) {
                                    clearMissing(k);
                                }
                            }
                        }
                    }
                } else if (checkBoilerplates && abi.instanceTypeObjectBoilerplate != 0 &&
                           itype == abi.instanceTypeObjectBoilerplate) {
                    scanBoilerplate(elem);
                }
            }
        }
        return missingCount == 0;
    }

    [[nodiscard]] bool metaPassesCachedPreFilter(const ScriptFunctionMeta&        meta,
                                                 const JsHook::TargetQuery&       query,
                                                 const std::vector<CachedNeedle>& directCached,
                                                 const std::vector<CachedNeedle>& anyCached,
                                                 const bool                       checkBoilerplates) const {
        NeedleEntry              directStack[16];
        NeedleEntry              anyStack[16];
        std::vector<NeedleEntry> directHeap;
        std::vector<NeedleEntry> anyHeap;

        auto fill = [](const std::vector<CachedNeedle>& src,
                       NeedleEntry(&stack)[16],
                       std::vector<NeedleEntry>& heap) -> std::span<const NeedleEntry> {
            if (src.empty()) {
                return {};
            }
            if (src.size() <= 16) {
                std::size_t n = 0;
                for (const auto& [interned, text]: src) {
                    if (const Addr a = JsHook::V8AbiLayout::readGlobalRaw(interned); a != 0) {
                        stack[n++] = NeedleEntry{a, text};
                    }
                }
                return {stack, n};
            }
            heap.reserve(src.size());
            for (const auto& [interned, text]: src) {
                if (const Addr a = JsHook::V8AbiLayout::readGlobalRaw(interned); a != 0) {
                    heap.push_back(NeedleEntry{a, text});
                }
            }
            return heap;
        };

        const auto directSpan = fill(directCached, directStack, directHeap);
        const auto anySpan    = fill(anyCached, anyStack, anyHeap);
        return metaPassesFastPreFilter(meta, query, directSpan, anySpan, checkBoilerplates);
    }

    static void MeasureRelationDepths(const JsHook::TargetQuery& q,
                                      std::size_t&               maxAncestors,
                                      std::size_t&               maxDescendants,
                                      const std::size_t          curAnc  = 0,
                                      const std::size_t          curDesc = 0) noexcept {
        if (curAnc > maxAncestors) {
            maxAncestors = curAnc;
        }
        if (curDesc > maxDescendants) {
            maxDescendants = curDesc;
        }
        if (q.enclosing) {
            MeasureRelationDepths(*q.enclosing, maxAncestors, maxDescendants, curAnc + 1, curDesc);
        }
        for (const auto& c: q.hasChildren) {
            MeasureRelationDepths(c, maxAncestors, maxDescendants, curAnc, curDesc + 1);
        }
    }

    void buildRelationalNeighborhood(const std::span<const ScriptFunctionMeta> metas,
                                     std::vector<JsHook::FunctionIr>&          seedIrs,
                                     const JsHook::TargetQuery&                query,
                                     std::vector<JsHook::FunctionIr>&          outCorpus,
                                     std::vector<std::pair<Addr, Addr>>&       outParentMap) const {
        std::size_t maxAncestors   = 0;
        std::size_t maxDescendants = 0;
        MeasureRelationDepths(query, maxAncestors, maxDescendants);

        std::unordered_map<Addr, const ScriptFunctionMeta*> metaBySfi;
        metaBySfi.reserve(metas.size());
        for (const auto& m: metas) {
            metaBySfi.emplace(m.sfi, &m);
        }

        outCorpus.clear();
        outParentMap.clear();
        outCorpus.reserve(seedIrs.size() * 4);
        std::unordered_map<Addr, std::size_t> indexBySfi;
        indexBySfi.reserve(seedIrs.size() * 4);

        const std::size_t seedCount = seedIrs.size();
        for (auto& ir: seedIrs) {
            const Addr sfi = ir.sfi;
            for (const Addr child: ir.childSfis) {
                outParentMap.emplace_back(child, sfi);
            }
            indexBySfi.emplace(sfi, outCorpus.size());
            outCorpus.push_back(std::move(ir));
        }

        auto liftSfiIfNeeded = [&](const Addr sfi) -> std::optional<std::size_t> {
            if (const auto it = indexBySfi.find(sfi); it != indexBySfi.end()) {
                return it->second;
            }
            const auto mit = metaBySfi.find(sfi);
            if (mit == metaBySfi.end()) {
                return std::nullopt;
            }
            auto lifted = JsHook::IgnitionIrLifter::lift(isolate, abi, table, mit->second->sfi, mit->second->bytecode);
            if (!lifted) {
                return std::nullopt;
            }
            const std::size_t idx = outCorpus.size();
            for (const Addr child: lifted->childSfis) {
                outParentMap.emplace_back(child, lifted->sfi);
            }
            indexBySfi.emplace(lifted->sfi, idx);
            outCorpus.push_back(std::move(*lifted));
            return idx;
        };

        auto expandDescendants = [&](auto&& self, const std::size_t irIdx, const std::size_t depthLeft) -> void {
            if (depthLeft == 0) {
                return;
            }
            const auto children = outCorpus[irIdx].childSfis;
            for (const Addr child: children) {
                if (const auto cIdx = liftSfiIfNeeded(child)) {
                    self(self, *cIdx, depthLeft - 1);
                }
            }
        };

        std::vector<std::size_t> ancestorIndices;
        for (std::size_t sIdx = 0; sIdx < seedCount; ++sIdx) {
            ancestorIndices.clear();
            Addr cur = outCorpus[sIdx].sfi;
            for (std::size_t a = 0; a < maxAncestors; ++a) {
                Addr parent = 0;
                for (const auto& m: metas) {
                    if (m.sfi == cur || m.constantPoolData == nullptr || m.constantPoolLength <= 0) {
                        continue;
                    }
                    if (SimdContainsTagged(abi, m.constantPoolData, m.constantPoolLength, cur)) {
                        parent = m.sfi;
                        break;
                    }
                }
                if (parent == 0) {
                    break;
                }
                if (const auto pIdx = liftSfiIfNeeded(parent)) {
                    ancestorIndices.push_back(*pIdx);
                    cur = parent;
                } else {
                    break;
                }
            }
            expandDescendants(expandDescendants, sIdx, maxDescendants);
            if (maxDescendants > 0) {
                for (const std::size_t pIdx: ancestorIndices) {
                    expandDescendants(expandDescendants, pIdx, maxDescendants);
                }
            }
        }
    }

    void matchQueryInMetas(const std::span<const ScriptFunctionMeta> metas,
                           const JsHook::TargetQuery&                query,
                           const PreparedNeedles&                    prep,
                           const bool                                stopOnFirst,
                           std::unordered_set<Addr>*                 seenSfis,
                           std::vector<JsHook::FunctionIr>&          matches) const {
        if (metas.empty()) {
            return;
        }
        const bool hasRelations      = static_cast<bool>(query.enclosing) || !query.hasChildren.empty();
        const bool runRelationsFirst = hasRelations && !prep.relationalChecks.empty() &&
                                       prep.relationalChecks.front().maxNeedleLen > prep.maxNeedleLen;

        auto checkAllRelations = [&]() -> bool {
            for (const auto& rc: prep.relationalChecks) {
                if (rc.query == nullptr)
                    continue;
                bool foundOne = false;
                for (const auto& m: metas) {
                    if (metaPassesFastPreFilter(m, *rc.query, rc.directNeedles, rc.anyNeedles, rc.checkBoilerplates)) {
                        foundOne = true;
                        break;
                    }
                }
                if (!foundOne) {
                    return false;
                }
            }
            return true;
        };

        if (runRelationsFirst && !checkAllRelations()) {
            return;
        }

        std::vector<const ScriptFunctionMeta*> candidates;
        for (const auto& m: metas) {
            if (metaPassesFastPreFilter(m, query, prep.directNeedles, prep.anyNeedles, prep.checkBoilerplates) &&
                (seenSfis == nullptr || seenSfis->insert(m.sfi).second)) {
                candidates.push_back(&m);
            }
        }
        if (candidates.empty()) {
            return;
        }

        if (!hasRelations) {
            for (const auto* m: candidates) {
                if (auto r = JsHook::IgnitionIrLifter::lift(isolate, abi, table, m->sfi, m->bytecode)) {
                    if (JsHook::SemanticMatcher::matchesQuery(*r, query)) {
                        matches.push_back(std::move(*r));
                        if (stopOnFirst)
                            return;
                    }
                }
            }
            return;
        }

        if (!runRelationsFirst && !checkAllRelations()) {
            return;
        }

        std::vector<JsHook::FunctionIr> localMatches;
        for (const auto* m: candidates) {
            if (auto r = JsHook::IgnitionIrLifter::lift(isolate, abi, table, m->sfi, m->bytecode)) {
                if (JsHook::SemanticMatcher::matchesQuery(*r, query, {}, {}, false)) {
                    localMatches.push_back(std::move(*r));
                }
            }
        }
        if (localMatches.empty()) {
            return;
        }

        const std::size_t                  seedCount = localMatches.size();
        std::vector<JsHook::FunctionIr>    neighborhoodCorpus;
        std::vector<std::pair<Addr, Addr>> neighborhoodParentMap;
        buildRelationalNeighborhood(metas, localMatches, query, neighborhoodCorpus, neighborhoodParentMap);

        for (std::size_t i = 0; i < seedCount; ++i) {
            if (JsHook::SemanticMatcher::matchesQuery(
                        neighborhoodCorpus[i], query, neighborhoodCorpus, neighborhoodParentMap)) {
                matches.push_back(neighborhoodCorpus[i]);
                if (stopOnFirst) {
                    return;
                }
            }
        }
    }

    [[nodiscard]] auto findEnclosingSfi(const Addr scriptAddr, const Addr targetChildSfi) const -> Addr {
        if (!JsHook::V8AbiLayout::isHeapObject(scriptAddr) || !JsHook::V8AbiLayout::isHeapObject(targetChildSfi)) {
            return 0;
        }
        std::vector<Addr>                  sfis;
        std::vector<std::pair<Addr, Addr>> originalBytecodes;
        std::vector<ScriptFunctionMeta>    metas;
        snapshotOriginalBytecodeMap(originalBytecodes);
        JsHook::ScriptCapture::collectSfisFromScriptInto(abi, scriptAddr, sfis);
        buildScriptFunctionMetas(sfis, originalBytecodes, metas);
        for (const auto& m: metas) {
            if (m.sfi == targetChildSfi || m.constantPoolData == nullptr || m.constantPoolLength <= 0) {
                continue;
            }
            if (SimdContainsTagged(abi, m.constantPoolData, m.constantPoolLength, targetChildSfi)) {
                return m.sfi;
            }
        }
        return 0;
    }

    void materializeLazyChildren(const v8::Local<v8::Context>            ctx,
                                 const v8::Local<v8::Value>              rootedScript,
                                 const v8::Local<v8::Value>              rootedParentSfi,
                                 const std::vector<JsHook::TargetQuery>& childQueries,
                                 std::vector<v8::Global<v8::Value>>&     outNewlyCompiled) const {
        if (childQueries.empty() || rootedParentSfi.IsEmpty() || rootedScript.IsEmpty()) {
            return;
        }
        const Addr parentSfi = JsHook::V8AbiLayout::unwrapLocal(rootedParentSfi);
        if (!JsHook::V8AbiLayout::isHeapObject(parentSfi)) {
            return;
        }
        const auto parentIr =
                JsHook::IgnitionIrLifter::lift(isolate, abi, table, parentSfi, resolveSemanticBytecode(parentSfi));
        if (!parentIr || parentIr->childSfis.empty()) {
            return;
        }

        std::vector<SourceFilter> childFilters;
        childFilters.reserve(childQueries.size());
        bool needSource = false;
        for (const auto& cq: childQueries) {
            auto sf = ExtractSourceFilter(cq, true);
            if (!sf.matchAllScripts) {
                needSource = true;
            }
            childFilters.push_back(std::move(sf));
        }

        SourceView src{};
        bool       hasSource = false;
        if (needSource) {
            const Addr scriptAddr = JsHook::V8AbiLayout::unwrapLocal(rootedScript);
            hasSource             = JsHook::V8AbiLayout::isHeapObject(scriptAddr) && src.load(isolate, abi, scriptAddr);
        }

        struct PendingChild {
            v8::Global<v8::Value> sfi;
            std::size_t           queryIdx{0};
            bool                  needsCompile{false};
        };
        std::vector<PendingChild> pending;
        for (const Addr childSfi: parentIr->childSfis) {
            if (!JsHook::V8AbiLayout::isHeapObject(childSfi)) {
                continue;
            }
            const bool   compiled         = abi.readSfiBytecodeArrayFast(childSfi) != 0;
            std::int32_t s                = 0;
            std::int32_t e                = 0;
            const bool   hasRange         = !compiled && hasSource && abi.readUncompiledSourceRange(childSfi, s, e);
            bool         scheduledCompile = false;

            for (std::size_t qi = 0; qi < childQueries.size(); ++qi) {
                const bool wantRecurse = !childQueries[qi].hasChildren.empty();
                if (compiled) {
                    if (wantRecurse) {
                        if (const auto w = JsHook::V8AbiLayout::wrapAddress(isolate, childSfi); !w.IsEmpty()) {
                            pending.push_back(PendingChild{v8::Global<v8::Value>(isolate, w), qi, false});
                        }
                    }
                    continue;
                }
                const auto& sf = childFilters[qi];
                const bool  match =
                        sf.matchAllScripts || !hasSource ||
                        (hasRange &&
                         MatchesSourceFilter(src, sf, static_cast<std::size_t>(s), static_cast<std::size_t>(e)));
                if (match) {
                    if (!scheduledCompile) {
                        if (const auto w = JsHook::V8AbiLayout::wrapAddress(isolate, childSfi); !w.IsEmpty()) {
                            pending.push_back(PendingChild{v8::Global<v8::Value>(isolate, w), qi, true});
                            scheduledCompile = true;
                        }
                    } else if (wantRecurse) {
                        if (const auto w = JsHook::V8AbiLayout::wrapAddress(isolate, childSfi); !w.IsEmpty()) {
                            pending.push_back(PendingChild{v8::Global<v8::Value>(isolate, w), qi, false});
                        }
                    }
                }
            }
        }

        for (auto& item: pending) {
            const auto localSfi = item.sfi.Get(isolate);
            item.sfi.Reset();
            const Addr liveSfi = JsHook::V8AbiLayout::unwrapLocal(localSfi);
            if (!JsHook::V8AbiLayout::isHeapObject(liveSfi)) {
                continue;
            }
            if (item.needsCompile && abi.readSfiBytecodeArrayFast(liveSfi) == 0) {
                if (runtimeIntercept.compileLazySfi(isolate, ctx, liveSfi)) {
                    outNewlyCompiled.emplace_back(isolate, localSfi);
                } else {
                    continue;
                }
            }
            if (!childQueries[item.queryIdx].hasChildren.empty()) {
                materializeLazyChildren(
                        ctx, rootedScript, localSfi, childQueries[item.queryIdx].hasChildren, outNewlyCompiled);
            }
        }
    }

    void materializeLazyRelationalSfis(const v8::Local<v8::Context>        ctx,
                                       const v8::Local<v8::Value>          rootedScript,
                                       const v8::Local<v8::Value>          rootedTargetSfi,
                                       const JsHook::TargetQuery&          query,
                                       std::vector<v8::Global<v8::Value>>& outNewlyCompiled) const {
        if (ctx.IsEmpty() || rootedScript.IsEmpty() || rootedTargetSfi.IsEmpty() ||
            !runtimeIntercept.isCompileLazyHooked() || (!query.enclosing && query.hasChildren.empty())) {
            return;
        }
        if (!query.hasChildren.empty()) {
            materializeLazyChildren(ctx, rootedScript, rootedTargetSfi, query.hasChildren, outNewlyCompiled);
        }
        if (query.enclosing) {
            const Addr scriptAddr = JsHook::V8AbiLayout::unwrapLocal(rootedScript);
            const Addr targetSfi  = JsHook::V8AbiLayout::unwrapLocal(rootedTargetSfi);
            if (const Addr parentSfi = findEnclosingSfi(scriptAddr, targetSfi); parentSfi != 0) {
                if (const auto parentVal = JsHook::V8AbiLayout::wrapAddress(isolate, parentSfi); !parentVal.IsEmpty()) {
                    materializeLazyRelationalSfis(ctx, rootedScript, parentVal, *query.enclosing, outNewlyCompiled);
                }
            }
        }
    }

    void materializeLazyTargetsInScript(const v8::Local<v8::Context> ctx,
                                        const v8::Local<v8::Value>   rootedScript,
                                        const JsHook::TargetQuery&   query,
                                        const SourceFilter&          scriptFilter) {
        if (ctx.IsEmpty() || rootedScript.IsEmpty() || !runtimeIntercept.isCompileLazyHooked() ||
            abi.uncompiledDataStartPosOffset < 0) {
            return;
        }
        Addr scriptAddr = JsHook::V8AbiLayout::unwrapLocal(rootedScript);
        if (!JsHook::V8AbiLayout::isHeapObject(scriptAddr)) {
            return;
        }

        SourceView src{};
        const bool hasRealSource = src.load(isolate, abi, scriptAddr);
        if (hasRealSource && !MatchesSourceFilter(src, scriptFilter)) {
            return;
        }

        const SourceFilter       targetFilter      = ExtractSourceFilter(query, false);
        const SourceFilter&      anchorFilter      = targetFilter.matchAllScripts ? scriptFilter : targetFilter;
        const bool               scanAllUncompiled = !hasRealSource || anchorFilter.matchAllScripts;
        std::vector<std::size_t> hits;
        if (!scanAllUncompiled) {
            CollectAnchorHits(src, anchorFilter, hits, 256);
        }

        std::vector<v8::Global<v8::Value>> newlyCompiled;
        std::vector<Addr>                  sfis;
        for (int depth = 0; depth < 8; ++depth) {
            scriptAddr = JsHook::V8AbiLayout::unwrapLocal(rootedScript);
            if (!JsHook::V8AbiLayout::isHeapObject(scriptAddr)) {
                break;
            }
            JsHook::ScriptCapture::collectSfisFromScriptInto(abi, scriptAddr, sfis);
            std::vector<v8::Global<v8::Value>> toCompile;
            for (const Addr sfi: sfis) {
                if (abi.readSfiBytecodeArrayFast(sfi) != 0) {
                    continue;
                }
                if (scanAllUncompiled) {
                    if (toCompile.size() < 64) {
                        if (const auto w = JsHook::V8AbiLayout::wrapAddress(isolate, sfi); !w.IsEmpty()) {
                            toCompile.emplace_back(isolate, w);
                        }
                    }
                    continue;
                }
                std::int32_t s = 0;
                std::int32_t e = 0;
                if (!abi.readUncompiledSourceRange(sfi, s, e)) {
                    continue;
                }
                for (const std::size_t pos: hits) {
                    if (pos >= static_cast<std::size_t>(s) && pos < static_cast<std::size_t>(e)) {
                        if (const auto w = JsHook::V8AbiLayout::wrapAddress(isolate, sfi); !w.IsEmpty()) {
                            toCompile.emplace_back(isolate, w);
                        }
                        break;
                    }
                }
            }
            if (toCompile.empty()) {
                break;
            }
            bool anyCompiled = false;
            for (auto& gSfi: toCompile) {
                const auto localSfi = gSfi.Get(isolate);
                gSfi.Reset();
                const Addr liveSfi = JsHook::V8AbiLayout::unwrapLocal(localSfi);
                if (JsHook::V8AbiLayout::isHeapObject(liveSfi) && abi.readSfiBytecodeArrayFast(liveSfi) == 0 &&
                    runtimeIntercept.compileLazySfi(isolate, ctx, liveSfi)) {
                    newlyCompiled.emplace_back(isolate, localSfi);
                    anyCompiled = true;
                }
            }
            if (!anyCompiled) {
                break;
            }
        }

        if (query.enclosing || !query.hasChildren.empty()) {
            scriptAddr = JsHook::V8AbiLayout::unwrapLocal(rootedScript);
            if (JsHook::V8AbiLayout::isHeapObject(scriptAddr)) {
                const auto prep = prepareNeedles(query, false);

                std::vector<std::pair<Addr, Addr>> originalBytecodes;
                std::vector<ScriptFunctionMeta>    metas;
                snapshotOriginalBytecodeMap(originalBytecodes);
                JsHook::ScriptCapture::collectSfisFromScriptInto(abi, scriptAddr, sfis);
                buildScriptFunctionMetas(sfis, originalBytecodes, metas);

                std::vector<v8::Global<v8::Value>> candidateSfis;
                for (const auto& m: metas) {
                    if (metaPassesFastPreFilter(
                                m, query, prep.directNeedles, prep.anyNeedles, prep.checkBoilerplates)) {
                        if (auto r = JsHook::IgnitionIrLifter::lift(isolate, abi, table, m.sfi, m.bytecode);
                            r && JsHook::SemanticMatcher::matchesQuery(*r, query, {}, {}, false)) {
                            if (const auto w = JsHook::V8AbiLayout::wrapAddress(isolate, m.sfi); !w.IsEmpty()) {
                                candidateSfis.emplace_back(isolate, w);
                            }
                        }
                    }
                }
                for (auto& gCand: candidateSfis) {
                    const auto localCand = gCand.Get(isolate);
                    gCand.Reset();
                    materializeLazyRelationalSfis(ctx, rootedScript, localCand, query, newlyCompiled);
                }
            }
        }

        notifyWatchersForMaterializedSfis(ctx, rootedScript, newlyCompiled);
    }

    [[nodiscard]] auto matchQueryInScripts(const v8::Local<v8::Context> ctx,
                                           const std::vector<Addr>&     scripts,
                                           const JsHook::TargetQuery&   query,
                                           PreparedNeedles&             prep,
                                           const bool                   stopOnFirst,
                                           const bool materializeLazy = false) -> std::vector<JsHook::FunctionIr> {
        std::vector<JsHook::FunctionIr> matches;
        if (scripts.empty()) {
            return matches;
        }
        v8::LocalVector<v8::Value> matchingScripts(isolate);
        matchingScripts.reserve(scripts.size());
        for (const Addr sc: scripts) {
            if (!JsHook::V8AbiLayout::isHeapObject(sc)) {
                continue;
            }
            if (!query.scriptPattern.empty() &&
                !JsHook::SemanticMatcher::matchesGlob(readScriptNameCached(sc), query.scriptPattern)) {
                continue;
            }
            if (const auto w = JsHook::V8AbiLayout::wrapAddress(isolate, sc); !w.IsEmpty()) {
                matchingScripts.push_back(w);
            }
        }
        if (matchingScripts.empty()) {
            return matches;
        }

        if (materializeLazy) {
            const SourceFilter sourceFilter = ExtractSourceFilter(query, true);
            for (const auto& rootedSc: matchingScripts) {
                materializeLazyTargetsInScript(ctx, rootedSc, query, sourceFilter);
            }
            prep.refreshAddrs();
        }

        std::unordered_set<Addr>           seenSfis;
        auto* const                        seenPtr = matchingScripts.size() > 1 ? &seenSfis : nullptr;
        std::vector<std::pair<Addr, Addr>> originalBytecodes;
        snapshotOriginalBytecodeMap(originalBytecodes);
        std::vector<Addr>               sfisBuf;
        std::vector<ScriptFunctionMeta> metasBuf;
        sfisBuf.reserve(256);
        metasBuf.reserve(256);
        for (const auto& rootedSc: matchingScripts) {
            const Addr scriptAddr = JsHook::V8AbiLayout::unwrapLocal(rootedSc);
            if (!JsHook::V8AbiLayout::isHeapObject(scriptAddr)) {
                continue;
            }
            JsHook::ScriptCapture::collectSfisFromScriptInto(abi, scriptAddr, sfisBuf);
            buildScriptFunctionMetas(sfisBuf, originalBytecodes, metasBuf);
            matchQueryInMetas(metasBuf, query, prep, stopOnFirst, seenPtr, matches);
            if (stopOnFirst && !matches.empty()) {
                return matches;
            }
        }
        return matches;
    }

    void ensureInitialScriptsDiscovered(v8::Local<v8::Context> context) {
        if (capture.isCompilerHooked() || context.IsEmpty()) {
            return;
        }
        const Addr rawCtx = JsHook::V8AbiLayout::unwrapData(context);
        std::erase_if(discoveredContexts, [](const v8::Global<v8::Context>& g) { return g.IsEmpty(); });
        for (const auto& g: discoveredContexts) {
            if (JsHook::V8AbiLayout::readGlobalRaw(g) == rawCtx) {
                return;
            }
        }
        auto& slot = discoveredContexts.emplace_back(isolate, context);
        slot.SetWeak();
        auto scripts = deoptimizer.discoverLiveScripts(isolate, context);
        for (auto& g: scripts) {
            const Addr sc = JsHook::V8AbiLayout::readGlobalRaw(g);
            if (JsHook::V8AbiLayout::isHeapObject(sc)) {
                capture.trackScript(isolate, sc, context);
            }
            g.Reset();
        }
    }

    [[nodiscard]] auto makeInlineResource(const v8::Local<v8::Context> ctx,
                                          const JsHook::TargetQuery&   query,
                                          const JsHook::DetourSpec&    spec,
                                          const bool                   watchFutureScripts,
                                          std::vector<std::uint64_t> installedIds) -> std::shared_ptr<ManagedResource> {
        const bool alreadySatisfied =
                (query.policy == JsHook::MatchPolicy::Unique || query.policy == JsHook::MatchPolicy::First) &&
                !installedIds.empty();
        const bool activeWatch = watchFutureScripts && !alreadySatisfied;

        auto res          = std::make_shared<ManagedResource>();
        res->id           = nextResourceId.fetch_add(1, std::memory_order_acq_rel);
        res->kind         = ResourceKind::InlineDetour;
        res->owner        = spec.owner;
        res->enabled      = spec.enabled;
        res->watching     = activeWatch;
        res->subIds       = std::move(installedIds);
        res->query        = query;
        res->priority     = spec.priority;
        res->nativeDetour = spec.nativeDetour;
        if (!ctx.IsEmpty()) {
            res->hasOwnerContext = true;
            res->weakOwnerContext.Reset(isolate, ctx);
            res->weakOwnerContext.SetWeak();
        }
        if (activeWatch) {
            populateCachedNeedles(*res);
        }
        if (!spec.jsDetour.IsEmpty()) {
            res->jsDetour.Reset(isolate, spec.jsDetour);
        }
        return res;
    }

    [[nodiscard]] auto buildCorpus(const v8::Local<v8::Context>        context,
                                   std::vector<std::pair<Addr, Addr>>& outParentMap)
            -> std::vector<JsHook::FunctionIr> {
        ensureInitialScriptsDiscovered(context);
        const auto                         sfis = capture.collectAllSfis(isolate, abi, context);
        std::vector<std::pair<Addr, Addr>> originalBytecodes;
        snapshotOriginalBytecodeMap(originalBytecodes);
        std::unordered_map<Addr, Addr> origMap;
        origMap.reserve(originalBytecodes.size());
        for (const auto& [ovSfi, ovBc]: originalBytecodes) {
            origMap.emplace(ovSfi, ovBc);
        }
        std::vector<JsHook::FunctionIr> corpus;
        corpus.reserve(sfis.size());
        for (const Addr sfi: sfis) {
            const auto it = origMap.find(sfi);
            const Addr bc = it != origMap.end() ? it->second : 0;
            if (auto r = JsHook::IgnitionIrLifter::lift(isolate, abi, table, sfi, bc)) {
                for (const Addr child: r->childSfis) {
                    outParentMap.emplace_back(child, r->sfi);
                }
                corpus.push_back(std::move(*r));
            }
        }
        return corpus;
    }

    [[nodiscard]] auto materializePatchPlan(const std::shared_ptr<ManagedResource>& res) const -> JsHook::PatchPlan {
        JsHook::PatchPlan plan{};
        plan.owner   = res->owner;
        plan.enabled = res->enabled;
        plan.ops.reserve(res->patchOps.size());
        for (const auto& s: res->patchOps) {
            JsHook::PatchOp op{};
            op.kind          = s.kind;
            op.opIndex       = s.opIndex;
            op.pattern       = s.pattern;
            op.occurrence    = s.occurrence;
            op.matchStr      = s.matchStr;
            op.replaceStr    = s.replaceStr;
            op.matchNum      = s.matchNum;
            op.replaceNum    = s.replaceNum;
            op.boolParam     = s.boolParam;
            op.callDetour    = s.callDetour;
            op.probeCallback = s.probeCallback;
            if (!s.jsCallDetour.IsEmpty())
                op.jsCallDetour = s.jsCallDetour.Get(isolate);
            if (!s.jsProbeCallback.IsEmpty())
                op.jsProbeCallback = s.jsProbeCallback.Get(isolate);
            plan.ops.push_back(std::move(op));
        }
        return plan;
    }

    void onScriptCompiled(v8::Isolate* iso, const Addr scriptAddr, const v8::Local<v8::Context> scriptCtx) {
        if (!isReady() || iso != isolate || activeWatchCount.load(std::memory_order_acquire) == 0) {
            return;
        }
        const Addr rawScriptCtx = scriptCtx.IsEmpty() ? 0 : JsHook::V8AbiLayout::unwrapData(scriptCtx);
        std::vector<std::shared_ptr<ManagedResource>> watchers;
        bool                                          anyScriptPattern = false;
        bool                                          diedAny          = false;
        {
            std::lock_guard lock(mutex);
            for (const auto& [id, res]: resources) {
                if (!res || !res->watching || res->removed || !res->enabled) {
                    continue;
                }
                if (res->hasOwnerContext) {
                    const Addr rawOwner = JsHook::V8AbiLayout::readGlobalRaw(res->weakOwnerContext);
                    if (rawOwner == 0) {
                        res->watching = false;
                        diedAny       = true;
                        continue;
                    }
                    if (rawScriptCtx != 0 && rawOwner != rawScriptCtx) {
                        continue;
                    }
                }
                if ((res->query.policy == JsHook::MatchPolicy::Unique ||
                     res->query.policy == JsHook::MatchPolicy::First) &&
                    !res->subIds.empty()) {
                    res->watching = false;
                    diedAny       = true;
                    continue;
                }
                if (!res->query.scriptPattern.empty()) {
                    anyScriptPattern = true;
                }
                watchers.push_back(res);
            }
            if (diedAny) {
                refreshActiveWatchCountLocked();
                rebuildLazyWatchIndexLocked();
            }
        }
        if (watchers.empty()) {
            return;
        }

        const v8::HandleScope scope(iso);
        const auto            context = resolveContext(scriptCtx);
        if (context.IsEmpty()) {
            return;
        }
        const v8::Context::Scope ctxScope(context);

        const auto rootedScript = JsHook::V8AbiLayout::wrapAddress(iso, scriptAddr);
        if (rootedScript.IsEmpty()) {
            return;
        }

        std::string scriptName;
        if (anyScriptPattern) {
            scriptName = readScriptNameCached(JsHook::V8AbiLayout::unwrapLocal(rootedScript));
            std::erase_if(watchers, [&](const std::shared_ptr<ManagedResource>& res) {
                return !res->query.scriptPattern.empty() &&
                       !JsHook::SemanticMatcher::matchesGlob(scriptName, res->query.scriptPattern);
            });
            if (watchers.empty()) {
                return;
            }
        }

        std::vector<std::pair<Addr, Addr>> originalBytecodes;
        std::vector<Addr>                  sfisBuf;
        std::vector<ScriptFunctionMeta>    metasBuf;
        auto                               rebuildMetas = [&](const Addr curScript) -> bool {
            metasBuf.clear();
            snapshotOriginalBytecodeMap(originalBytecodes);
            JsHook::ScriptCapture::collectSfisFromScriptInto(abi, curScript, sfisBuf);
            buildScriptFunctionMetas(sfisBuf, originalBytecodes, metasBuf);
            return !metasBuf.empty();
        };

        bool anySatisfied = false;
        if (rebuildMetas(JsHook::V8AbiLayout::unwrapLocal(rootedScript))) {
            bool sfisStale = false;

            for (const auto& res: watchers) {
                {
                    std::lock_guard lock(mutex);
                    if (!isResourceActivelyWatchingLocked(*res)) {
                        continue;
                    }
                }
                if (sfisStale) {
                    const Addr liveScript = JsHook::V8AbiLayout::unwrapLocal(rootedScript);
                    if (!JsHook::V8AbiLayout::isHeapObject(liveScript) || !rebuildMetas(liveScript)) {
                        break;
                    }
                    sfisStale = false;
                }

                const auto                      prep = materializeCachedNeedles(*res);
                std::vector<JsHook::FunctionIr> matchedFns;
                matchQueryInMetas(metasBuf,
                                  res->query,
                                  prep,
                                  res->query.policy == JsHook::MatchPolicy::First,
                                  nullptr,
                                  matchedFns);
                if (matchedFns.empty()) {
                    continue;
                }
                if (res->query.policy == JsHook::MatchPolicy::Unique && matchedFns.size() > 1) {
                    continue;
                }

                std::vector<v8::Global<v8::Value>> rootedSfis;
                rootedSfis.reserve(matchedFns.size());
                for (const auto& fn: matchedFns) {
                    rootedSfis.emplace_back(iso, JsHook::V8AbiLayout::wrapAddress(iso, fn.sfi));
                }

                for (auto& gSfi: rootedSfis) {
                    const Addr liveSfi = JsHook::V8AbiLayout::unwrapLocal(gSfi.Get(iso));
                    gSfi.Reset();
                    if (!JsHook::V8AbiLayout::isHeapObject(liveSfi)) {
                        continue;
                    }
                    sfisStale = true;
                    if (res->kind == ResourceKind::InlineDetour) {
                        JsHook::DetourSpec spec{};
                        spec.owner        = res->owner;
                        spec.priority     = res->priority;
                        spec.enabled      = res->enabled;
                        spec.nativeDetour = res->nativeDetour;
                        spec.ownerContext =
                                res->hasOwnerContext ? res->weakOwnerContext.Get(iso) : v8::Local<v8::Context>{};
                        if (!res->jsDetour.IsEmpty()) {
                            spec.jsDetour = res->jsDetour.Get(iso);
                        }
                        if (auto id = trampolineManager.addDetour(context, liveSfi, spec, {}, false)) {
                            bool rollback = false;
                            {
                                std::lock_guard lock(mutex);
                                if (res->removed) {
                                    rollback = true;
                                } else {
                                    res->subIds.push_back(*id);
                                    if (res->query.policy == JsHook::MatchPolicy::First ||
                                        res->query.policy == JsHook::MatchPolicy::Unique) {
                                        res->watching = false;
                                        anySatisfied  = true;
                                    }
                                }
                            }
                            if (rollback) {
                                (void) trampolineManager.removeDetour(context, *id);
                                break;
                            }
                        }
                    } else {
                        const auto plan = materializePatchPlan(res);
                        if (auto id = rewriter.addPatch(context, liveSfi, plan, {}, false)) {
                            bool rollback = false;
                            {
                                std::lock_guard lock(mutex);
                                if (res->removed) {
                                    rollback = true;
                                } else {
                                    res->subIds.push_back(*id);
                                    if (res->query.policy == JsHook::MatchPolicy::First ||
                                        res->query.policy == JsHook::MatchPolicy::Unique) {
                                        res->watching = false;
                                        anySatisfied  = true;
                                    }
                                }
                            }
                            if (rollback) {
                                (void) rewriter.removePatch(context, *id);
                                break;
                            }
                        }
                    }
                }
            }
        }

        if (anySatisfied) {
            std::lock_guard lock(mutex);
            refreshActiveWatchCountLocked();
            rebuildLazyWatchIndexLocked();
        }

        if (runtimeIntercept.isCompileLazyHooked()) {
            const Addr liveScript = JsHook::V8AbiLayout::unwrapLocal(rootedScript);
            if (JsHook::V8AbiLayout::isHeapObject(liveScript)) {
                std::vector<std::shared_ptr<ManagedResource>> remainingWatchers;
                {
                    std::lock_guard lock(mutex);
                    for (const auto& res: watchers) {
                        if (res && isResourceActivelyWatchingLocked(*res)) {
                            remainingWatchers.push_back(res);
                        }
                    }
                }
                if (!remainingWatchers.empty()) {
                    screenScriptForWatchers(liveScript, remainingWatchers, scriptName);
                }
            }
        }
    }

    void notifyWatchersForMaterializedSfis(const v8::Local<v8::Context>        ctx,
                                           const v8::Local<v8::Value>          rootedScript,
                                           std::vector<v8::Global<v8::Value>>& compiledSfis) {
        if (compiledSfis.empty()) {
            return;
        }
        const bool hasWatchers = isReady() && activeWatchCount.load(std::memory_order_acquire) > 0 && !ctx.IsEmpty() &&
                                 !rootedScript.IsEmpty();
        for (auto& gSfi: compiledSfis) {
            const auto localSfi = gSfi.Get(isolate);
            gSfi.Reset();
            if (hasWatchers && !localSfi.IsEmpty()) {
                (void) matchWatchersOnCompiledSfi(isolate, ctx, {}, localSfi, rootedScript, false);
            }
        }
        compiledSfis.clear();
    }

    [[nodiscard]] bool matchWatchersOnCompiledSfi(v8::Isolate*                  iso,
                                                  const v8::Local<v8::Context>  ctx,
                                                  const v8::Local<v8::Function> fn,
                                                  const v8::Local<v8::Value>    sfiVal,
                                                  const v8::Local<v8::Value>    rootedScript,
                                                  const bool                    allowNotifyMaterialized) {
        const Addr scriptAddr = JsHook::V8AbiLayout::unwrapLocal(rootedScript);
        if (!JsHook::V8AbiLayout::isHeapObject(scriptAddr)) {
            return false;
        }
        const std::int32_t scriptId = abi.readScriptIdFast(scriptAddr);

        bool needsInitialScreen = false;
        {
            std::lock_guard lock(mutex);
            needsInitialScreen = scriptId >= 0 && !screenedScriptIds.contains(scriptId);
        }
        if (needsInitialScreen) {
            capture.trackScript(iso, scriptAddr, ctx, false);
            std::vector<std::shared_ptr<ManagedResource>> allActive;
            {
                std::lock_guard lock(mutex);
                for (const auto& res: resources | std::views::values) {
                    if (res && isResourceActivelyWatchingLocked(*res)) {
                        allActive.push_back(res);
                    }
                }
            }
            screenScriptForWatchers(JsHook::V8AbiLayout::unwrapLocal(rootedScript), allActive);
        }

        const Addr                                    rawCtx = JsHook::V8AbiLayout::unwrapData(ctx);
        std::vector<std::shared_ptr<ManagedResource>> candidates;
        {
            std::lock_guard lock(mutex);
            auto            addById = [&](const ResourceId id) {
                const auto it = resources.find(id);
                if (it == resources.end() || !it->second || !isResourceActivelyWatchingLocked(*it->second)) {
                    return;
                }
                const auto& res = it->second;
                if (res->hasOwnerContext) {
                    const Addr rawOwner = JsHook::V8AbiLayout::readGlobalRaw(res->weakOwnerContext);
                    if (rawOwner != 0 && rawCtx != 0 && rawOwner != rawCtx) {
                        return;
                    }
                }
                if (std::ranges::find(candidates, res) == candidates.end()) {
                    candidates.push_back(res);
                }
            };
            if (scriptId >= 0) {
                if (const auto it = lazyWatchByScriptId.find(scriptId); it != lazyWatchByScriptId.end()) {
                    for (const auto id: it->second) {
                        addById(id);
                    }
                }
            }
            for (const auto id: lazyWatchAllScripts) {
                addById(id);
            }
        }
        if (candidates.empty()) {
            return false;
        }

        bool                               installedAny = false;
        bool                               anySatisfied = false;
        std::vector<v8::Global<v8::Value>> materializedSfis;
        std::vector<std::pair<Addr, Addr>> originalBytecodes;
        ScriptFunctionMeta                 singleMeta{};
        std::string                        cachedScriptName;
        bool                               readScriptName = false;
        bool                               metaValid      = false;
        std::optional<JsHook::FunctionIr>  cachedIr;

        for (const auto& res: candidates) {
            const Addr liveSfi = JsHook::V8AbiLayout::unwrapLocal(sfiVal);
            if (!JsHook::V8AbiLayout::isHeapObject(liveSfi)) {
                break;
            }
            if (!res->query.scriptPattern.empty()) {
                if (!readScriptName) {
                    cachedScriptName = readScriptNameCached(JsHook::V8AbiLayout::unwrapLocal(rootedScript), scriptId);
                    readScriptName   = true;
                }
                if (!JsHook::SemanticMatcher::matchesGlob(cachedScriptName, res->query.scriptPattern)) {
                    continue;
                }
            }

            if (!metaValid) {
                if (!buildSingleSfiMeta(liveSfi, singleMeta)) {
                    break;
                }
                metaValid = true;
            }

            if (!metaPassesCachedPreFilter(singleMeta,
                                           res->query,
                                           res->cachedDirectNeedles,
                                           res->cachedAnyNeedles,
                                           res->cachedCheckBoilerplates)) {
                continue;
            }

            if (!cachedIr) {
                auto irRes = JsHook::IgnitionIrLifter::lift(iso, abi, table, liveSfi, singleMeta.bytecode);
                if (!irRes) {
                    break;
                }
                cachedIr.emplace(std::move(*irRes));
            }

            bool matched = false;
            if (!res->query.enclosing && res->query.hasChildren.empty()) {
                matched = JsHook::SemanticMatcher::matchesQuery(*cachedIr, res->query);
            } else if (JsHook::SemanticMatcher::matchesQuery(*cachedIr, res->query, {}, {}, false)) {
                materializeLazyRelationalSfis(ctx, rootedScript, sfiVal, res->query, materializedSfis);
                metaValid = false;
                cachedIr.reset();
                const Addr liveScriptNow = JsHook::V8AbiLayout::unwrapLocal(rootedScript);
                const Addr liveSfiNow    = JsHook::V8AbiLayout::unwrapLocal(sfiVal);
                if (JsHook::V8AbiLayout::isHeapObject(liveScriptNow) && JsHook::V8AbiLayout::isHeapObject(liveSfiNow)) {
                    snapshotOriginalBytecodeMap(originalBytecodes);
                    std::vector<Addr>               scriptSfis;
                    std::vector<ScriptFunctionMeta> scriptMetas;
                    JsHook::ScriptCapture::collectSfisFromScriptInto(abi, liveScriptNow, scriptSfis);
                    buildScriptFunctionMetas(scriptSfis, originalBytecodes, scriptMetas);

                    if (auto freshIr = JsHook::IgnitionIrLifter::lift(
                                iso, abi, table, liveSfiNow, resolveSemanticBytecode(liveSfiNow))) {
                        std::vector<JsHook::FunctionIr> seedIrs;
                        seedIrs.push_back(std::move(*freshIr));
                        std::vector<JsHook::FunctionIr>    neighborhoodCorpus;
                        std::vector<std::pair<Addr, Addr>> neighborhoodParentMap;
                        buildRelationalNeighborhood(
                                scriptMetas, seedIrs, res->query, neighborhoodCorpus, neighborhoodParentMap);
                        if (!neighborhoodCorpus.empty()) {
                            matched = JsHook::SemanticMatcher::matchesQuery(
                                    neighborhoodCorpus[0], res->query, neighborhoodCorpus, neighborhoodParentMap);
                        }
                    }
                }
            }

            if (!matched) {
                continue;
            }

            const Addr targetSfiNow = JsHook::V8AbiLayout::unwrapLocal(sfiVal);
            if (!JsHook::V8AbiLayout::isHeapObject(targetSfiNow)) {
                break;
            }

            if (res->kind == ResourceKind::InlineDetour) {
                JsHook::DetourSpec spec{};
                spec.owner        = res->owner;
                spec.priority     = res->priority;
                spec.enabled      = res->enabled;
                spec.nativeDetour = res->nativeDetour;
                spec.ownerContext = res->hasOwnerContext ? res->weakOwnerContext.Get(iso) : v8::Local<v8::Context>{};
                if (!res->jsDetour.IsEmpty()) {
                    spec.jsDetour = res->jsDetour.Get(iso);
                }
                if (auto id = trampolineManager.addDetour(ctx, targetSfiNow, spec, fn, false)) {
                    metaValid = false;
                    cachedIr.reset();
                    bool rollback = false;
                    {
                        std::lock_guard lock(mutex);
                        if (res->removed) {
                            rollback = true;
                        } else {
                            res->subIds.push_back(*id);
                            installedAny = true;
                            if (res->query.policy == JsHook::MatchPolicy::First ||
                                res->query.policy == JsHook::MatchPolicy::Unique) {
                                res->watching = false;
                                anySatisfied  = true;
                            }
                        }
                    }
                    if (rollback) {
                        (void) trampolineManager.removeDetour(ctx, *id);
                    }
                }
            } else {
                const auto plan = materializePatchPlan(res);
                if (auto id = rewriter.addPatch(ctx, targetSfiNow, plan, fn, false)) {
                    metaValid = false;
                    cachedIr.reset();
                    bool rollback = false;
                    {
                        std::lock_guard lock(mutex);
                        if (res->removed) {
                            rollback = true;
                        } else {
                            res->subIds.push_back(*id);
                            installedAny = true;
                            if (res->query.policy == JsHook::MatchPolicy::First ||
                                res->query.policy == JsHook::MatchPolicy::Unique) {
                                res->watching = false;
                                anySatisfied  = true;
                            }
                        }
                    }
                    if (rollback) {
                        (void) rewriter.removePatch(ctx, *id);
                    }
                }
            }
        }

        if (anySatisfied) {
            std::lock_guard lock(mutex);
            refreshActiveWatchCountLocked();
            rebuildLazyWatchIndexLocked();
        }
        if (allowNotifyMaterialized) {
            notifyWatchersForMaterializedSfis(ctx, rootedScript, materializedSfis);
        } else {
            for (auto& g: materializedSfis) {
                g.Reset();
            }
        }
        return installedAny;
    }

    [[nodiscard]] bool onFunctionLazyCompiled(v8::Isolate* iso, const Addr fnAddr, const Addr sfiAddr) {
        if (!isReady() || iso != isolate || activeWatchCount.load(std::memory_order_acquire) == 0) {
            return false;
        }
        const v8::HandleScope hs(iso);
        const auto            fnVal  = JsHook::V8AbiLayout::wrapAddress(iso, fnAddr);
        const auto            sfiVal = JsHook::V8AbiLayout::wrapAddress(iso, sfiAddr);
        if (fnVal.IsEmpty() || !fnVal->IsFunction() || sfiVal.IsEmpty()) {
            return false;
        }
        const auto fn = fnVal.As<v8::Function>();

        v8::Local<v8::Context> ctx;
        if (!fn->GetCreationContext().ToLocal(&ctx) || ctx.IsEmpty()) {
            ctx = resolveContext({});
        }
        if (ctx.IsEmpty()) {
            return false;
        }
        const v8::Context::Scope ctxScope(ctx);
        const v8::TryCatch       tc(iso);

        const Addr scriptAddr = abi.readSfiScript(JsHook::V8AbiLayout::unwrapLocal(sfiVal));
        if (!JsHook::V8AbiLayout::isHeapObject(scriptAddr)) {
            return false;
        }
        const auto rootedScript = JsHook::V8AbiLayout::wrapAddress(iso, scriptAddr);
        return matchWatchersOnCompiledSfi(iso, ctx, fn, sfiVal, rootedScript, true);
    }
};

JsHookRuntime::JsHookRuntime() : mImpl(std::make_unique<Impl>()) {}

JsHookRuntime::~JsHookRuntime() {
    detachIsolate();
    if (gCurrentRuntime.load(std::memory_order_acquire) == this) {
        gCurrentRuntime.store(nullptr, std::memory_order_release);
    }
    if (Utils::System::IsProcessShuttingDown()) {
        (void) mImpl.release();
    }
}

auto JsHookRuntime::Current() noexcept -> JsHookRuntime* {
    return gCurrentRuntime.load(std::memory_order_acquire);
}

void JsHookRuntime::SetCurrent(JsHookRuntime* instance) noexcept {
    gCurrentRuntime.store(instance, std::memory_order_release);
}

auto JsHookRuntime::onLoad() -> Expected<void> {
    SetCurrent(this);
    return {};
}

auto JsHookRuntime::onUnload() -> Expected<void> {
    detachIsolate();
    if (gCurrentRuntime.load(std::memory_order_acquire) == this) {
        gCurrentRuntime.store(nullptr, std::memory_order_release);
    }
    return {};
}

auto JsHookRuntime::onEnable() -> Expected<void> {
    return {};
}

auto JsHookRuntime::onDisable() -> Expected<void> {
    detachIsolate();
    return {};
}

auto JsHookRuntime::ensureAttached(v8::Isolate*                 isolate,
                                   const v8::Local<v8::Context> context,
                                   const bool                   installCompilerHooks) -> Expected<void> {
    if (isolate == nullptr || context.IsEmpty()) {
        return Unexpected(MakeRuntimeError("JsHookRuntime::ensureAttached: isolate or context is null",
                                           CommonErrorCode::InvalidArgument));
    }
    if (mImpl->isReady()) {
        if (mImpl->isolate == isolate) {
            return {};
        }
        return Unexpected(MakeRuntimeError("JsHookRuntime is already attached to a different V8 isolate",
                                           CommonErrorCode::InvalidState));
    }

    const v8::HandleScope    scope(isolate);
    const v8::Context::Scope ctxScope(context);

    auto abiRes = JsHook::V8AbiProbe::calibrate(isolate, context);
    if (!abiRes)
        return Unexpected(abiRes.error());
    auto tblRes = JsHook::IgnitionTable::calibrate(isolate, context, *abiRes);
    if (!tblRes)
        return Unexpected(tblRes.error());

    mImpl->isolate = isolate;
    mImpl->defaultContext.Reset(isolate, context);
    mImpl->defaultContext.SetWeak();
    mImpl->abi   = std::move(*abiRes);
    mImpl->table = std::move(*tblRes);

    mImpl->deoptimizer.attach(isolate, &mImpl->abi);

    if (auto r = mImpl->trampolineManager.initialize(
                isolate, context, &mImpl->abi, &mImpl->deoptimizer, &mImpl->table, false);
        !r) {
        mImpl->deoptimizer.detach();
        mImpl->defaultContext.Reset();
        mImpl->isolate = nullptr;
        return Unexpected(r.error());
    }

    if (auto r = mImpl->rewriter.initialize(
                isolate, context, &mImpl->abi, &mImpl->table, &mImpl->deoptimizer, &mImpl->trampolineManager, true);
        !r) {
        mImpl->trampolineManager.shutdown();
        mImpl->deoptimizer.detach();
        mImpl->defaultContext.Reset();
        mImpl->isolate = nullptr;
        return Unexpected(r.error());
    }
    mImpl->trampolineManager.markDispatchTenured();

    (void) mImpl->runtimeIntercept.attach(
            isolate,
            context,
            &mImpl->abi,
            &mImpl->deoptimizer,
            &mImpl->table,
            [impl = mImpl.get()](const std::int32_t scriptId) { return impl->shouldInspectLazyScript(scriptId); },
            [impl = mImpl.get()](v8::Isolate* iso, const Addr fnAddr, const Addr sfiAddr) {
                return impl->onFunctionLazyCompiled(iso, fnAddr, sfiAddr);
            });

    mImpl->capture.attachIsolate(
            isolate,
            &mImpl->abi,
            [impl = mImpl.get()](v8::Isolate* iso, const Addr scriptAddr, const v8::Local<v8::Context> scriptCtx) {
                impl->onScriptCompiled(iso, scriptAddr, scriptCtx);
            });
    if (installCompilerHooks) {
        (void) mImpl->capture.installCompilerHooks();
    }

    mImpl->aliveFlag = std::make_shared<std::atomic<bool>>(true);
    mImpl->ready.store(true, std::memory_order_release);
    SetCurrent(this);
    return {};
}

void JsHookRuntime::detachIsolate() const noexcept {
    if (!mImpl) {
        return;
    }
    if (mImpl->aliveFlag) {
        mImpl->aliveFlag->store(false, std::memory_order_release);
    }
    if (!mImpl->ready.exchange(false, std::memory_order_acq_rel)) {
        return;
    }
    if (Utils::System::IsProcessShuttingDown()) {
        mImpl->activeWatchCount.store(0, std::memory_order_release);
        mImpl->hasLazyWatchAll.store(false, std::memory_order_release);
        mImpl->isolate = nullptr;
        return;
    }
    mImpl->runtimeIntercept.detach();
    mImpl->capture.uninstallCompilerHooks();
    if (mImpl->isolate != nullptr) {
        mImpl->capture.detachIsolate(mImpl->isolate);
    }
    {
        std::lock_guard lock(mImpl->mutex);
        for (auto& res: mImpl->resources | std::views::values) {
            if (res) {
                res->removed  = true;
                res->watching = false;
                ResetManagedResourceHandles(*res);
            }
        }
        mImpl->resources.clear();
        mImpl->lazyWatchByScriptId.clear();
        mImpl->lazyWatchAllScripts.clear();
        mImpl->screenedScriptIds.clear();
        mImpl->scriptNameCache.clear();
        mImpl->activeWatchCount.store(0, std::memory_order_release);
        mImpl->hasLazyWatchAll.store(false, std::memory_order_release);
        mImpl->lazyWatchIndexGen.fetch_add(1, std::memory_order_release);
    }
    mImpl->rewriter.shutdown();
    mImpl->trampolineManager.shutdown();
    mImpl->deoptimizer.detach();
    mImpl->defaultContext.Reset();
    for (auto& g: mImpl->discoveredContexts) {
        g.Reset();
    }
    mImpl->discoveredContexts.clear();
    mImpl->isolate = nullptr;
}

bool JsHookRuntime::isReady() const noexcept {
    return mImpl && mImpl->isReady();
}

bool JsHookRuntime::isLazyCompileHooked() const noexcept {
    return mImpl && mImpl->isReady() && mImpl->runtimeIntercept.isCompileLazyHooked();
}

bool JsHookRuntime::isBaselineGuardHooked() const noexcept {
    return mImpl && mImpl->isReady() && mImpl->runtimeIntercept.isInstallBaselineHooked();
}

auto JsHookRuntime::status() const -> JsHookRuntimeStatus {
    JsHookRuntimeStatus st{};
    if (!mImpl || !mImpl->isReady()) {
        return st;
    }
    st.ready               = true;
    st.compilerHooked      = mImpl->capture.isCompilerHooked();
    st.completeSizeTable   = mImpl->table.hasCompleteSizeTable();
    st.calibratedSemantics = mImpl->table.calibratedSemanticCount();
    st.trackedScripts      = mImpl->capture.snapshotLiveScripts(mImpl->isolate).size();
    st.hookedSfis          = mImpl->trampolineManager.activeHookedFunctionCount();
    st.activeDetours       = mImpl->trampolineManager.totalDetourCount();
    st.activePatches       = mImpl->rewriter.activePatchCount();
    st.abiSummary          = mImpl->abi.summary();
    {
        std::lock_guard lock(mImpl->mutex);
        for (const auto& [id, res]: mImpl->resources) {
            if (res && Impl::isResourceActivelyWatchingLocked(*res)) {
                ++st.activeWatches;
            }
        }
    }
    return st;
}

auto JsHookRuntime::discoverScripts(const v8::Local<v8::Context> context) const -> std::size_t {
    if (!mImpl || !mImpl->isReady()) {
        return 0;
    }
    const v8::HandleScope scope(mImpl->isolate);
    const auto            ctx = mImpl->resolveContext(context);
    if (ctx.IsEmpty()) {
        return 0;
    }
    const Addr rawCtx = JsHook::V8AbiLayout::unwrapData(ctx);
    std::erase_if(mImpl->discoveredContexts, [](const v8::Global<v8::Context>& g) { return g.IsEmpty(); });
    bool seenCtx = false;
    for (const auto& g: mImpl->discoveredContexts) {
        if (JsHook::V8AbiLayout::readGlobalRaw(g) == rawCtx) {
            seenCtx = true;
            break;
        }
    }
    if (!seenCtx) {
        auto& slot = mImpl->discoveredContexts.emplace_back(mImpl->isolate, ctx);
        slot.SetWeak();
    }
    auto        scripts = mImpl->deoptimizer.discoverLiveScripts(mImpl->isolate, ctx);
    std::size_t count   = 0;
    for (auto& g: scripts) {
        const Addr sc = JsHook::V8AbiLayout::readGlobalRaw(g);
        if (JsHook::V8AbiLayout::isHeapObject(sc)) {
            mImpl->capture.trackScript(mImpl->isolate, sc, ctx);
            ++count;
        }
        g.Reset();
    }
    return count;
}

auto JsHookRuntime::search(const v8::Local<v8::Context> context, const JsHook::TargetQuery& query) const
        -> Expected<std::vector<JsHook::FunctionIr>> {
    if (!mImpl || !mImpl->isReady()) {
        return Unexpected(MakeRuntimeError("JsHookRuntime is not attached to a V8 isolate"));
    }
    const v8::HandleScope scope(mImpl->isolate);
    const auto            ctx = mImpl->resolveContext(context);
    mImpl->ensureInitialScriptsDiscovered(ctx);
    auto       prep    = mImpl->prepareNeedles(query);
    const auto scripts = mImpl->capture.snapshotLiveScripts(mImpl->isolate, ctx);
    return mImpl->matchQueryInScripts(ctx, scripts, query, prep, false, true);
}

auto JsHookRuntime::inspectFunction(const v8::Local<v8::Context> context, const v8::Local<v8::Function> fn) const
        -> Expected<JsHook::InspectReport> {
    if (!mImpl || !mImpl->isReady()) {
        return Unexpected(MakeRuntimeError("JsHookRuntime is not attached to a V8 isolate"));
    }
    const v8::HandleScope scope(mImpl->isolate);
    auto                  sfiRes = mImpl->extractJsFunctionSfi(fn, "JsHookRuntime::inspectFunction");
    if (!sfiRes) {
        return Unexpected(sfiRes.error());
    }
    const auto ctx = mImpl->resolveContext(context);
    mImpl->capture.trackFunction(mImpl->isolate, fn);

    Addr sfi = *sfiRes;
    if (mImpl->abi.readSfiBytecodeArrayFast(sfi) == 0 && !ctx.IsEmpty()) {
        (void) mImpl->runtimeIntercept.compileLazyFunction(mImpl->isolate, ctx, fn);
        sfi = mImpl->abi.readJsFunctionSfi(JsHook::V8AbiLayout::unwrapLocal(fn));
    }
    auto irRes = JsHook::IgnitionIrLifter::lift(
            mImpl->isolate, mImpl->abi, mImpl->table, sfi, mImpl->resolveSemanticBytecode(sfi));
    if (!irRes) {
        return Unexpected(irRes.error());
    }

    std::vector<std::pair<Addr, Addr>> parentMap;
    const auto                         corpus = mImpl->buildCorpus(ctx, parentMap);
    const auto                         sig    = JsHook::SemanticMatcher::suggestUniqueSignature(*irRes, corpus);
    std::size_t                        hits   = 0;
    for (const auto& c: corpus) {
        if (JsHook::SemanticMatcher::matchesQuery(c, sig, corpus, parentMap))
            ++hits;
    }

    JsHook::InspectReport report{};
    report.ir                 = std::move(*irRes);
    report.irText             = JsHook::IgnitionIrLifter::formatText(report.ir);
    report.suggestedSignature = sig;
    report.corpusSize         = corpus.size();
    report.signatureIsUnique  = hits == 1;
    return report;
}

auto JsHookRuntime::inspectQuery(const v8::Local<v8::Context> context, const JsHook::TargetQuery& query) const
        -> Expected<JsHook::InspectReport> {
    if (!mImpl || !mImpl->isReady()) {
        return Unexpected(MakeRuntimeError("JsHookRuntime is not attached to a V8 isolate"));
    }
    const v8::HandleScope scope(mImpl->isolate);
    const auto            ctx = mImpl->resolveContext(context);
    mImpl->ensureInitialScriptsDiscovered(ctx);
    {
        const auto                        scripts = mImpl->capture.snapshotLiveScripts(mImpl->isolate, ctx);
        const auto                        sf      = ExtractSourceFilter(query, true);
        std::vector<v8::Local<v8::Value>> rooted;
        rooted.reserve(scripts.size());
        for (const Addr sc: scripts) {
            if (const auto w = JsHook::V8AbiLayout::wrapAddress(mImpl->isolate, sc); !w.IsEmpty()) {
                rooted.push_back(w);
            }
        }
        for (const auto& rSc: rooted) {
            if (!query.scriptPattern.empty()) {
                const Addr scAddr = JsHook::V8AbiLayout::unwrapLocal(rSc);
                if (!JsHook::V8AbiLayout::isHeapObject(scAddr) ||
                    !JsHook::SemanticMatcher::matchesGlob(mImpl->abi.readScriptName(mImpl->isolate, scAddr),
                                                          query.scriptPattern)) {
                    continue;
                }
            }
            mImpl->materializeLazyTargetsInScript(ctx, rSc, query, sf);
        }
    }
    std::vector<std::pair<Addr, Addr>> parentMap;
    const auto                         corpus = mImpl->buildCorpus(ctx, parentMap);

    const JsHook::FunctionIr* target = nullptr;
    for (const auto& fn: corpus) {
        if (JsHook::SemanticMatcher::matchesQuery(fn, query, corpus, parentMap)) {
            target = &fn;
            break;
        }
    }
    if (target == nullptr) {
        return Unexpected(
                MakeRuntimeError("JsHookRuntime::inspectQuery: no matching function found", CommonErrorCode::NotFound));
    }

    const auto  sig  = JsHook::SemanticMatcher::suggestUniqueSignature(*target, corpus);
    std::size_t hits = 0;
    for (const auto& c: corpus) {
        if (JsHook::SemanticMatcher::matchesQuery(c, sig, corpus, parentMap))
            ++hits;
    }

    JsHook::InspectReport report{};
    report.ir                 = *target;
    report.irText             = JsHook::IgnitionIrLifter::formatText(*target);
    report.suggestedSignature = sig;
    report.corpusSize         = corpus.size();
    report.signatureIsUnique  = (hits == 1);
    return report;
}

auto JsHookRuntime::createInlineHook(const v8::Local<v8::Context>  context,
                                     const v8::Local<v8::Function> targetFn,
                                     const JsHook::DetourSpec&     spec) const -> Expected<ResourceId> {
    if (!mImpl || !mImpl->isReady()) {
        return Unexpected(MakeRuntimeError("JsHookRuntime is not attached to a V8 isolate"));
    }
    const v8::HandleScope scope(mImpl->isolate);
    auto                  sfiRes = mImpl->extractJsFunctionSfi(targetFn, "JsHookRuntime::createInlineHook");
    if (!sfiRes) {
        return Unexpected(sfiRes.error());
    }
    const auto ctx = mImpl->resolveContext(context);
    mImpl->capture.trackFunction(mImpl->isolate, targetFn);

    Addr       sfi     = *sfiRes;
    const bool wasLazy = mImpl->abi.readSfiBytecodeArrayFast(sfi) == 0;
    if (wasLazy && !ctx.IsEmpty()) {
        (void) mImpl->runtimeIntercept.compileLazyFunction(mImpl->isolate, ctx, targetFn);
        sfi = mImpl->abi.readJsFunctionSfi(JsHook::V8AbiLayout::unwrapLocal(targetFn));
    }
    auto sub = mImpl->trampolineManager.addDetour(ctx, sfi, spec, targetFn, !wasLazy);
    if (!sub) {
        return Unexpected(sub.error());
    }

    auto res      = std::make_shared<ManagedResource>();
    res->id       = mImpl->nextResourceId.fetch_add(1, std::memory_order_acq_rel);
    res->kind     = ResourceKind::InlineDetour;
    res->owner    = spec.owner;
    res->enabled  = spec.enabled;
    res->watching = false;
    res->subIds.push_back(*sub);

    std::lock_guard lock(mImpl->mutex);
    mImpl->resources.emplace(res->id, res);
    return res->id;
}

auto JsHookRuntime::createInlineHook(const v8::Local<v8::Context> context,
                                     const JsHook::TargetQuery&   query,
                                     const JsHook::DetourSpec&    spec,
                                     const bool                   watchFutureScripts) const -> Expected<ResourceId> {
    if (!mImpl || !mImpl->isReady()) {
        return Unexpected(MakeRuntimeError("JsHookRuntime is not attached to a V8 isolate"));
    }
    const v8::HandleScope scope(mImpl->isolate);
    const auto            ctx = mImpl->resolveContext(context);
    mImpl->ensureInitialScriptsDiscovered(ctx);
    auto       prep       = mImpl->prepareNeedles(query);
    const auto scripts    = mImpl->capture.snapshotLiveScripts(mImpl->isolate, ctx);
    const auto matchedIrs = mImpl->matchQueryInScripts(
            ctx, scripts, query, prep, query.policy == JsHook::MatchPolicy::First, !watchFutureScripts);

    if (query.policy == JsHook::MatchPolicy::Unique && matchedIrs.size() > 1) {
        return Unexpected(MakeRuntimeError(std::format(
                "JsHookRuntime::createInlineHook: query '{}' matched {} functions (expected Unique=1); candidates: {}",
                query.label,
                matchedIrs.size(),
                FormatTopKCandidates(matchedIrs))));
    }
    if (matchedIrs.empty() && !watchFutureScripts) {
        return Unexpected(MakeRuntimeError(
                std::format("JsHookRuntime::createInlineHook: no live function matched query '{}'", query.label),
                CommonErrorCode::NotFound));
    }

    std::vector<v8::Global<v8::Value>> rooted;
    rooted.reserve(matchedIrs.size());
    for (const auto& fn: matchedIrs) {
        rooted.emplace_back(mImpl->isolate, JsHook::V8AbiLayout::wrapAddress(mImpl->isolate, fn.sfi));
    }

    std::unordered_set<Addr> batchDeoptedSfis;
    if (spec.enabled && rooted.size() > 1 && !ctx.IsEmpty()) {
        mImpl->deoptimizer.drainPendingBaselineInstall(mImpl->isolate, ctx);
        std::vector<Addr> batchSfis;
        batchSfis.reserve(rooted.size());
        for (const auto& gSfi: rooted) {
            if (const Addr a = JsHook::V8AbiLayout::unwrapLocal(gSfi.Get(mImpl->isolate));
                JsHook::V8AbiLayout::isHeapObject(a) && mImpl->trampolineManager.needsHeapDeoptForFunction(a) &&
                batchDeoptedSfis.insert(a).second) {
                batchSfis.push_back(a);
            }
        }
        if (batchSfis.size() > 1) {
            (void) mImpl->deoptimizer.deoptimizeForFunctions(mImpl->isolate, ctx, batchSfis, true, false);
        } else {
            batchDeoptedSfis.clear();
        }
    }

    JsHook::DetourSpec effectiveSpec = spec;
    if (effectiveSpec.ownerContext.IsEmpty() && !ctx.IsEmpty()) {
        effectiveSpec.ownerContext = ctx;
    }

    std::vector<std::uint64_t>         installedIds;
    std::vector<v8::Global<v8::Value>> needsFeedbackClear;
    installedIds.reserve(rooted.size());
    for (auto& gSfi: rooted) {
        const auto localSfi = gSfi.Get(mImpl->isolate);
        const Addr liveSfi  = JsHook::V8AbiLayout::unwrapLocal(localSfi);
        gSfi.Reset();
        const bool wasInstalled = mImpl->trampolineManager.hasActiveTrampoline(liveSfi);
        const bool needDeopt    = !wasInstalled && !batchDeoptedSfis.contains(liveSfi);
        auto       id           = mImpl->trampolineManager.addDetour(ctx, liveSfi, effectiveSpec, {}, needDeopt);
        if (!id) {
            for (auto& g: needsFeedbackClear) {
                g.Reset();
            }
            (void) mImpl->trampolineManager.removeDetoursBatch(ctx, installedIds);
            return Unexpected(id.error());
        }
        installedIds.push_back(*id);
        if (!wasInstalled && !needDeopt && effectiveSpec.enabled) {
            if (const Addr postSfi = JsHook::V8AbiLayout::unwrapLocal(localSfi);
                JsHook::V8AbiLayout::isHeapObject(postSfi) &&
                !mImpl->trampolineManager.reusesOriginalFeedbackMetadata(postSfi)) {
                needsFeedbackClear.emplace_back(mImpl->isolate, localSfi);
            }
        }
    }
    if (!needsFeedbackClear.empty() && !ctx.IsEmpty()) {
        std::vector<Addr> fbSfis;
        fbSfis.reserve(needsFeedbackClear.size());
        for (auto& g: needsFeedbackClear) {
            if (const Addr a = JsHook::V8AbiLayout::unwrapLocal(g.Get(mImpl->isolate));
                JsHook::V8AbiLayout::isHeapObject(a)) {
                fbSfis.push_back(a);
            }
            g.Reset();
        }
        if (!fbSfis.empty()) {
            (void) mImpl->deoptimizer.deoptimizeForFunctions(mImpl->isolate, ctx, fbSfis, false, true);
        }
    }

    auto res = mImpl->makeInlineResource(ctx, query, spec, watchFutureScripts, std::move(installedIds));

    bool registerLazy = false;
    {
        std::lock_guard lock(mImpl->mutex);
        mImpl->resources.emplace(res->id, res);
        mImpl->refreshActiveWatchCountLocked();
        registerLazy = Impl::isResourceActivelyWatchingLocked(*res);
    }
    if (registerLazy) {
        mImpl->registerWatchersOnTrackedScripts(ctx, {res});
    }
    return res->id;
}

auto JsHookRuntime::createInlineHooksBatch(const v8::Local<v8::Context>               context,
                                           const std::vector<BatchInlineHookRequest>& requests) const
        -> Expected<std::vector<ResourceId>> {
    if (!mImpl || !mImpl->isReady()) {
        return Unexpected(MakeRuntimeError("JsHookRuntime is not attached to a V8 isolate"));
    }
    if (requests.empty()) {
        return std::vector<ResourceId>{};
    }

    const v8::HandleScope scope(mImpl->isolate);
    const auto            ctx = mImpl->resolveContext(context);
    mImpl->ensureInitialScriptsDiscovered(ctx);

    const std::size_t                            nReq = requests.size();
    std::vector<Impl::PreparedNeedles>           preps;
    std::vector<std::vector<JsHook::FunctionIr>> allMatches(nReq);
    std::vector<std::unordered_set<Addr>>        seenPerReq(nReq);
    preps.reserve(nReq);
    for (const auto& req: requests) {
        preps.push_back(mImpl->prepareNeedles(req.query));
    }

    const auto scripts     = mImpl->capture.snapshotLiveScripts(mImpl->isolate, ctx);
    bool       anyNonWatch = false;
    for (const auto& req: requests) {
        if (!req.watchFutureScripts) {
            anyNonWatch = true;
            break;
        }
    }
    if (anyNonWatch && !scripts.empty()) {
        std::vector<v8::Local<v8::Value>> rootedScripts;
        rootedScripts.reserve(scripts.size());
        for (const Addr sc: scripts) {
            if (const auto w = JsHook::V8AbiLayout::wrapAddress(mImpl->isolate, sc); !w.IsEmpty()) {
                rootedScripts.push_back(w);
            }
        }
        for (std::size_t i = 0; i < nReq; ++i) {
            if (requests[i].watchFutureScripts) {
                continue;
            }
            const auto sf = ExtractSourceFilter(requests[i].query, true);
            for (const auto& rSc: rootedScripts) {
                if (!requests[i].query.scriptPattern.empty()) {
                    const Addr scAddr = JsHook::V8AbiLayout::unwrapLocal(rSc);
                    if (!JsHook::V8AbiLayout::isHeapObject(scAddr) ||
                        !JsHook::SemanticMatcher::matchesGlob(mImpl->abi.readScriptName(mImpl->isolate, scAddr),
                                                              requests[i].query.scriptPattern)) {
                        continue;
                    }
                }
                mImpl->materializeLazyTargetsInScript(ctx, rSc, requests[i].query, sf);
            }
        }
        for (auto& prep: preps) {
            prep.refreshAddrs();
        }
    }

    std::vector<std::pair<Addr, Addr>>    originalBytecodes;
    bool                                  hasOriginalBytecodes = false;
    const auto                            liveScripts = mImpl->capture.snapshotLiveScripts(mImpl->isolate, ctx);
    std::vector<Addr>                     sfisBuf;
    std::vector<Impl::ScriptFunctionMeta> metasBuf;
    std::vector<std::size_t>              matchedReqIndices;
    sfisBuf.reserve(256);
    metasBuf.reserve(256);
    matchedReqIndices.reserve(nReq);
    for (const Addr scriptAddr: liveScripts) {
        if (!JsHook::V8AbiLayout::isHeapObject(scriptAddr)) {
            continue;
        }

        matchedReqIndices.clear();
        std::string cachedScriptName;
        bool        readName = false;
        for (std::size_t i = 0; i < nReq; ++i) {
            const auto& req = requests[i];
            if (req.query.policy == JsHook::MatchPolicy::First && !allMatches[i].empty()) {
                continue;
            }
            if (!req.query.scriptPattern.empty()) {
                if (!readName) {
                    cachedScriptName = mImpl->readScriptNameCached(scriptAddr);
                    readName         = true;
                }
                if (!JsHook::SemanticMatcher::matchesGlob(cachedScriptName, req.query.scriptPattern)) {
                    continue;
                }
            }
            matchedReqIndices.push_back(i);
        }
        if (matchedReqIndices.empty()) {
            continue;
        }
        if (!hasOriginalBytecodes) {
            mImpl->snapshotOriginalBytecodeMap(originalBytecodes);
            hasOriginalBytecodes = true;
        }
        JsHook::ScriptCapture::collectSfisFromScriptInto(mImpl->abi, scriptAddr, sfisBuf);
        mImpl->buildScriptFunctionMetas(sfisBuf, originalBytecodes, metasBuf);
        if (metasBuf.empty()) {
            continue;
        }
        for (const std::size_t i: matchedReqIndices) {
            const auto& req     = requests[i];
            auto* const seenPtr = liveScripts.size() > 1 ? &seenPerReq[i] : nullptr;
            mImpl->matchQueryInMetas(metasBuf,
                                     req.query,
                                     preps[i],
                                     req.query.policy == JsHook::MatchPolicy::First,
                                     seenPtr,
                                     allMatches[i]);
        }
    }

    for (std::size_t i = 0; i < nReq; ++i) {
        const auto& req = requests[i];
        if (req.query.policy == JsHook::MatchPolicy::Unique && allMatches[i].size() > 1) {
            return Unexpected(MakeRuntimeError(std::format(
                    "JsHookRuntime::createInlineHooksBatch: query '{}' matched {} functions (expected Unique=1); "
                    "candidates: {}",
                    req.query.label,
                    allMatches[i].size(),
                    FormatTopKCandidates(allMatches[i]))));
        }
        if (allMatches[i].empty() && !req.watchFutureScripts) {
            return Unexpected(MakeRuntimeError(
                    std::format("JsHookRuntime::createInlineHooksBatch: no live function matched query '{}'",
                                req.query.label),
                    CommonErrorCode::NotFound));
        }
    }

    std::vector<std::vector<v8::Global<v8::Value>>> rootedPerReq(nReq);
    bool                                            anyEnabledMatch = false;
    for (std::size_t i = 0; i < nReq; ++i) {
        rootedPerReq[i].reserve(allMatches[i].size());
        for (const auto& fn: allMatches[i]) {
            rootedPerReq[i].emplace_back(mImpl->isolate, JsHook::V8AbiLayout::wrapAddress(mImpl->isolate, fn.sfi));
            if (requests[i].spec.enabled) {
                anyEnabledMatch = true;
            }
        }
    }

    std::unordered_set<Addr> batchDeoptedSfis;
    if (anyEnabledMatch && !ctx.IsEmpty()) {
        mImpl->deoptimizer.drainPendingBaselineInstall(mImpl->isolate, ctx);
        std::vector<Addr> batchHotSfis;
        for (std::size_t i = 0; i < nReq; ++i) {
            if (!requests[i].spec.enabled) {
                continue;
            }
            for (const auto& gSfi: rootedPerReq[i]) {
                if (const Addr live = JsHook::V8AbiLayout::unwrapLocal(gSfi.Get(mImpl->isolate));
                    JsHook::V8AbiLayout::isHeapObject(live) &&
                    mImpl->trampolineManager.needsHeapDeoptForFunction(live) && batchDeoptedSfis.insert(live).second) {
                    batchHotSfis.push_back(live);
                }
            }
        }
        if (!batchHotSfis.empty()) {
            (void) mImpl->deoptimizer.deoptimizeForFunctions(mImpl->isolate, ctx, batchHotSfis, true, false);
        }
    }

    std::vector<ResourceId>                       outIds;
    std::vector<std::shared_ptr<ManagedResource>> createdResources;
    std::vector<v8::Global<v8::Value>>            needsFeedbackClear;
    outIds.reserve(nReq);
    createdResources.reserve(nReq);

    auto rollbackAll = [&]() {
        for (auto& g: needsFeedbackClear) {
            g.Reset();
        }
        std::vector<std::uint64_t> allSubIds;
        for (const auto& r: createdResources) {
            allSubIds.insert(allSubIds.end(), r->subIds.begin(), r->subIds.end());
            ResetManagedResourceHandles(*r);
        }
        if (!allSubIds.empty()) {
            (void) mImpl->trampolineManager.removeDetoursBatch(ctx, allSubIds);
        }
        for (auto& vec: rootedPerReq) {
            for (auto& g: vec) {
                g.Reset();
            }
        }
    };

    for (std::size_t i = 0; i < nReq; ++i) {
        const auto&        req           = requests[i];
        JsHook::DetourSpec effectiveSpec = req.spec;
        if (effectiveSpec.ownerContext.IsEmpty() && !ctx.IsEmpty()) {
            effectiveSpec.ownerContext = ctx;
        }

        std::vector<std::uint64_t> installedIds;
        installedIds.reserve(rootedPerReq[i].size());
        for (auto& gSfi: rootedPerReq[i]) {
            const auto localSfi = gSfi.Get(mImpl->isolate);
            const Addr liveSfi  = JsHook::V8AbiLayout::unwrapLocal(localSfi);
            gSfi.Reset();
            if (!JsHook::V8AbiLayout::isHeapObject(liveSfi)) {
                continue;
            }
            const bool wasInstalled = mImpl->trampolineManager.hasActiveTrampoline(liveSfi);
            const bool needDeopt    = effectiveSpec.enabled && !wasInstalled && !batchDeoptedSfis.contains(liveSfi);
            auto       id           = mImpl->trampolineManager.addDetour(ctx, liveSfi, effectiveSpec, {}, needDeopt);
            if (!id) {
                if (!installedIds.empty()) {
                    (void) mImpl->trampolineManager.removeDetoursBatch(ctx, installedIds);
                }
                rollbackAll();
                return Unexpected(id.error());
            }
            installedIds.push_back(*id);
            if (!wasInstalled && !needDeopt && effectiveSpec.enabled) {
                if (const Addr postSfi = JsHook::V8AbiLayout::unwrapLocal(localSfi);
                    JsHook::V8AbiLayout::isHeapObject(postSfi) &&
                    !mImpl->trampolineManager.reusesOriginalFeedbackMetadata(postSfi)) {
                    needsFeedbackClear.emplace_back(mImpl->isolate, localSfi);
                }
            }
        }

        auto res = mImpl->makeInlineResource(ctx, req.query, req.spec, req.watchFutureScripts, std::move(installedIds));
        outIds.push_back(res->id);
        createdResources.push_back(std::move(res));
    }

    if (!needsFeedbackClear.empty() && !ctx.IsEmpty()) {
        std::vector<Addr>        fbSfis;
        std::unordered_set<Addr> seenFb;
        fbSfis.reserve(needsFeedbackClear.size());
        for (auto& g: needsFeedbackClear) {
            if (const Addr a = JsHook::V8AbiLayout::unwrapLocal(g.Get(mImpl->isolate));
                JsHook::V8AbiLayout::isHeapObject(a) && seenFb.insert(a).second) {
                fbSfis.push_back(a);
            }
            g.Reset();
        }
        if (!fbSfis.empty()) {
            (void) mImpl->deoptimizer.deoptimizeForFunctions(mImpl->isolate, ctx, fbSfis, false, true);
        }
    }

    std::vector<std::shared_ptr<ManagedResource>> activeNewWatchers;
    {
        std::lock_guard lock(mImpl->mutex);
        for (auto& res: createdResources) {
            if (Impl::isResourceActivelyWatchingLocked(*res)) {
                activeNewWatchers.push_back(res);
            }
            mImpl->resources.emplace(res->id, std::move(res));
        }
        mImpl->refreshActiveWatchCountLocked();
    }
    if (!activeNewWatchers.empty()) {
        mImpl->registerWatchersOnTrackedScripts(ctx, activeNewWatchers);
    }
    return outIds;
}

auto JsHookRuntime::createBytecodePatch(const v8::Local<v8::Context>  context,
                                        const v8::Local<v8::Function> targetFn,
                                        const JsHook::PatchPlan&      plan) const -> Expected<ResourceId> {
    if (!mImpl || !mImpl->isReady()) {
        return Unexpected(MakeRuntimeError("JsHookRuntime is not attached to a V8 isolate"));
    }
    const v8::HandleScope scope(mImpl->isolate);
    auto                  sfiRes = mImpl->extractJsFunctionSfi(targetFn, "JsHookRuntime::createBytecodePatch");
    if (!sfiRes) {
        return Unexpected(sfiRes.error());
    }
    const auto ctx = mImpl->resolveContext(context);
    mImpl->capture.trackFunction(mImpl->isolate, targetFn);

    Addr       sfi     = *sfiRes;
    const bool wasLazy = mImpl->abi.readSfiBytecodeArrayFast(sfi) == 0;
    if (wasLazy && !ctx.IsEmpty()) {
        (void) mImpl->runtimeIntercept.compileLazyFunction(mImpl->isolate, ctx, targetFn);
        sfi = mImpl->abi.readJsFunctionSfi(JsHook::V8AbiLayout::unwrapLocal(targetFn));
    }
    auto sub = mImpl->rewriter.addPatch(ctx, sfi, plan, targetFn, !wasLazy);
    if (!sub) {
        return Unexpected(sub.error());
    }

    auto res      = std::make_shared<ManagedResource>();
    res->id       = mImpl->nextResourceId.fetch_add(1, std::memory_order_acq_rel);
    res->kind     = ResourceKind::BytecodePatch;
    res->owner    = plan.owner;
    res->enabled  = plan.enabled;
    res->watching = false;
    res->subIds.push_back(*sub);

    std::lock_guard lock(mImpl->mutex);
    mImpl->resources.emplace(res->id, res);
    return res->id;
}

auto JsHookRuntime::createBytecodePatch(const v8::Local<v8::Context> context,
                                        const JsHook::TargetQuery&   query,
                                        const JsHook::PatchPlan&     plan,
                                        const bool                   watchFutureScripts) const -> Expected<ResourceId> {
    if (!mImpl || !mImpl->isReady()) {
        return Unexpected(MakeRuntimeError("JsHookRuntime is not attached to a V8 isolate"));
    }
    const v8::HandleScope scope(mImpl->isolate);
    const auto            ctx = mImpl->resolveContext(context);
    mImpl->ensureInitialScriptsDiscovered(ctx);
    auto       prep       = mImpl->prepareNeedles(query);
    const auto scripts    = mImpl->capture.snapshotLiveScripts(mImpl->isolate, ctx);
    const auto matchedIrs = mImpl->matchQueryInScripts(
            ctx, scripts, query, prep, query.policy == JsHook::MatchPolicy::First, !watchFutureScripts);

    if (query.policy == JsHook::MatchPolicy::Unique && matchedIrs.size() > 1) {
        return Unexpected(MakeRuntimeError(std::format("JsHookRuntime::createBytecodePatch: query '{}' matched {} "
                                                       "functions (expected Unique=1); candidates: {}",
                                                       query.label,
                                                       matchedIrs.size(),
                                                       FormatTopKCandidates(matchedIrs))));
    }
    if (matchedIrs.empty() && !watchFutureScripts) {
        return Unexpected(MakeRuntimeError(
                std::format("JsHookRuntime::createBytecodePatch: no live function matched query '{}'", query.label),
                CommonErrorCode::NotFound));
    }

    std::vector<v8::Global<v8::Value>> rooted;
    rooted.reserve(matchedIrs.size());
    for (const auto& fn: matchedIrs) {
        rooted.emplace_back(mImpl->isolate, JsHook::V8AbiLayout::wrapAddress(mImpl->isolate, fn.sfi));
    }

    bool batchDeopted = false;
    if (plan.enabled && rooted.size() > 1 && !ctx.IsEmpty()) {
        mImpl->deoptimizer.drainPendingBaselineInstall(mImpl->isolate, ctx);
        std::vector<Addr> batchSfis;
        batchSfis.reserve(rooted.size());
        for (const auto& gSfi: rooted) {
            if (const Addr a = JsHook::V8AbiLayout::unwrapLocal(gSfi.Get(mImpl->isolate));
                JsHook::V8AbiLayout::isHeapObject(a)) {
                batchSfis.push_back(a);
            }
        }
        if (batchSfis.size() > 1) {
            (void) mImpl->deoptimizer.deoptimizeForFunctions(mImpl->isolate, ctx, batchSfis, true);
            batchDeopted = true;
        }
    }

    std::vector<std::uint64_t> installedIds;
    installedIds.reserve(rooted.size());
    for (auto& gSfi: rooted) {
        const Addr liveSfi = JsHook::V8AbiLayout::unwrapLocal(gSfi.Get(mImpl->isolate));
        gSfi.Reset();
        auto id = mImpl->rewriter.addPatch(ctx, liveSfi, plan, {}, !batchDeopted);
        if (!id) {
            for (const auto prev: installedIds) {
                (void) mImpl->rewriter.removePatch(ctx, prev);
            }
            return Unexpected(id.error());
        }
        installedIds.push_back(*id);
    }

    const bool stillWatching =
            watchFutureScripts &&
            !((query.policy == JsHook::MatchPolicy::Unique || query.policy == JsHook::MatchPolicy::First) &&
              !installedIds.empty());

    auto res      = std::make_shared<ManagedResource>();
    res->id       = mImpl->nextResourceId.fetch_add(1, std::memory_order_acq_rel);
    res->kind     = ResourceKind::BytecodePatch;
    res->owner    = plan.owner;
    res->enabled  = plan.enabled;
    res->watching = stillWatching;
    res->subIds   = std::move(installedIds);
    res->query    = query;
    if (!ctx.IsEmpty()) {
        res->hasOwnerContext = true;
        res->weakOwnerContext.Reset(mImpl->isolate, ctx);
        res->weakOwnerContext.SetWeak();
    }

    if (stillWatching) {
        mImpl->populateCachedNeedles(*res);
        res->patchOps.reserve(plan.ops.size());
        for (const auto& [kind,
                          opIndex,
                          pattern,
                          occurrence,
                          matchStr,
                          replaceStr,
                          matchNum,
                          replaceNum,
                          boolParam,
                          callDetour,
                          jsCallDetour,
                          probeCallback,
                          jsProbeCallback]: plan.ops) {
            StoredWatchOp sw{};
            sw.kind          = kind;
            sw.opIndex       = opIndex;
            sw.pattern       = pattern;
            sw.occurrence    = occurrence;
            sw.matchStr      = matchStr;
            sw.replaceStr    = replaceStr;
            sw.matchNum      = matchNum;
            sw.replaceNum    = replaceNum;
            sw.boolParam     = boolParam;
            sw.callDetour    = callDetour;
            sw.probeCallback = probeCallback;
            if (!jsCallDetour.IsEmpty())
                sw.jsCallDetour.Reset(mImpl->isolate, jsCallDetour);
            if (!jsProbeCallback.IsEmpty())
                sw.jsProbeCallback.Reset(mImpl->isolate, jsProbeCallback);
            res->patchOps.push_back(std::move(sw));
        }
    }

    bool registerLazy = false;
    {
        std::lock_guard lock(mImpl->mutex);
        mImpl->resources.emplace(res->id, res);
        mImpl->refreshActiveWatchCountLocked();
        registerLazy = Impl::isResourceActivelyWatchingLocked(*res);
    }
    if (registerLazy) {
        mImpl->registerWatchersOnTrackedScripts(ctx, {res});
    }
    return res->id;
}

auto JsHookRuntime::enableResource(const v8::Local<v8::Context> context, const ResourceId id) const -> Expected<void> {
    if (!mImpl || !mImpl->isReady()) {
        return Unexpected(MakeRuntimeError("JsHookRuntime is not ready"));
    }
    std::shared_ptr<ManagedResource> res;
    std::vector<std::uint64_t>       subs;
    bool                             registerLazy;
    {
        std::lock_guard lock(mImpl->mutex);
        const auto      it = mImpl->resources.find(id);
        if (it == mImpl->resources.end() || !it->second || it->second->removed) {
            return Unexpected(MakeRuntimeError("Invalid JS hook resource handle", CommonErrorCode::InvalidArgument));
        }
        res          = it->second;
        res->enabled = true;
        subs         = res->subIds;
        mImpl->refreshActiveWatchCountLocked();
        mImpl->rebuildLazyWatchIndexLocked();
        registerLazy = Impl::isResourceActivelyWatchingLocked(*res);
    }
    const v8::HandleScope scope(mImpl->isolate);
    const auto            ctx = mImpl->resolveContext(context);
    if (registerLazy) {
        mImpl->registerWatchersOnTrackedScripts(ctx, {res});
    }
    for (const auto subId: subs) {
        auto r = res->kind == ResourceKind::InlineDetour ? mImpl->trampolineManager.enableDetour(ctx, subId)
                                                         : mImpl->rewriter.enablePatch(ctx, subId);
        if (!r)
            return r;
    }
    return {};
}

auto JsHookRuntime::disableResource(const v8::Local<v8::Context> context, const ResourceId id) const -> Expected<void> {
    if (!mImpl || !mImpl->isReady()) {
        return Unexpected(MakeRuntimeError("JsHookRuntime is not ready"));
    }
    std::shared_ptr<ManagedResource> res;
    std::vector<std::uint64_t>       subs;
    {
        std::lock_guard lock(mImpl->mutex);
        const auto      it = mImpl->resources.find(id);
        if (it == mImpl->resources.end() || !it->second || it->second->removed) {
            return Unexpected(MakeRuntimeError("Invalid JS hook resource handle", CommonErrorCode::InvalidArgument));
        }
        res          = it->second;
        res->enabled = false;
        subs         = res->subIds;
        mImpl->refreshActiveWatchCountLocked();
        mImpl->rebuildLazyWatchIndexLocked();
    }
    const v8::HandleScope scope(mImpl->isolate);
    const auto            ctx = mImpl->resolveContext(context);
    for (const auto subId: subs) {
        auto r = res->kind == ResourceKind::InlineDetour ? mImpl->trampolineManager.disableDetour(ctx, subId)
                                                         : mImpl->rewriter.disablePatch(ctx, subId);
        if (!r)
            return r;
    }
    return {};
}

auto JsHookRuntime::removeResource(const v8::Local<v8::Context> context, const ResourceId id) const -> Expected<void> {
    if (!mImpl || !mImpl->isReady()) {
        return {};
    }
    std::shared_ptr<ManagedResource> res;
    std::vector<std::uint64_t>       subs;
    {
        std::lock_guard lock(mImpl->mutex);
        const auto      it = mImpl->resources.find(id);
        if (it == mImpl->resources.end())
            return {};
        res = std::move(it->second);
        mImpl->resources.erase(it);
        if (res) {
            res->enabled  = false;
            res->removed  = true;
            res->watching = false;
            subs.swap(res->subIds);
        }
        mImpl->refreshActiveWatchCountLocked();
        mImpl->rebuildLazyWatchIndexLocked();
    }
    if (!res)
        return {};
    const v8::HandleScope scope(mImpl->isolate);
    const auto            ctx = mImpl->resolveContext(context);
    if (res->kind == ResourceKind::InlineDetour) {
        if (!subs.empty()) {
            (void) mImpl->trampolineManager.removeDetoursBatch(ctx, subs);
        }
    } else {
        for (const auto subId: subs) {
            (void) mImpl->rewriter.removePatch(ctx, subId);
        }
    }
    ResetManagedResourceHandles(*res);
    return {};
}

bool JsHookRuntime::isResourceEnabled(const ResourceId id) const noexcept {
    if (!mImpl || !mImpl->isReady()) {
        return false;
    }
    std::lock_guard lock(mImpl->mutex);
    if (const auto it = mImpl->resources.find(id); it != mImpl->resources.end() && it->second) {
        return !it->second->removed && it->second->enabled;
    }
    return false;
}

void JsHookRuntime::clearPluginResources(const std::string_view owner) {
    if (!mImpl || !mImpl->isReady() || owner.empty()) {
        return;
    }
    const v8::HandleScope scope(mImpl->isolate);
    clearPluginResources(mImpl->resolveContext({}), owner);
}

void JsHookRuntime::clearPluginResources(const v8::Local<v8::Context> context, const std::string_view owner) const {
    if (!mImpl || !mImpl->isReady() || owner.empty()) {
        return;
    }
    std::vector<std::shared_ptr<ManagedResource>> removedRes;
    std::vector<std::uint64_t>                    inlineSubs;
    std::vector<std::uint64_t>                    patchSubs;
    {
        std::lock_guard lock(mImpl->mutex);
        for (auto it = mImpl->resources.begin(); it != mImpl->resources.end();) {
            if (auto& res = it->second; res && res->owner == owner) {
                res->enabled  = false;
                res->removed  = true;
                res->watching = false;
                if (res->kind == ResourceKind::InlineDetour) {
                    inlineSubs.insert(inlineSubs.end(), res->subIds.begin(), res->subIds.end());
                } else {
                    patchSubs.insert(patchSubs.end(), res->subIds.begin(), res->subIds.end());
                }
                res->subIds.clear();
                removedRes.push_back(std::move(res));
                it = mImpl->resources.erase(it);
            } else {
                ++it;
            }
        }
        if (!removedRes.empty()) {
            mImpl->refreshActiveWatchCountLocked();
            mImpl->rebuildLazyWatchIndexLocked();
        }
    }
    const v8::HandleScope scope(mImpl->isolate);
    const auto            ctx = mImpl->resolveContext(context);
    if (!inlineSubs.empty()) {
        (void) mImpl->trampolineManager.removeDetoursBatch(ctx, inlineSubs);
    }
    for (const auto subId: patchSubs) {
        (void) mImpl->rewriter.removePatch(ctx, subId);
    }
    for (auto& res: removedRes) {
        ResetManagedResourceHandles(*res);
    }
    mImpl->trampolineManager.removeAllForOwner(ctx, owner);
    mImpl->rewriter.removeAllForOwner(ctx, owner);
}

void JsHookRuntime::clearContextResources(const v8::Local<v8::Context> context) const {
    if (!mImpl || !mImpl->isReady()) {
        return;
    }
    const Addr rawCtx = context.IsEmpty() ? 0 : JsHook::V8AbiLayout::unwrapData(context);
    std::vector<std::shared_ptr<ManagedResource>> removedRes;
    std::vector<std::uint64_t>                    inlineSubs;
    std::vector<std::uint64_t>                    patchSubs;
    {
        std::lock_guard lock(mImpl->mutex);
        for (auto it = mImpl->resources.begin(); it != mImpl->resources.end();) {
            auto& res = it->second;
            if (!res || !res->hasOwnerContext) {
                ++it;
                continue;
            }
            const Addr ownerRaw = JsHook::V8AbiLayout::readGlobalRaw(res->weakOwnerContext);
            if (ownerRaw == 0 || (rawCtx != 0 && ownerRaw == rawCtx)) {
                res->enabled  = false;
                res->removed  = true;
                res->watching = false;
                if (res->kind == ResourceKind::InlineDetour) {
                    inlineSubs.insert(inlineSubs.end(), res->subIds.begin(), res->subIds.end());
                } else {
                    patchSubs.insert(patchSubs.end(), res->subIds.begin(), res->subIds.end());
                }
                res->subIds.clear();
                removedRes.push_back(std::move(res));
                it = mImpl->resources.erase(it);
            } else {
                ++it;
            }
        }
        if (!removedRes.empty()) {
            mImpl->refreshActiveWatchCountLocked();
            mImpl->rebuildLazyWatchIndexLocked();
        }
    }
    const v8::HandleScope scope(mImpl->isolate);
    const auto            ctx = mImpl->resolveContext(context);
    if (!inlineSubs.empty()) {
        (void) mImpl->trampolineManager.removeDetoursBatch(ctx, inlineSubs);
    }
    for (const auto subId: patchSubs) {
        (void) mImpl->rewriter.removePatch(ctx, subId);
    }
    for (auto& res: removedRes) {
        ResetManagedResourceHandles(*res);
    }
    mImpl->trampolineManager.removeAllForContext(context);
}

auto JsHookRuntime::abi() const noexcept -> const JsHook::V8AbiLayout* {
    return (mImpl && mImpl->isReady()) ? &mImpl->abi : nullptr;
}

auto JsHookRuntime::ignitionTable() const noexcept -> const JsHook::IgnitionTable* {
    return (mImpl && mImpl->isReady()) ? &mImpl->table : nullptr;
}

auto JsHookRuntime::aliveToken() const noexcept -> std::shared_ptr<std::atomic<bool>> {
    return mImpl ? mImpl->aliveFlag : nullptr;
}

} // namespace CloverNT::Core::Subsystems
