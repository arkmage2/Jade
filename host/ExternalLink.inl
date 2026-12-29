// Links that belong to another program, such as mailto: and magnet:. Included by
// Control.cpp only. Vega has checked the user's action. This side trusts none of
// it: it checks the address again, limits how often a page may ask, and then
// either lets IE's own Protected Mode prompts decide or asks the user itself.
#include <shellapi.h>

namespace
{
    // Types that a page may offer. Everything else needs the user's own entry in
    // HKCU\Software\Jade, value ExternalSchemes, one type per line. A page in
    // Protected Mode cannot write there.
    const wchar_t* const kExternalSchemes[] = {
        L"mailto", L"magnet", L"tel", L"sms", L"callto", L"sip", L"sips", L"skype", L"news", L"nntp", L"snews",
        L"irc", L"ircs", L"irc6", L"webcal", L"webcals", L"xmpp", L"aim", L"ymsgr", L"msnim", L"gg", L"tg",
        L"discord", L"slack", L"msteams", L"zoommtg", L"zoomus", L"whatsapp", L"viber", L"steam", L"spotify",
        L"itms", L"itmss", L"itunes", L"ed2k", L"geo", L"im", L"bitcoin", L"litecoin", L"ethereum", L"ts3server",
        L"mumble", L"teamspeak"};

    // Never, even if the user's list names them. They open files, scripts, system
    // tools or IE itself. Many were used to attack a computer from a web page.
    const wchar_t* const kDangerousSchemes[] = {
        L"about", L"blob", L"chrome", L"data", L"devtools", L"file", L"filesystem", L"ftp", L"hcp", L"http",
        L"https", L"jar", L"javascript", L"ldap", L"local", L"mhtml", L"mk", L"modernie", L"res", L"rlogin",
        L"search", L"search-ms", L"shell", L"shellexecute", L"smb", L"telnet", L"tn3270", L"vbscript",
        L"view-source", L"vnd.ms.radio", L"ms-appinstaller", L"ms-cxh", L"ms-cxh-full", L"ms-help", L"ms-its",
        L"ms-itss", L"ms-msdt", L"ms-officecmd", L"ms-settings", L"ms-word", L"ms-excel", L"ms-powerpoint",
        L"ms-access", L"ms-publisher", L"ms-visio", L"ms-project", L"ms-infopath", L"ms-spd", L"onenote"};

    // A handler that runs whatever it is given is not a handler for a web page.
    const wchar_t* const kDangerousHandlers[] = {
        L"cmd.exe", L"command.com", L"powershell.exe", L"pwsh.exe", L"wscript.exe", L"cscript.exe", L"mshta.exe",
        L"rundll32.exe", L"regsvr32.exe", L"regedit.exe", L"reg.exe", L"msdt.exe", L"hh.exe", L"msiexec.exe",
        L"explorer.exe", L"control.exe", L"mmc.exe", L"certutil.exe", L"bitsadmin.exe", L"installutil.exe",
        L"wmic.exe", L"helpctr.exe", L"java.exe", L"javaw.exe", L"python.exe", L"telnet.exe"};

    template <size_t N> bool Listed(const Wide& value, const wchar_t* const (&list)[N])
    {
        for (const wchar_t* entry : list)
            if (!_wcsicmp(entry, value.c_str())) return true;
        return false;
    }

    Wide ExternalScheme(const Wide& url)
    {
        const size_t colon = url.find(L':');
        if (colon == Wide::npos || colon < 2 || colon > 32) return Wide();
        Wide scheme = url.substr(0, colon);
        std::transform(scheme.begin(), scheme.end(), scheme.begin(), towlower);
        for (size_t i = 0; i < scheme.size(); ++i)
        {
            const wchar_t ch = scheme[i];
            const bool letter = ch >= L'a' && ch <= L'z';
            if (!letter && (!i || !((ch >= L'0' && ch <= L'9') || ch == L'+' || ch == L'-' || ch == L'.'))) return Wide();
        }
        return scheme;
    }

