/**
 * @file tests/unit/test_system_tray.cpp
 * @brief Tests for Sunshine's system tray integration.
 */

// test includes
#include "../tests_common.h"
#include "lumax_version.h"
#if defined(SUNSHINE_TRAY) && SUNSHINE_TRAY >= 1
  #if defined(__linux__) || defined(__APPLE__) || defined(_WIN32)
    #include "notification_utils.h"
    #include "screenshot_utils.h"
  #endif
#endif

// standard includes
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <format>
#include <future>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <tuple>
#include <vector>

// Only test the system tray if it is enabled.
#if defined(SUNSHINE_TRAY) && SUNSHINE_TRAY >= 1

  // lib includes
  #include <tray.h>
  #if defined(_WIN32) || defined(__APPLE__)
    #include <libvirtualhid/license.hpp>
  #endif
  #if defined(__linux__) || defined(__APPLE__) || defined(_WIN32)
    #include <lizardbyte/common/env.h>
  #endif

  // local includes
  #include <src/config.h>
  #include <src/file_handler.h>
  #include <src/system_tray.h>
  #ifdef __APPLE__
    #include <src/platform/macos/virtual_mic.h>
  #endif
  #include <src/thread_safe.h>
  #include <src/utility.h>
  #ifdef __APPLE__
    #include <src/platform/macos/misc.h>
  #endif

namespace {
  using namespace std::chrono_literals;

  // The tray tooltip carries the running version, so the expected text is built the same way.
  constexpr auto kTooltip = PROJECT_NAME " " LUMAX_VERSION;

  // macOS chooses its layout at run time: the Permissions submenu disappears once every required
  // permission is granted, and the Virtual HID Broker entry disappears once the native gamepad
  // path works. Both move entries around, so these tests address items by label and compare the
  // whole label sequence rather than counting indices.

  /**
   * @brief Collect the labels of a tray menu in order.
   *
   * @param menu Null-terminated menu.
   * @return One entry per item, separators included.
   */
  std::vector<std::string> menu_labels(const struct tray_menu *menu) {
    std::vector<std::string> labels;
    for (const auto *item = menu; item != nullptr && item->text != nullptr; ++item) {
      labels.emplace_back(item->text);
    }
    return labels;
  }

  /**
   * @brief Find a tray menu item by its exact label.
   *
   * @param menu Null-terminated menu.
   * @param text Label to look for.
   * @return The matching item, or nullptr when the menu has none.
   */
  const struct tray_menu *menu_item(const struct tray_menu *menu, std::string_view text) {
    for (const auto *item = menu; item != nullptr && item->text != nullptr; ++item) {
      if (std::string_view {item->text} == text) {
        return item;
      }
    }
    return nullptr;
  }

  /**
   * @brief Find the first tray menu item whose label starts with a prefix.
   *
   * The start-at-login label carries the setting it toggles, so a test matches its prefix rather
   * than an exact string.
   *
   * @param menu Null-terminated menu.
   * @param prefix Label prefix to match.
   * @return The matching item, or nullptr when the menu has none.
   */
  const struct tray_menu *menu_item_starting_with(const struct tray_menu *menu, std::string_view prefix) {
    for (const auto *item = menu; item != nullptr && item->text != nullptr; ++item) {
      if (std::string_view {item->text}.starts_with(prefix)) {
        return item;
      }
    }
    return nullptr;
  }

  #ifndef _WIN32
  /**
   * @brief Process pending tray events without blocking.
   *
   * @param iterations Maximum number of event iterations to process.
   * @param delay Delay between event iterations.
   */
  void pump_tray_events(const int iterations = 100, const std::chrono::milliseconds delay = 5ms) {
    for (int i = 0; i < iterations; ++i) {
      if (tray_loop(0) != 0) {
        return;
      }
      std::this_thread::sleep_for(delay);
    }
  }
  #else

  /**
   * @brief Wait for the threaded tray worker to finish initialization.
   *
   * @param timeout Maximum time to wait.
   * @return true if the tray initialized before the timeout; otherwise, false.
   */
  bool wait_for_tray_initialization(const std::chrono::milliseconds timeout) {
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    while (std::chrono::steady_clock::now() < deadline) {
      if (system_tray::tray_initialized_for_testing()) {
        return true;
      }
      std::this_thread::sleep_for(10ms);
    }
    return false;
  }
  #endif

