// Jade installer actions. No CLR, script host or external installer helper.
#define UNICODE
#define _UNICODE
#define WIN32_LEAN_AND_MEAN
#define WINVER 0x0501
#define _WIN32_WINNT 0x0501
#define PSAPI_VERSION 1
#include <windows.h>
#include <msiquery.h>
#include <wincrypt.h>
#include <aclapi.h>
#include <tlhelp32.h>
#include <shlobj.h>
#include <ole2.h>
#include <strsafe.h>
#include <wchar.h>
#include "identities.inc"

static HINSTANCE module;
BOOL WINAPI DllMain(HINSTANCE h, DWORD event, void*) {
    if (event == DLL_PROCESS_ATTACH) module = h;
    return TRUE;
}
#define ACTION(name) extern "C" UINT __stdcall name(MSIHANDLE h)
namespace {
const UINT failed = ERROR_INSTALL_FAILURE;
void detail(MSIHANDLE h,const wchar_t* step,DWORD code) {
    wchar_t message[320];
    StringCchPrintfW(message,ARRAYSIZE(message),L"Jade (%u-bit) %s (0x%08lX)",
                     static_cast<unsigned>(sizeof(void*)*8),step,code);
    MSIHANDLE r=MsiCreateRecord(0);
    if (r) {
        MsiRecordSetStringW(r,0,message);
        MsiProcessMessage(h,INSTALLMESSAGE_INFO,r);
        MsiCloseHandle(r);
    }
}
UINT failure(MSIHANDLE h,const wchar_t* step,DWORD code) {
    detail(h,step,code);
    return failed;
}
bool get(MSIHANDLE h, const wchar_t* name, wchar_t* value, DWORD n) {
    value[0]=0;
    return MsiGetPropertyW(h,name,value,&n)==ERROR_SUCCESS;
}
int number(MSIHANDLE h, const wchar_t* name) {
    wchar_t v[32];
    return get(h,name,v,32) ? _wtoi(v) : 0;
}
bool interactive(MSIHANDLE h) { return number(h,L"UILevel")>=4; }
UINT reject(MSIHANDLE h,const wchar_t* msg) {
    if (interactive(h)) MessageBoxW(NULL,msg,L"Jade Setup",MB_ICONERROR|MB_OK|MB_SETFOREGROUND);
    else {
        MSIHANDLE r=MsiCreateRecord(0);
        if (r) {
            MsiRecordSetStringW(r,0,msg);
            MsiProcessMessage(h,INSTALLMESSAGE_ERROR,r);
            MsiCloseHandle(r);
        }
    }
    return ERROR_INSTALL_USEREXIT;
}
bool ask(MSIHANDLE h,const wchar_t* text) {
    return interactive(h) && MessageBoxW(NULL,text,L"Jade Setup",
        MB_ICONWARNING|MB_YESNO|MB_DEFBUTTON2|MB_SETFOREGROUND)==IDYES;
}
int ieMajor() {
    HKEY key;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE,L"SOFTWARE\\Microsoft\\Internet Explorer",0,
                      KEY_QUERY_VALUE,&key)!=ERROR_SUCCESS) return 0;
    const wchar_t* names[]={L"svcVersion",L"Version"};
    int major=0;
    for (int i=0;i<2 && !major;i++) {
        wchar_t value[128]={};
        DWORD type=0,size=sizeof(value)-sizeof(wchar_t);
        if (RegQueryValueExW(key,names[i],NULL,&type,reinterpret_cast<BYTE*>(value),&size)==ERROR_SUCCESS &&
            type==REG_SZ && value[0]>=L'0' && value[0]<=L'9') major=_wtoi(value);
    }
    RegCloseKey(key);
    return major;
}
bool pathOf(int csidl, const wchar_t* relative, wchar_t* path) {
    wchar_t dir[MAX_PATH];
    return SUCCEEDED(SHGetFolderPathW(NULL,csidl,NULL,SHGFP_TYPE_CURRENT,dir)) &&
           SUCCEEDED(StringCchPrintfW(path,MAX_PATH,L"%s\\%s",dir,relative));
}
bool expectedImage(const PROCESSENTRY32W& item) {
    const bool ie=!_wcsicmp(item.szExeFile,L"iexplore.exe");
    const wchar_t* relative=ie ? L"Internet Explorer\\iexplore.exe" :
        !_wcsicmp(item.szExeFile,L"vega.exe") ? L"Jade\\vega\\vega.exe" :
        !_wcsicmp(item.szExeFile,L"ModernIEFrameBridge.exe") ? L"Jade\\ModernIEFrameBridge.exe" : NULL;
    if (!relative) return false;
    HANDLE modules=CreateToolhelp32Snapshot(TH32CS_SNAPMODULE|TH32CS_SNAPMODULE32,item.th32ProcessID);
    if (modules==INVALID_HANDLE_VALUE) return false;
    MODULEENTRY32W entry={};entry.dwSize=sizeof(entry);
    bool match=false;
    wchar_t path[MAX_PATH];
    if (Module32FirstW(modules,&entry)) {
        match=pathOf(ie?CSIDL_PROGRAM_FILES:CSIDL_PROGRAM_FILES_COMMON,relative,path) &&
              !_wcsicmp(entry.szExePath,path);
#ifdef _WIN64
        if (!match) match=pathOf(ie?CSIDL_PROGRAM_FILESX86:CSIDL_PROGRAM_FILES_COMMONX86,relative,path) &&
                          !_wcsicmp(entry.szExePath,path);
#endif
    }
    CloseHandle(modules);
    return match;
}
BOOL CALLBACK closeWindow(HWND window,LPARAM pid) {
    DWORD owner=0;
    GetWindowThreadProcessId(window,&owner);
    if (owner==static_cast<DWORD>(pid)) PostMessageW(window,WM_CLOSE,0,0);
    return TRUE;
}
enum Mode { Detect, Close, Force };
int processes(Mode mode) {
    HANDLE list=CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS,0);
    if (list==INVALID_HANDLE_VALUE) return -1;
    int count=0;
    PROCESSENTRY32W item={};item.dwSize=sizeof(item);
    for (BOOL ok=Process32FirstW(list,&item);ok;ok=Process32NextW(list,&item)) {
        if (_wcsicmp(item.szExeFile,L"iexplore.exe") && _wcsicmp(item.szExeFile,L"vega.exe") &&
            _wcsicmp(item.szExeFile,L"ModernIEFrameBridge.exe")) continue;
        HANDLE proc=OpenProcess(SYNCHRONIZE|(mode==Force ? PROCESS_TERMINATE:0),FALSE,item.th32ProcessID);
        if (!proc) { if (GetLastError()==ERROR_ACCESS_DENIED) ++count; continue; }
        if (expectedImage(item) && WaitForSingleObject(proc,0)==WAIT_TIMEOUT) {
            ++count;
            if (mode==Close) EnumWindows(closeWindow,item.th32ProcessID);
            if (mode==Force && TerminateProcess(proc,ERROR_CANCELLED)) WaitForSingleObject(proc,2000);
        }
        CloseHandle(proc);
    }
    CloseHandle(list);
    return count;
}
}
constexpr bool warnWindows(int nt, DWORD major) {
    return nt >= 604 || major >= 10;
}
static_assert(!warnWindows(601,6) && !warnWindows(602,6) &&
              !warnWindows(603,6) && warnWindows(604,6) &&
              warnWindows(603,10) && warnWindows(1000,10), "Windows gate");
