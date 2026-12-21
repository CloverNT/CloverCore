#include <CloverNT/API/HostEnv.hpp>
#include <CloverNT/Core/Storage/StorageBackend.hpp>
#include <CloverNT/Core/Storage/StorageJson.hpp>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>

namespace CloverNT::Storage::Detail {
namespace {

    [[nodiscard]] auto toLowerAsciiExt(const std::string_view sv) -> std::string {
        std::string out;
        out.reserve(sv.size());
        for (const unsigned char ch: sv) {
            out.push_back(static_cast<char>(ch >= 'A' && ch <= 'Z' ? (ch + ('a' - 'A')) : ch));
        }
        return out;
    }

    [[nodiscard]] auto inferBackendFromPath(const std::filesystem::path& path) -> std::optional<StorageBackend> {
        if (path.empty()) {
            return std::nullopt;
        }
        const auto ext = toLowerAsciiExt(pathToUtf8(path.extension()));
        if (ext == ".json") {
            return StorageBackend::Json;
        }
        if (ext == ".db" || ext == ".sqlite" || ext == ".sqlite3") {
            return StorageBackend::Sqlite;
        }
        return std::nullopt;
    }

    [[nodiscard]] bool regularFileExists(const std::filesystem::path& path) noexcept {
        if (path.empty()) {
            return false;
        }
        std::error_code ec;
        return std::filesystem::is_regular_file(path, ec) && !ec;
    }

    [[nodiscard]] auto fileMtimeUnixMs(const std::filesystem::path& path) noexcept -> std::int64_t {
        std::error_code ec;
        const auto      ftime = std::filesystem::last_write_time(path, ec);
        if (ec) {
            return 0;
        }
        const auto nowFile = std::filesystem::file_time_type::clock::now();
        const auto nowSys  = std::chrono::system_clock::now();
        const auto delta   = std::chrono::duration_cast<std::chrono::milliseconds>(ftime - nowFile);
        const auto sysMs   = std::chrono::duration_cast<std::chrono::milliseconds>(nowSys.time_since_epoch()) + delta;
        return sysMs.count();
    }

    auto archiveFileToBak(const std::filesystem::path& src, const bool removeSqliteSidecars = false) -> void {
        if (!regularFileExists(src)) {
            return;
        }
        auto bak = src;
        bak += ".bak";
        std::error_code ec;
        std::filesystem::remove(bak, ec);
        ec.clear();
        std::filesystem::rename(src, bak, ec);
        if (ec) {
            ec.clear();
            std::filesystem::copy_file(src, bak, std::filesystem::copy_options::overwrite_existing, ec);
            if (!ec) {
                std::filesystem::remove(src, ec);
            }
        }
        if (removeSqliteSidecars) {
            auto wal = src;
            wal += "-wal";
            auto shm = src;
            shm += "-shm";
            std::filesystem::remove(wal, ec);
            std::filesystem::remove(shm, ec);
        }
    }

    [[nodiscard]] auto exportFromJsonFile(const std::filesystem::path& jsonPath) -> Expected<StorageSnapshot> {
        auto rawJson = readJsonObject(jsonPath);
        if (!rawJson) {
            return unexpected(std::move(rawJson).error());
        }
        auto snap = jsonToSnapshot(*rawJson);
        if (!snap) {
            return unexpected(std::move(snap).error());
        }
        if (snap->updatedAtMs <= 0) {
            snap->updatedAtMs = fileMtimeUnixMs(jsonPath);
        }
        return snap;
    }

