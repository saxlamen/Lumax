/**
 * @file src/system_tray.cpp
 * @brief Definitions for the system tray icon and notification system.
 */
// macros
#if defined SUNSHINE_TRAY && SUNSHINE_TRAY >= 1

  /**
   * @def TRAY_ICON
   * @brief Path to the default system tray icon.
   */
  #define TRAY_ICON WEB_DIR "images/lumax-tray.svg"
  /**
   * @def TRAY_ICON_PLAYING
   * @brief Path to the system tray icon used while streaming.
   */
  #define TRAY_ICON_PLAYING WEB_DIR "images/lumax-playing.svg"
  /**
   * @def TRAY_ICON_PAUSING
   * @brief Path to the system tray icon used while streaming is paused.
   */
  #define TRAY_ICON_PAUSING WEB_DIR "images/lumax-pausing.svg"
  /**
   * @def TRAY_ICON_LOCKED
   * @brief Path to the system tray icon used for pairing requests.
   */
  #define TRAY_ICON_LOCKED WEB_DIR "images/lumax-locked.svg"
  /**
   * @def TRAY_ICON_VIRTUALHID
   * @brief Path to the Virtual HID Broker notification icon.
   */
  #define TRAY_ICON_VIRTUALHID WEB_DIR "images/logo-libvirtualhid.svg"

  #if defined(_WIN32)
    /**
     * @def WIN32_LEAN_AND_MEAN
     * @brief Macro for WIN32 LEAN AND MEAN.
     */
    #define WIN32_LEAN_AND_MEAN
    #include <AccCtrl.h>
    #include <AclAPI.h>
  #elif defined(__APPLE__) || defined(__MACH__)
    #include <CoreFoundation/CoreFoundation.h>
    #include <dispatch/dispatch.h>
  #endif

  // standard includes
  #include <array>
  #include <atomic>
  #include <chrono>
  #include <csignal>
  #include <cstddef>
  #include <cstdint>
  #include <filesystem>
  #include <format>
  #include <functional>
  #include <mutex>
  #include <optional>
  #include <string>
  #include <string_view>
  #include <system_error>
  #include <thread>
  #include <unordered_map>
  #include <utility>

  // lib includes
  #include <boost/filesystem.hpp>
  #include <tray.h>
  #if defined(_WIN32) || defined(__APPLE__)
    #include <libvirtualhid/license.hpp>
  #endif

  // local includes
  #include "config.h"
  #include "confighttp.h"
  #include "display_device.h"
  #include "logging.h"
  #include "lumax_version.h"
  #include "platform/common.h"
  #include "process.h"
  #include "src/entry_handler.h"
  #include "string_hash.h"
  #include "system_tray.h"
  #include "thread_safe.h"
  #ifdef _WIN32
    #include "platform/windows/utf_utils.h"
  #elif defined(__APPLE__)
    #include "platform/macos/misc.h"
    #include "platform/macos/permissions.h"
    #include "platform/macos/updates.h"
    #include "platform/macos/virtual_display.h"
    #include "platform/macos/virtual_mic.h"

    #include <dispatch/dispatch.h>
  #endif

using namespace std::literals;

// system_tray namespace
namespace system_tray {
  namespace {
    /**
     * @brief Access the process-wide tray initialization state.
     *
     * @return Atomic initialization flag shared by tray operations.
     */
    std::atomic_bool &tray_initialized_state() {
      static std::atomic_bool initialized {false};
      return initialized;
    }

    /**
     * @brief Access the mutex that serializes tray data and UI changes.
     *
     * @return Mutex shared by tray operations.
     */
    std::mutex &tray_state_mutex() {
      static std::mutex mutex;
      return mutex;
    }

    /**
     * @brief Access the owned tray worker thread.
     *
     * @return Worker thread used by the threaded tray lifecycle.
     */
    std::jthread &tray_worker_thread() {
      static std::jthread worker;
      return worker;
    }

  #if defined(_WIN32) || defined(__APPLE__)
    /**
     * @brief Access storage for dynamic Virtual HID Broker license menu labels.
     *
     * @return Persistent string storage backing the tray menu label pointers.
     */
    std::array<std::string, 9> &virtualhid_license_menu_text_storage() {
      static std::array<std::string, 9> menu_text;
      return menu_text;
    }

    /**
     * @brief Access storage for the Virtual HID Broker compatibility notification.
     *
     * @return Persistent string storage backing the tray notification pointer.
     */
    std::string &virtualhid_driver_notification_text_storage() {
      static std::string notification_text;
      return notification_text;
    }

    #ifdef _WIN32
    /**
     * @brief Access persistent storage for the Virtual HID Broker benefits menu.
     *
     * The tray C API requires a mutable submenu pointer even though Sunshine
     * treats these entries as immutable.
     *
     * @return Persistent Virtual HID Broker benefits menu storage.
     */
    std::array<struct tray_menu, 5> &virtualhid_benefits_menu_storage() {
      static std::array<struct tray_menu, 5> benefits_menu {{
        {.text = "Xbox One, Xbox Series, DualSense (DS5), Switch Pro, and Generic", .disabled = 1},
        {.text = "Raw Input keyboard and mouse for physical-style input", .disabled = 1},
        {.text = "Motion, touchpads, LEDs, and adaptive triggers where supported", .disabled = 1},
        {.text = "Actively developed and supported by LizardByte", .disabled = 1},
        {},
      }};
      return benefits_menu;
    }
    #endif
  #endif
  }  // namespace

  #if defined(_WIN32) || defined(__APPLE__)
  constexpr auto LIBVIRTUALHID_RELEASES_URL = "https://github.com/LizardByte/libvirtualhid/releases/latest"sv;  ///< Latest Virtual HID Broker release.
  #endif

  constexpr auto LUMAX_SUPPORT_URL = "https://ko-fi.com/saxcave"sv;  ///< Ko-fi support page for Lumax.

  void tray_open_ui_cb([[maybe_unused]] struct tray_menu *item) {
    BOOST_LOG(info) << "Opening UI from system tray"sv;
    launch_ui();
  }

  /**
   * @brief Open the Lumax Ko-fi support page from the system tray.
   *
   * @param item Triggered tray menu item.
   */
  void tray_support_cb([[maybe_unused]] struct tray_menu *item) {
    BOOST_LOG(info) << "Opening Ko-fi support page from system tray"sv;
    platf::open_url(std::string {LUMAX_SUPPORT_URL});
  }

  #ifdef __APPLE__
  /**
   * @brief Ask Sparkle to look for an update now.
   *
   * Scheduled checks run on their own; this is for when the user asks.
   *
   * @param item Triggered tray menu item.
   */
  void tray_check_for_updates_cb([[maybe_unused]] struct tray_menu *item) {
    BOOST_LOG(info) << "Checking for updates from system tray"sv;
    platf::macos::check_for_updates();
  }
  #endif

  #if defined(_WIN32) || defined(__APPLE__)
  void tray_virtualhid_license_cb([[maybe_unused]] struct tray_menu *item) {
    BOOST_LOG(info) << "Opening Virtual HID Broker license settings from system tray"sv;
    #ifdef _WIN32
    launch_ui(config::input.gamepad_driver == config::GAMEPAD_DRIVER_VIGEMBUS ? "/config#gamepad_driver" : "/troubleshooting#virtualhid-license");
    #else
    launch_ui("/troubleshooting#virtualhid-license");
    #endif
  }

  void tray_virtualhid_download_cb([[maybe_unused]] struct tray_menu *item) {
    BOOST_LOG(info) << "Opening Virtual HID Broker download from system tray"sv;
    platf::open_url(std::string {LIBVIRTUALHID_RELEASES_URL});
  }
  #endif

