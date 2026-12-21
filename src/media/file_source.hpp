#pragma once

#include <cstdint>
#include <memory>
#include <string>

#include "media/frame_source.hpp"

namespace sentinel::media {

class ProcessFfmpegSource;

// Options for a recorded-file capture source (Phase 1 deterministic local
// source; also the base for the RTSP loop simulation rig).
struct FileSourceOptions {
  std::string path;
  int width = 640;
  int height = 360;
  bool pace_realtime = false;   // decode at stream PTS pace instead of as fast as possible
  bool loop = false;            // rewind at end of file and continue
  std::uint64_t max_frames = 0; // 0 = unlimited
  int stall_timeout_ms = 8000;
  int graceful_stop_ms = 250;
  std::string child_executable; // empty = default_media_child_executable()
};

// File-backed frame source: decodes a recorded video file through the isolated
// media child process (same IFrameSource contract as live RTSP ingest).
// Totals: clean end-of-file maps to SourceState::stopped when `loop` is false.
class FileSource final : public IFrameSource {
 public:
  explicit FileSource(FileSourceOptions options);
  ~FileSource() override;

  bool start() override;
  bool read(Frame& out, int timeout_ms) override;
  void stop() override;
  [[nodiscard]] SourceHealth health() const override;

 private:
  std::unique_ptr<ProcessFfmpegSource> source_;
};

}  // namespace sentinel::media
