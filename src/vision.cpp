#include "terms.hpp"
#include <png.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <fstream>
#include <iostream>
#include <map>
#include <set>
#include <unordered_map>

using namespace std;

struct Cell {
    uint64_t r = 0, g = 0, b = 0, n = 0;
    void add(int red, int green, int blue) {
        r += red;
        g += green;
        b += blue;
        n++;
    }
    int gray() const { return (3 * r + 6 * g + b) / (10 * n); }
    string color() const { return to_string((r / n / 64) * 16 + (g / n / 64) * 4 + b / n / 64); }
};

static size_t pixels(unsigned w, unsigned h) {
    if (w < 9 || h < 8 || uint64_t(w) * h > 32000000)
        throw runtime_error("Expected at least 9x8 and at most 32 megapixels");
    return size_t(w) * h;
}

// Each family uses a disjoint token prefix. No paths, metadata or captions enter the document.
static void describe(const vector<unsigned char> &data, unsigned w, unsigned h, unsigned channels) {
    Cell blocks[49], color[4], hash[8][9];
    unsigned hist[8] = {}, dx[16] = {}, dy[16] = {};
    vector<int> above(w);
    for (unsigned y = 0; y < h; y++) {
        int left = 0;
        for (unsigned x = 0; x < w; x++) {
            auto p = &data[(y * w + x) * channels];
            int r = p[0], g = channels == 1 ? r : p[1], b = channels == 1 ? r : p[2];
            int v = (3 * r + 6 * g + b) / 10;
            hist[v / 32]++;
            blocks[(y * 7 / h) * 7 + x * 7 / w].add(r, g, b);
            color[(y * 2 / h) * 2 + x * 2 / w].add(r, g, b);
            hash[y * 8 / h][x * 9 / w].add(r, g, b);
            auto i = (y * 4 / h) * 4 + x * 4 / w;
            if (x && abs(v - left) >= 48)
                dx[i]++;
            if (y && abs(v - above[x]) >= 48)
                dy[i]++;
            above[x] = left = v;
        }
    }
    for (int i = 0; i < 8; i++) {
        cout << (i ? " vh" : "vh") << i << '_' << hist[i] * 100 / (w * h);
        // Horizontal difference hash, one independently matchable byte per row.
        int band = 0;
        for (int x = 0; x < 8; x++)
            band = 2 * band + (hash[i][x].gray() > hash[i][x + 1].gray());
        cout << " vd" << i << '_' << band;
    }
    for (int i = 0; i < 49; i++)
        cout << " vb" << i << '_' << blocks[i].gray() / 32;
    for (int i = 0; i < 16; i++) {
        cout << " vx" << i << '_' << min(7u, dx[i] * 256 / (w * h));
        cout << " vy" << i << '_' << min(7u, dy[i] * 256 / (w * h));
    }
    for (int i = 0; i < 2; i++) {
        cout << " vleft" << i << '_' << color[2 * i].color() << '_' << color[2 * i + 1].color();
        cout << " vabove" << i << '_' << color[i].color() << '_' << color[i + 2].color();
    }
    cout << '\n';
}

static void png(const string &path) {
    png_image image{};
    image.version = PNG_IMAGE_VERSION;
    try {
        if (!png_image_begin_read_from_file(&image, path.c_str()))
            throw runtime_error(path + ": " + image.message);
        vector<unsigned char> rgb(pixels(image.width, image.height) * 3);
        image.format = PNG_FORMAT_RGB;
        png_color white{255, 255, 255};
        if (!png_image_finish_read(&image, &white, rgb.data(), 0, nullptr))
            throw runtime_error(path + ": " + image.message);
        describe(rgb, image.width, image.height, 3);
    } catch (...) {
        png_image_free(&image);
        throw;
    }
}

static uint32_t big_endian() {
    uint32_t value = 0;
    for (int i = 0; i < 4; i++) {
        int byte = cin.get();
        if (byte == EOF)
            throw runtime_error("Truncated IDX header");
        value = value * 256 + byte;
    }
    return value;
}

