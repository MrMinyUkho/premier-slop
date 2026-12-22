#pragma once
#include <functional>
#include <string>
#include <vector>

#include "app/util.h"

namespace ps {
class Viewer;
struct ViewerState;

// `--bench <file>`: measures the actions from AGENTS.md section 10 on real files and quits.
// Results go to the log and to bench.json in the data directory.
class Bench {
public:
    Bench(Viewer& viewer, std::function<bool(int)> open_neighbour);
    // Called by the main loop after every iteration. Returns false when finished.
    bool step(const ViewerState& state, bool frame_presented);

private:
    struct Series { std::string name; std::vector<double> ms; };
    void begin(int phase);
    void act();
    void finish();

    Viewer& viewer_;
    std::function<bool(int)> open_neighbour_;
    std::vector<Series> results_;
    int phase_ = -1;
    int iteration_ = 0;
    bool waiting_ = false;
    bool frame_seen_ = false;
    bool want_paused_ = true;
    double duration_ = 0, time_before_ = 0;
    Clock::time_point started_, deadline_, next_at_;
};
}  // namespace ps
