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
  // Takes the next dotted number off `host` (the last one when `last`), or
  // nullopt when `host` does not start with one.
  auto next_octet = [&host](bool last) -> std::optional<int> {
    const size_t dot = host.find('.');
    if (last != (dot == std::string_view::npos)) {
      return std::nullopt;  // A name, not a literal: it could resolve anywhere.
    }
    const std::string_view digits = host.substr(0, last ? host.size() : dot);
    const std::optional<int> value = ParseDigits(digits);
    if (digits.size() > 3 || !value || *value > 255) {
      return std::nullopt;
    }
    host = last ? std::string_view() : host.substr(dot + 1);
    return value;
  };
  // Named, not an array: the Windows client's compiler refuses the indexing.
  const std::optional<int> a = next_octet(false);
  const std::optional<int> b = a ? next_octet(false) : std::nullopt;
  const std::optional<int> c = b ? next_octet(false) : std::nullopt;
  const std::optional<int> d = c ? next_octet(true) : std::nullopt;
  if (!d) {
    return false;
  }
  return *a == 127 || *a == 10 || (*a == 172 && *b >= 16 && *b < 32) ||
         (*a == 192 && *b == 168);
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

// Whether the spool row of an event with these properties can be written:
// no binary value, no nesting past the JSON writer's limit.
bool Writable(const base::DictValue& properties) {
  base::DictValue row;
  row.Set("properties", properties.Clone());
  base::ListValue rows;
  rows.Append(std::move(row));
  base::DictValue body;
  body.Set("batch", std::move(rows));
  return base::WriteJson(body).has_value();
}

// Whether `text` has a UUID's shape: 36 characters, hex digits of either case
// (RFC 9562 section 4: written in lower case, read in either) with dashes at
// 8, 13, 18 and 23. The version and variant are not checked.
bool UuidShaped(std::string_view text) {
  if (text.size() != 36) {
    return false;
  }
  for (size_t i = 0; i < text.size(); ++i) {
    const char c = text[i];
    const bool dash = i == 8 || i == 13 || i == 18 || i == 23;
    const bool hex = (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') ||
                     (c >= 'A' && c <= 'F');
    if (dash ? c != '-' : !hex) {
      return false;
    }
  }
  return true;
}

// The analytics service's own events ($identify, $pageview, ...): never
// recorded by a module (the Mac client's ChromiumAnalyticsRelay drops them).
bool Reserved(std::string_view name) {
  return name.starts_with("$");
}

constexpr std::string_view kIdentifyEvent = "$identify";
// Person properties of a user who is already identified. That the PostHog
// SDKs send this rather than a second $identify for an unchanged id is an
// inference from PostHog's documentation of the $set event, not checked
// against an SDK's source.
constexpr std::string_view kSetEvent = "$set";

// The events only Identify queues; their properties follow their own rule.
bool IdentityEvent(std::string_view name) {
  return name == kIdentifyEvent || name == kSetEvent;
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
               Identity identity,
               int64_t now_ms)
    : config_(std::move(config)),
      options_(std::move(options)),
      sender_properties_(std::move(sender_properties)),
      identity_(std::move(identity)),
      // Windows: RunUploadLoop's first wait is the idle one.
      deadline_ms_(now_ms + options_.idle_flush_ms),
      last_now_ms_(now_ms) {}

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
    if (!row) {
      continue;
    }
    Event event;
    if (const std::string* module = row->FindString("module")) {
      event.module = *module;
    }
    if (const std::string* name = row->FindString("event")) {
      event.name = *name;
    }
    event.unix_ms = SpoolTime(*row);
    // Filtered before a nameless row is skipped, as Windows does, so that
    // the count of removed properties is the same.
    if (const base::DictValue* properties = row->FindDict("properties")) {
      event.properties = Filter(event.module, event.name, *properties);
    }
    if (event.name.empty()) {
      continue;
    }
    if (Reserved(event.name) && !IdentityEvent(event.name)) {
      ++stats_.dropped;  // As Record refuses it.
      continue;
    }
    // A Windows spool has no per-row id: its rows go under the current one.
    const std::string* distinct_id = row->FindString("distinct_id");
    event.distinct_id = distinct_id && !distinct_id->empty()
                            ? *distinct_id
                            : identity_.distinct_id;
    // A row written before events had ids, or by the Windows client, gets one
    // now; the spool keeps it from then on. So does a row whose id is not
    // shaped as a UUID: sent on, it could cost the whole batch.
    const std::string* uuid = row->FindString("uuid");
    event.uuid = uuid && UuidShaped(*uuid) ? *uuid : NewEventId();
    Enqueue(std::move(event));
  }
}

