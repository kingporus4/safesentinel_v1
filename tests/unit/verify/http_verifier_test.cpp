#include "verify/http_verifier.hpp"

#include <gtest/gtest.h>

#include <memory>
#include <string>
#include <utility>

#include <nlohmann/json.hpp>

namespace {

using nlohmann::json;
using sentinel::alert::HttpRequest;
using sentinel::alert::HttpResponse;
using sentinel::alert::IHttpClient;
using sentinel::verify::OpenAiCompatibleVerifier;
using sentinel::verify::OpenAiVerifierOptions;
using sentinel::verify::Verdict;
using sentinel::verify::VerificationRequest;
using sentinel::verify::VerificationResult;

class FakeHttpClient final : public IHttpClient {
 public:
  HttpResponse response;
  HttpRequest last_request;
  int calls = 0;

  HttpResponse send(const HttpRequest& request) override {
    last_request = request;
    ++calls;
    return response;
  }
};

std::string chat_completions(const std::string& content) {
  const json message = json{{"role", "assistant"}, {"content", content}};
  const json choice = json{{"message", message}};
  return json{{"choices", json::array({choice})}}.dump();
}

VerificationRequest request_with_snapshot() {
  VerificationRequest request;
  request.event_id = "evt_1";
  request.rule_name = "After-hours intrusion";
  request.snapshot_jpeg = "abc";
  return request;
}

TEST(HttpVerifierTest, SendsOpenAiCompatibleRequestAndParsesJsonVerdict) {
  auto client = std::make_unique<FakeHttpClient>();
  FakeHttpClient* raw = client.get();
  raw->response.transport_ok = true;
  raw->response.status = 200;
  raw->response.body = chat_completions(
      "```json\n{\"verdict\":\"confirm\",\"reason\":\"person climbing fence\","
      "\"confidence\":0.92}\n```");
  OpenAiVerifierOptions options;
  options.endpoint_url = "http://127.0.0.1:9000/v1/chat/completions";
  options.api_key = "secret";
  options.model = "qwen2.5-vl";
  options.prompt_template = "Verify {rule_name} / {rule}";
  options.timeout_ms = 2500;
  options.http_client = std::move(client);
  OpenAiCompatibleVerifier verifier(std::move(options));

  const VerificationResult result = verifier.verify(request_with_snapshot());
  EXPECT_EQ(result.verdict, Verdict::confirm);
  EXPECT_EQ(result.reason, "person climbing fence");
  EXPECT_DOUBLE_EQ(result.confidence, 0.92);
  ASSERT_EQ(raw->calls, 1);
  EXPECT_EQ(raw->last_request.method, "POST");
  EXPECT_EQ(raw->last_request.url, "http://127.0.0.1:9000/v1/chat/completions");
  EXPECT_EQ(raw->last_request.timeout_ms, 2500);
  bool has_auth = false;
  bool has_json = false;
  for (const auto& [name, value] : raw->last_request.headers) {
    if (name == "Authorization") {
      has_auth = value == "Bearer secret";
    }
    if (name == "Content-Type") {
      has_json = value == "application/json";
    }
  }
  EXPECT_TRUE(has_auth);
  EXPECT_TRUE(has_json);
  const json body = json::parse(raw->last_request.body);
  EXPECT_EQ(body.at("model"), "qwen2.5-vl");
  EXPECT_EQ(body.at("temperature"), 0);
  const json& content = body.at("messages").at(0).at("content");
  ASSERT_EQ(content.size(), 2U);
  EXPECT_EQ(content[0].at("text"),
            "Verify After-hours intrusion / After-hours intrusion");
  EXPECT_EQ(content[1].at("image_url").at("url"), "data:image/jpeg;base64,YWJj");
}

TEST(HttpVerifierTest, FallsBackToKeywordClassification) {
  auto client = std::make_unique<FakeHttpClient>();
  client->response.transport_ok = true;
  client->response.status = 200;
  client->response.body = chat_completions("REJECT: this is just a parked car");
  OpenAiVerifierOptions options;
  options.endpoint_url = "http://127.0.0.1:9000/v1/chat/completions";
  options.http_client = std::move(client);
  OpenAiCompatibleVerifier verifier(std::move(options));
  const VerificationResult result = verifier.verify(request_with_snapshot());
  EXPECT_EQ(result.verdict, Verdict::reject);
  EXPECT_NE(result.reason.find("parked car"), std::string::npos);

  const VerificationResult unsure =
      OpenAiCompatibleVerifier::parse_response_body(chat_completions("looks unclear"));
  EXPECT_EQ(unsure.verdict, Verdict::unsure);
  EXPECT_EQ(unsure.reason, "looks unclear");
  EXPECT_EQ(OpenAiCompatibleVerifier::parse_response_body("not json").verdict,
            Verdict::unsure);
}

TEST(HttpVerifierTest, FailOpenOnMissingEndpointSnapshotTransportAndHttpErrors) {
  auto client = std::make_unique<FakeHttpClient>();
  OpenAiVerifierOptions options;
  options.http_client = std::move(client);
  OpenAiCompatibleVerifier no_endpoint(std::move(options));
  VerificationResult result = no_endpoint.verify(request_with_snapshot());
  EXPECT_EQ(result.verdict, Verdict::unsure);
  EXPECT_NE(result.reason.find("not configured"), std::string::npos);

  auto client2 = std::make_unique<FakeHttpClient>();
  FakeHttpClient* raw2 = client2.get();
  OpenAiVerifierOptions options2;
  options2.endpoint_url = "http://127.0.0.1:9000/v1/chat/completions";
  options2.http_client = std::move(client2);
  OpenAiCompatibleVerifier verifier(std::move(options2));
  VerificationRequest no_snapshot = request_with_snapshot();
  no_snapshot.snapshot_jpeg.clear();
  result = verifier.verify(no_snapshot);
  EXPECT_EQ(result.verdict, Verdict::unsure);
  EXPECT_NE(result.reason.find("snapshot"), std::string::npos);
  EXPECT_EQ(raw2->calls, 0);

  raw2->response.transport_ok = false;
  raw2->response.error = "timed out";
  result = verifier.verify(request_with_snapshot());
  EXPECT_EQ(result.verdict, Verdict::unsure);
  EXPECT_NE(result.reason.find("timed out"), std::string::npos);

  raw2->response.transport_ok = true;
  raw2->response.status = 503;
  result = verifier.verify(request_with_snapshot());
  EXPECT_EQ(result.verdict, Verdict::unsure);
  EXPECT_NE(result.reason.find("503"), std::string::npos);

  result = verifier.verify_with_timeout(request_with_snapshot(), 750);
  EXPECT_EQ(raw2->last_request.timeout_ms, 750);
}

TEST(HttpVerifierTest, RendersPromptPlaceholders) {
  EXPECT_EQ(OpenAiCompatibleVerifier::render_prompt("Check {rule_name} ({rule_name})",
                                                    "Loitering"),
            "Check Loitering (Loitering)");
  EXPECT_EQ(OpenAiCompatibleVerifier::render_prompt("Rule: {rule}", "Person near bay"),
            "Rule: Person near bay");
}

}  // namespace
