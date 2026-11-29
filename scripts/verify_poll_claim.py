#!/usr/bin/env python3
"""Verify the node signature on an observer firmware poll claim.

A JSON-mode claim carries "poll_url" (the host of the node's poll.url) and
"sig", an Ed25519 signature by the node key (origin_id) over:

    corescope-claim/v1|<origin_id lower>|<poll_url>|<timestamp>|<community>|<accepts_requests>|
        <request_slots>|<max_slots>|<targets sorted by node_id, comma-joined>

(one line; booleans written as true/false, slot counts as plain integers 0-8),
where each target is <node_id lower>:<state>:<misses>:<1 if requested else 0>.

The message is rebuilt from the claim's fields, so a re-encoded claim still
verifies. A valid signature proves the node holding origin_id's key named this
host, time and target list; it does not prove the server accepted the node.

Signed per target: node_id, state, misses, requested. Advisory (a relay can
change them): the rest of the envelope (policy_version, poll_interval, ...) and
the rest of each target (reply_hops, via, key, snr, last_attempt, last_ok).

Usage: verify_poll_claim.py [--host HOST] [--max-age SECONDS] [claim.json | -]
Exit status: 0 valid, 1 invalid, 2 unusable input.
"""

import argparse
import json
import re
import sys
from datetime import datetime, timezone

from cryptography.exceptions import InvalidSignature
from cryptography.hazmat.primitives.asymmetric.ed25519 import Ed25519PublicKey

PREFIX = "corescope-claim/v1"
MAX_NODES = 8
MAX_AGE_S = 3600
MAX_SKEW_S = 300
MAX_INPUT_BYTES = 64 * 1024
HEX64 = re.compile(r"[0-9a-fA-F]{64}")
STATES = {"pending", "ok", "no_reply", "login_failed", "admin_stop", "not_direct"}
HEX128 = re.compile(r"[0-9a-fA-F]{128}")
HOST = re.compile(r"[a-z0-9.:\[\]-]+")
TIMESTAMP = re.compile(r"\d{4}-\d{2}-\d{2}T\d{2}:\d{2}:\d{2}\.\d{6}\+00:00")


def claim_message(claim):
    """The signed bytes; call only on a claim that check_fields() accepted."""
    origin = claim["origin_id"].lower()
    nodes = sorted(
        f'{n["node_id"].lower()}:{n["state"]}:{n["misses"]}:{1 if n.get("requested", False) else 0}'
        for n in claim["nodes"])
    flags = ["true" if claim[k] else "false" for k in ("community", "accepts_requests")]
    slots = [str(claim[k]) for k in ("request_slots", "max_slots")]
    return "|".join([PREFIX, origin, claim["poll_url"], claim["timestamp"], *flags, *slots, ",".join(nodes)]).encode()


def check_fields(claim):
    """Return None when every signed field has its exact wire shape, else the reason."""
    if not isinstance(claim, dict):
        return "claim is not a JSON object"
    if claim.get("v") != 2:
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
        if n.get("state") not in STATES:
            return "a node state is missing or unknown"
        if type(n.get("misses")) is not int or not 0 <= n["misses"] <= 255:
            return "a node misses is not an integer 0-255"
        if not isinstance(n.get("requested", False), bool):
            return "a node requested is not true or false"
    return None


def verify_claim(claim, host=None, max_age=MAX_AGE_S, now=None, max_skew=MAX_SKEW_S):
    """Return None when the claim verifies, else the reason it does not.

    max_age=None turns the freshness check off (for tests and archives only).
    """
    reason = check_fields(claim)
    if reason:
        return reason
    if host is not None and claim["poll_url"] != host.lower():
        return f"poll_url {claim['poll_url']!r} is not {host.lower()!r}"
    key = Ed25519PublicKey.from_public_bytes(bytes.fromhex(claim["origin_id"]))
    try:
        key.verify(bytes.fromhex(claim["sig"]), claim_message(claim))
    except InvalidSignature:
        return "signature does not match"
    if max_age is not None:
        try:
            ts = datetime.fromisoformat(claim["timestamp"])
        except ValueError:
            return "timestamp is not a valid date"
        age = ((now or datetime.now(timezone.utc)) - ts).total_seconds()
        if age > max_age:
            return f"claim is {int(age)} s old"
        if age < -max_skew:
            return f"claim is {int(-age)} s in the future"
    return None


class ReplayGuard:
    """Keeps the newest accepted timestamp per origin_id; an older or equal one is a replay."""

    def __init__(self):
        self._newest = {}

    def check(self, claim):
        """Call after verify_claim() accepted the claim. Return None to accept, else the reason."""
        origin = claim["origin_id"].lower()
        ts = claim["timestamp"]  # fixed-width UTC, so string order is time order
        last = self._newest.get(origin)
        if last is not None and ts <= last:
            return f"not newer than the last claim from this node ({last})"
        self._newest[origin] = ts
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
        claim = json.loads(text)
    except (OSError, ValueError, RecursionError, MemoryError) as e:
        print(f"unusable input: {e}", file=sys.stderr)
        return 2
    reason = verify_claim(claim, args.host, args.max_age or None)
    if reason:
        print(f"INVALID: {reason}")
        return 1
    print(f"valid: {claim['origin_id'].lower()} polls for {claim['poll_url']}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
