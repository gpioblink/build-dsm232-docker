"""Extract the SDK bootpImage from flashfs.img for a temporary RAM boot."""
import argparse
import struct
import zlib
from pathlib import Path


def extract(data):
    # The outer vendor flashfs envelope includes erase-block padding.
    image = data[64:]
    magic, hcrc, _, length, load, entry, crc = struct.unpack_from(">7I", image)
    if (magic, load, entry) != (0x27051956, 0x8000, 0x8000):
        raise ValueError("Unexpected U-Boot header or load address")
    if zlib.crc32(image[:4] + bytes(4) + image[8:64]) != hcrc:
        raise ValueError("Bad U-Boot header CRC")
    payload = image[64:64 + length]
    if len(payload) != length or zlib.crc32(payload) != crc:
        raise ValueError("Bad kernel length or CRC")
    # arch/arm/boot/bootp/init.S copies the initrd forward before boot.
    tags = payload.index(struct.pack("<II", 0x54410001, 0x54420005), 12, 256)
    src, dest, size = struct.unpack_from("<3I", payload, tags - 12)
    if (src + size != length or load + length >= dest
            or dest + size >= 0x04000000
            or struct.unpack_from("<2I", payload, tags + 8) != (dest, size)):
        raise ValueError("Unexpected or overlapping initrd layout")
    unpacked = len(zlib.decompress(payload[src:], 31))
    print(f"initrd {size} bytes compressed, {unpacked} bytes expanded")
    return image[:64 + length]


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("flashfs", type=Path)
    parser.add_argument("output", type=Path)
    args = parser.parse_args()
    result = extract(args.flashfs.read_bytes())
    with args.output.open("xb") as output:
        output.write(result)
