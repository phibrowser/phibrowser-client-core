// Copyright 2026 Phinomenon Inc.
// Licensed under the Apache License, Version 2.0; see the LICENSE file.

#ifndef PHIBROWSER_WIN_CLIENT_PHI_TELEMETRY_KERNEL_H_
#define PHIBROWSER_WIN_CLIENT_PHI_TELEMETRY_KERNEL_H_

#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <string_view>

#include "base/values.h"

namespace phi_client::telemetry {

// The product-analytics uploader's kernel: the event queue, the per-module
// property allow-list, the spool text and the request body. It touches no
// thread, clock, file, socket or random source: the host passes the time in,
// writes the spool text where it keeps it and posts the body it is given.
// One object per process, used from one thread (a host that calls it from
// several holds its own lock around it).
//
// The rules follow the Windows client's uploader (client/phi_telemetry.cc:
// RecordEvent, ScrubProperties, LoadSpool, WriteSpool, BuildBatchBody,
// SplitEndpointUrl), so that either client can host it.

// The configuration file, the members the Windows client reads
// (phi_telemetry.cc, PhiTelemetry::Start):
//   {"analytics_endpoint": "<full URL of the batch endpoint>",
//    "analytics_key": "<project key>", "analytics_format": "posthog"}
struct Config {
  std::string endpoint;
  std::string key;     // May be empty: the body then has an empty api_key.
  std::string format;  // "posthog", or anything else for the generic envelope.
};

// Empty when `file_text` is not a JSON object or its analytics_endpoint is
// missing, not a string, empty or refused by EndpointAllowed. A missing or
// non-string key or format is read as "". Other members are ignored.
std::optional<Config> ParseConfig(std::string_view file_text);

// https to any host; plain http only to a literal loopback or private IPv4
// address (127/8, 10/8, 172.16/12, 192.168/16) or "localhost", with an
// optional port in 1..65535. A host name is never eligible over http: it
// resolves wherever DNS says.
bool EndpointAllowed(std::string_view url);

struct Options {
  // At most this many events go in one request body.
  size_t batch_events = 64;
  // The queue's bound; the oldest events are dropped first.
  size_t max_queued = 2000;
  // Module -> the property keys its events may carry. A module that is not
  // listed sends no properties; a key that is not listed is dropped and
  // counted (Stats::scrubbed).
  std::map<std::string, std::set<std::string, std::less<>>, std::less<>>
      allowed;
};

// The id events are sent under. While nobody is identified the two are the
// same.
struct Identity {
  std::string anonymous_id;
  std::string distinct_id;
};

struct Stats {
  size_t queued = 0;
  uint64_t sent = 0;
  uint64_t dropped = 0;   // Over the bound, or rejected by the collector.
  uint64_t scrubbed = 0;  // Properties removed by the allow-list.
  uint64_t failures = 0;
  int last_status = 0;
};

class Kernel {
 public:
  // `sender_properties` go into every event's properties on the wire ($lib,
  // $os, the app version: the keys the PostHog SDKs set).
  Kernel(Config config,
         Options options,
         base::DictValue sender_properties,
         Identity identity);
  Kernel(const Kernel&) = delete;
  Kernel& operator=(const Kernel&) = delete;
  ~Kernel();

  // Appends the events of a spool a previous run left (`text` as
  // SpoolText() wrote it, or the Windows client's spool). Today's allow-list
  // is applied again; a row without an event name is skipped; a row without
  // a distinct_id (or with an empty one) takes the current one. Text that is
  // not a spool adds nothing. The host reads at most 8 MB of the file, as the
  // Windows client does (ReadFileUtf8): a longer file is cut, is then no
  // JSON, and gives no rows.
  void LoadSpool(std::string_view text);

  // Queues one event, stamped with the current distinct_id. `unix_ms` is the
  // wall-clock time of the event.
  void Record(std::string_view module,
              std::string_view name,
              const base::DictValue& properties,
              int64_t unix_ms);

  // The request body for the next batch: the first `batch_events` events of
  // the queue, in the PostHog /batch/ shape when the format is "posthog",
  // else in the generic envelope. The queue is not changed.
  std::string BatchBody() const;

  // What the spool file should hold now: the queue in the generic envelope
  // with each event's distinct_id. "" means no spool file should exist.
  std::string SpoolText() const;
  // The queue changed since the last MarkSpoolWritten().
  bool spool_dirty() const { return spool_dirty_; }
  void MarkSpoolWritten() { spool_dirty_ = false; }

  const Identity& identity() const { return identity_; }
  Stats stats() const;

 private:
  struct Event {
    std::string module;
    std::string name;
    base::DictValue properties;
    int64_t unix_ms = 0;
    std::string distinct_id;
  };

  // One row of the generic envelope: module, event, ts, properties.
  static base::DictValue GenericRow(const Event& event);
  // `properties` without the keys `module` may not carry.
  base::DictValue Filter(std::string_view module,
                         const base::DictValue& properties);
  void Enqueue(Event event);

  const Config config_;
  const Options options_;
  const base::DictValue sender_properties_;
  Identity identity_;
  std::deque<Event> queue_;
  bool spool_dirty_ = false;
  Stats stats_;
};

}  // namespace phi_client::telemetry

#endif  // PHIBROWSER_WIN_CLIENT_PHI_TELEMETRY_KERNEL_H_
