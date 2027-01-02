/**
 * @file tests/unit/platform/macos/test_clipboard_macos.mm
 * @brief Unit tests for src/platform/macos/clipboard_macos.mm.
 */

// Only compile these tests on macOS
#ifdef __APPLE__

  // test includes
  #include "../../../tests_common.h"

  // standard includes
  #include <algorithm>
  #include <filesystem>
  #include <fstream>

  // platform includes
  #import <AppKit/AppKit.h>

  // local includes
  #include <src/clipboard_sync.h>
  #include <src/platform/common.h>

namespace {
  /**
   * @brief Build image bytes with a distinguishable payload.
   *
   * @param size Number of bytes to produce.
   * @return Filled buffer.
   */
  std::vector<std::uint8_t> make_image(std::size_t size) {
    std::vector<std::uint8_t> bytes(size);
    for (std::size_t i = 0; i < size; ++i) {
      bytes[i] = static_cast<std::uint8_t>(i ^ 0x5A);
    }

    return bytes;
  }
}  // namespace

TEST(ClipboardReceiver, ChecksBytesKindAndPasteboardOwnershipAcrossTokens) {
  using enum clipboard_sync::write_result_e;
  clipboard_sync::receiver_t receiver;
  const std::vector<std::uint8_t> a {'A'};
  const std::vector<std::uint8_t> b {'B'};
  ASSERT_EQ(receiver.receive(false, a), applied);
  const auto first = platf::clipboard::change_count();
  EXPECT_EQ(receiver.receive(false, a), duplicate);
  EXPECT_EQ(receiver.receive(false, a, 1), duplicate);
  EXPECT_EQ(platf::clipboard::change_count(), first);
  EXPECT_EQ(receiver.receive(false, b, 2), applied);
  EXPECT_EQ(receiver.receive(false, a), applied);
  ASSERT_TRUE(platf::clipboard::write_text("local"));
  EXPECT_EQ(receiver.receive(false, a), applied);
  EXPECT_EQ(platf::clipboard::read_text(), "A");
  EXPECT_EQ(receiver.receive(true, a), applied);
  const auto image_count = platf::clipboard::change_count();
  EXPECT_EQ(receiver.receive(true, a), duplicate);
  EXPECT_EQ(platf::clipboard::change_count(), image_count);
  EXPECT_EQ(receiver.receive(false, a), applied);
  EXPECT_EQ(receiver.receive(false, {}), applied);
  EXPECT_EQ(receiver.receive(false, {}), duplicate);
}

TEST(ClipboardReceiver, FailedWritesRemainRetryable) {
  using enum clipboard_sync::write_result_e;
  clipboard_sync::receiver_t receiver;
  const std::vector<std::uint8_t> invalid {0xff};
  EXPECT_EQ(receiver.receive(false, invalid), failed);
  EXPECT_EQ(receiver.receive(false, invalid), failed);
  EXPECT_EQ(receiver.receive(true, {}), failed);
  EXPECT_EQ(receiver.receive(true, {}), failed);
}

TEST(ClipboardMacosTextTest, WrittenTextIsReadBackUnchanged) {
  const std::string text = "Lumax clipboard round trip 剪貼簿";

  ASSERT_TRUE(platf::clipboard::write_text(text));

  const auto read = platf::clipboard::read_text();
  ASSERT_TRUE(read.has_value());
  EXPECT_EQ(*read, text);
}

TEST(ClipboardMacosFileTest, CopiedFileUrlReadsBackNameAndBytes) {
  const auto path = std::filesystem::temp_directory_path() / "lumax-file-offer-test.txt";
  std::ofstream out {path};
  out << "file offer";
  out.close();
  NSPasteboard *pb = [NSPasteboard generalPasteboard];
  [pb clearContents];
  [pb writeObjects:@[[NSURL fileURLWithPath:[NSString stringWithUTF8String:path.string().c_str()]]]];

  const auto read = platf::clipboard::read_file();
  ASSERT_TRUE(read.has_value());
  EXPECT_EQ(read->first, "lumax-file-offer-test.txt");
  const std::string text {read->second.begin(), read->second.end()};
  EXPECT_EQ(text, "file offer");
}

TEST(ClipboardMacosFileTest, WriteFileUrlsExposesMultipleUrlsAndMarksEcho) {
  const auto first = std::filesystem::temp_directory_path() / "lumax-multi-url-1.txt";
  const auto second = std::filesystem::temp_directory_path() / "lumax-multi-url-2.txt";
  {
    std::ofstream out1 {first};
    out1 << "one";
    std::ofstream out2 {second};
    out2 << "two";
  }

  const std::vector<std::string> paths {first.string(), second.string()};
  const std::int64_t before = platf::clipboard::change_count();
  ASSERT_TRUE(platf::clipboard::write_file_urls(paths));

  const std::int64_t after = platf::clipboard::change_count();
  EXPECT_GT(after, before);
  EXPECT_TRUE(platf::clipboard::is_echo_change(after));

  NSPasteboard *pb = [NSPasteboard generalPasteboard];
  NSArray<NSURL *> *urls = [pb readObjectsForClasses:@[[NSURL class]] options:@{NSPasteboardURLReadingFileURLsOnlyKey: @YES}];
  ASSERT_EQ([urls count], 2U);
  EXPECT_EQ(std::string {[urls[0].path UTF8String]}, first.string());
  EXPECT_EQ(std::string {[urls[1].path UTF8String]}, second.string());
}

