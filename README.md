# DSM232 full-driver forward port — work in progress

This Linux 7.3 RAM-boot port targets NAND, Wi-Fi, all
DSM232-relevant Cavium/Celestial drivers, HDMI output and the original
G-cluster main application. It is not complete. The first Linux 7.3 RAM boot reached init, and exposed a SPI-NOR probe failure under investigation.

NAND・Wi-Fi・Cavium独自ドライバ・HDMI出力・G-clusterメイン画面の
起動までを対象とする作業ブランチです。まだ完成していません。
ビルド成功を実機動作やメインアプリの起動成功として扱いません。

See [the component status and remaining work](modern/PORT_STATUS.md).

## Linux 7.3 RAM image

The GUI profile packages the kernel, device tree and SDK-based userspace in
`build-modern-vendor/uImage` for temporary U-Boot RAM boot. Local diagnosis uses
the UART console. GitHub Actions release evidence records the exact source
commit and tree, compiler inputs, kernel configuration, device tree and SHA-256
hashes. Hardware validation is specific to the tested image hash.

Repeater ready/topology errors, watchdog overflow and stale-session timing now
request fresh authentication. Downstream information is bounded to its existing
164-byte ABI and checked before publication. Complete real SDK task/ABI controls
and matching native bodies pass, including actual part-one/SHA handoff; hardware
and original main-application startup remain unverified.

Repeater FIFO reads and complete SHA verification now share the checked native
implementation with the SDK. Wide bounded waits, transfer-error propagation,
complete-block hashing and a bounded KSV cache correct original timeout/hash/
overwrite defects. All 0..127 device counts match an independent digest oracle;
9,280 corrected ARM calls and four added native cases pass. Physical repeater
operation and complete application startup remain unverified.

DDC write completion and HDCP transfer errors now propagate through native
and SDK authentication. Failed reads/writes stop before consuming received
data; periodic Ri failure requests reauthentication with encryption disabled.
The complete SDK failure cases and original successful write traces pass with
explicit hardware peers. Physical operation remains unverified.

HDCP part-one authentication now bounds the transmitter's Ri-ready wait in
both native C and the pinned SDK ARM routine. Missing readiness returns the
existing R0 failure without enabling encryption. The modeled boundary/error,
retry and repeater-entry cases pass; physical authentication is unverified.

HDMI task polling now detects a disconnected HPD pin even when its interrupt
edge was lost or cleared. Native event/debounce tests and 224 complete SDK
ARM task ticks cover disconnect, power-down, a different sink and fresh
EDID/HDMI initialization, with explicit hardware peers. Physical output is
still unverified.

DVI initialization now checks mode/input indices before hardware access,
preserves the selected input encoding, and stops without publishing ready or
requesting authentication when TMDS setup fails. Native programming and 376
actual ARM/glibc calls pass with explicit register/reset/time peers. The
board-specific YCbCr input selection remains unchanged; physical output is
still unverified.

Whole-EDID acquisition now validates all advertised blocks and a second base
sample before publishing the cache. HDMI/DVI classification, color/CEC state,
failed refresh and retry use the same native/SDK algorithm. The 168 ARM/glibc
calls include 24 actual SDK task entries, with explicit hardware peers.

The shared master-DDC transport now prevents zero-length FIFO writes and
253-byte timeout wrap, reports terminal controller failures, and bounds busy
completion. The native driver and default SDK preload both use it. Forty HDMI
KUnit cases and 176 ARM/glibc DDC calls pass with explicit hardware peers.

The shared HDMI CEC parser now skips unrelated vendor blocks and validates
block boundaries before publishing a physical address. The native driver and
default SDK preload use the same code; 128 actual ARM/glibc loader calls pass,
including late SDK loading and guarded 128-byte inputs. Physical output and
the remaining EDID/transmitter state machine are still unverified.

TVE enable/disable now propagates clock/reset errors and serializes the complete
HDMI gate/reset sequence with display clock programming. The current evidence
covers 412 Linux cases across 21 groups; physical output remains unverified.

