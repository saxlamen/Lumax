/**
 * @file tests/unit/test_mic_stream.cpp
 * @brief Verify the host-side client microphone receive path.
 */

// test includes
#include "../tests_common.h"

// standard includes
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

// lib includes
#include <opus/opus.h>

// local includes
#include <src/mic_stream.h>
#include <src/stream.h>

namespace {
  /**
   * @brief Encode mono PCM into one Opus packet at the client's settings.
   *
   * @param pcm Mono signed 16-bit samples to encode.
   * @param sample_rate Encoder sample rate the client device reports.
   * @return Bare Opus packet bytes.
   */
  std::vector<std::uint8_t> encode_opus(const std::vector<std::int16_t> &pcm, int sample_rate) {
    int create_error = OPUS_OK;
    OpusEncoder *encoder = opus_encoder_create(sample_rate, 1, OPUS_APPLICATION_VOIP, &create_error);
    std::vector<std::uint8_t> packet;
    if (encoder && create_error == OPUS_OK) {
      opus_encoder_ctl(encoder, OPUS_SET_BITRATE(64000));
      opus_encoder_ctl(encoder, OPUS_SET_COMPLEXITY(5));
      packet.resize(4000);
      const int bytes = opus_encode(encoder, pcm.data(), static_cast<int>(pcm.size()), packet.data(), static_cast<opus_int32>(packet.size()));
      opus_encoder_destroy(encoder);
      if (bytes > 0) {
        packet.resize(static_cast<std::size_t>(bytes));
      }
      else {
        packet.clear();
      }
    }
    else if (encoder) {
      opus_encoder_destroy(encoder);
    }

    return packet;
  }

  /**
   * @brief Generate a mono sine tone for decode verification.
   *
   * @param sample_rate Sample rate of the generated samples.
   * @param count Number of samples to generate.
   * @param frequency_hz Tone frequency.
   * @return Signed 16-bit samples at 0.8 full scale.
   */
  std::vector<std::int16_t> sine_tone(int sample_rate, std::size_t count, double frequency_hz) {
    std::vector<std::int16_t> samples(count);
    for (std::size_t index = 0; index < count; ++index) {
      const auto phase = 2.0 * M_PI * frequency_hz * static_cast<double>(index) / sample_rate;
      samples[index] = static_cast<std::int16_t>(std::round(0.8 * 32767.0 * std::sin(phase)));
    }

    return samples;
  }

  /**
   * @brief Build one client microphone datagram: a 12-byte header plus payload.
   *
   * @param sequence_number Packet sequence number.
   * @param timestamp_ms Capture timestamp in milliseconds.
   * @param payload Opus packet bytes appended after the header.
   * @param packet_type packetType byte, overridden to exercise rejection.
   * @return Datagram bytes with little-endian multi-byte fields.
   */
  std::vector<std::uint8_t> make_datagram(
    std::uint16_t sequence_number,
    std::uint32_t timestamp_ms,
    std::span<const std::uint8_t> payload,
    std::uint8_t packet_type = mic_stream::packet_type
  ) {
    std::vector<std::uint8_t> datagram;
    datagram.reserve(mic_stream::header_size + payload.size());
    datagram.push_back(0x80);
    datagram.push_back(packet_type);
    datagram.push_back(static_cast<std::uint8_t>(sequence_number & 0xFF));
    datagram.push_back(static_cast<std::uint8_t>(sequence_number >> 8));
    for (int byte_index = 0; byte_index < 4; ++byte_index) {
      datagram.push_back(static_cast<std::uint8_t>((timestamp_ms >> (8 * byte_index)) & 0xFF));
    }
    for (int byte_index = 0; byte_index < 4; ++byte_index) {
      datagram.push_back(static_cast<std::uint8_t>((0x12345678u >> (8 * byte_index)) & 0xFF));
    }
    datagram.insert(datagram.end(), payload.begin(), payload.end());

    return datagram;
  }

  /**
   * @brief Consumer that keeps every frame it receives for comparison.
   */
  class recording_consumer_t: public mic_stream::consumer_t {
  public:
    /**
     * @brief Copy one delivered frame into the recorded list.
     *
     * @param frame Mono 48 kHz samples to record.
     */
    void on_audio_frame(std::span<const std::int16_t> frame) override {
      frames.emplace_back(frame.begin(), frame.end());
    }

    std::vector<std::vector<std::int16_t>> frames;  ///< Every delivered frame, in delivery order.
  };

