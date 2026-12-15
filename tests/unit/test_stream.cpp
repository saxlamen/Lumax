/**
 * @file tests/unit/test_stream.cpp
 * @brief Test src/stream.*
 */

// test includes
#include "../tests_common.h"

// standard includes
#include <array>
#include <chrono>
#include <cstdint>
#include <fstream>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

// lib includes
#include <opus/opus.h>
#include <rs.h>

// local includes
#include <src/audio.h>
#include <src/config.h>
#include <src/input.h>
#include <src/mic_stream.h>
#include <src/network.h>
#include <src/platform/virtualhid_input.h>
#include <src/rtsp.h>
#include <src/stream.h>
#include <src/utility.h>

namespace stream {
  std::vector<uint8_t> concat_and_insert(uint64_t insert_size, uint64_t slice_size, const std::string_view &data1, const std::string_view &data2);
  std::optional<std::pair<std::uint16_t, std::string_view>> parse_control_packet(const ENetPacket &packet);
  bool test_receive_ping_endpoints(bool session_id_pings);
  bool test_receive_mic_thread(std::span<const std::uint8_t> opus_payload, mic_stream::consumer_t &consumer);
  std::optional<std::pair<std::uint32_t, std::uint32_t>> test_accepted_peer_timeout();
  bool send_bitrate_callback(session_t *session, int bitrate_kbps);

  namespace fec {
    /**
     * @brief Return the production video FEC data-shard limit.
     *
     * @param percentage Recovery-shard percentage between 0 and 100.
     * @return Maximum data shards in one 8-bit Reed-Solomon block.
     */
    int max_data_shards(int percentage);
  }  // namespace fec

  namespace session {
    /**
     * @brief Name a lifecycle state the way the reported session state does.
     *
     * @param state Lifecycle state to name.
     * @return Lower-case state name.
     */
    const char *state_name(state_e state);
  }  // namespace session
}  // namespace stream

namespace {
  /**
   * @brief Build a stream configuration carrying the negotiated video values.
   *
   * @param host_audio Whether the client asked to receive host audio.
   * @return Stream configuration for the session under test.
   */
  stream::config_t make_config(bool host_audio) {
    stream::config_t config {};
    config.monitor.width = 2560;
    config.monitor.height = 1440;
    config.monitor.framerate = 120;
    config.monitor.bitrate = 20000;
    config.audio.flags.set(audio::config_t::HOST_AUDIO, host_audio);

    return config;
  }

  /**
   * @brief Build a launch session carrying the key material the allocator reads.
   *
   * @return Launch session with the cipher key and IV the session needs.
   */
  rtsp_stream::launch_session_t make_launch_session() {
    rtsp_stream::launch_session_t launch_session {};
    launch_session.gcm_key.resize(16);
    launch_session.iv.resize(16);

    return launch_session;
  }
}  // namespace

/**
 * @brief Preserve the 8-bit shard limits for disabled, default, and maximum FEC.
 */
TEST(StreamFecTests, PreservesVideoShardLimits) {
  EXPECT_EQ(stream::fec::max_data_shards(0), 255);
  EXPECT_EQ(stream::fec::max_data_shards(20), 212);
  EXPECT_EQ(stream::fec::max_data_shards(100), 127);
}

/**
 * @brief Every supported FEC percentage fills the encoder without exceeding its shard limit.
 */
TEST(StreamFecTests, FitsDataAndRoundedParityWithinEncoderLimit) {
  for (int percentage = 1; percentage <= 100; ++percentage) {
    SCOPED_TRACE(percentage);
    const auto data_shards = stream::fec::max_data_shards(percentage);
    const auto parity_shards = (data_shards * percentage + 99) / 100;
    auto encoder = reed_solomon_new(data_shards, parity_shards);
    ASSERT_NE(encoder, nullptr);
    reed_solomon_release(encoder);

    const auto next_data_shards = data_shards + 1;
    const auto next_parity_shards = (next_data_shards * percentage + 99) / 100;
    EXPECT_GT(next_data_shards + next_parity_shards, RS8_DATA_SHARDS_MAX);
  }
}

