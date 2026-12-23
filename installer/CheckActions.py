"""Restricted CA smoke test. Never runs install, registration, close or trust writes."""
from paths import *
import ctypes as C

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

