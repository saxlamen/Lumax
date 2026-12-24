/**
 * @file tests/unit/platform/macos/test_virtual_mic.mm
 * @brief Unit tests for the macOS virtual microphone POSIX shared-memory bridge.
 */

#ifdef __APPLE__
  // test includes
  #include "../../../tests_common.h"

  // standard includes
  #include <algorithm>
  #include <array>
  #include <atomic>
  #include <cmath>
  #include <cstddef>
  #include <cstdint>
  #include <fcntl.h>
  #include <filesystem>
  #include <format>
  #include <fstream>
  #include <string>
  #include <sys/mman.h>
  #include <sys/stat.h>
  #include <unistd.h>
  #include <vector>

  // lib includes
  #include <opus/opus.h>

  // local includes
  #include "src/mic_stream.h"
  #include "src/platform/macos/mic_ring.h"
  #include "src/platform/macos/virtual_mic.h"

namespace {
  namespace mr = platf::macos::mic_ring;
  using platf::macos::k_driver_bundle_path;
  using platf::macos::k_shm_magic;
  using platf::macos::k_shm_name;
  using platf::macos::k_shm_version;
  using platf::macos::shm_layout_t;
  using platf::macos::virtual_mic_t;

  std::atomic<std::uint32_t> g_test_shm_seq {0};  ///< Monotonic counter to keep test shm names unique.

  /**
   * @brief Build a unique POSIX shared-memory name within macOS's 31-byte PSHMNAMLEN limit.
   *
   * @return Unique shared-memory name for one test case.
   */
  std::string make_test_shm_name() {
    const auto seq = g_test_shm_seq.fetch_add(1, std::memory_order_relaxed);
    return std::format("/lmic_t_{}_{}", static_cast<long>(::getpid()), seq);
  }

  /**
   * @brief RAII helper that unlinks a test POSIX shared-memory object on scope exit.
   */
  struct shm_unlink_guard_t {
    std::string name;  ///< Shared-memory object name to unlink.

    /**
     * @brief Unlink any stale segment before the test begins.
     *
     * @param shm_name Shared-memory object name.
     */
    explicit shm_unlink_guard_t(std::string shm_name):
        name(std::move(shm_name)) {
      ::shm_unlink(name.c_str());
    }

    ~shm_unlink_guard_t() {
      ::shm_unlink(name.c_str());
    }
  };

  /**
   * @brief RAII helper that opens a peer O_RDWR mmap view of a shared-memory segment, simulating coreaudiod.
   */
  struct peer_shm_mapping_t {
    shm_layout_t *layout {nullptr};  ///< Mapped shared-memory layout.
    mode_t mode {0};  ///< File mode bits reported by `fstat`.

    /**
     * @brief Open and map an existing POSIX shared-memory segment.
     *
     * @param shm_name Shared-memory object name.
     * @return True if `shm_open` and `mmap` succeeded.
     */
    bool open(const std::string &shm_name) {
      const int fd = ::shm_open(shm_name.c_str(), O_RDWR, 0);
      if (fd < 0) {
        return false;
      }

      struct stat st {};
      if (::fstat(fd, &st) == 0) {
        mode = st.st_mode & 0777;
      }

      void *mapped = ::mmap(nullptr, sizeof(shm_layout_t), PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
      ::close(fd);
      if (mapped == MAP_FAILED) {
        return false;
      }

      layout = static_cast<shm_layout_t *>(mapped);
      return true;
    }

    ~peer_shm_mapping_t() {
      if (layout != nullptr) {
        ::munmap(layout, sizeof(shm_layout_t));
        layout = nullptr;
      }
    }
  };

  std::uint32_t constexpr k_stale_magic = 0xDEADBEEFU;  ///< Magic value a test writes to prove which object a mapping still belongs to.

