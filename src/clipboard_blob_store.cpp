/**
 * @file src/clipboard_blob_store.cpp
 * @brief Storage implementation for out-of-band clipboard payloads.
 */
// standard includes
#include <chrono>
#include <cstring>
#include <deque>
#include <mutex>
#include <stdexcept>
#include <unordered_map>
#include <utility>

// local includes
#include "src/clipboard_blob_store.h"
#include "src/crypto.h"

namespace clipboard_blob_store {
  namespace {
    using clock_t = std::chrono::steady_clock;

    struct entry_t {
      std::vector<std::uint8_t> bytes {};  ///< Stored payload.
      std::string mime {};  ///< MIME type recorded at put time.
      clock_t::time_point expires {};  ///< Deadline after which the blob is stale.
    };

    std::mutex g_mutex;
    std::unordered_map<std::string, entry_t> g_entries {};  ///< Blobs by identifier.
    std::deque<std::string> g_order {};  ///< Identifiers in insertion order.
    std::size_t g_bytes {};  ///< Total bytes held.
    limits_t g_limits {};  ///< Limits applied to later puts.

    /**
     * @brief Mint a UUID-shaped identifier from the CSPRNG.
     *
     * The identifier is a bearer capability, so a failed CSPRNG must be reported
     * rather than quietly downgraded to a weaker source.
     *
     * @return Canonical 36-character lowercase hexadecimal identifier.
     * @throws std::runtime_error when the CSPRNG yields the wrong count.
     */
    std::string make_id() {
      const auto random = crypto::rand(16);
      if (random.size() != 16) {
        throw std::runtime_error {"clipboard_blob_store: CSPRNG failed"};
      }

      std::uint8_t raw[16];
      std::memcpy(raw, random.data(), sizeof(raw));

      // Force the version 4 nibble and the RFC 4122 variant bits.
      raw[6] = static_cast<std::uint8_t>((raw[6] & 0x0F) | 0x40);
      raw[8] = static_cast<std::uint8_t>((raw[8] & 0x3F) | 0x80);

      static constexpr char kHex[] = "0123456789abcdef";
      static constexpr int kSlots[16] = {0, 2, 4, 6, 9, 11, 14, 16, 19, 21, 24, 26, 28, 30, 32, 34};

      std::string id(36, '-');
      for (int i = 0; i < 16; ++i) {
        const auto position = static_cast<std::size_t>(kSlots[i]);
        id[position] = kHex[raw[i] >> 4];
        id[position + 1] = kHex[raw[i] & 0x0F];
      }

      return id;
    }

    /**
     * @brief Drop every blob whose expiry has passed.
     *
     * @param now Current time.
     * @pre The caller holds g_mutex.
     */
    void sweep_locked(clock_t::time_point now) {
      // Blobs share one TTL and are inserted in order, so walking from the front
      // and stopping at the first live blob reclaims everything expired.
      while (!g_order.empty()) {
        const auto entry = g_entries.find(g_order.front());
        if (entry == std::end(g_entries)) {
          g_order.pop_front();
          continue;
        }
        if (entry->second.expires > now) {
          break;
        }

        g_bytes -= entry->second.bytes.size();
        g_entries.erase(entry);
        g_order.pop_front();
      }
    }

    /**
     * @brief Drop the oldest blobs until an incoming size fits the cap.
     *
     * @param incoming Bytes about to be added.
     * @pre The caller holds g_mutex.
     */
    void evict_for_locked(std::size_t incoming) {
      while (!g_order.empty() && g_bytes + incoming > g_limits.max_store_bytes) {
        const auto entry = g_entries.find(g_order.front());
        if (entry == std::end(g_entries)) {
          g_order.pop_front();
          continue;
        }

        g_bytes -= entry->second.bytes.size();
        g_entries.erase(entry);
        g_order.pop_front();
      }
    }
  }  // namespace

  void set_limits(limits_t limits) {
    const std::lock_guard<std::mutex> lock(g_mutex);
    g_limits = limits;
  }

  limits_t limits() {
    const std::lock_guard<std::mutex> lock(g_mutex);
    return g_limits;
  }

  put_result_t put(std::vector<std::uint8_t> bytes, std::string mime) {
    std::string id;
    try {
      id = make_id();
    } catch (const std::exception &) {
      return {.id = {}, .ok = false, .err = "internal"};
    }
    return put_with_id(std::move(bytes), std::move(mime), std::move(id));
  }

  put_result_t put_with_id(std::vector<std::uint8_t> bytes, std::string mime, std::string id) {
    std::size_t max_blob_bytes;
    {
      const std::lock_guard<std::mutex> lock(g_mutex);
      max_blob_bytes = g_limits.max_blob_bytes;
    }

    if (bytes.size() > max_blob_bytes) {
      return {.id = {}, .ok = false, .err = "too_large"};
    }

    const auto now = clock_t::now();
    const std::lock_guard<std::mutex> lock(g_mutex);

    sweep_locked(now);
    evict_for_locked(bytes.size());

    const auto ttl = g_limits.ttl_seconds;
    g_entries.emplace(id, entry_t {
                            .bytes = std::move(bytes),
                            .mime = std::move(mime),
                            .expires = now + std::chrono::seconds(ttl),
                          });
    g_order.push_back(id);
    g_bytes += g_entries.at(id).bytes.size();

    return {.id = id, .ok = true, .err = {}};
  }

  get_result_t get(const std::string &id) {
    const std::lock_guard<std::mutex> lock(g_mutex);

    const auto now = clock_t::now();
    sweep_locked(now);

    const auto entry = g_entries.find(id);
    if (entry == std::end(g_entries) || entry->second.expires <= now) {
      return {.found = false, .bytes = {}, .mime = {}};
    }

    return {.found = true, .bytes = entry->second.bytes, .mime = entry->second.mime};
  }

  void sweep_expired() {
    const std::lock_guard<std::mutex> lock(g_mutex);
    sweep_locked(clock_t::now());
  }

  stats_t stats() {
    const std::lock_guard<std::mutex> lock(g_mutex);
    return {.entries = g_entries.size(), .bytes = g_bytes};
  }
}  // namespace clipboard_blob_store
