/**
 * @file src/platform/macos/virtual_display.mm
 * @brief CGVirtualDisplay-based virtual display management for macOS 14+.
 *
 * Manages virtual displays either through the persistent vd_helper LaunchAgent daemon
 * over a Unix domain socket or by spawning a per-session vd_helper subprocess.
 *
 * This file is compiled with ARC (-fobjc-arc). See macos.cmake.
 */

// standard includes
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <sstream>
#include <string>

// platform includes
#import <CoreGraphics/CoreGraphics.h>
#import <Foundation/Foundation.h>
#include <mach-o/dyld.h>
#include <pthread.h>
#include <signal.h>
#include <spawn.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <unistd.h>

// local includes
#include "lumax_version.h"
#include "src/config.h"
#include "src/platform/macos/vd_launchagent.h"
#include "virtual_display.h"

#ifndef PROJECT_VERSION_COMMIT
  #define PROJECT_VERSION_COMMIT "dev"
#endif

extern char **environ;

namespace {
  // State protected by mutex
  pthread_mutex_t vd_mutex = PTHREAD_MUTEX_INITIALIZER;
  pid_t vd_helper_pid = 0;
  uint32_t vd_display_id = 0;
  int vd_width = 0;
  int vd_height = 0;
  int vd_fps = 0;
  bool vd_hidpi = true;
  bool vd_reused = false;
  bool vd_kept_for_active = false;
  int vd_active_sessions = 0;

  /**
   * @brief Resolve the path to the `vd_helper` binary beside the running executable.
   * @return Path to `vd_helper`, or nil if it cannot be determined.
   */
  NSString *helperPath() {
    NSString *mainExe = [[NSBundle mainBundle] executablePath];
    if (!mainExe) {
      char buf[4096];
      uint32_t size = sizeof(buf);
      if (_NSGetExecutablePath(buf, &size) == 0) {
        mainExe = [[NSString stringWithUTF8String:buf] stringByResolvingSymlinksInPath];
      }
    }
    if (!mainExe) {
      return nil;
    }
    NSString *dir = [mainExe stringByDeletingLastPathComponent];
    return [dir stringByAppendingPathComponent:@"vd_helper"];
  }

  /**
   * @brief Resolve the parent application bundle path (or executable directory fallback).
   * @return Path passed to `vd_helper --app` for uninstall/update watching.
   */
  std::string appBundlePath() {
    NSString *bundlePath = [[NSBundle mainBundle] bundlePath];
    if (bundlePath && bundlePath.length > 0) {
      return [bundlePath fileSystemRepresentation];
    }
    NSString *helper = helperPath();
    if (helper) {
      return [[helper stringByDeletingLastPathComponent] fileSystemRepresentation];
    }
    return {};
  }

  /**
   * @brief Send a single newline-terminated command to the `vd_helper` Unix socket and read one line back.
   * @param command Command line without trailing newline.
   * @param response Output response line without trailing CR/LF.
   * @param timeout_sec Socket send/receive timeout in seconds.
   * @return True if the socket was reachable and a non-empty response line was received.
   */
  bool send_daemon_command(const std::string &command, std::string &response, int timeout_sec = 5) {
    response.clear();
    const auto sock = platf::macos::vd_launchagent::socket_path();
    if (sock.empty()) {
      return false;
    }
    const std::string sock_str = sock.string();
    struct sockaddr_un addr {};
    if (sock_str.size() >= sizeof(addr.sun_path)) {
      return false;
    }

    const int fd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0) {
      return false;
    }

