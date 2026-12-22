#include <CloverNT/API/Utils/FixedString.hpp>
#include <CloverNT/Core/Storage/DocumentEngine.hpp>
#include <CloverNT/Core/Storage/StorageJson.hpp>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <format>
#include <limits>
#include <optional>
#include <random>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

namespace CloverNT::Storage {

auto SqlValue::fromBridge(const Reflect::BridgeValue& value) -> Expected<SqlValue> {
    return std::visit(
            []<class Alt>(const Alt& alt) -> Expected<SqlValue> {
                if constexpr (std::same_as<Alt, std::nullptr_t>) {
                    return SqlValue{nullptr};
                } else if constexpr (std::same_as<Alt, bool>) {
                    return SqlValue{alt};
                } else if constexpr (std::same_as<Alt, std::int64_t>) {
                    return SqlValue{alt};
                } else if constexpr (std::same_as<Alt, std::uint64_t>) {
                    return SqlValue{static_cast<std::int64_t>(alt)};
                } else if constexpr (std::same_as<Alt, double>) {
                    return SqlValue{alt};
                } else if constexpr (std::same_as<Alt, std::string>) {
                    return SqlValue{alt};
                } else if constexpr (std::same_as<Alt, Reflect::BridgeValue::Bytes>) {
                    return SqlValue{alt};
                } else if constexpr (std::same_as<Alt, Reflect::BridgeTypedBytes>) {
                    if (!alt.buffer.alive()) {
                        return Unexpected(MakeError(ErrorCategory::Storage,
                                                    CommonErrorCode::InvalidArgument,
                                                    "SQL parameter buffer has been detached"));
                    }
                    return SqlValue{alt.buffer.u8Span()};
                } else if constexpr (std::same_as<Alt, Reflect::BridgeValue::Array> ||
                                     std::same_as<Alt, Reflect::BridgeValue::Object>) {
                    return SqlValue{Core::Storage::BridgeToJson(Reflect::BridgeValue{alt}).dump()};
                } else {
                    return Unexpected(MakeError(ErrorCategory::Storage,
                                                CommonErrorCode::InvalidArgument,
                                                "unsupported SQL parameter type: " +
                                                        std::string(Reflect::BridgeValue{alt}.kindName())));
                }
            },
            value.data);
}

auto SqlValue::toBridge() const -> Reflect::BridgeValue {
    return std::visit(
            []<class Alt>(const Alt& alt) -> Reflect::BridgeValue {
                if constexpr (std::same_as<Alt, std::nullptr_t>) {
                    return Reflect::BridgeValue{nullptr};
                } else if constexpr (std::same_as<Alt, bool> || std::same_as<Alt, std::int64_t> ||
                                     std::same_as<Alt, double> || std::same_as<Alt, std::string> ||
                                     std::same_as<Alt, Bytes>) {
                    return Reflect::BridgeValue{alt};
                } else {
                    return Reflect::BridgeValue{nullptr};
                }
            },
            data);
}

auto SqlParams::fromBridge(const Reflect::BridgeValue& value) -> Expected<SqlParams> {
    if (value.isNull()) {
        return SqlParams{};
    }
    if (value.isArray()) {
        SqlPositionalParams out;
        const auto&         arr = value.asArray();
        out.reserve(arr.size());
        for (const auto& elem: arr) {
            auto converted = SqlValue::fromBridge(elem);
            if (!converted) {
                return Unexpected(std::move(converted).error());
            }
            out.push_back(std::move(*converted));
        }
        return SqlParams{std::move(out)};
    }
    if (value.isObject()) {
        SqlNamedParams out;
        for (const auto& [k, elem]: value.asObject()) {
            auto converted = SqlValue::fromBridge(elem);
            if (!converted) {
                return Unexpected(std::move(converted).error());
            }
            out.insert_or_assign(k, std::move(*converted));
        }
        return SqlParams{std::move(out)};
    }
    auto single = SqlValue::fromBridge(value);
    if (!single) {
        return Unexpected(std::move(single).error());
    }
    return SqlParams{SqlPositionalParams{std::move(*single)}};
}

} // namespace CloverNT::Storage

namespace CloverNT::Core::Storage {
using namespace CloverNT::Storage;
namespace {

    [[nodiscard]] auto ValidatePersistableBridgeValue(const Reflect::BridgeValue& val) -> Expected<void> {
        return std::visit(
                []<class Alt>(const Alt& alt) -> Expected<void> {
                    if constexpr (std::same_as<Alt, std::nullptr_t> || std::same_as<Alt, bool> ||
                                  std::same_as<Alt, std::int64_t> || std::same_as<Alt, std::uint64_t> ||
                                  std::same_as<Alt, std::string> || std::same_as<Alt, Reflect::BridgeValue::Bytes>) {
                        return {};
                    } else if constexpr (std::same_as<Alt, double>) {
                        if (!std::isfinite(alt)) {
                            return Unexpected(MakeError(ErrorCategory::Storage,
                                                        CommonErrorCode::InvalidArgument,
                                                        "non-finite floating-point value (NaN/Infinity) cannot be "
                                                        "persisted"));
                        }
                        return {};
                    } else if constexpr (std::same_as<Alt, Reflect::BridgeTypedBytes>) {
                        if (!alt.buffer.alive()) {
                            return Unexpected(MakeError(ErrorCategory::Storage,
                                                        CommonErrorCode::InvalidArgument,
                                                        "detached buffer cannot be persisted"));
                        }
                        return {};
                    } else if constexpr (std::same_as<Alt, Reflect::BridgeValue::Array>) {
                        for (const auto& elem: alt) {
                            if (auto res = ValidatePersistableBridgeValue(elem); !res) {
                                return res;
                            }
                        }
                        return {};
                    } else if constexpr (std::same_as<Alt, Reflect::BridgeValue::Object>) {
                        for (const auto& [_, elem]: alt) {
                            if (auto res = ValidatePersistableBridgeValue(elem); !res) {
                                return res;
                            }
                        }
                        return {};
                    } else {
                        return Unexpected(
                                MakeError(ErrorCategory::Storage,
                                          CommonErrorCode::InvalidArgument,
                                          "live object, function, or Promise cannot be persisted in storage"));
                    }
                },
                val.data);
    }

    [[nodiscard]] auto SnapshotBridgeValue(const Reflect::BridgeValue& val) -> Reflect::BridgeValue {
        if (const auto* typed = std::get_if<Reflect::BridgeTypedBytes>(&val.data)) {
            if (!typed->buffer.alive()) {
                return Reflect::BridgeValue{Reflect::BridgeValue::Bytes{}};
            }
            const auto sp = typed->buffer.u8Span();
            return Reflect::BridgeValue{Reflect::BridgeValue::Bytes{sp.begin(), sp.end()}};
        }
        if (const auto* arr = std::get_if<Reflect::BridgeValue::Array>(&val.data)) {
            Reflect::BridgeValue::Array out;
            out.reserve(arr->size());
            for (const auto& elem: *arr) {
                out.push_back(SnapshotBridgeValue(elem));
            }
            return Reflect::BridgeValue{std::move(out)};
        }
        if (const auto* obj = std::get_if<Reflect::BridgeValue::Object>(&val.data)) {
            Reflect::BridgeValue::Object out;
            out.reserve(obj->size());
            for (const auto& [k, v]: *obj) {
                out.emplace_back(k, SnapshotBridgeValue(v));
            }
            return Reflect::BridgeValue{std::move(out)};
        }
        return val;
    }

