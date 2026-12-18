# DSM-232 release preparation (not published)

Destination verified on 2026-12-18: `gpioblink/build-dsm232-docker`, public,
connected account `gpioblink`, admin/push permitted. No fork is needed.
The remote currently has only `master` at c25b4b200beecbc2092c1cc4a8ac21e59cd2e0e6
and no Releases. Local full-port commits are not yet reachable remotely.

The GitHub connector can create blobs, trees, commits and branch refs. It has
no supported release-upload, tag-creation or workflow-dispatch operation.
A source-only bundle plus this push-triggered workflow avoids exporting a
connector token or requiring a local GitHub token. Publication is still gated
by the root agent's completion audit. Nothing in this directory runs by itself.

## Stage an Actions candidate without publishing

After the USB agent commits and builds its clean source worktree:

```sh
python3 release.py stage \
  --source /root/build-dsm232-docker-usb-7.3 \
  --ref kernel/hardware-7.3-usb \
  --output /root/Document/knowleage/dsm232-actions-candidate
```

The output contains only tracked source history, workflow/scripts and a pinned
request. `runtime/`, `kernel/`, builds, `.img/.bin/.rar/.zip/.so/.a` objects in
the included local history are rejected. Existing public base history is a
bundle prerequisite; other local branches and lab backups are excluded.
No firmware, private factory dump, rootfs or credentials are uploaded to Git.

Use connector `create_blob` (`encoding=base64` for `source.bundle`), then
`create_tree` with the existing public master tree as base, `create_commit`
with public master as parent, and `create_branch` at that commit with a name
such as `release/dsm232-7.3-cameohax-<source12>-candidate-1`.
The branch creation push is the workflow trigger; no dispatch is needed.
Preserve relative paths `.github/workflows/dsm232-release.yml` and `.release/*`.
GitHub App permission to write `.github/workflows` is not proven by read-only
repository permissions; if rejected, a repository owner must install the
workflow through an authenticated Git client or GitHub UI. Do not bypass that.

The workflow imports and verifies the exact bundle/commit/tree, builds the SDK
from its public GPL archive with pinned RAR/TGZ/toolchain hashes, then builds
kernel7.3, runs the complete software suite and the USB/Telnet tests, and uploads
candidate assets. It does not access the lab hardware or claim hardware passes.
It intentionally creates no Release while `publish_release` is false.

## Stage publication after the exact image audit

Hardware results must be a non-sensitive JSON file recording real observations,
failures and pending checks, with these binding fields:

```json
{
  "source_commit": "<full source commit>",
  "source_tree": "<full source tree>",
  "factory_sha256": "<the exact audited factory.img SHA-256>",
  "kernel_sha256": "<the exact tested uImage SHA-256>",
  "publication_approved": true,
  "status": "experimental; describe observed and pending hardware results"
}
```

Never include passwords, private factory configuration or recovery dumps.

```sh
python3 release.py stage \
  --source /root/build-dsm232-docker-usb-7.3 \
  --ref kernel/hardware-7.3-usb \
  --output /root/Document/knowleage/dsm232-actions-publication \
  --packaging /root/build-dsm232-docker-usb-7.3/app-modern/packaging.json \
  --hardware-results /path/to/root-audited-hardware-results.json
```

Create a new `release/dsm232-7.3-*` bootstrap branch as above only after root
approval. CI refuses publication if kernel/factory bytes differ from the
exact tested package, even when source commit matches. A differing ZIP is allowed only after exact member/payload/provenance/checksum checks; fresh ZIP SHA-256 is published with it. This matters because
base container and apt package versions are not fully pinned and cross-CI bit
reproducibility has not been established. A different CI candidate needs its
own hardware validation; passing compile/model tests does not inherit a board
result. The workflow publishes as an experimental prerelease with limitations.

The workflow pushes the exact source commit to
`release-source/dsm232-7.3-<commit12>`, creates a draft Release, checks GitHub's
asset sizes and SHA-256 digests, then publishes and verifies the tag target.
An upload failure leaves a draft for inspection; it never replaces an existing
Release. The source commit is linked in metadata and release notes. The ZIP,
factory image, uImage, DTB, configs, verification, package provenance, software
reports, compiler/build-image identities and SHA256SUMS are attached.

## Evidence and unresolved execution checks

- Source/build checks here are preparatory; fresh-run GitHub execution is untested.
- No local `gh`, GH_TOKEN/GITHUB_TOKEN, SSH key or Git credential helper is present.
- GitHub connector account/repository access was verified, but workflow-write
  permission and Actions organization/repository policy are not yet exercised.
- Source SDK checksums were read from the existing cached public SDK image.
- HTTP HEAD checks on 2026-12-18 returned 200 for both pinned public source URLs:
  GPL SDK RAR 478,421,268 bytes and Linux7.3 archive 162,399,360 bytes. Full download
  SHA verification and Ubuntu14.04 package availability remain untested in a fresh
  runner. No accessible Drive file is required.
- Hardware physical verification, stock-updater install and recovery are root's
  responsibility. This workflow preserves their explicit scope and limitations.

Primary references:
[GitHub release API](https://docs.github.com/en/rest/releases/releases),
[asset upload API](https://docs.github.com/en/rest/releases/assets), and
[GITHUB_TOKEN permissions](https://docs.github.com/en/actions/tutorials/authenticate-with-github_token).
