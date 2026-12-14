/**
 * @file src/platform/macos/updates.mm
 * @brief macOS software update support through Sparkle.
 */
// platform includes
#import <Sparkle/Sparkle.h>

// local includes
#include "src/platform/macos/updates.h"
#include "src/platform/macos/virtual_display.h"

/**
 * @brief Sparkle updater delegate that coordinates helper handoff before app relaunch.
 */
@interface LumaxUpdaterDelegate: NSObject <SPUUpdaterDelegate>
@end

@implementation LumaxUpdaterDelegate

- (void)updaterWillRelaunchApplication:(SPUUpdater *)updater {
  (void) updater;
  virtual_display_prepare_for_update();
}

@end

namespace platf {
  namespace macos {
    namespace {
      /**
       * @brief Singleton delegate retained for the lifetime of the Sparkle updater.
       * @return Shared LumaxUpdaterDelegate instance.
       */
      LumaxUpdaterDelegate *updater_delegate() {
        static LumaxUpdaterDelegate *delegate = nil;
        if (delegate == nil) {
          delegate = [[LumaxUpdaterDelegate alloc] init];
        }
        return delegate;
      }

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
                                                                     updaterDelegate:updater_delegate()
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
