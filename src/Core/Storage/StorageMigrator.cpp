#include <CloverNT/API/HostEnv.hpp>
#include <CloverNT/API/Utils/String.hpp>
#include <CloverNT/Core/Storage/StorageBackend.hpp>
#include <CloverNT/Core/Storage/StorageJson.hpp>

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>

namespace CloverNT::Core::Storage {
using namespace CloverNT::Storage;
namespace {

    [[nodiscard]] auto InferBackendFromPath(const std::filesystem::path& path) -> std::optional<StorageBackend> {
        if (path.empty()) {
            return std::nullopt;
        }
        const auto ext = Utils::AsciiLower(Utils::PathToUtf8(path.extension()));
        if (ext == ".json") {
            return StorageBackend::Json;
        }
        if (ext == ".db" || ext == ".sqlite" || ext == ".sqlite3") {
            return StorageBackend::Sqlite;
        }
        return std::nullopt;
    }

    [[nodiscard]] bool RegularFileExists(const std::filesystem::path& path) noexcept {
        if (path.empty()) {
            return false;
        }
        std::error_code ec;
        return std::filesystem::is_regular_file(path, ec) && !ec;
    }

    [[nodiscard]] auto FileMtimeUnixMs(const std::filesystem::path& path) noexcept -> std::int64_t {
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

    void ArchiveFileToBak(const std::filesystem::path& src, const bool removeSqliteSidecars = false) {
        if (!RegularFileExists(src)) {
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

    [[nodiscard]] auto ExportFromJsonFile(const std::filesystem::path& jsonPath) -> Expected<StorageSnapshot> {
        auto rawJson = ReadJsonObject(jsonPath);
        if (!rawJson) {
            return Unexpected(std::move(rawJson).error());
        }
        auto snap = JsonToSnapshot(*rawJson);
        if (!snap) {
            return Unexpected(std::move(snap).error());
        }
        if (snap->updatedAtMs <= 0) {
            snap->updatedAtMs = FileMtimeUnixMs(jsonPath);
        }
        return snap;
    }

    [[nodiscard]] auto ExportFromSqliteFile(const std::filesystem::path& sqlitePath) -> Expected<StorageSnapshot> {
        auto sqliteBe = CreateSqliteStorageBackend(sqlitePath);
        if (!sqliteBe) {
            return Unexpected(std::move(sqliteBe).error());
        }
        auto snap = (*sqliteBe)->exportSnapshot();
        (void) (*sqliteBe)->close();
        if (!snap) {
            return Unexpected(std::move(snap).error());
        }
        if (snap->updatedAtMs <= 0) {
            snap->updatedAtMs = FileMtimeUnixMs(sqlitePath);
        }
        return snap;
    }

} // namespace

auto OpenManagedBackendWithMigration(const std::string_view pluginName, const StorageOptions& options)
        -> Expected<std::unique_ptr<IStorageBackend>> {
    StorageBackend targetBackend = StorageBackend::Sqlite;
    if (options.backend.has_value()) {
        targetBackend = *options.backend;
    } else if (const auto inferred = InferBackendFromPath(options.filePath); inferred.has_value()) {
        targetBackend = *inferred;
    }

    if (!options.filePath.empty()) {
        if (!options.autoMigrate || Utils::PathToUtf8(options.filePath) == ":memory:") {
            return targetBackend == StorageBackend::Json ? CreateJsonStorageBackend(options.filePath)
                                                         : CreateSqliteStorageBackend(options.filePath);
        }

        std::filesystem::path counterpartPath = options.filePath;
        if (targetBackend == StorageBackend::Sqlite) {
            counterpartPath.replace_extension(".json");
        } else {
            counterpartPath.replace_extension(".db");
        }

        if (counterpartPath != options.filePath && !RegularFileExists(options.filePath) &&
            RegularFileExists(counterpartPath)) {
            if (targetBackend == StorageBackend::Sqlite) {
                auto snap = ExportFromJsonFile(counterpartPath);
                if (!snap) {
                    return Unexpected(std::move(snap).error());
                }
                auto sqliteBe = CreateSqliteStorageBackend(options.filePath);
                if (!sqliteBe) {
                    return Unexpected(std::move(sqliteBe).error());
                }
                if (auto imported = (*sqliteBe)->importSnapshot(*snap); !imported) {
                    (void) (*sqliteBe)->close();
                    std::error_code rmEc;
                    std::filesystem::remove(options.filePath, rmEc);
                    return Unexpected(std::move(imported).error());
                }
                (void) (*sqliteBe)->flush();
                ArchiveFileToBak(counterpartPath, /*removeSqliteSidecars=*/false);
                return sqliteBe;
            }
            auto snap = ExportFromSqliteFile(counterpartPath);
            if (!snap) {
                return Unexpected(std::move(snap).error());
            }
            auto jsonBe = CreateJsonStorageBackend(options.filePath);
            if (!jsonBe) {
                return Unexpected(std::move(jsonBe).error());
            }
            if (auto imported = (*jsonBe)->importSnapshot(*snap); !imported) {
                return Unexpected(std::move(imported).error());
            }
            ArchiveFileToBak(counterpartPath, /*removeSqliteSidecars=*/true);
            return jsonBe;
        }

        return targetBackend == StorageBackend::Json ? CreateJsonStorageBackend(options.filePath)
                                                     : CreateSqliteStorageBackend(options.filePath);
    }

    const auto dataDir        = Host::GetPluginDataDirectory(pluginName);
    const auto sqlitePath     = dataDir / "storage.db";
    const auto jsonPath       = dataDir / "storage.json";
    const auto legacyJsonPath = LegacyPluginFile(pluginName, "storage.json");

    const bool hasSqlite     = RegularFileExists(sqlitePath);
    const bool hasJson       = RegularFileExists(jsonPath);
    const bool hasLegacyJson = !hasJson && RegularFileExists(legacyJsonPath);
    const auto activeJsonSrc = hasJson ? jsonPath : (hasLegacyJson ? legacyJsonPath : std::filesystem::path{});

    if (!options.autoMigrate) {
        return targetBackend == StorageBackend::Json ? CreateJsonStorageBackend(jsonPath, legacyJsonPath)
                                                     : CreateSqliteStorageBackend(sqlitePath);
    }

    if (targetBackend == StorageBackend::Sqlite) {
        if (!hasSqlite && !activeJsonSrc.empty()) {
            auto snap = ExportFromJsonFile(activeJsonSrc);
            if (!snap) {
                return Unexpected(std::move(snap).error());
            }
            auto sqliteBe = CreateSqliteStorageBackend(sqlitePath);
            if (!sqliteBe) {
                return Unexpected(std::move(sqliteBe).error());
            }
            if (auto imported = (*sqliteBe)->importSnapshot(*snap); !imported) {
                (void) (*sqliteBe)->close();
                std::error_code rmEc;
                std::filesystem::remove(sqlitePath, rmEc);
                return Unexpected(std::move(imported).error());
            }
            (void) (*sqliteBe)->flush();
            if (hasJson) {
                ArchiveFileToBak(jsonPath, /*removeSqliteSidecars=*/false);
            }
            return sqliteBe;
        }

        if (hasSqlite && hasJson) {
            auto jsonSnap   = ExportFromJsonFile(jsonPath);
            auto sqliteSnap = ExportFromSqliteFile(sqlitePath);
            if (!jsonSnap) {
                return Unexpected(std::move(jsonSnap).error());
            }
            if (!sqliteSnap) {
                return Unexpected(std::move(sqliteSnap).error());
            }
            if (jsonSnap->updatedAtMs > sqliteSnap->updatedAtMs) {
                ArchiveFileToBak(sqlitePath, /*removeSqliteSidecars=*/true);
                auto sqliteBe = CreateSqliteStorageBackend(sqlitePath);
                if (!sqliteBe) {
                    return Unexpected(std::move(sqliteBe).error());
                }
                if (auto imported = (*sqliteBe)->importSnapshot(*jsonSnap); !imported) {
                    return Unexpected(std::move(imported).error());
                }
                (void) (*sqliteBe)->flush();
                ArchiveFileToBak(jsonPath, /*removeSqliteSidecars=*/false);
                return sqliteBe;
            }
            ArchiveFileToBak(jsonPath, /*removeSqliteSidecars=*/false);
        }

        return CreateSqliteStorageBackend(sqlitePath);
    }

    // targetBackend == StorageBackend::Json
    if (!hasJson && hasSqlite) {
        auto snap = ExportFromSqliteFile(sqlitePath);
        if (!snap) {
            return Unexpected(std::move(snap).error());
        }
        auto jsonBe = CreateJsonStorageBackend(jsonPath);
        if (!jsonBe) {
            return Unexpected(std::move(jsonBe).error());
        }
        if (auto imported = (*jsonBe)->importSnapshot(*snap); !imported) {
            return Unexpected(std::move(imported).error());
        }
        ArchiveFileToBak(sqlitePath, /*removeSqliteSidecars=*/true);
        return jsonBe;
    }

    if (hasJson && hasSqlite) {
        auto sqliteSnap = ExportFromSqliteFile(sqlitePath);
        auto jsonSnap   = ExportFromJsonFile(jsonPath);
        if (!sqliteSnap) {
            return Unexpected(std::move(sqliteSnap).error());
        }
        if (!jsonSnap) {
            return Unexpected(std::move(jsonSnap).error());
        }
        if (sqliteSnap->updatedAtMs > jsonSnap->updatedAtMs) {
            ArchiveFileToBak(jsonPath, /*removeSqliteSidecars=*/false);
            auto jsonBe = CreateJsonStorageBackend(jsonPath);
            if (!jsonBe) {
                return Unexpected(std::move(jsonBe).error());
            }
            if (auto imported = (*jsonBe)->importSnapshot(*sqliteSnap); !imported) {
                return Unexpected(std::move(imported).error());
            }
            ArchiveFileToBak(sqlitePath, /*removeSqliteSidecars=*/true);
            return jsonBe;
        }
        ArchiveFileToBak(sqlitePath, /*removeSqliteSidecars=*/true);
    }

    return CreateJsonStorageBackend(jsonPath, legacyJsonPath);
}

} // namespace CloverNT::Core::Storage
