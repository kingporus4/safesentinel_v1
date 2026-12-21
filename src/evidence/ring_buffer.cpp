#include "evidence/ring_buffer.hpp"

#include <algorithm>
#include <cmath>
#include <stdexcept>
#include <utility>

namespace sentinel::evidence {

std::size_t evidence_ring_capacity(double pre_seconds, double evidence_fps) {
  if (!std::isfinite(pre_seconds) || pre_seconds <= 0.0 || !std::isfinite(evidence_fps) ||
      evidence_fps <= 0.0) {
    return 1;
  }
  const double frames = std::ceil(pre_seconds * evidence_fps) + 1.0;
  if (frames > 100000.0) {
    return 100000U;
  }
  return static_cast<std::size_t>(frames);
}

EvidenceRingBuffer::EvidenceRingBuffer(std::size_t capacity_frames)
    : capacity_(std::max<std::size_t>(1, capacity_frames)) {}

void EvidenceRingBuffer::push(BufferedFrame frame) {
  while (frames_.size() >= capacity_) {
    frames_.pop_front();
  }
  frames_.push_back(std::move(frame));
}

std::vector<BufferedFrame> EvidenceRingBuffer::snapshot() const {
  return std::vector<BufferedFrame>(frames_.begin(), frames_.end());
}

const BufferedFrame* EvidenceRingBuffer::latest() const noexcept {
  if (frames_.empty()) {
    return nullptr;
  }
  return &frames_.back();
}

std::size_t EvidenceRingBuffer::byte_size() const noexcept {
  std::size_t total = 0;
  for (const BufferedFrame& frame : frames_) {
    total += frame.jpeg.size();
  }
  return total;
}

void EvidenceRingBuffer::clear() { frames_.clear(); }

}  // namespace sentinel::evidence
