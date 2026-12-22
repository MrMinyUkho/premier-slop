#include "viewer/folder_list.h"

#include <algorithm>

#include "app/media_types.h"
#include "app/util.h"
#include "platform/platform.h"

namespace ps {
namespace fs = std::filesystem;

namespace {
std::string file_name(const std::string& path) { return to_utf8(to_path(path).filename()); }
}

std::vector<std::string> scan_folder(const std::string& file) {
    std::vector<std::string> out;
    std::error_code ec;
    for (fs::directory_iterator it(to_path(file).parent_path(), ec), end; !ec && it != end; it.increment(ec)) {
        std::error_code type_ec;
        if (is_video_extension(to_utf8(it->path().extension())) && it->is_regular_file(type_ec))
            out.push_back(to_utf8(it->path()));
    }
    std::sort(out.begin(), out.end(), [](const std::string& a, const std::string& b) {
        const int c = platform::compare_names(file_name(a), file_name(b));
        return c != 0 ? c < 0 : a < b;
    });
    return out;
}

std::string neighbour(const std::vector<std::string>& sorted, const std::string& current, int step) {
    const std::string name = file_name(current);
    ptrdiff_t i = 0;
    const ptrdiff_t n = ptrdiff_t(sorted.size());
    while (i < n && platform::compare_names(file_name(sorted[size_t(i)]), name) < 0) ++i;
    const bool present = i < n && platform::compare_names(file_name(sorted[size_t(i)]), name) == 0;
    const ptrdiff_t target = i + step - (!present && step > 0 ? 1 : 0);
    return target >= 0 && target < n ? sorted[size_t(target)] : std::string{};
}

FolderScanner::FolderScanner(std::function<void()> on_ready)
    : on_ready_(std::move(on_ready)), thread_([this] { run(); }) {}

FolderScanner::~FolderScanner() {
    {
        std::lock_guard lock(m_);
        stop_ = true;
    }
    cv_.notify_one();
    thread_.join();
}

void FolderScanner::request(const std::string& file) {
    {
        std::lock_guard lock(m_);
        wanted_ = file;
        has_result_ = false;
    }
    cv_.notify_one();
}

bool FolderScanner::take(std::vector<std::string>& out) {
    std::lock_guard lock(m_);
    if (!has_result_) return false;
    out = std::move(result_);
    has_result_ = false;
    return true;
}

void FolderScanner::run() {
    std::unique_lock lock(m_);
    for (;;) {
        cv_.wait(lock, [this] { return stop_ || !wanted_.empty(); });
        if (stop_) return;
        const std::string file = std::exchange(wanted_, {});
        lock.unlock();
        auto list = scan_folder(file);
        lock.lock();
        if (!wanted_.empty()) continue;  // a newer request arrived while scanning
        result_ = std::move(list);
        has_result_ = true;
        lock.unlock();
        on_ready_();
        lock.lock();
    }
}

}  // namespace ps
