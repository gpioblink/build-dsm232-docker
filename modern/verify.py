#!/usr/bin/env python3
"""Record compile evidence without claiming the DSM232 has booted."""
import hashlib
import json
from pathlib import Path
import stat
import struct
import subprocess
import zlib
import os
import lzma
import runpy

root = Path('/work')
output = Path(os.environ.get('BUILD_OUTPUT', '/work/build-modern'))
(output / 'verification.json').unlink(missing_ok=True)
profile = (output / 'rootfs-profile').read_text().strip()
versions = json.loads((root / 'modern/versions.json').read_text())
source_tree = root / 'kernel' / ('linux-' + versions['kernel'])
ath6kl_upload_patch = runpy.run_path(str(root / 'modern/patches/ath6kl-upload.py'))['verify'](source_tree, versions['kernel'])
ath6kl_scan_patch = runpy.run_path(str(root / 'modern/patches/ath6kl-scan.py'))['verify'](source_tree, versions['kernel'])
spi_mem_patch = runpy.run_path(str(root / 'modern/patches/dw-spi-mem.py'))['verify'](source_tree, versions['kernel'])
release = (output / 'linux/include/config/kernel.release').read_text().strip()
assert release.startswith((versions['kernel'] + '.', versions['kernel'] + '-')), 'Wrong kernel release'
assert ('Linux version ' + release + ' ').encode() in (output / 'linux/vmlinux').read_bytes()
for message in (b'Timed out waiting for Tx FIFO\n', b'Timed out waiting for Rx FIFO\n'):
    assert message in (output / 'linux/vmlinux').read_bytes(), 'DW SPI FIFO timeout missing from built kernel'
config = (output / 'linux/.config').read_text()
for name in ('ARCH_CELESTIAL', 'CPU_V6', 'DW_APB_ICTL', 'SERIAL_8250_DW',
             'ARM_APPENDED_DTB', 'BLK_DEV_INITRD', 'AEABI', 'KUSER_HELPERS', 'ARM_THUMB',
             'BLOCK', 'PACKET', 'COMPAT_32BIT_TIME', 'DEVMEM', 'FB_DEVICE',
             'VT', 'VT_CONSOLE', 'VT_HW_CONSOLE_BINDING', 'CONSOLE_TRANSLATIONS',
             'FB_IOMEM_HELPERS', 'FB_IOMEM_FOPS',
             'MISC_FILESYSTEMS', 'FILE_LOCKING', 'AIO', 'POSIX_MQUEUE',
             'MTD_NAND_CNC1800L', 'MTD_BLOCK', 'MMC_DW_CNC1800L', 'PWRSEQ_SIMPLE', 'FW_LOADER',
             'GPIO_CNC1800L', 'CELESTIAL_GPIO', 'CFG80211_WEXT',
             'PINCTRL', 'PINMUX', 'MFD_SYSCON', 'REGMAP_MMIO',
             'SPI_DW_MMIO', 'MTD_SPI_NOR', 'MTD_SPI_NOR_USE_4K_SECTORS', 'USB_CNC1800L',
             'USB_EHCI_HCD_PLATFORM', 'USB_OHCI_HCD_PLATFORM',
             'I2C_CNC1800L', 'I2C_CHARDEV', 'CNC18XX_I2C_EEPROM',
             'JFFS2_FS', 'JFFS2_ZLIB', 'JFFS2_LZO', 'JFFS2_RTIME',
             'INPUT', 'INPUT_EVDEV', 'INPUT_JOYDEV', 'INPUT_LEDS', 'LOGIWHEELS_FF',
             'WATCHDOG', 'WATCHDOG_CORE', 'CELESTIAL_WDT',
             'HID_SUPPORT', 'HID', 'HID_GENERIC', 'USB_HID', 'USB_HIDDEV', 'HIDRAW',
             'INPUT_MOUSEDEV', 'INPUT_UINPUT', 'JOYSTICK_XPAD', 'JOYSTICK_XPAD_FF',
             'JOYSTICK_IFORCE_USB', 'USB_STORAGE', 'BLK_DEV_SD',
             'CELESTIAL_SECURITY_BLOB', 'CELESTIAL_SECURITY',
             'CELESTIAL_DF', 'CELESTIAL_AUDIO', 'CELESTIAL_VIDEO',
             'CELESTIAL_XPORT', 'CELESTIAL_GRAPHICS', 'CELESTIAL_HDMI',
             'CELESTIAL_I2C', 'CELESTIAL_SCI', 'CELESTIAL_FPC', 'CELESTIAL_SEC'):
    assert 'CONFIG_%s=y\n' % name in config, 'Missing required config: ' + name
vendor_config = (root / 'modern/vendor-kernel.config').read_text()
vendor_input = [line for line in vendor_config.splitlines() if line.startswith('CONFIG_HID_') and line.endswith('=y')]
vendor_input += ['CONFIG_%s=y' % name for name in (
    'DRAGONRISE_FF', 'LOGITECH_FF', 'LOGIRUMBLEPAD2_FF', 'PANTHERLORD_FF', 'ZEROPLUS_FF')]
for line in vendor_input:
    assert line + '\n' in config, 'Missing retained SDK HID/controller option: ' + line
assert 'CONFIG_MTD_PARTITIONED_MASTER=y' not in config, 'Master MTD nodes would consume SDK partition indices'
for name in ('ATH6KL', 'ATH6KL_SDIO'):
    assert 'CONFIG_%s=m\n' % name in config, 'Wi-Fi must load after factory calibration/MAC preparation'
assert 'CONFIG_ARM_ATAG_DTB_COMPAT=y' not in config, 'ATAG merge would override the conservative DT RAM limit'
symbols = subprocess.check_output(['arm-linux-gnueabi-nm', str(output / 'linux/vmlinux')]).decode()
for name in ('cnc_timer_init', 'dw_apb_ictl_init', '__mach_desc_CNC1800L_DT',
             'cnc_exec_op', 'cnc_gpio_probe', 'cnc_dw_init', 'cnc_dw_set_ios',
             'mmc_pwrseq_simple_probe',
             'cnc_df_init', 'cnc_df_is_ready', 'cncfb_init', 'cnc_audio_init', 'csm_video_init',
             'cnc1800l_video_transaction_begin', 'cnc1800l_video_transaction_end',
             'cnc1800l_tve_enable', 'cnc1800l_dac_power', 'xport_init', 'blit_init', 'cnc_hdmi_init', 'cnc18xx_restart',
             'cnc_usb_probe', 'cnc_ehci_pre_setup', 'dw_spi_mmio_probe',
             'cnc_i2c_probe', 'dw_spi_cnc1800l_init', 'cnc1800l_i2c_legacy_xfer', 'cnc_blob_init',
             'cnc_sec_set_host_key', 'cnc_sec_set_content_key',
             'cnc_sec_channel_input_free', 'cnc_sec_channel_irq',
             'cnc_irq_map', 'cnc_gpio_irq_map', 'cnc_pinctrl_probe', 'cnc1800l_pinmux_update', 'xpad_probe', 'sony_probe',
             'hid_generic_probe', 'uinput_open', 'input_leds_init', 'lg4ff_init'):
    assert name in symbols, 'Missing driver code: ' + name
for name in ('fb_io_mmap', 'fb_io_read', 'fb_io_write'):
    assert name in symbols, 'Missing framebuffer userspace operation: ' + name
symbol_names = {line.split()[-1] for line in symbols.splitlines() if line.split()}
assert any(name.endswith('_cnc_pinctrl_init3') for name in symbol_names), 'Pin controller must register before legacy device init'
assert any(name.endswith('_cnc18xx_pinmux_init6') for name in symbol_names)
assert any(name.endswith('_cnc_clock_backend_init2') for name in symbol_names), 'Clock backend must initialize before legacy device init'
clock_calls = subprocess.check_output(['arm-linux-gnueabi-nm', '-u',
    str(output / 'linux/arch/arm/mach-celestial/cnc1800l_power_clk.o')]).decode()
for name in ('syscon_regmap_lookup_by_compatible', 'regmap_read', 'regmap_write',
             'regmap_update_bits_base', 'mutex_lock', 'misc_register', 'cnc_proc_create'):
    assert name in clock_calls, 'Missing shared clock control dependency: ' + name
assert not any(name in clock_calls for name in ('ioremap', 'iounmap')), 'Legacy clocks must retain the native shared syscon map'
df_clock_calls = subprocess.check_output(['arm-linux-gnueabi-nm', '-u',
    str(output / 'linux/drivers/celestial/df/cnc1800l_df.o')]).decode()
for name in ('cnc1800l_display_clock_check', 'cnc1800l_display_setclock', 'cnc1800l_tve_enable'):
    assert name in df_clock_calls, 'TVE mode controls must use checked display/HDMI programming: ' + name
for name in ('cnc1800l_video_transaction_begin', 'cnc1800l_video_transaction_end'):
    assert name in df_clock_calls, 'TVE mode controls must retain the video mapping during the complete transaction: ' + name
sci_calls = subprocess.check_output(['arm-linux-gnueabi-nm', '-u',
    str(output / 'linux/drivers/celestial/peripheral/cnc18xx_sci.o')]).decode()
for name in ('__request_region', '__release_region', 'free_irq', 'tasklet_kill',
             'misc_register', 'misc_deregister', 'disable_irq', 'enable_irq', 'iounmap'):
    assert name in sci_calls, 'SCI must own resources and synchronize IRQ/tasklet lifetime: ' + name
usb_calls = subprocess.check_output(['arm-linux-gnueabi-nm', '-u',
    str(output / 'linux/drivers/usb/host/cnc1800l-usb.o')]).decode()
for name in ('usb_disabled', 'of_find_device_by_node', 'of_device_alloc', 'platform_device_add_data',
             'of_device_add', 'of_platform_depopulate', 'regmap_read', 'regmap_update_bits_base'):
    assert name in usb_calls, 'USB must own child configuration and check registration/rollback: ' + name
timer_calls = subprocess.check_output(['arm-linux-gnueabi-nm', '-u',
    str(output / 'linux/drivers/clocksource/timer-cnc1800l.o')]).decode()
for name in ('clk_put', 'clk_disable', 'clk_unprepare', 'free_irq'):
    assert name in timer_calls, 'Timer failure paths must release clocks and IRQ before unmapping: ' + name
watchdog_calls = subprocess.check_output(['arm-linux-gnueabi-nm', '-u',
    str(output / 'linux/drivers/celestial/peripheral/cnc18xx_wdt.o')]).decode()
for name in ('watchdog_register_device', 'watchdog_unregister_device', '__request_region', '__release_region'):
    assert name in watchdog_calls, 'Watchdog must use the real core and own its MMIO resource: ' + name
video_control_calls = subprocess.check_output(['arm-linux-gnueabi-nm', '-u',
    str(output / 'linux/drivers/celestial/video/cnc1800l_video.o')]).decode()
assert 'mutex_lock_interruptible' in video_control_calls, 'Video notification usercopy and rearm must be serialized outside IRQ locks'
blit_calls = subprocess.check_output(['arm-linux-gnueabi-nm', '-u',
    str(output / 'linux/drivers/celestial/graphics/cnc18xx_blit.o')]).decode()
for name in ('dma_alloc_attrs', 'dma_free_attrs', 'dma_mmap_attrs', 'dma_can_mmap',
             'platform_device_register_full', 'platform_device_unregister',
             'mutex_lock_interruptible', 'queue_delayed_work_on'):
    assert name in blit_calls, 'Missing managed blitter DMA/lifecycle dependency: ' + name
audio_clock_calls = subprocess.check_output(['arm-linux-gnueabi-nm', '-u',
    str(output / 'linux/drivers/celestial/audio/cnc1800_audio.o')]).decode().splitlines()
audio_clock_symbols = {line.split()[-1] for line in audio_clock_calls if line.split()}
assert 'cnc1800l_audio_setclock' in audio_clock_symbols, 'Audio IRQ/ioctl must use the checked atomic-context API'
assert 'clock_audio_setclock' not in audio_clock_symbols, 'Audio must propagate clock errors instead of using the historical void helper'
for name in ('free_irq', 'misc_deregister', 'platform_device_unregister', 'cnc_proc_remove', '__release_region'):
    assert name in audio_clock_symbols, 'Missing audio resource teardown dependency: ' + name
mux_calls = subprocess.check_output(['arm-linux-gnueabi-nm', '-u',
    str(output / 'linux/arch/arm/mach-celestial/cnc1800l_mux.o')]).decode()
assert all(name in mux_calls for name in ('cnc1800l_pinmux_update', 'cnc1800l_pinmux_apply')), 'Legacy mux writes must use native ownership checks and batch preflight'
gpio_calls = subprocess.check_output(['arm-linux-gnueabi-nm', '-u',
    str(output / 'linux/drivers/gpio/gpio-cnc1800l.o')]).decode()
assert all(name in gpio_calls for name in ('gpiochip_generic_request', 'gpiochip_generic_free'))
fb_calls = subprocess.check_output(['arm-linux-gnueabi-nm', '-u',
    str(output / 'linux/drivers/video/celestial/cncfb.o')]).decode()
for name in ('fb_io_mmap', 'fb_io_read', 'fb_io_write'):
    assert name in fb_calls, 'CNC framebuffer must install the current I/O helper: ' + name
assert 'cnc_df_is_ready' in fb_calls, 'Framebuffer probe must wait for the display feeder'
df_calls = subprocess.check_output(['arm-linux-gnueabi-nm', '-u',
    str(output / 'linux/drivers/celestial/df/cnc1800l_df.o')]).decode()
for name in ('free_irq', 'mutex_lock_interruptible'):
    assert name in df_calls, 'Missing display-feeder lifecycle integration: ' + name
for driver, lock in (('audio/cnc1800_audio', 'mutex_lock'),
                     ('video/cnc1800l_video', 'mutex_lock'),
                     ('xport/xport_drv1800', 'xport_mips_transaction_begin')):
    media_calls = subprocess.check_output(['arm-linux-gnueabi-nm', '-u',
        str(output / ('linux/drivers/celestial/' + driver + '.o'))]).decode()
    for name in (lock, 'request_firmware', 'release_firmware'):
        assert name in media_calls, 'Missing media firmware/lifetime dependency: ' + driver + ': ' + name
    if driver.startswith('xport/'):
        assert 'cnc1800l_sec_set_descrambler_key' in media_calls, 'Transport keys must use the shared security provider'
        for name in ('xport_dma_arm', 'xport_dma_channel_get', 'xport_dma_channel_put', 'xport_dma_enable',
                     'xport_dma_control_idle', 'mutex_lock_interruptible', 'mutex_unlock',
                     'xport_dma_quiesce_begin', 'xport_dma_quiesce_reset', 'xport_dma_quiesce_end',
                     'xport_mips_write_locked', 'xport_mips_wait_idle_locked', 'xport_mips_read_locked'):
            assert name in media_calls, 'Transport control must use the shared DMA lifecycle: ' + name
        for name in ('xport_filter_reset', 'xport_filter_firmware_reset', 'xport_filter_set_type',
                     'xport_filter_enable', 'xport_filter_disable', 'xport_filter_clear_buffer',
                     'xport_filter_config_crc', 'xport_filter_notify_crc', 'xport_filter_save_crc',
                     'xport_filter_read_data', 'xport_filter_read_section_data', 'xport_filter_read_pes_data',
                     'xport_filter_pes_poll', 'xport_filter_check_section_size'):
            assert name in media_calls, 'Missing integrated filter control: ' + name
xport_calls = subprocess.check_output(['arm-linux-gnueabi-nm', '-u',
    str(output / 'linux/drivers/celestial/xport/xport_mips1800.o')]).decode()
assert 'mutex_lock_interruptible' in xport_calls, 'Transport commands must share the firmware transaction lock'
irq_calls = subprocess.check_output(['arm-linux-gnueabi-nm', '-u',
    str(output / 'linux/drivers/celestial/cnc-irq.o')]).decode()
assert 'irq_create_fwspec_mapping' in irq_calls, 'Legacy media IRQs must allocate through firmware specifiers'
assert 'irq_create_mapping_affinity' not in irq_calls, 'Legacy mapper bypasses the hierarchical irqchip allocator'
dt = str(output / 'dsm232.dtb')
compatible = subprocess.check_output(['fdtget', '-t', 's', dt, '/', 'compatible']).decode()
assert 'dlink,dsm232' in compatible
if 'dsm232_otp_board_data' in ath6kl_upload_patch:
    wifi_node = '/soc/mmc@80290000/wifi@1'
    otp_property = ath6kl_upload_patch['dsm232_otp_board_data']['property']
    assert subprocess.check_output(['fdtget', '-t', 'x', dt, wifi_node, 'reg']).strip() == b'1'
    assert not subprocess.check_output(['fdtget', '-t', 'x', dt, wifi_node, otp_property]).strip()
