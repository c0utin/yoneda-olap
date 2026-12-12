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
#include <sstream>

namespace yoneda {
using namespace duckdb;

static void check_access(ClientContext &ctx) {
    if (!DBConfig::GetConfig(ctx).options.enable_external_access)
        throw PermissionException("Yoneda requires external file access");
}

struct Store : DuckCatalog {
    shared_ptr<Snapshot> index;
    Store(AttachedDatabase &db, const string &path)
        : DuckCatalog(db), index(make_shared_ptr<Snapshot>(path)) {}
    string GetCatalogType() override { return "yoneda"; }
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
    return store->index;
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

// Follow DuckDB's OpenFileStorageExtension: only view definitions live in memory.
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
    if (options.access_mode != AccessMode::READ_ONLY)
        throw BinderException("Use (TYPE yoneda, READ_ONLY)");
    check_access(ctx);
    auto catalog = make_uniq<Store>(db, info.path);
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
        return make_uniq<DuckTransactionManager>(db);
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