    [[nodiscard]] auto ExtractBytesSpan(const Reflect::BridgeValue& v) -> std::optional<std::span<const std::uint8_t>> {
        if (const auto* b = std::get_if<Reflect::BridgeValue::Bytes>(&v.data)) {
            return std::span{*b};
        }
        if (const auto* tb = std::get_if<Reflect::BridgeTypedBytes>(&v.data)) {
            if (tb->buffer.alive()) {
                return tb->buffer.u8Span();
            }
        }
        return std::nullopt;
    }

    [[nodiscard]] bool IsNumericValue(const Reflect::BridgeValue& v) noexcept {
        return std::holds_alternative<std::int64_t>(v.data) || std::holds_alternative<std::uint64_t>(v.data) ||
               std::holds_alternative<double>(v.data);
    }

    [[nodiscard]] auto NumericToDouble(const Reflect::BridgeValue& v) noexcept -> double {
        if (const auto* i = std::get_if<std::int64_t>(&v.data)) {
            return static_cast<double>(*i);
        }
        if (const auto* u = std::get_if<std::uint64_t>(&v.data)) {
            return static_cast<double>(*u);
        }
        if (const auto* d = std::get_if<double>(&v.data)) {
            return *d;
        }
        return 0.0;
    }

    [[nodiscard]] int CompareNumerics(const Reflect::BridgeValue& lhs, const Reflect::BridgeValue& rhs) noexcept {
        if (const auto* li = std::get_if<std::int64_t>(&lhs.data)) {
            if (const auto* ri = std::get_if<std::int64_t>(&rhs.data)) {
                return *li < *ri ? -1 : *li > *ri ? 1 : 0;
            }
            if (const auto* ru = std::get_if<std::uint64_t>(&rhs.data)) {
                if (*li < 0) {
                    return -1;
                }
                const auto lu = static_cast<std::uint64_t>(*li);
                return lu < *ru ? -1 : lu > *ru ? 1 : 0;
            }
        } else if (const auto* lu = std::get_if<std::uint64_t>(&lhs.data)) {
            if (const auto* ru = std::get_if<std::uint64_t>(&rhs.data)) {
                return *lu < *ru ? -1 : *lu > *ru ? 1 : 0;
            }
            if (const auto* ri = std::get_if<std::int64_t>(&rhs.data)) {
                if (*ri < 0) {
                    return 1;
                }
                const auto rAsU = static_cast<std::uint64_t>(*ri);
                return *lu < rAsU ? -1 : *lu > rAsU ? 1 : 0;
            }
        }
        const double ld = NumericToDouble(lhs);
        const double rd = NumericToDouble(rhs);
        if (std::isnan(ld) || std::isnan(rd)) {
            return std::isnan(ld) && std::isnan(rd) ? 0 : (std::isnan(ld) ? -1 : 1);
        }
        return ld < rd ? -1 : ld > rd ? 1 : 0;
    }

    [[nodiscard]] int ValueCategoryRank(const Reflect::BridgeValue* val) noexcept {
        if (val == nullptr || val->isNull()) {
            return 0;
        }
        if (std::holds_alternative<bool>(val->data)) {
            return 1;
        }
        if (IsNumericValue(*val)) {
            return 2;
        }
        if (std::holds_alternative<std::string>(val->data)) {
            return 3;
        }
        if (ExtractBytesSpan(*val).has_value()) {
            return 4;
        }
        if (val->isArray()) {
            return 5;
        }
        if (val->isObject()) {
            return 6;
        }
        return 7;
    }

    [[nodiscard]] bool IsOperatorObject(const Reflect::BridgeValue& val) noexcept {
        if (!val.isObject()) {
            return false;
        }
        const auto& fields = val.asObject();
        if (fields.empty()) {
            return false;
        }
        return std::ranges::all_of(fields, [](const auto& kv) { return !kv.first.empty() && kv.first[0] == '$'; });
    }

    [[nodiscard]] bool IsKnownFieldOperator(const std::string_view op) noexcept {
        return op == "$eq" || op == "$ne" || op == "$gt" || op == "$gte" || op == "$lt" || op == "$lte" ||
               op == "$in" || op == "$nin" || op == "$exists" || op == "$contains" || op == "$startsWith" ||
               op == "$endsWith";
    }

    [[nodiscard]] auto FindObjectEntry(Reflect::BridgeValue::Object& obj, const std::string_view key)
            -> Reflect::BridgeValue* {
        for (auto& [k, v]: obj) {
            if (k == key) {
                return &v;
            }
        }
        return nullptr;
    }

    [[nodiscard]] auto IdValueToString(const Reflect::BridgeValue& val) -> std::optional<std::string> {
        if (const auto* s = std::get_if<std::string>(&val.data)) {
            if (!s->empty()) {
                return *s;
            }
            return std::nullopt;
        }
        if (const auto* i = std::get_if<std::int64_t>(&val.data)) {
            return std::to_string(*i);
        }
        if (const auto* u = std::get_if<std::uint64_t>(&val.data)) {
            return std::to_string(*u);
        }
        return std::nullopt;
    }

