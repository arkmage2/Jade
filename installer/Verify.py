"""Verify the actual signed databases and extract each embedded cabinet."""
from paths import *
from Package import inventory, VERSION
import ctypes as C, json, re, sys, msilib, pefile

def imports():
    logs=BASE.parent/'logs'
    checks=[]
    for name,cpu,env,dirs in [
      ('XP SP3','x86','JADE_XP_SYSTEM32',[logs/'xp-audit-files/WINDOWS/system32',logs/'xp-sp3-baseline',WORK/'audit/xp']),
      ('Vista RTM','x86','JADE_VISTA_SYSTEM32',[logs/'vista-rtm-audit-files/1/windows/system32',WORK/'audit']),
      ('NT 5.2 SP2','x64','JADE_NT52_SYSTEM32',[logs/'xp-audit-files/WINDOWS/system32',logs/'xp-sp3-baseline',WORK/'audit/xp']),
      ('Vista RTM','x64','JADE_VISTA64_SYSTEM32',[logs/'vista-rtm-audit-files/1/windows/system32',WORK/'audit'])]:
        proxy=cpu=='x64' and not os.getenv(env)
        if os.getenv(env): dirs=[Path(os.environ[env])]
        for module in ('kernel32.dll','msi.dll'):
            path=next(d/module for d in dirs if (d/module).is_file())
            with pefile.PE(str(path),fast_load=True) as pe:
                assert pe.FILE_HEADER.Machine==(0x8664 if cpu=='x64' and not proxy else 0x14c)
                checks.append(str(path)+' '+sha(path))
        proc=subprocess.run([sys.executable,str(BASE.parent/'tools/audit-pe-imports.py'),';'.join(map(str,dirs)),str(WORK/cpu/'JadeInstallerCA.dll')],text=True,capture_output=True)
        checks.append(name+' '+cpu+' '+('PARTIAL, x86 reference plus native Jade unwind imports' if proxy else 'local export reference'))
        checks.append(proc.stdout.strip())
        if proxy:
            symbols={'RtlLookupFunctionEntry','RtlUnwindEx','RtlVirtualUnwind'}
            assert proc.returncode==1 and not proc.stderr and set(proc.stdout.strip().splitlines()[1:])=={
                '  kernel32.dll!'+s+': kernel32.dll lacks '+s for s in symbols},proc.stdout+proc.stderr
            for a in ('legacy-x64','x64'):
                found=set()
                for n in BIN[:2]:
                    with pefile.PE(str(WORK/'signed'/a/n),fast_load=True) as pe:
                        pe.parse_data_directories(directories=[1])
                        found.update(e.name.decode() for dll in pe.DIRECTORY_ENTRY_IMPORT if dll.dll.lower()==b'kernel32.dll' for e in dll.imports if e.name)
                assert symbols<=found,(a,symbols-found)
            checks.append('All three x64-only imports also found in each native x64 host set. Exact OS exports unverified.')
        else: assert proc.returncode==0,proc.stdout+proc.stderr
        print(checks[-1],flush=True)
    (WORK/'imports.txt').write_text('\n'.join(checks)+'\n')

def license_text(path,dialog):
    # Read the complete RTF, including the text beyond the msilib buffer limit.
    m=C.WinDLL('msi')
    db=C.c_uint();view=C.c_uint();rec=C.c_uint()
    try:
        assert m.MsiOpenDatabaseW(str(path),None,C.byref(db))==0
        query=f"SELECT [Text] FROM [Control] WHERE [Dialog_]='{dialog}' AND [Control]='LicenseText'"
        assert m.MsiDatabaseOpenViewW(db,query.replace('[',chr(96)).replace(']',chr(96)),C.byref(view))==0
        assert m.MsiViewExecute(view,0)==0 and m.MsiViewFetch(view,C.byref(rec))==0
        size=C.c_uint(100000);buf=C.create_unicode_buffer(size.value)
        assert m.MsiRecordGetStringW(rec,1,buf,C.byref(size))==0
        return buf.value.replace('\r\n','\n')
    finally:
        for h in (rec,view,db):
            if h.value:m.MsiCloseHandle(h)

