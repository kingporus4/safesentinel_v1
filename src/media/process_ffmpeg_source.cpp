#include "media/process_ffmpeg_source.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include <opencv2/core.hpp>

#include "core/redact.hpp"
#include "core/time.hpp"
#include "media/child_process.hpp"
#include "media/error_classifier.hpp"
#include "media/wire_format.hpp"

namespace sentinel::media {
namespace {

constexpr int kStderrReadChunk = 4096;
constexpr int kMaxStderrLineBytes = 4096;
constexpr int kMaxDiagnosticLineBytes = 256;
constexpr int kDrainBudgetBytes = 64 * 1024;
constexpr int kPollSliceMs = 25;
constexpr int kExitReapTimeoutMs = 200;

void validate_options(const ProcessFfmpegOptions& options) {
  if (options.test_pattern) {
    if (!std::isfinite(options.test_pattern_fps) || options.test_pattern_fps <= 0.0 ||
        options.test_pattern_fps > 120.0) {
      throw std::invalid_argument("ProcessFfmpegSource test_pattern_fps must be in (0, 120]");
    }
  } else if (options.input.empty()) {
    throw std::invalid_argument("ProcessFfmpegSource input must not be empty");
  }
  if (options.width < 16 || options.width > 4096 || options.height < 16 ||
      options.height > 4096) {
    throw std::invalid_argument("ProcessFfmpegSource dimensions out of range");
  }
  if (options.stall_timeout_ms <= 0) {
    throw std::invalid_argument("ProcessFfmpegSource stall_timeout_ms must be positive");
  }
  if (options.reconnect_backoff_ms.empty()) {
    throw std::invalid_argument("ProcessFfmpegSource reconnect_backoff_ms must not be empty");
  }
  for (const int delay : options.reconnect_backoff_ms) {
    if (delay < 0) {
      throw std::invalid_argument(
          "ProcessFfmpegSource reconnect_backoff_ms entries must be non-negative");
    }
  }
  if (options.failed_auth_retry_ms <= 0) {
    throw std::invalid_argument("ProcessFfmpegSource failed_auth_retry_ms must be positive");
  }
  if (options.io_timeout_ms <= 0) {
    throw std::invalid_argument("ProcessFfmpegSource io_timeout_ms must be positive");
  }
  if (options.max_consecutive_decode_errors <= 0) {
    throw std::invalid_argument(
        "ProcessFfmpegSource max_consecutive_decode_errors must be positive");
  }
  if (options.graceful_stop_ms < 0) {
    throw std::invalid_argument("ProcessFfmpegSource graceful_stop_ms must be non-negative");
  }
  if (options.rtsp && options.rtsp_transport != "tcp" && options.rtsp_transport != "udp") {
    throw std::invalid_argument("ProcessFfmpegSource rtsp_transport must be 'tcp' or 'udp'");
  }
}

struct StderrDrain {
  bool auth_failure = false;
  std::string auth_message;
  bool fatal = false;
  std::string fatal_message;
  int decode_errors = 0;
};

}  // namespace

struct ProcessFfmpegSource::Impl {
  explicit Impl(ProcessFfmpegOptions opts) : options(std::move(opts)) {}

  ProcessFfmpegOptions options;

  ChildProcess child;
  SourceHealth health;
  bool running = false;
  bool finished = false;
  std::uint64_t next_frame_seq = 0;
  core::MonoMs next_attempt_mono_ms = 0;
  std::size_t backoff_index = 0;
  int consecutive_decode_errors = 0;
  core::MonoMs last_progress_mono_ms = 0;

  std::string stderr_line;
  std::string last_stderr_line;

  // Incremental wire reader state (a frame may span multiple read() calls).
  std::array<std::uint8_t, wire::kHeaderBytes> header_bytes{};
  std::size_t header_filled = 0;
  wire::FrameHeader header;
  bool have_header = false;
  std::vector<std::uint8_t> payload;
  std::size_t payload_filled = 0;

  void reset_parser() {
    header_filled = 0;
    header = {};
    have_header = false;
    payload.clear();
    payload_filled = 0;
  }

