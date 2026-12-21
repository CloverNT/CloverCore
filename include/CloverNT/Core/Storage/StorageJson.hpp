#pragma once
#include <CloverNT/API/Expected.hpp>
#include <CloverNT/API/HostEnv.hpp>
#include <CloverNT/API/Reflect/BridgeValue.hpp>
#include <CloverNT/API/Storage/StorageTypes.hpp>
#include <CloverNT/Core/PluginOwner.hpp>

#include <nlohmann/json.hpp>

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <variant>
#include <vector>

namespace CloverNT::Storage::Detail {

inline constexpr std::string_view kMetaKey        = "$cloverMeta";
inline constexpr std::string_view kCollectionsKey = "$cloverCollections";
inline constexpr std::string_view kEscapedKvKey   = "$cloverEscapedKv";
inline constexpr std::string_view kBytesArrayKey  = "$cloverBytes";
inline constexpr std::string_view kBytesB64Key    = "$cloverB64";

struct CollectionSnapshot {
    std::vector<IndexInfo>            indexes;
    std::vector<Reflect::BridgeValue> documents;
};

struct StorageSnapshot {
    std::map<std::string, Reflect::BridgeValue, std::less<>> kv;
    std::map<std::string, CollectionSnapshot, std::less<>>   collections;
    std::int64_t                                             updatedAtMs{0};
};

[[nodiscard]] inline auto nowUnixMs() noexcept -> std::int64_t {
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch())
            .count();
}

[[nodiscard]] inline auto pathToUtf8(const std::filesystem::path& path) -> std::string {
    const auto u8 = path.u8string();
    return std::string{reinterpret_cast<const char*>(u8.data()), u8.size()};
}

[[nodiscard]] inline auto utf8ToPath(const std::string_view utf8) -> std::filesystem::path {
    return std::filesystem::path{std::u8string_view{reinterpret_cast<const char8_t*>(utf8.data()), utf8.size()}};
}

[[nodiscard]] inline auto sanitizePluginDirName(const std::string_view raw) -> std::string {
    const auto  logical = Plugin::Detail::logicalNameOf(raw);
    std::string out;
    out.reserve(logical.size());
    for (const char ch: logical) {
        if (ch == '/' || ch == '\\' || ch == ':' || ch == '*' || ch == '?' || ch == '"' || ch == '<' || ch == '>' ||
            ch == '|') {
            out.push_back('_');
        } else {
            out.push_back(ch);
        }
    }
    return out.empty() ? "default" : out;
}

[[nodiscard]] inline auto legacyPluginFile(const std::string_view pluginName, const std::string_view filename)
        -> std::filesystem::path {
    return Host::dataDirectory() / "plugins" / utf8ToPath(sanitizePluginDirName(pluginName)) / utf8ToPath(filename);
}

