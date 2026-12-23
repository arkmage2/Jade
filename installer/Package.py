from paths import *
import re, uuid, xml.etree.ElementTree as ET, json
from collections import defaultdict
from xml.sax.saxutils import quoteattr
import concurrent.futures
VERSION=os.environ.get('JADE_MSI_VERSION','1.0.24')
NS=uuid.UUID('c6026fdd-30c9-4ad0-9637-03f1e20e0702')
WIXNS='http://schemas.microsoft.com/wix/2006/wi'
def license_rtf():
    p=BASE/'GPL-3.0.txt'
    assert sha(p)=='3972dc9744f6499f0f9b2dbf76696f2ae7ad8af9b23dde66d6af86c9dfb36986'
    text=p.read_text(encoding='utf8')
    parts=[r'{\rtf1\ansi\ansicpg1252\deff0{\fonttbl{\f0\fswiss Tahoma;}}\f0\fs18 ']
    for line in text.splitlines():
        content=''.join(('\\'+c if c in '\\{}' else c) if ord(c)<128 else '\\u%d?'%ord(c) for c in line)
        heading=bool(re.match(r'^\s*(GNU GENERAL|Version 3,|Preamble|TERMS AND|END OF TERMS|How to Apply|\d+\. )',line))
        parts.append((r'\b ' if heading else '')+content+(r'\b0' if heading else '')+r'\par')
    (BASE/'License.rtf').write_text('\n'.join(parts)+'\n}',encoding='ascii')
def inventory(a):
    d=ROOTS[a]
    items={n:WORK/'signed'/a/n for n in BIN}
    allowed={'cat_filters.txt','cat_unbreak.txt','content_shell.pak','crashpad_handler.exe',
        'd3dcompiler_43.dll','d3dcompiler_47.dll','dwrite.dll','dwrwp.dll','dwrwpcrt.dll',
        'icudtl.dat','libegl.dll','libglesv2.dll','snapshot_blob.bin','v8_context_snapshot.bin',
        'vk_swiftshader_icd.json','vk_swiftshader.dll','vulkan-1.dll','wow_helper.exe','d3d11.dll','dxgi.dll'}
    for p in (d/'vega').iterdir():
        if p.name.lower() in allowed and p.is_file():items['vega/'+p.name]=p
    for p in (d/'vega/locales').glob('*.pak'):
        items['vega/locales/'+p.name]=p
    assert len(items)>30 and all(items[n].is_file() for n in [*BIN,'vega/content_shell.pak','vega/icudtl.dat','vega/v8_context_snapshot.bin','vega/DWrite.dll','vega/locales/en-US.pak','vega/cat_filters.txt'])
    return items
def payload(arch,folder):
    inc=ET.Element('Include',xmlns=WIXNS)
    entries=[]
    def add(a,n,p,condition='',disk=1):
        bit='32' if a=='x86' else '64'
        dest=['Jade','Vega','Locale'][n.count('/')]+bit
        uid=uuid.uuid5(NS,a+'/'+n.lower())
        entries.append((dest,uid,p,condition,disk,bit,n))
    for n,p in sorted(inventory('x86').items()):add('x86',n,p)
    if arch=='x64':
        m,l=inventory('x64'),inventory('legacy-x64')
        for n in sorted(m.keys()|l.keys()):
            if n in m and n in l and sha(m[n])==sha(l[n]):
                add('common64',n,m[n],'VersionNT64 = 502 OR VersionNT64 >= 600',2)
            else:
                if n in m:add('x64',n,m[n],'VersionNT64 >= 600',2)
                if n in l:add('legacy-x64',n,l[n],'VersionNT64 = 502',3)
    refs={}
    feature=ET.SubElement(inc,'Feature',Id='Jade',Title='Jade',Level='1',Display='hidden',Absent='disallow')
    inventory_out={}
    for dest,uid,p,condition,disk,bit,n in entries:
        if dest not in refs:refs[dest]=ET.SubElement(inc,'DirectoryRef',Id=dest)
        cid='C'+uid.hex
        comp=ET.SubElement(refs[dest],'Component',Id=cid,Guid=str(uid).upper(),Win64='yes' if bit=='64' else 'no')
        if condition:
            comp.set('Transitive','yes')
            ET.SubElement(comp,'Condition').text=condition
        fid='F'+uid.hex
        ET.SubElement(comp,'File',Id=fid,Source=str(p),Name=p.name,KeyPath='yes',DiskId=str(disk))
        ET.SubElement(feature,'ComponentRef',Id=cid)
        inventory_out[fid]=[cid,dest,n,str(p),condition,sha(p)]
    if arch=='x64':
        from Registration import add_registry
        for bit in ('32','64'):add_registry(refs['Jade'+bit],feature,bit,NS)
    from Registration import add_options
    bits=('32','64') if arch=='x64' else ('32',)
    for bit in bits:
        add_options(refs['Jade'+bit],feature,bit,NS,'Jade'+bits[-1])
    (folder/'inventory.json').write_text(json.dumps(inventory_out,indent=1))
    ET.ElementTree(inc).write(folder/'Payload.wxi',encoding='utf-8')
    actions=ET.Element('Include',xmlns=WIXNS)
    seq=ET.Element('Include',xmlns=WIXNS)
    for idx,bit in enumerate(['32'] if arch=='x86' else []):
        for name,export,order,rollback,cond in [
                ('UndoUnregister','RegisterHost',3200,True,'REMOVE="ALL"'),
                ('Unregister','UnregisterHost',3210,False,'REMOVE="ALL"'),
                ('UndoRegister','UnregisterHost',4100,True,'NOT Installed'),
                ('Register','RegisterHost',4110,False,'NOT (REMOVE="ALL")')]:
            ET.SubElement(actions,'CustomAction',Id=name+bit,BinaryKey='CA'+bit,DllEntry=export,
                Execute='rollback' if rollback else 'deferred',Impersonate='no',**{'Return':'ignore' if rollback else 'check'})
            ET.SubElement(seq,'Custom',Action=name+bit,Sequence=str(order+idx*20)).text=cond
    for name,e in [('Actions',actions),('Sequence',seq)]:ET.ElementTree(e).write(folder/(name+'.wxi'),encoding='utf-8')
    print(arch,len(entries),'files',flush=True)
def build(arch):
    folder=WORK/arch
    payload(arch,folder)
    obj=folder/'Jade.wixobj'
    run(WIX/'candle.exe','-nologo','-arch',arch,'-ext','WixUIExtension','-dArch='+arch,'-dVersion='+VERSION,
        '-I'+str(folder),'-out',obj,'src/Jade.wxs')
    log=folder/'light.log'
    with log.open('wb') as out:
        r=subprocess.run([str(x) for x in (WIX/'light.exe','-nologo','-ext','WixUIExtension','-cultures:en-us',
            '-out',WORK/('Jade-Setup-'+arch+'.msi'),obj)],cwd=BASE,stdout=out,stderr=subprocess.STDOUT)
    if r.returncode:
        print(log.read_text(errors='replace')[-1600:],flush=True)
        raise RuntimeError(f'{arch} Light failed, see {log}')
    print(arch,'linked',flush=True)
def packages():
    license_rtf()
    with concurrent.futures.ThreadPoolExecutor(2) as pool:list(pool.map(build,('x86','x64')))
if __name__=='__main__':packages()