    int one = 1;
    setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof(one));
    struct timeval tv {};
    tv.tv_sec = timeout_sec;
    tv.tv_usec = 0;
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));

    addr.sun_family = AF_UNIX;
    std::strncpy(addr.sun_path, sock_str.c_str(), sizeof(addr.sun_path) - 1);

    if (connect(fd, reinterpret_cast<struct sockaddr *>(&addr), sizeof(addr)) != 0) {
      close(fd);
      return false;
    }

    const std::string payload = command + "\n";
    size_t sent = 0;
    while (sent < payload.size()) {
      const ssize_t n = write(fd, payload.data() + sent, payload.size() - sent);
      if (n > 0) {
        sent += static_cast<size_t>(n);
      } else if (n < 0 && errno == EINTR) {
        continue;
      } else {
        close(fd);
        return false;
      }
    }

    char buf[512];
    while (true) {
      const ssize_t n = read(fd, buf, sizeof(buf));
      if (n > 0) {
        response.append(buf, static_cast<size_t>(n));
        if (response.find('\n') != std::string::npos) {
          break;
        }
      } else if (n < 0 && errno == EINTR) {
        continue;
      } else {
        break;
      }
    }
    close(fd);

    while (!response.empty() && (response.back() == '\n' || response.back() == '\r')) {
      response.pop_back();
    }
    return !response.empty();
  }

  /**
   * @brief Query the daemon's current virtual display state via `STATUS`.
   * @param out_id Output display ID (0 if inactive).
   * @param out_w Output display width in pixels.
   * @param out_h Output display height in pixels.
   * @param out_fps Output display refresh rate in Hz.
   * @param out_is_main Output flag indicating whether the virtual display is currently main.
   * @return True if the daemon responded with a valid `OK` status line.
   */
  bool query_daemon_status(uint32_t &out_id, int &out_w, int &out_h, int &out_fps, bool &out_is_main) {
    std::string resp;
    if (!send_daemon_command("STATUS", resp, 3)) {
      return false;
    }
    std::istringstream is(resp);
    std::string tag;
    uint32_t id = 0;
    int w = 0;
    int h = 0;
    int fps = 0;
    int is_main_int = 0;
    if (!(is >> tag >> id >> w >> h >> fps >> is_main_int) || tag != "OK") {
      return false;
    }
    out_id = id;
    out_w = w;
    out_h = h;
    out_fps = fps;
    out_is_main = (is_main_int != 0);
    return true;
  }

  /**
   * @brief Query whether the reachable daemon binary matches the running Lumax build version.
   * @return True if `VERSION` returned `OK <LUMAX_VERSION>-<PROJECT_VERSION_COMMIT>`.
   */
  bool daemon_version_matches() {
    std::string resp;
    if (!send_daemon_command("VERSION", resp, 2)) {
      return false;
    }
    std::istringstream is(resp);
    std::string tag;
    std::string version;
    if (!(is >> tag >> version) || tag != "OK") {
      return false;
    }
    const std::string expected = std::string(LUMAX_VERSION) + "-" + PROJECT_VERSION_COMMIT;
    return version == expected;
  }

  /**
   * @brief Parse the display ID from an `ENSURE` response (`OK <displayID>`).
   * @param resp Raw response line from `vd_helper`.
   * @param out_id Output display ID on success.
   * @return True if the response starts with `OK` and contains a non-zero display ID.
   */
  bool parse_ensure_response(const std::string &resp, uint32_t &out_id) {
    std::istringstream is(resp);
    std::string tag;
    uint32_t id = 0;
    if (!(is >> tag >> id) || tag != "OK" || id == 0) {
      return false;
    }
    out_id = id;
    return true;
  }

  /**
   * @brief Poll until `vd_helper.sock` answers `STATUS` or the timeout expires.
   * @param max_wait_ms Maximum wait duration in milliseconds.
   * @return True if the daemon socket became reachable within the timeout.
   */
  bool wait_for_daemon_socket(int max_wait_ms = 2000) {
    const int step_ms = 100;
    const int attempts = max_wait_ms / step_ms;
    for (int i = 0; i < attempts; ++i) {
      uint32_t id = 0;
      int w = 0;
      int h = 0;
      int fps = 0;
      bool is_main = false;
      if (query_daemon_status(id, w, h, fps, is_main)) {
        return true;
      }
      usleep(step_ms * 1000);
    }
    return false;
  }

  /**
   * @brief Write the active virtual display ID to `/tmp/sunshine_vd_id` for helper scripts.
   * @param displayID Active CoreGraphics display ID.
   */
  void record_display_id_file(uint32_t displayID) {
    [@(displayID).stringValue writeToFile:@"/tmp/sunshine_vd_id" atomically:YES encoding:NSUTF8StringEncoding error:nil];
  }

  /**
   * @brief Log whether the parent process sees the newly created display in `CGGetActiveDisplayList`.
   * @param displayID CoreGraphics display ID to check.
   */
  void verify_parent_sees_display(uint32_t displayID) {
    CGDirectDisplayID activeDisplays[32];
    uint32_t displayCount = 0;
    if (CGGetActiveDisplayList(32, activeDisplays, &displayCount) == kCGErrorSuccess) {
      BOOL found = NO;
      for (uint32_t i = 0; i < displayCount; i++) {
        if (activeDisplays[i] == displayID) {
          found = YES;
          break;
        }
      }
      NSLog(@"[Sunshine] Parent sees display %u: %@ in CGGetActiveDisplayList (%u total)", displayID, found ? @"FOUND" : @"NOT found", displayCount);
    }
  }

  /**
   * @brief Terminate any legacy `posix_spawn`-managed `vd_helper` child and clear its state.
   *
   * Caller must hold `vd_mutex`.
   */
  void kill_legacy_helper_locked() {
    if (vd_helper_pid > 0) {
      const uint32_t old_id = vd_display_id;
      const pid_t old_pid = vd_helper_pid;
      NSLog(@"[Sunshine] Destroying virtual display %u (killing vd_helper pid=%d)", old_id, old_pid);
      kill(old_pid, SIGTERM);
      int status = 0;
      for (int i = 0; i < 10; i++) {
        if (waitpid(old_pid, &status, WNOHANG) != 0) {
          break;
        }
        usleep(100000);
      }
      vd_helper_pid = 0;
      vd_display_id = 0;
      vd_width = 0;
      vd_height = 0;
      vd_fps = 0;
      vd_reused = false;
      vd_kept_for_active = false;
      vd_active_sessions = 0;
      NSLog(@"[Sunshine] Destroyed virtual display %u", old_id);
      [[NSFileManager defaultManager] removeItemAtPath:@"/tmp/sunshine_vd_id" error:nil];
    }
  }
}  // namespace

