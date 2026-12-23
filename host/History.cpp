#include "Frame.h"
#include "JadeRuntime.inl"
Wide JadeContainerData();
DWORD OpenProfileHandle(const Wide& path, Handle& result, DWORD access, DWORD share,
    DWORD disposition, DWORD flags);
#include <DeleteBrowsingHistory.h>
#include <urlhist.h>

namespace {
bool HistoryDisconnected(HRESULT hr)
{
    return hr == RPC_E_SERVER_DIED || hr == RPC_E_DISCONNECTED ||
        hr == CO_E_OBJNOTCONNECTED || hr == HRESULT_FROM_WIN32(RPC_S_SERVER_UNAVAILABLE);
}

// A recycled thread id is not an STA identity. Bind in the calling apartment.
HRESULT InvokeDesktop(DISPID method, DISPPARAMS& params)
{
    static const CLSID desktop = {0x17f89288,0x2976,0x49f2,{0xad,0x27,0x03,0x66,0xe3,0xcd,0x35,0x73}};
    HRESULT hr = E_FAIL;
    for (int attempt = 0; attempt != 2; ++attempt)
    {
        CComPtr<IDispatch> server;
        hr = server.CoCreateInstance(desktop, NULL, CLSCTX_LOCAL_SERVER);
        Trace(L"Jade history broker", hr);
        if (FAILED(hr)) break;
        hr = server->Invoke(method, IID_NULL, LOCALE_INVARIANT,
            DISPATCH_METHOD, &params, NULL, NULL, NULL);
        if (!HistoryDisconnected(hr)) break;
    }
    return hr;
}
}

HRESULT PrepareDesktopProfile()
{
    DISPPARAMS empty = {};
    return InvokeDesktop(7, empty);
}

void RecordJadeVisit(const Wide& url, const Wide& title, bool titleOnly)
{
    if (!IsWebUrl(url) || url.size() > 4096 || title.size() > 1024) return;
    HMODULE frame = GetModuleHandleW(L"ieframe.dll");
    typedef BOOL (WINAPI* InPrivate)();
    const auto privateMode = frame ? reinterpret_cast<InPrivate>(
        GetProcAddress(frame, "IEIsInPrivateBrowsing")) : NULL;
    if (privateMode && privateMode()) return;
    const auto host = url.substr(url.find(L"://") + 3);
    if (host.compare(0,4,L"127.") == 0 || host.compare(0,5,L"[::1]") == 0 ||
        host.find(L'@') < host.find_first_of(L"/?#")) return;
    if (!_wcsnicmp(host.c_str(), L"localhost", 9) &&
        (host.size() == 9 || host.find_first_of(L":/?#", 9) == 9)) return;
    Wide caption = title;
    for (auto& ch : caption) if (ch < 32) ch = L' ';
    const auto first = caption.find_first_not_of(L' ');
    if (first == Wide::npos) caption.clear();
    else caption = caption.substr(first, caption.find_last_not_of(L' ') - first + 1);
    const DWORD flags = titleOnly ? ADDURL_ADDTOCACHE : ADDURL_ADDTOHISTORYANDCACHE;
    const bool broker = IsLowIntegrity() || JadeOS().container;
    HRESULT hr = E_FAIL;
    if (broker)
    {
        CComVariant args[2];
        args[0] = caption.c_str();
        args[1] = url.c_str();
        DISPPARAMS params = { args, NULL, 2, 0 };
        hr = InvokeDesktop(1, params);
    }
    else
    {
        CComPtr<IUrlHistoryStg2> history;
        hr = history.CoCreateInstance(CLSID_CUrlHistory, NULL, CLSCTX_INPROC_SERVER);
        if (SUCCEEDED(hr))
            hr = history->AddUrl(url.c_str(), caption.empty() ? NULL : caption.c_str(), flags);
    }
    Trace(titleOnly ? L"Jade history title" : L"Jade history AddUrl", hr, url);
}

namespace {
HRESULT InvokeHistoryPane(HWND frame)
{
    // BSTR matches AddVisit. A typeless IDispatch does not reliably marshal VT_UI8.
    wchar_t text[32] = {};
    unsigned __int64 value = reinterpret_cast<uintptr_t>(frame);
    wchar_t* digits = text + 31;
    *digits = 0;
    do {
        *--digits = static_cast<wchar_t>(L'0' + static_cast<wchar_t>(value % 10));
        value /= 10;
    } while (value && digits > text);
    CComVariant arg(digits);
    DISPPARAMS params = { &arg, NULL, 1, 0 };
    const HRESULT hr = InvokeDesktop(6, params);
    Trace(L"Jade history pane", hr);
    return hr;
}
}

