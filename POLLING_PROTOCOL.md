# Repeater Polling Protocol

**Status:** describes observer firmware `feat/repeater-poll` / `observer-firmware-poll` as of 2026-11-28 (commit `14f4fc7d2`). Written from the firmware source, not from the openHop plugin. Section 10 lists where the firmware differs from the plugin it mirrors (CoreScope Observer Plus v0.11.1).

**Audience:** analyzer implementers (CoreScope, Beacon) and anyone building a compatible poller.

**Related:** [POLLING.md](POLLING.md) (operator guide: modes, commands, safety rules) and [POLLING_CLAIMS_SPEC.md](POLLING_CLAIMS_SPEC.md) (claim signature and analyzer binding, normative for `poll_url` and `sig`).

Keywords MUST, SHOULD and MAY are used as in RFC 2119. Times are UTC. "Analyzer" means the server at the node's `poll.url`.

---

## 1. Overview

An observer (a MeshCore repeater running observer firmware) polls up to 8 nearby repeaters ("targets") for battery, temperature and status. It logs in to each target as a guest under a separate **polling key**, sends one request, and decodes the reply.

```
            HTTP (owners, policy, key registration)
 analyzer <-------------------------------------------- observer
    ^                                                      |  ^
    |        MQTT: claims (/polling), readings              |  | direct radio:
    +------- (/battery or /telemetry), packet feed ---------+  | login, PATH, request, reply
                                                              v
                                                           target repeater
```

The analyzer coordinates (one poller per target, standbys, pause/block switches) and receives results. It never adds radio traffic itself.

### 1.1 Modes

The mode decides where a reading goes. The node picks it from `poll.url` and the analyzer's policy answer.

| Mode | Selected when | Readings | Polling key | HTTP |
|---|---|---|---|---|
| **Local** | `poll.url` blank, `poll.slot` set | Node publishes `v:2` on `…/telemetry` to the operator's slot | Never leaves the node | None |
| **JSON** (`json`) | Policy 200 with `"reading_format":"json"` | Node publishes `v:1` on `…/battery` | Never leaves the node | owners, policy |
| **JSON** (`telemetry`) | Policy 200 with `"reading_format":"telemetry"` | Node publishes `v:2` on `…/telemetry` | Never leaves the node | owners, policy |
| **Encrypted** | Policy 200 without `reading_format` (or an unknown value), or policy 404 | Not published. The analyzer decrypts the target's reply from the packet feed | Uploaded (with `poll.consent yes`) or the analyzer's shared key | owners, policy, guest-keys, shared key |
| *Unknown* | No policy answer yet this boot | Nothing polled, nothing registered | – | owners, policy |

A failed policy fetch keeps the mode in force. Leaving a JSON mode for encrypted voids any earlier registration, so the key is registered again before use.

---

## 2. Identities

| Key | What | Leaves the node? |
|---|---|---|
| **Node key** | The repeater's own Ed25519 identity. Public half = `origin_id`. Signs registrations, claims (JSON mode) and MQTT JWTs. Opens password envelopes (§7.3). | Never |
| **Own polling key** | A separate Ed25519 identity created on the node for polling only. Logs in to targets as a guest. | Encrypted mode with `poll.consent yes`: private half uploaded to the analyzer (§4.4). Otherwise never. |
| **Shared key** | One keypair the analyzer hands to every observer (§4.5). Encrypted mode only, when registration is unsupported (404) or not consented. | Fetched, never uploaded |

Key in use: JSON and local modes always use the own key. Encrypted mode uses the own key while a registration accepted in the last 24 h exists, else the shared key, else none (no polling).

---

## 3. Radio exchange (observer ↔ target)

Every packet is direct-routed to a direct neighbor. Nothing is ever flooded.

