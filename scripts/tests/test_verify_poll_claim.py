"""verify_poll_claim.py against a claim signed by the firmware's ed25519 library."""

import copy
import json
import sys
import unittest
from datetime import datetime, timezone
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))

from verify_poll_claim import (ReplayGuard, claim_message, load_message, reading_message, verify_claim,  # noqa: E402
                               verify_message, verify_reading)

# Built by buildClaimSigMessage/buildClaimJson and signed with lib/ed25519 on the host.
FIRMWARE_CLAIM = json.loads(r"""{"v": 2, "origin": "Bench", "origin_id": "755C4CB9256CA7CDC4ACFDC6CFEEDA849017E5B9F9514E99191BD67E0B0D4276", "timestamp": "2025-11-28T14:26:40.000000+00:00", "plugin": "meshcore.observer_fw/test", "policy_version": "p1", "community": true, "accepts_requests": true, "request_slots": 3, "max_slots": 6, "poll_url": "live.meshcore.ca", "nodes": [{"node_id": "cdcdcdcdcdcdcdcdcdcdcdcdcdcdcdcdcdcdcdcdcdcdcdcdcdcdcdcdcdcdcdcd", "reply_hops": 0, "via": null, "key": "own", "snr": null, "state": "ok", "misses": 0, "last_attempt": null, "last_ok": null}, {"node_id": "0a0a0a0a0a0a0a0a0a0a0a0a0a0a0a0a0a0a0a0a0a0a0a0a0a0a0a0a0a0a0a0a", "reply_hops": 0, "via": null, "key": "password", "snr": null, "requested": true, "state": "login_failed", "misses": 3, "last_attempt": null, "last_ok": null}, {"node_id": "abababababababababababababababababababababababababababababababab", "reply_hops": 0, "via": null, "key": "shared", "snr": null, "state": "admin_stop", "misses": 12, "last_attempt": null, "last_ok": null}], "sig": "a120b6accce2ca3cfd0f24af0acbecb8aa7ffdd47e5cc0abf326fedae30d9971bb08eb9e741dc3331faeb9dc0f6603536511334e2aa06cfcb5dfe37a89710809"}""")
NOW = datetime(2025, 11, 28, 14, 30, tzinfo=timezone.utc)

# Readings built by buildReadingSigMessage/buildReadingJson and signed with lib/ed25519 on the host:
# a v2 telemetry reading of a requested target and a v1 status reading, both from the
# node key made from a seed of 32 bytes of 0x42.
FIRMWARE_TELEMETRY = json.loads(r"""{"v":2,"origin":"Bench","origin_id":"2152F8D19B791D24453242E15F2EAB6CB7CFFA7B6A5ED30097960E069881DB12","timestamp":"2025-11-28T14:26:43.000000+00:00","plugin":"meshcore.observer_fw/test","readings":[{"node_id":"cdcdcdcdcdcdcdcdcdcdcdcdcdcdcdcdcdcdcdcdcdcdcdcdcdcdcdcdcdcdcdcd","battery_mv":3940,"source":"poll","reply_hops":0,"method":"telemetry","sampled_at":"2025-11-28T14:26:40.000000+00:00","snr":9.2,"rssi":-87,"temperature_c":16.5,"lpp":"0174018a016700a5","tag":1764339990,"packet_hash":"1021324354657687","requested":true}],"sig":"37ada91788f562f15f9e4f6b577633eff2b88de8fcc910ac07d85bd861b1bc257a45a3da4c9fb7dc7fad249bcc388c1e3d162c4aa4a9183704d743bb47339801"}""")
FIRMWARE_STATUS = json.loads(r"""{"v":1,"origin":"Bench","origin_id":"2152F8D19B791D24453242E15F2EAB6CB7CFFA7B6A5ED30097960E069881DB12","timestamp":"2025-11-28T14:26:43.000000+00:00","plugin":"meshcore.observer_fw/test","readings":[{"node_id":"0a0a0a0a0a0a0a0a0a0a0a0a0a0a0a0a0a0a0a0a0a0a0a0a0a0a0a0a0a0a0a0a","battery_mv":4038,"source":"poll","reply_hops":0,"method":"status","sampled_at":"2025-11-28T14:26:40.000000+00:00","snr":-6.5,"rssi":-101,"stats":{"uptime_secs":788089,"noise_floor":-116,"last_rssi":-114,"last_snr":1.25,"tx_queue":0,"packets_recv":81234,"packets_sent":20276,"recv_flood":76198,"recv_direct":5012,"sent_flood":19211,"sent_direct":1065,"tx_air_secs":18301,"rx_air_secs":73835,"flood_dups":56298,"direct_dups":36,"recv_errors":28074,"err_events":2},"tag":1764339991,"packet_hash":"A0A1A2A3A4A5A6A7"}],"sig":"c9f26fc112af643046c7df52ce7a25f502e9faef389d1a1b158543dfd1f4047eadb0e001e441272723700886bf010b842260feb4010cd3ad8aa57930c5cd7501"}""")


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
            ("|" + "0a" * 32 + ":login_failed:3:1," + "ab" * 32 + ":admin_stop:12:0," + "cd" * 32 + ":ok:0:0").encode())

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
        # Each signed per-target field: a valid change breaks the signature, a malformed one is refused.
        for field, value in (("state", "ok"), ("misses", 2), ("requested", False)):
            c = copy.deepcopy(FIRMWARE_CLAIM)
            c["nodes"][1][field] = value
            assert verify_claim(c, now=NOW) == "signature does not match", field
        c = copy.deepcopy(FIRMWARE_CLAIM)
        c["nodes"][2]["requested"] = True
        assert verify_claim(c, now=NOW) == "signature does not match"
        for field, value in (("state", "great"), ("state", None), ("misses", 256), ("misses", "3"),
                             ("misses", True), ("requested", 1)):
            c = copy.deepcopy(FIRMWARE_CLAIM)
            c["nodes"][1][field] = value
            assert verify_claim(c, now=NOW).startswith("a node"), (field, value)
        c = copy.deepcopy(FIRMWARE_CLAIM)
        c["nodes"].append(copy.deepcopy(c["nodes"][0]))
        assert verify_claim(c, now=NOW) == "a node_id is listed twice"
        # Advisory fields can change without breaking the signature.
        c = copy.deepcopy(FIRMWARE_CLAIM)
        c["poll_interval"] = 999
        c["policy_version"] = "other"
        for n in c["nodes"]:
            n["snr"] = 1.0
            n["key"] = "shared"
            n["last_ok"] = None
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
        c = copy.deepcopy(FIRMWARE_CLAIM)
        c["nodes"][0]["state"] = ["ok"]
        assert "state" in verify_claim(c, now=NOW)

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



