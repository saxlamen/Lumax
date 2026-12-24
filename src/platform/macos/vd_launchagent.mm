/**
 * @file src/platform/macos/vd_launchagent.mm
 * @brief Persistent virtual display LaunchAgent and saved mode state management on macOS.
 */
// platform includes
#include <fcntl.h>
#import <Foundation/Foundation.h>
#include <sys/wait.h>
#include <unistd.h>

// standard includes
#include <cerrno>
#include <cstdlib>
#include <fstream>
#include <sstream>
#include <string>
#include <system_error>
#include <vector>

// local includes
#include "src/logging.h"
#include "src/platform/macos/vd_launchagent.h"

namespace platf::macos::vd_launchagent {
  namespace {
    /**
     * @brief Resolve the current user's home directory.
     * @return Home directory path, or empty if it cannot be determined.
     */
    std::filesystem::path home_dir() {
      const char *home_env = std::getenv("HOME");
      if (home_env != nullptr && home_env[0] != '\0') {
        return std::filesystem::path(home_env);
      }
      @autoreleasepool {
        NSString *ns_home = NSHomeDirectory();
        if (ns_home != nil && ns_home.length > 0) {
          return std::filesystem::path([ns_home UTF8String]);
        }
      }
      return {};
    }

    /**
     * @brief Escape special XML characters for safe embedding inside plist `<string>` elements.
     * @param input Raw unescaped string.
     * @return XML-escaped string.
     */
    std::string xml_escape(const std::string &input) {
      std::string out;
      out.reserve(input.size());
      for (const char ch : input) {
        switch (ch) {
          case '&':
            out += "&amp;";
            break;
          case '<':
            out += "&lt;";
            break;
          case '>':
            out += "&gt;";
            break;
          case '"':
            out += "&quot;";
            break;
          case '\'':
            out += "&apos;";
            break;
          default:
            out += ch;
            break;
        }
      }
      return out;
    }

    /**
     * @brief Execute `/bin/launchctl` with the given arguments and wait for completion.
     * @param args Argument list excluding `argv[0]`.
     * @param suppress_output When true, redirect stdout and stderr to `/dev/null`.
     * @return Exit status of `launchctl`, or `-1` on fork/wait failure.
     */
    int run_launchctl(const std::vector<std::string> &args, bool suppress_output) {
      static constexpr const char *k_launchctl_path = "/bin/launchctl";
      const pid_t pid = fork();
      if (pid < 0) {
        BOOST_LOG(error) << "vd_launchagent: fork() failed for launchctl: " << errno;
        return -1;
      }

      if (pid == 0) {
        if (suppress_output) {
          const int dev_null = open("/dev/null", O_WRONLY);
          if (dev_null >= 0) {
            dup2(dev_null, STDOUT_FILENO);
            dup2(dev_null, STDERR_FILENO);
            close(dev_null);
          }
        }

        std::vector<char *> argv;
        argv.reserve(args.size() + 2);
        argv.push_back(const_cast<char *>(k_launchctl_path));
        for (const auto &arg : args) {
          argv.push_back(const_cast<char *>(arg.c_str()));
        }
        argv.push_back(nullptr);
        execv(k_launchctl_path, argv.data());
        _exit(127);
      }

      int status = 0;
      while (waitpid(pid, &status, 0) < 0) {
        if (errno != EINTR) {
          return -1;
        }
      }
      if (WIFEXITED(status)) {
        return WEXITSTATUS(status);
      }
      return -1;
    }

    /**
     * @brief Write a boolean state file.
     * @param value Flag to persist.
     * @param path Target state file path.
     */
    void save_flag(bool value, const std::filesystem::path &path) {
      if (path.empty()) {
        return;
      }

      std::error_code ec;
      if (path.has_parent_path()) {
        std::filesystem::create_directories(path.parent_path(), ec);
        if (ec) {
          BOOST_LOG(error) << "vd_launchagent: failed to create state directory: " << ec.message();
          return;
        }
      }

      std::ofstream out(path, std::ios::binary | std::ios::trunc);
      if (!out.is_open()) {
        BOOST_LOG(error) << "vd_launchagent: failed to open state file for writing: " << path;
        return;
      }
      out << (value ? "1\n" : "0\n");
    }
  }  // namespace

  bool display_mode_t::valid() const noexcept {
    return width > 0 && height > 0 && fps > 0;
  }

