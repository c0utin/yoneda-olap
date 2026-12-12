// Transactional INSERT, UPDATE and DELETE on a writable Yoneda attachment,
// driven through real DuckDB sessions. Each DuckDB instance stands in for a
// separate process: they share only the index directory and its flocks.
#include "duckdb.hpp"
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <atomic>
#include <set>
#include <sstream>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>

namespace fs = std::filesystem;
using duckdb::Connection;
using duckdb::DuckDB;
using std::string;

static string dir;
static int failures = 0;

static std::unique_ptr<DuckDB> open_db(bool attach = true) {
    duckdb::DBConfig config;
    config.options.allow_unsigned_extensions = true;
    auto db = std::make_unique<DuckDB>(nullptr, &config);
    Connection con(*db);
    auto r = con.Query("LOAD './build/yoneda.duckdb_extension'" +
                       (attach ? "; ATTACH '" + dir + "' AS y (TYPE yoneda)" : string()));
    if (r->HasError()) {
        std::cerr << r->GetError() << '\n';
        std::exit(1);
    }
    return db;
}

// Runs SQL and returns the first column of every row joined by commas, or "ERROR: ...".
static string q(Connection &c, const string &sql) {
    auto r = c.Query(sql);
    if (r->HasError())
        return "ERROR: " + r->GetError();
    string out;
    for (duckdb::idx_t i = 0; i < r->RowCount(); ++i)
        out += (i ? "," : "") + r->GetValue(0, i).ToString();
    return out;
}

static void expect(const string &what, const string &actual, const string &expected) {
    if (actual != expected) {
        std::cerr << "FAIL " << what << "\n  expected: " << expected << "\n  actual:   " << actual << '\n';
        ++failures;
    }
}

static void expect_error(const string &what, const string &actual, const string &needle) {
    if (actual.rfind("ERROR: ", 0) != 0 || actual.find(needle) == string::npos) {
        std::cerr << "FAIL " << what << "\n  expected an error containing: " << needle
                  << "\n  actual: " << actual << '\n';
        ++failures;
    }
}

static string current() {
    std::ifstream in(dir + "/CURRENT");
    return string(std::istreambuf_iterator<char>(in), {});
}

static std::set<string> parts() {
    std::set<string> names;
    for (auto &e : fs::directory_iterator(dir))
        if (e.path().filename().string().rfind("part-", 0) == 0)
            names.insert(e.path().filename());
    return names;
}

static const string ids = "SELECT list(id ORDER BY id) FROM y.documents";