TEST(StreamPingTests, KeepsLegacyAudioAndVideoSenderEndpointsSeparate) {
  for (int attempt = 0; attempt < 20; ++attempt) {
    ASSERT_TRUE(stream::test_receive_ping_endpoints(false)) << "Attempt " << attempt;
  }
}

TEST(StreamPingTests, KeepsSessionIdAudioAndVideoSenderEndpointsSeparate) {
  for (int attempt = 0; attempt < 20; ++attempt) {
    ASSERT_TRUE(stream::test_receive_ping_endpoints(true)) << "Attempt " << attempt;
  }
}

/**
 * @brief The microphone receive thread decodes client packets and delivers frames to the consumer.
 */
TEST(StreamMicTests, ReceiveThreadDeliversDecodedFrames) {
  // Encode one 20 ms mono packet at the client's settings; a square wave needs no math header.
  std::vector<std::int16_t> pcm(960);
  for (int index = 0; index < 960; ++index) {
    pcm[index] = static_cast<std::int16_t>((index / 48) % 2 == 0 ? 20000 : -20000);
  }

  int create_error = OPUS_OK;
  OpusEncoder *encoder = opus_encoder_create(48000, 1, OPUS_APPLICATION_VOIP, &create_error);
  ASSERT_NE(encoder, nullptr);
  const auto release_encoder = util::fail_guard([encoder]() {
    opus_encoder_destroy(encoder);
  });
  opus_encoder_ctl(encoder, OPUS_SET_BITRATE(64000));
  std::vector<std::uint8_t> packet(4000);
  const int bytes = opus_encode(encoder, pcm.data(), 960, packet.data(), 4000);
  ASSERT_GT(bytes, 0);
  packet.resize(static_cast<std::size_t>(bytes));

  class recording_consumer final: public mic_stream::consumer_t {
  public:
    /**
     * @brief Count one delivered frame of the expected width.
     * @param frame Mono 48 kHz samples delivered by the receive thread.
     */
    void on_audio_frame(std::span<const std::int16_t> frame) override {
      if (frame.size() == mic_stream::frame_samples) {
        ++delivered;
      }
    }

    int delivered {0};  ///< Frames received with the expected width.
  };

  recording_consumer consumer;
  for (int attempt = 0; attempt < 3; ++attempt) {
    consumer.delivered = 0;
    if (stream::test_receive_mic_thread(packet, consumer)) {
      break;
    }
  }

  EXPECT_TRUE(consumer.delivered >= 4) << "delivered " << consumer.delivered;
}

/**
 * @brief The accepted control peer's ENet retry window is extended to ping_timeout but never shortened below
 * ENet's default minimum and maximum.
 */
TEST(StreamControlTests, ConfiguresPeerTimeoutOnConnect) {
  using namespace std::chrono_literals;
  const auto original = config::stream.ping_timeout;
  auto restore = util::fail_guard([original] {
    config::stream.ping_timeout = original;
  });

  struct expected_t {
    std::chrono::milliseconds ping_timeout;
    std::uint32_t minimum;
    std::uint32_t maximum;
  };

  for (const auto &[ping_timeout, minimum, maximum] : {
         expected_t {1000ms, 5000, 30000},
         expected_t {10000ms, 10000, 30000},
         expected_t {45000ms, 45000, 45000},
       }) {
    SCOPED_TRACE(ping_timeout.count());
    config::stream.ping_timeout = ping_timeout;
    const auto timeout = stream::test_accepted_peer_timeout();
    config::stream.ping_timeout = original;
    ASSERT_TRUE(timeout.has_value());
    EXPECT_EQ(timeout->first, minimum);
    EXPECT_EQ(timeout->second, maximum);
  }
}

TEST(ConcatAndInsertTests, ConcatNoInsertionTest) {
  std::array<char, 2> b1 = {'a', 'b'};
  std::array<char, 3> b2 = {'c', 'd', 'e'};
  auto res = stream::concat_and_insert(0, 2, std::string_view {b1.data(), b1.size()}, std::string_view {b2.data(), b2.size()});
  auto expected = std::vector<uint8_t> {'a', 'b', 'c', 'd', 'e'};
  ASSERT_EQ(res, expected);
}

