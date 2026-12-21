#include "vision/onnx_runtime_backend.hpp"

#include <array>
#include <cmath>
#include <cstdint>
#include <utility>
#include <vector>

namespace sentinel::vision {
namespace {

PreprocessSpec make_preprocess_spec(const ModelSpec& spec) {
  PreprocessSpec preprocess;
  preprocess.input_width = spec.input_size[0];
  preprocess.input_height = spec.input_size[1];
  preprocess.color_order = spec.color_order;
  preprocess.normalization = spec.normalization;
  preprocess.layout = spec.layout;
  return preprocess;
}

bool outputs_are_finite(const std::vector<Ort::Value>& outputs) {
  for (const Ort::Value& value : outputs) {
    if (!value.IsTensor()) {
      return false;
    }
    const auto info = value.GetTensorTypeAndShapeInfo();
    if (info.GetElementType() != ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT) {
      continue;
    }
    const float* data = value.GetTensorData<float>();
    const std::size_t count = info.GetElementCount();
    for (std::size_t i = 0; i < count; ++i) {
      if (!std::isfinite(data[i])) {
        return false;
      }
    }
  }
  return true;
}

}  // namespace

OnnxRuntimeBackend::OnnxRuntimeBackend(std::shared_ptr<DetectorModel> model)
    : model_(std::move(model)),
      preprocessor_(make_preprocess_spec(model_->spec())),
      memory_info_(Ort::MemoryInfo::CreateCpu(OrtArenaAllocator, OrtMemTypeDefault)) {
  input_names_.push_back(model_->primary_input_name().c_str());
  if (model_->expects_target_sizes()) {
    input_names_.push_back(model_->target_sizes_input_name().c_str());
  }
  for (const auto& name : model_->output_names()) {
    output_names_.push_back(name.c_str());
  }
}

std::vector<Detection> OnnxRuntimeBackend::detect(const cv::Mat& frame) {
  PreprocessMeta meta;
  const float* input_data = preprocessor_.preprocess(frame, meta);
  std::vector<Ort::Value> inputs;
  inputs.reserve(2);
  const std::array<std::int64_t, 4> image_shape =
      model_->spec().layout == TensorLayout::nchw
          ? std::array<std::int64_t, 4>{1, 3, meta.input_height, meta.input_width}
          : std::array<std::int64_t, 4>{1, meta.input_height, meta.input_width, 3};
  inputs.push_back(Ort::Value::CreateTensor<float>(
      memory_info_, const_cast<float*>(input_data), preprocessor_.tensor_elements(),
      image_shape.data(), image_shape.size()));
  if (model_->expects_target_sizes()) {
    target_sizes_[0] = meta.input_width;
    target_sizes_[1] = meta.input_height;
    const std::int64_t sizes_shape[2] = {1, 2};
    inputs.push_back(Ort::Value::CreateTensor<std::int64_t>(
        memory_info_, target_sizes_, 2, sizes_shape, 2));
  }
  std::vector<Ort::Value> outputs;
  try {
    outputs = model_->session().Run(Ort::RunOptions{nullptr}, input_names_.data(),
                                    inputs.data(), inputs.size(), output_names_.data(),
                                    output_names_.size());
  } catch (const Ort::Exception&) {
    ++decode_errors_;
    return {};
  }
  if (!outputs_are_finite(outputs)) {
    ++decode_errors_;
    return {};
  }
  ++inference_count_;
  return model_->adapter().decode(outputs, meta);
}

}  // namespace sentinel::vision
