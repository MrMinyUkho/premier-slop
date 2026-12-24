#include "viewer/viewer.h"

#include <cstring>
#include <format>

#include "app/log.h"
#include "platform/platform.h"
#include "viewer/audio_graph.h"
#include "viewer/mpv_api.h"

namespace ps {
namespace {
bool ok(int rc, const char* what) {
    if (rc >= 0) return true;
    log::error("mpv: {}: {}", what, mpv.error_string(rc));
    return false;
}

const mpv_node* find(const mpv_node& map, const char* key) {
    if (map.format != MPV_FORMAT_NODE_MAP) return nullptr;
    for (int i = 0; i < map.u.list->num; ++i)
        if (!std::strcmp(map.u.list->keys[i], key)) return &map.u.list->values[i];
    return nullptr;
}
std::string text(const mpv_node& map, const char* key) {
    const mpv_node* n = find(map, key);
    return n && n->format == MPV_FORMAT_STRING ? n->u.string : "";
}

std::string error_text(int code) {
    switch (code) {
        case MPV_ERROR_LOADING_FAILED: return "Не удалось открыть файл";
        case MPV_ERROR_UNKNOWN_FORMAT: return "Формат файла не распознан или файл повреждён";
        case MPV_ERROR_NOTHING_TO_PLAY: return "В файле нет ни видео, ни звука";
        case MPV_ERROR_AO_INIT_FAILED: return "Не удалось открыть аудиоустройство";
        case MPV_ERROR_VO_INIT_FAILED: return "Не удалось запустить вывод видео";
        default: return "Ошибка воспроизведения";
    }
}
}  // namespace

Viewer::~Viewer() { stop(); }

bool Viewer::start(float volume, const MpvOptions& extra, std::string& error) {
    if (!mpv.load(error)) return false;
    log::perf("libmpv loaded");
    mpv_ = mpv.create();
    if (!mpv_) {
        error = "mpv_create failed";
        return false;
    }
    const std::pair<const char*, std::string> options[] = {
        {"vo", "libmpv"},
        {"hwdec", "auto-safe"},
        {"keep-open", "yes"},
        {"idle", "yes"},
        {"config", "no"},
        {"terminal", "no"},
        {"osd-level", "0"},
        {"osc", "no"},
        {"load-scripts", "no"},
        // Built-in Lua scripts of the mpv player, none is used here.
        {"load-stats-overlay", "no"},
        {"load-console", "no"},
        {"load-auto-profiles", "no"},
        {"load-select", "no"},
        {"load-positioning", "no"},
        {"load-commands", "no"},
        // Compiled shaders are kept between runs.
        {"gpu-shader-cache-dir", platform::data_dir() + "/shader-cache"},
        {"ytdl", "no"},
        {"input-default-bindings", "no"},
        {"input-vo-keyboard", "no"},
        {"input-media-keys", "no"},
        {"audio-client-name", "premier-slop"},
        // The main loop shows a frame as soon as it arrives; mpv must not block inside render().
        {"video-timing-offset", "0"},
        {"volume", std::format("{}", volume)},
    };
    for (const auto& [name, value] : options) ok(mpv.set_option_string(mpv_, name, value.c_str()), name);
    for (const auto& [name, value] : extra) {
        if (name == "renderer") renderer_ = value;
        else ok(mpv.set_option_string(mpv_, name.c_str(), value.c_str()), name.c_str());
    }
    ok(mpv.request_log_messages(mpv_, "warn"), "request_log_messages");
    if (const int rc = mpv.initialize(mpv_); rc < 0) {
        error = std::format("mpv_initialize: {}", mpv.error_string(rc));
        return false;
    }
    ok(mpv.observe_property(mpv_, 0, "time-pos", MPV_FORMAT_DOUBLE), "observe time-pos");
    ok(mpv.observe_property(mpv_, 0, "duration", MPV_FORMAT_DOUBLE), "observe duration");
    ok(mpv.observe_property(mpv_, 0, "dwidth", MPV_FORMAT_DOUBLE), "observe dwidth");
    ok(mpv.observe_property(mpv_, 0, "dheight", MPV_FORMAT_DOUBLE), "observe dheight");
    ok(mpv.observe_property(mpv_, 0, "pause", MPV_FORMAT_FLAG), "observe pause");
    ok(mpv.observe_property(mpv_, 0, "eof-reached", MPV_FORMAT_FLAG), "observe eof-reached");
    ok(mpv.observe_property(mpv_, 0, "hwdec-current", MPV_FORMAT_STRING), "observe hwdec-current");
    // Runs after the file is opened and before tracks are selected: the audio track is chosen here,
    // and the file waits here if the render context does not exist yet.
    ok(mpv.hook_add(mpv_, 0, "on_preloaded", 0), "hook on_preloaded");
    events_ = std::thread([this] { run_events(); });
    log::perf("mpv initialized");
    return true;
}

bool Viewer::init_render(std::string& error) {
    mpv_opengl_init_params gl{&Renderer::proc_address, nullptr};
    mpv_render_param params[] = {
        {MPV_RENDER_PARAM_API_TYPE, const_cast<char*>(MPV_RENDER_API_TYPE_OPENGL)},
        {MPV_RENDER_PARAM_OPENGL_INIT_PARAMS, &gl},
        {renderer_.empty() ? MPV_RENDER_PARAM_INVALID : MPV_RENDER_PARAM_RENDERER, renderer_.data()},
        {MPV_RENDER_PARAM_INVALID, nullptr},
    };
    const int rc = mpv.render_context_create(&render_, mpv_, params);
    if (rc < 0) {
        error = std::format("mpv_render_context_create: {}", mpv.error_string(rc));
        return false;
    }
    mpv.render_context_set_update_callback(render_, [](void* p) { static_cast<Viewer*>(p)->wake_(); }, this);
    {
        std::lock_guard lock(m_);
        render_ready_ = true;
    }
    cv_.notify_all();
    log::perf("mpv render context ready");
    return true;
}

void Viewer::stop() {
    if (!mpv_) return;
    {
        std::lock_guard lock(m_);
        stop_ = true;
    }
    cv_.notify_all();
    mpv.wakeup(mpv_);
    if (events_.joinable()) events_.join();
    if (render_) mpv.render_context_free(render_);
    render_ = nullptr;
    mpv.terminate_destroy(mpv_);
    mpv_ = nullptr;
}

// ---------------------------------------------------------------- commands

bool Viewer::command(std::initializer_list<const char*> args) {
    std::vector<const char*> v(args);
    v.push_back(nullptr);
    return ok(mpv.command_async(mpv_, 0, v.data()), v[0]);
}
void Viewer::set(const char* name, const std::string& value) { command({"set", name, value.c_str()}); }

void Viewer::open(const std::string& path) {
    {
        std::lock_guard lock(m_);
        const auto serial = state_.error_serial;
        const bool paused = state_.paused;
        state_ = {};
        state_.path = path;
        state_.loading = true;
        state_.error_serial = serial;
        state_.paused = paused;
    }
    loaded_ = false;
    opened_at_ = Clock::now().time_since_epoch().count();
    first_frame_pending_ = true;
    set("pause", "no");
    set("speed", "1");
    command({"loadfile", path.c_str(), "replace"});
    changed(true);
}

void Viewer::set_paused(bool paused) { set("pause", paused ? "yes" : "no"); }
void Viewer::seek_to(double s, bool exact) {
    command({"seek", std::format("{:.6f}", s).c_str(), exact ? "absolute+exact" : "absolute+keyframes"});
}
void Viewer::seek_by(double s) { command({"seek", std::format("{:.6f}", s).c_str(), "relative+exact"}); }
void Viewer::step_frame(int d) { command({d < 0 ? "frame-back-step" : "frame-step"}); }
void Viewer::set_speed(double s) { set("speed", std::format("{}", s)); }
void Viewer::set_volume(float v) { set("volume", std::format("{}", v)); }

void Viewer::set_repeat(Repeat r) {
    set("loop-file", r == Repeat::One ? "inf" : "no");
    // Without the pause at the end, `paused` still tells whether the user wants playback to go on.
    set("keep-open-pause", r == Repeat::Folder ? "no" : "yes");
}

// The track with the ready sum, if there is something else besides it.
static const AudioTrackInfo* ready_mix(const std::vector<AudioTrackInfo>& tracks) {
    if (tracks.size() > 1)
        for (const auto& t : tracks) if (t.mix) return &t;
    return nullptr;
}

void Viewer::set_audio(int64_t id) {
    std::vector<int64_t> ids;
    {
        std::lock_guard lock(m_);
        if (state_.audio.size() < 2) return;
        const AudioTrackInfo* mix = ready_mix(state_.audio);
        for (const auto& t : state_.audio) if (&t != mix) ids.push_back(t.id);
        state_.audio_id = id;
    }
    if (id == 0 && ids.size() == 1) id = ids[0];  // one track besides the ready sum
    if (id == 0) {
        set("aid", "no");  // a track cannot be selected and used by the graph at the same time
        set("lavfi-complex", build_mix_graph(ids));
    } else {
        set("lavfi-complex", "");
        set("aid", std::to_string(id));
    }
    changed(true);
}

// ---------------------------------------------------------------- state

ViewerState Viewer::state() {
    std::lock_guard lock(m_);
    return state_;
}
bool Viewer::take_changes(bool& important) {
    const bool d = dirty_.exchange(false);
    important = important_.exchange(false);
    return d;
}
void Viewer::changed(bool important) {
    if (important) important_ = true;
    if (!dirty_.exchange(true) || important) wake_();
}
void Viewer::fail(const std::string& t) {
    {
        std::lock_guard lock(m_);
        state_.error = t;
        ++state_.error_serial;
        state_.loading = false;
    }
    changed(true);
}

// ---------------------------------------------------------------- events thread

void Viewer::run_events() {
    while (!stop_) {
        const mpv_event* e = mpv.wait_event(mpv_, -1);
        if (e->event_id == MPV_EVENT_SHUTDOWN) return;
        if (e->event_id != MPV_EVENT_NONE) handle(*e);
    }
}

void Viewer::handle(const mpv_event& e) {
    switch (e.event_id) {
        case MPV_EVENT_LOG_MESSAGE: {
            const auto* m = static_cast<mpv_event_log_message*>(e.data);
            std::string t = m->text;
            while (!t.empty() && t.back() == '\n') t.pop_back();
            log::warn("mpv/{}: {}", m->prefix, t);
            break;
        }
        case MPV_EVENT_COMMAND_REPLY:
            // Seeking or stepping right after a file change is refused by mpv; harmless.
            if (e.error < 0) log::info("mpv command failed: {}", mpv.error_string(e.error));
            break;
        case MPV_EVENT_HOOK: {
            {
                std::unique_lock lock(m_);
                cv_.wait(lock, [this] { return render_ready_ || stop_; });
            }
            if (!stop_) on_preloaded();
            ok(mpv.hook_continue(mpv_, static_cast<mpv_event_hook*>(e.data)->id), "hook_continue");
            break;
        }
        case MPV_EVENT_FILE_LOADED: {
            mpv_node vid{};
            const bool has_video = mpv.get_property(mpv_, "current-tracks/video/id", MPV_FORMAT_NODE, &vid) >= 0;
            if (has_video) mpv.free_node_contents(&vid);
            {
                std::lock_guard lock(m_);
                state_.loading = false;
                state_.loaded = true;
                state_.eof = false;  // could still belong to the previous file
                state_.has_video = has_video;
            }
            loaded_ = true;
            changed(true);
            break;
        }
        case MPV_EVENT_END_FILE: {
            const auto* end = static_cast<mpv_event_end_file*>(e.data);
            if (end->reason != MPV_END_FILE_REASON_ERROR) break;
            log::error("playback failed: {}", mpv.error_string(end->error));
            fail(error_text(end->error));
            break;
        }
        case MPV_EVENT_PLAYBACK_RESTART:
            changed(true);
            break;
        case MPV_EVENT_PROPERTY_CHANGE: on_property(e); break;
        case MPV_EVENT_QUEUE_OVERFLOW: log::warn("mpv event queue overflow"); break;
        default: break;
    }
}

std::vector<AudioTrackInfo> Viewer::read_audio_tracks() {
    std::vector<AudioTrackInfo> out;
    mpv_node list{};
    if (!ok(mpv.get_property(mpv_, "track-list", MPV_FORMAT_NODE, &list), "track-list")) return out;
    if (list.format == MPV_FORMAT_NODE_ARRAY) {
        for (int i = 0; i < list.u.list->num; ++i) {
            const mpv_node& t = list.u.list->values[i];
            const mpv_node* id = find(t, "id");
            if (text(t, "type") != "audio" || !id || id->format != MPV_FORMAT_INT64) continue;
            std::string handler, title = text(t, "title");
            if (const mpv_node* meta = find(t, "metadata")) {
                handler = text(*meta, "handler_name");
                if (handler.empty()) handler = text(*meta, "HANDLER_NAME");  // MKV
                if (title.empty()) title = text(*meta, "name");              // MP4
            }
            TrackName n = describe_track(out.size(), handler, title);
            log::info("audio track {}: {} ({})", id->u.int64, handler, n.label);
            out.push_back({id->u.int64, std::move(n.label), n.mix});
        }
    }
    mpv.free_node_contents(&list);
    return out;
}

void Viewer::on_preloaded() {
    auto tracks = read_audio_tracks();
    // One track plays: the ready sum, or else the first one.
    const AudioTrackInfo* mix = ready_mix(tracks);
    const int64_t id = mix ? mix->id : tracks.empty() ? 0 : tracks[0].id;
    // Always set both: the previous file could have left its own graph or track number.
    ok(mpv.set_property_string(mpv_, "lavfi-complex", ""), "lavfi-complex");
    ok(mpv.set_property_string(mpv_, "aid", id ? std::to_string(id).c_str() : "auto"), "aid");
    std::lock_guard lock(m_);
    state_.audio_id = id;
    state_.audio = std::move(tracks);
}

void Viewer::on_property(const mpv_event& e) {
    const auto* p = static_cast<mpv_event_property*>(e.data);
    const std::string_view name = p->name;
    if (name == "hwdec-current") {
        if (p->format == MPV_FORMAT_STRING) log::info("hwdec: {}", *static_cast<char**>(p->data));
        return;
    }
    bool important = true;
    {
        std::lock_guard lock(m_);
        const double d = p->format == MPV_FORMAT_DOUBLE ? *static_cast<double*>(p->data) : 0.0;
        const bool f = p->format == MPV_FORMAT_FLAG && *static_cast<int*>(p->data) != 0;
        if (name == "time-pos") {
            if (p->format == MPV_FORMAT_NONE) return;
            state_.time = d;
            // While video is playing, new frames redraw the window anyway.
            important = state_.paused || !state_.has_video;
        } else if (name == "duration") {
            state_.duration = d;
        } else if (name == "dwidth" || name == "dheight") {
            (name == "dwidth" ? state_.width : state_.height) = d;
            important = false;
        } else if (name == "pause") {
            state_.paused = f;
        } else if (name == "eof-reached") {
            state_.eof = f;
        }
    }
    changed(important);
}

// ---------------------------------------------------------------- rendering

bool Viewer::poll_frame() {
    return render_ && (mpv.render_context_update(render_) & MPV_RENDER_UPDATE_FRAME) != 0;
}

bool Viewer::render(const Renderer::Target& t, bool redraw) {
    mpv_render_frame_info info{};
    mpv.render_context_get_info(render_, {MPV_RENDER_PARAM_NEXT_FRAME_INFO, &info});
    if (!redraw && !(info.flags & MPV_RENDER_FRAME_INFO_PRESENT)) {
        skip_frame();
        return false;
    }
    mpv_opengl_fbo fbo{t.fbo, t.w, t.h, t.internal_format};
    int flip = 1, block = 0;
    mpv_render_param params[] = {
        {MPV_RENDER_PARAM_OPENGL_FBO, &fbo},
        {MPV_RENDER_PARAM_FLIP_Y, &flip},
        {MPV_RENDER_PARAM_BLOCK_FOR_TARGET_TIME, &block},
        {MPV_RENDER_PARAM_INVALID, nullptr},
    };
    return ok(mpv.render_context_render(render_, params), "render");
}

void Viewer::skip_frame() {
    int skip = 1, block = 0;
    mpv_render_param params[] = {
        {MPV_RENDER_PARAM_SKIP_RENDERING, &skip},
        {MPV_RENDER_PARAM_BLOCK_FOR_TARGET_TIME, &block},
        {MPV_RENDER_PARAM_INVALID, nullptr},
    };
    ok(mpv.render_context_render(render_, params), "skip");
}

void Viewer::report_swap() {
    mpv.render_context_report_swap(render_);
    if (loaded_ && first_frame_pending_.exchange(false)) {
        const Clock::time_point t{Clock::duration{opened_at_.load()}};
        log::perf("first frame: {:.1f} ms after open, {:.1f} ms after process start", ms_since(t),
                  platform::process_age_ms());
    }
}

}  // namespace ps
