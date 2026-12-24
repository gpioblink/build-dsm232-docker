#!/usr/bin/env python3
"""Fix firmware upload in the exact pinned ath6kl sources.

The entire original or reviewed patched file must match. Firmware bytes and
the BMI command layout stay intact.
"""
from pathlib import Path
import hashlib
import json
import sys

RELATIVE = 'drivers/net/wireless/ath/ath6kl/init.c'
ORIGINAL_SHA256 = {
    '7.3': '2dace7b7a46cc6486caa9a5b989f34788cce1e7c795aadc134fde5b2fea087b0',
    '6.18.59': '1ce09e6e250a1b19edb69c54cbaf156e2bfe39495eb56a6264d824965c69905d',
}
REPLACEMENTS = (
    ('\t\tath6kl_bmi_write_hi32(ar, hi_board_ext_data_config, param);',
     '\t\tret = ath6kl_bmi_write_hi32(ar, hi_board_ext_data_config, param);\n'
     '\t\tif (ret)\n\t\t\treturn ret;'),
    ('\tath6kl_bmi_write_hi32(ar, hi_board_data_initialized, param);\n\n\treturn ret;',
     '\treturn ath6kl_bmi_write_hi32(ar, hi_board_data_initialized, param);'),
    ('\tath6kl_bmi_execute(ar, ar->hw.app_start_override_addr, &param);\n\n\treturn ret;',
     '\treturn ath6kl_bmi_execute(ar, ar->hw.app_start_override_addr, &param);'),
    ('\t\tath6kl_bmi_set_app_start(ar, address);',
     '\t\tret = ath6kl_bmi_set_app_start(ar, address);'),
    ('\tath6kl_bmi_write_hi32(ar, hi_dset_list_head, address);\n\n\treturn 0;',
     '\treturn ath6kl_bmi_write_hi32(ar, hi_dset_list_head, address);'),
)
DSM232_AP = (
    ('#include <linux/moduleparam.h>\n',
     '#include <linux/moduleparam.h>\nstatic bool dsm232_ap_boot = true;\n'
     'module_param(dsm232_ap_boot, bool, 0600);\n'),
    ('\tparam |= fw_submode << HI_OPTION_FW_SUBMODE_SHIFT;',
     '\t/* DSM-232 uses one AP/STA interface, never a concurrent P2P device. */\n'
     '\tif (ar->vif_max == 1 && !ar->p2p &&\n'
     '\t    device_property_read_bool(ar->dev, "dlink,preserve-otp-board-data")) {\n'
     '\t\tparam &= ~GENMASK(HI_OPTION_FW_SUBMODE_SHIFT + HI_OPTION_FW_SUBMODE_BITS - 1,\n'
     '\t\t\t\t  HI_OPTION_FW_SUBMODE_SHIFT);\n'
     '\t\tfw_submode = HI_OPTION_FW_SUBMODE_NONE;\n'
     '\t\tif (dsm232_ap_boot) {\n'
     '\t\t\tparam &= ~GENMASK(HI_OPTION_FW_MODE_SHIFT + HI_OPTION_FW_MODE_BITS - 1,\n'
     '\t\t\t\t\t  HI_OPTION_FW_MODE_SHIFT);\n'
     '\t\t\tparam |= HI_OPTION_FW_MODE_AP << HI_OPTION_FW_MODE_SHIFT;\n'
     '\t\t}\n'
     '\t}\n'
     '\tparam |= fw_submode << HI_OPTION_FW_SUBMODE_SHIFT;'),
)
DSM232_OTP_REPLACEMENTS = (
    ('#include <linux/of.h>\n',
     '#include <linux/of.h>\n#include <linux/property.h>\n'),
    ('\tbool from_hw = false;\n\tint ret;\n\n\tif (ar->fw_otp == NULL)\n\t\treturn 0;',
     '\tbool preserve_board_data, from_hw = false;\n'
     '\tint ret;\n\n'
     '\tpreserve_board_data =\n'
     '\t\tdevice_property_read_bool(ar->dev, "dlink,preserve-otp-board-data");\n'
     '\tif (preserve_board_data &&\n'
     '\t    (ar->hif_type != ATH6KL_HIF_TYPE_SDIO ||\n'
     '\t     ar->target_type != TARGET_TYPE_AR6003 ||\n'
     '\t     ar->version.target_ver != AR6003_HW_2_1_1_VERSION ||\n'
     '\t     ar->fw_api != 3 || !ar->fw_otp || ar->fw_otp_len != 3998)) {\n'
     '\t\tath6kl_err("OTP board-data preservation requires DSM-232 AR6003 API3 firmware\\n");\n'
     '\t\treturn -EINVAL;\n'
     '\t}\n\n'
     '\tif (ar->fw_otp == NULL)\n\t\treturn 0;'),
    ('\tparam = 0;\n\treturn ath6kl_bmi_execute',
     '\t/* OLCA32 OTP bits 0 and 1 keep the staged MAC and regulatory data. */\n'
     '\tparam = preserve_board_data ? (BIT(0) | BIT(1)) : 0;\n'
     '\treturn ath6kl_bmi_execute'),
)


