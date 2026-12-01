#!/usr/bin/env python3
# Copyright (C) 2026 UbiBot Co., Ltd.
# SPDX-License-Identifier: LGPL-3.0-only
"""Mirror a GitHub Release (and its assets) to a Gitee release.

Gitee's free plan has no hosted CI, so the packages are built once on GitHub
Actions and copied to Gitee afterwards. This script is used by

  * .github/workflows/release.yml    -- automatically, after every v* tag's
                                        GitHub Release is published, and
  * .github/workflows/sync-gitee.yml -- manually, to backfill a release that
                                        was published before this existed.

It only creates/updates a *release* and uploads its assets. It never pushes
code or tags to the Gitee repository: that repository is a separately
maintained Chinese edition (different commits and a Chinese README), so
touching its branches from here would be destructive. See
docs/gitee-release-mirror.md.

Usage
-----
    # Mirror the latest GitHub release (downloads its assets itself):
    GITEE_TOKEN=... python3 scripts/sync_gitee_release.py

    # Mirror a specific tag:
    GITEE_TOKEN=... python3 scripts/sync_gitee_release.py --tag v0.9.3.1

    # Show what would happen, without creating or uploading anything:
    python3 scripts/sync_gitee_release.py --tag v0.9.3.1 --dry-run

    # Use files that are already on disk (the release workflow's dist/):
    GITEE_TOKEN=... python3 scripts/sync_gitee_release.py --tag v0.9.3.1 \
        --assets-dir dist

    # Re-upload assets that already exist, and overwrite the description:
    GITEE_TOKEN=... python3 scripts/sync_gitee_release.py --tag v0.9.3.1 \
        --replace --update-body

Environment
-----------
    GITEE_TOKEN   Required unless --dry-run. A Gitee personal access token
                  (设置 -> 私人令牌) for an account that can write to the
                  target repository. The "projects" scope is enough.
    GITHUB_TOKEN  Optional. Avoids GitHub's 60 requests/hour unauthenticated
                  API limit; the release assets themselves are public and are
                  downloaded without it.

Exit status is 0 only when every selected asset is present on Gitee with the
expected size afterwards. Re-running is safe: existing assets are skipped
unless --replace is given.
"""

from __future__ import annotations

import argparse
import json
import os
import shutil
import subprocess
import sys
import tempfile
import time
import urllib.error
import urllib.parse
import urllib.request
from pathlib import Path

GITEE_API = "https://gitee.com/api/v5"
GITHUB_API = "https://api.github.com"

DEFAULT_GITEE_OWNER = "ubibot-open"
DEFAULT_GITEE_REPO = "ubibot-serial-sync"
DEFAULT_GITHUB_OWNER = "ubibot-open"
DEFAULT_GITHUB_REPO = "ubibot-serial-sync"


class SyncError(RuntimeError):
    """A failure the caller should report and exit non-zero for."""


def log(message: str = "") -> None:
    print(message, flush=True)


def _decode(raw: bytes):
    if not raw:
        return None
    try:
        return json.loads(raw.decode("utf-8"))
    except (UnicodeDecodeError, json.JSONDecodeError):
        return raw.decode("utf-8", "replace")


def _request(method, url, *, token_header=None, token=None, form=None, label=None,
             timeout=60, retries=3):
    """Perform one API request, retrying transient failures.

    `label` (never the URL) is what gets logged, because Gitee GET URLs carry
    the access token as a query parameter and must not end up in CI logs.
    """
    headers = {"Accept": "application/json", "User-Agent": "ubibot-gitee-release-sync"}
    if token_header and token:
        headers[token_header] = token

    data = None
    if form is not None:
        data = urllib.parse.urlencode(form).encode("utf-8")
        headers["Content-Type"] = "application/x-www-form-urlencoded"

    what = label or method
    last_error = None
    for attempt in range(1, retries + 1):
        request = urllib.request.Request(url, data=data, headers=headers, method=method)
        try:
            with urllib.request.urlopen(request, timeout=timeout) as response:
                return response.status, _decode(response.read())
        except urllib.error.HTTPError as error:
            payload = _decode(error.read())
            if error.code in (429, 500, 502, 503, 504) and attempt < retries:
                delay = 5 * attempt
                log(f"  {what} -> HTTP {error.code}, retrying in {delay}s "
                    f"({attempt}/{retries})")
                time.sleep(delay)
                continue
            return error.code, payload
        except (urllib.error.URLError, TimeoutError) as error:
            last_error = error
            if attempt < retries:
                delay = 5 * attempt
                log(f"  {what} -> {error}, retrying in {delay}s ({attempt}/{retries})")
                time.sleep(delay)
                continue

    raise SyncError(f"{what} failed: {last_error}")


