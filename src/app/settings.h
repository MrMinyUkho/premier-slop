#pragma once
#include <string>

namespace ps {

struct Settings {
    float volume = 100.f;       // 0..100
    bool single_instance = true;
    bool mix_audio = true;      // play all audio tracks at once
    int window_w = 1280;
    int window_h = 720;
    bool maximized = false;
    std::string encoder = "auto";  // or an FFmpeg encoder name
    int quality = 0;            // of the export: 0 high, 1 medium, 2 small

    // Flat JSON object. Unknown keys and broken values are ignored, defaults stay in place.
    static Settings parse(const std::string& json);
    std::string to_json() const;

    static Settings load(const std::string& path);
    bool save(const std::string& path) const;
};

}  // namespace ps