clock_node = '/soc/syscon@b2100000'
assert 'celestial,cnc1800l-clock-syscon' in subprocess.check_output(['fdtget', '-t', 's', dt, clock_node, 'compatible']).decode().split()
assert subprocess.check_output(['fdtget', '-t', 'x', dt, clock_node, 'reg']).decode().split() == ['b2100000', '1000']
clock_phandle = subprocess.check_output(['fdtget', '-t', 'x', dt, clock_node, 'phandle']).decode().strip()
for node in ('/soc/usb-host', '/soc/mmc@80290000', '/soc/security@80240000', '/soc/ethernet@b1400800'):
    assert subprocess.check_output(['fdtget', '-t', 'x', dt, node, 'celestial,clock-syscon']).decode().strip() == clock_phandle
bootargs = subprocess.check_output(['fdtget', '-t', 's', dt, '/chosen', 'bootargs']).decode().strip()
requested_mode = os.environ.get('DSM232_START_MODE', 'rescue')
if requested_mode != 'rescue':
    assert 'dsm232.start=' + requested_mode in bootargs.split(), 'Appended DT does not select requested startup mode'
for node, function in (('/soc/serial@801f1000', 'uart0'), ('/soc/i2c@80170000', 'i2c0'),
                       ('/soc/i2c@80174000', 'i2c1'), ('/soc/spi@80150000', 'spi'),
                       ('/soc/mmc@80290000', 'sdio')):
    assert subprocess.check_output(['fdtget', '-t', 's', dt, node, 'pinctrl-names']).decode().strip() == 'default'
    reference = subprocess.check_output(['fdtget', '-t', 'x', dt, node, 'pinctrl-0']).decode().strip()
    target = '/soc/pinctrl/' + function + '-pins'
    assert reference == subprocess.check_output(['fdtget', '-t', 'x', dt, target, 'phandle']).decode().strip()
    assert subprocess.check_output(['fdtget', '-t', 's', dt, target, 'function']).decode().strip() == function
ranges = subprocess.check_output(['fdtget', '-t', 'x', dt, '/soc/gpio@80260000', 'gpio-ranges']).decode().split()
provider = subprocess.check_output(['fdtget', '-t', 'x', dt, '/soc/pinctrl', 'phandle']).decode().strip()
assert ranges == [provider, '0', '0', '28'], 'GPIO0..39 must use native pinctrl; DVIO retains its separate arbiter'
for index, name in enumerate(('miniloader', 'uboot-env1', 'uboot-env2',
                              'miniloader', 'u-boot1', 'u-boot2', 'nvram_factory',
                              'marlin', 'factory_hdr', 'factory_bak_hdr', 'kernel_hdr',
                              'splash', 'factory', 'kernel', 'filesystem', 'blob', 'reserve', 'full')):
    node = subprocess.check_output(['fdtget', '-t', 's', dt, '/aliases', 'mtd%d' % index]).decode().strip()
    label = subprocess.check_output(['fdtget', '-t', 's', dt, node, 'label']).decode().strip()
    assert label == name, 'SDK MTD index does not match: %d' % index
memory = subprocess.check_output(['fdtget', '-t', 'x', dt, '/memory@0', 'reg']).decode().split()
carveouts = json.loads((output / 'vendor-carveouts.json').read_text())
ram_size = int(carveouts['addresses']['XPORT_REGION'], 16) & 0xfff00000
assert [int(value, 16) for value in memory] == [0, ram_size], 'DT RAM differs from vendor fixup'
security_reg = subprocess.check_output(['fdtget', '-t', 'x', dt, '/soc/security@80240000', 'reg']).decode().split()
assert [int(value, 16) for value in security_reg] == [
    0x80240000, 0x1000, 0xfffff800, 0x20,
    int(carveouts['addresses']['CRYPTO_MEM_REGION'], 16), 0x300000], 'Wrong security MMIO/mailbox/DMA mapping'
assert subprocess.check_output(['fdtget', '-t', 'i', dt,
    '/soc/security@80240000', 'interrupts']).decode().strip() == '26'
assert (output / 'zImage-dtb').read_bytes() == (output / 'zImage').read_bytes() + (output / 'dsm232.dtb').read_bytes()
header = subprocess.check_output(['arm-linux-gnueabi-readelf', '-h', str(output / 'linux/vmlinux')]).decode()
assert 'ARM' in header and 'ELF32' in header
busybox = output / 'rootfs/rescue/busybox'
program_headers = subprocess.check_output(['arm-linux-gnueabi-readelf', '-l', str(busybox)]).decode()
assert 'INTERP' not in program_headers, 'BusyBox must be static'
busybox_config = (output / 'busybox/.config').read_text()
assert not {'CONFIG_TELNETD=y', 'CONFIG_INETD=y'}.intersection(busybox_config.splitlines())
archive_candidates = [output / 'linux/usr/initramfs_inc_data',
                      output / 'linux/usr/initramfs_data.cpio.gz',
                      output / 'linux/usr/initramfs_data.cpio.xz']
archive = next(p.read_bytes() for p in archive_candidates if p.exists())
assert archive in (output / 'linux/vmlinux').read_bytes(), 'Initramfs is not embedded in kernel'
if archive.startswith(b'\xfd7zXZ\x00'):
    assert 'CONFIG_RD_XZ=y\n' in config and 'CONFIG_INITRAMFS_COMPRESSION_XZ=y\n' in config
    assert archive[7] == 1, 'Initramfs XZ stream must use the kernel-supported CRC32 check'
    # Kbuild xzmisc uses a 1 MiB dictionary; reject larger memory demands.
    cpio = lzma.decompress(archive, memlimit=2 * 1024 * 1024)
    initramfs_format = 'xz/crc32, 1 MiB dictionary'
else:
    assert 'CONFIG_RD_GZIP=y\n' in config and 'CONFIG_INITRAMFS_COMPRESSION_GZIP=y\n' in config
    cpio = zlib.decompress(archive, 31)
    initramfs_format = 'gzip'
entries = {}
pos = 0
while cpio[pos:pos + 6] == b'070701':
    header = cpio[pos:pos + 110]
    size = int(header[54:62], 16)
    name_size = int(header[94:102], 16)
    name = cpio[pos + 110:pos + 110 + name_size - 1].decode().lstrip('./')
    pos = (pos + 110 + name_size + 3) & ~3
    entries[name] = (header, cpio[pos:pos + size])
    pos = (pos + size + 3) & ~3
    if name == 'TRAILER!!!':
        break
# Compare every regular file/symlink with the actual prepared filesystem,
# resolving newc hardlink payloads. Compression must not trim SDK programs,
# firmware, modules or metadata into a narrower image to meet the boot limit.
hardlinks = {}
for header, data in entries.values():
    key = tuple(int(header[start:start + 8], 16) for start in (6, 62, 70))
    if data:
        hardlinks[key] = data
verified_files = 0
for path in (output / 'rootfs').rglob('*'):
    name = str(path.relative_to(output / 'rootfs'))
    if path.is_symlink():
        header, data = entries[name]
        # gen_init_cpio includes a terminating NUL in slink payloads.
        assert data.removesuffix(b'\0') == os.readlink(path).encode(), 'Wrong embedded symlink: ' + name
    elif path.is_file():
        header, data = entries[name]
        if not data and int(header[38:46], 16) > 1:
            key = tuple(int(header[start:start + 8], 16) for start in (6, 62, 70))
            data = hardlinks.get(key, data)
        assert data == path.read_bytes(), 'Wrong embedded file: ' + name
    else:
        continue
    assert int(header[14:22], 16) == (path.lstat().st_mode & 0xffff), 'Wrong embedded file mode: ' + name
    verified_files += 1
assert entries['rescue/busybox'][1] == busybox.read_bytes(), 'Wrong embedded rescue BusyBox'
assert entries['init'][1] == (root / 'modern/init').read_bytes(), 'Wrong init script'
module_directory = 'lib/modules/%s/kernel/drivers/net/wireless/ath/ath6kl/' % release
for name in ('ath6kl_core', 'ath6kl_sdio'):
    relative = module_directory + name + '.ko'
    installed = output / 'rootfs' / relative
    assert entries[relative][1] == installed.read_bytes(), 'Wrong embedded module: ' + name
    vermagic = subprocess.check_output(['modinfo', '-F', 'vermagic', str(installed)]).decode()
    assert vermagic.startswith(release + ' '), 'Module ABI mismatch: ' + name
    module_symbols = subprocess.check_output(['arm-linux-gnueabi-nm', str(installed)]).decode()
    if name == 'ath6kl_sdio':
        assert 'ath6kl_sdio_probe' in module_symbols
assert ('lib/modules/%s/modules.dep' % release) in entries
supervisor_scripts = ('start-diagnostics', 'start-usb-media' if profile == 'media' else 'run-gcluster')
for name in supervisor_scripts:
    assert entries['usr/sbin/' + name][1] == (root / 'modern/runtime' / (name + '.sh')).read_bytes()
assert set(entries).isdisjoint({
    'usr/sbin/start-telnet', 'usr/sbin/dsm232-login', 'usr/sbin/telnetd', 'usr/sbin/inetd',
    'etc/telnetrc', 'etc/telnetrc.sdk', 'dlink/fwimg',
}), 'Unexpected diagnostic service or installer in RAM image'
for option in ('INIT','FEATURE_USE_INITTAB','FEATURE_INIT_SCTTY','ASH','ASH_JOB_CONTROL','TEE'):
    assert 'CONFIG_'+option+'=y\n' in busybox_config, 'Missing diagnostic supervisor applet/feature: '+option
usb_media = {'enabled': False}
if profile == 'media':
    assert requested_mode == 'media' and 'console=ttyS0,115200' in bootargs.split()
    assert 'mnt' in entries and stat.S_ISDIR(int(entries['mnt'][0][14:22], 16)), \
        'USB media initramfs needs a real /mnt directory'
    for option in ('LN', 'MKDIR', 'SVLOGD'):
        assert 'CONFIG_' + option + '=y\n' in busybox_config, 'Missing USB media log applet: ' + option
    for option in ('GPIO_CDEV', 'USB_STORAGE', 'VFAT_FS', 'EXT4_FS', 'FB_CELESTIAL'):
        assert 'CONFIG_' + option + '=y\n' in config, 'Missing USB player option: ' + option
    restricted = {x for x in entries if x.split('/', 1)[0] in {'dlink', 'GCG', 'cavium'}}
    assert restricted == {'dlink', 'dlink/env', 'cavium', 'cavium/setup-wlan.sh', 'cavium/atheros',
                          'cavium/atheros/olca32', 'cavium/atheros/olca32/image', 'cavium/atheros/olca32/image/iw'}
    for name in ('remote-http', 'remote-wifi.sh', 'remote-wifi-dhcp.sh', 'hostapd', 'wpa_supplicant', 'wpa_passphrase'):
        assert entries['usr/sbin/'+name][1] == (output / 'rootfs/usr/sbin' / name).read_bytes()
    assert entries['usr/share/remote.html'][1] == (root / 'modern/runtime/remote.html').read_bytes()
    assert set(entries).isdisjoint({'etc/firstboot.sh', 'usr/sbin/run-gcluster', 'usr/sbin/start-gcluster'})
    for name, prepared in (('usr/sbin/play-usb-ts', 'play-usb-ts'), ('usr/lib/libcncdfb.so', 'libcncdfb.so')):
        assert entries[name][1] == (root / 'runtime/usb-ts' / prepared).read_bytes()
    supervisor = output / 'rootfs/usr/sbin/usb-media-player'
    assert entries['usr/sbin/usb-media-player'][1] == supervisor.read_bytes()
    elf = subprocess.check_output(['arm-linux-gnueabi-readelf', '-lA', str(supervisor)]).decode()
    assert 'INTERP' not in elf and 'Tag_CPU_arch: v6' in elf
    worker = output / 'rootfs/usr/sbin/play-usb-ts'
    elf = subprocess.check_output(['arm-linux-gnueabi-readelf', '-lAd', str(worker)]).decode()
    assert '/lib/ld-linux.so.3' in elf and 'Tag_CPU_arch: v6' in elf and '[libcncmedia.so]' in elf
    runtime_files = {path for path, (_, payload) in entries.items() if payload and (
        path.startswith(('usr/lib/', 'lib/')) or path in {'etc/directfbrc', 'usr/sbin/play-usb-ts',
                                                        'usr/sbin/start-usb-media', 'usr/sbin/usb-media-player'})}
    firmware_names = ('audio_fw_text.bin', 'audio_fw_data.bin', 'audio_fw_ext_data.bin',
                      'video_fw_text.bin', 'video_fw_data.bin', 'video_fw_coda.bin',
                      'xport_fw_text.bin', 'xport_fw_data.bin')
    for filename in firmware_names:
        path = 'lib/firmware/' + filename
        assert entries[path][1] == (root / 'runtime/vendor-rootfs' / path).read_bytes()
    usb_media = {'enabled': True, 'mount_parent': '/mnt', 'filesystem': ['vfat', 'ext4'],
                 'log': {'path': '/tmp/usb-media.log', 'rotation_bytes': 131072, 'rotations': 2},
                 'containers': ['MPEG-TS (.ts)', 'MP4 (.mp4)'],
                 'video': 'H.264', 'gpio_button': 9, 'output_mode': '1920x1080p60', 'hardware_tested': False,
                 'runtime_sha256': {path: hashlib.sha256(entries[path][1]).hexdigest()
                                    for path in sorted(runtime_files)}}
relative = 'lib/modules/%s/kernel/drivers/net/ethernet/celestial/cn100/cn100.ko' % release
assert 'CONFIG_CELESTIAL_CN100=m\n' in config
assert entries[relative][1] == (output / 'rootfs' / relative).read_bytes()
assert 'cn100_platform_probe' in subprocess.check_output([
    'arm-linux-gnueabi-nm', str(output / 'rootfs' / relative)]).decode()
assert subprocess.check_output(['fdtget', '-t', 's', dt,
    '/soc/ethernet@b1400800', 'status']).decode().strip() == 'disabled'
relative = 'lib/modules/%s/kernel/drivers/celestial/peripheral/cnc1800l-pcmcia.ko' % release
assert 'CONFIG_CELESTIAL_PCMCIA_CI=m\n' in config
assert entries[relative][1] == (output / 'rootfs' / relative).read_bytes()
assert 'cnc_pcmcia_probe' in subprocess.check_output([
    'arm-linux-gnueabi-nm', str(output / 'rootfs' / relative)]).decode()
assert subprocess.check_output(['modinfo', '-F', 'vermagic',
    str(output / 'rootfs' / relative)]).decode().startswith(release + ' ')
assert subprocess.check_output(['fdtget', '-t', 's', dt,
    '/soc/pcmcia@80250000', 'status']).decode().strip() == 'disabled'
