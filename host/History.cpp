#include "Frame.h"
#include "JadeRuntime.inl"
Wide JadeContainerData();
WORD IeHostMajorVersion();
bool JadeInPrivate();
DWORD OpenProfileHandle(const Wide& path, Handle& result, DWORD access, DWORD share,
    DWORD disposition, DWORD flags);
#include <DeleteBrowsingHistory.h>
#include <urlhist.h>
#include <new>

namespace {
bool HistoryDisconnected(HRESULT hr)
{
    return hr == RPC_E_SERVER_DIED || hr == RPC_E_DISCONNECTED ||
        hr == CO_E_OBJNOTCONNECTED || hr == HRESULT_FROM_WIN32(RPC_S_SERVER_UNAVAILABLE);
}

}

namespace {
const CLSID kDesktop = {0x17f89288,0x2976,0x49f2,{0xad,0x27,0x03,0x66,0xe3,0xcd,0x35,0x73}};
LONG brokerUnavailable = 0;

// Shared by the waiting STA and one activation thread. The last one out frees it.
struct BrokerStart
{
    volatile LONG refs = 2;
    Handle ready, done;
    HRESULT hr = E_FAIL;
    HMODULE module = NULL;
    decltype(&::CoInitializeEx) initialize = NULL;
    decltype(&::CoUninitialize) uninitialize = NULL;
    decltype(&::FreeLibraryAndExitThread) exitThread = NULL;

    void Release() { if (!InterlockedDecrement(&refs)) delete this; }
};

DWORD WINAPI StartDesktopBroker(void* context)
{
    auto* const start = static_cast<BrokerStart*>(context);
    const HMODULE module = start->module;
    const auto exitThread = start->exitThread;
    const HRESULT apartment = start->initialize(NULL, 0 /* COINIT_MULTITHREADED */);
    IDispatch* keep = NULL;
    start->hr = FAILED(apartment) ? apartment : CoCreateInstance(kDesktop, NULL,
        CLSCTX_LOCAL_SERVER, IID_IDispatch, reinterpret_cast<void**>(&keep));
    // A server that was merely slow remains usable by the next request.
    if (SUCCEEDED(start->hr)) InterlockedExchange(&brokerUnavailable, 0);
    SetEvent(start->ready.get());
    if (keep)
    {
        // Hold the server until the STA has its own reference.
        WaitForSingleObject(start->done.get(), 10000);
        keep->Release();
    }
    if (SUCCEEDED(apartment)) start->uninitialize();
    start->Release();
    exitThread(module, 0);
    return 0;
}

// COM gives a local server 30 seconds to register its class. Start it on
// another thread so that IE's UI thread waits no longer than the caller allows.
HRESULT WaitForDesktopBroker(DWORD timeout, IDispatch** broker)
{
    typedef HRESULT (WINAPI* CoWait)(DWORD, DWORD, ULONG, LPHANDLE, LPDWORD);
    const HMODULE ole = GetModuleHandleW(L"ole32.dll");
    const auto wait = reinterpret_cast<CoWait>(GetProcAddress(ole, "CoWaitForMultipleHandles"));
    BrokerStart* start = new(std::nothrow) BrokerStart;
    if (!start) return E_OUTOFMEMORY;
    start->initialize = reinterpret_cast<decltype(&::CoInitializeEx)>(GetProcAddress(ole, "CoInitializeEx"));
    start->uninitialize = reinterpret_cast<decltype(&::CoUninitialize)>(GetProcAddress(ole, "CoUninitialize"));
    start->exitThread = reinterpret_cast<decltype(&::FreeLibraryAndExitThread)>(
        GetProcAddress(GetModuleHandleW(L"kernel32.dll"), "FreeLibraryAndExitThread"));
    start->ready.reset(CreateEventW(NULL, TRUE, FALSE, NULL));
    start->done.reset(CreateEventW(NULL, TRUE, FALSE, NULL));
    // IE can unload this DLL while the activation is still pending.
    wchar_t path[MAX_PATH] = {};
    const DWORD length = GetModuleFileNameW(_AtlBaseModule.GetModuleInstance(), path, _countof(path));
    if (length && length < _countof(path)) start->module = LoadLibraryW(path);
    Handle thread;
    if (wait && start->initialize && start->uninitialize && start->exitThread && start->module &&
        start->ready.valid() && start->done.valid())
        thread.reset(CreateThread(NULL, 0, StartDesktopBroker, start, 0, NULL));
    if (!thread.valid())
    {
        if (start->module) FreeLibrary(start->module);
        delete start;
        return S_FALSE; // Let the caller activate the server directly.
    }
    HANDLE ready = start->ready.get();
    DWORD index = 0;
    const HRESULT waited = wait(0, timeout, 1, &ready, &index);
    HRESULT hr = waited == S_OK ? start->hr : CO_E_SERVER_EXEC_FAILURE;
    if (SUCCEEDED(hr))
    {
        hr = CoCreateInstance(kDesktop, NULL, CLSCTX_LOCAL_SERVER, IID_IDispatch,
            reinterpret_cast<void**>(broker));
    }
    SetEvent(start->done.get());
    start->Release();
    return hr;
}
}

