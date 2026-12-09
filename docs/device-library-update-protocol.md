# Device library distribution protocol

How the device-command library — the list of hardware models and the commands
each one supports — reaches the app after it ships.

The app bundles a copy (`resources/devices.json`) so it works offline from the
first launch. Everything below is about replacing that copy with a newer one
without shipping a new build.

## Why static files, not an API

The library is **public product data**: every model name, command label and
wire payload is already compiled into every binary. Publishing it therefore
leaks nothing that isn't in the installer.

The alternative — serving it from the appcenter backend — meant an
unauthenticated, database-backed HTTP API that anyone could enumerate or
hammer. Moving the data to plain files removes the API entirely: no endpoint
to abuse, no database behind it, no key to embed in a client where anyone can
extract it. Nothing about the library is secret, so nothing needs
authenticating.

What still matters is *integrity*: a tampered or truncated payload must never
be applied. That is what the `sha256` in the manifest is for.

## Where the files live

A separate public data repository, read as plain files — **no GitHub Pages, no
backend, no token**. (Pages is fine but not required; it isn't available on
every plan and an organization can switch it off, so the protocol deliberately
doesn't depend on it.)

| Piece | Value |
|---|---|
| Repository | `ubibot-open/device-library` (public, data only, default branch `main`) |
| URL 1 (primary) | `https://raw.githubusercontent.com/ubibot-open/device-library/main` |
| URL 2 (fallback) | `https://github.com/ubibot-open/device-library/releases/latest/download` |
| Files | `/version.json`, `/devices.json` |

Both URLs serve the same two files. URL 1 is the branch contents, served
directly. URL 2 is a different host chain (`github.com` →
`objects.githubusercontent.com`), which is what keeps the data reachable from
networks where the first host is blocked; the data repository publishes one
release per library version, so `/releases/latest/download/` always resolves to
the newest pair.

The app tries them in order and only falls back when a request fails
(unreachable, DNS blocked, a host that has no such file) — see
`DeviceLibraryUpdateClient::defaultBaseUrls()` in
`src/core/device_library_update_client.cpp`. Only the last failure is reported.

To add their own CDN later, put its base URL first in that list; nothing else
changes. A `.env` `DEVICE_LIBRARY_API_BASE_URL` replaces the whole list, which
is how the app is pointed at the local mock (`server/`) or at a self-hosted
copy.

## The two files

### `version.json` — the manifest

Small on purpose: checking for an update should not download the library.

```json
{
  "version": "lib-2026.12.01",
  "sha256": "5f0c…",
  "publishedAt": "2026-12-01T08:00:00Z",
  "minAppVersion": "0.9.3.1",
  "modelCount": 13,
  "commandCount": 148,
  "changelog": {
    "zh": "新增 WS1 Pro、GS1-AL4G1RS 等 12 个型号",
    "en": "Added 12 models, including WS1 Pro and GS1-AL4G1RS"
  }
}
```

| Field | Used by the client as |
|---|---|
| `version` | compared with the loaded library's version; a newer one means "an update exists" (an older published version is never offered, so a rollback can't downgrade the app) |
| `sha256` | lowercase hex SHA-256 of the exact bytes of `devices.json`; verified before the payload is applied |
| `minAppVersion` | if non-empty and newer than the running app, the update is reported but not offered (the app would not understand the data) |
| `changelog` | shown in the update dialog, `zh` for Chinese UI, `en` otherwise |
| `publishedAt`, `modelCount`, `commandCount` | informational; not used for decisions |

`version` uses the `lib-YYYY.MM.DD[.N]` form — it sorts correctly as plain
text, which is all the client does with it.

### `devices.json` — the library

Identical in shape to the bundled `resources/devices.json`:

```json
{
  "version": "lib-2026.12.01",
  "models": [
    {
      "id": "WS1",
      "protocol": "json",
      "description": { "zh": "…", "en": "…" },
      "serial": { "baudRate": 115200, "dataBits": 8, "parity": "None",
                  "stopBits": 1, "flowControl": "None" },
      "commands": [
        { "id": "read-device-info",
          "group": { "zh": "设备信息", "en": "Device Info" },
          "name": { "zh": "读取设备信息", "en": "Read device info" },
          "type": "query",
          "needsInput": false,
          "payloadBase64": "eyJjb21tYW5kIjoiUmVhZFByb2R1Y3QifQ==" }
      ]
    }
  ]
}
```