media_firmware = {}
hdmi_compatibility = {'enabled': False}
video_compatibility = {'enabled': False}
blit_compatibility = {'enabled': False}
if profile == 'vendor':
    for name in ('dlink/remote/dsm232', 'dlink/tvcenter', 'GCG/gcclient', 'lib/libc-2.11.1.so'):
        assert entries[name][1] == (root / 'runtime/vendor-rootfs' / name).read_bytes(), 'SDK object changed: ' + name
    for name in ('usr/sbin/hostapd', 'usr/sbin/wpa_supplicant', 'dlink/wlanmgr', 'dlink/env', 'dlink/mysyscmd', 'usr/sbin/cnc1800l-dhcp-event'):
        assert entries[name][1] == (output / 'rootfs' / name).read_bytes(), 'Wrong embedded Wi-Fi userspace'
        headers = subprocess.check_output(['arm-linux-gnueabi-readelf', '-l', str(output / 'rootfs' / name)]).decode()
        assert 'INTERP' not in headers, 'Rebuilt Wi-Fi programs must be static'
    assert entries['cavium/setup-wlan.sh'][1] == (root / 'modern/runtime/setup-wlan.sh').read_bytes()
    assert entries['usr/sbin/start-gcluster'][1] == (root / 'modern/runtime/start-gcluster.sh').read_bytes()
    manager_symbols = subprocess.check_output([
        'arm-linux-gnueabi-nm', str(output / 'rootfs/dlink/wlanmgr')]).decode()
    for name in ('cnc_wifi_ensure_station_config', 'cnc_wifi_restore_station_config', 'cnc_wifi_start_station',
                 'cnc_wifi_control_open', 'cnc_wifi_control_request', 'cnc_wifi_control_stop',
                 'cnc_wifi_control_destroy', 'cnc_wifi_save_wps', 'cnc_wifi_prepare_ap_config',
                 'cnc_wifi_start_hostapd', 'cnc_wifi_ap_wait_enabled', 'cnc_wifi_stop_ap',
                 'cnc_wifi_run_program', 'cnc_wifi_select_ap_channel', 'cnc_factory_wifi',
                 'cnc_factory_env_read', 'cnc_command_request', 'cnc_wifi_stop_dhcp', 'cnc_wifi_gateway', 'cnc_wifi_dhcp_start', 'cnc_wifi_ping_open', 'cnc_wifi_ping_stop', 'cnc_wifi_ping_destroy', 'wpa_recv'):
        assert name in manager_symbols, 'Missing checked station startup/receiver: ' + name
    manager = json.loads((output / 'userspace/wlanmgr-build.json').read_text())
    assert manager['sources_sha256'] and manager['prepared_sha256'], 'Missing wlanmgr build provenance'
    for relative, digest in manager['sources_sha256'].items():
        assert hashlib.sha256((root / relative).read_bytes()).hexdigest() == digest, 'Stale wlanmgr source: ' + relative
    for name, digest in manager['prepared_sha256'].items():
        assert hashlib.sha256((output / 'userspace/wlanmgr' / name).read_bytes()).hexdigest() == digest, 'Stale prepared wlanmgr source: ' + name
    assert hashlib.sha256(entries['dlink/wlanmgr'][1]).hexdigest() == manager['binary_sha256']
    assert ' env_get_value\n' not in manager_symbols, 'Unbounded SDK environment getter still linked'
    factory_env_build = json.loads((output / 'userspace/factory-env-build.json').read_text())
    assert factory_env_build['sources_sha256'], 'Missing factory-env build provenance'
    for relative, digest in factory_env_build['sources_sha256'].items():
        assert hashlib.sha256((root / relative).read_bytes()).hexdigest() == digest, 'Stale factory-env source: ' + relative
    assert hashlib.sha256(entries['dlink/env'][1]).hexdigest() == factory_env_build['binary_sha256']
    assert entries['dlink/env.sdk'][1] == (root / 'runtime/vendor-rootfs/dlink/env').read_bytes()
    assert hashlib.sha256(entries['dlink/env.sdk'][1]).hexdigest() == factory_env_build['sdk_binary_sha256']
    assert ' readNlSock\n' not in manager_symbols, 'Unbounded SDK route reader still linked'
    assert (output / 'userspace/wlanmgr/mygateway.c').read_bytes() == (root / 'modern/runtime/wifi-gateway.c').read_bytes()
    assert (output / 'userspace/wlanmgr/myping.c').read_bytes() == (root / 'modern/runtime/wifi-ping.c').read_bytes()
    assert ' ping_task\n' not in manager_symbols, 'Detached SDK raw-ICMP monitor still linked'
    assert ' syscmd_task\n' not in manager_symbols, 'Detached SDK command receiver still linked'
    command_build = json.loads((output / 'userspace/command-daemon-build.json').read_text())
    assert command_build['sources_sha256'], 'Missing command daemon provenance'
    for relative, digest in command_build['sources_sha256'].items():
        assert hashlib.sha256((root / relative).read_bytes()).hexdigest() == digest, 'Stale command daemon source: ' + relative
    assert hashlib.sha256(entries['dlink/mysyscmd'][1]).hexdigest() == command_build['binary_sha256']
    assert entries['dlink/mysyscmd.sdk'][1] == (root / 'runtime/vendor-rootfs/dlink/mysyscmd').read_bytes()
    assert hashlib.sha256(entries['dlink/mysyscmd.sdk'][1]).hexdigest() == command_build['sdk_binary_sha256']
    assert entries['dlink/runcmd.sh'][1] == (root / 'runtime/vendor-rootfs/dlink/runcmd.sh').read_bytes()
    dhcp_build = json.loads((output / 'userspace/dhcp-build.json').read_text())
    assert dhcp_build['sources_sha256'], 'Missing checked DHCP provenance'
    for relative, digest in dhcp_build['sources_sha256'].items():
        assert hashlib.sha256((root / relative).read_bytes()).hexdigest() == digest, 'Stale DHCP build source: ' + relative
    assert hashlib.sha256(entries['usr/sbin/cnc1800l-dhcp-event'][1]).hexdigest() == dhcp_build['binary_sha256']
    assert entries['dlink/udhcp_script/udhcpc.script'][1] == (root / 'modern/runtime/dhcp-event.sh').read_bytes()
    assert hashlib.sha256(entries['dlink/udhcp_script/udhcpc.script'][1]).hexdigest() == dhcp_build['script_sha256']
    assert entries['dlink/udhcp_script/udhcpc.sdk'][1] == (root / 'runtime/vendor-rootfs/dlink/udhcp_script/udhcpc.script').read_bytes()
    assert hashlib.sha256(entries['dlink/udhcp_script/udhcpc.sdk'][1]).hexdigest() == dhcp_build['sdk_script_sha256']

    assert 'cnc_wifi_select_mode' in subprocess.check_output([
        'arm-linux-gnueabi-nm', str(output / 'rootfs/dlink/wlanmgr')]).decode(), 'Missing single-interface Wi-Fi mode adapter'
    assert entries['dlink/udhcpd'][1].removesuffix(b'\0') == b'/rescue/busybox', 'AP DHCP must use the applet with PID-file support'
    busybox_config = (output / 'busybox/.config').read_text()
    for line in ('CONFIG_FEATURE_PIDFILE=y', 'CONFIG_PID_FILE_PATH="/var/run"', 'CONFIG_UDHCPD=y'):
        assert line + '\n' in busybox_config, 'Missing DHCP termination support: ' + line
    assert entries['rescue/busybox'][1] == (output / 'busybox/busybox').read_bytes()
    compat = output / 'rootfs/usr/lib/libcnc-hdmi-compat.so'
    record = json.loads((output / 'userspace/hdmi-compat-build.json').read_text())
    assert record['sources_sha256'], 'Missing HDMI compatibility-object provenance'
    for relative, digest in record['sources_sha256'].items():
        assert hashlib.sha256((root / relative).read_bytes()).hexdigest() == digest, 'Stale HDMI compatibility object: ' + relative
    assert entries['usr/lib/libcnc-hdmi-compat.so'][1] == compat.read_bytes()
    assert hashlib.sha256(compat.read_bytes()).hexdigest() == record['binary_sha256']
    needed = subprocess.check_output(['arm-linux-gnueabi-readelf', '-d', str(compat)]).decode()
    assert [line.split('[')[1].split(']')[0] for line in needed.splitlines() if '(NEEDED)' in line] == ['libdl.so.2'], 'HDMI shim must use the SDK loader API'
    assert entries['lib/libdl.so.2'][1].removesuffix(b'\0') == b'libdl-2.11.1.so'
    assert entries['lib/libdl-2.11.1.so'][1] == (root / 'runtime/vendor-rootfs/lib/libdl.so.2').read_bytes(), 'Embedded loader API differs from the SDK link input'
    exported = subprocess.check_output(['arm-linux-gnueabi-nm', '-D', '--defined-only', '-P', str(compat)]).decode().splitlines()
    exports = {line.split()[0]: (line.split()[1], int(line.split()[3], 16)) for line in exported}
    assert set(exports) == {'VICTables', 'VModeTables', 'ChangeInitVideoMode', 'Parse861CEC', 'BlockRead_MDDC', 'BlockWrite_MDDC', 'BlockReadEDID', 'EDIDProcessing', 'siiTX_DVI_Init', 'siiTXTaskHandler', 'AreR0sMatch', 'MDDCInitReadBlockFromFIFO', 'MDDCTakeBlockFromFIFO', 'SHAHandler', 'siiTXHDCP_AuthenticationPart1', 'CheckFIFOReady', 'CheckEXCEEDED', 'si_hdmi_tx_hdcp_get_downstream_info', 'siiTXHDCP_GetAuthenticationPart2WDTime'}
    assert exports['VICTables'] == ('R', 100) and exports['VModeTables'] == ('R', 4000)
    assert exports['ChangeInitVideoMode'][0] == 'T'
    assert exports['Parse861CEC'][0] == 'T'
    assert exports['BlockRead_MDDC'][0] == exports['BlockReadEDID'][0] == 'T'
    assert exports['EDIDProcessing'][0] == 'T'
    assert exports['siiTX_DVI_Init'][0] == 'T'
    assert exports['siiTXTaskHandler'][0] == 'T'
    assert exports['BlockWrite_MDDC'][0] == exports['AreR0sMatch'][0] == 'T'
    assert all(exports[symbol][0]=='T' for symbol in ('MDDCInitReadBlockFromFIFO','MDDCTakeBlockFromFIFO','SHAHandler'))
    assert all(exports[symbol][0]=='T' for symbol in ('siiTXHDCP_AuthenticationPart1','CheckFIFOReady','CheckEXCEEDED','si_hdmi_tx_hdcp_get_downstream_info','siiTXHDCP_GetAuthenticationPart2WDTime'))
    original_sdk = root / 'runtime/vendor-rootfs/usr/lib/libcstvout.so'
    expected_sdk, sdk_patch = runpy.run_path(str(root / 'modern/runtime/prepare-hdmi.py'))['patch_bytes'](original_sdk.read_bytes())
    assert entries['usr/lib/libcstvout.so'][1] == expected_sdk == (output / 'rootfs/usr/lib/libcstvout.so').read_bytes(), 'Unreviewed SDK HDMI changes'
    assert sdk_patch == json.loads((output / 'userspace/hdmi-sdk-patch.json').read_text()), 'Stale SDK HDMI patch provenance'
    hdmi_compatibility = {'enabled': True, 'compatibility_object_sha256': record['binary_sha256'],
                          'sdk_mode_data_patch': sdk_patch}
    original_video = root / 'runtime/vendor-rootfs/usr/lib/libcsvid.so'
    expected_video, video_patch = runpy.run_path(str(root / 'modern/runtime/prepare-video.py'))['patch_bytes'](original_video.read_bytes())
    assert entries['usr/lib/libcsvid.so'][1] == expected_video == (output / 'rootfs/usr/lib/libcsvid.so').read_bytes(), 'Unreviewed SDK video changes'
    assert video_patch == json.loads((output / 'userspace/video-sdk-patch.json').read_text()), 'Stale SDK video patch provenance'
    video_compatibility = {'enabled': True, 'sdk_vib_error_patch': video_patch}
    original_blit = root / 'runtime/vendor-rootfs/usr/lib/libcsblit.so'
    expected_blit, blit_patch = runpy.run_path(str(root / 'modern/runtime/prepare-blit.py'))['patch_bytes'](original_blit.read_bytes())
    assert entries['usr/lib/libcsblit.so'][1] == expected_blit == (output / 'rootfs/usr/lib/libcsblit.so').read_bytes(), 'Unreviewed SDK DMA mapping changes'
    assert blit_patch == json.loads((output / 'userspace/blit-sdk-patch.json').read_text()), 'Stale SDK DMA patch provenance'
    blit_compatibility = {'enabled': True, 'sdk_dma_mmap_fd_patch': blit_patch}
    for name in ('audio_fw_text.bin', 'audio_fw_data.bin', 'audio_fw_ext_data.bin',
                 'video_fw_text.bin', 'video_fw_data.bin', 'video_fw_coda.bin',
                 'xport_fw_text.bin', 'xport_fw_data.bin'):
        relative = 'lib/firmware/' + name
        data = entries[relative][1]
        assert data == (root / 'runtime/vendor-rootfs' / relative).read_bytes(), 'SDK media firmware changed: ' + name
        media_firmware[name] = {'bytes': len(data), 'sha256': hashlib.sha256(data).hexdigest()}
for name in ('fw-3.bin', 'bdata.bin', 'bdata_us.bin', 'bdata_gb.bin', 'bdata_jp.bin'):
    relative = 'lib/firmware/ath6k/AR6003/hw2.1.1/' + name
    assert entries[relative][1] == (root / 'runtime/vendor-rootfs' / relative).read_bytes(), 'Wrong Wi-Fi firmware/calibration: ' + name
for name in ('regulatory.db', 'regulatory.db.p7s'):
    assert entries['lib/firmware/' + name][1] == (root / 'kernel/userspace/wireless-regdb-2026.09.03' / name).read_bytes()
assert int(entries['dev/console'][0][78:86], 16) == 5
assert int(entries['dev/console'][0][86:94], 16) == 1
image = (output / 'uImage').read_bytes()
assert image[:4] == b'\x27\x05\x19\x56'
hcrc, size, crc = [struct.unpack_from('>I', image, n)[0] for n in (4, 12, 24)]
assert zlib.crc32(image[:4] + b'\0' * 4 + image[8:64]) & 0xffffffff == hcrc
assert size == len(image) - 64 and image[64:] == (output / 'zImage-dtb').read_bytes()
assert zlib.crc32(image[64:]) & 0xffffffff == crc
security_tests = {}
for name in ('core', 'channel', 'frontend'):
    path = root / 'runtime/reports' / ('security-%s-comparison.json' % name)
    if not path.exists():
        security_tests[name] = {'status': 'not run'}
        continue
    evidence = json.loads(path.read_text())
    hashes = evidence.get('sources_sha256', {})
    matches = bool(hashes) and all((root / relative).exists() and hashlib.sha256(
        (root / relative).read_bytes()).hexdigest() == digest for relative, digest in hashes.items())
    security_tests[name] = {'status': 'PASS on current source' if matches else 'stale report; rerun test-security',
                            'cases': evidence.get('cases', evidence.get('checks')),
                            'hardware_tested': False}
pcmcia_test = json.loads((root / 'runtime/reports/pcmcia-protocol-comparison.json').read_text())
for relative, digest in pcmcia_test['sources_sha256'].items():
    assert hashlib.sha256((root / relative).read_bytes()).hexdigest() == digest, 'Stale PCMCIA protocol report'
storage_tests = {}
spi_tests = {'status':'not run'}
spi_path = root / 'runtime/reports/spi-kunit.json'
if spi_path.exists():
    spi_tests = json.loads(spi_path.read_text())
    summary = spi_tests['kunit_results']['misc']
    assert summary['tests'] >= 13 and summary['passed'] == summary['tests']
    assert not any(summary[k] for k in ('failed', 'crashed', 'errors', 'skipped'))
    spi_current = (spi_tests['kernel'] == versions['kernel'] and
        bool(spi_tests['sources_sha256']) and bool(spi_tests['evidence_sha256']) and
        all((root / relative).is_file() and hashlib.sha256((root / relative).read_bytes()).hexdigest() == digest
            for mapping in ('sources_sha256', 'evidence_sha256')
            for relative, digest in spi_tests[mapping].items()))
    if spi_current:
        assert spi_tests['spi_nor_source_patch'] == spi_mem_patch
        assert {'controller_and_nor', 'environment_read', 'erase_program_read', 'partition_protection',
                'tx_timeout', 'rx_timeout', 'tx_cs_loss', 'rx_overflow', 'invalid_tx_level',
                'invalid_rx_level', 'allocation_failure', 'size_and_width', 'divided_clock_progress', 'native_halfword_autodetection_and_nor'} <= {
                    case['name'] for group in spi_tests['kunit_results']['sub_groups']
                    for case in group['test_cases'] if case['status'] == 'PASS'}
        assert spi_tests['kernel_lock_checks'] == {'PROVE_LOCKING':True, 'DEBUG_ATOMIC_SLEEP':True}
        for key in ('hardware_tested', 'main_application_started', 'physical_spi_transfers_tested', 'baseline'):
            assert spi_tests[key] is False
        before = json.loads((root / 'runtime/reports/spi-before.json').read_text())
        assert before['kernel'] == versions['kernel'] and before['baseline'] is True
        counts = before['kunit_results']['misc']
        assert counts['tests'] == 13 and summary['tests'] >= 14
        assert spi_tests['cnc_halfword_autodetect_and_nor_tested']
        assert spi_tests['native_fifo_depth_fixture'] == 32
        assert spi_tests['replicated_32bit_read_negative_control']
        assert counts['failed'] == 4 and counts['passed'] == counts['tests'] - 4
        assert not any(counts[k] for k in ('crashed', 'errors', 'skipped'))
        assert {case['name'] for group in before['kunit_results']['sub_groups']
                for case in group['test_cases'] if case['status'] == 'FAIL'} == {
                    'tx_timeout', 'rx_timeout', 'invalid_tx_level', 'invalid_rx_level'}
        assert before['spi_nor_source_patch'] == spi_mem_patch
        for mapping in ('sources_sha256', 'evidence_sha256'):
            for relative, digest in before[mapping].items():
                assert (root / relative).is_file() and hashlib.sha256((root / relative).read_bytes()).hexdigest() == digest, 'Stale SPI negative control: ' + relative
        assert hashlib.sha256((root / 'runtime/spi-before/spi-dw-reference.c').read_bytes()).hexdigest() == spi_mem_patch['original_sha256']
        assert hashlib.sha256((root / 'runtime/spi-kunit/spi-dw-reference.c').read_bytes()).hexdigest() == spi_mem_patch['patched_sha256']
    spi_tests['status'] = 'PASS on current source' if spi_current else 'stale report; rerun modern/tests/spi/run.py'