uint32_t virtual_display_create(int width, int height, int fps) {
  pthread_mutex_lock(&vd_mutex);
  vd_reused = false;
  vd_kept_for_active = false;

  platf::macos::vd_launchagent::save_last_mode(width, height, fps);
  platf::macos::vd_launchagent::save_hidpi(config::video.virtual_display_hidpi);

  const bool persistent = platf::macos::vd_launchagent::is_persistent_enabled();
  uint32_t d_id = 0;
  int d_w = 0;
  int d_h = 0;
  int d_fps = 0;
  bool d_is_main = false;
  bool daemon_reachable = query_daemon_status(d_id, d_w, d_h, d_fps, d_is_main);

  if (!daemon_reachable && persistent) {
    NSString *helper = helperPath();
    if (helper && [[NSFileManager defaultManager] isExecutableFileAtPath:helper]) {
      if (platf::macos::vd_launchagent::enable_persistent([helper fileSystemRepresentation], appBundlePath())) {
        if (wait_for_daemon_socket(2000)) {
          daemon_reachable = query_daemon_status(d_id, d_w, d_h, d_fps, d_is_main);
        }
      }
    }
  }

  if (daemon_reachable) {
    if (vd_helper_pid > 0) {
      kill_legacy_helper_locked();
    }

    if (d_id != 0 && d_w == width && d_h == height && d_fps == fps) {
      NSLog(@"[Sunshine] Reusing daemon virtual display %u (%dx%d@%dHz, is_main=%d)", d_id, width, height, fps, d_is_main ? 1 : 0);
      // Always send ENSURE so vd_helper promotes to main if needed and applies any HiDPI toggle live.
      std::string ensure_resp;
      send_daemon_command(
        "ENSURE " + std::to_string(width) + " " + std::to_string(height) + " " + std::to_string(fps) + " 1",
        ensure_resp,
        15
      );
      if (!d_is_main) {
        usleep(250000);
      }
      vd_reused = true;
      vd_display_id = d_id;
      vd_width = d_w;
      vd_height = d_h;
      vd_fps = d_fps;
      vd_hidpi = config::video.virtual_display_hidpi;
      record_display_id_file(d_id);
      pthread_mutex_unlock(&vd_mutex);
      return d_id;
    }

    if (d_id != 0 && vd_active_sessions > 0) {
      NSLog(
        @"[Sunshine] Keeping active daemon virtual display %u (%dx%d@%dHz) for %d active session(s) instead of switching to %dx%d@%dHz",
        d_id,
        d_w,
        d_h,
        d_fps,
        vd_active_sessions,
        width,
        height,
        fps
      );
      vd_reused = true;
      vd_kept_for_active = true;
      vd_display_id = d_id;
      vd_width = d_w;
      vd_height = d_h;
      vd_fps = d_fps;
      pthread_mutex_unlock(&vd_mutex);
      return d_id;
    }

    std::string ensure_resp;
    const std::string cmd =
      "ENSURE " + std::to_string(width) + " " + std::to_string(height) + " " + std::to_string(fps) + " 1";
    if (!send_daemon_command(cmd, ensure_resp, 15)) {
      NSLog(@"[Sunshine] Failed to send ENSURE to vd_helper daemon");
      pthread_mutex_unlock(&vd_mutex);
      return 0;
    }

    uint32_t new_id = 0;
    if (!parse_ensure_response(ensure_resp, new_id)) {
      NSLog(@"[Sunshine] vd_helper daemon ENSURE failed: %s", ensure_resp.c_str());
      pthread_mutex_unlock(&vd_mutex);
      return 0;
    }

    vd_display_id = new_id;
    vd_width = width;
    vd_height = height;
    vd_fps = fps;
    vd_hidpi = config::video.virtual_display_hidpi;
    NSLog(@"[Sunshine] Virtual display %u created via vd_helper daemon", new_id);
    record_display_id_file(new_id);
    verify_parent_sees_display(new_id);
    pthread_mutex_unlock(&vd_mutex);
    return new_id;
  }

  if (vd_helper_pid > 0 && vd_display_id != 0 && kill(vd_helper_pid, 0) == 0) {
    // Reuse existing persistent vd_helper if resolution, refresh rate, and HiDPI preference match
    if (vd_width == width && vd_height == height && vd_fps == fps && vd_hidpi == config::video.virtual_display_hidpi) {
      NSLog(@"[Sunshine] Reusing persistent virtual display %u (pid=%d, %dx%d@%dHz)", vd_display_id, vd_helper_pid, width, height, fps);
      kill(vd_helper_pid, SIGUSR1);
      usleep(250000);  // 250ms for WindowServer main-display swap
      vd_reused = true;
      uint32_t reused_id = vd_display_id;
      pthread_mutex_unlock(&vd_mutex);
      return reused_id;
    }

    // Protect an active streaming session from having its virtual display killed mid-stream
    if (vd_active_sessions > 0) {
      NSLog(
        @"[Sunshine] Keeping active virtual display %u (%dx%d@%dHz) for %d active session(s) instead of switching to %dx%d@%dHz",
        vd_display_id,
        vd_width,
        vd_height,
        vd_fps,
        vd_active_sessions,
        width,
        height,
        fps
      );
      vd_reused = true;
      vd_kept_for_active = true;
      uint32_t active_id = vd_display_id;
      pthread_mutex_unlock(&vd_mutex);
      return active_id;
    }
  }

  // Destroy existing display if resolution/fps changed or child exited
  if (vd_helper_pid > 0) {
    NSLog(@"[Sunshine] Killing existing vd_helper (pid=%d, display=%u) before creating new one", vd_helper_pid, vd_display_id);
    kill(vd_helper_pid, SIGTERM);
    int status;
    waitpid(vd_helper_pid, &status, 0);
    vd_helper_pid = 0;
    vd_display_id = 0;
    vd_width = 0;
    vd_height = 0;
    vd_fps = 0;
  }

  NSString *helper = helperPath();
  if (!helper) {
    NSLog(@"[Sunshine] Could not determine vd_helper path");
    pthread_mutex_unlock(&vd_mutex);
    return 0;
  }

  if (![[NSFileManager defaultManager] isExecutableFileAtPath:helper]) {
    NSLog(@"[Sunshine] vd_helper not found at: %@", helper);
    pthread_mutex_unlock(&vd_mutex);
    return 0;
  }

  NSLog(@"[Sunshine] Spawning vd_helper: %@ %d %d %d", helper, width, height, fps);

  // Set up pipe for reading displayID from child's stdout
  int pipefd[2];
  if (pipe(pipefd) != 0) {
    NSLog(@"[Sunshine] pipe() failed: %s", strerror(errno));
    pthread_mutex_unlock(&vd_mutex);
    return 0;
  }

  // Build argv
  char widthStr[16], heightStr[16], fpsStr[16];
  snprintf(widthStr, sizeof(widthStr), "%d", width);
  snprintf(heightStr, sizeof(heightStr), "%d", height);
  snprintf(fpsStr, sizeof(fpsStr), "%d", fps);

  const char *argv[] = {
    [helper fileSystemRepresentation],
    widthStr,
    heightStr,
    fpsStr,
    NULL
  };

  // Set up posix_spawn file actions: child's stdout -> pipe write end
  posix_spawn_file_actions_t actions;
  posix_spawn_file_actions_init(&actions);
  posix_spawn_file_actions_adddup2(&actions, pipefd[1], STDOUT_FILENO);
  posix_spawn_file_actions_addclose(&actions, pipefd[0]);
  posix_spawn_file_actions_addclose(&actions, pipefd[1]);

  pid_t pid;
  int err = posix_spawn(&pid, argv[0], &actions, NULL, (char *const *) argv, environ);
  posix_spawn_file_actions_destroy(&actions);

  // Close write end in parent
  close(pipefd[1]);

  if (err != 0) {
    NSLog(@"[Sunshine] posix_spawn failed: %s", strerror(err));
    close(pipefd[0]);
    pthread_mutex_unlock(&vd_mutex);
    return 0;
  }

  NSLog(@"[Sunshine] vd_helper spawned (pid=%d)", pid);

  // Read displayID from child's stdout (with timeout)
  char buf[64] = {0};
  ssize_t n = 0;
  fd_set readfds;
  struct timeval tv;
  tv.tv_sec = 10;
  tv.tv_usec = 0;
  FD_ZERO(&readfds);
  FD_SET(pipefd[0], &readfds);

  int sel = select(pipefd[0] + 1, &readfds, NULL, NULL, &tv);
  if (sel > 0) {
    n = read(pipefd[0], buf, sizeof(buf) - 1);
  }
  close(pipefd[0]);

  if (n <= 0) {
    NSLog(@"[Sunshine] vd_helper produced no output, killing");
    kill(pid, SIGTERM);
    waitpid(pid, NULL, 0);
    pthread_mutex_unlock(&vd_mutex);
    return 0;
  }

  uint32_t displayID = (uint32_t) strtoul(buf, NULL, 10);
  if (displayID == 0) {
    NSLog(@"[Sunshine] vd_helper returned displayID=0, killing");
    kill(pid, SIGTERM);
    waitpid(pid, NULL, 0);
    pthread_mutex_unlock(&vd_mutex);
    return 0;
  }

  vd_helper_pid = pid;
  vd_display_id = displayID;
  vd_width = width;
  vd_height = height;
  vd_fps = fps;
  vd_hidpi = config::video.virtual_display_hidpi;

  NSLog(@"[Sunshine] Virtual display %u created via vd_helper (pid=%d)", displayID, pid);

  record_display_id_file(displayID);
  verify_parent_sees_display(displayID);

  pthread_mutex_unlock(&vd_mutex);
  return displayID;
}