[[nodiscard]] inline auto base64Encode(const std::span<const std::uint8_t> bytes) -> std::string {
    static constexpr char kAlphabet[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string           out;
    out.reserve(((bytes.size() + 2u) / 3u) * 4u);
    std::size_t i = 0;
    while (i + 3u <= bytes.size()) {
        const std::uint32_t triple = (static_cast<std::uint32_t>(bytes[i]) << 16u) |
                                     (static_cast<std::uint32_t>(bytes[i + 1u]) << 8u) |
                                     static_cast<std::uint32_t>(bytes[i + 2u]);
        out.push_back(kAlphabet[(triple >> 18u) & 0x3Fu]);
        out.push_back(kAlphabet[(triple >> 12u) & 0x3Fu]);
        out.push_back(kAlphabet[(triple >> 6u) & 0x3Fu]);
        out.push_back(kAlphabet[triple & 0x3Fu]);
        i += 3u;
    }
    const std::size_t rem = bytes.size() - i;
    if (rem == 1u) {
        const std::uint32_t triple = static_cast<std::uint32_t>(bytes[i]) << 16u;
        out.push_back(kAlphabet[(triple >> 18u) & 0x3Fu]);
        out.push_back(kAlphabet[(triple >> 12u) & 0x3Fu]);
        out.push_back('=');
        out.push_back('=');
    } else if (rem == 2u) {
        const std::uint32_t triple =
                (static_cast<std::uint32_t>(bytes[i]) << 16u) | (static_cast<std::uint32_t>(bytes[i + 1u]) << 8u);
        out.push_back(kAlphabet[(triple >> 18u) & 0x3Fu]);
        out.push_back(kAlphabet[(triple >> 12u) & 0x3Fu]);
        out.push_back(kAlphabet[(triple >> 6u) & 0x3Fu]);
        out.push_back('=');
    }
    return out;
}

[[nodiscard]] inline auto base64Decode(const std::string_view encoded) -> std::optional<std::vector<std::uint8_t>> {
    static constexpr auto kDecodeTable = [] {
        std::array<int, 256> table{};
        table.fill(-1);
        for (int i = 0; i < 26; ++i) {
            table[static_cast<std::size_t>('A' + i)] = i;
            table[static_cast<std::size_t>('a' + i)] = i + 26;
        }
        for (int i = 0; i < 10; ++i) {
            table[static_cast<std::size_t>('0' + i)] = i + 52;
        }
        table[static_cast<std::size_t>('+')] = 62;
        table[static_cast<std::size_t>('/')] = 63;
        return table;
    }();

    if (encoded.empty()) {
        return std::vector<std::uint8_t>{};
    }
    if (encoded.size() % 4u != 0u) {
        return std::nullopt;
    }
    std::vector<std::uint8_t> out;
    out.reserve(encoded.size() / 4u * 3u);
    for (std::size_t i = 0; i < encoded.size(); i += 4u) {
        const int a = kDecodeTable[static_cast<unsigned char>(encoded[i])];
        const int b = kDecodeTable[static_cast<unsigned char>(encoded[i + 1u])];
        const int c = encoded[i + 2u] == '=' ? -2 : kDecodeTable[static_cast<unsigned char>(encoded[i + 2u])];
        const int d = encoded[i + 3u] == '=' ? -2 : kDecodeTable[static_cast<unsigned char>(encoded[i + 3u])];
        if (a < 0 || b < 0 || c == -1 || d == -1 || (c == -2 && d != -2)) {
            return std::nullopt;
        }
        const std::uint32_t triple = (static_cast<std::uint32_t>(a) << 18u) | (static_cast<std::uint32_t>(b) << 12u) |
                                     (static_cast<std::uint32_t>(c > 0 ? c : 0) << 6u) |
                                     static_cast<std::uint32_t>(d > 0 ? d : 0);
        out.push_back(static_cast<std::uint8_t>((triple >> 16u) & 0xFFu));
        if (c != -2) {
            out.push_back(static_cast<std::uint8_t>((triple >> 8u) & 0xFFu));
        }
        if (d != -2) {
            out.push_back(static_cast<std::uint8_t>(triple & 0xFFu));
        }
    }
    return out;
}

[[nodiscard]] inline auto bridgeToJson(const Reflect::BridgeValue& val, const bool compactBytesB64 = true)
        -> nlohmann::json {
    return std::visit(
            [compactBytesB64]<class Alt>(const Alt& alt) -> nlohmann::json {
                if constexpr (std::same_as<Alt, std::nullptr_t>) {
                    return nullptr;
                } else if constexpr (std::same_as<Alt, bool> || std::same_as<Alt, std::int64_t> ||
                                     std::same_as<Alt, std::uint64_t> || std::same_as<Alt, double> ||
                                     std::same_as<Alt, std::string>) {
                    return alt;
                } else if constexpr (std::same_as<Alt, Reflect::BridgeValue::Bytes>) {
                    if (compactBytesB64) {
                        return nlohmann::json{{std::string{kBytesB64Key}, base64Encode(alt)}};
                    }
                    nlohmann::json arr = nlohmann::json::array();
                    for (const auto b: alt) {
                        arr.push_back(b);
                    }
                    return nlohmann::json{{std::string{kBytesArrayKey}, std::move(arr)}};
                } else if constexpr (std::same_as<Alt, Reflect::BridgeTypedBytes>) {
                    const auto span = alt.buffer.alive() ? alt.buffer.u8Span() : std::span<const std::uint8_t>{};
                    if (compactBytesB64) {
                        return nlohmann::json{{std::string{kBytesB64Key}, base64Encode(span)}};
                    }
                    nlohmann::json arr = nlohmann::json::array();
                    for (const auto b: span) {
                        arr.push_back(b);
                    }
                    return nlohmann::json{{std::string{kBytesArrayKey}, std::move(arr)}};
                } else if constexpr (std::same_as<Alt, Reflect::BridgeValue::Array>) {
                    nlohmann::json arr = nlohmann::json::array();
                    for (const auto& elem: alt) {
                        arr.push_back(bridgeToJson(elem, compactBytesB64));
                    }
                    return arr;
                } else if constexpr (std::same_as<Alt, Reflect::BridgeValue::Object>) {
                    nlohmann::json obj = nlohmann::json::object();
                    for (const auto& [k, v]: alt) {
                        obj[k] = bridgeToJson(v, compactBytesB64);
                    }
                    return obj;
                } else {
                    return nullptr;
                }
            },
            val.data);
}

[[nodiscard]] inline auto jsonToBridge(const nlohmann::json& j) -> Reflect::BridgeValue {
    if (j.is_null()) {
        return Reflect::BridgeValue{nullptr};
    }
    if (j.is_boolean()) {
        return Reflect::BridgeValue{j.get<bool>()};
    }
    if (j.is_number_unsigned()) {
        const auto u = j.get<std::uint64_t>();
        if (u <= static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max())) {
            return Reflect::BridgeValue{static_cast<std::int64_t>(u)};
        }
        return Reflect::BridgeValue{u};
    }
    if (j.is_number_integer()) {
        return Reflect::BridgeValue{j.get<std::int64_t>()};
    }
    if (j.is_number_float()) {
        return Reflect::BridgeValue{j.get<double>()};
    }
    if (j.is_string()) {
        return Reflect::BridgeValue{j.get<std::string>()};
    }
    if (j.is_array()) {
        Reflect::BridgeValue::Array arr;
        arr.reserve(j.size());
        for (const auto& elem: j) {
            arr.push_back(jsonToBridge(elem));
        }
        return Reflect::BridgeValue{std::move(arr)};
    }
    if (j.is_object()) {
        if (j.size() == 1) {
            if (const auto b64It = j.find(std::string{kBytesB64Key}); b64It != j.end() && b64It->is_string()) {
                if (auto decoded = base64Decode(b64It->get_ref<const std::string&>()); decoded.has_value()) {
                    return Reflect::BridgeValue{std::move(*decoded)};
                }
            }
            if (const auto arrIt = j.find(std::string{kBytesArrayKey}); arrIt != j.end() && arrIt->is_array()) {
                Reflect::BridgeValue::Bytes bytes;
                bytes.reserve(arrIt->size());
                for (const auto& item: *arrIt) {
                    if (item.is_number_unsigned() || item.is_number_integer()) {
                        bytes.push_back(static_cast<std::uint8_t>(item.get<int>() & 0xFF));
                    }
                }
                return Reflect::BridgeValue{std::move(bytes)};
            }
        }
        Reflect::BridgeValue::Object obj;
        obj.reserve(j.size());
        for (const auto& [k, v]: j.items()) {
            obj.emplace_back(k, jsonToBridge(v));
        }
        return Reflect::BridgeValue{std::move(obj)};
    }
    return Reflect::BridgeValue{nullptr};
}

