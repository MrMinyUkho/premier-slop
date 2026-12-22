#pragma once
#include <string>
#include <vector>

#include "editor/project.h"

struct AVFrame;

namespace ps {

// Draws masks into NV12 frames in memory. Created and destroyed on the main thread, everything else is
// called by the export thread. Several frames may be in work at once, each in its own slot.
class FrameEffects {
public:
    static constexpr size_t kSlots = 3;
    virtual ~FrameEffects() = default;
    virtual bool begin(std::string& error) = 0;
    virtual void end() = 0;
    virtual bool submit(size_t slot, const AVFrame& frame, std::vector<MaskShape> masks, int rotation) = 0;
    virtual bool finish(size_t slot, AVFrame& frame) = 0;   // the frame given to submit(), writable
};

}  // namespace ps