`docker compose run --rm --no-deps test-sdio` checks CNC initialization and
DW command framing through real Linux MMC/SDIO APIs. Its twelve cases include
nine SDK C command comparisons and complete DW-host request handling. They
retain the SDK's disabled HOLD setting;
physical SDIO transfers and Wi-Fi association remain unverified.
Original vendor sources and their hashes are in `modern/vendor-original/`
and `modern/vendor-source-manifest.json`. Ported files are tracked in
`modern/overlay/`, and the actual locally saved Linux source is in
`kernel/linux-7.3/`. Existing minimal-port/vendor branches remain separate.

## Build checkpoint

```sh
docker compose up --build --exit-code-from build-modern-kernel build-modern-kernel
```

The repository is bind-mounted at `/work`; source and `.config` edits survive
container removal. The overlay is copied only when a fresh kernel tree is
initialized. After editing the overlay, apply those edits to the saved source
or move the source/build directory aside before rebuilding.
For a new output directory, `kernel.seed.config` includes the actual rootfs
path before `allnoconfig` so Kconfig can select XZ on the first build.

The build checks:

- Every 512-byte NAND ECC data-bit correction and all double-bit syndromes.
- 10,710 OOB subrange read/write comparisons and both flash-BBT definitions
  against the actual SDK, using current MTD helper code.
- 600 SDIO bus/timing/clock/power combinations against the actual SDK,
  including the CNC-specific sample/drive phase write missing from dw_mmc.
- 22 media/DMA carveout values against the original vendor kernel config.
- Actual enabled kernel features and linked driver entry points.
- DT RAM versus the vendor fixup, embedded initramfs and U-Boot CRCs.

```sh
docker compose run --rm test-irq
```

This executes the real Linux IRQ core under UML with synthetic irqchips.
It reproduces the old hierarchy-mapping failure and verifies registration
and dispatch for the source replacement. It also tests GPIO IRQ lifecycle,
poll events, the actual character frontend's usercopy/error paths and Linux's
unpacking of the selected XZ/CRC32 initramfs format (13 cases total).
It does not boot the DSM232 SoC.

```sh
docker compose run --rm --no-deps test-storage
```

Ten NAND cases run the complete CNC controller hooks/probe with the actual
Linux NAND/MTD/ECC/OOB/flash-BBT code. They cover identification, BBT creation
and reuse, bad-block persistence, page/OOB transfer, correction/error reporting,
program/erase failures, mapping/scan retry and CE release on timeout. Real
JFFS2 creates and synchronizes a file in an MTD partition, then reads it after
unmount, controller reprobe and read-only remount. NAND data, register/ready
state and ECC registers are synthetic RAM-backed fixtures. Physical flash,
electrical timing, hardware ECC and device persistence remain unverified.

```sh
docker compose run --build --rm --no-deps test-display
```

This runs five real-kernel fbdev/VT interface cases under UML, using the
production framebuffer operations table and test RAM. It checks information
ioctls, read/write, pixel/MMIO mappings, invalid ranges and real virtual
terminal graphics/text transitions. The CNC driver now installs the current
mmap/read/write helpers; Linux 7.3 removed the fallback the SDK relied on.
VT support is retained for the unchanged DirectFB configuration. These
tests verify software interfaces; HDMI output and app startup need hardware.

Eight additional display-feeder cases exercise its production initialization,
cleanup, IRQ, character frontend and framebuffer vblank-arm/bind routines.
Twenty resource/node failure points unwind and retry; real character-device
opens and Linux locks/usercopy/waitqueues check error routing, invalid minors,
control/removal concurrency and vblank wakeups. Resource APIs, status registers
and mode-setting callbacks are fixtures. The framebuffer waits for a ready
feeder; failed mappings/IRQ registration cannot leave a usable broken display
node, and binding a framebuffer preserves existing waiters. No transmitter
or video firmware runs in these tests.

Four further cases execute the complete TV-output ioctl and video-position
bodies through real VFS callbacks. They compare 632 original SDK snapshots
executed as ARM1176 code: 568 match unchanged and 64 include explicit fixes
for a third-layer write beyond the two-record firmware array and swapped
800x480/1440x900 video rectangles. Invalid modes/bindings, absent video mapping,
getter copy faults and unaligned user buffers are checked. Clock/register and
firmware replies are fixtures; handshake recovery and HDMI pixels need hardware.
The display test image extends the normal builder with QEMU user emulation.

