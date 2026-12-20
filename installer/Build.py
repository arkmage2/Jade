"""Build, audit, then publish. Uses a build-only private key and temporary trust."""
from paths import *
import argparse, ctypes, json, re, sys, uuid
from BuildCA import compile_actions
from Package import packages, VERSION
from Verify import imports, verify
from CheckActions import test

def publish():
    if not __debug__: raise RuntimeError('Assertions required')
    start=json.loads((WORK/'baseline.json').read_text())
    assert start==snapshot(), 'Staging changed during the build'
    artifacts={d/n:WORK/'signed'/a/n for a,d in ROOTS.items() for n in BIN}
    for a in ('x86','x64'):
        artifacts[OUT/a/'JadeInstallerCA.dll']=WORK/a/'JadeInstallerCA.dll'
        for suffix in ('','-SHA256'):
            name=f'Jade-Setup-{a}{suffix}.msi'
            artifacts[OUT/name]=WORK/name
    digests={d:sha(s) for d,s in artifacts.items()}
    digests.update({p:sha(p) for p in (CERTS/'JadeRoot.cer',CERTS/'JadePublisher.cer')})
    for phase,num,total in [('Payload',9,2),('Actions',2,2),('Packages',4,1)]:
        f=WORK/('verify-'+phase+'.log')
        log=f.read_text(encoding='utf-8-sig')
        assert log.count('Number of signatures successfully Verified: '+str(total))==num
        assert log.count('Number of errors: 0')==num and log.count('Number of warnings: 0')==num
        artifacts[OUT/f.name]=f
    for name in ['imports.txt','packages.txt']:
        artifacts[OUT/name]=WORK/name
    expected=start.copy()
    for a,d in ROOTS.items():
        for n in BIN:expected[f'{a}/{n}']=digests[d/n]
    report=WORK/'SHA256SUMS.txt'
    report.write_text(''.join(f'{v}  {k}\n' for k,v in digests.items()),encoding='utf-8')
    artifacts[OUT/report.name]=report
    shims=WORK/'unchanged-shims.txt'
    shims.write_text(''.join(f'{v}  {ROOTS[a]/n}\n' for k,v in start.items() for a,n in [k.split("/",1)] if n not in BIN),encoding='utf-8')
    artifacts[OUT/shims.name]=shims
    token=uuid.uuid4().hex
    backups=WORK/'backups'/token
    changes=[]
    def replace(src,dest):
        tmp=dest.with_name(dest.name+'.'+token+'.tmp')
        shutil.copyfile(src,tmp)
        assert sha(tmp)==sha(src)
        os.replace(tmp,dest)
    try:
        for dest,src in artifacts.items():
            dest.parent.mkdir(parents=True,exist_ok=True)
            previous=None
            if dest.exists():
                if sha(dest)==sha(src):continue
                previous=backups/dest.relative_to(BASE.parent)
                previous.parent.mkdir(parents=True,exist_ok=True)
                shutil.copyfile(dest,previous)
                assert sha(previous)==sha(dest)
            replace(src,dest)
            changes.append((dest,previous))
        assert snapshot()==expected
        assert all(sha(k)==v for k,v in digests.items())
        for opts in (['/check'],['legacy-x64','/check']):
            run('cmd.exe','/d','/c','install.bat',*opts,cwd=DIST)
    except BaseException:
        for dest,previous in reversed(changes):
            if previous:replace(previous,dest)
            else:dest.unlink()
        raise
    print('Verified and published '+str(OUT/report.name),flush=True)

def main():
    parser=argparse.ArgumentParser()
    parser.add_argument('--temporary-trust',required=True,action='store_true',help='Temporarily trust the dedicated root for SignTool verification')
    parser.parse_args()
    if not __debug__ or not ctypes.windll.shell32.IsUserAnAdmin():
        raise SystemExit('Run elevated build Python without -O')
    if not re.fullmatch(r'\d{1,3}\.\d{1,3}\.\d{1,5}',VERSION) or any(int(v)>m for v,m in zip(VERSION.split('.'),[255,255,65535])):
        raise SystemExit('Invalid JADE_MSI_VERSION')
    for f in [CERTS/'private/JadePublisher.pfx',CERTS/'private/password.dpapi',CERTS/'private/root.sha256',CERTS/'JadeRoot.cer',CERTS/'JadePublisher.cer',WIX/'candle.exe',WIX/'light.exe',WIX/'dark.exe',VC]:
        if not f.is_file():raise FileNotFoundError(f)
    prepare()
    compile_actions()
    sign('Actions')
    imports()
    packages()
    sign('Packages')
    verify()
    test()
    publish()
if __name__=='__main__':main()

