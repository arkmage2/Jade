#include "Frame.h"
#include <mmsystem.h>
#include "JadeRuntime.inl"
HANDLE CreateJadeEvent(const Wide&);
Wide JadeContainerData();
Wide JadePrimaryProfile();
Wide JadeUiText(const Wide& source);
bool PromptJadeSafeMode(HWND owner);
bool JadeDirectDownloadUrl(const Wide& url);
#include <shlobj.h>
#include <shlguid.h>
#include <commctrl.h>
#include <shlwapi.h>
#include <urlhist.h>
#define JADE_FAVICON_CACHE_ONLY
#include "DesktopBroker.inl"
#undef JADE_FAVICON_CACHE_ONLY
#include <wincrypt.h>
#include <atlenc.h>
#include <delayimp.h>
#include <mshtmcid.h>
#include <mshtmhst.h>
#include <algorithm>
#include <functional>
#include <memory>
#include <set>
#ifndef BUILD_LEGACY_IE6
#include <DocObjectService.h>
#include <Webevnts.h>
#endif

Wide FindJadeShell(const Wide& directory);
WORD IeHostMajorVersion();
void RecordJadeVisit(const Wide& url, const Wide& title, bool titleOnly);
HRESULT ShowJadeHistory(IWebBrowser2* browser, HWND view);
HRESULT CreateDesktopBroker(IDispatch** broker, DWORD timeout);
Wide StripFrameScheme(const Wide& url, Wide* popup = NULL);
void RemoveJadeBindHistory(const Wide& url);
void InstallJadeTravel(FrameControl* control);
void RemoveJadeTravel(HWND view);
void UpdateJadeButtons(HWND view, bool back, bool forward);
namespace { void NotifyTravelState(IWebBrowser2*, LONG, bool); }

namespace
{
    bool NeedsRendererFocus()
    {
#if defined(BUILD_LEGACY_X64) || defined(BUILD_LEGACY_IE6)
        return false;
#else
        return JadeOS().modern() && IeHostMajorVersion() >= 10;
#endif
    }

    BOOL CALLBACK FindRendererInput(HWND window, LPARAM data)
    {
        wchar_t name[64] = {};
        if (::IsWindowVisible(window) && ::IsWindowEnabled(window) &&
            ::GetClassNameW(window, name, _countof(name)) &&
            !wcscmp(name, L"Chrome_RenderWidgetHostHWND"))
        {
            *reinterpret_cast<HWND*>(data) = window;
            return FALSE;
        }
        return TRUE;
    }

    bool IsFindControl(HWND focus)
    {
        wchar_t name[64] = {};
        return focus && ::GetClassNameW(::GetParent(focus), name, _countof(name)) &&
            !wcscmp(name, L"Jade.FindBar");
    }
}
ULONGLONG JadeSettingsRevision();
Wide JadeSetting(const wchar_t* name, const wchar_t* fallback);
Wide JadeOptionText(UINT id);
bool JadeInPrivate();
DWORD RemoveJadePrivateProfile(const Wide& profile);
void SweepJadePrivateProfiles(const Wide& parent, const Wide& except);
DWORD ClearPendingHistory(const Wide& profile);
bool HistoryClearPending(const Wide& profile);
DWORD SiteNavigationId(HWND site);
bool HasObservedNavigation(HWND site);
DWORD CheckProfileHandlePath(HANDLE file, const Wide& requested, const wchar_t* event, bool required);
DWORD OpenProfileHandle(const Wide& path, Handle& result, DWORD access, DWORD share,
    DWORD disposition, DWORD flags);
DWORD OpenProfileDirectory(const Wide& path, Handle& directory, bool parent,
    bool openOnly, bool legacy);
bool SiteHasDocument(HWND site);
bool IsDocObjectBindActive();

#ifndef MODERNIE_TRACE_VIEW_CALLS
#define MODERNIE_TRACE_VIEW_CALLS 0
#endif

#ifndef MODERNIE_RELAY_FOCUS_MESSAGES
#define MODERNIE_RELAY_FOCUS_MESSAGES 1
#endif

namespace
{
    const UINT_PTR kPoll = 1;
    const UINT_PTR kAddressUpdate = 3;
    const UINT_PTR kSessionCleanupTimer = 2;
    const WPARAM kAutomaticBrowserInput = 1;
    const WPARAM kHostFocusBrowserInput = 2;
    const WPARAM kNavigationBrowserInput = 3;
    const wchar_t kHistoryClosed[] = L"Jade closed this page to clear browsing data. Press F5 to reopen it.";
    const DWORD kLaunchTimeout = 20000;
    const DWORD kBindTimeout = 5000;
    const DWORD kFlushAckTimeout = 10000;
    const DWORD kOpticalZoom = 63, kZoomRange = 64;
    const DWORD kBridgeTimeout = 30000;
    const DWORD kParkCleanupDelayMs = 5000;

    CComAutoCriticalSection docObjectCallsLock;
    std::map<DWORD, unsigned> docObjectCalls;
    std::map<DWORD, DWORD> docObjectTeardowns;

    class ScopedDocObjectCall
    {
    public:
        ScopedDocObjectCall()
        {
            CComCritSecLock<CComAutoCriticalSection> lock(docObjectCallsLock);
            ++docObjectCalls[GetCurrentThreadId()];
        }

        ~ScopedDocObjectCall()
        {
            CComCritSecLock<CComAutoCriticalSection> lock(docObjectCallsLock);
            const std::map<DWORD, unsigned>::iterator call = docObjectCalls.find(GetCurrentThreadId());
            if (--call->second == 0)
                docObjectCalls.erase(call);
        }
    };

    class ScopedActivation
    {
    public:
        explicit ScopedActivation(bool& pending) : pending_(pending), wasPending_(pending) { pending_ = true; }
        ~ScopedActivation() { pending_ = wasPending_; }
    private:
        bool& pending_;
        const bool wasPending_;
    };

    HWND RealFocus()
    {
        GUITHREADINFO input = {sizeof(input)};
        return ::GetGUIThreadInfo(0, &input) ? input.hwndFocus : NULL;
    }

    bool InWindowTree(HWND root, HWND window)
    {
        return root && window && (root == window || ::IsChild(root, window));
    }

    bool IsOtherProcessEdit(HWND window);

    bool MayTakeFocus(HWND host)
    {
        GUITHREADINFO input = {sizeof(input)};
        if (!::IsWindowVisible(host) || !::GetGUIThreadInfo(0, &input)) return false;
        const HWND focus = input.hwndFocus;
        if (!focus || !::IsWindowVisible(focus)) return true;
        if (IsFindControl(focus) || IsOtherProcessEdit(focus)) return false;
        return InWindowTree(host, focus) || InWindowTree(focus, host);
    }

    bool NeedsCommitFocus()
    {
#if defined(BUILD_LEGACY_IE6)
        return false;
#else
        return NeedsRendererFocus() || IeHostMajorVersion() == 8;
#endif
    }

    HWND BrowserInputTarget(HWND child)
    {
        HWND renderer = NULL;
        if (child && NeedsCommitFocus())
            ::EnumChildWindows(child, FindRendererInput, reinterpret_cast<LPARAM>(&renderer));
        return renderer ? renderer : child;
    }

    class ThreadInput
    {
    public:
        explicit ThreadInput(HWND child) : from_(GetCurrentThreadId()),
            to_(GetWindowThreadProcessId(child, NULL)), attached_(FALSE)
        {
            if (to_ && to_ != from_)
            {
                attached_ = ChangeAttachment(TRUE);
                if (!attached_) error_ = GetLastError();
            }
        }
        DWORD TargetThread() const { return to_; }
        DWORD Error() const { return error_; }
        ~ThreadInput() { if (attached_) ChangeAttachment(FALSE); }
        bool CanFocusChild() const { return to_ && (to_ == from_ || attached_); }
    private:
        BOOL ChangeAttachment(BOOL attach) const
        {
            SetLastError(ERROR_SUCCESS);
            const BOOL result = AttachThreadInput(from_, to_, attach);
            const DWORD error = GetLastError();
            wchar_t details[96];
            swprintf_s(details, _countof(details), L"from=%lu to=%lu result=%d", from_, to_, result);
            Trace(attach ? L"Browser input AttachThreadInput attach" : L"Browser input AttachThreadInput detach",
                error, details);
            SetLastError(error);
            return result;
        }

        DWORD from_;
        DWORD to_;
        BOOL attached_;
        DWORD error_ = ERROR_SUCCESS;
    };

    CComAutoCriticalSection wheelRelayLock;
    std::set<DWORD> wheelRelayThreads;

    class ScopedWheelRelay
    {
    public:
        ScopedWheelRelay() : thread_(GetCurrentThreadId())
        {
            CComCritSecLock<CComAutoCriticalSection> lock(wheelRelayLock);
            entered_ = wheelRelayThreads.insert(thread_).second;
        }

        ~ScopedWheelRelay()
        {
            if (!entered_) return;
            CComCritSecLock<CComAutoCriticalSection> lock(wheelRelayLock);
            wheelRelayThreads.erase(thread_);
        }

        bool Entered() const { return entered_; }

    private:
        const DWORD thread_;
        bool entered_;
    };

    Wide ProtectedProfileParent()
    {
        const Wide base = JadeOS().container ? JadeContainerData() : LocalLow();
        return base.empty() ? Wide() : base + L"\\Jade";
    }

    DWORD FolderError(HRESULT hr)
    {
        if (SUCCEEDED(hr)) return ERROR_PATH_NOT_FOUND;
        return HRESULT_FACILITY(hr) == FACILITY_WIN32 ? HRESULT_CODE(hr) : static_cast<DWORD>(hr);
    }

    Wide ProfileParent()
    {
        if (!JadeOS().identityKnown) return Wide();
        wchar_t path[MAX_PATH] = {};
        const bool restricted = IsLowIntegrity() || JadeOS().container;
        const HRESULT hr = SHGetFolderPathW(NULL, CSIDL_LOCAL_APPDATA |
            (restricted ? CSIDL_FLAG_DONT_VERIFY : CSIDL_FLAG_CREATE), NULL, 0, path);
        if (SUCCEEDED(hr) && path[0]) return Wide(path) + L"\\Jade";
        Trace(L"Jade profile SHGetFolderPathW", FolderError(hr), L"CSIDL_LOCAL_APPDATA");
        return Wide();
    }

    Wide ProfileIoPath(const Wide& path, bool restricted)
    {
        if (!restricted || HasPrefix(path, L"\\\\?\\")) return path;
        if (HasPrefix(path, L"\\\\"))
            return L"\\\\?\\UNC\\" + path.substr(2);
        // Use the extended path for the host's opens. Vega still receives the
        // normal DOS path, which the broker obtained at desktop integrity.
        return L"\\\\?\\" + path;
    }

    bool OpenStartupState(const Wide& path, Handle& file, bool write, bool restricted)
    {
        const DWORD access = write ? GENERIC_WRITE : GENERIC_READ;
        if (OpenProfileHandle(path, file, access, FILE_SHARE_READ,
            write ? OPEN_ALWAYS : OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT))
            return false;
        BY_HANDLE_FILE_INFORMATION info = {};
        return GetFileInformationByHandle(file.get(), &info) && info.nNumberOfLinks == 1 &&
            !(info.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)) &&
            !CheckProfileHandlePath(file.get(), path, L"Jade startup state path", restricted);
    }

    bool HasUncleanVegaStart(const Wide& path, bool restricted)
    {
        Handle file;
        char flag[12];
        DWORD read = 0;
        return OpenStartupState(path, file, false, restricted) &&
            ReadFile(file.get(), flag, sizeof(flag), &read, NULL) &&
            read == sizeof(flag) && !memcmp(flag, "starting=1\r\n", sizeof(flag));
    }

    // IE7's Protected Mode shim on Vista redirects every write under
    // LocalAppData, so only LocalLow can hold the profile there.
    bool RedirectsLocalAppData()
    {
        return JadeOS().major == 6 && JadeOS().minor == 0 && IeHostMajorVersion() == 7 && IsLowIntegrity();
    }

    // Only the browser owns the database lock. Other tabs open it for
    // discovery, then hold a job handle and a lease, never a second SQLite writer.
    struct BrowserPool
    {
        volatile LONG leases;
        DWORD pid;
        struct Request { volatile LONG state; DWORD pid, parent; wchar_t nonce[37]; };
        Request requests[32];
    };

    class BrowserLease
    {
        Handle mapping_;
        BrowserPool* pool_ = NULL;
        bool leased_ = false;
        bool denied_ = false;
        int request_ = -1;
        Wide nonce_;
    public:
        ~BrowserLease() { Leave(); }
        bool Active() const { return leased_; }
        bool Joined() const { return request_ >= 0; }
        bool Denied() const { return denied_; }

        bool Leave()
        {
            bool last = true;
            if (pool_)
            {
                if (Joined())
                {
                    auto& r = pool_->requests[request_];
                    if (InterlockedCompareExchange(&r.state, 2, 1) == 1)
                        InterlockedExchange(&r.state, nonce_ == Wide(r.nonce, 36) ? 0 : 1);
                }
                if (leased_) last = InterlockedDecrement(&pool_->leases) == 0;
                UnmapViewOfFile(pool_);
            }
            pool_ = NULL;
            mapping_.reset();
            leased_ = false;
            request_ = -1;
            return last;
        }

        bool Publish(HANDLE file, const Wide& nonce, DWORD pid)
        {
            mapping_.reset(CreateFileMappingW(INVALID_HANDLE_VALUE, NULL, PAGE_READWRITE,
                0, sizeof(BrowserPool), (L"Local\\JadeTabs_" + nonce).c_str()));
            if (!mapping_.valid() || GetLastError() == ERROR_ALREADY_EXISTS) return false;
            pool_ = static_cast<BrowserPool*>(MapViewOfFile(mapping_.get(), FILE_MAP_WRITE, 0, 0, sizeof(BrowserPool)));
            if (!pool_) return false;
            pool_->pid = pid;
            InterlockedExchange(&pool_->leases, 1);
            leased_ = true;
            DWORD written = 0;
            return WriteFile(file, nonce.c_str(), 72, &written, NULL) && written == 72;
        }

        bool Join(const Wide& file, const Wide& nonce, HWND parent, Handle& job, Handle& process,
            DWORD& pid, bool restricted)
        {
            denied_ = false;
            Handle reader;
            if (OpenProfileHandle(file, reader, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT)) return false;
            if (CheckProfileHandlePath(reader.get(), file, L"Jade profile lock final path", restricted))
                return false;
            wchar_t key[37] = {};
            DWORD bytes = 0;
            if (!ReadFile(reader.get(), key, 72, &bytes, NULL) ||
                bytes != 72 || !IsTicketId(key)) return false;
            const auto openJob = reinterpret_cast<decltype(&::OpenJobObjectW)>(
                GetProcAddress(GetModuleHandleW(L"kernel32.dll"), "OpenJobObjectW"));
            if (!openJob) return false;
            job.reset(openJob(JOB_OBJECT_QUERY | JOB_OBJECT_TERMINATE, FALSE, (Wide(L"Jade_") + key).c_str()));
            if (!job.valid())
            {
                denied_ = GetLastError() == ERROR_ACCESS_DENIED;
                return false;
            }
            mapping_.reset(OpenFileMappingW(FILE_MAP_WRITE, FALSE, (Wide(L"Local\\JadeTabs_") + key).c_str()));
            if (!mapping_.valid()) return false;
            pool_ = static_cast<BrowserPool*>(MapViewOfFile(mapping_.get(), FILE_MAP_WRITE, 0, 0, sizeof(BrowserPool)));
            if (!pool_) return false;
            pid = pool_->pid;
            const auto openProcess = reinterpret_cast<decltype(&::OpenProcess)>(
                GetProcAddress(GetModuleHandleW(L"kernel32.dll"), "OpenProcess"));
            if (!openProcess) return false;
            process.reset(openProcess(SYNCHRONIZE | PROCESS_QUERY_INFORMATION, FALSE, pid));
            BOOL member = FALSE;
            if (!process.valid() || !IsProcessInJob(process.get(), job.get(), &member) || !member ||
                WaitForSingleObject(process.get(), 0) != WAIT_TIMEOUT) return false;
            LONG n = pool_->leases;
            while (n > 0 && n < 4096)
            {
                if (InterlockedCompareExchange(&pool_->leases, n + 1, n) == n)
                {
                    leased_ = true;
                    break;
                }
                n = pool_->leases;
            }
            if (!leased_) return false;
            for (int i = 0; i < 32; ++i)
            {
                auto& r = pool_->requests[i];
                if (InterlockedCompareExchange(&r.state, 2, 0)) continue;
                request_ = i;
                nonce_ = nonce;
                r.pid = GetCurrentProcessId();
                r.parent = HandleToULong(parent);
                wcscpy_s(r.nonce, nonce.c_str());
                InterlockedExchange(&r.state, 1);
                return true;
            }
            return false;
        }

        void Dispatch(std::string& queue)
        {
            if (!leased_ || queue.size() + 128 >= kBridgeLimit) return;
            for (auto& r : pool_->requests)
            {
                if (r.state != 1 || InterlockedCompareExchange(&r.state, 2, 1) != 1) continue;
                DWORD owner = 0;
                const Wide nonce(r.nonce, 36);
                if (IsTicketId(nonce) && GetWindowThreadProcessId(static_cast<HWND>(ULongToHandle(r.parent)), &owner) &&
                    owner == r.pid)
                    queue += "OPEN_TAB|" + std::to_string(owner) + "|" + std::to_string(r.parent) +
                        "|" + EncodeUtf8(nonce) + "\n";
                InterlockedExchange(&r.state, 0);
                break;
            }
        }
    };

    DWORD LockProfile(const Wide& parent, Wide& profile, Handle& lock,
        DWORD& provision, bool legacy, bool restricted, bool openOnly, const wchar_t* folder = L"User Data")
    {
        Handle parentDirectory, directory;
        profile = parent + L"\\" + folder;
        provision = OpenProfileDirectory(ProfileIoPath(parent, restricted), parentDirectory,
            true, openOnly, legacy);
        if (!provision)
            provision = OpenProfileDirectory(ProfileIoPath(profile, restricted), directory,
                false, openOnly, legacy);
        if (provision) return provision;
        const Wide file = ProfileIoPath(profile + L"\\ModernIEFrame.lock", restricted);
        DWORD err = OpenProfileHandle(file, lock, GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ,
            OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT);
        if (err)
        {
            if (err != ERROR_SHARING_VIOLATION) Trace(L"Jade profile lock open", err, file);
            return err == ERROR_SHARING_VIOLATION || err == ERROR_LOCK_VIOLATION ? ERROR_BUSY : err;
        }
        err = CheckProfileHandlePath(lock.get(), file, L"Jade profile lock final path", restricted);
        BY_HANDLE_FILE_INFORMATION info = {};
        if (!err && !GetFileInformationByHandle(lock.get(), &info))
        {
            err = GetLastError();
            Trace(L"Jade profile GetFileInformationByHandle", err, file);
        }
        if (!err && (info.nNumberOfLinks != 1 ||
            (info.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT))))
        {
            err = ERROR_ACCESS_DENIED;
            Trace(L"Jade profile lock validation", err, file);
        }
        if (err)
        {
            lock.reset();
            return err;
        }
        err = ClearPendingHistory(profile);
        if (err) Trace(L"Jade profile ClearPendingHistory", err, profile);
        return err;
    }

    HRESULT PrepareProtectedDesktopProfile(Wide& parent)
    {
        HRESULT hr = E_FAIL;
        for (int attempt = 0; attempt != 2; ++attempt)
        {
            CComPtr<IDispatch> broker;
            hr = CreateDesktopBroker(&broker, 15000);
            if (FAILED(hr)) return hr;
            DISPPARAMS params = {};
            CComVariant reply;
            hr = broker->Invoke(7, IID_NULL, LOCALE_INVARIANT, DISPATCH_METHOD, &params, &reply, NULL, NULL);
            if (hr == RPC_E_SERVER_DIED || hr == RPC_E_DISCONNECTED) continue;
            if (FAILED(hr)) return hr;
            if (reply.vt != VT_BSTR || !reply.bstrVal || !reply.bstrVal[0])
                return HRESULT_FROM_WIN32(ERROR_INVALID_DATA);
            parent = reply.bstrVal;
            return S_OK;
        }
        return hr;
    }

    DWORD LockPersistentProfile(Wide& profile, Handle& lock, bool legacy, bool restricted, bool separate)
    {
        if (!JadeOS().identityKnown) return ERROR_ACCESS_DENIED;
        DWORD provision = ERROR_SUCCESS;
        DWORD err;
        if (restricted)
        {
            const Wide fallback = ProtectedProfileParent();
            Wide parent;
            bool useFallback = true;
            err = ERROR_SUCCESS;
            const auto lockDesktop = [&] {
                err = LockProfile(parent, profile, lock, provision, legacy, true, true);
                // A failed history cleanup leaves the validated lock held.
                // Keep that failure, and let a busy profile join its owner.
                useFallback = !lock.valid() && (err == ERROR_BAD_PATHNAME ||
                    err == ERROR_ACCESS_DENIED || err == ERROR_NETWORK_ACCESS_DENIED ||
                    err == ERROR_PRIVILEGE_NOT_HELD ||
                    err == ERROR_FILE_NOT_FOUND || err == ERROR_PATH_NOT_FOUND);
            };
            if (fallback.empty() || (!separate && !RedirectsLocalAppData()))
            {
                // A desktop profile the broker prepared earlier needs no broker now.
                parent = ProfileParent();
                if (!parent.empty() && _wcsicmp(fallback.c_str(), parent.c_str())) lockDesktop();
                // Stay with a LocalLow profile already in use. Moving a user
                // between locations would look like lost cookies and logins.
                if (useFallback && (JadeOS().container || fallback.empty() || GetFileAttributesW(
                    (fallback + L"\\User Data\\ModernIEFrame.lock").c_str()) == INVALID_FILE_ATTRIBUTES))
                {
                    parent.clear();
                    const HRESULT hr = PrepareProtectedDesktopProfile(parent);
                    if (SUCCEEDED(hr)) lockDesktop();
                    else
                    {
                        err = FolderError(hr);
                        Trace(L"Jade profile broker failed", err, L"LocalAppData");
                    }
                }
            }
            if (useFallback)
            {
                if (!fallback.empty() && _wcsicmp(fallback.c_str(), parent.c_str()))
                {
                    Trace(L"Jade protected profile fallback", err, fallback + L"\\User Data");
                    err = LockProfile(fallback, profile, lock, provision, legacy, true, false);
                }
            }
        }
        else
        {
            // XP and Server 2003 have no LocalAppDataLow.
            const Wide parent = ProfileParent();
            if (parent.empty()) return ERROR_PATH_NOT_FOUND;
            err = LockProfile(parent, profile, lock, provision, legacy, false, false);
        }
        if (legacy && provision)
            Trace(L"Jade profile create/label failed", provision, profile);
        else if (legacy && !err)
            Trace(JadeOS().major >= 6 ? L"Jade profile ready, Low label OK" :
                L"Jade profile ready, label N/A", 0, profile);
        return err;
    }

    // All tabs of one InPrivate session share a profile, like in IE itself. The
    // session is the frame process, whose start time rules out a reused number.
    Wide PrivateSessionFolder(IWebBrowser2* browser, HWND view)
    {
        SHANDLE_PTR handle = 0;
        HWND frame = NULL;
        if (browser && SUCCEEDED(browser->get_HWND(&handle))) frame = reinterpret_cast<HWND>(handle);
        if (!frame) frame = ::GetAncestor(view, GA_ROOT);
        DWORD pid = 0;
        if (frame) GetWindowThreadProcessId(frame, &pid);
        // Without a frame this tab stays on its own.
        if (!pid) return L"InPrivate-" + NewTicket();
        FILETIME created = {}, ignored;
        const auto openProcess = reinterpret_cast<decltype(&::OpenProcess)>(
            GetProcAddress(GetModuleHandleW(L"kernel32.dll"), "OpenProcess"));
        // 0x1000 is PROCESS_QUERY_LIMITED_INFORMATION, which Vista allows from a
        // Protected Mode tab to its frame.
        Handle process(openProcess ? openProcess(JadeOS().major >= 6 ? 0x1000 : PROCESS_QUERY_INFORMATION, FALSE, pid) : NULL);
        if (process.valid()) GetProcessTimes(process.get(), &created, &ignored, &ignored, &ignored);
        wchar_t name[48];
        swprintf_s(name, _countof(name), L"InPrivate-%08lX-%08lX%08lX", pid, created.dwHighDateTime, created.dwLowDateTime);
        return name;
    }

    // Never falls back to the ordinary profile. A failure keeps the page closed.
    DWORD LockPrivateProfile(const Wide& folder, Wide& profile, Handle& lock, bool legacy, bool restricted)
    {
        const Wide parent = restricted ? ProtectedProfileParent() : ProfileParent();
        if (!JadeOS().identityKnown || parent.empty()) return ERROR_PATH_NOT_FOUND;
        DWORD provision = ERROR_SUCCESS;
        return LockProfile(parent, profile, lock, provision, legacy, restricted, false, folder.c_str());
    }

    Wide Quote(const Wide& value)
    {
        Wide quoted = L"\"";
        size_t slashes = 0;
        for (size_t i = 0; i < value.size(); ++i)
        {
            wchar_t ch = value[i];
            if (ch == L'\\')
            {
                ++slashes;
                continue;
            }
            quoted.append(ch == L'"' ? 2 * slashes + 1 : slashes, L'\\');
            slashes = 0;
            quoted += ch;
        }
        quoted.append(2 * slashes, L'\\');
        return quoted + L"\"";
    }

    bool StartProcess(const Wide& exe, const Wide& command, const Wide& directory,
        DWORD flags, PROCESS_INFORMATION& pi, const Wide& standardLog = Wide())
    {
        // Apply the same startup visibility to the extended and XP paths.
        flags |= CREATE_NO_WINDOW;
        STARTUPINFOW options = {};
        options.cb = sizeof(options);
        options.dwFlags = STARTF_USESHOWWINDOW;
        options.wShowWindow = SW_HIDE;
        // Vista and later can inherit a closed list of handles. On NT 5.x,
        // keep Chromium's --log-file logging without inheriting IE handles.
        if (!standardLog.empty())
        {
            HMODULE kernel = GetModuleHandleW(L"kernel32.dll");
            using InitList = BOOL (WINAPI*)(void*, DWORD, DWORD, SIZE_T*);
            using UpdateList = BOOL (WINAPI*)(void*, DWORD, DWORD_PTR, void*, SIZE_T, void*, SIZE_T*);
            using DeleteList = void (WINAPI*)(void*);
            const auto init = reinterpret_cast<InitList>(GetProcAddress(kernel, "InitializeProcThreadAttributeList"));
            const auto update = reinterpret_cast<UpdateList>(GetProcAddress(kernel, "UpdateProcThreadAttribute"));
            const auto destroy = reinterpret_cast<DeleteList>(GetProcAddress(kernel, "DeleteProcThreadAttributeList"));
            if (init && update && destroy)
            {
                SECURITY_ATTRIBUTES inherit = {sizeof(inherit), NULL, TRUE};
                Handle log(CreateFileW(standardLog.c_str(), FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE,
                    &inherit, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL));
                Handle input(CreateFileW(L"NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                    &inherit, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL));
                SIZE_T bytes = 0;
                init(NULL, 1, 0, &bytes);
                std::vector<BYTE> storage(bytes);
                if (log.valid() && input.valid() && bytes && init(storage.data(), 1, 0, &bytes))
                {
                    struct ExtendedStartup
                    {
                        STARTUPINFOW options;
                        void* attributes;
                    } startup = {};
                    startup.options = options;
                    startup.options.cb = sizeof(startup);
                    startup.options.dwFlags |= STARTF_USESTDHANDLES;
                    startup.options.hStdInput = input.get();
                    startup.options.hStdOutput = startup.options.hStdError = log.get();
                    startup.attributes = storage.data();
                    const DWORD_PTR handleList = 0x00020002; // PROC_THREAD_ATTRIBUTE_HANDLE_LIST
                    HANDLE handles[] = {input.get(), log.get()};
                    if (update(startup.attributes, 0, handleList, handles, sizeof(handles), NULL, NULL))
                    {
                        std::vector<wchar_t> args(command.c_str(), command.c_str() + command.size() + 1);
                        const BOOL started = CreateProcessW(exe.c_str(), args.data(), NULL, NULL, TRUE,
                            flags | 0x00080000, NULL, directory.c_str(), &startup.options, &pi);
                        const DWORD error = GetLastError();
                        destroy(startup.attributes);
                        if (started) return true;
                        Trace(L"Vega launch with standard handle list failed", error);
                    }
                    else
                        destroy(startup.attributes);
                }
            }
        }
        std::vector<wchar_t> args(command.c_str(), command.c_str() + command.size() + 1);
        return CreateProcessW(exe.c_str(), &args[0], NULL, NULL, FALSE, flags,
            NULL, directory.c_str(), &options, &pi) != FALSE;
    }

    typedef BOOL (WINAPI* PipeClientProcessId)(HANDLE, PULONG);

    PipeClientProcessId GetPipeClientProcessIdFunction()
    {
        return reinterpret_cast<PipeClientProcessId>(
            GetProcAddress(GetModuleHandleW(L"kernel32.dll"), "GetNamedPipeClientProcessId"));
    }

    HANDLE CreateShellPipe(const Wide& path)
    {
        class PipeSecurity
        {
        public:
            PipeSecurity() : label_(NULL)
            {
                ZeroMemory(&descriptor_, sizeof(descriptor_));
                ZeroMemory(&attributes_, sizeof(attributes_));
            }
            ~PipeSecurity()
            {
                if (label_) LocalFree(label_);
            }

            SECURITY_ATTRIBUTES* Init()
            {
                HANDLE rawToken = NULL;
                if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &rawToken))
                    return NULL;
                Handle token(rawToken);

                DWORD userSize = 0;
                GetTokenInformation(token.get(), TokenUser, NULL, 0, &userSize);
                if (!userSize)
                    return NULL;
                userInfo_.resize(userSize);
                if (!GetTokenInformation(token.get(), TokenUser, &userInfo_[0], userSize, &userSize))
                    return NULL;
                PSID user = reinterpret_cast<TOKEN_USER*>(&userInfo_[0])->User.Sid;

                SID_IDENTIFIER_AUTHORITY ntAuthority = SECURITY_NT_AUTHORITY;
                ZeroMemory(&systemSid_, sizeof(systemSid_));
                if (!InitializeSid(&systemSid_, &ntAuthority, 1))
                    return NULL;
                *GetSidSubAuthority(&systemSid_, 0) = SECURITY_LOCAL_SYSTEM_RID;

                const DWORD aclSize = sizeof(ACL) + 2 * (sizeof(ACCESS_ALLOWED_ACE) - sizeof(DWORD)) +
                    GetLengthSid(user) + GetLengthSid(&systemSid_) + JadeOS().aceBytes();
                dacl_.resize(aclSize);
                PACL acl = reinterpret_cast<PACL>(&dacl_[0]);
                if (!InitializeAcl(acl, aclSize, ACL_REVISION) ||
                    !AddAccessAllowedAce(acl, ACL_REVISION, GENERIC_ALL, &systemSid_) ||
                    !AddAccessAllowedAce(acl, ACL_REVISION, GENERIC_ALL, user) ||
                    !JadeOS().grant(acl, FILE_GENERIC_READ | FILE_GENERIC_WRITE) ||
                    !InitializeSecurityDescriptor(&descriptor_, SECURITY_DESCRIPTOR_REVISION) ||
                    !SetSecurityDescriptorDacl(&descriptor_, TRUE, acl, FALSE))
                    return NULL;

                // NT 5.x uses the same private DACL without a mandatory label.
                OSVERSIONINFOW os = {sizeof(os)};
                if (!GetVersionExW(&os)) return NULL;
                if (os.dwMajorVersion >= 6)
                {
                    typedef BOOL (WINAPI* ConvertDescriptorFn)(LPCWSTR, DWORD, PSECURITY_DESCRIPTOR*, PULONG);
                    const auto convert = reinterpret_cast<ConvertDescriptorFn>(GetProcAddress(
                        GetModuleHandleW(L"advapi32.dll"), "ConvertStringSecurityDescriptorToSecurityDescriptorW"));
                    BOOL present = FALSE, defaulted = FALSE;
                    PACL mandatory = NULL;
                    if (!convert || !convert(L"S:(ML;;NW;;;LW)", 1, &label_, NULL) ||
                        !GetSecurityDescriptorSacl(label_, &present, &mandatory, &defaulted) ||
                        !present || !SetSecurityDescriptorSacl(&descriptor_, TRUE, mandatory, FALSE))
                        return NULL;
                }

                attributes_.nLength = sizeof(attributes_);
                attributes_.lpSecurityDescriptor = &descriptor_;
                attributes_.bInheritHandle = FALSE;
                return &attributes_;
            }

        private:
            PSECURITY_DESCRIPTOR label_;
            SECURITY_DESCRIPTOR descriptor_;
            SECURITY_ATTRIBUTES attributes_;
            SID systemSid_;
            std::vector<BYTE> userInfo_;
            std::vector<BYTE> dacl_;
        };

        PipeSecurity security;
        SECURITY_ATTRIBUTES* sa = security.Init();
        if (!sa)
        {
            SetLastError(ERROR_INVALID_SECURITY_DESCR);
            return INVALID_HANDLE_VALUE;
        }
        const DWORD remoteMode = GetPipeClientProcessIdFunction() ? 0x00000008 : 0;
        return CreateNamedPipeW(path.c_str(), PIPE_ACCESS_DUPLEX | FILE_FLAG_FIRST_PIPE_INSTANCE,
            PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_NOWAIT | remoteMode,
            1, kBridgeLimit, kBridgeLimit, 0, sa);
    }

    void AllowCrossIntegrityMessages(HWND hwnd)
    {
        typedef BOOL (WINAPI* ChangeFilterExFn)(HWND, UINT, DWORD, void*);
        typedef BOOL (WINAPI* ChangeFilterFn)(UINT, DWORD);
        const HMODULE user32 = GetModuleHandleW(L"user32.dll");
        if (!user32)
            return;
        const ChangeFilterExFn changeEx = reinterpret_cast<ChangeFilterExFn>(
            GetProcAddress(user32, "ChangeWindowMessageFilterEx"));
        const ChangeFilterFn changeGlobal = reinterpret_cast<ChangeFilterFn>(
            GetProcAddress(user32, "ChangeWindowMessageFilter"));
        if (!changeEx && !changeGlobal)
            return;

        const UINT allowedMessages[] = {
            WM_COPYDATA,
            WM_APPCOMMAND,
            WM_APP + 35,
            WM_APP + 37
        };
        for (size_t i = 0; i < _countof(allowedMessages); ++i)
        {
            if (changeEx && hwnd)
                changeEx(hwnd, allowedMessages[i], 1 /* MSGFLT_ALLOW */, NULL);
            else if (changeGlobal)
                changeGlobal(allowedMessages[i], 1 /* MSGFLT_ADD */);
        }
    }

}

#include "GpuChoice.inl"

namespace
{
    // What the Diagnostics page shows. Tabs on several threads write it.
    CComAutoCriticalSection reportLock;
    JadeHostReport report;
    volatile LONG reportRequest = 0;    // Counts the questions of the pages.
    volatile LONG reportWanted = 0;
    std::map<DWORD, LONG> reportAsked;  // The last question sent to each Vega.

    void NoteFlush(JadeFlushState::Result result, DWORD elapsed)
    {
        CComCritSecLock<CComAutoCriticalSection> lock(reportLock);
        report.flush.result = result;
        report.flush.elapsed = elapsed;
        GetLocalTime(&report.flush.when);
    }

    bool IsVegaWidget(HWND window)
    {
        wchar_t name[64];
        if (!GetClassNameW(window, name, _countof(name))) return false;
        const wchar_t prefix[] = L"Chrome_WidgetWin_";
        const wchar_t* suffix = name + _countof(prefix) - 1;
        return wcsncmp(name, prefix, _countof(prefix) - 1) == 0 &&
            *suffix && suffix[wcsspn(suffix, L"0123456789")] == L'\0';
    }

    bool IsConsoleWindow(HWND window)
    {
        wchar_t name[32];
        return GetClassNameW(window, name, _countof(name)) && wcscmp(name, L"ConsoleWindowClass") == 0;
    }

    bool HasDirectWrite(const Wide& executable, const Wide& directory)
    {
        const wchar_t dll[] = L"\\dwrite.dll";
        const bool modern = JadeOS().modern();
        if (!modern && PackagedFileExists(directory + dll)) return true;

        auto getSystemDirectory = &GetSystemDirectoryW;
#ifdef _WIN64
        // Match the system directory to the selected executable, including WOW64.
        DWORD binaryType = 0;
        if (!GetBinaryTypeW(executable.c_str(), &binaryType)) return modern && PackagedFileExists(directory + dll);
        if (binaryType == SCS_32BIT_BINARY)
            getSystemDirectory = &GetSystemWow64DirectoryW;
#else
        // A 32-bit host's System32 file probe follows WOW64 redirection.
        UNREFERENCED_PARAMETER(executable);
#endif
        wchar_t system[MAX_PATH];
        const UINT length = getSystemDirectory(system, _countof(system));
        if (length && length < _countof(system) && PackagedFileExists(Wide(system, length) + dll))
            return true;
        return modern && PackagedFileExists(directory + dll);
    }

    LONG_PTR VegaEmbeddedExStyle(LONG_PTR style)
    {
        return (style & ~(WS_EX_APPWINDOW | WS_EX_WINDOWEDGE | WS_EX_CLIENTEDGE |
                          WS_EX_DLGMODALFRAME | WS_EX_STATICEDGE)) | WS_EX_TOOLWINDOW;
    }

    struct WindowSearch { DWORD pid; HWND window; ULONGLONG area; };

    BOOL CALLBACK FindContentShell(HWND window, LPARAM arg)
    {
        WindowSearch& search = *reinterpret_cast<WindowSearch*>(arg);
        DWORD pid = 0;
        GetWindowThreadProcessId(window, &pid);
        RECT rect = {0};
        // The page has a window of its own inside Vega's. In a small pop-up it can
        // be the larger one, and Chromium destroys it when another page loads.
        if (pid != search.pid || !IsVegaWidget(window) ||
            ::GetPropW(window, L"Jade.DevToolsWindow") ||
            !(GetWindowLongPtrW(window, GWL_STYLE) & WS_VISIBLE) ||
            GetWindow(window, GW_OWNER) ||
            !GetWindowRect(window, &rect) || rect.right <= rect.left || rect.bottom <= rect.top)
            return TRUE;
        const ULONGLONG area = static_cast<ULONGLONG>(rect.right - rect.left) * (rect.bottom - rect.top);
        if (area > search.area)
        {
            search.window = window;
            search.area = area;
        }
        return TRUE;
    }

    bool ChangeStyle(HWND target, LONG_PTR style, int index = GWL_STYLE)
    {
        SetLastError(ERROR_SUCCESS);
        return SetWindowLongPtrW(target, index, style) != 0 || GetLastError() == ERROR_SUCCESS;
    }

    bool SameUrl(const Wide& a, const Wide& b)
    {
        if (a.empty() || b.empty()) return false;
        return UrlCompareW(a.c_str(), b.c_str(), TRUE) == 0;
    }

    void LogDiagnostic(const void* self, const wchar_t* event, DWORD status = 0, const Wide& details = Wide())
    {
        wchar_t prefix[48];
        swprintf_s(prefix, _countof(prefix), L"[this=0x%p] ", self);
        Trace((Wide(prefix) + event).c_str(), status, details);
    }

    Wide DescribeWindow(HWND window)
    {
        DWORD pid = 0;
        wchar_t name[128] = {};
        if (window)
        {
            GetWindowThreadProcessId(window, &pid);
            GetClassNameW(window, name, _countof(name));
        }
        wchar_t fields[192];
        swprintf_s(fields, _countof(fields), L"%p class=%s pid=%lu",
            static_cast<void*>(window), name[0] ? name : L"(none)", pid);
        return Wide(fields);
    }

    void LogFocus(const void* self, const wchar_t* event, DWORD status = 0, const Wide& details = Wide())
    {
        const DWORD originalError = GetLastError();
        const Wide focus = L"focus=" + DescribeWindow(RealFocus());
        LogDiagnostic(self, event, status, details.empty() ? focus : focus + L" " + details);
        SetLastError(originalError);
    }

    bool CheckForeground(const void* self, HWND host, WPARAM request)
    {
        const HWND foreground = GetForegroundWindow();
        const HWND root = GetAncestor(host, GA_ROOT);
        const bool related = InWindowTree(host, foreground) || InWindowTree(foreground, host);
        LogDiagnostic(self, L"ActivateBrowserInput foreground check", static_cast<DWORD>(request),
            L"foreground=" + DescribeWindow(foreground) + L" root=" + DescribeWindow(root) +
            (related ? L" related=yes" : L" related=no"));
        return related;
    }

    bool IsOtherProcessEdit(HWND window)
    {
        DWORD pid = 0;
        wchar_t name[16] = {};
        return window && GetWindowThreadProcessId(window, &pid) && pid != GetCurrentProcessId() &&
            GetClassNameW(window, name, _countof(name)) && _wcsicmp(name, L"Edit") == 0;
    }

    // A reused address Edit HWND alone cannot distinguish Enter from later typing.
    struct AddressInput { const FrameControl* owner; DWORD tick; };
    std::map<DWORD, AddressInput> addressInputs;

    DWORD LastInputTick()
    {
        const auto query = reinterpret_cast<decltype(&::GetLastInputInfo)>(
            GetProcAddress(GetModuleHandleW(L"user32.dll"), "GetLastInputInfo"));
        LASTINPUTINFO info = {sizeof(info)};
        return query && query(&info) ? info.dwTime : 0;
    }

    bool AddressUnchanged(const FrameControl* owner)
    {
        const DWORD tick = LastInputTick();
        CComCritSecLock<CComAutoCriticalSection> lock(docObjectCallsLock);
        const auto it = addressInputs.find(GetCurrentThreadId());
        return tick && it != addressInputs.end() && it->second.owner == owner &&
            it->second.tick == tick;
    }

    bool CanRestoreNavigationFocus(HWND recorded, HWND current, HWND host)
    {
        if (!recorded) return false;
        if (recorded == current && !IsFindControl(recorded))
        {
            if (IsOtherProcessEdit(recorded)) return true;
            // IE8 can host the address combo and the document in one process.
            wchar_t name[64] = {};
            if (IeHostMajorVersion() == 8 && host &&
                ::GetAncestor(recorded, GA_ROOT) == ::GetAncestor(host, GA_ROOT) &&
                ::GetClassNameW(recorded, name, _countof(name)) && !_wcsicmp(name, L"Edit"))
            {
                for (HWND parent = ::GetParent(recorded); parent; parent = ::GetParent(parent))
                {
                    if (::GetClassNameW(parent, name, _countof(name)) &&
                        (!_wcsicmp(name, L"Address Band Root") || !_wcsicmp(name, L"AddressEditBox")))
                        return true;
                    if (parent == ::GetAncestor(host, GA_ROOT)) break;
                }
            }
        }
        return !::IsWindow(recorded) && (!current || (host && ::IsChild(current, host)));
    }

    bool IsRelayNonTextKey(WPARAM key)
    {
        if (key >= VK_F1 && key <= VK_F24) return true;
        switch (key)
        {
        case VK_RETURN: case VK_BACK: case VK_TAB: case VK_ESCAPE:
        case VK_LEFT: case VK_RIGHT: case VK_UP: case VK_DOWN:
        case VK_HOME: case VK_END: case VK_PRIOR: case VK_NEXT: case VK_DELETE:
            return true;
        default:
            return false;
        }
    }

    enum RelayKeyState { kRelayKeyUp, kRelayRawKey, kRelayTextKey };

    void LogHistory(const void* self, const wchar_t* event, const Wide& id, int index,
        const Wide& url, const Wide& bindUrl, DWORD status = 0)
    {
        wchar_t details[64];
        swprintf_s(details, _countof(details), L"index=%d differsFromBind=%s", index,
            bindUrl.empty() ? L"unknown" : (url == bindUrl ? L"no" : L"yes"));
        LogDiagnostic(self, event, status, Wide(details) + L" session=" + id +
            L" url=" + url + L" bindUrl=" + bindUrl);
    }

    void LogIntegrityLevel(const wchar_t* event, HANDLE process, const Wide& session)
    {
        HANDLE rawToken = NULL;
        if (!OpenProcessToken(process, TOKEN_QUERY, &rawToken))
        {
            Trace(event, GetLastError(), L"session=" + session + L" integrity=unavailable");
            return;
        }
        Handle token(rawToken);
        // Vista's TokenIntegrityLevel is 25. XP rejects this information class.
        const TOKEN_INFORMATION_CLASS integrityClass = static_cast<TOKEN_INFORMATION_CLASS>(25);
        DWORD bytes = 0;
        GetTokenInformation(token.get(), integrityClass, NULL, 0, &bytes);
        const DWORD sizeError = GetLastError();
        if (bytes < sizeof(SID_AND_ATTRIBUTES))
        {
            Trace(event, sizeError, L"session=" + session + L" integrity=unavailable");
            return;
        }
        std::vector<BYTE> label(bytes);
        if (!GetTokenInformation(token.get(), integrityClass, label.data(), bytes, &bytes))
        {
            Trace(event, GetLastError(), L"session=" + session + L" integrity=unavailable");
            return;
        }
        const PSID sid = reinterpret_cast<const SID_AND_ATTRIBUTES*>(label.data())->Sid;
        const UCHAR count = sid && IsValidSid(sid) ? *GetSidSubAuthorityCount(sid) : 0;
        if (!count)
        {
            Trace(event, ERROR_INVALID_SID, L"session=" + session + L" integrity=unavailable");
            return;
        }
        Trace(event, *GetSidSubAuthority(sid, count - 1), L"session=" + session + L" status=integrity RID");
    }

    HRESULT LogResult(const void* self, const wchar_t* event, HRESULT hr, const Wide& details = Wide())
    {
        LogDiagnostic(self, event, static_cast<DWORD>(hr), details);
        return hr;
    }

#if MODERNIE_TRACE_VIEW_CALLS
    void LogClientSiteClearStack(const void* self)
    {
        typedef USHORT (WINAPI* CaptureStackFn)(ULONG, ULONG, PVOID*, PULONG);
        const HMODULE ntdll = GetModuleHandleW(L"ntdll.dll");
        const CaptureStackFn capture = reinterpret_cast<CaptureStackFn>(
            reinterpret_cast<void*>(ntdll ? GetProcAddress(ntdll, "RtlCaptureStackBackTrace") : NULL));
        if (!capture) return;

        void* frames[16];
        const USHORT count = capture(1, _countof(frames), frames, NULL);
        for (USHORT i = 0; i < count; ++i)
        {
            MEMORY_BASIC_INFORMATION memory = {};
            wchar_t path[MAX_PATH];
            const bool hasModule = VirtualQuery(frames[i], &memory, sizeof(memory)) != 0 &&
                memory.Type == MEM_IMAGE;
            const DWORD len = hasModule ?
                GetModuleFileNameW(static_cast<HMODULE>(memory.AllocationBase), path, _countof(path)) : 0;
            const wchar_t* name = len && len < _countof(path) ? wcsrchr(path, L'\\') : NULL;
            const ULONG_PTR offset = reinterpret_cast<ULONG_PTR>(frames[i]) -
                reinterpret_cast<ULONG_PTR>(hasModule ? memory.AllocationBase : NULL);
            wchar_t location[MAX_PATH + 32];
            swprintf_s(location, _countof(location), L"%s+0x%Ix",
                name ? name + 1 : (len && len < _countof(path) ? path : L"<unknown>"), offset);
            LogDiagnostic(self, L"DocObject SetClientSite(NULL) stack", i, location);
        }
    }

#endif

    HWND FindTabAncestor(HWND start, IWebBrowser2* browser)
    {
        for (HWND cur = start; cur; cur = GetParent(cur))
        {
            wchar_t cls[64] = {0};
            if (GetClassNameW(cur, cls, _countof(cls)) && _wcsicmp(cls, L"TabWindowClass") == 0)
                return cur;
        }
        if (start)
        {
            HWND root = GetAncestor(start, GA_ROOT);
            if (root) return root;
        }
        if (browser)
        {
            SHANDLE_PTR handle = 0;
            if (SUCCEEDED(browser->get_HWND(&handle)) && handle)
                return reinterpret_cast<HWND>(handle);
        }
        return NULL;
    }

    CComAutoCriticalSection g_sessionsLock;
    std::map<HWND, TabSession*> g_tabSessions;
}

Wide JadeChromiumLabel(const char* key);

static void PlayInformationBarSound()
{
    HKEY key = NULL;
    if (::RegOpenKeyExW(HKEY_CURRENT_USER,
            L"AppEvents\\Schemes\\Apps\\Explorer\\WindowsInformationBar\\.Current",
            0, KEY_QUERY_VALUE, &key) != ERROR_SUCCESS)
        return;
    wchar_t entry[32768] = {};
    DWORD bytes = sizeof(entry), type = 0;
    const LONG status = ::RegQueryValueExW(key, NULL, NULL, &type,
        reinterpret_cast<BYTE*>(entry), &bytes);
    ::RegCloseKey(key);
    if (status != ERROR_SUCCESS || (type != REG_SZ && type != REG_EXPAND_SZ) ||
        bytes < sizeof(wchar_t) || bytes % sizeof(wchar_t) ||
        bytes > sizeof(entry) || entry[bytes / sizeof(wchar_t) - 1] || !entry[0])
        return;
    wchar_t path[32768];
    const DWORD needed = ::ExpandEnvironmentStringsW(entry, path, _countof(path));
    if (needed && needed <= _countof(path) && path[0])
        ::PlaySoundW(path, NULL, SND_FILENAME | SND_ASYNC | SND_NODEFAULT);
}

// IE owns the process activation context. Select Jade's DLL manifest only
// while registering and creating the bar controls on this thread.
class JadeControlStyles final
{
public:
    JadeControlStyles()
    {
        const auto kernel = GetModuleHandleW(L"kernel32.dll");
        const auto create = reinterpret_cast<decltype(&CreateActCtxW)>(
            GetProcAddress(kernel, "CreateActCtxW"));
        const auto activate = reinterpret_cast<decltype(&ActivateActCtx)>(
            GetProcAddress(kernel, "ActivateActCtx"));
        deactivate_ = reinterpret_cast<decltype(deactivate_)>(
            GetProcAddress(kernel, "DeactivateActCtx"));
        release_ = reinterpret_cast<decltype(release_)>(
            GetProcAddress(kernel, "ReleaseActCtx"));
        if (!create || !activate || !deactivate_ || !release_) return;

        ACTCTXW context = {sizeof(context)};
        context.dwFlags = ACTCTX_FLAG_HMODULE_VALID | ACTCTX_FLAG_RESOURCE_NAME_VALID;
        context.hModule = _AtlBaseModule.GetModuleInstance();
        context.lpResourceName = MAKEINTRESOURCEW(2); // DLL isolation-aware manifest.
        context_ = create(&context);
        if (context_ == INVALID_HANDLE_VALUE || !activate(context_, &cookie_)) return;
        active_ = true;

        controls_ = LoadLibraryW(L"comctl32.dll");
        if (!controls_) return;
        const auto init = reinterpret_cast<decltype(&InitCommonControlsEx)>(
            GetProcAddress(controls_, "InitCommonControlsEx"));
        INITCOMMONCONTROLSEX classes = {sizeof(classes), ICC_STANDARD_CLASSES | ICC_BAR_CLASSES};
        if (init) init(&classes);
    }

    ~JadeControlStyles()
    {
        if (controls_) FreeLibrary(controls_);
        if (active_) deactivate_(0, cookie_);
        if (context_ != INVALID_HANDLE_VALUE) release_(context_);
    }

    JadeControlStyles(const JadeControlStyles&) = delete;
    JadeControlStyles& operator=(const JadeControlStyles&) = delete;

private:
    decltype(&DeactivateActCtx) deactivate_ = NULL;
    decltype(&ReleaseActCtx) release_ = NULL;
    HANDLE context_ = INVALID_HANDLE_VALUE;
    HMODULE controls_ = NULL;
    ULONG_PTR cookie_ = 0;
    bool active_ = false;
};

// Jade's own wording, or Chromium's in the languages Jade does not cover.
static Wide PopupText(const wchar_t* text, const char* key)
{
    const Wide own = JadeUiText(text);
    if (own != text || HasPrefix(UserUiCulture(), L"en")) return own;
    const Wide label = JadeChromiumLabel(key);
    return label.empty() ? own : label;
}

class JadeMediaBar : public CWindowImpl<JadeMediaBar>
{
public:
    using Reply = std::function<void(JadeMediaBar&)>;
    static const UINT kReply = WM_APP + 38;
    DECLARE_WND_CLASS(L"Jade.MediaBar")
    BEGIN_MSG_MAP(JadeMediaBar)
        MESSAGE_HANDLER(WM_SIZE, OnSize)
        MESSAGE_HANDLER(WM_ERASEBKGND, OnErase)
        MESSAGE_HANDLER(WM_CTLCOLORSTATIC, OnColor)
        MESSAGE_HANDLER(WM_MOUSEACTIVATE, OnMouseActivate)
        MESSAGE_HANDLER(WM_COMMAND, OnCommand)
        MESSAGE_HANDLER(kReply, OnReply)
    END_MSG_MAP()

    std::string token, response;
    bool live = false;
    int height = 0;

    ~JadeMediaBar() { Close(); }
    bool IsOpen() const { return m_hWnd && !token.empty(); }
    void Close()
    {
        reply_ = nullptr;
        if (m_hWnd) DestroyWindow();
        if (font_) DeleteObject(font_);
        if (background_) DeleteObject(background_);
        font_ = NULL;
        background_ = NULL;
        label_ = allow_ = block_ = choices_ = icon_ = never_ = NULL;
        owners_.clear();
        token.clear();
        response.clear();
        height = 0;
        live = false;
        widest_ = 0;
        popup_ = false;
    }

    bool Open(HWND parent, const std::string& id, const std::string& kind,
              const Wide& origin, bool active, Reply reply)
    {
        Close();
        reply_ = std::move(reply);
        live = active;
        token = id;
        const bool display = kind == "Screen" || kind == "Window";
        const bool password = kind == "Password", repost = kind == "Repost";
        const bool popup = kind == "Popup";
        const auto label = kind == "LocationApprox" ? "Location" :
            password ? "SavePassword" : kind.c_str();
        Wide prompt = active ? origin : JadeChromiumLabel(display ? "Screen" : label);
        if (!active && kind == "Midi")
            prompt = JadeUiText(L"%ORIGIN% wants to access MIDI devices.");
        if (popup)
        {
            prompt = PopupText(L"%ORIGIN% wants to open a pop-up window.", "PopupBlocked");
            if (prompt.find(L"%ORIGIN%") == Wide::npos) prompt = L"%ORIGIN%: " + prompt;
        }
        if (repost && prompt.empty()) return false;
        if (!active && !repost)
        {
            const size_t pos = prompt.find(L"%ORIGIN%");
            if (pos == Wide::npos) return false;
            prompt.replace(pos, 8, origin);
        }
        HIGHCONTRASTW hc = { sizeof(hc), 0, NULL };
        const bool high = SystemParametersInfoW(SPI_GETHIGHCONTRAST, sizeof(hc), &hc, 0) &&
                          (hc.dwFlags & HCF_HIGHCONTRASTON);
        background_ = CreateSolidBrush(high ? GetSysColor(COLOR_WINDOW) : RGB(255,255,225));
        foreground_ = high ? GetSysColor(COLOR_WINDOWTEXT) : RGB(0,0,0);
        HDC dc = ::GetDC(parent);
        const int dpi = dc ? GetDeviceCaps(dc, LOGPIXELSY) : 96;
        if (dc) ::ReleaseDC(parent, dc);
        unit_ = (std::max)(16, MulDiv(18, dpi, 96));
        font_ = CreateFontW(-MulDiv(9, dpi, 72), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
            DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, DEFAULT_QUALITY,
            DEFAULT_PITCH, LOBYTE(LOWORD(GetVersion())) >= 6 ? L"Segoe UI" : L"Tahoma");
        const JadeControlStyles styles;
        RECT rect = {};
        if (!background_ || !Create(parent, rect, NULL, WS_CHILD | WS_CLIPCHILDREN |
                                    WS_CLIPSIBLINGS, WS_EX_CONTROLPARENT)) return false;
        icon_ = Add(L"STATIC", L"", SS_ICON | SS_CENTERIMAGE, 1);
        ::SendMessageW(icon_, STM_SETICON, reinterpret_cast<WPARAM>(
            ::LoadImageW(NULL, IDI_INFORMATION, IMAGE_ICON, 16, 16, LR_SHARED)), 0);
        label_ = Add(L"STATIC", prompt, SS_LEFT | SS_NOPREFIX, 2);
        block_ = Add(L"BUTTON", popup ? PopupText(L"Reject", "Block") :
                     JadeChromiumLabel(live ? "Stop" : password ? "NoThanks" :
                         repost ? "Cancel" : "Block"),
                     WS_TABSTOP | BS_PUSHBUTTON, 4);
        if (!live)
        {
            allow_ = Add(L"BUTTON", popup ? PopupText(L"Allow once", "AllowOnce") :
                         JadeChromiumLabel(password ? "Save" : repost ? "Continue" :
                             "Allow"), WS_TABSTOP | BS_PUSHBUTTON, 3);
            popup_ = popup;
            if (password || popup)
            {
                never_ = Add(L"BUTTON", popup ? PopupText(L"Always allow", "AllowAlways") :
                             JadeChromiumLabel("Never"), WS_TABSTOP | BS_PUSHBUTTON, 6);
                if (!never_) return false;
                if (popup) FitButtons();
            }
            if (display)
            {
                choices_ = Add(L"COMBOBOX", L"", CBS_DROPDOWNLIST | WS_VSCROLL | WS_TABSTOP, 5);
                if (!choices_) return false;
                if (kind == "Screen") AppendChoice(JadeChromiumLabel("EntireScreen"), NULL);
                ::EnumWindows(Collect, reinterpret_cast<LPARAM>(this));
                ::EnableWindow(allow_, FALSE);
            }
        }
        return label_ && block_ && (live || allow_);
    }
    void Layout(int width)
    {
        if (!m_hWnd) return;
        const int row = unit_ + 12;
        const int button = never_ ? (std::min)((std::max)(unit_ * 7, widest_), (std::max)(48, (width - 24) / 3)) :
            (std::min)(unit_ * 8, (std::max)(48, (width - 18) / 2));
        const int third = never_ ? button + 6 : 0;
        const int controls = (live ? button + 10 : 2 * button + 16) + third;
        const bool wrap = width - controls < unit_ * 22;
        const int textWidth = (std::max)(1, width - 36 - (wrap ? 0 : controls));
        wchar_t text[1024] = {};
        ::GetWindowTextW(label_, text, _countof(text));
        HDC dc = ::GetDC(m_hWnd);
        HGDIOBJ old = SelectObject(dc, font_);
        RECT bounds = {0,0,textWidth,0};
        DrawTextW(dc, text, -1, &bounds, DT_WORDBREAK | DT_CALCRECT | DT_NOPREFIX);
        SelectObject(dc, old);
        ::ReleaseDC(m_hWnd, dc);
        const int titleHeight = (std::max)(row, static_cast<int>(bounds.bottom) + 10);
        height = titleHeight + (wrap ? row : 0) + (choices_ ? row : 0) + 2;
        ::SetWindowPos(m_hWnd, HWND_TOP, 0, 0, width, height, SWP_SHOWWINDOW | SWP_NOACTIVATE);
        ::MoveWindow(icon_, 7, (titleHeight-16)/2, 16, 16, TRUE);
        ::MoveWindow(label_, 28, 5, textWidth, titleHeight-7, TRUE);
        const int y = wrap ? titleHeight : (titleHeight-row)/2;
        if (allow_) ::MoveWindow(allow_, width-controls, y+2, button, row-4, TRUE);
        // The refusal stays last: allow once, always allow, reject.
        ::MoveWindow(popup_ ? never_ : block_, width-button-6-third, y+2, button, row-4, TRUE);
        if (never_) ::MoveWindow(popup_ ? block_ : never_, width-button-6, y+2, button, row-4, TRUE);
        if (choices_) ::MoveWindow(choices_, 8, height-row, (std::max)(1,width-16), 10*row, TRUE);
    }
private:
    Reply reply_;
    HWND icon_ = NULL, label_ = NULL, allow_ = NULL, block_ = NULL, choices_ = NULL, never_ = NULL;
    std::map<HWND, DWORD> owners_;
    HFONT font_ = NULL;
    HBRUSH background_ = NULL;
    COLORREF foreground_ = 0;
    int unit_ = 18;
    int widest_ = 0;
    bool popup_ = false;

    void FitButtons()
    {
        HDC dc = ::GetDC(m_hWnd);
        HGDIOBJ old = SelectObject(dc, font_);
        for (HWND button : {allow_, never_, block_})
        {
            wchar_t text[128] = {};
            SIZE size = {};
            ::GetWindowTextW(button, text, _countof(text));
            ::GetTextExtentPoint32W(dc, text, static_cast<int>(wcslen(text)), &size);
            widest_ = (std::max)(widest_, static_cast<int>(size.cx) + unit_);
        }
        SelectObject(dc, old);
        ::ReleaseDC(m_hWnd, dc);
    }

    HWND Add(LPCWSTR type, const Wide& title, DWORD style, UINT id)
    {
        HWND child = ::CreateWindowExW(WS_EX_NOPARENTNOTIFY, type, title.c_str(),
            WS_CHILD | WS_VISIBLE | style,
            0,0,0,0,m_hWnd,reinterpret_cast<HMENU>(static_cast<UINT_PTR>(id)),
            _AtlBaseModule.GetModuleInstance(), NULL);
        if (child) ::SendMessageW(child, WM_SETFONT, reinterpret_cast<WPARAM>(font_), FALSE);
        return child;
    }
    void AppendChoice(const Wide& text, HWND window)
    {
        const LRESULT index = ::SendMessageW(choices_, CB_ADDSTRING, 0,
            reinterpret_cast<LPARAM>(text.c_str()));
        if (index < 0) return;
        DWORD pid = 0;
        if ((window && (!::GetWindowThreadProcessId(window, &pid) || !pid)) ||
            ::SendMessageW(choices_, CB_SETITEMDATA, index, reinterpret_cast<LPARAM>(window)) == CB_ERR)
        {
            ::SendMessageW(choices_, CB_DELETESTRING, index, 0);
            return;
        }
        if (window) owners_[window] = pid;
    }
    static BOOL CALLBACK Collect(HWND window, LPARAM context)
    {
        auto* bar = reinterpret_cast<JadeMediaBar*>(context);
        if (!::IsWindowVisible(window) || ::IsIconic(window) ||
            (::GetWindowLongPtrW(window, GWL_EXSTYLE) & WS_EX_TOOLWINDOW)) return TRUE;
        wchar_t title[256] = {};
        if (::GetWindowTextW(window, title, _countof(title))) bar->AppendChoice(title, window);
        return TRUE;
    }
    LRESULT OnSize(UINT, WPARAM, LPARAM, BOOL&) { return 0; }
    LRESULT OnErase(UINT, WPARAM w, LPARAM, BOOL&)
    {
        RECT client = {};
        GetClientRect(&client);
        ::FillRect(reinterpret_cast<HDC>(w), &client, background_);
        return 1;
    }
    LRESULT OnColor(UINT, WPARAM w, LPARAM, BOOL&)
    {
        SetBkMode(reinterpret_cast<HDC>(w), TRANSPARENT);
        SetTextColor(reinterpret_cast<HDC>(w), foreground_);
        return reinterpret_cast<LRESULT>(background_);
    }
    LRESULT OnMouseActivate(UINT, WPARAM, LPARAM, BOOL&)
    {
        // Do not let Jade.Control hand focus to Vega between button down and up.
        return MA_ACTIVATE;
    }
    LRESULT OnReply(UINT, WPARAM, LPARAM, BOOL&)
    {
        if (!reply_ || response.empty()) return 0;
        Reply reply = std::move(reply_);
        reply(*this);
        return 0;
    }
    void Submit(const std::string& action)
    {
        // Unwind the button notification before destroying its parent. The
        // reply belongs to this HWND and is discarded if the prompt is closed.
        response = action;
        if (!PostMessage(kReply))
        {
            Trace(L"Jade could not post media reply", GetLastError());
            response.clear();
        }
    }
    LRESULT OnCommand(UINT, WPARAM w, LPARAM l, BOOL&)
    {
        const HWND button = reinterpret_cast<HWND>(l);
        if (!button || !response.empty()) return 0;
        if (button == choices_ && HIWORD(w) == CBN_SELCHANGE)
        {
            ::EnableWindow(allow_, ::SendMessageW(choices_, CB_GETCURSEL, 0, 0) >= 0);
            return 0;
        }
        if (HIWORD(w) != BN_CLICKED || !::IsWindowEnabled(button)) return 0;
        if (button == never_ && LOWORD(w) == 6) Submit(popup_ ? "ALLOW" : "NEVER");
        else if (button == block_ && LOWORD(w) == 4) Submit(live ? "STOP" : "BLOCK");
        else if (button == allow_ && LOWORD(w) == 3 && !choices_) Submit(popup_ ? "ONCE" : "ALLOW");
        else if (button == allow_ && LOWORD(w) == 3)
        {
            const LRESULT index = ::SendMessageW(choices_, CB_GETCURSEL, 0, 0);
            if (index < 0) return 0;
            const LRESULT item = ::SendMessageW(choices_, CB_GETITEMDATA, index, 0);
            if (item == CB_ERR) return 0;
            if (!item) Submit("SCREEN");
            else
            {
                HWND window = reinterpret_cast<HWND>(item);
                DWORD pid = 0;
                const auto owner = owners_.find(window);
                if (owner == owners_.end() || !::GetWindowThreadProcessId(window, &pid) ||
                    owner->second != pid || !::IsWindowVisible(window) || ::IsIconic(window) ||
                    ::GetAncestor(window, GA_ROOT) != window)
                {
                    Submit("DISMISS");
                    return 0;
                }
                char handle[20];
                sprintf_s(handle, "WINDOW:%lX", HandleToULong(window));
                Submit(handle);
            }
        }
        return 0;
    }
};

#include "ScriptDialog.inl"

// Saved user names below a login field. Vega keeps the focus and the passwords.
// This window reports only the chosen row.
class JadeLoginList : public CWindowImpl<JadeLoginList>
{
public:
    using Choose = std::function<void(int)>; // -1 when the list closes unused.
    static const UINT kChoose = WM_APP + 39;
    DECLARE_WND_CLASS_EX(L"Jade.LoginList", CS_DROPSHADOW | CS_SAVEBITS, COLOR_WINDOW)
    BEGIN_MSG_MAP(JadeLoginList)
        MESSAGE_HANDLER(WM_MOUSEACTIVATE, OnMouseActivate)
        MESSAGE_HANDLER(WM_TIMER, OnTimer)
        MESSAGE_HANDLER(kChoose, OnChoose)
    ALT_MSG_MAP(1)
        MESSAGE_HANDLER(WM_MOUSEACTIVATE, OnMouseActivate)
        MESSAGE_HANDLER(WM_MOUSEMOVE, OnListMove)
        MESSAGE_HANDLER(WM_LBUTTONDOWN, OnListDown)
        MESSAGE_HANDLER(WM_LBUTTONDBLCLK, OnListDown)
        MESSAGE_HANDLER(WM_LBUTTONUP, OnListUp)
    END_MSG_MAP()

    JadeLoginList() : list_(this, 1) {}
    ~JadeLoginList() { Close(); }

    std::string token;

    void Close()
    {
        choose_ = nullptr;
        token.clear();
        if (list_.m_hWnd) list_.UnsubclassWindow();
        if (m_hWnd && ::IsWindow(m_hWnd)) DestroyWindow();
        if (font_) DeleteObject(font_);
        font_ = NULL;
    }

    bool Open(HWND view, const RECT& field, const std::string& id,
              const std::vector<Wide>& names, Choose choose)
    {
        Close();
        if (m_hWnd || !view || names.empty()) return false;
        MONITORINFO monitor = {sizeof(monitor)};
        if (!::GetMonitorInfoW(::MonitorFromRect(&field, MONITOR_DEFAULTTONEAREST), &monitor))
            return false;

        const JadeControlStyles styles; // Common Controls 6, or 5 without a manifest.
        RECT rect = {};
        const DWORD extended = WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE;
        if (!Create(view, rect, NULL, WS_POPUP | WS_CLIPCHILDREN, extended) &&
            !Create(NULL, rect, NULL, WS_POPUP | WS_CLIPCHILDREN, extended)) return false;
        const bool themed = Themed();
        const HWND list = ::CreateWindowExW(WS_EX_NOPARENTNOTIFY | (themed ? WS_EX_CLIENTEDGE : 0),
            L"LISTBOX", L"", WS_CHILD | WS_VISIBLE | WS_VSCROLL | (themed ? 0 : WS_BORDER) |
            LBS_NOINTEGRALHEIGHT | LBS_HASSTRINGS, 0, 0, 0, 0, m_hWnd, NULL,
            _AtlBaseModule.GetModuleInstance(), NULL);
        if (!list || !list_.SubclassWindow(list))
        {
            Close();
            return false;
        }
        LOGFONTW face = {};
        if (SystemParametersInfoW(SPI_GETICONTITLELOGFONT, sizeof(face), &face, 0))
            font_ = CreateFontIndirectW(&face);
        const HGDIOBJ font = font_ ? font_ : GetStockObject(DEFAULT_GUI_FONT);
        list_.SendMessage(WM_SETFONT, reinterpret_cast<WPARAM>(font), FALSE);

        HDC dc = list_.GetDC();
        const HGDIOBJ old = SelectObject(dc, font);
        TEXTMETRICW metrics = {};
        GetTextMetricsW(dc, &metrics);
        int widest = 0;
        for (const Wide& name : names)
        {
            SIZE size = {};
            GetTextExtentPoint32W(dc, name.c_str(), static_cast<int>(name.size()), &size);
            widest = (std::max)(widest, static_cast<int>(size.cx));
            list_.SendMessage(LB_ADDSTRING, 0, reinterpret_cast<LPARAM>(name.c_str()));
        }
        SelectObject(dc, old);
        list_.ReleaseDC(dc);
        const int row = metrics.tmHeight + 4;
        list_.SendMessage(LB_SETITEMHEIGHT, 0, row);

        const RECT& work = monitor.rcWork;
        RECT frame = {};
        ::AdjustWindowRectEx(&frame, themed ? 0 : WS_BORDER, FALSE, themed ? WS_EX_CLIENTEDGE : 0);
        const int edges = frame.bottom - frame.top;
        const int rows = (std::min)(static_cast<int>(names.size()), 8);
        const int scroll = names.size() > 8 ? ::GetSystemMetrics(SM_CXVSCROLL) : 0;
        const int width = (std::min)(static_cast<int>(work.right - work.left), (std::max)(
            static_cast<int>(field.right - field.left), widest + scroll + edges + 12));
        const int height = rows * row + edges;
        const int left = (std::max)(static_cast<int>(work.left),
            (std::min)(static_cast<int>(field.left), static_cast<int>(work.right) - width));
        const int top = field.bottom + height <= work.bottom ? field.bottom : field.top - height;
        list_.SetWindowPos(NULL, 0, 0, width, height, SWP_NOZORDER | SWP_NOACTIVATE);
        SetWindowPos(HWND_TOPMOST, left, top, width, height, SWP_NOACTIVATE | SWP_SHOWWINDOW);

        view_ = view;
        ::GetWindowRect(view, &viewRect_);
        foreground_ = ::GetForegroundWindow();
        ::GetCursorPos(&cursor_);
        token = id;
        choose_ = std::move(choose);
        SetTimer(1, 100);
        return true;
    }

    // Arrow keys and Enter reach Vega, which holds the focus.
    void Key(const std::string& key)
    {
        if (token.empty()) return;
        const int count = static_cast<int>(list_.SendMessage(LB_GETCOUNT));
        const int current = static_cast<int>(list_.SendMessage(LB_GETCURSEL));
        if (key == "ENTER") { if (current >= 0) Submit(current); }
        else if (key == "DOWN") list_.SendMessage(LB_SETCURSEL, (current + 1) % count);
        else if (key == "UP") list_.SendMessage(LB_SETCURSEL, current > 0 ? current - 1 : count - 1);
    }

private:
    CContainedWindowT<CWindow> list_;
    Choose choose_;
    HWND view_ = NULL, foreground_ = NULL;
    RECT viewRect_ = {};
    POINT cursor_ = {};
    HFONT font_ = NULL;

    static bool Themed()
    {
        // Windows Classic keeps the plain border of its own drop-down lists.
        const HMODULE theme = LoadLibraryW(L"uxtheme.dll");
        const auto active = theme ? reinterpret_cast<BOOL (WINAPI*)()>(
            GetProcAddress(theme, "IsThemeActive")) : NULL;
        const bool themed = active && active();
        if (theme) FreeLibrary(theme);
        return themed;
    }
    // Leave the message of a child or of this window before destroying either.
    void Submit(int row) { PostMessage(kChoose, static_cast<WPARAM>(row)); }
    LRESULT OnChoose(UINT, WPARAM row, LPARAM, BOOL&)
    {
        if (!choose_) return 0;
        const Choose choose = std::move(choose_);
        KillTimer(1);
        choose(static_cast<int>(row)); // The owner closes this window.
        return 0;
    }
    LRESULT OnMouseActivate(UINT, WPARAM, LPARAM, BOOL&) { return MA_NOACTIVATE; }
    LRESULT OnTimer(UINT, WPARAM, LPARAM, BOOL&)
    {
        RECT now = {}, own = {};
        POINT cursor = {};
        ::GetCursorPos(&cursor);
        GetWindowRect(&own);
        const bool pressed = ::GetAsyncKeyState(VK_LBUTTON) < 0 || ::GetAsyncKeyState(VK_RBUTTON) < 0;
        // Vega reports clicks in the page. The rest of IE's window is ours to watch.
        if (!::IsWindowVisible(view_) || !::GetWindowRect(view_, &now) || !::EqualRect(&now, &viewRect_) ||
            ::GetForegroundWindow() != foreground_ ||
            (pressed && !::PtInRect(&own, cursor) && !::PtInRect(&now, cursor))) Submit(-1);
        return 0;
    }
    int RowAt(LPARAM point) const
    {
        const LRESULT hit = ::SendMessageW(list_.m_hWnd, LB_ITEMFROMPOINT, 0, point);
        return HIWORD(hit) ? -1 : LOWORD(hit);
    }
    LRESULT OnListMove(UINT, WPARAM, LPARAM point, BOOL&)
    {
        // A window opening under a resting mouse also sends this message.
        POINT cursor = {};
        ::GetCursorPos(&cursor);
        const int row = RowAt(point);
        if ((cursor.x != cursor_.x || cursor.y != cursor_.y) && row >= 0 &&
            list_.SendMessage(LB_GETCURSEL) != row)
            list_.SendMessage(LB_SETCURSEL, row);
        return 0;
    }
    LRESULT OnListDown(UINT, WPARAM, LPARAM, BOOL&) { return 0; } // LISTBOX would take the focus.
    LRESULT OnListUp(UINT, WPARAM, LPARAM point, BOOL&)
    {
        const int row = RowAt(point);
        if (row >= 0) Submit(row);
        return 0;
    }
};

struct FindLabels {
  const wchar_t *find, *previous, *next, *close, *of;
};
FindLabels FindLanguage() {
  const Wide lang = UserUiCulture().substr(0, 2);
  if (lang == L"pl")
    return {L"Znajd\u017A", L"Poprzedni", L"Nast\u0119pny", L"Zamknij", L" z "};
  if (lang == L"de")
    return {L"Suchen", L"Zur\u00FCck", L"Weiter", L"Schlie\u00DFen", L" von "};
  if (lang == L"ru")
    return {L"\u041D\u0430\u0439\u0442\u0438", L"\u041D\u0430\u0437\u0430\u0434", L"\u0414\u0430\u043B\u0435\u0435", L"\u0417\u0430\u043A\u0440\u044B\u0442\u044C", L" \u0438\u0437 "};
  if (lang == L"it")
    return {L"Trova", L"Precedente", L"Successivo", L"Chiudi", L" di "};
  if (lang == L"en")
    return {L"Find", L"Previous", L"Next", L"Close", L" of "};
  return {L"Find", L"Previous", L"Next", L"Close", L" of "};
}

std::string FindQueryUtf8(const wchar_t* text) {
  if (!text || !*text) return std::string();
  const int size = static_cast<int>(wcslen(text));
  if (size <= 0 || size > 1024) return std::string();
  const int count = ::WideCharToMultiByte(CP_UTF8, 0, text, size, NULL, 0, NULL, NULL);
  if (count <= 0) return std::string();
  std::string bytes(static_cast<size_t>(count), '\0');
  if (!::WideCharToMultiByte(CP_UTF8, 0, text, size, &bytes[0], count, NULL, NULL))
    return std::string();
  return bytes;
}

class JadeFindBar final {
 public:
  enum class FindFocusState { Closed, Opening, Editing, PageRequested };
  std::function<void(const std::string&)> send;
  ~JadeFindBar() { Close(false); }
  bool BlocksRendererFocus() const {
    return focus_ == FindFocusState::Opening || focus_ == FindFocusState::Editing;
  }
  void NotePageRequested() {
    if (BlocksRendererFocus()) focus_ = FindFocusState::PageRequested;
  }
  void RequestEditFocus() {
    if (bar_ && edit_) ::PostMessageW(bar_, WM_APP + 2, generation_, 0);
  }
  void Close(bool notify = true) {
    focus_ = FindFocusState::Closed;
    ++generation_;
    if (!bar_) return;
    ::DestroyWindow(bar_);
    auto callback = send;
    send = {};
    if (notify && callback) callback("FIND_STOP");
  }
  bool Layout(int width, int top) {
    if (!bar_) return false;
    ::MoveWindow(bar_, 0, top, width, 34, TRUE);
    return true;
  }
  void Result(const Wide& value) {
    if (!count_) return;
    if (value.empty()) { ::SetWindowTextW(count_, L""); return; }
    size_t split = value.find(L'|');
    if (split == Wide::npos || value.size() > 21 ||
        value.find_first_not_of(L"0123456789|") != Wide::npos) return;
    const Wide label = value.substr(0, split) + labels_.of + value.substr(split+1);
    ::SetWindowTextW(count_, label.c_str());
  }
  bool Translate(MSG* msg) {
    if (!bar_ || !::IsChild(bar_, msg->hwnd)) return false;
    if (msg->message != WM_KEYDOWN || ::GetKeyState(VK_MENU) < 0) return false;
    const WPARAM key = msg->wParam;
    const bool ctrl = ::GetKeyState(VK_CONTROL) < 0;
    if (ctrl && key == 'F') { Open(::GetParent(bar_)); RequestEditFocus(); return true; }
    if (key == VK_ESCAPE || (key == VK_RETURN && msg->hwnd == edit_) ||
        (key == VK_TAB && !ctrl)) {
      ::SendMessageW(msg->hwnd, WM_KEYDOWN, key, msg->lParam);
      return true;
    }
    if (msg->hwnd != edit_) return false;
    if (ctrl && key == 'A') { ::SendMessageW(edit_, EM_SETSEL, 0, -1); return true; }
    UINT action = ctrl ? (key == 'C' ? WM_COPY : key == 'X' ? WM_CUT : key == 'V' ? WM_PASTE : 0) : 0;
    if (action) { ::SendMessageW(edit_, action, 0, 0); return true; }
    if (!ctrl && key == VK_BACK) { ::SendMessageW(edit_, WM_CHAR, VK_BACK, msg->lParam); return true; }
    return false;
  }
  void Open(HWND parent) {
    if (!bar_) {
      const JadeControlStyles styles;
      const auto module = _AtlBaseModule.GetModuleInstance();
      // A child window owns WM_COMMAND for its controls.
      WNDCLASSW cls{};
      cls.hInstance = module;
      cls.lpszClassName = L"Jade.FindBar";
      cls.lpfnWndProc = &BarProc;
      cls.hbrBackground = reinterpret_cast<HBRUSH>(COLOR_BTNFACE + 1);
      cls.hCursor = ::LoadCursorW(nullptr, IDC_ARROW);
      if (!::RegisterClassW(&cls) && ::GetLastError() != ERROR_CLASS_ALREADY_EXISTS)
        return;
      bar_ = ::CreateWindowExW(0, cls.lpszClassName, labels_.find,
                              WS_CHILD | WS_CLIPCHILDREN | WS_BORDER,
                              0, 0, 560, 34, parent, nullptr, module, this);
      if (!bar_)
        return;
      HDC dc = ::GetDC(bar_);
      if (dc) {
        const int dpi = ::GetDeviceCaps(dc, LOGPIXELSY);
        auto make_font = [dpi](int pt, const wchar_t* name) {
          return ::CreateFontW(-((dpi * pt + 36) / 72), 0, 0, 0, FW_NORMAL,
              FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
              CLIP_DEFAULT_PRECIS, DEFAULT_QUALITY, DEFAULT_PITCH, name);
        };
        font_ = make_font(9, L"Segoe UI");
        wchar_t face[LF_FACESIZE] = {};
        if (font_) {
          auto original = ::SelectObject(dc, font_);
          ::GetTextFaceW(dc, LF_FACESIZE, face);
          ::SelectObject(dc, original);
        }
        if (::_wcsicmp(face, L"Segoe UI")) {
          if (font_) ::DeleteObject(font_);
          font_ = make_font(8, L"Tahoma");
        }
        ::ReleaseDC(bar_, dc);
      }
      Add(L"STATIC", labels_.find, SS_CENTERIMAGE, 6, 5, 52);
      edit_ = Add(L"EDIT", L"", WS_BORDER | ES_AUTOHSCROLL | WS_TABSTOP, 1, 59, 144);
      Add(L"BUTTON", labels_.previous, WS_TABSTOP, 2, 207, 80);
      Add(L"BUTTON", labels_.next, WS_TABSTOP, 3, 290, 76);
      count_ = Add(L"STATIC", L"", SS_CENTER | SS_CENTERIMAGE, 4, 369, 104);
      Add(L"BUTTON", labels_.close, WS_TABSTOP, 5, 475, 79);
      HWND tips = ::CreateWindowExW(WS_EX_TOPMOST, TOOLTIPS_CLASSW, nullptr,
          WS_POPUP | TTS_ALWAYSTIP | TTS_NOPREFIX, CW_USEDEFAULT, CW_USEDEFAULT,
          CW_USEDEFAULT, CW_USEDEFAULT, bar_, nullptr, module, nullptr);
      if (tips) {
        const auto add_tip = [&](int id, const wchar_t* label) {
          TOOLINFOW tool{};
          tool.cbSize = TTTOOLINFOW_V2_SIZE;
          tool.uFlags = TTF_IDISHWND | TTF_SUBCLASS;
          tool.hwnd = bar_;
          tool.uId = reinterpret_cast<UINT_PTR>(::GetDlgItem(bar_, id));
          tool.lpszText = const_cast<wchar_t*>(label);
          ::SendMessageW(tips, TTM_ADDTOOLW, 0, reinterpret_cast<LPARAM>(&tool));
        };
        add_tip(1, labels_.find);
        add_tip(2, labels_.previous);
        add_tip(3, labels_.next);
        add_tip(5, labels_.close);
      }
      if (!edit_ || !count_) {
        Close();
        return;
      }
      ::SendMessageW(edit_, EM_SETLIMITTEXT, 1024, 0);
    }
    ::SetWindowPos(bar_, HWND_TOP, 0, 0, 0, 0,
                   SWP_NOMOVE | SWP_NOSIZE | SWP_SHOWWINDOW);
    if (focus_ != FindFocusState::Editing) {
      focus_ = FindFocusState::Opening;
      ++generation_;
    }
  }

 private:
  void FocusEdit() {
    if (!edit_) return;
    const DWORD current = ::GetCurrentThreadId();
    const HWND foreground = ::GetForegroundWindow();
    const DWORD foregroundThread = foreground ? ::GetWindowThreadProcessId(foreground, nullptr) : 0;
    using AttachFn = BOOL (WINAPI*)(DWORD, DWORD, BOOL);
    const auto attach = reinterpret_cast<AttachFn>(
        ::GetProcAddress(::GetModuleHandleW(L"user32.dll"), "AttachThreadInput"));
    const bool needed = attach && foregroundThread && foregroundThread != current &&
        ::GetFocus() != edit_;
    const bool attached = needed && attach(current, foregroundThread, TRUE);
    ::SetFocus(edit_);
    GUITHREADINFO info = {};
    info.cbSize = sizeof(info);
    const DWORD probe = attached ? foregroundThread : 0;
    if (!::GetGUIThreadInfo(probe, &info) || info.hwndFocus != edit_)
      ::SetFocus(edit_);
    if (attached) attach(current, foregroundThread, FALSE);
    info = {};
    info.cbSize = sizeof(info);
    if (::GetGUIThreadInfo(0, &info) && info.hwndFocus == edit_)
      focus_ = FindFocusState::Editing;
  }

  HWND Add(const wchar_t* type, const wchar_t* text, DWORD style,
           int id, int x, int width) {
    HWND child = ::CreateWindowExW(0, type, text, WS_CHILD | WS_VISIBLE | style,
        x, 5, width, 22, bar_, reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)),
        _AtlBaseModule.GetModuleInstance(), nullptr);
    if (child) {
      ::SendMessageW(child, WM_SETFONT,
                     reinterpret_cast<WPARAM>(font_ ? font_ : ::GetStockObject(DEFAULT_GUI_FONT)), TRUE);
      ::SetPropW(child, L"Jade.FindBar", this);
      WNDPROC original = reinterpret_cast<WNDPROC>(::SetWindowLongPtrW(
          child, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(&ChildProc)));
      ::SetPropW(child, L"Jade.FindBar.Proc", reinterpret_cast<HANDLE>(original));
    }
    return child;
  }

  static LRESULT CALLBACK ChildProc(HWND window, UINT msg, WPARAM w, LPARAM l) {
    auto* bar = static_cast<JadeFindBar*>(::GetPropW(window, L"Jade.FindBar"));
    WNDPROC original = reinterpret_cast<WNDPROC>(::GetPropW(window, L"Jade.FindBar.Proc"));
    if (bar && window == bar->edit_ && msg == WM_SETFOCUS)
      bar->focus_ = FindFocusState::Editing;
    if (bar && window == bar->edit_ && msg == WM_KILLFOCUS && bar->BlocksRendererFocus() &&
        ::GetKeyState(VK_LBUTTON) >= 0 && ::GetKeyState(VK_RBUTTON) >= 0) {
      // Only recover an unsolicited transfer to this renderer. Do not
      // reclaim input from IE chrome, another tab, or a button on the bar.
      HWND destination = reinterpret_cast<HWND>(w);
      wchar_t name[64] = {};
      if (::IsChild(::GetParent(bar->bar_), destination) &&
          ::GetClassNameW(destination, name, 64) &&
          !wcscmp(name, L"Chrome_RenderWidgetHostHWND"))
        ::PostMessageW(bar->bar_, WM_APP + 1, w, 0);
    }
    if (bar && msg == WM_MOUSEACTIVATE)
      return MA_ACTIVATE;
    if (bar && msg == WM_KEYDOWN) {
      if (w == 'F' && ::GetKeyState(VK_CONTROL) < 0) {
        if (bar->focus_ != FindFocusState::Editing) {
          bar->focus_ = FindFocusState::Opening;
          ++bar->generation_;
        }
        bar->RequestEditFocus();
        return 0;
      }
      if (w == VK_ESCAPE) {
        bar->Close();
        return 0;
      }
      if (w == VK_RETURN && window == bar->edit_) {
        bar->Find(true, !(::GetKeyState(VK_SHIFT) & 0x8000));
        return 0;
      }
      if (w == VK_TAB) {
        ::SetFocus(::GetNextDlgTabItem(bar->bar_, window, ::GetKeyState(VK_SHIFT) < 0));
        return 0;
      }
    }
    if (window == (bar ? bar->edit_ : nullptr) && msg == WM_CHAR &&
        (w == VK_RETURN || w == VK_ESCAPE || w == VK_TAB))
      return 0;
    if (msg == WM_NCDESTROY) {
      ::RemovePropW(window, L"Jade.FindBar");
      ::RemovePropW(window, L"Jade.FindBar.Proc");
    }
    return original ? ::CallWindowProcW(original, window, msg, w, l)
                    : ::DefWindowProcW(window, msg, w, l);
  }

  static LRESULT CALLBACK BarProc(HWND window, UINT msg, WPARAM w, LPARAM l) {
    if (msg == WM_NCCREATE) {
      auto* create = reinterpret_cast<CREATESTRUCTW*>(l);
      ::SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(create->lpCreateParams));
    }
    auto* bar = reinterpret_cast<JadeFindBar*>(::GetWindowLongPtrW(window, GWLP_USERDATA));
    if (bar && msg == WM_APP + 2) {
      if (static_cast<unsigned>(w) != bar->generation_) return 0;
      if (bar->focus_ != FindFocusState::Opening && bar->focus_ != FindFocusState::Editing)
        return 0;
      bar->FocusEdit();
      if (bar->edit_) ::SendMessageW(bar->edit_, EM_SETSEL, 0, -1);
      return 0;
    }
    if (bar && msg == WM_APP + 1 && bar->BlocksRendererFocus() &&
        ::GetFocus() == reinterpret_cast<HWND>(w)) {
      bar->FocusEdit();
      return 0;
    }
    if (bar && msg == WM_MOUSEACTIVATE)
      return MA_ACTIVATE;
    if (bar && msg == WM_COMMAND) {
      if (LOWORD(w) == 1 && HIWORD(w) == EN_CHANGE)
        bar->Find(false, true);
      else if (LOWORD(w) == 2 || LOWORD(w) == 3)
        bar->Find(true, LOWORD(w) == 3);
      else if (LOWORD(w) == 5)
        bar->Close();
      return 0;
    }
    if (bar && msg == WM_NCDESTROY) {
      if (bar->font_) ::DeleteObject(bar->font_);
      bar->font_ = nullptr;
      bar->bar_ = bar->edit_ = bar->count_ = nullptr;
      ::SetWindowLongPtrW(window, GWLP_USERDATA, 0);
    }
    return ::DefWindowProcW(window, msg, w, l);
  }

  void Find(bool next, bool forward) {
    if (!edit_ || !send) return;
    wchar_t text[1025] = {};
    ::GetWindowTextW(edit_, text, _countof(text));
    if (!next) Result(Wide());
    send(std::string(next ? (forward ? "FIND_NEXT|" : "FIND_PREV|") : "FIND_TEXT|") +
         FindQueryUtf8(text));
  }
  HWND bar_ = nullptr;
  HWND edit_ = nullptr;
  HFONT font_ = nullptr;
  const FindLabels labels_ = FindLanguage();
  HWND count_ = nullptr;
  FindFocusState focus_ = FindFocusState::Closed;
  unsigned generation_ = 0;
};

// IE's frame hides the lock unless WinInet holds a certificate for the page.
// Vega has its own network stack, so connect to each secure host once through
// WinInet. Windows then validates the certificate itself. After a failure, IE
// gets the certificate that Vega validated. See PageCertificate below.
struct CertificateProbe
{
    volatile LONG refs = 2; // The tab and the thread.
    volatile LONG done = 0;
    DWORD error = ERROR_SUCCESS;
    Wide host;
    INTERNET_PORT port = INTERNET_DEFAULT_HTTPS_PORT;
    HMODULE module = NULL;
    decltype(&::FreeLibraryAndExitThread) exitThread = NULL;

    void Release() { if (!InterlockedDecrement(&refs)) delete this; }
};

#include "Notification.inl"

DWORD ReadServerCertificate(const Wide& host, INTERNET_PORT port)
{
    const HMODULE wininet = GetModuleHandleW(L"wininet.dll");
    const auto open = reinterpret_cast<decltype(&::InternetOpenW)>(GetProcAddress(wininet, "InternetOpenW"));
    const auto connect = reinterpret_cast<decltype(&::InternetConnectW)>(GetProcAddress(wininet, "InternetConnectW"));
    const auto request = reinterpret_cast<decltype(&::HttpOpenRequestW)>(GetProcAddress(wininet, "HttpOpenRequestW"));
    const auto send = reinterpret_cast<decltype(&::HttpSendRequestW)>(GetProcAddress(wininet, "HttpSendRequestW"));
    const auto option = reinterpret_cast<decltype(&::InternetSetOptionW)>(GetProcAddress(wininet, "InternetSetOptionW"));
    const auto close = reinterpret_cast<decltype(&::InternetCloseHandle)>(GetProcAddress(wininet, "InternetCloseHandle"));
    if (!open || !connect || !request || !send || !option || !close) return ERROR_PROC_NOT_FOUND;
    DWORD error = ERROR_SUCCESS;
    const HINTERNET root = open(L"Mozilla/5.0", INTERNET_OPEN_TYPE_PRECONFIG, NULL, NULL, 0);
    if (!root) error = GetLastError();
    DWORD timeout = 10000;
    if (root)
    {
        option(root, INTERNET_OPTION_CONNECT_TIMEOUT, &timeout, sizeof(timeout));
        option(root, INTERNET_OPTION_SEND_TIMEOUT, &timeout, sizeof(timeout));
        option(root, INTERNET_OPTION_RECEIVE_TIMEOUT, &timeout, sizeof(timeout));
    }
    const HINTERNET server = root ? connect(root, host.c_str(), port, NULL, NULL,
        INTERNET_SERVICE_HTTP, 0, 0) : NULL;
    if (root && !server) error = GetLastError();
    // No page address, cookies, credentials, prompts or cache entry.
    const HINTERNET head = server ? request(server, L"HEAD", L"/", NULL, NULL, NULL,
        INTERNET_FLAG_SECURE | INTERNET_FLAG_NO_COOKIES | INTERNET_FLAG_NO_AUTH | INTERNET_FLAG_NO_UI |
        INTERNET_FLAG_NO_AUTO_REDIRECT | INTERNET_FLAG_NO_CACHE_WRITE | INTERNET_FLAG_RELOAD, 0) : NULL;
    if (server && !head) error = GetLastError();
    if (head && !send(head, NULL, 0, NULL, 0)) error = GetLastError();
    if (head) close(head);
    if (server) close(server);
    if (root) close(root);
    return error;
}

DWORD WINAPI RunCertificateProbe(void* context)
{
    auto* const probe = static_cast<CertificateProbe*>(context);
    const HMODULE module = probe->module;
    const auto exitThread = probe->exitThread;
    probe->error = ReadServerCertificate(probe->host, probe->port);
    InterlockedExchange(&probe->done, 1);
    probe->Release();
    exitThread(module, 0);
    return 0;
}

bool HasWindowsCertificate(const Wide& url)
{
    typedef BOOL (WINAPI* GetInfo)(LPWSTR, PCCERT_CHAIN_CONTEXT*, DWORD*);
    const auto get = reinterpret_cast<GetInfo>(
        GetProcAddress(GetModuleHandleW(L"wininet.dll"), "InternetGetSecurityInfoByURLW"));
    PCCERT_CHAIN_CONTEXT chain = NULL;
    DWORD flags = 0;
    Wide address(url);
    const bool found = get && get(&address[0], &chain, &flags) && chain;
    const auto release = reinterpret_cast<decltype(&::CertFreeCertificateChain)>(
        GetProcAddress(GetModuleHandleW(L"crypt32.dll"), "CertFreeCertificateChain"));
    if (chain && release) release(chain);
    return found;
}

namespace
{
    // IE shows the lock only for a page whose certificate chain it can get from
    // InternetGetSecurityInfoByURLW. WinInet has no chain when Windows cannot
    // connect, for example to a TLS 1.2 site on Vista. IE then receives the
    // chain that Vega validated for the page on screen. No other address, and
    // no page without valid TLS throughout, ever gets an answer from Jade.
    struct PageCertificate
    {
        const void* tab;
        Wide origin;
        PCCERT_CHAIN_CONTEXT chain;
    };
    CComAutoCriticalSection g_certificateLock;
    std::vector<PageCertificate> g_pageCertificates;

    template <class Function>
    Function* CryptFunction(const char* name)
    {
        static const HMODULE crypt = LoadLibraryW(L"crypt32.dll");
        return crypt ? reinterpret_cast<Function*>(GetProcAddress(crypt, name)) : NULL;
    }

    bool SameOrigin(const Wide& origin, const wchar_t* url)
    {
        const wchar_t kProtocol[] = L"modernie:"; // IE's address before the first update.
        if (!_wcsnicmp(url, kProtocol, _countof(kProtocol) - 1)) url += _countof(kProtocol) - 1;
        return !origin.empty() && !_wcsnicmp(url, origin.c_str(), origin.size()) &&
            (!url[origin.size()] || wcschr(L"/?#", url[origin.size()]));
    }

    PCCERT_CHAIN_CONTEXT BuildCertificateChain(const std::vector<std::string>& certificates)
    {
        const auto open = CryptFunction<decltype(::CertOpenStore)>("CertOpenStore");
        const auto close = CryptFunction<decltype(::CertCloseStore)>("CertCloseStore");
        const auto add = CryptFunction<decltype(::CertAddEncodedCertificateToStore)>("CertAddEncodedCertificateToStore");
        const auto build = CryptFunction<decltype(::CertGetCertificateChain)>("CertGetCertificateChain");
        const auto release = CryptFunction<decltype(::CertFreeCertificateContext)>("CertFreeCertificateContext");
        if (!open || !close || !add || !build || !release) return NULL;
        const HCERTSTORE store = open(CERT_STORE_PROV_MEMORY, 0, 0, 0, NULL);
        if (!store) return NULL;
        PCCERT_CONTEXT page = NULL;
        for (size_t i = 0; i < certificates.size(); ++i)
            add(store, X509_ASN_ENCODING, reinterpret_cast<const BYTE*>(certificates[i].data()),
                static_cast<DWORD>(certificates[i].size()), CERT_STORE_ADD_ALWAYS, i ? NULL : &page);
        PCCERT_CHAIN_CONTEXT chain = NULL;
        char usage[] = szOID_PKIX_KP_SERVER_AUTH;
        LPSTR usages[] = {usage};
        CERT_CHAIN_PARA parameters = {sizeof(parameters)};
        parameters.RequestedUsage.Usage.cUsageIdentifier = 1;
        parameters.RequestedUsage.Usage.rgpszUsageIdentifier = usages;
        // This runs on IE's own thread, so it must not touch the network.
        if (page) build(NULL, page, NULL, store, &parameters, CERT_CHAIN_CACHE_ONLY_URL_RETRIEVAL |
            CERT_CHAIN_DISABLE_AUTH_ROOT_AUTO_UPDATE, NULL, &chain);
        if (page) release(page);
        close(store, 0);
        // IE derives the green organization bar from the issuance policies of
        // the chain. Windows has not checked this site, so claim none.
        for (DWORD i = 0; chain && i < chain->cChain; ++i)
            for (DWORD j = 0; j < chain->rgpChain[i]->cElement; ++j)
                if (chain->rgpChain[i]->rgpElement[j]->pIssuanceUsage)
                    chain->rgpChain[i]->rgpElement[j]->pIssuanceUsage->cUsageIdentifier = 0;
        return chain;
    }

    void WithdrawPageCertificate(const void* tab)
    {
        CComCritSecLock<CComAutoCriticalSection> lock(g_certificateLock);
        const auto release = CryptFunction<decltype(::CertFreeCertificateChain)>("CertFreeCertificateChain");
        for (size_t i = g_pageCertificates.size(); i--;)
        {
            if (g_pageCertificates[i].tab != tab) continue;
            if (release) release(g_pageCertificates[i].chain);
            g_pageCertificates.erase(g_pageCertificates.begin() + i);
        }
    }

    PCCERT_CHAIN_CONTEXT FindPageCertificate(const wchar_t* url)
    {
        CComCritSecLock<CComAutoCriticalSection> lock(g_certificateLock);
        const auto duplicate = CryptFunction<decltype(::CertDuplicateCertificateChain)>("CertDuplicateCertificateChain");
        for (const auto& page : g_pageCertificates)
            if (duplicate && SameOrigin(page.origin, url)) return duplicate(page.chain);
        return NULL;
    }

    typedef BOOL (WINAPI* GetSecurityInfo)(LPWSTR, PCCERT_CHAIN_CONTEXT*, DWORD*);
    typedef BOOL (WINAPI* ShowSecurityInfo)(LPWSTR, HWND);

    BOOL WINAPI GetPageSecurityInfo(LPWSTR url, PCCERT_CHAIN_CONTEXT* chain, DWORD* flags)
    {
        const auto native = reinterpret_cast<GetSecurityInfo>(
            GetProcAddress(GetModuleHandleW(L"wininet.dll"), "InternetGetSecurityInfoByURLW"));
        const BOOL found = native && native(url, chain, flags);
        const DWORD error = GetLastError();
        if (url && chain && flags && !(found && *chain))
        {
            if (const PCCERT_CHAIN_CONTEXT page = FindPageCertificate(url))
            {
                *chain = page;
                *flags = 0; // Certificate errors, as WinInet reports them.
                return TRUE;
            }
        }
        SetLastError(error);
        return found;
    }

    // "View certificates" under the lock.
    BOOL WINAPI ShowPageSecurityInfo(LPWSTR url, HWND parent)
    {
        const HMODULE wininet = GetModuleHandleW(L"wininet.dll");
        const auto native = reinterpret_cast<ShowSecurityInfo>(
            GetProcAddress(wininet, "InternetShowSecurityInfoByURLW"));
        const auto release = CryptFunction<decltype(::CertFreeCertificateChain)>("CertFreeCertificateChain");
        PCCERT_CHAIN_CONTEXT chain = NULL;
        DWORD flags = 0;
        const auto get = reinterpret_cast<GetSecurityInfo>(
            GetProcAddress(wininet, "InternetGetSecurityInfoByURLW"));
        const bool known = url && get && get(url, &chain, &flags) && chain;
        if (known && release) release(chain);
        chain = known || !url ? NULL : FindPageCertificate(url);
        if (!chain) return native && native(url, parent);
        typedef BOOL (WINAPI* ViewContext)(DWORD, const void*, HWND, LPCWSTR, DWORD, void*);
        const HMODULE dialog = LoadLibraryW(L"cryptui.dll");
        const auto view = dialog ? reinterpret_cast<ViewContext>(
            GetProcAddress(dialog, "CryptUIDlgViewContext")) : NULL;
        const BOOL shown = view && view(CERT_STORE_CERTIFICATE_CONTEXT,
            chain->rgpChain[0]->rgpElement[0]->pCertContext, parent, NULL, 0, NULL);
        if (dialog) FreeLibrary(dialog);
        if (release) release(chain);
        return shown;
    }

    bool ReplacePointer(void** slot, void* replacement)
    {
        MEMORY_BASIC_INFORMATION page = {};
        DWORD previous = 0;
        if (!VirtualQuery(slot, &page, sizeof(page))) return false;
        // Older system DLLs keep this table on a page that also holds code.
        const DWORD executable = PAGE_EXECUTE | PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY;
        if (!VirtualProtect(slot, sizeof(*slot),
            page.Protect & executable ? PAGE_EXECUTE_READWRITE : PAGE_READWRITE, &previous)) return false;
        InterlockedExchangePointer(slot, replacement);
        VirtualProtect(slot, sizeof(*slot), previous, &previous);
        return true;
    }

    // Redirects one WinInet function that MODULE imports, normally or on demand.
    bool RedirectWininetImport(HMODULE module, const char* name, void* replacement)
    {
        BYTE* const base = reinterpret_cast<BYTE*>(module);
        const auto* const headers = reinterpret_cast<const IMAGE_NT_HEADERS*>(
            base + reinterpret_cast<const IMAGE_DOS_HEADER*>(base)->e_lfanew);
        const auto& directories = headers->OptionalHeader.DataDirectory;
        const auto replace = [&](const char* library, const IMAGE_THUNK_DATA* names, void** slots, bool relative)
        {
            if (_stricmp(library, "wininet.dll") || !names || !slots) return false;
            for (size_t i = 0; names[i].u1.AddressOfData; ++i)
            {
                if (IMAGE_SNAP_BY_ORDINAL(names[i].u1.Ordinal)) continue;
                const auto address = static_cast<ULONG_PTR>(names[i].u1.AddressOfData);
                const auto* const entry = reinterpret_cast<const IMAGE_IMPORT_BY_NAME*>(
                    relative ? reinterpret_cast<ULONG_PTR>(base) + address : address);
                if (!strcmp(reinterpret_cast<const char*>(entry->Name), name))
                    return ReplacePointer(slots + i, replacement);
            }
            return false;
        };
        if (const DWORD imports = directories[IMAGE_DIRECTORY_ENTRY_IMPORT].VirtualAddress)
            for (const auto* entry = reinterpret_cast<const IMAGE_IMPORT_DESCRIPTOR*>(base + imports);
                 entry->Name; ++entry)
                if (entry->OriginalFirstThunk && replace(reinterpret_cast<const char*>(base + entry->Name),
                    reinterpret_cast<const IMAGE_THUNK_DATA*>(base + entry->OriginalFirstThunk),
                    reinterpret_cast<void**>(base + entry->FirstThunk), true)) return true;
        if (const DWORD imports = directories[IMAGE_DIRECTORY_ENTRY_DELAY_IMPORT].VirtualAddress)
            for (const auto* entry = reinterpret_cast<const ImgDelayDescr*>(base + imports);
                 entry->rvaDLLName; ++entry)
            {
                // Old 32-bit linkers stored addresses instead of offsets.
                const bool relative = (entry->grAttrs & dlattrRva) != 0;
                const auto at = [&](DWORD value) -> BYTE* {
                    return !value ? NULL : relative ? base + value :
                        reinterpret_cast<BYTE*>(static_cast<ULONG_PTR>(value)); };
                if (replace(reinterpret_cast<const char*>(at(entry->rvaDLLName)),
                    reinterpret_cast<const IMAGE_THUNK_DATA*>(at(entry->rvaINT)),
                    reinterpret_cast<void**>(at(entry->rvaIAT)), relative)) return true;
            }
        return false;
    }

    // Lets IE's frame code see FindPageCertificate. Installed on first use only.
    bool ServePageCertificates()
    {
        static bool tried = false, installed = false;
        CComCritSecLock<CComAutoCriticalSection> lock(g_certificateLock);
        if (tried) return installed;
        tried = true;
        typedef BOOL (WINAPI* GetModule)(DWORD, LPCWSTR, HMODULE*);
        const auto pin = reinterpret_cast<GetModule>(
            GetProcAddress(GetModuleHandleW(L"kernel32.dll"), "GetModuleHandleExW"));
        const HMODULE frame = GetModuleHandleW(L"ieframe.dll");
        HMODULE self = NULL;
        // IE can call the replacement at any later time, so this DLL has to stay.
        if (frame && pin && pin(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN,
            reinterpret_cast<LPCWSTR>(&GetPageSecurityInfo), &self))
        {
            installed = RedirectWininetImport(frame, "InternetGetSecurityInfoByURLW",
                reinterpret_cast<void*>(&GetPageSecurityInfo));
            if (installed) RedirectWininetImport(frame, "InternetShowSecurityInfoByURLW",
                reinterpret_cast<void*>(&ShowPageSecurityInfo));
        }
        Trace(L"Jade page certificates available to IE", installed ? ERROR_SUCCESS : ERROR_PROC_NOT_FOUND);
        return installed;
    }
}

#include "ExternalLink.inl"

class TabSession : public CWindowImpl<TabSession>
{
public:
    DECLARE_WND_CLASS(L"Jade.TabParking")
    JadeMediaBar mediaBar_;
    JadeLoginList loginList_;
    JadeScriptDialog scriptDialog_;
    JadeFindBar findBar_;

    BEGIN_MSG_MAP(TabSession)
        MESSAGE_HANDLER(WM_TIMER, OnCleanupTimer)
        MESSAGE_HANDLER(kExternalLink, OnExternalLink)
        MESSAGE_HANDLER(WM_SETTINGCHANGE, OnSystemColors)
        MESSAGE_HANDLER(WM_SYSCOLORCHANGE, OnSystemColors)
    END_MSG_MAP()

    explicit TabSession(HWND tab)
        : refCount_(0),
          tabHwnd_(tab),
          shellHwnd_(NULL),
          sessionId_(NewTicket()),
          browserPid_(0),
          started_(0),
          pipeConnected_(false),
          fallbackPending_(false),
          canGoBack_(false),
          canGoForward_(false),
          current_history_index_(0),
          restoreBrowserFocus_(false),
          inDestructor_(false),
          deferDeleteToFinalMessage_(false),
          activeView_(NULL)
    {
        // A tab session outlives each DocObject view. Its invisible popup also
        // receives the settings broadcasts excluded from HWND_MESSAGE.
        RECT bounds = {0, 0, 800, 600};
        Create(NULL, bounds, NULL, WS_POPUP | WS_CLIPCHILDREN, WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE);
    }

    ~TabSession()
    {
        inDestructor_ = true;
        TerminateShell();
        if (m_hWnd) DestroyWindow();
        if (certificate_) certificate_->Release();
        if (notification_) notification_->Close();
    }

    void AddRef() { InterlockedIncrement(&refCount_); }
    void Release()
    {
        if (InterlockedDecrement(&refCount_) == 0)
        {
            inDestructor_ = true;
            TerminateShell();
            if (m_hWnd)
            {
                if (m_pCurrentMsg != NULL)
                {
                    deferDeleteToFinalMessage_ = true;
                    DestroyWindow();
                    return;
                }
                DestroyWindow();
            }
            delete this;
        }
    }

    virtual void OnFinalMessage(HWND)
    {
        if (deferDeleteToFinalMessage_)
            delete this;
    }

    // The question runs a modal loop, so it starts outside the pipe handler.
    static const UINT kExternalLink = WM_APP + 41;
    struct ExternalRequest { Wide url, site; HWND view; CComPtr<IWebBrowser2> browser; CComPtr<IOleInPlaceFrame> frame; };
    std::unique_ptr<ExternalRequest> external_;
    LRESULT OnExternalLink(UINT, WPARAM, LPARAM, BOOL&)
    {
        const std::unique_ptr<ExternalRequest> request(std::move(external_));
        if (request && ::IsWindowVisible(request->view))
            OpenExternalLink(request->view, request->browser, request->frame, request->url, request->site);
        return 0;
    }

    LONG reportSeen_ = 0;
    unsigned long commits_ = 0;
    Wide lastError_;
    bool private_ = false;

    LRESULT OnSystemColors(UINT, WPARAM, LPARAM, BOOL&)
    {
        systemColors_ = 0xffffffff;
        lastSettingsPoll_ = GetTickCount() - 1500;
        return 0;
    }

    void CancelCleanupTimer()
    {
        if (m_hWnd) KillTimer(kSessionCleanupTimer);
    }

    HWND embeddedParent_ = NULL;
    LONG_PTR embeddedStyle_ = 0, embeddedExStyle_ = 0;
    int zoom_ = 100, wheelDelta_ = 0;
    bool fullscreen_ = false, syncingZoom_ = false;

    bool SetVideoFullscreen(bool enter)
    {
        const HWND window = shellHwnd_;
        if (enter == fullscreen_) return true;
        if (!ActiveBrowserWindow(window)) return false;
        if (enter)
        {
            typedef HMONITOR (WINAPI* MonitorFn)(HWND,DWORD);
            typedef BOOL (WINAPI* InfoFn)(HMONITOR,LPMONITORINFO);
            HMODULE user = GetModuleHandleW(L"user32.dll");
            auto nearest = reinterpret_cast<MonitorFn>(GetProcAddress(user, "MonitorFromWindow"));
            auto info = reinterpret_cast<InfoFn>(GetProcAddress(user, "GetMonitorInfoW"));
            MONITORINFO monitor = {};
            monitor.cbSize = sizeof(monitor);
            embeddedParent_ = ::GetParent(window);
            if (!embeddedParent_ || !nearest || !info ||
                !info(nearest(window, MONITOR_DEFAULTTONEAREST), &monitor)) return false;
            embeddedStyle_ = ::GetWindowLongPtrW(window, GWL_STYLE);
            embeddedExStyle_ = VegaEmbeddedExStyle(::GetWindowLongPtrW(window, GWL_EXSTYLE));
            const RECT& r = monitor.rcMonitor;
            fullscreen_ = true;
            ::ShowWindow(window, SW_HIDE);
            if (!::SetParent(window, NULL))
            {
                fullscreen_ = false;
                ::ShowWindow(window, SW_SHOWNA);
                return false;
            }
            ::SetWindowLongPtrW(window, GWL_EXSTYLE,
                (embeddedExStyle_ & ~WS_EX_TOOLWINDOW) | WS_EX_APPWINDOW);
            ::SetWindowLongPtrW(window, GWL_STYLE,
                (embeddedStyle_ & ~(WS_CHILD | WS_CAPTION | WS_THICKFRAME)) | WS_POPUP);
            if (::SetWindowPos(window, HWND_TOPMOST, r.left, r.top, r.right - r.left,
                               r.bottom - r.top, SWP_FRAMECHANGED | SWP_SHOWWINDOW)) return true;
            SetVideoFullscreen(false);
            return false;
        }
        const HWND parent = ::IsWindow(embeddedParent_) ? embeddedParent_ : m_hWnd;
        ::ShowWindow(window, SW_HIDE);
        ::SetWindowPos(window, HWND_NOTOPMOST, 0, 0, 0, 0,
                       SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
        ::SetWindowLongPtrW(window, GWL_STYLE, embeddedStyle_ & ~WS_VISIBLE);
        ::SetWindowLongPtrW(window, GWL_EXSTYLE, embeddedExStyle_);
        ::SetParent(window, parent);
        RECT client = {};
        fullscreen_ = false;
        if (::GetParent(window) != parent || !::GetClientRect(parent, &client))
        {
            ::ShowWindow(window, SW_HIDE);
            return false;
        }
        return ::SetWindowPos(window, NULL, 0, 0, client.right, client.bottom,
                              SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED | SWP_SHOWWINDOW) != FALSE;
    }

    void ParkShell()
    {
        SetVideoFullscreen(false);
        FrameControl* const parkingView = activeView_;
        hadFocusWhenParked_ = ActiveBrowserWindow(RealFocus());
        if (shellHwnd_ && ::IsWindow(shellHwnd_) && m_hWnd)
        {
            ::ShowWindow(shellHwnd_, SW_HIDE);
            if (activeView_ != parkingView) return;
            ChangeStyle(shellHwnd_, VegaEmbeddedExStyle(::GetWindowLongPtrW(shellHwnd_, GWL_EXSTYLE)), GWL_EXSTYLE);
            ::SetParent(shellHwnd_, m_hWnd);
            if (activeView_ != parkingView) return;
        }
        activeView_ = NULL;
        parkedAt_ = GetTickCount();
        updates_.clear();
        if (m_hWnd) SetTimer(kSessionCleanupTimer, kParkCleanupDelayMs);
    }

    void MarkVegaStart(DWORD pid)
    {
        if (startupState_.empty()) return;
        Handle file;
        if (!OpenStartupState(startupState_, file, true, startupStateRestricted_)) return;
        FILETIME now;
        GetSystemTimeAsFileTime(&now);
        char state[96];
        const int length = sprintf_s(state, "starting=1\r\npid=%010lu\r\nutc_filetime=%08lX%08lX\r\n",
            pid, now.dwHighDateTime, now.dwLowDateTime);
        DWORD written = 0;
        startupPending_ = true;
        if (length <= 0 || !WriteFile(file.get(), state, static_cast<DWORD>(length), &written, NULL) ||
            written != static_cast<DWORD>(length))
            Trace(L"Jade startup state write failed", GetLastError());
    }

    void ClearVegaStart()
    {
        if (!startupPending_) return;
        if (!DeleteFileW(startupState_.c_str()))
        {
            const DWORD error = GetLastError();
            if (error != ERROR_FILE_NOT_FOUND)
            {
                Trace(L"Jade startup state clear failed", error);
                return;
            }
        }
        startupPending_ = false;
    }

    void TerminateShell()
    {
        if (closing_) return;
        closing_ = true;
        // Only the profile owner can update the marker. Sample the exit before
        // asking Vega to close so normal teardown cannot look like a crash.
        if (!startupState_.empty())
        {
            DWORD exitCode = 0;
            if (browserPid_ && process_.valid() &&
                WaitForSingleObject(process_.get(), 0) == WAIT_OBJECT_0 &&
                GetExitCodeProcess(process_.get(), &exitCode) && exitCode)
                MarkVegaStart(browserPid_);
            else
                ClearVegaStart();
        }
        WithdrawPageCertificate(this);
        const bool guardLifetime = !inDestructor_;
        if (guardLifetime)
            AddRef();
        CancelCleanupTimer();
        bool erasedFromMap = false;
        {
            CComCritSecLock<CComAutoCriticalSection> lock(g_sessionsLock);
            std::map<HWND, TabSession*>::iterator it = g_tabSessions.find(tabHwnd_);
            if (it != g_tabSessions.end() && it->second == this)
            {
                g_tabSessions.erase(it);
                erasedFromMap = true;
            }
        }
        SetTabIcon(std::string());
        const bool shared = lease_.Active();
        if (shared && pipeConnected_) lease_.Dispatch(outgoing_);
        const bool lastBrowserTab = lease_.Leave();
        bool drained = false;
        if (process_.valid() && job_.valid() && (!shared || browserPid_))
        {
            HWND window = NULL;
            if (browserPid_ && WaitForSingleObject(process_.get(), 0) == WAIT_TIMEOUT)
            {
                window = shellHwnd_;
                if (!ActiveBrowserWindow(window)) window = NULL;
                if (!window && !shared)
                {
                    WindowSearch search = {browserPid_, NULL, 0};
                    if (::IsWindow(tabHwnd_))
                        ::EnumChildWindows(tabHwnd_, FindContentShell, reinterpret_cast<LPARAM>(&search));
                    if (!search.window) ::EnumWindows(FindContentShell, reinterpret_cast<LPARAM>(&search));
                    window = search.window;
                }
            }
            const bool flushRequested = pipe_.valid() && pipeConnected_;
            if (flushRequested)
            {
                outgoing_ += "FLUSH_AND_CLOSE\n";
                NoteFlush(JadeFlushState::Pending, 0);
                Trace(L"Vega requested cookie flush before close", 0, profile_);
            }
            bool waitingForFlush = flushRequested;
            bool flushed = false;
            bool closePosted = false;
            // The browser and its network/storage processes can finish at
            // different times. Service synchronous window messages while
            // the embedded window closes, within one bounded grace period.
            const DWORD start = GetTickCount();
            do
            {
                const DWORD elapsed = GetTickCount() - start;
                if (waitingForFlush && elapsed < kFlushAckTimeout)
                {
                    if (!outgoing_.empty())
                    {
                        DWORD sent = 0;
                        if (WriteFile(pipe_.get(), outgoing_.data(), static_cast<DWORD>(outgoing_.size()),
                            &sent, NULL))
                            outgoing_.erase(0, sent);
                        else if (GetLastError() != ERROR_NO_DATA)
                            waitingForFlush = false;
                    }
                    DWORD available = 0;
                    if (!PeekNamedPipe(pipe_.get(), NULL, 0, NULL, &available, NULL))
                        waitingForFlush = false;
                    else if (available)
                    {
                        char buffer[4096];
                        DWORD read = 0;
                        if (ReadFile(pipe_.get(), buffer, (std::min)(available, static_cast<DWORD>(sizeof(buffer))),
                            &read, NULL))
                        {
                            incoming_.append(buffer, read);
                            size_t end;
                            while ((end = incoming_.find('\n')) != std::string::npos)
                            {
                                flushed = flushed || (end == 17 && incoming_.compare(0, end, "COOKIES_FLUSHED|1") == 0);
                                incoming_.erase(0, end + 1);
                            }
                            if (incoming_.size() >= kBridgeLimit) incoming_.clear();
                        }
                        else waitingForFlush = false;
                    }
                }
                if (!closePosted && (!waitingForFlush || flushed || elapsed >= kFlushAckTimeout))
                {
                    DWORD owner = 0;
                    if (window && GetWindowThreadProcessId(window, &owner) && owner == browserPid_)
                        ::PostMessageW(window, WM_CLOSE, 0, 0);
                    closePosted = true;
                    waitingForFlush = false;
                    if (flushRequested) NoteFlush(flushed ? JadeFlushState::Saved : JadeFlushState::Unanswered, elapsed);
                    if (flushRequested)
                        Trace(flushed ? L"Vega confirmed cookie flush" : L"Vega cookie flush was not acknowledged",
                            flushed ? ERROR_SUCCESS : ERROR_TIMEOUT, std::to_wstring(elapsed) + L" ms");
                }
                if (closePosted && !lastBrowserTab) break;
                JOBOBJECT_BASIC_ACCOUNTING_INFORMATION accounting = {};
                if (!QueryInformationJobObject(job_.get(), JobObjectBasicAccountingInformation,
                    &accounting, sizeof(accounting), NULL)) break;
                if (!accounting.ActiveProcesses)
                {
                    drained = true;
                    break;
                }
                if (MsgWaitForMultipleObjectsEx(0, NULL, 40, QS_SENDMESSAGE, 0) == WAIT_OBJECT_0)
                {
                    MSG message;
                    ::PeekMessageW(&message, NULL, 0, 0, PM_NOREMOVE | PM_QS_SENDMESSAGE);
                }
            } while (GetTickCount() - start < (waitingForFlush ? kFlushAckTimeout + 3000 : 8000));
            Trace(!lastBrowserTab ? L"Vega tab released shared browser" : drained ? L"Vega job exited normally" :
                L"Vega job required forced shutdown", lastBrowserTab && !drained ? ERROR_TIMEOUT : ERROR_SUCCESS,
                std::to_wstring(GetTickCount() - start) + L" ms");
        }
        pipe_.reset();
        pipeConnected_ = false;
        incoming_.clear();
        outgoing_.clear();
        shellHwnd_ = NULL;
        restoreBrowserFocus_ = false;
        failedInputThreads_.clear();
        if (lastBrowserTab && !drained && job_.valid() && process_.valid())
        {
            TerminateJobObject(job_.get(), 0);
            WaitForSingleObject(process_.get(), 1000);
            JOBOBJECT_BASIC_ACCOUNTING_INFORMATION accounting = {};
            drained = QueryInformationJobObject(job_.get(), JobObjectBasicAccountingInformation,
                &accounting, sizeof(accounting), NULL) && !accounting.ActiveProcesses;
        }
        if (guardStop_.valid())
            SetEvent(guardStop_.get());
        guardStop_.reset();
        process_.reset();
        job_.reset();
        if (!private_ && (shared || profileLock_.valid()) && !profile_.empty() && drained)
        {
            const DWORD err = ClearPendingHistory(profile_);
            if (err) Trace(L"Jade browsing data deletion pending", err, profile_);
        }
        {
            CComCritSecLock<CComAutoCriticalSection> lock(reportLock);
            for (size_t i = report.tabs.size(); i--; )
                if (report.tabs[i].thread == GetCurrentThreadId() && report.tabs[i].engine == browserPid_)
                    report.tabs.erase(report.tabs.begin() + i);
            if (lastBrowserTab)
            {
                report.engines.erase(browserPid_);
                reportAsked.erase(browserPid_);
            }
        }
        profileLock_.reset();
        // The last tab of an InPrivate session removes everything. If Vega could
        // not be stopped, the next start does it.
        if (private_ && lastBrowserTab && !profile_.empty())
            Trace(L"Jade InPrivate profile removed", drained || !browserPid_ ? RemoveJadePrivateProfile(profile_) : ERROR_BUSY);
        browserPid_ = 0;

        if (erasedFromMap && !inDestructor_)
            Release();
        if (guardLifetime)
            Release();
    }

    bool ActiveBrowserWindow(HWND window) const
    {
        DWORD pid = 0;
        if (!window || !browserPid_) return false;
        GetWindowThreadProcessId(window, &pid);
        return pid == browserPid_ && (window == shellHwnd_ || ::IsChild(shellHwnd_, window));
    }

    LRESULT OnCleanupTimer(UINT, WPARAM id, LPARAM, BOOL&)
    {
        if (id != kSessionCleanupTimer || activeView_ || inDestructor_) return 0;
        // A parked tab can be the only connected owner during a DocObject
        // handoff. Service join requests without dispatching stale view events.
        if (pipeConnected_ && lease_.Active())
        {
            lease_.Dispatch(outgoing_);
            DWORD sent = 0;
            if (!outgoing_.empty() && WriteFile(pipe_.get(), outgoing_.data(),
                static_cast<DWORD>(outgoing_.size()), &sent, NULL))
                outgoing_.erase(0, sent);
        }
        // KillTimer does not remove a WM_TIMER already in the STA queue.
        // A stale tick must never shorten a later parking interval.
        if (GetTickCount() - parkedAt_ < kParkCleanupDelayMs) return 0;
        if (!HistoryClearPending(profile_) && ::IsWindow(tabHwnd_) &&
            (IsDocObjectBindActive() || SiteHasDocument(siteWindow_) || notifying_))
        {
            parkedAt_ = GetTickCount();
            return 0; // Periodic timer stays armed throughout the handoff.
        }
        Trace(L"TabSession cleanup timer terminating idle Vega");
        TerminateShell();
        return 0;
    }

    void LogSecurity()
    {
        if (securityLogged_) return;
        securityLogged_ = true;
        LogIntegrityLevel(L"Browser input host token integrity", GetCurrentProcess(), sessionId_);
        LogIntegrityLevel(L"Browser input Vega token integrity", process_.get(), sessionId_);
        JOBOBJECT_BASIC_UI_RESTRICTIONS restrictions = {};
        if (QueryInformationJobObject(job_.get(), JobObjectBasicUIRestrictions,
            &restrictions, sizeof(restrictions), NULL))
            Trace(L"Browser input job UI restrictions", restrictions.UIRestrictionsClass, L"session=" + sessionId_);
        else
            Trace(L"Browser input job UI restrictions unavailable", GetLastError(), L"session=" + sessionId_);
    }

    bool FocusRestorePending() const
    {
        // Only the replacement view should consume the saved focus.
        return restoreBrowserFocus_;
    }

    LONG refCount_;
    struct IconSlot
    {
        HWND window = NULL;
        HICON original = NULL;

        void Restore(HICON owned)
        {
            DWORD pid = 0;
            if (window && owned && ::GetWindowThreadProcessId(window, &pid) &&
                pid == GetCurrentProcessId() &&
                reinterpret_cast<HICON>(::SendMessageW(window, WM_GETICON, ICON_SMALL, 0)) == owned)
                ::SendMessageW(window, WM_SETICON, ICON_SMALL, reinterpret_cast<LPARAM>(original));
            window = NULL;
            original = NULL;
        }

        bool Apply(HWND target, HICON icon, Wide& result, const wchar_t* name)
        {
            if (!target || !icon) return false;
            window = target;
            original = reinterpret_cast<HICON>(::SendMessageW(target, WM_SETICON, ICON_SMALL,
                                                              reinterpret_cast<LPARAM>(icon)));
            // WM_SETICON returns the old handle. ICON_SMALL2 is read-only.
            const auto smallIcon = reinterpret_cast<HICON>(::SendMessageW(target, WM_GETICON, ICON_SMALL, 0));
            const auto small2 = reinterpret_cast<HICON>(::SendMessageW(target, WM_GETICON, ICON_SMALL2, 0));
            wchar_t line[192] = {};
            swprintf_s(line, L"%s=%p icon=%p match=%d prev=%p small=%p small2=%p ",
                       name, target, icon, smallIcon == icon || small2 == icon, original, smallIcon, small2);
            result += line;
            return smallIcon == icon || small2 == icon;
        }
    };

    IconSlot tabSlot_, parentSlot_;
    HICON tabIcon_ = NULL;
    CComPtr<IDispatch> frameIcon_;
    std::string pendingIcon_;
    int pendingIconEntry_ = 0;

#if !defined(BUILD_LEGACY_X64) && !defined(BUILD_LEGACY_IE6)
    Wide faviconUrl_, faviconFile_;
    int faviconUrlEntry_ = 0;
    unsigned unsupportedFaviconCommands_ = 0;

    struct FaviconIco
    {
        BYTE bytes[22 + 40 + 1024 + 64] = {};
    };

    static Wide CanonicalFaviconUrl(const Wide& page)
    {
        if (!IsWebUrl(page)) return Wide();

        // IE11 looks up /favicon.ico on the page origin, even for CDN icons.
        const size_t authority = page.find(L"://") + 3;
        const size_t end = page.find_first_of(L"/?#", authority);
        const size_t userInfo = page.rfind(L'@', end);
        const size_t host = userInfo == Wide::npos ? authority : userInfo + 1;
        if (host >= page.size() || host == end || page[host] == L':') return Wide();

        // Keep the entire host and port together, including bracketed IPv6.
        return page.substr(0, authority) + page.substr(host, end - host) + L"/favicon.ico";
    }

    static FaviconIco MakeFaviconIco(const BYTE* pixels)
    {
        FaviconIco ico;
        auto& bytes = ico.bytes;
        // ICO header, one directory entry, then a 32-bit bottom-up DIB and AND mask.
        bytes[2] = bytes[4] = 1;
        bytes[6] = bytes[7] = 16;
        bytes[10] = 1;
        bytes[12] = 32;
        bytes[14] = 104;
        bytes[15] = 4;
        bytes[18] = 22;
        bytes[22] = 40;
        bytes[26] = 16;
        bytes[30] = 32;
        bytes[34] = 1;
        bytes[36] = 32;
        for (unsigned y = 0; y != 16; ++y)
        {
            for (unsigned x = 0; x != 16; ++x)
            {
                const BYTE* pixel = pixels + 4 * (y * 16 + x);
                // Vega sends premultiplied BGRA in the ICO's bottom-up order.
                BYTE* out = bytes + 62 + 4 * (y * 16 + x);
                const unsigned alpha = pixel[3];
                out[3] = pixel[3];
                if (alpha)
                {
                    for (unsigned c = 0; c != 3; ++c)
                        out[c] = static_cast<BYTE>(std::min(255u, (pixel[c] * 255u + alpha / 2) / alpha));
                }
                else
                    bytes[1086 + y * 4 + x / 8] |= static_cast<BYTE>(0x80 >> (x % 8));
            }
        }

        return ico;
    }

    static HRESULT WriteFaviconFile(const FaviconIco& ico, const Wide& privateProfile, Wide& path, Wide& url)
    {
        const auto& bytes = ico.bytes;
        const Wide base = JadeInPrivate() ? privateProfile : IsLowIntegrity() || JadeOS().container
            ? ProtectedProfileParent() : ProfileParent();
        if (base.empty()) return E_ACCESSDENIED;
        const Wide folder = base + L"\\Favicons";
        for (const auto* dir : {&base, &folder})
            if (!CreateDirectoryW(dir->c_str(), NULL) && GetLastError() != ERROR_ALREADY_EXISTS)
                return HRESULT_FROM_WIN32(GetLastError());

        static LONG serial = 0;
        const Wide candidate = folder + L"\\tab-" + std::to_wstring(GetCurrentProcessId()) +
            L"-" + std::to_wstring(GetTickCount()) + L"-" +
            std::to_wstring(InterlockedIncrement(&serial)) + L".ico";
        wchar_t fileUrl[INTERNET_MAX_URL_LENGTH] = {};
        DWORD length = _countof(fileUrl);
        const auto toUrl = reinterpret_cast<decltype(&UrlCreateFromPathW)>(
            GetProcAddress(GetModuleHandleW(L"shlwapi.dll"), "UrlCreateFromPathW"));
        if (!toUrl) return E_NOTIMPL;
        const HRESULT hr = toUrl(candidate.c_str(), fileUrl, &length, 0);
        if (FAILED(hr)) return hr;
        Handle file(CreateFileW(candidate.c_str(), GENERIC_WRITE, FILE_SHARE_READ,
                                NULL, CREATE_NEW, FILE_ATTRIBUTE_TEMPORARY, NULL));
        if (!file.valid()) return HRESULT_FROM_WIN32(GetLastError());
        DWORD written = 0;
        const BOOL ok = WriteFile(file.get(), bytes, sizeof(bytes), &written, NULL);
        const DWORD error = ok ? ERROR_WRITE_FAULT : GetLastError();
        file.reset();
        if (!ok || written != sizeof(bytes))
        {
            DeleteFileW(candidate.c_str());
            return HRESULT_FROM_WIN32(error);
        }
        path = candidate;
        url = fileUrl;
        return S_OK;
    }

    static HRESULT StoreFaviconViaDesktop(IDispatch* broker, const Wide& url,
                                          const FaviconIco& ico, FaviconCacheStatus& status)
    {
        CComVariant args[2];
        args[0].parray = SafeArrayCreateVector(VT_UI1, 0, sizeof(ico.bytes));
        if (!args[0].parray) return E_OUTOFMEMORY;
        args[0].vt = VT_ARRAY | VT_UI1;
        memcpy(args[0].parray->pvData, ico.bytes, sizeof(ico.bytes));
        args[1].bstrVal = SysAllocStringLen(url.data(), static_cast<UINT>(url.size()));
        if (!args[1].bstrVal) return E_OUTOFMEMORY;
        args[1].vt = VT_BSTR;
        DISPPARAMS params = {args, NULL, _countof(args), 0};
        CComVariant reply;
        const HRESULT hr = broker->Invoke(kStoreFavicon, IID_NULL, LOCALE_INVARIANT,
                                           DISPATCH_METHOD, &params, &reply, NULL, NULL);
        if (FAILED(hr)) return hr;
        SAFEARRAY* results = reply.vt == (VT_ARRAY | VT_UI4) ? reply.parray : NULL;
        if (!results || SafeArrayGetDim(results) != 1 ||
            SafeArrayGetElemsize(results) != sizeof(ULONG) || !results->pvData ||
            results->rgsabound[0].cElements != 3 || results->rgsabound[0].lLbound)
            return E_UNEXPECTED;
        const auto* codes = static_cast<const ULONG*>(results->pvData);
        status = {codes[0], codes[1], codes[2]};
        return S_OK;
    }

    HRESULT DeliverIeFavicon(const BYTE* pixels, HWND view, IWebBrowser2* browser,
                             IOleClientSite* site, Wide& detail, Wide& cacheDetail)
    {
        const auto field = [&detail](const wchar_t* name, HRESULT hr) {
            wchar_t value[96] = {};
            swprintf_s(value, L"%s=%08X ", name, static_cast<unsigned>(hr));
            detail += value;
        };
        const auto* owner = activeView_;
        const int entry = lastCommitEntry_;
        const HICON icon = tabIcon_;
        const Wide page = currentUrl_;
        const auto stillCurrent = [&] {
            return !closing_ && activeView_ == owner && entry == lastCommitEntry_ &&
                icon == tabIcon_ && page == currentUrl_ && ::IsWindowVisible(view);
        };

        const FaviconIco ico = MakeFaviconIco(pixels);
        const Wide cacheUrl = entry == faviconUrlEntry_ && IsFaviconCacheUrl(faviconUrl_)
            ? CanonicalFaviconUrl(page) : Wide();
        FaviconCacheStatus cache;
        const wchar_t* route = L"skipped";
        HRESULT brokerStatus = S_OK;
        const bool validUrl = IsFaviconCacheUrl(cacheUrl);
        const bool inPrivate = JadeInPrivate();
        if (inPrivate)
            route = L"inprivate";
        else if (validUrl && IsFaviconIco(ico.bytes, sizeof(ico.bytes)))
        {
            CComPtr<IDispatch> broker = frameIcon_;
            // IE7 reads the Low cache of this process, like its history.
            if (!broker && IeHostMajorVersion() != 7 && (IsLowIntegrity() || JadeOS().container))
                brokerStatus = CreateDesktopBroker(&broker, 5000);
            if (stillCurrent())
            {
                if (broker)
                {
                    route = L"desktop";
                    brokerStatus = StoreFaviconViaDesktop(broker, cacheUrl, ico, cache);
                }
                else
                {
                    route = L"direct";
                    cache = StoreFavicon(cacheUrl, ico.bytes, sizeof(ico.bytes));
                }
            }
        }
        else if (!cacheUrl.empty())
            cache.create = ERROR_INVALID_PARAMETER;

        wchar_t cacheStatus[192] = {};
        swprintf_s(cacheStatus,
            L" cache-route=%s cache-broker=%08X cache-create=%08X cache-write=%08X cache-commit=%08X",
            route, static_cast<unsigned>(brokerStatus), static_cast<unsigned>(cache.create),
            static_cast<unsigned>(cache.write), static_cast<unsigned>(cache.commit));
        cacheDetail = L" cache-url=";
        cacheDetail += inPrivate || cacheUrl.empty() ? L"(none)" : validUrl ? cacheUrl : L"(invalid)";
        cacheDetail += cacheStatus;
        if (!stillCurrent()) return E_ABORT;

        if (validUrl && !inPrivate)
        {
            const auto cacheInfo = reinterpret_cast<decltype(&GetUrlCacheEntryInfoW)>(
                GetProcAddress(GetModuleHandleW(L"wininet.dll"), "GetUrlCacheEntryInfoW"));
            DWORD size = 0;
            HRESULT hr = E_NOTIMPL;
            if (cacheInfo)
            {
                const BOOL ok = cacheInfo(cacheUrl.c_str(), NULL, &size);
                const DWORD error = ok ? ERROR_SUCCESS : GetLastError();
                hr = error == ERROR_INSUFFICIENT_BUFFER ? S_OK : HRESULT_FROM_WIN32(error);
            }
            field(L"icon-cache-lookup", hr);
        }

        // OLECMDID_SETFAVICON is an IE11 command. Older versions use the tab
        // window icon and the cached /favicon.ico stored above.
        if (IeHostMajorVersion() != 11)
            return route == Wide(L"skipped") || inPrivate ? S_FALSE : HRESULT_FROM_WIN32(cache.commit);

        if (IsWebUrl(page))
        {
            CComPtr<IUrlHistoryStg2> history;
            HRESULT hr = history.CoCreateInstance(CLSID_CUrlHistory, NULL, CLSCTX_INPROC_SERVER);
            if (SUCCEEDED(hr) && stillCurrent())
            {
                STATURL visit = {};
                visit.cbSize = sizeof(visit);
                hr = history->QueryUrl(page.c_str(), 0, &visit);
                CoTaskMemFree(visit.pwcsUrl);
                CoTaskMemFree(visit.pwcsTitle);
            }
            field(L"page-history-lookup", hr);
        }

        CComQIPtr<IOleCommandTarget> browserCommands(browser), siteCommands(site);
        CComQIPtr<IServiceProvider> services(site);
        CComPtr<IOleCommandTarget> shellCommands;
        HRESULT shell = services ? services->QueryService(SID_SShellBrowser, IID_PPV_ARGS(&shellCommands))
                                 : E_NOINTERFACE;
        if (!stillCurrent()) return E_ABORT;
        IOleCommandTarget* targets[] = {browserCommands, siteCommands, shellCommands};
        const wchar_t* names[] = {L"browser", L"site", L"shell"};
        const GUID* groups[] = {NULL, &CGID_Explorer, &CGID_ShellDocView};
        const wchar_t* groupNames[] = {L"default", L"Explorer", L"ShellDocView"};
        Wide url = cache.commit == ERROR_SUCCESS ? cacheUrl : Wide();
        HRESULT result = OLECMDERR_E_NOTSUPPORTED;
        for (unsigned t = 0; t != _countof(targets); ++t)
        {
            if (!targets[t])
            {
                field(names[t], t == 2 ? shell : E_NOINTERFACE);
                continue;
            }
            for (unsigned g = 0; g != _countof(groups); ++g)
            {
                const unsigned bit = 1u << (t * _countof(groups) + g);
                if (unsupportedFaviconCommands_ & bit) continue;
                if (!stillCurrent()) return E_ABORT;
                OLECMD cmd = {79, 0};
                const HRESULT query = targets[t]->QueryStatus(groups[g], 1, &cmd, NULL);
                const Wide name = Wide(names[t]) + L"." + groupNames[g];
                field((name + L".query").c_str(), query);
                if (query == S_OK) field(L"flags", static_cast<HRESULT>(cmd.cmdf));
                if (!stillCurrent()) return E_ABORT;
                if (query == OLECMDERR_E_NOTSUPPORTED || query == OLECMDERR_E_UNKNOWNGROUP ||
                    (query == S_OK && !(cmd.cmdf & OLECMDF_SUPPORTED)))
                {
                    unsupportedFaviconCommands_ |= bit;
                    continue;
                }
                if (query != S_OK || !(cmd.cmdf & OLECMDF_ENABLED))
                {
                    result = query == S_OK ? OLECMDERR_E_DISABLED : query;
                    continue;
                }
                if (url.empty())
                {
                    const HRESULT hr = WriteFaviconFile(ico, profile_, faviconFile_, url);
                    field(L"local-ico", hr);
                    if (FAILED(hr)) return hr;
                }
                CComVariant arg(url.c_str());
                result = targets[t]->Exec(groups[g], cmd.cmdID, OLECMDEXECOPT_DONTPROMPTUSER, &arg, NULL);
                field((name + L".exec").c_str(), result);
                if (!stillCurrent()) return E_ABORT;
                if (result == S_OK) return S_OK;
                if (result == OLECMDERR_E_NOTSUPPORTED || result == OLECMDERR_E_UNKNOWNGROUP)
                    unsupportedFaviconCommands_ |= bit;
            }
        }
        return result;
    }
#endif

    void ReplayIcon(HWND view, IWebBrowser2* browser, IOleClientSite* site)
    {
        if (pendingIcon_.empty() || closing_ || !view || !::IsWindowVisible(view)) return;
        std::string pixels;
        pixels.swap(pendingIcon_);
        if (pendingIconEntry_ != lastCommitEntry_) return;
        AddRef();
        SetTabIcon(pixels, view, true, browser, site);
        Release();
    }

    void SetTabIcon(const std::string& hex, HWND view = NULL, bool replay = false,
                    IWebBrowser2* browser = NULL, IOleClientSite* site = NULL)
    {
        pendingIcon_.clear();
        pendingIconEntry_ = 0;
#if !defined(BUILD_LEGACY_X64) && !defined(BUILD_LEGACY_IE6)
        const CComPtr<IWebBrowser2> iconBrowser(browser);
        const CComPtr<IOleClientSite> iconSite(site);
        if (!faviconFile_.empty())
        {
            DeleteFileW(faviconFile_.c_str());
            faviconFile_.clear();
        }
#else
        (void)browser;
        (void)site;
#endif
        const auto create = reinterpret_cast<decltype(&::CreateIcon)>(
            GetProcAddress(GetModuleHandleW(L"user32.dll"), "CreateIcon"));
        const auto destroy = reinterpret_cast<decltype(&::DestroyIcon)>(
            GetProcAddress(GetModuleHandleW(L"user32.dll"), "DestroyIcon"));
        if (!create || !destroy) return;
        HICON next = NULL;
        BYTE pixels[16 * 16 * 4], mask[16 * 2] = {};
        if (!hex.empty())
        {
            if (hex.size() != sizeof(pixels) * 2 || hex.find_first_not_of("0123456789abcdef") != hex.npos)
                return;
            const auto nibble = [](char c) { return c <= '9' ? c - '0' : c - 'a' + 10; };
            for (size_t i = 0; i < sizeof(pixels); ++i)
                pixels[i] = static_cast<BYTE>(16 * nibble(hex[2*i]) + nibble(hex[2*i+1]));
            for (size_t i = 0; i < 256; ++i)
                if (!pixels[i*4+3]) mask[i/8] |= static_cast<BYTE>(0x80 >> (i%8));
            next = create(NULL, 16, 16, 1, 32, mask, pixels);
            if (!next) { Trace(L"Jade favicon CreateIcon", GetLastError()); return; }
        }
        tabSlot_.Restore(tabIcon_);
        parentSlot_.Restore(tabIcon_);
        if (tabIcon_) destroy(tabIcon_);
        tabIcon_ = next;
        CComPtr<IDispatch> old;
        old.Attach(frameIcon_.Detach());
        old.Release();
        if (!next || tabIcon_ != next || closing_) return;

        HWND target = NULL, parent = NULL, remote = NULL;
        Wide detail = replay ? L"replay " : L"";
        for (HWND w = view; w; w = ::GetParent(w))
        {
            DWORD pid = 0;
            wchar_t cls[64] = {};
            if (!::GetWindowThreadProcessId(w, &pid) || pid != GetCurrentProcessId() ||
                !::GetClassNameW(w, cls, _countof(cls))) break;
            if (!_wcsicmp(cls, L"Shell DocObject View")) target = w;
            if (!_wcsicmp(cls, L"TabWindowClass"))
            {
                target = w;
                HWND candidate = ::GetParent(w);
                // IE8 and later keep the tab strip in a separate frame process.
                if (IeHostMajorVersion() >= 8 && JadeOS().major >= 6 && candidate &&
                    ::GetClassNameW(candidate, cls, _countof(cls)) &&
                    (!_wcsicmp(cls, L"Frame Tab") || !_wcsicmp(cls, L"TabWindowClass")))
                {
                    if (::GetWindowThreadProcessId(candidate, &pid) && pid == GetCurrentProcessId())
                        parent = candidate;
                    else
                        remote = candidate;
                }
                break;
            }
            if (!_wcsicmp(cls, L"IEFrame")) break;
        }
        bool applied = tabSlot_.Apply(target, next, detail, L"tab");
        if (parentSlot_.Apply(parent, next, detail, L"parent")) applied = true;

        HRESULT result = applied ? S_OK : S_FALSE;
#if !defined(BUILD_LEGACY_X64) && !defined(BUILD_LEGACY_IE6)
        if (remote && target && tabIcon_ == next && !closing_)
        {
            // The frame process owns this tab's parent. Pass pixels, never a
            // low-integrity USER handle. Keep the broker's icon alive per tab.
            CComPtr<IDispatch> broker;
            const HRESULT activation = CreateDesktopBroker(&broker, 5000);
            wchar_t line[96] = {};
            swprintf_s(line, L"remote=%p CoCreate(IDispatch)=%08X ", remote, static_cast<unsigned>(activation));
            detail += line;
            result = activation;
            if (broker && tabIcon_ == next && !closing_)
            {
                const Wide pixelsW(hex.begin(), hex.end());
                CComVariant args[2];
                args[0].vt = VT_UI4;
                args[0].ulVal = static_cast<ULONG>(reinterpret_cast<ULONG_PTR>(target));
                args[1] = pixelsW.c_str();
                DISPPARAMS params = {args, NULL, 2, 0};
                CComVariant response;
                detail += L"Invoke(9) ";
                result = broker->Invoke(9, IID_NULL, LOCALE_INVARIANT, DISPATCH_METHOD,
                                        &params, &response, NULL, NULL);
                if (response.vt == VT_BSTR && response.bstrVal) detail += response.bstrVal;
                if (SUCCEEDED(result) && tabIcon_ == next && !closing_)
                    frameIcon_.Attach(broker.Detach());
            }
        }
#else
        (void)remote;
#endif
        if (!target) detail += L"no-tab-window";
#if !defined(BUILD_LEGACY_X64) && !defined(BUILD_LEGACY_IE6)
        if (IeHostMajorVersion() >= 7 && tabIcon_ == next && !closing_)
        {
            Wide cacheDetail;
            const HRESULT command = DeliverIeFavicon(pixels, view, iconBrowser, iconSite, detail, cacheDetail);
            wchar_t status[48] = {};
            swprintf_s(status, L"window-status=%08X ", static_cast<unsigned>(result));
            Trace(L"Jade favicon delivery", command, Wide(status) + detail + cacheDetail);
            return;
        }
#endif
        Trace(L"Jade favicon delivery", result, detail);
    }

    HWND tabHwnd_;
    HWND shellHwnd_;
    Wide sessionId_;
    Wide profile_;
    Handle pipe_;
    Handle job_;
    Handle guardStop_;
    Handle process_;
    Handle profileLock_;
    Wide startupState_;
    bool startupStateRestricted_ = false;
    bool startupPending_ = false;
    BrowserLease lease_;
    DWORD browserPid_;
    DWORD started_;
    std::string incoming_;
    std::string outgoing_;
    bool pipeConnected_;
    bool fallbackPending_;
    Wide currentUrl_;
    Wide pageTitle_;
    Wide tlsSummary_;
    bool canGoBack_;
    bool canGoForward_;
    int travelDirection_ = 0;
    struct Page { Wide url, title; int nav_entry_id = 0; };
    std::vector<Page> history_{Page{}};
    int current_history_index_;
    int searchForwardEntry_ = 0;
    bool externalNavigation_ = false;
    bool HasPage(int index) const
    {
        return index >= 0 && static_cast<size_t>(index) < history_.size();
    }
    int EntryId(int index) const
    {
        return HasPage(index) ? history_[index].nav_entry_id : 0;
    }
    int KnownPosition(int id) const
    {
        if (id > 0)
            for (int i = 0; HasPage(i); ++i)
                if (EntryId(i) == id) return i;
        return -1;
    }
    int TravelIndex() const
    {
        return pendingIndex_ >= 0 ? pendingIndex_ : current_history_index_;
    }
    bool ReportedTravel(bool back, int entryId) const
    {
        // Vega may reconstruct an evicted MSN landing page after Bing in its
        // physical history. The existing Jade pair retains its logical order.
        if (searchForwardEntry_ > 0 && EntryId(1) == searchForwardEntry_)
        {
            if (entryId == EntryId(0)) return !back;
            if (entryId == searchForwardEntry_ && !EntryId(2)) return back;
        }
        if (lastCommitSequence_) return back ? vegaBack_ : vegaForward_;
        return EntryId(current_history_index_ + (back ? -1 : 1)) != 0;
    }
    bool CanTravel(bool back) const
    {
        const int cursor = TravelIndex();
        const int committedEntry = pendingIndex_ < 0 && lastCommitEntry_
            ? lastCommitEntry_ : EntryId(cursor);
        return ReportedTravel(back, committedEntry) &&
            EntryId(cursor + (back ? -1 : 1)) != 0;
    }
    void AppendPage()
    {
        history_.resize(current_history_index_ + 1);
        history_.emplace_back();
        ++current_history_index_;
    }
    Wide expectedNavUrl_;
    int pending_travel_log_entry_id_ = 0;
    int pendingIndex_ = -1;
    enum class TravelPhase {
        Initial, NewEntry, SameDocumentNewEntry, Replace, Reload,
        NativeTraversal, VegaTraversal, RestoreAfterReattach
    };
    TravelPhase phase_ = TravelPhase::Initial;
    unsigned travelSequence_ = 0;
    unsigned pendingTravelSequence_ = 0;
    unsigned lastCommitSequence_ = 0;
    int lastCommitEntry_ = 0;
    bool vegaBack_ = false, vegaForward_ = false;
    int pendingTravelEntry_ = 0;
    Wide pendingTravelUrl_;
    bool reloadQuiet_ = false;
    int securityLock_ = -1; // Unknown until Vega reports the committed page.
    CertificateProbe* certificate_ = NULL;
    TextNotification* notification_ = NULL;
    std::set<Wide> certificateHosts_; // Already asked through WinInet.
    std::vector<std::string> vegaCertificates_; // DER, the page's own first.
    Wide vegaOrigin_;
    Wide zoneUrl_;
    unsigned zoneQueries_ = 0;
    Wide hoverUrl_, loadText_, statusShown_;
    bool loading_ = false, loadingShown_ = false; // Vega's state and IE's copy.
    int progress_ = 0, progressShown_ = 0;
    struct DepartingSnapshot {
        Wide sessionId;
        Wide url;
        Wide title;
        int entryId = 0;
        int historyIndex = 0;
        bool active = false;
    };
    DepartingSnapshot departing_;
    void CancelTravel()
    {
        pending_travel_log_entry_id_ = 0;
        pendingIndex_ = -1;
    }
    HWND siteWindow_ = NULL;
    DWORD parkedAt_ = 0;
    DWORD lastSettingsPoll_ = 0;
    ULONGLONG settingsRevision_ = JadeSettingsRevision();
    Wide permissionsRevision_ = JadeSetting(L"PermissionsRevision", L"");
    Wide updateRequest_ = JadeSetting(L"UpdateLists", L"");
    DWORD systemColors_ = 0;
    struct AddressUpdate { Wide url; bool addEntry; int entryId = 0; int restoreIndex = -1; char kind = 0; };
    int incomingEntry_ = 0;
    char incomingKind_ = 0;
    std::deque<AddressUpdate> updates_;
    bool notifying_ = false;
    Wide eventUrl_;
    Wide savingUrl_;
    bool hadFocusWhenParked_ = false;
    bool restoreBrowserFocus_;
    bool securityLogged_ = false;
    std::set<DWORD> failedInputThreads_;
    bool inDestructor_;
    bool closing_ = false;
    bool ie8_ = false;
    bool profileBusy_ = false;
    bool waitingForProfile_ = false;
    bool separateProfile_ = false;
    DWORD profileWaitStart_ = 0;
    DWORD historyCheck_ = 0;
    bool historyClosed_ = false;
    bool deferDeleteToFinalMessage_;
    FrameControl* activeView_;
};

namespace
{
    // True when IE can find the certificate now. Otherwise starts one lookup.
    bool PrepareCertificate(TabSession& tab)
    {
        const Wide& url = tab.currentUrl_;
        if (!HasPrefix(url, L"https://")) return false;
        if (HasWindowsCertificate(url)) return true;
        if (tab.certificate_) return false;

        URL_COMPONENTSW parts = {sizeof(parts)};
        parts.dwHostNameLength = 1;
        const auto crack = reinterpret_cast<decltype(&::InternetCrackUrlW)>(
            GetProcAddress(GetModuleHandleW(L"wininet.dll"), "InternetCrackUrlW"));
        if (!crack || !crack(url.c_str(), 0, 0, &parts) || !parts.lpszHostName || !parts.dwHostNameLength)
            return false;
        const Wide host(parts.lpszHostName, parts.dwHostNameLength);
        if (!tab.certificateHosts_.insert(host + L":" + std::to_wstring(parts.nPort)).second) return false;

        std::unique_ptr<CertificateProbe> probe(new(std::nothrow) CertificateProbe);
        if (!probe) return false;
        probe->host = host;
        probe->port = parts.nPort;
        probe->exitThread = reinterpret_cast<decltype(&::FreeLibraryAndExitThread)>(
            GetProcAddress(GetModuleHandleW(L"kernel32.dll"), "FreeLibraryAndExitThread"));
        // IE can unload this DLL while the connection is still pending.
        wchar_t path[MAX_PATH] = {};
        const DWORD length = GetModuleFileNameW(_AtlBaseModule.GetModuleInstance(), path, _countof(path));
        if (length && length < _countof(path)) probe->module = LoadLibraryW(path);
        if (!probe->exitThread || !probe->module) return false;
        const Handle thread(CreateThread(NULL, 0, RunCertificateProbe, probe.get(), 0, NULL));
        if (!thread.valid())
        {
            FreeLibrary(probe->module);
            return false;
        }
        tab.certificate_ = probe.release();
        return false;
    }

    std::vector<std::string> SplitFields(const std::string& text)
    {
        std::vector<std::string> fields;
        for (size_t from = 0, end = 0; end != std::string::npos; from = end + 1)
        {
            end = text.find('|', from);
            fields.push_back(text.substr(from, end - from));
        }
        return fields;
    }

    // CERTIFICATE|INDEX|COUNT|ORIGIN|BASE64, the page's own certificate first.
    void ReceiveCertificate(const std::string& message, TabSession& tab)
    {
        const std::vector<std::string> fields = SplitFields(message);
        const size_t index = fields.size() == 5 ? strtoul(fields[1].c_str(), NULL, 10) : 0;
        const size_t count = fields.size() == 5 ? strtoul(fields[2].c_str(), NULL, 10) : 0;
        Wide origin;
        if (count && count <= 6 && DecodeUtf8(fields[3], origin) && HasPrefix(origin, L"https://") &&
            origin.back() == L'/')
        {
            origin.resize(origin.size() - 1);
            if (!index)
            {
                WithdrawPageCertificate(&tab);
                tab.vegaCertificates_.clear();
                tab.vegaOrigin_ = origin;
            }
            int size = static_cast<int>(fields[4].size());
            std::string certificate(size + 1, '\0');
            if (index < count && index == tab.vegaCertificates_.size() && origin == tab.vegaOrigin_ &&
                Base64Decode(fields[4].c_str(), size, reinterpret_cast<BYTE*>(&certificate[0]), &size) && size > 0)
            {
                certificate.resize(size);
                tab.vegaCertificates_.push_back(certificate);
                return;
            }
        }
        tab.vegaCertificates_.clear();
        tab.vegaOrigin_.clear();
    }

    // Makes Vega's validated chain visible to IE for the current page.
    bool PublishPageCertificate(TabSession& tab)
    {
        {
            CComCritSecLock<CComAutoCriticalSection> lock(g_certificateLock);
            for (const auto& page : g_pageCertificates)
                if (page.tab == &tab && SameOrigin(page.origin, tab.currentUrl_.c_str())) return true;
        }
        WithdrawPageCertificate(&tab);
        if (tab.vegaCertificates_.empty() || !SameOrigin(tab.vegaOrigin_, tab.currentUrl_.c_str()) ||
            !ServePageCertificates()) return false;
        const PCCERT_CHAIN_CONTEXT chain = BuildCertificateChain(tab.vegaCertificates_);
        if (!chain)
        {
            Trace(L"Jade page certificate chain", GetLastError());
            return false;
        }
        const PageCertificate page = {&tab, tab.vegaOrigin_, chain};
        CComCritSecLock<CComAutoCriticalSection> lock(g_certificateLock);
        g_pageCertificates.push_back(page);
        return true;
    }

    // The hovered link, else the loading stage. Never log this text.
    void ShowStatusText(IOleInPlaceFrame* frame, FrameBho* owner, const Wide& ticket, TabSession& tab,
                        bool again = false)
    {
        const Wide text = !tab.hoverUrl_.empty() ? tab.hoverUrl_ : tab.loading_ ? tab.loadText_ : Wide();
        // An empty text leaves the line to IE after the one call that clears it.
        if (text == tab.statusShown_ && (!again || text.empty())) return;
        tab.statusShown_ = text;
        const CComPtr<IOleInPlaceFrame> line(frame); // IE raises StatusTextChange.
        if (line) line->SetStatusText(text.c_str());
        else if (owner && !text.empty()) owner->PublishStatus(ticket, text);
        else if (owner) owner->PublishUrl(ticket, tab.currentUrl_);
    }

    // The commands that MSHTML sends while it loads a page by itself. IE turns
    // SETDOWNLOADSTATE into DownloadBegin and DownloadComplete, which drive the
    // tab animation, and the other two into ProgressChange for the progress bar.
    void ShowLoading(IOleInPlaceSite* site, IOleClientSite* client, IWebBrowser2* browser,
                     TabSession& tab, bool loading)
    {
        CComQIPtr<IOleCommandTarget> commands(site);
        if (!commands) commands = client;
        if (!commands) commands = browser;
        if (!commands || (!loading && !tab.loadingShown_)) return;
        tab.AddRef(); // IE raises events from inside these calls.
        struct ReleaseTab { TabSession& tab; ~ReleaseTab() { tab.Release(); } } hold = {tab};
        const auto send = [&](DWORD command, LONG value) {
            CComVariant argument(value);
            return commands->Exec(NULL, command, OLECMDEXECOPT_DONTPROMPTUSER, &argument, NULL); };
        if (loading != tab.loadingShown_)
        {
            tab.loadingShown_ = loading;
            tab.progressShown_ = 0;
            const HRESULT hr = send(OLECMDID_SETDOWNLOADSTATE, loading);
            Trace(L"Jade IE loading state", hr, loading ? L"loading" : L"complete");
            if (loading != tab.loadingShown_) return;
            send(loading ? OLECMDID_SETPROGRESSMAX : OLECMDID_SETPROGRESSPOS, loading ? 100 : -1);
        }
        const int progress = (std::max)(tab.progress_, 5);
        if (!loading || !tab.loadingShown_ || progress <= tab.progressShown_) return;
        tab.progressShown_ = progress;
        send(OLECMDID_SETPROGRESSPOS, progress);
    }

    // Names arrive as hexadecimal UTF-8, so they cannot contain a separator.
    bool DecodeHexText(const std::string& hex, Wide& text)
    {
        std::string bytes;
        if (hex.size() % 2 || hex.find_first_not_of("0123456789ABCDEF") != std::string::npos) return false;
        for (size_t i = 0; i < hex.size(); i += 2)
            bytes.push_back(static_cast<char>(strtoul(hex.substr(i, 2).c_str(), NULL, 16)));
        return DecodeUtf8(bytes, text);
    }

    // TOKEN|X|Y|WIDTH|HEIGHT|NAME..., with the field in pixels of Vega's page window.
    void ShowLoginList(const std::string& request, TabSession& tab, FrameControl* control, HWND view,
                       HWND child, bool shown, const std::function<void(const std::string&)>& answer)
    {
        const std::vector<std::string> fields = SplitFields(request);
        const std::string& token = fields[0];
        if (token.size() != 32 ||
            token.find_first_not_of("0123456789ABCDEFabcdef") != std::string::npos) return;
        std::vector<Wide> names;
        for (size_t i = 5; i < fields.size() && names.size() < 20; ++i)
        {
            Wide name;
            if (!DecodeHexText(fields[i], name) || name.empty()) break;
            names.push_back(name);
        }
        HWND page = NULL;
        if (child) ::EnumChildWindows(child, FindRendererInput, reinterpret_cast<LPARAM>(&page));
        if (!page) page = child;
        RECT client = {}, field = {};
        const bool usable = shown && page && names.size() + 5 == fields.size() && !names.empty() &&
            !JadeInPrivate() && ::GetClientRect(page, &client);
        if (usable)
        {
            const RECT asked = {atoi(fields[1].c_str()), atoi(fields[2].c_str()),
                atoi(fields[1].c_str()) + (std::min)(atoi(fields[3].c_str()), 10000),
                atoi(fields[2].c_str()) + (std::min)(atoi(fields[4].c_str()), 10000)};
            // The page chooses the field, so keep the list next to a visible one.
            if (::IntersectRect(&field, &asked, &client))
                ::MapWindowPoints(page, NULL, reinterpret_cast<POINT*>(&field), 2);
        }
        TabSession* const owner = &tab;
        const bool opened = usable && !::IsRectEmpty(&field) && tab.loginList_.Open(view, field, token, names,
            [owner, control, token, answer](int row)
            {
                owner->loginList_.Close();
                if (owner->activeView_ != control) return; // The view may be gone.
                answer(row < 0 ? "LOGIN_END|" + token : "LOGIN_PICK|" + token + "|" + std::to_string(row));
            });
        Trace(L"Jade saved login list", opened ? ERROR_SUCCESS : ERROR_CANCELLED,
            L"entries=" + std::to_wstring(names.size()));
        if (!opened)
        {
            tab.loginList_.Close();
            answer("LOGIN_END|" + token);
        }
    }

    // Reports the lock with the ShellDocView command that MSHTML itself uses.
    // It carries a SECURELOCKCODE only. IE asks WinInet for the certificate, and
    // any organization name. Vega's chain is the fallback, without a name.
    void ShowSecurityLock(IOleInPlaceSite* site, IOleClientSite* client, IWebBrowser2* browser,
                          TabSession* tab, bool renew = false)
    {
        if (!tab || tab->securityLock_ < 0) return;
        const DWORD kSetSecurityLock = 37;
        const int state = tab->securityLock_;
        const bool windows = state > 0 && PrepareCertificate(*tab);
        const bool vega = !windows && state == 2 && PublishPageCertificate(*tab);
        if (!vega) WithdrawPageCertificate(tab);
        const wchar_t* const names[] = {L"site", L"client", L"browser"};
        const CComQIPtr<IOleCommandTarget> targets[] = {
            CComQIPtr<IOleCommandTarget>(site), CComQIPtr<IOleCommandTarget>(client),
            CComQIPtr<IOleCommandTarget>(browser)};
        HRESULT hr = E_NOINTERFACE;
        Wide details = state == 2 ? L"secure" : state == 1 ? L"mixed" : L"not secure";
        details += windows ? L" certificate=windows" : vega ? L" certificate=vega" : state ? L" certificate=no" : L"";
        for (unsigned i = 0; i != _countof(targets) && FAILED(hr); ++i)
        {
            if (targets[i])
            {
                // IE looks for the certificate only when the lock changes.
                CComVariant none(static_cast<LONG>(0)), lock(static_cast<LONG>(state));
                if (renew) targets[i]->Exec(&CGID_ShellDocView, kSetSecurityLock,
                    OLECMDEXECOPT_DODEFAULT, &none, NULL);
                hr = targets[i]->Exec(&CGID_ShellDocView, kSetSecurityLock,
                    OLECMDEXECOPT_DODEFAULT, &lock, NULL);
            }
            wchar_t result[40];
            swprintf_s(result, L" %s=0x%08lX", names[i], static_cast<DWORD>(targets[i] ? hr : E_NOINTERFACE));
            details += result;
        }
        Trace(L"Jade IE security lock", static_cast<DWORD>(hr), details);
    }

    // IE asks the document for its zone with this Explorer command, SBCMDID_MIXEDZONE.
    // The frame sends it without arguments to make the status bar ask again.
    const DWORD kPageZone = 39;

    DWORD PageZone(const Wide& url)
    {
        // The zone that Windows assigns to the address, as for an MSHTML page.
        typedef HRESULT (WINAPI* CreateManager)(IServiceProvider*, IInternetSecurityManager**, DWORD);
        const auto create = reinterpret_cast<CreateManager>(
            GetProcAddress(GetModuleHandleW(L"urlmon.dll"), "CoInternetCreateSecurityManager"));
        CComPtr<IInternetSecurityManager> manager;
        DWORD zone = URLZONE_INTERNET;
        if (!IsWebUrl(url) || !create || FAILED(create(NULL, &manager, 0)) || !manager ||
            manager->MapUrlToZone(url.c_str(), &zone, 0) != S_OK || zone == URLZONE_LOCAL_MACHINE)
            return URLZONE_INTERNET;
        return zone;
    }

    void RefreshZone(IOleInPlaceSite* site, TabSession& tab)
    {
        tab.AddRef();
        struct ReleaseTab { TabSession& tab; ~ReleaseTab() { tab.Release(); } } hold = {tab};
        const unsigned queries = tab.zoneQueries_;
        CComQIPtr<IServiceProvider> services(site);
        CComPtr<IShellBrowser> top;
        if (services) services->QueryService(SID_STopLevelBrowser, IID_PPV_ARGS(&top));
        CComQIPtr<IOleCommandTarget> frame(top), document(site);
        const HRESULT hr = frame ? frame->Exec(&CGID_Explorer, kPageZone, 0, NULL, NULL) : E_NOINTERFACE;
        const HRESULT own = FAILED(hr) && queries == tab.zoneQueries_ && document ?
            document->Exec(&CGID_Explorer, kPageZone, 0, NULL, NULL) : S_FALSE;
        // IE has no result for this command and returns OLECMDERR_E_NOTSUPPORTED
        // even after it has read the zone. The question itself is the proof.
        const bool asked = queries != tab.zoneQueries_;
        wchar_t details[80] = L"zone read";
        if (!asked) swprintf_s(details, L"zone not read frame=0x%08lX site=0x%08lX",
            static_cast<DWORD>(hr), static_cast<DWORD>(own));
        Trace(L"Jade IE zone refresh", static_cast<DWORD>(asked ? S_OK : hr), details);
    }

    TabSession* GetOrCreateSession(HWND tabHwnd)
    {
        CComCritSecLock<CComAutoCriticalSection> lock(g_sessionsLock);
        std::map<HWND, TabSession*>::iterator it = g_tabSessions.find(tabHwnd);
        if (it != g_tabSessions.end())
        {
            it->second->AddRef();
            return it->second;
        }
        TabSession* created = new TabSession(tabHwnd);
        created->AddRef(); // Reference owned by g_tabSessions map
        created->AddRef(); // Reference owned by caller
        g_tabSessions[tabHwnd] = created;
        return created;
    }
}

void CloseShellForSite(HWND site)
{
    if (!site) return;
    TabSession* session = NULL;
    {
        CComCritSecLock<CComAutoCriticalSection> lock(g_sessionsLock);
        for (const auto& tab : g_tabSessions)
        {
            if (GetWindowThreadProcessId(tab.second->m_hWnd, NULL) == GetCurrentThreadId() &&
                tab.second->siteWindow_ == site)
            {
                session = tab.second;
                session->AddRef();
                break;
            }
        }
    }
    if (session)
    {
        session->TerminateShell();
        session->Release();
    }
}

FrameControl::FrameControl() : owner_(NULL), session_(NULL),
    docObjectMode_(false), historyRestored_(false), viewShown_(false), navDispatched_(false),
    restoredNavIndex_(0), child_(NULL),
    browserPid_(0), started_(0), pipeConnected_(false),
    fallbackPending_(false), binding_(false), launchAttempted_(false), urlCommitted_(false)
{
    m_bWindowOnly = TRUE;
    SetRectEmpty(&viewRect_);
}

HRESULT FrameControl::FinalConstruct()
{
    LogDiagnostic(this, L"DocObject FinalConstruct");
    return S_OK;
}

bool IsDocObjectBindActive()
{
    CComCritSecLock<CComAutoCriticalSection> lock(docObjectCallsLock);
    return docObjectCalls.find(GetCurrentThreadId()) != docObjectCalls.end();
}

void NoteDocObjectTeardown()
{
    CComCritSecLock<CComAutoCriticalSection> lock(docObjectCallsLock);
    ++docObjectTeardowns[GetCurrentThreadId()];
}

DWORD DocObjectTeardownCount()
{
    CComCritSecLock<CComAutoCriticalSection> lock(docObjectCallsLock);
    const std::map<DWORD, DWORD>::const_iterator count = docObjectTeardowns.find(GetCurrentThreadId());
    return count == docObjectTeardowns.end() ? 0 : count->second;
}

#ifndef BUILD_LEGACY_IE6
namespace
{
    // Chrome Frame's IE7-9 address bar ABI (html_private_window_impl.h).
    // Webevnts.h supplies the corresponding event URL service.
    MIDL_INTERFACE("3050F6DC-98B5-11CF-BB82-00AA00BDCE0B")
    IHTMLPrivateWindow : public IUnknown
    {
        STDMETHOD(SuperNavigate)(BSTR, BSTR, BSTR, BSTR, VARIANT*, VARIANT*, ULONG) = 0;
        STDMETHOD(GetPendingUrl)(BSTR*) = 0;
        STDMETHOD(SetPICSTarget)(IOleCommandTarget*) = 0;
        STDMETHOD(PICSComplete)(int) = 0;
        STDMETHOD(FindWindowByName)(LPCWSTR, IHTMLWindow2**) = 0;
        STDMETHOD(GetAddressBarUrl)(BSTR*) = 0;
    };

    // COM tear-off. IE must see the document's identity and IPersistHistory
    // when it queries the event window. No Trident DOM is exposed.
    class NavigationWindow final : public IHTMLWindow2, public IHTMLPrivateWindow,
        public IWebBrowserEventsUrlService
    {
        CComPtr<IModernIEFrame> document_;
        const Wide& url_;
        LONG refs_ = 1;

    public:
        NavigationWindow(IModernIEFrame* document, const Wide& url) : document_(document), url_(url) {}

        STDMETHOD(QueryInterface)(REFIID iid, void** out) override
        {
            if (!out) return E_POINTER;
            if (iid == __uuidof(IHTMLWindow2) || iid == __uuidof(IHTMLFramesCollection2))
                *out = static_cast<IHTMLWindow2*>(this);
            else if (iid == __uuidof(IHTMLPrivateWindow))
            {
                if (JadeEdgeHost()) return E_NOINTERFACE;
                *out = static_cast<IHTMLPrivateWindow*>(this);
            }
            else if (iid == __uuidof(IWebBrowserEventsUrlService))
                *out = static_cast<IWebBrowserEventsUrlService*>(this);
            else
                return document_->QueryInterface(iid, out);
            AddRef();
            return S_OK;
        }
        STDMETHOD_(ULONG, AddRef)() override { return InterlockedIncrement(&refs_); }
        STDMETHOD_(ULONG, Release)() override
        {
            const ULONG refs = InterlockedDecrement(&refs_);
            if (!refs) delete this;
            return refs;
        }
        STDMETHOD(GetUrlForEvents)(BSTR* url) override
        {
            if (!url) return E_POINTER;
            *url = SysAllocString(url_.c_str());
            return *url ? S_OK : E_OUTOFMEMORY;
        }
        STDMETHOD(GetAddressBarUrl)(BSTR* url) override { return GetUrlForEvents(url); }
        STDMETHOD(GetPendingUrl)(BSTR* url) override { return GetUrlForEvents(url); }
        STDMETHOD(get_window)(IHTMLWindow2** window) override
        {
            if (!window) return E_POINTER;
            *window = this;
            AddRef();
            return S_OK;
        }
        STDMETHOD(get_parent)(IHTMLWindow2** window) override { return get_window(window); }
        STDMETHOD(get_self)(IHTMLWindow2** window) override { return get_window(window); }
        STDMETHOD(get_top)(IHTMLWindow2** window) override { return get_window(window); }
        STDMETHOD(get_frames)(IHTMLFramesCollection2** frames) override
        {
            if (!frames) return E_POINTER;
            *frames = this;
            AddRef();
            return S_OK;
        }
        STDMETHOD(get_length)(long* count) override
        {
            if (!count) return E_POINTER;
            *count = 0;
            return S_OK;
        }
        STDMETHOD(get_closed)(VARIANT_BOOL* closed) override
        {
            if (!closed) return E_POINTER;
            *closed = VARIANT_FALSE;
            return S_OK;
        }

        // Retain the complete SDK vtable on both x86 and x64.
#define WINDOW_STUB(name, args) STDMETHOD(name) args override { return E_NOTIMPL; }
        WINDOW_STUB(GetTypeInfoCount, (UINT*))
        WINDOW_STUB(GetTypeInfo, (UINT, LCID, ITypeInfo**))
        WINDOW_STUB(GetIDsOfNames, (REFIID, LPOLESTR*, UINT, LCID, DISPID*))
        WINDOW_STUB(Invoke, (DISPID, REFIID, LCID, WORD, DISPPARAMS*, VARIANT*, EXCEPINFO*, UINT*))
        WINDOW_STUB(SuperNavigate, (BSTR, BSTR, BSTR, BSTR, VARIANT*, VARIANT*, ULONG))
        WINDOW_STUB(SetPICSTarget, (IOleCommandTarget*))
        WINDOW_STUB(PICSComplete, (int))
        WINDOW_STUB(FindWindowByName, (LPCWSTR, IHTMLWindow2**))
        WINDOW_STUB(item, (VARIANT*, VARIANT*))
        WINDOW_STUB(put_defaultStatus, (BSTR))
        WINDOW_STUB(get_defaultStatus, (BSTR*))
        WINDOW_STUB(put_status, (BSTR))
        WINDOW_STUB(get_status, (BSTR*))
        WINDOW_STUB(setTimeout, (BSTR, long, VARIANT*, long*))
        WINDOW_STUB(clearTimeout, (long))
        WINDOW_STUB(alert, (BSTR))
        WINDOW_STUB(confirm, (BSTR, VARIANT_BOOL*))
        WINDOW_STUB(prompt, (BSTR, BSTR, VARIANT*))
        WINDOW_STUB(get_Image, (IHTMLImageElementFactory**))
        WINDOW_STUB(get_location, (IHTMLLocation**))
        WINDOW_STUB(get_history, (IOmHistory**))
        WINDOW_STUB(close, ())
        WINDOW_STUB(put_opener, (VARIANT))
        WINDOW_STUB(get_opener, (VARIANT*))
        WINDOW_STUB(get_navigator, (IOmNavigator**))
        WINDOW_STUB(put_name, (BSTR))
        WINDOW_STUB(get_name, (BSTR*))
        WINDOW_STUB(open, (BSTR, BSTR, BSTR, VARIANT_BOOL, IHTMLWindow2**))
        WINDOW_STUB(navigate, (BSTR))
        WINDOW_STUB(put_onfocus, (VARIANT))
        WINDOW_STUB(get_onfocus, (VARIANT*))
        WINDOW_STUB(put_onblur, (VARIANT))
        WINDOW_STUB(get_onblur, (VARIANT*))
        WINDOW_STUB(put_onload, (VARIANT))
        WINDOW_STUB(get_onload, (VARIANT*))
        WINDOW_STUB(put_onbeforeunload, (VARIANT))
        WINDOW_STUB(get_onbeforeunload, (VARIANT*))
        WINDOW_STUB(put_onunload, (VARIANT))
        WINDOW_STUB(get_onunload, (VARIANT*))
        WINDOW_STUB(put_onhelp, (VARIANT))
        WINDOW_STUB(get_onhelp, (VARIANT*))
        WINDOW_STUB(put_onerror, (VARIANT))
        WINDOW_STUB(get_onerror, (VARIANT*))
        WINDOW_STUB(put_onresize, (VARIANT))
        WINDOW_STUB(get_onresize, (VARIANT*))
        WINDOW_STUB(put_onscroll, (VARIANT))
        WINDOW_STUB(get_onscroll, (VARIANT*))
        WINDOW_STUB(get_document, (IHTMLDocument2**))
        WINDOW_STUB(get_event, (IHTMLEventObj**))
        WINDOW_STUB(get__newEnum, (IUnknown**))
        WINDOW_STUB(showModalDialog, (BSTR, VARIANT*, VARIANT*, VARIANT*))
        WINDOW_STUB(showHelp, (BSTR, VARIANT, BSTR))
        WINDOW_STUB(get_screen, (IHTMLScreen**))
        WINDOW_STUB(get_Option, (IHTMLOptionElementFactory**))
        WINDOW_STUB(focus, ())
        WINDOW_STUB(blur, ())
        WINDOW_STUB(scroll, (long, long))
        WINDOW_STUB(get_clientInformation, (IOmNavigator**))
        WINDOW_STUB(setInterval, (BSTR, long, VARIANT*, long*))
        WINDOW_STUB(clearInterval, (long))
        WINDOW_STUB(put_offscreenBuffering, (VARIANT))
        WINDOW_STUB(get_offscreenBuffering, (VARIANT*))
        WINDOW_STUB(execScript, (BSTR, BSTR, VARIANT*))
        WINDOW_STUB(toString, (BSTR*))
        WINDOW_STUB(scrollBy, (long, long))
        WINDOW_STUB(scrollTo, (long, long))
        WINDOW_STUB(moveTo, (long, long))
        WINDOW_STUB(moveBy, (long, long))
        WINDOW_STUB(resizeTo, (long, long))
        WINDOW_STUB(resizeBy, (long, long))
        WINDOW_STUB(get_external, (IDispatch**))
#undef WINDOW_STUB
    };
}
#endif

HRESULT WINAPI FrameControl::InternalQueryInterface(void* self, const ATL::_ATL_INTMAP_ENTRY* entries,
    REFIID iid, void** object)
{
#ifndef BUILD_LEGACY_IE6
    if (iid == __uuidof(IHTMLWindow2) || iid == __uuidof(IHTMLFramesCollection2) ||
        iid == __uuidof(IHTMLPrivateWindow) || iid == __uuidof(IWebBrowserEventsUrlService))
    {
        if (!object) return E_POINTER;
        *object = NULL;
        FrameControl* doc = static_cast<FrameControl*>(self);
        NavigationWindow* window = new (std::nothrow) NavigationWindow(doc, doc->currentUrl_);
        if (!window) return E_OUTOFMEMORY;
        const HRESULT result = window->QueryInterface(iid, object);
        window->Release();
        return result;
    }
#endif
    const HRESULT hr = ATL::CComObjectRootBase::InternalQueryInterface(self, entries, iid, object);
#if MODERNIE_TRACE_VIEW_CALLS
    wchar_t text[39] = {};
    StringFromGUID2(iid, text, _countof(text));
    LogResult(self, L"DocObject QueryInterface", hr, text);
#endif
    return hr;
}

HRESULT FrameControl::IOleObject_SetClientSite(IOleClientSite* site)
{
    if (!site) NoteDocObjectTeardown();
    const ScopedDocObjectCall call;
    const wchar_t* match = L"(unavailable)";
    if (site && bindContextSiteAddress_)
        match = reinterpret_cast<ULONG_PTR>(site) == bindContextSiteAddress_ ? L"yes" : L"no";
    wchar_t details[96];
    swprintf_s(details, _countof(details), L"site=%p bindContextMatch=%s", static_cast<void*>(site), match);
    LogDiagnostic(this, site ? L"DocObject IOleObject::SetClientSite entered" :
        L"DocObject IOleObject::SetClientSite(NULL) entered", 0, details);
    if (site && site == m_spClientSite.p)
        return LogResult(this, L"DocObject IOleObject::SetClientSite returned", S_OK, Wide(details) + L" same site");
#if MODERNIE_TRACE_VIEW_CALLS
    if (!site) LogClientSiteClearStack(this);
#endif
    const HRESULT hr = CComControlBase::IOleObject_SetClientSite(site);
    tabBrowser_.Release();
    if (site && SUCCEEDED(hr))
    {
        const HRESULT tabResult = FrameBho::QueryTabBrowser(site, &tabBrowser_);
        LogDiagnostic(this, L"DocObject queried IWebBrowser2 from client site", tabResult);
    }
    return LogResult(this, L"DocObject IOleObject::SetClientSite returned", hr, details);
}

STDMETHODIMP FrameControl::GetMiscStatus(DWORD aspect, DWORD* status)
{
    LogDiagnostic(this, L"DocObject IOleObject::GetMiscStatus entered", aspect);
    const HRESULT hr = IOleObjectImpl<FrameControl>::GetMiscStatus(aspect, status);
    if (SUCCEEDED(hr) && status)
        LogDiagnostic(this, L"DocObject IOleObject::GetMiscStatus flags", *status);
    return LogResult(this, L"DocObject IOleObject::GetMiscStatus returned", hr);
}

STDMETHODIMP FrameControl::GetUserClassID(CLSID* clsid)
{
    LogDiagnostic(this, L"DocObject IOleObject::GetUserClassID entered");
    const HRESULT hr = IOleObjectImpl<FrameControl>::GetUserClassID(clsid);
    return LogResult(this, L"DocObject IOleObject::GetUserClassID returned", hr);
}

STDMETHODIMP FrameControl::SetHostNames(LPCOLESTR app, LPCOLESTR object)
{
    LogDiagnostic(this, L"DocObject IOleObject::SetHostNames entered");
    const HRESULT hr = IOleObjectImpl<FrameControl>::SetHostNames(app, object);
    return LogResult(this, L"DocObject IOleObject::SetHostNames returned", hr);
}

STDMETHODIMP FrameControl::SetExtent(DWORD aspect, SIZEL* size)
{
    LogDiagnostic(this, L"DocObject IOleObject::SetExtent entered", aspect);
    const HRESULT hr = IOleObjectImpl<FrameControl>::SetExtent(aspect, size);
    return LogResult(this, L"DocObject IOleObject::SetExtent returned", hr);
}

STDMETHODIMP FrameControl::GetExtent(DWORD aspect, SIZEL* size)
{
    LogDiagnostic(this, L"DocObject IOleObject::GetExtent entered", aspect);
    const HRESULT hr = IOleObjectImpl<FrameControl>::GetExtent(aspect, size);
    return LogResult(this, L"DocObject IOleObject::GetExtent returned", hr);
}

STDMETHODIMP FrameControl::SetAdvise(DWORD aspects, DWORD flags, IAdviseSink* sink)
{
#if MODERNIE_TRACE_VIEW_CALLS
    wchar_t details[80];
    swprintf_s(details, _countof(details), L"flags=0x%lX sink=%p", flags, static_cast<void*>(sink));
    LogDiagnostic(this, L"DocObject IViewObject::SetAdvise entered", aspects, details);
#endif
    const HRESULT hr = IViewObjectExImpl<FrameControl>::SetAdvise(aspects, flags, sink);
#if MODERNIE_TRACE_VIEW_CALLS
    LogResult(this, L"DocObject IViewObject::SetAdvise returned", hr);
#endif
    return hr;
}

STDMETHODIMP FrameControl::GetAdvise(DWORD* aspects, DWORD* flags, IAdviseSink** sink)
{
#if MODERNIE_TRACE_VIEW_CALLS
    wchar_t details[112];
    swprintf_s(details, _countof(details), L"aspectsOut=%p flagsOut=%p sinkOut=%p",
        static_cast<void*>(aspects), static_cast<void*>(flags), static_cast<void*>(sink));
    LogDiagnostic(this, L"DocObject IViewObject::GetAdvise entered", 0, details);
#endif
    const HRESULT hr = IViewObjectExImpl<FrameControl>::GetAdvise(aspects, flags, sink);
#if MODERNIE_TRACE_VIEW_CALLS
    LogResult(this, L"DocObject IViewObject::GetAdvise returned", hr);
#endif
    return hr;
}

STDMETHODIMP FrameControl::Draw(DWORD aspect, LONG index, void* aspectInfo, DVTARGETDEVICE* target,
    HDC targetDC, HDC drawDC, LPCRECTL bounds, LPCRECTL windowBounds,
    BOOL (CALLBACK* continueDraw)(DWORD_PTR), DWORD_PTR continueData)
{
#if MODERNIE_TRACE_VIEW_CALLS
    wchar_t details[128];
    swprintf_s(details, _countof(details), L"index=%ld drawDC=%p bounds=%p windowBounds=%p",
        index, static_cast<void*>(drawDC), static_cast<const void*>(bounds), static_cast<const void*>(windowBounds));
    LogDiagnostic(this, L"DocObject IViewObject::Draw entered", aspect, details);
#endif
    const HRESULT hr = IViewObjectExImpl<FrameControl>::Draw(aspect, index, aspectInfo, target,
        targetDC, drawDC, bounds, windowBounds, continueDraw, continueData);
#if MODERNIE_TRACE_VIEW_CALLS
    LogResult(this, L"DocObject IViewObject::Draw returned", hr);
#endif
    return hr;
}

STDMETHODIMP FrameControl::GetExtent(DWORD aspect, LONG index, DVTARGETDEVICE* target, SIZEL* size)
{
#if MODERNIE_TRACE_VIEW_CALLS
    wchar_t details[112];
    swprintf_s(details, _countof(details), L"index=%ld target=%p sizeOut=%p",
        index, static_cast<void*>(target), static_cast<void*>(size));
    LogDiagnostic(this, L"DocObject IViewObject2::GetExtent entered", aspect, details);
#endif
    const HRESULT hr = IViewObjectExImpl<FrameControl>::GetExtent(aspect, index, target, size);
#if MODERNIE_TRACE_VIEW_CALLS
    LogResult(this, L"DocObject IViewObject2::GetExtent returned", hr);
#endif
    return hr;
}

STDMETHODIMP FrameControl::GetViewStatus(DWORD* status)
{
#if MODERNIE_TRACE_VIEW_CALLS
    wchar_t details[48];
    swprintf_s(details, _countof(details), L"statusOut=%p", static_cast<void*>(status));
    LogDiagnostic(this, L"DocObject IViewObjectEx::GetViewStatus entered", 0, details);
#endif
    const HRESULT hr = IViewObjectExImpl<FrameControl>::GetViewStatus(status);
#if MODERNIE_TRACE_VIEW_CALLS
    if (SUCCEEDED(hr) && status)
        LogDiagnostic(this, L"DocObject IViewObjectEx::GetViewStatus flags", *status);
    LogResult(this, L"DocObject IViewObjectEx::GetViewStatus returned", hr);
#endif
    return hr;
}

HRESULT FrameControl::IOleObject_Advise(IAdviseSink* sink, DWORD* connection)
{
    LogDiagnostic(this, L"DocObject IOleObject::Advise entered");
    const HRESULT hr = CComControlBase::IOleObject_Advise(sink, connection);
    return LogResult(this, L"DocObject IOleObject::Advise returned", hr);
}

STDMETHODIMP FrameControl::DoVerb(LONG verb, LPMSG msg, IOleClientSite* activeSite, LONG index, HWND parent, LPCRECT posRect)
{
    wchar_t details[112];
    swprintf_s(details, _countof(details), L"verb=%ld activeSite=%p m_spClientSite=%p",
        verb, static_cast<void*>(activeSite), static_cast<void*>(m_spClientSite.p));
    LogDiagnostic(this, L"DocObject IOleObject::DoVerb entered", static_cast<DWORD>(verb), details);
    IOleClientSite* site = activeSite ? activeSite : m_spClientSite.p;
    const wchar_t* result = L"DocObject IOleObject::DoVerb returned";
    if (docObjectMode_)
    {
        switch (verb)
        {
        case OLEIVERB_INPLACEACTIVATE:
            return LogResult(this, result, OLEOBJ_E_INVALIDVERB, L"DocObject rejects OLEIVERB_INPLACEACTIVATE");
        case OLEIVERB_PRIMARY: case OLEIVERB_SHOW: case OLEIVERB_OPEN: case OLEIVERB_UIACTIVATE:
        {
            if (docUiActive_)
                return LogResult(this, result, S_OK, L"view already UI active");
            if (activatingDocument_)
                return LogResult(this, result, S_OK, L"ActivateMe already on the stack");
            if (creatingViewWindow_)
                return LogResult(this, result, S_OK, L"view window change already on the stack");
            if (!site)
                return LogResult(this, result, E_UNEXPECTED, L"missing client site");
            CComPtr<IModernIEFrame> keepAlive(this);
            const ScopedDocObjectCall call;
            const ScopedActivation activating(activatingDocument_);
            CComQIPtr<IOleDocumentSite> docSite(site);
            if (!docSite)
                return LogResult(this, result, E_NOINTERFACE, L"client site has no IOleDocumentSite");
            const bool hadViewSite = docInPlaceSite_ != NULL;
            const HRESULT hr = docSite->ActivateMe(NULL);
            LogDiagnostic(this, L"DocObject IOleDocumentSite::ActivateMe", hr);
            if (FAILED(hr) && !hadViewSite && docInPlaceSite_)
                CloseView(0);
            return LogResult(this, result, hr, L"ActivateMe");
        }
        case OLEIVERB_HIDE:
            return LogResult(this, result, Show(FALSE), L"Show(FALSE)");
        default:
            return LogResult(this, result, OLEOBJ_S_INVALIDVERB, L"unsupported DocObject verb");
        }
    }
    if (!site)
        return LogResult(this, result, E_UNEXPECTED, L"missing client site");

    const HRESULT hr = IOleObjectImpl<FrameControl>::DoVerb(verb, msg, activeSite, index, parent, posRect);
    return LogResult(this, result, hr, L"ATL base");
}

// IPersistMoniker
STDMETHODIMP FrameControl::GetClassID(CLSID* clsid)
{
    LogDiagnostic(this, L"DocObject IPersist::GetClassID entered");
    const wchar_t* result = L"DocObject IPersist::GetClassID returned";
    if (!clsid) return LogResult(this, result, E_POINTER);
    *clsid = CLSID_ModernIEFrameControl;
    return LogResult(this, result, S_OK);
}

STDMETHODIMP FrameControl::IsDirty() { return S_FALSE; }

STDMETHODIMP FrameControl::Load(BOOL, IMoniker* moniker, LPBC bindCtx, DWORD)
{
    const ScopedDocObjectCall call;
    RecordNavigationFocus();
    LogDiagnostic(this, L"DocObject IPersistMoniker::Load entered");
    const wchar_t* result = L"DocObject IPersistMoniker::Load returned";
    CComPtr<IOleClientSite> bindSite;
    bindContextSiteAddress_ = 0;
    if (bindCtx)
    {
        OLECHAR key[] = SZ_HTML_CLIENTSITE_OBJECTPARAM;
        CComPtr<IUnknown> object;
        const HRESULT hr = bindCtx->GetObjectParam(key, &object);
        LogResult(this, L"DocObject Load SZ_HTML_CLIENTSITE_OBJECTPARAM", hr,
            object ? L"object present" : L"no object");
        if (SUCCEEDED(hr) && object)
        {
            const HRESULT query = object.QueryInterface(&bindSite);
            if (SUCCEEDED(query))
                bindContextSiteAddress_ = reinterpret_cast<ULONG_PTR>(bindSite.p);
            else
                bindSite.Release();
            wchar_t details[48];
            swprintf_s(details, _countof(details), L"site=%p", static_cast<void*>(bindSite.p));
            LogResult(this, L"DocObject Load bind-context QI IOleClientSite", query, details);
        }
    }
    else
        LogDiagnostic(this, L"DocObject Load SZ_HTML_CLIENTSITE_OBJECTPARAM", 0, L"no bind context");

    if (!moniker) return LogResult(this, result, E_POINTER, L"missing moniker");
    LPWSTR displayUrl = NULL;
    const HRESULT hr = moniker->GetDisplayName(bindCtx, NULL, &displayUrl);
    if (FAILED(hr) || !displayUrl)
        return LogResult(this, result, FAILED(hr) ? hr : E_FAIL, L"moniker display name unavailable");

    const Wide bound(displayUrl);
    CoTaskMemFree(displayUrl);
    const Wide url = StripFrameScheme(bound);
    if (!IsFrameUrl(url)) return LogResult(this, result, E_INVALIDARG, url);

    docObjectMode_ = true;
    bindUrl_ = bound;
    if (historyRestored_)
        LogHistory(this, L"DocObject history compared after moniker Load", restoredSessionId_, restoredNavIndex_,
            restoredUrl_, bindUrl_);
    target_ = historyRestored_ && IsFrameUrl(restoredUrl_) ? restoredUrl_ : url;
    currentUrl_ = target_;
    if (bindSite && !m_spClientSite)
    {
        wchar_t details[48];
        swprintf_s(details, _countof(details), L"site=%p", static_cast<void*>(bindSite.p));
        LogDiagnostic(this, L"DocObject Load setting bind-context client site", 0, details);
        const HRESULT siteResult = static_cast<IOleObject*>(this)->SetClientSite(bindSite);
        LogResult(this, L"DocObject Load bind-context SetClientSite returned", siteResult, details);
    }
    return LogResult(this, result, S_OK, url);
}

STDMETHODIMP FrameControl::Save(IMoniker*, LPBC, BOOL) { return E_NOTIMPL; }
STDMETHODIMP FrameControl::SaveCompleted(IMoniker*, LPBC) { return S_OK; }
STDMETHODIMP FrameControl::GetCurMoniker(IMoniker** moniker)
{
    if (!moniker) return E_POINTER;
    *moniker = NULL;
    if (currentUrl_.empty()) return E_UNEXPECTED;
    return CreateURLMoniker(NULL, currentUrl_.c_str(), moniker);
}

// IOleDocument
STDMETHODIMP FrameControl::CreateView(IOleInPlaceSite* site, IStream*, DWORD, IOleDocumentView** view)
{
    LogDiagnostic(this, L"DocObject IOleDocument::CreateView entered");
    const wchar_t* result = L"DocObject IOleDocument::CreateView returned";
    if (!view) return LogResult(this, result, E_POINTER);
    *view = NULL;
    if (docInPlaceSite_) return LogResult(this, result, E_FAIL, L"view site already set");
    if (site)
    {
        const HRESULT hr = SetInPlaceSite(site);
        if (FAILED(hr))
            return LogResult(this, result, hr, L"SetInPlaceSite failed");
    }
    const HRESULT hr = QueryInterface(IID_IOleDocumentView, reinterpret_cast<void**>(view));
    return LogResult(this, result, hr);
}

STDMETHODIMP FrameControl::GetDocMiscStatus(DWORD* status)
{
    if (!status) return E_POINTER;
    *status = DOCMISC_NOFILESUPPORT;
    return S_OK;
}

STDMETHODIMP FrameControl::EnumViews(IEnumOleDocumentViews** views, IOleDocumentView** view)
{
    if (!views || !view) return E_POINTER;
    *views = NULL;
    return QueryInterface(IID_IOleDocumentView, reinterpret_cast<void**>(view));
}

// IOleDocumentView
STDMETHODIMP FrameControl::SetInPlaceSite(IOleInPlaceSite* site)
{
    wchar_t details[48];
    swprintf_s(details, _countof(details), L"site=%p", static_cast<void*>(site));
    LogDiagnostic(this, L"DocObject IOleDocumentView::SetInPlaceSite entered", 0, details);
    const wchar_t* result = L"DocObject IOleDocumentView::SetInPlaceSite returned";
    if (docInPlaceSite_.p == site) return LogResult(this, result, S_OK, L"same site");
    const ScopedDocObjectCall call;
    if (docInPlaceSite_)
    {
        Show(FALSE);
        IOleInPlaceObject_InPlaceDeactivate();
    }
    docFrame_.Release();
    docUiWindow_.Release();
    docInPlaceSite_ = site;
    return LogResult(this, result, S_OK);
}

STDMETHODIMP FrameControl::GetInPlaceSite(IOleInPlaceSite** site)
{
    if (!site) return E_POINTER;
    *site = docInPlaceSite_;
    if (*site) (*site)->AddRef();
    return *site ? S_OK : E_FAIL;
}

STDMETHODIMP FrameControl::GetDocument(IUnknown** document)
{
    if (!document) return E_POINTER;
    return QueryInterface(IID_IUnknown, reinterpret_cast<void**>(document));
}

STDMETHODIMP FrameControl::SetRect(LPRECT rect)
{
    if (!rect) return E_POINTER;
    viewRect_ = *rect;
    m_rcPos = *rect;
    LogDiagnostic(this, L"DocObject IOleDocumentView::SetRect", S_OK);
    if (m_hWnd)
    {
        ::MoveWindow(m_hWnd, rect->left, rect->top,
            rect->right - rect->left, rect->bottom - rect->top, TRUE);
        Resize();
    }
    return S_OK;
}

STDMETHODIMP FrameControl::GetRect(LPRECT rect)
{
    if (!rect) return E_POINTER;
    *rect = viewRect_;
    return S_OK;
}

STDMETHODIMP FrameControl::SetRectComplex(LPRECT, LPRECT, LPRECT, LPRECT) { return E_NOTIMPL; }

Wide JadePrimaryProfile()
{
    const Wide parent = RedirectsLocalAppData() ? ProtectedProfileParent() : ProfileParent();
    return parent.empty() ? Wide() : parent + L"\\User Data";
}

// Existing profiles, the preferred one first. Tabs inside and outside
// Protected Mode can use different ones.
std::vector<Wide> JadeProfiles()
{
    std::vector<Wide> found;
    const Wide protectedParent = ProtectedProfileParent();
    for (const Wide& parent : {RedirectsLocalAppData() ? protectedParent : ProfileParent(), protectedParent})
    {
        if (parent.empty()) continue;
        const Wide profile = L"\\\\?\\" + parent + L"\\User Data";
        const DWORD attributes = GetFileAttributesW(profile.c_str());
        if (attributes != INVALID_FILE_ATTRIBUTES &&
            (attributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)) == FILE_ATTRIBUTE_DIRECTORY &&
            std::find(found.begin(), found.end(), profile) == found.end()) found.push_back(profile);
    }
    return found;
}

STDMETHODIMP FrameControl::Show(BOOL show)
{
    LogDiagnostic(this, show ? L"DocObject IOleDocumentView::Show(TRUE)" : L"DocObject IOleDocumentView::Show(FALSE)", S_OK);
    if (show && creatingViewWindow_)
        return LogResult(this, L"DocObject Show skipped", S_OK, L"view window change already on the stack");

    const ScopedDocObjectCall call;
    const bool wasShown = viewShown_;
    viewShown_ = (show != FALSE);
    if (!show && OwnsSession() && session_->fullscreen_)
    {
        SendCommand("EXIT_FULLSCREEN");
        session_->SetVideoFullscreen(false);
    }
    if (show)
    {
        docObjectMode_ = true;
        if (!EnsureViewWindow())
        {
            viewShown_ = false;
            return E_FAIL;
        }
    }
    if (m_hWnd)
    {
        const ScopedActivation changing(creatingViewWindow_);
        if (!show)
            ::ShowWindow(m_hWnd, SW_HIDE);
        else if (viewShown_)
        {
            ::SetWindowPos(m_hWnd, HWND_TOP, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_SHOWWINDOW | SWP_NOACTIVATE);
            if (m_hWnd && !wasShown && viewShown_ && docUiActive_ && child_ &&
                session_ && session_->FocusRestorePending())
                PostMessage(WM_APP + 37, kAutomaticBrowserInput);
        }
    }
    if (wasShown != viewShown_ && OwnsSession())
        SendCommand(viewShown_ ? "VIEW_SHOWN" : "VIEW_HIDDEN");
    if (viewShown_ && docUiActive_ && OwnsSession()) session_->ReplayIcon(m_hWnd, tabBrowser_, m_spClientSite);
    return S_OK;
}

STDMETHODIMP FrameControl::OnDocWindowActivate(BOOL active)
{
    const HRESULT hr = IOleInPlaceActiveObjectImpl<FrameControl>::OnDocWindowActivate(active);
    // During reactivation IE can briefly report no focus before restoring
    // its address Edit. Only resume a document that already owns the queue.
    if (active && m_hWnd && OwnsSession() && NeedsRendererFocus() &&
        InWindowTree(m_hWnd, RealFocus()) && MayTakeFocus(m_hWnd))
        PostMessage(WM_APP + 37, kAutomaticBrowserInput);
    return hr;
}

STDMETHODIMP FrameControl::OnFrameWindowActivate(BOOL active)
{
    const HRESULT hr = IOleInPlaceActiveObjectImpl<FrameControl>::OnFrameWindowActivate(active);
    GUITHREADINFO input = {sizeof(input)};
    if (active && m_hWnd && OwnsSession() && docObjectMode_ && docUiActive_ &&
        viewShown_ && NeedsRendererFocus() && MayTakeFocus(m_hWnd) &&
        ::GetGUIThreadInfo(0, &input) && InWindowTree(m_hWnd, input.hwndFocus) &&
        !(input.flags & (GUI_INMENUMODE | GUI_POPUPMENUMODE | GUI_SYSTEMMENUMODE | GUI_INMOVESIZE)))
        PostMessage(WM_APP + 37, kAutomaticBrowserInput);
    return hr;
}

STDMETHODIMP FrameControl::UIActivate(BOOL activate)
{
    LogFocus(this, activate ? L"DocObject IOleDocumentView::UIActivate(TRUE)" : L"DocObject IOleDocumentView::UIActivate(FALSE)");
    if (activate)
    {
        if (!docInPlaceSite_) return E_UNEXPECTED;
        if (docUiActive_)
        {
            if (m_hWnd && NeedsRendererFocus()) PostMessage(WM_APP + 37, kAutomaticBrowserInput);
            if (viewShown_ && docUiActive_ && OwnsSession()) session_->ReplayIcon(m_hWnd, tabBrowser_, m_spClientSite);
            if (docUiActive_ && OwnsSession())
                ShowSecurityLock(docInPlaceSite_, m_spClientSite, tabBrowser_, session_);
            return S_OK;
        }
        const ScopedDocObjectCall call;
        docObjectMode_ = true;
        if (!EnsureViewWindow()) return E_FAIL;
        CComPtr<IOleInPlaceSite> site(docInPlaceSite_);
        if (!site) return E_UNEXPECTED;
        docUiActive_ = true;
        const HRESULT hr = site->OnUIActivate();
        if (FAILED(hr))
        {
            if (docInPlaceSite_.p == site.p) docUiActive_ = false;
            return hr;
        }
        if (!docUiActive_ || docInPlaceSite_.p != site.p) return S_OK;

        CComPtr<IOleInPlaceFrame> frame(docFrame_);
        CComPtr<IOleInPlaceUIWindow> uiWindow(docUiWindow_);
        IOleInPlaceActiveObject* active = static_cast<IOleInPlaceActiveObject*>(this);
        if (frame) frame->SetActiveObject(active, L"Jade");
        if (!docUiActive_ || docInPlaceSite_.p != site.p) return S_OK;
        if (uiWindow) uiWindow->SetActiveObject(active, L"Jade");
        if (m_hWnd) PostMessage(WM_APP + 37, kAutomaticBrowserInput);
        if (viewShown_ && docUiActive_ && OwnsSession()) session_->ReplayIcon(m_hWnd, tabBrowser_, m_spClientSite);
        if (docUiActive_ && OwnsSession())
        {
            ShowSecurityLock(docInPlaceSite_, m_spClientSite, tabBrowser_, session_);
            if (docUiActive_ && OwnsSession()) RefreshZone(docInPlaceSite_, *session_);
        }
    }
    else if (docUiActive_)
    {
        docUiActive_ = false;
        CComPtr<IOleInPlaceSite> site(docInPlaceSite_);
        CComPtr<IOleInPlaceFrame> frame(docFrame_);
        CComPtr<IOleInPlaceUIWindow> uiWindow(docUiWindow_);
        if (frame) frame->SetActiveObject(NULL, NULL);
        if (uiWindow) uiWindow->SetActiveObject(NULL, NULL);
        if (site) site->OnUIDeactivate(FALSE);
    }
    return S_OK;
}

STDMETHODIMP FrameControl::Open() { return S_OK; }

STDMETHODIMP FrameControl::CloseView(DWORD)
{
    Show(FALSE);
    return SetInPlaceSite(NULL);
}

STDMETHODIMP FrameControl::SaveViewState(IStream*) { return S_OK; }
STDMETHODIMP FrameControl::ApplyViewState(IStream*) { return S_OK; }
STDMETHODIMP FrameControl::Clone(IOleInPlaceSite*, IOleDocumentView**) { return E_NOTIMPL; }

// IHlinkTarget
STDMETHODIMP FrameControl::SetBrowseContext(IHlinkBrowseContext* context)
{
    browseContext_ = context;
    return S_OK;
}

STDMETHODIMP FrameControl::GetBrowseContext(IHlinkBrowseContext** context)
{
    if (!context) return E_POINTER;
    *context = browseContext_;
    if (*context) (*context)->AddRef();
    return S_OK;
}

STDMETHODIMP FrameControl::Navigate(DWORD flags, LPCWSTR location)
{
    LogDiagnostic(this, L"DocObject IHlinkTarget::Navigate entered", flags, location ? location : L"(NULL)");
    const wchar_t* result = L"DocObject IHlinkTarget::Navigate returned";
    if (!docObjectMode_)
        return LogResult(this, result, S_OK, L"not in DocObject mode");
    if (!m_spClientSite)
        return LogResult(this, result, E_UNEXPECTED, L"missing client site");
    if (activatingDocument_ || creatingViewWindow_ || IsDocObjectBindActive())
        return LogResult(this, result, S_OK, L"DocObject call already on the stack");
    if (docUiActive_ && viewShown_)
        return LogResult(this, result, S_OK, L"view already active and shown");
    if (docUiActive_)
    {
        if (!docInPlaceSite_ || !m_hWnd)
            return LogResult(this, result, S_OK, L"view window is not ready");
        return LogResult(this, result, Show(TRUE), L"Show(TRUE)");
    }
    if (target_.empty())
        return LogResult(this, result, S_OK, L"document has no loaded target");

    // The host creates the initial view during ActivateMe. A view site is not
    // required until the host calls back to show or UI-activate that view.
    const HRESULT hr = DoVerb(OLEIVERB_SHOW, NULL, NULL, 0, NULL, NULL);
    return LogResult(this, result, hr, L"OLEIVERB_SHOW");
}
STDMETHODIMP FrameControl::GetMoniker(LPCWSTR, DWORD, IMoniker**) { return E_NOTIMPL; }
STDMETHODIMP FrameControl::GetFriendlyName(LPCWSTR, LPWSTR*) { return E_NOTIMPL; }

// IServiceProvider
STDMETHODIMP FrameControl::QueryService(REFGUID service, REFIID iid, void** out)
{
    if (!out) return E_POINTER;
    *out = NULL;
#ifndef BUILD_LEGACY_IE6
    // Toolbar Back/Forward asks the document site for these services. Forwarding
    // IPersistHistory to the outer site skips FrameControl::LoadHistory.
    if (InlineIsEqualGUID(service, IID_ITravelLogClient) || InlineIsEqualGUID(iid, IID_ITravelLogClient) ||
        InlineIsEqualGUID(service, IID_IPersistHistory) || InlineIsEqualGUID(iid, IID_IPersistHistory))
        return QueryInterface(iid, out);
#endif
    CComQIPtr<IServiceProvider> siteServices(docInPlaceSite_ ? static_cast<IUnknown*>(docInPlaceSite_) : static_cast<IUnknown*>(m_spClientSite));
    return siteServices ? siteServices->QueryService(service, iid, out) : E_NOINTERFACE;
}

STDMETHODIMP FrameControl::Load(IPropertyBag* properties, IErrorLog* errors)
{
    if (!properties) return E_POINTER;
    const HRESULT hr = IPersistPropertyBagImpl<FrameControl>::Load(properties, errors);
    if (FAILED(hr) || launchAttempted_) return hr;

    suppliedKey_.clear();
    CComVariant value;
    value.vt = VT_BSTR;
    if (SUCCEEDED(properties->Read(L"TicketId", &value, errors)) &&
        value.vt == VT_BSTR && value.bstrVal)
    {
        suppliedKey_ = NormalizeTicketId(Wide(value.bstrVal, SysStringLen(value.bstrVal)));
    }
    suppliedUrl_.clear();
    value.Clear();
    value.vt = VT_BSTR;
    if (SUCCEEDED(properties->Read(L"TargetUrl", &value, errors)) &&
        value.vt == VT_BSTR && value.bstrVal)
    {
        const Wide url(value.bstrVal, SysStringLen(value.bstrVal));
        if (IsFrameUrl(url)) suppliedUrl_ = url;
    }
    if (!suppliedKey_.empty() || IsWebUrl(suppliedUrl_))
    {
        if (m_hWnd) Bind();
    }
    return S_OK;
}

bool FrameControl::EnsureViewWindow()
{
    if (m_hWnd) return true;
    if (!docInPlaceSite_ || creatingViewWindow_) return false;
    const ScopedDocObjectCall call;
    const ScopedActivation creating(creatingViewWindow_);
    CComPtr<IOleInPlaceSite> site(docInPlaceSite_);
    HWND parent = NULL;
    if (FAILED(site->GetWindow(&parent)) || !parent || docInPlaceSite_.p != site.p) return false;
    if (!docInPlaceActive_)
    {
        if (site->CanInPlaceActivate() != S_OK || docInPlaceSite_.p != site.p) return false;
        if (FAILED(site->OnInPlaceActivate()) || docInPlaceSite_.p != site.p) return false;
        docInPlaceActive_ = true;
    }
    RECT pos = {0}, clip = {0};
    OLEINPLACEFRAMEINFO fi = {sizeof(fi)};
    CComPtr<IOleInPlaceFrame> frame;
    CComPtr<IOleInPlaceUIWindow> uiWindow;
    if (FAILED(site->GetWindowContext(&frame, &uiWindow, &pos, &clip, &fi)))
        ::GetClientRect(parent, &pos);
    if (!docInPlaceActive_ || docInPlaceSite_.p != site.p) return false;
    docFrame_ = frame;
    docUiWindow_ = uiWindow;
    if (!IsRectEmpty(&viewRect_)) pos = viewRect_;
    viewRect_ = pos;
    m_rcPos = pos;
    Create(parent, pos, NULL, WS_CHILD | WS_CLIPCHILDREN | WS_CLIPSIBLINGS);
    LogDiagnostic(this, L"DocObject view window created", m_hWnd ? S_OK : E_FAIL);
    return m_hWnd != NULL;
}
HRESULT FrameControl::IOleObject_Close(DWORD saveOption)
{
    LogDiagnostic(this, L"DocObject IOleObject::Close entered", saveOption);
    const HRESULT hr = docObjectMode_ ? CloseView(0) : CComControlBase::IOleObject_Close(saveOption);
    return LogResult(this, L"DocObject IOleObject::Close returned", hr);
}

HRESULT FrameControl::IOleInPlaceObject_UIDeactivate()
{
    if (docObjectMode_) return UIActivate(FALSE);
    return CComControlBase::IOleInPlaceObject_UIDeactivate();
}

HRESULT FrameControl::IOleInPlaceObject_InPlaceDeactivate()
{
    LogDiagnostic(this, L"DocObject IOleInPlaceObject::InPlaceDeactivate entered");
    const wchar_t* result = L"DocObject IOleInPlaceObject::InPlaceDeactivate returned";
    if (!docObjectMode_)
        return LogResult(this, result, CComControlBase::IOleInPlaceObject_InPlaceDeactivate());

    CComPtr<IModernIEFrame> keepAlive(this);
    const ScopedDocObjectCall call;
    const bool wasInPlaceActive = docInPlaceActive_;
    docInPlaceActive_ = false;
    CComPtr<IOleInPlaceSite> site(wasInPlaceActive ? docInPlaceSite_.p : NULL);
    UIActivate(FALSE);
    if (!wasInPlaceActive)
        return LogResult(this, result, S_OK, L"view already inactive");

    DetachSession();
    if (m_hWnd) DestroyWindow();
    if (site)
        LogResult(this, L"DocObject IOleInPlaceSite::OnInPlaceDeactivate returned", site->OnInPlaceDeactivate());
    return LogResult(this, result, S_OK);
}

HRESULT FrameControl::InPlaceActivate(LONG verb, const RECT* bounds)
{
    if (docObjectMode_) return EnsureViewWindow() ? S_OK : E_FAIL;
    Trace(L"ActiveX InPlaceActivate entered", verb);
    const HRESULT hr = CComControlBase::InPlaceActivate(verb, bounds);
    Trace(L"ActiveX InPlaceActivate completed", hr);
    if (SUCCEEDED(hr)) { RefreshBrowserChrome(); EnsureEngineStarted(); }
    return hr;
}

HRESULT FrameControl::OnDraw(ATL_DRAWINFO& info)
{
    RECT bounds = *reinterpret_cast<const RECT*>(info.prcBounds);
    FillRect(info.hdcDraw, &bounds, GetSysColorBrush(COLOR_WINDOW));
    if (session_ && session_->historyClosed_)
    {
        const auto draw = reinterpret_cast<decltype(&DrawTextW)>(
            GetProcAddress(GetModuleHandleW(L"user32.dll"), "DrawTextW"));
        if (draw)
        {
            HIGHCONTRASTW hc = { sizeof(hc) };
            const bool contrast = SystemParametersInfoW(SPI_GETHIGHCONTRAST, sizeof(hc), &hc, 0) &&
                                  (hc.dwFlags & HCF_HIGHCONTRASTON);
            const int saved = SaveDC(info.hdcDraw);
            if (!saved) return S_OK;
            HBRUSH background = CreateSolidBrush(contrast ? GetSysColor(COLOR_WINDOW) : RGB(232,234,239));
            if (background) { FillRect(info.hdcDraw,&bounds,background); DeleteObject(background); }
            const int left = bounds.left + 20, top = bounds.top + 20;
            HICON icon = LoadIconW(NULL, IDI_INFORMATION);
            if (icon) DrawIconEx(info.hdcDraw,left,top,icon,48,48,0,NULL,DI_NORMAL);
            bounds.left = left + 60;
            bounds.top = top + 7;
            SetBkMode(info.hdcDraw,TRANSPARENT);
            SetTextColor(info.hdcDraw,contrast ? GetSysColor(COLOR_WINDOWTEXT) : RGB(68,101,162));
            HFONT font = CreateFontW(-17,0,0,0,FW_NORMAL,FALSE,FALSE,FALSE,DEFAULT_CHARSET,
                OUT_DEFAULT_PRECIS,CLIP_DEFAULT_PRECIS,DEFAULT_QUALITY,DEFAULT_PITCH,
                LOBYTE(LOWORD(GetVersion())) >= 6 ? L"Segoe UI" : L"Tahoma");
            if (font) SelectObject(info.hdcDraw,font);
            draw(info.hdcDraw, JadeUiText(kHistoryClosed).c_str(), -1, &bounds, DT_LEFT | DT_WORDBREAK | DT_NOPREFIX);
            RestoreDC(info.hdcDraw,saved);
            if (font) DeleteObject(font);
        }
    }
    return S_OK;
}

LRESULT FrameControl::OnCreate(UINT, WPARAM, LPARAM, BOOL&)
{
    LogDiagnostic(this, L"DocObject OnCreate", m_hWnd ? S_OK : E_FAIL);
    AllowCrossIntegrityMessages(m_hWnd);
    ChangeStyle(m_hWnd, ::GetWindowLongPtrW(m_hWnd, GWL_STYLE) |
        WS_CHILD | WS_VISIBLE | WS_CLIPSIBLINGS | WS_CLIPCHILDREN);
    ::SetWindowPos(m_hWnd, NULL, 0, 0, 0, 0,
        SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED);
    ResetScrollbars();
    started_ = GetTickCount();
    if (!SetTimer(kPoll, 40))
    {
        Display(L"Could not start the browser window monitor.");
        return 0;
    }
    if (!docObjectMode_)
        Bind();
    return 0;
}

bool FrameControl::EnsureEngineStarted()
{
    if (!m_hWnd || target_.empty()) return false;
    Trace(L"DocObject EnsureEngineStarted", 0, target_);
    return AttachOrStartSession();
}

bool FrameControl::AttachOrStartSession()
{
    if (!m_hWnd) return false;
    if (session_ && !OwnsSession() && !CanReclaimSession()) return true;
    CComPtr<IModernIEFrame> keepAlive(this);

    if (!tabBrowser_)
        FrameBho::QueryTabBrowser(m_spClientSite, &tabBrowser_);
    if (!owner_ && tabBrowser_)
        owner_ = FrameBho::AttachDocObjectBrowser(tabBrowser_, ownerRef_);
    if (owner_)
        owner_->BindControl(this);

    const bool acquiringSession = session_ == NULL;
    if (acquiringSession)
    {
        HWND parent = m_hWnd;
        if (docInPlaceSite_)
        {
            HWND siteWnd = NULL;
            if (SUCCEEDED(docInPlaceSite_->GetWindow(&siteWnd)) && siteWnd)
                parent = siteWnd;
        }
        HWND tabHwnd = FindTabAncestor(parent, tabBrowser_);
        if (!tabHwnd) tabHwnd = m_hWnd;
        session_ = GetOrCreateSession(tabHwnd);
    }

    if (!acquiringSession && !OwnsSession() && !CanReclaimSession()) return true;
    session_->CancelCleanupTimer();
    if (session_->activeView_ != this)
    {
        session_->updates_.clear();
#if !defined(BUILD_LEGACY_X64) && !defined(BUILD_LEGACY_IE6)
        session_->unsupportedFaviconCommands_ = 0;
        session_->faviconUrl_.clear();
        session_->faviconUrlEntry_ = 0;
#endif
        session_->CancelTravel();
        session_->profileBusy_ = false;
        session_->waitingForProfile_ = false;
    }
    session_->activeView_ = this;
    if (docObjectMode_) InstallJadeTravel(this);
    if (owner_) session_->siteWindow_ = owner_->m_hWnd;

    if (acquiringSession && JadeOS().modern() && tabBrowser_ && !session_->syncingZoom_)
    {
        TabSession* const tab = session_;
        CComPtr<IWebBrowser2> browser = tabBrowser_;
        CComVariant value;
        tab->syncingZoom_ = true;
        const HRESULT hr = browser->ExecWB(static_cast<OLECMDID>(kOpticalZoom),
            OLECMDEXECOPT_DONTPROMPTUSER, NULL, &value);
        if (session_ != tab) return true;
        tab->syncingZoom_ = false;
        if (!OwnsSession() || tabBrowser_ != browser.p) return true;
        if (SUCCEEDED(hr) && value.vt == VT_I4 && value.lVal >= 10 && value.lVal <= 1000)
        {
            tab->zoom_ = value.lVal;
            if (tab->pipeConnected_) SendCommand("ZOOM|" + std::to_string(tab->zoom_));
        }
        else Trace(L"IE optical zoom unavailable on attach", hr);
    }

    // Warm Vega reuse: reparent in 0ms if already running!
    if (session_->process_.valid() && WaitForSingleObject(session_->process_.get(), 0) == WAIT_TIMEOUT)
    {
        launchAttempted_ = true;
        profile_ = session_->profile_;
        browserPid_ = session_->browserPid_;
        pipeConnected_ = session_->pipeConnected_;
        canGoBack_ = session_->canGoBack_;
        canGoForward_ = session_->canGoForward_;
        tlsSummary_ = session_->tlsSummary_;
        pageTitle_ = session_->pageTitle_;

        const HWND shell = session_->shellHwnd_;
        if (shell && ::IsWindow(shell))
        {
            const bool reparenting = ::GetParent(shell) != m_hWnd;
            const LONG_PTR ex = ::GetWindowLongPtrW(shell, GWL_EXSTYLE);
            if (!session_->fullscreen_ && ex != VegaEmbeddedExStyle(ex))
                ChangeStyle(shell, VegaEmbeddedExStyle(ex), GWL_EXSTYLE);
            if (reparenting)
            {
                ThreadInput scoped(shell);
                ::SetParent(shell, m_hWnd);
            }
            if (!OwnsSession()) return true;
            if (::GetParent(shell) == m_hWnd)
            {
                ::ShowWindow(shell, SW_SHOWNA);
                if (!OwnsSession()) return true;
                if (reparenting || child_ != shell) ResetChildInput();
                child_ = shell;
                LogFocus(this, L"Browser input after warm reattach");
                CheckFirstAttachFocus();
                Resize();
                if (!OwnsSession()) return true;
                RefreshBrowserChrome();
                if (!OwnsSession()) return true;
                Trace(L"DocObject reparented warm Vega in 0ms");
            }
            else
                child_ = NULL;
        }

        if (!navDispatched_)
        {
            navDispatched_ = true;
            session_->restoreBrowserFocus_ = false;
            if (historyRestored_)
            {
                if (session_->sessionId_ == restoredSessionId_ && session_->pipeConnected_)
                {
                    session_->phase_ = TabSession::TravelPhase::RestoreAfterReattach;
                    if (!SetTravelTarget(restoredNavIndex_, positionCookie_, target_))
                        Trace(L"DocObject TravelLog restore could not be queued", static_cast<DWORD>(E_FAIL));
                }
                else if (!target_.empty() && session_->pipeConnected_)
                {
                    LogHistory(this, L"DocObject history NAV to different session on attach", session_->sessionId_,
                        restoredNavIndex_, target_, bindUrl_);
                    session_->expectedNavUrl_ = target_;
                    session_->currentUrl_ = target_;
                    SendCommand("NAV|" + EncodeUtf8(target_));
                }
            }
            else if (HasPrefix(bindUrl_, L"modernie:") && session_->pipeConnected_ &&
                     !session_->fallbackPending_ && session_->expectedNavUrl_.empty() &&
                     session_->currentUrl_ == target_)
            {
                // A failed IE handoff can leave Blink on the desired page.
                // Keep its live DOM, form state and position. Only replace
                // the protocol URL in IE's UI after activation.
                session_->restoreBrowserFocus_ = session_->hadFocusWhenParked_;
                urlCommitted_ = true;
                session_->updates_.push_back({target_, false});
                Trace(L"DocObject recovered the existing Blink page", 0, target_);
            }
            else if (!target_.empty() && session_->pipeConnected_)
            {
                if (!NavigateEmbedded(target_)) return false;
            }
        }
        if (m_hWnd && child_) PostMessage(WM_APP + 37, kAutomaticBrowserInput);
        return true;
    }

    // A busy profile resumes only from WM_TIMER after the top-level bind.
    if (session_->profileBusy_) return true;
    // Cold start Vega for this tab
    if (!launchAttempted_ && !target_.empty())
    {
        launchAttempted_ = true;
        session_->history_.assign(1, TabSession::Page{});
        session_->lastCommitSequence_ = 0;
        session_->lastCommitEntry_ = 0;
        session_->searchForwardEntry_ = 0;
        session_->vegaBack_ = session_->vegaForward_ = false;
        canGoBack_ = session_->canGoBack_ = false;
        canGoForward_ = session_->canGoForward_ = false;
        session_->CancelTravel();
        session_->phase_ = TabSession::TravelPhase::Initial;
        session_->pendingTravelSequence_ = 0;
        session_->pendingTravelEntry_ = 0;
        session_->pendingTravelUrl_.clear();
        session_->reloadQuiet_ = false;
        session_->externalNavigation_ = false;
        session_->current_history_index_ = 0;
        session_->expectedNavUrl_ = target_;
        session_->currentUrl_ = target_;
        session_->loading_ = true;
        session_->progress_ = 0;
        session_->loadText_ = JadeChromiumLabel("LoadConnect");
        navDispatched_ = true;
        Wide error;
        if (!Start(error))
        {
            Stop();
            Display(error);
            return false;
        }
    }
    return true;
}

void FrameControl::DetachSession()
{
    RemoveJadeTravel(m_hWnd);
    if (OwnsSession())
    {
        session_->findBar_.Close();
        if (!session_->loginList_.token.empty())
            SendCommand("LOGIN_END|" + session_->loginList_.token);
        session_->loginList_.Close();
        const std::string dialog = session_->scriptDialog_.Token();
        session_->scriptDialog_.Close();
        if (!dialog.empty()) SendCommand("DIALOG_REPLY|" + dialog + "|0|0|");
    }
    if (OwnsSession() && session_->mediaBar_.m_hWnd)
    {
        SendCommand("MEDIA_REPLY|" + session_->mediaBar_.token + "|DISMISS");
        session_->mediaBar_.Close();
    }
    ResetChildInput();
    if (OwnsSession()) ShowLoading(docInPlaceSite_, m_spClientSite, tabBrowser_, *session_, false);
    if (OwnsSession())
    {
        session_->hoverUrl_.clear();
        session_->statusShown_.clear();
    }
    if (session_)
    {
        if (session_->activeView_ == this && !session_->closing_)
        {
            if (session_->tabHwnd_ && !::IsWindow(session_->tabHwnd_))
                session_->TerminateShell();
            else
                session_->ParkShell();
        }
        session_->Release();
        session_ = NULL;
    }
    child_ = NULL;
}

bool IsAddressNotification(FrameControl* view, const Wide& url)
{
    if (!view) return false;
    CComCritSecLock<CComAutoCriticalSection> lock(g_sessionsLock);
    for (const auto& tab : g_tabSessions)
    {
        TabSession* session = tab.second;
        if (GetWindowThreadProcessId(session->m_hWnd, NULL) == GetCurrentThreadId() &&
            session->activeView_ == view && session->notifying_ && session->eventUrl_ == url)
            return true;
    }
    return false;
}

int JadeHistoryDirection(FrameControl* view, const Wide& url, bool hyperlink, bool* inProgress)
{
    if (inProgress) *inProgress = false;
    if (!view || !IsWebUrl(url)) return 0;
    CComCritSecLock<CComAutoCriticalSection> lock(g_sessionsLock);
    for (const auto& tab : g_tabSessions)
    {
        TabSession* session = tab.second;
        if (GetWindowThreadProcessId(session->m_hWnd, NULL) != GetCurrentThreadId() ||
            session->activeView_ != view) continue;
        const bool traveling = session->phase_ == TabSession::TravelPhase::NativeTraversal ||
            session->phase_ == TabSession::TravelPhase::VegaTraversal ||
            session->phase_ == TabSession::TravelPhase::RestoreAfterReattach;
        if (traveling && (session->pendingTravelUrl_ == url || session->expectedNavUrl_ == url))
        {
            if (inProgress) *inProgress = true;
            const int cursor = session->TravelIndex();
            return session->pendingIndex_ >= 0 && session->pendingIndex_ < cursor ? -1 : 1;
        }
        if (hyperlink) return 0;
        const int cursor = session->TravelIndex();
        int bestDirection = 0;
        int bestDistance = INT_MAX;
        for (int i = 0; session->HasPage(i); ++i)
        {
            if (i == cursor || !session->EntryId(i) || session->history_[i].url != url)
                continue;
            const int delta = i - cursor;
            const int distance = delta < 0 ? -delta : delta;
            if (distance < bestDistance || (distance == bestDistance && delta < 0))
            {
                bestDistance = distance;
                bestDirection = delta < 0 ? -1 : 1;
            }
        }
        return bestDirection;
    }
    return 0;
}

bool JadeTravelToHistoryUrl(FrameControl* view, const Wide& url)
{
    if (!view || !IsWebUrl(url)) return false;
    int targetEntryId = 0;
    {
        CComCritSecLock<CComAutoCriticalSection> lock(g_sessionsLock);
        for (const auto& tab : g_tabSessions)
        {
            TabSession* session = tab.second;
            if (GetWindowThreadProcessId(session->m_hWnd, NULL) != GetCurrentThreadId() ||
                session->activeView_ != view) continue;
            if (!session->pipeConnected_) return false;
            const bool traveling = session->phase_ == TabSession::TravelPhase::NativeTraversal ||
                session->phase_ == TabSession::TravelPhase::VegaTraversal ||
                session->phase_ == TabSession::TravelPhase::RestoreAfterReattach;
            if (traveling && (session->pendingTravelUrl_ == url || session->expectedNavUrl_ == url))
            {
                if (session->pendingTravelSequence_)
                    return true;
                targetEntryId = session->pendingTravelEntry_;
                break;
            }
            const int cursor = session->TravelIndex();
            int bestDistance = INT_MAX;
            for (int i = 0; session->HasPage(i); ++i)
            {
                if (i == cursor || !session->EntryId(i) || session->history_[i].url != url)
                    continue;
                const int delta = i - cursor;
                const int distance = delta < 0 ? -delta : delta;
                if (distance < bestDistance || (distance == bestDistance && delta < 0))
                {
                    bestDistance = distance;
                    targetEntryId = session->EntryId(i);
                }
            }
            break;
        }
    }
    if (targetEntryId <= 0) return false;
    const HRESULT hr = view->SetPositionCookie(static_cast<DWORD>(targetEntryId));
    if (hr != S_OK) return false;
    {
        CComCritSecLock<CComAutoCriticalSection> lock(g_sessionsLock);
        for (const auto& tab : g_tabSessions)
        {
            TabSession* session = tab.second;
            if (GetWindowThreadProcessId(session->m_hWnd, NULL) != GetCurrentThreadId() ||
                session->activeView_ != view) continue;
            if (session->pendingTravelEntry_ == targetEntryId && session->pendingTravelUrl_ == url)
                session->phase_ = TabSession::TravelPhase::NativeTraversal;
            break;
        }
    }
    return true;
}

namespace {
    Wide StripFramePrefix(const Wide& url) { return StripFrameScheme(url); }

const ULONG kAddTravelEntry = 60;
const ULONG kUpdateTravelEntry = 61;
const ULONG kUpdateBackForwardState = 62;

bool SearchTravelUrl(const Wide& url, const wchar_t* requiredDomain = NULL)
{
    const size_t scheme = url.find(L"://");
    if (scheme == Wide::npos) return false;
    const size_t start = scheme + 3;
    const Wide host = url.substr(start, url.find_first_of(L"/:?#", start) - start);
    for (const wchar_t* domain : {L"msn.com", L"bing.com"})
    {
        if (requiredDomain && _wcsicmp(requiredDomain, domain)) continue;
        const size_t length = wcslen(domain);
        if (host.size() < length) continue;
        const size_t pos = host.size() - length;
        if ((!pos || host[pos - 1] == L'.') && !_wcsicmp(host.c_str() + pos, domain)) return true;
    }
    return false;
}

DWORD TravelBackCount(ITravelLogStg* log, const wchar_t* stage)
{
    DWORD count = 0;
    const HRESULT hr = log ? log->GetCount(TLEF_RELATIVE_BACK, &count) : E_NOINTERFACE;
    Trace(L"TravelLog GetCount", hr, Wide(stage) + L" back=" +
        (hr == S_OK ? std::to_wstring(count) : Wide(L"unknown")));
    return hr == S_OK ? count : MAXDWORD;
}

bool RelativeTravelUrl(ITravelLogStg* log, int offset, Wide& url)
{
    CComPtr<ITravelLogEntry> entry;
    HRESULT hr = log->GetRelativeEntry(offset, &entry);
    CComHeapPtr<wchar_t> address;
    if (hr == S_OK && entry) hr = entry->GetURL(&address);
    if (hr != S_OK || !address)
    {
        Trace(L"TravelLog relative URL unavailable", hr, std::to_wstring(offset));
        return false;
    }
    url = StripFramePrefix(static_cast<LPWSTR>(address));
    return true;
}

bool CanInsertTravelUrl(ITravelLogStg* log, DWORD count, bool back, const Wide& url)
{
    if (!log || count == MAXDWORD || count > INT_MAX) return false;
    for (DWORD i = 0; i < count; ++i)
    {
        const int offset = static_cast<int>(i + 1);
        Wide existing;
        if (!RelativeTravelUrl(log, back ? -offset : offset, existing)) return false;
        if (existing == url)
        {
            Trace(L"TravelLog entry already present", ERROR_SUCCESS,
                std::to_wstring(back ? -offset : offset));
            return false;
        }
    }
    return true;
}

bool AtSearchStart(const TabSession* tab)
{
    return tab->searchForwardEntry_ > 0 && tab->current_history_index_ == 0 &&
        tab->EntryId(1) == tab->searchForwardEntry_;
}

bool ExecTravelCommand(IOleCommandTarget* target, ULONG command)
{
    const Wide id = L"command=" + std::to_wstring(command);
    if (!target)
    {
        Trace(L"TravelLog missing command target", static_cast<DWORD>(E_NOINTERFACE), id);
        return false;
    }
    // These are DocObject notifications. IE can accept Exec even when it
    // does not advertise an enabled UI command. Send each exactly once
    // while the caller still owns the departing snapshot.
    OLECMD status = {command, 0};
    const HRESULT query = target->QueryStatus(NULL, 1, &status, NULL);
    if (query != S_OK || !(status.cmdf & OLECMDF_SUPPORTED) || !(status.cmdf & OLECMDF_ENABLED))
        Trace(L"TravelLog QueryStatus advisory", query, id + L" flags=" + std::to_wstring(status.cmdf));
    const HRESULT hr = target->Exec(NULL, command, OLECMDEXECOPT_DONTPROMPTUSER, NULL, NULL);
    Trace(L"TravelLog Exec", hr, id);
    return hr == S_OK;
}

void FreezePage(TabSession* tab, int index, const Wide& fallbackUrl, const Wide& fallbackTitle)
{
    if (!tab || !tab->HasPage(index)) return;
    const TabSession::Page& page = tab->history_[index];
    tab->departing_.sessionId = tab->sessionId_;
    tab->departing_.entryId = page.nav_entry_id;
    tab->departing_.historyIndex = index;
    tab->departing_.url = page.url.empty() ? fallbackUrl : page.url;
    tab->departing_.title = page.title.empty() ? fallbackTitle : page.title;
    tab->departing_.active = IsWebUrl(tab->departing_.url) && tab->departing_.sessionId.size() < 39;
}

void PublishTravelCommands(IOleCommandTarget* target, IWebBrowser2* browser, HWND view,
    bool back, bool forward)
{
    const CComPtr<IOleCommandTarget> commands(target);
    const CComPtr<IWebBrowser2> activeBrowser(browser);
    NotifyTravelState(activeBrowser, CSC_NAVIGATEBACK, back);
    NotifyTravelState(activeBrowser, CSC_NAVIGATEFORWARD, forward);

    OLECMD status = {kUpdateBackForwardState, 0};
    const DWORD required = OLECMDF_SUPPORTED | OLECMDF_ENABLED;
    if (commands && commands->QueryStatus(NULL, 1, &status, NULL) == S_OK &&
        (status.cmdf & required) == required)
    {
        const HRESULT hr = commands->Exec(NULL, kUpdateBackForwardState,
            OLECMDEXECOPT_DONTPROMPTUSER, NULL, NULL);
        Trace(L"TravelLog Exec", hr, L"command=62");
        // IE can republish stale native cursor states during command 62.
        NotifyTravelState(activeBrowser, CSC_NAVIGATEBACK, back);
        NotifyTravelState(activeBrowser, CSC_NAVIGATEFORWARD, forward);
    }
    UpdateJadeButtons(view, back, forward);
}
}

void FrameBho::QueueAddressSync(const Wide& url)
{
    // Wake the owning view without competing with real BHO navigations.
    // The normal poll also drains the queue if IE is still busy.
    if (control_ && control_->BrowserView() && IsFrameUrl(url))
        ::PostMessageW(control_->BrowserView(), WM_TIMER, kAddressUpdate, 0);
}

void FrameControl::SyncAddressBar(const Wide& url)
{
    if (!OwnsSession() || !viewShown_ || !docInPlaceActive_ || !m_spClientSite ||
        !tabBrowser_ || session_->notifying_ || IsDocObjectBindActive())
        return;

    const ScopedDocObjectCall call;
    TabSession* const tab = session_;
    tab->AddRef();
    struct ReleaseTab { TabSession* tab; ~ReleaseTab() { tab->Release(); } } hold = {tab};
    const CComPtr<IWebBrowser2> browser = tabBrowser_;
    const CComPtr<IOleClientSite> site = m_spClientSite;
    const DWORD serial = SiteNavigationId(tab->siteWindow_);
    const auto current = [&]() {
        return session_ == tab && OwnsSession() && viewShown_ && m_spClientSite == site.p &&
            tabBrowser_ == browser.p && SiteNavigationId(tab->siteWindow_) == serial;
    };
    VARIANT_BOOL busy = VARIANT_FALSE;
    READYSTATE ready = READYSTATE_UNINITIALIZED;
    // ShowLoading makes IE report itself busy. Wait only for IE's own work, or
    // the address, lock and zone stay behind until the page stops loading.
    const bool onlyVega = tab->loadingShown_ && !serial && HasObservedNavigation(tab->siteWindow_);
    if ((SUCCEEDED(browser->get_Busy(&busy)) && busy == VARIANT_TRUE && !onlyVega) ||
        (SUCCEEDED(browser->get_ReadyState(&ready)) && ready < READYSTATE_INTERACTIVE))
        return;
    CComPtr<IDispatch> document;
    browser->get_Document(&document);
    CComQIPtr<IModernIEFrame> jade(document);
    if (!jade || !jade.IsEqualObject(static_cast<IModernIEFrame*>(this)) || !current() ||
        tab->updates_.empty() || tab->updates_.front().url != url)
        return;

    const auto update = tab->updates_.front();
    // Older commits may have reached IE while this update waited for ReadyState.
    // Recheck identity before appending to the committed page list.
    const int known = tab->KnownPosition(update.entryId);
    const int restore = known >= 0 ? known :
        tab->HasPage(update.restoreIndex) ? update.restoreIndex : -1;
    const bool add = update.addEntry && restore < 0;
    if (update.entryId && (SearchTravelUrl(url) || SearchTravelUrl(currentUrl_)))
        Trace(L"Jade TravelLog decision", 0, L"entry_id=" + std::to_wstring(update.entryId) +
            L" action=" + (add ? L"add" : restore >= 0 ? L"restore" :
                update.kind == 'R' ? L"replace" : update.kind == 'L' ? L"reload" : L"update"));
#ifndef BUILD_LEGACY_IE6
    if (update.kind == 'L')
    {
        tab->phase_ = TabSession::TravelPhase::Reload;
        tab->reloadQuiet_ = true;
    }
    else if (update.kind == 'R')
    {
        tab->phase_ = TabSession::TravelPhase::Replace;
        tab->reloadQuiet_ = false;
    }
    else if (update.kind == 'T')
    {
        tab->reloadQuiet_ = false;
        if (tab->phase_ != TabSession::TravelPhase::NativeTraversal &&
            tab->phase_ != TabSession::TravelPhase::VegaTraversal &&
            tab->phase_ != TabSession::TravelPhase::RestoreAfterReattach)
            tab->phase_ = TabSession::TravelPhase::NativeTraversal;
    }
    else if (add)
    {
        tab->reloadQuiet_ = false;
        tab->phase_ = update.kind == 'S' ? TabSession::TravelPhase::SameDocumentNewEntry
                                         : TabSession::TravelPhase::NewEntry;
    }
#endif
    if (restore >= 0) tab->current_history_index_ = restore;
    if (!add && update.entryId)
    {
        tab->history_[tab->current_history_index_].nav_entry_id = update.entryId;
    }
    tab->updates_.pop_front();
    CComBSTR location;
    if (!add && restore < 0 && currentUrl_ == url && SUCCEEDED(browser->get_LocationURL(&location)) &&
        location && url == static_cast<LPCWSTR>(location))
    {
        if (current()) {
            tab->history_[tab->current_history_index_].url = url;
            if (url == tab->currentUrl_) tab->history_[tab->current_history_index_].title = pageTitle_;
            ShowSecurityLock(docInPlaceSite_, site, browser, tab);
            if (current()) RefreshZone(docInPlaceSite_, *tab);
        }
        return; // IE already completed this load at the right address.
    }
    if (!current()) return;
    const ScopedActivation notifying(tab->notifying_);
    tab->eventUrl_ = url;
    tab->savingUrl_ = currentUrl_;
    currentUrl_ = url; // GetCurMoniker, GetUrlForEvents and GetAddressBarUrl.
    const int previous = tab->current_history_index_;
#ifndef BUILD_LEGACY_IE6
    CComQIPtr<IServiceProvider> services(site);
    CComPtr<IDocObjectService> events;
    CComPtr<IWebBrowserEventsService> webEvents;
    if (services)
    {
        if (JadeEdgeHost())
            services->QueryService(__uuidof(IWebBrowserEventsService), IID_PPV_ARGS(&webEvents));
        if (!webEvents)
            services->QueryService(SID_SShellBrowser, IID_PPV_ARGS(&events));
        if (!events && !webEvents && !JadeEdgeHost())
            services->QueryService(__uuidof(IWebBrowserEventsService), IID_PPV_ARGS(&webEvents));
    }
    CComQIPtr<IOleCommandTarget> commands(docInPlaceSite_);
    if (!commands) commands = site.p;
    CComQIPtr<IHTMLWindow2> window(static_cast<IModernIEFrame*>(this));
    if (!current()) return;
    // IE owns the boundary outside this DocObject. Internal visits are
    // selected exclusively by Vega entry ID, including same-document visits.
    if ((events || webEvents) && window && add)
    {
        // ChromeActiveDocument::UpdateNavigationState. Blink has already
        // committed. This is a notification, never a request to bind a URL.
        BOOL cancel = FALSE;
        VARIANT_BOOL cancelEvent = VARIANT_FALSE;
        if (events)
            events->FireBeforeNavigate2(NULL, url.c_str(), 0, NULL, NULL, 0, NULL, FALSE, &cancel);
        else
            webEvents->FireBeforeNavigate2Event(&cancelEvent);
        if (!current()) return;
    }
    if (!current() || previous != tab->current_history_index_) return;
    CComPtr<ITravelLogStg> searchLog;
    TabSession::DepartingSnapshot searchPage;
    DWORD backBefore = MAXDWORD;
    if (add)
    {
        FreezePage(tab, previous, tab->savingUrl_.empty() ? currentUrl_ : tab->savingUrl_, pageTitle_);
        const Wide sessionId = tab->sessionId_;
        if (SearchTravelUrl(url) || SearchTravelUrl(tab->savingUrl_))
            Trace(L"Jade search departing snapshot", tab->departing_.entryId,
                tab->departing_.active ? L"ready" : L"unavailable");
        if (tab->departing_.active && tab->departing_.entryId > 0 &&
            SearchTravelUrl(tab->departing_.url, L"msn.com") && SearchTravelUrl(url, L"bing.com"))
        {
            searchPage = tab->departing_;
            if (previous == 0 && JadeEdgeHost()) tab->searchForwardEntry_ = update.entryId;
            AttachTravelLog();
            searchLog = travelLog_;
            backBefore = TravelBackCount(searchLog, L"before command=60");
        }
        if (tab->departing_.active && current() && tab->sessionId_ == sessionId &&
            previous == tab->current_history_index_)
            ExecTravelCommand(commands, kAddTravelEntry);
        tab->departing_.active = false;
        if (searchLog) TravelBackCount(searchLog, L"after command=60");
        if (!current() || tab->sessionId_ != sessionId || previous != tab->current_history_index_)
            return;
    }
#endif
    if (add)
    {
        tab->AppendPage();
    }
    tab->savingUrl_.clear();
    if (update.entryId)
        tab->history_[tab->current_history_index_].nav_entry_id = update.entryId;
    tab->history_[tab->current_history_index_].url = url;
    if (url == tab->currentUrl_) tab->history_[tab->current_history_index_].title = pageTitle_;
    target_ = url;
#ifndef BUILD_LEGACY_IE6
    if ((events || webEvents) && window)
    {
        HRESULT hr = events ? events->FireNavigateComplete2(window, 0) :
            webEvents->FireNavigateComplete2Event();
        if (events && (hr == E_NOTIMPL || hr == E_NOINTERFACE) && current())
        {
            services->QueryService(__uuidof(IWebBrowserEventsService), IID_PPV_ARGS(&webEvents));
            if (webEvents && current())
            {
                events.Release();
                hr = webEvents->FireNavigateComplete2Event();
            }
        }
        Trace(L"DocObject notified IE of in-place navigation", hr, url);
        if (current() && SUCCEEDED(hr))
        {
            if (events) events->FireDocumentComplete(window, 0);
            else webEvents->FireDocumentCompleteEvent();
        }
    }
    else
        Trace(L"DocObject navigation event service unavailable", static_cast<DWORD>(E_NOINTERFACE), url);
    // IE clears the lock when it processes the navigation events above.
    if (current()) ShowSecurityLock(docInPlaceSite_, site, browser, tab);
    if (current()) RefreshZone(docInPlaceSite_, *tab);
    if (current())
    {
        const int activeEntry = tab->EntryId(tab->current_history_index_);
        canGoBack_ = tab->canGoBack_ = tab->ReportedTravel(true, activeEntry);
        canGoForward_ = tab->canGoForward_ = tab->ReportedTravel(false, activeEntry);
        if (searchLog && current()) TravelBackCount(searchLog, L"before command=62");
        if (current())
            PublishTravelCommands(commands, browser, m_hWnd, canGoBack_, canGoForward_);

        // IE may defer its snapshot until NavigateComplete or the state refresh.
        // Check the final cursor before inserting a URL-only entry. The BHO
        // maps that URL back to the existing Vega entry on BeforeNavigate2.
        const auto sameSearch = [&]() {
            return searchLog && current() && tab->sessionId_ == searchPage.sessionId &&
                tab->current_history_index_ == previous + 1 && tab->EntryId(previous) == searchPage.entryId &&
                tab->EntryId(previous + 1) == update.entryId && tab->pendingIndex_ < 0;
        };
        if (sameSearch())
        {
            const DWORD backAfter = TravelBackCount(searchLog, L"after command=62");
            Wide prior;
            if (backBefore != MAXDWORD && backAfter <= backBefore &&
                CanInsertTravelUrl(searchLog, backAfter, true, searchPage.url) &&
                sameSearch())
            {
                CComPtr<ITravelLogEntry> inserted;
                const Wide& title = searchPage.title.empty() ? searchPage.url : searchPage.title;
                // NULL is relative to the current cursor. TRUE places MSN behind Bing.
                const HRESULT hr = searchLog->CreateEntry(searchPage.url.c_str(), title.c_str(),
                    NULL, TRUE, &inserted);
                Trace(L"TravelLog CreateEntry MSN", hr, L"entry_id=" + std::to_wstring(searchPage.entryId));
                if (sameSearch())
                {
                    const DWORD repaired = TravelBackCount(searchLog, L"after CreateEntry");
                    if (repaired != MAXDWORD && repaired && RelativeTravelUrl(searchLog, -1, prior) &&
                        prior == searchPage.url && sameSearch())
                    {
                        PublishTravelCommands(commands, browser, m_hWnd, canGoBack_, canGoForward_);
                        if (sameSearch()) TravelBackCount(searchLog, L"after repair command=62");
                    }
                }
            }
        }
    }
    if (current() && commands)
        commands->Exec(NULL, OLECMDID_UPDATECOMMANDS, 0, NULL, NULL);
#endif
}

bool FrameControl::Bind()
{
    if (docObjectMode_) return AttachOrStartSession();
    if (launchAttempted_) return true;
    if (binding_) return false;
    CComPtr<IModernIEFrame> keepAlive(this);
    binding_ = true;
    const bool direct = IsWebUrl(suppliedUrl_);
    if (direct)
    {
        target_ = suppliedUrl_;
        ticket_ = suppliedKey_;
    }
    else
    {
        owner_ = FrameBho::Claim(m_spClientSite, suppliedKey_, suppliedUrl_, ownerRef_, target_, ticket_);
        if (!owner_)
        {
            binding_ = false;
            return false;
        }
        owner_->BindControl(this);
    }
    currentUrl_ = target_;
    binding_ = false;
    return AttachOrStartSession();
}

LRESULT FrameControl::AttachNavigationOwner(UINT, WPARAM, LPARAM, BOOL&)
{
    CComPtr<IModernIEFrame> keepAlive(this);
    if (!owner_ && session_ && session_->process_.valid())
    {
        if (!tabBrowser_) FrameBho::QueryTabBrowser(m_spClientSite, &tabBrowser_);
        if (tabBrowser_)
            owner_ = FrameBho::AttachDocObjectBrowser(tabBrowser_, ownerRef_);
        if (owner_)
        {
            owner_->BindControl(this);
            if (pipeConnected_ && CanHostFlash()) SendCommand("FLASH_ENABLE");
            RefreshBrowserChrome();
        }
    }
    return 0;
}

bool FrameControl::Start(Wide& error)
{
    if (!session_) return false;
    const Wide directory = ModuleDirectory();
    const Wide exe = FindJadeShell(directory);
    if (exe.empty())
    {
        Trace(L"Vega executable lookup failed", ERROR_FILE_NOT_FOUND);
        error = L"The Jade engine was not found in this installation.";
        return false;
    }
    const Wide shellDirectory = exe.substr(0, exe.find_last_of(L'\\'));
    const bool vega = !_wcsicmp(exe.c_str() + shellDirectory.size() + 1, L"vega.exe");
    const WORD ie = IeHostMajorVersion();
    const bool legacyProfile = ie == 7 || ie == 8;
    const bool restrictedProfile = IsLowIntegrity() || JadeOS().container;
    Wide profile;
    const bool inPrivate = session_->private_ = JadeInPrivate();
    const DWORD profileError = inPrivate ?
        LockPrivateProfile(PrivateSessionFolder(tabBrowser_, m_hWnd), profile, session_->profileLock_,
            legacyProfile, restrictedProfile) :
        LockPersistentProfile(profile, session_->profileLock_, legacyProfile, restrictedProfile,
            session_->separateProfile_);
    const bool joining = profileError == ERROR_BUSY && !session_->profileLock_.valid();
    if (profileError != ERROR_SUCCESS && !joining)
    {
        session_->profileLock_.reset();
        Trace(L"Vega profile preparation failed", profileError, profile);
        error = inPrivate ? L"Could not create the temporary InPrivate profile. Jade did not open the page." :
            L"Could not secure or lock the Jade profile.";
        return false;
    }
    // The window of an allowed pop-up joins with the token of its page.
    Wide nonce;
    if (joining) StripFrameScheme(bindUrl_, &nonce);
    if (nonce.empty()) nonce = NewTicket();
    if (nonce.empty())
    {
        error = L"Could not create a browser session identifier.";
        return false;
    }
    wchar_t pid[16];
    wsprintfW(pid, L"%lu", GetCurrentProcessId());
    const Wide pipe = Wide(vega ? L"\\\\.\\pipe\\Jade_" : kPipePrefix) + pid + L"_" + nonce;
    const Wide jobName = L"Jade_" + nonce;
    session_->pipe_.reset(CreateShellPipe(pipe));
    if (!session_->pipe_.valid())
    {
        Trace(L"Vega pipe creation failed", GetLastError());
        error = L"Could not create the Vega pipe.";
        return false;
    }

    session_->ie8_ = ie == 8;
    const HWND embedParent = session_->ie8_ && session_->m_hWnd ? session_->m_hWnd : m_hWnd;
    if (joining && !session_->lease_.Join(
        ProfileIoPath(profile + L"\\ModernIEFrame.lock", restrictedProfile), nonce,
        embedParent, session_->job_, session_->process_, session_->browserPid_, restrictedProfile))
    {
        session_->lease_.Leave();
        session_->pipe_.reset();
        session_->process_.reset();
        session_->job_.reset();
        session_->browserPid_ = 0;
        const bool timedOut = session_->waitingForProfile_ &&
            GetTickCount() - session_->profileWaitStart_ >= kLaunchTimeout;
        // A tab outside Protected Mode owns this profile. Windows denies its
        // browser to a Low tab, and that browser must not host Low content. An
        // AppContainer has its own object names and only sees a missing owner.
        const Wide separate = ProtectedProfileParent();
        if (restrictedProfile && !inPrivate && !session_->separateProfile_ &&
            (session_->lease_.Denied() || timedOut) && !separate.empty() &&
            _wcsicmp(profile.c_str(), (separate + L"\\User Data").c_str()))
        {
            Trace(L"Jade profile owner is outside Protected Mode, using the protected profile",
                session_->lease_.Denied() ? ERROR_ACCESS_DENIED : ERROR_TIMEOUT, profile);
            session_->separateProfile_ = true;
            session_->profileWaitStart_ = GetTickCount();
            return Start(error);
        }
        if (timedOut)
        {
            error = L"The active Jade browser could not accept this tab.";
            return false;
        }
        if (!session_->profileBusy_)
        {
            if (!SetTimer(kPoll, 50))
            {
                error = L"Could not start the Jade profile timer.";
                return false;
            }
            session_->profileBusy_ = true;
        }
        launchAttempted_ = false;
        return true;
    }
    if (session_->profileBusy_) SetTimer(kPoll, 40);
    session_->profileBusy_ = session_->waitingForProfile_ = false;
    profile_ = session_->profile_ = profile;
    if (joining)
    {
        browserPid_ = session_->browserPid_;
        started_ = session_->started_ = GetTickCount();
        Trace(L"Vega joined profile owner", browserPid_, profile);
        return true;
    }
    {
        // Every start of a Vega, private or not, removes what a crashed or killed
        // InPrivate session has left. Running sessions hold their own lock.
        const Wide present = inPrivate ? profile.substr(profile.find_last_of(L'\\') + 1) : Wide();
        SweepJadePrivateProfiles(ProtectedProfileParent(), present);
        if (!restrictedProfile) SweepJadePrivateProfiles(ProfileParent(), present);
    }
    Trace(inPrivate ? L"Vega uses a temporary InPrivate profile" : L"Vega locked persistent profile", 0, profile);
    Trace(L"Vega pipe created");
    session_->job_.reset(CreateJobObjectW(NULL, jobName.c_str()));
    if (!session_->job_.valid() || GetLastError() == ERROR_ALREADY_EXISTS)
    {
        error = L"Could not create a Vega process job.";
        return false;
    }
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits = {0};
    limits.BasicLimitInformation.LimitFlags = 0x00002000; // JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE
    if (!SetInformationJobObject(session_->job_.get(), JobObjectExtendedLimitInformation, &limits, sizeof(limits)))
    {
        const Wide readyName = jobName + L"_ready";
        session_->guardStop_.reset(CreateJadeEvent(jobName + L"_stop"));
        Handle ready(CreateJadeEvent(readyName));
        const Wide bridge = directory + L"\\ModernIEFrameBridge.exe";
        PROCESS_INFORMATION guard = {0};
        if (!session_->guardStop_.valid() || !ready.valid() ||
            !StartProcess(bridge, Quote(bridge) + L" --watch " + pid + L" " + Quote(jobName),
                directory, CREATE_NO_WINDOW, guard))
        {
            error = L"Could not start the browser job watchdog.";
            return false;
        }
        Handle guardProcess(guard.hProcess), guardThread(guard.hThread);
        HANDLE signals[] = {ready.get(), guardProcess.get()};
        if (WaitForMultipleObjects(2, signals, FALSE, 3000) != WAIT_OBJECT_0)
        {
            error = L"The browser job watchdog did not initialize.";
            return false;
        }
    }

    bool safeMode = false, unclean = false;
    if (vega)
    {
        session_->startupState_ = ProfileIoPath(profile + L"\\startup.state", restrictedProfile);
        session_->startupStateRestricted_ = restrictedProfile;
        if (HasUncleanVegaStart(session_->startupState_, restrictedProfile))
        {
            // The modal prompt can pump IE teardown and document handoff messages.
            CComPtr<IModernIEFrame> keepView(this);
            CComPtr<TabSession> pending(session_);
            safeMode = PromptJadeSafeMode(m_hWnd);
            if (!OwnsSession() || session_ != pending.p || session_->closing_) return false;
            unclean = true;
            if (!safeMode)
            {
                session_->startupPending_ = true;
                session_->ClearVegaStart();
            }
        }
    }
    const Wide gpu = safeMode ? L" --use-gl=angle --use-angle=swiftshader --enable-unsafe-swiftshader" :
        GpuArguments(directory, unclean);
    if (safeMode)
    {
        Trace(L"Jade Safe Mode active: requesting software rendering");
        CComCritSecLock<CComAutoCriticalSection> lock(gpuLock);
        gpuState = JadeGpuState();
        gpuState.source = JadeGpuState::SafeMode;
    }
    // The log of an InPrivate session lives and goes with its profile.
    const Wide chromeLog = inPrivate ? profile + L"\\vega.log" :
        DiagnosticFile((L"Jade-vega-" + nonce + L".log").c_str());
    const bool directWrite = HasDirectWrite(exe, shellDirectory);
    if (!directWrite)
        Trace(L"Vega launch uses --disable-direct-write (dwrite.dll unavailable)");
    wchar_t parent[16];
    swprintf_s(parent, _countof(parent), L"%lX", HandleToULong(IeHostMajorVersion() == 8 && session_->m_hWnd ? session_->m_hWnd : m_hWnd));
    MEMORYSTATUSEX memory = {};
    memory.dwLength = sizeof(memory);
    Wide heapLimit;
    if (GlobalMemoryStatusEx(&memory) && memory.ullTotalPhys <= (4ull << 30))
    {
        const unsigned heap = memory.ullTotalPhys <= (1ull << 30) ? 128 :
                              memory.ullTotalPhys <= (2ull << 30) ? 256 : 512;
        wchar_t heapArg[64];
        swprintf_s(heapArg, L" --js-flags=--max-old-space-size=%u", heap);
        heapLimit = heapArg;
        if (memory.ullTotalPhys <= (2560ull << 20))
        {
            // A driver fault in the browser process ends the session. Only
            // D3D11 drivers are trusted there, which XP and Vista never use.
            // Chromium can restart or replace a separate GPU process.
            if (!safeMode && gpu.find(L"--use-angle=d3d11") != Wide::npos)
                heapLimit += L" --in-process-gpu";
            heapLimit += L" --renderer-process-limit=2";
        }
    }
    if (LOBYTE(LOWORD(GetVersion())) < 6)
        heapLimit += L" --disable-accelerated-video-decode --disable-accelerated-video-encode"
                     L" --disable-features=MediaFoundationClearPlayback,MediaFoundationVideoCapture";
    if (inPrivate)
    {
        heapLimit += L" --jade-private --disable-gpu-shader-disk-cache";
        // Cat's lists are public. An InPrivate session reads them and stores nothing.
        const Wide lists = JadePrimaryProfile();
        if (!lists.empty()) heapLimit += L" --jade-rules-dir=" + Quote(lists);
    }
    const Wide command = Quote(exe) + heapLimit + L" --user-data-dir=" + Quote(profile) +
        L" --parent-hwnd=" + parent +
        (chromeLog.empty() ? Wide() : L" --enable-logging --log-file=" + Quote(chromeLog)) +
        (vega ? L" --jade-pipe=" : L" --modernie-pipe=") + Quote(pipe) + L" --lang=" + Quote(UserUiCulture()) +
        // Without an invariant TSC (Core 2, Atom N270), Chromium otherwise picks
        // QPC or the cheaper tick count at random for each launch.
        L" --process-per-site --force-high-res-timeticks=disabled" +
        gpu +
        (directWrite ? L"" : L" --disable-direct-write") + L" " + Quote(target_);
    Trace(L"Vega executable located", 0, exe);
    const DWORD launchFlags = CREATE_SUSPENDED | CREATE_NO_WINDOW;
    const Wide standardLog = chromeLog.empty() || inPrivate ? Wide() : chromeLog + L".stdio";
    if (session_->ie8_)
        Trace(L"IE8 Vega launch uses widget-only discovery");
    bool breakFirst = false;
    bool mayBreak = !JadeOS().modern();
    if (JadeOS().modern())
    {
        BOOL inJob = FALSE;
        if (!IsProcessInJob(GetCurrentProcess(), NULL, &inJob))
            Trace(L"Cannot inspect IE job membership", GetLastError());
        else if (inJob)
        {
            // NT 6.1 has single-level jobs. NT 6.2+ may nest when the
            // parent job permits it. Never request an unauthorized breakaway.
            JOBOBJECT_EXTENDED_LIMIT_INFORMATION parentJob = {};
            if (QueryInformationJobObject(NULL, JobObjectExtendedLimitInformation,
                                          &parentJob, sizeof(parentJob), NULL))
            {
                DWORD flags = parentJob.BasicLimitInformation.LimitFlags;
                mayBreak = (flags & JOB_OBJECT_LIMIT_BREAKAWAY_OK) != 0 &&
                    !(flags & JOB_OBJECT_LIMIT_SILENT_BREAKAWAY_OK);
                breakFirst = !JadeOS().supportsContainers() && mayBreak;
                Trace(L"Vega inherited job flags", flags);
            }
        }
    }
    for (int attempt = 0; attempt < 2; ++attempt)
    {
        PROCESS_INFORMATION pi = {0};
        if (attempt && !mayBreak) break;
        const bool breakAway = breakFirst != (attempt != 0);
        const DWORD flags = launchFlags | (breakAway ? CREATE_BREAKAWAY_FROM_JOB : 0);
        if (!StartProcess(exe, command, shellDirectory, flags, pi, standardLog))
        {
            Trace(L"Vega CreateProcess failed", GetLastError());
            if (!attempt) continue;
            break;
        }
        session_->process_.reset(pi.hProcess);
        Handle thread(pi.hThread);
        if (!AssignProcessToJobObject(session_->job_.get(), session_->process_.get()))
        {
            Trace(L"Vega job assignment failed", GetLastError());
            TerminateProcess(session_->process_.get(), 1);
            session_->process_.reset();
            continue;
        }
        // The child's copy lasts until process exit, including when IE
        // exits before the job or XP watchdog has finished shutting down.
        HANDLE childLock = NULL;
        if (!DuplicateHandle(GetCurrentProcess(), session_->profileLock_.get(),
            session_->process_.get(), &childLock, 0, FALSE, DUPLICATE_SAME_ACCESS))
        {
            Trace(L"Vega profile lock transfer failed", GetLastError(), profile);
            break;
        }
        if (!session_->lease_.Publish(session_->profileLock_.get(), nonce, pi.dwProcessId))
        {
            Trace(L"Vega profile publication failed", GetLastError());
            break;
        }
        session_->MarkVegaStart(pi.dwProcessId);
        if (ResumeThread(thread.get()) != static_cast<DWORD>(-1))
        {
            browserPid_ = pi.dwProcessId;
            session_->browserPid_ = pi.dwProcessId;
            Trace(L"Vega started, child PID", pi.dwProcessId);
            session_->LogSecurity();
            started_ = GetTickCount();
            session_->started_ = started_;
            return true;
        }
        break;
    }
    error = L"Could not launch Vega in a process job.";
    return false;
}

bool FrameControl::Embed(HWND window)
{
    if (!OwnsSession()) return false;
    const bool ie8 = session_->ie8_;
    if (!IsVegaWidget(window)) return false;
    const LONG_PTR oldStyle = ::GetWindowLongPtrW(window, GWL_STYLE);
    const LONG_PTR oldExStyle = ::GetWindowLongPtrW(window, GWL_EXSTYLE);
    const LONG_PTR embedded =
        (oldStyle & ~(WS_CAPTION | WS_THICKFRAME | WS_BORDER | WS_DLGFRAME | WS_POPUP)) |
        WS_CHILD | WS_VISIBLE | WS_CLIPSIBLINGS;
    const LONG_PTR embeddedEx = VegaEmbeddedExStyle(oldExStyle);
    if (::GetParent(window) == m_hWnd &&
        (oldStyle & WS_CHILD) && (oldStyle & (WS_CAPTION | WS_THICKFRAME | WS_POPUP)) == 0 &&
        oldExStyle == embeddedEx)
    {
        ResetChildInput();
        child_ = window;
        session_->shellHwnd_ = window;
        LogFocus(this, L"Browser input after child attach");
        CheckFirstAttachFocus();
        PostMessage(WM_APP + 37, kAutomaticBrowserInput);
        Resize();
        Trace(L"Vega created a borderless child window", static_cast<DWORD>(oldStyle));
        RefreshBrowserChrome();
        return true;
    }
    ThreadInput scoped(window);
    if (!ChangeStyle(window, embedded))
    {
        if (ie8) Trace(L"IE8 Vega SetWindowLongPtrW style failed", GetLastError());
        return false;
    }
    if (!ChangeStyle(window, embeddedEx, GWL_EXSTYLE))
    {
        if (ie8) Trace(L"IE8 Vega SetWindowLongPtrW extended style failed", GetLastError());
        ChangeStyle(window, oldStyle);
        return false;
    }
    SetLastError(ERROR_SUCCESS);
    if (!::SetParent(window, m_hWnd) && GetLastError() != ERROR_SUCCESS)
    {
        if (ie8) Trace(L"IE8 Vega SetParent failed", GetLastError());
        ChangeStyle(window, oldExStyle, GWL_EXSTYLE);
        ChangeStyle(window, oldStyle);
        return false;
    }
    if (!OwnsSession()) return false;
    ResetChildInput();
    child_ = window;
    session_->shellHwnd_ = window;
    LogFocus(this, L"Browser input after child attach");
    CheckFirstAttachFocus();
    PostMessage(WM_APP + 37, kAutomaticBrowserInput);
    Resize();
    if (owner_ && urlCommitted_ && !docObjectMode_) owner_->PublishUrl(ticket_, currentUrl_);
    return true;
}

void FrameControl::Stop()
{
    if (m_hWnd) KillTimer(kPoll);
    ClearFlash();
    ResetScrollbars();
    pipeConnected_ = false;
    ResetChildInput();
    child_ = NULL;
    if (OwnsSession())
    {
        session_->loading_ = false;
        session_->hoverUrl_.clear();
        ShowLoading(docInPlaceSite_, m_spClientSite, tabBrowser_, *session_, false);
    }
    if (OwnsSession()) ShowStatusText(docFrame_, owner_, ticket_, *session_);
    if (OwnsSession())
        session_->TerminateShell();
}

LRESULT FrameControl::OnDestroy(UINT, WPARAM, LPARAM, BOOL& handled)
{
    if (m_hWnd) KillTimer(kPoll);
    ClearFlash();
    ResetScrollbars();
    DetachSession();
    if (owner_) owner_->UnbindControl(this);
    owner_ = NULL;
    ownerRef_.Release();
#ifndef BUILD_LEGACY_IE6
    travelLog_.Release();
#endif
    tabBrowser_.Release();
    if (docObjectMode_) launchAttempted_ = false;
    browseContext_.Release();
    handled = FALSE;
    return 0;
}

void FrameControl::Resize()
{
    if (session_ && session_->fullscreen_) return;
    RECT client;
    if (!child_ || !GetClientRect(&client)) return;
    int top = 0;
    // A bar that closes from its own button keeps m_hWnd until that message
    // unwinds. Its token is already empty, so no row stays reserved for it.
    if (OwnsSession() && session_->mediaBar_.IsOpen())
    {
        session_->mediaBar_.Layout(client.right);
        top = session_->mediaBar_.height;
    }
    if (OwnsSession() && session_->findBar_.Layout(client.right, top)) top += 34;
    ::MoveWindow(child_, 0, top, client.right, (std::max)(0L, client.bottom - top), TRUE);
}

LRESULT FrameControl::OnSize(UINT, WPARAM, LPARAM, BOOL&) { Resize(); return 0; }

bool FrameControl::ActiveBrowserWindow(HWND window) const
{
    DWORD pid = 0;
    if (!window || !browserPid_) return false;
    GetWindowThreadProcessId(window, &pid);
    return pid == browserPid_ && (window == child_ || ::IsChild(child_, window));
}

void FrameControl::RefreshBrowserChrome()
{
    lastChromeRefresh_ = GetTickCount();
    // IE can write its own text while a link is hovered or a page is loading.
    if (OwnsSession() && viewShown_) ShowStatusText(docFrame_, owner_, ticket_, *session_, true);
    if (pageTitle_.empty()) return;
    if (m_spClientSite)
    {
        CComPtr<IOleContainer> container;
        m_spClientSite->GetContainer(&container);
        CComQIPtr<IHTMLDocument2> document(container);
        if (document)
            ApplyDocumentTitle(document, pageTitle_);
        else if (owner_)
            owner_->PublishTitle(ticket_, pageTitle_);
    }
}

bool FrameControl::OwnsSession() const
{
    return session_ && !session_->closing_ && session_->activeView_ == this;
}

bool FrameControl::CanReclaimSession() const
{
    return session_ && !session_->closing_ && !session_->activeView_ && m_hWnd && ::IsWindowVisible(m_hWnd) &&
        (docObjectMode_ ? docUiActive_ && viewShown_ : m_bUIActive != FALSE);
}

void FrameControl::RecordNavigationFocus()
{
    navigationFocus_ = RealFocus();
    const DWORD tick = LastInputTick();
    {
        CComCritSecLock<CComAutoCriticalSection> lock(docObjectCallsLock);
        addressInputs[GetCurrentThreadId()] = {this, tick};
    }
    LogDiagnostic(this, L"Browser input focus at document load", firstAttachFocusChecked_ ? 1 : 0,
        L"focus=" + DescribeWindow(navigationFocus_));
}

void FrameControl::CheckFirstAttachFocus()
{
    if (firstAttachFocusChecked_ || !OwnsSession()) return;
    firstAttachFocusChecked_ = true;
    const HWND current = RealFocus();
    const wchar_t* decision = L"leaving focus with its current window";
    if (CanRestoreNavigationFocus(navigationFocus_, current, m_hWnd) &&
        (current != navigationFocus_ || AddressUnchanged(this)))
    {
        if (PostMessage(WM_APP + 37, kNavigationBrowserInput))
        {
            pendingNavigationFocus_ = navigationFocus_;
            decision = current == navigationFocus_ ? L"queued handoff from the recorded Edit" :
                L"queued handoff after the recorded window closed";
        }
        else
            decision = L"could not queue focus handoff";
    }
    LogFocus(this, L"Browser input first attach decision", 0,
        Wide(decision) + L" recorded=" + DescribeWindow(navigationFocus_));
}

void FrameControl::ResetChildInput()
{
    NotifyRelayFocus(false, NULL);
    pendingNavigationFocus_ = NULL;
    firstAttachFocusChecked_ = false;
}

bool FrameControl::RelayInputActive() const
{
    if (!OwnsSession() || !ActiveBrowserWindow(child_)) return false;
    const DWORD thread = GetWindowThreadProcessId(BrowserInputTarget(child_), NULL);
    return thread && session_->failedInputThreads_.find(thread) != session_->failedInputThreads_.end();
}

void FrameControl::NotifyRelayFocus(bool focused, HWND other)
{
    if (!focused) ZeroMemory(relayKeys_, sizeof(relayKeys_));
#if MODERNIE_RELAY_FOCUS_MESSAGES
    if (focused && relayFocusChild_ == child_) return;

    const HWND window = focused ? child_ : relayFocusChild_;
    if (!focused) relayFocusChild_ = NULL;
    if (!window || window != child_ || !RelayInputActive()) return;

    const BOOL posted = ::PostMessageW(window, focused ? WM_SETFOCUS : WM_KILLFOCUS,
        reinterpret_cast<WPARAM>(other), 0);
    const DWORD error = posted ? ERROR_SUCCESS : GetLastError();
    if (focused && posted) relayFocusChild_ = window;
    LogFocus(this, focused ? L"Browser relay post WM_SETFOCUS" : L"Browser relay post WM_KILLFOCUS",
        error, posted ? L"posted=yes" : L"posted=no");
#else
    (void)other;
#endif
}

void FrameControl::FocusBrowser(WPARAM request)
{
    if (!OwnsSession() || !ActiveBrowserWindow(child_)) return;
    // Only the already validated one-shot Enter handoff may leave this Edit.
    const HWND recorded = request == kNavigationBrowserInput ? RealFocus() : NULL;
    const HWND input = BrowserInputTarget(child_);
    const auto eligible = [&]() {
        if (!OwnsSession() || !ActiveBrowserWindow(child_) || !::IsWindowVisible(input) ||
            !InWindowTree(child_, input) || session_->findBar_.BlocksRendererFocus()) return false;
        const HWND focus = RealFocus();
        if (IsFindControl(focus) || InWindowTree(input, focus)) return false;
        if (request == 0) return true;
        if (!CheckForeground(this, m_hWnd, request) ||
            InWindowTree(session_->mediaBar_.m_hWnd, focus)) return false;
        return MayTakeFocus(m_hWnd) ||
            (recorded && recorded == focus && AddressUnchanged(this) &&
             CanRestoreNavigationFocus(recorded, focus, m_hWnd));
    };
    if (!eligible()) return;

    ThreadInput scoped(input);
    const DWORD thread = scoped.TargetThread();
    if (!thread || !eligible() || BrowserInputTarget(child_) != input) return;
    DWORD error = scoped.Error();
    if (scoped.CanFocusChild())
    {
        LogFocus(this, L"Browser input before SetFocus", 0, L"target=" + DescribeWindow(input));
        SetLastError(ERROR_SUCCESS);
        const HWND previous = ::SetFocus(input);
        error = previous ? ERROR_SUCCESS : GetLastError();
        LogFocus(this, L"Browser input after SetFocus", error, L"returned=" + DescribeWindow(previous));
        if (!OwnsSession() || BrowserInputTarget(child_) != input) return;
        if (InWindowTree(input, RealFocus()))
        {
            session_->failedInputThreads_.erase(thread);
            return;
        }
    }

    if (error != ERROR_ACCESS_DENIED || !eligible()) return;
    session_->failedInputThreads_.insert(thread);
    const HWND previous = RealFocus() == m_hWnd ? NULL : ::SetFocus(m_hWnd);
    if (OwnsSession() && RealFocus() == m_hWnd && !session_->findBar_.BlocksRendererFocus())
        NotifyRelayFocus(true, previous);
}

LRESULT FrameControl::ActivateBrowserInput(UINT, WPARAM request, LPARAM, BOOL&)
{
    CComPtr<IModernIEFrame> keepAlive(this);
    wchar_t details[40];
    swprintf_s(details, _countof(details), L"wParam=%Iu", request);
    LogFocus(this, L"ActivateBrowserInput entered", 0, details);
    const auto skip = [&](const wchar_t* reason) -> LRESULT
    {
        LogFocus(this, L"ActivateBrowserInput skipped", 0, Wide(details) + L" " + reason);
        return 0;
    };

    if (m_hWnd && ::GetPropW(m_hWnd, L"Jade.PageMenu"))
        return skip(L"native page menu owns input");
    if (IsFindControl(RealFocus())) return skip(L"Find bar owns keyboard input");
    if (OwnsSession() && session_->findBar_.BlocksRendererFocus())
        return skip(L"Find bar is opening or editing");
    const bool fromHostFocus = request == kHostFocusBrowserInput;
    const bool fromNavigation = request == kNavigationBrowserInput;
    const bool automatic = request == kAutomaticBrowserInput || fromNavigation;
    const HWND recorded = fromNavigation ? pendingNavigationFocus_ : NULL;
    if (fromNavigation) pendingNavigationFocus_ = NULL;
    if (!OwnsSession())
        return skip(L"view does not own the session");
    if (request != 0 && InWindowTree(session_->mediaBar_.m_hWnd, ::GetFocus()))
        return skip(L"permission bar has focus");
    if (fromHostFocus && RealFocus() != m_hWnd)
        return skip(L"focus left the host window");
    if (fromNavigation && (!CanRestoreNavigationFocus(recorded, RealFocus(), m_hWnd) ||
        (recorded == RealFocus() && !AddressUnchanged(this))))
        return skip(L"foreground focus no longer allows the recorded handoff");
    if (!ActiveBrowserWindow(child_))
        return skip(L"browser child is unavailable");
    if (!::IsWindowVisible(m_hWnd) || !::IsWindowVisible(child_) || (docObjectMode_ && !viewShown_))
        return skip(L"view is hidden");
    if (request != 0 && !CheckForeground(this, m_hWnd, request))
        return skip(L"IE window is outside the foreground tree");
    if (automatic && !fromNavigation && session_->FocusRestorePending() && docObjectMode_ &&
        (!docUiActive_ || !viewShown_))
        return skip(L"waiting for the view to be UI active and shown");
    if (automatic && !fromNavigation && !MayTakeFocus(m_hWnd))
    {
        session_->restoreBrowserFocus_ = false;
        return skip(L"focus is outside the view");
    }

    if (docObjectMode_)
    {
        if (!docUiActive_)
        {
            const HRESULT hr = UIActivate(TRUE);
            if (FAILED(hr))
            {
                LogFocus(this, L"ActivateBrowserInput UIActivate failed", static_cast<DWORD>(hr), details);
                return 0;
            }
        }
        else
        {
            CComPtr<IOleInPlaceFrame> frame(docFrame_);
            CComPtr<IOleInPlaceUIWindow> uiWindow(docUiWindow_);
            CComPtr<IOleClientSite> site(m_spClientSite);
            IOleInPlaceActiveObject* active = static_cast<IOleInPlaceActiveObject*>(this);
            if (frame) frame->SetActiveObject(active, L"Jade");
            if (!OwnsSession() || !docUiActive_ || m_spClientSite.p != site.p)
                return skip(L"view or client site changed during frame activation");
            if (uiWindow) uiWindow->SetActiveObject(active, L"Jade");
            if (!OwnsSession() || !docUiActive_ || m_spClientSite.p != site.p)
                return skip(L"view or client site changed during UI window activation");
            if (!automatic)
            {
                CComQIPtr<IOleControlSite> controlSite(site);
                if (controlSite && OwnsSession() && docUiActive_ && m_spClientSite.p == site.p)
                    controlSite->OnFocus(TRUE);
            }
        }
        if (!docUiActive_)
            return skip(L"view is no longer UI active");
    }
    else if (!m_bUIActive)
        CComControlBase::InPlaceActivate(OLEIVERB_UIACTIVATE, NULL);

    if (!OwnsSession() || !ActiveBrowserWindow(child_))
        return skip(L"browser child or session changed during activation");
    if (!::IsWindowVisible(m_hWnd) || !::IsWindowVisible(child_) || (docObjectMode_ && !viewShown_))
        return skip(L"view hidden during activation");
    if (request != 0 && !CheckForeground(this, m_hWnd, request))
        return skip(L"foreground tree changed during activation");
    if (fromHostFocus && RealFocus() != m_hWnd && !InWindowTree(child_, RealFocus()))
        return skip(L"focus left the host window during activation");
    const bool mayRestore = fromNavigation && CanRestoreNavigationFocus(recorded, RealFocus(), m_hWnd);
    if (automatic && !mayRestore && !MayTakeFocus(m_hWnd))
    {
        if (session_ && session_->FocusRestorePending())
            session_->restoreBrowserFocus_ = false;
        return skip(L"focus moved outside the view during activation");
    }
    FocusBrowser(fromNavigation && !mayRestore ? kAutomaticBrowserInput : request);
    if (OwnsSession() && NeedsCommitFocus() && !session_->findBar_.BlocksRendererFocus() &&
        ((request != 0 && InWindowTree(child_, RealFocus())) ||
         (RelayInputActive() && RealFocus() == m_hWnd)))
        SendCommand("FOCUS_PAGE");
    if (OwnsSession())
    {
        const HWND focus = RealFocus();
        if (session_->FocusRestorePending() &&
            (InWindowTree(child_, focus) || (RelayInputActive() && focus == m_hWnd)))
            session_->restoreBrowserFocus_ = false;
        RefreshBrowserChrome();
    }
    return 0;
}

LRESULT FrameControl::OnFocus(UINT, WPARAM previous, LPARAM, BOOL&)
{
    LogFocus(this, L"Browser input OnFocus");
    if (OwnsSession() && RealFocus() == m_hWnd && !session_->findBar_.BlocksRendererFocus() &&
        !::GetPropW(m_hWnd, L"Jade.PageMenu"))
    {
        NotifyRelayFocus(true, reinterpret_cast<HWND>(previous));
        PostMessage(WM_APP + 37, kHostFocusBrowserInput);
    }
    return 0;
}

LRESULT FrameControl::OnKillFocus(UINT, WPARAM next, LPARAM, BOOL& handled)
{
    NotifyRelayFocus(false, reinterpret_cast<HWND>(next));
    handled = FALSE;
    return 0;
}

LRESULT FrameControl::OnMouseWheel(UINT, WPARAM wheel, LPARAM position, BOOL& handled)
{
    handled = FALSE;
    if (!RelayInputActive()) return 0;
    if ((LOWORD(wheel) & MK_CONTROL) && OwnsSession())
    {
        handled = TRUE;
        session_->wheelDelta_ += GET_WHEEL_DELTA_WPARAM(wheel);
        while (session_->wheelDelta_ >= WHEEL_DELTA || session_->wheelDelta_ <= -WHEEL_DELTA)
        {
            const bool up = session_->wheelDelta_ > 0;
            session_->wheelDelta_ += up ? -WHEEL_DELTA : WHEEL_DELTA;
            if (!RunBrowserCommand(up ? "ZOOM|+" : "ZOOM|-")) break;
        }
        return 0;
    }
    if (InSendMessage())
    {
        handled = TRUE;
        return 0;
    }
    const ScopedWheelRelay relay;
    if (!relay.Entered())
    {
        handled = TRUE;
        return 0;
    }

    const POINT point = {GET_X_LPARAM(position), GET_Y_LPARAM(position)};
    const HWND target = ::WindowFromPoint(point);
    if (InWindowTree(child_, target))
        handled = ::PostMessageW(target, WM_MOUSEWHEEL, wheel, position);
    return 0;
}

LRESULT FrameControl::OnParentNotify(UINT, WPARAM event, LPARAM position, BOOL& handled)
{
    handled = FALSE;
    if ((LOWORD(event) == WM_CREATE || LOWORD(event) == WM_DESTROY) &&
        IsConsoleWindow(reinterpret_cast<HWND>(position)))
        return 0;
    LogFocus(this, L"Browser input OnParentNotify", LOWORD(event));
    const UINT button = LOWORD(event);
    if (OwnsSession() && ActiveBrowserWindow(child_) &&
        (button == WM_LBUTTONDOWN || button == WM_RBUTTONDOWN ||
         button == WM_MBUTTONDOWN || button == WM_XBUTTONDOWN))
    {
        POINT point = {GET_X_LPARAM(position), GET_Y_LPARAM(position)};
        const HWND hit = ::ChildWindowFromPointEx(m_hWnd, point, CWP_SKIPINVISIBLE | CWP_SKIPDISABLED);
        if (!IsConsoleWindow(hit) && ActiveBrowserWindow(hit))
        {
            if (OwnsSession()) session_->findBar_.NotePageRequested();
            PostMessage(WM_APP + 37, 0);
        }
    }
    return 0;
}

LRESULT FrameControl::OnMouseActivate(UINT, WPARAM, LPARAM, BOOL& handled)
{
    LogFocus(this, L"Browser input OnMouseActivate");
    handled = FALSE;
    if (ActiveBrowserWindow(child_) && !(OwnsSession() && session_->findBar_.BlocksRendererFocus()))
        PostMessage(WM_APP + 37, 0);
    return 0;
}

HRESULT FrameControl::RelayAccelerator(const MSG& message)
{
    const bool down = message.message == WM_KEYDOWN || message.message == WM_SYSKEYDOWN;
    const bool up = message.message == WM_KEYUP || message.message == WM_SYSKEYUP;
    if ((!down && !up) || message.wParam >= _countof(relayKeys_))
        return S_FALSE;

    const UINT key = static_cast<UINT>(message.wParam);
    BYTE& state = relayKeys_[key];
    if (up)
    {
        const BYTE previous = state;
        state = kRelayKeyUp;
        if (previous == kRelayTextKey) return S_OK;
        if (previous != kRelayRawKey) return S_FALSE;
        return ::PostMessageW(child_, WM_KEYUP, key, message.lParam) ? S_OK : S_FALSE;
    }

    BYTE keys[256];
    if (!GetKeyboardState(keys)) return S_FALSE;
    const bool control = (keys[VK_CONTROL] & 0x80) != 0;
    const bool rightAlt = (keys[VK_RMENU] & 0x80) != 0;
    const bool alt = (keys[VK_MENU] & 0x80) != 0 ||
        (static_cast<ULONG_PTR>(message.lParam) & (1UL << 29)) != 0;
    const bool altGr = control && rightAlt;
    const bool nonText = IsRelayNonTextKey(key);

    // IE keeps its shortcuts, and its normal input path handles IME messages.
    if (((alt || control) && (!altGr || nonText)) || key == VK_PROCESSKEY || key == VK_PACKET)
        return S_FALSE;

    if (nonText)
    {
        if (!::PostMessageW(child_, WM_KEYDOWN, key, message.lParam)) return S_FALSE;
        state = kRelayRawKey;
        return S_OK;
    }

    wchar_t text[16];
    const UINT scan = (static_cast<ULONG_PTR>(message.lParam) >> 16) & 0xFF;
    const int count = ToUnicodeEx(key, scan, keys, text, _countof(text), 0, GetKeyboardLayout(0));
    if (!count) return S_FALSE;
    state = kRelayTextKey;
    // A negative result leaves the accent in the host keyboard buffer.
    if (count < 0) return S_OK;
    for (int i = 0; i < count && i < static_cast<int>(_countof(text)); ++i)
    {
        if (!::PostMessageW(child_, WM_CHAR, static_cast<WPARAM>(text[i]), message.lParam))
        {
            Trace(L"Browser relay post WM_CHAR failed", GetLastError());
            break;
        }
    }
    return S_OK;
}

namespace
{
    // Chrome Frame's active-document contract: only S_OK consumes a key.
    // Forward synchronously; queued pipe messages may outlive physical Ctrl.
    HRESULT ForwardIEKey(HWND view, IOleInPlaceFrame* frame, IOleClientSite* site, UINT key)
    {
        if (!view || ::GetPropW(view, L"Jade.IEKey")) return S_FALSE;
        CComPtr<IOleInPlaceFrame> target(frame);
        CComPtr<IOleClientSite> client(site);
        if (!::SetPropW(view, L"Jade.IEKey", reinterpret_cast<HANDLE>(static_cast<ULONG_PTR>(key))))
            return S_FALSE;
        MSG msg = {};
        msg.hwnd = view;
        msg.message = WM_KEYDOWN;
        msg.wParam = key;
        msg.time = GetTickCount();
        const auto scan = reinterpret_cast<decltype(&::MapVirtualKeyW)>(
            GetProcAddress(GetModuleHandleW(L"user32.dll"), "MapVirtualKeyW"));
        msg.lParam = 1 | (scan ? (scan(key, MAPVK_VK_TO_VSC) << 16) : 0);
        const bool ctrl = key != VK_F6;
        HRESULT hr = S_FALSE;
        BYTE keys[256];
        if (target && GetKeyboardState(keys) && !(keys[VK_MENU] & 128) &&
            !(keys[VK_SHIFT] & 128) && !(keys[VK_RMENU] & 128))
        {
            const auto setKeys = reinterpret_cast<decltype(&::SetKeyboardState)>(
                GetProcAddress(GetModuleHandleW(L"user32.dll"), "SetKeyboardState"));
            const bool adjust = ctrl && !(keys[VK_CONTROL] & 128);
            BYTE adjusted[256];
            CopyMemory(adjusted, keys, sizeof(keys));
            adjusted[VK_CONTROL] |= 128;
            adjusted[VK_LCONTROL] |= 128;
            if ((ctrl || !(keys[VK_CONTROL] & 128)) &&
                (!adjust || (setKeys && setKeys(adjusted))))
            {
                hr = target->TranslateAccelerator(&msg, 0);
                if (adjust) setKeys(keys);
            }
        }
        if (hr != S_OK && client && ::IsWindow(view))
        {
            CComQIPtr<IOleControlSite> control(client);
            const DWORD oleCtrl = 2; // IOleControlSite grfModifiers, bit 1
            if (control) hr = control->TranslateAccelerator(&msg, ctrl ? oleCtrl : 0);
        }
        ::RemovePropW(view, L"Jade.IEKey");
        Trace(L"Jade IE frame accelerator", hr, key == VK_F6 ? Wide(L"F6") : Wide(1, static_cast<wchar_t>(key)));
        return hr;
    }
}

STDMETHODIMP FrameControl::TranslateAccelerator(MSG* message)
{
    if (!message) return E_POINTER;
    if (session_ && session_->historyClosed_ && message->message == WM_KEYDOWN &&
        message->wParam == VK_F5 && RunBrowserCommand("RELOAD")) return S_OK;
    if (!OwnsSession()) return S_FALSE;
    if (m_hWnd && message->message == WM_KEYDOWN &&
        reinterpret_cast<ULONG_PTR>(::GetPropW(m_hWnd, L"Jade.IEKey")) == message->wParam)
        return S_FALSE;
    const HWND focus = RealFocus();
    if (IsFindControl(message->hwnd))
        return session_->findBar_.Translate(message) ? S_OK : S_FALSE;
    const bool browserFocused = InWindowTree(child_, focus);
    const HWND bar = session_->mediaBar_.m_hWnd;
    if (bar && InWindowTree(bar, message->hwnd))
    {
        // Leave Space and combo-box keys to their native controls. IE owns
        // Ctrl+Tab and Alt shortcuts, while Tab traverses the prompt.
        if (message->message == WM_KEYDOWN && GetKeyState(VK_CONTROL) >= 0 &&
            GetKeyState(VK_MENU) >= 0)
        {
            if (message->wParam == VK_TAB)
            {
                HWND next = ::GetNextDlgTabItem(bar, message->hwnd, GetKeyState(VK_SHIFT) < 0);
                if (next && next != message->hwnd) { ::SetFocus(next); return S_OK; }
            }
            if (message->wParam == VK_RETURN && message->hwnd == ::GetFocus() &&
                (message->hwnd == ::GetDlgItem(bar, 3) || message->hwnd == ::GetDlgItem(bar, 4)))
            {
                ::SendMessageW(message->hwnd, BM_CLICK, 0, 0);
                return S_OK;
            }
        }
        return S_FALSE;
    }
    if (!focus || (focus != m_hWnd && !browserFocused))
        return IOleInPlaceActiveObjectImpl<FrameControl>::TranslateAccelerator(message);
    if (message->message == WM_KEYDOWN)
    {
        const WPARAM key = message->wParam;
        if (key == VK_F11) return S_FALSE;
        if (key == VK_ESCAPE && session_->fullscreen_ && RunBrowserCommand("EXIT_FULLSCREEN"))
            return S_OK;
        if (GetKeyState(VK_CONTROL) < 0 && GetKeyState(VK_MENU) >= 0)
        {
            if (GetKeyState(VK_SHIFT) >= 0 && !IsFindControl(focus))
            {
                const bool repeat = (message->lParam & 0x40000000) != 0;
                if (key == 'H')
                {
                    if (repeat) return S_OK;
                    CComPtr<IModernIEFrame> keepAlive(this);
                    if (ForwardIEKey(m_hWnd, docFrame_, m_spClientSite, 'H') == S_OK)
                        return S_OK;
                    return OwnsSession() && m_hWnd && ShowJadeHistory(tabBrowser_, m_hWnd) == S_OK
                        ? S_OK : S_FALSE;
                }
                if (key == 'P' && (repeat || RunBrowserCommand("PRINT_PAGE"))) return S_OK;
                if (key == 'F' && (repeat || RunBrowserCommand("FIND_PAGE"))) return S_OK;
                const char* edit = key == 'X' ? "CUT" : key == 'C' ? "COPY" :
                    key == 'V' ? "PASTE" : key == 'A' ? "SELECT_ALL" : NULL;
                if (edit && (repeat || RunBrowserCommand(edit))) return S_OK;
            }
            const char* zoom = key == VK_OEM_PLUS || key == VK_ADD ? "ZOOM|+" :
                key == VK_OEM_MINUS || key == VK_SUBTRACT ? "ZOOM|-" :
                key == '0' || key == VK_NUMPAD0 ? "ZOOM|100" : NULL;
            if (zoom && RunBrowserCommand(zoom)) return S_OK;
        }
    }
    // IE owns its chrome shortcuts even when input queues are attached.
    if (message->message == WM_KEYDOWN || message->message == WM_SYSKEYDOWN)
    {
        const WPARAM key = message->wParam;
        const bool ctrl = GetKeyState(VK_CONTROL) < 0;
        const bool alt = GetKeyState(VK_MENU) < 0 ||
            (static_cast<ULONG_PTR>(message->lParam) & (1UL << 29)) != 0;
        const bool altGr = ctrl && GetKeyState(VK_RMENU) < 0;
        if (message->message == WM_KEYDOWN && !alt && !altGr && GetKeyState(VK_SHIFT) >= 0 &&
            ((!ctrl && key == VK_F6) || (ctrl && (key == 'L' || key == 'T' || key == 'W'))))
        {
            if (message->lParam & 0x40000000) return S_OK;
            CComPtr<IModernIEFrame> keepAlive(this);
            return ForwardIEKey(m_hWnd, docFrame_, m_spClientSite, static_cast<UINT>(key)) == S_OK
                ? S_OK : S_FALSE;
        }
        if (key == VK_F6 ||
            (ctrl && !alt && (key == VK_TAB || key == 'L' || key == 'T' ||
                              key == 'W' || key == 'N' || key == 'E' || key == 'K')) ||
            (alt && !altGr && key != VK_LEFT && key != VK_RIGHT))
            return S_FALSE;
    }
    if (focus == m_hWnd && RelayInputActive())
        return RelayAccelerator(*message);

    const WPARAM key = message->wParam;
    if ((message->message == WM_KEYDOWN || message->message == WM_SYSKEYDOWN) && pipeConnected_)
    {
        const bool alt = GetKeyState(VK_MENU) < 0;
        const bool control = GetKeyState(VK_CONTROL) < 0;
        if ((key == VK_F5 || (control && key == 'R')) && RunBrowserCommand("RELOAD")) return S_OK;
        if (key == VK_BROWSER_BACK || (alt && key == VK_LEFT))
            return RunBrowserCommand("GO_BACK") ? S_OK : S_FALSE;
        if (key == VK_BROWSER_FORWARD || (alt && key == VK_RIGHT))
            return RunBrowserCommand("GO_FORWARD") ? S_OK : S_FALSE;
        if ((key == VK_ESCAPE || key == VK_BROWSER_STOP) && RunBrowserCommand("STOP")) return S_OK;
    }
    if (!ActiveBrowserWindow(child_) || message->message < WM_KEYFIRST ||
        message->message > WM_KEYLAST)
        return IOleInPlaceActiveObjectImpl<FrameControl>::TranslateAccelerator(message);
    if (InWindowTree(child_, message->hwnd))
        return S_FALSE;

    const HWND target = browserFocused ? focus : child_;
    return ::PostMessageW(target, message->message, key, message->lParam) ? S_OK : S_FALSE;
}

LRESULT FrameControl::OnTimer(UINT, WPARAM id, LPARAM, BOOL&)
{
    if (id != kPoll && id != kAddressUpdate) return 0;
    CComPtr<IModernIEFrame> keepAlive(this);
    if (docObjectMode_ && IsDocObjectBindActive()) return 0;
    if (OwnsSession() && !session_->updates_.empty())
    {
        const Wide next = session_->updates_.front().url;
        SyncAddressBar(next);
        if (!OwnsSession()) return 0;
        // A pop-up may never report a visit, which is what removes the
        // internal address of other pages from IE's history.
        Wide popup;
        StripFrameScheme(bindUrl_, &popup);
        if (!popup.empty() && session_->updates_.empty()) RemoveJadeBindHistory(bindUrl_);
    }
    if (id == kAddressUpdate) return 0;
    if (OwnsSession() && session_->notification_)
    {
        TextNotification* const notification = session_->notification_;
        const LONG state = InterlockedCompareExchange(&notification->state, 0, 0);
        if (state != TextNotification::Shown)
        {
            session_->notification_ = NULL;
            // A click may let the page bring its window to the front.
            if (state == TextNotification::Clicked) ::AllowSetForegroundWindow(session_->browserPid_);
            SendCommand("NOTIFY_REPLY|" + notification->token +
                (state == TextNotification::Clicked ? "|CLICK" : "|END"));
            notification->Close();
            if (!OwnsSession()) return 0;
        }
    }
    if (OwnsSession() && session_->certificate_ &&
        InterlockedCompareExchange(&session_->certificate_->done, 0, 0))
    {
        CertificateProbe* const probe = session_->certificate_;
        session_->certificate_ = NULL;
        // Vista cannot reach sites that need TLS 1.2 with its own TLS.
        Trace(probe->error ? L"Jade Windows certificate unavailable, using Vega's" :
              L"Jade Windows certificate found", probe->error, probe->host);
        probe->Release();
        // After a failure, the lock already rests on Vega's certificate.
        if (docObjectMode_ && viewShown_ && docUiActive_ && session_->securityLock_ > 0 &&
            HasWindowsCertificate(session_->currentUrl_))
            ShowSecurityLock(docInPlaceSite_, m_spClientSite, tabBrowser_, session_, true);
        if (!OwnsSession()) return 0;
    }
    if (OwnsSession())
    {
        const LONG request = InterlockedCompareExchange(&reportRequest, 0, 0);
        if (request != session_->reportSeen_)
        {
            session_->reportSeen_ = request;
            JadeTabState state;
            state.thread = GetCurrentThreadId();
            state.seen = GetTickCount();
            state.engine = session_->browserPid_;
            state.addon = owner_ != NULL;
            state.document = docObjectMode_;
            state.shown = viewShown_;
            state.pipe = session_->pipeConnected_;
            state.joined = session_->lease_.Joined();
            state.locked = session_->profileLock_.valid();
            state.profile = session_->profile_;
            state.error = session_->lastError_;
            state.commits = session_->commits_;
            bool ask = false;
            {
                CComCritSecLock<CComAutoCriticalSection> lock(reportLock);
                bool known = false;
                for (JadeTabState& tab : report.tabs)
                    if (tab.thread == state.thread && tab.engine == state.engine) { tab = state; known = true; }
                if (!known) report.tabs.push_back(state);
                // Tabs that share a Vega ask it once.
                LONG& asked = reportAsked[state.engine];
                ask = state.pipe && asked != request;
                if (ask) asked = request;
            }
            const LONG wanted = InterlockedCompareExchange(&reportWanted, 0, 0);
            if (ask && (wanted & kAskDiagnostics)) SendCommand("DIAGNOSTICS");
            if (ask && (wanted & kAskProcesses)) SendCommand("PROCESSES");
            if (!OwnsSession()) return 0;
        }
    }
    if (OwnsSession() && session_->pipeConnected_ && GetTickCount() - session_->lastSettingsPoll_ >= 1500)
    {
        session_->lastSettingsPoll_ = GetTickCount();
        const ULONGLONG revision = JadeSettingsRevision();
        if (revision != session_->settingsRevision_)
        {
            session_->settingsRevision_ = revision;
            const Wide request = JadeSetting(L"UpdateLists", L"");
            if (request != session_->updateRequest_)
            {
                session_->updateRequest_ = request;
                SendCommand("CAT_UPDATE");
            }
            const Wide permissions = JadeSetting(L"PermissionsRevision", L"");
            if (permissions != session_->permissionsRevision_)
            {
                session_->permissionsRevision_ = permissions;
                SendCommand("PERMISSIONS_RELOAD");
            }
            SendCommand("CAT_RELOAD");
            SendCommand("JADE_THEME");
        }
        HIGHCONTRASTW high = {sizeof(high)};
        DWORD colors = GetSysColor(COLOR_WINDOW);
        if (SystemParametersInfoW(SPI_GETHIGHCONTRAST, sizeof(high), &high, 0) &&
            (high.dwFlags & HCF_HIGHCONTRASTON)) colors |= 0x80000000;
        if (colors != session_->systemColors_)
        {
            session_->systemColors_ = colors;
            SendCommand("JADE_THEME");
        }
    }
    if (OwnsSession() && session_->profileBusy_)
    {
        if (docObjectMode_ && (!viewShown_ || SiteNavigationId(session_->siteWindow_)))
            return 0;
        if (!session_->waitingForProfile_)
        {
            session_->profileWaitStart_ = GetTickCount();
            session_->waitingForProfile_ = true;
            Trace(L"Jade waiting for profile owner", kLaunchTimeout);
        }
        // Return to IE between ticks. No nested message loop or COM call.
        Wide error;
        launchAttempted_ = true;
        if (!Start(error))
        {
            Stop();
            Display(error);
        }
        return 0;
    }
    if (!launchAttempted_)
    {
        if (docObjectMode_ && IsDocObjectBindActive()) return 0;
        if (!Bind() && GetTickCount() - started_ >= kBindTimeout)
        {
            KillTimer(kPoll);
            Trace(L"ActiveX could not bind to IE navigation ticket", ERROR_TIMEOUT);
            Display(L"Jade could not claim this page's navigation ticket.");
        }
        return 0;
    }
    if (!OwnsSession())
    {
        if (!CanReclaimSession() || !AttachOrStartSession() || !OwnsSession()) return 0;
    }
    if (GetTickCount() - session_->historyCheck_ >= 500)
    {
        session_->historyCheck_ = GetTickCount();
        if (HistoryClearPending(session_->profile_))
        {
            // Flush and release all database users before applying the request.
            Stop();
            if (session_ && session_->closing_)
            {
                session_->historyClosed_ = true;
                if (m_hWnd) ::InvalidateRect(m_hWnd, NULL, TRUE);
                Display(kHistoryClosed);
            }
            return 0;
        }
    }
    const DWORD processWait = WaitForSingleObject(session_->process_.get(), 0);
    if (processWait != WAIT_TIMEOUT || (child_ && !ActiveBrowserWindow(child_)))
    {
        if (processWait == WAIT_OBJECT_0)
        {
            DWORD exitCode = 0;
            if (GetExitCodeProcess(session_->process_.get(), &exitCode)) Trace(L"Vega exited", exitCode);
        }
        else if (processWait == WAIT_FAILED)
        {
            Trace(L"Vega wait failed", GetLastError());
        }
        else
        {
            Trace(L"Vega embedded window closed");
        }
        const bool windowOnly = processWait == WAIT_TIMEOUT;
        Stop();
        Display(L"Vega exited or its embedded window closed.");
        Wide popup;
        StripFrameScheme(bindUrl_, &popup);
        const CComPtr<IWebBrowser2> browser(tabBrowser_);
        // A pop-up page can close before it is able to ask IE for it.
        if (windowOnly && !popup.empty() && browser)
            Trace(L"Jade closed the empty pop-up window", browser->Quit());
        return 0;
    }
    if (!child_)
    {
        const bool ie8 = session_->ie8_;
        WindowSearch search = {browserPid_, NULL, 0};
        ::EnumChildWindows(m_hWnd, FindContentShell, reinterpret_cast<LPARAM>(&search));
        if (!search.window && session_->m_hWnd)
            ::EnumChildWindows(session_->m_hWnd, FindContentShell, reinterpret_cast<LPARAM>(&search));
        if (!search.window && !session_->lease_.Active())
            EnumWindows(FindContentShell, reinterpret_cast<LPARAM>(&search));
        const bool embedded = search.window && Embed(search.window);
        if (ie8 && !OwnsSession()) return 0;
        if (!embedded && ((!ie8 && search.window) || GetTickCount() - started_ >= kLaunchTimeout))
        {
            Stop();
            Display(L"Could not embed a Vega window from this launch.");
            return 0;
        }
    }
    PollBridge();
    if (!OwnsSession()) return 0;
    if (viewShown_ && session_->loading_ && !session_->loadingShown_)
    {
        // A cold start, or a view that joined a page which is still loading.
        ShowLoading(docInPlaceSite_, m_spClientSite, tabBrowser_, *session_, true);
        if (!OwnsSession()) return 0;
        ShowStatusText(docFrame_, owner_, ticket_, *session_);
        if (!OwnsSession()) return 0;
    }
    if (viewShown_ && docUiActive_ && OwnsSession()) session_->ReplayIcon(m_hWnd, tabBrowser_, m_spClientSite);
    if (!OwnsSession()) return 0;
    if (child_ && GetTickCount() - lastChromeRefresh_ >= 1000)
        RefreshBrowserChrome();
    if (child_ && !pipeConnected_ && GetTickCount() - started_ >= kBridgeTimeout)
        Display(L"Vega is embedded. Its navigation pipe is unavailable.");
    return 0;
}

namespace
{
    const char* BrowserCommand(UINT command)
    {
        switch (command)
        {
        case APPCOMMAND_BROWSER_BACKWARD: return "GO_BACK";
        case APPCOMMAND_BROWSER_FORWARD: return "GO_FORWARD";
        case APPCOMMAND_BROWSER_REFRESH: return "RELOAD";
        case APPCOMMAND_BROWSER_STOP: return "STOP";
        default: return NULL;
        }
    }

    void NotifyTravelState(IWebBrowser2* browser, LONG command, bool enabled)
    {
        CComQIPtr<IConnectionPointContainer> source(browser);
        CComPtr<IConnectionPoint> point;
        CComPtr<IEnumConnections> sinks;
        if (!source || FAILED(source->FindConnectionPoint(DIID_DWebBrowserEvents2, &point)) ||
            !point || FAILED(point->EnumConnections(&sinks)) || !sinks) return;
        // Snapshot before invoking any sink. A callback can unadvise itself
        // or detach the currently active document.
        std::vector<CComPtr<IDispatch>> listeners;
        CONNECTDATA data = {};
        while (sinks->Next(1, &data, NULL) == S_OK)
        {
            CComPtr<IUnknown> connection;
            connection.Attach(data.pUnk);
            CComQIPtr<IDispatch> listener(connection);
            if (listener) listeners.push_back(listener.p);
        }
        for (const auto& listener : listeners)
        {
            CComVariant args[2] = { CComVariant(enabled), CComVariant(command) };
            DISPPARAMS parameters = {args, NULL, 2, 0};
            listener->Invoke(DISPID_COMMANDSTATECHANGE, IID_NULL, LOCALE_USER_DEFAULT,
                DISPATCH_METHOD, &parameters, NULL, NULL, NULL);
        }
    }

    bool IsBrowserCommandGroup(const GUID* group)
    {
        return !group || InlineIsEqualGUID(*group, GUID_NULL) ||
            InlineIsEqualGUID(*group, CGID_MSHTML);
    }

    const char* OleBrowserCommand(const GUID* group, DWORD command)
    {
        if (group && InlineIsEqualGUID(*group, CGID_MSHTML))
        {
            switch (command)
            {
            case IDM_PRINT:
            case IDM_PRINTPREVIEW: return "PRINT_PAGE";
            case IDM_SAVEAS: return "SAVE_PAGE";
            case IDM_FIND: return "FIND_PAGE";
            case IDM_GOBACKWARD: return "GO_BACK";
            case IDM_GOFORWARD: return "GO_FORWARD";
            case IDM_REFRESH:
            case IDM_REFRESH_THIS: return "RELOAD";
            case IDM_STOP:
            case IDM_STOPDOWNLOAD: return "STOP";
            default: return NULL;
            }
        }
        // DocObj.h has no OLECMDID_GOBACK/GOFORWARD. Some IE hosts
        // forward the MSHTML navigation command without a group.
        if (command == IDM_GOBACKWARD) return "GO_BACK";
        if (command == IDM_GOFORWARD) return "GO_FORWARD";
        if (command == OLECMDID_PRINT || command == OLECMDID_PRINTPREVIEW) return "PRINT_PAGE";
        if (command == OLECMDID_SAVEAS) return "SAVE_PAGE";
        if (command == OLECMDID_FIND) return "FIND_PAGE";
        if (command == OLECMDID_REFRESH) return "RELOAD";
        if (command == OLECMDID_STOP) return "STOP";
        return NULL;
    }
}

LRESULT FrameControl::OnAppCommand(UINT, WPARAM, LPARAM command, BOOL& handled)
{
    const char* message = BrowserCommand(GET_APPCOMMAND_LPARAM(command));
    handled = RunBrowserCommand(message);
    return handled;
}

STDMETHODIMP FrameControl::QueryStatus(const GUID* group, ULONG count, OLECMD commands[], OLECMDTEXT*)
{
    if (group && InlineIsEqualGUID(*group, CGID_Explorer) && count == 1 && commands &&
        commands[0].cmdID == kPageZone)
    {
        commands[0].cmdf = OLECMDF_SUPPORTED | OLECMDF_ENABLED;
        return S_OK;
    }
    if (!IsBrowserCommandGroup(group)) return OLECMDERR_E_UNKNOWNGROUP;
    if (count && !commands) return E_POINTER;
    for (ULONG i = 0; i < count; ++i)
    {
        if ((!group || InlineIsEqualGUID(*group, GUID_NULL)) &&
            (commands[i].cmdID == kOpticalZoom || commands[i].cmdID == kZoomRange))
        {
            commands[i].cmdf = OLECMDF_SUPPORTED | (OwnsSession() ? OLECMDF_ENABLED : 0);
            continue;
        }
        const char* command = OleBrowserCommand(group, commands[i].cmdID);
        const bool backEnabled = docObjectMode_ && OwnsSession() ? session_->CanTravel(true) : canGoBack_;
        const bool forwardEnabled = docObjectMode_ && OwnsSession() ? session_->CanTravel(false) : canGoForward_;
        const bool enabled = command && (pipeConnected_ ||
            (session_ && session_->historyClosed_ && !strcmp(command, "RELOAD"))) &&
            (strcmp(command, "GO_BACK") != 0 || backEnabled) &&
            (strcmp(command, "GO_FORWARD") != 0 || forwardEnabled);
        commands[i].cmdf = command ? OLECMDF_SUPPORTED | (enabled ? OLECMDF_ENABLED : 0) : 0;
    }
    return S_OK;
}

STDMETHODIMP FrameControl::Exec(const GUID* group, DWORD command, DWORD, VARIANT* input, VARIANT* output)
{
    if ((!group || InlineIsEqualGUID(*group, GUID_NULL)) &&
        (command == kOpticalZoom || command == kZoomRange))
    {
        if (!OwnsSession()) return OLECMDERR_E_DISABLED;
        if (command == kOpticalZoom && input && input->vt != VT_EMPTY)
        {
            if (input->vt != VT_I4 || input->lVal < 10 || input->lVal > 1000)
                return E_INVALIDARG;
            if (!session_->syncingZoom_ && session_->zoom_ != input->lVal)
            {
                if (!SendCommand("ZOOM|" + std::to_string(input->lVal))) return OLECMDERR_E_DISABLED;
                session_->zoom_ = input->lVal;
            }
        }
        if (output)
        {
            output->vt = VT_I4;
            output->lVal = command == kZoomRange ? MAKELONG(10, 1000) : session_->zoom_;
        }
        return S_OK;
    }
    if (group && InlineIsEqualGUID(*group, CGID_Explorer) && command == kPageZone)
    {
        const Wide url = OwnsSession() ? session_->currentUrl_ : currentUrl_;
        const DWORD zone = PageZone(url);
        if (OwnsSession()) ++session_->zoneQueries_;
        if (output)
        {
            output->vt = VT_UI4;
            output->ulVal = zone;
        }
        if (OwnsSession() && session_->zoneUrl_ != url)
        {
            session_->zoneUrl_ = url;
            Trace(L"Jade reported security zone to IE", zone);
        }
        return S_OK;
    }
    if (!IsBrowserCommandGroup(group)) return OLECMDERR_E_UNKNOWNGROUP;
    const char* message = OleBrowserCommand(group, command);
    if (!message) return OLECMDERR_E_NOTSUPPORTED;
    const bool travelBack = !strcmp(message, "GO_BACK");
    const bool travelForward = !strcmp(message, "GO_FORWARD");
    if (travelBack || travelForward)
    {
        const bool allowed = docObjectMode_ && OwnsSession() ?
            session_->CanTravel(travelBack) : (travelBack ? canGoBack_ : canGoForward_);
        if (!allowed) return OLECMDERR_E_DISABLED;
    }
    return RunBrowserCommand(message) ? S_OK : OLECMDERR_E_DISABLED;
}

bool FrameControl::RunBrowserCommand(const char* command)
{
    if (command && !strcmp(command, "RELOAD") && session_ && session_->historyClosed_ && m_hWnd)
    {
        DetachSession();
        launchAttempted_ = navDispatched_ = false;
        started_ = GetTickCount();
        return SetTimer(kPoll, 40) != 0;
    }
    if (!command || !pipeConnected_ || (session_ && session_->fallbackPending_)) return false;
    if (!strcmp(command, "FIND_PAGE") && OwnsSession() && !session_->fullscreen_)
    {
        auto& bar = session_->findBar_;
        bar.send = [this](const std::string& action) {
            if (!OwnsSession()) return;
            SendCommand(action);
            if (action == "FIND_STOP") Resize();
        };
        bar.Open(m_hWnd);
        if (!OwnsSession()) return false;
        Resize();
        if (!OwnsSession()) return false;
        session_->findBar_.RequestEditFocus();
        return true;
    }
    if (!strcmp(command, "GO_BACK") || !strcmp(command, "GO_FORWARD"))
    {
        const bool back = !strcmp(command, "GO_BACK");
        if (!OwnsSession()) return false;
#ifndef BUILD_LEGACY_IE6
        if (docObjectMode_)
        {
            if (!session_->CanTravel(back)) return false;
            const int index = session_->TravelIndex() + (back ? -1 : 1);
            const int id = session_->EntryId(index);
            const Wide url = session_->history_[index].url;
            if (!IsFrameUrl(url) || !id) return false;
            const Wide sessionId = session_->sessionId_;
            const bool sameUrl = session_->history_[session_->TravelIndex()].url == url;
            session_->phase_ = TabSession::TravelPhase::NativeTraversal;
            // Do not relabel an outstanding IPC sequence as the next destination.
            if (!session_->pendingTravelSequence_)
            {
                session_->pendingTravelUrl_ = url;
                session_->pendingTravelEntry_ = id;
                session_->pendingIndex_ = index;
            }
            bool ieAlreadyThere = false;
            AttachTravelLog();
            if (travelLog_ && OwnsSession() && session_->sessionId_ == sessionId)
            {
                CComPtr<ITravelLogEntry> currentEntry;
                LPOLESTR shown = NULL;
                if (travelLog_->GetRelativeEntry(0, &currentEntry) == S_OK && currentEntry &&
                    SUCCEEDED(currentEntry->GetURL(&shown)) && shown)
                {
                    ieAlreadyThere = !sameUrl && url == StripFramePrefix(shown);
                    CoTaskMemFree(shown);
                }
                if (!ieAlreadyThere && OwnsSession() && session_->sessionId_ == sessionId)
                {
                    CComPtr<ITravelLogEntry> target;
                    const unsigned before = session_->travelSequence_;
                    CComPtr<ITravelLogStg> log(travelLog_);
                    LPOLESTR destination = NULL;
                    if (log && log->GetRelativeEntry(back ? -1 : 1, &target) == S_OK && target &&
                        SUCCEEDED(target->GetURL(&destination)) && destination)
                    {
                        const bool matches = url == StripFramePrefix(destination);
                        CoTaskMemFree(destination);
                        if (matches && OwnsSession() && session_->sessionId_ == sessionId)
                        {
                            const HRESULT hr = log->TravelTo(target);
                            Trace(L"TravelLog TravelTo", hr);
                            if (OwnsSession() && session_->sessionId_ == sessionId &&
                                session_->travelSequence_ != before) return true;
                        }
                    }
                }
            }
            if (!OwnsSession() || session_->sessionId_ != sessionId) return false;
            if (!ieAlreadyThere) session_->phase_ = TabSession::TravelPhase::VegaTraversal;
            if (!SetTravelTarget(index, static_cast<DWORD>(id), url) || !OwnsSession())
            {
                if (OwnsSession() && !session_->pendingTravelSequence_)
                {
                    session_->pendingTravelUrl_.clear();
                    session_->pendingTravelEntry_ = 0;
                    session_->CancelTravel();
                }
                return false;
            }
            return true;
        }
#endif
        if (!(back ? canGoBack_ : canGoForward_)) return false;
        if (!OwnsSession() || !SendCommand(command)) return false;
        if (OwnsSession()) session_->travelDirection_ = back ? -1 : 1;
        return true;
    }
    if (!strcmp(command, "RELOAD") && OwnsSession())
    {
        session_->phase_ = TabSession::TravelPhase::Reload;
        session_->reloadQuiet_ = true;
    }
    return SendCommand(command);
}

#ifndef BUILD_LEGACY_IE6
namespace
{
    const DWORD kPersistedMagic = 0x4D494533; // MIE3: position is the Vega entry ID.
    const DWORD kPersistedMagicV4 = 0x4D494534;
    const DWORD kHistoryFormatVersion = 4;
    const DWORD kOldPersistedMagic = 0x4D494532;

    struct PersistedPageV4
    {
        DWORD magic;
        DWORD formatVersion;
        wchar_t sessionId[39];
        int historyIndex;
        int entryId;
        wchar_t url[4097];
        wchar_t title[256];
    };

    template<size_t Capacity> struct PersistedRecord
    {
        DWORD magic;
        wchar_t sessionId[39];
        int navEntryIndex;
        wchar_t url[Capacity];
        DWORD position;
    };
    using PersistedPage = PersistedRecord<4097>;
    using PreviousPage = PersistedRecord<2048>;

    HRESULT QueryTravelLog(IUnknown* site, ITravelLogStg** log)
    {
        CComQIPtr<IServiceProvider> services(site);
        return services ? services->QueryService(SID_STravelLogCursor, __uuidof(ITravelLogStg),
            reinterpret_cast<void**>(log)) : E_NOINTERFACE;
    }

    struct PersistLoad
    {
        bool page = false;
        HRESULT io = S_OK;
        Wide session;
        Wide url;
        int index = -1;
        DWORD entry = 0;
    };

    struct TravelHit
    {
        int index = -1;
        DWORD id = 0;
        Wide url;
        bool found() const { return id && index >= 0 && IsFrameUrl(url); }
    };

    PersistLoad ReadPersistedPage(IStream* stream)
    {
        PersistLoad loaded;
        LARGE_INTEGER origin = {};
        ULARGE_INTEGER offset = {};
        const bool positioned = SUCCEEDED(stream->Seek(origin, STREAM_SEEK_CUR, &offset));
        PersistedPage state = {};
        ULONG bytes = 0;
        // IE may have a container header before the DocObject payload.
        loaded.io = stream->Read(&state.magic, sizeof(state.magic), &bytes);
        if (SUCCEEDED(loaded.io) && !bytes && positioned && offset.QuadPart &&
            SUCCEEDED(stream->Seek(origin, STREAM_SEEK_SET, NULL)))
            loaded.io = stream->Read(&state.magic, sizeof(state.magic), &bytes);
        if (FAILED(loaded.io)) return loaded;
        loaded.io = S_OK;
        if (bytes != sizeof(state.magic) ||
            (state.magic != kPersistedMagic && state.magic != kPersistedMagicV4 &&
             state.magic != kOldPersistedMagic))
            return loaded;
        if (state.magic == kPersistedMagicV4)
        {
            PersistedPageV4 page = {};
            page.magic = state.magic;
            const ULONG tail = sizeof(page) - sizeof(page.magic);
            loaded.io = stream->Read(reinterpret_cast<BYTE*>(&page) + sizeof(page.magic), tail, &bytes);
            if (FAILED(loaded.io)) return loaded;
            loaded.io = S_OK;
            if (bytes != tail || page.formatVersion != kHistoryFormatVersion ||
                page.entryId < 0 || page.historyIndex < 0 || page.historyIndex == INT_MAX ||
                page.sessionId[_countof(page.sessionId) - 1] || page.url[_countof(page.url) - 1] ||
                page.title[_countof(page.title) - 1] || !IsWebUrl(page.url))
                return loaded;
            loaded.page = true;
            loaded.session = page.sessionId;
            loaded.url = page.url;
            loaded.index = page.historyIndex;
            loaded.entry = static_cast<DWORD>(page.entryId);
            return loaded;
        }
        const ULONG size = state.magic == kPersistedMagic ? sizeof(state) : sizeof(PreviousPage);
        const ULONG tail = size - sizeof(state.magic);
        loaded.io = stream->Read(reinterpret_cast<BYTE*>(&state) + sizeof(state.magic), tail, &bytes);
        if (FAILED(loaded.io)) return loaded;
        loaded.io = S_OK;
        if (bytes != tail) return loaded;
        if (state.magic == kOldPersistedMagic)
        {
            if (state.url[2047]) return loaded;
            state.position = 0;
        }
        if (state.position > INT_MAX || state.navEntryIndex == INT_MAX ||
            state.sessionId[_countof(state.sessionId) - 1] ||
            state.url[_countof(state.url) - 1] || !IsFrameUrl(state.url) || state.navEntryIndex < 0)
            return loaded;
        loaded.page = true;
        loaded.session = state.sessionId;
        loaded.url = state.url;
        loaded.index = state.navEntryIndex;
        loaded.entry = state.magic == kPersistedMagic ? state.position : 0;
        return loaded;
    }

    Wide CurrentTravelUrl(ITravelLogStg* log)
    {
        if (!log) return Wide();
        CComPtr<ITravelLogEntry> entry;
        LPOLESTR shown = NULL;
        if (log->GetRelativeEntry(0, &entry) != S_OK || !entry ||
            FAILED(entry->GetURL(&shown)) || !shown)
            return Wide();
        Wide url = StripFramePrefix(shown);
        CoTaskMemFree(shown);
        return IsFrameUrl(url) ? url : Wide();
    }

    int MatchHistoryUrl(TabSession* session, const Wide& url)
    {
        if (!session || !IsFrameUrl(url)) return -1;
        const int cursor = session->TravelIndex();
        int best = -1;
        int bestDistance = INT_MAX;
        for (int i = 0; session->HasPage(i); ++i)
        {
            if (i == cursor || !session->EntryId(i) || session->history_[i].url != url)
                continue;
            const int delta = i - cursor;
            const int distance = delta < 0 ? -delta : delta;
            if (distance < bestDistance || (distance == bestDistance && delta < 0))
            {
                bestDistance = distance;
                best = i;
            }
        }
        return best;
    }

    bool HistoryContains(TabSession* session, const Wide& url)
    {
        if (!session || !IsFrameUrl(url)) return false;
        for (int i = 0; session->HasPage(i); ++i)
            if (session->history_[i].url == url) return true;
        return false;
    }

    TravelHit HitFromSlot(TabSession* session, int slot)
    {
        TravelHit hit;
        if (!session || !session->HasPage(slot) || !session->EntryId(slot) ||
            !IsFrameUrl(session->history_[slot].url))
            return hit;
        hit.index = slot;
        hit.id = static_cast<DWORD>(session->EntryId(slot));
        hit.url = session->history_[slot].url;
        return hit;
    }

    // GO_BACK/GO_FORWARD arms the destination before TravelTo re-enters LoadHistory.
    TravelHit ArmedTravel(TabSession* session)
    {
        TravelHit hit;
        if (!session || session->pendingTravelSequence_ || session->pendingTravelEntry_ <= 0 ||
            !IsFrameUrl(session->pendingTravelUrl_))
            return hit;
        int index = session->pendingIndex_;
        if (!session->HasPage(index) || session->EntryId(index) != session->pendingTravelEntry_)
            index = session->KnownPosition(session->pendingTravelEntry_);
        if (index < 0) return hit;
        hit.index = index;
        hit.id = static_cast<DWORD>(session->pendingTravelEntry_);
        hit.url = session->pendingTravelUrl_;
        return hit;
    }

    TravelHit HitForEntry(TabSession* session, DWORD entry, bool* current)
    {
        TravelHit hit;
        if (current) *current = false;
        if (!session || !entry || entry > INT_MAX) return hit;
        const int known = session->KnownPosition(static_cast<int>(entry));
        if (known < 0) return hit;
        if (known == session->TravelIndex())
        {
            if (current) *current = true;
            return hit;
        }
        return HitFromSlot(session, known);
    }

    TravelHit HitForCookie(TabSession* session, DWORD cookie, bool* current)
    {
        // A Vega entry id is opaque, never a vector subscript.
        return HitForEntry(session, cookie, current);
    }

    template <typename Commit>
    HRESULT FinishTravel(TabSession* session, const TravelHit& hit, Commit commit)
    {
        if (!session || !hit.found()) return E_FAIL;
        if (session->phase_ != TabSession::TravelPhase::NativeTraversal &&
            session->phase_ != TabSession::TravelPhase::VegaTraversal &&
            session->phase_ != TabSession::TravelPhase::RestoreAfterReattach)
            session->phase_ = TabSession::TravelPhase::NativeTraversal;
        return commit(hit.index, hit.id, hit.url) ? S_OK : E_FAIL;
    }
}

CComPtr<IHTMLDocument2> FrameControl::HistoryDocument() const
{
    CComPtr<IOleContainer> container;
    if (m_spClientSite) m_spClientSite->GetContainer(&container);
    return CComQIPtr<IHTMLDocument2>(container);
}

void FrameControl::AttachTravelLog()
{
    if (travelLog_) return;
    HRESULT hr = QueryTravelLog(m_spClientSite, &travelLog_);
    if (!travelLog_) hr = QueryTravelLog(HistoryDocument(), &travelLog_);
    if (!travelLog_) hr = QueryTravelLog(tabBrowser_, &travelLog_);
    Trace(L"ActiveX queried the tab TravelLog cursor", hr);
}

STDMETHODIMP FrameControl::FindWindowByIndex(DWORD id, IUnknown** window)
{
    if (!window) return E_POINTER;
    *window = NULL;
    if (docObjectMode_)
        return id == 0 ? QueryInterface(IID_IUnknown, reinterpret_cast<void**>(window)) :
            HRESULT_FROM_WIN32(ERROR_NOT_FOUND);
    CComQIPtr<ITravelLogClient> host(HistoryDocument());
    return host ? host->FindWindowByIndex(id, window) : E_NOINTERFACE;
}

STDMETHODIMP FrameControl::GetWindowData(IStream* stream, LPWINDOWDATA data)
{
    Trace(L"TravelLog GetWindowData", 0);
    if (!data) return E_POINTER;
    *data = WINDOWDATA();
    if (docObjectMode_ && OwnsSession())
    {
        if (!stream) return E_POINTER;
        const Wide sessionId = session_->sessionId_;
        const bool frozen = session_->departing_.active && session_->departing_.sessionId == sessionId;
        const Wide url = frozen ? session_->departing_.url :
            (session_->notifying_ && !session_->savingUrl_.empty() ? session_->savingUrl_ : currentUrl_);
        const Wide label = frozen ? session_->departing_.title :
            (session_->HasPage(session_->current_history_index_) ?
                session_->history_[session_->current_history_index_].title : Wide());
        if (!IsWebUrl(url)) return INET_E_SECURITY_PROBLEM;
        const Wide caption = label.empty() ? url : label;
        CComHeapPtr<wchar_t> address, title;
        if (!address.Allocate(url.size()+1) || !title.Allocate(caption.size()+1))
            return E_OUTOFMEMORY;
        wcscpy_s(address, url.size()+1, url.c_str());
        wcscpy_s(title, caption.size()+1, caption.c_str());
        const HRESULT hr = SaveHistory(stream);
        if (hr != S_OK) return hr;
        if (!OwnsSession() || session_->sessionId_ != sessionId) return E_UNEXPECTED;
        data->dwWindowID = 0;
        data->uiCP = CP_UTF8;
        data->lpszUrl = address.Detach();
        data->lpszTitle = title.Detach();
        return S_OK;
    }
    CComQIPtr<ITravelLogClient> host(HistoryDocument());
    return host ? host->GetWindowData(stream, data) : E_NOINTERFACE;
}

STDMETHODIMP FrameControl::LoadHistoryPosition(LPWSTR anchor, DWORD position)
{
    Trace(L"TravelLog LoadHistoryPosition", position);
    if (!(docObjectMode_ && OwnsSession()))
    {
        CComQIPtr<ITravelLogClient> host(HistoryDocument());
        return host ? host->LoadHistoryPosition(anchor, position) : E_NOINTERFACE;
    }
    if (!session_->pipeConnected_)
    {
        if (position <= INT_MAX) positionCookie_ = position;
        return S_OK;
    }
    const auto commit = [&](const TravelHit& hit) -> HRESULT {
        return FinishTravel(session_, hit, [&](int index, DWORD id, const Wide& url) {
            if (!SetTravelTarget(index, id, url)) return false;
            target_ = url;
            currentUrl_ = url;
            return true;
        });
    };
    const TravelHit armed = ArmedTravel(session_);
    if (armed.found()) return commit(armed);
    if (AtSearchStart(session_))
    {
        const Wide bing = session_->history_[1].url;
        AttachTravelLog();
        if (OwnsSession() && AtSearchStart(session_) && session_->history_[1].url == bing &&
            ((anchor && StripFramePrefix(anchor) == bing) || CurrentTravelUrl(travelLog_) == bing) &&
            OwnsSession() && AtSearchStart(session_) && session_->history_[1].url == bing)
            return commit(HitFromSlot(session_, 1));
    }
    bool current = false;
    const TravelHit cookie = HitForCookie(session_, position, &current);
    if (cookie.found()) return commit(cookie);
    if (current) return S_OK;
    Wide url;
    if (anchor && *anchor) url = StripFramePrefix(anchor);
    if (!IsFrameUrl(url))
    {
        AttachTravelLog();
        url = CurrentTravelUrl(travelLog_);
    }
    const int slot = MatchHistoryUrl(session_, url);
    if (slot >= 0) return commit(HitFromSlot(session_, slot));
    if (IsFrameUrl(url) && session_->HasPage(session_->TravelIndex()) &&
        session_->history_[session_->TravelIndex()].url == url)
        return S_OK;
    return position ? E_INVALIDARG : E_FAIL;
}

STDMETHODIMP FrameControl::SaveHistory(IStream* stream)
{
    if (!stream) return E_POINTER;
    if (!OwnsSession()) return S_FALSE;
    const Wide sessionId = session_->sessionId_;
    const bool frozen = session_->departing_.active && session_->departing_.sessionId == sessionId;
    const Wide saved = frozen ? session_->departing_.url :
        (session_->notifying_ && !session_->savingUrl_.empty() ? session_->savingUrl_ : currentUrl_);
    const Wide title = frozen ? session_->departing_.title :
        (session_->HasPage(session_->current_history_index_) ?
            session_->history_[session_->current_history_index_].title : pageTitle_);
    const int index = frozen ? session_->departing_.historyIndex : session_->current_history_index_;
    const int entryId = frozen ? session_->departing_.entryId : session_->EntryId(index);
    if (session_->fallbackPending_ || !IsWebUrl(saved) || sessionId.size() >= 39 ||
        saved.size() > 4096 || index < 0)
        return S_FALSE;

    PersistedPageV4 state = {};
    state.magic = kPersistedMagicV4;
    state.formatVersion = kHistoryFormatVersion;
    wcscpy_s(state.sessionId, sessionId.c_str());
    state.historyIndex = index;
    state.entryId = entryId > 0 ? entryId : 0;
    wcscpy_s(state.url, saved.c_str());
    wcsncpy_s(state.title, title.c_str(), _TRUNCATE);
    ULONG bytes = 0;
    const HRESULT hr = stream->Write(&state, sizeof(state), &bytes);
    if (!OwnsSession() || session_->sessionId_ != sessionId) return E_UNEXPECTED;
    const HRESULT result = FAILED(hr) ? hr : (bytes == sizeof(state) ? S_OK : STG_E_WRITEFAULT);
    LogHistory(this, L"DocObject SaveHistory", state.sessionId, state.historyIndex, state.url, bindUrl_,
        static_cast<DWORD>(result));
    return result;
}

STDMETHODIMP FrameControl::LoadHistory(IStream* stream, IBindCtx*)
{
    RecordNavigationFocus();
    if (!stream) return E_POINTER;
    const PersistLoad loaded = ReadPersistedPage(stream);
    Trace(L"TravelLog LoadHistory", loaded.page ? loaded.entry : loaded.io);
    // OLECMDID_UPDATETRAVELENTRY snapshots the outgoing document during
    // LoadHistory. Calling it after a new commit overwrites the Back entry.
    if (OwnsSession() && session_->pipeConnected_ && !session_->departing_.active &&
        !session_->notifying_ && !session_->pendingTravelSequence_ &&
        (!loaded.page || loaded.session != session_->sessionId_ ||
         loaded.index != session_->current_history_index_))
    {
        TabSession* const tab = session_;
        tab->AddRef();
        struct ReleaseTravelTab { TabSession* tab; ~ReleaseTravelTab() { tab->Release(); } } hold = {tab};
        const Wide sessionId = tab->sessionId_;
        const int index = tab->current_history_index_;
        CComQIPtr<IOleCommandTarget> commands(docInPlaceSite_);
        if (!commands) commands = m_spClientSite.p;
        if (!OwnsSession() || session_ != tab || tab->sessionId_ != sessionId) return E_UNEXPECTED;
        FreezePage(tab, index, currentUrl_, pageTitle_);
        if (tab->departing_.active) ExecTravelCommand(commands, kUpdateTravelEntry);
        tab->departing_.active = false;
        if (!OwnsSession() || session_ != tab || tab->sessionId_ != sessionId ||
            tab->current_history_index_ != index) return E_UNEXPECTED;
    }
    if (loaded.page)
    {
        if (OwnsSession()) session_->updates_.clear();
        restoredSessionId_ = loaded.session;
        restoredNavIndex_ = loaded.index;
        restoredUrl_ = loaded.url;
        target_ = loaded.url;
        currentUrl_ = loaded.url;
        positionCookie_ = !OwnsSession() || loaded.session == session_->sessionId_ ? loaded.entry : 0;
        historyRestored_ = true;
        docObjectMode_ = true;
        LogHistory(this, L"DocObject LoadHistory", restoredSessionId_, restoredNavIndex_, restoredUrl_, bindUrl_);
    }
    if (!OwnsSession() || !session_->pipeConnected_)
        return loaded.page ? S_OK : (FAILED(loaded.io) ? loaded.io : S_FALSE);

    const auto commit = [&](const TravelHit& hit) -> HRESULT {
        LogHistory(this, L"DocObject LoadHistory travel", session_->sessionId_, hit.index, hit.url, bindUrl_);
        return FinishTravel(session_, hit, [&](int index, DWORD id, const Wide& url) {
            if (!SetTravelTarget(index, id, url)) return false;
            target_ = url;
            currentUrl_ = url;
            restoredUrl_ = url;
            restoredNavIndex_ = index;
            return true;
        });
    };
    const TravelHit armed = ArmedTravel(session_);
    if (armed.found()) return commit(armed);

    if (AtSearchStart(session_))
    {
        const Wide bing = session_->history_[1].url;
        AttachTravelLog();
        if (OwnsSession() && AtSearchStart(session_) && session_->history_[1].url == bing &&
            CurrentTravelUrl(travelLog_) == bing &&
            OwnsSession() && AtSearchStart(session_) && session_->history_[1].url == bing)
            return commit(HitFromSlot(session_, 1));
    }
    if (loaded.page && loaded.session == session_->sessionId_ && loaded.entry && IsFrameUrl(loaded.url))
    {
        const int known = session_->KnownPosition(static_cast<int>(loaded.entry));
        if (known >= 0 && known == session_->TravelIndex()) return S_OK;
        else if (known >= 0) return commit(HitFromSlot(session_, known));
    }

    const int cursor = session_->TravelIndex();
    const Wide current = session_->HasPage(cursor) ? session_->history_[cursor].url : Wide();
    Wide desired;
    if (loaded.page && IsFrameUrl(loaded.url) && loaded.url != current)
        desired = loaded.url;
    else
    {
        AttachTravelLog();
        desired = CurrentTravelUrl(travelLog_);
    }
    const int slot = MatchHistoryUrl(session_, desired);
    if (slot >= 0) return commit(HitFromSlot(session_, slot));

    const TravelHit cookie = HitForCookie(session_, positionCookie_, NULL);
    if (cookie.found()) return commit(cookie);

    // The id is not in the local list yet (session restore). Vega still selects by id.
    if (loaded.page && loaded.session == session_->sessionId_ && loaded.entry && IsFrameUrl(loaded.url))
    {
        TravelHit hit;
        hit.index = loaded.index >= 0 ? loaded.index : 0;
        hit.id = loaded.entry;
        hit.url = loaded.url;
        return commit(hit);
    }
    if (IsFrameUrl(desired) && !HistoryContains(session_, desired))
    {
        LogHistory(this, L"DocObject LoadHistory NAV", session_->sessionId_, loaded.index, desired, bindUrl_);
        session_->expectedNavUrl_ = desired;
        session_->currentUrl_ = desired;
        target_ = desired;
        SendCommand("NAV|" + EncodeUtf8(desired));
        return S_OK;
    }
    if (FAILED(loaded.io)) return loaded.io;
    return E_FAIL;
}

bool FrameControl::SetTravelTarget(int index, DWORD id, const Wide& url)
{
    if (!OwnsSession() || !IsFrameUrl(url) || index < 0 || id > INT_MAX) return false;
    const Wide target = url;
    const Wide sessionId = session_->sessionId_;
    if (!id) id = static_cast<DWORD>(session_->EntryId(index));
    if (!id)
    {
        const int cursor = session_->TravelIndex();
        int best = -1;
        int bestDistance = INT_MAX;
        for (int i = 0; session_->HasPage(i); ++i)
        {
            if (session_->history_[i].url != target || !session_->EntryId(i)) continue;
            const int delta = i - cursor;
            const int distance = delta < 0 ? -delta : delta;
            if (distance < bestDistance)
            {
                bestDistance = distance;
                best = i;
            }
        }
        if (best >= 0)
        {
            index = best;
            id = static_cast<DWORD>(session_->EntryId(best));
        }
    }
    if (!id) return false;
    if (session_->pendingTravelSequence_ && session_->pendingTravelEntry_ == static_cast<int>(id) &&
        session_->pendingTravelUrl_ == target)
        return true;
    const unsigned sequence = ++session_->travelSequence_;
    const std::string command = "TRAVEL_ID|" + std::to_string(sequence) + "|" +
        std::to_string(id) + "|" + EncodeUtf8(target);
    if (!SendCommand(command) || !OwnsSession() || session_->sessionId_ != sessionId) return false;
    Trace(L"TravelLog TRAVEL_ID", sequence, L"entry_id=" + std::to_wstring(id));
    session_->updates_.clear();
    session_->externalNavigation_ = false;
    session_->pending_travel_log_entry_id_ = static_cast<int>(id);
    session_->pendingIndex_ = index;
    session_->pendingTravelSequence_ = sequence;
    session_->pendingTravelEntry_ = static_cast<int>(id);
    session_->pendingTravelUrl_ = target;
    session_->expectedNavUrl_ = target;
    positionCookie_ = id;
    return true;
}

STDMETHODIMP FrameControl::SetPositionCookie(DWORD position)
{
    Trace(L"TravelLog SetPositionCookie", position);
    if (position > INT_MAX) return E_INVALIDARG;
    if (!(docObjectMode_ && OwnsSession() && session_->pipeConnected_))
    {
        positionCookie_ = position;
        return S_OK;
    }
    const auto commit = [&](const TravelHit& hit) -> HRESULT {
        return FinishTravel(session_, hit, [&](int index, DWORD id, const Wide& url) {
            if (!SetTravelTarget(index, id, url)) return false;
            target_ = url;
            currentUrl_ = url;
            return true;
        });
    };
    const TravelHit armed = ArmedTravel(session_);
    if (armed.found()) return commit(armed);
    bool current = false;
    TravelHit hit = HitForCookie(session_, position, &current);
    if (!hit.found() && !position)
    {
        AttachTravelLog();
        const int slot = MatchHistoryUrl(session_, CurrentTravelUrl(travelLog_));
        if (slot >= 0) hit = HitFromSlot(session_, slot);
    }
    if (!hit.found())
    {
        if (current) return S_OK;
        positionCookie_ = position;
        return position ? E_INVALIDARG : E_FAIL;
    }
    if (hit.index == session_->current_history_index_ && session_->pendingIndex_ < 0)
        return S_OK;
    return commit(hit);
}

STDMETHODIMP FrameControl::GetPositionCookie(DWORD* position)
{
    if (!position) return E_POINTER;
    *position = docObjectMode_ && OwnsSession() ?
        static_cast<DWORD>(session_->departing_.active ? session_->departing_.entryId :
            session_->EntryId(session_->current_history_index_)) : positionCookie_;
    return S_OK;
}
#endif

bool FrameControl::NavigateEmbedded(const Wide& url)
{
    if (!OwnsSession()) return false;
    const std::string encoded = EncodeUtf8(url);
    if (encoded.empty() || (session_ && session_->fallbackPending_)) return false;
    // The host has already opened a new IE slot. Do not lose Forward
    // until the replacement document actually commits in Vega.
    if (!SendCommand("NAV|" + encoded) || !OwnsSession()) return false;
    session_->CancelTravel();
    session_->externalNavigation_ = true;
    session_->expectedNavUrl_ = url;
    return true;
}

void FrameControl::Display(const Wide& text)
{
    Trace(L"ActiveX status", 0, text);
    if (owner_) owner_->PublishStatus(ticket_, JadeUiText(text));
}

bool FrameControl::SendCommand(const std::string& command)
{
    if (!OwnsSession() || !session_->pipeConnected_ || command.empty() || command.size() >= kBridgeLimit ||
        session_->outgoing_.size() + command.size() + 1 > 2 * kBridgeLimit)
        return false;
    session_->outgoing_ += command;
    session_->outgoing_ += '\n';
    FlushCommands();
    pipeConnected_ = session_->pipeConnected_;
    return pipeConnected_;
}

void FrameControl::FlushCommands()
{
    if (!session_ || !session_->pipeConnected_ || session_->outgoing_.empty()) return;
    DWORD sent = 0;
    if (WriteFile(session_->pipe_.get(), session_->outgoing_.data(),
            static_cast<DWORD>(session_->outgoing_.size()), &sent, NULL))
        session_->outgoing_.erase(0, sent);
    else
        ClosePipeClient();
}

void FrameControl::ClosePipeClient()
{
    ClearFlash();
    ResetScrollbars();
    if (session_)
    {
        DisconnectNamedPipe(session_->pipe_.get());
        session_->pipeConnected_ = false;
        session_->incoming_.clear();
        session_->outgoing_.clear();
    }
    pipeConnected_ = false;
}

void FrameControl::PollBridge()
{
    if (!OwnsSession()) return;
    TabSession* const polled = session_;
    if (!session_->pipeConnected_)
    {
        const BOOL connected = ConnectNamedPipe(session_->pipe_.get(), NULL);
        const DWORD error = connected ? ERROR_SUCCESS : GetLastError();
        if (!connected && error != ERROR_PIPE_CONNECTED)
        {
            if (error == ERROR_NO_DATA) ClosePipeClient();
            return;
        }
        PipeClientProcessId getPid = GetPipeClientProcessIdFunction();
        ULONG pid = 0;
        if ((!getPid && JadeOS().container) ||
            (getPid && (!getPid(session_->pipe_.get(), &pid) || pid != session_->browserPid_)))
        {
            ClosePipeClient();
            return;
        }
        session_->pipeConnected_ = true;
        pipeConnected_ = true;
        Trace(L"Vega connected to pipe");
        if (JadeInPrivate()) SendCommand("PRIVATE_TAB");
        SendCommand("REPORT_WINDOW");
        if (session_->lease_.Joined())
        {
            Wide popup;
            StripFrameScheme(bindUrl_, &popup);
            SendCommand(popup.empty() ? "JOIN_NAV|" + EncodeUtf8(target_) : "JOIN_POPUP");
            // Vega reports the page's own address and title once it has them.
            if (!popup.empty())
            {
                session_->updates_.push_back({target_, false});
                CComQIPtr<IOleCommandTarget> commands(docInPlaceSite_);
                CComVariant title(target_.c_str());
                if (commands) commands->Exec(NULL, OLECMDID_SETTITLE, OLECMDEXECOPT_DONTPROMPTUSER, &title, NULL);
                if (session_ != polled || !OwnsSession()) return;
            }
        }
        if (JadeOS().modern() && session_->zoom_ != 100)
            SendCommand("ZOOM|" + std::to_string(session_->zoom_));
        if (docObjectMode_) SendCommand(viewShown_ ? "VIEW_SHOWN" : "VIEW_HIDDEN");
        if (owner_ && CanHostFlash()) SendCommand("FLASH_ENABLE");
        if (!session_->pipeConnected_) return;
        if (owner_ && !docObjectMode_) owner_->PublishUrl(ticket_, currentUrl_);
        if (session_ != polled || !OwnsSession()) return;
    }
    session_->lease_.Dispatch(session_->outgoing_);
    FlushCommands();
    for (unsigned i = 0; i < 4 && session_->pipeConnected_ && !session_->fallbackPending_; ++i)
    {
        DWORD available = 0;
        if (!PeekNamedPipe(session_->pipe_.get(), NULL, 0, NULL, &available, NULL))
        {
            ClosePipeClient();
            return;
        }
        if (!available) return;
        char data[4096];
        DWORD length = 0;
        if (!ReadFile(session_->pipe_.get(), data, (std::min)(available, static_cast<DWORD>(sizeof(data))),
                &length, NULL) || !length)
        {
            ClosePipeClient();
            return;
        }
        session_->incoming_.append(data, length);
        size_t end = session_->incoming_.find('\n');
        while (end != std::string::npos && end < kBridgeLimit)
        {
            const std::string message = session_->incoming_.substr(0, end);
            session_->incoming_.erase(0, end + 1);
            HandleBridge(message);
            if (session_ != polled || !OwnsSession() || !session_->pipeConnected_ || session_->fallbackPending_) return;
            end = session_->incoming_.find('\n');
        }
        if (session_->incoming_.size() >= kBridgeLimit)
        {
            ClosePipeClient();
            return;
        }
    }
}

void JadeAskEngines(LONG what)
{
    InterlockedExchange(&reportWanted, what);
    InterlockedIncrement(&reportRequest);
}

void JadeCollectReport(JadeHostReport& copy)
{
    {
        CComCritSecLock<CComAutoCriticalSection> lock(reportLock);
        copy = report;
    }
    CComCritSecLock<CComAutoCriticalSection> lock(gpuLock);
    copy.gpu = gpuState;
}

static BOOL CALLBACK FindTabBand(HWND window, LPARAM found)
{
    wchar_t name[32] = {};
    if (!::IsWindowVisible(window) || !::GetClassNameW(window, name, _countof(name)) ||
        _wcsicmp(name, L"TabBandClass")) return TRUE;
    *reinterpret_cast<bool*>(found) = true;
    return FALSE;
}

static std::vector<std::string> SplitFields(const std::string& message, size_t from)
{
    std::vector<std::string> fields;
    for (;;)
    {
        const size_t end = message.find('|', from);
        fields.push_back(message.substr(from, end - from));
        if (end == std::string::npos) return fields;
        from = end + 1;
    }
}

static bool DecodeBase64Text(const std::string& encoded, Wide& text)
{
    text.clear();
    if (encoded.empty()) return true;
    int size = Base64DecodeGetRequiredLength(static_cast<int>(encoded.size()));
    std::string bytes(size, '\0');
    if (!Base64Decode(encoded.c_str(), static_cast<int>(encoded.size()),
            reinterpret_cast<BYTE*>(&bytes[0]), &size)) return false;
    bytes.resize(size);
    if (bytes.empty()) return true;
    // DecodeUtf8 is for addresses and refuses line breaks.
    const int length = MultiByteToWideChar(CP_UTF8, 0, bytes.data(), size, NULL, 0);
    if (length <= 0) return false;
    text.resize(length);
    return MultiByteToWideChar(CP_UTF8, 0, bytes.data(), size, &text[0], length) == length;
}

void FrameControl::HandleBridge(const std::string& message)
{
    const size_t split = message.find('|');
    if (split == std::string::npos || !session_) return;
    const std::string event = message.substr(0, split);
    Wide value;
    if (event == "DIAGNOSTICS" || event == "PROCESSES")
    {
        CComCritSecLock<CComAutoCriticalSection> lock(reportLock);
        JadeEngineReport& engine = report.engines[session_->browserPid_];
        const bool processes = event == "PROCESSES";
        (processes ? engine.processes : engine.diagnostics) = message;
        (processes ? engine.processesTick : engine.diagnosticsTick) = GetTickCount();
        return;
    }
    if (event == "GPU_FAILED")
    {
        // BACKEND|INIT or BACKEND|CRASH
        const std::vector<std::string> fields = SplitFields(message, split + 1);
        const DWORD level = fields[0] == "d3d11" ? 11 : fields[0] == "gl" ? 21 : fields[0] == "d3d9" ? 9 : 0;
        if (level && fields.size() == 2) NoteGpuFailure(level, fields[1] == "CRASH");
        return;
    }
    if (event == "EXTERNAL")
    {
        // BASE64 ADDRESS|SITE
        const std::vector<std::string> fields = SplitFields(message, split + 1);
        std::unique_ptr<TabSession::ExternalRequest> request(new TabSession::ExternalRequest);
        if (!OwnsSession() || fields.size() != 2 || !DecodeBase64Text(fields[0], request->url) ||
            !DecodeUtf8(fields[1], request->site) || !m_hWnd || !viewShown_ || session_->external_) return;
        if (!request->site.empty() && !IsWebUrl(request->site)) return;
        if (session_->fullscreen_)
        {
            SendCommand("EXIT_FULLSCREEN");
            session_->SetVideoFullscreen(false);
            if (!OwnsSession()) return;
        }
        request->view = m_hWnd;
        request->browser = tabBrowser_;
        request->frame = docFrame_;
        session_->external_ = std::move(request);
        if (!session_->PostMessage(TabSession::kExternalLink)) session_->external_.reset();
        return;
    }
    if (event == "DOWNLOAD")
    {
        if (!owner_ || !OwnsSession()) return;
        const auto size = message.find('|', split + 1);
        if (!DecodeUtf8(message.substr(split + 1, size - split - 1), value) ||
            !IsNativeDownloadUrl(value)) return;
        owner_->Download(ticket_, value);
        return;
    }
    if (event == "TAB_ICON" || event == "FAVICON_URL")
    {
        if (!OwnsSession()) return;
        if (message == "TAB_ICON|")
        {
            session_->SetTabIcon(std::string());
            return;
        }
        const size_t sep = message.find('|', split + 1);
        if (sep == std::string::npos || sep == split + 1) return;
        char* end = NULL;
        const unsigned long id = strtoul(message.c_str() + split + 1, &end, 10);
        if (end != message.c_str() + sep || !id || id > INT_MAX ||
            static_cast<int>(id) != session_->lastCommitEntry_) return;
        // Vega follows FAVICON_URL with the decoded bitmap, including for SVG.
        // IE11 rejects the remote URL on the document and browser sites.
        CComPtr<IModernIEFrame> keepAlive(this);
        if (event == "FAVICON_URL")
        {
            if (message.size() - sep - 1 > 4096 ||
                !DecodeUtf8(message.substr(sep + 1), value) || !IsWebUrl(value)) return;
#if !defined(BUILD_LEGACY_X64) && !defined(BUILD_LEGACY_IE6)
            session_->faviconUrl_ = value;
            session_->faviconUrlEntry_ = static_cast<int>(id);
            if (IeHostMajorVersion() == 11 || session_->unsupportedFaviconCommands_) return;
#endif
            CComQIPtr<IOleCommandTarget> site(docInPlaceSite_);
            CComQIPtr<IOleCommandTarget> client(m_spClientSite.p);
            CComVariant iconUrl(value.c_str());
            const HRESULT result = site ? site->Exec(NULL, 79, OLECMDEXECOPT_DONTPROMPTUSER,
                &iconUrl, NULL) : E_NOINTERFACE;
            if (result != S_OK && client && client.p != site.p && OwnsSession() &&
                static_cast<int>(id) == session_->lastCommitEntry_)
                client->Exec(NULL, 79, OLECMDEXECOPT_DONTPROMPTUSER, &iconUrl, NULL);
#if !defined(BUILD_LEGACY_X64) && !defined(BUILD_LEGACY_IE6)
            // Ask an older site once per tab instead of on every page.
            if (result != S_OK && OwnsSession()) session_->unsupportedFaviconCommands_ = 1;
#endif
            return;
        }
        const std::string pixels = message.substr(sep + 1);
        if (pixels.size() != 2048 || pixels.find_first_not_of("0123456789abcdef") != pixels.npos)
            return;
        auto* const tab = session_;
        tab->AddRef();
        if (!viewShown_ || !docUiActive_ || !m_hWnd || !::IsWindowVisible(m_hWnd))
        {
            tab->pendingIcon_ = pixels;
            tab->pendingIconEntry_ = static_cast<int>(id);
            Trace(L"Jade favicon queued", S_FALSE, L"view hidden or inactive");
        }
        else
            tab->SetTabIcon(pixels, m_hWnd, false, tabBrowser_, m_spClientSite);
        tab->Release();
        return;
    }
    if (((event == "LOADING" && (message == "LOADING|1" || message == "LOADING|0")) ||
         event == "PROGRESS" || event == "LOADSTATE" || event == "HOVER") && OwnsSession())
    {
        CComPtr<IModernIEFrame> keepAlive(this);
        const std::string payload = message.substr(split + 1);
        if (event == "HOVER")
        {
            session_->hoverUrl_.clear();
            if (!payload.empty() && DecodeUtf8(payload, value)) session_->hoverUrl_ = value;
        }
        else if (event == "LOADSTATE")
        {
            session_->loadText_ = JadeChromiumLabel(payload == "CONNECT" ? "LoadConnect" : "LoadPage");
        }
        else
        {
            if (event == "PROGRESS") session_->progress_ = (std::min)(atoi(payload.c_str()), 100);
            else
            {
                session_->loading_ = payload == "1";
                session_->progress_ = 0;
            }
            ShowLoading(docInPlaceSite_, m_spClientSite, tabBrowser_, *session_, session_->loading_);
        }
        if (OwnsSession() && viewShown_) ShowStatusText(docFrame_, owner_, ticket_, *session_);
        return;
    }
    if (event == "CERTIFICATE" && OwnsSession())
    {
        ReceiveCertificate(message, *session_);
        return;
    }
    if (message == "SHOW_FIND|1" && OwnsSession())
    {
        RunBrowserCommand("FIND_PAGE");
        return;
    }
    if (event == "FIND_RESULT" && OwnsSession())
    {
        if (message.size() == split + 1 || DecodeUtf8(message.substr(split + 1), value))
            session_->findBar_.Result(value);
        return;
    }
    if (event == "SECURITY" && OwnsSession())
    {
        const size_t sep = message.find('|', split + 1);
        if (sep == std::string::npos || sep + 2 != message.size() ||
            message[sep + 1] < '0' || message[sep + 1] > '2') return;
        char* end = NULL;
        const unsigned long id = strtoul(message.c_str() + split + 1, &end, 10);
        if (end != message.c_str() + sep || !id || id > INT_MAX ||
            static_cast<int>(id) != session_->lastCommitEntry_) return;
        session_->securityLock_ = message[sep + 1] - '0';
        CComPtr<IModernIEFrame> keepAlive(this);
        if (docObjectMode_ && viewShown_)
            ShowSecurityLock(docInPlaceSite_, m_spClientSite, tabBrowser_, session_);
        return;
    }
    if (event == "MEDIA_END" && OwnsSession())
    {
        if (session_->mediaBar_.token == message.substr(split + 1))
        {
            session_->mediaBar_.Close();
            Resize();
        }
        return;
    }
    if ((event == "MEDIA_ASK" || event == "MEDIA_LIVE") && OwnsSession())
    {
        const auto first = message.find('|', split + 1);
        const auto second = first == std::string::npos ? first : message.find('|', first + 1);
        if (second == std::string::npos) return;
        const std::string token = message.substr(split + 1, first - split - 1);
        const std::string kind = message.substr(first + 1, second - first - 1);
        if (token.size() != 32 || token.find_first_not_of("0123456789ABCDEFabcdef") != std::string::npos ||
            (kind != "Mic" && kind != "Camera" && kind != "Both" && kind != "Window" &&
             kind != "Screen" && kind != "Location" && kind != "LocationApprox" &&
             kind != "Notifications" && kind != "Clipboard" && kind != "Midi" &&
             kind != "MidiSysEx" && kind != "IdleDetection" && kind != "WindowManagement" &&
             kind != "Password" && kind != "Repost" && kind != "Popup"))
            return;
        const auto keepPage = [this]
        {
            // The reload was not sent, so later titles are ordinary visits again.
            session_->phase_ = TabSession::TravelPhase::Initial;
            session_->reloadQuiet_ = false;
        };
        // Never offer to save a password in InPrivate or over another prompt.
        const bool declined = kind == "Password" &&
            (session_->mediaBar_.m_hWnd || JadeInPrivate());
        const bool active = event == "MEDIA_LIVE";
        if (declined || !DecodeUtf8(message.substr(second + 1), value) || !IsWebUrl(value) ||
            value.size() > 320 || !child_ || (docObjectMode_ && !viewShown_))
        {
            if (kind == "Repost") keepPage();
            SendCommand("MEDIA_REPLY|" + token + "|DISMISS");
            return;
        }
        if (session_->fullscreen_)
        {
            SendCommand("EXIT_FULLSCREEN");
            session_->SetVideoFullscreen(false);
        }
        const auto reply = [this, kind, keepPage](JadeMediaBar& bar)
        {
            CComPtr<IModernIEFrame> keepAlive(this);
            if (!OwnsSession() || &session_->mediaBar_ != &bar ||
                ::GetParent(bar.m_hWnd) != m_hWnd) return;
            const std::string answer = "MEDIA_REPLY|" + bar.token + "|" + bar.response;
            {
                CComCritSecLock<CComAutoCriticalSection> lock(reportLock);
                SYSTEMTIME now;
                GetLocalTime(&now);
                wchar_t clock[16];
                swprintf_s(clock, _countof(clock), L", %02u:%02u:%02u", now.wHour, now.wMinute, now.wSecond);
                report.media = Wide(kind.begin(), kind.end()) + L" " +
                    Wide(bar.response.begin(), bar.response.begin() + (std::min)(bar.response.size(), bar.response.find(':'))) + clock;
            }
            if (kind == "Repost" && bar.response != "ALLOW") keepPage();
            const bool sent = SendCommand(answer);
            Trace(sent ? L"Jade media reply sent" : L"Jade media reply unavailable",
                  sent ? ERROR_SUCCESS : ERROR_NOT_CONNECTED);
            if (OwnsSession() && &session_->mediaBar_ == &bar)
            {
                bar.Close();
                Resize();
            }
        };
        const bool opened = session_->mediaBar_.Open(m_hWnd, token, kind, value, active, reply);
        if (!opened)
        {
            if (kind == "Repost") keepPage();
            session_->mediaBar_.Close();
            SendCommand("MEDIA_REPLY|" + token + "|DISMISS");
        }
        Resize();
        if (opened && !active && OwnsSession() && ::IsWindowVisible(session_->mediaBar_.m_hWnd))
            PlayInformationBarSound();
        return;
    }
    if (event == "POPUP_OPEN" && OwnsSession() && owner_)
    {
        // TOKEN|PLACED|LEFT|TOP|WIDTH|HEIGHT, in screen pixels. The page waits
        // in Vega until the new window joins with this token.
        const std::vector<std::string> fields = SplitFields(message, split + 1);
        const Wide token(fields[0].begin(), fields[0].end());
        // This page controls the new window until another one has loaded there,
        // so IE shows this site and not yet the address the page asked for.
        size_t host = session_->currentUrl_.find(L"://");
        if (fields.size() != 6 || !IsTicketId(token) || host == Wide::npos) return;
        const Wide scheme = session_->currentUrl_.substr(0, host + 3);
        Wide site = session_->currentUrl_.substr(host + 3);
        site.erase((std::min)(site.find_first_of(L"/?#"), site.size()));
        value = scheme + site.substr(site.rfind(L'@') + 1) + L"/";
        // IE 7 and later show the address of a window without a location bar.
        // Asking for one adds the travel buttons and the search box.
        Wide features = L"resizable=1,location=0,toolbar=0,status=0,menubar=0,directories=0";
        const auto add = [&features](const wchar_t* name, const std::string& number)
        {
            features += Wide(L",") + name + L"=" + std::to_wstring(atoi(number.c_str()));
        };
        if (atoi(fields[4].c_str()) > 0 && atoi(fields[5].c_str()) > 0)
        {
            add(L"width", fields[4]);
            add(L"height", fields[5]);
        }
        if (fields[1] == "1")
        {
            add(L"left", fields[2]);
            add(L"top", fields[3]);
        }
        owner_->OpenPopup(ticket_, features + L"\nmodernie:popup:" + token + L":" + value);
        return;
    }
    if ((event == "POPUP_CLOSE" || event == "POPUP_MOVE" || event == "POPUP_SIZE") && OwnsSession() && tabBrowser_)
    {
        Wide popup;
        StripFrameScheme(bindUrl_, &popup);
        const CComPtr<IWebBrowser2> browser(tabBrowser_);
        SHANDLE_PTR handle = 0;
        if (popup.empty() || FAILED(browser->get_HWND(&handle)) || !handle) return;
        if (event == "POPUP_CLOSE")
        {
            RemoveJadeBindHistory(bindUrl_);
            Trace(L"Jade pop-up page closed its window", browser->Quit());
            return;
        }
        // The user can make IE open pop-ups as tabs. Then the window is not
        // the page's to move.
        const std::vector<std::string> fields = SplitFields(message, split + 1);
        bool tabs = false;
        ::EnumChildWindows(reinterpret_cast<HWND>(handle), FindTabBand, reinterpret_cast<LPARAM>(&tabs));
        if (tabs || fields.size() != 2) return;
        const int x = atoi(fields[0].c_str()), y = atoi(fields[1].c_str());
        if (event == "POPUP_MOVE")
        {
            browser->put_Left(x);
            browser->put_Top(y);
        }
        else
        {
            browser->put_Width((std::max)(x, 250));
            browser->put_Height((std::max)(y, 150));
        }
        return;
    }
    if (event == "NOTIFY_END" && OwnsSession())
    {
        if (session_->notification_ && session_->notification_->token == message.substr(split + 1))
        {
            session_->notification_->Close();
            session_->notification_ = NULL;
        }
        return;
    }
    if (event == "NOTIFY" && OwnsSession())
    {
        // TOKEN|BASE64 TITLE|BASE64 TEXT|SITE
        const std::vector<std::string> fields = SplitFields(message, split + 1);
        Wide title, text, site;
        if (fields.size() != 4 || fields[0].size() != 32 ||
            fields[0].find_first_not_of("0123456789ABCDEFabcdef") != std::string::npos ||
            !DecodeBase64Text(fields[1], title) || !DecodeBase64Text(fields[2], text) ||
            !DecodeUtf8(fields[3], site) || title.empty() || text.empty()) return;
        if (session_->notification_) session_->notification_->Close();
        session_->notification_ = StartTextNotification(fields[0], title, text, site);
        if (!session_->notification_) SendCommand("NOTIFY_REPLY|" + fields[0] + "|END");
        return;
    }
    if (event == "DIALOG_END" && OwnsSession())
    {
        if (session_->scriptDialog_.Token() == message.substr(split + 1)) session_->scriptDialog_.Close();
        return;
    }
    if (event == "DIALOG" && OwnsSession())
    {
        // TOKEN|KIND|OFFER STOP|ORIGIN|BASE64 TEXT|BASE64 INPUT
        const std::vector<std::string> fields = SplitFields(message, split + 1);
        if (fields.size() != 6 || fields[0].size() != 32 ||
            fields[0].find_first_not_of("0123456789ABCDEFabcdef") != std::string::npos ||
            (fields[1] != "ALERT" && fields[1] != "CONFIRM" && fields[1] != "PROMPT" && fields[1] != "LEAVE"))
            return;
        const std::string refused = "DIALOG_REPLY|" + fields[0] + "|0|0|";
        const auto request = std::make_shared<JadeScriptDialog::Request>();
        Wide text;
        if (!DecodeBase64Text(fields[4], text) || !DecodeBase64Text(fields[5], request->initial) ||
            !m_hWnd || !child_ || (docObjectMode_ && !viewShown_))
        {
            Trace(L"Jade script dialog refused", ERROR_INVALID_STATE, !m_hWnd || !child_ ? L"no page window" :
                viewShown_ ? L"unreadable" : L"view hidden");
            SendCommand(refused);
            return;
        }
        for (wchar_t ch : text)
        {
            if (ch == L'\n') request->text += L'\r';
            if (ch != L'\r') request->text += ch;
        }
        Wide origin;
        DecodeUtf8(fields[3], origin);
        request->caption = JadeChromiumLabel("Says");
        const size_t site = request->caption.find(L"%ORIGIN%");
        if (origin.empty() || site == Wide::npos) request->caption = origin.empty() ? L"Jade" : origin;
        else request->caption.replace(site, 8, origin);
        if (fields[1] == "LEAVE")
        {
            // Yes and No answer this question.
            request->caption = origin.empty() ? L"Jade" : origin;
            request->text = JadeChromiumLabel("LeaveTitle") + L"\r\n\r\n" + JadeChromiumLabel("LeaveText");
        }
        if (session_->fullscreen_)
        {
            SendCommand("EXIT_FULLSCREEN");
            session_->SetVideoFullscreen(false);
        }
        request->token = fields[0];
        request->kind = fields[1];
        request->offerStop = fields[2] == "1";
        request->view = m_hWnd;
        request->frame = docFrame_;
        // Detaching this view closes the dialog first and drops this reply.
        request->reply = [this](const std::string& answer)
        {
            CComPtr<IModernIEFrame> keepAlive(this);
            if (!OwnsSession()) return;
            SendCommand(answer);
            if (m_hWnd && viewShown_ && ::IsWindowEnabled(m_hWnd) &&
                ::GetForegroundWindow() == ::GetAncestor(m_hWnd, GA_ROOT)) ::SetFocus(m_hWnd);
        };
        Trace(L"Jade script dialog", ERROR_SUCCESS, Wide(fields[1].begin(), fields[1].end()));
        if (!session_->scriptDialog_.Open(request)) SendCommand(refused);
        return;
    }
    if ((event == "LOGIN_KEY" || event == "LOGIN_HIDE") && OwnsSession())
    {
        JadeLoginList& list = session_->loginList_;
        const size_t end = message.find('|', split + 1);
        if (list.token.empty() || message.substr(split + 1, end - split - 1) != list.token) return;
        if (event == "LOGIN_HIDE") list.Close();
        else if (end != std::string::npos) list.Key(message.substr(end + 1));
        return;
    }
    if (event == "LOGIN_LIST" && OwnsSession())
    {
        ShowLoginList(message.substr(split + 1), *session_, this, m_hWnd, child_,
            !docObjectMode_ || viewShown_, [this](const std::string& answer)
        {
            CComPtr<IModernIEFrame> keepAlive(this);
            if (OwnsSession()) SendCommand(answer);
        });
        return;
    }
    if (event == "FULLSCREEN" && OwnsSession())
    {
        if (message == "FULLSCREEN|0") session_->SetVideoFullscreen(false);
        else if (message == "FULLSCREEN|1" && (!viewShown_ || !child_ || session_->mediaBar_.m_hWnd ||
                 !session_->SetVideoFullscreen(true))) SendCommand("EXIT_FULLSCREEN");
        return;
    }
    if (message == "PAGE_READY|1" && OwnsSession() && NeedsCommitFocus())
    {
        if (m_hWnd && viewShown_ && !session_->findBar_.BlocksRendererFocus())
        {
            // First attach can precede both UI activation and renderer creation.
            // Retry the same one-shot handoff only if IE still owns that Edit
            // and there has been no further user input since document load.
            const HWND recorded = navigationFocus_;
            if (firstAttachFocusChecked_) navigationFocus_ = NULL;
            if (firstAttachFocusChecked_ && recorded && recorded == RealFocus() &&
                CanRestoreNavigationFocus(recorded, recorded, m_hWnd) && AddressUnchanged(this))
            {
                if (!pendingNavigationFocus_ && PostMessage(WM_APP + 37, kNavigationBrowserInput))
                    pendingNavigationFocus_ = recorded;
            }
            else
                PostMessage(WM_APP + 37, kAutomaticBrowserInput);
        }
        return;
    }
    if (message == "SHOW_HISTORY|1" || event == "IE_KEY")
    {
        const UINT key = message == "SHOW_HISTORY|1" ? 'H' :
            message == "IE_KEY|L" ? 'L' : message == "IE_KEY|T" ? 'T' :
            message == "IE_KEY|W" ? 'W' : message == "IE_KEY|F6" ? VK_F6 : 0;
        const HWND focus = RealFocus();
        if (!key || !OwnsSession() || !m_hWnd || !::IsWindowVisible(m_hWnd) ||
            session_->findBar_.BlocksRendererFocus() ||
            (focus != m_hWnd && !InWindowTree(child_, focus))) return;
        CComPtr<IModernIEFrame> keepAlive(this);
        if (ForwardIEKey(m_hWnd, docFrame_, m_spClientSite, key) != S_OK &&
            key == 'H' && OwnsSession() && m_hWnd)
            ShowJadeHistory(tabBrowser_, m_hWnd);
        return;
    }
    if ((event == "HISTORY" || event == "HISTORY_TITLE") && OwnsSession())
    {
        // Vega has already filtered reloads, traversals and private documents.
        // Its title may arrive after the host has entered another reload.
        const size_t end = message.find('|', split + 1);
        Wide url, title;
        if (end != std::string::npos && DecodeUtf8(message.substr(split + 1, end - split - 1), url) &&
            DecodeUtf8(message.substr(end + 1), title))
        {
            const Wide bound = bindUrl_;
            RecordJadeVisit(url, title, event == "HISTORY_TITLE");
            if (event == "HISTORY") RemoveJadeBindHistory(bound);
        }
        if (!OwnsSession() || session_->phase_ == TabSession::TravelPhase::Reload ||
            session_->reloadQuiet_) return;
        if (event == "HISTORY_TITLE" && IsWebUrl(url))
        {
            pageTitle_ = title;
            session_->pageTitle_ = title;
            if (session_->HasPage(session_->current_history_index_) &&
                session_->history_[session_->current_history_index_].url == url)
                session_->history_[session_->current_history_index_].title = title;
            CComQIPtr<IOleCommandTarget> commands(docInPlaceSite_);
            if (docObjectMode_ && commands && !title.empty())
            {
                CComVariant caption(title.c_str());
                const HRESULT hr = commands->Exec(NULL, OLECMDID_SETTITLE,
                    OLECMDEXECOPT_DONTPROMPTUSER, &caption, NULL);
                Trace(L"Jade history late title", hr, url);
            }
        }
        return;
    }
    if (event == "TRAVEL_REQUEST" && OwnsSession())
    {
        if (message == "TRAVEL_REQUEST|BACK" || message == "TRAVEL_REQUEST|FORWARD")
        {
            const bool back = message == "TRAVEL_REQUEST|BACK";
            if (docObjectMode_) RunBrowserCommand(back ? "GO_BACK" : "GO_FORWARD");
            else SendCommand(back ? "GO_BACK" : "GO_FORWARD");
        }
        return;
    }
    if ((event == "TRAVEL_COMMITTED" || event == "TRAVEL_FAILED") && OwnsSession())
    {
        const std::string payload = message.substr(split + 1);
        const size_t seqEnd = payload.find('|');
        if (seqEnd == std::string::npos || seqEnd == 0) return;
        char* end = NULL;
        const unsigned long sequence = strtoul(payload.c_str(), &end, 10);
        if (end != payload.c_str() + seqEnd || !sequence || sequence != session_->pendingTravelSequence_)
            return;
        if (event == "TRAVEL_FAILED")
        {
            Wide reason;
            DecodeUtf8(payload.substr(seqEnd + 1), reason);
            Trace(L"Jade travel failed", 0, reason.empty() ? Wide(L"unknown") : reason);
            session_->pendingTravelSequence_ = 0;
            session_->pendingTravelEntry_ = 0;
            session_->pendingTravelUrl_.clear();
            session_->CancelTravel();
            return;
        }
        const size_t idEnd = payload.find('|', seqEnd + 1);
        if (idEnd == std::string::npos) return;
        end = NULL;
        const unsigned long entryId = strtoul(payload.c_str() + seqEnd + 1, &end, 10);
        if (end != payload.c_str() + idEnd || !entryId || entryId > INT_MAX) return;
        Wide url;
        if (!DecodeUtf8(payload.substr(idEnd + 1), url) || !IsFrameUrl(url)) return;
        int known = session_->KnownPosition(static_cast<int>(entryId));
        if (known < 0)
        {
            const int cursor = session_->TravelIndex();
            int bestDistance = INT_MAX;
            for (int i = 0; session_->HasPage(i); ++i)
            {
                if (session_->history_[i].url != url) continue;
                const int delta = i - cursor;
                const int distance = delta < 0 ? -delta : delta;
                if (distance < bestDistance)
                {
                    bestDistance = distance;
                    known = i;
                }
            }
        }
        if (known >= 0)
        {
            session_->current_history_index_ = known;
            session_->history_[known].nav_entry_id = static_cast<int>(entryId);
            session_->lastCommitEntry_ = static_cast<int>(entryId);
        }
        session_->pendingTravelSequence_ = 0;
        session_->pendingTravelEntry_ = 0;
        session_->pendingTravelUrl_.clear();
        session_->CancelTravel();
        session_->externalNavigation_ = false;
        const int activeEntry = session_->EntryId(session_->current_history_index_);
        canGoBack_ = session_->canGoBack_ = session_->ReportedTravel(true, activeEntry);
        canGoForward_ = session_->canGoForward_ = session_->ReportedTravel(false, activeEntry);
#ifndef BUILD_LEGACY_IE6
        if (docObjectMode_)
        {
            CComQIPtr<IOleCommandTarget> commands(docInPlaceSite_);
            if (!commands) commands = tabBrowser_;
            const bool searchStart = AtSearchStart(session_);
            if (searchStart)
            {
                const CComPtr<IWebBrowser2> browser(tabBrowser_);
                const Wide sessionId = session_->sessionId_;
                const int bingId = session_->searchForwardEntry_;
                const Wide bingUrl = session_->history_[1].url;
                const Wide bingTitle = session_->history_[1].title;
                const auto stillAtStart = [&]() {
                    return OwnsSession() && session_->sessionId_ == sessionId &&
                        AtSearchStart(session_) && session_->searchForwardEntry_ == bingId &&
                        session_->history_[1].url == bingUrl && !session_->pendingTravelSequence_;
                };
                AttachTravelLog();
                const CComPtr<ITravelLogStg> log(travelLog_);
                DWORD forward = MAXDWORD;
                const HRESULT query = log ? log->GetCount(TLEF_RELATIVE_FORE, &forward) : E_NOINTERFACE;
                Trace(L"TravelLog GetCount", query, L"before Bing repair forward=" +
                    (query == S_OK ? std::to_wstring(forward) : Wide(L"unknown")));
                if (query == S_OK && CanInsertTravelUrl(log, forward, false, bingUrl) && stillAtStart())
                {
                    CComPtr<ITravelLogEntry> inserted;
                    const HRESULT hr = log->CreateEntry(bingUrl.c_str(),
                        bingTitle.empty() ? bingUrl.c_str() : bingTitle.c_str(), NULL, FALSE, &inserted);
                    Trace(L"TravelLog CreateEntry Bing", hr, L"entry_id=" + std::to_wstring(bingId));
                }
                Wide next;
                const bool nativeForward = log && stillAtStart() &&
                    RelativeTravelUrl(log, 1, next) && next == bingUrl;
                Trace(L"TravelLog Bing next entry", nativeForward ? ERROR_SUCCESS : ERROR_NOT_FOUND,
                    L"entry_id=" + std::to_wstring(bingId));
                if (stillAtStart())
                    PublishTravelCommands(commands, browser, m_hWnd, false, canGoForward_);
            }
            else
                PublishTravelCommands(commands, tabBrowser_, m_hWnd, canGoBack_, canGoForward_);
        }
#endif
        Trace(L"Jade travel committed", sequence, url);
        return;
    }
    if (message == "F11|1" && OwnsSession() && tabBrowser_)
    {
        CComPtr<IWebBrowser2> browser = tabBrowser_;
        SHANDLE_PTR handle = 0;
        wchar_t name[32] = {};
        if (SUCCEEDED(browser->get_HWND(&handle)) && handle)
        {
            HWND frame = reinterpret_cast<HWND>(handle);
            if (::GetClassNameW(frame, name, _countof(name)) && !_wcsicmp(name, L"IEFrame"))
            {
                ::PostMessageW(frame, WM_KEYDOWN, VK_F11, 0x00570001);
                ::PostMessageW(frame, WM_KEYUP, VK_F11, static_cast<LPARAM>(0xC0570001));
            }
        }
        return;
    }
    if (event == "ZOOM" && OwnsSession())
    {
        const std::string number = message.substr(split + 1);
        if (number.empty() || number.size() > 4 || number.find_first_not_of("0123456789") != std::string::npos) return;
        const int percent = atoi(number.c_str());
        if (percent < 10 || percent > 1000 || session_->zoom_ == percent) return;
        session_->zoom_ = percent;
        if (tabBrowser_ && !session_->syncingZoom_)
        {
            CComPtr<IWebBrowser2> browser = tabBrowser_;
            TabSession* const current = session_;
            current->syncingZoom_ = true;
            CComVariant zoom(static_cast<LONG>(percent));
            const HRESULT result = browser->ExecWB(static_cast<OLECMDID>(kOpticalZoom),
                OLECMDEXECOPT_DONTPROMPTUSER, &zoom, NULL);
            if (JadeOS().modern() && FAILED(result))
                Trace(L"IE rejected Vega optical zoom", result);
            if (session_ == current) current->syncingZoom_ = false;
        }
        return;
    }
    if (event == "WINDOW" && OwnsSession() && !child_)
    {
        const std::string hex = message.substr(split + 1);
        if (hex.empty() || hex.size() > 8 || hex.find_first_not_of("0123456789ABCDEFabcdef") != hex.npos) return;
        HWND hwnd = static_cast<HWND>(ULongToHandle(strtoul(hex.c_str(), NULL, 16)));
        DWORD pid = 0;
        if (::GetWindowThreadProcessId(hwnd, &pid) && pid == session_->browserPid_ && IsVegaWidget(hwnd))
            Embed(hwnd);
        return;
    }
    if (event == "ERROR")
    {
        if (!owner_) return;
        const size_t categoryEnd = message.find('|', split + 1);
        if (categoryEnd == std::string::npos) return;
        const std::string category = message.substr(split + 1, categoryEnd - split - 1);
        const size_t codeEnd = message.find('|', categoryEnd + 1);
        if ((category != "NET" && category != "TLS") || codeEnd == std::string::npos)
            return;
        const std::string code = message.substr(categoryEnd + 1, codeEnd - categoryEnd - 1);
        if (code.empty() || code.size() > 64 ||
            code.find_first_not_of("0123456789-_:abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ") != std::string::npos ||
            !DecodeUtf8(message.substr(codeEnd + 1), value) || !IsWebUrl(value))
            return;
        // The kind and number of the failure, without the address.
        session_->lastError_ = Wide(category.begin(), category.end()) + L" " + Wide(code.begin(), code.end());
        {
            CComCritSecLock<CComAutoCriticalSection> lock(reportLock);
            report.navigation = session_->lastError_;
        }
        session_->fallbackPending_ = true;
        fallbackPending_ = true;
        ClearFlash();
        if (child_) ::ShowWindow(child_, SW_HIDE);
        Display(L"Opening Internet Explorer's error page...");
        owner_->NetworkError(ticket_, value, category == "TLS");
    }
    else if ((owner_ || event == "SCROLL_METRICS" || event == "CONTEXT_MENU" || event == "CONTEXT_MENU_INSPECT" || event == "CONTEXT_MENU_FIND") &&
             HandleBrowserFeature(event, message.substr(split + 1)))
        return;
    else if (event == "IE_TRAVEL" && OwnsSession() && tabBrowser_)
    {
        CComPtr<IWebBrowser2> browser(tabBrowser_);
        if (message == "IE_TRAVEL|BACK")
        {
            if (!RunBrowserCommand("GO_BACK") && !docObjectMode_ && !canGoBack_) browser->GoBack();
        }
        else if (message == "IE_TRAVEL|FORWARD")
        {
            if (!RunBrowserCommand("GO_FORWARD") && !docObjectMode_ && !canGoForward_) browser->GoForward();
        }
    }
    else if (event == "CAN_GO_BACK" || event == "CAN_GO_FORWARD")
    {
        if (!OwnsSession()) return;
        const std::string enabled = message.substr(split + 1);
        if (enabled != "0" && enabled != "1") return;
        // Blink may report redirects or an intermediate traversal before
        // the host has consumed the matching address update.
        if (docObjectMode_) return;
        bool& available = event == "CAN_GO_BACK" ? canGoBack_ : canGoForward_;
        if (event == "CAN_GO_BACK") session_->canGoBack_ = (enabled == "1");
        else session_->canGoForward_ = (enabled == "1");
        // Vega sends both flags once per state transition, including
        // the first disabled state of a fresh document.
        {
            available = enabled == "1";
            CComPtr<IWebBrowser2> browser(tabBrowser_);
            NotifyTravelState(browser, event == "CAN_GO_BACK" ?
                CSC_NAVIGATEBACK : CSC_NAVIGATEFORWARD, available);
            if (!OwnsSession() || browser.p != tabBrowser_.p) return;
            CComQIPtr<IOleCommandTarget> commands(docInPlaceSite_);
            if (!commands) commands = browser.p;
            if (commands) commands->Exec(NULL, OLECMDID_UPDATECOMMANDS, 0, NULL, NULL);
        }
    }
    else if (event == "SSL_INFO")
    {
        const size_t urlEnd = message.find('|', split + 1);
        Wide reportedUrl;
        if (urlEnd != std::string::npos &&
            DecodeUtf8(message.substr(split + 1, urlEnd - split - 1), reportedUrl) &&
            reportedUrl == currentUrl_ && HasPrefix(reportedUrl, L"https://") &&
            DecodeUtf8(message.substr(urlEnd + 1), value))
        {
            tlsSummary_ = value;
            session_->tlsSummary_ = value;
        }
    }
    else if (!DecodeUtf8(message.substr(split + 1), value))
        return;
    else if (event == "ENTRY" && OwnsSession())
    {
        session_->incomingEntry_ = 0;
        session_->incomingKind_ = 0;
        const size_t sep = value.find(L'|');
        if (sep == Wide::npos || sep == 0 || sep > 10 || sep + 2 != value.size() ||
            value.find_first_not_of(L"0123456789") != sep ||
            !wcschr(L"NRS", value.back())) return;
        const auto id = _wcstoui64(value.c_str(), NULL, 10);
        if (!id || id > INT_MAX) return;
        session_->incomingEntry_ = static_cast<int>(id);
        session_->incomingKind_ = static_cast<char>(value.back());
    }
    else if (event == "NAV_COMMIT" && OwnsSession())
    {
        const std::string payload = message.substr(split + 1);
        std::string fields[7];
        size_t cursor = 0;
        int part = 0;
        for (; part < 7; ++part)
        {
            const size_t bar = payload.find('|', cursor);
            if (bar == std::string::npos) break;
            fields[part] = payload.substr(cursor, bar - cursor);
            cursor = bar + 1;
        }
        if (part != 7) return;
        if (fields[0].empty() || fields[1].empty() || fields[4].size() != 1 ||
            (fields[5] != "0" && fields[5] != "1") || (fields[6] != "0" && fields[6] != "1") ||
            !strchr("NSRLT", fields[4][0])) return;
        char* end = NULL;
        const unsigned long sequence = strtoul(fields[0].c_str(), &end, 10);
        if (!end || *end || !sequence) return;
        end = NULL;
        const unsigned long entryId = strtoul(fields[1].c_str(), &end, 10);
        if (!end || *end || !entryId || entryId > INT_MAX) return;
        Wide url;
        if (!DecodeUtf8(payload.substr(cursor), url) || !IsFrameUrl(url)) return;
        if (sequence <= session_->lastCommitSequence_) return;
        ++session_->commits_;
        session_->lastError_.clear();
        const char kind = fields[4][0];
        const bool superseded = session_->pendingTravelSequence_ &&
            static_cast<int>(entryId) != session_->pendingTravelEntry_ &&
            !(kind == 'T' && url == session_->pendingTravelUrl_) &&
            (kind == 'T' || kind == 'N' || kind == 'S');
        if (SearchTravelUrl(url) || SearchTravelUrl(currentUrl_))
        {
            // Trace the effective IPC kind. Omit credentials, search terms and fragments.
            const Wide path = url.substr(0, url.find_first_of(L"?#"));
            Trace(L"Jade NAV_COMMIT", 0, L"entry_id=" + std::to_wstring(entryId) +
                L" pending=" + std::to_wstring(session_->pendingTravelSequence_) +
                L" kind=" + static_cast<wchar_t>(kind) + L" replace=" + (kind == 'R' ? L"1" : L"0") +
                L" back=" + (fields[5] == "1" ? L"1" : L"0") +
                (superseded ? L" action=ignore-superseded" : L"") +
                L" url=" + (path.find(L'@') == Wide::npos ? path.substr(0, 256) : Wide(L"[redacted]")));
        }
        if (superseded) return;
        if (session_->pipeConnected_) session_->ClearVegaStart();
        session_->lastCommitSequence_ = static_cast<unsigned>(sequence);
        session_->lastCommitEntry_ = static_cast<int>(entryId);
        session_->vegaBack_ = fields[5] == "1";
        session_->vegaForward_ = fields[6] == "1";
        canGoBack_ = session_->canGoBack_ = session_->ReportedTravel(true, static_cast<int>(entryId));
        canGoForward_ = session_->canGoForward_ = session_->ReportedTravel(false, static_cast<int>(entryId));
#ifndef BUILD_LEGACY_IE6
        if (docObjectMode_)
        {
            const CComPtr<IWebBrowser2> browser(tabBrowser_);
            CComQIPtr<IOleCommandTarget> commands(docInPlaceSite_);
            if (!commands) commands = m_spClientSite.p;
            if (!OwnsSession() || session_->lastCommitSequence_ != sequence) return;
            PublishTravelCommands(commands, browser, m_hWnd, canGoBack_, canGoForward_);
            if (!OwnsSession() || session_->lastCommitSequence_ != sequence) return;
        }
#endif
        if (kind == 'L')
        {
            session_->phase_ = TabSession::TravelPhase::Reload;
            session_->reloadQuiet_ = true;
        }
        else session_->reloadQuiet_ = false;
        // The hovered link belongs to the previous document.
        if (kind != 'S') session_->hoverUrl_.clear();
        session_->incomingEntry_ = static_cast<int>(entryId);
        session_->incomingKind_ = kind;
        value = url;
        goto committed_navigation;
    }
    else if (event == "TRAVERSED" && OwnsSession() && IsFrameUrl(value))
    {
        // A Vega traversal moves the cursor. Treating it as a new visit
        // would truncate the forward list when SyncAddressBar runs.
        if (session_->pendingIndex_ < 0)
        {
            const int current = session_->current_history_index_;
            int nearest = current;
            for (int i = 0; session_->HasPage(i); ++i)
            {
                const int delta = i - current;
                if (session_->incomingEntry_ && session_->EntryId(i) == session_->incomingEntry_)
                {
                    nearest = i;
                    break;
                }
                if (!delta || session_->history_[i].url != value ||
                    (session_->travelDirection_ && (delta < 0) != (session_->travelDirection_ < 0)))
                    continue;
                if (nearest == current || abs(delta) < abs(nearest - current))
                    nearest = i;
            }
            session_->pendingIndex_ = nearest;
            session_->pending_travel_log_entry_id_ = session_->incomingEntry_;
            session_->expectedNavUrl_ = value;
        }
    }
    else if ((event == "URL" || event == "NAVIGATED") && IsFrameUrl(value))
    committed_navigation:
    {
        const bool finished = event == "NAVIGATED" || event == "NAV_COMMIT";
        if (finished) session_->travelDirection_ = 0;
        const bool changed = session_->currentUrl_ != value;
        if (changed)
        {
            tlsSummary_.clear();
            session_->tlsSummary_.clear();
        }
        urlCommitted_ = true;
        session_->currentUrl_ = value;
        if (!docObjectMode_)
        {
            currentUrl_ = value;
            if (owner_) owner_->PublishUrl(ticket_, value);
            return;
        }
        const int entry = session_->incomingEntry_;
        const char kind = session_->incomingKind_;
        session_->incomingEntry_ = 0;
        session_->incomingKind_ = 0;
        // URL is a status notification. It cannot consume a pending restore.
        if (!finished && session_->pendingIndex_ >= 0) return;
        const int known = session_->KnownPosition(entry);
        if (session_->pending_travel_log_entry_id_ && known >= 0 &&
            entry != session_->pending_travel_log_entry_id_ && kind != 'R')
            return; // A newer Back/Forward command is already outstanding.
        const bool pending = session_->pendingIndex_ >= 0 &&
            (!session_->pending_travel_log_entry_id_ ||
             entry == session_->pending_travel_log_entry_id_ || kind == 'R' ||
             session_->expectedNavUrl_ == value);
        const int restore = known >= 0 ? known : pending ? session_->pendingIndex_ : -1;
        const bool external = session_->externalNavigation_;
        const bool expected = !session_->expectedNavUrl_.empty() &&
            (session_->pendingIndex_ < 0 || pending);
        if (finished)
        {
            session_->CancelTravel();
            session_->externalNavigation_ = false;
            session_->expectedNavUrl_.clear();
        }
        const Wide& last = session_->updates_.empty() ? currentUrl_ : session_->updates_.back().url;
        if (!entry && (last == value || event == "URL")) return;
        const bool add = restore < 0 && entry && kind != 'L' && kind != 'T' && kind != 'R' &&
            (external || (!expected && (kind == 'N' || kind == 'S')));
        TabSession::AddressUpdate update = {value, add, entry, restore};
        update.kind = kind;
        session_->updates_.push_back(update);
        if (owner_) owner_->QueueAddressSync(value);
    }
    else if (event == "TITLE" && value.size() <= 1024)
    {
        pageTitle_ = value;
        session_->pageTitle_ = value;
        if (session_->updates_.empty())
        {
            session_->history_[session_->current_history_index_].title = value;
        }
        CComQIPtr<IOleCommandTarget> commands(docInPlaceSite_);
        if (docObjectMode_ && commands)
        {
            CComVariant title(value.c_str());
            commands->Exec(NULL, OLECMDID_SETTITLE, OLECMDEXECOPT_DONTPROMPTUSER, &title, NULL);
        }
        if (OwnsSession()) RefreshBrowserChrome();
    }
    else if ((event == "OPEN_NEW_TAB" || event == "POPUP") && IsFrameUrl(value))
    {
        if (owner_) owner_->OpenPopup(ticket_, value);
    }
    else if (owner_ && OwnsSession() && event == "DOWNLOAD_DIRECT" && JadeDirectDownloadUrl(value))
    {
        // Inline responses can replace the DocObject if navigated directly.
        // Stage them in Vega so IE receives the same attachment as any other download.
        SendCommand("SAVE_DOWNLOAD|" + EncodeUtf8(value));
    }
}
