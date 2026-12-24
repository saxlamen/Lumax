/**
 * @file tests/unit/platform/macos/test_vd_launchagent.cpp
 * @brief Tests for macOS virtual display LaunchAgent plist generation and mode state persistence.
 */

#ifdef __APPLE__
  // test includes
  #include "../../../tests_common.h"

  // standard includes
  #include <cstdlib>
  #include <filesystem>
  #include <fstream>
  #include <string>
  #include <system_error>

  // local includes
  #include "src/platform/macos/vd_launchagent.h"

namespace {
  namespace vd_la = platf::macos::vd_launchagent;

  /**
   * @brief RAII temporary directory for isolated file-based unit tests.
   */
  struct TempDir {
    std::filesystem::path path;  ///< Root path of the temporary directory.

    /**
     * @brief Create a unique temporary directory under the system temp path.
     */
    TempDir() {
      std::error_code ec;
      const auto base = std::filesystem::temp_directory_path(ec);
      path = base / ("lumax_vd_launchagent_test_" + std::to_string(std::rand()));
      std::filesystem::create_directories(path, ec);
    }

    /**
     * @brief Remove the temporary directory and all contents on destruction.
     */
    ~TempDir() {
      std::error_code ec;
      std::filesystem::remove_all(path, ec);
    }
  };
}  // namespace

TEST(VdLaunchAgentTest, PathsAreNonEmptyWithExpectedFilenames) {
  const auto plist = vd_la::plist_path();
  const auto sock = vd_la::socket_path();
  const auto state = vd_la::mode_state_path();
  const auto keep_main = vd_la::keep_main_state_path();
  const auto hidpi = vd_la::hidpi_state_path();
  const auto active_state = vd_la::active_state_path();
  const auto log = vd_la::log_path();

  EXPECT_FALSE(plist.empty());
  EXPECT_EQ(plist.filename(), "com.lumax.vd-helper.plist");
  EXPECT_EQ(plist.parent_path().filename(), "LaunchAgents");

  EXPECT_FALSE(sock.empty());
  EXPECT_EQ(sock.filename(), "vd_helper.sock");
  EXPECT_EQ(sock.parent_path().filename(), "Lumax");

  EXPECT_FALSE(state.empty());
  EXPECT_EQ(state.filename(), "vd_mode.txt");
  EXPECT_EQ(state.parent_path().filename(), "Lumax");

  EXPECT_FALSE(keep_main.empty());
  EXPECT_EQ(keep_main.filename(), "vd_keep_main.txt");
  EXPECT_EQ(keep_main.parent_path().filename(), "Lumax");

  EXPECT_FALSE(hidpi.empty());
  EXPECT_EQ(hidpi.filename(), "vd_hidpi.txt");
  EXPECT_EQ(hidpi.parent_path().filename(), "Lumax");

  EXPECT_FALSE(active_state.empty());
  EXPECT_EQ(active_state.filename(), "vd_active.txt");
  EXPECT_EQ(active_state.parent_path().filename(), "Lumax");

  EXPECT_FALSE(log.empty());
  EXPECT_EQ(log.filename(), "vd_helper.log");
  EXPECT_EQ(log.parent_path().filename(), "Lumax");
  EXPECT_EQ(log.parent_path().parent_path().filename(), "Logs");
}

