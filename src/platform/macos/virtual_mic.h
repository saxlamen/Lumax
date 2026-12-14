/**
 * @file src/platform/macos/virtual_mic.h
 * @brief Host-side bridge from `mic_stream::consumer_t` to the macOS virtual microphone POSIX shared-memory ring.
 */
#pragma once

// standard includes
#include <cstdint>
#include <span>
#include <string>
#include <string_view>

// local includes
#include "src/mic_stream.h"
#include "src/platform/macos/mic_driver/mic_shm.h"
#include "src/platform/macos/mic_ring.h"

namespace platf::macos {

  using mic_shm::k_shm_magic;
  using mic_shm::k_shm_name;
  using mic_shm::k_shm_version;
  using mic_shm::shm_layout_t;
  constexpr std::string_view k_driver_bundle_path {"/Library/Audio/Plug-Ins/HAL/LumaxMic.driver"};  ///< Expected CoreAudio HAL plug-in bundle path.

  /**
   * @brief Installation state of the Lumax virtual microphone CoreAudio HAL plug-in.
   */
  enum class driver_state_e {
    not_installed,  ///< Driver bundle is not present under `/Library/Audio/Plug-Ins/HAL`.
    installed,  ///< Installed driver matches the bundled version.
    update_available,  ///< Installed driver differs from the bundled version.
  };

  /**
   * @brief Locate the bundled `LumaxMic.driver` inside the running `.app` or beside the executable.
   *
   * @return Path to the bundled driver directory, or an empty string if not found.
   */
  [[nodiscard]] std::string bundled_driver_path();

  /**
   * @brief Compare an installed driver bundle against a bundled driver bundle.
   *
   * @param installed_path Path to the installed `.driver` bundle.
   * @param bundled_path Path to the bundled `.driver` bundle (may be empty).
   * @return Installation and update state.
   */
  [[nodiscard]] driver_state_e driver_state_for_paths(std::string_view installed_path, std::string_view bundled_path);

  /**
   * @brief Check the installation and update state of `/Library/Audio/Plug-Ins/HAL/LumaxMic.driver`.
   *
   * @return Current `driver_state_e`.
   */
  [[nodiscard]] driver_state_e driver_state();

  /**
   * @brief Install or update `LumaxMic.driver` into `/Library/Audio/Plug-Ins/HAL` with admin privileges and reload `coreaudiod`.
   *
   * @return True if installation and `coreaudiod` reload succeeded.
   */
  bool install_driver();

  /**
   * @brief Remove `LumaxMic.driver` from `/Library/Audio/Plug-Ins/HAL` with admin privileges and reload `coreaudiod`.
   *
   * @return True if removal and `coreaudiod` reload succeeded.
   */
  bool uninstall_driver();

  /**
   * @brief `mic_stream::consumer_t` bridge that writes decoded client microphone frames into POSIX shared memory.
   *
   * Creates or opens the POSIX shared-memory object (`shm_open` + `fchmod(0666)` + `ftruncate` + `mmap`)
   * so `_coreaudiod` (uid 202) can map it read/write to advance `read_index`, and forwards decoded
   * mono 48 kHz `int16_t` frames into `mic_ring::ring_buffer_t`.
   */
  class virtual_mic_t final: public mic_stream::consumer_t {
  public:
    /**
     * @brief Construct a virtual microphone bridge targeting the given POSIX shared-memory name.
     *
     * @param shm_name POSIX shared-memory object name (defaults to `k_shm_name`).
     */
    explicit virtual_mic_t(std::string shm_name = std::string(k_shm_name));

    /**
     * @brief Stop the virtual microphone and unmap shared memory.
     */
    ~virtual_mic_t() override;

    virtual_mic_t(const virtual_mic_t &) = delete;
    virtual_mic_t &operator=(const virtual_mic_t &) = delete;

    /**
     * @brief Open or create the POSIX shared-memory segment, map it, and initialize the ring buffer.
     *
     * @return True if shared memory is mapped and initialized.
     */
    bool start();

    /**
     * @brief Deactivate the stream, clear ring indices, and unmap the shared-memory segment.
     */
    void stop();

    /**
     * @brief Deliver one decoded client microphone frame (`mic_stream::consumer_t` interface).
     *
     * @param frame Mono 48 kHz `int16_t` samples.
     */
    void on_audio_frame(std::span<const std::int16_t> frame) override;

    /**
     * @brief Mark the stream active and push mono 48 kHz `int16_t` samples into the shared ring buffer.
     *
     * @param samples Mono 48 kHz `int16_t` samples.
     */
    void on_mic_frame(std::span<const std::int16_t> samples);

    /**
     * @brief Update the shared ring buffer's active stream flag.
     *
     * @param active True to mark the microphone stream active; false to output silence.
     */
    void set_active(bool active);

    /**
     * @brief Return whether the shared-memory segment is currently mapped.
     *
     * @return True when `start()` has succeeded and `stop()` has not been called.
     */
    [[nodiscard]] bool is_started() const noexcept;

    /**
     * @brief Return the POSIX shared-memory object name configured for this instance.
     *
     * @return Shared-memory object name.
     */
    [[nodiscard]] const std::string &shm_name() const noexcept;

    /**
     * @brief Return a pointer to the mapped shared-memory layout, or `nullptr` if not started.
     *
     * @return Mapped `shm_layout_t` pointer, or `nullptr`.
     */
    [[nodiscard]] shm_layout_t *layout() noexcept;

    /**
     * @brief Return a const pointer to the mapped shared-memory layout, or `nullptr` if not started.
     *
     * @return Mapped `shm_layout_t` const pointer, or `nullptr`.
     */
    [[nodiscard]] const shm_layout_t *layout() const noexcept;

    /**
     * @brief Check whether the Lumax virtual microphone CoreAudio HAL plug-in bundle is installed.
     *
     * @return True if `/Library/Audio/Plug-Ins/HAL/LumaxMic.driver` exists.
     */
    [[nodiscard]] static bool is_driver_installed() noexcept;

  private:
    std::string shm_name_;  ///< POSIX shared-memory object name.
    shm_layout_t *layout_ {nullptr};  ///< Mapped shared-memory layout, or `nullptr` when stopped.
  };

  /**
   * @brief Return the host-wide virtual microphone bridge instance.
   *
   * @return Reference to the process-wide `virtual_mic_t`.
   */
  virtual_mic_t &host_virtual_mic();

  /**
   * @brief Deactivate the host-wide virtual microphone so `LumaxMic.driver` outputs silence immediately.
   */
  void deactivate_virtual_mic();

  /**
   * @brief Return whether the given driver state warrants prompting the user to update at startup.
   *
   * @param state Current `driver_state_e`.
   * @return True only when `state` is `driver_state_e::update_available`.
   */
  [[nodiscard]] bool should_prompt_driver_update(driver_state_e state) noexcept;

  /**
   * @brief Check at startup whether an installed `LumaxMic.driver` needs an update and prompt to install it.
   */
  void check_and_prompt_driver_update();

}  // namespace platf::macos
