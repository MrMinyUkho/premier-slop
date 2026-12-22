#include "viewer/mpv_api.h"

#include <format>

#include "app/util.h"
#include "platform/platform.h"

namespace ps {
MpvApi mpv;

bool MpvApi::load(std::string& error) {
    const std::string path = to_utf8(to_path(platform::exe_path()).parent_path() / "libmpv-2.dll");
    void* lib = platform::load_library(path, error);
    if (!lib) {
        error = std::format("{}: {}", path, error);
        return false;
    }
#define X(name)                                                                             \
    name = reinterpret_cast<decltype(name)>(platform::library_symbol(lib, "mpv_" #name));   \
    if (!name) {                                                                            \
        error = "libmpv-2.dll: mpv_" #name " is missing";                                   \
        return false;                                                                       \
    }
    PS_MPV_FUNCTIONS(X)
#undef X
    if ((client_api_version() >> 16) != (MPV_CLIENT_API_VERSION >> 16)) {
        error = std::format("libmpv-2.dll: unsupported API version {}", client_api_version() >> 16);
        return false;
    }
    return true;
}
}  // namespace ps