void virtual_display_mark_active(void) {
  pthread_mutex_lock(&vd_mutex);
  if ((vd_helper_pid > 0 && kill(vd_helper_pid, 0) == 0) || (vd_helper_pid == 0 && vd_display_id != 0)) {
    ++vd_active_sessions;
  }
  pthread_mutex_unlock(&vd_mutex);
}

void virtual_display_deactivate(void) {
  pthread_mutex_lock(&vd_mutex);

  if (vd_active_sessions > 0) {
    --vd_active_sessions;
  }
  if (vd_active_sessions == 0) {
    if (vd_helper_pid > 0 && kill(vd_helper_pid, 0) == 0) {
      NSLog(@"[Sunshine] Deactivating virtual display %u (keeping vd_helper pid=%d alive)", vd_display_id, vd_helper_pid);
      kill(vd_helper_pid, SIGUSR2);
    } else if (vd_display_id != 0) {
      if (platf::macos::vd_launchagent::is_persistent_enabled() && platf::macos::vd_launchagent::load_keep_main()) {
        NSLog(@"[Sunshine] Keeping persistent virtual display %u as main display", vd_display_id);
      } else {
        NSLog(@"[Sunshine] Deactivating daemon virtual display %u (restoring main display)", vd_display_id);
        std::string resp;
        send_daemon_command("SET_MAIN 0", resp, 3);
      }
    }
  }

  pthread_mutex_unlock(&vd_mutex);
}

