# Repeater Polling

Repeater observers can poll nearby repeaters for battery voltage, temperature and status, and
upload the results over MQTT. The observer logs in to each target as a **guest** under a
separate polling key, asks for telemetry, and never floods: only direct neighbors are polled.

Polling is in testing. It ships only in the poll test channel (`observer-firmware-poll`) and
is not on the beta or production channels yet.

A shared polling standard is being worked out in
[CoreScope#2502](https://github.com/Kpa-clawbot/CoreScope/issues/2502). Its core is local mode:
you choose the targets, the node polls on its own schedule within fixed limits, and any analyzer
on your broker can use the signed readings. Talking to an analyzer (Beacon or CoreScope mode) is
an optional extension. See [POLLING_PROTOCOL.md](POLLING_PROTOCOL.md) §1.2.

## Getting the poll build

Flash the `-poll` version from the flasher, or switch a running node over the air:

```
ota branch poll                  # or: ota branch beta / ota branch prod to leave
ota update
```

- `ota branch poll` works only on the repeater boards in `scripts/poll-ota-variants.txt`;
  other boards reply `ERR: poll OTA unavailable for this firmware variant`.
- A node on an older build needs one `ota update` on its current channel before it knows
  `ota branch poll`.
- Polling settings are kept in `/mqtt.json` across switches, so they are back in place if the
  node returns to poll later.

## Three ways to run it

Where readings go depends on whether a polling server (analyzer) is configured, and which kind.

| Mode | Set up with | Who decodes the reading | What leaves the node |
|------|-------------|-------------------------|----------------------|
| **Local** | `poll.url` blank, `poll.slot` set | You: the node publishes decoded readings to your broker | Readings on your MQTT slot. No HTTP, no claims, no key upload |
| **Beacon** (JSON) | `poll.url` = a Beacon analyzer | The node, which publishes decoded readings | Claims and readings over MQTT, HTTP policy/owners calls. The polling key never leaves the node |
| **CoreScope** (encrypted) | `poll.url` = a CoreScope instance, `poll.consent yes` | CoreScope, from the overheard encrypted reply | Claims over MQTT, and the polling **private key** registered with CoreScope (renewed every 6 h) |

The node doesn't pick Beacon or CoreScope itself: the analyzer's policy answer does.
`reading_format` `json` or `telemetry` means Beacon/JSON; a policy without the field (or with
`"encrypted"`) means CoreScope/encrypted. A policy with any other `reading_format` value stops
polling until a later answer names a known one. A 404 or a failed fetch changes nothing: the node
keeps the mode it has, so neither ever moves it onto the encrypted path. Until a policy answer has
chosen a mode (each boot), nothing is registered or polled. Local mode makes no HTTP calls
at all.

## Local mode: poll your own repeaters, no analyzer

Use this to poll a few repeaters and read the data yourself on a broker you control.

```
set mqtt2.preset custom
set mqtt2.server mqtt://broker.example.net:1883
set mqtt2.username <user>
set mqtt.iata SEA
set poll.slot 2
poll add <64-hex key | neighbor prefix>
set poll on
```

- `mqtt2.username` (and `mqtt2.password`) only if your broker needs them.
- The MeshCore topic layout needs a real IATA code (`XXX` or none publishes nothing). A slot
  with a custom topic template needs `{type}` in it instead.
- `poll pw <key> blank|hello|set <password>` picks the password per target; the default `auto`
  tries blank, then `hello`.

- `set poll on` with a blank `poll.url` needs `poll.slot`; it creates the device polling key
  on the spot. No consent is needed because that key never leaves the node.
- Without an analyzer the default policy applies: one poll per target per hour at most (twice
  in an hour only as a retry), so a `poll.interval` below 60 has no effect in local mode.
- Readings are published on the slot's telemetry topic: `meshcore/<IATA>/<device>/telemetry`
  for the MeshCore topic layout, or your custom template with `{type}` = `telemetry`. MeshRank
  slots don't carry polling topics.
- Nothing else changes: same targets, intervals, safety rules and status commands as below.
- Clearing `poll.slot` turns polling off. Setting a `poll.url` switches to that analyzer (the
  node then waits for its policy before polling again).
- `get poll` shows `mode local`.

## Readings

One reading per message, published as JSON:

```json
{"v":2,"origin":"My Observer","origin_id":"AB12…","timestamp":"2026-11-22T18:04:11.000000+00:00",
 "plugin":"meshcore.observer_fw/v1.18.0.9",
 "readings":[{"node_id":"c8c8c858…","battery_mv":4220,"source":"poll","reply_hops":0,
   "method":"telemetry","sampled_at":"2026-11-22T18:04:09.000000+00:00","snr":9.2,"rssi":-87,"temperature_c":21.5,
   "lpp":"017401a6016700d7","tag":1763834649,"packet_hash":"9F3C…",
   "poll_key":"7d0e…","access":"guest","key":"own","requested":false}],
 "sig":"5b1e…"}
```

- `node_id` is the target repeater's public key; `origin`/`origin_id` are the observer's name
  and public key.
- `method` is `telemetry` (voltage, and MCU temperature on some boards; `lpp` holds the raw
  Cayenne LPP bytes) or `status` (every `poll.status` hours; `stats` carries the repeater's
  status fields instead of `lpp`).
- A repeater answering a guest sends only base telemetry. Other sensors appear only if the
  repeater's owner gives your device polling key (`get poll.key`) a higher role
  (`setperm <that key> 1`) or shares
  the repeater's read-only password (`ro.password`, firmware with meshcore-dev/MeshCore#4014),
  which you set with `poll pw <key> set <password>`. GPS records are removed unless
  `poll.gps on`.
- `battery_mv` comes from the LPP voltage record, so it is a multiple of 10 mV.
- `snr` and `rssi` are measured on the reply packet. `sig` is the node key's signature over the
  reading's fields, so an analyzer can check the reading came from this node; see
  [POLLING_PROTOCOL.md](POLLING_PROTOCOL.md) §6.3.
- `poll_key` is your device polling public key (`get poll.key`). `access` is the role the target gave it
  at its last answered login this boot (`guest`, `read_only` or `read_write`), and `key` says what
  that login sent: a password you or the analyzer set (`password`), or blank/`hello` (`own`).
  Both are left out until a login is answered, and again after the key or the target's password
  changes. A login is forced at least every 24 h, but only an answered one fills them in. An
  analyzer can use them to tell a repeater's owner which key to grant: `setperm <poll_key> 1`.
  (A claim's per-target `key` is different: it names the password set up now, not the one a past
  login used.)
- Before the first reading it hands to the MQTT client on each connection, the node also
  publishes a retained message on `…/pollkey` that both the node key and the device polling key
  sign, so an analyzer can check that key really is yours. A slot whose custom topic template has
  no `{type}` gets no binding (it would land on the status topic), and its readings still go out.
- `requested` is `true` for a target an analyzer asked you to poll (`poll.requests on`) and
  `false` for your own targets.
- Local and Beacon (`reading_format:"telemetry"`) use this envelope, `v:2`. Beacon's
  `reading_format:"json"` publishes the older `v:1` envelope on `…/battery`, which is
  deprecated.

## What is shared with whom

| Data | Local | Beacon | CoreScope |
|------|-------|--------|-----------|
| Node's own private key | never | never | never |
| Device polling key, private half (polls in Local and Beacon) | never | never | never (made, not used) |
| Uploadable polling key, private half (polls in CoreScope only) | not made | made at `set poll on` if `poll.consent yes`, never uploaded | uploaded with `poll.consent yes`, signed by the node key |
| Node public key and name | your broker | analyzer | analyzer |
| Target public keys, SNR, poll state (claims) | not sent | analyzer, on change and every 30 min | analyzer, same |
| Decoded readings | your broker | analyzer's broker | not sent (CoreScope decodes the packet feed) |
| Guest passwords | stay on the node | stay on the node; with `poll.requests on`, the analyzer may send one for a target it asks you to poll, encrypted to your node key | stay on the node |

Notes:

- The node keeps two polling keys. The **device key** polls in Local and Beacon modes and never
  leaves the node; it is the one `get poll.key` shows and the one to give repeater owners. The
  **uploadable key** exists only for CoreScope: its private half is uploaded so CoreScope can read
  the replies the observer network overhears, and anyone holding it can read those replies and
  log in to targets as that guest. Never grant it more than guest access. `poll.consent no` stops
  further uploads (the key itself stays, and `get poll.upload.key` keeps showing it, for
  diagnosis only). With consent and a `poll.url`, `set poll on` makes both keys before the
  analyzer has chosen a mode; the uploadable one is uploaded only if it chooses CoreScope.
- With an `http://` `poll.url`, the uploaded private key and the shared key travel unencrypted.
  Use `https://` for CoreScope.
- Updating from an older poll build retires the old polling key (it may hold owners' grants and
  may have been uploaded) and makes new ones, so a role granted to the old key does not carry
  over: give owners the new `get poll.key`, and ask them to revoke the old one
  (`setperm <old key> 0`).
- If CoreScope takes no per-observer keys (404 on registration), the node uses a shared key
  CoreScope hands out instead. The registration it sent first, private key included, has already
  left the node by then.
- The encrypted replies themselves travel in the normal packet feed in every mode, like any
  other packet the observer hears.
- Requested targets (`poll.requests on`, Beacon over HTTPS only) are held in RAM only, with
  their passwords. A password an analyzer sends you is readable by your node: treat it as
  shared with volunteer observers. Analyzers must hand out guest passwords only; the node cannot
  tell a password's role before it uses it, and stops the target if the answer is admin.
- In JSON reading mode the claim also reports `accepts_requests`, `request_slots` (free
  seats), `max_slots` (`poll.limit`), `poll_interval` (`poll.interval`, in minutes) and
  `poll_url` (the host of `poll.url`, e.g. `live.meshcore.ca`; left out when the host has a
  character outside `a-z 0-9 . - : [ ]`), `poll_key` (your device polling public key) and, per
  target, `access` once a login has been answered. Whenever it carries `poll_url` it also carries
  `sig`, an Ed25519 signature by the node key (`origin_id`) over
  `corescope-claim/v2|<origin_id lower>|<poll_url>|<timestamp>|<community>|<accepts_requests>|<request_slots>|<max_slots>|<poll_key>|<targets>`
  (booleans as `true`/`false`, slot counts as integers), where `<targets>` is each target as
  `<node_id>:<state>:<misses>:<1 if requested, else 0>:<key>:<access>`, sorted by node_id and
  comma-joined.
  The message is rebuilt from the claim's fields, so re-encoded claims still verify; a valid
  signature proves the node named that analyzer, not that the analyzer accepted the node.
  Signed: `origin_id`, `poll_url`, `timestamp`, `community`, `accepts_requests`, `request_slots`,
  `max_slots`, `poll_key`, and each target's `node_id`, `state`, `misses`, `requested`, `key` and
  `access`. Other fields are advisory.
  `scripts/verify_poll_claim.py` is a reference verifier; the full format and verification rules are in
  [POLLING_CLAIMS_SPEC.md](POLLING_CLAIMS_SPEC.md). The whole wire protocol, and where it differs
  from the openHop plugin, is in [POLLING_PROTOCOL.md](POLLING_PROTOCOL.md).

## Safety rules (all modes)

- Only direct neighbors are polled: the target must be in the neighbor table and heard in
  the last day. Packets are sent direct, behind forwarded traffic; nothing is flooded. A
  target out of reach shows `not_direct` and gets no packet.
- Passwords tried: blank and `hello` (once one has worked, only that one; after two polls with
  no login answer, one per poll, alternating by day), or the one set with `poll pw <key> blank`,
  `hello` or `set`, which is then the only one tried.
- If a target answers the polling key as **admin**, polling of it stops, a password of your own
  is discarded, the node sends `setperm <polling key> 0` and checks the grant is gone. The
  target stays stopped until `poll enable <key>`, across reboots and even after removal (the
  node keeps 16 stops; a removed target whose grant was confirmed gone can be the first one
  forgotten, and `poll add` refuses a target when keeping an unconfirmed stop would leave no room).
- At most twice per hour-long window per target (the analyzer's policy can change the window
  and cap; local mode uses these defaults), one poll at a time, at least 60 s between
  scheduled polls, never during neighbor discovery. `poll now` is outside the cap, but counts
  toward it afterwards.
- No polling until NTP has set the clock this boot.

## Commands

| Command | Purpose | Default |
|---------|---------|---------|
| `set poll on\|off` | Master switch. `on` needs `poll.url`, or `poll.slot` for local mode | off |
| `set poll.url <https://...>\|none` | Analyzer base URL (`http://` also accepted, see above); blank = local mode. Clearing it turns polling off. The CLI checks only the scheme and length (95); a URL with user info, a query or an IPv6 address is refused later by the HTTP client (`get poll.control`) | blank |
| `set poll.slot <n>\|0\|none` | MQTT slot for claims and readings, 1-6 (1-3 on boards without PSRAM, such as the Heltec V3). With an analyzer, 0 = the slot whose broker the policy names. Local mode requires it | 0 |
| `set poll.consent yes\|no` | Allow uploading the polling private key (CoreScope mode only) | no |
| `set poll.interval <30-1440>` | Minutes between polls of one target. The analyzer's window is a floor (60 min by default, also in local mode) | 60 |
| `set poll.status <1\|3\|6\|12\|24>` | Hours between status requests; read back with `get poll.status.hours` | 6 |
| `set poll.requests on\|off` | Accept analyzer-requested targets (Beacon over HTTPS) | off |
| `set poll.limit <1-8>` | Seats for requested targets: they fill what your own targets leave below the limit. Your own targets are never dropped, even above it | 8 |
| `set poll.gps on\|off` | Keep GPS records in published readings. A target with GPS sends its last known position to a read-only login, which may differ from its advertised location; off removes those records, and stops at a record the node cannot decode. The encrypted reply in the packet feed is untouched | off |
| `set poll.community on\|off` | Share polling with other observers of the same analyzer | on |
| `poll add <key \| prefix>` | Add a target (up to 8). A prefix must match one heard neighbor | |
| `poll remove <key \| prefix>`, `poll clear`, `poll list` | Edit or show your own targets (`clear` also drops their passwords; requested targets are not listed) | |
| `poll pw <key \| prefix> auto\|blank\|hello\|set <password>` | Guest password to try (1-15 characters, printable ASCII, no spaces). Replies never show it, but the serial console echoes what you type, and it is saved in the prefs | auto |
| `poll now <key \| prefix>` | One poll now, outside the schedule and the cap. Needs polling on, a key in use, the claim slot, a synced clock, a direct route, no admin stop and 60 s since the last. With an analyzer it may answer `waiting on CoreScope` and send (or refuse, in the log) once the session answers | |
| `poll enable <key \| prefix>` | Clear an admin stop, also of a removed target | |
| `get poll` | Switch, mode (`local`, `encrypted`, `json`, `telemetry`, `unknown`), slot, requests, targets, key, gate, clock | |
| `get poll.status [n]` | A short entry per target in one reply (`...` when it runs out of room), or details of target n (battery, temperature, route, role, next poll). Times read `s`, `m`, `h` or `d`; `next in 0s` means due, though a gate, discovery or missing key may still hold it | |
| `get poll.url`, `.slot`, `.interval`, `.status.hours`, `.consent`, `.requests`, `.limit`, `.gps`, `.community` | Read one setting | |
| `get poll.key` | Device polling public key (the one to give repeater owners) | |
| `get poll.upload.key` | Uploadable polling public key, once one exists (made for CoreScope with consent). Never grant it more than guest | |
| `get poll.control` | Last analyzer session: result per call (owners, policy, registration, shared key: an HTTP status, or a negative code for connect, timeout, size, protocol, link, memory or a voided session), `pending`, `no session`, `timeout` or `held: >1 TLS slots`, and the claim | |

`get mqtt.status` ends with `, poll: <ok>/<targets>` while polling is on.

## Known issues

- `set poll on` doesn't check that `poll.slot` points at a configured, enabled MQTT slot. If it
  doesn't, every reading is refused by the bridge and retried indefinitely, and `get poll` still
  shows `slot <n> (set)`. Check the slot with `get mqtt.status` before turning polling on.
- Switching from local mode to an analyzer URL after the node has been polling for 21 minutes
  skips the startup hold, which normally waits for a claim and an owners answer before the
  first scheduled poll. The node still waits for the analyzer's first policy answer. Changing
  from one analyzer URL to another behaves the same way. Rebooting after the switch restores
  the hold.

## Builds

Polling is built into repeater observers with PSRAM (`WITH_REPEATER_POLL`). Boards without
PSRAM opt in with `REPEATER_POLL_WITHOUT_PSRAM`; `REPEATER_POLL_DISABLE` turns it off. The
Heltec V3 repeater observer opts in. Room servers aren't supported. Debug builds
(`MQTT_DEBUG`) log each step with a `POLL:` prefix.

On a board without PSRAM, an HTTPS analyzer session is not started while more than one TLS
broker slot (`mqtts://` or `wss://`) is in use: beside two, the handshake left the V3 with
2-5 KB of heap and cost packet uploads. `get poll.control` then shows `held: >1 TLS slots`
(also after a 120 s wait for a TLS slot that is still starting), and the node keeps its last
policy (none at first, so it polls nothing). Local mode and an `http://` poll.url aren't
affected. Turn one TLS slot off, or switch it to a plain `mqtt://` broker.
