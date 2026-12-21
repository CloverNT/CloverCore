#include <CloverNT/API/Plugin/PluginManager.hpp>
#include <CloverNT/API/Storage/Collection.hpp>
#include <CloverNT/API/Storage/PluginConfig.hpp>
#include <CloverNT/API/Storage/PluginStorage.hpp>
#include <CloverNT/API/Storage/SqliteDatabase.hpp>
#include <CloverNT/API/Storage/StorageTypes.hpp>
#include <CloverNT/Core/Storage/DocumentEngine.hpp>
#include <CloverNT/Core/Storage/StorageJson.hpp>

#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <exception>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

namespace CloverNT::Plugin {
auto PluginManager::currentPlugin() -> std::shared_ptr<Plugin> {
    return nullptr;
}
} // namespace CloverNT::Plugin

namespace {

int gAssertions = 0;

void checkImpl(const bool cond, const char* const expr, const char* const file, const int line) {
    ++gAssertions;
    if (!cond) {
        std::cerr << "[FAIL] " << file << ":" << line << " assertion failed: " << expr << "\n";
        throw std::runtime_error(std::string("Assertion failed: ") + expr);
    }
}

#define CHECK(...) checkImpl(static_cast<bool>(__VA_ARGS__), #__VA_ARGS__, __FILE__, __LINE__)

struct TempDir {
    std::filesystem::path path;

    explicit TempDir(const std::string_view prefix) {
        static std::atomic counter{0};
        const auto         stamp = std::chrono::steady_clock::now().time_since_epoch().count();
        path = std::filesystem::temp_directory_path() /
               (std::string(prefix) + "-" + std::to_string(stamp) + "-" + std::to_string(++counter));
        std::filesystem::create_directories(path);
    }

