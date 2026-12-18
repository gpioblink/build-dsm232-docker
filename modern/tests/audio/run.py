#!/usr/bin/env python3
"""Complete audio ioctl/poll/IRQ bodies with real Linux VFS, usercopy and waits."""
from pathlib import Path
import hashlib,json,os,re,shutil,struct,subprocess

root=Path('/work');version=json.loads((root/'modern/versions.json').read_text())['kernel']
kernel=root/'kernel'/('linux-'+version);tests=root/'modern/tests/audio'
output=root/'runtime/audio-control-kunit';output.mkdir(parents=True,exist_ok=True)
report=root/'runtime/reports/audio-control-kunit.json';report.unlink(missing_ok=True)
relative='drivers/celestial/audio/cnc1800_audio.c'
production=root/'modern/overlay'/relative;saved=kernel/relative
before=os.environ.get('AUDIO_CONTROL_BASELINE')=='1'
resource_before=os.environ.get('AUDIO_RESOURCE_BASELINE')=='1'
source=(root/'runtime/audio-resource-before/production.c').read_text() if resource_before else (root/'runtime/audio-control-before/production.c').read_text() if before else saved.read_text()
if not before and not resource_before:assert production.read_bytes()==saved.read_bytes()
vendor=root/'modern/vendor-original'/relative
manifest={p['path']:p['sha256'] for p in json.loads((root/'modern/vendor-source-manifest.json').read_text())['files']}
assert hashlib.sha256(vendor.read_bytes()).hexdigest()==manifest[relative]
headers=['arch/arm/mach-celestial/include/mach/mem_define.h','drivers/celestial/audio/cnc1800_audio.h','drivers/celestial/audio/audio_reg_def.h','drivers/celestial/xport/xport_drv1800.h']
for name in headers:
    original=root/'modern/vendor-original'/name
    assert hashlib.sha256(original.read_bytes()).hexdigest()==manifest[name]
    assert (kernel/name).read_bytes()==(root/'modern/overlay'/name).read_bytes()
    if 'xport' not in name:assert original.read_text()==(kernel/name).read_text()
def layout(value):
    a=value.index('#define  AUD_TEST');b=value.index('\n',value.index('#define MIPS_EXTERNAL_SIZE',a))
    return value[a:b]+'\n'
layout_source=layout((kernel/headers[-1]).read_text())
assert layout_source==layout((root/'modern/vendor-original'/headers[-1]).read_text())
(kernel/'lib/kunit/cnc-audio-control-layout.h').write_text(layout_source)
configuration=root/'modern/vendor-kernel.config'
names=set(re.findall(r'CONFIG_\w+',(kernel/headers[0]).read_text()+layout_source))
defines=''
for name,value in re.findall(r'^(CONFIG_\w+)=(.*)$',configuration.read_text(),re.M):
    if name in names and value!='n':defines+='#define '+name+' '+('1' if value=='y' else value)+'\n'
(kernel/'lib/kunit/cnc-audio-control-board.h').write_text(defines)
def function(value,signature):
    a=value.index(signature);return value[a:value.index('\n}',a)+3]+'\n'
(kernel/'lib/kunit/cnc-audio-control-schedule.h').write_text(function((kernel/'fs/select.c').read_text(),'static int poll_schedule_timeout('))
def state(value):
    a=value.index('unsigned int irq_audio_samplerate_change');b=value.index(';',value.index('AUDIO_CLOCK_MODE audio_clock_mode',a))+1
    s=value[a:b]+'\nDEFINE_SPINLOCK(cnc_audio_lock);\nDECLARE_WAIT_QUEUE_HEAD(audio_notify_queue);\n'
    a=value.index('unsigned int audio_irq_type');b=value.index('static int cnc_audio_ioctl',a)
    return s+value[a:b]
gated='static bool audio_ready;' in source
native='#define CNC_AUDIO_CONTROL_GATED '+str(int(gated))+'\n'+state(source)
if gated:
    native+='static DEFINE_MUTEX(audio_lifecycle_lock);\nstatic bool audio_ready;\n'
    native+=function(source,'static int cnc_audio_ioctl_active(')