// After one failed start, fail at once in this process so that callers take
// their fallbacks. A late success clears the flag.
HRESULT CreateDesktopBroker(IDispatch** broker, DWORD timeout)
{
    if (!broker) return E_POINTER;
    *broker = NULL;
    if (InterlockedCompareExchange(&brokerUnavailable, 0, 0)) return CO_E_SERVER_EXEC_FAILURE;
    const DWORD start = GetTickCount();
    HRESULT hr = WaitForDesktopBroker(timeout, broker);
    if (hr == S_FALSE)
        hr = CoCreateInstance(kDesktop, NULL, CLSCTX_LOCAL_SERVER, IID_IDispatch,
            reinterpret_cast<void**>(broker));
    if (hr == CO_E_SERVER_EXEC_FAILURE && !InterlockedExchange(&brokerUnavailable, 1))
    {
        wchar_t detail[96];
        swprintf_s(detail, _countof(detail), L"waited=%lums, not retrying in this IE process",
            GetTickCount() - start);
        Trace(L"Jade desktop broker did not start", static_cast<DWORD>(hr), detail);
    }
    return hr;
}

namespace {
// A recycled thread id is not an STA identity. Bind in the calling apartment.
HRESULT InvokeDesktop(DISPID method, DISPPARAMS& params)
{
    HRESULT hr = E_FAIL;
    for (int attempt = 0; attempt != 2; ++attempt)
    {
        CComPtr<IDispatch> server;
        hr = CreateDesktopBroker(&server, 5000);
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
    if (JadeInPrivate()) return;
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
    // IE7 has no medium-integrity frame. Its History pane runs in this Low
    // process and reads History\Low, which the desktop broker cannot reach.
    const bool broker = (IsLowIntegrity() || JadeOS().container) && IeHostMajorVersion() != 7;
    HRESULT hr = E_FAIL;
    const wchar_t* route = L"direct ";
    if (broker)
    {
        route = L"desktop ";
        CComVariant args[2];
        args[0] = caption.c_str();
        args[1] = url.c_str();
        DISPPARAMS params = { args, NULL, 2, 0 };
        hr = InvokeDesktop(1, params);
    }
    // E_INVALIDARG is the broker refusing this address, not a broken broker.
    if (!broker || (FAILED(hr) && hr != E_INVALIDARG))
    {
        if (broker) route = L"direct-after-broker ";
        CComPtr<IUrlHistoryStg2> history;
        hr = history.CoCreateInstance(CLSID_CUrlHistory, NULL, CLSCTX_INPROC_SERVER);
        if (SUCCEEDED(hr))
            hr = history->AddUrl(url.c_str(), caption.empty() ? NULL : caption.c_str(), flags);
    }
    Trace(titleOnly ? L"Jade history title" : L"Jade history AddUrl", hr, route + url);
}

// IE can record the internal address that activated the DocObject. Keep only
// the real address, which RecordJadeVisit has already stored.
void RemoveJadeBindHistory(const Wide& url)
{
    if (!HasPrefix(url, L"modernie:")) return;
    CComPtr<IUrlHistoryStg2> history;
    if (FAILED(history.CoCreateInstance(CLSID_CUrlHistory, NULL, CLSCTX_INPROC_SERVER))) return;
    STATURL entry = {};
    entry.cbSize = sizeof(entry);
    const HRESULT found = history->QueryUrl(url.c_str(), 0, &entry);
    CoTaskMemFree(entry.pwcsUrl);
    CoTaskMemFree(entry.pwcsTitle);
    if (found == S_OK)
        Trace(L"Jade history removed internal address", history->DeleteUrl(url.c_str(), 0), url);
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
#include <wincred.h>

namespace
{
    // Saved website logins, never any other program's credentials.
    DWORD ClearJadeLogins()
    {
        const HMODULE library = GetModuleHandleW(L"advapi32.dll");
        const auto enumerate = reinterpret_cast<decltype(&::CredEnumerateW)>(GetProcAddress(library, "CredEnumerateW"));
        const auto remove = reinterpret_cast<decltype(&::CredDeleteW)>(GetProcAddress(library, "CredDeleteW"));
        const auto release = reinterpret_cast<decltype(&::CredFree)>(GetProcAddress(library, "CredFree"));
        if (!enumerate || !remove || !release) return ERROR_PROC_NOT_FOUND;
        DWORD count = 0, result = ERROR_SUCCESS;
        PCREDENTIALW* list = NULL;
        if (!enumerate(L"Jade:https://*", 0, &count, &list))
        {
            const DWORD error = GetLastError();
            return error == ERROR_NOT_FOUND ? ERROR_SUCCESS : error;
        }
        for (DWORD i = 0; i < count; ++i)
            if (list[i]->Type == CRED_TYPE_GENERIC && HasPrefix(list[i]->TargetName, L"Jade:https://") &&
                !remove(list[i]->TargetName, CRED_TYPE_GENERIC, 0) && !result) result = GetLastError();
        release(list);
        return result;
    }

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

namespace
{
    const wchar_t kPrivatePrefix[] = L"InPrivate-";

    // Whether the IE frame that owned "InPrivate-PID-TIME" still runs.
    bool PrivateOwnerRuns(const Wide& name)
    {
        // Ten characters, eight digits, a dash and sixteen digits.
        if (name.size() != 35 || name[18] != L'-') return false;
        const DWORD pid = wcstoul(name.substr(10, 8).c_str(), NULL, 16);
        const DWORD high = wcstoul(name.substr(19, 8).c_str(), NULL, 16), low = wcstoul(name.substr(27).c_str(), NULL, 16);
        if (!pid) return false;
        const auto openProcess = reinterpret_cast<decltype(&::OpenProcess)>(
            GetProcAddress(GetModuleHandleW(L"kernel32.dll"), "OpenProcess"));
        if (!openProcess) return true;
        Handle process(openProcess(LOBYTE(LOWORD(GetVersion())) >= 6 ? 0x1000 : PROCESS_QUERY_INFORMATION, FALSE, pid));
        if (!process.valid()) return GetLastError() != ERROR_INVALID_PARAMETER;
        FILETIME created = {}, ignored;
        DWORD exitCode = 0;
        if (GetExitCodeProcess(process.get(), &exitCode) && exitCode != STILL_ACTIVE) return false;
        if (!GetProcessTimes(process.get(), &created, &ignored, &ignored, &ignored)) return true;
        return (!high && !low) || (created.dwHighDateTime == high && created.dwLowDateTime == low);
    }

    // Only the holder of the profile lock may delete. Vega keeps its own copy of
    // that lock, so a running session is never touched.
    DWORD RemovePrivate(const Wide& path, bool ownerGone)
    {
        Handle parent, directory;
        DWORD err = Pin(path.substr(0, path.find_last_of(L'\\')), parent);
        if (!err) err = Pin(path, directory);
        if (err) return Missing(err) ? ERROR_SUCCESS : err;
        Handle lock(CreateFileW((path + L"\\ModernIEFrame.lock").c_str(), GENERIC_READ | GENERIC_WRITE | DELETE, 0, NULL,
            OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_DELETE_ON_CLOSE, NULL));
        if (!lock.valid())
        {
            err = GetLastError();
            // A tab may have created the folder this moment.
            if (!Missing(err) || !ownerGone) return ERROR_BUSY;
        }
        err = Enumerate(path + L"\\*", [&](const WIN32_FIND_DATAW& item) -> DWORD {
            if (item.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) return ERROR_DIRECTORY;
            if (!_wcsicmp(item.cFileName, L"ModernIEFrame.lock")) return ERROR_SUCCESS;
            const Wide child = path + L"\\" + item.cFileName;
            return (item.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) ? ClearDirectory(child) : RemoveFile(child);
        });
        // With files left, the lock stays too, so that a later start tries again.
        if (err && lock.valid())
        {
            BOOL keep = FALSE;
            typedef BOOL (WINAPI* SetInformation)(HANDLE, int, LPVOID, DWORD);
            const auto set = reinterpret_cast<SetInformation>(
                GetProcAddress(GetModuleHandleW(L"kernel32.dll"), "SetFileInformationByHandle"));
            if (set) set(lock.get(), 4 /* FileDispositionInfo */, &keep, sizeof(keep));
        }
        lock.reset();
        directory.reset();
        if (err) return err;
        typedef BOOL (WINAPI* RemoveDir)(LPCWSTR);
        const auto remove = reinterpret_cast<RemoveDir>(
            GetProcAddress(GetModuleHandleW(L"kernel32.dll"), "RemoveDirectoryW"));
        return remove && remove(path.c_str()) ? ERROR_SUCCESS : GetLastError();
    }
}

DWORD RemoveJadePrivateProfile(const Wide& profile)
{
    const Wide name = profile.substr(profile.find_last_of(L'\\') + 1);
    if (!HasPrefix(name, kPrivatePrefix)) return ERROR_INVALID_PARAMETER;
    DWORD err = ERROR_SUCCESS;
    // A virus scanner can hold a file open for a moment.
    for (int attempt = 0; attempt < 10; ++attempt)
    {
        err = RemovePrivate(L"\\\\?\\" + profile, true);
        if (!err) break;
        Sleep(50);
    }
    return err;
}

// Removes profiles of InPrivate sessions that ended without cleaning up.
void SweepJadePrivateProfiles(const Wide& parent, const Wide& except)
{
    if (parent.empty()) return;
    const Wide root = L"\\\\?\\" + parent;
    Enumerate(root + L"\\" + kPrivatePrefix + L"*", [&](const WIN32_FIND_DATAW& entry) -> DWORD {
        if (!(entry.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) || (entry.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) ||
            !_wcsicmp(entry.cFileName, except.c_str())) return ERROR_SUCCESS;
        const bool gone = !PrivateOwnerRuns(entry.cFileName);
        const DWORD err = RemovePrivate(root + L"\\" + entry.cFileName, gone);
        if (err != ERROR_BUSY || gone) Trace(L"Jade InPrivate profile of an earlier session removed", err);
        return ERROR_SUCCESS;
    });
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
    if (flags & DELETE_BROWSING_HISTORY_PASSWORDS)
        Trace(L"Jade saved passwords cleared", ClearJadeLogins());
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
