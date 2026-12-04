# Repeater Polling Protocol

**Status:** describes observer firmware `observer-firmware-poll` (source branch `feat/repeater-poll-v2`) as of 2026-12-04, checked line by line against the source after `cdaf10fa4`. Written from the firmware source, not from the openHop plugin. Section 10 lists where the firmware differs from the plugin it mirrors (CoreScope Observer Plus v0.11.1).

**Standard:** this document is the firmware's draft for the shared polling standard discussed in [CoreScope#2502](https://github.com/Kpa-clawbot/CoreScope/issues/2502). It follows the consensus reached there so far (as of 2026-12-01): a one-way **core** that every poller and analyzer implements, and an optional **coordination extension** (§1.2). The discussion is still open, and one-hop polling is unresolved (§3.7).

**Audience:** analyzer implementers (CoreScope, Beacon, others) and anyone building a compatible poller.

**Related:** [POLLING.md](POLLING.md) (operator guide: modes, commands, safety rules) and [POLLING_CLAIMS_SPEC.md](POLLING_CLAIMS_SPEC.md) (claim signature and analyzer binding, normative for `poll_url` and `sig`).

Keywords MUST, SHOULD and MAY are used as in RFC 2119. Times are UTC. "Analyzer" means any server that consumes readings; in the extension it is the server at the node's `poll.url`.

---

## 1. Overview

An observer (a MeshCore repeater running observer firmware) polls up to 8 nearby repeaters ("targets") for battery, temperature and status. It logs in to each target as a guest under a separate **polling key**, sends one request, decodes the reply, and publishes the reading as signed JSON.

```
                         core: MQTT readings (/telemetry)
 analyzers <-------------------------------------------- observer
 (any number)                                              |  ^
    :   extension only: HTTP (owners, policy,              |  | direct radio:
    :.. key registration), claims (/polling) .............>|  | login, PATH, request, reply
                                                              v
                                                           target repeater
```

In the core, the observer's operator chooses the targets and the observer polls on its own schedule within fixed limits (§3). Readings go one way, from the observer to the broker; nothing travels from an analyzer to the observer, and any number of analyzers can consume the same readings. In the optional extension, one analyzer coordinates (one poller per target, standbys, pause/block switches, requested targets). Analyzers never add radio traffic themselves.

### 1.1 Modes

The mode decides where a reading goes. The node picks it from `poll.url` and the analyzer's policy answer.

| Mode | Selected when | Readings | Polling key | HTTP |
|---|---|---|---|---|
| **Local** (core) | `poll.url` blank, `poll.slot` set | Node publishes `v:2` on `…/telemetry` to the operator's slot | Never leaves the node | None |
| **JSON** (`json`, deprecated) | Policy 200 with `"reading_format":"json"` | Node publishes `v:1` on `…/battery` | Never leaves the node | owners, policy |
| **JSON** (`telemetry`) | Policy 200 with `"reading_format":"telemetry"` | Node publishes `v:2` on `…/telemetry` | Never leaves the node | owners, policy |
| **Encrypted** | Policy 200 without `reading_format`, or with `"reading_format":"encrypted"` | Not published. The analyzer decrypts the target's reply from the packet feed | Uploaded (with `poll.consent yes`) or the analyzer's shared key | owners, policy, guest-keys, shared key |
| *Unknown* | No policy 200 yet this boot, or a policy 200 whose `reading_format` is any other value (including `null`) | Nothing polled, nothing registered | – | owners, policy |

Only a policy 200 changes the mode. A 404 or a failed fetch keeps the mode in force, so a proxy error can never move a node onto the key-upload path; a node with no mode yet keeps asking every 600 s. Leaving a JSON mode for encrypted voids any earlier registration, so the key is registered again before use.

Local mode is the core of the standard. The JSON and encrypted modes are the coordination extension. `reading_format:"json"` (`v:1` on `…/battery`) is kept only for compatibility with the openHop plugin and is deprecated; new analyzers should ask for `telemetry`.

### 1.2 Core and extension

| | Core (required) | Coordination extension (optional) |
|---|---|---|
| Who chooses targets | The observer's operator, from eligible direct neighbors (§3.1) | Also the analyzer: roles, standbys, exclusions, requested targets (§5, §7) |
| Who decides timing | The observer, within the core limits (§3.6) | The analyzer sets the window and cap within those limits (it can allow a 30 min window or 3 polls per window, above the 60 min / 2 defaults) and can pause or block |
| Observer → analyzer | Signed `v:2` readings on `…/telemetry` and the retained polling-key binding on `…/pollkey` (§6.1, §6.3, §6.4) | Also claims on `…/polling` (§6.2); the encrypted mode's packet feed (§6.5) |
| Analyzer → observer | Nothing | HTTP owners, policy, key registration, shared key (§4) |
| Polling key | The device key, which never leaves the observer (§2) | A separate uploadable key, uploaded in encrypted mode with `poll.consent yes` (§4.4) |
| Sections | §2, §3, §6.1, §6.3, §6.4, §8, §9 | §4, §5, §6.2, §6.5, §7 |

