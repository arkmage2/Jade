// A dedicated local COM class. Never accept a path, command line, printer
// name or output file from a tab. All printer choices belong to the user.
#include <wininet.h>

namespace {
constexpr DISPID kStoreFavicon = 10;
#if !defined(BUILD_LEGACY_X64) && !defined(BUILD_LEGACY_IE6)
constexpr DWORD kMaxFaviconUrl = 2048;
constexpr DWORD kMaxFaviconBytes = 256 * 1024;

struct FaviconCacheStatus {
    DWORD create = ERROR_CANCELLED;
    DWORD write = ERROR_CANCELLED;
    DWORD commit = ERROR_CANCELLED;
};

bool IsFaviconCacheUrl(const std::wstring& url) {
    if (url.size() > kMaxFaviconUrl) return false;
    const bool http = url.size() > 7 && !_wcsnicmp(url.c_str(), L"http://", 7);
    const bool https = url.size() > 8 && !_wcsnicmp(url.c_str(), L"https://", 8);
    if (!http && !https) return false;
    for (wchar_t ch : url) {
        if (ch < 0x20 || (ch >= 0x7f && ch <= 0x9f)) return false;
    }
    return true;
}

bool IsFaviconIco(const BYTE* bytes, DWORD size) {
    return bytes && size >= 6 && size <= kMaxFaviconBytes &&
        bytes[0] == 0 && bytes[1] == 0 && bytes[2] == 1 && bytes[3] == 0 &&
        (bytes[4] || bytes[5]);
}

FaviconCacheStatus StoreFavicon(const std::wstring& url, const BYTE* bytes, DWORD size) {
    FaviconCacheStatus status;
    if (!IsFaviconCacheUrl(url) || !IsFaviconIco(bytes, size)) {
        status.create = ERROR_INVALID_PARAMETER;
        return status;
    }

    HMODULE module = LoadLibraryW(L"wininet.dll");
    if (!module) {
        status.create = GetLastError();
        return status;
    }
    const auto create = reinterpret_cast<decltype(&CreateUrlCacheEntryW)>(
        GetProcAddress(module, "CreateUrlCacheEntryW"));
    const auto commit = reinterpret_cast<decltype(&CommitUrlCacheEntryW)>(
        GetProcAddress(module, "CommitUrlCacheEntryW"));
    wchar_t path[MAX_PATH] = {};
    if (!create || !commit) {
        status.create = ERROR_PROC_NOT_FOUND;
    } else if (!create(url.c_str(), size, L"ico", path, 0)) {
        status.create = GetLastError();
    } else {
        status.create = ERROR_SUCCESS;
        HANDLE file = CreateFileW(path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS,
                                  FILE_ATTRIBUTE_NORMAL, NULL);
        if (file == INVALID_HANDLE_VALUE) {
            status.write = GetLastError();
        } else {
            DWORD written = 0;
            if (!WriteFile(file, bytes, size, &written, NULL))
                status.write = GetLastError();
            else
                status.write = written == size ? ERROR_SUCCESS : ERROR_WRITE_FAULT;
            if (!CloseHandle(file) && status.write == ERROR_SUCCESS)
                status.write = GetLastError();
        }
        if (status.write == ERROR_SUCCESS) {
            const FILETIME unknown = {};
            wchar_t headers[] = L"HTTP/1.1 200 OK\r\nContent-Type: image/x-icon\r\n\r\n";
            status.commit = commit(url.c_str(), path, unknown, unknown, NORMAL_CACHE_ENTRY,
                                   headers, _countof(headers) - 1, NULL, NULL)
                ? ERROR_SUCCESS : GetLastError();
        }
        if (status.commit != ERROR_SUCCESS) DeleteFileW(path);
    }
    FreeLibrary(module);
    return status;
}
#endif
} // namespace

#ifndef JADE_FAVICON_CACHE_ONLY
#include <aclapi.h>
#include <ole2.h>
#include <exdisp.h>
#include <new>
#include <cstdint>
#include <commdlg.h>
#include <shobjidl.h>
#include <shellapi.h>
#include <shlobj.h>
#include <urlhist.h>
#include <float.h>
#include <memory>
#include <type_traits>
#include <algorithm>
#pragma comment(lib, "oleaut32.lib")
#pragma comment(lib, "shell32.lib")
#pragma comment(lib, "uuid.lib")
#if !defined(BUILD_LEGACY_X64) && !defined(BUILD_LEGACY_IE6)
#pragma comment(linker, "/manifestdependency:\"type='win32' name='Microsoft.Windows.Common-Controls' version='6.0.0.0' processorArchitecture='*' publicKeyToken='6595b64144ccf1df' language='*'\"")
#endif

namespace {
const CLSID kDesktopBroker =
    {0x17f89288,0x2976,0x49f2,{0xad,0x27,0x03,0x66,0xe3,0xcd,0x35,0x73}};

bool DesktopIdentity(DWORD& level) {
    level = 0;
    if (!JadeOS().identityKnown || JadeOS().container) return false;
    if (JadeOS().major < 6) return true;
    HANDLE h = NULL;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &h)) return false;
    Handle token(h);
    struct { SID_AND_ATTRIBUTES label; BYTE sid[SECURITY_MAX_SID_SIZE]; } info = {};
    DWORD bytes = 0;
    if (!GetTokenInformation(h, static_cast<TOKEN_INFORMATION_CLASS>(25),
        &info, sizeof(info), &bytes) || !IsValidSid(info.label.Sid)) return false;
    const BYTE n = *GetSidSubAuthorityCount(info.label.Sid);
    level = n ? *GetSidSubAuthority(info.label.Sid,n-1) : 0;
    return level >= 0x2000 && level < 0x3000;
}

bool SameDesktopUser() {
    HANDLE process = NULL, client = NULL;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &process)) return false;
    Handle own(process);
    if (FAILED(CoImpersonateClient())) return false;
    const BOOL opened = OpenThreadToken(GetCurrentThread(), TOKEN_QUERY, TRUE, &client);
    if (FAILED(CoRevertToSelf())) ExitProcess(ERROR_ACCESS_DENIED);
    if (!opened) return false;
    Handle caller(client);
    struct User { TOKEN_USER u; BYTE buf[SECURITY_MAX_SID_SIZE]; } a = {}, b = {};
    DWORD x = 0, y = 0, bytes = 0;
    return GetTokenInformation(process, TokenUser, &a, sizeof(a), &bytes) &&
           GetTokenInformation(client, TokenUser, &b, sizeof(b), &bytes) &&
           EqualSid(a.u.User.Sid, b.u.User.Sid) &&
           GetTokenInformation(process, TokenSessionId, &x, sizeof(x), &bytes) &&
           GetTokenInformation(client, TokenSessionId, &y, sizeof(y), &bytes) && x == y;
}

void PrintTrace(const char* step, DWORD code = 0);