  /**
   * @brief Verify the persistent menu exposed by Lumax.
   *
   * The fixture pins both conditions to the layout that still has something to act on: a
   * permission to ask for, and a gamepad path that needs the broker.
   */
  void verify_menu() {
    const auto &tray_data = system_tray::tray_data_for_testing();
    ASSERT_NE(tray_data.menu, nullptr);

    const std::vector<std::string> expected_labels {
      "Open Lumax",
  #ifdef __APPLE__
      "Permissions",
      "-",
      "Virtual Display",
      "Prevent Sleep - On",
      "Install Virtual Microphone...",
  #endif
      "-",
  #if defined(_WIN32) || defined(__APPLE__)
      "Virtual HID Broker",
      "-",
  #endif
  #ifdef __APPLE__
      "Check for Updates",
  #endif
  #ifdef _WIN32
      "Reset Display Device Config",
  #endif
      "Support Lumax (Ko-fi)",
  #ifdef __APPLE__
      "-",
  #endif
      "Restart",
      "Quit",
    };
    EXPECT_EQ(menu_labels(tray_data.menu), expected_labels);

    const auto *open_item = menu_item(tray_data.menu, "Open Lumax");
    ASSERT_NE(open_item, nullptr);
    EXPECT_NE(open_item->cb, nullptr);

  #ifdef __APPLE__
    const auto *permissions = menu_item(tray_data.menu, "Permissions");
    ASSERT_NE(permissions, nullptr);
    ASSERT_NE(permissions->submenu, nullptr);
    EXPECT_EQ(permissions->cb, nullptr);

    const auto *updates = menu_item(tray_data.menu, "Check for Updates");
    ASSERT_NE(updates, nullptr);
    EXPECT_NE(updates->cb, nullptr);

    const auto *prevent_sleep = menu_item(tray_data.menu, "Prevent Sleep - On");
    ASSERT_NE(prevent_sleep, nullptr);
    EXPECT_NE(prevent_sleep->cb, nullptr);

    const auto *virtual_display = menu_item(tray_data.menu, "Virtual Display");
    ASSERT_NE(virtual_display, nullptr);
    ASSERT_NE(virtual_display->submenu, nullptr);
    EXPECT_EQ(virtual_display->cb, nullptr);
  #endif

  #if defined(_WIN32) || defined(__APPLE__)
    const auto *broker = menu_item(tray_data.menu, "Virtual HID Broker");
    ASSERT_NE(broker, nullptr);
    ASSERT_NE(broker->submenu, nullptr);
    EXPECT_STREQ(broker->submenu[0].text, "Status: Checking");
    EXPECT_EQ(broker->submenu[0].disabled, 1);
    EXPECT_STREQ(broker->submenu[1].text, "-");
    EXPECT_STREQ(broker->submenu[2].text, "Get/Manage License");
    EXPECT_NE(broker->submenu[2].cb, nullptr);
    EXPECT_STREQ(broker->submenu[3].text, "Download Virtual HID Broker");
    EXPECT_NE(broker->submenu[3].cb, nullptr);
    EXPECT_EQ(broker->submenu[4].text, nullptr);
  #endif

    const auto *support_item = menu_item(tray_data.menu, "Support Lumax (Ko-fi)");
    ASSERT_NE(support_item, nullptr);
    EXPECT_NE(support_item->cb, nullptr);

    const auto *restart_item = menu_item(tray_data.menu, "Restart");
    ASSERT_NE(restart_item, nullptr);
    EXPECT_NE(restart_item->cb, nullptr);

    const auto *quit_item = menu_item(tray_data.menu, "Quit");
    ASSERT_NE(quit_item, nullptr);
    EXPECT_NE(quit_item->cb, nullptr);

    // The upstream LizardByte donate menu was removed on purpose; keep it gone.
    for (const auto *item = tray_data.menu; item->text != nullptr; ++item) {
      EXPECT_STRNE(item->text, "Donate");
    }
  }

  /**
   * @brief Verify the current user-visible tray state.
   *
   * @param icon_index Index of the expected tray icon.
   * @param tooltip Expected tray tooltip.
   * @param notification_title Expected notification title, or nullptr when none is expected.
   * @param notification_text Expected notification text, or nullptr when none is expected.
   * @param notification_icon_index Index of the expected notification icon, or no value when none is expected.
   * @param expects_notification_callback Whether a notification callback is expected.
   */
  void verify_state(
    const std::size_t icon_index,
    const char *tooltip,
    const char *notification_title,
    const char *notification_text,
    const std::optional<std::size_t> notification_icon_index,
    const bool expects_notification_callback
  ) {
    const auto &tray_data = system_tray::tray_data_for_testing();
    ASSERT_GE(tray_data.iconPathCount, 4);

    EXPECT_STREQ(tray_data.icon, tray_data.allIconPaths[icon_index]);
    EXPECT_STREQ(tray_data.tooltip, tooltip);
    EXPECT_STREQ(tray_data.notification_title, notification_title);
    EXPECT_STREQ(tray_data.notification_text, notification_text);
    if (notification_icon_index.has_value()) {
      EXPECT_STREQ(tray_data.notification_icon, tray_data.allIconPaths[*notification_icon_index]);
    } else {
      EXPECT_EQ(tray_data.notification_icon, nullptr);
    }
    if (expects_notification_callback) {
      EXPECT_NE(tray_data.notification_cb, nullptr);
    } else {
      EXPECT_EQ(tray_data.notification_cb, nullptr);
    }
  }

  /**
   * @brief Verify every user-visible tray state transition.
   */
  #ifndef _WIN32
  void verify_state_transitions() {
    verify_state(0, kTooltip, nullptr, nullptr, std::nullopt, false);

    system_tray::update_tray_playing("Moonlight");
    verify_state(2, "Streaming started for Moonlight", "Stream Started", "Streaming started for Moonlight", 2, false);

    system_tray::update_tray_pausing("Moonlight");
    verify_state(3, "Streaming paused for Moonlight", "Stream Paused", "Streaming paused for Moonlight", 3, false);

    system_tray::update_tray_stopped("Moonlight");
    verify_state(0, kTooltip, "Application Stopped", "Application Moonlight successfully stopped", 0, false);

    // A later stream names its own app.
    system_tray::update_tray_playing("Steam");
    verify_state(2, "Streaming started for Steam", "Stream Started", "Streaming started for Steam", 2, false);

    system_tray::update_tray_pausing("Steam");
    verify_state(3, "Streaming paused for Steam", "Stream Paused", "Streaming paused for Steam", 3, false);

    system_tray::update_tray_stopped("Steam");
    verify_state(0, kTooltip, "Application Stopped", "Application Steam successfully stopped", 0, false);

    system_tray::update_tray_require_pin();
    verify_state(0, kTooltip, "Incoming Pairing Request", "Click here to complete the pairing process", 1, true);
  }
  #endif
}  // namespace