  std::filesystem::path plist_path() {
    const auto home = home_dir();
    if (home.empty()) {
      return {};
    }
    return home / "Library" / "LaunchAgents" / "com.lumax.vd-helper.plist";
  }

  std::filesystem::path socket_path() {
    const auto home = home_dir();
    if (home.empty()) {
      return {};
    }
    return home / "Library" / "Application Support" / "Lumax" / "vd_helper.sock";
  }

  std::filesystem::path mode_state_path() {
    const auto home = home_dir();
    if (home.empty()) {
      return {};
    }
    return home / "Library" / "Application Support" / "Lumax" / "vd_mode.txt";
  }

  std::filesystem::path keep_main_state_path() {
    const auto home = home_dir();
    if (home.empty()) {
      return {};
    }
    return home / "Library" / "Application Support" / "Lumax" / "vd_keep_main.txt";
  }

  std::filesystem::path hidpi_state_path() {
    const auto home = home_dir();
    if (home.empty()) {
      return {};
    }
    return home / "Library" / "Application Support" / "Lumax" / "vd_hidpi.txt";
  }

  std::filesystem::path active_state_path() {
    const auto home = home_dir();
    if (home.empty()) {
      return {};
    }
    return home / "Library" / "Application Support" / "Lumax" / "vd_active.txt";
  }

  std::filesystem::path log_path() {
    const auto home = home_dir();
    if (home.empty()) {
      return {};
    }
    return home / "Library" / "Logs" / "Lumax" / "vd_helper.log";
  }

  std::string build_plist_xml(
    const std::string &vd_helper_path,
    const std::string &sock_path,
    const std::string &app_path,
    const std::string &log_file_path
  ) {
    std::ostringstream os;
    os << "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
       << "<!DOCTYPE plist PUBLIC \"-//Apple//DTD PLIST 1.0//EN\" "
       << "\"http://www.apple.com/DTDs/PropertyList-1.0.dtd\">\n"
       << "<plist version=\"1.0\">\n"
       << "<dict>\n"
       << "  <key>Label</key>\n"
       << "  <string>" << xml_escape(k_agent_label) << "</string>\n"
       << "  <key>ProgramArguments</key>\n"
       << "  <array>\n"
       << "    <string>" << xml_escape(vd_helper_path) << "</string>\n"
       << "    <string>--daemon</string>\n"
       << "    <string>--socket</string>\n"
       << "    <string>" << xml_escape(sock_path) << "</string>\n"
       << "    <string>--app</string>\n"
       << "    <string>" << xml_escape(app_path) << "</string>\n"
       << "  </array>\n"
       << "  <key>KeepAlive</key>\n"
       << "  <true/>\n"
       << "  <key>RunAtLoad</key>\n"
       << "  <true/>\n"
       << "  <key>LimitLoadToSessionType</key>\n"
       << "  <string>Aqua</string>\n";
    if (!log_file_path.empty()) {
      const std::string escaped_log = xml_escape(log_file_path);
      os << "  <key>StandardOutPath</key>\n"
         << "  <string>" << escaped_log << "</string>\n"
         << "  <key>StandardErrorPath</key>\n"
         << "  <string>" << escaped_log << "</string>\n";
    }
    os << "</dict>\n"
       << "</plist>\n";
    return os.str();
  }

  bool is_persistent_enabled() {
    const auto plist = plist_path();
    if (plist.empty()) {
      return false;
    }
    std::error_code ec;
    return std::filesystem::exists(plist, ec) && !ec;
  }

