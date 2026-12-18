#!/usr/bin/env python3
"""Audit real SDK executables; never equate QEMU user-mode with a board boot."""
import json
import hashlib
import os
from pathlib import Path
import re
import runpy
import shutil
import subprocess
import tempfile

root = Path(os.environ.get('AUDIT_ROOTFS', '/work/runtime/vendor-rootfs'))
profile_name = os.environ.get('AUDIT_NAME', 'main-app-audit')
assert re.fullmatch(r'[A-Za-z0-9_-]+', profile_name)
reports = Path('/work/runtime/reports')
reports.mkdir(parents=True, exist_ok=True)
assert (root / 'GCG/gcclient').is_file(), 'Prepare the real vendor rootfs first'

def target_path(path):
    """Resolve SDK symlinks relative to the SDK root, never the host root."""
    path = Path(os.path.normpath(str(path)))
    for _ in range(20):
        if not path.is_symlink():
            return path
        link = path.readlink()
        path = root / str(link).lstrip('/') if link.is_absolute() else path.parent / link
        path = Path(os.path.normpath(str(path)))
        assert path.is_relative_to(root), 'Symlink escapes SDK: ' + str(path)
    raise RuntimeError('SDK symlink loop')

def elf_info(path):
    result = subprocess.run(['arm-linux-gnueabi-readelf', '-d', '-l', str(path)],
                            capture_output=True, text=True, check=True).stdout
    return {
        'needed': re.findall(r'\(NEEDED\).*?\[(.*?)\]', result),
        'interpreter': next(iter(re.findall(r'Requesting program interpreter: (.*?)\]', result)), None),
    }

executables = ('dlink/remote/dsm232', 'GCG/gcclient', 'dlink/tvcenter', 'GCG/bootani', 'dlink/env')
audit = {'hardware_boot': 'NOT TESTED', 'main_app_startup_confirmed': False,
         'rootfs': str(root),
         'scope': 'ELF dependency closure and isolated QEMU user-mode execution only',
         'executables': {}, 'libraries': {}, 'missing': []}
queue = []
for name in executables:
    path = target_path(root / name)
    if not path.exists():
        audit['missing'].append({'executable': name})
        continue
    info = elf_info(path)
    audit['executables'][name] = info
    if info['interpreter'] and not target_path(root / info['interpreter'].lstrip('/')).exists():
        audit['missing'].append({'interpreter': info['interpreter'], 'required_by': name})
    queue.append(path)
seen = set()
while queue:
    path = queue.pop()
    if path in seen:
        continue
    seen.add(path)
    info = elf_info(path)
    audit['libraries'][str(path.relative_to(root))] = info['needed']
    for library in info['needed']:
        found = None
        for directory in ('lib', 'usr/lib', 'usr/local/lib', 'GCG'):
            candidate = target_path(root / directory / library)
            if candidate.exists():
                found = candidate
                break
        if found:
            queue.append(found)
        else:
            audit['missing'].append({'library': library, 'required_by': str(path.relative_to(root))})

audit['qemu_user_mode'] = {}
preload = root / 'usr/lib/libcnc-hdmi-compat.so'
audit['hdmi_vic_preload'] = {'enabled': preload.exists(),
    'sha256': hashlib.sha256(preload.read_bytes()).hexdigest() if preload.exists() else None}
saved_video = Path('/work/runtime/vendor-rootfs/usr/lib/libcsvid.so').read_bytes()
expected_video, video_patch = runpy.run_path('/work/modern/runtime/prepare-video.py')['patch_bytes'](saved_video)
video = (root / 'usr/lib/libcsvid.so').read_bytes()
assert video in (saved_video, expected_video), 'Unreviewed video SDK in audited rootfs'
audit['video_sdk'] = {'patched': video == expected_video,
                      'sha256': hashlib.sha256(video).hexdigest(),
                      'patch': video_patch if video == expected_video else None}
saved_blit = Path('/work/runtime/vendor-rootfs/usr/lib/libcsblit.so').read_bytes()
expected_blit, blit_patch = runpy.run_path('/work/modern/runtime/prepare-blit.py')['patch_bytes'](saved_blit)
blit = (root / 'usr/lib/libcsblit.so').read_bytes()
assert blit in (saved_blit, expected_blit), 'Unreviewed DMA SDK in audited rootfs'
audit['blit_sdk'] = {'patched': blit == expected_blit,
                     'sha256': hashlib.sha256(blit).hexdigest(),
                     'patch': blit_patch if blit == expected_blit else None}
