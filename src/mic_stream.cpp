/**
 * @file src/mic_stream.cpp
 * @brief Definitions for the host-side client microphone receive path.
 */

// standard includes
#include <algorithm>
#include <array>
#include <atomic>
#include <cstring>
#include <map>
#include <mutex>
#include <optional>
#include <utility>
#include <vector>

// lib includes
#include <opus/opus.h>

// local includes
#include "logging.h"
#include "mic_stream.h"
#include "utility.h"

namespace mic_stream {
  using namespace std::literals;

  namespace {
    // Timeline constants ported from the reference implementation's mixer so the
    // jitter depth, overflow recovery and concealment limits stay consistent.
    constexpr std::size_t jitter_buffer_frames = 2;  ///< Playout frames buffered before the first frame is emitted.
    constexpr std::size_t max_buffered_packets = 8;  ///< Bounded packet capacity used to absorb short arrival bursts.
    constexpr std::int64_t max_future_frames = static_cast<std::int64_t>(max_buffered_packets) * 2;  ///< Timeline horizon beyond which a packet is treated as a discontinuity.
    constexpr std::int64_t timestamp_discontinuity_ms = 200;  ///< Timestamp error treated as a client pause or clock jump.
    constexpr std::size_t max_consecutive_plc_frames = jitter_buffer_frames;  ///< Concealed frames emitted before the timeline stops concealing.
    constexpr std::int64_t overflow_recovery_window_frames = 250;  ///< Window in which overflow events count toward a re-anchor.
    constexpr std::int64_t overflow_reanchor_cooldown_frames = 100;  ///< Minimum spacing between overflow-driven re-anchors.
    constexpr std::size_t overflow_recovery_threshold = 10;  ///< Overflow events within the window that trigger a re-anchor.

    /**
     * @brief Signed distance between two sequence numbers.
     *
     * @param newer Sequence number believed to be ahead.
     * @param older Sequence number believed to be behind.
     * @return Positive forward distance, negative when the newer number trails.
     */
    std::int32_t sequence_distance(std::uint16_t newer, std::uint16_t older) noexcept {
      const auto distance = static_cast<std::uint16_t>(newer - older);
      return distance < 0x8000u ?
               static_cast<std::int32_t>(distance) :
               static_cast<std::int32_t>(distance) - 0x10000;
    }

    /**
     * @brief Signed distance between two packet timestamps.
     *
     * @param newer Timestamp believed to be ahead.
     * @param older Timestamp believed to be behind.
     * @return Positive forward distance, negative when the newer timestamp trails.
     */
    std::int64_t timestamp_distance(std::uint32_t newer, std::uint32_t older) noexcept {
      const auto distance = static_cast<std::uint32_t>(newer - older);
      return distance < 0x80000000u ?
               static_cast<std::int64_t>(distance) :
               static_cast<std::int64_t>(distance) - 0x100000000LL;
    }

    /**
     * @brief Opus packet queued for its playout slot.
     */
    struct queued_packet_t {
      std::vector<std::uint8_t> payload;  ///< Bare Opus packet bytes.
      std::size_t nb_samples;  ///< Samples the packet decodes to at the output rate.
    };
  }  // namespace

  bool parse_packet_header(std::span<const std::uint8_t> packet, packet_header_t &header) {
    if (packet.size() < header_size) {
      return false;
    }

    header.flags = packet[0];
    header.packet_type = packet[1];
    if (header.packet_type != packet_type) {
      return false;
    }

    std::uint16_t raw_sequence {};
    std::memcpy(&raw_sequence, packet.data() + 2, sizeof(raw_sequence));
    header.sequence_number = util::endian::little<std::uint16_t>(raw_sequence);

    std::uint32_t raw_timestamp {};
    std::memcpy(&raw_timestamp, packet.data() + 4, sizeof(raw_timestamp));
    header.timestamp_ms = util::endian::little<std::uint32_t>(raw_timestamp);

    std::uint32_t raw_ssrc {};
    std::memcpy(&raw_ssrc, packet.data() + 8, sizeof(raw_ssrc));
    header.ssrc = util::endian::little<std::uint32_t>(raw_ssrc);

    return true;
  }