  bool enable_persistent(const std::string &vd_helper_path, const std::string &app_path) {
    if (vd_helper_path.empty() || app_path.empty()) {
      BOOST_LOG(error) << "vd_launchagent: vd_helper_path and app_path must not be empty";
      return false;
    }

    const auto plist = plist_path();
    const auto sock = socket_path();
    if (plist.empty() || sock.empty()) {
      BOOST_LOG(error) << "vd_launchagent: failed to resolve home directory";
      return false;
    }

    std::error_code ec;
    std::filesystem::create_directories(plist.parent_path(), ec);
    if (ec) {
      BOOST_LOG(error) << "vd_launchagent: failed to create LaunchAgents directory: " << ec.message();
      return false;
    }

    std::filesystem::create_directories(sock.parent_path(), ec);
    if (ec) {
      BOOST_LOG(warning) << "vd_launchagent: failed to create Application Support directory: " << ec.message();
    }

    const auto log_file = log_path();
    if (!log_file.empty()) {
      std::filesystem::create_directories(log_file.parent_path(), ec);
      if (ec) {
        BOOST_LOG(warning) << "vd_launchagent: failed to create Logs directory: " << ec.message();
      }
    }

    const std::string xml = build_plist_xml(vd_helper_path, sock.string(), app_path, log_file.string());
    {
      std::ofstream out(plist, std::ios::binary | std::ios::trunc);
      if (!out.is_open()) {
        BOOST_LOG(error) << "vd_launchagent: failed to open plist for writing: " << plist;
        return false;
      }
      out.write(xml.data(), static_cast<std::streamsize>(xml.size()));
      out.flush();
      if (!out.good()) {
        BOOST_LOG(error) << "vd_launchagent: failed to write plist: " << plist;
        return false;
      }
    }

    const std::string domain = "gui/" + std::to_string(getuid());
    const std::string plist_str = plist.string();

    (void) run_launchctl({"bootout", domain, plist_str}, true);

    const int rc = run_launchctl({"bootstrap", domain, plist_str}, false);
    if (rc != 0) {
      BOOST_LOG(error) << "vd_launchagent: launchctl bootstrap failed with exit code " << rc;
      return false;
    }
    return true;
  }

  bool disable_persistent() {
    const auto plist = plist_path();
    if (plist.empty()) {
      BOOST_LOG(error) << "vd_launchagent: failed to resolve home directory";
      return false;
    }

    const std::string domain = "gui/" + std::to_string(getuid());
    (void) run_launchctl({"bootout", domain, plist.string()}, true);

    std::error_code ec;
    std::filesystem::remove(plist, ec);
    if (ec) {
      BOOST_LOG(error) << "vd_launchagent: failed to remove plist " << plist << ": " << ec.message();
      return false;
    }
    return true;
  }

  void save_last_mode(int width, int height, int fps, const std::filesystem::path &path) {
    if (path.empty()) {
      return;
    }
    const display_mode_t mode {width, height, fps};
    if (!mode.valid()) {
      BOOST_LOG(warning) << "vd_launchagent: ignoring invalid display mode " << width << "x" << height << "@" << fps;
      return;
    }

    std::error_code ec;
    if (path.has_parent_path()) {
      std::filesystem::create_directories(path.parent_path(), ec);
      if (ec) {
        BOOST_LOG(error) << "vd_launchagent: failed to create state directory: " << ec.message();
        return;
      }
    }

    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    if (!out.is_open()) {
      BOOST_LOG(error) << "vd_launchagent: failed to open mode state file for writing: " << path;
      return;
    }
    out << width << ' ' << height << ' ' << fps << '\n';
  }

  display_mode_t load_last_mode(const std::filesystem::path &path) {
    if (path.empty()) {
      return {};
    }

    std::ifstream in(path);
    if (!in.is_open()) {
      return {};
    }

    int width = 0;
    int height = 0;
    int fps = 0;
    if (!(in >> width >> height >> fps)) {
      return {};
    }

    std::string trailing;
    if (in >> trailing) {
      return {};
    }

    const display_mode_t mode {width, height, fps};
    if (!mode.valid()) {
      return {};
    }
    return mode;
  }

  void save_keep_main(bool keep_main, const std::filesystem::path &path) {
    save_flag(keep_main, path);
  }

  void save_hidpi(bool hidpi, const std::filesystem::path &path) {
    save_flag(hidpi, path);
  }

  bool load_keep_main(const std::filesystem::path &path) {
    if (path.empty()) {
      return false;
    }

    std::ifstream in(path);
    if (!in.is_open()) {
      return false;
    }

    std::string value;
    if (!(in >> value)) {
      return false;
    }

    std::string trailing;
    if (in >> trailing) {
      return false;
    }

    if (value == "1" || value == "true") {
      return true;
    }
    return false;
  }

  bool load_active_state(const std::filesystem::path &path) {
    if (path.empty()) {
      return true;
    }

    std::ifstream in(path);
    if (!in.is_open()) {
      return true;
    }

    std::string value;
    if (!(in >> value)) {
      return true;
    }

    if (value == "0" || value == "false") {
      return false;
    }
    return true;
  }
}  // namespace platf::macos::vd_launchagent
