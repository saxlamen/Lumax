/**
 * @file src/mic_stream.h
 * @brief Host-side receive path for the client microphone stream.
 */
#pragma once

// standard includes
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

/** Opus decoder handle declared by opus.h. */
struct OpusDecoder;

namespace mic_stream {

  constexpr std::uint8_t packet_type = 0x61;  ///< Value of the packetType byte that identifies a client microphone packet.
  constexpr std::size_t header_size = 12;  ///< Size of the fixed microphone packet header in bytes.
  constexpr std::uint32_t sample_rate = 48000;  ///< Decoder output sample rate in hertz, chosen by the host regardless of the encoder rate.
  constexpr std::size_t frame_samples = sample_rate / 50;  ///< Number of samples in one 20 ms playout frame.
  constexpr std::size_t max_packet_samples = 5760;  ///< Number of samples in the longest legal Opus packet at the output rate.

  /**
   * @brief Parsed header of one client microphone packet.
   *
   * The client sends the twelve header bytes with the multi-byte fields in
   * little-endian order, the host byte order of the client devices. The
   * payload following the header is a bare Opus packet: not Ogg, and with no
   * codec description in the header.
   */
  struct packet_header_t {
    std::uint8_t flags;  ///< Vendor flags byte; the host does not use it.
    std::uint8_t packet_type;  ///< Copy of the wire packetType byte.
    std::uint16_t sequence_number;  ///< Packet sequence number used to build the playout timeline.
    std::uint32_t timestamp_ms;  ///< Capture timestamp in milliseconds; used only to detect discontinuities.
    std::uint32_t ssrc;  ///< Synchronization source identifier; the host does not use it.
  };

  /**
   * @brief Parse the fixed header of a client microphone packet.
   *
   * @param packet Datagram bytes beginning with the fixed header.
   * @param header Parsed header fields, written only on success.
   * @return True when the datagram carries at least the fixed header and the microphone packet type.
   */
  bool parse_packet_header(std::span<const std::uint8_t> packet, packet_header_t &header);

  /**
   * @brief Opus decoder fixed to mono 48 kHz output.
   *
   * The client encodes at whatever rate its device reports, so the packet
   * carries no sample rate. The decoder output rate is chosen by the host and
   * is always mono 48 kHz: a 20 ms packet decodes to 960 samples and a 60 ms
   * packet to 2880. Passing a null packet conceals the next frame.
   *
   * Not internally synchronized; call from one thread.
   */
  class opus_decoder_t {
  public:
    /**
     * @brief Create a decoder for the fixed output format.
     */
    opus_decoder_t();

    ~opus_decoder_t();

    opus_decoder_t(const opus_decoder_t &) = delete;
    opus_decoder_t &operator=(const opus_decoder_t &) = delete;

    /**
     * @brief Report whether the underlying decoder was created.
     *
     * @return True when decoding is usable.
     */
    bool valid() const;

    /**
     * @brief Decode one packet, or conceal one frame when the packet is null.
     *
     * @param data Opus packet bytes, or null to conceal the next frame.
     * @param size Packet length in bytes; zero together with a null packet.
     * @param samples Destination resized to the decoded sample count on success.
     * @return Decoded sample count, or a negative Opus error code.
     */
    int decode(const std::uint8_t *data, std::size_t size, std::vector<std::int16_t> &samples);

    /**
     * @brief Discard the decoder state so the next packet starts fresh.
     */
    void reset();

  private:
    OpusDecoder *decoder_ {nullptr};  ///< Owning Opus handle, destroyed by the destructor.
    bool valid_ {false};  ///< True when opus_decoder_create succeeded.
  };

  /**
   * @brief Consumer of decoded client microphone audio.
   *
   * The platform virtual input device added by the driver step implements
   * this and registers itself with receiver_t::set_consumer(). Frames arrive
   * on the microphone receive thread, one mono 48 kHz frame every 20 ms while
   * the client sends audio. The consumer must copy anything it keeps: the
   * buffer is reused by the next frame. The client voice is never mixed into
   * platf::mic_t, so a consumer that feeds the host device cannot echo back
   * to the client.
   */
  class consumer_t {
  public:
    /**
     * @brief Release the consumer.
     */
    virtual ~consumer_t() = default;

