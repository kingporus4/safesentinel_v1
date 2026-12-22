#include "evidence/evidence_service.hpp"

#include <gtest/gtest.h>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <optional>
#include <random>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/error.h>
#include <libavutil/frame.h>
#include <libavutil/pixfmt.h>
}

#include <opencv2/core.hpp>

#include "core/metrics.hpp"
#include "core/result.hpp"
#include "core/time.hpp"
#include "evidence/atomic_file.hpp"
#include "evidence/overlay.hpp"
#include "store/event_repo.hpp"
#include "store/migrations.hpp"
#include "store/sqlite.hpp"
#include "store/system_event_repo.hpp"
#include "vision/privacy_mask.hpp"

namespace {

using sentinel::core::ErrorCode;
using sentinel::core::MetricsRegistry;
using sentinel::core::Status;
using sentinel::evidence::CameraEvidenceContext;
using sentinel::evidence::ClipEncodeRequest;
using sentinel::evidence::ClipEncoder;
using sentinel::evidence::decode_jpeg;
using sentinel::evidence::encode_jpeg;
using sentinel::evidence::EvidenceEventStart;
using sentinel::evidence::EvidenceFrameInput;
using sentinel::evidence::EvidenceService;
using sentinel::evidence::EvidenceServiceOptions;
using sentinel::evidence::EvidenceSettings;
using sentinel::evidence::OverlayBox;
using sentinel::store::Database;
using sentinel::store::EventRecord;
using sentinel::store::EventRepo;
using sentinel::store::migrate;
using sentinel::store::SystemEventRepo;
using sentinel::vision::PrivacyMaskDefinition;

constexpr std::int64_t kBase = 1'767'225'600'000;  // 2026-01-01T00:00:00.000Z
constexpr std::int64_t kDayMs = 86'400'000;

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

cv::Mat make_bgr(int width = 320, int height = 240, int index = 0) {
  cv::Mat frame(height, width, CV_8UC3, cv::Scalar(40, 60, 80));
  const int x = std::min(width - 40, 10 + index * 7);
  frame(cv::Rect(x, 40, 30, 80)).setTo(cv::Scalar(20, 200, 20));
  return frame;
}

OverlayBox sample_box() {
  OverlayBox box;
  box.x1 = 0.25F;
  box.y1 = 0.25F;
  box.x2 = 0.75F;
  box.y2 = 0.75F;
  box.label = "person #7";
  box.highlight = true;
  return box;
}

PrivacyMaskDefinition evidence_mask() {
  PrivacyMaskDefinition mask;
  mask.id = "door";
  mask.polygon = {{0.0F, 0.9F}, {0.1F, 0.9F}, {0.1F, 1.0F}, {0.0F, 1.0F}};
  mask.exclude_from_evidence = true;
  return mask;
}

EvidenceSettings default_settings() {
  EvidenceSettings settings;
  settings.pre_seconds = 1.0;
  settings.post_seconds = 1.0;
  settings.max_clip_seconds = 5.0;
  settings.jpeg_quality = 85;
  settings.max_width = 1280;
  settings.overlay = true;
  settings.retention_days = 30;
  settings.max_storage_gb = 0.0;
  settings.disk_warn_ratio = 0.80;
  settings.disk_critical_ratio = 0.90;
  return settings;
}

EventRecord make_event(std::string id, std::string camera_id, std::string started_utc,
                       std::string severity = "high") {
  EventRecord record;
  record.id = std::move(id);
  record.camera_id = std::move(camera_id);
  record.rule_id = "r_night";
  record.rule_name = "Night intrusion";
  record.rule_type = "zone_presence";
  record.severity = std::move(severity);
  record.started_at_utc = std::move(started_utc);
  record.created_at_utc = record.started_at_utc;
  record.updated_at_utc = record.started_at_utc;
  return record;
}

bool read_file(const std::filesystem::path& path, std::string& out) {
  std::ifstream stream(path, std::ios::binary);
  if (!stream) {
    return false;
  }
  out.assign(std::istreambuf_iterator<char>(stream), std::istreambuf_iterator<char>());
  return !out.empty();
}

std::string read_file_string(const std::filesystem::path& path) {
  std::string out;
  read_file(path, out);
  return out;
}

std::size_t count_files(const std::filesystem::path& directory) {
  std::size_t count = 0;
  std::error_code ec;
  if (!std::filesystem::exists(directory, ec)) {
    return 0;
  }
  for (const auto& entry : std::filesystem::directory_iterator(directory)) {
    if (entry.is_regular_file()) {
      ++count;
    }
  }
  return count;
}

struct ClipInfo {
  bool ok = false;
  int frames = 0;
  int width = 0;
  int height = 0;
  AVCodecID codec_id = AV_CODEC_ID_NONE;
  std::string error;
};

struct CloseInputDeleter {
  void operator()(AVFormatContext* context) const noexcept { avformat_close_input(&context); }
};
struct CodecDeleter {
  void operator()(AVCodecContext* context) const noexcept { avcodec_free_context(&context); }
};
struct FrameDeleter {
  void operator()(AVFrame* frame) const noexcept { av_frame_free(&frame); }
};

// Demuxes and decodes the clip to prove the container and bitstream play.
ClipInfo decode_clip(const std::filesystem::path& path) {
  ClipInfo info;
  AVFormatContext* raw = nullptr;
  int ret = avformat_open_input(&raw, path.string().c_str(), nullptr, nullptr);
  if (ret < 0) {
    info.error = "open failed";
    return info;
  }
  std::unique_ptr<AVFormatContext, CloseInputDeleter> format(raw);
  if (avformat_find_stream_info(format.get(), nullptr) < 0 || format->nb_streams < 1U) {
    info.error = "no stream info";
    return info;
  }
  const AVStream* stream = format->streams[0];
  info.codec_id = stream->codecpar->codec_id;
  info.width = stream->codecpar->width;
  info.height = stream->codecpar->height;
  const AVCodec* decoder = avcodec_find_decoder(info.codec_id);
  if (decoder == nullptr) {
    info.error = "no decoder";
    return info;
  }
  std::unique_ptr<AVCodecContext, CodecDeleter> codec(avcodec_alloc_context3(decoder));
  if (!codec || avcodec_parameters_to_context(codec.get(), stream->codecpar) < 0 ||
      avcodec_open2(codec.get(), decoder, nullptr) < 0) {
    info.error = "decoder init failed";
    return info;
  }
  AVPacket* raw_packet = av_packet_alloc();
  AVFrame* raw_frame = av_frame_alloc();
  std::unique_ptr<AVPacket, void (*)(AVPacket*)> packet(raw_packet, [](AVPacket* p) {
    av_packet_free(&p);
  });
  std::unique_ptr<AVFrame, FrameDeleter> frame(raw_frame);
  if (!packet || !frame) {
    info.error = "buffer allocation failed";
    return info;
  }
  while (av_read_frame(format.get(), packet.get()) >= 0) {
    if (packet->stream_index == stream->index &&
        avcodec_send_packet(codec.get(), packet.get()) >= 0) {
      while (avcodec_receive_frame(codec.get(), frame.get()) == 0) {
        ++info.frames;
      }
    }
    av_packet_unref(packet.get());
  }
  if (avcodec_send_packet(codec.get(), nullptr) >= 0) {
    while (avcodec_receive_frame(codec.get(), frame.get()) == 0) {
      ++info.frames;
    }
  }
  info.ok = true;
  return info;
}

class AlwaysFailEncoder final : public ClipEncoder {
 public:
  explicit AlwaysFailEncoder(std::shared_ptr<int> attempts) : attempts_(std::move(attempts)) {}
  [[nodiscard]] std::string_view codec_name() const noexcept override { return "always_fail"; }
  [[nodiscard]] sentinel::core::Result<std::filesystem::path> encode(
      const ClipEncodeRequest& request) override {
    static_cast<void>(request);
    ++(*attempts_);
    return sentinel::core::Result<std::filesystem::path>::failure(ErrorCode::internal_error,
                                                        "synthetic encoder failure", "test");
  }

