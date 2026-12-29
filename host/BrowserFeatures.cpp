#include "Frame.h"
Wide JadeUiText(const Wide& source);
WORD IeHostMajorVersion();
HRESULT ShowJadeOptions(HWND parent);
Wide JadeChromiumLabel(const char* key);

Wide JadeSetting(const wchar_t* name, const wchar_t* fallback);
bool JadeWriteSetting(const wchar_t* name, const Wide& value);
Wide FindJadeShell(const Wide& directory);
#include <atlhost.h>
#include <algorithm>
#include <cstdlib>
#include <set>

namespace
{
    enum Menu { Back = 1, Forward, MenuStop, Refresh, NewTab, SaveLink, SaveImage,
                Copy, Paste, Source, Properties, Cat, FindPage, Mobile, PrintPage, InspectElement, Options };
    const CLSID kFlash = {0xd27cdb6e, 0xae6d, 0x11cf,
        {0x96, 0xb8, 0x44, 0x45, 0x53, 0x54, 0x00, 0x00}};


    struct UiCultureAlias
    {
        LANGID id;
        const wchar_t* name;
    };

    const UiCultureAlias kLegacyUiCultures[] = {
        {0x041b, L"sk-SK"}, {0x0424, L"sl-SI"}, {0x0418, L"ro-RO"},
        {0x0402, L"bg-BG"}, {0x041a, L"hr-HR"},
        {0x081a, L"sr-Latn-CS"}, {0x0c1a, L"sr-Cyrl-CS"},
        {0x241a, L"sr-Latn-RS"}, {0x281a, L"sr-Cyrl-RS"}
    };

    Wide ResolveUiCulture(LANGID language)
    {
        const LCID locale = MAKELCID(language, SORT_DEFAULT);
        // Keep the pre-Vista Serbian country code and its script distinction.
        if (language == 0x081a) return L"sr-Latn-CS";
        if (language == 0x0c1a) return L"sr-Cyrl-CS";
        typedef int (WINAPI* LocaleName)(LCID, LPWSTR, int, DWORD);
        const LocaleName toName = reinterpret_cast<LocaleName>(
            ::GetProcAddress(::GetModuleHandleW(L"kernel32.dll"), "LCIDToLocaleName"));
        wchar_t name[85] = {0};
        if (toName && toName(locale, name, 85, 0) > 1)
            return name;
        for (size_t i = 0; i < sizeof(kLegacyUiCultures) / sizeof(kLegacyUiCultures[0]); ++i)
            if (kLegacyUiCultures[i].id == language) return kLegacyUiCultures[i].name;
        wchar_t code[16] = {0}, country[16] = {0};
        if (::GetLocaleInfoW(locale, LOCALE_SISO639LANGNAME, code, 16) <= 1)
            return L"en-US";
        Wide result(code);
        if (::GetLocaleInfoW(locale, LOCALE_SISO3166CTRYNAME, country, 16) > 1)
            result += Wide(L"-") + country;
        return result;
    }

    class NativeMenuText
    {
    public:
        NativeMenuText()
        {
            const LANGID language = ::GetUserDefaultUILanguage();
            culture_ = UserUiCulture();
            wchar_t directory[MAX_PATH] = {0};
            const UINT length = ::GetSystemDirectoryW(directory, MAX_PATH);
            if (!length || length >= MAX_PATH) return;
            const Wide system = Wide(directory) + L"\\";
            ReadModule(system + culture_ + L"\\ieframe.dll.mui");

            if (culture_ == L"sr-Latn-CS" || culture_ == L"sr-Cyrl-CS")
            {
                const Wide script = culture_.substr(0, 8);
                ReadModule(system + script + L"RS\\ieframe.dll.mui");
                ReadModule(system + script + L"SP\\ieframe.dll.mui");
                ReadModule(system + L"sr-SP\\ieframe.dll.mui");
            }
            wchar_t langid[5] = {0};
            _snwprintf_s(langid, 5, _TRUNCATE, L"%04x", static_cast<unsigned>(language));
            ReadModule(system + L"mui\\" + langid + L"\\shdoclc.dll");
            ReadModule(system + L"ieframe.dll.mui");
            // Loading the neutral IE module also enables Windows MUI lookup.
            ReadModule(system + L"ieframe.dll");
            ReadModule(system + L"shdoclc.dll");
        }

