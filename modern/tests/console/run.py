#!/usr/bin/env python3
"""Observe production ARM diagnostic init on real UML tty/session/process APIs."""
from pathlib import Path
import errno,hashlib,json,os,pty,select,shutil,subprocess,time,tty
root=Path('/work');tests=root/'modern/tests/console';out=root/'runtime/serial-console-test'
out.mkdir(parents=True,exist_ok=True)
report=root/'runtime/reports/serial-console.json';report.parent.mkdir(parents=True,exist_ok=True);report.unlink(missing_ok=True)
kernel=root/'kernel'/('linux-'+json.loads((root/'modern/versions.json').read_text())['kernel'])
sdk=root/'runtime/vendor-rootfs';build=Path(os.environ.get('BUILD_OUTPUT','/work/build-modern-vendor'))
for name,source in [('console-probe',tests/'probe.c'),('arm-exec',tests/'arm-exec.c')]:
    subprocess.run(['gcc','-static','-Os','-Wall','-Wextra','-Werror',str(source),'-o',str(out/name)],check=True)
shutil.copy2(shutil.which('qemu-arm-static'),out/'qemu-arm')
entries=[];inputs=[]
for directory in ('native','usr','usr/sbin','rescue','bin','sbin','lib','etc','dev','proc','sys','tmp','var','var/run','fixtures'):
    entries.append(f'dir /{directory} 0755 0 0')
def file(name,path,mode='0755'):
    inputs.append(path);entries.append(f'file /{name} {path} {mode} 0 0')
for name,major,minor in [('console',5,1),('null',1,3),('random',1,8),('urandom',1,9)]:
    entries.append(f'nod /dev/{name} 0600 0 0 c {major} {minor}')
file('init',tests/'guest-init.sh');file('production-init',root/'modern/init')
file('usr/sbin/console-probe',out/'console-probe');file('arm-exec',out/'arm-exec')
native_busybox=shutil.which('busybox') or root/'runtime/wifi-channel-sim/native/bin/busybox'
shutil.copy2(native_busybox,out/'native-busybox');file('native/busybox',out/'native-busybox')
file('qemu-arm',out/'qemu-arm');file('rescue/busybox',build/'rootfs/rescue/busybox')
for installed,source in [('start-diagnostics','start-diagnostics.sh'),('run-gcluster','run-gcluster.sh')]:
    file('usr/sbin/'+installed,root/'modern/runtime'/source)
file('usr/sbin/start-gcluster',tests/'gui-fixture.sh')
(out/'media-fixture.sh').write_text('#!/rescue/busybox sh\nprintf "DSM_MEDIA_FIXTURE_STARTED\\n"\nexec /rescue/busybox sleep 120\n')
file('usr/sbin/start-usb-media',out/'media-fixture.sh')
file('sbin/init',tests/'vendor-fixture.sh')
file('bin/busybox',sdk/'bin/busybox')
for applet in ('sh','id','addgroup'):
    entries.append(f'slink /bin/{applet} busybox 0777 0 0')
for name in ('ld-linux.so.3','libc.so.6','libgcc_s.so.1','libcrypt.so.1','libm.so.6','libnss_files.so.2'):
    file('lib/'+name,(sdk/'lib'/name).resolve())
inittab=build/'rootfs/etc/inittab'
if not inittab.exists():inittab=sdk/'etc/inittab'
for name in ('passwd','shadow','group','inittab'):
    source=inittab if name=='inittab' else sdk/'etc'/name
    file('etc/'+name,source,'0600' if name=='shadow' else '0644')
fixture=out/'vendor-inittab';shutil.copy2(inittab,fixture);file('fixtures/vendor-inittab',fixture,'0644')
(out/'rootfs.list').write_text('\n'.join(entries)+'\n')
os.environ.setdefault('TMPDIR','/tmp')
subprocess.run(['python3','tools/testing/kunit/kunit.py','build','--arch=um','--kunitconfig='+str(tests/'kunitconfig'),
    '--build_dir='+str(out/'linux-build'),'--jobs='+os.environ.get('KERNEL_JOBS','2')],cwd=kernel,check=True)
