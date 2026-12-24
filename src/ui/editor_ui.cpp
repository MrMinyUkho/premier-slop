#include "ui/editor_ui.h"

#include <imgui.h>

#include <algorithm>
#include <cmath>
#include <format>

namespace ps {
namespace {
constexpr ImU32 kAccent = IM_COL32(90, 160, 255, 255);
constexpr const char* kQuality[] = {"Высокое качество", "Среднее качество", "Маленький файл"};
constexpr struct { const char *id, *label; } kAudioFormats[] = {{"m4a", "M4A (AAC)"}, {"mp3", "MP3"}};
constexpr ImU32 kWorks = IM_COL32(95, 200, 120, 255), kMissing = IM_COL32(120, 120, 120, 255);
}

std::string format_time_ms(int64_t us) {
    const int64_t ms = (std::max<int64_t>(0, us) + 500) / 1000, s = ms / 1000;
    if (s >= 3600) return std::format("{}:{:02}:{:02}.{:03}", s / 3600, s / 60 % 60, s % 60, ms % 1000);
    return std::format("{}:{:02}.{:03}", s / 60, s % 60, ms % 1000);
}

void EditorUi::reset() {
    mode_ = Mode::None;
    edge_.reset();
    from_ = length_ = 0;
    last_cursor_ = -1;
    key_.reset();
    active_track_ = 0;
    lane_mode_ = Mode::None;
    reset_gain_.reset();
    drawing_ = false;
    select_mask({});
    row_mode_ = RowMode::None;
    video_mode_ = VideoMode::None;
}

float EditorUi::lane_height(size_t tracks, float window_height) const {
    if (!tracks) return 0;
    // Many tracks share at most 45% of the window.
    return std::clamp(window_height * 0.45f / float(tracks), 22.f * scale_, 46.f * scale_);
}

int64_t EditorUi::to_t(float x, int64_t duration) const {
    return std::clamp(int64_t(from_ + double(x - view_x_) / view_w_ * length_), int64_t(0), duration);
}

EditorActions EditorUi::draw(const EditorView& in) {
    EditorActions out;
    const ImVec2 display = ImGui::GetIO().DisplaySize;
    const float full = in.ready ? height(in.project, display.y) : height(0, display.y);
    if (mask_ && *mask_ >= in.project.masks.size()) select_mask({});
    if (in.ready) draw_video(in, out);
    ImGui::SetNextWindowPos({0, display.y - full});
    ImGui::SetNextWindowSize({display.x, full});
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(14.f * scale_, 8.f * scale_));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 0.f);
    ImGui::Begin("##editor", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove |
                                          ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoNav |
                                          ImGuiWindowFlags_NoScrollWithMouse);
    ImGui::PopStyleVar(2);
    if (in.ready) {
        draw_timeline(in, out);
        draw_mask_rows(in, out);
        draw_lanes(in, out);
        draw_buttons(in, out);
    } else {
        ImGui::TextDisabled("Открываю...");
    }
    ImGui::End();
    if (in.exporting.state != ExportView::State::None) draw_export(in, out);
    return out;
}

