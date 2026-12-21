#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include <onnxruntime_cxx_api.h>

#include "core/result.hpp"
#include "vision/model_adapter.hpp"
#include "vision/model_adapters.hpp"
#include "vision/preprocess.hpp"

namespace sentinel::vision {

enum class ModelFamily { dfine, yolo_v8, generic_nms };

[[nodiscard]] std::string_view model_family_name(ModelFamily family) noexcept;

// Everything needed to load and run one detector model (Section 6.4/7.2).
struct ModelSpec {
  std::string model_id;
  ModelFamily family = ModelFamily::dfine;
  std::filesystem::path model_path;
  std::string expected_sha256;  // lowercase/uppercase hex; verified unless skipped
  std::string input_name = "images";
  std::vector<int> input_size{640, 640};  // width, height
  ColorOrder color_order = ColorOrder::rgb;
  Normalization normalization = Normalization::scale_0_1;
  TensorLayout layout = TensorLayout::nchw;
  AdapterSettings adapter_settings;
  std::string target_sizes_input_name = "orig_target_sizes";
  float nms_iou_threshold = 0.45F;
  std::size_t nms_max_detections = 300;
};

struct DetectorModelOptions {
  int intra_op_threads = 2;
  int inter_op_threads = 1;
  int warmup_runs = 2;  // Section 6.4: 2 dummy runs at startup
  bool skip_hash_check = false;  // tests only
};

// Shared, immutable loaded detector model: SHA-256 verification, one
// Ort::Session (sequential execution, ORT_ENABLE_ALL, CPU provider), the
// matching adapter, input/output contract validation and warm-up. Instances are
// shared across inference workers; each worker owns its buffers.
class DetectorModel {
 public:
  static core::Result<std::shared_ptr<DetectorModel>> load(const ModelSpec& spec,
                                                           const DetectorModelOptions& options = {});

  ~DetectorModel();
  DetectorModel(const DetectorModel&) = delete;
  DetectorModel& operator=(const DetectorModel&) = delete;

  [[nodiscard]] const ModelSpec& spec() const noexcept { return spec_; }
  [[nodiscard]] const IModelAdapter& adapter() const noexcept { return *adapter_; }
  [[nodiscard]] const std::vector<std::string>& output_names() const noexcept {
    return output_names_;
  }
  [[nodiscard]] const std::string& primary_input_name() const noexcept {
    return primary_input_name_;
  }
  [[nodiscard]] const std::string& target_sizes_input_name() const noexcept {
    return target_sizes_input_name_;
  }
  [[nodiscard]] bool expects_target_sizes() const noexcept { return expects_target_sizes_; }
  [[nodiscard]] double load_ms() const noexcept { return load_ms_; }
  [[nodiscard]] std::string_view family_name() const noexcept {
    return model_family_name(spec_.family);
  }

  Ort::Session& session() noexcept { return *session_; }

  // Lowercase hex SHA-256 of a file; empty string with `error` set on failure.
  static std::string sha256_file_hex(const std::filesystem::path& path, std::string& error);

 private:
  DetectorModel() = default;

  ModelSpec spec_;
  std::unique_ptr<Ort::Session> session_;
  std::unique_ptr<IModelAdapter> adapter_;
  std::string primary_input_name_;
  std::string target_sizes_input_name_;
  std::vector<std::string> output_names_;
  bool expects_target_sizes_ = false;
  double load_ms_ = 0.0;
};

}  // namespace sentinel::vision
