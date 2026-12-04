#!/usr/bin/env python3
"""Verify the node signature on an observer firmware poll claim, reading or polling-key binding.

A JSON-mode claim carries "poll_url" (the host of the node's poll.url) and
"sig", an Ed25519 signature by the node key (origin_id) over:

    corescope-claim/v2|<origin_id lower>|<poll_url>|<timestamp>|<community>|<accepts_requests>|
        <request_slots>|<max_slots>|<poll_key lower or "">|<targets sorted by node_id, comma-joined>

(one line; booleans written as true/false, slot counts as plain integers 0-8),
where each target is <node_id lower>:<state>:<misses>:<1 if requested else 0>:<key>:<access or "">.

The message is rebuilt from the claim's fields, so a re-encoded claim still
verifies. A valid signature proves the node holding origin_id's key named this
host, time, polling key and target list; it does not prove the server accepted the node.

Signed per target: node_id, state, misses, requested, key, access. Advisory (a relay can
change them): the rest of the envelope (policy_version, poll_interval, ...) and
the rest of each target (reply_hops, via, snr, last_attempt, last_ok).

A reading (a message with "readings", published on .../battery or
.../telemetry) carries "sig" over:

    corescope-reading/v2|<v>|<origin_id lower>|<timestamp>|<node_id lower>|<method>|<sampled_at>|
        <battery_mv>|<temperature_c x10>|<snr x10>|<rssi>|<reply_hops>|<tag>|<packet_hash lower>|
        <lpp lower>|<stats>|<requested>|<poll_key lower>|<access>|<key>

(one line), each part "" when the field is absent, <stats> the status stats as
"name=value" sorted by name, comma-joined, last_snr x100, and <requested> "1" or "0".
Every reading field is signed except origin, plugin and source.

The v1 formats (claims and readings from poll builds before 2026-12-03) end before the
polling key: no poll_key part in a claim, no key or access per target, and a reading's
<requested> is "1" or "". A message is checked as v1 only when it carries none of the
v2 fields, so a relay cannot add unsigned ones to an old message.

The polling-key binding (retained, on .../pollkey) is signed twice over

    corescope-poll-key/v1|<origin_id lower>|<poll_key lower>|<timestamp>

"sig" by the node key and "poll_key_sig" by the polling key, so each key names the other.

Usage: verify_poll_claim.py [--host HOST] [--max-age SECONDS] [message.json | -]
Exit status: 0 valid, 1 invalid, 2 unusable input.
"""

import argparse
import json
import math
import re
from decimal import Decimal
import sys
from datetime import datetime, timezone

from cryptography.exceptions import InvalidSignature
from cryptography.hazmat.primitives.asymmetric.ed25519 import Ed25519PublicKey

PREFIX = "corescope-claim/v2"
PREFIX_V1 = "corescope-claim/v1"
READING_PREFIX = "corescope-reading/v2"
READING_PREFIX_V1 = "corescope-reading/v1"
POLLKEY_PREFIX = "corescope-poll-key/v1"
ACCESS = {"guest", "read_only", "read_write"}
CLAIM_KEYS = {"own", "password", "shared"}
READING_KEYS = {"own", "password"}
HEX16 = re.compile(r"[0-9a-fA-F]{16}")
HEXANY = re.compile(r"(?:[0-9a-fA-F]{2})*")
STAT_NAMES = {"uptime_secs", "noise_floor", "last_rssi", "last_snr", "tx_queue", "packets_recv",
              "packets_sent", "recv_flood", "recv_direct", "sent_flood", "sent_direct", "tx_air_secs",
              "rx_air_secs", "flood_dups", "direct_dups", "recv_errors", "err_events"}