inline auto writeJsonAtomic(const std::filesystem::path& path, const nlohmann::json& doc) -> Expected<void> {
    std::error_code ec;
    if (const auto parent = path.parent_path(); !parent.empty()) {
        std::filesystem::create_directories(parent, ec);
        if (ec) {
            return unexpected(makeError(ErrorCategory::Filesystem,
                                        CommonErrorCode::OperationFailed,
                                        "failed to create directory '" + pathToUtf8(parent) + "': " + ec.message()));
        }
    }
    auto tmpPath = path;
    tmpPath += ".tmp";
    {
        std::ofstream out(tmpPath, std::ios::binary | std::ios::trunc);
        if (!out) {
            return unexpected(makeError(ErrorCategory::Filesystem,
                                        CommonErrorCode::OperationFailed,
                                        "failed to open '" + pathToUtf8(tmpPath) + "' for writing"));
        }
        const std::string serialized = doc.dump(2);
        out.write(serialized.data(), static_cast<std::streamsize>(serialized.size()));
        out.put('\n');
        out.flush();
        if (!out) {
            return unexpected(makeError(ErrorCategory::Filesystem,
                                        CommonErrorCode::OperationFailed,
                                        "failed to write '" + pathToUtf8(tmpPath) + "'"));
        }
    }
    std::filesystem::rename(tmpPath, path, ec);
    if (ec) {
        std::error_code rmEc;
        std::filesystem::remove(path, rmEc);
        ec.clear();
        std::filesystem::rename(tmpPath, path, ec);
        if (ec) {
            return unexpected(makeError(ErrorCategory::Filesystem,
                                        CommonErrorCode::OperationFailed,
                                        "failed to commit '" + pathToUtf8(path) + "': " + ec.message()));
        }
    }
    return {};
}