    /**
     * @brief Deliver one decoded frame.
     *
     * @param frame Exactly frame_samples signed 16-bit samples, mono at sample_rate.
     */
    virtual void on_audio_frame(std::span<const std::int16_t> frame) = 0;
  };

  /**
   * @brief Diagnostics accumulated by the receiver.
   *
   * Counters are reset by receiver_t::take_stats().
   */
  struct stats_t {
    std::uint64_t datagrams {0};  ///< Datagrams passed to ingest().
    std::uint64_t accepted {0};  ///< Packets queued into the playout timeline.
    std::uint64_t rejected {0};  ///< Datagrams with a bad header, wrong type, empty or oversized payload.
    std::uint64_t duplicates {0};  ///< Packets whose sequence number repeated the current timeline.
    std::uint64_t late {0};  ///< Packets that arrived after their playout slot.
    std::uint64_t overflow_drops {0};  ///< Packets dropped because the bounded queue held more than its capacity.
    std::uint64_t reanchors {0};  ///< Timeline restarts caused by discontinuities or restarts.
    std::uint64_t decode_failures {0};  ///< Packets the decoder rejected.
    std::uint64_t plc_frames {0};  ///< Concealed frames emitted for a gap.
    std::uint64_t frames_delivered {0};  ///< Frames handed to the registered consumer.
    std::uint64_t frames_discarded {0};  ///< Frames produced while no consumer was registered.
  };

  /**
   * @brief Host-wide client microphone receive state.
   *
   * The microphone socket is host-wide rather than per-session: one receive
   * thread parses every client packet, decodes it to mono 48 kHz, and runs a
   * jitter timeline with packet-loss concealment ported from the reference
   * implementation. Decoded frames are delivered to the registered consumer
   * on the receive thread; frames produced while no consumer is registered
   * are discarded and counted.
   *
   * ingest(), run_playout(), skip_playout_frames() and reset() belong to the
   * receive thread only. set_consumer() and take_stats() are safe from any
   * thread.
   */
  class receiver_t {
  public:
    /**
     * @brief Create an empty receiver with no consumer.
     */
    receiver_t();

    ~receiver_t();

    receiver_t(const receiver_t &) = delete;
    receiver_t &operator=(const receiver_t &) = delete;

    /**
     * @brief Register the consumer that receives decoded frames.
     *
     * @param consumer Consumer to receive frames, or null to discard them.
     */
    void set_consumer(consumer_t *consumer);

    /**
     * @brief Parse and queue one client microphone datagram.
     *
     * @param datagram Full datagram bytes beginning with the fixed header.
     * @return True when the packet entered the playout timeline.
     */
    bool ingest(std::span<const std::uint8_t> datagram);

    /**
     * @brief Emit one playout frame when the playout clock is due.
     *
     * @return True when a frame was produced; it is delivered to the consumer, or discarded when none is registered.
     */
    bool run_playout();

    /**
     * @brief Advance the playout clock without emitting the missed frames.
     *
     * @param frame_count Number of 20 ms frames the playout clock has missed.
     */
    void skip_playout_frames(std::size_t frame_count);

    /**
     * @brief Drop the timeline, queued packets and statistics, keeping the consumer.
     */
    void reset();

    /**
     * @brief Return and reset the accumulated diagnostics.
     *
     * @return Statistics accumulated since the last call.
     */
    stats_t take_stats();

  private:
    struct impl_t;

    impl_t *impl_ {nullptr};  ///< Decoding, timeline and statistics state, owned by the receiver.
  };

  /**
   * @brief Return the host-wide receiver shared by the receive thread and the driver step.
   *
   * The microphone socket and its receive thread are host-wide, not
   * per-session, so the decoded PCM has one home. The instance outlives every
   * streaming session; register a consumer once and it survives session
   * restarts.
   *
   * @return The receiver instance owned by this module.
   */
  receiver_t &host_receiver();

}  // namespace mic_stream
