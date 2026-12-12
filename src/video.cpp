#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <iostream>
#include <set>
#include <sstream>
#include <vector>

using namespace std;

struct Event {
    string label;
    int64_t start, end;
};

struct Clip {
    vector<Event> events;
    set<string> atoms;

    void add(Event e) {
        if (events.size() >= 2048)
            throw runtime_error("Too many intervals; split clip before indexing");
        events.push_back(e);
    }

    void emit() {
        for (auto &a : events) {
            atoms.insert("vid_" + a.label);
            for (auto &b : events) {
                const char *rel;
                if (a.end < b.start)
                    rel = "before";
                else if (a.end == b.start)
                    rel = "meets";
                else if (b.start < a.start && a.end < b.end)
                    rel = "during";
                else if (a.start < b.start && b.start < a.end && a.end < b.end)
                    rel = "overlaps";
                else
                    continue;
                atoms.insert(string("vid_") + rel + '_' + a.label + '_' + b.label);
            }
        }
        for (auto it = atoms.begin(); it != atoms.end(); ++it)
            cout << (it == atoms.begin() ? "" : " ") << *it;
        cout << '\n';
    }
};

// Separable low-frequency DCT with fixed-point weights. Drop DC before
// thresholding so an additive brightness change doesn't flip the hash.
static string phash(const unsigned char *rgb, set<string> &atoms) {
    static const auto weights = [] {
        array<array<int, 32>, 8> w{};
        for (int k = 0; k < 8; ++k)
            for (int x = 0; x < 32; ++x)
                w[k][x] = lround(1024 * cos(3.141592653589793 * (2*x+1) * k / 64));
        return w;
    }();
    int rows[32][8]{};
    for (int y = 0; y < 32; ++y)
        for (int x = 0; x < 32; ++x) {
            auto p = rgb + 3 * (32*y + x);
            int gray = (3*p[0] + 6*p[1] + p[2]) / 10;
            for (int u = 0; u < 8; ++u)
                rows[y][u] += gray * weights[u][x];
        }
    array<int64_t, 64> dct{};
    for (int i = 1; i < 64; ++i)
        for (int y = 0; y < 32; ++y)
            dct[i] += int64_t(rows[y][i%8]) * weights[i/8][y];
    auto sorted = dct;
    sort(sorted.begin()+1, sorted.end());
    uint64_t hash = 0;
    for (int i = 1; i < 64; ++i)
        if (dct[i] > sorted[32])
            hash |= uint64_t(1) << i;
    for (int i = 0; i < 8; ++i)
        atoms.insert("vid_kf_hash" + to_string(i) + '_' + to_string((hash >> (8*i)) & 255));
    return "h" + to_string(hash);
}

// Only a single, quoted absolute path is supplied by the user. Drain or
// close the pipe on every path and reject partial output on decoder failure.
template<class Consumer>
static void read_pipe(const string &cmd, Consumer consume) {
    FILE *pipe = popen(cmd.c_str(), "r");
    if (!pipe)
        throw runtime_error("Cannot start decoder");
    try {
        consume(pipe);
        if (ferror(pipe))
            throw runtime_error("Decoder read error");
    } catch (...) {
        pclose(pipe);
        throw;
    }
    if (pclose(pipe) != 0)
        throw runtime_error("Media decode failed");
}

static Clip decode(const string &path) {
    if (path.find('\0') != string::npos || !filesystem::is_regular_file(path))
        throw runtime_error("Expected a video file");
    string file = "'";
    for (char c : filesystem::absolute(path).string())
        file += c == '\'' ? "'\\''" : string(1, c);
    file += "'";
    string input = "ffmpeg -nostdin -v error -xerror -copyts -start_at_zero -i " + file;
    Clip clip;
    read_pipe(input + " -map 0:v:0 -vf fps=4:start_time=0:round=up,scale=32:32:flags=area -pix_fmt rgb24 -f rawvideo -",
              [&](FILE *pipe) {
        Event color{}, hash{};
        int64_t time = 0;
        unsigned char frame[32*32*3];
        while (auto n = fread(frame, 1, sizeof frame, pipe)) {
            if (n != sizeof frame)
                throw runtime_error("Incomplete video frame");
            int sum[3]{};
            for (size_t i = 0; i < n; ++i)
                sum[i%3] += frame[i];
            int bin = 0;
            for (int channel : sum)
                bin = 4*bin + channel / (1024*64);
            auto extend = [&](Event &run, const string &label) {
                if (run.label != label) {
                    if (!run.label.empty())
                        clip.add(run);
                    run = {label, time, time};
                }
                run.end += 250;
            };
            extend(color, "c" + to_string(bin));
            extend(hash, phash(frame, clip.atoms));
            time += 250;
        }
        if (!time)
            throw runtime_error("No video frames");
        clip.add(color);
        clip.add(hash);
    });
    bool audio = false;
    read_pipe("ffprobe -v error -select_streams a:0 -show_entries stream=index -of csv=p=0 " + file,
              [&](FILE *pipe) { audio = fgetc(pipe) != EOF; });
    if (audio) {
        read_pipe(input + " -map 0:a:0 -ac 1 -af aresample=8000:async=1:first_pts=0 -f s16le -",
                  [&](FILE *pipe) {
            unsigned char pcm[320]; // 20 ms, mono
            int previous = 0;
            int64_t time = 0;
            while (auto n = fread(pcm, 1, sizeof pcm, pipe)) {
                if (n % 2)
                    throw runtime_error("Incomplete audio sample");
                int level = 0;
                for (size_t i = 0; i < n; i += 2) {
                    int sample = pcm[i] + 256*pcm[i+1];
                    level += abs(sample >= 32768 ? sample-65536 : sample);
                }
                level /= n/2;
                if (level >= 1024 && level > 3*previous) {
                    clip.add({"onset", time, time + int64_t((n+15)/16)});
                    clip.atoms.insert("vid_onset_level" + to_string(level/1024));
                }
                previous = level;
                time += 20;
            }
        });
    }
    return clip;
}

int main(int argc, char **argv) try {
    string mode = argc > 1 ? argv[1] : "", line;
    if (mode == "extract" && argc == 2) {
        while (getline(cin, line))
            decode(line).emit();
    } else if (mode == "inspect" && argc == 3) {
        auto clip = decode(argv[2]);
        for (auto &e : clip.events)
            cout << e.label << ' ' << e.start << ' ' << e.end << '\n';
    } else if (mode == "intervals" && argc == 2) {
        Clip clip;
        while (getline(cin, line)) {
            istringstream row(line);
            Event e;
            string extra;
            if (!(row >> e.label >> e.start >> e.end) || row >> extra || e.start < 0 || e.start >= e.end ||
                e.label.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789") != string::npos)
                throw runtime_error("Expected lowercase alphanumeric label and nonempty interval");
            clip.add(e);
        }
        if (clip.events.empty())
            throw runtime_error("No intervals");
        clip.emit();
    } else {
        throw runtime_error("usage: video extract < paths | inspect FILE | intervals < events");
    }
    if (cin.bad() || !cout.flush())
        throw runtime_error("I/O error");
    return 0;
} catch (const exception &e) {
    cerr << "video: " << e.what() << '\n';
    return 1;
}