  /**
   * @brief Forwards tray backend log messages to Sunshine's BOOST_LOG logger.
   * @param level Log level: 0=debug, 1=info, 2=warning, 3=error.
   * @param msg The message string from the tray backend.
   */
  static void qt_log_to_boost(int level, const char *msg) {
    if (msg == nullptr) {
      return;
    }
    switch (level) {
      case 0:
        BOOST_LOG(debug) << "Qt: " << msg;
        break;
      case 1:
        BOOST_LOG(info) << "Qt: " << msg;
        break;
      case 2:
        BOOST_LOG(warning) << "Qt: " << msg;
        break;
      default:
        BOOST_LOG(error) << "Qt: " << msg;
        break;
    }
  }

  void tray_reset_display_device_config_cb([[maybe_unused]] struct tray_menu *item) {
    BOOST_LOG(info) << "Resetting display device config from system tray"sv;

    std::ignore = display_device::reset_persistence();
  }

  void tray_restart_cb([[maybe_unused]] struct tray_menu *item) {
    BOOST_LOG(info) << "Restarting from system tray"sv;

    platf::restart();
  }

  void tray_quit_cb([[maybe_unused]] struct tray_menu *item) {
    BOOST_LOG(info) << "Quitting from system tray"sv;

  #ifdef _WIN32
    // If we're running in a service, return a special status to
    // tell it to terminate too, otherwise it will just respawn us.
    if (GetConsoleWindow() == nullptr) {
      lifetime::exit_sunshine(ERROR_SHUTDOWN_IN_PROGRESS, true);
      return;
    }
  #endif

    lifetime::exit_sunshine(0, true);
  }

  #if defined(_WIN32) || defined(__APPLE__)
  /**
   * @brief Create the initial Virtual HID Broker license submenu.
   *
   * @return Menu storage with a checking state, benefits, license settings, and driver download.
   */
  std::array<struct tray_menu, 9> initial_virtualhid_license_menu() {
    std::array<struct tray_menu, 9> menu {};
    menu[0] = {.text = "Status: Checking", .disabled = 1};
    menu[1] = {.text = "-"};
    menu[2] = {.text = "Get/Manage License", .cb = tray_virtualhid_license_cb};
    #ifdef _WIN32
    menu[3] = {.text = "Virtual HID Broker Benefits", .submenu = virtualhid_benefits_menu_storage().data()};
    menu[4] = {.text = "Download Virtual HID Broker", .cb = tray_virtualhid_download_cb};
    #else
    menu[3] = {.text = "Download Virtual HID Broker", .cb = tray_virtualhid_download_cb};
    #endif
    return menu;
  }

  static auto virtualhid_license_menu = initial_virtualhid_license_menu();  ///< Virtual HID Broker license submenu.
  #endif

  #ifdef __APPLE__
  /**
   * @brief Leave macOS tray menu presentation to AppKit's native status item.
   *
   * NSStatusItem opens an attached context menu on mouse press. Supplying a
   * callback prevents the tray library from opening a second popup on activation.
   *
   * @param tray_icon Tray icon that received the click.
   */
  void tray_native_menu_click_cb([[maybe_unused]] struct tray *tray_icon) {
  }

  /**
   * @brief Storage for the macOS permission submenu labels.
   *
   * @return The label storage, one slot per submenu entry.
   */
  std::array<std::string, 7> &permission_menu_text_storage() {
    static std::array<std::string, 7> storage;
    return storage;
  }

  /**
   * @brief Storage for the start-at-login menu label.
   *
   * The label carries the current setting, so it cannot be a literal, and the tray keeps a
   * pointer to it while the menu is live.
   *
   * @return Persistent string storage backing the start-at-login tray label.
   */
  std::string &autostart_menu_text_storage() {
    static std::string storage;
    return storage;
  }

  /**
   * @brief Storage for the prevent-sleep menu label.
   *
   * The label carries the current setting, so it cannot be a literal, and the tray keeps a
   * pointer to it while the menu is live.
   *
   * @return Persistent string storage backing the prevent-sleep tray label.
   */
  std::string &prevent_sleep_menu_text_storage() {
    static std::string storage;
    return storage;
  }

  /**
   * @brief Access the persistent string storage backing the virtual microphone tray label.
   *
   * @return Persistent string storage backing the virtual microphone tray label.
   */
  std::string &virtual_mic_menu_text_storage() {
    static std::string storage;
    return storage;
  }

  /**
   * @brief Access the persistent string storage backing the virtual display status label.
   *
   * @return Persistent string storage backing the virtual display status submenu label.
   */
  std::string &virtual_display_status_text_storage() {
    static std::string storage;
    return storage;
  }

  /**
   * @brief Assign text and behavior to one permission submenu item.
   *
   * @tparam Callback Callback type accepted by the tray library.
   * @param menu Submenu to populate.
   * @param index Submenu index to populate.
   * @param text User-visible menu text.
   * @param disabled Whether the item is informational rather than actionable.
   * @param callback Callback invoked for actionable items.
   */
  template<typename Callback = std::nullptr_t>
  void set_permission_menu_item(
    std::array<struct tray_menu, 7> &menu,
    const std::size_t index,
    std::string text,
    const bool disabled,
    Callback callback = nullptr
  ) {
    auto &menu_text = permission_menu_text_storage();
    menu_text[index] = std::move(text);
    menu[index] = {
      .text = menu_text[index].c_str(),
      .disabled = disabled,
      .cb = callback,
    };
  }

  void tray_permission_item_cb(struct tray_menu *item);
  void tray_autostart_item_cb(struct tray_menu *item);
  void tray_prevent_sleep_item_cb(struct tray_menu *item);
  void tray_virtual_mic_item_cb(struct tray_menu *item);
  void tray_virtual_display_persistent_cb(struct tray_menu *item);
  void tray_virtual_display_keep_main_cb(struct tray_menu *item);
  void tray_virtual_display_disconnect_cb(struct tray_menu *item);

  /**
   * @brief Fill a permission submenu from what macOS says right now.
   *
   * @param menu Submenu to fill.
   */
  void fill_permission_menu(std::array<struct tray_menu, 7> &menu) {
    menu = {};

    const auto status = platf::macos::permission_status();
    std::size_t index = 0;
    for (; index < status.size() && index + 2 < menu.size(); ++index) {
      set_permission_menu_item(
        menu,
        index,
        std::format("{} - {}", status[index].name, status[index].granted ? "Granted" : "Needed"),
        false,
        tray_permission_item_cb
      );
    }

    if (platf::autostart_supported() && index + 2 < menu.size()) {
      set_permission_menu_item(
        menu,
        index,
        std::format("Start at login - {}", platf::autostart_enabled() ? "On" : "Off"),
        false,
        tray_autostart_item_cb
      );
      ++index;
    }

    menu[index] = {.text = "-"};
    set_permission_menu_item(menu, index + 1, "Quit and reopen Sunshine after granting", true);
  }

  /**
   * @brief Build the permission submenu as things stand when the tray starts.
   *
   * @return The submenu entries, terminated by an empty entry.
   */
  std::array<struct tray_menu, 7> initial_permission_menu() {
    std::array<struct tray_menu, 7> menu {};
    fill_permission_menu(menu);
    return menu;
  }

  static auto permission_menu = initial_permission_menu();  ///< macOS permission submenu.

  void tray_permission_item_request(void *context);
  void tray_autostart_item_request(void *context);
  #endif

  #ifdef SUNSHINE_TESTS
  /**
   * @brief Conditions the tray menu is built from, as a test may choose them.
   *
   * The native gamepad probe caches its answer once per process and the permission checklist
   * reads what System Settings holds for this machine, so neither can be driven from a test.
   * An unset member means the production answer is used.
   */
  struct menu_condition_overrides_t {
    std::optional<bool> native_gamepad_available;  ///< Reported native gamepad availability.
    std::optional<bool> permissions_granted;  ///< Reported answer for every permission being granted.
    #ifdef __APPLE__
    std::optional<platf::macos::driver_state_e> virtual_mic_driver_state;  ///< Reported virtual microphone driver state.
    std::optional<virtual_display_status_t> virtual_display_status;  ///< Reported virtual display status.
    #endif
  };

