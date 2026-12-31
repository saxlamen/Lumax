/**
 * @file tests/unit/test_input.cpp
 * @brief Tests for input packet batching, retained stream input, and virtual gamepad lifecycle behavior.
 */

// test includes
#include "../tests_common.h"

// standard includes
#include <algorithm>
#include <array>
#include <bit>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <future>
#include <limits>
#include <memory>
#include <string>
#include <thread>
#include <vector>

// lib includes
extern "C" {
#include <moonlight-common-c/src/Input.h>
}

// local includes
#include "src/apple_pencil_side_buttons.h"
#include "src/config.h"
#include "src/input.h"
#include "src/mac_trackpad_gesture.h"
#include "src/pen_barrel_roll.h"
#include "src/platform/virtualhid_input.h"
#include "src/touchpad_wire.h"
#include "src/utility.h"
#include "src/video.h"
#ifdef SUNSHINE_BUILD_WAYLAND
  #include "src/platform/linux/display_geometry.h"
  #include "src/platform/linux/wayland.h"
#endif

#ifdef __APPLE__
  #include "src/platform/macos/native_mouse.h"
  #include "src/platform/macos/native_touch.h"
  #include "src/platform/macos/native_touch_workaround.h"
#endif

namespace {
  /**
   * @brief Protocol metadata for a fixed-size input packet.
   */
  struct input_packet_spec_t {
    std::uint32_t magic;  ///< Packet type identifier.
    std::size_t size;  ///< Complete fixed packet size.
  };

  /**
   * @brief Create raw input bytes with a caller-selected header and buffer size.
   *
   * @param magic Packet type identifier.
   * @param declared_size Packet size declared after the size field.
   * @param actual_size Number of bytes available in the packet buffer.
   * @return Raw packet bytes.
   */
  std::vector<std::uint8_t> make_input_packet(std::uint32_t magic, std::uint32_t declared_size, std::size_t actual_size) {
    std::vector<std::uint8_t> packet(actual_size);
    const NV_INPUT_HEADER header {
      util::endian::big(declared_size),
      util::endian::little(magic),
    };
    if (!packet.empty()) {
      std::memcpy(packet.data(), &header, std::min(packet.size(), sizeof(header)));
    }
    return packet;
  }

  /**
   * @brief Verify batching a repeated packet around a potentially different packet.
   *
   * @tparam Packet Fixed-size protocol packet type.
   * @param original Packet repeated before and after the different packet.
   * @param different Packet that may introduce a batching boundary.
   * @param magic Protocol identifier shared by the packets.
   * @param expected Expected number of dispatched packets.
   */
  template<class Packet>
  void expect_packet_dispatches(Packet original, Packet different, std::uint32_t magic, std::size_t expected) {
    SCOPED_TRACE(magic);
    auto stream_input = input::alloc(std::make_shared<safe::mail_raw_t>(), "packet-batching");
    ASSERT_NE(stream_input, nullptr);
    std::size_t dispatch_count = 0;
    input::testing::set_input_packet_hook([magic, &dispatch_count](std::uint32_t dispatched_magic) {
      EXPECT_EQ(dispatched_magic, magic);
      ++dispatch_count;
    });
    for (auto packet : {original, different, original}) {
      packet.header.size = util::endian::big<std::uint32_t>(sizeof(packet) - sizeof(packet.header.size));
      packet.header.magic = util::endian::little(magic);
      std::vector<std::uint8_t> bytes(sizeof(packet));
      std::memcpy(bytes.data(), &packet, sizeof(packet));
      input::passthrough(stream_input, std::move(bytes));
    }
    input::testing::process_queued_messages(stream_input);
    input::testing::set_input_packet_hook({});
    EXPECT_EQ(dispatch_count, expected);
    EXPECT_EQ(input::testing::queued_input_packet_count(stream_input), 0);
  }

  /**
   * @brief Fixture that installs a fake global virtual input backend.
   */
  class InputGamepadSessionTest: public ::testing::Test {
  protected:
    /**
     * @brief Preserve configuration and install observable fake devices.
     */
    void SetUp() override {
      original_input_ = config::input;
      config::input.controller = true;
      config::input.mouse = true;
      config::input.mac_native_mouse = false;  // Keep fake backend tests independent of signing.
      config::input.gamepad = "xseries";

      auto platform_input = platf::input();
      ASSERT_TRUE(platform_input);
      auto &context = platf::virtualhid::get_input_context(platform_input);
      context = platf::virtualhid::input_context_t {lvh::BackendKind::fake};
      context_ = &context;
      runtime_ = context.runtime.get();
      ASSERT_NE(runtime_, nullptr);
      input::testing::set_platform_input(std::move(platform_input));
    }

    /**
     * @brief Destroy retained test sessions and restore configuration.
     */
    void TearDown() override {
      input::testing::set_input_packet_hook({});
      input::testing::set_input_task_sink({});
      input::testing::set_pen_sink({});
      input::terminate_gamepads();
      input::testing::set_platform_input({});
      context_ = nullptr;
      runtime_ = nullptr;
      config::input = std::move(original_input_);
    }

    /**
     * @brief Whether macOS would route a controller arrival through libvirtualhid.
     *
     * gamepad_bridge.mm does that only while the broker is licensed. Without a license macOS falls
     * back to native HID and then to keyboard/mouse emulation, and neither registers a device in the
     * runtime under test, so an assertion on that runtime would be checking a path the platform never
     * took. Callers must turn a false result into a GTEST_SKIP themselves: the macro returns from
     * wherever it is written, so it cannot be hidden behind a helper.
     *
     * @return True when the virtual HID backend is reachable and the tests can assert on it.
     */
    bool virtual_hid_backend_reachable() {
      return lvh::get_license_status().license.licensed();
    }

    /**
     * @brief Access the fake runtime installed for the current test.
     *
     * @return Fake libvirtualhid runtime.
     */
    lvh::Runtime &runtime() const {
      return *runtime_;
    }

    /**
     * @brief Access the shared libvirtualhid input context installed for the test.
     *
     * @return Fake input context.
     */
    platf::virtualhid::input_context_t &context() const {
      return *context_;
    }

  private:
    platf::virtualhid::input_context_t *context_ = nullptr;  ///< Fake input context installed in the global backend.
    lvh::Runtime *runtime_ = nullptr;  ///< Fake runtime installed in the global input backend.
    config::input_t original_input_;  ///< Input configuration restored after each test.
  };
}  // namespace

TEST(InputPacketValidationTest, RejectsEveryBufferShorterThanTheHeader) {
  for (std::size_t actual_size = 0; actual_size < sizeof(NV_INPUT_HEADER); ++actual_size) {
    const auto packet = make_input_packet(UTF8_TEXT_EVENT_MAGIC, sizeof(std::uint32_t), actual_size);
    EXPECT_FALSE(input::testing::is_valid_input_packet(packet)) << "actual_size=" << actual_size;
  }
}

TEST(InputPacketValidationTest, RejectsDeclaredSizesOutsideTheAvailableBuffer) {
  constexpr std::uint32_t unknown_magic = 0x12345678;
  for (std::uint32_t declared_size = 0; declared_size < sizeof(std::uint32_t); ++declared_size) {
    const auto packet = make_input_packet(unknown_magic, declared_size, sizeof(NV_INPUT_HEADER));
    EXPECT_FALSE(input::testing::is_valid_input_packet(packet)) << "declared_size=" << declared_size;
  }

  const auto truncated_packet = make_input_packet(unknown_magic, sizeof(std::uint32_t) + 1, sizeof(NV_INPUT_HEADER));
  EXPECT_FALSE(input::testing::is_valid_input_packet(truncated_packet));

  const auto overflowing_size = make_input_packet(
    unknown_magic,
    std::numeric_limits<std::uint32_t>::max(),
    sizeof(NV_INPUT_HEADER)
  );
  EXPECT_FALSE(input::testing::is_valid_input_packet(overflowing_size));
}

TEST(InputPacketValidationTest, ValidatesUnicodePacketBoundsWithoutOverflow) {
  const auto empty_packet = make_input_packet(UTF8_TEXT_EVENT_MAGIC, sizeof(std::uint32_t), sizeof(NV_INPUT_HEADER));
  EXPECT_TRUE(input::testing::is_valid_input_packet(empty_packet));

  constexpr std::uint32_t maximum_declared_size = sizeof(std::uint32_t) + UTF8_TEXT_EVENT_MAX_COUNT;
  const auto maximum_packet = make_input_packet(
    UTF8_TEXT_EVENT_MAGIC,
    maximum_declared_size,
    sizeof(std::uint32_t) + maximum_declared_size
  );
  EXPECT_TRUE(input::testing::is_valid_input_packet(maximum_packet));

  const auto oversized_text = make_input_packet(
    UTF8_TEXT_EVENT_MAGIC,
    maximum_declared_size + 1,
    sizeof(std::uint32_t) + maximum_declared_size + 1
  );
  EXPECT_FALSE(input::testing::is_valid_input_packet(oversized_text));

  const auto truncated_text = make_input_packet(UTF8_TEXT_EVENT_MAGIC, maximum_declared_size, sizeof(NV_INPUT_HEADER));
  EXPECT_FALSE(input::testing::is_valid_input_packet(truncated_text));
}

/** @brief Apple Pencil gesture packets require exact wire and declared lengths. */
TEST(InputPacketValidationTest, ValidatesApplePencilSideButtonPacketSize) {
  using namespace input::apple_pencil_wire;
  constexpr auto size = sizeof(packet_t) - sizeof(std::uint32_t);
  EXPECT_TRUE(input::testing::is_valid_input_packet(make_input_packet(magic, size, sizeof(packet_t))));
  EXPECT_FALSE(input::testing::is_valid_input_packet(make_input_packet(magic, size, sizeof(packet_t) - 1)));
  EXPECT_FALSE(input::testing::is_valid_input_packet(make_input_packet(magic, size, sizeof(packet_t) + 1)));
  EXPECT_FALSE(input::testing::is_valid_input_packet(make_input_packet(magic, size - 1, sizeof(packet_t))));
}

/** @brief Magnify and rotate use the same packet layout and length. */
TEST(InputPacketValidationTest, ValidatesMacTrackpadGesturePacketSizes) {
  using namespace input::mac_trackpad_wire;
  constexpr auto size = sizeof(packet_t) - sizeof(std::uint32_t);
  for (const auto magic : {magnify_magic, rotate_magic}) {
    EXPECT_TRUE(input::testing::is_valid_input_packet(make_input_packet(magic, size, sizeof(packet_t))));
    EXPECT_FALSE(input::testing::is_valid_input_packet(make_input_packet(magic, size, sizeof(packet_t) - 1)));
    EXPECT_FALSE(input::testing::is_valid_input_packet(make_input_packet(magic, size - 1, sizeof(packet_t))));
  }
}

TEST(InputPacketValidationTest, EnforcesEveryFixedPacketSize) {
  constexpr std::array packet_specs {
    input_packet_spec_t {MOUSE_MOVE_REL_MAGIC_GEN5, sizeof(NV_REL_MOUSE_MOVE_PACKET)},
    input_packet_spec_t {MOUSE_MOVE_ABS_MAGIC, sizeof(NV_ABS_MOUSE_MOVE_PACKET)},
    input_packet_spec_t {MOUSE_BUTTON_DOWN_EVENT_MAGIC_GEN5, sizeof(NV_MOUSE_BUTTON_PACKET)},
    input_packet_spec_t {MOUSE_BUTTON_UP_EVENT_MAGIC_GEN5, sizeof(NV_MOUSE_BUTTON_PACKET)},
    input_packet_spec_t {SCROLL_MAGIC_GEN5, sizeof(NV_SCROLL_PACKET)},
    input_packet_spec_t {SS_HSCROLL_MAGIC, sizeof(SS_HSCROLL_PACKET)},
    input_packet_spec_t {KEY_DOWN_EVENT_MAGIC, sizeof(NV_KEYBOARD_PACKET)},
    input_packet_spec_t {KEY_UP_EVENT_MAGIC, sizeof(NV_KEYBOARD_PACKET)},
    input_packet_spec_t {MULTI_CONTROLLER_MAGIC_GEN5, sizeof(NV_MULTI_CONTROLLER_PACKET)},
    input_packet_spec_t {SS_TOUCH_MAGIC, sizeof(SS_TOUCH_PACKET)},
    input_packet_spec_t {SS_PEN_MAGIC, sizeof(SS_PEN_PACKET)},
    input_packet_spec_t {SS_CONTROLLER_ARRIVAL_MAGIC, sizeof(SS_CONTROLLER_ARRIVAL_PACKET)},
    input_packet_spec_t {SS_CONTROLLER_TOUCH_MAGIC, sizeof(SS_CONTROLLER_TOUCH_PACKET)},
    input_packet_spec_t {SS_CONTROLLER_MOTION_MAGIC, sizeof(SS_CONTROLLER_MOTION_PACKET)},
    input_packet_spec_t {SS_CONTROLLER_BATTERY_MAGIC, sizeof(SS_CONTROLLER_BATTERY_PACKET)},
  };

  for (const auto &[magic, size] : packet_specs) {
    const auto declared_size = static_cast<std::uint32_t>(size - sizeof(std::uint32_t));
    const auto valid_packet = make_input_packet(magic, declared_size, size);
    EXPECT_TRUE(input::testing::is_valid_input_packet(valid_packet)) << "magic=" << magic;

    const auto trailing_bytes = make_input_packet(magic, declared_size, size + 8);
    EXPECT_TRUE(input::testing::is_valid_input_packet(trailing_bytes)) << "magic=" << magic;

    const auto wrong_declared_size = make_input_packet(magic, declared_size - 1, size);
    EXPECT_FALSE(input::testing::is_valid_input_packet(wrong_declared_size)) << "magic=" << magic;

    const auto oversized_declared_size = make_input_packet(magic, declared_size + 1, size + 1);
    EXPECT_FALSE(input::testing::is_valid_input_packet(oversized_declared_size)) << "magic=" << magic;

    const auto truncated_packet = make_input_packet(magic, declared_size, size - 1);
    EXPECT_FALSE(input::testing::is_valid_input_packet(truncated_packet)) << "magic=" << magic;
  }
}

