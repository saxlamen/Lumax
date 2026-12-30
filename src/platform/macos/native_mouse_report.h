/**
 * @file src/platform/macos/native_mouse_report.h
 * @brief Relative mouse report shared by the macOS HID probe and its tests.
 */
#pragma once

#include <array>
#include <cstdint>

namespace platf::macos::native_mouse {
  /** @brief Five buttons, three padding bits, signed relative X/Y, wheel and AC Pan. */
  inline constexpr std::uint8_t descriptor[] {
    0x05,
    0x01,
    0x09,
    0x02,
    0xa1,
    0x01,  // Generic Desktop Mouse
    0x09,
    0x01,
    0xa1,
    0x00,  // Pointer
    0x05,
    0x09,
    0x19,
    0x01,
    0x29,
    0x05,
    0x15,
    0x00,
    0x25,
    0x01,
    0x75,
    0x01,
    0x95,
    0x05,
    0x81,
    0x02,
    0x75,
    0x03,
    0x95,
    0x01,
    0x81,
    0x03,
    0x05,
    0x01,
    0x09,
    0x30,
    0x09,
    0x31,
    0x16,
    0x00,
    0x80,
    0x26,
    0xff,
    0x7f,
    0x75,
    0x10,
    0x95,
    0x02,
    0x81,
    0x06,
    0x09,
    0x38,
    0x15,
    0x80,
    0x25,
    0x7f,
    0x75,
    0x08,
    0x95,
    0x01,
    0x81,
    0x06,
    0x05,
    0x0c,
    0x0a,
    0x38,
    0x02,
    0x81,
    0x06,
    0xc0,
    0xc0
  };

  /** @brief Encode the current button state and signed little-endian motion without a report ID. */
  constexpr std::array<std::uint8_t, 7> report(std::uint8_t buttons, std::int16_t x, std::int16_t y, std::int8_t wheel = 0, std::int8_t pan = 0) {
    using byte = std::uint8_t;
    return {byte(buttons & 31), byte(x), byte(x >> 8), byte(y), byte(y >> 8), byte(wheel), byte(pan)};
  }
}  // namespace platf::macos::native_mouse
