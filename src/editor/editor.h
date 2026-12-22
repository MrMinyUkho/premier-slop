#pragma once
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <utility>

#include "app/util.h"
#include "editor/audio_output.h"
#include "editor/audio_store.h"
#include "editor/project.h"
#include "editor/video_source.h"

namespace ps {

// Edits that survive leaving the editor, until another file is opened. Nothing goes to disk.
struct EditSession {
    std::string path;
    Project project;
    History history;
};

// One open file in the editor: playback of the edited timeline plus editing operations.
// Main thread only; decoding and sound run on their own threads.
class Editor {
public:
    Editor(EditSession session, int64_t start_at, bool hardware, std::function<void()> wake);

    // Advances playback and picks the frame to show. True if something on screen changed.
    bool tick();
    bool take_new_frame() { return std::exchange(new_frame_, false); }
    bool ready() const { return ready_; }
    std::string error() { return video_->error(); }
    const std::optional<VideoFrame>& frame() const { return frame_; }

    const Project& project() const { return session_.project; }
    EditSession session() const { return session_; }
    int64_t cursor() const { return cursor_; }              // source time
    int64_t timeline_position() const { return source_to_timeline_nearest(project().segments, cursor_); }
    bool playing() const { return playing_; }
    std::optional<size_t> selected() const { return selected_; }
    bool can_undo() const { return session_.history.can_undo(); }
    bool can_redo() const { return session_.history.can_redo(); }
    const VideoSource& video() const { return *video_; }

    void set_volume(float percent) { output_->set_volume(percent); }
    bool frame_is_exact() const { return exact_; }
    void toggle_play();
    void pause();
    void seek(int64_t source_t);                            // goes to the nearest kept place
    void seek_by(int64_t timeline_delta);
    void step(int direction);
    void select(std::optional<size_t> index) { selected_ = index; }

    bool split();
    bool remove_selected();                                 // or the piece under the cursor
    bool trim_before();                                     // removes everything before the cursor
    bool trim_after();
    bool undo();
    bool redo();
    // Replaces the settings of one track. Any number of calls without `commit`, then one with it,
    // make one undo step.
    void set_track(size_t index, const AudioTrack& track, bool commit);
    void set_masks(std::vector<Mask> masks, bool commit);   // the same rule
    float peak(size_t track, int64_t from, int64_t to) const;   // source time, for the waveform
    // Dragging an edge: drag_edge() any number of times, then drop_edge() makes one undo step.
    void drag_edge(size_t index, Edge edge, int64_t source_t);
    void drop_edge();

private:
    void open_project();
    void project_changed(bool record);
    void start_playback();
    int64_t shown_time() const;
    bool has_sound() const { return audio_->opened() && !output_->failed() && !project().tracks.empty(); }

    EditSession session_;
    std::function<void()> wake_;
    int peaks_seen_ = 0;
    Segments playing_segments_;                             // what the current playback was started with
    std::unique_ptr<VideoSource> video_;
    std::unique_ptr<AudioStore> audio_;                     // destroyed after output_, which reads it
    std::unique_ptr<AudioOutput> output_;

    bool ready_ = false, plan_set_ = false, exact_ = false, new_frame_ = false;
    // Statistics of the current playback: frames shown, not decoded in time, screen updates,
    // updates that came later than 25 ms, jumps of the clock.
    int shown_ = 0, late_ = 0, ticks_ = 0, slow_ = 0, jumps_ = 0;
    int64_t cursor_ = 0;
    bool playing_ = false;
    bool sound_clock_ = false;                              // chosen when playback starts
    double position_ = 0;                                   // timeline, microseconds, while playing
    Clock::time_point ticked_{};
    bool clock_running_ = false;
    std::optional<size_t> selected_;
    std::optional<VideoFrame> frame_;

    struct Drag { size_t index; Edge edge; int64_t at; };
    std::optional<Drag> drag_;
};

}  // namespace ps
