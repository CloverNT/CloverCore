#include <CloverNT/API/Utils/String.hpp>
#include <CloverNT/Core/Bindings/StorageBinding.hpp>
#include <CloverNT/Core/JsHost/ReflectBridge.hpp>
#include <CloverNT/Core/Storage/DocumentEngine.hpp>

#include <Alka/Alka.hpp>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <variant>
#include <vector>

namespace CloverNT::Core::Bindings {
namespace {

    [[nodiscard]] auto ResolveIsolate(const Alka::CallInfo& call) noexcept -> v8::Isolate* {
        return call.mIsolate != nullptr ? call.mIsolate : v8::Isolate::GetCurrent();
    }

    [[nodiscard]] auto ResolveContext(const Alka::CallInfo& call, v8::Isolate* const isolate)
            -> v8::Local<v8::Context> {
        return !call.mContext.IsEmpty() ? call.mContext : isolate->GetCurrentContext();
    }

    [[nodiscard]] auto AlkaValueToBridge(v8::Isolate* const           isolate,
                                         const v8::Local<v8::Context> context,
                                         const Alka::Value&           value) -> Reflect::BridgeValue {
        const auto rawVal = value.valid() && value.belongsTo(isolate) ? value.local(isolate)
                                                                      : v8::Undefined(isolate).As<v8::Value>();
        if (rawVal.IsEmpty() || rawVal->IsUndefined()) {
            return Reflect::BridgeValue{nullptr};
        }
        auto bv = JsHost::BridgeValueFromV8WithSchema(
                isolate, context, rawVal, nullptr, nullptr, /*snapshotPlainObjects=*/true);
        if (!bv) {
            throw Alka::JsException(bv.error().message);
        }
        return std::move(*bv);
    }

    [[nodiscard]] auto OptionalFilterToBridge(v8::Isolate* const                isolate,
                                              const v8::Local<v8::Context>      context,
                                              const std::optional<Alka::Value>& filter) -> Reflect::BridgeValue {
        if (!filter.has_value()) {
            return CloverNT::Storage::Filter::All();
        }
        const auto rawVal = filter->valid() && filter->belongsTo(isolate) ? filter->local(isolate)
                                                                          : v8::Undefined(isolate).As<v8::Value>();
        if (rawVal.IsEmpty() || rawVal->IsNullOrUndefined()) {
            return CloverNT::Storage::Filter::All();
        }
        auto bv = JsHost::BridgeValueFromV8WithSchema(
                isolate, context, rawVal, nullptr, nullptr, /*snapshotPlainObjects=*/true);
        if (!bv) {
            throw Alka::JsException(bv.error().message);
        }
        return std::move(*bv);
    }

    [[nodiscard]] auto BridgeToAlkaValue(v8::Isolate* const           isolate,
                                         const v8::Local<v8::Context> context,
                                         const Reflect::BridgeValue&  bv) -> Alka::Value {
        Alka::ConvertCtx cx{isolate, context};
        const auto       jsVal = JsHost::BridgeValueToV8(isolate, context, bv);
        if (!jsVal) {
            throw Alka::JsException(jsVal.error().message);
        }
        return Alka::Value{cx, *jsVal};
    }

