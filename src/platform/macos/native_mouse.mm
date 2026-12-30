/**
 * @file src/platform/macos/native_mouse.mm
 * @brief Native relative HID mouse transport for signed macOS builds.
 */
#include "native_mouse.h"

#include <chrono>
#import <Foundation/Foundation.h>
#import <IOKit/hidsystem/IOHIDUserDevice.h>
#import <mach/mach_time.h>
#include <memory>
#include <thread>

namespace platf::macos::native_mouse {
  sender_t create(void (*on_failure)(int)) {
    @autoreleasepool {
      NSDictionary *properties = @{
        @"Product": @"Lumax Relative Mouse",
        @"Transport": @"Virtual",
        @"VendorID": @0x1209,
        @"ProductID": @0x4c54,
        @"ReportDescriptor": [NSData dataWithBytes:descriptor length:sizeof(descriptor)]
      };
      auto device = IOHIDUserDeviceCreateWithProperties(kCFAllocatorDefault, (__bridge CFDictionaryRef) properties, 0);
      if (!device) {
        on_failure(kIOReturnNoDevice);
        return {};
      }

      return [on_failure, first = true, owner = std::shared_ptr<std::remove_pointer_t<IOHIDUserDeviceRef>>(device, CFRelease)](const report_t &bytes) mutable {
        const auto status = post_report(first, [&]() {
          return IOHIDUserDeviceHandleReportWithTimeStamp(owner.get(), mach_absolute_time(), bytes.data(), bytes.size());
        },
                                        []() {
                                          std::this_thread::sleep_for(std::chrono::milliseconds(5));
                                        });
        if (status != kIOReturnSuccess) {
          on_failure(status);
        }
        return status == kIOReturnSuccess;
      };
    }
  }
}  // namespace platf::macos::native_mouse
