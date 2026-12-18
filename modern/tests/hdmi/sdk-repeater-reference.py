"""Real SDK repeater task, checked topology/watchdog and guarded info ABI."""
from pathlib import Path
import hashlib,io,json,resource,shutil,struct,subprocess,tempfile
from elftools.elf.elffile import ELFFile

def vectors():
    tasks=[];infos=[]
    for mode in range(2):
        def task(count=13,ready=1,dev=0,cascade=0,elapsed=0,reg=0,status=0,starve=0,clock_error=0,asserted=1,stale=0):
            tasks.append([mode,count,ready,dev,cascade,elapsed,reg,status,starve,clock_error,asserted,stale])
        for count in [0,1,13,31,127]:task(count=count)
        for elapsed in [0,4990,5000]:task(ready=0,elapsed=elapsed)
        for elapsed in [5001,5010,65540,131080,-65536]:
            for ready in [0,1]:task(ready=ready,elapsed=elapsed)
        task(ready=0,elapsed=65540,asserted=0)
        task(clock_error=1)
        task(stale=6000)
        for dev,cascade in [(0x80,0),(0,8),(0x80,8)]:task(dev=dev,cascade=cascade)
        for reg in [0x40,0x41]:
            for status in [0x20,0x40,8,0x10]:task(reg=reg,status=status)
            task(reg=reg,starve=1)
        for count in list(range(32))+[32,127]:infos.append([mode,count,1,9,0,0,0,0,0])
        infos.append([mode,0,0,9,0,0,0,0,0])
        for state in [0,6,10,11]:infos.append([mode,13,1,state,0,0,0,0,0])
        for flags in [0x80,0x800,0x880]:infos.append([mode,13,1,9,flags,0,0,0,0])
        for reg in [0x40,0x41]:
            for status in [0x20,0x40,8,0x10]:infos.append([mode,13,1,9,0,reg,status,0,0])
            infos.append([mode,13,1,9,0,reg,0,1,0])
        infos.append([mode,13,1,9,0,0,0,0,1])
    return tasks,infos