def rows(db,name):
    v=db.OpenView('SELECT * FROM '+chr(96)+name+chr(96))
    v.Execute(None)
    while r:=v.Fetch():
        yield [r.GetString(i+1) for i in range(r.GetFieldCount())]
    v.Close()

def check_acl_conditions(path,conditions,bits):
    # Evaluate the signed sequence in an isolated MSI session. No actions run.
    m=C.WinDLL('msi')
    handle=C.c_uint()
    old=m.MsiSetInternalUI(2,None)
    scenarios=[
        ('install',{}, {'Grant','UndoGrant'}),
        ('upgrade',{'WIX_UPGRADE_DETECTED':'{00000000-0000-0000-0000-000000000001}'}, {'Grant','UndoGrant'}),
        ('repair',{'Installed':'1','REINSTALL':'ALL'}, {'Grant'}),
        ('remove',{'Installed':'1','REMOVE':'ALL'}, {'Revoke','UndoRevoke'}),
        ('replace',{'Installed':'1','REMOVE':'ALL','UPGRADINGPRODUCTCODE':'1'}, {'Revoke','UndoRevoke'})]
    try:
        assert m.MsiOpenPackageExW(str(path),1,C.byref(handle))==0
        for nt in (501,502,600,601,602,603,604,1000):
            assert m.MsiSetPropertyW(handle,'VersionNT',str(nt))==0
            assert m.MsiSetPropertyW(handle,'VersionNT64',str(nt) if '64' in bits else '')==0
            for name,props,expected in scenarios:
                for key in ('Installed','REMOVE','REINSTALL','UPGRADINGPRODUCTCODE','WIX_UPGRADE_DETECTED'):
                    assert m.MsiSetPropertyW(handle,key,props.get(key,''))==0
                # The native Gate decides whether consent is needed. No MSI upper OS bound.
                assert m.MsiEvaluateConditionW(handle,'NOT Installed')==int(name in ('install','upgrade'))
                assert m.MsiEvaluateConditionW(handle,conditions['JadeGate'])==int(name in ('install','upgrade','repair'))
                for bit in bits:
                    for verb in ('Grant','UndoGrant','Revoke','UndoRevoke'):
                        action=verb+'RX'+bit
                        actual=m.MsiEvaluateConditionW(handle,conditions[action])
                        assert actual==int(nt>=602 and verb in expected),(path.name,nt,name,action,actual)
    finally:
        if handle.value:m.MsiCloseHandle(handle)
        m.MsiSetInternalUI(old,None)

