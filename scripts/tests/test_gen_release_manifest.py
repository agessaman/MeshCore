import hashlib
import sys
import tempfile
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from gen_release_manifest import build_manifest  # noqa: E402

COMMIT = "c81b45eb5" + "0" * 31


class ReleaseManifestTest(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.dir = Path(tmp.name)

    def add(self, name, data=b"fw"):
        (self.dir / name).write_bytes(data)

    def build(self, version="v1.19.0.21"):
        return build_manifest(self.dir, "dev", version, COMMIT,
                              "https://gh.example/tag/", "https://proxy.example/")

    def test_groups_full_and_update_images(self):
        self.add("Ebyte_EoRa-S3_repeater_observer_mqtt-v1.19.0.21-dev-c81b45e.bin", b"app")
        self.add("Ebyte_EoRa-S3_repeater_observer_mqtt-v1.19.0.21-dev-c81b45e-merged.bin", b"all")
        (self.dir / "Ebyte.partsig").write_text("ignored")
        m = self.build()
        self.assertEqual(list(m["targets"]), ["Ebyte_EoRa-S3_repeater_observer_mqtt"])
        files = m["targets"]["Ebyte_EoRa-S3_repeater_observer_mqtt"]
        self.assertEqual(files["update"]["sha256"], hashlib.sha256(b"app").hexdigest())
        self.assertEqual(files["full"]["size"], 3)
        self.assertEqual(files["full"]["url"], "https://gh.example/tag/" + files["full"]["name"])
        self.assertEqual(m["proxyBase"], "https://proxy.example")

    def test_accepts_production_names(self):
        self.add("Heltec_v3_repeater_observer_mqtt-v1.19.0.4-c81b45e.bin")
        self.assertIn("Heltec_v3_repeater_observer_mqtt", self.build("v1.19.0.4")["targets"])

    def test_rejects_other_builds_and_bad_names(self):
        for name in ("a-v1.19.0.20-dev-c81b45e.bin", "a-v1.19.0.21-dev-def5894.bin", "a.bin"):
            with self.subTest(name):
                self.add(name)
                with self.assertRaises(ValueError):
                    self.build()
                (self.dir / name).unlink()

    def test_rejects_empty_dir(self):
        with self.assertRaises(ValueError):
            self.build()


if __name__ == "__main__":
    unittest.main()