# --- Gitee -----------------------------------------------------------------

def gitee_get(path, params=None, token=None):
    query = dict(params or {})
    if token:
        query["access_token"] = token
    url = f"{GITEE_API}{path}"
    if query:
        url += "?" + urllib.parse.urlencode(query)
    return _request("GET", url, label=f"GET {path}")


def gitee_form(path, form, *, method="POST", token=None):
    body = dict(form)
    if token:
        body["access_token"] = token
    return _request(method, f"{GITEE_API}{path}", form=body, label=f"{method} {path}")


def gitee_delete(path, token):
    query = urllib.parse.urlencode({"access_token": token})
    return _request("DELETE", f"{GITEE_API}{path}?{query}", label=f"DELETE {path}")


def get_gitee_release(owner, repo, tag, token):
    status, data = gitee_get(
        f"/repos/{owner}/{repo}/releases/tags/{urllib.parse.quote(tag)}", token=token)
    if status == 200:
        # Gitee answers a missing tag with 200 and a JSON body of `null`
        # (rather than 404), so "not a release object" means "doesn't exist".
        if isinstance(data, dict) and "id" in data:
            return data
        return None
    if status == 404:
        return None
    raise SyncError(f"Gitee release lookup failed (HTTP {status}): {data}")


def get_gitee_tag_sha(owner, repo, tag, token):
    status, data = gitee_get(f"/repos/{owner}/{repo}/tags",
                             {"per_page": 100}, token=token)
    if status == 200 and isinstance(data, list):
        for entry in data:
            if entry.get("name") == tag:
                return (entry.get("commit") or {}).get("sha")
    return None


def create_gitee_release(owner, repo, tag, name, body, target_commitish, token):
    status, data = gitee_form(
        f"/repos/{owner}/{repo}/releases",
        {
            "tag_name": tag,
            "name": name,
            "body": body,
            "target_commitish": target_commitish,
        },
        token=token,
    )
    if status not in (200, 201) or not isinstance(data, dict) or "id" not in data:
        raise SyncError(f"Gitee release creation failed (HTTP {status}): {data}")
    return data


def update_gitee_release(owner, repo, release_id, tag, name, body, token):
    status, data = gitee_form(
        f"/repos/{owner}/{repo}/releases/{release_id}",
        {"tag_name": tag, "name": name, "body": body},
        method="PATCH",
        token=token,
    )
    if status not in (200, 201):
        raise SyncError(f"Gitee release update failed (HTTP {status}): {data}")
    return data


def list_attach_files(owner, repo, release_id, token):
    files = []
    page = 1
    while True:
        status, data = gitee_get(
            f"/repos/{owner}/{repo}/releases/{release_id}/attach_files",
            {"page": page, "per_page": 100},
            token=token,
        )
        if status != 200:
            raise SyncError(f"Gitee attachment listing failed (HTTP {status}): {data}")
        if not isinstance(data, list) or not data:
            break
        files.extend(data)
        if len(data) < 100:
            break
        page += 1
    return files


def delete_attach_file(owner, repo, release_id, attach_file_id, token):
    status, data = gitee_delete(
        f"/repos/{owner}/{repo}/releases/{release_id}/attach_files/{attach_file_id}",
        token,
    )
    if status not in (200, 204):
        raise SyncError(f"Gitee attachment delete failed (HTTP {status}): {data}")


