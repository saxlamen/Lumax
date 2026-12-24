/**
 * @file src/clipboard_blob_store.h
 * @brief In-memory TTL-bounded storage for clipboard payloads that exceed the
 *        encrypted control stream's single-frame limit.
 *
 * A client that copies something too large for one frame uploads the bytes here
 * over HTTPS and then sends a small reference frame naming the blob. The host
 * resolves that reference by reading the blob back out of this store.
 *
 * The identifier is a bearer capability: any HTTPS-authenticated client that
 * learns it can fetch the bytes without further per-blob authorisation. That is
 * why the identifier comes from a cryptographically strong source rather than a
 * cheap counter.
 *
 * Eviction policy:
 *   - Each blob expires after `kBlobTtlSeconds` past its most recent put. Reads
 *     do not extend the expiry, so a client may retry a failed fetch.
 *   - Total resident bytes are capped by `kMaxStoreBytes`. When a put would
 *     exceed it the oldest blobs are dropped first, whether or not their expiry
 *     has passed.
 *
 * Nothing survives a restart. Clipboard items are short-lived, and the reference
 * that points at a blob travels over a live session, so losing the store only
 * costs an item that was already about to expire.
 *
 * Threading: every function is safe to call from any thread.
 */
#pragma once

// standard includes
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace clipboard_blob_store {
  /**
   * @brief Largest single blob accepted by a put.
   */
  constexpr std::size_t kMaxBlobBytes = 50ULL * 1024 * 1024;

  /**
   * @brief Largest total number of bytes held across every blob.
   */
  constexpr std::size_t kMaxStoreBytes = 200ULL * 1024 * 1024;

  /**
   * @brief Seconds a blob survives its most recent put.
   */
  constexpr int kBlobTtlSeconds = 60;

  /**
   * @brief Outcome of a put.
   */
  struct put_result_t {
    std::string id {};  ///< Minted identifier, empty when the put failed.
    bool ok {};  ///< Whether the blob was stored.
    std::string err {};  ///< Fixed reason word when the put failed.
  };

  /**
   * @brief Outcome of a get.
   */
  struct get_result_t {
    bool found {};  ///< Whether a live blob answered the identifier.
    std::vector<std::uint8_t> bytes {};  ///< Stored bytes.
    std::string mime {};  ///< MIME type recorded at put time.
  };

  /**
   * @brief Counters describing what the store currently holds.
   */
  struct stats_t {
    std::size_t entries {};  ///< Number of live blobs.
    std::size_t bytes {};  ///< Total bytes held.
  };

  /**
   * @brief Limits the store applies to what it holds.
   *
   * Every member defaults to the production value. Replacing them lets a test
   * observe eviction and expiry without allocating hundreds of megabytes or
   * waiting a minute.
   */
  struct limits_t {
    std::size_t max_blob_bytes {kMaxBlobBytes};  ///< Largest single blob accepted.
    std::size_t max_store_bytes {kMaxStoreBytes};  ///< Largest total bytes held.
    int ttl_seconds {kBlobTtlSeconds};  ///< Seconds a blob survives its most recent put.
  };

  /**
   * @brief Replace the limits the store applies.
   *
   * @param limits Limits to use for later puts and evictions.
   */
  void set_limits(limits_t limits);

  /**
   * @brief Report the limits currently in force.
   *
   * @return The active limits.
   */
  limits_t limits();

  /**
   * @brief Store bytes and mint an identifier for them.
   *
   * @param bytes Payload to store.
   * @param mime MIME type recorded alongside the payload.
   * @return The minted identifier, or a fixed reason word on failure.
   */
  put_result_t put(std::vector<std::uint8_t> bytes, std::string mime);

  /**
   * @brief Store bytes under a caller-chosen identifier.
   *
   * @param bytes Payload to store.
   * @param mime MIME type recorded alongside the payload.
   * @param id Caller-chosen identifier, used as-is.
   * @return The identifier, or a fixed reason word on failure.
   */
  put_result_t put_with_id(std::vector<std::uint8_t> bytes, std::string mime, std::string id);

  /**
   * @brief Look up a blob by identifier.
   *
   * @param id Identifier minted by put.
   * @return The stored bytes and MIME type, or nothing when missing or expired.
   */
  get_result_t get(const std::string &id);

  /**
   * @brief Drop every blob past its expiry.
   *
   * put calls this opportunistically; tests may call it directly.
   */
  void sweep_expired();

  /**
   * @brief Report what the store currently holds.
   *
   * @return Live blob count and total bytes.
   */
  stats_t stats();
}  // namespace clipboard_blob_store