 private:
  std::shared_ptr<int> attempts_;
};

class StubClipEncoder final : public ClipEncoder {
 public:
  [[nodiscard]] std::string_view codec_name() const noexcept override { return "stub"; }
  [[nodiscard]] sentinel::core::Result<std::filesystem::path> encode(
      const ClipEncodeRequest& request) override {
    last_fps = request.fps;
    last_frame_count = request.frames.size();
    const auto encoded = encode_jpeg(make_bgr(320, 240, 0), 80);
    if (!encoded.ok) {
      return sentinel::core::Result<std::filesystem::path>::failure(ErrorCode::internal_error,
                                                          "stub jpeg failed", "test");
    }
    const Status written =
        sentinel::evidence::write_file_atomic(request.output_path, encoded.bytes);
    if (!written) {
      return written.error();
    }
    return request.output_path;
  }

  int last_fps = 0;
  std::size_t last_frame_count = 0;
};

class EvidenceServiceTest : public ::testing::Test {
 protected:
  EvidenceServiceTest()
      : dir_("evidence_service"),
        data_dir_(dir_.path() / "data"),
        db_path_(dir_.path() / "sentinel.db") {}

  void SetUp() override {
    std::filesystem::create_directories(data_dir_);
    auto opened = Database::open(db_path_);
    ASSERT_TRUE(opened.ok()) << opened.error().describe();
    db_ = std::make_unique<Database>(std::move(opened.value()));
    auto migrated = migrate(*db_);
    ASSERT_TRUE(migrated.ok()) << migrated.error().describe();
    event_repo_ = std::make_unique<EventRepo>(*db_);
    system_repo_ = std::make_unique<SystemEventRepo>(*db_);
  }

  void TearDown() override {
    service_.reset();
    event_repo_.reset();
    system_repo_.reset();
    if (db_) {
      (void)db_->close();
      db_.reset();
    }
  }

  EvidenceServiceOptions base_options(EvidenceSettings settings = default_settings()) {
    EvidenceServiceOptions options;
    options.data_dir = data_dir_;
    options.site_timezone = "UTC";
    options.settings = settings;
    options.event_repo = event_repo_.get();
    options.system_event_repo = system_repo_.get();
    options.metrics = &metrics_;
    options.background_maintenance = false;
    options.disk_usage_ratio = [](const std::filesystem::path&) { return 0.10; };
    return options;
  }

  CameraEvidenceContext camera_context(EvidenceSettings settings = default_settings(),
                                       double evidence_fps = 5.0) {
    CameraEvidenceContext context;
    context.camera_id = "cam_1";
    context.camera_name = "Front Gate";
    context.evidence_fps = evidence_fps;
    context.settings = settings;
    context.privacy_masks.push_back(evidence_mask());
    return context;
  }

  void offer(int index, std::int64_t wall_ms, std::uint64_t seq, bool with_box = false) {
    EvidenceFrameInput input;
    input.capture_wall_ms = wall_ms;
    input.frame_seq = seq;
    if (with_box) {
      input.boxes.push_back(sample_box());
    }
    service_->offer_frame("cam_1", make_bgr(320, 240, index), std::move(input));
  }

  Status begin(const std::string& event_id, std::int64_t confirmed_wall_ms,
               std::vector<OverlayBox> boxes = {sample_box()}) {
    EvidenceEventStart start;
    start.camera_id = "cam_1";
    start.event_id = event_id;
    start.rule_name = "Night intrusion";
    start.bgr = make_bgr(320, 240, 0);
    start.boxes = std::move(boxes);
    start.confirmed_wall_ms = confirmed_wall_ms;
    return service_->begin_event(std::move(start));
  }

  std::string db_status(const std::string& event_id) {
    auto fetched = event_repo_->get(event_id);
    if (!fetched || !fetched.value().has_value()) {
      return "<missing>";
    }
    return fetched.value()->clip_status;
  }

  TempDir dir_;
  std::filesystem::path data_dir_;
  std::filesystem::path db_path_;
  std::unique_ptr<Database> db_;
  std::unique_ptr<EventRepo> event_repo_;
  std::unique_ptr<SystemEventRepo> system_repo_;
  MetricsRegistry metrics_;
  std::unique_ptr<EvidenceService> service_;
};

}  // namespace

TEST_F(EvidenceServiceTest, RingBufferKeepsNewestFramesAndSpoolsPreRoll) {
  EvidenceSettings settings = default_settings();
  settings.pre_seconds = 1.0;  // capacity = ceil(1*5)+1 = 6
  auto options = base_options(settings);
  service_ = std::make_unique<EvidenceService>(std::move(options));
  service_->configure_camera(camera_context(settings));
  ASSERT_TRUE(service_->start().ok());
  ASSERT_EQ(service_->active_session_count(), 0U);

  for (int i = 0; i < 8; ++i) {
    offer(i, kBase + static_cast<std::int64_t>(i) * 200, static_cast<std::uint64_t>(i + 1), true);
  }
  service_->flush();

  const auto encoded = metrics_.counter("evidence_frames_encoded", {{"camera_id", "cam_1"}});
  EXPECT_EQ(encoded, 8);
  const auto ring_bytes =
      metrics_.gauge("evidence_ring_buffer_bytes", {{"camera_id", "cam_1"}});
  ASSERT_TRUE(ring_bytes.has_value());
  EXPECT_GT(*ring_bytes, 0.0);

  ASSERT_TRUE(event_repo_->insert(make_event("evt_ring", "cam_1", "2026-01-01T00:00:01.600Z")).ok());
  ASSERT_TRUE(begin("evt_ring", kBase + 1600).ok());
  EXPECT_EQ(count_files(data_dir_ / "tmp" / "event_evt_ring"), 6U);
  ASSERT_TRUE(std::filesystem::exists(data_dir_ / "tmp" / "event_evt_ring" / "frame_000005.jpg"));
  EXPECT_FALSE(std::filesystem::exists(data_dir_ / "tmp" / "event_evt_ring" / "frame_000006.jpg"));

  service_->stop();
  EXPECT_EQ(service_->active_session_count(), 0U);
}