    ~TempDir() {
        std::error_code ec;
        std::filesystem::remove_all(path, ec);
    }
};

struct UserRecord {
    std::string                id;
    std::string                name;
    std::int32_t               age{};
    bool                       active{true};
    std::vector<std::string>   tags;
    std::optional<std::string> email;
    std::vector<std::uint8_t>  badge;
};

struct AuditLogEntry {
    std::int64_t timestamp{};
    std::string  action;
};

struct SqlMetricRow {
    std::string  metric;
    std::int64_t total{};
    double       ratio{};
};

[[nodiscard]] auto makeDoc(std::initializer_list<std::pair<std::string, CloverNT::Reflect::BridgeValue>> fields)
        -> CloverNT::Reflect::BridgeValue {
    return CloverNT::Reflect::BridgeValue{CloverNT::Reflect::BridgeValue::Object{fields}};
}

void runUnifiedBackendContractSuite(const CloverNT::Storage::StorageBackend backend) {
    using namespace CloverNT;
    using namespace CloverNT::Storage;

    TempDir                temp(backend == StorageBackend::Sqlite ? "clover-storage-sqlite" : "clover-storage-json");
    const auto             ext = backend == StorageBackend::Sqlite ? "storage.db" : "storage.json";
    Storage::PluginStorage store{"ContractPlugin",
                                 StorageOptions{
                                         .backend     = backend,
                                         .filePath    = temp.path / ext,
                                         .autoMigrate = false,
                                 }};

    CHECK(store.isOpen());
    CHECK(store.backend() == backend);

    CHECK(store.set("flag_true", true).has_value());
    CHECK(store.set("flag_false", false).has_value());
    CHECK(store.set("int_neg", std::int64_t{-9876543210LL}).has_value());
    CHECK(store.set("uint_big", std::uint64_t{0xFEDCBA9876543210ULL}).has_value());
    CHECK(store.set("float_pi", 3.1415926535).has_value());
    CHECK(store.set("utf8_str", std::string{"你好 CloverNT 🚀"}).has_value());
    const std::vector<std::uint8_t> rawBytes{0x00, 0x01, 0x7F, 0x80, 0xFE, 0xFF};
    CHECK(store.set("raw_bytes", rawBytes).has_value());
    CHECK(store.set("empty_bytes", std::vector<std::uint8_t>{}).has_value());
    CHECK(store.set("$cloverReservedUserKey", std::string{"escaped_ok"}).has_value());
    CHECK(store.setRaw("null_val", Reflect::BridgeValue{nullptr}).has_value());

    const auto flagRaw = store.getRaw("flag_true");
    CHECK(flagRaw.has_value() && std::holds_alternative<bool>(flagRaw->data));
    CHECK(store.get<bool>("flag_true") == std::optional{true});
    CHECK(store.get<bool>("flag_false") == std::optional{false});
    CHECK(store.get<std::int64_t>("int_neg") == std::optional{-9876543210LL});
    CHECK(store.get<std::uint64_t>("uint_big") == std::optional{0xFEDCBA9876543210ULL});
    CHECK(std::abs(store.getOr<double>("float_pi", 0.0) - 3.1415926535) < 1e-9);
    CHECK(store.getOr<std::string>("utf8_str", "") == "你好 CloverNT 🚀");
    CHECK(store.getOr<std::vector<std::uint8_t>>("raw_bytes", {}) == rawBytes);
    CHECK(store.get<std::vector<std::uint8_t>>("empty_bytes") == std::optional<std::vector<std::uint8_t>>{{}});
    CHECK(store.getOr<std::string>("$cloverReservedUserKey", "") == "escaped_ok");
    CHECK(store.has("null_val") && store.getRaw("null_val")->isNull());
    CHECK(store.keys().size() == 10);

    CHECK(store.remove("flag_false"));
    CHECK(!store.remove("flag_false"));
    CHECK(!store.has("flag_false"));

    auto items = store.collection("items");
    CHECK(items.ensureIndex("code", IndexOptions{.unique = true}).has_value());
    CHECK(items.ensureIndex("score", IndexOptions{.unique = false}).has_value());

    const auto id1 = items.insert(makeDoc({
            {"code", std::string{"A-100"}},
            {"title", std::string{"Alpha Widget"}},
            {"score", std::int64_t{80}},
            {"enabled", true},
            {"tags",
             Reflect::BridgeValue{Reflect::BridgeValue::Array{
                     std::string{"core"},
                     std::string{"featured"},
             }}},
            {"meta", makeDoc({{"tier", std::int64_t{2}}, {"note", nullptr}})},
    }));
    CHECK(id1.has_value() && id1->size() == 24);

    const auto id2 = items.insert(makeDoc({
            {"_id", std::string{"explicit-2"}},
            {"code", std::string{"B-200"}},
            {"title", std::string{"Beta Gadget"}},
            {"score", std::int64_t{95}},
            {"enabled", std::int64_t{1}}, // integer 1 != boolean true!
            {"tags", Reflect::BridgeValue{Reflect::BridgeValue::Array{std::string{"beta"}}}},
            {"meta", makeDoc({{"tier", std::int64_t{1}}})},
    }));
    CHECK(id2.has_value() && *id2 == "explicit-2");

    const auto dupId = items.insert(makeDoc({{"_id", std::string{"explicit-2"}}, {"code", std::string{"C-999"}}}));
    CHECK(!dupId.has_value() && dupId.error().code == static_cast<std::int32_t>(CommonErrorCode::AlreadyExists));

    const auto dupCode = items.insert(makeDoc({{"code", std::string{"A-100"}}, {"title", std::string{"Dup"}}}));
    CHECK(!dupCode.has_value() && dupCode.error().code == static_cast<std::int32_t>(CommonErrorCode::AlreadyExists));

    CHECK(items.insert(makeDoc({{"_id", std::string{"no-code-1"}}, {"score", std::int64_t{50}}, {"enabled", false}}))
                  .has_value());
    CHECK(items.insert(makeDoc({{"_id", std::string{"no-code-2"}},
                                {"code", nullptr},
                                {"score", std::int64_t{60}},
                                {"enabled", true}}))
                  .has_value());

    CHECK(items.count().value() == 4);
    CHECK(items.exists(Filter::eq("code", std::string{"B-200"})).value());
    CHECK(!items.exists(Filter::eq("code", std::string{"Z-999"})).value());

    const auto boolTrueDocs = items.find(Filter::eq("enabled", true));
    CHECK(boolTrueDocs.has_value() && boolTrueDocs->size() == 2);

    const auto tierDocs = items.find(Filter::and_({
            Filter::gte("score", 70),
            Filter::lte("meta.tier", 2),
    }));
    CHECK(tierDocs.has_value() && tierDocs->size() == 2);

    const auto noteExists = items.find(Filter::exists("meta.note", true));
    CHECK(noteExists.has_value() && noteExists->size() == 1);
    const auto noteNullOrMissing = items.find(Filter::eq("meta.note", nullptr));
    CHECK(noteNullOrMissing.has_value() && noteNullOrMissing->size() == 4);

    CHECK(items.count(Filter::startsWith("title", "Alpha")).value() == 1);
    CHECK(items.count(Filter::endsWith("title", "Gadget")).value() == 1);
    CHECK(items.count(Filter::contains("title", "a G")).value() == 1);
    CHECK(items.count(Filter::contains("tags", std::string{"featured"})).value() == 1);
    CHECK(items.count(Filter::in("code", std::vector<std::string>{"A-100", "B-200"})).value() == 2);
    CHECK(items.count(Filter::nin("score", std::vector<std::int64_t>{50, 60})).value() == 2);
    CHECK(items.count(Filter::or_({Filter::lt("score", 55), Filter::gt("score", 90)})).value() == 2);
    CHECK(items.count(Filter::not_(Filter::gte("score", 60))).value() == 1);

    const auto paged = items.find(Filter::all(),
                                  FindOptions{
                                          .sort   = {{.field = "score", .order = SortOrder::Desc}},
                                          .limit  = 2,
                                          .offset = 1,
                                  });
    CHECK(paged.has_value() && paged->size() == 2);
    CHECK(*std::get_if<std::int64_t>(&paged->at(0).findField("score")->data) == 80);
    CHECK(*std::get_if<std::int64_t>(&paged->at(1).findField("score")->data) == 60);

    CHECK(items.updateById(*id1,
                           Patch::combine({
                                   Patch::set("meta.region", std::string{"cn"}),
                                   Patch::inc("score", 15),
                                   Patch::push("tags", std::string{"hot"}),
                                   Patch::pull("tags", std::string{"core"}),
                                   Patch::unset("meta.note"),
                           }))
                  .value());
    const auto afterPatch = items.findById(*id1).value();
    CHECK(afterPatch.has_value());
    CHECK(*std::get_if<std::int64_t>(&afterPatch->findField("score")->data) == 95);
    CHECK(*std::get_if<std::string>(&Storage::Detail::getNestedField(*afterPatch, "meta.region")->data) == "cn");
    CHECK(Storage::Detail::getNestedField(*afterPatch, "meta.note") == nullptr);
    CHECK(afterPatch->findField("tags")->asArray().size() == 2);

    const auto updMany = items.updateMany(Filter::lte("score", 60), makeDoc({{"archived", true}}));
    CHECK(updMany.has_value() && updMany->matchedCount == 2 && updMany->modifiedCount == 2);

    CHECK(items.upsert(makeDoc({{"_id", std::string{"no-code-1"}}, {"score", std::int64_t{77}}})).value() ==
          "no-code-1");
    CHECK(*std::get_if<std::int64_t>(&items.findById("no-code-1").value()->findField("score")->data) == 77);

    CHECK(store.clear().has_value());
    CHECK(store.keys().empty());
    CHECK(items.count().value() == 4);

    auto       users   = store.collection<UserRecord>("users");
    const auto autoUid = users.insert(UserRecord{
            .id     = "",
            .name   = "Alice",
            .age    = 24,
            .active = true,
            .tags   = {"admin", "dev"},
            .email  = "alice@example.com",
            .badge  = {0xDE, 0xAD, 0xBE, 0xEF},
    });
    CHECK(autoUid.has_value() && !autoUid->empty());

    const auto loadedAlice = users.findById(*autoUid).value();
    CHECK(loadedAlice.has_value());
    CHECK(loadedAlice->id == *autoUid);
    CHECK(loadedAlice->name == "Alice");
    CHECK(loadedAlice->age == 24);
    CHECK(loadedAlice->email == std::optional<std::string>{"alice@example.com"});
    CHECK(loadedAlice->badge == (std::vector<std::uint8_t>{0xDE, 0xAD, 0xBE, 0xEF}));

    auto logs = store.collection<AuditLogEntry>("audit_logs");
    CHECK(logs.insert(AuditLogEntry{.timestamp = 1000, .action = "login"}).has_value());
    const auto logList = logs.find().value();
    CHECK(logList.size() == 1 && logList[0].timestamp == 1000 && logList[0].action == "login");

    CHECK(store.set("tx_base", std::int64_t{1}).has_value());
    const auto outerOk = store.transaction([&]() -> Expected<void> {
        CHECK(store.set("tx_base", std::int64_t{2}).has_value());
        const auto innerFail = store.transaction([&]() -> Expected<void> {
            CHECK(store.set("tx_base", std::int64_t{999}).has_value());
            CHECK(logs.insert(AuditLogEntry{.timestamp = 2000, .action = "rolled_back"}).has_value());
            return unexpected(makeError(ErrorCategory::Storage, CommonErrorCode::OperationFailed, "abort inner"));
        });
        CHECK(!innerFail.has_value());
        CHECK(store.getOr<std::int64_t>("tx_base", 0) == 2);
        CHECK(logs.count().value() == 1);
        CHECK(logs.insert(AuditLogEntry{.timestamp = 3000, .action = "committed"}).has_value());
        return {};
    });
    CHECK(outerOk.has_value());
    CHECK(store.getOr<std::int64_t>("tx_base", 0) == 2);
    CHECK(logs.count().value() == 2);

    CHECK(items.deleteById("no-code-2").value());
    CHECK(items.deleteOne(Filter::eq("score", 77)).value());
    CHECK(items.deleteMany(Filter::gte("score", 90)).value() == 2);
    CHECK(items.count().value() == 0);
    CHECK(store.hasCollection("items").value());
    CHECK(store.dropCollection("items").value());
    CHECK(!store.hasCollection("items").value());

    CHECK(store.close().has_value());
}

void testDefaultBackendsAndBidirectionalMigration() {
    using namespace CloverNT;
    using namespace CloverNT::Storage;

    TempDir temp("clover-storage-migration");

    RawPluginConfig cfg{"MigPlugin", temp.path / "config.json"};
    CHECK(cfg.setField("theme", Reflect::BridgeValue{std::string{"dark"}}).has_value());
    CHECK(std::filesystem::exists(temp.path / "config.json"));

    const auto jsonFile   = temp.path / "storage.json";
    const auto sqliteFile = temp.path / "storage.db";
    {
        std::ofstream out(jsonFile, std::ios::binary | std::ios::trunc);
        out << R"({
  "legacyCount": 77,
  "legacyBool": true,
  "legacyBlob": { "$cloverBytes": [10, 20, 30, 255] }
})";
    }

    {
        PluginStorage sqliteStore{"MigPlugin",
                                  StorageOptions{
                                          .backend     = std::nullopt, // default Sqlite!
                                          .filePath    = sqliteFile,
                                          .autoMigrate = true,
                                  }};
        CHECK(sqliteStore.backend() == StorageBackend::Sqlite);
        CHECK(std::filesystem::exists(sqliteFile));
        CHECK(!std::filesystem::exists(jsonFile));
        CHECK(std::filesystem::exists(temp.path / "storage.json.bak"));

        CHECK(sqliteStore.getOr<std::int64_t>("legacyCount", 0) == 77);
        CHECK(sqliteStore.get<bool>("legacyBool") == std::optional<bool>{true});
        CHECK(sqliteStore.getOr<std::vector<std::uint8_t>>("legacyBlob", {}) ==
              (std::vector<std::uint8_t>{10, 20, 30, 255}));

        CHECK(sqliteStore.set("addedInSqlite", std::string{"sqlite_val"}).has_value());
        auto members = sqliteStore.collection<UserRecord>("members");
        CHECK(members.ensureIndex("email", IndexOptions{.unique = true}).has_value());
        CHECK(members.insert(UserRecord{
                                     .id     = "m1",
                                     .name   = "Bob",
                                     .age    = 30,
                                     .active = false,
                                     .tags   = {"vip"},
                                     .email  = "bob@clover.dev",
                                     .badge  = {1, 2, 3, 4},
                             })
                      .has_value());
        CHECK(sqliteStore.close().has_value());
    }

    {
        PluginStorage jsonStore{"MigPlugin",
                                StorageOptions{
                                        .backend     = StorageBackend::Json,
                                        .filePath    = jsonFile,
                                        .autoMigrate = true,
                                }};
        CHECK(jsonStore.backend() == StorageBackend::Json);
        CHECK(std::filesystem::exists(jsonFile));
        CHECK(!std::filesystem::exists(sqliteFile));
        CHECK(std::filesystem::exists(temp.path / "storage.db.bak"));

        CHECK(jsonStore.getOr<std::int64_t>("legacyCount", 0) == 77);
        CHECK(jsonStore.getOr<std::string>("addedInSqlite", "") == "sqlite_val");
        CHECK(jsonStore.getOr<std::vector<std::uint8_t>>("legacyBlob", {}) ==
              (std::vector<std::uint8_t>{10, 20, 30, 255}));

        auto       members = jsonStore.collection<UserRecord>("members");
        const auto bob     = members.findById("m1").value();
        CHECK(bob.has_value() && bob->name == "Bob" && !bob->active &&
              bob->badge == std::vector<std::uint8_t>{1, 2, 3, 4});

        const auto dupEmail = members.insert(UserRecord{
                .id    = "m2",
                .name  = "Clone",
                .age   = 21,
                .email = "bob@clover.dev",
        });
        CHECK(!dupEmail.has_value() &&
              dupEmail.error().code == static_cast<std::int32_t>(CommonErrorCode::AlreadyExists));

        CHECK(members.insert(UserRecord{
                                     .id    = "m2",
                                     .name  = "Carol",
                                     .age   = 28,
                                     .email = "carol@clover.dev",
                             })
                      .has_value());
        CHECK(jsonStore.close().has_value());
    }

    {
        PluginStorage sqliteAgain{"MigPlugin",
                                  StorageOptions{
                                          .backend     = StorageBackend::Sqlite,
                                          .filePath    = sqliteFile,
                                          .autoMigrate = true,
                                  }};
        CHECK(sqliteAgain.backend() == StorageBackend::Sqlite);
        auto members = sqliteAgain.collection<UserRecord>("members");
        CHECK(members.count().value() == 2);
        CHECK(members.indexes().value().size() == 1);
        CHECK(members.indexes().value()[0].unique);
        CHECK(members.findById("m2").value()->name == "Carol");
        CHECK(sqliteAgain.close().has_value());
    }

    const auto corruptDir = temp.path / "corrupt_case";
    std::filesystem::create_directories(corruptDir);
    const auto corruptJson = corruptDir / "storage.json";
    {
        std::ofstream bad(corruptJson, std::ios::binary | std::ios::trunc);
        bad << "{ invalid json content !!!";
    }
    const auto failedOpen = PluginStorage::open("CorruptPlugin",
                                                StorageOptions{
                                                        .backend     = StorageBackend::Sqlite,
                                                        .filePath    = corruptDir / "storage.db",
                                                        .autoMigrate = true,
                                                });
    CHECK(!failedOpen.has_value());
    CHECK(std::filesystem::exists(corruptJson));
    CHECK(!std::filesystem::exists(corruptDir / "storage.db"));
}

