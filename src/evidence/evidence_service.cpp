#include "evidence/evidence_service.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdio>
#include <cstdint>
#include <deque>
#include <exception>
#include <fstream>
#include <iterator>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

#include <nlohmann/json.hpp>

#include <opencv2/imgproc.hpp>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <sys/statvfs.h>
#endif

#include "core/logging.hpp"
#include "core/time.hpp"
#include "evidence/atomic_file.hpp"
#include "evidence/ffmpeg_clip_encoder.hpp"
#include "store/event_repo.hpp"
#include "store/system_event_repo.hpp"

namespace sentinel::evidence {
namespace {

using core::ErrorCode;
using core::Status;
using nlohmann::json;

constexpr std::int64_t kMsPerSecond = 1000;
constexpr std::int64_t kMsPerDay = 86'400'000;
constexpr double kBytesPerGb = 1024.0 * 1024.0 * 1024.0;

bool is_safe_id(std::string_view id) {
  if (id.empty() || id.size() > 128U) {
    return false;
  }
  for (const char ch : id) {
    const bool allowed = (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') ||
                         (ch >= '0' && ch <= '9') || ch == '_' || ch == '-';
    if (!allowed) {
      return false;
    }
  }
  return true;
}

std::string frame_file_name(std::size_t index) {
  char buffer[32];
  std::snprintf(buffer, sizeof(buffer), "frame_%06zu.jpg", index);
  return std::string(buffer);
}

std::int64_t ms_from_seconds(double seconds) {
  return static_cast<std::int64_t>(std::llround(seconds * 1000.0));
}

std::string banner_time(std::int64_t wall_ms, std::string_view timezone) {
  const auto local = core::format_local_ms(wall_ms, timezone);
  if (!local) {
    return core::format_utc_ms(wall_ms);
  }
  std::string text = local.value();
  if (text.size() >= 19U) {
    text[10] = ' ';
    text.resize(19);
  }
  return text;
}

double default_disk_usage_ratio(const std::filesystem::path& data_dir) {
#ifdef _WIN32
  // Query the directory itself rather than its textual root: when the data
  // directory is a junction or mount point, GetDiskFreeSpaceExW resolves it to
  // the volume that actually stores the clips.
  std::error_code ec;
  std::filesystem::path target = std::filesystem::absolute(data_dir, ec);
  if (ec || target.empty()) {
    target = data_dir;
  }
  ULARGE_INTEGER free_available{};
  ULARGE_INTEGER total_bytes{};
  ULARGE_INTEGER total_free{};
  if (GetDiskFreeSpaceExW(target.wstring().c_str(), &free_available, &total_bytes,
                          &total_free) == 0) {
    const std::filesystem::path root = target.root_path();
    if (root.empty() ||
        GetDiskFreeSpaceExW(root.wstring().c_str(), &free_available, &total_bytes,
                            &total_free) == 0) {
      return 0.0;
    }
  }
  if (total_bytes.QuadPart == 0) {
    return 0.0;
  }
  const double used = 1.0 - static_cast<double>(free_available.QuadPart) /
                                static_cast<double>(total_bytes.QuadPart);
  return std::clamp(used, 0.0, 1.0);
#else
  struct statvfs stats {};
  if (statvfs(data_dir.c_str(), &stats) != 0 || stats.f_blocks == 0) {
    return 0.0;
  }
  const double total = static_cast<double>(stats.f_blocks) * static_cast<double>(stats.f_frsize);
  const double available =
      static_cast<double>(stats.f_bavail) * static_cast<double>(stats.f_frsize);
  if (total <= 0.0) {
    return 0.0;
  }
  return std::clamp(1.0 - available / total, 0.0, 1.0);
#endif
}

std::uint64_t directory_size_bytes(const std::filesystem::path& directory) {
  std::error_code ec;
  if (!std::filesystem::exists(directory, ec)) {
    return 0;
  }
  std::uint64_t total = 0;
  std::filesystem::recursive_directory_iterator it(
      directory, std::filesystem::directory_options::skip_permission_denied, ec);
  const std::filesystem::recursive_directory_iterator end;
  while (!ec && it != end) {
    std::error_code entry_ec;
    if (it->is_regular_file(entry_ec)) {
      const std::uintmax_t size = it->file_size(entry_ec);
      if (!entry_ec) {
        total += static_cast<std::uint64_t>(size);
      }
    }
    it.increment(ec);
  }
  return total;
}

bool read_file_bytes(const std::filesystem::path& path, std::string& out) {
  std::ifstream stream(path, std::ios::binary);
  if (!stream) {
    return false;
  }
  out.assign(std::istreambuf_iterator<char>(stream), std::istreambuf_iterator<char>());
  return !out.empty();
}

bool write_file_bytes(const std::filesystem::path& path, std::string_view bytes) {
  std::ofstream stream(path, std::ios::binary | std::ios::trunc);
  if (!stream) {
    return false;
  }
  if (!bytes.empty()) {
    stream.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
  }
  stream.flush();
  return stream.good();
}

bool same_settings(const EvidenceSettings& a, const EvidenceSettings& b) {
  return a.pre_seconds == b.pre_seconds && a.post_seconds == b.post_seconds &&
         a.max_clip_seconds == b.max_clip_seconds && a.jpeg_quality == b.jpeg_quality &&
         a.max_width == b.max_width && a.overlay == b.overlay &&
         a.retention_days == b.retention_days && a.max_storage_gb == b.max_storage_gb &&
         a.disk_warn_ratio == b.disk_warn_ratio &&
         a.disk_critical_ratio == b.disk_critical_ratio;
}

bool same_masks(const std::vector<vision::PrivacyMaskDefinition>& a,
                const std::vector<vision::PrivacyMaskDefinition>& b) {
  if (a.size() != b.size()) {
    return false;
  }
  for (std::size_t i = 0; i < a.size(); ++i) {
    if (a[i].id != b[i].id || a[i].exclude_from_analysis != b[i].exclude_from_analysis ||
        a[i].exclude_from_evidence != b[i].exclude_from_evidence ||
        a[i].polygon.size() != b[i].polygon.size()) {
      return false;
    }
    for (std::size_t p = 0; p < a[i].polygon.size(); ++p) {
      if (a[i].polygon[p].x != b[i].polygon[p].x || a[i].polygon[p].y != b[i].polygon[p].y) {
        return false;
      }
    }
  }
  return true;
}

bool same_camera_context(const CameraEvidenceContext& a, const CameraEvidenceContext& b) {
  return a.camera_id == b.camera_id && a.camera_name == b.camera_name &&
         a.evidence_fps == b.evidence_fps && same_settings(a.settings, b.settings) &&
         same_masks(a.privacy_masks, b.privacy_masks);
}

// Removes a spool directory, retrying briefly: on Windows antivirus/indexer
// scans can hold freshly written frame files open for a few milliseconds.
void remove_directory_best_effort(const std::filesystem::path& directory) {
  for (int attempt = 0; attempt < 8; ++attempt) {
    std::error_code ec;
    std::filesystem::remove_all(directory, ec);
    if (!ec && !std::filesystem::exists(directory)) {
      return;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(15 * (attempt + 1)));
  }
}

}  // namespace

struct EvidenceService::Impl {
  struct FrameJob {
    std::string camera_id;
    cv::Mat bgr;
    std::int64_t capture_wall_ms = 0;
    std::uint64_t frame_seq = 0;
    std::vector<OverlayBox> boxes;
  };

