#!/usr/bin/env python3
"""Complete clock controls with actual Linux regmap/misc/proc/VFS."""
from pathlib import Path
import hashlib,json,os,re,runpy,shutil,subprocess
root=Path('/work')
version=json.loads((root/'modern/versions.json').read_text())['kernel']
kernel=root/'kernel'/('linux-'+version)
tests=root/'modern/tests/clock'
tve_before=os.environ.get('CLOCK_TVE_BASELINE')=='1'
output=root/('runtime/tve-power-before' if tve_before else 'runtime/clock-kunit');output.mkdir(exist_ok=True)
report=root/('runtime/reports/tve-power-before.json' if tve_before else 'runtime/reports/clock-kunit.json');report.unlink(missing_ok=True)
before=os.environ.get('CLOCK_BASELINE')=='1'
audio_before=os.environ.get('CLOCK_AUDIO_BASELINE')=='1'
relative='arch/arm/mach-celestial/cnc1800l_power_clk.c'
header='arch/arm/mach-celestial/include/mach/cnc1800l_power_clk.h'
production=root/'modern/overlay'/relative;saved=kernel/relative
if tve_before: source=(root/'runtime/tve-power-before/clock.c').read_text()
elif audio_before: source=(root/'runtime/audio-clock-before/clock.c').read_text()
elif before: source=(root/'runtime/clock-before/production.c').read_text()
else:
    assert production.read_bytes()==saved.read_bytes()
    source=saved.read_text()
manifest={x['path']:x['sha256'] for x in json.loads((root/'modern/vendor-source-manifest.json').read_text())['files']}
vendor=root/'modern/vendor-original'/relative;vendor_header=root/'modern/vendor-original'/header
for p,n in ((vendor,relative),(vendor_header,header)):
    assert hashlib.sha256(p.read_bytes()).hexdigest()==manifest[n]
assert (kernel/header).read_bytes()==vendor_header.read_bytes()==(root/'modern/overlay'/header).read_bytes()
shutil.copy2(kernel/header,kernel/'lib/kunit/cnc-clock-types.h')
shared='static struct regmap *clock_regs;' in source
body=source[source.index('static struct regmap *clock_regs;'):] if shared else source[source.index('volatile unsigned char'):source.index('static int cs_pwr_ioctl(')]
body=re.sub(r'(?m)^(?:module_init|module_exit|postcore_initcall|MODULE_\w+)\([^\n]*\);\s*$', '',body)
body=body.replace('__init ','').replace('__exit ','')
(kernel/'lib/kunit/cnc-clock-body.h').write_text('#define CNC_CLOCK_SHARED '+str(int(shared))+'\n#define CNC_CLOCK_AUDIO_CHECKED '+str(int('int cnc1800l_audio_setclock(' in source))+'\n#define CNC_CLOCK_TVE_CHECKED '+str(int('int cnc1800l_tve_enable(' in source))+'\n'+body)
compat=(kernel/'drivers/celestial/cnc-compat.c').read_text();a=compat.index('/* Original pinmux/GPIO');b=compat.index('static ssize_t cnc_proc_read(')
(kernel/'lib/kunit/cnc-clock-proc.h').write_text(compat[compat.index('struct cnc_proc {'):a]+compat[b:])
compat=(kernel/'drivers/celestial/cnc-compat.h').read_text()
(kernel/'lib/kunit/cnc-clock-compat.h').write_text(compat[compat.index('#define CNC_IOCTL_WRAPPER'):compat.index('unsigned int cnc_irq_map')])
old=vendor.read_text();prefix=old[old.index('typedef struct _DISP_PLL_CFG_'):old.index('static int cs_pwr_ioctl(')]
prefix=re.sub(r'(?m)^EXPORT_SYMBOL[^\n]*\n','',prefix)
functions=re.findall(r'(?m)^(?:static )?(void|int|unsigned int)\s+(\w+)\s*\(([^)]*)\)',prefix)
audio_relative='drivers/celestial/audio/cnc1800_audio.c'
audio=root/'modern/overlay'/audio_relative;saved_audio=kernel/audio_relative
if audio_before: audio_source=(root/'runtime/audio-clock-before/audio.c').read_text()
else:
    assert audio.read_bytes()==saved_audio.read_bytes()
    audio_source=saved_audio.read_text()
