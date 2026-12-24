#include "app/app.h"

#include <SDL3/SDL.h>
#include <imgui.h>
#include <imgui_impl_opengl3.h>
#include <imgui_impl_sdl3.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <format>
#include <future>

#include "app/log.h"
#include "app/media_types.h"

namespace ps {
namespace {
Uint32 g_wake_event = 0, g_open_event = 0;
std::atomic<bool> g_wake_queued{false};

void wake() {
    if (g_wake_queued.exchange(true)) return;
    SDL_Event e{};
    e.type = g_wake_event;
    if (!SDL_PushEvent(&e)) g_wake_queued = false;
}
}  // namespace

void App::register_events() {
    g_wake_event = SDL_RegisterEvents(2);
    g_open_event = g_wake_event + 1;
}

void App::post_open(const std::string& path) {
    SDL_Event e{};
    e.type = g_open_event;
    e.user.data1 = SDL_strdup(path.c_str());
    if (!SDL_PushEvent(&e)) SDL_free(e.user.data1);
}

App::App(Options options, Settings settings, platform::WarmUp* warm_up)
    : options_(std::move(options)), settings_(settings), warm_up_(warm_up), viewer_(wake), folder_(wake),
      editor_(settings_, renderer_, wake) {
    settings_path_ = platform::data_dir() + "/settings.json";
    if (options_.bench) {  // measurements need the plain order; settings are not saved after them
        settings_.repeat = Repeat::Off;
        settings_.shuffle = false;
    }
}

App::~App() {
    if (window_) SDL_HideWindow(window_);
    viewer_.stop();
    editor_.shutdown();
    if (imgui_ready_) {
        ImGui_ImplOpenGL3_Shutdown();
        ImGui_ImplSDL3_Shutdown();
        ImGui::DestroyContext();
    }
    renderer_.shutdown();
    if (window_) SDL_DestroyWindow(window_);
    SDL_Quit();
}

bool App::init(std::string& error) {
    // libmpv is loaded and starts opening the file while the window is being created.
    std::string mpv_error;
    std::future<bool> mpv_ready = std::async(std::launch::async, [&] {
        if (!viewer_.start(settings_.volume, options_.mpv, mpv_error)) return false;
        if (settings_.repeat != Repeat::Off) viewer_.set_repeat(settings_.repeat);
        if (!options_.file.empty()) viewer_.open(options_.file);
        return true;
    });
    if (!options_.file.empty()) {
        current_ = options_.file;
        folder_.request(current_);
    }

    SDL_SetHint(SDL_HINT_APP_NAME, "premier-slop");
    if (!SDL_Init(SDL_INIT_VIDEO)) {
        error = SDL_GetError();
        return false;
    }
    log::perf("SDL ready");
    // The window is shown before the graphics driver is ready. Windows paints it black until the first swap.
    SDL_WindowFlags flags = SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIDDEN | SDL_WINDOW_HIGH_PIXEL_DENSITY;
    if (settings_.maximized) flags |= SDL_WINDOW_MAXIMIZED;
    window_ = SDL_CreateWindow("premier-slop", settings_.window_w, settings_.window_h, flags);
    if (!window_) {
        error = SDL_GetError();
        return false;
    }
    SDL_SetWindowMinimumSize(window_, 480, 270);
    SDL_ShowWindow(window_);
    log::perf("window shown");
    if (!renderer_.init(window_, error)) return false;
    SDL_GetWindowSizeInPixels(window_, &width_, &height_);
    log::perf("OpenGL ready");

    // libmpv starts decoding when it gets the context, so this goes before the UI.
    if (!mpv_ready.get()) {
        error = mpv_error;
        return false;
    }
    if (!viewer_.init_render(error)) return false;

    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGui::GetIO().IniFilename = nullptr;
    ui_.load_fonts();
    ui_.set_scale(SDL_GetWindowDisplayScale(window_));
    editor_.set_scale(SDL_GetWindowDisplayScale(window_));
    ImGui_ImplSDL3_InitForOther(window_);
    ImGui_ImplOpenGL3_Init("#version 330 core");
    imgui_ready_ = true;
    log::perf("UI ready");
    update_title();
    return true;
}

int App::run() {
    std::string error;
    if (!init(error)) {
        log::error("startup failed: {}", error);
        SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, "premier-slop",
                                 ("Не удалось запустить плеер.\n\n" + error).c_str(), window_);
        return 1;
    }
    // While the user drags or resizes the window, Windows runs its own loop inside SDL_PumpEvents.
    // SDL sends "exposed" events from there, and the picture keeps moving.
    SDL_AddEventWatch([](void* self, SDL_Event* e) {
        if (e->type == SDL_EVENT_WINDOW_EXPOSED && SDL_IsMainThread()) {
            auto* app = static_cast<App*>(self);
            app->redraw_ = std::max(app->redraw_, 1);
            app->frame();
        }
        return true;
    }, this);
    if (options_.bench) bench_ = std::make_unique<Bench>(viewer_, [this](int d) { return open_neighbour(d); });

