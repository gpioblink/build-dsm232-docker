#!/bin/bash
set -euo pipefail
destination=$1
mkdir -p "$(dirname "$destination")"
generated=$(mktemp -d)
trap 'rm -rf "$generated"' EXIT
# Compile the exact pure conversion function tested in the native driver,
# rather than maintaining a second implementation of its mode IDs.
python3 - "$generated/cnc-sdk-change-mode.h" <<'PY'
from pathlib import Path
import sys
source = Path('/work/modern/overlay/drivers/celestial/hdmi/SiITX.c').read_text()
start = source.index('void ChangeInitVideoMode(')
body = source[start:source.index('\n}', start) + 3]
body = body.replace('void ChangeInitVideoMode(', 'static void cnc_sdk_change_mode(siiTXParameter *state, ', 1)
Path(sys.argv[1]).write_text(body.replace('siiTX.', 'state->'))
PY
python3 - "$generated/cnc-sdk-dvi-init.h" <<'PY'
from pathlib import Path
import sys
source=Path('/work/modern/overlay/drivers/celestial/hdmi/SiITX.c').read_text()
start=source.index('void siiTX_DVI_Init(')
body=source[start:source.index('\n}',start)+3]
body=body.replace('void siiTX_DVI_Init( void )',
    'static void cnc_sdk_dvi_init(siiTXParameter *state, BYTE *auth, const struct cnc_hdmi_dvi_ops *io)')
body=body.replace('siiTX.','state->').replace('DownStreamAuthState','*auth')
for name,member in [('siiTXHardwareReset','reset'),('hlWriteByte_8BA','write_byte'),
    ('siiTXSetToHDMIMode','hdmi_mode'),('siiTXWakeUp','wake'),('siiTX_SW_Reset','soft_reset'),
    ('siiTXDEconfig','de_config'),('siiTXSetVideoPath','video_path'),('siiTX_TMDS_Setup','tmds_setup'),
    ('siiInitDVIInterruptMasks','interrupts')]:
    body=body.replace(name+'(', 'io->'+member+'(').replace(name+' (','io->'+member+' (')
body=body.replace('mdelay(50);','io->sleep_us(50000);')
Path(sys.argv[1]).write_text(body)
PY
python3 - "$generated/cnc-sdk-ri-match.h" <<'PY'
from pathlib import Path
import sys
source=Path('/work/modern/overlay/drivers/celestial/hdmi/SiITXHDCP.c').read_text()
start=source.index('void AreR0sMatch(')
body=source[start:source.index('\n}',start)+3]
body=body.replace('void AreR0sMatch( BYTE * Match )',
    'static void cnc_sdk_ri_match(const struct cnc_hdmi_ri_ops *io, BYTE * Match)')
for name,member in [('MDDCBlockReadHDCPRX','read_rx'),('siiReadBlockHDMI','read_block'),
    ('siiTXSendCP_Packet','send_cp'),('siiTXSetEncryption','encryption'),('RiCheckInterruptMask','interrupts')]:
    body=body.replace(name+'(', 'io->'+member+'(')
Path(sys.argv[1]).write_text(body.replace('EDID_ERROR','*io->error'))
PY
python3 - "$generated/cnc-sdk-sha.h" <<'PY'
from pathlib import Path
import re,sys
source=Path('/work/modern/overlay/drivers/celestial/hdmi/SiITXHDCP.c').read_text()
signatures=('static BYTE GetFIFOSize(', 'static void SHAInit(', 'static void LEndianBEndianConvert(', 'static void StoreKSVBytes(',
    'static BYTE GetKSVList(', 'static void SHSTransform(', 'static BYTE GetByteBStatusMX(',
    'static BYTE GetBStatusMX(', 'static BYTE PlacePadBitCounter(', 'static void PlaceBitCounter(',
    'static BOOL CompareVi(', 'BYTE SHAHandler(')
context={'GetFIFOSize','StoreKSVBytes','GetKSVList','GetByteBStatusMX','GetBStatusMX','CompareVi','SHAHandler'}
functions=[]
for signature in signatures:
    start=source.index(signature);body=source[start:source.index('\n}',start)+3]
    declaration,code=body.split('{',1)
    name=re.search(r'\b(\w+)\s*\(',declaration)[1]
    if name in context:
        declaration=re.sub(r'\(\s*void\s*\)', '(const struct cnc_hdmi_sha_ops *io)', declaration) if name in {'GetFIFOSize','SHAHandler'} else declaration.replace('(', '(const struct cnc_hdmi_sha_ops *io, ',1)
    if name=='SHAHandler':declaration='static '+declaration
    for called in context:
        code=re.sub(r'\b'+called+r'\s*\(\s*\)',called+'(io)',code) if called in {'GetFIFOSize','SHAHandler'} else re.sub(r'\b'+called+r'\s*\(',called+'(io, ',code)
    for called,member in [('MDDCBlockReadHDCPRX','read_rx'),('MDDCInitReadBlockFromFIFO','begin'),
        ('MDDCTakeBlockFromFIFO','take'),('CompleteFIFORead','finish'),('siiTXHDCP_CheckHPDChanged','hpd'),
        ('siiTXSendCP_Packet','send_cp'),('siiTXSetEncryption','encryption'),('RiCheckInterruptMask','interrupts')]:
        code=re.sub(r'\b'+called+r'\s*\(', 'io->'+member+'(',code)
    code=re.sub(r'\bEDID_ERROR\b','*io->error',code)
    code=re.sub(r'\bDownStreamAuthState\b','*io->state',code)
    code=re.sub(r'\bMX_TX\b','io->mx',code)
    code=re.sub(r'\bKSV_BUF\b','io->cache',code)
    functions.append(declaration+'{'+code)