[[nodiscard]] inline auto readJsonObject(const std::filesystem::path& path) -> Expected<nlohmann::json> {
    if (std::error_code ec; !std::filesystem::exists(path, ec) || ec) {
        return nlohmann::json::object();
    }
    std::ifstream in(path, std::ios::binary);
    if (!in) {
        return unexpected(makeError(ErrorCategory::Filesystem,
                                    CommonErrorCode::OperationFailed,
                                    "failed to open '" + pathToUtf8(path) + "'"));
    }
    try {
        nlohmann::json parsed;
        in >> parsed;
        if (!parsed.is_object()) {
            return unexpected(makeError(ErrorCategory::Json,
                                        CommonErrorCode::ParseFailed,
                                        "expected JSON root object in '" + pathToUtf8(path) + "'"));
        }
        return parsed;
    } catch (const std::exception& ex) {
        return unexpected(makeError(
                ErrorCategory::Json, CommonErrorCode::ParseFailed, std::string("invalid JSON: ") + ex.what()));
    }
}

[[nodiscard]] inline bool isReservedEnvelopeKey(const std::string_view key) noexcept {
    return key.starts_with("$clover");
}

[[nodiscard]] inline auto snapshotToJson(const StorageSnapshot& snap) -> nlohmann::json {
    nlohmann::json root = nlohmann::json::object();
    nlohmann::json esc  = nlohmann::json::object();

    for (const auto& [k, v]: snap.kv) {
        if (isReservedEnvelopeKey(k)) {
            esc[k] = bridgeToJson(v);
        } else {
            root[k] = bridgeToJson(v);
        }
    }
    if (!esc.empty()) {
        root[std::string{kEscapedKvKey}] = std::move(esc);
    }
    if (!snap.collections.empty()) {
        nlohmann::json cols = nlohmann::json::object();
        for (const auto& [colName, colSnap]: snap.collections) {
            nlohmann::json colObj  = nlohmann::json::object();
            nlohmann::json idxArr  = nlohmann::json::array();
            nlohmann::json docsArr = nlohmann::json::array();
            for (const auto& idx: colSnap.indexes) {
                idxArr.push_back(nlohmann::json{
                        {"name", idx.name},
                        {"field", idx.field},
                        {"unique", idx.unique},
                });
            }
            for (const auto& doc: colSnap.documents) {
                docsArr.push_back(bridgeToJson(doc));
            }
            colObj["indexes"] = std::move(idxArr);
            colObj["docs"]    = std::move(docsArr);
            cols[colName]     = std::move(colObj);
        }
        root[std::string{kCollectionsKey}] = std::move(cols);
    }
    if (snap.updatedAtMs > 0 || !snap.collections.empty() || !esc.empty()) {
        root[std::string{kMetaKey}] = nlohmann::json{
                {"version", 2},
                {"updatedAtMs", snap.updatedAtMs > 0 ? snap.updatedAtMs : nowUnixMs()},
        };
    }
    return root;
}

