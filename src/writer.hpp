#pragma once
#include "io.hpp"
#include <roaring/roaring.hh>
#include <map>

void learn(const fs::path &, const std::string &);

namespace yoneda {
class Writer {
    struct Term {
        Roaring ids;
        std::vector<uint32_t> counts;
    };
    fs::path dir;
    Lock writer_lock;
    Stage stage;
    std::vector<std::string> segments;
    const bool compacting;
    uint64_t last = 0, end = 0, rows = 0;
    std::map<std::string, Term> terms;
    std::ofstream docs, offsets, lengths;

  public:
    explicit Writer(const fs::path &dir, bool compact = false);
    void add(const std::string &body, const std::vector<std::string> &tokens);
    void finish();
};
void refresh(const fs::path &dir, const std::string &examples);
void compact(const fs::path &dir);
} // namespace yoneda
