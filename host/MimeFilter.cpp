#include "Frame.h"
#include <shlwapi.h>
#include <set>

extern void NoteDocObjectTeardown();
extern DWORD DocObjectTeardownCount();

namespace
{
    CComAutoCriticalSection g_filterLock;

    // A site HWND identifies a tab even when several tabs share an STA.
    // URLMON may call Start on another thread. Never call COM under this lock.
    struct FilterNavigation
    {
        DWORD serial = 0;
        DWORD threadId = 0;
        DWORD issued = 0;
        Wide requested;
        Wide redirected;
        Wide selected;
        const MimeFilter* filter = NULL; // Identity only, never dereferenced.
        bool switched = false;
        bool nativeResponse = false;
        bool jadeDocument = false;
        std::set<Wide> retried;
    };
    typedef std::map<HWND, FilterNavigation> Navigations;
    Navigations g_navigations;
    DWORD g_serial = 0;

    bool IsIeProcess()
    {
        static int cached = -1;
        if (cached != -1) return cached == 1;
        wchar_t path[MAX_PATH];
        const DWORD len = GetModuleFileNameW(NULL, path, MAX_PATH);
        if (!len || len >= MAX_PATH)
        {
            cached = 0;
            return false;
        }
        const wchar_t* file = wcsrchr(path, L'\\');
        // sidebar.exe hosts Desktop Gadgets; keep native Trident there.
        if (file && _wcsicmp(file + 1, L"sidebar.exe") == 0)
        {
            cached = 0;
            return false;
        }
        cached = (file && _wcsicmp(file + 1, L"iexplore.exe") == 0) ? 1 : 0;
        return cached == 1;
    }

    bool IsHttpsUpgrade(const Wide& requested, const Wide& url)
    {
        if (!HasPrefix(requested, L"http://") || !HasPrefix(url, L"https://")) return false;
        const Wide original = requested.substr(7, requested.find_first_of(L"?#", 7) - 7);
        const Wide finalUrl = url.substr(8, url.find_first_of(L"?#", 8) - 8);
        const size_t slash = original.find(L'/');
        const size_t finalSlash = finalUrl.find(L'/');
        return _wcsicmp(original.substr(0, slash).c_str(), finalUrl.substr(0, finalSlash).c_str()) == 0 &&
            (slash == Wide::npos ? L"/" : original.substr(slash)) ==
            (finalSlash == Wide::npos ? L"/" : finalUrl.substr(finalSlash));
    }

    bool SelectFilter(const Wide& url, bool confirmedRoot, DWORD* thread, const MimeFilter* filter,
        const Wide& rootUrl = Wide())
    {
        if (thread) *thread = 0;
        if (!IsIeProcess() || !IsFrameUrl(url)) return false;
        CComCritSecLock<CComAutoCriticalSection> lock(g_filterLock);
        FilterNavigation* match = NULL;
        int best = 0;
        for (auto& site : g_navigations)
        {
            FilterNavigation& nav = site.second;
            if (!nav.serial || nav.requested.empty() || nav.switched || nav.nativeResponse ||
                GetTickCount() - nav.issued >= 20000) continue;
            const bool local = nav.threadId == GetCurrentThreadId();
            const bool redirected = UrlsEquivalentIgnoringFragment(nav.redirected, url);
            if (!nav.selected.empty() && !redirected) continue;
            const bool originalRoot = UrlsEquivalentIgnoringFragment(nav.requested, rootUrl);
            if (!rootUrl.empty() && !confirmedRoot && !originalRoot) continue;
            const bool exact = UrlsEquivalentIgnoringFragment(nav.requested, url);
            // IE can install the HTML filter only after the 302. IE9 can
            // still report the original root; IE7/8 may omit the root.
            const bool upgrade = IsHttpsUpgrade(nav.requested, url) &&
                (local || originalRoot || confirmedRoot);
            if (!rootUrl.empty() && !confirmedRoot && !upgrade && !redirected) continue;
            const int rank = exact || redirected ? (local ? 5 : 4) :
                upgrade ? (local ? 3 : 2) : (local && confirmedRoot ? 1 : 0);
            if (rank == best) match = NULL; // Ambiguous across tabs.
            if (rank > best) { best = rank; match = &nav; }
        }
        if (!match) return false;
        match->selected = url;
        match->filter = filter;
        if (thread) *thread = match->threadId;
        return true;
    }

    enum FilterEvent { Redirect, SwitchType, Unlink, Cancel, NativeResponse };