TEST(InputPacketValidationTest, PreservesUnknownPacketHandlingWithinDeclaredBounds) {
  constexpr std::uint32_t unknown_magic = 0x12345678;
  const auto packet = make_input_packet(unknown_magic, sizeof(std::uint32_t), sizeof(NV_INPUT_HEADER));
  EXPECT_TRUE(input::testing::is_valid_input_packet(packet));
}

TEST_F(InputGamepadSessionTest, RejectsMalformedBatchablePacketsAtQueueIngress) {
  ASSERT_FALSE(task_pool.running());
  const std::shared_ptr<input::input_t> empty_input;
  EXPECT_EQ(input::testing::queued_input_packet_count(empty_input), 0);

  auto stream_input = input::alloc(std::make_shared<safe::mail_raw_t>(), "packet-validation-client");
  ASSERT_NE(stream_input, nullptr);

  auto short_header = make_input_packet(SS_PEN_MAGIC, sizeof(std::uint32_t), sizeof(NV_INPUT_HEADER) - 1);
  input::passthrough(stream_input, std::move(short_header));
  EXPECT_EQ(input::testing::queued_input_packet_count(stream_input), 0);

  constexpr std::array batchable_packet_specs {
    input_packet_spec_t {MOUSE_MOVE_REL_MAGIC_GEN5, sizeof(NV_REL_MOUSE_MOVE_PACKET)},
    input_packet_spec_t {MOUSE_MOVE_ABS_MAGIC, sizeof(NV_ABS_MOUSE_MOVE_PACKET)},
    input_packet_spec_t {SCROLL_MAGIC_GEN5, sizeof(NV_SCROLL_PACKET)},
    input_packet_spec_t {SS_HSCROLL_MAGIC, sizeof(SS_HSCROLL_PACKET)},
    input_packet_spec_t {MULTI_CONTROLLER_MAGIC_GEN5, sizeof(NV_MULTI_CONTROLLER_PACKET)},
    input_packet_spec_t {SS_TOUCH_MAGIC, sizeof(SS_TOUCH_PACKET)},
    input_packet_spec_t {SS_PEN_MAGIC, sizeof(SS_PEN_PACKET)},
    input_packet_spec_t {SS_CONTROLLER_TOUCH_MAGIC, sizeof(SS_CONTROLLER_TOUCH_PACKET)},
    input_packet_spec_t {SS_CONTROLLER_MOTION_MAGIC, sizeof(SS_CONTROLLER_MOTION_PACKET)},
  };

  std::size_t valid_packet_count = 0;
  for (const auto &[magic, size] : batchable_packet_specs) {
    const auto declared_size = static_cast<std::uint32_t>(size - sizeof(std::uint32_t));

    auto truncated_packet = make_input_packet(magic, declared_size, size - 1);
    input::passthrough(stream_input, std::move(truncated_packet));
    EXPECT_EQ(input::testing::queued_input_packet_count(stream_input), valid_packet_count) << "magic=" << magic;

    auto valid_packet = make_input_packet(magic, declared_size, size);
    input::passthrough(stream_input, std::move(valid_packet));
    ++valid_packet_count;
    EXPECT_EQ(input::testing::queued_input_packet_count(stream_input), valid_packet_count) << "magic=" << magic;

    auto oversized_declared_size = make_input_packet(magic, declared_size + 1, size + 1);
    input::passthrough(stream_input, std::move(oversized_declared_size));
    EXPECT_EQ(input::testing::queued_input_packet_count(stream_input), valid_packet_count) << "magic=" << magic;
  }
}

TEST_F(InputGamepadSessionTest, SerializesArrivalAndStatePacketsForOneController) {
  if (!virtual_hid_backend_reachable()) {
    GTEST_SKIP() << "Virtual HID Broker is not licensed, so macOS does not route gamepads through libvirtualhid";
  }
  ASSERT_FALSE(task_pool.running());
  config::input.gamepad = "auto";

  auto stream_input = input::alloc(std::make_shared<safe::mail_raw_t>(), "simultaneous-controller-packets");
  ASSERT_NE(stream_input, nullptr);
  std::vector<std::shared_ptr<input::input_t>> scheduled;
  input::testing::set_input_task_sink([&](std::shared_ptr<input::input_t> input) {
    scheduled.push_back(std::move(input));
  });

  SS_CONTROLLER_ARRIVAL_PACKET arrival {};
  arrival.header.size = util::endian::big<std::uint32_t>(sizeof(arrival) - sizeof(arrival.header.size));
  arrival.header.magic = util::endian::little(SS_CONTROLLER_ARRIVAL_MAGIC);
  arrival.controllerNumber = 0;
  arrival.type = LI_CTYPE_NINTENDO;

  NV_MULTI_CONTROLLER_PACKET state {};
  state.header.size = util::endian::big<std::uint32_t>(sizeof(state) - sizeof(state.header.size));
  state.header.magic = util::endian::little(MULTI_CONTROLLER_MAGIC_GEN5);
  state.controllerNumber = 0;
  state.activeGamepadMask = 1;

  std::vector<std::uint8_t> arrival_bytes(sizeof(arrival));
  std::memcpy(arrival_bytes.data(), &arrival, sizeof(arrival));
  input::passthrough(stream_input, std::move(arrival_bytes));
  ASSERT_EQ(scheduled.size(), 1);
  EXPECT_EQ(scheduled.front(), stream_input);

  std::promise<void> arrival_started;
  std::promise<void> release_arrival;
  const auto release_signal = release_arrival.get_future().share();
  input::testing::set_input_packet_hook([&](std::uint32_t magic) {
    if (magic == SS_CONTROLLER_ARRIVAL_MAGIC) {
      arrival_started.set_value();
      release_signal.wait();
    }
  });

  std::jthread worker {input::testing::process_queued_messages, stream_input};
  const auto arrival_status = arrival_started.get_future().wait_for(std::chrono::seconds {5});
  if (arrival_status != std::future_status::ready) {
    release_arrival.set_value();
    worker.join();
    FAIL() << "Controller arrival packet did not reach the dispatch hook";
  }

  std::vector<std::uint8_t> state_bytes(sizeof(state));
  std::memcpy(state_bytes.data(), &state, sizeof(state));
  input::passthrough(stream_input, std::move(state_bytes));
  EXPECT_EQ(scheduled.size(), 1);
  EXPECT_EQ(input::testing::queued_input_packet_count(stream_input), 1);

  auto other_input = input::alloc(std::make_shared<safe::mail_raw_t>(), "independent-input-stream");
  if (!other_input) {
    release_arrival.set_value();
    worker.join();
    FAIL() << "Could not create independent input stream";
  }
  input::passthrough(other_input, make_input_packet(0x12345678, sizeof(std::uint32_t), sizeof(NV_INPUT_HEADER)));
  EXPECT_EQ(scheduled.size(), 2);
  if (scheduled.size() == 2) {
    EXPECT_EQ(scheduled.back(), other_input);
  }
  const auto active_before_gamepad = runtime().active_device_count();
  release_arrival.set_value();
  worker.join();
  input::testing::set_input_packet_hook({});
  input::testing::process_queued_messages(other_input);

  EXPECT_EQ(input::testing::queued_input_packet_count(stream_input), 0);
  EXPECT_EQ(input::testing::queued_input_packet_count(other_input), 0);
  EXPECT_EQ(runtime().active_device_count(), active_before_gamepad + 1);
  const auto gamepad_id = input::testing::gamepad_id(stream_input, 0);
  ASSERT_GE(gamepad_id, 0);
  const auto *adapter = platf::virtualhid::gamepad_adapter_for_testing(context(), gamepad_id);
  ASSERT_NE(adapter, nullptr);
  ASSERT_NE(adapter->gamepad(), nullptr);
  EXPECT_EQ(adapter->gamepad()->profile().gamepad_kind, lvh::GamepadProfileKind::switch_pro);
}

TEST_F(InputGamepadSessionTest, YieldsAfterBoundedPacketBatch) {
  ASSERT_FALSE(task_pool.running());
  auto stream_input = input::alloc(std::make_shared<safe::mail_raw_t>(), "bounded-input-batch");
  ASSERT_NE(stream_input, nullptr);

  std::vector<std::shared_ptr<input::input_t>> scheduled;
  input::testing::set_input_task_sink([&](std::shared_ptr<input::input_t> input) {
    scheduled.push_back(std::move(input));
  });

  constexpr std::uint32_t unknown_magic = 0x12345678;
  constexpr std::size_t packet_count = 33;
  for (std::size_t n = 0; n < packet_count; ++n) {
    input::passthrough(stream_input, make_input_packet(unknown_magic, sizeof(std::uint32_t), sizeof(NV_INPUT_HEADER)));
  }
  ASSERT_EQ(scheduled.size(), 1);

  input::testing::process_queued_messages(scheduled.front());
  EXPECT_EQ(input::testing::queued_input_packet_count(stream_input), 1);
  ASSERT_EQ(scheduled.size(), 2);
  input::testing::process_queued_messages(scheduled.back());
  EXPECT_EQ(input::testing::queued_input_packet_count(stream_input), 0);
  EXPECT_EQ(scheduled.size(), 2);
}

