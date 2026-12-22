// Player panel without a window: ImGui gets synthetic mouse input, the test looks at UiActions.
#include <imgui.h>
#include <imgui_internal.h>

#include <cmath>
#include <cstdio>

#include "ui/editor_ui.h"
#include "ui/player_ui.h"

#include "check.h"

using namespace ps;


struct Harness {
    PlayerUi ui;
    ViewerState state;
    bool has_file = true;

    Harness() {
        ImGui::CreateContext();
        ImGuiIO& io = ImGui::GetIO();
        io.IniFilename = nullptr;
        io.DisplaySize = {1280, 720};
        io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
        ui.load_fonts();
        ui.set_scale(1.f);
        state.loaded = state.has_video = true;
        state.duration = 100;
        state.audio = {{1, "Дорожка 1: Game"}, {2, "Дорожка 2: Mic"}, {3, "Дорожка 3: Chat"}};
    }
    ~Harness() { ImGui::DestroyContext(); }

    UiActions frame() {
        ImGui::GetIO().DeltaTime = 1.f / 60;
        ImGui::NewFrame();
        const UiActions a = ui.draw({state, 100.f, 1.0, false, has_file});
        ImGui::Render();
        for (ImTextureData* t : ImGui::GetPlatformIO().Textures) {  // what a real backend does after upload
            if (t->Status == ImTextureStatus_WantDestroy) t->SetStatus(ImTextureStatus_Destroyed);
            else if (t->Status != ImTextureStatus_Destroyed) { t->SetTexID(ImTextureID(1)); t->SetStatus(ImTextureStatus_OK); }
        }
        return a;
    }
    UiActions move(float x, float y) {
        ui.poke();
        ImGui::GetIO().AddMousePosEvent(x, y);
        return frame();
    }
    UiActions button(bool down) {
        ImGui::GetIO().AddMouseButtonEvent(0, down);
        return frame();
    }
    UiActions click(float x, float y) {
        move(x, y);
        frame();
        button(true);
        return button(false);
    }
};

static void test_drag() {
    Harness h;
    h.move(200, 658);
    h.frame();
    UiActions a = h.button(true);
    CHECK(a.seek_fast && std::abs(*a.seek_fast - 14.9) < 0.5);
    CHECK(!a.seek_exact);
    a = h.move(640, 658);
    CHECK(a.seek_fast && std::abs(*a.seek_fast - 50) < 0.5);
    a = h.frame();
    CHECK(!a.seek_fast);  // the mouse did not move: no repeated seek
    a = h.move(5000, 100);  // leaving the bar does not stop the drag, the position is clamped
    CHECK(a.seek_fast && *a.seek_fast == 100);
    h.move(640, 300);
    a = h.button(false);
    CHECK(a.seek_exact && std::abs(*a.seek_exact - 50) < 0.5 && !a.seek_fast);
    a = h.frame();
    CHECK(!a.seek_exact && !a.seek_fast);

    h.state.loaded = false;  // nothing to seek in
    h.move(300, 658);
    h.frame();
    CHECK(!h.button(true).seek_fast);
    CHECK(!h.button(false).seek_exact);
}

static void test_buttons() {
    Harness h;
    CHECK(h.click(31, 690).previous);
    CHECK(h.click(75, 690).toggle_pause);
    CHECK(h.click(119, 690).next);
    CHECK(h.click(1240, 690).fullscreen);
    const UiActions a = h.click(640, 300);  // clicking the video does nothing
    CHECK(!a.previous && !a.toggle_pause && !a.next && !a.fullscreen && !a.audio && !a.volume);
}

static void test_track_menu() {
    int found = 0;
    for (float y = 560; y < 720; y += 6) {  // find every row of the menu
        Harness h;
        h.click(990, 690);
        h.frame();
        h.frame();
        const UiActions a = h.click(1000, y);
        if (a.audio && *a.audio >= 0 && *a.audio <= 3) found |= 1 << *a.audio;
    }
    CHECK(found == 0b1111);
}

