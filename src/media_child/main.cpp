// sentinel-media-child: isolated FFmpeg decode child (ADR-001).
//
// Owns the RTSP connection and all bitstream parsing/decoding, and streams
// decoded BGR24 frames to stdout using the wire protocol in
// src/media/wire_format.hpp. Diagnostics go to stderr as `SMEDIA event=...`
// lines (plus FFmpeg's own log output, which the supervisor classifies).
//
// The process exits when the parent closes its stdin, its frame budget is
// reached, the input ends, or a fatal error occurs.

#include <algorithm>
#include <array>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <fcntl.h>
#include <io.h>
#include <windows.h>
#else
#include <poll.h>
#include <unistd.h>
#endif

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/avutil.h>
#include <libavutil/error.h>
#include <libavutil/log.h>
#include <libavutil/mathematics.h>
#include <libavutil/pixfmt.h>
#include <libswscale/swscale.h>
}

#include "media/wire_format.hpp"

namespace {

namespace wire = sentinel::media::wire;

struct ChildOptions {
  std::string input;
  bool test_pattern = false;
  std::uint32_t width = 0;
  std::uint32_t height = 0;
  std::string rtsp_transport = "tcp";
  int timeout_ms = 8000;
  double fps = 10.0;
  std::uint64_t max_frames = 0;
  bool pace_realtime = false;
  bool loop = false;
};

std::int64_t mono_ms() {
  return std::chrono::duration_cast<std::chrono::milliseconds>(
             std::chrono::steady_clock::now().time_since_epoch())
      .count();
}

void set_binary_stdio() {
#ifdef _WIN32
  (void)_setmode(_fileno(stdout), _O_BINARY);
  (void)_setmode(_fileno(stderr), _O_BINARY);
  (void)_setmode(_fileno(stdin), _O_BINARY);
#endif
}

void emit_event(std::string_view kind, std::string_view message) {
  std::string line = "SMEDIA event=";
  line += kind;
  line += " message=";
  for (char c : message) {
    if (c == '\r' || c == '\n' || c == '\t') {
      line += ' ';
    } else {
      line += c;
    }
  }
  line += '\n';
  std::fwrite(line.data(), 1, line.size(), stderr);
  std::fflush(stderr);
}

bool write_all(const void* data, std::size_t size) {
  const auto* bytes = static_cast<const std::uint8_t*>(data);
  std::size_t offset = 0;
  while (offset < size) {
#ifdef _WIN32
    const unsigned int chunk =
        static_cast<unsigned int>(std::min<std::size_t>(size - offset, 1u << 20));
    const int written = ::_write(1, bytes + offset, chunk);
#else
    const ssize_t written = ::write(STDOUT_FILENO, bytes + offset, size - offset);
#endif
    if (written < 0) {
      if (errno == EINTR) {
        continue;
      }
      return false;
    }
    if (written == 0) {
      return false;
    }
    offset += static_cast<std::size_t>(written);
  }
  return true;
}

bool write_frame(const wire::FrameHeader& header, const std::uint8_t* payload,
                 std::size_t payload_size) {
  const auto encoded = wire::encode_header(header);
  if (!write_all(encoded.data(), encoded.size())) {
    return false;
  }
  return write_all(payload, payload_size);
}

// True once the parent has closed the child's stdin pipe (normal stop signal).
bool stdin_closed() {
#ifdef _WIN32
  HANDLE input = GetStdHandle(STD_INPUT_HANDLE);
  if (input == nullptr || input == INVALID_HANDLE_VALUE) {
    return false;
  }
  DWORD available = 0;
  if (PeekNamedPipe(input, nullptr, 0, nullptr, &available, nullptr) != FALSE) {
    if (available > 0) {
      std::uint8_t scratch[64];
      DWORD got = 0;
      (void)ReadFile(input, scratch, sizeof(scratch), &got, nullptr);
    }
    return false;
  }
  return GetLastError() == ERROR_BROKEN_PIPE;
#else
  if (::isatty(STDIN_FILENO) != 0) {
    return false;
  }
  pollfd descriptor{};
  descriptor.fd = STDIN_FILENO;
  descriptor.events = POLLIN;
  const int ready = ::poll(&descriptor, 1, 0);
  if (ready <= 0) {
    return false;
  }
  if ((descriptor.revents & (POLLHUP | POLLERR)) != 0) {
    return true;
  }
  if ((descriptor.revents & POLLIN) != 0) {
    char scratch[64];
    const ssize_t got = ::read(STDIN_FILENO, scratch, sizeof(scratch));
    if (got == 0) {
      return true;
    }
  }
  return false;
#endif
}

bool sleep_until_stdin_closed_or(std::int64_t due_mono_ms) {
  for (;;) {
    if (stdin_closed()) {
      return false;
    }
    const std::int64_t now = mono_ms();
    if (now >= due_mono_ms) {
      return true;
    }
    const std::int64_t wait = std::min<std::int64_t>(50, due_mono_ms - now);
    std::this_thread::sleep_for(std::chrono::milliseconds(wait));
  }
}

bool parse_u64(const std::string& text, std::uint64_t& out) {
  if (text.empty()) {
    return false;
  }
  errno = 0;
  char* end = nullptr;
  const unsigned long long value = std::strtoull(text.c_str(), &end, 10);
  if (errno != 0 || end == nullptr || *end != '\0' || text[0] == '-') {
    return false;
  }
  out = static_cast<std::uint64_t>(value);
  return true;
}

bool parse_double(const std::string& text, double& out) {
  if (text.empty()) {
    return false;
  }
  errno = 0;
  char* end = nullptr;
  const double value = std::strtod(text.c_str(), &end);
  if (errno != 0 || end == nullptr || *end != '\0' || !std::isfinite(value)) {
    return false;
  }
  out = value;
  return true;
}

bool parse_options(int argc, char** argv, ChildOptions& options, std::string& error) {
  for (int i = 1; i < argc; ++i) {
    const std::string_view arg = argv[i];
    const auto next_value = [&](std::string& out) -> bool {
      if (i + 1 >= argc) {
        error = "missing value for " + std::string(arg);
        return false;
      }
      out = argv[++i];
      return true;
    };
    if (arg == "--input") {
      if (!next_value(options.input)) {
        return false;
      }
    } else if (arg == "--test-pattern") {
      options.test_pattern = true;
    } else if (arg == "--width" || arg == "--height") {
      std::string value;
      if (!next_value(value)) {
        return false;
      }
      std::uint64_t parsed = 0;
      if (!parse_u64(value, parsed) || parsed == 0 || parsed > wire::kMaxDimension) {
        error = "invalid dimension for " + std::string(arg);
        return false;
      }
      if (arg == "--width") {
        options.width = static_cast<std::uint32_t>(parsed);
      } else {
        options.height = static_cast<std::uint32_t>(parsed);
      }
    } else if (arg == "--rtsp-transport") {
      if (!next_value(options.rtsp_transport)) {
        return false;
      }
      if (options.rtsp_transport != "tcp" && options.rtsp_transport != "udp") {
        error = "--rtsp-transport must be tcp or udp";
        return false;
      }
    } else if (arg == "--timeout-ms") {
      std::string value;
      if (!next_value(value)) {
        return false;
      }
      std::uint64_t parsed = 0;
      if (!parse_u64(value, parsed) || parsed == 0 || parsed > 3600000) {
        error = "invalid --timeout-ms";
        return false;
      }
      options.timeout_ms = static_cast<int>(parsed);
    } else if (arg == "--fps") {
      std::string value;
      if (!next_value(value)) {
        return false;
      }
      if (!parse_double(value, options.fps) || options.fps <= 0.0 || options.fps > 120.0) {
        error = "--fps must be in (0, 120]";
        return false;
      }
    } else if (arg == "--max-frames") {
      std::string value;
      if (!next_value(value)) {
        return false;
      }
      if (!parse_u64(value, options.max_frames)) {
        error = "invalid --max-frames";
        return false;
      }
    } else if (arg == "--pace-realtime") {
      options.pace_realtime = true;
    } else if (arg == "--loop") {
      options.loop = true;
    } else {
      error = "unknown argument '" + std::string(arg) + "'";
      return false;
    }
  }
  if (options.width == 0 || options.height == 0) {
    error = "--width and --height are required";
    return false;
  }
  if (!options.test_pattern && options.input.empty()) {
    error = "--input is required unless --test-pattern is set";
    return false;
  }
  return true;
}

int run_test_pattern(const ChildOptions& options) {
  const std::uint32_t width = options.width;
  const std::uint32_t height = options.height;
  const std::size_t row_bytes = static_cast<std::size_t>(width) * 3;
  const std::size_t payload_size = row_bytes * height;
  std::vector<std::uint8_t> payload(payload_size);
  const std::int64_t start_mono_ms = mono_ms();
  const std::uint32_t box = std::max<std::uint32_t>(8, std::min(width, height) / 6);
  const std::uint32_t travel = std::max<std::uint32_t>(1, width - box);
  const std::uint32_t box_y = (height - box) / 2;

  emit_event("info", "synthetic test pattern source ready");
  std::uint64_t seq = 0;
  for (;;) {
    if (options.max_frames != 0 && seq >= options.max_frames) {
      return 0;
    }
    const std::int64_t pts_ms =
        static_cast<std::int64_t>(std::llround(static_cast<double>(seq) * 1000.0 / options.fps));
    if (options.pace_realtime) {
      if (!sleep_until_stdin_closed_or(start_mono_ms + pts_ms)) {
        return 0;
      }
    } else if (stdin_closed()) {
      return 0;
    }

    // Dark background (BGR 28, 24, 20) with an orange marker moving right.
    for (std::size_t i = 0; i < payload_size; i += 3) {
      payload[i] = 28;
      payload[i + 1] = 24;
      payload[i + 2] = 20;
    }
    const std::uint32_t box_x =
        static_cast<std::uint32_t>(seq % (static_cast<std::uint64_t>(travel) + 1));
    for (std::uint32_t row = box_y; row < box_y + box && row < height; ++row) {
      std::uint8_t* pixel = payload.data() + static_cast<std::size_t>(row) * row_bytes +
                            static_cast<std::size_t>(box_x) * 3;
      for (std::uint32_t col = 0; col < box && box_x + col < width; ++col) {
        pixel[0] = 60;
        pixel[1] = 200;
        pixel[2] = 250;
        pixel += 3;
      }
    }

    wire::FrameHeader header;
    header.seq = seq;
    header.pts_ms = pts_ms;
    header.capture_mono_ms = mono_ms();
    header.width = width;
    header.height = height;
    header.payload_bytes = static_cast<std::uint32_t>(payload_size);
    if (!write_frame(header, payload.data(), payload.size())) {
      return 0;
    }
    ++seq;
  }
}

std::string av_error_text(int code) {
  std::array<char, AV_ERROR_MAX_STRING_SIZE> buffer{};
  buffer.fill('\0');
  (void)av_strerror(code, buffer.data(), buffer.size());
  return std::string(buffer.data());
}

struct InterruptState {
  std::atomic<std::int64_t> deadline_mono_ms{0};
};

int interrupt_callback(void* opaque) {
  auto* state = static_cast<InterruptState*>(opaque);
  const std::int64_t deadline = state->deadline_mono_ms.load(std::memory_order_relaxed);
  return (deadline > 0 && mono_ms() >= deadline) ? 1 : 0;
}

class Pacer {
 public:
  explicit Pacer(bool enabled) : enabled_(enabled) {}