    [[nodiscard]] auto SplitDotPath(const std::string_view fieldPath) -> std::vector<std::string_view> {
        std::vector<std::string_view> parts;
        std::size_t                   start = 0;
        while (start <= fieldPath.size()) {
            const auto dot = fieldPath.find('.', start);
            if (dot == std::string_view::npos) {
                parts.push_back(fieldPath.substr(start));
                break;
            }
            parts.push_back(fieldPath.substr(start, dot - start));
            start = dot + 1;
        }
        return parts;
    }

} // namespace

auto GenerateSortableDocumentId() -> std::string {
    static std::atomic sCounter{[] {
        std::random_device                      rd;
        std::mt19937_64                         gen(rd());
        std::uniform_int_distribution<uint64_t> dist;
        return dist(gen) & 0xFFFFFFFFFFFFull;
    }()};

    const auto ms  = static_cast<std::uint64_t>(std::max<std::int64_t>(0, NowUnixMs())) & 0xFFFFFFFFFFFFull;
    const auto seq = sCounter.fetch_add(1, std::memory_order_relaxed) & 0xFFFFFFFFFFFFull;
    return std::format("{:012x}{:012x}", ms, seq);
}

auto ValidateCollectionName(const std::string_view name) -> Expected<void> {
    if (name.empty()) {
        return Unexpected(
                MakeError(ErrorCategory::Storage, CommonErrorCode::InvalidArgument, "collection name cannot be empty"));
    }
    if (name.size() > 128) {
        return Unexpected(MakeError(
                ErrorCategory::Storage, CommonErrorCode::InvalidArgument, "collection name exceeds 128 bytes"));
    }
    if (name.starts_with("_clover_")) {
        return Unexpected(MakeError(ErrorCategory::Storage,
                                    CommonErrorCode::InvalidArgument,
                                    "collection name prefix '_clover_' is reserved"));
    }
    for (const char ch: name) {
        if (ch == '\0') {
            return Unexpected(MakeError(ErrorCategory::Storage,
                                        CommonErrorCode::InvalidArgument,
                                        "collection name cannot contain NUL bytes"));
        }
    }
    return {};
}

auto ValidateFieldPath(const std::string_view fieldPath) -> Expected<void> {
    if (fieldPath.empty()) {
        return Unexpected(
                MakeError(ErrorCategory::Storage, CommonErrorCode::InvalidArgument, "field path cannot be empty"));
    }
    for (const char ch: fieldPath) {
        if (ch == '\0') {
            return Unexpected(MakeError(
                    ErrorCategory::Storage, CommonErrorCode::InvalidArgument, "field path cannot contain NUL bytes"));
        }
    }
    for (const auto seg: SplitDotPath(fieldPath)) {
        if (seg.empty()) {
            return Unexpected(MakeError(ErrorCategory::Storage,
                                        CommonErrorCode::InvalidArgument,
                                        "invalid field path '" + std::string{fieldPath} + "'"));
        }
    }
    return {};
}

auto MakePhysicalTableName(const std::string_view collectionName) -> std::string {
    std::string prefix;
    prefix.reserve(24);
    for (const unsigned char ch: collectionName) {
        if (prefix.size() >= 24) {
            break;
        }
        if (std::isalnum(ch)) {
            prefix.push_back(static_cast<char>(std::tolower(ch)));
        } else {
            prefix.push_back('_');
        }
    }
    if (prefix.empty()) {
        prefix = "c";
    }
    return std::format("col_{}_{:016x}", prefix, Utils::Fnv1a64(collectionName));
}

auto MakePhysicalIndexName(const std::string_view collectionName, const std::string_view fieldPath) -> std::string {
    return std::format("idx_{:016x}_{:016x}", Utils::Fnv1a64(collectionName), Utils::Fnv1a64(fieldPath));
}

auto MakeSqliteJsonPathLiteral(const std::string_view fieldPath) -> Expected<std::string> {
    if (auto valid = ValidateFieldPath(fieldPath); !valid) {
        return Unexpected(std::move(valid).error());
    }
    std::string jsonPath = "$";
    for (const auto seg: SplitDotPath(fieldPath)) {
        const bool simpleIdent =
                std::ranges::all_of(seg, [](const unsigned char ch) { return std::isalnum(ch) || ch == '_'; });
        jsonPath.push_back('.');
        if (simpleIdent) {
            jsonPath.append(seg);
        } else {
            jsonPath.push_back('"');
            for (const char ch: seg) {
                if (ch == '"' || ch == '\\') {
                    jsonPath.push_back('\\');
                }
                jsonPath.push_back(ch);
            }
            jsonPath.push_back('"');
        }
    }
    std::string sqlLiteral = "'";
    for (const char ch: jsonPath) {
        if (ch == '\'') {
            sqlLiteral += "''";
        } else {
            sqlLiteral.push_back(ch);
        }
    }
    sqlLiteral.push_back('\'');
    return sqlLiteral;
}

auto ExtractDocumentId(const Reflect::BridgeValue& doc) -> std::optional<std::string> {
    if (!doc.isObject()) {
        return std::nullopt;
    }
    if (const auto* rawId = doc.findField("_id"); rawId != nullptr) {
        if (auto extracted = IdValueToString(*rawId); extracted.has_value()) {
            return extracted;
        }
    }
    if (const auto* fallbackId = doc.findField("id"); fallbackId != nullptr) {
        if (auto extracted = IdValueToString(*fallbackId); extracted.has_value()) {
            return extracted;
        }
    }
    return std::nullopt;
}

auto NormalizeDocumentForWrite(const Reflect::BridgeValue& doc, const std::string_view forcedId)
        -> Expected<NormalizedDocument> {
    if (!doc.isObject()) {
        return Unexpected(MakeError(ErrorCategory::Storage,
                                    CommonErrorCode::InvalidArgument,
                                    "collection document must be an object, got " + std::string(doc.kindName())));
    }
    if (auto valid = ValidatePersistableBridgeValue(doc); !valid) {
        return Unexpected(std::move(valid).error());
    }

    auto  snap   = SnapshotBridgeValue(doc);
    auto& fields = std::get<Reflect::BridgeValue::Object>(snap.data);

    std::string resolvedId;
    if (!forcedId.empty()) {
        if (const auto* existingUnderscoreId = FindObjectEntry(fields, "_id"); existingUnderscoreId != nullptr) {
            if (const auto existingStr = IdValueToString(*existingUnderscoreId);
                existingStr.has_value() && *existingStr != forcedId) {
                return Unexpected(MakeError(ErrorCategory::Storage,
                                            CommonErrorCode::InvalidArgument,
                                            "document '_id' ('" + *existingStr + "') does not match target id ('" +
                                                    std::string{forcedId} + "')"));
            }
        }
        resolvedId = std::string{forcedId};
    } else {
        if (const auto* rawId = FindObjectEntry(fields, "_id"); rawId != nullptr) {
            if (auto extracted = IdValueToString(*rawId); extracted.has_value()) {
                resolvedId = std::move(*extracted);
            }
        }
        if (resolvedId.empty()) {
            if (const auto* fallbackId = FindObjectEntry(fields, "id"); fallbackId != nullptr) {
                if (auto extracted = IdValueToString(*fallbackId); extracted.has_value()) {
                    resolvedId = std::move(*extracted);
                }
            }
        }
        if (resolvedId.empty()) {
            resolvedId = GenerateSortableDocumentId();
        }
    }

    if (auto* underscoreSlot = FindObjectEntry(fields, "_id"); underscoreSlot != nullptr) {
        *underscoreSlot = Reflect::BridgeValue{resolvedId};
    } else {
        fields.insert(fields.begin(), std::pair<std::string, Reflect::BridgeValue>{"_id", resolvedId});
    }

    if (auto* plainIdSlot = FindObjectEntry(fields, "id"); plainIdSlot != nullptr) {
        if (const auto* s = std::get_if<std::string>(&plainIdSlot->data); s != nullptr && s->empty()) {
            *plainIdSlot = Reflect::BridgeValue{resolvedId};
        }
    }

    return NormalizedDocument{
            .id       = std::move(resolvedId),
            .document = std::move(snap),
    };
}

auto GetNestedField(const Reflect::BridgeValue& doc, const std::string_view fieldPath) -> const Reflect::BridgeValue* {
    if (!doc.isObject() || fieldPath.empty()) {
        return nullptr;
    }
    if (fieldPath.find('.') == std::string_view::npos) {
        return doc.findField(fieldPath);
    }
    const Reflect::BridgeValue* cur = &doc;
    for (const auto seg: SplitDotPath(fieldPath)) {
        if (cur == nullptr || !cur->isObject()) {
            return nullptr;
        }
        cur = cur->findField(seg);
    }
    return cur;
}

void SetNestedField(Reflect::BridgeValue::Object& obj, const std::string_view fieldPath, Reflect::BridgeValue value) {
    if (fieldPath.find('.') == std::string_view::npos) {
        if (auto* slot = FindObjectEntry(obj, fieldPath); slot != nullptr) {
            *slot = std::move(value);
        } else {
            obj.emplace_back(std::string{fieldPath}, std::move(value));
        }
        return;
    }
    const auto                    parts = SplitDotPath(fieldPath);
    Reflect::BridgeValue::Object* cur   = &obj;
    for (std::size_t i = 0; i + 1 < parts.size(); ++i) {
        const auto seg  = parts[i];
        auto*      slot = FindObjectEntry(*cur, seg);
        if (slot == nullptr) {
            cur->emplace_back(std::string{seg}, Reflect::BridgeValue{Reflect::BridgeValue::Object{}});
            slot = &cur->back().second;
        } else if (!slot->isObject()) {
            *slot = Reflect::BridgeValue{Reflect::BridgeValue::Object{}};
        }
        cur = &std::get<Reflect::BridgeValue::Object>(slot->data);
    }
    const auto leaf = parts.back();
    if (auto* slot = FindObjectEntry(*cur, leaf); slot != nullptr) {
        *slot = std::move(value);
    } else {
        cur->emplace_back(std::string{leaf}, std::move(value));
    }
}

bool UnsetNestedField(Reflect::BridgeValue::Object& obj, const std::string_view fieldPath) {
    if (fieldPath.find('.') == std::string_view::npos) {
        const auto erased = obj.eraseKey(fieldPath);
        return erased > 0;
    }
    const auto                    parts = SplitDotPath(fieldPath);
    Reflect::BridgeValue::Object* cur   = &obj;
    for (std::size_t i = 0; i + 1 < parts.size(); ++i) {
        auto* slot = FindObjectEntry(*cur, parts[i]);
        if (slot == nullptr || !slot->isObject()) {
            return false;
        }
        cur = &std::get<Reflect::BridgeValue::Object>(slot->data);
    }
    const auto leaf   = parts.back();
    const auto erased = cur->eraseKey(leaf);
    return erased > 0;
}

bool BridgeValuesEqual(const Reflect::BridgeValue& lhs, const Reflect::BridgeValue& rhs) noexcept {
    if (lhs.isNull() && rhs.isNull()) {
        return true;
    }
    if (const auto* lb = std::get_if<bool>(&lhs.data)) {
        const auto* rb = std::get_if<bool>(&rhs.data);
        return rb != nullptr && *lb == *rb;
    }
    if (IsNumericValue(lhs) && IsNumericValue(rhs)) {
        return CompareNumerics(lhs, rhs) == 0;
    }
    if (const auto* ls = std::get_if<std::string>(&lhs.data)) {
        const auto* rs = std::get_if<std::string>(&rhs.data);
        return rs != nullptr && *ls == *rs;
    }
    if (const auto lb = ExtractBytesSpan(lhs); lb.has_value()) {
        const auto rb = ExtractBytesSpan(rhs);
        return rb.has_value() && std::ranges::equal(*lb, *rb);
    }
    if (lhs.isArray() && rhs.isArray()) {
        const auto& la = lhs.asArray();
        const auto& ra = rhs.asArray();
        if (la.size() != ra.size()) {
            return false;
        }
        for (std::size_t i = 0; i < la.size(); ++i) {
            if (!BridgeValuesEqual(la[i], ra[i])) {
                return false;
            }
        }
        return true;
    }
    if (lhs.isObject() && rhs.isObject()) {
        const auto& lo = lhs.asObject();
        const auto& ro = rhs.asObject();
        if (lo.size() != ro.size()) {
            return false;
        }
        for (const auto& [k, lv]: lo) {
            const auto* rv = rhs.findField(k);
            if (rv == nullptr || !BridgeValuesEqual(lv, *rv)) {
                return false;
            }
        }
        return true;
    }
    return false;
}

int CompareBridgeValues(const Reflect::BridgeValue* lhs, const Reflect::BridgeValue* rhs) noexcept {
    const int lr = ValueCategoryRank(lhs);
    const int rr = ValueCategoryRank(rhs);
    if (lr != rr) {
        return lr < rr ? -1 : 1;
    }
    if (lr == 0) {
        return 0;
    }
    if (lr == 1) {
        const bool lb = std::get<bool>(lhs->data);
        const bool rb = std::get<bool>(rhs->data);
        return lb == rb ? 0 : (!lb ? -1 : 1);
    }
    if (lr == 2) {
        return CompareNumerics(*lhs, *rhs);
    }
    if (lr == 3) {
        const auto& ls = std::get<std::string>(lhs->data);
        const auto& rs = std::get<std::string>(rhs->data);
        const int   c  = ls.compare(rs);
        return c < 0 ? -1 : (c > 0 ? 1 : 0);
    }
    if (lr == 4) {
        const auto lb = *ExtractBytesSpan(*lhs);
        const auto rb = *ExtractBytesSpan(*rhs);
        if (std::ranges::lexicographical_compare(lb, rb)) {
            return -1;
        }
        if (std::ranges::lexicographical_compare(rb, lb)) {
            return 1;
        }
        return 0;
    }
    if (lr == 5) {
        const auto&       la = lhs->asArray();
        const auto&       ra = rhs->asArray();
        const std::size_t n  = std::min(la.size(), ra.size());
        for (std::size_t i = 0; i < n; ++i) {
            if (const int c = CompareBridgeValues(&la[i], &ra[i]); c != 0) {
                return c;
            }
        }
        return la.size() < ra.size() ? -1 : (la.size() > ra.size() ? 1 : 0);
    }
    if (lr == 6) {
        using EntryPtr            = const std::pair<std::string, Reflect::BridgeValue>*;
        const auto& lo            = lhs->asObject();
        const auto& ro            = rhs->asObject();
        auto        collectSorted = [](const Reflect::BridgeValue::Object& src) {
            std::vector<EntryPtr> ptrs;
            ptrs.reserve(src.size());
            for (const auto& entry: src) {
                ptrs.push_back(&entry);
            }
            std::ranges::sort(ptrs, [](const EntryPtr a, const EntryPtr b) { return a->first < b->first; });
            return ptrs;
        };
        const auto        lSorted = collectSorted(lo);
        const auto        rSorted = collectSorted(ro);
        const std::size_t n       = std::min(lSorted.size(), rSorted.size());
        for (std::size_t i = 0; i < n; ++i) {
            if (const int kc = lSorted[i]->first.compare(rSorted[i]->first); kc != 0) {
                return kc < 0 ? -1 : 1;
            }
            if (const int vc = CompareBridgeValues(&lSorted[i]->second, &rSorted[i]->second); vc != 0) {
                return vc;
            }
        }
        return lSorted.size() < rSorted.size() ? -1 : (lSorted.size() > rSorted.size() ? 1 : 0);
    }
    return 0;
}

auto ValidateFilter(const Reflect::BridgeValue& filter) -> Expected<void> {
    if (filter.isNull()) {
        return {};
    }
    if (!filter.isObject()) {
        return Unexpected(MakeError(ErrorCategory::Storage,
                                    CommonErrorCode::InvalidArgument,
                                    "query filter must be an object, got " + std::string(filter.kindName())));
    }
    for (const auto& [key, val]: filter.asObject()) {
        if (key == "$and" || key == "$or") {
            if (!val.isArray()) {
                return Unexpected(MakeError(ErrorCategory::Storage,
                                            CommonErrorCode::InvalidArgument,
                                            "'" + key + "' operator requires an array of filter objects"));
            }
            for (const auto& sub: val.asArray()) {
                if (sub.isNull() || !sub.isObject()) {
                    return Unexpected(MakeError(ErrorCategory::Storage,
                                                CommonErrorCode::InvalidArgument,
                                                "'" + key + "' clauses must be filter objects"));
                }
                if (auto valid = ValidateFilter(sub); !valid) {
                    return valid;
                }
            }
            continue;
        }
        if (key == "$not") {
            if (val.isNull() || !val.isObject()) {
                return Unexpected(MakeError(ErrorCategory::Storage,
                                            CommonErrorCode::InvalidArgument,
                                            "'$not' operator requires a filter object"));
            }
            if (auto valid = ValidateFilter(val); !valid) {
                return valid;
            }
            continue;
        }
        if (!key.empty() && key[0] == '$') {
            return Unexpected(MakeError(ErrorCategory::Storage,
                                        CommonErrorCode::InvalidArgument,
                                        "unknown top-level filter operator '" + key + "'"));
        }
        if (auto validPath = ValidateFieldPath(key); !validPath) {
            return validPath;
        }
        if (IsOperatorObject(val)) {
            for (const auto& [op, operand]: val.asObject()) {
                if (!IsKnownFieldOperator(op)) {
                    return Unexpected(MakeError(ErrorCategory::Storage,
                                                CommonErrorCode::InvalidArgument,
                                                "unsupported filter operator '" + op + "' on field '" + key + "'"));
                }
                if ((op == "$in" || op == "$nin") && !operand.isArray()) {
                    return Unexpected(MakeError(ErrorCategory::Storage,
                                                CommonErrorCode::InvalidArgument,
                                                "'" + op + "' operator requires an array operand"));
                }
                if (op == "$exists" && !std::holds_alternative<bool>(operand.data)) {
                    return Unexpected(MakeError(ErrorCategory::Storage,
                                                CommonErrorCode::InvalidArgument,
                                                "'$exists' operator requires a boolean operand"));
                }
                if ((op == "$startsWith" || op == "$endsWith") && !std::holds_alternative<std::string>(operand.data)) {
                    return Unexpected(MakeError(ErrorCategory::Storage,
                                                CommonErrorCode::InvalidArgument,
                                                "'" + op + "' operator requires a string operand"));
                }
            }
        }
    }
    return {};
}

namespace {

