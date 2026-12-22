// Hidden areas: drawing and moving them over the video, their rows under the timeline.
#include <imgui.h>

#include <algorithm>
#include <cmath>
#include <format>

#include "ui/editor_ui.h"

namespace ps {
namespace {
constexpr ImU32 kAccent = IM_COL32(90, 160, 255, 255);
constexpr const char* kNames[] = {"Заливка", "Размытие", "Пиксели"};
constexpr ImU32 kColors[] = {IM_COL32(150, 80, 80, 255), IM_COL32(110, 88, 150, 255), IM_COL32(140, 110, 60, 255)};
constexpr int64_t kMinMask = 10'000;
constexpr int kLeft = 1, kRight = 2, kTop = 4, kBottom = 8;

// The rectangle after its edges were moved by dx, dy; no edges means all of it.
RectKey dragged(RectKey r, int edges, float dx, float dy, float min_w, float min_h) {
    if (!edges) {
        r.x = std::clamp(r.x + dx, 0.f, std::max(0.f, 1 - r.w));
        r.y = std::clamp(r.y + dy, 0.f, std::max(0.f, 1 - r.h));
        return r;
    }
    float x0 = r.x, y0 = r.y, x1 = r.x + r.w, y1 = r.y + r.h;
    if (edges & kLeft) x0 = std::clamp(x0 + dx, 0.f, std::max(0.f, x1 - min_w));
    if (edges & kRight) x1 = std::clamp(x1 + dx, std::min(1.f, x0 + min_w), 1.f);
    if (edges & kTop) y0 = std::clamp(y0 + dy, 0.f, std::max(0.f, y1 - min_h));
    if (edges & kBottom) y1 = std::clamp(y1 + dy, std::min(1.f, y0 + min_h), 1.f);
    r.x = x0;
    r.y = y0;
    r.w = x1 - x0;
    r.h = y1 - y0;
    return r;
}
}  // namespace

float EditorUi::mask_height(size_t masks, float window_height) const {
    if (!masks) return 0;
    return std::clamp(window_height * 0.2f / float(masks), 10.f * scale_, 26.f * scale_);
}

void EditorUi::select_mask(std::optional<size_t> i) {
    mask_ = i;
    mask_key_.reset();
    mask_focus_ = i.has_value();
    if (i) key_.reset();
}

std::optional<std::vector<Mask>> EditorUi::add_mask_key(const Project& p, int64_t pts, int64_t end) {
    if (!mask_selected(p)) return {};
    auto all = p.masks;
    Mask& m = all[*mask_];
    if (pts >= m.t_out || end <= m.t_in) return {};  // it is not on this frame
    mask_key_ = set_rect_key(m, mask_rect(m, pts));
    mask_focus_ = true;
    return all;
}

std::optional<std::vector<Mask>> EditorUi::delete_mask(const Project& p) {
    if (!mask_selected(p) || !mask_focus_) return {};
    auto all = p.masks;
    Mask& m = all[*mask_];
    if (mask_key_ && *mask_key_ < m.keys.size() && m.keys.size() > 1) {
        m.keys.erase(m.keys.begin() + ptrdiff_t(*mask_key_));
        mask_key_.reset();
    } else {
        all.erase(all.begin() + ptrdiff_t(*mask_));
        select_mask({});
    }
    return all;
}

// ---------------------------------------------------------------- over the video

void EditorUi::draw_video(const EditorView& in, EditorActions& out) {
    const EditorView::Picture& pic = in.picture;
    if (pic.w <= 0 || pic.h <= 0) return;
    const ImGuiIO& io = ImGui::GetIO();
    const auto& masks = in.project.masks;
    ImGui::SetNextWindowPos({0, 0});
    ImGui::SetNextWindowSize({io.DisplaySize.x, std::max(1.f, io.DisplaySize.y - height(in.project, io.DisplaySize.y))});
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.f);
    ImGui::Begin("##video", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings |
                                         ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoBackground |
                                         ImGuiWindowFlags_NoBringToFrontOnFocus | ImGuiWindowFlags_NoScrollWithMouse);
    ImGui::PopStyleVar(2);
    ImGui::InvisibleButton("##area", {std::max(1.f, ImGui::GetWindowWidth()), std::max(1.f, ImGui::GetWindowHeight())});
    const bool hovered = ImGui::IsItemHovered();
    const float mx = (io.MousePos.x - pic.x) / pic.w, my = (io.MousePos.y - pic.y) / pic.h;
    const float reach_x = 7.f * scale_ / pic.w, reach_y = 7.f * scale_ / pic.h;
    auto visible = [&](size_t i) { return in.frame_pts < masks[i].t_out && in.frame_end > masks[i].t_in; };

