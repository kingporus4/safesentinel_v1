#include "media/file_source.hpp"

#include <utility>

#include "media/process_ffmpeg_source.hpp"

namespace sentinel::media {

FileSource::FileSource(FileSourceOptions options) {
  ProcessFfmpegOptions inner;
  inner.input = std::move(options.path);
  inner.rtsp = false;
  inner.width = options.width;
  inner.height = options.height;
  inner.stall_timeout_ms = options.stall_timeout_ms;
  inner.reconnect_backoff_ms = {250, 1000};
  inner.pace_realtime = options.pace_realtime;
  inner.loop = options.loop;
  inner.max_frames = options.max_frames;
  inner.reconnect_on_clean_exit = false;
  inner.graceful_stop_ms = options.graceful_stop_ms;
  inner.child_executable = std::move(options.child_executable);
  source_ = std::make_unique<ProcessFfmpegSource>(std::move(inner));
}

FileSource::~FileSource() = default;

bool FileSource::start() { return source_->start(); }

bool FileSource::read(Frame& out, int timeout_ms) { return source_->read(out, timeout_ms); }

void FileSource::stop() { source_->stop(); }

SourceHealth FileSource::health() const { return source_->health(); }

}  // namespace sentinel::media
