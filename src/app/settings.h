#pragma once
#include <string>

namespace ps {

enum class Repeat { Off, One, Folder };

struct ExportSettings {
    bool audio_only = false;
    std::string codec = "h264";      // or "hevc", "av1"
    std::string renderer = "auto";   // or "nvenc", "amf", "qsv", "cpu"
    int quality = 0;                 // 0 high, 1 medium, 2 small
    bool copy_video = true;          // keep the video as it is when only the sound was changed
    std::string audio_format = "m4a";  // or "mp3"; for audio_only
    bool operator==(const ExportSettings&) const = default;
};

struct Settings {
    float volume = 100.f;       // 0..100
    bool single_instance = true;
    Repeat repeat = Repeat::Off;  // "off", "one", "folder"
    bool shuffle = false;       // files of the folder in random order
    int window_w = 1280;
    int window_h = 720;
    bool maximized = false;
    ExportSettings exporting;

    // Flat JSON object. Unknown keys and broken values are ignored, defaults stay in place.
    static Settings parse(const std::string& json);
    std::string to_json() const;

    static Settings load(const std::string& path);
    bool save(const std::string& path) const;
};

}  // namespace ps
