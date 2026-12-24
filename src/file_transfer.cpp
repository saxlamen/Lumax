/**
 * @file src/file_transfer.cpp
 * @brief Host-side file pull state for clipboard kind 5.
 */
// standard includes
#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <filesystem>
#include <format>
#include <fstream>
#include <mutex>
#include <unordered_map>
#include <unordered_set>

// lib includes
#include <nlohmann/json.hpp>

// local includes
#include "src/clipboard_sync.h"
#include "src/crypto.h"
#include "src/file_transfer.h"

namespace file_transfer {
  namespace {
    constexpr std::uint64_t kMaxJsonInteger = 9'007'199'254'740'991ULL;
    constexpr std::size_t kMaxEntries = 10'000;
    constexpr std::size_t kMaxPathBytes = 1024;
    constexpr std::uint64_t kMaxChunkBytes = 4ULL * 1024 * 1024;

    std::mutex g_mutex;
    offer_t g_offer {};
    std::filesystem::path g_staging_dir {};
    std::string g_ticket {};
    std::size_t g_entry_index {};
    std::uint64_t g_offset {};
    std::uint64_t g_expected {};
    bool g_awaiting {};
    bool g_complete {};
    std::vector<std::string> g_destinations {};

    bool hex_id(const std::string &value, std::size_t length) {
      return value.size() == length && value.find_first_not_of("0123456789abcdef") == std::string::npos;
    }

    std::string to_lower_ascii(std::string_view value) {
      std::string lowered;
      lowered.reserve(value.size());
      for (const unsigned char ch : value) {
        lowered.push_back(static_cast<char>(std::tolower(ch)));
      }
      return lowered;
    }

    bool valid_relative_path(std::string_view path) {
      if (path.empty() || path.size() > kMaxPathBytes) {
        return false;
      }

      std::size_t start = 0;
      while (true) {
        const std::size_t slash = path.find('/', start);
        const std::string_view component =
          slash == std::string_view::npos ? path.substr(start) : path.substr(start, slash - start);
        if (component.empty() || component == "." || component == "..") {
          return false;
        }
        for (const unsigned char ch : component) {
          if (ch < 0x20 || ch == '\\') {
            return false;
          }
        }
        if (slash == std::string_view::npos) {
          break;
        }
        start = slash + 1;
      }
      return true;
    }

    std::filesystem::path downloads_folder() {
      const char *home = std::getenv("HOME");
      return std::filesystem::path {(home && *home) ? home : "."} / "Downloads" / "Lumax";
    }

    void cleanup_staging_locked() {
      if (!g_staging_dir.empty()) {
        std::error_code ec;
        std::filesystem::remove_all(g_staging_dir, ec);
        g_staging_dir.clear();
      }
    }

    void reset_locked() {
      g_offer = {};
      g_staging_dir.clear();
      g_ticket.clear();
      g_entry_index = 0;
      g_offset = 0;
      g_expected = 0;
      g_awaiting = false;
      g_complete = false;
      g_destinations.clear();
    }

    void advance_to_next_pullable_locked() {
      while (g_entry_index < g_offer.entries.size()) {
        const auto &entry = g_offer.entries[g_entry_index];
        if (!entry.dir && entry.size > 0) {
          break;
        }
        ++g_entry_index;
      }
    }

    std::filesystem::path relative_destination_path(
      std::string_view entry_path,
      const std::unordered_map<std::string, std::string> &roots
    ) {
      const std::size_t slash = entry_path.find('/');
      const std::string first {slash == std::string_view::npos ? entry_path : entry_path.substr(0, slash)};
      const auto root_it = roots.find(first);
      std::filesystem::path rel {root_it != roots.end() ? root_it->second : first};
      if (slash == std::string_view::npos) {
        return rel;
      }

      std::size_t start = slash + 1;
      while (start < entry_path.size()) {
        const std::size_t next = entry_path.find('/', start);
        const std::string_view part =
          next == std::string_view::npos ? entry_path.substr(start) : entry_path.substr(start, next - start);
        rel /= part;
        if (next == std::string_view::npos) {
          break;
        }
        start = next + 1;
      }
      return rel;
    }

