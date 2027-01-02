/**
 * @file src/stream.h
 * @brief Declarations for the streaming protocols.
 */
#pragma once

// standard includes
#include <optional>
#include <string>
#include <utility>
#include <vector>

// lib includes
#include <boost/asio.hpp>

// local includes
#include "audio.h"
#include "clipboard_sync.h"
#include "crypto.h"
// rtsp.h declares rtsp_stream::launch_session_t, which alloc() takes by reference, so this
// header carries its own dependency instead of relying on the order callers include in.
#include "rtsp.h"
#include "video.h"

namespace stream {
  constexpr auto VIDEO_STREAM_PORT = 9;  ///< GameStream base-port offset used for the video UDP stream.
  constexpr auto CONTROL_PORT = 10;  ///< GameStream base-port offset used for the control channel.
  constexpr auto AUDIO_STREAM_PORT = 11;  ///< GameStream base-port offset used for the audio UDP stream.
  constexpr auto MIC_STREAM_PORT = 12;  ///< GameStream base-port offset used for the client microphone UDP stream.

  struct session_t;

  /**
   * @brief Decide whether a session is to be sent a runtime bitrate confirmation.
   *
   * There is no client-side capability to consult. The Moonlight feature field
   * carries FEC status, the session identifier and DualSense haptics, and carries
   * no bitrate bit, so testing the host's own `bitrate_callback` — a bit of the
   * Sunshine field the host advertises — against it compares two different bit
   * spaces and suppresses every confirmation. The host advertises
   * `bitrate_callback` in its own field; a client that understands 0x5506 answers
   * the confirmation and one that does not drops the packet, so the only
   * host-side requirement is a peer to write to.
   *
   * @param has_control_peer Whether the session holds a control peer.
   * @return True when the confirmation is to be sent.
   */
  bool wants_bitrate_confirmation(bool has_control_peer);

  /**
   * @brief Read-only description of one streaming session.
   *
   * The snapshot copies the observable state out of the session so a caller on
   * another thread never reads fields a stream worker owns, and never holds the
   * lock protecting the session list while it formats a response.
   */
  struct session_snapshot_t {
    std::string client_name;  ///< Friendly name of the paired client, empty when the client is unnamed.
    std::string address;  ///< Peer address the session was launched from.
    std::string state;  ///< Lifecycle state name: stopped, starting, running, or stopping.
    int width;  ///< Negotiated video width in pixels.
    int height;  ///< Negotiated video height in pixels.
    int framerate;  ///< Negotiated video frame rate.
    int bitrate_kbps;  ///< Requested video bitrate in kilobits per second.
    bool hdr;  ///< Whether the client asked for HDR for this session.
    bool host_audio;  ///< Whether the client asked to receive host audio.
    std::optional<bool> virtual_display;  ///< Client-requested virtual display, empty when the client sent no override.
  };

  /**
   * @brief Stream configuration shared by capture and network senders.
   */
  struct config_t {
    audio::config_t audio;  ///< Audio capture configuration for the stream.
    video::config_t monitor;  ///< Video capture and encoder configuration for the selected monitor.

    int packetsize;  ///< Maximum payload size for network packets.
    int minRequiredFecPackets;  ///< Minimum recovery packets required before FEC is emitted.
    int mlFeatureFlags;  ///< Moonlight feature flags negotiated for this session.
    int controlProtocolType;  ///< GameStream control protocol variant selected by the client.
    int audioQosType;  ///< Audio QoS type.
    int videoQosType;  ///< Video QoS type.

    uint32_t encryptionFlagsEnabled;  ///< Bitmask of GameStream encryption features enabled for the session.

    std::optional<int> gcmap;  ///< Optional game-controller mapping override from the launch request.
  };

  namespace session {
    /**
     * @brief Enumerates supported state options.
     */
    enum class state_e : int {
      STOPPED,  ///< The session is stopped
      STOPPING,  ///< The session is stopping
      STARTING,  ///< The session is starting
      RUNNING,  ///< The session is running
    };

    /**
     * @brief Allocate and initialize platform input state for a stream.
     *
     * @param config Configuration values to apply.
     * @param launch_session Launch session.
     * @return Allocated object or identifier, or an error value on failure.
     */
    std::shared_ptr<session_t> alloc(config_t &config, rtsp_stream::launch_session_t &launch_session);
    /**
     * @brief Start a streaming session for the supplied peer address.
     *
     * @param session Active streaming or pairing session for the request.
     * @param addr_string Addr string.
     * @return Start status.
     */
    int start(session_t &session, const std::string &addr_string);
    /**
     * @brief Stop a streaming session and prevent more packets from being queued.
     *
     * @param session Active streaming or pairing session for the request.
     */
    void stop(session_t &session);
    /**
     * @brief Wait for worker threads owned by the session to exit.
     *
     * @param session Active streaming or pairing session for the request.
     */
    void join(session_t &session);
    /**
     * @brief Platform handle returned from stream setup.
     *
     * @param session Active streaming or pairing session for the request.
     * @return Current lifecycle state for the stream session.
     */
    state_e state(session_t &session);
    /**
     * @brief Return the paired client certificate for a stream session.
     *
     * @param session Active streaming or pairing session for the request.
     * @return PEM certificate associated with the session's client.
     */
    const std::string &client_cert(session_t &session);

    /**
     * @brief Return the friendly name of the paired client for a stream session.
     *
     * @param session Active streaming or pairing session for the request.
     * @return Client name recorded at pairing, empty when unknown.
     */
    const std::string &client_name(session_t &session);

#ifdef __APPLE__
    /** @brief Share the session clipboard receiver without retaining the session lock. */
    std::shared_ptr<clipboard_sync::receiver_t> clipboard_receiver(session_t &session);

    /**
     * @brief Count one clipboard exchange for a session.
     *
     * @param session Active streaming session for the request.
     * @param event Exchange to count.
     */
    void note_clipboard(session_t &session, clipboard_sync::clipboard_event_e event);
#endif

    /**
     * @brief Dynamically adjust the video bitrate for all running sessions.
     *
     * @param bitrate_kbps Target bitrate in kilobits per second (1..800000).
     * @return True if at least one running session received the update.
     */
    bool change_bitrate(int bitrate_kbps);

    /**
     * @brief Copy the observable state of one session into a snapshot.
     *
     * Only fields written before the session is registered with the control
     * server, or atomic, are read, so the copy is safe beside a running worker.
     *
     * @param session Active streaming or pairing session for the request.
     * @return Snapshot of the session state the host reports.
     */
    session_snapshot_t describe(session_t &session);

    /**
     * @brief Snapshot every session the host currently holds.
     *
     * The broadcast is observed rather than referenced, so a host that is not streaming reports
     * no sessions instead of starting and then stopping the broadcast workers to answer the
     * question. Sessions are copied out under the control server lock and the lock is
     * released before the caller builds its response, so no other lock is held
     * across the copy.
     *
     * @return One snapshot per session, in no particular order.
     */
    std::vector<session_snapshot_t> snapshots();
  }  // namespace session
}  // namespace stream
