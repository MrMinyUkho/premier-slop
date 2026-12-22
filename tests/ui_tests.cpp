// Player panel without a window: ImGui gets synthetic mouse input, the test looks at UiActions.
#include <imgui.h>

#include <cmath>
#include <cstdio>

#include "ui/player_ui.h"

using namespace ps;

static int failures = 0;
#define CHECK(x) \
    do { if (!(x)) { ++failures; std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #x); } } while (0)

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

int main() {
    test_drag();
    test_buttons();
    test_track_menu();
    test_visibility();
    CHECK(format_time(65.9, false) == "1:05" && format_time(3661, true) == "1:01:01" && format_time(NAN, false) == "0:00");
    std::printf(failures ? "%d check(s) failed\n" : "all UI tests passed\n", failures);
    return failures != 0;
}
