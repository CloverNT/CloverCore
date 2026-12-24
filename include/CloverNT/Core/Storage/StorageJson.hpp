#pragma once
#include <CloverNT/API/Expected.hpp>
#include <CloverNT/API/HostEnv.hpp>
#include <CloverNT/API/Reflect/BridgeValue.hpp>
#include <CloverNT/API/Storage/StorageTypes.hpp>
#include <CloverNT/API/Utils/String.hpp>
#include <CloverNT/Core/Plugin/PluginOwner.hpp>

#include <nlohmann/json.hpp>

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <limits>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <variant>
#include <vector>

namespace CloverNT::Core::Storage {

inline constexpr std::string_view kMetaKey        = "$cloverMeta";
inline constexpr std::string_view kCollectionsKey = "$cloverCollections";
inline constexpr std::string_view kEscapedKvKey   = "$cloverEscapedKv";
inline constexpr std::string_view kBytesArrayKey  = "$cloverBytes";
inline constexpr std::string_view kBytesB64Key    = "$cloverB64";

struct CollectionSnapshot {
    std::vector<CloverNT::Storage::IndexInfo> indexes;
    std::vector<Reflect::BridgeValue>         documents;
};

struct StorageSnapshot {
    std::map<std::string, Reflect::BridgeValue, std::less<>> kv;
    std::map<std::string, CollectionSnapshot, std::less<>>   collections;
    std::int64_t                                             updatedAtMs{0};
};

[[nodiscard]] inline auto NowUnixMs() noexcept -> std::int64_t {
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch())
            .count();
}

[[nodiscard]] inline auto LegacyPluginFile(const std::string_view pluginName, const std::string_view filename)
        -> std::filesystem::path {
    const auto dirName = Utils::SanitizePathComponent(Plugin::LogicalNameOf(pluginName), "default");
    return Host::GetDataDirectory() / "plugins" / Utils::Utf8ToPath(dirName) / Utils::Utf8ToPath(filename);
}

[[nodiscard]] inline auto BridgeToJson(const Reflect::BridgeValue& val, const bool compactBytesB64 = true)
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
                        return nlohmann::json{{std::string{kBytesB64Key}, Utils::Base64Encode(alt)}};
                    }
                    nlohmann::json arr = nlohmann::json::array();
                    for (const auto b: alt) {
                        arr.push_back(b);
                    }
                    return nlohmann::json{{std::string{kBytesArrayKey}, std::move(arr)}};
                } else if constexpr (std::same_as<Alt, Reflect::BridgeTypedBytes>) {
                    const auto span = alt.buffer.alive() ? alt.buffer.u8Span() : std::span<const std::uint8_t>{};
                    if (compactBytesB64) {
                        return nlohmann::json{{std::string{kBytesB64Key}, Utils::Base64Encode(span)}};
                    }
                    nlohmann::json arr = nlohmann::json::array();
                    for (const auto b: span) {
                        arr.push_back(b);
                    }
                    return nlohmann::json{{std::string{kBytesArrayKey}, std::move(arr)}};
                } else if constexpr (std::same_as<Alt, Reflect::BridgeValue::Array>) {
                    nlohmann::json arr = nlohmann::json::array();
                    for (const auto& elem: alt) {
                        arr.push_back(BridgeToJson(elem, compactBytesB64));
                    }
                    return arr;
                } else if constexpr (std::same_as<Alt, Reflect::BridgeValue::Object>) {
                    nlohmann::json obj = nlohmann::json::object();
                    for (const auto& [k, v]: alt) {
                        obj[k] = BridgeToJson(v, compactBytesB64);
                    }
                    return obj;
                } else {
                    return nullptr;
                }
            },
            val.data);
}

