/**
 * @file tests/unit/test_file_transfer.cpp
 * @brief Unit tests for src/file_transfer.*.
 */
// test includes
#include "../tests_common.h"

// standard includes
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

// lib includes
#include <nlohmann/json.hpp>

// local includes
#include <src/file_transfer.h>

namespace {
  constexpr const char *kOfferIdA = "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef";
  constexpr const char *kOfferIdB = "fedcba9876543210fedcba9876543210fedcba9876543210fedcba9876543210";

  std::vector<std::uint8_t> bytes_of(const std::string &text) {
    return std::vector<std::uint8_t> {text.begin(), text.end()};
  }

  std::filesystem::path downloads_dir() {
    return std::filesystem::path {std::getenv("HOME")} / "Downloads" / "Lumax";
  }

  std::string read_file_string(const std::filesystem::path &path) {
    std::ifstream in {path, std::ios::binary};
    return std::string {std::istreambuf_iterator<char> {in}, std::istreambuf_iterator<char> {}};
  }

  file_transfer::offer_t single_file_offer(std::string id, std::string name, std::uint64_t size) {
    return file_transfer::offer_t {
      .id = std::move(id),
      .entries = {file_transfer::file_entry_t {.path = std::move(name), .size = size, .dir = false}},
      .total_size = size,
    };
  }
}  // namespace

TEST(FileTransferOfferTest, VersionTwoSingleFileOfferParses) {
  file_transfer::offer_t offer;
  ASSERT_TRUE(file_transfer::parse_offer(bytes_of(R"({"id":"0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef","version":2,"type":"files","files":[{"path":"report.pdf","size":5,"dir":false}],"total_size":5,"expires_in":3600})"), offer));
  ASSERT_EQ(offer.entries.size(), 1U);
  EXPECT_EQ(offer.entries[0].path, "report.pdf");
  EXPECT_EQ(offer.entries[0].size, 5U);
  EXPECT_FALSE(offer.entries[0].dir);
  EXPECT_EQ(offer.total_size, 5U);
}

TEST(FileTransferOfferTest, LegacyOfferParses) {
  file_transfer::offer_t offer;
  ASSERT_TRUE(file_transfer::parse_offer(bytes_of(R"({"id":"0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef","type":"file","name":"report.pdf","size":5,"download_url":"/api/v1/file-transfer/0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef"})"), offer));
  ASSERT_EQ(offer.entries.size(), 1U);
  EXPECT_EQ(offer.entries[0].path, "report.pdf");
  EXPECT_EQ(offer.total_size, 5U);
}

TEST(FileTransferOfferTest, MultiFileAndNestedFolderOfferParses) {
  file_transfer::offer_t offer;
  ASSERT_TRUE(file_transfer::parse_offer(bytes_of(R"({"id":"0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef","version":2,"type":"files","files":[{"path":"photos","size":0,"dir":true},{"path":"photos/a.jpg","size":3,"dir":false},{"path":"photos/empty.txt","size":0,"dir":false},{"path":"notes.txt","size":4,"dir":false}],"total_size":7})"), offer));
  ASSERT_EQ(offer.entries.size(), 4U);
  EXPECT_TRUE(offer.entries[0].dir);
  EXPECT_EQ(offer.entries[1].path, "photos/a.jpg");
  EXPECT_EQ(offer.entries[2].size, 0U);
  EXPECT_EQ(offer.entries[3].path, "notes.txt");
  EXPECT_EQ(offer.total_size, 7U);
}

TEST(FileTransferOfferTest, TraversalAndMalformedPathsAreRejected) {
  file_transfer::offer_t offer;
  EXPECT_FALSE(file_transfer::parse_offer(bytes_of(R"({"id":"0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef","version":2,"type":"files","files":[{"path":"..","size":5,"dir":false}],"total_size":5})"), offer));
  EXPECT_FALSE(file_transfer::parse_offer(bytes_of(R"({"id":"0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef","version":2,"type":"files","files":[{"path":".","size":5,"dir":false}],"total_size":5})"), offer));
  EXPECT_FALSE(file_transfer::parse_offer(bytes_of(R"({"id":"0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef","version":2,"type":"files","files":[{"path":"/abs.txt","size":5,"dir":false}],"total_size":5})"), offer));
  EXPECT_FALSE(file_transfer::parse_offer(bytes_of(R"({"id":"0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef","version":2,"type":"files","files":[{"path":"a\\b.txt","size":5,"dir":false}],"total_size":5})"), offer));
  EXPECT_FALSE(file_transfer::parse_offer(bytes_of(R"({"id":"0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef","version":2,"type":"files","files":[{"path":"photos","size":0,"dir":true},{"path":"photos/../escape.txt","size":5,"dir":false}],"total_size":5})"), offer));
}