// Only provision the fixed per-user profile. Pin both components before
// repairing an existing descriptor on behalf of a Protected Mode tab.
HRESULT PrepareJadeProfile(VARIANT* reply, bool createBase = false) {
    const auto fail = [](const char* step, DWORD error) {
        PrintTrace(step, error);
        return HRESULT_FROM_WIN32(error);
    };
    const bool labeled = JadeOS().major >= 6;
    wchar_t local[MAX_PATH] = {};
    HRESULT hr = SHGetFolderPathW(NULL, CSIDL_LOCAL_APPDATA |
        (createBase || labeled ? CSIDL_FLAG_CREATE : 0), NULL, 0, local);
    if (FAILED(hr)) {
        PrintTrace("profile LocalAppData resolve",
            HRESULT_FACILITY(hr) == FACILITY_WIN32 ? HRESULT_CODE(hr) : static_cast<DWORD>(hr));
        return hr;
    }
    if (!local[0]) return fail("profile LocalAppData resolve", ERROR_PATH_NOT_FOUND);

    const DWORD share = FILE_SHARE_READ | FILE_SHARE_WRITE;
    const DWORD flags = FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT;
    const auto pin = [&](const std::wstring& path, DWORD access, Handle& directory) -> DWORD {
        directory.reset(CreateFileW(path.c_str(), access, share, NULL, OPEN_EXISTING, flags, NULL));
        if (!directory.valid()) return GetLastError();
        BY_HANDLE_FILE_INFORMATION info = {};
        if (!GetFileInformationByHandle(directory.get(), &info)) return GetLastError();
        if (!(info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) ||
            (info.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT)) return ERROR_DIRECTORY;
        return ERROR_SUCCESS;
    };

    const std::wstring root = std::wstring(local) + L"\\Jade";
    const auto prepared = [&]() -> HRESULT {
        if (reply) {
            BSTR path = SysAllocString(root.c_str());
            if (!path) return E_OUTOFMEMORY;
            reply->bstrVal = path;
            reply->vt = VT_BSTR;
        }
        return S_OK;
    };
    if (!CreateDirectoryW(root.c_str(), NULL)) {
        const DWORD error = GetLastError();
        if (error != ERROR_ALREADY_EXISTS) return fail("profile parent create", error);
    }
    Handle pinned;
    DWORD error = pin(root, FILE_READ_ATTRIBUTES | (labeled ? READ_CONTROL : 0), pinned);
    if (error) return fail("profile parent open", error);

    using ToSid = BOOL (WINAPI*)(PSID, LPWSTR*);
    using FromSddl = BOOL (WINAPI*)(LPCWSTR,DWORD,PSECURITY_DESCRIPTOR*,PULONG);
    HMODULE advapi = GetModuleHandleW(L"advapi32.dll");
    const auto sidText = reinterpret_cast<ToSid>(GetProcAddress(advapi, "ConvertSidToStringSidW"));
    const auto convert = reinterpret_cast<FromSddl>(
        GetProcAddress(advapi, "ConvertStringSecurityDescriptorToSecurityDescriptorW"));
    if (!sidText || !convert) return fail("profile SDDL APIs", ERROR_PROC_NOT_FOUND);

    HANDLE token = NULL;
    hr = CoImpersonateClient();
    if (FAILED(hr)) {
        PrintTrace("profile CoImpersonateClient", static_cast<DWORD>(hr));
        return hr;
    }
    const BOOL opened = OpenThreadToken(GetCurrentThread(), TOKEN_QUERY, TRUE, &token);
    error = opened ? ERROR_SUCCESS : GetLastError();
    if (FAILED(CoRevertToSelf())) ExitProcess(ERROR_ACCESS_DENIED);
    if (error) return fail("profile OpenThreadToken", error);
    Handle caller(token);
    struct User { TOKEN_USER u; BYTE data[SECURITY_MAX_SID_SIZE]; } user = {};
    DWORD bytes = 0;
    LPWSTR text = NULL;
    if (!GetTokenInformation(token, TokenUser, &user, sizeof(user), &bytes) ||
        !sidText(user.u.User.Sid, &text)) return fail("profile user SID", GetLastError());
    std::wstring daclSddl = std::wstring(L"D:P(A;OICI;FA;;;SY)(A;OICI;FA;;;") + text + L")";
    LocalFree(text);
    struct Package { PSID sid; BYTE data[SECURITY_MAX_SID_SIZE]; } package = {};
    if (JadeOS().supportsContainers()) {
        if (!GetTokenInformation(token, static_cast<TOKEN_INFORMATION_CLASS>(31),
                                 &package, sizeof(package), &bytes))
            return fail("profile package token", GetLastError());
        if (package.sid) {
            if (!sidText(package.sid, &text)) return fail("profile package SID", GetLastError());
            daclSddl += std::wstring(L"(A;OICI;0x1301bf;;;") + text + L")";
            LocalFree(text);
        }
    }

    using SecurityBuffer = std::unique_ptr<void, decltype(&LocalFree)>;
    PSECURITY_DESCRIPTOR descriptor = NULL;
    if (!convert((daclSddl + L"S:(ML;OICI;NW;;;LW)").c_str(), 1, &descriptor, NULL))
        return fail("profile SDDL convert", GetLastError());
    SecurityBuffer desired(descriptor, &LocalFree);
    SECURITY_ATTRIBUTES sa = {sizeof(sa), descriptor, FALSE};
    const std::wstring profile = root + L"\\User Data";
    error = CreateDirectoryW(profile.c_str(), &sa) ? ERROR_SUCCESS : GetLastError();
    if (labeled && (error == ERROR_PRIVILEGE_NOT_HELD || error == ERROR_ACCESS_DENIED)) {
        PrintTrace("profile leaf create with label", error);
        PSECURITY_DESCRIPTOR daclDescriptor = NULL;
        if (!convert(daclSddl.c_str(), 1, &daclDescriptor, NULL))
            return fail("profile DACL SDDL convert", GetLastError());
        SecurityBuffer daclOnly(daclDescriptor, &LocalFree);
        sa.lpSecurityDescriptor = daclDescriptor;
        error = CreateDirectoryW(profile.c_str(), &sa) ? ERROR_SUCCESS : GetLastError();
    }
    if (error && error != ERROR_ALREADY_EXISTS) return fail("profile leaf create", error);
    if (!labeled) return prepared();

    Handle directory;
    error = pin(profile, FILE_READ_ATTRIBUTES | READ_CONTROL, directory);
    if (error) return fail("profile leaf open", error);

    const auto query = reinterpret_cast<decltype(&GetSecurityInfo)>(
        GetProcAddress(advapi, "GetSecurityInfo"));
    const auto setNamed = reinterpret_cast<decltype(&SetNamedSecurityInfoW)>(
        GetProcAddress(advapi, "SetNamedSecurityInfoW"));
    const auto getDacl = reinterpret_cast<decltype(&GetSecurityDescriptorDacl)>(
        GetProcAddress(advapi, "GetSecurityDescriptorDacl"));
    const auto getAce = reinterpret_cast<decltype(&GetAce)>(GetProcAddress(advapi, "GetAce"));
    const auto merge = reinterpret_cast<decltype(&SetEntriesInAclW)>(
        GetProcAddress(advapi, "SetEntriesInAclW"));
    if (!query || !setNamed || !getDacl || !getAce || !merge)
        return fail("profile security APIs", ERROR_PROC_NOT_FOUND);

    PACL wantedDacl = NULL, wantedLabel = NULL;
    BOOL present = FALSE, defaulted = FALSE;
    if (!getDacl(desired.get(), &present, &wantedDacl, &defaulted))
        return fail("profile extract DACL", GetLastError());
    if (!present || !wantedDacl) return fail("profile extract DACL", ERROR_INVALID_SECURITY_DESCR);
    if (!GetSecurityDescriptorSacl(desired.get(), &present, &wantedLabel, &defaulted))
        return fail("profile extract label", GetLastError());
    if (!present || !wantedLabel) return fail("profile extract label", ERROR_INVALID_SECURITY_DESCR);

    const SECURITY_INFORMATION labelInfo = 0x10; // LABEL_SECURITY_INFORMATION (Vista+).
    PACL dacl = NULL;
    PSECURITY_DESCRIPTOR actual = NULL;
    error = query(directory.get(), SE_FILE_OBJECT, DACL_SECURITY_INFORMATION,
        NULL, NULL, &dacl, NULL, &actual);
    SecurityBuffer existing(actual, &LocalFree);
    if (error) return fail("profile read security descriptor", error);

    // Check both the effective ACE and its inheritance. Preserve existing
    // discretionary entries when adding the required user or package access.
    const auto contains = [&](PACL acl, const ACCESS_ALLOWED_ACE* wanted) {
        if (!acl) return false;
        const BYTE flags = OBJECT_INHERIT_ACE | CONTAINER_INHERIT_ACE |
            INHERIT_ONLY_ACE | NO_PROPAGATE_INHERIT_ACE;
        for (WORD i = 0; i < acl->AceCount; ++i) {
            PVOID raw = NULL;
            if (!getAce(acl, i, &raw)) return false;
            const auto* ace = static_cast<ACCESS_ALLOWED_ACE*>(raw);
            if (ace->Header.AceType == wanted->Header.AceType &&
                (ace->Header.AceFlags & flags) == (wanted->Header.AceFlags & flags) &&
                (ace->Mask & wanted->Mask) == wanted->Mask &&
                EqualSid(const_cast<DWORD*>(&ace->SidStart), const_cast<DWORD*>(&wanted->SidStart)))
                return true;
        }
        return false;
    };

    EXPLICIT_ACCESSW grants[3] = {};
    ULONG count = 0;
    for (WORD i = 0; i < wantedDacl->AceCount; ++i) {
        PVOID raw = NULL;
        if (!getAce(wantedDacl, i, &raw)) return fail("profile read expected DACL", GetLastError());
        auto* ace = static_cast<ACCESS_ALLOWED_ACE*>(raw);
        if (contains(dacl, ace)) continue;
        EXPLICIT_ACCESSW& grant = grants[count++];
        grant.grfAccessPermissions = ace->Mask;
        grant.grfAccessMode = GRANT_ACCESS;
        grant.grfInheritance = SUB_CONTAINERS_AND_OBJECTS_INHERIT;
        grant.Trustee.TrusteeForm = TRUSTEE_IS_SID;
        grant.Trustee.TrusteeType = TRUSTEE_IS_UNKNOWN;
        grant.Trustee.ptstrName = reinterpret_cast<LPWSTR>(&ace->SidStart);
    }
    if (count) {
        PACL updatedDacl = NULL;
        error = merge(count, grants, dacl, &updatedDacl);
        SecurityBuffer updated(updatedDacl, &LocalFree);
        if (error) return fail("profile merge DACL", error);
        error = setNamed(const_cast<LPWSTR>(profile.c_str()), SE_FILE_OBJECT,
            DACL_SECURITY_INFORMATION, NULL, NULL, updatedDacl, NULL);
        if (error) return fail("profile SetNamedSecurityInfoW DACL", error);
    }
    const auto ensureLabel = [&](const std::wstring& path, HANDLE handle, PACL wanted,
        const char* readStep, const char* setStep, const char* verifyStep) -> DWORD {
        PVOID rawLabel = NULL;
        if (!getAce(wanted, 0, &rawLabel)) {
            const DWORD error = GetLastError();
            PrintTrace(readStep, error);
            return error;
        }
        const auto* expected = static_cast<ACCESS_ALLOWED_ACE*>(rawLabel);
        PACL current = NULL;
        PSECURITY_DESCRIPTOR descriptor = NULL;
        DWORD status = query(handle, SE_FILE_OBJECT, labelInfo, NULL, NULL, NULL, &current, &descriptor);
        SecurityBuffer existing(descriptor, &LocalFree);
        if (status) {
            PrintTrace(readStep, status);
            return status;
        }
        if (contains(current, expected)) return ERROR_SUCCESS;
        status = setNamed(const_cast<LPWSTR>(path.c_str()), SE_FILE_OBJECT,
            labelInfo, NULL, NULL, NULL, wanted);
        if (status) {
            PrintTrace(setStep, status);
            return status;
        }
        descriptor = NULL;
        status = query(handle, SE_FILE_OBJECT, labelInfo, NULL, NULL, NULL, &current, &descriptor);
        SecurityBuffer verified(descriptor, &LocalFree);
        if (!status && !contains(current, expected)) status = ERROR_INVALID_SECURITY_DESCR;
        if (status) PrintTrace(verifyStep, status);
        return status;
    };

    // Label the Jade parent itself. The profile's separate OI/CI label
    // provides inheritance within User Data.
    PSECURITY_DESCRIPTOR parentDescriptor = NULL;
    if (!convert(L"S:(ML;;NW;;;LW)", 1, &parentDescriptor, NULL))
        return fail("profile parent SDDL convert", GetLastError());
    SecurityBuffer desiredParent(parentDescriptor, &LocalFree);
    PACL wantedParentLabel = NULL;
    if (!GetSecurityDescriptorSacl(desiredParent.get(), &present, &wantedParentLabel, &defaulted))
        return fail("profile parent extract label", GetLastError());
    if (!present || !wantedParentLabel)
        return fail("profile parent extract label", ERROR_INVALID_SECURITY_DESCR);
    error = ensureLabel(root, pinned.get(), wantedParentLabel,
        "profile parent read label", "profile parent set label", "profile parent verify label");
    if (error) return HRESULT_FROM_WIN32(error);
    // Verify the leaf after any inheritance changes caused by relabeling its parent.
    error = ensureLabel(profile, directory.get(), wantedLabel,
        "profile leaf read label", "profile leaf set label", "profile leaf verify label");
    if (error) return HRESULT_FROM_WIN32(error);
    return prepared();
}

