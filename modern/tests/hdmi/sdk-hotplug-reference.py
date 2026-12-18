"""Complete original SDK ticks, including initialization and lost HPD edges."""
from pathlib import Path
import io, json, shutil, struct, subprocess, tempfile
from elftools.elf.elffile import ELFFile

def run(root, tests, output, compat):
    exports = output/'hotplug-control.exports'
    exports.write_text((root/'modern/runtime/hdmi-vic.exports').read_text().replace(' siiTXTaskHandler;', ''))
    recipe = output/'hotplug-control-build.sh'
    script = (root/'modern/runtime/build-hdmi-compat.sh').read_text()
    original = '--version-script=/work/modern/runtime/hdmi-vic.exports'
    assert script.count(original) == 1
    recipe.write_text(script.replace(original, '--version-script='+str(exports)))
    control = output/'hotplug-control.so'
    subprocess.run(['bash', str(recipe), str(control)], check=True)
    sdk = root/'runtime/vendor-rootfs'
    cc = ['arm-linux-gnueabi-gcc','-march=armv6','-mfloat-abi=soft','-marm','-Os','-ffreestanding',
          '-fno-builtin','-fno-stack-protector','-nostdlib','-Wl,--build-id=none']
    libs = ['-L'+str(sdk/'usr/lib'),'-L'+str(sdk/'lib'),'-Wl,-rpath-link='+str(sdk/'usr/lib')+':'+str(sdk/'lib'),'-Wl,--no-as-needed']
    deps = ['-l:libpthread.so.0','-l:libm.so.6','-l:libdl.so.2','-l:libc.so.6','-l:libgcc_s.so.1']
    caller = output/'sdk-hotplug-caller.so'
    subprocess.run(cc+['-fPIC','-shared',str(tests/'sdk-hotplug-caller.c')]+libs+['-lcstvout','-o',str(caller)],check=True)
    binaries = []
    for name, late in [('sdk-hotplug-control',False),('sdk-hotplug-direct',False),('sdk-hotplug-late',True)]:
        binary = output/name
        sources = [str(tests/'sdk-hotplug-probe.c')]+([] if late else [str(tests/'sdk-hotplug-caller.c')])
        subprocess.run(cc+['-fPIC','-no-pie','-Wl,-e,_start','-Wl,-E','-Wl,--dynamic-linker=/lib/ld-linux.so.3']+
            (['-DPLUG_LATE'] if late else [])+sources+libs+([] if late else ['-lcstvout'])+deps+['-o',str(binary)],check=True)
        elf = ELFFile(io.BytesIO(binary.read_bytes()))
        needed = [t.needed for t in elf.get_section_by_name('.dynamic').iter_tags() if t.entry.d_tag=='DT_NEEDED']
        assert ('libcstvout.so' in needed) == (not late)
        assert not any(rel['r_info_type']==20 for section in elf.iter_sections()
            if hasattr(section,'iter_relocations') for rel in section.iter_relocations())
        binaries.append(binary)
    paths = []; snapshots = [{},{}]
    with tempfile.TemporaryDirectory() as temporary:
        jail = Path(temporary)/'root'; shutil.copytree(sdk,jail,symlinks=True)
        shutil.copy2(shutil.which('qemu-arm-static'),jail/'qemu-arm-static')
        for binary in [caller,*binaries]: shutil.copy2(binary,jail/binary.name)
        for index,binary in enumerate(binaries):
            patched = bool(index)
            shutil.copy2(compat if patched else control,jail/'usr/lib/libcnc-hdmi-compat.so')
            result = subprocess.run(['chroot',str(jail),'/qemu-arm-static','-cpu','arm1176',
                '-E','LD_LIBRARY_PATH=/usr/lib:/lib','-E','LD_BIND_NOW=1',
                '-E','LD_PRELOAD=/usr/lib/libcnc-hdmi-compat.so','/'+binary.name],capture_output=True,timeout=20)
            for suffix,data in [('bin',result.stdout),('log',result.stderr)]:
                path=output/(binary.name+'.'+suffix);path.write_bytes(data);paths.append(path)
            assert result.returncode==0 and not result.stderr,(binary.name,result.returncode,result.stderr)
            assert len(result.stdout)==112*96,(binary.name,len(result.stdout))
            for cursor in range(0,len(result.stdout),96):
                scenario,*record = struct.unpack_from('<20I',result.stdout,cursor)
                state = result.stdout[cursor+80:cursor+96]
                step,ready,mode,auth,length,rawhash,physical,cec,commands,resets,on,off,power,mask,invalid,samples,waits,usecs,provider = record
                assert not invalid and provider==patched,(binary.name,scenario,record)
                key = (scenario,step); value = (record,state)
                if key in snapshots[patched]: assert value==snapshots[patched][key],(binary.name,key)
                snapshots[patched][key] = value
                if step in (0,3) or (patched and step==5):
                    assert (ready,mode)==(0,0) and not (power&1),(binary.name,scenario,record)
                if step==1 and scenario==3:
                    assert (ready,mode,length,resets)==(0,0,0,0),(binary.name,scenario,record)
                if (step==1 and scenario==0) or (step==2 and scenario in (0,3)) or (step==6 and patched):
                    assert (ready,mode,length,physical,cec)==(6,2,256,0x1200,0x120001),(binary.name,scenario,record)
                if (step in (1,2) and scenario in (1,2)) or step==4 or (not patched and step in (5,6)):
                    assert (ready,mode)==(7,1) and physical==0xffff and cec==0xffff00,(binary.name,scenario,record)
                    assert length==(0 if step in (1,2) and scenario==2 else 128),(binary.name,scenario,record)
                expected = bytes([2,2,0,0,1,1 if ready==6 or (step==3 and scenario in (0,3)) else 0,0,mode,ready,1,2,11,1,1,0,0])
                assert state==expected,(binary.name,scenario,record,state.hex(),expected.hex())
    for scenario in range(4):
        old = snapshots[0][(scenario,5)][0]; new = snapshots[1][(scenario,5)][0]
        assert old[1:3]==[7,1] and old[12]&1 and old[11]==1
        assert new[1:3]==[0,0] and not new[12]&1 and new[11]==2
        old_next=snapshots[0][(scenario,6)][0]; new_next=snapshots[1][(scenario,6)][0]
        assert old_next[8:12]==old[8:12] and old_next[4]==128
        assert new_next[8]==new[8]+3 and new_next[9]==new[9]+1 and new_next[10]==new[10]+1
    evidence = {'scenarios':4,'steps_per_scenario':7,'direct_task_ticks':112,'late_task_ticks':112,
        'original_control_ticks':112,'lost_edge_failure_scenarios':[0,1,2,3],
        'late_load_unload_cycles':4,'copy_relocations':False,'hardware_tested':False,'main_application_started':False,
        'scope':'complete original SDK task, interrupt, HPD debounce, checked EDID/DDC and real HDMI/DVI audio/video/packet initialization bodies; explicit register/FIFO/sink/reset/clock/time peers, CEC/HDCP disabled as selected policy. Negative control hides only the task export and retains earlier corrections. Lost interrupt disconnect then a different HDMI sink reproduces a stale DVI link/cache; corrected poll powers down then reacquires/reinitializes. Original DVI rereads and borrowed raw-cache lifetime retained. Not a physical transmitter, firmware, IRQ timing, monitor/pixels, complete SDK worker or application startup test'}
    path=output/'hotplug-evidence.json';path.write_text(json.dumps(evidence,indent=2)+'\n')
    return evidence,[exports,recipe,control,Path(str(control)+'.json'),caller,*binaries,*paths,path]
