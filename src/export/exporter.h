#pragma once
#include <atomic>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "app/util.h"
#include "editor/project.h"
#include "export/encoders.h"
#include "export/frame_effects.h"

namespace ps {

// Reported instead of an encoder name.
constexpr const char* kCopyVideo = "copy";
constexpr const char* kAudioOnly = "audio";

struct ExportJob {
    Project project;
    std::string output;                  // if the name is taken, a number is added
    Quality quality = Quality::High;
    std::vector<std::string> encoders;   // tried in this order
    bool hardware_decoding = true;
    std::shared_ptr<FrameEffects> effects;  // required if there are masks
    bool copy_video = true;              // do not encode the video if the picture was not changed
    std::string audio_only = {};         // "m4a" or "mp3": no video at all; empty: a normal export
};

// "clip.mkv" -> "clip_cut.mp4" in the same folder, or "clip.mp3" for sound only.
std::string default_export_path(const std::string& source, const std::string& audio_only = {});

// Renders a project to a file on its own thread. The source is only read.
class Exporter {
public:
    enum class State { Running, Done, Cancelled, Failed };

    Exporter(ExportJob job, std::function<void()> wake);
    ~Exporter();                         // cancels

    void cancel() { cancel_ = true; }
    State state() const { return state_.load(); }
    double progress() const { return progress_.load(); }   // 0..1
    std::string encoder() const;         // the one in use, FFmpeg name
    std::string note() const;            // why the encoder was changed, may be empty
    std::string error() const;           // after Failed
    std::string output() const;          // final path after Done

private:
    enum class Result { Ok, Cancelled, EncoderFailed, Failed };
    void run();
    void finish(Result r, std::string error, const std::string& temp, Clock::time_point t0);
    Result audio_file(const std::string& temp, std::string& error);
    Result copy_video(const std::string& temp, std::string& error);
    Result attempt(const EncoderSpec& spec, const std::string& temp, std::string& error);

    ExportJob job_;
    std::function<void()> wake_;
    std::atomic<bool> cancel_{false};
    std::atomic<State> state_{State::Running};
    std::atomic<double> progress_{0};
    mutable std::mutex m_;
    std::string encoder_, note_, error_, output_;
    std::thread thread_;
};

}  // namespace ps
