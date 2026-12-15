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
// property allow-list, the spool text, the request body, when to send and
// what a result does, the consent switch and the user's identity. It
// touches no thread, clock, timer, file, socket or random source: the host
// passes the time in, calls Poll again when it says, writes the spool text
// where it keeps it, posts the body it is given and reports the result.
// One object per process, used from one thread (a host that calls it from
// several holds its own lock around it).
//
// The rules follow the Windows client's uploader (client/phi_telemetry.cc:
// RecordEvent, ScrubProperties, LoadSpool, WriteSpool, BuildBatchBody,
// SplitEndpointUrl, SetEnabled, RunUploadLoop, TakeBatch, ReturnBatch), so
// that either client can host it; identity follows the Mac client
// (AccountController/Account.swift), which the Windows one does not have.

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

// What the user's consent switch governs.
enum class ConsentMode {
  // Events are queued and sent whatever the switch says; the switch
  // decides identification (the Mac client's Account.swift,
  // syncPostHogIdentity and metricsReportingEnabledChanged): off by
  // default; while off Identify does nothing; switching off while somebody
  // is identified resets to a new anonymous id at once, so no later event
  // carries the account's id.
  kGatesIdentity,
  // The Windows client's rule (PhiTelemetry::SetEnabled): off by default;
  // while off nothing is queued, nothing is taken and no spool is kept; a
  // live opt-out gets one final pass with no retry, then the queue is
  // purged; off at start discards the reloaded backlog unsent.
  kGatesEvents,
};

struct Options {
  // At most this many events go in one request body.
  size_t batch_events = 64;
  // The queue's bound; the oldest events are dropped first.
  size_t max_queued = 2000;
  // The Windows client's waits (RunUploadLoop): a batch goes out when an
  // event arrives or this long after the last pass; after a failed batch
  // the wait starts at backoff_start_ms and doubles up to backoff_max_ms.
  int64_t idle_flush_ms = 30 * 1000;
  int64_t backoff_start_ms = 5 * 1000;
  int64_t backoff_max_ms = 10 * 60 * 1000;
  ConsentMode consent_mode = ConsentMode::kGatesEvents;
  // Module -> the property keys its events may carry. A module that is not
  // listed sends no properties; a key that is not listed is dropped and
  // counted (Stats::scrubbed).
  std::map<std::string, std::set<std::string, std::less<>>, std::less<>>
      allowed;
  // The person properties an $identify event may set ($set).
  std::set<std::string, std::less<>> identity_set_keys;
  // A fresh id for one event (UUID text; the analytics service prefers a
  // UUIDv7): asked once per event when it is recorded or queued by Identify,
  // and for a spool row that has none. The event keeps it in the spool and is
  // sent with it every time, so that the service can drop a copy of a resent
  // event. Unset, or returning "", the event has no id.
  std::function<std::string()> new_event_id;
};

// The id events are sent under. While nobody is identified the two are the
// same.
struct Identity {
  std::string anonymous_id;
  std::string distinct_id;
};

// One request for the host to post: `body` to the configured endpoint.
struct Upload {
  int id = 0;
  std::string body;
  size_t events = 0;
};

// What Poll asks of the host: post `upload` (and report its result through
// OnUploadResult), and call Poll again after `wait_ms` milliseconds or as
// soon as another input arrives (an event, a consent change, a result).
// -1: no wait; only another input can make Poll do something.
struct Step {
  std::optional<Upload> upload;
  int64_t wait_ms = -1;
};

struct Stats {
  size_t queued = 0;
  uint64_t sent = 0;
  uint64_t dropped = 0;   // Over the bound, or rejected by the collector.
  uint64_t scrubbed = 0;  // Properties removed by the allow-list.
  uint64_t failures = 0;  // Requests that did not succeed.
  int last_status = 0;    // HTTP status of the last result; 0: no response.
};

class Kernel {
 public:
  // `sender_properties` go into every event's properties on the wire ($lib,
  // $os, the app version: the keys the PostHog SDKs set).
  //
  // Every `now_ms` is the host's monotonic clock in milliseconds; a value
  // smaller than an earlier one counts as no time passed. Every `unix_ms`
  // is the wall clock, used only for an event's time.
  Kernel(Config config,
         Options options,
         base::DictValue sender_properties,
         Identity identity,
         int64_t now_ms);
  Kernel(const Kernel&) = delete;
  Kernel& operator=(const Kernel&) = delete;
  ~Kernel();

  // Appends the events of a spool a previous run left (`text` as
  // SpoolText() wrote it, or the Windows client's spool). Today's allow-list
  // is applied again, then a row without an event name is skipped and one
  // with a "$" name other than $identify is refused (counted as dropped); a row
  // without a distinct_id (or with an empty one) takes the current one, and one
  // without a "uuid" string shaped as a UUID (36 characters, hex of either
  // case, dashes at 8, 13, 18 and 23) a new event id. Text that is not a spool
  // adds nothing. The host reads at most 8 MB of the file,
  // as the Windows client does (ReadFileUtf8): a longer file is cut, is then no
  // JSON, and gives no rows.
  void LoadSpool(std::string_view text);

