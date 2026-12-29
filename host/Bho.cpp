#include "Frame.h"
#include "JadeRuntime.inl"
HANDLE CreateJadeEvent(const Wide&);
Wide JadeUiText(const Wide& source);
#include <shlwapi.h>
#include <shobjidl.h>
#include <mshtmcid.h>
#include <algorithm>
#include <commctrl.h>
#include <memory>

bool IsDocObjectBindActive();
Wide StripFrameScheme(const Wide& url, Wide* popup = NULL);
void CloseShellForSite(HWND site);
bool IsAddressNotification(FrameControl* view, const Wide& url);
int JadeHistoryDirection(FrameControl* view, const Wide& url, bool hyperlink, bool* inProgress);
bool JadeTravelToHistoryUrl(FrameControl* view, const Wide& url);
DWORD SiteNavigationId(HWND site);
void SetSiteNavigation(HWND site, bool transitioning);
bool HasObservedNavigation(HWND site);
void ForgetSiteNavigation(HWND site);
void CompleteSiteNavigation(HWND site, bool jade);
bool SwitchedNavigation(HWND site, const Wide& url);
bool CanRecoverNavigation(HWND site);
bool ReserveRecovery(HWND site, const Wide& url);

namespace
{
    // One route per visible DocObject. Never subclass another process or
    // thread, or send a toolbar a pointer into another address space.
    const wchar_t routeKey[] = L"Jade.TravelRoute";
    FARPROC TravelApi(const char* name, WORD ordinal)
    {
        HMODULE dll = GetModuleHandleW(L"comctl32.dll");
        if (!dll) return NULL;
        FARPROC proc = GetProcAddress(dll,name);
        return proc ? proc : GetProcAddress(dll,MAKEINTRESOURCEA(ordinal));
    }
    using HookProc = LRESULT (CALLBACK*)(HWND,UINT,WPARAM,LPARAM,UINT_PTR,DWORD_PTR);
    using AddHook = BOOL (WINAPI*)(HWND,HookProc,UINT_PTR,DWORD_PTR);
    using DropHook = BOOL (WINAPI*)(HWND,HookProc,UINT_PTR);
    using NextHook = LRESULT (WINAPI*)(HWND,UINT,WPARAM,LPARAM);
    struct TravelRoute
    {
        FrameControl* control;
        DropHook remove;
        NextHook next;
        std::vector<HWND> windows;
    };

    LRESULT CALLBACK TravelProc(HWND hwnd,UINT msg,WPARAM wp,LPARAM lp,UINT_PTR id,DWORD_PTR data)
    {
        if (msg != WM_COMMAND && msg != WM_APPCOMMAND && msg != WM_SYSKEYDOWN && msg != WM_NCDESTROY)
            return reinterpret_cast<NextHook>(data)(hwnd,msg,wp,lp);
        HWND view = reinterpret_cast<HWND>(id);
        auto* route = static_cast<TravelRoute*>(GetPropW(view,routeKey));
        if (msg == WM_NCDESTROY)
        {
            if (route) route->remove(hwnd,TravelProc,id);
        }
        else if (route && IsWindowVisible(view) && (view == hwnd || IsChild(hwnd,view)))
        {
            DWORD cmd = 0;
            // A toolbar WM_COMMAND carries the toolbar HWND in lParam. Those
            // button ids are not Back and Forward. Only a command with no
            // source window, plus the browser app commands, is travel.
            if (msg == WM_COMMAND && !lp)
            {
                const UINT code = LOWORD(wp);
                if (code == IDM_GOBACKWARD)
                    cmd = IDM_GOBACKWARD;
                else if (code == IDM_GOFORWARD)
                    cmd = IDM_GOFORWARD;
            }
            else if (msg == WM_APPCOMMAND)
            {
                const int code = GET_APPCOMMAND_LPARAM(lp);
                if (code == APPCOMMAND_BROWSER_BACKWARD) cmd = IDM_GOBACKWARD;
                if (code == APPCOMMAND_BROWSER_FORWARD) cmd = IDM_GOFORWARD;
            }
            else if (msg == WM_SYSKEYDOWN && (lp & (1L<<29)) && GetKeyState(VK_CONTROL)>=0)
            {
                if (wp == VK_LEFT) cmd = IDM_GOBACKWARD;
                if (wp == VK_RIGHT) cmd = IDM_GOFORWARD;
            }
            if (cmd)
            {
                Trace(L"TravelLog window command", msg, std::to_wstring(cmd));
                CComPtr<IOleCommandTarget> target(static_cast<IOleCommandTarget*>(route->control));
                if (target->Exec(&CGID_MSHTML,cmd,0,NULL,NULL) == S_OK) return TRUE;
            }
        }
        return reinterpret_cast<NextHook>(data)(hwnd,msg,wp,lp);
    }
}

void InstallJadeTravel(FrameControl* control)
{
    HWND view=control->BrowserView();
    if (!view || GetPropW(view,routeKey)) return;
    const auto install=reinterpret_cast<AddHook>(TravelApi("SetWindowSubclass",410));
    const auto remove=reinterpret_cast<DropHook>(TravelApi("RemoveWindowSubclass",412));
    const auto next=reinterpret_cast<NextHook>(TravelApi("DefSubclassProc",413));
    if (!install || !remove || !next) return;
    auto* route = new(std::nothrow) TravelRoute;
    if (!route) return;
    route->control=control;
    route->remove=remove;
    route->next=next;
    if (!SetPropW(view,routeKey,route)) { delete route; return; }
    const HWND root=GetAncestor(view,GA_ROOT);
    const auto attach=[&](HWND window) {
        if (GetWindowThreadProcessId(window,NULL)==GetCurrentThreadId() &&
            install(window,TravelProc,reinterpret_cast<UINT_PTR>(view),reinterpret_cast<DWORD_PTR>(next)))
            route->windows.push_back(window);
    };
    for (HWND w=view; w; w=GetParent(w))
    {
        attach(w);
        if (w==root) break;
    }
}

void RemoveJadeTravel(HWND view)
{
    if (!view) return;
    auto* route=static_cast<TravelRoute*>(RemovePropW(view,routeKey));
    if (!route) return;
    for (HWND w:route->windows)
        if (IsWindow(w)) route->remove(w,TravelProc,reinterpret_cast<UINT_PTR>(view));
    delete route;
}

void UpdateJadeButtons(HWND, bool, bool)
{
    // OLECMDID_UPDATEBACKFORWARDSTATE owns the TravelBand. Guessed button
    // ids must not override IE's own enable state.
}

bool JadeDirectDownloadUrl(const Wide& url)
{
    if (!IsWebUrl(url) || url.size() > 32767 || IsLegacyUpdateUrl(url) ||
        url.find_first_of(L"\r\n\\") != Wide::npos) return false;
    const size_t authority = url.find(L"://") + 3;
    return url.find(L'@', authority) >= url.find_first_of(L"/?#", authority);
}

namespace
{
    // IE may normalize escapes in the filename. The loopback origin and
    // unguessable token identify this tab's attachment independently of it.
    bool IsPendingDownload(const Wide& pending, const Wide& url)
    {
        if (pending.empty()) return false;
        const size_t prefix = pending.rfind(L'/') + 1;
        return prefix && url.size() > prefix && url.compare(0, prefix, pending, 0, prefix) == 0 &&
            url.find_first_of(L"/?#\\", prefix) == Wide::npos;
    }

    // The navigation completion event is not the end of the file transfer.
    // Discover only new dialogs, then follow the native progress control.
    const UINT_PTR kDownloadTimer = 2;
    const wchar_t kDownloadWatch[] = L"Jade.NativeDownloadWatch";

    bool DownloadDialog(HWND window)
    {
        DWORD pid = 0;
        wchar_t name[16] = {};
        return GetWindowThreadProcessId(window, &pid) && pid == GetCurrentProcessId() &&
            GetClassNameW(window, name, _countof(name)) && !wcscmp(name, L"#32770");
    }

    struct DownloadWatch
    {
        HWND frame = NULL, dialog = NULL, progress = NULL;
        Wide file;
        std::vector<HWND> previous;
        DWORD started = GetTickCount(), input = 0;
        bool appeared = false, matched = false, replacingProgress = false;
        HMODULE user = GetModuleHandleW(L"user32.dll");
        decltype(&SendMessageTimeoutW) send = reinterpret_cast<decltype(&SendMessageTimeoutW)>(
            GetProcAddress(user, "SendMessageTimeoutW"));
        decltype(&GetLastInputInfo) lastInput = reinterpret_cast<decltype(&GetLastInputInfo)>(
            GetProcAddress(user, "GetLastInputInfo"));

        bool InputChanged()
        {
            LASTINPUTINFO info = {sizeof(info)};
            if (!lastInput || !lastInput(&info)) return true;
            const bool changed = input != info.dwTime;
            input = info.dwTime;
            return changed;
        }

        bool Query(HWND window, UINT message, DWORD_PTR& result)
        {
            return send && send(window, message, 0, 0, SMTO_ABORTIFHUNG | SMTO_BLOCK, 50, &result);
        }