TEST_F(EvidenceServiceTest, ConfirmationWritesSnapshotAndFinalClip) {
  EvidenceSettings settings = default_settings();
  settings.post_seconds = 1.0;  // target_end = confirmed + 1000 ms
  auto options = base_options(settings);
  service_ = std::make_unique<EvidenceService>(std::move(options));
  service_->configure_camera(camera_context(settings));
  ASSERT_TRUE(service_->start().ok());
  ASSERT_FALSE(service_->codec_chain().empty());

  // 5 pre-roll frames, 200 ms apart, ending 200 ms before confirmation.
  for (int i = 0; i < 5; ++i) {
    offer(i, kBase - 1000 + static_cast<std::int64_t>(i) * 200,
          static_cast<std::uint64_t>(i + 1), true);
  }
  service_->flush();

  ASSERT_TRUE(event_repo_->insert(make_event("evt_full", "cam_1", "2026-01-01T00:00:00.000Z")).ok());
  ASSERT_TRUE(begin("evt_full", kBase).ok());

  // Snapshot is written immediately with evidence masks and overlay.
  const std::filesystem::path snapshot_abs =
      data_dir_ / "snapshots" / "2026" / "01" / "01" / "evt_full.jpg";
  ASSERT_TRUE(std::filesystem::exists(snapshot_abs));
  auto fetched = event_repo_->get("evt_full");
  ASSERT_TRUE(fetched.ok() && fetched.value().has_value());
  EXPECT_EQ(fetched.value()->snapshot_path, "snapshots/2026/01/01/evt_full.jpg");
  EXPECT_EQ(fetched.value()->clip_status, "pending");

  const std::string snapshot_bytes = read_file_string(snapshot_abs);
  const cv::Mat snapshot = decode_jpeg(std::string_view(snapshot_bytes));
  ASSERT_FALSE(snapshot.empty());
  EXPECT_EQ(snapshot.cols, 320);
  EXPECT_EQ(snapshot.rows, 240);
  // Evidence-only privacy mask corner is black; the rest of the frame is not.
  const cv::Vec3b masked = snapshot.at<cv::Vec3b>(235, 5);
  EXPECT_LT(static_cast<int>(masked[0]) + masked[1] + masked[2], 40);
  const cv::Vec3b outside = snapshot.at<cv::Vec3b>(200, 300);
  EXPECT_GT(static_cast<int>(outside[0]) + outside[1] + outside[2], 60);

  // Post-roll: the frame at confirmed + 1000 ms reaches target_end and finalizes.
  for (int i = 0; i < 5; ++i) {
    offer(i, kBase + static_cast<std::int64_t>(i + 1) * 200,
          static_cast<std::uint64_t>(i + 6), true);
  }
  service_->flush();

  fetched = event_repo_->get("evt_full");
  ASSERT_TRUE(fetched.ok() && fetched.value().has_value());
  EXPECT_EQ(fetched.value()->clip_status, "ready");
  ASSERT_TRUE(fetched.value()->clip_path.has_value());
  const std::string clip_rel = *fetched.value()->clip_path;
  EXPECT_EQ(clip_rel.rfind("clips/2026/01/01/evt_full.", 0), 0U) << clip_rel;
  const std::filesystem::path clip_abs = data_dir_ / clip_rel;
  ASSERT_TRUE(std::filesystem::exists(clip_abs));
  EXPECT_GT(std::filesystem::file_size(clip_abs), 1000U);
  EXPECT_FALSE(std::filesystem::exists(data_dir_ / "tmp" / "event_evt_full"));

  const ClipInfo info = decode_clip(clip_abs);
  ASSERT_TRUE(info.ok) << info.error;
  EXPECT_EQ(info.frames, 10);  // 5 pre-roll + 5 post-roll
  EXPECT_EQ(info.width, 320);
  EXPECT_EQ(info.height, 240);
  // No temporary files remain next to the finalized clip.
  EXPECT_EQ(count_files(data_dir_ / "clips" / "2026" / "01" / "01"), 1U);
}

TEST_F(EvidenceServiceTest, PostRollExtendsAfterCloseAndStopsAtTarget) {
  EvidenceSettings settings = default_settings();
  settings.pre_seconds = 0.8;   // capacity = ceil(4)+1 = 5
  settings.post_seconds = 1.0;  // active target = confirmed + 1000
  settings.max_clip_seconds = 4.0;
  auto options = base_options(settings);
  service_ = std::make_unique<EvidenceService>(std::move(options));
  service_->configure_camera(camera_context(settings));
  ASSERT_TRUE(service_->start().ok());

  for (int i = 0; i < 4; ++i) {
    offer(i, kBase - 800 + static_cast<std::int64_t>(i) * 200,
          static_cast<std::uint64_t>(i + 1), true);
  }
  service_->flush();
  ASSERT_TRUE(event_repo_->insert(make_event("evt_close", "cam_1", "2026-01-01T00:00:00.000Z")).ok());
  ASSERT_TRUE(begin("evt_close", kBase).ok());
  EXPECT_EQ(count_files(data_dir_ / "tmp" / "event_evt_close"), 4U);

  offer(4, kBase + 200, 5, true);
  offer(5, kBase + 400, 6, true);
  service_->end_event("evt_close", kBase + 500);  // target_end = closed + 1000 = kBase + 1500
  service_->flush();
  EXPECT_TRUE(std::filesystem::exists(data_dir_ / "tmp" / "event_evt_close"));
  EXPECT_EQ(service_->active_session_count(), 1U);

  for (int i = 0; i < 6; ++i) {
    offer(i, kBase + 600 + static_cast<std::int64_t>(i) * 200,
          static_cast<std::uint64_t>(i + 7), true);
  }
  service_->flush();

  auto fetched = event_repo_->get("evt_close");
  ASSERT_TRUE(fetched.ok() && fetched.value().has_value());
  EXPECT_EQ(fetched.value()->clip_status, "ready");
  const ClipInfo info = decode_clip(data_dir_ / *fetched.value()->clip_path);
  ASSERT_TRUE(info.ok) << info.error;
  // 4 pre + frames at +200..+1600 (target_end reached at +1600).
  EXPECT_EQ(info.frames, 12);
}