struct VisitCache {
    DWORD thread = 0;
    IUrlHistoryStg2* history = nullptr;
    bool denied = false;
    std::wstring lastUrl;
    std::wstring lastTitle;
};
VisitCache g_visit;

bool VisitDenied(HRESULT hr) {
    return hr == E_ACCESSDENIED || hr == HRESULT_FROM_WIN32(ERROR_ACCESS_DENIED) ||
        hr == HRESULT_FROM_WIN32(ERROR_CANCELLED);
}

bool VisitDisconnected(HRESULT hr) {
    return hr == RPC_E_SERVER_DIED || hr == RPC_E_DISCONNECTED ||
        hr == CO_E_OBJNOTCONNECTED || hr == HRESULT_FROM_WIN32(RPC_S_SERVER_UNAVAILABLE);
}

HRESULT ConnectVisitCache() {
    IUrlHistoryStg2* created = nullptr;
    const HRESULT hr = CoCreateInstance(CLSID_CUrlHistory, NULL, CLSCTX_INPROC_SERVER,
                                        IID_PPV_ARGS(&created));
    PrintTrace("history CoCreate", static_cast<DWORD>(hr));
    if (VisitDenied(hr)) g_visit.denied = true;
    if (FAILED(hr)) return hr;
    g_visit.history = created;
    g_visit.thread = GetCurrentThreadId();
    return S_OK;
}

HRESULT AddVisit(BSTR url, BSTR title) {
    if (!url || SysStringLen(url) > 4096 || SysStringLen(title) > 1024 ||
        wcslen(url) != SysStringLen(url) || wcspbrk(url, L"\r\n\t\\ ")) return E_INVALIDARG;
    const wchar_t* host = !_wcsnicmp(url,L"https://",8) ? url+8 :
                          !_wcsnicmp(url,L"http://",7) ? url+7 : NULL;
    if (!host || !*host || !wcsspn(host,L"abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-.[") ||
        wcscspn(host,L"@") < wcscspn(host,L"/?#") || !_wcsnicmp(host,L"127.",4) ||
        !_wcsnicmp(host,L"[::1]",5)) return E_INVALIDARG;
    if (g_visit.thread && g_visit.thread != GetCurrentThreadId()) {
        // The cached pointer belongs to another STA. Leave it for that
        // apartment and open a new one here.
        g_visit.history = nullptr;
        g_visit.thread = 0;
        g_visit.lastUrl.clear();
        g_visit.lastTitle.clear();
    }
    const wchar_t* caption = title && SysStringLen(title) ? title : L"";
    if (g_visit.lastUrl == url && (!caption[0] || g_visit.lastTitle == caption))
        return S_OK;
    if (g_visit.denied) {
        PrintTrace("history denied", static_cast<DWORD>(E_ACCESSDENIED));
        return E_ACCESSDENIED;
    }
    const bool titleOnly = g_visit.lastUrl == url;
    if (!g_visit.history) {
        const HRESULT connected = ConnectVisitCache();
        if (FAILED(connected)) return connected;
    }
    const DWORD flags = titleOnly ? ADDURL_ADDTOCACHE : ADDURL_ADDTOHISTORYANDCACHE;
    HRESULT hr = g_visit.history->AddUrl(url, caption[0] ? title : NULL, flags);
    PrintTrace("history AddUrl", static_cast<DWORD>(hr));
    if (VisitDisconnected(hr) && !g_visit.denied) {
        g_visit.history->Release();
        g_visit.history = nullptr;
        hr = ConnectVisitCache();
        if (SUCCEEDED(hr) && g_visit.history) {
            hr = g_visit.history->AddUrl(url, caption[0] ? title : NULL, flags);
            PrintTrace("history AddUrl retry", static_cast<DWORD>(hr));
        }
    }
    if (SUCCEEDED(hr)) {
        g_visit.lastUrl = url;
        g_visit.lastTitle = caption;
    }
    return hr;
}

void PrintTrace(const char* step, DWORD code) {
    wchar_t dir[MAX_PATH] = {};
    DWORD n = GetTempPathW(MAX_PATH,dir);
    if (!n || n >= MAX_PATH) return;
    Handle log(CreateFileW((std::wstring(dir)+L"jade_print.log").c_str(), FILE_APPEND_DATA,
        FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_ALWAYS,
        FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT, NULL));
    if (!log.valid()) return;
    char line[180] = {};
    int len = sprintf_s(line, "[bridge %lu %lu] %s 0x%08lX\r\n",GetCurrentProcessId(),GetTickCount(),step,code);
    DWORD written = 0;
    if (len > 0) WriteFile(log.get(),line,static_cast<DWORD>(len),&written,NULL);
}
// Old printer drivers can leave floating-point exceptions unmasked.
class PrinterFpuScope {
 public:
  PrinterFpuScope() { _controlfp_s(&saved_, 0, 0); }
  ~PrinterFpuScope() {
    _clearfp();
    unsigned ignored;
    _controlfp_s(&ignored, saved_, _MCW_EM | _MCW_RC | _MCW_DN
#if defined(_M_IX86)
                 | _MCW_PC | _MCW_IC
#endif
    );
  }
 private:
  unsigned saved_ = 0;
};

// Keep SEH in a leaf with no C++ unwind objects. The caller restores the
// floating-point environment on both normal and exceptional returns.
template <typename F, typename R>
__declspec(noinline) DWORD InvokeDriver(F* call, R* result) {
  __try {
    *result = (*call)();
    return 0;
  } __except (EXCEPTION_EXECUTE_HANDLER) {
    return GetExceptionCode();
  }
}

template<class T> void DriverFault(T&) {}
void DriverFault(HRESULT& result) { result = E_FAIL; }

template <typename F>
auto PrinterCall(F call) {
  decltype(call()) result{};
  DWORD fault;
  {
    PrinterFpuScope restore;
    fault = InvokeDriver(&call, &result);
  }
  if (fault) {
    PrintTrace("driver exception", fault);
    ::SetLastError(ERROR_GEN_FAILURE);
    DriverFault(result);
  }
  return result;
}

struct PrinterDcDeleter {
  void operator()(HDC dc) const { PrinterCall([&] { return ::DeleteDC(dc); }); }
};
using PrinterDc = std::unique_ptr<std::remove_pointer_t<HDC>, PrinterDcDeleter>;

PrinterDc SelectPrinter(HWND owner) {
  HMODULE dialogs = ::LoadLibraryW(L"comdlg32.dll");
  if (!dialogs) return {};
  if (!::IsWindow(owner) || ::GetAncestor(owner, GA_ROOT) != owner) {

    return {};
  }
  using ExtendedError = DWORD(WINAPI*)();
  const auto error = reinterpret_cast<ExtendedError>(
      ::GetProcAddress(dialogs, "CommDlgExtendedError"));
  constexpr DWORD flags = PD_RETURNDC | PD_ALLPAGES | PD_NOSELECTION | PD_NOPAGENUMS |
                          PD_USEDEVMODECOPIESANDCOLLATE;
  using ExtendedDialog = HRESULT(WINAPI*)(LPPRINTDLGEXW);
  const auto extended = reinterpret_cast<ExtendedDialog>(
      ::GetProcAddress(dialogs, "PrintDlgExW"));
  if (extended) {
    PRINTDLGEXW options{};
    options.lStructSize = sizeof(options);
    options.hwndOwner = owner;
    options.Flags = flags;
    options.nStartPage = START_PAGE_GENERAL;
    options.nCopies = 1;
    options.nMinPage = 1;
    options.nMaxPage = 65535;
    ::SetLastError(ERROR_SUCCESS);
    DWORD last = 0;
    const HRESULT result = PrinterCall([&] {
      const auto hr = extended(&options);
      last = ::GetLastError();
      return hr;
    });
    PrintTrace("PrintDlgExW", result);
    if (FAILED(result)) {
      PrintTrace("PrintDlgExW last error", last);
      PrintTrace("PrintDlgExW extended", error ? error() : 0);
    }

    if (options.hDevMode)
      ::GlobalFree(options.hDevMode);
    if (options.hDevNames)
      ::GlobalFree(options.hDevNames);
    PrinterDc dc(options.hDC);
    if (SUCCEEDED(result)) {
      if (options.dwResultAction != PD_RESULT_PRINT)
        return {};
      if (dc)
        return dc;

    }
    // A lower-integrity process may not disable the parent IE frame.
    DWORD owner_pid = 0;
    ::GetWindowThreadProcessId(owner, &owner_pid);
    if (owner_pid != ::GetCurrentProcessId() || result == E_ACCESSDENIED ||
        last == ERROR_ACCESS_DENIED)
      owner = nullptr;
  }

  using Dialog = BOOL(WINAPI*)(LPPRINTDLGW);
  const auto basic = reinterpret_cast<Dialog>(
      ::GetProcAddress(dialogs, "PrintDlgW"));
  PRINTDLGW options{};
  options.lStructSize = sizeof(options);
  options.hwndOwner = owner;
  options.Flags = flags;
  options.nCopies = 1;
  options.nMinPage = 1;
  options.nMaxPage = 65535;
  ::SetLastError(ERROR_SUCCESS);
  DWORD last = 0;
  const bool selected = basic && PrinterCall([&] {
    const BOOL ok = basic(&options);
    last = ::GetLastError();
    return ok;
  });
  const DWORD extended_error = !selected && error ? error() : 0;
  PrintTrace("PrintDlgW", extended_error);
  if (!selected)
    PrintTrace("PrintDlgW last error", last);


  if (options.hDevMode)
    ::GlobalFree(options.hDevMode);
  if (options.hDevNames)
    ::GlobalFree(options.hDevNames);
  PrinterDc dc(options.hDC);
  return selected ? std::move(dc) : PrinterDc();
}

