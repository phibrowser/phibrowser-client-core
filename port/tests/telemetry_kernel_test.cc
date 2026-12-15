// Copyright 2026 Phinomenon Inc.
// Licensed under the Apache License, Version 2.0; see the LICENSE file.

// Tests of core/client/phi_telemetry_kernel: the product-analytics
// uploader's kernel. Every expectation names its source: "Windows:" is the
// Windows client's client/phi_telemetry.cc (the uploader the kernel takes
// its rules from), by function name. JSON is compared by value: both sides
// are parsed and the values compared, never the text.

#include <cstdint>
#include <cstdio>
#include <functional>
#include <memory>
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

// A spool row's or a body row's "event", or "<none>".
std::string EventName(const base::DictValue& row) {
  const std::string* name = row.FindString("event");
  return name ? *name : std::string("<none>");
}

constexpr int64_t kT0 = 1765526400000;  // 2025-12-12T08:00:00.000Z

// A Poll result as text: "upload <id> <events>" or "wait <ms>".
std::string Describe(const telemetry::Step& step) {
  if (step.upload) {
    return "upload " + std::to_string(step.upload->id) + " " +
           std::to_string(step.upload->events);
  }
  return "wait " + std::to_string(step.wait_ms);
}

// The body Poll hands out at `now_ms`, or "<no upload>".
std::string Body(telemetry::Kernel& kernel, int64_t now_ms) {
  telemetry::Step step = kernel.Poll(now_ms);
  return step.upload ? step.upload->body : std::string("<no upload>");
}

// The event names of the spool, in order, joined by spaces.
std::string SpoolNames(const telemetry::Kernel& kernel) {
  std::optional<base::DictValue> spool =
      base::JSONReader::ReadDict(kernel.SpoolText(), base::JSON_PARSE_RFC);
  const base::ListValue* rows = spool ? spool->FindList("batch") : nullptr;
  if (!rows) {
    return "<no spool>";
  }
  std::string names;
  for (const base::Value& row : *rows) {
    names += (names.empty() ? "" : " ") +
             (row.is_dict() ? EventName(row.GetDict()) : "<not a row>");
  }
  return names;
}

telemetry::Config TestConfig(std::string format) {
  telemetry::Config config;
  config.endpoint = kHttpsEndpoint;
  config.key = kKey;
  config.format = std::move(format);
  return config;
}

// The UUID-shaped event id number `n` of the series `tag` (one hex digit).
std::string TestId(char tag, int n) {
  std::string digits = std::to_string(n);
  return "00000000-0000-4000-8000-" + std::string(1, tag) +
         std::string(11 - digits.size(), '0') + digits;
}

// Event ids TestId(tag, 1), TestId(tag, 2), ... in the order they are asked
// for: the host's generator stood in for, so that every id in a test is
// known.
std::function<std::string()> CountingIds(char tag) {
  auto count = std::make_shared<int>(0);
  return [tag, count] { return TestId(tag, ++*count); };
}

telemetry::Options TestOptions() {
  telemetry::Options options;
  options.new_event_id = CountingIds('e');
  options.allowed["app"] = {"from_background", "version"};
  options.allowed["bookmarks"] = {};
  options.consent_mode = telemetry::ConsentMode::kGatesIdentity;
  return options;
}

telemetry::Identity Anonymous(const std::string& id) {
  return telemetry::Identity{id, id};
}

telemetry::Kernel MakeKernel(std::string format = "posthog") {
  return telemetry::Kernel(TestConfig(std::move(format)), TestOptions(),
                           Dict(R"({"$lib": "test-lib", "$os": "Linux"})"),
                           Anonymous("anon-1"), 0);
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
      {"module": "app", "event": "Application Opened",
       "uuid": "00000000-0000-4000-8000-e00000000001",
       "ts": 1765526400000,
       "distinct_id": "anon-1",
       "properties": {"from_background": false,
                      "version": {"major": 1, "parts": [1, "b"]}}},
      {"module": "unknown_module", "event": "Something",
       "uuid": "00000000-0000-4000-8000-e00000000002",
       "ts": 1765526400001,
       "distinct_id": "anon-1", "properties": {}},
      {"module": "bookmarks", "event": "Bookmark Added",
       "uuid": "00000000-0000-4000-8000-e00000000003",
       "ts": 1765526400002,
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
  EXPECT_COUNT(rows ? rows->size() : 0, 2000);
  if (rows && rows->size() == 2000) {
    const base::DictValue* first = rows->front().GetIfDict();
    const base::DictValue* last = rows->back().GetIfDict();
    EXPECT_TRUE(first && last);
    if (first && last) {
      EXPECT_EQ(EventName(*first), "E1");
      EXPECT_EQ(EventName(*last), "E2000");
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
                        Anonymous("anon-2"), 0);
  second.LoadSpool(text);
  EXPECT_JSON(second.SpoolText(), text);
  EXPECT_COUNT(second.stats().queued, 3);
  EXPECT_TRUE(second.spool_dirty());

  // An edited or older spool: rows without an event, a row that is not an
  // object, a "$" name other than $identify (refused as Record refuses it), a
  // key the list does not hold, properties that are not an object, a row
  // without a distinct_id (the Windows shape) or with one that is not a string.
  telemetry::Kernel edited = MakeKernel();
  edited.LoadSpool(R"({"batch": [
      {"module": "app", "ts": 1765526400000, "properties": {"url": "u"}},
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
      {"module": "app", "event": "FarTs", "ts": 1e300},
      {"module": "app", "event": "BeforeEpoch", "ts": -1},
      {"module": "app", "event": "$pageview", "ts": 1765526400005}]})");
  EXPECT_JSON(edited.SpoolText(), R"({"batch": [
      {"module": "app", "event": "Kept",
       "uuid": "00000000-0000-4000-8000-e00000000001", "ts": 1765526400001,
       "distinct_id": "sub-9", "properties": {"version": "2"}},
      {"module": "app", "event": "Windows",
       "uuid": "00000000-0000-4000-8000-e00000000002", "ts": 1765526400002,
       "distinct_id": "anon-1", "properties": {"version": "3"}},
      {"module": "app", "event": "Odd",
       "uuid": "00000000-0000-4000-8000-e00000000003", "ts": 1765526400003,
       "distinct_id": "anon-1", "properties": {}},
      {"module": "", "event": "NoModule",
       "uuid": "00000000-0000-4000-8000-e00000000004", "ts": 0.0,
       "distinct_id": "anon-1", "properties": {}},
      {"module": "app", "event": "EmptyId",
       "uuid": "00000000-0000-4000-8000-e00000000005", "ts": 1765526400004,
       "distinct_id": "anon-1", "properties": {}},
      {"module": "app", "event": "FarTs",
       "uuid": "00000000-0000-4000-8000-e00000000006", "ts": 0.0,
       "distinct_id": "anon-1", "properties": {}},
      {"module": "app", "event": "BeforeEpoch",
       "uuid": "00000000-0000-4000-8000-e00000000007", "ts": 0.0,
       "distinct_id": "anon-1", "properties": {}}]})");
  // "url" of the nameless row too (Windows: LoadSpool scrubs, then skips).
  EXPECT_COUNT(edited.stats().scrubbed, 3);
  // The "$pageview" row is refused and counted, as Record refuses it.
  EXPECT_COUNT(edited.stats().dropped, 1);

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
    EXPECT_EQ(EventName(kept->front().GetDict()), "E100");
  }
}

