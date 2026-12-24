#!/usr/bin/env python3
"""Stage exact source and verify artifacts for the DSM-232 kernel Actions jobs."""
import argparse
import hashlib
import json
import os
from pathlib import Path, PurePosixPath
import re
import shutil
import struct
import subprocess
import tarfile
import tempfile
import zipfile
import zlib

REPOSITORY = "gpioblink/build-dsm232-docker"
BASE = "c25b4b200beecbc2092c1cc4a8ac21e59cd2e0e6"
BUILD_BRANCH = "release/dsm232-kernel-build-"
BUILD_WORKFLOW = ".github/workflows/dsm232-kernel-build.yml"
PROMOTE_WORKFLOW = ".github/workflows/dsm232-kernel-promote.yml"
PREP = ".release/kernel-ci"
HERE = Path(__file__).resolve().parent
BUILD_OUTPUT = "build-modern-usb-media"
PROFILE = "usb-media-legacy"
ARTIFACT_DATA = {
    "media-base-uImage", "dsm232.dtb", "media-base-kernel.config", "ar6000.ko",
    "uImage", "zImage", "LEGACY.md", "media-base-verification.json", "kernel-build.config",
    "kernel.seed.config", "busybox.config", "kernel-modules.tar.xz",
    "source-provenance.json", "verification.json", "build-inputs.json",
    "builder-packages.txt", "builder-images.json", "MEDIA-REMOTE.md",
}
ARTIFACT_FILES = ARTIFACT_DATA | {"kernel-build.json", "SHA256SUMS"}
HARDWARE_CHECKS = {
    "uart_boot", "usb_h264_playback_1080p", "wifi_ap_wpa2_dhcp_http",
    "wifi_station_ip_display", "wifi_ap_recovery", "remote_playback",
}


def git(repository, *args):
    return subprocess.check_output(["git", "-C", str(repository), *args], text=True).strip()


def require(condition, message):
    if not condition:
        raise ValueError(message)


def read_json(path):
    return json.loads(path.read_text())


def write_json(path, value):
    path.write_text(json.dumps(value, indent=2, sort_keys=True) + "\n")


def sha256(path):
    with path.open("rb") as source:
        return hashlib.file_digest(source, "sha256").hexdigest()


def is_hex(value, size):
    return isinstance(value, str) and bool(re.fullmatch(f"[0-9a-f]{{{size}}}", value))


def is_id(value):
    return type(value) is int and value > 0


def clean_checkout(source, include_untracked=False):
    mode = "all" if include_untracked else "no"
    require(not git(source, "status", "--porcelain", f"--untracked-files={mode}"),
            "Build source checkout must be clean")


def new_directory(path):
    path.mkdir(parents=True, exist_ok=True)
    require(not any(path.iterdir()), f"Directory must be empty: {path}")


def request_from(directory):
    request = read_json(directory / "request.json")
    require(request["schema"] == 1 and request["repository"] == REPOSITORY
            and request["profile"] == PROFILE and request["source_base"] == BASE,
            "Unsupported build request")
    require(all(is_hex(request[key], 40) for key in ("source_commit", "source_tree"))
            and is_hex(request["source_bundle_sha256"], 64), "Invalid source identity")
    branch = request["source_ref"]
    require(branch.startswith("refs/heads/"), "Request requires a source branch")
    subprocess.run(["git", "check-ref-format", branch], check=True)
    return request


def validate_paths(source, commit):
    excluded = ("modern/usb/", "modern/tests/telnet/", "modern/runtime/start-telnet.sh",
                "modern/runtime/telnet-login.sh", "modern/runtime/inspect-shared-images.py")
    paths = git(source, "ls-tree", "-r", "--name-only", "-z", commit).split("\0")[:-1]
    for name in paths:
        path = PurePosixPath(name)
        require(path.parts[0] in (".gitignore", "README.md", "MEDIA-REMOTE.md", "docker-compose.yml", "legacy", "dsm232", "modern")
                and not name.startswith(excluded)
                and path.suffix.lower() not in (".bin", ".rar", ".img", ".zip", ".so", ".a", ".key"),
                f"Unexpected file in RAM source snapshot: {path}")


