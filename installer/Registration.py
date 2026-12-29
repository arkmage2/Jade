"""Machine registration for both views in the x64 MSI. No host code runs."""
import uuid
import xml.etree.ElementTree as ET

BHO='{E33D5D5E-4474-4D47-91DD-D1CE11EE55C9}'
DOC='{C3A5449C-8E88-4FCD-AC41-AB8B492474F1}'
OPTIONS='{B4C840DF-C026-4A72-9BCD-85668BF24116}'
HISTORY='{9CAD642A-7B80-4156-A82D-157DC10C448E}'
FILTER='{7B2F5A8E-3B74-4D3E-8E65-2E8C6D4F19A2}'
PROTOCOL='{D94E2C1B-6A45-4F12-9B3C-5E7A8D9C10F4}'
LIB='{F6638D90-63B5-465A-81FD-8C90BC440A0F}'
IID='{92769279-F954-4507-81D9-FA0CC252749F}'
EPM='{59FB2056-D625-48D0-A944-1A85B5AB2640}'
CLASSES={BHO:'Jade Browser Helper Object',DOC:'Jade Control',OPTIONS:'Jade Options',
         HISTORY:'Jade Browsing History',FILTER:'Jade MIME Filter',PROTOCOL:'Jade Protocol Handler'}
POLICY={'32':('{CA27F049-620B-46A3-BC94-3464E22E7CD7}','{993C0316-85E1-4D56-8C5D-4B799A101FAD}'),
        '64':('{A1CC6CEF-193D-4F70-89A4-6BB31B25F9CD}','{6960B168-0E02-4D14-9796-E8C7837DD5F1}')}
CL=r'Software\Classes'
IE=r'Software\Microsoft\Internet Explorer'
WIN=r'Software\Microsoft\Windows\CurrentVersion'

