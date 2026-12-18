# Full DSM232 port: work in progress

Goal: NAND, Wi-Fi, all DSM232-relevant Cavium/Celestial drivers, HDMI output,
and the actual G-cluster application startup. Compilation is not completion.
The first 7c140c8 RAM boot reached Linux 7.3, NAND/SDIO initialization and
USB-memory enumeration; full peripheral behavior and main-application startup
remain unverified. That boot exposed a SPI-NOR probe failure, addressed below.

This source snapshot contains the Linux 7.3 DSM232 RAM image and hardware tests.
The GUI profile uses UART for local diagnosis. Source and artifact identities
are recorded by the GitHub Actions build.

| Branch | Scope | Evidence / limit |
| --- | --- | --- |
| `kernel/vendor-2.6.32.71` | Original vendor BSP baseline | Preserved separately; no hardware result is implied |
| `kernel/port-6.18.59` | Earlier minimal 6.18 port | Boot infrastructure build; full peripheral port is on the branch below |
| `kernel/mainline-7.3-build` | Earlier minimal 7.3 port | Boot infrastructure build; full peripheral port is on the branch below |
| `kernel/full-port-7.3` | This full driver/application port | Rescue and GUI ARM builds, 412 current Linux cases and SDK/runtime comparisons; physical functions and main-app startup unverified |
| `kernel/full-port-6.18.59` | Separate full 6.18 driver/application port | Same driver scope and shared HDMI/NAND/Wi-Fi/GPIO corrections, separate 6.18 API adaptations and builds/tests; physical functions and main-app startup unverified |

## CNC1800L SPI halfword access correction (hardware retest pending)

The first 7c140c8 hardware boot failed SPI-NOR probing with EINVAL. Read-only
controller snapshots showed that 32-bit reads repeat the low halfword:
CTRLR0=0x03c703c7, SSIENR=0x00010001 and BAUDR=0x00080008, while native
halfword reads return 0x03c7, 1 and 8. A restored, volatile threshold probe
confirmed that TXFTLR saturates at 31 (32 FIFO entries). With replicated word
reads, the generic FIFO discovery rejects its very first threshold write:
0x00010001 is not 1, producing FIFO depth zero. The existing bounded-memory
operation guard then correctly refuses the transfer with EINVAL.

The pinned-source patch adds optional native-halfword control access and a
CNC-specific MMIO initializer; other controllers keep their original 32-bit
control access. Memory-operation FIFO/status polling also uses that width.
The CNC DT declares native halfword data access. FIFO depth and NOR model
remain detected, with no forced hardware identity or successful-read fallback.

The fourteenth real-Linux SPI/NOR case includes the exact production CNC
initializer and normal FIFO discovery, with the observed repeated-halfword bus
behavior modeled explicitly. Old 32-bit access discovers depth zero; native
halfword access discovers 32, binds the actual Linux NOR driver against the
existing synthetic JEDEC fixture, reads MTD data and recovers from a bounded
RX stall. The original thirteen cases and four expected original-loop failures
are retained. This is software evidence; the corrected physical SPI probe,
actual flash geometry/content and factory calibration still require retesting.

## Source inventory and implementation order

`vendor-source-manifest.json` records SHA-256 and size for the vendor source
files saved verbatim in `vendor-original/`, including files outside
`drivers/celestial/`. Generic upstream backports in the SDK (e.g. HID/input)
are already superseded upstream; they must not be mistaken for unique SoC IP.

| Component | Source | Current state / remaining verification |
| --- | --- | --- |
| Boot timers | `drivers/clocksource/timer-cnc1800l.c`, original `cnc1800l_time.c` | Complete early-timer initializer and callbacks checked with real Linux clock ownership and IRQ dispatch. Eight Linux cases, 64 original SDK oneshot traces and 256 stable counter comparisons pass. Thirteen failure/retry stages, early IRQ, rollover, duplicate-node and zero-threshold handling covered. Global timekeeping publication and MMIO are modeled; native boot, physical clock rates and tick accuracy remain unverified |
| NAND | `drivers/mtd/nand/cnc_nand.c`, board `nand.c` | Raw-NAND `exec_op` preserves vendor ECC, OOB offsets and two-byte/two-page factory-marker scanning. Thirteen Linux NAND/MTD/JFFS2 cases pass, including short and long ready waits, seven SDK factory-scan comparisons and cached partial-sector writes. The previous RAM build read the original 32 MiB kernel partition with matching SHA-256 and mounted JFFS2 read-only. Speed after the wait change and physical writes remain unverified |
| GPIO + GPIO IRQ | `drivers/celestial/peripheral/cnc18xx_gpio.c` | gpiolib/irqchip port implemented with reversed DDR and IRQ polarity preserved; old character-device ABI shares native descriptors and IRQ backend. Legacy registration checks errors, rolls back resources and gates opens until ready. Ten additional Linux cases cover all 64 VFS pin interfaces, 197 registration failures/retries, retained cdev references, SDK ARM API/IRQ comparisons and native/legacy ownership; physical pins/chained IRQ remain unverified |
| SDIO host | `drivers/mmc/host/mshci*`, board `mshci.c` | dw_mmc glue implemented; SDK clock/pinmux, CLKSEL phases and commands without HOLD preserved; FIFO offset 0x100 and GPIO10 reset sequencing described in DT. 600 set_ios comparisons and twelve Linux MMC/SDIO cases pass: five command/init cases plus seven complete DW-host cases with modeled card/FIFO/DMA/IRQ delivery, including nine SDK C command comparisons. Physical enumeration/transfers, ARM DMA/cache behavior and Wi-Fi operation need hardware |
| Wi-Fi | SDK olca32 + upstream ath6kl | Current ath6kl modules, original firmware, checked country/MAC board-data preparation, signed regulatory DB and nl80211 startup integrated. Shipped fw-3.bin permits one interface: wlanmgr selects STA as wlan0 or AP as wlan1 by renaming the down interface; no concurrent STA/AP. 744 firmware/runtime software cases, 78 ARM ICMP-monitor cases, 81 ARM checked-DHCP fixture cases, 82 ARM command-client/daemon checks, 98 ARM factory-reader/startup checks, 69 ARM gateway-reader checks, a 70-case ARM scanner fixture, thirteen Linux virtual-radio cases, two actual ARM-supplicant control cases, two ARM-hostapd parser cases and two Linux BMI cases (real firmware and 475 transfer faults), and nine Linux scan-command cases (19 send and 19 buffer faults) pass. Five ignored upload results now propagate errors. SDIO transfers, target firmware execution, STA association, AP communication and throughput need hardware |
| Clocks / pinmux | `cnc1800l_power_clk.c`, `cnc1800l_mux.c` | Media clock helpers and /dev/cs_pwr share native USB/SDIO/security syscon access; twenty-one clock/power cases and 11,004 SDK snapshots pass with three explicit reset corrections. Legacy mux helpers share a 16-bit syscon regmap with native I2C/SDIO; working character registration, checked rollback and bounded proc parsing. Seventeen legacy/VIB cases and eleven native bus pinctrl/transaction cases pass, with 1,372 SDK legacy snapshots (28 corrected) plus 24 matching native-function snapshots; native DT probing and physical register effects remain unverified |
| Display feeder + framebuffer | `drivers/celestial/df`, `drivers/video/celestial` | Forward-ported and linked, with framebuffer carveouts and userspace ioctls retained; current I/O-memory mmap/read/write callbacks installed and SDK VT support retained. Five real-kernel fbdev/VT interface plus eight display-feeder lifetime/IRQ/character and twelve TVE-control/prefix cases pass. Mode controls compare 632 ARM1176 SDK snapshots with explicit bounds/geometry/pinmux-order corrections. Display readiness, resource failure rollback and waiter ownership are checked; all 22 carveout values match the original build; HDMI pixels need hardware |
| HDMI / EDID / CEC | `drivers/celestial/hdmi` | Default SDK hardware ownership retained with checked mode/table/EDID/DDC/DVI code and HPD polling; opt-in native control has matching fixes and serialized events. Forty Linux cases, 224 full SDK HPD task ticks, 416 Ri authentication/task calls and the earlier mode/EDID/CEC comparisons pass with explicit hardware peers. The pinned SDK has guarded worker/mode corrections, a bounded Ri loop and checked transfer exits. The added 9,280 corrected ARM SHA calls cover every 0..127 device count with independent digests and bounded FIFO/cache/error handling. Physical clock/EDID/HDCP/CEC/pixels, application startup remain unverified; ready/topology/watchdog and bounded information are additionally covered by 2,240 corrected ARM records |
| Audio / video / xport / blitter | `drivers/celestial/{audio,video,xport,graphics}` | Forward-ported and linked including original algorithms and ioctl ABI. Audio/video firmware ownership is serialized across first/last files and video reload; image validation and error propagation added. Audio misc_open semantics and bounded I/O-idle waiting fixed. Fifteen audio control/resource cases pass, including 144 original C comparisons, faultable usercopy and SDK-compatible notification acknowledgement. Ten separate video-control cases check usercopy, notifications/poll and complete IRQ bodies against 8,320 original-C ioctl and 672 IRQ vectors, with enabled decode-finish correction. Twelve native video resource/lifetime cases additionally check ready publication, thirteen failure stages, held files and pinned display/firmware transactions. Xport firmware/setup locking, platform cleanup, write accounting, readiness/poll, shared DMA producer/open lifecycle, input-control exclusion, firmware retry, filter control/IRQ/clear handling and bounded TS/section/PES reads implemented. 123 media cases pass under UML with the separate real-kernel and fixture scopes described below. Physical filter publication/stream validation, live-tuner/close-time hardware quiescence, physical MCU restart/stuck-live-mailbox recovery and codec/stream/DMA hardware behavior remain open |
| Blitter DMA / rendering | `drivers/celestial/graphics`, saved `libcsblit.so` | Coherent DMA and per-file ownership, real range-checked mmap/VMA lifetime, deferred idle/empty retirement, checked publication and bounded command/idle waits implemented. Eighteen Linux cases, 384 original ARM C command/layout vectors, 81 FIFO fault/retry prefixes and 288 original-glibc SDK mapping cases pass; GUI embeds the exact one-instruction fd-routing correction. Physical noncoherent DMA, reset/FIFO quiescence and rendered pixels remain unverified |
| I2C | peripheral char API + `drivers/i2c/busses/i2c-cnc18xx.c` | Native adapter and legacy char/EEPROM backend share controller ownership and the adapter bus lock; bounded polling, SDK reset/enable/STOP recovery order and FIFO-fault reporting implemented. Nine real-Linux I2C integration cases include 40 original SDK command/timing comparisons; physical bus transfers need hardware |
| SPI NOR | `drivers/mtd/devices/spidev_cnc18xx.c`, board `spi.c` | Upstream DW SPI + SPI NOR for the matching IP, original mode 3/read clock/partitions retained. Native-CS FIFO stalls are bounded using monotonic time, and impossible FIFO counts fail. Thirteen real-Linux SPI/NOR/MTD cases pass with synthetic registers/FIFOs/NOR; the original core fails four negative-control cases. DT aliases preserve SDK MTD indices independently of probe order. Physical flash geometry, transfers, chip-select timing and boot need hardware; the originally disabled raw SPI char ABI is not implemented |
| USB EHCI / OHCI | `drivers/usb/host/*cnc18xx.c`, board `usb.c` | Shared reset/ULPI before current EHCI/OHCI children probe; checked child ownership/publication, owned EHCI configuration copies and masked failure rollback. Eleven Linux cases, 64 SDK startup/stop snapshots and 256 EHCI mode vectors pass with synthetic registers. Original capability offset 0x100 retained; real HCD/root-hub/device enumeration, transfers and physical controllers remain unverified |
| USB input / controllers | SDK HID/joystick selections, current upstream replacements | All SDK-selected HID drivers and selected rumble paths retained, plus generic USB HID, hidraw/hiddev, Xbox, USB iForce, mouse/event/joystick and uinput interfaces. Parent-menu/LED dependencies are explicit so clean configurations retain these drivers; entry points are linked and checked. Physical controllers remain untested |
| Ethernet | `drivers/net/cn100` | CN100 current-kernel module built and embedded; netdev/ethtool/NAPI/timer/MDIO APIs ported, DMA ordering and bounded ring validation added. Original DSM232 config disabled this MAC, so its DT node remains disabled. PHY/link/traffic are untested; USB Ethernet is a separate upstream path |
| Watchdog | `drivers/celestial/peripheral/cnc18xx_wdt.c` | Connected to real Linux watchdog core: exclusive open, magic close, nowayout and seconds-based timeout ABI; MMIO resource ownership, ready gating and checked publication/unwind. Nine Linux cases and six original SDK C interval-code comparisons pass. Original start/feed/stop and atomic halfword restart sequences retained; nominal intervals, physical countdown/reset and clock accuracy require hardware |
| Smart Card | `drivers/celestial/peripheral/cnc18xx_sci.c` | MMIO claim/map, IRQ ownership, checked frontend publication, exclusive VFS sessions and generation/lifetime guards implemented. Fourteen Linux cases cover six initialization failures/retries, 128 SDK math vectors, 64 SDK init traces, real IRQ/tasklet/VFS/usercopy, 1,400 modeled FIFO transmit bytes and stop-time read/write wakeups. Zero/overflow divisors, unbounded mode waits and FIFO completion corrected; physical card/ATR/protocol/timing remain unverified |
| Front panel / secure ID | `drivers/celestial/peripheral` | Code ported and linked; FPC and secure-ID bind only to explicit DT nodes (absent on DSM232, as originally disabled). Physical behavior needs hardware |
| Optional VGA switcher | `drivers/celestial/peripheral/vga_switcher.c` | Ported using current GPIO descriptors, IRQs, timer and platform APIs; object compile passed. Requires configuration and an explicit DT circuit description; not linked into DSM232 profile |
| PCMCIA | `drivers/pcmcia/cnc18xx_socket*` | Banked CI byte/attribute/common/I/O frontend ported with current platform/GPIO/procfs/usercopy APIs; optional module embedded, DT disabled as originally. 98,952 protocol checks match actual vendor helper code or range validation. Generic kernel PC Card mappings require separate core integration; CI hardware/reset/status polarity remain unverified |
| SATA / CNC1800H-only code | `drivers/ata/cnc18xx_sata.c` | Not a DSM232 device: original machine Makefile links sata.o only for CNC1800H, not CNC1800L; driver identifies cnc1800h-sata and uses H-specific PHY/DMA addresses. Original DSM232 config also has ATA disabled. Inventory retained; no H-only registers are touched on L |
| Security | SDK GPL `cncsec.ko`, `sec1800l_blob.ko` | Current source replacements compiled/linked: real /proc/blob memory, sec_io and crypto_chl0..2, mailbox/key protocol, channel/DMA/IRQ and checked SDK ioctl ABI. 6,837 software checks pass against original ARM code or explicit boundary cases. Real security firmware, keys, DMA, IRQ and encrypted playback still require hardware. No old binary module is forced into the new kernel |
| G-cluster startup | `/etc/normalrc`, `/dlink/tvcenter`, `/dlink/remote/dsm232`, `/GCG/gcclient` | Original rootfs and full RAM-boot profile built. All 66 ELF dependencies resolve; real ARM1176 QEMU user-mode runs reach board-device failures (GUI exit 14, tvcenter timeout) and missing gcclient configuration (exit 255). No main-app startup pass. start-gcluster collects real board readiness/process logs; physical boot/HDMI/input/network remain unverified |

## Important compatibility details

- 2 KiB-page NAND's old OOB layout reserves bytes 40..63. With 1-bit/512-byte
  ECC it consumes the **first** 12 of those bytes. The modern default of
  putting 12 ECC bytes at the end of the OOB would break existing data.
- GPIO DDR bit one means input, unlike generic DW APB GPIO. GPIO IRQ polarity
  bit one means low level. Both follow the vendor implementation.
- The SDIO block matches DW MSHC, but its FIFO is at 0x100. It needs the
  vendor pinmux at 0xb2110024 and clock-enable write at 0xb2100140. Its
  CNC-specific CLKSEL at 0x9c must be written on every set_ios, including
  1-bit identification: 0x00010001 for SDR, 0x00020002 for the SDK DDR modes.
  Generic dw_mmc handles CTYPE/UHS_REG but does not supply that phase write.
- Merely enabling ath6kl without that host/power path does not enable Wi-Fi.
- SPI NOR's 4 KiB-sector preference is explicit, matching the SDK SECT_4K
  path on supported flash and the 8 KiB boot-environment partition alignment.
  Defaulting to 64 KiB erase sectors could make those partitions read-only;
  the actual chip/erase behavior still needs hardware verification.
- `normalrc` first starts `tvcenter` and waits for `/var/tvcenter_ready`
  (and on first boot `/var/hdmi_plug`) before continuing. A loader check
  or a process that fails its first device open is not application startup.
- The shipped DirectFB configuration enables VT handling and uses fbdev.
  Its original source calls dfb_vt_initialize before mmap of the framebuffer;
  its Orion accelerator also maps MMIO through the framebuffer device.
  VT/VT_CONSOLE and console translations are now explicitly retained.
  Linux 7.3 no longer supplies the old generic fbdev mmap/read/write fallback:
  FB_DEFAULT_IOMEM_OPS and its FB_IOMEM_HELPERS selection must be installed
  in the CNC driver, or these userspace operations fail despite compilation.
- Current misc_open puts the miscdevice descriptor into private_data before
  calling a driver's open method. The SDK's 2.6.32 misc code did not do so.
  The old audio method interpreted that descriptor as its instance counter,
  skipped firmware loading and could modify/free the registered descriptor.
  It now counts VFS files under a lifecycle mutex and leaves that descriptor
  intact. Duplicated/forked descriptors share their VFS file reference; only
  the first open loads firmware and the last release stops/releases it.

## Tests

`docker compose run --rm --no-deps test-spi` compiles the complete pinned DW
SPI core into a Linux UML test and executes its controller registration/removal,
configuration and native-CS memory callbacks through real SPI bus, SPI-mem,
SPI NOR and partitioned MTD APIs. Thirteen cases pass with Lockdep and
DEBUG_ATOMIC_SLEEP. Synthetic registers/FIFOs, CS/status/NOR responses, an IRQ
chip and the configured 94.5-MHz source replace physical hardware. Successful
allocations, IRQ allocation/request/free, runtime-PM accounting and monotonic
timekeeping are real Linux operations; one DW buffer allocation failure is
explicitly injected. The parent is powered through real PM APIs without
physical power callbacks. Generic SPI transfer IRQ/DMA paths and the native
DT/platform probe are not exercised by this memory-operation suite.

The NOR model advertises JEDEC c2:20:10. Actual Linux NOR discovery creates
three partitions matching the SDK's 48/8/8-KiB layout. Tests check mode 3,
94.5-MHz / 8 = 11.8125-MHz configuration, an 8-KiB environment read, 4-KiB
erase, a four-page program/readback, read-only boot protection, partition
bounds, allocation failure, single-I/O restrictions and the 65536-byte input
size limit. A lower-clock case tolerates delayed FIFO progress using its
computed wire-time budget. This model's part/geometry is not a physical
DSM232 chip identification or evidence of its stored factory settings.

The upstream native-CS callback had unbounded TX-full and RX-empty loops
while local IRQs/preemption were disabled. The port now checks a monotonic
budget of twice the transfer's wire time plus 2 ms when waiting for progress,
using the actual divided clock. It rejects FIFO levels above the detected
depth. Existing cleanup restores IRQ/preemption state, disables/resets FIFOs,
deselects CS and frees the temporary buffer; each injected transfer failure
is followed by a successful MTD read retry. This is controller recovery, not
flash-write rollback or atomicity. Target timing and electrical transfers
still need hardware.

The exact original core passes nine controls and fails the two stall and two
impossible-level cases. An explicit 100-ms fixture escape releases unbounded
original loops so the comparison cannot hang its test kernel; patched timeout
cases must never reach it. Neither run crashes. Original/patched whole-file
SHA guards reject unknown local edits and preserve both kernel API versions.
The build applies modern/patches/dw-spi-mem.py and verification also checks the
timeout messages in the built ARM vmlinux. Source, reference, binary, config
and log hashes are recorded in runtime/reports/spi-before.json and
runtime/reports/spi-kunit.json. The current Linux total is
412 across 21 groups, including the six added output-control/clock cases.
The virtual-radio and Wi-Fi fixture counts are separate.

```sh
docker compose run --rm --no-deps test-spi python3 modern/tests/spi/run.py --baseline
docker compose run --rm --no-deps test-spi
```

`docker compose run --rm --no-deps test-sci` executes fourteen cases under
Linux 7.3 UML with Lockdep and DEBUG_ATOMIC_SLEEP. The complete Smart Card
body and actual proc adapter run with real resource claims in an isolated
resource tree, misc/VFS, usercopy, procfs, IRQ-domain
allocation/request/dispatch/free, tasklets and
rwsem/mutex/worker waits. Register/FIFO/card events, the configured 47.25-MHz
source, IRQ injection and six registration failures are fixtures; there is no
physical card, native DT boot or application-startup proof.

The driver claims/maps its 0x801f0000 register block before publication and
masks interrupts before requesting the handler. All six failures unwind and
permit retry, while early frontend accesses return ENODEV. Stopping removes
frontends, wakes blocked readers/writers, waits for lifetime references, masks
and frees the IRQ, kills the tasklet, then unmaps/releases the block. A stopped
file generation cannot access a subsequent registration. Misc opens are
exclusive and duplicated file references retain the same session. Proc commands
have checked token/offset/value bounds and exclude an open session. Poll stays
responsive while another thread waits in read/write, using a lifetime trylock
and a short state spinlock. IRQ and process register/queue changes are
synchronized; faultable copies execute with
no spinlock held. The test checks copy faults, retained input bytes, a full
receive ring and an impossible modeled FIFO count without buffer overwrite.

Valid clock/ETU values compare 128 manifest-checked original SDK C vectors;
64 full initializer write traces also match the original helpers. Zero and
out-of-range divisors now return errors before a register write; intermediate
math uses u64. A valid CLKICC value zero is preserved across reopen instead of
being mistaken for uninitialized state, while removal of a card resets saved
clock selection. The register mode switch uses bounded atomic polling; its
failure is propagated and the uncommitted TX queue update rolled back. The SDK
reversed CLKSTART/CLKSTOP ioctl routing and unsupported SELPROTOCOL result are
retained as existing ABI behavior rather than silently changed.

Real IRQ/tasklet dispatch services a 1,400-byte write across the 511-byte
software ring and 32-byte modeled FIFO in order. TX completion waits for the
modeled hardware FIFO to drain before the receive-mode transition. Nonblocking
I/O returns available capacity/data; zero-length writes do not wait. Separate
workers blocked in read and write wake during actual teardown and release their
mapping references. These are software/core-integration results, not evidence
of physical ATR reception, card protocol transactions, exact card clock,
serializer completion or electrical timing. Source/kernel/config/log hashes are
recorded in runtime/reports/sci-kunit.json and checked by both profile verifiers.

`docker compose run --rm --no-deps test-usb` executes eleven cases under
Linux 7.3 UML with Lockdep and DEBUG_ATOMIC_SLEEP. The complete CNC parent
glue runs with real regmap, detached minimal FDT unflattening, address/resource
translation, platform-driver binding, OF allocation/registration/find/depopulate,
and USB HCD allocation/free. The model does not replace the global OF tree;
OF_DYNAMIC and SYSFS are disabled, and no detached nodes are attached to sysfs.
Both physical HCD drivers are disabled to keep the model's physical-looking
addresses from being used as real controllers. The current EHCI platform reset
wrapper executes, but its ehci_setup delegate is an explicit fixture; no HCD is
added, no root hub created and no device enumerated. Register windows, syscon
lookup, delays, usb_disabled query and allocation/registration error results
are fixtures. This does not establish native full-DT boot, USB DMA/data or
electrical transfers, physical input, or application startup.

The parent checks enabled child devices before touching reset registers and
honors USB disable. Existing devices return EBUSY before any reset; deferred
child-driver binding is allowed after successful device registration. EHCI
configuration is copied with platform_device_add_data before of_device_add,
so device release owns its storage. The old auxdata path supplied a static
pointer which real platform_device_release attempted to kfree; Linux tests
exposed that invalid free. Children are now created using of_device_alloc,
with the OF platform helper's DMA/MSI setup, and individual failures propagate.
Every enabled HCI must be present before successful parent publication.

Eleven regmap fault vectors include read errors and writes failing before or
after taking effect. Five child allocation/data-copy/registration failures
unwind and permit retry. A synthetic missing child is destroyed through real
OF APIs after registration; the parent detects it and removes its companion.
Children are removed before reset/bypass rollback, which restores only the
owned bits and preserves concurrent unrelated register changes. Rollback
failure remains an error and never publishes success. The original syscon
EPROBE_DEFER return is retained; the fixture driver suppresses automatic
background deferral only to make explicit retries deterministic.

Sixty-four full startup/stop snapshots compare manifest-checked SDK clock C
bodies. Both the native stop and exported legacy helper now retain the SDK's
actual OR-one behavior: despite its bypassdisable name, bit1 stays unchanged.
The previous native mask-three-to-one write differed from the SDK. Another
256 vectors compare the actual EHCI mode helper at physical base +0x110,
including invalid modes and setup-error propagation. The original helper's
shifted HCD base and the native caps_offset 0x100 agree. Source/kernel/config/log
hashes are saved in runtime/reports/usb-kunit.json and checked in both profiles.

`docker compose run --rm --no-deps test-timer` executes eight cases under
Linux 7.3 UML with Lockdep and DEBUG_ATOMIC_SLEEP. The full CNC timer body
runs with real common-clock registration, consumer references, prepare/enable,
disable/unprepare/put, IRQ-domain allocation, request_irq/dispatch/free and
clockevent state transitions. The current kernel's complete event-configuration
and delta-conversion bodies execute with only global device publication replaced.
Clocksource/sched-clock/global clockevent publication are isolated fixtures;
this test never replaces UML's live timekeeping. OF lookups, register windows,
clock/counter hardware actions and IRQ delivery are also fixtures.

The initializer now releases acquired maps/clock references and balances only
successful clock enables on error. Thirteen injected points cover both maps,
both clock lookups/prepare/enable/rates, IRQ mapping/request and clocksource
publication. Each failure allows a successful retry; clock-lookup EPROBE_DEFER
is preserved. A failed source publication stops the APB counter, masks/quiesces
the event block and frees the IRQ before clock disable and MMIO unmap. The DT
IRQ-domain mapping itself is retained, following common timer-of ownership;
cleanup does not destroy another domain client's mapping. A second timer node
returns EBUSY without replacing already-live global callbacks or maps.

The BSP's zero-threshold ETIME rejection and 0x7 pending-clear pulse before
oneshot programming are restored. Shutdown additionally masks and clears the
owned event block. The IRQ acknowledgement remains the SDK's 0x1/0 pulse; an
IRQ forced immediately after real request_irq is acknowledged with no call
through a still-NULL event handler. A later real dispatch reaches the published
model handler. State changes use real Linux clockevent helpers, while the
handler and registration target remain isolated from UML's system clock.

Sixty-four complete oneshot write traces and 256 stable high/low/high counter
reads compare manifest-checked original SDK C callbacks. The original APB setup
C body also agrees on the final 0xffffffff load and control 7. Halfword and
32-bit rollover tests independently bound samples within the actual model read
window. DT event/source rates match the original constants, 94.5/47.25 MHz;
these are configured values, not measured frequencies. Native DT boot, electrical
IRQs, real counter progress, tick/timekeeping accuracy and main-app startup
remain unverified. The report includes source/kernel/config/log hashes at
runtime/reports/timer-kunit.json and is checked by both profile verifiers.

`docker compose run --rm --no-deps test-storage` boots Linux 7.3 under UML
and executes the complete production CNC NAND controller hooks, attach,
probe and remove code. Raw-NAND identification, ECC callback sequencing,
MTD/OOB helpers, flash-BBT discovery/update and MTD registration are real
Linux. The sparse 128-MiB, 2-KiB-page/64-byte-OOB command/data device, register
aperture and ready/status bits are fixtures; no host flash is accessed.
ECC register values use an independent address-parity construction of the
vendor correction syndrome, with an erased-data baseline. This validates hook
sequencing/correction propagation, not the physical ECC encoder or its parity
on an actual factory page. The earlier exhaustive syndrome and SDK OOB/BBT
comparisons retain their separate mathematical/memory-helper scopes.