def validate_source_snapshot(source, commit):
    first = "61fa487dbc345efdbe10aefafe603176f15626a2"
    history = git(source, "rev-list", "--reverse", "--parents", BASE + ".." + commit).splitlines()
    require(history and history[0] == f"{first} {BASE}", "Expected the reviewed USB media base")
    parent = BASE
    for line in history:
        sha, *parents = line.split()
        require(parents == [parent], "Require linear, source-only player commits")
        validate_paths(source, sha)
        parent = sha
    require(parent == commit, "Expected the requested source revision")


def stage(source, ref, output):
    clean_checkout(source, include_untracked=True)
    branch = ref if ref.startswith("refs/heads/") else "refs/heads/" + ref
    subprocess.run(["git", "check-ref-format", branch], check=True)
    commit = git(source, "rev-parse", branch + "^{commit}")
    require(commit == git(source, "rev-parse", "HEAD"), "Select the checked-out branch")
    validate_source_snapshot(source, commit)
    new_directory(output)
    destination = output / PREP
    destination.mkdir(parents=True)
    workflow = output / BUILD_WORKFLOW
    workflow.parent.mkdir(parents=True)
    bundle = destination / "source.bundle"
    subprocess.run(["git", "-C", str(source), "bundle", "create", str(bundle),
                    branch, "^" + BASE], check=True)
    request = {
        "schema": 1, "repository": REPOSITORY, "profile": PROFILE,
        "source_base": BASE, "source_ref": branch, "source_commit": commit,
        "source_tree": git(source, "rev-parse", commit + "^{tree}"),
        "source_bundle_sha256": sha256(bundle),
    }
    write_json(destination / "request.json", request)
    for name in ("kernel_ci.py", "inputs.json", "build.sh"):
        shutil.copyfile(HERE / name, destination / name)
    shutil.copyfile(HERE / Path(BUILD_WORKFLOW).name, workflow)
    print(json.dumps(request, indent=2))


def import_source(bootstrap, destination, prepared=None):
    prepared = bootstrap / PREP if prepared is None else prepared
    request = request_from(prepared)
    bundle = prepared / "source.bundle"
    require(sha256(bundle) == request["source_bundle_sha256"], "Source bundle digest mismatch")
    require(git(bootstrap, "bundle", "list-heads", str(bundle))
            == f'{request["source_commit"]} {request["source_ref"]}',
            "Bundle contains an unexpected source ref or commit")
    subprocess.run(["git", "-C", str(bootstrap), "bundle", "verify", str(bundle)], check=True)
    subprocess.run(["git", "-C", str(bootstrap), "fetch", "--no-tags",
                    str(bundle), request["source_ref"]], check=True)
    require(git(bootstrap, "rev-parse", "FETCH_HEAD") == request["source_commit"]
            and git(bootstrap, "rev-parse", "FETCH_HEAD^{tree}") == request["source_tree"],
            "Imported source differs from the approved commit/tree")
    validate_source_snapshot(bootstrap, request["source_commit"])
    subprocess.run(["git", "-C", str(bootstrap), "worktree", "add", "--detach",
                    str(destination), request["source_commit"]], check=True)
    clean_checkout(destination, include_untracked=True)


def replace_once(text, before, after):
    require(text.count(before) == 1, f"Review changed Dockerfile context: {before}")
    return text.replace(before, after)


