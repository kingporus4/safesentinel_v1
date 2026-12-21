#include "evidence/ffmpeg_clip_encoder.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdint>
#include <memory>
#include <string>
#include <system_error>
#include <utility>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/avutil.h>
#include <libavutil/error.h>
#include <libavutil/frame.h>
#include <libavutil/opt.h>
#include <libavutil/pixfmt.h>
#include <libswscale/swscale.h>
}

#include <opencv2/core/mat.hpp>

#include "evidence/atomic_file.hpp"
#include "evidence/overlay.hpp"

namespace sentinel::evidence {
namespace {

using core::ErrorCode;
using core::Status;

constexpr std::array<ClipCodecCandidate, 3> kCandidates{{
    {ClipCodec::openh264, "libopenh264", "mp4", ".mp4", 0},
    {ClipCodec::mpeg4, "mpeg4", "mp4", ".mp4", 3},
    {ClipCodec::mjpeg, "mjpeg", "avi", ".avi", 2},
}};

struct CodecContextDeleter {
  void operator()(AVCodecContext* context) const noexcept { avcodec_free_context(&context); }
};
struct FormatContextDeleter {
  void operator()(AVFormatContext* context) const noexcept { avformat_free_context(context); }
};
struct FrameDeleter {
  void operator()(AVFrame* frame) const noexcept { av_frame_free(&frame); }
};
struct PacketDeleter {
  void operator()(AVPacket* packet) const noexcept { av_packet_free(&packet); }
};
struct SwsContextDeleter {
  void operator()(SwsContext* context) const noexcept { sws_freeContext(context); }
};

using CodecContextPtr = std::unique_ptr<AVCodecContext, CodecContextDeleter>;
using FormatContextPtr = std::unique_ptr<AVFormatContext, FormatContextDeleter>;
using FramePtr = std::unique_ptr<AVFrame, FrameDeleter>;
using PacketPtr = std::unique_ptr<AVPacket, PacketDeleter>;
using SwsContextPtr = std::unique_ptr<SwsContext, SwsContextDeleter>;

// Closes format->pb on every exit path (avformat_free_context does not).
struct OutputCloser {
  explicit OutputCloser(AVFormatContext* fmt) : format(fmt) {}
  ~OutputCloser() {
    if (format != nullptr && format->pb != nullptr) {
      avio_closep(&format->pb);
    }
  }
  OutputCloser(const OutputCloser&) = delete;
  OutputCloser& operator=(const OutputCloser&) = delete;

