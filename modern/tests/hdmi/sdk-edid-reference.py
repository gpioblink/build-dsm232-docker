"""Whole EDID acquisition/commit against actual original SDK ARM callers."""
from pathlib import Path
import io,json,shutil,struct,subprocess,tempfile
from elftools.elf.elffile import ELFFile

def block_bytes(id,block):
    b=bytearray(128)
    if not block:
        b[1:7]=b'\xff'*6;b[8:10]=b'\x12\x34';b[18]=2 if id==14 else 1;b[19]=2 if id==15 else 3
        b[20]=0x80;b[38:54]=b'\x01'*16
        b[126]=0 if id in (0,15) else 2 if id in (4,5) else 3 if id==6 else 255 if id==12 else 254 if id==13 else 1
    elif id in (5,6) and block==1:b[0:3]=bytes([0xf0,2,2])
    elif id==13 and block!=254:b[0:2]=bytes([0x70,block])
    else:
        b[0:2]=bytes([2,3]);b[3]=0x10 if id in (4,6) else 0x20
        physical={4:0x2300,5:0x3400,6:0x4500,13:0x7a00}.get(id,0x1200)
        data=bytearray()
        if id==2:data+=bytes.fromhex('65 aa bb cc fe dc')
        if not ((id==4 and block==1) or (id==6 and block==2) or id==16):
            data+=bytes([0x65,3,12,0,physical>>8,physical&255])
        if id==3:data+=bytes.fromhex('65 aa bb cc fe dc')
        b[2]=4+len(data);b[4:4+len(data)]=data
        if id==9:b[2]=10;b[4]=0x7f
    b[127]=(-sum(b[:127]))&255
    if (id==7 and block==0) or (id==8 and block==1):b[127]=(b[127]+1)&255
    return b

def expected(id):
    bad=id in (7,8,9,10,11,12,14)
    hdmi=id not in (0,15,16) and not bad
    state=0 if id==10 else 4 if hdmi else 5
    physical={4:0x2300,5:0x3400,6:0x4500,13:0x7a00}.get(id,0x1200) if hdmi else 0xffff
    video=(2 if id in (4,6) else 1) if hdmi and id!=17 else 0
    base=block_bytes(id,0)
    raw=b'' if bad else b''.join(block_bytes(id,i) for i in range(base[126]+1))
    commands=1 if id in (7,12,14) else 2 if id in (8,9,10) else base[126]+2
    digest=2166136261
    for byte in raw:digest=((digest^byte)*16777619)&0xffffffff
    record=(id,state,video,0,int(bad),len(raw),int(hdmi),physical>>8,physical&255,
        physical,1,0,0,0,commands,1 if id in (7,8,9,10,12,14) else 2,digest)
    full=bytearray([0xa5]*16);full[1]=0 if id==17 else 2;full[5]=video;full[6]=0;full[8]=state;full[14]=0;full[15]=1
    return record,bytes(full)