    bool finalize_locked() {
      std::error_code ec;
      const auto folder = downloads_folder();
      std::filesystem::create_directories(folder, ec);
      if (ec) {
        return false;
      }

      std::unordered_map<std::string, std::string> roots;
      std::unordered_set<std::string> reserved;
      for (const auto &entry : g_offer.entries) {
        if (entry.path.find('/') != std::string::npos) {
          continue;
        }
        std::string candidate = entry.path;
        std::size_t suffix = 2;
        while (std::filesystem::exists(folder / candidate, ec) || reserved.contains(to_lower_ascii(candidate))) {
          ec.clear();
          candidate = collision_name(entry.path, entry.dir, suffix++);
        }
        reserved.insert(to_lower_ascii(candidate));
        roots.emplace(entry.path, std::move(candidate));
      }

      std::vector<std::filesystem::path> created_files;
      std::vector<std::filesystem::path> created_dirs;
      std::vector<std::string> landed_roots;

      const auto rollback = [&]() {
        std::error_code rollback_ec;
        for (auto it = created_files.rbegin(); it != created_files.rend(); ++it) {
          std::filesystem::remove(*it, rollback_ec);
        }
        for (auto it = created_dirs.rbegin(); it != created_dirs.rend(); ++it) {
          std::filesystem::remove_all(*it, rollback_ec);
        }
      };

      for (std::size_t i = 0; i < g_offer.entries.size(); ++i) {
        const auto &entry = g_offer.entries[i];
        const auto target = folder / relative_destination_path(entry.path, roots);
        if (entry.dir) {
          std::filesystem::create_directories(target, ec);
          if (ec) {
            rollback();
            return false;
          }
          created_dirs.push_back(target);
        } else if (entry.size == 0) {
          std::filesystem::create_directories(target.parent_path(), ec);
          if (ec) {
            rollback();
            return false;
          }
          std::ofstream empty_file {target, std::ios::binary | std::ios::trunc};
          if (!empty_file) {
            rollback();
            return false;
          }
          created_files.push_back(target);
        } else {
          std::filesystem::create_directories(target.parent_path(), ec);
          if (ec) {
            rollback();
            return false;
          }
          const auto staged = g_staging_dir / std::to_string(i);
          std::filesystem::rename(staged, target, ec);
          if (ec) {
            rollback();
            return false;
          }
          created_files.push_back(target);
        }

        if (entry.path.find('/') == std::string::npos) {
          landed_roots.push_back(target.string());
        }
      }

      cleanup_staging_locked();
      g_destinations = std::move(landed_roots);
      g_complete = true;
      return true;
    }
  }  // namespace

  std::string collision_name(std::string_view name, bool is_dir, std::size_t suffix) {
    if (!is_dir) {
      const std::size_t dot = name.rfind('.');
      if (dot != std::string_view::npos && dot != 0) {
        return std::format("{} ({}){}", name.substr(0, dot), suffix, name.substr(dot));
      }
    }
    return std::format("{} ({})", name, suffix);
  }

  bool parse_offer(std::span<const std::uint8_t> payload, offer_t &out) {
    const std::string text {reinterpret_cast<const char *>(payload.data()), payload.size()};
    const nlohmann::json tree = nlohmann::json::parse(text, nullptr, false);
    if (tree.is_discarded() || !tree.is_object()) {
      return false;
    }

    if (!tree.contains("id") || !tree["id"].is_string() || !hex_id(tree["id"].get<std::string>(), 64)) {
      return false;
    }
    if (tree.contains("version") && (!tree["version"].is_number_integer() || tree["version"].get<int>() != 2)) {
      return false;
    }
    if (tree.contains("type")) {
      if (!tree["type"].is_string()) {
        return false;
      }
      const auto type = tree["type"].get<std::string>();
      if (type != "file" && type != "files") {
        return false;
      }
    }

    // Legacy single-file form: type "file" without a files array.
    if (!tree.contains("files")) {
      clipboard_sync::file_offer_t legacy;
      if (!clipboard_sync::parse_file_offer(payload, legacy) || !valid_relative_path(legacy.name) || legacy.size > kMaxJsonInteger) {
        return false;
      }
      out = offer_t {
        .id = std::move(legacy.id),
        .entries = {file_entry_t {.path = std::move(legacy.name), .size = legacy.size, .dir = false}},
        .total_size = legacy.size,
      };
      return true;
    }

    if (!tree["files"].is_array() || tree["files"].empty() || tree["files"].size() > kMaxEntries) {
      return false;
    }

    offer_t parsed;
    parsed.id = tree["id"].get<std::string>();
    parsed.entries.reserve(tree["files"].size());

    std::unordered_set<std::string> seen;
    std::unordered_set<std::string> directories;
    std::uint64_t total = 0;

    for (const auto &entry : tree["files"]) {
      if (!entry.is_object() || !entry.contains("path") || !entry["path"].is_string() || !entry.contains("size") || !entry["size"].is_number_unsigned()) {
        return false;
      }
      bool is_dir = false;
      if (entry.contains("dir")) {
        if (!entry["dir"].is_boolean()) {
          return false;
        }
        is_dir = entry["dir"].get<bool>();
      }

      const std::string path = entry["path"].get<std::string>();
      const std::uint64_t size = entry["size"].get<std::uint64_t>();
      if (!valid_relative_path(path) || size > kMaxJsonInteger || (is_dir && size != 0)) {
        return false;
      }

      const std::string key = to_lower_ascii(path);
      if (!seen.insert(key).second) {
        return false;
      }

      if (const std::size_t slash = path.rfind('/'); slash != std::string::npos) {
        const std::string parent_key = to_lower_ascii(std::string_view {path}.substr(0, slash));
        if (!directories.contains(parent_key)) {
          return false;
        }
      }

      if (total > kMaxJsonInteger - size) {
        return false;
      }
      total += size;
      if (is_dir) {
        directories.insert(key);
      }

      parsed.entries.push_back(file_entry_t {.path = path, .size = size, .dir = is_dir});
    }

    if (tree.contains("total_size") && (!tree["total_size"].is_number_unsigned() || tree["total_size"].get<std::uint64_t>() != total)) {
      return false;
    }

    parsed.total_size = total;
    out = std::move(parsed);
    return true;
  }