void virtual_display_destroy(void) {
  pthread_mutex_lock(&vd_mutex);

  if (platf::macos::vd_launchagent::is_persistent_enabled()) {
    const bool keep_main = platf::macos::vd_launchagent::load_keep_main();
    if (keep_main) {
      uint32_t d_id = 0;
      int d_w = 0;
      int d_h = 0;
      int d_fps = 0;
      bool d_is_main = false;
      if (query_daemon_status(d_id, d_w, d_h, d_fps, d_is_main)) {
        NSLog(@"[Sunshine] Persistent virtual display %u kept alive as main display", vd_display_id);
        vd_active_sessions = 0;
        vd_reused = false;
        vd_kept_for_active = false;
        pthread_mutex_unlock(&vd_mutex);
        return;
      }
    } else {
      std::string resp;
      if (send_daemon_command("SET_MAIN 0", resp, 3)) {
        NSLog(@"[Sunshine] Persistent virtual display %u kept alive in extended mode", vd_display_id);
        vd_active_sessions = 0;
        vd_reused = false;
        vd_kept_for_active = false;
        pthread_mutex_unlock(&vd_mutex);
        return;
      }
    }
  }

  kill_legacy_helper_locked();

  std::string resp;
  if (send_daemon_command("DESTROY", resp, 3)) {
    NSLog(@"[Sunshine] Sent DESTROY to vd_helper daemon");
  }
  vd_display_id = 0;
  vd_width = 0;
  vd_height = 0;
  vd_fps = 0;
  vd_reused = false;
  vd_kept_for_active = false;
  vd_active_sessions = 0;
  [[NSFileManager defaultManager] removeItemAtPath:@"/tmp/sunshine_vd_id" error:nil];

  pthread_mutex_unlock(&vd_mutex);
}

