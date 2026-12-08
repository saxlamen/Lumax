/**
 * @file tests/unit/platform/macos/test_config_migration.cpp
 * @brief Tests for migrating configuration written before the rename to Lumax.
 */

#ifdef __APPLE__
  // test includes
  #include "../../../tests_common.h"

  // standard includes
  #include <cstdlib>
  #include <filesystem>
  #include <fstream>
  #include <string>

  // local includes
  #include "src/platform/macos/misc.h"

  namespace {
    /**
     * @brief Owns a private scratch directory for the duration of one test.
     *
     * The migration takes both directories as arguments rather than reading them from the
     * environment, so a test can point it at a scratch tree and assert on what lands there
     * without touching the real home directory.
     */
    class ConfigMigrationTest: public BaseTest {
    protected:
      /**
       * @brief Create a unique scratch directory holding an empty legacy tree.
       */
      void SetUp() override {
        BaseTest::SetUp();
        if (HasFatalFailure() || IsSkipped()) {
          return;
        }

        auto pattern = (std::filesystem::temp_directory_path() / "lumax-migration-XXXXXX").string();
        const char *made = mkdtemp(pattern.data());
        ASSERT_NE(made, nullptr);

        root_ = made;
        legacy_ = root_ / "sunshine";
        current_ = root_ / "lumax";
        ASSERT_TRUE(std::filesystem::create_directories(legacy_));
      }

      /**
       * @brief Remove only the scratch directory this fixture created.
       */
      void TearDown() override {
        if (!root_.empty()) {
          std::error_code ec;
          std::filesystem::remove_all(root_, ec);
        }
        BaseTest::TearDown();
      }

      std::filesystem::path root_;    ///< Scratch directory owned by this fixture.
      std::filesystem::path legacy_;  ///< Directory shaped like the pre-rename install.
      std::filesystem::path current_; ///< Directory this build reads and writes.
    };

    /**
     * @brief Write a file, creating the directories above it.
     * @param path File to write.
     * @param contents Text to write.
     */
    void write_file(const std::filesystem::path &path, const std::string &contents) {
      std::filesystem::create_directories(path.parent_path());
      std::ofstream file(path);
      file << contents;
    }

    /**
     * @brief Read a file written by write_file.
     * @param path File to read.
     * @return Its contents, or an empty string when it cannot be read.
     */
    std::string read_file(const std::filesystem::path &path) {
      std::ifstream file(path);
      return std::string {std::istreambuf_iterator<char> {file}, std::istreambuf_iterator<char> {}};
    }
  }  // namespace

  /**
   * @brief The legacy directory sits beside the current one and differs only in its name.
   *
   * Both come from the same home directory lookup, so a machine whose home is unusual moves as one
   * piece. Asserting the relationship rather than a literal path keeps the test true wherever it
   * runs, while still pinning the one thing that matters: that the old name is sunshine.
   */
  TEST(LegacyAppdataTest, SitsBesideTheCurrentDirectory) {
    const auto current = platf::appdata();
    const auto legacy = platf::legacy_appdata();

    EXPECT_EQ(legacy.parent_path(), current.parent_path());
    EXPECT_EQ(current.filename(), "lumax");
    EXPECT_EQ(legacy.filename(), "sunshine");
  }

  /**
   * @brief Renamed files arrive under their new names and the rest keep theirs.
   */
  TEST_F(ConfigMigrationTest, RenamesTheSunshineFilesAndKeepsTheOthers) {
    write_file(legacy_ / "sunshine.conf", "origin_web_ui_port = 47990\n");
    write_file(legacy_ / "sunshine_state.json", "{}");
    write_file(legacy_ / "sunshine.log", "a log line\n");
    write_file(legacy_ / "apps.json", "[]");
    write_file(legacy_ / "credentials" / "cert.pem", "cert");

    EXPECT_EQ(platf::migrate_legacy_config(legacy_, current_), 5);

    EXPECT_EQ(read_file(current_ / "lumax.conf"), "origin_web_ui_port = 47990\n");
    EXPECT_TRUE(std::filesystem::exists(current_ / "lumax_state.json"));
    EXPECT_EQ(read_file(current_ / "lumax.log"), "a log line\n");
    EXPECT_TRUE(std::filesystem::exists(current_ / "apps.json"));
    EXPECT_TRUE(std::filesystem::exists(current_ / "credentials" / "cert.pem"));

    // A directory holding both names would leave the user unsure which one is live.
    EXPECT_FALSE(std::filesystem::exists(current_ / "sunshine.conf"));
    EXPECT_FALSE(std::filesystem::exists(current_ / "sunshine_state.json"));
  }

  /**
   * @brief Rotated logs and the user's own backups follow the same prefix rule.
   */
  TEST_F(ConfigMigrationTest, AppliesThePrefixRuleBeyondTheThreeKnownNames) {
    write_file(legacy_ / "sunshine.log.1", "rotated\n");
    write_file(legacy_ / "sunshine.conf.bak-armA", "a backup\n");

    EXPECT_EQ(platf::migrate_legacy_config(legacy_, current_), 2);

    EXPECT_EQ(read_file(current_ / "lumax.log.1"), "rotated\n");
    EXPECT_EQ(read_file(current_ / "lumax.conf.bak-armA"), "a backup\n");
  }

  /**
   * @brief An install with nothing to migrate is left alone and creates nothing.
   */
  TEST_F(ConfigMigrationTest, DoesNothingWhenThereIsNoLegacyDirectory) {
    std::filesystem::remove_all(legacy_);

    EXPECT_EQ(platf::migrate_legacy_config(legacy_, current_), 0);
    EXPECT_FALSE(std::filesystem::exists(current_));
  }

  /**
   * @brief An existing current directory wins, so settings are never overwritten.
   */
  TEST_F(ConfigMigrationTest, DoesNothingWhenTheCurrentDirectoryAlreadyExists) {
    write_file(legacy_ / "sunshine.conf", "old settings\n");
    write_file(current_ / "lumax.conf", "settings the user changed\n");

    EXPECT_EQ(platf::migrate_legacy_config(legacy_, current_), 0);
    EXPECT_EQ(read_file(current_ / "lumax.conf"), "settings the user changed\n");
  }

  /**
   * @brief The legacy directory survives, so reverting still finds what it reads.
   */
  TEST_F(ConfigMigrationTest, LeavesTheLegacyDirectoryInPlace) {
    write_file(legacy_ / "sunshine.conf", "settings\n");

    ASSERT_EQ(platf::migrate_legacy_config(legacy_, current_), 1);

    EXPECT_TRUE(std::filesystem::exists(legacy_ / "sunshine.conf"));
    EXPECT_EQ(read_file(legacy_ / "sunshine.conf"), "settings\n");
  }
#endif