/**
 * @brief Fixture that resets the process-wide tray state between tests.
 */
class SystemTrayTest: public testing::Test {
protected:
  /**
   * @brief Reset any tray state left by an earlier test.
   */
  void SetUp() override {
    original_controller_ = config::input.controller;
    original_gamepad_driver_ = config::input.gamepad_driver;
    original_prevent_sleep_ = config::sunshine.prevent_sleep;
    config::input.controller = true;
    config::input.gamepad_driver = config::GAMEPAD_DRIVER_VIRTUALHID;
    // The prevent-sleep label follows the setting, so every test sees the same known state.
    config::sunshine.prevent_sleep = true;
    EXPECT_EQ(system_tray::end_tray(), 0);
  #ifndef _WIN32
    std::ignore = tray_loop(0);
    std::ignore = tray_restore_mouse_position();
  #endif
    system_tray::reset_tray_data_for_testing();

    // The layout is chosen by two conditions a test cannot observe: the native gamepad probe, which
    // caches its answer once per process, and what System Settings holds for this machine. Pin
    // both so every test sees the layout that still has something to act on, and let the layout
    // tests choose their own.
    system_tray::set_native_gamepad_available_for_testing(false);
    system_tray::set_permissions_all_granted_for_testing(false);
  #ifdef __APPLE__
    system_tray::set_virtual_mic_driver_state_for_testing(platf::macos::driver_state_e::not_installed);
    system_tray::set_virtual_display_status_for_testing(virtual_display_status_t {});
  #endif
    system_tray::rebuild_tray_menu_for_testing();
  }

  /**
   * @brief Shut down and reset the tray after a test.
   */
  void TearDown() override {
  #if defined(__linux__) || defined(__APPLE__) || defined(_WIN32)
    dismissNativeNotifications();
  #endif
    EXPECT_EQ(system_tray::end_tray(), 0);
  #ifndef _WIN32
    std::ignore = tray_loop(0);
    std::ignore = tray_restore_mouse_position();
  #endif
    system_tray::reset_tray_data_for_testing();
    config::input.controller = original_controller_;
    config::input.gamepad_driver = std::move(original_gamepad_driver_);
    config::sunshine.prevent_sleep = original_prevent_sleep_;
  }

  /**
   * @brief Initialize the tray and process its initial events.
   *
   * @return The result returned by system_tray::init_tray().
   */
  int initialize_tray() const {
    const int result = system_tray::init_tray();
  #ifndef _WIN32
    if (result == 0) {
      pump_tray_events();
    }
  #endif
    return result;
  }

private:
  bool original_controller_ = false;  ///< Original gamepad input setting restored after each test.
  std::string original_gamepad_driver_;  ///< Original gamepad backend setting restored after each test.
  bool original_prevent_sleep_ = true;  ///< Original sleep-prevention setting restored after each test.
};

TEST_F(SystemTrayTest, UpdatesAreIgnoredBeforeInitialization) {
  EXPECT_FALSE(system_tray::tray_initialized_for_testing());
  EXPECT_EQ(system_tray::process_tray_events(), 1);

  system_tray::update_tray_playing("Moonlight");
  system_tray::update_tray_pausing("Moonlight");
  system_tray::update_tray_stopped("Moonlight");
  system_tray::update_tray_require_pin();

  const auto &tray_data = system_tray::tray_data_for_testing();
  EXPECT_STREQ(tray_data.icon, tray_data.allIconPaths[0]);
  EXPECT_STREQ(tray_data.tooltip, kTooltip);
  EXPECT_EQ(tray_data.notification_title, nullptr);
  EXPECT_EQ(tray_data.notification_text, nullptr);
  EXPECT_EQ(tray_data.notification_icon, nullptr);
  EXPECT_EQ(tray_data.notification_cb, nullptr);
  EXPECT_EQ(system_tray::end_tray(), 0);
}

TEST_F(SystemTrayTest, NotifiesWhenAClipboardItemIsTooLarge) {
  if (initialize_tray() != 0) {
    GTEST_SKIP() << "System tray is unavailable in this environment";
  }

  constexpr std::string_view reason = "A png of 70396 bytes is larger than the 65490 bytes one clipboard item can carry.";
  system_tray::notify_clipboard_failure(reason);

  const auto &tray_data = system_tray::tray_data_for_testing();
  EXPECT_STREQ(tray_data.notification_title, "Clipboard Sync");
  EXPECT_STREQ(tray_data.notification_text, reason.data());
  EXPECT_NE(tray_data.notification_icon, nullptr);
}

  #ifdef __APPLE__
