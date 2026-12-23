#pragma once
#include "TicketStore.h"
#include "RuntimePaths.h"
#include <deque>
#include <map>
#include <atlbase.h>
#include <atlcom.h>
#include <atlctl.h>
#include <atlwin.h>
#include <objsafe.h>
#include <exdisp.h>
#include <exdispid.h>
#include <mshtml.h>
#include <shlguid.h>
#include <urlmon.h>
#include <docobj.h>
#include <hlink.h>
#ifndef BUILD_LEGACY_IE6
#include <tlogstg.h>
#include <PerHist.h>
#endif
#include "ModernIEFrame_h.h"
#include "resource.h"

class FrameModule : public CAtlDllModuleT<FrameModule>
{
public:
    DECLARE_LIBID(LIBID_ModernIEFrameLib)
};
extern FrameModule g_module;

typedef std::wstring Wide;
Wide UserUiCulture();
void ApplyDocumentTitle(IHTMLDocument2* document, const Wide& title);
Wide ModuleDirectory();
HRESULT WriteHostHtml(IHTMLDocument2* document, const Wide& ticket, const Wide& target, bool replaceCanceledDocument);
bool IsLowIntegrity();
Wide LocalLow();
Wide DiagnosticFile(const wchar_t* name);
void Trace(const wchar_t* event, DWORD status = 0, const Wide& details = Wide());
Wide NewTicket();
bool HasPrefix(const Wide& value, const wchar_t* prefix);
bool IsWebUrl(const Wide& url);
bool IsFrameUrl(const Wide& url);
bool IsLegacyUpdateUrl(const Wide& url);  // Hardcoded permanent native Trident bypass for *.legacyupdate.net (Windows Update ActiveX)
Wide EscapeUrl(const Wide& value);
bool IsDownloadUrl(const Wide& url);
bool IsNativeDownloadUrl(const Wide& url);
bool DecodeUtf8(const std::string& value, Wide& decoded);
std::string EncodeUtf8(const Wide& value);
HRESULT Navigate(IWebBrowser2* browser, const Wide& url, long flags = 0);
bool UrlsEquivalentIgnoringFragment(const Wide& a, const Wide& b);

class FrameControl;

void FlagNavigationForFilter(DWORD threadId, const Wide& url);
void ClearNavigationForFilter(DWORD threadId);
bool ConsumeNavigationForFilter(const Wide& url, bool isRootDoc, DWORD* outThreadId = NULL);
// Message-only HWND owned by an in-process FrameBho matching preferredThreadId (or current UI thread).
HWND GetActiveBhoMessageWindow(DWORD preferredThreadId = 0);

class ATL_NO_VTABLE MimeFilter :
    public CComObjectRootEx<CComMultiThreadModel>,
    public CComCoClass<MimeFilter, &CLSID_ModernIEMimeFilter>,
    public IInternetProtocol,
    public IInternetProtocolSink
{
public:
    MimeFilter();
    DECLARE_REGISTRY_RESOURCEID(IDR_MIMEFILTER)
    DECLARE_NOT_AGGREGATABLE(MimeFilter)
    BEGIN_COM_MAP(MimeFilter)
        COM_INTERFACE_ENTRY(IInternetProtocol)
        COM_INTERFACE_ENTRY2(IInternetProtocolRoot, IInternetProtocol)
        COM_INTERFACE_ENTRY(IInternetProtocolSink)
    END_COM_MAP()

    STDMETHOD(Start)(LPCWSTR szUrl, IInternetProtocolSink* pOIProtSink,
        IInternetBindInfo* pOIBindInfo, DWORD grfPI, HANDLE_PTR dwReserved);
    STDMETHOD(Continue)(PROTOCOLDATA* pProtocolData);
    STDMETHOD(Abort)(HRESULT hrReason, DWORD dwOptions);
    STDMETHOD(Terminate)(DWORD dwOptions);
    STDMETHOD(Suspend)();
    STDMETHOD(Resume)();
    STDMETHOD(Read)(void* pv, ULONG cb, ULONG* pcbRead);
    STDMETHOD(Seek)(LARGE_INTEGER dlibMove, DWORD dwOrigin, ULARGE_INTEGER* plibNewPosition);
    STDMETHOD(LockRequest)(DWORD dwOptions);
    STDMETHOD(UnlockRequest)();

    STDMETHOD(Switch)(PROTOCOLDATA* pProtocolData);
    STDMETHOD(ReportProgress)(ULONG ulStatusCode, LPCWSTR szStatusText);
    STDMETHOD(ReportData)(DWORD grfBSCF, ULONG ulProgress, ULONG ulProgressMax);
    STDMETHOD(ReportResult)(HRESULT hrResult, DWORD dwError, LPCWSTR szResult);

private:
    CComPtr<IInternetProtocolSink> downstreamSink_;
    CComPtr<IInternetProtocol> upstreamProtocol_;
    bool intercepted_;
    LONG reported_;
};