  /**
   * @brief Report whether a mapped layout passes the validation `LumaxMicDriver.mm` runs before reading.
   *
   * The plug-in is a separate bundle, so its check is mirrored here: a mapping whose magic or generation
   * differs is replaced at the next `StartIO`, which is what lets an upgraded host recover an install that
   * kept a mapping of a replaced object.
   *
   * @param layout Mapped shared-memory layout.
   * @return True when the magic and generation match this build.
   */
  bool mapping_is_current(const shm_layout_t &layout) {
    return layout.magic == k_shm_magic && layout.version == k_shm_version;
  }

  /**
   * @brief Create a world-readable POSIX shared-memory object of a requested size.
   *
   * The umask is cleared for the same reason `virtual_mic_t::start()` clears it, because `fchmod` on a
   * POSIX shm descriptor fails with `EINVAL` on macOS.
   *
   * @param shm_name Shared-memory object name.
   * @param size Requested object size in bytes.
   * @return Zero on success, or non-zero when `shm_open` or `ftruncate` failed.
   */
  int create_world_readable_shm(const std::string &shm_name, off_t size) {
    const mode_t prev_umask = ::umask(0);
    const int fd = ::shm_open(shm_name.c_str(), O_CREAT | O_RDWR, 0666);
    ::umask(prev_umask);

    if (fd < 0) {
      return -1;
    }

    const int result = ::ftruncate(fd, size);
    ::close(fd);
    return result;
  }