        bool MatchesText(HWND window) const
        {
            wchar_t text[512] = {};
            DWORD_PTR length = 0;
            if (!send(window, WM_GETTEXT, _countof(text), reinterpret_cast<LPARAM>(text),
                SMTO_ABORTIFHUNG | SMTO_BLOCK, 50, &length) || !length) return false;
            const Wide value(text);
            return value.find(L"127.0.0.1") != Wide::npos ||
                (!file.empty() && value.find(file) != Wide::npos);
        }

        static BOOL CALLBACK Inspect(HWND child, LPARAM data)
        {
            auto& watch = *reinterpret_cast<DownloadWatch*>(data);
            DWORD pid = 0;
            wchar_t name[32] = {};
            if (!GetWindowThreadProcessId(child, &pid) || pid != GetCurrentProcessId() ||
                !GetClassNameW(child, name, _countof(name))) return TRUE;
            if (!_wcsicmp(name, L"msctls_progress32") && IsWindowVisible(child))
                watch.progress = child;
            else if (!watch.matched && (!_wcsicmp(name, L"Static") || !_wcsicmp(name, L"SysLink")))
                watch.matched = watch.MatchesText(child);
            return TRUE;
        }

        static BOOL CALLBACK Discover(HWND window, LPARAM data)
        {
            auto& watch = *reinterpret_cast<DownloadWatch*>(data);
            if (!DownloadDialog(window) || !IsWindowVisible(window)) return TRUE;
            if (!watch.frame)
            {
                watch.previous.push_back(window);
                return TRUE;
            }
            if (std::find(watch.previous.begin(), watch.previous.end(), window) != watch.previous.end())
                return TRUE;
            HWND owner = GetWindow(window, GW_OWNER);
            if (owner && GetAncestor(owner, GA_ROOTOWNER) != watch.frame) return TRUE;
            watch.matched = false;
            watch.progress = NULL;
            EnumChildWindows(window, Inspect, data);
            if (!watch.matched && !(watch.progress && watch.MatchesText(window))) return TRUE;
            watch.dialog = window;
            return FALSE;
        }

        bool Tick()
        {
            if (!IsWindow(frame) || IsIconic(frame)) return false;
            const DWORD elapsed = GetTickCount() - started;
            const bool inputChanged = InputChanged();
            if (!dialog || !DownloadDialog(dialog) || !IsWindowVisible(dialog))
            {
                if (dialog) // IE can replace the prompt with a separate transfer window.
                {
                    replacingProgress = progress != NULL;
                    started = GetTickCount();
                    dialog = progress = NULL;
                }
                else if (elapsed >= (replacingProgress ? 1000u : 5000u)) return false;
                EnumWindows(Discover, reinterpret_cast<LPARAM>(this));
                if (!dialog)
                {
                    const HWND active = GetForegroundWindow();
                    return active == frame || (appeared && DownloadDialog(active) &&
                        GetAncestor(active, GA_ROOTOWNER) == frame);
                }
            }
            const HWND foreground = GetForegroundWindow();
            if (foreground != frame && foreground != dialog &&
                !(DownloadDialog(foreground) && GetAncestor(foreground, GA_ROOTOWNER) == frame))
                return false;
            const bool first = !appeared;
            appeared = true;
            if (!progress) EnumChildWindows(dialog, Inspect, reinterpret_cast<LPARAM>(this));
            bool complete = replacingProgress && !progress;
            replacingProgress = false;
            if (progress)
            {
                DWORD_PTR high = 0, position = 0;
                complete = !IsWindowVisible(progress) ||
                    (Query(progress, PBM_GETRANGE, high) && high &&
                     Query(progress, PBM_GETPOS, position) && position >= high);
            }
            const bool iconic = IsIconic(dialog) != FALSE;
            if (iconic && (inputChanged || (!first && !complete))) return false;
            if ((first || complete) && GetForegroundWindow() == frame)
            {
                HWND above = dialog;
                for (unsigned i = 0; i < 512 && above && above != frame; ++i)
                    above = GetWindow(above, GW_HWNDPREV);
                if ((iconic || above == frame) && GetForegroundWindow() == frame)
                {
                    ShowWindow(dialog, SW_RESTORE);
                    const HWND active = GetForegroundWindow();
                    if ((active != frame && active != dialog) || !DownloadDialog(dialog)) return false;
                    SetWindowPos(dialog, HWND_TOP, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
                    if (GetForegroundWindow() == frame) SetForegroundWindow(dialog);
                }
            }
            return !complete && elapsed < 30 * 60 * 1000;
        }
    };

    void StopDownloadWatch(HWND site)
    {
        if (auto* watch = static_cast<DownloadWatch*>(RemovePropW(site, kDownloadWatch)))
        {
            KillTimer(site, kDownloadTimer);
            delete watch;
        }
    }

    void ArmDownloadWatch(HWND site, std::unique_ptr<DownloadWatch> watch)
    {
        if (!site || !watch || GetPropW(site, kDownloadWatch)) return;
        if (!SetPropW(site, kDownloadWatch, watch.get())) return;
        const UINT interval = watch->dialog ? 350 : 75;
        watch.release();
        if (!SetTimer(site, kDownloadTimer, interval, NULL)) StopDownloadWatch(site);
    }

    CComAutoCriticalSection sitesLock;
    std::vector<FrameBho*> sites;
    std::map<DWORD, HWND> flaggedNavigationWindows;
    // Each BHO message window represents one browser site, even when tabs share an IEFrame.
    struct PendingTicket
    {
        Wide key;
        Wide url;
        DWORD issued;
        bool shared;
        bool prepared;
    };
    typedef std::map<HWND, PendingTicket> PendingTickets;
    PendingTickets g_inProcessTickets;

    bool PendingTarget(HWND site, const Wide& key, Wide& target)
    {
        CComCritSecLock<CComAutoCriticalSection> lock(sitesLock);
        const PendingTickets::const_iterator pending = g_inProcessTickets.find(site);
        if (pending == g_inProcessTickets.end() || pending->second.key != key ||
            GetTickCount() - pending->second.issued >= kTicketLifetime) return false;
        target = pending->second.url;
        return true;
    }
}

HWND GetActiveBhoMessageWindow(DWORD preferredThreadId)
{
    const DWORD targetTid = preferredThreadId ? preferredThreadId : GetCurrentThreadId();
    CComCritSecLock<CComAutoCriticalSection> lock(sitesLock);
    const std::map<DWORD, HWND>::const_iterator flagged = flaggedNavigationWindows.find(targetTid);
    if (flagged != flaggedNavigationWindows.end() &&
        GetWindowThreadProcessId(flagged->second, NULL) == targetTid)
        return flagged->second;

    for (size_t i = 0; i < sites.size(); ++i)
    {
        const HWND window = sites[i]->m_hWnd;
        if (window && GetWindowThreadProcessId(window, NULL) == targetTid)
            return window;
    }
    return NULL;
}

namespace
{

    Wide StringArg(const VARIANTARG& arg)
    {
        CComVariant value;
        if (FAILED(VariantCopyInd(&value, const_cast<VARIANTARG*>(&arg))) ||
            value.vt != VT_BSTR || !value.bstrVal)
            return Wide();
        return Wide(value.bstrVal, SysStringLen(value.bstrVal));
    }

    bool SameObject(IUnknown* left, IUnknown* right)
    {
        CComPtr<IUnknown> a, b;
        return left && right && SUCCEEDED(left->QueryInterface(IID_IUnknown, reinterpret_cast<void**>(&a))) &&
            SUCCEEDED(right->QueryInterface(IID_IUnknown, reinterpret_cast<void**>(&b))) && a.p == b.p;
    }

    bool SameResource(Wide left, Wide right)
    {
        if (left.empty() || right.empty())
            return false;
        UrlUnescapeW(&left[0], NULL, NULL, URL_UNESCAPE_INPLACE);
        UrlUnescapeW(&right[0], NULL, NULL, URL_UNESCAPE_INPLACE);
        std::replace(left.begin(), left.end(), L'/', L'\\');
        std::replace(right.begin(), right.end(), L'/', L'\\');
        return _wcsicmp(left.c_str(), right.c_str()) == 0;
    }

    const wchar_t kHostUrlPrefix[] = L"about:blank#Jade-";

    Wide HostTicket(const Wide& url)
    {
        if (!HasPrefix(url, kHostUrlPrefix)) return Wide();
        return NormalizeTicketId(url.substr(_countof(kHostUrlPrefix) - 1));
    }

    Wide BrowserLocation(IWebBrowser2* browser)
    {
        CComBSTR location;
        return SUCCEEDED(browser->get_LocationURL(&location)) && location ?
            Wide(location, location.Length()) : Wide();
    }

    bool MatchesActiveDocument(IWebBrowser2* browser, IHTMLDocument2* document)
    {
        CComPtr<IDispatch> active;
        return browser && SUCCEEDED(browser->get_Document(&active)) && SameObject(document, active);
    }

