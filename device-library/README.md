# UbiBot device command library

The data behind **UbiBot Serial Assistant**'s "Device commands" panel: which
hardware models exist and which commands each one supports.

The app ships a snapshot of this file compiled in (`resources/devices.json` in
[ubibot-open/ubibot-serial-sync](https://github.com/ubibot-open/ubibot-serial-sync)),
so it works offline from the first launch. This repository is where that
snapshot gets updated: **Settings → Check for updates** in the app fetches
`version.json` here, and `devices.json` if there is something newer.

Nothing here is secret — it is product data, and a copy already ships inside
every installer. That is why it is served as plain static files rather than
from an authenticated API. See the app repository's
[docs/device-library-update-protocol.md](https://github.com/ubibot-open/ubibot-serial-sync/blob/master/docs/device-library-update-protocol.md)
for the full contract and the security reasoning.

## Published at

The app compiles in two base URLs and tries them in order, so **no GitHub
Pages site is involved** (Pages is not available on every plan, and this
doesn't need it):

| # | URL | How it is served |
|---|---|---|
| 1 | `https://raw.githubusercontent.com/ubibot-open/device-library/main` | the branch contents, directly |
| 2 | `https://github.com/ubibot-open/device-library/releases/latest/download` | the asset of the same name from the newest release (published by this repo's workflow) |

Both expose the same two files:

- **`/version.json`** — manifest: `version`, `sha256` (of `devices.json`),
  `publishedAt`, `minAppVersion`, `modelCount`, `commandCount`, `changelog`.
- **`/devices.json`** — the library itself.

## Layout

```
devices.json                  the library — source of truth, including its own version
version.json                  generated: manifest + SHA-256 of devices.json
schema/devices.schema.json    machine-checked shape of devices.json
tools/stamp-version.py        regenerates version.json after editing devices.json
tools/validate.py             schema + cross-file consistency checks (CI)
.github/workflows/validate.yml   runs validate.py on every push and PR
.gitattributes                pins LF, so the served bytes match the recorded hash
.nojekyll                     serve the files as-is, no Jekyll processing
```

## Adding or changing devices

1. Edit `devices.json`:
   - every text field is `{ "zh": …, "en": … }` (both required — other
     interface languages fall back to English),
   - `protocol` is `"json"` (payload in `payloadBase64`) or `"at"` (template in
     `cmd`),
   - bump `version` (`lib-YYYY.MM.DD`, or `.N` for a second publish in a day).
2. Regenerate the manifest:

   ```bash
   python tools/stamp-version.py \
     --changelog-zh "新增 WS1 Pro、GS1 等 12 个型号" \
     --changelog-en "Added 12 models, including WS1 Pro and GS1"
   ```

   Add `--min-app-version 0.9.3.1` if the data relies on something newer than
   the currently released app understands: older builds will then be told an
   update exists but not offered it.

3. Commit **both files together** and push (or open a PR — CI runs
   `tools/validate.py` either way). On `main`, the workflow then publishes a
   release tagged with the library version, with `version.json` and
   `devices.json` attached — that release is what URL 2 above resolves to.
   Pushing the same version again just replaces those two assets.

   The publish job asks for `contents: write` itself; if the organisation
   restricts the default `GITHUB_TOKEN` (Settings → Actions → General →
   Workflow permissions), that block is not enough and the job fails with a
   403 — allow write access there, or switch Workflow permissions to
   "Read and write".

Bumping the version *after* stamping leaves the manifest stale; `validate.py`
fails on that, on a hash mismatch, and on the usual data mistakes (duplicate
ids, a JSON command without a payload, a `payloadBase64` that isn't UTF-8).

## Adding another host (China-friendly)

The app tries its compiled-in URLs in order, so a Gitee mirror or an own
CDN/object storage can be prepended in
`DeviceLibraryUpdateClient::defaultBaseUrls()`
(`src/core/device_library_update_client.cpp` in the app repository) — one
line, no protocol change. A Gitee copy of this repository is reachable as
`https://gitee.com/<owner>/<repo>/raw/<branch>` with the same two file names,
which is worth doing if `raw.githubusercontent.com` proves unreliable for your
users (it was unreachable from at least one network we tested from).

## Trying a change before publishing

The app repository's `server/` directory runs a local mock that serves these
same two files from its own `data/` copy (with a version deliberately newer
than the bundled one), so "update available" appears immediately:

```bash
cd server && go run .
# then point the app at it: DEVICE_LIBRARY_API_BASE_URL=http://127.0.0.1:8980
```
