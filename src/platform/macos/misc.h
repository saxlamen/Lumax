/**
 * @file src/platform/macos/misc.h
 * @brief Miscellaneous declarations for macOS platform.
 */
#pragma once

// standard includes
#include <filesystem>
#include <vector>

// local includes
#include "src/platform/permissions.h"

namespace platf {
  /**
   * @brief Action to take when a macOS privacy permission is unavailable.
   */
  enum class permission_request_action_t {
    none,  ///< No startup action is needed after an earlier request.
    prompt,  ///< Ask macOS for the native permission.
    settings,  ///< Open the permission's settings pane.
  };

  /**
   * @brief Choose a privacy action without repeating a macOS startup prompt.
   *
   * @param granted Whether the native preflight check reports access.
   * @param previous_state Zero before a request, one after a request, or two after a grant.
   * @param startup Whether this action is part of automatic startup checks.
   * @param retry_manual_request Whether a user-initiated action should retry the native request.
   * @return The action to perform.
   */
  permission_request_action_t permission_request_action(bool granted, int previous_state, bool startup, bool retry_manual_request);

  /**
   * @brief Check whether the macOS version has Local Network privacy controls.
   *
   * @param major_version macOS major version number.
   * @return True on macOS 15 and newer.
   */
  bool supports_local_network_privacy(int major_version);

  /**
   * @brief Decide whether startup should initiate a native permission request.
   *
   * @param permission Permission status and requirement for the active configuration.
   * @param notifications_enabled Whether the system tray uses notifications.
   * @return True when a missing permission should be requested.
   */
  bool should_request_startup_permission(const permission_status_t &permission, bool notifications_enabled);

  /**
   * @brief Request missing permissions needed at startup.
   *
   * @param notifications_enabled Whether the running build shows tray notifications.
   */
  void request_startup_permissions(bool notifications_enabled);

  /**
   * @brief Probe system audio once on startup when no custom sink is configured.
   *
   * The operating system has no passive tap authorization query. Later streams
   * may request access again if the user removes permission.
   */
  void request_startup_system_audio_permission();

  /**
   * @brief Decide whether a one-time startup system audio probe is due.
   *
   * @param has_custom_sink Whether Sunshine uses a custom audio sink.
   * @param previously_requested Whether a startup probe was already attempted.
   * @return True only for the first native system audio startup probe.
   */
  bool should_request_startup_system_audio_permission(bool has_custom_sink, bool previously_requested);

  /**
   * @brief Start and stop an unmuted Core Audio tap to request system audio access.
   *
   * @return True when the temporary tap started successfully.
   */
  bool request_system_audio_permission();

  /**
   * @brief Check whether macOS has granted screen-capture permission.
   *
   * @return True when Sunshine can capture the screen.
   */
  bool is_screen_capture_allowed();

  /**
   * @brief Whether screen capture is allowed right now, without the init() cache.
   *
   * is_screen_capture_allowed() only flips after platf::init() runs, which happens
   * later than the startup permission guide; the guide and the permissions module
   * need the live TCC answer instead of the cache's initial false.
   *
   * @return True when CGPreflightScreenCaptureAccess() reports access.
   */
  bool is_screen_capture_allowed_live();

  /**
   * @brief Whether this process can create a native virtual HID gamepad.
   *
   * Creating one needs the com.apple.developer.hid.virtual.device entitlement; when the
   * entitlement is missing or the system refuses the device, the native fallback path is
   * unavailable and a licensed Virtual HID Broker becomes the only route to a gamepad.
   * The probe creates a throwaway IOHIDUserDevice, so it runs once per process and is
   * cached afterwards.
   *
   * @return True when a native virtual gamepad can be created.
   */
  bool native_gamepad_available();

  /**
   * @brief Whether this system can register the application as a login item.
   *
   * @return True on systems with the login-item registration API, false on older macOS.
   */
  bool autostart_supported();

  /**
   * @brief Whether macOS is set to start this application at login.
   *
   * @return True when the login-item registration is enabled.
   */
  bool autostart_enabled();

  /**
   * @brief Turn the login-item registration for this application on or off.
   *
   * Only a bundle can be registered, so this does nothing for a command line build.
   *
   * @param enabled True to start at login.
   * @return True when macOS accepted the change.
   */
  bool set_autostart_enabled(bool enabled);

  /**
   * @brief Start this application at login the first time an installation runs.
   *
   * The default is on, and it is claimed once per installation so that turning it off sticks
   * until the application is reinstalled or rebuilt.
   */
  void ensure_autostart_default();

  /**
   * @brief Hold or release the assertion that keeps the system awake from idle sleep.
   *
   * A host that sleeps mid-session cannot be reached at all, so the useful behaviour is to stay
   * awake while Lumax runs rather than only while a session is active. The assertion prevents
   * idle sleep for the whole process lifetime while the option is enabled; a sleep the user
   * asks for from the menu bar still happens, and the display may still dim.
   *
   * @param enabled True to hold the assertion, false to release it.
   * @return True when the requested state holds afterwards.
   */
  bool set_prevent_sleep(bool enabled);