  struct CameraState {
    CameraEvidenceContext context;
    std::unique_ptr<EvidenceRingBuffer> ring;
  };

  struct ActiveSession {
    std::string event_id;
    std::string camera_id;
    std::filesystem::path spool_dir;
    std::filesystem::path clip_base_path;
    double evidence_fps = 5.0;
    std::int64_t post_ms = 10'000;
    std::int64_t confirmed_wall_ms = 0;
    std::int64_t target_end_ms = 0;
    std::int64_t hard_deadline_ms = 0;
    std::size_t max_frames = 1;
    std::size_t frame_count = 0;
    std::uint64_t last_seq = 0;
    bool write_failed = false;
    bool closed = false;
  };

  struct ClipJob {
    std::string event_id;
    std::string camera_id;
    std::filesystem::path spool_dir;
    std::filesystem::path clip_base_path;
    int fps = 5;
    std::size_t frame_count = 0;
    bool write_failed = false;
  };

  explicit Impl(EvidenceServiceOptions opts) : options(std::move(opts)) {
    encoders = std::move(options.encoders);
    snapshots_dir = options.data_dir / "snapshots";
    clips_dir = options.data_dir / "clips";
    tmp_dir = options.data_dir / "tmp";
    if (options.site_timezone.empty() || !core::is_valid_iana_timezone(options.site_timezone)) {
      options.site_timezone = "UTC";
    }
  }

  EvidenceServiceOptions options;
  std::filesystem::path snapshots_dir;
  std::filesystem::path clips_dir;
  std::filesystem::path tmp_dir;

  mutable std::mutex mutex;
  std::condition_variable frame_cv;
  std::condition_variable clip_cv;
  std::condition_variable idle_cv;
  bool started = false;
  bool stopping = false;
  bool frame_busy = false;
  bool clip_busy = false;
  std::thread frame_thread;
  std::thread clip_thread;
  std::deque<FrameJob> frame_queue;
  std::deque<ClipJob> clip_queue;
  std::map<std::string, CameraState> cameras;
  std::map<std::string, std::shared_ptr<ActiveSession>> sessions;
  std::vector<std::unique_ptr<ClipEncoder>> encoders;
  std::int64_t last_maintenance_ms = 0;
  std::atomic<bool> disk_warning_active{false};
  std::atomic<bool> disk_unrecovered_active{false};

  // --- Small helpers -------------------------------------------------------

  void log_info(std::string_view message, const json& fields = json::object()) const {
    if (options.logger != nullptr) {
      options.logger->info("evidence", message, fields);
    }
  }
  void log_warn(std::string_view message, const json& fields = json::object()) const {
    if (options.logger != nullptr) {
      options.logger->warn("evidence", message, fields);
    }
  }
  void log_error(std::string_view message, const json& fields = json::object()) const {
    if (options.logger != nullptr) {
      options.logger->error("evidence", message, fields);
    }
  }

  void record_system_event(std::string_view level, std::string_view code,
                           std::string_view message, const json& detail = json::object()) {
    if (options.system_event_repo == nullptr) {
      return;
    }
    store::SystemEventRecord record;
    record.ts_utc = core::format_utc_ms(core::utc_now_ms());
    record.level = std::string(level);
    record.component = "evidence";
    record.code = std::string(code);
    record.message = std::string(message);
    if (!detail.empty()) {
      record.detail_json = detail.dump();
    }
    const Status inserted = options.system_event_repo->insert(record);
    if (!inserted) {
      log_warn("cannot record system event",
               {{"code", std::string(code)}, {"detail", inserted.error().describe()}});
    }
  }

  double current_disk_ratio() const {
    if (options.disk_usage_ratio) {
      return options.disk_usage_ratio(options.data_dir);
    }
    return default_disk_usage_ratio(options.data_dir);
  }

  std::uint64_t evidence_storage_bytes() const {
    return directory_size_bytes(clips_dir) + directory_size_bytes(snapshots_dir);
  }

  std::uint64_t storage_budget_bytes() const {
    if (options.settings.max_storage_gb <= 0.0) {
      return 0;
    }
    return static_cast<std::uint64_t>(options.settings.max_storage_gb * kBytesPerGb);
  }

  bool storage_over_budget() const {
    const std::uint64_t budget = storage_budget_bytes();
    return budget > 0 && evidence_storage_bytes() > budget;
  }

  void mark_clip_status(std::string_view event_id, std::string_view status,
                        const std::optional<std::string>& relative_path) {
    if (options.event_repo == nullptr) {
      return;
    }
    const Status updated = options.event_repo->set_clip_result(
        event_id, status, relative_path, core::format_utc_ms(core::utc_now_ms()));
    if (!updated) {
      log_warn("cannot update clip status",
               {{"event_id", std::string(event_id)},
                {"status", std::string(status)},
                {"detail", updated.error().describe()}});
    }
  }

