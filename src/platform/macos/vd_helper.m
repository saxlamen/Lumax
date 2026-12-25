/**
 * @file src/platform/macos/vd_helper.m
 * @brief Helper process to create and hold a CGVirtualDisplay.
 *
 * Spawned by Sunshine to create virtual displays in a clean process context.
 * Usage:
 *   Legacy mode: vd_helper <width> <height> <fps>
 *   Daemon mode: vd_helper --daemon --socket <sock_path> [--app <app_path>]
 *
 * CGVirtualDisplay creates the display object, then we:
 *   1. SLSConfigureDisplayEnabled activates it in WindowServer's display list
 *   2. CGConfigureDisplayMirrorOfDisplay(kCGNullDirectDisplay) forces extend mode
 *      (macOS may auto-mirror new displays, hiding them from CGGetActiveDisplayList)
 * Compiled with ARC (-fobjc-arc).
 */
#include "vd_mode_policy.h"

#import <AppKit/AppKit.h>
#import <CoreGraphics/CoreGraphics.h>
#include <errno.h>
#include <fcntl.h>
#import <Foundation/Foundation.h>
#include <signal.h>
#include <spawn.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

#ifndef LUMAX_HELPER_VERSION
  #define LUMAX_HELPER_VERSION "dev"
#endif

extern char **environ;

// Private CGVirtualDisplay API interface declarations (macOS 14+)
@interface CGVirtualDisplayMode: NSObject
- (instancetype)initWithWidth:(unsigned int)width height:(unsigned int)height refreshRate:(double)refreshRate;
- (instancetype)initWithWidth:(unsigned int)width
                       height:(unsigned int)height
                  refreshRate:(double)refreshRate
             transferFunction:(unsigned int)transferFunction;
@end

@interface CGVirtualDisplaySettings: NSObject
@property (nonatomic) unsigned int hiDPI;
@property (retain, nonatomic) NSArray *modes;
@end

@interface CGVirtualDisplayDescriptor: NSObject
@property (retain, nonatomic) NSString *name;
@property (nonatomic) unsigned int vendorID;
@property (nonatomic) unsigned int productID;
@property (nonatomic) unsigned int serialNum;
@property (nonatomic) unsigned int maxPixelsWide;
@property (nonatomic) unsigned int maxPixelsHigh;
@property (nonatomic) CGSize sizeInMillimeters;
@property (nonatomic) CGPoint whitePoint;
@property (nonatomic) CGPoint redPrimary;
@property (nonatomic) CGPoint greenPrimary;
@property (nonatomic) CGPoint bluePrimary;
@property (retain, nonatomic) dispatch_queue_t queue;
@property (copy, nonatomic) void (^terminationHandler)(id, id);
- (void)setDispatchQueue:(dispatch_queue_t)queue;
@end

@interface CGVirtualDisplay: NSObject
@property (readonly, nonatomic) unsigned int displayID;
- (instancetype)initWithDescriptor:(CGVirtualDisplayDescriptor *)descriptor;
- (BOOL)applySettings:(CGVirtualDisplaySettings *)settings;
@end

// SkyLight private C functions for display configuration (linked directly)
extern CGError SLSBeginDisplayConfiguration(CGDisplayConfigRef *);
extern CGError SLSConfigureDisplayEnabled(CGDisplayConfigRef, CGDirectDisplayID, bool);
extern CGError SLSConfigureDisplayOrigin(CGDisplayConfigRef, CGDirectDisplayID, int32_t, int32_t);
extern CGError SLSCompleteDisplayConfiguration(CGDisplayConfigRef, CGConfigureOption, uint32_t);

// Static storage to keep objects alive (ARC retains static references)
static CGVirtualDisplay *keepAlive = nil;
static CGVirtualDisplayDescriptor *keepDesc = nil;
static uint32_t activeDisplayID = 0;
static int activeWidth = 0;
static int activeHeight = 0;
static int activeFps = 0;
static int activeScale = 1;
static CGDirectDisplayID originalMainID = 0;

static NSString *daemonStateDir(void);

static NSString *gSocketPath = nil;
static NSString *gAppPath = nil;
static dispatch_source_t gListenSource = nil;
static dispatch_source_t gAppVnodeSource = nil;
static NSMutableArray<dispatch_source_t> *gClientSources = nil;
static NSMutableArray<dispatch_source_t> *gSignalSources = nil;
static BOOL gAppWatchPending = NO;

static volatile sig_atomic_t shouldExit = 0;
static volatile sig_atomic_t pendingMainAction = 0;  ///< 1 = make virtual main, 2 = restore original main

/**
 * @brief Handle termination signals in legacy mode.
 *
 * @param sig Signal number received.
 */
static void handle_signal(int sig) {
  (void) sig;
  shouldExit = 1;
  dispatch_async(dispatch_get_main_queue(), ^{
    CFRunLoopStop(CFRunLoopGetMain());
  });
}

/**
 * @brief Handle SIGUSR1/SIGUSR2 main-display switching signals in legacy mode.
 *
 * @param sig Signal number received (SIGUSR1 or SIGUSR2).
 */
static void handle_main_signal(int sig) {
  pendingMainAction = (sig == SIGUSR1) ? 1 : 2;
  dispatch_async(dispatch_get_main_queue(), ^{
    CFRunLoopStop(CFRunLoopGetMain());
  });
}

static BOOL checkDisplayInList(uint32_t targetID, uint32_t *outCount) {
  CGDirectDisplayID activeDisplays[32];
  uint32_t displayCount = 0;
  if (CGGetActiveDisplayList(32, activeDisplays, &displayCount) == kCGErrorSuccess) {
    if (outCount) {
      *outCount = displayCount;
    }
    for (uint32_t i = 0; i < displayCount; i++) {
      if (activeDisplays[i] == targetID) {
        return YES;
      }
    }
  }
  return NO;
}

/**
 * @brief Return a display's current width in CoreGraphics logical points.
 *
 * CoreGraphics display origins operate in logical points rather than backing-store pixels.
 * Falls back to @p fallbackWidth when display bounds are not yet available.
 *
 * @param displayID CoreGraphics display ID to query.
 * @param fallbackWidth Fallback logical width in points when CoreGraphics reports zero.
 * @return Display width in logical points.
 */
static int32_t logicalDisplayWidth(CGDirectDisplayID displayID, int fallbackWidth) {
  const CGRect bounds = CGDisplayBounds(displayID);
  if (bounds.size.width > 0.0) {
    return (int32_t) bounds.size.width;
  }
  const size_t pixelsWide = CGDisplayPixelsWide(displayID);
  if (pixelsWide > 0) {
    return (int32_t) pixelsWide;
  }
  return (int32_t) fallbackWidth;
}

/**
 * @brief Position the virtual display at origin (0, 0) so macOS makes it the main display.
 *
 * @param virtualID CoreGraphics display ID of the virtual display.
 * @param fallbackLogicalWidth Fallback width in logical points used if bounds are unavailable.
 */