  /**
   * @brief Release the sleep-prevention assertion held by set_prevent_sleep().
   *
   * Every exit path ends the process without unwinding, so the release cannot rely on a guard.
   * Releasing when nothing is held, or releasing more than once, does nothing.
   */
  void release_sleep_assertion();

  /**
   * @brief Whether the sleep-prevention assertion is currently held.
   *
   * @return True when this process holds the IOPM assertion against idle sleep.
   */
  bool sleep_assertion_held();

  /**
   * @brief Start answering the quit requests macOS sends before relaunching an application.
   *
   * System Settings asks for a quit right after granting a permission, then relaunches the app,
   * which is the only way Screen Recording takes effect. Left to the default application delegate that
   * request is cancelled, which leaves the process running with its menu bar icon already gone.
   * Must be called from the thread that owns the tray.
   */
  void handle_quit_requests();

#ifdef __OBJC__
  namespace testing {
    /**
     * @brief Callback type used by tests to intercept main-queue quit replies without pumping CFRunLoop.
     */
    using quit_reply_scheduler_t = void (*)(void (^block)());

    /**
     * @brief Override how quit_requested schedules its termination reply (pass nullptr to restore).
     *
     * @param scheduler Custom scheduler, or nullptr to restore dispatch_async on the main queue.
     */
    void set_quit_reply_scheduler(quit_reply_scheduler_t scheduler);

    /**
     * @brief Invoke the macOS applicationShouldTerminate handler directly in unit tests.
     *
     * @param self_ The application delegate instance.
     * @param app The application (or test double) receiving replyToApplicationShouldTerminate:.
     * @return The NSApplicationTerminateReply value returned by the handler.
     */
    unsigned long quit_requested(id self_, id app);
  }  // namespace testing
#endif

  /**
   * @brief Ask macOS for screen-capture permission, prompting the user.
   *
   * This both shows the system dialog and registers the executable in the
   * Screen Recording list, which is what lets the user switch it on. The result
   * has to be re-read with is_screen_capture_allowed() afterwards, because the
   * user may dismiss the dialog or grant it later.
   */
  void request_screen_capture_access();

  /**
   * @brief Ask macOS for Accessibility, which is what posting events needs.
   *
   * The prompt option both shows the dialog and registers this executable in the Accessibility
   * list, which is what makes the entry appear for the user to switch on. This is the one
   * implementation behind the startup guide, the tray menu and the Web UI request, so none of
   * them can drift from the others. Read the grant back with AXIsProcessTrusted() afterwards,
   * because the user may dismiss the dialog or grant it later.
   */
  void request_accessibility();

  /**
   * @brief Configuration directory used by releases before the rename to Lumax.
   *
   * @return The directory the previous release wrote to, derived from appdata() so that both
   *         follow the same home directory lookup.
   */
  std::filesystem::path legacy_appdata();

  /**
   * @brief Copy configuration written before the rename into the current directory.
   *
   * Lumax 1.1.6 was the only release to use ~/.config/sunshine, and nothing moves those files on
   * its own, so an installation upgraded from it would start from defaults and silently ignore
   * the settings the user already had.
   *
   * A file whose name begins with "sunshine" is copied under the same name with "lumax" in its
   * place; everything else keeps its name, so apps.json, credentials and the two stamps are found
   * where the changelog says they are.
   *
   * The copy happens only when the current directory does not exist yet, which is the state an
   * upgrade is in and the state this runs before. That makes it one-shot on purpose: running it
   * again once the user has configuration in the new directory would resurrect files they deleted
   * on purpose.
   *
   * Nothing is removed. The old directory is left where it was, so reverting to the previous
   * release still finds the settings it reads.
   *
   * @param legacy_dir Directory written by the previous release.
   * @param current_dir Directory this build reads and writes.
   * @return The number of entries copied.
   */
  int migrate_legacy_config(const std::filesystem::path &legacy_dir, const std::filesystem::path &current_dir);
}  // namespace platf

namespace dyn {
  typedef void (*apiproc)();

  /**
   * @brief Load persisted state from its backing store.
   *
   * @param handle Native library or object handle used by the operation.
   * @param funcs Function table populated from the loaded library.
   * @param strict Whether missing functions should be treated as an error.
   * @return 0 when all required symbols are loaded; nonzero when loading fails.
   */
  int load(void *handle, const std::vector<std::tuple<apiproc *, const char *>> &funcs, bool strict = true);
  /**
   * @brief Return the native handle owned by the wrapper.
   *
   * @param libs List of libraries to probe for the requested symbol.
   * @return Native dynamic-library handle, or nullptr when no library can be opened.
   */
  void *handle(const std::vector<const char *> &libs);

}  // namespace dyn