namespace {
struct SearchProvider {
    const wchar_t *code, *id, *name, *url, *icon, *suggest;
};
const SearchProvider providers[] = {
#include "providers.inc"
};
// Earlier definitions of the same scopes. See Registration.py.
const SearchProvider retired[] = {
#include "retired.inc"
};

bool ExactScope(HKEY scope, const SearchProvider& p) {
    const wchar_t* names[]={L"DisplayName",L"URL",L"FaviconURL",L"SuggestionsURL_JSON"};
    const wchar_t* expected[]={p.name,p.url,p.icon,p.suggest};
    for (unsigned i=0;i<ARRAYSIZE(names);++i) {
        wchar_t value[512];
        DWORD type=0,bytes=sizeof(value);
        if (RegQueryValueExW(scope,names[i],NULL,&type,reinterpret_cast<BYTE*>(value),&bytes) ||
            type!=REG_SZ || bytes!=(wcslen(expected[i])+1)*sizeof(wchar_t) ||
            memcmp(value,expected[i],bytes)) return false;
    }
    DWORD flag=0,type=0,bytes=sizeof(flag);
    return !RegQueryValueExW(scope,L"ShowSearchSuggestions",NULL,&type,
        reinterpret_cast<BYTE*>(&flag),&bytes) && type==REG_DWORD && bytes==sizeof(flag) && flag==1;
}
}

