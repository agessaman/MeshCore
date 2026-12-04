# Observer ↔ Analyzer Binding Spec

**Status:** Draft v0.1 (2026-11-28, L1 updated to `claim/v2` 2026-12-03), for discussion between observer firmware and the analyzer platforms (CoreScope, Beacon/MeshMapper). Changes go through pull requests against this file.
**Scope:** how a polling observer says which analyzer it works for, how anyone can check that the claim came from that observer, and (proposed) how an analyzer can vouch for an observer.
**Not in scope:** polling policy, readings format, owners/standby logic. Those are in [POLLING_PROTOCOL.md](POLLING_PROTOCOL.md).

Keywords MUST, SHOULD and MAY are used as in RFC 2119.

---

## 1. Parties and terms

| Term | Meaning |
|---|---|
| **Observer** | A MeshCore repeater running observer firmware with polling enabled. Identified by its Ed25519 node key; the public half is `origin_id`. |
| **Node key** | The observer's MeshCore identity key. Never leaves the device. Signs: guest-key registrations, MQTT JWTs, and (from this spec) claims. |
| **Analyzer** | The HTTP service at the observer's `poll.url` (CoreScope or a Beacon instance). Serves policy and owners, accepts guest-key registrations. |
| **Analyzer host** | The lowercase `host[:port]` of an `http(s)://` `poll.url`: scheme, path, query and fragment removed. Example: `https://Live.MeshCore.ca/api` → `live.meshcore.ca`. A URL without an http(s) scheme or with an empty host has no analyzer host. |
| **Claim** | A JSON message the observer publishes over MQTT (`.../polling` topic) listing the targets it polls: a snapshot, never withdrawn when the observer changes analyzer or stops, so receivers rely on expiry (§4.3). Sent every 30 min and at once on the changes listed in POLLING_PROTOCOL.md §6.2 (not every signed field triggers one). |
| **Relay** | Anyone who receives and republishes claims (e.g. a Beacon rebroadcaster). Relays MAY re-encode JSON. |

## 2. Trust levels

| Level | What a receiver knows | Mechanism | Status |
|---|---|---|---|
| L0 | Nothing beyond what the payload says | unsigned claim | v2 claims, today |
| **L1** | The holder of `origin_id`'s key states: "at time T I poll targets N for analyzer host H" | node signature on the claim (§4) | **implemented** in firmware (`observer-firmware-poll`) |
| L2 | L1, **and** analyzer H accepted this observer until time E | analyzer-signed attestation carried in the claim (§6) | proposed |

L1 proves the observer named the analyzer. It does **not** prove the analyzer agrees. A malicious observer can name any host. Receivers that need the analyzer's side MUST use L2, or (if the receiver *is* the analyzer) check its own registration records (§5.2).

## 3. Claim fields (extended / JSON-mode claims)

Fields added by this spec, on top of the extended claim schema:

| Field | Type | Rule |
|---|---|---|
| `poll_url` | string | Analyzer host (§1). Present only when `poll.url` is set and its host uses only `a-z 0-9 . - : [ ]`. Lowercase. |
| `sig` | string, 128 lowercase hex | Ed25519 signature by the node key over the message in §4. Present exactly when `poll_url` is present. |
| `poll_key` | string, 64 lowercase hex | The observer's device polling public key (POLLING_PROTOCOL.md §2). Left out when it is not the key in use (an uploadable or shared key is never named). The retained binding on `…/pollkey` (POLLING_PROTOCOL.md §6.4) proves the observer holds it. |
| `nodes[].access` | string | `guest`, `read_only` or `read_write`: the role the target's last answered login granted the polling key. Left out while unknown. |

Fields the signature depends on (already in the schema): `origin_id` (64 hex, firmware emits uppercase), `community` and `accepts_requests` (booleans), `request_slots` and `max_slots` (integers), `nodes[].state` (one of `pending`, `ok`, `no_reply`, `login_failed`, `admin_stop`, `not_direct`), `nodes[].misses` (integer), `nodes[].requested` (`true` or absent), `nodes[].key` (`own`, `password` or `shared`: the password set up for the target now, not the one a past login used), `timestamp` (string, `YYYY-MM-DDTHH:MM:SS.000000+00:00`), `nodes[].node_id` (64 hex, lowercase).

Firmware never sends `poll_url` without `sig`: if signing fails its own check, the claim is not sent and is retried after 60 s.