struct PrinterCaps {
  int width, height, x, y;
  bool Valid() const {
    return width > 0 && height > 0 && x > 0 && y > 0 &&
           double(width) / x > 0.5 && double(height) / y > 0.5 &&
           double(width) / x <= 200 && double(height) / y <= 200;
  }
};

PrinterCaps ReadPrinterCaps(HDC dc) {
  return PrinterCall([&] {
    return PrinterCaps{::GetDeviceCaps(dc, HORZRES), ::GetDeviceCaps(dc, VERTRES),
                       ::GetDeviceCaps(dc, LOGPIXELSX), ::GetDeviceCaps(dc, LOGPIXELSY)};
  });
}

enum class FrameSession { Match, Other, Unknown };

FrameSession FrameWindowSession(HWND hwnd) {
  DWORD pid = 0;
  if (!GetWindowThreadProcessId(hwnd, &pid) || !pid) return FrameSession::Other;
  HANDLE opened = OpenProcess(PROCESS_QUERY_INFORMATION, FALSE, pid);
  if (!opened) return FrameSession::Unknown;
  Handle process(opened);
  HANDLE token = NULL;
  if (!OpenProcessToken(opened, TOKEN_QUERY, &token)) return FrameSession::Unknown;
  Handle windowToken(token);
  DWORD windowSession = 0, ownSession = 0, bytes = 0;
  if (!GetTokenInformation(token, TokenSessionId, &windowSession, sizeof(windowSession), &bytes))
    return FrameSession::Unknown;
  HANDLE own = NULL;
  if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &own)) return FrameSession::Unknown;
  Handle ownToken(own);
  if (!GetTokenInformation(own, TokenSessionId, &ownSession, sizeof(ownSession), &bytes))
    return FrameSession::Unknown;
  return windowSession == ownSession ? FrameSession::Match : FrameSession::Other;
}

bool IeFrameClass(HWND hwnd) {
  wchar_t name[32] = {};
  return hwnd && IsWindow(hwnd) && GetClassNameW(hwnd, name, 32) && !lstrcmpiW(name, L"IEFrame");
}

HWND AcceptedIeFrame(HWND hwnd) {
  if (!hwnd || !IsWindow(hwnd)) return NULL;
  const HWND root = GetAncestor(hwnd, GA_ROOT);
  const HWND candidates[2] = { root, hwnd };
  for (HWND candidate : candidates) {
    if (!IeFrameClass(candidate)) continue;
    const FrameSession session = FrameWindowSession(candidate);
    if (session == FrameSession::Match)
      return candidate;
  }
  return NULL;
}

bool ParseHwndText(const wchar_t* text, ULONGLONG* value) {
  if (!text || !text[0] || !value) return false;
  ULONGLONG parsed = 0;
  for (const wchar_t* cursor = text; *cursor; ++cursor) {
    if (*cursor < L'0' || *cursor > L'9') return false;
    const ULONGLONG digit = static_cast<ULONGLONG>(*cursor - L'0');
    if (parsed > (static_cast<ULONGLONG>(-1) - digit) / 10) return false;
    parsed = parsed * 10 + digit;
  }
  *value = parsed;
  return true;
}


#if !defined(BUILD_LEGACY_X64) && !defined(BUILD_LEGACY_IE6)
#pragma pack(push, 1)
// TASKDIALOGCONFIG is hidden by the XP SDK target macros.
struct DownloadDialogButton { int id; PCWSTR label; };
struct DownloadDialogConfig {
    UINT size;
    HWND owner;
    HINSTANCE instance;
    int flags, commonButtons;
    PCWSTR title, icon, instruction, content;
    UINT buttonCount;
    const DownloadDialogButton* buttons;
    int defaultButton;
    UINT radioCount;
    const DownloadDialogButton* radios;
    int defaultRadio;
    PCWSTR verification, expanded, expandedLabel, collapsedLabel, footerIcon, footer;
    HRESULT (CALLBACK* callback)(HWND, UINT, WPARAM, LPARAM, LONG_PTR);
    LONG_PTR callbackData;
    UINT width;
};
#pragma pack(pop)

// Keep the bridge's import table identical on every release line.
struct DownloadApis {
    HMODULE kernel = GetModuleHandleW(L"kernel32.dll");
    HMODULE user = GetModuleHandleW(L"user32.dll");
    HMODULE shell = GetModuleHandleW(L"shell32.dll");
    decltype(&GetTempFileNameW) tempName = reinterpret_cast<decltype(tempName)>(
        GetProcAddress(kernel, "GetTempFileNameW"));
    decltype(&MoveFileExW) move = reinterpret_cast<decltype(move)>(
        GetProcAddress(kernel, "MoveFileExW"));
    decltype(&DeleteFileW) removeFile = reinterpret_cast<decltype(removeFile)>(
        GetProcAddress(kernel, "DeleteFileW"));
    decltype(&RemoveDirectoryW) removeDirectory = reinterpret_cast<decltype(removeDirectory)>(
        GetProcAddress(kernel, "RemoveDirectoryW"));
    decltype(&QueueUserWorkItem) queue = reinterpret_cast<decltype(queue)>(
        GetProcAddress(kernel, "QueueUserWorkItem"));
    decltype(&MessageBoxW) messageBox = reinterpret_cast<decltype(messageBox)>(
        GetProcAddress(user, "MessageBoxW"));
    decltype(&PostThreadMessageW) post = reinterpret_cast<decltype(post)>(
        GetProcAddress(user, "PostThreadMessageW"));
    decltype(&ShellExecuteW) execute = reinterpret_cast<decltype(execute)>(
        GetProcAddress(shell, "ShellExecuteW"));
    bool available() const {
        return tempName && move && removeFile && removeDirectory && queue && messageBox && post && execute;
    }
};

enum DownloadChoice { DownloadOpen = 101, DownloadSave, DownloadSaveAs };
struct DownloadJob {
    DownloadApis api;
    std::wstring url, name, directory, destination;
    ULONGLONG size = 0;
    HWND owner = NULL;
    int choice = IDCANCEL;
    DWORD desktopThread = 0;
};

bool ReadDownloadRequest(const std::wstring& url, std::wstring& name) {
    constexpr wchar_t prefix[] = L"http://127.0.0.1:";
    constexpr wchar_t route[] = L"/download/";
    constexpr size_t start = _countof(prefix) - 1;
    const auto slash = url.find(L'/', start);
    if (url.compare(0, start, prefix) || slash == std::wstring::npos ||
        slash <= start || slash - start > 5 || url.size() > 1024 ||
        url.compare(slash, _countof(route) - 1, route))
        return false;
    const auto port = url.substr(start, slash - start);
    if (port.find_first_not_of(L"0123456789") != std::wstring::npos ||
        wcstoul(port.c_str(), NULL, 10) > 65535 || !wcstoul(port.c_str(), NULL, 10))
        return false;
    const auto token = slash + _countof(route) - 1;
    const auto filename = token + 33;
    if (filename >= url.size() || url[token + 32] != L'/' ||
        url.substr(token, 32).find_first_not_of(L"0123456789abcdefABCDEF") != std::wstring::npos)
        return false;
    const auto hex = [](wchar_t ch) -> int {
        if (ch >= L'0' && ch <= L'9') return ch - L'0';
        if (ch >= L'A' && ch <= L'F') return ch - L'A' + 10;
        if (ch >= L'a' && ch <= L'f') return ch - L'a' + 10;
        return -1;
    };
    std::string utf8;
    for (size_t i = filename; i < url.size(); ++i) {
        const wchar_t c = url[i];
        if (c == L'%' && i + 2 < url.size() && hex(url[i + 1]) >= 0 && hex(url[i + 2]) >= 0) {
            utf8.push_back(static_cast<char>(hex(url[i + 1]) * 16 + hex(url[i + 2])));
            i += 2;
        } else if ((c >= L'a' && c <= L'z') || (c >= L'A' && c <= L'Z') ||
                   (c >= L'0' && c <= L'9') || c == L'.' || c == L'-' || c == L'_') {
            utf8.push_back(static_cast<char>(c));
        } else {
            return false;
        }
    }
    wchar_t file[201] = {};
    if (utf8.find('\0') != utf8.npos ||
        !MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, utf8.c_str(), -1, file, _countof(file)))
        return false;
    name = file;
    if (name.empty() || name.front() == L' ' || name.back() == L' ' ||
        name.back() == L'.' || name.find_first_of(L"\\/:*?\"<>|") != name.npos)
        return false;
    for (wchar_t ch : name)
        if (ch < 32 || (ch >= 0x202a && ch <= 0x202e) || (ch >= 0x2066 && ch <= 0x2069))
            return false;
    const auto stem = name.substr(0, name.find(L'.'));
    const auto device = stem.substr(0, stem.find_last_not_of(L' ') + 1);
    for (const auto reserved : {L"CON", L"PRN", L"AUX", L"NUL", L"CONIN$", L"CONOUT$"})
        if (!_wcsicmp(device.c_str(), reserved)) return false;
    if (device.size() == 4 && (!_wcsnicmp(device.c_str(), L"COM", 3) ||
        !_wcsnicmp(device.c_str(), L"LPT", 3))) return false;
    return true;
}

