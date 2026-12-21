#pragma once

#include <cstdint>
#include <memory>
#include <string>

#include "core/logging.hpp"
#include "core/metrics.hpp"
#include "media/frame_source.hpp"
#include "store/health_repo.hpp"

namespace sentinel::app {

struct StreamHealthReporterOptions {
  std::string camera_id;
  std::int64_t health_row_interval_ms = 1000;  // periodic camera_health snapshot
  std::int64_t decode_log_interval_ms = 5000;  // throttled decode-error logging
};

// Bridges IFrameSource health to observability (Section 6.1 / 6.16, Phase 1):
// per-camera metrics series, structured state-transition logs, and periodic
// camera_health table snapshots. Sink failures never propagate: a failed DB
// write is logged and retried on the next snapshot.
class StreamHealthReporter {
 public:
  StreamHealthReporter(StreamHealthReporterOptions options, core::MetricsRegistry& metrics,
                       core::Logger* logger, store::HealthRepo* health_repo);
  ~StreamHealthReporter();

  StreamHealthReporter(const StreamHealthReporter&) = delete;
  StreamHealthReporter& operator=(const StreamHealthReporter&) = delete;

  // Publishes a source health snapshot. now_mono_ms / now_utc_ms are injectable
  // for deterministic tests; 0 means "use the system clocks".
  void update(const media::SourceHealth& health, std::int64_t now_mono_ms = 0,
              std::int64_t now_utc_ms = 0);

  // Forces an immediate camera_health row write (e.g. on camera shutdown).
  void flush(const media::SourceHealth& health, std::int64_t now_mono_ms = 0,
             std::int64_t now_utc_ms = 0);

 private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

}  // namespace sentinel::app