def prefetch_busybox(source, inputs, receipt):
    pins = read_json(inputs)["busybox"]
    version, digest, urls = pins["version"], pins["sha256"], pins["urls"]
    versions = read_json(source / "modern/versions.json")
    require((version, digest) == (versions["busybox"], versions["busybox_sha256"])
            and re.fullmatch(r"[0-9]+\.[0-9]+\.[0-9]+", version) and is_hex(digest, 64),
            "BusyBox download pin differs from the source snapshot")
    filename = f"busybox-{version}.tar.bz2"
    require(urls and all(url.startswith("https://") and url.endswith("/" + filename) for url in urls),
            "BusyBox mirrors must use HTTPS and name the pinned archive")
    cache = source / "kernel/downloads"
    cache.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=cache, prefix=".busybox-") as temporary:
        download = Path(temporary) / filename
        for url in urls:
            print(f"Fetching {url}", flush=True)
            command = ["curl", "--fail", "--silent", "--show-error", "--location",
                       "--proto", "=https", "--proto-redir", "=https",
                       "--connect-timeout", "8", "--max-time", "30", "--max-filesize", "16777216",
                       "--output", str(download), "--write-out", "%{url_effective}", "--", url]
            try:
                result = subprocess.run(command, capture_output=True, text=True, timeout=35)
            except subprocess.TimeoutExpired:
                print("Download exceeded the time limit", flush=True)
                continue
            if result.returncode:
                print(f"Download failed (curl exit {result.returncode}): {result.stderr.strip()}", flush=True)
                continue
            actual = sha256(download)
            if actual != digest:
                print(f"Wrong SHA-256 from {url}: {actual}", flush=True)
                continue
            size = download.stat().st_size
            download.replace(cache / filename)
            write_json(receipt, {"file": filename, "requested_url": url,
                                 "effective_url": result.stdout.strip(), "sha256": actual, "bytes": size})
            print(f"Verified {filename} SHA-256 {actual}", flush=True)
            return
    raise RuntimeError(f"No mirror supplied {filename} with the pinned SHA-256")


def recipes(source, output, inputs):
    output.mkdir(parents=True, exist_ok=True)
    pins = read_json(inputs)
    versions = read_json(source / "modern/versions.json")
    for name in ("kernel", "busybox"):
        require((versions[name], versions[name + "_sha256"])
                == (pins[name]["version"], pins[name]["sha256"]),
                f"Review changed {name} source pin")
    vendor = (source / "dsm232/Dockerfile").read_text()
    vendor = replace_once(vendor, "FROM ubuntu:14.04\n",
                          'FROM ' + pins["builder"]["ubuntu_trusty"] + '\n')
    variant = pins["vendor"]
    for line, path, key in [
        ("    && unrar x DSM-232_A1_GPL_FWv1.02.00.rar", "DSM-232_A1_GPL_FWv1.02.00.rar", "archive"),
        ("RUN tar xf DSM232-A1_FOSS_20130819.tgz", "DSM232-A1_FOSS_20130819.tgz", "source"),
        ("RUN tar xf arm-2010q1.tgz -C /opt", "arm-2010q1.tgz", "toolchain"),
    ]:
        check = f'echo "{variant[key + "_sha256"]}  {path}" | sha256sum -c -'
        if line.startswith("RUN"):
            vendor = replace_once(vendor, line, "RUN " + check + "\n" + line)
        else:
            vendor = replace_once(vendor, line, "    && " + check + " \\\n" + line)
    m4 = "crisprelease/buildroot/tarfiles/m4-1.4.16.tar.bz2"
    m4_command = f"RUN wget -O {m4} https://ftp.gnu.org/gnu/m4/m4-1.4.17.tar.bz2"
    vendor = replace_once(vendor, m4_command,
                          f'{m4_command} \\\n    && echo "{variant["m4_sha256"]}  {m4}" | sha256sum -c -')
    (output / "vendor.Dockerfile").write_text(vendor)
    modern_recipes = {
        "modern": "modern/Dockerfile",
        "runtime": "modern/runtime/Dockerfile",
        "display": "modern/tests/display/Dockerfile",
    }
    snapshot = pins["builder"]["noble_apt_snapshot"]
    snapshot_url = f"https://snapshot.ubuntu.com/ubuntu/{snapshot}"
    suites = ("noble", "noble-updates", "noble-backports", "noble-security")
    snapshot_sources = [
        "deb [check-valid-until=no signed-by=/usr/share/keyrings/ubuntu-archive-keyring.gpg] "
        f"{snapshot_url} {suite} main universe restricted multiverse" for suite in suites
    ]
    sources_command = "printf '%s\\n' " + " ".join(f"'{line}'" for line in snapshot_sources)
    apt = ("apt-get -o Dir::Etc::SourceList=/tmp/dsm232-snapshot.list "
           "-o Dir::Etc::SourceParts=- -o Acquire::https::CAInfo=/run/secrets/ubuntu-ca")
    for name, source_path in modern_recipes.items():
        recipe = (source / source_path).read_text()
        if name == "modern":
            recipe = replace_once(recipe, "FROM ubuntu:24.04\n",
                                  'FROM ' + pins["builder"]["ubuntu_noble"] + '\n')
        recipe = replace_once(
            recipe, "RUN apt-get update && apt-get install",
            "RUN --mount=type=secret,id=ubuntu-ca,mode=0444,required=true \\\n"
            f"    {sources_command} > /tmp/dsm232-snapshot.list \\\n"
            f"    && {apt} -o APT::Update::Error-Mode=any update \\\n"
            f"    && {apt} install",
        )
        if name == "security":
            wheels = pins["test_wheels"]
            pinned = " ".join(f"'{project} --hash=sha256:{digest}'"
                              for project, digest in wheels.items())
            recipe = replace_once(
                recipe, "/opt/security-tests/bin/pip install --no-cache-dir unicorn==2.1.4 pyelftools==0.32",
                f"printf '%s\\n' {pinned} | /opt/security-tests/bin/pip install "
                "--no-cache-dir --require-hashes --only-binary=:all: --no-deps -r /dev/stdin",
            )
        (output / (name + ".Dockerfile")).write_text(recipe)