Ten cases perform real-core scan and BBT creation, discover both Bbt0/1tbB
copies, exercise actual MTD page/OOB program/read, preserve the original free
and reserved OOB spans, correct one data-bit fault with EUCLEAN/statistics and
report two-bit failure with EBADMSG/statistics. Mapping failures and invalid
ID scan failures permit a successful retry. Check-only/unsupported operations
avoid bus transfers, and a real poll timeout releases chip enable while
preserving unrelated control bits. NAND status failures reach program/erase
callers as EIO. A bad-block marker and its flash-BBT state survive controller
remove/reprobe, and existing BBT copies are reused without reprogramming.

The first DSM232 RAM tests took minutes to read a 32 MiB NAND partition and
over a minute to reach the GUI after scanning JFFS2. The old ready loop used
a sleep on the first busy sample, so on a 100 Hz kernel with low-resolution
timers that sleep could incur a full tick per page. The CNC controller now
polls with 1 us busy delays for up to 200 us, the default SDR page-read timing
budget. The short phase is capped by the operation deadline and iteration
count. Longer waits still yield the CPU under the original deadline. Zero
timeout samples once, and a positive timeout gets a final ready sample at
expiry before failing. No command, data, ECC, or timer setup changes.

Three new KUnit cases exercise fast readiness without a sleep, a coarse
clock with a finite spin and sleep fallback, and the zero and shared-deadline
boundaries. They use a controlled clock and status model, and check whether
the next instruction can run and whether chip enable is restored. The
original wait code fails all three, while it passes the ten existing cases.
The real-board performance of the new wait path is still pending.

The SDK's flash-based large-page factory-bad-block pattern examines two OOB
bytes even for an 8-bit NAND. The current MTD default examined only one byte;
the pre-fix real-kernel fixture missed byte-1-only markers on either initial
page and persisted those incorrect good-block entries. The driver now owns
the SDK-compatible two-byte descriptor (one byte at offset 5 for small pages)
and selects both initial marker pages. Its embedded descriptor survives BBT
use and is not freed as a core-allocated dynamic descriptor.

Seven vectors execute the manifest-checked SDK check_short_pattern and
scan_block_fast C bodies against actual current raw-NAND OOB reads, with only
the removed read_oob API spelling adapted. They compare both marker bytes on
both initial pages, non-marker OOB/last-page controls and a byte-1-marked final
block. New BBT allocation skips that final block; existing BBTs retain all five
bad blocks across controller reprobe without reprogramming. Pre-fix evidence
is in runtime/nand-factory-before/. This is C execution with a synthetic NAND,
not SDK ARM or physical-flash execution.

Another case writes four 512-byte sectors successively into one 2-KiB page,
interleaving cached partial reads and full reads. Nonrepeating data produces
non-erased ECC bytes; earlier sectors and their ECC remain intact after each
program. Reads return the exact combined contents without ECC errors. No
production change was needed for this path.

The JFFS2 case creates a real MTD child partition at the target DT
filesystem offset/size (0x04400000/0x03880000) and mounts actual JFFS2 through
the kernel VFS. The runner reads these values from the saved target DTS and
checks that it matches the overlay. It creates/writes/fsyncs a test file, unmounts,
removes/reprobes the NAND driver and recreates the partition, then mounts
read-only and reads the exact contents. A write-open is rejected with EROFS.
JFFS2, page/OOB/ECC and BBT operations all pass through the production CNC
callbacks; the backing bytes persist only in this test's RAM model. The test
file is explicitly synthetic and is never placed in the vendor rootfs or
used as G-cluster configuration/readiness evidence. Mount and file teardown
finish before NAND cleanup. This is not a factory-image mount, board boot,
electrical-transfer, hardware-ECC or physical-persistence test.

The runner rejects kernel WARN/BUG/Oops diagnostics. Source hashes cover the
CNC implementation and fixture, raw-NAND/MTD core and JFFS2 sources; report,
booted kernel/config/log hashes and results are in
runtime/reports/storage-kunit.json and runtime/storage-kunit/.
Both native-profile verifiers include this evidence under storage_kernel_tests
and mark it stale when any captured source changes. Native images are not
rebuilt merely to attach a new test report when their production sources and
configuration are unchanged; normal image CRC/rootfs/linkage checks still run.

`docker compose run --rm --no-deps test-sdio` executes twelve cases under a
separate Linux 7.3 UML kernel with Lockdep and DEBUG_ATOMIC_SLEEP. The
original five cases compile the production CNC initialization callback and
upstream DW command/abort preparation bodies verbatim, use real Linux regmap,
MMC claim/request/retry and SDIO APIs, and fixture host completion. Seven new
cases compile the entire upstream dw_mmc.c body, removing only module/export
annotations and redirecting register/FIFO access to a model. CNC init and
set_ios bodies are verbatim; kernel-version compatibility only adapts fixture
host allocation and descriptor-count access.

The new suite binds a real platform driver, runs DW host probe/remove,
registers the MMC host, and uses real request state machines, IRQ dispatch,
workqueues, PIO scatter iteration, coherent descriptor allocation and streaming
DMA map/unmap. CMD52 roundtrips pass. Thirteen PIO roundtrips cover sizes 1..1023,
odd lengths, unaligned buffers and byte/block splitting. A 32 KiB write/read
pair transfers 65,536 payload bytes through sixteen 4 KiB IDMAC descriptors,
checking ownership, first/last/chain flags, next-descriptor links and payloads.
Unaligned DMA requests fall back to PIO; injected data CRC and command-timeout
status return EILSEQ/ETIMEDOUT and subsequent requests succeed. Fixed-address
CMD53 tests preserve the mailbox address (the fixture models it as a single
byte register, not an AR6003 mailbox). Two function IRQs run through SDIO core,
mask/ack/rearm, and keep the clock out of low-power mode until release.

Registers, 32-bit FIFO of depth 32, card bytes/responses, syscon lookup/delay,
DMA device-side copies and interrupt delivery are synthetic. These width/depth
values describe the test model, not measured hardware. Actual mmc_add_host
rescan sends GO_IDLE; no-sdio/no-sd/no-mmc deliberately prevent enumeration,
so its expected failure is followed by explicit fixture card/function attachment.
The command-timeout injection supplies CMD_DONE together with RTO; it does not
exercise a missing-IRQ timer. Real CNC platform resource mapping, DT and GPIO
power/reset probing, physical card discovery, signal timing, ARM cache coherency,
target firmware execution and Wi-Fi association remain unverified.

The generic DW command preparer selected HOLD with CMD bit 29, whereas the
SDK command code never selected it. CNC init now sets the standard
DW_MMC_CARD_NO_USE_HOLD flag, preserving the SDK choice for both ordinary
commands and SDIO aborts. Before this change four of the five cases failed;
all five pass afterward. This establishes the command-word correction, not
that the bit difference caused a measured failure on physical CNC hardware.

Nine requests run the manifest-checked SDK transfer-mode/send-command C
bodies with synthetic MMIO/timer/transfer helpers and compare the shared
opcode/response/data/direction control bits. The current DW core's stop and
previous-data-wait choices retain their upstream semantics and are excluded
from that equality check. This is little-endian UML C execution, not SDK ARM
instruction execution. Both syscon lookup failures and actual regmap read/write
errors propagate, with successful retries. The pinmux test preserves unrelated
bits. MMC command retry executes through the actual core after an injected EIO.

In the original five-case suite, the real SDIO helpers frame CMD52 read/write,
512-byte byte-mode transfers
(count encoded as zero), and 1024 bytes as eight 128-byte blocks. CMD52 returns
an explicitly synthetic 0x5a response; CMD53 requests return injected EIO and
transfer no data bytes. Seven function numbers also check the abort target,
R5 response flags and command word. These tests do not establish card
discovery, firmware upload, electrical transfers or Wi-Fi association. Source,
kernel/config/log hashes and results are recorded in
runtime/reports/sdio-kunit.json and runtime/sdio-kunit/. Both native profile
verifiers record current/stale evidence under sdio_kernel_tests. The separate
600-case set_ios comparison still covers bus width, DDR and CLKSEL phases.

The narrow negative control at runtime/timer-before/ captures the exact prior
port source, generated harness, UML kernel/config/log and one failing zero-delta
case. Early IRQ injection is disabled only in that negative run to isolate the
zero-threshold failure from the old NULL-handler path. It demonstrates this
specific correction; it is not a baseline for every cleanup or boot claim.
The normal eight-case report is regenerated afterward with early IRQ delivery.

`docker compose run --rm --no-deps test-watchdog` executes nine cases under
Linux 7.3 UML with Lockdep and DEBUG_ATOMIC_SLEEP. The complete CNC driver,
actual legacy proc adapter and real Linux watchdog core/misc/cdev/VFS/usercopy
paths run. Physical MMIO, the current-counter/status values and restart delay
are fixtures; the memory reservation uses a private real Linux resource tree.
Failures are injected at region claim, mapping, restart registration, proc
creation and watchdog registration, followed by successful retries. Kernel
WARN/BUG/Oops diagnostics invalidate the report.

The old driver published its misc node before ioremap, accepted overlapping
opens with one global magic-close flag, and returned a changing millisecond
counter calculation for GETTIMEOUT/SETTIMEOUT. The replacement reserves/maps
before publishing and gates callbacks until initialization completes. The
standard core owns exclusive open, duplicated file lifetime, faultable usercopy,
magic close, nowayout and SETOPTIONS. GETTIMEOUT returns the selected nominal
seconds independent of the live counter. Nonpositive or over-40 requests fail;
1..40 rounds up to the next BSP interval (1/2/5/10/20/40). The margin parameter
now takes seconds as its description promises, instead of unchecked raw TOP
bits. The default 40 and normalrc's 2 retain TOP 0xf and 0xb respectively.

Six actual manifest-checked original SDK ioctl executions compare those six
interval codes. These are UML C executions with synthetic registers, not ARM
or physical-counter measurements. The counter's actual input clock, nominal
interval accuracy, CR disable behavior and machine reset remain unverified.
The BSP's CRR=0x76 and CR=0x1f start/feed values, stop write and five halfword
arch_reset writes remain; the restart notifier keeps priority 192 and never
takes a sleepable lock. Unregister synchronizes it before MMIO unmap.

The /proc/wdt_io command names remain, with bounded token/offset/value parsing.
Unaligned/out-of-window accesses, malformed/embedded-NUL/oversized commands and
unsupported TOP codes fail. Raw writes, enable/disable, feed-range and EOI-clear
commands return EBUSY while the watchdog core owns the armed device. This also
includes an rl of the read-to-clear EOI register. Nowayout prevents a proc stop
of a debug-started device. Retained character/proc files cannot access unmapped
registers or stop a subsequently registered watchdog. The report records
source, kernel, config and raw-log hashes in runtime/reports/watchdog-kunit.json;
profile verifiers retain its explicit current/stale and hardware/app limits.

`docker compose run --rm --no-deps test-i2c` executes the complete production
CNC I2C transfer, error/recovery, native adapter callback and legacy backend
under Linux 7.3 UML. Both adapters are registered with the real Linux I2C
core; native calls use i2c_transfer, and the legacy backend uses the same
real adapter bus lock. Nine cases check combined write/read command streams,
speed changes, error returns and subsequent transfers after NACK, arbitration
loss, controller timeout, stalled TX/RX/FIFO drain or bus STOP. Arbitration
retry runs through the real I2C core. Two kthreads verify that a native and
legacy transaction cannot interleave; the test observes a real RT-mutex
waiter before releasing the first request and checks command ownership.

Forty scenarios additionally execute the manifest-checked SDK read/write C
bodies unchanged, comparing all command words, selected timing counts and
read bytes on two buses, both speeds, zero through four address bytes and
both directions. This is little-endian UML C execution with synthetic MMIO,
not execution of SDK ARM instructions. The controller fixture queues command
writes, advances them during status reads and discards pending commands on
reset/FIFO clear. Read bytes and bus activity are synthetic; electrical I2C,
actual slaves/EEPROM data, IRQ, pinmux/clock setup, platform probe and the
legacy userspace file/ioctl frontend are outside this harness.

The pre-fix port queued STOP before resetting/clearing the controller. The
model reproduced loss of that queued STOP and a following request timing
out. Recovery now follows the SDK's reset, enable, STOP order, retaining the
existing FIFO/interrupt cleanup before enabling and issuing STOP. Known raw
FIFO overflow/underflow flags (bits 3/1/0) now return EIO; watermark flags
(bits 4/2) remain notifications. NACK/arbitration/timeout retain their
ENXIO/EAGAIN/ETIMEDOUT returns. The same nine-case suite failed four cases
before these changes and passes all nine afterward. This demonstrates the
software recovery sequence with the stated model, not physical recovery.
Evidence and kernel/config/log/source hashes are in
`runtime/reports/i2c-kunit.json` and `runtime/i2c-kunit/`. Native verification
records the current or stale result under `i2c_kernel_tests`.

`docker compose run --rm test-irq` builds and executes Linux 7.3 under UML.
Its thirteen KUnit cases run the actual production IRQ mapper with real kernel
irqdomain allocation, request_irq and interrupt dispatch, using synthetic
irqchips. All 32 VIC lines and all 64 GPIO lines allocate and dispatch, repeat
mapping preserves descriptors/polarity, missing providers/range errors return
failure, and allocator failures can be retried. One case reproduces the old
mapper's bug: irq_create_mapping skips the hierarchical domain's .alloc and
returns a descriptor with no IRQ chip. The fixed mapper uses a one-cell VIC
or two-cell GPIO firmware specifier, as native DT devices do. This fixes
registration of display, audio, video, xport and smartcard IRQs. GPIO tests
cover request_irq failures/retry, input/opposite-level poll events, type changes,
idempotent close and invalid requests. Four cases compile the actual character
frontend function bodies and execute Linux usercopy with a real test-process
address space, checking zero-length reads, backend-error propagation, exclusive
open after driving low, ioctl usercopy and bounded proc command parsing. Only
pin access/bookkeeping are synthetic; probe/device registration are outside
this frontend harness. Waitqueues are initialized once before publishing any
character device, IRQ configuration and event consumption use separate locks,
and failed registrations cannot be marked owned or freed on close.
The thirteenth case waits for and reads a real built-in XZ/CRC32 initramfs
fixture from the initial userspace filesystem. Linux 7.3 isolates kthreads
in nullfs, so the test uses the same scoped initial-filesystem access as
the unpacker. The compressed archive is checked inside the booted UML ELF.
The tests do not establish physical interrupt delivery. Reports and raw kernel output are
in runtime/reports/irq-mapping-kunit.json and runtime/irq-kunit/test.log.

`docker compose run --rm --no-deps test-display` boots a separate Linux 7.3
UML test image. Its five cases register a framebuffer with the exact
production fb_ops table and use real VFS character-device opens, fbdev
information ioctls, usercopy/read/write, pixel/MMIO mmap and invalid-mapping
checks. Pixel mappings are checked in both the user and kernel address
spaces. A real VT device handles VT_GETSTATE/VT_OPENQRY and KDSETMODE /
KDGETMODE graphics/text transitions. Because vfs_ioctl is private to this
kernel, the test compiles its verbatim dispatcher body; the actual driver
file operations handle every call. The framebuffer backing is test RAM;
board-control callbacks return EOPNOTSUPP, and no HDMI output or application
readiness is emulated. The runner rejects kernel WARN/BUG/Oops diagnostics.

UML's usual stdio console overlaps the real VT device numbers, so this test
uses a separate UML serial console. Its I/O helpers operate on test memory
with UML's indirect PCI I/O disabled. Reports include source hashes, the
booted test-kernel/config/log hashes and results in
runtime/reports/display-kunit.json; raw output is runtime/display-kunit/test.log.
Both target profiles also compile/link the real helpers, and verify.py checks
the CNC object's helper references and required VT configuration. An empty
allnoconfig configuration was checked with the current seed as well.

The display command also runs eight display-feeder cases. They compile the
actual CNC1800L mapping/init/cleanup/IRQ, open/release/ioctl dispatcher and
proc-lock wrapper bodies, plus framebuffer vblank-arm/bind routines. Character
registration and VFS dispatch, usercopy, mutexes, waitqueues and competing
kthreads are real Linux. MMIO reservation/mapping, class/device/proc resources,
IRQ registration/status and mode-setting/routing callbacks are fixtures.
These eight cases use modeled mode callbacks. Six further cases execute the
complete TVE ioctl/position bodies; physical helpers remain fixtures, as
detailed below.

The feeder now checks and propagates all three memory reservation/mapping
results, IRQ allocation/request, character/class registration, each of nine
SDK node creations and proc creation. Twenty failure points are followed by
successful retry without leaked, duplicate or foreign resource releases.
Pointers/ownership are cleared during rollback; repeat initialization returns
EBUSY without disturbing a ready instance. Cleanup removes proc callbacks
before taking their control mutex, unpublishes nodes and character operations,
masks display interrupts and synchronizes the requested IRQ before unmapping.
The framebuffer probe returns EPROBE_DEFER when the feeder is unavailable,
preventing later access through failed register mappings. Both native profiles
verify this actual readiness dependency and the IRQ cleanup helper reference.

Display controls are serialized with cleanup and return backend errors to
the caller. Open/release/dispatch reject minors outside 0..8 before array access;
opening another TV-output file no longer resets the configured timing or
reinitializes a live spinlock. Tests open the real character callbacks through
VFS, inject backend errors/usercopy faults and hold a real control kthread while
cleanup waits. These dispatcher tests use modeled mode-setting callbacks;
they do not validate TVE hardware results. The additional four TVE cases below
execute the full control/position implementation through the same actual VFS
and dispatcher.
The real libcstvout ELF still names /dev/cnc_1800l_tvout0 and tvout1, matching
the retained major/minor node ABI, and maps its own HDMI/clock registers.

Vblank queues are initialized statically before any IRQ can execute and are
never reinitialized by framebuffer binding. The IRQ handler takes one
host-status snapshot, acknowledges exactly those W1C bits and wakes the SDK's
two shared plane waiters on the sampled output-zero vblank bit. A new VSYNC
arriving after the snapshot remains pending; empty status returns IRQ_NONE.
The original IRQ 7 and 0x28 host-enable setup are retained. Host interrupts
are masked during setup/cleanup, and startup clears sampled stale status
before restoring the SDK enables plus the previously enabled host bits. Framebuffer binding validates the node/readiness and preserves
queue membership/pending state; vblank arming rejects invalid output routing.
Actual update waits now read the flag with READ_ONCE and propagate interruption.
Real waiters are woken by direct calls to the production handler or cleanup.
Synthetic status/IRQ delivery does not establish physical vblank timing,
TVE mode changes, HDMI pixels or application startup.

Four additional display cases execute the complete production TVE ioctl and
video-position bodies through real character VFS/dispatcher/control locks.
The unchanged scalar-in/pointer-out ioctl ABI used by libcstvout is retained.
Mode and binding indices, output/component enums and HD2SD booleans are bounded
before table or shared-state access. Missing video mappings return ENODEV;
unsupported commands return ENOTTY and HD2SD enable without its reserved
buffer returns EOPNOTSUPP. Getter usercopy failures now reach the caller.
Scalar readbacks retain the encoded four-byte ABI using checked copy_to_user,
including unaligned temporary buffers used by the actual library. Explicit
u8 picture-control intermediates retain ARM's original unsigned-char behavior
under both ARM and UML; the SDK's raw brightness readback words are preserved.

The original firmware header defines video_display_layer[2], while the SDK's
mode loop iterates three records. Its default auxiliary binding selects the
nonexistent third record for output zero, overwriting eight bytes of unrelated
following interface data. The loop now uses the actual array bound. Coordinate
stores use ordered 16-bit I/O writes matching the original field widths, then
a write barrier before the video mailbox doorbell. The video rectangles for
800x480 and 1440x900 also had their axes reversed; they now match the original
independent timing table's width/height. These fixes do not change the selected
pixel-clock modes or output-format command sequence.

The independent reference compiles the manifest-checked original complete TVE
ioctl, position function and tables with original 32-bit headers for ARM1176.
Current headers must match the originals except the separately added readiness
prototype. Kernel-only includes/API environment are adapted. GCC aggressive
loop optimization is disabled to observe the original out-of-subobject stores
inside the allocated complete host-interface object; function bodies remain
verbatim. The fixtures never model a third real firmware layer. Each snapshot
records callback/clock/DF/video-write/delay traces, both register banks, getter
words, the complete shared interface and the two real layer positions at the
mailbox doorbell. There is no physical clock, firmware or transmitter execution.

All 632 snapshots are checked: 116 first/repeated mode changes across all 29
modes and both outputs, 512 picture-control set/get sweeps and four bounded
legacy-handshake timeout paths. Of these, 539 match unchanged. Sixty snapshots
reproduce and correct the unrelated-field overwrite; eight reproduce and
correct swapped geometry. In 62 first-mode snapshots the pinmux call now
precedes the initial display update pulse, so a rejected pinmux request can
return before display effects or software state are changed. These corrections
overlap, yielding 93 corrected snapshots in total. Only those identified
bytes/rectangles and the three-event pinmux/update ordering are normalized;
all other captured bytes and events are compared with the original ARM run.
Tests also cover invalid arguments
without mutation, absent mappings, actual getter copy faults, binding readback,
unaligned scalar output and HDMI enable/reset/disable ordering. Reference ELF,
fixture and source hashes and QEMU version are recorded under
tve_sdk_arm_reference in display-kunit.json; artifacts are in
runtime/tve-reference/.

The legacy video handshake still falls through to mode setup after its bounded
wait, including before decoder firmware is active. The four timeout vectors
record that behavior; they are compatibility fixtures, not firmware recovery
proof. Safe concurrent video-firmware reset/reload, physical mailbox ACKs,
mode changes, HDMI pixels and application startup remain unverified.
`test-display` now builds its own image from dsm232-modern-builder:local with
qemu-user-static; use `docker compose run --build --rm --no-deps test-display`.
Its total is 17 real-Linux cases (five fbdev/VT, eight feeder and four TVE).

`docker compose run --build --rm --no-deps test-hdmi` tests the separate kernel HDMI
controller. Its image extends the security auditor image with qemu-user-static.
All thirty-six cases compile the complete production control file,
including its initialization, cleanup, ioctl, event and worker functions.
Character registration, class/device creation, VFS opens of a real major-222
device node, usercopy, mutexes, spinlocks, waitqueues and kthreads are actual
Linux. Failure wrappers delegate successful operations to real kernel APIs.
The TX register aperture/security word and transmitter/CEC/EDID hardware
callbacks are fixtures. Most lifecycle cases use a quiet real kthread;
pause, control exclusion, interruption and teardown cases run the actual
production worker. These checks do not execute the transmitter state machine,
read a monitor, authenticate HDCP, send CEC traffic or produce HDMI pixels.

The original worker ignored task_running and raced ioctl access to EDID and
transmitter state. Both now share a control mutex, and disabling HDMI pauses
worker processing and requests power-down. Parameters are initialized before
the interface is published so an early ioctl is not overwritten by delayed
worker startup. Hotplug/CEC event callbacks use a separate spinlock, allowing
notifications from inside a locked transmitter transaction. Poll registers
its waiter before sampling readiness. CHECKEVENT pops a snapshot before
usercopy, restores it on EFAULT and preserves a late event with the same bit.
The tests use real usercopy and waitqueues, with explicit scheduling hooks
to post an event during copy or poll registration. Teardown unpublishes,
wakes pollers with HUP, joins the worker outside the mutex and releases
resources; held files then return ENODEV rather than touching freed state.

Every ioctl usercopy result is checked. Known video/aspect and audio enum
values are bounded, including the SDK's per-audio-field 0xffffffff unchanged
sentinel. The original four-byte encoded ioctl numbers and CEC message
layouts are retained. CEC logical addresses/opcodes and the four-bit operand
count are checked before the SDK copies them; its 16-byte ABI array is
unchanged. Failed one-touch-play and infoframe enable/disable operations now
return EIO. Invalid EDID length/pointer state is rejected before copying.

All seven init failure points (allocation, chrdev, class, device, security
claim/map and thread creation) release ownership and permit a successful
retry. Security-register access errors are negative errors, so they cannot
be mistaken for a secure chip and enable HDCP. The legacy TX bank selectors,
four-byte register spacing and discarded low address bits are retained using
readl/writel rather than unqualified pointer accesses. Tests round-trip 255
register bytes across each of the three banks with a synthetic aperture.

Three additional cases distinguish the 29 TVOUT boot IDs, public HDMI IDs and
internal transmitter table indices. For example, TVOUT 720p60 is ID 5, public
HDMI ID 11 and internal table index 2. The default absent boot mode also
selects 720p60, matching the feeder's initialization. 1080p25 now has public
ID 29 and uses the existing internal 25-Hz row rather than the SDK's 50-Hz
mapping. The native 800x480 and 1440x900 rows, and the selected 1280x1024 row,
match the manifest-checked original feeder timings, including totals, active
positions, pixel-clock units and sync polarity. The RGB-1080P30 name remains
the SDK's 60-Hz alias: the feeder itself uses 148.5 MHz and 60-Hz timings.
Changing that alias requires a separate feeder timing/clock change.

The original SDK library has 98 timing rows but exports only 31 VIC bytes;
its AVI function indexes beyond that object for PC modes. The shared native
and userspace table now supplies 100 entries, with zero VIC for PC/custom
modes. The native AVI function additionally bounds its index and selects the
second CEA VIC for dual-aspect rows. Tests exercise 256 indices and all three
aspect choices through the actual native packet function.

The reference runner executes the unchanged pinned SDK ARM1176 library using
Unicorn: 58 CSTVOUT_SetMode calls across both outputs, 29 initial-mode calls
and 200 AVI calls before/after replacing the VIC data. A separate ARM probe
runs 200 AVI calls through the real SDK glibc 2.11.1 loader under QEMU and
compares every packet byte with those results. The original 31 defined
entries retain identical packets; all other packet fields remain unchanged.
The fixtures intercept hardware ioctl/replies and the packet sender; neither
reference test drives a transmitter. Evidence is in runtime/hdmi-sdk-reference/.

Default kernel_control=false still claims no resources or transmitter thread.
The GUI uses libcstvout's original MMIO implementation. Its prepared rootfs
copy changes ten bytes in four private read-only mode records: 1080p25
selects public ID 29, 800x480/1440x900 enable HDMISetVideo with aspect NONE,
and 1280x1024 also uses aspect NONE. prepare-hdmi.py requires the exact pinned
SDK hash and entire original 29-row map, verifies that the map is non-executable
read-only data. It additionally replaces six reviewed ARM instructions in
the initial worker path (18 changed instruction bytes). The current image also
includes the bounded Ri region described below (10 data plus 111 instruction
bytes). The later transfer guards add 18 redirect and four ELF-header changed
bytes plus an appended RX segment; other original bytes remain unchanged.
The original worker copies a public HDMI ID directly into the internal table
index and leaves the unrelated 480i input format/replication defaults. Actual
SDK execution reproduced public 720p60 ID 11 becoming internal index 11 rather
than 2. The replacement loads the requested timing, selects 720p60 when it is
absent, calls the existing ChangeInitVideoMode PLT and then reloads HDCP state.
It preserves the SDK's first-time flag and all subsequent worker code. The
patcher verifies every original instruction, executable section bounds and
absence of overlapping loader relocations. ELF metadata, relocations and all
other bytes remain unchanged.
The original runtime/vendor-rootfs library is retained verbatim. Native
verification reconstructs the expected result and checks the embedded bytes
and recorded provenance; arbitrary binary edits cannot pass that comparison.