bool virtual_display_was_reused(void) {
  pthread_mutex_lock(&vd_mutex);
  bool result = vd_reused;
  pthread_mutex_unlock(&vd_mutex);
  return result;
}

bool virtual_display_kept_for_active_session(void) {
  pthread_mutex_lock(&vd_mutex);
  bool result = vd_kept_for_active;
  pthread_mutex_unlock(&vd_mutex);
  return result;
}

void virtual_display_get_active_mode(int *width, int *height, int *fps) {
  pthread_mutex_lock(&vd_mutex);
  if (width) {
    *width = vd_width;
  }
  if (height) {
    *height = vd_height;
  }
  if (fps) {
    *fps = vd_fps;
  }
  pthread_mutex_unlock(&vd_mutex);
}

uint32_t virtual_display_get_id(void) {
  pthread_mutex_lock(&vd_mutex);
  uint32_t result = vd_display_id;
  pthread_mutex_unlock(&vd_mutex);
  return result;
}

virtual_display_status_t virtual_display_get_status(void) {
  virtual_display_status_t status {};
  status.persistent = platf::macos::vd_launchagent::is_persistent_enabled();
  status.keep_main = platf::macos::vd_launchagent::load_keep_main();

  pthread_mutex_lock(&vd_mutex);
  uint32_t d_id = 0;
  int d_w = 0;
  int d_h = 0;
  int d_fps = 0;
  bool d_is_main = false;
  if (query_daemon_status(d_id, d_w, d_h, d_fps, d_is_main)) {
    status.display_id = d_id;
    status.active = (d_id != 0);
    status.width = d_w;
    status.height = d_h;
    status.fps = d_fps;
    status.is_main = d_is_main;
  } else if (vd_helper_pid > 0 && vd_display_id != 0 && kill(vd_helper_pid, 0) == 0) {
    status.active = true;
    status.display_id = vd_display_id;
    status.width = vd_width;
    status.height = vd_height;
    status.fps = vd_fps;
    status.is_main = (CGMainDisplayID() == vd_display_id);
  }
  pthread_mutex_unlock(&vd_mutex);
  return status;
}

