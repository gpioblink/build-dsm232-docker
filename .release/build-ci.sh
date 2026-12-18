#!/usr/bin/env bash
set -euo pipefail
bootstrap=$(realpath "$1")
source=$(realpath "$2")
prep="$bootstrap/.release"
cd "$source"
python3 - "$prep" "$source" <<'PY'
import hashlib,json,pathlib,sys
prep=pathlib.Path(sys.argv[1]);source=pathlib.Path(sys.argv[2]);pins=json.loads((prep/'inputs.json').read_text());versions=json.loads((source/'modern/versions.json').read_text())
assert versions['kernel']==pins['kernel'] and versions['kernel_sha256']==pins['kernel_sha256']
recipe=(source/'dsm232/Dockerfile').read_text()
needle='    && unrar x DSM-232_A1_GPL_FWv1.02.00.rar'
assert recipe.count(needle)==1
recipe=recipe.replace(needle,'    && echo "'+pins['sdk_rar_sha256']+'  DSM-232_A1_GPL_FWv1.02.00.rar" | sha256sum -c - \\\n'+needle)
needle='RUN tar xf DSM232-A1_FOSS_20130819.tgz'
assert recipe.count(needle)==1
recipe=recipe.replace(needle,'RUN echo "'+pins['sdk_tgz_sha256']+'  DSM232-A1_FOSS_20130819.tgz" | sha256sum -c -\nRUN echo "'+pins['toolchain_tgz_sha256']+'  arm-2010q1.tgz" | sha256sum -c -\n'+needle)
(prep/'SDK.Dockerfile').write_text(recipe)
PY
# Build only from the public GPL archive; never upload the SDK image/rootfs to Git.
docker build -t dsm232-vendor-runtime-builder:local -f "$prep/SDK.Dockerfile" dsm232
# Verify original archives still present in the resulting image.
docker run --rm --network none --entrypoint sha256sum dsm232-vendor-runtime-builder:local /env/DSM-232_A1_GPL_FWv1.02.00.rar /env/DSM232-A1_FOSS_20130819.tgz /env/arm-2010q1.tgz > "$prep/sdk-archive-hashes.txt"
docker build -t dsm232-modern-builder:local modern
docker build -t dsm232-runtime-checker:local modern/runtime
docker build -t dsm232-security-auditor:local modern/tests/security
docker build -t dsm232-hdmi-tester:local modern/tests/hdmi
docker build -t dsm232-media-tester:local modern/tests/media
docker build -t dsm232-display-tester:local modern/tests/display
docker build -t dsm232-qemu-genl-builder:local modern/tests/qemu-genl
docker compose run --rm --no-deps prepare-vendor-runtime
bash modern/usb/build.sh
# Complete software suite, with original SDK peers and private UML/hwsim radios.
# None of these jobs accesses DSM-232 hardware, power outlets or lab credentials.
services=(build-test-qemu-genl test-wifi-ping-arm test-wifi-dhcp-arm test-wifi-gateway-arm test-spi test-blit-sdk test-blit test-video test-audio test-clock test-pinctrl test-video-sdk test-pinmux test-gpio test-wifi-scan test-wifi-bmi test-sdio test-hdmi test-i2c test-sci test-usb test-timer test-watchdog test-wifi test-media test-storage test-display test-irq test-security test-wifi-hwsim test-boot-telnet test-usb-fwimg test-usb-installer)
for service in "${services[@]}"; do
  docker compose run --rm --no-deps "$service"
done
# Refresh verification/package only after reports for the exact sources exist.
bash modern/usb/build.sh
python3 "$prep/release.py" collect --bootstrap "$bootstrap" --source "$source" --output "$bootstrap/release-dist"
cp "$prep/sdk-archive-hashes.txt" "$bootstrap/release-dist/"
cp "$prep/inputs.json" "$bootstrap/release-dist/build-inputs.json"
cp "$prep/SDK.Dockerfile" "$bootstrap/release-dist/SDK.Dockerfile"
# Record native/cross compiler and image identities from this particular runner.
docker run --rm --network none --entrypoint arm-linux-gnueabi-gcc dsm232-modern-builder:local --version > "$bootstrap/release-dist/compiler.txt"
docker images --no-trunc --format '{{.Repository}}:{{.Tag}} {{.ID}}' | sort > "$bootstrap/release-dist/builder-images.txt"
python3 - "$bootstrap/release-dist" <<'PY'
import hashlib,pathlib,sys
p=pathlib.Path(sys.argv[1]);files=sorted(f for f in p.iterdir() if f.is_file() and f.name!='SHA256SUMS')
(p/'SHA256SUMS').write_text(''.join(hashlib.sha256(f.read_bytes()).hexdigest()+'  '+f.name+'\n' for f in files))
PY