  /**
   * @brief Normalized correlation between two equal-length signals.
   *
   * @param left First signal.
   * @param right Second signal.
   * @return Correlation in [-1, 1], or 0 for mismatched lengths or zero energy.
   */
  double correlation(std::span<const std::int16_t> left, std::span<const std::int16_t> right) {
    if (left.size() != right.size() || left.empty()) {
      return 0.0;
    }

    double left_sum = 0.0;
    double right_sum = 0.0;
    double cross_sum = 0.0;
    for (std::size_t index = 0; index < left.size(); ++index) {
      left_sum += left[index] * left[index];
      right_sum += right[index] * right[index];
      cross_sum += static_cast<double>(left[index]) * right[index];
    }

    if (left_sum == 0.0 || right_sum == 0.0) {
      return 0.0;
    }

    return cross_sum / std::sqrt(left_sum * right_sum);
  }
}  // namespace

/**
 * @brief The twelve-byte header decodes every field from little-endian wire bytes.
 */
TEST(MicStreamHeaderTests, ParseLittleEndianHeaderFields) {
  const std::vector<std::uint8_t> payload {1, 2, 3};
  const auto datagram = make_datagram(0x1234, 0xABCDEF01, payload);

  mic_stream::packet_header_t header;
  ASSERT_TRUE(mic_stream::parse_packet_header(datagram, header));

  EXPECT_EQ(header.flags, 0x80);
  EXPECT_EQ(header.packet_type, mic_stream::packet_type);
  EXPECT_EQ(header.sequence_number, 0x1234);
  EXPECT_EQ(header.timestamp_ms, 0xABCDEF01u);
  EXPECT_EQ(header.ssrc, 0x12345678u);
}

/**
 * @brief The fixed header size, packet type and port offset keep their settled values.
 */
TEST(MicStreamHeaderTests, ConstantsMatchTheNegotiatedProtocol) {
  EXPECT_EQ(mic_stream::header_size, 12u);
  EXPECT_EQ(mic_stream::packet_type, 0x61);
  EXPECT_EQ(stream::MIC_STREAM_PORT, 12);
  EXPECT_EQ(stream::AUDIO_STREAM_PORT, 11);
  EXPECT_EQ(stream::VIDEO_STREAM_PORT, 9);
  EXPECT_EQ(stream::CONTROL_PORT, 10);
}

/**
 * @brief Short datagrams and foreign packet types are rejected without decoding.
 */
TEST(MicStreamHeaderTests, RejectsShortDatagramAndForeignPacketType) {
  const std::vector<std::uint8_t> payload {1, 2, 3};
  const auto datagram = make_datagram(1, 20, payload);

  mic_stream::packet_header_t header;
  EXPECT_FALSE(mic_stream::parse_packet_header({datagram.data(), datagram.size() - 1}, header));
  EXPECT_FALSE(mic_stream::parse_packet_header({}, header));

  const auto foreign = make_datagram(1, 20, payload, 0x62);
  EXPECT_FALSE(mic_stream::parse_packet_header(foreign, header));
}

/**
 * @brief A 20 ms packet decodes to exactly one mono 48 kHz frame.
 */
TEST(MicStreamOpusTests, DecodesTwentyMillisecondPacketToMonoFrame) {
  const auto pcm = sine_tone(48000, 960, 1000.0);
  const auto packet = encode_opus(pcm, 48000);
  ASSERT_FALSE(packet.empty());

  mic_stream::opus_decoder_t decoder;
  ASSERT_TRUE(decoder.valid());

  std::vector<std::int16_t> samples;
  const int decoded = decoder.decode(packet.data(), packet.size(), samples);
  ASSERT_EQ(decoded, 960);
  ASSERT_EQ(samples.size(), mic_stream::frame_samples);

  // Opus VOIP at 64 kbps keeps a clean tone intact enough to correlate strongly.
  EXPECT_GT(correlation(samples, pcm), 0.5);
}

/**
 * @brief The decoder output rate is chosen by the host: a 16 kHz encoder still decodes to 48 kHz mono.
 */
TEST(MicStreamOpusTests, DecodesSixtyMillisecondPacketTo48kRegardlessOfEncoderRate) {
  // 960 samples at 16 kHz is a 60 ms packet; at 48 kHz output it must decode to 2880 samples.
  const auto pcm = sine_tone(16000, 960, 1000.0);
  const auto packet = encode_opus(pcm, 16000);
  ASSERT_FALSE(packet.empty());

  mic_stream::opus_decoder_t decoder;
  ASSERT_TRUE(decoder.valid());

  std::vector<std::int16_t> samples;
  const int decoded = decoder.decode(packet.data(), packet.size(), samples);
  ASSERT_EQ(decoded, 2880);
  ASSERT_EQ(samples.size(), 2880u);
  EXPECT_GT(correlation(samples, pcm), 0.5);
}

/**
 * @brief A null packet conceals exactly one 20 ms frame.
 */