bool virtual_display_set_persistent(bool enabled) {
  pthread_mutex_lock(&vd_mutex);

  if (enabled) {
    kill_legacy_helper_locked();
    platf::macos::vd_launchagent::save_hidpi(config::video.virtual_display_hidpi);

    NSString *helper = helperPath();
    if (!helper || ![[NSFileManager defaultManager] isExecutableFileAtPath:helper]) {
      NSLog(@"[Sunshine] Cannot enable persistent virtual display: vd_helper not found");
      pthread_mutex_unlock(&vd_mutex);
      return false;
    }

    if (!platf::macos::vd_launchagent::enable_persistent([helper fileSystemRepresentation], appBundlePath())) {
      pthread_mutex_unlock(&vd_mutex);
      return false;
    }

    if (!wait_for_daemon_socket(2000)) {
      NSLog(@"[Sunshine] Timed out waiting for vd_helper daemon socket");
      pthread_mutex_unlock(&vd_mutex);
      return false;
    }

    const auto mode = platf::macos::vd_launchagent::load_last_mode();
    if (mode.valid()) {
      std::string ensure_resp;
      const std::string cmd =
        "ENSURE " + std::to_string(mode.width) + " " + std::to_string(mode.height) + " " + std::to_string(mode.fps) +
        (platf::macos::vd_launchagent::load_keep_main() ? " 1" : " 0");
      if (send_daemon_command(cmd, ensure_resp, 15)) {
        uint32_t new_id = 0;
        if (parse_ensure_response(ensure_resp, new_id)) {
          vd_display_id = new_id;
          vd_width = mode.width;
          vd_height = mode.height;
          vd_fps = mode.fps;
          vd_hidpi = config::video.virtual_display_hidpi;
          record_display_id_file(new_id);
        }
      }
    }

    pthread_mutex_unlock(&vd_mutex);
    return true;
  }

  std::string resp;
  send_daemon_command("DESTROY", resp, 3);
  const bool ok = platf::macos::vd_launchagent::disable_persistent();
  if (vd_helper_pid == 0) {
    vd_display_id = 0;
    vd_width = 0;
    vd_height = 0;
    vd_fps = 0;
    vd_reused = false;
    vd_kept_for_active = false;
    vd_active_sessions = 0;
    [[NSFileManager defaultManager] removeItemAtPath:@"/tmp/sunshine_vd_id" error:nil];
  }
  pthread_mutex_unlock(&vd_mutex);
  return ok;
}

bool virtual_display_set_keep_main(bool keep_main) {
  platf::macos::vd_launchagent::save_keep_main(keep_main);

  pthread_mutex_lock(&vd_mutex);
  if (vd_active_sessions == 0) {
    uint32_t d_id = 0;
    int d_w = 0;
    int d_h = 0;
    int d_fps = 0;
    bool d_is_main = false;
    if (query_daemon_status(d_id, d_w, d_h, d_fps, d_is_main) && d_id != 0) {
      std::string resp;
      const bool ok = send_daemon_command(keep_main ? "SET_MAIN 1" : "SET_MAIN 0", resp, 3);
      pthread_mutex_unlock(&vd_mutex);
      return ok;
    }
  }
  pthread_mutex_unlock(&vd_mutex);
  return true;
}