def upload_attach_file(owner, repo, release_id, path: Path, token):
    """Upload one asset with curl, which handles large multipart bodies and
    shows useful progress/error output without a third-party Python package.
    """
    if shutil.which("curl") is None:
        raise SyncError("curl is required but was not found on PATH")

    url = f"{GITEE_API}/repos/{owner}/{repo}/releases/{release_id}/attach_files"
    # as_posix() so a Windows path's backslashes are not read as curl -F escapes.
    file_arg = f"file=@{path.resolve().as_posix()}"
    command = [
        "curl", "-sS",
        "--retry", "3", "--retry-delay", "5",
        "--connect-timeout", "30", "--max-time", "1800",
        "-w", "\n%{http_code}",
        "-F", f"access_token={token}",
        "-F", file_arg,
        url,
    ]
    completed = subprocess.run(command, capture_output=True, text=True,
                               encoding="utf-8", errors="replace")
    body, _, status_text = completed.stdout.rpartition("\n")
    status_text = status_text.strip()

    if completed.returncode != 0:
        raise SyncError(
            f"uploading {path.name} failed: curl exit {completed.returncode}: "
            f"{(completed.stderr or body).strip()[:500]}")
    if not status_text.startswith("2"):
        raise SyncError(
            f"uploading {path.name} failed (HTTP {status_text or '?'}): {body.strip()[:500]}")

    try:
        data = json.loads(body)
    except json.JSONDecodeError:
        raise SyncError(f"uploading {path.name} returned non-JSON: {body[:300]}")
    if not isinstance(data, dict) or "id" not in data:
        raise SyncError(f"uploading {path.name} was rejected: {body[:500]}")
    return data


# --- GitHub ----------------------------------------------------------------

def get_github_release(owner, repo, tag, token):
    if tag:
        path = f"/repos/{owner}/{repo}/releases/tags/{urllib.parse.quote(tag)}"
    else:
        path = f"/repos/{owner}/{repo}/releases/latest"
    status, data = _request(
        "GET", f"{GITHUB_API}{path}",
        token_header="Authorization",
        token=f"Bearer {token}" if token else None,
        label=f"GET {path}",
    )
    if status != 200 or not isinstance(data, dict):
        raise SyncError(f"GitHub release lookup failed (HTTP {status}): {data}")
    return data


def download(url, destination: Path, expected_size: int):
    command = [
        "curl", "-L", "-sS",
        "--retry", "3", "--retry-delay", "5",
        "--connect-timeout", "30", "--max-time", "1800",
        "-o", str(destination), url,
    ]
    completed = subprocess.run(command, capture_output=True, text=True,
                               encoding="utf-8", errors="replace")
    if completed.returncode != 0:
        raise SyncError(
            f"downloading {destination.name} failed: curl exit "
            f"{completed.returncode}: {completed.stderr.strip()[:500]}")
    actual = destination.stat().st_size
    if actual != expected_size:
        raise SyncError(
            f"downloading {destination.name} produced {actual} bytes, "
            f"expected {expected_size}")


# --- Orchestration ---------------------------------------------------------

def select_assets(assets, mode, tag):
    if mode == "versioned":
        version = tag[1:] if tag.startswith("v") else tag
        assets = [a for a in assets if version in a.get("name", "")]
    return assets


def resolve_body(args, tag, github_release):
    if args.body_file:
        return Path(args.body_file).read_text(encoding="utf-8"), args.body_file
    for candidate in (Path("docs/release-notes") / f"{tag}.zh.md",
                      Path("docs/release-notes") / f"{tag}.md"):
        if candidate.exists():
            return candidate.read_text(encoding="utf-8"), str(candidate)
    if args.body:
        return args.body, "--body"
    body = (github_release or {}).get("body") or ""
    if body.strip():
        return body, "GitHub release body"
    return f"UbiBot 串口助手 {tag} 发布。\n", "default"


