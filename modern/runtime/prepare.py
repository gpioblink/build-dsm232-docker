#!/usr/bin/env python3
"""Keep the pinned nl80211 userspace sources locally, alongside the kernel."""
from pathlib import Path
import hashlib
import json
import subprocess
import urllib.request
import sys

root = Path('/work')
cache = root / 'kernel/downloads'
destination = root / 'kernel/userspace'
cache.mkdir(parents=True, exist_ok=True)
destination.mkdir(parents=True, exist_ok=True)
for name, package in json.loads((root / 'modern/runtime/versions.json').read_text()).items():
    if sys.argv[1:] and name not in sys.argv[1:]:
        continue
    archive = cache / package['url'].rsplit('/', 1)[1]
    if not archive.exists():
        partial = archive.with_suffix('.part')
        with urllib.request.urlopen(package['url'], timeout=60) as source:
            partial.write_bytes(source.read())
        partial.rename(archive)
    assert hashlib.sha256(archive.read_bytes()).hexdigest() == package['sha256'], str(archive)
    if not (destination / (name + '-' + package['version'])).exists():
        subprocess.run(['tar', '-xf', str(archive), '-C', str(destination)], check=True)
