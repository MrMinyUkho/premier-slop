#include "ui/editor_ui.h"

#include <imgui.h>

#include <algorithm>
#include <cmath>
#include <format>

namespace ps {
namespace {
constexpr ImU32 kAccent = IM_COL32(90, 160, 255, 255);
constexpr const char* kQuality[] = {"Высокое качество", "Среднее качество", "Маленький файл"};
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
}

EditorActions EditorUi::draw(const EditorView& in) {
    EditorActions out;
    const ImVec2 display = ImGui::GetIO().DisplaySize;
    ImGui::SetNextWindowPos({0, display.y - height()});
    ImGui::SetNextWindowSize({display.x, height()});
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(14.f * scale_, 8.f * scale_));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 0.f);
    ImGui::Begin("##editor", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove |
                                          ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoNav |
                                          ImGuiWindowFlags_NoScrollWithMouse);
    ImGui::PopStyleVar(2);
    if (in.ready) {
        draw_timeline(in, out);
        draw_buttons(in, out);
    } else {
        ImGui::TextDisabled("Открываю...");
    }
    ImGui::End();
    if (in.exporting.state != ExportView::State::None) draw_export(in, out);
    return out;
}

void EditorUi::draw_timeline(const EditorView& in, EditorActions& out) {
    const float width = ImGui::GetContentRegionAvail().x, ruler = 20.f * scale_, bar = 60.f * scale_;
    const ImVec2 p = ImGui::GetCursorScreenPos();
    const ImGuiIO& io = ImGui::GetIO();
    const double total = double(std::max<int64_t>(1, in.project.duration));
    if (length_ <= 0 || length_ > total) length_ = total;
    // Keep a moving cursor in view.
    if (in.cursor != last_cursor_ && mode_ == Mode::None) {
        if (double(in.cursor) < from_ || double(in.cursor) > from_ + length_) from_ = double(in.cursor) - length_ * 0.1;
        last_cursor_ = in.cursor;
    }

    ImGui::InvisibleButton("##timeline", {width, ruler + bar}, ImGuiButtonFlags_MouseButtonLeft | ImGuiButtonFlags_MouseButtonMiddle);
    const bool hovered = ImGui::IsItemHovered();
    const float mouse = io.MousePos.x;
    if (hovered && io.MouseWheel != 0.f) {
        if (io.KeyShift) {
            from_ -= io.MouseWheel * length_ * 0.1;
        } else {
            const double at = from_ + (mouse - p.x) / width * length_;
            const double next = std::clamp(length_ * std::pow(0.8, double(io.MouseWheel)), std::min(total, 200'000.0), total);
            from_ = at - (at - from_) * next / length_;
            length_ = next;
        }
    }
    if (mode_ == Mode::Pan) from_ -= io.MouseDelta.x / width * length_;
    from_ = std::clamp(from_, 0.0, total - length_);
    auto to_x = [&](int64_t t) { return p.x + float((double(t) - from_) / length_ * width); };
    auto to_t = [&](float x) { return std::clamp(int64_t(from_ + double(x - p.x) / width * length_), int64_t(0), in.project.duration); };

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
    out.undo = button("Отменить", "Ctrl+Z", in.can_undo);
    out.redo = button("Вернуть", "Ctrl+Y", in.can_redo);
    ImGui::AlignTextToFramePadding();
    ImGui::Text("%s", std::format("{} / {}", format_time_ms(source_to_timeline_nearest(in.project.segments, in.cursor)),
                                  format_time_ms(timeline_length(in.project.segments))).c_str());

    const bool running = in.exporting.state == ExportView::State::Running;
    const ImGuiStyle& st = ImGui::GetStyle();
    float right = st.ItemSpacing.x * 2;
    for (const char* s : {"Настройки", "Экспорт", "Закрыть"}) right += ImGui::CalcTextSize(s).x + st.FramePadding.x * 2;
    ImGui::SameLine();
    ImGui::SetCursorPosX(std::max(ImGui::GetCursorPosX(), ImGui::GetWindowWidth() - 14.f * scale_ - right));
    if (button("Настройки", "Качество и энкодер")) ImGui::OpenPopup("export settings");
    ImGui::PushStyleColor(ImGuiCol_Button, IM_COL32(50, 105, 190, 255));
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, IM_COL32(65, 125, 215, 255));
    out.start_export = button("Экспорт", "Сохранить рядом с исходным файлом (Ctrl+E)", !running && !in.encoders.empty());
    ImGui::PopStyleColor(2);
    out.exit = button("Закрыть", "Вернуться к просмотру (Esc)");
    ImGui::NewLine();

    if (ImGui::BeginPopup("export settings")) {
        for (int i = 0; i < 3; ++i)
            if (ImGui::MenuItem(kQuality[i], nullptr, in.quality == i)) out.quality = i;
        ImGui::Separator();
        if (in.encoders.empty()) ImGui::TextDisabled("Проверяю энкодеры...");
        else {
            const std::string automatic = std::format("Авто ({})", in.encoders[0].label);
            if (ImGui::MenuItem(automatic.c_str(), nullptr, in.encoder == "auto")) out.encoder = "auto";
            for (const auto& e : in.encoders)
                if (ImGui::MenuItem(e.label.c_str(), nullptr, in.encoder == e.name)) out.encoder = e.name;
        }
        ImGui::EndPopup();
    }
    ImGui::PopStyleVar();
}

void EditorUi::draw_export(const EditorView& in, EditorActions& out) {
    const ImVec2 display = ImGui::GetIO().DisplaySize;
    const float pad = 16.f * scale_, w = std::min(380.f * scale_, display.x - pad * 2);
    ImGui::SetNextWindowPos({display.x - pad, display.y - height() - pad}, 0, {1, 1});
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
