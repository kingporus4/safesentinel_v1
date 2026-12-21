#include "rules/stationary_memory.hpp"

#include <algorithm>
#include <cmath>
#include <tuple>

namespace sentinel::rules {
namespace {

constexpr float kMinCellSize = 1e-4F;

int cell_index(float value, float cell_size) {
  return static_cast<int>(std::floor(static_cast<double>(value) /
                                     static_cast<double>(cell_size)));
}

}  // namespace

bool StationaryMemory::Key::operator<(const Key& other) const {
  return std::tie(cell_x, cell_y, class_id) <
         std::tie(other.cell_x, other.cell_y, other.class_id);
}

StationaryMemory::StationaryMemory(float cell_size_norm, double max_gap_seconds)
    : cell_size_(std::max(cell_size_norm, kMinCellSize)),
      max_gap_seconds_(std::max(0.0, max_gap_seconds)) {}

double StationaryMemory::observe(float anchor_x, float anchor_y, int class_id,
                                 std::uint64_t track_id, std::int64_t now_mono_ms, bool slow,
                                 double track_stationary_seconds,
                                 bool allow_track_break_continuation) {
  const Key key{cell_index(anchor_x, cell_size_), cell_index(anchor_y, cell_size_), class_id};
  const double max_gap_ms = max_gap_seconds_ * 1000.0;
  // Drop stale entries so long-gone stationary periods never continue.
  for (auto it = entries_.begin(); it != entries_.end();) {
    if (it->first < key || key < it->first) {
      if (static_cast<double>(now_mono_ms - it->second.last_seen_mono_ms) > max_gap_ms) {
        it = entries_.erase(it);
        continue;
      }
    }
    ++it;
  }
  const double seed_seconds = std::max(0.0, track_stationary_seconds);
  if (!slow) {
    entries_.erase(key);
    return 0.0;
  }
  const auto it = entries_.find(key);
  if (it == entries_.end()) {
    entries_.emplace(key, Entry{track_id, now_mono_ms, seed_seconds});
    return seed_seconds;
  }
  Entry& entry = it->second;
  const double gap_seconds =
      std::max(0.0, static_cast<double>(now_mono_ms - entry.last_seen_mono_ms) / 1000.0);
  if (gap_seconds > max_gap_seconds_ ||
      (entry.track_id != track_id && !allow_track_break_continuation)) {
    entry = Entry{track_id, now_mono_ms, seed_seconds};
    return seed_seconds;
  }
  entry.accumulated_seconds += gap_seconds;
  entry.track_id = track_id;
  entry.last_seen_mono_ms = now_mono_ms;
  return entry.accumulated_seconds;
}

void StationaryMemory::clear() { entries_.clear(); }

}  // namespace sentinel::rules