    void UpdateFilter(const MimeFilter* filter, FilterEvent event, LPCWSTR target = NULL)
    {
        CComCritSecLock<CComAutoCriticalSection> lock(g_filterLock);
        for (auto& site : g_navigations)
        {
            FilterNavigation& nav = site.second;
            if (nav.filter != filter) continue;
            if (event == Redirect) nav.selected = nav.redirected = target;
            if (event == SwitchType) nav.switched = true;
            if (event == NativeResponse) nav.nativeResponse = true;
            if (event == Cancel || event == NativeResponse) nav.switched = false;
            if (event == Unlink || event == Cancel || event == NativeResponse) nav.filter = NULL;
        }
    }
}

bool HasObservedNavigation(HWND site)
{
    CComCritSecLock<CComAutoCriticalSection> lock(g_filterLock);
    return g_navigations.find(site) != g_navigations.end();
}

DWORD SiteNavigationId(HWND site)
{
    CComCritSecLock<CComAutoCriticalSection> lock(g_filterLock);
    const auto it = g_navigations.find(site);
    return it == g_navigations.end() ? 0 : it->second.serial;
}

bool SiteHasDocument(HWND site)
{
    CComCritSecLock<CComAutoCriticalSection> lock(g_filterLock);
    const auto it = g_navigations.find(site);
    return it != g_navigations.end() && (it->second.serial || it->second.jadeDocument);
}

void ForgetSiteNavigation(HWND site)
{
    CComCritSecLock<CComAutoCriticalSection> lock(g_filterLock);
    g_navigations.erase(site);
}

void SetSiteNavigation(HWND site, bool transitioning)
{
    if (!site) return;
    CComCritSecLock<CComAutoCriticalSection> lock(g_filterLock);
    FilterNavigation& nav = g_navigations[site];
    if (!++g_serial) ++g_serial;
    nav.serial = transitioning ? g_serial : 0;
    nav.jadeDocument = false;
    nav.requested.clear();
    nav.redirected.clear();
    nav.selected.clear();
    nav.filter = NULL;
    nav.switched = false;
    nav.nativeResponse = false;
}

void CompleteSiteNavigation(HWND site, bool jade)
{
    SetSiteNavigation(site, false);
    CComCritSecLock<CComAutoCriticalSection> lock(g_filterLock);
    // A verified document may still be waiting for its view to activate.
    // The next real navigation or Detach releases this hold.
    g_navigations[site].jadeDocument = jade;
}

bool SwitchedNavigation(HWND site, const Wide& url)
{
    CComCritSecLock<CComAutoCriticalSection> lock(g_filterLock);
    const auto it = g_navigations.find(site);
    return it != g_navigations.end() && it->second.switched &&
        UrlsEquivalentIgnoringFragment(it->second.selected, url);
}

bool CanRecoverNavigation(HWND site)
{
    CComCritSecLock<CComAutoCriticalSection> lock(g_filterLock);
    const auto it = g_navigations.find(site);
    return it != g_navigations.end() && it->second.serial &&
        !it->second.requested.empty() && !it->second.nativeResponse;
}

bool ReserveRecovery(HWND site, const Wide& url)
{
    CComCritSecLock<CComAutoCriticalSection> lock(g_filterLock);
    FilterNavigation& nav = g_navigations[site];
    // Fail closed on exhaustion. Never evict an entry and reopen a loop.
    const Wide key = url.substr(0, url.find(L'#'));
    if (!nav.serial || nav.retried.size() >= 256) return false;
    for (const Wide& previous : nav.retried)
        if (UrlsEquivalentIgnoringFragment(previous, key)) return false;
    return nav.retried.insert(key).second;
}

void FlagNavigationForFilter(DWORD threadId, const Wide& url)
{
    const HWND site = GetActiveBhoMessageWindow(threadId);
    if (!site || !IsFrameUrl(url)) return;
    SetSiteNavigation(site, true);
    CComCritSecLock<CComAutoCriticalSection> lock(g_filterLock);
    FilterNavigation& nav = g_navigations[site];
    nav.threadId = threadId;
    nav.issued = GetTickCount();
    nav.requested = url;
}

void ClearNavigationForFilter(DWORD threadId)
{
    SetSiteNavigation(GetActiveBhoMessageWindow(threadId), false);
}

bool ConsumeNavigationForFilter(const Wide& url, bool isRootDoc, DWORD* outThreadId)
{
    return SelectFilter(url, isRootDoc, outThreadId, NULL);
}