TEST_F(EvidenceServiceTest, HardDeadlineAndMaxFramesCapLongRunningEvent) {
  EvidenceSettings settings = default_settings();
  settings.pre_seconds = 0.6;   // capacity = ceil(3)+1 = 4
  settings.post_seconds = 10.0;
  settings.max_clip_seconds = 2.0;  // max frames = 10
  auto options = base_options(settings);
  service_ = std::make_unique<EvidenceService>(std::move(options));
  service_->configure_camera(camera_context(settings));
  ASSERT_TRUE(service_->start().ok());

  for (int i = 0; i < 4; ++i) {
    offer(i, kBase - 800 + static_cast<std::int64_t>(i) * 200,
          static_cast<std::uint64_t>(i + 1), true);
  }
  service_->flush();
  ASSERT_TRUE(event_repo_->insert(make_event("evt_long", "cam_1", "2026-01-01T00:00:00.000Z")).ok());
  ASSERT_TRUE(begin("evt_long", kBase).ok());  // hard deadline = kBase + 1200

  for (int i = 0; i < 12; ++i) {
    offer(i, kBase + static_cast<std::int64_t>(i + 1) * 200,
          static_cast<std::uint64_t>(i + 5), true);
  }
  service_->flush();

  EXPECT_EQ(service_->active_session_count(), 0U);
  auto fetched = event_repo_->get("evt_long");
  ASSERT_TRUE(fetched.ok() && fetched.value().has_value());
  EXPECT_EQ(fetched.value()->clip_status, "ready");
  const ClipInfo info = decode_clip(data_dir_ / *fetched.value()->clip_path);
  ASSERT_TRUE(info.ok) << info.error;
  EXPECT_EQ(info.frames, 10);
  // Event stayed active (never closed) while its clip was finalized.
  EXPECT_EQ(fetched.value()->event_state, "active");
}

TEST_F(EvidenceServiceTest, TickFinalizesSessionWithoutMoreFrames) {
  EvidenceSettings settings = default_settings();
  settings.pre_seconds = 0.4;
  settings.post_seconds = 0.4;
  auto options = base_options(settings);
  service_ = std::make_unique<EvidenceService>(std::move(options));
  service_->configure_camera(camera_context(settings));
  ASSERT_TRUE(service_->start().ok());

  offer(0, kBase - 400, 1, true);
  offer(1, kBase - 200, 2, true);
  service_->flush();
  ASSERT_TRUE(event_repo_->insert(make_event("evt_stall", "cam_1", "2026-01-01T00:00:00.000Z")).ok());
  ASSERT_TRUE(begin("evt_stall", kBase).ok());
  EXPECT_EQ(service_->active_session_count(), 1U);

  offer(2, kBase + 200, 3, true);
  service_->flush();
  EXPECT_EQ(service_->active_session_count(), 1U);

  service_->tick(kBase + 400);  // target_end reached even with no new frames
  EXPECT_EQ(service_->active_session_count(), 0U);
  service_->flush();

  auto fetched = event_repo_->get("evt_stall");
  ASSERT_TRUE(fetched.ok() && fetched.value().has_value());
  EXPECT_EQ(fetched.value()->clip_status, "ready");
  const ClipInfo info = decode_clip(data_dir_ / *fetched.value()->clip_path);
  ASSERT_TRUE(info.ok) << info.error;
  EXPECT_EQ(info.frames, 3);  // 2 pre-roll + 1 post-roll
}

TEST_F(EvidenceServiceTest, DiskPressureAtConfirmationSkipsClipButKeepsSnapshot) {
  auto options = base_options();
  options.disk_usage_ratio = [](const std::filesystem::path&) { return 0.95; };
  service_ = std::make_unique<EvidenceService>(std::move(options));
  service_->configure_camera(camera_context());
  ASSERT_TRUE(service_->start().ok());
  EXPECT_DOUBLE_EQ(service_->disk_usage(), 0.95);

  offer(0, kBase - 200, 1, true);
  service_->flush();
  ASSERT_TRUE(event_repo_->insert(make_event("evt_pressure", "cam_1", "2026-01-01T00:00:00.000Z")).ok());
  ASSERT_TRUE(begin("evt_pressure", kBase).ok());

  const std::filesystem::path snapshot_abs =
      data_dir_ / "snapshots" / "2026" / "01" / "01" / "evt_pressure.jpg";
  EXPECT_TRUE(std::filesystem::exists(snapshot_abs));
  auto fetched = event_repo_->get("evt_pressure");
  ASSERT_TRUE(fetched.ok() && fetched.value().has_value());
  EXPECT_EQ(fetched.value()->snapshot_path, "snapshots/2026/01/01/evt_pressure.jpg");
  EXPECT_EQ(fetched.value()->clip_status, "skipped_disk_pressure");
  EXPECT_FALSE(fetched.value()->clip_path.has_value());
  EXPECT_FALSE(std::filesystem::exists(data_dir_ / "tmp" / "event_evt_pressure"));
  EXPECT_EQ(service_->active_session_count(), 0U);
  EXPECT_EQ(metrics_.counter("evidence_clips_skipped_disk_pressure"), 1);
}

TEST_F(EvidenceServiceTest, DiskPressureDuringAssemblySkipsClip) {
  double ratio = 0.10;
  auto options = base_options();
  options.disk_usage_ratio = [&ratio](const std::filesystem::path&) { return ratio; };
  service_ = std::make_unique<EvidenceService>(std::move(options));
  service_->configure_camera(camera_context());
  ASSERT_TRUE(service_->start().ok());

  offer(0, kBase - 200, 1, true);
  service_->flush();
  ASSERT_TRUE(event_repo_->insert(make_event("evt_late_pressure", "cam_1", "2026-01-01T00:00:00.000Z")).ok());
  ASSERT_TRUE(begin("evt_late_pressure", kBase).ok());
  ratio = 0.95;  // disk fills before the post-roll completes
  offer(1, kBase + 1000, 2, true);
  service_->flush();

  auto fetched = event_repo_->get("evt_late_pressure");
  ASSERT_TRUE(fetched.ok() && fetched.value().has_value());
  EXPECT_EQ(fetched.value()->clip_status, "skipped_disk_pressure");
  EXPECT_FALSE(fetched.value()->clip_path.has_value());
  EXPECT_EQ(fetched.value()->snapshot_path, "snapshots/2026/01/01/evt_late_pressure.jpg");
  EXPECT_FALSE(std::filesystem::exists(data_dir_ / "tmp" / "event_evt_late_pressure"));
  EXPECT_EQ(count_files(data_dir_ / "clips" / "2026" / "01" / "01"), 0U);
}