TEST_F(InputGamepadSessionTest, BatchesContinuousPacketsWithoutCrossingStateChanges) {
  ASSERT_FALSE(task_pool.running());
  config::input.mouse = false;
  config::input.controller = false;
  config::input.native_pen_touch = false;
  input::testing::set_input_task_sink([](std::shared_ptr<input::input_t>) {
  });

  NV_MULTI_CONTROLLER_PACKET controller {};
  expect_packet_dispatches(controller, controller, MULTI_CONTROLLER_MAGIC_GEN5, 1);
  auto changed_controller = controller;
  changed_controller.controllerNumber = 1;
  expect_packet_dispatches(controller, changed_controller, MULTI_CONTROLLER_MAGIC_GEN5, 2);
  changed_controller = controller;
  changed_controller.activeGamepadMask = 1;
  expect_packet_dispatches(controller, changed_controller, MULTI_CONTROLLER_MAGIC_GEN5, 3);
  changed_controller = controller;
  changed_controller.buttonFlags = 1;
  expect_packet_dispatches(controller, changed_controller, MULTI_CONTROLLER_MAGIC_GEN5, 3);
  changed_controller = controller;
  changed_controller.buttonFlags2 = 1;
  expect_packet_dispatches(controller, changed_controller, MULTI_CONTROLLER_MAGIC_GEN5, 3);

  SS_TOUCH_PACKET touch {};
  touch.eventType = LI_TOUCH_EVENT_MOVE;
  // The native touchscreen backend needs every contact transition, so macOS ends the batch on the
  // first touch packet instead of coalescing it. Other platforms still coalesce.
#ifdef __APPLE__
  constexpr std::size_t touch_identical = 3;
  constexpr std::size_t touch_distinct = 3;
#else
  constexpr std::size_t touch_identical = 1;
  constexpr std::size_t touch_distinct = 2;
#endif
  expect_packet_dispatches(touch, touch, SS_TOUCH_MAGIC, touch_identical);
  auto changed_touch = touch;
  changed_touch.pointerId = 1;
  expect_packet_dispatches(touch, changed_touch, SS_TOUCH_MAGIC, touch_distinct);
  changed_touch = touch;
  changed_touch.eventType = LI_TOUCH_EVENT_DOWN;
  expect_packet_dispatches(touch, changed_touch, SS_TOUCH_MAGIC, 3);
  changed_touch.eventType = LI_TOUCH_EVENT_HOVER;
  expect_packet_dispatches(touch, changed_touch, SS_TOUCH_MAGIC, 3);

  SS_PEN_PACKET pen {};
  pen.eventType = LI_TOUCH_EVENT_MOVE;
  // The native pen backend needs every sample, so macOS ends the batch on the first pen packet.
#ifdef __APPLE__
  expect_packet_dispatches(pen, pen, SS_PEN_MAGIC, 3);
#else
  expect_packet_dispatches(pen, pen, SS_PEN_MAGIC, 1);
#endif
  auto changed_pen = pen;
  changed_pen.eventType = LI_TOUCH_EVENT_DOWN;
  expect_packet_dispatches(pen, changed_pen, SS_PEN_MAGIC, 3);
  changed_pen.eventType = LI_TOUCH_EVENT_HOVER;
  expect_packet_dispatches(pen, changed_pen, SS_PEN_MAGIC, 3);
  changed_pen = pen;
  changed_pen.penButtons = 1;
  expect_packet_dispatches(pen, changed_pen, SS_PEN_MAGIC, 3);
  changed_pen = pen;
  changed_pen.toolType = 1;
  expect_packet_dispatches(pen, changed_pen, SS_PEN_MAGIC, 3);

  SS_CONTROLLER_TOUCH_PACKET controller_touch {};
  controller_touch.eventType = LI_TOUCH_EVENT_MOVE;
  expect_packet_dispatches(controller_touch, controller_touch, SS_CONTROLLER_TOUCH_MAGIC, 1);
  auto changed_controller_touch = controller_touch;
  changed_controller_touch.controllerNumber = 1;
  expect_packet_dispatches(controller_touch, changed_controller_touch, SS_CONTROLLER_TOUCH_MAGIC, 2);
  changed_controller_touch = controller_touch;
  changed_controller_touch.pointerId = 1;
  expect_packet_dispatches(controller_touch, changed_controller_touch, SS_CONTROLLER_TOUCH_MAGIC, 2);
  changed_controller_touch = controller_touch;
  changed_controller_touch.eventType = LI_TOUCH_EVENT_DOWN;
  expect_packet_dispatches(controller_touch, changed_controller_touch, SS_CONTROLLER_TOUCH_MAGIC, 3);
  changed_controller_touch.eventType = LI_TOUCH_EVENT_HOVER;
  expect_packet_dispatches(controller_touch, changed_controller_touch, SS_CONTROLLER_TOUCH_MAGIC, 3);

  SS_CONTROLLER_MOTION_PACKET motion {};
  expect_packet_dispatches(motion, motion, SS_CONTROLLER_MOTION_MAGIC, 1);
  auto changed_motion = motion;
  changed_motion.controllerNumber = 1;
  expect_packet_dispatches(motion, changed_motion, SS_CONTROLLER_MOTION_MAGIC, 2);
  changed_motion = motion;
  changed_motion.motionType = 1;
  expect_packet_dispatches(motion, changed_motion, SS_CONTROLLER_MOTION_MAGIC, 2);
}

TEST_F(InputGamepadSessionTest, ReusesGamepadsAcrossPauseAndDestroysThemOnTermination) {
  if (!virtual_hid_backend_reachable()) {
    GTEST_SKIP() << "Virtual HID Broker is not licensed, so macOS does not route gamepads through libvirtualhid";
  }
  const std::string session_id = "paired-client-certificate";
  auto first_mail = std::make_shared<safe::mail_raw_t>();
  auto first = input::alloc(first_mail, session_id);
  ASSERT_NE(first, nullptr);
  const auto active_devices_before_gamepad = runtime().active_device_count();

  const platf::gamepad_arrival_t metadata {LI_CTYPE_XBOX, 0, 0};
  const auto original_id = input::testing::alloc_gamepad(first, 0, metadata);
  ASSERT_GE(original_id, 0);
  EXPECT_EQ(runtime().active_device_count(), active_devices_before_gamepad + 1);

  const std::weak_ptr<input::input_t> paused = first;
  first.reset();
  EXPECT_FALSE(paused.expired());
  EXPECT_EQ(runtime().active_device_count(), active_devices_before_gamepad + 1);

  auto resumed_mail = std::make_shared<safe::mail_raw_t>();
  auto resumed = input::alloc(resumed_mail, session_id);
  ASSERT_NE(resumed, nullptr);
  EXPECT_EQ(paused.lock(), resumed);
  EXPECT_EQ(input::testing::gamepad_id(resumed, 0), original_id);
  EXPECT_EQ(runtime().active_device_count(), active_devices_before_gamepad + 1);

  input::terminate_gamepads(session_id);
  EXPECT_EQ(input::testing::gamepad_id(resumed, 0), -1);
  EXPECT_EQ(runtime().active_device_count(), active_devices_before_gamepad);

  auto replacement = input::alloc(std::make_shared<safe::mail_raw_t>(), session_id);
  EXPECT_NE(replacement, resumed);
}

/**
 * @brief One negotiated arrival creates one matching device even when the client clears other slots.
 */
TEST_F(InputGamepadSessionTest, AllocatesOnlyTheNegotiatedController) {
  if (!virtual_hid_backend_reachable()) {
    GTEST_SKIP() << "Virtual HID Broker is not licensed, so macOS does not route gamepads through libvirtualhid";
  }
  config::input.gamepad = "auto";
  config::input.gamepad_driver = config::GAMEPAD_DRIVER_VIRTUALHID;
  auto stream_input = input::alloc(std::make_shared<safe::mail_raw_t>(), "negotiated-controller");
  input::testing::set_input_task_sink([](auto) {
  });
  const auto devices_before = runtime().active_device_count();

  SS_CONTROLLER_ARRIVAL_PACKET arrival {};
  arrival.header.size = util::endian::big<std::uint32_t>(sizeof(arrival) - sizeof(arrival.header.size));
  arrival.header.magic = util::endian::little(SS_CONTROLLER_ARRIVAL_MAGIC);
  arrival.type = 0x21;
  std::vector<std::uint8_t> arrival_bytes(sizeof(arrival));
  std::memcpy(arrival_bytes.data(), &arrival, sizeof(arrival));
  input::passthrough(stream_input, std::move(arrival_bytes));
  input::testing::process_queued_messages(stream_input);
  const auto id = input::testing::gamepad_id(stream_input, 0);
  ASSERT_GE(id, 0);
  const auto *adapter = platf::virtualhid::gamepad_adapter_for_testing(context(), id);
  ASSERT_NE(adapter, nullptr);
  ASSERT_NE(adapter->gamepad(), nullptr);
  EXPECT_EQ(adapter->gamepad()->profile().gamepad_kind, lvh::GamepadProfileKind::xbox_one);

  NV_MULTI_CONTROLLER_PACKET inactive {};
  inactive.header.size = util::endian::big<std::uint32_t>(sizeof(inactive) - sizeof(inactive.header.size));
  inactive.header.magic = util::endian::little(MULTI_CONTROLLER_MAGIC_GEN5);
  inactive.activeGamepadMask = util::endian::little<std::uint16_t>(1);
  for (int slot = 1; slot < 4; ++slot) {
    inactive.controllerNumber = util::endian::little<std::int16_t>(slot);
    std::vector<std::uint8_t> inactive_bytes(sizeof(inactive));
    std::memcpy(inactive_bytes.data(), &inactive, sizeof(inactive));
    input::passthrough(stream_input, std::move(inactive_bytes));
  }
  input::testing::process_queued_messages(stream_input);
  EXPECT_EQ(input::testing::gamepad_id(stream_input, 0), id);
  EXPECT_EQ(runtime().active_device_count(), devices_before + 1);
}

TEST_F(InputGamepadSessionTest, ReplaysMotionAndRumbleAfterResumedControllerArrival) {
  if (!virtual_hid_backend_reachable()) {
    GTEST_SKIP() << "Virtual HID Broker is not licensed, so macOS does not route gamepads through libvirtualhid";
  }
  config::input.gamepad = "ds5";
  const std::string session_id = "late-controller-arrival";
  const auto capabilities = static_cast<std::uint16_t>(LI_CCAP_ACCEL | LI_CCAP_GYRO | LI_CCAP_RUMBLE);
  auto first_mail = std::make_shared<safe::mail_raw_t>();
  auto stream_input = input::alloc(first_mail, session_id);
  const auto id = input::testing::alloc_gamepad(stream_input, 0, {LI_CTYPE_PS, capabilities, 0});
  ASSERT_GE(id, 0);
  auto *adapter = platf::virtualhid::gamepad_adapter_for_testing(context(), id);
  ASSERT_NE(adapter, nullptr);
  const auto device_count = runtime().active_device_count();
  auto old_queue = first_mail->queue<platf::gamepad_feedback_msg_t>(mail::gamepad_feedback);
  while (old_queue->pop(std::chrono::milliseconds {0})) {
    // Discard initial motion requests before simulating a reconnect.
  }

  for (int reconnect = 0; reconnect < 3; ++reconnect) {
    auto resumed_mail = std::make_shared<safe::mail_raw_t>();
    auto resumed = input::alloc(resumed_mail, session_id);
    ASSERT_EQ(resumed, stream_input);
    auto feedback = resumed_mail->queue<platf::gamepad_feedback_msg_t>(mail::gamepad_feedback);
    // Model the client discarding requests received before controller assignment.
    ASSERT_TRUE(feedback->pop(std::chrono::milliseconds {0}));
    ASSERT_TRUE(feedback->pop(std::chrono::milliseconds {0}));
    ASSERT_FALSE(feedback->pop(std::chrono::milliseconds {0}));
    lvh::GamepadOutput output;
    output.kind = lvh::GamepadOutputKind::rumble;
    output.low_frequency_rumble = 1234;
    output.high_frequency_rumble = 5678;
    ASSERT_TRUE(adapter->dispatch_output(output).ok());
    ASSERT_TRUE(feedback->pop(std::chrono::milliseconds {0}));

    SS_CONTROLLER_ARRIVAL_PACKET arrival {};
    arrival.header.size = util::endian::big<std::uint32_t>(sizeof(arrival) - sizeof(arrival.header.size));
    arrival.header.magic = util::endian::little(SS_CONTROLLER_ARRIVAL_MAGIC);
    arrival.controllerNumber = 0;
    arrival.type = LI_CTYPE_PS;
    arrival.capabilities = util::endian::little(capabilities);
    std::vector<std::uint8_t> bytes(sizeof(arrival));
    std::memcpy(bytes.data(), &arrival, sizeof(arrival));
    input::passthrough(resumed, std::move(bytes));
    input::testing::process_queued_messages(resumed);

    for (const auto motion_type : {LI_MOTION_TYPE_ACCEL, LI_MOTION_TYPE_GYRO}) {
      const auto request = feedback->pop(std::chrono::milliseconds {0});
      ASSERT_TRUE(request);
      EXPECT_EQ(request->type, platf::gamepad_feedback_e::set_motion_event_state);
      EXPECT_EQ(request->id, 0);
      EXPECT_EQ(request->data.motion_event_state.motion_type, motion_type);
      EXPECT_EQ(request->data.motion_event_state.report_rate, 100);
    }
    // Identical feedback sent before client readiness must not suppress this rumble.
    ASSERT_TRUE(adapter->dispatch_output(output).ok());
    const auto rumble = feedback->pop(std::chrono::milliseconds {0});
    ASSERT_TRUE(rumble);
    EXPECT_EQ(rumble->type, platf::gamepad_feedback_e::rumble);
    EXPECT_EQ(rumble->data.rumble.lowfreq, 1234);
    EXPECT_EQ(rumble->data.rumble.highfreq, 5678);
    EXPECT_FALSE(old_queue->pop(std::chrono::milliseconds {0}));
    EXPECT_EQ(input::testing::gamepad_id(resumed, 0), id);
    EXPECT_EQ(platf::virtualhid::gamepad_adapter_for_testing(context(), id), adapter);
    EXPECT_EQ(runtime().active_device_count(), device_count);
    old_queue = std::move(feedback);
  }
}

