#!/usr/bin/env python3
"""Exercise the real player Wi-Fi state machine against fake radio and FAT peers."""
import json
import os
from pathlib import Path
import signal
import subprocess
import tempfile
import time
import unittest

MANAGER = Path(__file__).resolve().parents[1] / 'runtime/remote-wifi.sh'
STA = b'sta\n747374\n\nopen\n'
AP = b'ap\n\n\nopen\n'


class WifiTest(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name)
        script = MANAGER.read_text()
        for old, new in [
            ('/run/', f'{self.root}/'), ('/rescue/busybox', f'{self.root}/bb'),
            ('/cavium/setup-wlan.sh', f'{self.root}/setup'),
            ('/cavium/atheros/olca32/image/iw', '/bin/true'),
            ('/usr/sbin/', f'{self.root}/'),
            ('/sys/class/net/wlan0/', f'{self.root}/'),
        ]:
            script = script.replace(old, new)
        self.write('manager', script.encode())
        self.write('setup', b'interface=wlan0; country=JP')
        self.write('address', b'00:11:22:33:44:55\n')
        self.write('media.pin', b'999999\n')
        self.write('carrier', b'1\n')
        self.write('bb', b"""#!/bin/sh
case "$1" in
    udhcpc) [ -f nodhcp ] || echo 192.168.0.123 > wifi.lease; exec sleep 60 ;;
    dnsd|udhcpd) exec sleep 60 ;;
    ifconfig) exit 0 ;;
    sleep) exec sleep 0.025 ;;
    hexdump) echo 0123456789abcdef ;;
    xxd) exec python3 -c 'import sys; sys.stdout.buffer.write(bytes.fromhex(sys.stdin.read()))' ;;
    wc|cat|tr|cut|rm|mkdir|grep|mv|sed) exec "$@" ;;
    *) exit 99 ;;
esac
""")
        for name in ('hostapd', 'wpa_supplicant'):
            self.write(name, b'#!/bin/sh\nexec sleep 60\n')
        self.write('wpa_cli', b'#!/bin/sh\n[ ! -f fail ] && echo wpa_state=COMPLETED\n')
        self.write('wpa_passphrase', b"""#!/bin/sh
read -r secret
[ "$#" = 1 ] && [ "$secret" = 'abcdefgh' ] || exit 1
printf '  #psk="%s"\\n\\tpsk=%064d\\n' "$secret" 0
""")

    def write(self, name, data=b''):
        tmp = self.root / 'incoming'
        tmp.write_bytes(data)
        tmp.chmod(0o700)
        tmp.replace(self.root / name)

    def launch(self, profile=None, ready=True):
        if profile:
            self.write('wifi.boot', profile)
        if ready:
            self.write('boot-ready')
        self.proc = subprocess.Popen(['/bin/sh', 'manager'], cwd=self.root, start_new_session=True)
        self.addCleanup(self.stop)

    def stop(self):
        if self.proc.poll() is None:
            os.killpg(self.proc.pid, signal.SIGKILL)
        self.proc.wait()

    def wait(self, **expected):
        deadline = time.monotonic() + 5
        status = {}
        while time.monotonic() < deadline:
            self.assertIsNone(self.proc.poll())
            if (self.root / 'wifi.json').exists():
                status = json.loads((self.root / 'wifi.json').read_text())
                if expected.items() <= status.items():
                    return
            time.sleep(.01)
        self.fail(f'Expected {expected}, received {status}')

    def test_restore(self):
        self.launch(b'sta\n747374\n6162636465666768\nwpa2\n')
        self.wait(mode='sta', persistence='loaded', ip='192.168.0.123')
        self.assertFalse((self.root / 'wifi.save').exists())
        self.assertNotIn('abcdefgh', (self.root / 'media-wifi/sta.conf').read_text())
        self.assertIn('192.168.0.123', (self.root / 'media.screen').read_text())

    def test_wep(self):
        self.launch(b'sta\n747374\n6162636465\nwep\n')
        self.wait(mode='sta', persistence='loaded')
        self.assertIn('wep_key0=6162636465', (self.root / 'media-wifi/sta.conf').read_text())

    def test_maximum_length(self):
        self.launch(b'sta\n' + b'61' * 32 + b'\n' + b'30' * 64 + b'\nwpa2\n')
        self.wait(mode='sta', persistence='loaded')

    def test_control_character(self):
        self.launch(b'sta\n747374\n616263640a\nwep\n')
        self.wait(mode='ap', error='Invalid Wi-Fi settings')

    def test_ar6003_beacon_startup(self):
        self.launch(AP)
        self.wait(mode='ap')
        lines = (self.root / 'media-wifi/ap.conf').read_text().splitlines()
        for key, value in [('broadcast_deauth', '0'), ('wpa', '2'),
                           ('rsn_pairwise', 'CCMP'), ('channel', '6')]:
            self.assertEqual([line for line in lines if line.startswith(key + '=')],
                             [key + '=' + value])

    def test_force_ap(self):
        self.write('force-ap')
        self.launch(STA)
        self.wait(mode='ap', persistence='bypassed')
        self.assertFalse((self.root / 'wifi.save').exists())

    def test_bad_usb(self):
        self.launch(STA + b'touch marker\n')
        self.wait(mode='ap', error='Invalid Wi-Fi settings')
        self.assertFalse((self.root / 'marker').exists())

    def test_bad_ssid(self):
        self.launch(b'sta\n$(touch marker)\n\nopen\n')
        self.wait(mode='ap', error='Invalid Wi-Fi settings')
        self.assertFalse((self.root / 'marker').exists())

    def test_dhcp_failure(self):
        self.write('nodhcp')
        self.launch(STA)
        self.wait(mode='ap', error='Connection failed')
        self.assertFalse((self.root / 'wifi.save').exists())

    def test_user_failure(self):
        self.launch(AP)
        self.wait(mode='ap', persistence='loaded')
        self.write('fail')
        self.write('wifi.request', STA)
        self.wait(mode='ap', error='Connection failed')
        self.assertFalse((self.root / 'wifi.save').exists())

    def test_user_changes(self):
        self.launch(ready=False)
        self.wait(mode='ap')
        for profile, mode, result in ((STA, 'sta', 'saved'), (AP, 'ap', 'unsaved')):
            self.write('wifi.saved')
            self.write('wifi.unsaved')
            self.write('wifi.request', profile)
            self.wait(mode=mode, persistence='pending')
            request = self.root / 'wifi.save'
            for _ in range(100):
                if request.exists():
                    break
                time.sleep(.002)
            self.assertEqual(request.read_bytes(), profile)
            self.assertFalse((self.root / 'wifi.saved').exists())
            self.assertFalse((self.root / 'wifi.unsaved').exists())
            request.unlink()
            self.write('wifi.' + result)
            self.wait(mode=mode, persistence=result, error='' if result == 'saved' else 'NAND save failed')


if __name__ == '__main__':
    unittest.main()
