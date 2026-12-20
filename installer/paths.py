"""Shared release inputs. Build-time Python only."""
from pathlib import Path
import hashlib, os, shutil, subprocess
BASE = Path(__file__).resolve().parent
WORK = BASE/'work'
DIST = BASE.parent/'dist_modern'
OUT = BASE/'out'
CERTS = BASE/'certs'
WIX = Path(os.environ.get('WIX314',r'C:\Program Files (x86)\WiX Toolset v3.14\bin'))
VC = Path(os.environ.get('JADE_VCVARS',r'C:\Program Files (x86)\Microsoft Visual Studio\2019\BuildTools\VC\Auxiliary\Build\vcvarsall.bat'))
ROOTS = {'x86':DIST,'x64':DIST/'x64','legacy-x64':DIST/'legacy-x64'}
BIN = ('ModernIEFrame.dll','ModernIEFrameBridge.exe','vega/vega.exe')
def sha(p):
    with p.open('rb') as f: return hashlib.file_digest(f,'sha256').hexdigest()
def run(*args, cwd=BASE):
    subprocess.run([str(x) for x in args], cwd=cwd,check=True)
def sign(phase):
    os.environ.pop('PSModulePath', None)
    run('powershell.exe','-NoProfile','-ExecutionPolicy','Bypass','-File',CERTS/'Sign.ps1','-Phase',phase,'-TemporaryTrust')
def snapshot():
    return {f'{a}/{n}':sha(d/n) for a,d in ROOTS.items() for n in (*BIN,'vega/DWrite.dll','vega/dwrwp.dll','vega/dwrwpcrt.dll')}
def prepare():
    import json
    start=snapshot()
    for arch,root in ROOTS.items():
        dest=WORK/'signed'/arch
        (dest/'vega').mkdir(parents=True,exist_ok=True)
        for name in BIN: shutil.copyfile(root/name,dest/name)
    (WORK/'baseline.json').write_text(json.dumps(start,indent=2))
    sign('Payload')