TEST_F(InputGamepadSessionTest, ReportsMissingRetainedBackendOnArrival) {
  if (!virtual_hid_backend_reachable()) {
    GTEST_SKIP() << "Virtual HID Broker is not licensed, so macOS does not route gamepads through libvirtualhid";
  }
  auto stream_input = input::alloc(std::make_shared<safe::mail_raw_t>(), "missing-retained-backend");
  const platf::gamepad_arrival_t metadata {LI_CTYPE_XBOX, 0, 0};
  const auto id = input::testing::alloc_gamepad(stream_input, 0, metadata);
  ASSERT_GE(id, 0);
  platf::virtualhid::free_gamepad(context(), id);
  EXPECT_EQ(input::testing::alloc_gamepad(stream_input, 0, metadata), -1);
}

TEST_F(InputGamepadSessionTest, RefreshesSharedVirtualInputAfterLicenseStateChanges) {
  ASSERT_NE(context().keyboard, nullptr);
  ASSERT_NE(context().mouse, nullptr);
  const auto original_keyboard_id = context().keyboard->device_id();
  const auto original_mouse_id = context().mouse->device_id();
  const auto active_devices = runtime().active_device_count();

  input::refresh_virtual_input();

  ASSERT_NE(context().keyboard, nullptr);
  ASSERT_NE(context().mouse, nullptr);
  EXPECT_NE(context().keyboard->device_id(), original_keyboard_id);
  EXPECT_NE(context().mouse->device_id(), original_mouse_id);
  EXPECT_EQ(runtime().active_device_count(), active_devices);
}

/**
 * @brief Verify the disconnect reset releases every held mouse button, including X2.
 */
TEST_F(InputGamepadSessionTest, ReleasesEveryHeldMouseButtonOnDisconnect) {
  auto stream_input = input::alloc(std::make_shared<safe::mail_raw_t>(), "held-mouse-buttons");
  ASSERT_NE(stream_input, nullptr);
  ASSERT_NE(context().mouse, nullptr);

  const std::array<std::pair<std::uint8_t, lvh::MouseButton>, 5> buttons {{
    {BUTTON_LEFT, lvh::MouseButton::left},
    {BUTTON_MIDDLE, lvh::MouseButton::middle},
    {BUTTON_RIGHT, lvh::MouseButton::right},
    {BUTTON_X1, lvh::MouseButton::side},
    {BUTTON_X2, lvh::MouseButton::extra},
  }};

  for (const auto &[button, expected] : buttons) {
    SCOPED_TRACE(button);
    input::testing::send_mouse_button_packet(stream_input, button, false);
    auto event = context().mouse->last_submitted_event();
    ASSERT_EQ(event.kind, lvh::MouseEventKind::button);
    EXPECT_EQ(event.button, expected);
    EXPECT_TRUE(event.pressed);

    // A disconnect must release the button even though the client never sent the release.
    const auto submitted_before_release = context().mouse->submit_count();
    input::testing::release_held_mouse_buttons();
    EXPECT_EQ(context().mouse->submit_count(), submitted_before_release + 1);
    event = context().mouse->last_submitted_event();
    ASSERT_EQ(event.kind, lvh::MouseEventKind::button);
    EXPECT_EQ(event.button, expected);
    EXPECT_FALSE(event.pressed);
  }
}

TEST_F(InputGamepadSessionTest, RetargetsRelativeMouseFromLatestStreamGeometry) {
  auto session_mail = std::make_shared<safe::mail_raw_t>();
  auto stream_input = input::alloc(session_mail, "relative-mouse-client");
  ASSERT_NE(stream_input, nullptr);

  input::touch_port_t left_viewport {
    {
      .offset_x = -1920,
      .offset_y = 0,
      .width = 1920,
      .height = 1080,
      .logical_width = 1920,
      .logical_height = 1080,
      .env_offset_x = -1920,
      .env_offset_y = 0,
    },
    3840,
    1080,
    0.0F,
    0.0F,
    1.0F,
    1.0F,
    3840,
    1080,
  };

  const auto initial_mouse_id = context().mouse->device_id();
  session_mail->event<input::touch_port_t>(mail::touch_port)->raise(left_viewport);
  input::testing::send_relative_mouse_packet(stream_input, 12, -7);
  const auto left_mouse_id = context().mouse->device_id();
  EXPECT_NE(left_mouse_id, initial_mouse_id);
  auto mouse_event = context().mouse->last_submitted_event();
  EXPECT_EQ(mouse_event.kind, lvh::MouseEventKind::relative_motion);
  EXPECT_EQ(mouse_event.x, 12);
  EXPECT_EQ(mouse_event.y, -7);
  EXPECT_EQ(context().mouse_desktop.offset_x, -1920);
  EXPECT_EQ(context().mouse_desktop.width, 3840);
  EXPECT_EQ(context().mouse_viewport.offset_x, -1920);
  EXPECT_EQ(context().mouse_viewport.width, 1920);

  left_viewport.offset_x = 0;
  session_mail->event<input::touch_port_t>(mail::touch_port)->raise(left_viewport);
  input::testing::send_relative_mouse_packet(stream_input, -5, 9);
  EXPECT_NE(context().mouse->device_id(), left_mouse_id);
  mouse_event = context().mouse->last_submitted_event();
  EXPECT_EQ(mouse_event.kind, lvh::MouseEventKind::relative_motion);
  EXPECT_EQ(mouse_event.x, -5);
  EXPECT_EQ(mouse_event.y, 9);
  EXPECT_EQ(context().mouse_viewport.offset_x, 0);
}

/** @brief The Foundation extension accepts exactly its 40-byte layout. */
TEST(InputPacketValidationTest, ValidatesIndependentBarrelRollLayout) {
  using namespace input::pen_wire;
  for (std::size_t size = 0; size <= 48; ++size) {
    const auto packet = make_input_packet(magic, 36, size);
    EXPECT_EQ(input::testing::is_valid_input_packet(packet), size == sizeof(packet_t)) << size;
  }
  for (std::uint32_t declared = 0; declared <= 44; ++declared) {
    EXPECT_EQ(input::testing::is_valid_input_packet(make_input_packet(magic, declared, 40)), declared == 36) << declared;
  }
  EXPECT_EQ(decode_roll(util::endian::little<std::uint16_t>(725)), 5);
  EXPECT_EQ(decode_roll(unknown), unknown);
}

/** @brief Fixed, missing, varied and reset roll observations match the Foundation fork. */
TEST(PenBarrelRollTest, HardwareDetectionAndFallback) {
  using namespace input::pen_wire;
  roll_probe_t probe;
  EXPECT_EQ(probe.select(unknown, 10), 10);
  EXPECT_EQ(probe.select(0, 20), 20);
  EXPECT_EQ(probe.select(0, 30), 30);
  EXPECT_EQ(probe.select(unknown, 40), 40);
  EXPECT_EQ(probe.select(1, 50), 1);
  EXPECT_EQ(probe.select(0, 60), 0);
  EXPECT_EQ(probe.select(90, 60), 90);
  EXPECT_EQ(probe.select(180, 60), 180);
  EXPECT_EQ(probe.select(270, 60), 270);
  EXPECT_EQ(probe.select(359, 60), 359);
  EXPECT_EQ(probe.select(unknown, 70), 70);
  probe.reset();
  EXPECT_EQ(probe.select(90, 80), 80);
  EXPECT_EQ(probe.select(90, unknown), unknown);
}

namespace {
  /**
   * @brief Display that only carries geometry, for building a touch port.
   */
  class geometry_display_t: public platf::display_t {
  public:
    /**
     * @brief Report no frames; only the geometry is used.
     *
     * @return Always `capture_e::ok`.
     */
    platf::capture_e capture(const push_captured_image_cb_t &, const pull_free_image_cb_t &, const std::atomic<bool> *) override {
      return platf::capture_e::ok;
    }

    /**
     * @brief Allocate no image; only the geometry is used.
     *
     * @return Always `nullptr`.
     */
    std::shared_ptr<platf::img_t> alloc_img() override {
      return nullptr;
    }

    /**
     * @brief Leave the image untouched; only the geometry is used.
     *
     * @return Always 0.
     */
    int dummy_img(platf::img_t *) override {
      return 0;
    }
  };
}  // namespace

TEST_F(InputGamepadSessionTest, RebuildsTheTouchPortForARotatedDisplay) {
  // The display after turning from 90 to 270 degrees: same 3000x1920 native and 960x1500 logical size.
  geometry_display_t display;
  display.width = 3000;
  display.height = 1920;
  display.logical_width = 960;
  display.logical_height = 1500;
  display.env_width = 3000;
  display.env_height = 1920;
  display.env_logical_width = 960;
  display.env_logical_height = 1500;
  display.transform = 3;

  video::config_t config {};
  config.width = 3000;
  config.height = 1920;

  const auto port = video::make_port(&display, config);
  EXPECT_EQ(port.transform, 3);
  EXPECT_FLOAT_EQ(port.scalar_tpcoords, 2.0F);

  auto session_mail = std::make_shared<safe::mail_raw_t>();
  auto stream_input = input::alloc(session_mail, "rotated-display-client");
  ASSERT_NE(stream_input, nullptr);
  session_mail->event<input::touch_port_t>(mail::touch_port)->raise(port);

  input::testing::send_absolute_mouse_packet(stream_input, 300, 200, 3000, 1920);

  const auto mouse_event = context().mouse->last_submitted_event();
  EXPECT_EQ(mouse_event.kind, lvh::MouseEventKind::absolute_motion);
  EXPECT_FLOAT_EQ(mouse_event.absolute_x, 100.0F);
  EXPECT_FLOAT_EQ(mouse_event.absolute_y, 1350.0F);
}

#ifdef SUNSHINE_BUILD_WAYLAND
TEST_F(InputGamepadSessionTest, FollowsAWlrOutputThroughARotationOnlyReinit) {
  // A 3000x1920 output at scale 2 turned by 90 degrees: 960x1500 logical.
  wl::monitor_t monitor {nullptr};
  monitor.name = "TABLET";
  monitor.wl_mode(nullptr, WL_OUTPUT_MODE_CURRENT, 3000, 1920, 120000);
  monitor.xdg_position(nullptr, 0, 0);
  monitor.xdg_size(nullptr, 960, 1500);
  monitor.wl_listener.geometry(&monitor, nullptr, 0, 0, 0, 0, WL_OUTPUT_SUBPIXEL_UNKNOWN, "", "", WL_OUTPUT_TRANSFORM_90);

  video::config_t config {};
  config.width = 3000;
  config.height = 1920;

  // What wlr capture initialization does with the selected monitor, then the port the video pipeline publishes.
  geometry_display_t display;
  const auto initialize_capture = [&] {
    wl::apply_monitor_geometry(display, monitor);
    platf::desktop_geometry_t desktop;
    desktop.add(monitor.viewport);
    desktop.apply(display);
    return video::make_port(&display, config);
  };

  auto session_mail = std::make_shared<safe::mail_raw_t>();
  auto stream_input = input::alloc(session_mail, "rotated-capture-client");
  ASSERT_NE(stream_input, nullptr);
  const auto tap = [&](const input::touch_port_t &port) {
    session_mail->event<input::touch_port_t>(mail::touch_port)->raise(port);
    input::testing::send_absolute_mouse_packet(stream_input, 300, 200, 3000, 1920);
    return context().mouse->last_submitted_event();
  };

  auto port = initialize_capture();
  EXPECT_EQ(port.transform, WL_OUTPUT_TRANSFORM_90);
  auto mouse_event = tap(port);
  EXPECT_FLOAT_EQ(mouse_event.absolute_x, 860.0F);
  EXPECT_FLOAT_EQ(mouse_event.absolute_y, 150.0F);

  // A same-sized frame keeps capture going while the transform is unchanged.
  EXPECT_FALSE(wl::capture_needs_reinit(3000, 1920, display.width, display.height, monitor.viewport.transform, display.transform));

  // Turning on to 270 degrees changes neither size, so only the geometry event asks for a reinit.
  monitor.wl_listener.geometry(&monitor, nullptr, 0, 0, 0, 0, WL_OUTPUT_SUBPIXEL_UNKNOWN, "", "", WL_OUTPUT_TRANSFORM_270);
  EXPECT_TRUE(wl::capture_needs_reinit(3000, 1920, display.width, display.height, monitor.viewport.transform, display.transform));

  port = initialize_capture();
  EXPECT_EQ(port.transform, WL_OUTPUT_TRANSFORM_270);
  EXPECT_FLOAT_EQ(port.scalar_tpcoords, 2.0F);
  mouse_event = tap(port);
  EXPECT_FLOAT_EQ(mouse_event.absolute_x, 100.0F);
  EXPECT_FLOAT_EQ(mouse_event.absolute_y, 1350.0F);
}
#endif

