#pragma once
#include <string>

namespace ps {
// Used for the folder list, the open dialog and Windows file associations.
inline constexpr const char* kVideoExtensions[] = {
    "mp4", "mkv", "mov", "webm", "avi", "m4v", "ts", "m2ts", "mts",
    "wmv", "flv", "mpg", "mpeg", "3gp", "ogv", "vob",
};

inline bool is_video_extension(std::string ext) {  // with or without the dot
    if (!ext.empty() && ext[0] == '.') ext.erase(0, 1);
    for (char& c : ext)
        if (c >= 'A' && c <= 'Z') c = char(c - 'A' + 'a');
    for (const char* e : kVideoExtensions)
        if (ext == e) return true;
    return false;
}
}  // namespace ps