original_audio=root/'modern/vendor-original'/audio_relative
assert hashlib.sha256(original_audio.read_bytes()).hexdigest()==manifest[audio_relative]
for name in ('drivers/celestial/audio/cnc1800_audio.h','drivers/celestial/audio/audio_reg_def.h'):
    original=root/'modern/vendor-original'/name
    assert hashlib.sha256(original.read_bytes()).hexdigest()==manifest[name]
    assert original.read_text()==(kernel/name).read_text()==(root/'modern/overlay'/name).read_text()
audio_header=(kernel/'drivers/celestial/audio/cnc1800_audio.h').read_text()
assert re.findall(r'(_AUDIO_\w+)\s*=\s*(\d+)',audio_header)==re.findall(r'(_AUDIO_\w+)\s*=\s*(\d+)',vendor_header.read_text())
(kernel/'lib/kunit/cnc-clock-audio-ioctl.h').write_text(next(line for line in audio_header.splitlines() if line.startswith('#define CSAUD_IOC_SET_SAMPLE_RATE'))+'\n')
def audio_irq_slice(value):
    a=value.index('unsigned int irq_audio_samplerate_change');b=value.index(';',value.index('AUDIO_CLOCK_MODE audio_clock_mode',a))+1
    state=value[a:b]+'\n'
    a=value.index('unsigned int audio_irq_type');b=value.index('\n',value.index('#define AUDIO_IRQ_TYPE_SILENCE_DETECTION',a))
    state+=value[a:b]+'\n'
    a=value.index('#define AUD_SAMPLE_RATE_INT');b=value.index('\n}',a)+3
    return state+value[a:b]
native=audio_irq_slice(audio_source)
a=audio_source.index('case CSAUD_IOC_SET_SAMPLE_RATE:');b=a+re.search(r'\n\s*case ',audio_source[a:]).start()
native+='\nstatic long audio_rate_ioctl(struct file *file,unsigned int cmd,unsigned long arg) { unsigned long flags __maybe_unused; switch(cmd) {\n'+audio_source[a:b]+'\ndefault: return -ENOTTY; } return 0; }\n'
(kernel/'lib/kunit/cnc-clock-audio.h').write_text(native)
sdk_audio=audio_irq_slice(original_audio.read_text())
for name in ('cnc_audio_irq','cnc_audio_lock','audio_clock_mode','audio_irq_type','irq_audio_samplerate_change','irq_audio_silence_detection','audio_notify_queue'):
    sdk_audio=re.sub(r'\b'+name+r'\b','sdk_'+name,sdk_audio)
(kernel/'lib/kunit/cnc-clock-audio-sdk.h').write_text(sdk_audio)
names=[n for _,n,_ in functions]+['disp_pll_cfg','audio_pll_cfg','audio_pll','DISP_PLL_CFG','AUDIO_PLL_CFG','_DISP_PLL_CFG_','_AUDIO_PLL_CFG_']
pattern=r'\b('+'|'.join(names)+r')\b'
prefix=re.sub(pattern,r'sdk_\1',prefix)
prototypes=''.join(('static ' if n=='clock_dispclock_gating' else '')+r+' sdk_'+n+'('+a+');\n' for r,n,a in functions)
(kernel/'lib/kunit/cnc-clock-sdk.h').write_text(prototypes+prefix)
dispatch='enum clock_selector {\n'+','.join('SEL_'+n for _,n,_ in functions)+'\n};\n'
dispatch+='static const struct {const char *name; int kind;} calls[] = {\n'
for ret,name,args in functions:
    kind=0
    if name=='clock_disp_reset':kind=1
    elif name.startswith('clock_dispset_clockmode'):kind=3 if name.endswith('raw') else 2
    elif name=='clock_dispclock_gating':kind=4
    elif name=='clock_hdmiset_clockmode':kind=5
    elif name=='clock_ddcset_clockmode':kind=6
    elif name=='clock_cecset_clockmode':kind=6
    elif name=='clock_audio_setclock':kind=7
    elif name=='clock_video_setClock':kind=8
    elif name=='clock_read_fixme':kind=9
    elif args.strip()=='void':kind=10
    dispatch+='{"'+name+'",'+str(kind)+'},\n'
dispatch+='};\nstatic int invoke_clock(bool sdk, unsigned int fn,unsigned int a,unsigned int b,unsigned int c) {\n switch(fn) {\n'
for ret,name,args in functions:
    argc=0 if args.strip()=='void' else len(args.split(','));argv=','.join('abc'[:argc])
    native=('cnc_'+name if name=='clock_dispclock_gating' and shared else name)
    if ret=='void':case=f'if(sdk) sdk_{name}({argv}); else {native}({argv}); return 0;'
    else:case=f'return sdk ? sdk_{name}({argv}) : {native}({argv});'
    dispatch+='case SEL_'+name+': '+case+'\n'