MAX_NODES = 8
MAX_AGE_S = 3600
MAX_SKEW_S = 300
MAX_INPUT_BYTES = 64 * 1024
HEX64 = re.compile(r"[0-9a-fA-F]{64}")
STATES = {"pending", "ok", "no_reply", "login_failed", "admin_stop", "not_direct"}
HEX128 = re.compile(r"[0-9a-fA-F]{128}")
HOST = re.compile(r"[a-z0-9.:\[\]-]+")
TIMESTAMP = re.compile(r"\d{4}-\d{2}-\d{2}T\d{2}:\d{2}:\d{2}\.\d{6}\+00:00")


def claim_message(claim, version=2):
    """The signed bytes; call only on a claim that check_fields() accepted."""
    origin = claim["origin_id"].lower()

    def target(n):
        t = f'{n["node_id"].lower()}:{n["state"]}:{n["misses"]}:{1 if n.get("requested", False) else 0}'
        return t + f':{n["key"]}:{n.get("access", "")}' if version == 2 else t

    nodes = sorted(target(n) for n in claim["nodes"])
    flags = ["true" if claim[k] else "false" for k in ("community", "accepts_requests")]
    slots = [str(claim[k]) for k in ("request_slots", "max_slots")]
    if version == 1:
        return "|".join([PREFIX_V1, origin, claim["poll_url"], claim["timestamp"], *flags, *slots,
                         ",".join(nodes)]).encode()
    return "|".join([PREFIX, origin, claim["poll_url"], claim["timestamp"], *flags, *slots,
                     claim.get("poll_key", "").lower(), ",".join(nodes)]).encode()


def claim_has_v2_fields(claim):
    return "poll_key" in claim or any("access" in n for n in claim["nodes"])


def check_fields(claim):
    """Return None when every signed field has its exact wire shape, else the reason."""
    if not isinstance(claim, dict):
        return "claim is not a JSON object"
    if type(claim.get("v")) is not int or claim["v"] != 2:
        return "v is not 2"
    for field in ("origin_id", "poll_url", "timestamp", "sig"):
        if not isinstance(claim.get(field), str):
            return f"missing {field}"
    for field in ("community", "accepts_requests"):
        if not isinstance(claim.get(field), bool):
            return f"{field} is not true or false"
    for field, low in (("request_slots", 0), ("max_slots", 1)):
        value = claim.get(field)
        if type(value) is not int or not low <= value <= MAX_NODES:
            return f"{field} is not an integer {low}-{MAX_NODES}"
    if not HEX64.fullmatch(claim["origin_id"]):
        return "origin_id is not 64 hex digits"
    if "poll_key" in claim and (not isinstance(claim["poll_key"], str) or not HEX64.fullmatch(claim["poll_key"])):
        return "poll_key is not 64 hex digits"
    if not HEX128.fullmatch(claim["sig"]):
        return "sig is not 128 hex digits"
    if not HOST.fullmatch(claim["poll_url"]):
        return "poll_url is not a lowercase host[:port]"
    if not TIMESTAMP.fullmatch(claim["timestamp"]):
        return "timestamp is not YYYY-MM-DDTHH:MM:SS.ffffff+00:00"
    nodes = claim.get("nodes")
    if not isinstance(nodes, list):
        return "nodes is not a list"
    if len(nodes) > MAX_NODES:
        return f"more than {MAX_NODES} nodes"
    seen = set()
    for n in nodes:
        if not isinstance(n, dict) or not isinstance(n.get("node_id"), str) or not HEX64.fullmatch(n["node_id"]):
            return "a node_id is not 64 hex digits"
        if n["node_id"].lower() in seen:
            return "a node_id is listed twice"
        seen.add(n["node_id"].lower())
        if not isinstance(n.get("state"), str) or n["state"] not in STATES:
            return "a node state is missing or unknown"
        if type(n.get("misses")) is not int or not 0 <= n["misses"] <= 255:
            return "a node misses is not an integer 0-255"
        if not isinstance(n.get("requested", False), bool):
            return "a node requested is not true or false"
        if not isinstance(n.get("key"), str) or n["key"] not in CLAIM_KEYS:
            return "a node key is missing or unknown"
        if "access" in n and (not isinstance(n["access"], str) or n["access"] not in ACCESS):
            return "a node access is unknown"
    return None


