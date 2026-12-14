/**
 * @file src/platform/macos/mic_ring.cpp
 * @brief Lock-free shared-memory SPSC ring buffer and clock-drift servo resampler implementation.
 */

// local includes
#include "src/platform/macos/mic_ring.h"

// standard includes
#include <algorithm>
#include <cmath>

namespace platf::macos::mic_ring {

  namespace {
    constexpr float int16_scale = 1.0f / 32768.0f;  ///< Normalization factor from int16_t to [-1.0f, 1.0f].
  }  // namespace

  void ring_buffer_t::init() noexcept {
    magic = shm_magic;
    version = shm_version;
    format_sample_rate = sample_rate;
    capacity = static_cast<std::uint32_t>(ring_capacity);
    active.store(0, std::memory_order_relaxed);
    write_index.store(0, std::memory_order_relaxed);
    read_index.store(0, std::memory_order_release);
    samples.fill(0);
  }

  std::uint32_t ring_buffer_t::available() const noexcept {
    const std::uint32_t w = write_index.load(std::memory_order_acquire);
    const std::uint32_t r = read_index.load(std::memory_order_acquire);
    return std::min<std::uint32_t>(w - r, static_cast<std::uint32_t>(ring_capacity));
  }

  std::size_t ring_buffer_t::write(std::span<const std::int16_t> pcm) noexcept {
    if (pcm.empty()) {
      return 0;
    }

    std::size_t dropped = 0;
    if (pcm.size() > high_water) {
      dropped += pcm.size() - high_water;
      pcm = pcm.subspan(pcm.size() - high_water);
    }

    const std::uint32_t w = write_index.load(std::memory_order_relaxed);
    const std::uint32_t count = static_cast<std::uint32_t>(pcm.size());

    // Ensure free space for `count` samples without overwriting unread data.
    std::uint32_t r = read_index.load(std::memory_order_acquire);
    const std::uint32_t max_avail_before = static_cast<std::uint32_t>(ring_capacity) - count;
    while ((w - r) > max_avail_before) {
      const std::uint32_t target_r = w - max_avail_before;
      if (read_index.compare_exchange_weak(r, target_r, std::memory_order_acq_rel, std::memory_order_acquire)) {
        dropped += static_cast<std::size_t>(target_r - r);
        break;
      }
    }

    const std::size_t pos = w & ring_mask;
    const std::size_t first = std::min(pcm.size(), ring_capacity - pos);
    std::copy_n(pcm.data(), first, samples.data() + pos);
    if (first < pcm.size()) {
      std::copy_n(pcm.data() + first, pcm.size() - first, samples.data());
    }

    const std::uint32_t new_w = w + count;
    write_index.store(new_w, std::memory_order_release);

    // Clamp buffered latency to `high_water` by dropping the oldest samples.
    r = read_index.load(std::memory_order_acquire);
    while ((new_w - r) > high_water) {
      const std::uint32_t target_r = new_w - static_cast<std::uint32_t>(high_water);
      if (read_index.compare_exchange_weak(r, target_r, std::memory_order_acq_rel, std::memory_order_acquire)) {
        dropped += static_cast<std::size_t>(target_r - r);
        break;
      }
    }

    return dropped;
  }

  double compute_servo_rate(std::uint32_t available) noexcept {
    const double error = static_cast<double>(available) - static_cast<double>(target_level);
    if (std::abs(error) <= static_cast<double>(dead_band)) {
      return 1.0;
    }
    return std::clamp(1.0 + servo_gain * error, min_rate, max_rate);
  }

  read_result_t servo_reader_t::read(ring_buffer_t &ring, std::span<float> out) noexcept {
    if (out.empty()) {
      return {0, 0, last_rate_};
    }

    if (ring.active.load(std::memory_order_acquire) == 0) {
      std::fill(out.begin(), out.end(), 0.0f);
      phase_ = 0.0;
      last_rate_ = 1.0;
      return {0, out.size(), 1.0};
    }

    std::uint32_t r = ring.read_index.load(std::memory_order_acquire);
    const std::uint32_t w = ring.write_index.load(std::memory_order_acquire);
    const std::uint32_t avail = std::min<std::uint32_t>(w - r, static_cast<std::uint32_t>(ring_capacity));

    if (avail == 0) {
      std::fill(out.begin(), out.end(), 0.0f);
      phase_ = 0.0;
      last_rate_ = compute_servo_rate(0);
      return {0, out.size(), last_rate_};
    }

    const double rate = compute_servo_rate(avail);
    last_rate_ = rate;

    std::size_t valid_frames = 0;
    std::size_t silence_frames = 0;
    bool underran = false;

    for (std::size_t i = 0; i < out.size(); ++i) {
      const auto idx0 = static_cast<std::uint32_t>(phase_);
      if (idx0 >= avail) {
        std::fill(out.begin() + static_cast<std::ptrdiff_t>(i), out.end(), 0.0f);
        silence_frames = out.size() - i;
        underran = true;
        break;
      }

      const double frac = phase_ - static_cast<double>(idx0);
      const float s0 = static_cast<float>(ring.samples[(r + idx0) & ring_mask]) * int16_scale;
      float sample = s0;
      if (frac > 0.0) {
        const std::uint32_t idx1 = (idx0 + 1 < avail) ? (idx0 + 1) : idx0;
        const float s1 = static_cast<float>(ring.samples[(r + idx1) & ring_mask]) * int16_scale;
        sample = s0 + static_cast<float>(frac) * (s1 - s0);
      }

      out[i] = sample;
      phase_ += rate;
      ++valid_frames;
    }

    std::uint32_t consumed = 0;
    if (underran) {
      consumed = avail;
      phase_ = 0.0;
    } else {
      consumed = std::min<std::uint32_t>(static_cast<std::uint32_t>(phase_), avail);
      phase_ -= static_cast<double>(consumed);
    }

    if (consumed > 0) {
      ring.read_index.compare_exchange_strong(r, r + consumed, std::memory_order_acq_rel, std::memory_order_acquire);
    }

    return {valid_frames, silence_frames, rate};
  }

  void servo_reader_t::reset() noexcept {
    phase_ = 0.0;
    last_rate_ = 1.0;
  }

  double servo_reader_t::last_rate() const noexcept {
    return last_rate_;
  }

  double servo_reader_t::phase() const noexcept {
    return phase_;
  }

}  // namespace platf::macos::mic_ring
