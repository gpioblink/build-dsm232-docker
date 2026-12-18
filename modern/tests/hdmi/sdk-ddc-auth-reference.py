"""Real SDK write transport and authentication transfer-failure controls."""
from pathlib import Path
import io,json,shutil,struct,subprocess,tempfile
from elftools.elf.elffile import ELFFile

def run(root,tests,output,compat,patched,patch):
    guard=patch['auth_transfer_guard'];assembly=tests/'sdk-ddc-auth-guard.S'
    obj=output/'ddc-auth-guard.o';linked=output/'ddc-auth-guard.elf';raw=output/'ddc-auth-guard.bin'
    subprocess.run(['arm-linux-gnueabi-as','-o',str(obj),str(assembly)],check=True)
    subprocess.run(['arm-linux-gnueabi-ld','-e','auth_guard','--section-start=.text='+hex(guard['first_stub_vaddr']),'-o',str(linked),str(obj)],check=True)
    subprocess.run(['arm-linux-gnueabi-objcopy','-O','binary','-j','.text',str(linked),str(raw)],check=True)
    assert raw.read_bytes()==struct.pack('<'+'I'*len(guard['stub_words']),*guard['stub_words'])
    sdk=root/'runtime/vendor-rootfs';original=sdk/'usr/lib/libcstvout.so'
    before=bytearray(patched.read_bytes()[:patch['original_bytes']]);saved=original.read_bytes()
    before[28:32]=saved[28:32];before[44:46]=saved[44:46]
    for call in guard['calls']:
        address=call['call_vaddr'];before[address:address+4]=saved[address:address+4]
    assert sum(a!=b for a,b in zip(before,saved))==121
    control_sdk=output/'ddc-auth-control-sdk.so';control_sdk.write_bytes(before)
    exports=output/'ddc-auth-control.exports';recipe=output/'ddc-auth-control-build.sh'
    exports.write_text((root/'modern/runtime/hdmi-vic.exports').read_text().replace(' BlockWrite_MDDC;','').replace(' AreR0sMatch;',''))
    source=(root/'modern/runtime/build-hdmi-compat.sh').read_text();token='--version-script=/work/modern/runtime/hdmi-vic.exports'
    assert source.count(token)==1
    recipe.write_text(source.replace(token,'--version-script='+str(exports)))
    control_compat=output/'ddc-auth-control-compat.so'
    subprocess.run(['bash',str(recipe),str(control_compat)],check=True)
    cc=['arm-linux-gnueabi-gcc','-march=armv6','-mfloat-abi=soft','-marm','-Os','-ffreestanding',
        '-fno-builtin','-fno-stack-protector','-nostdlib','-Wl,--build-id=none']
    libs=['-L'+str(sdk/'usr/lib'),'-L'+str(sdk/'lib'),'-Wl,-rpath-link='+str(sdk/'usr/lib')+':'+str(sdk/'lib'),'-Wl,--no-as-needed']
    deps=['-l:libpthread.so.0','-l:libm.so.6','-l:libdl.so.2','-l:libc.so.6','-l:libgcc_s.so.1']
    caller=output/'sdk-ri-caller.so'
    subprocess.run(cc+['-fPIC','-shared',str(tests/'sdk-ri-caller.c')]+libs+['-lcstvout','-o',str(caller)],check=True)
    binaries=[]
    for profile in ['auth','write']:
      for variant in ['control','direct','late']:
        late=variant=='late';binary=output/('sdk-ddc-'+profile+'-'+variant)
        flags=['-DDDC_AUTH_FAULTS'] if profile=='auth' else ['-DDDC_WRITE_CASES']+(['-DWRITE_CONTROL'] if variant=='control' else [])
        subprocess.run(cc+['-fPIC','-no-pie','-Wl,-e,_start','-Wl,-E','-Wl,--dynamic-linker=/lib/ld-linux.so.3']+
            flags+(['-DRI_LATE'] if late else [])+[str(tests/'sdk-ri-probe.c')]+([] if late else [str(tests/'sdk-ri-caller.c')])+
            libs+([] if late else ['-lcstvout'])+deps+['-o',str(binary)],check=True)
        elf=ELFFile(io.BytesIO(binary.read_bytes()))
        assert ('libcstvout.so' in [t.needed for t in elf.get_section_by_name('.dynamic').iter_tags() if t.entry.d_tag=='DT_NEEDED'])==(not late)
        assert not any(rel['r_info_type']==20 for section in elf.iter_sections() if hasattr(section,'iter_relocations') for rel in section.iter_relocations())
        binaries.append((profile,variant,binary))
    paths=[];auth=[{},{}];writes=[{},{}]
    with tempfile.TemporaryDirectory() as temporary:
      jail=Path(temporary)/'root';shutil.copytree(sdk,jail,symlinks=True)
      shutil.copy2(shutil.which('qemu-arm-static'),jail/'qemu-arm-static');shutil.copy2(caller,jail/caller.name)
      for profile,variant,binary in binaries:
        fixed=variant!='control';shutil.copy2(binary,jail/binary.name)
        shutil.copy2(patched if fixed else control_sdk,jail/'usr/lib/libcstvout.so')
        shutil.copy2(compat if fixed else control_compat,jail/'usr/lib/libcnc-hdmi-compat.so')
        result=subprocess.run(['chroot',str(jail),'/qemu-arm-static','-cpu','arm1176','-E','LD_LIBRARY_PATH=/usr/lib:/lib',
            '-E','LD_BIND_NOW=1','-E','LD_PRELOAD=/usr/lib/libcnc-hdmi-compat.so','/'+binary.name],capture_output=True,timeout=30)
        for suffix,data in [('bin',result.stdout),('log',result.stderr)]:
            p=output/(binary.name+'.'+suffix);p.write_bytes(data);paths.append(p)
        assert result.returncode==0 and not result.stderr,(binary.name,result.returncode,result.stderr)
        print(profile,variant,'bytes',len(result.stdout))
        if profile=='auth':
          assert len(result.stdout)==480*596
          for offset in range(0,len(result.stdout),596):
            record=struct.unpack_from('<21I',result.stdout,offset);regs=result.stdout[offset+84:offset+596]
            key=record[:4]
            if key in auth[fixed]:assert auth[fixed][key]==(record,regs),(binary.name,key)
            auth[fixed][key]=(record,regs)
            assert not record[13] and not record[19],(binary.name,record)
            if fixed:
              stage,status,mode,entry=key
              expected=6 if entry else 3 if stage==6 else 7
              assert record[4]==expected and record[5:7]==(0,0) and record[7]==stage and record[10]==1 and record[11]==0,(binary.name,record)
            else:assert record[4]==9,(binary.name,record)
        else:
          records=list(struct.iter_unpack('<14I',result.stdout));assert len(records)==(84 if fixed else 76)
          for record in records:
            id=record[0]
            if id in writes[fixed]:assert writes[fixed][id]==record,(binary.name,id)
            writes[fixed][id]=record
            assert record[10]==int(not fixed and id in (13,19)),(binary.name,record)
            if fixed:
                assert record[1]==int(id in (7,8,9,10,11,12,13,14,15,16,19)),(binary.name,record)
                if id in (0,13,14,15,19,20):assert record[4:9]==(0,0,0,0,0),(binary.name,record)
            else:assert record[1]==0xa5,(binary.name,record)
    for id in (1,2,3,4,5,6,17,18):
        a,b=writes[0][id],writes[1][id];assert a[:1]+a[2:]==b[:1]+b[2:],('Successful SDK write trace changed',id,a,b)
    evidence={'auth_fault_vectors':28,'auth_direct_cases':480,'auth_late_cases':480,'auth_control_cases':480,
        'periodic_ri_cases_in_each_probe':32,'write_vectors':21,'write_direct_cases':84,'write_late_cases':84,'write_control_cases':76,
        'late_load_unload_cycles':4,'guard_page_inputs':True,'read_only_inputs':True,'assembly_patch_verified':True,
        'warmup_authentication_calls':12,'hardware_tested':False,'main_application_started':False,
        'scope':'real SDK write transport, Part-1 authentication and periodic Ri handler; all earlier corrections retained in controls. Register/FIFO/status/receiver/clock/delay peers, no physical authentication or driver startup proof. Six post-call guards plus checked write/Ri comparator stop failed transfers before receive-data consumption; old controls falsely remain authenticated. All successful original write traces and earlier normal-auth/Ri cases retained. Repeater SHA/part-two transfers, electrical timing and G-cluster startup remain unverified'}
    evidence_path=output/'ddc-auth-evidence.json';evidence_path.write_text(json.dumps(evidence,indent=2)+'\n')
    # Native tests consume direct-call and periodic-handler records only.
    keys=[key for key in sorted(auth[1]) if key[3] in (0,2)]
    header='static const unsigned int sdk_ddc_auth_records['+str(len(keys))+'][21] = {\n'+',\n'.join(
        '{'+','.join(str(x)+'U' for x in auth[1][key][0])+'}' for key in keys)+'\n};\n'
    header+='static const unsigned char sdk_ddc_auth_registers['+str(len(keys))+'][512] = {\n'+',\n'.join(
        '{'+','.join(str(x) for x in auth[1][key][1])+'}' for key in keys)+'\n};\n'
    header+='static const unsigned int sdk_ddc_write_records[21][14] = {\n'+',\n'.join(
        '{'+','.join(str(x)+'U' for x in writes[1][id])+'}' for id in range(21))+'\n};\n'
    return evidence,header,[assembly,obj,linked,raw,control_sdk,control_compat,Path(str(control_compat)+'.json'),exports,recipe,caller,*[b for p,v,b in binaries],*paths,evidence_path]