TEST_F(SystemTrayTest, LeftClickUsesNativeMacOSMenu) {
  const auto &tray_data = system_tray::tray_data_for_testing();
  ASSERT_NE(tray_data.cb, nullptr);
  ASSERT_NE(tray_data.menu, nullptr);

  tray_data.cb(nullptr);

  EXPECT_STREQ(tray_data.menu[0].text, "Open Lumax");
  EXPECT_FALSE(system_tray::tray_initialized_for_testing());
}

TEST_F(SystemTrayTest, DisabledControllerSuppressesVirtualHidNotifications) {
  config::input.controller = false;
  lvh::LicenseStatus license;
  license.service_available = true;
  license.state = lvh::LicenseState::unlicensed;
  system_tray::update_tray_virtualhid_license(license, true);

  const auto &tray_data = system_tray::tray_data_for_testing();
  const auto *broker = menu_item(tray_data.menu, "Virtual HID Broker");
  ASSERT_NE(broker, nullptr);
  ASSERT_NE(broker->submenu, nullptr);
  EXPECT_STREQ(broker->submenu[0].text, "Status: Not Activated");
  EXPECT_EQ(tray_data.notification_title, nullptr);

  system_tray::update_tray_virtualhid_driver(true, "1.0", false, ">= 2.0");
  EXPECT_EQ(tray_data.notification_title, nullptr);
  EXPECT_EQ(tray_data.notification_text, nullptr);
  EXPECT_EQ(tray_data.notification_cb, nullptr);
}
  #endif

  #ifdef __APPLE__
TEST_F(SystemTrayTest, NotifiesWhenMacBrokerVersionIsUnsupported) {
  const auto supported_versions = std::format(">= {}", LIBVIRTUALHID_MACOS_MINIMUM_VERSION);
  system_tray::update_tray_virtualhid_driver(true, "2026.829.2338", false, supported_versions);

  const auto &tray_data = system_tray::tray_data_for_testing();
  const auto expected_notification = std::format(
    "Installed Virtual HID Broker v2026.829.2338 is not supported by this version of Sunshine. Supported versions: {}. Restart Sunshine after updating. Click for instructions.",
    supported_versions
  );
  EXPECT_STREQ(tray_data.notification_title, "Update Virtual HID Broker");
  EXPECT_STREQ(tray_data.notification_text, expected_notification.c_str());
  EXPECT_STREQ(tray_data.notification_icon, tray_data.allIconPaths[4]);
  EXPECT_NE(tray_data.notification_cb, nullptr);
}

TEST_F(SystemTrayTest, MacBrokerVersionNotificationRespectsDisabledGamepads) {
  const auto supported_versions = std::format(">= {}", LIBVIRTUALHID_MACOS_MINIMUM_VERSION);
  config::input.gamepad_driver = config::GAMEPAD_DRIVER_NONE;
  system_tray::update_tray_virtualhid_driver(true, "2026.829.2338", false, supported_versions);

  const auto &tray_data = system_tray::tray_data_for_testing();
  EXPECT_EQ(tray_data.notification_title, nullptr);
  EXPECT_EQ(tray_data.notification_text, nullptr);

  config::input.gamepad_driver.clear();
  system_tray::update_tray_virtualhid_driver(true, "2026.829.2338", false, supported_versions);
  EXPECT_STREQ(tray_data.notification_title, "Update Virtual HID Broker");
}

TEST_F(SystemTrayTest, ShowsLicensedMacBrokerDetailsBeforeInitialization) {
  lvh::LicenseStatus license;
  license.service_available = true;
  license.state = lvh::LicenseState::licensed;
  license.plan_name = "Yearly";
  license.customer_email = "customer@example.com";
  license.activation_usage = 1;
  license.activation_limit = 5;

  system_tray::update_tray_virtualhid_license(license, true);

  const auto &tray_data = system_tray::tray_data_for_testing();
  ASSERT_EQ(tray_data.iconPathCount, 5);
  const auto *broker = menu_item(tray_data.menu, "Virtual HID Broker");
  ASSERT_NE(broker, nullptr);
  const auto *menu = broker->submenu;
  ASSERT_NE(menu, nullptr);
  EXPECT_STREQ(menu[0].text, "Status: Licensed");
  EXPECT_STREQ(menu[1].text, "Plan: Yearly");
  EXPECT_STREQ(menu[2].text, "Customer: customer@example.com");
  EXPECT_STREQ(menu[3].text, "Machine activation limit: 5");
  EXPECT_STREQ(menu[4].text, "-");
  EXPECT_STREQ(menu[5].text, "Get/Manage License");
  EXPECT_NE(menu[5].cb, nullptr);
  EXPECT_STREQ(menu[6].text, "Download Virtual HID Broker");
  EXPECT_NE(menu[6].cb, nullptr);
  EXPECT_EQ(menu[7].text, nullptr);
  EXPECT_EQ(tray_data.notification_title, nullptr);
}

