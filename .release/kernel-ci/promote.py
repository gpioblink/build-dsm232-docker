#!/usr/bin/env python3
"""Publish the exact, audited Actions artifact with no rebuild during promotion."""
import argparse
import json
import os
from pathlib import Path
import shutil
import subprocess
import urllib.parse

from kernel_ci import (
    PREP, REPOSITORY, new_directory, read_json, request_from,
    require, sha256, validate_origin, validate_publication, validate_evidence_artifact,
    extract_artifact, promotion_gate, import_source, write_json,
)


def github(*args, body=None):
    data = json.dumps(body).encode() if body is not None else None
    arguments = ("--input", "-") if body is not None else ()
    output = subprocess.check_output(["gh", "api", *args, *arguments], input=data)
    return json.loads(output)


def download(artifact_id, destination):
    with destination.open("xb") as stream:
        subprocess.run(["gh", "api", f"repos/{REPOSITORY}/actions/artifacts/{artifact_id}/zip"],
                       stdout=stream, check=True)


def upload(release_id, path):
    url = (f"https://uploads.github.com/repos/{REPOSITORY}/releases/"
           f"{release_id}/assets?{urllib.parse.urlencode({'name': path.name})}")
    token = os.environ["GH_TOKEN"]
    require(token and token.isascii() and any(ch.isalnum() for ch in token)
            and not any(ch in token for ch in '"\\\r\n'), "Invalid Actions token format")
    # Send the header over stdin so the token never appears in argv or logs.
    result = subprocess.check_output([
        "curl", "--fail-with-body", "--silent", "--show-error", "--max-time", "240",
        "--config", "-", "-H", "Accept: application/vnd.github+json",
        "-H", "Content-Type: application/octet-stream", "--data-binary", f"@{path}", url,
    ], input=f'header = "Authorization: Bearer {token}"\n'.encode())
    return json.loads(result)


def confirm_uploaded(asset, path):
    require(asset["name"] == path.name and asset["state"] == "uploaded"
            and asset["size"] == path.stat().st_size
            and asset["digest"] == "sha256:" + sha256(path),
            f"GitHub retained different bytes for {path.name}")


def original_request(bootstrap, scratch, run):
    commit = run["head_sha"]
    subprocess.run(["git", "-C", str(bootstrap), "fetch", "--no-tags", "origin", commit],
                   check=True)
    prepared = scratch / "original-build-request"
    prepared.mkdir()
    for name in ("request.json", "source.bundle"):
        with (prepared / name).open("wb") as destination:
            subprocess.run(["git", "-C", str(bootstrap), "show", f"{commit}:{PREP}/{name}"],
                           stdout=destination, check=True)
    return prepared


