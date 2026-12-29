"""Restricted CA smoke test. Never runs install, registration, close or trust writes."""
from paths import *
import ctypes as C, uuid, winreg

def scope_upgrade(dll,db,get,set_prop):
    """Replay provider detection against volatile test hives, never the real SearchScopes."""
    from Registration import PROVIDERS, RETIRED_PROVIDERS, SCOPES, scope_id, scope_values
    adv=C.WinDLL('advapi32')
    adv.RegOverridePredefKey.argtypes=[C.c_void_p,C.c_void_p]
    index={p[0]:(i,p) for i,p in enumerate(PROVIDERS,1)}
    hives=[(winreg.HKEY_CURRENT_USER,'user'),(winreg.HKEY_LOCAL_MACHINE,'machine')]
    def detect(entries):
        """entries: (hive, view, provider row, scope key)."""
        base='Software\\JadeSetupTest-'+uuid.uuid4().hex
        created=[]
        def create(parent,path,view=0):
            # Volatile keys need every level created with the same option.
            handle=C.c_void_p()
            adv.RegCreateKeyExW.argtypes=[C.c_void_p,C.c_wchar_p,C.c_uint,C.c_wchar_p,C.c_uint,C.c_uint,C.c_void_p,C.POINTER(C.c_void_p),C.c_void_p]
            assert adv.RegCreateKeyExW(parent,path,0,None,1,0x2001f|view,None,C.byref(handle),None)==0,path
            return handle.value
        try:
            for hive in ('','\\user','\\machine'):
                created.append((create(winreg.HKEY_CURRENT_USER,base+hive),base+hive))
            for hive,view,row,key in entries:
                path=base+'\\'+hive
                for part in ('Software','Microsoft','Internet Explorer','SearchScopes',key):
                    path+='\\'+part
                    if path not in [p for _,p in created]:created.append((create(winreg.HKEY_CURRENT_USER,path),path))
                with winreg.OpenKey(winreg.HKEY_CURRENT_USER,path,0,winreg.KEY_SET_VALUE) as k:
                    for name,data in scope_values(index[row[0]][0],row).items():
                        winreg.SetValueEx(k,name,0,winreg.REG_DWORD if isinstance(data,int) else winreg.REG_SZ,data)
            for code,*_ in PROVIDERS:set_prop('Pick'+code,'')
            handles={p.rsplit('\\',1)[-1]:h for h,p in created[1:3]}
            try:
                # Override the machine hive first. Opening test keys needs the real user hive.
                assert adv.RegOverridePredefKey(winreg.HKEY_LOCAL_MACHINE,handles['machine'])==0
                assert adv.RegOverridePredefKey(winreg.HKEY_CURRENT_USER,handles['user'])==0
                status=dll.DetectProviders(db)
            finally:
                for root,_ in hives:adv.RegOverridePredefKey(root,None)
            assert status==0
            return {code:tuple(get(p+code) for p in ('Identical','External','Pick')) for code,*_ in PROVIDERS}
        finally:
            adv.RegCloseKey.argtypes=[C.c_void_p]
            for handle,path in reversed(created):
                adv.RegCloseKey(handle)
                winreg.DeleteKey(winreg.HKEY_CURRENT_USER,path)
    none=('','','')
    new,old=index['YANDEX'][1],RETIRED_PROVIDERS[0]
    own=scope_id('YANDEX')
    foreign='{00000000-0000-0000-0000-00000000ABCD}'
    edited=(*old[:2],old[2]+'&custom=1',*old[3:])
    assert old[0]=='YANDEX'
    cases=[('clean',[],none),
           ('retired in user hive',[('user',0,old,own)],('','','1')),
           ('retired in machine hive',[('machine',0,old,own)],('','','1')),
           ('retired machine, current user',[('user',0,new,own),('machine',0,old,own)],('','','1')),
           ('current in both',[('user',0,new,own),('machine',0,new,own)],('1','','1')),
           ('current from another product',[('user',0,new,foreign)],('1','1','1')),
           ('edited by the user',[('user',0,edited,own)],none),
           ('retired definition in a foreign scope',[('user',0,old,foreign)],none)]
    for title,entries,expected in cases:
        result=detect(entries)
        assert result['YANDEX']==expected,(title,result['YANDEX'])
        assert all(v==none for k,v in result.items() if k!='YANDEX'),(title,result)
    print(f'{len(cases)} Yandex upgrade cases passed in volatile test hives.')

