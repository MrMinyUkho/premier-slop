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
    Repeat repeat = Repeat::Off;
    bool shuffle = false;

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
        const UiActions a = ui.draw({state, 100.f, 1.0, false, has_file, repeat, shuffle});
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
    for (Repeat r : {Repeat::Off, Repeat::One, Repeat::Folder}) {
        h.repeat = r;
        const auto next = h.click(163, 690).repeat;
        CHECK(next && *next == (r == Repeat::Off ? Repeat::One : r == Repeat::One ? Repeat::Folder : Repeat::Off));
    }
    CHECK(h.click(207, 690).shuffle == true);
    h.shuffle = true;
    CHECK(h.click(207, 690).shuffle == false);
    const UiActions a = h.click(640, 300);  // clicking the video does nothing
    CHECK(!a.previous && !a.toggle_pause && !a.next && !a.fullscreen && !a.audio && !a.volume && !a.repeat && !a.shuffle);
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
    ExportChoices choices{{{"h264", "H.264", {{"nvenc", "NVIDIA", false}, {"qsv", "Intel", true}, {"cpu", "Процессор", true}}},
                           {"hevc", "HEVC", {{"nvenc", "NVIDIA", false}, {"qsv", "Intel", false}, {"cpu", "Процессор", false}}}}};
    ExportSettings settings;
    ExportView exporting;
    std::optional<size_t> selected;
    int64_t cursor = 0, frame_pts = 0;
    EditorView::Picture picture;
    static constexpr float kLeft = 14, kWidth = 1280 - 28, kBar = 720 - 138 + 8 + 20 + 30;

    EditorHarness() {
        p.duration = 100'000'000;
        p.segments = {{0, 20'000'000}, {40'000'000, 60'000'000}, {60'000'000, 100'000'000}};
    }
    float x(double seconds) const { return kLeft + float(seconds / 100 * kWidth); }
    EditorActions frame() {
        ImGui::GetIO().DeltaTime = 1.f / 60;
        ImGui::NewFrame();
        const EditorActions a = ui.draw({p, true, cursor, false, true, false, selected, choices, settings, exporting, {}, {}, picture, frame_pts, frame_pts + 16'667});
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
    CHECK(play && split && remove && undo && !redo && exit && !start);  // the export button opens a panel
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

// The export panel: drop-down lists, encoders that do not work, sound only.
static void test_export_panel() {
    EditorHarness h;
    h.p.tracks = {{1}};
    h.p.segments = {{0, 100'000'000}};
    auto click = [&](float px, float py) {
        h.move(px, py);
        h.frame();
        h.button(true);
        const EditorActions a = h.button(false);
        if (a.settings) h.settings = *a.settings;
        h.frame();
        return a;
    };
    auto popups = [] { return ImGui::GetCurrentContext()->OpenPopupStack.Size; };
    auto open = [&] {
        for (float px = 1000; px < 1260 && !popups(); px += 20) click(px, 720 - 138 - 46 + 8 + 80 + 46 + 6 + 16);
        h.frame();
        h.frame();
        CHECK(popups() == 1);
    };
    // Every place of the top popup, from the top to the bottom, until something happens.
    auto rect = [] { return ImGui::GetCurrentContext()->OpenPopupStack.back().Window->Rect(); };
    auto choose = [&](int list, int line) {  // opens a list of the panel and clicks one of its lines
        const ImRect r = rect();
        const float row = ImGui::GetFontSize() + 12 + ImGui::GetStyle().ItemSpacing.y;
        click(r.Max.x - 60, r.Min.y + 14 + row * (1.5f + float(list)) + 4);
        h.frame();
        CHECK(popups() == 2);
        if (popups() != 2) return;
        const ImRect l = rect();
        const ImVec2 pad = ImGui::GetCurrentContext()->OpenPopupStack.back().Window->WindowPadding;
        const float step = ImGui::GetFontSize() + ImGui::GetStyle().ItemSpacing.y;
        click(l.GetCenter().x, l.Min.y + pad.y + step * (float(line) + 0.4f));
    };
    open();
    choose(0, 1);  // HEVC works nowhere here
    CHECK(h.settings.codec == "h264");
    ImGui::ClosePopupToLevel(1, false);
    h.frame();
    choose(1, 1);  // NVIDIA does not work
    CHECK(h.settings.renderer == "auto" && h.settings.copy_video);
    ImGui::ClosePopupToLevel(1, false);
    h.frame();
    choose(1, 3);
    CHECK(h.settings.renderer == "cpu" && !h.settings.copy_video);  // a choice means encoding
    choose(2, 2);
    CHECK(h.settings.quality == 2);
    const ImRect r = rect();
    click(r.Max.x - 60, r.Min.y + 26);
    CHECK(h.settings.audio_only);
    h.frame();
    choose(0, 1);
    CHECK(h.settings.audio_format == "mp3");
    const ImRect s = rect();
    const EditorActions a = click(s.GetCenter().x, s.Max.y - 26);
    CHECK(a.start_export);
    h.frame();
    CHECK(popups() == 0);
    open();
    CHECK(h.ui.close_panel() && !h.ui.close_panel());
    h.frame();
    CHECK(popups() == 0);
}

// ---------------------------------------------------------------- audio lanes

struct LaneHarness : EditorHarness {
    int commits = 0;
    LaneHarness() {
        p.segments = {{0, 100'000'000}};
        p.tracks = {{1}, {2}, {3}};
    }
    static constexpr float kHeader = 210, kLane = 46;
    float lane_top(int i) const { return 720 - ui.height(3, 720) + 8 + 80 + ImGui::GetStyle().ItemSpacing.y + kLane * float(i); }
    float lx(double seconds) const { return kLeft + kHeader + float(seconds / 100 * (kWidth - kHeader)); }
    float ly(int i, float db) const { return lane_top(i) + kLane - 2 - 4 - level_to_height(db) * (kLane - 3 - 8); }
    // Applies the result like the program does.
    EditorActions take(const EditorActions& a) {
        if (a.track) p.tracks[a.track->index] = a.track->track;
        commits += a.commit_track;
        return a;
    }
    EditorActions go(float px, float py) { return take(move(px, py)); }
    EditorActions press(bool down, int button = 0) { ImGui::GetIO().AddMouseButtonEvent(button, down); return take(frame()); }
    void click(float px, float py) { go(px, py); take(frame()); press(true); press(false); }
    void pause() { for (int i = 0; i < 40; ++i) take(frame()); }  // so that clicks do not become double clicks
};

static void test_levels() {
    CHECK(level_to_height(-60) == 0 && std::abs(level_to_height(20) - 1) < 1e-5f);
    for (float db : {-50.f, -20.f, -6.f, 0.f, 6.f, 20.f}) CHECK(std::abs(height_to_level(level_to_height(db)) - db) < 0.01f);
    CHECK(height_to_level(0) == -60 && height_to_level(-5) == -60 && height_to_level(7) == 20);
}

static void test_lane_keys() {
    LaneHarness h;
    h.click(h.lx(30), h.ly(1, 10));
    CHECK(h.p.tracks[1].keys.empty() && h.commits == 0);  // one click only moves the cursor
    h.press(true);                                        // the second one adds a key
    CHECK(h.p.tracks[1].keys.size() == 1 && h.commits == 0);
    h.press(false);
    CHECK(h.commits == 1 && close(h.p.tracks[1].keys[0].t, 30) && std::abs(h.p.tracks[1].keys[0].db - 10) < 1.5f);
    h.pause();

    // Close to the line the level is taken from the line.
    h.click(h.lx(60), h.ly(1, h.p.tracks[1].keys[0].db) + 4);
    h.press(true);
    h.press(false);
    CHECK(h.p.tracks[1].keys.size() == 2 && h.p.tracks[1].keys[1].db == h.p.tracks[1].keys[0].db);
    h.pause();

    // Dragging: any number of updates, one undo step. The level sticks to 0 dB.
    h.commits = 0;
    h.go(h.lx(60), h.ly(1, h.p.tracks[1].keys[1].db));
    h.take(h.frame());
    CHECK(!h.press(true).seek);
    h.go(h.lx(65), h.ly(1, -10));
    h.go(h.lx(70), h.ly(1, 0) + 2);
    CHECK(h.commits == 0);
    h.press(false);
    CHECK(h.commits == 1 && close(h.p.tracks[1].keys[1].t, 70) && h.p.tracks[1].keys[1].db == 0);
    h.go(h.lx(70), h.ly(1, 0));
    h.take(h.frame());
    h.press(true);
    h.go(h.lx(5), h.ly(1, 0));                            // cannot pass the neighbour
    h.press(false);
    CHECK(h.p.tracks[1].keys.size() == 2 && h.p.tracks[1].keys[1].t == h.p.tracks[1].keys[0].t + 1000);
    CHECK(h.p.tracks[0].keys.empty() && h.p.tracks[2].keys.empty());

    // Keyboard: the selected key is deleted, K adds one on the active track without changing the sound.
    auto e = h.ui.delete_key(h.p);
    CHECK(e && e->index == 1 && e->track.keys.size() == 1);
    h.p.tracks[1] = e->track;
    CHECK(!h.ui.delete_key(h.p));
    e = h.ui.add_key(h.p, 80'000'000);
    CHECK(e && e->index == 1 && e->track.keys.size() == 2 && e->track.keys[1].db == h.p.tracks[1].keys[0].db);
}

static void test_lane_menu() {
    LaneHarness h;
    h.p.tracks[0].keys = {{20'000'000, 0, Interp::Linear}, {50'000'000, -12, Interp::Linear}};
    int hold = 0, removed = 0, zero = 0;
    for (float dy = -140; dy < 140; dy += 8) {  // the menu may open above or below the mouse
        h.p.tracks[0].keys = {{20'000'000, 0, Interp::Linear}, {50'000'000, -12, Interp::Linear}};
        h.go(h.lx(50), h.ly(0, -12));
        h.take(h.frame());
        h.press(true, 1);
        h.press(false, 1);
        h.take(h.frame());
        h.go(h.lx(50) + 40, h.ly(0, -12) + dy);
        h.take(h.frame());
        h.press(true);
        h.press(false);
        const auto& k = h.p.tracks[0].keys;
        hold += k.size() == 2 && k[1].interp == Interp::Hold;
        removed += k.size() == 1;
        zero += k.size() == 2 && k[1].db == 0;
        ImGui::ClosePopupsOverWindow(nullptr, false);
        h.pause();
    }
    CHECK(hold && removed && zero);
}

static void test_track_header() {
    LaneHarness h;
    const float right = LaneHarness::kLeft + LaneHarness::kHeader - 10;
    h.click(right - 36, h.lane_top(2) + 10);
    CHECK(h.p.tracks[2].mute && !h.p.tracks[2].solo && h.commits == 1);
    h.click(right - 10, h.lane_top(0) + 10);
    CHECK(h.p.tracks[0].solo && !h.p.tracks[0].mute && h.commits == 2);
    h.pause();
    h.commits = 0;
    h.go(100, h.lane_top(1) + 33);
    h.take(h.frame());
    h.press(true);
    h.go(60, h.lane_top(1) + 33);
    h.go(40, h.lane_top(1) + 33);
    CHECK(h.commits == 0 && h.p.tracks[1].gain_db < -30);
    h.press(false);
    CHECK(h.commits == 1);
    h.pause();
    h.click(100, h.lane_top(1) + 33);
    CHECK(h.p.tracks[1].gain_db != 0);
    h.press(true);
    h.press(false);
    CHECK(h.p.tracks[1].gain_db == 0);                    // double click
    // Scrubbing in a lane works like on the timeline.
    h.pause();
    h.go(h.lx(50), h.ly(2, -30));
    h.take(h.frame());
    EditorActions a = h.press(true);
    CHECK(a.seek && close(*a.seek, 50) && !a.track);
    a = h.go(h.lx(40), h.ly(2, -30));
    CHECK(a.seek && close(*a.seek, 40));
    h.press(false);
    h.p.tracks.assign(12, AudioTrack{1});                 // many tracks leave room for the picture
    CHECK(h.ui.height(12, 720) < 720 * 0.7f);
    h.take(h.frame());
}

// ---------------------------------------------------------------- hidden areas

struct MaskHarness : EditorHarness {
    int commits = 0;
    MaskHarness() {
        p.segments = {{0, 100'000'000}};
        picture = {100, 50, 800, 400};
    }
    static constexpr float kHeader = 210, kRow = 26;
    float vx(float v) const { return picture.x + v * picture.w; }
    float vy(float v) const { return picture.y + v * picture.h; }
    float rx(double seconds) const { return kLeft + kHeader + float(seconds / 100 * (kWidth - kHeader)); }
    float row(size_t i) const { return 720 - ui.height(p, 720) + 8 + 80 + ImGui::GetStyle().ItemSpacing.y + kRow * (float(i) + 0.5f); }
    EditorActions take(const EditorActions& a) {
        if (a.masks) p.masks = *a.masks;
        if (a.seek) cursor = frame_pts = *a.seek;
        commits += a.commit_masks;
        return a;
    }
    EditorActions go(float px, float py) { return take(move(px, py)); }
    EditorActions press(bool down, int button = 0) { ImGui::GetIO().AddMouseButtonEvent(button, down); return take(frame()); }
    EditorActions drag(float ax, float ay, float bx, float by) {
        go(ax, ay);
        take(frame());
        const EditorActions first = press(true);
        go((ax + bx) / 2, (ay + by) / 2);
        go(bx, by);
        press(false);
        for (int i = 0; i < 30; ++i) take(frame());
        return first;
    }
    RectKey rect(size_t i) const { return mask_rect(p.masks[i], frame_pts); }
};
static bool same(const RectKey& r, float x, float y, float w, float h) {
    return std::abs(r.x - x) < 0.006f && std::abs(r.y - y) < 0.006f && std::abs(r.w - w) < 0.006f && std::abs(r.h - h) < 0.006f;
}

static void test_mask_drawing() {
    MaskHarness h;
    h.drag(h.vx(0.2f), h.vy(0.2f), h.vx(0.5f), h.vy(0.6f));
    CHECK(h.p.masks.empty() && h.commits == 0);           // only after the button or M
    h.ui.set_drawing(true);
    h.drag(h.vx(0.2f), h.vy(0.2f), h.vx(0.2f) + 2, h.vy(0.2f));
    CHECK(h.p.masks.empty() && h.ui.drawing());           // a click is not an area
    const EditorActions a = h.drag(h.vx(0.5f), h.vy(0.6f), h.vx(0.2f), h.vy(0.2f));  // in any direction
    CHECK(a.pause && h.p.masks.size() == 1 && h.commits == 1 && !h.ui.drawing());
    if (h.p.masks.empty()) return;
    CHECK(h.p.masks[0].type == MaskType::Fill && h.p.masks[0].t_in == 0 && h.p.masks[0].t_out == h.p.duration);
    CHECK(same(h.rect(0), 0.2f, 0.2f, 0.3f, 0.4f));

    // Inside: moves and stops at the border of the picture. A corner: changes the size.
    h.drag(h.vx(0.3f), h.vy(0.4f), h.vx(0.4f), h.vy(0.3f));
    CHECK(same(h.rect(0), 0.3f, 0.1f, 0.3f, 0.4f) && h.commits == 2);
    h.drag(h.vx(0.4f), h.vy(0.3f), h.vx(2.f), h.vy(-1.f));
    CHECK(same(h.rect(0), 0.7f, 0.f, 0.3f, 0.4f) && h.commits == 3);
    h.drag(h.vx(0.7f), h.vy(0.4f), h.vx(0.5f), h.vy(0.5f));
    CHECK(same(h.rect(0), 0.5f, 0.f, 0.5f, 0.5f));
    h.drag(h.vx(0.5f), h.vy(0.25f), h.vx(1.5f), h.vy(0.25f));  // never inside out
    CHECK(h.rect(0).w > 0 && h.rect(0).w < 0.02f && h.p.masks[0].keys.size() == 1);
    h.commits = 0;
    h.go(h.vx(0.995f), h.vy(0.25f));                      // a click without movement changes nothing
    h.press(true);
    h.press(false);
    CHECK(h.commits == 0);
    // Outside of the frame: from the black border, the area ends at the picture.
    h.ui.set_drawing(true);
    h.drag(20, 20, h.vx(0.1f), h.vy(0.1f));
    CHECK(h.p.masks.size() == 2 && same(h.rect(1), 0, 0, 0.1f, 0.1f));
}

static void test_mask_movement() {
    MaskHarness h;
    h.ui.set_drawing(true);
    h.drag(h.vx(0.1f), h.vy(0.1f), h.vx(0.3f), h.vy(0.3f));
    // K at another moment, then a drag there: the area moves from one place to the other.
    h.frame_pts = h.cursor = 40'000'000;
    auto m = h.ui.add_mask_key(h.p, h.frame_pts, h.frame_pts + 16'667);
    CHECK(m && (*m)[0].keys.size() == 2);
    if (!m) return;
    h.p.masks = *m;
    h.drag(h.vx(0.2f), h.vy(0.2f), h.vx(0.6f), h.vy(0.6f));
    CHECK(h.p.masks[0].keys.size() == 2 && same(h.rect(0), 0.5f, 0.5f, 0.2f, 0.2f));
    h.frame_pts = 20'000'000;
    CHECK(same(h.rect(0), 0.3f, 0.3f, 0.2f, 0.2f));
    h.drag(h.vx(0.4f), h.vy(0.4f), h.vx(0.5f), h.vy(0.4f));  // now every change is a key
    CHECK(h.p.masks[0].keys.size() == 3 && same(h.rect(0), 0.4f, 0.3f, 0.2f, 0.2f));

    // The key in the row: a click goes to it, a drag moves it, Delete removes it, then the whole area.
    h.frame_pts = h.cursor = 0;
    h.drag(h.rx(20), h.row(0), h.rx(30), h.row(0));
    CHECK(close(h.p.masks[0].keys[1].t, 30) && close(h.cursor, 30));
    m = h.ui.delete_mask(h.p);
    CHECK(m && m->size() == 1 && (*m)[0].keys.size() == 2);
    if (!m) return;
    h.p.masks = *m;
    m = h.ui.delete_mask(h.p);
    CHECK(m && m->empty() && !h.ui.mask_selected(h.p));
    CHECK(!h.ui.delete_mask(h.p));
}

static void test_mask_rows() {
    MaskHarness h;
    for (float x : {0.1f, 0.5f}) {
        h.ui.set_drawing(true);
        h.drag(h.vx(x), h.vy(0.1f), h.vx(x + 0.2f), h.vy(0.3f));
    }
    h.commits = 0;
    // Edges: the video goes to the first and to the last covered moment.
    h.drag(h.rx(0) + 2, h.row(0), h.rx(20) + 2, h.row(0));
    CHECK(close(h.p.masks[0].t_in, 20) && h.cursor == h.p.masks[0].t_in && h.commits == 1);
    h.drag(h.rx(100) - 2, h.row(1), h.rx(70) - 2, h.row(1));
    CHECK(close(h.p.masks[1].t_out, 70) && h.cursor == h.p.masks[1].t_out - 1 && h.commits == 2);
    h.drag(h.rx(20), h.row(0), h.rx(150), h.row(0));      // the beginning never passes the end
    CHECK(h.p.masks[0].t_in == h.p.masks[0].t_out - 10'000);

    // The timeline click keeps the area selected, but Delete belongs to the piece of video again.
    h.go(h.rx(50), h.kBar - 26 * 2);
    h.take(h.frame());
    h.press(true);
    h.press(false);
    CHECK(h.ui.mask_selected(h.p) && !h.ui.delete_mask(h.p));
    // An area that is not on this frame cannot be grabbed and gets no keys.
    h.frame_pts = 80'000'000;
    CHECK(!h.ui.add_mask_key(h.p, 10'000'000, 10'016'667));
    const auto before = h.p.masks;
    h.drag(h.vx(0.6f), h.vy(0.2f), h.vx(0.7f), h.vy(0.4f));
    CHECK(h.p.masks == before);
    // The button at the end of the header deletes it.
    h.go(MaskHarness::kLeft + MaskHarness::kHeader - 21, h.row(1));
    h.take(h.frame());
    h.press(true);
    h.press(false);
    CHECK(h.p.masks.size() == 1);
}

static void test_mask_menu() {
    int blur = 0, pixels = 0, begin = 0, finish = 0, key = 0, removed = 0;
    for (float dy = -230; dy < 230; dy += 9) {
        MaskHarness h;
        h.ui.set_drawing(true);
        h.drag(h.vx(0.1f), h.vy(0.1f), h.vx(0.3f), h.vy(0.3f));
        h.frame_pts = 30'000'000;
        h.go(h.rx(50), h.row(0));
        h.take(h.frame());
        h.press(true, 1);
        h.press(false, 1);
        h.take(h.frame());
        h.go(h.rx(50) + 40, h.row(0) + dy);
        h.take(h.frame());
        const Mask old = h.p.masks[0];
        h.press(true);
        h.press(false);
        if (h.p.masks.empty()) { ++removed; continue; }
        const Mask& m = h.p.masks[0];
        blur += m.type == MaskType::Blur;
        pixels += m.type == MaskType::Pixelate;
        begin += m.t_in == 30'000'000;
        finish += m.t_out == 30'016'667;
        key += m.keys.size() == 2;
    }
    CHECK(blur && pixels && begin && finish && key && removed);
}

static void test_time_format() {
    CHECK(format_time_ms(0) == "0:00.000" && format_time_ms(62'345'400) == "1:02.345" && format_time_ms(3'600'000'000) == "1:00:00.000");
}

int main() {
    test_timeline_mouse();
    test_timeline_zoom();
    test_editor_buttons();
    test_export_panel();
    test_time_format();
    test_levels();
    test_lane_keys();
    test_lane_menu();
    test_track_header();
    test_mask_drawing();
    test_mask_movement();
    test_mask_rows();
    test_mask_menu();
    test_drag();
    test_buttons();
    test_track_menu();
    test_visibility();
    CHECK(format_time(65.9, false) == "1:05" && format_time(3661, true) == "1:01:01" && format_time(NAN, false) == "0:00");
    std::printf(failures ? "%d check(s) failed\n" : "all UI tests passed\n", failures);
    return failures != 0;
}