std::wstring UserDownloads() {
    const GUID downloads = {0x374de290,0x123f,0x4565,{0x91,0x64,0x39,0xc4,0x92,0x5e,0x46,0x7b}};
    typedef HRESULT (WINAPI* KnownFolder)(REFGUID, DWORD, HANDLE, PWSTR*);
    const auto query = reinterpret_cast<KnownFolder>(
        GetProcAddress(GetModuleHandleW(L"shell32.dll"), "SHGetKnownFolderPath"));
    PWSTR path = NULL;
    std::wstring result;
    if (query && SUCCEEDED(query(downloads, 0x8000 /* KF_FLAG_CREATE */, NULL, &path)) && path)
        result = path;
    CoTaskMemFree(path);
    return result;
}

int ChooseDownload(const DownloadJob& job, const std::wstring& source) {
    const auto instruction = L"What do you want to do with " + job.name + L"?";
    auto details = L"From: " + (source.empty() ? std::wstring(L"Unknown") : source);
    if (job.size) details += L"\nSize: " + std::to_wstring(job.size) + L" bytes";
    const DownloadDialogButton buttons[] = {
        {DownloadOpen, L"Open\nThe file won't be saved automatically."},
        {DownloadSave, L"Save\nSave to your Downloads folder."},
        {DownloadSaveAs, L"Save as\nChoose where to save the file."}
    };
    DownloadDialogConfig cfg = {sizeof(cfg)};
    cfg.owner = job.owner;
    cfg.flags = 0x0018;  // TDF_ALLOW_DIALOG_CANCELLATION | TDF_USE_COMMAND_LINKS
    cfg.commonButtons = 0x0008;  // TDCBF_CANCEL_BUTTON
    cfg.title = L"Jade Download";
    cfg.instruction = instruction.c_str();
    cfg.content = details.c_str();
    cfg.buttonCount = _countof(buttons);
    cfg.buttons = buttons;
    cfg.defaultButton = IDCANCEL;
    HMODULE controls = LoadLibraryW(L"comctl32.dll");
    typedef HRESULT (WINAPI* TaskDialog)(const DownloadDialogConfig*, int*, int*, BOOL*);
    const auto show = controls ? reinterpret_cast<TaskDialog>(
        GetProcAddress(controls, "TaskDialogIndirect")) : NULL;
    int choice = IDCANCEL;
    const bool shown = show && SUCCEEDED(show(&cfg, &choice, NULL, NULL));
    if (controls) FreeLibrary(controls);
    if (shown) return choice;
    const auto fallback = instruction + L"\n\n" + details +
        L"\n\nYes: Save to Downloads\nNo: Save as\nCancel: Cancel download";
    choice = job.api.messageBox(job.owner, fallback.c_str(), cfg.title,
                         MB_YESNOCANCEL | MB_DEFBUTTON3 | MB_ICONQUESTION);
    return choice == IDYES ? DownloadSave : choice == IDNO ? DownloadSaveAs : IDCANCEL;
}

bool ChooseSavePath(DownloadJob& job) {
    wchar_t path[MAX_PATH] = {};
    std::copy(job.name.begin(), job.name.end(), path);
    OPENFILENAMEW dialog = {sizeof(dialog)};
    dialog.hwndOwner = job.owner;
    dialog.lpstrFilter = L"All files (*.*)\0*.*\0";
    dialog.lpstrFile = path;
    dialog.nMaxFile = _countof(path);
    dialog.lpstrInitialDir = job.directory.empty() ? NULL : job.directory.c_str();
    dialog.Flags = OFN_OVERWRITEPROMPT | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR | OFN_NODEREFERENCELINKS;
    HMODULE dialogs = LoadLibraryW(L"comdlg32.dll");
    typedef BOOL (WINAPI* SaveDialog)(LPOPENFILENAMEW);
    const auto save = dialogs ? reinterpret_cast<SaveDialog>(GetProcAddress(dialogs, "GetSaveFileNameW")) : NULL;
    const bool picked = save && save(&dialog);
    if (dialogs) FreeLibrary(dialogs);
    if (picked) job.destination = path;
    return picked;
}

bool TransferDownload(const DownloadJob& job, HANDLE output) {
    HMODULE module = LoadLibraryW(L"wininet.dll");
    if (!module) return false;
    const auto open = reinterpret_cast<decltype(&InternetOpenW)>(GetProcAddress(module, "InternetOpenW"));
    const auto get = reinterpret_cast<decltype(&InternetOpenUrlW)>(GetProcAddress(module, "InternetOpenUrlW"));
    const auto close = reinterpret_cast<decltype(&InternetCloseHandle)>(GetProcAddress(module, "InternetCloseHandle"));
    const auto query = reinterpret_cast<decltype(&HttpQueryInfoW)>(GetProcAddress(module, "HttpQueryInfoW"));
    const auto read = reinterpret_cast<decltype(&InternetReadFile)>(GetProcAddress(module, "InternetReadFile"));
    HINTERNET session = open && get && close && query && read ?
        open(L"Jade", INTERNET_OPEN_TYPE_DIRECT, NULL, NULL, 0) : NULL;
    HINTERNET response = session ? get(session, job.url.c_str(), NULL, 0,
        INTERNET_FLAG_NO_AUTO_REDIRECT | INTERNET_FLAG_NO_AUTH | INTERNET_FLAG_NO_COOKIES |
        INTERNET_FLAG_NO_UI | INTERNET_FLAG_NO_CACHE_WRITE | INTERNET_FLAG_RELOAD, 0) : NULL;
    DWORD status = 0, bytes = sizeof(status);
    wchar_t length[32] = {};
    DWORD lengthBytes = sizeof(length);
    bool ok = response && query(response, HTTP_QUERY_STATUS_CODE | HTTP_QUERY_FLAG_NUMBER, &status, &bytes, NULL) &&
        status == 200 && query(response, HTTP_QUERY_CONTENT_LENGTH, length, &lengthBytes, NULL);
    wchar_t* end = NULL;
    const ULONGLONG expected = ok ? _wcstoui64(length, &end, 10) : 0;
    ok = ok && end != length && !*end && expected <= (4ULL << 30) &&
        (!job.size || expected == job.size);
    ULONGLONG total = 0;
    char buffer[32768];
    while (ok) {
        bytes = 0;
        if (!read(response, buffer, sizeof(buffer), &bytes)) { ok = false; break; }
        if (!bytes) break;
        DWORD written = 0;
        total += bytes;
        ok = total <= expected && WriteFile(output, buffer, bytes, &written, NULL) && written == bytes;
    }
    if (response) close(response);
    if (session) close(session);
    FreeLibrary(module);
    return ok && total == expected;
}

bool ApplyDownloadPolicy(const std::wstring& path) {
    IAttachmentExecute* policy = NULL;
    HRESULT hr = CoCreateInstance(CLSID_AttachmentServices, NULL, CLSCTX_INPROC_SERVER,
        IID_IAttachmentExecute, reinterpret_cast<void**>(&policy));
    if (FAILED(hr)) return false;
    hr = policy->SetLocalPath(path.c_str());
    // Treat all relayed downloads as Internet-origin attachments.
    if (SUCCEEDED(hr)) hr = policy->SetSource(L"https://download.invalid/");
    if (SUCCEEDED(hr)) hr = policy->Save();
    policy->Release();
    return SUCCEEDED(hr);
}

