#pragma once
#include <iosfwd>
#include <string>
#include <vector>

namespace yoneda {
struct Relation {
    std::string term, role, neighbor;
};

// Implemented by the optional native plugin. Use the same C++ ABI as the learner.
struct DependencyParser {
    virtual ~DependencyParser() = default;
    virtual std::vector<Relation> parse(const std::string &text, std::ostream &conllu) = 0;
};
} // namespace yoneda

extern "C" yoneda::DependencyParser *yoneda_parser_v1(const char *model);