def run(root,tests,output,compat,patched):
    tasks,infos=vectors()
    expected=[]
    for count in range(128):
        ksv=bytes([0xff,0xff,0x0f,0,0][(i+i//5)%5] for i in range(count*5))
        digest=hashlib.sha1(ksv+bytes([count,0x10|(count&7)])+bytes(0x30+i for i in range(8))).digest()
        expected.append(b''.join(digest[i:i+4][::-1] for i in range(0,20,4)))
    header='#ifndef CNC_REPEATER_VECTORS_H\n#define CNC_REPEATER_VECTORS_H\n'
    for name,rows in [('tasks',tasks),('info',infos)]:
        header+='#define CNC_REPEATER_'+name.upper()+' '+str(len(rows))+'\n'
        header+='static const int repeater_'+name+'['+str(len(rows))+']['+str(len(rows[0]))+'] = {\n'+',\n'.join('{'+','.join(map(str,r))+'}' for r in rows)+'\n};\n'
    header+='static const unsigned char repeater_expected[128][20] = {\n'+',\n'.join('{'+','.join(map(str,r))+'}' for r in expected)+'\n};\n#endif\n'
    inputs=output/'repeater-vectors.h';inputs.write_text(header)
    sha_inputs=output/'sha-vectors.h'
    if not sha_inputs.exists():shutil.copy2(root/'runtime/hdmi-sdk-reference/sha-vectors.h',sha_inputs)
    exports=output/'repeater-control.exports';recipe=output/'repeater-control-build.sh'
    text=(root/'modern/runtime/hdmi-vic.exports').read_text()
    for symbol in ['CheckFIFOReady','CheckEXCEEDED','si_hdmi_tx_hdcp_get_downstream_info','siiTXHDCP_GetAuthenticationPart2WDTime','siiTXHDCP_AuthenticationPart1']:text=text.replace(' '+symbol+';','')
    exports.write_text(text);source=(root/'modern/runtime/build-hdmi-compat.sh').read_text()
    token='--version-script=/work/modern/runtime/hdmi-vic.exports';assert source.count(token)==1
    recipe.write_text(source.replace(token,'--version-script='+str(exports)))
    control=output/'repeater-control-compat.so';subprocess.run(['bash',str(recipe),str(control)],check=True)
    sdk=root/'runtime/vendor-rootfs'
    cc=['arm-linux-gnueabi-gcc','-march=armv6','-mfloat-abi=soft','-marm','-Os','-ffreestanding','-fno-builtin','-fno-stack-protector','-nostdlib','-Wl,--build-id=none','-I'+str(output)]
    libs=['-L'+str(sdk/'usr/lib'),'-L'+str(sdk/'lib'),'-Wl,-rpath-link='+str(sdk/'usr/lib')+':'+str(sdk/'lib'),'-Wl,--no-as-needed']
    deps=['-l:libpthread.so.0','-l:libm.so.6','-l:libdl.so.2','-l:libc.so.6','-l:libgcc_s.so.1']
    callers=[str(tests/'sdk-repeater-caller.c'),str(tests/'sdk-ri-caller.c')]
    caller=output/'sdk-repeater-caller.so'
    subprocess.run(cc+['-fPIC','-shared',*callers]+libs+['-lcstvout','-o',str(caller)],check=True)
    binaries=[]
    for variant in ['control','direct','late','unsafe']:
        late=variant=='late';binary=output/('sdk-repeater-'+variant)
        flags=['-DRI_LATE'] if late else ['-DRPTR_CONTROL'] if variant=='control' else ['-DRPTR_UNSAFE_ID=32'] if variant=='unsafe' else []
        subprocess.run(cc+['-fPIC','-no-pie','-Wl,-e,_start','-Wl,-E','-Wl,--dynamic-linker=/lib/ld-linux.so.3']+
            flags+[str(tests/'sdk-repeater-probe.c')]+([] if late else callers)+libs+([] if late else ['-lcstvout'])+deps+['-o',str(binary)],check=True)
        elf=ELFFile(io.BytesIO(binary.read_bytes()))
        assert not any(rel['r_info_type']==20 for section in elf.iter_sections() if hasattr(section,'iter_relocations') for rel in section.iter_relocations())
        binaries.append((variant,binary))
    paths=[];snapshots=[{},{}];case_counts={}
    def no_core():resource.setrlimit(resource.RLIMIT_CORE,(0,0))
    with tempfile.TemporaryDirectory() as temporary:
        jail=Path(temporary)/'root';shutil.copytree(sdk,jail,symlinks=True)
        shutil.copy2(shutil.which('qemu-arm-static'),jail/'qemu-arm-static');shutil.copy2(caller,jail/caller.name)
        shutil.copy2(patched,jail/'usr/lib/libcstvout.so')
        for variant,binary in binaries:
            fixed=variant in ('direct','late');shutil.copy2(binary,jail/binary.name)
            shutil.copy2(compat if fixed else control,jail/'usr/lib/libcnc-hdmi-compat.so')
            result=subprocess.run(['chroot',str(jail),'/qemu-arm-static','-cpu','arm1176','-E','LD_LIBRARY_PATH=/usr/lib:/lib',
                '-E','LD_BIND_NOW=1','-E','LD_PRELOAD=/usr/lib/libcnc-hdmi-compat.so','/'+binary.name],capture_output=True,timeout=60,preexec_fn=no_core)
            for suffix,data in [('bin',result.stdout),('log',result.stderr)]:
                p=output/(binary.name+'.'+suffix);p.write_bytes(data);paths.append(p)
            if variant=='unsafe':
                assert result.returncode in (-11,139) and not result.stdout,(binary.name,result.returncode,result.stderr)
                continue
            assert result.returncode==0 and not result.stderr,(binary.name,result.returncode,result.stderr)
            valid_infos=len(infos) if fixed else sum(row[1]<=31 and not row[7] and not row[8] for row in infos)
            assert len(result.stdout)==(len(tasks)+valid_infos*2)*4*756,(binary.name,len(result.stdout))
            case_counts[variant]=len(result.stdout)//756
            for offset in range(0,len(result.stdout),756):
                record=struct.unpack_from('<20I',result.stdout,offset);regs=result.stdout[offset+80:offset+592];data=result.stdout[offset+592:offset+756]
                kind,id,entry=record[:3];key=(kind,id,entry)
                if fixed and key in snapshots[fixed]:assert snapshots[fixed][key]==(record,regs,data),(binary.name,key)
                snapshots[fixed][key]=(record,regs,data)
                if not fixed:continue
                assert record[12:14]==(0,0) and record[19]==0,(binary.name,record)
                if not kind:
                    mode,count,ready,dev,cascade,elapsed,reg,status,starve,clock_error,asserted,stale=tasks[id]
                    expired=elapsed>5000 or elapsed<0 or clock_error
                    transfer_error=bool(reg and (status&0x78 or starve)) and not expired
                    failure=expired or transfer_error or dev or cascade
                    state=6 if failure else 9 if ready else 10
                    assert record[3:10]==(state,state,int(transfer_error),int(not failure),0 if failure else 4,int(state==10),elapsed if state==10 else 0),(binary.name,record,tasks[id])
                    assert data==bytes(164)
                else:
                    mode,count,repeater,state,flags,reg,status,starve,null=infos[id]
                    failed=bool(reg and (status&0x78 or starve)) and state==9 and not null
                    expected_state=6 if failed or (flags and state==9) else state
                    returned=7 if null or failed else state if state!=9 else 6 if flags else 13 if count>31 else 9
                    if entry:returned=0 if returned==9 else 0xffffffff
                    assert record[3:6]==(returned,expected_state,int(failed)),(binary.name,record,infos[id])
                    assert record[6:8]==(0,0) if expected_state==6 and (failed or flags) else record[6:8]==(1,4),(binary.name,record,infos[id])
                    expected_data=bytearray([0xa5]*164) if null else bytearray(164)
                    if state==9 and not (null or failed or flags or count>31):
                        expected_data[:5]=bytes([0,0,0x0f,0xff,0xff])
                        if repeater:
                            expected_data[5]=count;expected_data[8]=count&7
                            ksv=bytes([0xff,0xff,0x0f,0,0][(i+i//5)%5] for i in range(count*5))
                            for i in range(0,len(ksv),5):expected_data[9+i:14+i]=ksv[i:i+5][::-1]
                    assert data==expected_data,(binary.name,'output',id,entry,data.hex(),expected_data.hex())
            print(binary.name,'PASS',case_counts[variant],'actual SDK cases')
    # Controls isolate the new state/ABI corrections while retaining checked SHA.
    ignored=[];wrapped=[];stale=[]
    for id,row in enumerate(tasks):
        old=snapshots[0][0,id,0][0]
        if row[6] and row[7] and row[2]:
            assert old[4]==9,('original ignores a completed-but-failed topology read',id,old);ignored.append(id)
        if row[5] in (65540,131080,-65536) and row[2]:
            assert old[4]==9,('original timer wraps before checking ready',id,old);wrapped.append(id)
        if row[11]:
            assert old[4]==6,('original new exchange keeps expired watchdog',id,old);stale.append(id)
    native='static const unsigned int sdk_repeater_task_records[CNC_REPEATER_TASKS][20] = {\n'+',\n'.join('{'+','.join(str(x)+'U' for x in snapshots[1][0,id,0][0])+'}' for id in range(len(tasks)))+'\n};\n'
    native+='static const unsigned char sdk_repeater_task_registers[CNC_REPEATER_TASKS][512] = {\n'+',\n'.join('{'+','.join(map(str,snapshots[1][0,id,0][1]))+'}' for id in range(len(tasks)))+'\n};\n'
    native+='static const unsigned int sdk_repeater_info_records[CNC_REPEATER_INFO][20] = {\n'+',\n'.join('{'+','.join(str(x)+'U' for x in snapshots[1][1,id,0][0])+'}' for id in range(len(infos)))+'\n};\n'
    native+='static const unsigned char sdk_repeater_info_registers[CNC_REPEATER_INFO][512] = {\n'+',\n'.join('{'+','.join(map(str,snapshots[1][1,id,0][1]))+'}' for id in range(len(infos)))+'\n};\n'
    native+='static const unsigned char sdk_repeater_info_data[CNC_REPEATER_INFO][164] = {\n'+',\n'.join('{'+','.join(map(str,snapshots[1][1,id,0][2]))+'}' for id in range(len(infos)))+'\n};\n'
    evidence={'task_vectors':len(tasks),'info_vectors':len(infos),'cases':case_counts,'old_ignored_error_vectors':ignored,'old_timer_wrap_vectors':wrapped,'old_unrenewed_session_vectors':stale,
        'original_guarded_overflow_returncode':result.returncode,'guard_page_output_bytes':164,'late_load_unload_cycles':4,
        'hardware_tested':False,'main_application_started':False,'scope':'Actual original SDK part-one entry establishes live registers/M0/private timestamp; complete real SDK task progresses from repeater-ready/topology/watchdog through independent-digest SHA. Original and corrected direct/late loader calls, bounded 164-byte information retrieval and unchanged SDK convenience wrapper; explicit receiver/register/FIFO/time peers, no physical authentication/keys/pixels or application-startup proof. SDK realtime clock basis retained; regression/failure expires conservatively, native watchdog uses jiffies. A fresh actual part-one exchange must renew a previously live/expired watchdog.'}
    p=output/'repeater-evidence.json';p.write_text(json.dumps(evidence,indent=2)+'\n')
    return evidence,native,[inputs,sha_inputs,exports,recipe,control,Path(str(control)+'.json'),caller,*[b for v,b in binaries],*paths,p]