  opus_decoder_t::opus_decoder_t() {
    int create_error = OPUS_OK;
    decoder_ = opus_decoder_create(static_cast<opus_int32>(sample_rate), 1, &create_error);
    valid_ = decoder_ != nullptr && create_error == OPUS_OK;
    if (!valid_) {
      BOOST_LOG(error) << "Microphone Opus decoder could not be created at "sv << sample_rate << " Hz mono"sv;
    }
  }

  opus_decoder_t::~opus_decoder_t() {
    if (decoder_) {
      opus_decoder_destroy(decoder_);
    }
  }

  bool opus_decoder_t::valid() const {
    return valid_;
  }

  int opus_decoder_t::decode(const std::uint8_t *data, std::size_t size, std::vector<std::int16_t> &samples) {
    if (!valid_) {
      samples.clear();
      return OPUS_BAD_ARG;
    }

    const bool packet_present = data != nullptr && size > 0;
    samples.resize(max_packet_samples);
    const int decoded = opus_decode(
      decoder_,
      packet_present ? data : nullptr,
      packet_present ? static_cast<opus_int32>(size) : 0,
      samples.data(),
      static_cast<int>(packet_present ? max_packet_samples : frame_samples),
      0);

    if (decoded < 0) {
      samples.clear();
      return decoded;
    }

    samples.resize(static_cast<std::size_t>(decoded));
    return decoded;
  }

  void opus_decoder_t::reset() {
    if (decoder_) {
      (void) opus_decoder_ctl(decoder_, OPUS_RESET_STATE);
    }
  }

  /**
   * @brief Decoding, jitter timeline and statistics state of one receiver.
   *
   * The timeline is a single-source port of the reference implementation's
   * mixer, generalized from fixed 20 ms packets to the variable packet widths
   * a client produces at different microphone sample rates. Slots are counted
   * in samples at the output rate; one playout frame is frame_samples.
   *
   * Not internally synchronized beyond the statistics mutex; the timeline
   * methods belong to the receive thread.
   */
  struct receiver_t::impl_t {
    std::mutex stats_mutex;  ///< Protects stats against take_stats() from other threads.
    stats_t stats;  ///< Accumulated diagnostics.
    std::atomic<consumer_t *> consumer {nullptr};  ///< Registered frame consumer, set from any thread.

    opus_decoder_t decoder;  ///< Decoder fixed to mono 48 kHz output.

    std::optional<std::uint16_t> max_sequence;  ///< Highest sequence number seen on the current timeline.
    std::int64_t max_extended_sequence {0};  ///< Extended sequence number of the highest packet, relative to the anchor.
    std::optional<std::uint32_t> max_timestamp_ms;  ///< Timestamp of the highest packet.
    std::int64_t anchor_sample {0};  ///< Playout position of the anchor packet's first sample.
    std::int64_t next_playout_sample {0};  ///< First sample the next playout frame will consume.
    std::size_t packet_samples {0};  ///< Decoded width of the anchor packet, assumed constant until re-anchor.
    std::size_t last_packet_duration_ms {20};  ///< Duration of the most recent packet, used for continuity checks.
    std::optional<std::uint16_t> expected_restart_sequence;  ///< Sequence that would confirm a client restart.
    std::map<std::int64_t, queued_packet_t> packets;  ///< Queued packets keyed by playout slot.
    std::vector<std::int16_t> pending;  ///< Decoded samples of one packet not yet emitted.
    bool playout_started {false};  ///< True once the first frame of the timeline has been emitted.
    std::size_t consecutive_plc_frames {0};  ///< Concealed frames emitted in a row.
    std::size_t overflow_events {0};  ///< Overflow events inside the active recovery window.
    std::int64_t overflow_window_start_sample {-1};  ///< Playout position where the current overflow window began.
    std::int64_t last_reanchor_sample {-1};  ///< Playout position of the last overflow-driven re-anchor.
    std::array<std::int16_t, frame_samples> frame_buffer;  ///< Reusable buffer handed to the consumer.