TEST(FileTransferOfferTest, MissingParentDuplicateAndSizeMismatchAreRejected) {
  file_transfer::offer_t offer;
  // Nested file without a preceding parent directory entry.
  EXPECT_FALSE(file_transfer::parse_offer(bytes_of(R"({"id":"0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef","version":2,"type":"files","files":[{"path":"photos/a.jpg","size":5,"dir":false}],"total_size":5})"), offer));
  // Case-insensitive duplicate path.
  EXPECT_FALSE(file_transfer::parse_offer(bytes_of(R"({"id":"0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef","version":2,"type":"files","files":[{"path":"Report.pdf","size":1,"dir":false},{"path":"report.pdf","size":1,"dir":false}],"total_size":2})"), offer));
  // Directory claiming non-zero size.
  EXPECT_FALSE(file_transfer::parse_offer(bytes_of(R"({"id":"0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef","version":2,"type":"files","files":[{"path":"photos","size":1,"dir":true}],"total_size":1})"), offer));
  // Declared total_size does not match sum.
  EXPECT_FALSE(file_transfer::parse_offer(bytes_of(R"({"id":"0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef","version":2,"type":"files","files":[{"path":"a.txt","size":2,"dir":false}],"total_size":3})"), offer));
}

TEST(FileTransferCollisionTest, CollisionNameInsertsSuffixBeforeExtensionForFilesOnly) {
  EXPECT_EQ(file_transfer::collision_name("report.pdf", false, 2), "report (2).pdf");
  EXPECT_EQ(file_transfer::collision_name("archive.tar.gz", false, 3), "archive.tar (3).gz");
  EXPECT_EQ(file_transfer::collision_name(".gitignore", false, 2), ".gitignore (2)");
  EXPECT_EQ(file_transfer::collision_name("README", false, 2), "README (2)");
  EXPECT_EQ(file_transfer::collision_name("release.1.0", true, 2), "release.1.0 (2)");
}

TEST(FileTransferPullTest, PullCapsAtFourMiBAndChunkCompletes) {
  std::filesystem::remove_all(downloads_dir());

  ASSERT_TRUE(file_transfer::store_offer(single_file_offer(kOfferIdA, "pull.txt", 5 * 1024 * 1024 + 1)));
  const auto pull = file_transfer::next_pull();
  ASSERT_TRUE(pull.has_value());
  const auto first_json = nlohmann::json::parse(std::string {pull->begin(), pull->end()});
  EXPECT_EQ(first_json["index"].get<int>(), 0);
  EXPECT_EQ(first_json["offset"].get<std::uint64_t>(), 0U);
  EXPECT_EQ(first_json["length"].get<std::uint64_t>(), 4U * 1024 * 1024);
  EXPECT_TRUE(file_transfer::awaiting_chunk());
  EXPECT_FALSE(file_transfer::next_pull().has_value());

  const std::vector<std::uint8_t> chunk(4 * 1024 * 1024, 'x');
  EXPECT_EQ(file_transfer::accept_chunk(first_json["ticket"].get<std::string>(), chunk, ""), file_transfer::result_e::accepted);
  EXPECT_TRUE(file_transfer::destination().empty());
  EXPECT_TRUE(file_transfer::active());

  const auto second = file_transfer::next_pull();
  ASSERT_TRUE(second.has_value());
  const auto second_json = nlohmann::json::parse(std::string {second->begin(), second->end()});
  EXPECT_EQ(second_json["index"].get<int>(), 0);
  EXPECT_EQ(second_json["offset"].get<std::uint64_t>(), 4U * 1024 * 1024);
  EXPECT_EQ(second_json["length"].get<std::uint64_t>(), 1048577U);
  EXPECT_EQ(
    file_transfer::accept_chunk(second_json["ticket"].get<std::string>(), std::vector<std::uint8_t>(1048577, 'y'), ""),
    file_transfer::result_e::completed
  );
  EXPECT_EQ(file_transfer::destination(), (downloads_dir() / "pull.txt").string());
  EXPECT_EQ(file_transfer::destinations().size(), 1U);
  EXPECT_FALSE(file_transfer::active());
  EXPECT_FALSE(std::filesystem::exists(downloads_dir() / (std::string {".lumax-staging-"} + kOfferIdA)));
}

