#pragma once
#include <future>
#include <memory>
#include <string>
#include <vector>

#include "app/settings.h"
#include "editor/editor.h"
#include "export/exporter.h"
#include "render/renderer.h"
#include "ui/editor_ui.h"

namespace ps {

// Connects the editor, its panel, the exporter and the renderer. Main thread only.
class EditorMode {
public:
    EditorMode(Settings& settings, Renderer& renderer, std::function<void()> wake);
    ~EditorMode();

    void enter(const std::string& path, double seconds);
    double leave();                       // position in the source, seconds
    bool active() const { return editor_ != nullptr; }
    bool playing() const { return editor_ && editor_->playing(); }
    bool exporting_shown() const { return export_view_.state == ExportView::State::Running; }
    bool exporting() const { return exporter_ && exporter_->state() == Exporter::State::Running; }

    // Advances playback, uploads a new frame. True if the window has to be redrawn.
    bool tick();
    // Tells about an export that ended after the editor was closed.
    void poll_background();
    void draw_ui();                       // inside an ImGui frame; also applies what was clicked
    Renderer::Rect video_area(int w, int h) const;
    bool key(int scancode, bool shift, bool ctrl, bool repeat);  // true if handled
    void set_scale(float scale) { ui_.set_scale(scale); }
    void set_volume(float v) { if (editor_) editor_->set_volume(v); }
    bool wants_exit() { return std::exchange(exit_, false); }
    struct Message { std::string text; bool error = true; };
    Message take_message() { return std::exchange(message_, {}); }  // for the user, may be empty
    bool settled() const { return editor_ && editor_->ready() && editor_->frame_is_exact(); }
    void start_export();
    void shutdown();                      // before OpenGL goes away: cancels an export

private:
    void probe_encoders();
    void apply_masks(std::vector<Mask> masks, bool commit);
    void apply_track(const EditorActions::TrackEdit& e, bool commit);
    void update_export();
    void log_edit(const char* what);

    Settings& settings_;
    Renderer& renderer_;
    std::function<void()> wake_;
    EditorUi ui_;
    std::unique_ptr<Editor> editor_;
    EditSession session_;                 // edits of the last file, kept while another mode is active
    std::vector<std::future<void>> closing_;  // decoders are shut down outside of the main thread

    std::future<std::vector<std::string>> probing_;
    std::vector<std::string> encoders_;   // working ones, FFmpeg names
    ExportChoices choices_;
    std::unique_ptr<Exporter> exporter_;
    ExportView export_view_;

    bool exit_ = false, error_shown_ = false;
    Message message_;
    // Timers for AGENTS.md section 10.
    Clock::time_point entered_{}, sought_{};
    bool first_frame_pending_ = false, seek_pending_ = false;
};

}  // namespace ps
