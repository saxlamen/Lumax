/**
 * @file src/input.cpp
 * @brief Definitions for gamepad, keyboard, and mouse input handling.
 */
#include <cstdint>
extern "C" {
#include <moonlight-common-c/src/Input.h>
#include <moonlight-common-c/src/Limelight.h>
}

// standard includes
#include <algorithm>
#include <bitset>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <functional>
#include <list>
#include <map>
#include <memory>
#include <mutex>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_map>

// lib includes
#include <boost/endian/buffers.hpp>

// local includes
#include "apple_pencil_side_buttons.h"
#include "config.h"
#include "globals.h"
#include "input.h"
#include "logging.h"
#include "mac_trackpad_gesture.h"
#include "pen_barrel_roll.h"
#include "platform/common.h"
#include "platform/virtualhid_input.h"
#include "thread_pool.h"
#include "touchpad_wire.h"
#include "utility.h"
#ifdef __APPLE__
  #include "platform/macos/native_mouse.h"
  #include "platform/macos/native_touch.h"
  #include "platform/macos/native_touch_workaround.h"
  #include "platform/macos/pen.h"
  #include "platform/macos/smooth_scroll.h"
#endif

// Win32 WHEEL_DELTA constant
#ifndef WHEEL_DELTA
constexpr int WHEEL_DELTA = 120;  ///< Standard Windows wheel delta used to normalize scroll events.
#endif

using namespace std::literals;

namespace input {

  constexpr auto MAX_GAMEPADS = std::min((std::size_t) platf::MAX_GAMEPADS, sizeof(std::int16_t) * 8);  ///< Maximum gamepads representable by the active gamepad mask.
/**
 * @def DISABLE_LEFT_BUTTON_DELAY
 * @brief Macro for DISABLE LEFT BUTTON DELAY.
 */
#define DISABLE_LEFT_BUTTON_DELAY ((thread_pool_util::ThreadPool::task_id_t) 0x01)
/**
 * @def ENABLE_LEFT_BUTTON_DELAY
 * @brief Macro for ENABLE LEFT BUTTON DELAY.
 */
#define ENABLE_LEFT_BUTTON_DELAY nullptr

  constexpr auto VKEY_SHIFT = 0x10;  ///< Windows virtual-key code for shift.
  constexpr auto VKEY_LSHIFT = 0xA0;  ///< Windows virtual-key code for lshift.
  constexpr auto VKEY_RSHIFT = 0xA1;  ///< Windows virtual-key code for rshift.
  constexpr auto VKEY_CONTROL = 0x11;  ///< Windows virtual-key code for control.
  constexpr auto VKEY_LCONTROL = 0xA2;  ///< Windows virtual-key code for lcontrol.
  constexpr auto VKEY_RCONTROL = 0xA3;  ///< Windows virtual-key code for rcontrol.
  constexpr auto VKEY_MENU = 0x12;  ///< Windows virtual-key code for menu.
  constexpr auto VKEY_LMENU = 0xA4;  ///< Windows virtual-key code for lmenu.
  constexpr auto VKEY_RMENU = 0xA5;  ///< Windows virtual-key code for rmenu.

  constexpr auto SS_KEY_UNDO = 0x0100;  ///< Non-normalized client keycode for undo.
  constexpr auto SS_KEY_CUT = 0x0101;  ///< Non-normalized client keycode for cut.
  constexpr auto SS_KEY_COPY = 0x0102;  ///< Non-normalized client keycode for copy.
  constexpr auto SS_KEY_PASTE = 0x0103;  ///< Non-normalized client keycode for paste.

  constexpr auto SS_SCANCODE_UNDO = 0x7A;  ///< SDL scancode delivered for undo when non-normalized.
  constexpr auto SS_SCANCODE_CUT = 0x7B;  ///< SDL scancode delivered for cut when non-normalized.
  constexpr auto SS_SCANCODE_COPY = 0x7C;  ///< SDL scancode delivered for copy when non-normalized.
  constexpr auto SS_SCANCODE_PASTE = 0x7D;  ///< SDL scancode delivered for paste when non-normalized.

  /**
   * @brief Enumerates supported button state options.
   */
  enum class button_state_e {
    NONE,  ///< No button state
    DOWN,  ///< Button is down
    UP  ///< Button is up
  };

  /**
   * @brief Allocate an available input slot identifier.
   *
   * @param gamepad_mask Gamepad mask.
   * @return Allocated ID object, or null when unavailable.
   */
  template<std::size_t N>
  int alloc_id(std::bitset<N> &gamepad_mask) {
    for (int x = 0; x < gamepad_mask.size(); ++x) {
      if (!gamepad_mask[x]) {
        gamepad_mask[x] = true;
        return x;
      }
    }

    return -1;
  }

  /**
   * @brief Release ID resources.
   *
   * @param gamepad_mask Gamepad mask.
   * @param id Identifier for the controller, session, display, or resource.
   */
  template<std::size_t N>
  void free_id(std::bitset<N> &gamepad_mask, int id) {
    gamepad_mask[id] = false;
  }

  /**
   * @brief Packed identifier for a pressed key and its modifier flags.
   */
  using key_press_id_t = uint32_t;

  /**
   * @brief Create a key-press identifier from the virtual-key code and flags.
   *
   * @param vk Virtual-key code from the client input packet.
   * @param flags Bit flags that modify the requested operation.
   * @return Constructed kpid object.
   */
  key_press_id_t make_kpid(uint16_t vk, uint8_t flags) {
    return (key_press_id_t) vk << 8 | flags;
  }

  /**
   * @brief Extract the virtual-key code from a packed key-press identifier.
   *
   * @param kpid Key-press identifier containing the virtual-key code and flags.
   * @return Virtual-key code stored in the high byte.
   */
  uint16_t vk_from_kpid(key_press_id_t kpid) {
    return kpid >> 8;
  }

  /**
   * @brief Extract the modifier flags from a packed key-press identifier.
   *
   * @param kpid Key-press identifier containing the virtual-key code and flags.
   * @return Modifier flags stored in the low byte.
   */
  uint8_t flags_from_kpid(key_press_id_t kpid) {
    return kpid & 0xFF;
  }

  /**
   * @brief Convert a little-endian netfloat to a native endianness float.
   * @param f Little-endian network float bytes.
   * @return Floating-point value decoded for the host CPU.
   */
  float from_netfloat(const netfloat f) {
    return boost::endian::endian_load<float, sizeof(float), boost::endian::order::little>(f);
  }

  /**
   * @brief Convert a little-endian netfloat to a native float and clamp it to a range.
   * @param f Little-endian network float bytes.
   * @param min The minimium value for clamping.
   * @param max The maximum value for clamping.
   * @return Decoded floating-point value clamped between min and max.
   */
  float from_clamped_netfloat(const netfloat f, float min, float max) {
    return std::clamp(from_netfloat(f), min, max);
  }

  static task_pool_util::TaskPool::task_id_t key_press_repeat_id {};

  /**
   * @brief Press state retained so releases and repeats use the key's original identity.
   */
  struct key_press_state_t {
    bool pressed = false;  ///< Whether the key is held.
    bool extended = false;  ///< Whether its press identified an extended key.
  };

  static std::unordered_map<key_press_id_t, key_press_state_t> key_press {};
  // Indexed by the Moonlight button ID (BUTTON_LEFT = 1 through BUTTON_X2 = 5); slot 0 is unused.
  static std::array<std::uint8_t, BUTTON_X2 + 1> mouse_press {};

  static platf::input_t platf_input;
#ifdef SUNSHINE_TESTS
  /**
   * @brief Recorder that unit tests install in place of the platform keyboard.
   *
   * @return Mutable reference to the recorder, empty when no test installed one.
   */
  std::function<void(const testing::keyboard_event_t &)> &keyboard_sink() {
    static std::function<void(const testing::keyboard_event_t &)> sink;
    return sink;
  }

  /**
   * @brief Return the optional callback for observing queued packet dispatch in tests.
   *
   * @return Mutable test callback.
   */
  std::function<void(std::uint32_t)> &input_packet_hook() {
    static std::function<void(std::uint32_t)> hook;
    return hook;
  }

  /**
   * @brief Return the optional callback for observing input task scheduling in tests.
   *
   * @return Mutable test callback.
   */
  std::function<void(std::shared_ptr<input_t>)> &input_task_sink() {
    static std::function<void(std::shared_ptr<input_t>)> sink;
    return sink;
  }
#endif
#ifdef SUNSHINE_TESTS
  /** @brief Optional observer replacing platform pen delivery in protocol tests. */
  std::function<void(const platf::touch_port_t &, const platf::pen_input_t &)> pen_sink;
#endif

  /**
   * @brief Deliver a normalized pen sample to its per-client backend.
   * @param input Stream owning the tablet.
   * @param viewport Normalized desktop viewport.
   * @param pen Normalized pen state.
   */
  void emit_pen(const std::shared_ptr<input_t> &input, const platf::touch_port_t &viewport, const platf::pen_input_t &pen);

  static std::bitset<platf::MAX_GAMEPADS> gamepadMask {};

  /**
   * @brief Release all platform resources associated with a virtual gamepad.
   *
   * @param platform_input Platf input.
   * @param id Identifier for the controller, session, display, or resource.
   */
  void free_gamepad(platf::input_t &platform_input, int id) {
    platf::gamepad_update(platform_input, id, platf::gamepad_state_t {});
    platf::free_gamepad(platform_input, id);

    free_id(gamepadMask, id);
  }

  /**
   * @brief Per-client gamepad slot and feedback state.
   */
  struct gamepad_t {
    /**
     * @brief Initialize an unassigned gamepad slot with no pending button timeout.
     */
    gamepad_t() = default;

    ~gamepad_t() {
      if (id >= 0) {
        if (task_pool.running()) {
          task_pool.push([id = this->id]() {
            ::input::free_gamepad(platf_input, id);
          });
        } else {
          ::input::free_gamepad(platf_input, id);
        }
      }
    }

    platf::gamepad_state_t gamepad_state {};  ///< Gamepad state.

    thread_pool_util::ThreadPool::task_id_t back_timeout_id {};  ///< Back timeout ID.

    int id {-1};  ///< Global gamepad slot assigned to this client controller, or -1 when unassigned.

    // When emulating the HOME button, we may need to artificially release the back button.
    // Afterwards, the gamepad state on sunshine won't match the state on Moonlight.
    // To prevent Sunshine from sending erroneous input data to the active application,
    // Sunshine forces the button to be in a specific state until the gamepad state matches that of
    // Moonlight once more.
    button_state_e back_button_state {button_state_e::NONE};  ///< Back button state.
  };

  /**
   * @brief Tracks the side-specific client keys that contribute to one modifier flag.
   */
  struct modifier_state_t {
    /**
     * @brief Return whether any key for this modifier remains pressed.
     *
     * @return `true` when the generic, left, or right key is pressed.
     */
    [[nodiscard]] bool any_pressed() const {
      return generic_pressed || left_pressed || right_pressed;
    }

    bool generic_pressed = false;  ///< Whether the side-less modifier key is pressed.
    bool left_pressed = false;  ///< Whether the left modifier key is pressed.
    bool right_pressed = false;  ///< Whether the right modifier key is pressed.
  };

#ifdef __APPLE__
  /** @brief Per-session nativeTouchWorkaround contact and button state. */
  struct native_touch_state_t {
    std::map<std::uint32_t, CGPoint> contacts;  ///< Active contacts in stable ID order.
    std::chrono::steady_clock::time_point pair_sample_started {};  ///< Receipt time of the initial MOVE baseline.
    std::chrono::steady_clock::time_point pair_sample_latest {};  ///< Receipt time of the last MOVE included in the estimate.
    std::array<CGPoint, 2> previous_pair {};  ///< Pair positions after the last movement packet.
    platf::macos::touch_motion_t pending_pair_motion {};  ///< Signed changes accumulated in the current window.
    CGPoint origin {};  ///< Initial single-contact position.
    CGSize extent {};  ///< Capture display dimensions for the drag threshold.
    std::chrono::steady_clock::time_point down_time {};  ///< Start of the single-contact gesture.
    bool cursor_started = false;  ///< Whether single-finger movement has been sent.
    bool stationary = true;  ///< Whether the finger stayed within the tap dead zone.
    bool right_clicked = false;  ///< Whether long press consumed the single-contact gesture.
    CGPoint mouse_position {};  ///< Last single-contact position.
    CGPoint last_tap_position {};  ///< Position of the previous eligible left click.
    std::optional<std::chrono::steady_clock::time_point> last_tap_up;  ///< Previous eligible touch-up time.
    int left_click_count = 1;  ///< Matching click count for both left-button transitions.
    CGPoint right_position {};  ///< Position of a pending right-button release.
    bool left_down = false;  ///< Whether the workaround owns a pressed left button.
    bool multi_touch = false;  ///< Whether the current sequence has entered multi-touch.
    platf::macos::touch_gesture_mode gesture_mode = platf::macos::touch_gesture_mode::undecided;  ///< Locked two-finger output mode.
    bool magnifying = false;  ///< Whether Quartz received a magnify begin.
    thread_pool_util::ThreadPool::task_id_t cursor_task = nullptr;  ///< Deadline for the second finger to join before moving the cursor.
    thread_pool_util::ThreadPool::task_id_t tap_task = nullptr;  ///< Short left-click release deadline.
    thread_pool_util::ThreadPool::task_id_t hold_task = nullptr;  ///< Long-press deadline.
    thread_pool_util::ThreadPool::task_id_t right_task = nullptr;  ///< Right-button release deadline.
    thread_pool_util::ThreadPool::task_id_t sample_task = nullptr;  ///< Two-contact sample deadline.
  };
#endif

  /**
   * @brief Input emulation settings loaded from configuration.
   */
  struct input_t {
    /**
     * @brief Enumerates supported shortkey options.
     */
    enum shortkey_e {
      CTRL = 0x1,  ///< Control key
      ALT = 0x2,  ///< Alt key
      SHIFT = 0x4,  ///< Shift key
      SHORTCUT = CTRL | ALT | SHIFT  ///< Shortcut combination
    };

    /**
     * @brief Construct input state with default controller slots and scroll accumulators.
     *
     * @param touch_port_event Event carrying the active touch port.
     * @param feedback_queue Queue used for controller feedback.
     */
    input_t(
      safe::mail_raw_t::event_t<input::touch_port_t> touch_port_event,
      platf::feedback_queue_t feedback_queue
    ):
        touch_port_event {std::move(touch_port_event)},
        feedback_queue {std::move(feedback_queue)} {
    }

    // Keep track of alt+ctrl+shift key combo
    int shortcutFlags {};  ///< Shortcut flags.

    modifier_state_t shift_keys;  ///< Client Shift keys contributing to the aggregate Shift flag.
    modifier_state_t control_keys;  ///< Client Control keys contributing to the aggregate Control flag.
    modifier_state_t alt_keys;  ///< Client Alt keys contributing to the aggregate Alt flag.

    std::vector<gamepad_t> gamepads {MAX_GAMEPADS};  ///< Virtual gamepad slots tracked for the stream.
    std::unique_ptr<platf::client_input_t> client_context {platf::allocate_client_input_context(platf_input)};  ///< Client context.

    safe::mail_raw_t::event_t<input::touch_port_t> touch_port_event;  ///< Touch port event.
    platf::feedback_queue_t feedback_queue;  ///< Queue used to deliver controller feedback to the platform backend.

    /** @brief A validated packet and its receipt time when used by native pen input. */
    struct queued_input_t {
      std::vector<uint8_t> bytes;  ///< Validated wire payload.
      std::chrono::steady_clock::time_point received_at {};  ///< Host arrival time for macOS pen packets.
    };

    std::list<queued_input_t> input_queue;  ///< Validated input packets waiting for processing.
    std::mutex input_queue_lock;  ///< Input queue lock.
    bool input_task_scheduled {};  ///< Whether one worker task owns packet dispatch for this stream; guarded by input_queue_lock.
    pen_wire::roll_probe_t pen_roll_probe;  ///< Per-session hardware observations, protected by the queue lock.
    std::uint64_t input_generation = 0;  ///< Prevent old queued tasks from consuming resumed-session packets.
    bool input_stopped = false;  ///< Reject stale packets after disconnect until the session resumes.
    std::chrono::steady_clock::time_point next_invalid_pen_warning {};  ///< Rate limit malformed extension warnings.

