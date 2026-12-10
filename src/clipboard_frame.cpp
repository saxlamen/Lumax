/**
 * @file src/clipboard_frame.cpp
 * @brief Wire codec implementation for the clipboard sync control packet.
 */
// standard includes
#include <algorithm>
#include <cstring>

// local includes
#include "src/clipboard_frame.h"

namespace clipboard_frame {
  namespace {
    /**
     * @brief Write a little-endian unsigned integer into a buffer.
     *
     * @param out Destination starting at the target offset.
     * @param value Value to store.
     */
    void put_u32(std::uint8_t *&out, std::uint32_t value) {
      out[0] = static_cast<std::uint8_t>(value);
      out[1] = static_cast<std::uint8_t>(value >> 8);
      out[2] = static_cast<std::uint8_t>(value >> 16);
      out[3] = static_cast<std::uint8_t>(value >> 24);
      out += 4;
    }

    /**
     * @brief Read a little-endian unsigned integer from a buffer.
     *
     * @param in Source starting at the target offset.
     * @return The stored value.
     */
    std::uint32_t get_u32(const std::uint8_t *in) {
      return static_cast<std::uint32_t>(in[0]) |
             (static_cast<std::uint32_t>(in[1]) << 8) |
             (static_cast<std::uint32_t>(in[2]) << 16) |
             (static_cast<std::uint32_t>(in[3]) << 24);
    }
  }  // namespace

  const char *kind_name(kind_e kind) {
    switch (kind) {
      case kind_e::text:
        return "text";
      case kind_e::png:
        return "png";
      case kind_e::ref:
        return "ref";
    }

    return "unknown";
  }

  bool encode(std::vector<std::uint8_t> &out, kind_e kind, std::span<const std::uint8_t> payload, std::uint32_t token) {
    if (payload.size() > kMaxPayloadBytes) {
      return false;
    }

    out.resize(kHeaderSize + payload.size());
    auto *cursor = out.data();

    *cursor++ = kVersion;
    *cursor++ = static_cast<std::uint8_t>(kind);

    // put_u32 advances the cursor, so the token lands at offset 2 and the length
    // at offset 6 without any further adjustment.
    put_u32(cursor, token);
    put_u32(cursor, static_cast<std::uint32_t>(payload.size()));

    if (!payload.empty()) {
      std::memcpy(cursor, payload.data(), payload.size());
    }

    return true;
  }

  bool decode(std::string_view frame, frame_t &out) {
    if (frame.size() < kHeaderSize || frame.size() > kMaxFrameBytes) {
      return false;
    }

    const auto *bytes = reinterpret_cast<const std::uint8_t *>(frame.data());
    if (bytes[0] != kVersion) {
      return false;
    }

    const auto kind = static_cast<kind_e>(bytes[1]);
    if (kind != kind_e::text && kind != kind_e::png && kind != kind_e::ref) {
      return false;
    }

    const std::uint32_t token = get_u32(bytes + 2);
    const std::size_t length = get_u32(bytes + 6);
    if (length != frame.size() - kHeaderSize) {
      return false;
    }

    out.kind = kind;
    out.token = token;
    out.payload = std::span<const std::uint8_t> {bytes + kHeaderSize, length};
    return true;
  }

  echo_tokens_t::echo_tokens_t(std::size_t capacity):
      capacity {capacity} {}

  std::uint32_t echo_tokens_t::issue(std::default_random_engine &engine) {
    std::uniform_int_distribution<std::uint32_t> dist {};
    const std::uint32_t token = dist(engine);

    remember(token);
    return token;
  }

  void echo_tokens_t::remember(std::uint32_t token) {
    tokens.push_back(token);
    while (tokens.size() > capacity) {
      tokens.pop_front();
    }
  }

  bool echo_tokens_t::is_echo(std::uint32_t token) const {
    return std::ranges::find(tokens, token) != std::end(tokens);
  }

  void echo_tokens_t::clear() {
    tokens.clear();
  }

  std::size_t echo_tokens_t::size() const {
    return tokens.size();
  }
}  // namespace clipboard_frame
