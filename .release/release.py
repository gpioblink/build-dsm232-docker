#!/usr/bin/env python3
"""Prepare/recover source-only Actions inputs and verify release artifact identity."""
import argparse,hashlib,json,pathlib,re,shutil,subprocess,sys,tarfile,zipfile
BASE='c25b4b200beecbc2092c1cc4a8ac21e59cd2e0e6'
REPOSITORY='gpioblink/build-dsm232-docker'
HERE=pathlib.Path(__file__).resolve().parent

def run(*args,cwd=None):
    return subprocess.check_output(args,cwd=cwd,text=True).strip()
def sha(path):
    h=hashlib.sha256()
    with pathlib.Path(path).open('rb') as f:
        for block in iter(lambda:f.read(1024*1024),b''):h.update(block)
    return h.hexdigest()
def load(path):return json.loads(pathlib.Path(path).read_text())
def write(path,data):pathlib.Path(path).write_text(json.dumps(data,indent=2)+'\n')
def require_commit(value):
    if not re.fullmatch('[0-9a-f]{40}',value):raise ValueError('Expected a full commit SHA')
    return value

def stage(args):
    repo=pathlib.Path(args.source).resolve();ref=args.ref
    if not re.fullmatch('[A-Za-z0-9_./-]+',ref) or ref.startswith('-'):raise ValueError('Invalid source ref')
    commit=require_commit(run('git','rev-parse',ref,cwd=repo))
    if run('git','rev-parse','HEAD',cwd=repo)!=commit:raise ValueError('Select the checked-out source ref')
    if run('git','status','--porcelain','--untracked-files=all',cwd=repo):raise ValueError('Source checkout must be clean')
    subprocess.run(['git','merge-base','--is-ancestor',BASE,commit],cwd=repo,check=True)
    versions=load(repo/'modern/versions.json')
    if versions['kernel']!='7.3':raise ValueError('This workflow is for full-port 7.3')
    # The bundle excludes other branches and pre-existing public history. Reject
    # device backups, build output and SDK blobs from all included named objects.
    objects=run('git','rev-list','--objects',commit,'^'+BASE,cwd=repo).splitlines()
    for item in objects:
        fields=item.split(' ',1)
        if len(fields)!=2 or not fields[1]:continue
        p=pathlib.PurePosixPath(fields[1])
        if p.parts[0] in ('runtime','kernel','recovery-private') or p.parts[0].startswith('build-') or p.suffix.lower() in ('.bin','.rar','.img','.zip','.so','.a'):
            raise ValueError('Non-source history object: '+str(p))
    output=pathlib.Path(args.output).resolve()
    if output.exists() and any(output.iterdir()):raise ValueError('Staging output must be empty')
    (output/'.release').mkdir(parents=True,exist_ok=True)
    (output/'.github/workflows').mkdir(parents=True)
    bundle=output/'.release/source.bundle'
    subprocess.run(['git','bundle','create',str(bundle),ref,'^'+BASE],cwd=repo,check=True)
    request={'schema':1,'repository':REPOSITORY,'kernel':'7.3','profile':'cameohax-gui',
        'source_ref':ref,'source_commit':commit,'source_tree':run('git','rev-parse',commit+'^{tree}',cwd=repo),
        'source_base':BASE,'source_bundle_sha256':sha(bundle),'publish_release':bool(args.packaging),
        'release_tag':'dsm232-7.3-cameohax-'+commit[:12],
        'release_title':'DSM-232 Linux 7.3 cameo-hack USB ('+commit[:12]+')',
        'prerelease':True,'expected_artifacts':{}}
    if bool(args.packaging)!=bool(args.hardware_results):raise ValueError('Publication needs both packaging and hardware evidence')
    if args.packaging:
        package=load(args.packaging)
        # The source stamp is carried in the package and actual initramfs.
        if package.get('source_commit')!=commit or package.get('source_tree')!=request['source_tree']:raise ValueError('Packaging manifest does not identify selected source commit/tree')
        for name,key in [('kernel','kernel_sha256'),('factory','factory_sha256'),('zip','zip_sha256')]:
            digest=package[key]
            if not re.fullmatch('[0-9a-f]{64}',digest):raise ValueError('Invalid packaging SHA-256')
            request['expected_artifacts'][name]=digest
        hardware=load(args.hardware_results)
        if hardware.get('source_commit')!=commit or hardware.get('source_tree')!=request['source_tree'] or hardware.get('publication_approved') is not True:
            raise ValueError('Root completion audit must explicitly approve publication for this commit')
        if hardware.get('kernel_sha256')!=request['expected_artifacts']['kernel'] or hardware.get('factory_sha256')!=request['expected_artifacts']['factory']:
            raise ValueError('Audit is for a different runtime/installer image')
        shutil.copyfile(args.hardware_results,output/'.release/hardware-results.json')
        request['hardware_results_sha256']=sha(output/'.release/hardware-results.json')
    for name in ['release.py','build-ci.sh','publish-ci.sh','README.md','inputs.json']:
        shutil.copyfile(HERE/name,output/'.release'/name)
    shutil.copyfile(HERE/'dsm232-release.yml',output/'.github/workflows/dsm232-release.yml')
    write(output/'.release/request.json',request)
    print(json.dumps({'output':str(output),'request':request,'source_bundle_bytes':bundle.stat().st_size},indent=2))