    thread_pool_util::ThreadPool::task_id_t mouse_left_button_timeout {};  ///< Mouse left button timeout.

#ifdef __APPLE__
    std::optional<CGPoint> apple_pencil_squeeze_position;  ///< Start location of the active squeeze.
    bool mac_magnify_active = false;  ///< Whether the client has an active Quartz magnification.
    bool mac_rotate_active = false;  ///< Whether the client has an active Quartz rotation.
    bool scroll_brake_left_down = false;  ///< Left press consumed to brake inertia, awaiting release.
    native_touch_state_t native_touch;  ///< Touchscreen compatibility state.
    /** @brief Send emergency releases directly since HID downs bypass mouse_press. */
    platf::macos::native_mouse::session_t native_mouse {[](unsigned button) {
      if (platf_input && !mouse_press[button]) {
        platf::button_mouse(platf_input, button, true);
      }
    }};
    platf::macos::native_touch_t native_digitizer;  ///< Native touchscreen for this stream.
    unsigned touch_samples = 0;  ///< Contact starts traced in this diagnostic session.
    unsigned mouse_samples = 0;  ///< Left clicks traced in this diagnostic session.
    std::array<float, 6> last_absolute {};  ///< Latest absolute packet and mapped coordinates.
    bool relative_mouse_positioned = false;  ///< Whether the remote relative mouse has started on the capture display.
#endif
    input::touch_port_t touch_port {{0, 0, 0, 0, 0, 0}, 0, 0, 0.0f, 0.0f, 1.0f, 1.0f, 0, 0};  ///< Touch coordinate bounds for the current stream.

    int32_t accumulated_vscroll_delta {};  ///< Accumulated vscroll delta.
    int32_t accumulated_hscroll_delta {};  ///< Accumulated hscroll delta.
  };

  void emit_pen(const std::shared_ptr<input_t> &input, const platf::touch_port_t &viewport, const platf::pen_input_t &pen) {
#ifdef SUNSHINE_TESTS
    if (pen_sink) {
      pen_sink(viewport, pen);
      return;
    }
#endif
    platf::pen_update(input->client_context.get(), viewport, pen);
  }

  /**
   * @brief Hash string-like session identifiers without allocating temporary strings.
   */
  struct transparent_string_hash_t {
    using is_transparent = void;  ///< Enable heterogeneous unordered-map lookup.

    /**
     * @brief Hash a string view.
     *
     * @param value Session identifier to hash.
     * @return Hash value for the supplied identifier.
     */
    std::size_t operator()(const std::string_view value) const noexcept {
      return std::hash<std::string_view> {}(value);
    }
  };

  using retained_input_map_t = std::unordered_map<
    std::string,
    std::shared_ptr<input_t>,
    transparent_string_hash_t,
    std::equal_to<>>;  ///< Retained inputs keyed by paired-client identity.

  /**
   * @brief Synchronized storage for retained input sessions.
   */
  struct retained_input_state_t {
    std::mutex mutex;  ///< Synchronizes retained session access across transport threads.
    retained_input_map_t inputs;  ///< Paused input sessions keyed by paired-client identity.
  };

  /**
   * @brief Access process-wide retained input session storage.
   *
   * @return Mutable retained input session state.
   */
  retained_input_state_t &retained_input_state() {
    static retained_input_state_t state;
    return state;
  }

  /**
   * @brief Execute lifecycle work on the input task thread when it is running.
   *
   * @tparam Function Callable type.
   * @param function Lifecycle operation to execute.
   */
  template<typename Function>
  void dispatch_input_task(Function &&function) {
    if (task_pool.running()) {
      task_pool.push(std::forward<Function>(function));
    } else {
      std::forward<Function>(function)();
    }
  }

  /**
   * @brief Destroy the virtual gamepads owned by retained input sessions.
   *
   * @param input Retained input session whose gamepads should be destroyed.
   */
  void destroy_gamepads(const std::shared_ptr<input_t> &input) {
#ifdef __APPLE__
    input->native_mouse.reset();
#endif
    for (auto &gamepad : input->gamepads) {
      if (gamepad.back_timeout_id) {
        task_pool.cancel(gamepad.back_timeout_id);
        gamepad.back_timeout_id = nullptr;
      }
      if (gamepad.id >= 0) {
        ::input::free_gamepad(platf_input, gamepad.id);
        gamepad.id = -1;
      }
      gamepad.gamepad_state = {};
      gamepad.back_button_state = button_state_e::NONE;
    }
  }

  /**
   * @brief Destroy the virtual gamepads owned by retained input sessions.
   *
   * @param inputs Retained input sessions whose gamepads should be destroyed.
   */
  void destroy_gamepads(const retained_input_map_t &inputs) {
    for (const auto &[session_id, input] : inputs) {
      static_cast<void>(session_id);
      destroy_gamepads(input);
    }
  }

  /**
   * @brief Rebind retained input state to a resumed stream mailbox.
   *
   * @param input Retained input state.
   * @param mail Mailbox for the resumed stream connection.
   */
  void rebind_input(const std::shared_ptr<input_t> &input, const safe::mail_t &mail) {
    input->touch_port_event = mail->event<input::touch_port_t>(mail::touch_port);
    input->feedback_queue = mail->queue<platf::gamepad_feedback_msg_t>(mail::gamepad_feedback);

    for (int client_index = 0; client_index < input->gamepads.size(); ++client_index) {
      auto &gamepad = input->gamepads[client_index];
      if (gamepad.id < 0) {
        continue;
      }

      if (platf::rebind_gamepad(platf_input, {gamepad.id, static_cast<std::uint8_t>(client_index)}, input->feedback_queue) != 0) {
        free_id(gamepadMask, gamepad.id);
        gamepad.id = -1;
      }
    }
  }

  /**
   * @brief Apply shortcut based on VKEY
   * @param keyCode The VKEY code
   * @return 0 if no shortcut applied, > 0 if shortcut applied.
   */
  inline int apply_shortcut(short keyCode) {
    constexpr auto VK_F1 = 0x70;
    constexpr auto VK_F13 = 0x7C;

    BOOST_LOG(debug) << "Apply Shortcut: 0x"sv << util::hex((std::uint8_t) keyCode).to_string_view();

    if (keyCode >= VK_F1 && keyCode <= VK_F13) {
      mail::man->event<int>(mail::switch_display)->raise(keyCode - VK_F1);
      return 1;
    }

    switch (keyCode) {
      case 0x4E /* VKEY_N */:
        {
          // Toggle atomically so concurrent shortcut presses each take effect.
          bool visible = display_cursor.load();
          while (!display_cursor.compare_exchange_weak(visible, !visible)) {
            // A failed comparison refreshes visible for the next attempt.
          }
          config::save_show_cursor(!visible);
          return 1;
        }
    }

    return 0;
  }

  /**
   * @brief Write a debug log representation of the input packet.
   *
   * @param packet Protocol packet being processed.
   */
  void print(PNV_REL_MOUSE_MOVE_PACKET packet) {
    BOOST_LOG(debug)
      << "--begin relative mouse move packet--"sv << std::endl
      << "deltaX ["sv << util::endian::big(packet->deltaX) << ']' << std::endl
      << "deltaY ["sv << util::endian::big(packet->deltaY) << ']' << std::endl
      << "--end relative mouse move packet--"sv;
  }

  /**
   * @brief Write a debug log representation of the input packet.
   *
   * @param packet Protocol packet being processed.
   */
  void print(PNV_ABS_MOUSE_MOVE_PACKET packet) {
    BOOST_LOG(debug)
      << "--begin absolute mouse move packet--"sv << std::endl
      << "x      ["sv << util::endian::big(packet->x) << ']' << std::endl
      << "y      ["sv << util::endian::big(packet->y) << ']' << std::endl
      << "width  ["sv << util::endian::big(packet->width) << ']' << std::endl
      << "height ["sv << util::endian::big(packet->height) << ']' << std::endl
      << "--end absolute mouse move packet--"sv;
  }

  /**
   * @brief Write a debug log representation of the input packet.
   *
   * @param packet Protocol packet being processed.
   */
  void print(PNV_MOUSE_BUTTON_PACKET packet) {
    BOOST_LOG(debug)
      << "--begin mouse button packet--"sv << std::endl
      << "action ["sv << util::hex(packet->header.magic).to_string_view() << ']' << std::endl
      << "button ["sv << util::hex(packet->button).to_string_view() << ']' << std::endl
      << "--end mouse button packet--"sv;
  }

  /**
   * @brief Write a debug log representation of the input packet.
   *
   * @param packet Protocol packet being processed.
   */
  void print(PNV_SCROLL_PACKET packet) {
    BOOST_LOG(debug)
      << "--begin mouse scroll packet--"sv << std::endl
      << "scrollAmt1 ["sv << util::endian::big(packet->scrollAmt1) << ']' << std::endl
      << "--end mouse scroll packet--"sv;
  }

  /**
   * @brief Write a debug log representation of the input packet.
   *
   * @param packet Protocol packet being processed.
   */
  void print(PSS_HSCROLL_PACKET packet) {
    BOOST_LOG(debug)
      << "--begin mouse hscroll packet--"sv << std::endl
      << "scrollAmount ["sv << util::endian::big(packet->scrollAmount) << ']' << std::endl
      << "--end mouse hscroll packet--"sv;
  }

  /**
   * @brief Write a debug log representation of the input packet.
   *
   * @param packet Protocol packet being processed.
   */
  void print(PNV_KEYBOARD_PACKET packet) {
    BOOST_LOG(debug)
      << "--begin keyboard packet--"sv << std::endl
      << "keyAction ["sv << util::hex(packet->header.magic).to_string_view() << ']' << std::endl
      << "keyCode ["sv << util::hex(packet->keyCode).to_string_view() << ']' << std::endl
      << "modifiers ["sv << util::hex(packet->modifiers).to_string_view() << ']' << std::endl
      << "flags ["sv << util::hex(packet->flags).to_string_view() << ']' << std::endl
      << "--end keyboard packet--"sv;
  }

  /**
   * @brief Write a debug log representation of the input packet.
   *
   * @param packet Protocol packet being processed.
   */
  void print(PNV_UNICODE_PACKET packet) {
    std::string text(packet->text, util::endian::big(packet->header.size) - sizeof(packet->header.magic));
    BOOST_LOG(debug)
      << "--begin unicode packet--"sv << std::endl
      << "text ["sv << text << ']' << std::endl
      << "--end unicode packet--"sv;
  }

  /**
   * @brief Write a debug log representation of the input packet.
   *
   * @param packet Protocol packet being processed.
   */
  void print(PNV_MULTI_CONTROLLER_PACKET packet) {
    // Moonlight spams controller packet even when not necessary
    BOOST_LOG(verbose)
      << "--begin controller packet--"sv << std::endl
      << "controllerNumber ["sv << packet->controllerNumber << ']' << std::endl
      << "activeGamepadMask ["sv << util::hex(packet->activeGamepadMask).to_string_view() << ']' << std::endl
      << "buttonFlags ["sv << util::hex((uint32_t) packet->buttonFlags | (packet->buttonFlags2 << 16)).to_string_view() << ']' << std::endl
      << "leftTrigger ["sv << util::hex(packet->leftTrigger).to_string_view() << ']' << std::endl
      << "rightTrigger ["sv << util::hex(packet->rightTrigger).to_string_view() << ']' << std::endl
      << "leftStickX ["sv << packet->leftStickX << ']' << std::endl
      << "leftStickY ["sv << packet->leftStickY << ']' << std::endl
      << "rightStickX ["sv << packet->rightStickX << ']' << std::endl
      << "rightStickY ["sv << packet->rightStickY << ']' << std::endl
      << "--end controller packet--"sv;
  }

  /**
   * @brief Prints a touch packet.
   * @param packet The touch packet.
   */
  void print(PSS_TOUCH_PACKET packet) {
    BOOST_LOG(debug)
      << "--begin touch packet--"sv << std::endl
      << "eventType ["sv << util::hex(packet->eventType).to_string_view() << ']' << std::endl
      << "pointerId ["sv << util::hex(packet->pointerId).to_string_view() << ']' << std::endl
      << "x ["sv << from_netfloat(packet->x) << ']' << std::endl
      << "y ["sv << from_netfloat(packet->y) << ']' << std::endl
      << "pressureOrDistance ["sv << from_netfloat(packet->pressureOrDistance) << ']' << std::endl
      << "contactAreaMajor ["sv << from_netfloat(packet->contactAreaMajor) << ']' << std::endl
      << "contactAreaMinor ["sv << from_netfloat(packet->contactAreaMinor) << ']' << std::endl
      << "rotation ["sv << (uint32_t) packet->rotation << ']' << std::endl
      << "--end touch packet--"sv;
  }

  /**
   * @brief Prints a pen packet.
   * @param packet The pen packet.
   */
  void print(PSS_PEN_PACKET packet) {
    BOOST_LOG(debug)
      << "--begin pen packet--"sv << std::endl
      << "eventType ["sv << util::hex(packet->eventType).to_string_view() << ']' << std::endl
      << "toolType ["sv << util::hex(packet->toolType).to_string_view() << ']' << std::endl
      << "penButtons ["sv << util::hex(packet->penButtons).to_string_view() << ']' << std::endl
      << "x ["sv << from_netfloat(packet->x) << ']' << std::endl
      << "y ["sv << from_netfloat(packet->y) << ']' << std::endl
      << "pressureOrDistance ["sv << from_netfloat(packet->pressureOrDistance) << ']' << std::endl
      << "contactAreaMajor ["sv << from_netfloat(packet->contactAreaMajor) << ']' << std::endl
      << "contactAreaMinor ["sv << from_netfloat(packet->contactAreaMinor) << ']' << std::endl
      << "rotation ["sv << (uint32_t) packet->rotation << ']' << std::endl
      << "tilt ["sv << (uint32_t) packet->tilt << ']' << std::endl
      << "--end pen packet--"sv;
  }

  /**
   * @brief Prints a controller arrival packet.
   * @param packet The controller arrival packet.
   */
  void print(PSS_CONTROLLER_ARRIVAL_PACKET packet) {
    BOOST_LOG(debug)
      << "--begin controller arrival packet--"sv << std::endl
      << "controllerNumber ["sv << (uint32_t) packet->controllerNumber << ']' << std::endl
      << "type ["sv << util::hex(packet->type).to_string_view() << ']' << std::endl
      << "capabilities ["sv << util::hex(packet->capabilities).to_string_view() << ']' << std::endl
      << "supportedButtonFlags ["sv << util::hex(packet->supportedButtonFlags).to_string_view() << ']' << std::endl
      << "--end controller arrival packet--"sv;
  }

  /**
   * @brief Prints a controller touch packet.
   * @param packet The controller touch packet.
   */
  void print(PSS_CONTROLLER_TOUCH_PACKET packet) {
    BOOST_LOG(debug)
      << "--begin controller touch packet--"sv << std::endl
      << "controllerNumber ["sv << (uint32_t) packet->controllerNumber << ']' << std::endl
      << "eventType ["sv << util::hex(packet->eventType).to_string_view() << ']' << std::endl
      << "pointerId ["sv << util::hex(packet->pointerId).to_string_view() << ']' << std::endl
      << "x ["sv << from_netfloat(packet->x) << ']' << std::endl
      << "y ["sv << from_netfloat(packet->y) << ']' << std::endl
      << "pressure ["sv << from_netfloat(packet->pressure) << ']' << std::endl
      << "--end controller touch packet--"sv;
  }

  /**
   * @brief Prints a controller motion packet.
   * @param packet The controller motion packet.
   */
  void print(PSS_CONTROLLER_MOTION_PACKET packet) {
    BOOST_LOG(verbose)
      << "--begin controller motion packet--"sv << std::endl
      << "controllerNumber ["sv << util::hex(packet->controllerNumber).to_string_view() << ']' << std::endl
      << "motionType ["sv << util::hex(packet->motionType).to_string_view() << ']' << std::endl
      << "x ["sv << from_netfloat(packet->x) << ']' << std::endl
      << "y ["sv << from_netfloat(packet->y) << ']' << std::endl
      << "z ["sv << from_netfloat(packet->z) << ']' << std::endl
      << "--end controller motion packet--"sv;
  }

  /**
   * @brief Prints a controller battery packet.
   * @param packet The controller battery packet.
   */
  void print(PSS_CONTROLLER_BATTERY_PACKET packet) {
    BOOST_LOG(verbose)
      << "--begin controller battery packet--"sv << std::endl
      << "controllerNumber ["sv << util::hex(packet->controllerNumber).to_string_view() << ']' << std::endl
      << "batteryState ["sv << util::hex(packet->batteryState).to_string_view() << ']' << std::endl
      << "batteryPercentage ["sv << util::hex(packet->batteryPercentage).to_string_view() << ']' << std::endl
      << "--end controller battery packet--"sv;
  }