- A conforming **poller** implements the core: target selection and limits (§3), and signed `v:2` readings (§6.3). It MAY implement the extension, which only an observer's operator turns on (by setting `poll.url`).
- A conforming **analyzer** consumes readings by the receiver rules in §6.3, including readings from observers it does not coordinate and readings of targets it never asked for. An analyzer that implements only the core needs none of the HTTP routes in §4 and shows every valid reading.
- The encrypted mode (the analyzer decrypts the reply from the packet feed) is part of the extension; [CoreScope#2502](https://github.com/Kpa-clawbot/CoreScope/issues/2502) proposes treating it as legacy.

---

## 2. Identities

| Key | What | Leaves the node? |
|---|---|---|
| **Node key** | The repeater's own Ed25519 identity. Public half = `origin_id`. Signs registrations, claims (JSON mode) and MQTT JWTs. Opens password envelopes (§7.3). | Never |
| **Device polling key** | A separate Ed25519 identity created on the node for the JSON and local modes. Logs in to targets as a guest, or with whatever role a target's owner grants it. Named in readings, extended claims and the binding (§6.3, §6.4). Kept in its own file (`/poll_dkey`). | Never |
| **Uploadable polling key** | A second Ed25519 identity for the encrypted mode, made only with `poll.consent yes`: by `set poll on` with an analyzer URL (before any policy has chosen a mode, after the device key), or when the encrypted mode needs it. Logs in as a guest. Never named in a reading, claim or binding. Kept in the poll state record. | Encrypted mode with `poll.consent yes`: private half uploaded to the analyzer (§4.4). Otherwise never. |
| **Shared key** | One keypair the analyzer hands to every observer (§4.5). Encrypted mode with `poll.consent yes` only, while no registration accepted in the last 24 h exists (unsupported, failed, expired, or not yet registered). | Fetched, never uploaded |

Key in use: JSON and local modes always use the device key. Encrypted mode needs `poll.consent yes` for any key: then the uploadable key while a registration accepted in the last 24 h exists, else the shared key, else none (no polling). Without consent, encrypted mode polls nothing. Leaving a JSON mode clears the registration; a cached shared key can cover the gap until the uploadable key is registered again.

The two own keys are never the same key, so a role an owner grants the advertised device key cannot reach whoever received an uploaded key. Both are made from the ESP32 hardware RNG. The uploadable key is only ever made after the device key's file exists.

Upgrade: a key in the poll state record with no device-key file predates the split. It may hold roles granted by owners and may have been uploaded, so it is retired: removed from the record with the learned passwords, and used for nothing. No new key is made until the retirement is on flash (a failed save is retried; until then nothing is polled), so a device-key file never sits beside a pre-split key. Fresh device and uploadable keys are made as needed; a role granted to the old key does not carry over, and owners who granted one should revoke it (`setperm <old key> 0`). Downgrade: firmware from before the split ignores the device-key file and uses whatever uploadable key the record holds, for every mode, and `get poll.key` there shows it, so do not grant it a role. Poll builds from 2026-12-02 (`a1a433a60`, before the split) also named that key in readings as `poll_key`.

**Known limitation:** the loader tells a pre-split key from an uploadable one only by whether `/poll_dkey` exists. A node downgraded to a pre-split build after the split (so the file exists) that then makes a key there, and is upgraded again, keeps that key as its uploadable key instead of retiring it. Do not downgrade below the split; if one was downgraded, `poll clear` and a fresh key are the remedy.

Learned passwords (blank or `hello`) in the record are the device key's only; ones learned under the uploadable or a shared key stay in RAM.

---

## 3. Radio exchange (observer ↔ target) — core

Every packet the observer sends is zero-hop direct to a direct neighbor; it never floods. The target's replies may come back flooded (it has no return route until one is taught) and are accepted.

### 3.1 Target selection and eligibility
- **Selection:** the observer's operator chooses the targets (`poll add`). Being eligible makes a repeater pollable; it never puts it on the list automatically, so an observer does not poll every repeater it can hear. In the extension, an analyzer may also offer targets, which the operator must opt in to (§7).
- **Eligibility:** the target MUST be in the node's neighbor table and heard within the last 24 h (a zero-hop advert, or a neighbor-discovery answer). Relayed targets are never polled (§3.7).
- Admin-stopped targets (§3.5) get no packet. In the extension, so do targets excluded by the policy (`excluded_nodes` or owners `excluded`) and targets behind a closed gate (§5.3).

### 3.2 Packets

| Step | Payload type | Content |
|---|---|---|
| Login | `ANON_REQ` | `timestamp(4 LE) ‖ password` to the target, from the polling key |
| Route teach | `PATH`, direct | `path_len(1) ‖ path ‖ 0xFF ‖ random(4)`; for a direct neighbor `00 FF` + 4 random bytes |
| Request | `REQ` | 13 bytes: `tag(4 LE) ‖ req_type ‖ 00 00 00 00 ‖ random(4)`; `req_type` `0x03` telemetry or `0x01` status (the first zero is the telemetry permission mask) |
| Admin removal | `TXT_MSG` | `timestamp(4 LE) ‖ flags 0x04 ‖ "setperm <polling pubkey, lowercase hex> 0"`; flags = CLI-data text type `1 << 2`, which every repeater release accepts |
| Reply | `RESPONSE` (or `RESPONSE` inside `PATH`) | Payload `dest_hash(1) ‖ src_hash(1) ‖ MAC(2) ‖ ciphertext` (whole 16-byte AES blocks); dest = polling key's first byte, src = target's. Plaintext `tag(4 LE) ‖ data`, zero-padded to the block, with no length field. A `PATH` wrapper holds `path_len ‖ path ‖ type` (low nibble `RESPONSE`) before the inner response |

- Status is requested at most every `poll.status` hours (1/3/6/12/24, default 6); otherwise telemetry.
- **Status data:** the target's stats struct, little-endian, battery first; at least 2 bytes (battery mV) to count. **Telemetry data:** Cayenne LPP. Channel 1 type 116 = voltage (u16 BE × 10 mV); channel 1 type 103 = temperature (i16 BE tenths of °C, kept only within −60…125 °C).
- A login answer starts with the target's clock, not a tag. It is recognized by shape (`data[0]==0`, `data[2]<=3`, admin iff `data[2]==1`). A reply whose tag is one of the last 16 tags sent to that target is never read as a login.
- Request, login and admin-command timestamps are unique and monotonic above a high-water mark. The mark is saved to flash with the poll state (periodically, on other state changes, and on an orderly reboot); an abrupt reset can lose the most recent advance. No polling until NTP has set the clock this boot.

### 3.3 Per-poll sequence
Listen windows: 10 s for a login; `max(10 s, the radio's response estimate)` for a request. Gaps below start after the listen window ends. Every resend uses a fresh tag. A packet the radio neither sends nor fails within 30 s is dropped and treated as a send failure, which skips its listen window.

1. **Fast path** (a login was answered before and the 24 h admin recheck is not due): teach the route first if it may be lost (last data reply flooded, last result not OK, or route older than 24 h), then 1 s settle; send the request and listen; if unanswered, wait 8 s and send once more. On every 3rd consecutive miss, fall through to a login.
2. **Login path**: when re-checking a target that is already in the ACL, teach the route first. Then passwords in order (§3.4), each followed by its listen window, 8 s between them. Admin answer → §3.5. Guest answer → if the answer flooded, wait 15 s; teach the route if the target was not already known (or the answer flooded), 1 s settle; then send one request.
3. No login answer → no request.

### 3.4 Passwords
- Default (`poll pw <key> auto`): blank, then `hello`. A learned `hello` (or a learned blank under the device or uploadable key) is tried alone. After 2 consecutive polls whose logins went out unanswered, and with nothing learned or forced, one password per poll, alternating by UTC day.
- `poll pw <key> blank` or `hello`: only that one is tried.
- Operator password (`poll pw <key> set <pw>`, 1–15 characters, ASCII `0x21`–`0x7e`): the only password tried for that target. Discarded on an admin answer.
- Requested target (§7.3): the password from its envelope, 1–15 bytes. The observer cannot know a password's role before using it; it checks the answer (§3.5).

### 3.5 Admin answer
If a login under the polling key comes back **admin**: no request is sent, an operator password is discarded, and the target is **admin-stopped** at once, also when the poll is abandoned before the answer is processed: never polled again until `poll enable <key>`, across reboots and target removal. The stop is written to flash before the drill starts; if that write fails, the drill runs anyway and the write is retried every 10 s, so a power loss in that window can lose the stop. The store keeps 16 stops: a removed target whose removal was verified is the first evicted when it is full, an unverified stop is never evicted, and `poll add` is refused when keeping one would leave no room. The node then runs the drill: `setperm <polling key> 0`, wait 10 s, then up to 3 verifying rounds 8 s apart, each a blank login followed by a route teach, then a 20 s listen if the login went out. A non-admin answer ends the drill as removed; with none, the stop stays and the target shows `admin NOT removed`. If the `setperm` cannot be transmitted the drill ends. Extended claims (JSON modes) report the target as `state:"admin_stop"`; plain claims have no state field. A forced login every 24 h catches a grant made after the first contact.

**Known limitation:** a login answer carries the target's clock, not a request tag, so it is guarded against replay only by fingerprints of earlier answers kept in RAM. Someone who once captured a genuine *admin* answer to the polling key (possible only if that key was really granted admin at some point) can replay it after the observer reboots and put that target into admin stop until `poll enable`. Nothing leaks; polling of that target just stops. The fingerprints are deliberately not saved to flash.

### 3.6 Scheduling and limits

**Core limits.** These bound airtime when nothing coordinates observers, so duplicate polls by several observers stay cheap. Every poller MUST keep them for scheduled polls:

| Limit | Value |
|---|---|
| Interval per target | at least 30 min (default 60) |
| Polls in flight | one at a time, at least 60 s between scheduled polls |
| Targets | at most 8 |
| Data requests per poll | one request and at most one resend (§3.3); a login path sends a single request. On a fast path's every 3rd consecutive miss the poll falls through to a login, so that poll can send three |
| Backoff | daily (or the interval, if longer) after 24 h unheard, after 2 consecutive flooded data replies, and on a 0 mV reading |

**Firmware scheduling.**
- Interval per target = `max(poll.interval` (30–1440 min, default 60) `, policy window)`. The policy window is a floor; the local interval can only slow polling. Local mode uses the default policy, so its floor is 3600 s: a `poll.interval` below 60 has no effect without an analyzer that sends a smaller `direct_s`.
- Targets are spread over the interval by a deterministic phase (no random jitter). A target is due once per period at its phase, and only if half a period has passed since its last attempt.
- A quick retry (`min(interval, 20 min)`) only after a miss within 24 h of a success, and only while fewer than 2 misses are in a row.
- Status vs telemetry is decided when a poll starts: status on a target's first poll and whenever `poll.status` hours have passed since the last status request went on air (answered or not). A resend or the login fallback in the same poll repeats the same kind.
- Request cap (extension): at most `max_requests` (policy, 1–3, default 2) polls per target per window.
- `poll now <key>` is an operator's manual poll, outside the schedule: one at a time, at most once per 60 s per target, and only with polling on, a key in use, a synced clock, a direct route, no admin stop and no neighbor discovery under way. It bypasses the startup hold, freshness and the cap, and for configured targets the owners roles (including an owners `excluded` entry); it honors the gate, the policy's `excluded_nodes` and the claim slot. A requested target still needs its owners entry and a usable envelope (§7). With an analyzer the command may wait for the session's answer and then send or refuse (logged). Manual attempts still count toward the scheduled cap afterwards.

### 3.7 Reach beyond direct neighbors (open)

The core polls direct neighbors only, and the firmware implements nothing else. Polling one hop further is under discussion in [CoreScope#2502](https://github.com/Kpa-clawbot/CoreScope/issues/2502) and is not part of this draft. The conditions raised so far:
- It would be an opt-in on the observer, never a default.
- Every packet to the target would be routed through a relay the observer resolved without ambiguity from the target's own adverts; nothing would be flooded.
- A coordinating analyzer would need to know which pollers can do it, for example from a claim field such as `max_hops` (0 for this firmware).

The firmware's neighbor table keeps no paths and only zero-hop neighbors (`MAX_NEIGHBOURS` entries, a build setting: 50 on the poll builds, the Heltec V3 included), so one-hop support would need new route tracking.

---

## 4. HTTP (observer → analyzer) — extension

Everything in §4 is part of the coordination extension. A node in local mode makes no HTTP calls, and an analyzer that implements only the core needs none of these routes.

### 4.1 Transport
- Base URL `poll.url` (`http://` or `https://`, ≤ 95 bytes, an optional path prefix before `/api`). `set poll.url` checks only the scheme and length (and trims trailing `/`). The HTTP client also refuses user info, a query or fragment, an IPv6 literal, a bad port, a host over 89 bytes or a prefix over 89 bytes; the claim keeps only hosts made of `a-z 0-9 . - : [ ]` (§6.2), so a host with `_` works for HTTP but its claims carry no `poll_url` or `sig`. With `http://`, an encrypted-mode registration (private key included) and the shared key travel in clear text; only requested targets (§7.1) insist on `https://`. HTTPS validates against the node's CA bundle; if the bundle is unavailable, no session starts. In a build without `BOARD_HAS_PSRAM`, no HTTPS session starts while more than one TLS broker slot holds a position; while a ready TLS slot is still starting, the session waits for it (up to 120 s).
- A **control session** carries the calls below in order over a keep-alive connection (reconnecting if the server closed it between calls), with a 25 s budget: connect ≤ 5 s, TLS handshake ≤ 12 s, each response ≤ 5 s.
- Request headers: `Host`, `User-Agent: meshcore-observer/0.11.1`, `Accept: application/json`, `Connection: keep-alive`, plus `Content-Type: application/json` and `Content-Length` on POST. No auth headers.
- Responses: body ≤ 6144 bytes, header framing ≤ 8192 bytes (each header line ≤ 255). `Content-Length`, `Transfer-Encoding: chunked` and a body ended by the server closing are accepted. Redirects are not followed. A timeout or an oversized 200 body is a transport failure; a non-200 keeps its status code unless draining its body times out. A 200 whose JSON is unusable counts as a protocol failure for owners, policy and the shared key; for registration it keeps status 200 but is not an acceptance. A well-formed answer can still be refused after a 200 (owners without `nodes`, a shared key whose halves do not match): the status shown stays 200.
- Failures show as negative codes in `get poll.control`: −1 connect (DNS, TCP or TLS), −2 timeout, −3 oversize, −4 protocol, −5 link down or stopped, −6 out of memory, −7 voided (below). Without a CA bundle no HTTPS connection is attempted and each call fails at setup. The bridge gives the 25 s session budget 3 s more before it gives up on the worker, and a session it refused to file is filed again after 30 s.
- At most one session per 600 s, and only when something depends on fresh data: a registration is due, a claim went out since owners last answered, the gate is closed, the startup hold is on, no policy has answered this boot, a target or `poll now` is due, the claim slot is unresolved (JSON mode, `poll.slot` 0), or requested targets are active. A request the bridge cannot start within 120 s (link down, clock not synced, TLS handshake guard busy) ends unstarted; the poller stops waiting for any answer after 180 s. A change to `poll.url`, `poll.consent`, `poll.slot`, the master switch or local mode voids every session filed before it, at the moment the setting is committed: such a session is not started, sends nothing more (checked again after the connect and TLS handshake, before the header and the body, and between partial writes), and its answer is discarded, so a key is never uploaded, fetched or installed on settings the operator has since changed. Bytes already handed to the network stack before the change cannot be called back.

### 4.2 Calls, in session order

| # | Call | When |
|---|---|---|
| 1 | `GET {base}/api/guest-polling/owners?observer=<hex lower>&plugin_version=0.11.1&client=meshcore.observer_fw&client_version=<firmware>` | `poll.community on` |
| 2 | `GET {base}/api/guest-polling/policy?plugin_version=0.11.1&observer=<hex lower>&client=meshcore.observer_fw&client_version=<firmware>` | Unless the owners reply carried a `policy` object |
| 3 | `POST {base}/api/guest-keys` | Encrypted mode, `poll.consent yes`, registration due |
| 4 | `GET {base}/api/shared-guest/key` | Encrypted mode, uploadable key not usable and no shared key under 24 h old; or the registration answered 404 |

`client_version` is the firmware release, sanitized and at most 23 bytes; omitted if empty. The policy GET is skipped only when the owners reply had a valid `nodes` object **and** a `policy` object. Calls 3 and 4 are planned before the session starts, from the state then (so a planned shared-key GET is made even if this session's registration succeeds), and made only if the mode (this session's policy answer, else the mode already known) is encrypted, so a switch from JSON to encrypted triggers them in the next session. The only decision made inside the session is a registration 404, which adds the shared-key GET; a first registration that fails other than by 404 defers it to a later session.

### 4.3 Owners and policy

**Owners reply:** `{"nodes": {<node_id hex>: {entry}, …}, "policy": {…}?}`. A 200 without a `nodes` object counts as no answer. Entry fields read:

| Field | Meaning |
|---|---|
| `role` | `polling`, `independent`, `standby`, `excluded`, `paused`, `disabled`, or absent (`null` counts as absent; an unknown string falls back to `mine`) |
| `mine` | truthy value; with no role, `mine` → poller, else standby |
| `excluded` | truthy → skip |
| `standby_rank` | integer, clamped to 1–255 (default 1) |
| `owner_hops` | parsed (0–255) but not used: the firmware is direct-only |
| `latest_ts` | ISO time of the newest reading for that target |
| `requested` | literal `true`: an analyzer-requested target (§7.3) |
| `pw` | password envelope for a requested target (§7.3) |

Role mapping: community off or no entry → poller. `excluded`/`paused`/`disabled` → skip. `polling`/`independent` → poller. Otherwise `mine` decides poller vs standby.

**Policy fields** (the policy reply, or `policy` inside owners):

| Field | Default | Clamp / rule |
|---|---|---|
| `direct_s` | 3600 | 1800–86400 |
| `one_hop_s` | 7200 | 3600–86400 (unused: firmware is direct-only) |
| `grace_s` | 1800 | 600–7200 |
| `max_requests` | 2 | 1–3 |
| `version` | `""` | ≤ 15 bytes (a number is turned into text), echoed as the claim's `policy_version` |
| `paused`, `paused_until` | false | Literal `true` pauses; ISO end time lifts it by itself |
| `observer_blocked` | false | Literal `true` blocks |
| `min_plugin_version` | `""` | Compared with `0.11.1` (x.y.z) |
| `version_ok` | – | If present, overrides the comparison (anything but literal `false` = ok) |
| `excluded_nodes` | [] | Up to 16 kept, the node's own targets first |
| `node_windows` | {} | Up to 8 kept; a value ≤ 0 is dropped, the rest clamped like `direct_s` |
| `reading_format` | absent = encrypted | `"json"` / `"telemetry"` select a JSON mode, `"encrypted"` the encrypted mode; any other value stops polling (§1.1) |
| `mqtt_hosts` | [] | Up to 4 broker hostnames, each 1–63 bytes of letters, digits, `.` and `-`; picks the claim/reading slot when `poll.slot` is 0 (§6.1), matched ignoring case, a trailing dot and the broker's port |

Numeric policy fields also take an integer string, truncate a fraction, and read `true`/`false` as 1/0, before clamping.

Only a 200 replaces the policy in use. A 404 keeps whatever policy, gate and reading mode were in use (the default policy if none was ever fetched, and no mode, so no polling, if none was chosen) and stops the copy counting as stale; a failure keeps the last copy and its switches. If a policy was fetched once, the latest attempt failed (not 200 or 404), and the copy is over 6 h old, all windows double. If `excluded_nodes` overflowed, a target that was not among the configured targets when the policy was read is treated as excluded. If `node_windows` overflowed, such a target keeps its window if one was kept, else gets the maximum (86400 s, doubled when stale).

### 4.4 Registration (encrypted mode)

`POST /api/guest-keys`, body:

```json
{"observer_id":"<node pubkey hex lower>","public_key":"<uploadable polling pubkey hex>",
 "private_key":"<uploadable polling private key hex, 64-byte expanded>","timestamp":<unix>,
 "signature":"<Ed25519 by the node key>"}
```

Signed message: `corescope-guest-key/v1|<observer_id lower>|<public_key lower>|<timestamp>`. The node verifies its own signature before sending and refuses to upload a key equal to the node key. Only the uploadable key is ever registered; the device key never is (§2).

Reply: HTTP 200 with literal `"ok": true` = accepted (the key is usable for 24 h from then). Re-registered every 6 h after the last attempt while an acceptance or an "unsupported" (404) is on record; after a 404 the shared key is fetched in the same session. With neither on record, a failure is retried after 5 min. All attempts also wait for the 600 s session cadence.

### 4.5 Shared key

`GET /api/shared-guest/key` → `{"public_key":"<hex32>","private_key":"<hex 32 seed or 64 expanded>",…}`. Rejected if the halves do not match, or if the public key's first byte is `00`, `FF`, or equal to the observer's own first byte (hash-byte collisions). Cached 24 h; past that it stays in use only until a renewal fails (a fetch made after a registration 404 counts as a renewal). The response body is wiped from memory after parsing.

---

## 5. Coordination — extension

### 5.1 Startup hold
After boot (community on, URL set), scheduled polls wait until a claim has been published **and** owners has answered strictly after it, or 1260 s have passed. The 1260 s count from the first control tick with polling on, the clock synced and a key ready, not from power-on, and a later `poll.url` change does not restart them.

### 5.2 Freshness and standby
The owners `latest_ts` stands in for the plugin's per-target battery lookup. Owners answered within 900 s counts as "reachable".

- **Poller:** skip while `latest_ts + window` is in the future. Analyzer unreachable → poll anyway (fail open).
- **Standby (rank r):** wait `window + grace_s × r` counted from `max(latest_ts, hold_from)` when a reading exists, or from `max(standby_since, hold_from)` when none does. `hold_from` is the later of poller start and the last moment a gate was closed. Analyzer unreachable → hold, recheck in 600 s.
- Owners not answered for more than 1800 s → roles are forgotten, along with the standby and freshness waits they set, and the node polls everything itself.
- Community off: no owners calls; the node is always the poller, but freshness, cap, gate and exclusions still apply (freshness fails open once the last owners answer is over 900 s old).

### 5.3 Gate
Blocked outranks version, which outranks pause. A closed gate stops every new poll, including `poll now`; a configured target's exchange already on air finishes, and control sessions, claims and held readings continue. The gate (blocked, version, pause end) is saved to flash and applied after a reboot until a policy 200 changes it; a 404 or failure never clears it. Changing `poll.url` clears it. Local mode has no gate.

**Known limitation:** the new `poll.url` and the cleared gate are written to flash separately. A power loss between the two brings the old analyzer's saved gate back under the new URL, until the new analyzer's first policy 200.

---

## 6. MQTT (observer → analyzer)

### 6.1 Slot and topics
- Claims and readings go out on **one** existing MQTT slot: `poll.slot` if set; otherwise the slot whose broker host matches the policy's `mqtt_hosts`; otherwise none. With an analyzer and no slot, nothing is claimed and nothing is polled ("nothing is polled that cannot be claimed"). The node never adds a broker.
- QoS 1, retain false (the polling-key binding is retained, §6.4), over the slot's existing session (no separate connection). "Published" means the bridge queued it on the slot; the firmware does not wait for the PUBACK.
- With several matching slots, the lowest-numbered enabled slot is used, even if its topic layout (MeshRank) carries no polling topics.
- Topics, MeshCore layout: `meshcore/<IATA>/<NODE PUBKEY HEX UPPER>/<leaf>`, leaf `telemetry` (`v:2` readings) and `pollkey` (the retained polling-key binding), the core topics; `polling` (claims, extension); `battery` (`v:1` readings, deprecated). A custom slot template uses `{type}` = the leaf. MeshRank slots carry none of these.

### 6.2 Claims (extension)
Sent every 30 min and on a change, but never sooner than 60 s after the previous attempt, successful or not (urgent changes included), measured on the node's monotonic clock as well, so a clock step or a `poll.url` change cannot speed it up, and only while the slot can take it. With no reading mode, a claim can only retract a list. Not sent in local mode, nor while polling is off. A `poll.url` change starts claim history afresh: nothing is sent to withdraw the list from the old analyzer, so receivers must let claims expire (§4.3 of [POLLING_CLAIMS_SPEC.md](POLLING_CLAIMS_SPEC.md)).

A claim is a snapshot of the configured and held requested targets that the policy does not exclude (owners roles do not filter it; admin-stopped and unreachable targets stay listed, with their state, in extended claims). "A change" means one of these, compared with the last claim sent: a target or its route added or removed, `community`, a target entering or leaving `login_failed` or `admin_stop`, a key kind, the requested flag, the opt-in, `max_slots`, the interval or the host. Other fields (`access`, `poll_key`, free seats, ordinary state and miss changes, SNR, times, policy version) wait for the next 30-minute claim.

- Encrypted mode: claims list targets only while a polling key is in use. A list already published this boot is taken back by one empty claim when the key is lost.
- Community off: one last claim with `"community":false` if a community-on claim was published before (also when its list is empty), or a retraction is owed, then none.
- Targets that stop being claimable do not by themselves produce an empty claim; the list just shrinks at the next claim, and an empty list with nothing to retract and no request seats is not sent.
- In a JSON mode with `poll.requests on`, a claim goes out even with no targets, to advertise free seats, and may list configured targets before the device key is in use (then without `poll_key`).

**Plain claim (encrypted mode)**, Python `json.dumps` separators (`", "`, `": "`):

```json
{"v": 2, "origin": "<node name>", "origin_id": "<NODE PUBKEY HEX UPPER>",
 "timestamp": "2026-11-28T14:26:40.000000+00:00", "plugin": "meshcore.observer_fw/<firmware>",
 "policy_version": "<policy version>", "community": true,
 "nodes": [{"node_id": "<hex lower>", "reply_hops": 0, "via": null, "key": "shared", "snr": 6.5}]}
```

**Extended claim (JSON modes)** adds envelope fields `accepts_requests`, `request_slots` (free seats), `max_slots` (`poll.limit`), `poll_interval` (minutes), `poll_url`, `poll_key` (the device polling public key, lowercase hex; left out when the device key is not the key in use), and per node `key` (`own`/`password`), `requested` (when true), `access` (§6.3; left out while unknown), `state` (`pending`/`ok`/`no_reply`/`login_failed`/`admin_stop`/`not_direct`), `misses`, `last_attempt`, `last_ok`; and ends with `sig` whenever `poll_url` is present. If the claim cannot be signed it is not sent (retried after 60 s). Field rules, the signed message and verification are in [POLLING_CLAIMS_SPEC.md](POLLING_CLAIMS_SPEC.md). The per-node `key` is the password set up for the target now (`password` for an operator or envelope password, else `own`); a reading's `key` (§6.3) is what its login sent.

### 6.3 Readings (local and JSON modes) — core
One reading per message, compact JSON separators. The `v:2` envelope on `…/telemetry` is the core format; `v:1` on `…/battery` is deprecated.

```json
{"v":2,"origin":"<node name>","origin_id":"<NODE PUBKEY HEX UPPER>",
 "timestamp":"<ISO>","plugin":"meshcore.observer_fw/<firmware>",
 "readings":[{"node_id":"<hex lower>","battery_mv":4220,"source":"poll","reply_hops":0,
   "method":"telemetry","sampled_at":"<ISO>","snr":9.2,"rssi":-87,"temperature_c":21.5,
   "lpp":"<raw Cayenne LPP hex>","tag":1763834649,"packet_hash":"<16 hex upper>",
   "poll_key":"<64 hex lower>","access":"read_only","key":"password","requested":false}],
 "sig":"<128 hex>"}
```

| Field | `v:1` (`/battery`) | `v:2` (`/telemetry`) |
|---|---|---|
| Published for | Status replies, and telemetry replies with a voltage | Any decodable data reply |
| `battery_mv` | Always (0 if none) | Only if the reply had a voltage. From LPP (u16 × 10 mV), so a multiple of 10 |
| `lpp` | – | Telemetry replies (raw LPP bytes, ≤ 160). With `poll.gps off` (the default) GPS records (type 136) are removed before signing, and the bytes end at the first record the node cannot walk. `set poll.gps off` takes effect before it answers: held readings are dropped, and so is a reading handed to the bridge that the MQTT task has not yet taken (one it already took is sent; the log says so). A poll in progress when it is set is redacted when it finishes |
| `stats` | Status replies | Status replies |
| `reply_hops` | Hops the reply traveled. This firmware polls direct neighbors and always writes 0. Optional in the standard: a poller that cannot see the hop count (a companion-based client, whose firmware strips the RF header) leaves it out, and a receiver MUST read its absence as unknown, not 0 | same |
| `snr` | SNR of the received reply packet, clamped ±30 dB, one decimal (Python rounding, ties to even) | same |
| `rssi` | RSSI of the received reply packet, integer dBm, read when the radio hands over the packet (the same value the packet feed carries) | same |
| `temperature_c` | Channel-1 MCU temperature if present | same |
| `tag`, `packet_hash` | The request tag; first 8 bytes of SHA-256(payload type ‖ payload) of the reply packet (MeshCore's packet hash), to cross-check against the packet feed | same |
| `poll_key` | Public half of the device polling key that polled the target (§2; never an uploadable or shared key). An owner can grant it a role with `setperm <poll_key> 1`. The retained binding (§6.4) proves the observer holds it | same |
| `access` | Role the target's last answered login granted the polling key this boot: `guest`, `read_only` or `read_write` (byte 3 of the login answer). Left out until a login is answered, and again after the polling key or the target's password changes or an answer carries no known role. A login is forced at least every 24 h, but `access` returns only once one is answered. Repeaters before v1.9.0 always report `guest` | same |
| `key` | With `access`: what that login presented (recorded when the login was sent, so a password changed while it was on air does not relabel it). `password` when the operator or the analyzer set a password for the target (read-only access then most likely comes from the target's `ro.password`), `own` when the polling key logged in with a blank or `hello` password (read-only access then comes from a `setperm` grant) | same |
| `requested` | `true` when the target came from an analyzer request (§7), `false` when the observer's operator chose it. Always present; last field of the reading | same |

`stats` carries the status fields that fit in the decrypted reply: `uptime_secs`, `noise_floor`, `last_rssi`, `last_snr`, `tx_queue`, `packets_recv`, `packets_sent`, `recv_flood`, `recv_direct`, `sent_flood`, `sent_direct`, `tx_air_secs`, `rx_air_secs`, `flood_dups`, `direct_dups`, `recv_errors`, `err_events`. The reply carries no length, so a short status struct from an older repeater reads its padding as zeros for fields whose offsets fall inside the last block.

**Signature.** Every reading ends with `sig`, an Ed25519 signature by the node key (`origin_id`) over a message built from the reading's fields, so a re-encoded reading still verifies:

```
corescope-reading/v2|<v>|<origin_id lower>|<timestamp>|<node_id lower>|<method>|<sampled_at>|<battery_mv>|
  <temperature_c × 10>|<snr × 10>|<rssi>|<reply_hops>|<tag>|<packet_hash lower>|<lpp lower>|<stats>|<requested>|
  <poll_key lower>|<access>|<key>
```

One line. Each part is the empty string when the field is absent (`v:1` always carries `battery_mv`); `<requested>` is `1` for `true` and `0` for `false`. Numbers are decimal integers: `temperature_c` and `snr` are multiplied by 10 and rounded, so `16.5` → `165`. `<stats>` is the status stats as `name=value`, sorted by name and comma-joined, with `last_snr` multiplied by 100 (`1.25` → `125`); empty for telemetry. Signed: every reading field except `origin`, `plugin` and `source`. A reading that fails its own signature check is not published; it is retried once after 60 s and then dropped.

**Older format.** Poll builds from 2026-12-01 to 2026-12-02 signed `corescope-reading/v1`: the same parts up to `<stats>`, then `<requested>` as `1` or empty, and nothing after it; builds before 2026-12-01 lack `<requested>` too and verify under neither. A receiver MAY accept `v1`, but only for a reading that carries none of `poll_key`, `access`, `key` or `"requested":false`, and SHOULD show such a reading's provenance as unknown.

**Receiver rules.** An analyzer that accepts readings MUST:
1. Parse strictly: reject duplicate keys and `NaN`/`Infinity`, and reject `temperature_c` or `snr` written finer than one decimal, or `last_snr` finer than two, judged on the number as written (the signature covers the scaled integer, so a finer value could be moved within one rounding step by a relay). `v` MUST be the integer 1 or 2 and `readings` hold exactly one reading; `origin_id` and `node_id` 64 hex, `packet_hash` 16 hex, `sig` 128 hex; `battery_mv`, `rssi`, `tag` and every stat integers, and only the stat names above. `requested`, when present, MUST be a boolean; `reply_hops`, when present, MUST be a non-negative integer; `poll_key`, when present, MUST be 64 hex; `access` and `key` MUST appear together, with known values.
2. Verify `sig` against `origin_id`. This needs no broker ACL or observer allowlist.
3. Judge freshness on `sampled_at`, not `timestamp` (a held reading can be published late).
4. Drop a reading whose `sampled_at` is not newer than the last accepted one for the same observer (`origin_id`) and target (`node_id`).

[`scripts/verify_poll_claim.py`](scripts/verify_poll_claim.py) implements these rules for readings as well as claims (use its `load_message` or `verify_message` on the wire bytes for the strict parse, and `ReplayGuard` for rule 4 and for bindings; its command line checks one message and keeps no replay state), with firmware-signed test vectors. By default it also refuses a reading whose `sampled_at` is over 3600 s old or more than 300 s in the future.

What the signature proves: that the observer holding `origin_id`'s key published these values. It does not prove the target measured them. The observer accepts a reply that authenticates under its polling key, so anyone holding that private key could feed it a reply; in local and JSON modes that key never leaves the node, and in encrypted mode the node publishes no readings at all.

`timestamp` is when the message was built; `sampled_at` is when the reply arrived. Unpublished readings are held (newest per target, at most 8) and retried every 60 s while the slot is down or, for a slot picked by `mqtt_hosts`, its broker changed. Held readings are dropped when their target is removed, when `poll.url` or the mode changes, or when polling is turned off. A reading already handed to the bridge's mailbox is past that point and may still go out on the next MQTT loop; only `poll.gps off` reaches into the mailbox. A poll on air when `poll.url` changes, polling is turned off, or the mode becomes unknown is abandoned (an admin-removal drill still finishes), and a reply to a poll started under other settings or another mode is never published. Each request tag is accepted once.

### 6.4 Polling-key binding — core
Before its first reading on each MQTT session of a slot (so after every reconnect: a binding left in a dropped client's outbox may never have arrived), and again when the slot or the device key changes, the node publishes a **retained** message on `…/pollkey`. A reading is handed to the MQTT client only on the session its binding was handed over on; after a reconnect it waits for the binding to go first, so on any one session the client queues the binding before the readings that name its key ("handed over" means queued, §6.1). A claim can name `poll_key` before any binding exists, since bindings go out only ahead of readings:

```json
{"v":1,"origin":"<node name>","origin_id":"<NODE PUBKEY HEX UPPER>","timestamp":"<ISO>",
 "plugin":"meshcore.observer_fw/<firmware>","poll_key":"<64 hex lower>",
 "poll_key_sig":"<128 hex>","sig":"<128 hex>"}
```

Both keys sign the same message, `sig` with the node key and `poll_key_sig` with the polling key:

```
corescope-poll-key/v1|<origin_id lower>|<poll_key lower>|<timestamp>
```

A reading's signed `poll_key` only shows which key the observer *says* it polls with; the binding's `poll_key_sig` shows the observer holds that key, so an observer cannot pass off another's key as its own. A receiver MUST verify both signatures and SHOULD keep the newest binding per `origin_id`. Because it is retained, a binding may be old; only one dated more than 300 s in the future is refused. Only the device key is ever bound; a node in encrypted mode publishes none. A failed publish is retried after 60 s, ahead of the held readings. A slot whose custom topic template has no `{type}` would put the binding on its status topic, so there it is not published at all. The binding is not withdrawn when polling stops.

**Known limitation:** a reading is held to the MQTT session its binding went out on, but the check happens when the reading is handed to the MQTT client. If the slot's broker is changed live and the client is reused, a QoS 1 reading still in the client's outbox can reach the new broker before that broker's binding (sent right after). A receiver that sees a reading whose `poll_key` it has no binding for yet SHOULD hold it briefly or show its key as unverified, not drop it.

### 6.5 Packet feed (extension: encrypted mode)
The target's encrypted reply is handed to the bridge like any received packet, so it travels in the node's normal packet uploads when those are enabled for the slot (subject to the node's RX/packet-upload settings and filters). In encrypted mode this is the only way the reading reaches the analyzer.

---

## 7. Requested targets (extension: JSON modes, opt-in)

### 7.1 Conditions
A node accepts analyzer-chosen targets only when **all** hold: `poll.requests on`, `poll.url` is `https://`, a JSON mode is active, community on, polling on. Requested targets and their passwords are held in RAM only.

### 7.2 Lifecycle
- An owners entry for a key the operator did not configure, with `"requested": true`, offers a target. Configured targets always keep their seats; requested ones fill the rest of `poll.limit` (1–8), best role first (poller, then standby by rank, then parked). Only offers that fit are kept, so a held target that falls outside them loses its seat while still offered. A held seat is not permission to poll: a parked (excluded, paused or disabled) target can hold one and is not polled.
- A requested target is polled only while its owners entry still says `requested: true` and its role is not excluded, paused or disabled. It is dropped when its entry goes away, when owners has not answered for more than 1800 s, when the URL changes, or when any §7.1 condition stops holding (opt-in, HTTPS, JSON mode, community, polling on). Ties in seat order go by standby rank, then key bytes.
- An entry without `pw` is polled with the normal guest passwords (§3.4).
- The claim reports requested targets with `"requested": true`, the key kind (`password` if it has an envelope password, else `own`) and their state. Their readings carry `"requested":true` (§6.3).

### 7.3 Password envelope
Owners entry field `pw`: `{"epk":"<hex32>","ct":"<hex16>","tag":"<hex32>","ver":<uint32>}` (`ver` optional, default 0).

```
secret    = MeshCore key exchange: epk is an Ed25519 public key, converted to X25519 and combined
            with the node's private key (an all-zero secret is refused)
info      = "beacon-poll-pw/v1|" + hex(observer_pub) + "|" + hex(target_pub) + "|" + hex(epk) + "|" + decimal(ver)
            ; hex is lowercase, no terminating NUL
key       = HMAC-SHA256(secret, info)          ; 32 bytes
check     = HMAC-SHA256(key[16..32], ct) == tag  (full 32-byte compare)
plaintext = AES-128-ECB-decrypt(key[0..16], ct) ; password bytes then zero padding, 1..15 bytes
```

A malformed envelope, a failed tag, or a bad plaintext marks the target unusable until a new envelope arrives. Two consecutive polls with unanswered logins under one envelope latch it as `state:"login_failed"`; that envelope's password is not tried again until an envelope with a different `ver` arrives or the target is dropped. If the analyzer removes the envelope instead, the target is polled with the normal guest passwords (§3.4), but the claim keeps reporting `login_failed` and the same `ver` stays refused if it comes back. An admin answer stops the target for good (§3.5) and drops the password.

---

## 8. Limits summary

| Item | Limit |
|---|---|
| Targets | 8 in all. Configured targets always keep their seats, even above `poll.limit`; requested targets fill what is left below it (1–8) |
| `poll.url` | 95 bytes |
| HTTP response body | 6144 bytes |
| Claim JSON | 3648 bytes |
| Reading JSON | 1800 bytes |
| Polling-key binding JSON | 1184 bytes |
| Policy `excluded_nodes` / `node_windows` / `mqtt_hosts` | 16 / 8 / 4 |
| Control session | 1 per 600 s, 25 s budget |
| Poll gap | ≥ 60 s between scheduled polls |
| Owners stale | more than 1800 s; reachability 900 s |

---

## 9. Persistence

Saved in flash: the device polling key (`/poll_dkey`); the poll state record (`/poll_state`: the uploadable key, the request-tag high-water mark, the saved gate, admin stops, including those of requested targets, and learned passwords of configured targets under the device key); and the poll prefs (switch, URL, slot, consent, interval, status hours, community, requests, limit, gps, targets and operator passwords). Learned passwords and login state start over whenever the key in use changes. Reset on reboot: registration acceptance, policy (except the gate), owners and roles, the shared key, requested targets and their passwords, claim timing, `access` and its `key`, login-answer fingerprints.

---

## 10. Differences from the openHop plugin (CoreScope Observer Plus v0.11.1)

The firmware follows the plugin's guest-key path unless listed here. "Plugin" refers to v0.11.1.

### 10.1 Deliberately left out
| Area | Plugin | Firmware |
|---|---|---|
| Companion / own-key path | Polls through an openHop companion identity with stored real passwords | Not implemented: guest-key path only |
| Reach | Direct or 1 hop (`max_hops`), optional alternative routes | Direct neighbors only, one route |
| Missed replies | Optional `GET /api/packets` search for replies other observers heard | None: a miss is a local miss |
| Freshness lookup | `GET /api/nodes/<id>/battery` before each scheduled poll | Uses owners `latest_ts` (reachable if owners answered within 900 s) |
| Other plugin calls | `/api/nodes?search`, `/api/nodes/<id>/monitors` (UI) | None |
| Batch actions | Test, Check now (stale/all), spacing between repeaters | `poll now <key>` only, one at a time |

### 10.2 Behaves differently
| Area | Plugin | Firmware |
|---|---|---|
| Control cadence | Policy every 600 s, plus a refresh before choosing a poll if older than 60 s; owners every 600 s, invalidated after a claim | One session per 600 s at most, only when something depends on it; owners and policy in one connection, policy skipped when owners embeds it |
| Policy 404 | "No polling policy": defaults apply and polling continues | The policy in use stays (the defaults only if none was ever fetched), and so does the reading mode; a node with no mode polls nothing until a policy 200 chooses one |
| HTTP identity | `observer` and `plugin_version` | Same, plus `client=meshcore.observer_fw&client_version=<firmware>`; `User-Agent: meshcore-observer/0.11.1` |
| Version gate | Compares the plugin's own version | Always presents and compares `0.11.1`, whatever the firmware release |
| MQTT connection | Separate short connection per message, own client id; waits for the PUBACK | The slot's existing session; counts a message as sent once queued |
| Claim timestamp | `YYYY-MM-DDTHH:MM:SSZ` | `YYYY-MM-DDTHH:MM:SS.000000+00:00` (same shape as the bridge's other messages) |
| Claim `plugin` | `openhop.corescope_observer_plus/0.11.1` | `meshcore.observer_fw/<firmware release>` |
| Claim key kind | `shared` / `own` / `password` by path | Encrypted mode: always `shared`. JSON modes: `own` or `password` |
| Empty claims | Never sent | One empty claim retracts a published list when the polling key is lost |
| Passwords under the polling key | Only `""` or `"hello"`; a real password moves the target to the companion path | Also an operator password (`poll pw set`) or an envelope password, sent under the polling key |
| Admin answer | Disables the guest key for that target via a config override | Admin stop: persistent, cleared only by `poll enable`; operator password discarded |
| Admin removal text type | openhop_core `TXT_TYPE_CLI_COMMAND` (numeric value not in the plugin repo) | CLI-data type 1 (flags `0x04`), which older repeaters also accept |
| Targets | Larger lists, chosen in a UI | Up to 8, via CLI; `poll.limit` |
| Persistence | Full policy, registration acceptance, claim metadata and rich per-node state in `state.json` | Only the items in §9 survive a reboot |

### 10.3 Added by the firmware
| Feature | Where |
|---|---|
| Local mode (no analyzer, readings to the operator's broker) | §1.1 |
| Policy-selected JSON reading modes (`reading_format`): guest-key readings decoded on the node and published, `v:1` on `/battery` (the envelope the plugin uses only for its companion path, plus `tag`, `packet_hash`) and a new `v:2` on `/telemetry` (adds `lpp`) | §1.1, §6.3 |
| Slot selection by policy `mqtt_hosts` | §6.1 |
| Requested targets with password envelopes | §7 |
| Extended claim fields (`accepts_requests`, `request_slots`, `max_slots`, `poll_interval`, per-node `state`/`misses`/`last_attempt`/`last_ok`/`requested`) | §6.2 |
| Claim `poll_url` and node-key signature `sig` | [POLLING_CLAIMS_SPEC.md](POLLING_CLAIMS_SPEC.md) |
| Reading `rssi`, `requested`, `poll_key`, `access`, `key` and node-key signature `sig` | §6.3 |
| Retained polling-key binding signed by both keys | §6.4 |
| Claim `poll_key` and per-node `access` | §6.2 |
| Upload consent: the polling private key is registered only with `poll.consent yes`, and never in a JSON mode | §2, §4.4 |
| Two polling keys: a device key that never leaves the node and is the only one named, and a separate uploadable key for encrypted mode | §2 |
| No key exchange until a policy answer chooses encrypted mode | §4.2 |
| Saved gate survives reboots and analyzer outages | §5.3 |