wifi_tests = json.loads((root / 'runtime/reports/wifi-runtime.json').read_text())
assert wifi_tests['kernel'] == versions['kernel']
assert wifi_tests['hardware_tested'] is False and wifi_tests['wifi_association_tested'] is False
assert wifi_tests['sources_sha256'], 'Empty Wi-Fi runtime report'
assert wifi_tests['main_application_started'] is False
assert wifi_tests['groups']['receive']['sdk_capacity_negative_control'] is True
assert wifi_tests['groups']['wps']['sdk_list_overflow_negative_control'] is True
assert wifi_tests['groups']['wps']['sdk_current_network_removed_negative_control'] is True
assert wifi_tests['groups']['ap']['sdk_acs_mac_overflow_negative_controls'] is True
assert wifi_tests['groups']['channel']['native_netlink_controller_query_passed'] is True
assert wifi_tests['groups']['factory']['sdk_unbounded_lookup_negative_controls'] is True
assert wifi_tests['groups']['factory']['crc_fuzz_vectors'] == 256
if profile == 'vendor':
    assert factory_env_build['binary_sha256'] == wifi_tests['groups']['factory']['arm_cli_sha256']
    assert command_build['binary_sha256'] == wifi_tests['groups']['command']['arm_binaries_sha256']['daemon-arm']
assert wifi_tests['groups']['command']['groups'] == {'control-test':41, 'glue-test':13, 'daemon':28}
for relative, digest in wifi_tests['groups']['command']['sources_sha256'].items():
    assert hashlib.sha256((root / relative).read_bytes()).hexdigest() == digest, 'Stale command test source: ' + relative
for name in ('receive', 'control', 'control_glue', 'wps', 'ap', 'channel', 'factory', 'factory_startup', 'command', 'gateway', 'dhcp', 'ping'):
    assert wifi_tests['groups'][name]['evidence_sha256'], 'Empty Wi-Fi evidence: ' + name
    for relative, digest in wifi_tests['groups'][name]['evidence_sha256'].items():
        assert hashlib.sha256((root / relative).read_bytes()).hexdigest() == digest, 'Stale Wi-Fi evidence: ' + relative
for name, minimum in (('firmware', 2), ('mode', 29), ('manager', 15), ('station', 30), ('receive', 28), ('control', 35), ('control_glue', 25), ('wps', 38), ('ap', 65), ('channel', 70), ('factory', 65), ('factory_startup', 15), ('startup', 17), ('command', 82), ('gateway', 68), ('dhcp', 81), ('ping', 78)):
    assert wifi_tests['groups'][name]['cases'] >= minimum, 'Missing Wi-Fi runtime cases: ' + name
for relative, digest in wifi_tests['sources_sha256'].items():
    assert hashlib.sha256((root / relative).read_bytes()).hexdigest() == digest, 'Stale Wi-Fi runtime report: ' + relative
assert wifi_tests['cases'] == sum(group['cases'] for group in wifi_tests['groups'].values())
wifi_tests['status'] = 'PASS on current source'
gateway_tests = wifi_tests['groups']['gateway']
assert gateway_tests['groups']['core'] == 64 and gateway_tests['groups']['host_kernel'] >= 4
assert gateway_tests['cases'] == sum(gateway_tests['groups'].values())
assert gateway_tests['original_sdk_wrong_gateway_controls'] == 2
assert gateway_tests['route_changes_performed'] is False
for relative, digest in gateway_tests['sources_sha256'].items():
    assert hashlib.sha256((root / relative).read_bytes()).hexdigest() == digest, 'Stale gateway test source: ' + relative
wifi_arm_gateway_tests = {'status':'not run'}
wifi_arm_gateway_path = root / 'runtime/reports/wifi-arm-gateway.json'
if wifi_arm_gateway_path.exists():
    wifi_arm_gateway_tests = json.loads(wifi_arm_gateway_path.read_text())
    for key in ('hardware_tested', 'wifi_association_tested', 'main_application_started', 'route_changes_performed'):
        assert wifi_arm_gateway_tests[key] is False
    assert wifi_arm_gateway_tests['groups']['core'] == 64 and wifi_arm_gateway_tests['groups']['host_kernel'] >= 4
    assert wifi_arm_gateway_tests['cases'] == sum(wifi_arm_gateway_tests['groups'].values())
    assert wifi_arm_gateway_tests['original_sdk_wrong_gateway_controls'] == 2
    wifi_arm_gateway_current = (wifi_arm_gateway_tests['kernel'] == versions['kernel'] and
        bool(wifi_arm_gateway_tests['sources_sha256']) and bool(wifi_arm_gateway_tests['evidence_sha256']) and
        wifi_arm_gateway_tests['arm_binaries_sha256'] == gateway_tests['arm_binaries_sha256'] and
        all((root / relative).is_file() and hashlib.sha256((root / relative).read_bytes()).hexdigest() == digest
            for mapping in ('sources_sha256', 'evidence_sha256')
            for relative, digest in wifi_arm_gateway_tests[mapping].items()))
    wifi_arm_gateway_tests['status'] = 'PASS on current source and ARM route reader with host kernel; no board' if wifi_arm_gateway_current else 'stale report; rerun modern/tests/gateway/run-arm.py'
dhcp_tests = wifi_tests['groups']['dhcp']
assert dhcp_tests['cases'] == 81 and dhcp_tests['groups'] == {'core':81}
for relative, digest in dhcp_tests['sources_sha256'].items():
    assert hashlib.sha256((root / relative).read_bytes()).hexdigest() == digest, 'Stale checked DHCP source: ' + relative
if profile == 'vendor':
    assert dhcp_build['binary_sha256'] == dhcp_tests['arm_binaries_sha256']['event-arm']
ping_tests = wifi_tests['groups']['ping']
assert ping_tests['cases'] == 78 and ping_tests['groups'] == {'core':76, 'host_loopback':2}
assert ping_tests['original_sdk_negative_controls'] == 2
for relative, digest in ping_tests['sources_sha256'].items():
    assert hashlib.sha256((root / relative).read_bytes()).hexdigest() == digest, 'Stale keepalive source: ' + relative
wifi_arm_ping_tests = {'status':'not run'}
wifi_arm_ping_path = root / 'runtime/reports/wifi-arm-ping.json'
if wifi_arm_ping_path.exists():
    wifi_arm_ping_tests = json.loads(wifi_arm_ping_path.read_text())
    for key in ('hardware_tested', 'wifi_association_tested', 'main_application_started'):
        assert wifi_arm_ping_tests[key] is False
    assert wifi_arm_ping_tests['cases'] == 78 and wifi_arm_ping_tests['groups'] == {'core':76, 'host_loopback':2}
    assert wifi_arm_ping_tests['original_sdk_negative_controls'] == 2
    wifi_arm_ping_current = (wifi_arm_ping_tests['kernel'] == versions['kernel'] and
        bool(wifi_arm_ping_tests['sources_sha256']) and bool(wifi_arm_ping_tests['evidence_sha256']) and
        wifi_arm_ping_tests['arm_binaries_sha256'] == ping_tests['arm_binaries_sha256'] and
        all((root / relative).is_file() and hashlib.sha256((root / relative).read_bytes()).hexdigest() == digest
            for mapping in ('sources_sha256', 'evidence_sha256')
            for relative, digest in wifi_arm_ping_tests[mapping].items()))
    wifi_arm_ping_tests['status'] = 'PASS on current source and ARM raw-ICMP loopback/fixture; no board' if wifi_arm_ping_current else 'stale report; rerun modern/tests/ping/run-arm.py'
wifi_arm_dhcp_tests = {'status':'not run'}
wifi_arm_dhcp_path = root / 'runtime/reports/wifi-arm-dhcp.json'
if wifi_arm_dhcp_path.exists():
    wifi_arm_dhcp_tests = json.loads(wifi_arm_dhcp_path.read_text())
    for key in ('hardware_tested', 'wifi_association_tested', 'main_application_started'):
        assert wifi_arm_dhcp_tests[key] is False
    assert wifi_arm_dhcp_tests['cases'] == 81 and wifi_arm_dhcp_tests['groups'] == {'core':81}
    wifi_arm_dhcp_current = (wifi_arm_dhcp_tests['kernel'] == versions['kernel'] and
        bool(wifi_arm_dhcp_tests['sources_sha256']) and bool(wifi_arm_dhcp_tests['evidence_sha256']) and
        wifi_arm_dhcp_tests['arm_binaries_sha256'] == dhcp_tests['arm_binaries_sha256'] and
        all((root / relative).is_file() and hashlib.sha256((root / relative).read_bytes()).hexdigest() == digest
            for mapping in ('sources_sha256', 'evidence_sha256')
            for relative, digest in wifi_arm_dhcp_tests[mapping].items()))
    wifi_arm_dhcp_tests['status'] = 'PASS on current source and ARM checked DHCP fixture; no board' if wifi_arm_dhcp_current else 'stale report; rerun modern/tests/dhcp/run-arm.py'
wifi_arm_command_tests = {'status':'not run'}
wifi_arm_command_path = root / 'runtime/reports/wifi-arm-command.json'
if wifi_arm_command_path.exists():
    wifi_arm_command_tests = json.loads(wifi_arm_command_path.read_text())
    for key in ('hardware_tested', 'wifi_association_tested', 'main_application_started'):
        assert wifi_arm_command_tests[key] is False
    assert wifi_arm_command_tests['groups'] == wifi_tests['groups']['command']['groups']
    assert wifi_arm_command_tests['cases'] == wifi_tests['groups']['command']['cases'] == 82
    wifi_arm_command_current = (wifi_arm_command_tests['kernel'] == versions['kernel'] and
        bool(wifi_arm_command_tests['sources_sha256']) and bool(wifi_arm_command_tests['evidence_sha256']) and
        wifi_arm_command_tests['arm_binaries_sha256'] == wifi_tests['groups']['command']['arm_binaries_sha256'] and
        all((root / relative).is_file() and hashlib.sha256((root / relative).read_bytes()).hexdigest() == digest
            for mapping in ('sources_sha256', 'evidence_sha256')
            for relative, digest in wifi_arm_command_tests[mapping].items()))
    wifi_arm_command_tests['status'] = 'PASS on current source and ARM command client/daemon; no board hardware' if wifi_arm_command_current else 'stale report; rerun modern/tests/command/run-arm.py'
wifi_arm_factory_tests = {'status':'not run'}
wifi_arm_factory_path = root / 'runtime/reports/wifi-arm-factory.json'
if wifi_arm_factory_path.exists():
    wifi_arm_factory_tests = json.loads(wifi_arm_factory_path.read_text())
    for key in ('hardware_tested', 'wifi_association_tested', 'main_application_started', 'physical_mtd_tested'):
        assert wifi_arm_factory_tests[key] is False
    assert wifi_arm_factory_tests['groups'] == {'core':65, 'sdk_get_compatibility':12, 'cli':16, 'startup':4, 'delegate':1}
    assert wifi_arm_factory_tests['cases'] == sum(wifi_arm_factory_tests['groups'].values()) == 98
    assert wifi_arm_factory_tests['original_get_success_exit_status'] == 1
    assert wifi_arm_factory_tests['original_setup_stopped_before_driver'] is True
    assert wifi_arm_factory_tests['checked_setup_countries'] == ['US', 'GB', 'JP']
    wifi_arm_factory_current = (wifi_arm_factory_tests['kernel'] == versions['kernel'] and
        bool(wifi_arm_factory_tests['sources_sha256']) and bool(wifi_arm_factory_tests['evidence_sha256']) and
        wifi_arm_factory_tests['arm_binary_sha256'] == wifi_tests['groups']['factory']['arm_binary_sha256'] and
        wifi_arm_factory_tests['arm_cli_sha256'] == wifi_tests['groups']['factory']['arm_cli_sha256'] and
        all((root / relative).is_file() and hashlib.sha256((root / relative).read_bytes()).hexdigest() == digest
            for mapping in ('sources_sha256', 'evidence_sha256')
            for relative, digest in wifi_arm_factory_tests[mapping].items()))
    wifi_arm_factory_tests['status'] = 'PASS on current source and ARM factory reader/CLI; no physical MTD' if wifi_arm_factory_current else 'stale report; rerun modern/tests/factory-env/run-arm.py'
wifi_arm_channel_tests = {'status':'not run'}
wifi_arm_channel_path = root / 'runtime/reports/wifi-arm-channel.json'
if wifi_arm_channel_path.exists():
    wifi_arm_channel_tests = json.loads(wifi_arm_channel_path.read_text())
    for key in ('hardware_tested', 'wifi_association_tested', 'main_application_started', 'ap_started'):
        assert wifi_arm_channel_tests[key] is False
    assert wifi_arm_channel_tests['interfaces_created'] == 0
    assert wifi_arm_channel_tests['cases'] == wifi_tests['groups']['channel']['cases']
    wifi_arm_channel_current = (wifi_arm_channel_tests['kernel'] == versions['kernel'] and
        bool(wifi_arm_channel_tests['sources_sha256']) and bool(wifi_arm_channel_tests['evidence_sha256']) and
        all((root / relative).is_file() and hashlib.sha256((root / relative).read_bytes()).hexdigest() == digest
            for mapping in ('sources_sha256', 'evidence_sha256')
            for relative, digest in wifi_arm_channel_tests[mapping].items()) and
        (root / wifi_arm_channel_tests['binary']).is_file() and
        hashlib.sha256((root / wifi_arm_channel_tests['binary']).read_bytes()).hexdigest() == wifi_arm_channel_tests['binary_sha256'] == wifi_tests['groups']['channel']['arm_binary_sha256'])
    wifi_arm_channel_tests['status'] = 'PASS on current source and ARM scanner fixture; no radio' if wifi_arm_channel_current else 'stale report; rerun modern/tests/wifi/run-arm-channel.py'
wifi_channel_sim_tests = {'status':'not run'}
wifi_channel_sim_path = root / 'runtime/reports/wifi-channel-sim.json'
if wifi_channel_sim_path.exists():
    wifi_channel_sim_tests = json.loads(wifi_channel_sim_path.read_text())
    for key in ('hardware_tested', 'wifi_association_tested', 'main_application_started'):
        assert wifi_channel_sim_tests[key] is False
    for key in ('virtual_ap_started', 'virtual_association_tested', 'virtual_dhcp_tested', 'virtual_gateway_tested', 'virtual_ipv4_data_tested', 'station_separate_netns', 'sdk_arm_dhcp_tested', 'sdk_hook_failure_ignored', 'checked_sdk_dhcp_startup', 'checked_sdk_dhcp_renewal', 'checked_sdk_dhcp_failure_rejected', 'arm_keepalive_tested', 'full_arm_manager_station_tested', 'full_arm_supplicant_station_tested', 'manager_wpa2_psk_ccmp_tested', 'manager_runtime_mounts_private'):
        assert wifi_channel_sim_tests[key] is True
    assert wifi_channel_sim_tests['selected_gateway'] == '192.168.8.1'
    assert wifi_channel_sim_tests['cases'] == 13 and wifi_channel_sim_tests['radio_backend'] == 'mac80211_hwsim'
    assert wifi_channel_sim_tests['keepalive_replies'] == 2 and wifi_channel_sim_tests['keepalive_interval_ms'] == 30000
    assert 30000 <= wifi_channel_sim_tests['keepalive_elapsed_ms'] < 45000
    assert wifi_channel_sim_tests['scan_completed'] is True and wifi_channel_sim_tests['fresh_bss'] >= 1
    assert 1 <= wifi_channel_sim_tests['selected_channel'] <= 13
    assert wifi_channel_sim_tests['selected_channel'] != wifi_channel_sim_tests['neighbor_channel'] == 6
    lease = wifi_channel_sim_tests['dhcp_address'].split('.')
    assert len(lease) == 4 and lease[:3] == ['192', '168', '8'] and 100 <= int(lease[3]) <= 200
    for relative in ('modern/runtime/wifi-gateway.c', 'modern/tests/wifi-hwsim/netns-station.c',
                     'net/ipv4/route.c', 'net/ipv4/fib_semantics.c', 'net/core/net_namespace.c',
                     'kernel/nsproxy.c', 'fs/nsfs.c'):
        path = relative if relative.startswith('modern/') else 'kernel/linux-' + versions['kernel'] + '/' + relative
        assert path in wifi_channel_sim_tests['sources_sha256'], 'Missing tested IP/namespace source: ' + path
    assert wifi_channel_sim_tests['ping_arm_binaries_sha256'] == ping_tests['arm_binaries_sha256']
    assert wifi_channel_sim_tests['dhcp_arm_binaries_sha256'] == dhcp_tests['arm_binaries_sha256']
    manager_lease = wifi_channel_sim_tests['manager_dhcp_address'].split('.')
    assert len(manager_lease)==4 and manager_lease[:3]==['192','168','9'] and 100<=int(manager_lease[3])<=200
    assert wifi_channel_sim_tests['manager_factory_source']=='explicit CRC-valid regular-file fixture'
    assert wifi_channel_sim_tests['qemu_generic_netlink_opt_in']=='DSM232_QEMU_NL80211=1'
    qemu_genl=json.loads((root/'runtime/qemu-genl/build.json').read_text())
    assert qemu_genl['version']=='8.2.2' and qemu_genl['cases']==4
    assert qemu_genl['archive_sha256']=='847346c1b82c1a54b2c38f6edbd85549edeb17430b7d4d3da12620e2962bc4f3'
    assert not qemu_genl['hardware_tested'] and not qemu_genl['main_application_started']
    assert wifi_channel_sim_tests['qemu_generic_netlink_sha256']==qemu_genl['binary_sha256']
    if profile=='vendor':
        assert wifi_channel_sim_tests['manager_arm_binary_sha256']==manager['binary_sha256']
        assert wifi_channel_sim_tests['manager_supplicant_arm_binary_sha256']==hashlib.sha256(entries['usr/sbin/wpa_supplicant'][1]).hexdigest()
    qemu_source=root/qemu_genl['source_directory']
    qemu_tree_digest=hashlib.sha256()
    for path in sorted(qemu_source.rglob('*')):
        if path.is_file():qemu_tree_digest.update(str(path.relative_to(qemu_source)).encode()+b'\0'+hashlib.sha256(path.read_bytes()).digest())
    qemu_genl_current=(qemu_tree_digest.hexdigest()==qemu_genl['source_tree_sha256'] and
        all((root/p).is_file() and hashlib.sha256((root/p).read_bytes()).hexdigest()==digest
            for mapping in ('sources_sha256','evidence_sha256') for p,digest in qemu_genl[mapping].items()))

    wifi_channel_sim_current = (qemu_genl_current and wifi_channel_sim_tests['kernel'] == versions['kernel'] and
        bool(wifi_channel_sim_tests['sources_sha256']) and bool(wifi_channel_sim_tests['evidence_sha256']) and
        all((root / relative).is_file() and hashlib.sha256((root / relative).read_bytes()).hexdigest() == digest
            for mapping in ('sources_sha256', 'evidence_sha256')
            for relative, digest in wifi_channel_sim_tests[mapping].items()))
    wifi_channel_sim_tests['status'] = 'PASS on current source with virtual radios; no DSM232 hardware' if wifi_channel_sim_current else 'stale report; rerun modern/tests/wifi-hwsim/run.py'
