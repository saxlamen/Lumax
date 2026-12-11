/**
 * @file src/platform/macos/updates.h
 * @brief macOS software update support through Sparkle.
 */
#pragma once

namespace platf {
  namespace macos {
    /**
     * @brief Start the updater so scheduled checks can run.
     *
     * Sparkle reads its feed and signing key from the bundle Info.plist, so starting the controller
     * is all that is needed. Calling it more than once is harmless.
     */
    void start_update_checks();

    /**
     * @brief Check for an update now and show the result to the user.
     *
     * Used by the tray menu, where the user asked rather than Sparkle deciding.
     */
    void check_for_updates();
  }  // namespace macos
}  // namespace platf