static void makeVirtualDisplayMain(CGDirectDisplayID virtualID, int fallbackLogicalWidth) {
  CGDirectDisplayID prevMain = CGMainDisplayID();
  if (prevMain == virtualID) {
    return;
  }
  CGDisplayConfigRef config = NULL;
  CGError err = CGBeginDisplayConfiguration(&config);
  if (err != kCGErrorSuccess || !config) {
    fprintf(stderr, "[vd_helper] CGBeginDisplayConfiguration for main switch failed: %d\n", err);
    return;
  }
  const int32_t offsetX = logicalDisplayWidth(virtualID, fallbackLogicalWidth);
  CGConfigureDisplayOrigin(config, virtualID, 0, 0);
  if (prevMain != 0 && prevMain != virtualID) {
    CGConfigureDisplayOrigin(config, prevMain, offsetX, 0);
  }
  err = CGCompleteDisplayConfiguration(config, kCGConfigureForSession);
  fprintf(stderr, "[vd_helper] Set virtual display %u as main (prev=%u, offsetX=%d): %d\n", virtualID, prevMain, offsetX, err);
}

/**
 * @brief Restore the original display to origin (0, 0) when streaming pauses.
 *
 * @param virtualID CoreGraphics display ID of the virtual display.
 * @param originalMainID CoreGraphics display ID of the original main display.
 */
static void restoreOriginalMain(CGDirectDisplayID virtualID, CGDirectDisplayID originalMainID) {
  if (originalMainID == 0 || originalMainID == virtualID || !CGDisplayIsOnline(originalMainID)) {
    return;
  }
  if (CGMainDisplayID() == originalMainID) {
    return;
  }
  CGDisplayConfigRef config = NULL;
  CGError err = CGBeginDisplayConfiguration(&config);
  if (err != kCGErrorSuccess || !config) {
    fprintf(stderr, "[vd_helper] CGBeginDisplayConfiguration for restore failed: %d\n", err);
    return;
  }
  const int32_t origWidth = logicalDisplayWidth(originalMainID, 0);
  CGConfigureDisplayOrigin(config, originalMainID, 0, 0);
  CGConfigureDisplayOrigin(config, virtualID, origWidth, 0);
  err = CGCompleteDisplayConfiguration(config, kCGConfigureForSession);
  fprintf(stderr, "[vd_helper] Restored original main display %u: %d\n", originalMainID, err);
}

/**
 * @brief Force the virtual display into extend mode and position it as the main display at (0, 0).
 *
 * @param virtualID CoreGraphics display ID of the virtual display.
 * @param fallbackLogicalWidth Fallback width in logical points used if bounds are unavailable.
 */
static void forceExtendMode(CGDirectDisplayID virtualID, int fallbackLogicalWidth) {
  CGDirectDisplayID mainDisplay = CGMainDisplayID();

  // Check if main display is now mirroring our virtual display
  CGDirectDisplayID mainMirrorTarget = CGDisplayMirrorsDisplay(mainDisplay);
  if (mainMirrorTarget == virtualID) {
    fprintf(stderr, "[vd_helper] Main display is mirroring us (%u), un-mirroring main\n", virtualID);
    CGDisplayConfigRef config = NULL;
    CGBeginDisplayConfiguration(&config);
    if (config) {
      CGConfigureDisplayMirrorOfDisplay(config, mainMirrorTarget, kCGNullDirectDisplay);
      CGCompleteDisplayConfiguration(config, kCGConfigureForSession);
    }
  }

  // Check if our display is in a mirror set
  if (CGDisplayIsInMirrorSet(virtualID)) {
    fprintf(stderr, "[vd_helper] Display %u is in mirror set, un-mirroring\n", virtualID);
    CGDisplayConfigRef config = NULL;
    CGBeginDisplayConfiguration(&config);
    if (config) {
      CGConfigureDisplayMirrorOfDisplay(config, virtualID, kCGNullDirectDisplay);
      CGCompleteDisplayConfiguration(config, kCGConfigureForSession);
    }
  }

  // Also check if virtual display is mirroring main
  CGDirectDisplayID virtualMirrorTarget = CGDisplayMirrorsDisplay(virtualID);
  if (virtualMirrorTarget != 0) {
    fprintf(stderr, "[vd_helper] Display %u mirrors %u, un-mirroring\n", virtualID, virtualMirrorTarget);
    CGDisplayConfigRef config = NULL;
    CGBeginDisplayConfiguration(&config);
    if (config) {
      CGConfigureDisplayMirrorOfDisplay(config, virtualID, kCGNullDirectDisplay);
      CGCompleteDisplayConfiguration(config, kCGConfigureForSession);
    }
  }

  // Make the virtual display the main display at (0, 0) and shift previous main to the right.
  {
    CGDisplayConfigRef config = NULL;
    CGBeginDisplayConfiguration(&config);
    if (config) {
      const int32_t offsetX = logicalDisplayWidth(virtualID, fallbackLogicalWidth);
      CGConfigureDisplayOrigin(config, virtualID, 0, 0);
      if (mainDisplay != 0 && mainDisplay != virtualID) {
        CGConfigureDisplayOrigin(config, mainDisplay, offsetX, 0);
      }
      CGCompleteDisplayConfiguration(config, kCGConfigureForSession);
    }
  }
}

/**
 * @brief Create a CGVirtualDisplayMode, optionally requesting HDR/EDR transfer function.
 *
 * @param width Pixel width of the display mode.
 * @param height Pixel height of the display mode.
 * @param fps Refresh rate in Hz.
 * @param tryHDR Whether to request the HDR/EDR transfer function (transferFunction = 1).
 * @return A configured CGVirtualDisplayMode instance, or nil on failure.
 */
static CGVirtualDisplayMode *createDisplayMode(unsigned int width, unsigned int height, double fps, BOOL tryHDR) {
  CGVirtualDisplayMode *mode = nil;
  if (tryHDR) {
    mode = [[CGVirtualDisplayMode alloc] initWithWidth:width height:height refreshRate:fps transferFunction:1];
  }
  if (!mode) {
    mode = [[CGVirtualDisplayMode alloc] initWithWidth:width height:height refreshRate:fps];
  }
  return mode;
}

/**
 * @brief Build the list of CGVirtualDisplayMode entries for the virtual display.
 *
 * Always includes the requested native mode and its half-resolution HiDPI pair.
 * For 4:3, 16:9, and 16:10 streams, also registers mainstream logical resolutions and their
 * 2x backing stores so macOS System Settings offers crisp intermediate HiDPI scaling options.
 *
 * @param width Requested pixel width.
 * @param height Requested pixel height.
 * @param fps Refresh rate in Hz.
 * @param tryHDR Whether to request the HDR/EDR transfer function.
 * @param outMaxWidth Optional output receiving the largest registered pixel width.
 * @param outMaxHeight Optional output receiving the largest registered pixel height.
 * @return Non-empty array of CGVirtualDisplayMode objects, or nil if native mode failed.
 */