static void idx() {
    if (big_endian() != 2051)
        throw runtime_error("Expected unsigned-byte IDX image tensor");
    auto n = big_endian(), h = big_endian(), w = big_endian();
    vector<unsigned char> gray(pixels(w, h));
    for (unsigned i = 0; i < n; i++) {
        if (!cin.read(reinterpret_cast<char *>(gray.data()), gray.size()))
            throw runtime_error("Truncated IDX pixels");
        describe(gray, w, h, 1);
    }
    if (!n || cin.peek() != EOF)
        throw runtime_error("Invalid IDX length");
}

struct Evidence {
    size_t rows = 0;
    unordered_map<string, size_t> counts;
};

static void train(const string &path, bool histogram) {
    ifstream captions(path);
    string line, caption;
    Evidence all;
    map<string, Evidence> per_word;
    while (getline(cin, line)) {
        if (!getline(captions, caption))
            throw runtime_error("Missing caption in " + path);
        auto words = yoneda::words(caption), atoms = yoneda::words(line);
        if (words.empty() || atoms.empty())
            throw runtime_error("Empty caption or image");
        vector<Evidence *> targets{&all};
        for (auto &word : set<string>(words.begin(), words.end()))
            targets.push_back(&per_word[word]);
        for (auto target : targets)
            target->rows++;
        for (auto &atom : atoms) {
            if (histogram && atom.compare(0, 2, "vh") != 0)
                continue;
            for (auto target : targets)
                target->counts[atom]++;
        }
    }
    if (!all.rows || getline(captions, caption) || captions.bad())
        throw runtime_error("Expected one caption per training image");
    for (auto &[word, pos] : per_word) {
        if (pos.rows == all.rows)
            continue;
        vector<pair<double, string>> ranked;
        for (auto &[atom, count] : pos.counts) {
            auto total = all.counts.at(atom);
            double lift = double(count) / pos.rows - double(total - count) / (all.rows - pos.rows);
            if (lift > 0)
                ranked.emplace_back(-lift / sqrt(double(total)), atom);
        }
        if (ranked.empty())
            continue;
        sort(ranked.begin(), ranked.end());
        cout << word;
        for (size_t i = 0; i < min<size_t>(64, ranked.size()); i++)
            cout << ' ' << ranked[i].second;
        cout << '\n';
    }
}

// Each aligned pair is a shared context. Text and pixels have separate namespaces,
// even when a caption happens to contain the spelling of a visual token.
struct Context {
    vector<uint32_t> rows;
    Context *parent = this;
    Context *root() {
        auto p = this;
        while (p->parent != p) {
            p->parent = p->parent->parent;
            p = p->parent;
        }
        return p;
    }
    array<uint32_t, 64> signature() const {
        array<uint32_t, 64> sig;
        uint64_t seed = 41;
        for (auto &v : sig) {
            seed = seed * 6364136223846793005ULL + 1;
            uint32_t a = (seed >> 32) | 1, b = seed;
            v = UINT32_MAX;
            for (auto row : rows)
                v = min(v, a * row + b);
        }
        return sig;
    }
};