wifi_real_path = root / 'runtime/reports/wifi-real-control.json'
wifi_real_tests = {'status':'not run'}
if wifi_real_path.exists():
    wifi_real_tests = json.loads(wifi_real_path.read_text())
    assert wifi_real_tests['hardware_tested'] is False and wifi_real_tests['wifi_association_tested'] is False
    assert wifi_real_tests['main_application_started'] is False and wifi_real_tests['interfaces_created'] == 0
    assert wifi_real_tests['cases'] == 2
    wifi_real_current = (wifi_real_tests['kernel'] == versions['kernel'] and
        bool(wifi_real_tests['sources_sha256']) and bool(wifi_real_tests['evidence_sha256']) and
        all((root / relative).is_file() and hashlib.sha256((root / relative).read_bytes()).hexdigest() == digest
            for mapping in ('sources_sha256', 'evidence_sha256')
            for relative, digest in wifi_real_tests[mapping].items()) and
        (root / wifi_real_tests['daemon']).is_file() and
        hashlib.sha256((root / wifi_real_tests['daemon']).read_bytes()).hexdigest() == wifi_real_tests['daemon_sha256'])
    wifi_real_tests['status'] = 'PASS on current source and ARM daemon' if wifi_real_current else 'stale report; rerun modern/tests/wifi/run-real-control.py'
wifi_real_ap_path = root / 'runtime/reports/wifi-real-ap.json'
wifi_real_ap_tests = {'status':'not run'}
if wifi_real_ap_path.exists():
    wifi_real_ap_tests = json.loads(wifi_real_ap_path.read_text())
    assert wifi_real_ap_tests['hardware_tested'] is False and wifi_real_ap_tests['wifi_association_tested'] is False
    assert wifi_real_ap_tests['main_application_started'] is False and wifi_real_ap_tests['ap_started'] is False
    assert wifi_real_ap_tests['interfaces_created'] == 0 and wifi_real_ap_tests['cases'] == 2
    for key in ('configuration_parser_accepted', 'invalid_configuration_rejected', 'expected_driver_initialization_failure'):
        assert wifi_real_ap_tests[key] is True
    wifi_real_ap_current = (wifi_real_ap_tests['kernel'] == versions['kernel'] and
        bool(wifi_real_ap_tests['sources_sha256']) and bool(wifi_real_ap_tests['evidence_sha256']) and
        all((root / relative).is_file() and hashlib.sha256((root / relative).read_bytes()).hexdigest() == digest
            for mapping in ('sources_sha256', 'evidence_sha256')
            for relative, digest in wifi_real_ap_tests[mapping].items()) and
        (root / wifi_real_ap_tests['daemon']).is_file() and
        hashlib.sha256((root / wifi_real_ap_tests['daemon']).read_bytes()).hexdigest() == wifi_real_ap_tests['daemon_sha256'])
    wifi_real_ap_tests['status'] = 'PASS on current source and ARM hostapd parser; no AP' if wifi_real_ap_current else 'stale report; rerun modern/tests/wifi/run-real-ap.py'
wifi_scan_path = root / 'runtime/reports/wifi-scan-kunit.json'
wifi_scan_tests = {'status':'not run'}
if wifi_scan_path.exists():
    wifi_scan_tests = json.loads(wifi_scan_path.read_text())
    summary = wifi_scan_tests['kunit_results']['misc']
    assert summary['passed'] == summary['tests'] and summary['passed'] >= 9
    assert not any(summary[name] for name in ('failed', 'crashed', 'skipped', 'errors'))
    wifi_scan_current = wifi_scan_tests['kernel'] == versions['kernel'] and bool(wifi_scan_tests['sources_sha256']) and all(
        (root / relative).is_file() and hashlib.sha256((root / relative).read_bytes()).hexdigest() == digest
        for relative, digest in wifi_scan_tests['sources_sha256'].items())
    if wifi_scan_current:
        assert wifi_scan_tests['ath6kl_scan_source_patch'] == ath6kl_scan_patch
        assert wifi_scan_tests['firmware_capabilities'] == 0x96
        assert {'ready_checks', 'real_firmware_capabilities_forward_scan_payload',
                'legacy_firmware_scan_payload', 'channel_limit_and_upstream_scan_all_fallback',
                'every_wmi_error_stops_before_next_command', 'every_command_allocation_failure_is_reported',
                'user_filter_is_preserved', 'probe_table_flags_and_matches_are_preserved',
                'channel_allocation_failure_leaves_no_scan_request'} <= {
            case['name'] for group in wifi_scan_tests['kunit_results']['sub_groups'] for case in group['test_cases'] if case['status'] == 'PASS'}
        before = json.loads((root / 'runtime/reports/wifi-scan-before.json').read_text())
        before_summary = before['kunit_results']['misc']
        assert before['expected_unpatched_test_failures'] is True
        assert before_summary['tests'] == 9 and before_summary['failed'] == 3 and before_summary['passed'] == 6
        assert not any(before_summary[name] for name in ('crashed', 'skipped', 'errors'))
        assert before['original_cfg80211_sha256'] == ath6kl_scan_patch['original_sha256']
        assert before['ath6kl_scan_source_patch'] == ath6kl_scan_patch
        assert hashlib.sha256((root / 'runtime/wifi-scan-before/cfg80211-reference.c').read_bytes()).hexdigest() == ath6kl_scan_patch['original_sha256']
        assert hashlib.sha256((root / 'runtime/wifi-scan-kunit/cfg80211-reference.c').read_bytes()).hexdigest() == ath6kl_scan_patch['patched_sha256']
        for relative in ('modern/tests/wifi-scan/cnc-wifi-scan-test.c', 'modern/tests/wifi-scan/run.py',
                         'modern/tests/wifi-scan/Kconfig', 'modern/tests/wifi-scan/kunitconfig'):
            assert hashlib.sha256((root / relative).read_bytes()).hexdigest() == before['sources_sha256'][relative]
        for relative, digest in before['evidence_sha256'].items():
            assert hashlib.sha256((root / relative).read_bytes()).hexdigest() == digest, 'Stale original scan evidence: ' + relative

        assert wifi_scan_tests['wmi_failure_points'] == 19 and wifi_scan_tests['command_allocation_failure_points'] == 19
        assert wifi_scan_tests['kernel_lock_checks'] == {'PROVE_LOCKING':True, 'DEBUG_ATOMIC_SLEEP':True}
        for relative, digest in wifi_scan_tests['evidence_sha256'].items():
            assert hashlib.sha256((root / relative).read_bytes()).hexdigest() == digest, 'Stale scan evidence: ' + relative
        assert not wifi_scan_tests['hardware_tested'] and not wifi_scan_tests['wifi_association_tested']
        assert not wifi_scan_tests['main_application_started']
    wifi_scan_tests['status'] = 'PASS on current source' if wifi_scan_current else 'stale report; rerun test-wifi-scan'
wifi_bmi_path = root / 'runtime/reports/wifi-bmi-kunit.json'
wifi_bmi_tests = {'status': 'not run'}
if wifi_bmi_path.exists():
    wifi_bmi_tests = json.loads(wifi_bmi_path.read_text())
    summary = wifi_bmi_tests['kunit_results']['misc']
    assert summary['passed'] >= 2 and summary['passed'] == summary['tests']
    assert not any(summary[name] for name in ('failed', 'crashed', 'skipped', 'errors'))
    wifi_bmi_current = wifi_bmi_tests['kernel'] == versions['kernel'] and bool(wifi_bmi_tests['sources_sha256']) and all(
        (root / relative).exists() and hashlib.sha256((root / relative).read_bytes()).hexdigest() == digest
        for relative, digest in wifi_bmi_tests['sources_sha256'].items())
    if wifi_bmi_current:
        assert wifi_bmi_tests['bmi_transfer_failure_points'] == 475
        assert wifi_bmi_tests['firmware_payload_reference']['container_sha256'] == 'f148a4f3fbb6f76c12c6fcc56dda149c269d8767f9d65ec595a0c8062c9dd7a3'
        assert {k:v['bytes'] for k,v in wifi_bmi_tests['firmware_payload_reference']['slices'].items()} == {'otp':3998, 'image':102215, 'patch':388}
        expected_cases = {'real_firmware_bytes_reach_bmi_streams_and_board_memory',
                          'every_bmi_transfer_failure_stops_upload'}
        if 'dsm232_otp_board_data' in ath6kl_upload_patch:
            expected_cases |= {'dsm232_otp_uses_vendor_board_data_flags',
                               'dsm232_otp_rejects_incompatible_targets'}
        assert expected_cases <= {
            case['name'] for group in wifi_bmi_tests['kunit_results']['sub_groups']
            for case in group['test_cases'] if case['status'] == 'PASS'}
        assert wifi_bmi_tests['ath6kl_upload_source_patch'] == ath6kl_upload_patch
        assert not wifi_bmi_tests['hardware_tested'] and not wifi_bmi_tests['wifi_association_tested']
        assert not wifi_bmi_tests['main_application_started']
    wifi_bmi_tests['status'] = 'PASS on current source' if wifi_bmi_current else 'stale report; rerun test-wifi-bmi'
for name in ('nand-layout', 'sdio-ios'):
    evidence = json.loads((root / 'runtime/reports' / (name + '-comparison.json')).read_text())
    assert evidence['hardware_tested'] is False
    assert evidence['sources_sha256'], 'Empty storage compatibility report: ' + name
    for relative, digest in evidence['sources_sha256'].items():
        assert hashlib.sha256((root / relative).read_bytes()).hexdigest() == digest, 'Stale compatibility report: ' + name
    storage_tests[name] = evidence
irq_path = root / 'runtime/reports/irq-mapping-kunit.json'
irq_tests = {'status': 'not run'}
if irq_path.exists():
    irq_tests = json.loads(irq_path.read_text())
    irq_tests['status'] = 'PASS on current source' if all(hashlib.sha256(
        (root / relative).read_bytes()).hexdigest() == digest
        for relative, digest in irq_tests['sources_sha256'].items()) else 'stale report; rerun test-irq'
gpio_path = root / 'runtime/reports/gpio-kunit.json'
gpio_tests = {'status': 'not run'}
if gpio_path.exists():
    gpio_tests = json.loads(gpio_path.read_text())
    summary = gpio_tests['kunit_results']['misc']
    assert summary['passed'] >= 10 and summary['passed'] == summary['tests']
    assert not any(summary[name] for name in ('failed', 'crashed', 'skipped', 'errors'))
    gpio_current = gpio_tests['kernel'] == versions['kernel'] and bool(gpio_tests['sources_sha256']) and all(
        (root / relative).exists() and hashlib.sha256((root / relative).read_bytes()).hexdigest() == digest
        for relative, digest in gpio_tests['sources_sha256'].items())
    if gpio_current:
        assert gpio_tests['registration_failure_vectors'] == 197
        assert gpio_tests['sdk_arm_reference']['cases'] == 64
        assert gpio_tests['sdk_arm_reference']['direction_ioctl'] == 0x40044703
        assert gpio_tests['sdk_arm_reference']['irq_cases'] == 128
        assert gpio_tests['sdk_arm_reference']['irq_ioctl'] == 0x40044704
        assert gpio_tests['sdk_arm_reference']['disable_unspecified_type'] == 0xa55a
        assert {'sdk_direction_and_ascii_io_work_through_vfs_on_all_pins',
                'node_failure_is_not_reported_as_success',
                'each_registration_failure_rolls_back_and_allows_retry',
                'partially_published_device_rejects_open',
                'cdev_reference_survives_failed_publication',
                'native_claim_blocks_legacy_open_and_auxiliary_paths',
                'legacy_open_blocks_native_claim_until_close',
                'temporary_cross_pin_commands_release_their_claims',
                'legacy_direction_tracks_gpiolib_irq_ownership',
                'sdk_irq_disable_ignores_unspecified_type_bits'} <= {
                    case['name'] for group in gpio_tests['kunit_results']['sub_groups']
                    for case in group['test_cases'] if case['status'] == 'PASS'}
        assert not gpio_tests['hardware_tested'] and not gpio_tests['main_application_started']
    gpio_tests['status'] = 'PASS on current source' if gpio_current else 'stale report; rerun test-gpio'
audio_control_tests = {'status': 'not run'}
audio_control_path = root / 'runtime/reports/audio-control-kunit.json'
if audio_control_path.exists():
    audio_control_tests = json.loads(audio_control_path.read_text())
    summary = audio_control_tests['kunit_results']['misc']
    assert summary['passed'] >= 15 and summary['passed'] == summary['tests']
    assert not any(summary[k] for k in ('failed', 'crashed', 'skipped', 'errors'))
    audio_control_current = audio_control_tests['kernel'] == versions['kernel'] and bool(audio_control_tests['sources_sha256']) and all(
        (root / relative).is_file() and hashlib.sha256((root / relative).read_bytes()).hexdigest() == digest
        for relative, digest in audio_control_tests['sources_sha256'].items())
    if audio_control_current:
        assert audio_control_tests['sdk_original_c_vectors'] == 144
        assert audio_control_tests['registration_failure_stages'] == 10
        assert audio_control_tests['user_fault_vectors'] == 32 and audio_control_tests['cold_user_mappings'] == 16
        assert audio_control_tests['kernel_lock_checks'] == {'PROVE_LOCKING': True, 'DEBUG_ATOMIC_SLEEP': True}
        assert audio_control_tests['sdk_reader_instruction_words']['0x7f68'] == '0x4004610e'
        if profile == 'vendor':
            assert hashlib.sha256((output / 'rootfs/usr/lib/libcsaud.so').read_bytes()).hexdigest() == audio_control_tests['sdk_reader_library_sha256']
        assert not audio_control_tests['hardware_tested'] and not audio_control_tests['main_application_started']
        assert {'successful_ioctl_words_and_dac_sequences_match_original_sdk',
                'user_faults_return_efault_without_register_or_notification_loss',
                'cold_user_pages_are_accessed_outside_irq_spinlocks',
                'irq_before_wait_registration_is_seen_by_the_same_poll_call',
                'repeated_poll_preserves_readiness_until_irq_type_acknowledgement',
                'copying_irq_types_preserves_new_events_and_requeues_faulted_events',
                'a_blocked_linux_poll_waiter_wakes_for_an_audio_irq',
                'all_registration_failures_unwind_and_allow_retry',
                'partial_publication_rejects_misc_and_proc_before_backend_admission',
                'immediate_irq_uses_live_maps_and_teardown_frees_it_before_unmapping',
                'stopped_files_reject_io_and_block_backend_reuse_until_last_close',
                'proc_parsing_is_bounded_and_stopped_files_cannot_read_mmio',
                'shutdown_waits_for_an_active_ioctl_usercopy',
                'proc_rundown_and_shutdown_do_not_deadlock_the_lifecycle_mutex',
                'unavailable_backends_reject_control_and_poll_without_mmio'} <= {
                    case['name'] for group in audio_control_tests['kunit_results']['sub_groups']
                    for case in group['test_cases'] if case['status'] == 'PASS'}
    audio_control_tests['status'] = 'PASS on current source' if audio_control_current else 'stale report; rerun test-audio'
