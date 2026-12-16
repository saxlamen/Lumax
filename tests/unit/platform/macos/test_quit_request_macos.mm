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

namespace {
  void (^g_captured_reply_block)() = nil;

  void capture_reply_block(void (^block)()) {
    g_captured_reply_block = [block copy];
  }
}  // namespace

TEST(QuitRequestMacosTest, QuitRequestRepliesYesOnMainQueueAfterSchedulingShutdown) {
  RecordingQuitApplication *fake_app = [[RecordingQuitApplication alloc] init];
  g_captured_reply_block = nil;
  platf::testing::set_quit_reply_scheduler(capture_reply_block);

  auto *previous_sigint = std::signal(SIGINT, SIG_IGN);
  const auto reply = static_cast<NSApplicationTerminateReply>(platf::testing::quit_requested(nil, fake_app));
  std::signal(SIGINT, previous_sigint);
  platf::testing::set_quit_reply_scheduler(nullptr);

  EXPECT_EQ(reply, NSTerminateLater);
  ASSERT_NE(g_captured_reply_block, nil);
  EXPECT_FALSE(fake_app.replied);

  g_captured_reply_block();
  g_captured_reply_block = nil;

  EXPECT_TRUE(fake_app.replied);
  EXPECT_TRUE(fake_app.terminateAnswer);
}
#endif