TEST_F(SystemTrayTest, ShowsMacBrokerLicenseAndAvailabilityWithOptionalStartupNotifications) {
  lvh::LicenseStatus license;
  license.service_available = true;
  license.state = lvh::LicenseState::unlicensed;

  system_tray::update_tray_virtualhid_license(license, true);

  const auto &tray_data = system_tray::tray_data_for_testing();
  const auto *broker = menu_item(tray_data.menu, "Virtual HID Broker");
  ASSERT_NE(broker, nullptr);
  const auto *menu = broker->submenu;
  ASSERT_NE(menu, nullptr);
  EXPECT_STREQ(menu[0].text, "Status: Not Activated");
  EXPECT_STREQ(menu[1].text, "No license is active on this machine");
  EXPECT_STREQ(menu[2].text, "Virtual gamepads are locked");
  EXPECT_STREQ(menu[3].text, "License service: Available");
  EXPECT_STREQ(tray_data.notification_title, "Virtual HID Broker License");
  EXPECT_STREQ(tray_data.notification_text, "Activate a machine license to use virtual gamepads. Click to manage the license.");
  EXPECT_STREQ(tray_data.notification_icon, tray_data.allIconPaths[4]);
  EXPECT_NE(tray_data.notification_cb, nullptr);

  license.service_available = false;
  license.state = lvh::LicenseState::unavailable;
  system_tray::update_tray_virtualhid_license(license, true);
  EXPECT_STREQ(menu[0].text, "Status: Unavailable");
  EXPECT_STREQ(menu[3].text, "License service: Unavailable");
  EXPECT_STREQ(tray_data.notification_title, "Virtual HID Broker Is Unavailable");
  EXPECT_STREQ(tray_data.notification_text, "Install and start Virtual HID Broker to use virtual gamepads. Click to download.");
  EXPECT_STREQ(tray_data.notification_icon, tray_data.allIconPaths[4]);
  EXPECT_NE(tray_data.notification_cb, nullptr);

  system_tray::update_tray_virtualhid_license(license, false);
  EXPECT_EQ(tray_data.notification_title, nullptr);
  EXPECT_EQ(tray_data.notification_cb, nullptr);

  config::input.gamepad_driver = config::GAMEPAD_DRIVER_NONE;
  system_tray::update_tray_virtualhid_license(license, true);
  EXPECT_EQ(tray_data.notification_title, nullptr);
  EXPECT_EQ(tray_data.notification_cb, nullptr);
  EXPECT_STREQ(menu[0].text, "Status: Unavailable");

  config::input.gamepad_driver = config::GAMEPAD_DRIVER_VIRTUALHID;
  config::input.controller = false;
  system_tray::update_tray_virtualhid_license(license, true);
  EXPECT_EQ(tray_data.notification_title, nullptr);
}
  #endif

  #ifdef __APPLE__
TEST_F(SystemTrayTest, HidesThePermissionMenuAndLiftsStartAtLoginWhenEverythingIsGranted) {
  system_tray::set_permissions_all_granted_for_testing(true);
  system_tray::rebuild_tray_menu_for_testing();

  const auto &tray_data = system_tray::tray_data_for_testing();
  ASSERT_NE(tray_data.menu, nullptr);

  // The checklist has nothing left to act on, so the submenu is gone. Start at login lives inside
  // it, so it moves to the top level rather than disappearing with the submenu.
  EXPECT_EQ(menu_item(tray_data.menu, "Permissions"), nullptr);

  const auto *autostart = menu_item_starting_with(tray_data.menu, "Start at login - ");
  ASSERT_NE(autostart, nullptr);
  EXPECT_NE(autostart->cb, nullptr);

  std::vector<std::string> expected_labels {
    "Open Lumax",
    "-",
    "Virtual Display",
    "Prevent Sleep - On",
    "Install Virtual Microphone...",
    "-",
    "Virtual HID Broker",
    "-",
  };
  expected_labels.emplace_back(autostart->text);
  expected_labels.insert(
    expected_labels.end(),
    {"Check for Updates", "Support Lumax (Ko-fi)", "-", "Restart", "Quit"}
  );
  EXPECT_EQ(menu_labels(tray_data.menu), expected_labels);
}

TEST_F(SystemTrayTest, KeepsStartAtLoginInsideThePermissionMenuWhileTheSubmenuIsShown) {
  // The fixture leaves a permission missing, so the submenu stays and start at login must not be
  // duplicated at the top level.
  const auto &tray_data = system_tray::tray_data_for_testing();
  ASSERT_NE(tray_data.menu, nullptr);

  const auto *permissions = menu_item(tray_data.menu, "Permissions");
  ASSERT_NE(permissions, nullptr);
  ASSERT_NE(permissions->submenu, nullptr);
  EXPECT_NE(menu_item_starting_with(permissions->submenu, "Start at login - "), nullptr);
  EXPECT_EQ(menu_item_starting_with(tray_data.menu, "Start at login - "), nullptr);
}