def message_kind(msg):
    """'binding', 'reading' or 'claim'; None for a message that carries the marks of more than one.

    Verification, replay tracking and display must all use this one answer, so a signed reading
    with unsigned binding fields bolted on can never be taken for a verified binding.
    """
    if not isinstance(msg, dict):
        return None
    marks = [k for k in ("poll_key_sig", "readings", "nodes") if k in msg]
    if len(marks) > 1:
        return None
    return {"poll_key_sig": "binding", "readings": "reading"}.get(marks[0] if marks else None, "claim")


def verify_claim(claim, host=None, max_age=MAX_AGE_S, now=None, max_skew=MAX_SKEW_S):
    """Return None when the claim verifies, else the reason it does not.

    max_age=None turns the freshness check off (for tests and archives only). A claim that matched
    the v1 format (signed_format(claim) == 1) leaves nodes[].key unsigned: treat it as unknown.
    """
    if message_kind(claim) != "claim":
        return "not a claim"
    reason = check_fields(claim)
    if reason:
        return reason
    if host is not None and claim["poll_url"] != host.lower():
        return f"poll_url {claim['poll_url']!r} is not {host.lower()!r}"
    return _check_versions(claim, claim_message, claim_has_v2_fields(claim), claim["timestamp"], max_age, now,
                           max_skew, "claim")[0]


def signed_format(msg):
    """After a message verified: 2 or 1, the signature format it matched (None for a binding or a failure)."""
    try:
        kind = message_kind(msg)
        if kind != "reading" and kind != "claim":
            return None
        if kind == "reading":
            return _check_versions(msg, reading_message, reading_has_v2_fields(msg), msg["readings"][0]["sampled_at"],
                                   None, None, None, "reading")[1]
        return _check_versions(msg, claim_message, claim_has_v2_fields(msg), msg["timestamp"], None, None, None,
                               "claim")[1]
    except (KeyError, TypeError, ValueError, AttributeError):
        return None


def _check_versions(msg, builder, has_v2, stamp, max_age, now, max_skew, what):
    """(reason, version): v2 first; v1 only for a message without any v2 field."""
    reason = _check_sig_and_age(msg, builder(msg, 2), stamp, max_age, now, max_skew, what)
    if reason != "signature does not match" or has_v2:
        return reason, (2 if reason is None else None)
    reason = _check_sig_and_age(msg, builder(msg, 1), stamp, max_age, now, max_skew, what)
    return reason, (1 if reason is None else None)


def _int(value):
    return type(value) is int


def _number(value):
    return type(value) is int or isinstance(value, float)


def _fixed(value, scale, limit):
    """True when value is finite, within +-limit, and written at exactly 1/scale precision.

    The signature covers value * scale as an integer, so anything finer would let a relay move the
    displayed number inside one rounding step without breaking it. The check is exact: the number as
    written on the wire (load_message keeps it), else the float's shortest decimal form, times scale
    must be a whole number.
    """
    if type(value) is int:
        return abs(value) <= limit
    if not isinstance(value, float) or not math.isfinite(value) or abs(value) > limit:
        return False
    scaled = Decimal(getattr(value, "wire", None) or repr(value)) * scale
    return scaled == scaled.to_integral_value()


def _reject_constant(name):
    raise ValueError(f"non-finite number {name}")


class _WireFloat(float):
    """A JSON number that remembers how it was written, so precision is judged before rounding."""

    def __new__(cls, text):
        value = super().__new__(cls, text)
        value.wire = text
        return value


def _finite_float(text):
    value = _WireFloat(text)
    if not math.isfinite(value):
        raise ValueError(f"number out of range {text}")
    return value


def _no_duplicates(pairs):
    seen = {}
    for k, v in pairs:
        if k in seen:
            raise ValueError(f"duplicate key {k!r}")
        seen[k] = v
    return seen