        Wide Get(UINT nativeCommand, const wchar_t* fallback) const
        {
            std::map<UINT, Wide>::const_iterator text = labels_.find(nativeCommand);
            return text == labels_.end() ? Wide(fallback) : text->second;
        }

        Wide CatLabel() const
        {
            struct Translation { const wchar_t* prefix; const wchar_t* label; };
            static const Translation translations[] = {
            {L"sk", L"Blokova\u0165 reklamy na tomto webe (Cat)"},
            {L"sl", L"Blokiraj oglase na tem spletnem mestu (Cat)"},
            {L"ro", L"Blocheaz\u0103 reclamele pe acest site (Cat)"},
            {L"bg", L"\u0411\u043b\u043e\u043a\u0438\u0440\u0430\u0439 \u0440\u0435\u043a\u043b\u0430\u043c\u0438\u0442\u0435 \u043d\u0430 \u0442\u043e\u0437\u0438 \u0441\u0430\u0439\u0442 (Cat)"},
            {L"hr", L"Blokiraj oglase na ovom web-mjestu (Cat)"},
            {L"sr-Latn", L"Blokiraj oglase na ovom sajtu (Cat)"},
            {L"sr-Cyrl", L"\u0411\u043b\u043e\u043a\u0438\u0440\u0430\u0458 \u043e\u0433\u043b\u0430\u0441\u0435 \u043d\u0430 \u043e\u0432\u043e\u043c \u0441\u0430\u0458\u0442\u0443 (Cat)"},
            {L"it", L"Blocca gli annunci su questo sito (Cat)"},
            {L"de", L"Werbung auf dieser Website blockieren (Cat)"},
            {L"ru", L"\u0411\u043b\u043e\u043a\u0438\u0440\u043e\u0432\u0430\u0442\u044c \u0440\u0435\u043a\u043b\u0430\u043c\u0443 \u043d\u0430 \u0441\u0430\u0439\u0442\u0435 (Cat)"},
            {L"pl", L"Blokuj reklamy w tej witrynie (Cat)"},
            };
            for (size_t i = 0; i < sizeof(translations) / sizeof(translations[0]); ++i)
                if (HasPrefix(culture_, translations[i].prefix)) return translations[i].label;
            return L"Block ads on this site (Cat)";
        }

    private:
        bool Complete() const { return labels_.size() == 11; }

        void ReadModule(const Wide& file)
        {
            if (Complete()) return;
            HMODULE resource = ::LoadLibraryExW(file.c_str(), NULL, LOAD_LIBRARY_AS_DATAFILE);
            if (!resource) return;
            const UINT menus[] = {24641, 908, 24640};
            for (size_t i = 0; i < sizeof(menus) / sizeof(menus[0]) && !Complete(); ++i)
            {
                HMENU menu = ::LoadMenuW(resource, MAKEINTRESOURCEW(menus[i]));
                if (!menu) continue;
                ReadMenu(menu);
                ::DestroyMenu(menu);
            }
            ::FreeLibrary(resource);
        }

        void ReadMenu(HMENU menu)
        {
            for (int position = 0, count = ::GetMenuItemCount(menu); position < count; ++position)
            {
                HMENU child = ::GetSubMenu(menu, position);
                if (child) { ReadMenu(child); continue; }
                UINT command = ::GetMenuItemID(menu, position);
                if (command == 6041 || command == 2300) command = 6042;
                switch (command)
                {
                case 2282: case 2283: case 2138: case 6042: case 2435:
                case 2268: case 2270: case 15: case 26: case 2139: case 28:
                    break;
                default:
                    continue;
                }
                if (labels_.count(command)) continue;
                wchar_t text[256];
                if (!::GetMenuStringW(menu, position, text, 256, MF_BYPOSITION))
                    continue;
                const Wide label(text);
                labels_[command] = label.substr(0, label.find(L'\t'));
            }
        }

        Wide culture_;
        std::map<UINT, Wide> labels_;
    };

    bool Number(const std::string& field, int& number)
    {
        if (field.empty() || field.size() > 8) return false;
        char* end = NULL;
        long value = std::strtol(field.c_str(), &end, 10);
        if (*end || value < -100000 || value > 100000) return false;
        number = static_cast<int>(value);
        return true;
    }