    while (running_) {
        SDL_Event e;
        const int timeout = wait_timeout();
        if (timeout == 0 ? SDL_PollEvent(&e) : SDL_WaitEventTimeout(&e, timeout)) {
            do handle_event(e);
            while (SDL_PollEvent(&e));
        } else if (timeout > 0) {
            redraw_ = std::max(redraw_, 1);  // the panel or a message has to disappear
        }
        if (std::vector<std::string> list; folder_.take(list)) {
            files_ = std::move(list);
            files_ready_ = true;
            if (const int step = std::exchange(pending_step_, 0)) open_neighbour(step);
        }
        const bool shown = frame();
        repeat_folder();
        if (bench_ && !bench_->step(state_, shown)) running_ = false;
        if (options_.edit && !editor_.active() && frames_shown_ >= 1) {
            options_.edit = false;
            enter_editor();
        }
        if (!options_.shot.empty() && !options_.edit && (editor_.active() ? editor_.settled() : frames_shown_ >= 30)) {
            save_shot();
            running_ = false;
        }
    }

    if (!options_.bench && options_.shot.empty()) {
        const SDL_WindowFlags f = SDL_GetWindowFlags(window_);
        settings_.maximized = (f & SDL_WINDOW_MAXIMIZED) != 0;
        if (!(f & (SDL_WINDOW_MAXIMIZED | SDL_WINDOW_FULLSCREEN | SDL_WINDOW_MINIMIZED)))
            SDL_GetWindowSize(window_, &settings_.window_w, &settings_.window_h);
        if (!settings_.save(settings_path_)) log::warn("settings were not saved: {}", settings_path_);
    }
    return 0;
}

int App::wait_timeout() const {
    if (redraw_ > 0 || editor_.playing()) return 0;
    if (bench_ || !options_.shot.empty()) return 5;
    return ui_.next_change_ms();
}