    [[nodiscard]] bool MatchesFieldOperator(const Reflect::BridgeValue* actual,
                                            const std::string_view      op,
                                            const Reflect::BridgeValue& operand) noexcept {
        if (op == "$exists") {
            const bool wantExists = std::get<bool>(operand.data);
            return (actual != nullptr) == wantExists;
        }
        if (op == "$eq") {
            if (operand.isNull()) {
                return actual == nullptr || actual->isNull();
            }
            return actual != nullptr && BridgeValuesEqual(*actual, operand);
        }
        if (op == "$ne") {
            return !MatchesFieldOperator(actual, "$eq", operand);
        }
        if (op == "$in") {
            for (const auto& candidate: operand.asArray()) {
                if (MatchesFieldOperator(actual, "$eq", candidate)) {
                    return true;
                }
            }
            return false;
        }
        if (op == "$nin") {
            return !MatchesFieldOperator(actual, "$in", operand);
        }
        if (actual == nullptr || actual->isNull()) {
            return false;
        }
        if (op == "$gt" || op == "$gte" || op == "$lt" || op == "$lte") {
            const int ar = ValueCategoryRank(actual);
            const int br = ValueCategoryRank(&operand);
            if (ar != br || ar == 0 || ar >= 5) {
                return false;
            }
            const int cmp = CompareBridgeValues(actual, &operand);
            if (op == "$gt") {
                return cmp > 0;
            }
            if (op == "$gte") {
                return cmp >= 0;
            }
            if (op == "$lt") {
                return cmp < 0;
            }
            return cmp <= 0;
        }
        if (op == "$startsWith") {
            const auto* actualStr = std::get_if<std::string>(&actual->data);
            const auto* prefix    = std::get_if<std::string>(&operand.data);
            return actualStr != nullptr && prefix != nullptr && actualStr->starts_with(*prefix);
        }
        if (op == "$endsWith") {
            const auto* actualStr = std::get_if<std::string>(&actual->data);
            const auto* suffix    = std::get_if<std::string>(&operand.data);
            return actualStr != nullptr && suffix != nullptr && actualStr->ends_with(*suffix);
        }
        if (op == "$contains") {
            if (const auto* actualStr = std::get_if<std::string>(&actual->data)) {
                const auto* sub = std::get_if<std::string>(&operand.data);
                return sub != nullptr && actualStr->find(*sub) != std::string::npos;
            }
            if (actual->isArray()) {
                for (const auto& elem: actual->asArray()) {
                    if (BridgeValuesEqual(elem, operand)) {
                        return true;
                    }
                }
            }
            return false;
        }
        return false;
    }

