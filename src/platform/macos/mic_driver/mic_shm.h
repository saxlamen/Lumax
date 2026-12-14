/**
 * @file src/platform/macos/mic_driver/mic_shm.h
 * @brief Shared-memory constants and layout shared between Lumax host and LumaxMic.driver.
 */
#pragma once

// standard includes
#include <cstdint>
#include <type_traits>

// local includes
#include "src/platform/macos/mic_ring.h"

namespace platf::macos::mic_shm {

  inline constexpr const char *k_shm_name = "/lumax_mic_v1";  ///< POSIX shared-memory object name (<= 31 chars).
  inline constexpr std::uint32_t k_shm_magic = 0x4C4D4943U;  ///< Shared-memory layout magic ('LMIC').
  inline constexpr std::uint32_t k_shm_version = 1U;  ///< Shared-memory layout version.

  /**
   * @brief Shared-memory layout mapped by both the Lumax host (writer) and LumaxMic.driver (reader).
   */
  struct shm_layout_t {
    std::uint32_t magic {k_shm_magic};  ///< Validation magic (`k_shm_magic`).
    std::uint32_t version {k_shm_version};  ///< Layout version (`k_shm_version`).
    platf::macos::mic_ring::ring_buffer_t ring {};  ///< Lock-free SPSC mono 48 kHz int16 PCM ring buffer.
  };

  static_assert(std::is_standard_layout_v<shm_layout_t>, "shm_layout_t must be standard layout for shared memory");

}  // namespace platf::macos::mic_shm
