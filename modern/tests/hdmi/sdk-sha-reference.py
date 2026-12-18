"""Actual original/patched SDK repeater SHA, independent digest oracle and faults."""
from pathlib import Path
import hashlib,io,json,shutil,struct,subprocess,tempfile
from elftools.elf.elffile import ELFFile

def vectors():
    rows=[[count,0,0,0,0,0,0,0,0] for count in range(128)]
    for word in range(1,6):rows.append([127,0,0,0,0,0,0,word,0])
    for count in [13,127]:
        for address,occurrence,position in [(0x43,1,0),(0x43,1,64),(0x43,1,256),(0x43,1,632),
                (0x20,1,0),(0x20,1,4),(0x20,1,16)]:
            if address==0x43 and position>=count*5:continue
            budget=2*min(4,count*5-position) if address==0x43 else 8
            for delay in [1,budget-1,budget,budget+1]:
                rows.append([count,address,occurrence,position,delay,0,0,0,0])
            rows.append([count,address,occurrence,position,0,0,1,0,0])
            for status in [0x20,0x40,0x60,0x10,8,0x80]:rows.append([count,address,occurrence,position,0,status,0,0,0])
        for occurrence in [1,2,3]:
            for status in [0x20,0x40,0x60]:rows.append([count,0x41,occurrence,0,0,status,0,0,0])
            rows.append([count,0x41,occurrence,0,0,0,1,0,0])
    rows += [[13,0,0,0,0,0,0,0,hpd] for hpd in [1,2]]
    return [row+[mode] for mode in range(2) for row in rows]