#ifndef BUILD_LEGACY_IE6
class ATL_NO_VTABLE ModernIEProtocol :
    public CComObjectRootEx<CComMultiThreadModel>,
    public CComCoClass<ModernIEProtocol, &CLSID_ModernIEProtocol>,
    public IInternetProtocolEx
{
public:
    DECLARE_NO_REGISTRY()
    DECLARE_NOT_AGGREGATABLE(ModernIEProtocol)
    BEGIN_COM_MAP(ModernIEProtocol)
        COM_INTERFACE_ENTRY(IInternetProtocolEx)
        COM_INTERFACE_ENTRY2(IInternetProtocol, IInternetProtocolEx)
        COM_INTERFACE_ENTRY2(IInternetProtocolRoot, IInternetProtocolEx)
    END_COM_MAP()

    STDMETHOD(Start)(LPCWSTR szUrl, IInternetProtocolSink* pOIProtSink,
        IInternetBindInfo* pOIBindInfo, DWORD grfPI, HANDLE_PTR dwReserved);
    STDMETHOD(StartEx)(IUri* pUri, IInternetProtocolSink* pOIProtSink,
        IInternetBindInfo* pOIBindInfo, DWORD grfPI, HANDLE_PTR dwReserved);
    STDMETHOD(Continue)(PROTOCOLDATA* pProtocolData);
    STDMETHOD(Abort)(HRESULT hrReason, DWORD dwOptions);
    STDMETHOD(Terminate)(DWORD dwOptions);
    STDMETHOD(Suspend)();
    STDMETHOD(Resume)();
    STDMETHOD(Read)(void* pv, ULONG cb, ULONG* pcbRead);
    STDMETHOD(Seek)(LARGE_INTEGER dlibMove, DWORD dwOrigin, ULARGE_INTEGER* plibNewPosition);
    STDMETHOD(LockRequest)(DWORD dwOptions);
    STDMETHOD(UnlockRequest)();

private:
    CComPtr<IInternetProtocolSink> sink_;
    Wide target_;
    LONG reported_ = 0;
};

#endif

class TabSession;
class FrameControl;

