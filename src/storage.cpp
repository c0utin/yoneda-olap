#include "query.hpp"
#include "writer.hpp"
#include "duckdb/function/copy_function.hpp"
#include "duckdb/planner/operator/logical_get.hpp"
#include "duckdb/planner/expression/bound_function_expression.hpp"
#include "duckdb/planner/expression/bound_columnref_expression.hpp"
#include "duckdb/planner/expression/bound_constant_expression.hpp"
#include "duckdb.hpp"
#include "duckdb/catalog/duck_catalog.hpp"
#include "duckdb/catalog/catalog_entry/duck_schema_entry.hpp"
#include "duckdb/catalog/catalog_entry/view_catalog_entry.hpp"
#include "duckdb/catalog/default/default_views.hpp"
#include "duckdb/main/extension/extension_loader.hpp"
#include "duckdb/storage/storage_extension.hpp"
#include "duckdb/transaction/duck_transaction_manager.hpp"
#include "duckdb/transaction/duck_transaction.hpp"
#include "duckdb/catalog/catalog_entry/table_catalog_entry.hpp"
#include "duckdb/storage/table_storage_info.hpp"
#include "duckdb/parser/parsed_data/create_table_info.hpp"
#include "duckdb/execution/physical_plan_generator.hpp"
#include "duckdb/planner/operator/logical_insert.hpp"
#include "duckdb/planner/operator/logical_update.hpp"
#include "duckdb/planner/operator/logical_delete.hpp"
#include "duckdb/planner/expression/bound_reference_expression.hpp"
#include <sstream>
#include <set>

namespace yoneda {
using namespace duckdb;

static void check_access(ClientContext &ctx) {
    if (!DBConfig::GetConfig(ctx).options.enable_external_access)
        throw PermissionException("Yoneda requires external file access");
}

struct Version {
    fs::path dir;
    shared_ptr<Snapshot> index;
    Manifest base;  // CURRENT when the transaction first read the index
    Staged pending; // exactly the staged segments that index->manifest names
    explicit Version(const fs::path &path)
        : dir(path), index(make_shared_ptr<Snapshot>(path)), base(index->manifest) {}
};

struct Transactions : DuckTransactionManager {
    using DuckTransactionManager::DuckTransactionManager;
    mutex guard;
    std::map<Transaction *, Version> versions;