ACTION(DetectProviders) {
    bool found[ARRAYSIZE(providers)]={},owned[ARRAYSIZE(providers)]={},stale[ARRAYSIZE(providers)]={};
    bool replace[ARRAYSIZE(providers)]={};
    const HKEY roots[]={HKEY_CURRENT_USER,HKEY_LOCAL_MACHINE};
#ifdef _WIN64
    const REGSAM views[]={KEY_WOW64_32KEY,KEY_WOW64_64KEY};
#else
    const REGSAM views[]={0};
#endif
    for (HKEY root:roots) for (REGSAM view:views) {
        HKEY scopes=NULL;
        if (RegOpenKeyExW(root,L"Software\\Microsoft\\Internet Explorer\\SearchScopes",0,
                          KEY_ENUMERATE_SUB_KEYS|view,&scopes)) continue;
        for (DWORD i=0;;++i) {
            wchar_t key[256];
            DWORD length=ARRAYSIZE(key);
            if (RegEnumKeyExW(scopes,i,key,&length,NULL,NULL,NULL,NULL)) break;
            HKEY scope=NULL;
            if (RegOpenKeyExW(scopes,key,0,KEY_QUERY_VALUE|view,&scope)) continue;
            for (unsigned k=0;k<ARRAYSIZE(providers);++k) {
                const bool jade=!_wcsicmp(key,providers[k].id);
                const bool exact=ExactScope(scope,providers[k]);
                if (jade) owned[k]=true;
                if (jade && !exact) stale[k]=true;
                if (exact) found[k]=true;
                for (const SearchProvider& old:retired)
                    if (jade && !_wcsicmp(old.id,providers[k].id) && ExactScope(scope,old)) replace[k]=true;
            }
            RegCloseKey(scope);
        }
        RegCloseKey(scopes);
    }
    for (unsigned k=0;k<ARRAYSIZE(providers);++k) {
        wchar_t name[64];
        const bool same=found[k] && !stale[k];
        StringCchPrintfW(name,ARRAYSIZE(name),L"Identical%s",providers[k].code);
        if (MsiSetPropertyW(h,name,same?L"1":L"")) return failed;
        StringCchPrintfW(name,ARRAYSIZE(name),L"External%s",providers[k].code);
        if (MsiSetPropertyW(h,name,same && !owned[k]?L"1":L"")) return failed;
        // Removing the earlier product removes its scope. Preselect the current
        // definition so that an upgrade replaces it. The user can still clear it.
        if (same || replace[k]) {
            StringCchPrintfW(name,ARRAYSIZE(name),L"Pick%s",providers[k].code);
            if (MsiSetPropertyW(h,name,L"1")) return failed;
        }
    }
    return ERROR_SUCCESS;
}

