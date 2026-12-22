#pragma once
#include <string>
#include <vector>

#include "editor/ffmpeg.h"

namespace ps {

enum class Quality { High, Medium, Small };

constexpr int kQsvBFrames = 3;

struct EncoderSpec {
    const char* name;       // FFmpeg name, also used in the settings
    const char* label;
    int quality[3];         // by Quality; the scale depends on the encoder
    const char* options;    // extra private options, "key=value:key=value"
};

// All known encoders in the order of preference: hardware first.
const std::vector<EncoderSpec>& encoder_table();
const EncoderSpec* find_encoder(const std::string& name);

// Opens an encoder for NV12 frames. `like` (may be null) provides colour information.
Av<AVCodecContext> open_encoder(const EncoderSpec& spec, Quality q, int w, int h, AVRational time_base,
                                AVRational frame_rate, const AVFrame* like, bool global_header, std::string& error);

// Encoders that really work on this machine, found by encoding a few frames. The result is cached
// in `cache_file` for the same video cards and drivers. Slow without the cache: call in background.
std::vector<std::string> working_encoders(const std::string& cache_file);

}  // namespace ps