  // Requires mutex held.
  void enqueue_clip_locked(const std::shared_ptr<ActiveSession>& session) {
    ClipJob job;
    job.event_id = session->event_id;
    job.camera_id = session->camera_id;
    job.spool_dir = session->spool_dir;
    job.clip_base_path = session->clip_base_path;
    job.fps = std::max(1, static_cast<int>(std::lround(session->evidence_fps)));
    job.frame_count = session->frame_count;
    job.write_failed = session->write_failed;
    clip_queue.push_back(std::move(job));
    if (options.metrics != nullptr) {
      options.metrics->set_gauge("evidence_clips_pending",
                                 static_cast<double>(clip_queue.size()));
    }
    clip_cv.notify_one();
  }

  bool write_spool_frame(const ActiveSession& session, std::string_view jpeg, std::size_t index) {
    return write_file_bytes(session.spool_dir / frame_file_name(index), jpeg);
  }

  // --- Frame encoding ------------------------------------------------------

  std::string render_evidence_jpeg(const FrameJob& job) {
    CameraEvidenceContext context;
    {
      std::lock_guard<std::mutex> lock(mutex);
      const auto it = cameras.find(job.camera_id);
      if (it == cameras.end()) {
        return {};
      }
      context = it->second.context;
    }
    if (job.bgr.empty() || job.bgr.type() != CV_8UC3) {
      if (options.metrics != nullptr) {
        options.metrics->increment("evidence_frames_dropped",
                                   {{"camera_id", job.camera_id}}, 1);
      }
      return {};
    }
    cv::Mat source = job.bgr;
    if (context.settings.max_width > 0 && source.cols > context.settings.max_width) {
      const double scale =
          static_cast<double>(context.settings.max_width) / static_cast<double>(source.cols);
      const int height = std::max(1, static_cast<int>(std::lround(
                                         static_cast<double>(source.rows) * scale)));
      cv::Mat resized;
      cv::resize(source, resized,
                 cv::Size(context.settings.max_width, height), 0.0, 0.0, cv::INTER_AREA);
      source = resized;
    }
    OverlayOptions overlay;
    if (context.settings.overlay) {
      overlay.draw_boxes = true;
      overlay.draw_labels = true;
      overlay.camera_name = context.camera_name;
      overlay.timestamp_text = banner_time(job.capture_wall_ms, options.site_timezone);
    } else {
      overlay.draw_boxes = false;
      overlay.draw_labels = false;
    }
    const cv::Mat rendered =
        render_evidence_frame(source, job.boxes, context.privacy_masks, overlay);
    const EncodedJpeg encoded = encode_jpeg(rendered, context.settings.jpeg_quality);
    if (!encoded.ok || encoded.bytes.empty()) {
      if (options.metrics != nullptr) {
        options.metrics->increment("evidence_encode_failures",
                                   {{"camera_id", job.camera_id}}, 1);
      }
      log_warn("evidence frame JPEG encoding failed", {{"camera_id", job.camera_id}});
      return {};
    }
    return std::string(reinterpret_cast<const char*>(encoded.bytes.data()), encoded.bytes.size());
  }

  void process_frame_job(FrameJob& job) {
    const std::string jpeg = render_evidence_jpeg(job);
    if (jpeg.empty()) {
      return;
    }
    std::lock_guard<std::mutex> lock(mutex);
    const auto camera_it = cameras.find(job.camera_id);
    if (camera_it == cameras.end() || !camera_it->second.ring) {
      return;
    }
    CameraState& camera = camera_it->second;
    camera.ring->push(BufferedFrame{jpeg, job.capture_wall_ms, job.frame_seq});
    if (options.metrics != nullptr) {
      const core::MetricLabels labels{{"camera_id", job.camera_id}};
      options.metrics->increment("evidence_frames_encoded", labels, 1);
      options.metrics->set_gauge("evidence_ring_buffer_bytes", labels,
                                 static_cast<double>(camera.ring->byte_size()));
    }

    for (auto it = sessions.begin(); it != sessions.end();) {
      ActiveSession& session = *it->second;
      bool finalize = false;
      if (session.camera_id == job.camera_id && job.frame_seq > session.last_seq) {
        if (job.capture_wall_ms > session.hard_deadline_ms) {
          finalize = true;
        } else {
          if (!session.write_failed) {
            if (write_spool_frame(session, jpeg, session.frame_count)) {
              session.last_seq = job.frame_seq;
              ++session.frame_count;
            } else {
              session.write_failed = true;
              log_error("cannot spool evidence frame",
                        {{"event_id", session.event_id}, {"camera_id", job.camera_id}});
            }
          }
          finalize = session.write_failed || job.capture_wall_ms >= session.target_end_ms ||
                     job.capture_wall_ms >= session.hard_deadline_ms ||
                     session.frame_count >= session.max_frames;
        }
      }
      if (finalize) {
        enqueue_clip_locked(it->second);
        it = sessions.erase(it);
      } else {
        ++it;
      }
    }
  }

  // --- Clip assembly -------------------------------------------------------

