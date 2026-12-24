/**
 * @file src/clipboard_frame.h
 * @brief Wire codec for the clipboard sync control packet (0x5508).
 *
 * The clipboard travels on the control stream as an opaque payload that carries a
 * ten-byte version 1 header ahead of the actual bytes. This is the framing that
 * Moonlight clients already implement, so the host has to speak it rather than
 * sending bare UTF-8:
 *
 * @code
 * offset 0      u8   version, always 1
 * offset 1      u8   kind, 1 text, 2 PNG, 3 reference
 * offset 2..5   u32  token, little-endian, used to suppress echoes
 * offset 6..9   u32  payload length, little-endian
 * offset 10..   payload bytes
 * @endcode
 *
 * Every function here is pure: the codec keeps no platform state, so encode and
 * decode can be exercised without a window server. The only stateful piece is
 * echo_tokens_t, which remembers tokens so a client that hands back something we
 * just sent it does not trigger another broadcast.
 */
#pragma once

// standard includes
#include <cstddef>
#include <cstdint>
#include <deque>
#include <random>
#include <span>
#include <string_view>
#include <vector>

namespace clipboard_frame {
  /**
   * @brief Size of the version 1 header that precedes every payload.
   */
  constexpr std::size_t kHeaderSize = 10;

  /**
   * @brief Version byte written at offset 0 of every frame.
   */
  constexpr std::uint8_t kVersion = 1;

  /**
   * @brief Largest complete frame a conforming client accepts.
   *
   * Clients reject anything longer, so the host must not produce it. The value
   * also keeps the encrypted control envelope inside the protocol's 16-bit length
   * field: 8 bytes of envelope plus a 65504-byte rounded plaintext plus a 16-byte
   * GCM tag is 65528 bytes.
   */
  constexpr std::size_t kMaxFrameBytes = 65500;

  /**
   * @brief Largest payload that fits inside kMaxFrameBytes.
   */
  constexpr std::size_t kMaxPayloadBytes = kMaxFrameBytes - kHeaderSize;

  /**
   * @brief Number of recently issued tokens kept for echo suppression.
   */
  constexpr std::size_t kTokenHistory = 16;

  /**
   * @brief Payload categories carried by a clipboard frame.
   */
  // The values are on the wire: clients reject a kind outside 1..5, so text
  // cannot start at zero.
  enum class kind_e : std::uint8_t {
    text = 1,  ///< UTF-8 text
    png = 2,  ///< PNG image bytes
    ref = 3,  ///< Reference to an item stored outside the control stream
    file_offer = 4,  ///< File offer manifest (legacy single-file form)
    file_pull = 5,  ///< File pull request issued by the host pulling a client offer
  };

  /**
   * @brief Decoded clipboard frame.
   */
  struct frame_t {
    kind_e kind {};  ///< Payload category announced by the header.
    std::uint32_t token {};  ///< Echo-suppression token from the header.
    std::span<const std::uint8_t> payload {};  ///< View into the frame bytes, not a copy.
  };

  /**
   * @brief Stable name for a payload category.
   *
   * @param kind Category to name.
   * @return Lower-case name used in log lines.
   */
  const char *kind_name(kind_e kind);

  /**
   * @brief Encode a frame into out.
   *
   * The header is written in little-endian order and out is resized rather than
   * appended to, so repeated calls do not grow without bound.
   *
   * @param out Destination buffer, resized to the complete frame.
   * @param kind Payload category.
   * @param payload Payload bytes copied into the frame.
   * @param token Echo-suppression token recorded in the header.
   * @return True when the frame was written, false when the payload is oversized.
   */
  bool encode(std::vector<std::uint8_t> &out, kind_e kind, std::span<const std::uint8_t> payload, std::uint32_t token);

  /**
   * @brief Decode a frame received from a client.
   *
   * The length field is trusted only after it is checked against the buffer, so a
   * truncated or oversized frame is rejected instead of read past its end.
   *
   * @param frame Complete frame bytes including the header.
   * @param out Decoded frame, payload pointing into frame.
   * @return True when the frame is well formed.
   */
  bool decode(std::string_view frame, frame_t &out);

  /**
   * @brief Bounded history of tokens used to recognise echoes.
   *
   * All calls are expected to happen on the control broadcast thread, which owns
   * both the outbound poll and the inbound handler, so no locking is taken.
   */
  class echo_tokens_t {
  public:
    /**
     * @brief Create a history holding at most capacity tokens.
     *
     * @param capacity Maximum number of tokens retained.
     */
    explicit echo_tokens_t(std::size_t capacity = kTokenHistory);

    /**
     * @brief Draw a token and record it as recently issued.
     *
     * Issued tokens are never zero, so zero stays free to mean "no token".
     *
     * @param engine Source of randomness.
     * @return The token that was issued and remembered.
     */
    std::uint32_t issue(std::default_random_engine &engine);

    /**
     * @brief Record a token seen on the wire.
     *
     * Zero is ignored: a client that supplies no token sends zero for every item,
     * and remembering it would classify every later item as an echo of the first.
     *
     * @param token Token to remember.
     */
    void remember(std::uint32_t token);

    /**
     * @brief Report whether a token was issued or received recently.
     *
     * Zero never matches, for the same reason it is never remembered.
     *
     * @param token Token to look up.
     * @return True when the token is inside the retained history.
     */
    bool is_echo(std::uint32_t token) const;

    /**
     * @brief Forget every retained token.
     */
    void clear();

    /**
     * @brief Number of tokens currently retained.
     *
     * @return Size of the history.
     */
    std::size_t size() const;

  private:
    std::size_t capacity {};  ///< Maximum number of tokens retained.
    std::deque<std::uint32_t> tokens {};  ///< Retained tokens, oldest at the front.
  };
}  // namespace clipboard_frame