class ATL_NO_VTABLE FrameBho :
    public CComObjectRootEx<CComSingleThreadModel>,
    public CComCoClass<FrameBho, &CLSID_ModernIEFrameBho>,
    public IObjectWithSiteImpl<FrameBho>,
    public IDispatch,
    public CWindowImpl<FrameBho>
{
public:
    FrameBho();
    DECLARE_REGISTRY_RESOURCEID(IDR_BHO)
    DECLARE_NOT_AGGREGATABLE(FrameBho)
    DECLARE_WND_CLASS(L"ModernIEFrame.Bho")
    BEGIN_COM_MAP(FrameBho)
        COM_INTERFACE_ENTRY(IObjectWithSite)
        COM_INTERFACE_ENTRY(IDispatch)
        COM_INTERFACE_ENTRY_IID(DIID_DWebBrowserEvents2, IDispatch)
    END_COM_MAP()
    BEGIN_MSG_MAP(FrameBho)
        MESSAGE_HANDLER(WM_APP + 31, RunNavigation)
        MESSAGE_HANDLER(WM_APP + 32, DeliverExternal)
        MESSAGE_HANDLER(WM_APP + 33, InjectHost)
        MESSAGE_HANDLER(WM_APP + 34, RetireSharedTickets)
        MESSAGE_HANDLER(WM_TIMER, OnBhoTimer)
    END_MSG_MAP()

    STDMETHOD(SetSite)(IUnknown* site);
    STDMETHOD(GetTypeInfoCount)(UINT* count);
    STDMETHOD(GetTypeInfo)(UINT, LCID, ITypeInfo**);
    STDMETHOD(GetIDsOfNames)(REFIID, LPOLESTR*, UINT, LCID, DISPID*);
    STDMETHOD(Invoke)(DISPID id, REFIID, LCID, WORD, DISPPARAMS*, VARIANT*, EXCEPINFO*, UINT*);
    void FinalRelease();
    static HRESULT QueryTabBrowser(IOleClientSite* client, IWebBrowser2** browser);
    static FrameBho* AttachTabBrowser(IOleClientSite* client, IWebBrowser2* browser,
        const Wide& key, CComPtr<IObjectWithSite>& owner);
    static FrameBho* AttachDocObjectBrowser(IWebBrowser2* browser, CComPtr<IObjectWithSite>& owner);
    static FrameBho* Claim(IOleClientSite* client, const Wide& suppliedKey,
        const Wide& suppliedUrl, CComPtr<IObjectWithSite>& owner, Wide& target, Wide& ticket);
    void PublishUrl(const Wide& ticket, const Wide& url);
    void PublishTitle(const Wide& ticket, const Wide& title);
    void Download(const Wide& ticket, const Wide& url);
    void NativeRetry(const Wide& ticket, const Wide& url);
    void NetworkError(const Wide& ticket, const Wide& url, bool tls);
    void BindControl(FrameControl* control);
    void UnbindControl(FrameControl* control);
    void PublishStatus(const Wide& ticket, const Wide& text);
    void OpenPopup(const Wide& ticket, const Wide& url);
    void QueueAddressSync(const Wide& url);

private:
    enum Action { None, Embed, Native, ErrorPage, Popup, NativeDownload, AddressSync };
    struct ExternalNavigation { Action action; Wide url; };
    void Detach();
    void Queue(Action action, const Wide& url);
    void Invalidate();
    void BeforeNavigate(DISPPARAMS& args);
    void RedirectHost(IWebBrowser2* browser, const Wide& destination, const Wide& key);
    void HostNavigationFailed(const Wide& key);
    LRESULT InjectHost(UINT, WPARAM, LPARAM, BOOL&);
    LRESULT RetireSharedTickets(UINT, WPARAM, LPARAM, BOOL&);
    void QueueExternal(Action action, const Wide& url);
    LRESULT RunNavigation(UINT, WPARAM, LPARAM, BOOL&);
    LRESULT OnBhoTimer(UINT, WPARAM, LPARAM, BOOL&);
    LRESULT DeliverExternal(UINT, WPARAM, LPARAM, BOOL&);
    CComPtr<IWebBrowser2> browser_;
    DWORD advice_;
    bool advised_;
    bool writingHost_;
    bool attachedForControl_;

    TicketStore tickets_;
    std::deque<Wide> retiredTickets_;
    FrameControl* control_;
    CComPtr<IHTMLDocument2> hostDocument_;
    Wide bootstrapTicket_;
    Wide ticket_;
    Wide downloadBypass_;
    DWORD downloadStarted_;
    std::deque<ExternalNavigation> external_;
    std::vector<Wide> nativeUrls_;

    Wide tlsTarget_;
    Wide warningPage_;
    Wide pendingUrl_;
    Wide fallbackInFlight_;
    DWORD fallbackStarted_ = 0;
    Wide lastFlaggedUrl_;
    DWORD lastFlaggedTime_;
    Action pending_;
};

