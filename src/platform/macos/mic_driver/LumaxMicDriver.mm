/**
 * @file src/platform/macos/mic_driver/LumaxMicDriver.mm
 * @brief AudioServerPlugIn driver exposing the Lumax Virtual Microphone input device backed by POSIX shared memory.
 */

// standard includes
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <span>

// lib includes
#include <CoreAudio/AudioServerPlugIn.h>
#include <CoreFoundation/CoreFoundation.h>
#include <fcntl.h>
#include <mach/mach_time.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

// local includes
#include "src/platform/macos/mic_driver/mic_shm.h"

namespace {

  constexpr AudioObjectID kLumaxObjectIDPlugIn = kAudioObjectPlugInObject;  ///< Root plug-in object ID (1).
  constexpr AudioObjectID kLumaxObjectIDDevice = 2;  ///< Virtual microphone device object ID.
  constexpr AudioObjectID kLumaxObjectIDInputStream = 3;  ///< Mono 48 kHz input stream object ID.

  constexpr Float64 kLumaxSampleRate = 48000.0;  ///< Fixed device sample rate in Hz.
  constexpr UInt32 kLumaxChannelCount = 1;  ///< Mono channel count.
  constexpr UInt32 kLumaxBitsPerChannel = 32;  ///< Float32 sample width.
  constexpr UInt32 kLumaxZeroTimeStampPeriod = 4800;  ///< Zero-timestamp period in frames (100 ms).

  AudioServerPlugInHostRef g_host = nullptr;  ///< Host interface pointer supplied at Initialize.
  std::atomic<std::uint_fast32_t> g_ref_count {0};  ///< COM/CFPlugIn reference count.
  std::atomic<std::uint_fast32_t> g_io_client_count {0};  ///< Active StartIO client count.
  mach_timebase_info_data_t g_timebase {0, 0};  ///< Mach absolute timebase conversion info.
  Float64 g_host_ticks_per_frame = 0.0;  ///< Mach ticks per audio sample frame.
  std::atomic<std::uint64_t> g_anchor_host_time {0};  ///< Host timestamp anchored at StartIO.

  std::atomic<platf::macos::mic_shm::shm_layout_t *> g_shm {nullptr};  ///< Mapped POSIX shared-memory region.
  platf::macos::mic_ring::servo_reader_t g_servo_reader {};  ///< Real-time clock-drift servo reader.

  /**
   * @brief Attempt to open and map the POSIX shared-memory ring buffer if not already validly mapped.
   *
   * Must only be called from non-real-time control entry points (`Initialize` / `StartIO`),
   * never from `DoIOOperation`.
   *
   * @param allow_unmap Whether an existing stale/invalid mapping may be unmapped (safe when IO is stopped).
   */
  void try_map_shm(bool allow_unmap) noexcept {
    platf::macos::mic_shm::shm_layout_t *current = g_shm.load(std::memory_order_acquire);
    if (current != nullptr && current->magic == platf::macos::mic_shm::k_shm_magic && current->version == platf::macos::mic_shm::k_shm_version) {
      return;
    }

    if (current != nullptr && !allow_unmap) {
      return;
    }

    const int fd = shm_open(platf::macos::mic_shm::k_shm_name, O_RDWR, 0);
    if (fd < 0) {
      return;
    }

    struct stat st {};
    if (fstat(fd, &st) != 0 || st.st_size < 0 || static_cast<std::size_t>(st.st_size) < sizeof(platf::macos::mic_shm::shm_layout_t)) {
      close(fd);
      return;
    }

    void *mapped = mmap(
      nullptr,
      sizeof(platf::macos::mic_shm::shm_layout_t),
      PROT_READ | PROT_WRITE,
      MAP_SHARED,
      fd,
      0
    );
    close(fd);

    if (mapped == MAP_FAILED) {
      return;
    }

    auto *layout = static_cast<platf::macos::mic_shm::shm_layout_t *>(mapped);
    if (current != nullptr) {
      g_shm.store(nullptr, std::memory_order_release);
      munmap(current, sizeof(platf::macos::mic_shm::shm_layout_t));
    }
    g_shm.store(layout, std::memory_order_release);
  }

  /**
   * @brief Populate the canonical mono 48 kHz Float32 AudioStreamBasicDescription.
   * @param out_asbd Destination stream format struct.
   */
  void fill_stream_asbd(AudioStreamBasicDescription *out_asbd) noexcept {
    std::memset(out_asbd, 0, sizeof(*out_asbd));
    out_asbd->mSampleRate = kLumaxSampleRate;
    out_asbd->mFormatID = kAudioFormatLinearPCM;
    out_asbd->mFormatFlags = static_cast<AudioFormatFlags>(kAudioFormatFlagIsFloat) |
                             static_cast<AudioFormatFlags>(kAudioFormatFlagsNativeEndian) |
                             static_cast<AudioFormatFlags>(kAudioFormatFlagIsPacked) |
                             static_cast<AudioFormatFlags>(kAudioFormatFlagIsNonInterleaved);
    out_asbd->mBytesPerPacket = sizeof(Float32);
    out_asbd->mFramesPerPacket = 1;
    out_asbd->mBytesPerFrame = sizeof(Float32);
    out_asbd->mChannelsPerFrame = kLumaxChannelCount;
    out_asbd->mBitsPerChannel = kLumaxBitsPerChannel;
  }