  /**
   * @brief Decode the input header and log the matching packet representation.
   *
   * @param payload Header at the start of the input packet.
   */
  void print(PNV_INPUT_HEADER payload) {
    auto header = payload;

    switch (util::endian::little(header->magic)) {
      case MOUSE_MOVE_REL_MAGIC_GEN5:
        print((PNV_REL_MOUSE_MOVE_PACKET) payload);
        break;
      case MOUSE_MOVE_ABS_MAGIC:
        print((PNV_ABS_MOUSE_MOVE_PACKET) payload);
        break;
      case MOUSE_BUTTON_DOWN_EVENT_MAGIC_GEN5:
      case MOUSE_BUTTON_UP_EVENT_MAGIC_GEN5:
        print((PNV_MOUSE_BUTTON_PACKET) payload);
        break;
      case SCROLL_MAGIC_GEN5:
        print((PNV_SCROLL_PACKET) payload);
        break;
      case SS_HSCROLL_MAGIC:
        print((PSS_HSCROLL_PACKET) payload);
        break;
      case KEY_DOWN_EVENT_MAGIC:
      case KEY_UP_EVENT_MAGIC:
        print((PNV_KEYBOARD_PACKET) payload);
        break;
      case UTF8_TEXT_EVENT_MAGIC:
        print((PNV_UNICODE_PACKET) payload);
        break;
      case MULTI_CONTROLLER_MAGIC_GEN5:
        print((PNV_MULTI_CONTROLLER_PACKET) payload);
        break;
      case SS_TOUCH_MAGIC:
        print((PSS_TOUCH_PACKET) payload);
        break;
      case SS_PEN_MAGIC:
        print((PSS_PEN_PACKET) payload);
        break;
      case pen_wire::magic:
        {
          auto packet = reinterpret_cast<pen_wire::packet_t *>(payload);
          print(&packet->pen);
          BOOST_LOG(debug) << "barrelRoll: " << pen_wire::decode_roll(packet->barrelRoll);
          break;
        }
      case SS_CONTROLLER_ARRIVAL_MAGIC:
        print((PSS_CONTROLLER_ARRIVAL_PACKET) payload);
        break;
      case SS_CONTROLLER_TOUCH_MAGIC:
        print((PSS_CONTROLLER_TOUCH_PACKET) payload);
        break;
      case SS_CONTROLLER_MOTION_MAGIC:
        print((PSS_CONTROLLER_MOTION_PACKET) payload);
        break;
      case SS_CONTROLLER_BATTERY_MAGIC:
        print((PSS_CONTROLLER_BATTERY_PACKET) payload);
        break;
    }
  }

  /**
   * @brief Consume the latest streamed-display geometry for an input session.
   *
   * @param input Input session receiving the geometry.
   */
  void refresh_touch_port(std::shared_ptr<input_t> &input) {
    auto &touch_port_event = input->touch_port_event;
    if (touch_port_event->peek()) {
      input->touch_port = *touch_port_event->pop();
    }
  }

  /**
   * @brief Turn a point on a rotated output into the output's own orientation.
   * @details A rotated output is captured in its native orientation, so a point read off the stream is in that
   * orientation. Absolute input targets the output's logical (rotated) coordinates.
   *
   * @param point Point relative to the output's top-left corner, in the output's native orientation.
   * @param output Output geometry; `logical_width` and `logical_height` are the rotated logical size.
   * @return The point relative to the output's top-left corner, in its logical orientation.
   */
  std::pair<float, float> rotate_to_output(const std::pair<float, float> &point, const platf::touch_port_t &output) {
    const auto [x, y] = point;
    const auto width = static_cast<float>(output.logical_width);
    const auto height = static_cast<float>(output.logical_height);
    switch (output.transform) {
      case 1:  // 90
        return {width - y, x};
      case 2:  // 180
        return {width - x, height - y};
      case 3:  // 270
        return {y, height - x};
      default:
        return point;
    }
  }

  /**
   * @brief Convert stream touch geometry to platform pointer bounds.
   *
   * @param touch_port Stream touch geometry.
   * @return Platform pointer bounds for the full desktop and streamed display.
   */
  platf::touch_port_t platform_touch_port(const input::touch_port_t &touch_port) {
    const bool has_logical_environment = touch_port.env_logical_width != 0 && touch_port.env_logical_height != 0;
    return {
      touch_port.offset_x,
      touch_port.offset_y,
      has_logical_environment ? touch_port.env_logical_width : touch_port.env_width,
      has_logical_environment ? touch_port.env_logical_height : touch_port.env_height,
      touch_port.logical_width,
      touch_port.logical_height,
      touch_port.env_offset_x,
      touch_port.env_offset_y,
      touch_port.output_name,
    };
  }

  /**
   * @brief Forward a client input packet directly to the platform backend.
   *
   * @param input Platform input backend that receives the event.
   * @param packet Protocol packet being processed.
   */
  void passthrough(std::shared_ptr<input_t> &input, PNV_REL_MOUSE_MOVE_PACKET packet) {
    if (!config::input.mouse) {
      return;
    }

#ifdef __APPLE__
    const bool quartz_drag = std::ranges::any_of(mouse_press, [](auto state) {
                               return state != 0;
                             }) ||
                             input->mouse_left_button_timeout > DISABLE_LEFT_BUTTON_DELAY;
    if (input->native_mouse.move(util::endian::big(packet->deltaX), util::endian::big(packet->deltaY), quartz_drag)) {
      input->mouse_left_button_timeout = DISABLE_LEFT_BUTTON_DELAY;
      return;
    }
#endif
    input->mouse_left_button_timeout = DISABLE_LEFT_BUTTON_DELAY;
    refresh_touch_port(input);
    if (input->touch_port) {
      platf::move_mouse(
        platf_input,
        platform_touch_port(input->touch_port),
        util::endian::big(packet->deltaX),
        util::endian::big(packet->deltaY)
      );
    } else {
      platf::move_mouse(platf_input, util::endian::big(packet->deltaX), util::endian::big(packet->deltaY));
    }
  }

  /**
   * @brief Converts client coordinates on the specified surface into screen coordinates.
   * @param input The input context.
   * @param val The cartesian coordinate pair to convert.
   * @param size The size of the client's surface containing the value.
   * @return The host-relative coordinate pair if a touchport is available.
   */
  std::optional<std::pair<float, float>> client_to_touchport(std::shared_ptr<input_t> &input, const std::pair<float, float> &val, const std::pair<float, float> &size) {
    refresh_touch_port(input);
    auto &touch_port = input->touch_port;
    if (!touch_port) {
      BOOST_LOG(verbose) << "Ignoring early absolute input without a touch port"sv;
      return std::nullopt;
    }

    auto scalarX = touch_port.width / size.first;
    auto scalarY = touch_port.height / size.second;

    float x = std::clamp(val.first, 0.0f, size.first) * scalarX;
    float y = std::clamp(val.second, 0.0f, size.second) * scalarY;

    auto offsetX = touch_port.client_offsetX;
    auto offsetY = touch_port.client_offsetY;

    x = std::clamp(x, offsetX, (size.first * scalarX) - offsetX);
    y = std::clamp(y, offsetY, (size.second * scalarY) - offsetY);

    /*
    x and y here below have the coordinates of the surface of the streaming resolution,
    and are dependent on how that comes configured from the client (scalar_inv is calculated
    from the proportion of that and the device's **physical** size).
    */
    x = (x - offsetX) * touch_port.scalar_inv;
    y = (y - offsetY) * touch_port.scalar_inv;

    /*
    This final operation is a bit weird and has been brought about with lots of trial and error. A better
    way to do this may exist.

    Basically, this is what makes the touchscreen map to the logical virtual input coordinates properly.
    Since the virtual input dimensions are logical (because scaling breaks everything otherwise), using the previous
    x and y coordinates would be incorrect when screens are scaled, because the touch port is smaller (or larger)
    by a factor (that factor is touch_port.scalar_tpcoords), and that factor must be used to account for that difference
    when moving the cursor. Otherwise, it will move either slower or faster than your finger proportionally to
    scalar_tpcoords, and be offset *inversely* proportionally to scalar_tpcoords. So you must account for both differences
    by multiplying and dividing.
    */
    float final_x = (x + touch_port.offset_x * touch_port.scalar_tpcoords) / touch_port.scalar_tpcoords;
    float final_y = (y + touch_port.offset_y * touch_port.scalar_tpcoords) / touch_port.scalar_tpcoords;
    return std::pair {final_x, final_y};
  }

  /**
   * @brief Multiply a polar coordinate pair by a cartesian scaling factor.
   * @param r The radial coordinate.
   * @param angle The angular coordinate (radians).
   * @param scalar The scalar cartesian coordinate pair.
   * @return The scaled radial coordinate.
   */
  float multiply_polar_by_cartesian_scalar(float r, float angle, const std::pair<float, float> &scalar) {
    // Convert polar to cartesian coordinates
    float x = r * std::cos(angle);
    float y = r * std::sin(angle);

    // Scale the values
    x *= scalar.first;
    y *= scalar.second;

    // Convert the result back to a polar radial coordinate
    return std::sqrt(std::pow(x, 2) + std::pow(y, 2));
  }

  std::pair<float, float> scale_client_contact_area(const std::pair<float, float> &val, uint16_t rotation, const std::pair<float, float> &scalar) {
    // If the rotation is unknown, we'll just scale both axes equally by using
    // a 45-degree angle for our scaling calculations
    float angle = rotation == LI_ROT_UNKNOWN ? (M_PI / 4) : (rotation * (M_PI / 180));

    // If we have a major but not a minor axis, treat the touch as circular
    float major = val.first;
    float minor = val.second != 0.0f ? val.second : val.first;

    // The minor axis is perpendicular to major axis so the angle must be rotated by 90 degrees
    return {multiply_polar_by_cartesian_scalar(major, angle, scalar), multiply_polar_by_cartesian_scalar(minor, angle + (M_PI / 2), scalar)};
  }

  /**
   * @brief Forward a client input packet directly to the platform backend.
   *
   * @param input Platform input backend that receives the event.
   * @param packet Protocol packet being processed.
   */
  void passthrough(std::shared_ptr<input_t> &input, PNV_ABS_MOUSE_MOVE_PACKET packet) {
    if (!config::input.mouse) {
      return;
    }

    if (input->mouse_left_button_timeout == DISABLE_LEFT_BUTTON_DELAY) {
      input->mouse_left_button_timeout = ENABLE_LEFT_BUTTON_DELAY;
    }

    float x = util::endian::big(packet->x);
    float y = util::endian::big(packet->y);

    // Prevent divide by zero
    // Don't expect it to happen, but just in case
    if (!packet->width || !packet->height) {
      BOOST_LOG(warning) << "Moonlight passed invalid dimensions"sv;

      return;
    }

    auto width = (float) util::endian::big(packet->width);
    auto height = (float) util::endian::big(packet->height);

    auto tpcoords = client_to_touchport(input, {x, y}, {width, height});
    if (!tpcoords) {
      return;
    }

    auto &touch_port = input->touch_port;

    const auto [x_out, y_out] = rotate_to_output({tpcoords->first - touch_port.offset_x, tpcoords->second - touch_port.offset_y}, touch_port);
#ifdef __APPLE__
    if (config::input.touch_diagnostics) {
      input->last_absolute = {x, y, width, height, x_out + touch_port.offset_x, y_out + touch_port.offset_y};
    }
    input->native_mouse.absolute();
#endif
    platf::abs_mouse(platf_input, platform_touch_port(touch_port), x_out + touch_port.offset_x, y_out + touch_port.offset_y);
  }

  /**
   * @brief Called to pass a mouse button message to the platform backend.
   *
   * @param input The input context pointer.
   * @param packet The mouse button packet.
   */
  void passthrough(std::shared_ptr<input_t> &input, PNV_MOUSE_BUTTON_PACKET packet) {
    if (!config::input.mouse) {
      return;
    }

    auto release = util::endian::little(packet->header.magic) == MOUSE_BUTTON_UP_EVENT_MAGIC_GEN5;
    auto button = util::endian::big(packet->button);
#ifdef __APPLE__
    if (button == BUTTON_LEFT) {
      if (config::input.touch_diagnostics && !release && input->mouse_samples < 16) {
        const auto &a = input->last_absolute;
        BOOST_LOG(info) << "TouchDiag left=" << ++input->mouse_samples << " last_abs=" << a[0] << ',' << a[1] << " size=" << a[2] << 'x' << a[3] << " mapped=" << a[4] << ',' << a[5];
      }
      if (config::input.macos_smooth_scrolling_diagnostics == "trace" || (std::getenv("LUMEN_SCROLL_DIAGNOSTICS") && std::string_view {std::getenv("LUMEN_SCROLL_DIAGNOSTICS")} == "trace")) {
        BOOST_LOG(info) << "macOS scroll trace: mouse packet"
                        << " button=" << static_cast<int>(button) << " release=" << release
                        << " pressed=" << static_cast<bool>(mouse_press[button])
                        << " suppressed=" << input->scroll_brake_left_down;
      }
      if (input->scroll_brake_left_down) {
        if (release) {
          input->scroll_brake_left_down = false;
        }
        return;
      }
      // A release for an already-up button must not consume the brake.
      if (mouse_press[button] == release && platf::macos::brake_scroll_momentum() && !release) {
        input->scroll_brake_left_down = true;
        return;
      }
    }
    if (input->native_mouse.button(button, release)) {
      return;
    }
#endif
    if (button > 0 && button < mouse_press.size()) {
      if (mouse_press[button] != release) {
        // button state is already what we want
        return;
      }

      mouse_press[button] = !release;
    }
    /**
     * When Moonlight sends mouse input through absolute coordinates,
     * it's possible that BUTTON_RIGHT is pressed down immediately after releasing BUTTON_LEFT.
     * As a result, Sunshine will left-click on hyperlinks in the browser before right-clicking
     *
     * This can be solved by delaying BUTTON_LEFT, however, any delay on input is undesirable during gaming
     * As a compromise, Sunshine will only put delays on BUTTON_LEFT when
     * absolute mouse coordinates have been sent.
     *
     * Try to make sure BUTTON_RIGHT gets called before BUTTON_LEFT is released.
     *
     * input->mouse_left_button_timeout can only be nullptr
     * when the last mouse coordinates were absolute
     */
    if (button == BUTTON_LEFT && release && !input->mouse_left_button_timeout) {
      auto f = [input, release]() {
        if (auto left_released = mouse_press[BUTTON_LEFT]; left_released) {
          // Already released left button
          return;
        }
        platf::button_mouse(platf_input, BUTTON_LEFT, release);

        mouse_press[BUTTON_LEFT] = false;
        input->mouse_left_button_timeout = nullptr;
      };

      input->mouse_left_button_timeout = task_pool.pushDelayed(std::move(f), 10ms).task_id;

      return;
    }
    if (
      button == BUTTON_RIGHT && !release &&
      input->mouse_left_button_timeout > DISABLE_LEFT_BUTTON_DELAY
    ) {
      platf::button_mouse(platf_input, BUTTON_RIGHT, false);
      platf::button_mouse(platf_input, BUTTON_RIGHT, true);

      mouse_press[BUTTON_RIGHT] = false;

      return;
    }

    platf::button_mouse(platf_input, button, release);
  }

  /**
   * @brief Apply configured keybinding remaps to a platform keycode.
   *
   * @param keycode Platform keycode being translated or emitted.
   * @return Remapped keycode when configured, otherwise the original keycode.
   */
  short map_keycode(short keycode) {
    if (auto it = config::input.keybindings.find(keycode); it != std::end(config::input.keybindings)) {
      return it->second;
    }

    return keycode;
  }

  /**
   * @brief Update the side-specific state for a client modifier key.
   *
   * @param input Input context tracking the modifier keys.
   * @param key_code Moonlight keyboard packet key code.
   * @param release Whether the key event is a release.
   */
  void update_modifier_state(input_t &input, short key_code, bool release) {
    const bool pressed = !release;
    switch (key_code) {
      case VKEY_SHIFT:
        input.shift_keys.generic_pressed = pressed;
        break;
      case VKEY_LSHIFT:
        input.shift_keys.left_pressed = pressed;
        break;
      case VKEY_RSHIFT:
        input.shift_keys.right_pressed = pressed;
        break;
      case VKEY_CONTROL:
        input.control_keys.generic_pressed = pressed;
        break;
      case VKEY_LCONTROL:
        input.control_keys.left_pressed = pressed;
        break;
      case VKEY_RCONTROL:
        input.control_keys.right_pressed = pressed;
        break;
      case VKEY_MENU:
        input.alt_keys.generic_pressed = pressed;
        break;
      case VKEY_LMENU:
        input.alt_keys.left_pressed = pressed;
        break;
      case VKEY_RMENU:
        input.alt_keys.right_pressed = pressed;
        break;
      default:
        break;
    }
  }

  /**
   * @brief Update flags for keyboard shortcut combo's
   *
   * @param input Input context tracking which side-specific modifier keys are held.
   * @param keyCode Moonlight keyboard packet key code.
   * @param release Whether the key or button event is a release.
   */
  inline void update_shortcutFlags(input_t &input, short keyCode, bool release) {
    int *flags = &input.shortcutFlags;
    switch (keyCode) {
      case VKEY_SHIFT:
      case VKEY_LSHIFT:
      case VKEY_RSHIFT:
        if (release) {
          if (!input.shift_keys.any_pressed()) {
            *flags &= ~input_t::SHIFT;
          }
        } else {
          *flags |= input_t::SHIFT;
        }
        break;
      case VKEY_CONTROL:
      case VKEY_LCONTROL:
      case VKEY_RCONTROL:
        if (release) {
          if (!input.control_keys.any_pressed()) {
            *flags &= ~input_t::CTRL;
          }
        } else {
          *flags |= input_t::CTRL;
        }
        break;
      case VKEY_MENU:
      case VKEY_LMENU:
      case VKEY_RMENU:
        // Left, right, and side-less Alt all set the same aggregate ALT bit, so releasing
        // one of them must not clear it while another is still held (e.g. Right Alt mapped
        // to Meta via key_rightalt_to_key_win, released while Left Alt remains down).
        if (release) {
          if (!input.alt_keys.any_pressed()) {
            *flags &= ~input_t::ALT;
          }
        } else {
          *flags |= input_t::ALT;
        }
        break;
    }
  }

