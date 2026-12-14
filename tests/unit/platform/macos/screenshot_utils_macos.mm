/**
 * @file tests/unit/platform/macos/screenshot_utils_macos.mm
 * @brief Native macOS screenshot capture and cropping helpers for tray tests.
 */

// test includes
#include "screenshot_utils.h"

// standard includes
#include <chrono>
#include <cstdlib>
#include <iostream>
#include <string>
#include <thread>

// lib includes
#include <CoreFoundation/CoreFoundation.h>
#include <CoreGraphics/CoreGraphics.h>
#include <ImageIO/ImageIO.h>
#include <lizardbyte/common/env.h>

namespace {
  /**
   * @brief Determine whether CI debug mode requests keeping the full-screen capture.
   *
   * @return True when running on GitHub Actions with `RUNNER_DEBUG=1`.
   */
  bool capture_full_screen() {
    return lizardbyte::common::is_github_actions() && lizardbyte::common::get_env("RUNNER_DEBUG") == "1";
  }

  /**
   * @brief Quote a filesystem path for safe passage to a POSIX shell command.
   *
   * @param path Filesystem path to quote.
   * @return Double-quoted path string with embedded double quotes escaped.
   */
  std::string quote_shell_path(const std::filesystem::path &path) {
    const std::string input = path.string();
    std::string output;
    output.reserve(input.size() + 2);
    output.push_back('"');
    for (const char ch : input) {
      if (ch == '"') {
        output.append(R"(\")");
      } else {
        output.push_back(ch);
      }
    }
    output.push_back('"');
    return output;
  }

  /**
   * @brief Crop a captured PNG screenshot in place to its top-right quadrant.
   *
   * @param file Path to the PNG screenshot to crop and overwrite.
   * @return True when the cropped PNG was written successfully.
   */
  bool crop_to_top_right_quadrant(const std::filesystem::path &file) {
    const std::string pathStr = file.string();
    CFURLRef url = CFURLCreateFromFileSystemRepresentation(
      kCFAllocatorDefault,
      reinterpret_cast<const UInt8 *>(pathStr.c_str()),
      static_cast<CFIndex>(pathStr.size()),
      false
    );
    if (url == nullptr) {
      std::cerr << "Failed to create CFURL for " << file << '\n';
      return false;
    }

    CGImageSourceRef source = CGImageSourceCreateWithURL(url, nullptr);
    if (source == nullptr) {
      CFRelease(url);
      std::cerr << "Failed to open screenshot " << file << '\n';
      return false;
    }

    CGImageRef image = CGImageSourceCreateImageAtIndex(source, 0, nullptr);
    CFRelease(source);
    if (image == nullptr) {
      CFRelease(url);
      std::cerr << "Failed to decode screenshot " << file << '\n';
      return false;
    }

    const size_t fullWidth = CGImageGetWidth(image);
    const size_t fullHeight = CGImageGetHeight(image);
    if (fullWidth < 2 || fullHeight < 2) {
      CGImageRelease(image);
      CFRelease(url);
      std::cerr << "Screenshot dimensions invalid" << '\n';
      return false;
    }

    const size_t width = fullWidth / 2;
    const size_t height = fullHeight / 2;
    const CGRect cropRect = CGRectMake(
      static_cast<CGFloat>(fullWidth - width),
      0.0,
      static_cast<CGFloat>(width),
      static_cast<CGFloat>(height)
    );

    CGImageRef cropped = CGImageCreateWithImageInRect(image, cropRect);
    CGImageRelease(image);
    if (cropped == nullptr) {
      CFRelease(url);
      std::cerr << "Failed to crop " << file << '\n';
      return false;
    }

    CGImageDestinationRef destination = CGImageDestinationCreateWithURL(url, CFSTR("public.png"), 1, nullptr);
    CFRelease(url);
    if (destination == nullptr) {
      CGImageRelease(cropped);
      std::cerr << "Failed to create PNG destination for " << file << '\n';
      return false;
    }

    CGImageDestinationAddImage(destination, cropped, nullptr);
    const bool finalized = CGImageDestinationFinalize(destination);
    CFRelease(destination);
    CGImageRelease(cropped);

    if (!finalized) {
      std::cerr << "Failed to crop " << file << '\n';
      return false;
    }
    return true;
  }
}  // namespace

namespace screenshot {

  /**
   * @brief Holds shared screenshot output directory state across calls.
   */
  class ScreenshotState {
  public:
    /**
     * @brief Access the mutable screenshot output directory path.
     *
     * @return Reference to the configured screenshot directory path.
     */
    static std::filesystem::path &outputRoot() {
      return outputRoot_;
    }

  private:
    inline static std::filesystem::path outputRoot_;  ///< Directory where captured PNGs are stored.
  };

  /**
   * @brief Initialize the screenshot output directory under `rootDir`.
   *
   * @param rootDir Base test directory inside which `screenshots` is created.
   */
  void initialize(const std::filesystem::path &rootDir) {
    ScreenshotState::outputRoot() = rootDir / "screenshots";
    std::error_code ec;
    std::filesystem::create_directories(ScreenshotState::outputRoot(), ec);
  }

  /**
   * @brief Return the configured screenshot output directory.
   *
   * @return Path to the screenshot output directory.
   */
  std::filesystem::path output_root() {
    return ScreenshotState::outputRoot();
  }

  /**
   * @brief Check whether screenshot capture is supported on macOS.
   *
   * @param reason Optional output string for an unavailability reason (unused on macOS).
   * @return Always true on macOS.
   */
  bool is_available([[maybe_unused]] std::string *reason) {
    return true;
  }

  /**
   * @brief Capture a screenshot and save it as `<name>.png` in the output directory.
   *
   * @param name Base filename (without extension) for the saved PNG.
   * @param options Capture options (currently unused).
   * @return True when capture and optional quadrant cropping succeed.
   */
  bool capture(const std::string &name, [[maybe_unused]] const Options &options) {
    // Add a delay to allow UI elements to render before capturing
    std::this_thread::sleep_for(std::chrono::milliseconds(500));

    if (ScreenshotState::outputRoot().empty()) {
      return false;
    }
    const auto file = ScreenshotState::outputRoot() / (name + ".png");

    const std::string cmd = "screencapture -x " + quote_shell_path(file);
    if (std::system(cmd.c_str()) != 0) {
      return false;
    }
    return capture_full_screen() || crop_to_top_right_quadrant(file);
  }

}  // namespace screenshot
