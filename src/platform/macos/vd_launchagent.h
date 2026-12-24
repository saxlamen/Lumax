/**
 * @file src/platform/macos/vd_launchagent.h
 * @brief Persistent virtual display LaunchAgent and saved mode state management on macOS.
 */
#pragma once

// standard includes
#include <filesystem>
#include <string>

namespace platf::macos::vd_launchagent {
  /**
   * @brief LaunchAgent label for the persistent virtual display helper daemon.
   */
  inline constexpr const char *k_agent_label = "com.lumax.vd-helper";

  /**
   * @brief Saved virtual display resolution and refresh rate.
   */
  struct display_mode_t {
    int width = 0;  ///< Display width in pixels.
    int height = 0;  ///< Display height in pixels.
    int fps = 0;  ///< Refresh rate in Hz.

    /**
     * @brief Check whether all display mode fields are positive.
     * @return True when width, height, and fps are all greater than zero.
     */
    bool valid() const noexcept;
  };

  /**
   * @brief Return the path to the LaunchAgent plist file.
   * @return Path to `~/Library/LaunchAgents/com.lumax.vd-helper.plist`, or empty if home is unavailable.
   */
  std::filesystem::path plist_path();

  /**
   * @brief Return the path to the virtual display daemon UNIX domain socket.
   * @return Path to `~/Library/Application Support/Lumax/vd_helper.sock`, or empty if home is unavailable.
   */
  std::filesystem::path socket_path();

  /**
   * @brief Return the path to the persisted virtual display mode state file.
   * @return Path to `~/Library/Application Support/Lumax/vd_mode.txt`, or empty if home is unavailable.
   */
  std::filesystem::path mode_state_path();

  /**
   * @brief Return the path to the persisted keep-as-main-display state file.
   * @return Path to `~/Library/Application Support/Lumax/vd_keep_main.txt`, or empty if home is unavailable.
   */
  std::filesystem::path keep_main_state_path();

  /**
   * @brief Return the path to the persisted virtual display scale state file.
   * @return Path to `~/Library/Application Support/Lumax/vd_hidpi.txt`, or empty if home is unavailable.
   */
  std::filesystem::path hidpi_state_path();

  /**
   * @brief Return the path to the persisted virtual display active state file.
   * @return Path to `~/Library/Application Support/Lumax/vd_active.txt`, or empty if home is unavailable.
   */
  std::filesystem::path active_state_path();

  /**
   * @brief Return the path to the virtual display daemon log file.
   * @return Path to `~/Library/Logs/Lumax/vd_helper.log`, or empty if home is unavailable.
   */
  std::filesystem::path log_path();

  /**
   * @brief Build the LaunchAgent property list XML for the persistent virtual display daemon.
   * @param vd_helper_path Path to the `vd_helper` executable.
   * @param sock_path Path to the UNIX domain socket the daemon listens on.
   * @param app_path Path to the parent Lumax application bundle or executable.
   * @param log_file_path Optional log file path for StandardOutPath/StandardErrorPath.
   * @return Formatted XML property list string with XML-escaped paths.
   */
  std::string build_plist_xml(
    const std::string &vd_helper_path,
    const std::string &sock_path,
    const std::string &app_path,
    const std::string &log_file_path = {}
  );

  /**
   * @brief Check whether the persistent virtual display LaunchAgent plist is installed.
   * @return True if `plist_path()` exists.
   */
  bool is_persistent_enabled();

  /**
   * @brief Install and bootstrap the persistent virtual display LaunchAgent.
   * @param vd_helper_path Path to the `vd_helper` executable.
   * @param app_path Path to the parent Lumax application bundle or executable.
   * @return True if the plist was written and `launchctl bootstrap` succeeded.
   */
  bool enable_persistent(const std::string &vd_helper_path, const std::string &app_path);

  /**
   * @brief Bootout and remove the persistent virtual display LaunchAgent.
   * @return True if the plist was removed (or already absent).
   */
  bool disable_persistent();

  /**
   * @brief Persist the last used virtual display mode to disk.
   * @param width Display width in pixels.
   * @param height Display height in pixels.
   * @param fps Refresh rate in Hz.
   * @param path Target state file path.
   */
  void save_last_mode(int width, int height, int fps, const std::filesystem::path &path = mode_state_path());

  /**
   * @brief Load the last persisted virtual display mode from disk.
   * @param path Source state file path.
   * @return Loaded display mode, or a default-initialized invalid mode on missing/invalid data.
   */
  display_mode_t load_last_mode(const std::filesystem::path &path = mode_state_path());

  /**
   * @brief Persist whether the persistent virtual display should remain the main display.
   * @param keep_main True to keep the virtual display as main outside active streams.
   * @param path Target state file path.
   */
  void save_keep_main(bool keep_main, const std::filesystem::path &path = keep_main_state_path());

  /**
   * @brief Persist whether virtual displays run at 2x scale.
   * @param hidpi True to create virtual displays at 2x scale.
   * @param path Target state file path.
   */
  void save_hidpi(bool hidpi, const std::filesystem::path &path = hidpi_state_path());

  /**
   * @brief Load whether the persistent virtual display should remain the main display.
   * @param path Source state file path.
   * @return Persisted flag, or false when the file is missing or invalid.
   */
  bool load_keep_main(const std::filesystem::path &path = keep_main_state_path());

  /**
   * @brief Load whether the persistent virtual display should be active after daemon/app restart.
   * @param path Source state file path.
   * @return True unless the state file explicitly records an inactive ("0") state.
   */
  bool load_active_state(const std::filesystem::path &path = active_state_path());
}  // namespace platf::macos::vd_launchagent