    [[nodiscard]] auto ParseFindOptions(const std::optional<StorageFindOptionsDto>& dto)
            -> CloverNT::Storage::FindOptions {
        CloverNT::Storage::FindOptions out{};
        if (!dto.has_value()) {
            return out;
        }
        if (dto->sort.has_value()) {
            if (const auto* vec = std::get_if<std::vector<StorageSortFieldDto>>(&*dto->sort)) {
                out.sort.reserve(vec->size());
                for (const auto& item: *vec) {
                    out.sort.push_back(CloverNT::Storage::SortField{
                            .field = item.field,
                            .order = item.order.has_value() ? static_cast<CloverNT::Storage::SortOrder>(*item.order)
                                                            : CloverNT::Storage::SortOrder::Asc,
                    });
                }
            } else if (const auto* map = std::get_if<JsSortShorthandMap>(&*dto->sort)) {
                out.sort.reserve(map->size());
                for (const auto& [field, spec]: *map) {
                    CloverNT::Storage::SortOrder ord = CloverNT::Storage::SortOrder::Asc;
                    if (const auto* num = std::get_if<double>(&spec)) {
                        ord = *num < 0.0 ? CloverNT::Storage::SortOrder::Desc : CloverNT::Storage::SortOrder::Asc;
                    } else if (const auto* strOrd = std::get_if<JsSortOrder>(&spec)) {
                        ord = static_cast<CloverNT::Storage::SortOrder>(*strOrd);
                    }
                    out.sort.push_back(CloverNT::Storage::SortField{.field = field, .order = ord});
                }
            }
        }
        if (dto->limit.has_value()) {
            if (!std::isfinite(*dto->limit) || *dto->limit < 0.0) {
                throw Alka::JsException("limit must be a non-negative number");
            }
            out.limit = static_cast<std::size_t>(*dto->limit);
        }
        if (dto->offset.has_value()) {
            if (!std::isfinite(*dto->offset) || *dto->offset < 0.0) {
                throw Alka::JsException("offset must be a non-negative number");
            }
            out.offset = static_cast<std::size_t>(*dto->offset);
        }
        return out;
    }

    [[nodiscard]] auto ParseSqlParams(v8::Isolate* const                isolate,
                                      const v8::Local<v8::Context>      context,
                                      const std::optional<Alka::Value>& paramsOpt) -> CloverNT::Storage::SqlParams {
        if (!paramsOpt.has_value()) {
            return CloverNT::Storage::SqlParams{};
        }
        const auto rawVal = paramsOpt->valid() && paramsOpt->belongsTo(isolate)
                                    ? paramsOpt->local(isolate)
                                    : v8::Undefined(isolate).As<v8::Value>();
        if (rawVal.IsEmpty() || rawVal->IsNullOrUndefined()) {
            return CloverNT::Storage::SqlParams{};
        }
        auto bv = JsHost::BridgeValueFromV8WithSchema(
                isolate, context, rawVal, nullptr, nullptr, /*snapshotPlainObjects=*/true);
        if (!bv) {
            throw Alka::JsException(bv.error().message);
        }
        auto parsed = CloverNT::Storage::SqlParams::fromBridge(*bv);
        if (!parsed) {
            throw Alka::JsException(parsed.error().message);
        }
        return std::move(*parsed);
    }