  /**
   * @brief Check whether a scope matches input or global.
   * @param scope Property address scope.
   * @return True if global or input.
   */
  Boolean is_input_or_global_scope(AudioObjectPropertyScope scope) noexcept {
    return scope == kAudioObjectPropertyScopeGlobal || scope == kAudioObjectPropertyScopeInput;
  }

  /**
   * @brief Check whether an AudioClassID matches an optional qualifier filter array.
   * @param class_id Object class ID to test.
   * @param qualifier_size Qualifier byte size.
   * @param qualifier_data Pointer to AudioClassID filter array.
   * @return True if no qualifier is provided or if class_id is listed.
   */
  Boolean matches_class_qualifier(AudioClassID class_id, UInt32 qualifier_size, const void *qualifier_data) noexcept {
    if (qualifier_size == 0 || qualifier_data == nullptr) {
      return true;
    }
    const UInt32 count = qualifier_size / sizeof(AudioClassID);
    const auto *classes = static_cast<const AudioClassID *>(qualifier_data);
    for (UInt32 i = 0; i < count; ++i) {
      if (classes[i] == class_id) {
        return true;
      }
    }
    return false;
  }

  // Forward declaration for QueryInterface / Factory.
  extern AudioServerPlugInDriverInterface g_driver_interface;
  AudioServerPlugInDriverInterface *g_driver_interface_ptr = &g_driver_interface;

  /**
   * @brief COM IUnknown::QueryInterface implementation.
   */
  HRESULT STDMETHODCALLTYPE lumax_query_interface(void *in_driver, REFIID in_uuid, LPVOID *out_interface) {
    if (out_interface == nullptr) {
      return E_POINTER;
    }
    *out_interface = nullptr;

    CFUUIDRef requested = CFUUIDCreateFromUUIDBytes(nullptr, in_uuid);
    if (requested == nullptr) {
      return E_NOINTERFACE;
    }

    const Boolean matches = CFEqual(requested, IUnknownUUID) || CFEqual(requested, kAudioServerPlugInDriverInterfaceUUID);
    CFRelease(requested);

    if (!matches) {
      return E_NOINTERFACE;
    }

    g_ref_count.fetch_add(1, std::memory_order_relaxed);
    *out_interface = in_driver != nullptr ? in_driver : static_cast<void *>(&g_driver_interface_ptr);
    return S_OK;
  }

  /**
   * @brief COM IUnknown::AddRef implementation.
   */
  ULONG STDMETHODCALLTYPE lumax_add_ref(void *in_driver) {
    (void) in_driver;
    return static_cast<ULONG>(g_ref_count.fetch_add(1, std::memory_order_relaxed) + 1);
  }

  /**
   * @brief COM IUnknown::Release implementation.
   */
  ULONG STDMETHODCALLTYPE lumax_release(void *in_driver) {
    (void) in_driver;
    std::uint_fast32_t prev = g_ref_count.load(std::memory_order_relaxed);
    while (prev > 0 && !g_ref_count.compare_exchange_weak(prev, prev - 1, std::memory_order_relaxed)) {
    }
    return prev > 0 ? static_cast<ULONG>(prev - 1) : 0;
  }

  /**
   * @brief Initialize the plug-in, compute Mach timebase constants, and map shared memory if available.
   */
  OSStatus STDMETHODCALLTYPE lumax_initialize(AudioServerPlugInDriverRef in_driver, AudioServerPlugInHostRef in_host) {
    (void) in_driver;
    g_host = in_host;
    if (mach_timebase_info(&g_timebase) != KERN_SUCCESS || g_timebase.numer == 0) {
      return kAudioHardwareUnspecifiedError;
    }
    g_host_ticks_per_frame =
      (1.0e9 / kLumaxSampleRate) * (static_cast<Float64>(g_timebase.denom) / static_cast<Float64>(g_timebase.numer));
    try_map_shm(true);
    return kAudioHardwareNoError;
  }

  /**
   * @brief Dynamic device creation is unsupported; this plug-in exposes a single static mic.
   */
  OSStatus STDMETHODCALLTYPE lumax_create_device(
    AudioServerPlugInDriverRef in_driver,
    CFDictionaryRef in_description,
    const AudioServerPlugInClientInfo *in_client_info,
    AudioObjectID *out_device_object_id
  ) {
    (void) in_driver;
    (void) in_description;
    (void) in_client_info;
    (void) out_device_object_id;
    return kAudioHardwareUnsupportedOperationError;
  }

  /**
   * @brief Dynamic device destruction is unsupported.
   */
  OSStatus STDMETHODCALLTYPE lumax_destroy_device(AudioServerPlugInDriverRef in_driver, AudioObjectID in_device_object_id) {
    (void) in_driver;
    (void) in_device_object_id;
    return kAudioHardwareUnsupportedOperationError;
  }

  /**
   * @brief Register a host client on the virtual microphone device.
   */
  OSStatus STDMETHODCALLTYPE lumax_add_device_client(
    AudioServerPlugInDriverRef in_driver,
    AudioObjectID in_device_object_id,
    const AudioServerPlugInClientInfo *in_client_info
  ) {
    (void) in_driver;
    (void) in_client_info;
    if (in_device_object_id != kLumaxObjectIDDevice) {
      return kAudioHardwareBadObjectError;
    }
    return kAudioHardwareNoError;
  }