  void wait_for(std::int64_t pts_ms) {
    if (!enabled_ || pts_ms == wire::kUnknownPtsMs) {
      return;
    }
    const std::int64_t now = mono_ms();
    if (!has_last_) {
      has_last_ = true;
      due_mono_ms_ = now;
    } else {
      std::int64_t delta = pts_ms - last_pts_ms_;
      if (delta < 0 || delta > 60000) {
        delta = 0;
      }
      due_mono_ms_ += delta;
      if (due_mono_ms_ > now) {
        std::this_thread::sleep_for(std::chrono::milliseconds(due_mono_ms_ - now));
      } else {
        due_mono_ms_ = now;
      }
    }
    last_pts_ms_ = pts_ms;
  }

 private:
  bool enabled_ = false;
  bool has_last_ = false;
  std::int64_t last_pts_ms_ = 0;
  std::int64_t due_mono_ms_ = 0;
};

int run_ffmpeg_decode(const ChildOptions& options) {
  av_log_set_level(AV_LOG_WARNING);
  avformat_network_init();

  InterruptState interrupt;
  AVFormatContext* format = avformat_alloc_context();
  if (format == nullptr) {
    emit_event("fatal", "out of memory allocating format context");
    avformat_network_deinit();
    return 2;
  }
  format->interrupt_callback.callback = &interrupt_callback;
  format->interrupt_callback.opaque = &interrupt;

  const bool is_rtsp = options.input.rfind("rtsp://", 0) == 0 ||
                       options.input.rfind("rtsps://", 0) == 0;
  AVDictionary* open_options = nullptr;
  if (is_rtsp) {
    av_dict_set(&open_options, "rtsp_transport", options.rtsp_transport.c_str(), 0);
    const std::string timeout_us =
        std::to_string(static_cast<long long>(options.timeout_ms) * 1000LL);
    av_dict_set(&open_options, "timeout", timeout_us.c_str(), 0);
  }

  interrupt.deadline_mono_ms.store(mono_ms() + options.timeout_ms);
  int result = avformat_open_input(&format, options.input.c_str(), nullptr, &open_options);
  av_dict_free(&open_options);
  if (result < 0) {
    emit_event("fatal", "cannot open input: " + av_error_text(result));
    if (format != nullptr) {
      avformat_free_context(format);
    }
    avformat_network_deinit();
    return 2;
  }
  interrupt.deadline_mono_ms.store(mono_ms() + options.timeout_ms);
  result = avformat_find_stream_info(format, nullptr);
  interrupt.deadline_mono_ms.store(0);
  if (result < 0) {
    emit_event("fatal", "cannot read stream info: " + av_error_text(result));
    avformat_close_input(&format);
    avformat_network_deinit();
    return 2;
  }

  const int video_index = av_find_best_stream(format, AVMEDIA_TYPE_VIDEO, -1, -1, nullptr, 0);
  if (video_index < 0) {
    emit_event("fatal", "input has no decodable video stream");
    avformat_close_input(&format);
    avformat_network_deinit();
    return 2;
  }
  AVStream* stream = format->streams[video_index];
  const AVCodec* decoder = avcodec_find_decoder(stream->codecpar->codec_id);
  if (decoder == nullptr) {
    emit_event("fatal", "no decoder available for input codec");
    avformat_close_input(&format);
    avformat_network_deinit();
    return 2;
  }
  AVCodecContext* codec = avcodec_alloc_context3(decoder);
  if (codec == nullptr) {
    emit_event("fatal", "out of memory allocating decoder context");
    avformat_close_input(&format);
    avformat_network_deinit();
    return 2;
  }
  if (avcodec_parameters_to_context(codec, stream->codecpar) < 0) {
    emit_event("fatal", "cannot copy codec parameters");
    avcodec_free_context(&codec);
    avformat_close_input(&format);
    avformat_network_deinit();
    return 2;
  }
  codec->pkt_timebase = stream->time_base;
  if (avcodec_open2(codec, decoder, nullptr) < 0) {
    emit_event("fatal", "cannot open video decoder");
    avcodec_free_context(&codec);
    avformat_close_input(&format);
    avformat_network_deinit();
    return 2;
  }

  AVPacket* packet = av_packet_alloc();
  AVFrame* frame = av_frame_alloc();
  if (packet == nullptr || frame == nullptr) {
    emit_event("fatal", "out of memory allocating decode buffers");
    av_packet_free(&packet);
    av_frame_free(&frame);
    avcodec_free_context(&codec);
    avformat_close_input(&format);
    avformat_network_deinit();
    return 2;
  }

  emit_event("connected", "stream open");

  const AVRational time_base = stream->time_base;
  const bool loopable = options.loop && !is_rtsp;
  const std::size_t target_size =
      static_cast<std::size_t>(options.width) * options.height * 3;
  std::vector<std::uint8_t> target(target_size);
  std::vector<std::uint8_t> scaled;

  SwsContext* scaler = nullptr;
  int scaler_src_w = 0;
  int scaler_src_h = 0;
  int scaler_src_format = AV_PIX_FMT_NONE;
  int scaler_dst_w = 0;
  int scaler_dst_h = 0;
  int pad_x = 0;
  int pad_y = 0;

  const auto ensure_scaler = [&](const AVFrame* input) -> bool {
    if (scaler != nullptr && input->width == scaler_src_w && input->height == scaler_src_h &&
        input->format == scaler_src_format) {
      return true;
    }
    if (input->width <= 0 || input->height <= 0) {
      return false;
    }
    const double scale = std::min(static_cast<double>(options.width) / input->width,
                                  static_cast<double>(options.height) / input->height);
    const int dst_w = std::clamp(static_cast<int>(std::lround(input->width * scale)), 1,
                                 static_cast<int>(options.width));
    const int dst_h = std::clamp(static_cast<int>(std::lround(input->height * scale)), 1,
                                 static_cast<int>(options.height));
    SwsContext* next = sws_getContext(input->width, input->height,
                                      static_cast<AVPixelFormat>(input->format), dst_w, dst_h,
                                      AV_PIX_FMT_BGR24, SWS_BILINEAR, nullptr, nullptr, nullptr);
    if (next == nullptr) {
      return false;
    }
    if (scaler != nullptr) {
      sws_freeContext(scaler);
    }
    scaler = next;
    scaler_src_w = input->width;
    scaler_src_h = input->height;
    scaler_src_format = input->format;
    scaler_dst_w = dst_w;
    scaler_dst_h = dst_h;
    pad_x = (static_cast<int>(options.width) - dst_w) / 2;
    pad_y = (static_cast<int>(options.height) - dst_h) / 2;
    scaled.resize(static_cast<std::size_t>(dst_w) * dst_h * 3);
    return true;
  };

  Pacer pacer(options.pace_realtime);
  std::uint64_t seq = 0;

  // Returns false when stdout is closed (parent gone).
  const auto process_frame = [&](AVFrame* decoded) -> bool {
    if (!ensure_scaler(decoded)) {
      emit_event("decode_error", "cannot create color converter for decoded frame");
      return true;
    }
    std::uint8_t* destination[4] = {scaled.data(), nullptr, nullptr, nullptr};
    const int destination_linesize[4] = {scaler_dst_w * 3, 0, 0, 0};
    sws_scale(scaler, decoded->data, decoded->linesize, 0, decoded->height, destination,
              destination_linesize);
    if (pad_x != 0 || pad_y != 0) {
      std::fill(target.begin(), target.end(), static_cast<std::uint8_t>(0));
    }
    const std::size_t scaled_row_bytes = static_cast<std::size_t>(scaler_dst_w) * 3;
    for (int row = 0; row < scaler_dst_h; ++row) {
      std::uint8_t* row_start =
          target.data() + static_cast<std::size_t>(pad_y + row) * options.width * 3 +
          static_cast<std::size_t>(pad_x) * 3;
      std::memcpy(row_start, scaled.data() + static_cast<std::size_t>(row) * scaled_row_bytes,
                  scaled_row_bytes);
    }

    std::int64_t raw_pts = decoded->best_effort_timestamp;
    if (raw_pts == AV_NOPTS_VALUE) {
      raw_pts = decoded->pts;
    }
    std::int64_t pts_ms = wire::kUnknownPtsMs;
    if (raw_pts != AV_NOPTS_VALUE) {
      pts_ms = static_cast<std::int64_t>(
          std::llround(static_cast<double>(raw_pts) * av_q2d(time_base) * 1000.0));
    }
    pacer.wait_for(pts_ms);

    wire::FrameHeader header;
    header.seq = seq;
    header.pts_ms = pts_ms;
    header.capture_mono_ms = mono_ms();
    header.width = options.width;
    header.height = options.height;
    header.payload_bytes = static_cast<std::uint32_t>(target.size());
    if (!write_frame(header, target.data(), target.size())) {
      return false;
    }
    ++seq;
    return true;
  };

  bool failed = false;
  bool stdout_closed = false;
  bool stop_requested = false;
  bool input_complete = false;
  const auto reached_budget = [&] {
    return options.max_frames != 0 && seq >= options.max_frames;
  };

  while (!stdout_closed && !failed && !stop_requested && !reached_budget()) {
    if (stdin_closed()) {
      stop_requested = true;
      break;
    }
    interrupt.deadline_mono_ms.store(mono_ms() + options.timeout_ms);
    const int read_result = av_read_frame(format, packet);
    interrupt.deadline_mono_ms.store(0);
    if (read_result < 0) {
      if (read_result == AVERROR_EOF) {
        if (loopable) {
          if (av_seek_frame(format, video_index, 0, AVSEEK_FLAG_BACKWARD) < 0) {
            emit_event("fatal", "cannot rewind input for looping");
            failed = true;
            break;
          }
          avcodec_flush_buffers(codec);
          pacer = Pacer(options.pace_realtime);
          continue;
        }
        input_complete = true;
        break;
      }
      emit_event("fatal", "input read failed: " + av_error_text(read_result));
      failed = true;
      break;
    }
    if (packet->stream_index != video_index) {
      av_packet_unref(packet);
      continue;
    }
    const int send_result = avcodec_send_packet(codec, packet);
    av_packet_unref(packet);
    if (send_result < 0 && send_result != AVERROR(EAGAIN) && send_result != AVERROR_EOF) {
      emit_event("decode_error", "packet rejected: " + av_error_text(send_result));
      continue;
    }
    for (;;) {
      const int receive_result = avcodec_receive_frame(codec, frame);
      if (receive_result == AVERROR(EAGAIN) || receive_result == AVERROR_EOF) {
        break;
      }
      if (receive_result < 0) {
        emit_event("decode_error", "frame decode failed: " + av_error_text(receive_result));
        break;
      }
      const bool keep_going = process_frame(frame);
      av_frame_unref(frame);
      if (!keep_going) {
        stdout_closed = true;
        break;
      }
      if (reached_budget()) {
        break;
      }
      if (stdin_closed()) {
        stop_requested = true;
        break;
      }
    }
  }

  if (input_complete && !stdout_closed && !failed && !stop_requested && !reached_budget()) {
    (void)avcodec_send_packet(codec, nullptr);
    for (;;) {
      const int receive_result = avcodec_receive_frame(codec, frame);
      if (receive_result < 0) {
        break;
      }
      const bool keep_going = process_frame(frame);
      av_frame_unref(frame);
      if (!keep_going) {
        stdout_closed = true;
        break;
      }
      if (reached_budget()) {
        break;
      }
    }
    emit_event("info", "end of input stream");
  }

  if (scaler != nullptr) {
    sws_freeContext(scaler);
  }
  av_frame_free(&frame);
  av_packet_free(&packet);
  avcodec_free_context(&codec);
  avformat_close_input(&format);
  avformat_network_deinit();
  return failed ? 2 : 0;
}

}  // namespace

int main(int argc, char** argv) {
  set_binary_stdio();
  ChildOptions options;
  std::string error;
  if (!parse_options(argc, argv, options, error)) {
    emit_event("fatal", "invalid arguments: " + error);
    return 2;
  }
  if (options.test_pattern) {
    return run_test_pattern(options);
  }
  return run_ffmpeg_decode(options);
}