    bool Split(const std::string& input, size_t count, std::vector<std::string>& fields)
    {
        size_t start = 0;
        for (size_t i = 1; i < count; ++i)
        {
            const size_t end = input.find('|', start);
            if (end == std::string::npos) return false;
            fields.push_back(input.substr(start, end - start));
            start = end + 1;
        }
        fields.push_back(input.substr(start));
        return true;
    }

    HRESULT SetFlashProperty(IDispatch* object, const wchar_t* name, const wchar_t* value)
    {
        DISPID id = 0, put = DISPID_PROPERTYPUT;
        LPOLESTR property = const_cast<LPOLESTR>(name);
        HRESULT result = object->GetIDsOfNames(IID_NULL, &property, 1, LOCALE_USER_DEFAULT, &id);
        if (FAILED(result)) return result;
        CComVariant arg(value);
        DISPPARAMS params = {&arg, &put, 1, 1};
        return object->Invoke(id, IID_NULL, LOCALE_USER_DEFAULT, DISPATCH_PROPERTYPUT,
                              &params, NULL, NULL, NULL);
    }

    bool FlashPermitted(REFCLSID clsid)
    {
        wchar_t guid[40];
        if (!StringFromGUID2(clsid, guid, 40)) return false;
        const Wide key = Wide(L"SOFTWARE\\Microsoft\\Internet Explorer\\ActiveX Compatibility\\") + guid;
        const HKEY hives[] = {HKEY_LOCAL_MACHINE, HKEY_CURRENT_USER};
        for (unsigned i = 0; i < 2; ++i)
        {
            HKEY handle;
            LONG result = RegOpenKeyExW(hives[i], key.c_str(), 0, KEY_QUERY_VALUE, &handle);
            if (result == ERROR_FILE_NOT_FOUND || result == ERROR_PATH_NOT_FOUND) continue;
            if (result != ERROR_SUCCESS) return false;
            DWORD flags = 0, type = 0, size = sizeof(flags);
            result = RegQueryValueExW(handle, L"Compatibility Flags", NULL, &type,
                                      reinterpret_cast<BYTE*>(&flags), &size);
            RegCloseKey(handle);
            if (result == ERROR_FILE_NOT_FOUND) continue;
            if (result != ERROR_SUCCESS || type != REG_DWORD || (flags & 0x400))
                return false;
        }
        return true;
    }

    HWND StartFlash(HWND parent, const Wide& movie)
    {
        if (!FlashPermitted(kFlash) || !AtlAxWinInit())
            return NULL;
        wchar_t id[40];
        if (!StringFromGUID2(kFlash, id, 40)) return NULL;
        CAxWindow window;
        RECT empty = {0};
        HWND view = window.Create(parent, empty, NULL, WS_CHILD | WS_CLIPSIBLINGS);
        if (!view) return NULL;
        CComPtr<IDispatch> control;
        if (FAILED(window.CreateControl(id)) || FAILED(window.QueryControl(&control)) ||
            FAILED(SetFlashProperty(control, L"AllowScriptAccess", L"never")) ||
            FAILED(SetFlashProperty(control, L"AllowNetworking", L"none")) ||
            FAILED(SetFlashProperty(control, L"Movie", movie.c_str())))
        {
            window.DestroyWindow();
            return NULL;
        }
        return view;
    }

    void MoveFlash(HWND view, HWND shell, HWND parent, int* rect, bool visible)
    {
        RECT client;
        if (!visible || !shell || !GetClientRect(shell, &client))
        {
            ShowWindow(view, SW_HIDE);
            return;
        }
        RECT box = {rect[0], rect[1], rect[0] + rect[2], rect[1] + rect[3]}, intersection;
        if (!IntersectRect(&intersection, &client, &box))
        {
            ShowWindow(view, SW_HIDE);
            return;
        }
        OffsetRect(&intersection, -box.left, -box.top);
        HRGN clip = CreateRectRgnIndirect(&intersection);
        if (clip && !SetWindowRgn(view, clip, TRUE)) DeleteObject(clip);
        POINT origin = {box.left, box.top};
        MapWindowPoints(shell, parent, &origin, 1);
        SetWindowPos(view, HWND_TOP, origin.x, origin.y, rect[2], rect[3],
                     SWP_NOACTIVATE | SWP_SHOWWINDOW);
        CComPtr<IOleInPlaceObject> object;
        CAxWindow container(view);
        if (SUCCEEDED(container.QueryControl(&object)) && object)
        {
            RECT bounds = {0, 0, rect[2], rect[3]};
            object->SetObjectRects(&bounds, &intersection);
        }
    }