def prepare_local_assets(args, github_release, tag):
    """Return [(asset, local_path)] for every selected GitHub asset."""
    assets = select_assets(github_release.get("assets") or [], args.assets, tag)
    if not assets:
        raise SyncError(f"GitHub release {tag} has no assets matching "
                        f"--assets {args.assets}")

    if args.assets_dir:
        pairs = []
        for asset in assets:
            path = Path(args.assets_dir) / asset["name"]
            if not path.exists():
                raise SyncError(f"missing local asset: {path}")
            pairs.append((asset, path))
        return pairs, None

    workdir = Path(tempfile.mkdtemp(prefix="gitee-release-"))
    pairs = []
    try:
        for asset in assets:
            destination = workdir / asset["name"]
            log(f"Downloading {asset['name']} ({asset['size']} bytes) ...")
            download(asset["browser_download_url"], destination, asset["size"])
            pairs.append((asset, destination))
    except Exception:
        shutil.rmtree(workdir, ignore_errors=True)
        raise
    return pairs, workdir


def run(args):
    token = args.gitee_token or os.environ.get("GITEE_TOKEN", "")
    github_token = os.environ.get("GITHUB_TOKEN", "")

    if not args.dry_run and not token:
        raise SyncError("GITEE_TOKEN is not set (or pass --gitee-token). "
                        "See docs/gitee-release-mirror.md.")

    github_release = get_github_release(args.github_owner, args.github_repo,
                                        args.tag, github_token)
    tag = args.tag or github_release["tag_name"]
    body, body_source = resolve_body(args, tag, github_release)

    log(f"GitHub release: {tag} ({len(github_release.get('assets') or [])} assets)")
    log(f"Release body:   {body_source}")

    if args.dry_run and not args.assets_dir:
        # A dry run only needs the metadata -- downloading ~145 MB just to
        # print a plan would be pointless.
        selected = select_assets(github_release.get("assets") or [],
                                 args.assets, tag)
        if not selected:
            raise SyncError(f"GitHub release {tag} has no assets matching "
                            f"--assets {args.assets}")
        pairs, workdir = [(asset, None) for asset in selected], None
    else:
        pairs, workdir = prepare_local_assets(args, github_release, tag)

    try:
        for asset, path in pairs:
            size = path.stat().st_size if path is not None else asset["size"]
            log(f"  - {asset['name']} ({size} bytes)")

        existing = get_gitee_release(args.gitee_owner, args.gitee_repo, tag, token)
        target_commitish = args.target_commitish
        if existing is None and not target_commitish:
            target_commitish = get_gitee_tag_sha(
                args.gitee_owner, args.gitee_repo, tag, token) or "master"

        if existing is None:
            log(f"Gitee release:  missing -> would create at {target_commitish}")
            existing_names = set()
        else:
            log(f"Gitee release:  exists (id {existing.get('id')})")
            existing_names = {f.get("name") for f in list_attach_files(
                args.gitee_owner, args.gitee_repo, existing["id"], token)}

        to_upload = []
        to_replace = []
        for asset, path in pairs:
            if asset["name"] not in existing_names:
                to_upload.append((asset, path))
            elif args.replace:
                to_replace.append((asset, path))
            # else: already present and --replace was not given -> skip.

        if args.dry_run:
            if existing is None:
                log(f"DRY RUN: would create Gitee release {tag} and upload "
                    f"{len(pairs)} asset(s).")
            else:
                log(f"DRY RUN: would upload {len(to_upload)} new asset(s), "
                    f"replace {len(to_replace)} existing asset(s), "
                    f"skip {len(pairs) - len(to_upload) - len(to_replace)}.")
            return 0

        if existing is None:
            existing = create_gitee_release(
                args.gitee_owner, args.gitee_repo, tag, tag, body,
                target_commitish, token)
            log(f"Created Gitee release {tag} (id {existing['id']}).")
            # Gitee's download URLs are keyed by tag, so a release whose tag
            # did not actually get created would serve 404s. Creating with
            # target_commitish normally creates it; verify rather than assume.
            if get_gitee_tag_sha(args.gitee_owner, args.gitee_repo, tag, token) is None:
                log(f"WARNING: tag {tag} is not visible on Gitee yet; "
                    f"/releases/download/{tag}/... links may 404 until it is.")
        elif args.update_body:
            update_gitee_release(args.gitee_owner, args.gitee_repo,
                                 existing["id"], tag, tag, body, token)
            log("Updated the Gitee release description.")

        release_id = existing["id"]
        current = {f.get("name"): f for f in list_attach_files(
            args.gitee_owner, args.gitee_repo, release_id, token)}

        for asset, path in to_replace:
            old = current.get(asset["name"])
            if old:
                log(f"Deleting existing {asset['name']} (id {old['id']}) ...")
                delete_attach_file(args.gitee_owner, args.gitee_repo,
                                   release_id, old["id"], token)
            to_upload.append((asset, path))

        uploaded = 0
        for asset, path in to_upload:
            if asset["name"] in current and not args.replace:
                log(f"Skipping {asset['name']} (already present).")
                continue
            log(f"Uploading {asset['name']} ({path.stat().st_size} bytes) ...")
            upload_attach_file(args.gitee_owner, args.gitee_repo, release_id,
                               path, token)
            uploaded += 1

        # Verify names and sizes, not just "the upload call returned 2xx".
        final = {f.get("name"): f for f in list_attach_files(
            args.gitee_owner, args.gitee_repo, release_id, token)}
        missing = []
        for asset, path in pairs:
            entry = final.get(asset["name"])
            expected = path.stat().st_size if path is not None else asset["size"]
            if entry is None or entry.get("size") != expected:
                missing.append(asset["name"])

        log("")
        log(f"Uploaded {uploaded} asset(s); "
            f"{len(pairs)} expected, {len(final)} present on Gitee.")
        if missing:
            raise SyncError("assets missing or wrong size on Gitee: "
                            + ", ".join(missing))
        log(f"Gitee release ready: "
            f"https://gitee.com/{args.gitee_owner}/{args.gitee_repo}"
            f"/releases/tag/{urllib.parse.quote(tag)}")
        return 0
    finally:
        if workdir is not None:
            shutil.rmtree(workdir, ignore_errors=True)