def replace(source, replacements):
    result = source.decode()
    for old, new in replacements:
        assert result.count(old) == 1, 'Unreviewed ath6kl upload call site'
        result = result.replace(old, new)
    return result.encode()


def patch_bytes(original, version):
    assert hashlib.sha256(original).hexdigest() == ORIGINAL_SHA256[version], 'Unreviewed ath6kl init.c'
    result = replace(original, REPLACEMENTS)
    if version == '7.3':
        result = replace(result, DSM232_OTP_REPLACEMENTS + DSM232_AP)
    record = {'kernel': version, 'path': RELATIVE,
              'original_sha256': ORIGINAL_SHA256[version],
              'patched_sha256': hashlib.sha256(result).hexdigest(),
              'patcher_sha256': hashlib.sha256(Path(__file__).read_bytes()).hexdigest(),
              'checked_results': 5,
              'functions': ['ath6kl_upload_board_file', 'ath6kl_upload_otp',
                            'ath6kl_upload_firmware', 'ath6kl_upload_patch'],
              'scope': 'return failed board-extension/base initialization, OTP execute, app-start and dataset-head BMI results'}
    if version == '7.3':
        record['dsm232_otp_board_data'] = {'property': 'dlink,preserve-otp-board-data',
                                          'target': 'SDIO AR6003 HW2.1.1 API3',
                                          'otp_bytes': 3998,
                                          'execute_parameter': 3}
    return result, record


def expected(current, version):
    if hashlib.sha256(current).hexdigest() == ORIGINAL_SHA256[version]:
        return patch_bytes(current, version)
    if version == '7.3' and b'DSM-232 uses one AP/STA' in current:
        current = replace(current, ((new, old) for old, new in DSM232_AP))
    # A prepared source tree may still carry the original error-propagation patch.
    if version == '7.3' and b'"dlink,preserve-otp-board-data"' in current:
        current = replace(current, ((new, old) for old, new in reversed(DSM232_OTP_REPLACEMENTS)))
    restored = replace(current, ((new, old) for old, new in reversed(REPLACEMENTS)))
    assert current == replace(restored, REPLACEMENTS), 'Unexpected ath6kl source bytes'
    return patch_bytes(restored, version)


def prepare(tree, version):
    path = Path(tree) / RELATIVE
    current = path.read_bytes()
    patched, record = expected(current, version)
    if current != patched:
        path.write_bytes(patched)
    (Path(tree) / '.dsm232-ath6kl-upload.json').write_text(json.dumps(record, indent=2) + '\n')
    return record


def verify(tree, version):
    current = (Path(tree) / RELATIVE).read_bytes()
    patched, record = expected(current, version)
    assert current == patched, 'ath6kl upload error patch has not been applied'
    assert record == json.loads((Path(tree) / '.dsm232-ath6kl-upload.json').read_text()), 'Stale ath6kl patch provenance'
    return record


if __name__ == '__main__':
    print(json.dumps(prepare(sys.argv[1], sys.argv[2]), indent=2))
