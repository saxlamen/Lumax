/**
 * @file tests/unit/platform/macos/test_permissions.cpp
 * @brief Tests for macOS startup permission policy.
 */

#ifdef __APPLE__
  // test includes
  #include "../../../tests_common.h"

  // standard includes
  #include <algorithm>
  #include <string>
  #include <string_view>
  #include <vector>

  // local includes
  #include "src/platform/macos/misc.h"
  #include "src/platform/macos/permissions.h"

namespace {
  /**
   * @brief Collect the identifiers the platform status list reports, in order.
   *
   * @return One identifier per reported permission.
   */
  std::vector<std::string> reported_ids() {
    std::vector<std::string> ids;
    for (const auto &permission : platf::get_permission_statuses()) {
      ids.push_back(permission.id);
    }
    return ids;
  }

  /**
   * @brief Whether the platform status list reports one identifier.
   *
   * @param ids Identifiers the platform status list reported.
   * @param id Identifier to look for.
   * @return True when the list carries it.
   */
  bool reports_id(const std::vector<std::string> &ids, const std::string_view id) {
    return std::ranges::find(ids, id) != ids.end();
  }
}  // namespace

TEST(MacosPermissionsTest, RequiredPermissionsIgnoreOptionalAndOnUseStatuses) {
  using platf::permission_status_t;
  EXPECT_TRUE(platf::required_permissions_granted({
    permission_status_t {"screen_recording", "granted", true, true},
    permission_status_t {"system_audio", "on_use", true, false},
    permission_status_t {"local_network", "on_use", true, false},
    permission_status_t {"notifications", "denied", false, true},
  }));
  EXPECT_FALSE(platf::required_permissions_granted({
    permission_status_t {"screen_recording", "denied", true, true},
    permission_status_t {"input", "granted", true, true},
  }));
  EXPECT_FALSE(platf::required_permissions_granted({
    permission_status_t {"microphone", "not_determined", true, true},
  }));
  EXPECT_TRUE(platf::required_permissions_granted({
    permission_status_t {"microphone", "not_determined", false, true},
  }));
}

TEST(MacosPermissionsTest, StartupRequestsOnlyMissingPermissionsInUse) {
  using platf::permission_status_t;
  EXPECT_TRUE(platf::should_request_startup_permission({"screen_recording", "denied", true, true}, false));
  EXPECT_TRUE(platf::should_request_startup_permission({"input", "not_determined", true, true}, false));
  EXPECT_TRUE(platf::should_request_startup_permission({"microphone", "not_determined", true, true}, false));
  EXPECT_TRUE(platf::should_request_startup_permission({"notifications", "not_determined", false, true}, true));
  EXPECT_FALSE(platf::should_request_startup_permission({"screen_recording", "granted", true, true}, true));
  EXPECT_FALSE(platf::should_request_startup_permission({"input", "denied", false, true}, true));
  EXPECT_TRUE(platf::should_request_startup_permission({"microphone", "denied", true, true}, true));
  EXPECT_FALSE(platf::should_request_startup_permission({"microphone", "denied", false, true}, true));
  EXPECT_FALSE(platf::should_request_startup_permission({"notifications", "not_determined", false, true}, false));
  EXPECT_FALSE(platf::should_request_startup_permission({"system_audio", "on_use", true, false}, true));
}

TEST(MacosPermissionsTest, CoreGraphicsPromptOnlyOnFirstRequest) {
  using platf::permission_request_action_t;
  EXPECT_EQ(platf::permission_request_action(true, 0, true, false), permission_request_action_t::none);
  EXPECT_EQ(platf::permission_request_action(true, 1, false, true), permission_request_action_t::none);
  EXPECT_EQ(platf::permission_request_action(false, 0, true, false), permission_request_action_t::prompt);
  EXPECT_EQ(platf::permission_request_action(false, 1, true, true), permission_request_action_t::none);
  EXPECT_EQ(platf::permission_request_action(false, 1, false, false), permission_request_action_t::settings);
  EXPECT_EQ(platf::permission_request_action(false, 1, false, true), permission_request_action_t::prompt);
  EXPECT_EQ(platf::permission_request_action(false, 2, true, false), permission_request_action_t::settings);
}