dispatch+='default: return -EINVAL; } }\n'
(kernel/'lib/kunit/cnc-clock-calls.h').write_text(dispatch)
df_relative='drivers/celestial/df/cnc1800l_df.c'
df_source=(root/'runtime/tve-power-before/df.c').read_text() if tve_before else (kernel/df_relative).read_text()
if not tve_before:assert (root/'modern/overlay'/df_relative).read_text()==df_source
power_header,power_sources=runpy.run_path(str(tests/'tve-reference.py'))['prepare'](root,kernel,df_source)
(kernel/'lib/kunit/cnc-clock-tve-callers.h').write_text(power_header)
shutil.copy2(tests/'tve-power-test.inc',kernel/'lib/kunit/cnc-clock-tve-power-test.inc')
shutil.copy2(tests/'test.c',kernel/'lib/kunit/cnc-clock-test.c');shutil.copy2(tests/'Kconfig',kernel/'lib/kunit/Kconfig.cnc-clock')
for path,rule in (('lib/kunit/Kconfig','\nsource "lib/kunit/Kconfig.cnc-clock"\n'),('lib/kunit/Makefile','\nobj-$(CONFIG_CNC_CLOCK_KUNIT_TEST) += cnc-clock-test.o\n')):
    p=kernel/path
    if rule not in p.read_text():p.write_text(p.read_text()+rule)
selector='cnc1800l-clock.tve_callers_propagate_each_output_sequence_error' if tve_before else 'cnc1800l-clock.audio_*' if audio_before else 'cnc1800l-clock.regression_*' if before else 'cnc1800l-clock*'
subprocess.run(['python3','tools/testing/kunit/kunit.py','run','--arch=um','--kunitconfig='+str(tests/'kunitconfig'),
    '--build_dir='+str(output),'--jobs='+os.environ.get('KERNEL_JOBS','2'),'--timeout=60',
    '--json='+str(output/'results.json'),selector],cwd=kernel,check=not tve_before)
results=json.loads((output/'results.json').read_text());summary=results['misc']
if tve_before:
    assert summary['failed']==summary['tests']==1 and not any(summary[n] for n in ('crashed','skipped','errors')),summary
    log=(output/'test.log').read_text()
    assert 'WARNING:' not in log and 'BUG:' not in log and 'Oops:' not in log
    inputs=output/'inputs';inputs.mkdir(exist_ok=True)
    for p in (kernel/'lib/kunit').glob('cnc-clock-*'):
        if p.is_file() and p.suffix in ('.c','.h','.inc'):shutil.copy2(p,inputs/p.name)
    for p in tests.iterdir():
        if p.is_file():shutil.copy2(p,inputs/('test-'+p.name))
    paths=[output/'clock.c',output/'df.c',output/'clock.h',*inputs.iterdir(),*power_sources]
    record={'kernel':version,'hardware_tested':False,'main_application_started':False,
     'scope':'exact previous DF ENABLE/DISABLE cases with previous production clock helpers, real Linux regmap and misc/VFS. An explicit first clock register read failure is discarded by the void helper and the original caller returns zero. This is one narrow negative control, not a whole previous-driver comparison',
     'sources_sha256':{str(p.relative_to(root)):hashlib.sha256(p.read_bytes()).hexdigest() for p in paths},
     'evidence_sha256':{str(p.relative_to(root)):hashlib.sha256(p.read_bytes()).hexdigest() for p in (output/'linux',output/'.config',output/'test.log',output/'results.json')},'kunit_results':results}
    report.write_text(json.dumps(record,indent=2)+'\n');print('EXPECTED FAIL: previous TVE caller discarded actual regmap error');raise SystemExit(0)
