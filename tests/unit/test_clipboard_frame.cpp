/**
 * @file tests/unit/test_clipboard_frame.cpp
 * @brief Regression coverage for the clipboard sync wire codec.
 *
 * The frames these tests build are the ones a Moonlight client validates before
 * it will accept a clipboard packet, so the assertions below mirror the checks a
 * conforming client performs rather than restating the encoder.
 */

// test includes
#include "../tests_common.h"

// standard includes
#include <array>
#include <random>
#include <string>
#include <string_view>
#include <vector>

// local includes
#include <src/clipboard_frame.h>

namespace {
  /**
   * @brief View raw bytes as a string view without copying them.
   *
   * Going through a helper keeps braced initialisers out of assertion macros,
   * where their commas would otherwise split the macro arguments.
   *
   * @param bytes Bytes to view.
   * @return View over the same storage.
   */
  std::string_view view(const std::vector<std::uint8_t> &bytes) {
    return std::string_view {reinterpret_cast<const char *>(bytes.data()), bytes.size()};
  }

  /**
   * @brief Repeat the frame validation a conforming client performs.
   *
   * @param data Candidate frame bytes.
   * @param length Number of bytes in the candidate frame.
   * @return True when the frame passes the checks a client applies.
   */
  bool client_accepts(const std::uint8_t *data, int length) {
    if (!data || length < 10 || length > static_cast<int>(clipboard_frame::kMaxFrameBytes)) {
      return false;
    }
    if (data[0] != clipboard_frame::kVersion || data[1] < 1 || data[1] > 5) {
      return false;
    }

    const std::uint32_t size = static_cast<std::uint32_t>(data[6]) |
                               (static_cast<std::uint32_t>(data[7]) << 8) |
                               (static_cast<std::uint32_t>(data[8]) << 16) |
                               (static_cast<std::uint32_t>(data[9]) << 24);
    return size == static_cast<std::uint32_t>(length - clipboard_frame::kHeaderSize);
  }

  /**
   * @brief Build a payload of the requested length from a repeating pattern.
   *
   * @param size Number of bytes to produce.
   * @return Filled payload.
   */
  std::vector<std::uint8_t> make_payload(std::size_t size) {
    std::vector<std::uint8_t> payload(size);
    for (std::size_t i = 0; i < size; ++i) {
      payload[i] = static_cast<std::uint8_t>('a' + (i % 26));
    }

    return payload;
  }
}  // namespace

TEST(ClipboardFrameEncodeTest, HeaderLayoutMatchesWhatClientsValidate) {
  const std::vector<std::uint8_t> payload {'h', 'e', 'l', 'l', 'o'};
  std::vector<std::uint8_t> frame;

  ASSERT_TRUE(clipboard_frame::encode(frame, clipboard_frame::kind_e::text, payload, 0x11223344));

  ASSERT_EQ(frame.size(), clipboard_frame::kHeaderSize + payload.size());
  EXPECT_EQ(frame[0], clipboard_frame::kVersion);
  EXPECT_EQ(frame[1], static_cast<std::uint8_t>(clipboard_frame::kind_e::text));
  EXPECT_EQ(frame[2], 0x44);
  EXPECT_EQ(frame[3], 0x33);
  EXPECT_EQ(frame[4], 0x22);
  EXPECT_EQ(frame[5], 0x11);
  EXPECT_EQ(frame[6], 0x05);
  EXPECT_EQ(frame[7], 0x00);
  EXPECT_EQ(frame[8], 0x00);
  EXPECT_EQ(frame[9], 0x00);
  const std::string_view tail {
    reinterpret_cast<const char *>(frame.data() + clipboard_frame::kHeaderSize),
    payload.size()
  };
  EXPECT_EQ(tail, view(payload));
  EXPECT_TRUE(client_accepts(frame.data(), static_cast<int>(frame.size())));
}

TEST(ClipboardFrameEncodeTest, EveryPayloadCategoryIsEncodedAndAccepted) {
  const std::vector<std::uint8_t> payload {'x'};

  for (const auto kind : {
         clipboard_frame::kind_e::text,
         clipboard_frame::kind_e::png,
         clipboard_frame::kind_e::ref,
         clipboard_frame::kind_e::file_offer,
         clipboard_frame::kind_e::file_pull,
       }) {
    std::vector<std::uint8_t> frame;

    ASSERT_TRUE(clipboard_frame::encode(frame, kind, payload, 7));
    EXPECT_TRUE(client_accepts(frame.data(), static_cast<int>(frame.size()))) << clipboard_frame::kind_name(kind);
  }
}