  /**
   * @brief Check whether modifier.
   *
   * @param keyCode Moonlight keyboard packet key code.
   * @return True when the key code is a keyboard modifier.
   */
  bool is_modifier(uint16_t keyCode) {
    switch (keyCode) {
      case VKEY_SHIFT:
      case VKEY_LSHIFT:
      case VKEY_RSHIFT:
      case VKEY_CONTROL:
      case VKEY_LCONTROL:
      case VKEY_RCONTROL:
      case VKEY_MENU:
      case VKEY_LMENU:
      case VKEY_RMENU:
        return true;
      default:
        return false;
    }
  }

  /**
   * @brief Deliver one keyboard event to the platform backend.
   *
   * Test builds can divert the event to a recorder so unit tests never type into the host.
   *
   * @param key_code Platform keycode to emit.
   * @param release Whether the key event is a release.
   * @param flags Bit flags that modify the requested operation.
   * @param extended Whether the client identified an extended key.
   */
  void emit_keyboard_update(uint16_t key_code, bool release, uint8_t flags, bool extended = false) {
#ifdef SUNSHINE_TESTS
    if (keyboard_sink()) {
      keyboard_sink()(testing::keyboard_event_t {key_code, release, flags, extended});
      return;
    }
#endif
    platf::keyboard_update(platf_input, key_code, release, flags, extended);
  }

  /**
   * @brief Send key and modifiers.
   *
   * @param key_code Moonlight keyboard packet key code.
   * @param release Whether the key or button event is a release.
   * @param flags Bit flags that modify the requested operation.
   * @param synthetic_modifiers Byte mask of modifiers to press around the key event.
   * @param extended Whether the client identified an extended key.
   */
  void send_key_and_modifiers(uint16_t key_code, bool release, uint8_t flags, std::byte synthetic_modifiers, bool extended) {
    if (!release) {
      // Press any synthetic modifiers required for this key
      if ((synthetic_modifiers & std::byte {MODIFIER_SHIFT}) != std::byte {0}) {
        emit_keyboard_update(VKEY_SHIFT, false, flags);
      }
      if ((synthetic_modifiers & std::byte {MODIFIER_CTRL}) != std::byte {0}) {
        emit_keyboard_update(VKEY_CONTROL, false, flags);
      }
      if ((synthetic_modifiers & std::byte {MODIFIER_ALT}) != std::byte {0}) {
        emit_keyboard_update(VKEY_MENU, false, flags);
      }
    }

    emit_keyboard_update(map_keycode(key_code), release, flags, extended);

    if (!release) {
      // Raise any synthetic modifier keys we pressed
      if ((synthetic_modifiers & std::byte {MODIFIER_SHIFT}) != std::byte {0}) {
        emit_keyboard_update(VKEY_SHIFT, true, flags);
      }
      if ((synthetic_modifiers & std::byte {MODIFIER_CTRL}) != std::byte {0}) {
        emit_keyboard_update(VKEY_CONTROL, true, flags);
      }
      if ((synthetic_modifiers & std::byte {MODIFIER_ALT}) != std::byte {0}) {
        emit_keyboard_update(VKEY_MENU, true, flags);
      }
    }
  }

  /**
   * @brief Re-emit a held key until its repeat task is cancelled.
   *
   * @param key_code Moonlight keyboard packet key code.
   * @param flags Bit flags that modify the requested operation.
   * @param synthetic_modifiers Byte mask of modifiers to press around the repeated key event.
   */
  void repeat_key(uint16_t key_code, uint8_t flags, std::byte synthetic_modifiers) {
    // If key no longer pressed, stop repeating
    const auto state = key_press[make_kpid(key_code, flags)];
    if (!state.pressed) {
      key_press_repeat_id = nullptr;
      return;
    }

    send_key_and_modifiers(key_code, false, flags, synthetic_modifiers, state.extended);

    key_press_repeat_id = task_pool.pushDelayed(repeat_key, config::input.key_repeat_period, key_code, flags, synthetic_modifiers).task_id;
  }

  /**
   * @brief Forward a client input packet directly to the platform backend.
   *
   * @param input Platform input backend that receives the event.
   * @param packet Protocol packet being processed.
   */
  void passthrough(std::shared_ptr<input_t> &input, PNV_KEYBOARD_PACKET packet) {
    if (!config::input.keyboard) {
      return;
    }

    auto release = util::endian::little(packet->header.magic) == KEY_UP_EVENT_MAGIC;
    // Keycodes carrying the legacy 0x8000 flag are normalized Windows virtual-key
    // codes for which only the low byte is significant. Non-normalized keycodes
    // (such as the Undo/Cut/Copy/Paste editing keys) are interpreted as-is.
    const bool normalized_prefix = (packet->keyCode & 0x8000) != 0;
    auto keyCode = normalized_prefix ? (packet->keyCode & 0x00FF) : (packet->keyCode & 0xFFFF);

    int modifiers = packet->modifiers;

    // Clients deliver the Undo/Cut/Copy/Paste editing keys as non-normalized
    // keycodes, either as the SDL scancode or a dedicated value. Normalize the
    // scancode form to the canonical keycode that the platform backend maps to
    // the native editing key. Requiring the absence of the 0x8000 prefix keeps
    // the F11-F14 virtual keys (which some clients send with the non-normalized
    // flag set) from being reinterpreted as editing keys.
    if (!normalized_prefix && (static_cast<std::byte>(packet->flags) & static_cast<std::byte>(SS_KBE_FLAG_NON_NORMALIZED)) != std::byte {}) {
      switch (keyCode) {
        case SS_SCANCODE_UNDO:
          keyCode = SS_KEY_UNDO;
          break;
        case SS_SCANCODE_CUT:
          keyCode = SS_KEY_CUT;
          break;
        case SS_SCANCODE_COPY:
          keyCode = SS_KEY_COPY;
          break;
        case SS_SCANCODE_PASTE:
          keyCode = SS_KEY_PASTE;
          break;
        default:
          break;
      }
    }

    update_modifier_state(*input, keyCode, release);

    // Right-alt maps to meta, so it must not also register as ALT
    if (config::input.key_rightalt_to_key_win && input->alt_keys.right_pressed && !input->alt_keys.left_pressed) {
      modifiers &= ~MODIFIER_ALT;
    }

    // Set synthetic modifier flags if the keyboard packet is requesting modifier
    // keys that are not current pressed.
    std::byte synthetic_modifiers {0};
    if (!release && !is_modifier(keyCode)) {
      if (!(input->shortcutFlags & input_t::SHIFT) && (modifiers & MODIFIER_SHIFT)) {
        synthetic_modifiers |= std::byte {MODIFIER_SHIFT};
      }
      if (!(input->shortcutFlags & input_t::CTRL) && (modifiers & MODIFIER_CTRL)) {
        synthetic_modifiers |= std::byte {MODIFIER_CTRL};
      }
      if (!(input->shortcutFlags & input_t::ALT) && (modifiers & MODIFIER_ALT)) {
        synthetic_modifiers |= std::byte {MODIFIER_ALT};
      }
    }

    auto &state = key_press[make_kpid(keyCode, packet->flags)];
    if (!state.pressed) {
      if (!release) {
        // A new key has been pressed down, we need to check for key combo's
        // If a key-combo has been pressed down, don't pass it through.
        // Also require the packet's modifier bitmask to agree so a missed
        // modifier-release packet cannot leave shortcutFlags stuck swallowing 'n'.
        constexpr auto kShortcutModifiers = MODIFIER_SHIFT | MODIFIER_CTRL | MODIFIER_ALT;
        if (input->shortcutFlags == input_t::SHORTCUT && (modifiers & kShortcutModifiers) == kShortcutModifiers && apply_shortcut(keyCode) > 0) {
          return;
        }

        state.extended = (modifiers & MODIFIER_EXTENDED) != 0;

        if (key_press_repeat_id) {
          task_pool.cancel(key_press_repeat_id);
        }

        if (config::input.key_repeat_delay.count() > 0) {
          key_press_repeat_id = task_pool.pushDelayed(repeat_key, config::input.key_repeat_delay, keyCode, packet->flags, synthetic_modifiers).task_id;
        }
      } else {
        // Already released
        return;
      }
    } else if (!release) {
      // Already pressed down key
      return;
    }

    state.pressed = !release;

    send_key_and_modifiers(keyCode, release, packet->flags, synthetic_modifiers, state.extended);

    // Track the modifier state the client is holding, not the remapped host key.
    // This is compared against packet->modifiers above, which is client-side, so a
    // keybinding that moves Alt off VKEY_*MENU must not clear the ALT bit here.
    update_shortcutFlags(*input, keyCode, release);
  }

  /**
   * @brief Called to pass a vertical scroll message the platform backend.
   * @param input The input context pointer.
   * @param packet The scroll packet.
   */
  void passthrough(std::shared_ptr<input_t> &input, PNV_SCROLL_PACKET packet) {
    if (!config::input.mouse) {
      return;
    }

    if (config::input.high_resolution_scrolling || config::input.macos_smooth_scrolling) {
      platf::scroll(platf_input, util::endian::big(packet->scrollAmt1));
    } else {
      input->accumulated_vscroll_delta += util::endian::big(packet->scrollAmt1);
      auto full_ticks = input->accumulated_vscroll_delta / WHEEL_DELTA;
      if (full_ticks) {
        // Send any full ticks that have accumulated and store the rest
#ifdef __APPLE__
        const auto remaining = input->native_mouse.wheel(full_ticks, false);
#else
        const auto remaining = full_ticks;
#endif
        if (remaining) {
          platf::scroll(platf_input, remaining * WHEEL_DELTA);
        }
        input->accumulated_vscroll_delta -= full_ticks * WHEEL_DELTA;
      }
    }
  }

  /**
   * @brief Called to pass a horizontal scroll message the platform backend.
   * @param input The input context pointer.
   * @param packet The scroll packet.
   */
  void passthrough(std::shared_ptr<input_t> &input, PSS_HSCROLL_PACKET packet) {
    if (!config::input.mouse) {
      return;
    }

    if (config::input.high_resolution_scrolling || config::input.macos_smooth_scrolling) {
      platf::hscroll(platf_input, util::endian::big(packet->scrollAmount));
    } else {
      input->accumulated_hscroll_delta += util::endian::big(packet->scrollAmount);
      auto full_ticks = input->accumulated_hscroll_delta / WHEEL_DELTA;
      if (full_ticks) {
        // Send any full ticks that have accumulated and store the rest
#ifdef __APPLE__
        const auto remaining = input->native_mouse.wheel(full_ticks, true);
#else
        const auto remaining = full_ticks;
#endif
        if (remaining) {
          platf::hscroll(platf_input, remaining * WHEEL_DELTA);
        }
        input->accumulated_hscroll_delta -= full_ticks * WHEEL_DELTA;
      }
    }
  }

  /**
   * @brief Forward a client input packet directly to the platform backend.
   *
   * @param packet Protocol packet being processed.
   */
  void passthrough(const NV_UNICODE_PACKET *packet) {
    if (!config::input.keyboard) {
      return;
    }

    int size = util::endian::big(packet->header.size) - sizeof(packet->header.magic);
    platf::unicode(platf_input, packet->text, size);
  }

  /**
   * @brief Allocate a virtual gamepad or refresh feedback after a retained controller arrives.
   *
   * @param input Stream input state.
   * @param client_index Client-relative controller index.
   * @param arrival Client-reported controller metadata.
   * @return Assigned global gamepad slot, or -1 when allocation fails.
   */
  int alloc_gamepad(std::shared_ptr<input_t> &input, int client_index, const platf::gamepad_arrival_t &arrival) {
    if (client_index < 0 || client_index >= input->gamepads.size()) {
      BOOST_LOG(warning) << "ControllerNumber out of range ["sv << client_index << ']';
      return -1;
    }

    auto &gamepad = input->gamepads[client_index];
    if (gamepad.id >= 0) {
      // Resume-time motion requests can arrive before the client assigns this
      // controller slot. Replay them after its arrival, without recreating the
      // virtual device, and clear feedback deduplication for the ready client.
      if (platf::rebind_gamepad(platf_input, {gamepad.id, static_cast<std::uint8_t>(client_index)}, input->feedback_queue) != 0) {
        BOOST_LOG(warning) << "Failed to rebind retained controller ["sv << client_index << ']';
        return -1;
      }
      BOOST_LOG(info) << "Rebound retained controller feedback after arrival ["sv << client_index << ']';
      return gamepad.id;
    }

    const auto id = alloc_id(gamepadMask);
    if (id < 0) {
      return -1;
    }

    if (platf::alloc_gamepad(platf_input, {id, static_cast<std::uint8_t>(client_index)}, arrival, input->feedback_queue)) {
      free_id(gamepadMask, id);
      return -1;
    }

    gamepad.id = id;
    return id;
  }

  /**
   * @brief Called to pass a controller arrival message to the platform backend.
   * @param input The input context pointer.
   * @param packet The controller arrival packet.
   */
  void passthrough(std::shared_ptr<input_t> &input, PSS_CONTROLLER_ARRIVAL_PACKET packet) {
    if (!config::input.controller || config::input.gamepad_driver == config::GAMEPAD_DRIVER_NONE) {
      return;
    }

    const auto arrival = platf::decode_gamepad_arrival(
      packet->type,
      util::endian::little(packet->capabilities),
      util::endian::little(packet->supportedButtonFlags)
    );
    static_cast<void>(alloc_gamepad(input, packet->controllerNumber, arrival));
  }

  /**
   * @brief Normalize coordinates within the streamed monitor, excluding client letterboxing.
   *
   * @param touch_port The current touch port metadata.
   * @param coords The in/out coordinate pair to normalize.
   * @return The monitor-local touch port, or std::nullopt if dimensions are invalid.
   */
  std::optional<platf::touch_port_t> monitor_touch_port(const input::touch_port_t &touch_port, std::pair<float, float> &coords) {
    const float monitor_logical_w = ((touch_port.width - 2.0f * touch_port.client_offsetX) * touch_port.scalar_inv) / touch_port.scalar_tpcoords;
    const float monitor_logical_h = ((touch_port.height - 2.0f * touch_port.client_offsetY) * touch_port.scalar_inv) / touch_port.scalar_tpcoords;
    if (monitor_logical_w <= 0.0f || monitor_logical_h <= 0.0f) {
      BOOST_LOG(warning) << "Ignoring touch/pen input due to invalid logical touch dimensions"sv;
      return std::nullopt;
    }

    coords.first = (coords.first - touch_port.offset_x) / monitor_logical_w;
    coords.second = (coords.second - touch_port.offset_y) / monitor_logical_h;

    return platf::touch_port_t {
      touch_port.offset_x,
      touch_port.offset_y,
      static_cast<int>(monitor_logical_w),
      static_cast<int>(monitor_logical_h),
      static_cast<int>(monitor_logical_w),
      static_cast<int>(monitor_logical_h),
      touch_port.env_offset_x,
      touch_port.env_offset_y,
      touch_port.output_name,
      touch_port.transform,
      touch_port.native_display_id,
    };
  }

  /**
   * @brief Shared normalized data prepared for a touch or pen event.
   */
  struct absolute_pointer_data_t {
    platf::touch_port_t touch_port;  ///< Monitor-local touch port.
    std::pair<float, float> coords;  ///< Normalized monitor-local coordinates.
    std::uint16_t rotation;  ///< Normalized rotation in degrees.
    std::pair<float, float> contact_area;  ///< Scaled major and minor contact axes.
  };

  /**
   * @brief Normalize the fields shared by touch and pen packets.
   *
   * @tparam Packet Pointer type for a Moonlight touch or pen packet.
   * @param input Input context that supplies the current touch-port metadata.
   * @param packet Touch or pen packet to normalize.
   * @return Normalized pointer data, or `std::nullopt` when input is disabled or dimensions are invalid.
   */
  template<typename Packet>
  std::optional<absolute_pointer_data_t> prepare_absolute_pointer_data(std::shared_ptr<input_t> &input, Packet packet) {
    if (!config::input.mouse) {
      return std::nullopt;
    }

    auto coords = client_to_touchport(
      input,
      {from_clamped_netfloat(packet->x, 0.0f, 1.0f) * 65535.f, from_clamped_netfloat(packet->y, 0.0f, 1.0f) * 65535.f},
      {65535.f, 65535.f}
    );
    if (!coords) {
      return std::nullopt;
    }

    auto touch_port = monitor_touch_port(input->touch_port, *coords);
    if (!touch_port) {
      return std::nullopt;
    }

    auto rotation = util::endian::little(packet->rotation);
    if (rotation != LI_ROT_UNKNOWN) {
      rotation %= 360;
    }

    const auto contact_area = scale_client_contact_area(
      {from_clamped_netfloat(packet->contactAreaMajor, 0.0f, 1.0f) * 65535.f,
       from_clamped_netfloat(packet->contactAreaMinor, 0.0f, 1.0f) * 65535.f},
      rotation,
      {touch_port->width / 65535.f, touch_port->height / 65535.f}
    );

    return absolute_pointer_data_t {*touch_port, *coords, rotation, contact_area};
  }

#ifdef __APPLE__
  /**
   * @brief Post an absolute mouse event at a touchscreen coordinate.
   * @param type Quartz mouse event type.
   * @param position Global cursor position.
   * @param button Mouse button associated with the event.
   * @param click_count Number of clicks in the current sequence.
   */
  void post_native_touch_mouse(CGEventType type, CGPoint position, CGMouseButton button = kCGMouseButtonLeft, int click_count = 1) {
    if (auto event = CGEventCreateMouseEvent(nullptr, type, position, button)) {
      CGEventSetIntegerValueField(event, kCGMouseEventClickState, click_count);
      CGEventPost(kCGHIDEventTap, event);
      CFRelease(event);
      if (type == kCGEventLeftMouseDown || type == kCGEventLeftMouseDragged || type == kCGEventMouseMoved) {
        CGWarpMouseCursorPosition(position);
      }
    }
  }