def run(root,tests,output,compat,patched):
    rows=vectors();expected=[]
    for count in range(128):
        ksv=bytes([0xff,0xff,0x0f,0,0][(i+i//5)%5] for i in range(count*5))
        message=ksv+bytes([count,0x10|(count&7)])+bytes(0x31+i*17 for i in range(8))
        digest=hashlib.sha1(message).digest()
        expected.append(b''.join(digest[i:i+4][::-1] for i in range(0,20,4)))
    header='#ifndef CNC_SHA_VECTORS_H\n#define CNC_SHA_VECTORS_H\n#define CNC_SHA_VECTORS '+str(len(rows))+'\n'
    header+='static const unsigned int sha_vectors[CNC_SHA_VECTORS][10] = {\n'+',\n'.join('{'+','.join(map(str,r))+'}' for r in rows)+'\n};\n'
    header+='static const unsigned char sha_expected[128][20] = {\n'+',\n'.join('{'+','.join(map(str,r))+'}' for r in expected)+'\n};\n#endif\n'
    inputs=output/'sha-vectors.h';inputs.write_text(header)
    exports=output/'sha-control.exports';recipe=output/'sha-control-build.sh'
    text=(root/'modern/runtime/hdmi-vic.exports').read_text()
    for symbol in ['MDDCInitReadBlockFromFIFO','MDDCTakeBlockFromFIFO','SHAHandler']:text=text.replace(' '+symbol+';','')
    exports.write_text(text)
    source=(root/'modern/runtime/build-hdmi-compat.sh').read_text();token='--version-script=/work/modern/runtime/hdmi-vic.exports'
    assert source.count(token)==1
    recipe.write_text(source.replace(token,'--version-script='+str(exports)))
    control=output/'sha-control-compat.so';subprocess.run(['bash',str(recipe),str(control)],check=True)
    sdk=root/'runtime/vendor-rootfs'
    cc=['arm-linux-gnueabi-gcc','-march=armv6','-mfloat-abi=soft','-marm','-Os','-ffreestanding','-fno-builtin','-fno-stack-protector','-nostdlib','-Wl,--build-id=none','-I'+str(output)]
    libs=['-L'+str(sdk/'usr/lib'),'-L'+str(sdk/'lib'),'-Wl,-rpath-link='+str(sdk/'usr/lib')+':'+str(sdk/'lib'),'-Wl,--no-as-needed']
    deps=['-l:libpthread.so.0','-l:libm.so.6','-l:libdl.so.2','-l:libc.so.6','-l:libgcc_s.so.1']
    caller=output/'sdk-sha-caller.so'
    subprocess.run(cc+['-fPIC','-shared',str(tests/'sdk-sha-caller.c')]+libs+['-lcstvout','-o',str(caller)],check=True)
    binaries=[]
    for variant in ['control','direct','late']:
        late=variant=='late';binary=output/('sdk-sha-'+variant)
        subprocess.run(cc+['-fPIC','-no-pie','-Wl,-e,_start','-Wl,-E','-Wl,--dynamic-linker=/lib/ld-linux.so.3']+
            (['-DRI_LATE'] if late else [])+[str(tests/'sdk-sha-probe.c')]+([] if late else [str(tests/'sdk-sha-caller.c')])+
            libs+([] if late else ['-lcstvout'])+deps+['-o',str(binary)],check=True)
        elf=ELFFile(io.BytesIO(binary.read_bytes()))
        assert not any(rel['r_info_type']==20 for section in elf.iter_sections() if hasattr(section,'iter_relocations') for rel in section.iter_relocations())
        binaries.append((variant,binary))
    paths=[];snapshots=[{},{}]
    with tempfile.TemporaryDirectory() as temporary:
        jail=Path(temporary)/'root';shutil.copytree(sdk,jail,symlinks=True)
        shutil.copy2(shutil.which('qemu-arm-static'),jail/'qemu-arm-static');shutil.copy2(caller,jail/caller.name)
        shutil.copy2(patched,jail/'usr/lib/libcstvout.so')
        for variant,binary in binaries:
            fixed=variant!='control';shutil.copy2(binary,jail/binary.name)
            shutil.copy2(compat if fixed else control,jail/'usr/lib/libcnc-hdmi-compat.so')
            result=subprocess.run(['chroot',str(jail),'/qemu-arm-static','-cpu','arm1176','-E','LD_LIBRARY_PATH=/usr/lib:/lib',
                '-E','LD_BIND_NOW=1','-E','LD_PRELOAD=/usr/lib/libcnc-hdmi-compat.so','/'+binary.name],capture_output=True,timeout=60)
            for suffix,data in [('bin',result.stdout),('log',result.stderr)]:
                p=output/(binary.name+'.'+suffix);p.write_bytes(data);paths.append(p)
            assert result.returncode==0 and not result.stderr,(binary.name,result.returncode,result.stderr)
            assert len(result.stdout)==(len(rows)*2-4)*4*588,(binary.name,len(result.stdout))
            for offset in range(0,len(result.stdout),588):
                record=struct.unpack_from('<19I',result.stdout,offset);regs=result.stdout[offset+76:offset+588]
                key=record[:2]
                if fixed and key in snapshots[fixed]:assert snapshots[fixed][key]==(record,regs),(binary.name,key)
                snapshots[fixed][key]=(record,regs)
                if fixed:
                    id,task=key;count,address,occurrence,position,delay,status,starve,corrupt,hpd,mode=rows[id]
                    budget=2*min(4,count*5-position) if address==0x43 else 8
                    failed=bool(starve or status&0x70 or delay>budget)
                    expected_state=7 if failed else 13 if corrupt else 1 if hpd==1 else 5 if hpd else 9
                    if task and expected_state!=9:expected_state=6
                    assert record[2]==expected_state,(binary.name,record,rows[id])
                    assert record[3]==int(failed) and record[8:10]==(0,0),(binary.name,record,rows[id])
                    if failed or corrupt:assert record[4:6]==(0,0),(binary.name,record,rows[id])
                    elif not hpd:assert record[4:6]==(1,4),(binary.name,record,rows[id])
                    if not failed:
                        cache=bytes([0xff,0xff,0x0f,0,0][(i+i//5)%5] if i<count*5 else 0 for i in range(155))
                        h=2166136261
                        for value in cache:h=((h^value)*16777619)&0xffffffff
                        assert record[17]==h,(binary.name,'KSV cache',record,rows[id])
                    h=2166136261
                    for i in range(8):h=((h^(0x31+i*17))*16777619)&0xffffffff
                    assert record[18]==h,(binary.name,'M0 overwritten',record,rows[id])
            print(binary.name,'PASS',len(result.stdout)//588,'actual ARM calls')
    for id,row in enumerate(rows):
        if not any(row[1:9]):
            for task in [0,1]:
                old,new=snapshots[0][id,task],snapshots[1][id,task]
                if row[0]==64 or row[0]>=66:
                    assert old[0][2]==(6 if task else 13) and new[0][2]==9,('original SHA/KSV-cache defects',id,task)
                else:
                    assert old[0][2]==9 and old[1]==new[1],('positive original comparison',id,task,old[0],new[0])
        if row[0]==13 and row[5]&0x70:
            for task in [0,1]:
                assert snapshots[0][id,task][0][2]==9,('old control must expose ignored transfer errors',id,task)
        if row[0]==13 and row[1] in (0x43,0x20) and row[6]:
            assert snapshots[0][id,0][0][8]>0,('old control must read unavailable FIFO bytes',id)
    direct=[snapshots[1][id,0] for id in range(len(rows))]
    native='static const unsigned int sdk_sha_records[CNC_SHA_VECTORS][19] = {\n'+',\n'.join('{'+','.join(str(x)+'U' for x in r)+'}' for r,g in direct)+'\n};\n'
    native+='static const unsigned char sdk_sha_registers[CNC_SHA_VECTORS][512] = {\n'+',\n'.join('{'+','.join(map(str,g))+'}' for r,g in direct)+'\n};\n'
    evidence={'vectors':len(rows),'all_device_counts':128,'modes':2,'direct_cases':(len(rows)*2-4)*4,'late_cases':(len(rows)*2-4)*4,
        'original_control_cases':(len(rows)*2-4)*4,'late_load_unload_cycles':4,'independent_digest_oracle':'Python hashlib.sha1; KSV list + Bstatus + synthetic M0, V words little endian',
        'hardware_tested':False,'main_application_started':False,'scope':'Complete native/generated-SDK repeater SHA and actual SDK task consumption; synthetic receiver/FIFO/register/time peers, 16-bit KSV stream counts, every 0..127 device count and padding boundary, each V word mismatch, FIFO wait boundaries and starvation, NOACK/stuck bus and HPD exits. Not physical HDCP/keys/timing or application startup proof'}
    p=output/'sha-evidence.json';p.write_text(json.dumps(evidence,indent=2)+'\n')
    return evidence,native,[inputs,exports,recipe,control,Path(str(control)+'.json'),caller,*[b for v,b in binaries],*paths,p]
