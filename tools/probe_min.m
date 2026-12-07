/**
 * @file probe_min.m
 * @brief Minimal IOHIDUserDevice creation probe, no Sunshine sources pulled in.
 *
 * @details Answers one question about a build: can this binary create a virtual HID gamepad at all?
 *          Compile it with
 *          `clang -fobjc-arc -framework Foundation -framework IOKit -o /tmp/probe_min tools/probe_min.m`
 *          and run it. `create -> OK` means the process holds
 *          com.apple.developer.hid.virtual.device; `create -> NULL` means it does not, which is also
 *          why the native HID path in hid_gamepad.m falls back to keyboard and mouse emulation when a
 *          test binary runs without that entitlement. Reaching for this is faster than starting the
 *          host, pairing a client and streaming just to find out why no gamepad appears.
 */
#import <Foundation/Foundation.h>
#import <IOKit/hid/IOHIDKeys.h>
#import <IOKit/hidsystem/IOHIDUserDevice.h>
#import <mach/mach_time.h>
#include <stdio.h>

static const uint8_t kDesc[] = {
  0x05,
  0x01,
  0x09,
  0x04,
  0xA1,
  0x01,
  0x85,
  0x01,
  0x05,
  0x09,
  0x19,
  0x01,
  0x29,
  0x03,
  0x15,
  0x00,
  0x25,
  0x01,
  0x95,
  0x03,
  0x75,
  0x01,
  0x81,
  0x02,
  0x95,
  0x01,
  0x75,
  0x05,
  0x81,
  0x01,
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
  0xFF,
  0x7F,
  0x75,
  0x10,
  0x95,
  0x02,
  0x81,
  0x02,
  0xC0
};

int main(void) {
  @autoreleasepool {
    NSMutableDictionary *p = [NSMutableDictionary dictionary];
    p[@kIOHIDReportDescriptorKey] = [NSData dataWithBytes:kDesc length:sizeof(kDesc)];
    p[@kIOHIDVendorIDKey] = @(0x1209);
    p[@kIOHIDProductIDKey] = @(0x5853);
    p[@kIOHIDProductKey] = @"Probe Pad";

    IOHIDUserDeviceRef d = IOHIDUserDeviceCreateWithProperties(kCFAllocatorDefault, (__bridge CFDictionaryRef) p, 0);
    printf("create -> %s\n", d ? "OK" : "NULL");
    fflush(stdout);
    if (d) {
      CFRelease(d);
    }
  }
  return 0;
}
