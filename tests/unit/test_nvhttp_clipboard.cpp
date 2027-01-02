/**
 * @file tests/unit/test_nvhttp_clipboard.cpp
 * @brief Regression coverage for the clipboard actions served over HTTP.
 *
 * Artemis and other Apollo-protocol clients read and write the clipboard through
 * GET and POST /actions/clipboard instead of the control stream, so these exercise
 * the same handlers the production HTTPS server routes to.
 */

// test includes
#include "../tests_common.h"

// standard includes
#include <atomic>
#include <format>
#include <memory>
#include <string>
#include <thread>

// lib includes
#include <Simple-Web-Server/client_http.hpp>
#include <Simple-Web-Server/server_http.hpp>

// local includes
#include <src/clipboard_blob_store.h>
#include <src/nvhttp.h>
#include <src/platform/common.h>
#include <src/rtsp.h>

namespace {
  using namespace std::chrono_literals;

  /**
   * @brief Outcome of one clipboard request.
   */
  struct reply_t {
    std::string status {};  ///< Three-digit status code.
    std::string body {};  ///< Response body.
  };

  /**
   * @brief Serve the production clipboard handlers over a local plain-HTTP endpoint.
   *
   * The production route sits on the HTTPS server, which demands a client
   * certificate, so the handlers are reached over plain HTTP and the certificate
   * they read is supplied directly.
   */
  class ClipboardActionsTest: public BaseTest {
  protected:
    void SetUp() override {
      BaseTest::SetUp();

      rtsp_stream::clear_streaming_certs_for_testing();
      nvhttp::test_support::set_verified_client_cert_for_testing(std::string {verified_cert});

      server_ = std::make_unique<SimpleWeb::Server<SimpleWeb::HTTP>>();
      server_->config.port = 0;
      server_->config.reuse_address = true;
      server_->config.timeout_request = 5;
      server_->config.timeout_content = 5;
      server_->resource["^/actions/clipboard$"]["GET"] = nvhttp::test_support::actions_clipboard_get_http;
      server_->resource["^/actions/clipboard$"]["POST"] = nvhttp::test_support::actions_clipboard_set_http;
      server_->resource["^/clipboard/blob$"]["POST"] = nvhttp::test_support::clipboard_blob_upload_http;

      server_thread_ = std::jthread([this]() {
        server_->start([this](const unsigned short assigned_port) {
          port_ = assigned_port;
        });
      });

      for (int attempt = 0; attempt < 100 && port_.load() == 0; ++attempt) {
        std::this_thread::sleep_for(10ms);
      }
      ASSERT_NE(port_.load(), 0) << "the clipboard test server failed to start";

      client_ = std::make_unique<SimpleWeb::Client<SimpleWeb::HTTP>>(std::format("localhost:{}", port_.load()));
      client_->config.timeout = 5;
    }

    void TearDown() override {
      rtsp_stream::clear_streaming_certs_for_testing();
      nvhttp::test_support::set_verified_client_cert_for_testing({});

      if (server_) {
        server_->stop();
      }
      if (server_thread_.joinable()) {
        server_thread_.join();
      }
      client_.reset();
      server_.reset();

      BaseTest::TearDown();
    }

    /**
     * @brief Mark the certificate under test as owning a running session.
     */
    static void mark_streaming() {
      rtsp_stream::mark_streaming_cert_for_testing(verified_cert);
    }

    /**
     * @brief Read the clipboard through the handler under test.
     *
     * @param query Query string appended to the request target.
     * @return The status code and body of the response.
     */
    reply_t read(const std::string &query) const {
      auto response = client_->request("GET", std::format("/actions/clipboard{}", query));
      return {response->status_code.substr(0, 3), response->content.string()};
    }

    /**
     * @brief Write the clipboard through the handler under test.
     *
     * @param query Query string appended to the request target.
     * @param body UTF-8 text to send.
     * @return The status code and body of the response.
     */
    reply_t write(const std::string &query, const std::string &body) const {
      auto response = client_->request("POST", std::format("/actions/clipboard{}", query), body);
      return {response->status_code.substr(0, 3), response->content.string()};
    }

    static constexpr std::string_view verified_cert = "clipboard-actions-test-cert";