void CompleteDownload(DownloadJob& job) {
    wchar_t temporary[MAX_PATH] = {};
    if (job.choice == DownloadSaveAs)
        job.directory = job.destination.substr(0, job.destination.find_last_of(L'\\') + 1);
    if (!job.api.tempName(job.directory.c_str(), L"Jad", 0, temporary)) return;
    if (job.choice == DownloadOpen) {
        // Use a private subdirectory to preserve the extension without a collision.
        if (!job.api.removeFile(temporary) || !CreateDirectoryW(temporary, NULL)) return;
        job.directory = temporary;
        job.destination = job.directory + L"\\" + job.name;
    } else if (job.choice == DownloadSave) {
        job.destination = job.directory + L"\\" + job.name;
    }
    const std::wstring staging = job.choice == DownloadOpen ? job.directory + (job.name == L"Jade.part" ? L"\\Jade.tmp" : L"\\Jade.part") : temporary;
    HANDLE output = CreateFileW(staging.c_str(), GENERIC_WRITE, 0, NULL,
        job.choice == DownloadOpen ? CREATE_NEW : TRUNCATE_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    const bool copied = output != INVALID_HANDLE_VALUE && TransferDownload(job, output);
    if (output != INVALID_HANDLE_VALUE) CloseHandle(output);
    bool saved = copied && job.api.move(staging.c_str(), job.destination.c_str(),
                                        job.choice == DownloadSaveAs ? MOVEFILE_REPLACE_EXISTING : 0);
    if (copied && !saved && job.choice == DownloadSave) {
        const auto dot = job.name.find_last_of(L'.');
        const auto stem = job.name.substr(0, dot);
        const auto suffix = dot == job.name.npos ? std::wstring() : job.name.substr(dot);
        for (int copy = 2; copy <= 99 && !saved; ++copy) {
            const DWORD error = GetLastError();
            if (error != ERROR_ALREADY_EXISTS && error != ERROR_FILE_EXISTS) break;
            job.destination = job.directory + L"\\" + stem + L" (" + std::to_wstring(copy) + L")" + suffix;
            saved = job.api.move(staging.c_str(), job.destination.c_str(), 0);
        }
    }
    if (!saved) {
        job.api.removeFile(staging.c_str());
        if (job.choice == DownloadOpen) job.api.removeDirectory(job.directory.c_str());
        job.api.messageBox(NULL, L"The file could not be saved. Check the destination and try again.",
                    L"Jade Download", MB_OK | MB_ICONERROR);
        return;
    }
    const bool allowed = ApplyDownloadPolicy(job.destination);
    if (job.choice == DownloadOpen) {
        if (allowed)
            job.api.execute(NULL, L"open", job.destination.c_str(), NULL, job.directory.c_str(), SW_SHOWNORMAL);
        else {
            job.api.removeFile(job.destination.c_str());
            job.api.removeDirectory(job.directory.c_str());
        }
    }
}

DWORD WINAPI RunDownload(void* context) {
    std::unique_ptr<DownloadJob> job(static_cast<DownloadJob*>(context));
    const HRESULT initialized = CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
    if (SUCCEEDED(initialized)) {
        try { CompleteDownload(*job); } catch (...) {}
        CoUninitialize();
    }
    if (!CoReleaseServerProcess()) job->api.post(job->desktopThread, WM_QUIT, 0, 0);
    return 0;
}

HRESULT PromptDownload(DISPPARAMS& args) {
    const auto& os = JadeOS();
    if (os.major != 6 || (os.minor != 2 && os.minor != 3)) return E_NOTIMPL;
    VARIANT* v = args.rgvarg;
    if (args.cArgs != 4 || v[0].vt != VT_BSTR || v[1].vt != VT_BSTR ||
        v[2].vt != VT_BSTR || v[3].vt != VT_BSTR || !v[0].bstrVal ||
        !v[1].bstrVal || !v[2].bstrVal || !v[3].bstrVal) return E_INVALIDARG;
    auto job = std::make_unique<DownloadJob>();
    if (!job->api.available()) return E_NOTIMPL;
    ULONGLONG hwnd = 0;
    if (ParseHwndText(v[0].bstrVal, &hwnd))
        job->owner = AcceptedIeFrame(reinterpret_cast<HWND>(static_cast<UINT_PTR>(hwnd)));
    job->url.assign(v[3].bstrVal, SysStringLen(v[3].bstrVal));
    if (!ReadDownloadRequest(job->url, job->name)) return E_INVALIDARG;
    const std::wstring source(v[1].bstrVal, SysStringLen(v[1].bstrVal));
    if (source.size() > 255 || source.find_first_not_of(
        L"ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789.:-[]_") != source.npos) return E_INVALIDARG;
    ULONGLONG size = 0;
    if (ParseHwndText(v[2].bstrVal, &size) && size <= (4ULL << 30)) job->size = size;
    job->choice = ChooseDownload(*job, source);
    if (job->choice == DownloadOpen) {
        wchar_t temp[MAX_PATH] = {};
        const DWORD length = GetTempPathW(_countof(temp), temp);
        if (!length || length >= _countof(temp)) return E_FAIL;
        job->directory = temp;
    } else if (job->choice == DownloadSave || job->choice == DownloadSaveAs) {
        job->directory = UserDownloads();
        if (job->choice == DownloadSaveAs || job->directory.empty()) {
            job->choice = DownloadSaveAs;
            if (!ChooseSavePath(*job)) return S_FALSE;
        }
    } else {
        return S_FALSE;
    }
    job->desktopThread = GetCurrentThreadId();
    CoAddRefServerProcess();
    const auto queue = job->api.queue;
    DownloadJob* work = job.release();
    if (!queue(RunDownload, work, WT_EXECUTELONGFUNCTION)) {
        job.reset(work);
        const DWORD error = GetLastError();
        CoReleaseServerProcess();
        return HRESULT_FROM_WIN32(error);
    }
    return S_OK;
}
#endif

HRESULT ShowHistoryPane(const VARIANT& arg) {
  ULONGLONG raw = 0;
  if (arg.vt == VT_BSTR && arg.bstrVal && arg.bstrVal[0]) {
    if (!ParseHwndText(arg.bstrVal, &raw)) return E_INVALIDARG;
  } else if (arg.vt == VT_UI8) raw = arg.ullVal;
  else if (arg.vt == VT_I8 && arg.llVal >= 0) raw = static_cast<ULONGLONG>(arg.llVal);
  else if (arg.vt == VT_UI4) raw = arg.ulVal;
  else if (arg.vt == VT_I4 && arg.lVal >= 0) raw = static_cast<ULONG>(arg.lVal);
  else if (arg.vt != VT_EMPTY && arg.vt != VT_NULL &&
           !(arg.vt == VT_BSTR && (!arg.bstrVal || !arg.bstrVal[0])))
    return E_INVALIDARG;
  HWND requested = NULL;
  if (raw && raw <= static_cast<ULONGLONG>(static_cast<uintptr_t>(-1)))
    requested = reinterpret_cast<HWND>(static_cast<uintptr_t>(raw));
  const HWND frame = AcceptedIeFrame(requested);
  if (!frame) return HRESULT_FROM_WIN32(ERROR_INVALID_WINDOW_HANDLE);

  // The frame and the protected tab can have different process IDs. Shell
  // automation delegates ShowBrowserBar to the owning top-level frame.
  const auto freeString = reinterpret_cast<decltype(&SysFreeString)>(
      GetProcAddress(GetModuleHandleW(L"oleaut32.dll"), "SysFreeString"));
  if (!freeString) return E_NOTIMPL;
  IShellWindows* windows = nullptr;
  HRESULT hr = CoCreateInstance(CLSID_ShellWindows, nullptr, CLSCTX_LOCAL_SERVER,
                                IID_PPV_ARGS(&windows));
  if (FAILED(hr)) return hr;
  long count = 0;
  hr = windows->get_Count(&count);
  HRESULT result = FAILED(hr) ? hr : HRESULT_FROM_WIN32(ERROR_NOT_FOUND);
  for (long i = 0; i < count; ++i) {
    VARIANT index = {};
    index.vt = VT_I4;
    index.lVal = i;
    IDispatch* item = nullptr;
    if (windows->Item(index, &item) != S_OK || !item) continue;
    IWebBrowser2* browser = nullptr;
    hr = item->QueryInterface(IID_PPV_ARGS(&browser));
    item->Release();
    if (FAILED(hr)) continue;
    SHANDLE_PTR handle = 0;
    if (SUCCEEDED(browser->get_HWND(&handle)) && handle &&
        AcceptedIeFrame(reinterpret_cast<HWND>(handle)) == frame) {
      VARIANT band = {}, show = {}, size = {};
      band.vt = VT_BSTR;
      band.bstrVal = SysAllocString(L"{EFA24E62-B078-11D0-89E4-00C04FC9E26E}");
      show.vt = VT_BOOL;
      show.boolVal = VARIANT_TRUE;
      result = band.bstrVal ? browser->ShowBrowserBar(&band, &show, &size) : E_OUTOFMEMORY;
      freeString(band.bstrVal);
    }
    browser->Release();
    if (result == S_OK) break;
  }
  windows->Release();
  return result;
}

#if !defined(BUILD_LEGACY_X64) && !defined(BUILD_LEGACY_IE6)
// A per-tab COM lease keeps the medium-integrity icon alive until the tab
// replaces it or disconnects. Derive the target from the verified tab tree.
class FrameTabIcon {
    HWND parent_ = NULL;
    HICON icon_ = NULL;
    HICON original_ = NULL;
    const HMODULE user_ = GetModuleHandleW(L"user32.dll");
    const decltype(&SendMessageTimeoutW) send_ =
        reinterpret_cast<decltype(&SendMessageTimeoutW)>(GetProcAddress(user_, "SendMessageTimeoutW"));
    const decltype(&DestroyIcon) destroy_ =
        reinterpret_cast<decltype(&DestroyIcon)>(GetProcAddress(user_, "DestroyIcon"));

    HRESULT Message(UINT msg, WPARAM kind, HICON value, DWORD_PTR& result) const {
        SetLastError(ERROR_SUCCESS);
        if (send_(parent_, msg, kind, reinterpret_cast<LPARAM>(value),
                  SMTO_ABORTIFHUNG | SMTO_BLOCK, 300, &result)) return S_OK;
        const DWORD error = GetLastError();
        return HRESULT_FROM_WIN32(error ? error : ERROR_TIMEOUT);
    }

public:
    ~FrameTabIcon() {
        if (!icon_) return;
        DWORD_PTR current = 0, ignored = 0;
        if (Message(WM_GETICON, ICON_SMALL, NULL, current) == S_OK &&
            current == reinterpret_cast<DWORD_PTR>(icon_))
            Message(WM_SETICON, ICON_SMALL, original_, ignored);
        destroy_(icon_);
    }

    HRESULT Set(DISPPARAMS& args, VARIANT* reply) {
        const auto create = reinterpret_cast<decltype(&CreateIcon)>(GetProcAddress(user_, "CreateIcon"));
        if (!create || !destroy_ || !send_) return E_NOTIMPL;
        VARIANT* values = args.rgvarg;
        if (icon_ || !reply || args.cArgs != 2 || values[0].vt != VT_UI4 ||
            values[1].vt != VT_BSTR || SysStringLen(values[1].bstrVal) != 2048)
            return E_INVALIDARG;
        HWND tab = reinterpret_cast<HWND>(static_cast<ULONG_PTR>(values[0].ulVal));
        wchar_t cls[64] = {};
        if (!GetClassNameW(tab, cls, _countof(cls)) || lstrcmpiW(cls, L"TabWindowClass"))
            return E_INVALIDARG;
        HWND parent = GetAncestor(tab, GA_PARENT);
        HWND root = AcceptedIeFrame(tab);
        DWORD rootPid = 0, parentPid = 0;
        if (!root || !parent || parent == root ||
            !GetWindowThreadProcessId(root, &rootPid) ||
            !GetWindowThreadProcessId(parent, &parentPid) || rootPid != parentPid ||
            !GetClassNameW(parent, cls, _countof(cls)) ||
            (lstrcmpiW(cls, L"Frame Tab") && lstrcmpiW(cls, L"TabWindowClass")))
            return E_ACCESSDENIED;

        BYTE pixels[1024], mask[32] = {};
        const auto digit = [](wchar_t c) {
            if (c >= L'0' && c <= L'9') return c - L'0';
            if (c >= L'a' && c <= L'f') return c - L'a' + 10;
            return -1;
        };
        for (size_t i = 0; i < sizeof(pixels); ++i) {
            int high = digit(values[1].bstrVal[2*i]);
            int low = digit(values[1].bstrVal[2*i+1]);
            if (high < 0 || low < 0) return E_INVALIDARG;
            pixels[i] = static_cast<BYTE>(16 * high + low);
            if (i % 4 == 3 && !pixels[i])
                mask[i/32] |= static_cast<BYTE>(0x80 >> ((i/4)%8));
        }
        icon_ = create(NULL, 16, 16, 1, 32, mask, pixels);
        if (!icon_) return E_FAIL;
        parent_ = parent;
        DWORD_PTR previous = 0, first = 0, second = 0;
        const HRESULT set = Message(WM_SETICON, ICON_SMALL, icon_, previous);
        original_ = reinterpret_cast<HICON>(previous);
        const HRESULT get = Message(WM_GETICON, ICON_SMALL, NULL, first);
        const HRESULT get2 = Message(WM_GETICON, ICON_SMALL2, NULL, second);
        wchar_t detail[256] = {};
        swprintf_s(detail, L"frame=%p parent=%p icon=%p set=%08X prev=%p small=%08X/%p small2=%08X/%p",
                   root, parent, icon_, static_cast<unsigned>(set), original_,
                   static_cast<unsigned>(get), reinterpret_cast<HICON>(first),
                   static_cast<unsigned>(get2), reinterpret_cast<HICON>(second));
        reply->vt = VT_BSTR;
        reply->bstrVal = SysAllocString(detail);
        if (FAILED(set)) return set;
        return (get == S_OK && first == reinterpret_cast<DWORD_PTR>(icon_)) ||
               (get2 == S_OK && second == reinterpret_cast<DWORD_PTR>(icon_)) ? S_OK : S_FALSE;
    }
};
#endif

#if !defined(BUILD_LEGACY_X64) && !defined(BUILD_LEGACY_IE6)
HRESULT StoreDesktopFavicon(DISPPARAMS& args, VARIANT* reply) {
    const VARIANT* v = args.rgvarg;
    if (!reply || args.cArgs != 2 || v[0].vt != (VT_ARRAY | VT_UI1) ||
        v[1].vt != VT_BSTR || !v[1].bstrVal) return E_INVALIDARG;
    SAFEARRAY* ico = v[0].parray;
    if (!ico || SafeArrayGetDim(ico) != 1 || SafeArrayGetElemsize(ico) != 1 ||
        ico->rgsabound[0].lLbound) return E_INVALIDARG;

    const UINT length = SysStringLen(v[1].bstrVal);
    const auto* bytes = static_cast<const BYTE*>(ico->pvData);
    const ULONG size = ico->rgsabound[0].cElements;
    const std::wstring url(v[1].bstrVal, length <= kMaxFaviconUrl ? length : 0);
    SAFEARRAY* results = SafeArrayCreateVector(VT_UI4, 0, 3);
    if (!results) return E_OUTOFMEMORY;
    const auto status = StoreFavicon(url, bytes, size);
    auto* codes = static_cast<ULONG*>(results->pvData);
    codes[0] = status.create;
    codes[1] = status.write;
    codes[2] = status.commit;
    reply->vt = VT_ARRAY | VT_UI4;
    reply->parray = results;
    return S_OK;
}
#endif

// A balloon with a title and a text. The icon in the notification area
// disappears together with this object.
class TextBalloon {
    static constexpr UINT kEvent = WM_APP + 1;
    HWND window_ = NULL;
    HICON icon_ = NULL;
    Handle clicked_, ended_;

    static BOOL Notify(DWORD action, NOTIFYICONDATAW& data) {
        using Call = BOOL (WINAPI*)(DWORD, PNOTIFYICONDATAW);
        const HMODULE shell = LoadLibraryW(L"shell32.dll");
        const auto call = shell ? reinterpret_cast<Call>(GetProcAddress(shell, "Shell_NotifyIconW")) : NULL;
        return call && call(action, &data);
    }
    static LRESULT CALLBACK Proc(HWND window, UINT message, WPARAM w, LPARAM l) {
        auto* self = reinterpret_cast<TextBalloon*>(GetWindowLongPtrW(window, GWLP_USERDATA));
        if (message != kEvent || !self) return DefWindowProcW(window, message, w, l);
        const UINT kind = LOWORD(l);
        if (kind == NIN_BALLOONUSERCLICK && self->clicked_.valid()) SetEvent(self->clicked_.get());
        else if ((kind == NIN_BALLOONTIMEOUT || kind == NIN_BALLOONHIDE) && self->ended_.valid())
            SetEvent(self->ended_.get());
        else return 0;
        self->Remove();
        return 0;
    }
    NOTIFYICONDATAW Icon() const {
        NOTIFYICONDATAW data = {};
        data.cbSize = NOTIFYICONDATAW_V2_SIZE;
        data.hWnd = window_;
        data.uID = 1;
        data.uCallbackMessage = kEvent;
        data.hIcon = icon_ ? icon_ : LoadIconW(NULL, IDI_INFORMATION);
        return data;
    }
public:
    ~TextBalloon() { Remove(); }
    void Remove() {
        if (window_) {
            NOTIFYICONDATAW data = Icon();
            Notify(NIM_DELETE, data);
            SetWindowLongPtrW(window_, GWLP_USERDATA, 0);
            DestroyWindow(window_);
            window_ = NULL;
        }
        if (icon_) DestroyIcon(icon_);
        icon_ = NULL;
        clicked_.reset();
        ended_.reset();
    }
    HRESULT Show(BSTR title, BSTR text, BSTR site, BSTR ticket) {
        if (!title || !text || !site || !ticket || !*title || !*text || !IsTicketId(ticket))
            return E_INVALIDARG;
        Remove();
        const HINSTANCE module = GetModuleHandleW(NULL);
        WNDCLASSW type = {};
        type.lpfnWndProc = Proc;
        type.hInstance = module;
        type.lpszClassName = L"Jade.TextBalloon";
        RegisterClassW(&type);
        window_ = CreateWindowExW(0, type.lpszClassName, NULL, 0, 0, 0, 0, 0, HWND_MESSAGE, NULL, module, NULL);
        if (!window_) return HRESULT_FROM_WIN32(GetLastError());
        SetWindowLongPtrW(window_, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(this));
        // The DLL beside this program holds the Jade icon.
        const HMODULE jade = LoadLibraryExW((ExecutableDirectory(NULL) + L"\\ModernIEFrame.dll").c_str(),
            NULL, LOAD_LIBRARY_AS_DATAFILE);
        if (jade) {
            icon_ = static_cast<HICON>(LoadImageW(jade, MAKEINTRESOURCEW(128), IMAGE_ICON,
                GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON), 0));
            FreeLibrary(jade);
        }
        const std::wstring name = std::wstring(L"JadeNotify_") + ticket;
        clicked_.reset(OpenEventW(EVENT_MODIFY_STATE, FALSE, (name + L"_click").c_str()));
        ended_.reset(OpenEventW(EVENT_MODIFY_STATE, FALSE, (name + L"_end").c_str()));
        NOTIFYICONDATAW data = Icon();
        wcsncpy_s(data.szTip, site, _TRUNCATE);
        data.uFlags = NIF_ICON | NIF_MESSAGE | NIF_TIP;
        BOOL shown = Notify(NIM_ADD, data);
        if (shown) {
            data.uFlags = NIF_INFO;
            data.dwInfoFlags = NIIF_NONE;
            wcsncpy_s(data.szInfoTitle, title, _TRUNCATE);
            wcsncpy_s(data.szInfo, text, _TRUNCATE);
            shown = Notify(NIM_MODIFY, data);
        }
        const DWORD error = GetLastError();
        if (shown) return S_OK;
        Remove();
        return error ? HRESULT_FROM_WIN32(error) : E_FAIL;
    }
};