def load_message(text):
    """Parse a claim or reading strictly: no duplicate keys, no NaN or Infinity.

    Use this (not json.loads) on the wire bytes: a duplicate key could show one value to another
    parser while the signature is checked against the other.
    """
    return json.loads(text, object_pairs_hook=_no_duplicates, parse_constant=_reject_constant,
                      parse_float=_finite_float)


def _parsed(msg):
    """Wire text (str or bytes) goes through load_message; an already parsed dict is used as given."""
    if isinstance(msg, (str, bytes, bytearray)):
        return load_message(msg)
    return msg


def reading_message(msg, version=2):
    """The signed bytes of a reading; call only on one check_reading_fields() accepted."""
    r = msg["readings"][0]

    def opt(key, scale=None):
        if key not in r:
            return ""
        return str(round(r[key] * scale)) if scale else str(r[key])

    stats = ""
    if "stats" in r:
        stats = ",".join(f"{k}={round(v * 100) if k == 'last_snr' else v}" for k, v in sorted(r["stats"].items()))
    parts = [READING_PREFIX if version == 2 else READING_PREFIX_V1, str(msg["v"]), msg["origin_id"].lower(),
             msg["timestamp"], r["node_id"].lower(), r["method"], r["sampled_at"], opt("battery_mv"),
             opt("temperature_c", 10), opt("snr", 10), opt("rssi"), opt("reply_hops"), opt("tag"),
             r.get("packet_hash", "").lower(), r.get("lpp", "").lower(), stats]
    if version == 1:
        parts.append("1" if r.get("requested") else "")
    else:
        requested = r.get("requested")
        parts += ["" if requested is None else ("1" if requested else "0"), r.get("poll_key", "").lower(),
                  r.get("access", ""), r.get("key", "")]
    return "|".join(parts).encode()


def reading_has_v2_fields(msg):
    r = msg["readings"][0]
    return r.get("requested") is False or any(k in r for k in ("poll_key", "access", "key"))


def check_reading_fields(msg):
    """Return None when every signed reading field has its exact wire shape, else the reason."""
    if msg.get("v") not in (1, 2) or type(msg.get("v")) is not int:
        return "v is not 1 or 2"
    for field in ("origin_id", "timestamp", "sig"):
        if not isinstance(msg.get(field), str):
            return f"missing {field}"
    if not HEX64.fullmatch(msg["origin_id"]):
        return "origin_id is not 64 hex digits"
    if not HEX128.fullmatch(msg["sig"]):
        return "sig is not 128 hex digits"
    if not TIMESTAMP.fullmatch(msg["timestamp"]):
        return "timestamp is not YYYY-MM-DDTHH:MM:SS.ffffff+00:00"
    readings = msg.get("readings")
    if not isinstance(readings, list) or len(readings) != 1 or not isinstance(readings[0], dict):
        return "readings is not a list of exactly one object"
    r = readings[0]
    if not isinstance(r.get("node_id"), str) or not HEX64.fullmatch(r["node_id"]):
        return "node_id is not 64 hex digits"
    if r.get("method") not in ("status", "telemetry"):
        return "method is not status or telemetry"
    if not isinstance(r.get("sampled_at"), str) or not TIMESTAMP.fullmatch(r["sampled_at"]):
        return "sampled_at is not YYYY-MM-DDTHH:MM:SS.ffffff+00:00"
    if "reply_hops" in r and (not _int(r["reply_hops"]) or r["reply_hops"] < 0):
        return "reply_hops is not a non-negative integer"
    for key in ("battery_mv", "rssi", "tag"):
        if key in r and not _int(r[key]):
            return f"{key} is not an integer"
    if msg["v"] == 1 and "battery_mv" not in r:
        return "a v1 reading has no battery_mv"
    for key, limit in (("temperature_c", 3276.8), ("snr", 30.0)):
        if key in r and not _fixed(r[key], 10, limit):
            return f"{key} is not a finite number with one decimal"
    if "packet_hash" in r and (not isinstance(r["packet_hash"], str) or not HEX16.fullmatch(r["packet_hash"])):
        return "packet_hash is not 16 hex digits"
    if "lpp" in r and (not isinstance(r["lpp"], str) or not HEXANY.fullmatch(r["lpp"])):
        return "lpp is not hex"
    if "requested" in r and not isinstance(r["requested"], bool):
        return "requested is not true or false"
    if "poll_key" in r and (not isinstance(r["poll_key"], str) or not HEX64.fullmatch(r["poll_key"])):
        return "poll_key is not 64 hex digits"
    if ("access" in r) != ("key" in r):
        return "access and key must appear together"
    if "access" in r and (not isinstance(r["access"], str) or not isinstance(r["key"], str)
                          or r["access"] not in ACCESS or r["key"] not in READING_KEYS):
        return "access or key is unknown"
    if "stats" in r:
        stats = r["stats"]
        if not isinstance(stats, dict):
            return "stats is not an object"
        for k, v in stats.items():
            if k not in STAT_NAMES:
                return f"unknown stat {k}"
            if not (_fixed(v, 100, 8192.0) if k == "last_snr" else _int(v)):
                return f"stat {k} is not a number at its wire precision"
    return None