```sh
docker compose run --build --rm --no-deps test-media
```

Seven real-kernel audio cases exercise misc/VFS file lifetime and the actual
firmware-loader/upload code using the SDK binaries. They cover shared file
references, first/last open, byte-accurate uploads, missing/invalid images and
I/O-idle timeout/retry. The old audio open method misread the current kernel's
miscdevice pointer as an instance counter; that corruption and skipped load
are fixed. Registers and stop/power callbacks are synthetic; actual sound
output and firmware execution remain unverified. SDK runtime preparation is
required before using `--no-deps` on a fresh checkout.

The same command also runs nine video cases using real char/VFS/firmware
paths. They check concurrent first opens, complete firmware publication,
missing/invalid images and reload/cache behavior. The actual SDK upload
function and shared-memory initialization block are compiled independently;
MCU/shared memory and SRAM results match the port. Video open, reload and
last release now share a lifecycle lock and propagate load errors. This
does not verify physical video decoding or G-cluster startup.

Eight transport (xport) cases compare the real SDK firmware uploader and
mailbox routines with the port. They check the original images and all 13
buffer-setup commands, missing/invalid images, response timeouts, cleanup and
concurrent command exclusion. Firmware upload and buffer setup now share the
command lock, return errors and wait for the final setup acknowledgement.
The fixture uses real Linux firmware loading and locks with synthetic MMIO
and MCU replies; input DMA, descrambling and playback remain unverified.

Three further cases exercise the production xport platform setup/cleanup
with modeled resource APIs. Failures at 11 setup stages and each of the 66
device creations unwind correctly and allow retry. Character operations are
published after DMA, firmware context and IRQ setup; cleanup masks/frees IRQs
before unmapping, preserves the static register mapping and removes only
created nodes. Physical platform registration and IRQ behavior remain untested.

Twenty input-interface cases exercise the production xport write/poll/readiness
code with real wait queues, signals, semaphores and usercopy. Short writes
now return the accumulated byte count; busy nonblocking writes return EAGAIN
or the completed prefix, and a signal preserves transferred bytes. Changing
input mode wakes blocked writers, and invalid mode/engine IDs return errors. Both
channels poll the correct capacity through engine zero. The original disabled
DMA readiness path leaked its semaphore; the new advisory check does not
sleep or own a lock. Payload DMA writers and registers are fixtures here;
the full DMA payload helpers are checked separately below.

Input control and each write chunk now share a mutex, released while waiting
for space. A waiting write reselects the current backend/packet format; after
partial progress a configuration change returns the completed prefix. Format
updates wait for the MCU command acknowledgement before publishing file state.
A send/ack timeout preserves the previous software format and blocks data/poll
until an acknowledged retry; invalid user arguments do not change live state.
Tuner mode clears the DMA format bits, and descriptor-mode changes preserve the
other channel's configuration.

Thirty-seven further cases compile the complete production DMA code under UML with
real usercopy/locks and RAM-backed I/O. Nineteen successful scenarios match
snapshots from the original SDK C compiled and executed for ARM1176, including
the original 16-byte descriptor ABI, big-endian words, ring wrap and list
rotation. Copy/allocation failures leave incomplete data unpublished, ring and
descriptor bounds are checked, and large writes split at packet boundaries.
The media test image adds QEMU for this reference execution; build the normal
kernel-builder image first. These tests do not run a physical DMA engine.
Additional cases execute the production channel open/release, raw-head and
enable entry points. Active transfers reject reset/abort/second submission;
empty enable cannot publish address zero. The SDK's userspace-built lists
remain supported with bounded chain validation and an explicit reset when
handing their buffers back to kernel writes. Duplicate input opens are rejected,
opening the other input preserves queued lists, and close preserves active
buffers until completion. Real competing kthreads check writer/start exclusion.
These entry-point cases use manual file contexts and synthetic registers.
Mode/clear operations and raw configuration writes also reject queued lists,
active heads and undrained input rings. An idle mode switch resets both pointer
protocols before enabling the selected input. Competing threads verify direct
usercopy cannot overlap a native/raw mode change and interrupted control returns
ERESTARTSYS. Raw DMA start/direct commits respect uncertain-format faults too.
The same harness now compiles the actual MCU mailbox, firmware loader and
reinitialization coordinator alongside the complete DMA code. Reload requires
disabled inputs, no queued/in-flight DMA or ring data, and all 16 AV plus 63
filter outputs disabled. The input lock, engine reservation and MCU lock remain
held through loading/setup. Both input formats are acknowledged and idle ring
pointers reset before readiness is published. Native/raw format updates share
the persistent cache, so reload/reopen and actual writes retain M2TS/204-byte
settings. Missing images preserve a ready context; partial setup gates data
until a successful retry. Diagnostic loadfw leaves data blocked until allocbufs
or full initialization completes. Existing outputs must be configured again
after an explicit firmware reload, as the MCU state has been reset.

