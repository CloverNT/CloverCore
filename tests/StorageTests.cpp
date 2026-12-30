#include "TestHarness.hpp"

#include <CloverNT/API/Plugin/PluginManager.hpp>
#include <CloverNT/API/Storage/Collection.hpp>
#include <CloverNT/API/Storage/PluginConfig.hpp>
#include <CloverNT/API/Storage/PluginStorage.hpp>
#include <CloverNT/API/Storage/SqliteDatabase.hpp>
#include <CloverNT/API/Storage/StorageTypes.hpp>
#include <CloverNT/API/Utils/String.hpp>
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
struct FailingBridgeOperand {};
} // namespace

template <>
struct CloverNT::Reflect::DisableAggregate<FailingBridgeOperand> : std::true_type {};

template <>
struct CloverNT::Reflect::MarshalTraits<FailingBridgeOperand> {
    static auto toBridge(const FailingBridgeOperand&, MarshalContext&) -> Expected<BridgeValue> {
        return BridgeUnexpected(BridgeErrorCode::TypeMismatch, "intentional operand conversion failure");
    }
};

namespace {

using CloverNT::Test::TempDir;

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

struct StrictConfigModel {
    std::int32_t maxRetries{3};
    std::string  endpoint{"https://example.invalid"};
};

[[nodiscard]] auto MakeDoc(std::initializer_list<std::pair<std::string, CloverNT::Reflect::BridgeValue>> fields)
        -> CloverNT::Reflect::BridgeValue {
    return CloverNT::Reflect::BridgeValue{CloverNT::Reflect::BridgeValue::Object{fields}};
}

void RunUnifiedBackendContractSuite(const CloverNT::Storage::StorageBackend backend) {
    using namespace CloverNT;
    using namespace CloverNT::Storage;

    TempDir                temp(backend == StorageBackend::Sqlite ? "clover-storage-sqlite" : "clover-storage-json");
    const auto* const      ext = backend == StorageBackend::Sqlite ? "storage.db" : "storage.json";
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
    const auto flagTrue = store.get<bool>("flag_true");
    CHECK(flagTrue.has_value() && *flagTrue == std::optional{true});
    const auto flagFalse = store.get<bool>("flag_false");
    CHECK(flagFalse.has_value() && *flagFalse == std::optional{false});
    const auto intNeg = store.get<std::int64_t>("int_neg");
    CHECK(intNeg.has_value() && *intNeg == std::optional{-9876543210LL});
    const auto uintBig = store.get<std::uint64_t>("uint_big");
    CHECK(uintBig.has_value() && *uintBig == std::optional{0xFEDCBA9876543210ULL});
    const auto missingVal = store.get<std::int64_t>("non_existent_key");
    CHECK(missingVal.has_value() && !missingVal->has_value());
    const auto typeMismatch = store.get<std::int64_t>("utf8_str");
    CHECK(!typeMismatch.has_value());
    CHECK(std::abs(store.getOr<double>("float_pi", 0.0) - 3.1415926535) < 1e-9);
    CHECK(store.getOr<std::string>("utf8_str", "") == "你好 CloverNT 🚀");
    CHECK(store.getOr<std::vector<std::uint8_t>>("raw_bytes", {}) == rawBytes);
    const auto emptyBytes = store.get<std::vector<std::uint8_t>>("empty_bytes");
    CHECK(emptyBytes.has_value() && *emptyBytes == std::optional<std::vector<std::uint8_t>>{{}});
    CHECK(store.getOr<std::string>("$cloverReservedUserKey", "") == "escaped_ok");
    CHECK(store.has("null_val") && store.getRaw("null_val")->isNull());
    CHECK(store.keys().size() == 10);

    CHECK(store.remove("flag_false"));
    CHECK(!store.remove("flag_false"));
    CHECK(!store.has("flag_false"));

    auto items = store.collection("items");
    CHECK(items.ensureIndex("code", IndexOptions{.unique = true}).has_value());
    CHECK(items.ensureIndex("score", IndexOptions{.unique = false}).has_value());

    const auto id1 = items.insert(MakeDoc({
            {"code", std::string{"A-100"}},
            {"title", std::string{"Alpha Widget"}},
            {"score", std::int64_t{80}},
            {"enabled", true},
            {"tags",
             Reflect::BridgeValue{Reflect::BridgeValue::Array{
                     std::string{"core"},
                     std::string{"featured"},
             }}},
            {"meta", MakeDoc({{"tier", std::int64_t{2}}, {"note", nullptr}})},
    }));
    CHECK(id1.has_value() && id1->size() == 24);

    const auto id2 = items.insert(MakeDoc({
            {"_id", std::string{"explicit-2"}},
            {"code", std::string{"B-200"}},
            {"title", std::string{"Beta Gadget"}},
            {"score", std::int64_t{95}},
            {"enabled", std::int64_t{1}}, // integer 1 != boolean true!
            {"tags", Reflect::BridgeValue{Reflect::BridgeValue::Array{std::string{"beta"}}}},
            {"meta", MakeDoc({{"tier", std::int64_t{1}}})},
    }));
    CHECK(id2.has_value() && *id2 == "explicit-2");

    const auto dupId = items.insert(MakeDoc({{"_id", std::string{"explicit-2"}}, {"code", std::string{"C-999"}}}));
    CHECK(!dupId.has_value() && dupId.error().code == static_cast<std::int32_t>(CommonErrorCode::AlreadyExists));

    const auto dupCode = items.insert(MakeDoc({{"code", std::string{"A-100"}}, {"title", std::string{"Dup"}}}));
    CHECK(!dupCode.has_value() && dupCode.error().code == static_cast<std::int32_t>(CommonErrorCode::AlreadyExists));

    CHECK(items.insert(MakeDoc({{"_id", std::string{"no-code-1"}}, {"score", std::int64_t{50}}, {"enabled", false}}))
                  .has_value());
    CHECK(items.insert(MakeDoc({{"_id", std::string{"no-code-2"}},
                                {"code", nullptr},
                                {"score", std::int64_t{60}},
                                {"enabled", true}}))
                  .has_value());

    CHECK(items.count().value() == 4);
    CHECK(items.exists(Filter::Eq("code", std::string{"B-200"})).value());
    CHECK(!items.exists(Filter::Eq("code", std::string{"Z-999"})).value());

    const auto boolTrueDocs = items.find(Filter::Eq("enabled", true));
    CHECK(boolTrueDocs.has_value() && boolTrueDocs->size() == 2);

    const auto tierDocs = items.find(Filter::And({
            Filter::Gte("score", 70),
            Filter::Lte("meta.tier", 2),
    }));
    CHECK(tierDocs.has_value() && tierDocs->size() == 2);

    const auto noteExists = items.find(Filter::Exists("meta.note", true));
    CHECK(noteExists.has_value() && noteExists->size() == 1);
    const auto noteNullOrMissing = items.find(Filter::Eq("meta.note", nullptr));
    CHECK(noteNullOrMissing.has_value() && noteNullOrMissing->size() == 4);

    CHECK(items.count(Filter::StartsWith("title", "Alpha")).value() == 1);
    CHECK(items.count(Filter::EndsWith("title", "Gadget")).value() == 1);
    CHECK(items.count(Filter::Contains("title", "a G")).value() == 1);
    CHECK(items.count(Filter::Contains("tags", std::string{"featured"})).value() == 1);
    CHECK(items.count(Filter::In("code", std::vector<std::string>{"A-100", "B-200"})).value() == 2);
    CHECK(items.count(Filter::Nin("score", std::vector<std::int64_t>{50, 60})).value() == 2);
    CHECK(items.count(Filter::Or({Filter::Lt("score", 55), Filter::Gt("score", 90)})).value() == 2);
    CHECK(items.count(Filter::Not(Filter::Gte("score", 60))).value() == 1);

    const auto paged = items.find(Filter::All(),
                                  FindOptions{
                                          .sort   = {{.field = "score", .order = SortOrder::Desc}},
                                          .limit  = 2,
                                          .offset = 1,
                                  });
    CHECK(paged.has_value() && paged->size() == 2);
    CHECK(*std::get_if<std::int64_t>(&paged->at(0).findField("score")->data) == 80);
    CHECK(*std::get_if<std::int64_t>(&paged->at(1).findField("score")->data) == 60);

    CHECK(items.updateById(*id1,
                           Patch::Combine({
                                   Patch::Set("meta.region", std::string{"cn"}),
                                   Patch::Inc("score", 15),
                                   Patch::Push("tags", std::string{"hot"}),
                                   Patch::Pull("tags", std::string{"core"}),
                                   Patch::Unset("meta.note"),
                           }))
                  .value());
    const auto afterPatch = items.findById(*id1).value();
    CHECK(afterPatch.has_value());
    CHECK(*std::get_if<std::int64_t>(&afterPatch->findField("score")->data) == 95);
    CHECK(*std::get_if<std::string>(&Core::Storage::GetNestedField(*afterPatch, "meta.region")->data) == "cn");
    CHECK(Core::Storage::GetNestedField(*afterPatch, "meta.note") == nullptr);
    CHECK(afterPatch->findField("tags")->asArray().size() == 2);

    const auto updMany = items.updateMany(Filter::Lte("score", 60), MakeDoc({{"archived", true}}));
    CHECK(updMany.has_value() && updMany->matchedCount == 2 && updMany->modifiedCount == 2);

    CHECK(items.upsert(MakeDoc({{"_id", std::string{"no-code-1"}}, {"score", std::int64_t{77}}})).value() ==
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
            return Unexpected(MakeError(ErrorCategory::Storage, CommonErrorCode::OperationFailed, "abort inner"));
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
    CHECK(items.deleteOne(Filter::Eq("score", 77)).value());
    CHECK(items.deleteMany(Filter::Gte("score", 90)).value() == 2);
    CHECK(items.count().value() == 0);
    CHECK(store.hasCollection("items").value());
    CHECK(store.dropCollection("items").value());
    CHECK(!store.hasCollection("items").value());

    CHECK(store.close().has_value());
}

void TestDefaultBackendsAndBidirectionalMigration() {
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
        const auto legacyBool = sqliteStore.get<bool>("legacyBool");
        CHECK(legacyBool.has_value() && *legacyBool == std::optional<bool>{true});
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

void TestUnicodePathFileLockReleaseAndRawSql() {
    using namespace CloverNT;
    using namespace CloverNT::Storage;

    TempDir    temp("clover-storage-unicode");
    const auto unicodeDir = temp.path / Utils::Utf8ToPath("中文目录_插件存储_🚀");
    const auto dbFile     = unicodeDir / Utils::Utf8ToPath("数据存储.db");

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

void TestStorageLifecycleSafetyAndEdgeCases() {
    using namespace CloverNT;
    using namespace CloverNT::Storage;

    TempDir temp("clover-storage-edge");

    {
        std::shared_ptr<RawCollection>        danglingRaw;
        std::optional<Collection<UserRecord>> danglingTyped;
        {
            PluginStorage ephemeral{"EphemeralPlugin",
                                    StorageOptions{
                                            .backend  = StorageBackend::Sqlite,
                                            .filePath = temp.path / "ephemeral.db",
                                    }};
            danglingRaw = ephemeral.rawCollection("items");
            danglingTyped.emplace(ephemeral.collection<UserRecord>("users"));
            CHECK(danglingRaw->insertRaw(MakeDoc({{"_id", std::string{"k1"}}})).has_value());
        }
        const auto rawRes = danglingRaw->count();
        CHECK(!rawRes.has_value());
        CHECK(rawRes.error().code == static_cast<std::int32_t>(CommonErrorCode::InvalidState));
        const auto typedRes = danglingTyped->findById("k1");
        CHECK(!typedRes.has_value());
        CHECK(typedRes.error().code == static_cast<std::int32_t>(CommonErrorCode::InvalidState));
    }

    {
        const auto cfgPath = temp.path / "strict_config.json";
        {
            std::ofstream out(cfgPath, std::ios::binary | std::ios::trunc);
            out << R"({"maxRetries": "not-an-integer", "endpoint": "https://ok.dev"})";
        }
        PluginConfig<StrictConfigModel> cfg{"StrictCfgPlugin", cfgPath};
        CHECK(cfg->maxRetries == 3);
        const auto reloaded = cfg.reload();
        CHECK(!reloaded.has_value());
        CHECK(cfg->maxRetries == 3);
    }

    {
        const auto objA  = MakeDoc({{"b", std::int64_t{2}}, {"a", std::int64_t{1}}});
        const auto objA2 = MakeDoc({{"a", std::int64_t{1}}, {"b", std::int64_t{2}}});
        const auto objB  = MakeDoc({{"a", std::int64_t{1}}, {"b", std::int64_t{3}}});
        const auto objC  = MakeDoc({{"a", std::int64_t{1}}, {"c", std::int64_t{0}}});
        CHECK(Core::Storage::CompareBridgeValues(&objA, &objA2) == 0);
        CHECK(Core::Storage::CompareBridgeValues(&objA, &objB) < 0);
        CHECK(Core::Storage::CompareBridgeValues(&objB, &objA) > 0);
        CHECK(Core::Storage::CompareBridgeValues(&objB, &objC) < 0);
        CHECK(Core::Storage::CompareBridgeValues(&objA, &objC) < 0);
    }

    {
        auto s1 = PluginStorage::forPlugin("EvictTestPlugin");
        CHECK(s1 != nullptr);
        CHECK(s1->isOpen());
        PluginStorage::closeForPlugin("EvictTestPlugin");
        CHECK(!s1->isOpen());
        auto s2 = PluginStorage::forPlugin("EvictTestPlugin");
        CHECK(s2 != nullptr && s2.get() != s1.get());
        PluginStorage::closeForPlugin("EvictTestPlugin");

        auto c1 = RawPluginConfig::forPlugin("EvictTestPlugin");
        CHECK(c1 != nullptr);
        RawPluginConfig::evictForPlugin("EvictTestPlugin");
        auto c2 = RawPluginConfig::forPlugin("EvictTestPlugin");
        CHECK(c2 != nullptr && c2.get() != c1.get());
        RawPluginConfig::evictForPlugin("EvictTestPlugin");
    }
}

struct DirectSqlRow {
    std::int64_t               id{};
    std::string                title;
    double                     score{};
    bool                       enabled{false};
    std::optional<std::string> note;
    std::vector<std::uint8_t>  blob;
};

void TestDirectSqlStructQueryAndTypedStorageGet() {
    using namespace CloverNT::Storage;
    TempDir temp("clover-direct-sql");

    auto dbRes = SqliteDatabase::open(temp.path / "direct.db");
    CHECK(dbRes.has_value());
    const auto& db = *dbRes;

    CHECK(db->exec("CREATE TABLE items ("
                   "id INTEGER PRIMARY KEY, title TEXT NOT NULL, score REAL NOT NULL, "
                   "enabled INTEGER NOT NULL, note TEXT, blob BLOB NOT NULL)")
                  .has_value());

    const std::vector<std::uint8_t> blob1{0xDE, 0xAD, 0xBE, 0xEF};
    const std::vector<std::uint8_t> blob2{0x01, 0x02};
    CHECK(db->run("INSERT INTO items (id, title, score, enabled, note, blob) VALUES (?, ?, ?, ?, ?, ?)",
                  {SqlValue{1}, SqlValue{"Alpha"}, SqlValue{98.5}, SqlValue{1}, SqlValue{"first"}, SqlValue{blob1}})
                  .has_value());
    CHECK(db->run("INSERT INTO items (id, title, score, enabled, note, blob) VALUES (?, ?, ?, ?, ?, ?)",
                  {SqlValue{2}, SqlValue{"Beta"}, SqlValue{42.25}, SqlValue{0}, SqlValue{nullptr}, SqlValue{blob2}})
                  .has_value());

    const auto rows =
            db->query<DirectSqlRow>("SELECT id, title, score, enabled, note, blob FROM items ORDER BY id ASC");
    CHECK(rows.has_value() && rows->size() == 2);
    CHECK((*rows)[0].id == 1 && (*rows)[0].title == "Alpha" && std::abs((*rows)[0].score - 98.5) < 1e-9);
    CHECK((*rows)[0].enabled == true && (*rows)[0].note.has_value() && *(*rows)[0].note == "first");
    CHECK((*rows)[0].blob == blob1);
    CHECK((*rows)[1].id == 2 && (*rows)[1].title == "Beta" && std::abs((*rows)[1].score - 42.25) < 1e-9);
    CHECK((*rows)[1].enabled == false && !(*rows)[1].note.has_value());
    CHECK((*rows)[1].blob == blob2);

    const auto single = db->queryOne<DirectSqlRow>(
            "SELECT id, title, score, enabled, note, blob FROM items WHERE id = ?", {SqlValue{2}});
    CHECK(single.has_value() && single->has_value() && (*single)->title == "Beta" && !(*single)->note.has_value());
    db->close();

    auto st = PluginStorage::open(
            "DirectGetTest",
            StorageOptions{.backend = StorageBackend::Sqlite, .filePath = temp.path / "direct_get.db"});
    CHECK(st.has_value());
    const auto missing = (*st)->get<std::int64_t>("absent_key");
    CHECK(missing.has_value() && !missing->has_value());

    CHECK((*st)->set("str_key", std::string{"not-a-number"}).has_value());
    const auto validStr = (*st)->get<std::string>("str_key");
    CHECK(validStr.has_value() && validStr->has_value() && **validStr == "not-a-number");

    const auto mismatch = (*st)->get<std::int64_t>("str_key");
    CHECK(!mismatch.has_value()); // type mismatch surfaces as Error rather than silently returning default
    CHECK((*st)->getOr<std::int64_t>("str_key", 77) == 77);
    (*st)->close();

    bool threwOnBadOperand = false;
    try {
        (void) Filter::Eq("x", FailingBridgeOperand{});
    } catch (const CloverNT::Exception&) {
        threwOnBadOperand = true;
    }
    CHECK(threwOnBadOperand);
}

void TestStorageJsonEscapedKvMetadata() {
    using namespace CloverNT;
    using namespace CloverNT::Core::Storage;

    StorageSnapshot escapedOnly;
    escapedOnly.kv.emplace("$cloverCustom", Reflect::BridgeValue{std::string{"v1"}});

    const auto escapedJson = SnapshotToJson(escapedOnly);
    CHECK(escapedJson.contains(std::string{kEscapedKvKey}));
    CHECK(escapedJson[std::string{kEscapedKvKey}].at("$cloverCustom") == "v1");
    CHECK(escapedJson.contains(std::string{kMetaKey}));
    CHECK(escapedJson[std::string{kMetaKey}].at("version") == 2);
    CHECK(escapedJson[std::string{kMetaKey}].at("updatedAtMs").get<std::int64_t>() > 0);

    const auto roundTripped = JsonToSnapshot(escapedJson);
    CHECK(roundTripped.has_value());
    CHECK(roundTripped->kv.contains("$cloverCustom"));
    const auto* roundTrippedVal = std::get_if<std::string>(&roundTripped->kv.at("$cloverCustom").data);
    CHECK(roundTrippedVal != nullptr && *roundTrippedVal == "v1");
    CHECK(roundTripped->updatedAtMs > 0);

    const StorageSnapshot emptySnap;
    const auto            emptyJson = SnapshotToJson(emptySnap);
    CHECK(!emptyJson.contains(std::string{kEscapedKvKey}));
    CHECK(!emptyJson.contains(std::string{kMetaKey}));
}

void TestStorageCollectionCacheEviction() {
    using namespace CloverNT::Storage;
    const TempDir temp("cache_evict");
    auto          opened = PluginStorage::open(
            "CacheEvictPlugin", StorageOptions{.backend = StorageBackend::Sqlite, .filePath = temp.path / "cache.db"});
    CHECK(opened.has_value());
    auto& st = **opened;

    auto col1 = st.rawCollection("items");
    CHECK(col1 != nullptr);
    CHECK(col1->insertRaw(CloverNT::Reflect::BridgeValue{CloverNT::Reflect::BridgeValue::Object{
                                  {"k", CloverNT::Reflect::BridgeValue{std::string{"v"}}}}})
                  .has_value());
    std::weak_ptr<RawCollection> weakCol1 = col1;
    col1.reset();
    CHECK(!weakCol1.expired()); // cached while collection exists

    const auto dropped = st.dropCollection("items");
    CHECK(dropped.has_value() && *dropped);
    CHECK(weakCol1.expired()); // evicted from PluginStorage::Impl::collections on dropCollection()

    auto col2 = st.rawCollection("items2");
    CHECK(col2 != nullptr);
    std::weak_ptr<RawCollection> weakCol2 = col2;
    col2.reset();
    CHECK(st.clearAll().has_value());
    CHECK(weakCol2.expired()); // evicted on clearAll()
    CHECK(st.close().has_value());
}

} // namespace

int main() {
    return CloverNT::Test::RunSuite("CloverStorageTests", [] {
        RunUnifiedBackendContractSuite(CloverNT::Storage::StorageBackend::Sqlite);
        RunUnifiedBackendContractSuite(CloverNT::Storage::StorageBackend::Json);
        TestDefaultBackendsAndBidirectionalMigration();
        TestUnicodePathFileLockReleaseAndRawSql();
        TestStorageLifecycleSafetyAndEdgeCases();
        TestDirectSqlStructQueryAndTypedStorageGet();
        TestStorageJsonEscapedKvMetadata();
        TestStorageCollectionCacheEviction();
    });
}