  /**
   * @brief End a pending long press and release the touch-owned left button.
   * @param state Touchscreen compatibility state.
   */
  void release_native_touch_left(native_touch_state_t &state) {
    if (state.cursor_task) {
      task_pool.cancel(state.cursor_task);
      state.cursor_task = nullptr;
    }
    if (state.hold_task) {
      task_pool.cancel(state.hold_task);
      state.hold_task = nullptr;
    }
    if (state.tap_task) {
      task_pool.cancel(state.tap_task);
      state.tap_task = nullptr;
    }
    if (state.left_down) {
      post_native_touch_mouse(kCGEventLeftMouseUp, state.mouse_position, kCGMouseButtonLeft, state.left_click_count);
      state.left_click_count = 1;
      state.left_down = false;
    }
  }

  /**
   * @brief Release a touch-owned right button and cancel its delayed release.
   * @param state Touchscreen compatibility state.
   */
  void release_native_touch_right(native_touch_state_t &state) {
    if (state.right_task) {
      task_pool.cancel(state.right_task);
      state.right_task = nullptr;
      post_native_touch_mouse(kCGEventRightMouseUp, state.right_position, kCGMouseButtonRight);
    }
  }

  /**
   * @brief Deliver Apple Pencil gestures using the same display mapping as native pen input.
   * @param input Stream input context.
   * @param packet Apple Pencil side gesture.
   */
  void passthrough(std::shared_ptr<input_t> &input, const apple_pencil_wire::packet_t &packet) {
    if (!config::input.mouse) {
      return;
    }

    using enum apple_pencil_wire::event_t;
    auto &squeeze_position = input->apple_pencil_squeeze_position;
    switch (packet.event) {
      case double_tap:
      case squeeze_begin:
        {
          if (packet.event == squeeze_begin && squeeze_position) {
            break;
          }
          const float x = from_netfloat(packet.x);
          const float y = from_netfloat(packet.y);
          if (!std::isfinite(x) || !std::isfinite(y)) {
            break;
          }
          auto coords = client_to_touchport(input, {x, y}, {1.f, 1.f});
          if (!coords) {
            break;
          }
          const auto viewport = monitor_touch_port(input->touch_port, *coords);
          if (!viewport) {
            break;
          }
          const auto position = platf::macos::pen_display_location(*viewport, coords->first, coords->second);
          if (position && platf::macos::post_apple_pencil_gesture(packet.event, *position) && packet.event == squeeze_begin) {
            squeeze_position = position;
          }
          break;
        }
      case squeeze_change:
      case squeeze_end:
      case squeeze_cancel:
        if (squeeze_position) {
          platf::macos::post_apple_pencil_gesture(packet.event, *squeeze_position);
          if (packet.event != squeeze_change) {
            squeeze_position.reset();
          }
        }
        break;
    }
  }

  /**
   * @brief Forward a macOS trackpad gesture to Quartz.
   * @param input Stream input context.
   * @param packet Gesture packet.
   * @param rotate Whether the packet carries rotation.
   */
  void passthrough(std::shared_ptr<input_t> &input, const mac_trackpad_wire::packet_t &packet, bool rotate) {
    if (!config::input.mouse) {
      return;
    }
    using platf::macos::gesture_phase;
    const auto phase = static_cast<gesture_phase>(packet.phase);
    auto &active = rotate ? input->mac_rotate_active : input->mac_magnify_active;
    const auto post = rotate ? platf::macos::touch_rotate : platf::macos::touch_magnify;
    switch (phase) {
      case gesture_phase::began:
        if (!active) {
          platf::macos::cancel_touch_scroll();
          active = post(phase, 0);
        }
        break;
      case gesture_phase::changed:
        if (const auto amount = from_netfloat(packet.amount); active && std::isfinite(amount) && (rotate ? std::abs(amount) <= 180 : amount > -1)) {
          post(phase, amount);
        }
        break;
      case gesture_phase::ended:
      case gesture_phase::cancelled:
        if (active) {
          post(phase, 0);
          active = false;
        }
        break;
    }
  }

  /**
   * @brief End a magnify sequence if one is active.
   * @param state Touchscreen compatibility state.
   * @param cancelled Whether to cancel the gesture.
   */
  void finish_native_touch_magnify(native_touch_state_t &state, bool cancelled) {
    if (state.magnifying) {
      using platf::macos::gesture_phase;
      platf::macos::touch_magnify(cancelled ? gesture_phase::cancelled : gesture_phase::ended, 0);
      state.magnifying = false;
    }
  }

  /**
   * @brief Consume the latest positions of both contacts together.
   * @param state Touchscreen compatibility state.
   */
  void sample_native_touch_pair(native_touch_state_t &state) {
    const auto displacement = std::exchange(state.pending_pair_motion, {});
    const auto sample_seconds = std::chrono::duration<double>(state.pair_sample_latest - state.pair_sample_started).count();
    if (state.gesture_mode == platf::macos::touch_gesture_mode::undecided && sample_seconds <= 0) {
      return;
    }
    const auto motion = platf::macos::classify_touch_motion(displacement, sample_seconds, state.gesture_mode);
    if (motion.magnification != 0) {
      using platf::macos::gesture_phase;
      if (!state.magnifying) {
        platf::macos::cancel_touch_scroll();
        state.magnifying = platf::macos::touch_magnify(gesture_phase::began, 0);
      }
      if (state.magnifying) {
        platf::macos::touch_magnify(gesture_phase::changed, std::expm1(motion.magnification / 300));
      }
    } else if (motion.x != 0 || motion.y != 0) {
      platf::macos::touch_scroll(motion.x, motion.y);
    }
  }

  /**
   * @brief Apply nativeTouchWorkaround to a touchscreen contact packet.
   * @param input Stream input context.
   * @param packet Contact packet.
   */
  void native_touch_workaround(std::shared_ptr<input_t> &input, PSS_TOUCH_PACKET packet) {
    auto &state = input->native_touch;
    const auto id = util::endian::little(packet->pointerId);
    const bool known = state.contacts.contains(id);
    const auto type = packet->eventType == LI_TOUCH_EVENT_MOVE && !known ? LI_TOUCH_EVENT_DOWN : packet->eventType;
    const bool release = type == LI_TOUCH_EVENT_UP || type == LI_TOUCH_EVENT_CANCEL || type == LI_TOUCH_EVENT_CANCEL_ALL;
    if (type != LI_TOUCH_EVENT_DOWN && type != LI_TOUCH_EVENT_MOVE && !release) {
      return;
    }
    if (type != LI_TOUCH_EVENT_DOWN && type != LI_TOUCH_EVENT_CANCEL_ALL && !known) {
      return;
    }

    if (type == LI_TOUCH_EVENT_DOWN && (state.contacts.size() >= 16 || known)) {
      return;
    }

    if (release || type == LI_TOUCH_EVENT_DOWN) {
      if (state.sample_task) {
        task_pool.cancel(state.sample_task);
        state.sample_task = nullptr;
        if (state.gesture_mode != platf::macos::touch_gesture_mode::undecided && type != LI_TOUCH_EVENT_CANCEL && type != LI_TOUCH_EVENT_CANCEL_ALL) {
          sample_native_touch_pair(state);
        } else {
          state.pending_pair_motion = {};
        }
      }
    }

    constexpr auto drag_delay = 100ms;
    const auto weak_input = std::weak_ptr {input};
    std::optional<CGPoint> position;
    CGSize extent {};
    if (type == LI_TOUCH_EVENT_DOWN || type == LI_TOUCH_EVENT_MOVE || type == LI_TOUCH_EVENT_UP) {
      if (auto data = prepare_absolute_pointer_data(input, packet)) {
        const auto &port = data->touch_port;
        const auto bounds = port.native_display_id ? CGDisplayBounds(port.native_display_id) : CGRectMake(port.offset_x, port.offset_y, port.width, port.height);
        const auto [x, y] = data->coords;
        if (!CGRectIsEmpty(bounds) && std::isfinite(x) && std::isfinite(y)) {
          extent = bounds.size;
          position = CGPointMake(bounds.origin.x + std::clamp(x, 0.f, 1.f) * (bounds.size.width - 1), bounds.origin.y + std::clamp(y, 0.f, 1.f) * (bounds.size.height - 1));
        }
      }
    }

    if (release) {
      const auto up_time = std::chrono::steady_clock::now();
      const bool tap = type == LI_TOUCH_EVENT_UP && position && !state.multi_touch &&
                       !state.left_down && !state.right_clicked && state.stationary &&
                       platf::macos::touch_is_stationary(state.origin, *position) &&
                       up_time - state.down_time < drag_delay;
      if (position && !state.multi_touch && state.left_down) {
        state.mouse_position = *position;
      }
      if (!state.multi_touch) {
        release_native_touch_left(state);
      }
      if (tap) {
        const bool double_tap = state.last_tap_up && platf::macos::touch_is_double_tap(
                                                       state.last_tap_position,
                                                       *position,
                                                       extent,
                                                       state.down_time - *state.last_tap_up
                                                     );
        state.left_click_count = double_tap ? 2 : 1;
        state.mouse_position = double_tap ? state.last_tap_position : *position;
        state.last_tap_position = state.mouse_position;
        state.last_tap_up = double_tap ? std::nullopt : std::optional {up_time};
        post_native_touch_mouse(kCGEventLeftMouseDown, state.mouse_position, kCGMouseButtonLeft, state.left_click_count);
        state.left_down = true;
        state.tap_task = task_pool.pushDelayed([weak_input]() {
                                    if (auto input = weak_input.lock()) {
                                      auto &state = input->native_touch;
                                      state.tap_task = nullptr;
                                      release_native_touch_left(state);
                                    }
                                  },
                                               30ms)
                           .task_id;
      } else {
        state.last_tap_up.reset();
      }
      if (type == LI_TOUCH_EVENT_CANCEL_ALL) {
        state.contacts.clear();
      } else {
        state.contacts.erase(id);
      }
      if (state.contacts.empty()) {
        finish_native_touch_magnify(state, type != LI_TOUCH_EVENT_UP);
        state.gesture_mode = platf::macos::touch_gesture_mode::undecided;
        state.multi_touch = false;
      } else if (state.contacts.size() == 2) {
        platf::macos::cancel_touch_scroll();
        state.previous_pair = {state.contacts.begin()->second, std::next(state.contacts.begin())->second};
      }
      return;
    }
    if (!position) {
      return;
    }

    if (type == LI_TOUCH_EVENT_DOWN) {
      state.contacts.emplace(id, *position);
      if (state.contacts.size() > 1) {
        if (!state.multi_touch) {
          release_native_touch_left(state);
          release_native_touch_right(state);
          state.multi_touch = true;
        }
        if (state.contacts.size() == 2) {
          platf::macos::cancel_touch_scroll();
          state.previous_pair = {state.contacts.begin()->second, std::next(state.contacts.begin())->second};
        }
        return;
      }
      release_native_touch_left(state);
      state.origin = state.mouse_position = *position;
      state.extent = extent;
      state.down_time = std::chrono::steady_clock::now();
      state.cursor_started = false;
      state.stationary = true;
      state.right_clicked = false;
      state.cursor_task = task_pool.pushDelayed([weak_input]() {
                                     if (auto input = weak_input.lock()) {
                                       auto &state = input->native_touch;
                                       state.cursor_task = nullptr;
                                       if (!state.multi_touch && !platf::macos::touch_is_stationary(state.origin, state.mouse_position)) {
                                         post_native_touch_mouse(kCGEventMouseMoved, state.mouse_position);
                                         state.cursor_started = true;
                                       }
                                     }
                                   },
                                                platf::macos::touch_cursor_wait)
                            .task_id;
      state.hold_task = task_pool.pushDelayed([weak_input]() {
                                   if (auto input = weak_input.lock()) {
                                     auto &state = input->native_touch;
                                     state.hold_task = nullptr;
                                     if (!state.stationary || state.multi_touch) {
                                       return;
                                     }
                                     release_native_touch_left(state);
                                     state.right_clicked = true;
                                     state.right_position = state.mouse_position;
                                     post_native_touch_mouse(kCGEventMouseMoved, state.right_position);
                                     post_native_touch_mouse(kCGEventRightMouseDown, state.right_position, kCGMouseButtonRight);
                                     state.right_task = task_pool.pushDelayed([weak_input]() {
                                                                   if (auto input = weak_input.lock()) {
                                                                     auto &state = input->native_touch;
                                                                     state.right_task = nullptr;
                                                                     post_native_touch_mouse(kCGEventRightMouseUp, state.right_position, kCGMouseButtonRight);
                                                                   }
                                                                 },
                                                                              10ms)
                                                          .task_id;
                                   }
                                 },
                                              650ms)
                          .task_id;
      return;
    }

    state.contacts.at(id) = *position;
    if (state.contacts.size() == 2) {
      const auto a = state.contacts.begin()->second;
      const auto b = std::next(state.contacts.begin())->second;
      const auto received = std::chrono::steady_clock::now();
      const bool undecided = state.gesture_mode == platf::macos::touch_gesture_mode::undecided;
      if (!undecided || state.sample_task) {
        const auto delta = platf::macos::measure_touch_motion(state.previous_pair[0], state.previous_pair[1], a, b);
        state.pending_pair_motion.x += delta.x;
        state.pending_pair_motion.y += delta.y;
        state.pending_pair_motion.magnification += delta.magnification;
      }
      state.previous_pair = {a, b};
      state.pair_sample_latest = received;

      if (!state.sample_task) {
        state.pair_sample_started = received;
        const auto delay = undecided ? platf::macos::touch_gesture_decision_window : platf::macos::touch_gesture_output_interval;
        state.sample_task = task_pool.pushDelayed([weak_input]() {
                                       if (auto input = weak_input.lock()) {
                                         auto &state = input->native_touch;
                                         state.sample_task = nullptr;
                                         sample_native_touch_pair(state);
                                       }
                                     },
                                                  delay)
                              .task_id;
      }
    } else if (!state.multi_touch && !state.right_clicked) {
      state.stationary &= platf::macos::touch_is_stationary(state.origin, *position);
      if (platf::macos::touch_exceeds_drag_threshold(state.origin, *position, state.extent)) {
        if (state.hold_task) {
          task_pool.cancel(state.hold_task);
          state.hold_task = nullptr;
        }
        if (!state.left_down && std::chrono::steady_clock::now() - state.down_time > drag_delay) {
          post_native_touch_mouse(kCGEventLeftMouseDown, state.mouse_position);
          state.left_down = true;
        }
      }
      state.mouse_position = *position;
      if (!state.cursor_task && (state.cursor_started || !platf::macos::touch_is_stationary(state.origin, *position))) {
        post_native_touch_mouse(state.left_down ? kCGEventLeftMouseDragged : kCGEventMouseMoved, *position);
        state.cursor_started = true;
      }
    }
  }
#endif

