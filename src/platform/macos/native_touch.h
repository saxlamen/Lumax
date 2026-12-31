/**
 * @file
 * @brief Per-stream native touchscreen state on macOS.
 */
#pragma once

#include "native_touch_report.h"

#include <array>
#include <CoreFoundation/CoreFoundation.h>
#include <cstdint>
#include <optional>

namespace platf::macos {
  /** @brief Tracks client contact IDs and produces full HID snapshots. */
  class touch_contacts_t {
  public:
    /**
     * @brief Applies one contact update.
     * @param type Moonlight touch event type.
     * @param id Client contact ID.
     * @param position Normalized position, when available.
     * @return Report to send, or no report for an ignored event.
     */
    std::optional<mac_touch::report_t> update(uint8_t type, uint32_t id, std::optional<std::array<float, 2>> position);

    /** @brief Returns whether any contacts are still down. */
    bool active() const;

  private:
    /** @brief Client ID and current wire state of a slot. */
    struct slot_t {
      uint32_t client_id;  ///< ID from the client packet.
      mac_touch::contact_t contact;  ///< Latest HID contact.
    };

    std::array<slot_t, mac_touch::max_contacts> slots {};  ///< Active contacts by HID slot.
  };

  /** @brief Owns the virtual touchscreen and contact state for one streaming session. */
  class native_touch_t {
  public:
    native_touch_t() = default;
    ~native_touch_t();
    native_touch_t(const native_touch_t &) = delete;
    native_touch_t &operator=(const native_touch_t &) = delete;

    /** @brief Returns whether this session currently owns a virtual touchscreen. */
    bool connected() const;

    /**
     * @brief Starts a virtual touchscreen on the specified display.
     * @param display Core Graphics display ID.
     * @return True if the device and driver are ready.
     */
    bool connect(uint32_t display);

    /**
     * @brief Scale normalized digitizer coordinates when the active display mode differs from the stream size.
     *
     * On macOS 27.x, `IOHIDUserDevice` (`DigitizerCollectionDispatch`) maps `[0, 1]` against the
     * stream/initial virtual display size instead of a restored scaled mode (e.g. `2560x1920` vs `2752x2064`).
     *
     * @param position Normalized `[0, 1]` position from `prepare_absolute_pointer_data()`.
     * @param active_pixel_w Current display mode width in physical pixels.
     * @param active_pixel_h Current display mode height in physical pixels.
     * @param stream_w Requested/configured stream width in pixels.
     * @param stream_h Requested/configured stream height in pixels.
     * @return Compensated `[0, 1]` position clamped to valid digitizer bounds.
     */
    static std::array<float, 2> compensate_position_for_display_scale(
      std::array<float, 2> position,
      int active_pixel_w,
      int active_pixel_h,
      int stream_w,
      int stream_h
    );

    /**
     * @brief Sends one client contact update.
     * @param display Display ID for this packet, or zero when unavailable.
     * @param type Moonlight touch event type.
     * @param id Client contact ID.
     * @param position Normalized display position.
     * @param stream_w Optional configured stream width in pixels for scale compensation.
     * @param stream_h Optional configured stream height in pixels for scale compensation.
     */
    void update(
      uint32_t display,
      uint8_t type,
      uint32_t id,
      std::optional<std::array<float, 2>> position,
      int stream_w = 0,
      int stream_h = 0
    );

    /** @brief Releases every contact and destroys the virtual touchscreen. */
    void reset();

  private:
    void disconnect();  ///< Releases the virtual touchscreen.
    bool send(const mac_touch::report_t &report);  ///< Writes a complete HID report.
    unsigned traced_downs_ = 0;  ///< Diagnostic contact limit per session.
    touch_contacts_t contacts_;  ///< Contact state associated with the device.
    uint32_t display_ = 0;  ///< Display currently bound to the device.
    CFTypeRef device_ = nullptr;  ///< Owned virtual HID device.
  };
}  // namespace platf::macos
