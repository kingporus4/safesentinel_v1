#pragma once

#include <cstddef>
#include <cstdint>
#include <deque>
#include <string>
#include <vector>

namespace sentinel::evidence {

// One evidence frame: JPEG bytes (overlays and evidence privacy masks already
// applied), its capture wall-clock timestamp and source frame sequence number.
struct BufferedFrame {
  std::string jpeg;
  std::int64_t capture_wall_ms = 0;
  std::uint64_t frame_seq = 0;
};

// Ring capacity from Section 8.10: ceil(pre_seconds * evidence_fps) + 1.
std::size_t evidence_ring_capacity(double pre_seconds, double evidence_fps);

// Bounded per-camera RAM ring buffer of pre-roll evidence frames. Pushing when
// full evicts the oldest frame. Not thread-safe (one owner per camera).
class EvidenceRingBuffer {
 public:
  explicit EvidenceRingBuffer(std::size_t capacity_frames);

  void push(BufferedFrame frame);
  [[nodiscard]] std::vector<BufferedFrame> snapshot() const;  // oldest -> newest
  [[nodiscard]] const BufferedFrame* latest() const noexcept;
  [[nodiscard]] std::size_t size() const noexcept { return frames_.size(); }
  [[nodiscard]] std::size_t capacity() const noexcept { return capacity_; }
  // Total JPEG payload bytes currently held (Section 6.16 ring_buffer_bytes).
  [[nodiscard]] std::size_t byte_size() const noexcept;
  void clear();

 private:
  std::size_t capacity_ = 1;
  std::deque<BufferedFrame> frames_;
};

}  // namespace sentinel::evidence
