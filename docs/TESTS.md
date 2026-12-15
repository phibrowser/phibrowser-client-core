# Tests

The only tests in this repository are the tests of the code written here,
`port/tests/` (the last section).

## Upstream's host tests were removed

This repository first imported upstream's host tests (six tests, `json_lite.h`
and the Mac-written sync vectors) unchanged from the Windows client at
commit `b5cb6c4` (2026-10-16). On 2026-11-23, before the repository was
published, they were removed: upstream had removed them from its public
repository one commit later as internal tooling, and three of the files
carried a copyright header that is not this repository's Apache-2.0 one.
They can still be found in upstream's history (`b5cb6c4`) and in this
repository's history up to the commit that removed them.

Consequence: these components have no test in this repository any more.
`core/` is edited here now (`README.md`, "Who edits what"), so a test for
any of them is new code written here, beside the tests of `port/`.

- the sync merge core, ranks, clock, client tag hash and URL rule
  normalisation, and the Mac-written sync vectors that checked them;
- the account local store, apart from what `port/tests/` covers (the
  durable write, the account directories, opening, writing and reading back
  the guest account's store, and the manifest states);
- Guest to account migration;
- the sync status summary;
- the key-layer primitives (HPKE, envelopes, recovery key);
- the invalidation stream parser.

The sync engine proper (`phi_sync_engine.cc`, `phi_sync_rules.cc`,
`phi_sync_keys.cc`, `phi_sync_bookmarks.cc`, `phi_sync_pins.cc`,
`phi_sync_owned.cc`, `phi_sync_owned_kinds.cc`, `phi_sync_protocol.cc`,
`phi_sync_spaces.cc`) was compiled but not executed by any test before this
as well: upstream's `sync_engine_test` and `sync_keys_test` do not compile
against today's interfaces. `phi_tab_store.cc` and `phi_chromium_sync.cc`
never had a host test.

## A pass needs its last line

Exit status 0 is not enough for a pass: a binary that ran nothing would
have it too. Each entry of `PORT_TESTS` in `build/build.py` carries a
regular expression that the last line a run prints must match, and a run
that exits 0 without it fails the build. The tests written here count their
checks, and zero is refused.

## Tests of `port/`

`port/tests/base_test.cc` covers `port/base/` through the imported compat
headers (`base/base64.h`, `base/strings/string_number_conversions.h`); it
links `port/base/*.cc` and BoringSSL. It is compiled with the core's
settings and run by `build/build.py` (`PORT_TESTS`).
Its last line is `base_test: N checks passed`.
`build/build_test.py` fails when a source under `port/` is linked by no
test.

What is expected is what upstream's `client/compat/base.cc` (at `2931e0e`)
does, and each test names the lines: base64 with the standard alphabet and
padding, a strict decode that leaves the output alone when it fails,
integers as plain decimals, and doubles as the shortest digits that read
back, without an exponent while the decimal point sits in (-6, 12] and as
`1.5e+21` otherwise. The text of a double has to be the same on every
platform, because what one writes another reads.

Not pinned by a test: infinities and NaN. Upstream's steps turn the text
`std::to_chars` gives for them into `i.f` and `n.n`, and what MSVC's
`std::to_chars` gives for a NaN could not be determined from the source.
No caller in the core passes a double today (`phi_tab_store.cc` writes
strings and `int`s).

### `store_files_test` and `store_usable_test` (`port/store/`)

`store_files_test.cc` covers the durable write (`WriteFileDurable`), the
account directory names and the directory tree. It does not open a store.
`store_usable_test.cc` opens the guest account's store in a temporary root,
makes a Space, a pinned tab, a bookmark folder and a bookmark in it, closes,
opens again with a new object and reads the same rows back; it also
compares `PrepareManifest` with the imported store's own manifest handling
for nine manifest states (absent, current, older, newer, unreadable), byte
for byte. Their last lines are `store_files_test: N checks passed` and
`store_usable_test: N checks passed`.

The write is tested three ways: the order of the calls (write the temp
file, fsync it, rename, fsync the directory) against a recording file
system; a failure injected at each step, which must leave the old file and
no temp file; and a writer killed with SIGKILL at random moments 40 times,
after which the file is always one whole payload or the other. The first
two argue for power loss, the third only for process death: a power cut
itself is not tested.

The expectations come from Windows `client/phi_local_store.cc:105-124`
(temp file, flush, replace with write-through) and
`client/phi_account_storage.cc`, and from the imported store's code for the
manifest states. What is not pinned: the Mac's durability (Foundation's
atomic write; whether it fsyncs is not in the Mac sources).