void EditorUi::draw_timeline(const EditorView& in, EditorActions& out) {
    const float room = ImGui::GetContentRegionAvail().x;
    const float header = in.project.tracks.empty() && in.project.masks.empty() ? 0.f : std::min(210.f * scale_, room * 0.35f);
    ImGui::SetCursorPosX(ImGui::GetCursorPosX() + header);
    const float width = room - header, ruler = 20.f * scale_, bar = 60.f * scale_;
    const ImVec2 p = ImGui::GetCursorScreenPos();
    const ImGuiIO& io = ImGui::GetIO();
    const double total = double(std::max<int64_t>(1, in.project.duration));
    if (length_ <= 0 || length_ > total) length_ = total;
    // Keep a moving cursor in view.
    view_x_ = p.x;
    view_w_ = width;
    if (in.cursor != last_cursor_ && !dragging()) {
        if (double(in.cursor) < from_ || double(in.cursor) > from_ + length_) from_ = double(in.cursor) - length_ * 0.1;
        last_cursor_ = in.cursor;
    }

    ImGui::InvisibleButton("##timeline", {width, ruler + bar}, ImGuiButtonFlags_MouseButtonLeft | ImGuiButtonFlags_MouseButtonMiddle);
    const bool hovered = ImGui::IsItemHovered();
    const float mouse = io.MousePos.x;
    const float lanes = lane_height(in.project.tracks.size(), io.DisplaySize.y) * float(in.project.tracks.size()) +
                        mask_height(in.project.masks.size(), io.DisplaySize.y) * float(in.project.masks.size());
    const bool over_axis = ImGui::IsWindowHovered(ImGuiHoveredFlags_AllowWhenBlockedByActiveItem) && mouse >= p.x &&
                           io.MousePos.y < p.y + ruler + bar + lanes;
    if (over_axis && io.MouseWheel != 0.f) {
        if (io.KeyShift) {
            from_ -= io.MouseWheel * length_ * 0.1;
        } else {
            const double at = from_ + (mouse - p.x) / width * length_;
            const double next = std::clamp(length_ * std::pow(0.8, double(io.MouseWheel)), std::min(total, 200'000.0), total);
            from_ = at - (at - from_) * next / length_;
            length_ = next;
        }
    }
    if (mode_ == Mode::Pan || lane_mode_ == Mode::Pan || row_mode_ == RowMode::Pan) from_ -= io.MouseDelta.x / width * length_;
    from_ = std::clamp(from_, 0.0, total - length_);
    auto to_t = [&](float x) { return this->to_t(x, in.project.duration); };

    // ---- mouse
    const Segments& segs = in.project.segments;
    const float reach = 7.f * scale_;
    std::optional<EditorActions::EdgeDrag> near;
    if (hovered && io.MousePos.y > p.y + ruler) {
        float best = reach;
        for (size_t i = 0; i < segs.size(); ++i) {
            for (const Edge e : {Edge::In, Edge::Out}) {
                const int64_t t = e == Edge::In ? segs[i].src_in : segs[i].src_out;
                const float x = to_x(t), d = std::abs(mouse - x);
                // On a shared border the mouse picks the piece it is over.
                const bool inside = e == Edge::In ? mouse >= x : mouse < x;
                if (d < best || (d == best && inside)) {
                    const bool shared = e == Edge::In ? (i > 0 && segs[i - 1].src_out == t)
                                                      : (i + 1 < segs.size() && segs[i + 1].src_in == t);
                    if (shared && !inside) continue;
                    best = d;
                    near = {i, e, t};
                }
            }
        }
    }
    if (ImGui::IsItemActivated()) {
        key_.reset();
        mask_focus_ = false;
        press_x_ = mouse;
        edge_ = near;
        if (ImGui::IsMouseClicked(ImGuiMouseButton_Middle)) mode_ = Mode::Pan;
        else mode_ = near ? Mode::Pressed : Mode::Scrub;
        if (mode_ == Mode::Pressed) grab_offset_ = edge_->t - to_t(mouse);
        if (mode_ == Mode::Scrub) {
            for (size_t i = 0; i < segs.size(); ++i)
                if (to_t(mouse) >= segs[i].src_in && to_t(mouse) < segs[i].src_out) out.select = i;
            out.seek = to_t(mouse);
        }
    } else if (ImGui::IsItemActive()) {
        if (mode_ == Mode::Pressed && std::abs(mouse - press_x_) > 3.f * scale_) mode_ = Mode::Edge;
        if (mode_ == Mode::Scrub && io.MouseDelta.x != 0.f) out.seek = to_t(mouse);
        if (mode_ == Mode::Edge) {
            int64_t t = to_t(mouse) + grab_offset_;
            if (std::abs(to_x(in.cursor) - to_x(t)) < reach) t = in.cursor;  // sticks to the cursor
            edge_->t = t;
            out.drag = edge_;
        }
    } else if (mode_ != Mode::None) {
        if (mode_ == Mode::Edge) out.drop = true;
        if (mode_ == Mode::Pressed) {  // a click without movement
            out.select = edge_->index;
            out.seek = to_t(mouse);
        }
        mode_ = Mode::None;
        edge_.reset();
    }
    if (near || mode_ == Mode::Edge || mode_ == Mode::Pressed) ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeEW);

    // ---- picture
    ImDrawList* d = ImGui::GetWindowDrawList();
    const float top = p.y + ruler, bottom = top + bar;
    d->PushClipRect(p, {p.x + width, bottom + 2}, true);
    static constexpr double steps[] = {0.01, 0.02, 0.05, 0.1, 0.2, 0.5, 1, 2, 5, 10, 15, 30, 60, 120, 300, 600, 1800, 3600};
    double step = 7200;
    for (double s : steps) if (s * 1e6 / length_ * width >= 80.f * scale_) { step = s; break; }
    for (int64_t k = int64_t(from_ / (step * 1e6)); double(k) * step * 1e6 <= from_ + length_; ++k) {
        const float x = to_x(int64_t(double(k) * step * 1e6));
        d->AddLine({x, p.y + ruler * 0.7f}, {x, top}, IM_COL32(255, 255, 255, 90));
        std::string label = format_time_ms(int64_t(double(k) * step * 1e6));
        label.resize(label.size() - (step >= 1 ? 4 : step >= 0.1 ? 2 : 1));
        d->AddText({x + 4.f * scale_, p.y - 2.f * scale_}, IM_COL32(255, 255, 255, 130), label.c_str());
    }
    d->AddRectFilled({to_x(0), top}, {to_x(in.project.duration), bottom}, IM_COL32(255, 255, 255, 14), 5.f * scale_);
    for (size_t i = 0; i < segs.size(); ++i) {
        const ImVec2 a{to_x(segs[i].src_in), top}, b{std::max(to_x(segs[i].src_out), a.x + 1), bottom};
        const bool sel = in.selected == i;
        d->AddRectFilled({a.x + 0.5f, a.y}, {b.x - 0.5f, b.y}, sel ? IM_COL32(64, 112, 180, 255) : IM_COL32(52, 74, 104, 255), 5.f * scale_);
        if (sel) d->AddRect({a.x + 1, a.y + 1}, {b.x - 1, b.y - 1}, kAccent, 5.f * scale_, 1.5f * scale_);
        for (const float x : {a.x + 4.f * scale_, b.x - 4.f * scale_})
            if (b.x - a.x > 18.f * scale_)
                d->AddLine({x, top + bar * 0.35f}, {x, bottom - bar * 0.35f}, IM_COL32(255, 255, 255, 110), 2.f * scale_);
        const std::string label = format_time_ms(segs[i].length());
        const ImVec2 size = ImGui::CalcTextSize(label.c_str());
        if (b.x - a.x > size.x + 24.f * scale_)
            d->AddText({std::max(a.x, p.x) + 12.f * scale_, top + (bar - size.y) / 2}, IM_COL32(255, 255, 255, 170), label.c_str());
    }
    const float x = to_x(in.cursor);
    d->AddLine({x, p.y + ruler * 0.4f}, {x, bottom}, IM_COL32(255, 255, 255, 255), 2.f * scale_);
    d->AddTriangleFilled({x - 6.f * scale_, p.y + ruler * 0.4f}, {x + 6.f * scale_, p.y + ruler * 0.4f},
                         {x, p.y + ruler}, IM_COL32(255, 255, 255, 255));
    d->PopClipRect();
}

// ---------------------------------------------------------------- audio tracks

float level_to_height(float db) { return db <= kMinDb ? 0.f : std::cbrt(std::pow(10.f, std::min(db, kMaxDb) / 20.f) / 10.f); }
float height_to_level(float h) {
    h = std::clamp(h, 0.f, 1.f);
    return h <= 0 ? kMinDb : std::max(kMinDb, 20.f * std::log10(10.f * h * h * h));
}

namespace {
std::string format_db(float db) { return db <= kMinDb ? "Без звука" : std::abs(db) < 0.05f ? "0.0 дБ" : std::format("{:+.1f} дБ", db); }
bool audible(const Project& p, size_t i) {
    const bool solo = std::any_of(p.tracks.begin(), p.tracks.end(), [](const AudioTrack& t) { return t.solo; });
    return !p.tracks[i].mute && (!solo || p.tracks[i].solo);
}
}  // namespace

std::optional<EditorActions::TrackEdit> EditorUi::add_key(const Project& p, int64_t cursor) {
    if (p.tracks.empty()) return {};
    active_track_ = std::min(active_track_, p.tracks.size() - 1);
    AudioTrack t = p.tracks[active_track_];
    const size_t before = t.keys.size();
    const size_t i = set_key(t.keys, {cursor, envelope_db(t.keys, cursor), Interp::Linear});
    if (t.keys.size() == before) t = p.tracks[active_track_];  // there is one already: only select it
    key_ = {active_track_, i};
    return EditorActions::TrackEdit{active_track_, std::move(t)};
}
std::optional<EditorActions::TrackEdit> EditorUi::delete_key(const Project& p) {
    const auto k = key_;
    key_.reset();
    if (!k || k->track >= p.tracks.size() || k->index >= p.tracks[k->track].keys.size()) return {};
    AudioTrack t = p.tracks[k->track];
    t.keys.erase(t.keys.begin() + ptrdiff_t(k->index));
    return EditorActions::TrackEdit{k->track, std::move(t)};
}

void EditorUi::draw_track_header(const EditorView& in, EditorActions& out, size_t i, float width, float height) {
    const AudioTrack& t = in.project.tracks[i];
    const ImVec2 p = ImGui::GetCursorScreenPos();
    const bool two_rows = height >= 40.f * scale_;
    const float row = two_rows ? (height - 6.f * scale_) / 2 : height - 4.f * scale_, button = 22.f * scale_;
    const std::string name = i < in.track_names.size() ? in.track_names[i] : std::format("Дорожка {}", i + 1);
    ImDrawList* d = ImGui::GetWindowDrawList();
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(2.f * scale_, std::max(0.f, (row - ImGui::GetFontSize()) / 2)));

    auto toggle = [&](const char* text, const char* tip, bool on, ImU32 color, float x) {
        ImGui::SetCursorScreenPos({x, p.y + 1.f * scale_});
        ImGui::PushStyleColor(ImGuiCol_Button, on ? color : IM_COL32(255, 255, 255, 24));
        if (on) ImGui::PushStyleColor(ImGuiCol_ButtonHovered, color);
        const bool pressed = ImGui::Button(text, {button, row});
        ImGui::PopStyleColor(on ? 2 : 1);
        ImGui::SetItemTooltip("%s", tip);
        return pressed;
    };
    const float right = p.x + width - 10.f * scale_;
    if (toggle("M", "Выключить дорожку", t.mute, IM_COL32(190, 70, 60, 255), right - button * 2 - 3.f * scale_)) {
        out.track = {i, t};
        out.track->track.mute = !t.mute;
        out.commit_track = true;
    }
    if (toggle("S", "Слушать только эту дорожку", t.solo, IM_COL32(180, 140, 30, 255), right - button)) {
        out.track = {i, t};
        out.track->track.solo = !t.solo;
        out.commit_track = true;
    }

    const float text_right = right - button * 2 - 9.f * scale_;
    float slider_left = p.x, slider_right = right, slider_y = p.y + row + 3.f * scale_;
    if (two_rows) {
        d->PushClipRect(p, {text_right, p.y + row + 2}, true);
        d->AddText({p.x, p.y + 1.f * scale_ + (row - ImGui::GetFontSize()) / 2},
                   i == active_track_ ? IM_COL32(255, 255, 255, 235) : IM_COL32(255, 255, 255, 160), name.c_str());
        d->PopClipRect();
    } else {
        slider_right = text_right;
        slider_y = p.y + 1.f * scale_;
    }
    ImGui::SetCursorScreenPos({slider_left, slider_y});
    ImGui::SetNextItemWidth(slider_right - slider_left);
    float db = t.gain_db;
    const bool changed = ImGui::SliderFloat("##gain", &db, kMinDb, kMaxDb, format_db(t.gain_db).c_str(),
                                            ImGuiSliderFlags_NoInput | ImGuiSliderFlags_AlwaysClamp);
    if (ImGui::IsItemActivated()) active_track_ = i;
    if (ImGui::IsItemHovered() && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) reset_gain_ = i;
    if (reset_gain_ == i) db = 0;
    else if (changed && std::abs(db) < 0.7f) db = 0;  // easy to hit
    if ((changed || reset_gain_ == i) && db != t.gain_db) {
        out.track = {i, t};
        out.track->track.gain_db = db;
    }
    if (ImGui::IsItemDeactivated()) {
        if (!out.track) out.track = {i, t};
        out.commit_track = true;
        if (reset_gain_ == i) reset_gain_.reset();
    }
    ImGui::SetItemTooltip("%s\nГромкость всей дорожки, двойной щелчок возвращает 0 дБ", name.c_str());
    ImGui::PopStyleVar();
}