checks=[]
class Guest:
    def __init__(self,mode):
        self.mode=mode;self.transcript=bytearray();self.pending=bytearray();self.sequence=0
        self.master,slave=pty.openpty();tty.setraw(slave)
        self.process=subprocess.Popen([str(out/'linux-build/linux'),'mem=256M','console=tty','con=null','con0=fd:0','kunit.enable=0','init=/init','dsm232.start='+mode],stdin=slave,stdout=slave,stderr=slave)
        os.close(slave)
    def read(self,marker,timeout=12):
        end=time.monotonic()+timeout
        while marker not in self.pending:
            if time.monotonic()>=end:raise AssertionError('Timeout waiting for '+repr(marker)+'\n'+self.transcript[-5000:].decode(errors='replace'))
            if not select.select([self.master],[],[],.2)[0]:continue
            try:data=os.read(self.master,65536)
            except OSError as e:
                if e.errno==errno.EIO:data=b''
                else:raise
            if not data:raise AssertionError('Guest stopped before '+repr(marker))
            self.transcript.extend(data);self.pending.extend(data)
        index=self.pending.index(marker)+len(marker)
        data=bytes(self.pending[:index]);del self.pending[:index];return data
    def send(self,command):os.write(self.master,command.encode()+b'\r')
    def marker(self,text):
        encoded=''.join('\\%03o'%byte for byte in text.encode())
        self.send("printf '"+encoded+"\\n'")
        self.read(text.encode())
    def shell_pid(self):
        self.sequence+=1
        prefix='DSM_SHELL_PID_'+str(self.sequence)+':'
        encoded=''.join('\\%03o'%byte for byte in prefix.encode())
        self.send("printf '"+encoded+"%s\\n' \"$$\"")
        self.read(prefix.encode())
        self.marker('DSM_PID_COMPLETE_'+str(self.sequence))
        import re
        matches=re.findall(re.escape(prefix.encode())+rb'([0-9]+)',self.transcript)
        assert matches
        return int(matches[-1])
    def close(self):
        if self.process.poll() is None:
            self.send('/native/busybox poweroff -f')
            try:self.process.wait(timeout=5)
            except subprocess.TimeoutExpired:self.process.kill();self.process.wait()
        (out/(self.mode+'.log')).write_bytes(self.transcript)
        os.close(self.master)