### `telemetry_kernel_test` (`core/client/phi_telemetry_kernel`)

The first test of a `core/` file written here. The kernel is the
product-analytics uploader without its platform parts: the event queue, the
per-module property allow-list, the spool text, the request body, when to
send and what a result does, the consent switch and the user's identity. It
links the kernel, the compat JSON and values sources and
`port/base/string_number_conversions.cc`; nothing else, because the kernel
touches no thread, clock, timer, file or socket: every time is an argument,
so the waits are checked to the millisecond. Its last line is
`telemetry_kernel_test: N checks passed`.

What is expected is what the Windows client's uploader
(`client/phi_telemetry.cc`) does, and each test names the function:
the configuration members and the endpoint rule (`Start`,
`SplitEndpointUrl`, `IsPrivateHost`: https anywhere, plain http only to a
literal loopback or private IPv4 address or `localhost`), the allow-list
applied before an event is queued and again when a spool is reloaded
(`ScrubProperties`, `RecordEvent`, `LoadSpool`), the bound of 2000 events
with the oldest dropped first, the spool's generic envelope (`WriteSpool`)
and the PostHog `/batch/` body (`BuildBatchBody`), with its ISO-8601
timestamps checked at three fixed times. Then the upload loop
(`RunUploadLoop`, `TakeBatch`, `ReturnBatch`, `DiscardQueue`): the first
wait of 30 s sends a reloaded spool, a long queue goes one batch of 64 per
wake-up or per 30 s, an event during a request makes the next pass
immediate and cuts a back-off short, the back-off of 5 s doubles to 10 min
over ten failures and ends on a success or a 4xx, a 4xx drops the batch, a
failed batch goes back to the front under the bound. And the consent
switch of the Windows client (`SetEnabled`), row by row: off by default, a
reloaded backlog discarded by a "no", one final pass with no retry on a
live opt-out, over more than one batch, through a 4xx, with consent given
back during the pass and with a batch out at the opt-out. JSON is compared by value: both sides are parsed and the
values compared.

Not the Windows client's: each spool row also keeps the `distinct_id` it
was recorded under (a Windows spool, which has none, still loads) and the
event's own id, `uuid`, which the host's generator gave it when it was
recorded (or queued by an identification) and which the PostHog body sends
as the row's top-level `uuid`, so that a batch sent again after an exit or a
failure is the same body byte for byte and the service can drop the copy; a
row without an id, or with one not shaped as a UUID, gets a new one when it is
loaded and keeps it from then on; without a generator no id is written. A
spool row whose `ts` is not a time between 1970 and 9999 reads as 0 (a
timestamp outside that range is clamped to it). A batch that is out stays
in the spool until its result, so the spool text is right at any moment and
no flush is needed at exit. An event whose properties cannot be written as
JSON is not queued, so that an empty spool text always means "nothing to
keep", and a body that cannot be written is dropped, never posted empty. A
clock that goes back counts as no time passed. A second consent mode, in
which events are always queued and sent and the switch governs
identification: no identification while it is off, and switching it off
resets an identified user to a new anonymous id at once. Identity, which the Windows client does not have, follows the Mac
client (`AccountController/Account.swift`): `$identify` carries the
anonymous id and the allowed person properties, identifying another user
resets to a new anonymous id first, the same user again sends only a `$set`
event (or nothing), a reset when nobody is identified does nothing, events keep the id they were recorded under, and a module's event
name that starts with `$` is refused.