TEST_F(InputGamepadSessionTest, MapsAbsoluteMouseOntoRotatedOutputs) {
  auto session_mail = std::make_shared<safe::mail_raw_t>();
  auto stream_input = input::alloc(session_mail, "absolute-mouse-client");
  ASSERT_NE(stream_input, nullptr);

  // A 3000x1920 output at scale 2, streamed at its native size. Rotated outputs are captured in their native
  // orientation, so the stream stays 3000x1920 while the logical size turns to 960x1500.
  struct rotation_case_t {
    int transform;  // wl_output transform: rotated by 0, 90, 180 or 270 degrees
    int logical_width;
    int logical_height;
    float expected_x;
    float expected_y;
  };

  for (const auto &[transform, logical_width, logical_height, expected_x, expected_y] : {
         rotation_case_t {0, 1500, 960, 150.0F, 100.0F},
         rotation_case_t {1, 960, 1500, 860.0F, 150.0F},
         rotation_case_t {2, 1500, 960, 1350.0F, 860.0F},
         rotation_case_t {3, 960, 1500, 100.0F, 1350.0F},
       }) {
    input::touch_port_t viewport {
      {
        .offset_x = 0,
        .offset_y = 0,
        .width = 3000,
        .height = 1920,
        .logical_width = logical_width,
        .logical_height = logical_height,
        .transform = transform,
      },
      3000,
      1920,
      0.0F,
      0.0F,
      1.0F,
      2.0F,
      logical_width,
      logical_height,
    };
    session_mail->event<input::touch_port_t>(mail::touch_port)->raise(viewport);

    input::testing::send_absolute_mouse_packet(stream_input, 300, 200, 3000, 1920);

    const auto mouse_event = context().mouse->last_submitted_event();
    EXPECT_EQ(mouse_event.kind, lvh::MouseEventKind::absolute_motion) << "transform " << transform;
    EXPECT_FLOAT_EQ(mouse_event.absolute_x, expected_x) << "transform " << transform;
    EXPECT_FLOAT_EQ(mouse_event.absolute_y, expected_y) << "transform " << transform;
  }
}

TEST_F(InputGamepadSessionTest, TranslatesEditingKeysToCanonicalKeycodes) {
  config::input.keyboard = true;
  config::input.key_repeat_delay = std::chrono::milliseconds {0};

  auto mail = std::make_shared<safe::mail_raw_t>();
  auto session = input::alloc(mail, "editing-keys-client");
  ASSERT_NE(session, nullptr);
  ASSERT_NE(context().keyboard, nullptr);

  constexpr std::uint8_t non_normalized = 0x01;  // SS_KBE_FLAG_NON_NORMALIZED

  struct editing_key_case {
    std::uint16_t client_key;  ///< Keycode sent by the client.
    std::uint16_t expected_key;  ///< Canonical keycode forwarded to the backend.
  };

  const std::array<editing_key_case, 8> cases {{
    {0x7A, 0x0100},  // SDL scancode Undo
    {0x7B, 0x0101},  // SDL scancode Cut
    {0x7C, 0x0102},  // SDL scancode Copy
    {0x7D, 0x0103},  // SDL scancode Paste
    {0x0100, 0x0100},  // Dedicated Undo
    {0x0101, 0x0101},  // Dedicated Cut
    {0x0102, 0x0102},  // Dedicated Copy
    {0x0103, 0x0103},  // Dedicated Paste
  }};

  for (const auto &editing_key : cases) {
    const auto before = context().keyboard->submit_count();

    input::testing::send_keyboard_packet(session, editing_key.client_key, 0, non_normalized, false);
    EXPECT_EQ(context().keyboard->submit_count(), before + 1);
    const auto press_event = context().keyboard->last_submitted_event();
    EXPECT_EQ(press_event.key_code, editing_key.expected_key);
    EXPECT_TRUE(press_event.pressed);

    input::testing::send_keyboard_packet(session, editing_key.client_key, 0, non_normalized, true);
    EXPECT_EQ(context().keyboard->submit_count(), before + 2);
    const auto release_event = context().keyboard->last_submitted_event();
    EXPECT_EQ(release_event.key_code, editing_key.expected_key);
    EXPECT_FALSE(release_event.pressed);
  }

  // Without the non-normalized flag, 0x7A-0x7D are the F11-F14 virtual keys and
  // must pass through untranslated.
  const auto before_fn = context().keyboard->submit_count();
  input::testing::send_keyboard_packet(session, 0x7A, 0, 0, false);
  EXPECT_EQ(context().keyboard->submit_count(), before_fn + 1);
  const auto fn_event = context().keyboard->last_submitted_event();
  EXPECT_EQ(fn_event.key_code, 0x7A);
  EXPECT_TRUE(fn_event.pressed);
  input::testing::send_keyboard_packet(session, 0x7A, 0, 0, true);

  // A normalized F11-F14 keycode (0x807A-0x807D) that also carries the
  // non-normalized flag must remain a function key and not be aliased to an
  // editing key. Only the low byte reaches the backend after prefix stripping.
  const std::array<std::uint16_t, 4> normalized_function_keys {0x807A, 0x807B, 0x807C, 0x807D};
  for (const auto normalized_key : normalized_function_keys) {
    const auto before = context().keyboard->submit_count();
    input::testing::send_keyboard_packet(session, normalized_key, 0, non_normalized, false);
    EXPECT_EQ(context().keyboard->submit_count(), before + 1);
    const auto event = context().keyboard->last_submitted_event();
    EXPECT_EQ(event.key_code, normalized_key & 0x00FF);
    EXPECT_TRUE(event.pressed);
    input::testing::send_keyboard_packet(session, normalized_key, 0, non_normalized, true);
  }
}

TEST_F(InputGamepadSessionTest, RetargetsNativeTouchAndPenWithoutApplyingTheMonitorOffsetTwice) {
  auto session_mail = std::make_shared<safe::mail_raw_t>();
  auto stream_input = input::alloc(session_mail, "absolute-input-client");
  ASSERT_NE(stream_input, nullptr);
  auto &client = platf::virtualhid::get_client_context(input::testing::client_context(stream_input));
  ASSERT_NE(client.touch, nullptr);
  ASSERT_NE(client.pen, nullptr);
  // On macOS the touch workaround replaces contact delivery with Quartz events, so this test
  // exercises the libvirtualhid path it was written for. The fixture restores the configuration.
  config::input.native_pen_touch = false;
  input::testing::set_input_task_sink([](std::shared_ptr<input::input_t>) {
  });
  input::touch_port_t viewport {
    {.offset_x = -1920, .offset_y = -1080, .width = 2560, .height = 1080, .logical_width = 1920, .logical_height = 1080, .env_offset_x = -1920, .env_offset_y = -1080, .output_name = "DP-1"},
    7680,
    4320,
    320.0F,
    0.0F,
    2.0F,
    2.0F,
    3840,
    2160,
  };
  const auto write_float = [](netfloat &target, float value) {
    const auto bits = util::endian::little(std::bit_cast<std::uint32_t>(value));
    std::memcpy(target, &bits, sizeof(bits));
  };
  const auto send_packet = [&]<typename Packet>(Packet &packet, std::uint32_t magic) {
    packet.header.size = util::endian::big<std::uint32_t>(sizeof(packet) - sizeof(packet.header.size));
    packet.header.magic = util::endian::little(magic);
    std::vector<std::uint8_t> bytes(sizeof(packet));
    std::memcpy(bytes.data(), &packet, sizeof(packet));
    input::passthrough(stream_input, std::move(bytes));
    static_cast<void>(input::testing::process_queued_messages(stream_input));
  };
  SS_TOUCH_PACKET touch {};
  touch.eventType = LI_TOUCH_EVENT_DOWN;
  touch.pointerId = util::endian::little<std::uint32_t>(42);
  write_float(touch.x, 0.5F);
  write_float(touch.y, 0.25F);
  write_float(touch.pressureOrDistance, 0.75F);
  SS_PEN_PACKET pen {};
  pen.eventType = LI_TOUCH_EVENT_DOWN;
  pen.toolType = LI_TOOL_TYPE_PEN;
  write_float(pen.x, 0.5F);
  write_float(pen.y, 0.25F);
  write_float(pen.pressureOrDistance, 0.75F);
  for (const auto *name : {"DP-1", "HDMI-A-1"}) {
    viewport.output_name = name;
    session_mail->event<input::touch_port_t>(mail::touch_port)->raise(viewport);
    send_packet(touch, SS_TOUCH_MAGIC);
    const auto contact = client.touch->last_submitted_contact();
    EXPECT_EQ(contact.viewport.output_name, name);
    EXPECT_EQ(contact.viewport.offset_x, viewport.offset_x);
    EXPECT_EQ(contact.viewport.offset_y, viewport.offset_y);
    EXPECT_EQ(contact.viewport.width, 1920);
    EXPECT_EQ(contact.viewport.height, 1080);
    EXPECT_FLOAT_EQ(contact.x, 0.5F);
    EXPECT_FLOAT_EQ(contact.y, 0.25F);
    send_packet(pen, SS_PEN_MAGIC);
    const auto tool = client.pen->last_submitted_tool();
    EXPECT_EQ(tool.viewport.output_name, name);
    EXPECT_EQ(tool.viewport.offset_x, viewport.offset_x);
    EXPECT_EQ(tool.viewport.offset_y, viewport.offset_y);
    EXPECT_FLOAT_EQ(tool.x, 0.5F);
    EXPECT_FLOAT_EQ(tool.y, 0.25F);
    viewport.offset_x = 0;
    viewport.offset_y = 0;
    touch.eventType = LI_TOUCH_EVENT_MOVE;
    pen.eventType = LI_TOUCH_EVENT_MOVE;
  }
  // A capture backend can report monitor scaling before the desktop bounds are available.
  viewport.scalar_tpcoords = 1.0F;
  viewport.env_logical_width = 0;
  viewport.env_logical_height = 0;
  session_mail->event<input::touch_port_t>(mail::touch_port)->raise(viewport);
  send_packet(touch, SS_TOUCH_MAGIC);
  send_packet(pen, SS_PEN_MAGIC);
  EXPECT_FLOAT_EQ(client.touch->last_submitted_contact().x, 0.5F);
  EXPECT_FLOAT_EQ(client.touch->last_submitted_contact().y, 0.25F);
  EXPECT_FLOAT_EQ(client.pen->last_submitted_tool().x, 0.5F);
  EXPECT_FLOAT_EQ(client.pen->last_submitted_tool().y, 0.25F);
  viewport.scalar_tpcoords = 2.0F;
  viewport.logical_width = 0;
  viewport.logical_height = 0;
  session_mail->event<input::touch_port_t>(mail::touch_port)->raise(viewport);
  send_packet(touch, SS_TOUCH_MAGIC);
  send_packet(pen, SS_PEN_MAGIC);
  EXPECT_EQ(client.touch->last_submitted_contact().viewport.width, 1920);
  EXPECT_EQ(client.pen->last_submitted_tool().viewport.width, 1920);
  EXPECT_FLOAT_EQ(client.touch->last_submitted_contact().x, 0.5F);
  EXPECT_FLOAT_EQ(client.pen->last_submitted_tool().x, 0.5F);
  viewport.logical_width = 1920;
  session_mail->event<input::touch_port_t>(mail::touch_port)->raise(viewport);
  send_packet(touch, SS_TOUCH_MAGIC);
  EXPECT_EQ(client.touch->last_submitted_contact().viewport.width, 1920);

  const auto touch_count = client.touch->submit_count();
  const auto pen_count = client.pen->submit_count();
  viewport.logical_width = 0;
  viewport.client_offsetX = viewport.width / 2.0F;
  session_mail->event<input::touch_port_t>(mail::touch_port)->raise(viewport);
  send_packet(touch, SS_TOUCH_MAGIC);
  send_packet(pen, SS_PEN_MAGIC);
  EXPECT_EQ(client.touch->submit_count(), touch_count);
  EXPECT_EQ(client.pen->submit_count(), pen_count);
  viewport.client_offsetX = 0;
  viewport.client_offsetY = viewport.height / 2.0F;
  session_mail->event<input::touch_port_t>(mail::touch_port)->raise(viewport);
  send_packet(touch, SS_TOUCH_MAGIC);
  send_packet(pen, SS_PEN_MAGIC);
  EXPECT_EQ(client.touch->submit_count(), touch_count);
  EXPECT_EQ(client.pen->submit_count(), pen_count);
}

