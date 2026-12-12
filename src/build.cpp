#include "writer.hpp"
#include <iostream>
#include <sys/inotify.h>

// Run in a separate supervised process so extension unload never strands a worker.
static void watch(const fs::path &dir) {
    int fd = inotify_init1(IN_CLOEXEC);
    if (fd < 0 || inotify_add_watch(fd, dir.c_str(), IN_MOVED_TO | IN_MOVE_SELF | IN_DELETE_SELF) < 0)
        throw std::system_error(errno, std::generic_category(), dir.string());
    for (;;) {
        auto pending = [&] {
            yoneda::Lock lock(dir, LOCK_SH);
            return yoneda::Manifest::read(dir).segments.size();
        };
        if (pending() >= 8)
            yoneda::compact(dir);
        alignas(inotify_event) char events[4096];
        auto size = read(fd, events, sizeof(events));
        if (size < 0)
            throw std::system_error(errno, std::generic_category(), dir.string());
        for (ssize_t i = 0; i < size;) {
            auto &event = *reinterpret_cast<inotify_event *>(events + i);
            if (event.mask & (IN_MOVE_SELF | IN_DELETE_SELF | IN_IGNORED)) {
                close(fd);
                return;
            }
            i += sizeof(event) + event.len;
        }
    }
}

int main(int argc, char **argv) try {
    const std::string cmd = argc > 1 ? argv[1] : "";
    if (argc == 5 && cmd == "build") {
        fs::path dest = argv[2];
        if (fs::exists(dest))
            throw std::runtime_error("Choose a new index directory");
        yoneda::Stage stage(dest.parent_path());
        yoneda::Writer writer(stage.path);
        lines(argv[3], [&](uint32_t, const auto &text, const auto &words) { writer.add(text, words); });
        writer.finish();
        yoneda::refresh(stage.path, argv[4]);
        fs::rename(stage.path, dest);
        stage.published = true;
        yoneda::sync_path(dest.has_parent_path() ? dest.parent_path() : fs::path("."));
    } else if (argc == 4 && cmd == "learn")
        yoneda::refresh(argv[2], argv[3]);
    else if (argc == 3 && cmd == "compact")
        yoneda::compact(argv[2]);
    else if (argc == 3 && cmd == "watch")
        watch(argv[2]);
    else
        throw std::runtime_error("usage: yoneda build DIR DOCS EXAMPLES | yoneda learn DIR EXAMPLES | yoneda "
                                 "compact DIR | yoneda watch DIR");
} catch (const std::exception &e) {
    std::cerr << e.what() << '\n';
    return 1;
}