// Supply a complete local MSI if the client drive mapping disappears.
ACTION(StageSource) {
    if (MsiGetMode(h,MSIRUNMODE_SCHEDULED) || MsiGetMode(h,MSIRUNMODE_ROLLBACK) ||
        MsiGetMode(h,MSIRUNMODE_COMMIT)) return failed;
    wchar_t source[MAX_PATH],dir[MAX_PATH],dest[MAX_PATH],list[4096];
    if (!get(h,L"OriginalDatabase",source,MAX_PATH) || wcslen(source)<4) return ERROR_SUCCESS;
    wchar_t drive[]={source[0],L':',L'\\',0};
    if (wcsncmp(source,L"\\\\",2) &&
        (source[1]!=L':' || source[2]!=L'\\' || GetDriveTypeW(drive)!=DRIVE_REMOTE))
        return ERROR_SUCCESS;
    const wchar_t* file=wcsrchr(source,L'\\');
    if (!file) return ERROR_SUCCESS;
    ++file;
    if (wcslen(file)<=4 || _wcsicmp(file+wcslen(file)-4,L".msi") ||
        wcspbrk(file,L":/;") || !get(h,L"SOURCELIST",list,ARRAYSIZE(list))) return ERROR_SUCCESS;
    // Create a fresh local directory. Never replace a file or reuse a path
    // provided through an MSI property. Let Windows Installer validate media.
    GUID id={};
    wchar_t token[40],temp[MAX_PATH],sources[ARRAYSIZE(list)+MAX_PATH+2];
    const DWORD n=GetTempPathW(MAX_PATH,temp);
    if (!n || n>=MAX_PATH || temp[1]!=L':' || wcschr(temp,L';')) return ERROR_SUCCESS;
    drive[0]=temp[0];
    if (GetDriveTypeW(drive)!=DRIVE_FIXED || FAILED(CoCreateGuid(&id)) ||
        !StringFromGUID2(id,token,ARRAYSIZE(token)) ||
        FAILED(StringCchPrintfW(dir,MAX_PATH,L"%sJade-%s",temp,token)) ||
        FAILED(StringCchPrintfW(dest,MAX_PATH,L"%s\\%s",dir,file)) ||
        FAILED(StringCchPrintfW(sources,ARRAYSIZE(sources),L"%s\\%s%s",dir,*list?L";":L"",list)) ||
        !CreateDirectoryW(dir,NULL)) {
        detail(h,L"Local media directory unavailable, using normal source resolution",GetLastError());
        return ERROR_SUCCESS;
    }
    if (!CopyFileW(source,dest,TRUE)) {
        detail(h,L"Local media copy unavailable, using normal source resolution",GetLastError());
        RemoveDirectoryW(dir);
        return ERROR_SUCCESS;
    }
    const UINT status=MsiSetPropertyW(h,L"SOURCELIST",sources);
    if (status) {
        detail(h,L"Cannot add local media to SOURCELIST",status);
        DeleteFileW(dest);
        RemoveDirectoryW(dir);
    } else detail(h,L"Local MSI fallback added to SOURCELIST",0);
    return ERROR_SUCCESS;
}
bool escEnabled(const wchar_t* component) {
    wchar_t path[160];
    if (FAILED(StringCchPrintfW(path,ARRAYSIZE(path),
        L"SOFTWARE\\Microsoft\\Active Setup\\Installed Components\\%s",component))) return false;
    HKEY key=NULL;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE,path,0,KEY_QUERY_VALUE,&key)!=ERROR_SUCCESS) return false;
    DWORD value=0,type=0,size=sizeof(value);
    const LONG rc=RegQueryValueExW(key,L"IsInstalled",NULL,&type,reinterpret_cast<BYTE*>(&value),&size);
    RegCloseKey(key);
    return rc==ERROR_SUCCESS && type==REG_DWORD && size==sizeof(value) && value==1;
}
ACTION(Gate) {
    OSVERSIONINFOEXW os={};os.dwOSVersionInfoSize=sizeof(os);
    if (!GetVersionExW(reinterpret_cast<OSVERSIONINFOW*>(&os))) return failed;
    if (os.wProductType!=VER_NT_WORKSTATION && interactive(h) &&
        number(h,L"JADE_ESC_ADVISED")!=1 &&
        (escEnabled(L"{A509B1A7-37EF-4b3f-8CFC-4F3A74704073}") ||
         escEnabled(L"{A509B1A8-37EF-4b3f-8CFC-4F3A74704073}"))) {
        MessageBoxW(NULL,L"Internet Explorer Enhanced Security Configuration is enabled. "
            L"Disable IE Enhanced Security Configuration in Server Manager or Control Panel "
            L"so Jade can work properly.",L"Jade Setup",MB_OK|MB_ICONWARNING);
        MsiSetPropertyW(h,L"JADE_ESC_ADVISED",L"1");
    }
    const int nt=number(h,L"VersionNT"),ie=ieMajor();
    // MSI can report 6.3 on Windows 10/11, even for an elevated install.
    OSVERSIONINFOW exact={};
    exact.dwOSVersionInfoSize=sizeof(exact);
    typedef LONG (WINAPI* QueryVersion)(OSVERSIONINFOW*);
    const auto query=reinterpret_cast<QueryVersion>(GetProcAddress(GetModuleHandleW(L"ntdll.dll"),"RtlGetVersion"));
    const bool known=query && !query(&exact);
    if (warnWindows(nt, known ? exact.dwMajorVersion : os.dwMajorVersion) ||
        (!known && os.dwBuildNumber >= 10240)) {
        wchar_t installed[64],accepted[16];
        if (!get(h,L"Installed",installed,ARRAYSIZE(installed))) return failed;
        if (!installed[0] && (!get(h,L"JADE_ACCEPT_UNTESTED",accepted,ARRAYSIZE(accepted)) ||
                              lstrcmpW(accepted,L"1")!=0)) {
            if (!ask(h,L"Windows 10 and 11 are not actively developed or tested due to their specifics "
                       L"and the different role of Internet Explorer on these systems. Some features may not work properly.\n\n"
                       L"Continue anyway?"))
                return ERROR_INSTALL_USEREXIT;
            // Carry consent from the UI to the elevated execute sequence.
            if (MsiSetPropertyW(h,L"JADE_ACCEPT_UNTESTED",L"1")) return failed;
        }
    }
    if (nt<501 || (nt==501 && (os.dwBuildNumber<2600 || os.wServicePackMajor<3)))
        return reject(h,L"Sorry, Jade requires at least XP with Service Pack 3. Support for your version coming soon.");
    if (nt==502 && (os.dwBuildNumber<3790 || os.wServicePackMajor<2))
        return reject(h,L"Sorry, Jade requires at least Windows XP Professional x64 Edition or Windows Server 2003 with Service Pack 2.");
    if ((nt==501 || nt==502) && ie<7)
        return reject(h,L"Sorry, Jade requires at least Internet Explorer 7, support for Internet Explorer 6 coming soon.");
#ifdef _WIN64
    if (known && exact.dwMajorVersion==6 &&
        (exact.dwBuildNumber==7601 || exact.dwBuildNumber==9200 || exact.dwBuildNumber==9600)) {
        for (int i=0;i<2;++i) {
            HKEY k=NULL;
            if (RegOpenKeyExW(HKEY_LOCAL_MACHINE,L"Software\\Make It Shine Solutions\\Jade",0,
                KEY_QUERY_VALUE|(i?KEY_WOW64_64KEY:KEY_WOW64_32KEY),&k)) continue;
            DWORD value=0,size=sizeof(value),type=0;
            LONG rc=RegQueryValueExW(k,L"EpmValidatedBuild",NULL,&type,reinterpret_cast<BYTE*>(&value),&size);
            RegCloseKey(k);
            if (!rc && type==REG_DWORD && size==sizeof(value) && value==exact.dwBuildNumber &&
                MsiSetPropertyW(h,i?L"JadeEpm64":L"JadeEpm32",L"1")) return failed;
        }
    }
#endif
    return ERROR_SUCCESS;
}
ACTION(Consent) { return MsiSetPropertyW(h,L"JADE_TRUST",L"1"); }
ACTION(PrepareClose) {
    const int active=processes(Detect);
    if (active<0) return failure(h,L"Process snapshot",GetLastError());
    if (!active) return ERROR_SUCCESS;
    if (number(h,L"JADE_CLOSE_APPS")!=1 && !ask(h,L"Close Internet Explorer and Jade now? Save your work in all sessions first. Processes still running after 10 seconds will be terminated and unsaved changes may be lost.")) return ERROR_INSTALL_USEREXIT;
    if (MsiSetPropertyW(h,L"JADE_CLOSE_APPS",L"1")) return failed;
    processes(Close);
    DWORD start=GetTickCount();
    while (GetTickCount()-start<10000 && processes(Detect)>0) Sleep(200);
    return ERROR_SUCCESS;
}
ACTION(StopApps) {
    const int count=processes(Detect);
    if (!count) return ERROR_SUCCESS;
    if (count<0) return failure(h,L"StopApps snapshot",GetLastError());
    if (number(h,L"CustomActionData")!=1)
        return failure(h,L"StopApps found a running application without close consent",ERROR_BUSY);
    processes(Force);
    return processes(Detect)==0 ? ERROR_SUCCESS:failure(h,L"StopApps recheck",ERROR_BUSY);
}
namespace {
// Record only the byte-identical certificates Jade itself added. Do not remove
// independently provisioned certificates during rollback or uninstall.
const wchar_t marker[]=L"SOFTWARE\\Make It Shine Solutions\\Jade Installer";
struct Certificate {
    HCERTSTORE store;
    PCCERT_CONTEXT cert,existing;
    wchar_t id[41];
    Certificate():store(NULL),cert(NULL),existing(NULL),id{} {}
    ~Certificate() {
        if (existing) CertFreeCertificateContext(existing);
        if (cert) CertFreeCertificateContext(cert);
        if (store) CertCloseStore(store,0);
    }
    bool open(int index, bool readOnly=false) {
        HRSRC res=FindResourceW(module,MAKEINTRESOURCEW(101+index),RT_RCDATA);
        if (!res) return false;
        const BYTE* bytes=static_cast<const BYTE*>(LockResource(LoadResource(module,res)));
        if (!bytes) return false;
        cert=CertCreateCertificateContext(X509_ASN_ENCODING,bytes,SizeofResource(module,res));
        if (!cert) return false;
        BYTE hash[20];DWORD len=sizeof(hash);
        if (!CertGetCertificateContextProperty(cert,CERT_SHA1_HASH_PROP_ID,hash,&len)||len!=sizeof(hash)) return false;
        for (int i=0;i<20;i++) StringCchPrintfW(id+i*2,3,L"%02X",hash[i]);
        store=CertOpenStore(CERT_STORE_PROV_SYSTEM_W,0,0,CERT_SYSTEM_STORE_LOCAL_MACHINE|
            (readOnly ? CERT_STORE_READONLY_FLAG : 0),index?L"TrustedPublisher":L"Root");
        if (!store) {
            // A clean XP installation may have no TrustedPublisher key yet.
            // Planning is read-only. Only the deferred add can create a store.
            const DWORD err=GetLastError();
            return readOnly && (err==ERROR_FILE_NOT_FOUND || err==ERROR_PATH_NOT_FOUND ||
                                err==static_cast<DWORD>(CRYPT_E_NOT_FOUND));
        }
        CRYPT_HASH_BLOB blob={len,hash};
        existing=CertFindCertificateInStore(store,X509_ASN_ENCODING,0,CERT_FIND_HASH,&blob,NULL);
        return !existing || (cert->cbCertEncoded==existing->cbCertEncoded &&
            !memcmp(cert->pbCertEncoded,existing->pbCertEncoded,cert->cbCertEncoded));
    }
    bool owned() {
        HKEY key;
        if (RegOpenKeyExW(HKEY_LOCAL_MACHINE,marker,0,KEY_QUERY_VALUE,&key)) return false;
        DWORD type=0,n=sizeof(DWORD),v=0;
        LONG status=RegQueryValueExW(key,id,NULL,&type,reinterpret_cast<BYTE*>(&v),&n);
        RegCloseKey(key);
        return status==ERROR_SUCCESS && type==REG_DWORD && v==1;
    }
    bool apply(bool add) {
        if (add && existing) return true;
        if (!add && !owned()) return true;
        HKEY key;
        if (RegCreateKeyExW(HKEY_LOCAL_MACHINE,marker,0,NULL,0,KEY_SET_VALUE|KEY_QUERY_VALUE,NULL,&key,NULL)) return false;
        bool ok=false;
        if (add) {
            PCCERT_CONTEXT added=NULL;
            if (CertAddEncodedCertificateToStore(store,X509_ASN_ENCODING,cert->pbCertEncoded,
                    cert->cbCertEncoded,CERT_STORE_ADD_NEW,&added)) {
                DWORD yes=1;
                ok=RegSetValueExW(key,id,0,REG_DWORD,reinterpret_cast<BYTE*>(&yes),sizeof(yes))==ERROR_SUCCESS;
                if (ok) CertFreeCertificateContext(added);
                else CertDeleteCertificateFromStore(added);
            }
        } else {
            ok=!existing || !!CertDeleteCertificateFromStore(CertDuplicateCertificateContext(existing));
            if (ok) ok=RegDeleteValueW(key,id)==ERROR_SUCCESS;
        }
        // RegDeleteKey also deletes all remaining values, including the other
        // certificate's ownership record. Leave the key until both are gone.
        DWORD count=0;
        bool empty=!add && ok && RegQueryInfoKeyW(key,NULL,NULL,NULL,NULL,NULL,NULL,
            &count,NULL,NULL,NULL,NULL)==ERROR_SUCCESS && count==0;
        RegCloseKey(key);
        if (empty) RegDeleteKeyW(HKEY_LOCAL_MACHINE,marker);
        return ok;
    }
};
UINT trust(MSIHANDLE h,bool add) {
    wchar_t data[2];
    if (!get(h,L"CustomActionData",data,2) || data[0]<L'0' || data[0]>L'3')
        return failure(h,L"Invalid trust mask",ERROR_INVALID_DATA);
    const int mask=data[0]-L'0';
    for(int n=0;n<2;n++) {
        const int i=add?n:1-n;
        if (!(mask & (1<<i))) continue;
        Certificate item;
        if (!item.open(i)) return failure(h,i?L"Open TrustedPublisher":L"Open Root",GetLastError());
        if (!item.apply(add)) return failure(h,i?L"Apply TrustedPublisher":L"Apply Root",GetLastError());
    }
    return ERROR_SUCCESS;
}
// Pin the installed DLL to the payload in this package before invoking its
// exports as SYSTEM. Do not take a path from any public MSI property.
bool matchesHost(HANDLE f) {
    HCRYPTPROV provider=0;
    HCRYPTHASH hash=0;
    BYTE buf[8192],digest[20];
    DWORD read=0,size=sizeof(digest);
    if (!CryptAcquireContextW(&provider,NULL,NULL,PROV_RSA_FULL,CRYPT_VERIFYCONTEXT)) return false;
    bool ok=!!CryptCreateHash(provider,CALG_SHA1,0,0,&hash);
    while(ok) {
        ok=!!ReadFile(f,buf,sizeof(buf),&read,NULL);
        if (!ok || !read) break;
        ok=!!CryptHashData(hash,buf,read,0);
    }
    ok=ok && CryptGetHashParam(hash,HP_HASHVAL,digest,&size,0) && size==sizeof(digest);
    if(hash) CryptDestroyHash(hash);
    CryptReleaseContext(provider,0);
    if(!ok) return false;
#ifdef _WIN64
    return !memcmp(digest,modern64,sizeof(digest)) || !memcmp(digest,legacy64,sizeof(digest));
#else
    return !memcmp(digest,win32host,sizeof(digest));
#endif
}
constexpr bool supportsPackageAcl(DWORD major,DWORD minor) {
    return major>6 || (major==6 && minor>=2);
}
static_assert(!supportsPackageAcl(5,1) && !supportsPackageAcl(5,2) &&
              !supportsPackageAcl(6,0) && !supportsPackageAcl(6,1) &&
              supportsPackageAcl(6,2) && supportsPackageAcl(6,3) &&
              supportsPackageAcl(10,0), "AppContainer requires Windows 8 or later");
// The native action resolves Common Files independently for each view. Never use a
// path supplied by a public MSI property in a deferred SYSTEM action.
bool runtimeAccessView(bool add,int csidl,REGSAM view) {
    // Deferred and rollback actions cannot read the MSI session's VersionNT.
    OSVERSIONINFOW os={};os.dwOSVersionInfoSize=sizeof(os);
    if (!GetVersionExW(&os)) return false;
    if (!supportsPackageAcl(os.dwMajorVersion,os.dwMinorVersion)) return true;
    wchar_t path[MAX_PATH];
    if (!pathOf(csidl,L"Jade",path)) return false;
    HANDLE dir=CreateFileW(path,READ_CONTROL|WRITE_DAC|FILE_READ_ATTRIBUTES|FILE_LIST_DIRECTORY,
        FILE_SHARE_READ|FILE_SHARE_WRITE,NULL,OPEN_EXISTING,
        FILE_FLAG_BACKUP_SEMANTICS|FILE_FLAG_OPEN_REPARSE_POINT,NULL);
    if (dir==INVALID_HANDLE_VALUE) {
        const DWORD error=GetLastError();
        return !add && (error==ERROR_FILE_NOT_FOUND || error==ERROR_PATH_NOT_FOUND);
    }
    struct CloseDirectory { HANDLE h; ~CloseDirectory(){CloseHandle(h);} } close={dir};
    BY_HANDLE_FILE_INFORMATION info={};
    if (!GetFileInformationByHandle(dir,&info) ||
        (info.dwFileAttributes&(FILE_ATTRIBUTE_DIRECTORY|FILE_ATTRIBUTE_REPARSE_POINT))!=FILE_ATTRIBUTE_DIRECTORY)
        return false;
    SID_IDENTIFIER_AUTHORITY authority={{0,0,0,0,0,15}};
    BYTE buffer[SECURITY_MAX_SID_SIZE]={};
    PSID packages=buffer;
    if (!InitializeSid(packages,&authority,2)) return false;
    *GetSidSubAuthority(packages,0)=2;
    *GetSidSubAuthority(packages,1)=1;
    const DWORD rx=FILE_GENERIC_READ|FILE_GENERIC_EXECUTE;
    const BYTE flags=OBJECT_INHERIT_ACE|CONTAINER_INHERIT_ACE;
    PACL acl=NULL;
    PSECURITY_DESCRIPTOR descriptor=NULL;
    if (GetSecurityInfo(dir,SE_FILE_OBJECT,DACL_SECURITY_INFORMATION,NULL,NULL,&acl,NULL,&descriptor))
        return false;
    struct FreeDescriptor { PSECURITY_DESCRIPTOR p; ~FreeDescriptor(){LocalFree(p);} } freeDescriptor={descriptor};
    if (!acl || !IsValidAcl(acl)) return false;

    // Track only the explicit ACE we created, bound to this directory's file ID.
    // Inherited and administrator-provided permissions must survive removal.
    const DWORD id[]={info.dwVolumeSerialNumber,info.nFileIndexHigh,info.nFileIndexLow};
    const wchar_t value[]=L"JadeRuntimePackageRX";
    HKEY key=NULL;
    if (RegCreateKeyExW(HKEY_LOCAL_MACHINE,marker,0,NULL,0,KEY_QUERY_VALUE|KEY_SET_VALUE|view,NULL,&key,NULL))
        return false;
    struct CloseKey { HKEY h; ~CloseKey(){RegCloseKey(h);} } closeKey={key};
    DWORD saved[3]={},size=sizeof(saved),type=0;
    bool owned=!RegQueryValueExW(key,value,NULL,&type,reinterpret_cast<BYTE*>(saved),&size) &&
               type==REG_BINARY && size==sizeof(id) && !memcmp(id,saved,sizeof(id));
    if (!add && !owned) return true;
    DWORD insert=acl->AceCount,remove=acl->AceCount;
    for (DWORD i=0;i<acl->AceCount;i++) {
        void* raw=NULL;
        if (!GetAce(acl,i,&raw)) return false;
        const ACCESS_ALLOWED_ACE* ace=static_cast<ACCESS_ALLOWED_ACE*>(raw);
        BYTE f=ace->Header.AceFlags;
        if ((f&INHERITED_ACE) && insert==acl->AceCount) insert=i;
        if (ace->Header.AceType!=ACCESS_ALLOWED_ACE_TYPE ||
            !EqualSid(const_cast<DWORD*>(&ace->SidStart),packages)) continue;
        if (add && (f&flags)==flags && !(f&(INHERIT_ONLY_ACE|NO_PROPAGATE_INHERIT_ACE)) &&
            (ace->Mask&rx)==rx) return true;
        if (!add && f==flags && ace->Mask==rx) remove=i;
    }
    if (!add && remove==acl->AceCount) return !RegDeleteValueW(key,value);
    DWORD capacity=acl->AclSize+sizeof(ACCESS_ALLOWED_ACE)+GetLengthSid(packages);
    if (capacity>65535) return false;
    PACL updated=static_cast<PACL>(LocalAlloc(LPTR,capacity));
    if (!updated) return false;
    FreeDescriptor freeAcl={updated};
    if (!InitializeAcl(updated,capacity,ACL_REVISION_DS)) return false;
    for (DWORD i=0;i<=acl->AceCount;i++) {
        if (add && i==insert && !AddAccessAllowedAceEx(updated,ACL_REVISION_DS,flags,rx,packages)) return false;
        if (i==acl->AceCount || i==remove) continue;
        void* raw=NULL;
        if (!GetAce(acl,i,&raw) || !AddAce(updated,ACL_REVISION_DS,MAXDWORD,raw,
                                          static_cast<ACE_HEADER*>(raw)->AceSize)) return false;
    }
    if (SetSecurityInfo(dir,SE_FILE_OBJECT,DACL_SECURITY_INFORMATION,NULL,NULL,updated,NULL)) return false;
    const LONG status=add ? RegSetValueExW(key,value,0,REG_BINARY,reinterpret_cast<const BYTE*>(id),sizeof(id))
                          : RegDeleteValueW(key,value);
    if (status) SetSecurityInfo(dir,SE_FILE_OBJECT,DACL_SECURITY_INFORMATION,NULL,NULL,acl,NULL);
    return status==ERROR_SUCCESS;
}
bool runtimeAccess(bool add) {
#ifdef _WIN64
    return runtimeAccessView(add,CSIDL_PROGRAM_FILES_COMMONX86,KEY_WOW64_32KEY) &&
           runtimeAccessView(add,CSIDL_PROGRAM_FILES_COMMON,KEY_WOW64_64KEY);
#else
    return runtimeAccessView(add,CSIDL_PROGRAM_FILES_COMMON,0);
#endif
}
UINT registrationFailure(MSIHANDLE h,const wchar_t* path,const wchar_t* operation,
                         DWORD code,bool isHresult=false) {
    // MSI expands bracket expressions even inside substituted record fields.
    wchar_t escaped[4*MAX_PATH];
    wchar_t* out=escaped;
    for (const wchar_t* p=path;*p;++p) {
        if (*p==L'[' || *p==L']') {
            *out++=L'['; *out++=L'\\'; *out++=*p; *out++=L']';
        } else *out++=*p;
    }
    *out=0;
    MSIHANDLE record=MsiCreateRecord(1);
    if (!record) return failure(h,operation,code);
    wchar_t text[256];
    StringCchPrintfW(text,ARRAYSIZE(text),
        L"Jade (%u-bit) %s failed for \"[1]\". %s=0x%08lX (%lu)",
        static_cast<unsigned>(sizeof(void*)*8),operation,
        isHresult?L"HRESULT":L"Win32",code,code);
    MsiRecordSetStringW(record,0,text);
    MsiRecordSetStringW(record,1,escaped);
    MsiProcessMessage(h,INSTALLMESSAGE_INFO,record);
    MsiCloseHandle(record);
    return failed;
}
UINT registration(MSIHANDLE h,bool install) {
    wchar_t path[MAX_PATH];
    if (!pathOf(CSIDL_PROGRAM_FILES_COMMON,L"Jade\\ModernIEFrame.dll",path))
        return failure(h,L"Resolve Common Files",ERROR_PATH_NOT_FOUND);
    HANDLE file=CreateFileW(path,GENERIC_READ,FILE_SHARE_READ,NULL,OPEN_EXISTING,
                            FILE_ATTRIBUTE_NORMAL|FILE_FLAG_OPEN_REPARSE_POINT,NULL);
    if (file==INVALID_HANDLE_VALUE) {
        DWORD err=GetLastError();
        return !install && (err==ERROR_FILE_NOT_FOUND || err==ERROR_PATH_NOT_FOUND) ?
            ERROR_SUCCESS:registrationFailure(h,path,L"CreateFileW",err);
    }
    if (!matchesHost(file)) {
        CloseHandle(file);
        return registrationFailure(h,path,L"Installed host hash check",ERROR_INVALID_DATA);
    }
    HRESULT init=CoInitializeEx(NULL,COINIT_APARTMENTTHREADED);
    UINT result=ERROR_SUCCESS;
    HMODULE dll=LoadLibraryExW(path,NULL,LOAD_WITH_ALTERED_SEARCH_PATH);
    if (!dll) {
        const DWORD error=GetLastError();
        result=registrationFailure(h,path,L"LoadLibraryExW",error);
    } else {
        typedef HRESULT (STDAPICALLTYPE *RegisterFn)();
        RegisterFn fn=reinterpret_cast<RegisterFn>(GetProcAddress(dll,
            install?"DllRegisterServer":"DllUnregisterServer"));
        if (!fn) {
            const DWORD error=GetLastError();
            result=registrationFailure(h,path,install?L"GetProcAddress(DllRegisterServer)":
                                        L"GetProcAddress(DllUnregisterServer)",error);
        } else {
            const HRESULT hr=fn();
            if (FAILED(hr))
                result=registrationFailure(h,path,install?L"DllRegisterServer":L"DllUnregisterServer",
                                           static_cast<DWORD>(hr),true);
        }
        FreeLibrary(dll);
    }
    if(SUCCEEDED(init)) CoUninitialize();
    CloseHandle(file);
    return result;
}
}
ACTION(PlanTrust) {
    int add=0,remove=0;
    for (int i=0;i<2;i++) {
        Certificate item;
        if (!item.open(i,true)) return failure(h,i?L"Plan TrustedPublisher":L"Plan Root",GetLastError());
        if (!item.existing) add|=1<<i;
        if (item.owned()) remove|=1<<i;
    }
    const wchar_t a[2]={static_cast<wchar_t>('0'+add),0},r[2]={static_cast<wchar_t>('0'+remove),0};
    if (MsiSetPropertyW(h,L"TrustAdd",L"3")||MsiSetPropertyW(h,L"UndoTrustAdd",a)||
        MsiSetPropertyW(h,L"TrustRemove",r)||MsiSetPropertyW(h,L"UndoTrustRemove",r)||
        MsiSetPropertyW(h,L"StopApps",number(h,L"JADE_CLOSE_APPS")==1?L"1":L"0")) return failed;
    return ERROR_SUCCESS;
}
ACTION(AddTrust) {return trust(h,true);}
ACTION(RemoveTrust) {return trust(h,false);}
ACTION(GrantRuntimeAccess) {(void)h;return runtimeAccess(true)?ERROR_SUCCESS:failed;}
ACTION(RevokeRuntimeAccess) {(void)h;return runtimeAccess(false)?ERROR_SUCCESS:failed;}
ACTION(RegisterHost) {return registration(h,true);}
ACTION(UnregisterHost) {return registration(h,false);}