    // Returns the reason for a refusal, or NULL.
    const wchar_t* ExternalProblem(const Wide& url, const Wide& scheme)
    {
        if (scheme.empty()) return L"no type";
        if (Listed(scheme, kDangerousSchemes)) return L"dangerous type";
        if (!Listed(scheme, kExternalSchemes))
        {
            CRegKey key;
            wchar_t list[2048] = {};
            ULONG length = _countof(list);
            bool found = false;
            if (key.Open(HKEY_CURRENT_USER, L"Software\\Jade", KEY_QUERY_VALUE) == ERROR_SUCCESS &&
                key.QueryStringValue(L"ExternalSchemes", list, &length) == ERROR_SUCCESS)
            {
                wchar_t* next = NULL;
                for (wchar_t* entry = wcstok_s(list, L" ,;\r\n\t", &next); entry && !found; entry = wcstok_s(NULL, L" ,;\r\n\t", &next))
                    found = !_wcsicmp(entry, scheme.c_str());
            }
            if (!found) return L"unknown type";
        }
        if (url.size() > 2048 || url.size() <= scheme.size() + 1) return L"length";
        for (size_t i = 0; i < url.size(); ++i)
        {
            if (url[i] < 0x20 || url[i] >= 0x7F) return L"unsafe character";
            // An encoded control character can end or split a command line.
            if (url[i] == L'%' && i + 2 < url.size() && (url[i + 1] == L'0' || url[i + 1] == L'1') &&
                iswxdigit(url[i + 2]) && !(url[i + 1] == L'0' && wcschr(L"9aAdD", url[i + 2]))) return L"unsafe escape";
        }
        // Some mail programs attach any file that such a link names.
        if (scheme == L"mailto")
        {
            Wide lower(url);
            std::transform(lower.begin(), lower.end(), lower.begin(), towlower);
            if (lower.find(L"?attach") != Wide::npos || lower.find(L"&attach") != Wide::npos) return L"attachment";
        }
        return NULL;
    }

    // XP starts other programs for an address with a broken escape. Quotes and
    // blanks could add arguments to the handler's command line. Their encoded
    // form means the same to the handler and is harmless.
    Wide EncodeExternal(const Wide& url)
    {
        Wide safe;
        for (size_t i = 0; i < url.size(); ++i)
        {
            const wchar_t ch = url[i];
            const bool broken = ch == L'%' && (i + 2 >= url.size() || !iswxdigit(url[i + 1]) || !iswxdigit(url[i + 2]));
            if (!broken && !wcschr(L" \"'<>\\^`{|}", ch)) { safe += ch; continue; }
            wchar_t code[8];
            swprintf_s(code, _countof(code), L"%%%02X", static_cast<unsigned>(ch));
            safe += code;
        }
        return safe;
    }

    struct ExternalHandler { Wide name, file; };

    ExternalHandler FindExternalHandler(const Wide& scheme)
    {
        ExternalHandler handler;
        // Without this value Windows does not treat the type as an address.
        CRegKey key;
        if (key.Open(HKEY_CLASSES_ROOT, scheme.c_str(), KEY_QUERY_VALUE) != ERROR_SUCCESS ||
            RegQueryValueExW(key, L"URL Protocol", NULL, NULL, NULL, NULL) != ERROR_SUCCESS) return handler;
        const auto query = [&scheme](ASSOCSTR what)
        {
            wchar_t text[1024] = {};
            DWORD length = _countof(text);
            // ASSOCF_IS_PROTOCOL follows the user's choice from Windows 8 on.
            const DWORD flags = JadeOS().supportsContainers() ? 0x00001000 : 0;
            return SUCCEEDED(AssocQueryStringW(flags, what, scheme.c_str(), L"open", text, &length)) ? Wide(text) : Wide();
        };
        handler.file = query(ASSOCSTR_EXECUTABLE);
        handler.name = query(ASSOCSTR_FRIENDLYAPPNAME);
        return handler;
    }

    Wide FileName(const Wide& path) { return path.substr(path.find_last_of(L"\\/") + 1); }

    // The address on the screen. Long ones keep their start and end.
    Wide ShownAddress(const Wide& url)
    {
        return url.size() <= 260 ? url : url.substr(0, 200) + L"\u2026" + url.substr(url.size() - 50);
    }

    struct ExternalLimits
    {
        DWORD closed = 0, refused = 0, window = 0;
        unsigned count = 0;
        bool asking = false;
        Wide refusedScheme;
    };
    // One set for the IE process. A second tab cannot get around it.
    CComAutoCriticalSection externalLock;
    ExternalLimits externalLimits;
    Wide handedUrl;         // The link that IE itself opens at the moment.
    DWORD handedTick = 0;

    const wchar_t* BeginExternal(const Wide& scheme)
    {
        CComCritSecLock<CComAutoCriticalSection> lock(externalLock);
        ExternalLimits& limits = externalLimits;
        const DWORD now = GetTickCount();
        if (limits.asking) return L"another question is open";
        if (limits.closed && now - limits.closed < 1500) return L"too soon";
        if (limits.refused && now - limits.refused < 30000 && limits.refusedScheme == scheme) return L"refused a moment ago";
        if (!limits.window || now - limits.window > 60000)
        {
            limits.window = now ? now : 1;
            limits.count = 0;
        }
        if (++limits.count > 5) return L"too many in a minute";
        limits.asking = true;
        return NULL;
    }

    void EndExternal(const Wide& scheme, bool allowed)
    {
        CComCritSecLock<CComAutoCriticalSection> lock(externalLock);
        ExternalLimits& limits = externalLimits;
        const DWORD now = GetTickCount();
        limits.asking = false;
        limits.closed = now ? now : 1;
        limits.refused = allowed ? 0 : limits.closed;
        limits.refusedScheme = allowed ? Wide() : scheme;
    }