TEST_F(SystemTrayTest, PreventSleepToggleFlipsTheOptionPersistsItAndUpdatesTheLabel) {
  const auto original_config_file = config::sunshine.config_file;
  const std::filesystem::path config_file = std::filesystem::temp_directory_path() / "lumax_test_prevent_sleep.conf";
  std::filesystem::remove(config_file);
  config::sunshine.config_file = config_file.string();
  const auto restore_config_file = util::fail_guard([&original_config_file]() {
    config::sunshine.config_file = original_config_file;
  });

  ASSERT_EQ(file_handler::write_file(config_file.string().c_str(), "prevent_sleep = true\n"), 0);
  config::sunshine.prevent_sleep = true;
  ASSERT_TRUE(platf::set_prevent_sleep(true));
  ASSERT_TRUE(platf::sleep_assertion_held());

  // Turning the setting off releases the assertion, writes the configuration file, and the
  // rebuilt menu label follows the new state.
  system_tray::run_prevent_sleep_item_request_for_testing();

  EXPECT_FALSE(config::sunshine.prevent_sleep);
  EXPECT_FALSE(platf::sleep_assertion_held());
  EXPECT_EQ(file_handler::read_file(config_file.string().c_str()), "prevent_sleep = false\n");

  system_tray::rebuild_tray_menu_for_testing();
  const auto &tray_data = system_tray::tray_data_for_testing();
  const auto *item = menu_item_starting_with(tray_data.menu, "Prevent Sleep - ");
  ASSERT_NE(item, nullptr);
  EXPECT_STREQ(item->text, "Prevent Sleep - Off");
  EXPECT_NE(item->cb, nullptr);

  // Turning it back on holds the assertion again and restores the configuration file.
  system_tray::run_prevent_sleep_item_request_for_testing();

  EXPECT_TRUE(config::sunshine.prevent_sleep);
  EXPECT_TRUE(platf::sleep_assertion_held());
  EXPECT_EQ(file_handler::read_file(config_file.string().c_str()), "prevent_sleep = true\n");

  std::ignore = platf::set_prevent_sleep(false);
  EXPECT_FALSE(platf::sleep_assertion_held());
  std::filesystem::remove(config_file);
}

TEST_F(SystemTrayTest, VirtualMicrophoneMenuItemReflectsDriverState) {
  system_tray::set_virtual_mic_driver_state_for_testing(platf::macos::driver_state_e::not_installed);
  system_tray::rebuild_tray_menu_for_testing();
  const auto *install_item = menu_item(system_tray::tray_data_for_testing().menu, "Install Virtual Microphone...");
  ASSERT_NE(install_item, nullptr);
  EXPECT_NE(install_item->cb, nullptr);

  system_tray::set_virtual_mic_driver_state_for_testing(platf::macos::driver_state_e::update_available);
  system_tray::rebuild_tray_menu_for_testing();
  const auto *update_item = menu_item(system_tray::tray_data_for_testing().menu, "Update Virtual Microphone...");
  ASSERT_NE(update_item, nullptr);
  EXPECT_NE(update_item->cb, nullptr);

  system_tray::set_virtual_mic_driver_state_for_testing(platf::macos::driver_state_e::installed);
  system_tray::rebuild_tray_menu_for_testing();
  const auto *uninstall_item = menu_item(system_tray::tray_data_for_testing().menu, "Uninstall Virtual Microphone...");
  ASSERT_NE(uninstall_item, nullptr);
  EXPECT_NE(uninstall_item->cb, nullptr);
}

TEST_F(SystemTrayTest, VirtualDisplaySubmenuReflectsStatusAndPersistentState) {
  system_tray::set_virtual_display_status_for_testing(virtual_display_status_t {
    .active = false,
    .display_id = 0,
    .width = 0,
    .height = 0,
    .fps = 0,
    .is_main = false,
    .persistent = false,
    .keep_main = false,
  });
  system_tray::rebuild_tray_menu_for_testing();

  const auto *vd_menu = menu_item(system_tray::tray_data_for_testing().menu, "Virtual Display");
  ASSERT_NE(vd_menu, nullptr);
  ASSERT_NE(vd_menu->submenu, nullptr);
  EXPECT_STREQ(vd_menu->submenu[0].text, "Status: Inactive");
  EXPECT_EQ(vd_menu->submenu[0].disabled, 1);
  EXPECT_STREQ(vd_menu->submenu[1].text, "-");
  EXPECT_STREQ(vd_menu->submenu[2].text, "Keep Always On");
  EXPECT_EQ(vd_menu->submenu[2].checkbox, 1);
  EXPECT_EQ(vd_menu->submenu[2].checked, 0);
  EXPECT_NE(vd_menu->submenu[2].cb, nullptr);
  EXPECT_STREQ(vd_menu->submenu[3].text, "Keep as Main Display");
  EXPECT_EQ(vd_menu->submenu[3].checkbox, 1);
  EXPECT_EQ(vd_menu->submenu[3].checked, 0);
  EXPECT_EQ(vd_menu->submenu[3].disabled, 1);
  EXPECT_NE(vd_menu->submenu[3].cb, nullptr);
  EXPECT_STREQ(vd_menu->submenu[4].text, "Disconnect Virtual Display");
  EXPECT_NE(vd_menu->submenu[4].cb, nullptr);

  system_tray::set_virtual_display_status_for_testing(virtual_display_status_t {
    .active = true,
    .display_id = 42,
    .width = 2560,
    .height = 1440,
    .fps = 120,
    .is_main = false,
    .persistent = true,
    .keep_main = true,
  });
  system_tray::rebuild_tray_menu_for_testing();

  vd_menu = menu_item(system_tray::tray_data_for_testing().menu, "Virtual Display");
  ASSERT_NE(vd_menu, nullptr);
  ASSERT_NE(vd_menu->submenu, nullptr);
  EXPECT_STREQ(vd_menu->submenu[0].text, "Status: 2560x1440 @ 120Hz");
  EXPECT_EQ(vd_menu->submenu[0].disabled, 1);
  EXPECT_EQ(vd_menu->submenu[2].checked, 1);
  EXPECT_STREQ(vd_menu->submenu[3].text, "Keep as Main Display");
  EXPECT_EQ(vd_menu->submenu[3].checkbox, 1);
  EXPECT_EQ(vd_menu->submenu[3].checked, 1);
  EXPECT_EQ(vd_menu->submenu[3].disabled, 0);
  EXPECT_NE(vd_menu->submenu[3].cb, nullptr);
  EXPECT_STREQ(vd_menu->submenu[4].text, "Disconnect Virtual Display");
  EXPECT_NE(vd_menu->submenu[4].cb, nullptr);
}
  #endif

  #if defined(_WIN32) || defined(__APPLE__)
