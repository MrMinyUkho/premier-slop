#include "editor/editor.h"

#include <algorithm>
#include <cmath>

#include "app/log.h"
#include "platform/platform.h"

namespace ps {
namespace {
// The owner allows 3-4 GB, but never more than half of what is free right now.
struct Budget { size_t video, audio; };
Budget memory_budget() {
    constexpr uint64_t MB = 1024 * 1024;
    const uint64_t total = std::clamp<uint64_t>(platform::available_memory() / 2, 512 * MB, 3584 * MB);
    return {size_t(total * 2 / 3), size_t(total / 3)};
}
}  // namespace

Editor::Editor(EditSession session, int64_t start_at, bool hardware, std::function<void()> wake)
    : session_(std::move(session)), wake_(wake), cursor_(start_at) {
    const Budget b = memory_budget();
    log::info("editor: cache {} MB video, {} MB audio", b.video >> 20, b.audio >> 20);
    video_ = std::make_unique<VideoSource>(session_.path, b.video, hardware, wake);
    audio_ = std::make_unique<AudioStore>(session_.path, b.audio, false, wake);
    output_ = std::make_unique<AudioOutput>(*audio_);
    // The frame can be decoded before the project exists.
    video_->set_target({}, cursor_, false);
}

void Editor::open_project() {
    const MediaInfo& info = video_->info();
    Project& p = session_.project;
    if (p.segments.empty()) {
        p.source_path = session_.path;
        p.duration = info.duration;
        p.segments = {{0, info.duration}};
        for (int s : info.audio_streams) p.tracks.push_back({s});
        // The other tracks are the same sound.
        if (info.mix_track >= 0 && p.tracks.size() > 1) p.tracks[size_t(info.mix_track)].mute = true;
        session_.history.reset(p);
    }
    ready_ = true;
    seek(cursor_);
}

void Editor::project_changed(bool record) {
    if (record) session_.history.push(project());
    output_->set_plan(build_mix_plan(project(), audio_->streams()));
    if (selected_ && *selected_ >= project().segments.size()) selected_.reset();
    const auto keep = source_to_timeline(project().segments, cursor_);
    if (!keep) cursor_ = timeline_to_source(project().segments, timeline_position());
    // The same moment has a new place on the timeline. A change of the volume does not interrupt.
    if (playing_ && playing_segments_ != project().segments) start_playback();
}

// ---------------------------------------------------------------- playback

void Editor::start_playback() {
    position_ = double(timeline_position());
    playing_ = true;
    playing_segments_ = project().segments;
    clock_running_ = false;
    ticked_ = Clock::now();
    sound_clock_ = has_sound();
    if (sound_clock_) output_->play(us_to_samples(int64_t(position_)));
}

void Editor::toggle_play() {
    if (!ready_) return;
    if (playing_) {
        pause();
        return;
    }
    if (timeline_position() >= timeline_length(project().segments)) cursor_ = project().segments.front().src_in;
    shown_ = late_ = ticks_ = slow_ = jumps_ = 0;
    start_playback();
}

void Editor::pause() {
    if (!playing_) return;
    playing_ = false;
    output_->pause();
    log::info("editor: played, {} frames shown, {} late, clock: {}, {} updates, {} slow, {} clock jumps", shown_, late_, sound_clock_ ? "sound" : "system", ticks_, slow_, jumps_);
}

void Editor::seek(int64_t t) {
    if (!ready_) return;
    const Segments& s = project().segments;
    cursor_ = timeline_to_source(s, source_to_timeline_nearest(s, t));
    if (playing_) start_playback();
}
void Editor::seek_by(int64_t d) {
    if (!ready_) return;
    const Segments& s = project().segments;
    cursor_ = timeline_to_source(s, std::clamp<int64_t>(timeline_position() + d, 0, timeline_length(s)));
    if (playing_) start_playback();
}

int64_t Editor::shown_time() const {
    if (drag_) return drag_->edge == Edge::In ? drag_->at : std::max<int64_t>(0, drag_->at - 1);
    // At the very end the last frame of the last piece stays on screen.
    if (ready_ && cursor_ >= project().segments.back().src_out) return project().segments.back().src_out - 1;
    return cursor_;
}

void Editor::step(int direction) {
    if (!ready_) return;
    pause();
    const auto f = video_->exact(shown_time());
    const Segments& s = project().segments;
    if (direction > 0) {
        if (!f) return;
        const int64_t to = source_to_timeline_nearest(s, f->end);
        if (to < timeline_length(s)) cursor_ = timeline_to_source(s, to);
        return;
    }
    // The microsecond before this frame belongs to the previous one; tick() then snaps to its start.
    int64_t before = (f ? f->pts : cursor_) - 1;
    if (const auto i = segment_at(s, shown_time()); i && before < s[*i].src_in) {
        if (*i == 0) return;
        before = s[*i - 1].src_out - 1;
    }
    cursor_ = std::max<int64_t>(0, before);
}

bool Editor::tick() {
    if (!ready_) {
        if (video_->opened()) open_project();
    }
    if (ready_ && !plan_set_ && audio_->opened()) {
        plan_set_ = true;
        output_->set_plan(build_mix_plan(project(), audio_->streams()));
    }

    const bool more_waveform = ready_ && peaks_seen_ != audio_->peaks_version();
    peaks_seen_ = audio_->peaks_version();

    const auto now = Clock::now();
    if (playing_) {
        const double dt = std::chrono::duration<double, std::micro>(now - ticked_).count();
        double sample = 0;
        ++ticks_;
        slow_ += dt > 25'000;
        if (sound_clock_ && output_->failed()) sound_clock_ = false;
        if (!sound_clock_) {
            position_ += dt;
        } else if (output_->clock(sample)) {
            // The device reports its position in steps; move evenly and follow it gently.
            const double heard = sample * 1e6 / kAudioRate;
            const double guess = position_ + (clock_running_ ? dt : 0);
            jumps_ += clock_running_ && std::abs(heard - guess) > 60'000;
            position_ = std::abs(heard - guess) > 60'000 ? heard : guess + (heard - guess) * 0.08;
            clock_running_ = true;
        }
        const Segments& s = project().segments;
        if (position_ >= double(timeline_length(s))) {
            cursor_ = s.back().src_out;
            pause();
        } else {
            cursor_ = timeline_to_source(s, int64_t(position_));
        }
    }
    ticked_ = now;

    int64_t t = shown_time();
    if (playing_ && frame_)  // not across a cut
        if (const auto i = segment_at(project().segments, t); i && frame_->end < project().segments[*i].src_out &&
                                                              frame_->end > project().segments[*i].src_in)
            if (const auto next = video_->exact(frame_->end)) t = steady_time(t, frame_->pts, frame_->end, next->end);
    video_->set_target(project().segments, t, playing_);
    audio_->set_cursor(us_to_samples(t));
    auto f = video_->exact(t);
    if (f && ready_ && !playing_ && !drag_ && cursor_ < project().segments.back().src_out) {
        // A paused cursor stands exactly on the start of the shown frame, so cuts are frame accurate.
        if (const auto i = segment_at(project().segments, cursor_))
            cursor_ = std::max(f->pts, project().segments[*i].src_in);
    }
    // While waiting for the exact frame something close is better than a frozen picture.
    exact_ = f.has_value();
    if (playing_ && !f) ++late_;
    if (!f && !playing_) f = video_->nearest(t);
    if (!f || (frame_ && f->data == frame_->data)) return more_waveform;
    frame_ = std::move(f);
    new_frame_ = true;
    if (playing_) ++shown_;
    return true;
}

// ---------------------------------------------------------------- editing

bool Editor::split() {
    if (!ready_) return false;
    const auto f = video_->exact(cursor_);  // while playing the cursor is somewhere inside the frame
    const int64_t at = f && f->pts > 0 ? f->pts : cursor_;
    if (!split_at(session_.project, at)) return false;
    selected_ = segment_at(project().segments, at);
    project_changed(true);
    return true;
}
bool Editor::remove_selected() {
    if (!ready_) return false;
    const auto i = selected_ ? selected_ : segment_at(project().segments, cursor_);
    if (!i || !remove_segment(session_.project, *i)) return false;
    selected_.reset();
    project_changed(true);
    return true;
}
bool Editor::trim_before() {
    if (!ready_ || !cut_range(session_.project, 0, cursor_)) return false;
    selected_.reset();
    project_changed(true);
    return true;
}
bool Editor::trim_after() {
    if (!ready_ || !cut_range(session_.project, cursor_, project().duration)) return false;
    selected_.reset();
    project_changed(true);
    return true;
}
bool Editor::undo() {
    if (drag_ || !session_.history.undo(session_.project)) return false;
    project_changed(false);
    return true;
}
bool Editor::redo() {
    if (drag_ || !session_.history.redo(session_.project)) return false;
    project_changed(false);
    return true;
}

void Editor::set_track(size_t index, const AudioTrack& track, bool commit) {
    if (index >= project().tracks.size()) return;
    session_.project.tracks[index] = track;
    project_changed(commit);
}

void Editor::set_masks(std::vector<Mask> masks, bool commit) {
    if (!ready_) return;
    session_.project.masks = std::move(masks);
    if (commit) session_.history.push(project());
}

float Editor::peak(size_t track, int64_t from, int64_t to) const {
    if (!audio_->opened() || track >= project().tracks.size()) return 0;
    const auto& s = audio_->streams();
    const auto it = std::find(s.begin(), s.end(), project().tracks[track].stream_index);
    return it == s.end() ? 0 : audio_->peak(size_t(it - s.begin()), us_to_samples(from), us_to_samples(to));
}

void Editor::drag_edge(size_t index, Edge edge, int64_t t) {
    if (!ready_ || index >= project().segments.size()) return;
    pause();
    move_edge(session_.project, index, edge, t);
    const Segment& s = project().segments[index];
    drag_ = {index, edge, edge == Edge::In ? s.src_in : s.src_out};
}
void Editor::drop_edge() {
    if (!drag_) return;
    const Drag d = *drag_;
    // Snap to the frame under the mouse if it is decoded already.
    if (const auto f = video_->exact(d.at); f && d.at > 0 && d.at < project().duration)
        move_edge(session_.project, d.index, d.edge, f->pts);
    const Segment& s = project().segments[d.index];
    drag_.reset();
    cursor_ = d.edge == Edge::In ? s.src_in : std::max(s.src_in, s.src_out - 1);
    selected_ = d.index;
    project_changed(true);
}

}  // namespace ps