### 3.1 Target eligibility
- The target MUST be in the node's neighbor table and heard within the last 24 h (zero-hop advert). Relayed targets are never polled.
- Excluded by the policy (`excluded_nodes` or owners `excluded`), admin-stopped (§3.5), or gated (§5.4) targets get no packet.

### 3.2 Packets

| Step | Payload type | Content |
|---|---|---|
| Login | `ANON_REQ` | `timestamp(4 LE) ‖ password` to the target, from the polling key |
| Route teach | `PATH`, direct | Return path (empty for a direct neighbor), encrypted to the target |
| Request | `REQ` | `tag(4 LE) ‖ req_type`: `0x03` telemetry, or `0x01` status |
| Admin removal | `TXT_MSG`, CLI subtype `0x01` | `setperm <polling pubkey hex> 0` |
| Reply | `RESPONSE` (or `RESPONSE` inside `PATH`) | `tag(4 LE) ‖ data` |

- Status is requested at most every `poll.status` hours (1/3/6/12/24, default 6); otherwise telemetry.
- A login answer starts with the target's clock, not a tag. It is recognized by shape (`data[0]==0`, `data[2]<=3`, admin iff `data[2]==1`). A reply whose tag is one of the last 16 tags sent to that target is never read as a login.
- Request tags are unique, monotonic sender timestamps; the high-water mark is persisted so they never go backwards across reboots. No polling until NTP has set the clock this boot.

### 3.3 Per-poll sequence
1. **Fast path** (a login was answered before and the 24 h admin recheck is not due): teach the route first if it may be lost (last reply flooded, last result not OK, or route older than 24 h; then 1 s settle), send the request, listen 10 s, resend once after 8 s. On every 3rd consecutive miss, fall through to a login.
2. **Login path**: passwords in order (§3.4), 8 s apart, 10 s listen each. Admin answer → §3.5. Guest answer → if the answer flooded, wait 15 s, teach the route; then send one request.
3. No login answer → no request.

### 3.4 Passwords
- Default (`poll pw auto`): blank, then `hello`. A learned `hello` (or blank under the own key) is tried alone. After 2 consecutive unanswered logins, one password per poll, alternating by UTC day.
- Operator password (`poll pw <key> set <pw>`, 1–15 printable characters): the only password tried for that target. Discarded on an admin answer.
- Requested target (§7.3): the password from its envelope, 1–15 bytes.

### 3.5 Admin answer
If a login under the polling key comes back **admin**: no request is sent, an operator password is discarded, and the node runs the drill: `setperm <polling key> 0`, wait 10 s, then up to 3 verifying blank logins (8 s apart, 20 s listen). The target is then **admin-stopped**: never polled again until `poll enable <key>`, persisted across reboots and target removal. The claim reports it as `state:"admin_stop"`. A forced login every 24 h catches a grant made after the first contact.

### 3.6 Scheduling and limits
- Interval per target = `max(poll.interval` (30–1440 min, default 60) `, policy window)`. The policy window is a floor; the local interval can only slow polling.
- Targets are spread over the interval by a deterministic phase (no random jitter). A target is due once per period at its phase, and only if half a period has passed since its last attempt.
- One poll at a time; at least 60 s between scheduled polls.
- Request cap: at most `max_requests` (policy, 1–3, default 2) polls per target per window.
- Backoff: daily after 24 h unheard, daily after 2 consecutive flooded data replies, daily on a 0 mV reading; a quick retry (`min(interval, 20 min)`) only after a miss within 24 h of a success.
- `poll now <key>` bypasses role, freshness and cap, but honors the gate, policy exclusions, the claim slot, the 60 s gap and the clock.

---

## 4. HTTP (observer → analyzer)

