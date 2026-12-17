/**
 * @file src/platform/macos/virtual_mic.mm
 * @brief Host-side bridge from `mic_stream::consumer_t` to the macOS virtual microphone POSIX shared-memory ring.
 */

// standard includes
#include <array>
#include <atomic>
#include <cerrno>
#include <cstdint>
#include <cstring>
#include <fcntl.h>
#include <filesystem>
#include <ios>
#include <mach-o/dyld.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <system_error>
#include <unistd.h>
#include <utility>

// lib includes
#import <AppKit/AppKit.h>
#import <Foundation/Foundation.h>

// local includes
#include "src/logging.h"
#include "src/platform/macos/virtual_mic.h"
#include "src/system_tray.h"

namespace {
  namespace fs = std::filesystem;

  /**
   * @brief Read `CFBundleVersion` from a bundle's `Contents/Info.plist`.
   *
   * @param bundle_path Path to the `.driver` bundle directory.
   * @return Bundle version string, or empty if unavailable.
   */
  std::string read_bundle_version(const fs::path &bundle_path) {
    @autoreleasepool {
      const fs::path plist_path = bundle_path / "Contents" / "Info.plist";
      NSString *ns_path = [NSString stringWithUTF8String:plist_path.c_str()];
      if (!ns_path) {
        return {};
      }
      NSDictionary *dict = [NSDictionary dictionaryWithContentsOfFile:ns_path];
      if (!dict) {
        return {};
      }
      id version = dict[@"CFBundleVersion"];
      if (![version isKindOfClass:[NSString class]]) {
        return {};
      }
      const char *utf8 = [(NSString *) version UTF8String];
      return utf8 ? std::string(utf8) : std::string();
    }
  }

  /**
   * @brief Escape a string for safe embedding inside single-quoted POSIX shell arguments.
   *
   * @param value Raw string to escape.
   * @return Shell-escaped single-quoted string.
   */
  std::string shell_quote(std::string_view value) {
    std::string out {"'"};
    for (const char ch : value) {
      if (ch == '\'') {
        out += "'\\''";
      } else {
        out.push_back(ch);
      }
    }
    out.push_back('\'');
    return out;
  }

  /**
   * @brief Escape a string for embedding inside an AppleScript double-quoted string literal.
   *
   * @param value Raw string to escape.
   * @return Escaped string without outer quotes.
   */
  std::string applescript_escape(std::string_view value) {
    std::string out;
    out.reserve(value.size());
    for (const char ch : value) {
      if (ch == '\\' || ch == '"') {
        out.push_back('\\');
      }
      out.push_back(ch);
    }
    return out;
  }

  /**
   * @brief Execute a shell command with macOS administrator privileges via `NSAppleScript`.
   *
   * @param shell_cmd Shell command to pass to `do shell script ... with administrator privileges`.
   * @return True if execution succeeded.
   */
  bool run_admin_shell_script(std::string_view shell_cmd) {
    @autoreleasepool {
      const std::string source = "do shell script \"" + applescript_escape(shell_cmd) + "\" with administrator privileges";
      NSString *ns_source = [NSString stringWithUTF8String:source.c_str()];
      NSAppleScript *script = [[NSAppleScript alloc] initWithSource:ns_source];
      NSDictionary *error_info = nil;
      NSAppleEventDescriptor *result = [script executeAndReturnError:&error_info];
      if (!result) {
        NSString *err_msg = error_info[NSAppleScriptErrorMessage];
        NSNumber *err_num = error_info[NSAppleScriptErrorNumber];
        BOOST_LOG(warning) << "virtual_mic: admin script failed ("
                           << (err_num ? [err_num intValue] : 0) << "): "
                           << (err_msg ? [err_msg UTF8String] : "unknown error");
        return false;
      }
      return true;
    }
  }
}  // namespace

namespace platf::macos {

  virtual_mic_t::virtual_mic_t(std::string shm_name):
      shm_name_(std::move(shm_name)) {}

  virtual_mic_t::~virtual_mic_t() {
    stop();
  }