void EditorUi::draw_lanes(const EditorView& in, EditorActions& out) {
    const auto& tracks = in.project.tracks;
    if (tracks.empty()) return;
    const ImGuiIO& io = ImGui::GetIO();
    const float height = lane_height(tracks.size(), io.DisplaySize.y);
    const float x0 = ImGui::GetCursorScreenPos().x, header = view_x_ - x0;
    float y = ImGui::GetCursorScreenPos().y;
    ImDrawList* d = ImGui::GetWindowDrawList();
    if (key_ && (key_->track >= tracks.size() || key_->index >= tracks[key_->track].keys.size())) key_.reset();
    bool any_active = false;

    for (size_t i = 0; i < tracks.size(); ++i, y += height) {
        ImGui::PushID(int(i));
        ImGui::SetCursorScreenPos({x0, y});
        draw_track_header(in, out, i, header, height);

        const float top = y + 1.f * scale_, bottom = y + height - 2.f * scale_, span = bottom - top;
        const float pad = 4.f * scale_;  // keys at the very top and bottom stay visible
        auto to_y = [&](float db) { return bottom - pad - level_to_height(db) * (span - 2 * pad); };
        auto to_db = [&](float py) {
            const float db = height_to_level((bottom - pad - py) / (span - 2 * pad));
            return std::abs(to_y(0) - py) < 3.f * scale_ ? 0.f : db;  // sticks to 0 dB
        };
        ImGui::SetCursorScreenPos({view_x_, y});
        ImGui::InvisibleButton("##lane", {view_w_, height},
                               ImGuiButtonFlags_MouseButtonLeft | ImGuiButtonFlags_MouseButtonMiddle | ImGuiButtonFlags_MouseButtonRight);
        const bool hovered = ImGui::IsItemHovered();
        const GainKeys& keys = tracks[i].keys;

        // ---- mouse
        std::optional<size_t> near;
        if (hovered || (ImGui::IsItemActive() && lane_mode_ == Mode::None)) {
            float best = 8.f * scale_;
            for (size_t k = 0; k < keys.size(); ++k) {
                const float dist = std::hypot(io.MousePos.x - to_x(keys[k].t), io.MousePos.y - to_y(keys[k].db));
                if (dist < best) { best = dist; near = k; }
            }
        }
        if (ImGui::IsItemActivated()) {
            active_track_ = lane_ = i;
            select_mask({});
            key_moved_ = false;
            if (ImGui::IsMouseClicked(ImGuiMouseButton_Middle)) {
                lane_mode_ = Mode::Pan;
            } else if (ImGui::IsMouseClicked(ImGuiMouseButton_Right)) {
                if (near) {
                    key_ = {i, *near};
                    ImGui::OpenPopup("key");
                }
            } else if (near) {
                key_ = {i, *near};
                lane_mode_ = Mode::Key;
            } else if (io.MouseClickedCount[0] == 2) {
                // A new key: on the line if the mouse is close to it, otherwise at the level of the mouse.
                const int64_t t = to_t(io.MousePos.x, in.project.duration);
                const float line = envelope_db(keys, t);
                AudioTrack edited = tracks[i];
                const float db = std::abs(to_y(line) - io.MousePos.y) < 6.f * scale_ ? line : to_db(io.MousePos.y);
                key_ = {i, set_key(edited.keys, {t, db, Interp::Linear})};
                out.track = {i, std::move(edited)};
                lane_mode_ = Mode::Key;
                key_moved_ = true;
            } else {
                key_.reset();
                lane_mode_ = Mode::Scrub;
                out.seek = to_t(io.MousePos.x, in.project.duration);
            }
        } else if (ImGui::IsItemActive() && lane_ == i) {
            const bool moved = io.MouseDelta.x != 0.f || io.MouseDelta.y != 0.f;
            if (lane_mode_ == Mode::Scrub && io.MouseDelta.x != 0.f) out.seek = to_t(io.MousePos.x, in.project.duration);
            if (lane_mode_ == Mode::Key && key_ && moved) {
                AudioTrack edited = tracks[i];
                int64_t t = to_t(io.MousePos.x, in.project.duration);
                if (std::abs(to_x(in.cursor) - io.MousePos.x) < 5.f * scale_) t = in.cursor;
                move_key(edited.keys, key_->index, t, to_db(io.MousePos.y), in.project.duration);
                out.track = {i, std::move(edited)};
                key_moved_ = true;
            }
        } else if (lane_ == i && lane_mode_ != Mode::None) {
            if (lane_mode_ == Mode::Key && key_moved_) {
                out.track = {i, tracks[i]};
                out.commit_track = true;
            }
            lane_mode_ = Mode::None;
        }
        any_active |= ImGui::IsItemActive();

        // ---- picture
        d->PushClipRect({view_x_, top}, {view_x_ + view_w_, bottom}, true);
        d->AddRectFilled({to_x(0), top}, {to_x(in.project.duration), bottom}, IM_COL32(255, 255, 255, 10));
        const bool on = audible(in.project, i);
        const float middle = (top + bottom) / 2;
        if (in.peak) {
            const float step = std::max(1.f, std::round(scale_));
            size_t seg = 0;
            const Segments& segs = in.project.segments;
            for (float x = std::max(view_x_, to_x(0)); x < std::min(view_x_ + view_w_, to_x(in.project.duration)); x += step) {
                const int64_t a = to_t(x, in.project.duration), b = to_t(x + step, in.project.duration);
                const float env = tracks[i].gain_db + envelope_db(keys, (a + b) / 2);
                const float gain = tracks[i].gain_db <= kMinDb || env <= kMinDb ? 0.f : std::pow(10.f, std::min(env, kMaxDb) / 20.f);
                const float v = in.peak(i, a, b) * gain;
                while (seg < segs.size() && segs[seg].src_out <= a) ++seg;
                const bool kept = seg < segs.size() && segs[seg].src_in <= a;
                const float h = std::max(0.5f, std::pow(std::min(v, 1.f), 0.6f) * span / 2);  // quiet sounds stay visible
                const ImU32 color = !kept || !on ? IM_COL32(255, 255, 255, 38)
                                    : v > 1.f   ? IM_COL32(225, 110, 90, 255) : IM_COL32(84, 150, 140, 255);
                d->AddRectFilled({x, middle - h}, {x + step, middle + h}, color);
            }
        }
        // The envelope: thin until there is something in it.
        const ImU32 line = IM_COL32(255, 214, 110, keys.empty() ? 70 : on ? 235 : 110);
        const float thick = 1.5f * scale_, x_end = view_x_ + view_w_;
        ImVec2 last{view_x_, to_y(keys.empty() ? 0.f : keys[0].db)};
        for (size_t k = 0; k < keys.size(); ++k) {
            const float x = to_x(keys[k].t), ky = to_y(keys[k].db);
            const bool curve = k > 0 && keys[k - 1].interp == Interp::Linear;
            if (curve) {
                const float from = std::max(last.x, view_x_), to = std::min(x, x_end);
                ImVec2 at{from, to_y(envelope_db(keys, to_t(from, in.project.duration)))};
                if (last.x >= view_x_) at = last;
                for (float px = from + 4; px < to; px += 4) {
                    const ImVec2 next{px, to_y(envelope_db(keys, to_t(px, in.project.duration)))};
                    d->AddLine(at, next, line, thick);
                    at = next;
                }
                if (x <= x_end) d->AddLine(at, {x, ky}, line, thick);
            } else {
                d->AddLine(last, {x, last.y}, line, thick);
                d->AddLine({x, last.y}, {x, ky}, line, thick);
            }
            last = {x, ky};
        }
        if (last.x < x_end) d->AddLine(last, {x_end, last.y}, line, thick);
        for (size_t k = 0; k < keys.size(); ++k) {
            const bool selected = key_ && key_->track == i && key_->index == k;
            const ImVec2 c{to_x(keys[k].t), to_y(keys[k].db)};
            const float r = (selected || near == k ? 5.5f : 4.f) * scale_;
            if (keys[k].interp == Interp::Hold) d->AddRectFilled({c.x - r, c.y - r}, {c.x + r, c.y + r}, selected ? IM_COL32_WHITE : line);
            else d->AddCircleFilled(c, r, selected ? IM_COL32_WHITE : line);
        }
        const float cx = to_x(in.cursor);
        d->AddLine({cx, top}, {cx, bottom}, IM_COL32(255, 255, 255, 200), 1.5f * scale_);
        d->PopClipRect();

        if (near || (lane_mode_ == Mode::Key && lane_ == i)) {
            const size_t k = lane_mode_ == Mode::Key && key_ ? key_->index : *near;
            if (k < keys.size() && !ImGui::IsPopupOpen("key"))
                ImGui::SetTooltip("%s, %s", format_time_ms(keys[k].t).c_str(), format_db(keys[k].db).c_str());
        }
        if (ImGui::BeginPopup("key")) {
            if (key_ && key_->track == i && key_->index < keys.size()) {
                const size_t k = key_->index;
                AudioTrack edited = tracks[i];
                bool changed = false;
                if (ImGui::MenuItem("Плавно до следующей точки", nullptr, keys[k].interp == Interp::Linear)) {
                    edited.keys[k].interp = Interp::Linear;
                    changed = true;
                }
                if (ImGui::MenuItem("Держать до следующей точки", nullptr, keys[k].interp == Interp::Hold)) {
                    edited.keys[k].interp = Interp::Hold;
                    changed = true;
                }
                ImGui::Separator();
                if (ImGui::MenuItem("Вернуть 0 дБ")) {
                    edited.keys[k].db = 0;
                    changed = true;
                }
                if (ImGui::MenuItem("Удалить точку", "Delete")) {
                    edited.keys.erase(edited.keys.begin() + ptrdiff_t(k));
                    key_.reset();
                    changed = true;
                }
                if (changed) {
                    out.track = {i, std::move(edited)};
                    out.commit_track = true;
                }
            }
            ImGui::EndPopup();
        }
        ImGui::PopID();
    }
    if (!any_active && !ImGui::IsAnyMouseDown()) lane_mode_ = Mode::None;
    ImGui::SetCursorScreenPos({x0, y + 4.f * scale_});
}

