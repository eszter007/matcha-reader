#include <gtest/gtest.h>

#include <string>

#include "network/PluginFetchRequest.h"

namespace {

constexpr const char* BAD_TARGET = "{\"error\":\"bad url/dest\"}";
constexpr const char* NEEDS_GET = "{\"error\":\"offset and maxBytes need a GET without a body\"}";

// Parses {"url":...,"dest":...} plus `extra` members; returns "" when accepted.
std::string parse(const std::string& extra, PluginFetchRequest& out, const std::string& dest = "/Books/a.epub") {
  JsonDocument doc;
  const std::string json = "{\"url\":\"http://127.0.0.1/a\",\"dest\":\"" + dest + "\"" + extra + "}";
  EXPECT_EQ(deserializeJson(doc, json), DeserializationError::Ok) << json;
  const char* error = out.parse(doc);
  return error ? error : "";
}

std::string parse(const std::string& extra) {
  PluginFetchRequest request;
  return parse(extra, request);
}

TEST(PluginFetchRequest, PlainGetIsResumable) {
  PluginFetchRequest request;
  EXPECT_EQ(parse(",\"offset\":4096,\"maxBytes\":1000", request), "");
  EXPECT_EQ(request.url, "http://127.0.0.1/a");
  EXPECT_EQ(request.dest, "/Books/a.epub");
  EXPECT_EQ(request.method, "GET");
  EXPECT_EQ(request.offset, 4096u);
  EXPECT_EQ(request.segmentLimit, 1000u);
  EXPECT_TRUE(request.resumable);
}

TEST(PluginFetchRequest, RefusesProtectedAndEscapingTargets) {
  for (const char* dest :
       {"", "/", "a.epub", "/Books/../a", "/.crosspoint/wifi.json", "//.CROSSPOINT/./opds.json.part"}) {
    PluginFetchRequest request;
    EXPECT_EQ(parse("", request, dest), BAD_TARGET) << dest;
  }
  JsonDocument noUrl;
  noUrl["dest"] = "/Books/a.epub";
  PluginFetchRequest request;
  EXPECT_STREQ(request.parse(noUrl), BAD_TARGET);
}

TEST(PluginFetchRequest, ReportsTheTargetBeforeOtherErrors) {
  PluginFetchRequest request;
  EXPECT_EQ(parse(",\"method\":\"HEAD\",\"body\":1", request, "/.crosspoint/wifi.json"), BAD_TARGET);
}

TEST(PluginFetchRequest, ChecksTheMethod) {
  PluginFetchRequest request;
  EXPECT_EQ(parse(",\"method\":\"patch\"", request), "");
  EXPECT_EQ(request.method, "PATCH");
  EXPECT_FALSE(request.resumable);
  EXPECT_EQ(parse(",\"method\":\"HEAD\""), "{\"error\":\"unsupported method\"}");
  EXPECT_EQ(parse(",\"method\":1"), "{\"error\":\"method must be a string\"}");
}

TEST(PluginFetchRequest, LimitsTheBodyAndKeepsNulBytes) {
  PluginFetchRequest request;
  EXPECT_EQ(parse(",\"body\":\"a\\u0000b\"", request), "");
  EXPECT_EQ(request.body, std::string("a\0b", 3));
  EXPECT_FALSE(request.resumable);
  EXPECT_EQ(parse(",\"body\":\"" + std::string(PluginFetchRequest::MAX_BODY_SIZE, 'x') + "\""), "");
  EXPECT_EQ(parse(",\"body\":\"" + std::string(PluginFetchRequest::MAX_BODY_SIZE + 1, 'x') + "\""),
            "{\"error\":\"body over 4KB\"}");
  EXPECT_EQ(parse(",\"body\":{}"), "{\"error\":\"body must be a string\"}");
}

TEST(PluginFetchRequest, OnlyABodylessGetTakesARange) {
  EXPECT_EQ(parse(",\"method\":\"POST\",\"offset\":1"), NEEDS_GET);
  EXPECT_EQ(parse(",\"method\":\"DELETE\",\"maxBytes\":1"), NEEDS_GET);
  EXPECT_EQ(parse(",\"body\":\"x\",\"offset\":1"), NEEDS_GET);
  EXPECT_EQ(parse(",\"body\":\"\",\"offset\":1"), "");
}

TEST(PluginFetchRequest, CapsTheSegment) {
  PluginFetchRequest request;
  EXPECT_EQ(parse(",\"maxBytes\":99999999", request), "");
  EXPECT_EQ(request.segmentLimit, PluginFetchRequest::MAX_SEGMENT_SIZE);
}

}  // namespace
