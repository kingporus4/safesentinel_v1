#include "evidence/ffmpeg_clip_encoder.hpp"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <random>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/error.h>
#include <libavutil/frame.h>
#include <libavutil/log.h>
#include <libavutil/pixfmt.h>
}

#include <opencv2/core.hpp>

#include "evidence/overlay.hpp"

namespace {

using sentinel::core::ErrorCode;
using sentinel::evidence::ClipCodec;
using sentinel::evidence::clip_codec_candidate;
using sentinel::evidence::clip_codec_candidates;
using sentinel::evidence::ClipEncodeRequest;
using sentinel::evidence::ClipFrame;
using sentinel::evidence::clip_encoder_available;
using sentinel::evidence::create_available_clip_encoders;
using sentinel::evidence::create_best_clip_encoder;
using sentinel::evidence::decode_jpeg;
using sentinel::evidence::encode_jpeg;
using sentinel::evidence::FfmpegClipEncoder;

class TempDir {
 public:
  explicit TempDir(const std::string& tag) {
    std::random_device device;
    const auto stamp = std::chrono::high_resolution_clock::now().time_since_epoch().count();
    path_ = std::filesystem::temp_directory_path() / ("sentinel_" + tag + "_" +
                                                      std::to_string(stamp) + "_" +
                                                      std::to_string(device()));
    std::filesystem::create_directories(path_);
  }
  ~TempDir() {
    std::error_code ec;
    std::filesystem::remove_all(path_, ec);
  }
  TempDir(const TempDir&) = delete;
  TempDir& operator=(const TempDir&) = delete;

  const std::filesystem::path& path() const { return path_; }