    template <class Runner>
    [[nodiscard]] auto ExecuteJsTransaction(const Alka::CallInfo&                  call,
                                            const JsEventCallback&                 fn,
                                            const std::optional<JsTransactionMode> modeOpt,
                                            Runner&&                               runTx) -> Alka::Value {
        v8::Isolate* const isolate = ResolveIsolate(call);
        const auto         context = ResolveContext(call, isolate);
        Alka::ConvertCtx   cx{isolate, context};

        if (!fn.valid() || !fn.belongsTo(isolate)) {
            throw Alka::JsException("transaction expects a callback function");
        }
        const auto fnLocal = fn.local(isolate);
        if (fnLocal.IsEmpty() || !fnLocal->IsFunction()) {
            throw Alka::JsException("transaction expects a callback function");
        }

        const auto txMode = modeOpt.has_value() ? static_cast<CloverNT::Storage::TransactionMode>(*modeOpt)
                                                : CloverNT::Storage::TransactionMode::Immediate;

        v8::Local<v8::Value>  resultVal = v8::Undefined(isolate);
        v8::Global<v8::Value> caughtJsEx;

        auto outcome = runTx(
                [&]() -> Expected<void> {
                    const v8::TryCatch   tryCatch(isolate);
                    v8::Local<v8::Value> callRet;
                    if (!fnLocal.As<v8::Function>()
                                 ->Call(context, v8::Undefined(isolate), 0, nullptr)
                                 .ToLocal(&callRet)) {
                        if (tryCatch.HasCaught()) {
                            caughtJsEx.Reset(isolate, tryCatch.Exception());
                        }
                        return Unexpected(MakeError(ErrorCategory::Storage,
                                                    CommonErrorCode::CallbackFailed,
                                                    "transaction callback threw an exception"));
                    }
                    if (callRet->IsPromise()) {
                        caughtJsEx.Reset(
                                isolate,
                                v8::Exception::TypeError(
                                        Alka::Detail::utf8ToJs(cx,
                                                               "storage transaction callback must be synchronous "
                                                               "and cannot return a Promise")
                                                .As<v8::String>()));
                        return Unexpected(MakeError(
                                ErrorCategory::Storage,
                                CommonErrorCode::InvalidArgument,
                                "storage transaction callback must be synchronous and cannot return a Promise"));
                    }
                    resultVal = callRet;
                    return {};
                },
                txMode);

        if (!caughtJsEx.IsEmpty()) {
            isolate->ThrowException(caughtJsEx.Get(isolate));
            return Alka::Value{cx, v8::Undefined(isolate)};
        }
        if (!outcome) {
            throw Alka::JsException(outcome.error().message);
        }
        return Alka::Value{cx, resultVal};
    }

} // namespace

auto StorageCollectionApi::name() const -> std::string {
    return mCollection ? std::string{mCollection->name()} : std::string{};
}

auto StorageCollectionApi::insert(const Alka::CallInfo& call, Alka::Value doc) -> std::string {
    if (!mCollection) {
        throw Alka::JsException("collection is unavailable");
    }
    v8::Isolate* const isolate = ResolveIsolate(call);
    const auto         context = ResolveContext(call, isolate);
    const auto         bv      = AlkaValueToBridge(isolate, context, doc);
    auto               id      = mCollection->insertRaw(bv);
    if (!id) {
        throw Alka::JsException(id.error().message);
    }
    return std::move(*id);
}

auto StorageCollectionApi::insertMany(const Alka::CallInfo& call, std::vector<Alka::Value> docs)
        -> std::vector<std::string> {
    if (!mCollection) {
        throw Alka::JsException("collection is unavailable");
    }
    v8::Isolate* const                isolate = ResolveIsolate(call);
    const auto                        context = ResolveContext(call, isolate);
    std::vector<Reflect::BridgeValue> converted;
    converted.reserve(docs.size());
    for (const auto& item: docs) {
        converted.push_back(AlkaValueToBridge(isolate, context, item));
    }
    auto ids = mCollection->insertManyRaw(converted);
    if (!ids) {
        throw Alka::JsException(ids.error().message);
    }
    return std::move(*ids);
}

auto StorageCollectionApi::upsert(const Alka::CallInfo& call, Alka::Value doc) -> std::string {
    if (!mCollection) {
        throw Alka::JsException("collection is unavailable");
    }
    v8::Isolate* const isolate = ResolveIsolate(call);
    const auto         context = ResolveContext(call, isolate);
    const auto         bv      = AlkaValueToBridge(isolate, context, doc);
    auto               id      = mCollection->upsertRaw(bv);
    if (!id) {
        throw Alka::JsException(id.error().message);
    }
    return std::move(*id);
}

auto StorageCollectionApi::findById(const Alka::CallInfo& call, std::string id) const -> Alka::Value {
    v8::Isolate* const isolate = ResolveIsolate(call);
    const auto         context = ResolveContext(call, isolate);
    Alka::ConvertCtx   cx{isolate, context};
    if (!mCollection) {
        return Alka::Value{cx, v8::Undefined(isolate)};
    }
    auto found = mCollection->findByIdRaw(id);
    if (!found) {
        throw Alka::JsException(found.error().message);
    }
    if (!found->has_value()) {
        return Alka::Value{cx, v8::Undefined(isolate)};
    }
    return BridgeToAlkaValue(isolate, context, **found);
}

auto StorageCollectionApi::findOne(const Alka::CallInfo& call, std::optional<Alka::Value> filter) const -> Alka::Value {
    v8::Isolate* const isolate = ResolveIsolate(call);
    const auto         context = ResolveContext(call, isolate);
    Alka::ConvertCtx   cx{isolate, context};
    if (!mCollection) {
        return Alka::Value{cx, v8::Undefined(isolate)};
    }
    const auto filterBv = OptionalFilterToBridge(isolate, context, filter);
    auto       found    = mCollection->findOneRaw(filterBv);
    if (!found) {
        throw Alka::JsException(found.error().message);
    }
    if (!found->has_value()) {
        return Alka::Value{cx, v8::Undefined(isolate)};
    }
    return BridgeToAlkaValue(isolate, context, **found);
}

auto StorageCollectionApi::find(const Alka::CallInfo&                call,
                                std::optional<Alka::Value>           filter,
                                std::optional<StorageFindOptionsDto> options) const -> std::vector<Alka::Value> {
    v8::Isolate* const isolate = ResolveIsolate(call);
    const auto         context = ResolveContext(call, isolate);
    if (!mCollection) {
        return {};
    }
    const auto filterBv = OptionalFilterToBridge(isolate, context, filter);
    const auto findOpts = ParseFindOptions(options);
    auto       rows     = mCollection->findRaw(filterBv, findOpts);
    if (!rows) {
        throw Alka::JsException(rows.error().message);
    }
    std::vector<Alka::Value> out;
    out.reserve(rows->size());
    for (const auto& doc: *rows) {
        out.push_back(BridgeToAlkaValue(isolate, context, doc));
    }
    return out;
}

auto StorageCollectionApi::count(const Alka::CallInfo& call, std::optional<Alka::Value> filter) const -> double {
    if (!mCollection) {
        return 0.0;
    }
    v8::Isolate* const isolate  = ResolveIsolate(call);
    const auto         context  = ResolveContext(call, isolate);
    const auto         filterBv = OptionalFilterToBridge(isolate, context, filter);
    auto               res      = mCollection->count(filterBv);
    if (!res) {
        throw Alka::JsException(res.error().message);
    }
    return static_cast<double>(*res);
}

bool StorageCollectionApi::exists(const Alka::CallInfo& call, std::optional<Alka::Value> filter) const {
    if (!mCollection) {
        return false;
    }
    v8::Isolate* const isolate  = ResolveIsolate(call);
    const auto         context  = ResolveContext(call, isolate);
    const auto         filterBv = OptionalFilterToBridge(isolate, context, filter);
    auto               res      = mCollection->exists(filterBv);
    if (!res) {
        throw Alka::JsException(res.error().message);
    }
    return *res;
}

bool StorageCollectionApi::updateById(const Alka::CallInfo& call, std::string id, Alka::Value patch) {
    if (!mCollection) {
        return false;
    }
    v8::Isolate* const isolate = ResolveIsolate(call);
    const auto         context = ResolveContext(call, isolate);
    const auto         patchBv = AlkaValueToBridge(isolate, context, patch);
    auto               res     = mCollection->updateByIdRaw(id, patchBv);
    if (!res) {
        throw Alka::JsException(res.error().message);
    }
    return *res;
}

auto StorageCollectionApi::updateOne(const Alka::CallInfo& call, Alka::Value filter, Alka::Value patch)
        -> StorageUpdateResultDto {
    if (!mCollection) {
        return {};
    }
    v8::Isolate* const isolate  = ResolveIsolate(call);
    const auto         context  = ResolveContext(call, isolate);
    const auto         filterBv = OptionalFilterToBridge(isolate, context, filter);
    const auto         patchBv  = AlkaValueToBridge(isolate, context, patch);
    auto               res      = mCollection->updateOneRaw(filterBv, patchBv);
    if (!res) {
        throw Alka::JsException(res.error().message);
    }
    return StorageUpdateResultDto{
            .matchedCount  = static_cast<double>(res->matchedCount),
            .modifiedCount = static_cast<double>(res->modifiedCount),
    };
}

auto StorageCollectionApi::updateMany(const Alka::CallInfo& call, Alka::Value filter, Alka::Value patch)
        -> StorageUpdateResultDto {
    if (!mCollection) {
        return {};
    }
    v8::Isolate* const isolate  = ResolveIsolate(call);
    const auto         context  = ResolveContext(call, isolate);
    const auto         filterBv = OptionalFilterToBridge(isolate, context, filter);
    const auto         patchBv  = AlkaValueToBridge(isolate, context, patch);
    auto               res      = mCollection->updateManyRaw(filterBv, patchBv);
    if (!res) {
        throw Alka::JsException(res.error().message);
    }
    return StorageUpdateResultDto{
            .matchedCount  = static_cast<double>(res->matchedCount),
            .modifiedCount = static_cast<double>(res->modifiedCount),
    };
}

bool StorageCollectionApi::replaceById(const Alka::CallInfo& call, std::string id, Alka::Value doc) {
    if (!mCollection) {
        return false;
    }
    v8::Isolate* const isolate = ResolveIsolate(call);
    const auto         context = ResolveContext(call, isolate);
    const auto         docBv   = AlkaValueToBridge(isolate, context, doc);
    auto               res     = mCollection->replaceByIdRaw(id, docBv);
    if (!res) {
        throw Alka::JsException(res.error().message);
    }
    return *res;
}

bool StorageCollectionApi::deleteById(std::string id) {
    if (!mCollection) {
        return false;
    }
    auto res = mCollection->deleteById(id);
    if (!res) {
        throw Alka::JsException(res.error().message);
    }
    return *res;
}

bool StorageCollectionApi::deleteOne(const Alka::CallInfo& call, Alka::Value filter) {
    if (!mCollection) {
        return false;
    }
    v8::Isolate* const isolate  = ResolveIsolate(call);
    const auto         context  = ResolveContext(call, isolate);
    const auto         filterBv = OptionalFilterToBridge(isolate, context, filter);
    auto               res      = mCollection->deleteOne(filterBv);
    if (!res) {
        throw Alka::JsException(res.error().message);
    }
    return *res;
}

auto StorageCollectionApi::deleteMany(const Alka::CallInfo& call, Alka::Value filter) -> double {
    if (!mCollection) {
        return 0.0;
    }
    v8::Isolate* const isolate  = ResolveIsolate(call);
    const auto         context  = ResolveContext(call, isolate);
    const auto         filterBv = OptionalFilterToBridge(isolate, context, filter);
    auto               res      = mCollection->deleteMany(filterBv);
    if (!res) {
        throw Alka::JsException(res.error().message);
    }
    return static_cast<double>(*res);
}

void StorageCollectionApi::clear() {
    if (!mCollection) {
        return;
    }
    if (auto res = mCollection->clear(); !res) {
        throw Alka::JsException(res.error().message);
    }
}

void StorageCollectionApi::ensureIndex(std::string field, std::optional<StorageIndexOptionsDto> options) {
    if (!mCollection) {
        return;
    }
    const CloverNT::Storage::IndexOptions opts{
            .unique = options.has_value() && options->unique.value_or(false),
    };
    if (auto res = mCollection->ensureIndex(field, opts); !res) {
        throw Alka::JsException(res.error().message);
    }
}

bool StorageCollectionApi::dropIndex(std::string field) {
    if (!mCollection) {
        return false;
    }
    auto res = mCollection->dropIndex(field);
    if (!res) {
        throw Alka::JsException(res.error().message);
    }
    return *res;
}

auto StorageCollectionApi::indexes() const -> std::vector<StorageIndexInfoDto> {
    if (!mCollection) {
        return {};
    }
    auto list = mCollection->indexes();
    if (!list) {
        throw Alka::JsException(list.error().message);
    }
    std::vector<StorageIndexInfoDto> out;
    out.reserve(list->size());
    for (const auto& [name, field, unique]: *list) {
        out.push_back(StorageIndexInfoDto{
                .name   = name,
                .field  = field,
                .unique = unique,
        });
    }
    return out;
}

auto SqliteDatabaseApi::filePath() const -> std::string {
    const auto db = database();
    return db ? Utils::PathToUtf8(db->filePath()) : std::string{};
}

bool SqliteDatabaseApi::isOpen() const {
    const auto db = database();
    return db && db->isOpen();
}

bool SqliteDatabaseApi::isReadOnly() const {
    const auto db = database();
    return db && db->isReadOnly();
}

void SqliteDatabaseApi::exec(std::string sql) {
    const auto db = database();
    if (!db) {
        throw Alka::JsException("SQLite database is closed");
    }
    if (auto res = db->exec(sql); !res) {
        throw Alka::JsException(res.error().message);
    }
}

auto SqliteDatabaseApi::run(const Alka::CallInfo& call, std::string sql, std::optional<Alka::Value> params)
        -> SqliteRunResultDto {
    const auto db = database();
    if (!db) {
        throw Alka::JsException("SQLite database is closed");
    }
    v8::Isolate* const isolate   = ResolveIsolate(call);
    const auto         context   = ResolveContext(call, isolate);
    const auto         sqlParams = ParseSqlParams(isolate, context, params);
    auto               res       = db->run(sql, sqlParams);
    if (!res) {
        throw Alka::JsException(res.error().message);
    }
    return SqliteRunResultDto{
            .changes         = static_cast<double>(res->changes),
            .lastInsertRowid = static_cast<double>(res->lastInsertRowid),
    };
}

auto SqliteDatabaseApi::query(const Alka::CallInfo& call, std::string sql, std::optional<Alka::Value> params) const
        -> std::vector<Alka::Value> {
    const auto db = database();
    if (!db) {
        throw Alka::JsException("SQLite database is closed");
    }
    v8::Isolate* const isolate   = ResolveIsolate(call);
    const auto         context   = ResolveContext(call, isolate);
    const auto         sqlParams = ParseSqlParams(isolate, context, params);
    auto               rows      = db->queryRaw(sql, sqlParams);
    if (!rows) {
        throw Alka::JsException(rows.error().message);
    }
    std::vector<Alka::Value> out;
    out.reserve(rows->size());
    for (const auto& row: *rows) {
        out.push_back(BridgeToAlkaValue(isolate, context, row));
    }
    return out;
}

auto SqliteDatabaseApi::queryOne(const Alka::CallInfo& call, std::string sql, std::optional<Alka::Value> params) const
        -> Alka::Value {
    const auto         db      = database();
    v8::Isolate* const isolate = ResolveIsolate(call);
    const auto         context = ResolveContext(call, isolate);
    Alka::ConvertCtx   cx{isolate, context};
    if (!db) {
        throw Alka::JsException("SQLite database is closed");
    }
    const auto sqlParams = ParseSqlParams(isolate, context, params);
    auto       row       = db->queryOneRaw(sql, sqlParams);
    if (!row) {
        throw Alka::JsException(row.error().message);
    }
    if (!row->has_value()) {
        return Alka::Value{cx, v8::Undefined(isolate)};
    }
    return BridgeToAlkaValue(isolate, context, **row);
}

auto SqliteDatabaseApi::transaction(const Alka::CallInfo&            call,
                                    JsEventCallback                  fn,
                                    std::optional<JsTransactionMode> mode) -> Alka::Value {
    const auto db = database();
    if (!db) {
        throw Alka::JsException("SQLite database is closed");
    }
    return ExecuteJsTransaction(call,
                                fn,
                                mode,
                                [&](const std::function<Expected<void>()>&   body,
                                    const CloverNT::Storage::TransactionMode m) { return db->transaction(body, m); });
}

void SqliteDatabaseApi::checkpoint() {
    const auto db = database();
    if (!db) {
        throw Alka::JsException("SQLite database is closed");
    }
    if (auto res = db->checkpoint(); !res) {
        throw Alka::JsException(res.error().message);
    }
}

void SqliteDatabaseApi::close() {
    const auto db = database();
    if (!db) {
        return;
    }
    if (auto res = db->close(); !res) {
        throw Alka::JsException(res.error().message);
    }
}

auto PluginStorageApi::filePath() const -> std::string {
    return mStorage ? Utils::PathToUtf8(mStorage->filePath()) : std::string{};
}

auto PluginStorageApi::backend() const -> JsStorageBackend {
    return mStorage ? JsStorageBackend{mStorage->backend()}
                    : JsStorageBackend{CloverNT::Storage::StorageBackend::Sqlite};
}

bool PluginStorageApi::isOpen() const {
    return mStorage && mStorage->isOpen();
}

bool PluginStorageApi::has(std::string key) const {
    return mStorage && mStorage->has(key);
}

auto PluginStorageApi::keys() const -> std::vector<std::string> {
    return mStorage ? mStorage->keys() : std::vector<std::string>{};
}

auto PluginStorageApi::get(const Alka::CallInfo& call, std::string key, std::optional<Alka::Value> fallback) const
        -> Alka::Value {
    v8::Isolate* const isolate = ResolveIsolate(call);
    const auto         context = ResolveContext(call, isolate);
    Alka::ConvertCtx   cx{isolate, context};

    if (mStorage) {
        if (const auto raw = mStorage->getRaw(key); raw.has_value()) {
            return BridgeToAlkaValue(isolate, context, *raw);
        }
    }
    if (fallback && fallback->valid() && fallback->belongsTo(isolate)) {
        return std::move(*fallback);
    }
    return Alka::Value{cx, v8::Undefined(isolate)};
}

void PluginStorageApi::set(const Alka::CallInfo& call, std::string key, Alka::Value value) {
    if (!mStorage) {
        return;
    }
    v8::Isolate* const isolate = ResolveIsolate(call);
    const auto         context = ResolveContext(call, isolate);
    const auto         rawVal =
            value.valid() && value.belongsTo(isolate) ? value.local(isolate) : v8::Undefined(isolate).As<v8::Value>();
    if (rawVal->IsUndefined()) {
        (void) mStorage->remove(key);
        return;
    }
    auto bv = JsHost::BridgeValueFromV8WithSchema(
            isolate, context, rawVal, nullptr, nullptr, /*snapshotPlainObjects=*/true);
    if (!bv) {
        throw Alka::JsException(bv.error().message);
    }
    if (const auto res = mStorage->setRaw(key, *bv); !res) {
        throw Alka::JsException(res.error().message);
    }
}

bool PluginStorageApi::remove(std::string key) {
    return mStorage && mStorage->remove(key);
}

void PluginStorageApi::clear() {
    if (!mStorage) {
        return;
    }
    if (const auto res = mStorage->clear(); !res) {
        throw Alka::JsException(res.error().message);
    }
}

void PluginStorageApi::clearAll() {
    if (!mStorage) {
        return;
    }
    if (const auto res = mStorage->clearAll(); !res) {
        throw Alka::JsException(res.error().message);
    }
    std::lock_guard lock(mSubApisMutex);
    mCollections.clear();
}

void PluginStorageApi::reload() {
    if (!mStorage) {
        return;
    }
    if (const auto res = mStorage->reload(); !res) {
        throw Alka::JsException(res.error().message);
    }
}

void PluginStorageApi::flush() {
    if (!mStorage) {
        return;
    }
    if (const auto res = mStorage->flush(); !res) {
        throw Alka::JsException(res.error().message);
    }
}

void PluginStorageApi::close() {
    if (!mStorage) {
        return;
    }
    if (const auto res = mStorage->close(); !res) {
        throw Alka::JsException(res.error().message);
    }
}

auto PluginStorageApi::collection(std::string name) -> StorageCollectionApi& {
    if (!mStorage) {
        throw Alka::JsException("PluginStorage is unavailable");
    }
    if (auto valid = Storage::ValidateCollectionName(name); !valid) {
        throw Alka::JsException(valid.error().message);
    }
    std::lock_guard lock(mSubApisMutex);
    auto            it = mCollections.find(name);
    if (it == mCollections.end()) {
        it = mCollections.emplace(name, std::make_unique<StorageCollectionApi>(mStorage->rawCollection(name))).first;
    }
    return *it->second;
}

auto PluginStorageApi::collections() const -> std::vector<std::string> {
    if (!mStorage) {
        return {};
    }
    auto list = mStorage->collections();
    if (!list) {
        throw Alka::JsException(list.error().message);
    }
    return std::move(*list);
}

bool PluginStorageApi::hasCollection(std::string name) const {
    if (!mStorage) {
        return false;
    }
    auto res = mStorage->hasCollection(name);
    if (!res) {
        throw Alka::JsException(res.error().message);
    }
    return *res;
}

bool PluginStorageApi::dropCollection(std::string name) {
    if (!mStorage) {
        return false;
    }
    auto res = mStorage->dropCollection(name);
    if (!res) {
        throw Alka::JsException(res.error().message);
    }
    if (*res) {
        std::lock_guard lock(mSubApisMutex);
        mCollections.erase(name);
    }
    return *res;
}

auto PluginStorageApi::transaction(const Alka::CallInfo&            call,
                                   JsEventCallback                  fn,
                                   std::optional<JsTransactionMode> mode) -> Alka::Value {
    if (!mStorage) {
        throw Alka::JsException("PluginStorage is unavailable");
    }
    return ExecuteJsTransaction(
            call,
            fn,
            mode,
            [&](const std::function<Expected<void>()>& body, const CloverNT::Storage::TransactionMode m) {
                return mStorage->transaction(body, m);
            });
}

auto PluginStorageApi::sqlite() -> SqliteDatabaseApi* {
    if (!mStorage) {
        return nullptr;
    }
    auto db = mStorage->sqlite();
    if (!db) {
        if (db.error().code == static_cast<std::int32_t>(CommonErrorCode::Unsupported)) {
            return nullptr;
        }
        throw Alka::JsException(db.error().message);
    }
    std::lock_guard lock(mSubApisMutex);
    if (!mSqliteApi) {
        mSqliteApi = std::make_unique<SqliteDatabaseApi>(std::move(*db));
    } else {
        mSqliteApi->setDatabase(std::move(*db));
    }
    return mSqliteApi.get();
}

void PluginConfigApi::setDefaults(Reflect::BridgeValue defaults) {
    if (mConfig) {
        (void) mConfig->ensureDefaults(defaults);
    }
    mDefaults = std::move(defaults);
}

auto PluginConfigApi::filePath() const -> std::string {
    return mConfig ? Utils::PathToUtf8(mConfig->filePath()) : std::string{};
}

auto PluginConfigApi::all(const Alka::CallInfo& call) const -> Alka::Value {
    v8::Isolate* const isolate = ResolveIsolate(call);
    const auto         context = ResolveContext(call, isolate);
    Alka::ConvertCtx   cx{isolate, context};
    if (!mConfig) {
        return Alka::Value{cx, v8::Object::New(isolate)};
    }
    const auto merged = mConfig->getAll(mDefaults ? &*mDefaults : nullptr);
    return BridgeToAlkaValue(isolate, context, merged);
}

auto PluginConfigApi::get(const Alka::CallInfo& call, std::string key, std::optional<Alka::Value> fallback) const
        -> Alka::Value {
    v8::Isolate* const isolate = ResolveIsolate(call);
    const auto         context = ResolveContext(call, isolate);
    Alka::ConvertCtx   cx{isolate, context};

    if (mConfig) {
        if (const auto field = mConfig->getField(key, mDefaults ? &*mDefaults : nullptr); field.has_value()) {
            return BridgeToAlkaValue(isolate, context, *field);
        }
    }
    if (fallback && fallback->valid() && fallback->belongsTo(isolate)) {
        return std::move(*fallback);
    }
    return Alka::Value{cx, v8::Undefined(isolate)};
}

void PluginConfigApi::set(const Alka::CallInfo& call, std::string key, Alka::Value value) {
    if (!mConfig) {
        return;
    }
    v8::Isolate* const isolate = ResolveIsolate(call);
    const auto         context = ResolveContext(call, isolate);
    const auto         rawVal =
            value.valid() && value.belongsTo(isolate) ? value.local(isolate) : v8::Undefined(isolate).As<v8::Value>();
    auto bv = JsHost::BridgeValueFromV8WithSchema(
            isolate, context, rawVal, nullptr, nullptr, /*snapshotPlainObjects=*/true);
    if (!bv) {
        throw Alka::JsException(bv.error().message);
    }
    if (const auto res = mConfig->setField(key, *bv); !res) {
        throw Alka::JsException(res.error().message);
    }
}

void PluginConfigApi::patch(const Alka::CallInfo& call, Alka::Value partial) {
    if (!mConfig) {
        return;
    }
    v8::Isolate* const isolate = ResolveIsolate(call);
    const auto         context = ResolveContext(call, isolate);
    const auto         rawVal  = partial.valid() && partial.belongsTo(isolate) ? partial.local(isolate)
                                                                               : v8::Undefined(isolate).As<v8::Value>();
    auto               bv      = JsHost::BridgeValueFromV8WithSchema(
            isolate, context, rawVal, nullptr, nullptr, /*snapshotPlainObjects=*/true);
    if (!bv) {
        throw Alka::JsException(bv.error().message);
    }
    if (const auto res = mConfig->patch(*bv); !res) {
        throw Alka::JsException(res.error().message);
    }
}

void PluginConfigApi::reload() {
    if (!mConfig) {
        return;
    }
    if (const auto res = mConfig->reload(); !res) {
        throw Alka::JsException(res.error().message);
    }
}

void PluginConfigApi::save() {
    if (!mConfig) {
        return;
    }
    if (const auto res = mConfig->save(); !res) {
        throw Alka::JsException(res.error().message);
    }
}

} // namespace CloverNT::Core::Bindings