    // ---- what is under the mouse: the edges of the selected mask first, then any mask, the last one on top
    std::optional<size_t> hit;
    int edges = 0;
    if (hovered && !drawing_ && video_mode_ == VideoMode::None) {
        if (mask_ && visible(*mask_)) {
            const RectKey r = mask_rect(masks[*mask_], in.frame_pts);
            if (mx > r.x - reach_x && mx < r.x + r.w + reach_x && my > r.y - reach_y && my < r.y + r.h + reach_y) {
                hit = mask_;
                // On a small mask the nearer edge wins.
                if (const float a = std::abs(mx - r.x), b = std::abs(mx - r.x - r.w); std::min(a, b) < reach_x) edges |= a < b ? kLeft : kRight;
                if (const float a = std::abs(my - r.y), b = std::abs(my - r.y - r.h); std::min(a, b) < reach_y) edges |= a < b ? kTop : kBottom;
            }
        }
        for (size_t i = masks.size(); !hit && i-- > 0;) {
            const RectKey r = mask_rect(masks[i], in.frame_pts);
            if (visible(i) && mx >= r.x && mx < r.x + r.w && my >= r.y && my < r.y + r.h) hit = i;
        }
    }

    // ---- mouse
    auto drawn = [&] {
        RectKey r;
        r.t = in.frame_pts;
        r.x = std::clamp(std::min(video_x_, mx), 0.f, 1.f);
        r.y = std::clamp(std::min(video_y_, my), 0.f, 1.f);
        r.w = std::clamp(std::max(video_x_, mx), 0.f, 1.f) - r.x;
        r.h = std::clamp(std::max(video_y_, my), 0.f, 1.f) - r.y;
        return r;
    };
    if (ImGui::IsItemActivated()) {
        video_x_ = mx;
        video_y_ = my;
        mask_moved_ = false;
        if (drawing_) {
            video_mode_ = VideoMode::Draw;
            out.pause = true;
        } else if (hit) {
            if (mask_ != hit) select_mask(hit);
            mask_focus_ = true;
            key_.reset();
            handle_ = edges;
            pressed_rect_ = mask_rect(masks[*hit], in.frame_pts);
            video_mode_ = VideoMode::Move;
            out.pause = true;
        } else {
            select_mask({});
        }
    } else if (ImGui::IsItemActive()) {
        if (video_mode_ == VideoMode::Move && mask_) {
            const float dx = mx - video_x_, dy = my - video_y_;
            if (std::hypot(dx * pic.w, dy * pic.h) > 3.f * scale_) mask_moved_ = true;
            if (mask_moved_ && (io.MouseDelta.x != 0.f || io.MouseDelta.y != 0.f)) {
                RectKey r = dragged(pressed_rect_, handle_, dx, dy, 6.f / pic.w, 6.f / pic.h);
                r.t = in.frame_pts;
                auto all = masks;
                place_mask(all[*mask_], r);
                out.masks = std::move(all);
            }
        }
    } else if (video_mode_ != VideoMode::None) {
        if (video_mode_ == VideoMode::Draw && drawing_) {
            RectKey r = drawn();
            if (r.w * pic.w >= 4 && r.h * pic.h >= 4) {
                // The whole clip at first: what has to be hidden is often there before it is noticed.
                Mask m;
                m.t_out = in.project.duration;
                m.keys = {r};
                auto all = masks;
                all.push_back(std::move(m));
                select_mask(all.size() - 1);
                out.masks = std::move(all);
                out.commit_masks = true;
                drawing_ = false;
            }
        } else if (video_mode_ == VideoMode::Move && mask_moved_) {
            out.masks = masks;
            out.commit_masks = true;
        }
        video_mode_ = VideoMode::None;
    }
    if (drawing_ && hovered) ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
    const int shape = video_mode_ == VideoMode::Move ? handle_ : edges;
    if (hit || video_mode_ == VideoMode::Move) {
        const bool side = (shape & (kLeft | kRight)) != 0, level = (shape & (kTop | kBottom)) != 0;
        const bool falling = shape == (kLeft | kTop) || shape == (kRight | kBottom);
        ImGui::SetMouseCursor(side && level ? (falling ? ImGuiMouseCursor_ResizeNWSE : ImGuiMouseCursor_ResizeNESW)
                              : side ? ImGuiMouseCursor_ResizeEW : level ? ImGuiMouseCursor_ResizeNS : ImGuiMouseCursor_ResizeAll);
    }