TEST(VdLaunchAgentTest, BuildPlistXmlContainsRequiredKeysAndArguments) {
  const std::string xml = vd_la::build_plist_xml(
    "/Applications/Lumax.app/Contents/Helpers/vd_helper",
    "/Users/test/Library/Application Support/Lumax/vd_helper.sock",
    "/Applications/Lumax.app"
  );

  EXPECT_NE(xml.find("<key>Label</key>"), std::string::npos);
  EXPECT_NE(xml.find("<string>com.lumax.vd-helper</string>"), std::string::npos);

  EXPECT_NE(xml.find("<key>ProgramArguments</key>"), std::string::npos);
  EXPECT_NE(xml.find("<string>/Applications/Lumax.app/Contents/Helpers/vd_helper</string>"), std::string::npos);
  EXPECT_NE(xml.find("<string>--daemon</string>"), std::string::npos);
  EXPECT_NE(xml.find("<string>--socket</string>"), std::string::npos);
  EXPECT_NE(xml.find("<string>/Users/test/Library/Application Support/Lumax/vd_helper.sock</string>"), std::string::npos);
  EXPECT_NE(xml.find("<string>--app</string>"), std::string::npos);
  EXPECT_NE(xml.find("<string>/Applications/Lumax.app</string>"), std::string::npos);

  EXPECT_NE(xml.find("<key>KeepAlive</key>\n  <true/>"), std::string::npos);
  EXPECT_NE(xml.find("<key>RunAtLoad</key>\n  <true/>"), std::string::npos);
  EXPECT_NE(xml.find("<key>LimitLoadToSessionType</key>\n  <string>Aqua</string>"), std::string::npos);
  EXPECT_EQ(xml.find("<key>StandardOutPath</key>"), std::string::npos);
  EXPECT_EQ(xml.find("<key>StandardErrorPath</key>"), std::string::npos);
}

TEST(VdLaunchAgentTest, BuildPlistXmlIncludesEscapedLogPathsWhenProvided) {
  const std::string xml = vd_la::build_plist_xml(
    "/Applications/Lumax.app/Contents/MacOS/vd_helper",
    "/Users/test/Library/Application Support/Lumax/vd_helper.sock",
    "/Applications/Lumax.app",
    "/Users/test/Library/Logs/Lumax/vd&helper<1>.log"
  );

  EXPECT_NE(xml.find("<key>StandardOutPath</key>\n  <string>/Users/test/Library/Logs/Lumax/vd&amp;helper&lt;1&gt;.log</string>"), std::string::npos);
  EXPECT_NE(xml.find("<key>StandardErrorPath</key>\n  <string>/Users/test/Library/Logs/Lumax/vd&amp;helper&lt;1&gt;.log</string>"), std::string::npos);
}

TEST(VdLaunchAgentTest, BuildPlistXmlEscapesSpecialXmlCharacters) {
  const std::string xml = vd_la::build_plist_xml(
    "/tmp/a&b<c>/vd_helper",
    "/tmp/sock>1/vd_helper.sock",
    "/tmp/App&Co<Test>.app"
  );

  EXPECT_NE(xml.find("/tmp/a&amp;b&lt;c&gt;/vd_helper"), std::string::npos);
  EXPECT_NE(xml.find("/tmp/sock&gt;1/vd_helper.sock"), std::string::npos);
  EXPECT_NE(xml.find("/tmp/App&amp;Co&lt;Test&gt;.app"), std::string::npos);
  EXPECT_EQ(xml.find("a&b<c>"), std::string::npos);
}

TEST(VdLaunchAgentTest, DisplayModeValidRequiresAllPositiveFields) {
  EXPECT_FALSE((vd_la::display_mode_t {0, 0, 0}).valid());
  EXPECT_FALSE((vd_la::display_mode_t {1920, 1080, 0}).valid());
  EXPECT_FALSE((vd_la::display_mode_t {1920, 0, 60}).valid());
  EXPECT_FALSE((vd_la::display_mode_t {0, 1080, 60}).valid());
  EXPECT_FALSE((vd_la::display_mode_t {-1920, 1080, 60}).valid());
  EXPECT_TRUE((vd_la::display_mode_t {1920, 1080, 60}).valid());
}

TEST(VdLaunchAgentTest, SaveAndLoadLastModeRoundtrip) {
  TempDir tmp;
  const auto state_file = tmp.path / "nested" / "vd_mode.txt";

  vd_la::save_last_mode(2560, 1440, 120, state_file);
  const auto loaded = vd_la::load_last_mode(state_file);

  EXPECT_TRUE(loaded.valid());
  EXPECT_EQ(loaded.width, 2560);
  EXPECT_EQ(loaded.height, 1440);
  EXPECT_EQ(loaded.fps, 120);
}