    [[nodiscard]] bool MatchesValidatedFilter(const Reflect::BridgeValue& doc,
                                              const Reflect::BridgeValue& filter) noexcept {
        if (filter.isNull()) {
            return true;
        }
        for (const auto& [key, val]: filter.asObject()) {
            if (key == "$and") {
                for (const auto& sub: val.asArray()) {
                    if (!MatchesValidatedFilter(doc, sub)) {
                        return false;
                    }
                }
                continue;
            }
            if (key == "$or") {
                const auto& clauses = val.asArray();
                if (clauses.empty()) {
                    return false;
                }
                const bool any =
                        std::ranges::any_of(clauses, [&](const auto& sub) { return MatchesValidatedFilter(doc, sub); });
                if (!any) {
                    return false;
                }
                continue;
            }
            if (key == "$not") {
                if (MatchesValidatedFilter(doc, val)) {
                    return false;
                }
                continue;
            }
            const auto* actual = GetNestedField(doc, key);
            if (IsOperatorObject(val)) {
                for (const auto& [op, operand]: val.asObject()) {
                    if (!MatchesFieldOperator(actual, op, operand)) {
                        return false;
                    }
                }
            } else {
                if (!MatchesFieldOperator(actual, "$eq", val)) {
                    return false;
                }
            }
        }
        return true;
    }

} // namespace

auto MatchesFilter(const Reflect::BridgeValue& doc, const Reflect::BridgeValue& filter) -> Expected<bool> {
    if (auto valid = ValidateFilter(filter); !valid) {
        return Unexpected(std::move(valid).error());
    }
    if (!doc.isObject()) {
        return false;
    }
    return MatchesValidatedFilter(doc, filter);
}

auto ApplyPatchToDocument(const Reflect::BridgeValue& existingDoc,
                          const std::string_view      expectedId,
                          const Reflect::BridgeValue& patch,
                          bool&                       outModified) -> Expected<Reflect::BridgeValue> {
    outModified = false;
    if (!existingDoc.isObject()) {
        return Unexpected(
                MakeError(ErrorCategory::Storage, CommonErrorCode::InvalidState, "stored document is not an object"));
    }
    if (!patch.isObject()) {
        return Unexpected(MakeError(ErrorCategory::Storage,
                                    CommonErrorCode::InvalidArgument,
                                    "update patch must be an object, got " + std::string(patch.kindName())));
    }
    if (auto valid = ValidatePersistableBridgeValue(patch); !valid) {
        return Unexpected(std::move(valid).error());
    }

    const auto& patchFields = patch.asObject();
    if (patchFields.empty()) {
        return existingDoc;
    }

    bool hasOperators = false;
    bool hasPlainKeys = false;
    for (const auto& k: patchFields | std::views::keys) {
        if (!k.empty() && k[0] == '$') {
            hasOperators = true;
        } else {
            hasPlainKeys = true;
        }
    }
    if (hasOperators && hasPlainKeys) {
        return Unexpected(MakeError(ErrorCategory::Storage,
                                    CommonErrorCode::InvalidArgument,
                                    "update patch cannot mix '$' update operators and plain field names at top level"));
    }

    Reflect::BridgeValue working = existingDoc;
    auto&                obj     = std::get<Reflect::BridgeValue::Object>(working.data);

    const auto applySetMap = [&](const Reflect::BridgeValue::Object& entries) -> Expected<void> {
        for (const auto& [fieldPath, val]: entries) {
            if (auto validPath = ValidateFieldPath(fieldPath); !validPath) {
                return validPath;
            }
            if (fieldPath == "_id") {
                const auto nextId = IdValueToString(val);
                if (!nextId.has_value() || *nextId != expectedId) {
                    return Unexpected(MakeError(ErrorCategory::Storage,
                                                CommonErrorCode::InvalidArgument,
                                                "cannot modify document primary key '_id'"));
                }
                continue;
            }
            auto snapped = SnapshotBridgeValue(val);
            if (const auto* cur = GetNestedField(working, fieldPath);
                cur == nullptr || !BridgeValuesEqual(*cur, snapped)) {
                SetNestedField(obj, fieldPath, std::move(snapped));
                outModified = true;
            }
        }
        return {};
    };

    if (!hasOperators) {
        if (auto res = applySetMap(patchFields); !res) {
            return Unexpected(std::move(res).error());
        }
        return working;
    }

    for (const auto& [op, payload]: patchFields) {
        if (op == "$set") {
            if (!payload.isObject()) {
                return Unexpected(MakeError(
                        ErrorCategory::Storage, CommonErrorCode::InvalidArgument, "'$set' payload must be an object"));
            }
            if (auto res = applySetMap(payload.asObject()); !res) {
                return Unexpected(std::move(res).error());
            }
        } else if (op == "$unset") {
            std::vector<std::string> paths;
            if (payload.isArray()) {
                for (const auto& elem: payload.asArray()) {
                    const auto* s = std::get_if<std::string>(&elem.data);
                    if (s == nullptr) {
                        return Unexpected(MakeError(ErrorCategory::Storage,
                                                    CommonErrorCode::InvalidArgument,
                                                    "'$unset' array entries must be field path strings"));
                    }
                    paths.push_back(*s);
                }
            } else if (payload.isObject()) {
                for (const auto& k: payload.asObject() | std::views::keys) {
                    paths.push_back(k);
                }
            } else {
                return Unexpected(MakeError(ErrorCategory::Storage,
                                            CommonErrorCode::InvalidArgument,
                                            "'$unset' payload must be an array of field paths or an object"));
            }
            for (const auto& fieldPath: paths) {
                if (auto validPath = ValidateFieldPath(fieldPath); !validPath) {
                    return Unexpected(std::move(validPath).error());
                }
                if (fieldPath == "_id") {
                    return Unexpected(MakeError(ErrorCategory::Storage,
                                                CommonErrorCode::InvalidArgument,
                                                "cannot unset document primary key '_id'"));
                }
                if (UnsetNestedField(obj, fieldPath)) {
                    outModified = true;
                }
            }
        } else if (op == "$inc") {
            if (!payload.isObject()) {
                return Unexpected(MakeError(
                        ErrorCategory::Storage, CommonErrorCode::InvalidArgument, "'$inc' payload must be an object"));
            }
            for (const auto& [fieldPath, deltaVal]: payload.asObject()) {
                if (auto validPath = ValidateFieldPath(fieldPath); !validPath) {
                    return Unexpected(std::move(validPath).error());
                }
                if (fieldPath == "_id") {
                    return Unexpected(MakeError(ErrorCategory::Storage,
                                                CommonErrorCode::InvalidArgument,
                                                "cannot increment document primary key '_id'"));
                }
                if (!IsNumericValue(deltaVal)) {
                    return Unexpected(MakeError(ErrorCategory::Storage,
                                                CommonErrorCode::InvalidArgument,
                                                "'$inc' delta for '" + fieldPath + "' must be numeric"));
                }
                const auto* cur = GetNestedField(working, fieldPath);
                if (cur != nullptr && !cur->isNull() && !IsNumericValue(*cur)) {
                    return Unexpected(MakeError(ErrorCategory::Storage,
                                                CommonErrorCode::InvalidArgument,
                                                "cannot apply '$inc' to non-numeric field '" + fieldPath + "'"));
                }
                Reflect::BridgeValue nextNum;
                if (const auto* di = std::get_if<std::int64_t>(&deltaVal.data)) {
                    if (cur == nullptr || cur->isNull()) {
                        nextNum = Reflect::BridgeValue{*di};
                    } else if (const auto* ci = std::get_if<std::int64_t>(&cur->data)) {
                        nextNum = Reflect::BridgeValue{*ci + *di};
                    } else {
                        nextNum = Reflect::BridgeValue{NumericToDouble(*cur) + static_cast<double>(*di)};
                    }
                } else {
                    const double curD   = (cur == nullptr || cur->isNull()) ? 0.0 : NumericToDouble(*cur);
                    const double deltaD = NumericToDouble(deltaVal);
                    nextNum             = Reflect::BridgeValue{curD + deltaD};
                }
                if (cur == nullptr || !BridgeValuesEqual(*cur, nextNum)) {
                    SetNestedField(obj, fieldPath, std::move(nextNum));
                    outModified = true;
                }
            }
        } else if (op == "$push") {
            if (!payload.isObject()) {
                return Unexpected(MakeError(
                        ErrorCategory::Storage, CommonErrorCode::InvalidArgument, "'$push' payload must be an object"));
            }
            for (const auto& [fieldPath, itemVal]: payload.asObject()) {
                if (auto validPath = ValidateFieldPath(fieldPath); !validPath) {
                    return Unexpected(std::move(validPath).error());
                }
                if (fieldPath == "_id") {
                    return Unexpected(MakeError(
                            ErrorCategory::Storage, CommonErrorCode::InvalidArgument, "cannot '$push' onto '_id'"));
                }
                const auto*                 cur = GetNestedField(working, fieldPath);
                Reflect::BridgeValue::Array arr;
                if (cur != nullptr && !cur->isNull()) {
                    if (!cur->isArray()) {
                        return Unexpected(MakeError(ErrorCategory::Storage,
                                                    CommonErrorCode::InvalidArgument,
                                                    "cannot apply '$push' to non-array field '" + fieldPath + "'"));
                    }
                    arr = cur->asArray();
                }
                arr.push_back(SnapshotBridgeValue(itemVal));
                SetNestedField(obj, fieldPath, Reflect::BridgeValue{std::move(arr)});
                outModified = true;
            }
        } else if (op == "$pull") {
            if (!payload.isObject()) {
                return Unexpected(MakeError(
                        ErrorCategory::Storage, CommonErrorCode::InvalidArgument, "'$pull' payload must be an object"));
            }
            for (const auto& [fieldPath, targetVal]: payload.asObject()) {
                if (auto validPath = ValidateFieldPath(fieldPath); !validPath) {
                    return Unexpected(std::move(validPath).error());
                }
                if (fieldPath == "_id") {
                    return Unexpected(MakeError(
                            ErrorCategory::Storage, CommonErrorCode::InvalidArgument, "cannot '$pull' from '_id'"));
                }
                const auto* cur = GetNestedField(working, fieldPath);
                if (cur == nullptr || cur->isNull()) {
                    continue;
                }
                if (!cur->isArray()) {
                    return Unexpected(MakeError(ErrorCategory::Storage,
                                                CommonErrorCode::InvalidArgument,
                                                "cannot apply '$pull' to non-array field '" + fieldPath + "'"));
                }
                auto       arr     = cur->asArray();
                const auto removed = std::erase_if(
                        arr, [&](const Reflect::BridgeValue& elem) { return BridgeValuesEqual(elem, targetVal); });
                if (removed > 0) {
                    SetNestedField(obj, fieldPath, Reflect::BridgeValue{std::move(arr)});
                    outModified = true;
                }
            }
        } else {
            return Unexpected(MakeError(ErrorCategory::Storage,
                                        CommonErrorCode::InvalidArgument,
                                        "unsupported update operator '" + op + "'"));
        }
    }
    return working;
}

auto SortAndSliceDocuments(std::vector<Reflect::BridgeValue> docs, const FindOptions& options)
        -> std::vector<Reflect::BridgeValue> {
    if (!options.sort.empty()) {
        std::ranges::stable_sort(docs, [&](const Reflect::BridgeValue& a, const Reflect::BridgeValue& b) {
            for (const auto& [field, order]: options.sort) {
                const auto* va = GetNestedField(a, field);
                const auto* vb = GetNestedField(b, field);
                if (const int cmp = CompareBridgeValues(va, vb); cmp != 0) {
                    return order == SortOrder::Asc ? cmp < 0 : cmp > 0;
                }
            }
            return false;
        });
    }
    if (options.offset >= docs.size()) {
        return {};
    }
    const std::size_t start = options.offset;
    const std::size_t count =
            options.limit.has_value() ? std::min(*options.limit, docs.size() - start) : (docs.size() - start);
    std::vector<Reflect::BridgeValue> sliced;
    sliced.reserve(count);
    for (std::size_t i = 0; i < count; ++i) {
        sliced.push_back(std::move(docs[start + i]));
    }
    return sliced;
}

namespace {