body=''.join(functions)
for signature in signatures:
    name=re.search(r'\b(\w+)\s*\(',signature)[1]
    body=re.sub(r'\b'+name+r'\b','cnc_sdk_sha_'+name,body)
Path(sys.argv[1]).write_text(body)
PY
python3 - "$generated/cnc-sdk-repeater.h" <<'PY'
from pathlib import Path
import re,sys
hdcp=Path('/work/modern/overlay/drivers/celestial/hdmi/SiITXHDCP.c').read_text()
tx=Path('/work/modern/overlay/drivers/celestial/hdmi/SiITX.c').read_text()
signatures=[(hdcp,'void siiTXHDCP_RetryAuthentication('),(tx,'BYTE CheckFIFOReady('),
    (tx,'BYTE CheckEXCEEDED('),(hdcp,'int si_hdmi_tx_hdcp_get_downstream_info(')]
names=[re.search(r'\b(\w+)\s*\(',signature)[1] for source,signature in signatures]
functions=[]
for source,signature in signatures:
    start=source.index(signature);body=source[start:source.index('\n}',start)+3]
    declaration,code=body.split('{',1)
    declaration=re.sub(r'\(\s*void\s*\)','(const struct cnc_hdmi_repeater_ops *io)',declaration) if 'receiver_id_list' not in declaration else declaration.replace('(', '(const struct cnc_hdmi_repeater_ops *io, ',1)
    code=re.sub(r'\bsiiTXHDCP_RetryAuthentication\s*\(\s*\)','siiTXHDCP_RetryAuthentication(io)',code)
    for name,member in [('MDDCBlockReadHDCPRX','read_rx'),('siiTXSendCP_Packet','send_cp'),
        ('siiTXSetEncryption','encryption'),('RiCheckInterruptMask','interrupts')]:
        code=re.sub(r'\b'+name+r'\s*\(', 'io->'+member+'(',code)
    for name,member in [('DownStreamAuthState','state'),('AssertedDSAuthPart2','asserted'),
        ('TimeOutForDSAuthPart2','timeout'),('EDID_ERROR','error')]:
        code=re.sub(r'\b'+name+r'\b','*io->'+member,code)
    code=re.sub(r'\bBKSV_DATA\b','io->bksv',code);code=re.sub(r'\bKSV_BUF\b','io->cache',code)
    functions.append('static '+declaration+'{'+code)
body=''.join(functions)
for name in names:body=re.sub(r'\b'+name+r'\b','cnc_sdk_repeater_'+name,body)
Path(sys.argv[1]).write_text(body)
PY
arm-linux-gnueabi-gcc -march=armv6 -mfloat-abi=soft -marm -Os -fPIC \
    -shared -nostdlib -Wall -Wextra -Werror -I"$generated" \
    -Wl,--hash-style=both -Wl,--build-id=none \
    -Wl,--version-script=/work/modern/runtime/hdmi-vic.exports \
    -Wl,-soname,libcnc-hdmi-compat.so \
    /work/modern/runtime/hdmi-vic-compat.c \
    -Wl,-rpath-link=/work/runtime/vendor-rootfs/lib \
    /work/runtime/vendor-rootfs/lib/libdl.so.2 -o "$destination"
python3 - "$destination" <<'PY'
from pathlib import Path
import hashlib,json,sys
root = Path('/work')
paths = [root / 'modern/runtime' / name for name in (
    'build-hdmi-compat.sh', 'hdmi-vic.exports', 'hdmi-vic-compat.c')]
paths += [root / 'modern/overlay/drivers/celestial/hdmi' / name for name in (
    'cnc-hdmi-vic.h', 'SiITX.c', 'SiITX.h', 'SiIVRTables.c', 'SiIVRTables.h',
    'TypeDefs.h', 'hdmi_global.h', 'SiIIIC.h', 'cnc-hdmi-cec-edid.h', 'cnc-hdmi-ddc.h', 'SiITXHDCP.h', 'SiITXHDCP.c', 'cnc-hdmi-auth.h', 'cnc-hdmi-edid.h', 'cnc-hdmi-dvi.h', 'SiITXDefs.h')]
paths += [root / 'runtime/vendor-rootfs/usr/lib/libcstvout.so',
          root / 'runtime/vendor-rootfs/lib/libdl.so.2']
binary = Path(sys.argv[1])
record = {'sources_sha256': {str(p.relative_to(root)): hashlib.sha256(p.read_bytes()).hexdigest() for p in paths},
          'binary_sha256': hashlib.sha256(binary.read_bytes()).hexdigest()}
Path(str(binary) + '.json').write_text(json.dumps(record, indent=2) + '\n')
PY