  /**
   * @brief Encode mono 48 kHz PCM into a 12-byte-header client microphone datagram.
   *
   * @param pcm Mono 48 kHz signed 16-bit samples.
   * @param seq Packet sequence number.
   * @param timestamp_ms Packet timestamp in milliseconds.
   * @return Complete client microphone datagram bytes, or empty on encoder failure.
   */
  std::vector<std::uint8_t> make_mic_datagram(const std::vector<std::int16_t> &pcm, std::uint16_t seq, std::uint32_t timestamp_ms) {
    int err = OPUS_OK;
    OpusEncoder *encoder = opus_encoder_create(static_cast<opus_int32>(mic_stream::sample_rate), 1, OPUS_APPLICATION_VOIP, &err);
    if (!encoder || err != OPUS_OK) {
      if (encoder) {
        opus_encoder_destroy(encoder);
      }
      return {};
    }

    opus_encoder_ctl(encoder, OPUS_SET_BITRATE(64000));
    std::vector<std::uint8_t> datagram(mic_stream::header_size + 4000);
    const int encoded_bytes = opus_encode(
      encoder,
      pcm.data(),
      static_cast<int>(pcm.size()),
      datagram.data() + mic_stream::header_size,
      4000
    );
    opus_encoder_destroy(encoder);
    if (encoded_bytes <= 0) {
      return {};
    }
    datagram.resize(mic_stream::header_size + static_cast<std::size_t>(encoded_bytes));

    // Little-endian 12-byte header: flags(1), packetType(1), sequenceNumber(2), timestamp_ms(4), ssrc(4).
    datagram[0] = 0;
    datagram[1] = mic_stream::packet_type;
    datagram[2] = static_cast<std::uint8_t>(seq & 0xFFU);
    datagram[3] = static_cast<std::uint8_t>((seq >> 8) & 0xFFU);
    datagram[4] = static_cast<std::uint8_t>(timestamp_ms & 0xFFU);
    datagram[5] = static_cast<std::uint8_t>((timestamp_ms >> 8) & 0xFFU);
    datagram[6] = static_cast<std::uint8_t>((timestamp_ms >> 16) & 0xFFU);
    datagram[7] = static_cast<std::uint8_t>((timestamp_ms >> 24) & 0xFFU);
    datagram[8] = 0x11;
    datagram[9] = 0x22;
    datagram[10] = 0x33;
    datagram[11] = 0x44;
    return datagram;
  }
}  // namespace

TEST(VirtualMicTests, SharedMemoryLayoutAndConstantsMatchSpec) {
  EXPECT_STREQ(k_shm_name, "/lumax_mic_v1");
  EXPECT_EQ(k_shm_magic, 0x4C4D4943U);
  // The plug-in remaps when this generation differs, so it has to move with the ring version and with the
  // bundled driver's `CFBundleVersion`, which is what makes Lumax offer the driver update.
  EXPECT_EQ(k_shm_version, 2U);
  EXPECT_EQ(mr::shm_version, 2U);
  EXPECT_TRUE(std::is_standard_layout_v<shm_layout_t>);
  EXPECT_EQ(offsetof(shm_layout_t, magic), 0u);
  EXPECT_EQ(offsetof(shm_layout_t, version), sizeof(std::uint32_t));
  EXPECT_GE(sizeof(shm_layout_t), sizeof(std::uint32_t) * 2 + sizeof(mr::ring_buffer_t));
}

TEST(VirtualMicTests, StartCreatesWorldReadableSharedMemoryAndInitializesRing) {
  const std::string shm_name = make_test_shm_name();
  shm_unlink_guard_t guard(shm_name);

  // Restrict umask to verify fchmod(fd, 0666) still grants world read/write for _coreaudiod.
  const mode_t old_umask = ::umask(0077);
  virtual_mic_t mic(shm_name);
  const bool started = mic.start();
  ::umask(old_umask);

  ASSERT_TRUE(started);
  EXPECT_TRUE(mic.is_started());
  EXPECT_EQ(mic.shm_name(), shm_name);
  ASSERT_NE(mic.layout(), nullptr);
  EXPECT_EQ(mic.layout()->magic, k_shm_magic);
  EXPECT_EQ(mic.layout()->version, k_shm_version);
  EXPECT_EQ(mic.layout()->ring.magic, mr::shm_magic);
  EXPECT_EQ(mic.layout()->ring.version, mr::shm_version);
  EXPECT_EQ(mic.layout()->ring.active.load(std::memory_order_acquire), 0u);
  EXPECT_EQ(mic.layout()->ring.available(), 0u);

  peer_shm_mapping_t peer;
  ASSERT_TRUE(peer.open(shm_name));
  EXPECT_EQ(peer.mode, 0666);
  EXPECT_EQ(peer.layout->magic, k_shm_magic);
  EXPECT_EQ(peer.layout->version, k_shm_version);

  // Calling start() again while started is idempotent.
  EXPECT_TRUE(mic.start());
}

TEST(VirtualMicTests, OnMicFrameAndServoReaderRoundtripAcrossSharedMapping) {
  const std::string shm_name = make_test_shm_name();
  shm_unlink_guard_t guard(shm_name);

  virtual_mic_t mic(shm_name);
  ASSERT_TRUE(mic.start());

  peer_shm_mapping_t peer;
  ASSERT_TRUE(peer.open(shm_name));

  // Write exactly target_level (960) samples so servo rate is 1.0 (1:1 passthrough).
  std::vector<std::int16_t> samples(mr::target_level, 0);
  samples[0] = -32768;
  samples[1] = 0;
  samples[2] = 16384;
  samples[3] = -16384;
  samples[4] = 32767;

  mic.on_mic_frame(samples);

  EXPECT_EQ(peer.layout->ring.active.load(std::memory_order_acquire), 1u);
  EXPECT_EQ(peer.layout->ring.available(), mr::target_level);

  mr::servo_reader_t reader;
  std::array<float, 5> out {};
  const auto result = reader.read(peer.layout->ring, out);

  EXPECT_EQ(result.valid_frames, 5u);
  EXPECT_EQ(result.silence_frames, 0u);
  EXPECT_DOUBLE_EQ(result.rate, 1.0);
  EXPECT_FLOAT_EQ(out[0], -1.0f);
  EXPECT_FLOAT_EQ(out[1], 0.0f);
  EXPECT_FLOAT_EQ(out[2], 0.5f);
  EXPECT_FLOAT_EQ(out[3], -0.5f);
  EXPECT_NEAR(out[4], 32767.0f / 32768.0f, 1e-6f);
  EXPECT_EQ(mic.layout()->ring.available(), mr::target_level - 5);
}

TEST(VirtualMicTests, SetActiveFalseOutputsSilenceAndOnMicFrameReactivates) {
  const std::string shm_name = make_test_shm_name();
  shm_unlink_guard_t guard(shm_name);

  virtual_mic_t mic(shm_name);
  ASSERT_TRUE(mic.start());

  peer_shm_mapping_t peer;
  ASSERT_TRUE(peer.open(shm_name));

  std::vector<std::int16_t> samples(mr::target_level, 8192);
  mic.on_mic_frame(samples);
  EXPECT_EQ(peer.layout->ring.active.load(std::memory_order_acquire), 1u);

  mic.set_active(false);
  EXPECT_EQ(peer.layout->ring.active.load(std::memory_order_acquire), 0u);

  mr::servo_reader_t reader;
  std::array<float, 64> out {};
  out.fill(0.5f);
  const auto silent_result = reader.read(peer.layout->ring, out);

  EXPECT_EQ(silent_result.valid_frames, 0u);
  EXPECT_EQ(silent_result.silence_frames, out.size());
  EXPECT_TRUE(std::all_of(out.begin(), out.end(), [](float v) {
    return v == 0.0f;
  }));

  // A subsequent broadcast must not begin with unread audio from the old one.
  ASSERT_EQ(peer.layout->ring.available(), 0u);
  std::fill(samples.begin(), samples.end(), -8192);
  mic.on_mic_frame(samples);
  EXPECT_EQ(peer.layout->ring.active.load(std::memory_order_acquire), 1u);
  ASSERT_EQ(reader.read(peer.layout->ring, out).valid_frames, out.size());
  EXPECT_TRUE(std::all_of(out.begin(), out.end(), [](float value) {
    return value == -0.25f;
  }));
}

TEST(VirtualMicTests, StopClearsIndicesDeactivatesAndIsIdempotent) {
  const std::string shm_name = make_test_shm_name();
  shm_unlink_guard_t guard(shm_name);

  virtual_mic_t mic(shm_name);
  ASSERT_TRUE(mic.start());

  peer_shm_mapping_t peer;
  ASSERT_TRUE(peer.open(shm_name));

  std::vector<std::int16_t> samples(mr::target_level, 4096);
  mic.on_mic_frame(samples);
  EXPECT_GT(peer.layout->ring.write_index.load(std::memory_order_acquire), 0u);

  mic.stop();
  EXPECT_FALSE(mic.is_started());
  EXPECT_EQ(mic.layout(), nullptr);
  EXPECT_EQ(peer.layout->ring.active.load(std::memory_order_acquire), 0u);
  EXPECT_EQ(peer.layout->ring.write_index.load(std::memory_order_acquire), 0u);
  EXPECT_EQ(peer.layout->ring.read_index.load(std::memory_order_acquire), 0u);

  // Repeated stop() and calls while stopped must be safe no-ops.
  mic.stop();
  mic.set_active(true);
  mic.on_mic_frame(samples);
  EXPECT_FALSE(mic.is_started());
}

TEST(VirtualMicTests, StartReopensExistingSharedMemoryWithoutEInval) {
  const std::string shm_name = make_test_shm_name();
  shm_unlink_guard_t guard(shm_name);

  {
    virtual_mic_t first(shm_name);
    ASSERT_TRUE(first.start());
    std::vector<std::int16_t> samples(mr::target_level, 2048);
    first.on_mic_frame(samples);
    first.stop();
  }

  // On macOS, calling ftruncate() on an already-sized POSIX shm object fails with EINVAL.
  // Re-opening the same shm segment across app restarts must succeed cleanly.
  virtual_mic_t second(shm_name);
  ASSERT_TRUE(second.start());
  EXPECT_TRUE(second.is_started());
  ASSERT_NE(second.layout(), nullptr);
  EXPECT_EQ(second.layout()->magic, k_shm_magic);
  EXPECT_EQ(second.layout()->version, k_shm_version);
}

TEST(VirtualMicTests, HostRestartKeepsExistingHalMappingConnected) {
  const std::string shm_name = make_test_shm_name();
  shm_unlink_guard_t guard(shm_name);
  peer_shm_mapping_t hal;
  mr::servo_reader_t reader;
  {
    virtual_mic_t first(shm_name);
    ASSERT_TRUE(first.start());
    ASSERT_TRUE(hal.open(shm_name));

    // Leave part of the first broadcast unread, as a running HAL reader might.
    std::vector<std::int16_t> previous(mr::target_level, -8192);
    first.on_mic_frame(previous);
    std::array<float, 64> prefix {};
    ASSERT_EQ(reader.read(hal.layout->ring, prefix).valid_frames, prefix.size());
    ASSERT_FLOAT_EQ(prefix.front(), -0.25f);
    ASSERT_GT(hal.layout->ring.available(), 0u);
    first.stop();
  }

  // The driver retains this view even across StopIO/StartIO if the header
  // remains valid. Successfully starting a new writer is not sufficient.
  virtual_mic_t next(shm_name);
  ASSERT_TRUE(next.start());
  std::vector<std::int16_t> samples(mr::target_level, 4096);
  next.on_mic_frame(samples);
  ASSERT_EQ(hal.layout->ring.active.load(std::memory_order_acquire), 1u);
  ASSERT_EQ(hal.layout->ring.available(), samples.size());
  std::vector<float> output(samples.size());
  const auto result = reader.read(hal.layout->ring, output);
  EXPECT_EQ(result.valid_frames, samples.size());
  EXPECT_TRUE(std::all_of(output.begin(), output.end(), [](float value) {
    return value == 0.125f;
  }));
  EXPECT_EQ(next.layout()->ring.available(), 0u);
}

TEST(VirtualMicTests, AStartedHostStampsItsGenerationSoAStaleMappingIsReplaced) {
  const std::string shm_name = make_test_shm_name();
  shm_unlink_guard_t guard(shm_name);

  ASSERT_EQ(create_world_readable_shm(shm_name, static_cast<off_t>(sizeof(shm_layout_t))), 0);

  // This view survives a host restart, and generation 1 is what an object written before the bump carries.
  peer_shm_mapping_t peer;
  ASSERT_TRUE(peer.open(shm_name));
  peer.layout->magic = k_shm_magic;
  peer.layout->version = k_shm_version - 1U;
  EXPECT_FALSE(mapping_is_current(*peer.layout));

  {
    virtual_mic_t mic(shm_name);
    ASSERT_TRUE(mic.start());
  }

  // The host stamps its own generation, so the plug-in replaces the mapping instead of serving silence.
  EXPECT_TRUE(mapping_is_current(*peer.layout));
  EXPECT_EQ(peer.layout->version, k_shm_version);
}

TEST(VirtualMicTests, StartReusesAnOversizedObjectAndReplacesOneSmallerThanTheLayout) {
  const std::string shm_name = make_test_shm_name();
  shm_unlink_guard_t guard(shm_name);

  // Darwin rounds a POSIX shm object up to a page multiple, so a healthy object can report a size that
  // is neither the layout nor its page-rounded size. Replacing it strands the plug-in on the old one.
  ASSERT_EQ(create_world_readable_shm(shm_name, static_cast<off_t>(sizeof(shm_layout_t)) + 20000), 0);

  peer_shm_mapping_t peer;
  ASSERT_TRUE(peer.open(shm_name));
  ASSERT_EQ(peer.mode, 0666u);
  peer.layout->magic = k_stale_magic;

  {
    virtual_mic_t mic(shm_name);
    ASSERT_TRUE(mic.start());
  }

  // The host wrote through the object the peer already holds rather than replacing it.
  EXPECT_EQ(peer.layout->magic, k_shm_magic);

  ::shm_unlink(shm_name.c_str());
  ASSERT_EQ(create_world_readable_shm(shm_name, 1024), 0);

  // macOS rejects an `mmap` longer than the object, so a single page cannot hold the layout at all.
  // This is the size the driver checks before it maps, and the case `start()` has to replace.
  peer_shm_mapping_t undersized;
  EXPECT_FALSE(undersized.open(shm_name));

  {
    virtual_mic_t mic(shm_name);
    ASSERT_TRUE(mic.start());
  }

  // The short object is gone, so the full layout maps and carries the header again.
  peer_shm_mapping_t replaced;
  ASSERT_TRUE(replaced.open(shm_name));
  EXPECT_EQ(replaced.layout->magic, k_shm_magic);
  EXPECT_EQ(replaced.layout->version, k_shm_version);
  EXPECT_EQ(replaced.mode, 0666u);
}

TEST(VirtualMicTests, IsDriverInstalledMatchesFilesystem) {
  std::error_code ec;
  const bool expected = std::filesystem::exists(k_driver_bundle_path, ec);
  EXPECT_EQ(virtual_mic_t::is_driver_installed(), expected);
}

TEST(VirtualMicTests, HostReceiverIntegrationDeliversDecodedFramesToVirtualMic) {
  const std::string shm_name = make_test_shm_name();
  shm_unlink_guard_t guard(shm_name);

  virtual_mic_t mic(shm_name);
  ASSERT_TRUE(mic.start());

  peer_shm_mapping_t peer;
  ASSERT_TRUE(peer.open(shm_name));

  auto &receiver = mic_stream::host_receiver();
  receiver.reset();
  receiver.set_consumer(&mic);

  // Generate one 20 ms 440 Hz sine wave frame at 48 kHz.
  std::vector<std::int16_t> tone(mic_stream::frame_samples);
  for (std::size_t i = 0; i < tone.size(); ++i) {
    const double phase = 2.0 * M_PI * 440.0 * static_cast<double>(i) / static_cast<double>(mic_stream::sample_rate);
    tone[i] = static_cast<std::int16_t>(std::round(0.5 * 32767.0 * std::sin(phase)));
  }

  const auto datagram = make_mic_datagram(tone, 1, 20);
  ASSERT_FALSE(datagram.empty());
  ASSERT_TRUE(receiver.ingest(datagram));
  // The jitter-buffer anchor sits two frames past the start, so delivery happens on the third tick.
  EXPECT_FALSE(receiver.run_playout());
  EXPECT_FALSE(receiver.run_playout());
  ASSERT_TRUE(receiver.run_playout());

  EXPECT_EQ(peer.layout->ring.active.load(std::memory_order_acquire), 1u);
  EXPECT_EQ(peer.layout->ring.available(), mic_stream::frame_samples);

  mr::servo_reader_t reader;
  std::vector<float> out(mic_stream::frame_samples, 0.0f);
  const auto result = reader.read(peer.layout->ring, out);
  EXPECT_EQ(result.valid_frames, mic_stream::frame_samples);
  EXPECT_EQ(result.silence_frames, 0u);
  EXPECT_TRUE(std::any_of(out.begin(), out.end(), [](float v) {
    return std::abs(v) > 0.01f;
  }));

  receiver.set_consumer(nullptr);
  receiver.reset();
}

namespace {
  /**
   * @brief Write a minimal driver bundle directory with `Contents/Info.plist` and binary payload.
   *
   * @param bundle_dir Root `.driver` bundle path.
   * @param bundle_version `CFBundleVersion` string to write into `Info.plist`.
   * @param binary_bytes Payload bytes to write into `Contents/MacOS/LumaxMic`.
   */
  void write_mock_driver_bundle(
    const std::filesystem::path &bundle_dir,
    const std::string &bundle_version,
    const std::string &binary_bytes
  ) {
    std::filesystem::create_directories(bundle_dir / "Contents" / "MacOS");
    {
      std::ofstream plist(bundle_dir / "Contents" / "Info.plist");
      plist << "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
               "<!DOCTYPE plist PUBLIC \"-//Apple//DTD PLIST 1.0//EN\" "
               "\"http://www.apple.com/DTDs/PropertyList-1.0.dtd\">\n"
               "<plist version=\"1.0\"><dict>\n"
               "  <key>CFBundleVersion</key><string>"
            << bundle_version << "</string>\n"
            << "</dict></plist>\n";
    }
    {
      std::ofstream bin(bundle_dir / "Contents" / "MacOS" / "LumaxMic", std::ios::binary);
      bin.write(binary_bytes.data(), static_cast<std::streamsize>(binary_bytes.size()));
    }
  }
}  // namespace

TEST(VirtualMicTests, BundledDriverPathReturnsEmptyOrExistingBundle) {
  const std::string path = platf::macos::bundled_driver_path();
  if (!path.empty()) {
    std::error_code ec;
    EXPECT_TRUE(std::filesystem::exists(path, ec));
  }
}

TEST(VirtualMicTests, DriverStateDetectsNotInstalledInstalledAndUpdateAvailable) {
  const std::filesystem::path temp_root =
    std::filesystem::temp_directory_path() / std::format("lumax_vmic_state_test_{}", static_cast<long>(::getpid()));
  std::filesystem::remove_all(temp_root);
  std::filesystem::create_directories(temp_root);

  const auto cleanup = [&temp_root]() {
    std::error_code ec;
    std::filesystem::remove_all(temp_root, ec);
  };

  const std::filesystem::path installed = temp_root / "installed" / "LumaxMic.driver";
  const std::filesystem::path bundled = temp_root / "bundled" / "LumaxMic.driver";

  // Not installed when target bundle is missing.
  write_mock_driver_bundle(bundled, "1", "abcd");
  EXPECT_EQ(
    platf::macos::driver_state_for_paths(installed.string(), bundled.string()),
    platf::macos::driver_state_e::not_installed
  );

  // Installed when CFBundleVersion and binary size match.
  write_mock_driver_bundle(installed, "1", "abcd");
  EXPECT_EQ(
    platf::macos::driver_state_for_paths(installed.string(), bundled.string()),
    platf::macos::driver_state_e::installed
  );

  // Installed when bundled path is absent (nothing to update to).
  EXPECT_EQ(
    platf::macos::driver_state_for_paths(installed.string(), ""),
    platf::macos::driver_state_e::installed
  );

  // Update available when CFBundleVersion differs.
  write_mock_driver_bundle(bundled, "2", "abcd");
  EXPECT_EQ(
    platf::macos::driver_state_for_paths(installed.string(), bundled.string()),
    platf::macos::driver_state_e::update_available
  );

  // Still installed when CFBundleVersion matches even if binary size differs (e.g. signing or SDK differences).
  write_mock_driver_bundle(bundled, "1", "abcdef");
  EXPECT_EQ(
    platf::macos::driver_state_for_paths(installed.string(), bundled.string()),
    platf::macos::driver_state_e::installed
  );

  cleanup();
}

TEST(VirtualMicTests, DriverStateMatchesIsDriverInstalled) {
  const auto state = platf::macos::driver_state();
  if (virtual_mic_t::is_driver_installed()) {
    EXPECT_NE(state, platf::macos::driver_state_e::not_installed);
  } else {
    EXPECT_EQ(state, platf::macos::driver_state_e::not_installed);
  }
}

TEST(VirtualMicTests, HostVirtualMicAndDeactivateAreSafe) {
  auto &vmic = platf::macos::host_virtual_mic();
  EXPECT_EQ(vmic.shm_name(), k_shm_name);
  platf::macos::deactivate_virtual_mic();
}

TEST(VirtualMicTests, ShouldPromptDriverUpdateOnlyWhenUpdateIsAvailable) {
  EXPECT_FALSE(platf::macos::should_prompt_driver_update(platf::macos::driver_state_e::not_installed));
  EXPECT_FALSE(platf::macos::should_prompt_driver_update(platf::macos::driver_state_e::installed));
  EXPECT_TRUE(platf::macos::should_prompt_driver_update(platf::macos::driver_state_e::update_available));
  platf::macos::check_and_prompt_driver_update();
}
#endif
