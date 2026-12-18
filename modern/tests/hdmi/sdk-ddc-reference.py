"""Actual SDK ARM DDC negative controls and shared production transport."""
from pathlib import Path
import io,json,resource,shutil,struct,subprocess,tempfile
from elftools.elf.elffile import ELFFile

def expected(id):
    lengths=[0,1,8,128,253,255,4,4,4,4,4,4,4,4,4,4,4,4,4,4,0,0]
    n=lengths[id];err=rem=0;reads=fifo=n;statuses=1;delays=0;writes=3;cp=enc=0
    api=int(17<=id<=20)
    if id==6:delays=2;fifo+=2
    if id in (7,18):err=1;rem=n;reads=0;fifo=delays=7
    if id==8:err=1;rem=2;reads=2;fifo=9;delays=7
    if id in (9,19):err=1;cp=enc=1
    if id in (10,11,14):err=1
    if id==12:err=1;statuses=8;delays=7
    if id==13:statuses=3;delays=2
    if err and not cp:writes+=3
    if id in (0,15,16,20,21):
        reads=fifo=statuses=delays=writes=0;rem=0xa5 if id==20 else n
        err=0xa5 if id==20 else int(id!=0)
    return (id,api,(0 if id==20 else err) if api else 0xffffffff,err,rem,reads,fifo,statuses,delays,delays*1200,writes,cp,enc,0)

def run(root,tests,output,compat):
    sdk=root/'runtime/vendor-rootfs'
    cc=['arm-linux-gnueabi-gcc','-march=armv6','-mfloat-abi=soft','-marm','-Os',
        '-ffreestanding','-fno-builtin','-fno-stack-protector','-nostdlib','-Wl,--build-id=none']
    libs=['-L'+str(sdk/'usr/lib'),'-L'+str(sdk/'lib'),'-Wl,-rpath-link='+str(sdk/'usr/lib')+':'+str(sdk/'lib'),'-Wl,--no-as-needed']
    deps=['-l:libpthread.so.0','-l:libm.so.6','-l:libdl.so.2','-l:libc.so.6','-l:libgcc_s.so.1']
    caller=output/'sdk-ddc-caller.so'
    subprocess.run(cc+['-fPIC','-shared',str(tests/'sdk-ddc-caller.c')]+libs+['-lcstvout','-o',str(caller)],check=True)
    binaries=[]
    for name,flags,late in [('sdk-ddc-before',['-DDDC_BEFORE'],False),('sdk-ddc-zero',['-DDDC_ZERO'],False),
                            ('sdk-ddc-direct',[],False),('sdk-ddc-late',['-DDDC_LATE'],True)]:
        binary=output/name
        sources=[str(tests/'sdk-ddc-probe.c')]+([] if late else [str(tests/'sdk-ddc-caller.c')])
        subprocess.run(cc+['-fno-pie','-no-pie','-Wl,-e,_start','-Wl,-E',
            '-Wl,--dynamic-linker=/lib/ld-linux.so.3',*flags,*sources,*libs]+
            ([] if late else ['-lcstvout'])+deps+['-o',str(binary)],check=True)
        elf=ELFFile(io.BytesIO(binary.read_bytes()))
        needed=[t.needed for t in elf.get_section_by_name('.dynamic').iter_tags() if t.entry.d_tag=='DT_NEEDED']
        assert ('libcstvout.so' in needed)==(not late)
        binaries.append(binary)
    outputs=[];snapshots={}
    with tempfile.TemporaryDirectory() as temporary:
        jail=Path(temporary)/'root';shutil.copytree(sdk,jail,symlinks=True)
        shutil.copy2(shutil.which('qemu-arm-static'),jail/'qemu-arm-static')
        shutil.copy2(compat,jail/'usr/lib/libcnc-hdmi-compat.so')
        for binary in [caller,*binaries]:shutil.copy2(binary,jail/binary.name)
        for index,binary in enumerate(binaries):
            command=['chroot',str(jail),'/qemu-arm-static','-cpu','arm1176',
                '-E','LD_LIBRARY_PATH=/usr/lib:/lib','-E','LD_BIND_NOW=1']
            if index>=2:command+=['-E','LD_PRELOAD=/usr/lib/libcnc-hdmi-compat.so']
            result=subprocess.run(command+['/'+binary.name],capture_output=True,timeout=15,
                preexec_fn=lambda:resource.setrlimit(resource.RLIMIT_CORE,(0,0)))
            for suffix,data in [('bin',result.stdout),('log',result.stderr)]:
                p=output/(binary.name+'.'+suffix);p.write_bytes(data);outputs.append(p)
            if index==1:
                assert result.returncode in (-11,139) and not result.stdout,(result.returncode,result.stderr)
                zero_returncode=result.returncode
                continue
            assert result.returncode==0 and not result.stderr,(binary.name,result.returncode,result.stderr)
            records=list(struct.iter_unpack('<17I',result.stdout));assert len(records)==(72 if index==0 else 88)
            ids=[i for i in range(22) if index or i not in (0,16,20,21)]
            assert [r[0] for r in records]==ids*4
            if index:
                for record in records:assert record[:14]==expected(record[0]),(binary.name,record,expected(record[0]))
                # Every repeated/direct/late call must have identical full
                # command traces, output bytes and remaining header bytes.
                for record in records:
                    if record[0] in snapshots:assert record==snapshots[record[0]],(binary.name,record)
                    else:snapshots[record[0]]=record
            else:original={r[0]:r for r in records[:18]}
    mismatches=[id for id,r in original.items() if r[:14]!=expected(id)]
    assert {4,9,15,18,19}<=set(mismatches),('Missing SDK negative controls',mismatches,original)
    unchanged=[1,2,3,5,6,17]
    for id in unchanged:assert original[id]==snapshots[id],('Successful SDK trace changed',id,original[id],snapshots[id])
    evidence={'vectors':22,'direct_cases':88,'late_cases':88,'late_load_unload_cycles':4,
        'original_control_cases':72,'original_mismatch_vectors':mismatches,
        'original_zero_length_guard_returncode':zero_returncode,'unchanged_success_vectors':unchanged,
        'guard_page_after_requested_bytes':True,'hardware_tested':False,'main_application_started':False,
        'sdk_poll_delay_us':1200,'native_poll_delay_us':2000,
        'scope':'actual original SDK ARM BlockRead_MDDC and BlockReadEDID controls; real guard-page zero-count SIGSEGV, 253-byte counter wrap, ignored high count, status failure and ignored EDID return reproduced. Shared production transport passes original-glibc initial and RTLD_LOCAL/GLOBAL late SDK scopes with four unload cycles. All MMIO/FIFO/status, CP/encryption and elapsed delay are capture fixtures; original successful full command/output/header traces are compared exactly. No physical DDC timing, EDID classification, HDCP authentication, HDMI pixels or application startup proof'}
    path=output/'ddc-evidence.json';path.write_text(json.dumps(evidence,indent=2)+'\n')
    header='static const unsigned int sdk_ddc_records[22][17] = {\n'+',\n'.join(
        '{'+','.join(str(x)+'U' for x in snapshots[id])+'}' for id in range(22))+'\n};\n'
    return evidence,header,[caller,*binaries,*outputs,path]