  /**
   * @brief Unregister a host client from the virtual microphone device.
   */
  OSStatus STDMETHODCALLTYPE lumax_remove_device_client(
    AudioServerPlugInDriverRef in_driver,
    AudioObjectID in_device_object_id,
    const AudioServerPlugInClientInfo *in_client_info
  ) {
    (void) in_driver;
    (void) in_client_info;
    if (in_device_object_id != kLumaxObjectIDDevice) {
      return kAudioHardwareBadObjectError;
    }
    return kAudioHardwareNoError;
  }

  /**
   * @brief Apply a pending configuration change requested through the host.
   */
  OSStatus STDMETHODCALLTYPE lumax_perform_device_configuration_change(
    AudioServerPlugInDriverRef in_driver,
    AudioObjectID in_device_object_id,
    UInt64 in_change_action,
    void *in_change_info
  ) {
    (void) in_driver;
    (void) in_change_action;
    (void) in_change_info;
    if (in_device_object_id != kLumaxObjectIDDevice) {
      return kAudioHardwareBadObjectError;
    }
    return kAudioHardwareNoError;
  }

  /**
   * @brief Abort a pending configuration change.
   */
  OSStatus STDMETHODCALLTYPE lumax_abort_device_configuration_change(
    AudioServerPlugInDriverRef in_driver,
    AudioObjectID in_device_object_id,
    UInt64 in_change_action,
    void *in_change_info
  ) {
    (void) in_driver;
    (void) in_change_action;
    (void) in_change_info;
    if (in_device_object_id != kLumaxObjectIDDevice) {
      return kAudioHardwareBadObjectError;
    }
    return kAudioHardwareNoError;
  }

  /**
   * @brief Query whether an AudioObject supports a given property address.
   */
  Boolean STDMETHODCALLTYPE lumax_has_property(
    AudioServerPlugInDriverRef in_driver,
    AudioObjectID in_object_id,
    pid_t in_client_process_id,
    const AudioObjectPropertyAddress *in_address
  ) {
    (void) in_driver;
    (void) in_client_process_id;
    if (in_address == nullptr) {
      return false;
    }

    switch (in_object_id) {
      case kLumaxObjectIDPlugIn:
        switch (in_address->mSelector) {
          case kAudioObjectPropertyBaseClass:
          case kAudioObjectPropertyClass:
          case kAudioObjectPropertyOwner:
          case kAudioObjectPropertyManufacturer:
          case kAudioObjectPropertyOwnedObjects:
          case kAudioPlugInPropertyDeviceList:
          case kAudioPlugInPropertyTranslateUIDToDevice:
          case kAudioPlugInPropertyResourceBundle:
            return true;
          default:
            return false;
        }

      case kLumaxObjectIDDevice:
        switch (in_address->mSelector) {
          case kAudioObjectPropertyBaseClass:
          case kAudioObjectPropertyClass:
          case kAudioObjectPropertyOwner:
          case kAudioObjectPropertyName:
          case kAudioObjectPropertyManufacturer:
          case kAudioObjectPropertyOwnedObjects:
          case kAudioObjectPropertyControlList:
          case kAudioDevicePropertyDeviceUID:
          case kAudioDevicePropertyModelUID:
          case kAudioDevicePropertyTransportType:
          case kAudioDevicePropertyRelatedDevices:
          case kAudioDevicePropertyClockDomain:
          case kAudioDevicePropertyDeviceIsAlive:
          case kAudioDevicePropertyDeviceIsRunning:
          case kAudioDevicePropertyDeviceCanBeDefaultDevice:
          case kAudioDevicePropertyDeviceCanBeDefaultSystemDevice:
          case kAudioDevicePropertyLatency:
          case kAudioDevicePropertyStreams:
          case kAudioDevicePropertySafetyOffset:
          case kAudioDevicePropertyNominalSampleRate:
          case kAudioDevicePropertyAvailableNominalSampleRates:
          case kAudioDevicePropertyIsHidden:
          case kAudioDevicePropertyZeroTimeStampPeriod:
          case kAudioDevicePropertyPreferredChannelsForStereo:
          case kAudioDevicePropertyPreferredChannelLayout:
            return true;
          default:
            return false;
        }

      case kLumaxObjectIDInputStream:
        switch (in_address->mSelector) {
          case kAudioObjectPropertyBaseClass:
          case kAudioObjectPropertyClass:
          case kAudioObjectPropertyOwner:
          case kAudioObjectPropertyOwnedObjects:
          case kAudioStreamPropertyIsActive:
          case kAudioStreamPropertyDirection:
          case kAudioStreamPropertyTerminalType:
          case kAudioStreamPropertyStartingChannel:
          case kAudioStreamPropertyLatency:
          case kAudioStreamPropertyVirtualFormat:
          case kAudioStreamPropertyPhysicalFormat:
          case kAudioStreamPropertyAvailableVirtualFormats:
          case kAudioStreamPropertyAvailablePhysicalFormats:
            return true;
          default:
            return false;
        }

      default:
        return false;
    }
  }