// Windows: BuildBatchBody. With format "posthog": PostHog's /batch/ shape,
// "api_key" at the top, and per event the name, the properties (the sender
// stamps, then the event's own, then distinct_id and phi_module) and an
// ISO-8601 UTC timestamp with milliseconds. Any other format: the generic
// envelope, the spool's shape without the per-row id. At most batch_events
// events, from the front.
void TestBatchBody() {
  telemetry::Options options = TestOptions();
  options.batch_events = 3;
  options.allowed["order"] = {"$os", "distinct_id", "phi_module", "n"};
  telemetry::Kernel kernel(TestConfig("posthog"), std::move(options),
                           Dict(R"({"$lib": "test-lib", "$os": "Linux"})"),
                           Anonymous("anon-1"), 0);
  kernel.LoadSpool(R"({"batch": [{"module": "app", "event": "Earlier",
      "ts": 951868800001, "distinct_id": "sub-9", "properties": {}}]})");
  kernel.Record("app", "Epoch", Dict(R"({"version": "1.2"})"), 0);
  kernel.Record("order", "Order",
                Dict(R"({"$os": "Own", "distinct_id": "forged",
                         "phi_module": "forged", "n": 2})"),
                1709210096789);
  kernel.Record("app", "Fourth", base::DictValue(), 1798761599999);
  EXPECT_JSON(Body(kernel, 0), R"({"api_key": "test-key-1", "batch": [
      {"event": "Earlier", "uuid": "00000000-0000-4000-8000-e00000000001",
       "timestamp": "2000-03-01T00:00:00.001Z",
       "properties": {"$lib": "test-lib", "$os": "Linux",
                      "distinct_id": "sub-9", "phi_module": "app"}},
      {"event": "Epoch", "uuid": "00000000-0000-4000-8000-e00000000002",
       "timestamp": "1970-01-01T00:00:00.000Z",
       "properties": {"$lib": "test-lib", "$os": "Linux", "version": "1.2",
                      "distinct_id": "anon-1", "phi_module": "app"}},
      {"event": "Order", "uuid": "00000000-0000-4000-8000-e00000000003",
       "timestamp": "2024-02-29T12:34:56.789Z",
       "properties": {"$lib": "test-lib", "$os": "Own", "n": 2,
                      "distinct_id": "anon-1", "phi_module": "order"}}]})");
  // The upload is still out: the queue keeps all four.
  EXPECT_COUNT(kernel.stats().queued, 4);

  telemetry::Kernel last(TestConfig("posthog"), TestOptions(),
                         base::DictValue(), Anonymous("anon-1"), 0);
  last.Record("bookmarks", "Last", base::DictValue(), 1798761599999);
  EXPECT_JSON(Body(last, 0), R"({"api_key": "test-key-1", "batch": [
      {"event": "Last",
       "uuid": "00000000-0000-4000-8000-e00000000001",
       "timestamp": "2026-12-31T23:59:59.999Z",
       "properties": {"distinct_id": "anon-1", "phi_module": "bookmarks"}}]})");

  telemetry::Kernel generic = MakeKernel("");
  generic.Record("app", "A", Dict(R"({"version": "1.2"})"), kT0);
  generic.Record("unknown_module", "B", Dict(R"({"x": 1})"), kT0 + 1);
  EXPECT_JSON(Body(generic, 0), R"({"batch": [
      {"module": "app", "event": "A", "ts": 1765526400000,
       "properties": {"version": "1.2"}},
      {"module": "unknown_module", "event": "B", "ts": 1765526400001,
       "properties": {}}]})");
  // Nothing queued: no body at all.
  telemetry::Kernel empty = MakeKernel("generic");
  EXPECT_EQ(Describe(empty.Poll(0)), "wait 30000");
  EXPECT_EQ(Describe(empty.Poll(29999)), "wait 1");
  EXPECT_EQ(Describe(empty.Poll(30000)), "wait 30000");
  EXPECT_EQ(Describe(empty.Poll(30001)), "wait 29999");

  // A wall-clock time outside 1970..9999 is clamped (not the Windows
  // client's: its formatting of such a time is undefined).
  telemetry::Kernel clamped(TestConfig("posthog"), TestOptions(),
                            base::DictValue(), Anonymous("anon-1"), 0);
  clamped.Record("bookmarks", "Before", base::DictValue(), -5);
  clamped.Record("bookmarks", "After", base::DictValue(), 253402300800000);
  EXPECT_JSON(Body(clamped, 0), R"({"api_key": "test-key-1", "batch": [
      {"event": "Before", "uuid": "00000000-0000-4000-8000-e00000000001",
       "timestamp": "1970-01-01T00:00:00.000Z",
       "properties": {"distinct_id": "anon-1", "phi_module": "bookmarks"}},
      {"event": "After", "uuid": "00000000-0000-4000-8000-e00000000002",
       "timestamp": "9999-12-31T23:59:59.999Z",
       "properties": {"distinct_id": "anon-1", "phi_module": "bookmarks"}}]})");
}

// A kernel in the given consent mode with the default waits.
telemetry::Kernel ModeKernel(telemetry::ConsentMode mode,
                             int64_t now_ms,
                             size_t batch_events = 64,
                             size_t max_queued = 2000) {
  telemetry::Options options = TestOptions();
  options.consent_mode = mode;
  options.batch_events = batch_events;
  options.max_queued = max_queued;
  options.identity_set_keys = {"chromium_metrics_client_id"};
  return telemetry::Kernel(TestConfig("posthog"), std::move(options),
                           base::DictValue(), Anonymous("anon-1"), now_ms);
}

telemetry::Kernel IdentityModeKernel(int64_t now_ms,
                                     size_t batch_events = 64,
                                     size_t max_queued = 2000) {
  return ModeKernel(telemetry::ConsentMode::kGatesIdentity, now_ms,
                    batch_events, max_queued);
}

void RecordNamed(telemetry::Kernel& kernel, const std::string& name) {
  kernel.Record("bookmarks", name, base::DictValue(), kT0);
}

// Windows: RunUploadLoop's first wait is kIdleFlushMs (30 s), so a spool
// reloaded at start goes out 30 s later when no event comes first.
void TestIdleWaitSendsReloadedSpool() {
  telemetry::Kernel kernel = IdentityModeKernel(1000);
  kernel.LoadSpool(R"({"batch": [
      {"module": "bookmarks", "event": "A", "ts": 1},
      {"module": "bookmarks", "event": "B", "ts": 2},
      {"module": "bookmarks", "event": "C", "ts": 3}]})");
  EXPECT_EQ(Describe(kernel.Poll(1000)), "wait 30000");
  EXPECT_EQ(Describe(kernel.Poll(20000)), "wait 11000");
  EXPECT_EQ(Describe(kernel.Poll(31000)), "upload 1 3");
  EXPECT_EQ(Describe(kernel.Poll(31200)), "wait -1");
  kernel.MarkSpoolWritten();
  kernel.OnUploadResult(1, true, 200, 31500);
  EXPECT_COUNT(kernel.stats().sent, 3);
  EXPECT_COUNT(kernel.stats().queued, 0);
  EXPECT_COUNT(kernel.stats().last_status, 200);
  EXPECT_TRUE(kernel.spool_dirty());
  EXPECT_EQ(kernel.SpoolText(), "");
  EXPECT_EQ(Describe(kernel.Poll(31500)), "wait 30000");
}

// Windows: after a success the loop waits again (RunUploadLoop); a long
// queue goes one batch per wake-up or per 30 s, not all at once.
void TestLongQueueDrainsOneBatchPerWake() {
  telemetry::Kernel kernel = IdentityModeKernel(0);
  for (int i = 0; i < 150; ++i) {
    RecordNamed(kernel, "E" + std::to_string(i));
  }
  EXPECT_EQ(Describe(kernel.Poll(0)), "upload 1 64");
  kernel.OnUploadResult(1, true, 200, 100);
  EXPECT_EQ(Describe(kernel.Poll(100)), "wait 30000");
  EXPECT_EQ(Describe(kernel.Poll(30099)), "wait 1");
  EXPECT_EQ(Describe(kernel.Poll(30100)), "upload 2 64");
  kernel.OnUploadResult(2, true, 204, 30200);
  EXPECT_EQ(Describe(kernel.Poll(30200)), "wait 30000");
  RecordNamed(kernel, "E150");
  EXPECT_EQ(Describe(kernel.Poll(31000)), "upload 3 23");
  kernel.OnUploadResult(3, true, 200, 31100);
  EXPECT_COUNT(kernel.stats().sent, 151);
  EXPECT_COUNT(kernel.stats().queued, 0);
}