    [[nodiscard]] auto NextPrefixUpperBound(const std::string_view prefix) -> std::optional<std::string> {
        std::string upper{prefix};
        while (!upper.empty()) {
            if (const auto last = static_cast<unsigned char>(upper.back()); last < 0xFFu) {
                upper.back() = static_cast<char>(last + 1u);
                return upper;
            }
            upper.pop_back();
        }
        return std::nullopt;
    }

    [[nodiscard]] auto CompileScalarEqSql(const std::string_view      fieldPath,
                                          const std::string&          extractExpr,
                                          const std::string&          typeExpr,
                                          const Reflect::BridgeValue& operand,
                                          std::vector<SqlValue>&      bindings,
                                          bool&                       requiresPostFilter) -> std::string {
        if (fieldPath == "_id") {
            if (const auto* s = std::get_if<std::string>(&operand.data)) {
                bindings.emplace_back(*s);
                return "\"_id\" = ?";
            }
            requiresPostFilter = true;
            return "0";
        }
        if (operand.isNull()) {
            return std::format("({} IS NULL)", extractExpr);
        }
        if (const auto* b = std::get_if<bool>(&operand.data)) {
            return std::format("({} = {} AND {} = '{}')", extractExpr, *b ? 1 : 0, typeExpr, *b ? "true" : "false");
        }
        if (IsNumericValue(operand)) {
            if (const auto* u = std::get_if<std::uint64_t>(&operand.data);
                u != nullptr && *u > static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max())) {
                requiresPostFilter = true;
                return "1";
            }
            if (const auto* i = std::get_if<std::int64_t>(&operand.data)) {
                bindings.emplace_back(*i);
            } else if (const auto* u = std::get_if<std::uint64_t>(&operand.data)) {
                bindings.emplace_back(static_cast<std::int64_t>(*u));
            } else {
                bindings.emplace_back(std::get<double>(operand.data));
            }
            return std::format("({} = ? AND {} IN ('integer', 'real'))", extractExpr, typeExpr);
        }
        if (const auto* s = std::get_if<std::string>(&operand.data)) {
            bindings.emplace_back(*s);
            return std::format("({} = ? AND {} = 'text')", extractExpr, typeExpr);
        }
        requiresPostFilter = true;
        return "1";
    }

