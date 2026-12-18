#!/usr/bin/env bash
set -euo pipefail
phase=$1
bootstrap=$(realpath "$2")
source=$(realpath "$3")
evidence=$(realpath "$4")
candidate=$(realpath -m "$5")
prepared="$bootstrap/.release/kernel-ci"
helper="$prepared/kernel_ci.py"
cd "$source"
mkdir -p "$evidence"

run_logged()
{
    local label=$1
    shift
    "$@" 2>&1 | tee "$evidence/$label.log"
}

build_image()
{
    local name=$1
    local tag=$2
    local context=$3
    local -a trust_input=()
    if [ "$name" != vendor ]; then
        trust_input=(--secret id=ubuntu-ca,src=/etc/ssl/certs/ca-certificates.crt)
    fi
    run_logged "image-$name" docker build --platform linux/amd64 --progress=plain \
        "${trust_input[@]}" --file "$evidence/recipes/$name.Dockerfile" --tag "$tag" "$context"
}

case "$phase" in
build)
    test ! -e build-modern-vendor
    test ! -e kernel/linux-7.3
    test ! -e runtime/vendor-rootfs
    git diff-index --quiet HEAD --
    cp "$prepared/request.json" "$evidence/request.json"
    run_logged busybox-prefetch python3 "$helper" prefetch-busybox --source "$source" \
        --inputs "$prepared/inputs.json" --receipt "$evidence/busybox-download.json"
    python3 - "$prepared/inputs.json" "$source" "$evidence" <<'PY'
import json
from pathlib import Path
import sys
pins, source, evidence = map(Path, sys.argv[1:])
data = json.loads(pins.read_text())
data["busybox"]["download"] = json.loads((evidence / "busybox-download.json").read_text())
for name in ("modern/versions.json", "modern/runtime/versions.json"):
    data[name] = json.loads((source / name).read_text())
(evidence / "build-inputs.json").write_text(json.dumps(data, indent=2, sort_keys=True) + "\n")
PY
    python3 "$helper" recipes --source "$source" --output "$evidence/recipes" \
        --inputs "$prepared/inputs.json"
    save_sdk_log()
    {
        if [ -f runtime/vendor-build.log ]; then
            cp runtime/vendor-build.log "$evidence/vendor-runtime-inner.log"
        fi
    }
    trap save_sdk_log EXIT
    build_image vendor dsm232-vendor-runtime-builder:local dsm232
    build_image modern dsm232-modern-builder:local modern
    for image in dsm232-modern-builder:local dsm232-vendor-runtime-builder:local; do
        printf '\n%s\n' "$image"
        docker run --rm --network none --entrypoint dpkg-query "$image" -W \
            -f '${binary:Package}\t${Version}\n'
    done > "$evidence/builder-packages.txt"
    docker image inspect dsm232-modern-builder:local dsm232-vendor-runtime-builder:local \
        | python3 -c 'import json,sys; print(json.dumps([{k: x[k] for k in ("Id", "RepoTags", "RepoDigests")} for x in json.load(sys.stdin)], indent=2))' \
        > "$evidence/builder-images.json"
    docker run --rm --network none --entrypoint sha256sum dsm232-vendor-runtime-builder:local \
        /env/DSM-232_A1_GPL_FWv1.02.00.rar /env/DSM232-A1_FOSS_20130819.tgz \
        /env/arm-2010q1.tgz /env/ott/crisprelease/buildroot/tarfiles/m4-1.4.16.tar.bz2 \
        > "$evidence/sdk-archive-hashes.txt"
    run_logged vendor-runtime docker compose run --rm --no-deps prepare-vendor-runtime
    commit=$(git rev-parse HEAD)
    tree=$(git rev-parse 'HEAD^{tree}')
    epoch=$(git show -s --format=%ct HEAD)
    timestamp=$(LC_ALL=C date -u -d "@$epoch" '+%a %b %e %T UTC %Y')
    run_logged kernel-build docker compose run --rm --no-deps \
        -e "DSM232_SOURCE_COMMIT=$commit" -e "DSM232_SOURCE_TREE=$tree" \
        -e "SOURCE_DATE_EPOCH=$epoch" -e "KBUILD_BUILD_TIMESTAMP=$timestamp" \
        -e KBUILD_BUILD_USER=dsm232 -e KBUILD_BUILD_HOST=builder -e KBUILD_BUILD_VERSION=1 \
        -e "KERNEL_JOBS=${KERNEL_JOBS:-2}" -e ROOTFS_PROFILE=vendor \
        -e BUILD_OUTPUT=/work/build-modern-vendor -e DSM232_START_MODE=gui \
        build-modern-kernel
    python3 "$helper" collect --source "$source" --prepared "$prepared" \
        --evidence "$evidence" --output "$candidate"
    ;;