  /**
   * @brief Query whether a property is settable (all properties are read-only).
   */
  OSStatus STDMETHODCALLTYPE lumax_is_property_settable(
    AudioServerPlugInDriverRef in_driver,
    AudioObjectID in_object_id,
    pid_t in_client_process_id,
    const AudioObjectPropertyAddress *in_address,
    Boolean *out_is_settable
  ) {
    if (in_address == nullptr || out_is_settable == nullptr) {
      return kAudioHardwareIllegalOperationError;
    }
    if (!lumax_has_property(in_driver, in_object_id, in_client_process_id, in_address)) {
      return kAudioHardwareUnknownPropertyError;
    }
    *out_is_settable = false;
    return kAudioHardwareNoError;
  }

  /**
   * @brief Return the byte size required for a property query.
   */
  OSStatus STDMETHODCALLTYPE lumax_get_property_data_size(
    AudioServerPlugInDriverRef in_driver,
    AudioObjectID in_object_id,
    pid_t in_client_process_id,
    const AudioObjectPropertyAddress *in_address,
    UInt32 in_qualifier_data_size,
    const void *in_qualifier_data,
    UInt32 *out_data_size
  ) {
    (void) in_driver;
    (void) in_client_process_id;
    if (in_address == nullptr || out_data_size == nullptr) {
      return kAudioHardwareIllegalOperationError;
    }

    switch (in_object_id) {
      case kLumaxObjectIDPlugIn:
        switch (in_address->mSelector) {
          case kAudioObjectPropertyBaseClass:
          case kAudioObjectPropertyClass:
            *out_data_size = sizeof(AudioClassID);
            return kAudioHardwareNoError;
          case kAudioObjectPropertyOwner:
          case kAudioPlugInPropertyTranslateUIDToDevice:
            *out_data_size = sizeof(AudioObjectID);
            return kAudioHardwareNoError;
          case kAudioObjectPropertyManufacturer:
          case kAudioPlugInPropertyResourceBundle:
            *out_data_size = sizeof(CFStringRef);
            return kAudioHardwareNoError;
          case kAudioObjectPropertyOwnedObjects:
            *out_data_size = (is_input_or_global_scope(in_address->mScope) &&
                              matches_class_qualifier(kAudioDeviceClassID, in_qualifier_data_size, in_qualifier_data)) ?
                               sizeof(AudioObjectID) :
                               0;
            return kAudioHardwareNoError;
          case kAudioPlugInPropertyDeviceList:
            *out_data_size = sizeof(AudioObjectID);
            return kAudioHardwareNoError;
          default:
            return kAudioHardwareUnknownPropertyError;
        }

      case kLumaxObjectIDDevice:
        switch (in_address->mSelector) {
          case kAudioObjectPropertyBaseClass:
          case kAudioObjectPropertyClass:
            *out_data_size = sizeof(AudioClassID);
            return kAudioHardwareNoError;
          case kAudioObjectPropertyOwner:
          case kAudioDevicePropertyRelatedDevices:
            *out_data_size = sizeof(AudioObjectID);
            return kAudioHardwareNoError;
          case kAudioObjectPropertyName:
          case kAudioObjectPropertyManufacturer:
          case kAudioDevicePropertyDeviceUID:
          case kAudioDevicePropertyModelUID:
            *out_data_size = sizeof(CFStringRef);
            return kAudioHardwareNoError;
          case kAudioObjectPropertyOwnedObjects:
            *out_data_size = (is_input_or_global_scope(in_address->mScope) &&
                              matches_class_qualifier(kAudioStreamClassID, in_qualifier_data_size, in_qualifier_data)) ?
                               sizeof(AudioObjectID) :
                               0;
            return kAudioHardwareNoError;
          case kAudioDevicePropertyStreams:
            *out_data_size = is_input_or_global_scope(in_address->mScope) ? sizeof(AudioObjectID) : 0;
            return kAudioHardwareNoError;
          case kAudioObjectPropertyControlList:
            *out_data_size = 0;
            return kAudioHardwareNoError;
          case kAudioDevicePropertyTransportType:
          case kAudioDevicePropertyClockDomain:
          case kAudioDevicePropertyDeviceIsAlive:
          case kAudioDevicePropertyDeviceIsRunning:
          case kAudioDevicePropertyDeviceCanBeDefaultDevice:
          case kAudioDevicePropertyDeviceCanBeDefaultSystemDevice:
          case kAudioDevicePropertyLatency:
          case kAudioDevicePropertySafetyOffset:
          case kAudioDevicePropertyIsHidden:
          case kAudioDevicePropertyZeroTimeStampPeriod:
            *out_data_size = sizeof(UInt32);
            return kAudioHardwareNoError;
          case kAudioDevicePropertyNominalSampleRate:
            *out_data_size = sizeof(Float64);
            return kAudioHardwareNoError;
          case kAudioDevicePropertyAvailableNominalSampleRates:
            *out_data_size = sizeof(AudioValueRange);
            return kAudioHardwareNoError;
          case kAudioDevicePropertyPreferredChannelsForStereo:
            *out_data_size = 2 * sizeof(UInt32);
            return kAudioHardwareNoError;
          case kAudioDevicePropertyPreferredChannelLayout:
            *out_data_size = static_cast<UInt32>(offsetof(AudioChannelLayout, mChannelDescriptions));
            return kAudioHardwareNoError;
          default:
            return kAudioHardwareUnknownPropertyError;
        }

      case kLumaxObjectIDInputStream:
        switch (in_address->mSelector) {
          case kAudioObjectPropertyBaseClass:
          case kAudioObjectPropertyClass:
            *out_data_size = sizeof(AudioClassID);
            return kAudioHardwareNoError;
          case kAudioObjectPropertyOwner:
            *out_data_size = sizeof(AudioObjectID);
            return kAudioHardwareNoError;
          case kAudioObjectPropertyOwnedObjects:
            *out_data_size = 0;
            return kAudioHardwareNoError;
          case kAudioStreamPropertyIsActive:
          case kAudioStreamPropertyDirection:
          case kAudioStreamPropertyTerminalType:
          case kAudioStreamPropertyStartingChannel:
          case kAudioStreamPropertyLatency:
            *out_data_size = sizeof(UInt32);
            return kAudioHardwareNoError;
          case kAudioStreamPropertyVirtualFormat:
          case kAudioStreamPropertyPhysicalFormat:
            *out_data_size = sizeof(AudioStreamBasicDescription);
            return kAudioHardwareNoError;
          case kAudioStreamPropertyAvailableVirtualFormats:
          case kAudioStreamPropertyAvailablePhysicalFormats:
            *out_data_size = sizeof(AudioStreamRangedDescription);
            return kAudioHardwareNoError;
          default:
            return kAudioHardwareUnknownPropertyError;
        }

      default:
        return kAudioHardwareBadObjectError;
    }
  }