    [[nodiscard]] auto exportFromSqliteFile(const std::filesystem::path& sqlitePath) -> Expected<StorageSnapshot> {
        auto sqliteBe = createSqliteStorageBackend(sqlitePath);
        if (!sqliteBe) {
            return unexpected(std::move(sqliteBe).error());
        }
        auto snap = (*sqliteBe)->exportSnapshot();
        (void) (*sqliteBe)->close();
        if (!snap) {
            return unexpected(std::move(snap).error());
        }
        if (snap->updatedAtMs <= 0) {
            snap->updatedAtMs = fileMtimeUnixMs(sqlitePath);
        }
        return snap;
    }

} // namespace

auto openManagedBackendWithMigration(const std::string_view pluginName, const StorageOptions& options)
        -> Expected<std::unique_ptr<IStorageBackend>> {
    StorageBackend targetBackend = StorageBackend::Sqlite;
    if (options.backend.has_value()) {
        targetBackend = *options.backend;
    } else if (const auto inferred = inferBackendFromPath(options.filePath); inferred.has_value()) {
        targetBackend = *inferred;
    }

    if (!options.filePath.empty()) {
        if (!options.autoMigrate || pathToUtf8(options.filePath) == ":memory:") {
            return targetBackend == StorageBackend::Json ? createJsonStorageBackend(options.filePath)
                                                         : createSqliteStorageBackend(options.filePath);
        }

        std::filesystem::path counterpartPath = options.filePath;
        if (targetBackend == StorageBackend::Sqlite) {
            counterpartPath.replace_extension(".json");
        } else {
            counterpartPath.replace_extension(".db");
        }

        if (counterpartPath != options.filePath && !regularFileExists(options.filePath) &&
            regularFileExists(counterpartPath)) {
            if (targetBackend == StorageBackend::Sqlite) {
                auto snap = exportFromJsonFile(counterpartPath);
                if (!snap) {
                    return unexpected(std::move(snap).error());
                }
                auto sqliteBe = createSqliteStorageBackend(options.filePath);
                if (!sqliteBe) {
                    return unexpected(std::move(sqliteBe).error());
                }
                if (auto imported = (*sqliteBe)->importSnapshot(*snap); !imported) {
                    (void) (*sqliteBe)->close();
                    std::error_code rmEc;
                    std::filesystem::remove(options.filePath, rmEc);
                    return unexpected(std::move(imported).error());
                }
                (void) (*sqliteBe)->flush();
                archiveFileToBak(counterpartPath, /*removeSqliteSidecars=*/false);
                return sqliteBe;
            }
            auto snap = exportFromSqliteFile(counterpartPath);
            if (!snap) {
                return unexpected(std::move(snap).error());
            }
            auto jsonBe = createJsonStorageBackend(options.filePath);
            if (!jsonBe) {
                return unexpected(std::move(jsonBe).error());
            }
            if (auto imported = (*jsonBe)->importSnapshot(*snap); !imported) {
                return unexpected(std::move(imported).error());
            }
            archiveFileToBak(counterpartPath, /*removeSqliteSidecars=*/true);
            return jsonBe;
        }

        return targetBackend == StorageBackend::Json ? createJsonStorageBackend(options.filePath)
                                                     : createSqliteStorageBackend(options.filePath);
    }

    const auto dataDir        = Host::pluginDataDirectory(pluginName);
    const auto sqlitePath     = dataDir / "storage.db";
    const auto jsonPath       = dataDir / "storage.json";
    const auto legacyJsonPath = legacyPluginFile(pluginName, "storage.json");

    const bool hasSqlite     = regularFileExists(sqlitePath);
    const bool hasJson       = regularFileExists(jsonPath);
    const bool hasLegacyJson = !hasJson && regularFileExists(legacyJsonPath);
    const auto activeJsonSrc = hasJson ? jsonPath : (hasLegacyJson ? legacyJsonPath : std::filesystem::path{});

    if (!options.autoMigrate) {
        return targetBackend == StorageBackend::Json ? createJsonStorageBackend(jsonPath, legacyJsonPath)
                                                     : createSqliteStorageBackend(sqlitePath);
    }

    if (targetBackend == StorageBackend::Sqlite) {
        if (!hasSqlite && !activeJsonSrc.empty()) {
            auto snap = exportFromJsonFile(activeJsonSrc);
            if (!snap) {
                return unexpected(std::move(snap).error());
            }
            auto sqliteBe = createSqliteStorageBackend(sqlitePath);
            if (!sqliteBe) {
                return unexpected(std::move(sqliteBe).error());
            }
            if (auto imported = (*sqliteBe)->importSnapshot(*snap); !imported) {
                (void) (*sqliteBe)->close();
                std::error_code rmEc;
                std::filesystem::remove(sqlitePath, rmEc);
                return unexpected(std::move(imported).error());
            }
            (void) (*sqliteBe)->flush();
            if (hasJson) {
                archiveFileToBak(jsonPath, /*removeSqliteSidecars=*/false);
            }
            return sqliteBe;
        }

        if (hasSqlite && hasJson) {
            auto jsonSnap   = exportFromJsonFile(jsonPath);
            auto sqliteSnap = exportFromSqliteFile(sqlitePath);
            if (!jsonSnap) {
                return unexpected(std::move(jsonSnap).error());
            }
            if (!sqliteSnap) {
                return unexpected(std::move(sqliteSnap).error());
            }
            if (jsonSnap->updatedAtMs > sqliteSnap->updatedAtMs) {
                archiveFileToBak(sqlitePath, /*removeSqliteSidecars=*/true);
                auto sqliteBe = createSqliteStorageBackend(sqlitePath);
                if (!sqliteBe) {
                    return unexpected(std::move(sqliteBe).error());
                }
                if (auto imported = (*sqliteBe)->importSnapshot(*jsonSnap); !imported) {
                    return unexpected(std::move(imported).error());
                }
                (void) (*sqliteBe)->flush();
                archiveFileToBak(jsonPath, /*removeSqliteSidecars=*/false);
                return sqliteBe;
            }
            archiveFileToBak(jsonPath, /*removeSqliteSidecars=*/false);
        }

        return createSqliteStorageBackend(sqlitePath);
    }

    // targetBackend == StorageBackend::Json
    if (!hasJson && hasSqlite) {
        auto snap = exportFromSqliteFile(sqlitePath);
        if (!snap) {
            return unexpected(std::move(snap).error());
        }
        auto jsonBe = createJsonStorageBackend(jsonPath);
        if (!jsonBe) {
            return unexpected(std::move(jsonBe).error());
        }
        if (auto imported = (*jsonBe)->importSnapshot(*snap); !imported) {
            return unexpected(std::move(imported).error());
        }
        archiveFileToBak(sqlitePath, /*removeSqliteSidecars=*/true);
        return jsonBe;
    }

    if (hasJson && hasSqlite) {
        auto sqliteSnap = exportFromSqliteFile(sqlitePath);
        auto jsonSnap   = exportFromJsonFile(jsonPath);
        if (!sqliteSnap) {
            return unexpected(std::move(sqliteSnap).error());
        }
        if (!jsonSnap) {
            return unexpected(std::move(jsonSnap).error());
        }
        if (sqliteSnap->updatedAtMs > jsonSnap->updatedAtMs) {
            archiveFileToBak(jsonPath, /*removeSqliteSidecars=*/false);
            auto jsonBe = createJsonStorageBackend(jsonPath);
            if (!jsonBe) {
                return unexpected(std::move(jsonBe).error());
            }
            if (auto imported = (*jsonBe)->importSnapshot(*sqliteSnap); !imported) {
                return unexpected(std::move(imported).error());
            }
            archiveFileToBak(sqlitePath, /*removeSqliteSidecars=*/true);
            return jsonBe;
        }
        archiveFileToBak(sqlitePath, /*removeSqliteSidecars=*/true);
    }

    return createJsonStorageBackend(jsonPath, legacyJsonPath);
}

} // namespace CloverNT::Storage::Detail