    Wide ReplaceText(Wide text, const wchar_t* mark, const Wide& value)
    {
        const size_t at = text.find(mark);
        return at == Wide::npos ? text : text.replace(at, wcslen(mark), value);
    }

    // Asks in a modal dialog. The answer that a stray Enter gives is No.
    bool AskExternal(HWND view, const Wide& url, const Wide& scheme, const Wide& site, const ExternalHandler& handler)
    {
        Wide program = handler.name;
        const Wide file = FileName(handler.file);
        if (program.empty()) program = file;
        else if (!file.empty() && _wcsicmp(program.c_str(), file.c_str())) program += L" (" + file + L")";
        Wide text = JadeOptionText(site.empty() ? 671 : 670);
        text = ReplaceText(text, L"%SITE%", site);
        text += L"\r\n\r\n" + ReplaceText(JadeOptionText(672), L"%1", scheme + L":");
        text += L"\r\n" + ReplaceText(JadeOptionText(673), L"%1", ShownAddress(url));
        text += L"\r\n" + ReplaceText(JadeOptionText(674), L"%1", program);
        text += L"\r\n\r\n" + JadeOptionText(675);
        const JadeControlStyles styles;
        return ::MessageBoxW(view, text.c_str(), L"Jade", MB_YESNO | MB_ICONWARNING | MB_DEFBUTTON2 | MB_SETFOREGROUND) == IDYES;
    }

    void NoteExternal(const Wide& scheme, const wchar_t* outcome, DWORD error)
    {
        // The address can hold a name or a message, so only its type is logged.
        Trace(L"Jade external link", error, scheme + L" " + outcome);
        CComCritSecLock<CComAutoCriticalSection> lock(reportLock);
        report.external = scheme + L": " + outcome;
    }
}

// The BHO must not take this for a navigation that leaves the page.
bool IsExternalHandOff(const Wide& url)
{
    CComCritSecLock<CComAutoCriticalSection> lock(externalLock);
    return !handedUrl.empty() && GetTickCount() - handedTick < 10000 && SameUrl(handedUrl, url);
}

// |view| is a window of the tab. The tab can close while the question is open.
void OpenExternalLink(HWND view, IWebBrowser2* tabBrowser, IOleInPlaceFrame* tabFrame, const Wide& original, const Wide& site)
{
    const Wide scheme = ExternalScheme(original), url = EncodeExternal(original);
    if (const wchar_t* problem = ExternalProblem(original, scheme))
    {
        NoteExternal(scheme.empty() ? L"?" : scheme, (Wide(L"blocked: ") + problem).c_str(), ERROR_ACCESS_DENIED);
        return;
    }
    if (const wchar_t* problem = BeginExternal(scheme))
    {
        NoteExternal(scheme, (Wide(L"blocked: ") + problem).c_str(), ERROR_BUSY);
        return;
    }
    const CComPtr<IWebBrowser2> browser(tabBrowser);
    const CComPtr<IOleInPlaceFrame> frame(tabFrame);
    if (IsLowIntegrity() || JadeOS().container)
    {
        // Protected Mode has its own question and its own list of programs that
        // may start outside it. Starting one from here would go around both.
        {
            CComCritSecLock<CComAutoCriticalSection> lock(externalLock);
            handedUrl = url;
            handedTick = GetTickCount();
        }
        const HRESULT hr = browser ? Navigate(browser, url) : E_FAIL;
        EndExternal(scheme, true);
        NoteExternal(scheme, L"handed to Internet Explorer", hr);
        return;
    }
    const ExternalHandler handler = FindExternalHandler(scheme);
    const bool usable = !handler.file.empty() || !handler.name.empty();
    if (!usable || Listed(FileName(handler.file), kDangerousHandlers))
    {
        if (!usable)
        {
            const JadeControlStyles styles;
            if (frame) frame->EnableModeless(FALSE);
            ::MessageBoxW(view, ReplaceText(JadeOptionText(676), L"%1", scheme + L":").c_str(), L"Jade", MB_OK | MB_ICONINFORMATION);
            if (frame) frame->EnableModeless(TRUE);
        }
        EndExternal(scheme, false);
        NoteExternal(scheme, usable ? L"blocked: dangerous program" : L"no program", ERROR_NO_ASSOCIATION);
        return;
    }
    if (frame) frame->EnableModeless(FALSE);
    const bool allowed = AskExternal(view, url, scheme, site, handler);
    if (frame) frame->EnableModeless(TRUE);
    EndExternal(scheme, allowed);
    if (!allowed)
    {
        NoteExternal(scheme, L"refused by the user", ERROR_CANCELLED);
        return;
    }
    const INT_PTR result = reinterpret_cast<INT_PTR>(ShellExecuteW(::IsWindow(view) ? view : NULL, L"open", url.c_str(), NULL, NULL, SW_SHOWNORMAL));
    NoteExternal(scheme, result > 32 ? L"opened" : L"could not be opened", result > 32 ? ERROR_SUCCESS : static_cast<DWORD>(result));
}
