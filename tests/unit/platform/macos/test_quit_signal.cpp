/**
 * @file tests/unit/platform/macos/test_quit_signal.cpp
 * @brief Regression coverage for the quit signal handler extracted from src/main.cpp.
 *
 * Every exit path requested through macOS ends the process without unwinding, so the SIGINT and
 * SIGTERM handlers must do their own cleanup: schedule the three-second force shutdown, raise the
 * shutdown event, destroy the virtual display helper explicitly, and release the sleep-prevention
 * assertion. The tests drive lifetime::handle_quit_signal() exactly as both handlers in main() do.
 */
// Only compile these tests on macOS
#ifdef __APPLE__
  // test includes
  #include "../../../tests_common.h"
  #include "../../../tests_log_checker.h"

  // standard includes
  #include <chrono>
  #include <csignal>
  #include <memory>
  #include <string_view>
  #include <thread>
  #include <tuple>

  // platform includes
  #include <libproc.h>
  #include <sys/types.h>
  #include <sys/wait.h>
  #include <unistd.h>

  // local includes
  #include <src/entry_handler.h>
  #include <src/globals.h>
  #include <src/platform/macos/misc.h>
  #include <src/task_pool.h>
  #include <src/utility.h>

namespace {
  /**
   * @brief Display device guard that records its own destruction.
   */
  struct recording_deinit_t: platf::deinit_t {
    bool &destroyed;  ///< Flag set when the guard is destroyed.

    /**
     * @brief Bind the guard to the flag that records its destruction.
     *
     * @param flag Flag set when this guard is destroyed.
     */
    explicit recording_deinit_t(bool &flag):
        destroyed {flag} {
    }

    ~recording_deinit_t() override {
      destroyed = true;
    }
  };

  /**
   * @brief Find the vd_helper child spawned by this process.
   *
   * The virtual display module keeps the helper pid private, so the test finds it by looking for
   * a child whose executable path ends with vd_helper.
   *
   * @return The helper pid, or -1 when no helper child is running.
   */
  pid_t find_vd_helper_pid() {
    pid_t children[64];
    const int count = proc_listchildpids(getpid(), children, sizeof(children));
    for (int i = 0; i < count; i++) {
      char path[4096];
      if (proc_pidpath(children[i], path, sizeof(path)) <= 0) {
        continue;
      }

      if (std::string_view {path}.ends_with("/vd_helper")) {
        return children[i];
      }
    }

    return -1;
  }

  /**
   * @brief Wait until the helper process leaves the process table.
   *
   * virtual_display_destroy() kills the helper with SIGTERM and polls waitpid for up to one
   * second, and the helper exits asynchronously after the signal, so the wait allows the same
   * window plus margin. Reaping a zombie left behind by a timed-out destroy counts as gone.
   *
   * @param helper_pid Pid of the helper process.
   * @return True once the pid no longer names a running process.
   */
  bool wait_until_helper_gone(pid_t helper_pid) {
    for (int i = 0; i < 30; i++) {
      int status {};
      // waitpid reaps a zombie the destroy loop could not wait for; ECHILD means the destroy
      // already reaped it. Both outcomes mean the process is gone.
      if (waitpid(helper_pid, &status, WNOHANG) != 0 || kill(helper_pid, 0) != 0) {
        return true;
      }

      std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }

    return false;
  }
}  // namespace

TEST(QuitSignalTest, QuitRequestKillsTheVirtualDisplayHelper) {
  const auto display_id = platf::virtual_display_create(1280, 720, 60);
  if (display_id == 0) {
    GTEST_SKIP() << "vd_helper could not create a virtual display in this environment";
  }

  // The handler destroys the display; destroying again on the failure paths keeps a failed
  // assertion from leaving the helper running for the rest of the suite.
  auto display_cleanup_guard = util::fail_guard([] {
    platf::virtual_display_destroy();
  });

  const pid_t helper_pid = find_vd_helper_pid();
  ASSERT_GT(helper_pid, 0) << "No vd_helper child process was found";
  ASSERT_EQ(kill(helper_pid, 0), 0);

  bool guard_destroyed = false;
  std::unique_ptr<platf::deinit_t> display_device_deinit_guard = std::make_unique<recording_deinit_t>(guard_destroyed);
  const auto shutdown_event = mail::man->event<bool>(mail::shutdown);
  task_pool_util::TaskPool::task_id_t force_shutdown = nullptr;

  lifetime::handle_quit_signal(force_shutdown, display_device_deinit_guard, shutdown_event, false, "Interrupt");

  EXPECT_TRUE(shutdown_event->peek());
  EXPECT_TRUE(wait_until_helper_gone(helper_pid)) << "The vd_helper outlived the quit request";
  EXPECT_EQ(platf::virtual_display_get_id(), 0u);

  // Drop the queued force-shutdown task so it cannot fire during the rest of the suite.
  task_pool.cancel(force_shutdown);
}