void Kernel::Record(std::string_view module,
                    std::string_view name,
                    const base::DictValue& properties,
                    int64_t unix_ms) {
  // Windows: RecordEvent. The allow-list runs before the event is queued, so
  // a key off the list never reaches the spool on disk. Without consent in
  // kGatesEvents the event is dropped, not counted, as Windows does.
  if (!Accepting()) {
    return;
  }
  if (Reserved(name)) {
    ++stats_.dropped;
    return;
  }
  Event event;
  event.module = std::string(module);
  event.name = std::string(name);
  event.properties = Filter(module, name, properties);
  event.unix_ms = unix_ms;
  event.distinct_id = identity_.distinct_id;
  event.uuid = NewEventId();
  Enqueue(std::move(event));
  wake_pending_ = true;
}

std::optional<std::string> Kernel::BatchBody(size_t count) const {
  // Windows: BuildBatchBody, the one place a collector's ingest shape lives.
  const bool posthog = config_.format == "posthog";
  base::ListValue rows;
  for (size_t i = 0; i < count && i < queue_.size(); ++i) {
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
      // PostHog drops a copy of an event with the same uuid, name, distinct
      // id and day: a batch sent again after an exit or a failure is not
      // counted twice.
      if (!event.uuid.empty()) {
        row.Set("uuid", event.uuid);
      }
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
  return base::WriteJson(body);
}

void Kernel::SetConsent(bool enabled,
                        int64_t now_ms,
                        std::string new_anonymous_id) {
  Now(now_ms);
  if (options_.consent_mode == ConsentMode::kGatesIdentity) {
    // Mac: metricsReportingEnabledChanged resets before the setting's own
    // event, and syncPostHogIdentity identifies only with consent. Events
    // are not affected; those already queued keep their ids.
    consent_ = enabled;
    if (!enabled) {
      Reset(std::move(new_anonymous_id));
    }
    return;
  }
  // Windows: SetEnabled. The queue it looks at excludes a batch that is
  // out, which here is the queue's front.
  const bool changed = consent_ != enabled;
  consent_ = enabled;
  if (enabled) {
    // The queue may hold a reloaded backlog that the spool text now shows.
    spool_dirty_ = spool_dirty_ || changed;
    return;
  }
  const size_t waiting = queue_.size() - in_flight_events_;
  if (changed && waiting > 0) {
    // A live opt-out: what was captured under consent goes in one pass,
    // with no retry; nothing new is queued.
    draining_ = true;
    wake_pending_ = true;
  } else if (!changed) {
    // Off and not on this run: the backlog from the previous run goes
    // unsent.
    stats_.dropped += waiting;
    queue_.resize(in_flight_events_);
    draining_ = false;
  }
  spool_dirty_ = true;  // No spool without consent.
}

void Kernel::Identify(std::string_view distinct_id,
                      const base::DictValue& set_properties,
                      std::string new_anonymous_id,
                      int64_t unix_ms) {
  // Mac: syncPostHogIdentity identifies only with consent, then
  // resetPostHogIdentityBeforeIdentifyingIfNeeded and PostHogSDK.identify.
  if (options_.consent_mode == ConsentMode::kGatesIdentity && !consent_) {
    return;
  }
  const bool same = identity_.distinct_id == distinct_id;
  if (!same) {
    Reset(std::move(new_anonymous_id));
    identity_.distinct_id = std::string(distinct_id);
    identity_dirty_ = true;
  }
  if (!Accepting()) {
    return;
  }
  base::DictValue properties;
  if (!same) {
    properties.Set("$anon_distinct_id", identity_.anonymous_id);
  }
  properties.Set("$set", set_properties.Clone());
  Event event;
  event.name = std::string(same ? kSetEvent : kIdentifyEvent);
  event.properties = Filter(event.module, event.name, properties);
  if (same && event.properties.empty()) {
    return;  // The same user and nothing to set: nothing to send.
  }
  event.unix_ms = unix_ms;
  event.distinct_id = identity_.distinct_id;
  event.uuid = NewEventId();
  Enqueue(std::move(event));
  wake_pending_ = true;
}

void Kernel::Reset(std::string new_anonymous_id) {
  // Mac: PostHogIdentityResetPolicy.shouldReset, with reuseAnonymousId off.
  if (identity_.distinct_id == identity_.anonymous_id) {
    return;
  }
  identity_.anonymous_id = std::move(new_anonymous_id);
  identity_.distinct_id = identity_.anonymous_id;
  identity_dirty_ = true;
}

Step Kernel::Poll(int64_t now_ms) {
  // Windows: RunUploadLoop, one turn of it: a wake-up or the end of the
  // wait takes a batch.
  const int64_t now = Now(now_ms);
  Step step;
  if (in_flight_id_ != 0) {
    return step;
  }
  if (!wake_pending_ && now < deadline_ms_) {
    step.wait_ms = deadline_ms_ - now;
    return step;
  }
  wake_pending_ = false;
  // Windows: TakeBatch. Nothing leaves without consent in kGatesEvents,
  // except the opt-out's final pass.
  const bool may_take = Accepting() || draining_;
  const size_t count =
      may_take ? std::min(queue_.size(), options_.batch_events) : 0;
  if (count == queue_.size()) {
    draining_ = false;  // The pass took its last batch.
  }
  std::optional<std::string> body;
  if (count > 0) {
    body = BatchBody(count);
    if (!body) {
      // Never posted as an empty body; retrying would wedge the queue, so
      // the batch is dropped as a refused one is.
      DropFront(count);
      stats_.dropped += count;
      spool_dirty_ = true;
    }
  }
  if (!body) {
    backoff_ms_ = 0;
    deadline_ms_ = now + options_.idle_flush_ms;
    step.wait_ms = options_.idle_flush_ms;
    return step;
  }
  in_flight_id_ = ++last_upload_id_;
  in_flight_events_ = count;
  step.upload = Upload{in_flight_id_, std::move(*body), count};
  return step;
}

void Kernel::OnUploadResult(int upload_id,
                            bool transport_ok,
                            int status,
                            int64_t now_ms) {
  const int64_t now = Now(now_ms);
  if (in_flight_id_ == 0 || upload_id != in_flight_id_) {
    return;
  }
  const size_t count = in_flight_events_;
  in_flight_id_ = 0;
  in_flight_events_ = 0;
  // Windows: PostBatch and RunUploadLoop. Without a response there is no
  // status; a 4xx is the collector refusing this payload, which is dropped
  // rather than retried forever.
  status = transport_ok ? status : 0;
  const bool ok = status >= 200 && status < 300;
  const bool refused = status >= 400 && status < 500;
  stats_.last_status = status;
  spool_dirty_ = true;
  if (ok) {
    stats_.sent += count;
    DropFront(count);
  } else {
    ++stats_.failures;
  }
  if (ok || refused) {
    if (refused) {
      stats_.dropped += count;
      DropFront(count);
    }
    backoff_ms_ = 0;
    deadline_ms_ = now + options_.idle_flush_ms;
    return;
  }
  if (options_.consent_mode == ConsentMode::kGatesEvents && !consent_) {
    // Windows: DiscardQueue. Consent went while the batch was out, or this
    // was the final pass: nothing is kept for a retry.
    stats_.dropped += queue_.size();
    queue_.clear();
    draining_ = false;
    backoff_ms_ = 0;
    deadline_ms_ = now + options_.idle_flush_ms;
    return;
  }
  // Windows: ReturnBatch. The batch never left the queue's front; the bound
  // applies to it again.
  while (queue_.size() > options_.max_queued) {
    queue_.pop_front();
    ++stats_.dropped;
  }
  backoff_ms_ = backoff_ms_ != 0
                    ? std::min(2 * backoff_ms_, options_.backoff_max_ms)
                    : options_.backoff_start_ms;
  deadline_ms_ = now + backoff_ms_;
}

std::string Kernel::NewEventId() const {
  return options_.new_event_id ? options_.new_event_id() : std::string();
}

bool Kernel::Accepting() const {
  return options_.consent_mode == ConsentMode::kGatesIdentity || consent_;
}

int64_t Kernel::Now(int64_t now_ms) {
  last_now_ms_ = std::max(last_now_ms_, now_ms);
  return last_now_ms_;
}

void Kernel::DropFront(size_t events) {
  queue_.erase(queue_.begin(),
               queue_.begin() + static_cast<std::ptrdiff_t>(
                                    std::min(events, queue_.size())));
}

std::string Kernel::SpoolText() const {
  // Windows: WriteSpool. The spool is the generic envelope, never a vendor's
  // wire shape; each row also keeps the id it was recorded under and its own
  // event id. In kGatesEvents it exists only under consent: a final pass's
  // remainder is never written down.
  if (queue_.empty() || !Accepting()) {
    return std::string();
  }
  base::ListValue rows;
  for (const Event& event : queue_) {
    base::DictValue row = GenericRow(event);
    row.Set("distinct_id", event.distinct_id);
    if (!event.uuid.empty()) {
      row.Set("uuid", event.uuid);
    }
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
                               std::string_view name,
                               const base::DictValue& properties) {
  base::DictValue kept;
  if (IdentityEvent(name)) {
    // Not a module's event: the anonymous id $identify merges, and the
    // person properties limited to their own list.
    for (const auto [key, value] : properties) {
      if (key == "$anon_distinct_id" && name == kIdentifyEvent &&
          value.is_string()) {
        kept.Set(key, value.Clone());
      } else if (key == "$set" && value.is_dict()) {
        base::DictValue set;
        for (const auto [set_key, set_value] : value.GetDict()) {
          if (options_.identity_set_keys.contains(set_key)) {
            set.Set(set_key, set_value.Clone());
          } else {
            ++stats_.scrubbed;
          }
        }
        if (!set.empty()) {
          kept.Set(key, std::move(set));
        }
      } else {
        ++stats_.scrubbed;
      }
    }
    return kept;
  }
  // Windows: ScrubProperties. An unregistered module sends its event name
  // and time and nothing else.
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
  if (!Writable(event.properties)) {
    // Kept out, so that SpoolText's "" never stands for a failed write.
    ++stats_.dropped;
    return;
  }
  // Windows: RecordEvent and LoadSpool drop the oldest above the bound; a
  // batch that is out (the queue's front here) is not counted, as in
  // Windows it has left the queue.
  queue_.push_back(std::move(event));
  while (queue_.size() - in_flight_events_ > options_.max_queued) {
    queue_.erase(queue_.begin() +
                 static_cast<std::ptrdiff_t>(in_flight_events_));
    ++stats_.dropped;
  }
  // Without consent in kGatesEvents the spool is left as it is (Windows:
  // LoadSpool writes nothing; the file waits for the answer).
  spool_dirty_ = spool_dirty_ || Accepting();
}

}  // namespace phi_client::telemetry