The plain v2 claim (non-JSON modes) carries neither field and is unchanged.

## 4. Claim signature (L1)

### 4.1 Signed message

ASCII bytes, `|`-separated, no trailing newline:

```
corescope-claim/v2|<origin_id>|<poll_url>|<timestamp>|<community>|<accepts_requests>|<request_slots>|<max_slots>|<poll_key>|<targets>
```

| Part | Value |
|---|---|
| `corescope-claim/v2` | Domain tag. Distinct from `corescope-guest-key/v1` (registration) and from JWTs (which start with a base64url header), so a signature cannot be replayed across protocols. |
| `origin_id` | Lowercase hex of the node public key. |
| `poll_url` | Exactly the claim's `poll_url` string. |
| `timestamp` | Exactly the claim's `timestamp` string. |
| `community` | The claim's `community` boolean, written `true` or `false`. |
| `accepts_requests` | The claim's `accepts_requests` boolean, written `true` or `false`. |
| `request_slots` | The claim's `request_slots`, a decimal integer 0-8 with no sign or leading zeros. |
| `max_slots` | The claim's `max_slots`, a decimal integer 1-8. A signed claim always carries it. |
| `poll_key` | The claim's `poll_key`, lowercase; empty when absent. |
| `targets` | One entry per `nodes[]` element: `<node_id lowercased>:<state>:<misses>:<requested>:<key>:<access>`, where `state` is the claim's state string, `misses` a decimal integer 0-255, `requested` is `1` if the node has `"requested": true`, else `0` (the field is omitted when false), `key` the node's `key` string, and `access` the node's `access` string or empty when absent. Entries sorted ascending (equivalently by `node_id`, which is fixed-width and unique) and joined with `,`. Empty string for an empty claim (message then ends in `|`). |

The message is built from field values, not from JSON bytes, so a relay that re-encodes, reorders keys or reorders `nodes` does not break it.

**Signed:** `origin_id`, `poll_url`, `timestamp`, `community`, `accepts_requests`, `request_slots`, `max_slots`, `poll_key`, and each target's `node_id`, `state`, `misses`, `requested`, `key`, `access`. Beacon acts on all of these: slot counts size requested-target assignments; `admin_stop`/`not_direct` drop the observer from a target; 3+ `misses` ranks it as failing and can replace it as poller; `admin_stop`/`login_failed` on a requested target update the request (admin stop recorded, password marked bad); `requested` separates local from handed-out targets and counts against seats. **Not signed (advisory, a relay can change them):** the other envelope fields (`v`, `origin`, `plugin`, `policy_version`, `poll_interval`) and the other per-target fields (`reply_hops`, `via`, `snr`, `last_attempt`, `last_ok`). Receivers MUST NOT make trust decisions on unsigned fields.

