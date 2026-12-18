"""Actual SDK DVI programming and caller, with real helper instruction bodies."""
from pathlib import Path
import io,json,shutil,struct,subprocess,tempfile
from elftools.elf.elffile import ELFFile

def run(root,tests,output,compat):
    # Keep all existing mode/table/EDID corrections for the negative control,
    # but hide the one new export. dladdr must then name the original SDK DVI
    # function. The saved SDK library bytes are never changed by this test.
    exports=output/'dvi-control.exports';recipe=output/'dvi-control-build.sh'
    exports.write_text((root/'modern/runtime/hdmi-vic.exports').read_text().replace(' siiTX_DVI_Init;',''))
    script=(root/'modern/runtime/build-hdmi-compat.sh').read_text()
    old='--version-script=/work/modern/runtime/hdmi-vic.exports';assert script.count(old)==1
    recipe.write_text(script.replace(old,'--version-script='+str(exports)))
    control=output/'dvi-control.so';subprocess.run(['bash',str(recipe),str(control)],check=True)
    sdk=root/'runtime/vendor-rootfs'
    cc=['arm-linux-gnueabi-gcc','-march=armv6','-mfloat-abi=soft','-marm','-Os','-ffreestanding',
        '-fno-builtin','-fno-stack-protector','-nostdlib','-Wl,--build-id=none']
    libs=['-L'+str(sdk/'usr/lib'),'-L'+str(sdk/'lib'),'-Wl,-rpath-link='+str(sdk/'usr/lib')+':'+str(sdk/'lib'),'-Wl,--no-as-needed']
    deps=['-l:libpthread.so.0','-l:libm.so.6','-l:libdl.so.2','-l:libc.so.6','-l:libgcc_s.so.1']
    caller=output/'sdk-dvi-caller.so'
    subprocess.run(cc+['-fPIC','-shared',str(tests/'sdk-dvi-caller.c')]+libs+['-lcstvout','-o',str(caller)],check=True)
    binaries=[]
    for name,flags,late in [('sdk-dvi-control',['-DDVI_CONTROL'],False),('sdk-dvi-direct',[],False),('sdk-dvi-late',['-DDVI_LATE'],True)]:
        binary=output/name;sources=[str(tests/'sdk-dvi-probe.c')]+([] if late else [str(tests/'sdk-dvi-caller.c')])
        subprocess.run(cc+['-fPIC','-no-pie','-Wl,-e,_start','-Wl,-E','-Wl,--dynamic-linker=/lib/ld-linux.so.3',*flags,*sources,*libs]+
            ([] if late else ['-lcstvout'])+deps+['-o',str(binary)],check=True)
        elf=ELFFile(io.BytesIO(binary.read_bytes()))
        needed=[t.needed for t in elf.get_section_by_name('.dynamic').iter_tags() if t.entry.d_tag=='DT_NEEDED']
        assert ('libcstvout.so' in needed)==(not late)
        assert not any(rel['r_info_type']==20 for section in elf.iter_sections()
            if hasattr(section,'iter_relocations') for rel in section.iter_relocations())
        binaries.append(binary)
    outputs=[];snapshots={};before={}
    with tempfile.TemporaryDirectory() as temporary:
        jail=Path(temporary)/'root';shutil.copytree(sdk,jail,symlinks=True)
        shutil.copy2(shutil.which('qemu-arm-static'),jail/'qemu-arm-static')
        for binary in [caller,*binaries]:shutil.copy2(binary,jail/binary.name)
        for index,binary in enumerate(binaries):
            shutil.copy2(control if not index else compat,jail/'usr/lib/libcnc-hdmi-compat.so')
            command=['chroot',str(jail),'/qemu-arm-static','-cpu','arm1176','-E','LD_LIBRARY_PATH=/usr/lib:/lib',
                '-E','LD_BIND_NOW=1','-E','LD_PRELOAD=/usr/lib/libcnc-hdmi-compat.so','/'+binary.name]
            result=subprocess.run(command,capture_output=True,timeout=20)
            for suffix,data in [('bin',result.stdout),('log',result.stderr)]:
                p=output/(binary.name+'.'+suffix);p.write_bytes(data);outputs.append(p)
            assert result.returncode==0 and not result.stderr,(binary.name,result.returncode,result.stderr)
            assert len(result.stdout)==(172 if not index else 188)*596,(binary.name,len(result.stdout))
            for cursor in range(0,len(result.stdout),596):
                r=struct.unpack_from('<13I',result.stdout,cursor);pre=result.stdout[cursor+52:cursor+68]
                state=result.stdout[cursor+68:cursor+84];regs=result.stdout[cursor+84:cursor+596]
                id,outer,provider,mode,encoding,observed,auth,resets,sleeps,usecs,invalid,trace,events=r
                assert provider==bool(index) and not invalid,(binary.name,r)
                key=(id,outer)
                if not index:
                    before[key]=(r,pre,state,regs);continue
                fail=id in (29,30) or 31<=id<=34;invalid_input=31<=id<=34
                expected=bytearray(pre);expected[7]=0 if fail else 1;expected[8]=0 if fail else 7
                if not invalid_input:expected[5]=0
                assert state==expected,(binary.name,r,pre.hex(),state.hex(),expected.hex())
                assert observed==(0xffffffff if invalid_input else encoding) and auth==(0 if fail else 6),(binary.name,r)
                assert resets==(0 if invalid_input else 2 if outer else 1),(binary.name,r)
                if invalid_input:assert not events and regs==bytes([0xa5])*512,(binary.name,r)
                elif fail:assert not (regs[8]&1) and not (regs[0x71]|regs[0x75]),(binary.name,r,regs[:256].hex())
                else:assert bool(regs[0x4a]&8)==(encoding>=2),(binary.name,r,regs[0x4a])
                value=(r,pre,state,regs)
                if key in snapshots:assert value==snapshots[key],(binary.name,key)
                snapshots[key]=value
    assert before[(35,0)][1][1]==0 and before[(35,0)][2][1]==2,'Original RGB overwrite missing'
    assert all(before[(id,0)][2][8]==7 and before[(id,0)][0][6]==6 for id in (29,30)), 'Original false-ready controls missing'
    unchanged=[]
    for key,value in before.items():
        r,pre,state,regs=value
        if pre[1]==2 and key[0] not in (29,30):
            new=snapshots[key];assert r[:2]+r[3:]==new[0][:2]+new[0][3:] and value[1:]==new[1:],('SDK success changed',key)
            unchanged.append(list(key))
    evidence={'vectors':42,'direct_cases':168,'late_cases':168,'actual_sdk_hdmi_entry_cases':40,
        'original_control_cases':172,'original_rgb_overwrite_vector':35,'original_false_ready_vectors':[29,30],
        'unchanged_success_vectors':unchanged,'late_load_unload_cycles':4,'copy_relocations':False,
        'hardware_tested':False,'main_application_started':False,
        'scope':'actual original SDK DVI init negative controls with all earlier corrections retained and only the new DVI export hidden; dladdr confirms function provider. Generated exact native DVI body delegates to real SDK video-path/DE/TMDS/PLL/interrupt helpers, with register/reset/CEC/elapsed-time peers. All public modes, seven encodings, extended rows, invalid indices, reserved-format readback and actual unsupported-PLL branch; original HDMI-init entry tested through its DVI PLT call. Full pre/post SDK state and two 256-byte banks captured, successful YCbCr traces unchanged; no physical reset, PLL lock, wire encoding, monitor/pixels or application startup proof'}
    path=output/'dvi-evidence.json';path.write_text(json.dumps(evidence,indent=2)+'\n')
    header='static const unsigned int sdk_dvi_records[42][13] = {\n'+',\n'.join('{'+','.join(str(x)+'U' for x in snapshots[(id,0)][0])+'}' for id in range(42))+'\n};\n'
    for name,position,length in [('pre',1,16),('states',2,16),('registers',3,512)]:
        header+='static const unsigned char sdk_dvi_'+name+'[42]['+str(length)+'] = {\n'+',\n'.join(
            '{'+','.join(str(x) for x in snapshots[(id,0)][position])+'}' for id in range(42))+'\n};\n'
    return evidence,header,[exports,recipe,control,Path(str(control)+'.json'),caller,*binaries,*outputs,path]