static void ground(const string &path) {
    ifstream captions(path);
    string line, caption;
    map<string, Context> text, visual;
    uint64_t n = 0;
    while (getline(cin, line)) {
        if (!getline(captions, caption) || ++n > UINT32_MAX)
            throw runtime_error("Missing caption or too many pairs");
        auto add = [n](auto &terms, const string &s) {
            auto tokens = yoneda::words(s);
            if (tokens.empty())
                throw runtime_error("Empty caption or image");
            for (auto &token : tokens) {
                auto &rows = terms[token].rows;
                if (rows.empty() || rows.back() != n)
                    rows.push_back(n);
            }
        };
        add(text, caption);
        add(visual, line);
    }
    if (!n || getline(captions, caption) || captions.bad())
        throw runtime_error("Expected one caption per training image");

    // A MinHash collision only proposes a link. Verify on the exact row sets.
    using Atom = map<string, Context>::value_type;
    unordered_map<uint64_t, vector<Atom *>> buckets;
    auto keys = [](const Context &ctx, auto visit) {
        uint64_t i = 0;
        for (auto v : ctx.signature())
            visit((i++ << 32) | v);
    };
    for (auto &atom : visual)
        if (atom.second.rows.size() >= 2 && atom.second.rows.size() < n)
            keys(atom.second, [&](auto key) { buckets[key].push_back(&atom); });

    map<string, set<string>> neighbors;
    for (auto &[word, ctx] : text) {
        uint64_t w = ctx.rows.size();
        if (w < 2 || 2 * w > n)
            continue;
        set<Atom *> candidates;
        keys(ctx, [&](auto key) {
            auto it = buckets.find(key);
            if (it != buckets.end())
                candidates.insert(it->second.begin(), it->second.end());
        });
        struct Link {
            uint64_t excess, total;
            const string *atom;
        };
        vector<Link> links;
        for (auto atom : candidates) {
            auto &other = atom->second;
            uint64_t v = other.rows.size(), common = 0;
            auto it = other.rows.begin();
            for (auto row : ctx.rows) {
                while (it != other.rows.end() && *it < row)
                    ++it;
                if (it == other.rows.end())
                    break;
                common += *it == row;
            }
            if (common < 2 || common * n <= w * v)
                continue;
            auto total = w + v - common;
            if (3 * common >= 2 * total)
                other.root()->parent = ctx.root();
            else
                links.push_back({common * n - w * v, total, &atom->first});
        }
        // Noisy associations remain directional, not transitive equivalences.
        sort(links.begin(), links.end(), [](const Link &a, const Link &b) {
            auto x = __uint128_t(a.excess) * b.total, y = __uint128_t(b.excess) * a.total;
            return x != y ? x > y : *a.atom < *b.atom;
        });
        for (size_t i = 0; i < min<size_t>(16, links.size()); i++)
            neighbors[word].insert(*links[i].atom);
    }
    map<Context *, vector<string>> components;
    for (auto &[atom, ctx] : visual)
        components[ctx.root()].push_back(atom);
    for (auto &[word, ctx] : text) {
        auto &terms = neighbors[word];
        auto &merged = components[ctx.root()];
        terms.insert(merged.begin(), merged.end());
        if (!terms.empty()) {
            cout << word;
            for (auto &term : terms)
                cout << ' ' << term;
            cout << '\n';
        }
    }
}

static void query(istream &model, const char *text) {
    map<string, vector<string>> terms;
    string line;
    while (getline(model, line)) {
        auto row = yoneda::words(line);
        if (!row.empty())
            terms.emplace(row.front(), vector<string>(row.begin() + 1, row.end()));
    }
    if (model.bad())
        throw runtime_error("Cannot read model");
    while (text || getline(cin, line)) {
        set<string> seen;
        for (auto &word : yoneda::words(text ? text : line)) {
            auto it = terms.find(word);
            if (it != terms.end())
                for (auto &atom : it->second)
                    if (seen.insert(atom).second)
                        cout << (seen.size() == 1 ? "" : " ") << atom;
        }
        cout << '\n';
        if (text)
            break;
    }
}

int main(int argc, char **argv) try {
    ios::sync_with_stdio(false);
    cin.tie(nullptr);
    string mode = argc > 1 ? argv[1] : "";
    if (mode == "png" && argc == 2) {
        string path;
        while (getline(cin, path))
            png(path);
    } else if (mode == "idx" && argc == 2)
        idx();
    else if (mode == "train" && (argc == 3 || (argc == 4 && string(argv[3]) == "hist")))
        train(argv[2], argc == 4);
    else if (mode == "ground" && argc == 3)
        ground(argv[2]);
    else if (mode == "query" && argc == 3)
        query(cin, argv[2]);
    else if (mode == "queries" && argc == 3) {
        ifstream model(argv[2]);
        if (!model)
            throw runtime_error("Cannot open model");
        query(model, nullptr);
    } else
        throw runtime_error(
            "usage: vision png < paths | idx < images | train CAPTIONS [hist] < atoms | ground CAPTIONS < atoms | query TEXT < model | queries MODEL < captions");
    if (cin.bad() || !cout.flush())
        throw runtime_error("Stream failure");
} catch (const exception &e) {
    cerr << e.what() << '\n';
    return 1;
}