def test():
    assert C.sizeof(C.c_void_p)==8 and __debug__
    msi=C.WinDLL('msi')
    dll=C.WinDLL(str(WORK/'x64/JadeInstallerCA.dll'))
    old=msi.MsiSetInternalUI(2,None)
    db=C.c_uint()
    def get(name):
        size=C.c_uint(4096);value=C.create_unicode_buffer(4096)
        assert not msi.MsiGetPropertyW(db,name,value,C.byref(size))
        return value.value
    def set_prop(name,value):
        assert not msi.MsiSetPropertyW(db,name,value)
    try:
        err=msi.MsiOpenPackageExW(str(WORK/'Jade-Setup-x64.msi'),1,C.byref(db))
        assert not err,err
        assert get('UILevel')=='2'
        from Registration import PROVIDERS
        assert dll.DetectProviders(db)==0
        for code,*_ in PROVIDERS:
            same=get('Identical'+code)
            assert same in ('','1') and (not same or get('Pick'+code)=='1')
            assert not get('External'+code) or same
        print('Read-only native SearchScopes detection passed.')
        scope_upgrade(dll,db,get,set_prop)
        original=get('OriginalDatabase')
        saved=get('SOURCELIST')
        assert dll.StageSource(db)==0 and get('SOURCELIST')==saved
        # Exercise the UNC branch with a local extended path, without a network
        # connection. The restricted session cannot execute an installation.
        from unittest.mock import patch
        source=WORK/'Jade-Setup-x64.msi'
        set_prop('OriginalDatabase','\\\\?\\'+str(source))
        set_prop('SOURCELIST','C:\\Existing\\')
        with patch.dict(os.environ,{'TEMP':str(WORK),'TMP':str(WORK)}):
            assert dll.StageSource(db)==0
        directory,prior=get('SOURCELIST').split(';',1)
        assert prior=='C:\\Existing\\'
        folder=Path(directory).resolve()
        assert folder.parent==WORK.resolve() and folder.name.startswith('Jade-{')
        local=folder/source.name
        try:
            assert sha(local)==sha(source)
        finally:
            local.unlink()
            folder.rmdir()
        set_prop('OriginalDatabase',original)
        set_prop('SOURCELIST',saved)
        print('Local source bypass and isolated full-MSI fallback copy verified.')
        # Silent sessions must explicitly consent. Repair needs no new consent.
        import sys
        nt=int(get('VersionNT'))
        modern=sys.getwindowsversion().platform_version[0]>=10
        installed=get('Installed')
        for reported in (601,602,603,604,1000):
            set_prop('VersionNT',str(reported))
            set_prop('Installed','')
            for answer in ('','0','1'):
                set_prop('JADE_ACCEPT_UNTESTED',answer)
                expected=1602 if (modern or reported>=604) and answer!='1' else 0
                assert dll.Gate(db)==expected,(reported,answer)
            set_prop('JADE_ACCEPT_UNTESTED','')
            set_prop('Installed','1')
            assert dll.Gate(db)==0
        set_prop('Installed',installed)
        set_prop('VersionNT',str(nt))
        print('Windows warning, explicit consent and maintenance checks passed.')
        assert dll.Consent(db)==0
        set_prop('JADE_TRUST','1')
        assert dll.Consent(db)==0
        assert dll.PlanTrust(db)==0
        assert get('TrustAdd')=='3' and get('StopApps')=='0'
        print('Read-only x64 CA checks passed. VersionNT='+get('VersionNT')+' missing mask='+get('UndoTrustAdd')+' owned mask='+get('TrustRemove'))
    finally:
        if db.value:msi.MsiCloseHandle(db)
        msi.MsiSetInternalUI(old,None)
if __name__=='__main__':test()

