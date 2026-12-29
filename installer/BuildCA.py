from paths import *
import pefile
exports=['DetectProviders','StageSource','Gate','Consent','PrepareClose','StopApps','PlanTrust','AddTrust','RemoveTrust','RegisterHost','UnregisterHost','GrantRuntimeAccess','RevokeRuntimeAccess']
def compile_actions():
    for cpu in ['x86','x64']:
        d=WORK/cpu
        d.mkdir(exist_ok=True,parents=True)
        from Registration import PROVIDERS, RETIRED_PROVIDERS, scope_id
        import json
        for name,table in (('providers.inc',PROVIDERS),('retired.inc',RETIRED_PROVIDERS)):
            (d/name).write_text(''.join(
                '{'+','.join('L'+json.dumps(v) for v in (code,scope_id(code),*fields))+'},\n'
                for code,*fields in table),encoding='ascii')
        values=''
        for arch,name in zip(ROOTS,('win32host','modern64','legacy64')):
            value=hashlib.sha1((WORK/'signed'/arch/BIN[0]).read_bytes()).digest()
            values+='static const BYTE '+name+'[]={'+','.join(map(str,value))+'};\n'
        (d/'identities.inc').write_text(values)
        (d/'exports.def').write_text('LIBRARY JadeInstallerCA\nEXPORTS\n'+'\n'.join('  '+s+('=_'+s+'@4' if cpu=='x86' else '') for s in exports)+'\n')
        kit=Path(os.environ['ProgramFiles(x86)'])/'Microsoft SDKs/Windows/v7.1A'
        lib=kit/'Lib'/('x64' if cpu=='x64' else '')
        version='5.01' if cpu=='x86' else '5.02'
        target='x86' if cpu=='x86' else 'amd64'
        (d/'compile.cmd').write_text(fr'''@echo off
setlocal
call "{VC}" {target} -vcvars_ver=14.16 >nul || exit /b 1
set "LIB={lib};%ProgramFiles(x86)%\Windows Kits\10\Lib\10.0.10240.0\ucrt\{cpu};%LIB%"
set "INCLUDE={kit}\Include;%INCLUDE%"
rc /nologo /d RC_INVOKED /fo CA.res ..\..\src\CA.rc || exit /b 1
cl /nologo /MT /Zc:threadSafeInit- /O1 /W4 /Gy /GS /EHsc /D_USING_V110_SDK71_ /I. /LD ..\..\src\JadeInstallerCA.cpp CA.res /link /DEF:exports.def /SUBSYSTEM:WINDOWS,{version} /OPT:REF /OPT:ICF /DYNAMICBASE /NXCOMPAT /OUT:JadeInstallerCA.dll msi.lib user32.lib shell32.lib crypt32.lib advapi32.lib ole32.lib || exit /b 1
dumpbin /nologo /imports JadeInstallerCA.dll > imports.txt
exit /b %errorlevel%
''')
        run('cmd.exe','/d','/c','compile.cmd',cwd=d)
        with pefile.PE(str(d/'JadeInstallerCA.dll')) as image:
            assert image.FILE_HEADER.Machine==(0x14c if cpu=='x86' else 0x8664)
            assert set(exports)=={e.name.decode() for e in image.DIRECTORY_ENTRY_EXPORT.symbols}
            assert (image.OPTIONAL_HEADER.MajorSubsystemVersion,image.OPTIONAL_HEADER.MinorSubsystemVersion)==(5,1 if cpu=='x86' else 2)
            resources=next(entry.directory for entry in image.DIRECTORY_ENTRY_RESOURCE.entries if entry.id==10)
            assert {e.id for e in resources.entries}=={101,102}
            for e in resources.entries:
                block=e.directory.entries[0].data.struct
                assert image.get_data(block.OffsetToData,block.Size)==(CERTS/('JadeRoot.cer' if e.id==101 else 'JadePublisher.cer')).read_bytes()
            assert not hasattr(image,'DIRECTORY_ENTRY_DELAY_IMPORT')
            system={b'kernel32.dll',b'user32.dll',b'advapi32.dll',b'msi.dll',
                    b'ole32.dll',b'crypt32.dll',b'shell32.dll'}
            incompatible={b'RegDeleteKeyExW',b'GetTickCount64',b'InitializeCriticalSectionEx',
                          b'FlsAlloc',b'LCIDToLocaleName'}
            for entry in image.DIRECTORY_ENTRY_IMPORT:
                assert entry.dll.lower() in system,(cpu,entry.dll)
                assert not incompatible.intersection(i.name for i in entry.imports),(cpu,entry.dll)
            print(cpu,[(i.dll.decode(),len(i.imports)) for i in image.DIRECTORY_ENTRY_IMPORT],flush=True)
if __name__=='__main__':compile_actions()