def add_registry(ref,feature,bit,namespace):
    base='[CommonFiles'+('64' if bit=='64' else '')+'Folder]Jade'
    dll=base+r'\ModernIEFrame.dll'
    def component(kind):
        cid=kind+bit
        ET.SubElement(feature,'ComponentRef',Id=cid)
        return ET.SubElement(ref,'Component',Id=cid,Guid=str(uuid.uuid5(namespace,cid)).upper(),
                             Win64='yes' if bit=='64' else 'no')
    comp=component('JadeCom')
    def key(path):
        ET.SubElement(comp,'RegistryKey',Id=comp.get('Id')+'Key'+str(len(comp)),Root='HKLM',Key=path,ForceCreateOnInstall='yes',
                      ForceDeleteOnUninstall='yes')
    def val(path,value,name=None,primary=False):
        attrs=dict(Root='HKLM',Key=path,Value=str(value),Type='integer' if isinstance(value,int) else 'string')
        if name:attrs['Name']=name
        if primary:attrs['KeyPath']='yes'
        ET.SubElement(comp,'RegistryValue',Id=comp.get('Id')+'Value'+str(len(comp)),**attrs)
    def cls(c):return CL+'\\CLSID\\'+c

    # Bho.rgs, Control.rgs, MimeFilter.rgs and PreApproved.rgs
    for c,title in CLASSES.items():
        val(cls(c),title)
        val(cls(c)+r'\InprocServer32',dll,primary=c==DOC)
        val(cls(c)+r'\InprocServer32','Apartment','ThreadingModel')
    for c in (DOC,BHO,FILTER,PROTOCOL):
        key(WIN+'\\Ext\\PreApproved\\'+c)
    key(cls(BHO)+r'\Implemented Categories\{31CAF6E4-D6AA-4090-A050-A5AC8972E9EF}')
    val(WIN+'\\Explorer\\Browser Helper Objects\\'+BHO,1,'NoExplorer')
    tools=IE+r'\Extensions\{6697FD70-E0C5-45B5-B00B-2328D22F8309}'
    for name,value in [('CLSID','{1FBA04EE-3024-11D2-8F1F-0000F87ABD16}'),('ClsidExtension',OPTIONS),
                       ('MenuText','@'+dll+',-600'),('ButtonText','Jade'),('Default Visible','No')]:
        val(tools,value,name)
    prog='ModernIEFrame.Document'
    for k,v in [('ProgID',prog+'.1'),('VersionIndependentProgID',prog),('TypeLib',LIB),
                ('Version','1.0'),('MiscStatus','0'),(r'MiscStatus\1','131473'),('DocObject','0')]:
        val(cls(DOC)+'\\'+k,v)
    for k in ('Control','Programmable','Insertable','BrowseInPlace',r'EnableFullPage\.modernie',
              r'Implemented Categories\{7DD95801-9882-11CF-9FA9-00AA006C42C4}',
              r'Implemented Categories\{7DD95802-9882-11CF-9FA9-00AA006C42C4}'):
        key(cls(DOC)+'\\'+k)
    mime=CL+r'\MIME\Database\Content Type\application/x-modernie'
    val(mime,DOC,'CLSID')
    val(mime,'.modernie','Extension')
    val(CL+r'\.modernie',prog+'.1')
    val(CL+r'\.modernie','application/x-modernie','Content Type')
    for suffix in ('','.1'):
        p=CL+'\\'+prog+suffix
        val(p,'Jade Document')
        val(p,65536,'EditFlags')
        val(p+r'\CLSID',DOC)
        val(p+r'\DocObject',0)
        key(p+r'\BrowseInPlace')
        if not suffix:val(p+r'\CurVer',prog+'.1')
    for sub,title,c in [(r'Filter\text/html','Jade HTML Filter',FILTER),
                        (r'Handler\modernie','Jade Fallback Protocol',PROTOCOL)]:
        path=CL+'\\PROTOCOLS\\'+sub
        val(path,title)
        val(path,c,'CLSID')

    # ModernIEFrame.idl, dual IDispatch with no added methods.
    lib=CL+'\\TypeLib\\'+LIB+r'\1.0'
    val(lib,'ModernIEFrameLib')
    val(lib+'\\0\\win'+bit,dll)
    val(lib+r'\FLAGS','0')
    val(lib+r'\HELPDIR',base)
    interface=CL+'\\Interface\\'+IID
    val(interface,'IModernIEFrame')
    for suffix in ('ProxyStubClsid','ProxyStubClsid32'):
        val(interface+'\\'+suffix,'{00020424-0000-0000-C000-000000000046}')
    val(interface+r'\TypeLib',LIB)
    val(interface+r'\TypeLib','1.0','Version')
    val(interface+r'\NumMethods','7')

    # Module.cpp uses distinct elevation policies for the two views.
    for guid,name,folder in zip(POLICY[bit],('ModernIEFrameBridge.exe','vega.exe'),(base,base+r'\vega')):
        path=IE+'\\Low Rights\\ElevationPolicy\\'+guid
        val(path,name,'AppName')
        val(path,folder,'AppPath')
        val(path,1,'Policy')
    retired='{6C69F7C2-A297-4315-9064-89FD52BC35AD}'
    ET.SubElement(comp,'RemoveRegistryValue',Id='OldToolbar'+bit,Root='HKLM',Key=IE+r'\Toolbar',Name=retired)
    ET.SubElement(comp,'RemoveRegistryKey',Id='OldToolbarClass'+bit,Root='HKLM',Key=cls(retired),Action='removeOnInstall')
    # The old deferred DLL ran as SYSTEM. Never reset a signed-in user's IE choices.
    for who,c in [('Bho',BHO),('Doc',DOC)]:
        ET.SubElement(comp,'RemoveRegistryValue',Id='OldFlags'+who+bit,Root='HKU',
                      Key='S-1-5-18\\'+WIN+'\\Ext\\Settings\\'+c,Name='Flags')

    comp=component('JadeEpmCategory')
    ET.SubElement(comp,'Condition').text='JadeEpm'+bit+' = 1'
    ET.SubElement(comp,'CreateFolder')
    for c in (BHO,DOC):key(cls(c)+'\\Implemented Categories\\'+EPM)

