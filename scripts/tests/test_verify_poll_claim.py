"""verify_poll_claim.py against a claim signed by the firmware's ed25519 library."""

import copy
import json
import sys
import unittest
from datetime import datetime, timezone
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))

from verify_poll_claim import (ReplayGuard, claim_message, load_message, message_kind, reading_message,  # noqa: E402
                               signed_format, verify_claim, verify_message, verify_pollkey, verify_reading)

# v1-format vectors from poll builds before 2026-12-03: buildClaimSigMessage/buildClaimJson signed with lib/ed25519.
LEGACY_CLAIM = json.loads(r"""{"v": 2, "origin": "Bench", "origin_id": "755C4CB9256CA7CDC4ACFDC6CFEEDA849017E5B9F9514E99191BD67E0B0D4276", "timestamp": "2025-11-28T14:26:40.000000+00:00", "plugin": "meshcore.observer_fw/test", "policy_version": "p1", "community": true, "accepts_requests": true, "request_slots": 3, "max_slots": 6, "poll_url": "live.meshcore.ca", "nodes": [{"node_id": "cdcdcdcdcdcdcdcdcdcdcdcdcdcdcdcdcdcdcdcdcdcdcdcdcdcdcdcdcdcdcdcd", "reply_hops": 0, "via": null, "key": "own", "snr": null, "state": "ok", "misses": 0, "last_attempt": null, "last_ok": null}, {"node_id": "0a0a0a0a0a0a0a0a0a0a0a0a0a0a0a0a0a0a0a0a0a0a0a0a0a0a0a0a0a0a0a0a", "reply_hops": 0, "via": null, "key": "password", "snr": null, "requested": true, "state": "login_failed", "misses": 3, "last_attempt": null, "last_ok": null}, {"node_id": "abababababababababababababababababababababababababababababababab", "reply_hops": 0, "via": null, "key": "shared", "snr": null, "state": "admin_stop", "misses": 12, "last_attempt": null, "last_ok": null}], "sig": "a120b6accce2ca3cfd0f24af0acbecb8aa7ffdd47e5cc0abf326fedae30d9971bb08eb9e741dc3331faeb9dc0f6603536511334e2aa06cfcb5dfe37a89710809"}""")
NOW = datetime(2025, 11, 28, 14, 30, tzinfo=timezone.utc)

# Readings built by buildReadingSigMessage/buildReadingJson and signed with lib/ed25519 on the host:
# a v2 telemetry reading of a requested target and a v1 status reading, both from the
# node key made from a seed of 32 bytes of 0x42.
LEGACY_TELEMETRY = json.loads(r"""{"v":2,"origin":"Bench","origin_id":"2152F8D19B791D24453242E15F2EAB6CB7CFFA7B6A5ED30097960E069881DB12","timestamp":"2025-11-28T14:26:43.000000+00:00","plugin":"meshcore.observer_fw/test","readings":[{"node_id":"cdcdcdcdcdcdcdcdcdcdcdcdcdcdcdcdcdcdcdcdcdcdcdcdcdcdcdcdcdcdcdcd","battery_mv":3940,"source":"poll","reply_hops":0,"method":"telemetry","sampled_at":"2025-11-28T14:26:40.000000+00:00","snr":9.2,"rssi":-87,"temperature_c":16.5,"lpp":"0174018a016700a5","tag":1764339990,"packet_hash":"1021324354657687","requested":true}],"sig":"37ada91788f562f15f9e4f6b577633eff2b88de8fcc910ac07d85bd861b1bc257a45a3da4c9fb7dc7fad249bcc388c1e3d162c4aa4a9183704d743bb47339801"}""")
LEGACY_STATUS = json.loads(r"""{"v":1,"origin":"Bench","origin_id":"2152F8D19B791D24453242E15F2EAB6CB7CFFA7B6A5ED30097960E069881DB12","timestamp":"2025-11-28T14:26:43.000000+00:00","plugin":"meshcore.observer_fw/test","readings":[{"node_id":"0a0a0a0a0a0a0a0a0a0a0a0a0a0a0a0a0a0a0a0a0a0a0a0a0a0a0a0a0a0a0a0a","battery_mv":4038,"source":"poll","reply_hops":0,"method":"status","sampled_at":"2025-11-28T14:26:40.000000+00:00","snr":-6.5,"rssi":-101,"stats":{"uptime_secs":788089,"noise_floor":-116,"last_rssi":-114,"last_snr":1.25,"tx_queue":0,"packets_recv":81234,"packets_sent":20276,"recv_flood":76198,"recv_direct":5012,"sent_flood":19211,"sent_direct":1065,"tx_air_secs":18301,"rx_air_secs":73835,"flood_dups":56298,"direct_dups":36,"recv_errors":28074,"err_events":2},"tag":1764339991,"packet_hash":"A0A1A2A3A4A5A6A7"}],"sig":"c9f26fc112af643046c7df52ce7a25f502e9faef389d1a1b158543dfd1f4047eadb0e001e441272723700886bf010b842260feb4010cd3ad8aa57930c5cd7501"}""")


