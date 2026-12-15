/**
 * @file src/confighttp.h
 * @brief Declarations for the Web UI Config HTTP server.
 */
#pragma once

// standard includes
#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

// lib includes
#include <libvirtualhid/license.hpp>
#include <nlohmann/json.hpp>
#include <Simple-Web-Server/server_https.hpp>

// local includes
#include "pipeline_perf.h"
#include "stream.h"
#include "thread_safe.h"

#if defined(SUNSHINE_TESTS) && defined(__APPLE__)
  #include "platform/macos/virtual_display.h"
  #include "platform/macos/virtual_mic.h"
#endif

/**
 * @def WEB_DIR
 * @brief Macro for WEB DIR.
 */
#define WEB_DIR SUNSHINE_ASSETS_DIR "/web/"

namespace confighttp {
  constexpr auto PORT_HTTPS = 1;  ///< GameStream port offset for port https.

  // Type aliases for HTTPS server components
  using https_server_t = SimpleWeb::Server<SimpleWeb::HTTPS>;
  using resp_https_t = std::shared_ptr<typename SimpleWeb::ServerBase<SimpleWeb::HTTPS>::Response>;
  using req_https_t = std::shared_ptr<typename SimpleWeb::ServerBase<SimpleWeb::HTTPS>::Request>;

  // Main server start function
  void start();

  void print_req(const req_https_t &request);
  void send_response(const resp_https_t &response, const nlohmann::json &output_tree);
  void send_unauthorized(const resp_https_t &response, const req_https_t &request);
  void send_redirect(const resp_https_t &response, const req_https_t &request, const char *path);
  bool authenticate(const resp_https_t &response, const req_https_t &request);
  void not_found(const resp_https_t &response, const std::string &error_message = "Not Found");
  void bad_request(const resp_https_t &response, const std::string &error_message = "Bad Request");
  /**
   * @brief Check content type.
   *
   * @param response HTTP response object to populate.
   * @param request HTTP request data from the client.
   * @param contentType Expected HTTP content type.
   * @return True when the request passes validation and processing may continue.
   */
  bool check_content_type(const resp_https_t &response, const req_https_t &request, const std::string_view &contentType);
  std::string generate_csrf_token(const std::string &client_id);
  /**
   * @brief Validate CSRF token.
   *
   * @param response HTTP response object to populate.
   * @param request HTTP request data from the client.
   * @param client_id Client identifier used to look up the CSRF token.
   * @return True when the request passes validation and processing may continue.
   */
  bool validate_csrf_token(const resp_https_t &response, const req_https_t &request, const std::string &client_id);
  std::string get_client_id(const req_https_t &request);
  /**
   * @brief Validate an application index and report an invalid index through the response.
   *
   * @param response HTTP response object to populate.
   * @param index Zero-based index of the item being addressed.
   * @return True when the index identifies an existing application.
   */
  bool check_app_index(const resp_https_t &response, int index);
  /**
   * @brief Serve the Web UI single-page application entry document.
   *
   * @param response HTTP response object to populate.
   * @param request HTTP request data from the client.
   * @param require_auth Whether HTTP authentication is required.
   * @param redirect_if_username Whether configured users should be redirected to the authenticated home route.
   */
  void getPage(const resp_https_t &response, const req_https_t &request, bool require_auth = true, bool redirect_if_username = false);
  /**
   * @brief Serve the SPA entry for browser routes and preserve 404 responses for server-owned route prefixes.
   *
   * @param response HTTP response object to populate.
   * @param request HTTP request data from the client.
   */
  void getFallbackPage(const resp_https_t &response, const req_https_t &request);
  void getAsset(const resp_https_t &response, const req_https_t &request);
  void browseDirectory(const resp_https_t &response, const req_https_t &request);
  void getLocale(const resp_https_t &response, const req_https_t &request);
  void getCSRFToken(const resp_https_t &response, const req_https_t &request);

  /**
   * @brief List authenticated pairing requests awaiting operator approval.
   *
   * @param response HTTP response object to populate.
   * @param request HTTP request data from the client.
   */
  void getPendingPairings(const resp_https_t &response, const req_https_t &request);

  /**
   * @brief Cancel an explicitly selected pairing request.
   *
   * @param response HTTP response object to populate.
   * @param request HTTP request data from the client.
   */
  void cancelPairing(const resp_https_t &response, const req_https_t &request);

  /**
   * @brief Apply a PIN to an explicitly selected pairing request.
   *
   * @param response HTTP response object to populate.
   * @param request HTTP request data from the client.
   */
  void savePin(const resp_https_t &response, const req_https_t &request);

  /**
   * @brief Check whether a detected driver version identifies a development build.
   *
   * Numeric versions beginning with `0.0` and containing at least three
   * components are development builds.
   *
   * @param version Detected driver version.
   * @return True when the version identifies a development build.
   */
  bool is_driver_version_development(std::string_view version);