def publish(bootstrap, audit_path, scratch):
    require(os.environ.get("GITHUB_ACTIONS") == "true"
            and os.environ.get("GITHUB_REPOSITORY") == REPOSITORY
            and os.environ.get("GITHUB_REF", "").startswith("refs/heads/release/dsm232-kernel-promote-"),
            "Publication is restricted to the explicit promotion workflow")
    audit = read_json(audit_path)
    validate_publication(audit)
    new_directory(scratch)
    endpoint = f"repos/{REPOSITORY}"
    run = github(f'{endpoint}/actions/runs/{audit["run_id"]}/attempts/{audit["run_attempt"]}')
    kernel_asset = github(f'{endpoint}/actions/artifacts/{audit["artifact_id"]}')
    evidence_asset = github(f'{endpoint}/actions/artifacts/{audit["evidence_artifact_id"]}')
    validate_origin(audit, run, kernel_asset)
    validate_evidence_artifact(audit, run, evidence_asset)
    archive = scratch / "kernel-artifact.zip"
    evidence = scratch / "build-evidence.zip"
    download(audit["artifact_id"], archive)
    download(audit["evidence_artifact_id"], evidence)
    require(sha256(evidence) == audit["evidence_zip_sha256"], "Build-evidence ZIP digest mismatch")
    files = scratch / "kernel-files"
    record = extract_artifact(archive, files, audit["artifact_zip_sha256"])
    prepared = original_request(bootstrap, scratch, run)
    request = request_from(prepared)
    promotion_gate(audit, run, kernel_asset, record, request)
    import_source(bootstrap, scratch / "verified-source", prepared)
    commit = audit["source_commit"]
    kind, title, image = {
        "vendor-gui": ("kernel", "kernel", "RAM boot image"),
        "hdmi-shell": ("hdmi-shell", "HDMI shell", "HDMI shell RAM boot image"),
        "usb-media-stock": ("usb-media-stock", "Stock kernel Wi-Fi video player", "Wi-Fi video player (USB RAM boot)"),
    }[record["profile"]]
    tag = f"dsm232-2.6.32.45-SDK-0.2-{kind}-{commit[:12]}-a{audit['artifact_id']}"

    assets = scratch / "release-assets"
    assets.mkdir()
    for path in (archive, evidence, files / "uImage", files / "MEDIA-REMOTE.md", files / "STOCK.md"):
        shutil.copyfile(path, assets / path.name)
    write_json(assets / "hardware-results.json", audit)
    checksums = "".join(f"{sha256(path)}  {path.name}\n" for path in sorted(assets.iterdir()))
    (assets / "SHA256SUMS").write_text(checksums)
    run_url = f"https://github.com/{REPOSITORY}/actions/runs/{run['id']}/attempts/{run['run_attempt']}"
    notes = (
        f"DSM-232 Linux 2.6.32.45-SDK-0.2 {image} from source commit `{commit}`.\n\n"
        f"Copy uImage to a FAT32 USB drive as `STOCK.UIM` and follow [the boot guide](https://github.com/{REPOSITORY}/blob/{commit}/stock/README.md).\n\n"
        f"GitHub Actions build: {run_url}\n\n"
        f"Tested uImage SHA-256: `{audit['kernel_sha256']}`\n\n"
        "The kernel artifact includes the unchanged SDK kernel, kernel configuration, AR6000 driver, "
        "verifier report and build provenance. Build and test logs are attached separately.\n\n"
        + audit["public_evidence"].strip() + "\n"
    )
    # GITHUB_TOKEN acquires the Git credential only after artifact and hardware
    # checks. Push names the exact object plus a new per-artifact tag.
    subprocess.run(["gh", "auth", "setup-git", "--hostname", "github.com"], check=True)
    subprocess.run(["git", "-C", str(bootstrap), "push", "origin",
                    f"{commit}:refs/tags/{tag}"], check=True)
    tag_ref = github(f"{endpoint}/git/ref/tags/{tag}")
    require(tag_ref["object"]["type"] == "commit" and tag_ref["object"]["sha"] == commit,
            "The release tag does not identify the tested source commit")

    all_pages = github("--paginate", "--slurp", f"{endpoint}/releases?per_page=100")
    existing = [item for page in all_pages for item in page if item["tag_name"] == tag]
    require(len(existing) <= 1, "Duplicate release record")
    if existing:
        draft = existing[0]
        require(draft["body"] == notes and draft["prerelease"] is True,
                "Existing release has different evidence or release status")
    else:
        draft = github("--method", "POST", f"{endpoint}/releases", body={
            "tag_name": tag, "target_commitish": commit, "draft": True, "prerelease": True,
            "name": f"DSM-232 Linux 2.6.32.45-SDK-0.2 {title} ({commit[:12]})", "body": notes,
        })
        require(draft["draft"] and draft["tag_name"] == tag, "Expected a private release draft")
    release_id = draft["id"]
    uploaded = {item["name"]: item for item in draft["assets"]}
    expected = {path.name: path for path in assets.iterdir()}
    require(set(uploaded) <= set(expected), "Draft has an unexpected asset")
    if not draft["draft"]:
        require(set(uploaded) == set(expected), "Published release assets are incomplete")
        for name, path in expected.items():
            confirm_uploaded(uploaded[name], path)
        print(draft["html_url"])
        return
    for name, path in sorted(expected.items()):
        asset = uploaded[name] if name in uploaded else upload(release_id, path)
        confirm_uploaded(asset, path)
    final = github("--method", "PATCH", f"{endpoint}/releases/{release_id}",
                   body={"draft": False})
    require(not final["draft"] and final["tag_name"] == tag, "Draft was not published")
    print(final["html_url"])


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ("bootstrap", "audit", "scratch"):
        parser.add_argument("--" + name, type=Path, required=True)
    arguments = parser.parse_args()
    publish(arguments.bootstrap, arguments.audit, arguments.scratch)