  std::vector<std::string> build_args() const {
    std::vector<std::string> args;
    if (options.test_pattern) {
      args.emplace_back("--test-pattern");
      args.emplace_back("--fps");
      args.emplace_back(std::to_string(options.test_pattern_fps));
    } else {
      args.emplace_back("--input");
      args.push_back(options.input);
      if (options.rtsp) {
        args.emplace_back("--rtsp-transport");
        args.push_back(options.rtsp_transport);
      }
    }
    args.emplace_back("--width");
    args.emplace_back(std::to_string(options.width));
    args.emplace_back("--height");
    args.emplace_back(std::to_string(options.height));
    args.emplace_back("--timeout-ms");
    args.emplace_back(std::to_string(options.io_timeout_ms));
    if (options.pace_realtime) {
      args.emplace_back("--pace-realtime");
    }
    if (options.loop) {
      args.emplace_back("--loop");
    }
    if (options.max_frames != 0) {
      args.emplace_back("--max-frames");
      args.emplace_back(std::to_string(options.max_frames));
    }
    return args;
  }

  bool spawn(core::MonoMs now, std::string& error) {
    const std::string executable = options.child_executable.empty()
                                       ? default_media_child_executable()
                                       : options.child_executable;
    child.cleanup(0);
    if (!child.start(executable, build_args(), error)) {
      return false;
    }
    reset_parser();
    stderr_line.clear();
    last_stderr_line.clear();
    consecutive_decode_errors = 0;
    health.state = SourceState::connecting;
    last_progress_mono_ms = now;
    return true;
  }

  void schedule_reconnect(SourceState state, const std::string& message, core::MonoMs now,
                          bool auth) {
    child.cleanup(0);
    reset_parser();
    stderr_line.clear();
    health.reconnects += 1;
    health.state = state;
    health.last_error = core::redact::text(message.empty() ? "decoder child disconnected" : message);
    int delay = 0;
    if (auth) {
      delay = options.failed_auth_retry_ms;
    } else {
      const std::size_t index =
          std::min(backoff_index, options.reconnect_backoff_ms.size() - 1);
      delay = options.reconnect_backoff_ms[index];
      if (backoff_index + 1 < options.reconnect_backoff_ms.size()) {
        ++backoff_index;
      }
    }
    next_attempt_mono_ms = now + delay;
  }

  void process_stderr_line(const std::string& raw, StderrDrain& drain) {
    std::string line = raw;
    while (!line.empty() && (line.back() == '\r' || line.back() == '\n')) {
      line.pop_back();
    }
    if (line.empty()) {
      return;
    }
    if (line.size() > static_cast<std::size_t>(kMaxDiagnosticLineBytes)) {
      last_stderr_line = line.substr(0, static_cast<std::size_t>(kMaxDiagnosticLineBytes));
    } else {
      last_stderr_line = line;
    }
    const ChildEvent event = classify_child_line(line);
    switch (event.kind) {
      case ChildEventKind::ignored:
      case ChildEventKind::info:
        return;
      case ChildEventKind::auth_error:
        if (!drain.auth_failure) {
          drain.auth_failure = true;
          drain.auth_message = event.message;
        }
        return;
      case ChildEventKind::decode_error:
        ++drain.decode_errors;
        return;
      case ChildEventKind::fatal_error:
        if (!drain.fatal) {
          drain.fatal = true;
          drain.fatal_message = event.message;
        }
        return;
    }
  }

  StderrDrain drain_stderr() {
    StderrDrain drain;
    std::array<std::uint8_t, kStderrReadChunk> buffer{};
    int budget = kDrainBudgetBytes;
    while (budget > 0) {
      std::size_t got = 0;
      const IoResult io = child.read_stderr(buffer.data(), buffer.size(), got, 0);
      if (io != IoResult::data) {
        break;
      }
      budget -= static_cast<int>(got);
      for (std::size_t i = 0; i < got; ++i) {
        const char c = static_cast<char>(buffer[i]);
        if (c == '\n') {
          process_stderr_line(stderr_line, drain);
          stderr_line.clear();
        } else if (stderr_line.size() < static_cast<std::size_t>(kMaxStderrLineBytes)) {
          stderr_line.push_back(c);
        }
      }
    }
    return drain;
  }