  /**
   * @brief Read property data for the plug-in, device, or input stream object.
   */
  OSStatus STDMETHODCALLTYPE lumax_get_property_data(
    AudioServerPlugInDriverRef in_driver,
    AudioObjectID in_object_id,
    pid_t in_client_process_id,
    const AudioObjectPropertyAddress *in_address,
    UInt32 in_qualifier_data_size,
    const void *in_qualifier_data,
    UInt32 in_data_size,
    UInt32 *out_data_size,
    void *out_data
  ) {
    (void) in_driver;
    (void) in_client_process_id;
    if (in_address == nullptr || out_data_size == nullptr || out_data == nullptr) {
      return kAudioHardwareIllegalOperationError;
    }

    UInt32 required_size = 0;
    const OSStatus status = lumax_get_property_data_size(
      in_driver,
      in_object_id,
      in_client_process_id,
      in_address,
      in_qualifier_data_size,
      in_qualifier_data,
      &required_size
    );
    if (status != kAudioHardwareNoError) {
      return status;
    }
    if (in_data_size < required_size) {
      return kAudioHardwareBadPropertySizeError;
    }
    *out_data_size = required_size;
    if (required_size == 0) {
      return kAudioHardwareNoError;
    }

    switch (in_object_id) {
      case kLumaxObjectIDPlugIn:
        switch (in_address->mSelector) {
          case kAudioObjectPropertyBaseClass:
            *static_cast<AudioClassID *>(out_data) = kAudioObjectClassID;
            return kAudioHardwareNoError;
          case kAudioObjectPropertyClass:
            *static_cast<AudioClassID *>(out_data) = kAudioPlugInClassID;
            return kAudioHardwareNoError;
          case kAudioObjectPropertyOwner:
            *static_cast<AudioObjectID *>(out_data) = kAudioObjectUnknown;
            return kAudioHardwareNoError;
          case kAudioObjectPropertyManufacturer:
            *static_cast<CFStringRef *>(out_data) = static_cast<CFStringRef>(CFRetain(CFSTR("Lumax")));
            return kAudioHardwareNoError;
          case kAudioObjectPropertyOwnedObjects:
          case kAudioPlugInPropertyDeviceList:
            *static_cast<AudioObjectID *>(out_data) = kLumaxObjectIDDevice;
            return kAudioHardwareNoError;
          case kAudioPlugInPropertyTranslateUIDToDevice:
            {
              if (in_qualifier_data_size < sizeof(CFStringRef) || in_qualifier_data == nullptr) {
                return kAudioHardwareBadPropertySizeError;
              }
              const CFStringRef uid = *static_cast<const CFStringRef *>(in_qualifier_data);
              *static_cast<AudioObjectID *>(out_data) =
                (uid != nullptr && CFEqual(uid, CFSTR("LumaxVirtualMicUID"))) ? kLumaxObjectIDDevice : static_cast<AudioObjectID>(kAudioObjectUnknown);
              return kAudioHardwareNoError;
            }
          case kAudioPlugInPropertyResourceBundle:
            *static_cast<CFStringRef *>(out_data) = static_cast<CFStringRef>(CFRetain(CFSTR("")));
            return kAudioHardwareNoError;
          default:
            return kAudioHardwareUnknownPropertyError;
        }

      case kLumaxObjectIDDevice:
        switch (in_address->mSelector) {
          case kAudioObjectPropertyBaseClass:
            *static_cast<AudioClassID *>(out_data) = kAudioObjectClassID;
            return kAudioHardwareNoError;
          case kAudioObjectPropertyClass:
            *static_cast<AudioClassID *>(out_data) = kAudioDeviceClassID;
            return kAudioHardwareNoError;
          case kAudioObjectPropertyOwner:
            *static_cast<AudioObjectID *>(out_data) = kLumaxObjectIDPlugIn;
            return kAudioHardwareNoError;
          case kAudioObjectPropertyName:
            *static_cast<CFStringRef *>(out_data) = static_cast<CFStringRef>(CFRetain(CFSTR("Lumax Virtual Microphone")));
            return kAudioHardwareNoError;
          case kAudioObjectPropertyManufacturer:
            *static_cast<CFStringRef *>(out_data) = static_cast<CFStringRef>(CFRetain(CFSTR("Lumax")));
            return kAudioHardwareNoError;
          case kAudioObjectPropertyOwnedObjects:
          case kAudioDevicePropertyStreams:
            *static_cast<AudioObjectID *>(out_data) = kLumaxObjectIDInputStream;
            return kAudioHardwareNoError;
          case kAudioDevicePropertyDeviceUID:
            *static_cast<CFStringRef *>(out_data) = static_cast<CFStringRef>(CFRetain(CFSTR("LumaxVirtualMicUID")));
            return kAudioHardwareNoError;
          case kAudioDevicePropertyModelUID:
            *static_cast<CFStringRef *>(out_data) = static_cast<CFStringRef>(CFRetain(CFSTR("LumaxVirtualMicModelUID")));
            return kAudioHardwareNoError;
          case kAudioDevicePropertyTransportType:
            *static_cast<UInt32 *>(out_data) = kAudioDeviceTransportTypeVirtual;
            return kAudioHardwareNoError;
          case kAudioDevicePropertyRelatedDevices:
            *static_cast<AudioObjectID *>(out_data) = kLumaxObjectIDDevice;
            return kAudioHardwareNoError;
          case kAudioDevicePropertyClockDomain:
          case kAudioDevicePropertyLatency:
          case kAudioDevicePropertySafetyOffset:
          case kAudioDevicePropertyIsHidden:
            *static_cast<UInt32 *>(out_data) = 0;
            return kAudioHardwareNoError;
          case kAudioDevicePropertyDeviceIsAlive:
            *static_cast<UInt32 *>(out_data) = 1;
            return kAudioHardwareNoError;
          case kAudioDevicePropertyDeviceIsRunning:
            *static_cast<UInt32 *>(out_data) = g_io_client_count.load(std::memory_order_acquire) > 0 ? 1U : 0U;
            return kAudioHardwareNoError;
          case kAudioDevicePropertyDeviceCanBeDefaultDevice:
          case kAudioDevicePropertyDeviceCanBeDefaultSystemDevice:
            *static_cast<UInt32 *>(out_data) = (in_address->mScope == kAudioObjectPropertyScopeInput) ? 1U : 0U;
            return kAudioHardwareNoError;
          case kAudioDevicePropertyZeroTimeStampPeriod:
            *static_cast<UInt32 *>(out_data) = kLumaxZeroTimeStampPeriod;
            return kAudioHardwareNoError;
          case kAudioDevicePropertyNominalSampleRate:
            *static_cast<Float64 *>(out_data) = kLumaxSampleRate;
            return kAudioHardwareNoError;
          case kAudioDevicePropertyAvailableNominalSampleRates:
            {
              auto *range = static_cast<AudioValueRange *>(out_data);
              range->mMinimum = kLumaxSampleRate;
              range->mMaximum = kLumaxSampleRate;
              return kAudioHardwareNoError;
            }
          case kAudioDevicePropertyPreferredChannelsForStereo:
            {
              auto *channels = static_cast<UInt32 *>(out_data);
              channels[0] = 1;
              channels[1] = 1;
              return kAudioHardwareNoError;
            }
          case kAudioDevicePropertyPreferredChannelLayout:
            {
              auto *layout = static_cast<AudioChannelLayout *>(out_data);
              std::memset(layout, 0, required_size);
              layout->mChannelLayoutTag = kAudioChannelLayoutTag_Mono;
              return kAudioHardwareNoError;
            }
          default:
            return kAudioHardwareUnknownPropertyError;
        }

      case kLumaxObjectIDInputStream:
        switch (in_address->mSelector) {
          case kAudioObjectPropertyBaseClass:
            *static_cast<AudioClassID *>(out_data) = kAudioObjectClassID;
            return kAudioHardwareNoError;
          case kAudioObjectPropertyClass:
            *static_cast<AudioClassID *>(out_data) = kAudioStreamClassID;
            return kAudioHardwareNoError;
          case kAudioObjectPropertyOwner:
            *static_cast<AudioObjectID *>(out_data) = kLumaxObjectIDDevice;
            return kAudioHardwareNoError;
          case kAudioStreamPropertyIsActive:
          case kAudioStreamPropertyDirection:
          case kAudioStreamPropertyStartingChannel:
            *static_cast<UInt32 *>(out_data) = 1;
            return kAudioHardwareNoError;
          case kAudioStreamPropertyTerminalType:
            *static_cast<UInt32 *>(out_data) = kAudioStreamTerminalTypeMicrophone;
            return kAudioHardwareNoError;
          case kAudioStreamPropertyLatency:
            *static_cast<UInt32 *>(out_data) = 0;
            return kAudioHardwareNoError;
          case kAudioStreamPropertyVirtualFormat:
          case kAudioStreamPropertyPhysicalFormat:
            fill_stream_asbd(static_cast<AudioStreamBasicDescription *>(out_data));
            return kAudioHardwareNoError;
          case kAudioStreamPropertyAvailableVirtualFormats:
          case kAudioStreamPropertyAvailablePhysicalFormats:
            {
              auto *ranged = static_cast<AudioStreamRangedDescription *>(out_data);
              fill_stream_asbd(&ranged->mFormat);
              ranged->mSampleRateRange.mMinimum = kLumaxSampleRate;
              ranged->mSampleRateRange.mMaximum = kLumaxSampleRate;
              return kAudioHardwareNoError;
            }
          default:
            return kAudioHardwareUnknownPropertyError;
        }

      default:
        return kAudioHardwareBadObjectError;
    }
  }