Twelve new cases cover every output's busy status, held real firmware requests,
competing writes/control/initialization, interrupted waits, restored formats,
setup/type acknowledgement timeouts and full retry. MCU restart/acknowledgement
is modeled; firmware instructions and physical transfers are not executed.
Live-tuner/close-time hardware quiescence, physical MCU restart/stuck-live-mailbox
recovery, DMA, IRQ and playback verification remain open.

Thirty-one filter cases register the production character callbacks with real
Linux VFS/usercopy and file references. All 63 filters and four output types
produce the same MCU command words as the manifest-checked SDK control bodies
(252 vectors under UML). Reset/type/PID/mask/CRC/enable/disable operations now
propagate failures and keep complete MCU transactions serialized. Type state
is published after acknowledgement; six mask words use explicit unaligned
little-endian loads. A failed reset does not publish new pointers or an open
file. Duplicate opens return EBUSY and shared file references retain ownership
until final release.

Enable initializes pointers and clears stale interrupt status while stopped,
then preserves the first frame/status arriving before its acknowledgement.
Repeated enable and a late-ACK retry keep unread data. High filters share one
IRQ mask until their last user stops; the actual IRQ handlers wake all 63 Linux
waitqueues in a synthetic-status test. Clear pauses the MCU before touching
the mapped buffer, uses adjacent buffer boundaries and resumes an initially
enabled output. A timed-out pause can complete late; retry preserves the
observed stopped state and explicit enable restarts it. CRC-save can be cleared.
Fourteen additional payload cases validate ring addresses/phases before I/O,
copy through staging memory and commit RP only after successful usercopy.
Partial PES reads retain their remaining bytes; zero-length video PES waits for
the following packet rather than being clamped to six bytes. Section size,
malformed buckets, resynchronization, full-ring overflow, usercopy/allocation
faults and competing reader/poll/clear threads are covered. Poll/query never
consume data. Twenty-one original SDK payload scenarios execute as ARM1176
code: 17 retain their results/bytes/pointers, and four reproduce then correct
legacy data-loss/read-size bugs. These are synthetic stream/memory tests;
physical publication/cache behavior, IRQ delivery, MCU filtering and playback
remain unverified.

Seven security-integration cases compile the actual security frontend/core
and xport key handlers under UML. Odd/even requests now use the security
provider and share its complete transaction lock with sec_io/crypto_chl*.
Sixty-four key traces match the actual SDK C. Real misc/VFS, usercopy, mutexes,
krefs and workers check invalid requests, firmware errors, concurrent sec_io,
interrupted waits and removal while a key request is in flight. Xport no
longer maps the security mailbox independently or reports failed keys as
success. Firmware/IRQ-resource responses are fixtures; crypto execution and
encrypted playback still need hardware.

`build-modern/verification.json` records a successful **build checkpoint**.
An interrupted/failed build removes that record. Factory calibration/MAC preparation and nl80211 userspace are integrated.
The source security-driver replacement is now linked; remaining optional
peripherals and physical vendor startup are still in progress.
The generated `uImage` is the experimental RAM-boot image.

The SPI NOR path bounds native-CS FIFO stalls and rejects impossible FIFO
levels. `docker compose run --rm --no-deps test-spi` passes thirteen Linux
SPI/NOR/MTD cases with modeled registers and flash; the original core fails
four controls. This checks software recovery and partition operations, while
physical flash access and board boot remain unverified.

## Full original-userspace RAM image