static NSArray<CGVirtualDisplayMode *> *buildDisplayModes(
  int width,
  int height,
  double fps,
  BOOL tryHDR,
  unsigned int *outMaxWidth,
  unsigned int *outMaxHeight
) {
  vd_mode_size_t rawModes[VD_MAX_COLLECTED_MODES];
  int maxW = width;
  int maxH = height;
  const size_t rawCount = vd_collect_display_modes(width, height, rawModes, VD_MAX_COLLECTED_MODES, &maxW, &maxH);
  if (rawCount == 0) {
    return nil;
  }

  NSMutableArray<CGVirtualDisplayMode *> *modes = [NSMutableArray arrayWithCapacity:rawCount];
  for (size_t i = 0; i < rawCount; i++) {
    CGVirtualDisplayMode *m = createDisplayMode((unsigned int) rawModes[i].width, (unsigned int) rawModes[i].height, fps, tryHDR);
    if (m) {
      [modes addObject:m];
    } else if (i == 0) {
      return nil;
    }
  }

  if (outMaxWidth) {
    *outMaxWidth = (unsigned int) maxW;
  }
  if (outMaxHeight) {
    *outMaxHeight = (unsigned int) maxH;
  }
  return modes;
}

/**
 * @brief Restore original main display (if needed) and release the active CGVirtualDisplay.
 */
static void destroyActiveDisplay(void) {
  if (activeDisplayID != 0) {
    restoreOriginalMain(activeDisplayID, originalMainID);
    fprintf(stderr, "[vd_helper] Releasing display %u\n", activeDisplayID);
  }
  keepAlive = nil;
  keepDesc = nil;
  activeDisplayID = 0;
  activeWidth = 0;
  activeHeight = 0;
  activeFps = 0;
  activeScale = 1;
  originalMainID = 0;
}

/**
 * @brief Resolve the path to `vd_hidpi.txt`, preferring the daemon state directory when active.
 *
 * @return Full filesystem path to `vd_hidpi.txt`, or nil when neither daemon dir nor HOME is set.
 */
static NSString *hidpiStatePath(void) {
  NSString *dir = daemonStateDir();
  if (dir.length > 0) {
    return [dir stringByAppendingPathComponent:@"vd_hidpi.txt"];
  }
  const char *home = getenv("HOME");
  if (!home || !*home) {
    return nil;
  }
  return [NSString stringWithFormat:@"%s/Library/Application Support/Lumax/vd_hidpi.txt", home];
}

/**
 * @brief Check whether virtual displays run at 2x scale.
 *
 * Matches `config::video.virtual_display_hidpi` (default enabled) when no state file exists yet.
 *
 * @return YES unless `vd_hidpi.txt` explicitly records `0` or `false`.
 */
static BOOL isHiDPIEnabled(void) {
  NSString *path = hidpiStatePath();
  if (!path) {
    return YES;
  }
  NSString *content = [NSString stringWithContentsOfFile:path encoding:NSUTF8StringEncoding error:nil];
  if (!content) {
    return YES;
  }
  NSString *trimmed = [content stringByTrimmingCharactersInSet:[NSCharacterSet whitespaceAndNewlineCharacterSet]];
  if (trimmed.length == 0) {
    return YES;
  }
  return !([trimmed isEqualToString:@"0"] || [trimmed isEqualToString:@"false"]);
}

/**
 * @brief Switch the virtual display to its native physical resolution at the requested scale factor.
 *
 * @param displayID CoreGraphics display ID of the virtual display.
 * @param width Native physical width in pixels.
 * @param height Native physical height in pixels.
 * @param scale Target scale factor (1 for native, 2 for HiDPI).
 * @return YES if a matching CoreGraphics mode was found and applied successfully.
 */
static BOOL applyNativeScaleMode(CGDirectDisplayID displayID, int width, int height, int scale) {
  NSDictionary *opts = @{(NSString *) kCGDisplayShowDuplicateLowResolutionModes: @YES};
  CFArrayRef allModes = CGDisplayCopyAllDisplayModes(displayID, (CFDictionaryRef) opts);
  if (!allModes) {
    fprintf(stderr, "[vd_helper] CGDisplayCopyAllDisplayModes returned NULL for display %u\n", displayID);
    return NO;
  }

  CGDisplayModeRef nativeMode = NULL;
  CFIndex modeCount = CFArrayGetCount(allModes);
  for (CFIndex i = 0; i < modeCount; i++) {
    CGDisplayModeRef m = (CGDisplayModeRef) CFArrayGetValueAtIndex(allModes, i);
    size_t lw = CGDisplayModeGetWidth(m);
    size_t lh = CGDisplayModeGetHeight(m);
    size_t pw = CGDisplayModeGetPixelWidth(m);
    size_t ph = CGDisplayModeGetPixelHeight(m);
    if ((int) pw == width && (int) ph == height && (int) lw == width / scale && (int) lh == height / scale) {
      nativeMode = m;
      break;
    }
  }

  BOOL applied = NO;
  if (nativeMode) {
    CGError modeErr = CGDisplaySetDisplayMode(displayID, nativeMode, NULL);
    fprintf(stderr, "[vd_helper] Switched to native %dx%d (%dx scale): %d\n", width, height, scale, modeErr);
    applied = (modeErr == kCGErrorSuccess);
  } else {
    fprintf(stderr, "[vd_helper] Native %dx%d mode not found at %dx scale\n", width, height, scale);
  }
  CFRelease(allModes);
  return applied;
}

/**
 * @brief Create, configure, and activate a CGVirtualDisplay.
 *
 * Must be called on the main thread/queue. Updates global active display state on success.
 *
 * @param width Requested pixel width.
 * @param height Requested pixel height.
 * @param fps Requested refresh rate in Hz.
 * @param makeMain Whether to position the virtual display as the main display at (0, 0).
 * @param outError Optional output parameter receiving an error reason token on failure.
 * @return The newly created CoreGraphics display ID, or 0 on failure.
 */
