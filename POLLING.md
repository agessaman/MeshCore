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
set mqtt2.preset custom          # a slot pointed at your own broker
set mqtt2.server mqtt://broker.example.net:1883
set mqtt2.username <user>        # and mqtt2.password, if your broker needs them
set poll.slot 2                  # the slot readings are published on
poll add <64-hex key | neighbor prefix>
poll pw <key> hello              # or blank, or `set <password>`; default `auto` tries blank then hello
set poll on
```

- `set poll on` with a blank `poll.url` needs `poll.slot`; it creates the device polling key
  on the spot. No consent is needed because that key never leaves the node.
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
 "readings":[{"node_id":"c8c8c858…","battery_mv":4226,"source":"poll","reply_hops":0,
   "method":"telemetry","sampled_at":"2026-11-22T18:04:09.000000+00:00","snr":9.2,"rssi":-87,"temperature_c":21.5,
   "lpp":"0174107e…","tag":1763834649,"packet_hash":"9F3C…",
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
- `snr` and `rssi` are measured on the reply packet. `sig` is the node key's signature over the
  reading's fields, so an analyzer can check the reading came from this node; see
  [POLLING_PROTOCOL.md](POLLING_PROTOCOL.md) §6.3.
- `poll_key` is your device polling public key (`get poll.key`). `access` is the role the target gave it
  at its last login this boot (`guest`, `read_only` or `read_write`), and `key` says whether that
  login used a password you or the analyzer set (`password`) or the key alone (`own`). Both are
  left out until a login is answered. An analyzer can use them to tell a repeater's owner which
  key to grant: `setperm <poll_key> 1`.
- Before its first reading on each MQTT connection, the node also publishes a retained message on
  `…/pollkey` that both the node key and the device polling key sign, so an analyzer can check
  that key really is yours.
- `requested` is `true` for a target an analyzer asked you to poll (`poll.requests on`) and
  `false` for your own targets.
- Local and Beacon (`reading_format:"telemetry"`) use this envelope, `v:2`. Beacon's
  `reading_format:"json"` publishes the older `v:1` envelope on `…/battery`, which is
  deprecated.

## What is shared with whom

| Data | Local | Beacon | CoreScope |
|------|-------|--------|-----------|
| Node's own private key | never | never | never |
| Device polling key, private half (made for Local and Beacon) | never | never | not used |
| Uploadable polling key, private half (made for CoreScope only) | not made | not made | uploaded with `poll.consent yes`, signed by the node key |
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
  further uploads. `get poll.upload.key` shows the uploadable key, for diagnosis only.
- Updating from an older poll build retires the old polling key (it may hold owners' grants and
  may have been uploaded) and makes new ones, so a role granted to the old key does not carry
  over: give owners the new `get poll.key`, and ask them to revoke the old one
  (`setperm <old key> 0`).
- If CoreScope takes no per-observer keys (404 on registration), the node uses a shared key
  CoreScope hands out instead, and uploads nothing.
- The encrypted replies themselves travel in the normal packet feed in every mode, like any
  other packet the observer hears.
- Requested targets (`poll.requests on`, Beacon over HTTPS only) are held in RAM only, with
  their passwords. A password an analyzer sends you is readable by your node: treat it as
  shared with volunteer observers, which is why only guest passwords are accepted.
- In JSON reading mode the claim also reports `accepts_requests`, `request_slots` (free
  seats), `max_slots` (`poll.limit`), `poll_interval` (`poll.interval`, in minutes) and
  `poll_url` (the host of `poll.url`, e.g. `live.meshcore.ca`; left out when the host has a
  character outside `a-z 0-9 . - : [ ]`), `poll_key` (your device polling public key) and, per
  target, `access` once a login has been answered. Such a claim always carries
  `sig`, an Ed25519 signature by the node key (`origin_id`) over
  `corescope-claim/v2|<origin_id lower>|<poll_url>|<timestamp>|<community>|<accepts_requests>|<request_slots>|<max_slots>|<poll_key>|<targets>`
  (booleans as `true`/`false`, slot counts as integers), where `<targets>` is each target as
  `<node_id>:<state>:<misses>:<1 if requested, else 0>:<key>:<access>`, sorted by node_id and
  comma-joined.
  The message is rebuilt from the claim's fields, so re-encoded claims still verify; a valid
  signature proves the node named that analyzer, not that the analyzer accepted the node.
  Signed: `origin_id`, `poll_url`, `timestamp`, `community`, `accepts_requests`, `request_slots`,
  `max_slots`, and each target's `node_id`, `state`, `misses` and `requested`. Other fields are advisory.
  `scripts/verify_poll_claim.py` is a reference verifier; the full format and verification rules are in
  [POLLING_CLAIMS_SPEC.md](POLLING_CLAIMS_SPEC.md). The whole wire protocol, and where it differs
  from the openHop plugin, is in [POLLING_PROTOCOL.md](POLLING_PROTOCOL.md).

## Safety rules (all modes)

- Only direct neighbors are polled: the target must be in the neighbor table and heard in
  the last day. Packets are sent direct, behind forwarded traffic; nothing is flooded. A
  target out of reach shows `not_direct` and gets no packet.
- Passwords tried: blank and `hello`, or the one set with `poll pw <key> set`, which is then
  the only one tried.
- If a target answers the polling key as **admin**, polling of it stops, a password of your own
  is discarded, the node sends `setperm <polling key> 0` and checks the grant is gone. The
  target stays stopped until `poll enable <key>`, across reboots and even after removal.
- At most twice per hour-long window per target (the analyzer's policy can change the window
  and cap; local mode uses these defaults), one poll at a time, at least 60 s between
  scheduled polls, never during neighbor discovery.
- No polling until NTP has set the clock this boot.

## Commands

| Command | Purpose | Default |
|---------|---------|---------|
| `set poll on\|off` | Master switch. `on` needs `poll.url`, or `poll.slot` for local mode | off |
| `set poll.url <https://...>\|none` | Analyzer base URL; blank = local mode. Clearing it turns polling off | blank |
| `set poll.slot <1-6>\|0` | MQTT slot for claims and readings. With an analyzer, 0 = the slot whose broker the policy names. Local mode requires it | 0 |
| `set poll.consent yes\|no` | Allow uploading the polling private key (CoreScope mode only) | no |
| `set poll.interval <30-1440>` | Minutes between polls of one target | 60 |
| `set poll.status <1\|3\|6\|12\|24>` | Hours between status requests | 6 |
| `set poll.requests on\|off` | Accept analyzer-requested targets (Beacon over HTTPS) | off |
| `set poll.limit <1-8>` | Most targets polled. Your own targets count first and are never dropped; requested targets fill the rest | 8 |
| `set poll.gps on\|off` | Keep GPS records in published readings. A read-only login gets the target's live GPS fix, which may differ from its advertised location; off removes it, and stops at a record the node cannot decode | off |
| `set poll.community on\|off` | Share polling with other observers of the same analyzer | on |
| `poll add <key \| prefix>` | Add a target (up to 8). A prefix must match one heard neighbor | |
| `poll remove <key>`, `poll clear`, `poll list` | Edit or show targets | |
| `poll pw <key> auto\|blank\|hello\|set <password>` | Guest password to try (1-15 printable characters, never echoed) | auto |
| `poll now <key \| prefix>` | One poll now. Needs the polling key, a synced clock, a direct route, 60 s since the last | |
| `poll enable <key \| prefix>` | Clear an admin stop | |
| `get poll` | Switch, mode (`local`, `encrypted`, `json`, `telemetry`, `unknown`), slot, requests, targets, key, gate, clock | |
| `get poll.status [n]` | One line per target, or details of target n (battery, temperature, route, SNR, next poll) | |
| `get poll.key` | Device polling public key (the one to give repeater owners) | |
| `get poll.upload.key` | Uploadable polling public key (CoreScope with consent only). Never grant it more than guest | |
| `get poll.control` | Last analyzer session: registration, policy, owners, session result, claim | |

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