  /**
   * @brief Access the storage backing the menu condition overrides.
   *
   * @return Persistent override storage shared by the menu builder and the tests.
   */
  menu_condition_overrides_t &menu_condition_overrides() {
    static menu_condition_overrides_t overrides;
    return overrides;
  }
  #endif

  /**
   * @brief Whether the native gamepad path can serve input without the Virtual HID Broker.
   *
   * macOS asks whether this process can create an IOHIDUserDevice; when it can, the broker and
   * its licence are optional extras rather than requirements. Every other platform has no
   * native path to fall back to, so the entry stays there.
   *
   * @return True when the broker submenu has nothing to offer.
   */
  bool native_gamepad_path_available() {
  #ifdef SUNSHINE_TESTS
    if (const auto override = menu_condition_overrides().native_gamepad_available; override.has_value()) {
      return override.value();
    }
  #endif

  #ifdef __APPLE__
    return platf::native_gamepad_available();
  #else
    return false;
  #endif
  }

  /**
   * @brief Whether macOS has granted every permission Lumax needs.
   *
   * Named apart from platf::required_permissions_granted(), which answers the same question for a
   * list a caller supplies rather than for the checklist this menu is built from.
   *
   * @return True when the permission checklist has nothing left to act on.
   */
  bool all_permissions_granted() {
  #ifdef SUNSHINE_TESTS
    if (const auto override = menu_condition_overrides().permissions_granted; override.has_value()) {
      return override.value();
    }
  #endif

  #ifdef __APPLE__
    const auto status = platf::macos::permission_status();
    if (status.empty()) {
      return false;
    }

    for (const auto &permission : status) {
      if (!permission.granted) {
        return false;
      }
    }

    return true;
  #else
    return false;
  #endif
  }

  /**
   * @brief Number of slots in the top-level tray menu storage.
   *
   * The longest layout is macOS with both optional submenus shown: fourteen entries (including
   * group separators) and the empty entry that terminates them.
   */
  constexpr std::size_t TOP_LEVEL_MENU_CAPACITY = 16;

  #ifdef __APPLE__
  /**
   * @brief Return the effective virtual microphone driver state, honoring test overrides.
   *
   * @return Current or overridden `platf::macos::driver_state_e`.
   */
  platf::macos::driver_state_e effective_virtual_mic_driver_state() {
    #ifdef SUNSHINE_TESTS
    if (const auto override = menu_condition_overrides().virtual_mic_driver_state; override.has_value()) {
      return override.value();
    }
    #endif
    return platf::macos::driver_state();
  }

  /**
   * @brief Return the macOS tray menu label for managing `LumaxMic.driver`.
   *
   * @return User-visible menu item text.
   */
  std::string virtual_mic_menu_label() {
    switch (effective_virtual_mic_driver_state()) {
      case platf::macos::driver_state_e::installed:
        return "Uninstall Virtual Microphone...";
      case platf::macos::driver_state_e::update_available:
        return "Update Virtual Microphone...";
      case platf::macos::driver_state_e::not_installed:
      default:
        return "Install Virtual Microphone...";
    }
  }

  /**
   * @brief Return the effective virtual display status, honoring test overrides.
   *
   * @return Current or overridden `virtual_display_status_t`.
   */
  virtual_display_status_t effective_virtual_display_status() {
    #ifdef SUNSHINE_TESTS
    if (const auto override = menu_condition_overrides().virtual_display_status; override.has_value()) {
      return override.value();
    }
    #endif
    return ::virtual_display_get_status();
  }

  /**
   * @brief Format the disabled status line for the macOS Virtual Display submenu.
   *
   * @param status Current virtual display status snapshot.
   * @return User-visible status string.
   */
  std::string virtual_display_status_label(const virtual_display_status_t &status) {
    if (status.active && status.width > 0 && status.height > 0 && status.fps > 0) {
      return std::format("Status: {}x{} @ {}Hz", status.width, status.height, status.fps);
    }
    return "Status: Inactive";
  }

  /**
   * @brief Populate the macOS Virtual Display submenu from current status.
   *
   * @param menu Submenu storage to populate.
   */
  void fill_virtual_display_menu(std::array<struct tray_menu, 6> &menu) {
    menu = {};
    const auto status = effective_virtual_display_status();
    auto &status_text = virtual_display_status_text_storage();
    status_text = virtual_display_status_label(status);
    menu[0] = {.text = status_text.c_str(), .disabled = 1};
    menu[1] = {.text = "-"};
    menu[2] = {
      .text = "Keep Always On",
      .checked = status.persistent ? 1 : 0,
      .checkbox = 1,
      .cb = tray_virtual_display_persistent_cb,
    };
    menu[3] = {
      .text = "Keep as Main Display",
      .disabled = status.persistent ? 0 : 1,
      .checked = status.keep_main ? 1 : 0,
      .checkbox = 1,
      .cb = tray_virtual_display_keep_main_cb,
    };
    menu[4] = {
      .text = "Disconnect Virtual Display",
      .cb = tray_virtual_display_disconnect_cb,
    };
  }

  /**
   * @brief Build the initial macOS Virtual Display submenu.
   *
   * @return Populated submenu array terminated by an empty entry.
   */
  std::array<struct tray_menu, 6> initial_virtual_display_menu() {
    std::array<struct tray_menu, 6> menu {};
    fill_virtual_display_menu(menu);
    return menu;
  }

  static auto virtual_display_menu = initial_virtual_display_menu();  ///< macOS Virtual Display submenu.
  #endif

  /**
   * @brief Build the top-level tray menu from the conditions that apply right now.
   *
   * macOS drops the Permissions submenu once every required permission is granted and lifts the
   * start-at-login entry to the top level, because that setting lives inside the submenu and
   * would otherwise become unreachable. It also drops the Virtual HID Broker submenu when the
   * native gamepad path works, which needs neither the broker nor a licence. Windows and Linux
   * keep every entry they have always shown.
   *
   * The prevent-sleep entry is a top-level setting rather than a permission, so it is shown in
   * every macOS layout and follows the setting it toggles the way the start-at-login entry does.
   *
   * Dropping a submenu drops the separator that followed it, so the menu never ends on a rule
   * that separates nothing.
   *
   * Tray menu labels currently use the project's English source strings.
   *
   * @return The menu entries, terminated by an empty entry.
   */
  std::array<struct tray_menu, TOP_LEVEL_MENU_CAPACITY> initial_top_level_menu() {
    std::array<struct tray_menu, TOP_LEVEL_MENU_CAPACITY> menu {};

    std::size_t index = 0;
    menu[index++] = {.text = "Open Lumax", .cb = tray_open_ui_cb};

  #ifdef __APPLE__
    if (!all_permissions_granted()) {
      menu[index++] = {.text = "Permissions", .submenu = permission_menu.data()};
    }

    menu[index++] = {.text = "-"};
    menu[index++] = {.text = "Virtual Display", .submenu = virtual_display_menu.data()};

    auto &prevent_sleep_text = prevent_sleep_menu_text_storage();
    prevent_sleep_text = std::format("Prevent Sleep - {}", config::sunshine.prevent_sleep ? "On" : "Off");
    menu[index++] = {.text = prevent_sleep_text.c_str(), .cb = tray_prevent_sleep_item_cb};

    auto &virtual_mic_text = virtual_mic_menu_text_storage();
    virtual_mic_text = virtual_mic_menu_label();
    menu[index++] = {.text = virtual_mic_text.c_str(), .cb = tray_virtual_mic_item_cb};

    menu[index++] = {.text = "-"};
  #else
    menu[index++] = {.text = "-"};
  #endif

  #if defined(_WIN32) || defined(__APPLE__)
    if (!native_gamepad_path_available()) {
      menu[index++] = {.text = "Virtual HID Broker", .submenu = virtualhid_license_menu.data()};
      menu[index++] = {.text = "-"};
    }
  #endif

  #ifdef __APPLE__
    if (all_permissions_granted()) {
      auto &autostart_text = autostart_menu_text_storage();
      autostart_text = std::format("Start at login - {}", platf::autostart_enabled() ? "On" : "Off");
      menu[index++] = {.text = autostart_text.c_str(), .cb = tray_autostart_item_cb};
    }

    menu[index++] = {.text = "Check for Updates", .cb = tray_check_for_updates_cb};
  #endif

  // Currently display device settings are only supported on Windows
  #ifdef _WIN32
    menu[index++] = {.text = "Reset Display Device Config", .cb = tray_reset_display_device_config_cb};
  #endif

    menu[index++] = {.text = "Support Lumax (Ko-fi)", .cb = tray_support_cb};
  #ifdef __APPLE__
    menu[index++] = {.text = "-"};
  #endif
    menu[index++] = {.text = "Restart", .cb = tray_restart_cb};
    menu[index++] = {.text = "Quit", .cb = tray_quit_cb};

    return menu;
  }

