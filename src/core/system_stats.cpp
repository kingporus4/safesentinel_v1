#include "core/system_stats.hpp"

#include <algorithm>
#include <cmath>
#include <string>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <psapi.h>
#else
#include <fstream>
#include <sstream>
#include <unistd.h>
#include <vector>
#endif

namespace sentinel::core {

ProcessStats sample_process_stats() {
  ProcessStats stats;
#ifdef _WIN32
  PROCESS_MEMORY_COUNTERS memory{};
  if (GetProcessMemoryInfo(GetCurrentProcess(), &memory, static_cast<DWORD>(sizeof(memory)))) {
    stats.rss_mb = static_cast<double>(memory.WorkingSetSize) / (1024.0 * 1024.0);
  }
  FILETIME creation{};
  FILETIME exit_time{};
  FILETIME kernel{};
  FILETIME user{};
  if (GetProcessTimes(GetCurrentProcess(), &creation, &exit_time, &kernel, &user)) {
    FILETIME now{};
    GetSystemTimeAsFileTime(&now);
    const auto as_u64 = [](const FILETIME& value) -> unsigned long long {
      ULARGE_INTEGER combined;
      combined.LowPart = value.dwLowDateTime;
      combined.HighPart = value.dwHighDateTime;
      return combined.QuadPart;
    };
    const double cpu_100ns = static_cast<double>(as_u64(kernel) + as_u64(user));
    const double wall_100ns = static_cast<double>(as_u64(now) - as_u64(creation));
    if (wall_100ns > 1.0 && std::isfinite(cpu_100ns) && cpu_100ns >= 0.0) {
      stats.cpu_percent = std::max(0.0, cpu_100ns / wall_100ns * 100.0);
    }
  }
#else
  const long page_size = sysconf(_SC_PAGESIZE);
  std::ifstream statm("/proc/self/statm");
  long long total_pages = 0;
  long long resident_pages = 0;
  if (statm >> total_pages >> resident_pages && resident_pages > 0 && page_size > 0) {
    stats.rss_mb =
        static_cast<double>(resident_pages) * static_cast<double>(page_size) / (1024.0 * 1024.0);
  }
  const long ticks = sysconf(_SC_CLK_TCK);
  std::ifstream stat("/proc/self/stat");
  std::string line;
  if (ticks > 0 && std::getline(stat, line)) {
    const std::size_t close = line.rfind(')');
    if (close != std::string::npos && close + 1 < line.size()) {
      std::istringstream fields_stream(line.substr(close + 1));
      std::vector<std::string> fields;
      std::string token;
      while (fields_stream >> token) {
        fields.push_back(token);
      }
      // Fields after ')' start at field 3 (state); utime=14, stime=15, starttime=22.
      if (fields.size() > 19U) {
        try {
          const double utime = static_cast<double>(std::stoll(fields[11]));
          const double stime = static_cast<double>(std::stoll(fields[12]));
          const double starttime = static_cast<double>(std::stoll(fields[19]));
          double uptime = 0.0;
          std::ifstream uptime_file("/proc/uptime");
          (void)(uptime_file >> uptime);
          const double elapsed = uptime - starttime / static_cast<double>(ticks);
          const double cpu_seconds = (utime + stime) / static_cast<double>(ticks);
          if (elapsed > 0.01 && std::isfinite(cpu_seconds) && cpu_seconds >= 0.0) {
            stats.cpu_percent = std::max(0.0, cpu_seconds / elapsed * 100.0);
          }
        } catch (const std::exception&) {
          // Leave CPU percentage at zero if /proc data is unexpected.
        }
      }
    }
  }
#endif
  return stats;
}

}  // namespace sentinel::core