    /**
     * @brief Restart the timeline around one packet.
     *
     * @param sequence_number Sequence number of the anchoring packet.
     * @param timestamp_ms Timestamp of the anchoring packet.
     * @param nb_samples Decoded width of the anchoring packet.
     */
    void reset_timeline(std::uint16_t sequence_number, std::uint32_t timestamp_ms, std::size_t nb_samples) {
      decoder.reset();
      max_sequence = sequence_number;
      max_extended_sequence = 0;
      max_timestamp_ms = timestamp_ms;
      packet_samples = nb_samples;
      last_packet_duration_ms = nb_samples * 1000 / sample_rate;

      // Buffer two frames like the reference implementation, but never less
      // than one packet plus one frame, so a wide packet can fill the buffer.
      const std::int64_t initial_offset = std::max<std::int64_t>(
        static_cast<std::int64_t>(jitter_buffer_frames) * static_cast<std::int64_t>(frame_samples),
        static_cast<std::int64_t>(nb_samples) + static_cast<std::int64_t>(frame_samples));
      anchor_sample = next_playout_sample + initial_offset;

      expected_restart_sequence.reset();
      packets.clear();
      pending.clear();
      playout_started = false;
      consecutive_plc_frames = 0;
      overflow_events = 0;
      overflow_window_start_sample = -1;
      last_reanchor_sample = -1;
    }

    /**
     * @brief Store one packet at its playout slot, trimming the furthest packet on overflow.
     *
     * @param start_sample Playout position of the packet's first sample.
     * @param nb_samples Decoded width of the packet.
     * @param data Opus packet bytes.
     * @param size Packet length in bytes.
     * @return True when the packet was stored.
     */
    bool queue_packet(std::int64_t start_sample, std::size_t nb_samples, const std::uint8_t *data, std::size_t size) {
      auto [it, inserted] = packets.emplace(start_sample, queued_packet_t {std::vector<std::uint8_t> {data, data + size}, nb_samples});
      if (!inserted) {
        ++stats.duplicates;
        return false;
      }

      if (packets.size() <= max_buffered_packets) {
        return true;
      }

      // Real-time input keeps the packets closest to the playout clock and drops the furthest future packet.
      ++stats.overflow_drops;
      if (overflow_events == 0) {
        overflow_window_start_sample = next_playout_sample;
      }
      ++overflow_events;
      const auto furthest = std::prev(packets.end());
      const bool kept = furthest != it;
      packets.erase(furthest);
      return kept;
    }