def verify_options(path,d,props,comps,hosts,agreement):
    from Registration import (PROVIDERS, RETIRED_PROVIDERS, SCOPES, BROKER, BROKER_POLICY,
        BROKER_ACL_CONDITIONS, BROKER_POLICY_CONDITION, IE, POLICY, CL, scope_values, scope_id, local_com_acl)
    dialog='SearchProvidersDlg'
    events=list(rows(d,'ControlEvent'))
    # Restrict the query before fetching text. The license RTF is too large
    # for msilib.GetString and is verified separately with the native API.
    view=d.OpenView("SELECT * FROM `Control` WHERE `Dialog_`='SearchProvidersDlg'")
    view.Execute(None)
    controls={}
    while rec:=view.Fetch():
        controls[rec.GetString(2)]=[rec.GetString(i+1) for i in range(rec.GetFieldCount())]
    view.Close()
    assert controls['Title'][9].endswith('Search Providers')
    assert controls['Summary'][9]=='Choose optional search engines to add to Internet Explorer.'
    assert controls['Description'][9].startswith('Since the Internet Explorer Gallery is retired,')
    for src,button,dst in [(agreement,'Next',dialog),(dialog,'Back',agreement),
                           (dialog,'Next','VerifyReadyDlg'),('VerifyReadyDlg','Back',dialog)]:
        assert any(r[:4]==[src,button,'NewDialog',dst] for r in events),(src,button,dst)
    assert not any(r[:4]==[agreement,'Next','NewDialog','VerifyReadyDlg'] for r in events)
    secure=set(props['SecureCustomProperties'].split(';'))
    assert props['DefaultPick']=='KEEP' and 'JADE_DEFAULT' in secure and 'JADE_DEFAULT' not in props
    choices={r[2]:r[3] for r in rows(d,'ComboBox') if r[0]=='DefaultPick'}
    assert choices=={'KEEP':'Keep my current default',**{r[0]:r[1] for r in PROVIDERS}}
    assert len([r for r in controls.values() if r[2]=='CheckBox'])==8
    for code,label,*_ in PROVIDERS:
        box=controls['Scope'+code]
        assert box[2]=='CheckBox' and box[8]=='Pick'+code and box[9]==label and label.isascii()
        assert (props.get(box[8])=='1')==(code in ('GOOGLE','DUCK'))
        assert 'JADE_SEARCH_'+code in secure and 'JADE_SEARCH_'+code not in props

    assert choices['QWANT']=='Qwant' and 'STARTPAGE' not in choices
    conditions=list(rows(d,'ControlCondition'))
    for code,*_ in PROVIDERS:
        assert [dialog,'Scope'+code,'Disable','Identical'+code+' = "1"'] in conditions
    retired=SCOPES+'\\'+scope_id('STARTPAGE')
    removes=list(rows(d,'RemoveRegistry'))
    reg=list(rows(d,'Registry'))
    assert not any(r[2]==retired for r in reg)
    def check_component(cid,bit):
        c=comps.pop(cid)
        assert bool(int(c[3])&256)==(bit=='64') and c[2]=='Jade'+bit
        data=[r for r in reg if r[5]==cid]
        assert any(r[0]==c[5] for r in data) and int(c[3])&4
        return c[4],data
    for bit in hosts:
        cond,data=check_component('JadeDesktop'+bit,bit)
        assert not cond
        cls=CL+'\\CLSID\\'+BROKER
        app=CL+'\\AppID\\'+BROKER
        values={(r[2],r[3]):r[4] for r in data if r[1]=='2'}
        expected={(cls,'AppID'):BROKER,
                  (cls+r'\LocalServer32',''):'"[Jade'+hosts[-1]+']ModernIEFrameBridge.exe"'}
        if bit==hosts[-1]: expected[app,'RunAs']='Interactive User'
        assert values==expected
        def gated(cid,condition):
            # Transitive, so a repair after an operating system upgrade re-evaluates it.
            assert int(comps[cid+bit][3])&64,cid
            cond,data=check_component(cid+bit,bit)
            assert cond==condition and all(r[1]=='2' for r in data),cid
            return {(r[2],r[3]):r[4] for r in data}
        if bit==hosts[-1]:
            for suffix,condition,low in BROKER_ACL_CONDITIONS:
                values=gated('JadeDesktopAcl'+suffix+'x',condition)
                assert {k:v.upper() for k,v in values.items()}=={
                    (app,name):'#X'+local_com_acl(mask,low)
                    for name,mask in [('AccessPermission','0x3'),('LaunchPermission','0xb')]}
        policy=IE+'\\Low Rights\\ElevationPolicy\\'
        assert gated('JadeBrokerPolicy',BROKER_POLICY_CONDITION)=={
            (policy+BROKER_POLICY,'CLSID'):BROKER,(policy+BROKER_POLICY,'Policy'):'#3'}
        # Medium integrity belongs to the COM class alone, never to an executable.
        assert BROKER_POLICY not in POLICY[bit]
        assert all(r[4]=='#1' for r in reg if r[2].startswith(policy) and r[3]=='Policy' and r[2]!=policy+BROKER_POLICY)
    assert not any(r[2]==CL+'\\AppID\\'+BROKER and not r[5].startswith('JadeDesktop') for r in reg)
    assert local_com_acl('0xb')!=local_com_acl('0xb',True)
    current={p[0]:p[1:] for p in PROVIDERS}
    assert all(code in current and tuple(old)!=current[code] for code,*old in RETIRED_PROVIDERS)
    assert not any('dzen.ru' in field for r in reg for field in r)
    for bit in hosts:
        for root,hive in [('HKLM','2'),('HKCU','1')]:
            for index,provider in enumerate(PROVIDERS,1):
                code=provider[0]
                cond,data=check_component('Search'+root+code+bit,bit)
                assert cond==f'JADE_SEARCH_{code} = "1"'
                if code=='QWANT':
                    assert any(r[1:3]==[hive,retired] and r[4]=='Search'+root+code+bit for r in removes)
                assert len(data)==6 and all(r[1:3]==[hive,SCOPES+'\\'+scope_id(code)] for r in data)
                expected={k:'#'+str(v) if isinstance(v,int) else v for k,v in scope_values(index,provider).items()}
                assert {r[3]:r[4] for r in data}==expected
                assert all(expected[k].startswith('https://') and '{searchTerms}' in expected[k]
                           for k in ('URL','SuggestionsURL_JSON'))
                cond,data=check_component('Default'+root+code+bit,bit)
                assert cond==f'JADE_DEFAULT = "{code}" AND JADE_SEARCH_{code} = "1"'
                assert len(data)==1 and data[0][1:5]==[hive,SCOPES,'DefaultScope',scope_id(code)]
    # Replay the actual Next-button table using Windows Installer's expression evaluator.
    m=C.WinDLL('msi')
    h=C.c_uint()
    old=m.MsiSetInternalUI(2,None)
    try:
        assert m.MsiOpenPackageExW(str(path),1,C.byref(h))==0
        # Each supported system gets exactly one descriptor pair.
        for nt in (501,502,600,601,602,603):
            assert m.MsiSetPropertyW(h,'VersionNT',str(nt))==0
            def on(condition):return m.MsiEvaluateConditionW(h,condition)==1
            assert [low for _,condition,low in BROKER_ACL_CONDITIONS if on(condition)]==[nt>=600],nt
            assert on(BROKER_POLICY_CONDITION)==(nt>=600),nt
        steps=sorted((r for r in events if r[:2]==[dialog,'Next']),key=lambda r:int(r[5]))
        assert len(steps)==18 and steps[-1][2]=='NewDialog'
        for mask,default in [(3,'KEEP'),(255,'KEEP'),(0,'KEEP'),(85,'DUCK')]+[(0,p[0]) for p in PROVIDERS]:
            assert m.MsiSetPropertyW(h,'DefaultPick',default)==0
            for i,(code,*_) in enumerate(PROVIDERS):
                assert m.MsiSetPropertyW(h,'Pick'+code,'1' if mask&(1<<i) else '')==0
            picked={}
            for _,_,event,val,cond,_ in steps[:-1]:
                assert event.startswith('[JADE_') and event.endswith(']')
                state=m.MsiEvaluateConditionW(h,cond)
                assert state in (0,1)
                if state: picked[event[1:-1]]=default if val=='[DefaultPick]' else val
            assert picked['JADE_DEFAULT']==default
            for i,(code,*_) in enumerate(PROVIDERS):
                assert picked['JADE_SEARCH_'+code]==str(int(bool(mask&(1<<i)) or default==code))
    finally:
        if h.value:m.MsiCloseHandle(h)
        m.MsiSetInternalUI(old,None)