static void test_visibility() {
    Harness h;
    CHECK(!h.ui.visible() && h.ui.next_change_ms() == -1);  // idle: the main loop sleeps
    h.move(640, 300);
    CHECK(h.ui.visible() && h.ui.next_change_ms() > 0);
    h.ui.hide();
    h.frame();
    CHECK(!h.ui.visible() && h.ui.next_change_ms() == -1);
    h.move(640, 690);
    h.frame();
    CHECK(h.ui.visible() && h.ui.next_change_ms() == -1);  // stays while the mouse is over the panel
}

// ---------------------------------------------------------------- editor timeline

struct EditorHarness {
    Harness base;  // ImGui context, fonts, style
    EditorUi ui;
    Project p;
    std::vector<EncoderChoice> encoders = {{"h264_qsv", "Intel"}, {"libx264", "Процессор"}};
    ExportView exporting;
    std::optional<size_t> selected;
    int64_t cursor = 0;
    static constexpr float kLeft = 14, kWidth = 1280 - 28, kBar = 720 - 138 + 8 + 20 + 30;

    EditorHarness() {
        p.duration = 100'000'000;
        p.segments = {{0, 20'000'000}, {40'000'000, 60'000'000}, {60'000'000, 100'000'000}};
    }
    float x(double seconds) const { return kLeft + float(seconds / 100 * kWidth); }
    EditorActions frame() {
        ImGui::GetIO().DeltaTime = 1.f / 60;
        ImGui::NewFrame();
        const EditorActions a = ui.draw({p, true, cursor, false, true, false, selected, encoders, "auto", 0, exporting});
        ImGui::Render();
        for (ImTextureData* t : ImGui::GetPlatformIO().Textures) {
            if (t->Status == ImTextureStatus_WantDestroy) t->SetStatus(ImTextureStatus_Destroyed);
            else if (t->Status != ImTextureStatus_Destroyed) { t->SetTexID(ImTextureID(1)); t->SetStatus(ImTextureStatus_OK); }
        }
        return a;
    }
    EditorActions move(float px, float py) { ImGui::GetIO().AddMousePosEvent(px, py); return frame(); }
    EditorActions button(bool down) { ImGui::GetIO().AddMouseButtonEvent(0, down); return frame(); }
};
static bool close(int64_t a, double seconds) { return std::abs(double(a) - seconds * 1e6) < 100'000; }

static void test_timeline_mouse() {
    EditorHarness h;
    h.move(h.x(50), h.kBar);
    h.frame();
    EditorActions a = h.button(true);
    CHECK(a.seek && close(*a.seek, 50) && a.select == size_t(1));
    a = h.move(h.x(30), h.kBar);  // scrubbing goes over removed places too
    CHECK(a.seek && close(*a.seek, 30));
    CHECK(!h.frame().seek);
    a = h.button(false);
    CHECK(!a.drop && !a.drag);

    h.move(h.x(20) - 3, h.kBar);  // the right edge of the first piece
    h.frame();
    a = h.button(true);
    CHECK(!a.seek && !a.drag);
    a = h.move(h.x(10) - 3, h.kBar);
    CHECK(a.drag && a.drag->index == 0 && a.drag->edge == Edge::Out && close(a.drag->t, 10));
    a = h.button(false);
    CHECK(a.drop);

    // A shared border: the side of the mouse decides which piece is changed.
    h.move(h.x(60) - 3, h.kBar);
    h.frame();
    h.button(true);
    a = h.move(h.x(55), h.kBar);
    CHECK(a.drag && a.drag->index == 1 && a.drag->edge == Edge::Out);
    h.button(false);
    h.move(h.x(60) + 3, h.kBar);
    h.frame();
    h.button(true);
    a = h.move(h.x(65), h.kBar);
    CHECK(a.drag && a.drag->index == 2 && a.drag->edge == Edge::In);
    h.button(false);

    // An edge sticks to the cursor; a click on an edge without movement only moves the cursor.
    h.cursor = 45'000'000;
    h.move(h.x(40) + 2, h.kBar);
    h.frame();
    h.button(true);
    a = h.move(h.x(45) + 5, h.kBar);
    CHECK(a.drag && a.drag->t == 45'000'000);
    h.button(false);
    h.move(h.x(40) + 2, h.kBar);
    h.frame();
    h.button(true);
    a = h.button(false);
    CHECK(!a.drop && a.seek && a.select == size_t(1));
}

static void test_timeline_zoom() {
    EditorHarness h;
    h.cursor = 50'000'000;
    h.move(h.x(50), h.kBar);
    h.frame();
    for (int i = 0; i < 10; ++i) { ImGui::GetIO().AddMouseWheelEvent(0, 1); h.frame(); }
    EditorActions a = h.button(true);
    CHECK(a.seek && close(*a.seek, 50));  // the place under the mouse stays
    a = h.move(h.x(60), h.kBar);
    CHECK(a.seek && *a.seek > 50'500'000 && *a.seek < 53'000'000);  // and the scale is finer
    h.button(false);
    h.move(h.x(80), h.kBar);  // away from the borders of the pieces
    for (int i = 0; i < 30; ++i) { ImGui::GetIO().AddMouseWheelEvent(0, -1); h.frame(); }
    a = h.button(true);
    CHECK(a.seek && close(*a.seek, 80));
    h.button(false);
}

static void test_editor_buttons() {
    EditorHarness h;
    const float y = 720 - 138 + 8 + 80 + 6 + 16;
    int split = 0, remove = 0, undo = 0, redo = 0, exit = 0, start = 0, play = 0;
    auto sweep = [&] {
        split = remove = undo = redo = exit = start = play = 0;
        for (float px = 20; px < 1270; px += 25) {
            h.move(px, y);
            h.frame();
            h.button(true);
            const EditorActions a = h.button(false);
            split += a.split; remove += a.remove; undo += a.undo; redo += a.redo; exit += a.exit; start += a.start_export; play += a.toggle_play;
            ImGui::ClosePopupsOverWindow(nullptr, false);
        }
    };
    sweep();
    CHECK(play && split && remove && undo && !redo && exit && start);
    h.p.segments = {{0, 100'000'000}};
    h.exporting.state = ExportView::State::Running;
    sweep();
    CHECK(split && !remove && !start && exit);  // nothing to remove, an export is already running
    for (const auto state : {ExportView::State::Running, ExportView::State::Done, ExportView::State::Failed}) {
        h.exporting.state = state;
        h.exporting.text = "clip_cut.mp4";
        int cancel = 0, show = 0, close = 0;
        for (float py = 460; py < 570; py += 12)
            for (float px = 890; px < 1260; px += 25) {
                h.move(px, py);
                h.frame();
                h.button(true);
                const EditorActions a = h.button(false);
                cancel += a.cancel_export; show += a.show_file; close += a.close_export;
            }
        CHECK((cancel > 0) == (state == ExportView::State::Running));
        CHECK((show > 0) == (state == ExportView::State::Done));
        CHECK((close > 0) == (state != ExportView::State::Running));
    }
}

static void test_time_format() {
    CHECK(format_time_ms(0) == "0:00.000" && format_time_ms(62'345'400) == "1:02.345" && format_time_ms(3'600'000'000) == "1:00:00.000");
}

int main() {
    test_timeline_mouse();
    test_timeline_zoom();
    test_editor_buttons();
    test_time_format();
    test_drag();
    test_buttons();
    test_track_menu();
    test_visibility();
    CHECK(format_time(65.9, false) == "1:05" && format_time(3661, true) == "1:01:01" && format_time(NAN, false) == "0:00");
    std::printf(failures ? "%d check(s) failed\n" : "all UI tests passed\n", failures);
    return failures != 0;
}