    bool IsHostDocument(IHTMLDocument2* document)
    {
        CComBSTR url;
        if (!document || FAILED(document->get_URL(&url)) || !url) return false;
        const Wide location(url, url.Length());
        return _wcsicmp(location.c_str(), L"about:blank") == 0 ||
               !HostTicket(location).empty() ||
               SameResource(location, L"res://ieframe.dll/navcancl.htm");
    }

}

bool IsExternalHandOff(const Wide& url);

WORD IeHostMajorVersion()
{
    wchar_t path[MAX_PATH];
    DWORD length = GetModuleFileNameW(NULL, path, MAX_PATH);
    if (!length || length >= MAX_PATH)
        return 0;
    const wchar_t* file = wcsrchr(path, L'\\');
    // Vista/7 Desktop Gadgets (sidebar.exe) must stay on native Trident.
    if (!file || _wcsicmp(file + 1, L"iexplore.exe") != 0)
        return 0;

    DWORD ignored = 0;
    DWORD size = GetFileVersionInfoSizeW(path, &ignored);
    if (!size) return 0;
    std::vector<BYTE> data(size);
    VS_FIXEDFILEINFO* info = NULL;
    UINT infoSize = 0;
    if (!GetFileVersionInfoW(path, 0, size, &data[0]) ||
        !VerQueryValueW(&data[0], L"\\", reinterpret_cast<void**>(&info), &infoSize) ||
        infoSize < sizeof(*info))
        return 0;
    return HIWORD(info->dwFileVersionMS);
}

namespace
{
    bool SupportedBrowser()
    {
        const WORD major = IeHostMajorVersion();
#ifdef BUILD_LEGACY_IE6
        return major == 6;
#elif defined(BUILD_LEGACY_X64)
        return major == 7 || major == 8;
#else
        return major >= 7 && major <= 11;
#endif
    }

    bool KeepNavigationTicket(const Wide& key)
    {
#ifdef BUILD_LEGACY_IE6
        return IsTicketId(key);
#else
        if (!IsTicketId(key)) return false;
        const Wide readyName = TicketReadyEvent(key);
        Handle ready(CreateJadeEvent(readyName));
        if (!ready.valid() || GetLastError() == ERROR_ALREADY_EXISTS) return false;
        const Wide directory = ModuleDirectory();
        const Wide exe = directory + L"\\ModernIEFrameBridge.exe";
        const Wide command = L"\"" + exe + L"\" --hold-ticket " + key;
        std::vector<wchar_t> args(command.c_str(), command.c_str() + command.size() + 1);
        STARTUPINFOW options = {0};
        options.cb = sizeof(options);
        options.dwFlags = STARTF_USESHOWWINDOW;
        options.wShowWindow = SW_HIDE;
        PROCESS_INFORMATION pi = {0};
        if (!CreateProcessW(exe.c_str(), &args[0], NULL, NULL, FALSE, CREATE_NO_WINDOW,
                NULL, directory.c_str(), &options, &pi))
            return false;
        Handle process(pi.hProcess), thread(pi.hThread);
        HANDLE signals[] = {ready.get(), process.get()};
        return WaitForMultipleObjects(2, signals, FALSE, 1500) == WAIT_OBJECT_0;
#endif
    }

