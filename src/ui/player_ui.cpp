#include "ui/player_ui.h"

#include <imgui.h>

#include <algorithm>
#include <cmath>
#include <format>

#include "app/log.h"
#include "platform/platform.h"

namespace ps {
namespace {
constexpr auto kPanelTime = std::chrono::milliseconds(2000);
constexpr auto kToastTime = std::chrono::milliseconds(1200);
constexpr auto kErrorTime = std::chrono::milliseconds(6000);
constexpr ImU32 kAccent = IM_COL32(90, 160, 255, 255);

// Segoe MDL2 Assets
constexpr const char* kPlay = "\uE768";
constexpr const char* kPause = "\uE769";
constexpr const char* kPrevious = "\uE892";
constexpr const char* kNext = "\uE893";
constexpr const char* kRepeatAll = "\uE8EE";
constexpr const char* kRepeatOne = "\uE8ED";
constexpr const char* kShuffle = "\uE8B1";
constexpr const char* kVolume = "\uE767";
constexpr const char* kFullscreen = "\uE740";
constexpr const char* kWindowed = "\uE73F";

int ms_until(Clock::time_point t) {
    return int(std::ceil(std::chrono::duration<double, std::milli>(t - Clock::now()).count()));
}
}  // namespace

std::string format_time(double seconds, bool with_hours) {
    const int64_t s = std::isfinite(seconds) ? int64_t(std::max(0.0, seconds)) : 0;
    if (with_hours) return std::format("{}:{:02}:{:02}", s / 3600, s / 60 % 60, s % 60);
    return std::format("{}:{:02}", s / 60, s % 60);
}

void PlayerUi::load_fonts() {
    ImGuiIO& io = ImGui::GetIO();
    std::error_code ec;
    const std::string text = platform::ui_font_path(), icons = platform::icon_font_path();
    if (!std::filesystem::exists(to_path(text), ec) || !io.Fonts->AddFontFromFileTTF(text.c_str())) {
        log::warn("UI font not found: {}", text);
        io.Fonts->AddFontDefault();
    }
    if (std::filesystem::exists(to_path(icons), ec)) {
        ImFontConfig cfg;
        cfg.MergeMode = true;
        cfg.GlyphOffset.y = 3.f;
        icons_ = io.Fonts->AddFontFromFileTTF(icons.c_str(), 0.f, &cfg) != nullptr;
    }
}

void PlayerUi::set_scale(float scale) {
    scale_ = scale;
    ImGuiStyle style;
    ImGui::StyleColorsDark(&style);
    style.FontSizeBase = 17.f;
    style.WindowRounding = style.PopupRounding = 8.f;
    style.FrameRounding = style.GrabRounding = 5.f;
    style.WindowBorderSize = 0.f;
    style.ItemSpacing = {8.f, 6.f};
    style.Colors[ImGuiCol_Button] = {0, 0, 0, 0};
    style.Colors[ImGuiCol_ButtonHovered] = {1, 1, 1, 0.16f};
    style.Colors[ImGuiCol_ButtonActive] = {1, 1, 1, 0.28f};
    style.Colors[ImGuiCol_FrameBg] = {1, 1, 1, 0.14f};
    style.Colors[ImGuiCol_FrameBgHovered] = {1, 1, 1, 0.20f};
    style.Colors[ImGuiCol_FrameBgActive] = {1, 1, 1, 0.24f};
    style.ScaleAllSizes(scale);
    style.FontScaleDpi = scale;
    ImGui::GetStyle() = style;
}

void PlayerUi::poke() { show_until_ = Clock::now() + kPanelTime; }
void PlayerUi::hide() {
    if (!dragging_) show_until_ = {};
    held_ = false;
}
void PlayerUi::toast(std::string text, bool is_error) {
    toast_ = std::move(text);
    toast_error_ = is_error;
    toast_until_ = Clock::now() + (is_error ? kErrorTime : kToastTime);
}

bool PlayerUi::visible() const {
    const auto now = Clock::now();
    return held_ || dragging_ || now < show_until_ || !toast_.empty();
}
int PlayerUi::next_change_ms() const {
    int next = -1;
    auto add = [&](int ms) { ms = std::max(ms, 1); next = next < 0 ? ms : std::min(next, ms); };
    if (!held_ && !dragging_ && show_until_ != Clock::time_point{}) add(ms_until(show_until_));
    if (!toast_.empty()) add(ms_until(toast_until_));
    return next;
}

UiActions PlayerUi::draw(const UiInput& in) {
    UiActions out;
    const auto now = Clock::now();
    if (now >= toast_until_) toast_.clear();
    if (now >= show_until_) show_until_ = {};

    if (!in.has_file) {
        const ImVec2 size = ImGui::GetIO().DisplaySize;
        ImGui::SetNextWindowPos({size.x / 2, size.y / 2}, 0, {0.5f, 0.5f});
        ImGui::Begin("##empty", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoBackground |
                                             ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoSavedSettings);
        ImGui::TextDisabled("Перетащите видео сюда или нажмите");
        ImGui::SameLine();
        out.open = ImGui::Button("Открыть (Ctrl+O)");
        ImGui::End();
        held_ = false;
    } else if (held_ || dragging_ || show_until_ != Clock::time_point{}) {
        draw_panel(in, out);
    } else if (in.fullscreen) {
        ImGui::SetMouseCursor(ImGuiMouseCursor_None);
    }
    if (!toast_.empty()) draw_toast();
    return out;
}

void PlayerUi::draw_messages() {
    if (Clock::now() >= toast_until_) toast_.clear();
    held_ = false;
    show_until_ = {};
    if (!toast_.empty()) draw_toast();
}

void PlayerUi::draw_seek_bar(const UiInput& in, UiActions& out, float width) {
    const float height = 20.f * scale_;
    const ImVec2 p = ImGui::GetCursorScreenPos();
    ImGui::InvisibleButton("##seek", {width, height});
    const bool hovered = ImGui::IsItemHovered();
    const double duration = in.state.duration;
    const bool can_seek = in.state.loaded && duration > 0;
    const double at_mouse =
        std::clamp(double((ImGui::GetIO().MousePos.x - p.x) / width), 0.0, 1.0) * duration;

    if (can_seek && ImGui::IsItemActive()) {
        if (!dragging_ || at_mouse != drag_time_) out.seek_fast = at_mouse;
        dragging_ = true;
        drag_time_ = at_mouse;
    } else if (dragging_) {
        dragging_ = false;
        drag_released_ = Clock::now();
        if (can_seek) out.seek_exact = drag_time_;
    }
    // Right after release mpv still reports the old position: keep the handle where it was dropped.
    const bool settling = ms_since(drag_released_) < 300 && std::abs(in.state.time - drag_time_) > 0.1;
    const double shown = dragging_ || settling ? drag_time_ : in.state.time;
    const float k = can_seek ? float(std::clamp(shown / duration, 0.0, 1.0)) : 0.f;

    const float thick = (hovered || dragging_ ? 6.f : 4.f) * scale_;
    const float y = p.y + height / 2;
    ImDrawList* d = ImGui::GetWindowDrawList();
    d->AddRectFilled({p.x, y - thick / 2}, {p.x + width, y + thick / 2}, IM_COL32(255, 255, 255, 70), thick / 2);
    if (k > 0) d->AddRectFilled({p.x, y - thick / 2}, {p.x + width * k, y + thick / 2}, kAccent, thick / 2);
    if (can_seek && (hovered || dragging_)) d->AddCircleFilled({p.x + width * k, y}, 7.f * scale_, kAccent);
    if (can_seek && (hovered || dragging_))
        ImGui::SetTooltip("%s", format_time(at_mouse, duration >= 3600).c_str());
}

void PlayerUi::draw_panel(const UiInput& in, UiActions& out) {
    const ImVec2 display = ImGui::GetIO().DisplaySize;
    const float margin = 14.f * scale_, height = 78.f * scale_;
    ImGui::SetNextWindowPos({0, display.y - height});
    ImGui::SetNextWindowSize({display.x, height});
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(margin, 6.f * scale_));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 0.f);
    ImGui::SetNextWindowBgAlpha(0.72f);
    ImGui::Begin("##panel", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove |
                                         ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoNav);
    ImGui::PopStyleVar(2);

    draw_seek_bar(in, out, ImGui::GetContentRegionAvail().x);
    // One height for buttons, text and the slider, so that the whole row shares a baseline.
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding,
                        ImVec2(6.f * scale_, (32.f * scale_ - ImGui::GetFontSize()) / 2));

    auto button = [&](const char* icon, const char* fallback, const char* id, const char* tip) {
        const bool pressed = ImGui::Button(std::format("{}##{}", icons_ ? icon : fallback, id).c_str(),
                                           {36.f * scale_, 32.f * scale_});
        ImGui::SetItemTooltip("%s", tip);
        ImGui::SameLine();
        return pressed;
    };
    out.previous = button(kPrevious, "|<", "prev", "Предыдущий файл (PgUp)");
    const bool playing = !in.state.paused && !in.state.eof;
    out.toggle_pause = button(playing ? kPause : kPlay, playing ? "||" : ">", "play", "Пауза (Пробел)");
    out.next = button(kNext, ">|", "next", "Следующий файл (PgDn)");

    // Modes: dim while off, coloured while on.
    auto mode = [&](bool on, const char* icon, const char* fallback, const char* id, const char* tip) {
        ImGui::PushStyleColor(ImGuiCol_Text, on ? kAccent : IM_COL32(255, 255, 255, 120));
        const bool pressed = ImGui::Button(std::format("{}##{}", icons_ ? icon : fallback, id).c_str(),
                                           {36.f * scale_, 32.f * scale_});
        ImGui::PopStyleColor();
        ImGui::SetItemTooltip("%s", tip);
        ImGui::SameLine();
        return pressed;
    };
    const bool one = in.repeat == Repeat::One;
    if (mode(in.repeat != Repeat::Off, one ? kRepeatOne : kRepeatAll, one ? "R1" : "R", "repeat",
             one ? "Повтор: один файл (R)" : in.repeat == Repeat::Folder ? "Повтор: вся папка (R)" : "Повтор: выключен (R)"))
        out.repeat = next_repeat(in.repeat);
    if (mode(in.shuffle, kShuffle, "S", "shuffle", in.shuffle ? "Файлы вперемешку (S)" : "Файлы по порядку (S)"))
        out.shuffle = !in.shuffle;

    const bool hours = in.state.duration >= 3600;
    ImGui::AlignTextToFramePadding();
    ImGui::Text("%s / %s", format_time(dragging_ ? drag_time_ : in.state.time, hours).c_str(),
                format_time(in.state.duration, hours).c_str());

    // Right side: tracks, speed, volume, fullscreen.
    std::string track;
    if (in.state.audio.size() > 1) {
        track = "Все дорожки";
        for (const auto& t : in.state.audio)
            if (t.id == in.state.audio_id) track = t.label;
    }
    const std::string speed = std::format("{}x", in.speed);
    const ImGuiStyle& style = ImGui::GetStyle();
    auto text_button_width = [&](const std::string& s) {
        return ImGui::CalcTextSize(s.c_str()).x + style.FramePadding.x * 2 + style.ItemSpacing.x;
    };
    float right = text_button_width(speed) + 24.f * scale_ + style.ItemSpacing.x * 2 + 36.f * scale_;
    if (!track.empty()) right += text_button_width(track);
    ImGui::SameLine();
    // In a narrow window the volume slider gives up its place first.
    const float slider = std::clamp(display.x - margin - ImGui::GetCursorPosX() - right, 30.f * scale_, 110.f * scale_);
    right += slider;
    ImGui::SetCursorPosX(std::max(ImGui::GetCursorPosX(), display.x - margin - right));

    if (!track.empty()) {
        if (ImGui::Button((track + "##tracks").c_str(), {0, 32.f * scale_})) ImGui::OpenPopup("tracks");
        ImGui::SetItemTooltip("Аудиодорожка");
        ImGui::SameLine();
        if (ImGui::BeginPopup("tracks")) {
            if (ImGui::MenuItem("Все дорожки", nullptr, in.state.audio_id == 0)) out.audio = 0;
            ImGui::Separator();
            for (const auto& t : in.state.audio)
                if (ImGui::MenuItem(std::format("{}##{}", t.label, t.id).c_str(), nullptr, in.state.audio_id == t.id))
                    out.audio = t.id;
            ImGui::EndPopup();
        }
    }
    if (ImGui::Button((speed + "##speed").c_str(), {0, 32.f * scale_})) ImGui::OpenPopup("speed");
    ImGui::SetItemTooltip("Скорость ([ и ])");
    ImGui::SameLine();
    if (ImGui::BeginPopup("speed")) {
        for (double s : {0.25, 0.5, 1.0, 1.5, 2.0, 4.0})
            if (ImGui::MenuItem(std::format("{}x", s).c_str(), nullptr, s == in.speed)) out.speed = s;
        ImGui::EndPopup();
    }

    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted(icons_ ? kVolume : "");
    ImGui::SameLine();
    ImGui::SetNextItemWidth(slider);
    float v = in.volume;
    if (ImGui::SliderFloat("##volume", &v, 0.f, 100.f, "%.0f%%", ImGuiSliderFlags_NoInput | ImGuiSliderFlags_AlwaysClamp))
        out.volume = std::round(v);
    ImGui::SameLine();
    out.fullscreen = button(in.fullscreen ? kWindowed : kFullscreen, "[ ]", "full", "Полный экран (F)");

    ImGui::PopStyleVar();
    held_ = ImGui::IsWindowHovered(ImGuiHoveredFlags_AllowWhenBlockedByActiveItem | ImGuiHoveredFlags_AllowWhenBlockedByPopup) ||
            ImGui::IsPopupOpen("tracks") || ImGui::IsPopupOpen("speed") || ImGui::IsAnyItemActive();
    ImGui::End();
}

void PlayerUi::draw_toast() {
    const float pad = 16.f * scale_;
    ImGui::SetNextWindowPos({pad, pad});
    ImGui::SetNextWindowBgAlpha(0.72f);
    ImGui::Begin("##toast", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_AlwaysAutoResize |
                                         ImGuiWindowFlags_NoInputs | ImGuiWindowFlags_NoSavedSettings);
    if (toast_error_) ImGui::PushStyleColor(ImGuiCol_Text, IM_COL32(255, 140, 130, 255));
    ImGui::TextUnformatted(toast_.c_str());
    if (toast_error_) ImGui::PopStyleColor();
    ImGui::End();
}

}  // namespace ps