    /**
     * @brief Place one validated packet on the timeline, re-anchoring when the client restarts or jumps.
     *
     * @param header Parsed packet header.
     * @param payload Opus packet bytes.
     * @param nb_samples Decoded width of the packet.
     * @return True when the packet entered the timeline.
     */
    bool push_packet(const packet_header_t &header, std::span<const std::uint8_t> payload, std::size_t nb_samples) {
      if (!max_sequence) {
        reset_timeline(header.sequence_number, header.timestamp_ms, nb_samples);
        return queue_packet(anchor_sample, nb_samples, payload.data(), payload.size());
      }

      const auto distance = sequence_distance(header.sequence_number, *max_sequence);
      if (distance == 0) {
        ++stats.duplicates;
        return false;
      }

      const auto extended_sequence = max_extended_sequence + distance;
      const auto target_sample = anchor_sample + extended_sequence * static_cast<std::int64_t>(packet_samples);

      if (distance < 0 && target_sample < next_playout_sample) {
        // RFC 3550-style source restart detection: one abnormal backward packet only records the next expected
        // sequence number; only a following packet with that number confirms the sender restarted.
        if (!expected_restart_sequence || header.sequence_number != *expected_restart_sequence) {
          expected_restart_sequence = static_cast<std::uint16_t>(header.sequence_number + 1);
          ++stats.late;
          return false;
        }

        ++stats.reanchors;
        reset_timeline(header.sequence_number, header.timestamp_ms, nb_samples);
        return queue_packet(anchor_sample, nb_samples, payload.data(), payload.size());
      }

      if (distance > 0) {
        bool timestamp_discontinuous = false;
        if (max_timestamp_ms) {
          const auto packet_time_delta = timestamp_distance(header.timestamp_ms, *max_timestamp_ms);
          const auto expected_time_delta = static_cast<std::int64_t>(distance) * static_cast<std::int64_t>(last_packet_duration_ms);
          const auto timestamp_error = packet_time_delta - expected_time_delta;
          timestamp_discontinuous = packet_time_delta < 0 ||
                                    timestamp_error > timestamp_discontinuity_ms ||
                                    timestamp_error < -timestamp_discontinuity_ms;
        }

        // A packet whose decoded width differs from the anchor's means the client changed its microphone
        // sample rate, so the slot spacing no longer holds and the timeline must re-anchor.
        const bool width_changed = nb_samples != packet_samples;
        const bool too_far_ahead = target_sample > next_playout_sample + max_future_frames * static_cast<std::int64_t>(frame_samples);
        const bool inactive_timeline_expired = !playout_started && target_sample < next_playout_sample;

        if (timestamp_discontinuous || width_changed || too_far_ahead || inactive_timeline_expired) {
          // Client pause, clock jump, large loss run or an expired inactive timeline: re-buffer from the
          // current playout position instead of chasing the old timeline.
          ++stats.reanchors;
          reset_timeline(header.sequence_number, header.timestamp_ms, nb_samples);
          return queue_packet(anchor_sample, nb_samples, payload.data(), payload.size());
        }

        max_sequence = header.sequence_number;
        max_extended_sequence = extended_sequence;
        max_timestamp_ms = header.timestamp_ms;
        last_packet_duration_ms = nb_samples * 1000 / sample_rate;
        expected_restart_sequence.reset();
      }
      else {
        // An out-of-order packet that still fits before the playout position belongs to the current timeline,
        // so cancel any restart candidate an expired packet had established.
        expected_restart_sequence.reset();
      }

      if (target_sample < next_playout_sample) {
        ++stats.late;
        return false;
      }

      if (overflow_window_start_sample >= 0 &&
          next_playout_sample - overflow_window_start_sample > overflow_recovery_window_frames * static_cast<std::int64_t>(frame_samples)) {
        overflow_events = 0;
        overflow_window_start_sample = -1;
      }

      const bool overflow_window_active =
        overflow_window_start_sample >= 0 &&
        next_playout_sample - overflow_window_start_sample <= overflow_recovery_window_frames * static_cast<std::int64_t>(frame_samples);
      if (overflow_events >= overflow_recovery_threshold &&
          overflow_window_active &&
          (last_reanchor_sample < 0 ||
           next_playout_sample - last_reanchor_sample > overflow_reanchor_cooldown_frames * static_cast<std::int64_t>(frame_samples))) {
        ++stats.reanchors;
        reset_timeline(header.sequence_number, header.timestamp_ms, nb_samples);
        last_reanchor_sample = next_playout_sample;
        return queue_packet(anchor_sample, nb_samples, payload.data(), payload.size());
      }

      return queue_packet(target_sample, nb_samples, payload.data(), payload.size());
    }
  };  // struct receiver_t::impl_t

  receiver_t::receiver_t():
      impl_ {new impl_t} {}

  receiver_t::~receiver_t() {
    delete impl_;
  }

  void receiver_t::set_consumer(consumer_t *consumer) {
    impl_->consumer.store(consumer, std::memory_order_release);
  }

  bool receiver_t::ingest(std::span<const std::uint8_t> datagram) {
    auto &impl = *impl_;
    std::lock_guard lg {impl.stats_mutex};
    ++impl.stats.datagrams;

    packet_header_t header;
    if (!parse_packet_header(datagram, header)) {
      ++impl.stats.rejected;
      return false;
    }

    const auto payload = datagram.subspan(header_size);
    if (payload.empty()) {
      ++impl.stats.rejected;
      return false;
    }

    // The packet carries no sample rate; ask libopus for the decoded width so the
    // timeline can slot variable-width packets without guessing.
    const auto nb_samples = opus_packet_get_nb_samples(
      payload.data(),
      static_cast<opus_int32>(payload.size()),
      static_cast<opus_int32>(sample_rate));
    if (nb_samples <= 0 || nb_samples > static_cast<int>(max_packet_samples)) {
      ++impl.stats.rejected;
      return false;
    }

    if (!impl.decoder.valid()) {
      return false;
    }

    const bool accepted = impl.push_packet(header, payload, static_cast<std::size_t>(nb_samples));
    if (accepted) {
      ++impl.stats.accepted;
    }
    return accepted;
  }