[[nodiscard]] inline auto JsonToBridge(const nlohmann::json& j) -> Reflect::BridgeValue {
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
            arr.push_back(JsonToBridge(elem));
        }
        return Reflect::BridgeValue{std::move(arr)};
    }
    if (j.is_object()) {
        if (j.size() == 1) {
            if (const auto b64It = j.find(std::string{kBytesB64Key}); b64It != j.end() && b64It->is_string()) {
                if (auto decoded = Utils::Base64Decode(b64It->get_ref<const std::string&>()); decoded.has_value()) {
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
            obj.emplace_back(k, JsonToBridge(v));
        }
        return Reflect::BridgeValue{std::move(obj)};
    }
    return Reflect::BridgeValue{nullptr};
}

inline auto WriteJsonAtomic(const std::filesystem::path& path, const nlohmann::json& doc) -> Expected<void> {
    std::error_code ec;
    if (const auto parent = path.parent_path(); !parent.empty()) {
        std::filesystem::create_directories(parent, ec);
        if (ec) {
            return Unexpected(MakeError(ErrorCategory::Filesystem,
                                        CommonErrorCode::OperationFailed,
                                        "failed to create directory '" + Utils::PathToUtf8(parent) + "': " +
                                                ec.message()));
        }
    }
    auto tmpPath = path;
    tmpPath += ".tmp";
    {
        std::ofstream out(tmpPath, std::ios::binary | std::ios::trunc);
        if (!out) {
            return Unexpected(MakeError(ErrorCategory::Filesystem,
                                        CommonErrorCode::OperationFailed,
                                        "failed to open '" + Utils::PathToUtf8(tmpPath) + "' for writing"));
        }
        const std::string serialized = doc.dump(2);
        out.write(serialized.data(), static_cast<std::streamsize>(serialized.size()));
        out.put('\n');
        out.flush();
        if (!out) {
            return Unexpected(MakeError(ErrorCategory::Filesystem,
                                        CommonErrorCode::OperationFailed,
                                        "failed to write '" + Utils::PathToUtf8(tmpPath) + "'"));
        }
    }
    std::filesystem::rename(tmpPath, path, ec);
    if (ec) {
        std::error_code rmEc;
        std::filesystem::remove(path, rmEc);
        ec.clear();
        std::filesystem::rename(tmpPath, path, ec);
        if (ec) {
            return Unexpected(MakeError(ErrorCategory::Filesystem,
                                        CommonErrorCode::OperationFailed,
                                        "failed to commit '" + Utils::PathToUtf8(path) + "': " + ec.message()));
        }
    }
    return {};
}

[[nodiscard]] inline auto ReadJsonObject(const std::filesystem::path& path) -> Expected<nlohmann::json> {
    if (std::error_code ec; !std::filesystem::exists(path, ec) || ec) {
        return nlohmann::json::object();
    }
    std::ifstream in(path, std::ios::binary);
    if (!in) {
        return Unexpected(MakeError(ErrorCategory::Filesystem,
                                    CommonErrorCode::OperationFailed,
                                    "failed to open '" + Utils::PathToUtf8(path) + "'"));
    }
    try {
        nlohmann::json parsed;
        in >> parsed;
        if (!parsed.is_object()) {
            return Unexpected(MakeError(ErrorCategory::Json,
                                        CommonErrorCode::ParseFailed,
                                        "expected JSON root object in '" + Utils::PathToUtf8(path) + "'"));
        }
        return parsed;
    } catch (const std::exception& ex) {
        return Unexpected(
                MakeError(ErrorCategory::Json, CommonErrorCode::ParseFailed, std::string("invalid JSON: ") + ex.what()));
    }
}

[[nodiscard]] inline bool IsReservedEnvelopeKey(const std::string_view key) noexcept {
    return key.starts_with("$clover");
}

[[nodiscard]] inline auto SnapshotToJson(const StorageSnapshot& snap) -> nlohmann::json {
    nlohmann::json root = nlohmann::json::object();
    nlohmann::json esc  = nlohmann::json::object();

    for (const auto& [k, v]: snap.kv) {
        if (IsReservedEnvelopeKey(k)) {
            esc[k] = BridgeToJson(v);
        } else {
            root[k] = BridgeToJson(v);
        }
    }
    const bool hasEsc = !esc.empty();
    if (hasEsc) {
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
                docsArr.push_back(BridgeToJson(doc));
            }
            colObj["indexes"] = std::move(idxArr);
            colObj["docs"]    = std::move(docsArr);
            cols[colName]     = std::move(colObj);
        }
        root[std::string{kCollectionsKey}] = std::move(cols);
    }
    if (snap.updatedAtMs > 0 || !snap.collections.empty() || hasEsc) {
        root[std::string{kMetaKey}] = nlohmann::json{
                {"version", 2},
                {"updatedAtMs", snap.updatedAtMs > 0 ? snap.updatedAtMs : NowUnixMs()},
        };
    }
    return root;
}

[[nodiscard]] inline auto JsonToSnapshot(const nlohmann::json& root) -> Expected<StorageSnapshot> {
    if (!root.is_object()) {
        return Unexpected(
                MakeError(ErrorCategory::Json, CommonErrorCode::ParseFailed, "storage JSON root must be an object"));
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
                    snap.kv.insert_or_assign(ek, JsonToBridge(ev));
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
                        CloverNT::Storage::IndexInfo info;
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
                            colSnap.documents.push_back(JsonToBridge(docJson));
                        }
                    }
                }
                snap.collections.insert_or_assign(colName, std::move(colSnap));
            }
            continue;
        }
        snap.kv.insert_or_assign(k, JsonToBridge(v));
    }
    return snap;
}

inline void MergeDefaultsInto(nlohmann::json& target, const nlohmann::json& defaults, bool& mutated) {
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
            MergeDefaultsInto(target[k], v, mutated);
        }
    }
}

} // namespace CloverNT::Core::Storage