    Version &get(Transaction &tx, const fs::path &path) {
        lock_guard<mutex> lock(guard);
        return versions.try_emplace(&tx, path).first->second;
    }
    void RollbackTransaction(Transaction &tx) override {
        {
            lock_guard<mutex> lock(guard);
            versions.erase(&tx);
        }
        DuckTransactionManager::RollbackTransaction(tx);
    }
    ErrorData CommitTransaction(ClientContext &ctx, Transaction &tx) override {
        std::unique_lock<mutex> lock(guard);
        auto node = versions.extract(&tx);
        lock.unlock();
        if (tx.Cast<DuckTransaction>().ChangesMade()) {
            DuckTransactionManager::RollbackTransaction(tx);
            return ErrorData(TransactionException("Yoneda has a fixed schema"));
        }
        // Publish first: DuckDB's side holds no Yoneda data, so a failed publish
        // (for example a lost write conflict) leaves both sides rolled back.
        if (node && !node.mapped().pending.empty()) {
            auto &v = node.mapped();
            try {
                commit(v.dir, v.base, v.index->manifest, v.pending);
            } catch (const std::exception &ex) {
                DuckTransactionManager::RollbackTransaction(tx);
                return ErrorData(TransactionException(ex.what()));
            }
        }
        return DuckTransactionManager::CommitTransaction(ctx, tx);
    }
};

struct Store : DuckCatalog {
    fs::path path;
    shared_ptr<Snapshot> pinned;
    Store(AttachedDatabase &db, const string &dir, bool readonly)
        : DuckCatalog(db), path(fs::canonical(dir)) {
        if (readonly)
            pinned = make_shared_ptr<Snapshot>(path);
        else {
            Lock lock(path, LOCK_SH);
            Manifest::read(path);
        }
    }
    Version &version(ClientContext &ctx) {
        auto &tx = Transaction::Get(ctx, *this);
        return static_cast<Transactions &>(tx.manager).get(tx, path);
    }
    string GetCatalogType() override { return "yoneda"; }
    PhysicalOperator &PlanInsert(ClientContext &, PhysicalPlanGenerator &, LogicalInsert &,
                                 optional_ptr<PhysicalOperator>) override;
    PhysicalOperator &PlanUpdate(ClientContext &, PhysicalPlanGenerator &, LogicalUpdate &,
                                 PhysicalOperator &) override;
    PhysicalOperator &PlanDelete(ClientContext &, PhysicalPlanGenerator &, LogicalDelete &,
                                 PhysicalOperator &) override;
};

struct Binding : TableFunctionData {
    shared_ptr<Snapshot> index;
    bool edges = false, search = false, expand = true, ranked = false, rm3 = false, votes = false;
    uint32_t k = 100;
    string query;
    bool SupportStatementCache() const override { return false; }
};

static shared_ptr<Snapshot> snapshot(ClientContext &ctx, const string &name) {
    auto store = dynamic_cast<Store *>(&Catalog::GetCatalog(ctx, name));
    if (!store)
        throw BinderException("Expected an attached Yoneda catalog");
    return store->pinned ? store->pinned : store->version(ctx).index;
}

struct Match : FunctionData {
    shared_ptr<Snapshot> index;
    string query;
    unique_ptr<FunctionData> Copy() const override { return make_uniq<Match>(*this); }
    bool Equals(const FunctionData &other) const override {
        auto &m = other.Cast<Match>();
        return index.get() == m.index.get() && query == m.query;
    }
    bool SupportStatementCache() const override { return false; }
};

static unique_ptr<FunctionData> bind_match(ClientContext &ctx, ScalarFunction &,
                                           vector<unique_ptr<Expression>> &args) {
    auto literal = [&](size_t i) {
        if (args[i]->GetExpressionClass() != ExpressionClass::BOUND_CONSTANT ||
            args[i]->Cast<BoundConstantExpression>().value.IsNull())
            throw BinderException("yoneda_match requires a constant catalog and query");
        return args[i]->Cast<BoundConstantExpression>().value.GetValue<string>();
    };
    auto m = make_uniq<Match>();
    m->index = snapshot(ctx, literal(0));
    m->query = literal(2);
    return m;
}

// Expressions outside a direct documents scan (e.g. an OR with another predicate)
// still have the same meaning when DuckDB evaluates them above the scan.
static void match(DataChunk &args, ExpressionState &state, Vector &result) {
    auto &m = state.expr.Cast<BoundFunctionExpression>().bind_info->Cast<Match>();
    auto ids = m.index->search(m.query, true);
    UnaryExecutor::Execute<uint32_t, bool>(args.data[1], result, args.size(),
                                           [&](uint32_t id) { return ids.contains(id); });
}

static void push_match(ClientContext &, LogicalGet &get, FunctionData *data,
                       vector<unique_ptr<Expression>> &filters) {
    auto &b = data->Cast<Binding>();
    if (b.search)
        return;
    for (auto it = filters.begin(); it != filters.end(); ++it) {
        if ((*it)->GetExpressionClass() != ExpressionClass::BOUND_FUNCTION)
            continue;
        auto &fn = (*it)->Cast<BoundFunctionExpression>();
        auto m = dynamic_cast<Match *>(fn.bind_info.get());
        if (!m || m->index.get() != b.index.get() ||
            fn.children[1]->GetExpressionClass() != ExpressionClass::BOUND_COLUMN_REF)
            continue;
        auto ref = fn.children[1]->Cast<BoundColumnRefExpression>().binding;
        if (ref.table_index != get.table_index ||
            get.GetColumnIds().at(ref.column_index).GetPrimaryIndex() != 0)
            continue;
        b.search = true;
        b.query = m->query;
        filters.erase(it);
        return;
    }
}

static unique_ptr<FunctionData> bind_scan(ClientContext &ctx, TableFunctionBindInput &input,
                                          vector<LogicalType> &types, vector<string> &names) {
    auto binding = make_uniq<Binding>();
    binding->index = snapshot(ctx, input.inputs[0].GetValue<string>());
    binding->edges = input.table_function.name == "yoneda_aliases";
    if (binding->edges) {
        names = {"term", "alias", "shared_frames", "total_frames"};
        types = {LogicalType::VARCHAR, LogicalType::VARCHAR, LogicalType::UINTEGER, LogicalType::UINTEGER};
    } else {
        names = {"id", "body"};
        types = {LogicalType::UINTEGER, LogicalType::VARCHAR};
        if (input.inputs.size() == 2) {
            binding->votes = input.table_function.name == "yoneda_votes";
            binding->ranked = binding->votes || input.table_function.name == "yoneda_rank";
            binding->search = !binding->ranked;
            if (binding->ranked) {
                names.push_back("score");
                types.push_back(LogicalType::DOUBLE);
                if (input.named_parameters.count("k"))
                    binding->k = input.named_parameters.at("k").GetValue<uint32_t>();
                if (input.named_parameters.count("rm3"))
                    binding->rm3 = input.named_parameters.at("rm3").GetValue<bool>();
            }
            binding->query = input.inputs[1].GetValue<string>();
            if (input.named_parameters.count("expand"))
                binding->expand = input.named_parameters.at("expand").GetValue<bool>();
        }
    }
    return binding;
}

struct Cursor : GlobalTableFunctionState {
    Roaring hits;
    RoaringSetBitForwardIterator next;
    std::vector<Hit> ranked;
    vector<column_t> columns;
    idx_t row = 0;
    Cursor(const Binding &b, const vector<column_t> &ids)
        : hits(b.search ? b.index->search(b.query, b.expand) : Roaring()), next(hits.begin()), columns(ids) {
        if (b.votes)
            ranked = b.index->votes(b.query, b.k);
        else if (b.ranked)
            ranked = b.index->rank(b.query, b.expand, b.k, b.rm3);
    }
};

static unique_ptr<GlobalTableFunctionState> init(ClientContext &, TableFunctionInitInput &input) {
    return make_uniq<Cursor>(input.bind_data->Cast<Binding>(), input.column_ids);
}

static void scan(ClientContext &, TableFunctionInput &input, DataChunk &out) {
    auto &b = input.bind_data->Cast<Binding>();
    auto &index = *b.index;
    auto &cursor = input.global_state->Cast<Cursor>();
    idx_t n = 0;
    while (n < STANDARD_VECTOR_SIZE) {
        if (b.edges) {
            if (cursor.row >= index.edges.size())
                break;
            auto &e = index.edges[cursor.row++];
            out.SetValue(0, n, e.a);
            out.SetValue(1, n, e.b);
            out.SetValue(2, n, Value::UINTEGER(e.common));
            out.SetValue(3, n, Value::UINTEGER(e.total));
        } else {
            uint32_t id;
            if (b.ranked) {
                if (cursor.row >= cursor.ranked.size())
                    break;
                id = cursor.ranked[cursor.row++].id;
            } else if (b.search) {
                if (cursor.next == cursor.hits.end())
                    break;
                id = *cursor.next;
                ++cursor.next;
            } else {
                if (cursor.row >= index.count)
                    break;
                id = ++cursor.row;
                if (index.deleted.contains(id))
                    continue;
            }
            for (idx_t col = 0; col < cursor.columns.size(); ++col) {
                if (cursor.columns[col] == 2)
                    FlatVector::GetData<double>(out.data[col])[n] = cursor.ranked[cursor.row - 1].score;
                else if (cursor.columns[col] == 1)
                    out.SetValue(col, n, index.document(id));
                else if (cursor.columns[col] == 0)
                    FlatVector::GetData<uint32_t>(out.data[col])[n] = id;
                else
                    out.SetValue(col, n, Value::BIGINT(id));
            }
        }
        ++n;
    }
    out.SetCardinality(n);
}

struct Documents : TableCatalogEntry {
    using TableCatalogEntry::TableCatalogEntry;
    unique_ptr<BaseStatistics> GetStatistics(ClientContext &, column_t) override { return nullptr; }
    TableStorageInfo GetStorageInfo(ClientContext &) override { return {}; }
    TableFunction GetScanFunction(ClientContext &ctx, unique_ptr<FunctionData> &data) override {
        auto binding = make_uniq<Binding>();
        binding->index = static_cast<Store &>(catalog).version(ctx).index;
        data = std::move(binding);
        TableFunction fn("yoneda_documents", {}, scan, nullptr, init);
        fn.projection_pushdown = true;
        fn.pushdown_complex_filter = push_match;
        return fn;
    }
};

struct Changes : GlobalSinkState {
    std::map<uint32_t, std::optional<string>> rows;
    uint64_t last;
    explicit Changes(uint64_t last) : last(last) {}
};

struct Modify : PhysicalOperator {
    Store &store;
    LogicalOperatorType action;
    idx_t rowid;
    Modify(PhysicalPlan &plan, Store &store, LogicalOperator &op, PhysicalOperator &child, idx_t rowid)
        : PhysicalOperator(plan, PhysicalOperatorType::EXTENSION, op.types, op.estimated_cardinality),
          store(store), action(op.type), rowid(rowid) {
        children.push_back(child);
    }
    bool IsSink() const override { return true; }
    bool IsSource() const override { return true; }
    unique_ptr<GlobalSinkState> GetGlobalSinkState(ClientContext &ctx) const override {
        check_access(ctx);
        return make_uniq<Changes>(store.version(ctx).index->count);
    }
    SinkResultType Sink(ExecutionContext &, DataChunk &chunk, OperatorSinkInput &input) const override {
        auto &changes = input.global_state.Cast<Changes>();
        for (idx_t i = 0; i < chunk.size(); ++i) {
            const bool insert = action == LogicalOperatorType::LOGICAL_INSERT;
            uint64_t id = insert ? ++changes.last : chunk.GetValue(rowid, i).GetValue<uint32_t>();
            if (id > UINT32_MAX ||
                (insert && !chunk.GetValue(0, i).IsNull() && chunk.GetValue(0, i).GetValue<uint32_t>() != id))
                throw ConstraintException("Yoneda IDs must be sequential; insert into documents(body)");
            if (action == LogicalOperatorType::LOGICAL_DELETE) {
                changes.rows.emplace(id, std::nullopt);
            } else {
                auto body = chunk.GetValue(insert ? 1 : 0, i);
                if (body.IsNull())
                    throw ConstraintException("Yoneda bodies cannot be NULL");
                changes.rows.emplace(id, StringValue::Get(body));
            }
        }
        return SinkResultType::NEED_MORE_INPUT;
    }
    SourceResultType GetData(ExecutionContext &ctx, DataChunk &out, OperatorSourceInput &) const override {
        auto &changes = sink_state->Cast<Changes>();
        if (!changes.rows.empty()) {
            auto &v = store.version(ctx.client);
            auto old = v.index;
            auto next = old->manifest;
            Staged staged;
            // Rewrite IDs (first, last] into one staged segment; erased IDs keep empty slots.
            auto stage = [&](uint64_t first, uint64_t last) {
                auto writer = make_uniq<Writer>(store.path, first);
                for (auto id = first + 1; id <= last; ++id) {
                    auto it = changes.rows.find(id);
                    if (old->deleted.contains(id) || (it != changes.rows.end() && !it->second))
                        writer->erase_slot();
                    else {
                        auto body = it == changes.rows.end() ? old->document(id) : *it->second;
                        writer->add(body, words(body));
                    }
                }
                auto name = writer->seal();
                staged.emplace(name, std::move(writer));
                return name;
            };
            std::set<size_t> touched;
            for (auto &[id, body] : changes.rows)
                if (id <= old->count)
                    touched.insert(lower_bound(old->ends.begin(), old->ends.end(), id) - old->ends.begin());
            for (auto i : touched)
                next.segments[i] = stage(i ? old->ends[i - 1] : 0, old->ends[i]);
            if (changes.last > old->count)
                next.segments.push_back(stage(old->count, changes.last));
            v.index = make_shared_ptr<Snapshot>(store.path, &next);
            // Segments this transaction staged earlier and has now replaced are garbage.
            for (auto i : touched)
                v.pending.erase(old->manifest.segments[i]);
            v.pending.merge(staged);
        }
        out.SetCardinality(1);
        out.SetValue(0, 0, Value::BIGINT(changes.rows.size()));
        return SourceResultType::FINISHED;
    }
};

PhysicalOperator &Store::PlanInsert(ClientContext &, PhysicalPlanGenerator &planner, LogicalInsert &op,
                                    optional_ptr<PhysicalOperator> child) {
    if (!dynamic_cast<Documents *>(&op.table) || op.return_chunk ||
        op.on_conflict_info.action_type != OnConflictAction::THROW || !child)
        throw BinderException("Expected plain INSERT into Yoneda documents");
    if (!op.column_index_map.empty())
        child = planner.ResolveDefaultsProjection(op, *child);
    return planner.Make<Modify>(*this, op, *child, 0);
}
PhysicalOperator &Store::PlanUpdate(ClientContext &, PhysicalPlanGenerator &planner, LogicalUpdate &op,
                                    PhysicalOperator &child) {
    if (!dynamic_cast<Documents *>(&op.table) || op.return_chunk || op.columns.size() != 1 ||
        op.columns[0].index != 1 || op.expressions[0]->GetExpressionClass() != ExpressionClass::BOUND_REF)
        throw BinderException("Only UPDATE documents SET body = expression is supported");
    return planner.Make<Modify>(*this, op, child, child.types.size() - 1);
}
PhysicalOperator &Store::PlanDelete(ClientContext &, PhysicalPlanGenerator &planner, LogicalDelete &op,
                                    PhysicalOperator &child) {
    if (!dynamic_cast<Documents *>(&op.table) || op.return_chunk)
        throw BinderException("Expected plain DELETE from Yoneda documents");
    return planner.Make<Modify>(*this, op, child, op.expressions[0]->Cast<BoundReferenceExpression>().index);
}

struct Views : DefaultGenerator {
    SchemaCatalogEntry &schema;
    string dbname;
    Views(Catalog &cat, SchemaCatalogEntry &schema, string name)
        : DefaultGenerator(cat), schema(schema), dbname(std::move(name)) {}
    vector<string> GetDefaultEntries() override { return {"documents", "aliases"}; }
    unique_ptr<CatalogEntry> CreateDefaultEntry(ClientContext &ctx, const string &name) override {
        auto entry = StringUtil::Lower(name);
        if (entry != "documents" && entry != "aliases")
            return nullptr;
        if (entry == "documents" && !static_cast<Store &>(catalog).pinned) {
            CreateTableInfo table(schema, entry);
            table.columns.AddColumn(ColumnDefinition("id", LogicalType::UINTEGER));
            table.columns.AddColumn(ColumnDefinition("body", LogicalType::VARCHAR));
            table.columns.Finalize();
            auto docs = make_uniq<Documents>(catalog, schema, table);
            docs->internal = true;
            return docs;
        }
        auto view = make_uniq<CreateViewInfo>();
        view->schema = DEFAULT_SCHEMA;
        view->view_name = entry;
        view->sql = "SELECT * FROM yoneda_" + entry + "(" + Value(dbname).ToSQLString() + ")";
        auto info = CreateViewInfo::FromSelect(ctx, std::move(view));
        return make_uniq_base<CatalogEntry, ViewCatalogEntry>(catalog, schema, *info);
    }
};

static unique_ptr<Catalog> attach(optional_ptr<StorageExtensionInfo>, ClientContext &ctx,
                                  AttachedDatabase &db, const string &name, AttachInfo &info,
                                  AttachOptions &options) {
    check_access(ctx);
    auto catalog = make_uniq<Store>(db, info.path, options.access_mode == AccessMode::READ_ONLY);
    // AttachedDatabase has already marked the attachment read-only. Its private
    // in-memory catalog needs a writable memory manager to instantiate views.
    info.path = ":memory:";
    options.access_mode = AccessMode::READ_WRITE;
    catalog->Initialize(false);
    auto tx = CatalogTransaction::GetSystemTransaction(db.GetDatabase());
    auto &schema = catalog->GetSchema(tx, DEFAULT_SCHEMA).Cast<DuckSchemaEntry>();
    schema.GetCatalogSet(CatalogType::VIEW_ENTRY)
        .SetDefaultGenerator(make_uniq<Views>(*catalog, schema, name));
    return catalog;
}

struct CopyState : GlobalFunctionData {
    Writer writer;
    explicit CopyState(const string &path) : writer(path) {}
};

static CopyFunction copy_format() {
    CopyFunction copy("yoneda");
    copy.copy_to_bind = [](ClientContext &ctx, CopyFunctionBindInput &input, const vector<string> &,
                           const vector<LogicalType> &types) -> unique_ptr<FunctionData> {
        check_access(ctx);
        if (types.size() != 1 || types[0] != LogicalType::VARCHAR)
            throw BinderException("COPY Yoneda expects one VARCHAR body column");
        if (!input.info.options.empty())
            throw BinderException("COPY Yoneda accepts only FORMAT yoneda");
        return make_uniq<TableFunctionData>();
    };
    copy.copy_to_initialize_global = [](ClientContext &ctx, FunctionData &,
                                        const string &path) -> unique_ptr<GlobalFunctionData> {
        check_access(ctx);
        if (!fs::create_directory(path) && !fs::exists(fs::path(path) / "CURRENT") &&
            !fs::exists(fs::path(path) / "WRITER") && !fs::is_empty(path))
            throw IOException("Expected a new directory or existing Yoneda index");
        return make_uniq<CopyState>(path);
    };
    copy.copy_to_initialize_local = [](ExecutionContext &, FunctionData &) {
        return make_uniq<LocalFunctionData>();
    };
    copy.copy_to_sink = [](ExecutionContext &, FunctionData &, GlobalFunctionData &state, LocalFunctionData &,
                           DataChunk &input) {
        auto &writer = state.Cast<CopyState>().writer;
        for (idx_t i = 0; i < input.size(); ++i) {
            auto body = input.GetValue(0, i);
            if (body.IsNull())
                throw InvalidInputException("Yoneda bodies cannot be NULL");
            auto &text = StringValue::Get(body);
            writer.add(text, words(text));
        }
    };
    copy.copy_to_finalize = [](ClientContext &, FunctionData &, GlobalFunctionData &state) {
        state.Cast<CopyState>().writer.finish();
    };
    copy.execution_mode = [](bool, bool) { return CopyFunctionExecutionMode::REGULAR_COPY_TO_FILE; };
    return copy;
}

extern "C" DUCKDB_CPP_EXTENSION_ENTRY(yoneda, loader) {
    auto storage = make_uniq<StorageExtension>();
    storage->attach = attach;
    storage->create_transaction_manager = [](optional_ptr<StorageExtensionInfo>, AttachedDatabase &db,
                                             Catalog &) -> unique_ptr<TransactionManager> {
        return make_uniq<Transactions>(db);
    };
    DBConfig::GetConfig(loader.GetDatabaseInstance()).storage_extensions["yoneda"] = std::move(storage);
    loader.RegisterFunction(copy_format());
    loader.RegisterFunction(
        ScalarFunction("yoneda_match", {LogicalType::VARCHAR, LogicalType::UINTEGER, LogicalType::VARCHAR},
                       LogicalType::BOOLEAN, match, bind_match));
    loader.RegisterFunction(TableFunction("yoneda_aliases", {LogicalType::VARCHAR}, scan, bind_scan, init));
    TableFunction docs("yoneda_documents", {LogicalType::VARCHAR}, scan, bind_scan, init);
    docs.projection_pushdown = true;
    docs.pushdown_complex_filter = push_match;
    docs.to_string = [](TableFunctionToStringInput &input) {
        InsertionOrderPreservingMap<string> fields;
        if (input.bind_data && input.bind_data->Cast<Binding>().search)
            fields["Yoneda bitmap"] = input.bind_data->Cast<Binding>().query;
        return fields;
    };
    loader.RegisterFunction(docs);
    TableFunction search("yoneda_search", {LogicalType::VARCHAR, LogicalType::VARCHAR}, scan, bind_scan,
                         init);
    search.projection_pushdown = true;
    search.named_parameters["expand"] = LogicalType::BOOLEAN;
    loader.RegisterFunction(search);
    search.name = "yoneda_rank";
    search.named_parameters["k"] = LogicalType::UINTEGER;
    search.named_parameters["rm3"] = LogicalType::BOOLEAN;
    loader.RegisterFunction(search);
    search.name = "yoneda_votes";
    search.named_parameters.erase("rm3");
    search.named_parameters.erase("expand");
    loader.RegisterFunction(search);
}
} // namespace yoneda
