#include "posix_compat.h"
#include "log.h"

#include <chrono>
#include <cstdarg>
#include <cstdio>
#include <ctime>
#include <mutex>

namespace ps {
namespace {
std::mutex g_mu;
FILE* g_file = nullptr;
std::string g_path;
}  // namespace

void LogOpen(const std::string& path, bool rotate) {
  std::lock_guard<std::mutex> l(g_mu);
  if (g_file) fclose(g_file);
  g_path = path;
  if (rotate) {
    std::string prev = path;
    size_t dot = prev.rfind(".txt");
    prev = dot != std::string::npos && dot == prev.size() - 4 ? prev.substr(0, dot) + ".prev.txt" : prev + ".prev";
    std::remove(prev.c_str());
    std::rename(path.c_str(), prev.c_str());  // (nothing there yet: fails, fine)
  }
  g_file = fopen(path.c_str(), rotate ? "w" : "a");
}

std::string LogPath() {
  std::lock_guard<std::mutex> l(g_mu);
  return g_path;
}

void LogWrite(const char* tag, const char* fmt, ...) {
  char msg[2048];
  va_list ap;
  va_start(ap, fmt);
  vsnprintf(msg, sizeof msg, fmt, ap);
  va_end(ap);

  auto now = std::chrono::system_clock::now();
  auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(now.time_since_epoch()).count() % 1000;
  std::time_t t = std::chrono::system_clock::to_time_t(now);
  std::tm tm{};
  localtime_r(&t, &tm);
  char ts[32];
  strftime(ts, sizeof ts, "%H:%M:%S", &tm);

  std::lock_guard<std::mutex> l(g_mu);
  FILE* out = g_file ? g_file : stderr;
  fprintf(out, "%s.%03lld [%s] %s\n", ts, (long long)ms, tag, msg);
  fflush(out);
}

}  // namespace ps
