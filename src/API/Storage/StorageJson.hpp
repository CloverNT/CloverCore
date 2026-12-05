#pragma once
#include <CloverNT/API/Expected.hpp>
#include <CloverNT/API/HostEnv.hpp>
#include <CloverNT/API/Reflect/BridgeValue.hpp>
#include <CloverNT/Core/PluginOwner.hpp>

#include <nlohmann/json.hpp>

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <variant>

namespace CloverNT::Storage::Detail {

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
    return Host::dataDirectory() / "plugins" / sanitizePluginDirName(pluginName) / filename;
}

[[nodiscard]] inline auto bridgeToJson(const Reflect::BridgeValue& val) -> nlohmann::json {
    return std::visit(
            []<class Alt>(const Alt& alt) -> nlohmann::json {
                if constexpr (std::same_as<Alt, std::nullptr_t>) {
                    return nullptr;
                } else if constexpr (std::same_as<Alt, bool> || std::same_as<Alt, std::int64_t> ||
                                     std::same_as<Alt, std::uint64_t> || std::same_as<Alt, double> ||
                                     std::same_as<Alt, std::string>) {
                    return alt;
                } else if constexpr (std::same_as<Alt, Reflect::BridgeValue::Bytes>) {
                    nlohmann::json arr = nlohmann::json::array();
                    for (const auto b: alt) {
                        arr.push_back(b);
                    }
                    return nlohmann::json{{"$cloverBytes", std::move(arr)}};
                } else if constexpr (std::same_as<Alt, Reflect::BridgeTypedBytes>) {
                    nlohmann::json arr  = nlohmann::json::array();
                    const auto     span = alt.buffer.u8Span();
                    for (const auto b: span) {
                        arr.push_back(b);
                    }
                    return nlohmann::json{{"$cloverBytes", std::move(arr)}};
                } else if constexpr (std::same_as<Alt, Reflect::BridgeValue::Array>) {
                    nlohmann::json arr = nlohmann::json::array();
                    for (const auto& elem: alt) {
                        arr.push_back(bridgeToJson(elem));
                    }
                    return arr;
                } else if constexpr (std::same_as<Alt, Reflect::BridgeValue::Object>) {
                    nlohmann::json obj = nlohmann::json::object();
                    for (const auto& [k, v]: alt) {
                        obj[k] = bridgeToJson(v);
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
    if (j.is_number_integer()) {
        return Reflect::BridgeValue{j.get<std::int64_t>()};
    }
    if (j.is_number_unsigned()) {
        return Reflect::BridgeValue{j.get<std::uint64_t>()};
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
        if (j.size() == 1 && j.contains("$cloverBytes") && j["$cloverBytes"].is_array()) {
            Reflect::BridgeValue::Bytes bytes;
            const auto&                 src = j["$cloverBytes"];
            bytes.reserve(src.size());
            for (const auto& item: src) {
                if (item.is_number_unsigned() || item.is_number_integer()) {
                    bytes.push_back(static_cast<std::uint8_t>(item.get<int>() & 0xFF));
                }
            }
            return Reflect::BridgeValue{std::move(bytes)};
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
                                        "failed to create directory '" + parent.string() + "': " + ec.message()));
        }
    }
    auto tmpPath = path;
    tmpPath += ".tmp";
    {
        std::ofstream out(tmpPath, std::ios::binary | std::ios::trunc);
        if (!out) {
            return unexpected(makeError(ErrorCategory::Filesystem,
                                        CommonErrorCode::OperationFailed,
                                        "failed to open '" + tmpPath.string() + "' for writing"));
        }
        const std::string serialized = doc.dump(2);
        out.write(serialized.data(), static_cast<std::streamsize>(serialized.size()));
        out.put('\n');
        out.flush();
        if (!out) {
            return unexpected(makeError(ErrorCategory::Filesystem,
                                        CommonErrorCode::OperationFailed,
                                        "failed to write '" + tmpPath.string() + "'"));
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
                                        "failed to commit '" + path.string() + "': " + ec.message()));
        }
    }
    return {};
}

[[nodiscard]] inline auto readJsonObject(const std::filesystem::path& path) -> Expected<nlohmann::json> {
    std::error_code ec;
    if (!std::filesystem::exists(path, ec) || ec) {
        return nlohmann::json::object();
    }
    std::ifstream in(path, std::ios::binary);
    if (!in) {
        return unexpected(makeError(
                ErrorCategory::Filesystem, CommonErrorCode::OperationFailed, "failed to open '" + path.string() + "'"));
    }
    try {
        nlohmann::json parsed;
        in >> parsed;
        if (!parsed.is_object()) {
            return nlohmann::json::object();
        }
        return parsed;
    } catch (const std::exception& ex) {
        return unexpected(makeError(
                ErrorCategory::Json, CommonErrorCode::ParseFailed, std::string("invalid JSON: ") + ex.what()));
    }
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
