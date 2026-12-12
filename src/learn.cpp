#include "io.hpp"
#include "cohomology.hpp"
#include "dependency.hpp"
#include <cstdlib>
#include <dlfcn.h>
#include <memory>
#include <roaring/roaring.hh>
#include <algorithm>
#include <array>
#include <filesystem>
#include <fstream>
#include <map>
#include <set>
#include <string_view>
#include <unordered_map>

using namespace std;

namespace {
constexpr size_t max_class = 8, max_fillers = 35;
using Pair = pair<string, string>;
struct Term {
    Roaring frames, rows;
    vector<pair<uint32_t, uint32_t>> occurrences; // frame, line
    string surface;
};
struct Frame {
    const Pair *context;
    vector<const string *> fillers;
};
struct Score {
    uint64_t common, total;
};

bool opposite(string_view a, string_view b) {
    if (a.size() > b.size())
        swap(a, b);
    for (string_view p : {"un", "in", "im", "il", "ir", "non", "dis", "anti", "de"})
        if (b.substr(0, p.size()) == p && b.substr(p.size()) == a)
            return true;
    for (string_view p : {"hypo", "over"}) {
        auto q = p == "hypo" ? "hyper" : "under";
        if (a.size() > 4 && a.substr(0, 4) == p && b.substr(0, 5) == q && a.substr(4) == b.substr(5))
            return true;
    }
    return a.size() > 3 && b.size() == a.size() + 1 && a.substr(a.size() - 3) == "ful" &&
           b.substr(b.size() - 4) == "less" && a.substr(0, a.size() - 3) == b.substr(0, b.size() - 4);
}

// Match initials in either direction: coronary heart disease (CHD) or CHD (coronary heart disease).
void definitions(const string &text, set<vector<string>> &phrases) {
    size_t start = 0, open;
    while ((open = text.find('(', start)) != string::npos) {
        auto close = text.find(')', open + 1);
        if (close == string::npos)
            break;
        auto before = yoneda::words(text.substr(start, open - start));
        auto inside = yoneda::words(text.substr(open + 1, close - open - 1));
        start = close + 1;
        if (before.empty() || inside.empty())
            continue;
        bool reverse = inside.size() > 1;
        const auto &short_form = reverse ? before.back() : inside.front();
        const auto &long_form = reverse ? inside : before;
        auto n = short_form.size();
        if (n < 2 || n > 12 || n > long_form.size() || (reverse && n != long_form.size()))
            continue;
        auto first = long_form.end() - n;
        if (!equal(short_form.begin(), short_form.end(), first,
                   [](char c, const string &word) { return c >= 'a' && c <= 'z' && c == word.front(); }))
            continue;
        vector<string> phrase{short_form};
        phrase.insert(phrase.end(), first, long_form.end());
        phrases.insert(move(phrase));
    }
}

void split(map<string, Term> &terms, const vector<Frame> &frames, ostream &out, ostream &audit) {
    for (auto &[word, term] : terms) {
        if (term.frames.cardinality() < 4 || word != term.surface)
            continue;
        vector<uint32_t> ids(term.frames.cardinality());
        term.frames.toUint32Array(ids.data());
        yoneda::FrameSheaf graph(ids.size());
        unordered_map<string_view, size_t> cues, alternatives;
        for (size_t i = 0; i < ids.size(); ++i) {
            auto &f = frames[ids[i]];
            auto link = [&](const string &key, bool alternative) {
                auto &seen = alternative ? alternatives : cues;
                if (key != word && key.front() != ':')
                    graph.link(i, seen.emplace(key, i).first->second, alternative);
            };
            link(f.context->first, false);
            if (f.context->second != f.context->first)
                link(f.context->second, false);
            for (auto other : f.fillers)
                link(*other, true);
        }
        auto [h0, h1, relative, obstruction, parts] = graph.partition(ids);
        audit << word << ' ' << h0 << ' ' << h1 << ' ' << relative << ' ' << obstruction << '\n';
        if (parts.size() < 2)
            continue;
        // A bridge cue cannot select either sense unambiguously.
        map<size_t, set<string>> contexts;
        unordered_map<string, size_t> frequency;
        for (auto &[part, group] : parts) {
            for (auto id : group) {
                auto &pair = *frames[id].context;
                for (auto cue : {&pair.first, &pair.second})
                    if (*cue != word && cue->front() != ':' && contexts[part].insert(*cue).second)
                        ++frequency[*cue];
            }
        }
        unordered_map<uint32_t, Term *> by_frame;
        size_t number = 0;
        for (auto &part : parts) {
            string token;
            do {
                token = word + "_sense_" + to_string(++number);
            } while (terms.count(token));
            auto &sense = terms[token];
            sense.surface = word;
            for (auto id : part.second) {
                sense.frames.add(id);
                by_frame[id] = &sense;
            }
            out << word << ' ' << token;
            for (auto &cue : contexts[part.first])
                if (frequency[cue] == 1)
                    out << ' ' << cue;
            out << '\n';
        }
        for (auto [id, line] : term.occurrences)
            if (auto it = by_frame.find(id); it != by_frame.end())
                it->second->rows.add(line);
        term.frames = Roaring(); // never merge the unsplit surface
    }
}

// Independent deterministic permutations of 32-bit frame IDs (odd multipliers).
static array<uint32_t, 64> signature(const Roaring &frames) {
    array<uint32_t, 64> sig;
    sig.fill(UINT32_MAX);
    uint64_t seed = 41;
    for (auto &v : sig) {
        seed = seed * 6364136223846793005ULL + 1;
        uint32_t a = (seed >> 32) | 1, b = seed;
        for (uint32_t frame : frames)
            v = min(v, a * frame + b);
    }
    return sig;
}

} // namespace

