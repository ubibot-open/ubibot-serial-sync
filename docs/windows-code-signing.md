# Windows code signing (Azure Artifact Signing)

The Windows release packages are Authenticode-signed with **Azure Artifact
Signing** (the service Microsoft renamed from "Trusted Signing" in January
2026), so Windows shows a verified publisher instead of "unknown publisher"
when the app or the installer starts.

Signing runs in `.github/workflows/release.yml`'s `build-windows` job through
[`azure/artifact-signing-action`](https://github.com/Azure/artifact-signing-action);
everything here is Windows-only, the macOS and Linux packages are unaffected.

## What gets signed

1. `deploy\UbiBotSerialAssistant\UbiBotSerialAssistant.exe`, after the deploy
   folder is assembled and verified, but **before** the installer and the
   portable `.zip` are built -- so the same signed binary ships in both.
2. `UbiBotSerialAssistant-<version>-windows-x64-setup.exe`, after Inno Setup
   compiles it.
3. The stable-name `UbiBotSerialAssistant-windows-x64-setup.exe` is copied
   from the signed installer *after* signing, so it carries the same
   signature. The stable-name `.zip` contains the same signed app exe.

Not signed here: the Qt DLLs and the MSVC runtime bundled next to the exe
(they already carry their vendors' signatures), the uninstaller Inno Setup
generates at install time, and the macOS/Linux packages.

The workflow verifies every signed file with `Get-AuthenticodeSignature`
before uploading, so a broken chain or a missing timestamp fails the build
instead of shipping silently.

## Azure side (one-time)

- An **Artifact Signing** account with a **Public Trust** certificate profile
  (public trust is what makes the signature trusted by ordinary Windows
  machines; the "Test" profile is only trusted on machines that installed the
  test root).
- An Entra ID app registration named `ubibot-github-signing`:
  - Application (client) ID: `34d40bea-1bd5-4b1a-9fc2-f8dd9b978cf4`
  - Directory (tenant) ID: `ded65131-5595-498e-b8cc-9c738e970726`
  - A client secret (the portal shows it expiring `03/12/2028` -- set a
    calendar reminder and rotate it before then).
- The app (its service principal) needs the **Artifact Signing Certificate
  Profile Signer** role on the signing account (or on the resource group /
  subscription holding it).

## GitHub configuration

Repository → Settings → Secrets and variables → Actions. The three
variables live on the `sign` environment (Settings → Environments → sign),
which the `build-windows` job declares as `environment: sign`; repository
level variables would work too, an environment just keeps release-signing
configuration out of unrelated workflows. The secrets can stay at repository
level:

| Kind | Name | Value |
|---|---|---|
| Secret | `AZURE_TENANT_ID` | `ded65131-5595-498e-b8cc-9c738e970726` |
| Secret | `AZURE_CLIENT_ID` | `34d40bea-1bd5-4b1a-9fc2-f8dd9b978cf4` |
| Secret | `AZURE_CLIENT_SECRET` | the client secret **value** (never commit it) |
| Variable | `AZURE_SIGNING_ENDPOINT` | the account's regional endpoint, see below |
| Variable | `AZURE_SIGNING_ACCOUNT` | the Artifact Signing account name |
| Variable | `AZURE_SIGNING_CERT_PROFILE` | the certificate profile name |

The endpoint must match the region the signing account was created in
(a mismatch typically surfaces as `403` / a `SignerSign()` failure):

| Region | Endpoint |
|---|---|
| East US | `https://eus.codesigning.azure.net/` |
| West US 2 | `https://wus2.codesigning.azure.net/` |
| West US 3 | `https://wus3.codesigning.azure.net/` |
| West Central US | `https://wcus.codesigning.azure.net/` |
| West Europe | `https://weu.codesigning.azure.net/` |
| North Europe | `https://neu.codesigning.azure.net/` |

## Behavior when signing is not configured

The `build-windows` job resolves `SIGNING_ENABLED` from
`secrets.AZURE_CLIENT_SECRET != ''`. Without the secret (forks, or a manual
test run that doesn't set it) the signing steps are skipped, the job emits a
warning, and the packages are uploaded **unsigned** -- the rest of the build
still works.

## Verifying a download

```powershell
Get-AuthenticodeSignature .\UbiBotSerialAssistant-windows-x64-setup.exe |
  Format-List Status, StatusMessage, SignerCertificate
# or, with the Windows SDK on PATH:
signtool verify /pa /v .\UbiBotSerialAssistant-windows-x64-setup.exe
```

`Status` must be `Valid` and the signer certificate should name UbiBot. The
signature includes an RFC 3161 timestamp from `timestamp.acs.microsoft.com`,
so it stays valid after the short-lived signing certificate expires.

## Notes

- A signature is not the same as SmartScreen reputation: a freshly signed
  binary can still get the "Windows protected your PC" prompt until
  reputation builds up. Signing with the same certificate consistently is
  what makes that reputation accumulate.
- The workflow authenticates with the client secret (`azure-tenant-id` /
  `azure-client-id` / `azure-client-secret` inputs). Microsoft recommends
  OIDC federated credentials instead -- no secret to expire. Moving to that
  later only means adding `permissions: id-token: write`, an `azure/login`
  step (or the action's federated-token inputs) and a federated credential
  on the same app registration; no other workflow changes.
- The action currently only supports Windows runners (`windows-2022` /
  `windows-2025`), which is what `windows-latest` resolves to.
