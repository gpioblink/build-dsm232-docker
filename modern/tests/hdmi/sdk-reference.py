"""SDK ARM execution and actual glibc binding of shared native mode code/data."""
from pathlib import Path
import hashlib
import importlib.util
import io
import json
import runpy
import shutil
import struct
import subprocess
import tempfile
from elftools.elf.elffile import ELFFile


def prepare(root, tests):
    output = root / 'runtime/hdmi-sdk-reference'
    output.mkdir(parents=True, exist_ok=True)
    compat = output / 'libcnc-hdmi-compat.so'
    subprocess.run(['bash', str(root / 'modern/runtime/build-hdmi-compat.sh'), str(compat)], check=True)
    elf = ELFFile(io.BytesIO(compat.read_bytes()))
    symbols = [s for s in elf.get_section_by_name('.dynsym').iter_symbols()
               if s.name and s['st_shndx'] != 'SHN_UNDEF']
    defined = {s.name: s for s in symbols}
    assert set(defined) == {'VICTables', 'VModeTables', 'ChangeInitVideoMode', 'Parse861CEC', 'BlockRead_MDDC', 'BlockReadEDID', 'EDIDProcessing', 'siiTX_DVI_Init', 'siiTXTaskHandler', 'BlockWrite_MDDC', 'AreR0sMatch', 'MDDCInitReadBlockFromFIFO', 'MDDCTakeBlockFromFIFO', 'SHAHandler', 'siiTXHDCP_AuthenticationPart1', 'CheckFIFOReady', 'CheckEXCEEDED', 'si_hdmi_tx_hdcp_get_downstream_info', 'siiTXHDCP_GetAuthenticationPart2WDTime'}
    undefined = [s for s in elf.get_section_by_name('.dynsym').iter_symbols()
                 if s.name and s['st_shndx'] == 'SHN_UNDEF']
    assert {(s.name, s['st_info']['bind']) for s in undefined} == {
        ('siiTX', 'STB_WEAK'), ('PictureAspectRatio', 'STB_WEAK'),
        ('EDID_Data', 'STB_WEAK'), ('SI_CecGetDevicePA', 'STB_WEAK'), ('SI_CecSetDevicePA', 'STB_WEAK'),
        ('EDID_ERROR', 'STB_WEAK'), ('TmpD', 'STB_WEAK'), ('hlReadByte_8BA', 'STB_WEAK'), ('hlWriteByte_8BA', 'STB_WEAK'),
        ('siiReadBlockHDMI', 'STB_WEAK'), ('siiWriteBlockHDMI', 'STB_WEAK'), ('siiTXSendCP_Packet', 'STB_WEAK'),
        ('siiTXSetEncryption', 'STB_WEAK'), ('usleep', 'STB_WEAK'),
        ('EDID_Raw_Data', 'STB_WEAK'), ('EDID_Raw_Data_Length', 'STB_WEAK'), ('malloc', 'STB_WEAK'), ('free', 'STB_WEAK'),
        ('DownStreamAuthState', 'STB_WEAK'), ('siiTXHardwareReset', 'STB_WEAK'),
        ('siiTXSetToHDMIMode', 'STB_WEAK'), ('siiTXWakeUp', 'STB_WEAK'), ('siiTX_SW_Reset', 'STB_WEAK'),
        ('siiTXDEconfig', 'STB_WEAK'), ('siiTXSetVideoPath', 'STB_WEAK'),
        ('siiTX_TMDS_Setup', 'STB_WEAK'), ('siiInitDVIInterruptMasks', 'STB_WEAK'),
        ('MDDCBlockReadHDCPRX', 'STB_WEAK'), ('RiCheckInterruptMask', 'STB_WEAK'),
        ('dladdr', 'STB_GLOBAL'), ('dlclose', 'STB_GLOBAL'),
        ('dlopen', 'STB_GLOBAL'), ('dlsym', 'STB_GLOBAL'), ('memset', 'STB_GLOBAL'), ('memcpy', 'STB_GLOBAL'), ('gettimeofday', 'STB_WEAK')}
    symbol = defined['VICTables']
    assert symbol['st_size'] == 100
    section = elf.get_section(symbol['st_shndx'])
    offset = symbol['st_value'] - section['sh_addr']
    values = section.data()[offset:offset + 100]
    assert len(values) == 100 and values[43:] == bytes(57)
    assert [t.needed for t in elf.get_section_by_name('.dynamic').iter_tags()
            if t.entry.d_tag == 'DT_NEEDED'] == ['libdl.so.2']
    def symbol_bytes(binary, name):
        symbol = next(s for s in binary.get_section_by_name('.dynsym').iter_symbols() if s.name == name)
        section = binary.get_section(symbol['st_shndx'])
        offset = symbol['st_value'] - section['sh_addr']
        return section.data()[offset:offset + symbol['st_size']]
    table = symbol_bytes(elf, 'VModeTables')
    assert len(table) == 4000
    module_path = tests / 'sdk-oracle.py'
    spec = importlib.util.spec_from_file_location('hdmi_sdk_oracle', module_path)
    module = importlib.util.module_from_spec(spec); spec.loader.exec_module(module)
    original = root / 'runtime/vendor-rootfs/usr/lib/libcstvout.so'
    evidence = module.collect(original, values)
    assert table[:3920] == symbol_bytes(ELFFile(io.BytesIO(original.read_bytes())), 'VModeTables')
    patcher = runpy.run_path(str(root / 'modern/runtime/prepare-hdmi.py'))
    patched = output / 'libcstvout.so'
    patch_record = patcher['prepare'](original, patched)
    assert len(patch_record['data_changed_file_offsets']) == 10
    assert len(patch_record['worker_code_changed_file_offsets']) == 18
    assert len(patch_record['ri_code_changed_file_offsets']) == 93
    assert len(patch_record['code_changed_file_offsets']) == 129
    probe = output / 'sdk-avi-probe'
    mode_probe = output / 'sdk-mode-probe'
    sdkroot = root / 'runtime/vendor-rootfs'
    for source, binary in (('sdk-avi-probe.c', probe), ('sdk-mode-probe.c', mode_probe)):
      subprocess.run(['arm-linux-gnueabi-gcc', '-march=armv6', '-mfloat-abi=soft', '-marm', '-Os',
                    '-ffreestanding', '-fno-builtin', '-fno-stack-protector', '-fno-pie', '-no-pie',
                    '-nostdlib', '-Wl,-e,_start', '-Wl,-E', '-Wl,--build-id=none',
                    '-Wl,--dynamic-linker=/lib/ld-linux.so.3',
                    '-Wl,--unresolved-symbols=ignore-in-shared-libs',
                    '-L' + str(sdkroot / 'usr/lib'), '-L' + str(sdkroot / 'lib'),
                    '-Wl,-rpath-link=' + str(sdkroot / 'usr/lib') + ':' + str(sdkroot / 'lib'),
                    str(tests / source), '-Wl,--no-as-needed', '-lcstvout',
                    '-l:libpthread.so.0', '-l:libm.so.6', '-l:libdl.so.2',
                    '-l:libc.so.6', '-l:libgcc_s.so.1', '-o', str(binary)], check=True)
    def check_modes(data, modified):
        maps = list(evidence['mode_calls'])
        if modified:
            for mode, pair in {13: (29,1), 21: (20,2), 22: (21,2), 23: (22,2)}.items():
                maps[mode] = pair
        cursor = 0
        for output_id in range(2):
          for repeat in range(2):
           for failure in range(2):
            for mode in range(29):
                record = struct.unpack_from('<11I', data, cursor); cursor += 44
                assert record[:4] == (output_id, repeat, failure, mode)
                called = not output_id and not repeat and not failure and maps[mode] is not None
                pair = tuple(maps[mode]) if called else (0xffffffff, 0xffffffff)
                expected = ((0xffffffff if failure and not repeat else 0), int(called), *pair,
                            0 if repeat else 1 if failure else 2,
                            2 if failure and not repeat else 0, 0)
                assert record[4:] == expected, ('SetMode', modified, record, expected)
        for mode in range(31):
            mode_id = struct.unpack_from('<I', data, cursor)[0]; cursor += 4
            state = data[cursor:cursor+16]; cursor += 16
            registers = data[cursor:cursor+256]; cursor += 256
            invalid = struct.unpack_from('<I', data, cursor)[0]; cursor += 4
            avi = data[cursor:cursor+13]; cursor += 13
            assert mode_id == mode and not invalid
            original_mode = mode if mode < 29 else 0
            index, video_type, _, replication = evidence['change_modes'][original_mode]
            if modified:
                index = {20:98,21:99,22:74,29:26}.get(mode, index)
                if mode == 29: replication = 0
            expected_state = bytearray([0xa5] * 16)
            expected_state[5] = 0
            expected_state[0], expected_state[1], expected_state[3] = index, video_type, replication
            assert state == expected_state, ('ChangeInitVideoMode', modified, mode, state.hex(), expected_state.hex())
            row = table[index*40:(index+1)*40]
            tag = row[4]
            hstart, vstart, width, height = struct.unpack_from('<4H', row, 12)
            expected_registers = bytearray([0xa5] * 256)
            expected_registers[0x32] = hstart & 255
            expected_registers[0x33] = ((hstart >> 8) & 3) | (((~tag) & 3) << 4)
            expected_registers[0x34] = vstart & 255
            struct.pack_into('<H', expected_registers, 0x36, width)
            struct.pack_into('<H', expected_registers, 0x38, height >> 1 if tag & 4 else height)
            assert registers == expected_registers, ('UpdateTX_DE', modified, mode)
            expected_avi = bytearray.fromhex(evidence['replacement_avi' if modified else 'original_avi'][index])
            expected_avi[4] = replication
            if 20 <= mode <= 22: expected_avi[1] &= ~0x30
            assert avi == expected_avi, ('AVI aspect NONE', modified, mode, avi.hex(), expected_avi.hex())
        assert cursor == len(data), (cursor, len(data))
    with tempfile.TemporaryDirectory() as temporary:
        jail = Path(temporary) / 'root'
        shutil.copytree(sdkroot, jail, symlinks=True)
        shutil.copy2(shutil.which('qemu-arm-static'), jail / 'qemu-arm-static')
        shutil.copy2(probe, jail / 'sdk-avi-probe')
        shutil.copy2(mode_probe, jail / 'sdk-mode-probe')
        shutil.copy2(compat, jail / 'usr/lib/libcnc-hdmi-compat.so')
        for preload, key in ((False, 'original_avi'), (True, 'replacement_avi')):
            command = ['chroot', str(jail), '/qemu-arm-static', '-cpu', 'arm1176',
                       '-E', 'LD_LIBRARY_PATH=/usr/lib:/lib', '-E', 'LD_BIND_NOW=1']
            if preload: command += ['-E', 'LD_PRELOAD=/usr/lib/libcnc-hdmi-compat.so']
            if preload: shutil.copy2(patched, jail / 'usr/lib/libcstvout.so')
            result = subprocess.run(command + ['/sdk-avi-probe'], capture_output=True, timeout=20)
            assert result.returncode == 0, (result.returncode, result.stderr.decode(errors='replace'))
            expected = b''.join(bytes.fromhex(frame) for frame in evidence[key])
            assert result.stdout == expected, (key, len(result.stdout), len(expected), result.stderr)
            assert not result.stderr, result.stderr
            mode_result = subprocess.run(command + ['/sdk-mode-probe'], capture_output=True, timeout=20)
            assert mode_result.returncode == 0, (mode_result.returncode, mode_result.stderr.decode(errors='replace'))
            assert not mode_result.stderr, mode_result.stderr
            (output / ('patched' if preload else 'original')).with_suffix('.modes').write_bytes(mode_result.stdout)
            check_modes(mode_result.stdout, preload)
        result = subprocess.run(command + ['-E', 'LD_DEBUG=files', '/bin/busybox', 'true'], capture_output=True, timeout=20)
        assert result.returncode == 0 and not result.stdout, result
        assert b'libcnc-hdmi-compat.so' in result.stderr and b'generating link map' in result.stderr
        assert b'libcstvout.so' not in result.stderr, result.stderr
        (output / 'preload-without-sdk.log').write_bytes(result.stderr)
    late_reference, late_paths = runpy.run_path(str(tests / 'sdk-late-reference.py'))['run'](
        root, tests, output, compat, evidence)
    boot_reference, boot_paths = runpy.run_path(str(tests / 'sdk-boot-reference.py'))['run'](
        root, tests, output, compat, original, patched, evidence)
    cec_reference, cec_paths = runpy.run_path(str(tests / 'sdk-cec-reference.py'))['run'](
        root, tests, output, compat)
    ddc_reference, ddc_header, ddc_paths = runpy.run_path(str(tests / 'sdk-ddc-reference.py'))['run'](
        root, tests, output, compat)
    (root / 'kernel' / ('linux-'+json.loads((root/'modern/versions.json').read_text())['kernel']) /
        'lib/kunit/cnc-hdmi-ddc-sdk.h').write_text(ddc_header)
    edid_reference, edid_header, edid_paths = runpy.run_path(str(tests / 'sdk-edid-reference.py'))['run'](
        root, tests, output, compat)
    (root / 'kernel' / ('linux-'+json.loads((root/'modern/versions.json').read_text())['kernel']) /
        'lib/kunit/cnc-hdmi-edid-sdk.h').write_text(edid_header)
    dvi_reference, dvi_header, dvi_paths = runpy.run_path(str(tests / 'sdk-dvi-reference.py'))['run'](
        root, tests, output, compat)
    (root / 'kernel' / ('linux-'+json.loads((root/'modern/versions.json').read_text())['kernel']) /
        'lib/kunit/cnc-hdmi-dvi-sdk.h').write_text(dvi_header)
    hotplug_reference, hotplug_paths = runpy.run_path(str(tests / 'sdk-hotplug-reference.py'))['run'](
        root, tests, output, compat)
    ri_reference, ri_header, ri_paths = runpy.run_path(str(tests / 'sdk-ri-reference.py'))['run'](
        root, tests, output, compat, patched, patch_record)
    (root / 'kernel' / ('linux-'+json.loads((root/'modern/versions.json').read_text())['kernel']) /
        'lib/kunit/cnc-hdmi-ri-sdk.h').write_text(ri_header)
    ddc_auth_reference, ddc_auth_header, ddc_auth_paths = runpy.run_path(str(tests / 'sdk-ddc-auth-reference.py'))['run'](
        root, tests, output, compat, patched, patch_record)
    (root / 'kernel' / ('linux-'+json.loads((root/'modern/versions.json').read_text())['kernel']) /
        'lib/kunit/cnc-hdmi-ddc-auth-sdk.h').write_text(ddc_auth_header)
    evidence['ddc_authentication'] = ddc_auth_reference
    sha_reference, sha_header, sha_paths = runpy.run_path(str(tests / 'sdk-sha-reference.py'))['run'](
        root, tests, output, compat, patched)
    kunit = root / 'kernel' / ('linux-'+json.loads((root/'modern/versions.json').read_text())['kernel']) / 'lib/kunit'
    (kunit / 'cnc-hdmi-sha-sdk.h').write_text(sha_header)
    shutil.copy2(output / 'sha-vectors.h', kunit / 'sha-vectors.h')
    evidence['repeater_sha'] = sha_reference
    repeater_reference, repeater_header, repeater_paths = runpy.run_path(str(tests / 'sdk-repeater-reference.py'))['run'](
        root, tests, output, compat, patched)
    (kunit / 'cnc-hdmi-repeater-sdk.h').write_text(repeater_header)
    shutil.copy2(output / 'repeater-vectors.h', kunit / 'repeater-vectors.h')
    evidence['repeater_state'] = repeater_reference
    evidence['qemu_loader_cases'] = 200
    evidence['qemu_mode_cases'] = 526
    evidence['sdk_mode_data_patch'] = patch_record
    evidence['qemu_loader_scope'] = 'actual SDK glibc 2.11.1 loader and unchanged SDK AVI/SetMode/DE instructions; shared native mode conversion/table interposition, ten private data-byte corrections six worker initialization instructions and a guarded bounded-Ri polling region; fixtures capture ioctl/replies and TX register/packet access; no hardware or application startup proof'
    evidence['compatibility_object_sha256'] = hashlib.sha256(compat.read_bytes()).hexdigest()
    evidence['probe_sha256'] = hashlib.sha256(probe.read_bytes()).hexdigest()
    evidence['mode_probe_sha256'] = hashlib.sha256(mode_probe.read_bytes()).hexdigest()
    evidence['preload_without_sdk_verified'] = True
    evidence['late_sdk_loading'] = late_reference
    evidence['worker_initialization'] = boot_reference
    evidence['cec_parser'] = cec_reference
    evidence['ddc_transport'] = ddc_reference
    evidence['edid_acquisition'] = edid_reference
    evidence['dvi_initialization'] = dvi_reference
    evidence['hotplug_lifecycle'] = hotplug_reference
    evidence['hdcp_ri_wait'] = ri_reference
    evidence['qemu'] = subprocess.check_output(['qemu-arm-static', '--version'], text=True).splitlines()[0]
    (output / 'evidence.json').write_text(json.dumps(evidence, indent=2) + '\n')
    # The KUnit test also consumes these actual ARM-mode conversion results.
    calls = evidence['mode_calls']
    entries = ',\n'.join('{%d,%d}' % tuple(row) if row is not None else '{-1,-1}' for row in calls)
    header = 'static const int sdk_tvout_hdmi[29][2] = {\n' + entries + '\n};\n'
    header += 'static const unsigned char sdk_change_modes[29][4] = {\n' + ',\n'.join(
        '{' + ','.join(str(value) for value in row) + '}' for row in evidence['change_modes']) + '\n};\n'
    header += 'static const unsigned char sdk_vic_reference[100] = {' + ','.join(str(v) for v in values) + '};\n'
    paths = [original, compat, Path(str(compat) + '.json'), probe, mode_probe, patched, output / 'evidence.json',
             root / 'modern/runtime/build-hdmi-compat.sh', root / 'modern/runtime/hdmi-vic-compat.c',
             root / 'modern/runtime/hdmi-vic.exports', root / 'modern/runtime/prepare-hdmi.py',
             root / 'runtime/vendor-rootfs/lib/ld-2.11.1.so', root / 'runtime/vendor-rootfs/lib/libdl.so.2',
             output / 'original.modes', output / 'patched.modes',
             output / 'preload-without-sdk.log']
    paths += late_paths + boot_paths + cec_paths + ddc_paths + edid_paths + dvi_paths + hotplug_paths + ri_paths + ddc_auth_paths + sha_paths + repeater_paths
    return evidence, header, paths