 private:
  std::filesystem::path path_;
};

std::string encode_frame_jpeg(int width, int height, int index) {
  cv::Mat bgr(height, width, CV_8UC3, cv::Scalar(30, 40, 50));
  const int box_x = std::min(width - 24, 4 + index * 5);
  bgr(cv::Rect(box_x, height / 4, 20, height / 2)).setTo(cv::Scalar(20, 200, 20));
  const auto encoded = encode_jpeg(bgr, 85);
  EXPECT_TRUE(encoded.ok);
  return std::string(reinterpret_cast<const char*>(encoded.bytes.data()), encoded.bytes.size());
}

std::vector<ClipFrame> make_clip_frames(int count, int width = 160, int height = 120) {
  std::vector<ClipFrame> frames;
  frames.reserve(static_cast<std::size_t>(count));
  for (int index = 0; index < count; ++index) {
    ClipFrame frame;
    frame.jpeg = encode_frame_jpeg(width, height, index);
    frame.capture_wall_ms = 1767225600000 + static_cast<std::int64_t>(index) * 200;
    frames.push_back(std::move(frame));
  }
  return frames;
}

struct CloseInputDeleter {
  void operator()(AVFormatContext* context) const noexcept { avformat_close_input(&context); }
};
struct CodecDeleter {
  void operator()(AVCodecContext* context) const noexcept { avcodec_free_context(&context); }
};
struct FrameDeleter {
  void operator()(AVFrame* frame) const noexcept { av_frame_free(&frame); }
};
struct PacketDeleter {
  void operator()(AVPacket* packet) const noexcept { av_packet_free(&packet); }
};

struct DecodedClip {
  bool opened = false;
  std::string format_name;
  int stream_count = 0;
  AVCodecID codec_id = AV_CODEC_ID_NONE;
  int width = 0;
  int height = 0;
  int extradata_size = 0;
  int pixel_format = AV_PIX_FMT_NONE;
  int decoded_frames = 0;
  std::string error;
};

std::string ffmpeg_error(int code) {
  std::array<char, AV_ERROR_MAX_STRING_SIZE> buffer{};
  av_strerror(code, buffer.data(), buffer.size());
  return std::string(buffer.data());
}

// Demuxes and fully decodes the clip to prove the container and bitstream are
// valid and playable by libavformat/libavcodec.
DecodedClip inspect_clip(const std::filesystem::path& path) {
  DecodedClip info;
  AVFormatContext* raw_format = nullptr;
  int result = avformat_open_input(&raw_format, path.string().c_str(), nullptr, nullptr);
  if (result < 0) {
    info.error = "avformat_open_input: " + ffmpeg_error(result);
    return info;
  }
  std::unique_ptr<AVFormatContext, CloseInputDeleter> format(raw_format);
  result = avformat_find_stream_info(format.get(), nullptr);
  if (result < 0) {
    info.error = "avformat_find_stream_info: " + ffmpeg_error(result);
    return info;
  }
  info.opened = true;
  info.format_name = format->iformat != nullptr ? format->iformat->name : "";
  info.stream_count = static_cast<int>(format->nb_streams);
  if (format->nb_streams < 1U) {
    info.error = "clip has no streams";
    return info;
  }
  const AVStream* stream = format->streams[0];
  info.codec_id = stream->codecpar->codec_id;
  info.width = stream->codecpar->width;
  info.height = stream->codecpar->height;
  info.extradata_size = stream->codecpar->extradata_size;
  info.pixel_format = static_cast<int>(stream->codecpar->format);

  const AVCodec* decoder = avcodec_find_decoder(stream->codecpar->codec_id);
  if (decoder == nullptr) {
    info.error = "no decoder for clip stream";
    return info;
  }
  std::unique_ptr<AVCodecContext, CodecDeleter> codec(avcodec_alloc_context3(decoder));
  if (!codec) {
    info.error = "avcodec_alloc_context3 failed";
    return info;
  }
  result = avcodec_parameters_to_context(codec.get(), stream->codecpar);
  if (result < 0) {
    info.error = "avcodec_parameters_to_context: " + ffmpeg_error(result);
    return info;
  }
  result = avcodec_open2(codec.get(), decoder, nullptr);
  if (result < 0) {
    info.error = "avcodec_open2: " + ffmpeg_error(result);
    return info;
  }
  std::unique_ptr<AVPacket, PacketDeleter> packet(av_packet_alloc());
  std::unique_ptr<AVFrame, FrameDeleter> frame(av_frame_alloc());
  if (!packet || !frame) {
    info.error = "cannot allocate decode buffers";
    return info;
  }
  while ((result = av_read_frame(format.get(), packet.get())) >= 0) {
    if (packet->stream_index == stream->index) {
      result = avcodec_send_packet(codec.get(), packet.get());
      if (result >= 0) {
        while (avcodec_receive_frame(codec.get(), frame.get()) == 0) {
          ++info.decoded_frames;
        }
      }
    }
    av_packet_unref(packet.get());
  }
  if (avcodec_send_packet(codec.get(), nullptr) >= 0) {
    while (avcodec_receive_frame(codec.get(), frame.get()) == 0) {
      ++info.decoded_frames;
    }
  }
  return info;
}

std::string read_file_prefix(const std::filesystem::path& path, std::size_t length) {
  std::ifstream stream(path, std::ios::binary);
  std::string prefix(length, '\0');
  stream.read(prefix.data(), static_cast<std::streamsize>(length));
  prefix.resize(static_cast<std::size_t>(stream.gcount()));
  return prefix;
}

std::string read_whole_file(const std::filesystem::path& path) {
  std::ifstream stream(path, std::ios::binary);
  return std::string(std::istreambuf_iterator<char>(stream), std::istreambuf_iterator<char>());
}

// Browsers need the moov atom ahead of mdat for progressive playback
// (FFmpeg "movflags=+faststart").
void expect_faststart_mp4(const std::filesystem::path& path) {
  const std::string bytes = read_whole_file(path);
  const std::size_t moov = bytes.find("moov");
  const std::size_t mdat = bytes.find("mdat");
  ASSERT_NE(moov, std::string::npos) << "clip has no moov atom";
  ASSERT_NE(mdat, std::string::npos) << "clip has no mdat atom";
  EXPECT_LT(moov, mdat) << "moov atom must precede mdat for faststart playback";
}

void expect_no_temp_files(const std::filesystem::path& directory) {
  for (const auto& entry : std::filesystem::directory_iterator(directory)) {
    EXPECT_NE(entry.path().extension().string(), ".tmp") << entry.path().string();
  }
}

}  // namespace

TEST(ClipEncoderTest, CandidateChainMatchesAdr002Order) {
  const auto candidates = clip_codec_candidates();
  ASSERT_EQ(candidates.size(), 3U);
  EXPECT_EQ(candidates[0].encoder_name, "libopenh264");
  EXPECT_EQ(candidates[0].container, "mp4");
  EXPECT_EQ(candidates[0].extension, ".mp4");
  EXPECT_EQ(candidates[1].encoder_name, "mpeg4");
  EXPECT_EQ(candidates[1].container, "mp4");
  EXPECT_EQ(candidates[1].extension, ".mp4");
  EXPECT_EQ(candidates[2].encoder_name, "mjpeg");
  EXPECT_EQ(candidates[2].container, "avi");
  EXPECT_EQ(candidates[2].extension, ".avi");

  EXPECT_EQ(clip_codec_candidate(ClipCodec::openh264).encoder_name, "libopenh264");
  EXPECT_EQ(clip_codec_candidate(ClipCodec::mpeg4).encoder_name, "mpeg4");
  EXPECT_EQ(clip_codec_candidate(ClipCodec::mjpeg).encoder_name, "mjpeg");

  const FfmpegClipEncoder encoder(ClipCodec::mpeg4);
  EXPECT_EQ(encoder.codec(), ClipCodec::mpeg4);
  EXPECT_EQ(encoder.codec_name(), "mpeg4");
  EXPECT_EQ(encoder.container(), "mp4");
  EXPECT_EQ(encoder.extension(), ".mp4");
}