qemu = shutil.which('qemu-arm-static')
assert qemu, 'qemu-user-static is required'
with tempfile.TemporaryDirectory(prefix='gcluster-check-') as temporary:
    jail = Path(temporary) / 'rootfs'
    shutil.copytree(root, jail, symlinks=True)
    shutil.copy2(qemu, jail / 'qemu-arm-static')
    # The copied SDK has no host /dev, mounts or network. Do not create dummy
    # hardware devices or replace failed driver calls with success stubs.
    for name in ('dlink/remote/dsm232', 'GCG/gcclient', 'dlink/tvcenter'):
        log = reports / (profile_name + '-' + Path(name).name + '.qemu.log')
        command = ['timeout', '--kill-after=2s', '10s', 'chroot', str(jail),
                   '/qemu-arm-static', '-cpu', 'arm1176', '-E', 'LD_LIBRARY_PATH=/usr/lib:/lib',
                   '-E', 'LD_BIND_NOW=1', '-strace', '/' + name]
        if name == 'dlink/remote/dsm232':
            command += ['wlan0', 'sta', '0']
        if preload.exists():
            # Guest loader setting; never preload this ARM object into a host
            # process. The init script uses the same shim on the real board.
            insertion = command.index('-strace')
            command[insertion:insertion] = ['-E', 'LD_PRELOAD=/usr/lib/libcnc-hdmi-compat.so', '-E', 'LD_DEBUG=bindings']
        with log.open('wb') as stream:
            result = subprocess.run(command, stdin=subprocess.DEVNULL,
                                    stdout=stream, stderr=subprocess.STDOUT)
        audit['qemu_user_mode'][name] = {
            'returncode': result.returncode,
            'timeout': result.returncode == 124,
            'log': str(log.relative_to(reports.parent)),
            'tail': log.read_bytes()[-6000:].decode(errors='replace'),
            'interpretation': 'not a DSM232 hardware execution or startup pass',
        }
        if video == expected_video:
            loaded = (b'open("/usr/lib/libcsvid.so"' in log.read_bytes() and
                      b'binding file /usr/lib/libcsvid.so ' in log.read_bytes())
            audit['qemu_user_mode'][name]['video_sdk_loader_bindings_verified'] = loaded
            assert loaded, 'Application loader did not bind the corrected video SDK: ' + name
        if preload.exists():
            bindings = {symbol: bool(re.search(rb'binding file [^\n]*libcstvout\.so[^\n]* to [^\n]*libcnc-hdmi-compat\.so[^\n]*' + symbol.encode(), log.read_bytes()))
                        for symbol in ('VICTables', 'VModeTables', 'ChangeInitVideoMode', 'Parse861CEC', 'BlockRead_MDDC', 'BlockWrite_MDDC', 'BlockReadEDID', 'EDIDProcessing', 'siiTX_DVI_Init', 'siiTXTaskHandler', 'AreR0sMatch', 'MDDCInitReadBlockFromFIFO', 'MDDCTakeBlockFromFIFO', 'SHAHandler', 'siiTXHDCP_AuthenticationPart1', 'CheckFIFOReady', 'CheckEXCEEDED', 'si_hdmi_tx_hdcp_get_downstream_info', 'siiTXHDCP_GetAuthenticationPart2WDTime')}
            audit['qemu_user_mode'][name]['hdmi_symbol_bindings_verified'] = bindings
            audit['qemu_user_mode'][name]['hdmi_vic_binding_verified'] = bindings['VICTables']
            assert all(bindings.values()), 'SDK application did not bind its HDMI mode/table references to the tested shim: ' + name
    audit['wifi_userspace_versions'] = {}
    for name in ('usr/sbin/hostapd', 'usr/sbin/wpa_supplicant'):
        if not (jail / name).is_file():
            continue
        result = subprocess.run(['timeout', '5s', 'chroot', str(jail),
                                 '/qemu-arm-static', '-cpu', 'arm1176', '/' + name, '-v'],
                                capture_output=True, text=True)
        audit['wifi_userspace_versions'][name] = {'returncode': result.returncode,
                                                   'output': result.stdout + result.stderr}

(reports / (profile_name + '.json')).write_text(json.dumps(audit, indent=2) + '\n')
print(json.dumps({k: v for k, v in audit.items() if k != 'libraries'}, indent=2))