namespace {
  /**
   * @brief Encode an extended pen packet with independent roll and tip azimuth.
   * @param roll Barrel angle.
   * @param azimuth Pen-tip orientation.
   * @param type Protocol transition.
   * @return Exact Foundation wire bytes.
   */
  std::vector<std::uint8_t> extended_pen(std::uint16_t roll, std::uint16_t azimuth, std::uint8_t type = LI_TOUCH_EVENT_MOVE) {
    input::pen_wire::packet_t packet {};
    packet.pen.header = {util::endian::big<std::uint32_t>(36), util::endian::little(input::pen_wire::magic)};
    packet.pen.eventType = type;
    packet.pen.toolType = LI_TOOL_TYPE_PEN;
    packet.pen.rotation = util::endian::little(azimuth);
    packet.barrelRoll = util::endian::little(roll);
    const float half = .5F;
    std::memcpy(packet.pen.x, &half, sizeof(half));
    std::memcpy(packet.pen.y, &half, sizeof(half));
    std::vector<std::uint8_t> bytes(sizeof(packet));
    std::memcpy(bytes.data(), &packet, sizeof(packet));
    return bytes;
  }
}  // namespace

/** @brief Preserve macOS pen samples and reset roll detection on legacy packets. */
TEST_F(InputGamepadSessionTest, BarrelRollAcrossQueuedSamplesAndProtocolChanges) {
  ASSERT_FALSE(task_pool.running());
  config::input.mouse = config::input.native_pen_touch = true;
  auto mail = std::make_shared<safe::mail_raw_t>();
  auto stream_input = input::alloc(mail, "barrel-roll-client");
  mail->event<input::touch_port_t>(mail::touch_port)->raise(input::touch_port_t {{0, 0, 1000, 500, 1000, 500}, 1000, 500, 0, 0, 1, 1, 1000, 500});
  std::vector<platf::pen_input_t> delivered;
  input::testing::set_pen_sink([&](const auto &, const auto &pen) {
    delivered.push_back(pen);
  });
  // Reject invalid extensions before either queueing or observing their roll values.
  for (int i = 0; i < 2; ++i) {
    auto malformed = extended_pen(100 + i, 45);
    malformed.push_back(0);
    input::passthrough(stream_input, std::move(malformed));
  }
  EXPECT_EQ(input::testing::queued_input_packet_count(stream_input), 0);
  input::passthrough(stream_input, extended_pen(0, 45));
  input::passthrough(stream_input, extended_pen(1, 90));
  input::passthrough(stream_input, extended_pen(0, 180));
#ifdef __APPLE__
  input::testing::process_next_input(stream_input);
  ASSERT_EQ(delivered.size(), 1);
  EXPECT_EQ(delivered.back().rotation, 45);
  EXPECT_EQ(delivered.back().barrelRoll, 45);
  EXPECT_EQ(input::testing::queued_input_packet_count(stream_input), 2);
  input::testing::process_next_input(stream_input);
  ASSERT_EQ(delivered.size(), 2);
  EXPECT_EQ(delivered.back().rotation, 90);
  EXPECT_EQ(delivered.back().barrelRoll, 1);
  input::testing::process_next_input(stream_input);
  ASSERT_EQ(delivered.size(), 3);
#else
  input::testing::process_next_input(stream_input);
  ASSERT_EQ(delivered.size(), 1);
#endif
  EXPECT_EQ(delivered.back().rotation, 180);
  EXPECT_EQ(delivered.back().barrelRoll, 0);  // The intermediate 1 proved real roll.
  EXPECT_EQ(input::testing::queued_input_packet_count(stream_input), 0);

  input::passthrough(stream_input, extended_pen(90, 45));
  input::testing::process_next_input(stream_input);
  EXPECT_EQ(delivered.back().barrelRoll, 90);
  EXPECT_EQ(delivered.back().rotation, 45);

  auto legacy = extended_pen(0, 270);
  legacy.resize(sizeof(SS_PEN_PACKET));
  NV_INPUT_HEADER header {util::endian::big<std::uint32_t>(32), util::endian::little<std::uint32_t>(SS_PEN_MAGIC)};
  std::memcpy(legacy.data(), &header, sizeof(header));
#ifdef __APPLE__
  auto earlier_legacy = extended_pen(0, 135);
  earlier_legacy.resize(sizeof(SS_PEN_PACKET));
  std::memcpy(earlier_legacy.data(), &header, sizeof(header));
  input::passthrough(stream_input, std::move(earlier_legacy));
#endif
  input::passthrough(stream_input, std::move(legacy));
#ifdef __APPLE__
  input::testing::process_next_input(stream_input);
  EXPECT_EQ(delivered.back().barrelRoll, 135);
  EXPECT_EQ(input::testing::queued_input_packet_count(stream_input), 1);
#endif
  input::testing::process_next_input(stream_input);
  EXPECT_EQ(delivered.back().barrelRoll, 270);
  input::passthrough(stream_input, extended_pen(0, 30));
  input::testing::process_next_input(stream_input);
  EXPECT_EQ(delivered.back().barrelRoll, 30);
  input::passthrough(stream_input, extended_pen(input::pen_wire::unknown, 60));
  input::testing::process_next_input(stream_input);
  EXPECT_EQ(delivered.back().barrelRoll, 60);

  // Different transitions and tools must remain separate during coalescing.
  input::passthrough(stream_input, extended_pen(20, 90, LI_TOUCH_EVENT_DOWN));
  input::passthrough(stream_input, extended_pen(30, 90, LI_TOUCH_EVENT_UP));
  input::testing::process_next_input(stream_input);
  EXPECT_EQ(delivered.back().eventType, LI_TOUCH_EVENT_DOWN);
  EXPECT_EQ(delivered.back().barrelRoll, 20);
  EXPECT_EQ(input::testing::queued_input_packet_count(stream_input), 1);
  input::testing::process_next_input(stream_input);
  EXPECT_EQ(delivered.back().eventType, LI_TOUCH_EVENT_UP);
  EXPECT_EQ(delivered.back().barrelRoll, 30);
  input::testing::set_pen_sink({});
}

/** @brief Reject stale input after disconnect and restart roll detection on session resume. */
TEST_F(InputGamepadSessionTest, DisconnectClearsQueuedPenAndRollDetection) {
  ASSERT_FALSE(task_pool.running());
  config::input.mouse = true;
  auto mail = std::make_shared<safe::mail_raw_t>();
  auto stream_input = input::alloc(mail, "roll-reset-client");
  input::passthrough(stream_input, extended_pen(0, 90));
  input::passthrough(stream_input, extended_pen(1, 90));
  input::reset(stream_input);
  EXPECT_EQ(input::testing::queued_input_packet_count(stream_input), 0);
  input::passthrough(stream_input, extended_pen(2, 90));
  EXPECT_EQ(input::testing::queued_input_packet_count(stream_input), 0);
  auto resumed = input::alloc(mail, "roll-reset-client");
  EXPECT_EQ(resumed, stream_input);
  mail->event<input::touch_port_t>(mail::touch_port)->raise(input::touch_port_t {{0, 0, 1000, 500, 1000, 500}, 1000, 500, 0, 0, 1, 1, 1000, 500});
  std::uint16_t roll = 0;
  input::testing::set_pen_sink([&](const auto &, const auto &pen) {
    roll = pen.barrelRoll;
  });
  input::passthrough(resumed, extended_pen(0, 120));
  input::testing::process_next_input(resumed);
  EXPECT_EQ(roll, 120);
  input::testing::set_pen_sink({});
}

#ifdef __APPLE__
/** @brief Cancellation and button-only packets reach Quartz even before touch-port metadata exists. */
TEST_F(InputGamepadSessionTest, PenControlPacketsDoNotRequireCoordinates) {
  auto stream_input = input::alloc(std::make_shared<safe::mail_raw_t>(), "pen-controls-client");
  std::vector<platf::pen_input_t> delivered;
  input::testing::set_pen_sink([&](const auto &, const auto &pen) {
    delivered.push_back(pen);
  });
  for (const auto type : {LI_TOUCH_EVENT_BUTTON_ONLY, LI_TOUCH_EVENT_CANCEL, LI_TOUCH_EVENT_CANCEL_ALL, LI_TOUCH_EVENT_HOVER_LEAVE}) {
    input::passthrough(stream_input, extended_pen(input::pen_wire::unknown, LI_ROT_UNKNOWN, type));
    input::testing::process_next_input(stream_input);
    ASSERT_FALSE(delivered.empty());
    EXPECT_EQ(delivered.back().eventType, type);
  }
  input::testing::set_pen_sink({});
}
#endif

#ifdef __APPLE__
TEST(NativeTouchWorkaroundTest, RequiresNearbyTapsWithinTheDoubleClickWindow) {
  using namespace std::chrono_literals;
  using platf::macos::touch_is_double_tap;
  EXPECT_TRUE(touch_is_double_tap({100, 100}, {112, 105}, {1000, 500}, 250ms));
  EXPECT_FALSE(touch_is_double_tap({100, 100}, {112, 105}, {1000, 500}, 251ms));
  EXPECT_FALSE(touch_is_double_tap({100, 100}, {100, 115}, {1000, 500}, 100ms));
}

TEST(NativeTouchWorkaroundTest, UsesSeparateTapAndNormalizedDragThresholds) {
  EXPECT_TRUE(platf::macos::touch_is_stationary({0, 0}, {3, 3}));
  EXPECT_FALSE(platf::macos::touch_is_stationary({0, 0}, {5, 0}));
  EXPECT_FALSE(platf::macos::touch_exceeds_drag_threshold({0, 0}, {19, 0}, {1000, 500}));
  EXPECT_TRUE(platf::macos::touch_exceeds_drag_threshold({0, 0}, {0, 11}, {1000, 500}));
}

TEST(NativeTouchWorkaroundTest, ClassifiesPinchAndDominantScrollAxis) {
  using namespace platf::macos;
  auto mode = touch_gesture_mode::undecided;
  const auto horizontal = classify_touch_motion(measure_touch_motion({0, 0}, {20, 0}, {4, 1}, {24, 1}), 0.01, mode);
  EXPECT_EQ(horizontal.x, 4);
  EXPECT_EQ(horizontal.y, 0);
  EXPECT_EQ(horizontal.magnification, 0);

  mode = touch_gesture_mode::undecided;
  const auto vertical = classify_touch_motion(measure_touch_motion({0, 0}, {20, 0}, {1, -5}, {21, -5}), 0.01, mode);
  EXPECT_EQ(vertical.x, 0);
  EXPECT_EQ(vertical.y, -5);
  EXPECT_EQ(vertical.magnification, 0);

  mode = touch_gesture_mode::undecided;
  const auto pinch = classify_touch_motion(measure_touch_motion({0, 0}, {20, 0}, {4, 1}, {16, 1}), 0.01, mode);
  EXPECT_EQ(pinch.x, 0);
  EXPECT_EQ(pinch.y, 0);
  EXPECT_EQ(pinch.magnification, -8);
}

TEST(NativeTouchWorkaroundTest, RequiresFixedPinchSpeedAdvantage) {
  using namespace platf::macos;
  constexpr double sample_seconds = 0.02;
  const auto threshold = magnify_speed_difference * sample_seconds;
  auto mode = touch_gesture_mode::undecided;
  classify_touch_motion({10, 0, 10 + threshold * 0.9}, sample_seconds, mode);
  EXPECT_EQ(mode, touch_gesture_mode::horizontal);

  mode = touch_gesture_mode::undecided;
  classify_touch_motion({10, 0, 10 + threshold * 1.1}, sample_seconds, mode);
  EXPECT_EQ(mode, touch_gesture_mode::magnify);
}

TEST(NativeTouchWorkaroundTest, OpposingSeparationUpdatesCancelAcrossTheWindow) {
  using namespace platf::macos;
  const auto first = measure_touch_motion({0, 0}, {20, 0}, {10, 0}, {20, 0});
  const auto second = measure_touch_motion({10, 0}, {20, 0}, {10, 0}, {30, 0});
  auto mode = touch_gesture_mode::undecided;
  classify_touch_motion({first.x + second.x, first.y + second.y, first.magnification + second.magnification}, 0.035, mode);
  EXPECT_EQ(mode, touch_gesture_mode::horizontal);
}

TEST(NativeTouchWorkaroundTest, FixedSpeedComparisonIsIndependentOfSampleDuration) {
  using namespace platf::macos;
  for (const double seconds : {1.0 / 60, 1.0 / 120}) {
    for (const double advantage : {0.9, 1.1}) {
      auto mode = touch_gesture_mode::undecided;
      constexpr double midpoint_speed = 100;
      classify_touch_motion({
                              midpoint_speed * seconds,
                              0,
                              (midpoint_speed + magnify_speed_difference * advantage) * seconds,
                            },
                            seconds,
                            mode);
      EXPECT_EQ(mode, advantage > 1 ? touch_gesture_mode::magnify : touch_gesture_mode::horizontal);
    }
  }
}