TEST(ClipEncoderTest, NativeFallbacksAreAvailableAndOrdered) {
  EXPECT_TRUE(clip_encoder_available(ClipCodec::mpeg4));
  EXPECT_TRUE(clip_encoder_available(ClipCodec::mjpeg));

  const auto chain = create_available_clip_encoders();
  ASSERT_FALSE(chain.empty());
  std::size_t candidate_index = 0;
  for (const auto& encoder : chain) {
    while (candidate_index < clip_codec_candidates().size() &&
           clip_codec_candidates()[candidate_index].encoder_name != encoder->codec_name()) {
      ++candidate_index;
    }
    ASSERT_LT(candidate_index, clip_codec_candidates().size());
  }
  const auto best = create_best_clip_encoder();
  ASSERT_NE(best, nullptr);
  EXPECT_EQ(best->codec_name(), chain.front()->codec_name());
}

TEST(ClipEncoderTest, Mpeg4EncoderProducesPlayableMp4AndReplacesAtomically) {
  if (!clip_encoder_available(ClipCodec::mpeg4)) {
    GTEST_SKIP() << "mpeg4 encoder unavailable in this FFmpeg build";
  }
  const TempDir dir("clip_mpeg4");
  FfmpegClipEncoder encoder(ClipCodec::mpeg4);
  const std::filesystem::path output = dir.path() / "clips" / "event_01.mp4";
  {
    std::filesystem::create_directories(output.parent_path());
    std::ofstream stale(output, std::ios::binary);
    stale << "stale partial clip";
  }
  ClipEncodeRequest request;
  request.output_path = output;
  request.frames = make_clip_frames(12);
  request.fps = 5;

  const auto encoded = encoder.encode(request);
  ASSERT_TRUE(encoded) << encoded.error().describe();
  EXPECT_EQ(*encoded, output);
  ASSERT_TRUE(std::filesystem::exists(output));
  EXPECT_GT(std::filesystem::file_size(output), 500U);
  expect_no_temp_files(output.parent_path());

  const std::string prefix = read_file_prefix(output, 12);
  ASSERT_GE(prefix.size(), 8U);
  EXPECT_EQ(prefix.substr(4, 4), "ftyp");
  expect_faststart_mp4(output);

  const DecodedClip clip = inspect_clip(output);
  ASSERT_TRUE(clip.opened) << clip.error;
  EXPECT_NE(clip.format_name.find("mp4"), std::string::npos) << clip.format_name;
  EXPECT_EQ(clip.stream_count, 1);
  EXPECT_EQ(clip.codec_id, AV_CODEC_ID_MPEG4);
  EXPECT_EQ(clip.width, 160);
  EXPECT_EQ(clip.height, 120);
  EXPECT_EQ(clip.decoded_frames, 12);
}

TEST(ClipEncoderTest, OpenH264EncoderProducesPlayableH264Mp4) {
  if (!clip_encoder_available(ClipCodec::openh264)) {
    GTEST_SKIP() << "libopenh264 encoder unavailable in this FFmpeg build";
  }
  const TempDir dir("clip_h264");
  FfmpegClipEncoder encoder(ClipCodec::openh264);
  EXPECT_EQ(encoder.codec_name(), "libopenh264");
  ClipEncodeRequest request;
  request.output_path = dir.path() / "event_h264.mp4";
  request.frames = make_clip_frames(10);
  request.fps = 5;

  const auto encoded = encoder.encode(request);
  ASSERT_TRUE(encoded) << encoded.error().describe();
  ASSERT_TRUE(std::filesystem::exists(*encoded));
  EXPECT_EQ(encoded->extension().string(), ".mp4");
  expect_no_temp_files(dir.path());

  const std::string prefix = read_file_prefix(*encoded, 12);
  ASSERT_GE(prefix.size(), 8U);
  EXPECT_EQ(prefix.substr(4, 4), "ftyp");
  expect_faststart_mp4(*encoded);

  const DecodedClip clip = inspect_clip(*encoded);
  ASSERT_TRUE(clip.opened) << clip.error;
  EXPECT_EQ(clip.stream_count, 1);
  EXPECT_EQ(clip.codec_id, AV_CODEC_ID_H264);
  EXPECT_EQ(clip.width, 160);
  EXPECT_EQ(clip.height, 120);
  EXPECT_GT(clip.extradata_size, 0);
  EXPECT_EQ(clip.pixel_format, static_cast<int>(AV_PIX_FMT_YUV420P));
  EXPECT_EQ(clip.decoded_frames, 10);
}