# v2 vectors from .scratch/repeater-poll/vectors/gen_vectors.cpp: buildClaimSigMessage/buildClaimJson,
# buildReadingSigMessage/buildReadingJson and buildPollKeyMessage/buildPollKeyJson, signed with lib/ed25519
# on the host. Node key from a seed of 32 bytes of 0x42, polling key from 32 bytes of 0x43.
FIRMWARE_CLAIM = json.loads(r"""{"v": 2, "origin": "Bench", "origin_id": "2152F8D19B791D24453242E15F2EAB6CB7CFFA7B6A5ED30097960E069881DB12", "timestamp": "2025-11-28T14:26:40.000000+00:00", "plugin": "meshcore.observer_fw/test", "policy_version": "p1", "community": true, "accepts_requests": true, "request_slots": 3, "max_slots": 6, "poll_url": "live.meshcore.ca", "poll_key": "22fc297792f0b6ffc0bfcfdb7edb0c0aa14e025a365ec0e342e86e3829cb74b6", "nodes": [{"node_id": "cdcdcdcdcdcdcdcdcdcdcdcdcdcdcdcdcdcdcdcdcdcdcdcdcdcdcdcdcdcdcdcd", "reply_hops": 0, "via": null, "key": "own", "snr": null, "state": "ok", "access": "guest", "misses": 0, "last_attempt": null, "last_ok": null}, {"node_id": "0a0a0a0a0a0a0a0a0a0a0a0a0a0a0a0a0a0a0a0a0a0a0a0a0a0a0a0a0a0a0a0a", "reply_hops": 0, "via": null, "key": "password", "snr": null, "requested": true, "state": "ok", "access": "read_only", "misses": 3, "last_attempt": null, "last_ok": null}, {"node_id": "abababababababababababababababababababababababababababababababab", "reply_hops": 0, "via": null, "key": "own", "snr": null, "state": "admin_stop", "misses": 12, "last_attempt": null, "last_ok": null}], "sig": "8b07345ae07cbf3eb4769ba22366a24ac4905b60a2d691c438cd6e1a22a097cf45f8edadbefb5d02f65a17f15eb2ed46516bcacc957b7e3b46ab1cd9eeebbe06"}""")
FIRMWARE_TELEMETRY = json.loads(r"""{"v":2,"origin":"Bench","origin_id":"2152F8D19B791D24453242E15F2EAB6CB7CFFA7B6A5ED30097960E069881DB12","timestamp":"2025-11-28T14:26:43.000000+00:00","plugin":"meshcore.observer_fw/test","readings":[{"node_id":"cdcdcdcdcdcdcdcdcdcdcdcdcdcdcdcdcdcdcdcdcdcdcdcdcdcdcdcdcdcdcdcd","battery_mv":3940,"source":"poll","reply_hops":0,"method":"telemetry","sampled_at":"2025-11-28T14:26:40.000000+00:00","snr":9.2,"rssi":-87,"temperature_c":16.5,"lpp":"0174018a016700a5","tag":1764339990,"packet_hash":"1021324354657687","poll_key":"22fc297792f0b6ffc0bfcfdb7edb0c0aa14e025a365ec0e342e86e3829cb74b6","access":"read_only","key":"password","requested":true}],"sig":"ec6eaf01839d4bb6d97bac2fee7f2b358a670bed6e2ef1bd19ba8ab65c1bde6db417e9a434184b15b345837baa41429889bd80dba75e9d6c24d26f4056333709"}""")
FIRMWARE_STATUS = json.loads(r"""{"v":1,"origin":"Bench","origin_id":"2152F8D19B791D24453242E15F2EAB6CB7CFFA7B6A5ED30097960E069881DB12","timestamp":"2025-11-28T14:26:43.000000+00:00","plugin":"meshcore.observer_fw/test","readings":[{"node_id":"0a0a0a0a0a0a0a0a0a0a0a0a0a0a0a0a0a0a0a0a0a0a0a0a0a0a0a0a0a0a0a0a","battery_mv":4038,"source":"poll","reply_hops":0,"method":"status","sampled_at":"2025-11-28T14:26:40.000000+00:00","snr":-6.5,"rssi":-101,"stats":{"uptime_secs":788089,"noise_floor":-116,"last_rssi":-114,"last_snr":1.25,"tx_queue":0,"packets_recv":81234,"packets_sent":20276,"recv_flood":76198,"recv_direct":5012,"sent_flood":19211,"sent_direct":1065,"tx_air_secs":18301,"rx_air_secs":73835,"flood_dups":56298,"direct_dups":36,"recv_errors":28074,"err_events":2},"tag":1764339991,"packet_hash":"A0A1A2A3A4A5A6A7","poll_key":"22fc297792f0b6ffc0bfcfdb7edb0c0aa14e025a365ec0e342e86e3829cb74b6","requested":false}],"sig":"f4cbef22d405b8d9417a46619413d7193679cb0784807090c7dc160c3551cb0ca240f27b45a53f0e422a91a7b808543447a0db9408fa1f0ba39e2ab43dd1470f"}""")
FIRMWARE_POLLKEY = json.loads(r"""{"v":1,"origin":"Bench","origin_id":"2152F8D19B791D24453242E15F2EAB6CB7CFFA7B6A5ED30097960E069881DB12","timestamp":"2025-11-28T14:26:40.000000+00:00","plugin":"meshcore.observer_fw/test","poll_key":"22fc297792f0b6ffc0bfcfdb7edb0c0aa14e025a365ec0e342e86e3829cb74b6","poll_key_sig":"6a99547566335ee9a57506f3c0a8dfff3cd6cac7f71989c8b9ea11ee68d2c0472f3db69db14e6dd97020bbb2042f5794ef2a4d7c20e09ee453ee0f58c3255b06","sig":"9988bd02f81e9ad1ea53e86b66f49f5fa9bcb4490702f246f582289117aa8c6a8373ea5382060dbfc23e4c36cf8c5f956455c714be3f7cb82973651c77daed08"}""")
POLL_KEY = "22fc297792f0b6ffc0bfcfdb7edb0c0aa14e025a365ec0e342e86e3829cb74b6"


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
            ("|" + POLL_KEY + "|" + "0a" * 32 + ":ok:3:1:password:read_only," + "ab" * 32 + ":admin_stop:12:0:own:,"
             + "cd" * 32 + ":ok:0:0:own:guest").encode())
        assert claim_message(LEGACY_CLAIM, 1).endswith(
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
        for field, value in (("state", "no_reply"), ("misses", 2), ("requested", False), ("key", "own"),
                             ("access", "read_write")):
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
        self.assertTrue(m.startswith("corescope-reading/v2|2|2152f8d1"))
        self.assertTrue(m.endswith("|3940|165|92|-87|0|1764339990|1021324354657687|0174018a016700a5||1|"
                                   + POLL_KEY + "|read_only|password"))
        m = reading_message(FIRMWARE_STATUS).decode()
        self.assertIn("|-65|-101|0|1764339991|", m)
        self.assertTrue(m.endswith("uptime_secs=788089|0|" + POLL_KEY + "||"))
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


class VerifyV2AndLegacyTest(unittest.TestCase):
    def test_v1_messages_still_verify_and_say_so(self):
        self.assertIsNone(verify_claim(LEGACY_CLAIM, now=NOW))
        self.assertEqual(1, signed_format(LEGACY_CLAIM))
        for msg in (LEGACY_TELEMETRY, LEGACY_STATUS):
            self.assertIsNone(verify_reading(msg, now=NOW))
            self.assertEqual(1, signed_format(msg))
        for msg in (FIRMWARE_CLAIM, FIRMWARE_TELEMETRY, FIRMWARE_STATUS):
            self.assertEqual(2, signed_format(msg))

    def test_v2_fields_added_to_a_v1_message_are_refused(self):
        for field, value in (("poll_key", POLL_KEY), ("requested", False)):
            c = copy.deepcopy(LEGACY_STATUS)
            c["readings"][0][field] = value
            self.assertEqual("signature does not match", verify_reading(c, now=NOW), field)
        c = copy.deepcopy(LEGACY_STATUS)
        c["readings"][0].update(access="read_only", key="own")
        self.assertEqual("signature does not match", verify_reading(c, now=NOW))
        c = copy.deepcopy(LEGACY_CLAIM)
        c["poll_key"] = POLL_KEY
        self.assertEqual("signature does not match", verify_claim(c, now=NOW))
        c = copy.deepcopy(LEGACY_CLAIM)
        c["nodes"][0]["access"] = "read_only"
        self.assertEqual("signature does not match", verify_claim(c, now=NOW))

    def test_poll_key_access_and_key_are_bound(self):
        for field, value in (("poll_key", "ab" * 32), ("access", "guest"), ("key", "own"), ("requested", False)):
            c = copy.deepcopy(FIRMWARE_TELEMETRY)
            c["readings"][0][field] = value
            self.assertEqual("signature does not match", verify_reading(c, now=NOW), field)
        c = copy.deepcopy(FIRMWARE_TELEMETRY)
        del c["readings"][0]["poll_key"]
        self.assertEqual("signature does not match", verify_reading(c, now=NOW))
        c = copy.deepcopy(FIRMWARE_CLAIM)
        c["poll_key"] = "ab" * 32
        self.assertEqual("signature does not match", verify_claim(c, now=NOW))
        c = copy.deepcopy(FIRMWARE_CLAIM)
        del c["poll_key"]
        self.assertEqual("signature does not match", verify_claim(c, now=NOW))

    def test_malformed_v2_fields_are_refused(self):
        bad = ((("access", "admin"), ("key", "own")), (("access", "guest"),), (("key", "own"),),
               (("access", "guest"), ("key", "shared")), (("poll_key", "xyz"),), (("requested", 1),))
        for fields in bad:
            c = copy.deepcopy(FIRMWARE_STATUS)
            c["readings"][0].update(dict(fields))
            self.assertNotIn(verify_reading(c, now=NOW), (None, "signature does not match"), fields)
        c = copy.deepcopy(FIRMWARE_CLAIM)
        c["nodes"][0]["access"] = "admin"
        self.assertIn("access", verify_claim(c, now=NOW))
        c = copy.deepcopy(FIRMWARE_CLAIM)
        del c["nodes"][0]["key"]
        self.assertIn("key", verify_claim(c, now=NOW))

    def test_binding_verifies_with_both_keys(self):
        self.assertIsNone(verify_pollkey(FIRMWARE_POLLKEY, now=NOW))
        self.assertIsNone(verify_message(json.dumps(FIRMWARE_POLLKEY), now=NOW))
        # Retained: an old binding still verifies; one from the future does not.
        self.assertIsNone(verify_pollkey(FIRMWARE_POLLKEY, now=datetime(2027, 1, 1, tzinfo=timezone.utc)))
        self.assertIn("future", verify_pollkey(FIRMWARE_POLLKEY, now=datetime(2025, 11, 28, tzinfo=timezone.utc)))
        self.assertEqual(FIRMWARE_POLLKEY["poll_key"], FIRMWARE_TELEMETRY["readings"][0]["poll_key"])

    def test_binding_needs_both_signatures(self):
        c = copy.deepcopy(FIRMWARE_POLLKEY)
        c["poll_key"] = "ab" * 32
        self.assertEqual("poll_key_sig does not match", verify_pollkey(c, now=NOW))
        c = copy.deepcopy(FIRMWARE_POLLKEY)
        c["poll_key_sig"] = c["sig"]
        self.assertEqual("poll_key_sig does not match", verify_pollkey(c, now=NOW))
        c = copy.deepcopy(FIRMWARE_POLLKEY)
        c["sig"] = c["poll_key_sig"]
        self.assertEqual("signature does not match", verify_pollkey(c, now=NOW))
        c = copy.deepcopy(FIRMWARE_POLLKEY)
        c["timestamp"] = "2025-11-28T14:26:41.000000+00:00"
        self.assertEqual("poll_key_sig does not match", verify_pollkey(c, now=NOW))
        for field in ("sig", "poll_key", "origin_id"):
            c = copy.deepcopy(FIRMWARE_POLLKEY)
            del c[field]
            self.assertEqual(f"missing {field}", verify_pollkey(c, now=NOW))
        c = copy.deepcopy(FIRMWARE_POLLKEY)
        del c["poll_key_sig"]
        self.assertEqual("not a binding", verify_pollkey(c, now=NOW))

    def test_replay_guard_keeps_bindings_apart(self):
        guard = ReplayGuard()
        self.assertIsNone(guard.check(FIRMWARE_POLLKEY))
        self.assertIsNone(guard.check(FIRMWARE_CLAIM))   # same origin and timestamp, other kind
        self.assertIn("not newer", guard.check(copy.deepcopy(FIRMWARE_POLLKEY)))


class VerifyReviewRegressionsTest(unittest.TestCase):
    def test_mixed_envelopes_are_refused_everywhere(self):
        mixed = copy.deepcopy(FIRMWARE_TELEMETRY)
        mixed.update(poll_key=POLL_KEY, poll_key_sig=FIRMWARE_POLLKEY["poll_key_sig"])
        self.assertIsNone(message_kind(mixed))
        self.assertIn("mixes", verify_message(mixed, now=NOW))
        self.assertEqual("not a reading", verify_reading(mixed, now=NOW))
        self.assertEqual("not a binding", verify_pollkey(mixed, now=NOW))
        self.assertIn("mixes", ReplayGuard().check(mixed))
        self.assertIsNone(signed_format(mixed))
        claimish = copy.deepcopy(FIRMWARE_CLAIM)
        claimish["readings"] = FIRMWARE_TELEMETRY["readings"]
        self.assertIn("mixes", verify_message(claimish, now=NOW))
        self.assertEqual("not a claim", verify_claim(claimish, now=NOW))
        binding = copy.deepcopy(FIRMWARE_POLLKEY)
        binding["nodes"] = []
        self.assertIn("mixes", verify_message(binding, now=NOW))
        self.assertEqual(["binding", "reading", "claim"],
                         [message_kind(m) for m in (FIRMWARE_POLLKEY, FIRMWARE_TELEMETRY, FIRMWARE_CLAIM)])

    def test_non_string_access_or_key_is_refused_not_raised(self):
        for field in ("access", "key"):
            for bad in ([], {}, ["guest"], 1, None):
                c = copy.deepcopy(FIRMWARE_TELEMETRY)
                c["readings"][0][field] = bad
                self.assertEqual("access or key is unknown", verify_reading(c, now=NOW), (field, bad))
                self.assertIn("access or key", verify_message(json.dumps(c), now=NOW))
        for field in ("access", "key"):
            c = copy.deepcopy(FIRMWARE_CLAIM)
            c["nodes"][0][field] = []
            self.assertTrue(verify_claim(c, now=NOW).startswith("a node"), field)

    def test_v1_claims_leave_key_unsigned_and_say_so(self):
        c = copy.deepcopy(LEGACY_CLAIM)
        c["nodes"][0]["key"] = "password"   # a relay can change it: v1 never signed it
        self.assertIsNone(verify_claim(c, now=NOW))
        self.assertEqual(1, signed_format(c))
        c = copy.deepcopy(FIRMWARE_CLAIM)
        c["nodes"][0]["key"] = "password"
        self.assertEqual("signature does not match", verify_claim(c, now=NOW))


    def test_claim_version_must_be_an_integer(self):
        text = json.dumps(FIRMWARE_CLAIM).replace('"v": 2,', '"v": 2.0,', 1)
        self.assertIn("v is not 2", verify_message(text, now=NOW))

    def test_precision_is_judged_as_written(self):
        text = json.dumps(FIRMWARE_TELEMETRY, separators=(",", ":"))
        self.assertIsNone(verify_message(text, now=NOW))
        finer = text.replace('"snr":9.2,', '"snr":9.200000000000000000001,', 1)
        self.assertNotEqual(text, finer)
        self.assertIsNotNone(verify_message(finer, now=NOW))


if __name__ == "__main__":
    unittest.main()
