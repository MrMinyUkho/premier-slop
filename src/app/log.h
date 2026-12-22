#pragma once
#include <format>
#include <string>
#include <string_view>

namespace ps::log {

// Lines are queued and written by a background thread, so logging never waits for the disk.
void init(const std::string& file_path);
void shutdown();
void write(std::string_view level, std::string_view text);

template <class... A>
void info(std::format_string<A...> f, A&&... a) { write("info", std::format(f, std::forward<A>(a)...)); }
template <class... A>
void warn(std::format_string<A...> f, A&&... a) { write("warn", std::format(f, std::forward<A>(a)...)); }
template <class... A>
void error(std::format_string<A...> f, A&&... a) { write("error", std::format(f, std::forward<A>(a)...)); }
// Measurements for the goals in AGENTS.md section 10.
template <class... A>
void perf(std::format_string<A...> f, A&&... a) { write("perf", std::format(f, std::forward<A>(a)...)); }

}  // namespace ps::log