TEST_F(SystemTrayTest, HidesTheVirtualHidBrokerWhenTheNativeGamepadPathWorks) {
  system_tray::set_native_gamepad_available_for_testing(true);
  system_tray::rebuild_tray_menu_for_testing();

  const auto &tray_data = system_tray::tray_data_for_testing();
  ASSERT_NE(tray_data.menu, nullptr);

  // The native path needs neither the broker nor a licence, so the entry goes. Its separator goes
  // with it; the separator above the entry is the one that remains.
  EXPECT_EQ(menu_item(tray_data.menu, "Virtual HID Broker"), nullptr);

  const std::vector<std::string> expected_labels {
    "Open Lumax",
    #ifdef __APPLE__
    "Permissions",
    "-",
    "Virtual Display",
    "Prevent Sleep - On",
    "Install Virtual Microphone...",
    #endif
    "-",
    #ifdef __APPLE__
    "Check for Updates",
    #endif
    #ifdef _WIN32
    "Reset Display Device Config",
    #endif
    "Support Lumax (Ko-fi)",
    #ifdef __APPLE__
    "-",
    #endif
    "Restart",
    "Quit",
  };
  EXPECT_EQ(menu_labels(tray_data.menu), expected_labels);
}

TEST_F(SystemTrayTest, RebuildsTheMenuWhenTheTrayIsCreated) {
  // Change the condition while the tray is down and only then create it: the tray has to publish
  // the layout the condition describes, not the one the menu held while the process loaded.
  system_tray::set_native_gamepad_available_for_testing(true);
  if (const int result = initialize_tray(); result != 0) {
    GTEST_SKIP() << "System tray is unavailable in this environment (code " << result << ")";
  }

  EXPECT_EQ(menu_item(system_tray::tray_data_for_testing().menu, "Virtual HID Broker"), nullptr);
}
  #endif

/**
 * @brief Verify the tray fallback waits for shutdown using an explicitly owned worker thread.
 */
TEST_F(SystemTrayTest, KeepsWorkersRunningWhenTrayIsUnavailable) {
  ASSERT_FALSE(system_tray::tray_initialized_for_testing());
  auto shutdown_event = std::make_shared<safe::event_t<bool>>();
  std::promise<void> tray_loop_exited;
  auto tray_loop = tray_loop_exited.get_future();
  std::jthread tray_worker([shutdown_event, &tray_loop_exited]() {
    system_tray::run_tray_until_exit(shutdown_event);
    tray_loop_exited.set_value();
  });

  EXPECT_EQ(tray_loop.wait_for(100ms), std::future_status::timeout);
  EXPECT_FALSE(shutdown_event->view(0ms));

  shutdown_event->raise(true);
  EXPECT_EQ(tray_loop.wait_for(5s), std::future_status::ready);
  tray_worker.join();
  EXPECT_TRUE(shutdown_event->peek());
  EXPECT_FALSE(system_tray::tray_initialized_for_testing());
}

TEST_F(SystemTrayTest, HonorsPendingShutdownWhenTrayIsUnavailable) {
  ASSERT_FALSE(system_tray::tray_initialized_for_testing());
  auto shutdown_event = std::make_shared<safe::event_t<bool>>();
  shutdown_event->raise(true);

  system_tray::run_tray_until_exit(shutdown_event);

  EXPECT_TRUE(shutdown_event->peek());
  EXPECT_FALSE(system_tray::tray_initialized_for_testing());
}

  #ifndef _WIN32
TEST_F(SystemTrayTest, LifecycleMenuAndStateTransitions) {
  if (const int result = initialize_tray(); result != 0) {
    GTEST_SKIP() << "System tray is unavailable in this environment (code " << result << ")";
  }

  EXPECT_TRUE(system_tray::tray_initialized_for_testing());
  verify_menu();
  verify_state_transitions();

  std::jthread exit_thread([]() {
    std::this_thread::sleep_for(100ms);
    std::ignore = system_tray::end_tray();
  });
  auto shutdown_event = std::make_shared<safe::event_t<bool>>();
  EXPECT_FALSE(shutdown_event->peek());
  system_tray::run_tray_until_exit(shutdown_event);
  EXPECT_TRUE(shutdown_event->peek());
  exit_thread.join();
  EXPECT_FALSE(system_tray::tray_initialized_for_testing());
}
  #endif

  #if defined(__linux__) || defined(__APPLE__) || defined(_WIN32)
/**
 * @brief Fixture that stores visual tray evidence in the test output directory.
 */
class SystemTrayVisualTest: public SystemTrayTest {
protected:
  /**
   * @brief Initialize a clean screenshot output directory for this test suite.
   */
  static void SetUpTestSuite() {
    const std::filesystem::path test_binary_dir {SUNSHINE_TEST_BIN_DIR};
    std::error_code remove_error;
    std::filesystem::remove_all(test_binary_dir / "screenshots", remove_error);
    screenshot::initialize(test_binary_dir);
  }