### 4.1 Transport
- Base URL `poll.url` (`http://` or `https://`, ≤ 95 bytes, an optional path prefix before `/api`). HTTPS validates against the node's CA bundle; if the bundle is unavailable, no session starts.
- A **control session** is one connection (keep-alive) carrying the calls below in order, with a 25 s budget: connect ≤ 5 s, TLS handshake ≤ 12 s, each response ≤ 5 s.
- Request headers: `Host`, `User-Agent: meshcore-observer/0.11.1`, `Accept: application/json`, `Connection: keep-alive`, plus `Content-Type: application/json` and `Content-Length` on POST. No auth headers.
- Responses: body ≤ 6144 bytes, header framing ≤ 8192 bytes. `Content-Length` and `Transfer-Encoding: chunked` are accepted. Redirects are not followed. A larger body, a bad JSON object, or a timeout counts as a transport failure.
- At most one session per 600 s, and only when something depends on fresh data: a registration is due, a claim went out since owners last answered, the gate is closed, the startup hold is on, no policy has answered this boot, a target or `poll now` is due, the claim slot is unresolved, or requested targets are held. A request the bridge never answers is abandoned after 180 s.

### 4.2 Calls, in session order

| # | Call | When |
|---|---|---|
| 1 | `GET {base}/api/guest-polling/owners?observer=<hex lower>&plugin_version=0.11.1&client=meshcore.observer_fw&client_version=<firmware>` | `poll.community on` |
| 2 | `GET {base}/api/guest-polling/policy?plugin_version=0.11.1&observer=<hex lower>&client=meshcore.observer_fw&client_version=<firmware>` | Unless the owners reply carried a `policy` object |
| 3 | `POST {base}/api/guest-keys` | Encrypted mode, `poll.consent yes`, registration due |
| 4 | `GET {base}/api/shared-guest/key` | Encrypted mode, own key not usable and no shared key under 24 h old; or the registration answered 404 |