  /**
   * @brief Called to pass a touch message to the platform backend.
   * @param input The input context pointer.
   * @param packet The touch packet.
   */
  void passthrough(std::shared_ptr<input_t> &input, PSS_TOUCH_PACKET packet) {
#ifdef __APPLE__
    const bool trace = config::input.touch_diagnostics && packet->eventType == LI_TOUCH_EVENT_DOWN && input->touch_samples < 16;
    if (trace) {
      BOOST_LOG(info) << "TouchDiag down=" << ++input->touch_samples << " raw=" << from_clamped_netfloat(packet->x, 0.f, 1.f) << ',' << from_clamped_netfloat(packet->y, 0.f, 1.f) << " native=" << config::input.native_pen_touch << " mac=" << config::input.mac_native_touch;
    }
    if (config::input.mouse && config::input.native_pen_touch) {
      if (!config::input.mac_native_touch) {
        input->native_digitizer.reset();
        if (trace) {
          BOOST_LOG(info) << "TouchDiag path=workaround";
        }
        native_touch_workaround(input, packet);
        return;
      }
      auto &digitizer = input->native_digitizer;
      const auto type = packet->eventType;
      const bool has_position = type == LI_TOUCH_EVENT_DOWN || type == LI_TOUCH_EVENT_MOVE;
      if (digitizer.connected() || (has_position && input->native_touch.contacts.empty())) {
        const auto data = has_position ? prepare_absolute_pointer_data(input, packet) : std::nullopt;
        const auto display = data ? data->touch_port.native_display_id : 0;
        if (digitizer.connected() || (data && digitizer.connect(display))) {
          const auto position = data ? std::optional {std::array {data->coords.first, data->coords.second}} : std::nullopt;
          if (trace) {
            BOOST_LOG(info) << "TouchDiag path=HID display=" << display << " stream=" << input->touch_port.width << 'x' << input->touch_port.height << " position=" << position.has_value();
          }
          digitizer.update(display, type, util::endian::little(packet->pointerId), position, input->touch_port.width, input->touch_port.height);
          return;
        }
      }
      if (trace) {
        BOOST_LOG(info) << "TouchDiag path=workaround";
      }
      native_touch_workaround(input, packet);
      return;
    }
    // Without the native paths the shared path still delivers contacts, so release the device
    // rather than dropping the packet.
    input->native_digitizer.reset();
#endif
    const auto pointer_data = prepare_absolute_pointer_data(input, packet);
    if (!pointer_data) {
      return;
    }

    platf::touch_input_t touch {
      packet->eventType,
      pointer_data->rotation,
      util::endian::little(packet->pointerId),
      pointer_data->coords.first,
      pointer_data->coords.second,
      from_clamped_netfloat(packet->pressureOrDistance, 0.0f, 1.0f),
      pointer_data->contact_area.first,
      pointer_data->contact_area.second,
    };

    platf::touch_update(input->client_context.get(), pointer_data->touch_port, touch);
  }

  /**
   * @brief Called to pass a touchpad contact message to the platform backend.
   *
   * @param input Retained stream input state.
   * @param packet The touchpad contact packet.
   */
  void passthrough(std::shared_ptr<input_t> &input, const touchpad_wire::packet_t &packet) {
    platf::touchpad_input_t touchpad {
      packet.event_type,
      packet.button_state,
      util::endian::little(packet.rotation),
      util::endian::little(packet.device_width_mm),
      util::endian::little(packet.device_height_mm),
      util::endian::little(packet.pointer_id),
      from_clamped_netfloat(packet.x, 0.0f, 1.0f),
      from_clamped_netfloat(packet.y, 0.0f, 1.0f),
      from_clamped_netfloat(packet.pressure, 0.0f, 1.0f),
      from_clamped_netfloat(packet.contact_area_major, 0.0f, 1.0f),
      from_clamped_netfloat(packet.contact_area_minor, 0.0f, 1.0f),
    };

    platf::touchpad_update(input->client_context.get(), touchpad);
  }

  /**
   * @brief Called to pass a touchpad hardware frame to the platform backend.
   *
   * @param input Retained stream input state.
   * @param packet The touchpad frame packet.
   */
  void passthrough(std::shared_ptr<input_t> &input, const touchpad_wire::frame_packet_t &packet) {
    static_assert(platf::MAX_TOUCHPAD_FRAME_CONTACTS >= touchpad_wire::max_contacts, "the platform must hold every contact a frame can carry");

    platf::touchpad_frame_t touchpad {};
    touchpad.contactCount = std::min(packet.contact_count, static_cast<std::uint8_t>(platf::MAX_TOUCHPAD_FRAME_CONTACTS));
    touchpad.buttonState = packet.button_state;
    touchpad.rotation = util::endian::little(packet.rotation);
    touchpad.deviceWidthMm = util::endian::little(packet.device_width_mm);
    touchpad.deviceHeightMm = util::endian::little(packet.device_height_mm);

    for (std::uint8_t i = 0; i < touchpad.contactCount; ++i) {
      const auto &contact = packet.contacts[i];
      touchpad.contacts[i] = {
        contact.event_type,
        util::endian::little(contact.pointer_id),
        touchpad_wire::normalize_coordinate(util::endian::little(contact.x)),
        touchpad_wire::normalize_coordinate(util::endian::little(contact.y)),
        touchpad_wire::normalize_pressure(util::endian::little(contact.pressure)),
      };
    }

    platf::touchpad_frame_update(input->client_context.get(), touchpad);
  }

  /**
   * @brief Called to pass a pen message to the platform backend.
   * @param input The input context pointer.
   * @param packet The pen packet.
   * @param barrel_roll Resolved independent barrel roll, or unknown for legacy azimuth fallback.
   * @param received_at Host receipt timestamp used for macOS stroke startup.
   */
  void passthrough(std::shared_ptr<input_t> &input, PSS_PEN_PACKET packet, std::uint16_t barrel_roll, std::chrono::steady_clock::time_point received_at) {
#ifdef __APPLE__
    // Quartz retains the last valid point for events without coordinates.
    if (packet->eventType == LI_TOUCH_EVENT_CANCEL_ALL || packet->eventType == LI_TOUCH_EVENT_CANCEL || packet->eventType == LI_TOUCH_EVENT_HOVER_LEAVE || packet->eventType == LI_TOUCH_EVENT_BUTTON_ONLY) {
      platf::pen_input_t pen {};
      pen.eventType = packet->eventType;
      pen.toolType = packet->toolType;
      pen.penButtons = packet->penButtons;
      emit_pen(input, {}, pen);
      return;
    }
#endif
    const auto pointer_data = prepare_absolute_pointer_data(input, packet);
    if (!pointer_data) {
      return;
    }

    platf::pen_input_t pen {
      packet->eventType,
      packet->toolType,
      packet->penButtons,
      packet->tilt,
      pointer_data->rotation,
      pointer_data->coords.first,
      pointer_data->coords.second,
      from_clamped_netfloat(packet->pressureOrDistance, 0.0f, 1.0f),
      pointer_data->contact_area.first,
      pointer_data->contact_area.second,
    };

    pen.barrelRoll = barrel_roll == pen_wire::unknown ? pen.rotation : barrel_roll;
    pen.received_at = received_at;
    emit_pen(input, pointer_data->touch_port, pen);
  }

  /**
   * @brief Called to pass a controller touch message to the platform backend.
   * @param input The input context pointer.
   * @param packet The controller touch packet.
   */
  void passthrough(std::shared_ptr<input_t> &input, PSS_CONTROLLER_TOUCH_PACKET packet) {
    if (!config::input.controller || config::input.gamepad_driver == config::GAMEPAD_DRIVER_NONE) {
      return;
    }

    if (packet->controllerNumber < 0 || packet->controllerNumber >= input->gamepads.size()) {
      BOOST_LOG(warning) << "ControllerNumber out of range ["sv << packet->controllerNumber << ']';
      return;
    }

    auto &gamepad = input->gamepads[packet->controllerNumber];
    if (gamepad.id < 0) {
      BOOST_LOG(warning) << "ControllerNumber ["sv << packet->controllerNumber << "] not allocated"sv;
      return;
    }

    platf::gamepad_touch_t touch {
      {gamepad.id, packet->controllerNumber},
      packet->eventType,
      util::endian::little(packet->pointerId),
      from_clamped_netfloat(packet->x, 0.0f, 1.0f),
      from_clamped_netfloat(packet->y, 0.0f, 1.0f),
      from_clamped_netfloat(packet->pressure, 0.0f, 1.0f),
    };

    platf::gamepad_touch(platf_input, touch);
  }

  /**
   * @brief Called to pass a controller motion message to the platform backend.
   * @param input The input context pointer.
   * @param packet The controller motion packet.
   */
  void passthrough(std::shared_ptr<input_t> &input, PSS_CONTROLLER_MOTION_PACKET packet) {
    if (!config::input.controller || config::input.gamepad_driver == config::GAMEPAD_DRIVER_NONE) {
      return;
    }

    if (packet->controllerNumber < 0 || packet->controllerNumber >= input->gamepads.size()) {
      BOOST_LOG(warning) << "ControllerNumber out of range ["sv << packet->controllerNumber << ']';
      return;
    }

    auto &gamepad = input->gamepads[packet->controllerNumber];
    if (gamepad.id < 0) {
      BOOST_LOG(warning) << "ControllerNumber ["sv << packet->controllerNumber << "] not allocated"sv;
      return;
    }

    platf::gamepad_motion_t motion {
      {gamepad.id, packet->controllerNumber},
      packet->motionType,
      from_netfloat(packet->x),
      from_netfloat(packet->y),
      from_netfloat(packet->z),
    };

    platf::gamepad_motion(platf_input, motion);
  }

  /**
   * @brief Called to pass a controller battery message to the platform backend.
   * @param input The input context pointer.
   * @param packet The controller battery packet.
   */
  void passthrough(std::shared_ptr<input_t> &input, PSS_CONTROLLER_BATTERY_PACKET packet) {
    if (!config::input.controller || config::input.gamepad_driver == config::GAMEPAD_DRIVER_NONE) {
      return;
    }

    if (packet->controllerNumber < 0 || packet->controllerNumber >= input->gamepads.size()) {
      BOOST_LOG(warning) << "ControllerNumber out of range ["sv << packet->controllerNumber << ']';
      return;
    }

    auto &gamepad = input->gamepads[packet->controllerNumber];
    if (gamepad.id < 0) {
      BOOST_LOG(warning) << "ControllerNumber ["sv << packet->controllerNumber << "] not allocated"sv;
      return;
    }

    platf::gamepad_battery_t battery {
      {gamepad.id, packet->controllerNumber},
      packet->batteryState,
      packet->batteryPercentage
    };

    platf::gamepad_battery(platf_input, battery);
  }

  /**
   * @brief Forward a client input packet directly to the platform backend.
   *
   * @param input Platform input backend that receives the event.
   * @param packet Protocol packet being processed.
   */
  void passthrough(std::shared_ptr<input_t> &input, PNV_MULTI_CONTROLLER_PACKET packet) {
    if (!config::input.controller || config::input.gamepad_driver == config::GAMEPAD_DRIVER_NONE) {
      return;
    }

    if (packet->controllerNumber < 0 || packet->controllerNumber >= input->gamepads.size()) {
      BOOST_LOG(warning) << "ControllerNumber out of range ["sv << packet->controllerNumber << ']';

      return;
    }

    auto &gamepad = input->gamepads[packet->controllerNumber];

    if (!(packet->activeGamepadMask & (1 << packet->controllerNumber))) {
      // A new connection can clear an unused slot to remove a retained gamepad.
      if (gamepad.id >= 0) {
        ::input::free_gamepad(platf_input, gamepad.id);
        gamepad.id = -1;
      }
      return;
    }

    // A legacy client can send its first state before any controller arrival.
    if (gamepad.id < 0 && alloc_gamepad(input, packet->controllerNumber, {}) < 0) {
      return;
    }

    std::uint16_t bf = packet->buttonFlags;
    std::uint32_t bf2 = packet->buttonFlags2;
    platf::gamepad_state_t gamepad_state {
      bf | (bf2 << 16),
      packet->leftTrigger,
      packet->rightTrigger,
      packet->leftStickX,
      packet->leftStickY,
      packet->rightStickX,
      packet->rightStickY
    };

    auto bf_new = gamepad_state.buttonFlags;
    switch (gamepad.back_button_state) {
      using enum button_state_e;
      case UP:
        if (!(platf::BACK & bf_new)) {
          gamepad.back_button_state = NONE;
        }
        gamepad_state.buttonFlags &= ~platf::BACK;
        break;
      case DOWN:
        if (platf::BACK & bf_new) {
          gamepad.back_button_state = NONE;
        }
        gamepad_state.buttonFlags |= platf::BACK;
        break;
      case NONE:
        break;
    }

    bf = gamepad_state.buttonFlags ^ gamepad.gamepad_state.buttonFlags;
    bf_new = gamepad_state.buttonFlags;

    if (platf::BACK & bf) {
      if (platf::BACK & bf_new) {
        // Don't emulate home button if timeout < 0
        if (config::input.back_button_timeout >= 0ms) {
          auto f = [input, controller = packet->controllerNumber]() {
            auto &gamepad = input->gamepads[controller];

            auto &state = gamepad.gamepad_state;

            // Force the back button up
            gamepad.back_button_state = button_state_e::UP;
            state.buttonFlags &= ~platf::BACK;
            platf::gamepad_update(platf_input, gamepad.id, state);

            // Press Home button
            state.buttonFlags |= platf::HOME;
            platf::gamepad_update(platf_input, gamepad.id, state);

            // Sleep for a short time to allow the input to be detected
            std::this_thread::sleep_for(std::chrono::milliseconds(100));

            // Release Home button
            state.buttonFlags &= ~platf::HOME;
            platf::gamepad_update(platf_input, gamepad.id, state);

            gamepad.back_timeout_id = nullptr;
          };

          gamepad.back_timeout_id = task_pool.pushDelayed(std::move(f), config::input.back_button_timeout).task_id;
        }
      } else if (gamepad.back_timeout_id) {
        task_pool.cancel(gamepad.back_timeout_id);
        gamepad.back_timeout_id = nullptr;
      }
    }

    platf::gamepad_update(platf_input, gamepad.id, gamepad_state);

    gamepad.gamepad_state = gamepad_state;
  }

  /**
   * @brief Validate the declared and available sizes of a fixed-size input packet.
   *
   * @tparam Packet Protocol packet structure.
   * @param packet Raw packet bytes.
   * @param declared_size Packet size declared after the size field.
   * @return True when both sizes safely contain the fixed packet structure.
   */
  template<typename Packet>
  bool validate_fixed_input_packet(std::span<const std::uint8_t> packet, std::uint32_t declared_size) {
    if (constexpr auto expected_size = static_cast<std::uint32_t>(sizeof(Packet) - sizeof(std::uint32_t)); declared_size != expected_size) {
      return false;
    }
    return packet.size() >= sizeof(Packet);
  }

  /**
   * @brief Validate an input packet before any typed access or batching.
   *
   * @param packet Raw packet bytes.
   * @param parsed_header Optional destination for the safely copied packet header.
   * @return True when the packet is large enough for its declared and protocol-specific fields.
   */
  bool validate_input_packet(std::span<const std::uint8_t> packet, NV_INPUT_HEADER *parsed_header = nullptr) {
    if (packet.size() < sizeof(NV_INPUT_HEADER)) {
      return false;
    }

    NV_INPUT_HEADER header {};
    std::memcpy(&header, packet.data(), sizeof(header));
    if (parsed_header) {
      *parsed_header = header;
    }

    const auto declared_size = util::endian::big(header.size);
    if (declared_size < sizeof(header.magic) || declared_size > packet.size() - sizeof(header.size)) {
      return false;
    }

    switch (util::endian::little(header.magic)) {
      case MOUSE_MOVE_REL_MAGIC_GEN5:
        return validate_fixed_input_packet<NV_REL_MOUSE_MOVE_PACKET>(packet, declared_size);
      case MOUSE_MOVE_ABS_MAGIC:
        return validate_fixed_input_packet<NV_ABS_MOUSE_MOVE_PACKET>(packet, declared_size);
      case MOUSE_BUTTON_DOWN_EVENT_MAGIC_GEN5:
      case MOUSE_BUTTON_UP_EVENT_MAGIC_GEN5:
        return validate_fixed_input_packet<NV_MOUSE_BUTTON_PACKET>(packet, declared_size);
      case SCROLL_MAGIC_GEN5:
        return validate_fixed_input_packet<NV_SCROLL_PACKET>(packet, declared_size);
      case SS_HSCROLL_MAGIC:
        return validate_fixed_input_packet<SS_HSCROLL_PACKET>(packet, declared_size);
      case KEY_DOWN_EVENT_MAGIC:
      case KEY_UP_EVENT_MAGIC:
        return validate_fixed_input_packet<NV_KEYBOARD_PACKET>(packet, declared_size);
      case UTF8_TEXT_EVENT_MAGIC:
        return declared_size - sizeof(header.magic) <= UTF8_TEXT_EVENT_MAX_COUNT;
      case MULTI_CONTROLLER_MAGIC_GEN5:
        return validate_fixed_input_packet<NV_MULTI_CONTROLLER_PACKET>(packet, declared_size);
      case apple_pencil_wire::magic:
        return packet.size() == sizeof(apple_pencil_wire::packet_t) && validate_fixed_input_packet<apple_pencil_wire::packet_t>(packet, declared_size);
      case mac_trackpad_wire::magnify_magic:
      case mac_trackpad_wire::rotate_magic:
        return validate_fixed_input_packet<mac_trackpad_wire::packet_t>(packet, declared_size);
      case SS_TOUCH_MAGIC:
        return validate_fixed_input_packet<SS_TOUCH_PACKET>(packet, declared_size);
      case touchpad_wire::magic:
        return validate_fixed_input_packet<touchpad_wire::packet_t>(packet, declared_size);
      case touchpad_wire::frame_magic:
        return touchpad_wire::valid_frame_size(packet.size(), header.size);
      case SS_PEN_MAGIC:
        return validate_fixed_input_packet<SS_PEN_PACKET>(packet, declared_size);
      case pen_wire::magic:
        return pen_wire::valid_size(packet.size(), header.size);
      case SS_CONTROLLER_ARRIVAL_MAGIC:
        return validate_fixed_input_packet<SS_CONTROLLER_ARRIVAL_PACKET>(packet, declared_size);
      case SS_CONTROLLER_TOUCH_MAGIC:
        return validate_fixed_input_packet<SS_CONTROLLER_TOUCH_PACKET>(packet, declared_size);
      case SS_CONTROLLER_MOTION_MAGIC:
        return validate_fixed_input_packet<SS_CONTROLLER_MOTION_PACKET>(packet, declared_size);
      case SS_CONTROLLER_BATTERY_MAGIC:
        return validate_fixed_input_packet<SS_CONTROLLER_BATTERY_PACKET>(packet, declared_size);
      default:
        return true;
    }
  }

