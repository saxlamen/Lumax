/**
 * @file tests/unit/platform/macos/test_mic_ring.cpp
 * @brief Unit tests for the macOS virtual microphone lock-free ring buffer and servo resampler.
 */

#ifdef __APPLE__
  // test includes
  #include "../../../tests_common.h"

  // standard includes
  #include <algorithm>
  #include <array>
  #include <cmath>
  #include <cstdint>
  #include <numeric>
  #include <vector>

  // local includes
  #include "src/platform/macos/mic_ring.h"

namespace {
  namespace mr = platf::macos::mic_ring;

  /**
   * @brief Build a deterministic ascending int16_t ramp for roundtrip verification.
   *
   * @param count Number of samples to generate.
   * @param start Starting sample value.
   * @return Generated sample vector.
   */
  std::vector<std::int16_t> make_ramp(std::size_t count, std::int16_t start = 0) {
    std::vector<std::int16_t> data(count);
    for (std::size_t i = 0; i < count; ++i) {
      data[i] = static_cast<std::int16_t>(start + static_cast<std::int16_t>(i));
    }
    return data;
  }
}  // namespace

TEST(MicRingTests, InitResetsHeaderIndicesAndSamples) {
  mr::ring_buffer_t ring;
  ring.samples.fill(1234);
  ring.write_index.store(500);
  ring.read_index.store(100);
  ring.active.store(1);

  ring.init();

  EXPECT_EQ(ring.magic, mr::shm_magic);
  EXPECT_EQ(ring.version, mr::shm_version);
  EXPECT_EQ(ring.format_sample_rate, mr::sample_rate);
  EXPECT_EQ(ring.capacity, mr::ring_capacity);
  EXPECT_EQ(ring.active.load(), 0u);
  EXPECT_EQ(ring.available(), 0u);
  EXPECT_EQ(ring.samples[0], 0);
  EXPECT_EQ(ring.samples[mr::ring_capacity - 1], 0);
}

TEST(MicRingTests, BasicWriteReadRoundtripAndInt16ToFloatConversion) {
  mr::ring_buffer_t ring;
  ring.init();
  ring.active.store(1);

  // Fill to target_level so servo rate is exactly 1.0 (1:1 passthrough).
  std::vector<std::int16_t> input(mr::target_level, 0);
  input[0] = -32768;
  input[1] = 0;
  input[2] = 32767;
  input[3] = 16384;
  input[4] = -16384;

  EXPECT_EQ(ring.write(input), 0u);
  EXPECT_EQ(ring.available(), mr::target_level);

  mr::servo_reader_t reader;
  std::array<float, 5> out {};
  const auto result = reader.read(ring, out);

  EXPECT_EQ(result.valid_frames, 5u);
  EXPECT_EQ(result.silence_frames, 0u);
  EXPECT_DOUBLE_EQ(result.rate, 1.0);
  EXPECT_FLOAT_EQ(out[0], -1.0f);
  EXPECT_FLOAT_EQ(out[1], 0.0f);
  EXPECT_NEAR(out[2], 32767.0f / 32768.0f, 1e-6f);
  EXPECT_FLOAT_EQ(out[3], 0.5f);
  EXPECT_FLOAT_EQ(out[4], -0.5f);
  EXPECT_EQ(ring.available(), mr::target_level - 5);
}

TEST(MicRingTests, InactiveStreamAndUnderrunOutputSilenceCleanly) {
  mr::ring_buffer_t ring;
  ring.init();
  mr::servo_reader_t reader;

  // Even with buffered samples, inactive stream outputs silence and preserves samples.
  const auto samples = make_ramp(100, 1000);
  ring.write(samples);

  std::array<float, 64> out {};
  out.fill(0.75f);
  auto result = reader.read(ring, out);
  EXPECT_EQ(result.valid_frames, 0u);
  EXPECT_EQ(result.silence_frames, 64u);
  EXPECT_TRUE(std::all_of(out.begin(), out.end(), [](float v) {
    return v == 0.0f;
  }));
  EXPECT_EQ(ring.available(), 100u);

  // Activate stream and drain completely, triggering partial underrun.
  ring.active.store(1);
  std::array<float, 150> big_out {};
  big_out.fill(0.5f);
  result = reader.read(ring, big_out);

  // Servo rate < 1.0 when avail=100 < target=960, so ~100 or 101 output frames before underrun.
  EXPECT_GT(result.valid_frames, 0u);
  EXPECT_EQ(result.valid_frames + result.silence_frames, big_out.size());
  EXPECT_GT(result.silence_frames, 0u);
  EXPECT_EQ(ring.available(), 0u);
  EXPECT_DOUBLE_EQ(reader.phase(), 0.0);
  for (std::size_t i = result.valid_frames; i < big_out.size(); ++i) {
    EXPECT_FLOAT_EQ(big_out[i], 0.0f);
  }

  // Subsequent read on empty ring outputs full silence.
  out.fill(0.25f);
  result = reader.read(ring, out);
  EXPECT_EQ(result.valid_frames, 0u);
  EXPECT_EQ(result.silence_frames, 64u);
  EXPECT_TRUE(std::all_of(out.begin(), out.end(), [](float v) {
    return v == 0.0f;
  }));
}

