#pragma once
#include "terms.hpp"
#include <filesystem>
#include <fstream>
#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>
#include <system_error>
#include <unordered_set>
#include <optional>
#include <roaring/roaring.hh>

namespace fs = std::filesystem;
inline std::ofstream output(const fs::path &path) {
    std::ofstream out;
    out.exceptions(std::ios::badbit | std::ios::failbit);
    out.open(path, std::ios::binary);
    return out;
}

template <class F> void lines(const std::string &path, F ingest) {
    std::ifstream in(path);
    if (!in)
        throw std::runtime_error("Cannot open " + path);
    std::string line;
    uint64_t id = 0;
    while (getline(in, line)) {
        if (++id > UINT32_MAX)
            throw std::runtime_error("Too many rows for 32-bit postings");
        if (!line.empty() && line.back() == '\r')
            line.pop_back();
        ingest(id, line, yoneda::words(line));
    }
    if (in.bad() || !id)
        throw std::runtime_error("Unreadable or empty input: " + path);
}

namespace yoneda {
inline Roaring tombstones(const fs::path &segment) {
    auto path = segment / "deleted";
    if (!fs::exists(path))
        return {};
    std::ifstream in(path, std::ios::binary);
    in.exceptions(std::ios::badbit | std::ios::failbit);
    std::string data(fs::file_size(path), '\0');
    in.read(data.data(), data.size());
    return Roaring::readSafe(data.data(), data.size());
}

inline void sync_path(const fs::path &path) {
    int fd = open(path.c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
    if (fd < 0 || fsync(fd)) {
        int error = errno;
        if (fd >= 0)
            close(fd);
        throw std::system_error(error, std::generic_category(), path.string());
    }
    close(fd);
}

class Lock {
    int fd;

  public:
    explicit Lock(const fs::path &dir, int mode, bool writer = false)
        : fd(writer ? open((dir / "WRITER").c_str(), O_RDWR | O_CREAT | O_CLOEXEC | O_NOFOLLOW, 0600)
                    : open(dir.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC)) {
        if (fd < 0 || flock(fd, mode)) {
            int error = errno;
            if (fd >= 0)
                close(fd);
            throw std::system_error(error, std::generic_category(), dir.string());
        }
    }
    Lock(const Lock &) = delete;
    ~Lock() { close(fd); }
};

struct Manifest {
    std::string model;
    std::vector<std::string> segments;
    static Manifest read(const fs::path &dir) {
        std::ifstream in(dir / "CURRENT");
        std::string name;
        Manifest m;
        if (!(in >> name) || name != "YONEDA2")
            throw std::runtime_error("Expected a YONEDA2 index: " + dir.string());
        std::unordered_set<std::string> seen;
        while (in >> name) {
            if (name.size() != 11 || name.substr(0, 5) != "part-" ||
                name.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789", 5) !=
                    std::string::npos ||
                !seen.insert(name).second || !fs::is_directory(fs::symlink_status(dir / name)))
                throw std::runtime_error("Invalid manifest entry");
            if (m.model.empty())
                m.model = name;
            else
                m.segments.push_back(name);
        }
        if (m.segments.empty() || in.bad())
            throw std::runtime_error("Incomplete manifest");
        return m;
    }
    void publish(const fs::path &dir, const fs::path &stage) const {
        auto out = output(stage / "CURRENT.new");
        out << "YONEDA2\n" << model << '\n';
        for (auto &s : segments)
            out << s << '\n';
        out.close();
        sync_path(stage / "CURRENT.new");
        sync_path(dir);
        fs::rename(stage / "CURRENT.new", dir / "CURRENT");
    }
};

// A stage holds an exclusive flock on its STAGE file for its lifetime, so
// collect() can tell a live writer's directory from one a crashed writer left.
// The lock is on a file, not the directory, because a stage can itself become
// an index whose directory readers lock.
struct Stage {
    fs::path path;
    bool published = false;
    int fd = -1;
    explicit Stage(const fs::path &parent) {
        for (;;) {
            auto pattern = (parent / "part-XXXXXX").string();
            if (!mkdtemp(pattern.data()))
                throw std::system_error(errno, std::generic_category(), pattern);
            auto file = pattern + "/STAGE";
            fd = open(file.c_str(), O_RDWR | O_CREAT | O_CLOEXEC | O_NOFOLLOW, 0600);
            if (fd < 0 && errno == ENOENT)
                continue; // collect() removed the directory first
            if (fd < 0 || flock(fd, LOCK_EX))
                throw std::system_error(errno, std::generic_category(), file);
            // collect() may have removed the directory before this flock was granted.
            struct stat held, now;
            if (!fstat(fd, &held) && !stat(file.c_str(), &now) && held.st_ino == now.st_ino) {
                path = pattern;
                return;
            }
            close(fd);
        }
    }
    Stage(const Stage &) = delete;
    void flush() const {
        for (const auto &file : fs::directory_iterator(path))
            sync_path(file.path());
        sync_path(path);
    }
    ~Stage() {
        if (!published) {
            std::error_code ec;
            fs::remove_all(path, ec);
        }
        close(fd);
    }
};

// Removes part directories that the manifest does not name and no live stage
// holds. Callers hold the exclusive directory lock, so no reader is between
// reading CURRENT and opening the segments it names.
inline void collect(const fs::path &dir, const Manifest &m) {
    std::unordered_set<std::string> live(m.segments.begin(), m.segments.end());
    live.insert(m.model);
    for (const auto &entry : fs::directory_iterator(dir)) {
        auto name = entry.path().filename().string();
        if (name.rfind("part-", 0) != 0 || live.count(name) ||
            !fs::is_directory(fs::symlink_status(entry.path())))
            continue;
        // No STAGE file means a crashed writer or one that has not locked yet;
        // Stage() retries in a fresh directory when this removes it first.
        int fd = open((entry.path() / "STAGE").c_str(), O_RDWR | O_CLOEXEC | O_NOFOLLOW);
        if (fd >= 0 && flock(fd, LOCK_EX | LOCK_NB)) {
            close(fd);
            continue;
        }
        std::error_code ec;
        fs::remove_all(entry.path(), ec);
        if (fd >= 0)
            close(fd);
    }
}
} // namespace yoneda
