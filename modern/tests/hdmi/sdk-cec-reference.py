"""CEC parser regression through the actual SDK loader, including late scopes."""
from pathlib import Path
import io,json,shutil,struct,subprocess,tempfile
from elftools.elf.elffile import ELFFile

def run(root,tests,output,compat):
    sdk=root/'runtime/vendor-rootfs'
    cc=['arm-linux-gnueabi-gcc','-march=armv6','-mfloat-abi=soft','-marm','-Os',
        '-ffreestanding','-fno-builtin','-fno-stack-protector','-nostdlib','-Wl,--build-id=none']
    libs=['-L'+str(sdk/'usr/lib'),'-L'+str(sdk/'lib'),
          '-Wl,-rpath-link='+str(sdk/'usr/lib')+':'+str(sdk/'lib'),'-Wl,--no-as-needed']
    deps=['-l:libpthread.so.0','-l:libm.so.6','-l:libdl.so.2','-l:libc.so.6','-l:libgcc_s.so.1']
    caller=output/'sdk-cec-caller.so'
    subprocess.run(cc+['-fPIC','-shared',str(tests/'sdk-cec-caller.c')]+libs+['-lcstvout','-o',str(caller)],check=True)
    binaries=[]
    for name,count,late in [('sdk-cec-before',7,False),('sdk-cec-direct',16,False),('sdk-cec-late',16,True)]:
        binary=output/name
        sources=[str(tests/'sdk-cec-probe.c')]+([] if late else [str(tests/'sdk-cec-caller.c')])
        subprocess.run(cc+['-fno-pie','-no-pie','-Wl,-e,_start','-Wl,-E',
            '-Wl,--dynamic-linker=/lib/ld-linux.so.3','-DCEC_COUNT='+str(count)]+(['-DCEC_LATE'] if late else [])+
            sources+libs+([] if late else ['-lcstvout'])+deps+['-o',str(binary)],check=True)
        elf=ELFFile(io.BytesIO(binary.read_bytes()))
        needed=[t.needed for t in elf.get_section_by_name('.dynamic').iter_tags() if t.entry.d_tag=='DT_NEEDED']
        assert ('libcstvout.so' in needed) is not late
        binaries.append(binary)
    normal=(0,1,0x12,0x30,0x1230,1)
    empty=(0,0,0xa5,0xa5,0x2000,0)
    invalid=(255,0xa5,0xa5,0xa5,0x2000,0)
    expected=[empty,normal,normal,normal,normal,normal,(0,1,0x12,0x30,0x1230,0),
              empty,invalid,invalid,invalid,invalid,normal,empty,invalid,normal]
    outputs=[]
    with tempfile.TemporaryDirectory() as temporary:
        jail=Path(temporary)/'root';shutil.copytree(sdk,jail,symlinks=True)
        shutil.copy2(shutil.which('qemu-arm-static'),jail/'qemu-arm-static')
        shutil.copy2(compat,jail/'usr/lib/libcnc-hdmi-compat.so')
        for binary in [caller,*binaries]:shutil.copy2(binary,jail/binary.name)
        for binary,count,preload in [(binaries[0],7,False),(binaries[1],16,True),(binaries[2],16,True)]:
            command=['chroot',str(jail),'/qemu-arm-static','-cpu','arm1176',
                '-E','LD_LIBRARY_PATH=/usr/lib:/lib','-E','LD_BIND_NOW=1']
            if preload:command+=['-E','LD_PRELOAD=/usr/lib/libcnc-hdmi-compat.so']
            result=subprocess.run(command+['/'+binary.name],capture_output=True,timeout=15)
            for suffix,data in [('bin',result.stdout),('log',result.stderr)]:
                path=output/(binary.name+'.'+suffix);path.write_bytes(data);outputs.append(path)
            assert result.returncode==0 and not result.stderr,(binary.name,result.returncode,result.stderr)
            records=list(struct.iter_unpack('<7I',result.stdout));assert len(records)==count*4
            mismatches=[]
            for i,record in enumerate(records):
                assert record[0]==i%count
                if record[1:]!=expected[i%count]:mismatches.append(i%count)
            if preload:assert not mismatches,(binary.name,mismatches,records)
            else:
                before=sorted(set(mismatches))
                assert 2 in before and 3 in before,('Original SDK no longer reproduces vendor-PA bug',records)
    evidence={'vectors':16,'direct_cases':64,'late_cases':64,'late_load_unload_cycles':4,
        'original_control_cases':28,'original_mismatch_vectors':before,
        'guard_page_after_bytes':128,'hardware_tested':False,'main_application_started':False,
        'scope':'actual unchanged SDK ARM Parse861CEC negative controls; shared native CEC parser through original glibc 2.11.1 initial and RTLD_LOCAL/GLOBAL late SDK client scopes, two unload/reopen cycles each. Exact three-byte SDK state and capture-only physical CEC access/diagnostic callbacks; real mmap/mprotect puts each 128-byte input immediately before PROT_NONE, input immutability and whole-block commit checked. No DDC acquisition, CEC bus, transmitter state machine, physical display or application startup proof'}
    path=output/'cec-evidence.json';path.write_text(json.dumps(evidence,indent=2)+'\n')
    return evidence,[caller,*binaries,*outputs,path]