  bool virtual_mic_t::start() {
    if (layout_ != nullptr) {
      return true;
    }

    constexpr auto required_size = static_cast<off_t>(sizeof(shm_layout_t));
    int fd = ::shm_open(shm_name_.c_str(), O_RDWR, 0666);
    if (fd >= 0) {
      // Keep any object at least as large as the layout, which is the check the HAL plug-in already
      // makes. Darwin rounds a POSIX shm object up to a page multiple, so a valid object reports more
      // than `required_size`; unlinking it would strand the plug-in on the previous object and it would
      // keep serving silence while this process wrote to a new one.
      struct stat st {};
      const bool stat_ok = ::fstat(fd, &st) == 0;
      if (!stat_ok || (st.st_size != 0 && st.st_size < required_size) || (st.st_mode & 0066) != 0066) {
        if (stat_ok) {
          BOOST_LOG(warning) << "virtual_mic: " << shm_name_ << " is not usable (" << st.st_size << " of "
                             << required_size << " bytes, mode " << std::oct << (st.st_mode & 0777) << std::dec
                             << "); replacing it strands a plug-in still mapped to the old object";
        } else {
          BOOST_LOG(warning) << "virtual_mic: fstat(" << shm_name_ << ") failed: " << std::strerror(errno)
                             << "; replacing the object";
        }

        ::close(fd);
        fd = -1;
        ::shm_unlink(shm_name_.c_str());
      }
    }

    if (fd < 0) {
      // Clear umask briefly so _coreaudiod (uid 202) gets read/write access to update read_index
      // (fchmod on POSIX shm descriptors returns EINVAL on macOS).
      const mode_t prev_umask = ::umask(0);
      fd = ::shm_open(shm_name_.c_str(), O_CREAT | O_EXCL | O_RDWR, 0666);
      ::umask(prev_umask);
      if (fd < 0 && errno == EEXIST) {
        fd = ::shm_open(shm_name_.c_str(), O_RDWR, 0666);
      }
      if (fd < 0) {
        BOOST_LOG(error) << "virtual_mic: shm_open(" << shm_name_ << ") failed: " << std::strerror(errno);
        return false;
      }
    }

    struct stat st {};
    if (::fstat(fd, &st) != 0) {
      BOOST_LOG(error) << "virtual_mic: fstat(" << shm_name_ << ") failed: " << std::strerror(errno);
      ::close(fd);
      return false;
    }

    // macOS returns EINVAL if ftruncate is called on an already-sized POSIX shm object.
    if (st.st_size == 0 && ::ftruncate(fd, required_size) != 0) {
      BOOST_LOG(error) << "virtual_mic: ftruncate(" << shm_name_ << ") failed: " << std::strerror(errno);
      ::close(fd);
      return false;
    }

    void *mapped = ::mmap(nullptr, sizeof(shm_layout_t), PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    ::close(fd);

    if (mapped == MAP_FAILED) {
      BOOST_LOG(error) << "virtual_mic: mmap(" << shm_name_ << ") failed: " << std::strerror(errno);
      return false;
    }

    layout_ = static_cast<shm_layout_t *>(mapped);
    layout_->magic = k_shm_magic;
    layout_->version = k_shm_version;
    layout_->ring.init();
    return true;
  }

  void virtual_mic_t::stop() {
    if (layout_ == nullptr) {
      return;
    }

    layout_->ring.active.store(0U, std::memory_order_release);
    layout_->ring.write_index.store(0U, std::memory_order_release);
    layout_->ring.read_index.store(0U, std::memory_order_release);

    ::munmap(layout_, sizeof(shm_layout_t));
    layout_ = nullptr;
  }

  void virtual_mic_t::on_audio_frame(std::span<const std::int16_t> frame) {
    on_mic_frame(frame);
  }

  void virtual_mic_t::on_mic_frame(std::span<const std::int16_t> samples) {
    if (layout_ == nullptr) {
      return;
    }

    layout_->ring.active.store(1U, std::memory_order_release);
    (void) layout_->ring.write(samples);
  }

  void virtual_mic_t::set_active(bool active) {
    if (layout_ == nullptr) {
      return;
    }

    layout_->ring.active.store(active ? 1U : 0U, std::memory_order_release);
    if (!active) {
      // The receiver has stopped writing at broadcast teardown. Discard any
      // unread tail before a new broadcast can reactivate this same ring.
      const auto end = layout_->ring.write_index.load(std::memory_order_acquire);
      layout_->ring.read_index.store(end, std::memory_order_release);
    }
  }

  bool virtual_mic_t::is_started() const noexcept {
    return layout_ != nullptr;
  }

  const std::string &virtual_mic_t::shm_name() const noexcept {
    return shm_name_;
  }

  shm_layout_t *virtual_mic_t::layout() noexcept {
    return layout_;
  }

  const shm_layout_t *virtual_mic_t::layout() const noexcept {
    return layout_;
  }

  bool virtual_mic_t::is_driver_installed() noexcept {
    std::error_code ec;
    return std::filesystem::exists(k_driver_bundle_path, ec);
  }

  std::string bundled_driver_path() {
    std::error_code ec;
    @autoreleasepool {
      NSString *bundle_path = [[NSBundle mainBundle] bundlePath];
      if (bundle_path) {
        const fs::path candidate = fs::path([bundle_path UTF8String]) / "Contents" / "Library" / "Audio" / "Plug-Ins" / "HAL" / "LumaxMic.driver";
        if (fs::exists(candidate, ec)) {
          return candidate.string();
        }
      }
    }

    std::array<char, 4096> exe_buf {};
    uint32_t exe_size = static_cast<uint32_t>(exe_buf.size());
    if (::_NSGetExecutablePath(exe_buf.data(), &exe_size) == 0) {
      const fs::path exe_dir = fs::weakly_canonical(fs::path(exe_buf.data()), ec).parent_path();
      if (!exe_dir.empty()) {
        const fs::path in_bundle = exe_dir.parent_path() / "Library" / "Audio" / "Plug-Ins" / "HAL" / "LumaxMic.driver";
        if (fs::exists(in_bundle, ec)) {
          return in_bundle.string();
        }
        const fs::path beside_exe = exe_dir / "LumaxMic.driver";
        if (fs::exists(beside_exe, ec)) {
          return beside_exe.string();
        }
      }
    }

    return {};
  }

  driver_state_e driver_state_for_paths(std::string_view installed_path, std::string_view bundled_path) {
    std::error_code ec;
    const fs::path installed {installed_path};
    if (!fs::exists(installed, ec)) {
      return driver_state_e::not_installed;
    }

    if (bundled_path.empty()) {
      return driver_state_e::installed;
    }

    const fs::path bundled {bundled_path};
    if (!fs::exists(bundled, ec)) {
      return driver_state_e::installed;
    }

    const std::string installed_ver = read_bundle_version(installed);
    const std::string bundled_ver = read_bundle_version(bundled);
    if (!installed_ver.empty() && !bundled_ver.empty() && installed_ver != bundled_ver) {
      return driver_state_e::update_available;
    }

    const fs::path installed_bin = installed / "Contents" / "MacOS" / "LumaxMic";
    const fs::path bundled_bin = bundled / "Contents" / "MacOS" / "LumaxMic";
    if (fs::exists(installed_bin, ec) && fs::exists(bundled_bin, ec)) {
      const auto installed_size = fs::file_size(installed_bin, ec);
      if (!ec) {
        const auto bundled_size = fs::file_size(bundled_bin, ec);
        if (!ec && installed_size != bundled_size) {
          return driver_state_e::update_available;
        }
      }
    }

    return driver_state_e::installed;
  }

  driver_state_e driver_state() {
    return driver_state_for_paths(k_driver_bundle_path, bundled_driver_path());
  }

  bool install_driver() {
    const std::string src = bundled_driver_path();
    if (src.empty()) {
      BOOST_LOG(error) << "virtual_mic: bundled LumaxMic.driver not found";
      return false;
    }

    const fs::path dst {k_driver_bundle_path};
    const std::string cmd = "mkdir -p " + shell_quote(dst.parent_path().string()) +
                            " && rm -rf " + shell_quote(dst.string()) +
                            " && /usr/bin/ditto " + shell_quote(src) + " " + shell_quote(dst.string()) +
                            " && killall -9 coreaudiod || true";
    if (!run_admin_shell_script(cmd)) {
      return false;
    }

    BOOST_LOG(info) << "virtual_mic: installed LumaxMic.driver and reloaded coreaudiod";
    return true;
  }

  bool uninstall_driver() {
    const std::string cmd = "rm -rf " + shell_quote(k_driver_bundle_path) +
                            " && killall -9 coreaudiod || true";
    if (!run_admin_shell_script(cmd)) {
      return false;
    }

    BOOST_LOG(info) << "virtual_mic: uninstalled LumaxMic.driver and reloaded coreaudiod";
    return true;
  }

  virtual_mic_t &host_virtual_mic() {
    static virtual_mic_t instance;
    return instance;
  }

  void deactivate_virtual_mic() {
    host_virtual_mic().set_active(false);
  }

  bool should_prompt_driver_update(driver_state_e state) noexcept {
    return state == driver_state_e::update_available;
  }

  void check_and_prompt_driver_update() {
    if (!should_prompt_driver_update(driver_state())) {
      return;
    }

#ifndef SUNSHINE_TESTS
    static std::atomic<bool> prompted {false};
    if (prompted.exchange(true)) {
      return;
    }

    BOOST_LOG(info) << "virtual_mic: installed LumaxMic.driver is outdated; prompting user to update";
    dispatch_async(dispatch_get_main_queue(), ^{
      @autoreleasepool {
        [NSApp activateIgnoringOtherApps:YES];
        NSAlert *alert = [[NSAlert alloc] init];
        alert.alertStyle = NSAlertStyleInformational;
        alert.messageText = @"Update LumaxMic Virtual Microphone";
        alert.informativeText = @"Lumax has been updated, and your installed LumaxMic audio driver needs to be updated and reloaded for microphone streaming to work.";
        [alert addButtonWithTitle:@"Update Now"];
        [alert addButtonWithTitle:@"Later"];

        if ([alert runModal] == NSAlertFirstButtonReturn) {
          dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{
            if (install_driver()) {
              system_tray::refresh_macos_virtual_devices();
            }
          });
        }
      }
    });
#endif
  }

}  // namespace platf::macos