// Windows: wake_ is an auto-reset event; one set while a request is out
// makes the next wait return at once.
void TestEventDuringRequestSendsNext() {
  telemetry::Kernel kernel = IdentityModeKernel(0);
  RecordNamed(kernel, "A");
  EXPECT_EQ(Describe(kernel.Poll(0)), "upload 1 1");
  RecordNamed(kernel, "B");
  EXPECT_EQ(Describe(kernel.Poll(10)), "wait -1");
  kernel.OnUploadResult(1, true, 200, 20);
  EXPECT_EQ(Describe(kernel.Poll(20)), "upload 2 1");
  EXPECT_EQ(SpoolNames(kernel), "B");
}

// Windows: RunUploadLoop's back-off: 5 s, doubled after each failure up to
// 10 min (kBackoffStartMs, kBackoffMaxMs). Transport failures and 5xx are
// retried, the batch back at the front.
void TestBackoffDoublesToCap() {
  telemetry::Kernel kernel = IdentityModeKernel(0);
  RecordNamed(kernel, "A");
  const int64_t waits[] = {5000,   10000,  20000,  40000,  80000,
                           160000, 320000, 600000, 600000, 600000};
  int64_t now = 0;
  int id = 1;
  for (int64_t wait : waits) {
    EXPECT_EQ(Describe(kernel.Poll(now)),
              "upload " + std::to_string(id) + " 1");
    const bool transport_ok = id % 2 == 0;
    kernel.OnUploadResult(id, transport_ok, transport_ok ? 503 : 0, now);
    EXPECT_EQ(Describe(kernel.Poll(now)), "wait " + std::to_string(wait));
    EXPECT_EQ(Describe(kernel.Poll(now + wait - 1)), "wait 1");
    now += wait;
    ++id;
  }
  EXPECT_COUNT(kernel.stats().failures, 10);
  EXPECT_COUNT(kernel.stats().last_status, 503);
  EXPECT_COUNT(kernel.stats().queued, 1);
  EXPECT_COUNT(kernel.stats().dropped, 0);
  EXPECT_EQ(SpoolNames(kernel), "A");
}

// Windows: a 4xx is the collector refusing this payload: dropped and
// counted, no back-off, and a back-off already running ends.
void TestClientErrorDoesNotBackOff() {
  telemetry::Kernel kernel = IdentityModeKernel(0);
  RecordNamed(kernel, "A");
  RecordNamed(kernel, "B");
  EXPECT_EQ(Describe(kernel.Poll(0)), "upload 1 2");
  kernel.OnUploadResult(1, true, 400, 50);
  EXPECT_COUNT(kernel.stats().dropped, 2);
  EXPECT_COUNT(kernel.stats().failures, 1);
  EXPECT_COUNT(kernel.stats().queued, 0);
  EXPECT_COUNT(kernel.stats().last_status, 400);
  EXPECT_EQ(Describe(kernel.Poll(50)), "wait 30000");

  RecordNamed(kernel, "C");
  EXPECT_EQ(Describe(kernel.Poll(100)), "upload 2 1");
  kernel.OnUploadResult(2, true, 500, 100);
  EXPECT_EQ(Describe(kernel.Poll(100)), "wait 5000");
  EXPECT_EQ(Describe(kernel.Poll(5100)), "upload 3 1");
  kernel.OnUploadResult(3, true, 404, 5100);
  EXPECT_EQ(Describe(kernel.Poll(5100)), "wait 30000");
  RecordNamed(kernel, "D");
  EXPECT_EQ(Describe(kernel.Poll(5200)), "upload 4 1");
  kernel.OnUploadResult(4, false, 0, 5200);
  EXPECT_EQ(Describe(kernel.Poll(5200)), "wait 5000");
}

// A new event cuts a back-off short (Windows: RecordEvent sets wake_, which
// ends the back-off's wait); the returned batch goes first.
void TestEventCutsBackoffShort() {
  telemetry::Kernel kernel = IdentityModeKernel(0);
  RecordNamed(kernel, "A");
  EXPECT_EQ(Describe(kernel.Poll(0)), "upload 1 1");
  kernel.OnUploadResult(1, false, 0, 0);
  EXPECT_EQ(Describe(kernel.Poll(0)), "wait 5000");
  RecordNamed(kernel, "B");
  telemetry::Step step = kernel.Poll(1000);
  EXPECT_EQ(Describe(step), "upload 2 2");
  std::optional<base::DictValue> body =
      step.upload
          ? base::JSONReader::ReadDict(step.upload->body, base::JSON_PARSE_RFC)
          : std::nullopt;
  const base::ListValue* rows = body ? body->FindList("batch") : nullptr;
  EXPECT_TRUE(rows && rows->size() == 2);
  if (rows && rows->size() == 2 && (*rows)[0].is_dict() &&
      (*rows)[1].is_dict()) {
    EXPECT_EQ(EventName((*rows)[0].GetDict()), "A");
    EXPECT_EQ(EventName((*rows)[1].GetDict()), "B");
  }
}

// Windows: a success resets the back-off.
void TestSuccessResetsBackoff() {
  telemetry::Kernel kernel = IdentityModeKernel(0);
  RecordNamed(kernel, "A");
  EXPECT_EQ(Describe(kernel.Poll(0)), "upload 1 1");
  kernel.OnUploadResult(1, false, 0, 0);
  EXPECT_EQ(Describe(kernel.Poll(5000)), "upload 2 1");
  kernel.OnUploadResult(2, false, 0, 5000);
  EXPECT_EQ(Describe(kernel.Poll(5000)), "wait 10000");
  EXPECT_EQ(Describe(kernel.Poll(15000)), "upload 3 1");
  kernel.OnUploadResult(3, true, 200, 15000);
  EXPECT_EQ(Describe(kernel.Poll(15000)), "wait 30000");
  RecordNamed(kernel, "B");
  EXPECT_EQ(Describe(kernel.Poll(15000)), "upload 4 1");
  kernel.OnUploadResult(4, false, 0, 15000);
  EXPECT_EQ(Describe(kernel.Poll(15000)), "wait 5000");
}

// A result for an id that is not out changes nothing; nor does a second
// result for one already handled.
void TestStaleResultIgnored() {
  telemetry::Kernel kernel = IdentityModeKernel(0);
  RecordNamed(kernel, "A");
  EXPECT_EQ(Describe(kernel.Poll(0)), "upload 1 1");
  kernel.MarkSpoolWritten();
  kernel.OnUploadResult(7, true, 200, 10);
  kernel.OnUploadResult(0, true, 200, 10);
  EXPECT_EQ(Describe(kernel.Poll(10)), "wait -1");
  EXPECT_COUNT(kernel.stats().sent, 0);
  EXPECT_COUNT(kernel.stats().queued, 1);
  EXPECT_FALSE(kernel.spool_dirty());
  kernel.OnUploadResult(1, true, 200, 20);
  kernel.OnUploadResult(1, false, 0, 30);
  EXPECT_COUNT(kernel.stats().sent, 1);
  EXPECT_COUNT(kernel.stats().failures, 0);
  EXPECT_EQ(Describe(kernel.Poll(30)), "wait 29990");
}