for mode in ('gui','rescue'):
    guest=Guest(mode)
    try:
        if mode=='gui':guest.read(b'DSM_GUI_FIXTURE_BLOCKED')
        if b'DSM_TEST# ' not in guest.transcript:guest.read(b'DSM_TEST# ')
        guest.send('/usr/sbin/console-probe tty');guest.read(b'DSM_CONSOLE_CTTY_OK')
        guest.marker('DSM_INITIAL_SHELL_READY');checks.append(mode+': responsive shell with real controlling tty')
        first=guest.shell_pid()
        guest.send('/usr/sbin/console-probe job');guest.read(b'DSM_CONSOLE_LONG_JOB_STARTED');time.sleep(.1);os.write(guest.master,b'\x03')
        guest.marker('DSM_CTRL_C_OK');checks.append(mode+': Ctrl-C interrupts foreground job')
        if mode=='gui':
            guest.send('/usr/sbin/console-probe job');guest.read(b'DSM_CONSOLE_LONG_JOB_STARTED');time.sleep(.1);os.write(guest.master,b'\x1a')
            guest.read(b'Stopped');guest.send('jobs');guest.read(b'Stopped')
            guest.send('fg');time.sleep(.2);os.write(guest.master,b'\x03')
            guest.marker('DSM_JOB_CONTROL_OK');checks.append('gui: suspend/jobs/foreground/interrupt')
        guest.send('/usr/sbin/console-probe orphan');guest.read(b'DSM_CONSOLE_ORPHAN_REAPED')
        checks.append(mode+': PID 1 reaps an orphan')
        guest.marker('DSM_BEFORE_EXIT');guest.read(b'DSM_TEST# ')
        guest.send('exit');guest.read(b'DSM_TEST# ',8)
        second=guest.shell_pid();assert first!=second
        guest.send('/usr/sbin/console-probe shells');guest.read(b'DSM_CONSOLE_SHELLS 1')
        guest.marker('DSM_RESPAWN_COMPLETE');checks.append(mode+': one replacement shell after exit')
        if mode=='gui':
            guest.send('/rescue/busybox touch /tmp/release-gui-fixture')
            guest.read(b'start-gcluster helper exited with status 23')
            guest.send("[ \"$(/rescue/busybox cat /tmp/gcluster-check/startup.exit)\" = 23 ] && [ \"$(/rescue/busybox wc -l </tmp/gui-fixture-runs)\" -eq 1 ] && /rescue/busybox grep -q DSM_GUI_FIXTURE_BLOCKED /tmp/gcluster-check/startup-console.log && /rescue/busybox grep -q DSM_GUI_FIXTURE_RELEASED /tmp/gcluster-check/startup-console.log && printf '\\104\\123\\115\\137\\107\\125\\111\\137\\123\\124\\101\\124\\125\\123\\137\\117\\113\\n'")
            guest.read(b'DSM_GUI_STATUS_OK');checks.append('gui: one real attempt, stdout tee and nonzero helper status retained')
            assert guest.shell_pid()==second
            guest.send('/usr/sbin/console-probe wrapper');guest.read(b'DSM_CONSOLE_WRAPPER_EXIT_23')
            checks.append('gui: wrapper process returns actual helper failure through tee')
        else:
            guest.send("[ ! -e /tmp/gui-fixture-runs ] && printf '\\104\\123\\115\\137\\122\\105\\123\\103\\125\\105\\137\\116\\117\\137\\107\\125\\111\\n'")
            guest.read(b'DSM_RESCUE_NO_GUI');checks.append('rescue: GUI is not launched')
    finally:guest.close()
guest=Guest('media')
try:
    guest.read(b'DSM_MEDIA_FIXTURE_STARTED')
    if b'DSM_TEST# ' not in guest.transcript:
        guest.read(b'DSM_TEST# ')
    guest.send('/usr/sbin/console-probe tty')
    guest.read(b'DSM_CONSOLE_CTTY_OK')
    assert b'DSM_GUI_FIXTURE_BLOCKED' not in guest.transcript
    guest.marker('DSM_MEDIA_UART_READY')
    checks.append('media: a blocked player launch leaves an independent UART session')
finally:
    guest.close()
guest=Guest('vendor')
try:
    guest.read(b'DSM_VENDOR_INITTAB_PRESERVED')
    guest.process.wait(timeout=5)
    checks.append('vendor: original init dispatch and inittab retained')
finally:guest.close()
sources=list(tests.glob('*'))+[root/'modern/init',root/'modern/runtime/start-diagnostics.sh',root/'modern/runtime/run-gcluster.sh',root/'modern/runtime/start-usb-media.sh']
record={'passed':len(checks),'checks':checks,'hardware_tested':False,
    'scope':'Production ARM init and static BusyBox run via ARM1176 QEMU in Linux UML. GUI and media helpers use fixtures; real guest PTYs and tty ioctls exercise UART supervision while the media helper remains blocked.',
    'sources_sha256':{str(p.relative_to(root)):hashlib.sha256(p.read_bytes()).hexdigest() for p in sources if p.is_file()},
    'evidence_sha256':{str(p.relative_to(root)):hashlib.sha256(p.read_bytes()).hexdigest() for p in set(inputs+[out/(mode+'.log') for mode in ('gui','rescue','media','vendor')]+[out/'linux-build/linux',out/'linux-build/.config',out/'rootfs.list'])}}
report.write_text(json.dumps(record,indent=2)+'\n')
print('PASS:',len(checks),'serial/init supervision checks; no board hardware')