static uint32_t createAndActivateDisplay(int width, int height, int fps, BOOL makeMain, NSString **outError) {
  if (!NSClassFromString(@"CGVirtualDisplay")) {
    fprintf(stderr, "[vd_helper] CGVirtualDisplay API not available\n");
    if (outError) {
      *outError = @"unavailable";
    }
    return 0;
  }

  CGDirectDisplayID savedOrigMain = CGMainDisplayID();

  CGVirtualDisplayDescriptor *desc = [[CGVirtualDisplayDescriptor alloc] init];
  desc.name = @"Sunshine Virtual Display";
  desc.vendorID = 0xF0F0;
  desc.productID = 0x5678;
  // Deterministic serial per resolution so macOS remembers scaling preferences across rebuilds.
  uint32_t serial = (((uint32_t) width & 0xFFFFu) << 16) | ((uint32_t) height & 0xFFFFu);
  desc.serialNum = serial != 0 ? serial : 1u;
  // Fixed 27" monitor physical size — do NOT scale linearly with resolution.
  // WindowServer rejects displays with unreasonably large physical dimensions.
  desc.sizeInMillimeters = CGSizeMake(597, 336);
  desc.whitePoint = CGPointMake(0.3127, 0.3290);
  BOOL supportsTransferFunction = [CGVirtualDisplayMode instancesRespondToSelector:
                                                          @selector(initWithWidth:height:refreshRate:transferFunction:)];
  if (supportsTransferFunction) {
    // BT.2020 primaries for HDR/EDR-capable virtual display
    desc.redPrimary = CGPointMake(0.708, 0.292);
    desc.greenPrimary = CGPointMake(0.170, 0.797);
    desc.bluePrimary = CGPointMake(0.131, 0.046);
  } else {
    desc.redPrimary = CGPointMake(0.64, 0.33);
    desc.greenPrimary = CGPointMake(0.30, 0.60);
    desc.bluePrimary = CGPointMake(0.15, 0.06);
  }
  [desc setDispatchQueue:dispatch_get_global_queue(DISPATCH_QUEUE_PRIORITY_HIGH, 0)];
  desc.terminationHandler = ^(id s, id d) {
    (void) s;
    (void) d;
    fprintf(stderr, "[vd_helper] Virtual display terminated by system\n");
    dispatch_async(dispatch_get_main_queue(), ^{
      keepAlive = nil;
      keepDesc = nil;
      activeDisplayID = 0;
      activeWidth = 0;
      activeHeight = 0;
      activeFps = 0;
      activeScale = 1;
      originalMainID = 0;
    });
  };

  unsigned int maxPixelsWide = (unsigned int) width;
  unsigned int maxPixelsHigh = (unsigned int) height;
  NSArray<CGVirtualDisplayMode *> *modes = buildDisplayModes(
    width,
    height,
    (double) fps,
    supportsTransferFunction,
    &maxPixelsWide,
    &maxPixelsHigh
  );
  if (!modes) {
    fprintf(stderr, "[vd_helper] Failed to create CGVirtualDisplayMode\n");
    if (outError) {
      *outError = @"mode_failed";
    }
    return 0;
  }

  desc.maxPixelsWide = maxPixelsWide;
  desc.maxPixelsHigh = maxPixelsHigh;

  CGVirtualDisplaySettings *settings = [[CGVirtualDisplaySettings alloc] init];
  settings.hiDPI = 1;
  settings.modes = modes;

  CGVirtualDisplay *display = [[CGVirtualDisplay alloc] initWithDescriptor:desc];
  if (!display) {
    fprintf(stderr, "[vd_helper] initWithDescriptor returned nil (trying background thread)\n");

    // Fallback: try on background thread
    __block CGVirtualDisplay *bgDisplay = nil;
    dispatch_semaphore_t sem = dispatch_semaphore_create(0);
    dispatch_async(dispatch_get_global_queue(0, 0), ^{
      bgDisplay = [[CGVirtualDisplay alloc] initWithDescriptor:desc];
      if (bgDisplay) {
        [bgDisplay applySettings:settings];
      }
      dispatch_semaphore_signal(sem);
    });
    dispatch_semaphore_wait(sem, dispatch_time(DISPATCH_TIME_NOW, 5LL * NSEC_PER_SEC));
    display = bgDisplay;
  } else {
    [display applySettings:settings];
  }

  if (!display || display.displayID == 0) {
    fprintf(stderr, "[vd_helper] Failed to create virtual display\n");
    if (outError) {
      *outError = @"create_failed";
    }
    return 0;
  }

  const int configuredScale = vd_target_scale(isHiDPIEnabled(), width, height);
  const int expectedLogicalWidth = width / configuredScale;

  keepAlive = display;
  keepDesc = desc;
  uint32_t resultID = display.displayID;
  activeDisplayID = resultID;
  activeWidth = width;
  activeHeight = height;
  activeFps = fps;
  activeScale = configuredScale;
  originalMainID = savedOrigMain;

  fprintf(stderr, "[vd_helper] Display %u created, activating...\n", resultID);

  // Step 1: Activate display via SkyLight SLSConfigureDisplayEnabled
  {
    CGDisplayConfigRef cgConfig = NULL;
    CGError err = SLSBeginDisplayConfiguration(&cgConfig);
    fprintf(stderr, "[vd_helper] SLSBeginDisplayConfiguration: %d\n", err);
    if (err == kCGErrorSuccess && cgConfig) {
      err = SLSConfigureDisplayEnabled(cgConfig, resultID, true);
      fprintf(stderr, "[vd_helper] SLSConfigureDisplayEnabled(%u, true): %d\n", resultID, err);
      if (makeMain) {
        CGDirectDisplayID prevMain = CGMainDisplayID();
        const int32_t offsetX = logicalDisplayWidth(resultID, expectedLogicalWidth);
        SLSConfigureDisplayOrigin(cgConfig, resultID, 0, 0);
        if (prevMain != 0 && prevMain != resultID) {
          SLSConfigureDisplayOrigin(cgConfig, prevMain, offsetX, 0);
        }
      }
      CGError completeErr = SLSCompleteDisplayConfiguration(cgConfig, kCGConfigureForSession, 0);
      fprintf(stderr, "[vd_helper] SLSCompleteDisplayConfiguration: %d\n", completeErr);
    }
  }

  // Wait for WindowServer to process the display
  usleep(500000);  // 500ms

  // Step 2: Force extend mode (un-mirror) if needed
  if (CGDisplayIsInMirrorSet(resultID) || CGDisplayMirrorsDisplay(resultID) != 0) {
    fprintf(stderr, "[vd_helper] Mirror detected, forcing extend mode\n");
    forceExtendMode(resultID, expectedLogicalWidth);
  }

  // Step 3: Switch to the native resolution at the configured scale only if macOS did not
  // already restore a user-selected scaled mode (e.g. 1280x960 or 2560x1440 HiDPI).
  {
    CGDisplayModeRef currentMode = CGDisplayCopyDisplayMode(resultID);
    size_t curW = currentMode ? CGDisplayModeGetWidth(currentMode) : 0;
    size_t curH = currentMode ? CGDisplayModeGetHeight(currentMode) : 0;
    if (currentMode) {
      CGDisplayModeRelease(currentMode);
    }

    // CGVirtualDisplay with hiDPI = 1 initializes in width/2 x height/2 by default, so both the
    // native 1x pair and half-resolution 2x pair are non-custom defaults controlled by configuredScale.
    // Excluding width/2 unconditionally (rather than width/configuredScale) is required so fresh
    // 1080p displays and virtual_display_hidpi=disabled displays are still switched from macOS's
    // initial 2x mode to 1x, while intermediate user-chosen scaled modes (e.g. 1280x960 or 2560x1440
    // on 4K) are preserved.
    const BOOL hasRestoredCustomMode = (curW > 0 && curH > 0 && !((int) curW == width / 2 && (int) curH == height / 2) && !((int) curW == width && (int) curH == height));

    if (hasRestoredCustomMode) {
      fprintf(stderr, "[vd_helper] Preserving macOS-restored mode %zux%zu\n", curW, curH);
    } else {
      applyNativeScaleMode(resultID, width, height, configuredScale);
    }
  }

  // Wait for mode switch to take effect
  usleep(500000);  // 500ms

  // Position display as main or restore original main using the live logical width.
  if (makeMain) {
    makeVirtualDisplayMain(resultID, expectedLogicalWidth);
  } else {
    restoreOriginalMain(resultID, originalMainID);
  }
  usleep(300000);  // 300ms

  // Retry visibility check if needed
  uint32_t count = 0;
  BOOL found = checkDisplayInList(resultID, &count);
  if (!found) {
    fprintf(stderr, "[vd_helper] Display %u not found after first attempt, retrying...\n", resultID);
    sleep(1);
    fprintf(stderr, "[vd_helper] Mirror state (retry): inMirrorSet=%d, mirrorsDisplay=%u\n", CGDisplayIsInMirrorSet(resultID), CGDisplayMirrorsDisplay(resultID));
    forceExtendMode(resultID, expectedLogicalWidth);
    if (!makeMain) {
      restoreOriginalMain(resultID, originalMainID);
    }
    usleep(500000);
    found = checkDisplayInList(resultID, &count);
  }

  fprintf(stderr, "[vd_helper] Display %u (%dx%d@%dHz) - %s in active list (%u total)\n", resultID, width, height, fps, found ? "FOUND" : "NOT found", count);

  // Log all active displays for debugging
  {
    CGDirectDisplayID activeDisplays[32];
    uint32_t dCount = 0;
    CGGetActiveDisplayList(32, activeDisplays, &dCount);
    for (uint32_t i = 0; i < dCount; i++) {
      fprintf(stderr, "[vd_helper]   active[%u] = %u (online=%d, active=%d, mirror=%u)\n", i, activeDisplays[i], CGDisplayIsOnline(activeDisplays[i]), CGDisplayIsActive(activeDisplays[i]), CGDisplayMirrorsDisplay(activeDisplays[i]));
    }
    fprintf(stderr, "[vd_helper]   ours[%u]: online=%d, active=%d, inMirror=%d, mirrors=%u\n", resultID, CGDisplayIsOnline(resultID), CGDisplayIsActive(resultID), CGDisplayIsInMirrorSet(resultID), CGDisplayMirrorsDisplay(resultID));
  }

  return resultID;
}