TEST(FileTransferPullTest, ExistingFileGetsCollisionSuffixedNameWithoutOverwriting) {
  std::filesystem::remove_all(downloads_dir());
  std::filesystem::create_directories(downloads_dir());
  {
    std::ofstream existing {downloads_dir() / "report.txt", std::ios::binary};
    existing << "original";
  }

  ASSERT_TRUE(file_transfer::store_offer(single_file_offer(kOfferIdA, "report.txt", 3)));
  const auto pull = file_transfer::next_pull();
  ASSERT_TRUE(pull.has_value());
  const auto ticket = nlohmann::json::parse(std::string {pull->begin(), pull->end()})["ticket"].get<std::string>();
  ASSERT_EQ(file_transfer::accept_chunk(ticket, bytes_of("new"), ""), file_transfer::result_e::completed);

  EXPECT_EQ(file_transfer::destination(), (downloads_dir() / "report (2).txt").string());
  EXPECT_EQ(read_file_string(downloads_dir() / "report.txt"), "original");
  EXPECT_EQ(read_file_string(downloads_dir() / "report (2).txt"), "new");
}

TEST(FileTransferPullTest, MultiFileAndFolderPullsNonEmptyEntriesAndAvoidsFolderCollision) {
  std::filesystem::remove_all(downloads_dir());
  std::filesystem::create_directories(downloads_dir() / "photos");
  {
    std::ofstream existing {downloads_dir() / "photos" / "keep.txt", std::ios::binary};
    existing << "keep";
  }

  file_transfer::offer_t offer;
  ASSERT_TRUE(file_transfer::parse_offer(bytes_of(R"({"id":"0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef","version":2,"type":"files","files":[{"path":"photos","size":0,"dir":true},{"path":"photos/empty.txt","size":0,"dir":false},{"path":"photos/a.txt","size":3,"dir":false},{"path":"notes.txt","size":4,"dir":false}],"total_size":7})"), offer));
  ASSERT_TRUE(file_transfer::store_offer(offer));

  // Entry 0 (dir) and entry 1 (0-byte file) are skipped; first pull must target index 2.
  const auto first_pull = file_transfer::next_pull();
  ASSERT_TRUE(first_pull.has_value());
  const auto first_json = nlohmann::json::parse(std::string {first_pull->begin(), first_pull->end()});
  EXPECT_EQ(first_json["index"].get<int>(), 2);
  EXPECT_EQ(first_json["length"].get<std::uint64_t>(), 3U);
  EXPECT_EQ(file_transfer::accept_chunk(first_json["ticket"].get<std::string>(), bytes_of("abc"), ""), file_transfer::result_e::accepted);

  const auto second_pull = file_transfer::next_pull();
  ASSERT_TRUE(second_pull.has_value());
  const auto second_json = nlohmann::json::parse(std::string {second_pull->begin(), second_pull->end()});
  EXPECT_EQ(second_json["index"].get<int>(), 3);
  EXPECT_EQ(second_json["length"].get<std::uint64_t>(), 4U);
  ASSERT_EQ(file_transfer::accept_chunk(second_json["ticket"].get<std::string>(), bytes_of("note"), ""), file_transfer::result_e::completed);

  const auto destinations = file_transfer::destinations();
  ASSERT_EQ(destinations.size(), 2U);
  EXPECT_EQ(destinations[0], (downloads_dir() / "photos (2)").string());
  EXPECT_EQ(destinations[1], (downloads_dir() / "notes.txt").string());
  EXPECT_EQ(read_file_string(downloads_dir() / "photos" / "keep.txt"), "keep");
  EXPECT_TRUE(std::filesystem::exists(downloads_dir() / "photos (2)" / "empty.txt"));
  EXPECT_EQ(std::filesystem::file_size(downloads_dir() / "photos (2)" / "empty.txt"), 0U);
  EXPECT_EQ(read_file_string(downloads_dir() / "photos (2)" / "a.txt"), "abc");
  EXPECT_EQ(read_file_string(downloads_dir() / "notes.txt"), "note");
  EXPECT_FALSE(std::filesystem::exists(downloads_dir() / (std::string {".lumax-staging-"} + kOfferIdA)));
}

