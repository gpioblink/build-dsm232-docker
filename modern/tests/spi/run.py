#!/usr/bin/env python3
"""Complete DW core with real SPI-mem, SPI NOR and MTD in Linux UML."""
from pathlib import Path
import hashlib
import json
import os
import re
import runpy
import shutil
import subprocess
import sys

root=Path('/work')
version=json.loads((root/'modern/versions.json').read_text())['kernel']
kernel=root/'kernel'/('linux-'+version)
tests=root/'modern/tests/spi'
baseline='--baseline' in sys.argv
name='spi-before' if baseline else 'spi-kunit'
output=root/'runtime'/name;output.mkdir(parents=True,exist_ok=True)
report=root/'runtime/reports'/(name+'.json');report.unlink(missing_ok=True)
os.environ.setdefault('TMPDIR','/tmp')
patcher=root/'modern/patches/dw-spi-mem.py'
patch=runpy.run_path(str(patcher))
provenance=patch['verify'](kernel,version)
current=(kernel/patch['RELATIVE']).read_bytes()
source=patch['original'](current,version) if baseline else current
(output/'spi-dw-reference.c').write_bytes(source)
body=re.sub(r'(?m)^#include[^\n]*\n','',source.decode())
(kernel/'lib/kunit/cnc-spi-body.h').write_text(body)
test_body=(tests/'test.c').read_text()
if baseline:test_body='#define CNC_SPI_BASELINE\n'+test_body
(kernel/'lib/kunit/cnc-spi-test.c').write_text(test_body)
mmio=(kernel/'drivers/spi/spi-dw-mmio.c').read_text()
start=mmio.index('static int dw_spi_cnc1800l_init(')
end=mmio.index('static int dw_spi_hssi_init(',start)
(kernel/'lib/kunit/cnc-spi-mmio-glue.h').write_text(mmio[start:end])
shutil.copy2(tests/'Kconfig',kernel/'lib/kunit/Kconfig.cnc-spi')
for relative,rule in (('lib/kunit/Kconfig','\nsource "lib/kunit/Kconfig.cnc-spi"\n'),
                      ('lib/kunit/Makefile','\nobj-$(CONFIG_CNC_SPI_KUNIT_TEST) += cnc-spi-test.o\n')):
 path=kernel/relative
 if rule not in path.read_text():path.write_text(path.read_text()+rule)
(output/'results.json').unlink(missing_ok=True)
(output/'test.log').unlink(missing_ok=True)
result=subprocess.run(['python3','tools/testing/kunit/kunit.py','run','--arch=um',
 '--kunitconfig='+str(tests/'kunitconfig'),'--build_dir='+str(output),
 '--jobs='+os.environ.get('KERNEL_JOBS','2'),'--timeout=60',
 '--json='+str(output/'results.json'),'cnc1800l-spi*'],cwd=kernel)
assert (output/'results.json').is_file(), 'SPI KUnit build/run produced no fresh results'
results=json.loads((output/'results.json').read_text());summary=results['misc']
expected=13 if baseline else 14
assert summary['tests']==expected and not any(summary[k] for k in ('errors','crashed','skipped')),summary
if baseline:
 assert result.returncode!=0 and summary['failed']==4 and summary['passed']==9,summary
 assert {case['name'] for group in results['sub_groups'] for case in group['test_cases'] if case['status']=='FAIL'}=={'tx_timeout','rx_timeout','invalid_tx_level','invalid_rx_level'}
else:
 assert result.returncode==0 and summary['passed']==14 and not summary['failed'],summary
log=(output/'test.log').read_text()
assert not any(text in log for text in ('WARNING:','BUG:','Oops:','Kernel panic')),log[-4000:]
config=(output/'.config').read_text()
for flag in ('SPI','SPI_MASTER','SPI_MEM','MTD','MTD_SPI_NOR','PROVE_LOCKING','DEBUG_ATOMIC_SLEEP'):
 assert 'CONFIG_'+flag+'=y\n' in config,flag
assert 'CONFIG_SPI_DW=y\n' not in config and 'CONFIG_SPI_DW=m\n' not in config
sources=[root/'modern/versions.json',patcher,kernel/patch['RELATIVE']]
sources+=[p for p in tests.iterdir() if p.is_file()]
for directory in ('drivers/spi','drivers/mtd','include/linux/spi','include/linux/mtd'):
 sources+=[p for p in (kernel/directory).rglob('*') if p.is_file() and (p.suffix in ('.c','.h') or p.name in ('Makefile','Kconfig'))]
sources+=[root/'modern/overlay/arch/arm/boot/dts/celestial/cnc1800l-dsm232.dts']
record={'kernel':version,'baseline':baseline,'hardware_tested':False,'main_application_started':False,
 'physical_spi_transfers_tested':False,'cnc_halfword_autodetect_and_nor_tested':not baseline,'native_fifo_depth_fixture':32,'replicated_32bit_read_negative_control':not baseline,'spi_nor_source_patch':provenance,
 'kernel_lock_checks':{'PROVE_LOCKING':True,'DEBUG_ATOMIC_SLEEP':True},
 'scope':'entire pinned DW SPI core including native-CS mem_ops and controller registration/removal, with actual Linux SPI bus, SPI-mem execution/locking, automatic SPI NOR JEDEC detection, partitioned MTD read/program/4-KiB erase. The additional CNC case uses the exact production MMIO glue body and real automatic FIFO-depth probing on the observed replicated-halfword bus model; the old 32-bit access computes depth zero while native halfword access discovers 32 and executes JEDEC/NOR binding, MTD read and timeout recovery. MMIO/FIFO/CS/status/NOR responses, the configured 94.5-MHz source and IRQ chip are explicit fixtures, as is the selected DW buffer allocation failure. Real successful allocations, monotonic timekeeping/deadlines, IRQ descriptor/request/free, runtime-PM accounting, SPI/NOR binding and MTD APIs execute. The parent is powered via actual PM APIs without physical power callbacks. The register model does not establish native MMIO timing, electrical SPI, DMA, physical NOR geometry/content, DT platform probing, board boot or G-cluster startup. Original unbounded loops have a 100-ms fixture escape solely to avoid hanging the baseline test kernel; patched timeout cases must not reach it. Error recovery is controller/FIFO recovery, not flash write atomicity',
 'kunit_results':results,
 'sources_sha256':{str(p.relative_to(root)):hashlib.sha256(p.read_bytes()).hexdigest() for p in sorted(set(sources))},
 'evidence_sha256':{str(p.relative_to(root)):hashlib.sha256(p.read_bytes()).hexdigest() for p in
                    (output/'spi-dw-reference.c',output/'results.json',output/'test.log',output/'.config',output/'linux')}}
report.parent.mkdir(parents=True,exist_ok=True);report.write_text(json.dumps(record,indent=2)+'\n')
print('PASS: SPI original negative control' if baseline else 'PASS: complete DW SPI/NOR/MTD integration',summary)
