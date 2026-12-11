/**
 * @file src/platform/macos/updates.mm
 * @brief macOS software update support through Sparkle.
 */
// platform includes
#import <Sparkle/Sparkle.h>

// local includes
#include "src/platform/macos/updates.h"

namespace platf {
  namespace macos {
    namespace {
      /**
       * @brief The controller that owns the updater.
       *
       * Kept for the life of the process because it owns the updater, and created once because
       * Sparkle asks the user for permission the first time it is started.
       *
       * @return The controller, created on first use.
       */
      SPUStandardUpdaterController *updater_controller() {
        static SPUStandardUpdaterController *controller = nil;
        if (controller == nil) {
          // SUUpdater is deprecated in Sparkle 2, so the controller is used instead.
          controller = [[SPUStandardUpdaterController alloc] initWithStartingUpdater:YES
                                                                     updaterDelegate:nil
                                                                 userDriverDelegate:nil];
        }

        return controller;
      }
    }  // namespace

    void start_update_checks() {
      // Touching the controller starts it. Checks are then scheduled by Sparkle itself, which asks
      // the user for permission once; calling checkForUpdatesInBackground as well is wrong once the
      // user declines, and Sparkle says so in the log.
      (void) updater_controller();
    }

    void check_for_updates() {
      [updater_controller() checkForUpdates:nil];
    }
  }  // namespace macos
}  // namespace platf