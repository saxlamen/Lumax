/**
 * @file src/touchpad_wire.h
 * @brief Touchpad contact and touchpad hardware frame input extensions.
 *
 * A client with a physical trackpad reports gestures that a mouse cannot express:
 * several contacts at once, pressure, and rotation. The frame packet carries them
 * together so the host can present one real touchpad instead of a scroll wheel.
 */
#pragma once

// standard includes
#include <bit>
#include <cstddef>
#include <cstdint>

// lib includes
#include <moonlight-common-c/src/Input.h>

namespace input::touchpad_wire {
  constexpr std::uint32_t magic = 0x55000009;  ///< Single touchpad contact, negotiated by macTrackpadSimulation:1.
  constexpr std::uint32_t frame_magic = 0x5500000A;  ///< Touchpad hardware frame, negotiated by macTrackpadRotate:1.
  constexpr std::size_t max_contacts = 5;  ///< Contacts one frame carries.
  constexpr std::uint16_t rotation_unknown = 0xffff;  ///< Missing rotation.
  constexpr std::uint16_t coordinate_max = 0xffff;  ///< Coordinates are normalized 16-bit values.

  static_assert(magic != SS_PEN_MAGIC && magic != SS_TOUCH_MAGIC && magic != SS_HSCROLL_MAGIC);
  static_assert(frame_magic != magic);

#pragma pack(push, 1)

  /**
   * @brief A single touchpad contact.
   */
  struct packet_t {
    NV_INPUT_HEADER header;  ///< Standard input header.
    std::uint8_t event_type;  ///< Moonlight event type for the contact.
    std::uint8_t button_state;  ///< Trackpad button mask.
    std::uint16_t rotation;  ///< Degrees, or rotation_unknown.
    std::uint32_t pointer_id;  ///< Client-provided pointer identifier.
    std::uint16_t device_width_mm;  ///< Physical width of the client's touchpad.
    std::uint16_t device_height_mm;  ///< Physical height of the client's touchpad.
    netfloat x;  ///< Horizontal coordinate as a normalized float.
    netfloat y;  ///< Vertical coordinate as a normalized float.
    netfloat pressure;  ///< Contact pressure as a normalized float.
    netfloat contact_area_major;  ///< Major axis of the reported contact area.
    netfloat contact_area_minor;  ///< Minor axis of the reported contact area.
  };

  /**
   * @brief One contact inside a hardware frame.
   */
  struct contact_t {
    std::uint8_t event_type;  ///< Moonlight event type for this contact.
    std::uint8_t reserved;  ///< Alignment and reserved bytes.
    std::uint16_t pressure;  ///< Contact pressure as a normalized 16-bit value.
    std::uint32_t pointer_id;  ///< Client-provided pointer identifier.
    std::uint16_t x;  ///< Horizontal coordinate as a normalized 16-bit value.
    std::uint16_t y;  ///< Vertical coordinate as a normalized 16-bit value.
  };

  /**
   * @brief A hardware frame carrying every contact at once.
   */
  struct frame_packet_t {
    NV_INPUT_HEADER header;  ///< Standard input header.
    std::uint8_t contact_count;  ///< Contacts present in this frame.
    std::uint8_t button_state;  ///< Trackpad button mask.
    std::uint16_t rotation;  ///< Degrees, or rotation_unknown.
    std::uint16_t device_width_mm;  ///< Physical width of the client's touchpad.
    std::uint16_t device_height_mm;  ///< Physical height of the client's touchpad.
    contact_t contacts[max_contacts];  ///< Per-contact state.
  };

#pragma pack(pop)
  static_assert(sizeof(NV_INPUT_HEADER) == 8);
  static_assert(sizeof(contact_t) == 12);
  static_assert(sizeof(frame_packet_t) == 8 + 8 + max_contacts * sizeof(contact_t));
  static_assert(sizeof(packet_t) == 8 + 1 + 1 + 2 + 4 + 2 + 2 + 5 * sizeof(netfloat));

  /**
   * @brief Normalize a 16-bit wire coordinate.
   * @param value Coordinate as received on the wire.
   * @return Value in [0.0, 1.0].
   */
  constexpr float normalize_coordinate(std::uint16_t value) {
    return static_cast<float>(value) / static_cast<float>(coordinate_max);
  }

  /**
   * @brief Normalize a 16-bit wire pressure reading.
   * @param value Pressure as received on the wire.
   * @return Value in [0.0, 1.0].
   */
  constexpr float normalize_pressure(std::uint16_t value) {
    return static_cast<float>(value) / static_cast<float>(coordinate_max);
  }

  /**
   * @brief Require the exact frame layout, including its big-endian header size.
   * @param available Bytes received.
   * @param network_size Header size in network byte order.
   * @return Whether both lengths describe the frame.
   */
  constexpr bool valid_frame_size(std::size_t available, std::uint32_t network_size) {
    if constexpr (std::endian::native == std::endian::little) {
      network_size = std::byteswap(network_size);
    }
    return available == sizeof(frame_packet_t) && network_size == sizeof(frame_packet_t) - sizeof(std::uint32_t);
  }
}  // namespace input::touchpad_wire