namespace
{
    enum ReportState
    {
        kNotReported = 0,
        kReporting = 1,
        kAborted = 2,
        kReportingStopped = 3
    };

    bool CanNotifySink(LONG& reported)
    {
        return InterlockedCompareExchange(&reported, kNotReported, kNotReported) < kAborted;
    }

    HRESULT ReportProgressToSink(IInternetProtocolSink* sink, ULONG status, LPCWSTR text)
    {
        Trace(L"URLMON downstream ReportProgress entered", status, text ? text : L"");
        const HRESULT hr = sink->ReportProgress(status, text);
        Trace(L"URLMON downstream ReportProgress returned", hr, text ? text : L"");
        return hr;
    }

    HRESULT ReportDataToSink(IInternetProtocolSink* sink, DWORD flags, ULONG progress, ULONG progressMax)
    {
        Trace(L"URLMON downstream ReportData entered", flags);
        const HRESULT hr = sink->ReportData(flags, progress, progressMax);
        Trace(L"URLMON downstream ReportData returned", hr);
        return hr;
    }

    HRESULT ReportResultToSink(IInternetProtocolSink* sink, HRESULT result, DWORD error, LPCWSTR text)
    {
        Trace(L"URLMON downstream ReportResult entered", result);
        const HRESULT hr = sink->ReportResult(result, error, text);
        Trace(L"URLMON downstream ReportResult returned", hr);
        return hr;
    }

    bool StopDocObjectReporting(HRESULT hr, DWORD teardownCount, bool terminated, LONG& reported,
        const wchar_t* after)
    {
        const wchar_t* reason = NULL;
        if (FAILED(hr))
            reason = L"sink notification failed";
        else if (DocObjectTeardownCount() != teardownCount)
            reason = L"SetClientSite(NULL) ran";
        else if (!terminated && CanNotifySink(reported))
            return false;
        else
            reason = terminated ? L"Terminate ran" : L"Abort ran";

        InterlockedExchange(&reported, kReportingStopped);
        Trace(after, hr, reason);
        return true;
    }

    HRESULT ReportDocObject(IInternetProtocolSink* sink, const CComPtr<IInternetProtocolSink>& activeSink,
        LONG& reported, const MimeFilter* filter = NULL)
    {
        const DWORD before = DocObjectTeardownCount();
        const wchar_t* type = L"application/x-modernie";
        const wchar_t* stopped = L"URLMON stopped DocObject notification";
        if (filter) UpdateFilter(filter, SwitchType);
        // Use the same document negotiation for HTTP(S) and modernie:.
        HRESULT hr = ReportProgressToSink(sink, BINDSTATUS_MIMETYPEAVAILABLE, type);
        if (StopDocObjectReporting(hr, before, !activeSink, reported, stopped)) return hr;
        hr = ReportProgressToSink(sink, BINDSTATUS_VERIFIEDMIMETYPEAVAILABLE, type);
        if (StopDocObjectReporting(hr, before, !activeSink, reported, stopped)) return hr;
        hr = ReportDataToSink(sink,
            BSCF_FIRSTDATANOTIFICATION | BSCF_LASTDATANOTIFICATION | BSCF_DATAFULLYAVAILABLE,
            0, 0);
        if (StopDocObjectReporting(hr, before, !activeSink, reported, stopped)) return hr;
        InterlockedExchange(&reported, kReportingStopped);
        return ReportResultToSink(sink, S_OK, 0, NULL);
    }
}

MimeFilter::MimeFilter() : intercepted_(false), reported_(kNotReported) {}