  bool store_offer(const offer_t &offer) {
    const std::lock_guard lock(g_mutex);
    if (offer.id.empty() || offer.entries.empty() || offer.total_size == 0) {
      return false;
    }

    bool has_pullable = false;
    for (const auto &entry : offer.entries) {
      if (!valid_relative_path(entry.path)) {
        return false;
      }
      if (!entry.dir && entry.size > 0) {
        has_pullable = true;
      }
    }
    if (!has_pullable) {
      return false;
    }

    cleanup_staging_locked();
    reset_locked();
    g_offer = offer;

    std::error_code ec;
    const auto folder = downloads_folder();
    std::filesystem::create_directories(folder, ec);
    if (ec) {
      reset_locked();
      return false;
    }

    g_staging_dir = folder / (".lumax-staging-" + offer.id);
    std::filesystem::remove_all(g_staging_dir, ec);
    ec.clear();
    std::filesystem::create_directories(g_staging_dir, ec);
    if (ec) {
      reset_locked();
      return false;
    }

    advance_to_next_pullable_locked();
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
    if (g_offer.id.empty() || g_complete || g_awaiting) {
      return std::nullopt;
    }

    advance_to_next_pullable_locked();
    if (g_entry_index >= g_offer.entries.size()) {
      return std::nullopt;
    }

    const auto &entry = g_offer.entries[g_entry_index];
    if (g_offset >= entry.size) {
      return std::nullopt;
    }

    std::string ticket;
    for (const auto byte : crypto::rand(16)) {
      ticket += std::format("{:02x}", static_cast<unsigned char>(byte));
    }

    const auto length = std::min<std::uint64_t>(kMaxChunkBytes, entry.size - g_offset);
    g_ticket = ticket;
    g_expected = length;
    g_awaiting = true;

    const nlohmann::json tree {
      {"ticket", ticket},
      {"id", g_offer.id},
      {"index", g_entry_index},
      {"offset", g_offset},
      {"length", length},
    };
    const std::string text = tree.dump();
    return std::vector<std::uint8_t> {text.begin(), text.end()};
  }

  result_e accept_chunk(const std::string &ticket, std::span<const std::uint8_t> bytes, std::string_view error) {
    const std::lock_guard lock(g_mutex);
    if (g_offer.id.empty() || !g_awaiting) {
      return result_e::rejected;
    }
    if (ticket != g_ticket) {
      return result_e::rejected;
    }
    if (!error.empty() || bytes.size() != g_expected) {
      cleanup_staging_locked();
      reset_locked();
      return result_e::rejected;
    }

    g_awaiting = false;
    g_ticket.clear();

    const auto staged = g_staging_dir / std::to_string(g_entry_index);
    std::ofstream out {staged, std::ios::binary | std::ios::app};
    out.write(reinterpret_cast<const char *>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    if (!out) {
      cleanup_staging_locked();
      reset_locked();
      return result_e::rejected;
    }

    g_offset += bytes.size();
    if (g_offset < g_offer.entries[g_entry_index].size) {
      return result_e::accepted;
    }

    g_offset = 0;
    ++g_entry_index;
    advance_to_next_pullable_locked();
    if (g_entry_index < g_offer.entries.size()) {
      return result_e::accepted;
    }

    if (!finalize_locked()) {
      cleanup_staging_locked();
      reset_locked();
      return result_e::rejected;
    }
    return result_e::completed;
  }

  void clear_awaiting() {
    const std::lock_guard lock(g_mutex);
    g_awaiting = false;
    g_ticket.clear();
  }

  void abort_active() {
    const std::lock_guard lock(g_mutex);
    if (!g_offer.id.empty() && !g_complete) {
      cleanup_staging_locked();
      reset_locked();
    }
  }

  std::string destination() {
    const std::lock_guard lock(g_mutex);
    return g_destinations.empty() ? std::string {} : g_destinations.front();
  }

  std::vector<std::string> destinations() {
    const std::lock_guard lock(g_mutex);
    return g_destinations;
  }
}  // namespace file_transfer
