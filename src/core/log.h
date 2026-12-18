#pragma once
#include <string>

namespace ps {

// Single process-wide log at <root>/log.txt. open() truncates, so every app
// launch starts a fresh file. Safe to call from any thread.
// rotate: the log there becomes <name>.prev.txt and a new one starts (a game
// session); otherwise it carries on (app launch: a crashed session's log stays).
void LogOpen(const std::string& path, bool rotate = true);
void LogWrite(const char* tag, const char* fmt, ...) __attribute__((format(printf, 2, 3)));
std::string LogPath();

}  // namespace ps

#define PS_LOG(tag, ...) ::ps::LogWrite(tag, __VA_ARGS__)