void EditorUi::draw_buttons(const EditorView& in, EditorActions& out) {
    const float h = 32.f * scale_;
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(10.f * scale_, (h - ImGui::GetFontSize()) / 2));
    auto button = [&](const char* text, const char* tip, bool enabled = true) {
        ImGui::BeginDisabled(!enabled);
        const bool pressed = ImGui::Button(text, {0, h});
        ImGui::EndDisabled();
        ImGui::SetItemTooltip("%s", tip);
        ImGui::SameLine();
        return pressed;
    };
    out.toggle_play = button(in.playing ? "Пауза###play" : "Играть###play", "Пробел");
    out.split = button("Разрезать", "Разрезать в месте курсора (S)");
    out.remove = button("Удалить", "Удалить выбранный кусок (Delete)", in.project.segments.size() > 1);
    if (drawing_) ImGui::PushStyleColor(ImGuiCol_Button, kAccent);
    const bool was_drawing = drawing_;
    if (button("Скрыть область", "Обвести на видео то, что не должно попасть в файл (M)", in.picture.w > 0)) drawing_ = !drawing_;
    if (was_drawing) ImGui::PopStyleColor();
    out.undo = button("Отменить", "Ctrl+Z", in.can_undo);
    out.redo = button("Вернуть", "Ctrl+Y", in.can_redo);
    ImGui::AlignTextToFramePadding();
    ImGui::Text("%s", std::format("{} / {}", format_time_ms(source_to_timeline_nearest(in.project.segments, in.cursor)),
                                  format_time_ms(timeline_length(in.project.segments))).c_str());

    const bool running = in.exporting.state == ExportView::State::Running;
    const ImGuiStyle& st = ImGui::GetStyle();
    float right = st.ItemSpacing.x;
    for (const char* s : {"Экспорт", "Закрыть"}) right += ImGui::CalcTextSize(s).x + st.FramePadding.x * 2;
    ImGui::SameLine();
    ImGui::SetCursorPosX(std::max(ImGui::GetCursorPosX(), ImGui::GetWindowWidth() - 14.f * scale_ - right));
    ImGui::PushStyleColor(ImGuiCol_Button, IM_COL32(50, 105, 190, 255));
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, IM_COL32(65, 125, 215, 255));
    if (button("Экспорт", "Выбрать формат и сохранить. Ctrl+E сохраняет сразу, с прошлым выбором", !running)) {
        ImGui::OpenPopup("export panel");
        panel_open_ = true;
    }
    ImGui::PopStyleColor(2);
    out.exit = button("Закрыть", "Вернуться к просмотру (Esc)");
    ImGui::NewLine();

    ImGui::PopStyleVar();
    draw_export_panel(in, out);
}