def verify_registry(d,rows,comps,ex):
    reg=list(rows(d,'Registry'))
    rem=list(rows(d,'RemoveRegistry'))
    assert reg and rem
    for bit in ('32','64'):
        c_com=comps.pop('JadeCom'+bit)
        c_epm=comps.pop('JadeEpmCategory'+bit)
        assert bool(int(c_com[3])&256)==(bit=='64')
        assert bool(int(c_epm[3])&256)==(bit=='64')
        assert c_epm[4]=='JadeEpm'+bit+' = 1'
        assert any(r[5]=='JadeCom'+bit for r in reg)
        assert any(r[5]=='JadeEpmCategory'+bit for r in reg)
        assert any(r[4]=='JadeCom'+bit for r in rem)

# Fixed IDs, independent of MSI version, registry view, locale and install root.
SCOPES = IE + r'\SearchScopes'
PROVIDERS = (
    ('GOOGLE', 'Google', 'https://www.google.com/search?q={searchTerms}',
     'https://www.google.com/favicon.ico', 'https://suggestqueries.google.com/complete/search?client=firefox&q={searchTerms}'),
    ('DUCK', 'DuckDuckGo', 'https://duckduckgo.com/?q={searchTerms}',
     'https://duckduckgo.com/favicon.ico', 'https://duckduckgo.com/ac/?q={searchTerms}&type=list'),
    ('YAHOO', 'Yahoo!', 'https://search.yahoo.com/search?p={searchTerms}',
     'https://search.yahoo.com/favicon.ico', 'https://search.yahoo.com/sugg/gossip/gossip-us-ura/?output=fxjson&command={searchTerms}'),
    ('YANDEX', 'Yandex', 'https://yandex.com/search/?text={searchTerms}',
     'https://yandex.com/favicon.ico', 'https://suggest.yandex.com/suggest-ff.cgi?part={searchTerms}'),
    ('BAIDU', 'Baidu', 'https://www.baidu.com/s?wd={searchTerms}',
     'https://www.baidu.com/favicon.ico', 'https://suggestion.baidu.com/su?wd={searchTerms}&action=opensearch'),
    ('BRAVE', 'Brave Search', 'https://search.brave.com/search?q={searchTerms}',
     'https://search.brave.com/favicon.ico', 'https://search.brave.com/api/suggest?q={searchTerms}'),
    ('QWANT', 'Qwant', 'https://www.qwant.com/?q={searchTerms}',
     'https://www.qwant.com/favicon.ico', 'https://api.qwant.com/v3/suggest?q={searchTerms}&client=opensearch'),
    ('WIKI', 'Wikipedia', 'https://en.wikipedia.org/wiki/Special:Search?search={searchTerms}',
     'https://en.wikipedia.org/favicon.ico', 'https://en.wikipedia.org/w/api.php?action=opensearch&format=json&search={searchTerms}'),
)
# Definitions that earlier packages installed under the same scope IDs. Setup
# preselects the current provider when it finds one of these unmodified.
RETIRED_PROVIDERS = (
    ('YANDEX', 'Yandex', 'https://dzen.ru/search?query={searchTerms}',
     'https://dzen.ru/favicon.ico', 'https://suggest.yandex.ru/suggest-ff.cgi?part={searchTerms}'),
)
BROKER = '{17F89288-2976-49F2-AD27-0366E3CD3573}'
# IE matches AppName and AppPath for executables and CLSID for COM servers.
# The bridge executable keeps policy 1, so a tab still starts its helpers at
# low integrity. Only the validated COM class starts at medium integrity.
BROKER_POLICY = '{'+str(uuid.uuid5(uuid.NAMESPACE_URL,'https://techvortal.pl/jade/broker/policy')).upper()+'}'
# NT 5.x has no integrity levels and keeps the unlabelled descriptors.
BROKER_ACL_CONDITIONS = (('5','VersionNT < 600',False),('6','VersionNT >= 600',True))
BROKER_POLICY_CONDITION = 'VersionNT >= 600'

def scope_id(code):
    return '{'+str(uuid.uuid5(uuid.NAMESPACE_URL,'https://techvortal.pl/jade/search/'+code)).upper()+'}'