  /**
   * @brief Enumerates supported batch result options.
   */
  enum class batch_result_e {
    batched,  ///< This entry was batched with the source entry
    not_batchable,  ///< Not eligible to batch but continue attempts to batch
    terminate_batch,  ///< Stop trying to batch with this entry
  };

  /**
   * @brief Batch two relative mouse messages.
   * @param dest The original packet to batch into.
   * @param src A later packet to attempt to batch.
   * @return The status of the batching operation.
   */
  batch_result_e batch(PNV_REL_MOUSE_MOVE_PACKET dest, PNV_REL_MOUSE_MOVE_PACKET src) {
    using enum batch_result_e;
    short deltaX;
    short deltaY;

    // Batching is safe as long as the result doesn't overflow a 16-bit integer
    if (!__builtin_add_overflow(util::endian::big(dest->deltaX), util::endian::big(src->deltaX), &deltaX)) {
      return terminate_batch;
    }
    if (!__builtin_add_overflow(util::endian::big(dest->deltaY), util::endian::big(src->deltaY), &deltaY)) {
      return terminate_batch;
    }

    // Take the sum of deltas
    dest->deltaX = util::endian::big(deltaX);
    dest->deltaY = util::endian::big(deltaY);
    return batched;
  }

  /**
   * @brief Batch two absolute mouse messages.
   * @param dest The original packet to batch into.
   * @param src A later packet to attempt to batch.
   * @return The status of the batching operation.
   */
  batch_result_e batch(PNV_ABS_MOUSE_MOVE_PACKET dest, PNV_ABS_MOUSE_MOVE_PACKET src) {
    // Batching must only happen if the reference width and height don't change
    if (dest->width != src->width || dest->height != src->height) {
      return batch_result_e::terminate_batch;
    }

    // Take the latest absolute position
    *dest = *src;
    return batch_result_e::batched;
  }

  /**
   * @brief Batch two vertical scroll messages.
   * @param dest The original packet to batch into.
   * @param src A later packet to attempt to batch.
   * @return The status of the batching operation.
   */
  batch_result_e batch(PNV_SCROLL_PACKET dest, PNV_SCROLL_PACKET src) {
    short scrollAmt;

    // Batching is safe as long as the result doesn't overflow a 16-bit integer
    if (!__builtin_add_overflow(util::endian::big(dest->scrollAmt1), util::endian::big(src->scrollAmt1), &scrollAmt)) {
      return batch_result_e::terminate_batch;
    }

    // Take the sum of delta
    dest->scrollAmt1 = util::endian::big(scrollAmt);
    dest->scrollAmt2 = util::endian::big(scrollAmt);
    return batch_result_e::batched;
  }

  /**
   * @brief Batch two horizontal scroll messages.
   * @param dest The original packet to batch into.
   * @param src A later packet to attempt to batch.
   * @return The status of the batching operation.
   */
  batch_result_e batch(PSS_HSCROLL_PACKET dest, PSS_HSCROLL_PACKET src) {
    short scrollAmt;

    // Batching is safe as long as the result doesn't overflow a 16-bit integer
    if (!__builtin_add_overflow(util::endian::big(dest->scrollAmount), util::endian::big(src->scrollAmount), &scrollAmt)) {
      return batch_result_e::terminate_batch;
    }

    // Take the sum of delta
    dest->scrollAmount = util::endian::big(scrollAmt);
    return batch_result_e::batched;
  }

  /**
   * @brief Batch two controller state messages.
   * @param dest The original packet to batch into.
   * @param src A later packet to attempt to batch.
   * @return The status of the batching operation.
   */
  batch_result_e batch(PNV_MULTI_CONTROLLER_PACKET dest, PNV_MULTI_CONTROLLER_PACKET src) {
    using enum batch_result_e;
    // Do not allow batching if the active controllers change
    if (dest->activeGamepadMask != src->activeGamepadMask) {
      return terminate_batch;
    }

    // We can only batch entries for the same controller, but allow batching attempts to continue
    // in case we have more packets for this controller later in the queue.
    if (dest->controllerNumber != src->controllerNumber) {
      return not_batchable;
    }

    // Do not allow batching if the button state changes on this controller
    if (dest->buttonFlags != src->buttonFlags || dest->buttonFlags2 != src->buttonFlags2) {
      return terminate_batch;
    }

    // Take the latest state
    *dest = *src;
    return batched;
  }

  /**
   * @brief Batch two touch messages.
   * @param dest The original packet to batch into.
   * @param src A later packet to attempt to batch.
   * @return The status of the batching operation.
   */
  batch_result_e batch(PSS_TOUCH_PACKET dest, PSS_TOUCH_PACKET src) {
    using enum batch_result_e;
    // Only batch hover or move events
    if (dest->eventType != LI_TOUCH_EVENT_MOVE && dest->eventType != LI_TOUCH_EVENT_HOVER) {
      return terminate_batch;
    }

    // Don't batch beyond state changing events
    if (src->eventType != LI_TOUCH_EVENT_MOVE && src->eventType != LI_TOUCH_EVENT_HOVER) {
      return terminate_batch;
    }

    // Batched events must be the same pointer ID
    if (dest->pointerId != src->pointerId) {
      return not_batchable;
    }

    // The pointer must be in the same state
    if (dest->eventType != src->eventType) {
      return terminate_batch;
    }

    // Take the latest state
    *dest = *src;
    return batched;
  }

#ifndef __APPLE__
  /**
   * @brief Batch two pen messages.
   * @param dest The original packet to batch into.
   * @param src A later packet to attempt to batch.
   * @return The status of the batching operation.
   */
  batch_result_e batch(PSS_PEN_PACKET dest, PSS_PEN_PACKET src) {
    using enum batch_result_e;
    // Only batch hover or move events
    if (dest->eventType != LI_TOUCH_EVENT_MOVE && dest->eventType != LI_TOUCH_EVENT_HOVER) {
      return terminate_batch;
    }

    // Batched events must be the same type
    if (dest->eventType != src->eventType) {
      return terminate_batch;
    }

    // Do not allow batching if the button state changes
    if (dest->penButtons != src->penButtons) {
      return terminate_batch;
    }

    // Do not batch beyond tool changes
    if (dest->toolType != src->toolType) {
      return terminate_batch;
    }

    // Take the latest state
    *dest = *src;
    return batched;
  }
#endif

  /**
   * @brief Batch two controller touch messages.
   * @param dest The original packet to batch into.
   * @param src A later packet to attempt to batch.
   * @return The status of the batching operation.
   */
  batch_result_e batch(PSS_CONTROLLER_TOUCH_PACKET dest, PSS_CONTROLLER_TOUCH_PACKET src) {
    using enum batch_result_e;
    // Only batch hover or move events
    if (dest->eventType != LI_TOUCH_EVENT_MOVE && dest->eventType != LI_TOUCH_EVENT_HOVER) {
      return terminate_batch;
    }

    // We can only batch entries for the same controller, but allow batching attempts to continue
    // in case we have more packets for this controller later in the queue.
    if (dest->controllerNumber != src->controllerNumber) {
      return not_batchable;
    }

    // Don't batch beyond state changing events
    if (src->eventType != LI_TOUCH_EVENT_MOVE && src->eventType != LI_TOUCH_EVENT_HOVER) {
      return terminate_batch;
    }

    // Batched events must be the same pointer ID
    if (dest->pointerId != src->pointerId) {
      return not_batchable;
    }

    // The pointer must be in the same state
    if (dest->eventType != src->eventType) {
      return terminate_batch;
    }

    // Take the latest state
    *dest = *src;
    return batched;
  }

  /**
   * @brief Batch two controller motion messages.
   * @param dest The original packet to batch into.
   * @param src A later packet to attempt to batch.
   * @return The status of the batching operation.
   */
  batch_result_e batch(PSS_CONTROLLER_MOTION_PACKET dest, PSS_CONTROLLER_MOTION_PACKET src) {
    using enum batch_result_e;
    // We can only batch entries for the same controller, but allow batching attempts to continue
    // in case we have more packets for this controller later in the queue.
    if (dest->controllerNumber != src->controllerNumber) {
      return not_batchable;
    }

    // Batched events must be the same sensor
    if (dest->motionType != src->motionType) {
      return not_batchable;
    }

    // Take the latest state
    *dest = *src;
    return batched;
  }

  /**
   * @brief Batch two input messages.
   * @param dest The original packet to batch into.
   * @param src A later packet to attempt to batch.
   * @return The status of the batching operation.
   */
  batch_result_e batch(PNV_INPUT_HEADER dest, PNV_INPUT_HEADER src) {
    // We can only batch if the packet types are the same
    if (dest->magic != src->magic) {
      return batch_result_e::terminate_batch;
    }

    // We can only batch certain message types
    switch (util::endian::little(dest->magic)) {
      case MOUSE_MOVE_REL_MAGIC_GEN5:
        return batch((PNV_REL_MOUSE_MOVE_PACKET) dest, (PNV_REL_MOUSE_MOVE_PACKET) src);
      case MOUSE_MOVE_ABS_MAGIC:
        return batch((PNV_ABS_MOUSE_MOVE_PACKET) dest, (PNV_ABS_MOUSE_MOVE_PACKET) src);
      case SCROLL_MAGIC_GEN5:
        return batch((PNV_SCROLL_PACKET) dest, (PNV_SCROLL_PACKET) src);
      case SS_HSCROLL_MAGIC:
        return batch((PSS_HSCROLL_PACKET) dest, (PSS_HSCROLL_PACKET) src);
      case MULTI_CONTROLLER_MAGIC_GEN5:
        return batch((PNV_MULTI_CONTROLLER_PACKET) dest, (PNV_MULTI_CONTROLLER_PACKET) src);
      case SS_TOUCH_MAGIC:
#ifdef __APPLE__
        return batch_result_e::terminate_batch;
#else
        return batch((PSS_TOUCH_PACKET) dest, (PSS_TOUCH_PACKET) src);
#endif
#ifdef __APPLE__
      case SS_PEN_MAGIC:
      case pen_wire::magic:
        return batch_result_e::terminate_batch;
#else
      case SS_PEN_MAGIC:
        return batch((PSS_PEN_PACKET) dest, (PSS_PEN_PACKET) src);
      case pen_wire::magic:
        {
          auto dest_pen = reinterpret_cast<pen_wire::packet_t *>(dest);
          auto src_pen = reinterpret_cast<pen_wire::packet_t *>(src);
          auto result = batch(&dest_pen->pen, &src_pen->pen);
          if (result == batch_result_e::batched) {
            dest_pen->barrelRoll = src_pen->barrelRoll;
            dest_pen->reserved = src_pen->reserved;
          }
          return result;
        }
#endif
      case SS_CONTROLLER_TOUCH_MAGIC:
        return batch((PSS_CONTROLLER_TOUCH_PACKET) dest, (PSS_CONTROLLER_TOUCH_PACKET) src);
      case SS_CONTROLLER_MOTION_MAGIC:
        return batch((PSS_CONTROLLER_MOTION_PACKET) dest, (PSS_CONTROLLER_MOTION_PACKET) src);
      default:
        // Not a batchable message type
        return batch_result_e::terminate_batch;
    }
  }

  /**
   * @brief Process a bounded batch of queued packets for one stream.
   *
   * @param input Retained stream input state.
   */
  void passthrough_queued_messages(std::shared_ptr<input_t> input);

  /**
   * @brief Queue one packet-processing task for a stream.
   *
   * @param input Retained stream input state.
   */
  void schedule_input_packet_task(const std::shared_ptr<input_t> &input) {
#ifdef SUNSHINE_TESTS
    if (const auto &sink = input_task_sink(); sink) {
      sink(input);
      return;
    }
#endif
    task_pool.push(passthrough_queued_messages, input);
  }

  /**
   * @brief Process one queued input packet for a stream.
   *
   * @param input Retained stream input state.
   * @return True if a packet was processed, or false when the stream queue is empty.
   */
  bool passthrough_next_message(std::shared_ptr<input_t> &input) {
    // 'entry' backs the 'payload' pointer, so they must remain in scope together
    input_t::queued_input_t entry;
    PNV_INPUT_HEADER payload;

    // Lock the input queue while batching, but release it before sending
    // the input to the OS. This avoids potentially lengthy lock contention
    // in the control stream thread while input is being processed by the OS.
    {
      std::scoped_lock lg(input->input_queue_lock);

      // If the session stopped or all entries have already been processed, nothing to do
      if (input->input_stopped || input->input_queue.empty()) {
        input->input_task_scheduled = false;
        return false;
      }

      // Pop off the first entry, which we will send
      entry = std::move(input->input_queue.front());
      payload = (PNV_INPUT_HEADER) entry.bytes.data();
      input->input_queue.pop_front();

      // Try to batch with remaining items on the queue
      auto i = input->input_queue.begin();
      while (i != input->input_queue.end()) {
        auto batchable_payload = (PNV_INPUT_HEADER) i->bytes.data();

        auto batch_result = batch(payload, batchable_payload);
        if (batch_result == batch_result_e::terminate_batch) {
          // Stop batching
          break;
        } else if (batch_result == batch_result_e::batched) {
          // Erase this entry since it was batched
          i = input->input_queue.erase(i);
        } else {
          // We couldn't batch this entry, but try to batch later entries.
          i++;
        }
      }
    }

    // Print the final input packet
    input::print(payload);

#ifdef SUNSHINE_TESTS
    if (const auto &hook = input_packet_hook(); hook) {
      hook(util::endian::little(payload->magic));
    }
#endif

    // Send the batched input to the OS
    const auto type = util::endian::little(payload->magic);
    switch (type) {
      case MOUSE_MOVE_REL_MAGIC_GEN5:
        passthrough(input, (PNV_REL_MOUSE_MOVE_PACKET) payload);
        break;
      case MOUSE_MOVE_ABS_MAGIC:
        passthrough(input, (PNV_ABS_MOUSE_MOVE_PACKET) payload);
        break;
      case MOUSE_BUTTON_DOWN_EVENT_MAGIC_GEN5:
      case MOUSE_BUTTON_UP_EVENT_MAGIC_GEN5:
        passthrough(input, (PNV_MOUSE_BUTTON_PACKET) payload);
        break;
      case SCROLL_MAGIC_GEN5:
        passthrough(input, (PNV_SCROLL_PACKET) payload);
        break;
      case SS_HSCROLL_MAGIC:
        passthrough(input, (PSS_HSCROLL_PACKET) payload);
        break;
      case KEY_DOWN_EVENT_MAGIC:
      case KEY_UP_EVENT_MAGIC:
        passthrough(input, (PNV_KEYBOARD_PACKET) payload);
        break;
      case UTF8_TEXT_EVENT_MAGIC:
        passthrough(static_cast<const NV_UNICODE_PACKET *>(static_cast<const void *>(payload)));
        break;
      case MULTI_CONTROLLER_MAGIC_GEN5:
        passthrough(input, (PNV_MULTI_CONTROLLER_PACKET) payload);
        break;
#ifdef __APPLE__
      case apple_pencil_wire::magic:
        passthrough(input, *reinterpret_cast<const apple_pencil_wire::packet_t *>(payload));
        break;
      case mac_trackpad_wire::magnify_magic:
      case mac_trackpad_wire::rotate_magic:
        passthrough(input, *reinterpret_cast<const mac_trackpad_wire::packet_t *>(payload), type == mac_trackpad_wire::rotate_magic);
        break;
#endif
      case SS_TOUCH_MAGIC:
        passthrough(input, (PSS_TOUCH_PACKET) payload);
        break;
      case touchpad_wire::magic:
        passthrough(input, *reinterpret_cast<const touchpad_wire::packet_t *>(payload));
        break;
      case touchpad_wire::frame_magic:
        passthrough(input, *reinterpret_cast<const touchpad_wire::frame_packet_t *>(payload));
        break;
      case SS_PEN_MAGIC:
        passthrough(input, (PSS_PEN_PACKET) payload, pen_wire::unknown, entry.received_at);
        break;
      case pen_wire::magic:
        {
          auto packet = reinterpret_cast<pen_wire::packet_t *>(payload);
          passthrough(input, &packet->pen, pen_wire::decode_roll(packet->barrelRoll), entry.received_at);
          break;
        }
      case SS_CONTROLLER_ARRIVAL_MAGIC:
        passthrough(input, (PSS_CONTROLLER_ARRIVAL_PACKET) payload);
        break;
      case SS_CONTROLLER_TOUCH_MAGIC:
        passthrough(input, (PSS_CONTROLLER_TOUCH_PACKET) payload);
        break;
      case SS_CONTROLLER_MOTION_MAGIC:
        passthrough(input, (PSS_CONTROLLER_MOTION_PACKET) payload);
        break;
      case SS_CONTROLLER_BATTERY_MAGIC:
        passthrough(input, (PSS_CONTROLLER_BATTERY_PACKET) payload);
        break;
    }
    return true;
  }