init preloads libcnc-hdmi-compat.so, now exporting VICTables, VModeTables and
ChangeInitVideoMode. The build reuses the native pure conversion function
body with an explicit state pointer and the same timing table sources.
The first 98 table rows match every original SDK byte; two validated PC rows
are appended. The shim has no device calls, constructors or success stubs.
It links the existing SDK libdl.so.2 API at GLIBC_2.4, and retains a weak
reference to SDK siiTX, so ordinary programs can preload it without loading
libcstvout. The actual old-loader test checks BusyBox true and its loader log
in that situation. Verification checks that the embedded libdl bytes match
the SDK object used when linking the shim.

For a valid initial timing with the SDK's first-time flag set, the shared
conversion also initializes aspect (including 4:3 SD and NONE for PC modes).
The aspect mapping is checked against all 29 native TVOUT boot mappings.
Explicit runtime HDMISetVideo aspects remain caller-controlled. Both weak
state and aspect references use the caller's existing scope on late loading.

A startup weak data reference remains zero if libcstvout is first loaded
later. The earlier shim trapped on that path: an actual late SDK client
under the SDK loader reproduced SIGILL before the first mode conversion.
The wrapper now resolves the state through its caller's existing load scope
using dladdr, dlopen with RTLD_NOLOAD and dlsym, then balances the acquired
reference after updating the state. This also reaches RTLD_LOCAL dependencies
which a default global-symbol lookup cannot find. It does not cache a raw
pointer across unload, load a new SDK object or synthesize a device result.

The late-loading probe has no startup dependency on libcstvout. It loads a
real SDK client/dependency with RTLD_LOCAL or RTLD_GLOBAL, executes all 31
public/fallback IDs through the interposed function, then closes and reopens
the client: 124 mode cases across four load/unload cycles. A client static
counter and the actual SDK state reset on each load, establishing that both
objects were unloaded and initialized again. The LOCAL state is also checked
absent from default-symbol lookup. All 16 state bytes match the SDK/native
reference, with no hardware callbacks or device stubs involved in this probe.
An additional 248 late-loading vectors check initial/runtime aspect handling,
fallback IDs and complete state preservation in those same four load cycles.
Pre-fix reproduction artifacts are in runtime/hdmi-late-before/; current
late-loading evidence is captured with the other SDK reference artifacts.

An additional ARM probe executes 232 CSTVOUT_SetMode vectors per library
version: all 29 modes, both outputs, changed/repeated modes and initial ioctl
success/failure. It checks the actual SDK return/error fields, ioctl counts
and captured HDMI calls. Another 31 vectors execute the original/interposed
mode conversion, actual SDK UpdateTX_DE and AVI functions, checking the entire
16-byte state, 256-byte register fixture and 13-byte packet, including aspect
NONE, fallback IDs 0/30 and new ID 29. Together these are 526 original/patched loader vectors, in addition
to the 200 AVI loader vectors above. This verifies that the SDK's unchanged
DE instructions use the interposed PC timing rows.

A further 176 original/patched loader vectors execute actual SDK HDMIInit and
the worker prefix up to its first transmitter-task entry. They cover all 29
public timings, absent boot mode and two invalid/fallback IDs, both secure-page
values, and 48 vectors with HDMISetVideo called before worker startup with all
three aspects. All 16 state bytes, aspect, init result and modeled hardware
call counts are checked. Mutex initialization/locking uses the actual SDK
pthread library; only thread creation is captured to run the worker prefix
deterministically. MMIO, secure-page mapping, CEC capability and transmitter
access are fixtures. The probe exits before the transmitter state machine or
subsequent worker branches; physical clock/EDID/HDCP/CEC and pixels remain
unverified. Reports, kernel/config/log/source hashes are in
`runtime/reports/hdmi-kunit.json` and `runtime/hdmi-kunit/`; both native
verifiers record the result under hdmi_kernel_tests.

`docker compose run --rm --no-deps test-media` executes seven audio, nine
video, eight transport-firmware/mailbox, three transport-platform-lifetime,
twenty transport-input-interface, thirty-seven complete DMA payload/control/firmware, thirty-one filter control/payload and seven
shared-security-provider cases under Linux 7.3 UML. The audio cases use the actual production open/release, firmware loader,
reset and upload function bodies. A real dynamically registered miscdevice
is opened through the VFS, so the current kernel's private_data behavior is
exercised. The real request_firmware reads all three original SDK binaries
from the test initramfs. Their instruction-cache, instruction-DDR, data-SRAM
and external-DDR copies match the original bytes and leave end canaries
unchanged. Independent opens, shared file references, last release and reopen
are checked. Injected failures cover each request, ten invalid lengths,
a stuck I/O-busy bit with retry and reference-count overflow. Partial loads
release every acquired object, leave no users and perform no upload/reset.
All seven cases pass without kernel WARN/BUG/Oops diagnostics.

The audio image must include the first 32 KiB read by the instruction-cache
copy. Images must be nonempty and word-aligned and fit their actual destination
windows; a data-SRAM upload cannot run into the following RISC register bank.
The original stop-I/O, wait-idle, reset, upload, enable-I/O sequence is retained,
with a one-second idle timeout returned to the caller. Uploads use explicit
little-endian 32-bit ordered I/O writes. MMIO backing and stop/power callbacks
are synthetic in the tests; firmware execution, actual busy timing, concurrent
thread scheduling and sound output still require device/kernel validation.
Reports are in runtime/reports/media-kunit.json and runtime/media-kunit/test.log.
The original generic misc.c is saved verbatim with its manifest hash for the
API-boundary comparison. Image verification also checks all eight SDK
audio/video/xport firmware files byte-for-byte in the vendor profile.

The video cases use the actual production first/last-file, firmware, upload,
reset and reload bodies on a real registered character device. The production
reload ioctl branch is compiled verbatim into the fixture; unrelated video
ioctls are outside this harness. Firmware pointers are published only as a
complete validated set. Missing/invalid files return errors before shared
memory or registers are modified, and a failed reload preserves its live
cache. Initial opens and duplicate references share one initialized firmware
instance; two actual opener kthreads verify that no ready user or cached
pointer is published while the first request is deliberately held.

For the SDK comparison, the runner hashes the actual original GPL source
and independently compiles its verbatim upload function and shared-memory
preparation block. Both header files must match after newline normalization.
All 3 MiB of MCU/shared memory and the instruction/data SRAM windows match
the reference, including the first-1-KiB split, 9-KiB ISRAM copy, zero fill,
four-word tail padding and CODA bytes. Reload preserves CODA and host-interface
contents and performs the original DPB/reset-start register sequence. No
decoder executes in these tests; MMIO and clock callbacks are synthetic.

Native video initialization now propagates mapping/registration failures,
sets the shared-interface pointer before requesting the IRQ, and publishes
the character device after resources and IRQ are ready. Failure/exit cleanup
frees the IRQ before unmapping and releases the actual RISC-interrupt region
instead of the old wrong register address. I/O uses ordered accessors. These
platform-registration/resource/physical-IRQ paths are compile evidence only;
the KUnit fixture does not execute the production platform initialization.

Transport firmware upload and buffer configuration now hold the same mutex
as ordinary MCU mailbox commands. Both original images must be nonempty,
word-aligned and fit their 8-KiB data/12-KiB instruction windows before any
MMIO write. Every request result is checked and every acquired firmware
reference is released on success or failure. The actual FW_INIT ioctl branch
returns upload/setup errors instead of configuring after a failed load and
reporting success. Proc loadfw/allocbufs also propagate those errors.

The eight xport cases independently compile the manifest-checked SDK upload,
buffer-configuration and mailbox functions. Upload/mailbox traces and the SDK
setup portion match the reference, including complete data-RAM padding, exact instruction length,
48 read/write/read-ex protocol comparisons and all 13 buffer commands. The
port deliberately adds a final acknowledgement wait, followed by two
acknowledged input-format restores. Engine quiescence is modeled in these
eight protocol cases; the composed DMA cases execute the actual helpers.
Cases cover missing
images, six invalid lengths, each of the 13 setup-command timeouts, preserved
read outputs on timeout and two real kthreads showing that a held firmware
request blocks an ordinary command until setup completes. Mailbox polling
returns -ETIMEDOUT after a bounded 50-ms wait; read failures leave outputs
unchanged and all paths release their transaction lock.

This harness uses production function bodies with real Linux request_firmware,
VFS character-device dispatch and mutexes, backed by synthetic registers and
MCU replies. It does not execute the transport MCU firmware, physical DMA,
descrambler or playback. Live-tuner/close-time hardware quiescence and physical
MCU restart/stuck-live-mailbox recovery still need review; the passing media cases do
not establish complete transport behavior.

Xport platform setup now initializes memory, wait queues, DMA and both IRQ
handlers before publishing its character operations. Device creation errors
are checked and returned unchanged; the control node, two channels and 63
filter nodes are tracked and removed in reverse order. Failure at the second
IRQ releases the first handler. Cleanup masks the hardware interrupt banks
and frees requested IRQs before unmapping memory, retains the machine's static
register mapping, and no longer passes a stack string to devres_free. IRQ
handlers use the current two-argument prototype without incompatible casts.

Three additional UML cases execute these actual setup/cleanup function bodies
with resource API calls replaced by a failure-injection model. They cover
successful publication/teardown, 11 setup failures and all 66 individual
device-creation failures, each followed by successful retry. The model checks
the node names/minors and cleanup order and rejects leaked/double-freed
resources or unmapping the static register window. These platform cases do not exercise
actual kernel resource registration, hardware DMA, physical IRQs or pinmux;
the firmware/VFS cases retain their separate real-kernel/synthetic-MMIO scope.

The twenty input-interface cases execute the production write, poll and readiness
bodies. Writes now accumulate all completed chunks, preserve a completed prefix
on later errors/signals, return EAGAIN for a busy nonblocking request and use
wait_event_interruptible instead of manually scheduling around sleeping
callbacks. The payload-writer function pointer has the actual int return type
instead of casting it to an incompatible ssize_t-returning type.

Readiness is now a non-sleeping advisory snapshot used by both write waiting
and poll. Physical ring indices/phase and configured unit count are checked;
a busy descriptor list also suppresses readiness until hardware releases it.
Actual DMA writers retain their semaphore and capacity checks. The old poll
reversed the helper's success result and treated channel one as engine one,
whose semaphore this CNC1800L driver never initializes. Both input channels
now use engine zero. Reset/enable/input-check reject other engine IDs before
touching their uninitialized state, and interrupted semaphore acquisition
returns ERESTARTSYS. Poll no longer passes the control node's NULL queue to
poll_wait. Input-mode ioctls reject invalid minors/modes and wake the channel's
blocked writers after programming the existing register/interrupt sequence.
DMA-reset ioctl errors now propagate and a successful software reset wakes
both inputs sharing the engine.

The actual manifest-checked SDK readiness body is compiled independently in
the UML fixture. Thirty-six channel/mode/pointer combinations match its
ready/busy decision for the original geometry. The same test reproduces the
SDK disabled-DMA semaphore leak, restores its lost permit, then verifies the
new non-sleeping behavior even while a writer owns that semaphore. The other
cases cover invalid ring state/engine IDs, zero/misaligned writes, actual
user-pointer advancement over short writes, busy/error prefixes, real worker
wakeup and SIGUSR1 interruption before/after progress, and both channel polls
plus control-node polling. A blocked writer is also resumed by the actual
input-mode ioctl branch without a separate fixture wakeup; invalid mode,
minor and reset-engine errors are returned through the fixture's ioctl method.
All 123 media cases pass without kernel WARN/BUG/Oops
diagnostics.

These input cases open a real fixture character device through VFS and use
real Linux wait queues/signals/usercopy, but replace the production payload
DMA writers and MMIO. They do not validate descriptor layout, direct-ring
publication, hardware cache/DMA ordering or full playback. The separate full
DMA payload harness described below executes the actual helpers instead.

The actual input-control wrapper now serializes native mode/type/clear/enable,
serial/tuner/descriptor controls and reset/enable with CPU write chunks through
one mutex. Open/release and raw register writes use that mutex too, with the
DMA semaphore and MCU transaction lock acquired below it. Space/IRQ waits
release input control. Each chunk selects its backend and packet format under
the mutex. A waiting request with no progress can adopt a new configuration;
after partial progress a generation change returns only the completed prefix.
Generation changes wake writers even if the new input remains disabled.

Input-type ioctls validate the user pointer/type before publishing file state,
send the original channel-indexed MCU command under its transaction lock, and
wait for acknowledgement before updating packet size and stream type. A send
or acknowledgement timeout leaves the old software format intact but marks
the channel uncertain, wakes blocked writers with EIO and reports POLLERR.
Kernel writes, raw DMA starts to an affected input, direct-pointer commits and
legacy DMA enable refuse data until an acknowledged type retry. Software DMA
reset does not clear this fault. A failed transaction-lock acquisition does
not send a command or invalidate an otherwise known format.

Nine added input cases check backend reselection after a real wait, preserved
partial progress, format/alignment changes, invalid user arguments, all three
MCU transaction failure stages, successful retry, per-channel register masks
and timeout/poll/writer wake behavior. MCU results and pinmux are fixtures;
this does not execute transport firmware. Tuner input now clears stale DMA
mode bits. Descriptor-mode selection changes bit 1 of its own byte in CFG0,
matching the SDK readiness interpretation; the old channel-zero clear erased
the entire shared register.

The DMA payload helpers now stage complete chunks with memdup_user before
writing to I/O memory. A fault or failed allocation leaves the current unit or
node untouched. Direct transfers can publish earlier complete units and return
their byte count when a later copy fails. Ring unit count/size, base windows,
phase and pointer indices are checked before access. List metadata and bus
addresses must match the initialized reserved buffers; out-of-range or malformed
state cannot redirect a payload copy. Before submission every live node is
checked again for its buffer/link address, bounded length and expected
next-valid flag, so a corrupted chain is not published to hardware. Larger list writes are split at packet
boundaries (1880 bytes per 2048-byte node for 188-byte TS), and the actual
frontend plus actual helpers transfer a 3760-byte request in two nodes.

Hardware descriptors now contain four explicit __be32 fields; next_addr is a
32-bit bus address rather than a CPU pointer. Compile assertions enforce size
16 and offsets 0/4/8/12 on ARM and UML. Ordered big-endian I/O accessors retain
the SDK bytes; payload, length and link stores precede list/pointer publication
with an explicit write barrier. List submission and rotation stay under one
engine semaphore, replacing the old release/reacquire retry loop. Interrupted
lock acquisition returns ERESTARTSYS. Software reset also clears byte totals.

For an independent reference, the media image compiles the manifest-checked
original SDK DMA C and original pointer-containing headers as a static ARM1176
executable and runs it with qemu-arm-static -cpu arm1176. Only its kernel-only
includes/API environment are adapted: memory/registers, semaphore permits and
usercopy are fixtures. The actual SDK function bodies and original 32-bit
layout are retained. Nineteen scenarios produce full 0x61000-byte transport
memory snapshots plus pointer, list metadata and ABI offsets. The complete
production helpers run under UML with actual Linux usercopy/semaphores and
RAM-backed I/O, and their successful results match all snapshots, including
both channels, TS/M2TS/204-byte packets, ring wrap/full, 256/512/1024-byte
units, list chaining, submission, automatic rotation and busy-engine behavior.

Thirty-seven DMA cases also cover real invalid-user-pointer faults, injected ENOMEM
and later-copy failures, ring/descriptor corruption, accumulated large frontend
writes and publication-time inspection of complete payloads/headers/links.
The test initramfs is generated under runtime/media-kunit/ with the ARM oracle
files. Source, executable and fixture hashes plus QEMU version are recorded in
media-kunit.json under dma_sdk_arm_reference. The reference outputs are in
runtime/dma-reference/; test-media now uses its own image extending the normal
kernel builder with qemu-user-static.

The additional control cases execute the actual channel open/release, raw-head
write and legacy enable-ioctl bodies with manual inode/file contexts, real
usercopy/semaphores and RAM-backed registers. The actual rootfs libcsdemux.so
contains a userspace-built DMA path: CSDEMUX_CHL_DMA_GenericWrite at 0x6310
reads the raw head and starts a populated mapped list with command 0xf1400030.
SetInputMode at 0x3b20 disables, selects and re-enables the channel; Open at
0x3854 refuses a duplicate channel in userspace. These ARM disassembly findings
are evidence for retaining the direct-list ABI, not an executed-device test.

Engine zero's semaphore now covers raw head publication, enable, reset and
channel ring recycling as well as kernel list writes. A busy head rejects reset,
raw abort and replacement with EBUSY before changing buffers or metadata.
Enable is idempotent for an already enabled head, submits a queued partial
kernel list, and returns EAGAIN if empty instead of publishing 0x80000000.
Userspace heads must describe at most sixteen aligned, acyclic nodes in one
reserved table, with bounded nonempty payloads in its matching buffer window.
Reordered nodes, roots inside the table and unused terminal next addresses
remain legal. Raw ioctl and proc wl use the same checked head path.

Userspace-built and kernel-built lists cannot share producer ownership. An
explicit idle reset hands ownership back and restores canonical descriptor
addresses/links, including byte totals. A known staged head without its enable
bit can be cancelled; an unknown nonzero head is preserved. Duplicate input
opens return EBUSY, opening the other input preserves queued shared-engine
metadata, and first open does not discard active DMA. Close retains the ring
while a head is nonzero; reopening that retired channel waits for completion.
Real competing kthreads hold a writer inside usercopy and verify raw start
waits, then rejects overlapping producer ownership. Invalid enable arguments
and errors propagate; an invalid output pointer may fail after a valid start.

These are software/memory comparisons, not a transport firmware or DMA-engine
emulator. They do not prove physical cache ordering, IRQ timing or playback.
Mode/clear and raw CFG0/base/config writes reject active or staged heads,
unsubmitted kernel lists and input rings with unequal index/phase. A completed
DMA head alone does not prove that the MCU consumed the input ring. Global raw
CFG0 changes check both channels before mutating either. An idle native mode
switch disables the input, resets read/write/direct pointers to the original
SDK reset origin, and enables the new mode; clear resets both write protocols.
Additional real kthreads hold direct usercopy and prove native/raw mode changes
cannot pass it, then return EBUSY until the committed unit is consumed.
Interrupted input-control locks return ERESTARTSYS. Tests also cover raw start/
direct-pointer rejection after uncertain format, retry, and completed-DMA ring
drain followed by a real direct write using the new pointer protocol.

The actual firmware coordinator now holds input control, an engine semaphore
reservation and the MCU transaction mutex in that order. Both inputs/tuners
must be disabled, and active/staged heads, queued lists or undrained rings
return EBUSY before requesting firmware. When the old firmware is ready,
locked MCU reads check all 16 AV and 63 filter enable words before any reload.
Native control ioctls and filter open/release/read share input control; raw MCU
writes use a checked helper. Read-only DMA/memory metadata remains available
before firmware readiness. Direct arbitrary MMIO/debug writes are not a
firmware lifecycle protocol.

Full initialization retains the SDK's exact upload/padding and thirteen buffer
commands, restores both cached input types with acknowledged commands, and
resets idle input/direct pointers and descriptor bookkeeping before publishing
ready. Input-type commands through native and raw MCU APIs share that cache;
write uses its current packet geometry and a reopened channel inherits it.
Invalid/missing images leave a previously ready context untouched. A partial
setup failure blocks kernel writes, raw DMA start/direct commits, native
mutators and filter open/read until successful reconfiguration or full retry.
Diagnostic loadfw completes only the upload stage; allocbufs or full init must
complete configuration before data is accepted. A retry after failed setup can
reload without trusting the stalled old mailbox, because all prior outputs
were proved inactive before that firmware was replaced. Explicit firmware
reload clears MCU output configuration; userspace must configure outputs again.

Twelve added cases compose the complete production DMA, mailbox, firmware
loader/coordinator and native/raw input-control bodies with real Linux
request_firmware, usercopy, semaphores, mutexes and competing kthreads. They
cover all 79 output status slots, seven busy input conditions, preserved live
state on missing firmware/status timeout, held firmware requests versus writes
and output enable, concurrent initialization, interrupted lock waits, upload-only
data gating and final setup/type-command timeouts followed by full retry.
Both cached formats survive reload/reopen, and an actual M2TS write after raw
type selection/reload uses the restored cache and reset pointer origin. This
harness now uses the actual mailbox protocol, replacing its earlier MCU-result
stubs; I/O, acknowledgements and firmware restart remain synthetic. It does
not execute MCU instructions or physical transfers.

These idle decisions are register snapshots, not a demonstrated physical
quiescence protocol. Live-tuner/close-time hardware stopping and physical MCU
restart/stuck-live-mailbox recovery remain open. Mapped userspace descriptor/payload writes occur outside kernel
locks; the legacy caller must finish an inactive list before publishing it.
Shared security-mailbox arbitration is now implemented through the security
provider, with the separate tested scope below. All requested hardware and main-app startup gates
remain open.

Thirty-one filter control/payload cases compile the complete filter source and actual
open/release/read/poll/ioctl/IRQ handler bodies. A real registered character
device exercises Linux VFS, usercopy and shared file references. Control words
for reset, all four types, PID, six mask words, enable and disable match the
manifest-checked SDK control bodies for all 63 filters (252 vectors). This
reference runs under little-endian UML with 32-bit words and the same actual
mailbox protocol; it is separate from the ARM1176 DMA snapshot reference.

Filter controls now hold the MCU transaction lock across each complete request
and propagate usercopy, validation, read, write and final-ACK failures. Failed
reads do not feed uninitialized values into new commands. Mask loads are
explicit unaligned little-endian words. The configured output type is cached
only after ACK and must match the hardware before enabling. A reset failure
does not publish new pointers or a ready open file; close/reopen can retry it.
One owner per filter prevents another open from resetting an active instance,
and actual shared file references retain ownership until the last release.

Enable resets pointers and clears stale IRQ status while the output is still
disabled. It enables IRQ delivery after the MCU ACK without clearing the first
frame's new status. Repeated enable and retry after a late ACK preserve unread
data. Shared high-filter IRQ0 notification remains enabled until the last
filter in 32..62 stops; low-filter masks use one shared spinlock too. Firmware
replacement clears filter IRQ/type bookkeeping while preserving unrelated
IRQ0 bits. Direct calls to the production IRQ handlers wake all 63 real Linux
waitqueues with synthetic status registers, and ignore out-of-range high bit
31 without indexing a nonexistent filter 63. Physical IRQ delivery is untested.

Explicit clear reads the current enable state, pauses and acknowledges the
MCU before resetting pointers/zeroing the mapped I/O buffer, then resumes an
initially enabled output. The old frontend used a physical bus address as a
kernel memset target and also cleared pointers after enable. Clear now uses
the actual adjacent buffer extent; the SDK size macro differs at index 36 on
128-MB layouts, while the DSM232 256-MB layout uses equal sizes there. Tests
check all current-layout extents and guard bytes around a mapped clear. If a
pause times out but completes late, a retry observes and preserves the stopped
state; explicit enable restarts it. CRC-save can be cleared with a checked
read/modify/write instead of an unconditional OR. Invalid buffers/booleans/
slots, every reset/mask timeout stage, private-type publication after held ACK,
concurrent control requests and interrupted MCU lock waits are covered.

The payload helpers now validate both physical pointers, wrap phases and
occupancy against each filter's adjacent bounds before reading mapped I/O.
The exclusive top sentinel is normalized without dereferencing it. Section
reads require a complete aligned 4-KiB bucket, report the actual first-section
size, reject lengths beyond the bucket and return EMSGSIZE for a short buffer.
TS/ES retain the SDK's 188-byte readiness quantum; a large user request now
returns available data. Payloads are staged with memcpy_fromio/kvmalloc and
copied to userspace before RP publication, so allocation/copy failures leave
the data available for retry. The control-node diagnostic read also checks its
entire physical span and uses staged checked usercopy.

PES parsing validates 4..4096-byte bucket lengths, SOP/prefix and alignment,
scans at most the committed ring capacity and trims finite-packet stuffing.
Video PES with declared length zero completes at the next SOP, preserving
all its bytes. A per-filter cursor retains offsets/remaining length across
short reads; RP advances only over consumed buckets. Reset/type/fresh enable/
disable/clear/firmware replacement invalidate that cursor. Cached reads stop
at their validated packet end even if a producer violates ownership and changes
a bucket. Poll and size queries never write RP. Orphan fragments are discarded
only by read (EAGAIN when no complete packet follows); a premature SOP retains
the following packet and reports EBADMSG. A full incomplete packet reports
EOVERFLOW and releases its bounded extent. An orphan prefix is freed before
calling an otherwise incomplete full ring oversized.

The independent payload reference compiles the manifest-checked original
getters and complete payload function bodies with the original 32-bit headers
for ARM1176 and runs them with qemu-arm-static -cpu arm1176. Kernel-only
includes/API environment are adapted; getter linkage uses GCC's GNU inline
semantics without changing bodies. Twenty-one scenarios produce readiness,
read result, pointer and 8-KiB output snapshots. Seventeen compatibility
vectors match; four intentionally reproduce then correct the SDK's six-byte
variable-video clamp, short-PES remainder loss, first-bucket stuffing leak and
oversized TS-request rejection. Complete single-bucket finite PES was also
confirmed compatible. Reports record executable/fixture/source hashes and
QEMU version under filter_payload_sdk_arm_reference; output is in
runtime/filter-payload-reference/.

Fourteen additional Linux payload cases cover all 63 pointer windows, invalid
and impossible phases, top/full/empty/wrapped rings, 3..4096-byte sections,
short-read reassembly across wrapped PES buckets, real user VMA copy faults,
injected allocation failure, passive queries, malformed/truncated/orphan PES,
full-ring bounds and cursor invalidation. A real reader kthread held in
usercopy keeps its RP/cursor unpublished while poll runs and clear waits;
clear proceeds only after the successful copy. The frontend returns payload
errors instead of swallowing TS failures, reports POLLERR for malformed state
and permits read-driven PES resynchronization. Diagnostic reads are bounded
and tested across actual user VMA faults. A changed cached bucket cannot read
into the next packet. Synthetic producer ownership/publication is an explicit
assumption: these tests do not run MCU firmware or establish physical cache
behavior, IRQ delivery, filtering, tuner input or playback.

Xport odd/even descrambler ioctls now call the security provider instead of
mapping/writing the same physical mailbox independently. The original key
format is preserved: des_len is two words, des_idx is 0..7, bytes contain the
high word first in big-endian order, and the provider sends command 0x80000004,
index 0x200 | slot and two little-endian key words. Slots are 2*index plus
zero/one for odd/even. The actual existing cnc_sec_key_write core performs the
mailbox exchange while holding the same sec->lock as sec_io and crypto_chl*.
Malformed userspace copies/lengths/indices now fail before MMIO, temporary
key/parameter arrays are cleared, and firmware failures return EIO instead
of the SDK handler's unconditional success. The existing security-driver
firmware wait/backoff applies; a firmware timeout also returns EIO at this API.

The provider is published only after successful security resource/IRQ/misc
setup. Lookup pins its kref under a separate publication mutex, drops that
mutex before acquiring the transaction lock, and checks alive before I/O.
Removal unpublishes first, deregisters misc endpoints, drains the transaction
lock and marks the device dead before IRQ/MMIO resources are released.
Already-open files and pending kernel calls retain state until their final
reference is dropped; absent/dead providers return ENODEV. Interrupted lock
acquisition returns ERESTARTSYS and releases the temporary provider reference.
The CNC1800L xport Kconfig selects the security provider; the public interface
is include/linux/cnc1800l-security.h. Xport no longer owns a mailbox mapping,
so its platform setup failure model now has 11 resource stages.

Seven new UML cases compile the complete actual security frontend/core,
the xport key helper and exact odd/even ioctl branches. Real registered misc
devices are opened through VFS and use Linux usercopy, mutexes, krefs, borrowed
user address spaces and worker threads. Sixty-four index/parity/key/delay
combinations have the same MMIO trace and final mailbox words as independently
compiled, manifest-checked SDK desckey_write and odd/even handlers. Tests cover
invalid pointers/indices/lengths, firmware rejection, busy/reply timeouts,
absent/dead providers, a concurrent real sec_io ioctl blocked behind an active
key transaction, interrupted transaction-lock waits, and the actual sec_remove
body draining an in-flight key request. An old open file returns ENODEV without
MMIO after removal and frees state only on final release.