TEST(QuitSignalTest, QuitRequestReleasesTheSleepAssertion) {
  ASSERT_TRUE(platf::set_prevent_sleep(true));
  ASSERT_TRUE(platf::sleep_assertion_held());

  // Releasing again on the failure paths keeps a failed assertion from holding the assertion for
  // the rest of the suite.
  auto assertion_cleanup_guard = util::fail_guard([] {
    std::ignore = platf::set_prevent_sleep(false);
  });

  bool guard_destroyed = false;
  std::unique_ptr<platf::deinit_t> display_device_deinit_guard = std::make_unique<recording_deinit_t>(guard_destroyed);
  const auto shutdown_event = mail::man->event<bool>(mail::shutdown);
  task_pool_util::TaskPool::task_id_t force_shutdown = nullptr;

  lifetime::handle_quit_signal(force_shutdown, display_device_deinit_guard, shutdown_event, false, "Interrupt");

  EXPECT_FALSE(platf::sleep_assertion_held());

  // Drop the queued force-shutdown task so it cannot fire during the rest of the suite.
  task_pool.cancel(force_shutdown);
}

TEST(QuitSignalTest, QuitRequestSchedulesForceShutdownThreeSecondsOut) {
  const bool original_system_tray = config::sunshine.system_tray;
  config::sunshine.system_tray = true;

  bool guard_destroyed = false;
  std::unique_ptr<platf::deinit_t> display_device_deinit_guard = std::make_unique<recording_deinit_t>(guard_destroyed);
  const auto shutdown_event = mail::man->event<bool>(mail::shutdown);
  task_pool_util::TaskPool::task_id_t force_shutdown = nullptr;

  // The tray is not initialized in the test process, so end_tray() observes an idle tray.
  lifetime::handle_quit_signal(force_shutdown, display_device_deinit_guard, shutdown_event, true, "Interrupt");

  config::sunshine.system_tray = original_system_tray;

  EXPECT_TRUE(log_checker::line_starts_with("test_sunshine.log", "Info: Interrupt handler called"));
  EXPECT_NE(force_shutdown, nullptr);
  EXPECT_TRUE(shutdown_event->peek());
  EXPECT_EQ(display_device_deinit_guard, nullptr);
  EXPECT_TRUE(guard_destroyed);

  // The queued task must stay unrunnable for the full three-second bound.
  auto queued = task_pool.pop(force_shutdown);
  ASSERT_TRUE(queued.has_value());
  const auto remaining = std::chrono::duration_cast<std::chrono::milliseconds>(queued->first - std::chrono::steady_clock::now());
  EXPECT_GT(remaining.count(), 2000);
  EXPECT_LE(remaining.count(), 3000);
}

TEST(QuitSignalTest, ForceShutdownTaskFlushesLogsAndTraps) {
  bool guard_destroyed = false;
  std::unique_ptr<platf::deinit_t> display_device_deinit_guard = std::make_unique<recording_deinit_t>(guard_destroyed);
  const auto shutdown_event = mail::man->event<bool>(mail::shutdown);
  task_pool_util::TaskPool::task_id_t force_shutdown = nullptr;

  lifetime::handle_quit_signal(force_shutdown, display_device_deinit_guard, shutdown_event, false, "Terminate");

  auto queued = task_pool.pop(force_shutdown);
  ASSERT_TRUE(queued.has_value());
  ASSERT_NE(queued->second, nullptr);

  // debug_trap() raises SIGTRAP; ignoring it lets the task body finish inside this process.
  auto *previous_trap_handler = std::signal(SIGTRAP, SIG_IGN);
  queued->second->run();
  std::signal(SIGTRAP, previous_trap_handler);

  EXPECT_TRUE(log_checker::line_starts_with("test_sunshine.log", "Fatal: 3 seconds passed, yet Sunshine's still running: Forcing shutdown"));
}
#endif