def parse_args(argv=None):
    parser = argparse.ArgumentParser(
        description="Mirror a GitHub Release's assets to a Gitee release.",
        formatter_class=argparse.RawDescriptionHelpFormatter,
        epilog=__doc__.split("Usage\n-----", 1)[-1].strip(),
    )
    parser.add_argument("--tag", help="GitHub release tag, e.g. v0.9.3.1 "
                                      "(default: the latest GitHub release)")
    parser.add_argument("--assets", choices=("all", "versioned"), default="all",
                        help="mirror every asset (default) or only files whose "
                             "name contains the version number")
    parser.add_argument("--assets-dir", help="use already-downloaded assets from "
                                             "this directory instead of downloading")
    parser.add_argument("--body-file", help="use this file as the Gitee release "
                                            "description")
    parser.add_argument("--body", help="use this string as the Gitee release "
                                       "description")
    parser.add_argument("--update-body", action="store_true",
                        help="overwrite the description of an existing release")
    parser.add_argument("--replace", action="store_true",
                        help="delete and re-upload assets that already exist")
    parser.add_argument("--target-commitish", help="branch or commit the new "
                                                   "release's tag should point at "
                                                   "(default: the tag's commit if "
                                                   "it exists, else master)")
    parser.add_argument("--dry-run", action="store_true",
                        help="report what would happen without changing anything")
    parser.add_argument("--gitee-owner", default=DEFAULT_GITEE_OWNER)
    parser.add_argument("--gitee-repo", default=DEFAULT_GITEE_REPO)
    parser.add_argument("--gitee-token", help="Gitee token (prefer GITEE_TOKEN "
                                              "in the environment)")
    parser.add_argument("--github-owner", default=DEFAULT_GITHUB_OWNER)
    parser.add_argument("--github-repo", default=DEFAULT_GITHUB_REPO)
    return parser.parse_args(argv)


def main(argv=None):
    args = parse_args(argv)
    try:
        return run(args)
    except SyncError as error:
        print(f"ERROR: {error}", file=sys.stderr, flush=True)
        return 1


if __name__ == "__main__":
    sys.exit(main())
