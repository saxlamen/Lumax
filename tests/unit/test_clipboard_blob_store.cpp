/**
 * @file tests/unit/test_clipboard_blob_store.cpp
 * @brief Regression coverage for the out-of-band clipboard blob store.
 *
 * The store is process-wide, so assertions compare a blob against the identifier
 * it was minted with rather than against a fixed table, and tests that change the
 * limits restore them so later tests see production behaviour.
 */

// test includes
#include "../tests_common.h"

// standard includes
#include <regex>
#include <string>
#include <vector>

// local includes
#include <src/clipboard_blob_store.h>

namespace {
  /**
   * @brief Build a payload with a distinguishable pattern.
   *
   * @param size Number of bytes.
   * @param seed Offset added to each byte so payloads differ.
   * @return Filled payload.
   */
  std::vector<std::uint8_t> make_payload(std::size_t size, std::uint8_t seed = 0) {
    std::vector<std::uint8_t> bytes(size);
    for (std::size_t i = 0; i < size; ++i) {
      bytes[i] = static_cast<std::uint8_t>(seed + i);
    }

    return bytes;
  }
}  // namespace

class BlobStoreTest: public BaseTest {
protected:
  void SetUp() override {
    production_limits = clipboard_blob_store::limits();
  }

  void TearDown() override {
    clipboard_blob_store::set_limits(production_limits);
  }

protected:
  clipboard_blob_store::limits_t production_limits {};
};

TEST_F(BlobStoreTest, StoredBytesAreReadBackWithTheirMimeType) {
  const auto payload = make_payload(64, 3);

  const auto put = clipboard_blob_store::put(payload, "image/png");
  ASSERT_TRUE(put.ok);
  EXPECT_TRUE(put.err.empty());

  const auto get = clipboard_blob_store::get(put.id);
  ASSERT_TRUE(get.found);
  EXPECT_EQ(get.bytes, payload);
  EXPECT_EQ(get.mime, "image/png");
}

TEST_F(BlobStoreTest, IdentifierIsAVersionFourUuid) {
  const auto put = clipboard_blob_store::put(make_payload(8), "text/plain");
  ASSERT_TRUE(put.ok);

  const std::regex uuid_shape {
    R"([0-9a-f]{8}-[0-9a-f]{4}-4[0-9a-f]{3}-[89ab][0-9a-f]{3}-[0-9a-f]{12})"
  };

  EXPECT_EQ(put.id.size(), 36U);
  EXPECT_TRUE(std::regex_match(put.id, uuid_shape)) << put.id;
}

TEST_F(BlobStoreTest, PutWithIdReadsBackUnderTheChosenId) {
  const auto put = clipboard_blob_store::put_with_id(make_payload(8), "application/octet-stream", "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef");
  ASSERT_TRUE(put.ok);
  EXPECT_EQ(put.id, "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef");

  const auto get = clipboard_blob_store::get(put.id);
  ASSERT_TRUE(get.found);
  EXPECT_EQ(get.bytes.size(), 8U);
}

TEST_F(BlobStoreTest, UnknownIdentifierIsNotFound) {
  const auto get = clipboard_blob_store::get("00000000-0000-4000-8000-000000000000");

  EXPECT_FALSE(get.found);
  EXPECT_TRUE(get.bytes.empty());
  EXPECT_TRUE(get.mime.empty());
}

TEST_F(BlobStoreTest, PayloadOverTheBlobCapIsRejected) {
  clipboard_blob_store::limits_t limits = production_limits;
  limits.max_blob_bytes = 16;
  clipboard_blob_store::set_limits(limits);

  const auto put = clipboard_blob_store::put(make_payload(17), "image/png");

  EXPECT_FALSE(put.ok);
  EXPECT_EQ(put.err, "too_large");
  EXPECT_TRUE(put.id.empty());
}

TEST_F(BlobStoreTest, OldestBlobsAreEvictedToStayUnderTheStoreCap) {
  clipboard_blob_store::limits_t limits = production_limits;
  limits.max_store_bytes = 24;
  clipboard_blob_store::set_limits(limits);

  const auto first = clipboard_blob_store::put(make_payload(10, 1), "text/plain");
  const auto second = clipboard_blob_store::put(make_payload(10, 2), "text/plain");
  ASSERT_TRUE(first.ok);
  ASSERT_TRUE(second.ok);

  // 20 bytes are resident, so a third of the same size must evict the oldest.
  const auto third = clipboard_blob_store::put(make_payload(10, 3), "text/plain");
  ASSERT_TRUE(third.ok);

  EXPECT_FALSE(clipboard_blob_store::get(first.id).found);
  EXPECT_TRUE(clipboard_blob_store::get(second.id).found);
  EXPECT_TRUE(clipboard_blob_store::get(third.id).found);

  EXPECT_LE(clipboard_blob_store::stats().bytes, 24U);
}

TEST_F(BlobStoreTest, StatsTrackTheResidentBytes) {
  // Sweep first so the baseline holds only live blobs, otherwise a put that
  // reclaims an expired one would look like the count did not grow.
  clipboard_blob_store::sweep_expired();
  const auto before = clipboard_blob_store::stats();

  const auto put = clipboard_blob_store::put(make_payload(32, 9), "text/plain");
  ASSERT_TRUE(put.ok);

  const auto after = clipboard_blob_store::stats();
  EXPECT_EQ(after.entries, before.entries + 1);
  EXPECT_EQ(after.bytes, before.bytes + 32);
}

TEST_F(BlobStoreTest, ExpiredBlobsAreNotReadable) {
  clipboard_blob_store::sweep_expired();

  clipboard_blob_store::limits_t limits = production_limits;
  limits.ttl_seconds = 0;
  clipboard_blob_store::set_limits(limits);

  const auto put = clipboard_blob_store::put(make_payload(4), "text/plain");
  ASSERT_TRUE(put.ok);

  // The store is process-wide, so compare against a baseline taken before the
  // put rather than assuming the store was empty.
  const auto before = clipboard_blob_store::stats();
  const auto get = clipboard_blob_store::get(put.id);
  EXPECT_FALSE(get.found);

  // Reading sweeps what expired, so the count can only have gone down.
  const auto after = clipboard_blob_store::stats();
  EXPECT_LE(after.entries, before.entries);
}

TEST_F(BlobStoreTest, SweepingAnEmptyStoreIsHarmless) {
  clipboard_blob_store::sweep_expired();

  EXPECT_NO_THROW(clipboard_blob_store::sweep_expired());
}