def _check_sig_and_age(msg, message, stamp, max_age, now, max_skew, what):
    key = Ed25519PublicKey.from_public_bytes(bytes.fromhex(msg["origin_id"]))
    try:
        key.verify(bytes.fromhex(msg["sig"]), message)
    except InvalidSignature:
        return "signature does not match"
    if max_age is not None:
        try:
            ts = datetime.fromisoformat(stamp)
        except ValueError:
            return "timestamp is not a valid date"
        age = ((now or datetime.now(timezone.utc)) - ts).total_seconds()
        if age > max_age:
            return f"{what} is {int(age)} s old"
        if age < -max_skew:
            return f"{what} is {int(-age)} s in the future"
    return None


def verify_reading(msg, max_age=MAX_AGE_S, now=None, max_skew=MAX_SKEW_S):
    """Return None when the reading verifies, else the reason it does not.

    Freshness is judged on sampled_at, when the reply arrived; a held reading can be published later.
    """
    if not isinstance(msg, dict):
        return "message is not a JSON object"
    if message_kind(msg) != "reading":
        return "not a reading"
    reason = check_reading_fields(msg)
    if reason:
        return reason
    return _check_versions(msg, reading_message, reading_has_v2_fields(msg), msg["readings"][0]["sampled_at"],
                           max_age, now, max_skew, "reading")[0]


def pollkey_message(msg):
    return "|".join([POLLKEY_PREFIX, msg["origin_id"].lower(), msg["poll_key"].lower(), msg["timestamp"]]).encode()


def verify_pollkey(msg, now=None, max_skew=MAX_SKEW_S):
    """Return None when both signatures on a polling-key binding verify, else the reason.

    The binding is retained, so it may be old; only a timestamp in the future is refused. A newer
    binding from the same origin_id replaces an older one.
    """
    if not isinstance(msg, dict):
        return "message is not a JSON object"
    if message_kind(msg) != "binding":
        return "not a binding"
    if msg.get("v") != 1 or type(msg.get("v")) is not int:
        return "v is not 1"
    for field in ("origin_id", "timestamp", "poll_key", "sig", "poll_key_sig"):
        if not isinstance(msg.get(field), str):
            return f"missing {field}"
    for field in ("origin_id", "poll_key"):
        if not HEX64.fullmatch(msg[field]):
            return f"{field} is not 64 hex digits"
    for field in ("sig", "poll_key_sig"):
        if not HEX128.fullmatch(msg[field]):
            return f"{field} is not 128 hex digits"
    if not TIMESTAMP.fullmatch(msg["timestamp"]):
        return "timestamp is not YYYY-MM-DDTHH:MM:SS.ffffff+00:00"
    message = pollkey_message(msg)
    try:
        Ed25519PublicKey.from_public_bytes(bytes.fromhex(msg["poll_key"])).verify(bytes.fromhex(msg["poll_key_sig"]),
                                                                                    message)
    except InvalidSignature:
        return "poll_key_sig does not match"
    except ValueError:
        return "poll_key is not a valid public key"
    return _check_sig_and_age(msg, message, msg["timestamp"], 10 ** 12, now, max_skew, "binding")


