#include "viewer/audio_graph.h"

#include <format>
#include <string_view>

namespace ps {
std::string build_mix_graph(const std::vector<int64_t>& ids) {
    if (ids.size() < 2) return {};
    std::string g;
    for (int64_t id : ids) g += std::format("[aid{}]", id);
    // Tracks are summed at their original level, so the sum can exceed full scale: limit it to -1 dBFS.
    g += std::format("amix=inputs={}:normalize=0,alimiter=limit=0.891:level=0:latency=1[ao]", ids.size());
    return g;
}

// "app-12" with the prefix "app-" -> "12". Empty if it is something else.
static std::string number_after(const std::string& name, std::string_view prefix) {
    if (!name.starts_with(prefix)) return {};
    const std::string n = name.substr(prefix.size());
    return n.empty() || n[0] == '0' || n.find_first_not_of("0123456789") != n.npos ? std::string{} : n;
}

TrackName describe_track(size_t index, const std::string& handler, const std::string& title) {
    if (handler == "mix") return {"Микс", true};
    const std::string own = title == handler ? std::string{} : title;
    if (handler == "other") return {own.empty() ? "Остальной звук" : own};
    if (const auto n = number_after(handler, "app-"); !n.empty()) return {own.empty() ? "Приложение " + n : own};
    if (const auto n = number_after(handler, "mic-"); !n.empty()) return {own.empty() ? "Микрофон " + n : own};
    std::string name = title.empty() ? handler : title;
    if (name == "SoundHandler" || name == "Core Media Audio") name.clear();  // written by muxers
    const std::string number = std::format("Дорожка {}", index + 1);
    return {name.empty() ? number : std::format("{}: {}", number, name)};
}
}  // namespace ps