  /**
   * @brief Reject property writes (all properties are read-only).
   */
  OSStatus STDMETHODCALLTYPE lumax_set_property_data(
    AudioServerPlugInDriverRef in_driver,
    AudioObjectID in_object_id,
    pid_t in_client_process_id,
    const AudioObjectPropertyAddress *in_address,
    UInt32 in_qualifier_data_size,
    const void *in_qualifier_data,
    UInt32 in_data_size,
    const void *in_data
  ) {
    (void) in_qualifier_data_size;
    (void) in_qualifier_data;
    (void) in_data_size;
    (void) in_data;
    if (in_address == nullptr) {
      return kAudioHardwareIllegalOperationError;
    }
    if (!lumax_has_property(in_driver, in_object_id, in_client_process_id, in_address)) {
      return kAudioHardwareUnknownPropertyError;
    }
    return kAudioHardwareUnsupportedOperationError;
  }

  /**
   * @brief Start IO on the virtual microphone device, map shared memory if needed, and anchor the sample clock.
   */
  OSStatus STDMETHODCALLTYPE lumax_start_io(AudioServerPlugInDriverRef in_driver, AudioObjectID in_device_object_id, UInt32 in_client_id) {
    (void) in_driver;
    (void) in_client_id;
    if (in_device_object_id != kLumaxObjectIDDevice) {
      return kAudioHardwareBadObjectError;
    }
    if (g_io_client_count.fetch_add(1, std::memory_order_acq_rel) == 0) {
      g_anchor_host_time.store(mach_absolute_time(), std::memory_order_release);
      try_map_shm(true);
      g_servo_reader.reset();
    } else if (g_shm.load(std::memory_order_acquire) == nullptr) {
      try_map_shm(false);
    }
    return kAudioHardwareNoError;
  }