  // Queues one event, stamped with the current distinct_id and a new event id,
  // and asks for a pass at the next Poll. In kGatesEvents without consent it
  // is dropped and not counted (the Windows client's RecordEvent). A name that
  // starts with "$" is refused (those are the analytics service's own
  // events), and so are properties that
  // cannot be written as JSON (a binary value, nesting past the writer's
  // limit): both counted as dropped.
  void Record(std::string_view module,
              std::string_view name,
              const base::DictValue& properties,
              int64_t unix_ms);

  // The user's consent switch; its effect depends on Options::consent_mode.
  // `new_anonymous_id` is used only when kGatesIdentity resets the
  // identity (switched off while somebody is identified); the host passes
  // a fresh one on every call so that it cannot be forgotten.
  void SetConsent(bool enabled, int64_t now_ms, std::string new_anonymous_id);

  // Identifies the user as `distinct_id` (the rules of the Mac client's
  // Account.swift, PostHogIdentityResetPolicy): when another user is
  // identified, a Reset(`new_anonymous_id`) comes first; then an $identify
  // event is queued under `distinct_id`, carrying the anonymous id and
  // `set_properties` limited to Options::identity_set_keys (no $set when
  // none remains), and later events go under `distinct_id`. When
  // `distinct_id` is already the current id: no reset and no second
  // $identify, only a $set event with the limited `set_properties`, or
  // nothing when none remains. In kGatesIdentity without consent: nothing
  // at all. In kGatesEvents without consent the identity changes but
  // nothing is queued.
  void Identify(std::string_view distinct_id,
                const base::DictValue& set_properties,
                std::string new_anonymous_id,
                int64_t unix_ms);
  // Back to anonymous with a new anonymous id, when somebody is identified;
  // nothing when nobody is. Events already queued keep their ids.
  void Reset(std::string new_anonymous_id);

  // The next thing to do. While an upload is out, nothing: the host must
  // report a result for every upload it was handed (a lost request is a
  // failed one); until then the kernel waits, and nothing is lost: the
  // events stay in the spool text.
  Step Poll(int64_t now_ms);
  // The result of the upload `upload_id`: `transport_ok` when a response
  // came, `status` its HTTP status. A result for another id is ignored.
  void OnUploadResult(int upload_id,
                      bool transport_ok,
                      int status,
                      int64_t now_ms);

  // What the spool file should hold now: the queue in the generic envelope
  // with each event's distinct_id and id, an upload that is out included. ""
  // means no spool file should exist: nothing is queued, or (kGatesEvents) the
  // user has not consented. The queue holds only events that can be
  // written, so "" never stands for a failed write.
  std::string SpoolText() const;
  // The queue changed since the last MarkSpoolWritten().
  bool spool_dirty() const { return spool_dirty_; }
  void MarkSpoolWritten() { spool_dirty_ = false; }

  const Identity& identity() const { return identity_; }
  // The identity changed since the last MarkIdentitySaved().
  bool identity_dirty() const { return identity_dirty_; }
  void MarkIdentitySaved() { identity_dirty_ = false; }
  Stats stats() const;

 private:
  struct Event {
    std::string module;
    std::string name;
    base::DictValue properties;
    int64_t unix_ms = 0;
    std::string distinct_id;
    // The event's own id, sent as "uuid": made once by Options::new_event_id
    // and never changed; "" when the host gives none.
    std::string uuid;
  };

  // One row of the generic envelope: module, event, ts, properties.
  static base::DictValue GenericRow(const Event& event);
  // `properties` without the keys an event of `module` named `name` may not
  // carry.
  base::DictValue Filter(std::string_view module,
                         std::string_view name,
                         const base::DictValue& properties);
  // Events are queued only while this holds (kGatesEvents: consent).
  bool Accepting() const;
  // A new event id from Options::new_event_id; "" when it is unset.
  std::string NewEventId() const;
  void Enqueue(Event event);
  // The request body for the first `count` events of the queue, in the
  // PostHog /batch/ shape when the format is "posthog", else in the generic
  // envelope; nullopt when it cannot be written.
  std::optional<std::string> BatchBody(size_t count) const;
  // `now_ms`, or the latest time seen when the clock went back.
  int64_t Now(int64_t now_ms);
  // Takes the upload out of the queue's front `events` long.
  void DropFront(size_t events);

  const Config config_;
  const Options options_;
  const base::DictValue sender_properties_;
  Identity identity_;
  bool identity_dirty_ = false;
  // The queue; an upload that is out is its first `in_flight_events_`
  // events, kept until the result so that the spool still holds them.
  std::deque<Event> queue_;
  int in_flight_id_ = 0;  // 0: no upload is out.
  size_t in_flight_events_ = 0;
  int last_upload_id_ = 0;
  bool spool_dirty_ = false;
  // An event arrived (or a final pass began) since the last pass: the next
  // Poll takes a batch without waiting (the Windows client's wake_ event).
  bool wake_pending_ = false;
  int64_t backoff_ms_ = 0;  // 0: no back-off.
  int64_t deadline_ms_ = 0;
  int64_t last_now_ms_ = 0;
  bool consent_ = false;
  // kGatesEvents: the opt-out's final pass is under way.
  bool draining_ = false;
  Stats stats_;
};

}  // namespace phi_client::telemetry

#endif  // PHIBROWSER_WIN_CLIENT_PHI_TELEMETRY_KERNEL_H_