/**
 * @brief Write a newline-terminated response string to a client socket.
 *
 * @param fd Client socket file descriptor.
 * @param line Response text (without trailing newline).
 */
static void writeResponse(int fd, NSString *line) {
  NSString *full = [line stringByAppendingString:@"\n"];
  NSData *data = [full dataUsingEncoding:NSUTF8StringEncoding];
  const uint8_t *bytes = (const uint8_t *) data.bytes;
  size_t remaining = data.length;
  size_t offset = 0;
  int retries = 0;
  while (remaining > 0) {
    ssize_t written = write(fd, bytes + offset, remaining);
    if (written > 0) {
      offset += (size_t) written;
      remaining -= (size_t) written;
    } else if (written < 0 && errno == EINTR) {
      continue;
    } else if (written < 0 && (errno == EAGAIN || errno == EWOULDBLOCK) && retries < 20) {
      retries++;
      usleep(1000);
    } else {
      break;
    }
  }
}

/**
 * @brief Clean up socket and display resources before daemon exit.
 */
static void cleanupDaemonResources(void) {
  if (gListenSource) {
    dispatch_source_cancel(gListenSource);
    gListenSource = nil;
  }
  if (gAppVnodeSource) {
    dispatch_source_cancel(gAppVnodeSource);
    gAppVnodeSource = nil;
  }
  for (dispatch_source_t src in [gClientSources copy]) {
    dispatch_source_cancel(src);
  }
  [gClientSources removeAllObjects];
  destroyActiveDisplay();
  if (gSocketPath) {
    unlink(gSocketPath.UTF8String);
  }
}

/**
 * @brief Return the state directory derived from the daemon socket path.
 * @return Directory containing vd_mode.txt, vd_keep_main.txt, and vd_active.txt, or nil.
 */
static NSString *daemonStateDir(void) {
  if (!gSocketPath || gSocketPath.length == 0) {
    return nil;
  }
  return [gSocketPath stringByDeletingLastPathComponent];
}

/**
 * @brief Persist whether the daemon currently intends to keep a virtual display active.
 * @param active YES when ENSURE succeeds; NO on explicit DESTROY or QUIT.
 */
static void saveDaemonActiveState(BOOL active) {
  NSString *dir = daemonStateDir();
  if (!dir) {
    return;
  }
  NSString *path = [dir stringByAppendingPathComponent:@"vd_active.txt"];
  NSString *content = active ? @"1\n" : @"0\n";
  NSError *err = nil;
  if (![content writeToFile:path atomically:YES encoding:NSUTF8StringEncoding error:&err]) {
    fprintf(stderr, "[vd_helper] Warning: failed to persist active state to %s: %s\n", path.UTF8String, err.localizedDescription.UTF8String);
  }
}

/**
 * @brief Remove the persisted active state file when the host app is uninstalled.
 */
static void removeDaemonActiveState(void) {
  NSString *dir = daemonStateDir();
  if (!dir) {
    return;
  }
  NSString *path = [dir stringByAppendingPathComponent:@"vd_active.txt"];
  unlink(path.UTF8String);
}

/**
 * @brief Restore the virtual display at daemon startup if it was active before exit/update/reboot.
 */
static void restoreDaemonDisplayIfNeeded(void) {
  NSString *dir = daemonStateDir();
  if (!dir) {
    return;
  }

  NSString *activeContent = [NSString stringWithContentsOfFile:[dir stringByAppendingPathComponent:@"vd_active.txt"]
                                                      encoding:NSUTF8StringEncoding
                                                         error:nil];
  NSString *trimmedActive = [activeContent stringByTrimmingCharactersInSet:[NSCharacterSet whitespaceAndNewlineCharacterSet]];
  if (![trimmedActive isEqualToString:@"1"]) {
    return;
  }

  NSString *modeContent = [NSString stringWithContentsOfFile:[dir stringByAppendingPathComponent:@"vd_mode.txt"]
                                                    encoding:NSUTF8StringEncoding
                                                       error:nil];
  if (!modeContent) {
    return;
  }
  int width = 0;
  int height = 0;
  int fps = 0;
  if (sscanf(modeContent.UTF8String, "%d %d %d", &width, &height, &fps) != 3 || width <= 0 || height <= 0 || fps <= 0) {
    return;
  }

  NSString *keepMainContent = [NSString stringWithContentsOfFile:[dir stringByAppendingPathComponent:@"vd_keep_main.txt"]
                                                        encoding:NSUTF8StringEncoding
                                                           error:nil];
  NSString *trimmedKeepMain = [keepMainContent stringByTrimmingCharactersInSet:[NSCharacterSet whitespaceAndNewlineCharacterSet]];
  BOOL keepMain = [trimmedKeepMain isEqualToString:@"1"];

  NSString *errReason = nil;
  uint32_t newID = createAndActivateDisplay(width, height, fps, keepMain, &errReason);
  if (newID != 0) {
    fprintf(stderr, "[vd_helper] Restored persistent virtual display %u (%dx%d@%dHz, keepMain=%d)\n", newID, width, height, fps, keepMain ? 1 : 0);
  } else {
    fprintf(stderr, "[vd_helper] Failed to restore persistent virtual display (%dx%d@%dHz): %s\n", width, height, fps, (errReason ?: @"unknown").UTF8String);
  }
}

/**
 * @brief Process a single line-based IPC command from a daemon client.
 *
 * @param rawLine Command line without trailing newline.
 * @param clientFd Client socket file descriptor to write the response to.
 */