  void process_clip_job(ClipJob& job) {
    const auto started_at = std::chrono::steady_clock::now();
    const auto cleanup = [&job]() { remove_directory_best_effort(job.spool_dir); };

    if (job.frame_count == 0U || job.write_failed) {
      cleanup();
      mark_clip_status(job.event_id, "failed", std::nullopt);
      if (options.metrics != nullptr) {
        options.metrics->increment("evidence_clip_failures", 1);
      }
      log_warn("clip assembly skipped: incomplete frame spool",
               {{"event_id", job.event_id}, {"camera_id", job.camera_id}});
      return;
    }

    const double ratio = current_disk_ratio();
    if (options.metrics != nullptr) {
      options.metrics->set_gauge("evidence_disk_usage_ratio", ratio);
    }
    if (ratio >= options.settings.disk_critical_ratio || storage_over_budget()) {
      cleanup();
      mark_clip_status(job.event_id, "skipped_disk_pressure", std::nullopt);
      if (options.metrics != nullptr) {
        options.metrics->increment("evidence_clips_skipped_disk_pressure", 1);
      }
      log_warn("clip assembly skipped: disk pressure",
               {{"event_id", job.event_id}, {"disk_usage_ratio", ratio}});
      return;
    }

    std::vector<ClipFrame> frames;
    frames.reserve(job.frame_count);
    for (std::size_t index = 0; index < job.frame_count; ++index) {
      ClipFrame frame;
      if (!read_file_bytes(job.spool_dir / frame_file_name(index), frame.jpeg)) {
        cleanup();
        mark_clip_status(job.event_id, "failed", std::nullopt);
        if (options.metrics != nullptr) {
          options.metrics->increment("evidence_clip_failures", 1);
        }
        log_error("cannot read spooled clip frame",
                  {{"event_id", job.event_id}, {"frame", index}});
        return;
      }
      frames.push_back(std::move(frame));
    }

    ClipEncodeRequest request;
    request.output_path = job.clip_base_path;
    request.frames = std::move(frames);
    request.fps = job.fps;

    std::optional<std::filesystem::path> encoded_path;
    std::string codec_used;
    std::string last_error;
    for (int attempt = 0; attempt < 2 && !encoded_path.has_value(); ++attempt) {
      for (const auto& encoder : encoders) {
        if (!encoder) {
          continue;
        }
        auto result = encoder->encode(request);
        if (result) {
          encoded_path = result.value();
          codec_used = std::string(encoder->codec_name());
          break;
        }
        last_error = result.error().describe();
        log_warn("clip encoder failed",
                 {{"event_id", job.event_id},
                  {"codec", std::string(encoder->codec_name())},
                  {"attempt", attempt + 1},
                  {"detail", last_error}});
      }
    }

    const double elapsed_ms =
        static_cast<double>(std::chrono::duration_cast<std::chrono::milliseconds>(
                                std::chrono::steady_clock::now() - started_at)
                                .count());
    if (options.metrics != nullptr) {
      options.metrics->observe("evidence_clip_assembly_ms", elapsed_ms);
    }
    if (!encoded_path.has_value()) {
      cleanup();
      mark_clip_status(job.event_id, "failed", std::nullopt);
      if (options.metrics != nullptr) {
        options.metrics->increment("evidence_clip_failures", 1);
      }
      log_error("clip assembly failed",
                {{"event_id", job.event_id}, {"detail", last_error}});
      return;
    }

    const std::filesystem::path relative =
        encoded_path->lexically_relative(options.data_dir);
    const std::string relative_text =
        relative.empty() ? encoded_path->generic_string() : relative.generic_string();
    mark_clip_status(job.event_id, "ready", relative_text);
    cleanup();
    if (options.metrics != nullptr) {
      options.metrics->increment("evidence_clips_created", 1);
    }
    if (options.on_clip_ready) {
      try {
        options.on_clip_ready(job.event_id, relative_text);
      } catch (const std::exception& error) {
        log_warn("clip-ready callback failed",
                 {{"event_id", job.event_id}, {"detail", error.what()}});
      } catch (...) {
        log_warn("clip-ready callback failed",
                 {{"event_id", job.event_id}, {"detail", "unknown exception"}});
      }
    }
    log_info("evidence clip ready",
             {{"event_id", job.event_id},
              {"camera_id", job.camera_id},
              {"path", relative_text},
              {"codec", codec_used},
              {"frames", job.frame_count},
              {"assembly_ms", elapsed_ms}});
  }

  // --- Worker loops --------------------------------------------------------

  void frame_loop() {
    for (;;) {
      FrameJob job;
      {
        std::unique_lock<std::mutex> lock(mutex);
        frame_cv.wait(lock, [this] { return stopping || !frame_queue.empty(); });
        if (frame_queue.empty()) {
          if (stopping) {
            break;
          }
          continue;
        }
        job = std::move(frame_queue.front());
        frame_queue.pop_front();
        frame_busy = true;
      }
      try {
        process_frame_job(job);
      } catch (const std::exception& error) {
        log_error("evidence frame worker error", {{"detail", error.what()}});
      } catch (...) {
        log_error("evidence frame worker error", {{"detail", "unknown exception"}});
      }
      {
        std::lock_guard<std::mutex> lock(mutex);
        frame_busy = false;
        idle_cv.notify_all();
      }
    }
    std::lock_guard<std::mutex> lock(mutex);
    frame_busy = false;
    idle_cv.notify_all();
  }

  void clip_loop() {
    for (;;) {
      ClipJob job;
      bool has_job = false;
      bool run_maintenance_now = false;
      {
        std::unique_lock<std::mutex> lock(mutex);
        if (clip_queue.empty()) {
          if (stopping) {
            break;
          }
          if (options.background_maintenance) {
            clip_cv.wait_for(lock, std::chrono::milliseconds(500));
          } else {
            clip_cv.wait(lock, [this] { return stopping || !clip_queue.empty(); });
          }
          if (clip_queue.empty() && stopping) {
            break;
          }
        }
        // Maintenance is time-driven, independent of clip load: a sustained
        // event stream must never starve retention or disk-pressure recovery.
        if (!stopping && options.background_maintenance) {
          const std::int64_t now = core::utc_now_ms();
          if (now - last_maintenance_ms >= options.maintenance_interval_ms) {
            last_maintenance_ms = now;
            run_maintenance_now = true;
          }
        }
        if (!run_maintenance_now && !clip_queue.empty()) {
          job = std::move(clip_queue.front());
          clip_queue.pop_front();
          clip_busy = true;
          has_job = true;
        }
      }
      if (run_maintenance_now) {
        try {
          run_maintenance(core::utc_now_ms());
        } catch (const std::exception& error) {
          log_warn("evidence maintenance error", {{"detail", error.what()}});
        } catch (...) {
          log_warn("evidence maintenance error", {{"detail", "unknown exception"}});
        }
        continue;
      }
      if (has_job) {
        try {
          process_clip_job(job);
        } catch (const std::exception& error) {
          log_error("evidence clip worker error", {{"detail", error.what()}});
        } catch (...) {
          log_error("evidence clip worker error", {{"detail", "unknown exception"}});
        }
        {
          std::lock_guard<std::mutex> lock(mutex);
          clip_busy = false;
          if (options.metrics != nullptr) {
            options.metrics->set_gauge("evidence_clips_pending",
                                       static_cast<double>(clip_queue.size()));
          }
          idle_cv.notify_all();
        }
      }
    }
    std::lock_guard<std::mutex> lock(mutex);
    clip_busy = false;
    idle_cv.notify_all();
  }