[[nodiscard]] inline auto jsonToSnapshot(const nlohmann::json& root) -> Expected<StorageSnapshot> {
    if (!root.is_object()) {
        return unexpected(
                makeError(ErrorCategory::Json, CommonErrorCode::ParseFailed, "storage JSON root must be an object"));
    }
    StorageSnapshot snap;
    for (const auto& [k, v]: root.items()) {
        if (k == kMetaKey) {
            if (v.is_object() && v.contains("updatedAtMs") && v["updatedAtMs"].is_number_integer()) {
                snap.updatedAtMs = v["updatedAtMs"].get<std::int64_t>();
            }
            continue;
        }
        if (k == kEscapedKvKey) {
            if (v.is_object()) {
                for (const auto& [ek, ev]: v.items()) {
                    snap.kv.insert_or_assign(ek, jsonToBridge(ev));
                }
            }
            continue;
        }
        if (k == kCollectionsKey) {
            if (!v.is_object()) {
                continue;
            }
            for (const auto& [colName, colVal]: v.items()) {
                if (!colVal.is_object()) {
                    continue;
                }
                CollectionSnapshot colSnap;
                if (const auto idxIt = colVal.find("indexes"); idxIt != colVal.end() && idxIt->is_array()) {
                    for (const auto& idxObj: *idxIt) {
                        if (!idxObj.is_object()) {
                            continue;
                        }
                        IndexInfo info;
                        if (idxObj.contains("field") && idxObj["field"].is_string()) {
                            info.field = idxObj["field"].get<std::string>();
                        }
                        if (info.field.empty()) {
                            continue;
                        }
                        if (idxObj.contains("name") && idxObj["name"].is_string()) {
                            info.name = idxObj["name"].get<std::string>();
                        } else {
                            info.name = info.field;
                        }
                        if (idxObj.contains("unique") && idxObj["unique"].is_boolean()) {
                            info.unique = idxObj["unique"].get<bool>();
                        }
                        colSnap.indexes.push_back(std::move(info));
                    }
                }
                if (const auto docsIt = colVal.find("docs"); docsIt != colVal.end() && docsIt->is_array()) {
                    colSnap.documents.reserve(docsIt->size());
                    for (const auto& docJson: *docsIt) {
                        if (docJson.is_object()) {
                            colSnap.documents.push_back(jsonToBridge(docJson));
                        }
                    }
                }
                snap.collections.insert_or_assign(colName, std::move(colSnap));
            }
            continue;
        }
        snap.kv.insert_or_assign(k, jsonToBridge(v));
    }
    return snap;
}

inline void mergeDefaultsInto(nlohmann::json& target, const nlohmann::json& defaults, bool& mutated) {
    if (!defaults.is_object()) {
        return;
    }
    if (!target.is_object()) {
        target  = defaults;
        mutated = true;
        return;
    }
    for (const auto& [k, v]: defaults.items()) {
        if (!target.contains(k)) {
            target[k] = v;
            mutated   = true;
        } else if (v.is_object() && target[k].is_object()) {
            mergeDefaultsInto(target[k], v, mutated);
        }
    }
}

} // namespace CloverNT::Storage::Detail
