/**
 * @file src/file_transfer.h
 * @brief Host-side file pull state for clipboard kind 5.
 *
 * A client offers one or more files and folders with a kind 4 manifest. The
 * host pulls every non-empty file in 4 MiB chunks: it issues kind 5 pull
 * requests naming the entry index, offset and length, and the client answers
 * each with a chunk POST to /api/v1/file-transfer/chunk/<ticket>.
 */
#pragma once

// standard includes
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace file_transfer {
  /**
   * @brief One entry in a client file offer manifest.
   */
  struct file_entry_t {
    std::string path {};  ///< Slash-separated relative path from the offer root.
    std::uint64_t size {};  ///< Byte length for regular files; zero for directories.
    bool dir {};  ///< True when this entry represents a directory.
  };

  /**
   * @brief Validated client file offer ready to be pulled.
   */
  struct offer_t {
    std::string id {};  ///< 64-character lowercase hex identifier from the client.
    std::vector<file_entry_t> entries {};  ///< Files and folders in manifest order.
    std::uint64_t total_size {};  ///< Sum of all file entry sizes in bytes.
  };

  /**
   * @brief Build a collision-free sibling name such as "report (2).pdf".
   *
   * @param name Base file or directory name.
   * @param is_dir True for directories, whose suffix always goes at the end.
   * @param suffix Collision counter starting at 2.
   * @return Renamed file or directory name.
   */
  std::string collision_name(std::string_view name, bool is_dir, std::size_t suffix);

  /**
   * @brief Parse a kind 4 offer manifest, version 2 multi-entry or legacy single-file.
   *
   * @param payload Frame payload bytes.
   * @param out Decoded offer.
   * @return True when the payload is a well-formed offer.
   */
  bool parse_offer(std::span<const std::uint8_t> payload, offer_t &out);

  /**
   * @brief Store an offer as the active pull, cleaning up and replacing any previous one.
   *
   * @param offer Offer to pull.
   * @return True when stored and staged.
   */
  bool store_offer(const offer_t &offer);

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
    rejected,  ///< Ticket, error header, length or filesystem write failed.
    accepted,  ///< Chunk stored, more chunks or files remain.
    completed,  ///< Final chunk stored and all entries moved to their destination.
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
   * @brief Abort an in-progress transfer and remove its staging directory.
   *
   * Already-completed transfers keep their recorded destinations.
   */
  void abort_active();

  /**
   * @brief First top-level destination path of the completed transfer, empty until complete.
   */
  std::string destination();

  /**
   * @brief All top-level destination paths of the completed transfer, empty until complete.
   */
  std::vector<std::string> destinations();
}  // namespace file_transfer