    // ---- picture
    ImDrawList* d = ImGui::GetWindowDrawList();
    auto frame = [&](const RectKey& r, bool selected) {
        const ImVec2 a{pic.x + r.x * pic.w, pic.y + r.y * pic.h}, b{a.x + r.w * pic.w, a.y + r.h * pic.h};
        d->AddRect({a.x - 1, a.y - 1}, {b.x + 1, b.y + 1}, IM_COL32(0, 0, 0, 150), 0.f, 3.f * scale_);
        d->AddRect(a, b, selected ? kAccent : IM_COL32(255, 255, 255, 170), 0.f, 1.5f * scale_);
        if (!selected) return;
        const float s = 4.f * scale_;
        for (int i = 0; i < 9; ++i) {
            if (i == 4) continue;
            const ImVec2 c{a.x + (b.x - a.x) * float(i % 3) / 2, a.y + (b.y - a.y) * float(i / 3) / 2};
            d->AddRectFilled({c.x - s, c.y - s}, {c.x + s, c.y + s}, IM_COL32_WHITE);
            d->AddRect({c.x - s, c.y - s}, {c.x + s, c.y + s}, kAccent);
        }
    };
    if (!in.playing) {
        for (size_t i = 0; i < masks.size(); ++i)
            if (visible(i) && mask_ != i) frame(mask_rect(masks[i], in.frame_pts), false);
        // A mask that was drawn just now is not in the project yet.
        if (mask_selected(in.project) && visible(*mask_)) frame(mask_rect(masks[*mask_], in.frame_pts), true);
    }
    if (video_mode_ == VideoMode::Draw) frame(drawn(), false);
    if (drawing_ && video_mode_ == VideoMode::None) {
        const char* text = "Обведите мышью то, что нужно скрыть. Esc: отмена";
        const ImVec2 size = ImGui::CalcTextSize(text), at{pic.x + (pic.w - size.x) / 2, pic.y + 14.f * scale_};
        const float pad = 8.f * scale_;
        d->AddRectFilled({at.x - pad, at.y - pad}, {at.x + size.x + pad, at.y + size.y + pad}, IM_COL32(0, 0, 0, 190), 5.f * scale_);
        d->AddText(at, IM_COL32_WHITE, text);
    }
    ImGui::End();
}

// ---------------------------------------------------------------- rows under the timeline

void EditorUi::draw_mask_menu(const EditorView& in, EditorActions& out, size_t i) {
    auto all = in.project.masks;
    Mask& m = all[i];
    bool changed = false, commit = true;
    for (int k = 0; k < 3; ++k)
        if (ImGui::MenuItem(kNames[k], nullptr, int(m.type) == k)) {
            m.type = MaskType(k);
            changed = true;
        }
    if (m.type != MaskType::Fill) {
        float percent = m.strength * 100;
        ImGui::SetNextItemWidth(200.f * scale_);
        if (ImGui::SliderFloat("##strength", &percent, 0, 100, "Сила %.0f%%", ImGuiSliderFlags_NoInput | ImGuiSliderFlags_AlwaysClamp)) {
            m.strength = percent / 100;
            changed = true;
            commit = false;
        }
        if (ImGui::IsItemDeactivated()) changed = commit = true;
        ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + 260.f * scale_);
        ImGui::TextColored({1, 0.8f, 0.45f, 1}, "Текст под размытием и пикселями иногда можно восстановить. Пароли и переписку лучше закрывать заливкой.");
        ImGui::PopTextWrapPos();
    }
    ImGui::Separator();
    if (ImGui::MenuItem("Начать с этого кадра", nullptr, false, in.frame_pts < m.t_out)) {
        m.t_in = in.frame_pts;
        changed = true;
    }
    if (ImGui::MenuItem("Закончить этим кадром", nullptr, false, in.frame_end > m.t_in)) {
        m.t_out = std::min(in.frame_end, in.project.duration);
        changed = true;
    }
    if (ImGui::MenuItem("Точка движения на этом кадре", "K", false, in.frame_pts < m.t_out && in.frame_end > m.t_in)) {
        mask_key_ = set_rect_key(m, mask_rect(m, in.frame_pts));
        changed = true;
    }
    ImGui::Separator();
    if (ImGui::MenuItem("Удалить область", "Delete")) {
        all.erase(all.begin() + ptrdiff_t(i));
        select_mask({});
        changed = true;
    }
    if (changed) {
        out.masks = std::move(all);
        out.commit_masks = commit;
    }
}