HRESULT ShowJadeHistory(IWebBrowser2* browser, HWND view)
{
    HWND frame = view ? ::GetAncestor(view, GA_ROOT) : NULL;
    wchar_t cls[32] = {};
    if (!frame || !::GetClassNameW(frame, cls, _countof(cls)) || _wcsicmp(cls, L"IEFrame"))
    {
        SHANDLE_PTR handle = 0;
        if (!browser || FAILED(browser->get_HWND(&handle)) || !handle) return E_FAIL;
        frame = ::GetAncestor(reinterpret_cast<HWND>(handle), GA_ROOT);
    }
    if (!frame) return HRESULT_FROM_WIN32(ERROR_INVALID_WINDOW_HANDLE);
    // Prefer this tab to the first ShellWindows item sharing its IEFrame.
    CComPtr<IWebBrowser2> active(browser);
    CComQIPtr<IServiceProvider> services(browser);
    CComPtr<IWebBrowser2> top;
    if (services && SUCCEEDED(services->QueryService(SID_STopLevelBrowser,
            IID_PPV_ARGS(&top))) && top)
        active = top;
    SHANDLE_PTR hwnd = 0;
    if (active && SUCCEEDED(active->get_HWND(&hwnd)) && hwnd &&
        ::GetAncestor(reinterpret_cast<HWND>(hwnd), GA_ROOT) == frame)
    {
        CComVariant band(L"{EFA24E62-B078-11D0-89E4-00C04FC9E26E}");
        CComVariant show;
        show.vt = VT_BOOL;
        show.boolVal = VARIANT_TRUE;
        CComVariant size;
        const HRESULT hr = active->ShowBrowserBar(&band, &show, &size);
        Trace(L"Jade active tab History", hr);
        if (hr == S_OK) return hr;
    }
    return InvokeHistoryPane(frame);
}
#include <shlobj.h>

namespace
{
    const DWORD kStores = DELETE_BROWSING_HISTORY_HISTORY | DELETE_BROWSING_HISTORY_COOKIES |
        DELETE_BROWSING_HISTORY_TIF | DELETE_BROWSING_HISTORY_FORMDATA | DELETE_BROWSING_HISTORY_PASSWORDS;
    const wchar_t kPending[] = L"Jade.clear-";

    bool Missing(DWORD err)
    {
        return err == ERROR_FILE_NOT_FOUND || err == ERROR_PATH_NOT_FOUND;
    }

    // Keep every directory in the traversal open against rename/deletion.
    // Refuse junctions and symlinks even when called by a higher-IL process.
    DWORD Pin(const Wide& path, Handle& h)
    {
        const DWORD error = OpenProfileHandle(path, h, FILE_LIST_DIRECTORY | FILE_READ_ATTRIBUTES,
            FILE_SHARE_READ, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT);
        if (error) return error;
        BY_HANDLE_FILE_INFORMATION info = {};
        if (!GetFileInformationByHandle(h.get(), &info)) return GetLastError();
        if (!(info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) ||
            (info.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT)) return ERROR_DIRECTORY;
        return ERROR_SUCCESS;
    }

    template<class Visit>
    DWORD Enumerate(const Wide& pattern, Visit visit)
    {
        WIN32_FIND_DATAW entry;
        HANDLE scan = FindFirstFileExW(pattern.c_str(), FindExInfoStandard, &entry,
            FindExSearchNameMatch, NULL, 0);
        if (scan == INVALID_HANDLE_VALUE)
            return Missing(GetLastError()) ? ERROR_SUCCESS : GetLastError();
        DWORD result = ERROR_SUCCESS;
        do
        {
            if (!wcscmp(entry.cFileName, L".") || !wcscmp(entry.cFileName, L"..")) continue;
            const DWORD err = visit(entry);
            if (err && !result) result = err;
        } while (FindNextFileW(scan, &entry));
        if (!result && GetLastError() != ERROR_NO_MORE_FILES) result = GetLastError();
        FindClose(scan);
        return result;
    }

    DWORD RemoveFile(const Wide& path)
    {
        if (DeleteFileW(path.c_str())) return ERROR_SUCCESS;
        const DWORD err = GetLastError();
        return Missing(err) ? ERROR_SUCCESS : err;
    }

    DWORD ClearDirectory(const Wide& path, unsigned depth = 0)
    {
        if (depth > 64) return ERROR_DIRECTORY;
        Handle directory;
        DWORD err = Pin(path, directory);
        if (err) return Missing(err) ? ERROR_SUCCESS : err;
        err = Enumerate(path + L"\\*", [&](const WIN32_FIND_DATAW& item) -> DWORD {
            if (item.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) return ERROR_DIRECTORY;
            const Wide child = path + L"\\" + item.cFileName;
            return (item.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) ?
                ClearDirectory(child, depth + 1) : RemoveFile(child);
        });
        if (err) return err;
        directory.reset();
        typedef BOOL (WINAPI* RemoveDir)(LPCWSTR);
        const auto remove = reinterpret_cast<RemoveDir>(
            GetProcAddress(GetModuleHandleW(L"kernel32.dll"), "RemoveDirectoryW"));
        if (!remove) return ERROR_PROC_NOT_FOUND;
        return remove(path.c_str()) ? ERROR_SUCCESS : GetLastError();
    }