```sh
ROOTFS_PROFILE=vendor BUILD_OUTPUT=/work/build-modern-vendor DSM232_START_MODE=gui docker compose run --rm build-modern-kernel
```

Outputs are in `build-modern-vendor/`. This preserves the SDK GUI/client/glibc,
rebuilds the real wlanmgr for nl80211, and builds static hostapd/wpa_supplicant
2.12 with libnl 3.12.0. Original country calibration, factory MAC/checksum
and signed wireless-regdb 2026.09.03 are used before loading current Wi-Fi
modules. Source archives and extracted source stay in `kernel/`;
userspace build configs stay in `build-modern-vendor/userspace/`.

The shipped fw-3.bin exposes one interface to ath6kl. The rebuilt wlanmgr
uses it as wlan0 for STA or wlan1 for AP, stopping previous daemons before
renaming the down interface. Concurrent STA/AP is not implemented. The manager
selects an AP channel through nl80211. The 744 firmware/runtime software checks
run during builds (or separately with `docker compose run --rm test-wifi`).
A separate Linux mac80211_hwsim guest passes scan, AP, association and DHCP
integration with virtual radios. Physical SDIO, firmware/RF operation and AP
communication still require hardware.

Factory get/gets use a checked ARM reader: the SDK tool returned status 1 even
after valid output, which stopped Wi-Fi initialization. The exact SDK executable
remains at /dlink/env.sdk for other commands. Factory mode parsing is bounded;
98 ARM file/CLI/startup checks pass with RAM MTD fixtures and explicit network
substitutes. Physical factory reads/writes and application startup are unverified.

The rebuilt command client/daemon reports actual completion for wlanmgr jobs,
uses request IDs and deadlines, and retains the SDK raw-command protocol. The
82 command cases also pass as ARM1176 programs under QEMU; legacy long-job
semantics and other tool modes remain available through the retained SDK code.

The manager's default-gateway reader uses a bounded NETLINK_ROUTE dump and
selects the lowest-metric main-table IPv4 gateway on its own interface. Errors
stop network setup before DHCP. The 69 route checks also pass as ARM1176
programs against the host kernel; a fifth virtual-radio case checks the actual
DHCP station gateway despite a preferred on-link route on loopback. A sixth
case sends actual IPv4 packets between the station and AP in separate network
namespaces; these remain virtual radios.

The SDK DHCP client ignores configuration-hook failures. The rebuilt manager
now requires a private checked completion and matching applied IPv4 settings.
The new hook checks address/route/DNS/UI results, and failed startup invokes the
managed PID/name-checked DHCP stop. The 81 fixture cases also pass as ARM code.
Thirteen virtual-radio cases include the saved SDK ARM DHCP client, shell/tools,
the production ARM startup/event helpers, actual renewal and a real DNS-write
failure rejected even though the SDK client exits zero. The GUI itself is not
run by those tests.

The added scenario runs the exact GUI-profile ARM wlanmgr and ARM
wpa_supplicant through WPA2-PSK/CCMP association, saved-config restoration,
SDK ARM DHCP, DNS/FIFO completion and actual IPv4 data. Factory bytes and
saved peer credentials are explicit VM fixtures; the GUI is still untested.
A hash-pinned, opt-in test QEMU forwards nlctrl/nl80211 to the real VM kernel
because stock QEMU rejects Generic Netlink. Build it with
`docker compose run --rm --build build-test-qemu-genl` before running
`docker compose run --rm --no-deps test-wifi-hwsim`.

The periodic keepalive sends fresh, matching 64-byte ICMP echo requests. It
refreshes the selected interface's gateway each round, rejects malformed/stale
replies, bounds response waits and sleeps after send errors. Its 78 checks also
pass as ARM1176 code, including two real host-loopback replies; the virtual-radio
guest additionally receives two replies at the production 30-second interval.
These results do not establish physical Wi-Fi or G-cluster startup.

Default init opens a serial rescue shell. The command above embeds startup
mode `gui` into the appended DTB; old bootloader ATAGs do not override it.
With this profile, kernel argument
`dsm232.start=gui` invokes the real tvcenter, waits for its readiness, then
starts `/dlink/remote/dsm232 wlan0 sta 0` and checks it after 30 seconds.
Logs go to `/tmp/gcluster-check/`; initial saved configuration is copied from
a read-only JFFS2 mount to RAM. Process survival alone does not verify the
HDMI picture, input, association or game-client launch. `dsm232.start=vendor`
selects the SDK's normal init path, whose complete behavior is still untested.

