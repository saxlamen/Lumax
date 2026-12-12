/**
 * @file src/pipeline_perf.h
 * @brief Declarations for the per-stage timings of the capture-to-broadcast pipeline.
 */
#pragma once

// standard includes
#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <mutex>
#include <string_view>

namespace video {

  /**
   * @brief Stages of the frame pipeline, measured between capture and fan-out.
   *
   * Every encoder blocks on each frame it submits, so one frame is in flight at a time and the
   * only waiting in front of an encoder is the time a captured frame spends queued for an encoder
   * to take it. CAPTURE_TO_BROADCAST is the total those parts add up to, minus the wait for the
   * encoded packet to reach fan-out; it is the same interval Moonlight reports as the host
   * processing latency.
   */
  enum class pipeline_stage_e : std::uint8_t {
    CAPTURE_TO_ENCODE,  ///< Capture timestamp to the moment an encoder took the captured frame.
    CONVERT,  ///< Encoder conversion of the captured image, a retain on hardware encoders.
    ENCODE,  ///< Blocking encoder call, from conversion to the encoded packet.
    CAPTURE_TO_BROADCAST,  ///< Capture timestamp to the moment fan-out took the encoded packet.
    COUNT,  ///< Number of stages; always last.
  };

  /**
   * @brief Number of pipeline stages.
   */
  constexpr std::size_t pipeline_stage_count = static_cast<std::size_t>(pipeline_stage_e::COUNT);

  /**
   * @brief Name of one stage, used as the key of its reported statistics.
   *
   * @param stage Stage to name.
   * @return Snake-case name of the stage, or "unknown" for a value outside the enumeration.
   */
  constexpr std::string_view pipeline_stage_name(pipeline_stage_e stage) {
    switch (stage) {
      case pipeline_stage_e::CAPTURE_TO_ENCODE:
        return "capture_to_encode";
      case pipeline_stage_e::CONVERT:
        return "convert";
      case pipeline_stage_e::ENCODE:
        return "encode";
      case pipeline_stage_e::CAPTURE_TO_BROADCAST:
        return "capture_to_broadcast";
      case pipeline_stage_e::COUNT:
        break;
    }

    return "unknown";
  }

  /**
   * @brief Aggregated timing of one pipeline stage.
   */
  struct stage_stats_t {
    double min_ms {};  ///< Shortest observed duration.
    double max_ms {};  ///< Longest observed duration.
    double avg_ms {};  ///< Mean of the observed durations.
    std::uint64_t samples {};  ///< Number of observed durations, zero when nothing was measured.
  };

  /**
   * @brief Statistics of every pipeline stage, indexed by pipeline_stage_e.
   */
  using pipeline_stats_t = std::array<stage_stats_t, pipeline_stage_count>;

  /**
   * @brief Min, max, and average of every pipeline stage across the frames the host encoded.
   *
   * Encode threads record and any thread may read, so the samples are guarded by a mutex. The
   * aggregates accumulate for the lifetime of the process: no stream resets them, so the reported
   * maximum keeps the worst frame the host has encoded and the sample count says how many frames
   * the average covers.
   */
  class pipeline_perf_t {
  public:
    /**
     * @brief Record the elapsed time of one stage.
     *
     * @param stage Stage the elapsed time belongs to.
     * @param elapsed Duration of the stage; a negative duration is recorded as zero.
     */
    void record(pipeline_stage_e stage, std::chrono::nanoseconds elapsed) {
      // A steady clock cannot run backwards, but a capture timestamp derived from a media clock
      // can land after the moment its frame was taken. Record such a sample as zero rather than
      // let a negative duration pull the average down.
      const auto sampled = elapsed < std::chrono::nanoseconds {} ? std::chrono::nanoseconds {} : elapsed;
      const auto ms = std::chrono::duration<double, std::milli>(sampled).count();

      std::lock_guard lock {mutex};
      auto &stats = stats_[static_cast<std::size_t>(stage)];

      stats.min_ms = stats.samples == 0 ? ms : std::min(stats.min_ms, ms);
      stats.max_ms = std::max(stats.max_ms, ms);
      stats.avg_ms = (stats.avg_ms * stats.samples + ms) / (stats.samples + 1);
      ++stats.samples;
    }

    /**
     * @brief Copy the statistics of every stage.
     *
     * @return Min, max, and average per stage as of this call.
     */
    pipeline_stats_t snapshot() const {
      std::lock_guard lock {mutex};
      return stats_;
    }

  private:
    pipeline_stats_t stats_ {};  ///< Aggregates per stage, guarded by mutex.
    mutable std::mutex mutex;  ///< Guards stats_.
  };

  /**
   * @brief The pipeline statistics every stream on this host records into.
   *
   * @return Aggregate shared by the encode threads and by any thread that reports them.
   */
  inline pipeline_perf_t &pipeline_perf() {
    static pipeline_perf_t instance;
    return instance;
  }

}  // namespace video