    [[nodiscard]] auto CompileFilterRec(const Reflect::BridgeValue& filter,
                                        std::vector<SqlValue>&      bindings,
                                        bool&                       requiresPostFilter) -> Expected<std::string> {
        if (filter.isNull()) {
            return std::string{"1"};
        }
        std::vector<std::string> conjuncts;
        for (const auto& [key, val]: filter.asObject()) {
            if (key == "$and") {
                for (const auto& sub: val.asArray()) {
                    auto compiled = CompileFilterRec(sub, bindings, requiresPostFilter);
                    if (!compiled) {
                        return compiled;
                    }
                    conjuncts.push_back(std::move(*compiled));
                }
                continue;
            }
            if (key == "$or") {
                const auto& clauses = val.asArray();
                if (clauses.empty()) {
                    conjuncts.emplace_back("0");
                    continue;
                }
                std::string disj = "(";
                for (std::size_t i = 0; i < clauses.size(); ++i) {
                    if (i > 0) {
                        disj += " OR ";
                    }
                    auto sub = CompileFilterRec(clauses[i], bindings, requiresPostFilter);
                    if (!sub) {
                        return sub;
                    }
                    disj += *sub;
                }
                disj.push_back(')');
                conjuncts.push_back(std::move(disj));
                continue;
            }
            if (key == "$not") {
                auto sub = CompileFilterRec(val, bindings, requiresPostFilter);
                if (!sub) {
                    return sub;
                }
                if (requiresPostFilter) {
                    conjuncts.emplace_back("1");
                } else {
                    conjuncts.push_back(std::format("(NOT ({}))", *sub));
                }
                continue;
            }

            auto pathLit = MakeSqliteJsonPathLiteral(key);
            if (!pathLit) {
                return Unexpected(std::move(pathLit).error());
            }
            const std::string extractExpr =
                    key == "_id" ? std::string{"\"_id\""} : std::format("json_extract(doc, {})", *pathLit);
            const std::string typeExpr = std::format("json_type(doc, {})", *pathLit);

            if (!IsOperatorObject(val)) {
                conjuncts.push_back(CompileScalarEqSql(key, extractExpr, typeExpr, val, bindings, requiresPostFilter));
                continue;
            }

            for (const auto& [op, operand]: val.asObject()) {
                if (op == "$eq") {
                    conjuncts.push_back(
                            CompileScalarEqSql(key, extractExpr, typeExpr, operand, bindings, requiresPostFilter));
                } else if (op == "$ne") {
                    bool subPost = false;
                    auto eqSql   = CompileScalarEqSql(key, extractExpr, typeExpr, operand, bindings, subPost);
                    if (subPost) {
                        requiresPostFilter = true;
                        conjuncts.emplace_back("1");
                    } else {
                        conjuncts.push_back(std::format("(NOT ({}))", eqSql));
                    }
                } else if (op == "$exists") {
                    const bool want = std::get<bool>(operand.data);
                    if (key == "_id") {
                        conjuncts.emplace_back(want ? "1" : "0");
                    } else {
                        conjuncts.push_back(std::format("({} IS {}NULL)", typeExpr, want ? "NOT " : ""));
                    }
                } else if (op == "$gt" || op == "$gte" || op == "$lt" || op == "$lte") {
                    const std::string_view sqlOp = op == "$gt" ? ">" : op == "$gte" ? ">=" : op == "$lt" ? "<" : "<=";
                    if (const auto* s = std::get_if<std::string>(&operand.data)) {
                        bindings.emplace_back(*s);
                        if (key == "_id") {
                            conjuncts.push_back(std::format("(\"_id\" {} ?)", sqlOp));
                        } else {
                            conjuncts.push_back(std::format("({} {} ? AND {} = 'text')", extractExpr, sqlOp, typeExpr));
                        }
                    } else if (IsNumericValue(operand) && key != "_id") {
                        if (const auto* u = std::get_if<std::uint64_t>(&operand.data);
                            u != nullptr && *u > static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max())) {
                            requiresPostFilter = true;
                            conjuncts.emplace_back("1");
                        } else {
                            if (const auto* i = std::get_if<std::int64_t>(&operand.data)) {
                                bindings.emplace_back(*i);
                            } else if (const auto* u2 = std::get_if<std::uint64_t>(&operand.data)) {
                                bindings.emplace_back(static_cast<std::int64_t>(*u2));
                            } else {
                                bindings.emplace_back(std::get<double>(operand.data));
                            }
                            conjuncts.push_back(std::format(
                                    "({} {} ? AND {} IN ('integer', 'real'))", extractExpr, sqlOp, typeExpr));
                        }
                    } else {
                        requiresPostFilter = true;
                        conjuncts.emplace_back("1");
                    }
                } else if (op == "$in") {
                    if (const auto& items = operand.asArray(); items.empty()) {
                        conjuncts.emplace_back("0");
                    } else {
                        std::string disj = "(";
                        for (std::size_t i = 0; i < items.size(); ++i) {
                            if (i > 0) {
                                disj += " OR ";
                            }
                            disj += CompileScalarEqSql(
                                    key, extractExpr, typeExpr, items[i], bindings, requiresPostFilter);
                        }
                        disj.push_back(')');
                        conjuncts.push_back(std::move(disj));
                    }
                } else if (op == "$nin") {
                    if (const auto& items = operand.asArray(); items.empty()) {
                        conjuncts.emplace_back("1");
                    } else {
                        bool                     subPost = false;
                        std::vector<SqlValue>    subBindings;
                        std::vector<std::string> parts;
                        for (const auto& item: items) {
                            parts.push_back(CompileScalarEqSql(key, extractExpr, typeExpr, item, subBindings, subPost));
                        }
                        if (subPost) {
                            requiresPostFilter = true;
                            conjuncts.emplace_back("1");
                        } else {
                            for (auto& b: subBindings) {
                                bindings.push_back(std::move(b));
                            }
                            std::string expr = "(NOT (";
                            for (std::size_t i = 0; i < parts.size(); ++i) {
                                if (i > 0) {
                                    expr += " OR ";
                                }
                                expr += parts[i];
                            }
                            expr += "))";
                            conjuncts.push_back(std::move(expr));
                        }
                    }
                } else if (op == "$startsWith") {
                    const auto& prefix = std::get<std::string>(operand.data);
                    if (prefix.empty()) {
                        if (key == "_id") {
                            conjuncts.emplace_back("1");
                        } else {
                            conjuncts.push_back(std::format("({} = 'text')", typeExpr));
                        }
                    } else if (auto upper = NextPrefixUpperBound(prefix); upper.has_value()) {
                        bindings.emplace_back(prefix);
                        bindings.emplace_back(*upper);
                        if (key == "_id") {
                            conjuncts.emplace_back("(\"_id\" >= ? AND \"_id\" < ?)");
                        } else {
                            conjuncts.push_back(std::format(
                                    "({} >= ? AND {} < ? AND {} = 'text')", extractExpr, extractExpr, typeExpr));
                        }
                    } else {
                        requiresPostFilter = true;
                        conjuncts.emplace_back("1");
                    }
                } else {
                    requiresPostFilter = true;
                    conjuncts.emplace_back("1");
                }
            }
        }

