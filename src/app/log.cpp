#include "app/log.h"

#include <condition_variable>
#include <fstream>
#include <mutex>
#include <thread>

#include "app/util.h"
#include "platform/platform.h"

namespace ps::log {
namespace {
struct Logger {
    std::mutex m;
    std::condition_variable cv;
    std::string pending;
    bool stop = false;
    std::thread thread;
} g;

void run(std::string file_path) {
    std::error_code ec;
    const auto path = to_path(file_path);
    std::filesystem::create_directories(path.parent_path(), ec);
    auto old = path;
    old += ".old";
    std::filesystem::rename(path, old, ec);
    std::ofstream out(path, std::ios::binary);

    std::unique_lock lock(g.m);
    for (;;) {
        g.cv.wait(lock, [] { return g.stop || !g.pending.empty(); });
        std::string chunk;
        chunk.swap(g.pending);
        const bool stop = g.stop;
        lock.unlock();
        out << chunk;
        out.flush();
        if (stop) return;
        lock.lock();
    }
}
}  // namespace

void init(const std::string& file_path) { g.thread = std::thread(run, file_path); }

void shutdown() {
    if (!g.thread.joinable()) return;
    {
        std::lock_guard lock(g.m);
        g.stop = true;
    }
    g.cv.notify_one();
    g.thread.join();
}

void write(std::string_view level, std::string_view text) {
    std::string line = std::format("{:10.1f} {:5} {}\n", platform::process_age_ms(), level, text);
    {
        std::lock_guard lock(g.m);
        g.pending += line;
    }
    g.cv.notify_one();
}

}  // namespace ps::log