TEST(FileTransferPullTest, ErrorHeaderResetsTheTransferAndRemovesStaging) {
  std::filesystem::remove_all(downloads_dir());
  ASSERT_TRUE(file_transfer::store_offer(single_file_offer(kOfferIdA, "pull.txt", 5)));
  const auto staging = downloads_dir() / (std::string {".lumax-staging-"} + kOfferIdA);
  EXPECT_TRUE(std::filesystem::exists(staging));

  const auto pull = file_transfer::next_pull();
  ASSERT_TRUE(pull.has_value());
  const auto ticket = nlohmann::json::parse(std::string {pull->begin(), pull->end()})["ticket"].get<std::string>();
  EXPECT_EQ(file_transfer::accept_chunk(ticket, std::vector<std::uint8_t>(5, 'x'), "gone"), file_transfer::result_e::rejected);
  EXPECT_FALSE(file_transfer::active());
  EXPECT_FALSE(std::filesystem::exists(staging));
}

TEST(FileTransferPullTest, WrongTicketKeepsTheTransferAlive) {
  std::filesystem::remove_all(downloads_dir());
  ASSERT_TRUE(file_transfer::store_offer(single_file_offer(kOfferIdA, "pull.txt", 5)));
  const auto pull = file_transfer::next_pull();
  ASSERT_TRUE(pull.has_value());
  EXPECT_EQ(file_transfer::accept_chunk("00000000000000000000000000000000", std::vector<std::uint8_t>(5, 'x'), ""), file_transfer::result_e::rejected);
  EXPECT_TRUE(file_transfer::active());
  file_transfer::abort_active();
}

TEST(FileTransferPullTest, ShortChunkIsRejectedAndRemovesStaging) {
  std::filesystem::remove_all(downloads_dir());
  ASSERT_TRUE(file_transfer::store_offer(single_file_offer(kOfferIdA, "pull.txt", 5)));
  const auto staging = downloads_dir() / (std::string {".lumax-staging-"} + kOfferIdA);

  const auto pull = file_transfer::next_pull();
  ASSERT_TRUE(pull.has_value());
  const auto ticket = nlohmann::json::parse(std::string {pull->begin(), pull->end()})["ticket"].get<std::string>();
  EXPECT_EQ(file_transfer::accept_chunk(ticket, std::vector<std::uint8_t>(4, 'x'), ""), file_transfer::result_e::rejected);
  EXPECT_FALSE(file_transfer::active());
  EXPECT_FALSE(std::filesystem::exists(staging));
}

TEST(FileTransferPullTest, SupersedingOfferAndAbortCleanUpPreviousStaging) {
  std::filesystem::remove_all(downloads_dir());
  ASSERT_TRUE(file_transfer::store_offer(single_file_offer(kOfferIdA, "first.txt", 5)));
  const auto first_staging = downloads_dir() / (std::string {".lumax-staging-"} + kOfferIdA);
  ASSERT_TRUE(std::filesystem::exists(first_staging));

  ASSERT_TRUE(file_transfer::store_offer(single_file_offer(kOfferIdB, "second.txt", 5)));
  const auto second_staging = downloads_dir() / (std::string {".lumax-staging-"} + kOfferIdB);
  EXPECT_FALSE(std::filesystem::exists(first_staging));
  EXPECT_TRUE(std::filesystem::exists(second_staging));

  file_transfer::abort_active();
  EXPECT_FALSE(file_transfer::active());
  EXPECT_FALSE(std::filesystem::exists(second_staging));
}