bool App::frame() {
    if (in_frame_ || !imgui_ready_) return false;  // called again from the event watch
    in_frame_ = true;

    bool important = false;
    if (viewer_.take_changes(important)) {
        state_ = viewer_.state();
        // Every redraw waits for vsync and delays the next video frame, so do it only if the UI
        // that shows this state is on screen.
        if (important && ui_.visible()) redraw_ = std::max(redraw_, 1);
        if (state_.error_serial != seen_error_) {
            seen_error_ = state_.error_serial;
            ui_.toast(std::format("{}\n{}", state_.error, to_utf8(to_path(state_.path).filename())), true);
            redraw_ = std::max(redraw_, 2);
        }
    }

    int w = 0, h = 0;
    SDL_GetWindowSizeInPixels(window_, &w, &h);
    const bool minimized = (SDL_GetWindowFlags(window_) & SDL_WINDOW_MINIMIZED) || w <= 0 || h <= 0;
    const bool resized = !minimized && (w != width_ || h != height_);
    bool new_frame = viewer_.poll_frame();
    if (minimized) {
        if (new_frame) viewer_.skip_frame();
        redraw_ = 0;
        in_frame_ = false;
        return false;
    }
    if (editor_.active()) {
        // The viewer is paused under the editor; its last frame is shown until the editor has one.
        if (new_frame) viewer_.skip_frame();
        width_ = w;
        height_ = h;
        const bool changed = editor_.tick();
        show_editor_message();
        if (changed || resized || redraw_ > 0) {
            renderer_.begin_editor_frame(w, h, editor_.video_area(w, h), state_.height > 0 ? state_.width / state_.height : 0);
            ImGui_ImplOpenGL3_NewFrame();
            ImGui_ImplSDL3_NewFrame();
            ImGui::NewFrame();
            editor_.draw_ui();
            ui_.draw_messages();
            ImGui::Render();
            ImGui_ImplOpenGL3_RenderDrawData(ImGui::GetDrawData());
            if (redraw_ > 0) --redraw_;
            renderer_.swap();
        }
        if (editor_.wants_exit()) leave_editor();
        in_frame_ = false;
        return false;
    }
    editor_.poll_background();
    show_editor_message();
    if (new_frame || (resized && renderer_.has_video())) {
        const bool drawn = viewer_.render(renderer_.video_target(w, h), resized);
        if (drawn) renderer_.set_has_video();
        new_frame = new_frame && drawn;
    }
    width_ = w;
    height_ = h;

    if (new_frame || resized || redraw_ > 0) {
        renderer_.begin_frame(w, h);
        // With the panel hidden, playback is a plain copy without any UI work.
        if (redraw_ > 0 || ui_.visible() || current_.empty()) {
            ImGui_ImplOpenGL3_NewFrame();
            ImGui_ImplSDL3_NewFrame();
            ImGui::NewFrame();
            const bool full = (SDL_GetWindowFlags(window_) & SDL_WINDOW_FULLSCREEN) != 0;
            const UiActions a = ui_.draw({state_, settings_.volume, speed_, full, !current_.empty(), settings_.repeat, settings_.shuffle});
            ImGui::Render();
            ImGui_ImplOpenGL3_RenderDrawData(ImGui::GetDrawData());
            if (redraw_ > 0) --redraw_;
            apply(a);
        }
        renderer_.swap();
        if (new_frame) {
            viewer_.report_swap();
            if (++frames_shown_ == 1 && warm_up_) warm_up_->first_frame_shown();
        }
    }
    in_frame_ = false;
    return new_frame;
}

// ---------------------------------------------------------------- actions

void App::show_editor_message() {
    auto m = editor_.take_message();
    if (m.text.empty()) return;
    ui_.toast(std::move(m.text), m.error);
    redraw_ = std::max(redraw_, 2);
}

void App::enter_editor() {
    if (editor_.active() || !state_.loaded || !state_.has_video) return;
    viewer_.set_paused(true);
    log::info("editor: open {} at {:.3f}", current_, state_.time);
    editor_.enter(current_, state_.time);
    redraw_ = std::max(redraw_, 3);
}
void App::leave_editor() {
    if (!editor_.active()) return;
    viewer_.seek_to(editor_.leave(), true);
    redraw_ = std::max(redraw_, 3);
    ui_.poke();
}

bool App::confirm_quit() {
    if (!editor_.exporting()) return true;
    const SDL_MessageBoxButtonData buttons[] = {{SDL_MESSAGEBOX_BUTTON_ESCAPEKEY_DEFAULT, 0, "Продолжить экспорт"},
                                                {0, 1, "Закрыть"}};
    const SDL_MessageBoxData box{SDL_MESSAGEBOX_WARNING, window_, "premier-slop",
                                 "Экспорт ещё идёт. Закрыть программу и отменить его?", 2, buttons, nullptr};
    int id = 1;
    return !SDL_ShowMessageBox(&box, &id) || id == 1;
}

