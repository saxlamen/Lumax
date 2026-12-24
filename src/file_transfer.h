/**
 * @file src/file_transfer.h
 * @brief Host-side file pull state for clipboard kind 5.
 *
 * A client offers a single file with a kind 4 manifest. The host pulls it in
 * 4 MiB chunks: it issues kind 5 pull requests and the client answers each
 * with a chunk POST to /api/v1/file-transfer/chunk/<ticket>.
 */
#pragma once

// standard includes
#include <cstdint>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <vector>

// local includes
#include "src/clipboard_sync.h"

namespace file_transfer {
  /**
   * @brief Parse a kind 4 offer manifest, version 2 single-file or legacy.
   *
   * @param payload Frame payload bytes.
   * @param out Decoded offer.
   * @return True when the payload is a well formed single-file offer.
   */
  bool parse_offer(std::span<const std::uint8_t> payload, clipboard_sync::file_offer_t &out);

  /**
   * @brief Store an offer as the active pull, replacing any previous one.
   *
   * @param offer Offer to pull.
   * @return True when stored.
   */
  bool store_offer(const clipboard_sync::file_offer_t &offer);

  /**
   * @brief Whether an offer is awaiting a pull or a chunk.
   */
  bool active();

  /**
   * @brief Whether a pull ticket is awaiting its chunk.
   */
  bool awaiting_chunk();

  /**
   * @brief Build the next kind 5 pull request and mark it as awaiting.
   *
   * @return JSON pull request, or nothing when complete or no offer is active.
   */
  std::optional<std::vector<std::uint8_t>> next_pull();

  /**
   * @brief Outcome of accepting one chunk.
   */
  enum class result_e : std::uint8_t {
    rejected,  ///< Ticket, error header or length did not match the pull.
    accepted,  ///< Chunk stored, more chunks remain.
    completed,  ///< Final chunk stored and file moved to its destination.
  };

  /**
   * @brief Accept one chunk POST for the pending ticket.
   *
   * @param ticket Ticket named by the request.
   * @param bytes Chunk bytes.
   * @param error X-File-Transfer-Error header, empty when the chunk is good.
   * @return Outcome of the chunk.
   */
  result_e accept_chunk(const std::string &ticket, std::span<const std::uint8_t> bytes, std::string_view error);

  /**
   * @brief Forget the awaiting ticket after a failed send.
   */
  void clear_awaiting();

  /**
   * @brief Whether the host has pasted the offered file (paste trigger).
   */
  bool paste_seen();

  /**
   * @brief Mark the offer as pasted, so the next pull may be sent.
   */
  void set_paste_seen();

  /**
   * @brief Destination path of the completed file, empty until complete.
   */
  std::string destination();
}  // namespace file_transfer
