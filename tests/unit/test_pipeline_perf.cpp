/**
 * @file tests/unit/test_pipeline_perf.cpp
 * @brief Tests for the per-stage timings of the capture-to-broadcast pipeline.
 */

// test includes
#include "../tests_common.h"

// standard includes
#include <chrono>
#include <thread>

// local includes
#include <src/pipeline_perf.h>

using namespace std::literals;

namespace {
  /**
   * @brief Statistics of one stage from a snapshot.
   *
   * @param stats Snapshot to read.
   * @param stage Stage to read.
   * @return Statistics recorded for that stage.
   */
  video::stage_stats_t stage_of(const video::pipeline_stats_t &stats, video::pipeline_stage_e stage) {
    return stats[static_cast<std::size_t>(stage)];
  }
}  // namespace

TEST(PipelineStageNameTests, NamesEveryStage) {
  EXPECT_EQ(video::pipeline_stage_count, 4U);
  EXPECT_EQ(video::pipeline_stage_name(video::pipeline_stage_e::CAPTURE_TO_ENCODE), "capture_to_encode"sv);
  EXPECT_EQ(video::pipeline_stage_name(video::pipeline_stage_e::CONVERT), "convert"sv);
  EXPECT_EQ(video::pipeline_stage_name(video::pipeline_stage_e::ENCODE), "encode"sv);
  EXPECT_EQ(video::pipeline_stage_name(video::pipeline_stage_e::CAPTURE_TO_BROADCAST), "capture_to_broadcast"sv);
}

TEST(PipelineStageNameTests, NamesAValueOutsideTheEnumeration) {
  EXPECT_EQ(video::pipeline_stage_name(video::pipeline_stage_e::COUNT), "unknown"sv);
}

TEST(PipelinePerfTests, ReportsEveryStageEmptyBeforeAnySample) {
  video::pipeline_perf_t perf;

  for (const auto &stats : perf.snapshot()) {
    EXPECT_DOUBLE_EQ(stats.min_ms, 0.0);
    EXPECT_DOUBLE_EQ(stats.max_ms, 0.0);
    EXPECT_DOUBLE_EQ(stats.avg_ms, 0.0);
    EXPECT_EQ(stats.samples, 0U);
  }
}

TEST(PipelinePerfTests, ReportsTheExtremesAndTheAverageOfOneStage) {
  video::pipeline_perf_t perf;

  perf.record(video::pipeline_stage_e::ENCODE, 10ms);
  perf.record(video::pipeline_stage_e::ENCODE, 30ms);
  perf.record(video::pipeline_stage_e::ENCODE, 20ms);

  const auto stats = stage_of(perf.snapshot(), video::pipeline_stage_e::ENCODE);
  EXPECT_DOUBLE_EQ(stats.min_ms, 10.0);
  EXPECT_DOUBLE_EQ(stats.max_ms, 30.0);
  EXPECT_DOUBLE_EQ(stats.avg_ms, 20.0);
  EXPECT_EQ(stats.samples, 3U);
}

TEST(PipelinePerfTests, KeepsTheExtremesOfEarlierSamples) {
  video::pipeline_perf_t perf;

  perf.record(video::pipeline_stage_e::ENCODE, 4ms);
  perf.record(video::pipeline_stage_e::ENCODE, 2ms);

  const auto stats = stage_of(perf.snapshot(), video::pipeline_stage_e::ENCODE);
  EXPECT_DOUBLE_EQ(stats.min_ms, 2.0);
  EXPECT_DOUBLE_EQ(stats.max_ms, 4.0);
  EXPECT_DOUBLE_EQ(stats.avg_ms, 3.0);
  EXPECT_EQ(stats.samples, 2U);
}

TEST(PipelinePerfTests, LeavesStagesThatWereNeverRecordedEmpty) {
  video::pipeline_perf_t perf;

  perf.record(video::pipeline_stage_e::CAPTURE_TO_ENCODE, 5ms);
  perf.record(video::pipeline_stage_e::CAPTURE_TO_BROADCAST, 40ms);

  const auto stats = perf.snapshot();
  EXPECT_EQ(stage_of(stats, video::pipeline_stage_e::CAPTURE_TO_ENCODE).samples, 1U);
  EXPECT_EQ(stage_of(stats, video::pipeline_stage_e::CAPTURE_TO_BROADCAST).samples, 1U);
  EXPECT_EQ(stage_of(stats, video::pipeline_stage_e::CONVERT).samples, 0U);
  EXPECT_EQ(stage_of(stats, video::pipeline_stage_e::ENCODE).samples, 0U);
}

TEST(PipelinePerfTests, ReportsANegativeDurationAsZero) {
  video::pipeline_perf_t perf;

  perf.record(video::pipeline_stage_e::ENCODE, -5ms);

  const auto stats = stage_of(perf.snapshot(), video::pipeline_stage_e::ENCODE);
  EXPECT_DOUBLE_EQ(stats.min_ms, 0.0);
  EXPECT_DOUBLE_EQ(stats.max_ms, 0.0);
  EXPECT_DOUBLE_EQ(stats.avg_ms, 0.0);
  EXPECT_EQ(stats.samples, 1U);
}

TEST(PipelinePerfTests, SharesOneAggregateAcrossCallers) {
  const auto before = stage_of(video::pipeline_perf().snapshot(), video::pipeline_stage_e::ENCODE).samples;

  video::pipeline_perf().record(video::pipeline_stage_e::ENCODE, 1ms);

  const auto after = stage_of(video::pipeline_perf().snapshot(), video::pipeline_stage_e::ENCODE).samples;
  EXPECT_EQ(after, before + 1);
  EXPECT_EQ(&video::pipeline_perf(), &video::pipeline_perf());
}

TEST(PipelinePerfTests, CountsEverySampleFromEveryThread) {
  video::pipeline_perf_t perf;
  constexpr std::size_t samples_per_thread = 50;

  const auto record = [&perf]() {
    for (std::size_t sample = 0; sample < samples_per_thread; ++sample) {
      perf.record(video::pipeline_stage_e::ENCODE, 1ms);
    }
  };

  {
    // Both recorders must finish before the count is read, so they are joined with the scope.
    std::jthread first {record};
    std::jthread second {record};
  }

  EXPECT_EQ(stage_of(perf.snapshot(), video::pipeline_stage_e::ENCODE).samples, 2 * samples_per_thread);
}