  // --- Public operations ---------------------------------------------------

  Status start() {
    std::error_code ec;
    for (const auto& directory : {clips_dir, snapshots_dir, tmp_dir}) {
      std::filesystem::create_directories(directory, ec);
      if (ec) {
        return Status::error(ErrorCode::io_error,
                             "cannot create evidence directory '" + directory.string() + "': " +
                                 ec.message(),
                             "evidence");
      }
    }
    if (encoders.empty()) {
      encoders = create_available_clip_encoders();
    }

    // Startup cleanup (Section 10.3): stale spool dirs and partial temp files.
    {
      std::error_code iter_ec;
      std::filesystem::directory_iterator it(
          tmp_dir, std::filesystem::directory_options::skip_permission_denied, iter_ec);
      const std::filesystem::directory_iterator end;
      while (!iter_ec && it != end) {
        const std::filesystem::path entry = it->path();
        if (entry.filename().string().rfind("event_", 0) == 0 ||
            entry.extension() == ".tmp") {
          std::error_code rm_ec;
          std::filesystem::remove_all(entry, rm_ec);
        }
        it.increment(iter_ec);
      }
      for (const auto& directory : {clips_dir, snapshots_dir}) {
        std::error_code dir_ec;
        std::filesystem::recursive_directory_iterator file_it(
            directory, std::filesystem::directory_options::skip_permission_denied, dir_ec);
        const std::filesystem::recursive_directory_iterator dir_end;
        while (!dir_ec && file_it != dir_end) {
          std::error_code file_ec;
          if (file_it->is_regular_file(file_ec) && file_it->path().extension() == ".tmp") {
            std::error_code rm_ec;
            std::filesystem::remove(file_it->path(), rm_ec);
          }
          file_it.increment(dir_ec);
        }
      }
    }

    // Crash recovery through the event store (Section 10.3).
    if (options.event_repo != nullptr) {
      const std::string now_utc = core::format_utc_ms(core::utc_now_ms());
      const auto closed = options.event_repo->close_active_events(now_utc);
      if (!closed) {
        log_warn("startup recovery: cannot close active events",
                 {{"detail", closed.error().describe()}});
      } else if (closed.value() > 0) {
        log_info("startup recovery: closed active events",
                 {{"count", closed.value()}});
        record_system_event("info", "closed_by_restart",
                            "Active events from the previous run were closed",
                            {{"count", closed.value()}});
      }
      const auto interrupted = options.event_repo->mark_interrupted_clips(now_utc);
      if (!interrupted) {
        log_warn("startup recovery: cannot mark interrupted clips",
                 {{"detail", interrupted.error().describe()}});
      } else if (interrupted.value() > 0) {
        log_warn("startup recovery: interrupted clips marked failed",
                 {{"count", interrupted.value()}});
        record_system_event("warn", "interrupted_clips",
                            "Pending clips interrupted by shutdown were marked failed",
                            {{"count", interrupted.value()}});
      }
    }

    std::vector<std::string> chain;
    for (const auto& encoder : encoders) {
      if (encoder) {
        chain.emplace_back(encoder->codec_name());
      }
    }
    {
      std::lock_guard<std::mutex> lock(mutex);
      stopping = false;
      started = true;
      // Run the first maintenance pass on the first idle tick so a disk that
      // is already under pressure recovers before the first clip event.
      last_maintenance_ms = 0;
    }
    frame_thread = std::thread([this] { frame_loop(); });
    clip_thread = std::thread([this] { clip_loop(); });
    log_info("evidence service started",
             {{"codec_chain", chain}, {"clips_dir", clips_dir.string()}});
    return Status::success();
  }

  void stop() {
    {
      std::lock_guard<std::mutex> lock(mutex);
      if (!started) {
        return;
      }
      stopping = true;
      for (auto& [id, session] : sessions) {
        static_cast<void>(id);
        enqueue_clip_locked(session);
      }
      sessions.clear();
      frame_cv.notify_all();
      clip_cv.notify_all();
    }
    if (frame_thread.joinable()) {
      frame_thread.join();
    }
    if (clip_thread.joinable()) {
      clip_thread.join();
    }
    {
      std::lock_guard<std::mutex> lock(mutex);
      started = false;
      stopping = false;
      frame_queue.clear();
      clip_queue.clear();
    }
  }