TEST(MicStreamOpusTests, ConcealsMissingFrame) {
  const auto pcm = sine_tone(48000, 960, 1000.0);
  const auto packet = encode_opus(pcm, 48000);
  ASSERT_FALSE(packet.empty());

  mic_stream::opus_decoder_t decoder;
  ASSERT_TRUE(decoder.valid());

  std::vector<std::int16_t> samples;
  ASSERT_EQ(decoder.decode(packet.data(), packet.size(), samples), 960);
  ASSERT_EQ(decoder.decode(nullptr, 0, samples), static_cast<int>(mic_stream::frame_samples));
  ASSERT_EQ(samples.size(), mic_stream::frame_samples);

  // The concealed frame keeps the previous frame's energy rather than going silent.
  double energy = 0.0;
  for (const auto sample : samples) {
    energy += static_cast<double>(sample) * sample;
  }
  EXPECT_GT(energy, 0.0);
}

/**
 * @brief The receiver buffers two frames before delivering the first packet.
 */
TEST(MicStreamReceiverTests, BuffersTwoFramesBeforeFirstDelivery) {
  const auto pcm = sine_tone(48000, 960, 1000.0);
  const auto packet = encode_opus(pcm, 48000);
  ASSERT_FALSE(packet.empty());

  mic_stream::receiver_t receiver;
  recording_consumer_t consumer;
  receiver.set_consumer(&consumer);

  for (std::uint16_t sequence = 0; sequence < 5; ++sequence) {
    ASSERT_TRUE(receiver.ingest(make_datagram(sequence, sequence * 20, packet)));
  }

  // The anchor sits two frames past the start, so the first delivery needs three ticks.
  EXPECT_FALSE(receiver.run_playout());
  EXPECT_FALSE(receiver.run_playout());
  ASSERT_TRUE(receiver.run_playout());
  ASSERT_EQ(consumer.frames.size(), 1u);

  for (int tick = 0; tick < 4; ++tick) {
    ASSERT_TRUE(receiver.run_playout());
  }
  ASSERT_EQ(consumer.frames.size(), 5u);

  const auto stats = receiver.take_stats();
  EXPECT_EQ(stats.accepted, 5u);
  EXPECT_EQ(stats.frames_delivered, 5u);
  EXPECT_EQ(stats.frames_discarded, 0u);
}

/**
 * @brief Delivered frames follow the sequence order of the packets.
 */
TEST(MicStreamReceiverTests, DeliversFramesInSequenceOrder) {
  mic_stream::receiver_t receiver;
  recording_consumer_t consumer;
  receiver.set_consumer(&consumer);

  std::vector<std::int16_t> expected;
  for (std::uint16_t sequence = 0; sequence < 5; ++sequence) {
    // Each packet carries the same tone, so the concatenation test below is phase-tolerant.
    const auto pcm = sine_tone(48000, 960, 440.0 + 40.0 * sequence);
    const auto packet = encode_opus(pcm, 48000);
    ASSERT_FALSE(packet.empty());
    expected.insert(expected.end(), pcm.begin(), pcm.end());
    ASSERT_TRUE(receiver.ingest(make_datagram(sequence, sequence * 20, packet)));
  }

  for (int tick = 0; tick < 9; ++tick) {
    EXPECT_TRUE(receiver.run_playout());
  }

  ASSERT_EQ(consumer.frames.size(), 5u);
  std::vector<std::int16_t> delivered;
  for (const auto &frame : consumer.frames) {
    ASSERT_EQ(frame.size(), mic_stream::frame_samples);
    delivered.insert(delivered.end(), frame.begin(), frame.end());
  }

  // The codec delay shifts the decoded stream slightly; the correlation stays high
  // when the delivery order matches the send order and collapses when it does not.
  EXPECT_GT(correlation(delivered, expected), 0.7);
}

/**
 * @brief Duplicate sequence numbers and foreign packet types never enter the timeline.
 */
TEST(MicStreamReceiverTests, RejectsDuplicatesAndForeignPacketTypes) {
  const auto pcm = sine_tone(48000, 960, 1000.0);
  const auto packet = encode_opus(pcm, 48000);
  ASSERT_FALSE(packet.empty());

  mic_stream::receiver_t receiver;

  ASSERT_TRUE(receiver.ingest(make_datagram(7, 0, packet)));
  EXPECT_FALSE(receiver.ingest(make_datagram(7, 0, packet)));
  EXPECT_FALSE(receiver.ingest(make_datagram(7, 20, packet, 0x62)));
  EXPECT_FALSE(receiver.ingest(make_datagram(8, 20, {})));

  const auto stats = receiver.take_stats();
  EXPECT_EQ(stats.datagrams, 4u);
  EXPECT_EQ(stats.accepted, 1u);
  EXPECT_EQ(stats.duplicates, 1u);
  EXPECT_EQ(stats.rejected, 2u);
}