TEST(MicRingTests, HighWaterOverflowDropsOldestSamplesToBoundLatency) {
  mr::ring_buffer_t ring;
  ring.init();
  ring.active.store(1);

  // Write 2000 samples, then another 2000 samples -> total 4000 > high_water (2880).
  const auto first = make_ramp(2000, 0);
  const auto second = make_ramp(2000, 2000);

  EXPECT_EQ(ring.write(first), 0u);
  EXPECT_EQ(ring.available(), 2000u);

  const std::size_t dropped = ring.write(second);
  EXPECT_EQ(dropped, 4000u - mr::high_water);
  EXPECT_EQ(ring.available(), mr::high_water);

  // Verify the oldest samples (0..1119) were dropped and sample 1120 is first.
  mr::servo_reader_t reader;
  std::array<float, 4> out {};
  reader.read(ring, out);
  EXPECT_NEAR(out[0], 1120.0f / 32768.0f, 1e-6f);

  // Single write larger than high_water keeps only the newest high_water samples.
  ring.init();
  ring.active.store(1);
  const auto huge = make_ramp(3500, 100);
  const std::size_t dropped_huge = ring.write(huge);
  EXPECT_EQ(dropped_huge, 3500u - mr::high_water);
  EXPECT_EQ(ring.available(), mr::high_water);

  reader.reset();
  reader.read(ring, out);
  const std::int16_t expected_first = static_cast<std::int16_t>(100 + (3500 - mr::high_water));
  EXPECT_NEAR(out[0], static_cast<float>(expected_first) / 32768.0f, 1e-6f);
}

TEST(MicRingTests, ServoRateDeadBandAndClamping) {
  // Inside dead_band [960 - 24, 960 + 24] -> rate is exactly 1.0.
  EXPECT_DOUBLE_EQ(mr::compute_servo_rate(mr::target_level), 1.0);
  EXPECT_DOUBLE_EQ(mr::compute_servo_rate(mr::target_level - mr::dead_band), 1.0);
  EXPECT_DOUBLE_EQ(mr::compute_servo_rate(mr::target_level + mr::dead_band), 1.0);

  // Just outside dead_band -> proportional steering within (0.995, 1.005).
  const double below_rate = mr::compute_servo_rate(mr::target_level - mr::dead_band - 1);
  EXPECT_LT(below_rate, 1.0);
  EXPECT_GT(below_rate, mr::min_rate);

  const double above_rate = mr::compute_servo_rate(mr::target_level + mr::dead_band + 1);
  EXPECT_GT(above_rate, 1.0);
  EXPECT_LT(above_rate, mr::max_rate);

  // Far below / far above target -> clamped to [0.995, 1.005].
  EXPECT_DOUBLE_EQ(mr::compute_servo_rate(0), mr::min_rate);
  EXPECT_DOUBLE_EQ(mr::compute_servo_rate(mr::high_water), mr::max_rate);
}

TEST(MicRingTests, ServoLinearInterpolationTracksFractionalPhase) {
  mr::ring_buffer_t ring;
  ring.init();
  ring.active.store(1);

  // Fill to high_water (2880) so rate clamps to 1.005 (+0.5%).
  const auto ramp = make_ramp(mr::high_water, 0);
  ring.write(ramp);

  mr::servo_reader_t reader;
  std::array<float, 100> out {};
  const auto result = reader.read(ring, out);

  EXPECT_EQ(result.valid_frames, 100u);
  EXPECT_DOUBLE_EQ(result.rate, mr::max_rate);
  // After 100 output samples at 1.005, phase = 100.5 -> consumed 100 samples, phase_ = 0.5.
  EXPECT_EQ(ring.available(), mr::high_water - 100);
  EXPECT_NEAR(reader.phase(), 0.5, 1e-9);
  // Sample 0 at phase 0.0 -> ramp[0] = 0.
  EXPECT_FLOAT_EQ(out[0], 0.0f);
  // Sample 1 at phase 1.005 -> linear interp between ramp[1]=1 and ramp[2]=2.
  EXPECT_NEAR(out[1], 1.005f / 32768.0f, 1e-6f);
}

TEST(MicRingTests, WrapAroundAcrossRingBoundaryAnd32BitCounters) {
  mr::ring_buffer_t ring;
  ring.init();
  ring.active.store(1);

  mr::servo_reader_t reader;
  const std::size_t chunk = mr::target_level;  // 960 samples
  std::vector<float> out(chunk);

  // Advance through > 3 * ring_capacity to wrap around the 8192-sample buffer multiple times.
  std::int16_t next_val = 0;
  for (int iter = 0; iter < 30; ++iter) {
    const auto in = make_ramp(chunk, next_val);
    next_val = static_cast<std::int16_t>(next_val + static_cast<std::int16_t>(chunk));

    EXPECT_EQ(ring.write(in), 0u);
    const auto result = reader.read(ring, out);
    EXPECT_EQ(result.valid_frames, chunk);
    EXPECT_DOUBLE_EQ(result.rate, 1.0);
    EXPECT_NEAR(out[0], static_cast<float>(in[0]) / 32768.0f, 1e-6f);
    EXPECT_NEAR(out[chunk - 1], static_cast<float>(in[chunk - 1]) / 32768.0f, 1e-6f);
  }

  // Also test uint32_t monotonic index wrap-around near UINT32_MAX.
  ring.init();
  ring.active.store(1);
  const std::uint32_t near_max = 0xFFFFFF00u;
  ring.write_index.store(near_max);
  ring.read_index.store(near_max);

  const auto wrap_in = make_ramp(mr::target_level, 500);
  EXPECT_EQ(ring.write(wrap_in), 0u);
  EXPECT_EQ(ring.available(), mr::target_level);

  reader.reset();
  const auto wrap_res = reader.read(ring, out);
  EXPECT_EQ(wrap_res.valid_frames, mr::target_level);
  EXPECT_NEAR(out[0], 500.0f / 32768.0f, 1e-6f);
  EXPECT_EQ(ring.available(), 0u);
}
#endif
