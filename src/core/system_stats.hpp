#pragma once

namespace sentinel::core {

// Best-effort process telemetry for health/metrics endpoints (Section 6.16).
struct ProcessStats {
  double rss_mb = 0.0;
  double cpu_percent = 0.0;  // lifetime average CPU utilization (can exceed 100 on multicore)
};

ProcessStats sample_process_stats();

}  // namespace sentinel::core