    DWORD ClearStores(const Wide& path, DWORD flags)
    {
        DWORD result = ERROR_SUCCESS;
        auto record = [&](DWORD err) { if (err && !result) result = err; };
        auto database = [&](const Wide& name) {
            for (auto suffix : {L"", L"-journal", L"-wal", L"-shm"})
                record(RemoveFile(path + L"\\" + name + suffix));
        };
        if (flags & DELETE_BROWSING_HISTORY_TIF)
        {
            record(ClearDirectory(path + L"\\Cache"));
            record(ClearDirectory(path + L"\\Code Cache"));
        }
        if (flags & DELETE_BROWSING_HISTORY_COOKIES)
        {
            Handle network;
            DWORD err = Pin(path + L"\\Network", network);
            if (!err) database(L"Network\\Cookies");
            else if (!Missing(err)) record(err);
            record(RemoveFile(path + L"\\JadeClientHints"));
            database(L"Cookies"); // Pre-migration network context.
            for (auto name : {L"Local Storage", L"Session Storage", L"IndexedDB",
                              L"Service Worker", L"CacheStorage", L"File System", L"WebStorage"})
                record(ClearDirectory(path + L"\\" + name));
            database(L"SharedStorage");
        }
        if (flags & DELETE_BROWSING_HISTORY_HISTORY)
        {
            database(L"History");
            database(L"Visited Links");
        }
        if (flags & DELETE_BROWSING_HISTORY_FORMDATA)
        {
            database(L"Web Data");
            database(L"Account Web Data");
        }
        if (flags & DELETE_BROWSING_HISTORY_PASSWORDS)
        {
            database(L"Login Data");
            database(L"Login Data For Account");
        }
        return result;
    }

    Wide Marker(DWORD flags)
    {
        wchar_t value[12];
        swprintf_s(value, _countof(value), L"%lu", flags);
        return Wide(kPending) + value;
    }

    DWORD Pending(const Wide& profile, std::vector<DWORD>& requests)
    {
        return Enumerate(profile + L"\\" + kPending + L"*", [&](const WIN32_FIND_DATAW& entry) -> DWORD {
            if (entry.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT))
                return ERROR_INVALID_DATA;
            if (wcsncmp(entry.cFileName, kPending, _countof(kPending) - 1)) return ERROR_SUCCESS;
            const DWORD flags = wcstoul(entry.cFileName + _countof(kPending) - 1, NULL, 10);
            if (flags && !(flags & ~kStores) && Marker(flags) == entry.cFileName)
                requests.push_back(flags);
            return ERROR_SUCCESS;
        });
    }

    // Only the exclusive profile-lock holder can consume a request. Leave the
    // marker for retry after a crash, forced shutdown, or a filesystem error.
    DWORD ApplyRequests(const Wide& profile)
    {
        std::vector<DWORD> requests;
        DWORD err = Pending(profile, requests);
        if (err || requests.empty()) return err;
        DWORD flags = 0;
        for (DWORD request : requests) flags |= request;
        err = ClearStores(profile, flags);
        Trace(L"Jade browsing data deletion", err, profile);
        if (err) return err;
        for (DWORD request : requests)
        {
            err = RemoveFile(profile + L"\\" + Marker(request));
            if (err) return err;
        }
        return ERROR_SUCCESS;
    }

    DWORD QueueRequest(const Wide& path, DWORD flags)
    {
        Handle directory;
        DWORD err = Pin(path, directory);
        if (err) return err;
        Handle marker(CreateFileW((path + L"\\" + Marker(flags)).c_str(), 0,
            FILE_SHARE_READ | FILE_SHARE_DELETE, NULL, CREATE_NEW, FILE_FLAG_OPEN_REPARSE_POINT, NULL));
        if (!marker.valid() && GetLastError() != ERROR_FILE_EXISTS) return GetLastError();
        marker.reset();
        Handle lock(CreateFileW((path + L"\\ModernIEFrame.lock").c_str(), GENERIC_READ | GENERIC_WRITE,
            0, NULL, OPEN_ALWAYS, FILE_FLAG_OPEN_REPARSE_POINT, NULL));
        if (lock.valid()) return ApplyRequests(path);
        err = GetLastError();
        if (err != ERROR_SHARING_VIOLATION && err != ERROR_LOCK_VIOLATION) return err;
        Trace(L"Jade queued browsing data deletion for active profile", flags, path);
        return ERROR_SUCCESS;
    }

    DWORD RequestRoot(const Wide& root, DWORD flags)
    {
        Handle parent;
        DWORD err = Pin(root, parent);
        if (err) return Missing(err) ? ERROR_SUCCESS : err;
        return Enumerate(root + L"\\User*", [&](const WIN32_FIND_DATAW& entry) -> DWORD {
            const Wide name(entry.cFileName);
            if (!(entry.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) return ERROR_SUCCESS;
            if (_wcsicmp(name.c_str(), L"User Data") && _wcsicmp(name.c_str(), L"UserData") &&
                (_wcsnicmp(name.c_str(), L"UserData-", 9) || name.size() <= 9)) return ERROR_SUCCESS;
            return QueueRequest(root + L"\\" + name, flags);
        });
    }
}