class ATL_NO_VTABLE FrameControl :
    public CComObjectRootEx<CComSingleThreadModel>,
    public CComCoClass<FrameControl, &CLSID_ModernIEFrameControl>,
    public CComControl<FrameControl>,
    public IDispatchImpl<IModernIEFrame, &IID_IModernIEFrame, &LIBID_ModernIEFrameLib>,
    public IPersistStreamInitImpl<FrameControl>,
    public IPersistPropertyBagImpl<FrameControl>,
    public IPersistMoniker,
    public IOleControlImpl<FrameControl>,
    public IOleObjectImpl<FrameControl>,
    public IOleDocument,
    public IOleDocumentView,
    public IHlinkTarget,
    public IServiceProvider,
    public IOleCommandTarget,
#ifndef BUILD_LEGACY_IE6
    public ITravelLogClient,
    public IPersistHistory,
#endif
    public IOleInPlaceActiveObjectImpl<FrameControl>,
    public IViewObjectExImpl<FrameControl>,
    public IOleInPlaceObjectWindowlessImpl<FrameControl>,
    public IObjectSafetyImpl<FrameControl,
        INTERFACESAFE_FOR_UNTRUSTED_CALLER | INTERFACESAFE_FOR_UNTRUSTED_DATA>
{
public:
    FrameControl();
    HRESULT FinalConstruct();
    static HRESULT WINAPI InternalQueryInterface(void* self, const ATL::_ATL_INTMAP_ENTRY* entries,
        REFIID iid, void** object);
    HRESULT IOleObject_SetClientSite(IOleClientSite* site);
    HRESULT IOleObject_Advise(IAdviseSink* sink, DWORD* connection);
    HRESULT IOleInPlaceObject_UIDeactivate();
    HRESULT IOleInPlaceObject_InPlaceDeactivate();
    HRESULT InPlaceActivate(LONG verb, const RECT* bounds = NULL);
    STDMETHOD(Load)(IPropertyBag* properties, IErrorLog* errors);
    DECLARE_REGISTRY_RESOURCEID(IDR_CONTROL)
    DECLARE_NOT_AGGREGATABLE(FrameControl)
    DECLARE_WND_CLASS(L"ModernIEFrame.Control")
    DECLARE_OLEMISC_STATUS(OLEMISC_RECOMPOSEONRESIZE | OLEMISC_CANTLINKINSIDE |
        OLEMISC_INSIDEOUT | OLEMISC_ACTIVATEWHENVISIBLE | OLEMISC_SETCLIENTSITEFIRST)
    DECLARE_VIEW_STATUS(VIEWSTATUS_SOLIDBKGND | VIEWSTATUS_OPAQUE)
    BEGIN_COM_MAP(FrameControl)
        COM_INTERFACE_ENTRY(IModernIEFrame)
        COM_INTERFACE_ENTRY(IDispatch)
        COM_INTERFACE_ENTRY(IPersistStreamInit)
        COM_INTERFACE_ENTRY(IPersistPropertyBag)
        COM_INTERFACE_ENTRY(IPersistMoniker)
        COM_INTERFACE_ENTRY2(IPersist, IPersistStreamInit)
        COM_INTERFACE_ENTRY(IOleControl)
        COM_INTERFACE_ENTRY(IOleObject)
        COM_INTERFACE_ENTRY(IOleDocument)
        COM_INTERFACE_ENTRY(IOleDocumentView)
        COM_INTERFACE_ENTRY(IHlinkTarget)
        COM_INTERFACE_ENTRY(IServiceProvider)
        COM_INTERFACE_ENTRY(IOleCommandTarget)
#ifndef BUILD_LEGACY_IE6
        COM_INTERFACE_ENTRY(ITravelLogClient)
        COM_INTERFACE_ENTRY(IPersistHistory)
#endif
        COM_INTERFACE_ENTRY(IOleInPlaceActiveObject)
        COM_INTERFACE_ENTRY(IViewObjectEx)
        COM_INTERFACE_ENTRY(IViewObject2)
        COM_INTERFACE_ENTRY(IViewObject)
        COM_INTERFACE_ENTRY(IOleInPlaceObjectWindowless)
        COM_INTERFACE_ENTRY(IOleInPlaceObject)
        COM_INTERFACE_ENTRY2(IOleWindow, IOleInPlaceObjectWindowless)
        COM_INTERFACE_ENTRY(IObjectSafety)
    END_COM_MAP()
    BEGIN_PROP_MAP(FrameControl)
    END_PROP_MAP()
    BEGIN_MSG_MAP(FrameControl)
        MESSAGE_HANDLER(WM_CREATE, OnCreate)
        MESSAGE_HANDLER(WM_DESTROY, OnDestroy)
        MESSAGE_HANDLER(WM_SIZE, OnSize)
        MESSAGE_HANDLER(WM_VSCROLL, OnScroll)
        MESSAGE_HANDLER(WM_HSCROLL, OnScroll)
        MESSAGE_HANDLER(WM_SETFOCUS, OnFocus)
        MESSAGE_HANDLER(WM_KILLFOCUS, OnKillFocus)
        MESSAGE_HANDLER(WM_MOUSEWHEEL, OnMouseWheel)
        MESSAGE_HANDLER(WM_PARENTNOTIFY, OnParentNotify)
        MESSAGE_HANDLER(WM_MOUSEACTIVATE, OnMouseActivate)
        MESSAGE_HANDLER(WM_APP + 37, ActivateBrowserInput)
        MESSAGE_HANDLER(WM_TIMER, OnTimer)
        MESSAGE_HANDLER(WM_APPCOMMAND, OnAppCommand)
        MESSAGE_HANDLER(WM_APP + 35, AttachNavigationOwner)
        CHAIN_MSG_MAP(CComControl<FrameControl>)
        DEFAULT_REFLECTION_HANDLER()
    END_MSG_MAP()

    STDMETHOD(TranslateAccelerator)(MSG* message);
    STDMETHOD(OnDocWindowActivate)(BOOL active) override;
    STDMETHOD(OnFrameWindowActivate)(BOOL active) override;
    STDMETHOD(QueryStatus)(const GUID* group, ULONG count, OLECMD commands[], OLECMDTEXT* text);
    STDMETHOD(Exec)(const GUID* group, DWORD command, DWORD options, VARIANT* input, VARIANT* output);
    STDMETHOD(DoVerb)(LONG verb, LPMSG msg, IOleClientSite* activeSite, LONG index, HWND parent, LPCRECT posRect);
    STDMETHOD(GetMiscStatus)(DWORD aspect, DWORD* status) override;
    STDMETHOD(GetUserClassID)(CLSID* clsid) override;
    STDMETHOD(SetHostNames)(LPCOLESTR app, LPCOLESTR object) override;
    STDMETHOD(SetExtent)(DWORD aspect, SIZEL* size) override;
    STDMETHOD(GetExtent)(DWORD aspect, SIZEL* size) override;

    // IViewObject / IViewObject2 / IViewObjectEx
    STDMETHOD(SetAdvise)(DWORD aspects, DWORD flags, IAdviseSink* sink) override;
    STDMETHOD(GetAdvise)(DWORD* aspects, DWORD* flags, IAdviseSink** sink) override;
    STDMETHOD(Draw)(DWORD aspect, LONG index, void* aspectInfo, DVTARGETDEVICE* target,
        HDC targetDC, HDC drawDC, LPCRECTL bounds, LPCRECTL windowBounds,
        BOOL (CALLBACK* continueDraw)(DWORD_PTR), DWORD_PTR continueData) override;
    STDMETHOD(GetExtent)(DWORD aspect, LONG index, DVTARGETDEVICE* target, SIZEL* size) override;
    STDMETHOD(GetViewStatus)(DWORD* status) override;

    // IPersistMoniker
    STDMETHOD(GetClassID)(CLSID* clsid);
    STDMETHOD(IsDirty)();
    STDMETHOD(Load)(BOOL fullyAvailable, IMoniker* moniker, LPBC bindCtx, DWORD mode);
    STDMETHOD(Save)(IMoniker* moniker, LPBC bindCtx, BOOL remember);
    STDMETHOD(SaveCompleted)(IMoniker* moniker, LPBC bindCtx);
    STDMETHOD(GetCurMoniker)(IMoniker** moniker);

    // IOleDocument
    STDMETHOD(CreateView)(IOleInPlaceSite* site, IStream* stream, DWORD reserved, IOleDocumentView** view);
    STDMETHOD(GetDocMiscStatus)(DWORD* status);
    STDMETHOD(EnumViews)(IEnumOleDocumentViews** views, IOleDocumentView** view);

    // IOleDocumentView
    STDMETHOD(SetInPlaceSite)(IOleInPlaceSite* site);
    STDMETHOD(GetInPlaceSite)(IOleInPlaceSite** site);
    STDMETHOD(GetDocument)(IUnknown** document);
    STDMETHOD(SetRect)(LPRECT rect);
    STDMETHOD(GetRect)(LPRECT rect);
    STDMETHOD(SetRectComplex)(LPRECT view, LPRECT hScroll, LPRECT vScroll, LPRECT sizeBox);
    STDMETHOD(Show)(BOOL show);
    STDMETHOD(UIActivate)(BOOL activate);
    STDMETHOD(Open)();
    STDMETHOD(CloseView)(DWORD reserved);
    STDMETHOD(SaveViewState)(IStream* stream);
    STDMETHOD(ApplyViewState)(IStream* stream);
    STDMETHOD(Clone)(IOleInPlaceSite* site, IOleDocumentView** view);

    // IHlinkTarget
    STDMETHOD(SetBrowseContext)(IHlinkBrowseContext* context);
    STDMETHOD(GetBrowseContext)(IHlinkBrowseContext** context);
    STDMETHOD(Navigate)(DWORD flags, LPCWSTR location);
    STDMETHOD(GetMoniker)(LPCWSTR location, DWORD assign, IMoniker** moniker);
    STDMETHOD(GetFriendlyName)(LPCWSTR location, LPWSTR* name);

    // IServiceProvider
    STDMETHOD(QueryService)(REFGUID service, REFIID iid, void** out);

#ifndef BUILD_LEGACY_IE6
    STDMETHOD(FindWindowByIndex)(DWORD id, IUnknown** window);
    STDMETHOD(GetWindowData)(IStream* stream, LPWINDOWDATA data);
    STDMETHOD(LoadHistoryPosition)(LPWSTR anchor, DWORD position);
    STDMETHOD(LoadHistory)(IStream* stream, IBindCtx* context);
    STDMETHOD(SaveHistory)(IStream* stream);
    STDMETHOD(SetPositionCookie)(DWORD position);
    STDMETHOD(GetPositionCookie)(DWORD* position);
#endif
    bool NavigateEmbedded(const Wide& url);
    HRESULT IOleObject_Close(DWORD saveOption);
    HRESULT OnDraw(ATL_DRAWINFO& info);
    HWND BrowserView() const { return m_hWnd; }

private:
    bool EnsureViewWindow();
    CComPtr<IOleInPlaceFrame> docFrame_;
    CComPtr<IOleInPlaceUIWindow> docUiWindow_;
    bool docInPlaceActive_ = false;
    bool docUiActive_ = false;
    bool activatingDocument_ = false;
    bool creatingViewWindow_ = false;
    LRESULT OnCreate(UINT, WPARAM, LPARAM, BOOL&);
    LRESULT OnDestroy(UINT, WPARAM, LPARAM, BOOL&);
    LRESULT OnSize(UINT, WPARAM, LPARAM, BOOL&);
    LRESULT OnScroll(UINT, WPARAM, LPARAM, BOOL&);
    void UpdateScrollbars(const std::vector<std::string>& fields);
    void ResetScrollbars();
    LRESULT OnFocus(UINT, WPARAM, LPARAM, BOOL&);
    LRESULT OnKillFocus(UINT, WPARAM, LPARAM, BOOL&);
    LRESULT OnMouseWheel(UINT, WPARAM, LPARAM, BOOL&);
    LRESULT OnParentNotify(UINT, WPARAM, LPARAM, BOOL&);
    LRESULT OnMouseActivate(UINT, WPARAM, LPARAM, BOOL&);
    LRESULT ActivateBrowserInput(UINT, WPARAM, LPARAM, BOOL&);
    LRESULT OnTimer(UINT, WPARAM, LPARAM, BOOL&);
    LRESULT OnAppCommand(UINT, WPARAM, LPARAM, BOOL&);
    LRESULT AttachNavigationOwner(UINT, WPARAM, LPARAM, BOOL&);
    bool Bind();
    bool EnsureEngineStarted();
    bool AttachOrStartSession();
    void DetachSession();
    void SyncAddressBar(const Wide& url);
    bool Start(Wide& error);
    bool Embed(HWND window);
    void Stop();
    void Resize();
    bool OwnsSession() const;
    bool CanReclaimSession() const;
    void RecordNavigationFocus();
    void CheckFirstAttachFocus();
    void ResetChildInput();
    bool RelayInputActive() const;
    void NotifyRelayFocus(bool focused, HWND other);
    HRESULT RelayAccelerator(const MSG& message);
    void FocusBrowser(WPARAM request);
    void RefreshBrowserChrome();
#ifndef BUILD_LEGACY_IE6
    CComPtr<IHTMLDocument2> HistoryDocument() const;
    void AttachTravelLog();
    bool SetTravelTarget(int index, DWORD id, const Wide& url);
#endif
    bool RunBrowserCommand(const char* command);
    void PollBridge();
    void HandleBridge(const std::string& message);
    bool SendCommand(const std::string& command);
    void FlushCommands();
    void ClosePipeClient();
    void Display(const Wide& text);
    bool ActiveBrowserWindow(HWND window) const;

    bool HandleBrowserFeature(const std::string& event, const std::string& fields);
    bool CanHostFlash() const;
    void ClearFlash();
    void ShowBrowserMenu(const std::vector<std::string>& fields);

    CComPtr<IObjectWithSite> ownerRef_;
    CComPtr<IWebBrowser2> tabBrowser_;
    ULONG_PTR bindContextSiteAddress_ = 0; // Diagnostic comparison only.
    CComPtr<IOleInPlaceSite> docInPlaceSite_;
    CComPtr<IHlinkBrowseContext> browseContext_;
    FrameBho* owner_;
    TabSession* session_;
    RECT viewRect_;
    Wide restoredSessionId_;
    Wide restoredUrl_;
    Wide bindUrl_;
    int restoredNavIndex_;
    bool docObjectMode_;
    bool historyRestored_;
    bool viewShown_;
    bool navDispatched_;
    Wide suppliedKey_;
    Wide suppliedUrl_;
    Wide ticket_;
    Wide target_;
    Wide currentUrl_;
    Wide profile_;
    std::map<std::string, HWND> flash_;
    HWND child_;
    HWND navigationFocus_ = NULL;
    HWND pendingNavigationFocus_ = NULL;
    HWND relayFocusChild_ = NULL;
    BYTE relayKeys_[256] = {};
    bool firstAttachFocusChecked_ = false;
    Handle pipe_;
    Handle job_;
    Handle guardStop_;
    Handle process_;
    Handle profileLock_;
#ifndef BUILD_LEGACY_IE6
    CComPtr<ITravelLogStg> travelLog_;
    DWORD positionCookie_ = 0;
#endif
    DWORD browserPid_;
    DWORD started_;
    std::string incoming_;
    std::string outgoing_;
    bool pipeConnected_;
    bool fallbackPending_;
    bool binding_;
    bool launchAttempted_;
    bool urlCommitted_;
    DWORD lastChromeRefresh_ = 0;
    bool canGoBack_ = false;
    bool canGoForward_ = false;
    Wide tlsSummary_;
    Wide pageTitle_;
};