video_control_tests = {'status': 'not run'}
video_control_path = root / 'runtime/reports/video-control-kunit.json'
if video_control_path.exists():
    video_control_tests = json.loads(video_control_path.read_text())
    summary = video_control_tests['kunit_results']['misc']
    assert summary['passed'] >= 22 and summary['passed'] == summary['tests']
    assert not any(summary[k] for k in ('failed', 'crashed', 'skipped', 'errors'))
    video_control_current = video_control_tests['kernel'] == versions['kernel'] and bool(video_control_tests['sources_sha256']) and all(
        (root / relative).is_file() and hashlib.sha256((root / relative).read_bytes()).hexdigest() == digest
        for relative, digest in video_control_tests['sources_sha256'].items())
    if video_control_current:
        assert video_control_tests['sdk_ioctl_vectors'] == 8320
        assert video_control_tests['sdk_irq_vectors'] == 672
        assert video_control_tests['decode_finished_corrections'] == 32
        assert video_control_tests['registration_failure_stages'] == 13
        assert video_control_tests['user_fault_vectors'] == 26 and video_control_tests['cold_user_mappings'] == 13
        assert video_control_tests['kernel_lock_checks'] == {'PROVE_LOCKING': True, 'DEBUG_ATOMIC_SLEEP': True}
        assert not video_control_tests['hardware_tested'] and not video_control_tests['main_application_started']
        assert {'scalar_and_notification_controls_match_original_sdk',
                'user_faults_preserve_notification_and_enable_state',
                'cold_user_pages_are_copied_outside_irq_spinlocks',
                'irq_during_wait_registration_is_seen_by_the_same_poll_call',
                'repeated_poll_registers_and_preserves_readiness_until_acknowledged',
                'copying_notifications_keeps_new_irqs_and_requeues_faulted_events',
                'a_blocked_linux_poll_waiter_wakes_for_decode_finished',
                'valid_channel_irqs_match_sdk_except_enabled_decode_finished',
                'invalid_channels_and_missing_host_do_not_read_channel_storage',
                'faulted_reader_cannot_undo_a_concurrent_notification_change',
                'thirteen_registration_failures_unwind_and_retry',
                'publication_rejects_early_character_proc_and_reinit',
                'immediate_irq_and_teardown_keep_maps_valid',
                'held_files_drain_without_reusing_or_touching_stopped_backend',
                'proc_parser_bounds_offsets_and_stopped_files',
                'shutdown_waits_for_usercopy', 'proc_rundown_and_shutdown_do_not_deadlock',
                'feeder_transaction_pins_host_and_registers_until_end',
                'feeder_error_and_validation_paths_release_admission',
                'feeder_transaction_excludes_first_open_initialization',
                'feeder_transaction_excludes_firmware_reload',
                'absent_backend_rejects_open_controls_proc_poll_and_feeder'} <= {
                    case['name'] for group in video_control_tests['kunit_results']['sub_groups']
                    for case in group['test_cases'] if case['status'] == 'PASS'}
    video_control_tests['status'] = 'PASS on current source' if video_control_current else 'stale report; rerun test-video'
blit_tests = {'status': 'not run'}
blit_path = root / 'runtime/reports/blit-kunit.json'
if blit_path.exists():
    blit_tests = json.loads(blit_path.read_text())
    summary = blit_tests['kunit_results']['misc']
    assert summary['passed'] >= 18 and summary['passed'] == summary['tests']
    assert not any(summary[k] for k in ('failed', 'crashed', 'skipped', 'errors'))
    blit_current = blit_tests['kernel'] == versions['kernel'] and bool(blit_tests['sources_sha256']) and all(
        (root / relative).is_file() and hashlib.sha256((root / relative).read_bytes()).hexdigest() == digest
        for relative, digest in blit_tests['sources_sha256'].items())
    if blit_current:
        assert (blit_tests['sdk_command_vectors'], blit_tests['sdk_successful_command_vectors'],
                blit_tests['command_prefix_fault_retry_vectors'], blit_tests['initialization_failure_stages']) == (384, 312, 81, 8)
        assert blit_tests['sdk_arm_reference']['cases'] == 384
        assert blit_tests['kernel_lock_checks'] == {'PROVE_LOCKING': True, 'DEBUG_ATOMIC_SLEEP': True}
        assert not blit_tests['hardware_tested'] and not blit_tests['main_application_started']
        assert {'coherent_mapping_smoke', 'ownership_is_per_open_and_dup_shares_the_file',
                'forged_free_pointer_and_size_never_select_memory',
                'user_faults_roll_back_allocations_and_preserve_free',
                'allocation_bounds_and_failures_do_not_publish_buffers',
                'mappings_check_owner_offsets_and_full_length',
                'explicit_free_keeps_mapped_storage_until_last_vma',
                'closing_fd_keeps_the_vma_and_backend_alive',
                'busy_or_error_hardware_quarantines_retired_dma',
                'original_arm_commands_and_uapi_layout_match',
                'fifo_timeout_stops_every_remaining_command_and_retry_reinitializes',
                'idle_and_scaler_timeouts_propagate_and_do_not_reload_after_failure',
                'hardware_errors_and_bad_empty_count_are_reported',
                'initialization_failures_unwind_publication_and_allow_retry',
                'stopped_files_and_mappings_pin_dma_device_until_retirement',
                'proc_commands_cannot_allocate_free_or_access_unbounded_registers',
                'faultable_free_response_does_not_block_real_mmap',
                'framebuffer_getters_and_bad_user_arguments_propagate_faults'} <= {
                    case['name'] for group in blit_tests['kunit_results']['sub_groups']
                    for case in group['test_cases'] if case['status'] == 'PASS'}
    blit_tests['status'] = 'PASS on current source' if blit_current else 'stale report; rerun test-blit'
clock_tests = {'status': 'not run'}
clock_path = root / 'runtime/reports/clock-kunit.json'
if clock_path.exists():
    clock_tests = json.loads(clock_path.read_text())
    summary = clock_tests['kunit_results']['misc']
    assert summary['passed'] >= 21 and summary['passed'] == summary['tests']
    assert not any(summary[k] for k in ('failed', 'crashed', 'skipped', 'errors'))
    clock_current = clock_tests['kernel'] == versions['kernel'] and bool(clock_tests['sources_sha256']) and all(
        (root / relative).is_file() and hashlib.sha256((root / relative).read_bytes()).hexdigest() == digest
        for relative, digest in clock_tests['sources_sha256'].items())
    if clock_current:
        assert clock_tests['sdk_reference'] == {'snapshots': 11004, 'compatible': 9695, 'corrected': 1309, 'unsupported': 5488}
        assert clock_tests['kernel_lock_checks'] == {'PROVE_LOCKING': True, 'DEBUG_ATOMIC_SLEEP': True}
        assert clock_tests['audio_irq_sdk_vectors'] == 28
        assert clock_tests['audio_pll_sequences_from_competing_threads'] == 256
        assert clock_tests['audio_error_recovery_points'] == 16
        assert clock_tests['display_sdk_vectors'] == 3232
        assert clock_tests['display_error_recovery_points'] == 180
        assert clock_tests['display_pll_sequences_from_competing_threads'] == 256
        assert clock_tests['tve_power_sdk_vectors'] == 28
        assert clock_tests['tve_power_error_retry_points'] == 32
        assert clock_tests['tve_power_caller_error_retry_points'] == 48
        assert not clock_tests['hardware_tested'] and not clock_tests['main_application_started']
        assert {'tve_callers_propagate_each_output_sequence_error',
                'tve_output_success_matches_exact_sdk_sequences',
                'tve_output_every_register_failure_stops_and_retry_completes',
                'tve_output_reset_and_display_programming_share_the_transaction_lock',
                'display_checked_sequences_match_sdk_and_preflight_has_no_register_access',
                'display_register_errors_stop_at_every_step_and_full_retry_restores_programming',
                'display_and_hdmi_sequences_from_competing_threads_never_interleave',
                'regression_display_reset_selects_the_requested_output',
                'regression_ddr_and_audio_release_leave_usb_controls_unchanged',
                'regression_native_gate_update_survives_a_legacy_export',
                'sdk_write_delay_and_register_snapshots_match_explicit_reset_corrections',
                'all_power_ioctl_commands_execute_through_real_misc_vfs',
                'malformed_controls_never_access_registers_or_index_tables',
                'registration_failures_clean_up_and_leave_the_shared_backend_usable',
                'stopped_frontend_rejects_held_files_without_unmapping_native_users',
                'checked_errors_propagate_and_stop_programming_at_the_failed_step',
                'direct_helper_bounds_and_absent_backend_are_safe',
                'audio_ioctl_and_hardirq_do_not_take_sleeping_clock_locks',
                'audio_hardirq_registers_and_notifications_match_original_sdk',
                'audio_clock_errors_reach_ioctl_and_do_not_publish_irq_success',
                'audio_diagnostic_and_exported_programming_never_interleave_pll_sequences'} <= {
                    case['name'] for group in clock_tests['kunit_results']['sub_groups']
                    for case in group['test_cases'] if case['status'] == 'PASS'}
    clock_tests['status'] = 'PASS on current source' if clock_current else 'stale report; rerun test-clock'
tve_power_before = {'status':'not run'}
tve_power_before_path = root / 'runtime/reports/tve-power-before.json'
if tve_power_before_path.exists():
    tve_power_before = json.loads(tve_power_before_path.read_text())
    before_summary = tve_power_before['kunit_results']['misc']
    assert before_summary['tests'] == before_summary['failed'] == 1
    assert not any(before_summary[k] for k in ('passed','crashed','skipped','errors'))
    assert not tve_power_before['hardware_tested'] and not tve_power_before['main_application_started']
    before_current = all((root/relative).is_file() and hashlib.sha256((root/relative).read_bytes()).hexdigest()==digest
        for mapping in ('sources_sha256','evidence_sha256') for relative,digest in tve_power_before[mapping].items())
    tve_power_before['status'] = 'EXPECTED FAIL on captured previous caller/clock sources; no hardware' if before_current else 'stale previous-caller evidence'
pinctrl_tests = {'status': 'not run'}
pinctrl_path = root / 'runtime/reports/pinctrl-kunit.json'
if pinctrl_path.exists():
    pinctrl_tests = json.loads(pinctrl_path.read_text())
    summary = pinctrl_tests['kunit_results']['misc']
    assert summary['passed'] >= 11 and summary['passed'] == summary['tests']
    assert not any(summary[k] for k in ('failed', 'crashed', 'skipped', 'errors'))
    pinctrl_current = pinctrl_tests['kernel'] == versions['kernel'] and bool(pinctrl_tests['sources_sha256']) and all(
        (root / relative).is_file() and hashlib.sha256((root / relative).read_bytes()).hexdigest() == digest
        for relative, digest in pinctrl_tests['sources_sha256'].items())
    if pinctrl_current:
        assert pinctrl_tests['sdk_reference_cases'] == 24
        assert pinctrl_tests['batch_fault_points'] == 12
        assert pinctrl_tests['kernel_lock_checks'] == {'PROVE_LOCKING': True, 'DEBUG_ATOMIC_SLEEP': True}
        assert not pinctrl_tests['hardware_tested'] and not pinctrl_tests['main_application_started']
        assert {'rgb_mux_preflights_all_registers_before_rejecting_i2c_conflicts',
                'mux_batches_roll_back_bus_errors_and_rejected_readbacks',
                'failed_mux_rollback_blocks_group_reuse_until_a_confirmed_retry',
                'native_buses_exclude_gpio_irq_and_legacy_remux',
                'gpio_owners_exclude_native_and_sdk_function_selection',
                'irq_and_gpio_users_keep_pin_ownership_until_both_release',
                'legacy_modes_hold_shared_groups_until_explicit_gpio_selection',
                'failed_register_operations_release_core_reservations_and_allow_retry',
                'native_function_words_match_saved_sdk_and_gpio_preserves_other_bits',
                'dt_function_parser_and_provider_errors_are_checked',
                'concurrent_gpio_and_native_selection_never_share_sdio'} <= {
                    case['name'] for group in pinctrl_tests['kunit_results']['sub_groups']
                    for case in group['test_cases'] if case['status'] == 'PASS'}
    pinctrl_tests['status'] = 'PASS on current source' if pinctrl_current else 'stale report; rerun test-pinctrl'
pinmux_path = root / 'runtime/reports/pinmux-kunit.json'
pinmux_tests = {'status': 'not run'}
if pinmux_path.exists():
    pinmux_tests = json.loads(pinmux_path.read_text())
    summary = pinmux_tests['kunit_results']['misc']
    assert summary['passed'] >= 17 and summary['passed'] == summary['tests']
    assert not any(summary[name] for name in ('failed', 'crashed', 'skipped', 'errors'))
    pinmux_current = pinmux_tests['kernel'] == versions['kernel'] and bool(pinmux_tests['sources_sha256']) and all(
        (root / relative).exists() and hashlib.sha256((root / relative).read_bytes()).hexdigest() == digest
        for relative, digest in pinmux_tests['sources_sha256'].items())
    if pinmux_current:
        assert pinmux_tests['sdk_reference_cases'] == 1372
        assert pinmux_tests['sdk_compatible_cases'] == 1344 and pinmux_tests['sdk_corrected_cases'] == 28
        assert pinmux_tests['registration_failure_stages'] == 7
        assert pinmux_tests['syscon_reg_io_width'] == 2
        assert pinmux_tests['kernel_lock_checks'] == {'PROVE_LOCKING': True, 'DEBUG_ATOMIC_SLEEP': True}
        assert {'published_character_and_proc_interfaces_work', 'registration_errors_unwind_and_retry',
                'malformed_proc_commands_have_no_register_effect', 'shared_regmap_errors_propagate',
                'invalid_arguments_do_not_touch_hardware', 'opens_during_publication_are_rejected',
                'retained_cdev_reference_survives_rollback', 'saved_sdk_helpers_match_registers',
                'sdio_gpio_selection_clears_the_documented_enable_bit',
                'peripheral_names_set_and_clear_gpio_bookkeeping',
                'vib_preserves_wifi_gpio10_and_changes_only_dvio_directions',
                'every_dvio_owner_blocks_vib_without_register_changes',
                'sdk_gpio_and_dvio_modes_share_descriptor_exclusion',
                'dvio_modes_retain_ownership_until_disabled_through_proc',
                'dvio_failures_release_new_claims_and_retain_active_claims',
                'video_vib_ioctl_reports_errors_without_resetting_video',
                'concurrent_gpio_requests_never_observe_active_dvio'} <= {
                    case['name'] for group in pinmux_tests['kunit_results']['sub_groups']
                    for case in group['test_cases'] if case['status'] == 'PASS'}
        assert not pinmux_tests['hardware_tested'] and not pinmux_tests['main_application_started']
    pinmux_tests['status'] = 'PASS on current source' if pinmux_current else 'stale report; rerun test-pinmux'
display_path = root / 'runtime/reports/display-kunit.json'
display_tests = {'status': 'not run'}
if display_path.exists():
    display_tests = json.loads(display_path.read_text())
    summary = display_tests['kunit_results']['misc']
    assert summary['passed'] >= 5 and summary['passed'] == summary['tests']
    assert not any(summary[name] for name in ('failed', 'crashed', 'skipped', 'errors'))
    display_current = display_tests['kernel'] == versions['kernel'] and all(hashlib.sha256(
        (root / relative).read_bytes()).hexdigest() == digest
        for relative, digest in display_tests['sources_sha256'].items())
    if display_current:
        groups = {group['name']: group for group in display_tests['kunit_results']['sub_groups']}
        for name, minimum in (('userspace', 5), ('feeder', 20)):
            assert groups['cnc1800l-display-' + name]['misc']['passed'] >= minimum, \
                'Current display report is missing required ' + name + ' cases'
        reference = display_tests['tve_sdk_arm_reference']
        assert (reference['scenarios'], reference['compatible_vectors'], reference['corrected_vectors']) == (632, 539, 93), \
            'Missing original ARM TVE snapshots and explicit bounds/geometry/pinmux-order corrections'
        assert reference['corrected_pinmux_order_vectors'] == 62
        assert display_tests['display_clock_failure_retry_vectors'] == 32
        assert display_tests['tve_output_control_failure_vectors'] == 16
        assert display_tests['analog_first_mode_prefix_variants'] == 4
        assert display_tests['synthetic_hd2sd_enable_vectors'] == 29
        assert {'tve_output_errors_reach_vfs_and_preserve_the_published_mode',
                'first_mode_analog_dac_prefix_stops_at_the_first_failure',
                'clock_preflight_errors_leave_modes_and_all_hardware_untouched',
                'clock_failures_stop_publication_invalidate_get_mode_and_allow_retry',
                'clock_hd2sd_enable_commits_only_after_its_secondary_clock_succeeds',
                'clock_hd2sd_mode_failure_retains_completed_primary_and_retries_secondary',
                'rejected_pinmux_mode_keeps_display_state_and_stops_after_the_pinmux_call',
                'rejected_component_pinmux_does_not_change_tve_registers'} <= {
                    case['name'] for case in groups['cnc1800l-display-feeder']['test_cases'] if case['status'] == 'PASS'}
    display_tests['status'] = 'PASS on current source' if display_current else 'stale report; rerun test-display'

