// A dedicated local COM class. Never accept a path, command line, printer
// name or output file from a tab. All printer choices belong to the user.
#include <ole2.h>
#include <exdisp.h>
#include <new>
#include <cstdint>
#include <commdlg.h>
#include <shlobj.h>
#include <urlhist.h>
#include <float.h>
#include <memory>
#include <type_traits>
#include <algorithm>
#pragma comment(lib, "oleaut32.lib")
#pragma comment(lib, "shell32.lib")
#pragma comment(lib, "uuid.lib")

namespace {
const CLSID kDesktopBroker =
    {0x17f89288,0x2976,0x49f2,{0xad,0x27,0x03,0x66,0xe3,0xcd,0x35,0x73}};

bool DesktopIdentity() {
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
    const DWORD level = n ? *GetSidSubAuthority(info.label.Sid,n-1) : 0;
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

struct VisitCache {
    DWORD thread = 0;
    IUrlHistoryStg2* history = nullptr;
    bool denied = false;
    std::wstring lastUrl;
    std::wstring lastTitle;
};
VisitCache g_visit;

void PrintTrace(const char* step, DWORD code = 0);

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

class DesktopJob final : public IDispatch {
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

    HRESULT Dispatch(DISPID id, DISPPARAMS& p, VARIANT* reply) {
        VARIANT* v = p.rgvarg;
        if (p.cNamedArgs || (p.cArgs && !v)) return E_INVALIDARG;
        if (id == 1 && p.cArgs == 2 && v[0].vt == VT_BSTR && v[1].vt == VT_BSTR)
            return AddVisit(v[1].bstrVal, v[0].bstrVal);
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
        if (FAILED(hr) && id != 1 && id != 6) PrintTrace("printer operation failed",GetLastError());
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
    if (!DesktopIdentity() || FAILED(CoInitializeEx(NULL,COINIT_APARTMENTTHREADED))) return 3;
    DesktopFactory factory;
    DWORD cookie = 0;
    HRESULT hr = CoInitializeSecurity(const_cast<CLSID*>(&kDesktopBroker),-1,NULL,NULL,
        RPC_C_AUTHN_LEVEL_DEFAULT,RPC_C_IMP_LEVEL_IDENTIFY,NULL,EOAC_APPID,NULL);
    if (SUCCEEDED(hr))
        hr = CoRegisterClassObject(kDesktopBroker,&factory,CLSCTX_LOCAL_SERVER,REGCLS_MULTIPLEUSE,&cookie);
    if (SUCCEEDED(hr)) {
        MSG m;
        while (GetMessageW(&m,NULL,0,0)>0) { TranslateMessage(&m); DispatchMessageW(&m); }
        CoRevokeClassObject(cookie);
    }
    CoUninitialize();
    return FAILED(hr) ? 4 : 0;
}
} // namespace