/**
 * @brief One missing packet produces exactly one concealed frame at its slot.
 */
TEST(MicStreamReceiverTests, ConcealsOneFrameForASingleMissingPacket) {
  const auto pcm = sine_tone(48000, 960, 1000.0);
  const auto packet = encode_opus(pcm, 48000);
  ASSERT_FALSE(packet.empty());

  mic_stream::receiver_t receiver;
  recording_consumer_t consumer;
  receiver.set_consumer(&consumer);

  ASSERT_TRUE(receiver.ingest(make_datagram(0, 0, packet)));
  ASSERT_TRUE(receiver.ingest(make_datagram(2, 40, packet)));

  // Ticks one and two fill the jitter buffer before the first packet is due.
  EXPECT_FALSE(receiver.run_playout());
  EXPECT_FALSE(receiver.run_playout());
  ASSERT_TRUE(receiver.run_playout());  // packet 0
  ASSERT_TRUE(receiver.run_playout());  // concealed frame for the missing slot
  ASSERT_TRUE(receiver.run_playout());  // packet 2

  ASSERT_EQ(consumer.frames.size(), 3u);
  const auto stats = receiver.take_stats();
  EXPECT_EQ(stats.plc_frames, 1u);
  EXPECT_EQ(stats.frames_delivered, 3u);
}

/**
 * @brief A timestamp jump beyond the discontinuity window re-anchors the timeline.
 */
TEST(MicStreamReceiverTests, ReanchorsOnTimestampJump) {
  const auto pcm = sine_tone(48000, 960, 1000.0);
  const auto packet = encode_opus(pcm, 48000);
  ASSERT_FALSE(packet.empty());

  mic_stream::receiver_t receiver;
  ASSERT_TRUE(receiver.ingest(make_datagram(0, 0, packet)));
  ASSERT_TRUE(receiver.ingest(make_datagram(1, 1000, packet)));

  const auto stats = receiver.take_stats();
  EXPECT_EQ(stats.reanchors, 1u);
  EXPECT_EQ(stats.accepted, 2u);
}

/**
 * @brief Frames produced without a registered consumer are discarded and counted.
 */
TEST(MicStreamReceiverTests, DiscardsFramesWithoutConsumer) {
  const auto pcm = sine_tone(48000, 960, 1000.0);
  const auto packet = encode_opus(pcm, 48000);
  ASSERT_FALSE(packet.empty());

  mic_stream::receiver_t receiver;
  ASSERT_TRUE(receiver.ingest(make_datagram(0, 0, packet)));

  EXPECT_FALSE(receiver.run_playout());
  EXPECT_FALSE(receiver.run_playout());
  ASSERT_TRUE(receiver.run_playout());

  const auto stats = receiver.take_stats();
  EXPECT_EQ(stats.frames_discarded, 1u);
  EXPECT_EQ(stats.frames_delivered, 0u);
}

/**
 * @brief Skipping missed frames drops packets whose window has fully passed.
 */
TEST(MicStreamReceiverTests, SkipPlayoutFramesDropsExpiredPacket) {
  const auto pcm = sine_tone(48000, 960, 1000.0);
  const auto packet = encode_opus(pcm, 48000);
  ASSERT_FALSE(packet.empty());

  mic_stream::receiver_t receiver;
  recording_consumer_t consumer;
  receiver.set_consumer(&consumer);
  ASSERT_TRUE(receiver.ingest(make_datagram(0, 0, packet)));

  // The anchor sits two frames past the start; skipping five frames passes its window.
  receiver.skip_playout_frames(5);
  EXPECT_FALSE(receiver.run_playout());
  EXPECT_TRUE(consumer.frames.empty());
}

/**
 * @brief take_stats returns the accumulated counters and resets them.
 */
TEST(MicStreamReceiverTests, TakeStatsResetsCounters) {
  const auto pcm = sine_tone(48000, 960, 1000.0);
  const auto packet = encode_opus(pcm, 48000);
  ASSERT_FALSE(packet.empty());

  mic_stream::receiver_t receiver;
  ASSERT_TRUE(receiver.ingest(make_datagram(0, 0, packet)));

  EXPECT_EQ(receiver.take_stats().datagrams, 1u);
  const auto reset = receiver.take_stats();
  EXPECT_EQ(reset.datagrams, 0u);
  EXPECT_EQ(reset.accepted, 0u);
}

/**
 * @brief The host receiver is one stable instance shared by every consumer.
 */
TEST(MicStreamReceiverTests, HostReceiverIsStable) {
  EXPECT_EQ(&mic_stream::host_receiver(), &mic_stream::host_receiver());
}