  bool receiver_t::run_playout() {
    auto &impl = *impl_;
    std::lock_guard lg {impl.stats_mutex};

    const auto tick_start = impl.next_playout_sample;
    impl.next_playout_sample += frame_samples;

    // Drop packets whose whole window passed without being decoded.
    while (!impl.packets.empty() &&
           impl.packets.begin()->first + static_cast<std::int64_t>(impl.packets.begin()->second.nb_samples) <= tick_start) {
      impl.packets.erase(impl.packets.begin());
    }

    if (!impl.playout_started) {
      if (impl.packets.empty() || impl.packets.begin()->first > tick_start) {
        return false;
      }
      impl.playout_started = true;
    }

    if (impl.pending.empty()) {
      const auto due = impl.packets.begin();
      if (due != impl.packets.end() && due->first <= tick_start) {
        const auto count = impl.decoder.decode(due->second.payload.data(), due->second.payload.size(), impl.pending);
        if (count < 0) {
          ++impl.stats.decode_failures;
          impl.packets.erase(due);
          impl.decoder.reset();
          impl.playout_started = false;
          return false;
        }
        impl.packets.erase(due);
        impl.consecutive_plc_frames = 0;
      }
      else if (impl.consecutive_plc_frames >= max_consecutive_plc_frames) {
        // A long silent period should not keep concealing; stop until a new packet re-arms the timeline.
        impl.decoder.reset();
        impl.playout_started = false;
        return false;
      }
      else {
        const auto count = impl.decoder.decode(nullptr, 0, impl.pending);
        if (count < 0) {
          ++impl.stats.decode_failures;
          return false;
        }
        ++impl.stats.plc_frames;
        ++impl.consecutive_plc_frames;
      }
    }

    const auto emit_count = std::min(frame_samples, impl.pending.size());
    std::copy_n(impl.pending.begin(), emit_count, impl.frame_buffer.begin());
    impl.pending.erase(impl.pending.begin(), impl.pending.begin() + emit_count);

    consumer_t *consumer = nullptr;
    {
      consumer = impl.consumer.load(std::memory_order_acquire);
      if (consumer) {
        ++impl.stats.frames_delivered;
      }
      else {
        ++impl.stats.frames_discarded;
      }
    }

    if (consumer) {
      // Delivered outside the statistics lock: the consumer must copy what it keeps and must not call back
      // into the receiver, which would deadlock on the non-recursive mutex.
      consumer->on_audio_frame(impl.frame_buffer);
    }
    return true;
  }

  void receiver_t::skip_playout_frames(std::size_t frame_count) {
    if (frame_count == 0) {
      return;
    }

    auto &impl = *impl_;
    std::lock_guard lg {impl.stats_mutex};

    impl.next_playout_sample += static_cast<std::int64_t>(frame_count) * static_cast<std::int64_t>(frame_samples);
    while (!impl.packets.empty() &&
           impl.packets.begin()->first + static_cast<std::int64_t>(impl.packets.begin()->second.nb_samples) <= impl.next_playout_sample) {
      impl.packets.erase(impl.packets.begin());
    }

    impl.decoder.reset();
    impl.pending.clear();
    impl.playout_started = false;
    impl.consecutive_plc_frames = 0;
    impl.overflow_events = 0;
    impl.overflow_window_start_sample = -1;
    impl.last_reanchor_sample = -1;
  }

  void receiver_t::reset() {
    auto &impl = *impl_;
    std::lock_guard lg {impl.stats_mutex};

    impl.stats = {};
    impl.decoder.reset();
    impl.max_sequence.reset();
    impl.max_extended_sequence = 0;
    impl.max_timestamp_ms.reset();
    impl.anchor_sample = 0;
    impl.next_playout_sample = 0;
    impl.packet_samples = 0;
    impl.last_packet_duration_ms = 20;
    impl.expected_restart_sequence.reset();
    impl.packets.clear();
    impl.pending.clear();
    impl.playout_started = false;
    impl.consecutive_plc_frames = 0;
    impl.overflow_events = 0;
    impl.overflow_window_start_sample = -1;
    impl.last_reanchor_sample = -1;
  }

  stats_t receiver_t::take_stats() {
    std::lock_guard lg {impl_->stats_mutex};
    return std::exchange(impl_->stats, stats_t {});
  }

  receiver_t &host_receiver() {
    static receiver_t receiver;
    return receiver;
  }

}  // namespace mic_stream