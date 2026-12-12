// Copyright 2026 Phinomenon Inc.
// Licensed under the Apache License, Version 2.0; see the LICENSE file.

// Tests of core/client/phi_telemetry_kernel: the product-analytics
// uploader's kernel. Every expectation names its source: "Windows:" is the
// Windows client's client/phi_telemetry.cc (the uploader the kernel takes
// its rules from), by function name. JSON is compared by value: both sides
// are parsed and the values compared, never the text.

#include <cstdint>
#include <cstdio>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

#include "base/json/json_reader.h"
#include "base/json/json_writer.h"
#include "base/values.h"
#include "client/phi_telemetry_kernel.h"

namespace {

namespace telemetry = phi_client::telemetry;

constexpr char kHttpsEndpoint[] = "https://collector.invalid/batch/";
constexpr char kLocalEndpoint[] = "http://127.0.0.1:9/batch/";
constexpr char kKey[] = "test-key-1";

int g_checks = 0;
int g_failures = 0;

void Fail(int line, const char* what, std::string_view detail) {
  ++g_failures;
  std::fprintf(stderr, "telemetry_kernel_test.cc:%d: %s\n%.*s\n", line, what,
               static_cast<int>(detail.size()), detail.data());
}

void ExpectEq(std::string_view actual,
              std::string_view expected,
              const char* what,
              int line) {
  ++g_checks;
  if (actual != expected) {
    Fail(line, what,
         "  expected \"" + std::string(expected) + "\"\n  actual   \"" +
             std::string(actual) + "\"");
  }
}

void ExpectTrue(bool condition, const char* what, int line) {
  ++g_checks;
  if (!condition) {
    Fail(line, what, "  is false");
  }
}

void ExpectCount(uint64_t actual,
                 uint64_t expected,
                 const char* what,
                 int line) {
  ExpectEq(std::to_string(actual), std::to_string(expected), what, line);
}

// `actual` and `expected` are both JSON texts; they are parsed and compared
// as values.
void ExpectJson(std::string_view actual,
                std::string_view expected,
                const char* what,
                int line) {
  ++g_checks;
  std::optional<base::Value> a =
      base::JSONReader::Read(actual, base::JSON_PARSE_RFC);
  std::optional<base::Value> e =
      base::JSONReader::Read(expected, base::JSON_PARSE_RFC);
  if (!e) {
    Fail(line, what, "  the expected text is not JSON");
    return;
  }
  if (!a || !(*a == *e)) {
    Fail(line, what,
         "  expected " + std::string(expected) + "\n  actual   " +
             std::string(actual));
  }
}

#define EXPECT_EQ(actual, expected) \
  ExpectEq((actual), (expected), #actual, __LINE__)
#define EXPECT_TRUE(condition) ExpectTrue((condition), #condition, __LINE__)
#define EXPECT_FALSE(condition) ExpectTrue(!(condition), #condition, __LINE__)
#define EXPECT_COUNT(actual, expected) \
  ExpectCount((actual), (expected), #actual, __LINE__)
#define EXPECT_JSON(actual, expected) \
  ExpectJson((actual), (expected), #actual, __LINE__)

// A dictionary from a JSON literal (test input only).
base::DictValue Dict(std::string_view json) {
  std::optional<base::DictValue> dict =
      base::JSONReader::ReadDict(json, base::JSON_PARSE_RFC);
  return dict ? std::move(*dict) : base::DictValue();
}

constexpr int64_t kT0 = 1765526400000;  // 2025-12-12T08:00:00.000Z

telemetry::Config TestConfig(std::string format) {
  telemetry::Config config;
  config.endpoint = kHttpsEndpoint;
  config.key = kKey;
  config.format = std::move(format);
  return config;
}

telemetry::Options TestOptions() {
  telemetry::Options options;
  options.allowed["app"] = {"from_background", "version"};
  options.allowed["bookmarks"] = {};
  return options;
}

telemetry::Identity Anonymous(const std::string& id) {
  return telemetry::Identity{id, id};
}

telemetry::Kernel MakeKernel(std::string format = "posthog") {
  return telemetry::Kernel(TestConfig(std::move(format)), TestOptions(),
                           Dict(R"({"$lib": "test-lib", "$os": "Linux"})"),
                           Anonymous("anon-1"));
}

// Windows: PhiTelemetry::Start reads analytics_endpoint, analytics_key and
// analytics_format; the pipeline stays off when the file is not JSON or the
// endpoint is missing, empty or refused by SplitEndpointUrl. A missing key
// or format is read as "".
void TestParseConfig() {
  std::optional<telemetry::Config> full = telemetry::ParseConfig(
      R"({"analytics_endpoint": "https://collector.invalid/batch/",
          "analytics_key": "test-key-1", "analytics_format": "posthog",
          "unknown_member": {"a": 1}})");
  EXPECT_TRUE(full.has_value());
  if (full) {
    EXPECT_EQ(full->endpoint, kHttpsEndpoint);
    EXPECT_EQ(full->key, kKey);
    EXPECT_EQ(full->format, "posthog");
  }

  std::optional<telemetry::Config> bare = telemetry::ParseConfig(
      R"({"analytics_endpoint": "http://127.0.0.1:9/batch/"})");
  EXPECT_TRUE(bare.has_value());
  if (bare) {
    EXPECT_EQ(bare->endpoint, kLocalEndpoint);
    EXPECT_EQ(bare->key, "");
    EXPECT_EQ(bare->format, "");
  }

  std::optional<telemetry::Config> odd = telemetry::ParseConfig(
      R"({"analytics_endpoint": "https://collector.invalid/batch/",
          "analytics_key": 7, "analytics_format": ["posthog"]})");
  EXPECT_TRUE(odd.has_value());
  if (odd) {
    EXPECT_EQ(odd->key, "");
    EXPECT_EQ(odd->format, "");
  }

  EXPECT_FALSE(telemetry::ParseConfig(
                   R"({"analytics_key": "test-key-1",
                       "analytics_format": "posthog"})")
                   .has_value());
  EXPECT_FALSE(
      telemetry::ParseConfig(R"({"analytics_endpoint": 1})").has_value());
  EXPECT_FALSE(
      telemetry::ParseConfig(R"({"analytics_endpoint": ""})").has_value());
  EXPECT_FALSE(telemetry::ParseConfig(
                   R"({"analytics_endpoint": "http://collector.invalid/"})")
                   .has_value());
  EXPECT_FALSE(telemetry::ParseConfig("").has_value());
  EXPECT_FALSE(telemetry::ParseConfig("analytics_endpoint").has_value());
  EXPECT_FALSE(
      telemetry::ParseConfig(R"({"analytics_endpoint": )").has_value());
  EXPECT_FALSE(telemetry::ParseConfig(R"(["https://collector.invalid/batch/"])")
                   .has_value());
}

// Windows: IsPrivateHost and SplitEndpointUrl.
void TestEndpointAllowed() {
  EXPECT_TRUE(telemetry::EndpointAllowed(kHttpsEndpoint));
  EXPECT_TRUE(telemetry::EndpointAllowed("https://collector.invalid"));
  EXPECT_TRUE(telemetry::EndpointAllowed("https://collector.invalid:8443/b"));
  EXPECT_TRUE(telemetry::EndpointAllowed(kLocalEndpoint));
  EXPECT_TRUE(telemetry::EndpointAllowed("http://127.255.0.1/"));
  EXPECT_TRUE(telemetry::EndpointAllowed("http://10.1.2.3:8000/batch/"));
  EXPECT_TRUE(telemetry::EndpointAllowed("http://172.16.0.1/batch/"));
  EXPECT_TRUE(telemetry::EndpointAllowed("http://172.31.255.255/batch/"));
  EXPECT_TRUE(telemetry::EndpointAllowed("http://192.168.1.20/batch/"));
  EXPECT_TRUE(telemetry::EndpointAllowed("http://localhost:8080/batch/"));
  EXPECT_TRUE(telemetry::EndpointAllowed("http://localhost"));
  EXPECT_TRUE(telemetry::EndpointAllowed("http://127.0.0.1:65535/"));
  EXPECT_TRUE(telemetry::EndpointAllowed("http://127.0.0.1:000080/"));

  EXPECT_FALSE(telemetry::EndpointAllowed("http://172.32.0.1/batch/"));
  EXPECT_FALSE(telemetry::EndpointAllowed("http://172.15.0.1/batch/"));
  EXPECT_FALSE(telemetry::EndpointAllowed("http://192.169.0.1/batch/"));
  // A public literal (a documentation address).
  EXPECT_FALSE(telemetry::EndpointAllowed("http://203.0.113.5/batch/"));
  EXPECT_FALSE(telemetry::EndpointAllowed("http://collector.invalid/batch/"));
  EXPECT_FALSE(telemetry::EndpointAllowed("http://127.0.0/batch/"));
  EXPECT_FALSE(telemetry::EndpointAllowed("http://127.0.0.1.5/batch/"));
  EXPECT_FALSE(telemetry::EndpointAllowed("http://127.0.0.256/batch/"));
  EXPECT_FALSE(telemetry::EndpointAllowed("http://127.0.0.1000/batch/"));
  EXPECT_FALSE(telemetry::EndpointAllowed("ftp://collector.invalid/batch/"));
  EXPECT_FALSE(telemetry::EndpointAllowed(""));
  EXPECT_FALSE(telemetry::EndpointAllowed("https://"));
  EXPECT_FALSE(telemetry::EndpointAllowed("http://"));
  EXPECT_FALSE(telemetry::EndpointAllowed("https:///batch/"));
  EXPECT_FALSE(telemetry::EndpointAllowed("HTTPS://collector.invalid/"));
  EXPECT_FALSE(telemetry::EndpointAllowed("https://collector.invalid:0/"));
  EXPECT_FALSE(telemetry::EndpointAllowed("http://127.0.0.1:0/"));
  EXPECT_FALSE(telemetry::EndpointAllowed("http://127.0.0.1:65536/"));
  EXPECT_FALSE(telemetry::EndpointAllowed("http://127.0.0.1:99999999999/"));
  EXPECT_FALSE(telemetry::EndpointAllowed("http://127.0.0.1:8o/"));
  EXPECT_FALSE(telemetry::EndpointAllowed("http://127.0.0.1:/"));
  EXPECT_FALSE(telemetry::EndpointAllowed("http://:80/"));
}

// Windows: ScrubProperties, applied in RecordEvent before the event is
// queued. An unregistered module sends "{}" and counts nothing; a key off
// the list is dropped and counted; a kept value is copied as it is.
void TestRecordFilters() {
  telemetry::Kernel kernel = MakeKernel();
  kernel.Record("app", "Application Opened",
                Dict(R"({"from_background": false, "secret": "x",
                         "version": {"major": 1, "parts": [1, "b"]}})"),
                kT0);
  kernel.Record("unknown_module", "Something", Dict(R"({"a": 1, "b": 2})"),
                kT0 + 1);
  kernel.Record("bookmarks", "Bookmark Added", Dict(R"({"c": 3})"), kT0 + 2);
  EXPECT_JSON(kernel.SpoolText(), R"({"batch": [
      {"module": "app", "event": "Application Opened", "ts": 1765526400000,
       "distinct_id": "anon-1",
       "properties": {"from_background": false,
                      "version": {"major": 1, "parts": [1, "b"]}}},
      {"module": "unknown_module", "event": "Something", "ts": 1765526400001,
       "distinct_id": "anon-1", "properties": {}},
      {"module": "bookmarks", "event": "Bookmark Added", "ts": 1765526400002,
       "distinct_id": "anon-1", "properties": {}}]})");
  EXPECT_COUNT(kernel.stats().scrubbed, 2);
  EXPECT_COUNT(kernel.stats().queued, 3);
  EXPECT_COUNT(kernel.stats().dropped, 0);
  EXPECT_TRUE(kernel.spool_dirty());
  kernel.MarkSpoolWritten();
  EXPECT_FALSE(kernel.spool_dirty());
}

// Windows: RecordEvent drops the oldest event above kMaxQueuedEvents (2000).
void TestCap() {
  telemetry::Kernel kernel = MakeKernel();
  for (int i = 0; i < 2001; ++i) {
    kernel.Record("app", "E" + std::to_string(i), base::DictValue(), kT0 + i);
  }
  EXPECT_COUNT(kernel.stats().queued, 2000);
  EXPECT_COUNT(kernel.stats().dropped, 1);
  std::optional<base::DictValue> spool =
      base::JSONReader::ReadDict(kernel.SpoolText(), base::JSON_PARSE_RFC);
  const base::ListValue* rows = spool ? spool->FindList("batch") : nullptr;
  EXPECT_TRUE(rows != nullptr);
  if (rows) {
    EXPECT_COUNT(rows->size(), 2000);
    const base::DictValue* first = rows->front().GetIfDict();
    const base::DictValue* last = rows->back().GetIfDict();
    EXPECT_TRUE(first && last);
    if (first && last) {
      EXPECT_EQ(*first->FindString("event"), "E1");
      EXPECT_EQ(*last->FindString("event"), "E2000");
    }
  }
}

// Windows: LoadSpool reads back what WriteSpool wrote, applies today's
// allow-list again, skips a row without an event name and keeps the bound.
// The per-row distinct_id is the kernel's own addition: a Windows spool has
// none, and its rows take the current id.
void TestSpoolRoundTrip() {
  telemetry::Kernel first = MakeKernel();
  first.Record("app", "A", Dict(R"({"version": "1.2"})"), kT0);
  first.Record("bookmarks", "B", base::DictValue(), kT0 + 5);
  first.Record("app", "C", Dict(R"({"from_background": true})"), kT0 + 9);
  const std::string text = first.SpoolText();

  telemetry::Kernel second =
      telemetry::Kernel(TestConfig("posthog"), TestOptions(), base::DictValue(),
                        Anonymous("anon-2"));
  second.LoadSpool(text);
  EXPECT_JSON(second.SpoolText(), text);
  EXPECT_COUNT(second.stats().queued, 3);
  EXPECT_TRUE(second.spool_dirty());

  // An edited or older spool: rows without an event, a row that is not an
  // object, a key the list does not hold, properties that are not an
  // object, a row without a distinct_id (the Windows shape) or with one that
  // is not a string.
  telemetry::Kernel edited = MakeKernel();
  edited.LoadSpool(R"({"batch": [
      {"module": "app", "ts": 1765526400000, "properties": {}},
      {"module": "app", "event": "", "ts": 1765526400000},
      7,
      {"module": "app", "event": "Kept", "ts": 1765526400001,
       "distinct_id": "sub-9",
       "properties": {"version": "2", "url": "u", "title": "t"}},
      {"module": "app", "event": "Windows", "ts": 1765526400002,
       "properties": {"version": "3"}},
      {"module": "app", "event": "Odd", "ts": 1765526400003,
       "distinct_id": 5, "properties": ["version"]},
      {"event": "NoModule"},
      {"module": "app", "event": "EmptyId", "ts": 1765526400004,
       "distinct_id": ""},
      {"module": "app", "event": "FarTs", "ts": 1e300}]})");
  EXPECT_JSON(edited.SpoolText(), R"({"batch": [
      {"module": "app", "event": "Kept", "ts": 1765526400001,
       "distinct_id": "sub-9", "properties": {"version": "2"}},
      {"module": "app", "event": "Windows", "ts": 1765526400002,
       "distinct_id": "anon-1", "properties": {"version": "3"}},
      {"module": "app", "event": "Odd", "ts": 1765526400003,
       "distinct_id": "anon-1", "properties": {}},
      {"module": "", "event": "NoModule", "ts": 0.0,
       "distinct_id": "anon-1", "properties": {}},
      {"module": "app", "event": "EmptyId", "ts": 1765526400004,
       "distinct_id": "anon-1", "properties": {}},
      {"module": "app", "event": "FarTs", "ts": 0.0,
       "distinct_id": "anon-1", "properties": {}}]})");
  EXPECT_COUNT(edited.stats().scrubbed, 2);

  // Text that is not a spool adds nothing.
  for (const char* garbage :
       {"", "not json", "[]", R"({"batch": 3})", R"({"rows": []})",
        R"({"batch": [{"module": "app", "event": "X"})"}) {
    telemetry::Kernel kernel = MakeKernel();
    kernel.LoadSpool(garbage);
    EXPECT_COUNT(kernel.stats().queued, 0);
    EXPECT_EQ(kernel.SpoolText(), "");
    EXPECT_FALSE(kernel.spool_dirty());
  }

  // A spool over the bound keeps the newest 2000.
  base::ListValue rows;
  for (int i = 0; i < 2100; ++i) {
    base::DictValue row;
    row.Set("module", "app");
    row.Set("event", "E" + std::to_string(i));
    row.Set("ts", static_cast<double>(kT0 + i));
    rows.Append(std::move(row));
  }
  base::DictValue big;
  big.Set("batch", std::move(rows));
  telemetry::Kernel kernel = MakeKernel();
  kernel.LoadSpool(base::WriteJson(big).value_or(""));
  EXPECT_COUNT(kernel.stats().queued, 2000);
  EXPECT_COUNT(kernel.stats().dropped, 100);
  std::optional<base::DictValue> spool =
      base::JSONReader::ReadDict(kernel.SpoolText(), base::JSON_PARSE_RFC);
  const base::ListValue* kept = spool ? spool->FindList("batch") : nullptr;
  EXPECT_TRUE(kept && kept->size() == 2000 && kept->front().is_dict());
  if (kept && kept->size() == 2000 && kept->front().is_dict()) {
    EXPECT_EQ(*kept->front().GetDict().FindString("event"), "E100");
  }
}