  /**
   * @brief Wait for a tray notification to be rendered.
   */
  static void wait_for_notification() {
    #ifndef _WIN32
    pump_tray_events();
    #endif
    #if defined(_WIN32) || defined(__APPLE__)
    if (lizardbyte::common::is_github_actions()) {
      pump_tray_events(40, 50ms);
    }
    #endif
    std::this_thread::sleep_for(500ms);
  }

  /**
   * @brief Capture a screenshot and dismiss its native notification.
   *
   * @param name Screenshot filename without the PNG extension.
   */
  static void capture_notification(const std::string &name) {
    wait_for_notification();
    EXPECT_TRUE(screenshot::capture(name));
    waitForNativeNotificationTimeout();
  }

  /**
   * @brief Initialize the tray on the platform's production execution path.
   *
   * @return Zero when initialization succeeds; otherwise, a non-zero error code.
   */
  int initialize_visual_tray() const {
    return initialize_tray();
  }
};

TEST_F(SystemTrayVisualTest, CapturesIconTooltipNotificationsAndMenu) {
  // This test drives the real menu bar: it moves the pointer, captures the screen and posts native
  // notifications. On a hosted runner that sequence does not return, and it cannot be reproduced on
  // a workstation either, because it needs Screen Recording granted to the test binary itself. A
  // hang here would hold every build, so it stays opt-in; set LUMAX_TRAY_VISUAL_TESTS=1 on a machine
  // where the tray can be watched while the test runs.
  if (std::getenv("LUMAX_TRAY_VISUAL_TESTS") == nullptr) {
    GTEST_SKIP() << "set LUMAX_TRAY_VISUAL_TESTS=1 to run the visual tray test";
  }

  std::string unavailable_reason;
  if (!screenshot::is_available(&unavailable_reason)) {
    GTEST_SKIP() << "Screenshot tooling is unavailable: " << unavailable_reason;
  }

  const auto &tray_data = system_tray::tray_data_for_testing();
    #if defined(_WIN32) || defined(__APPLE__)
  ASSERT_EQ(tray_data.iconPathCount, 5);
    #else
  ASSERT_EQ(tray_data.iconPathCount, 4);
    #endif
  for (int icon_index = 0; icon_index < tray_data.iconPathCount; ++icon_index) {
    ASSERT_NE(tray_data.allIconPaths[icon_index], nullptr);
    ASSERT_TRUE(std::filesystem::is_regular_file(tray_data.allIconPaths[icon_index]))
      << "Missing system tray test icon: " << tray_data.allIconPaths[icon_index];
  }

  if (const int result = initialize_visual_tray(); result != 0) {
    GTEST_SKIP() << "System tray is unavailable in this environment (code " << result << ")";
  }

  verify_menu();
  verify_state(0, kTooltip, nullptr, nullptr, std::nullopt, false);
  EXPECT_TRUE(screenshot::capture("sunshine_tray_initial"));

  const int tooltip_position_result = tray_position_mouse_over_icon();
  if (lizardbyte::common::is_github_actions()) {
    ASSERT_EQ(tooltip_position_result, 0);
  }
  if (tooltip_position_result == 0) {
    pump_tray_events(20, 50ms);
    EXPECT_TRUE(screenshot::capture("sunshine_tray_tooltip"));
    EXPECT_EQ(tray_restore_mouse_position(), 0);
  }

  dismissNativeNotifications();
  system_tray::update_tray_playing("Moonlight");
  verify_state(2, "Streaming started for Moonlight", "Stream Started", "Streaming started for Moonlight", 2, false);
  capture_notification("sunshine_tray_streaming");
  system_tray::update_tray_pausing("Moonlight");
  verify_state(3, "Streaming paused for Moonlight", "Stream Paused", "Streaming paused for Moonlight", 3, false);
  capture_notification("sunshine_tray_paused");
  system_tray::update_tray_stopped("Moonlight");
  verify_state(0, kTooltip, "Application Stopped", "Application Moonlight successfully stopped", 0, false);
  capture_notification("sunshine_tray_stopped");
  system_tray::update_tray_require_pin();
  verify_state(0, kTooltip, "Incoming Pairing Request", "Click here to complete the pairing process", 1, true);
  capture_notification("sunshine_tray_pairing_request");

  int menu_position_result = -1;
  if (lizardbyte::common::is_github_actions()) {
    pump_tray_events();
    menu_position_result = tray_position_mouse_over_icon();
    ASSERT_EQ(menu_position_result, 0);
  }

  std::atomic_bool capture_result {false};
  std::jthread capture_thread([&capture_result]() {
    capture_result.store(screenshot::capture("sunshine_tray_menu"), std::memory_order_release);
    std::ignore = system_tray::end_tray();
  });

  tray_show_menu();
  if (menu_position_result == 0) {
    EXPECT_EQ(tray_restore_mouse_position(), 0);
  }
  EXPECT_NE(system_tray::process_tray_events(), 0);
  capture_thread.join();
  EXPECT_TRUE(capture_result.load(std::memory_order_acquire));
}
  #endif

#else

TEST(SystemTrayDisabled, ReportsDisabledBuild) {
  GTEST_SKIP() << "System tray support is disabled in this build";
}

#endif
