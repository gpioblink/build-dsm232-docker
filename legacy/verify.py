#!/usr/bin/env python3
"""Validate the temporary bootpImage produced by the DSM-232 SDK."""
from pathlib import Path
import gzip
import hashlib
import json
import struct
import sys
import zlib


def check(root):
    kernel = root / "linux-2.6.32"
    release = (kernel / "include/config/kernel.release").read_text().strip()
    assert release == "2.6.32.45-SDK-0.2"
    uimage = (root / "uImage").read_bytes()
    magic, hcrc, _, size, load, entry, dcrc = struct.unpack_from(">7I", uimage)
    assert (magic, load, entry) == (0x27051956, 0x8000, 0x8000)
    assert zlib.crc32(uimage[:4] + bytes(4) + uimage[8:64]) == hcrc
    data = uimage[64:]
    assert len(data) == size and zlib.crc32(data) == dcrc
    tags = data.index(struct.pack("<II", 0x54410001, 0x54420005), 12, 256)
    offset, dest, length = struct.unpack_from("<3I", data, tags - 12)
    assert (dest, length) == struct.unpack_from("<2I", data, tags + 8)
    assert dest == 0x800000 and dest + length < 0x4000000
    assert offset + length == size
    assert (kernel / "arch/arm/boot/zImage").read_bytes() in data[:offset]
    initrd = data[offset:]
    assert initrd == (root / "legacy.cpio.gz").read_bytes()
    archive = gzip.decompress(initrd)
    files = {}
    cursor = 0
    while archive[cursor:cursor+6] == b"070701":
        fields = [int(archive[cursor+i:cursor+i+8], 16) for i in range(6, 110, 8)]
        length, namesize = fields[6], fields[11]
        name = archive[cursor+110:cursor+109+namesize].decode()
        start = (cursor + 110 + namesize + 3) & ~3
        cursor = (start + length + 3) & ~3
        if name == "TRAILER!!!":
            break
        assert name not in files
        files[name] = archive[start:start+length]
    else:
        raise ValueError("Malformed initramfs")
    required = ("init", "cavium/setup-wlan.sh", "usr/sbin/usb-media-player",
                "usr/sbin/remote-wifi.sh", "usr/sbin/start-usb-media",
                "usr/sbin/remote-http", "usr/sbin/hostapd", "usr/sbin/play-usb-ts",
                "usr/share/remote.html", "cavium/atheros/olca31/image/ar6000.ko")
    for name in required:
        assert files[name] and files[name] == (root / "rootfs" / name).read_bytes(), name
    assert b"vermagic=" + release.encode() + b" " in files[required[-1]]
    assert b"driver=ar6000" in files["usr/sbin/remote-wifi.sh"]
    assert b"wlan1" in files["usr/sbin/remote-wifi.sh"]
    assert b"start-diagnostics media" in files["init"]
    assert not any(n.endswith("/telnetd") or n.endswith("/sshd") for n in files)
    return {"kernel": release, "bytes": len(uimage), "files": len(files),
            "sha256": hashlib.sha256(uimage).hexdigest(),
            "initramfs_bytes": len(archive), "load_from_ram": "0x04000000"}


if __name__ == "__main__":
    if not __debug__:
        raise RuntimeError("Assertions must be enabled")
    print(json.dumps(check(Path(sys.argv[1])), indent=2))