def scope_values(index, provider):
    _,label,url,icon,suggest = provider
    return dict(DisplayName=label,URL=url,FaviconURL=icon,SuggestionsURL_JSON=suggest,
                ShowSearchSuggestions=1,SortIndex=index)

def local_com_acl(mask, low=False):
    # Local activation/access only. AppContainer callers also have to pass
    # the broker's impersonated user SID and logon-session checks. The label
    # admits low integrity callers, as in Windows' own AppContainer brokers.
    import ctypes as c
    sd = c.c_void_p()
    size = c.c_ulong()
    sddl = f'O:SYG:SYD:(A;;{mask};;;IU)(A;;{mask};;;SY)(A;;{mask};;;S-1-15-2-1)'+('S:(ML;;NX;;;LW)' if low else '')
    if not c.windll.advapi32.ConvertStringSecurityDescriptorToSecurityDescriptorW(
            sddl,1,c.byref(sd),c.byref(size)):
        raise c.WinError()
    try:
        return c.string_at(sd,size.value).hex().upper()
    finally:
        c.windll.kernel32.LocalFree(sd)

def add_options(ref, feature, bit, namespace, native):
    def component(cid,condition=None,transitive=False):
        cid += bit
        ET.SubElement(feature,'ComponentRef',Id=cid)
        comp=ET.SubElement(ref,'Component',Id=cid,Guid=str(uuid.uuid5(namespace,cid)).upper(),
                           Win64='yes' if bit=='64' else 'no')
        if transitive:
            comp.set('Transitive','yes')
        if condition:
            ET.SubElement(comp,'Condition').text=condition
        return comp
    def value(key,name,data,primary=False,binary=False):
        attrs=dict(Root=root,Key=key,Value=str(data),Type='binary' if binary else
                   'integer' if isinstance(data,int) else 'string')
        if name: attrs['Name']=name
        if primary: attrs['KeyPath']='yes'
        ET.SubElement(comp,'RegistryValue',Id=comp.get('Id')+'V'+str(len(comp)),**attrs)

    root='HKLM'
    comp=component('JadeDesktop')
    cls=CL+'\\CLSID\\'+BROKER
    app=CL+'\\AppID\\'+BROKER
    value(cls,'AppID',BROKER)
    value(cls+r'\LocalServer32',None,'"['+native+r']ModernIEFrameBridge.exe"',True)
    if native=='Jade'+bit:
        # Vega prints through this class without IE's shims. RunAs gives that
        # low integrity caller the user's desktop token too.
        value(app,'RunAs','Interactive User')
        for suffix,condition,low in BROKER_ACL_CONDITIONS:
            comp=component('JadeDesktopAcl'+suffix+'x',condition,True)
            value(app,'LaunchPermission',local_com_acl('0xb',low),True,True)
            value(app,'AccessPermission',local_com_acl('0x3',low),binary=True)
    # A 32-bit tab and a 64-bit frame each consult their own registry view.
    comp=component('JadeBrokerPolicy',BROKER_POLICY_CONDITION,True)
    policy=IE+'\\Low Rights\\ElevationPolicy\\'+BROKER_POLICY
    value(policy,'CLSID',BROKER,True)
    value(policy,'Policy',3)

    for root in ('HKCU','HKLM'):
        for index,provider in enumerate(PROVIDERS,1):
            code=provider[0]
            key=SCOPES+'\\'+scope_id(code)
            comp=component('Search'+root+code,'JADE_SEARCH_'+code+' = "1"')
            if code=='QWANT':
                ET.SubElement(comp,'RemoveRegistryKey',Id='OldStartpage'+root+bit,Root=root,
                              Key=SCOPES+'\\'+scope_id('STARTPAGE'),Action='removeOnInstall')
            for name,data in scope_values(index,provider).items():
                value(key,name,data,name=='URL')
            comp=component('Default'+root+code,
                           f'JADE_DEFAULT = "{code}" AND JADE_SEARCH_{code} = "1"')
            value(SCOPES,'DefaultScope',scope_id(code),True)