The fixture supplies synthetic firmware/MMIO replies and IRQ-resource lookup/
release callbacks. It does not invoke the actual platform probe, physical
security IRQs, firmware, ciphers or encrypted playback. All 123 media cases
pass without kernel WARN/BUG/Oops diagnostics. The separate original-ARM
security regression suite was also rerun: all 6,837 cases remain passing on
current sources, with its explicit host-shim/synthetic-MMIO scope.

`tests/nand-ecc.c` exhaustively tests every one of the 4096 data-bit syndrome
positions, all 24 one-bit ECC faults, and all 8,386,560 double-data-bit
syndrome combinations. It does not test physical NAND timing or analog ECC
hardware behavior. Driver/build/hardware evidence must remain separate.

`tests/check-nand-layout.py` compiles the actual SDK OOB/BBT definitions and
the production CNC layout callbacks with the current kernel's real MTD
OOB get/set functions. All 10,710 nonempty subrange read/write comparisons
across the 16-, 64- and 128-byte OOB layouts match. Both flash-BBT descriptor
definitions match, including marker/version locations, last-block search,
two-bit encoding and write/create/per-chip flags. Flag values are interpreted
using each kernel's own header; NAND_BBT_WRITE changed numeric value between
these kernels. These in-memory tests do not exercise physical flash scanning,
ECC accumulation or flash writes. The original generic NAND core files and
MMC/NAND headers used as references are saved verbatim in the manifest.

`tests/check-sdio.py` independently compiles the verbatim SDK set_ios body
and current upstream dw_mci_set_ios with the actual CNC callback. All 600
bus-width/timing/clock/power/initial-register combinations match the selected
CTYPE, DDR and CLKSEL results, including repeat writes over nonzero register
contents. The former port omitted CLKSEL entirely; the callback now supplies
the original sample/drive selectors and translates legacy DDR bus-width
values to current timing modes. Clock, regulator and reset helpers and MMIO
are synthetic in this test; no SDIO enumeration or Wi-Fi association is
claimed. Both new comparisons run in every normal image build, and their
source-hashed reports are checked by verify.py.

`docker compose run --rm test-security` builds the separate auditor image
(first build: `docker compose build test-security`). It executes the SDK's
actual GPL ARM1176 `cncsec.ko` machine code using Unicorn 2.1.4 against
explicitly synthetic registers, and compares it with the source replacement.
The original module is pinned to SHA-256
`9ca34f0f17c71f95a060bcfb4acf9da6ef226646e373c314628912be10e8270c`.
GNU ld resolves the original ELF's relocations. It is never loaded into a
host/new kernel. Reports in `runtime/reports/security-*-comparison.json`
include hashes of the port and test sources. The tests cover:

- 1,882 low-level mailbox, timeout, DES/AES key-packing, IV and mode cases.
- 4,245 channel register/ring/wrap cases and explicit validation/IRQ fixes.
- 710 actual frontend ioctl/usercopy/block/stream/wrapped-copy cases, using
  host substitutes for kernel primitives; probe/remove/concurrency are outside
  this harness and require kernel/device validation.

These tests do not emulate security firmware, OTP, ciphers or the G-cluster
application. Passing them does not establish protected-content playback.

`tests/check-pcmcia.py` independently compiles the verbatim banked byte helpers
from the hashed original GPL source and compares them with the source port on
synthetic registers. It covers 98,304 single-byte address/space/direction cases,
642 multi-byte/bank-boundary cases and six invalid ranges; it runs in both
normal image builds. It does not exercise the electrical bus or CI cards.

The optional `cnc1800l-pcmcia` module provides `/dev/cnc_socket_ci` and
`/proc/pcmcia_io` only when an explicit DT circuit is enabled. It uses the
actual 256-byte banked window and original six-bit bank mask, not the old
dummy 0x35700000/0x35800000/0x35a00000 linear mappings. The SDK CI ABI's
attribute-read stride of two, attribute-write stride of one and repeated
common-write address are preserved. Address aliasing outside 16 KiB is now
rejected. Reset and ready-pin reads perform hardware operations; unsupported
stream/slot/power controls return errors instead of the old no-op success.
Proc timing commands use checked bounded usercopy; register/CIS reports can
be read back from the file. Generic Card Services needs a separate integration
for banked CIS/I/O access and is not claimed as implemented by this CI module.

The driver exposes the SDK's original ioctl numbers, including their unusual
encoded size of four bytes for larger payload structures. There are deliberate
corrections: reject out-of-range DMA pointers/short buffers; bound firmware and
flush waits; clamp output length before copying; zero version-string padding;
disable the same END interrupt bit that was enabled; wake poll waiters and
report channel-0 completion. Both original threshold operations still use
the original shared offset 0x84. The legacy OTP-named ioctl pair still routes
to PV transactions as the shipped module did; an upgrade never silently turns
those calls into irreversible OTP programming. The standalone low-level OTP
functions are separately tested, but not substituted into that userspace ABI.

### CEC address parsing from acquired EDID blocks

The SDK CEC parser treated every vendor block as an HDMI physical address.
An unrelated VSDB after the HDMI VSDB could replace the correct address and
clear HDMI_Sink; one before HDMI caused an extra wrong physical-address write.
The kernel copy also walked non-vendor/optional payload bytes as block headers.
These are parser errors independent of physical DDC or CEC timing.

A shared bounded parser now walks each complete data block, recognizes the
HDMI OUI 03:0c:00 only with at least five payload bytes, and skips other OUIs
and short vendor blocks. It confines the collection to bytes 4..126, treats a
zero DTD offset as no collection, and checks all block lengths before committing
state. Invalid input returns the retained byte error 255 with no state/address
mutation. A valid block without HDMI clears HDMI_Sink without programming an
unrelated CEC address. The first complete HDMI VSDB supplies the address;
unchanged addresses do not cause a second write. The existing SDK revision
policy is retained. This helper does not acquire EDID or validate its checksum.

Both native Parse861CEC and the default GUI preload use this same helper.
The preload updates the actual three-byte SDK EDID_Data and invokes the SDK's
existing CEC address accessors. Weak initial-load bindings and balanced NOLOAD
lookups cover late RTLD_LOCAL/GLOBAL SDK dependencies without loading a second
library or retaining state across unloads. The SDK library's ELF bytes are
unchanged by this correction. Its existing EDID call uses Parse861CEC through
the PLT; the actual GUI/client/tvcenter loader audits confirm the new binding.
Native extension dispatch additionally selects the first/second page indicated
by CEAOnFisrtPage and stops after read/parser errors. That selected-page/error
change is in the kernel copy; no such SDK binary modification is claimed.

CEC KUnit coverage includes 16 explicit CTA inputs, 8,160 offset/length
combinations. The former extension-dispatch case is superseded by complete
acquisition tests below. The original unmodified ARM
SDK control runs reproduce wrong vendor-address updates and a stale HDMI flag
for three input patterns among 28 calls. The corrected
path passes 64 initial-load plus 64 late-load calls under the original glibc
loader, with both late visibility scopes and four unload/reopen cycles. Every
128-byte ARM input ends immediately before a real PROT_NONE page, and inputs
must remain unchanged. Physical CEC accessors and diagnostic output are capture
fixtures. The late client owns these accessor fixtures too, so all weak state
and function lookups must resolve within its live dependency scope.

Source, SDK/library, ELF probe, input/header, log and output hashes are bound in
hdmi-kunit.json and runtime/hdmi-sdk-reference/cec-evidence.json. The shared
preload in each GUI image must match the exact tested bytes. Driver cases total
412 across 21 groups; Wi-Fi runtime and virtual-radio counts stay 744 and 13.
The separate vendor-block search and HDMI/DVI classification are not covered
by these CEC parser tests. This does not prove DDC acquisition, the remaining
SDK EDID/transmitter state machine, physical HPD/HDCP/CEC/pixels, NAND/Wi-Fi
operation or G-cluster startup.

### Checked master-DDC read transport

Both the native transmitter and the default SDK preload now use the same
byte-counted master-DDC read loop. The old do/while read one byte even for a
zero request, then underflowed the remaining count; the actual original ARM
library faults against a real guard page in that case. Its byte-sized
count-plus-three timeout also wrapped for a 253-byte request, stopping after
one FIFO byte. Terminal NACK, I2C-low and FIFO errors could run recovery while
leaving EDID_ERROR clear, and BlockReadEDID always returned success.

Zero-length reads now perform no bus or output-memory access. Unsupported
nonzero high counts and missing output buffers fail before issuing a command.
The full 1..255-byte range uses an unsigned wait budget. Every data byte
reduces the remaining count; every FIFO-empty or bus-busy wait reduces the
same finite budget. Completion additionally requires the controller to leave
its busy state. NACK/I2C-low/FIFO/stuck-busy/partial-read failures set the actual
SDK/native EDID_ERROR; BlockReadEDID returns a nonzero error. Its zero-length
no-op preserves the existing shared command/error state. The void
BlockRead_MDDC ABI and successful command/header/FIFO order are retained.

Recovery keeps the original policy: NACK mutes CP and disables encryption;
I2C-low has priority over simultaneous NACK, and other faults issue abort,
clock and manual-control clear in that order. The actual SDK binary uses
1200-us pauses, while the saved kernel C uses 2000 us. Each existing owner
retains its value; neither is presented as a measured electrical timing.
No new SDK ELF instruction patch or target-kernel binary module is needed.
The preload resolves the existing SDK state, registers, packet and delay
functions, including live RTLD_LOCAL/GLOBAL late-load scopes.

Two additional KUnit cases execute the complete native transport and checked
EDID caller against an explicit FIFO/status/packet/time peer. Twenty-two
vectors cover zero, 1/8/128/253/255-byte requests, delayed FIFO data, partial
and empty FIFO expiry, terminal status errors, busy-then-idle/stuck-busy,
combined-error recovery, high-count/NULL rejection and enhanced-segment EDID
success/failure. Data/header bytes match actual ARM results; traces without
waits also match exactly. Native/SDK pause differences are checked explicitly.

The original ARM SDK runs 72 comparison calls plus the separate zero-length
SIGSEGV control. The corrected shared transport passes 88 direct plus 88 late
calls under the original glibc loader, with four late unload/reopen cycles.
Real mmap/mprotect puts a PROT_NONE page immediately after each requested
byte count, including zero, and a preceding canary must remain intact. Six
unchanged successful vectors compare the complete original and corrected
SDK register/packet/delay traces, output bytes and command header. Delays and
all physical register/FIFO/CP/encryption operations remain capture fixtures.
Evidence is in hdmi-sdk-reference/ddc-evidence.json and hdmi-kunit.json;
verifiers bind source, binary, probe, trace and image-object hashes.

HDMI cases now total forty and Linux driver cases total 412 across 21 groups.
The existing CEC parser's 128 ARM calls and the mode/worker comparisons remain
separate. Actual GUI/client/tvcenter loader audits must bind both checked DDC
exports. The complete acquisition/classification/cache path is covered by the
replacement below, beyond these transport-only tests. Physical DDC/HDCP/HPD/
CEC/pixels, NAND/Wi-Fi and actual G-cluster startup remain unverified.

### Complete EDID acquisition, classification and cache commit

The complete native EDID processor and the default SDK EDIDProcessing export
now use one bounded acquisition algorithm. The old kernel diagnostic parser
is removed from the active native implementation. Actual original ARM SDK
controls reproduce a false DVI result when another VSDB precedes HDMI, and
when multiple CTA blocks lack the old mandatory block-map layout. Separate
controls show invalid base/extension checksums still selecting HDMI: the old
parser overwrote its checksum error while checking the base EDID version.
The original raw pointer/length was also observable before filling finished.

The new path reads the complete base, verifies its header, EDID version 1 and
checksum, then reads and validates every advertised extension. It walks all
supported CTA blocks and all bounded data-block payloads, selects the first
complete HDMI VSDB, and takes color support from that CTA block. Unknown
extension formats remain checksum-checked raw data. A second complete base
read must match the first, preventing a changed advertisement from being
combined with an older base. The segment pointer resets on every exit.
Only the complete validated allocation is published; failure discards it and
clears the previous cache. The original raw getter and three-byte CEC state
refer to the actual SDK globals, with no duplicate cache or data objects.

Valid HDMI selects HDMI output and the corresponding RGB/YCbCr choice;
input RGB retains the SDK RGB override. Valid DVI uses RGB. Output remains
24-bit as required by the retained SiI9034 policy. Malformed data takes the
legacy DVI fallback with an error flag and no raw cache; transport/reset
failure returns to unplugged processing, and allocation failure requests a
later EDID retry. DVI/failure clears stale CEC capabilities and sets the
existing physical-address state to 0xffff. Unrelated mode/audio/HDCP fields
are preserved. The public buffer-pointer API retains its existing caller
lifetime/serialization requirements; this is not a new concurrent-reader ABI.

The ABI limit remains 255 total blocks (32,640 bytes); the old 0xff extension
count is rejected. A maximum-size case reads all segments, resets segment 0
and confirms the base before publication. Eighteen explicit advertisements
cover base-only DVI including EDID 1.2, vendor ordering, multiple CTA pages
with/without block maps, RGB/YCbCr, bad checksums/header version, malformed
block lengths, DDC failure, changing base, and the maximum advertisement.
Native tests also inject real-allocation failure and segment-reset failure,
refresh a previous valid cache, check all allocations are freed and retry.

The current HDMI total is forty KUnit cases: the obsolete one-extension
dispatch case is replaced by three complete-acquisition/lifetime/maximum-size
cases, with two DVI programming, two HPD polling, two HDCP Ri, four DDC/authentication and four repeater FIFO/SHA cases described below. Overall driver coverage is 412 cases across 21 groups. Native full
acquisition uses an explicit block-read/segment peer; native master-DDC reads
retain their separate real production-body tests. The ARM full-acquisition
path uses the actual shared master-DDC transport with synthetic FIFO/status
and callback peers, the real old glibc allocator/getter and live SDK state.

Seventy-two direct and 72 late calls validate all 16 SDK state bytes, raw
bytes/hash/length, CEC state, segment reset, base confirmation and absence of
partial publication during I/O. Another 24 calls enter the original SDK
siiTXTaskHandler for three HDMI advertisements through the EDIDProcessing PLT.
Interrupt/HPD/CEC and register/FIFO/time behavior remain explicit peers;
transmitter initialization is held off by the normal is_first_time value.
The four RTLD_LOCAL/GLOBAL unload/reopen cycles exercise live dependency
lookup. These probes use PIC references and reject executable COPY
relocations, so the original getter and SDK-private BSS still name one cache.
Thirty-six original SDK calls retain the misclassification/checksum/early-
publication controls. Sources, original/corrected objects, probes and records
are hash-bound in hdmi-kunit.json and hdmi-sdk-reference/edid-evidence.json.

The GUI archives contain the exact tested object; real GUI/client/tvcenter
loader audits check EDIDProcessing in addition to the six previous exports.
This establishes the software acquisition and classification path, including
its controlled SDK task caller. It does not prove a physical EDID read,
HPD stability, transmitter/PLL initialization, HDCP/CEC traffic, HDMI pixels,
NAND/Wi-Fi operation or G-cluster startup.

### Checked DVI initialization and real SDK caller

The native DVI initializer and default SDK export now retain the caller's
input encoding instead of unconditionally replacing it with YCbCr. The
board-specific YCbCr override in ChangeInitVideoMode is retained: all public
DSM232 mode calls still select that input, including PC timings. Explicit
RGB/DVO and other supported input choices are preserved when supplied by a
caller. This does not establish the physical feeder's wire encoding or colors.

Mode indices outside the 100-row timing table and input types outside its
seven conversion rows fail before hardware access. If the actual TMDS helper
rejects its clock/format, initialization powers down the transmitter, clears
output mode/state and the HDCP authentication request, and returns without
publishing DVI-ready, enabling completion interrupts or waiting for the final
success delay. The public void ABI remains unchanged. Already-issued register
writes are not rolled back. These are clock-range/programming results, not
PLL-lock or physical-link measurements.

The preload compiles the exact native init body, replacing its helper calls
with live SDK callbacks. Original SDK video-path, DE, TMDS/PLL and interrupt
instructions still perform their own programming. Weak references and
caller-scope lookup support both initial and RTLD_LOCAL/GLOBAL late SDK loads
without pulling the SDK into other programs. siiTX_DVI_Init is the eighth
export; original GUI/client/tvcenter loader audits check its binding too.

The 42 vectors cover every public mode and added timing row, seven explicit
input encodings, four invalid indices, reserved-format register readback and
a real unsupported-clock branch. There are 168 direct and 168 late calls,
plus 40 calls through the original SDK HDMI initializer's DVI branch. Four
late unload/reopen cycles pass without executable COPY relocations. A
172-call control hides only the new DVI export while retaining the earlier
mode/table/EDID corrections; dladdr confirms that the original SDK DVI body
runs. It reproduces RGB input overwrite and both false-ready failures. All
33 successful YCbCr vector/caller combinations retain complete register
traces, pre/post state and elapsed waits.

Two added KUnit cases compile the native video-path, DE, TMDS/PLL, interrupt
and init bodies. All 16 pre/post state bytes, two 256-byte register banks,
reset/write/read order, observed input, auth state and wait totals match the
actual ARM SDK helper runs for all 42 vectors. Failed native calls then retry
from their live failure state with valid input. Only reset, register I/O and
elapsed-time operations are peers. Total coverage is 40 HDMI cases and 412
Linux driver cases across 21 groups, separate from Wi-Fi software/radio counts.

Sources, control recipe/export map, binaries, full records and logs are
hash-bound by hdmi-kunit.json and hdmi-sdk-reference/dvi-evidence.json. The
GUI archives embed the exact tested preload. No physical reset, monitor,
PLL lock, HDMI colors/pixels, NAND/Wi-Fi or G-cluster startup is established.

### Polling a lost HPD edge through the complete SDK task

The original worker only detected disconnect through a pending HPD interrupt.
A lost or already-cleared edge left the output DVI-ready and powered on even
with HPD low. Reconnecting a different HDMI sink then skipped EDID acquisition
and transmitter initialization, retaining the previous DVI link/cache. This
is reproduced with the actual ARM SDK task and hardware-access peers.

The native task now calls the existing debounced unplug handler before its
normal interrupt/task work. The default SDK task export performs the same
prefix, then runs the original SDK task instruction body. RTLD_NOLOAD opens
only the already-loaded libcstvout; explicit handle lookup avoids recursive
interposition and a balanced reference protects both calls. Function pointers
are looked up for each tick and are not cached across unload/reopen. This
ninth export requires no additional SDK ELF patch or loader dependency.

The existing four-of-five, 10-ms sample policy, transmitter power-down,
interrupt-mask and clock-gate handling are retained. Native whole task,
interrupt, HPD and wake bodies run with explicit pin/register/clock/time
peers and real Linux event locking/waitqueues. One case checks a disconnect
without any pending interrupt, one low notification, no duplicate notification
on the following tick, and a later high notification requesting EDID. Another
checks all 64 attach/detach sample patterns. Unrelated native EDID/init/CEC/HDCP
callbacks fail if reached in these isolated cases; full native initialization
is not inferred from them.

A separate 112 direct and 112 late original-glibc ARM task ticks execute the
complete SDK interrupt, HPD, EDID/DDC and HDMI/DVI initialization paths,
including real audio/video/packet helper instructions. Four scenarios cover
HDMI, DVI, checksum fallback and a real transport error followed by retry.
Each runs seven steps: no sink, attach, stable/retry, normal interrupt detach,
DVI reattach, detach with the interrupt cleared, then a different HDMI sink.
A 112-tick control hides only the new task export; dladdr checks the function
provider. All four controls retain the stale DVI link/cache. Corrected runs
power down on the missing edge, then perform three fresh EDID block reads (base, extension, base confirmation) and run
HDMI initialization on the next attachment. Four RTLD_LOCAL/GLOBAL close/reopen
cycles pass without executable COPY relocations.

Original SDK DVI rereads and the borrowed raw-cache lifetime are retained;
disconnect does not newly free a caller's borrowed buffer. CEC and HDCP are
disabled in these task integration cases. Physical clock/reset/IRQ timing,
DDC signaling, monitor pixels and authentication are outside the evidence.
The complete SDK worker loop and original G-cluster startup are not exercised
by this probe. Results and full records are in hotplug-evidence.json and the
source/binary-bound hdmi-kunit.json. Current coverage is 40 HDMI cases and
412 Linux driver cases across 21 groups. The real GUI/client/tvcenter loader
audits additionally verify the ninth symbol binding.

### Bounded HDCP Ri readiness and original SDK authentication

Native and SDK authentication both waited indefinitely for the transmitter's
Ri-ready bit after writing BKSV. No timeout/error return or unplug check could
run inside that loop. The control worker could therefore stop handling later
mode, hotplug and authentication requests while holding its control mutex.

The native loop now takes at most 1,000 status samples separated by up to 999
one-millisecond waits. Exhaustion returns the existing R0-mismatch error before
the comparator, encryption enable, unmute or Ri-interrupt publication. The
normal task retains its existing request-to-retry transition. This is a
conservative software poll policy, not a measured board timing or guaranteed
wall-clock deadline under scheduling delays. Existing pre/post authentication
waits and the native/SDK AN-generator difference (1 second versus 10 ms) remain.

The pinned SDK has that loop inlined into its exported authentication entry.
prepare-hdmi.py rewrites one guarded 28-word region: the bounded wait, existing
R0 comparator call and unchanged 20-sample post-comparison HPD wait fit in the
same frame. The dead AN-buffer register r6 becomes the counter and returns to
zero before the repeater gettimeofday call. Whole-input SHA, original words,
allocated executable section and absence of overlapping relocations are
checked. Ninety-three instruction bytes change in this region; together with
the prior 10 data and 18 worker-code bytes, these 121 original-byte changes
are audited. The additional transfer guards below account for later redirect/
ELF-header changes. Relocations and the saved original SDK are retained.
A tracked ARMv6 assembly recipe reproduces all 112 replacement bytes exactly;
a disassembly audit finds no direct branch from outside into the rewritten region.

The original SDK runs a 208-call negative control with only the Ri region
restored. A visible fixture escape after 1,000 polls releases its unbounded
case so the test cannot hang. Corrected code must fail before that escape.
Another 208 direct-load and 208 late-load calls run complete original SDK
handshake/comparison helpers and actual task authentication. Thirteen vectors
in both HDMI and DVI cover immediate/delayed/last-poll readiness, readiness
one poll too late, no readiness, R0 mismatch, invalid/error BKSV, HPD exits
and a repeater's part-one/watchdog entry. No RX failure is changed into success.
All 44 unaffected vector/mode/entry combinations preserve the complete
original register traces, final registers and delays. Four successful modeled
warmups per probe establish SDK bookkeeping through real calls, without
editing private globals. Four late close/reopen cycles pass with no COPY
relocations; a gettimeofday peer verifies the repeater's null second argument.

Two native KUnit cases compile the actual authentication, DDC read/write,
validity/comparison, encryption, mute and interrupt helper bodies. State,
1000/999 poll/wait bounds and all 512 final register bytes match the ARM
results for the direct calls. Native/SDK trace differences are not normalized
into a claimed exact trace match; the existing AN delay difference is checked
explicitly. After a timeout, a valid request succeeds using the live failed
register image without resetting the transmitter.

These are synthetic receiver/register/FIFO/clock/elapsed-time cases. They
prove software control flow and comparison/error behavior, not physical keys,
authentication, HDCP timing or HDMI pixels. Repeater SHA is covered by the additional FIFO/SHA checkpoint below. Part-one and periodic-Ri
transfer-error handling is covered by the additional checks below. The current total
is 40 HDMI cases and 412 Linux cases across 21 groups. ri-evidence.json,
source/binary-bound hdmi-kunit.json and the image verifier bind the native
policy, assembly, exact corrected SDK, records and GUI archive. Original
application startup remains unverified.

### Checked DDC writes and authentication transfer-error propagation

The original write transport did not report failure, ignored a nonzero high
count and treated a stuck busy controller as completed. A terminal error could
also disappear between its two final status samples. Authentication consumed
read data despite the checked reader's error flag; the periodic Ri comparator
could keep a failed link authenticated. These behaviors are reproduced with
the original ARM code, retaining all previous mode/worker/Ri corrections.

The native and SDK BlockWrite_MDDC now share a checked implementation. Zero
writes are no-ops; NULL command/data pointers and unsupported high counts
fail before I/O. Data/header/FIFO order, the original finite length-based 2-ms
poll count and successful abort/clock/manual-control recovery remain. Terminal
NOACK, stuck-bus and FIFO errors are latched across all samples; completion
requires the final bus-idle state. The existing NOACK mute/encryption recovery
is retained. The public void ABI reports status through EDID_ERROR without
changing the caller's length. Eight successful vector traces, including delayed
and last-sample completion, match the original SDK exactly apart from that
newly published status.

Native part-one authentication checks every BKSV/capability read and AN/AKSV
write before using data. A failed transfer takes the existing error path,
mutes CP, disables encryption and masks Ri checks. AreR0sMatch initializes its
output and does not read/compare TX Ri after an RX transfer failure. It applies
the same cleanup; the original periodic handler then requests authentication.
The SDK uses that exact native comparator body through a preload that at this checkpoint exported eleven symbols
(the other added export is BlockWrite_MDDC).

Six SDK DDC call sites branch through small post-call guards. They use the
existing relocated EDID_ERROR literal, preserve argument registers and 8-byte
stack alignment, and return to the original continuation on success. Failure
cleans up and enters the existing authentication failure epilogue. A new RX
LOAD contains the guards and a mapped PHDR table. All original LOAD segments,
sections, exports and relocations remain; e_phoff/e_phnum and the six calls are
explicitly audited. Original-byte changes now total 143 (10 data, 129 code,
four header bytes); the append grows the SDK from 98,168 to 98,824 bytes.
The tracked ARMv6 assembly reproduces every one of its 74 words. The old
loader's inability to attribute some added-segment return addresses, and SDK
tail calls returning into the preload, are handled by balanced NOLOAD lookup
of the already-loaded SDK. No additional SDK is loaded into unrelated tools.

The 28 faults span seven transfer stages and NOACK/stuck-bus/FIFO/busy errors.
There are 480 direct-load and 480 late-load ARM calls across HDMI/DVI, direct
authentication, real task entry and periodic Ri handling; 64 of those calls
exercise the periodic handler. The corresponding 480-call control falsely
remains authenticated in every fault case. Corrected calls stop at the failed
transfer, retain no encryption/Ri-enable result and do not newly enable
encryption after an error. Repeater part two remains outside this fault set.

Twenty-one write vectors add 84 direct, 84 late and 76 original calls. They
cover 0/1/5/8/16/255 bytes, delayed/last-poll/stuck completion, terminal and
transient status errors, reserved bits and invalid/NULL/high-count inputs.
Real ARM mmap/mprotect places a PROT_NONE page immediately after each buffer
and makes source data read-only during transfer. Four local/global close/reopen
cycles pass. Earlier normal authentication, Ri boundaries and repeater-entry
comparisons also remain passing with the added guards.

Four added KUnit cases compile the complete native write, authentication,
cleanup and periodic Ri bodies. They compare all write traces and 512-byte
failed register images with actual SDK records, check data/header immutability,
and retry every failed part-one stage from its live failed state after the
receiver fault is removed. Existing 2-ms native versus 1.2-ms SDK read waits
and the AN-generator delay difference are checked explicitly. These are
register/FIFO/receiver/clock/time peers, not physical bus/authentication/pixel
or G-cluster startup results. Current coverage is 40 HDMI and 412 Linux driver
cases across 21 groups. ddc-auth-evidence.json and hdmi-kunit.json bind source,
assembly, PHDR/stub bytes, controls, full records and image-object hashes.
Actual GUI/client/tvcenter loader audits additionally check both new exports.

### Repeater FIFO completion and SHA verification

The native FIFO-drain wait used an eight-bit post-decrement counter. On
exhaustion it wrapped and read bytes that the FIFO had not supplied; readiness
on the last allowed wait could instead discard valid data. The shared native/
SDK reader now uses a wide finite budget, checks NOACK/stuck-bus status before
and after each chunk, and reports failure through EDID_ERROR. NULL nonempty
buffers fail before I/O; zero-length reads are no-ops. A new read command clears
that transaction's error. Failed chunks remain failed until a new transaction.
A full FIFO is readable during a stream, unlike an error on a byte-oriented
block transfer. Complete KSV and V streams require bus idle within at most
1,000 samples and 999 one-millisecond waits. These are software limits, not
measured hardware timing or a scheduling deadline.