  /**
   * @brief Stop IO on the virtual microphone device.
   */
  OSStatus STDMETHODCALLTYPE lumax_stop_io(AudioServerPlugInDriverRef in_driver, AudioObjectID in_device_object_id, UInt32 in_client_id) {
    (void) in_driver;
    (void) in_client_id;
    if (in_device_object_id != kLumaxObjectIDDevice) {
      return kAudioHardwareBadObjectError;
    }
    std::uint_fast32_t prev = g_io_client_count.load(std::memory_order_acquire);
    while (prev > 0 && !g_io_client_count.compare_exchange_weak(prev, prev - 1, std::memory_order_acq_rel)) {
    }
    return kAudioHardwareNoError;
  }

  /**
   * @brief Provide a real-time monotonic zero-timestamp mapping sample time to mach_absolute_time().
   */
  OSStatus STDMETHODCALLTYPE lumax_get_zero_timestamp(
    AudioServerPlugInDriverRef in_driver,
    AudioObjectID in_device_object_id,
    UInt32 in_client_id,
    Float64 *out_sample_time,
    UInt64 *out_host_time,
    UInt64 *out_seed
  ) {
    (void) in_driver;
    (void) in_client_id;
    if (in_device_object_id != kLumaxObjectIDDevice) {
      return kAudioHardwareBadObjectError;
    }
    if (out_sample_time == nullptr || out_host_time == nullptr || out_seed == nullptr) {
      return kAudioHardwareIllegalOperationError;
    }

    const std::uint64_t anchor = g_anchor_host_time.load(std::memory_order_acquire);
    const std::uint64_t now = mach_absolute_time();
    const Float64 elapsed_frames = (now >= anchor && g_host_ticks_per_frame > 0.0) ? (static_cast<Float64>(now - anchor) / g_host_ticks_per_frame) : 0.0;
    const auto period_index = static_cast<std::uint64_t>(std::floor(elapsed_frames / static_cast<Float64>(kLumaxZeroTimeStampPeriod)));
    const Float64 sample_time = static_cast<Float64>(period_index * kLumaxZeroTimeStampPeriod);

    *out_sample_time = sample_time;
    *out_host_time = anchor + static_cast<std::uint64_t>(sample_time * g_host_ticks_per_frame);
    *out_seed = 1;
    return kAudioHardwareNoError;
  }