def verify_image(directory):
    image = (directory / "uImage").read_bytes()
    header = image[:64]
    payload = image[64:]
    values = struct.unpack(">7I4B32s", header)
    require((values[0], values[3], values[4], values[5], values[6], values[7:11])
            == (0x27051956, len(payload), 0x8000, 0x8000, zlib.crc32(payload), (5, 2, 2, 0)),
            "Unexpected legacy uImage header")
    require(values[1] == zlib.crc32(header[:4] + bytes(4) + header[8:]),
            "Wrong legacy uImage header CRC")
    require((directory / "zImage").read_bytes() in payload, "SDK kernel missing from uImage")
    report = read_json(directory / "verification.json")
    require(report["kernel"] == "2.6.32.45-SDK-0.2" and report["bytes"] == len(image)
            and report["sha256"] == sha256(directory / "uImage"), "Invalid SDK image provenance")


def pack_modules(source, destination, epoch):
    require(source.is_dir() and any(source.rglob("*.ko")), "Missing matching kernel modules")

    def normalize(info):
        require(info.isfile() or info.isdir(), f"Unexpected kernel module entry: {info.name}")
        info.uid = 0
        info.gid = 0
        info.uname = "root"
        info.gname = "root"
        info.mtime = epoch
        return info

    with tarfile.open(destination, "w:xz", dereference=True) as archive:
        require(not any(path.is_symlink() for path in source.rglob("*")),
                "Module tree has a symbolic link to build inputs")
        archive.add(source, arcname="lib/modules", filter=normalize)


