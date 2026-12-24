#include "app/editor_mode.h"

#include <SDL3/SDL_scancode.h>
#include <imgui.h>

#include <algorithm>
#include <format>

#include "app/log.h"
#include "platform/platform.h"
#include "render/export_renderer.h"

namespace ps {

EditorMode::EditorMode(Settings& settings, Renderer& renderer, std::function<void()> wake)
    : settings_(settings), renderer_(renderer), wake_(std::move(wake)) {}
EditorMode::~EditorMode() = default;

void EditorMode::shutdown() { exporter_.reset(); }

void EditorMode::enter(const std::string& path, double seconds) {
    if (editor_) return;
    entered_ = Clock::now();
    first_frame_pending_ = true;
    error_shown_ = false;
    std::erase_if(closing_, [](auto& f) { return f.wait_for(std::chrono::seconds(0)) == std::future_status::ready; });
    if (session_.path != path) {
        session_ = {};
        session_.path = path;
        ui_.reset();
    }
    renderer_.drop_picture();
    editor_ = std::make_unique<Editor>(session_, int64_t(seconds * 1e6), true, wake_);
    editor_->set_volume(settings_.volume);
}

// Loads the drivers of all video cards, so it waits until the first frame is on screen.
void EditorMode::probe_encoders() {
    if (encoders_.empty() && !probing_.valid()) {
        probing_ = std::async(std::launch::async, [wake = wake_] {
            auto list = working_encoders(platform::data_dir() + "/encoders.txt");
            wake();
            return list;
        });
    }
}

double EditorMode::leave() {
    if (!editor_) return 0;
    editor_->pause();
    editor_->drop_edge();
    ui_.set_drawing(false);
    const double at = double(editor_->cursor()) / 1e6;
    if (editor_->ready()) session_ = editor_->session();
    closing_.push_back(std::async(std::launch::async, [e = std::shared_ptr<Editor>(std::move(editor_))]() mutable { e.reset(); }));
    renderer_.drop_picture();
    return at;
}

Renderer::Rect EditorMode::video_area(int w, int h) const {
    return {0, 0, float(w), std::max(1.f, float(h) - (editor_ && editor_->ready() ? ui_.height(editor_->project(), float(h)) : ui_.height(0, float(h))))};
}

bool EditorMode::tick() {
    bool redraw = false;
    if (probing_.valid() && probing_.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
        encoders_ = probing_.get();
        for (const ExportName& c : kCodecs) {
            ExportChoices::Codec& codec = choices_.codecs.emplace_back(c.id, c.label);
            for (const EncoderSpec& e : encoder_table())
                if (codec.id == e.codec)
                    codec.renderers.push_back({e.renderer, renderer_label(e), std::find(encoders_.begin(), encoders_.end(), e.name) != encoders_.end()});
        }
        redraw = true;
    }
    if (exporter_) {
        const auto before = export_view_;
        update_export();
        redraw |= before.state != export_view_.state || before.progress != export_view_.progress ||
                  before.encoder != export_view_.encoder;
    }
    if (!editor_) return false;

    redraw |= editor_->tick();
    if (editor_->take_new_frame()) {
        const AVFrame& f = *editor_->frame()->data;
        if (!renderer_.upload(f, editor_->video().info().rotation)) log::error("editor: the frame was not uploaded");
    }
    if (const auto& f = editor_->frame()) redraw |= renderer_.set_masks(active_masks(editor_->project().masks, f->pts, f->end));
    if (editor_->frame_is_exact()) {
        if (first_frame_pending_) {
            first_frame_pending_ = seek_pending_ = false;
            probe_encoders();
            log::perf("editor: first frame after {:.1f} ms", ms_since(entered_));
        } else if (seek_pending_ && !editor_->playing()) {
            seek_pending_ = false;
            log::perf("editor: exact seek {:.1f} ms", ms_since(sought_));
        }
    }
    if (!error_shown_)
        if (const std::string e = editor_->error(); !e.empty()) {
            error_shown_ = true;
            message_ = {"Редактор не смог открыть файл\n" + e, true};
            exit_ = true;
        }
    return redraw || editor_->playing();
}

void EditorMode::poll_background() {
    if (editor_ || !exporting_shown()) return;
    update_export();
    if (export_view_.state == ExportView::State::Done) message_ = {"Экспорт готов: " + export_view_.text, false};
    if (export_view_.state == ExportView::State::Failed) message_ = {"Экспорт не удался: " + export_view_.text, true};
}

void EditorMode::draw_ui() {
    if (!editor_) return;
    const ImVec2 size = ImGui::GetIO().DisplaySize;
    const Renderer::Rect r = renderer_.picture_rect(video_area(int(size.x), int(size.y)));
    const auto& frame = editor_->frame();
    const EditorActions a = ui_.draw({editor_->project(), editor_->ready(), editor_->cursor(),
                                      editor_->playing(), editor_->can_undo(),
                                      editor_->can_redo(), editor_->selected(), choices_, settings_.exporting,
                                      export_view_, editor_->video().opened() ? editor_->video().info().audio_names : std::vector<std::string>{},
                                      [this](size_t t, int64_t from, int64_t to) { return editor_->peak(t, from, to); },
                                      {r.x, r.y, r.w, r.h}, frame ? frame->pts : 0, frame ? frame->end : 0});
    if (a.pause) editor_->pause();
    if (a.masks) apply_masks(*a.masks, a.commit_masks);
    if (a.track) apply_track(*a.track, a.commit_track);
    if (a.toggle_play) editor_->toggle_play();
    if (a.split && editor_->split()) log_edit("split");
    if (a.remove && editor_->remove_selected()) log_edit("remove");
    if (a.undo && editor_->undo()) log_edit("undo");
    if (a.redo && editor_->redo()) log_edit("redo");
    if (a.select) editor_->select(a.select);
    if (a.seek) {
        editor_->seek(*a.seek);
        if (!seek_pending_) sought_ = Clock::now();
        seek_pending_ = true;
    }
    if (a.drag) editor_->drag_edge(a.drag->index, a.drag->edge, a.drag->t);
    if (a.drop) {
        editor_->drop_edge();
        log_edit("edge");
    }
    if (a.settings) settings_.exporting = *a.settings;
    if (a.start_export) start_export();
    if (a.cancel_export && exporter_) exporter_->cancel();
    if (a.show_file && exporter_) platform::show_in_folder(exporter_->output());
    if (a.close_export) {
        exporter_.reset();
        export_view_ = {};
    }
    if (a.exit) exit_ = true;
}

void EditorMode::apply_masks(std::vector<Mask> masks, bool commit) {
    editor_->set_masks(std::move(masks), commit);
    if (!commit) return;
    size_t keys = 0;
    for (const Mask& m : editor_->project().masks) keys += m.keys.size();
    log::info("editor: masks: {}, {} keys", editor_->project().masks.size(), keys);
}

void EditorMode::apply_track(const EditorActions::TrackEdit& e, bool commit) {
    editor_->set_track(e.index, e.track, commit);
    if (commit)
        log::info("editor: track {}: {:.1f} dB, {} keys{}{}", e.index + 1, e.track.gain_db, e.track.keys.size(),
                  e.track.mute ? ", mute" : "", e.track.solo ? ", solo" : "");
}

bool EditorMode::key(int code, bool shift, bool ctrl, bool repeat) {
    if (!editor_) return false;
    if (ctrl) {
        switch (code) {
            case SDL_SCANCODE_Z: if (shift ? editor_->redo() : editor_->undo()) log_edit(shift ? "redo" : "undo"); return true;
            case SDL_SCANCODE_Y: if (editor_->redo()) log_edit("redo"); return true;
            case SDL_SCANCODE_E: if (!repeat) start_export(); return true;
            default: return false;
        }
    }
    auto sought = [&] {
        if (!seek_pending_) sought_ = Clock::now();
        seek_pending_ = true;
    };
    const Segments& s = editor_->project().segments;
    switch (code) {
        case SDL_SCANCODE_SPACE: if (!repeat) editor_->toggle_play(); return true;
        case SDL_SCANCODE_LEFT: editor_->seek_by(shift ? -1'000'000 : -5'000'000); sought(); return true;
        case SDL_SCANCODE_RIGHT: editor_->seek_by(shift ? 1'000'000 : 5'000'000); sought(); return true;
        case SDL_SCANCODE_COMMA: editor_->step(-1); return true;
        case SDL_SCANCODE_PERIOD: editor_->step(1); return true;
        case SDL_SCANCODE_HOME: if (!s.empty()) editor_->seek(s.front().src_in); sought(); return true;
        case SDL_SCANCODE_END: if (!s.empty()) editor_->seek(s.back().src_out); sought(); return true;
        case SDL_SCANCODE_S: if (!repeat && editor_->split()) log_edit("split"); return true;
        case SDL_SCANCODE_K:
            if (repeat || !editor_->ready()) return true;
            if (ui_.mask_selected(editor_->project())) {
                if (const auto& f = editor_->frame())
                    if (auto m = ui_.add_mask_key(editor_->project(), f->pts, f->end)) apply_masks(std::move(*m), true);
                return true;
            }
            if (const auto e = ui_.add_key(editor_->project(), editor_->cursor())) apply_track(*e, true);
            return true;
        case SDL_SCANCODE_DELETE:
            if (repeat) return true;
            if (const auto e = ui_.delete_key(editor_->project())) {
                apply_track(*e, true);
                return true;
            }
            if (auto m = ui_.delete_mask(editor_->project())) {
                apply_masks(std::move(*m), true);
                return true;
            }
            if (editor_->remove_selected()) log_edit("remove");
            return true;
        case SDL_SCANCODE_M: if (!repeat && editor_->ready()) ui_.set_drawing(!ui_.drawing()); return true;
        case SDL_SCANCODE_ESCAPE:
            if (ui_.close_panel()) return true;
            if (!ui_.drawing()) return false;
            ui_.set_drawing(false);
            return true;
        case SDL_SCANCODE_I: if (!repeat && editor_->trim_before()) log_edit("trim before"); return true;
        case SDL_SCANCODE_O: if (!repeat && editor_->trim_after()) log_edit("trim after"); return true;
        case SDL_SCANCODE_E: if (!repeat) exit_ = true; return true;
        // Meaningless here, and changing the file would throw the edits away.
        case SDL_SCANCODE_PAGEUP: case SDL_SCANCODE_PAGEDOWN:
        case SDL_SCANCODE_LEFTBRACKET: case SDL_SCANCODE_RIGHTBRACKET: case SDL_SCANCODE_BACKSPACE: return true;
        default: return false;
    }
}

void EditorMode::log_edit(const char* what) {
    log::info("editor: {}: {} pieces, {} us, cursor {}", what, editor_->project().segments.size(),
              timeline_length(editor_->project().segments), editor_->cursor());
}

// ---------------------------------------------------------------- export

void EditorMode::start_export() {
    if (!editor_ || !editor_->ready() || exporting()) return;
    const ExportSettings& s = settings_.exporting;
    const bool audio_only = s.audio_only && !editor_->project().tracks.empty();
    if (!audio_only && encoders_.empty()) {
        message_ = {"Энкодеры ещё проверяются, попробуйте через секунду", false};
        return;
    }
    editor_->pause();
    ExportJob job;
    if (!audio_only && !editor_->project().masks.empty()) {
        std::string error;
        job.effects = make_export_renderer(error);
        if (!job.effects) {
            log::error("export: no renderer for masks: {}", error);
            message_ = {"Экспорт не начат: видеокарта не может закрыть области\n" + error, true};
            return;
        }
    }
    job.project = editor_->project();
    if (audio_only) job.audio_only = s.audio_format == "mp3" ? "mp3" : "m4a";
    job.output = default_export_path(session_.path, job.audio_only);
    job.quality = Quality(s.quality);
    job.copy_video = s.copy_video;
    const bool known = std::any_of(std::begin(kCodecs), std::end(kCodecs), [&](const ExportName& c) { return s.codec == c.id; });
    job.encoders = encoder_order(encoders_, known ? s.codec : kCodecs[0].id, s.renderer);
    log::info("export: {} -> {}", session_.path, job.output);
    export_view_ = {};
    export_view_.state = ExportView::State::Running;
    exporter_ = std::make_unique<Exporter>(std::move(job), wake_);
}

void EditorMode::update_export() {
    ExportView& v = export_view_;
    if (v.state != ExportView::State::Running) return;
    v.progress = exporter_->progress();
    v.note = exporter_->note();
    const std::string name = exporter_->encoder();
    if (const EncoderSpec* e = find_encoder(name)) v.encoder = std::format("{}, {}", codec_label(*e), renderer_label(*e));
    else if (name == kAudioOnly) v.encoder = "только звук";
    else if (name == kCopyVideo) v.encoder = "видео без перекодирования";
    switch (exporter_->state()) {
        case Exporter::State::Running: break;
        case Exporter::State::Done:
            v.state = ExportView::State::Done;
            v.text = to_utf8(to_path(exporter_->output()).filename());
            break;
        case Exporter::State::Failed:
            v.state = ExportView::State::Failed;
            v.text = exporter_->error();
            break;
        case Exporter::State::Cancelled:
            v = {};
            exporter_.reset();
            break;
    }
}

}  // namespace ps