- `protocol`: `"json"` (payload is a JSON request object, base64-encoded in
  `payloadBase64`) or `"at"` (plain AT command template in `cmd`, with
  `params[]` for placeholders).
- `type`: `query` / `set` / `action` — descriptive, used for grouping.
- Text fields are `{ "zh": …, "en": … }`; other interface languages fall back
  to English for now, so both are required.
- Bump `version` **in this file** when publishing; the manifest copies it.

`device-library/schema/devices.schema.json` in the app repository — and the
copy in the data repository — is the machine-checked form of all of the above.

## What the app does

1. **Check** (`AppController::checkForLibraryUpdate`, from Settings → Check
   for updates): `GET {base}/version.json`. Any of the base URLs, in order.
2. **Compare**: a `version` that sorts higher than the loaded one (and
   `minAppVersion` satisfied) → offer "Download and apply".
3. **Download** (`downloadLibraryUpdate`): `GET {base}/devices.json`.
4. **Verify**: SHA-256 of the body must equal the manifest's `sha256` (a
   self-hosted server may instead send `X-Content-SHA256`; when neither is
   present the download is applied unverified — the published site always
   sends one).
5. **Apply**: `DeviceLibrary::loadFromJsonText()`; on success the raw bytes
   are cached in `QSettings` (`library/cachedJson`) and used on the next
   launch; the "Command library" panel refreshes immediately.

Failures never touch the current library: the dialog shows the error, the
bundled or previously cached copy stays in use.

Two ordinary failure modes worth knowing:

- **Version mismatch between the two files** — a CDN serving `version.json`
  and `devices.json` from different publish generations makes the hash fail
  with "checksum mismatch … may be incomplete or stale. Please try again."
  Trying again is the fix; the publish flow below avoids it by writing both
  files in one commit.
- **Unreachable mirror** — the fallback URL is tried automatically, so this
  only surfaces when *both* hosts fail.

## Publishing

Everything lives in the data repository:

```
devices.json                        the library (source of truth)
version.json                        generated from it
schema/devices.schema.json          shape check for devices.json
tools/stamp-version.py              regenerates version.json (sha256, counts)
tools/validate.py                   CI check: schema + cross-file consistency
.github/workflows/validate.yml      validate on every push/PR; publish a release on main
.gitattributes                      forces LF, so the served bytes match the hash
```

1. Edit `devices.json` — add models/commands, bump its `version`.
2. Run `python tools/stamp-version.py --changelog-zh "…" --changelog-en "…"`
   (add `--min-app-version` if the data needs a newer app). It never rewrites
   `devices.json`, so the hash it records is the hash of the committed bytes.
3. Commit both files **together** and push/merge to `main`. CI validates, then
   publishes a release tagged with the library version and attaches both
   files to it — that release is what URL 2 resolves to. URL 1 sees the commit
   immediately; release propagation is a few seconds. Pushing the same version
   again replaces the two assets instead of failing.

Reviewing changes as PRs is the intended workflow: the JSON is the whole
surface, and `validate.py` catches the mistakes that matter (unknown fields,
duplicate ids, a JSON-protocol command without a payload, a stale `sha256`).

## Trying it locally

```
cd server && go run .          # serves the same two files on :8980
echo DEVICE_LIBRARY_API_BASE_URL=http://127.0.0.1:8980 >> .env
```

`server/data/devices.json` ships with a version newer than the bundled one, so
"update available" appears immediately. Editing the file and clicking "Check
for updates" again shows the new state — no restart.

## Threat model, briefly

| Concern | Handled by |
|---|---|
| Someone scrapes the data | It is public product data; nothing to protect |
| Someone hammers the host | Static CDN, no backend, no database |
| Tampered or truncated payload | SHA-256 in the manifest, verified before apply |
| CDN serving a half-published state | Both files written in one commit; hash mismatch refuses the payload |
| A malicious commit to the data repo | PR review + CI; optional next step is signing the manifest with a key held outside CI (not implemented) |
| Old app fed data it can't parse | `minAppVersion` gates the update |