def collect(source, prepared, evidence, output):
    request = request_from(prepared)
    require(git(source, "rev-parse", "HEAD") == request["source_commit"]
            and git(source, "rev-parse", "HEAD^{tree}") == request["source_tree"],
            "Build source differs from request")
    clean_checkout(source)
    build = source / BUILD_OUTPUT
    verification = read_json(build / "verification.json")
    provenance = verification["build_provenance"]
    build_stamp = read_json(build / "source-provenance.json")
    require(provenance["source_commit"] == request["source_commit"]
            and provenance["source_tree"] == request["source_tree"]
            and provenance["tracked_tree_clean_at_build_start"] is True
            and all(provenance.get(key) == value for key, value in build_stamp.items())
            and provenance.get("image_profile") == "usb-media"
            and "dsm232.start=media" in verification["bootargs"].split()
            and verification.get("network_diagnostics") == {"enabled": False}
            and verification["usb_media_player"]["enabled"] is True
            and verification["rootfs_profile"] == "media",
            "Verifier did not verify the standalone USB player and embedded profile")
    legacy = source / "build-legacy"
    details = read_json(legacy / "verification.json")
    for name in ("uImage", "zImage", "zImage-dtb", "dsm232.dtb"):
        require(verification["sha256"][name] == sha256(build / name),
                f"Verifier digest differs: {name}")
    require(provenance["kernel_config_sha256"] == sha256(build / "linux/.config"),
            "Verifier kernel config digest differs")
    new_directory(output)
    mapping = {
        **{name: build / name for name in ("uImage", "zImage", "zImage-dtb", "dsm232.dtb",
                                          "verification.json", "source-provenance.json",
                                          "kernel.seed.config")},
        "kernel-build.config": build / "linux/.config",
        "busybox.config": build / "busybox/.config",
        "build-inputs.json": evidence / "build-inputs.json",
        "builder-packages.txt": evidence / "builder-packages.txt",
        "builder-images.json": evidence / "builder-images.json",
        "MEDIA-REMOTE.md": source / "MEDIA-REMOTE.md",
    }
    for name, path in mapping.items():
        if name not in ("zImage-dtb", "dsm232.dtb", "uImage", "zImage", "verification.json", "kernel-build.config"):
            shutil.copyfile(path, output / name)
    for name, path in {
        "zImage": legacy / "linux-2.6.32/arch/arm/boot/zImage",
        "uImage": legacy / "uImage",
        "verification.json": legacy / "verification.json",
        "media-base-verification.json": build / "verification.json",
        "kernel-build.config": legacy / "linux-2.6.32/.config",
        "LEGACY.md": source / "legacy/README.md",
        "media-base-uImage": build / "uImage",
        "dsm232.dtb": build / "dsm232.dtb",
        "media-base-kernel.config": build / "linux/.config",
        "ar6000.ko": legacy / "rootfs/cavium/atheros/olca31/image/ar6000.ko",
    }.items():
        shutil.copyfile(path, output / name)
    verify_image(output)
    pack_modules(build / "rootfs/lib/modules", output / "kernel-modules.tar.xz",
                 provenance["source_date_epoch"])
    origin = {"provider": "local-validation"}
    if os.environ.get("GITHUB_ACTIONS") == "true":
        require(os.environ["GITHUB_REPOSITORY"] == REPOSITORY, "Wrong Actions repository")
        origin = {
            "provider": "github-actions",
            "run_id": int(os.environ["GITHUB_RUN_ID"]),
            "run_attempt": int(os.environ["GITHUB_RUN_ATTEMPT"]),
            "bootstrap_commit": os.environ["GITHUB_SHA"],
            "bootstrap_ref": os.environ["GITHUB_REF"],
            "workflow_ref": os.environ["GITHUB_WORKFLOW_REF"],
            "workflow_sha": os.environ["GITHUB_WORKFLOW_SHA"],
        }
        require(origin["bootstrap_ref"].startswith("refs/heads/" + BUILD_BRANCH)
                and origin["workflow_sha"] == origin["bootstrap_commit"]
                and origin["workflow_ref"] == f'{REPOSITORY}/{BUILD_WORKFLOW}@{origin["bootstrap_ref"]}',
                "Unexpected workflow or candidate ref")
    write_json(output / "kernel-build.json", {
        **request, "origin": origin, "kernel_release": details["kernel"],
        "hardware_result": "pending physical tests",
        "files": {name: sha256(output / name) for name in sorted(ARTIFACT_DATA)},
    })
    (output / "SHA256SUMS").write_text("".join(
        f'{sha256(output / name)}  {name}\n' for name in sorted(ARTIFACT_FILES - {"SHA256SUMS"})
    ))


