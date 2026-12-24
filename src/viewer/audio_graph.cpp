#include "viewer/audio_graph.h"

#include <format>

namespace ps {
std::string build_mix_graph(const std::vector<int64_t>& ids) {
    if (ids.size() < 2) return {};
    std::string g;
    for (int64_t id : ids) g += std::format("[aid{}]", id);
    // Tracks are summed at their original level, so the sum can exceed full scale: limit it to -1 dBFS.
    g += std::format("amix=inputs={}:normalize=0,alimiter=limit=0.891:level=0:latency=1[ao]", ids.size());
    return g;
}

bool first_is_mix(const std::vector<std::string>& labels) {
    if (labels.size() < 3) return false;
    for (const char* name : {"Mix", "mix", "MIX"}) if (labels[0] == track_label(0, name)) return true;
    return false;
}

std::string track_label(size_t index, std::string name) {
    if (name == "SoundHandler" || name == "Core Media Audio") name.clear();
    const std::string number = std::format("Дорожка {}", index + 1);
    return name.empty() ? number : std::format("{}: {}", number, name);
}
}  // namespace ps