  static auto top_level_menu = initial_top_level_menu();  ///< Top-level tray menu storage.

  /**
   * @brief Rebuild the stored top-level menu after the conditions it encodes change.
   *
   * The tray backend points at the individual entries while the menu is live, so the entries are
   * replaced in place instead of the storage being reallocated.
   */
  void rebuild_top_level_menu() {
  #ifdef __APPLE__
    fill_virtual_display_menu(virtual_display_menu);
  #endif
    top_level_menu = initial_top_level_menu();
  }

  // Tray menu
  static struct tray tray = {
    .icon = TRAY_ICON,
    .tooltip = PROJECT_NAME " " LUMAX_VERSION,
  #ifdef __APPLE__
    .cb = tray_native_menu_click_cb,
  #endif
    .menu = top_level_menu.data(),
  #if defined(_WIN32) || defined(__APPLE__)
    .iconPathCount = 5,
    .allIconPaths = {TRAY_ICON, TRAY_ICON_LOCKED, TRAY_ICON_PLAYING, TRAY_ICON_PAUSING, TRAY_ICON_VIRTUALHID},
  #else
    .iconPathCount = 4,
    .allIconPaths = {TRAY_ICON, TRAY_ICON_LOCKED, TRAY_ICON_PLAYING, TRAY_ICON_PAUSING},
  #endif
  };

  #ifdef __APPLE__
  /**
   * @brief Republish the permission submenu and the top-level menu.
   *
   * Both encode state the user can change from the menu itself: the permission labels follow
   * System Settings, and the start-at-login entry follows the setting it toggles. The top level
   * is rebuilt rather than patched in place because hiding the Permissions submenu has to bring
   * the start-at-login entry out with it.
   *
   * The caller holds the tray state mutex and has confirmed the tray is initialized.
   */
  void republish_tray_menus() {
    fill_permission_menu(permission_menu);
    rebuild_top_level_menu();
    tray_update(&tray);
  }

  /**
   * @brief Ask for the permission whose submenu item was clicked.
   *
   * @param context Submenu index of the permission to ask for.
   */
  void tray_permission_item_request(void *context) {
    const auto index = static_cast<std::size_t>(reinterpret_cast<std::uintptr_t>(context));
    const auto status = platf::macos::permission_status();
    if (index >= status.size()) {
      return;
    }

    BOOST_LOG(info) << "Asking for a macOS permission from the system tray: "sv << status[index].key;
    platf::macos::request_permission(status[index].key, false);

    const std::scoped_lock lock(tray_state_mutex());
    if (tray_initialized_state().load()) {
      republish_tray_menus();
    }
  }

  /**
   * @brief Turn start at login on or off, then republish the menu label.
   *
   * @param context Unused.
   */
  void tray_autostart_item_request([[maybe_unused]] void *context) {
    const bool was_enabled = platf::autostart_enabled();
    BOOST_LOG(info) << "Toggling start at login from the system tray: turning "sv << (was_enabled ? "off" : "on");

    if (!platf::set_autostart_enabled(!was_enabled)) {
      BOOST_LOG(warning) << "macOS did not accept the start-at-login change"sv;
    }

    const std::scoped_lock lock(tray_state_mutex());
    if (tray_initialized_state().load()) {
      republish_tray_menus();
    }
  }

  /**
   * @brief Handle a click on the start-at-login item.
   *
   * @param item The clicked submenu item.
   */
  void tray_autostart_item_cb([[maybe_unused]] struct tray_menu *item) {
    dispatch_async_f(dispatch_get_main_queue(), nullptr, tray_autostart_item_request);
  }

  /**
   * @brief Turn sleep prevention on or off, then republish the menu label.
   *
   * The setting decides whether the sleep-prevention assertion is held, so toggling it applies or
   * releases the assertion as well, and the new value is written to the configuration file so it
   * survives a restart.
   *
   * @param context Unused.
   */
  void tray_prevent_sleep_item_request([[maybe_unused]] void *context) {
    const bool was_enabled = config::sunshine.prevent_sleep;
    BOOST_LOG(info) << "Toggling sleep prevention from the system tray: turning "sv << (was_enabled ? "off" : "on");

    config::sunshine.prevent_sleep = !was_enabled;
    config::save_prevent_sleep(config::sunshine.prevent_sleep);

    if (!platf::set_prevent_sleep(config::sunshine.prevent_sleep)) {
      BOOST_LOG(warning) << "macOS did not accept the sleep-prevention change"sv;
    }

    const std::scoped_lock lock(tray_state_mutex());
    if (tray_initialized_state().load()) {
      republish_tray_menus();
    }
  }

  /**
   * @brief Handle a click on the prevent-sleep item.
   *
   * @param item The clicked menu item.
   */
  void tray_prevent_sleep_item_cb([[maybe_unused]] struct tray_menu *item) {
    dispatch_async_f(dispatch_get_main_queue(), nullptr, tray_prevent_sleep_item_request);
  }

  /**
   * @brief Republish the tray menu on the main queue after a virtual microphone driver action.
   *
   * @param context Unused.
   */
  void tray_virtual_mic_item_republish([[maybe_unused]] void *context) {
    const std::scoped_lock lock(tray_state_mutex());
    if (tray_initialized_state().load()) {
      republish_tray_menus();
    }
  }

  /**
   * @brief Run the privileged virtual microphone driver install or uninstall off the main queue.
   *
   * @param context Non-null to uninstall; null to install or update.
   */
  void tray_virtual_mic_item_worker(void *context) {
    if (context != nullptr) {
      platf::macos::uninstall_driver();
    } else {
      platf::macos::install_driver();
    }
    dispatch_async_f(dispatch_get_main_queue(), nullptr, tray_virtual_mic_item_republish);
  }

