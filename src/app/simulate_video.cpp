#include "app/cli.hpp"

#include <chrono>
#include <cstdint>
#include <exception>
#include <ostream>
#include <string>

#include <nlohmann/json.hpp>

#include "media/frame_sampler.hpp"
#include "media/frame_source.hpp"
#include "media/process_ffmpeg_source.hpp"
#include "media/wire_format.hpp"

namespace sentinel::app {
namespace {

constexpr int kSimulationWidth = 640;
constexpr int kSimulationHeight = 360;
constexpr int kSimulationTimeoutMs = 30000;

}  // namespace

int run_simulate_video(const std::filesystem::path& video_path, std::ostream& out,
                       double analysis_fps, double evidence_fps) {
  nlohmann::ordered_json summary = nlohmann::ordered_json::object();
  summary["ok"] = false;
  summary["video"] = video_path.string();
  summary["analysis_fps"] = analysis_fps;
  summary["evidence_fps"] = evidence_fps;
  summary["frames_decoded"] = 0;
  summary["frames_analyzed"] = 0;
  summary["frames_evidence"] = 0;

  std::uint64_t frames_decoded = 0;
  std::uint64_t frames_analyzed = 0;
  std::uint64_t frames_evidence = 0;
  std::uint64_t decode_errors = 0;
  std::uint64_t reconnects = 0;
  std::int64_t first_pts_ms = 0;
  std::int64_t last_pts_ms = 0;
  bool have_pts = false;
  std::string error;
  bool ok = false;

  try {
    // Phase 1 offline simulation: decode through the isolated media child and
    // run the analysis/evidence frame sampler. Vision stages plug in later.
    media::FrameSampler sampler(analysis_fps, evidence_fps);
    media::ProcessFfmpegOptions options;
    options.input = video_path.string();
    options.rtsp = false;
    options.width = kSimulationWidth;
    options.height = kSimulationHeight;
    options.pace_realtime = false;
    options.loop = false;
    options.stall_timeout_ms = 5000;
    options.reconnect_backoff_ms = {60000};
    options.failed_auth_retry_ms = 60000;
    options.reconnect_on_clean_exit = false;
    options.graceful_stop_ms = 500;

    media::ProcessFfmpegSource source(options);
    if (!source.start()) {
      error = source.health().last_error;
    } else {
      const auto deadline =
          std::chrono::steady_clock::now() + std::chrono::milliseconds(kSimulationTimeoutMs);
      for (;;) {
        if (std::chrono::steady_clock::now() >= deadline) {
          error = "video simulation timed out";
          break;
        }
        media::Frame frame;
        if (source.read(frame, 100)) {
          ++frames_decoded;
          if (frame.pts_ms != media::wire::kUnknownPtsMs) {
            if (!have_pts) {
              first_pts_ms = frame.pts_ms;
              have_pts = true;
            }
            last_pts_ms = frame.pts_ms;
          }
          const media::FrameSelection selection = sampler.select(frame);
          if (selection.analysis) {
            ++frames_analyzed;
          }
          if (selection.evidence) {
            ++frames_evidence;
          }
          continue;
        }
        const media::SourceHealth health = source.health();
        if (health.state == media::SourceState::stopped) {
          ok = frames_decoded > 0;
          if (!ok) {
            error = "video contains no decodable frames";
          }
          break;
        }
        if (health.state == media::SourceState::reconnecting ||
            health.state == media::SourceState::failed_auth ||
            health.state == media::SourceState::failed) {
          error = health.last_error.empty() ? "video decode failed" : health.last_error;
          break;
        }
      }
      const media::SourceHealth health = source.health();
      decode_errors = health.decode_errors;
      reconnects = health.reconnects;
      if (!ok && error.empty()) {
        error = health.last_error;
      }
      source.stop();
    }
  } catch (const std::exception& ex) {
    error = ex.what();
  }

  summary["ok"] = ok;
  summary["frames_decoded"] = frames_decoded;
  summary["frames_analyzed"] = frames_analyzed;
  summary["frames_evidence"] = frames_evidence;
  summary["decode_errors"] = decode_errors;
  summary["reconnects"] = reconnects;
  if (have_pts) {
    summary["first_pts_ms"] = first_pts_ms;
    summary["last_pts_ms"] = last_pts_ms;
  }
  if (!ok) {
    summary["error"] = error.empty() ? "video simulation failed" : error;
  }
  out << summary.dump(2) << '\n';
  return ok ? kExitOk : kExitStartupFailed;
}

}  // namespace sentinel::app