void App::open(const std::string& path) {
    if (editor_.active()) editor_.leave();
    current_ = platform::absolute_path(path);
    files_ready_ = false;
    pending_step_ = 0;
    speed_ = 1.0;
    log::info("open: {}", current_);
    opened_by_repeat_ = false;
    viewer_.open(current_);
    state_ = viewer_.state();  // the end or the error of the previous file must not be seen again
    folder_.request(current_);
    update_title();
    redraw_ = std::max(redraw_, 2);
}

bool App::open_neighbour(int step) {
    if (current_.empty()) return false;
    // The previous list is still good while the same folder is being scanned again.
    const bool same_folder = !files_.empty() && to_path(files_[0]).parent_path() == to_path(current_).parent_path();
    if (!files_ready_ && !same_folder) {
        pending_step_ += step;
        return true;
    }
    const bool wrap = settings_.repeat == Repeat::Folder;
    std::string next;
    if (settings_.shuffle) {
        update_shuffle(shuffled_, files_, current_, random_);
        next = shuffled_neighbour(shuffled_, current_, step, wrap);
    } else {
        next = neighbour(files_, current_, step, wrap);
    }
    if (wrap && state_.loaded && (next.empty() || next == current_)) {  // nothing else in the folder
        viewer_.seek_to(0, true);
        viewer_.set_paused(false);
        state_.eof = false;
        return true;
    }
    if (next.empty()) {
        if (settings_.shuffle) ui_.toast(step > 0 ? "Это последний файл в перемешанном списке" : "Это первый файл в перемешанном списке");
        else ui_.toast(step > 0 ? "Это последний файл в папке" : "Это первый файл в папке");
        redraw_ = std::max(redraw_, 2);
        return false;
    }
    open(next);
    return true;
}

void App::repeat_folder() {
    // While the user drags the slider to the end or edits, the file stays. pending_step_: already asked.
    if (settings_.repeat != Repeat::Folder || editor_.active() || ui_.dragging() || pending_step_ != 0) return;
    if (state_.loaded && state_.eof && !state_.paused) {
        broken_in_row_ = 0;
    } else if (opened_by_repeat_ && !state_.loaded && !state_.error.empty()) {
        if (++broken_in_row_ >= files_.size()) {
            opened_by_repeat_ = false;
            return;
        }
    } else {
        return;
    }
    if (open_neighbour(1)) opened_by_repeat_ = true;
}

void App::set_repeat(Repeat r) {
    settings_.repeat = r;
    viewer_.set_repeat(r);
    ui_.toast(r == Repeat::One ? "Повтор файла" : r == Repeat::Folder ? "Повтор всей папки" : "Повтор выключен");
}
void App::set_shuffle(bool on) {
    settings_.shuffle = on;
    shuffled_.clear();  // every time a new order
    ui_.toast(on ? "Файлы папки перемешаны" : "Файлы папки по порядку");
}

void App::show_open_dialog() {
    static const std::string pattern = [] {
        std::string s;
        for (const char* e : kVideoExtensions) s += (s.empty() ? "" : ";") + std::string(e);
        return s;
    }();
    static const SDL_DialogFileFilter filters[] = {{"Видео", pattern.c_str()}, {"Все файлы", "*"}};
    SDL_ShowOpenFileDialog([](void*, const char* const* files, int) {
        if (files && files[0]) post_open(files[0]);  // may be called from another thread
    }, nullptr, window_, filters, 2, nullptr, false);
}

void App::toggle_pause() {
    if (!state_.loaded) return;
    if (state_.eof) {
        viewer_.seek_to(0, true);
        viewer_.set_paused(false);
        return;
    }
    // Changed locally at once, so that two quick presses do not send the same command twice.
    state_.paused = !state_.paused;
    viewer_.set_paused(state_.paused);
}