TEST_F(EvidenceServiceTest, EncoderChainFallsBackAndRetriesOnceOnFailure) {
  auto attempts = std::make_shared<int>(0);
  auto stub = std::make_unique<StubClipEncoder>();
  StubClipEncoder* stub_ptr = stub.get();
  auto options = base_options();
  options.encoders.push_back(std::make_unique<AlwaysFailEncoder>(attempts));
  options.encoders.push_back(std::move(stub));
  service_ = std::make_unique<EvidenceService>(std::move(options));
  service_->configure_camera(camera_context());
  ASSERT_TRUE(service_->start().ok());
  EXPECT_EQ(service_->codec_chain(), (std::vector<std::string>{"always_fail", "stub"}));

  offer(0, kBase - 200, 1, true);
  service_->flush();
  ASSERT_TRUE(event_repo_->insert(make_event("evt_fallback", "cam_1", "2026-01-01T00:00:00.000Z")).ok());
  ASSERT_TRUE(begin("evt_fallback", kBase).ok());
  offer(1, kBase + 1000, 2, true);
  service_->flush();

  auto fetched = event_repo_->get("evt_fallback");
  ASSERT_TRUE(fetched.ok() && fetched.value().has_value());
  EXPECT_EQ(fetched.value()->clip_status, "ready");
  EXPECT_EQ(fetched.value()->clip_path, "clips/2026/01/01/evt_fallback.mp4");
  EXPECT_EQ(*attempts, 1);  // the failing codec was tried once before fallback
  EXPECT_EQ(stub_ptr->last_fps, 5);
  EXPECT_EQ(stub_ptr->last_frame_count, 2U);
  EXPECT_TRUE(std::filesystem::exists(data_dir_ / "clips" / "2026" / "01" / "01" /
                                      "evt_fallback.mp4"));
}

TEST_F(EvidenceServiceTest, AllEncodersFailingMarksClipFailedAfterOneRetry) {
  auto attempts = std::make_shared<int>(0);
  auto options = base_options();
  options.encoders.push_back(std::make_unique<AlwaysFailEncoder>(attempts));
  service_ = std::make_unique<EvidenceService>(std::move(options));
  service_->configure_camera(camera_context());
  ASSERT_TRUE(service_->start().ok());

  offer(0, kBase - 200, 1, true);
  service_->flush();
  ASSERT_TRUE(event_repo_->insert(make_event("evt_fail", "cam_1", "2026-01-01T00:00:00.000Z")).ok());
  ASSERT_TRUE(begin("evt_fail", kBase).ok());
  offer(1, kBase + 1000, 2, true);
  service_->flush();

  auto fetched = event_repo_->get("evt_fail");
  ASSERT_TRUE(fetched.ok() && fetched.value().has_value());
  EXPECT_EQ(fetched.value()->clip_status, "failed");
  EXPECT_FALSE(fetched.value()->clip_path.has_value());
  EXPECT_EQ(fetched.value()->snapshot_path, "snapshots/2026/01/01/evt_fail.jpg");
  EXPECT_EQ(*attempts, 2);  // one retry pass over the chain
  EXPECT_FALSE(std::filesystem::exists(data_dir_ / "tmp" / "event_evt_fail"));
  EXPECT_EQ(metrics_.counter("evidence_clip_failures"), 1);
}

TEST_F(EvidenceServiceTest, OverlayDisabledStillAppliesPrivacyMasks) {
  EvidenceSettings settings = default_settings();
  settings.overlay = false;
  auto options = base_options(settings);
  service_ = std::make_unique<EvidenceService>(std::move(options));
  service_->configure_camera(camera_context(settings));
  ASSERT_TRUE(service_->start().ok());

  ASSERT_TRUE(event_repo_->insert(make_event("evt_plain", "cam_1", "2026-01-01T00:00:00.000Z")).ok());
  ASSERT_TRUE(begin("evt_plain", kBase, {sample_box()}).ok());

  const std::string bytes =
      read_file_string(data_dir_ / "snapshots" / "2026" / "01" / "01" / "evt_plain.jpg");
  const cv::Mat snapshot = decode_jpeg(std::string_view(bytes));
  ASSERT_FALSE(snapshot.empty());
  const cv::Vec3b masked = snapshot.at<cv::Vec3b>(235, 5);
  EXPECT_LT(static_cast<int>(masked[0]) + masked[1] + masked[2], 40);
  // No box drawn: a pixel on the box edge is plain background.
  const cv::Vec3b edge = snapshot.at<cv::Vec3b>(60, 80);  // y=0.25*240, x=0.25*320
  EXPECT_NEAR(edge[0], 40, 12);
  EXPECT_NEAR(edge[1], 60, 12);
  EXPECT_NEAR(edge[2], 80, 12);
}

TEST_F(EvidenceServiceTest, OverlayBoxesAreBurnedIntoSnapshot) {
  auto options = base_options();
  service_ = std::make_unique<EvidenceService>(std::move(options));
  service_->configure_camera(camera_context());
  ASSERT_TRUE(service_->start().ok());
  ASSERT_TRUE(event_repo_->insert(make_event("evt_boxes", "cam_1", "2026-01-01T00:00:00.000Z")).ok());
  ASSERT_TRUE(begin("evt_boxes", kBase, {sample_box()}).ok());

  const std::string bytes =
      read_file_string(data_dir_ / "snapshots" / "2026" / "01" / "01" / "evt_boxes.jpg");
  const cv::Mat snapshot = decode_jpeg(std::string_view(bytes));
  ASSERT_FALSE(snapshot.empty());
  // Highlight color (0, 120, 255) on the top edge of the box (y = 60, x = 160).
  bool found_highlight = false;
  for (int y = 57; y <= 63 && !found_highlight; ++y) {
    const cv::Vec3b pixel = snapshot.at<cv::Vec3b>(y, 160);
    if (pixel[0] < 70 && pixel[1] > 80 && pixel[1] < 160 && pixel[2] > 200) {
      found_highlight = true;
    }
  }
  EXPECT_TRUE(found_highlight);
}

