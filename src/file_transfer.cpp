/**
 * @file src/file_transfer.cpp
 * @brief Host-side file pull state for clipboard kind 5.
 */
// standard includes
#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <format>
#include <fstream>
#include <mutex>

// lib includes
#include <nlohmann/json.hpp>

// local includes
#include "src/clipboard_sync.h"
#include "src/crypto.h"
#include "src/file_transfer.h"

namespace file_transfer {
  namespace {
    std::mutex g_mutex;
    clipboard_sync::file_offer_t g_offer {};
    std::filesystem::path g_temp {};
    std::string g_ticket {};
    std::uint64_t g_offset {};
    std::uint64_t g_expected {};
    bool g_awaiting {};
    bool g_paste_seen {};
    bool g_complete {};
    std::filesystem::path g_destination {};

    bool hex_id(const std::string &value, std::size_t length) {
      return value.size() == length && value.find_first_not_of("0123456789abcdef") == std::string::npos;
    }

    void reset_locked() {
      g_offer = {};
      g_temp.clear();
      g_ticket.clear();
      g_offset = 0;
      g_expected = 0;
      g_awaiting = false;
      g_paste_seen = false;
      g_complete = false;
      g_destination.clear();
    }
  }  // namespace

  bool parse_offer(std::span<const std::uint8_t> payload, clipboard_sync::file_offer_t &out) {
    const std::string text {reinterpret_cast<const char *>(payload.data()), payload.size()};
    const nlohmann::json tree = nlohmann::json::parse(text, nullptr, false);
    if (tree.is_discarded() || !tree.is_object()) {
      return false;
    }

    if (!tree.contains("id") || !tree["id"].is_string() || !hex_id(tree["id"].get<std::string>(), 64)) {
      return false;
    }
    out.id = tree["id"].get<std::string>();

    // Legacy single-file form: type "file" with a name and size.
    if (tree.contains("type") && tree["type"].is_string() && tree["type"].get<std::string>() == "file") {
      return clipboard_sync::parse_file_offer(payload, out);
    }

    // Version 2 manifest: a files array with exactly one non-directory entry.
    if (!tree.contains("files") || !tree["files"].is_array() || tree["files"].size() != 1) {
      return false;
    }
    const auto &entry = tree["files"][0];
    if (!entry.is_object() || !entry.contains("path") || !entry["path"].is_string() || entry["path"].get<std::string>().empty() || entry["path"].get<std::string>() == "." || entry["path"].get<std::string>() == ".." || entry["path"].get<std::string>().find('/') != std::string::npos || (entry.contains("dir") && entry["dir"].is_boolean() && entry["dir"].get<bool>()) || !entry.contains("size") || !entry["size"].is_number_unsigned()) {
      return false;
    }
    out.name = entry["path"].get<std::string>();
    out.size = entry["size"].get<std::uint64_t>();
    return true;
  }

  bool store_offer(const clipboard_sync::file_offer_t &offer) {
    const std::lock_guard lock(g_mutex);
    if (offer.id.empty() || offer.name.empty() || offer.size == 0) {
      return false;
    }
    reset_locked();
    g_offer = offer;
    std::error_code ec;
    const auto folder = std::filesystem::path {std::getenv("HOME") ? std::getenv("HOME") : "."} / "Downloads" / "Lumax";
    std::filesystem::create_directories(folder, ec);
    g_temp = folder / (".lumax-file-" + offer.id);
    std::filesystem::remove(g_temp, ec);
    return true;
  }

  bool active() {
    const std::lock_guard lock(g_mutex);
    return !g_offer.id.empty() && !g_complete;
  }

  bool awaiting_chunk() {
    const std::lock_guard lock(g_mutex);
    return g_awaiting;
  }

  std::optional<std::vector<std::uint8_t>> next_pull() {
    const std::lock_guard lock(g_mutex);
    if (g_offer.id.empty() || g_complete || g_awaiting || g_offset >= g_offer.size) {
      return std::nullopt;
    }

    std::string ticket;
    for (const auto byte : crypto::rand(16)) {
      ticket += std::format("{:02x}", static_cast<unsigned char>(byte));
    }
    const auto length = std::min<std::uint64_t>(4 * 1024 * 1024, g_offer.size - g_offset);
    g_ticket = ticket;
    g_expected = length;
    g_awaiting = true;
    const nlohmann::json tree {
      {"ticket", ticket},
      {"id", g_offer.id},
      {"index", 0},
      {"offset", g_offset},
      {"length", length},
    };
    const std::string text = tree.dump();
    return std::vector<std::uint8_t> {text.begin(), text.end()};
  }

  result_e accept_chunk(const std::string &ticket, std::span<const std::uint8_t> bytes, std::string_view error) {
    std::lock_guard lock(g_mutex);
    if (g_offer.id.empty() || !g_awaiting) {
      return result_e::rejected;
    }
    if (ticket != g_ticket) {
      return result_e::rejected;
    }
    if (!error.empty() || bytes.size() != g_expected) {
      std::error_code ec;
      std::filesystem::remove(g_temp, ec);
      reset_locked();
      return result_e::rejected;
    }
    g_awaiting = false;
    g_ticket.clear();

    std::ofstream out {g_temp, std::ios::binary | std::ios::app};
    out.write(reinterpret_cast<const char *>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    if (!out) {
      std::error_code ec;
      std::filesystem::remove(g_temp, ec);
      reset_locked();
      return result_e::rejected;
    }
    g_offset += bytes.size();
    if (g_offset != g_offer.size) {
      return result_e::accepted;
    }

    std::error_code ec;
    const auto folder = std::filesystem::path {std::getenv("HOME") ? std::getenv("HOME") : "."} / "Downloads" / "Lumax";
    std::filesystem::create_directories(folder, ec);
    if (ec) {
      std::filesystem::remove(g_temp, ec);
      reset_locked();
      return result_e::rejected;
    }
    g_destination = folder / g_offer.name;
    std::filesystem::rename(g_temp, g_destination, ec);
    if (ec) {
      std::filesystem::remove(g_temp, ec);
      reset_locked();
      return result_e::rejected;
    }
    g_complete = true;
    return result_e::completed;
  }

  bool paste_seen() {
    const std::lock_guard lock(g_mutex);
    return g_paste_seen;
  }

  void set_paste_seen() {
    const std::lock_guard lock(g_mutex);
    g_paste_seen = true;
  }

  void clear_awaiting() {
    const std::lock_guard lock(g_mutex);
    g_awaiting = false;
    g_ticket.clear();
  }

  std::string destination() {
    const std::lock_guard lock(g_mutex);
    return g_destination.string();
  }
}  // namespace file_transfer