void EditorUi::draw_mask_rows(const EditorView& in, EditorActions& out) {
    const auto& masks = in.project.masks;
    if (masks.empty()) {
        row_mode_ = RowMode::None;
        return;
    }
    const ImGuiIO& io = ImGui::GetIO();
    const float h = mask_height(masks.size(), io.DisplaySize.y);
    const float x0 = ImGui::GetCursorScreenPos().x, header = view_x_ - x0;
    float y = ImGui::GetCursorScreenPos().y;
    ImDrawList* d = ImGui::GetWindowDrawList();
    bool any_active = false;

    ImGui::PushID("masks");
    for (size_t i = 0; i < masks.size(); ++i, y += h) {
        const Mask& m = masks[i];
        ImGui::PushID(int(i));

        // ---- header: the kind of mask opens the menu
        const float gap = 2.f * scale_, bh = h - gap * 2, close = 22.f * scale_;
        ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(6.f * scale_, std::max(0.f, (bh - ImGui::GetFontSize()) / 2)));
        ImGui::PushStyleVar(ImGuiStyleVar_ButtonTextAlign, ImVec2(0.f, 0.5f));
        ImGui::SetCursorScreenPos({x0, y + gap});
        ImGui::PushStyleColor(ImGuiCol_Button, mask_ == i ? IM_COL32(64, 112, 180, 255) : IM_COL32(255, 255, 255, 24));
        if (ImGui::Button(std::format("Область {}: {}###kind", i + 1, kNames[int(m.type)]).c_str(),
                          {std::max(1.f, header - close - 13.f * scale_), bh})) {
            select_mask(i);
            ImGui::OpenPopup("mask");
        }
        ImGui::PopStyleColor();
        ImGui::SetItemTooltip("Вид, сила, начало и конец");
        ImGui::PopStyleVar();
        ImGui::SetCursorScreenPos({x0 + header - 10.f * scale_ - close, y + gap});
        if (ImGui::Button("x", {close, bh})) {
            auto all = masks;
            all.erase(all.begin() + ptrdiff_t(i));
            select_mask({});
            out.masks = std::move(all);
            out.commit_masks = true;
        }
        ImGui::SetItemTooltip("Удалить область");
        ImGui::PopStyleVar();

        // ---- the bar
        const float top = y + gap, bottom = y + h - gap, middle = (top + bottom) / 2;
        ImGui::SetCursorScreenPos({view_x_, y});
        ImGui::InvisibleButton("##row", {view_w_, h},
                               ImGuiButtonFlags_MouseButtonLeft | ImGuiButtonFlags_MouseButtonMiddle | ImGuiButtonFlags_MouseButtonRight);
        const float mouse = io.MousePos.x, a = to_x(m.t_in), b = to_x(m.t_out);
        const bool moves = m.keys.size() > 1;  // the only key has no place in time
        std::optional<size_t> near_key;
        RowMode near = RowMode::None;
        if (ImGui::IsItemHovered()) {
            float best = 6.f * scale_;
            if (moves && std::abs(io.MousePos.y - middle) < 6.f * scale_)
                for (size_t k = 0; k < m.keys.size(); ++k)
                    if (const float dist = std::abs(mouse - to_x(m.keys[k].t)); dist < best) { best = dist; near_key = k; }
            if (!near_key) {
                const float da = std::abs(mouse - a), db = std::abs(mouse - b);
                if (std::min(da, db) < 7.f * scale_) near = da < db || (da == db && mouse < a) ? RowMode::In : RowMode::Out;
            }
        }
        const int64_t t = to_t(mouse, in.project.duration);
        if (ImGui::IsItemActivated()) {
            row_ = i;
            mask_moved_ = false;
            if (ImGui::IsMouseClicked(ImGuiMouseButton_Middle)) {
                row_mode_ = RowMode::Pan;
            } else {
                select_mask(i);
                mask_key_ = near_key;
                if (ImGui::IsMouseClicked(ImGuiMouseButton_Right)) {
                    ImGui::OpenPopup(near_key ? "key" : "mask");
                } else if (near_key) {
                    row_mode_ = RowMode::Key;
                    out.seek = m.keys[*near_key].t;
                } else if (near != RowMode::None) {
                    row_mode_ = near;
                    grab_offset_ = (near == RowMode::In ? m.t_in : m.t_out) - t;
                } else {
                    row_mode_ = RowMode::Scrub;
                    out.seek = t;
                }
            }
        } else if (ImGui::IsItemActive() && row_ == i && io.MouseDelta.x != 0.f) {
            auto all = masks;
            Mask& n = all[i];
            switch (row_mode_) {
                case RowMode::Scrub: out.seek = t; break;
                case RowMode::In:   // the video shows the first covered frame, below the last one
                    n.t_in = std::clamp<int64_t>(t + grab_offset_, 0, n.t_out - kMinMask);
                    out.seek = n.t_in;
                    break;
                case RowMode::Out:
                    n.t_out = std::clamp<int64_t>(t + grab_offset_, n.t_in + kMinMask, in.project.duration);
                    out.seek = n.t_out - 1;
                    break;
                case RowMode::Key:
                    if (!mask_key_ || *mask_key_ >= n.keys.size()) break;
                    move_rect_key(n, *mask_key_, t, in.project.duration);
                    out.seek = n.keys[*mask_key_].t;
                    break;
                default: break;
            }
            if (row_mode_ == RowMode::In || row_mode_ == RowMode::Out || row_mode_ == RowMode::Key) {
                out.masks = std::move(all);
                mask_moved_ = true;
            }
        } else if (row_ == i && row_mode_ != RowMode::None && !ImGui::IsItemActive()) {
            if (mask_moved_) {
                out.masks = masks;
                out.commit_masks = true;
            }
            row_mode_ = RowMode::None;
        }
        any_active |= ImGui::IsItemActive();
        if (near != RowMode::None || (row_ == i && (row_mode_ == RowMode::In || row_mode_ == RowMode::Out)))
            ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeEW);

        d->PushClipRect({view_x_, y}, {view_x_ + view_w_, y + h}, true);
        d->AddRectFilled({to_x(0), top}, {to_x(in.project.duration), bottom}, IM_COL32(255, 255, 255, 10), 3.f * scale_);
        d->AddRectFilled({a, top}, {std::max(b, a + 2), bottom}, kColors[int(m.type)], 3.f * scale_);
        if (mask_ == i) d->AddRect({a, top}, {std::max(b, a + 2), bottom}, IM_COL32(255, 255, 255, 200), 3.f * scale_, 1.f * scale_);
        if (moves)
            for (size_t k = 0; k < m.keys.size(); ++k) {
                const float x = to_x(m.keys[k].t), r = std::min(bh / 2, (mask_ == i && mask_key_ == k ? 6.f : 4.5f) * scale_);
                const ImU32 color = mask_ == i && mask_key_ == k ? IM_COL32_WHITE : IM_COL32(255, 214, 110, 255);
                if (m.keys[k].interp == Interp::Hold) d->AddRectFilled({x - r * 0.8f, middle - r * 0.8f}, {x + r * 0.8f, middle + r * 0.8f}, color);
                else d->AddQuadFilled({x, middle - r}, {x + r, middle}, {x, middle + r}, {x - r, middle}, color);
            }
        const float cx = to_x(in.cursor);
        d->AddLine({cx, y}, {cx, y + h}, IM_COL32(255, 255, 255, 200), 1.5f * scale_);
        d->PopClipRect();

        if (ImGui::BeginPopup("mask")) {
            draw_mask_menu(in, out, i);
            ImGui::EndPopup();
        }
        if (ImGui::BeginPopup("key")) {
            if (mask_ == i && mask_key_ && *mask_key_ < m.keys.size()) {
                auto all = masks;
                RectKey& key = all[i].keys[*mask_key_];
                bool changed = false;
                if (ImGui::MenuItem("Плавно до следующей точки", nullptr, key.interp == Interp::Linear)) { key.interp = Interp::Linear; changed = true; }
                if (ImGui::MenuItem("Держать до следующей точки", nullptr, key.interp == Interp::Hold)) { key.interp = Interp::Hold; changed = true; }
                ImGui::Separator();
                if (ImGui::MenuItem("Удалить точку", "Delete")) {
                    all[i].keys.erase(all[i].keys.begin() + ptrdiff_t(*mask_key_));
                    mask_key_.reset();
                    changed = true;
                }
                if (changed) {
                    out.masks = std::move(all);
                    out.commit_masks = true;
                }
            }
            ImGui::EndPopup();
        }
        ImGui::PopID();
    }
    ImGui::PopID();
    if (!any_active && !ImGui::IsAnyMouseDown()) row_mode_ = RowMode::None;
    ImGui::SetCursorScreenPos({x0, y});
}

}  // namespace ps