TEST(NativeTouchWorkaroundTest, PreservesLockedModeWhenMotionChanges) {
  using namespace platf::macos;
  auto mode = touch_gesture_mode::undecided;
  classify_touch_motion(measure_touch_motion({0, 0}, {20, 0}, {0, 0}, {20, 0}), 0.01, mode);
  EXPECT_EQ(mode, touch_gesture_mode::undecided);

  classify_touch_motion(measure_touch_motion({0, 0}, {20, 0}, {4, 1}, {24, 1}), 0.01, mode);
  ASSERT_EQ(mode, touch_gesture_mode::horizontal);
  const auto scroll = classify_touch_motion(measure_touch_motion({0, 0}, {20, 0}, {4, 10}, {18, 10}), 0.01, mode);
  EXPECT_EQ(scroll.x, 1);
  EXPECT_EQ(scroll.y, 0);
  EXPECT_EQ(scroll.magnification, 0);

  mode = touch_gesture_mode::undecided;
  classify_touch_motion(measure_touch_motion({0, 0}, {20, 0}, {-3, 0}, {23, 0}), 0.01, mode);
  ASSERT_EQ(mode, touch_gesture_mode::magnify);
  const auto pinch = classify_touch_motion(measure_touch_motion({0, 0}, {20, 0}, {3, 10}, {24, 10}), 0.01, mode);
  EXPECT_EQ(pinch.x, 0);
  EXPECT_EQ(pinch.y, 0);
  EXPECT_EQ(pinch.magnification, 1);
}
#endif

#ifdef __APPLE__
TEST(MacNativeTouch, RejectsOfflineDisplay) {
  platf::macos::native_touch_t digitizer;
  EXPECT_FALSE(digitizer.connect(UINT32_MAX));
  EXPECT_FALSE(digitizer.connected());
}

TEST(MacNativeTouch, TracksTwoContactsAndReleasesThemIndependently) {
  using namespace mac_touch;
  platf::macos::touch_contacts_t contacts;
  const auto first = contacts.update(LI_TOUCH_EVENT_DOWN, 0, std::array {0.f, 1.f});
  ASSERT_TRUE(first);
  EXPECT_EQ(first->contacts[0].flags, touching | changed | moved);
  EXPECT_EQ(first->contacts[0].x[0], 0);
  EXPECT_EQ(first->contacts[0].y[1], 255);

  const auto second = contacts.update(LI_TOUCH_EVENT_DOWN, UINT32_MAX, std::array {1.f, 0.f});
  ASSERT_TRUE(second);
  EXPECT_EQ(second->contacts[0].id, first->contacts[0].id);
  EXPECT_EQ(second->contacts[0].flags, touching);
  EXPECT_EQ(second->contacts[1].id, 2);
  EXPECT_EQ(second->contacts[1].flags, touching | changed | moved);

  const auto up = contacts.update(LI_TOUCH_EVENT_UP, 0, std::nullopt);
  ASSERT_TRUE(up);
  EXPECT_EQ(up->contacts[0].flags, changed);
  EXPECT_EQ(up->contacts[0].y[1], 255);
  EXPECT_EQ(up->contacts[1].flags, touching);
  EXPECT_TRUE(contacts.active());

  const auto cancelled = contacts.update(LI_TOUCH_EVENT_CANCEL_ALL, 0, std::nullopt);
  ASSERT_TRUE(cancelled);
  EXPECT_EQ(cancelled->contacts[0].id, 0);
  EXPECT_EQ(cancelled->contacts[1].flags, changed);
  EXPECT_FALSE(contacts.active());
}

TEST(MacNativeTouch, EncodesActiveAndEndingContactsForTheSystemDigitizer) {
  mac_touch::report_t report {};
  report.contacts[0] = {mac_touch::touching | mac_touch::moved, 1, {1, 2}, {3, 4}};
  report.contacts[2] = {mac_touch::changed, 3, {5, 6}, {7, 8}};

  const auto hid = mac_touch::encode_hid_report(report);
  EXPECT_EQ(hid.count, 2);
  EXPECT_EQ(hid.contacts[0].flags, 7);
  EXPECT_EQ(hid.contacts[0].id, 1);
  EXPECT_EQ(hid.contacts[0].x[1], 2);
  EXPECT_EQ(hid.contacts[0].y[1], 4);
  EXPECT_EQ(hid.contacts[1].id, 0);
  EXPECT_EQ(hid.contacts[2].flags, 4);
  EXPECT_EQ(hid.contacts[2].id, 3);
  EXPECT_EQ(hid.contacts[2].x[1], 6);
  EXPECT_EQ(hid.contacts[2].y[1], 8);
}

TEST(MacNativeTouch, StartsUnknownContactsOnTheirFirstMove) {
  using namespace mac_touch;
  platf::macos::touch_contacts_t contacts;
  const auto first = contacts.update(LI_TOUCH_EVENT_MOVE, 20, std::array {0.25f, 0.5f});
  ASSERT_TRUE(first);
  EXPECT_EQ(first->contacts[0].id, 1);
  EXPECT_EQ(first->contacts[0].flags, touching | changed | moved);

  const auto second = contacts.update(LI_TOUCH_EVENT_MOVE, 21, std::array {0.75f, 0.5f});
  ASSERT_TRUE(second);
  EXPECT_EQ(second->contacts[0].flags, touching);
  EXPECT_EQ(second->contacts[1].id, 2);
  EXPECT_EQ(second->contacts[1].flags, touching | changed | moved);

  const auto move = contacts.update(LI_TOUCH_EVENT_MOVE, 20, std::array {0.2f, 0.5f});
  ASSERT_TRUE(move);
  EXPECT_EQ(move->contacts[0].id, first->contacts[0].id);
  EXPECT_EQ(move->contacts[0].flags, touching | moved);
  EXPECT_EQ(move->contacts[1].flags, touching);
}

TEST(MacNativeTouch, IgnoresInvalidOrDuplicatePacketsAndReusesReleasedSlots) {
  platf::macos::touch_contacts_t contacts;
  const std::array position {0.5f, 0.5f};
  EXPECT_FALSE(contacts.update(LI_TOUCH_EVENT_MOVE, 1, std::nullopt));
  EXPECT_FALSE(contacts.update(LI_TOUCH_EVENT_UP, 1, std::nullopt));
  EXPECT_FALSE(contacts.update(LI_TOUCH_EVENT_DOWN, 1, std::nullopt));
  for (unsigned i = 0; i < mac_touch::max_contacts; ++i) {
    ASSERT_TRUE(contacts.update(LI_TOUCH_EVENT_DOWN, i, position));
  }
  EXPECT_FALSE(contacts.update(LI_TOUCH_EVENT_DOWN, 1, position));
  EXPECT_FALSE(contacts.update(LI_TOUCH_EVENT_DOWN, mac_touch::max_contacts, position));
  ASSERT_TRUE(contacts.update(LI_TOUCH_EVENT_CANCEL, 1, std::nullopt));
  const auto reused = contacts.update(LI_TOUCH_EVENT_DOWN, mac_touch::max_contacts, position);
  ASSERT_TRUE(reused);
  EXPECT_EQ(reused->contacts[1].id, 2);
  const auto move = contacts.update(LI_TOUCH_EVENT_MOVE, mac_touch::max_contacts, std::array {-1.f, 2.f});
  ASSERT_TRUE(move);
  EXPECT_EQ(move->contacts[1].flags, mac_touch::touching | mac_touch::moved);
  EXPECT_EQ(move->contacts[1].x[0], 0);
  EXPECT_EQ(move->contacts[1].y[1], 255);
}

TEST(MacNativeTouch, KeepsNineTargetsWithinHalfAPointAfterHidQuantization) {
  for (float x : {0.25f, 0.5f, 0.75f}) {
    for (float y : {0.25f, 0.5f, 0.75f}) {
      platf::macos::touch_contacts_t contacts;
      const auto pos = platf::macos::native_touch_t::compensate_position_for_display_scale({x, y}, 2560, 1920, 2752, 2064);
      const auto report = contacts.update(LI_TOUCH_EVENT_DOWN, 1, pos);
      ASSERT_TRUE(report);
      const auto finger = mac_touch::encode_hid_report(*report).contacts[0];
      EXPECT_NEAR((finger.x[0] + 256 * finger.x[1]) * 1376.0 / 65535, x * 1280, 0.5);
      EXPECT_NEAR((finger.y[0] + 256 * finger.y[1]) * 1032.0 / 65535, y * 960, 0.5);
    }
  }
}

TEST(MacNativeTouch, CompensatesPositionWhenActiveModeDiffersFromStreamSize) {
  using platf::macos::native_touch_t;

  // Matching mode and stream size leaves normalized coordinates untouched.
  const auto unchanged = native_touch_t::compensate_position_for_display_scale({0.5f, 0.75f}, 2752, 2064, 2752, 2064);
  EXPECT_FLOAT_EQ(unchanged[0], 0.5f);
  EXPECT_FLOAT_EQ(unchanged[1], 0.75f);

  // Restored 1280x960 HiDPI (2560x1920 pixel) against a 2752x2064 stream scales down proportionally.
  const auto scaled = native_touch_t::compensate_position_for_display_scale({0.5f, 0.5f}, 2560, 1920, 2752, 2064);
  EXPECT_NEAR(scaled[0], 0.5f * (2560.f / 2752.f), 1e-5f);
  EXPECT_NEAR(scaled[1], 0.5f * (1920.f / 2064.f), 1e-5f);

  // Oversized active mode clamps compensated output to [0, 1].
  const auto clamped = native_touch_t::compensate_position_for_display_scale({0.95f, 0.95f}, 3840, 2160, 2560, 1440);
  EXPECT_FLOAT_EQ(clamped[0], 1.f);
  EXPECT_FLOAT_EQ(clamped[1], 1.f);

  // Non-positive dimensions leave the input position unchanged.
  const auto invalid = native_touch_t::compensate_position_for_display_scale({0.25f, 0.75f}, 0, 1920, 2752, 2064);
  EXPECT_FLOAT_EQ(invalid[0], 0.25f);
  EXPECT_FLOAT_EQ(invalid[1], 0.75f);
}
#endif

/**
 * @brief Verify the touchpad wire layout and its normalization helpers.
 */
TEST(TouchpadWireTest, NormalizesWireValuesAndRejectsBadFrameSizes) {
  using namespace input::touchpad_wire;
  EXPECT_FLOAT_EQ(normalize_coordinate(0), 0.0F);
  EXPECT_FLOAT_EQ(normalize_coordinate(coordinate_max), 1.0F);
  EXPECT_FLOAT_EQ(normalize_pressure(0), 0.0F);
  EXPECT_FLOAT_EQ(normalize_pressure(coordinate_max), 1.0F);

  // The size argument is the wire value, which is big-endian on every host.
  const auto declared = util::endian::big<std::uint32_t>(sizeof(frame_packet_t) - sizeof(std::uint32_t));
  EXPECT_TRUE(valid_frame_size(sizeof(frame_packet_t), declared));
  EXPECT_FALSE(valid_frame_size(sizeof(frame_packet_t) - 1, declared));
  EXPECT_FALSE(valid_frame_size(sizeof(frame_packet_t), util::endian::big<std::uint32_t>(sizeof(frame_packet_t))));
}

/**
 * @brief Verify the two touchpad magics are accepted at their exact wire sizes.
 */
TEST(InputPacketValidationTest, AcceptsTouchpadContactsAndFrames) {
  using namespace input::touchpad_wire;

  // Fixed packets are accepted with any buffer at least as large as the structure, while the
  // frame carries its own exact-size check.
  for (std::size_t size = 0; size <= sizeof(packet_t) + 8; ++size) {
    const auto single = make_input_packet(magic, sizeof(packet_t) - sizeof(std::uint32_t), size);
    EXPECT_EQ(input::testing::is_valid_input_packet(single), size >= sizeof(packet_t)) << "single size=" << size;
  }

  for (std::size_t size = 0; size <= sizeof(frame_packet_t) + 8; ++size) {
    const auto frame = make_input_packet(frame_magic, sizeof(frame_packet_t) - sizeof(std::uint32_t), size);
    EXPECT_EQ(input::testing::is_valid_input_packet(frame), size == sizeof(frame_packet_t)) << "frame size=" << size;
  }
}

