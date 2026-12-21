#include "vision/detector_model.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <chrono>
#include <cstdint>
#include <fstream>
#include <string>
#include <utility>
#include <vector>

#include <opencv2/core.hpp>

#include "core/crypto.hpp"

namespace sentinel::vision {
namespace {

using core::Error;
using core::ErrorCode;

Ort::Env& shared_ort_env() {
  static Ort::Env* env = new Ort::Env(ORT_LOGGING_LEVEL_WARNING, "safe-sentinel");
  return *env;
}

std::string lowercase(std::string text) {
  for (char& c : text) {
    c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  }
  return text;
}

PreprocessSpec make_preprocess_spec(const ModelSpec& spec) {
  PreprocessSpec preprocess;
  preprocess.input_width = spec.input_size[0];
  preprocess.input_height = spec.input_size[1];
  preprocess.color_order = spec.color_order;
  preprocess.normalization = spec.normalization;
  preprocess.layout = spec.layout;
  return preprocess;
}

bool validate_primary_shape(const std::vector<std::int64_t>& shape, const ModelSpec& spec) {
  if (shape.size() != 4) {
    return false;
  }
  const std::int64_t unknown = -1;
  const auto ok = [&shape](std::size_t index, std::int64_t expected) {
    return shape[index] == unknown || shape[index] == expected;
  };
  if (!ok(0, 1)) {
    return false;
  }
  if (spec.layout == TensorLayout::nchw) {
    return ok(1, 3) && ok(2, spec.input_size[1]) && ok(3, spec.input_size[0]);
  }
  return ok(1, spec.input_size[1]) && ok(2, spec.input_size[0]) && ok(3, 3);
}

}  // namespace

std::string_view model_family_name(ModelFamily family) noexcept {
  switch (family) {
    case ModelFamily::dfine:
      return "dfine";
    case ModelFamily::yolo_v8:
      return "yolo_v8";
    case ModelFamily::generic_nms:
      return "generic_nms";
  }
  return "unknown";
}

std::string DetectorModel::sha256_file_hex(const std::filesystem::path& path, std::string& error) {
  std::ifstream stream(path, std::ios::binary | std::ios::ate);
  if (!stream) {
    error = "cannot open model file '" + path.string() + "'";
    return {};
  }
  const std::streamoff size = stream.tellg();
  if (size < 0) {
    error = "cannot determine size of model file '" + path.string() + "'";
    return {};
  }
  stream.seekg(0, std::ios::beg);
  std::vector<char> bytes(static_cast<std::size_t>(size));
  if (size > 0 && !stream.read(bytes.data(), size)) {
    error = "cannot read model file '" + path.string() + "'";
    return {};
  }
  const core::Status initialized = core::crypto::ensure_initialized();
  if (!initialized) {
    error = "crypto initialization failed: " + initialized.error().describe();
    return {};
  }
  return core::crypto::sha256_hex(std::string_view(bytes.data(), bytes.size()));
}

core::Result<std::shared_ptr<DetectorModel>> DetectorModel::load(
    const ModelSpec& spec, const DetectorModelOptions& options) {
  if (spec.model_path.empty()) {
    return Error{ErrorCode::invalid_argument, "model path must not be empty", spec.model_id};
  }
  if (spec.input_size.size() != 2 || spec.input_size[0] < 32 || spec.input_size[0] > 4096 ||
      spec.input_size[1] < 32 || spec.input_size[1] > 4096) {
    return Error{ErrorCode::invalid_argument,
                 "model input_size must hold two values in 32..4096", spec.model_id};
  }
  if (spec.adapter_settings.class_map.empty()) {
    return Error{ErrorCode::invalid_argument, "model class_map must not be empty", spec.model_id};
  }

  const auto started = std::chrono::steady_clock::now();
  std::string hash_error;
  const std::string actual_hash = sha256_file_hex(spec.model_path, hash_error);
  if (actual_hash.empty()) {
    return Error{ErrorCode::io_error, hash_error, spec.model_id};
  }
  if (!options.skip_hash_check) {
    if (spec.expected_sha256.empty()) {
      return Error{ErrorCode::validation_error, "model sha256 is required", spec.model_id};
    }
    if (lowercase(spec.expected_sha256) != actual_hash) {
      return Error{ErrorCode::validation_error,
                   "model sha256 mismatch (expected " + lowercase(spec.expected_sha256) +
                       ", got " + actual_hash + ")",
                   spec.model_id};
    }
  }

  auto model = std::shared_ptr<DetectorModel>(new DetectorModel());
  model->spec_ = spec;
  model->spec_.expected_sha256 = actual_hash;

  try {
    Ort::SessionOptions session_options;
    session_options.SetIntraOpNumThreads(std::max(1, options.intra_op_threads));
    session_options.SetInterOpNumThreads(std::max(1, options.inter_op_threads));
    session_options.SetExecutionMode(ExecutionMode::ORT_SEQUENTIAL);
    session_options.SetGraphOptimizationLevel(GraphOptimizationLevel::ORT_ENABLE_ALL);
    model->session_ =
        std::make_unique<Ort::Session>(shared_ort_env(), spec.model_path.c_str(), session_options);

    const std::size_t input_count = model->session_->GetInputCount();
    const std::size_t output_count = model->session_->GetOutputCount();
    if (input_count == 0 || output_count == 0) {
      return Error{ErrorCode::validation_error, "model has no inputs or outputs", spec.model_id};
    }
    Ort::AllocatorWithDefaultOptions allocator;
    std::vector<std::string> raw_inputs;
    std::vector<std::string> raw_outputs;
    raw_inputs.reserve(input_count);
    raw_outputs.reserve(output_count);
    for (std::size_t i = 0; i < input_count; ++i) {
      auto name = model->session_->GetInputNameAllocated(i, allocator);
      raw_inputs.emplace_back(name.get());
    }
    for (std::size_t i = 0; i < output_count; ++i) {
      auto name = model->session_->GetOutputNameAllocated(i, allocator);
      raw_outputs.emplace_back(name.get());
    }

    std::size_t primary_index = input_count;
    for (std::size_t i = 0; i < input_count; ++i) {
      if (raw_inputs[i] == spec.input_name) {
        primary_index = i;
        break;
      }
    }
    if (primary_index == input_count) {
      return Error{ErrorCode::validation_error,
                   "model has no input named '" + spec.input_name + "'", spec.model_id};
    }
    model->primary_input_name_ = raw_inputs[primary_index];

    std::size_t target_index = input_count;
    for (std::size_t i = 0; i < input_count; ++i) {
      if (i != primary_index && raw_inputs[i] == spec.target_sizes_input_name) {
        target_index = i;
        break;
      }
    }
    if (spec.family == ModelFamily::dfine) {
      if (target_index == input_count) {
        std::size_t extra_count = 0;
        for (std::size_t i = 0; i < input_count; ++i) {
          if (i != primary_index) {
            target_index = i;
            ++extra_count;
          }
        }
        if (extra_count != 1) {
          return Error{ErrorCode::validation_error,
                       "D-FINE model must have exactly two inputs (images, orig_target_sizes)",
                       spec.model_id};
        }
      }
      model->target_sizes_input_name_ = raw_inputs[target_index];
      model->expects_target_sizes_ = true;
    } else if (input_count > 1) {
      return Error{ErrorCode::validation_error,
                   "model family '" + std::string(model_family_name(spec.family)) +
                       "' supports a single float image input",
                   spec.model_id};
    }

    const auto primary_info = model->session_->GetInputTypeInfo(primary_index);
    const auto primary_tensor = primary_info.GetTensorTypeAndShapeInfo();
    if (primary_tensor.GetElementType() != ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT) {
      return Error{ErrorCode::validation_error, "model image input must be float32",
                   spec.model_id};
    }
    if (!validate_primary_shape(primary_tensor.GetShape(), spec)) {
      return Error{ErrorCode::validation_error,
                   "model image input shape does not match configured input_size/layout",
                   spec.model_id};
    }
    if (model->expects_target_sizes_) {
      const auto sizes_info = model->session_->GetInputTypeInfo(target_index);
      const auto sizes_tensor = sizes_info.GetTensorTypeAndShapeInfo();
      if (sizes_tensor.GetElementType() != ONNX_TENSOR_ELEMENT_DATA_TYPE_INT64 ||
          sizes_tensor.GetShape().size() != 2) {
        return Error{ErrorCode::validation_error,
                     "orig_target_sizes input must be an int64 tensor of rank 2", spec.model_id};
      }
    }

    model->output_names_.clear();
    if (spec.family == ModelFamily::dfine) {
      const std::vector<std::string> required{"labels", "boxes", "scores"};
      for (const auto& name : required) {
        if (std::find(raw_outputs.begin(), raw_outputs.end(), name) == raw_outputs.end()) {
          return Error{ErrorCode::validation_error, "D-FINE model is missing output '" + name + "'",
                       spec.model_id};
        }
      }
      model->output_names_ = required;
      const auto check_output = [&model, &raw_outputs, &spec](
                                    const char* name, ONNXTensorElementDataType type,
                                    std::size_t rank) -> core::Result<bool> {
        const auto position =
            std::find(raw_outputs.begin(), raw_outputs.end(), std::string(name));
        const auto index = static_cast<std::size_t>(position - raw_outputs.begin());
        const auto info = model->session_->GetOutputTypeInfo(index);
        const auto tensor = info.GetTensorTypeAndShapeInfo();
        if (tensor.GetElementType() != type || tensor.GetShape().size() != rank) {
          return Error{ErrorCode::validation_error,
                       std::string("D-FINE output '") + name + "' has an unexpected dtype/rank",
                       spec.model_id};
        }
        return true;
      };
      for (core::Result<bool> check :
           {check_output("labels", ONNX_TENSOR_ELEMENT_DATA_TYPE_INT64, 2),
            check_output("boxes", ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT, 3),
            check_output("scores", ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT, 2)}) {
        if (!check) {
          return check.error();
        }
      }
    } else {
      model->output_names_ = {raw_outputs[0]};
    }

    switch (spec.family) {
      case ModelFamily::dfine:
        model->adapter_ = std::make_unique<DfineAdapter>(spec.adapter_settings);
        break;
      case ModelFamily::yolo_v8:
        model->adapter_ = std::make_unique<YoloV8Adapter>(
            spec.adapter_settings,
            NmsOptions{spec.nms_iou_threshold, spec.nms_max_detections});
        break;
      case ModelFamily::generic_nms:
        model->adapter_ = std::make_unique<GenericNmsAdapter>(
            spec.adapter_settings,
            NmsOptions{spec.nms_iou_threshold, spec.nms_max_detections});
        break;
    }

    if (options.warmup_runs > 0) {
      LetterboxPreprocessor preprocessor(make_preprocess_spec(spec));
      const cv::Mat dummy(static_cast<int>(spec.input_size[1]),
                          static_cast<int>(spec.input_size[0]), CV_8UC3,
                          cv::Scalar::all(114));
      PreprocessMeta meta;
      const float* data = preprocessor.preprocess(dummy, meta);
      const std::array<std::int64_t, 4> image_shape =
          spec.layout == TensorLayout::nchw
              ? std::array<std::int64_t, 4>{1, 3, spec.input_size[1], spec.input_size[0]}
              : std::array<std::int64_t, 4>{1, spec.input_size[1], spec.input_size[0], 3};
      const Ort::MemoryInfo memory_info =
          Ort::MemoryInfo::CreateCpu(OrtArenaAllocator, OrtMemTypeDefault);
      std::vector<Ort::Value> inputs;
      std::vector<const char*> input_names;
      inputs.push_back(Ort::Value::CreateTensor<float>(
          memory_info, const_cast<float*>(data), preprocessor.tensor_elements(),
          image_shape.data(), image_shape.size()));
      input_names.push_back(model->primary_input_name_.c_str());
      std::int64_t target_sizes[2] = {spec.input_size[0], spec.input_size[1]};
      if (model->expects_target_sizes_) {
        const std::int64_t sizes_shape[2] = {1, 2};
        inputs.push_back(Ort::Value::CreateTensor<std::int64_t>(
            memory_info, target_sizes, 2, sizes_shape, 2));
        input_names.push_back(model->target_sizes_input_name_.c_str());
      }
      std::vector<const char*> output_names;
      output_names.reserve(model->output_names_.size());
      for (const auto& name : model->output_names_) {
        output_names.push_back(name.c_str());
      }
      for (int run = 0; run < options.warmup_runs; ++run) {
        auto outputs = model->session_->Run(Ort::RunOptions{nullptr}, input_names.data(),
                                            inputs.data(), inputs.size(), output_names.data(),
                                            output_names.size());
        (void)outputs;
      }
    }
  } catch (const Ort::Exception& error) {
    return Error{ErrorCode::internal_error,
                 std::string("ONNX Runtime error: ") + error.what(), spec.model_id};
  } catch (const std::exception& error) {
    return Error{ErrorCode::internal_error, error.what(), spec.model_id};
  }

  const auto elapsed = std::chrono::duration_cast<std::chrono::microseconds>(
                           std::chrono::steady_clock::now() - started)
                           .count();
  model->load_ms_ = static_cast<double>(elapsed) / 1000.0;
  return model;
}

DetectorModel::~DetectorModel() = default;

}  // namespace sentinel::vision