TEST(ConcatAndInsertTests, ConcatLargeStrideTest) {
  std::array<char, 2> b1 = {'a', 'b'};
  std::array<char, 3> b2 = {'c', 'd', 'e'};
  auto res = stream::concat_and_insert(1, b1.size() + b2.size() + 1, std::string_view {b1.data(), b1.size()}, std::string_view {b2.data(), b2.size()});
  auto expected = std::vector<uint8_t> {0, 'a', 'b', 'c', 'd', 'e'};
  ASSERT_EQ(res, expected);
}

TEST(ConcatAndInsertTests, ConcatSmallStrideTest) {
  std::array<char, 2> b1 = {'a', 'b'};
  std::array<char, 3> b2 = {'c', 'd', 'e'};
  auto res = stream::concat_and_insert(1, 1, std::string_view {b1.data(), b1.size()}, std::string_view {b2.data(), b2.size()});
  auto expected = std::vector<uint8_t> {0, 'a', 0, 'b', 0, 'c', 0, 'd', 0, 'e'};
  ASSERT_EQ(res, expected);
}

TEST(ControlPacketTests, RejectsZeroLengthPacket) {
  net::packet_t packet {enet_packet_create(nullptr, 0, 0)};

  ASSERT_NE(packet, nullptr);
  EXPECT_EQ(packet->data, nullptr);
  EXPECT_EQ(stream::parse_control_packet(*packet), std::nullopt);
}

TEST(ControlPacketTests, RejectsOneBytePacket) {
  const std::uint8_t data {0x06};
  net::packet_t packet {enet_packet_create(&data, sizeof(data), 0)};

  ASSERT_NE(packet, nullptr);
  EXPECT_EQ(stream::parse_control_packet(*packet), std::nullopt);
}

TEST(ControlPacketTests, AcceptsTypeWithoutPayload) {
  const std::array<std::uint8_t, 2> data {0x06, 0x02};
  net::packet_t packet {enet_packet_create(data.data(), data.size(), 0)};

  ASSERT_NE(packet, nullptr);
  auto message = stream::parse_control_packet(*packet);
  ASSERT_TRUE(message);
  EXPECT_EQ(message->first, 0x0206);
  EXPECT_TRUE(message->second.empty());
}

TEST(ControlPacketTests, AcceptsTypeAndPayload) {
  const std::array<std::uint8_t, 5> data {0x06, 0x02, 'a', 'b', 'c'};
  net::packet_t packet {enet_packet_create(data.data(), data.size(), 0)};

  ASSERT_NE(packet, nullptr);
  auto message = stream::parse_control_packet(*packet);
  ASSERT_TRUE(message);
  EXPECT_EQ(message->first, 0x0206);
  EXPECT_EQ(message->second, "abc");
}

TEST(SessionSnapshotTests, ReportsNegotiatedVideoAndLaunchRequests) {
  auto config = make_config(true);
  auto launch_session = make_launch_session();
  launch_session.client_name = "Living Room";
  launch_session.enable_hdr = true;
  launch_session.use_vdd = true;

  auto session = stream::session::alloc(config, launch_session);
  ASSERT_NE(session.get(), nullptr);

  const auto snapshot = stream::session::describe(*session);
  EXPECT_EQ(snapshot.client_name, "Living Room");
  EXPECT_EQ(snapshot.state, "stopped");
  EXPECT_EQ(snapshot.width, 2560);
  EXPECT_EQ(snapshot.height, 1440);
  EXPECT_EQ(snapshot.framerate, 120);
  EXPECT_EQ(snapshot.bitrate_kbps, 20000);
  EXPECT_TRUE(snapshot.hdr);
  EXPECT_TRUE(snapshot.host_audio);
  ASSERT_TRUE(snapshot.virtual_display.has_value());
  EXPECT_TRUE(*snapshot.virtual_display);
}

