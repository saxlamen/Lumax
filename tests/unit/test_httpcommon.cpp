/**
 * @file tests/unit/test_httpcommon.cpp
 * @brief Test src/httpcommon.*.
 */
// test includes
#include "../tests_common.h"

// standard includes
#include <filesystem>

// lib includes
#include <curl/curl.h>

// local includes
#include <src/clipboard_blob_store.h>
#include <src/httpcommon.h>

struct UrlEscapeTest: BaseTest, testing::WithParamInterface<std::tuple<std::string, std::string>> {};

TEST_P(UrlEscapeTest, Run) {
  const auto &[input, expected] = GetParam();
  ASSERT_EQ(http::url_escape(input), expected);
}

INSTANTIATE_TEST_SUITE_P(
  UrlEscapeTests,
  UrlEscapeTest,
  testing::Values(
    std::make_tuple("igdb_0123456789", "igdb_0123456789"),
    std::make_tuple("../../../", "..%2F..%2F..%2F"),
    std::make_tuple("..*\\", "..%2A%5C")
  )
);

struct UrlGetHostTest: BaseTest, testing::WithParamInterface<std::tuple<std::string, std::string>> {};

TEST_P(UrlGetHostTest, Run) {
  const auto &[input, expected] = GetParam();
  ASSERT_EQ(http::url_get_host(input), expected);
}

INSTANTIATE_TEST_SUITE_P(
  UrlGetHostTests,
  UrlGetHostTest,
  testing::Values(
    std::make_tuple("https://images.igdb.com/example.txt", "images.igdb.com"),
    std::make_tuple("http://localhost:8080", "localhost"),
    std::make_tuple("nonsense!!}{::", "")
  )
);

struct DownloadFileTest: BaseTest, testing::WithParamInterface<std::tuple<std::string, std::string>> {};

TEST_P(DownloadFileTest, Run) {
  const auto &[url, filename] = GetParam();
  const std::string test_dir = platf::appdata().string() + "/tests/";
  std::string path = test_dir + filename;
  ASSERT_TRUE(http::download_file(url, path, CURL_SSLVERSION_TLSv1_0));
}

#ifdef SUNSHINE_BUILD_FLATPAK
// requires running `npm run serve` prior to running the tests
constexpr const char *URL_1 = "http://0.0.0.0:3000/hello.txt";
constexpr const char *URL_2 = "http://0.0.0.0:3000/hello-redirect.txt";
#else
constexpr const char *URL_1 = "https://httpbin.org/base64/aGVsbG8h";
constexpr const char *URL_2 = "https://httpbin.org/redirect-to?url=/base64/aGVsbG8h";
#endif

INSTANTIATE_TEST_SUITE_P(
  DownloadFileTests,
  DownloadFileTest,
  testing::Values(
    std::make_tuple(URL_1, "hello.txt"),
    std::make_tuple(URL_2, "hello-redirect.txt")
  )
);

TEST(RequestStreambufSizeTest, AccommodatesTheLargestLegitimateBody) {
  // A server buffers the whole request body before any handler can refuse it, so the cap has to
  // leave room for the largest body the application accepts, which is one clipboard blob. Lowering
  // the cap below that limit would make the largest accepted blob fail to arrive at all.
  EXPECT_GT(http::max_request_streambuf_size, clipboard_blob_store::kMaxBlobBytes);
}

TEST(SaveUserCredsTest, RestrictsTheFileToItsOwner) {
  // The salt and the hash it protects share this file, so a group or other read bit would let any
  // local account work offline against a single round of SHA-256.
  const auto path = std::filesystem::temp_directory_path() / "lumax-test-credentials.json";
  std::filesystem::remove(path);
  ASSERT_EQ(http::save_user_creds(path.string(), "admin", "hunter2", false), 0);

  const auto perms = std::filesystem::status(path).permissions();
  EXPECT_TRUE((perms & std::filesystem::perms::owner_read) != std::filesystem::perms::none);
  EXPECT_TRUE((perms & std::filesystem::perms::owner_write) != std::filesystem::perms::none);
  EXPECT_TRUE((perms & std::filesystem::perms::group_read) == std::filesystem::perms::none);
  EXPECT_TRUE((perms & std::filesystem::perms::others_read) == std::filesystem::perms::none);

  std::filesystem::remove(path);
}