static void handleDaemonCommand(NSString *rawLine, int clientFd) {
  NSString *trimmed = [rawLine stringByTrimmingCharactersInSet:[NSCharacterSet whitespaceAndNewlineCharacterSet]];
  if (trimmed.length == 0) {
    return;
  }

  NSArray<NSString *> *parts = [trimmed componentsSeparatedByCharactersInSet:[NSCharacterSet whitespaceCharacterSet]];
  NSMutableArray<NSString *> *tokens = [NSMutableArray arrayWithCapacity:parts.count];
  for (NSString *p in parts) {
    if (p.length > 0) {
      [tokens addObject:p];
    }
  }
  if (tokens.count == 0) {
    return;
  }

  NSString *cmd = tokens[0];

  if ([cmd isEqualToString:@"STATUS"]) {
    int isMain = (activeDisplayID != 0 && CGMainDisplayID() == activeDisplayID) ? 1 : 0;
    writeResponse(clientFd, [NSString stringWithFormat:@"OK %u %d %d %d %d", activeDisplayID, activeWidth, activeHeight, activeFps, isMain]);
    return;
  }

  if ([cmd isEqualToString:@"VERSION"]) {
    writeResponse(clientFd, [NSString stringWithFormat:@"OK %s", LUMAX_HELPER_VERSION]);
    return;
  }

  if ([cmd isEqualToString:@"PREPARE_UPDATE"]) {
    fprintf(stderr, "[vd_helper] Received PREPARE_UPDATE notification from host app\n");
    writeResponse(clientFd, @"OK");
    return;
  }

  if ([cmd isEqualToString:@"ENSURE"]) {
    if (tokens.count != 5) {
      writeResponse(clientFd, @"ERR invalid_args");
      return;
    }
    int width = tokens[1].intValue;
    int height = tokens[2].intValue;
    int fps = tokens[3].intValue;
    int makeMainInt = tokens[4].intValue;
    if (width <= 0 || height <= 0 || fps <= 0 || (makeMainInt != 0 && makeMainInt != 1)) {
      writeResponse(clientFd, @"ERR invalid_args");
      return;
    }
    BOOL makeMain = (makeMainInt == 1);

    if (keepAlive != nil && activeDisplayID != 0 && activeWidth == width && activeHeight == height && activeFps == fps) {
      const int desiredScale = vd_target_scale(isHiDPIEnabled(), activeWidth, activeHeight);
      if (desiredScale != activeScale) {
        applyNativeScaleMode(activeDisplayID, activeWidth, activeHeight, desiredScale);
        activeScale = desiredScale;
        usleep(300000);  // 300ms for mode switch to settle before positioning/capture
      }
      if (makeMain) {
        makeVirtualDisplayMain(activeDisplayID, activeWidth / activeScale);
      } else {
        restoreOriginalMain(activeDisplayID, originalMainID);
      }
      saveDaemonActiveState(YES);
      writeResponse(clientFd, [NSString stringWithFormat:@"OK %u", activeDisplayID]);
      return;
    }

    if (keepAlive != nil || activeDisplayID != 0) {
      destroyActiveDisplay();
    }

    NSString *errReason = nil;
    uint32_t newID = createAndActivateDisplay(width, height, fps, makeMain, &errReason);
    if (newID == 0) {
      writeResponse(clientFd, [NSString stringWithFormat:@"ERR %@", errReason ?: @"create_failed"]);
      return;
    }
    saveDaemonActiveState(YES);
    writeResponse(clientFd, [NSString stringWithFormat:@"OK %u", newID]);
    return;
  }

  if ([cmd isEqualToString:@"SET_MAIN"]) {
    if (tokens.count != 2) {
      writeResponse(clientFd, @"ERR invalid_args");
      return;
    }
    int val = tokens[1].intValue;
    if (![tokens[1] isEqualToString:@"0"] && ![tokens[1] isEqualToString:@"1"]) {
      writeResponse(clientFd, @"ERR invalid_args");
      return;
    }
    if (activeDisplayID == 0 || keepAlive == nil) {
      writeResponse(clientFd, @"ERR no_display");
      return;
    }
    if (val == 1) {
      makeVirtualDisplayMain(activeDisplayID, activeWidth / activeScale);
    } else {
      restoreOriginalMain(activeDisplayID, originalMainID);
    }
    writeResponse(clientFd, @"OK");
    return;
  }

  if ([cmd isEqualToString:@"DESTROY"]) {
    destroyActiveDisplay();
    saveDaemonActiveState(NO);
    writeResponse(clientFd, @"OK");
    return;
  }

  if ([cmd isEqualToString:@"QUIT"]) {
    destroyActiveDisplay();
    saveDaemonActiveState(NO);
    if (gSocketPath) {
      unlink(gSocketPath.UTF8String);
    }
    writeResponse(clientFd, @"OK");
    if (gListenSource) {
      dispatch_source_cancel(gListenSource);
      gListenSource = nil;
    }
    if (gAppVnodeSource) {
      dispatch_source_cancel(gAppVnodeSource);
      gAppVnodeSource = nil;
    }
    exit(0);
  }

  writeResponse(clientFd, @"ERR unknown_command");
}

/**
 * @brief Set O_NONBLOCK and FD_CLOEXEC on a file descriptor.
 *
 * @param fd File descriptor to configure.
 */
static void configureNonBlockingCloexec(int fd) {
  int flags = fcntl(fd, F_GETFL, 0);
  if (flags >= 0) {
    fcntl(fd, F_SETFL, flags | O_NONBLOCK);
  }
  int fdFlags = fcntl(fd, F_GETFD, 0);
  if (fdFlags >= 0) {
    fcntl(fd, F_SETFD, fdFlags | FD_CLOEXEC);
  }
}

/**
 * @brief Attach a GCD read dispatch source to an accepted client socket.
 *
 * @param clientFd Accepted client socket file descriptor.
 */
static void attachClientSource(int clientFd) {
  configureNonBlockingCloexec(clientFd);
  int one = 1;
  setsockopt(clientFd, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof(one));

  dispatch_source_t source = dispatch_source_create(DISPATCH_SOURCE_TYPE_READ, (uintptr_t) clientFd, 0, dispatch_get_main_queue());
  if (!source) {
    close(clientFd);
    return;
  }

  NSMutableData *buffer = [NSMutableData data];
  [gClientSources addObject:source];

  dispatch_source_set_event_handler(source, ^{
    char tmp[4096];
    for (;;) {
      ssize_t n = read(clientFd, tmp, sizeof(tmp));
      if (n > 0) {
        [buffer appendBytes:tmp length:(NSUInteger) n];
        // Process all complete '\n'-terminated lines in buffer
        const uint8_t *bytes = (const uint8_t *) buffer.bytes;
        NSUInteger len = buffer.length;
        NSUInteger lineStart = 0;
        for (NSUInteger i = 0; i < len; i++) {
          if (bytes[i] == '\n') {
            NSUInteger lineLen = i - lineStart;
            if (lineLen > 0 && bytes[i - 1] == '\r') {
              lineLen--;
            }
            NSString *line = [[NSString alloc] initWithBytes:bytes + lineStart length:lineLen encoding:NSUTF8StringEncoding];
            if (line) {
              handleDaemonCommand(line, clientFd);
            }
            lineStart = i + 1;
          }
        }
        if (lineStart > 0) {
          [buffer replaceBytesInRange:NSMakeRange(0, lineStart) withBytes:NULL length:0];
        }
      } else if (n == 0) {
        dispatch_source_cancel(source);
        break;
      } else {
        if (errno == EAGAIN || errno == EWOULDBLOCK) {
          break;
        }
        if (errno == EINTR) {
          continue;
        }
        dispatch_source_cancel(source);
        break;
      }
    }
  });

  dispatch_source_set_cancel_handler(source, ^{
    close(clientFd);
    [gClientSources removeObject:source];
  });

  dispatch_resume(source);
}