// No flush call at exit: the spool text is right at any moment, and the
// batch that is out stays in it until its result.
void TestSpoolHoldsUploadInFlight() {
  telemetry::Kernel kernel = IdentityModeKernel(0);
  RecordNamed(kernel, "A");
  RecordNamed(kernel, "B");
  EXPECT_EQ(Describe(kernel.Poll(0)), "upload 1 2");
  EXPECT_EQ(SpoolNames(kernel), "A B");
  RecordNamed(kernel, "C");
  EXPECT_EQ(SpoolNames(kernel), "A B C");
  kernel.OnUploadResult(1, true, 200, 10);
  EXPECT_EQ(SpoolNames(kernel), "C");
}

// Windows: the bound applies to the queue without the batch that is out
// (RecordEvent), and again when a failed batch comes back (ReturnBatch).
void TestBoundWithUploadInFlight() {
  telemetry::Kernel kernel = IdentityModeKernel(0, 2, 3);
  RecordNamed(kernel, "A");
  RecordNamed(kernel, "B");
  RecordNamed(kernel, "C");
  EXPECT_EQ(Describe(kernel.Poll(0)), "upload 1 2");
  RecordNamed(kernel, "D");
  RecordNamed(kernel, "E");
  EXPECT_COUNT(kernel.stats().dropped, 0);
  RecordNamed(kernel, "F");
  EXPECT_COUNT(kernel.stats().dropped, 1);
  EXPECT_EQ(SpoolNames(kernel), "A B D E F");
  kernel.OnUploadResult(1, false, 0, 10);
  EXPECT_COUNT(kernel.stats().dropped, 3);
  EXPECT_EQ(SpoolNames(kernel), "D E F");
}

// A clock that goes back counts as no time passed.
void TestClockGoingBack() {
  telemetry::Kernel kernel = IdentityModeKernel(50000);
  EXPECT_EQ(Describe(kernel.Poll(40000)), "wait 30000");
  RecordNamed(kernel, "A");
  EXPECT_EQ(Describe(kernel.Poll(60000)), "upload 1 1");
  kernel.OnUploadResult(1, false, 0, 60000);
  EXPECT_EQ(Describe(kernel.Poll(59000)), "wait 5000");
  EXPECT_EQ(Describe(kernel.Poll(64999)), "wait 1");
  EXPECT_EQ(Describe(kernel.Poll(65000)), "upload 2 1");
}

// kGatesIdentity: consent decides identification only; events are queued,
// spooled and sent whatever it says.
void TestConsentGatesIdentity() {
  telemetry::Kernel kernel = IdentityModeKernel(0);
  kernel.SetConsent(false, 0, "anon-c");
  RecordNamed(kernel, "A");
  EXPECT_COUNT(kernel.stats().queued, 1);
  EXPECT_EQ(SpoolNames(kernel), "A");
  EXPECT_EQ(Describe(kernel.Poll(0)), "upload 1 1");
  kernel.OnUploadResult(1, false, 0, 0);
  RecordNamed(kernel, "B");
  kernel.MarkSpoolWritten();
  const std::string before = kernel.SpoolText();
  kernel.SetConsent(true, 10, "anon-c");
  kernel.SetConsent(false, 20, "anon-c");
  kernel.SetConsent(false, 30, "anon-c");
  EXPECT_FALSE(kernel.spool_dirty());
  EXPECT_EQ(kernel.SpoolText(), before);
  EXPECT_COUNT(kernel.stats().queued, 2);
  EXPECT_COUNT(kernel.stats().dropped, 0);
  EXPECT_EQ(Describe(kernel.Poll(40)), "upload 2 2");
  kernel.OnUploadResult(2, true, 200, 50);
  EXPECT_COUNT(kernel.stats().sent, 2);
}

// Windows' mode, each rule of PhiTelemetry::SetEnabled (phi_telemetry.h).
void TestConsentGatesEvents() {
  using telemetry::ConsentMode;
  const char kBacklog[] = R"({"batch": [
      {"module": "bookmarks", "event": "Old1", "ts": 1},
      {"module": "bookmarks", "event": "Old2", "ts": 2}]})";

  // Off until set: an event is dropped, not spooled, and wakes nothing.
  telemetry::Kernel off = ModeKernel(ConsentMode::kGatesEvents, 0);
  RecordNamed(off, "A");
  EXPECT_COUNT(off.stats().queued, 0);
  EXPECT_FALSE(off.spool_dirty());
  EXPECT_EQ(Describe(off.Poll(0)), "wait 30000");
  off.Identify("sub-1", base::DictValue(), "anon-2", kT0);
  EXPECT_COUNT(off.stats().queued, 0);
  EXPECT_EQ(off.identity().distinct_id, "sub-1");

  // A reloaded backlog waits for the answer: nothing is taken and no spool
  // is kept without consent; a "no" discards it unsent.
  // As in the Windows client, the file is left alone until the answer
  // comes (LoadSpool writes nothing).
  telemetry::Kernel no = ModeKernel(ConsentMode::kGatesEvents, 0);
  no.LoadSpool(kBacklog);
  EXPECT_COUNT(no.stats().queued, 2);
  EXPECT_EQ(no.SpoolText(), "");
  EXPECT_FALSE(no.spool_dirty());
  EXPECT_EQ(Describe(no.Poll(30000)), "wait 30000");
  no.MarkSpoolWritten();
  no.SetConsent(false, 30000, "anon-c");
  EXPECT_COUNT(no.stats().queued, 0);
  EXPECT_COUNT(no.stats().dropped, 2);
  EXPECT_TRUE(no.spool_dirty());
  EXPECT_EQ(no.SpoolText(), "");

  // A "yes" keeps it; it goes at the next pass.
  telemetry::Kernel yes = ModeKernel(ConsentMode::kGatesEvents, 0);
  yes.LoadSpool(kBacklog);
  EXPECT_FALSE(yes.spool_dirty());
  yes.SetConsent(true, 0, "anon-c");
  EXPECT_TRUE(yes.spool_dirty());
  EXPECT_EQ(SpoolNames(yes), "Old1 Old2");
  EXPECT_EQ(Describe(yes.Poll(29999)), "wait 1");
  EXPECT_EQ(Describe(yes.Poll(30000)), "upload 1 2");

  // A live opt-out: one final pass of what was queued (one batch per wake,
  // as any pass), nothing new queued, no spool; then the queue is empty.
  telemetry::Kernel drain = ModeKernel(ConsentMode::kGatesEvents, 0, 64);
  drain.SetConsent(true, 0, "anon-c");
  for (int i = 0; i < 70; ++i) {
    RecordNamed(drain, "E" + std::to_string(i));
  }
  EXPECT_EQ(Describe(drain.Poll(0)), "upload 1 64");
  drain.OnUploadResult(1, true, 200, 0);
  drain.MarkSpoolWritten();
  drain.SetConsent(false, 100, "anon-c");
  EXPECT_TRUE(drain.spool_dirty());
  EXPECT_EQ(drain.SpoolText(), "");
  RecordNamed(drain, "Late");
  EXPECT_COUNT(drain.stats().queued, 6);
  EXPECT_EQ(Describe(drain.Poll(100)), "upload 2 6");
  drain.OnUploadResult(2, true, 200, 200);
  EXPECT_COUNT(drain.stats().sent, 70);
  EXPECT_COUNT(drain.stats().queued, 0);
  EXPECT_EQ(Describe(drain.Poll(200)), "wait 30000");

  // The final pass is not retried: what does not go is purged.
  telemetry::Kernel purge = ModeKernel(ConsentMode::kGatesEvents, 0, 64);
  purge.SetConsent(true, 0, "anon-c");
  for (int i = 0; i < 70; ++i) {
    RecordNamed(purge, "E" + std::to_string(i));
  }
  purge.SetConsent(false, 0, "anon-c");
  EXPECT_EQ(Describe(purge.Poll(0)), "upload 1 64");
  purge.OnUploadResult(1, true, 503, 10);
  EXPECT_COUNT(purge.stats().queued, 0);
  EXPECT_COUNT(purge.stats().dropped, 70);
  EXPECT_COUNT(purge.stats().failures, 1);
  EXPECT_EQ(Describe(purge.Poll(10)), "wait 30000");

  // Consent withdrawn while the only batch is out: no pass follows, and a
  // failed result is not kept.
  telemetry::Kernel out = ModeKernel(ConsentMode::kGatesEvents, 0);
  out.SetConsent(true, 0, "anon-c");
  RecordNamed(out, "A");
  EXPECT_EQ(Describe(out.Poll(0)), "upload 1 1");
  out.SetConsent(false, 10, "anon-c");
  EXPECT_EQ(out.SpoolText(), "");
  out.OnUploadResult(1, false, 0, 20);
  EXPECT_COUNT(out.stats().queued, 0);
  EXPECT_COUNT(out.stats().dropped, 1);
  EXPECT_EQ(Describe(out.Poll(20)), "wait 30000");

  // Consent given again: events are queued again.
  out.SetConsent(true, 30, "anon-c");
  RecordNamed(out, "B");
  EXPECT_EQ(SpoolNames(out), "B");
}

