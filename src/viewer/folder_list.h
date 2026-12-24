#pragma once
#include <condition_variable>
#include <functional>
#include <mutex>
#include <random>
#include <string>
#include <thread>
#include <vector>

namespace ps {

// Video files next to `file`, sorted like in the system file manager. Full paths.
std::vector<std::string> scan_folder(const std::string& file);

// Path `step` positions away from `current`, or empty at either end of the list; `wrap` joins the ends.
// If `current` has been deleted, the position where it would have been is used.
std::string neighbour(const std::vector<std::string>& sorted, const std::string& current, int step, bool wrap = false);

// Brings a random order of `files` up to date: files that are gone are removed, new ones get random
// places after `current`, the rest keep their places. An empty `order` starts with `current`.
// `current` is always in the result, even if it has been deleted.
void update_shuffle(std::vector<std::string>& order, const std::vector<std::string>& files, const std::string& current,
                    std::mt19937& random);
// The same as neighbour(), for a list made by update_shuffle().
std::string shuffled_neighbour(const std::vector<std::string>& order, const std::string& current, int step, bool wrap);

// Scans folders on a background thread; only the latest request matters.
class FolderScanner {
public:
    explicit FolderScanner(std::function<void()> on_ready);
    ~FolderScanner();
    void request(const std::string& file);
    // Moves the result out if it is ready and belongs to the latest request.
    bool take(std::vector<std::string>& out);

private:
    void run();
    std::function<void()> on_ready_;
    std::mutex m_;
    std::condition_variable cv_;
    std::string wanted_;
    std::vector<std::string> result_;
    bool has_result_ = false;
    bool stop_ = false;
    std::thread thread_;
};

}  // namespace ps