TEST(VdLaunchAgentTest, LoadLastModeHandlesMissingAndInvalidFiles) {
  TempDir tmp;

  // Missing file
  const auto missing = vd_la::load_last_mode(tmp.path / "does_not_exist.txt");
  EXPECT_FALSE(missing.valid());

  // Empty file
  const auto empty_file = tmp.path / "empty.txt";
  {
    std::ofstream out(empty_file);
  }
  EXPECT_FALSE(vd_la::load_last_mode(empty_file).valid());

  // Non-numeric contents
  const auto bad_text = tmp.path / "bad_text.txt";
  {
    std::ofstream out(bad_text);
    out << "not a mode\n";
  }
  EXPECT_FALSE(vd_la::load_last_mode(bad_text).valid());

  // Partial values
  const auto partial = tmp.path / "partial.txt";
  {
    std::ofstream out(partial);
    out << "1920 1080\n";
  }
  EXPECT_FALSE(vd_la::load_last_mode(partial).valid());

  // Trailing garbage
  const auto trailing = tmp.path / "trailing.txt";
  {
    std::ofstream out(trailing);
    out << "1920 1080 60 extra\n";
  }
  EXPECT_FALSE(vd_la::load_last_mode(trailing).valid());

  // Zero/negative dimensions
  const auto non_positive = tmp.path / "non_positive.txt";
  {
    std::ofstream out(non_positive);
    out << "1920 0 60\n";
  }
  EXPECT_FALSE(vd_la::load_last_mode(non_positive).valid());
}

TEST(VdLaunchAgentTest, SaveAndLoadKeepMainRoundtrip) {
  TempDir tmp;
  const auto state_file = tmp.path / "nested" / "vd_keep_main.txt";

  vd_la::save_keep_main(true, state_file);
  EXPECT_TRUE(vd_la::load_keep_main(state_file));

  vd_la::save_keep_main(false, state_file);
  EXPECT_FALSE(vd_la::load_keep_main(state_file));
}

TEST(VdLaunchAgentTest, SaveHidpiWritesFlag) {
  TempDir tmp;
  const auto state_file = tmp.path / "nested" / "vd_hidpi.txt";
  std::string value;

  vd_la::save_hidpi(true, state_file);
  std::ifstream(state_file) >> value;
  EXPECT_EQ(value, "1");

  vd_la::save_hidpi(false, state_file);
  std::ifstream(state_file) >> value;
  EXPECT_EQ(value, "0");
}

TEST(VdLaunchAgentTest, LoadKeepMainHandlesMissingAndInvalidFiles) {
  TempDir tmp;

  EXPECT_FALSE(vd_la::load_keep_main({}));
  EXPECT_FALSE(vd_la::load_keep_main(tmp.path / "does_not_exist.txt"));

  const auto empty_file = tmp.path / "empty.txt";
  {
    std::ofstream out(empty_file);
  }
  EXPECT_FALSE(vd_la::load_keep_main(empty_file));

  const auto bad_text = tmp.path / "bad_text.txt";
  {
    std::ofstream out(bad_text);
    out << "maybe\n";
  }
  EXPECT_FALSE(vd_la::load_keep_main(bad_text));

  const auto trailing = tmp.path / "trailing.txt";
  {
    std::ofstream out(trailing);
    out << "1 extra\n";
  }
  EXPECT_FALSE(vd_la::load_keep_main(trailing));
}

TEST(VdLaunchAgentTest, LoadActiveStateDefaultsTrueAndRespectsExplicitZero) {
  TempDir tmp;
  const auto active_file = tmp.path / "vd_active.txt";

  EXPECT_TRUE(vd_la::load_active_state(active_file));

  {
    std::ofstream out(active_file, std::ios::binary | std::ios::trunc);
    out << "0\n";
  }
  EXPECT_FALSE(vd_la::load_active_state(active_file));

  {
    std::ofstream out(active_file, std::ios::binary | std::ios::trunc);
    out << "1\n";
  }
  EXPECT_TRUE(vd_la::load_active_state(active_file));
}

#endif  // __APPLE__