  Status begin_event(EvidenceEventStart event) {
    if (!is_safe_id(event.event_id)) {
      return Status::error(ErrorCode::invalid_argument,
                           "event id must be a safe identifier ([A-Za-z0-9_-], 1..128 chars)",
                           "evidence");
    }
    if (event.camera_id.empty()) {
      return Status::error(ErrorCode::invalid_argument, "event is missing its camera id",
                           "evidence");
    }
    if (event.confirmed_wall_ms <= 0) {
      event.confirmed_wall_ms = core::utc_now_ms();
    }

    CameraEvidenceContext context;
    std::vector<BufferedFrame> pre_roll;
    {
      std::lock_guard<std::mutex> lock(mutex);
      const auto it = cameras.find(event.camera_id);
      if (it == cameras.end() || !it->second.ring) {
        return Status::error(ErrorCode::not_found,
                             "camera '" + event.camera_id + "' is not configured for evidence",
                             "evidence");
      }
      if (sessions.find(event.event_id) != sessions.end()) {
        return Status::error(ErrorCode::invalid_argument,
                             "duplicate evidence session for event '" + event.event_id + "'",
                             "evidence");
      }
      context = it->second.context;
      pre_roll = it->second.ring->snapshot();
    }

    const EvidenceSettings& settings = context.settings;
    const std::string now_utc = core::format_utc_ms(core::utc_now_ms());
    const auto date_result = core::local_date_path(event.confirmed_wall_ms, options.site_timezone);
    const std::string date_path = date_result ? date_result.value() : "1970/01/01";

    // 1. Snapshot: written atomically at analysis resolution with evidence
    //    privacy masks and burned-in overlay.
    if (!event.bgr.empty() && event.bgr.type() == CV_8UC3) {
      OverlayOptions overlay;
      if (settings.overlay) {
        overlay.draw_boxes = true;
        overlay.draw_labels = true;
        overlay.camera_name = context.camera_name;
        overlay.rule_name = event.rule_name;
        overlay.timestamp_text =
            banner_time(event.confirmed_wall_ms, options.site_timezone);
      } else {
        overlay.draw_boxes = false;
        overlay.draw_labels = false;
      }
      const cv::Mat rendered =
          render_evidence_frame(event.bgr, event.boxes, context.privacy_masks, overlay);
      const EncodedJpeg jpeg = encode_jpeg(rendered, settings.jpeg_quality);
      if (jpeg.ok && !jpeg.bytes.empty()) {
        const std::filesystem::path relative =
            std::filesystem::path("snapshots") / date_path / (event.event_id + ".jpg");
        const Status written = write_file_atomic(options.data_dir / relative, jpeg.bytes);
        if (written) {
          if (options.event_repo != nullptr) {
            const Status updated = options.event_repo->set_snapshot_path(
                event.event_id, relative.generic_string(), now_utc);
            if (!updated) {
              log_warn("cannot record snapshot path",
                       {{"event_id", event.event_id},
                        {"detail", updated.error().describe()}});
            }
          }
          if (options.metrics != nullptr) {
            options.metrics->increment("evidence_snapshots_written", 1);
          }
        } else {
          if (options.metrics != nullptr) {
            options.metrics->increment("evidence_snapshot_failures", 1);
          }
          log_error("cannot write evidence snapshot",
                    {{"event_id", event.event_id}, {"detail", written.error().describe()}});
          record_system_event("warn", "snapshot_write_failed",
                              "Evidence snapshot could not be written",
                              {{"event_id", event.event_id}});
        }
      } else {
        if (options.metrics != nullptr) {
          options.metrics->increment("evidence_snapshot_failures", 1);
        }
        log_error("cannot encode evidence snapshot", {{"event_id", event.event_id}});
      }
    } else {
      log_warn("confirmation frame unusable; snapshot skipped",
               {{"event_id", event.event_id}});
    }

    // 2. Disk watermark: skip clip assembly under critical pressure but keep
    //    the snapshot and event.
    const double ratio = current_disk_ratio();
    if (options.metrics != nullptr) {
      options.metrics->set_gauge("evidence_disk_usage_ratio", ratio);
    }
    if (ratio >= options.settings.disk_critical_ratio || storage_over_budget()) {
      mark_clip_status(event.event_id, "skipped_disk_pressure", std::nullopt);
      if (options.metrics != nullptr) {
        options.metrics->increment("evidence_clips_skipped_disk_pressure", 1);
      }
      log_warn("clip session skipped: disk pressure",
               {{"event_id", event.event_id}, {"disk_usage_ratio", ratio}});
      return Status::success();
    }

    // 3. Clip session: spool pre-roll frames from the ring buffer into
    //    data/tmp/event_<id>/ and keep appending post-roll frames.
    const std::size_t max_frames = std::max<std::size_t>(
        1, static_cast<std::size_t>(std::llround(settings.max_clip_seconds *
                                                 context.evidence_fps)));
    const std::size_t keep = std::min(pre_roll.size(), max_frames);
    const std::size_t start_index = pre_roll.size() - keep;
    const std::filesystem::path spool_dir = tmp_dir / ("event_" + event.event_id);
    remove_directory_best_effort(spool_dir);
    std::error_code ec;
    std::filesystem::create_directories(spool_dir, ec);
    bool spool_ok = !ec;
    for (std::size_t i = start_index; spool_ok && i < pre_roll.size(); ++i) {
      spool_ok = write_file_bytes(spool_dir / frame_file_name(i - start_index), pre_roll[i].jpeg);
    }
    if (!spool_ok) {
      remove_directory_best_effort(spool_dir);
      mark_clip_status(event.event_id, "failed", std::nullopt);
      if (options.metrics != nullptr) {
        options.metrics->increment("evidence_clip_failures", 1);
      }
      log_error("cannot create evidence clip spool",
                {{"event_id", event.event_id}, {"path", spool_dir.string()}});
      return Status::success();
    }

    auto session = std::make_shared<ActiveSession>();
    session->event_id = event.event_id;
    session->camera_id = event.camera_id;
    session->spool_dir = spool_dir;
    session->clip_base_path = clips_dir / date_path / (event.event_id + ".mp4");
    session->evidence_fps = context.evidence_fps;
    session->post_ms = ms_from_seconds(settings.post_seconds);
    session->confirmed_wall_ms = event.confirmed_wall_ms;
    session->target_end_ms = event.confirmed_wall_ms + session->post_ms;
    session->hard_deadline_ms =
        (keep > 0 ? pre_roll[start_index].capture_wall_ms : event.confirmed_wall_ms) +
        ms_from_seconds(settings.max_clip_seconds);
    session->max_frames = max_frames;
    session->frame_count = keep;
    session->last_seq = pre_roll.empty() ? 0 : pre_roll.back().frame_seq;

    bool needs_immediate_clip = false;
    {
      std::lock_guard<std::mutex> lock(mutex);
      if (sessions.find(event.event_id) != sessions.end()) {
        return Status::error(ErrorCode::invalid_argument,
                             "duplicate evidence session for event '" + event.event_id + "'",
                             "evidence");
      }
      needs_immediate_clip = session->frame_count >= session->max_frames;
      if (needs_immediate_clip) {
        enqueue_clip_locked(session);
      } else {
        sessions.emplace(event.event_id, std::move(session));
      }
    }
    return Status::success();
  }