// A physical trackpad sends one frame per gesture, so the host must lift a contact the next
// frame stopped carrying, otherwise a finger stays down for the rest of the session.
TEST_F(InputGamepadSessionTest, DeliversTouchpadFramesAndLiftsDroppedContacts) {
  auto session_mail = std::make_shared<safe::mail_raw_t>();
  auto stream_input = input::alloc(session_mail, "touchpad-client");
  ASSERT_NE(stream_input, nullptr);
  auto &client = platf::virtualhid::get_client_context(input::testing::client_context(stream_input));
  ASSERT_NE(client.trackpad, nullptr);
  input::testing::set_input_task_sink([](std::shared_ptr<input::input_t>) {
  });

  const auto send_frame = [&](std::uint8_t contact_count, std::uint32_t first_id) {
    input::touchpad_wire::frame_packet_t frame {};
    frame.contact_count = contact_count;
    frame.rotation = util::endian::little<std::uint16_t>(input::touchpad_wire::rotation_unknown);
    frame.device_width_mm = util::endian::little<std::uint16_t>(120);
    frame.device_height_mm = util::endian::little<std::uint16_t>(80);
    for (std::uint8_t i = 0; i < contact_count; ++i) {
      auto &contact = frame.contacts[i];
      contact.event_type = LI_TOUCH_EVENT_DOWN;
      contact.pressure = util::endian::little<std::uint16_t>(32768);
      contact.pointer_id = util::endian::little(first_id + i);
      contact.x = util::endian::little<std::uint16_t>(16384 + i * 16384);
      contact.y = util::endian::little<std::uint16_t>(49152 - i * 16384);
    }
    frame.header.size = util::endian::big<std::uint32_t>(sizeof(frame) - sizeof(frame.header.size));
    frame.header.magic = util::endian::little(input::touchpad_wire::frame_magic);

    std::vector<std::uint8_t> bytes(sizeof(frame));
    std::memcpy(bytes.data(), &frame, sizeof(frame));
    input::passthrough(stream_input, std::move(bytes));
    static_cast<void>(input::testing::process_queued_messages(stream_input));
  };

  send_frame(2, 7);
  const auto contact = client.trackpad->last_submitted_contact();
  EXPECT_EQ(contact.id, 8);
  EXPECT_NEAR(contact.x, 0.5F, 0.001F);
  EXPECT_NEAR(contact.y, 0.5F, 0.001F);
  EXPECT_TRUE(contact.touching);
  EXPECT_TRUE(client.active_trackpad_contacts.contains(7));
  EXPECT_TRUE(client.active_trackpad_contacts.contains(8));

  // The next frame carries only the second contact, so the first is lifted.
  send_frame(1, 8);
  EXPECT_FALSE(client.active_trackpad_contacts.contains(7));
  EXPECT_TRUE(client.active_trackpad_contacts.contains(8));
}

#ifdef __APPLE__
TEST(NativeMouseReport, PreservesSignedAxesAndBothWheelsWithoutPaddingBits) {
  using platf::macos::native_mouse::report;
  using bytes = std::array<std::uint8_t, 7>;
  EXPECT_EQ(report(0xff, -32768, 32767, -128, 127), (bytes {31, 0, 128, 255, 127, 128, 127}));
  EXPECT_EQ(report(0x12, 256, -257), (bytes {18, 0, 1, 255, 254, 0, 0}));
  EXPECT_EQ(report(0, 0, 0), bytes {});
}
#endif

#ifdef __APPLE__
TEST(NativeMouseSession, PreservesQuartzDragAndReleasesAllHidButtonsOnAbsoluteMotion) {
  using namespace platf::macos::native_mouse;
  std::vector<report_t> sent;
  session_t mouse;
  EXPECT_FALSE(mouse.move(1, 2, false));
  mouse.reset([&](const report_t &bytes) {
    sent.push_back(bytes);
    return true;
  });
  EXPECT_FALSE(mouse.move(1, 2, true));
  EXPECT_FALSE(mouse.button(1, true));
  EXPECT_EQ(mouse.wheel(2, true), 2);
  EXPECT_TRUE(sent.empty());
  ASSERT_TRUE(mouse.move(-128, 1024, false));
  EXPECT_TRUE(mouse.active());
  EXPECT_FALSE(mouse.button(0, false));
  EXPECT_FALSE(mouse.button(6, false));
  for (int i = 1; i <= 5; ++i) {
    EXPECT_TRUE(mouse.button(i, false));
    EXPECT_TRUE(mouse.button(i, false));
  }
  ASSERT_EQ(sent.size(), 6u);
  EXPECT_EQ(sent[0], report(0, -128, 1024));
  EXPECT_EQ(sent[2], report(5, 0, 0));
  EXPECT_EQ(sent[3], report(7, 0, 0));
  EXPECT_EQ(sent[4], report(15, 0, 0));
  EXPECT_EQ(sent[5], report(31, 0, 0));
  ASSERT_TRUE(mouse.button(2, true));
  ASSERT_TRUE(mouse.move(4, -2, false));
  EXPECT_EQ(sent.back(), report(27, 4, -2));
  mouse.absolute();
  EXPECT_FALSE(mouse.active());
  EXPECT_EQ(sent.back(), report(0, 0, 0));
  EXPECT_FALSE(mouse.button(3, true));
  ASSERT_TRUE(mouse.move(1, 2, false));
  ASSERT_TRUE(mouse.button(1, false));
  mouse.reset();
  EXPECT_EQ(sent.back(), report(0, 0, 0));
  EXPECT_FALSE(mouse.move(0, 1, false));
}

TEST(NativeMouseSession, SplitsWheelTicksAndReturnsOnlyUndeliveredRemainder) {
  using namespace platf::macos::native_mouse;
  session_t mouse;
  std::vector<report_t> sent;
  mouse.reset([&](const report_t &bytes) {
    sent.push_back(bytes);
    return bytes != report(1, 0, 0, 0, -3);
  });
  ASSERT_TRUE(mouse.move(1, 0, false));
  ASSERT_TRUE(mouse.button(1, false));
  EXPECT_EQ(mouse.wheel(129, false), 0);
  EXPECT_EQ(mouse.wheel(-130, true), -3);
  ASSERT_EQ(sent.size(), 7u);
  EXPECT_EQ(sent[2], report(1, 0, 0, 127));
  EXPECT_EQ(sent[3], report(1, 0, 0, 2));
  EXPECT_EQ(sent[4], report(1, 0, 0, 0, -127));
  EXPECT_EQ(sent.back(), report(0, 0, 0));
  EXPECT_FALSE(mouse.active());
  EXPECT_FALSE(mouse.move(0, 1, false));
}

TEST(NativeMouseSession, FallsBackOnFailedPressOrMotionAndRecoversStuckButtons) {
  using namespace platf::macos::native_mouse;
  std::vector<unsigned> released;
  session_t mouse {[&](unsigned button) {
    released.push_back(button);
  }};
  mouse.reset([](const report_t &) {
    return false;
  });
  EXPECT_FALSE(mouse.move(1, 2, false));
  mouse.reset([](const report_t &r) {
    return r[0] == 0;
  });
  ASSERT_TRUE(mouse.move(1, 2, false));
  EXPECT_FALSE(mouse.button(1, false));
  EXPECT_FALSE(mouse.active());
  mouse.reset([](const report_t &r) {
    return r != report(0, 0, 0);
  });
  ASSERT_TRUE(mouse.move(1, 2, false));
  ASSERT_TRUE(mouse.button(1, false));
  EXPECT_TRUE(mouse.button(1, true));
  EXPECT_FALSE(mouse.active());
  EXPECT_EQ(released, (std::vector<unsigned> {1}));
}
#endif

#ifdef __APPLE__
TEST_F(InputGamepadSessionTest, RoutesRelativeMousePacketsToHidUntilAbsoluteMotionOrFailure) {
  using namespace platf::macos::native_mouse;
  auto session_mail = std::make_shared<safe::mail_raw_t>();
  auto stream = input::alloc(session_mail, "native-mouse-client");
  geometry_display_t display;
  display.width = display.logical_width = display.env_width = display.env_logical_width = 1920;
  display.height = display.logical_height = display.env_height = display.env_logical_height = 1080;
  video::config_t video_config {};
  video_config.width = 1920;
  video_config.height = 1080;
  session_mail->event<input::touch_port_t>(mail::touch_port)->raise(video::make_port(&display, video_config));
  std::vector<report_t> sent;
  input::testing::set_native_mouse_sender(stream, [&](const report_t &bytes) {
    sent.push_back(bytes);
    return true;
  });
  input::testing::send_relative_mouse_packet(stream, 500, -500);
  input::testing::send_mouse_button_packet(stream, BUTTON_RIGHT, false);
  input::testing::send_relative_mouse_packet(stream, 10, 20);
  input::testing::send_absolute_mouse_packet(stream, 100, 200, 1920, 1080);
  ASSERT_EQ(sent.size(), 4u);
  EXPECT_EQ(sent[0], report(0, 500, -500));
  EXPECT_EQ(sent[1], report(2, 0, 0));
  EXPECT_EQ(sent[2], report(2, 10, 20));
  EXPECT_EQ(sent[3], report(0, 0, 0));
  EXPECT_EQ(context().mouse->last_submitted_event().kind, lvh::MouseEventKind::absolute_motion);
  input::testing::set_native_mouse_sender(stream, [](const report_t &) {
    return false;
  });
  input::testing::send_relative_mouse_packet(stream, -6, 7);
  const auto fallback = context().mouse->last_submitted_event();
  EXPECT_EQ(fallback.kind, lvh::MouseEventKind::relative_motion);
  EXPECT_EQ(fallback.x, -6);
  EXPECT_EQ(fallback.y, 7);
}
#endif

#ifdef __APPLE__
TEST(NativeMouseSession, RetriesOnlyTransientFirstReportErrorsWithBoundedWait) {
  using platf::macos::native_mouse::post_report;
  bool first = true;
  int waits = 0;
  auto wait = [&]() {
    ++waits;
  };
  auto post = [&]() {
    return waits == 2 ? kIOReturnSuccess : kIOReturnNotReady;
  };
  EXPECT_EQ(post_report(first, post, wait), kIOReturnSuccess);
  EXPECT_EQ(waits, 2);
  auto offline = []() {
    return kIOReturnOffline;
  };
  EXPECT_EQ(post_report(first, offline, wait), kIOReturnOffline);
  EXPECT_EQ(waits, 2);
  first = true;
  EXPECT_EQ(post_report(first, offline, wait), kIOReturnOffline);
  EXPECT_EQ(waits, 7);
  first = true;
  EXPECT_EQ(post_report(first, []() {
              return kIOReturnError;
            },
                        wait),
            kIOReturnError);
  EXPECT_EQ(waits, 7);
}

TEST(NativeMouseSession, RetriesReleaseWithoutDroppingOtherButtons) {
  using namespace platf::macos::native_mouse;
  session_t mouse;
  int up_attempts = 0;
  mouse.reset([&](const report_t &bytes) {
    return bytes != report(2, 0, 0) || ++up_attempts == 2;
  });
  ASSERT_TRUE(mouse.move(1, 0, false));
  ASSERT_TRUE(mouse.button(1, false));
  ASSERT_TRUE(mouse.button(3, false));
  EXPECT_TRUE(mouse.button(1, true));
  EXPECT_EQ(up_attempts, 2);
  EXPECT_TRUE(mouse.active());
  EXPECT_TRUE(mouse.button(3, true));
}

TEST_F(InputGamepadSessionTest, NativeMouseFailedNeutralUsesQuartzEvenWithoutQuartzDown) {
  using namespace platf::macos::native_mouse;
  auto stream = input::alloc(std::make_shared<safe::mail_raw_t>(), "mouse-release-failure");
  input::testing::set_native_mouse_sender(stream, [](const report_t &bytes) {
    return bytes != report(0, 0, 0);
  });
  input::testing::send_relative_mouse_packet(stream, 1, 0);
  input::testing::send_mouse_button_packet(stream, BUTTON_RIGHT, false);
  input::testing::send_mouse_button_packet(stream, BUTTON_RIGHT, true);
  auto event = context().mouse->last_submitted_event();
  EXPECT_EQ(event.kind, lvh::MouseEventKind::button);
  EXPECT_EQ(event.button, lvh::MouseButton::right);
  EXPECT_FALSE(event.pressed);
}

TEST_F(InputGamepadSessionTest, RefreshReleasesNativeMouseButtonsAcrossSessions) {
  using namespace platf::macos::native_mouse;
  auto released = std::make_shared<int>(0);
  for (auto id : {"first-hid", "second-hid"}) {
    auto stream = input::alloc(std::make_shared<safe::mail_raw_t>(), id);
    input::testing::set_native_mouse_sender(stream, [released](const report_t &bytes) {
      if (bytes == report(0, 0, 0)) {
        ++*released;
      }
      return true;
    });
    input::testing::send_relative_mouse_packet(stream, 2, 0);
    input::testing::send_mouse_button_packet(stream, BUTTON_X2, false);
  }
  input::refresh_virtual_input();
  EXPECT_EQ(*released, 2);
  input::refresh_virtual_input();
  EXPECT_EQ(*released, 2);
}
#endif