  void passthrough_queued_messages(std::shared_ptr<input_t> input) {
    // Bound each turn so other task-pool work can run during sustained input.
    constexpr std::size_t packets_per_task = 32;
    for (std::size_t processed = 0; processed < packets_per_task; ++processed) {
      if (!passthrough_next_message(input)) {
        return;
      }
    }

    // Keep ownership until the next task is queued. New packets arriving meanwhile
    // see input_task_scheduled and do not create a competing worker.
    bool has_more;
    {
      std::lock_guard lock {input->input_queue_lock};
      has_more = !input->input_queue.empty();
      if (!has_more) {
        input->input_task_scheduled = false;
      }
    }
    if (has_more) {
      schedule_input_packet_task(input);
    }
  }

  /**
   * @brief Called on the control stream thread to queue an input message.
   * @param input The input context pointer.
   * @param input_data The input message.
   */
  void passthrough(std::shared_ptr<input_t> &input, std::vector<std::uint8_t> &&input_data) {
    NV_INPUT_HEADER header {};
    if (!validate_input_packet(input_data, &header)) {
      if (util::endian::little(header.magic) == pen_wire::magic) {
        std::lock_guard lock {input->input_queue_lock};
        const auto now = std::chrono::steady_clock::now();
        if (now < input->next_invalid_pen_warning) {
          return;
        }
        input->next_invalid_pen_warning = now + 5s;
        BOOST_LOG(warning) << "Dropping malformed barrel-roll pen packet: declared payload "
                           << util::endian::big(header.size) << " (expected 36), actual bytes "
                           << input_data.size() << " (expected 40)";
        return;
      }
      if (input_data.size() >= sizeof(header)) {
        BOOST_LOG(warning)
          << "Dropping malformed input packet type ["sv
          << util::hex(util::endian::little(header.magic)).to_string_view()
          << "] with declared payload size ["sv << util::endian::big(header.size)
          << "] and actual size ["sv << input_data.size() << ']';
      } else {
        BOOST_LOG(warning) << "Dropping malformed input packet with actual size ["sv << input_data.size() << ']';
      }
      return;
    }

    const auto magic = util::endian::little(header.magic);
    std::chrono::steady_clock::time_point received_at;
#ifdef __APPLE__
    if (magic == SS_PEN_MAGIC || magic == pen_wire::magic) {
      received_at = std::chrono::steady_clock::now();
    }
#endif
    bool schedule_task = false;
    {
      std::lock_guard lock {input->input_queue_lock};
      if (input->input_stopped) {
        return;
      }
      if (magic == SS_PEN_MAGIC) {
        input->pen_roll_probe.reset();
      } else if (magic == pen_wire::magic) {
        auto &packet = *reinterpret_cast<pen_wire::packet_t *>(input_data.data());
        // Observe every packet before MOVE/HOVER coalescing can discard hardware changes.
        packet.barrelRoll = util::endian::little(input->pen_roll_probe.select(
          pen_wire::decode_roll(packet.barrelRoll),
          pen_wire::decode_roll(packet.pen.rotation)
        ));
      }
      input->input_queue.push_back({std::move(input_data), received_at});
      if (!input->input_task_scheduled) {
        input->input_task_scheduled = true;
        schedule_task = true;
      }
    }
    if (schedule_task) {
      schedule_input_packet_task(input);
    }
  }

  /**
   * @brief Release every pressed mouse button tracked by Sunshine.
   */
  void reset_mouse_buttons() {
    for (int button = 0; button < mouse_press.size(); ++button) {
      if (mouse_press[button]) {
        platf::button_mouse(platf_input, button, true);
        mouse_press[button] = false;
      }
    }
  }

  /**
   * @brief Release every pressed keyboard key tracked by Sunshine.
   */
  void reset_keyboard_keys() {
    for (auto &[key, state] : key_press) {
      if (state.pressed) {
        // key_press is keyed on the client's unmapped virtual-key code, but the press was
        // emitted through map_keycode(). Release the host key that actually went down,
        // otherwise a remapped modifier stays latched after the client disconnects.
        // The full 16-bit code is preserved so the Undo/Cut/Copy/Paste keycodes
        // (0x0100-0x0103) are released with the same code they were pressed with.
        emit_keyboard_update(map_keycode(vk_from_kpid(key)), true, flags_from_kpid(key), state.extended);
        state.pressed = false;
      }
    }
  }

  /**
   * @brief Neutralize retained gamepads without destroying their virtual devices.
   *
   * @param input Retained stream input state to neutralize.
   */
  void reset_gamepads(const std::shared_ptr<input_t> &input) {
    for (int client_index = 0; client_index < input->gamepads.size(); ++client_index) {
      auto &gamepad = input->gamepads[client_index];
      if (gamepad.back_timeout_id) {
        task_pool.cancel(gamepad.back_timeout_id);
        gamepad.back_timeout_id = nullptr;
      }
      if (gamepad.id >= 0) {
        platf::gamepad_update(platf_input, gamepad.id, {});
        platf::gamepad_touch(
          platf_input,
          {{gamepad.id, static_cast<std::uint8_t>(client_index)}, LI_TOUCH_EVENT_CANCEL_ALL, 0, 0.0F, 0.0F, 0.0F}
        );
      }
      gamepad.gamepad_state = {};
      gamepad.back_button_state = button_state_e::NONE;
    }
  }

  /**
   * @brief Reset all pressed input state for a disconnected stream.
   *
   * @param input Retained stream input state to reset.
   */
  void reset_input_state(const std::shared_ptr<input_t> &input) {
    reset_mouse_buttons();
    reset_keyboard_keys();
    reset_gamepads(input);
#ifdef __APPLE__
    input->scroll_brake_left_down = false;
    if (input->apple_pencil_squeeze_position) {
      platf::macos::post_apple_pencil_gesture(apple_pencil_wire::event_t::squeeze_cancel, *input->apple_pencil_squeeze_position);
      input->apple_pencil_squeeze_position.reset();
    }
    if (input->mac_magnify_active) {
      platf::macos::touch_magnify(platf::macos::gesture_phase::cancelled, 0);
      input->mac_magnify_active = false;
    }
    if (input->mac_rotate_active) {
      platf::macos::touch_rotate(platf::macos::gesture_phase::cancelled, 0);
      input->mac_rotate_active = false;
    }
    input->native_mouse.reset();
    input->accumulated_vscroll_delta = 0;
    input->accumulated_hscroll_delta = 0;
    input->native_digitizer.reset();
    auto &touch = input->native_touch;
    release_native_touch_left(touch);
    finish_native_touch_magnify(touch, true);
    if (touch.sample_task) {
      task_pool.cancel(touch.sample_task);
    }
    release_native_touch_right(touch);
    touch = {};
    // Retained client contexts survive disconnect, so their pen must explicitly leave range.
    platf::pen_input_t pen {};
    pen.eventType = LI_TOUCH_EVENT_CANCEL_ALL;
    emit_pen(input, {}, pen);
#endif
  }

  /**
   * @brief Reset the object to its initial empty state.
   */
  void reset(std::shared_ptr<input_t> &input) {
    {
      std::lock_guard lock {input->input_queue_lock};
      input->input_stopped = true;
      ++input->input_generation;
      input->input_queue.clear();
      input->pen_roll_probe.reset();
      // Queue cleanup before any resumed-session message can be scheduled.
      task_pool.push(reset_input_state, input);
    }
    task_pool.cancel(key_press_repeat_id);
    task_pool.cancel(input->mouse_left_button_timeout);
  }

  void terminate_gamepads() {
    retained_input_map_t inputs;
    {
      auto &state = retained_input_state();
      std::lock_guard lock {state.mutex};
      state.inputs.swap(inputs);
    }

    if (!inputs.empty()) {
      dispatch_input_task([inputs = std::move(inputs)]() {
        destroy_gamepads(inputs);
      });
    }
  }

  void terminate_gamepads(const std::string_view session_id) {
    std::shared_ptr<input_t> input;
    {
      auto &state = retained_input_state();
      std::lock_guard lock {state.mutex};
      const auto iter = state.inputs.find(session_id);
      if (iter == state.inputs.end()) {
        return;
      }

      input = std::move(iter->second);
      state.inputs.erase(iter);
    }

    dispatch_input_task([input = std::move(input)]() {
      destroy_gamepads(input);
    });
  }

  /**
   * @brief RAII helper that runs shutdown cleanup when destroyed.
   */
  class deinit_t: public platf::deinit_t {
  public:
    /**
     * @brief Destroy the input subsystem deinitializer.
     */
    ~deinit_t() override {
      retained_input_map_t inputs;
      {
        auto &state = retained_input_state();
        std::lock_guard lock {state.mutex};
        state.inputs.swap(inputs);
      }
      destroy_gamepads(inputs);
      platf_input.reset();
    }
  };

  /**
   * @brief Initialize the platform input backend.
   */
  [[nodiscard]] std::unique_ptr<platf::deinit_t> init() {
    platf_input = platf::input();

    return std::make_unique<deinit_t>();
  }

  /**
   * @brief Probe connected gamepads and update input capability state.
   */
  bool probe_gamepads() {
    const auto &gamepads = platf::supported_gamepads(std::addressof(platf_input));
    return std::ranges::none_of(gamepads, [](const auto &gamepad) {
      return gamepad.is_enabled && gamepad.name != "auto";
    });
  }

  void refresh_virtual_input() {
    dispatch_input_task([]() {
      if (platf_input) {
        task_pool.cancel(key_press_repeat_id);
        key_press_repeat_id = nullptr;
#ifdef __APPLE__
        // Release outside the registry lock. A disconnect resets only its own HID device.
        std::vector<std::shared_ptr<input_t>> sessions;
        {
          auto &state = retained_input_state();
          std::lock_guard lock {state.mutex};
          for (const auto &[id, session] : state.inputs) {
            sessions.push_back(session);
          }
        }
        for (const auto &session : sessions) {
          session->native_mouse.absolute();
        }
#endif
        reset_mouse_buttons();
        reset_keyboard_keys();
        auto &context = platf::virtualhid::get_input_context(platf_input);
        context.refresh_keyboard();
        context.refresh_mouse();
      }
    });
  }

  /**
   * @brief Allocate and initialize platform input state for a stream.
   */
  std::shared_ptr<input_t> alloc(safe::mail_t mail, std::string session_id) {
    std::shared_ptr<input_t> input;
    bool resumed = false;
    {
      auto &state = retained_input_state();
      std::lock_guard lock {state.mutex};
      const auto iter = state.inputs.find(session_id);
      if (iter != state.inputs.end()) {
        input = iter->second;
        resumed = true;
      } else {
        input = std::make_shared<input_t>(
          mail->event<input::touch_port_t>(mail::touch_port),
          mail->queue<platf::gamepad_feedback_msg_t>(mail::gamepad_feedback)
        );
        state.inputs.try_emplace(std::move(session_id), input);
      }
    }

    {
      std::lock_guard lock {input->input_queue_lock};
      input->input_stopped = false;
    }
    if (resumed) {
      dispatch_input_task([input, mail = std::move(mail)]() {
        rebind_input(input, mail);
      });
    }

#ifdef __APPLE__
    if (config::input.mouse && config::input.mac_native_mouse) {
      dispatch_input_task([input]() {
        input->native_mouse.reset(platf::macos::native_mouse::create([](int status) {
          BOOST_LOG(warning) << "Native mouse request failed (" << status << ")";
        }));
      });
    }
#endif

    // Workaround to ensure new frames will be captured when a client connects
    task_pool.pushDelayed([input]() {
#ifdef __APPLE__
      if (input->native_mouse.active()) {
        return;
      }
#endif
      platf::move_mouse(platf_input, 1, 1);
      platf::move_mouse(platf_input, -1, -1);
    },
                          100ms);

    return input;
  }

#ifdef SUNSHINE_TESTS
  namespace testing {
    void set_platform_input(platf::input_t input) {
      terminate_gamepads();
      platf_input = std::move(input);
      gamepadMask.reset();
    }

    platf::client_input_t *client_context(const std::shared_ptr<input_t> &input) {
      return input->client_context.get();
    }

    int alloc_gamepad(std::shared_ptr<input_t> &input, std::uint8_t client_index, const platf::gamepad_arrival_t &metadata) {
      return ::input::alloc_gamepad(input, client_index, metadata);
    }

    int gamepad_id(const std::shared_ptr<input_t> &input, std::uint8_t client_index) {
      if (!input || client_index >= input->gamepads.size()) {
        return -1;
      }
      return input->gamepads[client_index].id;
    }

    void set_input_packet_hook(std::function<void(std::uint32_t)> hook) {
      input_packet_hook() = std::move(hook);
    }

    void set_input_task_sink(std::function<void(std::shared_ptr<input_t>)> sink) {
      input_task_sink() = std::move(sink);
    }

    void process_queued_messages(std::shared_ptr<input_t> input) {
      ::input::passthrough_queued_messages(std::move(input));
    }

    void set_keyboard_sink(std::function<void(const keyboard_event_t &)> sink) {
      keyboard_sink() = std::move(sink);
    }

    void send_keyboard_packet(std::shared_ptr<input_t> &input, std::uint16_t key_code, std::uint8_t modifiers, std::uint8_t flags, bool release) {
      const std::uint32_t magic = release ? KEY_UP_EVENT_MAGIC : KEY_DOWN_EVENT_MAGIC;

      NV_KEYBOARD_PACKET packet {};
      packet.header.size = util::endian::big<std::uint32_t>(sizeof(packet) - sizeof(packet.header.size));
      packet.header.magic = util::endian::little(magic);
      packet.keyCode = static_cast<short>(key_code);
      packet.modifiers = static_cast<char>(modifiers);
      packet.flags = static_cast<char>(flags);

      // Keyboard packets are never batched, so this matches passthrough_next_message().
      ::input::passthrough(input, &packet);
    }

  #ifdef __APPLE__
    void set_native_mouse_sender(const std::shared_ptr<input_t> &input, platf::macos::native_mouse::sender_t sender) {
      input->native_mouse.reset(std::move(sender));
    }
  #endif

    void send_relative_mouse_packet(std::shared_ptr<input_t> &input, std::int16_t delta_x, std::int16_t delta_y) {
      NV_REL_MOUSE_MOVE_PACKET packet {};
      packet.header.size = util::endian::big<std::uint32_t>(sizeof(packet) - sizeof(packet.header.size));
      packet.header.magic = util::endian::little<std::uint32_t>(MOUSE_MOVE_REL_MAGIC_GEN5);
      packet.deltaX = util::endian::big(delta_x);
      packet.deltaY = util::endian::big(delta_y);

      ::input::passthrough(input, &packet);
    }

    void send_absolute_mouse_packet(std::shared_ptr<input_t> &input, std::int16_t x, std::int16_t y, std::int16_t width, std::int16_t height) {
      NV_ABS_MOUSE_MOVE_PACKET packet {};
      packet.header.size = util::endian::big<std::uint32_t>(sizeof(packet) - sizeof(packet.header.size));
      packet.header.magic = util::endian::little<std::uint32_t>(MOUSE_MOVE_ABS_MAGIC);
      packet.x = util::endian::big(x);
      packet.y = util::endian::big(y);
      packet.width = util::endian::big(width);
      packet.height = util::endian::big(height);

      ::input::passthrough(input, &packet);
    }

    void reset_keyboard_state() {
      task_pool.cancel(key_press_repeat_id);
      key_press_repeat_id = nullptr;
      key_press.clear();
    }

    void release_held_keys() {
      reset_keyboard_keys();
    }

    void send_mouse_button_packet(std::shared_ptr<input_t> &input, std::uint8_t button, bool release) {
      NV_MOUSE_BUTTON_PACKET packet {};
      packet.header.size = util::endian::big<std::uint32_t>(sizeof(packet) - sizeof(packet.header.size));
      packet.header.magic = util::endian::little<std::uint32_t>(release ? MOUSE_BUTTON_UP_EVENT_MAGIC_GEN5 : MOUSE_BUTTON_DOWN_EVENT_MAGIC_GEN5);
      packet.button = button;

      ::input::passthrough(input, &packet);
    }

    void release_held_mouse_buttons() {
      reset_mouse_buttons();
    }

    void set_pen_sink(std::function<void(const platf::touch_port_t &, const platf::pen_input_t &)> sink) {
      pen_sink = std::move(sink);
    }

    void process_next_input(const std::shared_ptr<input_t> &input) {
      auto session = input;
      passthrough_next_message(session);
    }

    bool is_valid_input_packet(std::span<const std::uint8_t> packet) {
      return ::input::validate_input_packet(packet);
    }

    std::size_t queued_input_packet_count(const std::shared_ptr<input_t> &input) {
      if (!input) {
        return 0;
      }

      std::lock_guard lock {input->input_queue_lock};
      return input->input_queue.size();
    }
  }  // namespace testing
#endif
}  // namespace input