bool HistoryClearPending(const Wide& profile)
{
    std::vector<DWORD> requests;
    return !profile.empty() && !Pending(profile, requests) && !requests.empty();
}

DWORD ClearPendingHistory(const Wide& profile)
{
    const Wide path = L"\\\\?\\" + profile;
    Handle parent, directory;
    DWORD err = Pin(path.substr(0, path.find_last_of(L'\\')), parent);
    if (!err) err = Pin(path, directory);
    return err ? err : ApplyRequests(path);
}

HRESULT ClearJadeBrowsingHistory(DWORD flags)
{
    Trace(L"Jade browsing history callback", flags);
    // These databases contain mixed origins. Preserve the whole store if
    // the user requested preservation and we cannot separate favorites.
    const DWORD preserve = (flags & DELETE_BROWSING_HISTORY_PRESERVEFAVORITES) ?
        flags & (DELETE_BROWSING_HISTORY_COOKIES | DELETE_BROWSING_HISTORY_TIF) : 0;
    flags &= kStores & ~preserve;
    HRESULT result = preserve ? S_FALSE : S_OK;
    if (!flags) return result;
    if (JadeOS().container)
    {
        wchar_t local[MAX_PATH] = {};
        const HRESULT hr = SHGetFolderPathW(NULL, CSIDL_LOCAL_APPDATA, NULL, 0, local);
        if (FAILED(hr)) return hr;
        const Wide profile = Wide(L"\\\\?\\") + local + L"\\Jade\\User Data";
        DWORD err = QueueRequest(profile, flags);
        if (err && !Missing(err)) return HRESULT_FROM_WIN32(err);
        const Wide folder = JadeContainerData();
        if (!folder.empty())
            err = RequestRoot(L"\\\\?\\" + folder + L"\\Jade", flags);
        return err && !Missing(err) ? HRESULT_FROM_WIN32(err) : result;
    }
    std::vector<Wide> folders;
    const Wide low = LocalLow();
    if (!low.empty()) folders.push_back(low);
    wchar_t local[MAX_PATH];
    if (SUCCEEDED(SHGetFolderPathW(NULL, CSIDL_LOCAL_APPDATA, NULL, 0, local)))
        folders.push_back(local);
    if (folders.empty()) return HRESULT_FROM_WIN32(ERROR_PATH_NOT_FOUND);
    for (const Wide& folder : folders)
    {
        for (auto product : {L"Jade", L"ModernIEFrame"})
        {
            const DWORD err = RequestRoot(L"\\\\?\\" + folder + L"\\" + product, flags);
            if (err) result = HRESULT_FROM_WIN32(err);
        }
    }
    return result;
}

// Separate from the scriptable DocObject. Registration is owned by Bho.rgs.
extern const CLSID CLSID_JadeHistory =
    {0x9cad642a, 0x7b80, 0x4156, {0xa8,0x2d,0x15,0x7d,0xc1,0x0c,0x44,0x8e}};

class ATL_NO_VTABLE JadeHistory :
    public CComObjectRootEx<CComSingleThreadModel>,
    public CComCoClass<JadeHistory, &CLSID_JadeHistory>,
    public IObjectWithSiteImpl<JadeHistory>,
    public IDeleteBrowsingHistory
{
public:
    DECLARE_NO_REGISTRY()
    DECLARE_NOT_AGGREGATABLE(JadeHistory)
    BEGIN_COM_MAP(JadeHistory)
        COM_INTERFACE_ENTRY(IObjectWithSite)
        COM_INTERFACE_ENTRY(IDeleteBrowsingHistory)
    END_COM_MAP()

    STDMETHOD(DeleteBrowsingHistory)(DWORD flags)
    {
        return ClearJadeBrowsingHistory(flags);
    }
};
OBJECT_ENTRY_AUTO(CLSID_JadeHistory, JadeHistory)
