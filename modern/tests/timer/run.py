#!/usr/bin/env python3
"""CNC timer with real clock ownership and IRQ APIs; no host tick replacement."""
from pathlib import Path
import hashlib
import json
import os
import re
import shutil
import subprocess
import sys

root = Path('/work')
version = json.loads((root / 'modern/versions.json').read_text())['kernel']
kernel = root / 'kernel' / ('linux-' + version)
tests = root / 'modern/tests/timer'
output = root / 'runtime/timer-kunit'
output.mkdir(parents=True, exist_ok=True)
report = root / 'runtime/reports/timer-kunit.json'
before = os.environ.get('TIMER_BASELINE') == '1'
if not before:
    report.unlink(missing_ok=True)
relative = 'drivers/clocksource/timer-cnc1800l.c'
dts = 'arch/arm/boot/dts/celestial/cnc1800l-dsm232.dts'
for name in (relative, dts):
    assert (root / 'modern/overlay' / name).read_bytes() == (kernel / name).read_bytes(), name
source = (kernel / relative).read_text()
if before:
    source = (root / 'runtime/timer-before/production.c').read_text()
    assert hashlib.sha256(source.encode()).hexdigest() == 'f667c20c634b0caae7510c4980fb3f834823f10015cf37ab6df55c7e658469cb'
body = re.sub(r'(?m)^#include[^\n]*\n', '', source)
body = re.sub(r'(?m)^TIMER_OF_DECLARE[^\n]*\n', '', body).replace('__init ', '')
if before:
    body = 'static bool cnc_timer_registered;\n' + body
(kernel / 'lib/kunit/cnc-timer-body.h').write_text(body)
(kernel / 'lib/kunit/cnc-timer-mode.h').write_text('#define CNC_TIMER_BASELINE 1\n' if before else '')

def function(source, signature):
    start = source.index(signature)
    return source[start:source.index('\n}', start) + 3]

core = kernel / 'kernel/time/clockevents.c'
source = core.read_text()
events = ''.join(function(source, name) for name in (
    'static u64 cev_delta2ns(', 'static void clockevents_config(',
    'void clockevents_config_and_register('))
events = re.sub(r'\b(cev_delta2ns|clockevents_config|clockevents_config_and_register)\b', r'model_\1', events)
(kernel / 'lib/kunit/cnc-timer-event-config.h').write_text(events)
vendor_root = root / 'modern/vendor-original'
names = ('arch/arm/mach-celestial/cnc1800l_time.c',
         'arch/arm/mach-celestial/include/mach/time.h',
         'arch/arm/mach-celestial/include/mach/cnc1800l.h')
manifest = {e['path']:e['sha256'] for e in json.loads((root / 'modern/vendor-source-manifest.json').read_text())['files']}
for name in names:
    assert hashlib.sha256((vendor_root / name).read_bytes()).hexdigest() == manifest[name]
source = (vendor_root / names[0]).read_text()
header = (vendor_root / names[1]).read_text()
constants = (vendor_root / names[2]).read_text()
sdk = '\n'.join(line for line in header.splitlines() if re.match(r'#define (?:APB_TIMER_|TIMER_)', line)) + '\n'
sdk += '\n'.join(line for line in constants.splitlines() if re.match(r'#define (?:PCLK_FREQ|TIMER_CLK)\s', line)) + '\n'
sdk += 'typedef u64 cycle_t;\nstatic struct clocksource sdk_clksrc = {.shift=27};\n'
sdk += ''.join(function(source, name) for name in (
    'static cycle_t cs_clksrc_read(', 'static int\ncs_clkevt_next_event(',
    'static void setup_apb_clk_src_timer('))
sdk = re.sub(r'\b(cs_clksrc_read|cs_clkevt_next_event|setup_apb_clk_src_timer)\b', r'sdk_\1', sdk)
sdk = re.sub(r'\bcs_clksrc\b', 'sdk_clksrc', sdk)
sdk = re.sub(r'\bclocksource_register\b', 'sdk_clocksource_register', sdk)
(kernel / 'lib/kunit/cnc-timer-sdk.h').write_text(sdk)
text = (kernel / dts).read_text()
for name, rate in (('timer_clock', 94500000), ('apb_clock', 47250000)):
    block = re.search(name + r':[^\{]+\{([^}]+)\}', text).group(1)
    assert re.search(r'clock-frequency\s*=\s*<' + str(rate) + '>;', block)
block = re.search(r'timer@80270000\s*\{([^}]+)\}', text).group(1)
assert re.search(r'reg\s*=\s*<0x80270000 0x100>,\s*<0x801e2000 0x100>;', block)
assert 'clocks = <&timer_clock>, <&apb_clock>;' in block and 'interrupts = <4>;' in block
shutil.copy2(tests / 'test.c', kernel / 'lib/kunit/cnc-timer-test.c')
shutil.copy2(tests / 'Kconfig', kernel / 'lib/kunit/Kconfig.cnc-timer')
for name, rule in (('lib/kunit/Kconfig', '\nsource "lib/kunit/Kconfig.cnc-timer"\n'),
                   ('lib/kunit/Makefile', '\nobj-$(CONFIG_CNC_TIMER_KUNIT_TEST) += cnc-timer-test.o\n')):
    p = kernel / name
    if rule not in p.read_text(): p.write_text(p.read_text() + rule)