void learn(const fs::path &dir, const string &examples) {
    map<string, Term> terms;
    map<Pair, uint32_t> ids;
    vector<Frame> frames;
    set<Pair> opposed;
    set<vector<string>> phrases;
    auto close_plugin = [](void *handle) { dlclose(handle); };
    unique_ptr<void, decltype(close_plugin)> plugin(nullptr, close_plugin);
    unique_ptr<yoneda::DependencyParser> parser;
    ofstream conllu;
    if (const char *path = getenv("YONEDA_UDPIPE")) {
        fs::path base(path);
        if (!base.is_absolute())
            throw runtime_error("YONEDA_UDPIPE must name an absolute, trusted plugin directory");
        plugin.reset(dlopen((base / "dependency.so").c_str(), RTLD_NOW | RTLD_LOCAL));
        if (!plugin)
            throw runtime_error(dlerror());
        auto load = reinterpret_cast<decltype(&yoneda_parser_v1)>(dlsym(plugin.get(), "yoneda_parser_v1"));
        if (!load)
            throw runtime_error("Invalid UDPipe plugin");
        parser.reset(load((base / "ewt.udpipe").c_str()));
        conllu = output(dir / "dependencies.conllu");
    }
    lines(examples, [&](uint32_t id, const string &text, const auto &w) {
        definitions(text, phrases);
        for (auto &word : w)
            terms[word].rows.add(id);
        auto observe = [&](const string &token, Pair context) {
            if (frames.size() >= UINT32_MAX)
                throw runtime_error("Too many context frames");
            auto [frame, fresh] = ids.emplace(move(context), frames.size());
            if (fresh)
                frames.push_back({&frame->first, {}});
            auto &[word, t] = *terms.try_emplace(token).first;
            t.rows.add(id);
            auto &fillers = frames[frame->second].fillers;
            if (t.frames.addChecked(frame->second) && fillers.size() <= max_fillers)
                fillers.push_back(&word);
            t.occurrences.emplace_back(frame->second, id);
        };
        if (parser)
            for (auto &arc : parser->parse(text, conllu))
                observe(arc.term, {move(arc.role), move(arc.neighbor)});
        for (size_t i = 1; i + 1 < w.size(); ++i) {
            if (w[i] == "vs" || w[i] == "versus") {
                opposed.insert(minmax(w[i - 1], w[i + 1]));
                continue;
            }
            if (i + 2 < w.size() && (w[i] == "and" || w[i] == "but") && w[i + 1] == "not")
                opposed.insert(minmax(w[i - 1], w[i + 2]));
            if (i >= 2 && w[i - 2] == "between" && w[i] == "and")
                opposed.insert(minmax(w[i - 1], w[i + 1]));
            if (!parser)
                observe(w[i], {w[i - 1], w[i + 1]});
        }
    });
    if (parser)
        conllu.close();

    // The writer publishes the entire model directory only after learn returns.
    auto appositions = output(dir / "appositions");
    for (auto &phrase : phrases) {
        appositions << phrase.front();
        for (size_t i = 1; i < phrase.size(); ++i)
            appositions << ' ' << phrase[i];
        appositions << '\n';
    }
    appositions.close();
    for (auto &[word, t] : terms) {
        t.surface = word;
        for (auto [frame, row] : t.occurrences)
            if (frames[frame].fillers.size() > max_fillers)
                t.frames.remove(frame);
    }
    auto senses = output(dir / "senses");
    auto audit = output(dir / "cohomology");
    split(terms, frames, senses, audit);
    audit.close();
    senses.close();

    array<unordered_map<uint64_t, vector<string>>, 32> bands;
    map<Pair, Score> accepted;
    for (auto &[word, t] : terms) {
        // Singleton frames cannot generate candidates, but still count as
        // disagreements in the exact Jaccard denominator.
        Roaring specific;
        for (auto id : t.frames)
            if (frames[id].fillers.size() >= 2)
                specific.add(id);
        if (specific.cardinality() < 2)
            continue;
        auto sig = signature(specific);
        set<string> candidates;
        for (size_t i = 0; i < bands.size(); ++i) {
            auto &bucket = bands[i][(uint64_t(sig[2 * i]) << 32) | sig[2 * i + 1]];
            candidates.insert(bucket.begin(), bucket.end());
            bucket.push_back(word);
        }
        for (auto &other : candidates) {
            auto &u = terms.at(other);
            auto common = t.frames.and_cardinality(u.frames);
            auto total = t.frames.cardinality() + u.frames.cardinality() - common;
            if (common < 2 || 100 * common < 60 * total || t.surface == u.surface ||
                opposed.count(minmax(t.surface, u.surface)) || opposite(t.surface, u.surface))
                continue;
            if (100 * t.rows.and_cardinality(u.rows) >= 12 * min(t.rows.cardinality(), u.rows.cardinality()))
                continue;
            accepted[{other, word}] = {common, total};
        }
    }

    vector<Pair> edges;
    for (auto &edge : accepted)
        edges.push_back(edge.first);
    stable_sort(edges.begin(), edges.end(), [&](const Pair &a, const Pair &b) {
        auto x = accepted.at(a), y = accepted.at(b);
        return x.common * y.total > y.common * x.total;
    });
    // Small-to-large union. Every cross-pair needs its own verified edge.
    map<string, string> root;
    map<string, vector<string>> members;
    for (auto &[a, b] : edges) {
        for (auto &w : {a, b})
            if (!root.count(w)) {
                root[w] = w;
                members[w] = {w};
            }
        auto x = root[a], y = root[b];
        if (x == y || members[x].size() + members[y].size() > max_class)
            continue;
        if (members[x].size() < members[y].size())
            swap(x, y);
        bool ok = true;
        for (auto &p : members[x])
            for (auto &q : members[y])
                if (!accepted.count(minmax(p, q)))
                    ok = false;
        if (!ok)
            continue;
        for (auto &w : members[y]) {
            root[w] = x;
            members[x].push_back(w);
        }
        members.erase(y);
    }
    auto out = output(dir / "aliases");
    for (auto &[pair, score] : accepted)
        if (root[pair.first] == root[pair.second])
            out << pair.first << ' ' << pair.second << ' ' << score.common << ' ' << score.total << '\n';
    out.close();
}