  // Applies decoded stderr events to counters/state. Returns true when the
  // child was retired (killed and reconnect scheduled).
  bool apply_drain(const StderrDrain& drain, core::MonoMs now) {
    health.decode_errors += static_cast<std::uint64_t>(drain.decode_errors);
    consecutive_decode_errors += drain.decode_errors;
    if (drain.auth_failure) {
      schedule_reconnect(SourceState::failed_auth, drain.auth_message, now, true);
      return true;
    }
    if (drain.fatal) {
      schedule_reconnect(SourceState::reconnecting, drain.fatal_message, now, false);
      return true;
    }
    if (consecutive_decode_errors > options.max_consecutive_decode_errors) {
      schedule_reconnect(
          SourceState::reconnecting,
          "too many consecutive corrupt frames (" +
              std::to_string(consecutive_decode_errors) + "); reconnecting",
          now, false);
      return true;
    }
    return false;
  }

  void handle_child_eof(core::MonoMs now) {
    StderrDrain drain = drain_stderr();
    if (!stderr_line.empty()) {
      process_stderr_line(stderr_line, drain);
      stderr_line.clear();
    }
    if (apply_drain(drain, now)) {
      return;
    }
    int exit_code = -1;
    const bool exited = child.wait_for_exit(kExitReapTimeoutMs, &exit_code);
    if (exited && exit_code == 0 && !options.reconnect_on_clean_exit) {
      child.cleanup(0);
      reset_parser();
      health.state = SourceState::stopped;
      running = false;
      finished = true;
      return;
    }
    std::string message;
    if (!last_stderr_line.empty()) {
      message = last_stderr_line;
    } else if (exited) {
      message = "decoder child exited with code " + std::to_string(exit_code);
    } else {
      message = "decoder child closed its output stream";
    }
    schedule_reconnect(SourceState::reconnecting, message, now, false);
  }
};

ProcessFfmpegSource::ProcessFfmpegSource(ProcessFfmpegOptions options)
    : impl_(std::make_unique<Impl>(std::move(options))) {
  validate_options(impl_->options);
  impl_->health.state = SourceState::stopped;
}

ProcessFfmpegSource::~ProcessFfmpegSource() { stop(); }

bool ProcessFfmpegSource::start() {
  Impl& s = *impl_;
  if (s.running) {
    return true;
  }
  s.child.cleanup(0);
  s.health = SourceHealth{};
  s.health.state = SourceState::connecting;
  s.running = true;
  s.finished = false;
  s.next_frame_seq = 0;
  s.backoff_index = 0;
  s.consecutive_decode_errors = 0;
  s.next_attempt_mono_ms = 0;
  s.stderr_line.clear();
  s.last_stderr_line.clear();
  s.reset_parser();
  std::string error;
  if (!s.spawn(core::mono_now_ms(), error)) {
    s.health.state = SourceState::failed;
    s.health.last_error = core::redact::text(error);
    s.running = false;
    return false;
  }
  return true;
}

bool ProcessFfmpegSource::read(Frame& out, int timeout_ms) {
  Impl& s = *impl_;
  if (!s.running || s.finished) {
    return false;
  }
  const core::MonoMs deadline = core::mono_now_ms() + std::max(timeout_ms, 0);
  for (;;) {
    if (!s.running || s.finished) {
      return false;
    }
    core::MonoMs now = core::mono_now_ms();
    if (now >= deadline) {
      return false;
    }

    if (!s.child.started()) {
      if (now < s.next_attempt_mono_ms) {
        const core::MonoMs wake = std::min(deadline, s.next_attempt_mono_ms);
        const core::MonoMs wait = std::max<core::MonoMs>(1, wake - now);
        std::this_thread::sleep_for(std::chrono::milliseconds(wait));
        continue;
      }
      std::string error;
      if (!s.spawn(now, error)) {
        s.schedule_reconnect(SourceState::reconnecting, error, now, false);
      }
      continue;
    }

    const StderrDrain drain = s.drain_stderr();
    if (s.apply_drain(drain, now)) {
      continue;
    }
    now = core::mono_now_ms();
    if (now >= deadline) {
      return false;
    }
    if (now - s.last_progress_mono_ms >= s.options.stall_timeout_ms) {
      s.schedule_reconnect(SourceState::reconnecting,
                           "stream stalled: no frame for " +
                               std::to_string(now - s.last_progress_mono_ms) + " ms",
                           now, false);
      continue;
    }

    const int slice = static_cast<int>(
        std::clamp<core::MonoMs>(deadline - now, 0, kPollSliceMs));

    if (!s.have_header) {
      std::size_t got = 0;
      const IoResult io = s.child.read_stdout(s.header_bytes.data() + s.header_filled,
                                              wire::kHeaderBytes - s.header_filled, got, slice);
      if (io == IoResult::data) {
        s.header_filled += got;
        if (s.header_filled == wire::kHeaderBytes) {
          wire::FrameHeader parsed;
          std::string parse_error;
          if (!wire::decode_header(s.header_bytes, parsed, parse_error)) {
            s.schedule_reconnect(SourceState::reconnecting,
                                 "invalid frame header from decoder child: " + parse_error, now,
                                 false);
            continue;
          }
          if (parsed.width != static_cast<std::uint32_t>(s.options.width) ||
              parsed.height != static_cast<std::uint32_t>(s.options.height)) {
            s.schedule_reconnect(SourceState::reconnecting,
                                 "decoder child frame dimensions do not match configuration", now,
                                 false);
            continue;
          }
          s.header = parsed;
          s.have_header = true;
          s.payload.assign(static_cast<std::size_t>(parsed.payload_bytes), 0);
          s.payload_filled = 0;
        }
        continue;
      }
      if (io == IoResult::timeout) {
        continue;
      }
      if (io == IoResult::eof) {
        s.handle_child_eof(now);
        continue;
      }
      s.schedule_reconnect(SourceState::reconnecting, "read from decoder child failed", now,
                           false);
      continue;
    }

    const std::size_t remaining = s.payload.size() - s.payload_filled;
    std::size_t got = 0;
    const IoResult io =
        s.child.read_stdout(s.payload.data() + s.payload_filled, remaining, got, slice);
    if (io == IoResult::data) {
      s.payload_filled += got;
      if (s.payload_filled == s.payload.size()) {
        const wire::FrameHeader completed = s.header;
        Frame frame;
        frame.seq = s.next_frame_seq++;
        frame.pts_ms = completed.pts_ms;
        frame.recv_wall_ms = core::utc_now_ms();
        frame.recv_mono_ms = core::mono_now_ms();
        frame.width = s.options.width;
        frame.height = s.options.height;
        frame.bgr.create(frame.height, frame.width, CV_8UC3);
        std::memcpy(frame.bgr.data, s.payload.data(), s.payload.size());
        s.reset_parser();
        s.health.frames_decoded += 1;
        s.health.state = SourceState::streaming;
        s.health.last_frame_mono_ms = frame.recv_mono_ms;
        s.health.last_error.clear();
        s.consecutive_decode_errors = 0;
        s.backoff_index = 0;
        s.last_progress_mono_ms = frame.recv_mono_ms;
        out = std::move(frame);
        return true;
      }
      continue;
    }
    if (io == IoResult::timeout) {
      continue;
    }
    if (io == IoResult::eof) {
      s.handle_child_eof(now);
      continue;
    }
    s.schedule_reconnect(SourceState::reconnecting, "read from decoder child failed", now, false);
  }
}

void ProcessFfmpegSource::stop() {
  Impl& s = *impl_;
  if (s.child.started()) {
    s.child.close_stdin();
    s.child.cleanup(s.options.graceful_stop_ms);
  }
  s.reset_parser();
  s.stderr_line.clear();
  s.running = false;
  s.finished = false;
  s.health.state = SourceState::stopped;
}

SourceHealth ProcessFfmpegSource::health() const { return impl_->health; }

}  // namespace sentinel::media