Calls 3 and 4 are never made until a policy answer (this session's, or the mode already known) has chosen encrypted mode.

### 4.3 Owners and policy

**Owners reply:** `{"nodes": {<node_id hex>: {entry}, …}, "policy": {…}?}`. A 200 without a `nodes` object counts as no answer. Entry fields read:

| Field | Meaning |
|---|---|
| `role` | `polling`, `independent`, `standby`, `excluded`, `paused`, `disabled`, or absent |
| `mine` | bool; with no role, `mine` → poller, else standby |
| `excluded` | truthy → skip |
| `standby_rank` | integer ≥ 1 (default 1) |
| `owner_hops` | 0/1 |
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
| `version` | `""` | ≤ 15 chars, echoed as the claim's `policy_version` |
| `paused`, `paused_until` | false | Literal `true` pauses; ISO end time lifts it by itself |
| `observer_blocked` | false | Literal `true` blocks |
| `min_plugin_version` | `""` | Compared with `0.11.1` (x.y.z) |
| `version_ok` | – | If present, overrides the comparison (anything but literal `false` = ok) |
| `excluded_nodes` | [] | Up to 16 kept, the node's own targets first |
| `node_windows` | {} | Up to 8 kept, each clamped like `direct_s` |
| `reading_format` | – | `"json"` or `"telemetry"` selects a JSON mode (§1.1) |
| `mqtt_hosts` | [] | Up to 4 broker hostnames; picks the claim/reading slot when `poll.slot` is 0 (§6.1) |

Only a 200 replaces the policy in use. A 404 means "no policy" (defaults, encrypted mode); a failure keeps the last copy and its switches. If a policy was fetched once, later fetches fail, and the copy is over 6 h old, all windows double. If the excluded list or node windows overflowed, a target not covered by the kept entries is treated as excluded / given the maximum window.

### 4.4 Registration (encrypted mode)

`POST /api/guest-keys`, body:

```json
{"observer_id":"<node pubkey hex lower>","public_key":"<polling pubkey hex>",
 "private_key":"<polling private key hex, 64-byte expanded>","timestamp":<unix>,
 "signature":"<Ed25519 by the node key>"}
```

Signed message: `corescope-guest-key/v1|<observer_id lower>|<public_key lower>|<timestamp>`. The node verifies its own signature before sending and refuses to upload a key equal to the node key.

Reply: `{"ok":true,…}` = accepted (the key is usable for 24 h). Re-registered every 6 h; after a 404 ("unsupported"), retried after 6 h and the shared key is fetched in the same session; after any other failure, retried after 5 min.

### 4.5 Shared key

`GET /api/shared-guest/key` → `{"public_key":"<hex32>","private_key":"<hex 32 seed or 64 expanded>",…}`. Rejected if the halves do not match. Cached 24 h; past that it stays in use only until a renewal fails. The response body is wiped from memory after parsing.

---

## 5. Coordination

### 5.1 Startup hold
After boot (community on, URL set), scheduled polls wait until a claim has been published **and** owners has answered strictly after it, or 1260 s have passed.

### 5.2 Freshness and standby
The owners `latest_ts` stands in for the plugin's per-target battery lookup. Owners answered within 900 s counts as "reachable".

- **Poller:** skip while `latest_ts + window` is in the future. Analyzer unreachable → poll anyway (fail open).
- **Standby (rank r):** wait `window + grace_s × r` after `latest_ts`, or after the later of standby start and the last restart/pause when there is no reading. Analyzer unreachable → hold, recheck in 600 s.
- Owners not answered for 1800 s → roles are forgotten and the node polls everything itself.
- Community off: no owners calls; the node is always the poller, but freshness, cap, gate and exclusions still apply.

### 5.3 Gate
Blocked outranks version, which outranks pause. Any closed gate stops all polling, including `poll now`. The gate (blocked, version, pause end) is saved to flash and applied after a reboot until a policy 200 changes it; a 404 or failure never clears it.

---

## 6. MQTT (observer → analyzer)

### 6.1 Slot and topics
- Claims and readings go out on **one** existing MQTT slot: `poll.slot` if set; otherwise the slot whose broker host matches the policy's `mqtt_hosts`; otherwise none. With an analyzer and no slot, nothing is claimed and nothing is polled ("nothing is polled that cannot be claimed"). The node never adds a broker.
- QoS 1, retain false, over the slot's existing session (no separate connection).
- Topics, MeshCore layout: `meshcore/<IATA>/<NODE PUBKEY HEX UPPER>/<leaf>`, leaf `polling` (claims), `battery` (`v:1` readings), `telemetry` (`v:2` readings). A custom slot template uses `{type}` = the leaf. MeshRank slots carry none of these.

### 6.2 Claims
Sent every 30 min, at once on a change, retried no sooner than 60 s after a failed attempt. Not sent in local mode.

- Encrypted mode: claims list targets only while a polling key is in use. A list already published this boot is taken back by one empty claim when the key is lost.
- Community off: one last claim with `"community":false`, then none.
- In a JSON mode with `poll.requests on`, a claim goes out even with no targets, to advertise free seats.

**Plain claim (encrypted mode)**, Python `json.dumps` separators (`", "`, `": "`):

```json
{"v": 2, "origin": "<node name>", "origin_id": "<NODE PUBKEY HEX UPPER>",
 "timestamp": "2026-11-28T14:26:40.000000+00:00", "plugin": "meshcore.observer_fw/<firmware>",
 "policy_version": "<policy version>", "community": true,
 "nodes": [{"node_id": "<hex lower>", "reply_hops": 0, "via": null, "key": "shared", "snr": 6.5}]}
```

**Extended claim (JSON modes)** adds envelope fields `accepts_requests`, `request_slots` (free seats), `max_slots` (`poll.limit`), `poll_interval` (minutes), `poll_url`, and per node `key` (`own`/`password`), `requested` (when true), `state` (`pending`/`ok`/`no_reply`/`login_failed`/`admin_stop`/`not_direct`), `misses`, `last_attempt`, `last_ok`; and ends with `sig`. Field rules, the signed message and verification are in [POLLING_CLAIMS_SPEC.md](POLLING_CLAIMS_SPEC.md). A change to an urgent state (`login_failed`, `admin_stop`), a key kind, the requested flag, the opt-in, the limit, the interval or the host sends a claim at once.

### 6.3 Readings (local and JSON modes)
One reading per message, compact JSON separators:

```json
{"v":2,"origin":"<node name>","origin_id":"<NODE PUBKEY HEX UPPER>",
 "timestamp":"<ISO>","plugin":"meshcore.observer_fw/<firmware>",
 "readings":[{"node_id":"<hex lower>","battery_mv":4226,"source":"poll","reply_hops":0,
   "method":"telemetry","sampled_at":"<ISO>","snr":9.25,"temperature_c":21.5,
   "lpp":"<raw Cayenne LPP hex>","tag":1763834649,"packet_hash":"<16 hex upper>"}]}
```

| Field | `v:1` (`/battery`) | `v:2` (`/telemetry`) |
|---|---|---|
| Published for | Status replies, and telemetry replies with a voltage | Any decodable data reply |
| `battery_mv` | Always (0 if none) | Only if the reply had a voltage |
| `lpp` | – | Telemetry replies (raw LPP bytes, ≤ 160) |
| `stats` | Status replies | Status replies |
| `snr` | Neighbor SNR, dB to 0.01, clamped ±30 | same |
| `temperature_c` | Channel-1 MCU temperature if present | same |
| `tag`, `packet_hash` | The request tag; 8-byte hash of the reply packet, to cross-check against the packet feed | same |

`stats` carries the status fields present in the reply: `uptime_secs`, `noise_floor`, `last_rssi`, `last_snr`, `tx_queue`, `packets_recv`, `packets_sent`, `recv_flood`, `recv_direct`, `sent_flood`, `sent_direct`, `tx_air_secs`, `rx_air_secs`, `flood_dups`, `direct_dups`, `recv_errors`, `err_events`.

Unpublished readings are held (newest per target, at most 8) and retried every 60 s while the slot is down or its broker changed.

### 6.4 Packet feed
In every mode, the target's encrypted reply (and the node's other traffic) also travels in the node's normal packet uploads. In encrypted mode this is the only way the reading reaches the analyzer.