void testUnicodePathFileLockReleaseAndRawSql() {
    using namespace CloverNT;
    using namespace CloverNT::Storage;

    TempDir    temp("clover-storage-unicode");
    const auto unicodeDir = temp.path / Storage::Detail::utf8ToPath("中文目录_插件存储_🚀");
    const auto dbFile     = unicodeDir / Storage::Detail::utf8ToPath("数据存储.db");

    {
        PluginStorage store{"UnicodePlugin",
                            StorageOptions{
                                    .backend  = StorageBackend::Sqlite,
                                    .filePath = dbFile,
                            }};
        CHECK(store.isOpen());
        CHECK(store.set("hello", std::string{"世界"}).has_value());

        auto sqlDb = store.sqlite();
        CHECK(sqlDb.has_value());

        CHECK((*sqlDb)->exec("CREATE TABLE custom_metrics (metric TEXT PRIMARY KEY, total INTEGER NOT NULL, ratio REAL "
                             "NOT NULL);"
                             "CREATE VIRTUAL TABLE docs_fts USING fts5(title, body);")
                      .has_value());

        const auto ins1 = (*sqlDb)->run("INSERT INTO custom_metrics(metric, total, ratio) VALUES(?, ?, ?);",
                                        {"messages", 1250, 0.985});
        CHECK(ins1.has_value() && ins1->changes == 1);

        SqlNamedParams named;
        named.emplace("m", "errors");
        named.emplace("t", 3);
        named.emplace("r", 0.015);
        const auto ins2 = (*sqlDb)->run("INSERT INTO custom_metrics(metric, total, ratio) VALUES(:m, :t, :r);",
                                        SqlParams{std::move(named)});
        CHECK(ins2.has_value() && ins2->changes == 1);

        const auto typedRows =
                (*sqlDb)->query<SqlMetricRow>("SELECT metric, total, ratio FROM custom_metrics ORDER BY total DESC;");
        CHECK(typedRows.has_value() && typedRows->size() == 2);
        CHECK((*typedRows)[0].metric == "messages" && (*typedRows)[0].total == 1250);
        CHECK((*typedRows)[1].metric == "errors" && (*typedRows)[1].total == 3);

        CHECK((*sqlDb)->run("INSERT INTO docs_fts(title, body) VALUES(?, ?);",
                            {"CloverCore Storage", "sqlite unified document collection engine"})
                      .has_value());
        const auto ftsHit =
                (*sqlDb)->queryOneRaw("SELECT title FROM docs_fts WHERE docs_fts MATCH ?;", {"unified AND sqlite"});
        CHECK(ftsHit.has_value() && ftsHit->has_value());

        CHECK(store.close().has_value());
        CHECK(!store.isOpen());
    }

    std::error_code rmEc;
    const bool      removed = std::filesystem::remove(dbFile, rmEc);
    CHECK(removed && !rmEc);
}

} // namespace

int main() {
    try {
        runUnifiedBackendContractSuite(CloverNT::Storage::StorageBackend::Sqlite);
        runUnifiedBackendContractSuite(CloverNT::Storage::StorageBackend::Json);
        testDefaultBackendsAndBidirectionalMigration();
        testUnicodePathFileLockReleaseAndRawSql();
        std::cout << "[CloverStorageTests] All " << gAssertions << " assertions passed.\n";
        return 0;
    } catch (const std::exception& ex) {
        std::cerr << "[CloverStorageTests] Fatal failure: " << ex.what() << "\n";
        return 1;
    }
}