void EditorUi::draw_export_panel(const EditorView& in, EditorActions& out) {
    const ImVec2 display = ImGui::GetIO().DisplaySize;
    const float pad = 14.f * scale_, label = 100.f * scale_;
    ImGui::SetNextWindowPos({display.x - pad, display.y - 48.f * scale_}, ImGuiCond_Always, {1, 1});
    ImGui::SetNextWindowSizeConstraints({0, 0}, {display.x - pad * 2, display.y - 56.f * scale_});
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(pad, pad));
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(10.f * scale_, 6.f * scale_));
    if (ImGui::BeginPopup("export panel")) {
        const float width = std::min(400.f * scale_, display.x - pad * 4);
        ExportSettings s = in.settings;
        const bool has_sound = !in.project.tracks.empty();
        const bool audio = s.audio_only && has_sound;

        auto tab = [&](const char* text, bool on, bool enabled) {
            ImGui::BeginDisabled(!enabled);
            if (on) ImGui::PushStyleColor(ImGuiCol_Button, kAccent);
            const bool pressed = ImGui::Button(text, {(width - ImGui::GetStyle().ItemSpacing.x) / 2, 0});
            if (on) ImGui::PopStyleColor();
            ImGui::EndDisabled();
            return pressed;
        };
        if (tab("Видео", !audio, true)) s.audio_only = false;
        ImGui::SameLine();
        if (tab("Только звук", audio, has_sound)) s.audio_only = true;
        ImGui::Spacing();

        bool dimmed = false;
        auto combo = [&](const char* name, const char* value) {
            ImGui::AlignTextToFramePadding();
            ImGui::TextUnformatted(name);
            ImGui::SameLine(pad + label);
            ImGui::SetNextItemWidth(width - label);
            ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetColorU32(dimmed ? ImGuiCol_TextDisabled : ImGuiCol_Text));
            const bool open = ImGui::BeginCombo(std::format("##{}", name).c_str(), value);
            ImGui::PopStyleColor();
            return open;
        };
        bool chose = false;
        // A line of a list with a mark and a remark on the right.
        auto item = [&](const char* text, bool selected, bool works, const std::string& remark) {
            const float dot = 4.f * scale_, h = ImGui::GetFontSize();
            ImGui::BeginDisabled(!works);
            const ImVec2 p = ImGui::GetCursorScreenPos();
            ImGui::PushID(text);
            const bool pressed = ImGui::Selectable("##item", selected);
            ImGui::PopID();
            ImGui::EndDisabled();
            ImDrawList* d = ImGui::GetWindowDrawList();
            const float right = p.x + ImGui::GetContentRegionAvail().x;
            d->AddCircleFilled({p.x + dot * 1.5f, p.y + h / 2}, dot, works ? kWorks : kMissing);
            d->AddText({p.x + dot * 4, p.y}, works ? ImGui::GetColorU32(ImGuiCol_Text) : kMissing, text);
            d->AddText({right - ImGui::CalcTextSize(remark.c_str()).x, p.y}, kMissing, remark.c_str());
            chose |= pressed;
            return pressed;
        };

        bool can_start = true;
        if (audio) {
            const char* now = kAudioFormats[0].label;
            for (const auto& f : kAudioFormats) if (s.audio_format == f.id) now = f.label;
            if (combo("Формат", now)) {
                for (const auto& f : kAudioFormats)
                    if (ImGui::Selectable(f.label, now == f.label)) s.audio_format = f.id;
                ImGui::EndCombo();
            }
            ImGui::TextDisabled("Нужен один голос? Включите у дорожки соло");
        } else {
            const bool whole = keeps_whole_video(in.project), copy = whole && s.copy_video;
            const auto& codecs = in.choices.codecs;
            can_start = !codecs.empty();
            if (codecs.empty()) {
                ImGui::TextDisabled("Проверяю, что умеет этот компьютер...");
            } else {
                size_t c = 0;
                for (size_t i = 0; i < codecs.size(); ++i) if (codecs[i].id == s.codec) c = i;
                // Without encoding these do not matter; choosing something here turns encoding on.
                dimmed = copy;
                if (combo("Кодек", codecs[c].label.c_str())) {
                    for (size_t i = 0; i < codecs.size(); ++i) {
                        std::string who;
                        for (const auto& r : codecs[i].renderers) if (r.works) who += (who.empty() ? "" : ", ") + r.label;
                        if (item(codecs[i].label.c_str(), i == c, !who.empty(), who.empty() ? "не поддерживается" : who)) s.codec = codecs[i].id;
                    }
                    ImGui::EndCombo();
                }
                const auto& renderers = codecs[c].renderers;
                const ExportChoices::Renderer *first = nullptr, *chosen = nullptr;
                for (const auto& r : renderers) {
                    if (!r.works) continue;
                    if (!first) first = &r;
                    if (r.id == s.renderer) chosen = &r;
                }
                can_start = first != nullptr;
                const std::string automatic = std::format("Авто ({})", first ? first->label : "нет");
                if (combo("Рендерер", chosen ? chosen->label.c_str() : automatic.c_str())) {
                    if (item(automatic.c_str(), !chosen, first != nullptr, "")) s.renderer = "auto";
                    for (const auto& r : renderers)
                        if (item(r.label.c_str(), &r == chosen, r.works, r.works ? "поддерживается" : "не поддерживается")) s.renderer = r.id;
                    ImGui::EndCombo();
                }
                const int q = std::clamp(s.quality, 0, 2);
                if (combo("Пресет", kQuality[q])) {
                    for (int i = 0; i < 3; ++i) if (ImGui::Selectable(kQuality[i], i == q)) { s.quality = i; chose = true; }
                    ImGui::EndCombo();
                }
                if (copy && chose) s.copy_video = false;
            }
            if (whole) {
                ImGui::Checkbox("Не перекодировать видео", &s.copy_video);
                ImGui::SetItemTooltip("Картинка не менялась, её можно скопировать без потерь.\nВыбор кодека, рендерера или пресета включает перекодирование");
            }
        }
        ImGui::Spacing();
        ImGui::PushStyleColor(ImGuiCol_Button, IM_COL32(50, 105, 190, 255));
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, IM_COL32(65, 125, 215, 255));
        ImGui::BeginDisabled(!can_start);
        if (ImGui::Button("Сохранить рядом с роликом", {width, 0})) {
            out.start_export = true;
            panel_open_ = false;
        }
        ImGui::EndDisabled();
        ImGui::PopStyleColor(2);
        if (s != in.settings) out.settings = s;
        if (!panel_open_) ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
    } else {
        panel_open_ = false;
    }
    ImGui::PopStyleVar(2);
}