---

## 7. Requested targets (JSON modes, opt-in)

### 7.1 Conditions
A node accepts analyzer-chosen targets only when **all** hold: `poll.requests on`, `poll.url` is `https://`, a JSON mode is active, community on, polling on. Requested targets and their passwords are held in RAM only.

### 7.2 Lifecycle
- An owners entry for a key the operator did not configure, with `"requested": true`, offers a target. Configured targets always keep their seats; requested ones fill the rest of `poll.limit` (1–8), best role first (poller, then standby by rank, then parked).
- A requested target is polled only while its owners entry still says `requested: true` and its role is not excluded, paused or disabled. It is dropped when its entry goes away, when owners has not answered for 1800 s, when the URL changes, or when the opt-in or HTTPS condition no longer holds.
- The claim reports requested targets with `"requested": true`, the key kind (`password` if it has an envelope password, else `own`) and their state.

### 7.3 Password envelope
Owners entry field `pw`: `{"epk":"<hex32>","ct":"<hex16>","tag":"<hex32>","ver":<uint32>}` (`ver` optional, default 0).

```
secret    = X25519-style MeshCore key exchange (node private key, epk)
info      = "beacon-poll-pw/v1|" + hex(observer_pub) + "|" + hex(target_pub) + "|" + hex(epk) + "|" + decimal(ver)
key       = HMAC-SHA256(secret, info)          ; 32 bytes
check     = HMAC-SHA256(key[16..32], ct) == tag  (full 32-byte compare)
plaintext = AES-128-ECB-decrypt(key[0..16], ct) ; password bytes then zero padding, 1..15 bytes
```