        if (conjuncts.empty()) {
            return std::string{"1"};
        }
        std::string combined;
        for (std::size_t i = 0; i < conjuncts.size(); ++i) {
            if (i > 0) {
                combined += " AND ";
            }
            combined += conjuncts[i];
        }
        return combined;
    }

} // namespace

auto CompileSqliteFilter(const Reflect::BridgeValue& filter) -> Expected<CompiledSqlFilter> {
    if (auto valid = ValidateFilter(filter); !valid) {
        return Unexpected(std::move(valid).error());
    }
    CompiledSqlFilter out;
    auto              where = CompileFilterRec(filter, out.bindings, out.requiresPostFilter);
    if (!where) {
        return Unexpected(std::move(where).error());
    }
    out.whereClause = std::move(*where);
    return out;
}

auto CompileSqliteOrderBy(const std::span<const SortField> sortFields) -> Expected<std::string> {
    if (sortFields.empty()) {
        return std::string{"rowid ASC"};
    }
    std::string out;
    for (std::size_t i = 0; i < sortFields.size(); ++i) {
        if (i > 0) {
            out += ", ";
        }
        const auto& [field, order] = sortFields[i];
        auto pathLit               = MakeSqliteJsonPathLiteral(field);
        if (!pathLit) {
            return Unexpected(std::move(pathLit).error());
        }
        const std::string expr =
                field == "_id" ? std::string{"\"_id\""} : std::format("json_extract(doc, {})", *pathLit);
        out += expr;
        out += order == SortOrder::Desc ? " DESC" : " ASC";
    }
    out += ", rowid ASC";
    return out;
}

} // namespace CloverNT::Core::Storage
