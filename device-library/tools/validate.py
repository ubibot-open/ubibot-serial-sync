#!/usr/bin/env python3
# Copyright (C) 2026 UbiBot Co., Ltd.
# SPDX-License-Identifier: LGPL-3.0-only
"""Validate devices.json and its version.json manifest.

Checks what the app would otherwise find out the hard way at runtime:
schema shape, unique ids, decodable payloads, and a manifest that actually
matches the file it advertises. Run by CI on every push and PR.
"""

import base64
import hashlib
import json
import pathlib
import sys

ROOT = pathlib.Path(__file__).resolve().parent.parent

try:
    import jsonschema
except ImportError:  # pragma: no cover - CI installs it
    sys.exit("jsonschema is not installed (pip install jsonschema)")

failures = []


def fail(message):
    failures.append(message)
    print("FAIL: " + message)


def main():
    devices_path = ROOT / "devices.json"
    schema_path = ROOT / "schema" / "devices.schema.json"
    version_path = ROOT / "version.json"

    raw = devices_path.read_bytes()
    doc = json.loads(raw.decode("utf-8"))
    schema = json.loads(schema_path.read_text(encoding="utf-8"))

    try:
        jsonschema.validate(doc, schema)
    except jsonschema.ValidationError as error:
        where = "/".join(str(part) for part in error.absolute_path)
        fail("devices.json: %s%s" % (error.message, (" at " + where) if where else ""))

    # Unique ids: the app addresses rows by index, but duplicate ids make the
    # data ambiguous for everything that exports or compares it.
    model_ids = [model["id"] for model in doc["models"]]
    for duplicate in sorted({model_id for model_id in model_ids if model_ids.count(model_id) > 1}):
        fail("duplicate model id %r" % duplicate)
    for model in doc["models"]:
        ids = [command["id"] for command in model["commands"]]
        for duplicate in sorted({command_id for command_id in ids if ids.count(command_id) > 1}):
            fail("duplicate command id %r in model %s" % (duplicate, model["id"]))

    # Every JSON-protocol payload has to decode to UTF-8 text -- that is what
    # the app slots into the send box.
    for model in doc["models"]:
        for command in model["commands"]:
            encoded = command.get("payloadBase64")
            if encoded is None:
                continue
            try:
                base64.b64decode(encoded, validate=True).decode("utf-8")
            except Exception as error:  # noqa: BLE001 - report whatever went wrong
                fail("%s/%s: payloadBase64 does not decode to UTF-8 (%s)"
                     % (model["id"], command["id"], error))

    if not version_path.exists():
        fail("version.json is missing (run tools/stamp-version.py)")
    else:
        manifest = json.loads(version_path.read_text(encoding="utf-8"))
        expected_sha = hashlib.sha256(raw).hexdigest()
        if manifest.get("sha256") != expected_sha:
            fail("version.json sha256 %r does not match devices.json (%s) -- run tools/stamp-version.py"
                 % (manifest.get("sha256"), expected_sha))
        if manifest.get("version") != doc["version"]:
            fail("version.json version %r != devices.json version %r"
                 % (manifest.get("version"), doc["version"]))
        if manifest.get("modelCount") != len(doc["models"]):
            fail("version.json modelCount is stale")
        command_count = sum(len(model["commands"]) for model in doc["models"])
        if manifest.get("commandCount") != command_count:
            fail("version.json commandCount is stale")
        changelog = manifest.get("changelog") or {}
        if not changelog.get("zh") or not changelog.get("en"):
            fail("version.json needs changelog.zh and changelog.en")

    if failures:
        print("\n%d problem(s)." % len(failures))
        return 1
    print("OK: %s, %d models, %d commands"
          % (doc["version"], len(doc["models"]), sum(len(model["commands"]) for model in doc["models"])))
    return 0


if __name__ == "__main__":
    sys.exit(main())