native+=function(source,'static int cnc_audio_ioctl(')+function(source,'static unsigned int cnc_audio_poll(')
a=source.index('#define AUD_SAMPLE_RATE_INT');b=source.index('irqreturn_t cnc_audio_irq',a)
native+=source[a:b]+function(source,'irqreturn_t cnc_audio_irq(')
(kernel/'lib/kunit/cnc-audio-control-body.h').write_text(native)
sdk=state(vendor.read_text())+function(vendor.read_text(),'static int cnc_audio_ioctl(')
for name in ('cnc_audio_ioctl','cnc_audio_lock','audio_notify_queue','audio_irq_type','audio_clock_mode','irq_audio_samplerate_change','irq_audio_silence_detection'):
    sdk=re.sub(r'\b'+name+r'\b','sdk_'+name,sdk)
(kernel/'lib/kunit/cnc-audio-control-sdk.h').write_text(sdk)
compat=(kernel/'drivers/celestial/cnc-compat.h').read_text()
(kernel/'lib/kunit/cnc-audio-control-compat.h').write_text(compat[compat.index('#define CNC_IOCTL_WRAPPER'):compat.index('typedef int (*cnc_proc_read_fn)')])
compat_c=(kernel/'drivers/celestial/cnc-compat.c').read_text();a=compat_c.index('/* Original pinmux/GPIO');b=compat_c.index('static ssize_t cnc_proc_read(')
(kernel/'lib/kunit/cnc-audio-resource-proc.h').write_text(compat_c[compat_c.index('struct cnc_proc {'):a]+compat_c[b:])
(kernel/'lib/kunit/cnc-audio-resource-compat.h').write_text(compat[compat.index('typedef int (*cnc_proc_read_fn)'):compat.index('unsigned int cnc_irq_map')])
resource_source=(root/'runtime/audio-resource-before/production.c').read_text() if resource_before else source
resource=resource_source[resource_source.index('static struct platform_device *audio_pdev;'):]
resource=re.sub(r'(?m)^(?:module_init|module_exit|MODULE_\w+)\([^\n]*\);\s*$', '',resource)
resource=resource.replace('__init ','').replace('__exit ','')
(kernel/'lib/kunit/cnc-audio-resource-body.h').write_text('#define CNC_AUDIO_RESOURCE_GATED '+str(int('static bool audio_ready;' in resource_source))+'\n'+resource)

# Confirm the shipped SDK's select -> GET_IRQ_TYPE acknowledgement sequence.
# These are checked ARM instructions/literals, not an executed SDK worker.
sdk_library=root/'runtime/vendor-rootfs/usr/lib/libcsaud.so';data=sdk_library.read_bytes()
assert data[:7]==b'\x7fELF\x01\x01\x01' and struct.unpack_from('<H',data,18)[0]==40
phoff=struct.unpack_from('<I',data,28)[0];phsize,phnum=struct.unpack_from('<HH',data,42)
def word(address):
    for i in range(phnum):
        kind,offset,vaddr,_,size,_,_,_=struct.unpack_from('<8I',data,phoff+i*phsize)
        if kind==1 and vaddr<=address and address+4<=vaddr+size:return struct.unpack_from('<I',data,offset+address-vaddr)[0]
    raise AssertionError(hex(address))
sdk_words={0x7af4:0xebffed33,0x7b18:0xe59f1448,0x7b20:0xebffecfe,0x7f68:0x4004610e,
           0x60ac:0xe58d1004,0x60c8:0xe28d2004,0x60d0:0xebfff392,0x6114:0x40046112}
assert all(word(a)==v for a,v in sdk_words.items())
shutil.copy2(tests/'test.c',kernel/'lib/kunit/cnc-audio-control-test.c')
shutil.copy2(tests/'resource-test.c',kernel/'lib/kunit/cnc-audio-resource-test.c')
shutil.copy2(tests/'Kconfig',kernel/'lib/kunit/Kconfig.cnc-audio-control')
for name,rule in (('lib/kunit/Kconfig','\nsource "lib/kunit/Kconfig.cnc-audio-control"\n'),('lib/kunit/Makefile','\nobj-$(CONFIG_CNC_AUDIO_CONTROL_KUNIT_TEST) += cnc-audio-control-test.o\n'),('lib/kunit/Makefile','\nobj-$(CONFIG_CNC_AUDIO_CONTROL_KUNIT_TEST) += cnc-audio-resource-test.o\n')):
    p=kernel/name
    if rule not in p.read_text():p.write_text(p.read_text()+rule)
