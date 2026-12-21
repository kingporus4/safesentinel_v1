#pragma once

#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <utility>

namespace sentinel::core {

enum class OverflowPolicy {
  reject_newest,  // keep existing items; drop the incoming item
  drop_oldest,    // evict the oldest item to make room for the incoming item
};

// Bounded, thread-safe FIFO queue. Used for all inter-thread hand-offs
// (Section 9.1): the decoder pipeline must never block indefinitely on a slow
// consumer, and overflow must be observable via dropped_total().
template <typename T>
class BoundedQueue {
 public:
  explicit BoundedQueue(std::size_t capacity) : capacity_(capacity) {
    if (capacity == 0) {
      throw std::invalid_argument("BoundedQueue capacity must be greater than zero");
    }
  }

  BoundedQueue(const BoundedQueue&) = delete;
  BoundedQueue& operator=(const BoundedQueue&) = delete;
  BoundedQueue(BoundedQueue&&) = delete;
  BoundedQueue& operator=(BoundedQueue&&) = delete;

  // Non-blocking enqueue. Returns false when the item was dropped (queue
  // closed or full with OverflowPolicy::reject_newest).
  bool push(T value, OverflowPolicy policy = OverflowPolicy::drop_oldest) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (closed_) {
      ++dropped_total_;
      return false;
    }
    if (items_.size() >= capacity_) {
      if (policy == OverflowPolicy::reject_newest) {
        ++dropped_total_;
        return false;
      }
      items_.pop_front();
      ++dropped_total_;
    }
    items_.push_back(std::move(value));
    ++pushed_total_;
    not_empty_.notify_one();
    return true;
  }

  std::optional<T> try_pop() {
    std::lock_guard<std::mutex> lock(mutex_);
    if (items_.empty()) {
      return std::nullopt;
    }
    std::optional<T> out(std::in_place, std::move(items_.front()));
    items_.pop_front();
    ++popped_total_;
    not_full_.notify_one();
    return out;
  }

  // Waits up to timeout_ms for an item. Returns std::nullopt on timeout, or
  // when the queue is closed and drained.
  std::optional<T> pop_wait(std::int64_t timeout_ms) {
    std::unique_lock<std::mutex> lock(mutex_);
    const bool ready = not_empty_.wait_for(lock, std::chrono::milliseconds(timeout_ms), [this] {
      return !items_.empty() || closed_;
    });
    if (!ready || items_.empty()) {
      return std::nullopt;
    }
    std::optional<T> out(std::in_place, std::move(items_.front()));
    items_.pop_front();
    ++popped_total_;
    not_full_.notify_one();
    return out;
  }

  // Close wakes blocked consumers; pending items remain drainable.
  void close() {
    std::lock_guard<std::mutex> lock(mutex_);
    closed_ = true;
    not_empty_.notify_all();
    not_full_.notify_all();
  }

  void clear() {
    std::lock_guard<std::mutex> lock(mutex_);
    items_.clear();
    not_full_.notify_all();
  }

  void notify_all_waiters() {
    std::lock_guard<std::mutex> lock(mutex_);
    not_empty_.notify_all();
    not_full_.notify_all();
  }

  [[nodiscard]] bool closed() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return closed_;
  }

  [[nodiscard]] bool empty() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return items_.empty();
  }

  [[nodiscard]] std::size_t size() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return items_.size();
  }

  [[nodiscard]] std::size_t capacity() const noexcept { return capacity_; }

  [[nodiscard]] std::uint64_t pushed_total() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return pushed_total_;
  }

  [[nodiscard]] std::uint64_t popped_total() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return popped_total_;
  }

  [[nodiscard]] std::uint64_t dropped_total() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return dropped_total_;
  }

 private:
  const std::size_t capacity_;
  mutable std::mutex mutex_;
  std::condition_variable not_empty_;
  std::condition_variable not_full_;
  std::deque<T> items_;
  bool closed_ = false;
  std::uint64_t pushed_total_ = 0;
  std::uint64_t popped_total_ = 0;
  std::uint64_t dropped_total_ = 0;
};

}  // namespace sentinel::core
