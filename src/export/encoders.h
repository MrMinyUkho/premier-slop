#pragma once
#include <string>
#include <vector>

#include "editor/ffmpeg.h"

namespace ps {

enum class Quality { High, Medium, Small };

struct EncoderSpec {
    const char* name;       // FFmpeg name
    const char* codec;      // "h264", "hevc", "av1": as in the settings
    const char* renderer;   // "nvenc", "amf", "qsv", "cpu": as in the settings
    int quality[3];         // by Quality; the scale depends on the encoder
    const char* options;    // extra private options, "key=value:key=value"
    AVPixelFormat format = AV_PIX_FMT_NV12;  // some CPU encoders only take YUV420P
};

// Names for the user. Every codec can be made by every renderer, if the machine is able to.
struct ExportName { const char *id, *label; };
constexpr ExportName kCodecs[] = {{"h264", "H.264"}, {"hevc", "HEVC (H.265)"}, {"av1", "AV1"}};
constexpr ExportName kRenderers[] = {{"nvenc", "NVIDIA"}, {"amf", "AMD"}, {"qsv", "Intel"}, {"cpu", "Процессор"}};
const char* renderer_label(const EncoderSpec& e);
const char* codec_label(const EncoderSpec& e);

// All known encoders; within a codec in the order of preference: hardware first.
const std::vector<EncoderSpec>& encoder_table();
const EncoderSpec* find_encoder(const std::string& name);

// Encoders of one codec from `working` in the order to try: the chosen renderer, then the others.
std::vector<std::string> encoder_order(const std::vector<std::string>& working, const std::string& codec, const std::string& renderer);

// Opens an encoder for frames in spec.format. `like` (may be null) provides colour information.
Av<AVCodecContext> open_encoder(const EncoderSpec& spec, Quality q, int w, int h, AVRational time_base,
                                AVRational frame_rate, const AVFrame* like, bool global_header, std::string& error);

// Encoders that really work on this machine, found by encoding a few frames. The result is cached
// in `cache_file` for the same video cards and drivers. Slow without the cache: call in background.
std::vector<std::string> working_encoders(const std::string& cache_file);

}  // namespace ps
