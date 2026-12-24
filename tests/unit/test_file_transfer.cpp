/**
 * @file tests/unit/test_file_transfer.cpp
 * @brief Unit tests for src/file_transfer.*.
 */
// test includes
#include "../tests_common.h"

// standard includes
#include <filesystem>
#include <vector>

// local includes
#include <src/clipboard_sync.h>
#include <src/file_transfer.h>

namespace {
  std::vector<std::uint8_t> bytes_of(const std::string &text) {
    return std::vector<std::uint8_t> {text.begin(), text.end()};
  }
}  // namespace

TEST(FileTransferOfferTest, VersionTwoSingleFileOfferParses) {
  clipboard_sync::file_offer_t offer;
  ASSERT_TRUE(file_transfer::parse_offer(bytes_of(R"({"id":"0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef","version":2,"type":"files","files":[{"path":"report.pdf","size":5,"dir":false}],"total_size":5,"expires_in":3600})"), offer));
  EXPECT_EQ(offer.name, "report.pdf");
  EXPECT_EQ(offer.size, 5U);
}

TEST(FileTransferOfferTest, LegacyOfferParses) {
  clipboard_sync::file_offer_t offer;
  ASSERT_TRUE(file_transfer::parse_offer(bytes_of(R"({"id":"0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef","type":"file","name":"report.pdf","size":5,"download_url":"/api/v1/file-transfer/0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef"})"), offer));
  EXPECT_EQ(offer.size, 5U);
}

TEST(FileTransferOfferTest, MultiEntryOfferIsRejected) {
  clipboard_sync::file_offer_t offer;
  EXPECT_FALSE(file_transfer::parse_offer(bytes_of(R"({"id":"0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef","version":2,"type":"files","files":[{"path":"a.txt","size":1,"dir":false},{"path":"b.txt","size":1,"dir":false}],"total_size":2})"), offer));
}

TEST(FileTransferPullTest, PullCapsAtFourMiBAndChunkCompletes) {
  const auto path = std::filesystem::temp_directory_path() / "lumax-pull-test";
  std::filesystem::remove_all(path);
  std::filesystem::remove(std::filesystem::path {std::getenv("HOME")} / "Downloads" / "Lumax" / "pull.txt");

  ASSERT_TRUE(file_transfer::store_offer(clipboard_sync::file_offer_t {"0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef", "pull.txt", 5 * 1024 * 1024 + 1}));
  const auto pull = file_transfer::next_pull();
  ASSERT_TRUE(pull.has_value());
  const auto text = std::string {pull->begin(), pull->end()};
  EXPECT_NE(text.find("\"length\":4194304"), std::string::npos);
  EXPECT_TRUE(file_transfer::awaiting_chunk());
  EXPECT_FALSE(file_transfer::next_pull().has_value());

  const std::vector<std::uint8_t> chunk(4 * 1024 * 1024, 'x');
  const auto ticket = text.substr(text.find("\"ticket\":\"") + 10, 32);
  EXPECT_EQ(file_transfer::accept_chunk(ticket, chunk, ""), file_transfer::result_e::accepted);
  EXPECT_TRUE(file_transfer::destination().empty());
  EXPECT_TRUE(file_transfer::active());

  const auto second = file_transfer::next_pull();
  ASSERT_TRUE(second.has_value());
  const auto second_text = std::string {second->begin(), second->end()};
  EXPECT_NE(second_text.find("\"length\":1048577"), std::string::npos);
  const auto second_ticket = second_text.substr(second_text.find("\"ticket\":\"") + 10, 32);
  EXPECT_EQ(file_transfer::accept_chunk(second_ticket, std::vector<std::uint8_t>(1048577, 'y'), ""), file_transfer::result_e::completed);
  EXPECT_FALSE(file_transfer::destination().empty());
  EXPECT_FALSE(file_transfer::active());
  EXPECT_FALSE(std::filesystem::exists(std::filesystem::path {std::getenv("HOME")} / "Downloads" / "Lumax" / ".lumax-file-0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef"));
}

TEST(FileTransferPullTest, ErrorHeaderResetsTheTransfer) {
  ASSERT_TRUE(file_transfer::store_offer(clipboard_sync::file_offer_t {"0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef", "pull.txt", 5}));
  const auto pull = file_transfer::next_pull();
  ASSERT_TRUE(pull.has_value());
  const auto text = std::string {pull->begin(), pull->end()};
  const auto ticket = text.substr(text.find("\"ticket\":\"") + 10, 32);
  EXPECT_EQ(file_transfer::accept_chunk(ticket, std::vector<std::uint8_t>(5, 'x'), "gone"), file_transfer::result_e::rejected);
  EXPECT_FALSE(file_transfer::active());
}

TEST(FileTransferPullTest, WrongTicketKeepsTheTransferAlive) {
  ASSERT_TRUE(file_transfer::store_offer(clipboard_sync::file_offer_t {"0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef", "pull.txt", 5}));
  const auto pull = file_transfer::next_pull();
  ASSERT_TRUE(pull.has_value());
  EXPECT_EQ(file_transfer::accept_chunk("00000000000000000000000000000000", std::vector<std::uint8_t>(5, 'x'), ""), file_transfer::result_e::rejected);
  EXPECT_TRUE(file_transfer::active());
}

TEST(FileTransferPullTest, ShortChunkIsRejected) {
  ASSERT_TRUE(file_transfer::store_offer(clipboard_sync::file_offer_t {"0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef", "pull.txt", 5}));
  const auto pull = file_transfer::next_pull();
  ASSERT_TRUE(pull.has_value());
  const auto text = std::string {pull->begin(), pull->end()};
  const auto ticket = text.substr(text.find("\"ticket\":\"") + 10, 32);
  EXPECT_EQ(file_transfer::accept_chunk(ticket, std::vector<std::uint8_t>(4, 'x'), ""), file_transfer::result_e::rejected);
  EXPECT_FALSE(file_transfer::active());
}

TEST(FileTransferOfferTest, DotNameIsRejected) {
  clipboard_sync::file_offer_t offer;
  EXPECT_FALSE(file_transfer::parse_offer(bytes_of(R"({"id":"0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef","version":2,"type":"files","files":[{"path":"..","size":5,"dir":false}],"total_size":5})"), offer));
}