TEST(ClipboardMacosTextTest, WritingTextAdvancesTheChangeCountAndMarksTheWriteAsEcho) {
  const std::int64_t before = platf::clipboard::change_count();

  ASSERT_TRUE(platf::clipboard::write_text("echo probe"));

  const std::int64_t after = platf::clipboard::change_count();
  EXPECT_GT(after, before);
  EXPECT_TRUE(platf::clipboard::is_echo_change(after));
  EXPECT_FALSE(platf::clipboard::is_echo_change(before));
}

TEST(ClipboardMacosTextTest, EmptyTextIsWrittenAndReadBackAsEmpty) {
  ASSERT_TRUE(platf::clipboard::write_text(""));

  const auto read = platf::clipboard::read_text();
  ASSERT_TRUE(read.has_value());
  EXPECT_TRUE(read->empty());
}

TEST(ClipboardMacosImageTest, WrittenImageIsReadBackUnchanged) {
  const auto image = make_image(64);

  ASSERT_TRUE(platf::clipboard::write_image(image));

  const auto read = platf::clipboard::read_image();
  ASSERT_TRUE(read.has_value());
  EXPECT_EQ(*read, image);
}

TEST(ClipboardMacosImageTest, EmptyImageIsRejected) {
  EXPECT_FALSE(platf::clipboard::write_image({}));
}

TEST(ClipboardMacosImageTest, WritingTextReplacesAnImage) {
  const auto image = make_image(32);
  ASSERT_TRUE(platf::clipboard::write_image(image));
  ASSERT_TRUE(platf::clipboard::read_image().has_value());

  ASSERT_TRUE(platf::clipboard::write_text("text replaces image"));

  EXPECT_FALSE(platf::clipboard::read_image().has_value());

  const auto read = platf::clipboard::read_text();
  ASSERT_TRUE(read.has_value());
  EXPECT_EQ(*read, "text replaces image");
}

TEST(ClipboardMacosImageTest, WritingImageReplacesText) {
  ASSERT_TRUE(platf::clipboard::write_text("text before image"));
  ASSERT_TRUE(platf::clipboard::read_text().has_value());

  const auto image = make_image(16);
  ASSERT_TRUE(platf::clipboard::write_image(image));

  const auto read = platf::clipboard::read_image();
  ASSERT_TRUE(read.has_value());
  EXPECT_EQ(*read, image);
}

TEST(ClipboardMacosImageTest, TiffOnlyClipboardIsReadBackAsPng) {
  // A copied picture rarely declares PNG: macOS stores it as TIFF, so asking for
  // PNG alone reported no picture at all and the image never synced. The bytes
  // are built inline because an autoreleased object handed back across a helper's
  // autoreleasepool boundary was read as freed memory once.
  const std::filesystem::path source = std::filesystem::path {SUNSHINE_SOURCE_DIR} / "lumax.png";
  if (!std::filesystem::exists(source)) {
    GTEST_SKIP() << "the image fixture is missing";
  }

  NSData *png = [NSData dataWithContentsOfFile:@(source.string().c_str())];
  ASSERT_TRUE(png != nil);

  NSBitmapImageRep *rep = [NSBitmapImageRep imageRepWithData:png];
  ASSERT_TRUE(rep != nil);

  NSData *tiff = [rep representationUsingType:NSBitmapImageFileTypeTIFF properties:@ {}];
  ASSERT_TRUE(tiff != nil);

  NSPasteboard *pb = [NSPasteboard generalPasteboard];
  [pb clearContents];
  ASSERT_TRUE([pb setData:tiff forType:NSPasteboardTypeTIFF] == YES);

  EXPECT_FALSE([pb dataForType:NSPasteboardTypePNG] != nil);

  std::optional<std::vector<std::uint8_t>> read;
  try {
    read = platf::clipboard::read_image();
  } catch (const std::exception &e) {
    FAIL() << "read_image threw: " << e.what();
  } catch (...) {
    FAIL() << "read_image threw a non-std exception";
  }

  ASSERT_TRUE(read.has_value());
  ASSERT_GT(read->size(), 8U);

  // The wire format carries a PNG, so the bytes must be re-encoded.
  const std::uint8_t expected[8] = {0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A};
  EXPECT_TRUE(std::equal(std::begin(expected), std::end(expected), read->begin()));
}

TEST(ClipboardMacosImageTest, ClipboardHoldingBothImageAndTextReportsTheImage) {
  const std::filesystem::path source = std::filesystem::path {SUNSHINE_SOURCE_DIR} / "lumax.png";
  if (!std::filesystem::exists(source)) {
    GTEST_SKIP() << "the image fixture is missing";
  }

  NSData *png = [NSData dataWithContentsOfFile:@(source.string().c_str())];
  NSBitmapImageRep *rep = [NSBitmapImageRep imageRepWithData:png];
  NSData *tiff = [rep representationUsingType:NSBitmapImageFileTypeTIFF properties:@ {}];

  NSPasteboard *pb = [NSPasteboard generalPasteboard];
  [pb clearContents];
  [pb setData:tiff forType:NSPasteboardTypeTIFF];
  [pb setString:@"icon.png" forType:NSPasteboardTypeString];

  // The picture is decided before the text, so a copied picture is not reduced
  // to the text an application added as a fallback.
  ASSERT_TRUE(platf::clipboard::read_image().has_value());
  ASSERT_TRUE(platf::clipboard::read_text().has_value());
}

#endif
