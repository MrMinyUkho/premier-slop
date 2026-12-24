#pragma once
#include <cstdint>
#include <string>
#include <vector>

namespace ps {
// mpv `lavfi-complex` graph that plays all given audio tracks at once. Empty for fewer than two.
std::string build_mix_graph(const std::vector<int64_t>& audio_track_ids);
// Names of audio tracks: AUDIO-CONTRACT.md of instant-replay. `handler` alone decides what a track is.
struct TrackName {
    std::string label;   // for the user: "Микрофон 1", "Discord", "Дорожка 2: Chat"
    bool mix = false;    // already the sum of the other tracks, must not be added to them
};
TrackName describe_track(size_t index, const std::string& handler, const std::string& title);
}  // namespace ps