  /**
   * @brief Check whether a detected driver version satisfies a minimum version.
   *
   * Empty minimum versions accept any detected version. Non-empty minimum versions
   * require a fully numeric dotted version string. Development versions beginning
   * with `0.0` are always accepted.
   *
   * @param version Detected driver version.
   * @param minimum_version Minimum supported driver version, or empty for any version.
   * @return True when the driver version is supported.
   */
  bool is_driver_version_supported(std::string_view version, std::string_view minimum_version);

  /**
   * @brief Build a standard driver status response.
   *
   * @param installed Whether the driver was detected.
   * @param version Detected driver version.
   * @param minimum_version Minimum supported driver version, or empty for any version.
   * @return Driver status JSON object.
   */
  nlohmann::json build_driver_status(bool installed, const std::string &version, std::string_view minimum_version);

  /**
   * @brief Convert a libvirtualhid license result into a Web UI response.
   *
   * @param result License operation result.
   * @return License status JSON object without the submitted license key.
   */
  nlohmann::json build_virtualhid_license_status(const lvh::LicenseResult &result);

  /**
   * @brief Build Virtual HID Broker version and installation status.
   *
   * @return Virtual HID Broker status JSON.
   */
  nlohmann::json get_virtualhid_driver_status();

  /**
   * @brief Build ViGEmBus fallback driver version and installation status.
   *
   * @return ViGEmBus fallback driver status JSON.
   */
  nlohmann::json get_vigembus_driver_status();

  void getVirtualInputStatus(const resp_https_t &response, const req_https_t &request);

  /**
   * @brief Return the host's permission statuses to the Web UI.
   *
   * @param response HTTPS response receiving the status JSON.
   * @param request Authenticated HTTPS request.
   */
  void getPermissions(const resp_https_t &response, const req_https_t &request);

  /**
   * @brief Initiate a native permission request from the Web UI.
   *
   * @param response HTTPS response receiving the request result.
   * @param request Authenticated, CSRF protected request.
   */
  void requestPermission(const resp_https_t &response, const req_https_t &request);

  /**
   * @brief Report the streams the host is running right now.
   *
   * @param response HTTPS response receiving the session snapshot.
   * @param request Authenticated HTTPS request.
   */
  void getSessions(const resp_https_t &response, const req_https_t &request);

  /**
   * @brief Build the reported stream state from session snapshots.
   *
   * The application and the pipeline timings are host-wide state rather than per-session state,
   * so each is reported once beside the sessions instead of repeated on every entry.
   *
   * @param snapshots One snapshot per session the host holds.
   * @param app_name Name of the most recently launched application.
   * @param app_running Whether that application is running now.
   * @param pipeline_stats Min, max, and average of every pipeline stage.
   * @return Reported stream state as JSON.
   */
  nlohmann::json build_sessions_response(const std::vector<stream::session_snapshot_t> &snapshots, std::string_view app_name, bool app_running, const video::pipeline_stats_t &pipeline_stats);

  /**
   * @brief Build the reported per-stage timings of the frame pipeline.
   *
   * The timings are host-wide: every stream records into one aggregate that no stream resets, so
   * the reported minimum and maximum are the extremes the host has seen and the sample count says
   * how many frames the average covers. A stage nothing has been measured for reports a zero
   * average with no samples.
   *
   * @param pipeline_stats Min, max, and average of every pipeline stage.
   * @return Reported pipeline timings as JSON, keyed by stage name.
   */
  nlohmann::json build_pipeline_response(const video::pipeline_stats_t &pipeline_stats);

  void getVirtualInputLicense(const resp_https_t &response, const req_https_t &request);

  void updateVirtualInputLicense(const resp_https_t &response, const req_https_t &request);

  void resetPortalToken(const resp_https_t &response, const req_https_t &request);

  /**
   * @brief Save an application with optional fields normalized before persistence.
   */
  void saveApp(const resp_https_t &response, const req_https_t &request);

  /**
   * @brief Report macOS virtual display and virtual microphone status.
   *
   * @param response HTTP response object to populate.
   * @param request HTTP request data from the client.
   */
  void getMacosVirtualDevices(const resp_https_t &response, const req_https_t &request);

  /**
   * @brief Update macOS virtual display persistence, main-display preference, or disconnect state.
   *
   * @param response HTTP response object to populate.
   * @param request HTTP request data from the client.
   */
  void updateMacosVirtualDisplay(const resp_https_t &response, const req_https_t &request);