storage_path = root / 'runtime/reports/storage-kunit.json'
storage_kernel_tests = {'status': 'not run'}
if storage_path.exists():
    storage_kernel_tests = json.loads(storage_path.read_text())
    summary = storage_kernel_tests['kunit_results']['misc']
    assert summary['passed'] >= 8 and summary['passed'] == summary['tests']
    assert not any(summary[name] for name in ('failed', 'crashed', 'skipped', 'errors'))
    storage_current = storage_kernel_tests['kernel'] == versions['kernel'] and all(hashlib.sha256(
        (root / relative).read_bytes()).hexdigest() == digest
        for relative, digest in storage_kernel_tests['sources_sha256'].items())
    if storage_current:
        groups = {group['name']: group for group in storage_kernel_tests['kunit_results']['sub_groups']}
        nand_group = groups['cnc1800l-storage-nand']
        assert nand_group['misc']['passed'] >= 10, 'Missing Linux NAND/MTD/JFFS2 cases'
        assert {'factory_markers_match_sdk_two_bytes_and_two_pages',
                'partial_program_and_cached_reads_preserve_other_ecc_steps'} <= {
                    case['name'] for case in nand_group['test_cases'] if case['status'] == 'PASS'}
        assert storage_kernel_tests['sdk_factory_marker_reference']['vectors'] == 7
    storage_kernel_tests['status'] = 'PASS on current source' if storage_current else 'stale report; rerun test-storage'

sci_tests = {'status': 'not run'}
sci_path = root / 'runtime/reports/sci-kunit.json'
if sci_path.exists():
    sci_tests = json.loads(sci_path.read_text())
    summary = sci_tests['kunit_results']['misc']
    assert summary['passed'] >= 14 and summary['passed'] == summary['tests']
    assert not any(summary[n] for n in ('failed', 'crashed', 'skipped', 'errors'))
    sci_current = sci_tests['kernel'] == versions['kernel'] and bool(sci_tests['sources_sha256']) and all(
        hashlib.sha256((root / name).read_bytes()).hexdigest() == digest
        for name, digest in sci_tests['sources_sha256'].items())
    if sci_current:
        assert sci_tests['sdk_configuration_vectors'] == 128 and sci_tests['sdk_initialization_traces'] == 64
        assert sci_tests['registration_failure_stages'] == 6 and sci_tests['queued_transmit_bytes'] == 1400
        assert sci_tests['kernel_lock_checks'] == {'PROVE_LOCKING': True, 'DEBUG_ATOMIC_SLEEP': True}
        assert not sci_tests['hardware_tested'] and not sci_tests['main_application_started']
        assert {'real_misc_open_is_exclusive_and_dup_keeps_session', 'six_registration_failures_unwind_and_retry',
                'held_files_cannot_reach_a_new_generation', 'valid_math_matches_128_sdk_vectors',
                'initialization_matches_64_sdk_write_traces', 'invalid_math_and_usercopy_do_not_write_registers',
                'zero_clock_divisor_persists_across_reopen', 'proc_is_bounded_and_excludes_active_session',
                'real_irq_receive_and_faulting_read_preserve_bytes', 'real_irq_transmit_waits_for_fifo_drain',
                'long_write_keeps_all_1400_bytes_in_order', 'shutdown_wakes_a_real_blocked_read',
                'shutdown_wakes_a_real_blocked_write', 'stuck_direction_switch_times_out_and_retries'} <= {
                    case['name'] for group in sci_tests['kunit_results']['sub_groups']
                    for case in group['test_cases']}
    sci_tests['status'] = 'PASS on current source' if sci_current else 'stale report; rerun test-sci'

usb_tests = {'status': 'not run'}
usb_path = root / 'runtime/reports/usb-kunit.json'
if usb_path.exists():
    usb_tests = json.loads(usb_path.read_text())
    summary = usb_tests['kunit_results']['misc']
    assert summary['passed'] >= 11 and summary['passed'] == summary['tests']
    assert not any(summary[n] for n in ('failed', 'crashed', 'skipped', 'errors'))
    usb_current = usb_tests['kernel'] == versions['kernel'] and bool(usb_tests['sources_sha256']) and all(
        hashlib.sha256((root / name).read_bytes()).hexdigest() == digest
        for name, digest in usb_tests['sources_sha256'].items())
    if usb_current:
        assert usb_tests['sdk_start_stop_snapshots'] == 64 and usb_tests['sdk_ehci_mode_vectors'] == 256
        assert usb_tests['regmap_fault_vectors'] == 11 and usb_tests['child_registration_failure_stages'] == 5
        assert usb_tests['kernel_lock_checks'] == {'PROVE_LOCKING': True, 'DEBUG_ATOMIC_SLEEP': True}
        assert not any(usb_tests[n] for n in ('hardware_tested', 'main_application_started',
                                             'hcd_enumeration_tested', 'usb_data_transfers_tested'))
        assert {'real_dt_population_hands_ehci_platform_data_to_reset',
                'startup_and_removal_match_64_sdk_snapshots', 'ehci_host_modes_match_256_sdk_vectors',
                'regmap_faults_restore_owned_bits_and_allow_retry', 'child_registration_failures_unwind_and_retry',
                'missing_child_is_a_probe_failure', 'population_error_removes_children_before_masked_rollback',
                'disabled_and_existing_children_never_reset_hardware',
                'disabled_companion_leaves_a_single_registered_ehci_child',
                'rollback_errors_never_publish_success_and_can_retry',
                'lookup_failure_and_unbound_child_drivers_are_distinct'} <= {
                    case['name'] for group in usb_tests['kunit_results']['sub_groups']
                    for case in group['test_cases']}
    usb_tests['status'] = 'PASS on current source' if usb_current else 'stale report; rerun test-usb'

timer_tests = {'status': 'not run'}
timer_path = root / 'runtime/reports/timer-kunit.json'
if timer_path.exists():
    timer_tests = json.loads(timer_path.read_text())
    summary = timer_tests['kunit_results']['misc']
    assert summary['passed'] >= 8 and summary['passed'] == summary['tests']
    assert not any(summary[n] for n in ('failed', 'crashed', 'skipped', 'errors'))
    timer_current = timer_tests['kernel'] == versions['kernel'] and bool(timer_tests['sources_sha256']) and all(
        hashlib.sha256((root / name).read_bytes()).hexdigest() == digest
        for name, digest in timer_tests['sources_sha256'].items())
    if timer_current:
        assert timer_tests['sdk_oneshot_traces'] == 64 and timer_tests['sdk_stable_counter_samples'] == 256
        assert timer_tests['initialization_failure_stages'] == 13
        assert timer_tests['event_rate'] == 94500000 and timer_tests['source_rate'] == 47250000
        assert timer_tests['kernel_lock_checks'] == {'PROVE_LOCKING': True, 'DEBUG_ATOMIC_SLEEP': True}
        assert not timer_tests['hardware_tested'] and not timer_tests['main_application_started']
        assert {'probe_uses_dts_rates_and_sdk_counter_setup',
                'all_initialization_failures_release_live_resources_and_retry',
                'duplicate_node_cannot_replace_live_timer', 'zero_delta_rejects_without_register_access',
                'oneshot_commands_match_sdk_across_64_deltas',
                'periodic_and_shutdown_keep_sdk_mode_and_quiesce',
                'counter_reads_match_sdk_and_survive_halfword_rollover',
                'real_irq_dispatch_acknowledges_before_and_after_handler_publication'} <= {
                    case['name'] for group in timer_tests['kunit_results']['sub_groups']
                    for case in group['test_cases']}
    timer_tests['status'] = 'PASS on current source' if timer_current else 'stale report; rerun test-timer'

watchdog_tests = {'status': 'not run'}
watchdog_path = root / 'runtime/reports/watchdog-kunit.json'
if watchdog_path.exists():
    watchdog_tests = json.loads(watchdog_path.read_text())
    summary = watchdog_tests['kunit_results']['misc']
    assert summary['passed'] >= 9 and summary['passed'] == summary['tests']
    assert not any(summary[n] for n in ('failed', 'crashed', 'skipped', 'errors'))
    watchdog_current = watchdog_tests['kernel'] == versions['kernel'] and bool(watchdog_tests['sources_sha256']) and all(
        hashlib.sha256((root / name).read_bytes()).hexdigest() == digest
        for name, digest in watchdog_tests['sources_sha256'].items())
    if watchdog_current:
        assert watchdog_tests['sdk_timeout_comparisons'] == 6
        assert watchdog_tests['registration_failure_stages'] == 5
        assert watchdog_tests['kernel_lock_checks'] == {'PROVE_LOCKING': True, 'DEBUG_ATOMIC_SLEEP': True}
        assert not watchdog_tests['hardware_tested'] and not watchdog_tests['main_application_started']
        assert {'real_core_excludes_second_open_and_pins_duplicate_file',
                'timeouts_round_up_and_keep_six_sdk_codes', 'nowayout_blocks_magic_close_and_disable',
                'registration_failures_unwind_and_retry', 'real_ioctl_usercopy_faults_and_status',
                'proc_commands_are_bounded_and_exclude_armed_core',
                'held_files_do_not_touch_removed_or_republished_hardware',
                'restart_keeps_atomic_bsp_halfword_sequence',
                'invalid_module_timeout_never_publishes_resources'} <= {
                    case['name'] for group in watchdog_tests['kunit_results']['sub_groups']
                    for case in group['test_cases']}
    watchdog_tests['status'] = 'PASS on current source' if watchdog_current else 'stale report; rerun test-watchdog'

sdio_path = root / 'runtime/reports/sdio-kunit.json'
sdio_tests = {'status': 'not run'}
if sdio_path.exists():
    sdio_tests = json.loads(sdio_path.read_text())
    summary = sdio_tests['kunit_results']['misc']
    assert summary['passed'] >= 12 and summary['passed'] == summary['tests']
    assert not any(summary[name] for name in ('failed', 'crashed', 'skipped', 'errors'))
    sdio_current = sdio_tests['kernel'] == versions['kernel'] and bool(sdio_tests['sources_sha256']) and all(hashlib.sha256(
        (root / relative).read_bytes()).hexdigest() == digest
        for relative, digest in sdio_tests['sources_sha256'].items())
    if sdio_current:
        assert sdio_tests['sdk_command_comparisons'] == 9
        assert sdio_tests['pinmux_reg_io_width'] == 2
        assert sdio_tests['host_integration'] == {
            'cases': 7, 'pio_roundtrips': 13, 'dma_roundtrip_bytes': 65536,
            'dma_roundtrip_descriptors': 16, 'data_crc_errors': 1,
            'command_timeout_status_errors': 1, 'function_irqs': 2,
            'model_fifo_depth': 32, 'model_fifo_width_bits': 32,
            'synthetic_card_attachment': True, 'hardware_card_enumerated': False,
            'arm_dma_cache_coherency_tested': False}
        assert sdio_tests['kernel_lock_checks'] == {'PROVE_LOCKING': True, 'DEBUG_ATOMIC_SLEEP': True}
        assert not sdio_tests['hardware_tested'] and not sdio_tests['main_application_started']
        assert {'real_probe_and_cmd52', 'pio_short_and_odd_cmd53_roundtrips',
                'idmac_multiblock_scatter_roundtrip', 'dma_alignment_fallback_and_crc_recovery',
                'command_timeout_returns_error_and_next_cmd52_works',
                'fixed_address_cmd53_keeps_mailbox_address',
                'sdio_function_irq_masks_rearms_and_preserves_clock'} <= {
                    case['name'] for group in sdio_tests['kunit_results']['sub_groups']
                    for case in group['test_cases']}
    sdio_tests['status'] = 'PASS on current source' if sdio_current else 'stale report; rerun test-sdio'

i2c_path = root / 'runtime/reports/i2c-kunit.json'
i2c_tests = {'status': 'not run'}
if i2c_path.exists():
    i2c_tests = json.loads(i2c_path.read_text())
    summary = i2c_tests['kunit_results']['misc']
    assert summary['passed'] >= 9 and summary['passed'] == summary['tests']
    assert not any(summary[name] for name in ('failed', 'crashed', 'skipped', 'errors'))
    i2c_current = i2c_tests['kernel'] == versions['kernel'] and all(hashlib.sha256(
        (root / relative).read_bytes()).hexdigest() == digest
        for relative, digest in i2c_tests['sources_sha256'].items())
    if i2c_current:
        assert i2c_tests['sources_sha256'] and i2c_tests['sdk_reference_scenarios'] == 40
        groups = {group['name']: group for group in i2c_tests['kunit_results']['sub_groups']}
        assert groups['cnc1800l-i2c-controller']['misc']['passed'] >= 9, 'Missing native/legacy I2C cases'
    i2c_tests['status'] = 'PASS on current source' if i2c_current else 'stale report; rerun test-i2c'

