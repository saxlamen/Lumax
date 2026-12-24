/**
 * @file src/platform/macos/clipboard_macos.mm
 * @brief Native macOS NSPasteboard helpers for bidirectional clipboard sync.
 */
// standard includes
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

// platform includes
#import <AppKit/AppKit.h>
#import <Foundation/Foundation.h>

// local includes
#include "src/file_transfer.h"
#include "src/platform/common.h"

namespace platf::clipboard {
  namespace {
    std::atomic<std::int64_t> g_last_written_change_count {-1};

    /**
     * @brief Wrap raw bytes in an NSData without copying when possible.
     *
     * @param bytes Source bytes.
     * @return Bridged data, or nothing when the buffer is empty.
     */
    NSData *make_data(std::span<const std::uint8_t> bytes) {
      if (bytes.empty()) {
        return nil;
      }

      return [NSData dataWithBytes:bytes.data() length:bytes.size()];
    }

    /**
     * @brief Copy NSData bytes into a vector.
     *
     * @param data Source data.
     * @return The bytes, empty when the data is empty.
     */
    std::vector<std::uint8_t> to_bytes(NSData *data) {
      const auto length = [data length];
      std::vector<std::uint8_t> bytes(length);
      if (length > 0) {
        std::memcpy(bytes.data(), [data bytes], length);
      }

      return bytes;
    }

    /**
     * @brief Re-encode image bytes as PNG.
     *
     * The clipboard wire format carries a PNG for its image kind, while macOS
     * and most applications store a copied picture as TIFF, so the bytes have
     * to be converted rather than forwarded.
     *
     * @param data Image bytes in any format NSImage can read.
     * @return PNG bytes, or nothing when the image cannot be decoded.
     */
    std::optional<std::vector<std::uint8_t>> to_png(NSData *data) {
      @autoreleasepool {
        NSBitmapImageRep *rep = [NSBitmapImageRep imageRepWithData:data];
        if (!rep) {
          return std::nullopt;
        }

        NSData *png = [rep representationUsingType:NSBitmapImageFileTypePNG properties:@ {}];
        if (!png || [png length] == 0) {
          return std::nullopt;
        }

        return to_bytes(png);
      }
    }
  }  // namespace

  std::int64_t change_count() {
    @autoreleasepool {
      return static_cast<std::int64_t>([[NSPasteboard generalPasteboard] changeCount]);
    }
  }

  bool is_echo_change(std::int64_t current_count) {
    return current_count >= 0 && current_count == g_last_written_change_count.load(std::memory_order_relaxed);
  }

  std::optional<std::string> read_text() {
    @autoreleasepool {
      NSPasteboard *pb = [NSPasteboard generalPasteboard];
      NSString *str = [pb stringForType:NSPasteboardTypeString];
      if (!str) {
        return std::nullopt;
      }
      const char *utf8 = [str UTF8String];
      if (!utf8) {
        return std::nullopt;
      }
      return std::string(utf8);
    }
  }

  bool write_text(std::string_view text) {
    @autoreleasepool {
      NSString *str = [[NSString alloc] initWithBytes:text.data()
                                               length:text.size()
                                             encoding:NSUTF8StringEncoding];
      if (!str) {
        return false;
      }
      NSPasteboard *pb = [NSPasteboard generalPasteboard];
      [pb clearContents];
      const BOOL ok = [pb setString:str forType:NSPasteboardTypeString];
      if (ok) {
        g_last_written_change_count.store(static_cast<std::int64_t>([pb changeCount]), std::memory_order_relaxed);
      }
      return ok == YES;
    }
  }

  std::optional<std::pair<std::string, std::vector<std::uint8_t>>> read_file() {
    @autoreleasepool {
      NSPasteboard *pb = [NSPasteboard generalPasteboard];
      for (NSString *type in @[NSPasteboardTypeFileURL, @"public.file-url"]) {
        if (NSData *data = [pb dataForType:type]) {
          NSString *path = [[NSString alloc] initWithData:data encoding:NSUTF8StringEncoding];
          if (path && ![path isEqualToString:@""]) {
            NSURL *url = [NSURL URLWithString:path];
            if (url && [url isFileURL]) {
              NSData *bytes = [NSData dataWithContentsOfURL:url];
              if (bytes && [bytes length] > 0) {
                return std::pair {url.lastPathComponent.UTF8String ? std::string {url.lastPathComponent.UTF8String} : std::string {}, to_bytes(bytes)};
              }
            }
          }
        }
      }
      return std::nullopt;
    }
  }

  bool write_file_promise(std::string_view name) {
    @autoreleasepool {
      NSString *ns_name = [[NSString alloc] initWithBytes:name.data() length:name.size() encoding:NSUTF8StringEncoding];
      if (!ns_name) {
        return false;
      }
      NSPasteboard *pb = [NSPasteboard generalPasteboard];
      [pb clearContents];
      NSPasteboardItem *item = [[NSPasteboardItem alloc] init];
      [item setContentsProviderForType:NSPasteboardTypeFileURL
                               options:0
                         providerBlock:^(NSPasteboardType type, void (^completion)(NSData *_Nullable)) {
                           file_transfer::set_paste_seen();
                           const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(60);
                           while (file_transfer::destination().empty() && std::chrono::steady_clock::now() < deadline) {
                             std::this_thread::sleep_for(std::chrono::milliseconds(100));
                           }
                           const std::string dest = file_transfer::destination();
                           if (dest.empty()) {
                             completion(nil);
                             return;
                           }
                           completion([[NSURL fileURLWithPath:[NSString stringWithUTF8String:dest.c_str()]].absoluteString dataUsingEncoding:NSUTF8StringEncoding]);
                         }];
      return [pb writeItems:@[item]];
    }
  }

  bool write_file_url(std::string_view path) {
    @autoreleasepool {
      NSString *ns_path = [[NSString alloc] initWithBytes:path.data() length:path.size() encoding:NSUTF8StringEncoding];
      if (!ns_path) {
        return false;
      }
      NSPasteboard *pb = [NSPasteboard generalPasteboard];
      [pb clearContents];
      const BOOL ok = [pb writeObjects:@[[NSURL fileURLWithPath:ns_path]]];
      if (ok) {
        g_last_written_change_count.store(static_cast<std::int64_t>([pb changeCount]), std::memory_order_relaxed);
      }
      return ok == YES;
    }
  }

  std::optional<std::vector<std::uint8_t>> read_image() {
    @autoreleasepool {
      NSPasteboard *pb = [NSPasteboard generalPasteboard];

      // Asking for PNG alone reports no picture at all: a clipboard rarely
      // declares it, and macOS stores a copied image as TIFF. Measured on a
      // 4 MB picture, public.png was absent while public.tiff held it.
      if (NSData *png = [pb dataForType:NSPasteboardTypePNG]) {
        if ([png length] > 0) {
          return to_bytes(png);
        }
      }

      if (NSData *tiff = [pb dataForType:NSPasteboardTypeTIFF]) {
        if ([tiff length] > 0) {
          return to_png(tiff);
        }
      }

      return std::nullopt;
    }
  }

  bool write_image(std::span<const std::uint8_t> image) {
    @autoreleasepool {
      NSData *data = make_data(image);
      if (!data) {
        return false;
      }

      NSPasteboard *pb = [NSPasteboard generalPasteboard];
      [pb clearContents];
      const BOOL ok = [pb setData:data forType:NSPasteboardTypePNG];
      if (ok) {
        g_last_written_change_count.store(static_cast<std::int64_t>([pb changeCount]), std::memory_order_relaxed);
      }
      return ok == YES;
    }
  }

}  // namespace platf::clipboard