class DesktopJob final : public IDispatch {
#if !defined(BUILD_LEGACY_X64) && !defined(BUILD_LEGACY_IE6)
    FrameTabIcon frameIcon_;
#endif
    LONG refs_ = 1;
    PrinterDc dc_;
    PrinterCaps caps_ = {};
    bool busy_ = false, started_ = false, used_ = false;
    unsigned pdfBytes_ = 0;
    std::string tail_;
    LONG pages_ = 0;
    HRESULT Select(ULONG owner, VARIANT* reply) {
        if (used_ || !reply) return E_UNEXPECTED;
        used_ = true;
        HWND frame = reinterpret_cast<HWND>(static_cast<ULONG_PTR>(owner));
        wchar_t name[80] = {};
        if (!GetClassNameW(frame,name,_countof(name)) ||
            (wcscmp(name,L"IEFrame") && wcsncmp(name,L"Chrome_WidgetWin_",17))) return E_INVALIDARG;
        wchar_t documents[MAX_PATH] = {};
        // PRINTDLG(EX) has no lpstrInitialDir. Some virtual printers use
        // their own last directory, others inherit the caller's directory.
        if (SUCCEEDED(SHGetFolderPathW(NULL,CSIDL_PERSONAL,NULL,SHGFP_TYPE_CURRENT,documents)))
            SetCurrentDirectoryW(documents);
        dc_ = SelectPrinter(frame);
        if (!dc_) return HRESULT_FROM_WIN32(ERROR_CANCELLED);
        caps_ = ReadPrinterCaps(dc_.get());
        if (!caps_.Valid()) return E_FAIL;
        wchar_t text[96];
        swprintf_s(text,L"%d|%d|%d|%d",caps_.width,caps_.height,caps_.x,caps_.y);
        reply->vt = VT_BSTR;
        reply->bstrVal = SysAllocString(text);
        return reply->bstrVal ? S_OK : E_OUTOFMEMORY;
    }