/**
 * @brief Create, bind, and listen on the Unix domain socket for daemon mode.
 *
 * @param sockPath Filesystem path for the Unix domain socket.
 * @return YES on success, NO on failure.
 */
static BOOL setupDaemonSocket(const char *sockPath) {
  struct sockaddr_un addr;
  if (!sockPath || sockPath[0] == '\0' || strlen(sockPath) >= sizeof(addr.sun_path)) {
    fprintf(stderr, "[vd_helper] Invalid or overly long socket path\n");
    return NO;
  }

  gSocketPath = [NSString stringWithUTF8String:sockPath];
  NSString *parentDir = [gSocketPath stringByDeletingLastPathComponent];
  if (parentDir.length > 0 && ![parentDir isEqualToString:@"."]) {
    NSError *dirErr = nil;
    if (![[NSFileManager defaultManager] createDirectoryAtPath:parentDir withIntermediateDirectories:YES attributes:nil error:&dirErr]) {
      fprintf(stderr, "[vd_helper] Failed to create socket parent dir %s: %s\n", parentDir.UTF8String, dirErr.localizedDescription.UTF8String);
      return NO;
    }
  }

  if (unlink(sockPath) != 0 && errno != ENOENT) {
    fprintf(stderr, "[vd_helper] Failed to unlink stale socket %s: %s\n", sockPath, strerror(errno));
    return NO;
  }

  int listenFd = socket(AF_UNIX, SOCK_STREAM, 0);
  if (listenFd < 0) {
    fprintf(stderr, "[vd_helper] socket() failed: %s\n", strerror(errno));
    return NO;
  }
  configureNonBlockingCloexec(listenFd);

  memset(&addr, 0, sizeof(addr));
  addr.sun_family = AF_UNIX;
  strlcpy(addr.sun_path, sockPath, sizeof(addr.sun_path));

  if (bind(listenFd, (struct sockaddr *) &addr, sizeof(addr)) != 0) {
    fprintf(stderr, "[vd_helper] bind(%s) failed: %s\n", sockPath, strerror(errno));
    close(listenFd);
    return NO;
  }

  if (chmod(sockPath, 0600) != 0) {
    fprintf(stderr, "[vd_helper] chmod(%s, 0600) failed: %s\n", sockPath, strerror(errno));
  }

  if (listen(listenFd, 16) != 0) {
    fprintf(stderr, "[vd_helper] listen(%s) failed: %s\n", sockPath, strerror(errno));
    close(listenFd);
    unlink(sockPath);
    return NO;
  }

  gListenSource = dispatch_source_create(DISPATCH_SOURCE_TYPE_READ, (uintptr_t) listenFd, 0, dispatch_get_main_queue());
  if (!gListenSource) {
    fprintf(stderr, "[vd_helper] Failed to create listen dispatch source\n");
    close(listenFd);
    unlink(sockPath);
    return NO;
  }

  dispatch_source_set_event_handler(gListenSource, ^{
    for (;;) {
      int clientFd = accept(listenFd, NULL, NULL);
      if (clientFd >= 0) {
        attachClientSource(clientFd);
      } else {
        if (errno == EAGAIN || errno == EWOULDBLOCK) {
          break;
        }
        if (errno == EINTR) {
          continue;
        }
        break;
      }
    }
  });

  dispatch_source_set_cancel_handler(gListenSource, ^{
    close(listenFd);
  });

  dispatch_resume(gListenSource);
  fprintf(stderr, "[vd_helper] Listening on Unix socket %s\n", sockPath);
  return YES;
}

/**
 * @brief Ask launchd to boot out this LaunchAgent when the host app is uninstalled.
 *
 * Uses posix_spawn without waiting so launchd can unload the job cleanly even if it sends
 * SIGTERM back to this process during bootout.
 *
 * @param plistPath Full path to the LaunchAgent plist file.
 */
static void bootoutSelfLaunchAgent(const char *plistPath) {
  if (!plistPath || plistPath[0] == '\0') {
    return;
  }
  char domain[32];
  snprintf(domain, sizeof(domain), "gui/%u", (unsigned int) getuid());
  char *argv[] = {
    (char *) "/bin/launchctl",
    (char *) "bootout",
    domain,
    (char *) plistPath,
    NULL,
  };
  pid_t pid = 0;
  int rc = posix_spawn(&pid, "/bin/launchctl", NULL, NULL, argv, environ);
  if (rc != 0) {
    fprintf(stderr, "[vd_helper] Failed to spawn launchctl bootout: %s\n", strerror(rc));
  }
}

/**
 * @brief Evaluate the app bundle state after a DELETE/RENAME vnode notification.
 *
 * Uses a two-stage confirmation when the bundle appears missing (2.0s + 3.0s) to avoid
 * misclassifying Finder drag-replace updates as uninstalls, and verifies the new vd_helper
 * binary is executable before exiting for KeepAlive relaunch.
 *
 * @param attempt Current confirmation attempt index (0-based).
 */
static void evaluateAppBundleChange(NSUInteger attempt) {
  NSFileManager *fm = [NSFileManager defaultManager];
  BOOL exists = [fm fileExistsAtPath:gAppPath];
  if (!exists) {
    if (attempt == 0) {
      fprintf(stderr, "[vd_helper] App bundle not found yet (%s), rechecking in 3.0s...\n", gAppPath.UTF8String);
      dispatch_after(dispatch_time(DISPATCH_TIME_NOW, (int64_t) (3.0 * NSEC_PER_SEC)), dispatch_get_main_queue(), ^{
        evaluateAppBundleChange(attempt + 1);
      });
      return;
    }

    fprintf(stderr, "[vd_helper] App bundle removed (%s) — performing self-cleanup\n", gAppPath.UTF8String);
    cleanupDaemonResources();
    removeDaemonActiveState();
    NSString *plistPath = [NSHomeDirectory() stringByAppendingPathComponent:@"Library/LaunchAgents/com.lumax.vd-helper.plist"];
    unlink(plistPath.UTF8String);
    bootoutSelfLaunchAgent(plistPath.UTF8String);
    _exit(0);
  }

  NSString *helperBin = [gAppPath stringByAppendingPathComponent:@"Contents/MacOS/vd_helper"];
  if (![fm isExecutableFileAtPath:helperBin]) {
    if (attempt < 3) {
      fprintf(stderr, "[vd_helper] App bundle present but vd_helper not ready yet, rechecking in 1.5s...\n");
      dispatch_after(dispatch_time(DISPATCH_TIME_NOW, (int64_t) (1.5 * NSEC_PER_SEC)), dispatch_get_main_queue(), ^{
        evaluateAppBundleChange(attempt + 1);
      });
      return;
    }
    fprintf(stderr, "[vd_helper] Timed out waiting for executable vd_helper inside %s\n", gAppPath.UTF8String);
    gAppWatchPending = NO;
    return;
  }

  fprintf(stderr, "[vd_helper] App bundle still exists (%s) — exiting 0 for KeepAlive relaunch\n", gAppPath.UTF8String);
  cleanupDaemonResources();
  exit(0);
}