test)
    save_test_evidence()
    {
        mkdir -p "$evidence/test-reports" "$evidence/test-kernel-logs"
        if [ -d runtime/reports ]; then
            find runtime/reports -maxdepth 1 -type f -name '*.json' \
                -exec cp --target-directory "$evidence/test-reports" {} +
        fi
        python3 - "$evidence/test-kernel-logs" <<'PY'
from pathlib import Path
import shutil, sys
output = Path(sys.argv[1])
for directory in (
    "spi-kunit", "spi-before", "storage-kunit", "sdio-kunit", "gpio-kunit",
    "usb-kunit", "hdmi-kunit", "wifi-bmi-kunit", "wifi-scan-kunit",
    "wifi-channel-sim", "serial-console-test",
):
    base = Path("runtime") / directory
    for name in ("test.log", "kernel.log", "user-mode-linux.log", "gui.log", "rescue.log", "vendor.log"):
        path = base / name
        if path.is_file():
            shutil.copyfile(path, output / (directory + "-" + name))
PY
    }
    trap save_test_evidence EXIT
    build_image runtime dsm232-runtime-checker:local modern/runtime
    build_image security dsm232-security-auditor:local modern/tests/security
    build_image hdmi dsm232-hdmi-tester:local modern/tests/hdmi
    build_image qemu-genl dsm232-qemu-genl-builder:local modern/tests/qemu-genl
    run_logged test-wifi-real-control docker compose run --rm --no-deps test-serial-console \
        python3 modern/tests/wifi/run-real-control.py
    run_logged test-wifi-real-ap docker compose run --rm --no-deps test-serial-console \
        python3 modern/tests/wifi/run-real-ap.py
    services=(
        test-spi test-storage test-sdio test-gpio test-usb test-hdmi
        test-wifi test-wifi-bmi test-wifi-scan
        build-test-qemu-genl test-wifi-hwsim test-serial-console
    )
    for service in "${services[@]}"; do
        run_logged "$service" docker compose run --rm --no-deps "$service"
    done
    # Refresh the verifier using the original kernel and staged files. This
    # service invocation runs the verifier only, preserving the uploaded bytes.
    run_logged kernel-final-verification docker compose run --rm --no-deps \
        -e BUILD_OUTPUT=/work/build-modern-vendor \
        build-modern-kernel python3 modern/verify.py
    cp build-modern-vendor/verification.json "$evidence/final-verification.json"
    python3 - "$candidate" "$evidence/final-verification.json" <<'PY'
import json
from pathlib import Path
import sys
candidate, report = map(Path, sys.argv[1:])
before = json.loads((candidate / "verification.json").read_text())
after = json.loads(report.read_text())
for field in ("sha256", "build_provenance", "port_sources_sha256"):
    if before[field] != after[field]:
        raise SystemExit("Test stage changed kernel evidence: " + field)
for test in ("storage_kernel_tests", "sdio_kernel_tests", "gpio_kernel_tests",
             "usb_kernel_tests", "hdmi_kernel_tests", "wifi_runtime_tests",
             "wifi_virtual_radio_tests", "wifi_bmi_kernel_tests", "wifi_scan_kernel_tests",
             "spi_nor_kernel_tests", "wifi_real_daemon_control_tests", "wifi_real_ap_config_tests"):
    if not after[test]["status"].startswith("PASS on current source"):
        raise SystemExit("Missing fresh software-test evidence: " + test)
PY
    ;;
*) echo "Unknown phase: $phase" >&2; exit 2 ;;
esac
