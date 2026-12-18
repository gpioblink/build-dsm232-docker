"""Real ARM authentication/Ri-comparison and task timeout negative controls."""
from pathlib import Path
import io,json,re,shutil,struct,subprocess,tempfile
from elftools.elf.elffile import ELFFile

def run(root,tests,output,compat,patched,patch):
    assembly=tests/'sdk-ri-wait.S';obj=output/'ri-wait.o';linked=output/'ri-wait.elf';raw=output/'ri-wait.bin'
    subprocess.run(['arm-linux-gnueabi-as','-o',str(obj),str(assembly)],check=True)
    subprocess.run(['arm-linux-gnueabi-ld','-e','ri_code','--section-start=.text=0x10eb4','-o',str(linked),str(obj)],check=True)
    subprocess.run(['arm-linux-gnueabi-objcopy','-O','binary','-j','.text',str(linked),str(raw)],check=True)
    assert raw.read_bytes()==struct.pack('<28I',*patch['ri_replacement_words'])
    disassembly=output/'ri-original.disassembly.txt'
    disassembly.write_text(subprocess.check_output(['arm-linux-gnueabi-objdump','-d',str(root/'runtime/vendor-rootfs/usr/lib/libcstvout.so')],text=True))
    incoming=[]
    for line in disassembly.read_text().splitlines():
        match=re.match(r'\s*([0-9a-f]+):\s+([0-9a-f]{8})\s+([a-z][a-z0-9]*)',line)
        if not match:continue
        pc,op=int(match[1],16),int(match[2],16)
        if (op>>25)&7!=5 or op>>28==15:continue
        displacement=op&0xffffff
        if displacement&0x800000:displacement-=1<<24
        target=pc+8+displacement*4
        if 0x10eb4<=target<0x10f24 and not 0x10eb4<=pc<0x10f24:incoming.append([pc,target])
    assert not incoming,('External branch into rewritten region',incoming)
    control=output/'ri-control.so'
    data=bytearray(patched.read_bytes())
    struct.pack_into('<28I',data,patch['ri_file_offset'],*patch['ri_original_words'])
    control.write_bytes(data)
    assert sum(a!=b for a,b in zip(data,patched.read_bytes()))==93
    sdk=root/'runtime/vendor-rootfs'
    cc=['arm-linux-gnueabi-gcc','-march=armv6','-mfloat-abi=soft','-marm','-Os','-ffreestanding',
        '-fno-builtin','-fno-stack-protector','-nostdlib','-Wl,--build-id=none']
    libs=['-L'+str(sdk/'usr/lib'),'-L'+str(sdk/'lib'),'-Wl,-rpath-link='+str(sdk/'usr/lib')+':'+str(sdk/'lib'),'-Wl,--no-as-needed']
    deps=['-l:libpthread.so.0','-l:libm.so.6','-l:libdl.so.2','-l:libc.so.6','-l:libgcc_s.so.1']
    caller=output/'sdk-ri-caller.so'
    subprocess.run(cc+['-fPIC','-shared',str(tests/'sdk-ri-caller.c')]+libs+['-lcstvout','-o',str(caller)],check=True)
    binaries=[]
    for name,late in [('sdk-ri-control',False),('sdk-ri-direct',False),('sdk-ri-late',True)]:
        binary=output/name
        subprocess.run(cc+['-fPIC','-no-pie','-Wl,-e,_start','-Wl,-E','-Wl,--dynamic-linker=/lib/ld-linux.so.3']+
            (['-DRI_LATE'] if late else [])+[str(tests/'sdk-ri-probe.c')]+([] if late else [str(tests/'sdk-ri-caller.c')])+
            libs+([] if late else ['-lcstvout'])+deps+['-o',str(binary)],check=True)
        elf=ELFFile(io.BytesIO(binary.read_bytes()))
        needed=[t.needed for t in elf.get_section_by_name('.dynamic').iter_tags() if t.entry.d_tag=='DT_NEEDED']
        assert ('libcstvout.so' in needed)==(not late)
        assert not any(rel['r_info_type']==20 for section in elf.iter_sections()
            if hasattr(section,'iter_relocations') for rel in section.iter_relocations())
        binaries.append(binary)
    outputs=[];snapshots=[{},{}]
    with tempfile.TemporaryDirectory() as temporary:
        jail=Path(temporary)/'root';shutil.copytree(sdk,jail,symlinks=True)
        shutil.copy2(shutil.which('qemu-arm-static'),jail/'qemu-arm-static')
        shutil.copy2(compat,jail/'usr/lib/libcnc-hdmi-compat.so')
        for binary in [caller,*binaries]:shutil.copy2(binary,jail/binary.name)
        for index,binary in enumerate(binaries):
            fixed=bool(index)
            shutil.copy2(patched if fixed else control,jail/'usr/lib/libcstvout.so')
            result=subprocess.run(['chroot',str(jail),'/qemu-arm-static','-cpu','arm1176',
                '-E','LD_LIBRARY_PATH=/usr/lib:/lib','-E','LD_BIND_NOW=1',
                '-E','LD_PRELOAD=/usr/lib/libcnc-hdmi-compat.so','/'+binary.name],capture_output=True,timeout=20)
            for suffix,data in [('bin',result.stdout),('log',result.stderr)]:
                p=output/(binary.name+'.'+suffix);p.write_bytes(data);outputs.append(p)
            assert result.returncode==0 and not result.stderr,(binary.name,result.returncode,result.stderr)
            assert len(result.stdout)==208*580,(binary.name,len(result.stdout))
            for cursor in range(0,len(result.stdout),580):
                record=struct.unpack_from('<17I',result.stdout,cursor);regs=result.stdout[cursor+68:cursor+580]
                id,hdmi,task,state,polls,waits,escape,encrypted,irq,commands,writes,invalid,trace,sleeps,usecs,long_delays,asserted=record
                timeout=fixed and id in (5,6)
                success=(id<7 and not timeout) or id==12
                error=3 if timeout or id==7 else 1 if id in (8,9) else 2 if id==10 else 5
                assert state==(10 if id==12 else 9 if success else 6 if task else error),(binary.name,record)
                assert asserted==int(id==12),(binary.name,record)
                assert (encrypted,irq,invalid)==(int(success),4 if success else 0,0),(binary.name,record)
                if id<7:
                    expected_polls=min([1,2,11,999,1000,1001,1001][id],1000 if fixed else 1001)
                    assert (polls,waits,escape)==(expected_polls,expected_polls-1,int(not fixed and id==6)),(binary.name,record)
                else:assert escape==0 and polls==int(id in (7,11,12)),(binary.name,record)
                key=(id,hdmi,task);value=(record,regs)
                if key in snapshots[fixed]:assert value==snapshots[fixed][key],(binary.name,key)
                snapshots[fixed][key]=value
    assert all(len(s)==52 for s in snapshots)
    unchanged=[]
    for key,value in snapshots[0].items():
        if key[0] not in (5,6):
            assert value==snapshots[1][key],('SDK handshake/latency changed',key)
            unchanged.append(list(key))
    evidence={'vectors':13,'modes':2,'direct_cases':208,'late_cases':208,'actual_sdk_task_ticks':208,
        'original_control_cases':208,'original_unbounded_escape_vector':6,'timeout_vectors':[5,6],
        'unchanged_vector_modes_entries':unchanged,'warmup_authentication_calls':12,
        'late_load_unload_cycles':4,'copy_relocations':False,'poll_limit':1000,'poll_delay_us':1000,
        'assembly_patch_verified':True,'external_branch_entries':incoming,
        'native_an_delay_us':1000000,'sdk_an_delay_us':10000,
        'hardware_tested':False,'main_application_started':False,
        'scope':'complete actual SDK authentication/key exchange/comparison and real task calls using explicit register/FIFO/receiver/clock/delay peers; CEC disabled, non-repeater and repeater part-one cases. Original infinite loop is released only by a visible fixture escape after 1000 polls; corrected calls must time out before it and never enable encryption or Ri interrupts. Success, last-poll readiness, late/missing readiness, mismatch, invalid BKSV and HPD exits checked; original complete traces/registers/delays unchanged for 44 vector/mode/entry combinations. Four successful warmups per probe establish SDK bookkeeping through real calls. No physical authentication/keys/timing, repeater part two/SHA, DDC-write failure propagation, pixels, full worker loop or application-startup proof'}
    path=output/'ri-evidence.json';path.write_text(json.dumps(evidence,indent=2)+'\n')
    header='static const unsigned int sdk_ri_records[2][13][17] = {\n'+',\n'.join('{'+',\n'.join(
        '{'+','.join(str(x)+'U' for x in snapshots[1][(id,hdmi,0)][0])+'}' for id in range(13))+'}' for hdmi in range(2))+'\n};\n'
    header+='static const unsigned char sdk_ri_registers[2][13][512] = {\n'+',\n'.join('{'+',\n'.join(
        '{'+','.join(str(x) for x in snapshots[1][(id,hdmi,0)][1])+'}' for id in range(13))+'}' for hdmi in range(2))+'\n};\n'
    return evidence,header,[assembly,obj,linked,raw,disassembly,control,caller,*binaries,*outputs,path,root/'modern/overlay/drivers/celestial/hdmi/cnc-hdmi-auth.h']