def import_source(args):
    bootstrap=pathlib.Path(args.bootstrap).resolve();request=load(bootstrap/'.release/request.json')
    if request['repository']!=REPOSITORY or request['kernel']!='7.3' or request['prerelease'] is not True:raise ValueError('Unsupported request')
    for name in ('source_commit','source_tree','source_base'):require_commit(request[name])
    bundle=bootstrap/'.release/source.bundle'
    if sha(bundle)!=request['source_bundle_sha256']:raise ValueError('Source bundle hash differs')
    subprocess.run(['git','bundle','verify',str(bundle)],cwd=bootstrap,check=True)
    subprocess.run(['git','fetch',str(bundle),request['source_ref']],cwd=bootstrap,check=True)
    if run('git','rev-parse','FETCH_HEAD',cwd=bootstrap)!=request['source_commit']:raise ValueError('Bundle advertised a different commit')
    if run('git','rev-parse',request['source_commit']+'^{tree}',cwd=bootstrap)!=request['source_tree']:raise ValueError('Source tree differs')
    dest=pathlib.Path(args.destination).resolve()
    subprocess.run(['git','worktree','add','--detach',str(dest),request['source_commit']],cwd=bootstrap,check=True)
    print(dest)

def collect(args):
    source=pathlib.Path(args.source).resolve();bootstrap=pathlib.Path(args.bootstrap).resolve();out=pathlib.Path(args.output).resolve();out.mkdir(exist_ok=True,parents=True)
    request=load(bootstrap/'.release/request.json');package=load(source/'app-modern/packaging.json');verification=load(source/'build-modern-vendor/verification.json')
    if run('git','rev-parse','HEAD',cwd=source)!=request['source_commit']:raise ValueError('Wrong source checkout')
    if run('git','status','--porcelain','--untracked-files=no',cwd=source):raise ValueError('Tracked source changed during CI build')
    if package.get('source_commit')!=request['source_commit'] or package.get('source_tree')!=request['source_tree']:raise ValueError('Package does not contain selected build commit/tree')
    zipped=list((source/'app-modern').glob('dsm232-7.3.0-gui-telnet-usb-'+request['source_commit'][:12]+'.zip'))
    if len(zipped)!=1:raise ValueError('Expected one uniquely named USB image')
    paths={'kernel':source/'build-modern-vendor/uImage','factory':source/'app-modern/usb/cameo_factory/factory.img','zip':zipped[0]}
    hashes={name:sha(path) for name,path in paths.items()}
    for name,digest in hashes.items():
        if package[name+'_sha256']!=digest:raise ValueError('Packaging artifact hash differs: '+name)
    if verification['sha256']['uImage']!=hashes['kernel']:raise ValueError('Verifier kernel hash differs')
    # Validate every ZIP member and checksum, rather than treating a valid outer
    # checksum as proof that the stock updater payload is the expected image.
    expected_names={'cameo_factory/factory.img','README-ja.txt','kernel-release.txt','source-commit.txt','source-provenance.json','kernel.config','SHA256SUMS'}
    with zipfile.ZipFile(paths['zip']) as z:
        names=z.namelist()
        if len(names)!=len(expected_names) or set(names)!=expected_names:raise ValueError('Unexpected, duplicate or unsafe ZIP member')
        for name in names:
            if z.read(name)!=(source/'app-modern/usb'/name).read_bytes():raise ValueError('ZIP member differs from prepared USB payload: '+name)
        checksum_lines=z.read('SHA256SUMS').decode().splitlines()
        if len(checksum_lines)!=len(expected_names)-1:raise ValueError('Missing ZIP member checksum')
        if {line.split('  ',1)[1] for line in checksum_lines}!=expected_names-{'SHA256SUMS'}:raise ValueError('Incomplete or duplicate ZIP member checksum')
        for line in checksum_lines:
            digest,name=line.split('  ',1)
            if name not in expected_names-{'SHA256SUMS'} or hashlib.sha256(z.read(name)).hexdigest()!=digest:raise ValueError('Bad ZIP member checksum')
        if z.read('source-commit.txt').decode().strip()!=request['source_commit']:raise ValueError('ZIP source commit differs')
        stamp=json.loads(z.read('source-provenance.json'))
        if stamp['source_commit']!=request['source_commit'] or stamp['source_tree']!=request['source_tree']:raise ValueError('ZIP source tree differs')
    if request['publish_release']:
        if any(hashes[name]!=request['expected_artifacts'][name] for name in ('kernel','factory')):raise ValueError('CI runtime/installer bytes differ from the exact locally tested build; do not transfer its hardware claim')
        hardware=bootstrap/'.release/hardware-results.json'
        if sha(hardware)!=request['hardware_results_sha256']:raise ValueError('Hardware evidence hash differs')
        shutil.copyfile(hardware,out/'hardware-results.json')
    for path in [*paths.values(),source/'app-modern/packaging.json',source/'build-modern-vendor/verification.json',source/'modern/kernel.config',source/'build-modern-vendor/dsm232.dtb',source/'build-modern-vendor/linux/.config']:
        shutil.copyfile(path,out/('kernel-build.config' if path.name=='.config' else path.name))
    reports=source/'runtime/reports'
    for name in ['usb-fwimg.json','usb-installer.json','usb-original-tools.json','telnet.json']:
        path=reports/name
        if path.exists():shutil.copyfile(path,out/name)
    summary=source/'app-modern/validation-summary.json'
    if summary.exists():
        if load(summary)['source_commit']!=request['source_commit']:raise ValueError('Stale local validation summary')
        shutil.copyfile(summary,out/'validation-summary.json')
    epoch=int(load(source/'build-modern-vendor/source-provenance.json')['source_date_epoch'])
    def normalized(info):
        info.uid=0;info.gid=0;info.uname='root';info.gname='root';info.mtime=epoch
        return info
    modules=source/'build-modern-vendor/rootfs/lib/modules'
    with tarfile.open(out/'kernel-modules.tar.xz','w:xz') as tar:
        tar.add(modules,arcname='lib/modules',filter=normalized)
    with tarfile.open(out/'software-test-reports.tar.xz','w:xz') as tar:
        for report in sorted(reports.glob('*.json')):tar.add(report,arcname=report.name,filter=normalized)
    write(out/'release-source.json',{'repository':REPOSITORY,'source_commit':request['source_commit'],'source_tree':request['source_tree'],'source_bundle_sha256':request['source_bundle_sha256'],'kernel':request['kernel'],'profile':request['profile'],'hardware_evidence_applies_to_exact_bytes':bool(request['publish_release']),'hardware_evidence_binding':['source_commit','source_tree','uImage','factory.img'],'board_verdict':'See root-audited hardware-results.json' if request['publish_release'] else 'No actual board verdict supplied; artifact only, no GitHub Release','artifact_sha256':hashes})
    files=sorted(p for p in out.iterdir() if p.is_file() and p.name!='SHA256SUMS')
    (out/'SHA256SUMS').write_text(''.join(sha(path)+'  '+path.name+'\n' for path in files))
    print(json.dumps({'source_commit':request['source_commit'],'hashes':hashes,'publish_release':request['publish_release']},indent=2))

def main():
    p=argparse.ArgumentParser();s=p.add_subparsers(dest='command',required=True)
    stagep=s.add_parser('stage');stagep.add_argument('--source',required=True);stagep.add_argument('--ref',required=True);stagep.add_argument('--output',required=True);stagep.add_argument('--packaging');stagep.add_argument('--hardware-results');stagep.set_defaults(func=stage)
    imp=s.add_parser('import');imp.add_argument('--bootstrap',required=True);imp.add_argument('--destination',required=True);imp.set_defaults(func=import_source)
    coll=s.add_parser('collect');coll.add_argument('--source',required=True);coll.add_argument('--bootstrap',required=True);coll.add_argument('--output',required=True);coll.set_defaults(func=collect)
    args=p.parse_args();args.func(args)
if __name__=='__main__':main()
