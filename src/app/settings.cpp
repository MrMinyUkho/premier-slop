#include "app/settings.h"

#include <algorithm>
#include <cctype>
#include <charconv>
#include <format>
#include <fstream>
#include <iterator>
#include <optional>

#include "app/util.h"

namespace ps {
namespace {
std::optional<std::string_view> raw_value(std::string_view json, std::string_view key) {
    const std::string quoted = std::format("\"{}\"", key);
    size_t p = json.find(quoted);
    if (p == json.npos) return {};
    p = json.find_first_not_of(" \t\r\n", p + quoted.size());
    if (p == json.npos || json[p] != ':') return {};
    p = json.find_first_not_of(" \t\r\n", p + 1);
    if (p == json.npos) return {};
    const size_t end = json.find_first_of(" \t\r\n,}", p);
    return json.substr(p, end == json.npos ? end : end - p);
}
void read(std::string_view json, std::string_view key, bool& out) {
    if (auto v = raw_value(json, key)) {
        if (*v == "true") out = true;
        else if (*v == "false") out = false;
    }
}
// Only plain identifiers, so escapes are not needed.
void read(std::string_view json, std::string_view key, std::string& out) {
    if (auto v = raw_value(json, key); v && v->size() > 2 && v->front() == '"' && v->back() == '"' &&
        std::all_of(v->begin() + 1, v->end() - 1, [](char c) { return std::isalnum(static_cast<unsigned char>(c)) || c == '_'; }))
        out = v->substr(1, v->size() - 2);
}
template <class T>
void read(std::string_view json, std::string_view key, T& out, T lo, T hi) {
    if (auto v = raw_value(json, key)) {
        T n{};
        const auto r = std::from_chars(v->data(), v->data() + v->size(), n);
        if (r.ec == std::errc{} && r.ptr == v->data() + v->size() && n >= lo && n <= hi) out = n;
    }
}
constexpr const char* kRepeat[] = {"off", "one", "folder"};
}  // namespace

Settings Settings::parse(const std::string& json) {
    Settings s;
    read(json, "volume", s.volume, 0.f, 100.f);
    read(json, "single_instance", s.single_instance);
    std::string repeat;
    read(json, "repeat", repeat);
    for (int i = 0; i < 3; ++i)
        if (repeat == kRepeat[i]) s.repeat = Repeat(i);
    read(json, "shuffle", s.shuffle);
    read(json, "window_w", s.window_w, 320, 16384);
    read(json, "window_h", s.window_h, 180, 16384);
    read(json, "maximized", s.maximized);
    ExportSettings& e = s.exporting;
    read(json, "audio_only", e.audio_only);
    read(json, "codec", e.codec);
    read(json, "renderer", e.renderer);
    read(json, "quality", e.quality, 0, 2);
    read(json, "copy_video", e.copy_video);
    read(json, "audio_format", e.audio_format);
    return s;
}

std::string Settings::to_json() const {
    return std::format(
        "{{\n  \"volume\": {},\n  \"single_instance\": {},\n  \"repeat\": \"{}\",\n  \"shuffle\": {},\n"
        "  \"window_w\": {},\n  \"window_h\": {},\n  \"maximized\": {},\n"
        "  \"audio_only\": {},\n  \"codec\": \"{}\",\n  \"renderer\": \"{}\",\n  \"quality\": {},\n  \"copy_video\": {},\n  \"audio_format\": \"{}\"\n}}\n",
        volume, single_instance, kRepeat[int(repeat)], shuffle, window_w, window_h, maximized,
        exporting.audio_only, exporting.codec, exporting.renderer, exporting.quality, exporting.copy_video, exporting.audio_format);
}

Settings Settings::load(const std::string& path) {
    std::ifstream in(to_path(path), std::ios::binary);
    return parse(std::string(std::istreambuf_iterator<char>(in), {}));
}

bool Settings::save(const std::string& path) const {
    const auto target = to_path(path);
    auto tmp = target;
    tmp += ".tmp";
    std::error_code ec;
    std::filesystem::create_directories(target.parent_path(), ec);
    {
        std::ofstream out(tmp, std::ios::binary);
        out << to_json();
        out.flush();
        if (!out) return false;
    }
    std::filesystem::rename(tmp, target, ec);
    return !ec;
}

}  // namespace ps
