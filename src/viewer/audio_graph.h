#pragma once
#include <cstdint>
#include <string>
#include <vector>

namespace ps {
// mpv `lavfi-complex` graph that plays all given audio tracks at once. Empty for fewer than two.
std::string build_mix_graph(const std::vector<int64_t>& audio_track_ids);
}  // namespace ps