selector='cnc1800l-audio-resources*' if resource_before else 'cnc1800l-audio-control*' if before else 'cnc1800l-audio-*'
subprocess.run(['python3','tools/testing/kunit/kunit.py','run','--arch=um','--kunitconfig='+str(tests/'kunitconfig'),
    '--build_dir='+str(output),'--jobs='+os.environ.get('KERNEL_JOBS','2'),'--timeout=60','--json='+str(output/'results.json'),selector],cwd=kernel,check=True)
results=json.loads((output/'results.json').read_text());summary=results['misc']
assert not before and not resource_before and summary['passed']==summary['tests'] and summary['passed']>=15
assert not any(summary[n] for n in ('failed','crashed','skipped','errors'))
log=(output/'test.log').read_text();config=(output/'.config').read_text()
assert all('CONFIG_'+n+'=y\n' in config for n in ('PROVE_LOCKING','DEBUG_ATOMIC_SLEEP'))
assert all(marker not in log for marker in ('BUG:','WARNING:','Oops:','Kernel panic'))
assert 'Audio original C ioctl vectors: 144' in log
assert 'Audio user fault vectors: 32' in log and 'Audio cold user mappings: 16' in log
assert 'Audio resource failure stages: 10' in log
paths=[production,saved,vendor,configuration,root/'modern/versions.json',sdk_library,kernel/'drivers/celestial/cnc-compat.h',kernel/'drivers/celestial/cnc-compat.c',root/'modern/overlay/drivers/celestial/cnc-compat.c',root/'modern/overlay/drivers/celestial/cnc-compat.h']
for name in headers:paths += [kernel/name,root/'modern/overlay'/name,root/'modern/vendor-original'/name]
paths += [p for p in tests.iterdir() if p.is_file()]
paths += [kernel/n for n in ('fs/select.c','fs/ioctl.c','drivers/char/misc.c','fs/char_dev.c','include/linux/poll.h','include/linux/uaccess.h','include/linux/wait.h','kernel/sched/wait.c','kernel/sched/core.c','kernel/softirq.c')]
paths += [kernel/n for n in ('kernel/resource.c','kernel/irq/manage.c','kernel/irq/irqdomain.c','drivers/base/class.c','drivers/base/platform.c','fs/proc/inode.c','fs/proc/generic.c')]
record={'kernel':version,'hardware_tested':False,'main_application_started':False,
    'sdk_original_c_vectors':144,'user_fault_vectors':32,'cold_user_mappings':16,'sdk_reader_library_sha256':hashlib.sha256(data).hexdigest(),
    'registration_failure_stages':10,
    'sdk_reader_instruction_words':{hex(a):hex(v) for a,v in sdk_words.items()},
    'kernel_lock_checks':{'PROVE_LOCKING':True,'DEBUG_ATOMIC_SLEEP':True},
    'resource_scope':'complete production driver/initialization/teardown body, real Linux resource ownership in a private tree at SDK addresses, platform/class/misc/proc/VFS and IRQ request/free/dispatch on a fixture domain; fake MMIO mappings, header-valid firmware payloads/mailbox replies and clock/power operations; early-publication guards, ten failure/retry stages, held files and actual blocked ioctl/proc shutdown threads; not native DT boot, physical IRQ/MCU/DMA quiescence or audio output',
    'scope':'complete production ioctl/poll/IRQ and resource lifetime bodies; real Linux misc/VFS/usercopy and faulting mappings, poll wait registration/scheduling and hard-IRQ accounting; original manifest-checked ioctl C and header/layout comparisons, plus static instruction checks of the shipped ARM SDK reader; explicit MMIO, firmware/reply, clock/power and interrupt delivery fixtures; excludes firmware execution, physical audio and main-app startup',
    'sources_sha256':{str(p.relative_to(root)):hashlib.sha256(p.read_bytes()).hexdigest() for p in sorted(set(paths))},
    'test_kernel_sha256':hashlib.sha256((output/'linux').read_bytes()).hexdigest(),'test_config_sha256':hashlib.sha256((output/'.config').read_bytes()).hexdigest(),
    'raw_kernel_log_sha256':hashlib.sha256((output/'test.log').read_bytes()).hexdigest(),'kunit_results':results}
report.write_text(json.dumps(record,indent=2)+'\n');print('PASS: audio control:',summary)