def verify_message(msg, host=None, max_age=MAX_AGE_S, now=None, max_skew=MAX_SKEW_S):
    """A binding, a reading or a claim, as message_kind decides; a message mixing them is refused.

    Pass the wire text (str or bytes) so it is parsed strictly; a dict from json.loads has already
    lost duplicate keys, which another parser may read differently.
    """
    try:
        msg = _parsed(msg)
    except (ValueError, RecursionError) as e:
        return f"unusable input: {e}"
    kind = message_kind(msg)
    if kind == "reading":
        return verify_reading(msg, max_age, now, max_skew)
    if kind == "binding":
        return verify_pollkey(msg, now, max_skew)
    if kind == "claim":
        return verify_claim(msg, host, max_age, now, max_skew)
    return "message is not a JSON object" if not isinstance(msg, dict) else "message mixes binding, reading and claim fields"


class ReplayGuard:
    """Keeps the newest accepted timestamp per origin_id; an older or equal one is a replay."""

    def __init__(self):
        self._newest = {}

    def check(self, msg):
        """Call after verification accepted msg. Return None to accept, else the reason.

        Claims are tracked per node by timestamp; readings per (node, target) by sampled_at;
        polling-key bindings per node by timestamp.
        """
        origin = msg["origin_id"].lower()
        kind = message_kind(msg)
        if kind is None:
            return "message mixes binding, reading and claim fields"
        if kind == "binding":
            key = ("pollkey", origin)
            ts = msg["timestamp"]
        elif kind == "reading":
            r = msg["readings"][0]
            key = (origin, r["node_id"].lower())
            ts = r["sampled_at"]
        else:
            key = origin
            ts = msg["timestamp"]  # fixed-width UTC, so string order is time order
        last = self._newest.get(key)
        if last is not None and ts <= last:
            return f"not newer than the last message for this key ({last})"
        self._newest[key] = ts
        return None


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("claim", nargs="?", default="-")
    ap.add_argument("--host", help="require this poll_url host")
    ap.add_argument("--max-age", type=int, default=MAX_AGE_S,
                    help=f"reject claims older than this many seconds (default {MAX_AGE_S}; 0 = no limit)")
    args = ap.parse_args()
    try:
        if args.claim == "-":
            text = sys.stdin.read(MAX_INPUT_BYTES + 1)
        else:
            with open(args.claim) as f:
                text = f.read(MAX_INPUT_BYTES + 1)
        if len(text) > MAX_INPUT_BYTES:
            raise ValueError(f"input is over {MAX_INPUT_BYTES} bytes")
        claim = load_message(text)
    except (OSError, ValueError, RecursionError, MemoryError) as e:
        print(f"unusable input: {e}", file=sys.stderr)
        return 2
    reason = verify_message(claim, args.host, args.max_age or None)
    if reason:
        print(f"INVALID: {reason}")
        return 1
    fmt = signed_format(claim)
    kind = message_kind(claim)
    if kind == "binding":
        print(f"valid: {claim['origin_id'].lower()} polls with key {claim['poll_key'].lower()}")
    elif kind == "reading":
        legacy = " (v1 signature format: provenance unknown)" if fmt == 1 else ""
        print(f"valid: reading of {claim['readings'][0]['node_id'].lower()} from {claim['origin_id'].lower()}{legacy}")
    else:
        legacy = " (v1 signature format: node key kinds are unsigned)" if fmt == 1 else ""
        print(f"valid: {claim['origin_id'].lower()} polls for {claim['poll_url']}{legacy}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