// Mac: Account.swift (PostHogIdentityResetPolicy, syncPostHogIdentity), with
// reuseAnonymousId off: a reset makes a new anonymous id.
void TestIdentity() {
  telemetry::Kernel kernel = IdentityModeKernel(0);
  kernel.SetConsent(true, 0, "anon-unused");
  kernel.Record("bookmarks", "Before", base::DictValue(), kT0);
  kernel.Identify("sub-1",
                  Dict(R"({"chromium_metrics_client_id": "cid", "other": 1})"),
                  "anon-2", kT0 + 1);
  EXPECT_EQ(kernel.identity().anonymous_id, "anon-1");
  EXPECT_EQ(kernel.identity().distinct_id, "sub-1");
  EXPECT_TRUE(kernel.identity_dirty());
  EXPECT_COUNT(kernel.stats().scrubbed, 1);
  kernel.Record("bookmarks", "After", base::DictValue(), kT0 + 2);
  kernel.Record("bookmarks", "$pageview", base::DictValue(), kT0 + 3);
  EXPECT_COUNT(kernel.stats().dropped, 1);
  EXPECT_JSON(kernel.SpoolText(), R"({"batch": [
      {"module": "bookmarks", "event": "Before",
       "uuid": "00000000-0000-4000-8000-e00000000001",
       "ts": 1765526400000,
       "distinct_id": "anon-1", "properties": {}},
      {"module": "", "event": "$identify",
       "uuid": "00000000-0000-4000-8000-e00000000002", "ts": 1765526400001,
       "distinct_id": "sub-1",
       "properties": {"$anon_distinct_id": "anon-1",
                      "$set": {"chromium_metrics_client_id": "cid"}}},
      {"module": "bookmarks", "event": "After",
       "uuid": "00000000-0000-4000-8000-e00000000003",
       "ts": 1765526400002,
       "distinct_id": "sub-1", "properties": {}}]})");
  EXPECT_JSON(Body(kernel, 0), R"({"api_key": "test-key-1", "batch": [
      {"event": "Before", "uuid": "00000000-0000-4000-8000-e00000000001",
       "timestamp": "2025-12-12T08:00:00.000Z",
       "properties": {"distinct_id": "anon-1", "phi_module": "bookmarks"}},
      {"event": "$identify", "uuid": "00000000-0000-4000-8000-e00000000002",
       "timestamp": "2025-12-12T08:00:00.001Z",
       "properties": {"$anon_distinct_id": "anon-1",
                      "$set": {"chromium_metrics_client_id": "cid"},
                      "distinct_id": "sub-1", "phi_module": ""}},
      {"event": "After", "uuid": "00000000-0000-4000-8000-e00000000003",
       "timestamp": "2025-12-12T08:00:00.002Z",
       "properties": {"distinct_id": "sub-1", "phi_module": "bookmarks"}}]})");

  // The same user again: no reset and no second $identify; with nothing
  // to set, nothing at all; with person properties, one $set event.
  kernel.MarkIdentitySaved();
  kernel.Identify("sub-1", Dict(R"({"other": 1})"), "anon-3", kT0 + 4);
  EXPECT_EQ(kernel.identity().anonymous_id, "anon-1");
  EXPECT_EQ(kernel.identity().distinct_id, "sub-1");
  EXPECT_FALSE(kernel.identity_dirty());
  EXPECT_COUNT(kernel.stats().queued, 3);
  kernel.Identify("sub-1",
                  Dict(R"({"chromium_metrics_client_id": "cid2", "other": 1})"),
                  "anon-3", kT0 + 4);
  EXPECT_FALSE(kernel.identity_dirty());
  EXPECT_EQ(SpoolNames(kernel), "Before $identify After $set");

  // Another user: reset first, then $identify from the new anonymous id.
  kernel.Identify("sub-2", Dict(R"({"email": "e"})"), "anon-4", kT0 + 5);
  EXPECT_EQ(kernel.identity().anonymous_id, "anon-4");
  EXPECT_EQ(kernel.identity().distinct_id, "sub-2");
  EXPECT_TRUE(kernel.identity_dirty());
  // "email" is not an identity key; with nothing left, no $set at all.
  EXPECT_COUNT(kernel.stats().scrubbed, 4);
  std::optional<base::DictValue> spool =
      base::JSONReader::ReadDict(kernel.SpoolText(), base::JSON_PARSE_RFC);
  const base::ListValue* rows = spool ? spool->FindList("batch") : nullptr;
  EXPECT_TRUE(rows && rows->size() == 5 && rows->back().is_dict());
  if (rows && rows->size() == 5 && rows->back().is_dict()) {
    EXPECT_JSON(base::WriteJson((*rows)[3]).value_or(""),
                R"({"module": "", "event": "$set",
                 "uuid": "00000000-0000-4000-8000-e00000000004",
                    "ts": 1765526400004, "distinct_id": "sub-1",
                    "properties": {"$set": {
                        "chromium_metrics_client_id": "cid2"}}})");
    EXPECT_JSON(base::WriteJson(rows->back()).value_or(""),
                R"({"module": "", "event": "$identify",
                 "uuid": "00000000-0000-4000-8000-e00000000005",
                    "ts": 1765526400005, "distinct_id": "sub-2",
                    "properties": {"$anon_distinct_id": "anon-4"}})");
  }

  // Reset when somebody is identified: a fresh anonymous id.
  kernel.MarkIdentitySaved();
  kernel.Reset("anon-5");
  EXPECT_EQ(kernel.identity().anonymous_id, "anon-5");
  EXPECT_EQ(kernel.identity().distinct_id, "anon-5");
  EXPECT_TRUE(kernel.identity_dirty());
  // Reset when anonymous: nothing.
  kernel.MarkIdentitySaved();
  kernel.Reset("anon-6");
  EXPECT_EQ(kernel.identity().anonymous_id, "anon-5");
  EXPECT_EQ(kernel.identity().distinct_id, "anon-5");
  EXPECT_FALSE(kernel.identity_dirty());

  // A reloaded $identify row keeps its two properties, $set limited to the
  // identity keys; anything else is dropped and counted.
  telemetry::Kernel reloaded = IdentityModeKernel(0);
  reloaded.LoadSpool(R"({"batch": [
      {"module": "", "event": "$identify", "ts": 1, "distinct_id": "sub-1",
       "properties": {"$anon_distinct_id": "anon-1", "x": 1,
                      "$set": {"chromium_metrics_client_id": "cid",
                               "email": "e"}}},
      {"module": "", "event": "$set", "ts": 2, "distinct_id": "sub-1",
       "properties": {"$anon_distinct_id": "anon-1",
                      "$set": {"chromium_metrics_client_id": "cid2"}}}]})");
  EXPECT_JSON(reloaded.SpoolText(), R"({"batch": [
      {"module": "", "event": "$identify",
       "uuid": "00000000-0000-4000-8000-e00000000001",
       "ts": 1.0, "distinct_id": "sub-1",
       "properties": {"$anon_distinct_id": "anon-1",
                      "$set": {"chromium_metrics_client_id": "cid"}}},
      {"module": "", "event": "$set",
       "uuid": "00000000-0000-4000-8000-e00000000002",
       "ts": 2.0, "distinct_id": "sub-1",
       "properties": {"$set": {"chromium_metrics_client_id": "cid2"}}}]})");
  EXPECT_COUNT(reloaded.stats().scrubbed, 3);
  EXPECT_COUNT(reloaded.stats().dropped, 0);
}