TEST(ClipboardFrameEncodeTest, PayloadAtTheLimitIsAcceptedAndOneByteOverIsRejected) {
  const auto at_limit = make_payload(clipboard_frame::kMaxPayloadBytes);
  std::vector<std::uint8_t> frame;

  EXPECT_TRUE(clipboard_frame::encode(frame, clipboard_frame::kind_e::text, at_limit, 1));
  EXPECT_EQ(frame.size(), clipboard_frame::kMaxFrameBytes);

  const std::vector<std::uint8_t> over_limit = make_payload(clipboard_frame::kMaxPayloadBytes + 1);
  const std::vector<std::uint8_t> expected {0xAA, 0xBB};
  std::vector<std::uint8_t> untouched = expected;

  EXPECT_FALSE(clipboard_frame::encode(untouched, clipboard_frame::kind_e::text, over_limit, 1));
  EXPECT_EQ(untouched, expected);
}

TEST(ClipboardFrameEncodeTest, RepeatedEncodingResizesInsteadOfGrowing) {
  std::vector<std::uint8_t> frame;
  const std::vector<std::uint8_t> short_payload {'a', 'b'};
  const std::vector<std::uint8_t> long_payload = make_payload(64);

  ASSERT_TRUE(clipboard_frame::encode(frame, clipboard_frame::kind_e::text, long_payload, 1));
  ASSERT_TRUE(clipboard_frame::encode(frame, clipboard_frame::kind_e::text, short_payload, 2));

  EXPECT_EQ(frame.size(), clipboard_frame::kHeaderSize + short_payload.size());
  EXPECT_TRUE(client_accepts(frame.data(), static_cast<int>(frame.size())));
}

TEST(ClipboardFrameEncodeTest, EmptyPayloadProducesAHeaderOnlyFrame) {
  std::vector<std::uint8_t> frame;

  ASSERT_TRUE(clipboard_frame::encode(frame, clipboard_frame::kind_e::text, {}, 9));
  EXPECT_EQ(frame.size(), clipboard_frame::kHeaderSize);

  clipboard_frame::frame_t decoded;
  ASSERT_TRUE(clipboard_frame::decode(view(frame), decoded));
  EXPECT_TRUE(decoded.payload.empty());
  EXPECT_EQ(decoded.token, 9U);
}

TEST(ClipboardFrameDecodeTest, EncodedFrameRoundTrips) {
  const std::string text = "剪貼簿測試 clipboard round trip";
  const std::vector<std::uint8_t> payload(text.begin(), text.end());
  std::vector<std::uint8_t> frame;

  ASSERT_TRUE(clipboard_frame::encode(frame, clipboard_frame::kind_e::text, payload, 0xDEADBEEF));

  clipboard_frame::frame_t decoded;
  ASSERT_TRUE(clipboard_frame::decode(view(frame), decoded));

  EXPECT_EQ(decoded.kind, clipboard_frame::kind_e::text);
  EXPECT_EQ(decoded.token, 0xDEADBEEFU);

  const std::string_view decoded_text {
    reinterpret_cast<const char *>(decoded.payload.data()),
    decoded.payload.size()
  };
  EXPECT_EQ(decoded_text, text);
}

TEST(ClipboardFrameDecodeTest, BareTextIsRejectedBecauseItLacksTheHeader) {
  // This is the payload shape the host used to send: raw UTF-8 with no version
  // byte, so a client validated it and dropped every clipboard packet.
  clipboard_frame::frame_t decoded;

  EXPECT_FALSE(clipboard_frame::decode("hello", decoded));
  EXPECT_FALSE(clipboard_frame::decode("This is old clipboard content", decoded));
  EXPECT_FALSE(clipboard_frame::decode("", decoded));
}

TEST(ClipboardFrameDecodeTest, UnknownVersionAndKindAreRejected) {
  const std::vector<std::uint8_t> payload {'a'};
  std::vector<std::uint8_t> frame;
  ASSERT_TRUE(clipboard_frame::encode(frame, clipboard_frame::kind_e::text, payload, 3));

  clipboard_frame::frame_t decoded;

  auto wrong_version = frame;
  wrong_version[0] = 2;
  EXPECT_FALSE(clipboard_frame::decode(view(wrong_version), decoded));

  auto zero_kind = frame;
  zero_kind[1] = 0;
  EXPECT_FALSE(clipboard_frame::decode(view(zero_kind), decoded));

  auto future_kind = frame;
  future_kind[1] = 6;
  EXPECT_FALSE(clipboard_frame::decode(view(future_kind), decoded));
}

TEST(ClipboardFrameDecodeTest, LengthFieldMustMatchTheBuffer) {
  const std::vector<std::uint8_t> payload {'a', 'b', 'c'};
  std::vector<std::uint8_t> frame;
  ASSERT_TRUE(clipboard_frame::encode(frame, clipboard_frame::kind_e::text, payload, 4));

  clipboard_frame::frame_t decoded;

  auto truncated = frame;
  truncated.resize(truncated.size() - 1);
  EXPECT_FALSE(clipboard_frame::decode(view(truncated), decoded));

  auto lying = frame;
  lying[6] = 0x02;
  EXPECT_FALSE(clipboard_frame::decode(view(lying), decoded));
}