def extract_artifact(archive, destination, digest):
    require(is_hex(digest, 64) and digest == sha256(archive), "Artifact ZIP digest mismatch")
    new_directory(destination)
    with zipfile.ZipFile(archive) as files:
        names = files.namelist()
        require(len(names) == len(ARTIFACT_FILES) and set(names) == ARTIFACT_FILES,
                "Unexpected, missing or duplicate artifact path")
        require(sum(x.file_size for x in files.infolist()) < 256 * 1024 * 1024,
                "Artifact exceeds extraction limit")
        for name in names:
            with files.open(name) as source, (destination / name).open("xb") as target:
                shutil.copyfileobj(source, target)
    record = read_json(destination / "kernel-build.json")
    require(set(record["files"]) == ARTIFACT_DATA, "Incomplete artifact manifest")
    checksums = "".join(f'{sha256(destination / name)}  {name}\n'
                        for name in sorted(ARTIFACT_FILES - {"SHA256SUMS"}))
    require(checksums == (destination / "SHA256SUMS").read_text(), "Artifact checksums differ")
    for name in ARTIFACT_DATA:
        require(record["files"][name] == sha256(destination / name), f"Artifact mismatch: {name}")
    verify_image(destination)
    return record


def validate_publication(audit):
    require(set(audit) == {
        "publication_approved", "run_id", "run_attempt", "artifact_id", "evidence_artifact_id",
        "artifact_zip_sha256", "evidence_zip_sha256", "kernel_sha256", "source_commit",
        "source_tree", "profile", "checks", "public_evidence",
    }, "Publication request must contain only the reviewed public audit fields")
    require(audit["publication_approved"] is True, "Hardware approval is required")
    require(audit["profile"] == PROFILE, "Hardware approval must name the USB media profile")
    require(all(is_id(audit[key]) for key in ("run_id", "run_attempt", "artifact_id", "evidence_artifact_id")),
            "Invalid Actions run or artifact identifier")
    require(all(is_hex(audit[key], 64) for key in ("artifact_zip_sha256", "evidence_zip_sha256", "kernel_sha256")),
            "Artifact archive and kernel SHA-256 values are required")
    require(all(is_hex(audit[key], 40) for key in ("source_commit", "source_tree")),
            "Source commit and tree are required")
    require(audit["checks"] == dict.fromkeys(HARDWARE_CHECKS, "pass"),
            "All requested hardware checks need a recorded pass for this exact image")
    notes = audit["public_evidence"]
    require(isinstance(notes, str) and 30 <= len(notes.strip()) <= 4000,
            "Provide a reviewed public evidence summary")


def validate_origin(audit, run, artifact):
    validate_publication(audit)
    require(run["id"] == audit["run_id"] and run["run_attempt"] == audit["run_attempt"]
            and run["status"] == "completed" and run["conclusion"] == "success"
            and run["repository"]["full_name"] == REPOSITORY
            and run["head_repository"]["full_name"] == REPOSITORY
            and run["head_branch"].startswith(BUILD_BRANCH)
            and run["path"].split("@", 1)[0] == BUILD_WORKFLOW
            and run["event"] == "push" and is_hex(run["head_sha"], 40),
            "Only a successful canonical kernel build may be promoted")
    require(artifact["id"] == audit["artifact_id"] and artifact["expired"] is False
            and artifact["name"] == f'dsm232-kernel-{run["id"]}-{run["run_attempt"]}'
            and artifact["digest"] == "sha256:" + audit["artifact_zip_sha256"]
            and artifact["workflow_run"]["id"] == run["id"]
            and artifact["workflow_run"]["head_sha"] == run["head_sha"]
            and artifact["workflow_run"]["repository_id"] == run["repository"]["id"],
            "Wrong, expired, or changed Actions artifact")