TEST_F(EvidenceServiceTest, RejectsUnsafeIdsUnknownCamerasAndDuplicates) {
  auto options = base_options();
  service_ = std::make_unique<EvidenceService>(std::move(options));
  service_->configure_camera(camera_context());
  ASSERT_TRUE(service_->start().ok());

  EvidenceEventStart unsafe;
  unsafe.camera_id = "cam_1";
  unsafe.event_id = "../escape";
  unsafe.confirmed_wall_ms = kBase;
  EXPECT_EQ(service_->begin_event(unsafe).error().code, ErrorCode::invalid_argument);

  EvidenceEventStart unknown = unsafe;
  unknown.event_id = "evt_ok";
  unknown.camera_id = "cam_missing";
  EXPECT_EQ(service_->begin_event(unknown).error().code, ErrorCode::not_found);

  EvidenceEventStart missing_camera = unsafe;
  missing_camera.event_id = "evt_ok";
  missing_camera.camera_id.clear();
  EXPECT_EQ(service_->begin_event(missing_camera).error().code, ErrorCode::invalid_argument);

  ASSERT_TRUE(begin("evt_dup", kBase).ok());
  // A second begin for the same event is rejected and leaves the active
  // session's spool untouched.
  offer(0, kBase - 200, 1, true);
  service_->flush();
  ASSERT_TRUE(event_repo_->insert(make_event("evt_dup2", "cam_1", "2026-01-01T00:00:00.000Z")).ok());
  ASSERT_TRUE(begin("evt_dup2", kBase).ok());
  EXPECT_EQ(count_files(data_dir_ / "tmp" / "event_evt_dup2"), 1U);
  const Status duplicate = begin("evt_dup2", kBase);
  EXPECT_EQ(duplicate.error().code, ErrorCode::invalid_argument);
  EXPECT_EQ(service_->active_session_count(), 2U);
  EXPECT_EQ(count_files(data_dir_ / "tmp" / "event_evt_dup2"), 1U);
}

TEST_F(EvidenceServiceTest, InvalidFramesAreDroppedWithoutBlocking) {
  auto options = base_options();
  service_ = std::make_unique<EvidenceService>(std::move(options));
  service_->configure_camera(camera_context());
  ASSERT_TRUE(service_->start().ok());

  EvidenceFrameInput input;
  input.capture_wall_ms = kBase;
  input.frame_seq = 1;
  service_->offer_frame("cam_1", cv::Mat(), input);
  service_->offer_frame("cam_1", cv::Mat(10, 10, CV_8UC1), input);
  service_->flush();
  EXPECT_EQ(metrics_.counter("evidence_frames_dropped", {{"camera_id", "cam_1"}}), 2);
  EXPECT_EQ(metrics_.counter("evidence_frames_encoded", {{"camera_id", "cam_1"}}), 0);
}

TEST_F(EvidenceServiceTest, StartupCleansTempsAndRecoversInterruptedState) {
  const std::filesystem::path stale_dir = data_dir_ / "tmp" / "event_stale";
  const std::filesystem::path stale_file = data_dir_ / "tmp" / "leftover.tmp";
  const std::filesystem::path clip_tmp =
      data_dir_ / "clips" / "2026" / "01" / "01" / "evt_ready.mp4.tmp";
  const std::filesystem::path snap_tmp =
      data_dir_ / "snapshots" / "2026" / "01" / "01" / "evt_ready.jpg.tmp";
  std::filesystem::create_directories(stale_dir);
  std::filesystem::create_directories(clip_tmp.parent_path());
  std::filesystem::create_directories(snap_tmp.parent_path());
  std::ofstream(stale_dir / "frame_000000.jpg") << "partial";
  std::ofstream(stale_file) << "partial";
  std::ofstream(clip_tmp) << "partial";
  std::ofstream(snap_tmp) << "partial";

  ASSERT_TRUE(event_repo_->insert(make_event("evt_active_1", "cam_1", "2025-12-31T23:59:00.000Z")).ok());
  ASSERT_TRUE(event_repo_->insert(make_event("evt_active_2", "cam_1", "2025-12-31T23:59:10.000Z")).ok());
  ASSERT_TRUE(event_repo_->insert(make_event("evt_done", "cam_1", "2025-12-31T23:00:00.000Z")).ok());
  ASSERT_TRUE(event_repo_->close("evt_done", "2025-12-31T23:10:00.000Z").ok());
  ASSERT_TRUE(event_repo_->set_clip_result("evt_done", "ready", "clips/2025/12/31/evt_done.mp4",
                                           "2025-12-31T23:10:01.000Z").ok());

  auto options = base_options();
  service_ = std::make_unique<EvidenceService>(std::move(options));
  ASSERT_TRUE(service_->start().ok());

  EXPECT_FALSE(std::filesystem::exists(stale_dir));
  EXPECT_FALSE(std::filesystem::exists(stale_file));
  EXPECT_FALSE(std::filesystem::exists(clip_tmp));
  EXPECT_FALSE(std::filesystem::exists(snap_tmp));

  auto first = event_repo_->get("evt_active_1");
  ASSERT_TRUE(first.ok() && first.value().has_value());
  EXPECT_EQ(first.value()->event_state, "closed");
  EXPECT_TRUE(first.value()->closed_at_utc.has_value());
  EXPECT_EQ(first.value()->clip_status, "failed");
  auto done = event_repo_->get("evt_done");
  ASSERT_TRUE(done.ok() && done.value().has_value());
  EXPECT_EQ(done.value()->event_state, "closed");
  EXPECT_EQ(done.value()->clip_status, "ready");
  EXPECT_EQ(done.value()->clip_path, "clips/2025/12/31/evt_done.mp4");

  const auto events = system_repo_->list_recent(10);
  ASSERT_TRUE(events.ok());
  bool saw_restart = false;
  bool saw_interrupted = false;
  for (const auto& record : events.value()) {
    if (record.code == "closed_by_restart") {
      saw_restart = true;
      EXPECT_NE(record.detail_json.value_or("").find("\"count\":2"), std::string::npos);
    }
    if (record.code == "interrupted_clips") {
      saw_interrupted = true;
      EXPECT_NE(record.detail_json.value_or("").find("\"count\":2"), std::string::npos);
    }
  }
  EXPECT_TRUE(saw_restart);
  EXPECT_TRUE(saw_interrupted);
}