hdmi_path = root / 'runtime/reports/hdmi-kunit.json'
hdmi_tests = {'status': 'not run'}
if hdmi_path.exists():
    hdmi_tests = json.loads(hdmi_path.read_text())
    summary = hdmi_tests['kunit_results']['misc']
    assert summary['passed'] >= 40 and summary['passed'] == summary['tests']
    assert not any(summary[name] for name in ('failed', 'crashed', 'skipped', 'errors'))
    hdmi_current = hdmi_tests['kernel'] == versions['kernel'] and bool(hdmi_tests['sources_sha256']) and all(hashlib.sha256(
        (root / relative).read_bytes()).hexdigest() == digest
        for relative, digest in hdmi_tests['sources_sha256'].items())
    if hdmi_current:
        sdk = hdmi_tests['sdk_arm_reference']
        assert (hdmi_tests['cec_edid_vectors'], hdmi_tests['cec_bounds_vectors']) == (16, 8160)
        assert hdmi_tests['edid_acquisition_vectors'] == 18 and hdmi_tests['edid_native_allocation_reset_faults'] == 2
        assert hdmi_tests['ddc_transport_vectors'] == 22
        assert hdmi_tests['dvi_initialization_vectors'] == 42
        assert hdmi_tests['hpd_native_debounce_vectors'] == 64
        assert hdmi_tests['hdcp_ri_vectors'] == 13
        assert hdmi_tests['ddc_write_vectors'] == 21 and hdmi_tests['hdcp_ddc_fault_vectors'] == 28
        sha = sdk['repeater_sha']
        assert hdmi_tests['repeater_sha_vectors'] == sha['vectors'] == 582
        assert (sha['all_device_counts'], sha['modes']) == (128,2)
        assert sha['direct_cases'] == sha['late_cases'] == sha['original_control_cases'] == 4640
        assert not sha['hardware_tested'] and not sha['main_application_started']
        rptr = sdk['repeater_state']
        assert (hdmi_tests['repeater_task_vectors'], hdmi_tests['repeater_info_vectors']) == (68,106)
        assert (rptr['task_vectors'],rptr['info_vectors']) == (68,106)
        assert rptr['cases'] == {'control':1040,'direct':1120,'late':1120}
        assert len(rptr['old_unrenewed_session_vectors'])==2
        assert len(rptr['old_ignored_error_vectors'])==16 and len(rptr['old_timer_wrap_vectors'])==6
        assert rptr['original_guarded_overflow_returncode'] in (-11,139) and rptr['guard_page_output_bytes']==164
        assert not rptr['hardware_tested'] and not rptr['main_application_started']
        assert sdk['sdk_mode_data_patch']['part2_timer_layout'] == {
            'anchor':'DownStreamAuthState','original_anchor_vaddr':0x1f8cc,'now_offset':4,
            'start_offset':12,'watchdog_vaddr':0xf52c,'anchor_literal_vaddr':0xf584}
        assert (sdk['mode_cases'], sdk['change_mode_cases'], sdk['avi_cases'], sdk['qemu_loader_cases']) == (58, 29, 200, 200)
        assert sdk['original_vic_bytes'] == 31 and sdk['replacement_vic_bytes'] == 100
        assert sdk['qemu_mode_cases'] == 526
        assert len(sdk['sdk_mode_data_patch']['data_changed_file_offsets']) == 10
        assert len(sdk['sdk_mode_data_patch']['worker_code_changed_file_offsets']) == 18
        assert len(sdk['sdk_mode_data_patch']['ri_code_changed_file_offsets']) == 93
        assert len(sdk['sdk_mode_data_patch']['auth_call_changed_file_offsets']) == 18
        assert len(sdk['sdk_mode_data_patch']['elf_metadata_changed_file_offsets']) == 4
        assert len(sdk['sdk_mode_data_patch']['code_changed_file_offsets']) == 129
        assert len(sdk['sdk_mode_data_patch']['changed_file_offsets']) == 143
        guard = sdk['sdk_mode_data_patch']['auth_transfer_guard']
        assert len(guard['calls']) == 6 and len(guard['stub_words']) == 74
        assert guard['added_load'][6] == 5 and guard['program_headers_count'] == 7
        assert sdk['sdk_mode_data_patch']['ri_poll_limit'] == sdk['sdk_mode_data_patch']['ri_poll_delay_us'] == 1000
        assert sdk['sdk_mode_data_patch']['ri_policy_sha256'] == hashlib.sha256((root / 'modern/overlay/drivers/celestial/hdmi/cnc-hdmi-auth.h').read_bytes()).hexdigest()
        assert sdk['preload_without_sdk_verified']
        assert sdk['late_sdk_loading']['cases'] == 124 and sdk['late_sdk_loading']['load_unload_cycles'] == 4
        assert sdk['late_sdk_loading']['boot_aspect_cases'] == 248
        assert sdk['worker_initialization']['cases'] == 176 and sdk['worker_initialization']['early_video_cases'] == 48
        assert not sdk['worker_initialization']['hardware_tested'] and not sdk['worker_initialization']['main_application_started']
        cec = sdk['cec_parser']
        assert (cec['vectors'], cec['direct_cases'], cec['late_cases'], cec['late_load_unload_cycles']) == (16, 64, 64, 4)
        assert cec['original_control_cases'] == 28 and {2,3} <= set(cec['original_mismatch_vectors'])
        assert cec['guard_page_after_bytes'] == 128 and not cec['hardware_tested'] and not cec['main_application_started']
        ddc = sdk['ddc_transport']
        assert (ddc['vectors'],ddc['direct_cases'],ddc['late_cases'],ddc['late_load_unload_cycles']) == (22,88,88,4)
        assert ddc['original_control_cases'] == 72 and {4,9,15,18,19} <= set(ddc['original_mismatch_vectors'])
        assert ddc['original_zero_length_guard_returncode'] in (-11,139) and ddc['guard_page_after_requested_bytes']
        assert ddc['sdk_poll_delay_us'] == 1200 and ddc['native_poll_delay_us'] == 2000
        assert not ddc['hardware_tested'] and not ddc['main_application_started']
        edid = sdk['edid_acquisition']
        assert (edid['vectors'],edid['direct_cases'],edid['late_cases'],edid['actual_sdk_task_cases']) == (18,72,72,24)
        assert edid['late_load_unload_cycles'] == 4 and edid['original_control_cases'] == 36
        assert edid['original_hdmi_misclassified_vectors'] == [2,4] and edid['original_checksum_accepted_vectors'] == [7,8]
        assert edid['original_partial_publication_observed'] and edid['maximum_blocks'] == 255
        assert not edid['hardware_tested'] and not edid['main_application_started']
        dvi = sdk['dvi_initialization']
        assert (dvi['vectors'], dvi['direct_cases'], dvi['late_cases'], dvi['actual_sdk_hdmi_entry_cases']) == (42,168,168,40)
        assert dvi['late_load_unload_cycles'] == 4 and dvi['original_control_cases'] == 172
        assert dvi['original_rgb_overwrite_vector'] == 35 and dvi['original_false_ready_vectors'] == [29,30]
        assert len(dvi['unchanged_success_vectors']) == 33 and not dvi['copy_relocations']
        assert not dvi['hardware_tested'] and not dvi['main_application_started']
        hpd = sdk['hotplug_lifecycle']
        assert (hpd['scenarios'], hpd['steps_per_scenario'], hpd['direct_task_ticks'], hpd['late_task_ticks']) == (4,7,112,112)
        assert hpd['original_control_ticks'] == 112 and hpd['lost_edge_failure_scenarios'] == [0,1,2,3]
        assert hpd['late_load_unload_cycles'] == 4 and not hpd['copy_relocations']
        assert not hpd['hardware_tested'] and not hpd['main_application_started']
        ri = sdk['hdcp_ri_wait']
        assert (ri['vectors'],ri['modes'],ri['direct_cases'],ri['late_cases'],ri['actual_sdk_task_ticks']) == (13,2,208,208,208)
        assert ri['original_control_cases'] == 208 and ri['original_unbounded_escape_vector'] == 6
        assert ri['timeout_vectors'] == [5,6] and len(ri['unchanged_vector_modes_entries']) == 44
        assert ri['warmup_authentication_calls'] == 12 and ri['late_load_unload_cycles'] == 4
        assert not ri['copy_relocations'] and ri['poll_limit'] == ri['poll_delay_us'] == 1000
        assert ri['assembly_patch_verified'] and ri['external_branch_entries'] == []
        assert (ri['native_an_delay_us'],ri['sdk_an_delay_us']) == (1000000,10000)
        assert not ri['hardware_tested'] and not ri['main_application_started']
        auth = sdk['ddc_authentication']
        assert (auth['auth_fault_vectors'],auth['auth_direct_cases'],auth['auth_late_cases'],auth['auth_control_cases']) == (28,480,480,480)
        assert auth['periodic_ri_cases_in_each_probe'] == 32
        assert (auth['write_vectors'],auth['write_direct_cases'],auth['write_late_cases'],auth['write_control_cases']) == (21,84,84,76)
        assert auth['late_load_unload_cycles'] == 4 and auth['warmup_authentication_calls'] == 12
        assert auth['assembly_patch_verified'] and auth['guard_page_inputs'] and auth['read_only_inputs']
        assert not auth['hardware_tested'] and not auth['main_application_started']
        if profile == 'vendor':
            assert hashlib.sha256(entries['usr/lib/libcnc-hdmi-compat.so'][1]).hexdigest() == sdk['compatibility_object_sha256'], 'Embedded VIC object differs from the object tested with the SDK loader'
            assert sdk_patch == sdk['sdk_mode_data_patch'], 'SDK HDMI patch differs from the tested copy'
    hdmi_tests['status'] = 'PASS on current source' if hdmi_current else 'stale report; rerun test-hdmi'

video_sdk_tests = {'status': 'not run'}
video_sdk_path = root / 'runtime/reports/video-sdk.json'
if video_sdk_path.exists():
    video_sdk_tests = json.loads(video_sdk_path.read_text())
    assert (video_sdk_tests['cases'], video_sdk_tests['corrected_error_cases'],
            video_sdk_tests['unchanged_success_and_control_cases']) == (576, 192, 96)
    assert video_sdk_tests['load_unload_cycles_per_library'] == 4
    assert video_sdk_tests['rejected_unreviewed_inputs'] == 7
    assert not video_sdk_tests['hardware_tested'] and not video_sdk_tests['main_application_started']
    video_sdk_current = bool(video_sdk_tests['sources_sha256']) and all(
        (root / relative).is_file() and hashlib.sha256((root / relative).read_bytes()).hexdigest() == digest
        for relative, digest in video_sdk_tests['sources_sha256'].items())
    if video_sdk_current and profile == 'vendor':
        assert video_patch == video_sdk_tests['sdk_patch'], 'Embedded SDK video differs from the ARM-tested copy'
    video_sdk_tests['status'] = 'PASS on current source' if video_sdk_current else 'stale report; rerun test-video-sdk'

blit_sdk_tests = {'status': 'not run'}
blit_sdk_path = root / 'runtime/reports/blit-sdk.json'
if blit_sdk_path.exists():
    blit_sdk_tests = json.loads(blit_sdk_path.read_text())
    assert (blit_sdk_tests['cases'], blit_sdk_tests['fd_route_corrections'],
            blit_sdk_tests['unchanged_control_error_cases']) == (288, 80, 64)
    assert blit_sdk_tests['load_unload_cycles_per_library'] == 4
    assert blit_sdk_tests['rejected_unreviewed_inputs'] == 7
    assert not blit_sdk_tests['hardware_tested'] and not blit_sdk_tests['main_application_started']
    blit_sdk_current = bool(blit_sdk_tests['sources_sha256']) and all(
        (root / relative).is_file() and hashlib.sha256((root / relative).read_bytes()).hexdigest() == digest
        for relative, digest in blit_sdk_tests['sources_sha256'].items())
    if blit_sdk_current and profile == 'vendor':
        assert blit_patch == blit_sdk_tests['sdk_patch'], 'Embedded SDK DMA library differs from the ARM-tested copy'
    blit_sdk_tests['status'] = 'PASS on current source' if blit_sdk_current else 'stale report; rerun test-blit-sdk'

media_path = root / 'runtime/reports/media-kunit.json'
media_tests = {'status': 'not run'}
if media_path.exists():
    media_tests = json.loads(media_path.read_text())
    summary = media_tests['kunit_results']['misc']
    assert summary['passed'] >= 7 and summary['passed'] == summary['tests']
    assert not any(summary[name] for name in ('failed', 'crashed', 'skipped', 'errors'))
    media_current = media_tests['kernel'] == versions['kernel'] and all(hashlib.sha256(
        (root / relative).read_bytes()).hexdigest() == digest
        for relative, digest in media_tests['sources_sha256'].items())
    if media_current:
        groups = {group['name']: group for group in media_tests['kunit_results']['sub_groups']}
        for name, minimum in (('audio', 7), ('video', 9), ('xport', 8),
                              ('xport-lifetime', 3), ('xport-input', 21),
                              ('xport-dma', 37), ('xport-security', 7), ('xport-filter', 31)):
            assert groups['cnc1800l-media-' + name]['misc']['passed'] >= minimum, \
                'Current media report is missing required ' + name + ' cases'
        assert media_tests['dma_sdk_arm_reference']['scenarios'] == 19, 'Missing original ARM DMA comparison'
        assert media_tests['filter_sdk_control_reference']['vectors'] == 252, 'Missing SDK filter command comparison'
        payload_reference = media_tests['filter_payload_sdk_arm_reference']
        assert 'rejected_tuner_pinmux_preserves_registers_and_input_generation' in {
            case['name'] for case in groups['cnc1800l-media-xport-input']['test_cases'] if case['status'] == 'PASS'}
        assert (payload_reference['scenarios'], payload_reference['compatible'], payload_reference['corrected']) == (21, 17, 4), \
            'Missing original ARM filter payload comparison and explicit bug corrections'
    media_tests['status'] = 'PASS on current source' if media_current else 'stale report; rerun test-media'
build_provenance = None
if (output / 'source-provenance.json').exists():
    provenance_bytes = (output / 'source-provenance.json').read_bytes()
    assert entries['etc/dsm232-build.json'][1] == provenance_bytes, 'Build commit not embedded in initramfs'
    build_provenance = json.loads(provenance_bytes)
    build_provenance['kernel_config_sha256'] = hashlib.sha256((output / 'linux/.config').read_bytes()).hexdigest()
report = {
    'kernel_release': release,
    'build_provenance': build_provenance,
    'stage': 'full-driver forward port IN PROGRESS; compilation is not completion',
    'rootfs_profile': profile,
    'bootargs': bootargs,
    'compiled_paths': ['DT machine/UART/IRQ/timer', 'NAND exec_op and vendor ECC/OOB',
                       'GPIO/IRQ and retained character ABI', 'SDIO host and ath6kl',
                       'vendor display/framebuffer/audio/video/xport/blitter/HDMI code',
                       'shared standard I2C adapter and character/EEPROM ABI',
                       'SPI NOR with fixed SDK MTD numbering', 'shared USB EHCI/OHCI reset/ULPI',
                       'smartcard/front panel/watchdog/secure ID', 'optional CN100 Ethernet module (DT disabled)',
                       'source security mailbox/key/DMA-channel driver and SDK ioctl ABI',
                       'optional banked PCMCIA CI module (DT disabled)'],
    'remaining_integration': ['video native DT boot, physical firmware/reset/DMA quiescence and live IRQ/mode behavior',
                              'blitter physical FIFO/reset/DMA quiescence, noncoherent cache attributes and rendered pixels; SDK raw physical rendering addresses retain the trusted caller contract',
                              'Wi-Fi association and AP behavior', 'Ethernet hardware', 'PCMCIA/VGA hardware',
                              'physical filter bucket/pointer publication and transport stream validation',
                              'xport live-tuner/close-time hardware quiescence, physical MCU restart/stuck-live-mailbox recovery, DMA/IRQ and encrypted playback',
                              'generic kernel PC Card client mappings',
                              'security firmware/physical crypto DMA/IRQ', 'full vendor rootfs hardware boot',
                              'main GUI and game client startup', 'hardware validation'],
    'hdmi_control_mode': 'legacy libcstvout owns the transmitter; alternative kernel thread is opt-in',
    'userspace_hdmi_compatibility': hdmi_compatibility,
    'userspace_video_compatibility': video_compatibility,
    'userspace_blit_compatibility': blit_compatibility,
    'video_sdk_tests': video_sdk_tests,
    'blit_sdk_tests': blit_sdk_tests,
    'main_app_startup_confirmed': False,
    'initramfs_format': initramfs_format,
    'initramfs_uncompressed_bytes': len(cpio),
    'embedded_files_and_symlinks_verified': verified_files,
    'fits_legacy_nand_read_length': len(image) <= 0x18e0000,
    'legacy_nand_read_length': 0x18e0000,
    'legacy_nand_read_margin_bytes': 0x18e0000 - len(image),
    'security_software_tests': security_tests,
    'pcmcia_software_tests': pcmcia_test,
    'storage_software_tests': storage_tests,
    'storage_kernel_tests': storage_kernel_tests,
    'sdio_kernel_tests': sdio_tests,
    'watchdog_kernel_tests': watchdog_tests,
    'timer_kernel_tests': timer_tests,
    'usb_kernel_tests': usb_tests,
    'sci_kernel_tests': sci_tests,
    'i2c_kernel_tests': i2c_tests,
    'hdmi_kernel_tests': hdmi_tests,
    'irq_kernel_tests': irq_tests,
    'gpio_kernel_tests': gpio_tests,
    'pinmux_kernel_tests': pinmux_tests,
    'pinctrl_kernel_tests': pinctrl_tests,
    'clock_kernel_tests': clock_tests,
    'tve_output_previous_caller': tve_power_before,
    'audio_control_kernel_tests': audio_control_tests,
    'video_control_kernel_tests': video_control_tests,
    'blit_kernel_tests': blit_tests,
    'display_kernel_tests': display_tests,
    'media_kernel_tests': media_tests,
    'wifi_runtime_tests': wifi_tests,
    'wifi_arm_command_tests': wifi_arm_command_tests,
    'wifi_arm_ping_tests': wifi_arm_ping_tests,
    'wifi_arm_dhcp_tests': wifi_arm_dhcp_tests,
    'wifi_arm_gateway_tests': wifi_arm_gateway_tests,
    'wifi_arm_factory_tests': wifi_arm_factory_tests,
    'spi_nor_kernel_tests': spi_tests,
    'dw_spi_memory_source_patch': spi_mem_patch,
    'wifi_arm_channel_tests': wifi_arm_channel_tests,
    'wifi_virtual_radio_tests': wifi_channel_sim_tests,
    'wifi_real_daemon_control_tests': wifi_real_tests,
    'wifi_real_ap_config_tests': wifi_real_ap_tests,
    'wifi_bmi_kernel_tests': wifi_bmi_tests,
    'wifi_scan_kernel_tests': wifi_scan_tests,
    'ath6kl_upload_source_patch': ath6kl_upload_patch,
    'ath6kl_scan_source_patch': ath6kl_scan_patch,
    'embedded_sdk_media_firmware': media_firmware,
    'retained_sdk_hid_options': vendor_input,
    'system_ram_bytes': ram_size,
    'network_diagnostics': {'enabled': False},
    'usb_media_player': usb_media,
    'serial_diagnostics': {'enabled':True,'terminal':'ttyS0','interactive':True,
        'supervisor':'static BusyBox init; respawn session on the real tty',
        'startup_mode': requested_mode,
        'sources_sha256':{str(p.relative_to(root)):hashlib.sha256(p.read_bytes()).hexdigest()
                           for p in [root/'modern/init', *(root/'modern/runtime'/(name+'.sh')
                                                         for name in supervisor_scripts)]}},
    'hardware_boot': 'NOT TESTED',
    'packaging_checks': ['embedded BusyBox and init script', 'console device 5:1', 'U-Boot header/payload CRCs'],
    'compiler': subprocess.check_output(['arm-linux-gnueabi-gcc', '--version']).decode().splitlines()[0],
    'sources': versions,
    'port_sources_sha256': {
        str(p.relative_to(root / 'modern/overlay')): hashlib.sha256(
            (source_tree / p.relative_to(root / 'modern/overlay')).read_bytes()).hexdigest()
        for p in (root / 'modern/overlay').rglob('*') if p.is_file()
    },
    'sha256': {name: hashlib.sha256((output / name).read_bytes()).hexdigest() for name in ('zImage', 'dsm232.dtb', 'zImage-dtb', 'uImage')},
}
(output / 'verification.json').write_text(json.dumps(report, indent=2) + '\n')
print(json.dumps(report, indent=2))