TEST(ClipEncoderTest, MjpegEncoderWritesAviAndNormalizesExtension) {
  if (!clip_encoder_available(ClipCodec::mjpeg)) {
    GTEST_SKIP() << "mjpeg encoder unavailable in this FFmpeg build";
  }
  const TempDir dir("clip_mjpeg");
  FfmpegClipEncoder encoder(ClipCodec::mjpeg);
  const std::filesystem::path requested = dir.path() / "event_07.mp4";
  ClipEncodeRequest request;
  request.output_path = requested;
  request.frames = make_clip_frames(8);
  request.fps = 4;

  const auto encoded = encoder.encode(request);
  ASSERT_TRUE(encoded) << encoded.error().describe();
  EXPECT_EQ(encoded->extension().string(), ".avi");
  EXPECT_EQ(encoded->filename().string(), "event_07.avi");
  EXPECT_FALSE(std::filesystem::exists(requested));
  ASSERT_TRUE(std::filesystem::exists(*encoded));
  expect_no_temp_files(dir.path());

  const DecodedClip clip = inspect_clip(*encoded);
  ASSERT_TRUE(clip.opened) << clip.error;
  EXPECT_NE(clip.format_name.find("avi"), std::string::npos) << clip.format_name;
  EXPECT_EQ(clip.stream_count, 1);
  EXPECT_EQ(clip.codec_id, AV_CODEC_ID_MJPEG);
  EXPECT_EQ(clip.width, 160);
  EXPECT_EQ(clip.height, 120);
  EXPECT_EQ(clip.decoded_frames, 8);
}

TEST(ClipEncoderTest, OddFrameDimensionsAreRoundedToEven) {
  if (!clip_encoder_available(ClipCodec::mpeg4)) {
    GTEST_SKIP() << "mpeg4 encoder unavailable in this FFmpeg build";
  }
  const TempDir dir("clip_odd");
  FfmpegClipEncoder encoder(ClipCodec::mpeg4);
  ClipEncodeRequest request;
  request.output_path = dir.path() / "odd.mp4";
  request.frames = make_clip_frames(5, 161, 121);
  request.fps = 5;

  const auto encoded = encoder.encode(request);
  ASSERT_TRUE(encoded) << encoded.error().describe();
  const DecodedClip clip = inspect_clip(*encoded);
  ASSERT_TRUE(clip.opened) << clip.error;
  EXPECT_EQ(clip.width, 160);
  EXPECT_EQ(clip.height, 120);
  EXPECT_EQ(clip.decoded_frames, 5);
}

TEST(ClipEncoderTest, RejectsInvalidRequestsWithTypedErrors) {
  const TempDir dir("clip_invalid");
  FfmpegClipEncoder encoder(ClipCodec::mpeg4);

  ClipEncodeRequest request;
  request.output_path = dir.path() / "empty.mp4";
  EXPECT_EQ(encoder.encode(request).error().code, ErrorCode::invalid_argument);

  request.frames = make_clip_frames(3);
  request.fps = 0;
  EXPECT_EQ(encoder.encode(request).error().code, ErrorCode::invalid_argument);
  request.fps = 121;
  EXPECT_EQ(encoder.encode(request).error().code, ErrorCode::invalid_argument);
  request.fps = 5;

  ClipEncodeRequest no_path = request;
  no_path.output_path.clear();
  EXPECT_EQ(encoder.encode(no_path).error().code, ErrorCode::invalid_argument);

  ClipEncodeRequest corrupt = request;
  corrupt.output_path = dir.path() / "corrupt.mp4";
  corrupt.frames[1].jpeg = "not a jpeg";
  EXPECT_EQ(encoder.encode(corrupt).error().code, ErrorCode::validation_error);

  ClipEncodeRequest mixed = request;
  mixed.output_path = dir.path() / "mixed.mp4";
  mixed.frames[2].jpeg = encode_frame_jpeg(80, 60, 0);
  EXPECT_EQ(encoder.encode(mixed).error().code, ErrorCode::validation_error);

  expect_no_temp_files(dir.path());
  EXPECT_FALSE(std::filesystem::exists(dir.path() / "corrupt.mp4"));
  EXPECT_FALSE(std::filesystem::exists(dir.path() / "mixed.mp4"));

  ClipEncodeRequest tiny = request;
  tiny.output_path = dir.path() / "tiny.mp4";
  const auto tiny_jpeg = encode_jpeg(cv::Mat(1, 1, CV_8UC3, cv::Scalar(0, 0, 0)), 80);
  ASSERT_TRUE(tiny_jpeg.ok);
  tiny.frames = {ClipFrame{
      std::string(reinterpret_cast<const char*>(tiny_jpeg.bytes.data()), tiny_jpeg.bytes.size()),
      0}};
  EXPECT_EQ(encoder.encode(tiny).error().code, ErrorCode::invalid_argument);
  expect_no_temp_files(dir.path());
}