void EditorUi::draw_export(const EditorView& in, EditorActions& out) {
    const ImVec2 display = ImGui::GetIO().DisplaySize;
    const float pad = 16.f * scale_, w = std::min(380.f * scale_, display.x - pad * 2);
    ImGui::SetNextWindowPos({display.x - pad, display.y - height(in.project, display.y) - pad}, 0, {1, 1});
    ImGui::SetNextWindowSize({w, 0});
    ImGui::SetNextWindowBgAlpha(0.9f);
    ImGui::Begin("##export", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings |
                                          ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoNav);
    const ExportView& e = in.exporting;
    if (e.state == ExportView::State::Running) {
        ImGui::Text("Экспорт: %s", e.encoder.c_str());
        ImGui::PushStyleColor(ImGuiCol_PlotHistogram, IM_COL32(50, 105, 190, 255));
        ImGui::ProgressBar(float(e.progress), {-1, 0}, std::format("{:.0f}%", e.progress * 100).c_str());
        ImGui::PopStyleColor();
        if (!e.note.empty()) ImGui::TextWrapped("%s", e.note.c_str());
        out.cancel_export = ImGui::Button("Отменить экспорт");
    } else {
        const bool ok = e.state == ExportView::State::Done;
        ImGui::TextWrapped("%s", ((ok ? "Готово: " : "Экспорт не удался: ") + e.text).c_str());
        if (ok && !e.note.empty()) ImGui::TextWrapped("%s", e.note.c_str());
        if (ok) {
            out.show_file = ImGui::Button("Показать в папке");
            ImGui::SameLine();
        }
        out.close_export = ImGui::Button("Скрыть");
    }
    ImGui::End();
}

}  // namespace ps
