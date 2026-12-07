/**
 * @file tests/unit/platform/macos/test_appdata.cpp
 * @brief Tests for the directory holding Lumax's configuration.
 */

// test includes
#include "../../../tests_common.h"

/**
 * @brief The configuration directory carries the product name.
 *
 * Lumax keeps its configuration under `$HOME/.config/lumax`. The name is asserted here
 * because more than one place builds that path - appdata(), the autostart stamp and the
 * permission guide stamp - and a silent drift back to an inherited name would orphan
 * every existing configuration without failing anything else.
 */
TEST(AppdataTest, ResolvesUnderConfigLumax) {
  const auto path = platf::appdata();

  EXPECT_EQ(path.parent_path().filename(), ".config");
  EXPECT_EQ(path.filename(), "lumax");
}