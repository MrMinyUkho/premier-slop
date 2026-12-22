#pragma once
#include <array>
#include <cstdint>
#include <vector>

#include "editor/project.h"

namespace ps {

constexpr int kAudioRate = 48000;
inline int64_t us_to_samples(int64_t us) { return (us * 6 + (us >= 0 ? 62 : -62)) / 125; }  // exact ratio 48000/1e6
inline int64_t samples_to_us(int64_t n) { return (n * 125 + (n >= 0 ? 3 : -3)) / 6; }

// Decoded audio of the source: 48 kHz stereo, position 0 is the start of the file.
class AudioReader {
public:
    virtual ~AudioReader() = default;
    // Adds `n` stereo frames to `out`, frame i multiplied by gain[i]. Missing audio is silence.
    // Called from the audio callback: no locks, no allocations.
    virtual void read_add(int track, int64_t pos, int n, const float* gain, float* out) const = 0;
};

// Everything the mixer needs from a project, immutable and ready for the audio thread.
struct MixPlan {
    struct Seg { int64_t src, len, start; bool fade_in, fade_out; };  // samples
    struct Track {
        int index;              // in the AudioReader
        float gain_db;
        GainKeys keys;          // times are samples here
    };
    std::vector<Seg> segments;
    std::vector<Track> tracks;                                        // audible ones only
    int64_t length = 0;
};
// `streams[i]` is the stream index of track i of the AudioReader.
MixPlan build_mix_plan(const Project& p, const std::vector<int>& streams);

// Gain of a track for `n` samples of the source. False if all of it is silent. Steps between keys take
// 5 ms, so they do not click.
bool track_gain(const MixPlan::Track& t, int64_t pos, int n, float* gain);

constexpr int kSeamFade = kAudioRate / 200;  // 5 ms on both sides of a cut

// Sum of all tracks before the limiter; `pos` is a timeline position.
void mix_raw(const MixPlan& plan, const AudioReader& reader, int64_t pos, int n, float* out);

// The whole audio chain. Preview and export use this class, so they sound the same.
// The limiter looks ahead by reading the mix in advance, so it adds no delay.
class MixStream {
public:
    static constexpr float kCeiling = 0.891251f;  // -1 dBFS
    void seek(int64_t pos) { pos_ = pos; primed_ = false; last_ = nullptr; }
    int64_t position() const { return pos_; }
    // The plan may be replaced between calls if its segments are the same: the change of the volume is
    // smoothed. The previous plan must stay alive until this call returns.
    void render(const MixPlan& plan, const AudioReader& reader, float* out, int n);

private:
    static constexpr int kLook = 240, kBlock = 512;
    void fetch(const MixPlan& plan, const AudioReader& reader, int offset, int n);
    int64_t pos_ = 0;
    bool primed_ = false;
    std::array<float, (kLook + kBlock) * 2> mix_{};   // starts at pos_
    std::array<float, kLook + kBlock> need_{};        // gain that keeps each frame below the ceiling
    std::array<double, kLook + 1> history_{};         // smoothed minimum of the last frames
    double sum_ = 0, release_ = 1;
    int at_ = 0;
    const MixPlan* last_ = nullptr;
};

}  // namespace ps