run = subprocess.run(['python3', 'tools/testing/kunit/kunit.py', 'run', '--arch=um',
    '--kunitconfig=' + str(tests / 'kunitconfig'), '--build_dir=' + str(output),
    '--jobs=' + os.environ.get('KERNEL_JOBS', '2'), '--timeout=60',
    '--json=' + str(output / 'results.json'),
    'cnc1800l-timer.zero_delta_rejects_without_register_access' if before else 'cnc1800l-timer*'], cwd=kernel)
results = json.loads((output / 'results.json').read_text())
summary = results['misc']
if before:
    assert run.returncode and summary['tests'] == summary['failed'] == 1
    assert not any(summary[n] for n in ('passed', 'crashed', 'skipped', 'errors'))
    archive = root / 'runtime/timer-before'
    for name in ('linux', '.config', 'test.log', 'results.json'):
        shutil.copy2(output / name, archive / name)
    for name in ('cnc-timer-body.h', 'cnc-timer-mode.h', 'cnc-timer-test.c'):
        shutil.copy2(kernel / 'lib/kunit' / name, archive / name)
    evidence = {'scope':'exact prior-port driver, only zero-delta case; early IRQ injection disabled to isolate this failure from the old NULL-handler defect',
                'kernel':version, 'hardware_tested':False,
                'files_sha256':{p.name:hashlib.sha256(p.read_bytes()).hexdigest() for p in archive.iterdir() if p.is_file() and p.name != 'evidence.json'},
                'kunit_results':results}
    (archive / 'evidence.json').write_text(json.dumps(evidence, indent=2) + '\n')
    print('EXPECTED FAILURE: original port accepts a zero timer threshold')
    sys.exit(0)
run.check_returncode()
assert summary['passed'] == summary['tests'] and summary['passed'] >= 8
assert not any(summary[n] for n in ('failed', 'crashed', 'skipped', 'errors'))
log = (output / 'test.log').read_text()
assert not any(n in log for n in ('WARNING:', 'BUG:', 'Oops:', 'Kernel panic'))
assert re.findall(r'SDK timer oneshot traces: (\d+)', log) == ['64']
assert re.findall(r'SDK timer stable counter samples: (\d+)', log) == ['256']
config = (output / '.config').read_text()
assert all('CONFIG_' + n + '=y\n' in config for n in ('COMMON_CLK', 'PROVE_LOCKING', 'DEBUG_ATOMIC_SLEEP'))
sources = [root / 'modern/versions.json', core] + [vendor_root / name for name in names]
for name in (relative, dts): sources += [root / 'modern/overlay' / name, kernel / name]
sources += [p for p in tests.iterdir() if p.is_file()]
for directory in ('drivers/clk', 'kernel/irq', 'kernel/time'):
    sources += [p for p in (kernel / directory).iterdir() if p.suffix in ('.c', '.h')]
sources += [kernel / name for name in ('include/linux/clk.h', 'include/linux/clk-provider.h',
    'include/linux/clocksource.h', 'include/linux/clockchips.h', 'include/linux/irqdomain.h')]
record = {'kernel':version, 'hardware_tested':False, 'main_application_started':False,
    'sdk_oneshot_traces':64, 'sdk_stable_counter_samples':256, 'initialization_failure_stages':13,
    'event_rate':94500000, 'source_rate':47250000,
    'kernel_lock_checks':{'PROVE_LOCKING':True, 'DEBUG_ATOMIC_SLEEP':True},
    'scope':'complete CNC timer initializer/event/IRQ/counter callbacks; real Linux common-clock prepare/enable/reference ownership, IRQ domain/request/dispatch/free, clockevent state transitions and actual current-kernel event-configuration math; manifest-checked SDK C setup, oneshot and counter callbacks. MMIO/counter motion, OF lookups and global clocksource/sched-clock/clockevent publication are fixtures so UML timekeeping is never replaced. No native DT boot, physical frequencies/tick delivery, timer accuracy or application startup proof',
    'test_kernel_sha256':hashlib.sha256((output / 'linux').read_bytes()).hexdigest(),
    'test_config_sha256':hashlib.sha256((output / '.config').read_bytes()).hexdigest(),
    'raw_kernel_log_sha256':hashlib.sha256((output / 'test.log').read_bytes()).hexdigest(),
    'sources_sha256':{str(p.relative_to(root)):hashlib.sha256(p.read_bytes()).hexdigest() for p in sorted(set(sources))},
    'kunit_results':results}
report.parent.mkdir(parents=True, exist_ok=True)
report.write_text(json.dumps(record, indent=2) + '\n')
print('PASS: CNC timer clocks/IRQ/register integration:', summary)
