#include "query.hpp"
#include <algorithm>
#include <cmath>
#include <numeric>
#include <set>
#include <sstream>
#include <mutex>

namespace yoneda {
using namespace std;
namespace {
class File {
    int fd;

  public:
    uint64_t size;
    explicit File(const fs::path &path) : fd(-1), size(fs::file_size(path)) {
        fd = open(path.c_str(), O_RDONLY | O_CLOEXEC);
        if (fd < 0)
            throw system_error(errno, generic_category(), path.string());
    }
    File(const File &) = delete;
    ~File() { close(fd); }
    void read(uint64_t offset, void *data, size_t n) const {
        if (offset > size || n > size - offset)
            throw runtime_error("Invalid index range");
        while (n) {
            auto got = pread(fd, data, n, offset);
            if (got < 0 && errno == EINTR)
                continue;
            if (got <= 0)
                throw runtime_error("Incomplete index read");
            data = static_cast<char *>(data) + got;
            offset += got;
            n -= got;
        }
    }
    string bytes(uint64_t offset, size_t n) const {
        string result(n, '\0');
        read(offset, result.data(), n);
        return result;
    }
};

template <class F> void metadata(const fs::path &path, F parse) {
    ifstream in(path);
    string line;
    while (getline(in, line)) {
        istringstream row(line);
        parse(row);
    }
    if (in.bad() || !in.eof())
        throw runtime_error("Cannot read " + path.string());
}
} // namespace

struct Snapshot::Segment {
    struct Span {
        uint64_t start, size, counts;
    };
    File docs, offsets, postings, lengths;
    unordered_map<string, Span> lexicon;
    uint64_t base, end;
    mutable once_flag loaded;
    mutable vector<uint32_t> lens;
    mutable uint64_t tokens = 0;
    Segment(const fs::path &dir, uint64_t base)
        : docs(dir / "documents"), offsets(dir / "offsets"), postings(dir / "postings"),
          lengths(dir / "lengths"), base(base), end(base + lengths.size / 4) {
        if (lengths.size % 4 || end == base || end > UINT32_MAX || offsets.size != 2 * lengths.size + 8)
            throw runtime_error("Invalid segment dimensions");
        metadata(dir / "lexicon", [&](auto &in) {
            string word;
            Span s;
            if (!(in >> word >> s.start >> s.size >> s.counts) || !s.size || s.start > postings.size ||
                s.size > postings.size - s.start || s.counts > (postings.size - s.start - s.size) / 4 ||
                s.counts > end - base)
                throw runtime_error("Invalid posting span");
            lexicon.emplace(word, s);
        });
    }
    void load_lengths() const {
        call_once(loaded, [&] {
            lens.resize(end - base);
            lengths.read(0, lens.data(), lengths.size);
            tokens = accumulate(lens.begin(), lens.end(), uint64_t(0));
        });
    }
};

Snapshot::~Snapshot() = default;
Snapshot::Snapshot(const fs::path &dir, const Manifest *replacement) {
    Lock lock(dir, LOCK_SH);
    manifest = Manifest::read(dir);
    if (replacement) {
        // A concurrent commit may have collected a segment this transaction still names.
        if (replacement->model != manifest.model ||
            any_of(replacement->segments.begin(), replacement->segments.end(),
                   [&](auto &s) { return !fs::is_directory(dir / s); }))
            throw runtime_error("Yoneda write conflict: retry transaction");
        manifest = *replacement;
    }
    for (auto &name : manifest.segments) {
        segments.push_back(make_unique<Segment>(dir / name, count));
        auto removed = tombstones(dir / name);
        if (!removed.isEmpty() && (removed.minimum() <= count || removed.maximum() > segments.back()->end))
            throw runtime_error("Invalid deleted ID");
        deleted |= removed;
        count = segments.back()->end;
        ends.push_back(count);
    }
    auto model = dir / manifest.model;
    metadata(model / "aliases", [&](auto &in) {
        Edge e;
        if (!(in >> e.a >> e.b >> e.common >> e.total) || !e.common || e.common > e.total)
            throw runtime_error("Invalid alias");
        aliases[e.a].push_back(e.b);
        aliases[e.b].push_back(e.a);
        edges.push_back(e);
    });
    metadata(model / "senses", [&](auto &in) {
        string surface, token, cue;
        if (!(in >> surface >> token))
            throw runtime_error("Invalid sense");
        senses[surface].push_back(token);
        auto &def = definitions[token];
        def.surface = surface;
        while (in >> cue)
            def.cues.push_back(cue);
    });
    metadata(model / "appositions", [&](auto &in) {
        string acronym, word;
        Terms phrase;
        in >> acronym;
        while (in >> word)
            phrase.push_back(word);
        if (phrase.size() < 2)
            throw runtime_error("Invalid apposition");
        phrases[acronym].push_back(phrase);
        for (auto &term : phrase)
            if (term != acronym) {
                // Reverse lookup requires the whole definition in the query.
                Terms reverse{acronym};
                reverse.insert(reverse.end(), phrase.begin(), phrase.end());
                reverse_phrases[term].push_back(std::move(reverse));
            }
    });
}

string Snapshot::document(uint32_t id) const {
    auto &seg =
        **lower_bound(segments.begin(), segments.end(), id, [](auto &s, uint32_t i) { return s->end < i; });
    uint64_t ends[2];
    seg.offsets.read(8 * (id - seg.base - 1), ends, 16);
    if (ends[1] < ends[0] || ends[1] > seg.docs.size)
        throw runtime_error("Invalid document offsets");
    return seg.docs.bytes(ends[0], ends[1] - ends[0]);
}

Snapshot::Posting Snapshot::lookup(const string &word, bool ranked) const {
    Posting p;
    for (auto &s : segments) {
        auto it = s->lexicon.find(word);
        if (it == s->lexicon.end())
            continue;
        auto span = it->second;
        auto data = s->postings.bytes(span.start, span.size);
        auto ids = Roaring::readSafe(data.data(), data.size());
        if (ids.isEmpty() || ids.minimum() <= s->base || ids.maximum() > s->end ||
            (span.counts && ids.cardinality() != span.counts))
            throw runtime_error("Invalid posting IDs");
        if (ranked && (span.counts || !p.tf.empty())) {
            auto prior = p.ids.cardinality();
            p.tf.resize(prior + ids.cardinality(), 1);
            if (span.counts)
                s->postings.read(span.start + span.size, p.tf.data() + prior, 4 * span.counts);
        }
        p.ids |= ids;
    }
    return p;
}

vector<Snapshot::Alternative> Snapshot::alternatives(const Terms &tokens, size_t pos, bool expand,
                                                     bool ranked) const {
    auto &word = tokens[pos];
    vector<Alternative> result;
    result.push_back({lookup(word, ranked), 100});
    if (!expand)
        return result;
    auto add = [&](const string &atom) {
        auto found = aliases.find(atom);
        if (found == aliases.end())
            return;
        for (auto &alt : found->second) {
            auto sense = definitions.find(alt);
            if (sense == definitions.end())
                result.push_back({lookup(alt, ranked), 30});
            else {
                Roaring context;
                for (auto &cue : sense->second.cues)
                    context |= lookup(cue).ids;
                context &= lookup(sense->second.surface).ids;
                result.push_back({{std::move(context), {}}, 30});
            }
        }
    };
    add(word);
    if (auto sit = senses.find(word); sit != senses.end())
        for (auto &sense : sit->second) {
            auto &cues = definitions.at(sense).cues;
            if (any_of(tokens.begin(), tokens.end(),
                       [&](auto &t) { return binary_search(cues.begin(), cues.end(), t); }))
                add(sense);
        }
    if (auto it = reverse_phrases.find(word); it != reverse_phrases.end())
        for (auto &phrase : it->second) {
            if (std::search(tokens.begin(), tokens.end(), phrase.begin() + 1, phrase.end()) != tokens.end())
                result.push_back({lookup(phrase.front(), ranked), 50});
        }
    if (auto it = phrases.find(word); it != phrases.end())
        for (auto &phrase : it->second) {
            auto candidates = lookup(phrase.front()).ids;
            for (size_t i = 1; i < phrase.size(); ++i)
                candidates &= lookup(phrase[i]).ids;
            Roaring matches;
            for (auto id : candidates) {
                auto text = words(document(id));
                if (std::search(text.begin(), text.end(), phrase.begin(), phrase.end()) != text.end())
                    matches.add(id);
            }
            result.push_back({{std::move(matches), {}}, 50});
        }
    return result;
}

Roaring Snapshot::search(const string &query, bool expand) const {
    Roaring result;
    istringstream clauses(query);
    string clause;
    while (getline(clauses, clause, '|')) {
        istringstream parts(clause);
        string part;
        Terms tokens;
        vector<bool> exclude;
        while (parts >> part)
            for (auto &t : words(part)) {
                tokens.push_back(t);
                exclude.push_back(part.front() == '-');
            }
        if (tokens.empty())
            continue;
        vector<Roaring> positive;
        Roaring negative;
        for (size_t i = 0; i < tokens.size(); ++i) {
            Roaring section;
            for (auto &alt : alternatives(tokens, i, expand, false))
                section |= alt.posting.ids;
            if (exclude[i])
                negative |= section;
            else
                positive.push_back(std::move(section));
        }
        if (positive.empty()) {
            positive.emplace_back();
            positive.front().addRange(1, count + 1);
            positive.front() -= deleted;
        }
        sort(positive.begin(), positive.end(),
             [](auto &a, auto &b) { return a.cardinality() < b.cardinality(); });
        for (size_t i = 1; i < positive.size() && !positive.front().isEmpty(); ++i)
            positive.front() &= positive[i];
        result |= positive.front() - negative;
    }
    return result;
}

static vector<Hit> top(const unordered_map<uint32_t, double> &scores, size_t k) {
    vector<Hit> hits;
    hits.reserve(scores.size());
    for (auto &[id, score] : scores)
        hits.push_back({id, score});
    k = min(k, hits.size());
    partial_sort(hits.begin(), hits.begin() + k, hits.end(),
                 [](auto &a, auto &b) { return a.score == b.score ? a.id < b.id : a.score > b.score; });
    hits.resize(k);
    return hits;
}

vector<Hit> Snapshot::votes(const string &query, size_t k) const {
    auto tokens = words(query);
    unordered_map<uint32_t, double> scores;
    for (auto &term : set<string>(tokens.begin(), tokens.end())) {
        auto posting = lookup(term);
        for (auto id : posting.ids)
            ++scores[id];
    }
    return top(scores, k);
}

vector<Hit> Snapshot::rank(const string &query, bool expand, size_t k, bool rm3) const {
    if (!k)
        return {};
    uint64_t total = 0;
    for (auto &seg : segments) {
        seg->load_lengths();
        total += seg->tokens;
    }
    if (!total)
        return {};
    const auto live = count - deleted.cardinality();
    const double avg = double(total) / live;
    auto tokens = words(query);
    set<string> seen;
    unordered_map<uint32_t, double> scores;
    auto accumulate_term = [&](const Terms &context, size_t pos, bool aliases_enabled, double weight) {
        unordered_map<uint32_t, double> best;
        for (auto &alt : alternatives(context, pos, aliases_enabled, true)) {
            auto &p = alt.posting;
            auto df = p.ids.cardinality();
            double idf = log1p((live - df + 0.5) / (df + 0.5));
            size_t i = 0, s = 0;
            for (auto id : p.ids) {
                while (segments[s]->end < id)
                    ++s;
                auto &seg = *segments[s];
                double norm = 1.2 * (0.25 + 0.75 * seg.lens[id - seg.base - 1] / avg);
                double tf = p.tf.empty() ? 1 : p.tf[i++];
                auto &score = best[id];
                score = max(score, alt.weight * 0.01 * idf * 2.2 * tf / (tf + norm));
            }
        }
        for (auto &[id, score] : best)
            scores[id] += weight * score;
    };
    for (size_t pos = 0; pos < tokens.size(); ++pos) {
        if (seen.insert(tokens[pos]).second)
            accumulate_term(tokens, pos, expand, 1);
    }
    if (!rm3 || scores.empty())
        return top(scores, k);

    // Estimate P(term | query) from the ten highest scoring documents. The
    // normalization over documents cancels when normalizing retained terms.
    auto feedback = top(scores, 10);
    unordered_map<string, double> mass;
    for (auto &hit : feedback) {
        auto body = words(document(hit.id));
        double contribution = exp(hit.score - feedback.front().score) / body.size();
        for (auto &word : body)
            if (word.size() >= 2)
                mass[word] += contribution;
    }
    vector<pair<double, string>> candidates;
    for (auto &[word, value] : mass)
        candidates.emplace_back(-value, word);
    sort(candidates.begin(), candidates.end());
    vector<pair<string, double>> selected;
    double sum = 0;
    for (auto &[neg, term] : candidates) {
        if (lookup(term).ids.cardinality() * 10 > live)
            continue;
        selected.emplace_back(term, -neg);
        sum -= neg;
        if (selected.size() == 10)
            break;
    }
    if (sum > 0) {
        for (auto &[id, score] : scores)
            score *= 0.5 / seen.size();
        for (auto &[word, value] : selected)
            accumulate_term({word}, 0, false, 0.5 * value / sum);
    }
    return top(scores, k);
}
} // namespace yoneda
