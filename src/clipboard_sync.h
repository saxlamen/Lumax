/**
 * @file src/clipboard_sync.h
 * @brief Policy helpers for clipboard sync: the per-session offer decision and
 *        the reference payload that points at an out-of-band blob.
 *
 * The offer decision is made once per session and logged with a fixed word, so a
 * report that clipboard sync "does not work" can be answered from the log without
 * waiting for the user to copy anything.
 *
 * A reference payload is the JSON carried inside a clipboard frame whose kind is
 * ref, naming a blob stored outside the control stream:
 *
 * @code
 * { "type": "ref", "id": "<uuid>", "mime": "image/png", "size": 12345 }
 * @endcode
 *
 * `type` may be absent and then means ref. Anything else is rejected.
 */
#pragma once

// standard includes
#include <array>
#include <cstdint>
#include <mutex>
#include <span>
#include <string>
#include <vector>

namespace clipboard_sync {
  /** @brief Compare inbound clipboard bytes in logs within one streaming session. */
  class fingerprints_t {
  public:
    /** @brief Generate a private, ephemeral key for this session. */
    fingerprints_t();
    /** @brief Clear the session key. */
    ~fingerprints_t();
    fingerprints_t(const fingerprints_t &) = delete;
    fingerprints_t &operator=(const fingerprints_t &) = delete;

    /** @brief Return a 96-bit keyed tag in hex, or unavailable on crypto failure. */
    std::string tag(std::span<const std::uint8_t> bytes) const;

  private:
    std::array<unsigned char, 32> key_ {};  ///< Never logged or persisted.
    bool ready_;  ///< Whether the random key was generated successfully.
  };

  /** @brief Result of applying a client clipboard item to the host. */
  enum class write_result_e {
    applied,  ///< Replaced the clipboard.
    duplicate,  ///< The same item still owns the clipboard.
    failed,  ///< The platform refused the write.
  };

  /** @brief Last successful text or image write for one session across both transports. */
  class receiver_t {
  public:
    /** @brief Apply the payload unless the same kind and bytes still own the pasteboard. */
    write_result_e receive(bool image, std::span<const std::uint8_t> bytes, std::uint32_t token = 0);

  private:
    std::mutex mutex_;  ///< Serialize control and HTTP writes for this session.
    fingerprints_t fingerprints_;  ///< Session-local tags, never plaintext.
    std::string last_tag_;  ///< Last successfully applied payload tag.
    std::int64_t generation_ = -1;  ///< Pasteboard generation owned by the last write.
    bool last_image_ = false;  ///< Whether the last payload was an image.
  };

  /**
   * @brief Enumerates clipboard exchanges counted for a streaming session.
   *
   * The summary written when a session ends reports these three, so an item
   * carried over HTTP has to be counted here as well as over the control stream,
   * or the summary reads as though nothing arrived. It lives here rather than
   * beside the session because both the RTSP and nvhttp headers need it and
   * neither can see the other's session type.
   */
  enum class clipboard_event_e : std::uint8_t {
    inbound_applied,  ///< An item arrived from the client and reached the clipboard.
    inbound_dropped,  ///< An item arrived from the client and was refused.
    outbound_sent,  ///< An item left for the client.
  };

  /**
   * @brief Enumerates why clipboard sync was or was not offered to a session.
   *
   * The names are fixed lower-case words because they reach the log.
   */
  enum class offer_e : std::uint8_t {
    unknown,  ///< No decision was made for the session.
    off_config,  ///< clipboard_sync is disabled in the configuration.
    offered,  ///< The setting is on, so clipboard sync is offered.
  };

  /**
   * @brief Stable name for an offer decision.
   *
   * @param offer Decision to name.
   * @return Lower-case name used in log lines.
   */
  const char *offer_name(offer_e offer);

  /**
   * @brief Decide whether clipboard sync is offered for a session.
   *
   * There is no client-side capability to consult. The client advertises
   * clipboard support nowhere: its x-ml-general.featureFlags bit space carries
   * FEC status, session id and DualSense haptics, and no clipboard bit. The
   * host advertises in x-ss-general.featureFlags and a client that understands
   * the packet takes part, so the only host-side decision is the setting.
   *
   * @param sync_enabled Value of the clipboard_sync configuration.
   * @return The decision, which the caller logs once per session.
   */
  offer_e decide(bool sync_enabled);

  /**
   * @brief Reference to a blob held outside the control stream.
   */
  struct ref_t {
    std::string id {};  ///< Blob identifier minted by the blob store.
    std::string mime {};  ///< MIME type of the referenced bytes.
    std::uint64_t size {};  ///< Declared size of the referenced bytes.
  };

  /**
   * @brief Encode a reference as the JSON payload of a ref frame.
   *
   * @return UTF-8 JSON bytes.
   */
  std::vector<std::uint8_t> build_ref(const ref_t &ref);

  /**
   * @brief Legacy single-file offer announced by a kind 4 frame.
   */
  struct file_offer_t {
    std::string id {};  ///< 64-hex identifier of the file bytes.
    std::string name {};  ///< File name, never containing a slash.
    std::uint64_t size {};  ///< Declared size of the file bytes.
  };

  /**
   * @brief Encode a legacy single-file offer as the JSON payload of a file_offer frame.
   *
   * @return UTF-8 JSON bytes.
   */
  std::vector<std::uint8_t> build_file_offer(const file_offer_t &offer);

  /**
   * @brief Decode a legacy single-file offer from a file_offer frame payload.
   *
   * @param payload Frame payload bytes.
   * @param out Decoded offer.
   * @return True when the payload is a well formed legacy offer.
   */
  bool parse_file_offer(std::span<const std::uint8_t> payload, file_offer_t &out);

  /**
   * @brief Decode a reference from a ref frame payload.
   *
   * The payload must be JSON with a usable id and MIME type, a finite non-negative
   * size, and either no type or the type ref.
   *
   * @param payload Frame payload bytes.
   * @param out Decoded reference.
   * @return True when the payload is a well formed reference.
   */
  bool parse_ref(std::span<const std::uint8_t> payload, ref_t &out);
}  // namespace clipboard_sync