TEST(ClipboardFrameDecodeTest, OversizedFrameIsRejected) {
  const auto payload = make_payload(clipboard_frame::kMaxPayloadBytes);
  std::vector<std::uint8_t> frame;
  ASSERT_TRUE(clipboard_frame::encode(frame, clipboard_frame::kind_e::text, payload, 5));

  clipboard_frame::frame_t decoded;
  EXPECT_TRUE(clipboard_frame::decode(view(frame), decoded));

  std::vector<std::uint8_t> too_big(clipboard_frame::kMaxFrameBytes + 1, 0x01);
  too_big[6] = static_cast<std::uint8_t>(clipboard_frame::kMaxPayloadBytes);
  too_big[7] = static_cast<std::uint8_t>(clipboard_frame::kMaxPayloadBytes >> 8);
  EXPECT_FALSE(clipboard_frame::decode(view(too_big), decoded));
}

TEST(ClipboardFrameKindNameTest, EveryCategoryHasAStableName) {
  EXPECT_STREQ(clipboard_frame::kind_name(clipboard_frame::kind_e::text), "text");
  EXPECT_STREQ(clipboard_frame::kind_name(clipboard_frame::kind_e::png), "png");
  EXPECT_STREQ(clipboard_frame::kind_name(clipboard_frame::kind_e::ref), "ref");
  EXPECT_STREQ(clipboard_frame::kind_name(static_cast<clipboard_frame::kind_e>(0)), "unknown");
  EXPECT_STREQ(clipboard_frame::kind_name(static_cast<clipboard_frame::kind_e>(255)), "unknown");
}

TEST(ClipboardEchoTokensTest, IssuedAndReceivedTokensAreRecognised) {
  clipboard_frame::echo_tokens_t echoes;

  EXPECT_FALSE(echoes.is_echo(0x1234));
  echoes.remember(0x1234);
  EXPECT_TRUE(echoes.is_echo(0x1234));

  std::default_random_engine engine {0x5EED};
  const std::uint32_t token = echoes.issue(engine);

  EXPECT_TRUE(echoes.is_echo(token));
  EXPECT_EQ(echoes.size(), 2U);
}

TEST(ClipboardEchoTokensTest, OldestTokenIsEvictedAtCapacity) {
  clipboard_frame::echo_tokens_t echoes {3};

  echoes.remember(1);
  echoes.remember(2);
  echoes.remember(3);
  echoes.remember(4);

  EXPECT_FALSE(echoes.is_echo(1));
  EXPECT_TRUE(echoes.is_echo(2));
  EXPECT_TRUE(echoes.is_echo(4));
  EXPECT_EQ(echoes.size(), 3U);
}

TEST(ClipboardEchoTokensTest, ClearForgetsEveryToken) {
  clipboard_frame::echo_tokens_t echoes {2};
  std::default_random_engine engine {1};

  echoes.remember(10);
  echoes.issue(engine);
  ASSERT_GT(echoes.size(), 0U);

  echoes.clear();

  EXPECT_EQ(echoes.size(), 0U);
  EXPECT_FALSE(echoes.is_echo(10));
}

TEST(ClipboardEchoTokensTest, ZeroIsNeverAnEcho) {
  clipboard_frame::echo_tokens_t echoes;

  // A client that supplies no token sends zero for every item. Remembering it made
  // the first item classify every later one as an echo, so only the first was ever
  // accepted.
  echoes.remember(0);

  EXPECT_FALSE(echoes.is_echo(0));
  EXPECT_EQ(echoes.size(), 0U);
}

TEST(ClipboardEchoTokensTest, RepeatedZeroTokensAreEachAccepted) {
  clipboard_frame::echo_tokens_t echoes;
  std::default_random_engine engine {7};

  // The first item is accepted and remembered; a client that sends no token sends
  // zero again for the next one, and that must not be mistaken for the first.
  EXPECT_FALSE(echoes.is_echo(0));
  echoes.remember(0);

  EXPECT_FALSE(echoes.is_echo(0));
  echoes.remember(0);

  EXPECT_FALSE(echoes.is_echo(0));
  EXPECT_EQ(echoes.size(), 0U);
}

TEST(ClipboardEchoTokensTest, IssuedTokensAreNeverZero) {
  clipboard_frame::echo_tokens_t echoes;
  const std::array<std::uint32_t, 4> seeds {0, 1, 0x5EED, 0xFFFFFF};

  for (const std::uint32_t seed : seeds) {
    std::default_random_engine engine {seed};

    for (int attempt = 0; attempt < 32; ++attempt) {
      EXPECT_NE(echoes.issue(engine), 0U) << "seed " << seed << " attempt " << attempt;
    }
  }
}

TEST(ClipboardEchoTokensTest, ANonZeroEchoIsStillRecognised) {
  clipboard_frame::echo_tokens_t echoes;

  // Zero being free does not weaken the check for tokens that do carry meaning.
  const std::uint32_t token = 0x1234ABCD;
  echoes.remember(token);

  EXPECT_TRUE(echoes.is_echo(token));
  EXPECT_FALSE(echoes.is_echo(0));
}
