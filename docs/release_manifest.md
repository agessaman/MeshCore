# Observer Release Manifest

Each observer build publishes a `manifest.json` next to its firmware, so other
flashers can find the current files without building them or guessing filenames.

| Channel | URL |
|---|---|
| Production | `https://github.com/agessaman/MeshCore/releases/latest/download/manifest.json` |
| Dev (beta) | `https://github.com/agessaman/MeshCore/releases/download/observer-mqtt-beta-latest/manifest.json` |

```json
{
  "schema": 1,
  "channel": "prod",
  "version": "v1.19.0.4",
  "commit": "<full commit hash>",
  "proxyBase": "https://observer-fw.gessaman.com",
  "targets": {
    "Heltec_v3_repeater_observer_mqtt": {
      "full": { "name": "...-merged.bin", "url": "...", "size": 0, "sha256": "..." },
      "update": { "name": "....bin", "url": "...", "size": 0, "sha256": "..." }
    }
  }
}
```

- `full` is the merged image, written at `0x0`. It includes the bootloader and
  partition table; back up settings first, since a partition change can erase them.
- `update` is the application image alone, written at `0x10000`. Use it only when the
  device already has this target's partition table; it leaves settings in place.
- Either entry can be missing if a build did not produce that image.

Fetch the manifest each time rather than storing firmware URLs. Only the two most
recent builds are kept, so older URLs stop working. Check `sha256` before flashing.

GitHub does not send CORS headers for release files, so a flasher running in a
browser must download firmware from `<proxyBase>/<name>` instead of `url`. The proxy
does not serve `manifest.json`; browser flashers can fetch it from their own server,
or use the feed at `https://observer-fw.gessaman.com/releases`, which lists both
channels.
