#!/usr/bin/env python3
"""Compare the unmodified SDK kernel to the one in the player RAM image."""
from pathlib import Path
import hashlib
import json
import sys

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "legacy"))
from verify import check


def verify(folder):
    record = check(folder)
    bare = (folder / "sdk-zImage").read_bytes()
    assert (folder / "sdk-uImage").read_bytes()[64:] == bare
    assert (folder / "linux-2.6.32/arch/arm/boot/zImage").read_bytes() == bare
    assert (folder / "sdk.config").read_bytes() == (folder / "linux-2.6.32/.config").read_bytes()
    for name in ("bin/busybox", "rescue/busybox"):
        assert (folder / "rootfs" / name).read_bytes() == (folder / "busybox/busybox").read_bytes()
    record["sdk_build"] = "buildgpl.sh kernel"
    record["sdk_zimage_sha256"] = hashlib.sha256(bare).hexdigest()
    record["sdk_config_sha256"] = hashlib.sha256((folder / "sdk.config").read_bytes()).hexdigest()
    record["sdk_stat_source_sha256"] = (folder / "sdk-sources.sha256").read_text().split()[0]
    record["userspace_sha256"] = {path: hashlib.sha256((folder / "rootfs" / path).read_bytes()).hexdigest()
                                 for path in ("rescue/busybox", "dlink/env", "usr/sbin/usb-media-player",
                                              "usr/sbin/remote-http")}
    return record


if __name__ == "__main__":
    if not __debug__:
        raise RuntimeError("Assertions must be enabled")
    print(json.dumps(verify(Path(sys.argv[1])), indent=2))