class VerifyPollReadingTest(unittest.TestCase):
    def test_firmware_readings_verify(self):
        for msg in (FIRMWARE_TELEMETRY, FIRMWARE_STATUS):
            self.assertIsNone(verify_reading(msg, now=NOW))
            self.assertIsNone(verify_message(msg, now=NOW))

    def test_message_shape(self):
        m = reading_message(FIRMWARE_TELEMETRY).decode()
        self.assertTrue(m.startswith("corescope-reading/v1|2|2152f8d1"))
        self.assertTrue(m.endswith("|3940|165|92|-87|0|1764339990|1021324354657687|0174018a016700a5||1"))
        m = reading_message(FIRMWARE_STATUS).decode()
        self.assertIn("|-65|-101|0|1764339991|", m)
        self.assertTrue(m.endswith("uptime_secs=788089|"))
        self.assertIn("last_snr=125,", m)

    def test_reencoding_keeps_the_signature(self):
        c = json.loads(json.dumps(FIRMWARE_TELEMETRY, indent=2, sort_keys=True))
        c["origin_id"] = c["origin_id"].lower()
        c["readings"][0]["packet_hash"] = c["readings"][0]["packet_hash"].upper()
        self.assertIsNone(verify_reading(c, now=NOW))
        # A re-encoder that writes 16.5 as a float and an integral float as an int changes nothing.
        c["readings"][0]["battery_mv"] = 3940
        c["readings"][0]["temperature_c"] = 16.50
        self.assertIsNone(verify_reading(c, now=NOW))

    def test_signed_fields_are_bound(self):
        changes = (("battery_mv", 3941), ("temperature_c", 16.6), ("snr", 9.3), ("rssi", -86), ("tag", 1),
                   ("packet_hash", "0" * 16), ("lpp", "0174018a"), ("sampled_at", "2025-11-28T14:26:41.000000+00:00"),
                   ("node_id", "ab" * 32), ("method", "status"))
        for field, value in changes:
            c = copy.deepcopy(FIRMWARE_TELEMETRY)
            c["readings"][0][field] = value
            self.assertEqual("signature does not match", verify_reading(c, now=NOW), field)
        c = copy.deepcopy(FIRMWARE_TELEMETRY)
        del c["readings"][0]["rssi"]
        self.assertEqual("signature does not match", verify_reading(c, now=NOW))
        c = copy.deepcopy(FIRMWARE_TELEMETRY)
        del c["readings"][0]["requested"]
        self.assertEqual("signature does not match", verify_reading(c, now=NOW))
        c = copy.deepcopy(FIRMWARE_STATUS)
        c["readings"][0]["requested"] = True
        self.assertEqual("signature does not match", verify_reading(c, now=NOW))
        c = copy.deepcopy(FIRMWARE_STATUS)
        c["readings"][0]["stats"]["uptime_secs"] += 1
        self.assertEqual("signature does not match", verify_reading(c, now=NOW))
        c = copy.deepcopy(FIRMWARE_STATUS)
        c["readings"][0]["stats"]["last_snr"] = 1.5
        self.assertEqual("signature does not match", verify_reading(c, now=NOW))
        for field, value in (("v", 2), ("timestamp", "2025-11-28T14:26:44.000000+00:00")):
            c = copy.deepcopy(FIRMWARE_STATUS)
            c[field] = value
            self.assertEqual("signature does not match", verify_reading(c, now=NOW), field)

    def test_reply_hops_is_optional_and_signed_empty(self):
        # A poller that cannot see the hop count (a companion client) leaves reply_hops out.
        c = copy.deepcopy(FIRMWARE_TELEMETRY)
        del c["readings"][0]["reply_hops"]
        self.assertIn("|-87||1764339990|", reading_message(c).decode())
        self.assertEqual("signature does not match", verify_reading(c, now=NOW))

    def test_advisory_fields_are_not_bound(self):
        c = copy.deepcopy(FIRMWARE_TELEMETRY)
        c["origin"] = "Renamed"
        c["plugin"] = "something/else"
        c["readings"][0]["source"] = "other"
        self.assertIsNone(verify_reading(c, now=NOW))

    def test_malformed_readings_are_rejected(self):
        bad = []
        for field, value in (("v", 3), ("v", True), ("sig", "00"), ("readings", []), ("readings", None)):
            c = copy.deepcopy(FIRMWARE_TELEMETRY)
            c[field] = value
            bad.append(c)
        c = copy.deepcopy(FIRMWARE_TELEMETRY)
        c["readings"].append(copy.deepcopy(c["readings"][0]))
        bad.append(c)
        for field, value in (("rssi", "-87"), ("rssi", True), ("snr", "9.2"), ("lpp", "xyz"), ("packet_hash", "12"),
                             ("method", "other"), ("reply_hops", -1), ("sampled_at", "2025-11-28"),
                             ("requested", False), ("requested", 1), ("requested", "true")):
            c = copy.deepcopy(FIRMWARE_TELEMETRY)
            c["readings"][0][field] = value
            bad.append(c)
        c = copy.deepcopy(FIRMWARE_STATUS)
        c["readings"][0]["stats"]["bogus"] = 1
        bad.append(c)
        c = copy.deepcopy(FIRMWARE_STATUS)
        del c["readings"][0]["battery_mv"]
        bad.append(c)
        for msg in bad:
            self.assertIsInstance(verify_reading(msg, now=NOW), str, msg)

    def test_values_finer_than_the_signed_precision_are_rejected(self):
        for field, value in (("temperature_c", 16.51), ("temperature_c", 16.4500001), ("snr", 9.24),
                             ("snr", 9.1500001), ("snr", 31.0), ("temperature_c", float("inf")),
                             ("snr", float("nan"))):
            c = copy.deepcopy(FIRMWARE_TELEMETRY)
            c["readings"][0][field] = value
            self.assertIn("one decimal", verify_reading(c, now=NOW), (field, value))
        for value in (-6.2549, 1.255, float("inf")):
            c = copy.deepcopy(FIRMWARE_STATUS)
            c["readings"][0]["stats"]["last_snr"] = value
            self.assertIn("wire precision", verify_reading(c, now=NOW), value)

    def test_precision_is_exact_and_large_numbers_do_not_crash(self):
        for field, value in (("snr", 9.2000001), ("temperature_c", 16.500000001), ("snr", 10 ** 400),
                             ("temperature_c", -(10 ** 30))):
            c = copy.deepcopy(FIRMWARE_TELEMETRY)
            c["readings"][0][field] = value
            self.assertIn("one decimal", verify_reading(c, now=NOW), (field, value))
        # Integral values written without a fraction are still exact.
        c = copy.deepcopy(FIRMWARE_TELEMETRY)
        c["readings"][0]["temperature_c"] = 16.5
        self.assertIsNone(verify_reading(c, now=NOW))

    def test_wire_text_is_parsed_strictly(self):
        text = json.dumps(FIRMWARE_TELEMETRY)
        self.assertIsNone(verify_message(text, now=NOW))
        self.assertIsNone(verify_message(text.encode(), now=NOW))
        dup = text.replace('"snr":', '"snr": 1.0, "snr":', 1)
        self.assertIn("unusable input", verify_message(dup, now=NOW))
        self.assertIn("unusable input", verify_message(text.replace('"rssi": -87', '"rssi": 1e400', 1), now=NOW))

    def test_strict_parse_refuses_duplicates_and_non_finite(self):
        text = json.dumps(FIRMWARE_TELEMETRY)
        self.assertIsNone(verify_reading(load_message(text), now=NOW))
        dup = text.replace('"temperature_c":', '"temperature_c": 99.9, "temperature_c":', 1)
        with self.assertRaises(ValueError):
            load_message(dup)
        for literal in ("NaN", "Infinity", "-Infinity"):
            with self.assertRaises(ValueError):
                load_message(text.replace('"rssi": -87', '"rssi": ' + literal, 1))

    def test_freshness_uses_sampled_at_and_replay_is_per_target(self):
        late = datetime(2025, 11, 28, 16, 0, tzinfo=timezone.utc)
        self.assertIn("old", verify_reading(FIRMWARE_TELEMETRY, now=late))
        guard = ReplayGuard()
        self.assertIsNone(guard.check(FIRMWARE_TELEMETRY))
        self.assertIsNone(guard.check(FIRMWARE_STATUS))  # another target from the same node
        self.assertIn("not newer", guard.check(copy.deepcopy(FIRMWARE_TELEMETRY)))


if __name__ == "__main__":
    unittest.main()