STDMETHODIMP MimeFilter::Start(LPCWSTR szUrl, IInternetProtocolSink* pOIProtSink,
    IInternetBindInfo* pOIBindInfo, DWORD, HANDLE_PTR dwReserved)
{
    UpdateFilter(this, Unlink);
    intercepted_ = false;
    InterlockedExchange(&reported_, kNotReported);
    downstreamSink_.Release();
    upstreamProtocol_.Release();

    if (!dwReserved || !pOIProtSink)
        return E_INVALIDARG;

    const PROTOCOLFILTERDATA* filterData = reinterpret_cast<const PROTOCOLFILTERDATA*>(dwReserved);
    if (filterData->cbSize < sizeof(PROTOCOLFILTERDATA) || !filterData->pProtocol)
        return E_INVALIDARG;

    downstreamSink_ = pOIProtSink;
    upstreamProtocol_ = filterData->pProtocol;

    Wide actualUrl;
    if (pOIBindInfo)
    {
        LPWSTR bindUrl = NULL;
        ULONG fetched = 0;
        if (SUCCEEDED(pOIBindInfo->GetBindString(BINDSTRING_URL, &bindUrl, 1, &fetched)) &&
            fetched > 0 && bindUrl)
        {
            actualUrl = bindUrl;
            CoTaskMemFree(bindUrl);
        }
    }
    if (actualUrl.empty() && szUrl && IsFrameUrl(szUrl))
        actualUrl = szUrl;

    bool confirmedRoot = false;
    Wide rootDocument;
#ifndef BUILD_LEGACY_X64
    // IE9 BINDSTRING_ROOTDOC_URL is 20. The XP SDK ends at 18.
    const ULONG rootDocumentUrl = 20;
    if (pOIBindInfo && !actualUrl.empty())
    {
        LPWSTR rootUrl = NULL;
        ULONG fetched = 0;
        if (SUCCEEDED(pOIBindInfo->GetBindString(rootDocumentUrl, &rootUrl, 1, &fetched)) &&
            fetched > 0 && rootUrl)
        {
            const bool known = *rootUrl != 0;
            if (known) rootDocument = rootUrl;
            confirmedRoot = known && UrlsEquivalentIgnoringFragment(rootUrl, actualUrl);
            CoTaskMemFree(rootUrl);
        }
    }
    if (IsHttpsUpgrade(actualUrl, rootDocument))
    {
        actualUrl = rootDocument;
        confirmedRoot = true;
    }
#endif

    if (IsLegacyUpdateUrl(actualUrl))
    {
        // Permanent native Trident bypass for *.legacyupdate.net (http and https).
        // Windows Update ActiveX controls must stay in Trident.
        Trace(L"MimeFilter skipped legacyupdate.net for native Trident", 0, actualUrl);
        return S_OK;
    }

    intercepted_ = SelectFilter(actualUrl, confirmedRoot, NULL, this, rootDocument);
    if (intercepted_)
    {
        wchar_t module[MAX_PATH] = {};
        const DWORD length = GetModuleFileNameW(_AtlBaseModule.GetModuleInstance(), module, _countof(module));
        if (length && length < _countof(module))
            Trace(L"MimeFilter HTTP document handler (0x0D/0x16, cache filename suppressed)", 0, module);
        Trace(L"MimeFilter switching text/html to application/x-modernie", 0, actualUrl);
    }
    return S_OK;
}

STDMETHODIMP MimeFilter::Continue(PROTOCOLDATA* pProtocolData)
{
    CComPtr<IInternetProtocol> upstream(upstreamProtocol_);
    return upstream ? upstream->Continue(pProtocolData) : E_FAIL;
}

STDMETHODIMP MimeFilter::Abort(HRESULT hrReason, DWORD dwOptions)
{
    CComPtr<IInternetProtocol> keepAlive(this);
    const LONG previous = InterlockedExchange(&reported_, kAborted);
    if (previous == kNotReported) UpdateFilter(this, Cancel);
    const DWORD before = DocObjectTeardownCount();
    CComPtr<IInternetProtocol> upstream(upstreamProtocol_);
    const HRESULT hr = upstream ? upstream->Abort(hrReason, dwOptions) : S_OK;
    if (previous == kNotReported && downstreamSink_ && DocObjectTeardownCount() == before)
    {
        CComPtr<IInternetProtocolSink> sink(downstreamSink_);
        ReportResultToSink(sink, hrReason, 0, NULL);
    }
    return hr;
}

STDMETHODIMP MimeFilter::Terminate(DWORD dwOptions)
{
    CComPtr<IInternetProtocol> keepAlive(this);
    CComPtr<IInternetProtocolSink> sink;
    UpdateFilter(this, Unlink);
    InterlockedExchange(&reported_, kReportingStopped);
    sink.Attach(downstreamSink_.Detach());
    CComPtr<IInternetProtocol> upstream;
    upstream.Attach(upstreamProtocol_.Detach());
    return upstream ? upstream->Terminate(dwOptions) : S_OK;
}

STDMETHODIMP MimeFilter::Suspend()
{
    CComPtr<IInternetProtocol> upstream(upstreamProtocol_);
    return upstream ? upstream->Suspend() : E_NOTIMPL;
}

STDMETHODIMP MimeFilter::Resume()
{
    CComPtr<IInternetProtocol> upstream(upstreamProtocol_);
    return upstream ? upstream->Resume() : E_NOTIMPL;
}