// Windows: BuildBatchBody. With format "posthog": PostHog's /batch/ shape,
// "api_key" at the top, and per event the name, the properties (the sender
// stamps, then the event's own, then distinct_id and phi_module) and an
// ISO-8601 UTC timestamp with milliseconds. Any other format: the generic
// envelope, the spool's shape without the per-row id. At most batch_events
// events, from the front; the queue is left as it is.
void TestBatchBody() {
  telemetry::Options options = TestOptions();
  options.batch_events = 3;
  options.allowed["order"] = {"$os", "distinct_id", "phi_module", "n"};
  telemetry::Kernel kernel(TestConfig("posthog"), std::move(options),
                           Dict(R"({"$lib": "test-lib", "$os": "Linux"})"),
                           Anonymous("anon-1"));
  kernel.LoadSpool(R"({"batch": [{"module": "app", "event": "Earlier",
      "ts": 951868800001, "distinct_id": "sub-9", "properties": {}}]})");
  kernel.Record("app", "Epoch", Dict(R"({"version": "1.2"})"), 0);
  kernel.Record("order", "Order",
                Dict(R"({"$os": "Own", "distinct_id": "forged",
                         "phi_module": "forged", "n": 2})"),
                1709210096789);
  kernel.Record("app", "Fourth", base::DictValue(), 1798761599999);
  EXPECT_JSON(kernel.BatchBody(), R"({"api_key": "test-key-1", "batch": [
      {"event": "Earlier", "timestamp": "2000-03-01T00:00:00.001Z",
       "properties": {"$lib": "test-lib", "$os": "Linux",
                      "distinct_id": "sub-9", "phi_module": "app"}},
      {"event": "Epoch", "timestamp": "1970-01-01T00:00:00.000Z",
       "properties": {"$lib": "test-lib", "$os": "Linux", "version": "1.2",
                      "distinct_id": "anon-1", "phi_module": "app"}},
      {"event": "Order", "timestamp": "2024-02-29T12:34:56.789Z",
       "properties": {"$lib": "test-lib", "$os": "Own", "n": 2,
                      "distinct_id": "anon-1", "phi_module": "order"}}]})");
  EXPECT_COUNT(kernel.stats().queued, 4);

  telemetry::Kernel last(TestConfig("posthog"), TestOptions(),
                         base::DictValue(), Anonymous("anon-1"));
  last.Record("bookmarks", "Last", base::DictValue(), 1798761599999);
  EXPECT_JSON(last.BatchBody(), R"({"api_key": "test-key-1", "batch": [
      {"event": "Last", "timestamp": "2026-12-31T23:59:59.999Z",
       "properties": {"distinct_id": "anon-1", "phi_module": "bookmarks"}}]})");

  telemetry::Kernel generic = MakeKernel("");
  generic.Record("app", "A", Dict(R"({"version": "1.2"})"), kT0);
  generic.Record("unknown_module", "B", Dict(R"({"x": 1})"), kT0 + 1);
  EXPECT_JSON(generic.BatchBody(), R"({"batch": [
      {"module": "app", "event": "A", "ts": 1765526400000,
       "properties": {"version": "1.2"}},
      {"module": "unknown_module", "event": "B", "ts": 1765526400001,
       "properties": {}}]})");
  EXPECT_JSON(MakeKernel("generic").BatchBody(), R"({"batch": []})");
}

}  // namespace

int main() {
  TestParseConfig();
  TestEndpointAllowed();
  TestRecordFilters();
  TestCap();
  TestSpoolRoundTrip();
  TestBatchBody();
  if (g_failures != 0) {
    std::fprintf(stderr, "telemetry_kernel_test: %d of %d checks failed\n",
                 g_failures, g_checks);
    return 1;
  }
  std::printf("telemetry_kernel_test: %d checks passed\n", g_checks);
  return 0;
}
