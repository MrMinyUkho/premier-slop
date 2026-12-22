#pragma once
#include <mpv/client.h>
#include <mpv/render_gl.h>

#include <string>

// libmpv is a 120 MB DLL. It is loaded by hand so that this can happen on a background thread
// while the window is being created. Types come from the headers of the pinned version.
#define PS_MPV_FUNCTIONS(X) \
    X(client_api_version) X(error_string) X(free) X(create) X(initialize) X(terminate_destroy) \
    X(free_node_contents) X(set_option_string) X(command_async) X(set_property_string) \
    X(get_property) X(observe_property) X(event_name) X(request_log_messages) X(wait_event) \
    X(wakeup) X(hook_add) X(hook_continue) \
    X(render_context_create) X(render_context_get_info) X(render_context_set_update_callback) \
    X(render_context_update) X(render_context_render) X(render_context_report_swap) X(render_context_free)

namespace ps {
struct MpvApi {
#define X(name) decltype(&::mpv_##name) name = nullptr;
    PS_MPV_FUNCTIONS(X)
#undef X
    bool load(std::string& error);
};
extern MpvApi mpv;
}  // namespace ps