TEST_F(EvidenceServiceTest, RetentionPurgeDeletesOldEvidenceAndNullsPaths) {
  auto options = base_options();
  service_ = std::make_unique<EvidenceService>(std::move(options));

  const auto make_evidence = [&](const std::string& id, const std::string& started_utc) {
    ASSERT_TRUE(event_repo_->insert(make_event(id, "cam_1", started_utc)).ok());
    const std::string date = "2026/01/01";
    const std::string snap_rel = "snapshots/" + date + "/" + id + ".jpg";
    const std::string clip_rel = "clips/" + date + "/" + id + ".mp4";
    ASSERT_TRUE(event_repo_->set_snapshot_path(id, snap_rel, started_utc).ok());
    ASSERT_TRUE(event_repo_->set_clip_result(id, "ready", clip_rel, started_utc).ok());
    std::filesystem::create_directories((data_dir_ / snap_rel).parent_path());
    std::filesystem::create_directories((data_dir_ / clip_rel).parent_path());
    std::ofstream(data_dir_ / snap_rel) << "snapshot";
    std::ofstream(data_dir_ / clip_rel) << "clip";
  };
  make_evidence("evt_old", "2025-12-01T00:00:00.000Z");
  make_evidence("evt_recent", "2026-02-25T00:00:00.000Z");

  // now = 2026-03-01T00:00:00Z -> cutoff (30 days) = 2026-01-30T00:00:00Z.
  service_->run_maintenance(kBase + 59 * kDayMs);

  auto old_after = event_repo_->get("evt_old");
  ASSERT_TRUE(old_after.ok() && old_after.value().has_value());
  EXPECT_FALSE(old_after.value()->snapshot_path.has_value());
  EXPECT_FALSE(old_after.value()->clip_path.has_value());
  EXPECT_FALSE(std::filesystem::exists(data_dir_ / "snapshots" / "2026/01/01/evt_old.jpg"));
  EXPECT_FALSE(std::filesystem::exists(data_dir_ / "clips" / "2026/01/01/evt_old.mp4"));

  auto recent_after = event_repo_->get("evt_recent");
  ASSERT_TRUE(recent_after.ok() && recent_after.value().has_value());
  EXPECT_EQ(recent_after.value()->snapshot_path, "snapshots/2026/01/01/evt_recent.jpg");
  EXPECT_EQ(recent_after.value()->clip_path, "clips/2026/01/01/evt_recent.mp4");
  EXPECT_TRUE(std::filesystem::exists(data_dir_ / "snapshots" / "2026/01/01/evt_recent.jpg"));
  EXPECT_TRUE(std::filesystem::exists(data_dir_ / "clips" / "2026/01/01/evt_recent.mp4"));
  EXPECT_EQ(metrics_.counter("evidence_purged_clips"), 1);
  EXPECT_EQ(metrics_.counter("evidence_purged_snapshots"), 1);
}

TEST_F(EvidenceServiceTest, DiskWatermarkPurgesOldestLowSeverityClipsFirst) {
  const std::filesystem::path clip_dir = data_dir_ / "clips" / "2026" / "01" / "01";
  std::filesystem::create_directories(clip_dir);
  const auto add_clip_event = [&](const std::string& id, const std::string& started_utc,
                                  const std::string& severity) {
    ASSERT_TRUE(event_repo_->insert(make_event(id, "cam_1", started_utc, severity)).ok());
    const std::string rel = "clips/2026/01/01/" + id + ".mp4";
    ASSERT_TRUE(event_repo_->set_clip_result(id, "ready", rel, started_utc).ok());
    std::ofstream(clip_dir / (id + ".mp4")) << "clip-bytes";
  };
  add_clip_event("evt_low", "2026-01-01T00:00:00.000Z", "low");
  add_clip_event("evt_high", "2026-01-01T00:01:00.000Z", "high");
  add_clip_event("evt_critical", "2026-01-01T00:02:00.000Z", "critical");

  const auto remaining_files = [&]() {
    int count = 0;
    for (const char* id : {"evt_low", "evt_high", "evt_critical"}) {
      if (std::filesystem::exists(clip_dir / (std::string(id) + ".mp4"))) {
        ++count;
      }
    }
    return count;
  };
  auto options = base_options();
  options.settings.max_storage_gb = 0.0;
  options.disk_usage_ratio = [&remaining_files](const std::filesystem::path&) {
    const int files = remaining_files();
    if (files >= 3) {
      return 0.95;  // critical, above warn
    }
    if (files == 2) {
      return 0.84;  // still above the 0.80 warn threshold -> keep purging
    }
    return 0.70;  // below warn -> stop
  };
  service_ = std::make_unique<EvidenceService>(std::move(options));

  service_->run_maintenance(kBase);
  EXPECT_EQ(remaining_files(), 1);
  EXPECT_FALSE(std::filesystem::exists(clip_dir / "evt_low.mp4"));
  EXPECT_FALSE(std::filesystem::exists(clip_dir / "evt_high.mp4"));
  EXPECT_TRUE(std::filesystem::exists(clip_dir / "evt_critical.mp4"));
  auto low = event_repo_->get("evt_low");
  ASSERT_TRUE(low.ok() && low.value().has_value());
  EXPECT_FALSE(low.value()->clip_path.has_value());
  auto high = event_repo_->get("evt_high");
  ASSERT_TRUE(high.ok() && high.value().has_value());
  EXPECT_FALSE(high.value()->clip_path.has_value());
  auto critical = event_repo_->get("evt_critical");
  ASSERT_TRUE(critical.ok() && critical.value().has_value());
  EXPECT_EQ(critical.value()->clip_path, "clips/2026/01/01/evt_critical.mp4");
  const auto events = system_repo_->list_recent(10);
  ASSERT_TRUE(events.ok());
  bool saw_critical = false;
  for (const auto& record : events.value()) {
    if (record.code == "disk_critical") {
      saw_critical = true;
    }
  }
  EXPECT_TRUE(saw_critical);
}

TEST_F(EvidenceServiceTest, StorageBudgetTriggersOldestClipPurge) {
  const std::filesystem::path clip_dir = data_dir_ / "clips" / "2026" / "01" / "01";
  std::filesystem::create_directories(clip_dir);
  const std::string payload(700, 'x');
  const auto add_clip_event = [&](const std::string& id, const std::string& started_utc) {
    ASSERT_TRUE(event_repo_->insert(make_event(id, "cam_1", started_utc, "high")).ok());
    const std::string rel = "clips/2026/01/01/" + id + ".mp4";
    ASSERT_TRUE(event_repo_->set_clip_result(id, "ready", rel, started_utc).ok());
    std::ofstream(clip_dir / (id + ".mp4")) << payload;
  };
  add_clip_event("evt_b1", "2026-01-01T00:00:00.000Z");
  add_clip_event("evt_b2", "2026-01-01T00:01:00.000Z");
  add_clip_event("evt_b3", "2026-01-01T00:02:00.000Z");

  auto options = base_options();
  options.settings.max_storage_gb = 750.0 / (1024.0 * 1024.0 * 1024.0);  // ~750 byte budget
  options.disk_usage_ratio = [](const std::filesystem::path&) { return 0.10; };
  service_ = std::make_unique<EvidenceService>(std::move(options));
  service_->run_maintenance(kBase);

  // 2100 bytes > 750 budget -> purge oldest until one clip (700 B) remains.
  EXPECT_FALSE(std::filesystem::exists(clip_dir / "evt_b1.mp4"));
  EXPECT_FALSE(std::filesystem::exists(clip_dir / "evt_b2.mp4"));
  EXPECT_TRUE(std::filesystem::exists(clip_dir / "evt_b3.mp4"));
  auto third = event_repo_->get("evt_b3");
  ASSERT_TRUE(third.ok() && third.value().has_value());
  EXPECT_EQ(third.value()->clip_path, "clips/2026/01/01/evt_b3.mp4");
}