The complete SHA path checks count, KSV FIFO, both Bstatus reads and V transfers
before consuming or publishing their result. Its zero-initialized receive data
cannot become an authenticated result after a failed transfer. Errors and a V
mismatch mute CP, disable encryption and mask Ri checks; the real SDK task
requests authentication again. SHA words and accumulators are explicitly 32-bit,
retaining the 88-byte ARM context ABI. A final complete KSV block is transformed
before the following Bstatus/M0 block clears its buffer. Independent digest
comparison reproduces the old 64-device boundary failure and verifies its fix.

The saved SDK also copied its entire KSV stream into a 155-byte object. Streams
above 31 devices overran that cache; the original ARM control corrupts M0 and
fails otherwise-valid digests at counts 66..127. The replacement hashes all
0..635 bytes while storing at most the first 155 KSV bytes, before endian
conversion. Each new SHA attempt clears the cache. Full cache hashes and the
unchanged eight synthetic M0 bytes are checked. These SHA-only probes enter the task at REQ_SHA_CALC. Ready/topology/watchdog
and bounded downstream-information behavior are covered by the next checkpoint.

At this SHA checkpoint the preload exported fourteen symbols, adding MDDCInitReadBlockFromFIFO,
MDDCTakeBlockFromFIFO and SHAHandler. The complete SHA helper bodies are generated
from the production native source with explicit I/O/state callbacks, rather
than a second hash algorithm. The original SDK's M0, error, cache and auth state
are found in its already-loaded scope and held with balanced NOLOAD references.
Compiler-generated memset uses the bundled libc; libdl remains the only direct
DT_NEEDED entry. No new SDK instructions or binary-layout changes are added
beyond the earlier pinned patch. Real GUI/client/tvcenter loader audits check
all fourteen bindings.

The new probe runs 582 records across HDMI and DVI, including every device
count 0..127, all SHA padding positions reached by those counts, each V word
mismatch, first/middle/final KSV or V chunks, last/late readiness, unavailable
FIFO, NOACK/stuck/mixed/busy completion, Bstatus failures, reserved/full status
and HPD exits. Python hashlib independently computes SHA-1 over the KSV list,
Bstatus and synthetic M0, including the receiver's little-endian V words.
There are 4,640 direct-load, 4,640 late-load and 4,640 original-control ARM calls;
all retain earlier transport/part-one fixes. Four LOCAL/GLOBAL close/reopen
cycles pass without COPY relocations. The 13-device fault controls isolate the
original ignored-error and unavailable-FIFO reads from the larger cache defect.

Four KUnit cases compile the actual native FIFO/SHA/encryption/mute/interrupt
helpers, compare complete traces, state, cache/M0 hashes and all 512 register
bytes with the corrected ARM records, and retry failed SHA transactions from
their live register images. Repeating only SHA does not re-enable encryption:
full recovery still requires part-one authentication through the task. Separate
native API checks cover 0/1/4/32/33/127/128/255-byte chunks, nonwrapping timeout
budgets, NULL input, canaries and the 635-byte command's high count. Native
2-ms versus SDK 1.2-ms byte-read waits are checked explicitly. Current totals
are 40 HDMI and 412 Linux cases across 21 groups. sha-evidence.json, raw ARM
records and the source-bound hdmi-kunit.json contain this evidence. Physical
HDCP/keys/DDC, transmitter timing, HDMI pixels, NAND/Wi-Fi and G-cluster startup
remain unverified.

### Repeater ready/topology transitions, watchdog and bounded information

Ready and topology checks now initialize their receive storage and stop on a
failed checked DDC transfer. Both native and SDK helpers mute CP, disable
encryption, mask Ri checks, clear the part-two flags/counter and request fresh
authentication. Exceeded device/cascade topology takes the same cleanup path.
The existing task then cannot enter SHA using failed or stale topology bytes.

The watchdog previously stored elapsed milliseconds in a 16-bit word before
checking expiry. The original SDK controls authenticate a ready repeater after
65,540 or 131,080 ms, or after a matching backward clock change, because the
counter wraps. Native elapsed jiffies and SDK timeval differences are now
bounded before storage. Expiry returns 5,001, clears the active watchdog and
requests authentication with encryption/Ri checks off. The inclusive 5,000-ms
boundary is retained. The SDK keeps its realtime clock basis; backward or
failed reads expire conservatively. Native time uses jiffies, including unsigned
wrap. These are software bounds, not physical or scheduling deadline evidence.

The pinned SDK's private current/start timevals follow its auth-state object
at offsets 4 and 12. prepare-hdmi checks the original watchdog instructions,
anchor literal and RELATIVE relocation against the exact saved SDK, and records
that layout. Runtime lookup uses the actual loader-resolved object, never an
executable COPY alias. Each new part-one exchange clears earlier part-two flags
before calling the original SDK body, matching native entry. A real second
exchange six seconds after a still-asserted first exchange renews its timer;
the original control instead reuses the expired timestamp and fails. No extra
SDK instruction or binary-layout changes are introduced in this checkpoint.

The 164-byte downstream-information ABI contains five BKSV bytes, four topology
bytes and room for 31 KSVs. Its getter now checks authentication and both DDC
queries, reads Bstatus once, copies from the bounded authenticated cache and
reverses each five-byte ID. A failed query or exceeded topology requests fresh
authentication and leaves zero output. A valid count above 31 returns existing
FAILED_ViERROR without accessing beyond the ABI/cache or invalidating the valid
larger link; the complete SHA stream still supports 127 devices. NULL returns
an error before I/O. Unauthenticated queries retain their state and zero output.
The existing SDK convenience wrapper still maps authenticated success to zero
and other results to minus one. No new concurrent-query/cache-lifetime guarantee
is claimed. The optional native bridge/poll wrappers remain outside this test.

There are 68 complete task and 106 information vectors across HDMI/DVI. Every
case begins with real SDK part-one authentication; its live register image,
M0, BKSV and private timestamp carry into the repeater peer. Read-only HPD is
supplied as a connected pin. Independent Python digests drive SHA after ready/
topology checks. Cases cover waiting/ready, 0/1/13/31/127-device task progress,
5-second edges, 16-bit wrap, backward/failed SDK clock, missing assertion,
terminal/busy/unavailable transfers, topology excess and a renewed exchange.
The getter covers every count 0..31, valid larger links, non-repeaters, all
relevant error/state paths, NULL and the unchanged SDK wrapper.

Corrected direct and late probes each pass 1,120 records; a 1,040-record control
hides only the five new exports. Sixteen ready/topology error controls falsely
continue authenticated; six timer-wrap controls do likewise. Two stale-session
controls fail a valid new exchange. Original NULL, oversized and starved-info
inputs are excluded from that batch. A separate original count-32 query with a
PROT_NONE page immediately after byte 164 faults as expected; corrected large
queries return an error and preserve both guard/canary bounds. All corrected
info outputs use the same real guard-page boundary. Four LOCAL/GLOBAL close/
reopen cycles pass without COPY relocations.

Four more KUnit cases compile actual native task, HPD/interrupt, ready/topology,
watchdog, cleanup and getter bodies, with real native part-one/SHA helpers.
They compare full traces, state, 164 output bytes and 512 registers with ARM
records. Native 2-ms versus SDK 1.2-ms byte-read waits are checked explicitly.
The two SDK clock-read failure cases have no native jiffies failure equivalent;
ARM execution covers them separately. Unexpected EDID/init/audio/CEC/part-one
callbacks during the selected native task ticks fail the fixture. Earlier
full mode/init/hotplug/authentication suites remain passing. Current totals
are 40 HDMI and 412 Linux cases across 21 groups. The preload exports nineteen
symbols and real GUI/client/tvcenter audits check every binding. Source, raw
records, guard failure and exact embedded objects are bound by the reports.
Physical HDCP/keys/DDC/clock/IRQ/pixels, NAND/Wi-Fi operation and G-cluster
startup remain unverified.

## Build checkpoints and concrete limits

The rescue and vendor profiles use the same target kernel/driver source.
`build-modern/verification.json` and `build-modern-vendor/verification.json`
record separate successful builds, never a successful hardware boot.

Both reports include 412 passing Linux cases on current captured sources,
including nine ath6kl scan-command cases, fourteen Smart Card cases, eleven USB cases, eight timer cases,
nine watchdog cases, twelve SDIO/MMC cases (seven complete DW-host model
cases), eighteen blitter/DMA cases, ten video-control and twelve video resource/lifetime cases,
fifteen audio control/resource cases, twenty-one clock/power cases, seventeen
pinmux/VIB cases and eleven native-bus pinctrl/transaction cases with Lockdep
and DEBUG_ATOMIC_SLEEP.
A separate original-glibc ARM1176 comparison passes 576 video-SDK cases;
the GUI archive contains that exact guarded SDK correction. Rescue
verification records the comparison without embedding the vendor library.

Earlier uImage checkpoints, after checked repeater transitions/watchdog/information, checked repeater FIFO/SHA, checked DDC writes/authentication transfer errors, bounded HDCP Ri readiness, checked HPD polling/reconnect, checked DVI initialization and complete checked EDID acquisition/classification/cache publication, master-DDC reads and bounded CEC address parsing, checked TVE output enable/reset handling, the fresh bounded ICMP keepalive, checked DHCP completion/configuration, bounded interface-specific route reads, checked command execution/status, factory reads/startup, DW SPI FIFO bounds, nl80211 channel selection, scan-command error handling, checked AP startup, WPS persistence and station control/lifecycle corrections and the Smart Card, USB, timer and watchdog updates:

| Profile | Bytes | SHA-256 |
| --- | ---: | --- |
| Rescue | 4,382,135 | `32f508eea0eed9c1fcebd5f200f3833d13c69c085edab81ecc660c7b71b8d6c0` |
| GUI | 23,457,591 | `dba18a1ff14601c97fa6ea0151cb98a99f084720d742d5fa4208310c4bc2b922` |

The vendor profile includes the original GUI, tvcenter, game client and glibc,
plus rebuilt nl80211 hostapd/wpa_supplicant 2.12 and the original wlanmgr with
its driver backend updated. Sources/configs remain in kernel/userspace/ and
the build output; original SDK source is saved in runtime/vendor-sources/.

The full GUI image now uses XZ/CRC32 initramfs compression with Kbuild's
1 MiB dictionary. At this checkpoint its uImage is 23,457,591 bytes, below
the old boot command's hard-coded 0x18e0000 (26,083,328-byte) NAND read length
with 2,625,737 bytes of margin. No SDK files were removed: all
808 regular files/symlinks, their data/targets and permission/type bits match
the prepared vendor-profile rootfs. Verification reports record the actual
format, uncompressed archive size, file count and read-size margin on each
build. The existing gzip format remains supported by the verifier.
An empty-output rescue build also passed: the rootfs path is supplied in the
initial Kconfig seed, before evaluating its compression choice. Adding that
path only after allnoconfig would silently select gzip instead of XZ.

Fitting that read length does not establish physical NAND boot or application
startup. The GUI image now has the independently checked USB factory wrapper
described above; no physical flash-install/boot-environment update has been
performed for this branch.

The current built vendor-profile rootfs was also checked with
`docker compose run --rm --no-deps -e AUDIT_ROOTFS=/work/build-modern-vendor/rootfs -e AUDIT_NAME=vendor-port-main-app-audit check-main-app`.
All 66 ELF dependency files resolve. ARM1176 QEMU user-mode execution still
ends at GPIO/DirectFB initialization for the GUI (exit 14), times out for
tvcenter (124), and finds no saved gcclient configuration (255). For all three,
the actual SDK loader's binding log confirms that libcstvout uses the tested
VIC/timing tables and mode-conversion function. The loader also opens
and binds the corrected libcsvid.so in all three actual applications. Its
SHA-256 is 7bb7798da09ad481af8f99162de7ef80d27a35411c2160c1a9f57f6d14bde17a;
these bindings establish loader compatibility, not a successful video call
or application startup. The report
is runtime/reports/vendor-port-main-app-audit.json. This runs the actual
executables in an isolated copied rootfs; it neither boots the newly built
kernel nor supplies board devices, and is not a main-application startup pass.

The SDK lacks /GCG/gcclient_setting.ini even though normalrc tries to copy it.
A real device's saved /runconfig may contain the required configuration; no
configuration, keys, driver successes or readiness flags are synthesized.
The boot chain must also supply the real security blob to BLOB_REGION.

The compatibility tests additionally cover all three original regional Wi-Fi
calibration files: only the six MAC bytes and base-EEPROM XOR checksum change;
corrupt calibration, malformed/multicast MACs and output overwrite are rejected.
A signed upstream regulatory.db and regulatory.db.p7s are embedded unchanged.
These checks do not establish RF performance or association success.

### Station bootstrap and current-supplicant receive correction

The relocated station configuration is now prepared before the real supplicant
starts. Unlike the original read-only SDK template path, /runconfig/sta.conf may
not exist on an ordinary STA boot. The previous adapter could launch against that
missing path and fail before the saved configuration was restored. A new helper
publishes the exact SDK olca31 base template through a complete private temporary
file and atomic no-replace link. Existing nonempty regular configurations are
preserved. Empty/nonregular paths and write/sync/close/publication failures return
errors; a concurrent winner is checked and retained. This supplies the SDK's
control-interface defaults, not network credentials or a game-client setting.
The adapted joinable worker retains saved-network restoration, now with checked atomic replacement.

The manager now fork/execs the rebuilt /usr/sbin/wpa_supplicant directly with
nl80211, the selected interface/config and its checked PID-file path. It checks
the actual -B exit status and stops startup on error. Only the child it creates
is subject to the 30-second initialization deadline and wait/reap cleanup;
inherited descriptors above stderr are closed before exec so the supplicant
cannot retain the manager's command/control descriptors. Exit zero proves daemon
initialization only, never station association or application startup.

The SDK receiver's 256-byte datagram buffer had no extra byte for its terminating
NUL. A full reply overflowed it, and current STATUS payloads could be truncated.
The control transport reserves 4 KiB plus a terminator and uses real Linux
MSG_TRUNC to reject oversized datagrams. Its parser preserves equals signs in
values, bounds the original fixed-width SSID/BSSID fields, avoids token-allocation
leaks and safely prints UNKNOWN for new/unrecognized states. Only correctly
prefixed event names invoke event callbacks; an event between a command and its
reply does not clear the pending reply. A STATUS value containing an event name
is not treated as an event. The transport/lifecycle coverage below remains separate from actual supplicant
exchanges on a card, WMI, association and AP operation, which need hardware.

Wi-Fi runtime coverage is now 744 cases, separate from the 412 Linux kernel
cases: 2 firmware, 29 mode-switch, 15 manager-call, 30 station-file/process,
28 packet-parser, 35 control-transport, 25 SDK lifecycle, 38 WPS-persistence,
65 AP-helper, 70 channel-selection, 65 factory-reader, 15 factory-to-manager
startup, 17 setup-script, 82 command-client/daemon, 69 gateway, 81 checked-DHCP and 78 ICMP-monitor cases. Station
tests use real temporary files, permissions, atomic publication
and saved-config replacement, fork/exec/wait and descriptor cleanup, with an
explicit child-process fixture, selected I/O errors and a modeled deadline.
The parser, complete transport and SDK lifecycle tests use ASan/UBSan.
Exact original SDK callback/capacity fails a narrow full-256-byte negative
control under ASan. Packet-parser fixtures select the command reply phase;
transport and SDK lifecycle fixtures use real Linux Unix datagrams, threads
and monotonic deadlines. UI commands, route work, the keepalive API and
shortened SDK worker sleeps are explicit substitutes in SDK lifecycle tests; WPS marker/files are real
temporary files in the lifecycle cases. These are software
results; separate host-loopback/route reads and virtual-radio integration are
described below. They do not establish physical RF or G-cluster startup.
Sources and generated evidence are hash-bound in runtime/reports/wifi-runtime.json,
runtime/wifi-receive/, runtime/wifi-control/, runtime/wifi-control-glue/ and
runtime/wifi-wps/ and runtime/wifi-ap/.

### Fresh bounded ICMP keepalive

The exact SDK myping.c uses the same buffer for its 64-byte transmit request
and IPv4 receive packet. A controlled valid reply changes that buffer's first
byte from Echo Request type 8 to IPv4 version/IHL 69; the next send reuses it.
A separate controlled send failure executes 100 sends with no wait before the
fixture escapes. These two original-code negative controls are excluded from
the passing-case count. They do not demonstrate a buffer overflow or a bad
first-request checksum.

The production replacement creates a fresh request each round, with separate
receive storage and bytewise encoding/checksums safe for unaligned ARM input.
It validates IPv4 header length/total/protocol/checksum and fragmentation,
source address, Echo Reply code/checksum, ID/sequence and complete echoed payload
including a per-round process/sequence/monotonic token. Noise and stale replies
cannot extend the absolute two-second echo deadline. One send is attempted per
round; persistent send failure still waits the normal interval.

The SDK manager passes its selected interface. The worker refreshes that
interface's gateway before each round and retains the SDK fallback
205.171.76.135 when a complete route dump has no gateway. Route errors fail the
round instead of selecting an unverified route. The 64-byte ICMP wire size and
30-second wait after each round remain. The worker never publishes network,
Internet or application readiness. Stop wakes both echo and interval waits,
joins the owned worker and releases its descriptors; an in-progress gateway
query retains its existing two-second bound. Wake/join failure keeps ownership
for retry. Replacing/stopping the manager's monitor preserves this ownership.

There are 76 ASan/UBSan complete-core cases with explicit packet/source/route
and syscall-fault fixtures using real datagram sockets, poll, pipes, threads
and monotonic waits, plus two actual raw-ICMP loopback echo transactions against
the host kernel. The same 78 checks pass as static ARMv6 code under QEMU
ARM1176. Packet fixtures cover malformed headers/checksums/fragments/payload,
stale replies, continuous noise, failed sends, startup rollback, fd zero,
concurrent/idempotent stop, and retained ownership on wake/join errors. The SDK
manager lifecycle group uses an explicit monitor API substitute; it does not
claim to execute this protocol core. The virtual-radio case below executes the
actual ARM core with a real selected-interface route and two replies at the
production 30-second interval.

Hashes and logs are recorded in runtime/reports/wifi-ping.json,
wifi-arm-ping.json and wifi-channel-sim.json. The image verifier checks the
prepared myping.c byte-for-byte, linked monitor API, source/evidence hashes and
absence of the old detached ping_task. Host loopback, QEMU and hwsim do not
establish physical AR6003 SDIO/WMI/RF, board boot, Internet reachability,
NAND/HDMI operation or G-cluster startup.

```sh
docker compose run --rm --no-deps test-wifi
docker compose run --rm --no-deps test-wifi-ping-arm
docker compose run --rm --no-deps test-wifi-hwsim
```

### Checked DHCP configuration and startup completion

The actual saved SDK build's ARM BusyBox 1.19.4 client can obtain a lease and
exit zero after its bound hook exits 23 without applying the address or route.
This is reproduced with that exact ELF and saved glibc on the real UML virtual
radio network, not inferred from the newer BusyBox source alone. The saved
SDK shell hook also ended with exit 0 after unchecked configuration commands.
A shell/client exit check could therefore report successful station setup
without applied network settings.

The manager now calls cnc_wifi_dhcp_start with its checked command transport
and existing managed PID/name-checked stop. Each invocation creates a private
0600/CLOEXEC completion file with a fresh mkstemp name. The filename and expected
interface are passed only to that DHCP invocation. The client still runs the
SDK -n/-t6 or -t20/-p/-i/-s flow and may daemonize after its initial lease.
Client exit zero is necessary but insufficient: startup reads the retained
file descriptor, checks mode/owner/link count, exact framing/length, event,
interface, status and IPv4 values, and then rechecks actual up/address/mask and
its selected-interface default gateway. Missing, malformed, failed or stale
completion cannot start the network monitor. The checked command timeout still
applies; this is not a new whole-callback deadline.

The new /dlink/udhcp_script/udhcpc.script checks lease input and each ifconfig
and route-add result, bounds repeated route removal at 64 attempts and publishes
DNS and DHCP-server files by checked temporary-file/rename operations. Lists
are bounded at eight routers/DNS addresses; IPv4/mask, interface and resolver
text are checked before configuration. The production static ARM event helper
checks the applied IP, netmask, gateway and exact resolver contents, then sends
the existing net_status 1 message through the actual FIFO before committing a
successful receipt. Missing readers, full FIFO and broken readers fail with a
three-second monotonic bound. No regular file is created as a substitute for a
missing UI pipe; SIGPIPE handling preserves a caller's prior mask/pending signal.
A configuration failure records failure and uses the existing dhcp_fail notice.

The startup file is unlinked after the checked call. A renewal can continue
configuring/verifying/notifying, but its writer uses no O_CREAT and never
recreates the retired filename or completes another generation. Startup failure
attempts the existing managed-client stop and preserves the original error;
a stop error is logged. Already applied addresses/routes and notifications are
not rolled back. The original script remains byte-identical as udhcpc.sdk for
its separate zeroconf/unknown-event path. The SDK's optional ARP refresh and
notification extension remain after checked completion. Full GUI consumption,
raw-ICMP monitoring, physical association and all real-device behavior remain
unverified.

There are 81 ASan/UBSan cases, repeated as ARMv6 on QEMU ARM1176, with explicit
route/ioctl and bounded command/stop fixtures. Real files/FIFOs/locks/signals,
atomic DNS/server publication, canonical resolver output, rejected/missing
receipts, malformed fields, mode/link/symlink checks, full/missing/broken readers,
pending SIGPIPE, fd zero, cancellation and retired generations are checked.
One additional prepared-manager case checks that a client returning success
without a valid completion fails station startup and does not launch ping.
The native Wi-Fi total is 744; Linux driver cases remain separate at 412.

The UML suite additionally runs the actual production ARM startup and event
helpers, the saved SDK ARM client/shell/ifconfig/route/arping applets and native
production checked command daemon over real sockets, DHCP packets, guest FIB,
files and a FIFO test receiver. It proves normal checked startup with IPv4 data,
SIGUSR1 renewal after ticket retirement, and a real resolver-rename-to-directory
failure. In the latter the checked shell command reports SDK client exit zero,
but the startup receipt causes rejection and managed-client stop without a new
net_status 1 message. The failure case also checks /proc after a delay and
requires no surviving udhcpc process. It does not launch the SDK manager main or GUI.