A malformed envelope, a failed tag, or a bad plaintext marks the target unusable until a new envelope arrives. A login that keeps failing under one envelope is reported as `state:"login_failed"` and not retried until `ver` changes. An admin answer stops the target for good (§3.5) and drops the password.

---

## 8. Limits summary

| Item | Limit |
|---|---|
| Targets (configured + requested) | `poll.limit`, 1–8 |
| `poll.url` | 95 bytes |
| HTTP response body | 6144 bytes |
| Claim JSON | 3328 bytes |
| Reading JSON | 1664 bytes |
| Policy `excluded_nodes` / `node_windows` / `mqtt_hosts` | 16 / 8 / 4 |
| Control session | 1 per 600 s, 25 s budget |
| Poll gap | ≥ 60 s between scheduled polls |
| Owners stale | 1800 s; reachability 900 s |

---

## 9. Persistence

Saved in flash: the own polling key, the request-tag high-water mark, the saved gate, admin stops, learned passwords and operator passwords. Reset on reboot: registration acceptance, policy (except the gate), owners and roles, the shared key, requested targets and their passwords, claim timing.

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
| Control cadence | Policy every 600 s plus a refresh before any send if older than 60 s; owners every 600 s, invalidated after a claim | One session per 600 s at most, only when something depends on it; owners and policy in one connection, policy skipped when owners embeds it |
| HTTP identity | `plugin_version` only | Adds `client=meshcore.observer_fw&client_version=<firmware>`; `User-Agent: meshcore-observer/0.11.1` |
| Version gate | Compares the plugin's own version | Always presents and compares `0.11.1`, whatever the firmware release |
| MQTT connection | Separate short connection per message, own client id | The slot's existing session |
| Claim timestamp | `YYYY-MM-DDTHH:MM:SSZ` | `YYYY-MM-DDTHH:MM:SS.000000+00:00` (same shape as the bridge's other messages) |
| Claim `plugin` | `openhop.corescope_observer_plus/0.11.1` | `meshcore.observer_fw/<firmware release>` |
| Claim key kind | `shared` / `own` / `password` by path | Encrypted mode: always `shared`. JSON modes: `own` or `password` |
| Empty claims | Never sent | One empty claim retracts a published list when the polling key is lost |
| Passwords under the polling key | Only `""` or `"hello"`; a real password moves the target to the companion path | Also an operator password (`poll pw set`) or an envelope password, sent under the polling key |
| Admin answer | Disables the guest key for that target via a config override | Admin stop: persistent, cleared only by `poll enable`; operator password discarded |
| Admin removal text type | openhop_core CLI command constant | MeshCore CLI subtype `0x01` |
| Targets | Larger lists, chosen in a UI | Up to 8, via CLI; `poll.limit` |
| Persistence | Full policy, registration acceptance, claim metadata and rich per-node state in `state.json` | Only the items in §9 survive a reboot |

### 10.3 Added by the firmware
| Feature | Where |
|---|---|
| Local mode (no analyzer, readings to the operator's broker) | §1.1 |
| JSON reading modes (`reading_format`), readings `v:1` on `/battery` and `v:2` on `/telemetry` with `lpp`, `tag`, `packet_hash` | §1.1, §6.3 |
| Slot selection by policy `mqtt_hosts` | §6.1 |
| Requested targets with password envelopes | §7 |
| Extended claim fields (`accepts_requests`, `request_slots`, `max_slots`, `poll_interval`, per-node `state`/`misses`/`last_attempt`/`last_ok`/`requested`) | §6.2 |
| Claim `poll_url` and node-key signature `sig` | [POLLING_CLAIMS_SPEC.md](POLLING_CLAIMS_SPEC.md) |
| Upload consent: the polling private key is registered only with `poll.consent yes`, and never in a JSON mode | §2, §4.4 |
| No key exchange until a policy answer chooses encrypted mode | §4.2 |
| Saved gate survives reboots and analyzer outages | §5.3 |