**Older format.** Poll builds before 2026-12-03 signed `corescope-claim/v1`: no `<poll_key>` part, and targets of `<node_id>:<state>:<misses>:<requested>` only. A receiver MAY accept `v1`, but only for a claim with no `poll_key` and no `nodes[].access`, so a relay cannot add unsigned values to an old claim. In a `v1` claim `nodes[].key` is unsigned: treat it as unknown (the reference verifier's `signed_format()` returns 1 for such a claim).

### 4.2 Signing (observer)

1. Build the message from the same `origin_id`, host, `now` and target list used for the JSON.
2. Sign with the node key; verify the signature locally before use.
3. Emit `sig` as the last field of the claim.

### 4.3 Verification (receiver)

1. Require `v == 2`, at most 8 `nodes`, `community`/`accepts_requests` as JSON booleans, `request_slots` an integer 0-8, `max_slots` an integer 1-8 (JSON integers, not booleans, strings or floats), and exact wire shapes: `origin_id` 64 hex, `sig` 128 hex, `poll_url` matching `[a-z0-9.:\[\]-]+`, `timestamp` matching `YYYY-MM-DDTHH:MM:SS.ffffff+00:00`, `nodes` a list of unique `node_id`s, each 64 hex, each with a known `state`, an integer `misses` 0-255, `requested` either absent or a boolean, a known `key`, and `access` either absent or known; `poll_key`, when present, 64 hex. Reject anything else (this keeps `|` and `,` out of the fields, so the message parses one way only).
2. Refuse a message that also carries `readings` or `poll_key_sig`: decide the message type once and use that answer for verification, replay tracking and display. Rebuild the message per §4.1 from the received fields.
3. Verify `sig` with the Ed25519 public key `bytes.fromhex(origin_id)`. Reject on failure.
4. MUST reject claims whose `timestamp` is older than a freshness window (default 3600 s; claims refresh every 1800 s) or more than 300 s in the future. The reference verifier applies this by default.
5. If the receiver serves a specific analyzer, MUST compare `poll_url` to its own host (lowercase) before acting.
6. SHOULD keep the newest accepted `timestamp` per `origin_id` and ignore older or equal ones (replay of a stale but genuine claim). The reference verifier ships `ReplayGuard` for this.

Reference implementation: [`scripts/verify_poll_claim.py`](scripts/verify_poll_claim.py) (Python, `cryptography`), with firmware-signed test vectors (both formats) in [`scripts/tests/test_verify_poll_claim.py`](scripts/tests/test_verify_poll_claim.py). Feed wire bytes to its `load_message` or `verify_message`: `verify_claim` takes an already-parsed object and cannot see duplicate keys. `v` must be the JSON integer `2` (`2.0` is refused).

### 4.4 Known limits of L1

- Self-asserted: proves *who* sent it and *what host they named*, not that the analyzer accepted them.
- Replay: a genuine claim can be replayed until the freshness window closes. It only repeats what the observer asserted then, which may have been false or may since have gone stale.
- Some envelope and per-target fields are unsigned (§4.1).
- Observer clock: `timestamp` is the observer's clock (NTP-synced). A node with a wrong clock fails freshness checks.

## 5. How a receiver should use L1 today

### 5.1 Receiver is a relay or third party
Verify (§4.3). Treat `poll_url` as the observer's *assertion*. Good enough to route or filter claims ("only answer claims naming my host"); not proof of membership.

### 5.2 Receiver is the analyzer named in `poll_url`
Applies only to analyzers that run the encrypted mode: observers register keys only there, and signed claims come only from the JSON modes, so a Beacon/JSON observer normally has a valid L1 claim and no registration. An old encrypted-mode registration says nothing about a later JSON-mode claim.

Such an analyzer already holds a node-signed registration (`POST /api/guest-keys`, message `corescope-guest-key/v1|<observer>|<poll_pub>|<ts>`) for each observer that registered with it. Accept a claim as one of "its" observers when:
1. the claim verifies (§4.3), **and**
2. `poll_url` equals the analyzer's own host, **and**
3. `origin_id` has a live registration in the analyzer's own store (registrations last 24 h, renewed every 6 h).

Caveat: the v1 registration message does not name the analyzer host, so another analyzer could forward a registration it received. §6.1 closes this.

## 6. Analyzer attestation (L2, proposed)

Needs analyzer-side work; firmware cost is small (≈200 B RAM, pass-through field).

### 6.1 Registration v2 (bind registration to the host)

Signed message:
```
corescope-guest-key/v2|<observer lower>|<poll_pub lower>|<analyzer host>|<timestamp>
```
Body adds `"version": 2` and `"host": "<analyzer host>"`. The analyzer MUST reject a v2 registration whose `host` is not its own. Firmware sends v2 first and falls back to v1 on `400`/`404` with a recognizable error (exact signal TBD, §8). Downgrade: once an analyzer has accepted v2, the observer MUST NOT fall back to v1 for that host (pinned per `poll.url`), and the fallback is only allowed over HTTPS.

### 6.2 Attestation

On a successful v2 registration the analyzer replies with:

```json
{"ok": true, "expires_at": "...", "attestation": "<token>"}
```

Token (proposal): compact, field-based, signed by an **analyzer key** (Ed25519):

```
payload  = corescope-attest/v1|<kid>|<analyzer host>|<observer lower>|<poll_pub lower>|<issued_at unix>|<expires_at unix>
token    = base64url(payload) + "." + hex(Ed25519(analyzer_key, payload))
```

- `expires_at` SHOULD be ≤ 24 h after `issued_at` (matches registration lifetime).
- The analyzer publishes its public key(s) at `GET https://<analyzer host>/.well-known/corescope-analyzer.json` (always `https://`, whatever port `poll_url` names; never fetched over plain HTTP):
  `{"host": "<analyzer host>", "keys": [{"kid": "...", "ed25519": "<hex>", "not_after": "..."}]}`.
  Multiple keys allow rotation.
- The payload carries the key id (`kid`) and binds the token to the registration it answers (`poll_pub`). An analyzer can still attest any observer id it likes; the binding only stops a token from being moved between registrations.

### 6.3 Observer behavior
- Store the latest token in RAM; replace on each renewal; drop it when `poll.url` changes.
- Copy it verbatim into extended claims as `"attestation": "<token>"`.
- Include it in the L1 signed message so it cannot be moved to another claim:
  `corescope-claim/v3|<origin_id>|<poll_url>|<timestamp>|<community>|<accepts_requests>|<request_slots>|<max_slots>|<poll_key>|<targets>|<attestation or empty>`.
  (`v2` stays valid for claims without an attestation.)
- The observer does not verify the token.

### 6.4 Receiver verification (L2)
1. Verify L1 (§4.3, `claim/v3` message when `attestation` is present). A receiver that only knows L1 (the current reference verifier) checks such a claim as `claim/v2` and ignores the field, so its verdict says nothing about the attestation: L2 trust needs every step below.
2. Fetch and cache the analyzer key for `poll_url` from its well-known URL **over HTTPS**.
3. Pick the key by `kid`; reject if that key's `not_after` has passed. Verify the token signature; check `host == poll_url`, `observer == origin_id`, `now < expires_at`.
4. Pass ⇒ analyzer `poll_url` vouched for observer `origin_id` until `expires_at`, and this claim came from that observer.

## 7. Compatibility and versioning
- New fields are additive; receivers MUST ignore unknown fields.
- Domain tags carry the version (`corescope-claim/v1`, `/v2`, proposed `/v3`, `corescope-attest/v1`). Any change to message layout bumps the tag.
- Firmware claim buffer: 3648 bytes today (worst case 3590 with L1, `poll_key`, `access` on every target and a fully escaped policy version; the poller lists direct targets only, so `via` is always null). L2 adds ≈ 330 bytes (token and its field); buffer would move to 3968, and `kClaimSigMessageMax` grows by the token length because `claim/v3` signs it.
- Openhop plugin (CoreScope Observer Plus) does not sign claims; receivers MUST NOT require `sig` from `plugin` values other than `meshcore.observer_fw/*` until the plugin adopts this spec.

## 8. Open questions
1. **Host canonicalization.** Default ports (`:443`, `:80`): strip or keep? Firmware keeps whatever `poll.url` contains. IDN/punycode: firmware passes bytes through. Proposal: analyzers publish the exact host string they expect; operators configure that.
2. **Allowed host characters.** Resolved in firmware: a host with any byte outside `[a-z0-9.:[]-]` omits `poll_url` and `sig`. Should `set poll.url` reject such URLs outright?
3. **Freshness window** and future-skew tolerance values.
4. **Registration v2 fallback signal** (which status/body means "v2 unsupported").
5. **Attestation format:** custom token (above) vs. a JWT with `alg: EdDSA`. JWT reuses existing libraries on the analyzer side; custom keeps firmware parsing at zero.
6. ~~**Per-target status signing.**~~ Resolved: `state`, `misses` and `requested` are signed (see question 9).
7. **Where Beacon sits.** If Beacon instances are always the analyzer at `poll.url`, §5.2 may be enough and L2 can wait.
8. **Revocation.** L2 relies on short expiry; is 24 h acceptable, or does the analyzer need a revocation list? A compromised analyzer key allows forged attestations until each token expires and the key's `not_after` is pulled from the well-known document.
9. ~~**Signed envelope.**~~ Resolved 2026-11-28 with MrAlderson: `claim/v1` covers `community`, `accepts_requests`, `request_slots`, `max_slots`, and per target `state`, `misses`, `requested`. Poll-channel builds `71b071f65` and `525e58215` (live for a few hours, before any receiver existed) signed the earlier draft without them; they are replaced by the next poll build, and so are `24f1db67e` (booleans only) and `5e2d815ce` (no per-target fields).

## 9. Implementation status

| Item | Firmware | Analyzer |
|---|---|---|
| `poll_url` in claims | done (`a9eca0509`) | — |
| L1 `sig` | done (`1ce7002aa`, `claim/v2` from `a1a433a60`), on the poll test channel; verified from a bench V4 against a local broker 2026-12-02 | verify per §4.3 / reference script |
| §5.2 registration cross-check | n/a | to do |
| Registration v2 | not started | not started |
| Attestation | not started | not started |