TEST_F(EvidenceServiceTest, DiskWatermarkPurgesSnapshotsAfterClipsWhenStillCritical) {
  const std::filesystem::path clip_dir = data_dir_ / "clips" / "2026" / "01" / "01";
  const std::filesystem::path snap_dir = data_dir_ / "snapshots" / "2026" / "01" / "01";
  std::filesystem::create_directories(clip_dir);
  std::filesystem::create_directories(snap_dir);
  const auto add_event = [&](const std::string& id, const std::string& started_utc,
                             const std::string& severity) {
    ASSERT_TRUE(event_repo_->insert(make_event(id, "cam_1", started_utc, severity)).ok());
    const std::string clip_rel = "clips/2026/01/01/" + id + ".mp4";
    const std::string snap_rel = "snapshots/2026/01/01/" + id + ".jpg";
    ASSERT_TRUE(event_repo_->set_snapshot_path(id, snap_rel, started_utc).ok());
    ASSERT_TRUE(event_repo_->set_clip_result(id, "ready", clip_rel, started_utc).ok());
    std::ofstream(clip_dir / (id + ".mp4")) << "clip-bytes";
    std::ofstream(snap_dir / (id + ".jpg")) << "snapshot-bytes";
  };
  add_event("evt_low", "2026-01-01T00:00:00.000Z", "low");
  add_event("evt_high", "2026-01-01T00:01:00.000Z", "high");

  auto options = base_options();
  options.settings.max_storage_gb = 0.0;
  options.disk_usage_ratio = [&clip_dir, &snap_dir](const std::filesystem::path&) {
    if (count_files(clip_dir) > 0) {
      return 0.95;  // critical while any clip remains
    }
    if (count_files(snap_dir) > 0) {
      return 0.92;  // still critical after clips are gone -> snapshots go too
    }
    return 0.70;
  };
  service_ = std::make_unique<EvidenceService>(std::move(options));
  service_->run_maintenance(kBase);

  EXPECT_EQ(count_files(clip_dir), 0U);
  EXPECT_EQ(count_files(snap_dir), 0U);
  for (const char* id : {"evt_low", "evt_high"}) {
    auto fetched = event_repo_->get(id);
    ASSERT_TRUE(fetched.ok() && fetched.value().has_value());
    EXPECT_FALSE(fetched.value()->clip_path.has_value());
    EXPECT_FALSE(fetched.value()->snapshot_path.has_value());
  }
  EXPECT_EQ(metrics_.counter("evidence_purged_clips"), 2);
  EXPECT_EQ(metrics_.counter("evidence_purged_snapshots"), 2);

  const auto events = system_repo_->list_recent(20);
  ASSERT_TRUE(events.ok());
  bool saw_unrecovered = false;
  for (const auto& record : events.value()) {
    if (record.code == "disk_pressure_unrecovered") {
      saw_unrecovered = true;
    }
  }
  EXPECT_FALSE(saw_unrecovered);
}

TEST_F(EvidenceServiceTest, DiskPressureUnrecoveredIsRecordedOncePerEpisode) {
  double ratio = 0.95;
  auto options = base_options();
  options.settings.max_storage_gb = 0.0;
  options.disk_usage_ratio = [&ratio](const std::filesystem::path&) { return ratio; };
  service_ = std::make_unique<EvidenceService>(std::move(options));

  const auto count_code = [&](std::string_view code) {
    const auto events = system_repo_->list_recent(50);
    if (!events.ok()) {
      return 0;
    }
    int count = 0;
    for (const auto& record : events.value()) {
      if (record.code == code) {
        ++count;
      }
    }
    return count;
  };

  service_->run_maintenance(kBase);
  service_->run_maintenance(kBase + 1);
  EXPECT_EQ(count_code("disk_critical"), 1);
  EXPECT_EQ(count_code("disk_pressure_unrecovered"), 1);

  ratio = 0.50;
  service_->run_maintenance(kBase + 2);
  EXPECT_EQ(count_code("disk_recovered"), 1);

  ratio = 0.95;
  service_->run_maintenance(kBase + 3);
  EXPECT_EQ(count_code("disk_critical"), 2);
  EXPECT_EQ(count_code("disk_pressure_unrecovered"), 2);
}

TEST_F(EvidenceServiceTest, BackgroundMaintenanceRunsAtStartupWhenIdle) {
  const std::filesystem::path snap_dir = data_dir_ / "snapshots" / "2026" / "01" / "01";
  std::filesystem::create_directories(snap_dir);
  const std::string now_utc = sentinel::core::format_utc_ms(sentinel::core::utc_now_ms());
  ASSERT_TRUE(event_repo_->insert(make_event("evt_bg", "cam_1", now_utc)).ok());
  const std::string snap_rel = "snapshots/2026/01/01/evt_bg.jpg";
  ASSERT_TRUE(event_repo_->set_snapshot_path("evt_bg", snap_rel, now_utc).ok());
  std::ofstream(snap_dir / "evt_bg.jpg") << "snapshot";

  auto options = base_options();
  options.background_maintenance = true;
  options.maintenance_interval_ms = 1000;
  options.disk_usage_ratio = [](const std::filesystem::path&) { return 0.95; };
  service_ = std::make_unique<EvidenceService>(std::move(options));
  ASSERT_TRUE(service_->start().ok());

  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
  bool purged = false;
  while (std::chrono::steady_clock::now() < deadline) {
    const auto fetched = event_repo_->get("evt_bg");
    if (fetched.ok() && fetched.value().has_value() &&
        !fetched.value()->snapshot_path.has_value()) {
      purged = true;
      break;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
  }
  EXPECT_TRUE(purged);
  EXPECT_FALSE(std::filesystem::exists(snap_dir / "evt_bg.jpg"));
  EXPECT_EQ(metrics_.counter("evidence_purged_snapshots"), 1);
}

TEST_F(EvidenceServiceTest, EndEventAfterClipFinalizedIsIgnored) {
  auto options = base_options();
  service_ = std::make_unique<EvidenceService>(std::move(options));
  service_->configure_camera(camera_context());
  ASSERT_TRUE(service_->start().ok());

  ASSERT_TRUE(event_repo_->insert(make_event("evt_early_end", "cam_1", "2026-01-01T00:00:00.000Z")).ok());
  ASSERT_TRUE(begin("evt_early_end", kBase).ok());
  offer(1, kBase + 1000, 2, true);
  service_->flush();
  ASSERT_EQ(service_->active_session_count(), 0U);
  service_->end_event("evt_early_end", kBase + 5000);
  service_->flush();
  auto fetched = event_repo_->get("evt_early_end");
  ASSERT_TRUE(fetched.ok() && fetched.value().has_value());
  EXPECT_EQ(fetched.value()->clip_status, "ready");
}