    HRESULT ReceivePdf(const BYTE* data, ULONG count, LONG pages) {
        if (started_ || pages < 0 || pages > 65535 || !count || count > 256*1024 ||
            pdfBytes_ + count > 128*1024*1024 ||
            (!pdfBytes_ && (count < 5 || memcmp(data,"%PDF-",5)))) return E_INVALIDARG;
        // Only retain the framing bytes. The untrusted PDF parser and the
        // single-page renderer remain on Vega's print sequence.
        pdfBytes_ += count;
        const ULONG keep = (std::min)(count,64UL);
        tail_.append(reinterpret_cast<const char*>(data+count-keep), keep);
        if (tail_.size() > 64) tail_.erase(0,tail_.size()-64);
        if (!pages) return S_OK;
        if (tail_.find("%%EOF") == std::string::npos) return E_INVALIDARG;
        DOCINFOW doc = {};
        doc.cbSize = sizeof(doc);
        doc.lpszDocName = L"Jade";
        PrintTrace("StartDocW");
        if (PrinterCall([&]{return StartDocW(dc_.get(),&doc);}) <= 0) return E_FAIL;
        started_ = true;
        pages_ = pages;
        return S_OK;
    }

    HRESULT Page(const BYTE* data, ULONG count, LONG width, LONG height) {
        if (!started_ || pages_ <= 0 || width < 1 || height < 1 || width > 60000 ||
            height > 60000 || count > 32*1024*1024 || 4LL*width*height != count)
            return E_INVALIDARG;
        BITMAPINFO info = {};
        info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        info.bmiHeader.biWidth = width;
        info.bmiHeader.biHeight = -height;
        info.bmiHeader.biPlanes = 1;
        info.bmiHeader.biBitCount = 32;
        info.bmiHeader.biCompression = BI_RGB;
        PrintTrace("StartPage", pages_);
        if (PrinterCall([&]{return StartPage(dc_.get());}) <= 0 ||
            PrinterCall([&]{return StretchDIBits(dc_.get(),0,0,caps_.width,caps_.height,
                0,0,width,height,data,&info,DIB_RGB_COLORS,SRCCOPY);}) <= 0 ||
            PrinterCall([&]{return EndPage(dc_.get());}) <= 0) return E_FAIL;
        --pages_;
        return S_OK;
    }

    TextBalloon balloon_;

    HRESULT Dispatch(DISPID id, DISPPARAMS& p, VARIANT* reply) {
        VARIANT* v = p.rgvarg;
        if (p.cNamedArgs || (p.cArgs && !v)) return E_INVALIDARG;
        if (id == 1 && p.cArgs == 2 && v[0].vt == VT_BSTR && v[1].vt == VT_BSTR)
            return AddVisit(v[1].bstrVal, v[0].bstrVal);
        if (id == 7 && !p.cArgs) return PrepareJadeProfile(reply);
        // IE7/8 resolve the base without creating it in the Low-IL tab.
        if (id == 7 && p.cArgs == 1 && v[0].vt == VT_BOOL && v[0].boolVal == VARIANT_TRUE)
            return PrepareJadeProfile(reply, true);
#if !defined(BUILD_LEGACY_X64) && !defined(BUILD_LEGACY_IE6)
        if (id == 8) return PromptDownload(p);
        if (id == 9) return frameIcon_.Set(p, reply);
        if (id == kStoreFavicon) return StoreDesktopFavicon(p, reply);
#endif
        if (id == 11 && p.cArgs == 4 && v[0].vt == VT_BSTR && v[1].vt == VT_BSTR &&
            v[2].vt == VT_BSTR && v[3].vt == VT_BSTR)
            return balloon_.Show(v[3].bstrVal, v[2].bstrVal, v[1].bstrVal, v[0].bstrVal);
        if (id == 6)
            return p.cArgs == 1 && v ? ShowHistoryPane(v[0]) : E_INVALIDARG;
        if (id == 2 && p.cArgs == 1 && v[0].vt == VT_UI4)
            return Select(v[0].ulVal,reply);
        if (!dc_) return E_UNEXPECTED;
        if (id == 5 && !p.cArgs && started_ && !pages_) {
            PrintTrace("EndDoc");
            if (PrinterCall([&]{return EndDoc(dc_.get());}) <= 0) return E_FAIL;
            started_ = false;
            dc_.reset();
            return S_OK;
        }
        if ((id != 3 && id != 4) || p.cArgs != 3 || v[0].vt != (VT_ARRAY|VT_UI1) ||
            v[1].vt != VT_I4 || v[2].vt != VT_I4) return E_INVALIDARG;
        SAFEARRAY* a = v[0].parray;
        if (!a || SafeArrayGetDim(a)!=1 || SafeArrayGetElemsize(a)!=1 ||
            !a->pvData || a->rgsabound[0].lLbound) return E_INVALIDARG;
        const BYTE* bytes = static_cast<BYTE*>(a->pvData);
        const ULONG n = a->rgsabound[0].cElements;
        return id == 3 ? ReceivePdf(bytes,n,v[1].lVal) : Page(bytes,n,v[1].lVal,v[2].lVal);
    }
public:
    DesktopJob() { CoAddRefServerProcess(); }
    ~DesktopJob() {
        if (started_) PrinterCall([&]{return AbortDoc(dc_.get());});
        dc_.reset();
        if (!CoReleaseServerProcess()) PostQuitMessage(0);
    }
    STDMETHODIMP QueryInterface(REFIID iid, void** out) override {
        if (!out) return E_POINTER;
        *out = NULL;
        if (iid!=IID_IUnknown && iid!=IID_IDispatch) return E_NOINTERFACE;
        *out = static_cast<IDispatch*>(this); AddRef(); return S_OK;
    }
    STDMETHODIMP_(ULONG) AddRef() override { return InterlockedIncrement(&refs_); }
    STDMETHODIMP_(ULONG) Release() override {
        LONG n = InterlockedDecrement(&refs_); if (!n) delete this; return n;
    }
    STDMETHODIMP GetTypeInfoCount(UINT* n) override { if (!n) return E_POINTER; *n=0; return S_OK; }
    STDMETHODIMP GetTypeInfo(UINT,LCID,ITypeInfo**) override { return E_NOTIMPL; }
    STDMETHODIMP GetIDsOfNames(REFIID,LPOLESTR*,UINT,LCID,DISPID*) override { return DISP_E_UNKNOWNNAME; }
    STDMETHODIMP Invoke(DISPID id,REFIID,LCID,WORD flags,DISPPARAMS* p,VARIANT* reply,
                        EXCEPINFO*,UINT*) override {
        if (busy_ || !p || flags!=DISPATCH_METHOD || !SameDesktopUser()) return E_ACCESSDENIED;
        busy_ = true;
        HRESULT hr = E_OUTOFMEMORY;
        try { hr = Dispatch(id,*p,reply); } catch (...) {}
        if (FAILED(hr) && id != 1 && id != 6 && id != 7 && id != 8 && id != 9 && id != 11 && id != kStoreFavicon)
            PrintTrace("printer operation failed",GetLastError());
        busy_ = false;
        return hr;
    }
};

class DesktopFactory final : public IClassFactory {
public:
    STDMETHODIMP QueryInterface(REFIID iid, void** out) override {
        if (!out) return E_POINTER;
        *out = NULL;
        if (iid!=IID_IUnknown && iid!=IID_IClassFactory) return E_NOINTERFACE;
        *out = static_cast<IClassFactory*>(this); AddRef(); return S_OK;
    }
    STDMETHODIMP_(ULONG) AddRef() override { return 2; }
    STDMETHODIMP_(ULONG) Release() override { return 1; }
    STDMETHODIMP LockServer(BOOL) override { return S_OK; }
    STDMETHODIMP CreateInstance(IUnknown* outer,REFIID iid,void** out) override {
        if (outer) return CLASS_E_NOAGGREGATION;
        auto job = new(std::nothrow) DesktopJob;
        if (!job) return E_OUTOFMEMORY;
        HRESULT hr = job->QueryInterface(iid,out);
        job->Release();
        return hr;
    }
};

int DesktopServer() {
    // An early exit here reaches IE only as CO_E_SERVER_EXEC_FAILURE after
    // COM's timeout. Record the integrity level and the failing step.
    DWORD level = 0;
    const bool accepted = DesktopIdentity(level);
    PrintTrace(accepted ? "desktop server start, integrity" :
        "desktop server identity rejected, integrity", level);
    if (!accepted) return 3;
    HRESULT hr = CoInitializeEx(NULL,COINIT_APARTMENTTHREADED);
    if (FAILED(hr)) {
        PrintTrace("desktop server CoInitializeEx", static_cast<DWORD>(hr));
        return 3;
    }
    DesktopFactory factory;
    DWORD cookie = 0;
    hr = CoInitializeSecurity(const_cast<CLSID*>(&kDesktopBroker),-1,NULL,NULL,
        RPC_C_AUTHN_LEVEL_DEFAULT,RPC_C_IMP_LEVEL_IDENTIFY,NULL,EOAC_APPID,NULL);
    if (FAILED(hr)) PrintTrace("desktop server CoInitializeSecurity", static_cast<DWORD>(hr));
    else {
        hr = CoRegisterClassObject(kDesktopBroker,&factory,CLSCTX_LOCAL_SERVER,REGCLS_MULTIPLEUSE,&cookie);
        PrintTrace("desktop server CoRegisterClassObject", static_cast<DWORD>(hr));
    }
    if (SUCCEEDED(hr)) {
        MSG m;
        while (GetMessageW(&m,NULL,0,0)>0) { TranslateMessage(&m); DispatchMessageW(&m); }
        CoRevokeClassObject(cookie);
    }
    CoUninitialize();
    return FAILED(hr) ? 4 : 0;
}
} // namespace
#endif // JADE_FAVICON_CACHE_ONLY