TEST(MacosPermissionsTest, LocalNetworkPrivacyStartsWithMacOS15) {
  EXPECT_FALSE(platf::supports_local_network_privacy(14));
  EXPECT_TRUE(platf::supports_local_network_privacy(15));
  EXPECT_TRUE(platf::supports_local_network_privacy(27));
}

TEST(MacosPermissionsTest, StartupSystemAudioProbeRunsOnlyOnce) {
  EXPECT_TRUE(platf::should_request_startup_system_audio_permission(false, false));
  EXPECT_FALSE(platf::should_request_startup_system_audio_permission(false, true));
  EXPECT_FALSE(platf::should_request_startup_system_audio_permission(true, false));
  EXPECT_FALSE(platf::should_request_startup_system_audio_permission(true, true));
}

TEST(MacosPermissionsTest, RequiredChecklistFeedsThePlatformStatusList) {
  const auto required = platf::macos::required_permission_statuses();
  const auto ids = reported_ids();

  ASSERT_FALSE(required.empty());
  ASSERT_GE(ids.size(), required.size());
  for (std::size_t x = 0; x < required.size(); ++x) {
    EXPECT_EQ(ids[x], required[x].id);
    EXPECT_TRUE(required[x].required);
    EXPECT_TRUE(required[x].verifiable);
    EXPECT_TRUE(required[x].requestable);
    EXPECT_TRUE(required[x].status == "granted" || required[x].status == "denied");
  }
}

TEST(MacosPermissionsTest, RequiredChecklistNamesThePermissionsAndReportsThemLive) {
  const auto required = platf::macos::required_permission_statuses();

  ASSERT_EQ(required.size(), 2U);
  EXPECT_EQ(required[0].id, platf::macos::permission_id::screen_recording);
  EXPECT_EQ(required[0].status, platf::is_screen_capture_allowed_live() ? "granted" : "denied");
  EXPECT_EQ(required[1].id, platf::macos::permission_id::input);
}

TEST(MacosPermissionsTest, TrayChecklistCarriesTheSameIdentifiersAsTheRequiredChecklist) {
  const auto required = platf::macos::required_permission_statuses();
  const auto tray = platf::macos::permission_status();

  ASSERT_EQ(tray.size(), required.size());
  for (std::size_t x = 0; x < tray.size(); ++x) {
    EXPECT_EQ(tray[x].key, required[x].id);
    EXPECT_EQ(tray[x].granted, required[x].status == "granted");
    EXPECT_FALSE(tray[x].name.empty());
    EXPECT_FALSE(tray[x].purpose.empty());
    EXPECT_FALSE(tray[x].action.empty());
    EXPECT_FALSE(tray[x].pane.empty());
  }
}

TEST(MacosPermissionsTest, OptionalPermissionsStayVisibleWithoutJoiningTheChecklist) {
  const auto ids = reported_ids();

  EXPECT_TRUE(reports_id(ids, platf::macos::permission_id::microphone));
  EXPECT_TRUE(reports_id(ids, platf::macos::permission_id::system_audio));
  EXPECT_TRUE(reports_id(ids, platf::macos::permission_id::notifications));
  EXPECT_EQ(std::ranges::adjacent_find(ids.begin(), ids.end()), ids.end());
}

TEST(MacosPermissionsTest, RetiredIdentifiersAreNeitherReportedNorRequested) {
  const auto ids = reported_ids();

  EXPECT_FALSE(reports_id(ids, "screen_capture"));
  EXPECT_FALSE(reports_id(ids, "accessibility"));
  EXPECT_FALSE(platf::macos::request_permission("screen_capture"));
  EXPECT_FALSE(platf::macos::request_permission("accessibility"));
  EXPECT_FALSE(platf::request_permission("screen_capture"));
  EXPECT_FALSE(platf::request_permission("accessibility"));
}

TEST(MacosPermissionsTest, CanonicalIdentifiersReachBothRequestPaths) {
  EXPECT_TRUE(platf::macos::request_permission(std::string {platf::macos::permission_id::screen_recording}, false));
  EXPECT_TRUE(platf::macos::request_permission(std::string {platf::macos::permission_id::input}, false));
}
#endif
