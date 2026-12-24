#include "viewer/folder_list.h"

#include <algorithm>
#include <unordered_set>

#include "app/media_types.h"
#include "app/util.h"
#include "platform/platform.h"

namespace ps {
namespace fs = std::filesystem;

namespace {
std::string file_name(const std::string& path) { return to_utf8(to_path(path).filename()); }

std::string at(const std::vector<std::string>& list, ptrdiff_t i, bool wrap) {
    const ptrdiff_t n = ptrdiff_t(list.size());
    if (wrap && n) i = (i % n + n) % n;
    return i >= 0 && i < n ? list[size_t(i)] : std::string{};
}
// The path can be written in another case than in the list.
size_t find_file(const std::vector<std::string>& list, const std::string& path) {
    if (const auto it = std::find(list.begin(), list.end(), path); it != list.end()) return size_t(it - list.begin());
    const std::string name = file_name(path);
    size_t i = 0;
    while (i < list.size() && platform::compare_names(file_name(list[i]), name) != 0) ++i;
    return i;
}
}  // namespace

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

std::string neighbour(const std::vector<std::string>& sorted, const std::string& current, int step, bool wrap) {
    const std::string name = file_name(current);
    ptrdiff_t i = 0;
    const ptrdiff_t n = ptrdiff_t(sorted.size());
    while (i < n && platform::compare_names(file_name(sorted[size_t(i)]), name) < 0) ++i;
    const bool present = i < n && platform::compare_names(file_name(sorted[size_t(i)]), name) == 0;
    return at(sorted, i + step - (!present && step > 0 ? 1 : 0), wrap);
}

void update_shuffle(std::vector<std::string>& order, const std::vector<std::string>& files, const std::string& current,
                    std::mt19937& random) {
    const size_t in_files = find_file(files, current);
    const std::string here = in_files < files.size() ? files[in_files] : current;
    const std::unordered_set<std::string> exists(files.begin(), files.end());
    std::erase_if(order, [&](const std::string& f) { return f != here && !exists.contains(f); });
    if (std::find(order.begin(), order.end(), here) == order.end()) order.insert(order.begin(), here);

    const std::unordered_set<std::string> known(order.begin(), order.end());
    std::vector<std::string> added;
    for (const auto& f : files) if (!known.contains(f)) added.push_back(f);
    std::shuffle(added.begin(), added.end(), random);
    if (order.size() == 1) {
        order.insert(order.end(), added.begin(), added.end());
        return;
    }
    const ptrdiff_t first = std::find(order.begin(), order.end(), here) - order.begin() + 1;
    for (auto& f : added)
        order.insert(order.begin() + std::uniform_int_distribution<ptrdiff_t>(first, ptrdiff_t(order.size()))(random), std::move(f));
}

std::string shuffled_neighbour(const std::vector<std::string>& order, const std::string& current, int step, bool wrap) {
    return at(order, ptrdiff_t(find_file(order, current)) + step, wrap);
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