    std::unique_ptr<SimpleWeb::Server<SimpleWeb::HTTP>> server_;
    std::jthread server_thread_;
    std::unique_ptr<SimpleWeb::Client<SimpleWeb::HTTP>> client_;
    std::atomic<unsigned short> port_ {0};
  };

  TEST_F(ClipboardActionsTest, ReadRequiresATypeArgument) {
    EXPECT_EQ(read(std::string {}).status, "400");
  }

  TEST_F(ClipboardActionsTest, ReadRejectsATypeItDoesNotCarry) {
    EXPECT_EQ(read("?type=image").status, "400");
  }

  TEST_F(ClipboardActionsTest, WriteRejectsATypeItDoesNotCarry) {
    EXPECT_EQ(write("?type=image", "text").status, "400");
  }

  TEST_F(ClipboardActionsTest, ReadIsForbiddenWhileTheClientIsNotStreaming) {
    EXPECT_EQ(read("?type=text").status, "403");
  }

  TEST_F(ClipboardActionsTest, WriteIsForbiddenWhileTheClientIsNotStreaming) {
    EXPECT_EQ(write("?type=text", "text").status, "403");
  }

  TEST_F(ClipboardActionsTest, ReadReturnsTheHostClipboardWhileStreaming) {
    ASSERT_TRUE(platf::clipboard::write_text("host clipboard over HTTP"));

    mark_streaming();
    const auto response = read("?type=text");

    EXPECT_EQ(response.status, "200");
    EXPECT_EQ(response.body, "host clipboard over HTTP");
  }

  TEST_F(ClipboardActionsTest, RepeatedPostsSucceedWithoutReplacingAnUnchangedPasteboard) {
    mark_streaming();
    ASSERT_EQ(write("?type=text", "first").status, "200");
    const auto first = platf::clipboard::change_count();
    EXPECT_EQ(write("?type=text", "first").status, "200");
    EXPECT_EQ(platf::clipboard::change_count(), first);
    ASSERT_TRUE(platf::clipboard::write_text("local"));
    ASSERT_EQ(write("?type=text", "first").status, "200");
    EXPECT_EQ(platf::clipboard::read_text(), "first");
    const auto before_reconnect = platf::clipboard::change_count();
    rtsp_stream::clear_streaming_certs_for_testing();
    mark_streaming();
    EXPECT_EQ(write("?type=text", "first").status, "200");
    EXPECT_NE(platf::clipboard::change_count(), before_reconnect);
  }

  TEST_F(ClipboardActionsTest, WriteReplacesTheHostClipboardWhileStreaming) {
    ASSERT_TRUE(platf::clipboard::write_text("previous"));

    mark_streaming();
    const auto response = write("?type=text", "clipboard written over HTTP");

    EXPECT_EQ(response.status, "200");

    const auto clipboard = platf::clipboard::read_text();
    ASSERT_TRUE(clipboard.has_value());
    EXPECT_EQ(*clipboard, "clipboard written over HTTP");
  }
}  // namespace

/**
 * @brief Refuse an uploaded blob whose declared length exceeds the store's limit.
 *
 * The handler reads the body before it can measure it, so the declared length is checked first
 * and the server never buffers more than one blob's worth.
 */
TEST_F(ClipboardActionsTest, UploadRefusesABodyLargerThanTheStore) {
  const SimpleWeb::CaseInsensitiveMultimap headers {{"X-Clipboard-Mime", "image/png"}};
  const std::string body(clipboard_blob_store::kMaxBlobBytes + 1ULL, 'x');
  auto response = client_->request("POST", "/clipboard/blob", body, headers);
  ASSERT_NE(response, nullptr);
  EXPECT_EQ(response->status_code.substr(0, 3), "413");
  EXPECT_NE(response->content.string().find("too_large"), std::string::npos);
}

/**
 * @brief Accept a blob at the store's limit and hand back a readable id.
 *
 * The refusal above only means something if the boundary itself still works.
 */
TEST_F(ClipboardActionsTest, UploadAcceptsABodyAtTheStoreLimit) {
  const SimpleWeb::CaseInsensitiveMultimap headers {{"X-Clipboard-Mime", "image/png"}};
  const std::string body(clipboard_blob_store::kMaxBlobBytes, 'y');
  auto response = client_->request("POST", "/clipboard/blob", body, headers);
  ASSERT_NE(response, nullptr);
  EXPECT_EQ(response->status_code.substr(0, 3), "200");
}
