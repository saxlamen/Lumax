/**
 * @file tests/unit/test_clipboard_sync.cpp
 * @brief Regression coverage for the clipboard offer decision and the
 *        reference payload that points at an out-of-band blob.
 */

// test includes
#include "../tests_common.h"

// standard includes
#include <string>
#include <vector>

// local includes
#include <src/clipboard_sync.h>

namespace {
  /**
   * @brief Build a reference frame payload from raw JSON text.
   *
   * @param text JSON to encode.
   * @return UTF-8 payload bytes.
   */
  std::vector<std::uint8_t> json(const std::string &text) {
    return std::vector<std::uint8_t> {text.begin(), text.end()};
  }
}  // namespace

TEST(ClipboardOfferTest, EveryDecisionHasAStableName) {
  EXPECT_STREQ(clipboard_sync::offer_name(clipboard_sync::offer_e::unknown), "unknown");
  EXPECT_STREQ(clipboard_sync::offer_name(clipboard_sync::offer_e::off_config), "off_config");
  EXPECT_STREQ(clipboard_sync::offer_name(clipboard_sync::offer_e::offered), "offered");
}

TEST(ClipboardOfferTest, DecisionFollowsTheConfigurationAlone) {
  // The setting is the only host-side decision: no client advertises clipboard in
  // its x-ml-general.featureFlags, so there is no client capability to consult.
  EXPECT_EQ(clipboard_sync::decide(false), clipboard_sync::offer_e::off_config);
  EXPECT_EQ(clipboard_sync::decide(true), clipboard_sync::offer_e::offered);
}

TEST(ClipboardRefTest, BuiltReferenceParsesBackIdentically) {
  const clipboard_sync::ref_t original {
    .id = "0f4c4a1e-2d3b-4c9a-8d7e-1f2a3b4c5d6e",
    .mime = "image/png",
    .size = 12345,
  };

  clipboard_sync::ref_t parsed;
  ASSERT_TRUE(clipboard_sync::parse_ref(clipboard_sync::build_ref(original), parsed));

  EXPECT_EQ(parsed.id, original.id);
  EXPECT_EQ(parsed.mime, original.mime);
  EXPECT_EQ(parsed.size, original.size);
}

TEST(ClipboardFileOfferTest, BuiltOfferParsesBackIdentically) {
  const clipboard_sync::file_offer_t original {
    .id = "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef",
    .name = "report.pdf",
    .size = 12345,
  };

  clipboard_sync::file_offer_t parsed;
  ASSERT_TRUE(clipboard_sync::parse_file_offer(clipboard_sync::build_file_offer(original), parsed));

  EXPECT_EQ(parsed.id, original.id);
  EXPECT_EQ(parsed.name, original.name);
  EXPECT_EQ(parsed.size, original.size);
}

TEST(ClipboardFileOfferTest, OfferWithShortIdOrSlashNameIsRejected) {
  clipboard_sync::file_offer_t parsed;
  EXPECT_FALSE(clipboard_sync::parse_file_offer(clipboard_sync::build_file_offer(clipboard_sync::file_offer_t {"abc", "report.pdf", 1}), parsed));
  EXPECT_FALSE(clipboard_sync::parse_file_offer(clipboard_sync::build_file_offer(clipboard_sync::file_offer_t {"0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef", "a/b", 1}), parsed));
}

TEST(ClipboardRefTest, ReferencePayloadIsTheDocumentedJsonShape) {
  const clipboard_sync::ref_t ref {
    .id = "abc",
    .mime = "text/plain",
    .size = 7,
  };

  const auto payload = clipboard_sync::build_ref(ref);
  const std::string text {reinterpret_cast<const char *>(payload.data()), payload.size()};

  EXPECT_EQ(text, R"({"id":"abc","mime":"text/plain","size":7,"type":"ref"})");
}

TEST(ClipboardRefTest, AbsentTypeMeansRefAndAnyOtherTypeIsRejected) {
  clipboard_sync::ref_t parsed;

  EXPECT_TRUE(clipboard_sync::parse_ref(json(R"({"id":"a","mime":"image/png","size":1})"), parsed));
  EXPECT_EQ(parsed.id, "a");

  EXPECT_FALSE(clipboard_sync::parse_ref(json(R"({"type":"file","id":"a","mime":"image/png","size":1})"), parsed));
  EXPECT_FALSE(clipboard_sync::parse_ref(json(R"({"type":3,"id":"a","mime":"image/png","size":1})"), parsed));
}

TEST(ClipboardRefTest, MalformedPayloadsAreRejected) {
  clipboard_sync::ref_t parsed;

  EXPECT_FALSE(clipboard_sync::parse_ref({}, parsed));
  EXPECT_FALSE(clipboard_sync::parse_ref(json("not json"), parsed));
  EXPECT_FALSE(clipboard_sync::parse_ref(json(R"(["a"])"), parsed));
  EXPECT_FALSE(clipboard_sync::parse_ref(json(R"({"mime":"image/png","size":1})"), parsed));
  EXPECT_FALSE(clipboard_sync::parse_ref(json(R"({"id":"","mime":"image/png","size":1})"), parsed));
  EXPECT_FALSE(clipboard_sync::parse_ref(json(R"({"id":7,"mime":"image/png","size":1})"), parsed));
  EXPECT_FALSE(clipboard_sync::parse_ref(json(R"({"id":"a","mime":"","size":1})"), parsed));
  EXPECT_FALSE(clipboard_sync::parse_ref(json(R"({"id":"a","mime":5,"size":1})"), parsed));
  EXPECT_FALSE(clipboard_sync::parse_ref(json(R"({"id":"a","mime":"image/png"})"), parsed));
  EXPECT_FALSE(clipboard_sync::parse_ref(json(R"({"id":"a","mime":"image/png","size":"1"})"), parsed));
  EXPECT_FALSE(clipboard_sync::parse_ref(json(R"({"id":"a","mime":"image/png","size":-1})"), parsed));
}

TEST(ClipboardRefTest, ZeroSizeReferenceIsAccepted) {
  clipboard_sync::ref_t parsed;

  ASSERT_TRUE(clipboard_sync::parse_ref(json(R"({"id":"a","mime":"image/png","size":0})"), parsed));
  EXPECT_EQ(parsed.size, 0U);
}

TEST(ClipboardFingerprintTest, ComparesBinaryPayloadsOnlyWithinTheSameSession) {
  const clipboard_sync::fingerprints_t session;
  const clipboard_sync::fingerprints_t other;
  const std::vector<std::uint8_t> bytes {65, 0, 66};
  const auto tag = session.tag(bytes);
  ASSERT_EQ(tag.size(), 24u);
  EXPECT_EQ(tag.find_first_not_of("0123456789abcdef"), std::string::npos);
  EXPECT_EQ(tag, session.tag(bytes));
  EXPECT_NE(tag, session.tag(std::vector<std::uint8_t> {65, 0, 67}));
  EXPECT_NE(tag, other.tag(bytes));
  EXPECT_EQ(session.tag({}).size(), 24u);
}
