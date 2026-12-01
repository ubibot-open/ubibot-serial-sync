#!/usr/bin/env python3
# Copyright (C) 2026 UbiBot Co., Ltd.
# SPDX-License-Identifier: LGPL-3.0-only
"""Regenerate version.json from devices.json.

`devices.json` is the source of truth, including its own `version`; this script
never rewrites it, so the SHA-256 it records is the hash of the exact bytes
that get committed and served.
"""

import argparse
import datetime
import hashlib
import json
import pathlib
import sys

ROOT = pathlib.Path(__file__).resolve().parent.parent


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--changelog-zh", required=True, help="release notes, Chinese")
    parser.add_argument("--changelog-en", required=True, help="release notes, English")
    parser.add_argument(
        "--min-app-version",
        default="",
        help="lowest app version allowed to apply this library (empty = no minimum)",
    )
    parser.add_argument(
        "--published-at",
        default=None,
        help="ISO-8601 timestamp; default: now (UTC)",
    )
    args = parser.parse_args()

    devices_path = ROOT / "devices.json"
    raw = devices_path.read_bytes()
    doc = json.loads(raw.decode("utf-8"))

    command_count = sum(len(model["commands"]) for model in doc["models"])
    manifest = {
        "version": doc["version"],
        "sha256": hashlib.sha256(raw).hexdigest(),
        "publishedAt": args.published_at
        or datetime.datetime.now(datetime.timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ"),
        "minAppVersion": args.min_app_version,
        "modelCount": len(doc["models"]),
        "commandCount": command_count,
        "changelog": {"zh": args.changelog_zh, "en": args.changelog_en},
    }

    (ROOT / "version.json").write_text(
        json.dumps(manifest, ensure_ascii=False, indent=2) + "\n",
        encoding="utf-8",
        newline="\n",
    )
    print(
        "version.json: %s, %d models, %d commands, sha256 %s..."
        % (manifest["version"], manifest["modelCount"], command_count, manifest["sha256"][:12])
    )
    return 0


if __name__ == "__main__":
    sys.exit(main())
