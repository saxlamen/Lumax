/**
 * @file tests/unit/platform/macos/test_quit_request_macos.mm
 * @brief Regression coverage for macOS applicationShouldTerminate quit-request handling.
 */
// Only compile these tests on macOS
#ifdef __APPLE__
  // test includes
  #include "../../../tests_common.h"

  // standard includes
  #include <csignal>

  // platform includes
  #import <Cocoa/Cocoa.h>

  // local includes
  #include <src/platform/macos/misc.h>

/**
 * @brief Minimal NSApplication stand-in that records replyToApplicationShouldTerminate:.
 */
@interface RecordingQuitApplication: NSObject
@property (nonatomic, assign) BOOL replied;  ///< Whether replyToApplicationShouldTerminate: was called.
@property (nonatomic, assign) BOOL terminateAnswer;  ///< The BOOL passed to replyToApplicationShouldTerminate:.
- (void)replyToApplicationShouldTerminate:(BOOL)shouldTerminate;
@end

@implementation RecordingQuitApplication

- (void)replyToApplicationShouldTerminate:(BOOL)shouldTerminate {
  self.replied = YES;
  self.terminateAnswer = shouldTerminate;
}

@end

TEST(QuitRequestMacosTest, QuitRequestRepliesYesOnMainQueueAfterSchedulingShutdown) {
  RecordingQuitApplication *fake_app = [[RecordingQuitApplication alloc] init];

  auto *previous_sigint = std::signal(SIGINT, SIG_IGN);
  const auto reply = static_cast<NSApplicationTerminateReply>(platf::testing::quit_requested(nil, fake_app));

  // Pump the main run loop briefly so the queued main-queue reply runs.
  for (int i = 0; i < 10 && !fake_app.replied; ++i) {
    CFRunLoopRunInMode(kCFRunLoopDefaultMode, 0.02, false);
  }

  std::signal(SIGINT, previous_sigint);

  EXPECT_EQ(reply, NSTerminateLater);
  EXPECT_TRUE(fake_app.replied);
  EXPECT_TRUE(fake_app.terminateAnswer);
}
#endif
