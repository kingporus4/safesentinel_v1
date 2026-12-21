// sentinel-rig-probe: manual RTSP-loop-rig probe for Phase 1 media ingest.
//
// Connects through ProcessFfmpegSource (isolated media child), reads decoded
// frames and reports a single JSON line. Used by scripts/rtsp_rig.{ps1,sh}
// against the local MediaMTX + FFmpeg loop rig. Not part of the shipped app.

#include <chrono>
#include <cstdlib>
#include <iostream>
#include <string>
#include <string_view>

#include <nlohmann/json.hpp>

#include "media/frame_source.hpp"
#include "media/process_ffmpeg_source.hpp"

namespace {

using sentinel::media::Frame;
using sentinel::media::ProcessFfmpegOptions;
using sentinel::media::ProcessFfmpegSource;
using sentinel::media::SourceHealth;
using sentinel::media::SourceState;
using nlohmann::json;

struct ProbeArgs {
  std::string url;
  std::string transport = "tcp";
  int frames = 10;
  int timeout_ms = 20000;
  int width = 160;
  int height = 90;
  int stall_timeout_ms = 8000;
  int reconnect_timeout_ms = 0;  // >0: retry reconnect verification window
  bool expect_auth_fail = false;
};

std::string_view usage_text() {
  return "usage: sentinel-rig-probe --url <rtsp-url> [--frames N] [--timeout-ms N]\n"
         "       [--width W] [--height H] [--transport tcp|udp] [--stall-timeout-ms N]\n"
         "       [--expect-auth-fail]\n";
}

bool parse_int(const std::string& text, int& out) {
  if (text.empty()) {
    return false;
  }
  char* end = nullptr;
  const long value = std::strtol(text.c_str(), &end, 10);
  if (end == nullptr || *end != '\0' || value < 0 || value > 3600000) {
    return false;
  }
  out = static_cast<int>(value);
  return true;
}

bool parse_args(int argc, char** argv, ProbeArgs& args, std::string& error) {
  for (int i = 1; i < argc; ++i) {
    const std::string_view arg = argv[i];
    const auto next = [&](std::string& out) -> bool {
      if (i + 1 >= argc) {
        error = "missing value for " + std::string(arg);
        return false;
      }
      out = argv[++i];
      return true;
    };
    if (arg == "--url") {
      if (!next(args.url)) {
        return false;
      }
    } else if (arg == "--transport") {
      if (!next(args.transport)) {
        return false;
      }
      if (args.transport != "tcp" && args.transport != "udp") {
        error = "--transport must be tcp or udp";
        return false;
      }
    } else if (arg == "--frames" || arg == "--timeout-ms" || arg == "--width" ||
               arg == "--height" || arg == "--stall-timeout-ms" ||
               arg == "--reconnect-timeout-ms") {
      std::string value;
      if (!next(value)) {
        return false;
      }
      int parsed = 0;
      if (!parse_int(value, parsed) || parsed <= 0) {
        error = "invalid integer for " + std::string(arg);
        return false;
      }
      if (arg == "--frames") {
        args.frames = parsed;
      } else if (arg == "--timeout-ms") {
        args.timeout_ms = parsed;
      } else if (arg == "--width") {
        args.width = parsed;
      } else if (arg == "--height") {
        args.height = parsed;
      } else if (arg == "--stall-timeout-ms") {
        args.stall_timeout_ms = parsed;
      } else {
        args.reconnect_timeout_ms = parsed;
      }
    } else if (arg == "--expect-auth-fail") {
      args.expect_auth_fail = true;
    } else if (arg == "--help" || arg == "-h") {
      std::cout << usage_text();
      std::exit(0);
    } else {
      error = "unknown argument '" + std::string(arg) + "'";
      return false;
    }
  }
  if (args.url.empty()) {
    error = "--url is required";
    return false;
  }
  if (args.width < 16 || args.width > 4096 || args.height < 16 || args.height > 4096) {
    error = "invalid dimensions";
    return false;
  }
  return true;
}

}  // namespace

int main(int argc, char** argv) {
  ProbeArgs args;
  std::string error;
  if (!parse_args(argc, argv, args, error)) {
    std::cerr << "sentinel-rig-probe: " << error << "\n" << usage_text();
    return 2;
  }

  ProcessFfmpegOptions options;
  options.input = args.url;
  options.rtsp = true;
  options.rtsp_transport = args.transport;
  options.width = args.width;
  options.height = args.height;
  options.stall_timeout_ms = args.stall_timeout_ms;
  options.reconnect_backoff_ms = {500, 1000, 2000};
  options.failed_auth_retry_ms = 60000;
  options.io_timeout_ms = 5000;
  options.graceful_stop_ms = 1000;

  ProcessFfmpegSource source(options);
  if (!source.start()) {
    const SourceHealth health = source.health();
    std::cout << json{{"ok", false},
                      {"stage", "start"},
                      {"frames", 0},
                      {"state", std::string(sentinel::media::to_string(health.state))},
                      {"reconnects", health.reconnects},
                      {"last_error", health.last_error}}
                     .dump()
              << "\n";
    return 1;
  }

  const auto deadline =
      std::chrono::steady_clock::now() + std::chrono::milliseconds(args.timeout_ms);
  int frames = 0;
  bool auth_failed = false;
  Frame frame;
  while (std::chrono::steady_clock::now() < deadline) {
    if (source.read(frame, 100)) {
      ++frames;
      if (!args.expect_auth_fail && frames >= args.frames) {
        break;
      }
    }
    if (source.health().state == SourceState::failed_auth) {
      auth_failed = true;
      break;
    }
  }

  const SourceHealth health = source.health();
  source.stop();
  const bool ok = args.expect_auth_fail ? auth_failed : (frames >= args.frames);
  std::cout << json{{"ok", ok},
                    {"frames", frames},
                    {"state", std::string(sentinel::media::to_string(health.state))},
                    {"reconnects", health.reconnects},
                    {"decode_errors", health.decode_errors},
                    {"last_error", health.last_error}}
                   .dump()
            << "\n";
  return ok ? 0 : 1;
}