int main(int argc, char **argv) {
    if (argc != 2) {
        std::cerr << "usage: transactions EMPTY_DIR\n";
        return 2;
    }
    dir = fs::absolute(argv[1]) / "db";
    {
        // Two segments so that segment-local rewrites are observable.
        auto db = open_db(false);
        Connection c(*db);
        q(c, "COPY (VALUES ('phone refund'),('desktop store'),('phone store')) TO '" + dir +
                 "' (FORMAT yoneda)");
        q(c, "COPY (VALUES ('refund pending'),('invoice paid')) TO '" + dir + "' (FORMAT yoneda)");
    }
    auto a = open_db(), b = open_db();
    Connection c1(*a), c2(*b), c3(*a);
    expect("initial ids", q(c1, ids), "[1, 2, 3, 4, 5]");

    // Read-your-writes inside a transaction; invisible to other sessions until commit.
    q(c1, "BEGIN");
    expect("insert count", q(c1, "INSERT INTO y.documents(body) VALUES ('phone invoice'),('roof leak')"),
           "2");
    expect("own insert visible", q(c1, ids), "[1, 2, 3, 4, 5, 6, 7]");
    expect("own insert searchable", q(c1, "SELECT list(id ORDER BY id) FROM yoneda_search('y','invoice')"),
           "[5, 6]");
    expect("other instance isolated", q(c2, ids), "[1, 2, 3, 4, 5]");
    expect("same instance isolated", q(c3, ids), "[1, 2, 3, 4, 5]");
    // Several statements in one transaction compose: rewrite the staged segment again.
    expect("update own insert", q(c1, "UPDATE y.documents SET body = 'roof repaired' WHERE id = 7"), "1");
    expect("delete committed row", q(c1, "DELETE FROM y.documents WHERE yoneda_match('y', id, 'pending')"),
           "1");
    expect("composed view", q(c1, "SELECT list(body ORDER BY id) FROM y.documents WHERE id >= 4"),
           "[invoice paid, phone invoice, roof repaired]");
    auto before_commit = current();
    q(c1, "COMMIT");
    expect("commit changed manifest", std::to_string(current() != before_commit), "1");
    expect("committed ids", q(c2, ids), "[1, 2, 3, 5, 6, 7]");
    expect("committed update", q(c3, "SELECT body FROM y.documents WHERE id = 7"), "roof repaired");
    expect("deleted row not searchable", q(c2, "SELECT count(*) FROM yoneda_search('y','pending')"), "0");
    expect("negation skips deleted",
           q(c2, "SELECT list(id ORDER BY id) FROM yoneda_search('y','-phone',expand=false)"), "[2, 5, 7]");

    // Rollback leaves the manifest and the directory exactly as they were.
    auto manifest = current();
    auto names = parts();
    q(c1, "BEGIN");
    q(c1, "UPDATE y.documents SET body = 'gone' WHERE id <= 3");
    q(c1, "INSERT INTO y.documents(body) VALUES ('never')");
    expect("staged before rollback", q(c1, "SELECT count(*) FROM y.documents WHERE body = 'gone'"), "3");
    q(c1, "ROLLBACK");
    expect("rollback manifest", current(), manifest);
    expect("rollback removed staged parts", std::to_string(parts() == names), "1");
    expect("rollback data", q(c1, "SELECT count(*) FROM y.documents WHERE body IN ('gone','never')"), "0");

    // A failing statement in autocommit publishes nothing.
    expect_error("NULL body", q(c1, "INSERT INTO y.documents(body) VALUES ('ok'),(NULL)"), "cannot be NULL");
    expect("failed statement manifest", current(), manifest);
    expect_error("explicit id gap", q(c1, "INSERT INTO y.documents VALUES (99, 'x')"), "sequential");

    // Snapshot isolation: a reader keeps its snapshot across another session's commit.
    q(c2, "BEGIN");
    expect("reader snapshot", q(c2, "SELECT count(*) FROM y.documents"), "6");
    q(c1, "INSERT INTO y.documents(body) VALUES ('late arrival')");
    expect("reader still on snapshot", q(c2, "SELECT count(*) FROM y.documents"), "6");
    q(c2, "COMMIT");
    expect("reader sees commit after", q(c2, "SELECT max(id) FROM y.documents"), "8");

    // Only the segment holding the updated ID is rewritten.
    auto lines = [](const string &m) {
        std::vector<string> out;
        std::istringstream in(m);
        for (string s; in >> s;)
            out.push_back(s);
        return out;
    };
    auto old_segments = lines(current());
    q(c1, "UPDATE y.documents SET body = 'phone refund approved' WHERE id = 1");
    auto new_segments = lines(current());
    expect("segment count kept", std::to_string(new_segments.size()), std::to_string(old_segments.size()));
    int unchanged = 0;
    for (size_t i = 2; i < new_segments.size(); ++i)
        unchanged += new_segments[i] == old_segments[i];
    expect("untouched segments reused", std::to_string(unchanged), std::to_string(old_segments.size() - 3));

    // First committer wins; the loser's changes are discarded.
    q(c1, "BEGIN");
    q(c2, "BEGIN");
    q(c1, "UPDATE y.documents SET body = 'one' WHERE id = 2");
    q(c2, "UPDATE y.documents SET body = 'two' WHERE id = 3");
    expect("first commit", q(c1, "COMMIT"), "");
    expect_error("second commit conflicts", q(c2, "COMMIT"), "write conflict");
    expect("loser discarded", q(c3, "SELECT list(body ORDER BY id) FROM y.documents WHERE id IN (2,3)"),
           "[one, phone store]");

    // A writer that dies after staging leaves the manifest intact; the next commit collects its files.
    manifest = current();
    names = parts();
    pid_t pid = fork();
    if (pid == 0) {
        auto db = open_db();
        Connection c(*db);
        c.Query("BEGIN");
        c.Query("INSERT INTO y.documents(body) VALUES ('crashed')");
        _exit(fs::exists(dir) ? 0 : 1); // skip destructors, as a crash would
    }
    int status;
    waitpid(pid, &status, 0);
    expect("crash child ran", std::to_string(WIFEXITED(status) && !WEXITSTATUS(status)), "1");
    expect("crash left manifest", current(), manifest);
    expect("crash left orphan", std::to_string(parts().size() > names.size()), "1");
    {
        auto fresh = open_db();
        Connection c(*fresh);
        expect("crash data invisible", q(c, "SELECT count(*) FROM y.documents WHERE body='crashed'"), "0");
        q(c, "INSERT INTO y.documents(body) VALUES ('after crash')");
    }
    auto live = lines(current());
    expect("orphans collected", std::to_string(parts().size()), std::to_string(live.size() - 1));

    // Concurrent autocommit inserters from two instances: retry on conflict, no lost or duplicate IDs.
    const int threads = 4, each = 15;
    std::vector<std::thread> pool;
    std::atomic<int> conflicts{0};
    for (int t = 0; t < threads; ++t)
        pool.emplace_back([&, t] {
            Connection c(t % 2 ? *a : *b);
            for (int i = 0; i < each; ++i)
                for (;;) {
                    auto r =
                        q(c, "INSERT INTO y.documents(body) VALUES ('worker" + std::to_string(t) + " item')");
                    if (r == "1")
                        break;
                    if (r.find("write conflict") == string::npos) {
                        std::cerr << "FAIL concurrent insert: " << r << '\n';
                        ++failures;
                        return;
                    }
                    ++conflicts;
                }
        });
    for (auto &t : pool)
        t.join();
    expect("concurrent rows", q(c3, "SELECT count(*) FROM yoneda_search('y','item')"),
           std::to_string(threads * each));
    expect("ids dense after max",
           q(c3, "SELECT count(DISTINCT id) = max(id) - 9 FROM y.documents WHERE id > 9"), "true");

    // IDs are never reused after deleting the last row.
    auto top = q(c1, "SELECT max(id) FROM y.documents");
    q(c1, "DELETE FROM y.documents WHERE id = " + top);
    q(c1, "INSERT INTO y.documents(body) VALUES ('fresh')");
    expect("id not reused", q(c1, "SELECT id FROM y.documents WHERE body='fresh'"),
           std::to_string(std::stoi(top) + 1));

    expect_error("schema is fixed", q(c1, "CREATE TABLE y.extra(i INT)"), "");

    // BM25 counts only live documents. After deleting 'c d': N=2, df=1, avgdl=3/2,
    // so for 'a b' (dl=2, tf=1) score = ln(1 + 1.5/1.5) * 2.2 / (1 + 1.2 * (0.25 + 0.75 * 2 / 1.5)).
    dir = fs::absolute(argv[1]) / "bm25";
    {
        auto db = open_db(false);
        Connection c(*db);
        q(c, "COPY (VALUES ('a b'),('a'),('c d')) TO '" + dir + "' (FORMAT yoneda)");
    }
    auto db3 = open_db();
    Connection c4(*db3);
    q(c4, "DELETE FROM y.documents WHERE id = 3");
    expect("bm25 over live documents",
           q(c4, "SELECT abs(score - ln(2) * 2.2 / 2.5) < 1e-12 FROM yoneda_rank('y','b',expand=false)"),
           "true");
    std::cerr << "conflicts retried: " << conflicts << '\n';
    if (failures)
        return 1;
    std::cout << "Yoneda transaction checks passed\n";
}