  /**
   * @brief Advertise that the plug-in handles ReadInput operations in place.
   */
  OSStatus STDMETHODCALLTYPE lumax_will_do_io_operation(
    AudioServerPlugInDriverRef in_driver,
    AudioObjectID in_device_object_id,
    UInt32 in_client_id,
    UInt32 in_operation_id,
    Boolean *out_will_do,
    Boolean *out_will_do_in_place
  ) {
    (void) in_driver;
    (void) in_client_id;
    if (in_device_object_id != kLumaxObjectIDDevice) {
      return kAudioHardwareBadObjectError;
    }
    if (out_will_do == nullptr || out_will_do_in_place == nullptr) {
      return kAudioHardwareIllegalOperationError;
    }
    *out_will_do = (in_operation_id == kAudioServerPlugInIOOperationReadInput);
    *out_will_do_in_place = true;
    return kAudioHardwareNoError;
  }

  /**
   * @brief Begin an IO cycle on the real-time thread.
   */
  OSStatus STDMETHODCALLTYPE lumax_begin_io_operation(
    AudioServerPlugInDriverRef in_driver,
    AudioObjectID in_device_object_id,
    UInt32 in_client_id,
    UInt32 in_operation_id,
    UInt32 in_io_buffer_frame_size,
    const AudioServerPlugInIOCycleInfo *in_io_cycle_info
  ) {
    (void) in_driver;
    (void) in_client_id;
    (void) in_operation_id;
    (void) in_io_buffer_frame_size;
    (void) in_io_cycle_info;
    if (in_device_object_id != kLumaxObjectIDDevice) {
      return kAudioHardwareBadObjectError;
    }
    return kAudioHardwareNoError;
  }

  /**
   * @brief Perform real-time ReadInput IO by reading resampled PCM from shared memory or zero-filling silence.
   */
  OSStatus STDMETHODCALLTYPE lumax_do_io_operation(
    AudioServerPlugInDriverRef in_driver,
    AudioObjectID in_device_object_id,
    AudioObjectID in_stream_object_id,
    UInt32 in_client_id,
    UInt32 in_operation_id,
    UInt32 in_io_buffer_frame_size,
    const AudioServerPlugInIOCycleInfo *in_io_cycle_info,
    void *io_main_buffer,
    void *io_secondary_buffer
  ) {
    (void) in_driver;
    (void) in_stream_object_id;
    (void) in_client_id;
    (void) in_io_cycle_info;
    (void) io_secondary_buffer;
    if (in_device_object_id != kLumaxObjectIDDevice) {
      return kAudioHardwareBadObjectError;
    }
    if (in_operation_id == kAudioServerPlugInIOOperationReadInput && io_main_buffer != nullptr) {
      auto *out_buf = static_cast<float *>(io_main_buffer);
      const auto frame_count = static_cast<std::size_t>(in_io_buffer_frame_size);
      auto *shm = g_shm.load(std::memory_order_acquire);
      if (shm != nullptr && shm->magic == platf::macos::mic_shm::k_shm_magic && shm->version == platf::macos::mic_shm::k_shm_version) {
        g_servo_reader.read(shm->ring, std::span<float> {out_buf, frame_count});
      } else {
        std::memset(out_buf, 0, frame_count * sizeof(float));
      }
    }
    return kAudioHardwareNoError;
  }

  /**
   * @brief End an IO cycle on the real-time thread.
   */
  OSStatus STDMETHODCALLTYPE lumax_end_io_operation(
    AudioServerPlugInDriverRef in_driver,
    AudioObjectID in_device_object_id,
    UInt32 in_client_id,
    UInt32 in_operation_id,
    UInt32 in_io_buffer_frame_size,
    const AudioServerPlugInIOCycleInfo *in_io_cycle_info
  ) {
    (void) in_driver;
    (void) in_client_id;
    (void) in_operation_id;
    (void) in_io_buffer_frame_size;
    (void) in_io_cycle_info;
    if (in_device_object_id != kLumaxObjectIDDevice) {
      return kAudioHardwareBadObjectError;
    }
    return kAudioHardwareNoError;
  }

  AudioServerPlugInDriverInterface g_driver_interface = {
    nullptr,  ///< Reserved COM vtable slot.
    lumax_query_interface,
    lumax_add_ref,
    lumax_release,
    lumax_initialize,
    lumax_create_device,
    lumax_destroy_device,
    lumax_add_device_client,
    lumax_remove_device_client,
    lumax_perform_device_configuration_change,
    lumax_abort_device_configuration_change,
    lumax_has_property,
    lumax_is_property_settable,
    lumax_get_property_data_size,
    lumax_get_property_data,
    lumax_set_property_data,
    lumax_start_io,
    lumax_stop_io,
    lumax_get_zero_timestamp,
    lumax_will_do_io_operation,
    lumax_begin_io_operation,
    lumax_do_io_operation,
    lumax_end_io_operation,
  };

}  // namespace

/**
 * @brief CFPlugIn factory entry point exported for coreaudiod.
 * @param in_allocator CFAllocatorRef (unused).
 * @param in_requested_type_uuid Must match kAudioServerPlugInTypeUUID.
 * @return AudioServerPlugInDriverRef on match, or nullptr.
 */
extern "C" __attribute__((visibility("default"))) void *LumaxMicFactory(CFAllocatorRef in_allocator, CFUUIDRef in_requested_type_uuid) {
  (void) in_allocator;
  if (in_requested_type_uuid != nullptr && CFEqual(in_requested_type_uuid, kAudioServerPlugInTypeUUID)) {
    return &g_driver_interface_ptr;
  }
  return nullptr;
}
