/**
 * @file src/platform/macos/virtual_display.h
 * @brief Declarations for CGVirtualDisplay-based virtual display management on macOS.
 */
#pragma once

#ifdef __cplusplus
extern "C" {
#endif

#include <stdbool.h>
#include <stdint.h>

  /**
   * @brief Create or reuse a persistent virtual display with the specified resolution and refresh rate.
   * @param width Display width in pixels.
   * @param height Display height in pixels.
   * @param fps Refresh rate in Hz.
   * @return The CGDirectDisplayID of the display, or 0 on failure.
   */
  uint32_t virtual_display_create(int width, int height, int fps);

  /**
   * @brief Restore the original main display while keeping the virtual display alive for reuse.
   */
  void virtual_display_deactivate(void);

  /**
   * @brief Destroy the currently active virtual display.
   */
  void virtual_display_destroy(void);

  /**
   * @brief Check whether the most recent virtual_display_create call reused an existing display.
   * @return true if an existing persistent virtual display was reused; false if newly created.
   */
  bool virtual_display_was_reused(void);

  /**
   * @brief Check whether the most recent virtual_display_create kept an existing display because another stream was active.
   * @return true if a conflicting resolution/fps request kept the active stream's display.
   */
  bool virtual_display_kept_for_active_session(void);

  /**
   * @brief Read the active virtual display's configured dimensions and refresh rate.
   * @param width Output width in pixels, or NULL.
   * @param height Output height in pixels, or NULL.
   * @param fps Output refresh rate in Hz, or NULL.
   */
  void virtual_display_get_active_mode(int *width, int *height, int *fps);

  /**
   * @brief Mark that a streaming session has started using the virtual display.
   */
  void virtual_display_mark_active(void);

  /**
   * @brief Snapshot of the macOS virtual display's current runtime and persistence state.
   */
  typedef struct virtual_display_status_t {
    bool active;  ///< True when a virtual display is currently active.
    uint32_t display_id;  ///< Active CoreGraphics display ID, or 0 when inactive.
    int width;  ///< Active display width in pixels, or 0 when inactive.
    int height;  ///< Active display height in pixels, or 0 when inactive.
    int fps;  ///< Active display refresh rate in Hz, or 0 when inactive.
    bool is_main;  ///< True when the virtual display is currently the main display.
    bool persistent;  ///< True when the persistent LaunchAgent plist is installed.
    bool keep_main;  ///< True when the persistent virtual display should remain the main display.
  } virtual_display_status_t;

  /**
   * @brief Get the display ID of the currently active virtual display.
   * @return The CGDirectDisplayID, or 0 if no virtual display is active.
   */
  uint32_t virtual_display_get_id(void);

  /**
   * @brief Query the current virtual display status and LaunchAgent persistence state.
   * @return Populated status snapshot.
   */
  virtual_display_status_t virtual_display_get_status(void);

  /**
   * @brief Enable or disable the persistent virtual display LaunchAgent.
   * @param enabled True to install and start the LaunchAgent and ensure the last mode; false to destroy and remove it.
   * @return true on success, false on failure.
   */
  bool virtual_display_set_persistent(bool enabled);

  /**
   * @brief Persist whether the persistent virtual display should remain the main display.
   * @param keep_main True to keep the virtual display as main outside active streams; false to restore main.
   * @return true on success, false on failure.
   */
  bool virtual_display_set_keep_main(bool keep_main);

  /**
   * @brief Disconnect any active virtual display and restore the original main display.
   */
  void virtual_display_disconnect(void);

  /**
   * @brief Ensure the persistent virtual display daemon and last saved mode are active at startup.
   */
  void virtual_display_ensure_persistent_on_startup(void);

  /**
   * @brief Notify any persistent virtual display daemon before the host app relaunches for an update.
   */
  void virtual_display_prepare_for_update(void);

#ifdef __cplusplus
}
#endif