  /**
   * @brief Install or uninstall the macOS virtual microphone CoreAudio driver.
   *
   * @param response HTTP response object to populate.
   * @param request HTTP request data from the client.
   */
  void updateMacosVirtualMic(const resp_https_t &response, const req_https_t &request);

#ifdef SUNSHINE_TESTS
  /**
   * @brief Replace native permission statuses for deterministic HTTP tests.
   *
   * @param permissions JSON array returned by the status endpoint.
   */
  void set_permission_statuses_for_testing(nlohmann::json permissions);

  /**
   * @brief Restore native permission status queries after HTTP tests.
   */
  void reset_permission_statuses_for_testing();

  /** @brief Save configuration through the production HTTP handler. */
  void saveConfig(const resp_https_t &response, const req_https_t &request);

  using virtual_input_license_status_provider_t = std::function<lvh::LicenseResult()>;  ///< Test provider for current libvirtualhid license status.
  using portal_token_path_provider_t = std::function<std::filesystem::path()>;  ///< Test provider for the XDG Portal token path.

  /**
   * @brief Replace the virtual-input license status provider for unit tests.
   *
   * @param status_provider Provider returning the license status for the response.
   */
  void set_virtual_input_license_status_provider_for_testing(virtual_input_license_status_provider_t status_provider);

  /**
   * @brief Restore the production virtual-input license status provider after a unit test.
   */
  void reset_virtual_input_license_status_provider_for_testing();

  /**
   * @brief Replace the XDG Portal token path provider for unit tests.
   *
   * @param path_provider Provider returning the token path used by the reset endpoint.
   */
  void set_portal_token_path_provider_for_testing(portal_token_path_provider_t path_provider);

  /**
   * @brief Restore the production XDG Portal token path provider after a unit test.
   */
  void reset_portal_token_path_provider_for_testing();

  /**
   * @brief Exercise request-local sensitive string clearing for unit tests.
   *
   * @param value Mutable sensitive string to overwrite and clear.
   */
  void clear_sensitive_string_for_testing(std::string &value);

  #ifdef __APPLE__
  /**
   * @brief Test callbacks for macOS virtual display and microphone HTTP endpoints.
   */
  struct macos_virtual_devices_ops_t {
    std::function<virtual_display_status_t()> get_display_status;  ///< Query display status.
    std::function<bool(bool)> set_persistent;  ///< Toggle Keep Always On.
    std::function<bool(bool)> set_keep_main;  ///< Toggle Keep as Main Display.
    std::function<void()> disconnect_display;  ///< Disconnect active display.
    std::function<platf::macos::driver_state_e()> get_mic_state;  ///< Query LumaxMic driver state.
    std::function<bool()> install_mic;  ///< Install or update LumaxMic driver.
    std::function<bool()> uninstall_mic;  ///< Uninstall LumaxMic driver.
  };

  /**
   * @brief Replace macOS virtual device handlers for unit tests.
   *
   * @param ops Replacement callbacks; unset callbacks fall back to production implementations.
   */
  void set_macos_virtual_devices_ops_for_testing(macos_virtual_devices_ops_t ops);

  /**
   * @brief Restore production macOS virtual device handlers after unit tests.
   */
  void reset_macos_virtual_devices_ops_for_testing();
  #endif
#endif

  // Browse helper functions (also exposed for unit testing)
  /**
   * @brief Checks whether a directory entry qualifies as an executable file.
   * @param entry The directory entry to check.
   * @param status The cached file status for the entry.
   * @return True if the file should be included in an executable-type listing.
   */
  bool is_browsable_executable(const std::filesystem::directory_entry &entry, const std::filesystem::file_status &status);

  /**
   * @brief Lists, filters, and sorts the entries of a directory for the browse API.
   * @param dir_path The directory to list.
   * @param type_str Filter type: "directory", "executable", "file", or "any".
   * @return Sorted JSON array of entry objects with name/type/path fields.
   */
  nlohmann::json build_browse_entries(const std::filesystem::path &dir_path, const std::string &type_str);

#ifdef _WIN32
  /**
   * @brief Builds a JSON array of available Windows drive letters.
   * @return JSON array of drive-letter entries.
   */
  nlohmann::json get_windows_drives();
#endif
}  // namespace confighttp

// mime types map
/**
 * @brief File-extension to MIME-type mapping used when serving the Web UI.
 */
const std::map<std::string, std::string, std::less<>> mime_types = {
  {"css", "text/css"},
  {"gif", "image/gif"},
  {"htm", "text/html"},
  {"html", "text/html"},
  {"ico", "image/x-icon"},
  {"jpeg", "image/jpeg"},
  {"jpg", "image/jpeg"},
  {"js", "application/javascript"},
  {"json", "application/json"},
  {"png", "image/png"},
  {"svg", "image/svg+xml"},
  {"ttf", "font/ttf"},
  {"txt", "text/plain"},
  {"woff2", "font/woff2"},
  {"xml", "text/xml"},
};