    std::string Site(const Wide& url)
    {
        if (!IsWebUrl(url)) return std::string();
        size_t begin = url.find(L"://") + 3;
        const Wide authority = url.substr(begin, url.find_first_of(L"/?#", begin) - begin);
        size_t userinfo = authority.rfind(L'@');
        Wide name = userinfo == Wide::npos ? authority : authority.substr(userinfo + 1);
        if (name.empty() || name[0] == L'[') return std::string();
        name = name.substr(0, name.find(L':'));
        std::string host = EncodeUtf8(name);
        if (!host.empty() && host[host.size() - 1] == '.') host.erase(host.size() - 1);
        for (size_t i = 0; i < host.size(); ++i)
            if (host[i] >= 'A' && host[i] <= 'Z') host[i] += 'a' - 'A';
        if (host.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789-.") != std::string::npos)
            return std::string();
        return host;
    }

    bool ReadWhitelist(const Wide& path, std::set<std::string>& hosts)
    {
        Handle file(CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE,
                                NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL));
        if (!file.valid()) return GetLastError() == ERROR_FILE_NOT_FOUND;
        DWORD size = GetFileSize(file.get(), NULL);
        if (size > 1024 * 1024) return false;
        std::string bytes(size, '\0');
        DWORD read = 0;
        if (size && (!ReadFile(file.get(), &bytes[0], size, &read, NULL) || read != size))
            return false;
        size_t start = 0;
        while (start < bytes.size())
        {
            const size_t end = bytes.find_first_of("\r\n", start);
            const std::string host = bytes.substr(start, end - start);
            if (!host.empty()) hosts.insert(host);
            if (end == std::string::npos) break;
            start = end + 1;
        }
        return true;
    }

