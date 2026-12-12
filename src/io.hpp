#pragma once
#include "terms.hpp"
#include <filesystem>
#include <fstream>
#include <fcntl.h>
#include <sys/file.h>
#include <unistd.h>
#include <system_error>
#include <unordered_set>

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

struct Stage {
    fs::path path;
    bool published = false;
    explicit Stage(const fs::path &parent) {
        auto pattern = (parent / "part-XXXXXX").string();
        if (!mkdtemp(pattern.data()))
            throw std::system_error(errno, std::generic_category(), pattern);
        path = pattern;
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
    }
};
} // namespace yoneda
