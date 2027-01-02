/**
 * @file src/clipboard_sync.cpp
 * @brief Policy helper implementations for clipboard sync.
 */
// standard includes
#include <cmath>
#include <utility>

// lib includes
#include <nlohmann/json.hpp>
#include <openssl/crypto.h>
#include <openssl/hmac.h>
#include <openssl/rand.h>

// local includes
#include "src/clipboard_sync.h"
#include "src/config.h"
#include "src/logging.h"
#include "src/platform/common.h"

namespace clipboard_sync {
  fingerprints_t::fingerprints_t():
      ready_(RAND_bytes(key_.data(), static_cast<int>(key_.size())) == 1) {
  }

  fingerprints_t::~fingerprints_t() {
    OPENSSL_cleanse(key_.data(), key_.size());
  }

  std::string fingerprints_t::tag(std::span<const std::uint8_t> bytes) const {
    std::array<unsigned char, EVP_MAX_MD_SIZE> digest {};
    unsigned int len = 0;
    if (!ready_ || !HMAC(EVP_sha256(), key_.data(), static_cast<int>(key_.size()), bytes.data(), bytes.size(), digest.data(), &len) || len < 12) {
      return "unavailable";
    }
    constexpr char hex[] = "0123456789abcdef";
    std::string result(24, '0');
    for (unsigned i = 0; i < 12; ++i) {
      result[2 * i] = hex[digest[i] >> 4];
      result[2 * i + 1] = hex[digest[i] & 15];
    }
    return result;
  }

  write_result_e receiver_t::receive(bool image, std::span<const std::uint8_t> bytes, std::uint32_t token) {
    const auto tag = fingerprints_.tag(bytes);
    std::lock_guard lock {mutex_};
    const bool duplicate = generation_ >= 0 && image == last_image_ && tag != "unavailable" && tag == last_tag_ && platf::clipboard::change_count() == generation_;
    if (config::input.clipboard_diagnostics) {
      BOOST_LOG(info) << "Clipboard sync " << (duplicate ? "duplicate" : "incoming") << " kind=" << (image ? "image" : "text") << " bytes=" << bytes.size() << " token=" << token << " fingerprint=" << tag;
    }
    if (duplicate) {
      return write_result_e::duplicate;
    }
    std::int64_t claimed = -1;
    const bool written = image ? platf::clipboard::write_image(bytes, &claimed) :
                                 platf::clipboard::write_text(bytes.empty() ? std::string_view {} : std::string_view {reinterpret_cast<const char *>(bytes.data()), bytes.size()}, &claimed);
    if (!written) {
      return write_result_e::failed;
    }
    generation_ = claimed;
    last_tag_ = tag;
    last_image_ = image;
    return write_result_e::applied;
  }

  const char *offer_name(offer_e offer) {
    switch (offer) {
      case offer_e::off_config:
        return "off_config";
      case offer_e::offered:
        return "offered";
      case offer_e::unknown:
      default:
        return "unknown";
    }
  }

  offer_e decide(bool sync_enabled) {
    return sync_enabled ? offer_e::offered : offer_e::off_config;
  }

  std::vector<std::uint8_t> build_ref(const ref_t &ref) {
    const nlohmann::json tree {
      {"type", "ref"},
      {"id", ref.id},
      {"mime", ref.mime},
      {"size", ref.size},
    };

    const std::string text = tree.dump();
    return std::vector<std::uint8_t> {text.begin(), text.end()};
  }

  bool parse_ref(std::span<const std::uint8_t> payload, ref_t &out) {
    // Parsing with exceptions off keeps a malformed payload a value rather than
    // a throw, so a client cannot make the control thread unwind.
    const std::string text {reinterpret_cast<const char *>(payload.data()), payload.size()};
    const nlohmann::json tree = nlohmann::json::parse(text, nullptr, false);
    if (tree.is_discarded() || !tree.is_object()) {
      return false;
    }

    // An absent type means ref; any other value is a payload we cannot honour.
    if (tree.contains("type") && (!tree["type"].is_string() || tree["type"].get<std::string>() != "ref")) {
      return false;
    }

    if (!tree.contains("id") || !tree["id"].is_string()) {
      return false;
    }
    out.id = tree["id"].get<std::string>();
    if (out.id.empty()) {
      return false;
    }

    if (!tree.contains("mime") || !tree["mime"].is_string()) {
      return false;
    }
    out.mime = tree["mime"].get<std::string>();
    if (out.mime.empty()) {
      return false;
    }

    if (!tree.contains("size") || !tree["size"].is_number()) {
      return false;
    }
    const double size = tree["size"].get<double>();
    if (!std::isfinite(size) || size < 0.0) {
      return false;
    }
    out.size = static_cast<std::uint64_t>(size);

    return true;
  }

  std::vector<std::uint8_t> build_file_offer(const file_offer_t &offer) {
    const nlohmann::json tree {
      {"id", offer.id},
      {"type", "file"},
      {"name", offer.name},
      {"size", offer.size},
      {"download_url", std::string {"/api/v1/file-transfer/"} + offer.id},
    };

    const std::string text = tree.dump();
    return std::vector<std::uint8_t> {text.begin(), text.end()};
  }

  bool parse_file_offer(std::span<const std::uint8_t> payload, file_offer_t &out) {
    const std::string text {reinterpret_cast<const char *>(payload.data()), payload.size()};
    const nlohmann::json tree = nlohmann::json::parse(text, nullptr, false);
    if (tree.is_discarded() || !tree.is_object()) {
      return false;
    }

    if (!tree.contains("id") || !tree["id"].is_string() || tree["id"].get<std::string>().size() != 64 || tree["id"].get<std::string>().find_first_not_of("0123456789abcdef") != std::string::npos) {
      return false;
    }
    out.id = tree["id"].get<std::string>();

    if (!tree.contains("type") || !tree["type"].is_string() || tree["type"].get<std::string>() != "file") {
      return false;
    }

    if (!tree.contains("name") || !tree["name"].is_string() || tree["name"].get<std::string>().empty() || tree["name"].get<std::string>() == "." || tree["name"].get<std::string>() == ".." || tree["name"].get<std::string>().find('/') != std::string::npos) {
      return false;
    }
    out.name = tree["name"].get<std::string>();

    if (!tree.contains("size") || !tree["size"].is_number_unsigned()) {
      return false;
    }
    out.size = tree["size"].get<std::uint64_t>();

    if (!tree.contains("download_url") || !tree["download_url"].is_string() || tree["download_url"].get<std::string>() != std::string {"/api/v1/file-transfer/"} + out.id) {
      return false;
    }

    return true;
  }
}  // namespace clipboard_sync