void App::toggle_fullscreen() {
    const bool full = (SDL_GetWindowFlags(window_) & SDL_WINDOW_FULLSCREEN) != 0;
    if (!SDL_SetWindowFullscreen(window_, !full)) log::warn("fullscreen: {}", SDL_GetError());
}

void App::set_speed(double speed) {
    speed_ = speed;
    viewer_.set_speed(speed);
    ui_.toast(std::format("Скорость {}x", speed));
}
void App::change_speed(int direction) {
    static constexpr double steps[] = {0.25, 0.5, 0.75, 1, 1.25, 1.5, 2, 3, 4};
    if (direction > 0) {
        const auto* it = std::upper_bound(std::begin(steps), std::end(steps), speed_);
        set_speed(it == std::end(steps) ? speed_ : *it);
    } else {
        const auto* it = std::lower_bound(std::begin(steps), std::end(steps), speed_);
        set_speed(it == std::begin(steps) ? speed_ : *(it - 1));
    }
}
void App::set_volume(float volume) {
    settings_.volume = std::clamp(volume, 0.f, 100.f);
    viewer_.set_volume(settings_.volume);
    editor_.set_volume(settings_.volume);
}

void App::apply(const UiActions& a) {
    if (a.toggle_pause) toggle_pause();
    if (a.previous) open_neighbour(-1);
    if (a.next) open_neighbour(1);
    if (a.fullscreen) toggle_fullscreen();
    if (a.open) show_open_dialog();
    if (a.seek_fast) viewer_.seek_to(*a.seek_fast, false);
    if (a.seek_exact) viewer_.seek_to(*a.seek_exact, true);
    if (a.volume) set_volume(*a.volume);
    if (a.speed) set_speed(*a.speed);
    if (a.audio) viewer_.set_audio(*a.audio);
    if (a.repeat) set_repeat(*a.repeat);
    if (a.shuffle) set_shuffle(*a.shuffle);
}

void App::update_title() {
    const std::string name = current_.empty() ? "" : to_utf8(to_path(current_).filename()) + " - ";
    SDL_SetWindowTitle(window_, (name + "premier-slop").c_str());
}

// ---------------------------------------------------------------- input

void App::handle_event(const SDL_Event& e) {
    if (e.type == g_wake_event) {
        g_wake_queued = false;
        return;
    }
    if (e.type == g_open_event) {
        char* path = static_cast<char*>(e.user.data1);
        if (path && *path) open(path);
        SDL_free(path);
        if (SDL_GetWindowFlags(window_) & SDL_WINDOW_MINIMIZED) SDL_RestoreWindow(window_);
        SDL_RaiseWindow(window_);
        return;
    }
    ImGui_ImplSDL3_ProcessEvent(&e);
    redraw_ = std::max(redraw_, 3);
    switch (e.type) {
        case SDL_EVENT_QUIT: running_ = !confirm_quit(); break;
        case SDL_EVENT_KEY_DOWN: handle_key(e); break;
        case SDL_EVENT_MOUSE_MOTION:
            if (e.motion.xrel != 0 || e.motion.yrel != 0) ui_.poke();
            break;
        case SDL_EVENT_WINDOW_MOUSE_LEAVE: ui_.hide(); break;
        case SDL_EVENT_MOUSE_BUTTON_DOWN:
            if (!editor_.active() && e.button.button == SDL_BUTTON_LEFT && e.button.clicks == 2 && !ImGui::GetIO().WantCaptureMouse)
                toggle_fullscreen();
            break;
        case SDL_EVENT_DROP_FILE:
            if (e.drop.data) open(e.drop.data);
            SDL_RaiseWindow(window_);
            break;
        case SDL_EVENT_WINDOW_DISPLAY_SCALE_CHANGED: 
            ui_.set_scale(SDL_GetWindowDisplayScale(window_));
            editor_.set_scale(SDL_GetWindowDisplayScale(window_));
            break;
        default: break;
    }
}