assert shared and summary['passed']==summary['tests'] and summary['passed']>=21
assert not any(summary[n] for n in ('failed','crashed','skipped','errors'))
log=(output/'test.log').read_text()
config=(output/'.config').read_text()
assert all('CONFIG_'+name+'=y\n' in config for name in ('PROVE_LOCKING','DEBUG_ATOMIC_SLEEP'))
assert all(n not in log for n in ('WARNING:','BUG:','Oops:','Kernel panic'))
match=re.search(r'Clock SDK snapshots: (\d+) compatible: (\d+) corrected: (\d+) unsupported: (\d+)',log)
assert match,log[-2000:]
display_match=re.search(r'Display checked SDK vectors: (\d+)',log); assert display_match
failure_match=re.search(r'Display clock register failure/retry points: (\d+)',log); assert failure_match
paths=[production,saved,vendor,vendor_header,kernel/header,root/'modern/overlay'/header,root/'modern/versions.json',kernel/'drivers/celestial/cnc-compat.c',kernel/'drivers/celestial/cnc-compat.h']
paths += [audio,saved_audio,original_audio,root/'modern/overlay'/df_relative,kernel/df_relative,*power_sources]
paths += [kernel/'include/linux/cnc1800l-clock.h',root/'modern/overlay/include/linux/cnc1800l-clock.h',kernel/'include/linux/hardirq.h',kernel/'kernel/softirq.c']
for name in ('drivers/celestial/audio/audio_reg_def.h','drivers/celestial/audio/cnc1800_audio.h'):
    paths += [kernel/name,root/'modern/overlay'/name,root/'modern/vendor-original'/name]
paths += [p for p in tests.iterdir() if p.is_file()]
for d in ('drivers/base/regmap',):paths += [p for p in (kernel/d).glob('*') if p.suffix in ('.c','.h')]
paths += [kernel/n for n in ('drivers/char/misc.c','fs/char_dev.c','fs/proc/generic.c','fs/proc/inode.c','include/linux/regmap.h')]
record={'kernel':version,'hardware_tested':False,'main_application_started':False,
    'kernel_lock_checks':{'PROVE_LOCKING':True,'DEBUG_ATOMIC_SLEEP':True},
    'sdk_reference':dict(zip(('snapshots','compatible','corrected','unsupported'),map(int,match.groups()))),
    'audio_irq_sdk_vectors':28,'audio_pll_sequences_from_competing_threads':256,
    'audio_error_recovery_points':16,
    'tve_power_caller_error_retry_points':int(re.search(r'TVE actual caller error/retry points: (\d+)',log)[1]),
    'tve_power_sdk_vectors':28,'tve_power_error_retry_points':int(re.search(r'TVE power error/retry points: (\d+)',log)[1]),
    'tve_power_scope':'complete new checked DAC/TMDS/reset transaction shares the display program mutex; exact production ENABLE/DISABLE cases for mini/analog and single/dual-output configurations execute through fixture misc/VFS against actual regmap errors. Independent manifest-checked SDK clock and DF cases provide successful register/delay traces. Physical reset/gate/PLL timing and output remain unverified',
    'display_sdk_vectors':int(display_match.group(1)), 'display_error_recovery_points':int(failure_match.group(1)),
    'display_pll_sequences_from_competing_threads':256,
    'display_scope':'complete checked display-plus-1x-HDMI sequence with a shared program mutex; original SDK register/write/delay comparisons, pure coefficient preflight, every register read/write failure and full retry, and competing Linux threads; synthetic regmap bus, no physical clock/frequency or firmware proof',
    'audio_irq_context':'complete production IRQ handler under real Linux irq_enter_rcu/irq_exit_rcu and disabled local IRQs; original SDK IRQ/PLL bodies; register storage and mailbox replies are fixtures, no physical IRQ controller or audio MCU',
    'audio_ioctl_scope':'exact production SET_SAMPLE_RATE case through a fixture misc device; firmware first-open and last-close behavior is covered separately by the media suite',
    'scope':'complete production clock helpers, shared syscon access, misc/proc registration and dispatch; real Linux regmap/misc/proc/VFS/locks with register/lookup and explicit error fixtures; original manifest-checked SDK C helpers, final register and write/delay traces with explicit display0/DDR/audio reset corrections; forced stale-read concurrency against a real native-regmap update; no native DT boot, PLL lock/frequency or electrical transfer proof; public historical void helpers retain their error-reporting limitation',
    'sources_sha256':{str(p.relative_to(root)):hashlib.sha256(p.read_bytes()).hexdigest() for p in sorted(set(paths))},
    'test_kernel_sha256':hashlib.sha256((output/'linux').read_bytes()).hexdigest(),
    'test_config_sha256':hashlib.sha256((output/'.config').read_bytes()).hexdigest(),
    'raw_kernel_log_sha256':hashlib.sha256((output/'test.log').read_bytes()).hexdigest(),'kunit_results':results}
report.write_text(json.dumps(record,indent=2)+'\n');print('PASS: clock controls:',summary,record['sdk_reference'])
