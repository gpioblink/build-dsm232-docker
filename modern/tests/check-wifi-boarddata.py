#!/usr/bin/env python3
"""Exercise the actual board-data preparer against every shipped calibration."""
from pathlib import Path
import struct
import subprocess
import tempfile

root = Path('/work')
with tempfile.TemporaryDirectory() as temp:
    directory = Path(temp)
    tool = directory / 'prepare'
    subprocess.run(['cc', '-O2', '-Wall', '-Wextra', '-Werror',
                    str(root / 'modern/runtime/wifi-boarddata.c'), '-o', str(tool)], check=True)
    for country in ('us', 'gb', 'jp'):
        source = root / ('runtime/vendor-rootfs/lib/firmware/ath6k/AR6003/hw2.1.1/bdata_%s.bin' % country)
        target = directory / (country + '.bin')
        subprocess.run([str(tool), str(source), '02:11:22:33:44:55', str(target)], check=True)
        original, data = source.read_bytes(), target.read_bytes()
        assert len(data) == len(original) == 1792
        assert data[22:28] == bytes.fromhex('021122334455')
        assert all(a == b for i, (a, b) in enumerate(zip(data, original))
                   if i not in (4, 5, 22, 23, 24, 25, 26, 27))
        checksum = 0
        for word in struct.unpack('<512H', data[:1024]):
            checksum ^= word
        assert checksum == 0xffff
        # Refuse overwriting a file, a multicast MAC and damaged calibration.
        assert subprocess.run([str(tool), str(source), '02:11:22:33:44:55', str(target)],
                              capture_output=True).returncode != 0
        assert subprocess.run([str(tool), str(source), '01:11:22:33:44:55', str(directory / 'bad')],
                              capture_output=True).returncode != 0
        corrupted = directory / 'corrupt.bin'
        corrupted.write_bytes(bytes([original[0] ^ 1]) + original[1:])
        assert subprocess.run([str(tool), str(corrupted), '02:11:22:33:44:55', str(directory / 'bad')],
                              capture_output=True).returncode != 0
print('PASS: US/GB/JP calibration preserved, factory MAC/checksum updated, invalid inputs rejected')