  void end_event(std::string_view event_id, std::int64_t closed_wall_ms) {
    std::lock_guard<std::mutex> lock(mutex);
    const auto it = sessions.find(std::string(event_id));
    if (it == sessions.end()) {
      return;
    }
    ActiveSession& session = *it->second;
    session.closed = true;
    session.target_end_ms =
        std::max(session.target_end_ms, closed_wall_ms + session.post_ms);
  }

  void tick(std::int64_t now_wall_ms) {
    std::lock_guard<std::mutex> lock(mutex);
    for (auto it = sessions.begin(); it != sessions.end();) {
      const ActiveSession& session = *it->second;
      if (now_wall_ms >= session.target_end_ms || now_wall_ms >= session.hard_deadline_ms) {
        enqueue_clip_locked(it->second);
        it = sessions.erase(it);
      } else {
        ++it;
      }
    }
  }

  void flush() {
    std::unique_lock<std::mutex> lock(mutex);
    idle_cv.wait(lock, [this] {
      return !started || (frame_queue.empty() && clip_queue.empty() && !frame_busy &&
                          !clip_busy);
    });
  }

  void run_maintenance(std::int64_t now_wall_ms) {
    const std::string now_utc = core::format_utc_ms(now_wall_ms);
    std::size_t purged_clips = 0;
    std::size_t purged_snapshots = 0;

    // 1. Retention purge: remove snapshots/clips older than retention_days and
    //    null the event pointers (events themselves are retained).
    if (options.event_repo != nullptr && options.settings.retention_days > 0) {
      const std::int64_t cutoff_ms =
          now_wall_ms - static_cast<std::int64_t>(options.settings.retention_days) * kMsPerDay;
      const auto records = options.event_repo->list_with_evidence_before(
          core::format_utc_ms(cutoff_ms), 5000);
      if (!records) {
        log_warn("retention query failed", {{"detail", records.error().describe()}});
      } else {
        for (const store::EventRecord& record : records.value()) {
          bool clear_snapshot = false;
          bool clear_clip = false;
          if (record.snapshot_path.has_value() && !record.snapshot_path->empty()) {
            std::error_code ec;
            if (std::filesystem::remove(options.data_dir / *record.snapshot_path, ec)) {
              ++purged_snapshots;
            }
            clear_snapshot = true;
          }
          if (record.clip_path.has_value() && !record.clip_path->empty()) {
            std::error_code ec;
            if (std::filesystem::remove(options.data_dir / *record.clip_path, ec)) {
              ++purged_clips;
            }
            clear_clip = true;
          }
          if (clear_snapshot || clear_clip) {
            const Status cleared = options.event_repo->clear_evidence_paths(
                record.id, clear_snapshot, clear_clip, now_utc);
            if (!cleared) {
              log_warn("cannot clear purged evidence paths",
                       {{"event_id", record.id}, {"detail", cleared.error().describe()}});
            }
          }
        }
      }
    }

    // 2. Disk watermarks (Section 6.11): critical usage or storage budget =>
    //    purge oldest/lowest-severity clips first, then snapshots, until back
    //    under the warn ratio and the storage budget. Snapshot purging keeps
    //    recovery possible when clips alone cannot reclaim enough space (e.g.
    //    a shared system volume). Unrecoverable pressure is recorded once per
    //    episode, and recovery closes the episode.
    double ratio = current_disk_ratio();
    std::uint64_t storage = evidence_storage_bytes();
    const std::uint64_t budget = storage_budget_bytes();
    const auto over_budget = [&]() { return budget > 0 && storage > budget; };
    const auto above_warn = [&]() {
      return ratio >= options.settings.disk_warn_ratio || over_budget();
    };
    const auto above_critical = [&]() {
      return ratio >= options.settings.disk_critical_ratio || over_budget();
    };
    const auto subtract_file_size = [&storage](std::uintmax_t size) {
      if (size > 0 && storage >= static_cast<std::uint64_t>(size)) {
        storage -= static_cast<std::uint64_t>(size);
      }
    };
    if (above_critical()) {
      if (!disk_warning_active.exchange(true)) {
        record_system_event("critical", "disk_critical",
                            "Evidence disk usage is critical; purging oldest evidence",
                            {{"disk_usage_ratio", ratio}});
      }
      if (options.event_repo != nullptr) {
        const auto clips = options.event_repo->list_events_with_clip();
        if (!clips) {
          log_warn("clip purge query failed", {{"detail", clips.error().describe()}});
        } else {
          for (const store::EventRecord& record : clips.value()) {
            if (!above_warn()) {
              break;
            }
            std::error_code ec;
            const std::filesystem::path file = options.data_dir / *record.clip_path;
            const std::uintmax_t size = std::filesystem::file_size(file, ec);
            ec.clear();
            const bool removed = std::filesystem::remove(file, ec);
            if (removed && !ec) {
              subtract_file_size(size);
            } else {
              storage = evidence_storage_bytes();
            }
            const Status cleared =
                options.event_repo->clear_evidence_paths(record.id, false, true, now_utc);
            if (cleared) {
              if (removed) {
                ++purged_clips;
              }
            } else {
              log_warn("cannot clear purged clip path",
                       {{"event_id", record.id}, {"detail", cleared.error().describe()}});
            }
            ratio = current_disk_ratio();
          }
        }
      }
      if (above_warn() && options.event_repo != nullptr) {
        const auto snapshots = options.event_repo->list_events_with_snapshot();
        if (!snapshots) {
          log_warn("snapshot purge query failed", {{"detail", snapshots.error().describe()}});
        } else {
          for (const store::EventRecord& record : snapshots.value()) {
            if (!above_warn()) {
              break;
            }
            std::error_code ec;
            const std::filesystem::path file = options.data_dir / *record.snapshot_path;
            const std::uintmax_t size = std::filesystem::file_size(file, ec);
            ec.clear();
            const bool removed = std::filesystem::remove(file, ec);
            if (removed && !ec) {
              subtract_file_size(size);
            } else {
              storage = evidence_storage_bytes();
            }
            const Status cleared =
                options.event_repo->clear_evidence_paths(record.id, true, false, now_utc);
            if (cleared) {
              if (removed) {
                ++purged_snapshots;
              }
            } else {
              log_warn("cannot clear purged snapshot path",
                       {{"event_id", record.id}, {"detail", cleared.error().describe()}});
            }
            ratio = current_disk_ratio();
          }
        }
      }
      if (above_critical()) {
        log_error("evidence disk usage critical",
                  {{"disk_usage_ratio", ratio}, {"max_storage_gb", options.settings.max_storage_gb}});
        if (!disk_unrecovered_active.exchange(true)) {
          record_system_event(
              "critical", "disk_pressure_unrecovered",
              "Evidence disk usage remains critical after purging all evidence; free disk space",
              {{"disk_usage_ratio", ratio},
               {"max_storage_gb", options.settings.max_storage_gb},
               {"evidence_storage_bytes", storage}});
        }
      } else {
        disk_unrecovered_active.store(false);
      }
    } else {
      disk_unrecovered_active.store(false);
      if (ratio >= options.settings.disk_warn_ratio) {
        if (!disk_warning_active.exchange(true)) {
          record_system_event("warn", "disk_warn", "Evidence disk usage is above the warning level",
                              {{"disk_usage_ratio", ratio}});
        }
        log_warn("evidence disk usage above warning level", {{"disk_usage_ratio", ratio}});
      } else if (disk_warning_active.exchange(false)) {
        record_system_event("info", "disk_recovered",
                            "Evidence disk usage returned below the warning level",
                            {{"disk_usage_ratio", ratio}});
      }
    }

    if (options.metrics != nullptr) {
      options.metrics->set_gauge("evidence_disk_usage_ratio", ratio);
      if (purged_clips > 0) {
        options.metrics->increment("evidence_purged_clips", static_cast<std::int64_t>(purged_clips));
      }
      if (purged_snapshots > 0) {
        options.metrics->increment("evidence_purged_snapshots",
                                   static_cast<std::int64_t>(purged_snapshots));
      }
    }
    if (purged_clips > 0 || purged_snapshots > 0) {
      log_info("evidence purge completed",
               {{"clips", purged_clips}, {"snapshots", purged_snapshots}});
    }
  }
};

EvidenceService::EvidenceService(EvidenceServiceOptions options)
    : impl_(std::make_unique<Impl>(std::move(options))) {}

EvidenceService::~EvidenceService() {
  if (impl_) {
    impl_->stop();
  }
}

void EvidenceService::configure_camera(CameraEvidenceContext context) {
  if (context.camera_id.empty()) {
    return;
  }
  Impl::CameraState state;
  state.context = std::move(context);
  state.ring = std::make_unique<EvidenceRingBuffer>(
      evidence_ring_capacity(state.context.settings.pre_seconds, state.context.evidence_fps));
  std::lock_guard<std::mutex> lock(impl_->mutex);
  const auto existing = impl_->cameras.find(state.context.camera_id);
  if (existing != impl_->cameras.end() &&
      same_camera_context(existing->second.context, state.context)) {
    return;  // unchanged: keep the existing pre-roll ring buffer
  }
  impl_->cameras[state.context.camera_id] = std::move(state);
}

void EvidenceService::remove_camera(std::string_view camera_id) {
  std::lock_guard<std::mutex> lock(impl_->mutex);
  impl_->cameras.erase(std::string(camera_id));
}

core::Status EvidenceService::start() { return impl_->start(); }

void EvidenceService::stop() { impl_->stop(); }

void EvidenceService::offer_frame(std::string_view camera_id, cv::Mat bgr,
                                  EvidenceFrameInput input) {
  if (input.capture_wall_ms <= 0) {
    input.capture_wall_ms = core::utc_now_ms();
  }
  Impl::FrameJob job;
  job.camera_id = std::string(camera_id);
  job.bgr = std::move(bgr);
  job.capture_wall_ms = input.capture_wall_ms;
  job.frame_seq = input.frame_seq;
  job.boxes = std::move(input.boxes);
  std::lock_guard<std::mutex> lock(impl_->mutex);
  if (impl_->stopping || !impl_->started) {
    return;
  }
  if (impl_->frame_queue.size() >= impl_->options.max_pending_frames) {
    if (impl_->options.metrics != nullptr) {
      impl_->options.metrics->increment("evidence_frames_dropped",
                                        {{"camera_id", job.camera_id}}, 1);
    }
    return;
  }
  impl_->frame_queue.push_back(std::move(job));
  impl_->frame_cv.notify_one();
}

core::Status EvidenceService::begin_event(EvidenceEventStart event) {
  try {
    return impl_->begin_event(std::move(event));
  } catch (const std::exception& error) {
    impl_->log_error("evidence begin_event error", {{"detail", error.what()}});
    return core::Status::error(core::ErrorCode::internal_error,
                               std::string("evidence begin_event failed: ") + error.what(),
                               "evidence");
  }
}

void EvidenceService::end_event(std::string_view event_id, std::int64_t closed_wall_ms) {
  impl_->end_event(event_id, closed_wall_ms);
}

void EvidenceService::tick(std::int64_t now_wall_ms) { impl_->tick(now_wall_ms); }

void EvidenceService::flush() { impl_->flush(); }

void EvidenceService::run_maintenance(std::int64_t now_wall_ms) {
  impl_->run_maintenance(now_wall_ms);
}

std::vector<std::string> EvidenceService::codec_chain() const {
  std::lock_guard<std::mutex> lock(impl_->mutex);
  std::vector<std::string> chain;
  for (const auto& encoder : impl_->encoders) {
    if (encoder) {
      chain.emplace_back(encoder->codec_name());
    }
  }
  return chain;
}

std::size_t EvidenceService::active_session_count() const {
  std::lock_guard<std::mutex> lock(impl_->mutex);
  return impl_->sessions.size();
}

double EvidenceService::disk_usage() const { return impl_->current_disk_ratio(); }

}  // namespace sentinel::evidence
