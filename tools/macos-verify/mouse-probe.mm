/**
 * @file tools/macos-verify/mouse-probe.mm
 * @brief Exercise relative HID motion with and without foreground pointer capture.
 */
#include "src/platform/macos/native_mouse.h"

#import <AppKit/AppKit.h>
#import <IOKit/hid/IOHIDManager.h>
#import <IOKit/hidsystem/IOHIDUserDevice.h>
#import <mach/mach_time.h>

using namespace platf::macos::native_mouse;

/** @brief Pump local events for a bounded interval and sum horizontal motion. */
static double collect(double seconds) {
  NSDate *end = [NSDate dateWithTimeIntervalSinceNow:seconds];
  double dx = 0;
  while (end.timeIntervalSinceNow > 0) {
    NSEvent *event = [NSApp nextEventMatchingMask:NSEventMaskAny untilDate:end inMode:NSDefaultRunLoopMode dequeue:YES];
    if (!event) {
      break;
    }
    if (event.type == NSEventTypeMouseMoved) {
      dx += event.deltaX;
    }
    [NSApp sendEvent:event];
  }
  return dx;
}

/** @brief Check event delivery separately from WindowServer cursor motion. */
static bool exercise(session_t &mouse, bool locked) {
  bool ok = true;
  for (int delta : {8, -8}) {
    if (!NSApp.active || !NSApp.keyWindow) {
      return false;
    }
    auto before = NSEvent.mouseLocation;
    bool delivered = mouse.move(delta, 0, false);
    double dx = collect(0.15);
    auto after = NSEvent.mouseLocation;
    printf("locked=%d sent=%d delivered=%d event_dx=%g cursor_dx=%g cursor_dy=%g\n", locked, delta, delivered, dx, after.x - before.x, after.y - before.y);
    ok &= delivered && dx * delta > 0 && (locked ? NSEqualPoints(before, after) : (after.x - before.x) * delta > 0);
  }
  return ok;
}

/** @brief Verify the descriptor as parsed by macOS without opening any physical device. */
static bool registered_mouse() {
  auto manager = IOHIDManagerCreate(kCFAllocatorDefault, 0);
  if (!manager) {
    return false;
  }
  NSDictionary *match = @{@"Product": @"Lumax Relative Mouse",
                          @"VendorID": @0x1209,
                          @"ProductID": @0x4c54};
  IOHIDManagerSetDeviceMatching(manager, (__bridge CFDictionaryRef) match);
  NSSet *devices = CFBridgingRelease(IOHIDManagerCopyDevices(manager));
  bool ready = false;
  for (id entry in devices) {
    auto mouse = (__bridge IOHIDDeviceRef) entry;
    if (!IOHIDDeviceConformsTo(mouse, kHIDPage_GenericDesktop, kHIDUsage_GD_Mouse)) {
      continue;
    }
    NSArray *elements = CFBridgingRelease(IOHIDDeviceCopyMatchingElements(mouse, nullptr, 0));
    bool x = false;
    bool y = false;
    for (id item in elements) {
      auto element = (__bridge IOHIDElementRef) item;
      if (IOHIDElementGetUsagePage(element) == kHIDPage_GenericDesktop && IOHIDElementIsRelative(element) && IOHIDElementGetReportSize(element) == 16) {
        x |= IOHIDElementGetUsage(element) == kHIDUsage_GD_X;
        y |= IOHIDElementGetUsage(element) == kHIDUsage_GD_Y;
      }
    }
    ready |= x && y;
  }
  CFRelease(manager);
  return ready;
}

/** @brief Run only in a foreground GUI session with the virtual HID entitlement. */
int main(int argc, const char **argv) {
  @autoreleasepool {
    [NSApplication sharedApplication];
    [NSApp setActivationPolicy:NSApplicationActivationPolicyRegular];

    auto device = create([](int status) {
      fprintf(stderr, "Mouse error %x\n", status);
    });
    if (!device) {
      fprintf(stderr, "Virtual mouse creation failed\n");
      return 2;
    }
    bool ready = false;
    for (int attempt = 0; attempt < 20 && !ready; ++attempt) {
      [NSThread sleepForTimeInterval:0.05];
      ready = registered_mouse();
    }
    printf("mouse_relative_xy16=%d\n", ready);
    if (!ready || argc > 1) {
      return ready && strcmp(argv[1], "--inspect") == 0 ? 0 : 2;
    }
    NSRunningApplication *previous = NSWorkspace.sharedWorkspace.frontmostApplication;
    auto p = NSEvent.mouseLocation;
    NSWindow *window = [[NSWindow alloc] initWithContentRect:NSMakeRect(p.x - 120, p.y - 60, 240, 120) styleMask:NSWindowStyleMaskTitled backing:NSBackingStoreBuffered defer:NO];
    window.title = @"Lumax HID mouse test";
    window.acceptsMouseMovedEvents = YES;
    __block int status = 1;
    dispatch_async(dispatch_get_main_queue(), ^{
      [window makeKeyAndOrderFront:nil];
      [NSApp activate];
      collect(0.6);
      printf("active=%d key=%d\n", NSApp.active, window.keyWindow);
      session_t mouse;
      mouse.reset(device);
      // Log the first pair separately because AppKit may include pre-activation movement.
      printf("initial_pair=%d\n", exercise(mouse, false));
      bool free_motion = exercise(mouse, false);
      bool captured = false;
      if (NSApp.active && window.keyWindow && CGAssociateMouseAndMouseCursorPosition(false) == kCGErrorSuccess) {
        @try {
          captured = exercise(mouse, true);
        } @finally {
          if (CGAssociateMouseAndMouseCursorPosition(true) != kCGErrorSuccess) {
            captured = false;
          }
        }
      }
      [window orderOut:nil];
      if (NSApp.active) {
        [previous activateWithOptions:0];
      }
      printf("free=%d captured=%d\n", free_motion, captured);
      status = free_motion && captured ? 0 : 1;
      [NSApp stop:nil];
      [NSApp postEvent:[NSEvent otherEventWithType:NSEventTypeApplicationDefined location:NSZeroPoint modifierFlags:0 timestamp:0 windowNumber:0 context:nil subtype:0 data1:0 data2:0] atStart:YES];
    });
    [NSApp run];
    return status;
  }
}