TEST(SessionSnapshotTests, ReportsMissingClientNameAndUnsetVirtualDisplayOverride) {
  auto config = make_config(false);
  auto launch_session = make_launch_session();

  auto session = stream::session::alloc(config, launch_session);
  ASSERT_NE(session.get(), nullptr);

  const auto snapshot = stream::session::describe(*session);
  EXPECT_EQ(snapshot.client_name, "");
  EXPECT_EQ(snapshot.address, "");
  EXPECT_FALSE(snapshot.hdr);
  EXPECT_FALSE(snapshot.host_audio);
  EXPECT_FALSE(snapshot.virtual_display.has_value());
}

TEST(SessionSnapshotTests, NamesEveryLifecycleState) {
  EXPECT_STREQ(stream::session::state_name(stream::session::state_e::STOPPED), "stopped");
  EXPECT_STREQ(stream::session::state_name(stream::session::state_e::STARTING), "starting");
  EXPECT_STREQ(stream::session::state_name(stream::session::state_e::RUNNING), "running");
  EXPECT_STREQ(stream::session::state_name(stream::session::state_e::STOPPING), "stopping");
}

// A host that is not streaming holds no broadcast context, so reporting sessions must answer
// without starting the broadcast workers: taking a reference here would construct the context and
// then join its workers when the report went away, blocking the caller on threads it does not own.
TEST(SessionSnapshotTests, ReportsNoSessionsWhileTheHostIsNotStreaming) {
  EXPECT_TRUE(stream::session::snapshots().empty());
  EXPECT_TRUE(stream::session::snapshots().empty());
}

// Starting a session allocates platform input, which the global backend must own, so this test
// installs the same fake backend the gamepad tests use rather than the live one.
TEST(SessionSnapshotTests, ReportsThePeerAddressWhileTheSessionRuns) {
  auto platform_input = platf::input();
  ASSERT_TRUE(platform_input);
  auto &context = platf::virtualhid::get_input_context(platform_input);
  context = platf::virtualhid::input_context_t {lvh::BackendKind::fake};

  input::testing::set_platform_input(std::move(platform_input));
  auto restore_platform_input = util::fail_guard([]() {
    input::testing::set_platform_input({});
  });

  auto config = make_config(true);
  auto launch_session = make_launch_session();
  launch_session.client_name = "Studio";

  auto session = stream::session::alloc(config, launch_session);
  ASSERT_NE(session.get(), nullptr);
  ASSERT_EQ(stream::session::start(*session, "127.0.0.1"), 0);

  // Declared after the backend guard so the session is torn down while the backend still lives.
  auto stop_session = util::fail_guard([&session]() {
    stream::session::stop(*session);
    stream::session::join(*session);
  });

  EXPECT_EQ(stream::session::describe(*session).state, "running");

  bool found = false;
  for (const auto &snapshot : stream::session::snapshots()) {
    if (snapshot.client_name == "Studio") {
      found = true;
      EXPECT_EQ(snapshot.address, "127.0.0.1");
      EXPECT_EQ(snapshot.state, "running");
    }
  }

  EXPECT_TRUE(found);
}

// The confirmation used to be gated on the client's Moonlight feature field, which carries FEC
// status, the session identifier and DualSense haptics and no bitrate bit, so the host's own
// `bitrate_callback` never matched and no session was ever told the applied bitrate. A client
// that advertises nothing must still receive it.
TEST(BitrateConfirmationTests, RequiresAPeerAndNoClientFeatureBit) {
  EXPECT_TRUE(stream::wants_bitrate_confirmation(true));
  EXPECT_FALSE(stream::wants_bitrate_confirmation(false));
}

// A session that has not connected a control peer has nowhere to write the confirmation, which
// is the branch taken before any client is attached.
TEST(BitrateConfirmationTests, RefusesWhenTheSessionHasNoPeer) {
  auto config = make_config(true);
  auto launch_session = make_launch_session();

  auto session = stream::session::alloc(config, launch_session);
  ASSERT_NE(session.get(), nullptr);

  EXPECT_FALSE(stream::send_bitrate_callback(session.get(), 20000));
}