The full image now uses XZ/CRC32 initramfs compression (1 MiB dictionary).
At this checkpoint it is about 23.1 MB and fits the old NAND boot command's
fixed `0x18e0000` (26.1 MB) read length. Every prepared file/symlink and its
mode is checked after decompression; SDK applications/drivers were not cut
to reduce size. `verification.json` records the actual image-size margin.
The USB factory wrapper is checked with the original SDK tools and ARM updater
against file-only NAND peers. Physical NAND installation/boot remains unverified.

## Original application audit

The locally saved original SDK userspace is in `runtime/vendor-rootfs/`.
It is not committed. The main GUI is `/dlink/remote/dsm232`, launched by
`/dlink/remote/remote.sh`; `/GCG/gcclient` is the game-connection client.
`tvcenter` must initialize display devices and signal readiness first.

```sh
docker compose build check-main-app
docker compose run --rm --no-deps check-main-app
# Audit the full image userspace too:
docker compose run --rm --no-deps -e AUDIT_ROOTFS=/work/build-modern-vendor/rootfs -e AUDIT_NAME=vendor-profile-main-app-audit check-main-app
```

This checks ELF dependencies and executes the real ARM programs in an isolated,
network-disabled QEMU user-mode chroot. It does not emulate CNC1800L hardware
or execute the newly built kernel. No fake hardware-success stubs are used.
Logs and `main-app-audit.json` are saved in `runtime/reports/`.

Current observed boundaries: `gcclient` exits without
`/runconfig/gcclient_setting.ini`; GUI startup reports missing GPIO/framebuffer
access; `tvcenter` waits without its board devices. None is a startup pass.
The GPL SDK has no default gcclient_setting.ini; the real device may retain it
in /runconfig. The crypto-channel source replacement is compiled and linked,
but its real security firmware/DMA/IRQ behavior remains untested.

```sh
docker compose build test-security
docker compose run --rm --no-deps test-security
```

This separately checks the recovered security register protocol and real
source ioctl/read/write frontend against the SDK GPL module's original ARM
code on synthetic registers. All 6,837 software checks pass; it does not
emulate protected playback or confirm application startup. Source hashes and
the scope of each test are recorded in `runtime/reports/` and described in
[the port status](modern/PORT_STATUS.md).

## HDMI control ownership

The SDK's `libcstvout` programs the HDMI transmitter through `/dev/mem`;
the shipped kernel config did not enable the alternative HDMI driver.
The port retains that userspace ownership by default to avoid two competing
control loops. The kernel HDMI/EDID/CEC implementation is compiled and can be
selected explicitly with `hdmi_api.kernel_control=1` for separate testing.
The display feeder/framebuffer and media ABI are still required in both modes.

The vendor profile preloads `libcnc-hdmi-compat.so` with the native mode
conversion/timing tables and a complete 100-byte VIC table. Its libcstvout
copy has ten reviewed read-only data-byte corrections for 1080p25 and PC
modes; the saved original SDK is retained. Actual SDK ARM execution and
glibc loader binding are checked by
`docker compose run --build --rm --no-deps test-hdmi`, including 526
original/patched mode/DE vectors and 124 late-loading mode cases. The shim
also supports SDK clients loaded later with LOCAL or GLOBAL visibility and
uses the existing SDK loader API without retaining unloaded state pointers.
Physical display remains unverified; see
[the HDMI test scope](modern/PORT_STATUS.md#tests).

実機でのNAND読み書き、Wi-Fi接続、HDMI表示、メイン画面起動は未確認です。
各項目が実装・検証できるまで、このブランチを完成扱いにはしません。

Upstream sources: [ARM legacy helpers](https://docs.kernel.org/arch/arm/kernel_user_helpers.html),
[hostap releases](https://w1.fi/releases/), [libnl](https://github.com/thom311/libnl/releases),
[wireless-regdb](https://www.kernel.org/pub/software/network/wireless-regdb/).
Archives are pinned by SHA-256 in the version manifests.
