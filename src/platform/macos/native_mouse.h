/**
 * @file src/platform/macos/native_mouse.h
 * @brief Per-stream relative mouse routing and HID report delivery.
 */
#pragma once
#include "native_mouse_report.h"

#include <algorithm>
#include <functional>
#include <IOKit/IOReturn.h>
#include <utility>

namespace platf::macos::native_mouse {
  using report_t = decltype(report(0, 0, 0));  ///< Wire format without a report ID.
  using sender_t = std::function<bool(const report_t &)>;  ///< Owns the virtual device.

  /** @brief Retry only explicit startup readiness errors, never accepted motion. */
  template<class Post, class Wait>
  IOReturn post_report(bool &first, Post post, Wait wait) {
    int retries = std::exchange(first, false) ? 5 : 0;
    auto status = post();
    while (retries-- > 0 && (status == kIOReturnNotReady || status == kIOReturnOffline)) {
      wait();
      status = post();
    }
    return status;
  }

  /** @brief Create a mouse, returning an empty sender when unavailable. */
  sender_t create(void (*on_failure)(int));

  /** @brief Keep button ownership on one transport until release or mode change. */
  class session_t {
  public:
    /** @brief Provide a last-resort button-up path independent of Quartz press tracking. */
    explicit session_t(std::function<void(unsigned)> release = {}):
        release_button(std::move(release)) {
    }

    /** @brief Report whether relative motion currently owns the buttons. */
    bool active() const {
      return relative;
    }

    /** @brief Release held buttons before replacing the device. */
    void reset(sender_t sender = {}) {
      absolute();
      send = std::move(sender);
    }

    /** @brief Release HID buttons before resuming absolute Quartz positioning. */
    void absolute() {
      if (buttons) {
        submit(report(0, 0, 0));
      }
      buttons = 0;
      relative = false;
    }

    /** @brief Leave a Quartz drag on Quartz until its last button is up. */
    bool move(std::int16_t x, std::int16_t y, bool quartz_drag) {
      if (!send || (!relative && quartz_drag)) {
        return false;
      }
      relative = true;
      return submit(report(buttons, x, y));
    }

    /** @brief Translate Moonlight left, middle, right and side buttons to HID bits. */
    bool button(unsigned number, bool release) {
      if (!relative || number < 1 || number > 5) {
        return false;
      }
      auto bit = masks[number - 1];
      auto next = static_cast<std::uint8_t>(release ? buttons & ~bit : buttons | bit);
      if (next == buttons) {
        return true;
      }
      // A button-up is idempotent. Retry it on its original device before retiring it.
      const auto bytes = report(next, 0, 0);
      if (release && send(bytes)) {
        buttons = next;
        return true;
      }
      if (!submit(bytes)) {
        return release;
      }
      buttons = next;
      return true;
    }

    /** @brief Send whole detents, leaving unsent ticks for Quartz after a failure. */
    int wheel(int ticks, bool horizontal) {
      while (relative && ticks) {
        const auto step = std::clamp(ticks, -127, 127);
        if (!submit(report(buttons, 0, 0, horizontal ? 0 : step, horizontal ? step : 0))) {
          break;
        }
        ticks -= step;
      }
      return ticks;
    }

  private:
    /** @brief On failure, try a neutral report and retire this device until reconnect. */
    bool submit(const report_t &bytes) {
      if (send(bytes)) {
        return true;
      }
      const auto held = buttons;
      const bool neutral = !held || send(report(0, 0, 0)) || send(report(0, 0, 0));
      buttons = 0;
      relative = false;
      send = {};
      if (!neutral && release_button) {
        for (unsigned i = 0; i < std::size(masks); ++i) {
          if (held & masks[i]) {
            release_button(i + 1);
          }
        }
      }
      return false;
    }

    static constexpr std::uint8_t masks[] {1, 4, 2, 8, 16};  ///< Moonlight button order.
    std::function<void(unsigned)> release_button;  ///< Emergency Quartz button-up.
    sender_t send;  ///< Empty when disabled or failed.
    std::uint8_t buttons = 0;  ///< Currently held HID buttons.
    bool relative = false;  ///< Set by the first accepted relative movement.
  };
}  // namespace platf::macos::native_mouse
