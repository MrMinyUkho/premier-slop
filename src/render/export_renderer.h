#pragma once
#include <memory>
#include <string>

#include "export/frame_effects.h"

namespace ps {

// Masks for the export with the shaders of the preview, in an OpenGL context of its own: neither the
// UI nor the export waits for the other one. Main thread; the current context stays current.
std::unique_ptr<FrameEffects> make_export_renderer(std::string& error);

}  // namespace ps
