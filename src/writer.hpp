#pragma once
#include "io.hpp"
#include <roaring/roaring.hh>
#include <map>

void learn(const fs::path &, const std::string &);

namespace yoneda {
class Writer;
// Unpublished segment directories of one transaction, by name.
using Staged = std::map<std::string, std::unique_ptr<Writer>>;

class Writer {
    struct Term {
        Roaring ids;
        std::vector<uint32_t> counts;
    };
    fs::path dir;
    std::optional<Lock> writer_lock;
    Stage stage;
    const bool compacting;
    uint64_t last = 0, end = 0, rows = 0;
    std::map<std::string, Term> terms;
    Roaring deleted;
    std::ofstream docs, offsets, lengths;

  public:
    explicit Writer(const fs::path &dir, bool compact = false);
    // Stages a segment whose first document gets ID first + 1, without the writer lock.
    Writer(const fs::path &dir, uint64_t first);
    void erase_slot();
    std::string seal();
    void add(const std::string &body, const std::vector<std::string> &tokens);
    void finish();
    friend void commit(const fs::path &dir, const Manifest &base, const Manifest &next, Staged &staged);
};
// Publishes next only if CURRENT still equals base, so the first committer wins.
void commit(const fs::path &dir, const Manifest &base, const Manifest &next, Staged &staged);
void refresh(const fs::path &dir, const std::string &examples);
void compact(const fs::path &dir);
} // namespace yoneda
