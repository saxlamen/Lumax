/**
 * @file src/platform/macos/mic_ring.h
 * @brief Lock-free shared-memory SPSC ring buffer and clock-drift servo resampler for macOS virtual microphone.
 */
#pragma once

// standard includes
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <span>
#include <type_traits>

namespace platf::macos::mic_ring {

  constexpr std::uint32_t shm_magic = 0x4C554D49;  ///< Magic identifier ('LUMI') for shared-memory validation.
  constexpr std::uint32_t shm_version = 2;  ///< Shared-memory layout generation, kept equal to `mic_shm::k_shm_version`.
  constexpr std::uint32_t sample_rate = 48000;  ///< Fixed mono sample rate in hertz.
  constexpr std::size_t ring_capacity = 8192;  ///< Ring capacity in samples (power of two).
  constexpr std::size_t ring_mask = ring_capacity - 1;  ///< Bitmask for power-of-two ring indexing.
  constexpr std::size_t target_level = 960;  ///< Target buffer fill level in samples (20 ms at 48 kHz).
  constexpr std::size_t high_water = 2880;  ///< Maximum buffered samples before dropping oldest (60 ms at 48 kHz).
  constexpr std::size_t dead_band = 24;  ///< Servo dead-band around target_level in samples.
  constexpr double servo_gain = 1e-5;  ///< Proportional servo gain converting sample error to rate offset.
  constexpr double min_rate = 0.995;  ///< Minimum resampling rate (-0.5%).
  constexpr double max_rate = 1.005;  ///< Maximum resampling rate (+0.5%).

  static_assert((ring_capacity & ring_mask) == 0, "ring_capacity must be a power of two");
  static_assert(high_water < ring_capacity, "high_water must be strictly less than ring_capacity");
  static_assert(std::atomic<std::uint32_t>::is_always_lock_free, "atomic uint32_t must be lock-free for shared memory");

  /**
   * @brief Shared-memory lock-free SPSC ring buffer for mono 48 kHz int16 PCM samples.
   *
   * Designed to live in POSIX shared memory (`shm_open` + `mmap`) shared between
   * the Lumax host process (writer) and the CoreAudio `AudioServerPlugIn` `IOProc`
   * (real-time reader). All indices are 32-bit unsigned monotonic counters wrapped
   * with `ring_mask` on access.
   */
  struct ring_buffer_t {
    std::uint32_t magic {shm_magic};  ///< Validation magic ('LUMI').
    std::uint32_t version {shm_version};  ///< Layout version number.
    std::uint32_t format_sample_rate {sample_rate};  ///< Stream sample rate in hertz.
    std::uint32_t capacity {static_cast<std::uint32_t>(ring_capacity)};  ///< Ring capacity in samples.
    std::atomic<std::uint32_t> active {0};  ///< Non-zero while a client microphone stream is active.

    alignas(64) std::atomic<std::uint32_t> write_index {0};  ///< Monotonic producer write cursor.
    alignas(64) std::atomic<std::uint32_t> read_index {0};  ///< Monotonic consumer read cursor.
    alignas(64) std::array<std::int16_t, ring_capacity> samples {};  ///< Circular mono int16 PCM sample storage.

    /**
     * @brief Initialize header fields and clear indices and sample storage.
     */
    void init() noexcept;

    /**
     * @brief Return the number of unread samples currently available in the ring.
     *
     * @return Sample count clamped to `ring_capacity`.
     */
    [[nodiscard]] std::uint32_t available() const noexcept;

    /**
     * @brief Push mono int16 PCM samples into the ring, dropping oldest if `high_water` is exceeded.
     *
     * @param pcm Input samples to append.
     * @return Number of oldest samples dropped to keep buffered latency within `high_water`.
     */
    std::size_t write(std::span<const std::int16_t> pcm) noexcept;
  };

  static_assert(std::is_standard_layout_v<ring_buffer_t>, "ring_buffer_t must be standard layout for shared memory");

  /**
   * @brief Summary of one real-time read operation from `servo_reader_t::read`.
   */
  struct read_result_t {
    std::size_t valid_frames {0};  ///< Output frames synthesized from ring samples.
    std::size_t silence_frames {0};  ///< Output frames zero-filled due to underrun or inactive stream.
    double rate {1.0};  ///< Resampling rate used for this read call.
  };

  /**
   * @brief Compute the proportional clock-drift servo resampling rate for a given buffer fill level.
   *
   * Returns `1.0` when `available` is within `dead_band` of `target_level`, and
   * otherwise steers proportionally using `servo_gain`, clamped to `[min_rate, max_rate]`.
   *
   * @param available Current unread sample count in the ring.
   * @return Resampling rate in `[min_rate, max_rate]`.
   */
  [[nodiscard]] double compute_servo_rate(std::uint32_t available) noexcept;

  /**
   * @brief Real-time safe reader with linear-interpolation clock-drift servo resampling.
   *
   * Performs zero allocations, zero locks, and zero syscalls so it can run directly
   * inside CoreAudio's `IOProc`. Converts `int16_t` ring samples to normalized `float`
   * samples in `[-1.0f, 1.0f]` and outputs silence (`0.0f`) on underrun or inactive stream.
   */
  class servo_reader_t {
  public:
    /**
     * @brief Read and resample `out.size()` mono float frames from the ring buffer.
     *
     * @param ring Shared ring buffer to consume from.
     * @param out Destination buffer for normalized `[-1.0f, 1.0f]` float samples.
     * @return Counts of valid and silence frames produced, plus the applied rate.
     */
    read_result_t read(ring_buffer_t &ring, std::span<float> out) noexcept;

    /**
     * @brief Reset fractional phase and last rate to their initial state.
     */
    void reset() noexcept;

    /**
     * @brief Return the resampling rate used on the most recent `read()` call.
     *
     * @return Last resampling rate.
     */
    [[nodiscard]] double last_rate() const noexcept;

    /**
     * @brief Return the current fractional sample phase in `[0.0, 1.0)`.
     *
     * @return Fractional phase offset.
     */
    [[nodiscard]] double phase() const noexcept;

  private:
    double phase_ {0.0};  ///< Fractional sample offset past the current integer read cursor.
    double last_rate_ {1.0};  ///< Most recently computed resampling rate.
  };

}  // namespace platf::macos::mic_ring