void App::handle_key(const SDL_Event& e) {
    const bool shift = (e.key.mod & SDL_KMOD_SHIFT) != 0;
    const bool ctrl = (e.key.mod & SDL_KMOD_CTRL) != 0;
    if (e.key.mod & SDL_KMOD_ALT) return;
    // Physical keys: shortcuts must work with the Russian layout too.
    if (editor_.key(e.key.scancode, shift, ctrl, e.key.repeat)) return;
    if (ctrl) {
        if (e.key.scancode == SDL_SCANCODE_O && !e.key.repeat) show_open_dialog();
        return;
    }
    auto volume = [&](float d) {
        set_volume(settings_.volume + d);
        ui_.toast(std::format("Громкость {:.0f}%", settings_.volume));
    };
    auto seek = [&](double s) {
        viewer_.seek_by(s);
        ui_.poke();
    };
    switch (e.key.scancode) {
        case SDL_SCANCODE_SPACE: if (!e.key.repeat) toggle_pause(); break;
        case SDL_SCANCODE_LEFT: seek(shift ? -1 : -5); break;
        case SDL_SCANCODE_RIGHT: seek(shift ? 1 : 5); break;
        case SDL_SCANCODE_COMMA: viewer_.step_frame(-1); break;
        case SDL_SCANCODE_PERIOD: viewer_.step_frame(1); break;
        case SDL_SCANCODE_LEFTBRACKET: change_speed(-1); break;
        case SDL_SCANCODE_RIGHTBRACKET: change_speed(1); break;
        case SDL_SCANCODE_BACKSPACE: set_speed(1); break;
        case SDL_SCANCODE_PAGEUP: open_neighbour(-1); break;
        case SDL_SCANCODE_PAGEDOWN: open_neighbour(1); break;
        case SDL_SCANCODE_UP: volume(5); break;
        case SDL_SCANCODE_DOWN: volume(-5); break;
        case SDL_SCANCODE_F: if (!e.key.repeat) toggle_fullscreen(); break;
        case SDL_SCANCODE_R: if (!e.key.repeat) set_repeat(next_repeat(settings_.repeat)); break;
        case SDL_SCANCODE_S: if (!e.key.repeat) set_shuffle(!settings_.shuffle); break;
        case SDL_SCANCODE_E: if (!e.key.repeat) enter_editor(); break;
        case SDL_SCANCODE_ESCAPE:
            if (SDL_GetWindowFlags(window_) & SDL_WINDOW_FULLSCREEN) toggle_fullscreen();
            else leave_editor();
            break;
        default: break;
    }
}

void App::save_shot() {
    ui_.poke();
    redraw_ = 3;
    if (editor_.active()) editor_.tick();
    if (editor_.active()) renderer_.begin_editor_frame(width_, height_, editor_.video_area(width_, height_), 0);
    else renderer_.begin_frame(width_, height_);
    for (int i = 0; i < 3; ++i) {
        ImGui_ImplOpenGL3_NewFrame();
        ImGui_ImplSDL3_NewFrame();
        ImGui::NewFrame();
        if (editor_.active()) editor_.draw_ui();
        else ui_.draw({state_, settings_.volume, speed_, false, !current_.empty(), settings_.repeat, settings_.shuffle});
        ImGui::Render();
    }
    ImGui_ImplOpenGL3_RenderDrawData(ImGui::GetDrawData());
    auto px = renderer_.read_window(width_, height_);
    SDL_Surface* s = SDL_CreateSurfaceFrom(width_, height_, SDL_PIXELFORMAT_RGBA32, px.data(), width_ * 4);
    if (!s || !SDL_SavePNG(s, options_.shot.c_str())) log::error("shot: {}", SDL_GetError());
    SDL_DestroySurface(s);
}

}  // namespace ps
