#!/usr/bin/env python3
"""Check allocation and probe-table errors in exact pinned ath6kl sources."""
from pathlib import Path
import hashlib
import json
import sys

RELATIVE = 'drivers/net/wireless/ath/ath6kl/cfg80211.c'
ORIGINAL_SHA256 = {
    '7.3':'da792f27ab85d37990ff069462b65784765e9e1eabe9d6bd33b4dbfdcf96df10',
    '6.18.59':'9f2989df10bc78c4a8ee09d387e50da3ccdc09bde824acfecfc4ac3d09bf3aa7',
}
# Exact, reversible anchors. Other local edits are rejected and never overwritten.
REPLACEMENTS = (
    ('\tu8 i, j, index_to_add, ssid_found = false;\n\tstruct ath6kl_cfg80211_match_probe_ssid',
     '\tu8 i, j, index_to_add, ssid_found = false;\n\tint ret;\n\tstruct ath6kl_cfg80211_match_probe_ssid'),
    ('\t\tath6kl_wmi_probedssid_cmd(ar->wmi, vif->fw_vif_idx, i,\n\t\t\t\t\t  ssid_list[i].flag,\n\t\t\t\t\t  ssid_list[i].ssid.ssid_len,\n\t\t\t\t\t  ssid_list[i].ssid.ssid);',
     '\t\tret = ath6kl_wmi_probedssid_cmd(ar->wmi, vif->fw_vif_idx, i,\n\t\t\t\t\t      ssid_list[i].flag,\n\t\t\t\t\t      ssid_list[i].ssid.ssid_len,\n\t\t\t\t\t      ssid_list[i].ssid.ssid);\n\t\tif (ret)\n\t\t\treturn ret;'),
    ('\t\tath6kl_wmi_probedssid_cmd(ar->wmi, vif->fw_vif_idx, i,\n\t\t\t\t\t  DISABLE_SSID_FLAG, 0, NULL);',
     '\t\tret = ath6kl_wmi_probedssid_cmd(ar->wmi, vif->fw_vif_idx, i,\n\t\t\t\t\t      DISABLE_SSID_FLAG, 0, NULL);\n\t\tif (ret)\n\t\t\treturn ret;'),
    ('\t\t\tath6kl_warn("failed to set scan channels, scan all channels");\n\t\t\tn_channels = 0;',
     '\t\t\tath6kl_warn("failed to allocate scan channels\\n");\n\t\t\treturn -ENOMEM;'),
)

def patch_bytes(original, version):
    assert hashlib.sha256(original).hexdigest() == ORIGINAL_SHA256[version], 'Unreviewed ath6kl cfg80211.c'
    result = original.decode()
    for old, new in REPLACEMENTS:
        assert result.count(old) == 1, 'Unexpected ath6kl scan call site'
        result = result.replace(old,new)
    result = result.encode()
    return result, {'kernel':version,'path':RELATIVE,'original_sha256':ORIGINAL_SHA256[version],
        'patched_sha256':hashlib.sha256(result).hexdigest(),
        'patcher_sha256':hashlib.sha256(Path(__file__).read_bytes()).hexdigest(),
        'checked_probe_results':2,'channel_allocation_error': 'ENOMEM',
        'scope':'propagate active/disabled probe-SSID table WMI errors and return ENOMEM on failed channel-list allocation instead of widening to an all-channel scan; other source, firmware and ABI unchanged'}

def expected(current,version):
    if hashlib.sha256(current).hexdigest() == ORIGINAL_SHA256[version]: return patch_bytes(current,version)
    restored = current.decode()
    for old,new in reversed(REPLACEMENTS):
        assert restored.count(new)==1,'Unknown or locally edited ath6kl scan source'
        restored=restored.replace(new,old)
    patched,record=patch_bytes(restored.encode(),version)
    assert current==patched,'Unexpected ath6kl scan bytes'
    return patched,record

def original(current,version):
    patched,record=expected(current,version)
    restored=patched.decode()
    for old,new in reversed(REPLACEMENTS): restored=restored.replace(new,old)
    assert hashlib.sha256(restored.encode()).hexdigest()==ORIGINAL_SHA256[version]
    return restored.encode()

def prepare(tree,version):
    path=Path(tree)/RELATIVE
    current=path.read_bytes();patched,record=expected(current,version)
    if current!=patched:path.write_bytes(patched)
    (Path(tree)/'.dsm232-ath6kl-scan.json').write_text(json.dumps(record,indent=2)+'\n')
    return record

def verify(tree,version):
    current=(Path(tree)/RELATIVE).read_bytes();patched,record=expected(current,version)
    assert current==patched,'ath6kl scan error patch missing'
    assert record==json.loads((Path(tree)/'.dsm232-ath6kl-scan.json').read_text()),'Stale scan patch provenance'
    return record

if __name__=='__main__':print(json.dumps(prepare(sys.argv[1],sys.argv[2]),indent=2))
