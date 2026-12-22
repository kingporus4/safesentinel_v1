#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include <opencv2/core/mat.hpp>

#include "core/metrics.hpp"
#include "core/result.hpp"
#include "evidence/clip_encoder.hpp"
#include "evidence/overlay.hpp"
#include "evidence/ring_buffer.hpp"
#include "vision/privacy_mask.hpp"

namespace sentinel::core {
class Logger;
}

namespace sentinel::store {
class EventRepo;
class SystemEventRepo;
}

namespace sentinel::evidence {

// Evidence runtime settings from runtime.evidence (Section 7.2).
struct EvidenceSettings {
  double pre_seconds = 5.0;
  double post_seconds = 10.0;
  double max_clip_seconds = 30.0;
  int jpeg_quality = 82;
  int max_width = 1280;
  bool overlay = true;
  int retention_days = 30;
  double max_storage_gb = 40.0;
  double disk_warn_ratio = 0.80;
  double disk_critical_ratio = 0.90;
};

// Per-camera evidence context: effective settings (after runtime_overrides),
// camera display name and privacy masks.
struct CameraEvidenceContext {
  std::string camera_id;
  std::string camera_name;
  double evidence_fps = 5.0;
  EvidenceSettings settings;
  std::vector<vision::PrivacyMaskDefinition> privacy_masks;
};

// One sampled evidence frame fed by the camera loop.
struct EvidenceFrameInput {
  std::int64_t capture_wall_ms = 0;
  std::uint64_t frame_seq = 0;
  std::vector<OverlayBox> boxes;  // overlay boxes (track snapshot)
};

// Event confirmation request: writes the snapshot immediately and opens the
// pre-roll/post-roll clip session.
struct EvidenceEventStart {
  std::string camera_id;
  std::string event_id;
  std::string rule_name;
  cv::Mat bgr;                     // confirmation frame (analysis resolution)
  std::vector<OverlayBox> boxes;   // overlay boxes at confirmation
  std::int64_t confirmed_wall_ms = 0;
};

struct EvidenceServiceOptions {
  std::filesystem::path data_dir;
  std::string site_timezone = "UTC";
  EvidenceSettings settings;
  store::EventRepo* event_repo = nullptr;
  store::SystemEventRepo* system_event_repo = nullptr;
  core::MetricsRegistry* metrics = nullptr;
  core::Logger* logger = nullptr;
  // Ordered ClipEncoder fallback chain (first = preferred). Empty builds the
  // ADR-002 chain with create_available_clip_encoders().
  std::vector<std::unique_ptr<ClipEncoder>> encoders;
  // Bounded evidence encode queue (Section 9.1). Frames are dropped (never
  // blocking the camera loop) when full.
  std::size_t max_pending_frames = 64;
  // Periodic retention/watermark maintenance on the clip worker thread.
  bool background_maintenance = true;
  int maintenance_interval_ms = 60000;
  // Injectable disk usage ratio in [0,1] for tests; empty queries the OS.
  std::function<double(const std::filesystem::path&)> disk_usage_ratio;
  // Invoked after a clip has been finalized with clip_status='ready'
  // (event_id, relative clip path); the alert dispatcher enqueues clip_ready
  // follow-ups from here.
  std::function<void(const std::string& event_id, const std::string& clip_path)> on_clip_ready;
};

// Evidence Service (Sections 6.11, 8.10, 10.3):
//  - per-camera RAM ring buffer of evidence JPEG frames (pre-roll),
//  - snapshot written atomically at event confirmation,
//  - post-roll frames spooled to data/tmp/event_<id>/ and assembled into a
//    playable clip through the ClipEncoder fallback chain,
//  - atomic clip finalization and EventRepo status updates
//    (pending -> ready | failed | skipped_disk_pressure),
//  - startup cleanup/recovery, retention purge and disk-watermark handling.
//
// Thread model: one frame-encode worker (FIFO, preserves per-camera order) and
// one clip-assembly worker. All public methods are safe to call from camera
// threads and from tests.
class EvidenceService {
 public:
  explicit EvidenceService(EvidenceServiceOptions options);
  ~EvidenceService();

  EvidenceService(const EvidenceService&) = delete;
  EvidenceService& operator=(const EvidenceService&) = delete;

  // Registers a camera's evidence context (ring buffer, masks, settings).
  // Must be called before start() for every camera that will submit frames.
  // Calling it again with an identical context keeps the existing ring buffer.
  void configure_camera(CameraEvidenceContext context);
  // Removes a camera's ring/configuration (disabled or deleted cameras).
  void remove_camera(std::string_view camera_id);

  // Cleans stale temp dirs, recovers interrupted events/clips through the
  // EventRepo and starts the worker threads.
  core::Status start();
  // Finalizes active clip sessions, drains queued work and joins workers.
  void stop();

  // Camera loop: queues an evidence frame (BGR at analysis resolution). Never
  // blocks; drops the frame and increments evidence_frames_dropped when the
  // bounded queue is full.
  void offer_frame(std::string_view camera_id, cv::Mat bgr, EvidenceFrameInput input);

  // Camera loop, after persisting a confirmed event: writes the snapshot and
  // opens the clip session pre-populated with the ring buffer's pre-roll.
  core::Status begin_event(EvidenceEventStart event);

  // Camera loop, after persisting an event close: extends post-roll to
  // post_seconds after close (bounded by max_clip_seconds).
  void end_event(std::string_view event_id, std::int64_t closed_wall_ms);

  // Expires due clip sessions at `now_wall_ms`. Called by the camera loop so
  // clips finalize even when no further frames arrive (e.g. stalled camera).
  void tick(std::int64_t now_wall_ms);

  // Blocks until queued frame jobs and clip jobs have completed (tests and
  // orderly shutdown).
  void flush();

  // Deletes evidence older than retention_days, enforces disk watermarks and
  // max_storage_gb (purges oldest/lowest-severity clips first, then snapshots
  // when pressure persists) and records unrecoverable-pressure system events.
  void run_maintenance(std::int64_t now_wall_ms);

  [[nodiscard]] std::vector<std::string> codec_chain() const;
  [[nodiscard]] std::size_t active_session_count() const;
  [[nodiscard]] double disk_usage() const;

 private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

}  // namespace sentinel::evidence