STDMETHODIMP MimeFilter::Read(void* pv, ULONG cb, ULONG* pcbRead)
{
    if (intercepted_)
    {
        if (pcbRead) *pcbRead = 0;
        return S_FALSE;
    }
    return upstreamProtocol_ ? upstreamProtocol_->Read(pv, cb, pcbRead) : S_FALSE;
}

STDMETHODIMP MimeFilter::Seek(LARGE_INTEGER dlibMove, DWORD dwOrigin, ULARGE_INTEGER* plibNewPosition)
{
    if (intercepted_) return E_NOTIMPL;
    return upstreamProtocol_ ? upstreamProtocol_->Seek(dlibMove, dwOrigin, plibNewPosition) : E_NOTIMPL;
}

STDMETHODIMP MimeFilter::LockRequest(DWORD dwOptions)
{
    CComPtr<IInternetProtocol> upstream(upstreamProtocol_);
    return upstream ? upstream->LockRequest(dwOptions) : S_OK;
}

STDMETHODIMP MimeFilter::UnlockRequest()
{
    CComPtr<IInternetProtocol> upstream(upstreamProtocol_);
    return upstream ? upstream->UnlockRequest() : S_OK;
}

STDMETHODIMP MimeFilter::Switch(PROTOCOLDATA* pProtocolData)
{
    if (!CanNotifySink(reported_)) return S_OK;
    CComPtr<IInternetProtocolSink> sink(downstreamSink_);
    return sink ? sink->Switch(pProtocolData) : E_FAIL;
}

STDMETHODIMP MimeFilter::ReportProgress(ULONG ulStatusCode, LPCWSTR szStatusText)
{
    if (!CanNotifySink(reported_)) return S_OK;
    CComPtr<IInternetProtocol> keepAlive(this);
    if (intercepted_)
    {
        // A sink call in ReportDocObject can reenter this filter. Once
        // publication starts, even a late attachment/redirect must not
        // switch Read() back to HTML or interleave download metadata.
        if (InterlockedCompareExchange(&reported_, kNotReported, kNotReported) != kNotReported)
            return S_OK;
        switch (ulStatusCode)
        {
        // Report the replacement exactly once at the data boundary. Do
        // not let sniffed HTML or its CLSID override that selection.
        case BINDSTATUS_MIMETYPEAVAILABLE:
        case BINDSTATUS_VERIFIEDMIMETYPEAVAILABLE:
        case BINDSTATUS_FILTERREPORTMIMETYPE:
        case BINDSTATUS_RAWMIMETYPE:
        case BINDSTATUS_SERVER_MIMETYPEAVAILABLE:
        case BINDSTATUS_CLASSIDAVAILABLE:
        case BINDSTATUS_SNIFFED_CLASSIDAVAILABLE:
        case BINDSTATUS_CLSIDCANINSTANTIATE:
            return S_OK;
        case BINDSTATUS_CACHEFILENAMEAVAILABLE:
            // This path belongs to the upstream HTML. Even before ReportData,
            // exposing it can make IE offer the .htm as a download.
            return S_OK;
        case BINDSTATUS_REDIRECTING:
            if (szStatusText && IsFrameUrl(szStatusText))
            {
                UpdateFilter(this, Redirect, szStatusText);
                break;
            }
            // An excluded redirect must keep its native MIME and body.
            // Fall through.
        case BINDSTATUS_CONTENTDISPOSITIONATTACH:
            intercepted_ = false;
            UpdateFilter(this, NativeResponse);
            break;
        }
    }
    CComPtr<IInternetProtocolSink> sink(downstreamSink_);
    return sink ? ReportProgressToSink(sink, ulStatusCode, szStatusText) : S_OK;
}

STDMETHODIMP MimeFilter::ReportData(DWORD grfBSCF, ULONG ulProgress, ULONG ulProgressMax)
{
    if (!CanNotifySink(reported_)) return S_OK;
    CComPtr<IInternetProtocolSink> sink(downstreamSink_);
    if (!sink) return S_OK;
    if (!intercepted_) return ReportDataToSink(sink, grfBSCF, ulProgress, ulProgressMax);

    if (InterlockedCompareExchange(&reported_, kReporting, kNotReported) == kNotReported)
    {
        CComPtr<IInternetProtocol> keepAlive(this);
        return ReportDocObject(sink, downstreamSink_, reported_, this);
    }
    return S_OK;
}