    bool SaveWhitelist(const Wide& path, const std::set<std::string>& hosts)
    {
        const Wide nonce = NewTicket();
        if (nonce.empty()) return false;
        const Wide temporary = path + L"." + nonce + L".tmp";
        Handle file(CreateFileW(temporary.c_str(), GENERIC_WRITE, 0, NULL,
                                CREATE_NEW, FILE_ATTRIBUTE_NORMAL, NULL));
        if (!file.valid()) return false;
        bool written = true;
        for (std::set<std::string>::const_iterator it = hosts.begin(); it != hosts.end(); ++it)
        {
            const std::string line = *it + "\n";
            DWORD size = 0;
            if (!WriteFile(file.get(), line.data(), static_cast<DWORD>(line.size()), &size, NULL) ||
                size != line.size())
            {
                written = false;
                break;
            }
        }
        file.reset();
        if (written && MoveFileExW(temporary.c_str(), path.c_str(),
                                   MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
            return true;
        DeleteFileW(temporary.c_str());
        return false;
    }
}

Wide UserUiCulture()
{
    typedef BOOL (WINAPI* PreferredLanguages)(DWORD, PULONG, PWSTR, PULONG);
    const auto preferred = reinterpret_cast<PreferredLanguages>(::GetProcAddress(
        ::GetModuleHandleW(L"kernel32.dll"), "GetUserPreferredUILanguages"));
    ULONG count = 0, size = 0;
    if (preferred && preferred(8 /* MUI_LANGUAGE_NAME */, &count, NULL, &size) &&
        count && size > 1 && size <= 32768)
    {
        std::vector<wchar_t> list(size);
        if (preferred(8, &count, &list[0], &size) && list[0])
            return Wide(&list[0]);
    }

    CRegKey desktop;
    wchar_t overrideId[32] = {};
    DWORD type = 0, bytes = sizeof(overrideId) - sizeof(wchar_t);
    if (desktop.Open(HKEY_CURRENT_USER, L"Control Panel\\Desktop", KEY_QUERY_VALUE) == ERROR_SUCCESS &&
        desktop.QueryValue(L"MultiUILanguageId", &type, overrideId, &bytes) == ERROR_SUCCESS &&
        (type == REG_SZ || type == REG_MULTI_SZ))
    {
        wchar_t* end = NULL;
        const unsigned long id = wcstoul(overrideId, &end, 16);
        if (id && id <= 0xffff && end != overrideId && !*end &&
            IsValidLocale(MAKELCID(id, SORT_DEFAULT), LCID_SUPPORTED))
            return ResolveUiCulture(static_cast<LANGID>(id));
    }
    const LANGID language = ::GetUserDefaultUILanguage();
    const LCID regional = ::GetUserDefaultLCID();
    if (!language || PRIMARYLANGID(language) == PRIMARYLANGID(LANGIDFROMLCID(regional)))
        return ResolveUiCulture(LANGIDFROMLCID(regional));
    return ResolveUiCulture(language);
}

bool FrameControl::CanHostFlash() const
{
    HKEY handle;
    const wchar_t* key =
        L"CLSID\\{D27CDB6E-AE6D-11CF-96B8-444553540000}\\InprocServer32";
    if (RegOpenKeyExW(HKEY_CLASSES_ROOT, key, 0, KEY_QUERY_VALUE, &handle) != ERROR_SUCCESS)
        return false;
    RegCloseKey(handle);
    return FlashPermitted(kFlash);
}

void FrameControl::ClearFlash()
{
    std::map<std::string, HWND> windows;
    windows.swap(flash_);
    for (std::map<std::string, HWND>::iterator it = windows.begin(); it != windows.end(); ++it)
        ::DestroyWindow(it->second);
}

bool FrameControl::HandleBrowserFeature(const std::string& event, const std::string& payload)
{
    if (event == "FLASH_CLEAR") { ClearFlash(); return true; }
    std::vector<std::string> fields;
    if (event == "CONTEXT_MENU" || event == "CONTEXT_MENU_INSPECT" || event == "CONTEXT_MENU_FIND")
    {
        if (Split(payload, event == "CONTEXT_MENU_FIND" ? 9 : event == "CONTEXT_MENU_INSPECT" ? 8 : 6, fields)) ShowBrowserMenu(fields);
        return true;
    }
    if (event == "SCROLL_METRICS")
    {
        if (Split(payload, 6, fields)) UpdateScrollbars(fields);
        return true;
    }
    const bool create = event == "FLASH_CREATE";
    const bool move = event == "FLASH_MOVE";
    if (!create && !move && event != "FLASH_DESTROY") return false;
    if (!Split(payload, create || move ? 6 : 1, fields)) return true;
    const std::string& id = fields[0];
    if (id.empty() || id.size() > 32 || id.find_first_not_of("0123456789") != std::string::npos)
        return true;
    std::map<std::string, HWND>::iterator view = flash_.find(id);
    if (!create && !move)
    {
        if (view != flash_.end())
        {
            const HWND window = view->second;
            flash_.erase(view);
            ::DestroyWindow(window);
        }
        return true;
    }

    int rect[4];
    for (unsigned i = 0; i < 4; ++i)
        if (!Number(fields[i + 1], rect[i])) return true;
    HWND window = view == flash_.end() ? NULL : view->second;
    if (rect[2] <= 0 || rect[3] <= 0 || !child_)
    {
        if (window) ::ShowWindow(window, SW_HIDE);
        else if (create) SendCommand("FLASH_UNAVAILABLE|" + id);
        return true;
    }
    if (create && !window && flash_.size() < 32)
    {
        Wide movie;
        if (DecodeUtf8(fields[5], movie) && IsDownloadUrl(movie))
        {
            const size_t path = movie.find(L'/', 17);
            if (path != Wide::npos && HasPrefix(movie.substr(path), L"/flash/"))
                window = StartFlash(m_hWnd, movie);
        }
        if (window)
            flash_[id] = window;
        else
            SendCommand("FLASH_UNAVAILABLE|" + id);
    }
    if (window) MoveFlash(window, child_, m_hWnd, rect, create || fields[5] == "1");
    return true;
}

void FrameControl::ShowBrowserMenu(const std::vector<std::string>& fields)
{
    int x, y;
    Wide link, image;
    if (!Number(fields[0], x) || !Number(fields[1], y) ||
        !DecodeUtf8(fields[2], link) || !DecodeUtf8(fields[3], image))
        return;
    const bool editable = fields[4] == "1";
    const std::string site = Site(currentUrl_);
    const bool vega = FindJadeShell(ModuleDirectory()).find(L"\\vega\\vega.exe") != Wide::npos;
    const Wide legacy = profile_ + L"\\adblock_whitelist.txt";
    std::set<std::string> disabled;
    const Wide whitelist = vega ? profile_ + L"\\cat_whitelist.txt" : legacy;
    const Wide source = PackagedFileExists(whitelist) ? whitelist : legacy;
    const bool saved = vega && JadeSetting(L"CatSettingsSaved",L"0") == L"1";
    const bool global = !vega || JadeSetting(L"CatEnabled",L"1") != L"0";
    const bool canToggle = global && !site.empty() && !profile_.empty() &&
                           (saved || ReadWhitelist(source, disabled));
    const auto parseLines = [](const Wide& value) {
        std::set<std::string> entries;
        for (size_t pos = 0; pos < value.size(); )
        {
            const size_t end = value.find_first_of(L"\r\n", pos);
            if (end != pos) entries.insert(EncodeUtf8(value.substr(pos, end - pos)));
            if (end == Wide::npos) break;
            pos = end + 1;
        }
        return entries;
    };
    const auto saveLines = [](const wchar_t* name, const std::set<std::string>& values) {
        Wide lines;
        for (const auto& value : values)
        {
            Wide text;
            if (!DecodeUtf8(value, text)) return false;
            lines += text + L"\r\n";
        }
        return JadeWriteSetting(name, lines);
    };
    if (saved)
        disabled = parseLines(JadeSetting(L"CatDomains",L""));
    auto mobile = parseLines(JadeSetting(L"MobileDomains",L""));
    const NativeMenuText menuText;
    HMENU menu = ::CreatePopupMenu();
    if (!menu) return;
    ::AppendMenuW(menu, MF_STRING | (canGoBack_ ? 0 : MF_GRAYED), Back, menuText.Get(2282, L"&Back").c_str());
    ::AppendMenuW(menu, MF_STRING | (canGoForward_ ? 0 : MF_GRAYED), Forward, menuText.Get(2283, L"&Forward").c_str());
    ::AppendMenuW(menu, MF_STRING, MenuStop, menuText.Get(2138, L"&Stop").c_str());
    ::AppendMenuW(menu, MF_STRING, Refresh, menuText.Get(6042, L"&Refresh").c_str());
    ::AppendMenuW(menu, MF_SEPARATOR, 0, NULL);
    ::AppendMenuW(menu, MF_STRING | (owner_ && IsWebUrl(link) ? 0 : MF_GRAYED), NewTab, menuText.Get(2435, L"Open Link in New &Tab").c_str());
    ::AppendMenuW(menu, MF_STRING | (IsWebUrl(link) ? 0 : MF_GRAYED), SaveLink, menuText.Get(2268, L"Save Target &As...").c_str());
    ::AppendMenuW(menu, MF_STRING | (IsWebUrl(image) ? 0 : MF_GRAYED), SaveImage, menuText.Get(2270, L"Save &Picture As...").c_str());
    ::AppendMenuW(menu, MF_SEPARATOR, 0, NULL);
    ::AppendMenuW(menu, MF_STRING | (!fields.back().empty() || editable ? 0 : MF_GRAYED), Copy, menuText.Get(15, L"&Copy").c_str());
    ::AppendMenuW(menu, MF_STRING | (editable ? 0 : MF_GRAYED), Paste, menuText.Get(26, L"&Paste").c_str());
    const Wide printText = JadeChromiumLabel("Print");
    ::AppendMenuW(menu, MF_STRING, PrintPage, printText.empty() ? L"&Print..." : printText.c_str());
    Wide find;
    if (fields.size() != 9 || !DecodeUtf8(fields[7], find) || find.empty())
        find = JadeChromiumLabel("Find");
    ::AppendMenuW(menu, MF_STRING, FindPage, find.empty() ? L"&Find..." : find.c_str());
    ::AppendMenuW(menu, MF_STRING, Source, menuText.Get(2139, L"View &Source").c_str());
    ::AppendMenuW(menu, MF_STRING, Properties, menuText.Get(28, L"P&roperties").c_str());
    ::AppendMenuW(menu, MF_SEPARATOR, 0, NULL);
#if !defined(BUILD_LEGACY_X64) && !defined(BUILD_LEGACY_IE6)
    if (IeHostMajorVersion() >= 9)
        ::AppendMenuW(menu, MF_STRING, Options, JadeUiText(L"Jade Options").c_str());
#endif
    const bool block = canToggle && !disabled.count(site);
    ::AppendMenuW(menu, MF_STRING | (canToggle ? 0 : MF_GRAYED) | (block ? MF_CHECKED : 0),
                     Cat, menuText.CatLabel().c_str());
    if (vega && !site.empty())
    {
        const Wide lang = UserUiCulture();
        const wchar_t* mobileLabel = HasPrefix(lang,L"pl") ? L"Wersja mobilna" : HasPrefix(lang,L"de") ?
            L"Mobile Website" : HasPrefix(lang,L"ru") ? L"\u041c\u043e\u0431\u0438\u043b\u044c\u043d\u0430\u044f \u0432\u0435\u0440\u0441\u0438\u044f" :
            HasPrefix(lang,L"it") ? L"Sito mobile" : L"Mobile site";
        ::AppendMenuW(menu, MF_STRING | (mobile.count(site) ? MF_CHECKED : 0), Mobile, mobileLabel);
    }
    Wide inspect;
    if (fields.size() >= 8 && DecodeUtf8(fields[6], inspect) && !inspect.empty())
    {
        ::AppendMenuW(menu, MF_SEPARATOR, 0, NULL);
        ::AppendMenuW(menu, MF_STRING, InspectElement, inspect.c_str());
    }
    const HWND frame = ::GetAncestor(m_hWnd, GA_ROOT);
    if (frame) ::SetForegroundWindow(frame);
    // Give the modal menu loop the keyboard queue that receives Escape.
    const HWND owner = m_hWnd;
    GUITHREADINFO input = {sizeof(input)};
    const bool pageFocused = child_ && ::GetGUIThreadInfo(0, &input) &&
        (input.hwndFocus == child_ || ::IsChild(child_, input.hwndFocus));
    const bool tracking = ::SetPropW(owner, L"Jade.PageMenu", menu) != FALSE;
    if (tracking && pageFocused) ::SetFocus(owner);
    const UINT command = ::IsWindow(owner) ? ::TrackPopupMenuEx(menu,
        TPM_RETURNCMD | TPM_NONOTIFY | TPM_RIGHTBUTTON, x, y, owner, NULL) : 0;
    if (tracking && ::GetPropW(owner, L"Jade.PageMenu") == menu)
    {
        ::RemovePropW(owner, L"Jade.PageMenu");
        if (pageFocused && ::GetFocus() == owner && OwnsSession())
            ::PostMessageW(owner, WM_APP + 37, 1, 0); // guarded automatic restore
    }
    ::DestroyMenu(menu);
    if (!m_hWnd) return;
    ::PostMessageW(m_hWnd, WM_NULL, 0, 0);
    switch (command)
    {
    case Options: ShowJadeOptions(frame); return;
    case Mobile:
        if (!mobile.erase(site)) mobile.insert(site);
        saveLines(L"MobileDomains", mobile);
        break;
    case FindPage: SendCommand("FIND_PAGE"); break;
    case Back: RunBrowserCommand("GO_BACK"); break;
    case Forward: RunBrowserCommand("GO_FORWARD"); break;
    case PrintPage: SendCommand("PRINT_PAGE"); break;
    case InspectElement: SendCommand("INSPECT_ELEMENT|" + fields[5]); break;
    case MenuStop: SendCommand("STOP"); break;
    case Refresh: RunBrowserCommand("RELOAD"); break;
    case NewTab: if (owner_) owner_->OpenPopup(ticket_, link); break;
    case SaveLink: SendCommand("SAVE|" + EncodeUtf8(link)); break;
    case SaveImage: SendCommand("SAVE|" + EncodeUtf8(image)); break;
    case Copy: SendCommand("COPY"); break;
    case Paste: SendCommand("PASTE"); break;
    case Source: SendCommand("VIEW_SOURCE"); break;
    case Properties:
        ::MessageBoxW(m_hWnd, (L"Address: " + currentUrl_ +
          (tlsSummary_.empty() ? Wide() : L"\nTLS: " + tlsSummary_) +
          (link.empty() ? Wide() : L"\nLink: " + link) +
          (image.empty() ? Wide() : L"\nImage: " + image)).c_str(),
          L"Properties", MB_OK | MB_ICONINFORMATION);
        break;
    case Cat:
        if (!canToggle) break;
        if (block) disabled.insert(site);
        else disabled.erase(site);
        if (vega && saveLines(L"CatDomains", disabled) && JadeWriteSetting(L"CatSettingsSaved",L"1")) break;
        if (SaveWhitelist(whitelist, disabled)) SendCommand(vega ? "CAT_RELOAD" : "ADBLOCK_RELOAD");
        else ::MessageBoxW(m_hWnd, JadeUiText(L"Could not update the Cat whitelist.").c_str(), L"Jade",
                           MB_OK | MB_ICONEXCLAMATION);
        break;
    }
}

namespace
{
    void SetScrollAxis(HWND window, int axis, int extent, int page, int position)
    {
        SCROLLINFO info = {sizeof(info), SIF_RANGE | SIF_PAGE | SIF_POS};
        info.nMax = (std::max)(0, extent - 1);
        info.nPage = static_cast<UINT>((std::min)((std::max)(1, page), info.nMax + 1));
        info.nPos = (std::max)(0, (std::min)(position, info.nMax + 1 - static_cast<int>(info.nPage)));
        ::SetScrollInfo(window, axis, &info, TRUE);
        ::ShowScrollBar(window, axis, extent > page);
    }
}

void FrameControl::ResetScrollbars()
{
    if (!m_hWnd) return;
    SetScrollAxis(m_hWnd, SB_HORZ, 0, 0, 0);
    SetScrollAxis(m_hWnd, SB_VERT, 0, 0, 0);
}

void FrameControl::UpdateScrollbars(const std::vector<std::string>& fields)
{
    if (fields.size() != 6) return;
    int metrics[6];
    for (size_t i = 0; i < fields.size(); ++i)
    {
        if (fields[i].empty() || fields[i].size() > 10 ||
            fields[i].find_first_not_of("0123456789") != std::string::npos)
            return;
        const long value = std::strtol(fields[i].c_str(), NULL, 10);
        if (value < 0 || value > 1000000000L) return;
        metrics[i] = static_cast<int>(value);
    }
    SetScrollAxis(m_hWnd, SB_HORZ, metrics[0], metrics[2], metrics[4]);
    SetScrollAxis(m_hWnd, SB_VERT, metrics[1], metrics[3], metrics[5]);
}

LRESULT FrameControl::OnScroll(UINT message, WPARAM action, LPARAM origin, BOOL& handled)
{
    if (origin)
    {
        handled = FALSE;
        return 0;
    }
    if (!pipeConnected_) return 0;

    const int axis = message == WM_VSCROLL ? SB_VERT : SB_HORZ;
    const int otherAxis = axis == SB_VERT ? SB_HORZ : SB_VERT;
    SCROLLINFO info = {sizeof(info), SIF_ALL};
    SCROLLINFO other = {sizeof(other), SIF_POS};
    if (!::GetScrollInfo(m_hWnd, axis, &info))
        return 0;
    // The perpendicular scrollbar may be hidden. Its scroll offset is zero.
    ::GetScrollInfo(m_hWnd, otherAxis, &other);
    const int maximum = (std::max)(0, info.nMax - static_cast<int>(info.nPage) + 1);
    int target = info.nPos;
    switch (LOWORD(action))
    {
    case SB_LINEUP: target -= 40; break;
    case SB_LINEDOWN: target += 40; break;
    case SB_PAGEUP: target -= static_cast<int>(info.nPage); break;
    case SB_PAGEDOWN: target += static_cast<int>(info.nPage); break;
    case SB_TOP: target = 0; break;
    case SB_BOTTOM: target = maximum; break;
    case SB_THUMBTRACK: target = info.nTrackPos; break;
    case SB_THUMBPOSITION: return 0;  // The thumb track already sent the final position.
    default: return 0;
    }
    target = (std::max)(0, (std::min)(maximum, target));
    if (target == info.nPos) return 0;
    const int x = axis == SB_HORZ ? target : other.nPos;
    const int y = axis == SB_VERT ? target : other.nPos;
    char command[64];
    _snprintf_s(command, sizeof(command), _TRUNCATE, "SCROLL_TO|%d|%d", x, y);
    if (SendCommand(command)) ::SetScrollPos(m_hWnd, axis, target, TRUE);
    return 0;
}