def check_msi(arch,suffix):
    p=WORK/('Jade-Setup-'+arch+suffix+'.msi')
    d=msilib.OpenDatabase(str(p),0)
    info=d.GetSummaryInformation(0)
    assert info.GetProperty(7)==(b'Intel;1033' if arch=='x86' else b'x64;1033') and info.GetProperty(14)==301
    props=dict(rows(d,'Property'))
    assert 'JADE_ACCEPT_UNTESTED' in props['SecureCustomProperties'].split(';')
    assert 'JADE_ACCEPT_UNTESTED' not in props
    assert all('VersionNT' not in cond or cond in ('Installed OR VersionNT64','Installed OR NOT VersionNT64')
               for cond,_ in rows(d,'LaunchCondition'))
    for table in ('InstallUISequence','InstallExecuteSequence'):
        assert any(k=='JadeGate' and cond=='NOT Installed OR REINSTALL' for k,cond,_ in rows(d,table))
    assert props['REINSTALLMODE']=='amus' and 'REINSTALL' not in props
    code='{F4EF1D92-34F7-4FBC-9B22-74CB2736BC31}'
    assert props['ProductVersion']==VERSION and props['UpgradeCode']==code
    assert {tuple(row) for row in rows(d,'Upgrade')}=={
        (code,'',VERSION,'','513','','WIX_UPGRADE_DETECTED'),
        (code,VERSION,'','','2','','WIX_DOWNGRADE_DETECTED')}
    assert any(cond=='NOT WIX_DOWNGRADE_DETECTED' for cond,_ in rows(d,'LaunchCondition'))
    agreement='JadeLicenseDlg' if arch=='x64' else 'LicenseAgreementDlg'
    assert license_text(p,agreement)==(BASE/'License.rtf').read_text(encoding='ascii')
    ui={k:int(i) for k,cond,i in rows(d,'InstallUISequence')}
    ex={k:int(i) for k,cond,i in rows(d,'InstallExecuteSequence')}
    assert ui['JadeGate']<ui['WelcomeDlg']<ui['ExecuteAction'] and ui['JadeConsent']<ui['ExecuteAction']
    assert ex['JadeGate']<ex['JadeConsent']<ex['JadeClose']<ex['InstallValidate']<ex['InstallInitialize']<ex['RemoveExistingProducts']<ex['JadePlan']<ex['StopApps']<ex['TrustRemove']<ex['RemoveFiles']<ex['InstallFiles']<ex['TrustAdd']
    dialogs={r[0] for r in rows(d,'Dialog')}
    assert {'WelcomeDlg',agreement,'VerifyReadyDlg','ProgressDlg','ExitDialog'}<=dialogs
    assert not {'InstallDirDlg','BrowseDlg','CustomizeDlg'}&dialogs
    custom={r[0]:r[1:] for r in rows(d,'CustomAction')}
    assert all(int(r[0])&63 not in (5,6,21,22,37,38,53,54) for r in custom.values())
    dirs={r[0]:r[1:] for r in rows(d,'Directory')}
    actions={'32':'x86'} if arch=='x86' else {'64':'x64'}
    hosts=('32','64') if arch=='x64' else ('32',)
    registration=() if arch=='x64' else ('32',)
    if arch=='x64':
        assert all(v[1]=='CA64' and int(v[0])&63==1 for v in custom.values()),custom
        assert not any(name.endswith('32') or 'RegisterHost' in row or 'UnregisterHost' in row
                       for name,row in custom.items())
        assert not any(name.endswith('32') for name in set(ex)|set(ui))
        assert not any(r[2]=='DoAction' for r in rows(d,'ControlEvent'))
        assert any(r[0]==agreement and r[1]=='Next' and r[3]=='SearchProvidersDlg' and
                   'LicenseAccepted' in r[4] for r in rows(d,'ControlEvent'))
    assert ex['FindRelatedProducts']<ex['InstallInitialize']
    assert ex['RemoveExistingProducts']==ex['InstallInitialize']+1
    conditions={k:c for k,c,_ in rows(d,'InstallExecuteSequence')}
    acl={k for k,v in custom.items() if v[2] in ('GrantRuntimeAccess','RevokeRuntimeAccess')}
    assert acl=={verb+'RX'+bit for bit in actions for verb in ('Grant','Revoke','UndoGrant','UndoRevoke')}
    assert not acl.intersection(ui)
    native='CA64' if arch=='x64' else 'CA32'
    assert ui['JadeDetectProviders']<ui['WelcomeDlg'] and 'JadeDetectProviders' not in ex
    assert custom['JadeDetectProviders'][:3]==['1',native,'DetectProviders']
    assert custom['JadeStageSource'][:3]==['257',native,'StageSource']
    assert 'SOURCELIST' in props['SecureCustomProperties'].split(';')
    assert ui['WelcomeDlg']<ui['ProgressDlg']<ui['JadeStageSource']<ui['ExecuteAction']
    assert ex['LaunchConditions']<ex['JadeStageSource']<ex['CostInitialize']
    for table in ('InstallUISequence','InstallExecuteSequence'):
        sequence={k:c for k,c,_ in rows(d,table)}
        assert sequence['JadeStageSource']=='NOT Installed AND NOT REMOVE'
        assert all('OriginalDatabase' not in c for c in sequence.values())
    scripted={k:v[:3] for k,v in custom.items() if int(v[0])&1024}
    expected={'StopApps':['3073',native,'StopApps'],
              'TrustAdd':['3073',native,'AddTrust'],'TrustRemove':['3073',native,'RemoveTrust'],
              'UndoTrustAdd':['3393',native,'RemoveTrust'],'UndoTrustRemove':['3393',native,'AddTrust']}
    for bit in registration:
        for verb,reverse in [('Register','Unregister'),('Unregister','Register')]:
            expected[verb+bit]=['3073','CA'+bit,verb+'Host']
            expected['Undo'+verb+bit]=['3393','CA'+bit,reverse+'Host']
            assert conditions[verb+bit]==('REMOVE="ALL"' if verb=='Unregister' else 'NOT (REMOVE="ALL")')
    assert scripted=={**expected,**{k:custom[k][:3] for k in acl}}
    assert not set(scripted).intersection(ui)
    assert all(ex['InstallInitialize']<ex[k]<ex['InstallFinalize'] for k in scripted)
    assert conditions['TrustAdd']==conditions['UndoTrustAdd']=='NOT (REMOVE="ALL")'
    assert conditions['TrustRemove']==conditions['UndoTrustRemove']=='REMOVE="ALL"'
    assert all('OriginalDatabase' not in field for row in custom.values() for field in row)
    assert ex['UndoTrustAdd']<ex['TrustAdd'] and ex['UndoTrustRemove']<ex['TrustRemove']
    check_acl_conditions(p,conditions,actions)
    for bit in hosts:
        assert dirs['Jade'+bit][0]==('CommonFilesFolder' if bit=='32' else 'CommonFiles64Folder')
        assert dirs['Jade'+bit][1].split('|')[-1]=='Jade'
    for bit in actions:
        assert ex['InstallFiles']<ex['UndoGrantRX'+bit]<ex['GrantRX'+bit]<ex['TrustAdd']
        assert ex['StopApps']<ex['UndoRevokeRX'+bit]<ex['RevokeRX'+bit]<ex['RemoveFiles']
        for verb,entry in [('Grant','Grant'),('Revoke','Revoke'),('UndoGrant','Revoke'),('UndoRevoke','Grant')]:
            action=verb+'RX'+bit
            assert conditions[action].startswith('VersionNT >= 602 AND ')
            assert custom[action][1:3]==['CA'+bit,entry+'RuntimeAccess']
            assert int(custom[action][0])==(3393 if verb.startswith('Undo') else 3073)
    for bit in registration:
        assert ex['Unregister'+bit]<ex['UndoRevokeRX'+bit]<ex['RemoveFiles']<ex['TrustAdd']<ex['Register'+bit]
        for verb in ['Register','Unregister']:
            assert custom[verb+bit][:3]==['3073','CA'+bit,verb+'Host']
    assert all(r[3].startswith('#') for r in rows(d,'Media'))
    inv=json.loads((WORK/arch/'inventory.json').read_text())
    files={r[0]:r for r in rows(d,'File')}
    comps={r[0]:r for r in rows(d,'Component')}
    assert ex['AppSearch'] < ex['CostFinalize']
    probes={r[0]:r[1:] for r in rows(d,'RegLocator') if r[0].startswith('JadeIEProbe')}
    assert set(probes)=={'JadeIEProbe'+bit for bit in hosts}
    for bit in hosts:
        prop,probe,cid='JADE_IE_VERSION'+bit,'JadeIEProbe'+bit,'JadeRunOnce'+bit
        assert [prop,probe] in list(rows(d,'AppSearch'))
        assert probes[probe]==['2',r'SOFTWARE\Microsoft\Internet Explorer','Version','18' if bit=='64' else '2']
        assert ['JadeIE7',cid] in list(rows(d,'FeatureComponents'))
        c=comps.pop(cid)
        assert int(c[3])==20+(256 if bit=='64' else 0)
        assert c[4:]==[prop+' << "7."','JadeRunComplete'+bit]
        assert sorted(r[1:5] for r in rows(d,'Registry') if r[5]==cid)==[
            ['1',r'Software\Microsoft\Internet Explorer\Main',name,'#1']
            for name in ('RunOnceComplete','RunOnceHasShown')]
    if arch=='x64':
        from Registration import verify_registry
        verify_registry(d,rows,comps,ex)
    verify_options(p,d,props,comps,hosts,agreement)
    assert set(files)==set(inv) and len(comps)==len(inv)
    for fid,(cid,dest,n,src,cond,digest) in inv.items():
        assert files[fid][1]==cid and files[fid][2].split('|')[-1]==Path(n).name
        assert comps[cid][2]==dest and comps[cid][4:]==[cond,fid]
        assert bool(int(comps[cid][3])&256)==dest.endswith('64')
        assert cond in ('','VersionNT64 = 502','VersionNT64 >= 600','VersionNT64 = 502 OR VersionNT64 >= 600')
    cases=[]
    for ver in ([501,502,600,601,602,603] if arch=='x86' else [502,600,601,602,603]):
        selected={}
        for fid,(_,dest,n,src,cond,digest) in inv.items():
            if cond=='VersionNT64 = 502' and ver!=502 or cond=='VersionNT64 >= 600' and ver<600:continue
            key=(dest[-2:],n.lower())
            assert key not in selected,key
            selected[key]=digest
        expected={('32' if a=='x86' else '64',n.lower()):sha(f) for a in (['x86'] if arch=='x86' else ['x86','legacy-x64' if ver==502 else 'x64']) for n,f in inventory(a).items()}
        assert selected==expected
        cases.append(str(ver)+'='+str(len(expected)))
    extract=WORK/arch/('checked'+suffix)
    with (WORK/arch/('dark'+suffix+'.log')).open('wb') as log:
        subprocess.run([WIX/'dark.exe','-nologo','-x',extract,p,'-o',extract.with_suffix('.wxs')],stdout=log,stderr=subprocess.STDOUT,check=True)
    assert {q.name:sha(q) for q in (extract/'File').iterdir()}=={k:v[-1] for k,v in inv.items()}
    for bit,cpu in actions.items():
        assert sha(extract/'Binary'/('CA'+bit))==sha(WORK/cpu/'JadeInstallerCA.dll')
    assert all(k.startswith('WixUI') or k in ['CA'+bit for bit in actions] for k in os.listdir(extract/'Binary'))
    if arch=='x64':
        for blob in (extract/'Binary').iterdir():
            with blob.open('rb') as f:
                if f.read(2)==b'MZ':assert blob.name=='CA64',blob
    result=f'{p.name} {VERSION} 301 en-US GPLv3, 8 search providers, desktop broker, upgrade tables and 40 AppContainer scenarios verified, {len(files)} cabinet files verified, selected counts '+', '.join(cases)
    print(result,flush=True)
    return result

def verify():
    results=[check_msi(a,s) for a in ['x86','x64'] for s in ['','-SHA256']]
    (WORK/'packages.txt').write_text('\n'.join(results)+'\n')
if __name__=='__main__':
    if not __debug__:raise SystemExit('Run without -O')
    imports()
    verify()

