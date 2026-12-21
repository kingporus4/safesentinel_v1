#pragma once

#include <cstddef>
#include <cstdint>
#include <map>

namespace sentinel::rules {

// Cross-track stationary duration accumulator for R3 (Section 8.6 R3 notes).
// Keyed by a coarse anchor grid cell (default 0.03 frame width) + class id so
// a stationary vehicle keeps accumulating when the tracker drops its track and
// re-detects it. One instance per stationary rule; not thread-safe.
class StationaryMemory {
 public:
  explicit StationaryMemory(float cell_size_norm = 0.03F, double max_gap_seconds = 30.0);

  // Reports one observation for (anchor, class, track). Returns the accumulated
  // continuous stationary duration in seconds. A non-slow observation clears
  // the entry for that cell/class. When the track id changes and
  // `allow_track_break_continuation` is true, the elapsed time since the last
  // observation is added to the existing accumulator; otherwise the
  // accumulator restarts from `track_stationary_seconds`. Gaps longer than
  // max_gap_seconds restart the accumulator.
  double observe(float anchor_x, float anchor_y, int class_id, std::uint64_t track_id,
                 std::int64_t now_mono_ms, bool slow, double track_stationary_seconds,
                 bool allow_track_break_continuation);

  void clear();
  [[nodiscard]] std::size_t size() const noexcept { return entries_.size(); }

 private:
  struct Key {
    int cell_x = 0;
    int cell_y = 0;
    int class_id = 0;
    bool operator<(const Key& other) const;
  };
  struct Entry {
    std::uint64_t track_id = 0;
    std::int64_t last_seen_mono_ms = 0;
    double accumulated_seconds = 0.0;
  };

  float cell_size_ = 0.03F;
  double max_gap_seconds_ = 30.0;
  std::map<Key, Entry> entries_;
};

}  // namespace sentinel::rules