def validate_evidence_artifact(audit, run, artifact):
    require(artifact["id"] == audit["evidence_artifact_id"] and artifact["expired"] is False
            and artifact["name"] == f'dsm232-build-evidence-{run["id"]}-{run["run_attempt"]}'
            and artifact["digest"] == "sha256:" + audit["evidence_zip_sha256"]
            and artifact["workflow_run"]["id"] == run["id"]
            and artifact["workflow_run"]["head_sha"] == run["head_sha"]
            and artifact["workflow_run"]["repository_id"] == run["repository"]["id"],
            "Wrong, expired, or changed Actions build evidence")


def stage_promotion(audit_path, output):
    audit = read_json(audit_path)
    validate_publication(audit)
    new_directory(output)
    destination = output / PREP
    destination.mkdir(parents=True)
    workflow = output / PROMOTE_WORKFLOW
    workflow.parent.mkdir(parents=True)
    for name in ("kernel_ci.py", "promote.sh", "promote.py"):
        shutil.copyfile(HERE / name, destination / name)
    shutil.copyfile(HERE / Path(PROMOTE_WORKFLOW).name, workflow)
    write_json(destination / "publication.json", audit)


def promotion_gate(audit, run, artifact, record, request):
    validate_origin(audit, run, artifact)
    origin = record["origin"]
    require(origin["provider"] == "github-actions"
            and origin["run_id"] == run["id"] and origin["run_attempt"] == run["run_attempt"]
            and origin["bootstrap_commit"] == origin["workflow_sha"] == run["head_sha"]
            and origin["bootstrap_ref"] == "refs/heads/" + run["head_branch"]
            and origin["workflow_ref"] == f'{REPOSITORY}/{BUILD_WORKFLOW}@{origin["bootstrap_ref"]}',
            "Artifact does not belong to this canonical workflow execution")
    require(all(record[key] == request[key] for key in request),
            "Artifact source does not match the original build request")
    require(record["source_commit"] == audit["source_commit"]
            and record["source_tree"] == audit["source_tree"]
            and record["profile"] == audit["profile"]
            and record["files"]["uImage"] == audit["kernel_sha256"],
            "Hardware audit refers to a different build or uImage")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    commands = parser.add_subparsers(dest="command", required=True)
    p = commands.add_parser("stage")
    p.add_argument("--source", type=Path, required=True)
    p.add_argument("--ref", required=True)
    p.add_argument("--output", type=Path, required=True)
    p.set_defaults(function=stage)
    p = commands.add_parser("stage-promotion")
    p.add_argument("--audit-path", type=Path, required=True)
    p.add_argument("--output", type=Path, required=True)
    p.set_defaults(function=stage_promotion)
    p = commands.add_parser("import")
    p.add_argument("--bootstrap", type=Path, required=True)
    p.add_argument("--destination", type=Path, required=True)
    p.add_argument("--prepared", type=Path)
    p.set_defaults(function=import_source)
    p = commands.add_parser("recipes")
    p.add_argument("--source", type=Path, required=True)
    p.add_argument("--output", type=Path, required=True)
    p.add_argument("--inputs", type=Path, required=True)
    p.set_defaults(function=recipes)
    p = commands.add_parser("prefetch-busybox")
    for name in ("source", "inputs", "receipt"):
        p.add_argument("--" + name, type=Path, required=True)
    p.set_defaults(function=prefetch_busybox)
    p = commands.add_parser("collect")
    for name in ("source", "prepared", "evidence", "output"):
        p.add_argument("--" + name, type=Path, required=True)
    p.set_defaults(function=collect)
    p = commands.add_parser("extract")
    p.add_argument("--archive", type=Path, required=True)
    p.add_argument("--destination", type=Path, required=True)
    p.add_argument("--digest", required=True)
    p.set_defaults(function=extract_artifact)
    args = vars(parser.parse_args())
    function = args.pop("function")
    args.pop("command")
    args = {key: value.resolve() if isinstance(value, Path) else value
            for key, value in args.items()}
    result = function(**args)
    if result is not None:
        print(json.dumps(result, indent=2))


if __name__ == "__main__":
    main()
