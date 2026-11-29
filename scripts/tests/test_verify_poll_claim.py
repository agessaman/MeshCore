"""verify_poll_claim.py against a claim signed by the firmware's ed25519 library."""

import copy
import json
import sys
import unittest
from datetime import datetime, timezone
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))

from verify_poll_claim import ReplayGuard, claim_message, verify_claim  # noqa: E402

# Built by buildClaimSigMessage/buildClaimJson and signed with lib/ed25519 on the host.
FIRMWARE_CLAIM = json.loads(r"""{"v": 2, "origin": "Bench", "origin_id": "755C4CB9256CA7CDC4ACFDC6CFEEDA849017E5B9F9514E99191BD67E0B0D4276", "timestamp": "2025-11-28T14:26:40.000000+00:00", "plugin": "meshcore.observer_fw/test", "policy_version": "p1", "community": true, "accepts_requests": true, "request_slots": 3, "max_slots": 6, "poll_url": "live.meshcore.ca", "nodes": [{"node_id": "cdcdcdcdcdcdcdcdcdcdcdcdcdcdcdcdcdcdcdcdcdcdcdcdcdcdcdcdcdcdcdcd", "reply_hops": 0, "via": null, "key": "shared", "snr": null, "state": "pending", "misses": 0, "last_attempt": null, "last_ok": null}, {"node_id": "0a0a0a0a0a0a0a0a0a0a0a0a0a0a0a0a0a0a0a0a0a0a0a0a0a0a0a0a0a0a0a0a", "reply_hops": 0, "via": null, "key": "shared", "snr": null, "state": "pending", "misses": 0, "last_attempt": null, "last_ok": null}, {"node_id": "abababababababababababababababababababababababababababababababab", "reply_hops": 0, "via": null, "key": "shared", "snr": null, "state": "pending", "misses": 0, "last_attempt": null, "last_ok": null}], "sig": "5211e956c74b0638ffcafdeb771f25fb1a911847ccc0697a42b2f2e4c85a2b4b5fd762dbb165e4c80890f65cfcdf9338159d8780ba6a7271e2caab3bea291704"}""")
NOW = datetime(2025, 11, 28, 14, 30, tzinfo=timezone.utc)


class VerifyPollClaimTest(unittest.TestCase):
    def test_firmware_claim_verifies(self):
        assert verify_claim(FIRMWARE_CLAIM, host="LIVE.meshcore.ca", max_age=3600, now=NOW) is None

    def test_reencoded_and_reordered_claim_still_verifies(self):
        c = json.loads(json.dumps(FIRMWARE_CLAIM, separators=(",", ":")))
        c["nodes"].reverse()
        c["origin_id"] = c["origin_id"].lower()
        assert verify_claim(c, now=NOW) is None

    def test_message_sorts_targets(self):
        assert claim_message(FIRMWARE_CLAIM).endswith(
            ("|" + ",".join(h * 32 for h in ("0a", "ab", "cd"))).encode())

    def test_tampering_is_rejected(self):
        for field in ("community", "accepts_requests"):
            c = copy.deepcopy(FIRMWARE_CLAIM)
            c[field] = not c[field]
            assert verify_claim(c, now=NOW) == "signature does not match"
            c[field] = 1
            assert verify_claim(c, now=NOW) == f"{field} is not true or false"
        for field in ("request_slots", "max_slots"):
            c = copy.deepcopy(FIRMWARE_CLAIM)
            c[field] = c[field] - 1
            assert verify_claim(c, now=NOW) == "signature does not match"
            for bad in (9, True, "3", 3.0, None):
                c[field] = bad
                assert "is not an integer" in verify_claim(c, now=NOW), (field, bad)
        c = copy.deepcopy(FIRMWARE_CLAIM)
        c["max_slots"] = 0
        assert "is not an integer" in verify_claim(c, now=NOW)
        # Advisory fields can change without breaking the signature.
        c = copy.deepcopy(FIRMWARE_CLAIM)
        c["poll_interval"] = 999
        c["policy_version"] = "other"
        assert verify_claim(c, now=NOW) is None
        for field, value in (("poll_url", "dev.meshcore.ca"), ("timestamp", "2025-11-28T14:26:41.000000+00:00")):
            c = copy.deepcopy(FIRMWARE_CLAIM)
            c[field] = value
            assert verify_claim(c, now=NOW) == "signature does not match"
        c = copy.deepcopy(FIRMWARE_CLAIM)
        c["nodes"].pop()
        assert verify_claim(c, now=NOW) == "signature does not match"

    def test_host_age_and_missing_fields(self):
        assert "is not" in verify_claim(FIRMWARE_CLAIM, host="dev.meshcore.ca", now=NOW)
        assert "old" in verify_claim(FIRMWARE_CLAIM, max_age=60, now=NOW)
        c = copy.deepcopy(FIRMWARE_CLAIM)
        del c["sig"]
        assert verify_claim(c, now=NOW) == "missing sig"

    def test_malformed_input_is_rejected_not_raised(self):
        bad = [None, [], {"nodes": None}]
        for field, value in (("nodes", None), ("nodes", [{}]), ("nodes", [{"node_id": 5}]),
                             ("origin_id", "zz" * 32), ("sig", "00"), ("poll_url", "a|b"),
                             ("poll_url", "Live.meshcore.ca"), ("timestamp", "2025-11-28T14:26:40"),
                             ("timestamp", "2025-13-45T99:99:99.000000+00:00")):
            c = copy.deepcopy(FIRMWARE_CLAIM)
            c[field] = value
            bad.append(c)
        c = copy.deepcopy(FIRMWARE_CLAIM)
        del c["nodes"]
        bad.append(c)
        joined = copy.deepcopy(FIRMWARE_CLAIM)
        ids = [n["node_id"] for n in joined["nodes"]]
        joined["nodes"] = [{"node_id": ids[0] + "," + ids[1]}, {"node_id": ids[2]}]
        bad.append(joined)
        for claim in bad:
            reason = verify_claim(claim, max_age=3600, now=NOW)
            self.assertIsInstance(reason, str, claim)

    def test_future_claim_is_rejected(self):
        early = datetime(2025, 11, 28, 14, 0, tzinfo=timezone.utc)
        self.assertIn("future", verify_claim(FIRMWARE_CLAIM, max_age=3600, now=early))

    def test_fresh_by_default_and_schema_limits(self):
        late = datetime(2025, 11, 28, 16, 0, tzinfo=timezone.utc)
        self.assertIn("old", verify_claim(FIRMWARE_CLAIM, now=late))
        self.assertIsNone(verify_claim(FIRMWARE_CLAIM, max_age=None))
        c = copy.deepcopy(FIRMWARE_CLAIM)
        c["nodes"] = c["nodes"] * 3
        self.assertIn("more than", verify_claim(c, now=NOW))
        c = copy.deepcopy(FIRMWARE_CLAIM)
        c["v"] = 3
        self.assertEqual("v is not 2", verify_claim(c, now=NOW))

    def test_replay_guard_accepts_each_claim_once(self):
        guard = ReplayGuard()
        self.assertIsNone(guard.check(FIRMWARE_CLAIM))
        self.assertIn("not newer", guard.check(copy.deepcopy(FIRMWARE_CLAIM)))
        newer = copy.deepcopy(FIRMWARE_CLAIM)
        newer["timestamp"] = "2025-11-28T14:56:40.000000+00:00"
        self.assertIsNone(guard.check(newer))


if __name__ == "__main__":
    unittest.main()