    bool HasPostData(const VARIANTARG& argument)
    {
        const VARIANTARG* post = &argument;
        for (unsigned remaining = 8; remaining && post && post->vt == (VT_BYREF | VT_VARIANT); --remaining)
            post = post->pvarVal;
        if (!post) return false;

        SAFEARRAY* bytes = NULL;
        if (post->vt == (VT_ARRAY | VT_UI1))
            bytes = post->parray;
        else if (post->vt == (VT_BYREF | VT_ARRAY | VT_UI1) && post->pparray)
            bytes = *post->pparray;
        if (!bytes || SafeArrayGetDim(bytes) != 1) return false;

        LONG first = 0, last = 0;
        return SUCCEEDED(SafeArrayGetLBound(bytes, 1, &first)) &&
               SUCCEEDED(SafeArrayGetUBound(bytes, 1, &last)) &&
               last >= first;
    }
}

FrameBho::FrameBho() : advice_(0), advised_(false), writingHost_(false), attachedForControl_(false), control_(NULL), downloadStarted_(0), lastFlaggedTime_(0), pending_(None) {}

STDMETHODIMP FrameBho::SetSite(IUnknown* site)
{
    // Some IE hosts detach the tab BHO before delivering OnQuit.
    // Temporary per-view owners detach separately in UnbindControl.
    if (!site && !attachedForControl_) CloseShellForSite(m_hWnd);
    Detach();
    if (!site || !SupportedBrowser())
        return S_OK;
    Trace(L"BHO SetSite");
    const auto& os = JadeOS();
    if (os.modern())
    {
        wchar_t message[256];
        swprintf_s(message, L"NT %lu.%lu.%lu IE%u tab=%s lowIL=%d EPMPreference=%d "
                   L"AppContainer=%d tokenKnown=%d packageFamily=%d IEAccessAPI=%d",
                   os.major, os.minor, os.build, static_cast<unsigned>(IeHostMajorVersion()),
                   sizeof(void*) == 8 ? L"x64" : os.wow64 ? L"WOW64" : L"x86",
                   IsLowIntegrity(), os.epmConfigured(), os.container, os.identityKnown,
                   os.hasPackageFamily, os.ieAccessApi != NULL);
        Trace(L"Jade tab environment", GetCurrentProcessId(), message);
        if (!os.identityKnown) return E_ACCESSDENIED;
    }
    CComQIPtr<IWebBrowser2> browser(site);
    if (!browser)
        return E_NOINTERFACE;
    if (!Create(HWND_MESSAGE))
        return HRESULT_FROM_WIN32(GetLastError());

    browser_ = browser;
    HRESULT hr = IObjectWithSiteImpl<FrameBho>::SetSite(site);
    if (SUCCEEDED(hr))
    {
        hr = AtlAdvise(browser_, static_cast<IDispatch*>(this), DIID_DWebBrowserEvents2, &advice_);
        advised_ = SUCCEEDED(hr);
    }
    if (FAILED(hr))
        Detach();
    else
    {
        CComCritSecLock<CComAutoCriticalSection> lock(sitesLock);
        sites.push_back(this);
#ifndef BUILD_LEGACY_IE6
        if (!attachedForControl_) PostMessage(WM_APP + 31, 2, 0);
#endif
    }
    return hr;
}

void FrameBho::FinalRelease() { Detach(); }

void FrameBho::Detach()
{
    {
        CComCritSecLock<CComAutoCriticalSection> lock(sitesLock);
        sites.erase(std::remove(sites.begin(), sites.end(), this), sites.end());
        const std::map<DWORD, HWND>::iterator flagged = flaggedNavigationWindows.find(GetCurrentThreadId());
        if (flagged != flaggedNavigationWindows.end() && flagged->second == m_hWnd)
            flaggedNavigationWindows.erase(flagged);
    }
    ForgetSiteNavigation(m_hWnd);
    fallbackInFlight_.clear();
    Invalidate();
    pending_ = None;
    nativeUrls_.clear();
    lastFlaggedUrl_.clear();
    tlsTarget_.clear();
    warningPage_.clear();
    if (advised_)
    {
        advised_ = false;
        AtlUnadvise(browser_, DIID_DWebBrowserEvents2, advice_);
    }
    browser_.Release();
    IObjectWithSiteImpl<FrameBho>::SetSite(NULL);
    if (m_hWnd)
    {
        StopDownloadWatch(m_hWnd);
        DestroyWindow();
    }
}

void FrameBho::Invalidate()
{
    // Leave the shared ticket available while LCIE switches tab processes.
    {
        CComCritSecLock<CComAutoCriticalSection> lock(sitesLock);
        g_inProcessTickets.erase(m_hWnd);
    }
    bootstrapTicket_.clear();
    control_ = NULL;
    hostDocument_.Release();
    ticket_.clear();
    external_.clear();
    downloadBypass_.clear();

}

HRESULT FrameBho::QueryTabBrowser(IOleClientSite* client, IWebBrowser2** browser)
{
    if (!browser) return E_POINTER;
    *browser = NULL;
    if (!client) return E_INVALIDARG;
    CComQIPtr<IServiceProvider> services(client);
    HRESULT hr = services ? services->QueryService(SID_SWebBrowserApp, IID_IWebBrowser2,
        reinterpret_cast<void**>(browser)) : E_NOINTERFACE;
    if (SUCCEEDED(hr) && *browser) return hr;

    // Some MSHTML client sites provide the service on the document container.
    CComPtr<IOleContainer> container;
    if (FAILED(client->GetContainer(&container)) || !container) return hr;
    CComQIPtr<IServiceProvider> documentServices(container);
    return documentServices ? documentServices->QueryService(SID_SWebBrowserApp,
        IID_IWebBrowser2, reinterpret_cast<void**>(browser)) : hr;
}

FrameBho* FrameBho::AttachTabBrowser(IOleClientSite* client, IWebBrowser2* browser,
    const Wide& key, CComPtr<IObjectWithSite>& owner)
{
    if (!client || !browser) return NULL;
    CComPtr<IOleContainer> container;
    client->GetContainer(&container);
    CComQIPtr<IHTMLDocument2> document(container);
    const Wide location = BrowserLocation(browser);
    if (!IsHostDocument(document) && HostTicket(location).empty()) return NULL;

    // Service identity selects the tab. A ticket is only a host identifier
    // here and does not have to be present in either ticket store.
    std::vector<CComPtr<IObjectWithSite> > candidates;
    {
        CComCritSecLock<CComAutoCriticalSection> lock(sitesLock);
        for (size_t i = 0; i < sites.size(); ++i)
            if (GetWindowThreadProcessId(sites[i]->m_hWnd, NULL) == GetCurrentThreadId())
                candidates.push_back(CComPtr<IObjectWithSite>(sites[i]));
    }
    for (size_t i = 0; i < candidates.size(); ++i)
    {
        FrameBho* candidate = static_cast<FrameBho*>(candidates[i].p);
        if (!candidate->control_ && SameObject(candidate->browser_, browser))
        {
            candidate->hostDocument_ = document;
            candidate->ticket_ = key;
            owner = candidates[i];
            return candidate;
        }
    }

    CComObject<FrameBho>* created = NULL;
    if (FAILED(CComObject<FrameBho>::CreateInstance(&created))) return NULL;
    owner = static_cast<IObjectWithSite*>(created);
    if (FAILED(created->SetSite(browser)) || !created->browser_)
    {
        owner.Release();
        return NULL;
    }
    created->attachedForControl_ = true;
    created->hostDocument_ = document;
    created->ticket_ = key;
    return created;
}

FrameBho* FrameBho::AttachDocObjectBrowser(IWebBrowser2* browser, CComPtr<IObjectWithSite>& owner)
{
    if (!browser) return NULL;
    std::vector<CComPtr<IObjectWithSite> > candidates;
    {
        CComCritSecLock<CComAutoCriticalSection> lock(sitesLock);
        for (size_t i = 0; i < sites.size(); ++i)
            if (GetWindowThreadProcessId(sites[i]->m_hWnd, NULL) == GetCurrentThreadId())
                candidates.push_back(CComPtr<IObjectWithSite>(sites[i]));
    }
    for (size_t i = 0; i < candidates.size(); ++i)
    {
        FrameBho* candidate = static_cast<FrameBho*>(candidates[i].p);
        if (SameObject(candidate->browser_, browser))
        {
            owner = candidates[i];
            return candidate;
        }
    }
    CComObject<FrameBho>* created = NULL;
    if (FAILED(CComObject<FrameBho>::CreateInstance(&created))) return NULL;
    owner = static_cast<IObjectWithSite*>(created);
    if (FAILED(created->SetSite(browser)) || !created->browser_)
    {
        owner.Release();
        return NULL;
    }
    created->attachedForControl_ = true;
    return created;
}

FrameBho* FrameBho::Claim(IOleClientSite* client, const Wide& suppliedKey, const Wide& suppliedUrl,
    CComPtr<IObjectWithSite>& owner, Wide& target, Wide& ticket)
{
    if (!client || !IsTicketId(suppliedKey)) return NULL;
    std::vector<CComPtr<IObjectWithSite> > candidates;
    {
        CComCritSecLock<CComAutoCriticalSection> lock(sitesLock);
        for (size_t i = 0; i < sites.size(); ++i)
            if (GetWindowThreadProcessId(sites[i]->m_hWnd, NULL) == GetCurrentThreadId())
                candidates.push_back(CComPtr<IObjectWithSite>(sites[i]));
    }

    // The issuing tab already authenticated the exact key and URL before the DOM
    // write. This path does not query the document or wait for the shared store.
    for (size_t i = 0; i < candidates.size(); ++i)
    {
        FrameBho* bho = static_cast<FrameBho*>(candidates[i].p);
        if (!bho->browser_ || suppliedUrl.empty()) continue;
        bool shared;
        {
            CComCritSecLock<CComAutoCriticalSection> lock(sitesLock);
            const PendingTickets::iterator pending = g_inProcessTickets.find(bho->m_hWnd);
            if (pending == g_inProcessTickets.end() || !pending->second.prepared ||
                pending->second.key != suppliedKey || pending->second.url != suppliedUrl ||
                GetTickCount() - pending->second.issued >= kTicketLifetime) continue;
            shared = pending->second.shared;
            g_inProcessTickets.erase(pending);
        }
        if (shared)
        {
            bho->retiredTickets_.push_back(suppliedKey);
            bho->PostMessage(WM_APP + 34);
        }
        bho->ticket_ = suppliedKey;
        bho->hostDocument_.Release();

        owner = candidates[i];
        target = suppliedUrl;
        ticket = suppliedKey;
        Trace(L"ActiveX bound TargetUrl directly from the issuing tab");
        return bho;
    }

    CComPtr<IOleContainer> container;
    client->GetContainer(&container);
    CComQIPtr<IHTMLDocument2> document(container);
    FrameBho* selected = NULL;
    for (size_t i = 0; i < candidates.size(); ++i)
    {
        FrameBho* bho = static_cast<FrameBho*>(candidates[i].p);
        CComPtr<IWebBrowser2> browser = bho->browser_;
        if (!browser || bho->control_ ||
            std::find(bho->retiredTickets_.begin(), bho->retiredTickets_.end(), suppliedKey) !=
                bho->retiredTickets_.end()) continue;
        if (suppliedKey == bho->ticket_ &&
            (bho->writingHost_ || SameObject(document, bho->hostDocument_)))
        {
            selected = bho;
            owner = candidates[i];
            break;
        }
        if (MatchesActiveDocument(browser, document) && IsHostDocument(document))
        {
            const Wide locationKey = HostTicket(BrowserLocation(browser));
            if (locationKey.empty() || locationKey == suppliedKey)
            {
                selected = bho;
                owner = candidates[i];
                break;
            }
        }
    }

    CComPtr<IWebBrowser2> receivingBrowser;
    if (!selected)
    {
        // The receiving LCIE tab can activate the object before its own BHO attaches.
        CComQIPtr<IServiceProvider> services(client);
        if (!services || !IsHostDocument(document)) return NULL;
        HRESULT hr = services->QueryService(SID_SWebBrowserApp, IID_IWebBrowser2,
            reinterpret_cast<void**>(&receivingBrowser));
        if (FAILED(hr) || !receivingBrowser || !MatchesActiveDocument(receivingBrowser, document))
            return NULL;
        const Wide locationKey = HostTicket(BrowserLocation(receivingBrowser));
        if (!locationKey.empty() && locationKey != suppliedKey) return NULL;
        TicketStore available;
        if (locationKey != suppliedKey && !available.Contains(suppliedKey)) return NULL;
        CComObject<FrameBho>* created = NULL;
        if (FAILED(CComObject<FrameBho>::CreateInstance(&created))) return NULL;
        owner = static_cast<IObjectWithSite*>(created);
        if (FAILED(created->SetSite(receivingBrowser)) || !created->browser_)
        {
            owner.Release();
            return NULL;
        }
        created->attachedForControl_ = true;
        selected = created;
    }

    Wide destination;
    if ((!suppliedUrl.empty() &&
         (!selected->tickets_.Peek(suppliedKey, destination) || suppliedUrl != destination)) ||
        !selected->tickets_.Consume(suppliedKey, destination) || !IsFrameUrl(destination) ||
        (!suppliedUrl.empty() && suppliedUrl != destination))
    {
        const bool sameHost = suppliedKey == selected->ticket_ &&
            SameObject(document, selected->hostDocument_);
        const bool matchingLocation =
            HostTicket(BrowserLocation(selected->browser_)) == suppliedKey;
        if (IsFrameUrl(suppliedUrl) && IsHostDocument(document) &&
            MatchesActiveDocument(selected->browser_, document) && (sameHost || matchingLocation))
        {
            selected->ticket_ = suppliedKey;
            selected->hostDocument_ = document;

            target = suppliedUrl;
            ticket = suppliedKey;
            Trace(L"ActiveX attached native IE services using the active host document");
            return selected;
        }
        Trace(L"ActiveX shared ticket was missing, expired, or had a different TargetUrl", ERROR_NOT_FOUND);
        if (selected->attachedForControl_) selected->Detach();
        owner.Release();
        return NULL;
    }
    {
        CComCritSecLock<CComAutoCriticalSection> lock(sitesLock);
        g_inProcessTickets.erase(selected->m_hWnd);
    }
    selected->hostDocument_.Release();
    selected->ticket_ = suppliedKey;

    target.swap(destination);
    ticket = suppliedKey;
    Trace(L"ActiveX claimed navigation from the shared TicketId");
    return selected;
}

STDMETHODIMP FrameBho::GetTypeInfoCount(UINT* count)
{
    if (!count) return E_POINTER;
    *count = 0;
    return S_OK;
}
STDMETHODIMP FrameBho::GetTypeInfo(UINT, LCID, ITypeInfo**) { return E_NOTIMPL; }
STDMETHODIMP FrameBho::GetIDsOfNames(REFIID, LPOLESTR*, UINT, LCID, DISPID*)
{
    return DISP_E_UNKNOWNNAME;
}

STDMETHODIMP FrameBho::Invoke(DISPID id, REFIID iid, LCID, WORD, DISPPARAMS* args,
    VARIANT*, EXCEPINFO*, UINT*)
{
    if (!InlineIsEqualGUID(iid, IID_NULL))
        return DISP_E_UNKNOWNINTERFACE;
    if (!args || !browser_)
        return S_OK;
    CComPtr<IObjectWithSite> keepAlive(this);
    if (id == DISPID_ONQUIT)
        CloseShellForSite(m_hWnd);
    else if (id == DISPID_BEFORENAVIGATE2)
        BeforeNavigate(*args);
    else if ((id == DISPID_DOCUMENTCOMPLETE || id == DISPID_NAVIGATECOMPLETE2) && args->cArgs == 2 &&
             args->rgvarg[1].vt == VT_DISPATCH && SameObject(args->rgvarg[1].pdispVal, browser_))
    {
        const Wide url = StringArg(args->rgvarg[0]);
        if (IsPendingDownload(downloadBypass_, url) || IsAddressNotification(control_, url))
            return S_OK;
        if (id == DISPID_DOCUMENTCOMPLETE)
        {
            Trace(L"BHO DocumentComplete top-level", 0, url);
            const DWORD serial = SiteNavigationId(m_hWnd);
            if (serial && pending_ != Embed)
            {
                CComPtr<IWebBrowser2> browser(browser_);
                const Wide location = BrowserLocation(browser);
                CComPtr<IDispatch> doc;
                const HRESULT hr = browser->get_Document(&doc);
                CComQIPtr<IModernIEFrame> jade(doc);
                CComQIPtr<IHTMLDocument2> html(doc);
                // Browser getters can pump a newer BeforeNavigate2.
                if (browser_ != browser.p || SiteNavigationId(m_hWnd) != serial)
                    return S_OK;
                if (UrlsEquivalentIgnoringFragment(location, url))
                {
                    const bool eligible = CanRecoverNavigation(m_hWnd);
                    if (jade)
                        Trace(L"BHO verified Jade DocObject", 0, url);
                    else if (eligible)
                        Trace(html ? L"BHO eligible top-level bind completed in Trident" :
                            L"BHO eligible top-level bind has no recognized document", hr, url);

                    lastFlaggedUrl_.clear();
                    fallbackInFlight_.clear();
                    bool native = false;
                    for (const Wide& bypass : nativeUrls_)
                        if (UrlsEquivalentIgnoringFragment(bypass, location)) native = true;
                    if (eligible && !jade && html && !native && IsFrameUrl(location) &&
                        pending_ == None && ReserveRecovery(m_hWnd, location))
                    {
                        // Bypass the HTML bind entirely. Keep the tab pinned
                        // until the replacement completes or is superseded.
                        fallbackInFlight_ = location;
                        Queue(Embed, L"modernie:" + location);
                        Trace(L"BHO queued single DocObject recovery", 0, location);
                        return S_OK;
                    }
                    CompleteSiteNavigation(m_hWnd, jade.p != NULL);
                }
            }
            if (!tlsTarget_.empty() && SameResource(url, warningPage_))
                PostMessage(WM_APP + 31, 1, 0);
        }
        // IE can report its canceled document URL in the event even when
        // the top-level location has already switched to our ticket URL.
        if (!HostTicket(url).empty() || _wcsicmp(url.c_str(), L"about:blank") == 0 ||
            !HostTicket(BrowserLocation(browser_)).empty())
            PostMessage(WM_APP + 33);
    }
    else if (id == DISPID_NAVIGATEERROR && args->cArgs == 5 &&
             args->rgvarg[4].vt == VT_DISPATCH && SameObject(args->rgvarg[4].pdispVal, browser_))
    {
        const Wide url = StringArg(args->rgvarg[3]);
        CComVariant status;
        HRESULT hr = VariantCopyInd(&status, &args->rgvarg[1]);
        if (SUCCEEDED(hr)) hr = status.ChangeType(VT_I4);
        const LONG code = FAILED(hr) ? hr : status.lVal;
        Trace(L"BHO NavigateError top-level", code, url);

        const bool bootstrap = _wcsicmp(url.c_str(), L"about:blank") == 0;
        VARIANT_BOOL* cancelFlag = NULL;
        if (args->rgvarg[0].vt == (VT_BYREF | VT_BOOL))
            cancelFlag = args->rgvarg[0].pboolVal;
        else if (args->rgvarg[0].vt == (VT_BYREF | VT_VARIANT) && args->rgvarg[0].pvarVal &&
                 args->rgvarg[0].pvarVal->vt == (VT_BYREF | VT_BOOL))
            cancelFlag = args->rgvarg[0].pvarVal->pboolVal;
        if (IsPendingDownload(downloadBypass_, url))
        {
            // A cancelled or failed attachment must not commit an IE error page.
            if (cancelFlag) *cancelFlag = VARIANT_TRUE;
            downloadBypass_.clear();
            return S_OK;
        }

        const bool current = UrlsEquivalentIgnoringFragment(url, lastFlaggedUrl_) ||
            SwitchedNavigation(m_hWnd, url);
        if (!bootstrap && current && IsFrameUrl(url) && HasPrefix(url, L"https://") &&
            !lastFlaggedUrl_.empty() && GetTickCount() - lastFlaggedTime_ < 15000 && cancelFlag)
        {
            bool isNativeBypass = false;
            for (size_t i = 0; i < nativeUrls_.size(); ++i)
                if (UrlCompareW(url.c_str(), nativeUrls_[i].c_str(), TRUE) == 0)
                    isNativeBypass = true;
            if (!isNativeBypass)
            {
                *cancelFlag = VARIANT_TRUE;
                lastFlaggedUrl_.clear();
                SetSiteNavigation(m_hWnd, true);
                Trace(L"BHO NavigateError cancelled; queuing modernie: TLS fallback", code, url);
                pending_ = Embed;
                pendingUrl_ = L"modernie:" + url;
                if (!m_hWnd) Create(HWND_MESSAGE, NULL, NULL, WS_POPUP);
                if (!SetTimer(1, 50, NULL)) PostMessage(WM_APP + 31);
                return S_OK;
            }
        }
        if (current || HasPrefix(url, L"modernie:"))
        {
            SetSiteNavigation(m_hWnd, false);
            lastFlaggedUrl_.clear();
            fallbackInFlight_.clear();
        }
        HostNavigationFailed(bootstrap ? bootstrapTicket_ : HostTicket(url));
    }
    return S_OK;
}

void FrameBho::BeforeNavigate(DISPPARAMS& args)
{
    if (args.cArgs != 7 || args.rgvarg[6].vt != VT_DISPATCH ||
        !SameObject(args.rgvarg[6].pdispVal, browser_) ||
        args.rgvarg[0].vt != (VT_BYREF | VT_BOOL) || !args.rgvarg[0].pboolVal ||
        *args.rgvarg[0].pboolVal == VARIANT_TRUE)
        return;

    const Wide url = StringArg(args.rgvarg[5]);
    if (!downloadBypass_.empty() && GetTickCount() - downloadStarted_ >= kTicketLifetime)
        downloadBypass_.clear();
    if (IsPendingDownload(downloadBypass_, url) && !HasPostData(args.rgvarg[2]))
        return; // Let URLMON bind the attachment without resetting the active document.
    if (IsExternalHandOff(url)) return; // Another program opens it. The page stays.
    if (IsAddressNotification(control_, url) && !HasPostData(args.rgvarg[2]))
    {
        Trace(L"BHO BeforeNavigate2 jade notification", 0, url);
        return; // Notification of an internal jump, not a URLMON bind.
    }
#if !defined(BUILD_LEGACY_X64) && !defined(BUILD_LEGACY_IE6)
    // IE10/11 can start restoring the native New Tab before it dispatches
    // an MSHTML Back command. Leave native history alone at Vega's boundary.
    if (control_ && !_wcsicmp(url.c_str(), L"about:tabs") && !HasPostData(args.rgvarg[2]) &&
        JadeOS().modern() && IeHostMajorVersion() >= 10)
    {
        CComPtr<IOleCommandTarget> view(static_cast<IOleCommandTarget*>(control_));
        if (view->Exec(&CGID_MSHTML, IDM_GOBACKWARD, 0, NULL, NULL) == S_OK)
        {
            *args.rgvarg[0].pboolVal = VARIANT_TRUE;
            return;
        }
    }
#endif
    const Wide recoveryUrl = fallbackInFlight_;
    if (!recoveryUrl.empty() && !HasPrefix(url, L"modernie:") &&
        UrlsEquivalentIgnoringFragment(url, recoveryUrl))
    {
        *args.rgvarg[0].pboolVal = VARIANT_TRUE;
        Trace(L"BHO BeforeNavigate2 kept redirect recovery", 0, url);
        return;
    }
    Trace(L"BHO BeforeNavigate2 top-level", 0, url);
    SetSiteNavigation(m_hWnd, false);
    lastFlaggedUrl_.clear();
    fallbackInFlight_.clear();
    if (pending_ == Embed)
    {
        KillTimer(1);
        pending_ = None;
        pendingUrl_.clear();
    }
    if (((writingHost_ || hostDocument_ || !bootstrapTicket_.empty()) &&
         _wcsicmp(url.c_str(), L"about:blank") == 0) ||
        (writingHost_ && SameResource(url, L"res://ieframe.dll/navcancl.htm")))
    {
        Trace(L"BHO BeforeNavigate2 allowed initial blank document", 0, url);
        return;
    }
    const Wide hostKey = HostTicket(url);
    if (!hostKey.empty())
    {
        // The receiving LCIE tab may see the redirect before it knows the ticket.
        if (hostKey != ticket_)
        {
            pending_ = None;
            Invalidate();
        }
        Trace(L"BHO BeforeNavigate2 allowed about:blank host navigation", 0, url);
        return;
    }
    if (!warningPage_.empty() && !SameResource(url, warningPage_))
    {
        warningPage_.clear();
        tlsTarget_.clear();
    }
    if (pending_ != None)
        pending_ = None;

    if (IsWebUrl(url))
        for (size_t i = 0; i < nativeUrls_.size(); ++i)
            if (UrlCompareW(url.c_str(), nativeUrls_[i].c_str(), TRUE) == 0)
            {
                Invalidate();
                Trace(L"BHO BeforeNavigate2 skipped Trident bypass", 0, url);
                return;
            }

    if (IsLegacyUpdateUrl(url))
    {
        // Hardcoded permanent native Trident bypass for *.legacyupdate.net domain in Bho.cpp.
        // Prevents ModernIEFrame DocObject activation for Windows Update ActiveX controls.
        Trace(L"BHO BeforeNavigate2 hardcoded native Trident bypass for legacyupdate.net", 0, url);
        return;
    }
    if (HasPrefix(url, L"modernie:") && IsFrameUrl(StripFrameScheme(url)))
    {
        SetSiteNavigation(m_hWnd, true);
        Trace(L"BHO BeforeNavigate2 allowed modernie: DocObject bind", 0, url);
        return;
    }
    if (HasPrefix(url, L"trident:") && IsWebUrl(url.substr(8)))
    {
        *args.rgvarg[0].pboolVal = VARIANT_TRUE;
        Invalidate();
        Trace(L"BHO BeforeNavigate2 accepted explicit Trident navigation", 0, url);
        Queue(Native, url.substr(8));
    }
    else if (!IsFrameUrl(url))
    {
        Invalidate();
        Trace(L"BHO BeforeNavigate2 skipped unsupported URL", 0, url);
    }
    else if (HasPostData(args.rgvarg[2]))
    {
        Invalidate();
        Trace(L"BHO BeforeNavigate2 skipped POST data", 0, url);
    }
    else
    {
#ifndef BUILD_LEGACY_IE6
        long flags = 0;
        const VARIANT& flagArg = args.rgvarg[4];
        if (flagArg.vt == (VT_BYREF | VT_VARIANT) && flagArg.pvarVal)
        {
            const VARIANT& value = *flagArg.pvarVal;
            if (value.vt == VT_I4) flags = value.lVal;
            else if (value.vt == VT_UI4) flags = static_cast<long>(value.ulVal);
        }
        else if (flagArg.vt == VT_I4) flags = flagArg.lVal;
        else if (flagArg.vt == VT_UI4) flags = static_cast<long>(flagArg.ulVal);
        else if (flagArg.vt == (VT_BYREF | VT_I4) && flagArg.plVal) flags = *flagArg.plVal;
        const bool hyperlink = (flags & navHyperlink) != 0;
        bool inProgress = false;
        const int direction = JadeHistoryDirection(control_, url, hyperlink, &inProgress);
        if (inProgress || (direction && !hyperlink))
        {
            // Path A: LoadHistory (or GO_BACK/GO_FORWARD) already started this
            // travel — cancel URLMON without recursing or queueing modernie:.
            // Path B: IE fired BeforeNavigate2 without calling LoadHistory
            // first — dispatch TRAVEL_ID via SetTravelTarget and cancel URLMON.
            const bool dispatched = JadeTravelToHistoryUrl(control_, url);
            if (inProgress || dispatched)
            {
                *args.rgvarg[0].pboolVal = VARIANT_TRUE;
                Trace(inProgress ? L"BHO BeforeNavigate2 cancelled URLMON for active TravelLog traversal" :
                    (direction < 0 ? L"BHO BeforeNavigate2 dispatched Back via SetTravelTarget" :
                        L"BHO BeforeNavigate2 dispatched Forward via SetTravelTarget"), 0, url);
                return;
            }
        }
        // Cache hits can skip the MIME filter. Cancel only after the STA
        // accepted the replacement, never call Navigate2 on this event stack.
        if (m_hWnd && pending_ == None && IsWebUrl(url))
        {
            Trace(hyperlink ? L"BHO BeforeNavigate2 hyperlink" :
                L"BHO BeforeNavigate2 address bar", 0, url);
            SetSiteNavigation(m_hWnd, true);
            Queue(Embed, L"modernie:" + url);
            if (pending_ == Embed)
            {
                *args.rgvarg[0].pboolVal = VARIANT_TRUE;
                return;
            }
        }
#endif
        lastFlaggedUrl_ = url;
        lastFlaggedTime_ = GetTickCount();
        const DWORD threadId = GetCurrentThreadId();
        if (m_hWnd)
        {
            CComCritSecLock<CComAutoCriticalSection> lock(sitesLock);
            flaggedNavigationWindows[threadId] = m_hWnd;
        }
        FlagNavigationForFilter(threadId, url);
        Trace(L"BHO BeforeNavigate2 flagged top-level URL for MimeFilter", 0, url);
    }
}

void FrameBho::Queue(Action action, const Wide& url)
{
    pending_ = action;
    pendingUrl_ = url;
    if (!PostMessage(WM_APP + 31))
    {
        pending_ = None;
        if (action == Embed) SetSiteNavigation(m_hWnd, false);
    }
}

LRESULT FrameBho::RunNavigation(UINT, WPARAM prompt, LPARAM, BOOL&)
{
    CComPtr<IObjectWithSite> keepAlive(this);
    CComPtr<IWebBrowser2> browser = browser_;
    if (!browser)
        return 0;

#ifndef BUILD_LEGACY_IE6
    if (prompt == 2)
    {
        // A newly advised BHO can miss the first event on a warm tab.
        if (control_ || pending_ != None || HasObservedNavigation(m_hWnd)) return 0;
        const Wide location = BrowserLocation(browser);
        CComPtr<IDispatch> doc;
        browser->get_Document(&doc);
        CComQIPtr<IModernIEFrame> jade(doc);
        if (!jade && !control_ && browser_ == browser.p && pending_ == None &&
            !HasObservedNavigation(m_hWnd) && IsWebUrl(location) && IsFrameUrl(location) &&
            !IsNativeDownloadUrl(location))
        {
            SetSiteNavigation(m_hWnd, true);
            Queue(Embed, L"modernie:" + location);
        }
        return 0;
    }
#endif
    if (prompt)
    {
        SHANDLE_PTR handle = 0;
        browser->get_HWND(&handle);
        const Wide url = tlsTarget_;
        tlsTarget_.clear();
        warningPage_.clear();
        if (!url.empty() && ::MessageBoxW(reinterpret_cast<HWND>(handle), JadeUiText(L"Try this address in Internet Explorer? Internet Explorer will apply its own certificate and TLS checks.").c_str(),
              L"Jade", MB_YESNO | MB_DEFBUTTON2 | MB_ICONWARNING) == IDYES && browser_)
            Queue(Native, url);
        return 0;
    }

    const Action action = pending_;
    Wide url;
    url.swap(pendingUrl_);
    pending_ = None;
    switch (action)
    {
    case Embed:
    {
        if (!HasPrefix(url, L"modernie:") || !IsFrameUrl(url.substr(9))) break;
        const DWORD serial = SiteNavigationId(m_hWnd);
        if (!serial) break;
        const bool recovery = !fallbackInFlight_.empty();
        if (recovery)
        {
            const Wide expected = fallbackInFlight_;
            CComPtr<IDispatch> doc;
            browser->get_Document(&doc);
            CComQIPtr<IModernIEFrame> jade(doc);
            CComQIPtr<IHTMLDocument2> html(doc);
            const Wide location = BrowserLocation(browser);
            VARIANT_BOOL busy = VARIANT_FALSE;
            browser->get_Busy(&busy);
            if (browser_ != browser.p || SiteNavigationId(m_hWnd) != serial || pending_ != None)
                break;
            if (html && !jade && IsFrameUrl(location) &&
                UrlsEquivalentIgnoringFragment(location, expected))
            {
                if (busy == VARIANT_TRUE || IsDocObjectBindActive())
                {
                    if (SetTimer(1, 100, NULL))
                    {
                        pending_ = Embed;
                        pendingUrl_ = url;
                        break;
                    }
                    Trace(L"BHO could not defer recovery", GetLastError(), location);
                    SetSiteNavigation(m_hWnd, false);
                    fallbackInFlight_.clear();
                    break;
                }
            }
            else
            {
                SetSiteNavigation(m_hWnd, false);
                fallbackInFlight_.clear();
                break;
            }
        }
        // Never flag the fallback for the HTML filter, even if it fails.
        SetSiteNavigation(m_hWnd, true);
        fallbackInFlight_.clear();
        const HRESULT hr = Navigate(browser, url, navNoHistory);
        Trace(recovery ? L"BHO DocObject recovery" : L"BHO direct DocObject bind", hr, url);
        if (FAILED(hr) && lastFlaggedUrl_.empty()) SetSiteNavigation(m_hWnd, false);
        break;
    }
    case Native:
        if (IsWebUrl(url))
        {
            if (nativeUrls_.size() == 64) nativeUrls_.erase(nativeUrls_.begin());
            nativeUrls_.push_back(url);
            if (FAILED(Navigate(browser, url)) && !nativeUrls_.empty() && nativeUrls_.back() == url)
                nativeUrls_.pop_back();
        }
        break;
    case ErrorPage:
        Navigate(browser, url, navNoHistory);
        break;
    default:
        break;
    }
    return 0;
}

void FrameBho::RedirectHost(IWebBrowser2* browser, const Wide& destination, const Wide& key)
{
    const HRESULT hr = Navigate(browser, destination);
    Trace(L"BHO Navigate2 about:blank host", hr, destination);
    if (FAILED(hr))
        HostNavigationFailed(key);
    else
        PostMessage(WM_APP + 33);
}

void FrameBho::HostNavigationFailed(const Wide& key)
{
    Wide native;
    if (key.empty()) return;
    if (PendingTarget(m_hWnd, key, native))
        tickets_.Remove(key);
    else if (!tickets_.Consume(key, native))
        return;
    Invalidate();
    if (IsWebUrl(native)) Queue(Native, native);
}

LRESULT FrameBho::InjectHost(UINT, WPARAM, LPARAM, BOOL&)
{
    CComPtr<IObjectWithSite> keepAlive(this);
    CComPtr<IWebBrowser2> browser = browser_;
    if (!browser || hostDocument_ || control_) return 0;
    const Wide location = BrowserLocation(browser);
    const bool bootstrap = !bootstrapTicket_.empty() && _wcsicmp(location.c_str(), L"about:blank") == 0;
    const Wide key = bootstrap ? bootstrapTicket_ : HostTicket(location);
    Wide target;
    if (key.empty() || (!PendingTarget(m_hWnd, key, target) && !tickets_.Peek(key, target)))
        return 0;
    READYSTATE ready = READYSTATE_UNINITIALIZED;
    if (FAILED(browser->get_ReadyState(&ready)) || ready != READYSTATE_COMPLETE) return 0;
    if (bootstrap)
    {
        bootstrapTicket_.clear();
        RedirectHost(browser, kHostUrlPrefix + key, key);
        return 0;
    }

    CComPtr<IDispatch> dispatch;
    HRESULT hr = browser->get_Document(&dispatch);
    CComQIPtr<IHTMLDocument2> document(dispatch);
    CComBSTR documentUrl;
    if (SUCCEEDED(hr)) hr = document ? document->get_URL(&documentUrl) : E_NOINTERFACE;
    if (FAILED(hr) || !documentUrl)
    {
        Trace(L"BHO could not obtain the blank MSHTML document", FAILED(hr) ? hr : E_FAIL, location);
        HostNavigationFailed(key);
        return 0;
    }
    const Wide actual(documentUrl, documentUrl.Length());
    const bool canceledDocument = SameResource(actual, L"res://ieframe.dll/navcancl.htm");
    if (!canceledDocument && _wcsicmp(actual.c_str(), L"about:blank") != 0 && HostTicket(actual) != key)
    {
        Trace(L"BHO host injection waiting for the blank document", 0, actual);
        return 0;
    }

    // Publish the window association before open() can reset the location or activate the control.
    {
        CComCritSecLock<CComAutoCriticalSection> lock(sitesLock);
        const PendingTickets::iterator pending = g_inProcessTickets.find(m_hWnd);
        if (pending != g_inProcessTickets.end() && pending->second.key == key)
            pending->second.prepared = true;
    }
    ticket_ = key;
    hostDocument_ = document;
    writingHost_ = true;
    if (canceledDocument)
        Trace(L"BHO replacing the IE canceled-navigation document", 0, actual);
    hr = WriteHostHtml(document, key, target, canceledDocument);
    writingHost_ = false;
    Trace(L"BHO blank document host injection completed", hr, location);
    if (FAILED(hr) && ticket_ == key)
        HostNavigationFailed(key);
    return 0;
}

LRESULT FrameBho::RetireSharedTickets(UINT, WPARAM, LPARAM, BOOL&)
{
    std::deque<Wide> retired;
    retired.swap(retiredTickets_);
    for (size_t i = 0; i < retired.size(); ++i)
        tickets_.Remove(retired[i]);
    return 0;
}

void FrameBho::PublishUrl(const Wide& ticket, const Wide& url)
{
    if (((!control_ && ticket.empty()) || ticket != ticket_) || !browser_ || !IsFrameUrl(url)) return;
    browser_->put_StatusText(CComBSTR(url.c_str()));
}

void ApplyDocumentTitle(IHTMLDocument2* document, const Wide& title)
{
    CComBSTR expected(title.empty() ? L"Jade" : title.c_str());
    CComBSTR actual;
    if (FAILED(document->get_title(&actual)) || !actual || title != static_cast<LPCWSTR>(actual))
        document->put_title(expected);

    CComQIPtr<IHTMLDocument3> document3(document);
    CComPtr<IHTMLElementCollection> titles;
    if (!document3 || FAILED(document3->getElementsByTagName(CComBSTR(L"title"), &titles)) || !titles)
        return;
    CComPtr<IDispatch> first;
    if (FAILED(titles->item(CComVariant(0L), CComVariant(), &first))) return;
    CComQIPtr<IHTMLElement> element(first);
    actual.Empty();
    if (element && (FAILED(element->get_innerText(&actual)) || !actual ||
        title != static_cast<LPCWSTR>(actual)))
        element->put_innerText(expected);
}

void FrameBho::PublishTitle(const Wide& ticket, const Wide& title)
{
    if (((!control_ && ticket.empty()) || ticket != ticket_) || !browser_) return;
    CComPtr<IDispatch> dispatch;
    browser_->get_Document(&dispatch);
    CComQIPtr<IHTMLDocument2> document(dispatch);
    if (document && IsHostDocument(document))
        ApplyDocumentTitle(document, title);
}

void FrameBho::QueueExternal(Action action, const Wide& url)
{
    if (external_.size() == 16) return;
    ExternalNavigation request = {action, url};
    external_.push_back(request);
    if (!PostMessage(WM_APP + 32))
        external_.pop_back();
}

// The host of an empty MSHTML document. It lends the document the services of
// IE's tab, so window.open() there is an ordinary pop-up of this tab. Only the
// question whether the pop-up is wanted is answered here, because the user has
// already allowed it in Jade's bar.
class ATL_NO_VTABLE PopupOpener :
    public CComObjectRootEx<CComSingleThreadModel>,
    public IOleClientSite,
    public IServiceProvider,
    public INewWindowManager
{
public:
    BEGIN_COM_MAP(PopupOpener)
        COM_INTERFACE_ENTRY(IOleClientSite)
        COM_INTERFACE_ENTRY(IServiceProvider)
        COM_INTERFACE_ENTRY(INewWindowManager)
    END_COM_MAP()

    static HRESULT Open(IWebBrowser2* browser, const Wide& features, const Wide& url)
    {
        CComObject<PopupOpener>* created = NULL;
        HRESULT hr = CComObject<PopupOpener>::CreateInstance(&created);
        if (FAILED(hr)) return hr;
        const CComPtr<IOleClientSite> site(created);
        created->tab_ = CComQIPtr<IServiceProvider>(browser);
        CComPtr<IHTMLDocument2> document;
        hr = document.CoCreateInstance(CLSID_HTMLDocument, NULL, CLSCTX_INPROC_SERVER);
        CComQIPtr<IOleObject> object(document);
        CComQIPtr<IPersistStreamInit> persist(document);
        if (SUCCEEDED(hr)) hr = object && persist ? object->SetClientSite(site) : E_NOINTERFACE;
        if (FAILED(hr)) return hr;
        hr = persist->InitNew();
        CComPtr<IHTMLWindow2> window, opened;
        if (SUCCEEDED(hr)) hr = document->get_parentWindow(&window);
        if (SUCCEEDED(hr))
            hr = window ? window->open(CComBSTR(url.c_str()), CComBSTR(L"_blank"),
                CComBSTR(features.c_str()), VARIANT_FALSE, &opened) : E_NOINTERFACE;
        opened.Release();
        window.Release();
        object->Close(OLECLOSE_NOSAVE);
        object->SetClientSite(NULL);
        // MSHTML reports success without a window when the pop-up is refused.
        return SUCCEEDED(hr) && !created->asked_ ? E_FAIL : hr;
    }

    STDMETHOD(QueryService)(REFGUID service, REFIID iid, void** out)
    {
        if (!out) return E_POINTER;
        *out = NULL;
        if (service == SID_SNewWindowManager) return QueryInterface(iid, out);
        return tab_ ? tab_->QueryService(service, iid, out) : E_NOINTERFACE;
    }
    STDMETHOD(EvaluateNewWindow)(LPCWSTR, LPCWSTR, LPCWSTR, LPCWSTR, BOOL, DWORD flags, DWORD)
    {
        Trace(L"Jade allowed the pop-up window", flags);
        asked_ = true;
        return S_OK;
    }

    STDMETHOD(SaveObject)() { return E_NOTIMPL; }
    STDMETHOD(GetMoniker)(DWORD, DWORD, IMoniker** moniker) { if (moniker) *moniker = NULL; return E_NOTIMPL; }
    STDMETHOD(GetContainer)(IOleContainer** container) { if (container) *container = NULL; return E_NOINTERFACE; }
    STDMETHOD(ShowObject)() { return S_OK; }
    STDMETHOD(OnShowWindow)(BOOL) { return S_OK; }
    STDMETHOD(RequestNewObjectLayout)() { return E_NOTIMPL; }

private:
    CComPtr<IServiceProvider> tab_;
    bool asked_ = false;
};
LRESULT FrameBho::DeliverExternal(UINT, WPARAM, LPARAM, BOOL&)
{
    CComPtr<IObjectWithSite> keepAlive(this);
    CComPtr<IWebBrowser2> browser = browser_;
    if (!browser || external_.empty()) return 0;
    const ExternalNavigation request = external_.front();
    external_.pop_front();
    if (!control_ && ticket_.empty()) return 0;
    if (request.action == NativeDownload)
    {
        if (!IsNativeDownloadUrl(request.url)) return 0;
#ifdef BUILD_LEGACY_IE6
        typedef HRESULT (WINAPI* FileDownload)(LPCWSTR);
        const wchar_t* modules[] = { L"shdocvw.dll", L"ieframe.dll" };
        for (const auto name : modules)
        {
            HMODULE module = GetModuleHandleW(name);
            const auto download = module ? reinterpret_cast<FileDownload>(
                GetProcAddress(module, "DoFileDownload")) : NULL;
            if (!download) continue;
            const HRESULT result = download(request.url.c_str());
            Trace(L"Jade handed response URL to IE", result);
            if (SUCCEEDED(result) || result == E_ABORT ||
                result == HRESULT_FROM_WIN32(ERROR_CANCELLED)) return 0;
            break;
        }
#endif
        std::unique_ptr<DownloadWatch> watch;
        const WORD version = IeHostMajorVersion();
        if (version == 7 || version == 8)
        {
            StopDownloadWatch(m_hWnd);
            SHANDLE_PTR handle = 0;
            wchar_t name[32] = {};
            if (SUCCEEDED(browser->get_HWND(&handle)) && handle)
            {
                HWND frame = reinterpret_cast<HWND>(handle);
                if (::GetForegroundWindow() == frame && ::GetClassNameW(frame, name, _countof(name)) &&
                    !_wcsicmp(name, L"IEFrame"))
                {
                    watch.reset(new (std::nothrow) DownloadWatch);
                    if (watch && watch->send)
                    {
                        watch->file = request.url.substr(request.url.rfind(L'/') + 1);
                        UrlUnescapeW(&watch->file[0], NULL, NULL, URL_UNESCAPE_INPLACE);
                        watch->file.resize(wcslen(watch->file.c_str()));
                        watch->InputChanged();
                        ::EnumWindows(DownloadWatch::Discover, reinterpret_cast<LPARAM>(watch.get()));
                        watch->frame = frame;
                    }
                    else watch.reset();
                }
            }
        }
        // Navigate on the originating tab, outside the bridge callback.
        downloadBypass_ = request.url;
        downloadStarted_ = GetTickCount();
        // Navigate may pump the modal dialog before it returns. The first
        // timer message can run only after we enter that handoff.
        const HWND site = m_hWnd;
        if (watch) ArmDownloadWatch(site, std::move(watch));
        const HRESULT hr = Navigate(browser, request.url, navNoHistory);
        if (FAILED(hr) && (version == 7 || version == 8) && site == m_hWnd && site)
            StopDownloadWatch(site);
        Trace(L"BHO dispatched native IE download", hr, request.url);
        if (FAILED(hr) && downloadBypass_ == request.url)
            downloadBypass_.clear();
        return 0;
    }
#ifdef BUILD_LEGACY_IE6
    Navigate(browser, request.url, navOpenInNewWindow);
#else
    const size_t features = request.url.find(L'\n');
    if (features != Wide::npos)
    {
        const Wide popup = request.url.substr(features + 1);
        const HRESULT opened = PopupOpener::Open(browser, request.url.substr(0, features), popup);
        Trace(L"BHO requested an IE pop-up window", opened, StripFrameScheme(popup));
        // The page waits in Vega, so an ordinary window can show it as well.
        if (FAILED(opened))
            Trace(L"BHO requested an IE window for the pop-up",
                Navigate(browser, popup, navOpenInNewWindow));
        return 0;
    }
    const HRESULT hr = Navigate(browser, request.url, navOpenInNewTab);
    Trace(L"BHO requested a native IE tab", hr, request.url);
    if (FAILED(hr)) Navigate(browser, request.url, navOpenInNewWindow);
#endif
    return 0;
}

void FrameBho::Download(const Wide& ticket, const Wide& url)
{
    if ((control_ || !ticket.empty()) && ticket == ticket_ && IsNativeDownloadUrl(url))
        QueueExternal(NativeDownload, url);
}

void FrameBho::NativeRetry(const Wide& ticket, const Wide& url)
{
    if ((control_ || !ticket.empty()) && ticket == ticket_ && IsWebUrl(url))
        Queue(Native, url);
}

void FrameBho::BindControl(FrameControl* control)
{
    control_ = control;
}

void FrameBho::UnbindControl(FrameControl* control)
{
    if (control_ && control_ != control) return;
    control_ = NULL;
    if (attachedForControl_)
    {
        attachedForControl_ = false;
        Detach();
    }
}

void FrameBho::PublishStatus(const Wide& ticket, const Wide& text)
{
    if ((control_ || !ticket.empty()) && ticket == ticket_ && browser_)
        browser_->put_StatusText(CComBSTR(text.c_str()));
}

void FrameBho::OpenPopup(const Wide& ticket, const Wide& url)
{
    // A pop-up window has its features before the address, on their own line.
    if ((control_ || !ticket.empty()) && ticket == ticket_ &&
        IsFrameUrl(StripFrameScheme(url.substr(url.find(L'\n') + 1))))
        QueueExternal(Popup, url);
}

void FrameBho::NetworkError(const Wide& ticket, const Wide& url, bool tls)
{
    if ((!control_ && ticket.empty()) || ticket != ticket_ || !IsWebUrl(url))
        return;
#ifdef BUILD_LEGACY_IE6
    const Wide page = tls ? L"res://shdoclc.dll/sslnavcancel.htm" : L"res://shdoclc.dll/dnserror.htm";
#else
    const Wide page = Wide(tls ? L"res://ieframe.dll/invalidcert.htm#" :
                                L"res://ieframe.dll/dnserror.htm#") + EscapeUrl(url);
#endif
    if (tls)
    {
        tlsTarget_ = url;
        warningPage_ = page;
    }
    // Explicitly leave the embedded document when IE accepts the resource navigation.
    Queue(ErrorPage, page);
}

LRESULT FrameBho::OnBhoTimer(UINT, WPARAM id, LPARAM, BOOL& handled)
{
    if (id == kDownloadTimer)
    {
        // Restoring a window can reenter IE and detach this site.
        CComPtr<IObjectWithSite> keepAlive(this);
        const HWND site = m_hWnd;
        std::unique_ptr<DownloadWatch> watch(static_cast<DownloadWatch*>(::RemovePropW(site, kDownloadWatch)));
        KillTimer(kDownloadTimer);
        if (watch && watch->Tick() && site == m_hWnd)
            ArmDownloadWatch(site, std::move(watch));
        return 0;
    }
    if (id == 1)
    {
        KillTimer(1);
        return RunNavigation(WM_APP + 31, 0, 0, handled);
    }
    handled = FALSE;
    return 0;
}