  /**
   * @brief Handle a virtual microphone tray menu action on the main queue.
   *
   * @param context Unused.
   */
  void tray_virtual_mic_item_request([[maybe_unused]] void *context) {
    const bool uninstall = effective_virtual_mic_driver_state() == platf::macos::driver_state_e::installed;
    dispatch_async_f(
      dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0),
      uninstall ? reinterpret_cast<void *>(1) : nullptr,
      tray_virtual_mic_item_worker
    );
  }

  /**
   * @brief Handle a click on the virtual microphone menu item.
   *
   * @param item The clicked menu item.
   */
  void tray_virtual_mic_item_cb([[maybe_unused]] struct tray_menu *item) {
    dispatch_async_f(dispatch_get_main_queue(), nullptr, tray_virtual_mic_item_request);
  }

  /**
   * @brief Republish the tray menu on the main queue after a virtual display action.
   *
   * @param context Unused.
   */
  void tray_virtual_display_republish([[maybe_unused]] void *context) {
    const std::scoped_lock lock(tray_state_mutex());
    if (tray_initialized_state().load()) {
      republish_tray_menus();
    }
  }

  /**
   * @brief Toggle persistent virtual display mode off the main queue and refresh the tray.
   *
   * @param context Non-null to enable persistence; null to disable it.
   */
  void tray_virtual_display_persistent_worker(void *context) {
    const bool enable = context != nullptr;
    ::virtual_display_set_persistent(enable);
    dispatch_async_f(dispatch_get_main_queue(), nullptr, tray_virtual_display_republish);
  }

  /**
   * @brief Read current persistent state on the main queue and dispatch the worker.
   *
   * @param context Unused.
   */
  void tray_virtual_display_persistent_request([[maybe_unused]] void *context) {
    const bool next_persistent = !effective_virtual_display_status().persistent;
    dispatch_async_f(
      dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0),
      next_persistent ? reinterpret_cast<void *>(1) : nullptr,
      tray_virtual_display_persistent_worker
    );
  }

  /**
   * @brief Handle a click on the Virtual Display "Keep Always On" toggle.
   *
   * @param item The clicked menu item.
   */
  void tray_virtual_display_persistent_cb([[maybe_unused]] struct tray_menu *item) {
    dispatch_async_f(dispatch_get_main_queue(), nullptr, tray_virtual_display_persistent_request);
  }

  /**
   * @brief Update the keep-as-main-display setting off the main queue and refresh the tray.
   *
   * @param context Non-null to keep the virtual display as main; null to restore main.
   */
  void tray_virtual_display_keep_main_worker(void *context) {
    const bool enable = context != nullptr;
    ::virtual_display_set_keep_main(enable);
    dispatch_async_f(dispatch_get_main_queue(), nullptr, tray_virtual_display_republish);
  }

  /**
   * @brief Read current keep-main state on the main queue and dispatch the worker.
   *
   * @param context Unused.
   */
  void tray_virtual_display_keep_main_request([[maybe_unused]] void *context) {
    const bool next_keep_main = !effective_virtual_display_status().keep_main;
    dispatch_async_f(
      dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0),
      next_keep_main ? reinterpret_cast<void *>(1) : nullptr,
      tray_virtual_display_keep_main_worker
    );
  }

  /**
   * @brief Handle a click on the Virtual Display "Keep as Main Display" toggle.
   *
   * @param item The clicked menu item.
   */
  void tray_virtual_display_keep_main_cb([[maybe_unused]] struct tray_menu *item) {
    dispatch_async_f(dispatch_get_main_queue(), nullptr, tray_virtual_display_keep_main_request);
  }

  /**
   * @brief Disconnect the active virtual display off the main queue and refresh the tray.
   *
   * @param context Unused.
   */
  void tray_virtual_display_disconnect_worker([[maybe_unused]] void *context) {
    ::virtual_display_disconnect();
    dispatch_async_f(dispatch_get_main_queue(), nullptr, tray_virtual_display_republish);
  }

  /**
   * @brief Handle a click on the Virtual Display "Disconnect Virtual Display" action.
   *
   * @param item The clicked menu item.
   */
  void tray_virtual_display_disconnect_cb([[maybe_unused]] struct tray_menu *item) {
    dispatch_async_f(
      dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0),
      nullptr,
      tray_virtual_display_disconnect_worker
    );
  }

  /**
   * @brief Handle a click on one of the permission submenu items.
   *
   * @param item The clicked submenu item.
   */
  void tray_permission_item_cb(struct tray_menu *item) {
    const auto *first = permission_menu.data();
    std::size_t index = 0;
    for (; index < permission_menu.size(); ++index) {
      if (first + index == item) {
        break;
      }
    }

    if (index >= permission_menu.size()) {
      return;
    }

    dispatch_async_f(dispatch_get_main_queue(), reinterpret_cast<void *>(static_cast<std::uintptr_t>(index)), tray_permission_item_request);
  }
  #endif

  #ifdef SUNSHINE_TESTS
  const struct tray &tray_data_for_testing() {
    return tray;
  }

  bool tray_initialized_for_testing() {
    return tray_initialized_state().load();
  }

  void set_native_gamepad_available_for_testing(const std::optional<bool> available) {
    menu_condition_overrides().native_gamepad_available = available;
  }

  void set_permissions_all_granted_for_testing(const std::optional<bool> granted) {
    menu_condition_overrides().permissions_granted = granted;
  }

  void rebuild_tray_menu_for_testing() {
    const std::scoped_lock lock(tray_state_mutex());
    rebuild_top_level_menu();
  }

    #ifdef __APPLE__
  /**
   * @brief Run the prevent-sleep tray handler directly instead of through the main queue.
   */
  void run_prevent_sleep_item_request_for_testing() {
    tray_prevent_sleep_item_request(nullptr);
  }

  void set_virtual_mic_driver_state_for_testing(const std::optional<platf::macos::driver_state_e> state) {
    menu_condition_overrides().virtual_mic_driver_state = state;
  }

  void set_virtual_display_status_for_testing(const std::optional<virtual_display_status_t> &status) {
    menu_condition_overrides().virtual_display_status = status;
  }
    #endif

  void reset_tray_data_for_testing() {
    const std::scoped_lock lock(tray_state_mutex());
    menu_condition_overrides() = {};
    tray.icon = tray.allIconPaths[0];
    tray.tooltip = PROJECT_NAME " " LUMAX_VERSION;
    tray.notification_icon = nullptr;
    tray.notification_text = nullptr;
    tray.notification_title = nullptr;
    tray.notification_cb = nullptr;
    #if defined(_WIN32) || defined(__APPLE__)
    virtualhid_license_menu_text_storage() = {};
    virtualhid_driver_notification_text_storage().clear();
    virtualhid_license_menu = initial_virtualhid_license_menu();
    #endif
    #ifdef __APPLE__
    autostart_menu_text_storage().clear();
    prevent_sleep_menu_text_storage().clear();
    virtual_mic_menu_text_storage().clear();
    virtual_display_status_text_storage().clear();
    fill_virtual_display_menu(virtual_display_menu);
    #endif
    top_level_menu = initial_top_level_menu();
  }
  #endif

  #if defined(_WIN32) || defined(__APPLE__)
  /**
   * @brief Return the user-visible label for a Virtual HID Broker license state.
   *
   * @param state License state reported by libvirtualhid.
   * @return Short state label suitable for a tray menu.
   */
  std::string_view virtualhid_license_state_label(lvh::LicenseState state) {
    using enum lvh::LicenseState;

    switch (state) {
      case unlicensed:
        return "Not Activated";
      case licensed:
        return "Licensed";
      case expired:
        return "Expired";
      case disabled:
        return "Disabled";
      case invalid:
        return "Invalid";
      case unavailable:
      default:
        return "Unavailable";
    }
  }

  /**
   * @brief Return explanatory tray text for a non-active license state.
   *
   * @param state License state reported by libvirtualhid.
   * @return Short explanation of the state.
   */
  std::string_view virtualhid_license_state_detail(lvh::LicenseState state) {
    using enum lvh::LicenseState;

    switch (state) {
      case unlicensed:
        return "No license is active on this machine";
      case expired:
        return "The license on this machine has expired";
      case disabled:
        return "The license on this machine is disabled";
      case invalid:
        return "The license on this machine is invalid";
      case licensed:
        return "This machine is activated";
      case unavailable:
      default:
        return "The local license service is unavailable";
    }
  }

  /**
   * @brief Assign text and behavior to one Virtual HID Broker submenu item.
   *
   * @tparam Callback Callback type accepted by the tray library.
   * @param index Submenu index to populate.
   * @param text User-visible menu text.
   * @param disabled Whether the item is informational rather than actionable.
   * @param callback Callback invoked for actionable items.
   */
  template<typename Callback = std::nullptr_t>
  void set_virtualhid_license_menu_item(
    const std::size_t index,
    std::string text,
    const bool disabled,
    Callback callback = nullptr
  ) {
    auto &menu_text = virtualhid_license_menu_text_storage();
    menu_text[index] = std::move(text);
    virtualhid_license_menu[index] = {
      .text = menu_text[index].c_str(),
      .disabled = disabled,
      .cb = callback,
    };
  }

  /**
   * @brief Rebuild the Virtual HID Broker submenu for the latest license state.
   *
   * @param license Latest machine license details.
   */
  void rebuild_virtualhid_license_menu(const lvh::LicenseStatus &license) {
    virtualhid_license_menu = {};
    virtualhid_license_menu_text_storage() = {};

    set_virtualhid_license_menu_item(0, std::format("Status: {}", virtualhid_license_state_label(license.state)), true);
    if (license.licensed()) {
      set_virtualhid_license_menu_item(
        1,
        license.plan_name.empty() ? std::string {virtualhid_license_state_detail(license.state)} : std::format("Plan: {}", license.plan_name),
        true
      );
      set_virtualhid_license_menu_item(
        2,
        license.customer_email.empty() ? "Customer: Not reported" : std::format("Customer: {}", license.customer_email),
        true
      );
      set_virtualhid_license_menu_item(
        3,
        license.activation_limit == 0 ?
          "Machine activation limit: Not reported" :
          std::format("Machine activation limit: {}", license.activation_limit),
        true
      );
    } else {
      set_virtualhid_license_menu_item(1, std::string {virtualhid_license_state_detail(license.state)}, true);
    #ifdef _WIN32
      set_virtualhid_license_menu_item(2, "Driver-backed keyboard, mouse, and gamepads are locked", true);
    #else
      set_virtualhid_license_menu_item(2, "Virtual gamepads are locked", true);
    #endif
      set_virtualhid_license_menu_item(
        3,
        license.service_available ? "License service: Available" : "License service: Unavailable",
        true
      );
    }
    virtualhid_license_menu[4] = {.text = "-"};
    set_virtualhid_license_menu_item(5, "Get/Manage License", false, tray_virtualhid_license_cb);
    #ifdef _WIN32
    set_virtualhid_license_menu_item(6, "Virtual HID Broker Benefits", false);
    virtualhid_license_menu[6].submenu = virtualhid_benefits_menu_storage().data();
    set_virtualhid_license_menu_item(7, "Download Virtual HID Broker", false, tray_virtualhid_download_cb);
    #else
    set_virtualhid_license_menu_item(6, "Download Virtual HID Broker", false, tray_virtualhid_download_cb);
    #endif
  }

  /**
   * @brief Clear notification fields before replacing the tray state.
   */
  void clear_tray_notification() {
    tray.notification_title = nullptr;
    tray.notification_text = nullptr;
    tray.notification_cb = nullptr;
    tray.notification_icon = nullptr;
  }

  void update_tray_virtualhid_license(const lvh::LicenseStatus &license, const bool notify_if_unlicensed) {
    const std::scoped_lock lock(tray_state_mutex());
    clear_tray_notification();
    rebuild_virtualhid_license_menu(license);

    #ifdef _WIN32
    if (config::input.controller && config::input.gamepad_driver.empty()) {
      tray.notification_title = "Choose a Gamepad Backend";
      tray.notification_text =
        "Choose a gamepad backend in Input settings. Virtual HID Broker is a paid upgrade; ViGEmBus is limited and has reached end of life.";
      tray.notification_icon = tray.allIconPaths[4];
      tray.notification_cb = []() {
        launch_ui("/config#gamepad_driver");
      };
    } else if (config::input.controller && config::input.gamepad_driver != config::GAMEPAD_DRIVER_NONE && config::input.gamepad_driver != config::GAMEPAD_DRIVER_VIGEMBUS && notify_if_unlicensed && !license.licensed()) {
      tray.notification_title = "Virtual HID Broker License";
      tray.notification_text =
        "Get or manage a license, or use the limited, end-of-life ViGEmBus driver.";
      tray.notification_icon = tray.allIconPaths[4];
      tray.notification_cb = []() {
        launch_ui("/troubleshooting#virtualhid-license");
      };
    }
    #else
    if (config::input.controller && config::input.gamepad_driver != config::GAMEPAD_DRIVER_NONE && notify_if_unlicensed && !license.licensed()) {
      if (license.service_available) {
        tray.notification_title = "Virtual HID Broker License";
        tray.notification_text = "Activate a machine license to use virtual gamepads. Click to manage the license.";
        tray.notification_cb = []() {
          launch_ui("/troubleshooting#virtualhid-license");
        };
      } else {
        tray.notification_title = "Virtual HID Broker Is Unavailable";
        tray.notification_text = "Install and start Virtual HID Broker to use virtual gamepads. Click to download.";
        tray.notification_cb = []() {
          tray_virtualhid_download_cb(nullptr);
        };
      }
      tray.notification_icon = tray.allIconPaths[4];
    }
    #endif

    if (tray_initialized_state().load()) {
      tray_update(&tray);
    }
  }

  void prepare_tray_virtualhid_license() {
    const auto result = lvh::get_license_status();
    update_tray_virtualhid_license(result.license, !result.license.licensed());
  }

  void update_tray_virtualhid_driver(
    const bool installed,
    const std::string_view version,
    const bool version_compatible,
    const std::string_view supported_versions
  ) {
    if (!config::input.controller || config::input.gamepad_driver == config::GAMEPAD_DRIVER_NONE || !installed || version_compatible) {
      return;
    }
    #ifdef _WIN32
    if (config::input.gamepad_driver.empty() || config::input.gamepad_driver == config::GAMEPAD_DRIVER_VIGEMBUS) {
      return;
    }
    #endif

    const std::scoped_lock lock(tray_state_mutex());
    clear_tray_notification();

    const auto displayed_version = version.empty() ? "unknown" : std::format("v{}", version);
    auto &notification_text = virtualhid_driver_notification_text_storage();
    notification_text = std::format(
      "Installed Virtual HID Broker {} is not supported by this version of Sunshine. Supported versions: {}. Restart Sunshine after updating. Click for instructions.",
      displayed_version,
      supported_versions
    );
    tray.notification_title = "Update Virtual HID Broker";
    tray.notification_text = notification_text.c_str();
    tray.notification_icon = tray.allIconPaths[4];
    tray.notification_cb = []() {
      launch_ui("/troubleshooting#virtualhid");
    };

    BOOST_LOG(warning) << notification_text;
    if (tray_initialized_state().load()) {
      tray_update(&tray);
    }
  }

  void prepare_tray_virtualhid_driver() {
    const auto status = confighttp::get_virtualhid_driver_status();
    update_tray_virtualhid_driver(
      status.value("installed", false),
      status.value("version", std::string {}),
      status.value("version_compatible", false),
      status.value("supported_versions", std::string {})
    );
  }
  #endif

  /**
   * @brief Get resource path.
   *
   * @param relativePath Relative path.
   * @return Absolute path to the resource file for the current platform bundle layout.
   */
  const char *GetResourcePath(const char *relativePath) {
    if (!relativePath || !*relativePath) {
      return nullptr;
    }

    if (std::filesystem::path {relativePath}.is_absolute()) {
      return relativePath;
    }

  #if defined(_WIN32) || defined(__APPLE__)
    // Simple cache ensures our string pointers live forever.
    static std::unordered_map<std::string, std::string, util::transparent_string_hash, std::equal_to<>> g_cache;
    auto search = g_cache.find(std::string_view {relativePath});
    if (search != g_cache.end()) {
      return search->second.c_str();
    }
  #endif

  #ifdef _WIN32
    std::array<wchar_t, 32768> executable {};
    const auto executable_length = GetModuleFileNameW(nullptr, executable.data(), executable.size());
    if (executable_length == 0 || executable_length >= executable.size()) {
      return relativePath;
    }

    const auto full_path =
      (std::filesystem::path {executable.data()}.parent_path() / utf_utils::from_utf8(relativePath)).lexically_normal();
    auto full = utf_utils::to_utf8(full_path.wstring());

    BOOST_LOG(debug) << "System Tray: using " << full << " for icon path";

    const auto it = g_cache.try_emplace(relativePath, std::move(full)).first;
    return it->second.c_str();
  #elif defined(__APPLE__)
    // If we're running from an .app bundle, get the internal Resources dir
    CFBundleRef bundle = CFBundleGetMainBundle();
    if (!bundle) {
      return relativePath;
    }

    CFURLRef resourcesURL = CFBundleCopyResourcesDirectoryURL(bundle);
    if (!resourcesURL) {
      return relativePath;
    }

    char resourcesPath[PATH_MAX];
    bool ok = CFURLGetFileSystemRepresentation(
      resourcesURL,
      true,
      reinterpret_cast<UInt8 *>(resourcesPath),
      sizeof(resourcesPath)
    );
    CFRelease(resourcesURL);
    if (!ok) {
      return relativePath;
    }

    std::string full;
    if (relativePath && relativePath[0] == '/') {
      full = relativePath;
    } else {
      full = std::string(resourcesPath) + "/" + relativePath;
    }

    BOOST_LOG(debug) << "System Tray: using " << full << " for icon path";

    const auto it = g_cache.try_emplace(relativePath, std::move(full)).first;
    return it->second.c_str();
  #else
    return relativePath;
  #endif
  }

  /**
   * @brief Resolve tray icons against the current executable or application bundle.
   */
  void resolve_tray_icon_paths() {
  #if defined(_WIN32) || defined(__APPLE__)
    std::optional<int> notification_icon_index;
    if (tray.notification_icon != nullptr) {
      for (int index = 0; index < tray.iconPathCount; ++index) {
        if (std::string_view {tray.notification_icon} == tray.allIconPaths[index]) {
          notification_icon_index = index;
          break;
        }
      }
    }

    for (int index = 0; index < tray.iconPathCount; ++index) {
      tray.allIconPaths[index] = GetResourcePath(tray.allIconPaths[index]);
    }
    tray.icon = tray.allIconPaths[0];
    if (notification_icon_index.has_value()) {
      tray.notification_icon = tray.allIconPaths[*notification_icon_index];
    }
  #endif
  }

  #ifdef SUNSHINE_TESTS
  const char *resource_path_for_testing(const char *relative_path) {
    return GetResourcePath(relative_path);
  }

  void resolve_tray_icon_paths_for_testing() {
    resolve_tray_icon_paths();
  }
  #endif

  /**
   * @brief Initialize the tray, optionally observing an owning thread's stop request.
   *
   * @param stop_token Stop token supplied by the managed tray worker, or an empty token for direct initialization.
   * @return Zero when initialization succeeds; otherwise, a non-zero error code.
   */
  int init_tray_with_stop_token(const std::stop_token stop_token) {
  #ifdef _WIN32
    // If we're running as SYSTEM, Explorer.exe will not have permission to open our thread handle
    // to monitor for thread termination. If Explorer fails to open our thread, our tray icon
    // will persist forever if we terminate unexpectedly. To avoid this, we will modify our thread
    // DACL to add an ACE that allows SYNCHRONIZE access to Everyone.
    {
      PACL old_dacl;
      PSECURITY_DESCRIPTOR sd;
      auto security_error = GetSecurityInfo(GetCurrentThread(), SE_KERNEL_OBJECT, DACL_SECURITY_INFORMATION, nullptr, nullptr, &old_dacl, nullptr, &sd);
      if (security_error != ERROR_SUCCESS) {
        BOOST_LOG(warning) << "GetSecurityInfo() failed: "sv << security_error;
        return 1;
      }

      auto free_sd = util::fail_guard([sd]() {
        LocalFree(sd);
      });

      SID_IDENTIFIER_AUTHORITY sid_authority = SECURITY_WORLD_SID_AUTHORITY;
      PSID world_sid;
      if (!AllocateAndInitializeSid(&sid_authority, 1, SECURITY_WORLD_RID, 0, 0, 0, 0, 0, 0, 0, &world_sid)) {
        security_error = GetLastError();
        BOOST_LOG(warning) << "AllocateAndInitializeSid() failed: "sv << security_error;
        return 1;
      }

      auto free_sid = util::fail_guard([world_sid]() {
        FreeSid(world_sid);
      });

      EXPLICIT_ACCESS ea {};
      ea.grfAccessPermissions = SYNCHRONIZE;
      ea.grfAccessMode = GRANT_ACCESS;
      ea.grfInheritance = NO_INHERITANCE;
      ea.Trustee.TrusteeForm = TRUSTEE_IS_SID;
      ea.Trustee.ptstrName = (LPSTR) world_sid;

      PACL new_dacl;
      security_error = SetEntriesInAcl(1, &ea, old_dacl, &new_dacl);
      if (security_error != ERROR_SUCCESS) {
        BOOST_LOG(warning) << "SetEntriesInAcl() failed: "sv << security_error;
        return 1;
      }

      auto free_new_dacl = util::fail_guard([new_dacl]() {
        LocalFree(new_dacl);
      });

      security_error = SetSecurityInfo(GetCurrentThread(), SE_KERNEL_OBJECT, DACL_SECURITY_INFORMATION, nullptr, nullptr, new_dacl, nullptr);
      if (security_error != ERROR_SUCCESS) {
        BOOST_LOG(warning) << "SetSecurityInfo() failed: "sv << security_error;
        return 1;
      }
    }

    // Wait for the shell to be initialized before registering the tray icon.
    // This ensures the tray icon works reliably after a logoff/logon cycle.
    while (GetShellWindow() == nullptr && !stop_token.stop_requested()) {
      Sleep(1000);
    }
    if (stop_token.stop_requested()) {
      return 1;
    }
  #endif

    resolve_tray_icon_paths();

    tray_set_log_callback(qt_log_to_boost);

    tray_set_app_info(PROJECT_NAME, PROJECT_NAME, PROJECT_FQDN);

    {
      const std::scoped_lock lock(tray_state_mutex());
      if (stop_token.stop_requested()) {
        return 1;
      }

      // The layout depends on the permission checklist and on whether the native gamepad path
      // works, so it is rebuilt here instead of trusting whatever the menu held at load time.
      rebuild_top_level_menu();

      if (tray_init(&tray) < 0) {
        BOOST_LOG(warning) << "Failed to create system tray"sv;
        return 1;
      }

      tray_initialized_state().store(true);

  #ifdef __APPLE__
      platf::handle_quit_requests();
  #endif
    }

    BOOST_LOG(info) << "System tray created"sv;
    return 0;
  }

  int init_tray() {
    return init_tray_with_stop_token({});
  }

  int process_tray_events() {
    if (!tray_initialized_state().load()) {
      BOOST_LOG(error) << "System tray is not initialized"sv;
      return 1;
    }

    // Block until an event is processed or tray_quit() is called
    return tray_loop(1);
  }

  void run_tray_until_exit(const std::shared_ptr<safe::event_t<bool>> &shutdown_event) {
    if (!tray_initialized_state().load()) {
      BOOST_LOG(info) << "System tray is unavailable; continuing without it"sv;
      shutdown_event->view();
      return;
    }

    while (process_tray_events() == 0);
    shutdown_event->raise(true);
  }

  int end_tray() {
    auto &worker = tray_worker_thread();
    worker.request_stop();

    {
      const std::scoped_lock lock(tray_state_mutex());
      if (tray_initialized_state().exchange(false)) {
        tray_exit();
      }
    }

    if (worker.joinable() && worker.get_id() != std::this_thread::get_id()) {
      worker.join();
    }
    return 0;
  }

  void update_tray_playing(std::string app_name) {
    const std::scoped_lock lock(tray_state_mutex());
    if (!tray_initialized_state().load()) {
      return;
    }

    tray.notification_title = nullptr;
    tray.notification_text = nullptr;
    tray.notification_cb = nullptr;
    tray.notification_icon = nullptr;
    tray.icon = tray.allIconPaths[2];
    tray_update(&tray);
    tray.icon = tray.allIconPaths[2];
    tray.notification_title = "Stream Started";

    // The tray keeps a pointer to the text, so it lives in static storage; set it on every call.
    static std::string msg;
    msg = std::format("Streaming started for {}", app_name);
    tray.notification_text = msg.c_str();
    tray.tooltip = msg.c_str();
    tray.notification_icon = tray.allIconPaths[2];
  #ifdef __APPLE__
    fill_virtual_display_menu(virtual_display_menu);
  #endif
    tray_update(&tray);
  }

  void notify_virtual_display_busy(
    const int active_width,
    const int active_height,
    const int active_fps,
    const int requested_width,
    const int requested_height,
    const int requested_fps
  ) {
    const std::scoped_lock lock(tray_state_mutex());
    if (!tray_initialized_state().load()) {
      return;
    }

    tray.notification_title = nullptr;
    tray.notification_text = nullptr;
    tray.notification_cb = nullptr;
    tray.notification_icon = nullptr;
    tray_update(&tray);

    static std::string msg;
    msg = std::format(
      "Keeping {}x{}@{}Hz for the active stream instead of switching to {}x{}@{}Hz.",
      active_width,
      active_height,
      active_fps,
      requested_width,
      requested_height,
      requested_fps
    );
    tray.notification_title = "Virtual Display In Use";
    tray.notification_text = msg.c_str();
    tray.notification_icon = tray.icon ? tray.icon : tray.allIconPaths[0];
    tray_update(&tray);
  }

  void notify_clipboard_failure(std::string_view reason) {
    const std::scoped_lock lock(tray_state_mutex());
    if (!tray_initialized_state().load()) {
      return;
    }

    tray.notification_title = nullptr;
    tray.notification_text = nullptr;
    tray.notification_cb = nullptr;
    tray.notification_icon = nullptr;
    tray_update(&tray);

    // The tray holds a pointer into this string, so it outlives the caller's view.
    static std::string msg;
    msg = std::string {reason};
    tray.notification_title = "Clipboard Sync";
    tray.notification_text = msg.c_str();
    tray.notification_icon = tray.icon ? tray.icon : tray.allIconPaths[0];
    tray_update(&tray);
  }

  void notify_file_received(const std::vector<std::string> &paths) {
    if (paths.empty()) {
      return;
    }

    const std::scoped_lock lock(tray_state_mutex());
    if (!tray_initialized_state().load()) {
      return;
    }

    tray.notification_title = nullptr;
    tray.notification_text = nullptr;
    tray.notification_cb = nullptr;
    tray.notification_icon = nullptr;
    tray_update(&tray);

    static std::string msg;
    static std::vector<std::string> revealed_paths;
    revealed_paths = paths;
    if (paths.size() == 1) {
      msg = paths.front();
      tray.notification_title = "File received";
    } else {
      const auto parent = std::filesystem::path {paths.front()}.parent_path();
      msg = std::format("{} items saved to {}", paths.size(), parent.string());
      tray.notification_title = "Files received";
    }
    tray.notification_text = msg.c_str();
    tray.notification_icon = tray.icon ? tray.icon : tray.allIconPaths[0];
    tray.notification_cb = []() {
      std::vector<std::string> target_paths;
      {
        const std::scoped_lock cb_lock(tray_state_mutex());
        target_paths = revealed_paths;
      }
      platf::clipboard::reveal_in_finder(target_paths);
    };
    tray_update(&tray);
  }

  void update_tray_pausing(std::string app_name) {
    const std::scoped_lock lock(tray_state_mutex());
    if (!tray_initialized_state().load()) {
      return;
    }

    tray.notification_title = nullptr;
    tray.notification_text = nullptr;
    tray.notification_cb = nullptr;
    tray.notification_icon = nullptr;
    tray.icon = tray.allIconPaths[3];
    tray_update(&tray);

    // The tray keeps a pointer to the text, so it lives in static storage; set it on every call.
    static std::string msg;
    msg = std::format("Streaming paused for {}", app_name);
    tray.icon = tray.allIconPaths[3];
    tray.notification_title = "Stream Paused";
    tray.notification_text = msg.c_str();
    tray.tooltip = msg.c_str();
    tray.notification_icon = tray.allIconPaths[3];
  #ifdef __APPLE__
    fill_virtual_display_menu(virtual_display_menu);
  #endif
    tray_update(&tray);
  }

  void update_tray_stopped(std::string app_name) {
    const std::scoped_lock lock(tray_state_mutex());
    if (!tray_initialized_state().load()) {
      return;
    }

    tray.notification_title = nullptr;
    tray.notification_text = nullptr;
    tray.notification_cb = nullptr;
    tray.notification_icon = nullptr;
    tray.icon = tray.allIconPaths[0];
    tray_update(&tray);

    // The tray keeps a pointer to the text, so it lives in static storage; set it on every call.
    static std::string msg;
    msg = std::format("Application {} successfully stopped", app_name);
    tray.icon = tray.allIconPaths[0];
    tray.notification_icon = tray.allIconPaths[0];
    tray.notification_title = "Application Stopped";
    tray.notification_text = msg.c_str();
    tray.tooltip = PROJECT_NAME " " LUMAX_VERSION;
  #ifdef __APPLE__
    fill_virtual_display_menu(virtual_display_menu);
  #endif
    tray_update(&tray);
  }

  void update_tray_require_pin() {
    const std::scoped_lock lock(tray_state_mutex());
    if (!tray_initialized_state().load()) {
      return;
    }

    tray.notification_title = nullptr;
    tray.notification_text = nullptr;
    tray.notification_cb = nullptr;
    tray.notification_icon = nullptr;
    tray.icon = tray.allIconPaths[0];
    tray_update(&tray);
    tray.icon = tray.allIconPaths[0];
    tray.notification_title = "Incoming Pairing Request";
    tray.notification_text = "Click here to complete the pairing process";
    tray.notification_icon = tray.allIconPaths[1];
    tray.tooltip = PROJECT_NAME " " LUMAX_VERSION;
    tray.notification_cb = []() {
      launch_ui("/pin");
    };
    tray_update(&tray);
  }

  // Threading functions available on all platforms
  /**
   * @brief Run the managed system tray event loop.
   *
   * @param stop_token Stop token owned by the tray worker thread.
   */
  static void tray_thread_worker(const std::stop_token stop_token) {
    platf::set_thread_name("system_tray");
    BOOST_LOG(info) << "System tray thread started"sv;

    // Initialize the tray in this thread
    if (init_tray_with_stop_token(stop_token) != 0) {
      if (!stop_token.stop_requested()) {
        BOOST_LOG(error) << "Failed to initialize tray in thread"sv;
      }
      return;
    }

    // Main tray event loop
    while (!stop_token.stop_requested() && process_tray_events() == 0) {
      // Continue until the tray requests shutdown or event processing stops.
    }

    {
      const std::scoped_lock lock(tray_state_mutex());
      tray_initialized_state().store(false);
    }

    BOOST_LOG(info) << "System tray thread ended"sv;
  }

  int init_tray_threaded() {
    try {
      auto &worker = tray_worker_thread();
      if (worker.joinable()) {
        BOOST_LOG(error) << "System tray thread is already running"sv;
        return 1;
      }
      worker = std::jthread(tray_thread_worker);

      BOOST_LOG(info) << "System tray thread initialized successfully"sv;
      return 0;
    } catch (const std::system_error &e) {
      BOOST_LOG(error) << "Failed to create tray thread: " << e.what();
      return 1;
    }
  }

  void refresh_macos_virtual_devices() {
  #ifdef __APPLE__
    dispatch_async_f(dispatch_get_main_queue(), nullptr, tray_virtual_display_republish);
  #endif
  }

}  // namespace system_tray
#endif