// The queue holds only what can be written, so that SpoolText's "" always
// means "nothing to keep" (the Windows client keeps the old file when a
// write fails); a body that cannot be written is never handed out.
void TestUnwritableNeverLooksEmpty() {
  telemetry::Kernel kernel = IdentityModeKernel(0);
  base::DictValue blob;
  blob.Set("from_background", base::Value(base::Value::BlobStorage{1, 2}));
  kernel.Record("app", "Blob", blob, kT0);
  base::Value deep{base::DictValue()};
  for (int i = 0; i < 200; ++i) {
    base::DictValue outer;
    outer.Set("v", std::move(deep));
    deep = base::Value(std::move(outer));
  }
  base::DictValue nested;
  nested.Set("version", std::move(deep));
  kernel.Record("app", "Deep", nested, kT0);
  EXPECT_COUNT(kernel.stats().queued, 0);
  EXPECT_COUNT(kernel.stats().dropped, 2);
  EXPECT_EQ(kernel.SpoolText(), "");
  EXPECT_EQ(Describe(kernel.Poll(0)), "wait 30000");
  kernel.Record("app", "Fine", Dict(R"({"version": "1"})"), kT0);
  EXPECT_EQ(SpoolNames(kernel), "Fine");

  // Sender stamps that cannot be written: the batch is dropped and counted,
  // never posted as an empty body, and the next pass waits as after a 4xx.
  base::DictValue bad_sender;
  bad_sender.Set("$lib", base::Value(base::Value::BlobStorage{1}));
  telemetry::Kernel sender(TestConfig("posthog"), TestOptions(),
                           std::move(bad_sender), Anonymous("anon-1"), 0);
  sender.Record("bookmarks", "A", base::DictValue(), kT0);
  sender.MarkSpoolWritten();
  EXPECT_EQ(Describe(sender.Poll(0)), "wait 30000");
  EXPECT_COUNT(sender.stats().queued, 0);
  EXPECT_COUNT(sender.stats().dropped, 1);
  EXPECT_COUNT(sender.stats().sent, 0);
  EXPECT_TRUE(sender.spool_dirty());
}

// Without a response there is no status: a transport failure is retried
// whatever status the host passes; a 3xx is retried as a 5xx is (Windows:
// PostBatch succeeds on 2xx only; RunUploadLoop drops on 4xx only).
void TestResultClassification() {
  telemetry::Kernel kernel = IdentityModeKernel(0);
  RecordNamed(kernel, "A");
  EXPECT_EQ(Describe(kernel.Poll(0)), "upload 1 1");
  kernel.OnUploadResult(1, false, 404, 0);
  EXPECT_COUNT(kernel.stats().dropped, 0);
  EXPECT_COUNT(kernel.stats().queued, 1);
  EXPECT_COUNT(kernel.stats().last_status, 0);
  EXPECT_EQ(Describe(kernel.Poll(0)), "wait 5000");
  EXPECT_EQ(Describe(kernel.Poll(5000)), "upload 2 1");
  kernel.OnUploadResult(2, false, 200, 5000);
  EXPECT_COUNT(kernel.stats().sent, 0);
  EXPECT_EQ(Describe(kernel.Poll(5000)), "wait 10000");
  EXPECT_EQ(Describe(kernel.Poll(15000)), "upload 3 1");
  kernel.OnUploadResult(3, true, 302, 15000);
  EXPECT_COUNT(kernel.stats().dropped, 0);
  EXPECT_COUNT(kernel.stats().sent, 0);
  EXPECT_COUNT(kernel.stats().last_status, 302);
  EXPECT_EQ(Describe(kernel.Poll(15000)), "wait 20000");
  EXPECT_EQ(SpoolNames(kernel), "A");
}

// kGatesIdentity: the kernel itself keeps the account id off events while
// consent is off (the Mac client's syncPostHogIdentity identifies only
// with metrics reporting on, and metricsReportingEnabledChanged resets
// before the setting's own event).
void TestConsentGatesIdentityResets() {
  telemetry::Kernel kernel = IdentityModeKernel(0);
  // Off until set: Identify changes nothing and queues nothing.
  kernel.Identify("sub-1", Dict(R"({"chromium_metrics_client_id": "cid"})"),
                  "anon-2", kT0);
  EXPECT_EQ(kernel.identity().distinct_id, "anon-1");
  EXPECT_FALSE(kernel.identity_dirty());
  EXPECT_COUNT(kernel.stats().queued, 0);

  kernel.SetConsent(true, 0, "anon-unused");
  EXPECT_EQ(kernel.identity().anonymous_id, "anon-1");
  kernel.Identify("sub-1", base::DictValue(), "anon-2", kT0);
  RecordNamed(kernel, "Under");
  kernel.MarkIdentitySaved();
  // Off while identified: reset at that call; later events are anonymous,
  // earlier ones keep their id.
  kernel.SetConsent(false, 10, "anon-9");
  EXPECT_EQ(kernel.identity().anonymous_id, "anon-9");
  EXPECT_EQ(kernel.identity().distinct_id, "anon-9");
  EXPECT_TRUE(kernel.identity_dirty());
  kernel.Record("bookmarks", "metrics_reporting_changed", base::DictValue(),
                kT0 + 1);
  kernel.Identify("sub-1", base::DictValue(), "anon-10", kT0 + 2);
  EXPECT_EQ(kernel.identity().distinct_id, "anon-9");
  EXPECT_JSON(kernel.SpoolText(), R"({"batch": [
      {"module": "", "event": "$identify",
       "uuid": "00000000-0000-4000-8000-e00000000001", "ts": 1765526400000,
       "distinct_id": "sub-1", "properties": {"$anon_distinct_id": "anon-1"}},
      {"module": "bookmarks", "event": "Under",
       "uuid": "00000000-0000-4000-8000-e00000000002",
       "ts": 1765526400000,
       "distinct_id": "sub-1", "properties": {}},
      {"module": "bookmarks", "event": "metrics_reporting_changed",
       "uuid": "00000000-0000-4000-8000-e00000000003",
       "ts": 1765526400001, "distinct_id": "anon-9", "properties": {}}]})");
  // Off again while anonymous: nothing changes.
  kernel.MarkIdentitySaved();
  kernel.SetConsent(false, 20, "anon-11");
  EXPECT_EQ(kernel.identity().anonymous_id, "anon-9");
  EXPECT_FALSE(kernel.identity_dirty());

  // An identity from the previous run with consent found off at start.
  telemetry::Options options = TestOptions();
  telemetry::Kernel restored(TestConfig("posthog"), std::move(options),
                             base::DictValue(),
                             telemetry::Identity{"anon-1", "sub-1"}, 0);
  restored.SetConsent(false, 0, "anon-3");
  EXPECT_EQ(restored.identity().anonymous_id, "anon-3");
  EXPECT_EQ(restored.identity().distinct_id, "anon-3");
}