/**
 * @brief Watch the host application bundle for deletion or rename (trash/uninstall/update).
 *
 * On DELETE or RENAME, waits 2.0 seconds and delegates to evaluateAppBundleChange().
 *
 * @param appPath Path to the host .app bundle to monitor.
 */
static void setupAppWatcher(const char *appPath) {
  if (!appPath || appPath[0] == '\0') {
    return;
  }
  gAppPath = [NSString stringWithUTF8String:appPath];
  int appFd = open(appPath, O_EVTONLY);
  if (appFd < 0) {
    fprintf(stderr, "[vd_helper] Warning: could not open app path %s for vnode watch: %s\n", appPath, strerror(errno));
    return;
  }

  gAppVnodeSource = dispatch_source_create(
    DISPATCH_SOURCE_TYPE_VNODE,
    (uintptr_t) appFd,
    DISPATCH_VNODE_DELETE | DISPATCH_VNODE_RENAME,
    dispatch_get_main_queue()
  );
  if (!gAppVnodeSource) {
    close(appFd);
    return;
  }

  dispatch_source_set_event_handler(gAppVnodeSource, ^{
    if (gAppWatchPending) {
      return;
    }
    gAppWatchPending = YES;
    fprintf(stderr, "[vd_helper] App bundle change detected (%s), checking in 2.0s\n", gAppPath.UTF8String);
    dispatch_after(dispatch_time(DISPATCH_TIME_NOW, (int64_t) (2.0 * NSEC_PER_SEC)), dispatch_get_main_queue(), ^{
      evaluateAppBundleChange(0);
    });
  });

  dispatch_source_set_cancel_handler(gAppVnodeSource, ^{
    close(appFd);
  });

  dispatch_resume(gAppVnodeSource);
}

/**
 * @brief Install GCD signal handlers for clean daemon shutdown.
 */
static void setupDaemonSignals(void) {
  signal(SIGPIPE, SIG_IGN);
  int sigs[] = {SIGTERM, SIGINT, SIGHUP};
  for (size_t i = 0; i < sizeof(sigs) / sizeof(sigs[0]); i++) {
    int sig = sigs[i];
    signal(sig, SIG_IGN);
    dispatch_source_t sigSrc = dispatch_source_create(DISPATCH_SOURCE_TYPE_SIGNAL, (uintptr_t) sig, 0, dispatch_get_main_queue());
    if (sigSrc) {
      dispatch_source_set_event_handler(sigSrc, ^{
        fprintf(stderr, "[vd_helper] Received signal %d, shutting down daemon\n", sig);
        cleanupDaemonResources();
        CFRunLoopStop(CFRunLoopGetMain());
      });
      [gSignalSources addObject:sigSrc];
      dispatch_resume(sigSrc);
    }
  }
}

/**
 * @brief Run vd_helper in persistent Unix domain socket daemon mode.
 *
 * @param sockPath Filesystem path for the Unix domain socket.
 * @param appPath Optional path to the host .app bundle for uninstall/update watching.
 * @return Process exit code.
 */
static int runDaemonMode(const char *sockPath, const char *appPath) {
  [NSApplication sharedApplication];
  [NSApp setActivationPolicy:NSApplicationActivationPolicyProhibited];

  gClientSources = [NSMutableArray array];
  gSignalSources = [NSMutableArray array];

  setupDaemonSignals();

  if (!setupDaemonSocket(sockPath)) {
    return 1;
  }

  restoreDaemonDisplayIfNeeded();

  if (appPath) {
    setupAppWatcher(appPath);
  }

  CFRunLoopRun();
  cleanupDaemonResources();
  return 0;
}

/**
 * @brief Run vd_helper in legacy one-shot CLI mode (<width> <height> <fps>).
 *
 * @param width Requested pixel width.
 * @param height Requested pixel height.
 * @param fps Requested refresh rate in Hz.
 * @return Process exit code.
 */
static int runLegacyMode(int width, int height, int fps) {
  if (width <= 0 || height <= 0 || fps <= 0) {
    fprintf(stdout, "0\n");
    fflush(stdout);
    return 1;
  }

  if (!NSClassFromString(@"CGVirtualDisplay")) {
    fprintf(stderr, "[vd_helper] CGVirtualDisplay API not available\n");
    fprintf(stdout, "0\n");
    fflush(stdout);
    return 1;
  }

  [NSApplication sharedApplication];
  [NSApp setActivationPolicy:NSApplicationActivationPolicyProhibited];

  signal(SIGTERM, handle_signal);
  signal(SIGINT, handle_signal);
  signal(SIGHUP, handle_signal);
  signal(SIGUSR1, handle_main_signal);
  signal(SIGUSR2, handle_main_signal);

  uint32_t resultID = createAndActivateDisplay(width, height, fps, YES, nil);
  if (resultID == 0) {
    fprintf(stdout, "0\n");
    fflush(stdout);
    return 1;
  }

  fprintf(stdout, "%u\n", resultID);
  fflush(stdout);

  // Keep alive via CFRunLoop and handle main-display switch signals
  while (!shouldExit) {
    CFRunLoopRunInMode(kCFRunLoopDefaultMode, 0.25, false);
    if (getppid() == 1) {
      fprintf(stderr, "[vd_helper] Parent process exited, shutting down\n");
      shouldExit = 1;
      break;
    }
    sig_atomic_t action = pendingMainAction;
    if (action != 0) {
      pendingMainAction = 0;
      if (action == 1) {
        makeVirtualDisplayMain(resultID, width / activeScale);
      } else if (action == 2) {
        restoreOriginalMain(resultID, originalMainID);
      }
    }
  }

  fprintf(stderr, "[vd_helper] Shutting down, releasing display %u\n", resultID);
  keepAlive = nil;
  keepDesc = nil;
  return 0;
}

int main(int argc, const char *argv[]) {
  // Close all inherited file descriptors (especially parent listening sockets)
  // so vd_helper never holds Lumax's network ports across restarts.
  long openMax = sysconf(_SC_OPEN_MAX);
  if (openMax <= 0 || openMax > 65536) {
    openMax = 4096;
  }
  for (int fd = STDERR_FILENO + 1; fd < (int) openMax; fd++) {
    close(fd);
  }

  @autoreleasepool {
    BOOL daemonMode = NO;
    const char *sockPath = NULL;
    const char *appPath = NULL;

    for (int i = 1; i < argc; i++) {
      if (strcmp(argv[i], "--daemon") == 0) {
        daemonMode = YES;
      } else if (strcmp(argv[i], "--socket") == 0 && i + 1 < argc) {
        sockPath = argv[++i];
      } else if (strcmp(argv[i], "--app") == 0 && i + 1 < argc) {
        appPath = argv[++i];
      }
    }

    if (daemonMode) {
      if (!sockPath || sockPath[0] == '\0') {
        fprintf(stderr, "[vd_helper] --daemon requires --socket <path>\n");
        return 1;
      }
      return runDaemonMode(sockPath, appPath);
    }

    if (argc != 4) {
      fprintf(stdout, "0\n");
      fflush(stdout);
      return 1;
    }

    int width = atoi(argv[1]);
    int height = atoi(argv[2]);
    int fps = atoi(argv[3]);
    return runLegacyMode(width, height, fps);
  }
}