  AVFormatContext* format = nullptr;
};

std::string av_error_string(int code) {
  std::array<char, AV_ERROR_MAX_STRING_SIZE> buffer{};
  av_strerror(code, buffer.data(), buffer.size());
  return std::string(buffer.data());
}

Status av_status(ErrorCode error_code, const std::string& what, int ffmpeg_code) {
  return Status::error(error_code, what + ": " + av_error_string(ffmpeg_code), "evidence");
}

AVPixelFormat encoder_pixel_format(ClipCodec codec) {
  // MJPEG expects full-range JPEG YUV; H.264/MPEG-4 use limited-range 4:2:0.
  return codec == ClipCodec::mjpeg ? AV_PIX_FMT_YUVJ420P : AV_PIX_FMT_YUV420P;
}

void configure_encoder(AVCodecContext* context, const ClipCodecCandidate& candidate, int width,
                       int height, int fps, bool global_header) {
  context->width = width;
  context->height = height;
  context->pix_fmt = encoder_pixel_format(candidate.codec);
  context->time_base = AVRational{1, fps};
  context->framerate = AVRational{fps, 1};
  context->gop_size = std::clamp(fps * 2, 1, 300);
  context->max_b_frames = 0;
  context->thread_count = 1;
  if (global_header) {
    context->flags |= AV_CODEC_FLAG_GLOBAL_HEADER;
  }
  if (candidate.codec == ClipCodec::openh264) {
    const std::int64_t pixel_rate = static_cast<std::int64_t>(width) * height * fps;
    context->bit_rate = std::clamp<std::int64_t>(pixel_rate / 8, 400000, 4000000);
  } else {
    context->flags |= AV_CODEC_FLAG_QSCALE;
    context->global_quality = FF_QP2LAMBDA * candidate.qscale;
  }
}

Status drain_encoder(AVCodecContext* context, AVFormatContext* format, int stream_index,
                     AVPacket* packet) {
  for (;;) {
    const int received = avcodec_receive_packet(context, packet);
    if (received == AVERROR(EAGAIN) || received == AVERROR_EOF) {
      return Status::success();
    }
    if (received < 0) {
      return av_status(ErrorCode::internal_error, "clip encoder failed to produce a packet",
                       received);
    }
    AVStream* stream = format->streams[stream_index];
    av_packet_rescale_ts(packet, context->time_base, stream->time_base);
    packet->stream_index = stream_index;
    const int written = av_write_frame(format, packet);
    av_packet_unref(packet);
    if (written < 0) {
      return av_status(ErrorCode::io_error, "cannot write clip packet", written);
    }
  }
}

std::filesystem::path normalize_output_path(const std::filesystem::path& path,
                                            std::string_view extension) {
  std::string current = path.extension().string();
  std::transform(current.begin(), current.end(), current.begin(), [](unsigned char ch) {
    return static_cast<char>(std::tolower(ch));
  });
  if (current == extension) {
    return path;
  }
  std::filesystem::path normalized = path;
  normalized.replace_extension(std::string(extension));
  return normalized;
}

Status encode_clip(const ClipCodecCandidate& candidate, const ClipEncodeRequest& request,
                   const std::filesystem::path& temp_path) {
  const cv::Mat first = decode_jpeg(std::string_view(request.frames.front().jpeg));
  if (first.empty()) {
    return Status::error(ErrorCode::validation_error, "clip frame 0 is not a decodable JPEG",
                         "evidence");
  }
  const int source_width = first.cols;
  const int source_height = first.rows;
  // H.264 4:2:0 and MPEG-4 encoders require even dimensions.
  const int width = source_width - (source_width % 2);
  const int height = source_height - (source_height % 2);
  if (width < 2 || height < 2) {
    return Status::error(ErrorCode::invalid_argument, "clip frames must be at least 2x2 pixels",
                         "evidence");
  }

  const std::string container(candidate.container);
  AVFormatContext* raw_format = nullptr;
  int result = avformat_alloc_output_context2(&raw_format, nullptr, container.c_str(),
                                              temp_path.string().c_str());
  if (result < 0 || raw_format == nullptr) {
    return av_status(ErrorCode::io_error,
                     "cannot create clip output context '" + container + "'", result);
  }
  FormatContextPtr format(raw_format);
  OutputCloser closer{format.get()};

  const std::string encoder_name(candidate.encoder_name);
  const AVCodec* encoder = avcodec_find_encoder_by_name(encoder_name.c_str());
  if (encoder == nullptr) {
    return Status::error(ErrorCode::not_implemented,
                         "clip encoder '" + encoder_name + "' is not available", "evidence");
  }
  CodecContextPtr codec(avcodec_alloc_context3(encoder));
  if (!codec) {
    return Status::error(ErrorCode::resource_exhausted,
                         "cannot allocate encoder context for '" + encoder_name + "'", "evidence");
  }
  const bool global_header = (format->oformat->flags & AVFMT_GLOBALHEADER) != 0;
  configure_encoder(codec.get(), candidate, width, height, request.fps, global_header);
  result = avcodec_open2(codec.get(), encoder, nullptr);
  if (result < 0) {
    return av_status(ErrorCode::internal_error,
                     "cannot open clip encoder '" + encoder_name + "'", result);
  }

  AVStream* stream = avformat_new_stream(format.get(), nullptr);
  if (stream == nullptr) {
    return Status::error(ErrorCode::resource_exhausted, "cannot create clip output stream",
                         "evidence");
  }
  result = avcodec_parameters_from_context(stream->codecpar, codec.get());
  if (result < 0) {
    return av_status(ErrorCode::internal_error, "cannot copy clip stream parameters", result);
  }
  stream->time_base = codec->time_base;
  stream->avg_frame_rate = AVRational{request.fps, 1};
  stream->r_frame_rate = AVRational{request.fps, 1};

  if (candidate.container == "mp4") {
    result = av_opt_set(format->priv_data, "movflags", "+faststart", 0);
    if (result < 0) {
      return av_status(ErrorCode::internal_error, "cannot enable MP4 faststart", result);
    }
  }

  const std::string temp_string = temp_path.string();
  result = avio_open(&format->pb, temp_string.c_str(), AVIO_FLAG_WRITE);
  if (result < 0) {
    return av_status(ErrorCode::io_error, "cannot open clip temp file '" + temp_string + "'",
                     result);
  }
  result = avformat_write_header(format.get(), nullptr);
  if (result < 0) {
    return av_status(ErrorCode::io_error, "cannot write clip container header", result);
  }

  FramePtr frame(av_frame_alloc());
  PacketPtr packet(av_packet_alloc());
  if (!frame || !packet) {
    return Status::error(ErrorCode::resource_exhausted, "cannot allocate clip encode buffers",
                         "evidence");
  }
  const AVPixelFormat pixel_format = encoder_pixel_format(candidate.codec);
  frame->format = pixel_format;
  frame->width = width;
  frame->height = height;
  result = av_frame_get_buffer(frame.get(), 0);
  if (result < 0) {
    return av_status(ErrorCode::resource_exhausted, "cannot allocate clip frame buffer", result);
  }

  SwsContextPtr scaler(sws_getContext(source_width, source_height, AV_PIX_FMT_BGR24, width, height,
                                      pixel_format, SWS_BILINEAR, nullptr, nullptr, nullptr));
  if (!scaler) {
    return Status::error(ErrorCode::internal_error, "cannot create clip color converter",
                         "evidence");
  }

  for (std::size_t index = 0; index < request.frames.size(); ++index) {
    const cv::Mat bgr =
        index == 0 ? first : decode_jpeg(std::string_view(request.frames[index].jpeg));
    if (bgr.empty()) {
      return Status::error(ErrorCode::validation_error,
                           "clip frame " + std::to_string(index) + " is not a decodable JPEG",
                           "evidence");
    }
    if (bgr.cols != source_width || bgr.rows != source_height) {
      return Status::error(ErrorCode::validation_error,
                           "clip frame " + std::to_string(index) + " has a different size",
                           "evidence");
    }
    result = av_frame_make_writable(frame.get());
    if (result < 0) {
      return av_status(ErrorCode::internal_error, "clip frame is not writable", result);
    }
    const std::uint8_t* source_slices[4] = {bgr.data, nullptr, nullptr, nullptr};
    const int source_stride[4] = {static_cast<int>(bgr.step[0]), 0, 0, 0};
    const int scaled = sws_scale(scaler.get(), source_slices, source_stride, 0, source_height,
                                 frame->data, frame->linesize);
    if (scaled != height) {
      return Status::error(ErrorCode::internal_error,
                           "clip color conversion produced height " + std::to_string(scaled),
                           "evidence");
    }
    frame->pts = static_cast<std::int64_t>(index);
    frame->quality = (codec->flags & AV_CODEC_FLAG_QSCALE) != 0 ? codec->global_quality : 0;
    result = avcodec_send_frame(codec.get(), frame.get());
    if (result < 0) {
      return av_status(ErrorCode::internal_error,
                       "clip encoder rejected frame " + std::to_string(index), result);
    }
    const Status drained = drain_encoder(codec.get(), format.get(), stream->index, packet.get());
    if (!drained) {
      return drained;
    }
  }

  result = avcodec_send_frame(codec.get(), nullptr);
  if (result < 0 && result != AVERROR_EOF) {
    return av_status(ErrorCode::internal_error, "cannot flush clip encoder", result);
  }
  const Status drained = drain_encoder(codec.get(), format.get(), stream->index, packet.get());
  if (!drained) {
    return drained;
  }

  result = av_write_trailer(format.get());
  if (result < 0) {
    return av_status(ErrorCode::io_error, "cannot finalize clip container", result);
  }
  result = avio_closep(&format->pb);
  if (result < 0) {
    return av_status(ErrorCode::io_error, "cannot close clip temp file", result);
  }
  return Status::success();
}

}  // namespace

std::span<const ClipCodecCandidate> clip_codec_candidates() noexcept {
  return {kCandidates.data(), kCandidates.size()};
}

const ClipCodecCandidate& clip_codec_candidate(ClipCodec codec) noexcept {
  switch (codec) {
    case ClipCodec::openh264:
      return kCandidates[0];
    case ClipCodec::mpeg4:
      return kCandidates[1];
    case ClipCodec::mjpeg:
      return kCandidates[2];
  }
  return kCandidates[2];
}

bool clip_encoder_available(ClipCodec codec) {
  const ClipCodecCandidate& candidate = clip_codec_candidate(codec);
  const std::string container(candidate.container);
  const AVOutputFormat* output_format = av_guess_format(container.c_str(), nullptr, nullptr);
  if (output_format == nullptr) {
    return false;
  }
  const std::string encoder_name(candidate.encoder_name);
  const AVCodec* encoder = avcodec_find_encoder_by_name(encoder_name.c_str());
  if (encoder == nullptr) {
    return false;
  }
  CodecContextPtr context(avcodec_alloc_context3(encoder));
  if (!context) {
    return false;
  }
  configure_encoder(context.get(), candidate, 160, 120, 5,
                    (output_format->flags & AVFMT_GLOBALHEADER) != 0);
  return avcodec_open2(context.get(), encoder, nullptr) == 0;
}

FfmpegClipEncoder::FfmpegClipEncoder(ClipCodec codec) : codec_(codec) {}

std::string_view FfmpegClipEncoder::codec_name() const noexcept {
  return clip_codec_candidate(codec_).encoder_name;
}

std::string_view FfmpegClipEncoder::container() const noexcept {
  return clip_codec_candidate(codec_).container;
}

std::string_view FfmpegClipEncoder::extension() const noexcept {
  return clip_codec_candidate(codec_).extension;
}

core::Result<std::filesystem::path> FfmpegClipEncoder::encode(
    const ClipEncodeRequest& request) {
  if (request.frames.empty()) {
    return core::Result<std::filesystem::path>::failure(
        ErrorCode::invalid_argument, "clip request contains no frames", "evidence");
  }
  if (request.fps <= 0 || request.fps > 120) {
    return core::Result<std::filesystem::path>::failure(
        ErrorCode::invalid_argument, "clip fps must be between 1 and 120", "evidence");
  }
  if (request.output_path.empty()) {
    return core::Result<std::filesystem::path>::failure(
        ErrorCode::invalid_argument, "clip output path is empty", "evidence");
  }

  const ClipCodecCandidate& candidate = clip_codec_candidate(codec_);
  const std::filesystem::path final_path =
      normalize_output_path(request.output_path, candidate.extension);
  const Status parent = ensure_parent_directory(final_path);
  if (!parent) {
    return parent.error();
  }
  std::filesystem::path temp_path = final_path;
  temp_path += ".tmp";
  {
    std::error_code ignored;
    std::filesystem::remove(temp_path, ignored);
  }

  const Status encoded = encode_clip(candidate, request, temp_path);
  if (!encoded) {
    std::error_code ignored;
    std::filesystem::remove(temp_path, ignored);
    return encoded.error();
  }
  const Status replaced = atomic_replace_file(temp_path, final_path);
  if (!replaced) {
    std::error_code ignored;
    std::filesystem::remove(temp_path, ignored);
    return replaced.error();
  }
  return final_path;
}

std::vector<std::unique_ptr<ClipEncoder>> create_available_clip_encoders() {
  std::vector<std::unique_ptr<ClipEncoder>> encoders;
  for (const ClipCodecCandidate& candidate : clip_codec_candidates()) {
    if (clip_encoder_available(candidate.codec)) {
      encoders.push_back(std::make_unique<FfmpegClipEncoder>(candidate.codec));
    }
  }
  return encoders;
}

std::unique_ptr<ClipEncoder> create_best_clip_encoder() {
  for (const ClipCodecCandidate& candidate : clip_codec_candidates()) {
    if (clip_encoder_available(candidate.codec)) {
      return std::make_unique<FfmpegClipEncoder>(candidate.codec);
    }
  }
  return nullptr;
}

}  // namespace sentinel::evidence