QEMU is a CPU/syscall translator inside the isolated x86 UML guest. An exec
alias named udhcpc gives its translated client the native process comm expected
by the unchanged production PID guard; it is the same emulator byte-for-byte.
The fixed translated base -B 0x100000000 avoids QEMU's automatic guest-base
search, which failed intermittently in UML. The emulated ARM virtual addresses
and binaries are unchanged. The [QEMU 8.2.2 ELF loader](https://gitlab.com/qemu-project/qemu/-/raw/v8.2.2/linux-user/elfload.c)
selects its fixed-base validation path for this option. These are explicit execution adapters, not changes to the
ARM SDK client or physical-kernel boot proof. Source, binary and transaction
hashes are recorded in wifi-dhcp.json, wifi-arm-dhcp.json and wifi-channel-sim.json.
The image verifier checks both exact scripts, the tested static event-helper
hash, manager symbol and DHCP build manifest.

```sh
docker compose run --rm --no-deps test-wifi
docker compose run --rm --no-deps test-wifi-dhcp-arm
docker compose run --rm --no-deps test-wifi-hwsim
```

### Bounded, interface-specific default-gateway reads

The SDK route reader had no receive deadline, accumulated an entire dump in an
8192-byte buffer and selected the last default gateway without checking the
interface or metric. Its global output was shared between callers. Two tests
execute the exact original parser and reproduce selecting another interface's
gateway and a worse-metric gateway. These are negative controls, separate from
the positive case count.

The production replacement uses a fresh nonblocking/CLOEXEC NETLINK_ROUTE
socket, kernel-assigned port ID, request sequence and absolute two-second
monotonic I/O deadline. It consumes multiple datagrams through NLMSG_DONE,
checks kernel sender, reply identity, lengths, attributes, error status and
reported dump interruption, and only then publishes a result. Wire headers
and scalars use memcpy for unaligned ARM buffers. No global route buffer or
allocation is used. The 64-KiB per-datagram limit is checked with MSG_TRUNC;
an incomplete/oversized dump returns an error and an empty output. There is no
automatic retry or partial-gateway success. Deferred cancellation waits for the
bounded query, closes the socket, then delivers a pending cancellation.

Main-table, unicast, ordinary IPv4 defaults are selected by lowest metric.
The station/wired setup passes its actual interface; a missing gateway or
preferred on-link default returns an empty result. Unknown interface, malformed
response, interrupted dump and unsupported main-table default nexthop layouts
(multipath, RTA_VIA or nexthop ID) fail explicitly. Policy routing and modifying
those advanced routes are outside the SDK route-delete command's capability.
The retained mygateway ABI remains available; the new raw-ICMP worker uses
cnc_wifi_gateway with its selected interface on every round.
No route is modified by the reader. A route can change after it returns; the
later route-delete command still checks its actual exit status. A lookup or
delete failure prevents DHCP launch and clears/fails station startup instead
of reporting a connected network. This does not bound the entire multi-command
connection callback or establish physical network operation.

There are 64 ASan/UBSan full-parser/transport cases with explicit netlink
address/reply/syscall fixtures and real datagram sockets, poll, cancellation,
deadlines and descriptor cleanup. They include eight syscall faults, fd zero,
a 1200-route multi-datagram dump, wrong-sequence chatter, interrupted/invalid
messages, unsupported defaults, unaligned inputs and 10000 malformed vectors.
Five separate actual host-kernel cases compare read-only NETLINK_ROUTE dumps
with stable /proc/net/route snapshots for all/loopback/default interfaces, a
missing interface and 16 concurrent client-process reads. Two SDK-control
failures remain separate. Both additional SDK manager cases check lookup and
route-delete failures before DHCP with explicit route/UI/command substitutes.
The total Wi-Fi runtime count is 744, including these 69 gateway checks.

The same 64 fixture and five host-kernel cases also pass as static ARMv6
programs under QEMU ARM1176, including the exact original parser controls.
QEMU forwards these calls to the host kernel; this is not booting either new
DSM232 kernel. Source, binary and transaction hashes are recorded in
runtime/reports/wifi-gateway.json and wifi-arm-gateway.json. The image verifier
checks the actual prepared mygateway.c, the new manager symbol and absence of
the old readNlSock symbol. Framing follows the kernel's
[Netlink documentation](https://docs.kernel.org/userspace-api/netlink/intro.html).

```sh
docker compose run --rm --no-deps test-wifi
docker compose run --rm --no-deps test-wifi-gateway-arm
```

### Checked command transport and execution

The old wlanmgr command client waited in 5000 ten-millisecond sleeps for a
fixed UDP acknowledgement. It did not check the command's exit result. Its
receiver reused a static buffer without terminating each datagram and shared
socket/wait flags with a detached thread. The rebuilt client has no receiver
thread: each request owns a connected nonblocking/CLOEXEC loopback UDP socket,
process/sequence ID and absolute monotonic deadline. It validates exact reply
framing and status. Delayed IDs cannot complete a newer command, and unrelated
packets do not restart its deadline. Unknown outcomes have an explicit sentinel;
a missing reply is not success or evidence that a command did not execute.
There is no automatic resend. Stop wakes active requests, rejects queued work
and drains references before freeing the SDK adapter; restart retains distinct
IDs within the process. Cancellation cannot strand adapter references.

The rebuilt /dlink/mysyscmd daemon accepts checked packets as well as the
original SDK raw-command/ACK protocol. Checked jobs return the actual shell
exit code, signal or server error and are capped at 50 seconds. A job whose
absolute deadline expired while queued is rejected before fork. A timed-out
checked job has its owned process group killed and shell leader reaped. A
successful intentionally daemonizing/background command may leave its service
running; commands that already ran cannot be rolled back. Legacy raw commands
keep their system()/fixed-ACK semantics and duration, including long update
jobs. Other tool options delegate to the exact original /dlink/mysyscmd.sdk.
The unchanged runcmd.sh still starts the daemon with -d.

Readiness is atomically published only after exclusive loopback bind succeeds.
Normal or handled-signal shutdown removes only the marker inode published by
that daemon. Idle waiting is bounded so a stop signal immediately before poll
cannot lose its wakeup. Checked child commands close inherited descriptors
before exec.
The manager checks client initialization and startup notification. Its station
connection path checks UI/route/DHCP command results, stops udhcpc through the
existing owned PID/process-name checks, and clears connection state/fails the
control context on setup error. Catch-up of an already COMPLETED station also
fails startup if this network setup fails. Disconnect cleanup still runs after
a notification error; that error is logged.

The 82 command cases comprise 41 ASan/UBSan complete-client cases, 13 SDK
adapter lifecycle/concurrency/cancellation cases and 28 actual-daemon cases.
They use real loopback UDP, threads, deadline locks, shell commands, process
groups and readiness files. Reply/resource faults are explicit client fixtures.
The daemon tests include actual exit/signal status, owned-group timeout,
queued-job expiry, malformed/truncated packets, exact old SDK client source,
legacy ACK compatibility, inherited descriptors, exclusive bind and readiness
inode ownership and deterministic signal-before-idle-poll shutdown. Three
additional mode cases cover DHCP-only stopping and three
SDK control cases cover UI/DHCP/stop failures without a false connected state.
Together the Wi-Fi runtime report has 744 cases; the 412 Linux driver cases
remain separate.

The same 82 cases also pass as static ARMv6 code on QEMU ARM1176. The daemon
and client are actual ARM programs over real Linux loopback; shell jobs use the
container's native /bin/sh. The original SDK client source is compiled intact
as ARM for compatibility. No radio, DHCP lease, physical device or G-cluster
startup is established by these command tests. Source/binary/log hashes live in
runtime/reports/wifi-arm-command.json and the command group of wifi-runtime.json.
The image verifier checks the exact retained SDK tool/script, tested static ARM
daemon hash, manager symbols and both build manifests.

```sh
docker compose run --rm --no-deps test-wifi
docker compose run --rm --no-deps check-main-app python3 modern/tests/command/run-arm.py
```

### Checked factory environment reads

The actual original /dlink/env binary, running as ARM1176 code with its saved
glibc, outputs valid get/gets values but always returns status 1. The port's
setup-wlan.sh checks command-substitution status and therefore stopped at its
first factory-MAC read. A test with that exact binary, valid CRC block and
unchanged setup shell reproduces the stop before any module/netdev command.
The tested binary maps get to /dev/mtd1 and gets to /dev/mtd6, reads an 8192-byte
block, uses little-endian CRC32 and retains the SDK leading-NUL list format.
These are regular-file test blocks, not recovered physical factory settings.

The rebuilt static /dlink/env now uses modern/runtime/factory-env.c for get and
gets, preserving raw value output without a newline and returning zero only
for a successful bounded lookup. It checks the fixed 4-byte CRC plus 8188-byte
payload, complete NUL termination, read/close errors and destination capacity.
Both the SDK leading-NUL and ordinary NUL-separated lists are accepted, including
the first ordinary record. Reads consume exactly the first block even in a
larger MTD partition. Character/regular files are supported; directories, FIFOs
and symlinks fail. Reads are always O_RDONLY/CLOEXEC and descriptor zero works.
The exact SDK binary is retained as /dlink/env.sdk; all other commands are
execv-delegated with unchanged argument boundaries. Its write/erase implementation
is not replaced or validated by this checkpoint, and no physical flash write
has been performed.

The rebuilt wlanmgr uses the same reader for mode/FIRST_BOOT, with the unsafe
SDK env.c/CRC glue removed from its link. Unknown nonempty mode, malformed CRC,
short read, oversized fields and invalid/overflowing decimal integers stop before
interface selection or daemon startup. A valid environment with missing/empty
mode preserves setup-AP selection, while absent/empty FIRST_BOOT defaults to zero.
An explicit tmp AP request does not need persisted mode/FIRST_BOOT and skips
that read. The SDK main's argv declaration is also corrected to char **argv.
This does not manufacture factory country, MAC, calibration or game credentials.

Sixty-five ASan/UBSan cases execute the complete reader/mode helper with real
files, exact SDK CRC reference, both list encodings, 256 CRC-valid random
payloads, bounds/defaults, short/EINTR/error reads, fstat/close failures and fd 0.
The original getter fails two narrow ASan controls for a long value and an
unterminated block. Fifteen additional cases execute the complete adapted SDK
main body with actual factory reads and explicit daemon/netdev/UI/control/sleep
substitutes. The seventeen setup cases use the actual checked native CLI and
boarddata/calibrations, with module/netdev/iw/ifconfig fixtures. These belong to
the 744-case Wi-Fi runtime report, not the 412 Linux driver cases.

A separate 98-case ARM1176/QEMU run includes the same 65-case reader fixture,
12 actual SDK get/gets layout/status comparisons, 16 checked CLI cases, one
harmless argument-delegation fixture and four setup comparisons. The real SDK
command stops startup; the checked ARM CLI plus actual ARM boarddata helper
permit US/GB/JP preparation through the unchanged shell. No module or RF device
is real in those setup comparisons. Physical MTD contents/geometry, SDIO/WMI,
association, HDMI and G-cluster startup remain unverified. Sources, binaries,
SDK/glibc objects and logs are hash-bound in runtime/reports/wifi-arm-factory.json.
The image verifier checks the exact retained SDK object, static checked CLI,
manager symbols, build provenance and tested ARM CLI hash.

```sh
docker compose run --rm --no-deps test-wifi
docker compose run --rm --no-deps check-main-app python3 modern/tests/factory-env/run-arm.py
```

### Checked supplicant control and worker lifetime

The SDK reused one socket and a global reply selector for both commands and
events. A bind/connect failure could leave a closed positive descriptor as its
"running" state, and unanswered commands could wait indefinitely. The port now
uses distinct command and attached-monitor sockets in a private 0700 directory.
An absolute monotonic deadline bounds each exchange, including unsolicited
events. Truncated or NUL-containing packets, invalid ATTACH/PING/OK/STATUS
responses and heartbeat loss fail the control context. Empty transport replies
remain valid, as the real global INTERFACES command returns zero bytes when
there are no interfaces. A failed/expired request invalidates the context so a
late reply cannot be consumed by the next command. Status values that contain
event names cannot trigger a monitor callback.

Stop wakes socket waiters, joins the monitor, waits for callbacks and command
references, joins the saved-config worker and wakes/joins the keepalive worker
before destroying the context. The keepalive owns its raw socket and closes it
before publishing a completed round. Connection and disconnection side effects are serialized
across status catch-up and monitor callbacks, with atomic SDK connection flags.
Checked UI/DHCP command I/O now has the separate per-command deadline above.
Whole-manager stop still waits for its callback; a sequence of commands is not
a single whole-callback deadline. Legacy SDK raw-command duration is unchanged. The normal SDK restoration wait still uses
15/90 iterations with one-second sleeps and bounded control exchanges, rather
than claiming a measured 15/90-second hardware deadline.

Saved station credentials are copied read-only through a private 0600 temporary
file, checked for read/write/sync/close errors and replaced with an atomic
rename before checked RECONFIGURE. Copy errors preserve the previous active
configuration and saved source. Missing saved settings preserve the original
SDK missing-config UI behavior; empty/nonregular/copy failures fail the context.
The template supplies control defaults only; no network/game credentials are
invented. Startup also requests STATUS to catch an already completed station
whose earlier CONNECTED event preceded monitor registration.

A separate test runs the actual built static ARM1176 wpa_supplicant 2.12 binary
under QEMU user-mode with a global control socket and zero interfaces. The
complete production transport exchanges ATTACH/PING and empty INTERFACES,
checks the real heartbeat and closes it. Both measured cases pass, with daemon,
source and executable/log hashes in runtime/reports/wifi-real-control.json and
runtime/wifi-real-control/. Reproduce after the GUI build with:

```sh
docker compose run --rm --no-deps check-main-app python3 modern/tests/wifi/run-real-control.py
```

This executes an actual ARM daemon over real host Unix sockets, without SDIO,
a radio, a network interface, WMI/firmware execution, association, DHCP, board
boot or main-app startup. It is recorded separately from the 744 software cases.
Native verification checks all twelve runtime evidence sets and only labels the
real-daemon report current when source, evidence and built-daemon hashes match.
The Linux count is now 412, including thirteen SPI/NOR, nine scan-command and six added TVE output/clock cases; all
cases retain their captured-source checks. The AP update below replaces
the unsafe ACS/MAC-file readers. Factory reads and initial mode selection are
covered below. Checked station command transport is described above; SDK
environment writes remain unverified; the raw-ICMP replacement is covered above.

### WPS persistence keeps the connected network

The SDK strip_other_ap used an unchecked 30-element network-id array and kept
the last row rather than the network actually in use. With 33 rows its exact
body fails ASan with a stack-buffer-overflow; with three rows and CURRENT on
ID 0 it deletes that connected network. Both negative controls and source/log
hashes are saved in runtime/wifi-wps/ and runtime/reports/wifi-runtime.json.

The port now reads LIST_NETWORKS LAST_ID=<id> pages through the checked control
transport. It validates complete tab-separated rows, strictly increasing IDs,
flags and one CURRENT network, with a 4096-entry bound. It finishes validating
all pages before removing anything. STATUS must identify that same network in
COMPLETED state; it is checked again before each removal and before SAVE_CONFIG.
Only other network IDs are removed. Each REMOVE_NETWORK and SAVE_CONFIG must
return the actual exact OK response. The real daemon writes its active config;
the existing checked helper then atomically copies it to the saved destination.
No shell-formatted SSID, stale temporary list or copied-before-save result is used.

WPS completion markers are updated only after successful daemon save and file
copy. On failed commands/copy, the old saved file and the WPS request flag remain;
the normal connection callback still runs, with a diagnostic for the persistence
failure. A manager configuration mutex serializes saved-network restoration and
RECONFIGURE against WPS persistence. Other independent control clients are not
part of that mutex: connection rechecks detect changes between requests, but the
multi-command operation is not a daemon transaction. A mid-removal failure can
leave the daemon's in-memory list partly pruned; the saved destination is not
replaced until a complete SAVE_CONFIG and checked copy succeed.

Thirty-eight ASan/UBSan cases cover the complete production helper and actual
Unix transport, including 40 networks with CURRENT in the middle, successful
4096-entry processing, over-limit rejection, malformed/repeated/later pages,
wrong/changing STATUS IDs, rejected remove/save, copy/allocation failures and
stop while a request is outstanding. The daemon-protocol fixture executes the
verbatim shipped supplicant 2.12 LIST_NETWORKS formatter and LAST_ID pagination
against modeled types/SSID printer. STATUS, removal and SAVE_CONFIG state are
explicit substitutes; SAVE_CONFIG writes a real temporary file. Three more
complete prepared-manager cases check real marker/saved files after success,
rejected save and failed copy. This does not perform WPS negotiation or prove
radio association, network access, physical flash persistence or G-cluster startup.

### ath6kl scan command errors and channel-list allocation

The scan's shared probe-SSID helper ignored errors from both active-slot and
disabled-slot WMI programming. A failed command/allocation could therefore be
followed by more commands and a successful scan return, using an incomplete
probe table. The helper now returns the first error; callers' existing checks
stop setup before the scan command. This also affects scheduled-scan setup that
uses this helper, although the scheduled-scan state machine is not exercised
by the tests below.

The original channel-allocation branch set the count to zero and skipped the
copy loop; it did not dereference NULL. Its documented all-channel fallback
silently discarded the caller's requested list on allocation failure. The
port returns ENOMEM in that case, with no scan request installed and no begin
command sent. Normal behavior remains unchanged, including the upstream
all-channel fallback when more than WMI_MAX_CHANNELS (32) are requested.
The new patch is exact/reversible over the separately pinned complete 7.3 and
6.18.59 cfg80211.c files and refuses other local edits. Native verification
checks .dsm232-ath6kl-scan.json and the patcher/source hashes.

`docker compose run --rm --no-deps test-wifi-scan` boots Linux UML and runs nine
cases. The tests compile complete production readiness/scan/probe-table bodies,
the real buffer allocator and six WMI payload/allocation bodies using actual
ath6kl/cfg80211 structures, Linux netdev and SKB APIs. The shipped fw-3.bin is
hash-checked and its capability IE is independently read as 0x96; that fixture
selects the real BEGIN_SCAN path. Tests inspect its channel/rate/no-CCK/foreground
payload, the older START_SCAN path, 32/33-channel behavior, existing user filters
and active/wildcard/match/disabled probe slots. Every one of 19 WMI sends and
19 command-buffer allocations is failed in turn; both probe-table loops stop
at the first error. A separate channel-list allocation fault returns ENOMEM.
Lockdep and DEBUG_ATOMIC_SLEEP are enabled, with no kernel warning/oops.
Scheduled-scan shutdown and the final WMI send/sink are explicit substitutes;
no firmware command is executed and no reply, scan completion or radio is
supplied. These cases do not execute cfg80211 core or a userspace ACS scan.

The same nine cases run against the exact original scan/probe bodies as a
negative control: six pass and three fail, with no crash. They demonstrate
ignored WMI/command-allocation errors and widening the channel list on memory
failure. Before/after full source references, generated bodies, test source,
Linux binaries/configs/logs and results are retained in runtime/wifi-scan-before/
and runtime/wifi-scan-kunit/, bound by runtime/reports/wifi-scan-before.json and
runtime/reports/wifi-scan-kunit.json. Reproduce the original behavior first with:

```sh
docker compose run --rm --no-deps test-wifi-scan python3 modern/tests/wifi-scan/run.py --baseline
docker compose run --rm --no-deps test-wifi-scan
```

This fixes an error-handling prerequisite for current-kernel scans. The separate
userspace channel selector below uses current nl80211. Target WMI execution,
physical scan results, SDIO/RF,
association, DHCP, NAND/HDMI operation and G-cluster startup need hardware.

### Checked AP configuration and startup

The original ACS and MAC-file readers copied stat.st_size bytes into 16-byte
stack buffers. The exact SDK functions fail separate ASan negative controls
with 128-byte fixture files. The new AP config helper reads a bounded actual
interface address, validates an ordinary unicast MAC, and derives the original
G-cluster suffix from its final two bytes. There is no env/sed temporary-file
race or synthetic UNKNOWN address. Hidden standby AP requests still return
without stopping the active station.

The generated visible AP config retains the SDK's open setup network, five
client limit, WMM, beacon/DTIM and logging settings, using nl80211. A complete
0600 temporary file is checked for write/sync/close errors and renamed into
place. Invalid MAC/interface/channel or file errors leave the old config intact.
The caller uses /sys/class/net/wlan1/address, already checked against factory
calibration by setup-wlan.sh. The helper accepts channels 1..13; kernel/firmware
regulatory acceptance is separate. The legacy ACS binary refers to fixed wlan0
while AP mode uses the single interface renamed to wlan1. The manager now uses
the checked nl80211 channel selector below before writing the AP configuration.

The manager execs hostapd directly with checked -B/-P results and closes inherited
descriptors in the child. The per-interface control socket must report ENABLED
before checked ifconfig and current-BusyBox udhcpd invocations run. The AP flag
is set only after those steps; main returns failure when setup fails. Partial
startup calls the existing bounded PID/process-name checks for hostapd/udhcpd
and brings the interface down only if those checks succeed. Hidden callbacks
cannot affect the station. A shared fork/exec/wait helper also retains the
station's child-status, descriptor cleanup and 30-second initialization limit.
IP/DHCP command invocations have three-second limits. A successful daemonizing
udhcpd invocation is not proof that its child bound a socket or served clients.
AP state polling checks a five-second elapsed-time window between exchanges;
an in-flight control exchange has a separate bound, so this is not an exact
five-second whole-call deadline.

Sixty-five ASan/UBSan AP-helper cases use real temporary files/processes and
Unix datagrams, with explicit child-process and hostapd-protocol fixtures. They
cover MAC/argument bounds, channels, private atomic replacement, file errors,
real child status/reaping/descriptor closure and ENABLED/pending/disabled/bad
status paths. The 15-case manager group separately checks each AP setup/failure
boundary and cleanup ordering with helper substitutes. Three added mode-adapter
cases verify AP-only stopping and refusal of a reused unrelated PID. Sources,
executables, negative controls and logs are bound in runtime/wifi-ap/ and
runtime/reports/wifi-runtime.json. No RF, AP client, real network configuration
or DHCP service is supplied by those fixtures.

A separate two-case test passes the real generated config to the built static
ARM1176 hostapd 2.12 under QEMU user-mode. It accepts the config, enters nl80211
initialization and exits unsuccessfully because the environment has no working
nl80211/radio. An intentional unknown option is rejected by the actual parser.
This confirms parser compatibility only: AP startup is explicitly false in
runtime/reports/wifi-real-ap.json. Daemon/config/source/log hashes are recorded
in that report and runtime/wifi-real-ap/. Reproduce after the GUI build with:

```sh
docker compose run --rm --no-deps check-main-app python3 modern/tests/wifi/run-real-ap.py
```

This does not establish AP operation, firmware/driver initialization success,
association, DHCP packets, NAND operation, HDMI output or G-cluster startup.
Factory reads, initial mode selection and checked command lifetime are covered
above, as is the raw-ICMP replacement. SDK environment write/erase remains
unverified.
Physical validation still needs a board.

### nl80211 automatic AP channel selection

The complete selector in modern/runtime/wifi-channel.c uses raw generic netlink,
with no libnl dependency. It requires exclusive ownership of a down STA/AP
interface, resolves nl80211 and its scan group, reads split wiphy capabilities,
temporarily enables a station interface for a passive 2.4-GHz scan, and waits
for its own interface's completion event. It then reads fresh BSS records and
restores the original interface flags/type before rechecking allowed channels.
Every request shares a monotonic deadline; cleanup has a separate bounded
exchange window. Failed or ambiguous type/flag changes are also restored.

Candidates exclude disabled, NO_IR, radar, NO_20MHZ and indoor-only channels;
channel 14 is excluded from the generated g-mode AP. The selector scores the
overlap and received signal of fresh BSS records, deduplicates observations,
and prefers 6/1/11 for equal scores. This is an occupancy heuristic, not survey
airtime or a guarantee of throughput. hostapd/kernel/firmware retain final
regulatory validation. Only scan-busy, unsupported, aborted and timed-out scans
permit an explicitly logged fallback, still chosen from current permitted
channels. Invalid regulatory data, malformed/interrupted dumps, permission or
cleanup errors fail startup; partial results do not count as a completed scan.

Seventy ASan/UBSan cases execute the entire scanner over real Unix datagrams,
threads and deadlines with explicit kernel-frame, peer-identity and netdev-ioctl
fixtures. These cover split/zero-index attributes, unaligned ARM-safe parsing,
freshness/deduplication/ranking, regulatory changes, fallback, malformed replies,
ACK/event ordering, incomplete dumps, resource failures and state restoration.
A separate native binary queries the actual Linux nlctrl controller, without a
wireless scan. The same 70-case fixture also passes as static ARMv6 code on QEMU
ARM1176. That instruction/ABI check retains its protocol/ioctl substitutes and
does not establish real nl80211 scan or RF behavior. Reports bind sources,
binaries and logs in runtime/reports/wifi-runtime.json and
runtime/reports/wifi-arm-channel.json.

```sh
docker compose run --rm --no-deps test-wifi
docker compose run --rm --no-deps check-main-app python3 modern/tests/wifi/run-arm-channel.py
```

### Linux virtual-radio integration

`modern/tests/wifi-hwsim/run.py` builds an isolated Linux UML guest with three
mac80211_hwsim radios and no external/TAP network backend. Native hostapd,
wpa_supplicant and BusyBox are built from the same pinned source/configuration
inputs used by the port. Their isolated build copies cannot overwrite ARM
production executables. A source/compiler/binary-hash manifest controls caching.
A small guest launcher executes the complete production AP start body and
channel/config/control/process helpers, plus the production station launcher,
without replacing netlink, ioctls, daemon replies or DHCP packets.

The first six integration cases require a fresh real cfg80211 scan to observe a
virtual neighbor on channel 6, selection of another permitted channel, an
ENABLED AP, a COMPLETED station association, and a real DHCP exchange yielding
192.168.8.100..200. The selected channel and fresh-BSS count come from the
production selector's log; fallback cannot satisfy the test. The guest uses
host-generated random entropy solely to seed its VM RNG. This is not firmware
or interface readiness injection. Lockdep/DEBUG_ATOMIC_SLEEP are enabled and
kernel warnings/oops fail the run. Logs, native binaries, initramfs list,
kernel/config, input sources (including IPv4 FIB, netlink and namespace core)
and manifest are hash-bound in
runtime/reports/wifi-channel-sim.json.

The three virtual radios are explicit test peers. They do not change the
DSM232 firmware's one-interface constraint. This checks the common Linux
wireless/AP/DHCP software path with native guest userspace, not AR6003 firmware,
ath6kl WMI, SDIO, RF/electrical behavior, ARM DMA or board startup. The added
full ARM station scenario below executes manager main, factory parsing and
mode selection with an explicit factory-file fixture. Physical factory MTD,
association and G-cluster startup remain untested. The thirteen
virtual cases are recorded separately from the 744 runtime software and 412
Linux driver cases.

The fifth case applies the actual DHCP lease and router through the isolated
guest's explicit lease hook, then adds a preferred on-link default on loopback.
The complete production gateway reader queries the guest's real NETLINK_ROUTE:
wlan2 returns the leased 192.168.8.1 gateway, while the unfiltered query selects
the competing on-link default and returns an empty gateway. The native helper
has no syscall or reply substitutes here. The guest hook is not the SDK DHCP
notification/UI script, and these route changes stay inside the UML guest.

The station now runs in its own real network namespace; a fixture helper uses
unshare and actual nl80211 SET_WIPHY_NETNS to move its complete virtual radio
before starting the actual station launcher/supplicant. The AP and DHCP server
stay in the original namespace. Keeping them together made the AP's IP a local
address on the station's own IP stack, which is not a faithful external-router
topology and caused gateway insertion to fail. The separated namespaces keep
the AP and station addresses local to their respective real IPv4 stacks.

The sixth case sends two actual ICMP echo packets from that station to the AP
through the hwsim/mac80211 IPv4 data path and requires two replies with no loss.
Thus the DHCP result is applied to a real interface, the gateway is read from
the ported kernel's FIB and actual L3 data crosses the virtual wireless link.
This uses three virtual radios, including the scan neighbor, and does not
establish one-interface DSM232 STA/AP coexistence, physical AR6003 SDIO/WMI/RF,
ARM DMA, target DHCP, Internet routing or board/application startup. All thirteen
virtual cases stay separate from the 744 runtime and 412 driver cases.

Five more cases cover the actual SDK ARM client and checked startup path,
bringing the DHCP/IPv4 part of this suite to eleven cases. First, that client obtains and applies a
lease through the explicit guest hook, with actual IPv4 packets. Second, it
still exits zero when a hook exits 23 and applies no gateway. The final three
cases execute the production ARM DHCP startup/event helpers and updated script
through the real checked command daemon and SDK ARM client/shell/network tools:
successful startup/data with DHCP-provided DNS/domain contents, renewal after
ticket retirement, and rejection/stop of
a real DNS filesystem failure despite SDK client exit zero. The FIFO receiver
is an explicit capture peer, not the G-cluster GUI. These DHCP-only cases do
not launch manager main; the separate full station scenario below does. A twelfth case runs the
production static ARM raw-ICMP worker after checked DHCP and renewal: it reads
wlan2's real gateway each round and receives two matching replies over hwsim
with the normal 30-second post-round interval, then stops and joins. Its binary,
source and measured interval are hash-bound in the same integration report.

```sh
docker compose run --rm --no-deps test-wifi-hwsim
```

### Complete ARM station-manager and WPA2 path

The thirteenth virtual-radio case starts the exact static ARM wlanmgr and
wpa_supplicant bytes from the current GUI profile under ARM1176 translation.
The real hwsim radio moves into a fresh network namespace and starts as wlan0;
private mount namespaces provide separate /var, /tmp, /runconfig, /cavium, /etc
and network sysfs views. The AP peers and DHCP servers remain in their original
namespace. This prevents the station mode helper from stopping its test-router
processes through shared PID files. Both original virtual APs remain enabled
after the scenario, checked through their real control sockets.

Only the factory image and saved network are explicit input fixtures: a
CRC-valid 8192-byte regular file at /dev/mtd1 selects sta/FIRST_BOOT=0, and saved
credentials select the public WPA2 test peer. This is not reading physical
factory storage or inventing user credentials. The unmodified ARM manager main
executes its factory reader, production mode/launcher/control code, restoration
worker, RECONFIGURE/STATUS/event processing, checked command protocol, SDK ARM
DHCP client and checked event hook. The actual ARM supplicant performs real
nl80211 and EAPOL operations against the current Linux hwsim/mac80211 stack.
The native peer requires WPA2-PSK with CCMP; actual STATUS must report COMPLETED,
WPA2-PSK, CCMP and its expected SSID. The process comm must remain
wpa_supplicant for the unchanged owned-PID checks.

A real second DHCP server gives the station 192.168.9.100..200, gateway/DNS
192.168.9.1 and domain dsm232.manager.test. The test checks the actual IP/FIB,
resolver file and captured network_connect/net_status notices, and sends two
ICMP packets through the encrypted virtual link. Main remains live and its
startup success notices must occur once. An actual supplicant TERMINATE ends
main through its control/config/keepalive stop path with the expected status 1;
this is deliberate test shutdown after the connected observation. The fixture
then explicitly stops its DHCP daemon. The FIFO consumer is a capture receiver,
not the GUI; AP/command-server/CLI processes remain native guest executables.

Stock QEMU 8.2.2 returns EPROTONOSUPPORT for NETLINK_GENERIC before calling the
kernel. This was observed in the actual ARM supplicant syscall trace and agrees
with the [upstream socket implementation](https://raw.githubusercontent.com/qemu/qemu/v8.2.2/linux-user/syscall.c).
The test translator is built from the pinned official 8.2.2 archive with a
small opt-in patch: DSM232_QEMU_NL80211=1 permits same-endian ARM32-on-x86_64
Generic Netlink wire data to reach the real kernel. Existing socket/msghdr/
sockaddr/cmsg ABI conversion is retained, and no kernel reply, family, device,
association, key or packet is synthesized. Only nlctrl/nl80211 is validated;
this is not general family or cross-endian support. The remaining twelve
scenarios keep the installed, unmodified translator. The test translator is
not included in the DSM232 images.

Four separate tool probes compare native nlctrl lookup, installed-QEMU refusal,
patched-QEMU refusal without opt-in and actual family-16 lookup with opt-in.
Archive, patch, prepared-source aggregate, configure options, binary and probe
hashes are in runtime/qemu-genl/build.json. ARM image binaries, QEMU tool inputs,
private-mount launcher, factory fixture, kernel/config, logs and peer sources
are bound in wifi-channel-sim.json. Verification checks these bindings and the
actual GUI archive's manager/supplicant digests. The virtual count is thirteen;
Linux-driver cases remain 412 and runtime software cases remain 744. Physical
NAND/factory contents, AR6003 firmware/SDIO/WMI/RF, ARM kernel boot, HDMI and
G-cluster startup remain unverified.

```sh
docker compose run --rm --build build-test-qemu-genl
docker compose run --rm --no-deps test-wifi-hwsim
```

### Single-interface Wi-Fi startup correction

The unchanged SDK `fw-3.bin` is accepted by the actual current ath6kl API
selector/parser as API 3: OTP 3,998 bytes, firmware 102,215 bytes, patch 388
bytes, capabilities 0x96 and patch address 0x57fe7c. It has no VIF_MAX IE.
The driver's `core_create` defaults therefore retain `vif_max=1`, and its
actual add-interface guard rejects a second interface. The previous startup
script required adding wlan1 while wlan0 already existed, which would stop
Wi-Fi initialization even if the card and firmware had booted successfully.

The startup script now uses the one existing interface, verifies the factory
MAC again on a repeated invocation and preserves a running AP on wlan1.
It never raises the firmware interface limit. Before starting a supplicant
or AP, the rebuilt SDK wlanmgr stops its previous daemons through checked
PID files, verifies process names and waits at most three seconds per daemon.
It then brings the interface down and renames it to wlan0 for STA or wlan1
for AP. The SDK's AP DHCP configuration still refers to wlan1. The hidden
standby AP callbacks return without touching the active station. The
manager stops AP daemons through bounded PID/process-name checks; mode changes
use the same checked PID-file termination mechanism. STA and AP are selected
exclusively; concurrent operation is not implemented with this firmware.
The SDK BusyBox disables FEATURE_PIDFILE for udhcpd, so `/dlink/udhcpd`
selects the already embedded current BusyBox applet with that feature
enabled. It retains support for the original lease/notify_file configuration.
The SDK udhcpc explicitly forces PID-file support independently of that
global option and is passed an explicit PID-file path by wlanmgr.

The initial `docker compose run --rm test-wifi` checkpoint ran 40 cases: two complete ath6kl
firmware-parser/API-selection and second-interface-guard cases, 23 mode
adapter process/ioctl cases, three actual SDK daemon-control body cases and
12 production startup-script cases in an isolated chroot. The latter execute
the actual board-data preparer against US/GB/JP calibration files. All use
explicit substitutes for device enumeration, radio commands, process waits
or netdev ioctls; none prove physical transfers, RF behavior, authentication,
DHCP traffic or G-cluster startup. The report is
`runtime/reports/wifi-runtime.json`, with input hashes, firmware metadata and
the separate test scopes. Both normal image builds run these checks and
require current results. The vendor build also records and verifies the
original/prepared wlanmgr sources and the embedded ARM binary hash in
`userspace/wlanmgr-build.json`. Sources are prepared afresh on every build;
an old build-directory sentinel cannot silently retain obsolete adaptation.

## Optional CN100 port

CN100 no longer registers a global MAC at module initialization. An explicit
DT node supplies the hardware IRQ and shared clock/pinmux controllers; the
DSM232 node is disabled. The original fixed Ethernet DMA carveout and hardware
register/descriptor layout remain. NAPI returns the actual work count, rings
and packet lengths are checked before access, and TX descriptor writes are
ordered before the DMA doorbell. MDIO waits are bounded. TX-timeout recovery
runs in process context and synchronizes with interface shutdown/removal.
Both rescue and GUI images compile/link/embed the new module successfully;
this is not evidence of a working physical Ethernet interface.

### Firmware upload and BMI transfer errors

`docker compose run --rm --no-deps test-wifi-bmi` boots another Linux UML
kernel and executes the complete production BMI C file, actual ath6kl
structures, and the selected hardware-parameter, firmware-parser, upload and
logging function bodies from the saved target source. Linux allocation and
request_firmware load the original fw-3.bin and all three regional board
files from the test initramfs. The non-OF board fallback is used. A real
cfg80211/wiphy lifecycle is not exercised: its structure only holds parser
state. No test firmware, calibration or readiness file enters the product.

The first case checks the OTP's 3,998 bytes, firmware's 102,215 bytes and
patch's 388 bytes, including the compressed streams' zero padding, every
base/extended board-data byte, dataset address and initialization fields.
The parser output and transmitted OTP/image/patch bytes are compared with
independent fixed-offset slices of the reviewed original container, each
checked by a pinned SHA-256 and loaded separately through request_firmware.
The HIF transport, target control RAM/register replies, OTP response and
compressed-stream sinks are explicit fixtures. Capturing those streams does
not decompress or execute the target firmware and does not perform SDIO/MMC
transfers or produce firmware-ready/WMI responses. Enumeration, DMA/IRQ,
association, radio behavior and the main application remain unverified.

The second case injects EIO once at each of the 475 HIF read/write transfers
in the normal upload sequence. Before the fix, calls 23, 29, 52, 53, 470 and
473 exposed ignored board-extension/base initialization, OTP execute,
app-start and dataset-head errors: upload could continue or return success.
Five call-site corrections in four upload helpers now return the original
error and stop further BMI transfers. A subsequent upload after resetting
the explicit target fixture succeeds. This is not a physical recovery test.
The existing hardware-start caller checks that upload return before BMI_DONE
and follows its power-off branch; later HTC/WMI startup is not executed here.

A DSM-232 running the 7.3 port staged its factory MAC in the selected JP
board file, but the AR6003 reported a different MAC in its firmware-ready
event. The original OLCA32 SDK loads the same API3 container and passes 3 in
the OTP execute command. The earlier SDK loader documents these bits as the
MAC and regulatory overrides from the staged board file. The DSM-232 DTS
sets `dlink,preserve-otp-board-data` on SDIO function 1 so the 7.3 driver
uses this value for the matching AR6003 HW2.1.1 API3 OTP. The driver rejects
an opted-in device with incompatible hardware or missing or differently sized
OTP and uses parameter 0 without the property. The two added UML cases check
the exact BMI parameter, unchanged entry address, staged board data and error
handling. The target's actual use of the data requires hardware validation.

`modern/patches/ath6kl-upload.py` accepts only the exact original 7.3 or
6.18.59 init.c, or an exact reviewed patched form. Both original hashes were
checked against the checksum-verified pinned kernel archives. The patcher
rejects local or unknown edits and records original/patched/patcher hashes. prepare.py applies
it to fresh and existing saved trees; both native-profile verifiers check the
entire resulting file and provenance. The BMI report also fingerprints the
source bodies, complete headers, firmware loader, fixtures and inputs.

Pre-fix logs/source are in runtime/wifi-bmi-before/. Current kernel/config/log
hashes and the test results are in runtime/reports/wifi-bmi-kunit.json and
runtime/wifi-bmi-kunit/. Native verification records them separately under
wifi_bmi_kernel_tests, alongside the earlier 40 runtime fixture cases.

### GPIO character-device registration and SDK interface

`docker compose run --rm --no-deps test-gpio` adds ten Linux UML cases that
compile the complete production GPIO frontend, its actual status/procfs
adapters and native pin accessor bodies. The native accessor callbacks are
registered through real gpiolib, with an explicit RAM register/input fixture.
The native platform probe, chained GPIO interrupt controller and electrical
pins are not exercised. Character class/cdev/device/proc registrations,
VFS open, the ioctl wrapper, read/write, usercopy and teardown use real Linux
APIs. VFS character nodes are created in the test initramfs; automatic
board devtmpfs publication and main-application startup remain unverified.

A separate ARM1176 QEMU probe executes the saved libcsgpio Open,
SetDirection, Read, Write, EnableInterrupt, DisableInterrupt and Close APIs
with the actual SDK glibc/pthread loader for all 64 pins. Device syscalls,
event framework lifetime and logging are explicit fixtures;
malloc and mutex operations are the SDK's implementations. It captures
/dev/gpio0..63, direction ioctl 0x40044703 with immediate 0/1 arguments,
one-byte ASCII reads/writes, invalid-write rejection and API return codes.
The kernel test applies that direction command and the ASCII protocol to
all 64 real VFS files, including both GPIO register banks. GPIO ioctl sizes
now explicitly encode __u32 instead of unsigned long: ARM command numbers
are unchanged, and the 64-bit UML test uses the same saved ARM ABI.

The old frontend ignored cdev/node creation failures, leaked its class on
allocation failure, left device/proc/class registrations on cleanup and
allowed opens while later lines were still being created. The initial four
cases failed before the fix. Registration now checks every result, reports
the error, removes completed registrations in reverse order and permits a
subsequent registration. The file open gate remains closed until every
line and both proc interfaces are ready. The helper also handles repeated
cleanup; this is a built-in late-init frontend, not an unload-with-open-files
or GPIO hardware hot-unplug test.

The 197 failure vectors cover region/class/array allocation, all 64 cdev
allocations, all 64 cdev additions, all 64 device positions and both proc
entries. They check that no
later registration is attempted, no successful registrations remain and a
full real registration/cleanup succeeds afterward. A VFS open attempted
from the eighth device's publication callback must fail with ENODEV. Test
cleanup can retire leaked resources after a failing assertion for review;
passing retry paths use only the production rollback helper.

Each cdev is allocated independently with cdev_alloc rather than embedded
in the line array: a racing chrdev_open can retain a kobject reference even
when the readiness gate rejects the open. Rollback removes the cdev but
lets its final reference release its memory after the line array is freed.
The fifth case retains an actual cdev reference across a later publication
failure, verifies it survives complete rollback and releases that last
reference through Linux's kobject API.

Pre-fix logs/source are in runtime/gpio-before/. Reports and kernel/config/
log/input hashes are in runtime/reports/gpio-kunit.json and runtime/gpio-kunit/.
Native verification records gpio_kernel_tests separately from the existing
13 IRQ/frontend cases. Those older slice tests explicitly begin after
registration; their assertions remain in place. Their synthetic diagnostic
fixture now distinguishes output-value status from the pinmux mask, as the
actual status helpers do; clearing an output value still must not permit a
second open.

Four further cases reproduce and fix descriptor ownership conflicts. Before
this change, a native GPIO consumer could hold GPIO10 (the board's Wi-Fi
reset line) while an SDK open, cross-pin ioctl or proc command changed it.
All four new cases fail on that previous implementation, with the existing
five registration/interface cases still passing; logs and source are saved
in runtime/gpio-ownership-before/.

The native provider now requests its own gpiolib descriptor for each SDK
open and releases it after event teardown at final close. Native consumers
and SDK opens exclude one another through real Linux descriptor requests,
independently of the old diagnostic output bits. A native output-low claim
on GPIO10 is an explicit mmc-pwrseq-like fixture, not execution of the board
power sequence. Conversely all 64 SDK opens, including low latch writes,
reject a native claim until close.

The saved cross-pin read/write ioctl remains supported through a temporary
exclusive descriptor claim. Proc commands use the same temporary ownership
and release it after both success and backend failure. They reject native
or SDK-owned targets. IRQ configuration must name the file's own minor:
previously a file could register an IRQ on another line that its close did
not release. Input/output direction now uses gpiolib so its direction and
IRQ bookkeeping agree with the actual inverted DDR, preserves the output
latch when changing direction and rejects output on an enabled IRQ. Direct
latch writes while input is selected retain the vendor behavior. The GPIO
suite checks the real gpiolib IRQ reservation API, not electrical delivery.

Resource cleanup closes the open gate before removing proc entries and
waits for those callbacks outside the frontend mutex. This allows a proc
writer to observe shutdown rather than deadlocking proc removal. The
GPIO ownership work does not establish a full Linux pinctrl integration;
see the pinmux section below for shared register access and its remaining
ownership gaps.

The tenth case fixes a separate saved-SDK disable incompatibility. In the
pinned libcsgpio binary, DisableInterrupt initializes the pin/enable bits
but preserves unspecified stack bits in the irq_type field. The ARM probe
seeds that exact uninitialized stack word with type 0xa55a, executes the
actual SDK function and captures the resulting 0x40044704 payload. Both
enable polarities and disable pairs are checked for all 64 pins (128
pairs), including their own-minor payloads and return codes. The SDK
CSEVT_Init/Term calls are fixtures; callback delivery is not established.
Generated captured words then pass through the real Linux VFS ioctl in
the GPIO suite. Disable now ignores the unused type field, while enable
still rejects invalid types. This tenth case failed before that fix with
the other nine cases passing; evidence is in runtime/gpio-sdk-disable-before/.


### Shared pinmux access and legacy registration

The retained pinmux helpers now use the same syscon regmap as native I2C,
SDIO and optional Ethernet. The DT pinmux syscon explicitly uses 16-bit
MMIO (reg-io-width = 2), matching the original volatile unsigned-short
accesses; its 32-bit clock syscon remains separate. Every mux read and
read/modify/write propagates regmap errors. Whole-halfword SDK assignments
preserve the adjacent halfword. This removes the separate raw mux mapping
and puts native and SDK register updates under the same regmap lock.

The old /dev/pinmux class node had no cdev_add at all, so its advertised
character interface could not open. Registration now creates an independent
cdev for published minor zero, retains the original 16-minor reservation,
checks every resource result and unwinds completed registrations in reverse
order. The open gate stays closed until initialization finishes. Cleanup
removes proc/device/class/cdev/range resources and keeps racing cdev
references alive independently. The borrowed syscon map is never unmapped
or freed by this frontend. This is a built-in initialization/rollback test,
not hot-unload with open files. The original character ABI exposes open and
close; no new ioctl control protocol is invented.

The proc parser accepts all nine original command names and hexadecimal
bit/value arguments. It rejects missing/extra tokens, unknown commands,
integer overflow, invalid shifts and unsupported mode/bit/value pairs before
register access. The actual procfs/VFS usercopy adapter is exercised for
writes, reads and bus-error propagation. Exported helper arguments are also
bounded, and FPC/RC/VIB helpers return ENODEV if initialization did not supply
their register bases. A later error in a multi-write operation is returned
immediately; earlier successful hardware writes can remain in effect.

The SDIO GPIO-selection helper had cleared bit 1 although MSHCI setup,
scan_status and set_status all identify bit 0 as SDIO enable. It now clears
bit 0 and preserves bit 1. UART0/UART2's URAT spelling, TTL versus TTLOUT and
DVIO release naming now consistently update the actual GPIO bookkeeping.
These two regressions were reproduced with the first eight new cases
passing and the two further cases failing; evidence is saved in
runtime/pinmux-gpio-before/.

`docker compose run --rm --no-deps test-pinmux` now runs seventeen Linux UML cases.
It compiles the complete retained driver and real Linux regmap, character,
class/device, procfs and VFS implementations. Seven initialization failure
stages each verify rollback and successful retry. Manifest-checked original
SDK C helpers run against a separate byte image for 1,372 final-register
snapshots: 1,344 match unchanged, 24 differ for the explicit SDIO-bit
correction and four differ for the VIB GPIO-bank correction described below. All 64 GPIO selections, UART/I2C/display/transport helpers,
16-bit fields and unrelated/adjacent register bits are covered. The original
GPIO diagnostic callback is a fixture in the SDK reference; the separate
bookkeeping case uses the actual production status helpers. RAM register,
GPIO/FPC and syscon-lookup/mapping fixtures do not prove electrical behavior
or actual DT probing. The first eight cases failed on the previous driver;
source/logs are in runtime/pinmux-before/.

The native SDIO initialization cases also run with separate 32-bit clock
and 16-bit pinmux regmaps, preserving their original error/retry assertions.
NAND partition and display tests are rerun for the changed DT/header inputs.
Reports and kernel/config/log/input hashes are in
runtime/reports/pinmux-kunit.json and runtime/pinmux-kunit/; native artifact
verification records pinmux_kernel_tests separately.

### DVIO ownership and VIB GPIO-bank correction

The SDK pin definitions, GPIO-enable routing helper and diagnostic scan all
identify DVIO as GPIO40..63. Its independent GPIO direction helper uses
Port B for pins >= 32, with DDR at 0x38. Nevertheless the original VIB helper
wrote mask 0xffffff00 to Port A DDR at 0x24, changing GPIO8..31, including
Wi-Fi reset GPIO10. The port now derives the input mask from the actual
GPIO40..63 descriptors and writes Port B through the native GPIO provider's
register lock. It performs one masked direction update per affected bank,
then uses real gpiolib direction reads to refresh its cached flags. The raw
GPIO base pointer has been removed from the pinmux frontend.

This is a source-derived hardware correction, not a verified electrical VIB
result. The four corrected SDK snapshots restore the original Port-A image
and run the manifest-checked original GPIO direction C helper for each of
GPIO40..63 to construct the independent Port-B reference. They are kept
separate from the 24 SDIO-bit corrections and 1,344 unchanged snapshots.

VIB and TTL select the same 24 DVIO pins. Both now reserve all of them
through real gpiolib descriptors before changing the mux, retain the
reservation across mode changes and release it only after selecting GPIO
mode. The proc bit-control path uses the same ownership gate. An existing
native/SDK GPIO owner blocks the operation before mux, direction or status
updates, and partial descriptor acquisition is rolled back. Native GPIO IRQ
resource requests and alternate-function reservations are serialized under
the provider's register lock: an IRQ owner blocks a new reservation and an
active reservation blocks new IRQ resources. Pending IRQ reservations are
recorded before calling gpiolib, so its direction/SRCU helpers run outside
the register spinlock.

Allocation or mux access failure releases a newly acquired reservation;
a failed change from an already active mode keeps its existing reservation.
If input-direction readback fails after mux/direction writes, the error is
returned and ownership remains until retry or explicit GPIO-mode selection.
The in-tree DVIO callers execute in process context; these reservation
helpers may sleep. This does not add supported live driver unbinding.

The video's SET_VIB_PINMUX ioctl now returns I2C/pinmux failures immediately
and skips its reset pulse in that case. Invalid arguments are rejected;
the saved zero-argument reset path remains supported. Seven additional
Linux cases failed before the correction and now pass. They cover Wi-Fi
GPIO10 preservation, every one of the 24 conflicting GPIO owners, native
IRQ resources, SDK GPIO requests, persistent VIB/TTL/proc ownership,
allocation/register/readback errors and retries, actual production ioctl
case control with clock/delay fixtures, and 256 iterations in each of two
competing kernel threads (the consumer alternates GPIO and IRQ requests).
Lockdep and DEBUG_ATOMIC_SLEEP are enabled in the test kernel. Source/logs
are in runtime/vib-before/.
The complete pinmux and native GPIO accessor/claim source runs with real
Linux gpiolib and regmap; native DT probing, chained electrical IRQs, video
firmware execution and physical Wi-Fi/VIB/HDMI coexistence remain unverified.

Static inspection of the saved libcsvid.so (SHA-256
3d29addf901068e38bce41f780efff785e47ca1e1c107ba8320e702e85a638b1)
confirms that CSVID_SetStreamType sends immediate argument 1 with VIB ioctl
0x40047a0c, matching the checked kernel ABI. It also reveals a separate SDK
bug: the ioctl result branches directly to mutex unlock and unconditional
return 0. Pinned instruction evidence and the function disassembly are in
runtime/vib-sdk-abi/.

`modern/runtime/prepare-video.py` now corrects the exact saved library in
the built GUI rootfs; the saved SDK stays byte-for-byte unchanged. A full
SHA-256 guard rejects any other input. Six original bytes change: the ELF
program-header location/count and the branch after the ioctl. An appended
RX segment contains a mapped program-header table and six ARM instructions
that preserve the success path or unlock and return -1 after a negative
ioctl result. Existing LOAD segments, non-executable stack, sections,
relocations, dynamic dependencies and exported symbols remain unchanged.
The extension has no writable executable mapping. This is an explicitly
recorded SDK binary correction, not recovered or rebuilt vendor source.

`docker compose run --rm --no-deps test-video-sdk` executes the original
and corrected CSVID_SetStreamType under ARM1176 QEMU user mode with the
saved glibc 2.11.1 loader and real libpthread mutex operations. All 576
cases pass: 288 per library, across eight channels, LOCAL/GLOBAL loading
and four load/unload cycles. The 192 corrected failure cases return -1
with errno preserved and the mutex released; 96 success/control cases
retain their original results. The probe verifies that the mutex is held
during ioctl, immediate argument 1 reaches command 0x40047a0c, and an
unrelated stream type does not issue VIB ioctl. Six altered SDK inputs
and an attempt to overwrite the saved library are rejected. Raw captures,
binary hashes and provenance are in runtime/video-sdk/ and
runtime/reports/video-sdk.json; native-image verification checks that the
embedded library equals the tested correction.

The ioctl, flag-check helper and host/MMIO bytes are explicit fixtures;
the real video firmware and devices are not executed. The original SDK
writes host-interface stream/flag state before attempting ioctl. This
correction exposes failure but does not roll back those writes or claim
that a caller recovers from them. It is not a main-application startup test.

### Native bus pinctrl and legacy ownership

The native provider in arch/arm/mach-celestial/pinctrl-cnc1800l.c now
registers GPIO0..39 with Linux pinctrl/pinmux. I2C0 (16/17), I2C1 (0/1),
UART0 (18/19), SPI (22..26), SMI (27..31) and SDIO (32..39) use the SDK's
register masks and pin groups. Default DT states select the UART0 console,
I2C0, SPI flash and SDIO/Wi-Fi groups; disabled I2C1 stays disabled.
SMI has a selectable function without adding a new board device. The
auxiliary UART group (GPIO3/6) retains its SDK helper interface and gets
GPIO/IRQ exclusion; its UART/IRDA variants are not new native functions.
Registration runs at arch_initcall, before the legacy device initcall.

The GPIO driver's request/free methods now acquire/release pinctrl GPIO
ownership. IRQ-only resource users acquire the same reservation, and a
GPIO plus IRQ user holds it until both references are released. The
register spinlock never surrounds pinctrl or core GPIO calls. Descriptor
claims for DVIO40..63 continue through their existing separate arbiter;
those lines are outside this provider's GPIO range.

All legacy non-DVIO mux writes go through cnc1800l_pinmux_update. A native
bus reservation rejects changes to its selected group bits, while an
idempotent SDK enable remains compatible. GPIO/IRQ reservations reject
enabling a conflicting bus function. Legacy enables retain a group claim
until explicit GPIO-mode selection, preventing new GPIO/IRQ or native
clients from silently stealing it. Failed register operations do not
publish a new legacy claim. Direct native I2C/SDIO initialization writes
remain inside their already selected DT pinctrl ownership.

`docker compose run --rm --no-deps test-pinctrl` executes eleven cases with
the complete production provider/probe, actual GPIO accessor/resource
callbacks and legacy GPIO/I2C/UART/SPI/SMI helper bodies. Linux pinctrl
mapping/state transitions, gpiolib, descriptor and IRQ resources, regmap,
devices/devres and locks are real; register storage and syscon lookup are
fixtures. All 24 native-function snapshots match manifest-checked original
SDK C execution, including adjacent halfword preservation. Tests cover
every group member's GPIO/IRQ conflict, both GPIO/IRQ release orders,
legacy enable/disable, failed requests/register access and retry, actual
DT function parsing, provider lookup errors, and two competing kernel
threads with 256 iterations each; the GPIO thread alternates descriptor
and IRQ-only requests. Lockdep and DEBUG_ATOMIC_SLEEP remain enabled.

The initial strict-only provider passed six cases but failed the two
GPIO-first/IRQ-first cases on the captured 7.3 core. The provider now
checks all group members independently under its own mutex, including
the interval before the core publishes a completed mux_setting. All eight
original ownership cases pass; three additional transaction cases are described below. The saved initial console is in runtime/pinctrl-initial-strict/
on the 7.3 worktree; it has no complete pre-fix source archive and is not
an original-BSP comparison. Current logs/provenance are in runtime/pinctrl-kunit/ and
runtime/reports/pinctrl-kunit.json. The older standalone pinmux suite
still uses its regmap fixture for this new bus gate; it proves legacy/VIB
behavior, while this separate suite proves bus ownership.

The compiled DT references and GPIO range are checked in each ARM image.
This does not execute native DT bus probing or a board boot. Display/TS,
FPC and Ethernet-specific mux functions retain their separate legacy
paths. Legacy multi-register DAC selection now uses the batch transaction
below; single-register UART/I2C/VGA/display selections merge their bit updates.
Physical pin functions, Wi-Fi/HDMI coexistence and main-application startup
remain unverified.


### Checked mux transactions and display/XPORT failure barriers

DAC/RGB selection previously changed DISP before discovering a GPIO or
native I2C1 conflict in the following I2C write. cnc1800l_pinmux_apply now
holds the provider mutex across a batch (up to eight entries), merges repeated
registers and preflights every affected group before any write. All updates
and readbacks are masked, preserving neighboring halfwords and unrelated
native I2C0 bits. Readback comparisons use only SDK-defined functional fields;
whole-halfword assignments do not require reserved/read-only bits to change.
A fixture with read-only DISP reserved bits verifies this distinction.
A bus/readback failure attempts reverse masked rollback,
including the write that reported failure. Legacy group state is published
only after the entire batch has been read back successfully. This is a
serialized software transaction, not simultaneous electrical switching.

If rollback itself fails or cannot be confirmed, affected GPIO groups remain
uncertain: new GPIO, IRQ-only and native mux requests fail until a confirmed
GPIO-mode write or complete group reconfiguration clears that uncertainty.
This does not prove recovery of a physical transmitter or display register
bank. The DAC helper uses one batch for DISP and I2C1/VGA pins; UART, I2C1,
IRDA and related proc selections combine their same-register bit changes.
The previously checked final register values, including the 28 documented
corrections, remain unchanged in all 1,372 comparisons.

Three new provider cases verify no DISP write on GPIO/native-I2C1 conflict,
coalescing without transient writes, 12 read/write/refused-write/after-effect
fault points with successful rollback/retry, and a failed rollback that
retains exclusion until an explicit confirmed GPIO retry. All eleven provider
cases pass with real Linux pinctrl/gpiolib/regmap and Lockdep; register storage
and bus errors remain fixtures.

CSTVE_IOC_SET_MODE now checks DAC pinmux before its first display update,
clock work, cached-format/TV-state changes or video publication. Component
channel selection also returns pinmux errors before writing TVE registers.
Two new real-VFS ioctl cases exercise both outputs, first/repeated selection,
TV/RGB modes and EBUSY/EIO/ENODEV/EPROBE_DEFER, and confirm a later retry can
succeed. The pinmux callback here is an explicit failure fixture; the separate
provider cases execute the real DAC helper and ownership/rollback backend.
The existing original-glibc ARM SDK comparison already verifies that
CSTVOUT_SetMode returns failure and skips HDMISetVideo when its mode ioctl
fails; repeated cached-mode requests retain the SDK's existing fast path.

XPORT_CHL_IOC_TUNER_MODE now validates 0/1 and returns pinmux errors before
changing its configuration register. The control wrapper leaves its input
generation unchanged and does not announce a successful reconfiguration.
A new case checks both channels, serial/parallel arguments, invalid arguments,
unchanged registers/generations on EIO and a successful retry; actual pinmux
and DMA/device behavior are fixtures in this input-control suite.

The two new display cases and one XPORT case failed on the previous production
bodies while all earlier 17 display/122 media cases passed. Those source copies,
raw logs and results are in runtime/mode-pinmux-before/. Current display and
media suites now pass 25 and 123 cases respectively. Firmware handshake timeout
behavior remains as documented above; these changes do not establish a board
boot, live firmware response, HDMI output or G-cluster startup.


### Shared clock/power control and SDK reset corrections

The retained media clock helpers now use the same 32-bit syscon regmap as
native USB, SDIO and security users. Each masked update runs under that map's
register lock, so an unrelated native update cannot be lost between a legacy
read and write. Explicit SDK writes, including repeated writes of unchanged
values, remain explicit writes. Display PLL/divider programming sequences share a
separate mutex; audio PLL programming has an IRQ-saving spinlock, and simple
gate/reset helpers keep the map's atomic-context access.
This is per-register serialization, not a common-clock-framework rate or
ownership implementation. The SDK SDIO initialization's complete 0xffffffff
clock-enable write remains unchanged. Legacy userspace HDMI mappings are
outside these kernel locks.

Three original reset errors are corrected: display0 now uses SOFT_RESET bit12
instead of always resetting display1/bit13; DDR and audio release use
SOFT_RESET bits0 and3 rather than writing USB_ULPI_BYPASS. All other helper
register values, masks, ordering and delays are compared with manifest-checked
original SDK C. The exported USB bypass-disable helper retains the SDK's
OR-one behavior, including its preservation of bit1. The native USB removal
path now uses the same OR-one operation, covered by its separate USB cases.

The shared backend initializes at postcore init, before legacy device init,
and remains mapped independently of /dev/cs_pwr and /proc/powerctl. Diagnostic
registration errors unwind the frontend and permit retry. Partially published
or stopped interfaces reject use; already open files cannot access the stopped
frontend. Proc commands have bounded token/count parsing and checked numeric
arguments. The retained 17 power ioctls and 34 numeric proc commands use checked
implementations; invalid IDs, table indexes and extra arguments fail before
register access. A failed register operation stops that sequence and reports
an error through checked interfaces. There is no register-sequence rollback.
Historical exported void helpers preserve their ABI and cannot return errors;
the audio callers use the checked API below. Other callers still need
hardware/runtime validation.

`docker compose run --rm --no-deps test-clock` executes seventeen cases in Linux UML
with actual regmap, locks, misc devices, procfs and VFS. Register storage,
syscon lookup and explicit failures are fixtures. The 60 original C helpers
provide 11,004 register/write/delay snapshots: 9,695 have unchanged register
and trace images; 1,309 require only the three documented reset corrections.
Those totals include 5,488 unsupported display/source configurations, which
perform no register writes and now return EINVAL instead of the SDK's -1.
All ioctl combinations and every retained numeric proc command also execute
through real VFS paths against the corresponding SDK helper. Tests exercise
registration rollback/retry, held files after stop, malformed controls,
missing backends and read/write failures during audio programming.

A forced competing native-regmap update reproduces a stale legacy read/write
losing bit31 on the previous source; the shared backend preserves both that
bit and the requested legacy bit26. The other two regression cases reproduce
the old display0 and DDR/audio reset errors. All three fail on the saved
previous 7.3 production body; its source, kernel, raw logs and results are in
runtime/clock-before/ on the 7.3 worktree. Current source/config/log hashes and results are in
runtime/reports/clock-kunit.json and runtime/clock-kunit/. Lockdep and
DEBUG_ATOMIC_SLEEP are enabled. These are software tests; they do not execute
native DT boot, measure PLL lock/frequency, establish electrical reset/USB/SDIO
behavior, or confirm HDMI output and G-cluster startup.


### Audio PLL programming from IRQ and ioctl callers

The first shared-clock revision incorrectly put the historical audio helper
under the sleeping display-program mutex. The complete audio sample-rate IRQ
handler calls this helper in hard IRQ, and its sample-rate ioctl used an
IRQ-disabled spinlock. This was missed by the earlier clock-only and media
lifetime fixtures. Three new caller cases fail on that revision, including
actual Linux atomic-context warnings; source bodies, generated test inputs,
kernel, configuration, raw logs and results are in runtime/audio-clock-before/
on the 7.3 worktree. The earlier 244-case result did not cover these callers.

The audio PLL's entire read/compare/write/50-us-delay/gate sequence now has a
separate IRQ-saving spinlock. The display PLL/divider mutex remains separate.
The historical void helper keeps atomic-context compatibility; a new checked
cnc1800l_audio_setclock API is used by the audio ioctl and complete IRQ handler.
The ioctl rejects invalid full-width arguments before converting the SDK mode
index and returns programming errors. An IRQ publishes its requested mode and
successful-rate-change event only after clock programming succeeds; failure
still acknowledges the interrupt and leaves the previous published mode.

If a parameter write or the final gate access fails, an internal pending-gate
state prevents a later matching-PLL fast path from falsely implying that the
gate was enabled. A retry finishes that step and clears the pending state only
on success. A separate 13-pass/one-fail run reproduced disabled-gate retries
through both ioctl and IRQ after the final gate read/write failed; its inputs
and logs are in runtime/audio-gate-before/ on the 7.3 worktree. Normal successful
SDK register/write/delay traces remain unchanged; error recovery deliberately
adds the previously skipped enable operation. There is no general rollback of
partially programmed PLL words or proof of physical PLL lock.

At the audio-IRQ checkpoint the clock suite ran fourteen cases. The four added caller/concurrency
cases execute the complete production IRQ body and exact SET_SAMPLE_RATE ioctl
case with the real production clock helper/regmap and Linux locks. The ioctl
case is dispatched through a fixture misc device; audio firmware open/close
and lifetime operations remain covered separately by the 123-case media suite.
IRQ entry/exit use real Linux hard-IRQ accounting with local interrupts
disabled; mailbox/register storage and IRQ delivery remain fixtures. No physical
interrupt controller or audio MCU executes in these tests.

All 13 firmware rates and the SDK's unknown-rate fallback are compared with
manifest-checked original IRQ/clock C bodies, both after programming and on the
matching-PLL fast path: 28 vectors pass with the original mailbox acknowledgement
and successful notification values. Sixteen ioctl/IRQ read/write failure points
check error/no-false-event behavior and successful retry from the actual partial
register state, including an initially disabled gate. Two kernel threads perform
256 complete PLL sequences through checked, historical and diagnostic entry
points without interleaving a sequence. Lockdep and DEBUG_ATOMIC_SLEEP report
no atomic-context or locking warnings in the corrected run. Physical audio
output, clock frequencies, firmware-driven events and application startup remain
unverified. Checked display mode and output-enable callers are described
below; legacy diagnostic commands and historical void exports retain their
separate error-reporting limitations.

The subsequently checked audio registration/teardown path is described below;
its physical firmware/MCU/DMA behavior remains unverified.


### Faultable audio ioctl copies and notification acknowledgement

All fifteen 32-bit audio getters now propagate usercopy errors outside the
IRQ spinlock. DAC input is copied and checked before power or register access;
the SDK's right/left/other-means-both interpretation and successful register
read/write/power sequence remain unchanged. Sample-rate validation and checked
clock programming remain as in the preceding section. Existing ioctl numbers,
four-byte words, physical carveout values and successful return values remain
unchanged. Unknown commands retain the SDK's EINVAL result.

Poll now registers its Linux wait entry before checking pending interrupt
types under the IRQ lock. It observes readiness without consuming it; the
shipped SDK's notification reader calls GET_IRQ_TYPE after select. This is
confirmed by guarded ARM instruction/literal checks in the saved libcsaud.so
(select call at 0x7af4, ioctl call at 0x7b20, command 0x4004610e at 0x7f68).
These are static binary checks, not execution of the SDK worker or an
application-startup result. GUI verification checks that the embedded audio
library has the same captured hash.

GET_IRQ_TYPE consumes its snapshot under the IRQ lock, then copies to userspace
with interrupts enabled. A later event, including another event of the same
type, stays pending during that copy. On EFAULT, the snapshot is merged back
with any newer events and waiters are woken again. The historical two pending
flags mirror this acknowledgement. Event types remain shared/coalesced as in
the SDK; this does not introduce per-file event queues or change the existing
POLLIN/POLLWRNORM readiness bits.

`docker compose run --rm --no-deps test-audio` runs seven cases with complete
production ioctl, poll and IRQ bodies, real Linux misc/VFS/usercopy, poll wait
registration/callbacks, scheduler and hard-IRQ accounting. MMIO, clock/power
operations and delivery of the sample-rate/silence mailbox words are fixtures.
The actual kernel poll scheduling helper body is compiled from the captured
fs/select.c; wait_task_inactive confirms the test reader is blocked before
its injected IRQ. Firmware first-open/last-close behavior remains in the
separate 123-case media suite, and real PLL programming in the fourteen-case
clock suite.

All 144 successful ioctl/data/DAC vectors match manifest-checked original C,
unchanged header/layout definitions and the pinned board configuration. Fifteen
getters and both DAC commands check 32 bad-output/input cases, and sixteen
cold mappings exercise usercopy without atomic-context warnings. Deterministic
IRQ injection tests the interval immediately before wait registration and
before the unlocked IRQ-type copy; the latter skips recursive injection into
the old locked baseline and records that limitation. Repeated polls, same-type
and different-type arrivals, EFAULT restoration/wakeup and a blocked real Linux
poll reader pass.

On the previous production body, the original successful-ioctl comparison and
blocked-reader wake pass, while the five fault/cold-page/poll/acknowledgement
cases fail with Linux atomic-usercopy warnings. That source, generated test
inputs, kernel/configuration, raw logs and 2-pass/5-fail result are in
runtime/audio-control-before/ on the 7.3 worktree. Current provenance/results
are in runtime/reports/audio-control-kunit.json and runtime/audio-control-kunit/.
No native resource registration, physical interrupt, MCU/codec execution,
audio output or G-cluster startup is established by these tests.


### Checked audio initialization, admission and teardown

Audio registration now checks both memory claims/mappings, the firmware helper
platform device, the retained SDK class, IRQ mapping/request, misc registration
and proc creation. Original register/carveout addresses and the published
/dev/cnc_audio and /proc/audio_io names are unchanged. Error pointers and
partial mappings are cleared, errors retain their cause, and each owned resource
is released once. The old unregister_chrdev call for an unregistered major is
removed; the actual misc device, helper device, IRQ and class are released.

Mappings exist before an IRQ action is requested. Pending notification state
is initialized before request_irq, so an immediate registered IRQ can execute
safely and its event is retained. Misc/proc publication remains closed until
all resources exist. Opens and control/proc operations check readiness under
the firmware/file lifecycle mutex; no firmware request or MMIO occurs through
an unavailable frontend. Poll registers its waiter and reports ERR/HUP after
admission closes.

A separate registration mutex serializes initialization and shutdown without
holding the lifecycle mutex across misc/proc publication or removal. Shutdown
first closes admission and wakes waiters, lets active ioctl/proc callbacks
finish, removes publication, performs the SDK stop/reset/host acknowledgement,
frees/synchronizes the IRQ while mappings exist, then drops firmware and the
class/helper/mappings/claims. No userspace callback can enter an unmapped backend.
Closing a stopped file drains its VFS reference count without MMIO. Re-entry is
rejected while any such file remains; after its last close the cleaned backend
can be initialized again. The driver is built in: these re-entry/internal-exit
tests do not expose a userspace unload or automatic post-boot retry interface.

The diagnostic parser now accepts only bounded rl commands with aligned absolute
register addresses or relative offsets inside the SDK register window. Empty,
extra-token, negative, unaligned, out-of-window and embedded-NUL inputs fail
before MMIO. The original commented-out print command reports EOPNOTSUPP instead
of no-op success. Proc removal uses the existing real Linux rundown adapter.

The audio suite now includes eight resource cases alongside the seven control
cases. Its complete production driver body uses real Linux ownership in a
private resource tree, real platform/class/misc/proc/VFS objects, and real IRQ
request/dispatch/free on a fixture domain. Register mapping/storage, clock/power
operations, header-valid firmware payloads and immediate MCU mailbox replies
remain fixtures. The separate media suite still tests the saved SDK firmware
through the real loader, and the clock suite tests actual PLL helper bodies.

Ten failed stages check exact errors, complete software cleanup and successful
re-entry. Other cases cover opens/proc writes during publication, an immediate
IRQ, duplicate/independent open files after shutdown, stopped/protected proc
handles, and pre-init control rejection. Two teardown cases use scheduler
state to confirm shutdown is blocked by an active usercopy or proc read before
releasing it; real proc rundown and IRQ synchronization then finish. All eight
cases fail on the previous production body; source, generated inputs, kernel,
configuration and raw results are in runtime/audio-resource-before/ on the 7.3
worktree. Baseline hooks prevent bad old unmaps/unclaimed releases and a firmware
request through a missing helper from crashing the fixture; illegal attempts
and leaks are recorded before harness cleanup.

These checks establish software resource/admission ordering, not native DT boot,
physical IRQ behavior or MCU/DMA quiescence. The retained bounded SDK stop/reset
sequence still needs real firmware/hardware validation; these results do not
establish audio playback, HDMI output or G-cluster startup.


### Checked display and HDMI clock publication

TVE SET_MODE previously ignored the integer display-clock error and used the
historical void HDMI helper. It cached the requested mode before either clock
operation, then continued with TVE/DF/firmware publication after a failure.
The new pure cnc1800l_display_clock_check rejects absent SDK PLL coefficients
before pinmux or firmware writes. cnc1800l_display_setclock performs the retained
display plus optional 1x TMDS sequence under one program mutex, returns the first
register error, and leaves historical exported helper ABIs intact. It is a
sleepable API; the separate IRQ-safe audio PLL lock remains unchanged.

SET_MODE uses that checked sequence, keeps the requested mode local until the
primary display/video writes finish, and stops before later format/position
publication on a clock failure. Such a failure makes GET_MODE return EIO until
a full successful retry. The boot-mode fast path is invalidated to -1 as well;
it must not let a subsequent SDK open skip programming after partial writes.
The old logical mode, first-call flag and TV/RGB selection are not published as
a successful new request. Preflight and pinmux rejection still leave them intact.

The secondary HD2SD clock is also checked before capture is enabled or its mode
is committed. A secondary failure returns an error while retaining a completed
primary mode and marking the secondary uncertain. The DSM232 buffer layout still
rejects HD2SD enable with EOPNOTSUPP. To exercise those otherwise dormant branches,
tests compile the same production body with a synthetic nonempty region; its SD
selection is compared with the manifest-checked original C switch. This is not
evidence for allocating or enabling an HD2SD buffer on the actual board.

At the mode-clock checkpoint the display suite had 23 Linux cases. Four cases fail on that previous
body; exact sources, generated inputs, UML kernel, configuration and results are
saved in runtime/display-clock-before/ on the 7.3 worktree. New checks include
58 pure-preflight rejections, 32 display/HDMI stage failure/retry combinations,
uncertain-mode and boot-fast-path getters, and 29 synthetic-buffer HD2SD enables.
The existing 632 original ARM snapshots retain the same explicit corrections
and all other successful SDK traces.

At the mode-clock checkpoint the clock suite had 17 Linux cases. In addition to the original 11,004 SDK
snapshots, the checked combined API matches 3,232 original-C combinations of
output, mode, TMDS enable and register seed; unsupported coefficients remain
rejected without register access. 180 read/write faults cover the SD, HD and full-HD
branches, with complete retries from actual partial fixture register state.
Two real Linux threads complete 256 display/TMDS sequences. The first is held
near the display/TMDS boundary, outside the regmap spinlock; scheduler state
confirms its competitor is blocked before the first sequence is released.

Clock errors do not roll back physical registers or the firmware handshake.
The request remains pending and retry retains the SDK's bounded stale-request
handling. Register storage, clock results in the display suite, and firmware
replies are fixtures. These checks do not prove physical PLL lock/frequencies,
firmware quiescence or recovery, HDMI pixels, NAND/Wi-Fi operation or G-cluster
startup. The legacy diagnostic proc mode commands and historical void helpers
still have their separate error-reporting limitations.


### Checked TVE output enable, disable and first-mode DAC setup

The actual TVE ENABLE/DISABLE cases used historical void clock helpers, so a
failed TMDS gate or HDMI reset still returned ioctl success. A narrow negative
control runs those exact previous cases with the previous production clock
core and real Linux regmap/misc/VFS: failing the first register read on DISABLE
still returns zero. Its one expected failed test, source snapshots, generated
inputs, kernel/config and log are captured in runtime/tve-power-before/ and
runtime/reports/tve-power-before.json on the 7.3 worktree. This result is not
counted among passing driver cases and is not a whole previous-driver test.

cnc1800l_tve_enable now returns the first DAC/TMDS/reset access error and holds
the display program mutex across the entire retained sequence: optional DAC1
wake, TMDS enable, 10-ms wait, reset assertion, 30-ms wait and reset release for
output 0. Disable retains the DAC sleep/gate-off sequence without an extra
reset. Output 1 retains its optional HD2SD-board DAC0 operation. The board's
existing mini/analog and single/dual-output choices are preserved. The exact
normal ioctl cases return this result to userspace. The first-mode conditional
DAC wakeups also use a checked cnc1800l_dac_power before DF/video publication.
These operations do not roll back partial hardware writes; retry repeats the
same sequence. Historical void exports and diagnostic proc commands retain
their existing ABI and limitations.

Four added clock cases bring that suite to 21. Twenty-eight direct/caller
register-and-delay vectors match the manifest-checked original SDK clock/DF
bodies across the four board selections. All 32 direct register-failure points
and 48 actual-caller failure points return errors, stop later operations and
allow retry from the actual partial register fixture state. A forced overlap
holds TVE0 enable between gate and reset while a display1 PLL/TMDS caller
reaches the real shared mutex; the competitor cannot access the regmap until
the first transaction completes. Clocks, misc/VFS, mutexes and kernel threads
are real Linux; register storage and delay observation are explicit fixtures.

Two added display cases bring that suite to 25: sixteen helper-error vectors
reach the actual character-device VFS ioctls without changing the published
mode or unrelated DF/video state, followed by successful retries. The exact
first-mode DAC prefix is separately compiled for four board selections and
stops at the first failure. This small prefix test does not execute a complete
alternate-board mode transaction. The existing 632 original ARM mode snapshots,
clock/firmware checks and other Linux cases remain passing. The current total
is 412 Linux cases across 21 groups, separate from Wi-Fi software/virtual-radio
checks. Native DT boot, physical DAC/TMDS/reset/PLL timing, HDMI pixels, NAND and
Wi-Fi operation and G-cluster startup still need hardware verification.

```sh
docker compose run --rm --no-deps test-clock
docker compose run --rm --no-deps test-display
docker compose run --rm --no-deps test-video
```

### Video notification, usercopy and channel controls

The video driver previously copied GET_NOTIFY_TYPE to userspace while holding
an IRQ-disabled spinlock, ignored copy errors in all thirteen getters, and
checked poll readiness before registering its waiter. DECODE_FINISH never set
its advertised pending flag or woke a reader. GET/SET notification operations
now serialize through a sleeping user mutex; the IRQ spinlock covers only
snapshot/state changes. Usercopy occurs after releasing that spinlock. EFAULT
restores consumed events and their previous enable state, preserves intervening
IRQs, and wakes registered waiters. A concurrent SET cannot be undone by that
rollback. A successful copy retains the SDK's distinct per-type enable/clear
semantics, including one-shot timecode and the shared sync state.

Poll registers before inspecting pending flags under the IRQ lock, and remains
ready until successful GET_NOTIFY_TYPE acknowledgement. An enabled decode-finish
IRQ now publishes the existing SDK DECODE_FINISHED type and wakes readers.
The channel-indexed sync event checks the host pointer and channel 0..7 before
reading the mapped interface with readl. Debug channel reads are bounded too.
Channel-independent events, including CODA reset, retain their handling even
when the tag has no channel record. Host IRQ acknowledgement uses writel;
the SDK mailbox XOR acknowledgement sequence is otherwise retained.

`docker compose run --rm --no-deps test-video` executes ten Linux UML cases.
They run the complete production ioctl, poll and IRQ bodies, real major-300
character/VFS operations, checked and faulting usercopy, actual poll queues and
scheduler, and Linux hard-IRQ entry/exit accounting. Clocks/reset/pinmux, register
and host-interface backing, firmware reload delegates and IRQ delivery remain
fixtures; firmware first/last-file/reload execution is covered separately by the
123-case media suite. Native device publication/initialization is outside these ten control cases;
the twelve additional resource/lifetime cases below exercise its complete
production body with explicit hardware fixtures.

The manifest-checked original SDK driver C matches 8,320 scalar/notification
ioctl vectors, including every pending-type combination and SDK enable-state
changes. All 672 valid-channel IRQ comparisons match except 32 explicit enabled
decode-finish corrections. Twenty-six invalid/read-only pointer cases retain
state with EFAULT, and thirteen cold user mappings are copied outside IRQ locks.
Other cases inject IRQs during waiter registration and usercopy, check repeated
poll and requeued events, and verify a truly blocked Linux poll waiter wakes on
decode completion. A faulted getter is held during copying while scheduler
state confirms a concurrent setter waits; after release the setter's explicit
change remains in force. Channels 8..15 and a missing host pointer do not read
channel storage, while their independent CODA reset events still execute.

All ten cases fail on the previous body. Its exact source, generated inputs,
harness, UML kernel, configuration and raw results are saved in
runtime/video-control-before/ on the 7.3 worktree. Baseline hooks record and
reject the old IRQ-disabled copy before a real page fault, and padded host
backing keeps old out-of-array loads from crashing the fixture. These are
protective test hooks, not production behavior. Lockdep and DEBUG_ATOMIC_SLEEP
are enabled in the corrected tests.

These ten control cases alone do not establish decoder firmware execution,
actual IRQ/mailbox semantics, pixels, cross-driver host-interface lifetime, native video DT boot, physical reset/DMA shutdown,
NAND/Wi-Fi operation or G-cluster startup. Hardware boot
and actual application startup remain unverified.


### Blitter command engine, DMA ownership and SDK mappings

The original driver published its misc device before initializing the backend,
held a spinlock over faultable usercopy and page allocations, trusted the user
supplied kernel pointer/size when freeing memory, and freed every open's buffers
when any file closed. The port now publishes a ready backend only after hardware
initialization, misc/proc registration and a 32-bit DMA-mask/mmap check succeed.
Eight injected failure stages unwind and permit retry. Backend/file/buffer/VMA
references retain the helper platform DMA device while anything still uses it.
This is a built-in driver using the SoC's lifetime-long static GFX MMIO mapping.

Each VFS file owns its DMA allocations; dup shares that file, and another open
cannot free or mmap its buffers. The twenty-byte ARM descriptor is unchanged,
but its opaque kernel-address word is zero. FREE selects the caller's saved DMA
address and ignores forged kernel-pointer/size words. Failed response copying
retains the allocation for retry or close. Allocations use dma_alloc_coherent;
power-of-two page rounding matches the original SDK. Invalid/overflowing sizes,
allocation failures and usercopy errors never publish an allocation.

The mmap method checks ownership, offset and the complete requested range, then
uses dma_mmap_coherent. It preserves Linux's initial dummy VMA operations and
rejects a DMA backend that installs its own private callbacks rather than
replacing those callbacks. VMA open/close references keep DMA memory alive after
explicit FREE, VMA splitting or closing the userspace descriptor. Actual process
fork is not exercised; split callbacks and shared file references are tested.
Usercopy occurs outside the controller mutex so a faulting FREE response cannot
block mmap while it holds mmap_lock. A real concurrent Linux mmap passes while
that response is held by a fixture completion.

Final release queues delayed work instead of freeing DMA inside a VMA callback.
Storage is retained while either the original idle indication or full FIFO-empty
count is absent, including reported hardware errors. A later healthy observation
allows retirement. This software rule does not establish physical engine
quiescence or cache coherency. Drawing ioctls retain the SDK's trusted raw physical
address contract; this change does not provide isolation for untrusted rendering
commands or validate every externally supplied physical bitmap address.

FIFO insertion and queue-empty waits are bounded at 100 ms; engine/scaler idle
waits are bounded at one second. A sticky hardware error suppresses subsequent
commands, reaches ioctl, and forces full checked initialization before a retry.
The scaler no longer overwrites a failed idle wait with success or reloads
coefficients after failure. A DMA write barrier precedes the startup command.
Unsafe diagnostic page allocation/free and raw register writes return
EOPNOTSUPP; bounded aligned relative register reads remain available.

`test-blit` boots the actual target-version Linux under UML. Eighteen cases run
the complete production frontend, DMA helpers and original rendering/command
bodies with real misc VFS, checked/faulting usercopy, coherent allocations,
mappings, split VMA references and delayed work on a private test queue. Only GFX
register replies and explicit resource-failure stages are fixtures. All 384
manifest-checked original ARM1176 C vectors match command words, state and UAPI
layout, including 312 successful draws and 72 rejected inputs. Another 81 FIFO
prefix failures/retries emit no commands after failure. Additional cases cover
idle/scaler timeouts, hardware errors, owner/size/range checks, response-copy
failures, quarantine, stopped files and backend lifetime. Lockdep and
DEBUG_ATOMIC_SLEEP are enabled. Reports are in runtime/reports/blit-kunit.json;
original ARM executable/fixtures are in runtime/blit-reference/.

The saved libcsblit.so maps allocated DMA through a global /dev/mem descriptor.
`prepare-blit.py` checks its exact SHA-256, ARM ELF layout and allocation/free
instructions, then changes one instruction in CSBLIT_Malloc_DMA_Buffer to select
the owning /dev/cs_blit descriptor. Exactly two bytes change; framebuffer mappings,
exports, dependencies and all other instructions are retained. Original SDK files
are preserved. `test-blit-sdk` runs 288 actual original/patched ARM cases under the
original glibc loader, including four LOCAL/GLOBAL load/unload cycles per library,
page boundaries, zero size, opaque descriptor words and allocation/mmap failures.
Eighty fd-routing vectors change as intended; 64 control/error vectors are
unchanged. Seven unreviewed input/overwrite attempts are rejected. Both GUI
profiles embed the exact tested patch and record its provenance; Rescue records
the comparison without embedding it. This is not physical DMA, rendered pixels,
HDMI, NAND/Wi-Fi or G-cluster startup evidence.

The three current application audits stop before loading libcsblit.so. The
288-case SDK execution comparison is separate evidence, not an observed drawing
call from the GUI or game client. The SDK mmap-failure branch retains its original
twenty-byte heap-descriptor leak; only the test fixture reclaims its own leaked
descriptor after observing that branch.


### Video backend publication and display transaction lifetime

Video now admits opens only after its three owned mappings, platform device,
IRQ, character device, class/node and diagnostic proc entry all succeed. Each
of thirteen registration failure stages unwinds only owned resources and permits
retry. Proc creation failure is an initialization error. Registration and
operation locks are separate; repeated init and reuse while stopped VFS files
remain open return EBUSY. First/last-file firmware ownership and the SDK's
userspace-controlled initial MCU start remain unchanged.

All video ioctls serialize against teardown; reload uses the same lifecycle
mutex through its existing entry point. The outer ioctl wait remains
interruptible. Scalar and notification usercopy can fault while shutdown waits,
and IRQ notifications retain their separate spinlock. Poll registers its waiter
before inspecting state and reports POLLERR/HUP on a stopped backend. Shutdown
closes admission, drains operations, stops/releases any owned firmware while
maps remain live, wakes waiters and withdraws device publication. It performs
proc rundown without the operation mutex, frees/synchronizes the IRQ before
unmapping and withdraws the host pointer before removing its mapping. Later
file releases only drain their references; they do not access stopped registers.

The diagnostic proc parser accepts only bounded `rl <hex-word-offset>` commands
inside the video register aperture, retaining the SDK word-offset convention.
Empty, embedded-NUL, oversized, malformed and out-of-range commands are rejected.
Stopped proc files and character controls cannot read removed mappings.

A new kernel-only video transaction API holds that lifecycle mutex for the
complete display SET_MODE operation. The feeder wrapper retains admission over
clock programming, firmware handshakes and host-coordinate writes, including
all delegate error returns. This replaces reliance on a transient non-NULL
host-pointer check. It also excludes first-open host initialization, firmware
reload and last-file stop while a display transaction is active. Lock order is
feeder control, video lifecycle, then shared clocks. IRQ callbacks never acquire
the lifecycle mutex. Exported legacy video-register helpers require this
transaction; all active CNC1800L feeder callers use it.

`test-video` now runs the ten existing control/IRQ cases plus twelve resource
cases. The latter compile the complete production video body and real feeder
admission wrapper, with real Linux resources in a private tree at SDK addresses,
platform/class/character/proc VFS operations and IRQ allocation/free/dispatch.
They exercise thirteen failures/retries, early publication, an immediate IRQ,
held/duplicated files, stopped operations, bounded proc parsing and actual
blocked usercopy/proc/feeder shutdown threads. Separate thread cases confirm
first-open initialization and firmware reload wait for an active mode change.
Video register/host storage, size/alignment-valid firmware payload/replies, clock/pinmux
operations and the feeder's mode-programming delegate are fixtures. Complete
mode programming remains separately covered by the 25-case display suite and
its 632 original ARM snapshots; actual saved firmware/load behavior is covered
by the 123-case media suite. All reports are current on both kernel versions.

A narrow negative control executes the verbatim previous init/exit bodies with
only the registration-rollback case selected. At stage thirteen the old init
incorrectly returned success after failed proc creation. Its exact bodies,
protected harness/generated inputs, UML binary/config/log and failed result are
saved in runtime/video-resource-before/ on the 7.3 worktree. This is not a
whole-previous-driver or feeder-lifetime comparison.

These are software lifecycle and compatibility results. Native DT boot,
physical MCU/reset/DMA quiescence, live firmware/IRQ/mode switching, HDMI pixels,
NAND/Wi-Fi operation and G-cluster startup still require hardware validation.
