/**
 * @file src/system_tray.h
 * @brief Declarations for the system tray icon and notification system.
 */
#pragma once

// standard includes
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#ifdef __APPLE__
  // local includes
  #include "platform/macos/virtual_display.h"
#endif

namespace safe {
  template<class T>
  class event_t;
}

#if defined(_WIN32) || defined(__APPLE__)
namespace lvh {
  struct LicenseStatus;
}
#endif

#ifdef __APPLE__
namespace platf::macos {
  enum class driver_state_e;
}
#endif

/**
 * @brief Handles the system tray icon and notification system.
 */
namespace system_tray {
  /**
   * @brief Callback for opening the UI from the system tray.
   * @param item The tray menu item.
   */
  void tray_open_ui_cb([[maybe_unused]] struct tray_menu *item);

  /**
   * @brief Callback for opening GitHub Sponsors from the system tray.
   * @param item The tray menu item.
   */
  void tray_donate_github_cb([[maybe_unused]] struct tray_menu *item);

  /**
   * @brief Callback for opening Patreon from the system tray.
   * @param item The tray menu item.
   */
  void tray_donate_patreon_cb([[maybe_unused]] struct tray_menu *item);

  /**
   * @brief Callback for opening PayPal donation from the system tray.
   * @param item The tray menu item.
   */
  void tray_donate_paypal_cb([[maybe_unused]] struct tray_menu *item);

#if defined(_WIN32) || defined(__APPLE__)
  /**
   * @brief Callback for opening Virtual HID Broker license settings in the Web UI.
   * @param item The tray menu item.
   */
  void tray_virtualhid_license_cb([[maybe_unused]] struct tray_menu *item);

  /**
   * @brief Callback for opening the latest Virtual HID Broker release.
   * @param item The tray menu item.
   */
  void tray_virtualhid_download_cb([[maybe_unused]] struct tray_menu *item);
#endif

  /**
   * @brief Callback for resetting display device configuration.
   * @param item The tray menu item.
   */
  void tray_reset_display_device_config_cb([[maybe_unused]] struct tray_menu *item);

  /**
   * @brief Callback for restarting Sunshine from the system tray.
   * @param item The tray menu item.
   */
  void tray_restart_cb([[maybe_unused]] struct tray_menu *item);

  /**
   * @brief Callback for exiting Sunshine from the system tray.
   * @param item The tray menu item.
   */
  void tray_quit_cb([[maybe_unused]] struct tray_menu *item);

  /**
   * @brief Initializes the system tray without starting a loop.
   * @return 0 if initialization was successful, non-zero otherwise.
   */
  int init_tray();

  /**
   * @brief Processes a single tray event iteration.
   * @return 0 if processing was successful, non-zero otherwise.
   */
  int process_tray_events();

  /**
   * @brief Process tray events until exit and notify the application's workers.
   *
   * If tray initialization failed, wait for the application's shutdown event instead
   * of stopping its workers. An initialized tray still requests shutdown when its loop exits.
   *
   * @param shutdown_event Event used to stop Sunshine's server threads.
   */
  void run_tray_until_exit(const std::shared_ptr<safe::event_t<bool>> &shutdown_event);

  /**
   * @brief Exit the system tray.
   * @return 0 after exiting the system tray.
   */
  int end_tray();

  /**
   * @brief Set the playing tray icon and name the current app in the notification and tooltip.
   *
   * @param app_name Name of the app whose stream started.
   */
  void update_tray_playing(std::string app_name);

  /**
   * @brief Set the paused tray icon and name the current app in the notification and tooltip.
   *
   * @param app_name Name of the app that remains running after streaming pauses.
   */
  void update_tray_pausing(std::string app_name);

  /**
   * @brief Restore the default tray icon and notify that the current app stopped.
   *
   * @param app_name Name of the app that stopped.
   */
  void update_tray_stopped(std::string app_name);

  /**
   * @brief Spawns a notification for PIN Pairing. Clicking it opens the PIN Web UI Page
   */
  void update_tray_require_pin();

#if defined(_WIN32) || defined(__APPLE__)
  /**
   * @brief Update the Virtual HID Broker license submenu and optional notification.
   *
   * @param license Latest machine license details.
   * @param notify_if_unlicensed Whether to notify the user when the broker needs a license.
   */
  void update_tray_virtualhid_license(const lvh::LicenseStatus &license, bool notify_if_unlicensed);

  /**
   * @brief Query the Virtual HID Broker license and prepare the startup tray state.
   */
  void prepare_tray_virtualhid_license();

