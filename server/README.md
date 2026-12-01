# Device Command Library · Mock Server

A stand-in for the **static publishing site** the app reads — the same two
files, at the same paths, with no backend and no authentication. Data is read
straight from `data/devices.json` + `data/meta.json` on every request, so
after editing them you can just click "Check for updates" in the app; no
restart, no rebuild, no database.

Why a static site instead of an API: the library is public by design (it also
ships inside every app build), and a plain file has no business endpoint to
abuse. See
[docs/device-library-update-protocol.md](../docs/device-library-update-protocol.md)
for the hosting layout and the security rationale.

## Run

```bash
cd server
go run . -addr :8980
```

(`-addr`/`-data` are optional flags, defaulting to `:8980` and `./data`.)

## Connecting the client

Create a `.env` in the repo root (gitignored, won't be committed — see
[.env.example](../.env.example)):

```
DEVICE_LIBRARY_API_BASE_URL=http://127.0.0.1:8980
DEVICE_LIBRARY_API_KEY=
```

Put it next to the packaged build (`deploy/UbiBotSerialAssistant/.env`) or in
the project's current working directory during development. With no `.env` at
all the app uses the published raw.githubusercontent + release-asset URLs compiled into
`DeviceLibraryUpdateClient::defaultBaseUrls()`, which is what a release build
does.

## Data files

- `data/devices.json` — same schema as
  [resources/devices.json](../resources/devices.json) (see `DeviceLibrary` /
  `DeviceModel` in [src/core/device_library.h](../src/core/device_library.h)).
  Served byte-for-byte; the copy in this repo has `version` bumped to
  `lib-2026.08.25` (newer than the `lib-2026.08.12` baked into the client at
  build time) plus an extra `reboot` command, so "update available" shows up
  right away.
- `data/meta.json` — the manifest fields `devices.json` doesn't carry:
  `publishedAt`, `minAppVersion`, `changelog` (localized release notes).
  Missing fields just come back empty.

## The two files

- `GET /version.json` — manifest:
  `version`, `sha256` (of the exact `/devices.json` body), `publishedAt`,
  `minAppVersion`, `modelCount`, `commandCount`, `changelog`.
- `GET /devices.json` — the full `{version, models[...]}` document, plus an
  `X-Content-SHA256` header. The app verifies the body against the manifest's
  `sha256` (or this header, when a self-hosted server sends one) before
  applying it.

For the fields the client consumes, the fallback between base URLs and the
error handling, see
[src/core/device_library_update_client.h](../src/core/device_library_update_client.h).