def run(root,tests,output,compat):
    sdk=root/'runtime/vendor-rootfs'
    cc=['arm-linux-gnueabi-gcc','-march=armv6','-mfloat-abi=soft','-marm','-Os','-ffreestanding',
        '-fno-builtin','-fno-stack-protector','-nostdlib','-Wl,--build-id=none']
    libs=['-L'+str(sdk/'usr/lib'),'-L'+str(sdk/'lib'),'-Wl,-rpath-link='+str(sdk/'usr/lib')+':'+str(sdk/'lib'),'-Wl,--no-as-needed']
    deps=['-l:libpthread.so.0','-l:libm.so.6','-l:libdl.so.2','-l:libc.so.6','-l:libgcc_s.so.1']
    caller=output/'sdk-edid-caller.so'
    subprocess.run(cc+['-fPIC','-shared',str(tests/'sdk-edid-caller.c')]+libs+['-lcstvout','-o',str(caller)],check=True)
    binaries=[]
    for name,flags,late in [('sdk-edid-before',['-DEDID_BEFORE'],False),('sdk-edid-direct',[],False),('sdk-edid-late',['-DEDID_LATE'],True)]:
        binary=output/name;sources=[str(tests/'sdk-edid-probe.c')]+([] if late else [str(tests/'sdk-edid-caller.c')])
        subprocess.run(cc+['-fPIC','-no-pie','-Wl,-e,_start','-Wl,-E','-Wl,--dynamic-linker=/lib/ld-linux.so.3',*flags,*sources,*libs]+
            ([] if late else ['-lcstvout'])+deps+['-o',str(binary)],check=True)
        elf=ELFFile(io.BytesIO(binary.read_bytes()))
        needed=[t.needed for t in elf.get_section_by_name('.dynamic').iter_tags() if t.entry.d_tag=='DT_NEEDED']
        assert ('libcstvout.so' in needed)==(not late)
        assert not any(rel['r_info_type']==20 for section in elf.iter_sections()
            if hasattr(section,'iter_relocations') for rel in section.iter_relocations()), 'SDK state must not use executable COPY relocations'
        binaries.append(binary)
    outputs=[];snapshots={}
    with tempfile.TemporaryDirectory() as temporary:
        jail=Path(temporary)/'root';shutil.copytree(sdk,jail,symlinks=True)
        shutil.copy2(shutil.which('qemu-arm-static'),jail/'qemu-arm-static');shutil.copy2(compat,jail/'usr/lib/libcnc-hdmi-compat.so')
        for binary in [caller,*binaries]:shutil.copy2(binary,jail/binary.name)
        for index,binary in enumerate(binaries):
            command=['chroot',str(jail),'/qemu-arm-static','-cpu','arm1176','-E','LD_LIBRARY_PATH=/usr/lib:/lib','-E','LD_BIND_NOW=1']
            if index:command+=['-E','LD_PRELOAD=/usr/lib/libcnc-hdmi-compat.so']
            result=subprocess.run(command+['/'+binary.name],capture_output=True,timeout=20)
            for suffix,data in [('bin',result.stdout),('log',result.stderr)]:
                p=output/(binary.name+'.'+suffix);p.write_bytes(data);outputs.append(p)
            assert result.returncode==0 and not result.stderr,(binary.name,result.returncode,result.stderr)
            assert len(result.stdout)==(36 if not index else 84)*88
            records=[]
            for cursor in range(0,len(result.stdout),88):
                task,*record=struct.unpack_from('<18I',result.stdout,cursor);state=result.stdout[cursor+72:cursor+88]
                records.append((task,tuple(record),state))
                if index:
                    assert (tuple(record),state)==expected(record[0]),(binary.name,task,record,state.hex(),expected(record[0]))
                    if record[0] in snapshots:assert snapshots[record[0]]==(tuple(record),state)
                    snapshots[record[0]]=(tuple(record),state)
            if not index:before={r[0]:r for _,r,_ in records[:9]}
    assert before[2][1]==5 and before[4][1]==5,('Original misclassification controls',before)
    assert before[7][1]==4 and before[8][1]==4,('Original checksum controls',before)
    assert any(r[11] for r in before.values()),'Original publication control did not reproduce'
    evidence={'vectors':18,'direct_cases':72,'late_cases':72,'actual_sdk_task_cases':24,
        'late_load_unload_cycles':4,'original_control_cases':36,'original_hdmi_misclassified_vectors':[2,4],
        'original_checksum_accepted_vectors':[7,8],'original_partial_publication_observed':True,
        'maximum_blocks':255,'copy_relocations':False,'hardware_tested':False,'main_application_started':False,
        'scope':'complete shared acquisition/validation/classification/raw-cache publication under original SDK glibc and ARM translation. Explicit synthetic sink behind real SDK master-DDC transport with MMIO/FIFO/status, HPD/interrupt/CEC and delays as peers; actual original EDIDProcessing controls and original siiTXTaskHandler calls through the new EDIDProcessing PLT binding. All 16 SDK state bytes, real getter/raw bytes, publication observation, segment reset, base confirmation and late scopes checked. No physical monitor/DDC/HPD/HDCP/CEC/pixels or main-app proof'}
    path=output/'edid-evidence.json';path.write_text(json.dumps(evidence,indent=2)+'\n')
    header='static const unsigned int sdk_edid_records[18][17] = {\n'+',\n'.join('{'+','.join(str(x)+'U' for x in snapshots[id][0])+'}' for id in range(18))+'\n};\n'
    header+='static const unsigned char sdk_edid_states[18][16] = {\n'+',\n'.join('{'+','.join(str(x) for x in snapshots[id][1])+'}' for id in range(18))+'\n};\n'
    return evidence,header,[caller,*binaries,*outputs,path]
