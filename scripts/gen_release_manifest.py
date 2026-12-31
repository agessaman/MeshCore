#!/usr/bin/env python3
"""Write manifest.json for a rolling observer release.

Third-party flashers fetch this one fixed-name asset to find the current
build's versioned files. See docs/release_manifest.md for the format.
"""

import argparse
import hashlib
import json
import re
import sys
from pathlib import Path

# <env>-v1.19.0.4[-dev]-<short hash>[-merged].bin
ASSET_RE = re.compile(
    r"^(?P<env>.+)-(?P<version>v\d+\.\d+\.\d+(?:\.\d+)?)(?:-[a-z]+)?"
    r"-(?P<hash>[0-9a-f]{7,40})(?P<merged>-merged)?\.bin$"
)


def build_manifest(bin_dir, channel, version, commit, base_url, proxy_url):
    base_url = base_url.rstrip("/")
    targets = {}
    for path in sorted(Path(bin_dir).glob("*.bin")):
        m = ASSET_RE.match(path.name)
        if not m:
            raise ValueError(f"unrecognized firmware filename: {path.name}")
        if m["version"] != version or not commit.startswith(m["hash"]):
            raise ValueError(f"{path.name} is not from build {version} ({commit})")
        data = path.read_bytes()
        targets.setdefault(m["env"], {})["full" if m["merged"] else "update"] = {
            "name": path.name,
            "url": f"{base_url}/{path.name}",
            "size": len(data),
            "sha256": hashlib.sha256(data).hexdigest(),
        }
    if not targets:
        raise ValueError(f"no firmware found in {bin_dir}")
    for env, files in targets.items():
        for kind in ("full", "update"):
            if kind not in files:
                print(f"WARNING: {env} has no {kind} image", file=sys.stderr)
    return {
        "schema": 1,
        "channel": channel,
        "version": version,
        "commit": commit,
        "proxyBase": proxy_url.rstrip("/"),
        "targets": targets,
    }


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--bin-dir", required=True)
    ap.add_argument("--channel", required=True)
    ap.add_argument("--version", required=True, help="e.g. v1.19.0.4")
    ap.add_argument("--commit", required=True, help="full commit hash")
    ap.add_argument("--base-url", required=True, help="release download URL prefix")
    ap.add_argument("--proxy-url", required=True, help="CORS-enabled download prefix")
    ap.add_argument("--out", required=True)
    args = ap.parse_args()
    try:
        manifest = build_manifest(args.bin_dir, args.channel, args.version,
                                  args.commit, args.base_url, args.proxy_url)
    except ValueError as e:
        sys.exit(f"ERROR: {e}")
    Path(args.out).write_text(json.dumps(manifest, indent=2) + "\n")
    print(f"{args.out}: {args.version}, {len(manifest['targets'])} targets")


if __name__ == "__main__":
    main()