void virtual_display_disconnect(void) {
  pthread_mutex_lock(&vd_mutex);

  std::string resp;
  send_daemon_command("DESTROY", resp, 3);
  kill_legacy_helper_locked();

  vd_display_id = 0;
  vd_width = 0;
  vd_height = 0;
  vd_fps = 0;
  vd_reused = false;
  vd_kept_for_active = false;
  vd_active_sessions = 0;
  [[NSFileManager defaultManager] removeItemAtPath:@"/tmp/sunshine_vd_id" error:nil];

  pthread_mutex_unlock(&vd_mutex);
}

void virtual_display_ensure_persistent_on_startup(void) {
  platf::macos::vd_launchagent::save_hidpi(config::video.virtual_display_hidpi);

  if (!platf::macos::vd_launchagent::is_persistent_enabled()) {
    return;
  }

  pthread_mutex_lock(&vd_mutex);
  uint32_t d_id = 0;
  int d_w = 0;
  int d_h = 0;
  int d_fps = 0;
  bool d_is_main = false;
  bool reachable = query_daemon_status(d_id, d_w, d_h, d_fps, d_is_main);

  if (reachable && !daemon_version_matches()) {
    NSLog(@"[Sunshine] Persistent vd_helper version mismatch detected; reloading LaunchAgent with current helper");
    reachable = false;
  }

  if (!reachable) {
    NSString *helper = helperPath();
    if (helper && [[NSFileManager defaultManager] isExecutableFileAtPath:helper]) {
      if (platf::macos::vd_launchagent::enable_persistent([helper fileSystemRepresentation], appBundlePath())) {
        if (wait_for_daemon_socket(2000)) {
          reachable = query_daemon_status(d_id, d_w, d_h, d_fps, d_is_main);
        }
      }
    }
  }

  if (reachable) {
    if (d_id == 0) {
      if (platf::macos::vd_launchagent::load_active_state()) {
        const auto mode = platf::macos::vd_launchagent::load_last_mode();
        if (mode.valid()) {
          std::string ensure_resp;
          const std::string cmd =
            "ENSURE " + std::to_string(mode.width) + " " + std::to_string(mode.height) + " " + std::to_string(mode.fps) +
            (platf::macos::vd_launchagent::load_keep_main() ? " 1" : " 0");
          if (send_daemon_command(cmd, ensure_resp, 15)) {
            uint32_t new_id = 0;
            if (parse_ensure_response(ensure_resp, new_id)) {
              vd_display_id = new_id;
              vd_width = mode.width;
              vd_height = mode.height;
              vd_fps = mode.fps;
              vd_hidpi = config::video.virtual_display_hidpi;
              record_display_id_file(new_id);
            }
          }
        }
      }
    } else {
      // Sync HiDPI scale onto an already-running persistent display when config changed across restart.
      std::string ensure_resp;
      const std::string cmd =
        "ENSURE " + std::to_string(d_w) + " " + std::to_string(d_h) + " " + std::to_string(d_fps) +
        (d_is_main ? " 1" : " 0");
      send_daemon_command(cmd, ensure_resp, 15);
      vd_display_id = d_id;
      vd_width = d_w;
      vd_height = d_h;
      vd_fps = d_fps;
      vd_hidpi = config::video.virtual_display_hidpi;
    }
  }

  pthread_mutex_unlock(&vd_mutex);
}

void virtual_display_prepare_for_update(void) {
  if (!platf::macos::vd_launchagent::is_persistent_enabled()) {
    return;
  }
  pthread_mutex_lock(&vd_mutex);
  std::string resp;
  if (send_daemon_command("PREPARE_UPDATE", resp, 2)) {
    NSLog(@"[Sunshine] Notified persistent vd_helper of upcoming app update relaunch");
  }
  pthread_mutex_unlock(&vd_mutex);
}