// kGatesEvents: identity follows the calls alone (the Windows client links
// no account); with consent, Identify queues its event.
void TestConsentGatesEventsIdentity() {
  using telemetry::ConsentMode;
  telemetry::Kernel kernel = ModeKernel(ConsentMode::kGatesEvents, 0);
  kernel.SetConsent(true, 0, "anon-unused");
  kernel.Identify("sub-1", Dict(R"({"chromium_metrics_client_id": "cid"})"),
                  "anon-2", kT0);
  EXPECT_EQ(kernel.identity().distinct_id, "sub-1");
  EXPECT_EQ(SpoolNames(kernel), "$identify");
  EXPECT_EQ(Describe(kernel.Poll(0)), "upload 1 1");
  kernel.OnUploadResult(1, true, 200, 0);
  kernel.SetConsent(false, 10, "anon-3");
  EXPECT_EQ(kernel.identity().anonymous_id, "anon-1");
  EXPECT_EQ(kernel.identity().distinct_id, "sub-1");
}

// Windows: the final pass of a live opt-out, in its less common turns.
void TestDrainEdges() {
  using telemetry::ConsentMode;
  // Consent on and 70 events queued.
  auto fill = [](telemetry::Kernel& kernel) {
    kernel.SetConsent(true, 0, "anon-c");
    for (int i = 0; i < 70; ++i) {
      RecordNamed(kernel, "E" + std::to_string(i));
    }
  };

  // More than one batch: one per wake-up or per 30 s, as any pass.
  telemetry::Kernel two = ModeKernel(ConsentMode::kGatesEvents, 0);
  fill(two);
  two.SetConsent(false, 0, "anon-c");
  EXPECT_EQ(Describe(two.Poll(0)), "upload 1 64");
  two.OnUploadResult(1, true, 200, 0);
  EXPECT_EQ(Describe(two.Poll(0)), "wait 30000");
  EXPECT_EQ(Describe(two.Poll(30000)), "upload 2 6");
  two.OnUploadResult(2, true, 200, 30000);
  EXPECT_COUNT(two.stats().sent, 70);
  EXPECT_COUNT(two.stats().queued, 0);
  RecordNamed(two, "Late");
  EXPECT_EQ(Describe(two.Poll(30000)), "wait 30000");

  // A 4xx during the pass drops that batch only; the pass goes on.
  telemetry::Kernel refused = ModeKernel(ConsentMode::kGatesEvents, 0);
  fill(refused);
  refused.SetConsent(false, 0, "anon-c");
  EXPECT_EQ(Describe(refused.Poll(0)), "upload 1 64");
  refused.OnUploadResult(1, true, 400, 0);
  EXPECT_COUNT(refused.stats().dropped, 64);
  EXPECT_COUNT(refused.stats().queued, 6);
  EXPECT_EQ(Describe(refused.Poll(30000)), "upload 2 6");

  // Consent back during the pass: the rest is kept and retried as usual.
  telemetry::Kernel back = ModeKernel(ConsentMode::kGatesEvents, 0);
  fill(back);
  back.SetConsent(false, 0, "anon-c");
  EXPECT_EQ(Describe(back.Poll(0)), "upload 1 64");
  back.SetConsent(true, 10, "anon-c");
  back.OnUploadResult(1, true, 503, 20);
  EXPECT_COUNT(back.stats().dropped, 0);
  EXPECT_COUNT(back.stats().queued, 70);
  EXPECT_EQ(Describe(back.Poll(20)), "wait 5000");
  RecordNamed(back, "After");
  EXPECT_COUNT(back.stats().queued, 71);

  // The opt-out while a batch is out and more waits behind it: the pass
  // follows the result at once.
  telemetry::Kernel out = ModeKernel(ConsentMode::kGatesEvents, 0);
  fill(out);
  EXPECT_EQ(Describe(out.Poll(0)), "upload 1 64");
  out.SetConsent(false, 10, "anon-c");
  out.OnUploadResult(1, true, 200, 20);
  EXPECT_EQ(Describe(out.Poll(20)), "upload 2 6");
  out.OnUploadResult(2, true, 200, 30);
  EXPECT_COUNT(out.stats().sent, 70);
  // ... and when that batch fails, everything goes.
  telemetry::Kernel lost = ModeKernel(ConsentMode::kGatesEvents, 0);
  fill(lost);
  EXPECT_EQ(Describe(lost.Poll(0)), "upload 1 64");
  lost.SetConsent(false, 10, "anon-c");
  lost.OnUploadResult(1, false, 0, 20);
  EXPECT_COUNT(lost.stats().dropped, 70);
  EXPECT_COUNT(lost.stats().queued, 0);
  EXPECT_EQ(Describe(lost.Poll(20)), "wait 30000");
}

}  // namespace

// The analytics service de-duplicates events that share the uuid, the event
// name, the distinct id and the UTC day of the timestamp, and asks for one id
// per event, the same one on every retry (PostHog's documentation, "Events":
// event deduplication; "Capture API": event uuids). An event therefore gets
// its id once, when it is recorded, keeps it in the spool, and is sent with it
// as the row's top-level "uuid" (where the SDKs put it on /batch/).
void TestEventIds() {
  telemetry::Kernel kernel = IdentityModeKernel(0);
  kernel.Record("app", "A", Dict(R"({"version": "1.2"})"), kT0);
  kernel.Record("bookmarks", "B", base::DictValue(), kT0 + 1);
  const std::string first = Body(kernel, 0);
  EXPECT_JSON(first, R"({"api_key": "test-key-1", "batch": [
      {"event": "A",
       "uuid": "00000000-0000-4000-8000-e00000000001",
       "timestamp": "2025-12-12T08:00:00.000Z",
       "properties": {"version": "1.2", "distinct_id": "anon-1",
                      "phi_module": "app"}},
      {"event": "B",
       "uuid": "00000000-0000-4000-8000-e00000000002",
       "timestamp": "2025-12-12T08:00:00.001Z",
       "properties": {"distinct_id": "anon-1", "phi_module": "bookmarks"}}]})");
  // A failed request is retried with the same body, byte for byte.
  kernel.OnUploadResult(1, false, 0, 0);
  EXPECT_EQ(Body(kernel, 5000), first);

  // The spool keeps each id: written while the upload is out (the exit
  // write), loaded by the next run (its own generator is not asked), and sent
  // again under the same ids, the same body byte for byte.
  const std::string spool = kernel.SpoolText();
  EXPECT_JSON(spool, R"({"batch": [
      {"module": "app", "event": "A", "ts": 1765526400000,
       "distinct_id": "anon-1", "uuid": "00000000-0000-4000-8000-e00000000001",
       "properties": {"version": "1.2"}},
      {"module": "bookmarks", "event": "B", "ts": 1765526400001,
       "distinct_id": "anon-1",
        "uuid": "00000000-0000-4000-8000-e00000000002", "properties": {}}]})");
  telemetry::Options options = TestOptions();
  options.consent_mode = telemetry::ConsentMode::kGatesIdentity;
  options.new_event_id = CountingIds('b');
  telemetry::Kernel next(TestConfig("posthog"), std::move(options),
                         base::DictValue(), Anonymous("anon-1"), 0);
  next.LoadSpool(spool);
  EXPECT_JSON(next.SpoolText(), spool);
  EXPECT_EQ(Body(next, 30000), first);
  // A new event of that run takes the run's own next id.
  next.Record("bookmarks", "C", base::DictValue(), kT0 + 2);
  next.OnUploadResult(1, true, 200, 30000);
  EXPECT_JSON(Body(next, 30000), R"({"api_key": "test-key-1", "batch": [
      {"event": "C",
       "uuid": "00000000-0000-4000-8000-b00000000001",
       "timestamp": "2025-12-12T08:00:00.002Z",
       "properties": {"distinct_id": "anon-1", "phi_module": "bookmarks"}}]})");

  // A row without an id (a spool written before ids, or by the Windows
  // client), with an empty one or with one that is not a string gets one when
  // it is loaded, and keeps it over a second write and load.
  telemetry::Options old_options = TestOptions();
  old_options.new_event_id = CountingIds('c');
  telemetry::Kernel old(TestConfig("posthog"), std::move(old_options),
                        base::DictValue(), Anonymous("anon-1"), 0);
  old.LoadSpool(R"({"batch": [
      {"module": "app", "event": "NoId", "ts": 1765526400000,
       "distinct_id": "anon-1"},
      {"module": "app", "event": "EmptyId", "ts": 1765526400000,
       "distinct_id": "anon-1", "uuid": ""},
      {"module": "app", "event": "NumberId", "ts": 1765526400000,
       "distinct_id": "anon-1", "uuid": 7}]})");
  const std::string given = old.SpoolText();
  EXPECT_JSON(given, R"({"batch": [
      {"module": "app", "event": "NoId", "ts": 1765526400000,
       "distinct_id": "anon-1",
        "uuid": "00000000-0000-4000-8000-c00000000001", "properties": {}},
      {"module": "app", "event": "EmptyId", "ts": 1765526400000,
       "distinct_id": "anon-1",
        "uuid": "00000000-0000-4000-8000-c00000000002", "properties": {}},
      {"module": "app", "event": "NumberId", "ts": 1765526400000,
       "distinct_id": "anon-1",
        "uuid": "00000000-0000-4000-8000-c00000000003", "properties": {}}]})");
  telemetry::Kernel again = IdentityModeKernel(0);
  again.LoadSpool(given);
  EXPECT_JSON(again.SpoolText(), given);

  // The kernel's own events ($identify, $set) get theirs the same way.
  telemetry::Kernel identity = IdentityModeKernel(0);
  identity.SetConsent(true, 0, "anon-unused");
  identity.Identify("sub-1", base::DictValue(), "anon-2", kT0);
  std::optional<base::DictValue> body =
      base::JSONReader::ReadDict(Body(identity, 0), base::JSON_PARSE_RFC);
  const base::ListValue* rows = body ? body->FindList("batch") : nullptr;
  EXPECT_TRUE(rows && rows->size() == 1 && rows->front().is_dict());
  if (rows && rows->size() == 1 && rows->front().is_dict()) {
    EXPECT_EQ(EventName(rows->front().GetDict()), "$identify");
    const std::string* uuid = rows->front().GetDict().FindString("uuid");
    EXPECT_EQ(uuid ? *uuid : "<none>", "00000000-0000-4000-8000-e00000000001");
  }
}