STDMETHODIMP MimeFilter::ReportResult(HRESULT hrResult, DWORD dwError, LPCWSTR szResult)
{
    if (!downstreamSink_ ||
        InterlockedCompareExchange(&reported_, kReporting, kNotReported) != kNotReported)
        return S_OK;
    CComPtr<IInternetProtocolSink> sink(downstreamSink_);

    CComPtr<IInternetProtocol> keepAlive(this);
    if (!intercepted_ || FAILED(hrResult))
    {
        InterlockedExchange(&reported_, kReportingStopped);
        UpdateFilter(this, Cancel);
        return ReportResultToSink(sink, hrResult, dwError, szResult);
    }

    return ReportDocObject(sink, downstreamSink_, reported_, this);
}

#ifndef BUILD_LEGACY_IE6
Wide StripFrameScheme(const Wide& url, Wide* popup = NULL);

// ModernIEProtocol (modernie:<url> TLS 1.3 fallback handler)
STDMETHODIMP ModernIEProtocol::StartEx(IUri* pUri, IInternetProtocolSink* pOIProtSink,
    IInternetBindInfo* pOIBindInfo, DWORD grfPI, HANDLE_PTR dwReserved)
{
    if (!pUri) return E_INVALIDARG;
    CComBSTR uri;
    if (FAILED(pUri->GetRawUri(&uri)) || !uri)
        pUri->GetAbsoluteUri(&uri);
    return Start(uri ? static_cast<LPCWSTR>(uri) : L"", pOIProtSink, pOIBindInfo, grfPI, dwReserved);
}

STDMETHODIMP ModernIEProtocol::Start(LPCWSTR szUrl, IInternetProtocolSink* pOIProtSink,
    IInternetBindInfo*, DWORD grfPI, HANDLE_PTR)
{
    if (!szUrl || !pOIProtSink || !IsIeProcess())
        return INET_E_INVALID_URL;

    const Wide raw(szUrl);
    if (!HasPrefix(raw, L"modernie:"))
        return INET_E_INVALID_URL;
    const Wide target = StripFrameScheme(raw);
    if (!IsFrameUrl(target))
        return INET_E_INVALID_URL;

    CComPtr<IInternetProtocol> keepAlive(this);
    CComPtr<IInternetProtocolSink> sink(pOIProtSink);
    sink_ = sink;
    target_ = target;
    InterlockedExchange(&reported_, kNotReported);

    PROTOCOLDATA data = {};
    data.grfFlags = PD_FORCE_SWITCH;
    const HRESULT hr = sink->Switch(&data);
    if (FAILED(hr) && hr != E_PENDING)
    {
        sink_.Release();
        return hr;
    }
    return (grfPI & PI_FORCE_ASYNC) ? E_PENDING : S_OK;
}

STDMETHODIMP ModernIEProtocol::Continue(PROTOCOLDATA*)
{
    if (sink_ && InterlockedCompareExchange(&reported_, kReporting, kNotReported) == kNotReported)
    {
        CComPtr<IInternetProtocol> keepAlive(this);
        CComPtr<IInternetProtocolSink> sink(sink_);
        Trace(L"Jade protocol activating DocObject for TLS fallback", 0, target_);
        return ReportDocObject(sink, sink_, reported_);
    }
    return S_OK;
}

STDMETHODIMP ModernIEProtocol::Abort(HRESULT hrReason, DWORD)
{
    const LONG previous = InterlockedExchange(&reported_, kAborted);
    if (previous == kNotReported && sink_)
    {
        CComPtr<IInternetProtocol> keepAlive(this);
        CComPtr<IInternetProtocolSink> sink(sink_);
        ReportResultToSink(sink, hrReason, 0, NULL);
    }
    return S_OK;
}

STDMETHODIMP ModernIEProtocol::Terminate(DWORD)
{
    sink_.Release();
    return S_OK;
}

STDMETHODIMP ModernIEProtocol::Suspend() { return E_NOTIMPL; }
STDMETHODIMP ModernIEProtocol::Resume() { return E_NOTIMPL; }

STDMETHODIMP ModernIEProtocol::Read(void*, ULONG, ULONG* pcbRead)
{
    if (pcbRead) *pcbRead = 0;
    return S_FALSE;
}

STDMETHODIMP ModernIEProtocol::Seek(LARGE_INTEGER, DWORD, ULARGE_INTEGER*) { return E_NOTIMPL; }
STDMETHODIMP ModernIEProtocol::LockRequest(DWORD) { return S_OK; }
STDMETHODIMP ModernIEProtocol::UnlockRequest() { return S_OK; }
#endif
