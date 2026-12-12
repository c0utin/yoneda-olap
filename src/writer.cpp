#include "writer.hpp"
#include <unordered_map>
#include <optional>

namespace yoneda {
using namespace std;
template <class T> static void binary(ofstream &out, const T &value) {
    out.write(reinterpret_cast<const char *>(&value), sizeof(value));
}

Writer::Writer(const fs::path &path, bool compact)
    : dir(path), writer_lock(path, LOCK_EX, true), stage(path), compacting(compact),
      docs(output(stage.path / "documents")), offsets(output(stage.path / "offsets")),
      lengths(output(stage.path / "lengths")) {
    Lock lock(dir, LOCK_SH);
    if (fs::exists(dir / "CURRENT")) {
        segments = Manifest::read(dir).segments;
        for (auto &seg : segments) {
            auto size = fs::file_size(dir / seg / "lengths");
            if (!size || size % 4 || fs::file_size(dir / seg / "offsets") != 2 * size + 8)
                throw runtime_error("Invalid segment dimensions");
            if (!compacting)
                last += size / 4;
        }
    }
    binary(offsets, end);
}

void Writer::add(const string &body, const vector<string> &tokens) {
    if (++last > UINT32_MAX || tokens.size() > UINT32_MAX)
        throw runtime_error("32-bit index limit exceeded");
    docs << body;
    end += body.size();
    binary(offsets, end);
    binary(lengths, uint32_t(tokens.size()));
    ++rows;
    unordered_map<string, uint32_t> counts;
    for (auto &token : tokens)
        ++counts[token];
    for (auto &[token, tf] : counts) {
        auto &t = terms[token];
        if (tf > 1 && t.counts.empty())
            t.counts.resize(t.ids.cardinality(), 1);
        if (tf > 1 || !t.counts.empty())
            t.counts.push_back(tf);
        t.ids.add(last);
    }
}

void Writer::finish() {
    if (!rows)
        throw runtime_error("No documents to publish");
    docs.close();
    offsets.close();
    lengths.close();
    auto lex = output(stage.path / "lexicon"), data = output(stage.path / "postings");
    for (auto &[word, t] : terms) {
        t.ids.runOptimize();
        string bytes(t.ids.getSizeInBytes(), '\0');
        t.ids.write(bytes.data());
        lex << word << ' ' << data.tellp() << ' ' << bytes.size() << ' ' << t.counts.size() << '\n';
        data << bytes;
        if (!t.counts.empty())
            data.write(reinterpret_cast<const char *>(t.counts.data()), 4 * t.counts.size());
    }
    data.close();
    lex.close();
    stage.flush();
    Lock lock(dir, LOCK_EX);
    auto next = fs::exists(dir / "CURRENT") ? Manifest::read(dir) : Manifest{};
    optional<Stage> model;
    if (next.model.empty()) {
        model.emplace(dir);
        for (auto file : {"aliases", "appositions", "senses"})
            output(model->path / file).close();
        model->flush();
        next.model = model->path.filename();
    }
    if (compacting)
        next.segments.clear();
    next.segments.push_back(stage.path.filename());
    next.publish(dir, stage.path);
    stage.published = true;
    if (model)
        model->published = true;
    sync_path(dir);
    if (compacting)
        for (auto &seg : segments)
            fs::remove_all(dir / seg);
}

void refresh(const fs::path &dir, const string &examples) {
    Stage stage(dir);
    learn(stage.path, examples);
    stage.flush();
    Lock lock(dir, LOCK_EX);
    auto next = Manifest::read(dir);
    auto old = next.model;
    next.model = stage.path.filename();
    next.publish(dir, stage.path);
    stage.published = true;
    sync_path(dir);
    fs::remove_all(dir / old);
}

void compact(const fs::path &dir) {
    Writer writer(dir, true);
    {
        Lock lock(dir, LOCK_SH);
        for (auto &name : Manifest::read(dir).segments) {
            ifstream docs(dir / name / "documents", ios::binary),
                offsets(dir / name / "offsets", ios::binary);
            docs.exceptions(ios::failbit | ios::badbit);
            offsets.exceptions(ios::failbit | ios::badbit);
            auto size = fs::file_size(dir / name / "documents");
            auto n = fs::file_size(dir / name / "offsets");
            uint64_t prev = 0;
            for (uint64_t pos = 0; pos < n; pos += 8) {
                uint64_t end;
                offsets.read(reinterpret_cast<char *>(&end), 8);
                if (end < prev || end > size || (!pos && end))
                    throw runtime_error("Invalid document offsets");
                if (pos) {
                    string body(end - prev, '\0');
                    docs.read(body.data(), body.size());
                    writer.add(body, words(body));
                }
                prev = end;
            }
            if (prev != size)
                throw runtime_error("Truncated offset table");
        }
    }
    writer.finish();
}
} // namespace yoneda
