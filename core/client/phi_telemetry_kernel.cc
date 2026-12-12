// Copyright 2026 Phinomenon Inc.
// Licensed under the Apache License, Version 2.0; see the LICENSE file.

#include "client/phi_telemetry_kernel.h"

#include <algorithm>
#include <utility>

#include "base/json/json_reader.h"
#include "base/json/json_writer.h"
#include "base/values.h"

namespace phi_client::telemetry {
namespace {

// The digits of `text` as a number, or nullopt when `text` is empty or holds
// anything but digits. A number above 999999 reads as 999999: no caller
// accepts that much.
std::optional<int> ParseDigits(std::string_view text) {
  if (text.empty()) {
    return std::nullopt;
  }
  constexpr int kCeiling = 999999;
  int value = 0;
  for (char c : text) {
    if (c < '0' || c > '9') {
      return std::nullopt;
    }
    value = std::min(value * 10 + (c - '0'), kCeiling);
  }
  return value;
}

// Windows: IsPrivateHost. "localhost" or a literal IPv4 address in 127/8,
// 10/8, 172.16/12 or 192.168/16.
bool IsPrivateHost(std::string_view host) {
  if (host == "localhost") {
    return true;
  }
  int octets[4] = {};
  for (int& octet : octets) {
    const size_t dot = host.find('.');
    const bool last = &octet == &octets[3];
    if (last != (dot == std::string_view::npos)) {
      return false;  // A name, not a literal: it could resolve anywhere.
    }
    const std::string_view digits = host.substr(0, last ? host.size() : dot);
    const std::optional<int> value = ParseDigits(digits);
    if (digits.size() > 3 || !value || *value > 255) {
      return false;
    }
    octet = *value;
    host = last ? std::string_view() : host.substr(dot + 1);
  }
  return octets[0] == 127 || octets[0] == 10 ||
         (octets[0] == 172 && octets[1] >= 16 && octets[1] < 32) ||
         (octets[0] == 192 && octets[1] == 168);
}

// The wall-clock times the kernel writes: from the Unix epoch to the end of
// year 9999, so that a timestamp always has a four-digit year.
constexpr int64_t kLatestUnixMs = 253402300799999;

// A spool row's "ts" as milliseconds; 0 when it is missing or out of range.
int64_t SpoolTime(const base::DictValue& row) {
  const double ts = row.FindDouble("ts").value_or(0);
  return ts >= 0 && ts <= static_cast<double>(kLatestUnixMs)
             ? static_cast<int64_t>(ts)
             : 0;
}

// `value` in decimal, padded with zeros to `width` digits.
std::string Padded(int64_t value, size_t width) {
  std::string text = std::to_string(value);
  return text.size() < width ? std::string(width - text.size(), '0') + text
                             : text;
}

// PostHog's capture API wants an ISO-8601 UTC timestamp with milliseconds,
// "2026-12-12T08:00:00.000Z" (Windows: Iso8601Utc). Computed by arithmetic
// (the civil date of a day count, proleptic Gregorian), with no C library
// time call. A time outside 1970..9999 is clamped to that range.
std::string Iso8601Utc(int64_t unix_ms) {
  unix_ms = std::clamp<int64_t>(unix_ms, 0, kLatestUnixMs);
  constexpr int64_t kMsPerDay = 86400000;
  const int64_t ms_of_day = unix_ms % kMsPerDay;
  // Days since 0000-03-01, in 400-year eras of 146097 days.
  const int64_t days = unix_ms / kMsPerDay + 719468;
  const int64_t era = days / 146097;
  const int64_t day_of_era = days - era * 146097;
  const int64_t year_of_era = (day_of_era - day_of_era / 1460 +
                               day_of_era / 36524 - day_of_era / 146096) /
                              365;
  const int64_t day_of_year =
      day_of_era - (365 * year_of_era + year_of_era / 4 - year_of_era / 100);
  const int64_t shifted_month = (5 * day_of_year + 2) / 153;  // 0 = March.
  const int64_t day = day_of_year - (153 * shifted_month + 2) / 5 + 1;
  const int64_t month =
      shifted_month < 10 ? shifted_month + 3 : shifted_month - 9;
  const int64_t year = year_of_era + era * 400 + (month <= 2 ? 1 : 0);
  return Padded(year, 4) + "-" + Padded(month, 2) + "-" + Padded(day, 2) + "T" +
         Padded(ms_of_day / 3600000, 2) + ":" +
         Padded(ms_of_day / 60000 % 60, 2) + ":" +
         Padded(ms_of_day / 1000 % 60, 2) + "." + Padded(ms_of_day % 1000, 3) +
         "Z";
}

}  // namespace

std::optional<Config> ParseConfig(std::string_view file_text) {
  // Windows: PhiTelemetry::Start.
  std::optional<base::DictValue> parsed =
      base::JSONReader::ReadDict(file_text, base::JSON_PARSE_RFC);
  if (!parsed) {
    return std::nullopt;
  }
  const std::string* endpoint = parsed->FindString("analytics_endpoint");
  if (!endpoint || !EndpointAllowed(*endpoint)) {
    return std::nullopt;
  }
  Config config;
  config.endpoint = *endpoint;
  if (const std::string* key = parsed->FindString("analytics_key")) {
    config.key = *key;
  }
  if (const std::string* format = parsed->FindString("analytics_format")) {
    config.format = *format;
  }
  return config;
}

bool EndpointAllowed(std::string_view url) {
  // Windows: SplitEndpointUrl. https is the rule; plain http only to a
  // literal private or loopback address, where no certificate can be issued
  // and the traffic stays on this machine or this network.
  constexpr std::string_view kHttps = "https://";
  constexpr std::string_view kHttp = "http://";
  bool secure = false;
  if (url.starts_with(kHttps)) {
    secure = true;
    url.remove_prefix(kHttps.size());
  } else if (url.starts_with(kHttp)) {
    url.remove_prefix(kHttp.size());
  } else {
    return false;
  }
  std::string_view authority = url.substr(0, url.find('/'));
  const size_t colon = authority.find(':');
  if (colon != std::string_view::npos) {
    const std::optional<int> port = ParseDigits(authority.substr(colon + 1));
    if (!port || *port <= 0 || *port > 65535) {
      return false;
    }
    authority = authority.substr(0, colon);
  }
  if (authority.empty()) {
    return false;
  }
  return secure || IsPrivateHost(authority);
}

Kernel::Kernel(Config config,
               Options options,
               base::DictValue sender_properties,
               Identity identity)
    : config_(std::move(config)),
      options_(std::move(options)),
      sender_properties_(std::move(sender_properties)),
      identity_(std::move(identity)) {}

Kernel::~Kernel() = default;

void Kernel::LoadSpool(std::string_view text) {
  // Windows: LoadSpool. The file is outside the kernel's control between
  // runs (an older build, an edit, a narrowed list): today's allow-list is
  // applied again before anything from it can be sent.
  std::optional<base::DictValue> parsed =
      base::JSONReader::ReadDict(text, base::JSON_PARSE_RFC);
  const base::ListValue* rows = parsed ? parsed->FindList("batch") : nullptr;
  if (!rows) {
    return;
  }
  for (const base::Value& value : *rows) {
    const base::DictValue* row = value.GetIfDict();
    const std::string* name = row ? row->FindString("event") : nullptr;
    if (!name || name->empty()) {
      continue;
    }
    Event event;
    event.name = *name;
    if (const std::string* module = row->FindString("module")) {
      event.module = *module;
    }
    event.unix_ms = SpoolTime(*row);
    if (const base::DictValue* properties = row->FindDict("properties")) {
      event.properties = Filter(event.module, *properties);
    }
    // A Windows spool has no per-row id: its rows go under the current one.
    const std::string* distinct_id = row->FindString("distinct_id");
    event.distinct_id = distinct_id && !distinct_id->empty()
                            ? *distinct_id
                            : identity_.distinct_id;
    Enqueue(std::move(event));
  }
}

void Kernel::Record(std::string_view module,
                    std::string_view name,
                    const base::DictValue& properties,
                    int64_t unix_ms) {
  // Windows: RecordEvent. The allow-list runs before the event is queued, so
  // a key off the list never reaches the spool on disk.
  Event event;
  event.module = std::string(module);
  event.name = std::string(name);
  event.properties = Filter(module, properties);
  event.unix_ms = unix_ms;
  event.distinct_id = identity_.distinct_id;
  Enqueue(std::move(event));
}

std::string Kernel::BatchBody() const {
  // Windows: BuildBatchBody, the one place a collector's ingest shape lives.
  const bool posthog = config_.format == "posthog";
  base::ListValue rows;
  const size_t count = std::min(queue_.size(), options_.batch_events);
  for (size_t i = 0; i < count; ++i) {
    const Event& event = queue_[i];
    base::DictValue row;
    if (posthog) {
      // The module is not a PostHog concept, so it rides along as a
      // property. The sender stamps go first so that an event's own key of
      // the same name wins; distinct_id and phi_module are the kernel's.
      base::DictValue properties = sender_properties_.Clone();
      properties.Merge(event.properties.Clone());
      properties.Set("distinct_id", event.distinct_id);
      properties.Set("phi_module", event.module);
      row.Set("event", event.name);
      row.Set("properties", std::move(properties));
      row.Set("timestamp", Iso8601Utc(event.unix_ms));
    } else {
      row = GenericRow(event);
    }
    rows.Append(std::move(row));
  }
  base::DictValue body;
  if (posthog) {
    body.Set("api_key", config_.key);
  }
  body.Set("batch", std::move(rows));
  return base::WriteJson(body).value_or(std::string());
}

std::string Kernel::SpoolText() const {
  // Windows: WriteSpool. The spool is the generic envelope, never a vendor's
  // wire shape; each row also keeps the id it was recorded under.
  if (queue_.empty()) {
    return std::string();
  }
  base::ListValue rows;
  for (const Event& event : queue_) {
    base::DictValue row = GenericRow(event);
    row.Set("distinct_id", event.distinct_id);
    rows.Append(std::move(row));
  }
  base::DictValue body;
  body.Set("batch", std::move(rows));
  return base::WriteJson(body).value_or(std::string());
}

Stats Kernel::stats() const {
  Stats stats = stats_;
  stats.queued = queue_.size();
  return stats;
}

// static
base::DictValue Kernel::GenericRow(const Event& event) {
  // Windows: BuildBatchBody's generic envelope, which is also WriteSpool's.
  base::DictValue row;
  row.Set("module", event.module);
  row.Set("event", event.name);
  row.Set("ts", static_cast<double>(event.unix_ms));
  row.Set("properties", event.properties.Clone());
  return row;
}

base::DictValue Kernel::Filter(std::string_view module,
                               const base::DictValue& properties) {
  // Windows: ScrubProperties. An unregistered module sends its event name
  // and time and nothing else.
  base::DictValue kept;
  const auto allowed = options_.allowed.find(module);
  if (allowed == options_.allowed.end()) {
    return kept;
  }
  for (const auto [key, value] : properties) {
    if (!allowed->second.contains(key)) {
      ++stats_.scrubbed;
      continue;
    }
    kept.Set(key, value.Clone());
  }
  return kept;
}

void Kernel::Enqueue(Event event) {
  // Windows: RecordEvent and LoadSpool drop the oldest above the bound.
  queue_.push_back(std::move(event));
  while (queue_.size() > options_.max_queued) {
    queue_.pop_front();
    ++stats_.dropped;
  }
  spool_dirty_ = true;
}

}  // namespace phi_client::telemetry