// The spool file is outside the kernel's control: a row's id is kept only
// when it has a UUID's shape (36 characters, hex in either case, dashes at 8,
// 13, 18 and 23; RFC 9562 section 4 reads either case), else the row gets a
// new one, as a row without an id does. A damaged id sent on could cost the
// whole batch.
void TestLoadedIdShape() {
  telemetry::Options options = TestOptions();
  options.new_event_id = CountingIds('d');
  telemetry::Kernel kernel(TestConfig("posthog"), std::move(options),
                           base::DictValue(), Anonymous("anon-1"), 0);
  kernel.LoadSpool(R"({"batch": [
      {"module": "app", "event": "Lower", "ts": 1,
       "uuid": "0193a1b2-c3d4-7e5f-8a9b-0c1d2e3f4a5b"},
      {"module": "app", "event": "Upper", "ts": 2,
       "uuid": "0193A1B2-C3D4-7E5F-8A9B-0C1D2E3F4A5B"},
      {"module": "app", "event": "Junk", "ts": 3, "uuid": "not-a-uuid"},
      {"module": "app", "event": "Long", "ts": 4,
       "uuid": "0193a1b2-c3d4-7e5f-8a9b-0c1d2e3f4a5b0"},
      {"module": "app", "event": "Dashes", "ts": 5,
       "uuid": "0193a1b2c-3d4-7e5f-8a9b-0c1d2e3f4a5b"},
      {"module": "app", "event": "NotHex", "ts": 6,
       "uuid": "0193a1b2-c3d4-7e5f-8a9b-0c1d2e3f4a5g"}]})");
  EXPECT_JSON(Body(kernel, 30000), R"({"api_key": "test-key-1", "batch": [
      {"event": "Lower", "uuid": "0193a1b2-c3d4-7e5f-8a9b-0c1d2e3f4a5b",
       "timestamp": "1970-01-01T00:00:00.001Z",
       "properties": {"distinct_id": "anon-1", "phi_module": "app"}},
      {"event": "Upper", "uuid": "0193A1B2-C3D4-7E5F-8A9B-0C1D2E3F4A5B",
       "timestamp": "1970-01-01T00:00:00.002Z",
       "properties": {"distinct_id": "anon-1", "phi_module": "app"}},
      {"event": "Junk", "uuid": "00000000-0000-4000-8000-d00000000001",
       "timestamp": "1970-01-01T00:00:00.003Z",
       "properties": {"distinct_id": "anon-1", "phi_module": "app"}},
      {"event": "Long", "uuid": "00000000-0000-4000-8000-d00000000002",
       "timestamp": "1970-01-01T00:00:00.004Z",
       "properties": {"distinct_id": "anon-1", "phi_module": "app"}},
      {"event": "Dashes", "uuid": "00000000-0000-4000-8000-d00000000003",
       "timestamp": "1970-01-01T00:00:00.005Z",
       "properties": {"distinct_id": "anon-1", "phi_module": "app"}},
      {"event": "NotHex", "uuid": "00000000-0000-4000-8000-d00000000004",
       "timestamp": "1970-01-01T00:00:00.006Z",
       "properties": {"distinct_id": "anon-1", "phi_module": "app"}}]})");
}

// A host that sets no generator sees no change: no id in the body and none in
// the spool.
void TestWithoutIdGenerator() {
  telemetry::Options options = TestOptions();
  options.new_event_id = nullptr;
  telemetry::Kernel kernel(TestConfig("posthog"), std::move(options),
                           base::DictValue(), Anonymous("anon-1"), 0);
  kernel.Record("bookmarks", "A", base::DictValue(), kT0);
  EXPECT_JSON(kernel.SpoolText(), R"({"batch": [
      {"module": "bookmarks", "event": "A", "ts": 1765526400000,
       "distinct_id": "anon-1", "properties": {}}]})");
  EXPECT_JSON(Body(kernel, 0), R"({"api_key": "test-key-1", "batch": [
      {"event": "A", "timestamp": "2025-12-12T08:00:00.000Z",
       "properties": {"distinct_id": "anon-1", "phi_module": "bookmarks"}}]})");
}

int main() {
  TestParseConfig();
  TestEndpointAllowed();
  TestRecordFilters();
  TestCap();
  TestSpoolRoundTrip();
  TestBatchBody();
  TestIdleWaitSendsReloadedSpool();
  TestLongQueueDrainsOneBatchPerWake();
  TestEventDuringRequestSendsNext();
  TestBackoffDoublesToCap();
  TestClientErrorDoesNotBackOff();
  TestEventCutsBackoffShort();
  TestSuccessResetsBackoff();
  TestStaleResultIgnored();
  TestSpoolHoldsUploadInFlight();
  TestBoundWithUploadInFlight();
  TestClockGoingBack();
  TestConsentGatesIdentity();
  TestConsentGatesEvents();
  TestIdentity();
  TestUnwritableNeverLooksEmpty();
  TestResultClassification();
  TestConsentGatesIdentityResets();
  TestConsentGatesEventsIdentity();
  TestDrainEdges();
  TestEventIds();
  TestLoadedIdShape();
  TestWithoutIdGenerator();
  if (g_failures != 0) {
    std::fprintf(stderr, "telemetry_kernel_test: %d of %d checks failed\n",
                 g_failures, g_checks);
    return 1;
  }
  std::printf("telemetry_kernel_test: %d checks passed\n", g_checks);
  return 0;
}
