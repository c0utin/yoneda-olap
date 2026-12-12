#pragma once
#include "io.hpp"
#include <roaring/roaring.hh>
#include <unordered_map>
#include <memory>

namespace yoneda {
struct Edge {
    std::string a, b;
    uint32_t common, total;
};
struct Hit {
    uint32_t id;
    double score;
};
class Snapshot {
    struct Segment;
    struct Sense {
        std::string surface;
        std::vector<std::string> cues;
    };
    struct Posting {
        Roaring ids;
        std::vector<uint32_t> tf;
    };
    struct Alternative {
        Posting posting;
        unsigned weight;
    };
    using Terms = std::vector<std::string>;
    std::vector<std::unique_ptr<Segment>> segments;
    std::unordered_map<std::string, Terms> aliases, senses;
    std::unordered_map<std::string, Sense> definitions;
    std::unordered_map<std::string, std::vector<Terms>> phrases;
    std::unordered_map<std::string, std::vector<Terms>> reverse_phrases;
    Posting lookup(const std::string &term, bool ranked = false) const;
    std::vector<Alternative> alternatives(const Terms &tokens, size_t pos, bool expand, bool ranked) const;

  public:
    uint64_t count = 0;
    Manifest manifest;
    Roaring deleted;
    std::vector<uint64_t> ends; // last ID of each segment, in manifest order
    std::vector<Edge> edges;
    explicit Snapshot(const fs::path &dir, const Manifest *replacement = nullptr);
    ~Snapshot();
    std::string document(uint32_t id) const;
    Roaring search(const std::string &query, bool expand) const;
    std::vector<Hit> rank(const std::string &query, bool expand, size_t k, bool rm3) const;
    std::vector<Hit> votes(const std::string &query, size_t k) const;
};
} // namespace yoneda