  /**
   * @brief Show an update notification for an unsupported Virtual HID Broker.
   *
   * Preserve existing notifications when the controller switch is off, the selected backend does not
   * use the broker, or the broker is absent or supported.
   *
   * @param installed Whether the broker is installed.
   * @param version Installed broker version.
   * @param version_compatible Whether Sunshine supports the installed version.
   * @param supported_versions User-visible supported version range.
   */
  void update_tray_virtualhid_driver(
    bool installed,
    std::string_view version,
    bool version_compatible,
    std::string_view supported_versions
  );

  /**
   * @brief Query the Virtual HID Broker version and prepare its startup notification.
   */
  void prepare_tray_virtualhid_driver();
#endif

  /**
   * @brief Republish the macOS system tray menu so virtual display and microphone entries reflect current state.
   */
  void refresh_macos_virtual_devices();

  /**
   * @brief Show a notification when a new stream keeps an active virtual display's mode.
   *
   * @param active_width Current virtual display width in pixels.
   * @param active_height Current virtual display height in pixels.
   * @param active_fps Current virtual display refresh rate in Hz.
   * @param requested_width Newly requested width in pixels.
   * @param requested_height Newly requested height in pixels.
   * @param requested_fps Newly requested refresh rate in Hz.
   */
  void notify_virtual_display_busy(
    int active_width,
    int active_height,
    int active_fps,
    int requested_width,
    int requested_height,
    int requested_fps
  );

  /**
   * @brief Show a notification when a clipboard item was not synced.
   *
   * The reason is written by the caller so this stays free of clipboard types, and
   * the tray keeps the pointer, so it is copied into storage here.
   *
   * @param reason Sentence naming the item and why it was not sent.
   */
  void notify_clipboard_failure(std::string_view reason);

  /**
   * @brief Show a notification for received files or folders; clicking reveals them in Finder.
   *
   * @param paths Top-level destination paths of the received items.
   */
  void notify_file_received(const std::vector<std::string> &paths);

  /**
   * @brief Initializes and runs the system tray in a separate thread.
   * @return 0 if initialization was successful, non-zero otherwise.
   */
  int init_tray_threaded();

#ifdef SUNSHINE_TESTS
  /**
   * @brief Get the tray data used by the system tray implementation.
   *
   * @return Read-only tray data for unit-test assertions.
   */
  const struct tray &tray_data_for_testing();

  /**
   * @brief Check whether the system tray is initialized.
   *
   * @return true if the system tray is initialized; otherwise, false.
   */
  bool tray_initialized_for_testing();

  /**
   * @brief Restore the persistent tray data to its initial state between tests.
   */
  void reset_tray_data_for_testing();

  /**
   * @brief Override whether the native gamepad path can serve input.
   *
   * The probe creates a throwaway HID device once per process and caches the answer, so a test
   * cannot drive it and can only choose it. Unset means the production answer is used. The tray
   * menu is not rebuilt by this call; use rebuild_tray_menu_for_testing() afterwards.
   *
   * @param available Reported availability, or no value to fall back to the probe.
   */
  void set_native_gamepad_available_for_testing(const std::optional<bool> available);

  /**
   * @brief Override whether every required macOS permission is granted.
   *
   * The real answer follows System Settings for this machine, so a test can only choose it.
   * Unset means the live checklist is read. The tray menu is not rebuilt by this call; use
   * rebuild_tray_menu_for_testing() afterwards.
   *
   * @param granted Reported answer, or no value to fall back to the live checklist.
   */
  void set_permissions_all_granted_for_testing(const std::optional<bool> granted);

  /**
   * @brief Rebuild the top-level tray menu from the conditions that apply right now.
   */
  void rebuild_tray_menu_for_testing();

  #ifdef __APPLE__
  /**
   * @brief Run the prevent-sleep tray handler directly instead of through the main queue.
   *
   * The production click is forwarded to the main queue by the tray callback; a test drives the
   * handler itself so the setting, the persisted configuration and the assertion can be checked
   * without an event loop.
   */
  void run_prevent_sleep_item_request_for_testing();

  /**
   * @brief Override the virtual microphone driver state used to build the macOS tray label.
   *
   * @param state Reported driver state, or no value to query the filesystem.
   */
  void set_virtual_mic_driver_state_for_testing(const std::optional<platf::macos::driver_state_e> state);

  /**
   * @brief Override the virtual display status used to build the macOS Virtual Display submenu.
   *
   * @param status Reported virtual display status, or no value to query the live helper/daemon.
   */
  void set_virtual_display_status_for_testing(const std::optional<virtual_display_status_t> &status);
  #endif

  /**
   * @brief Resolve a tray resource path using the production platform logic.
   *
   * @param relative_path Resource path relative to the executable or application bundle.
   * @return Stable resource path used by the tray backend.
   */
  const char *resource_path_for_testing(const char *relative_path);

  /**
   * @brief Resolve all tray icon paths using the production platform logic.
   */
  void resolve_tray_icon_paths_for_testing();
#endif
}  // namespace system_tray
