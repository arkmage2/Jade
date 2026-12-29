// The Privacy & Security page of Jade Options. It edits JadePermissions.json,
// the same file in which Vega stores the answers to its prompts.
#define ISOLATION_AWARE_ENABLED 1
#include "Frame.h"
#include <commctrl.h>
#include <prsht.h>
#include <comdef.h>
#include <algorithm>
#include <map>
#include <set>
#include <vector>

std::vector<Wide> JadeProfiles();
Wide JadeOptionText(UINT id);
void UseJadeDialogFont(HWND dialog);
bool JadeWriteSetting(const wchar_t* name, const Wide& value);

namespace
{
    typedef std::map<Wide, bool> Decisions;
    typedef std::map<Wide, Decisions> Sites;
    // True allows, false blocks, and a missing kind asks.

    struct Kind { UINT control; const wchar_t* name; const wchar_t* also; bool anyScheme; };
    const Kind kinds[] = {
        {571, L"Mic", NULL, false},
        {572, L"Camera", NULL, false},
        {573, L"Location", L"LocationApprox", false},
        {574, L"Notifications", NULL, false},
        {575, L"Screen", NULL, false},
        {576, L"Popups", NULL, true},
    };
    const size_t kMaxFile = 1024 * 1024;

    // Reads {"https://site": {"Mic": true}}, the only shape Vega writes. Any
    // other content fails, so that a save never drops what is not understood.
    class Reader
    {
    public:
        explicit Reader(const Wide& text) : text_(text) {}
        bool Read(Sites& sites)
        {
            const bool ok = Object([&](const Wide& site)
            {
                Decisions& entry = sites[site];
                return Object([&](const Wide& kind)
                {
                    bool allowed = false;
                    if (Word(L"true")) allowed = true;
                    else if (!Word(L"false")) return false;
                    entry[kind] = allowed;
                    return true;
                });
            });
            Space();
            return ok && at_ == text_.size();
        }

    private:
        void Space()
        {
            while (at_ < text_.size() && wcschr(L" \t\r\n", text_[at_])) ++at_;
        }
        bool Take(wchar_t ch)
        {
            Space();
            if (at_ >= text_.size() || text_[at_] != ch) return false;
            ++at_;
            return true;
        }
        bool Word(const wchar_t* word)
        {
            Space();
            const size_t length = wcslen(word);
            if (text_.compare(at_, length, word)) return false;
            at_ += length;
            return true;
        }
        bool String(Wide& value)
        {
            if (!Take(L'"')) return false;
            for (value.clear(); at_ < text_.size(); ++at_)
            {
                wchar_t ch = text_[at_];
                if (ch == L'"') { ++at_; return true; }
                if (ch == L'\\')
                {
                    if (++at_ >= text_.size()) return false;
                    ch = text_[at_];
                    if (ch == L'u')
                    {
                        if (at_ + 4 >= text_.size()) return false;
                        wchar_t* end = NULL;
                        const Wide hex = text_.substr(at_ + 1, 4);
                        ch = static_cast<wchar_t>(wcstoul(hex.c_str(), &end, 16));
                        if (*end) return false;
                        at_ += 4;
                    }
                    else if (ch != L'"' && ch != L'\\' && ch != L'/') return false;
                }
                value += ch;
            }
            return false;
        }
        template <class Value> bool Object(const Value& value)
        {
            if (!Take(L'{')) return false;
            if (Take(L'}')) return true;
            do
            {
                Wide key;
                if (!String(key) || !Take(L':') || !value(key)) return false;
            }
            while (Take(L','));
            return Take(L'}');
        }
        const Wide& text_;
        size_t at_ = 0;
    };

    Wide Quoted(const Wide& value)
    {
        Wide text = L"\"";
        for (wchar_t ch : value)
        {
            wchar_t code[8];
            if (ch >= 0x20 && ch < 0x7F && ch != L'"' && ch != L'\\' && ch != L'<') { text += ch; continue; }
            swprintf_s(code, L"\\u%04X", ch);
            text += code;
        }
        return text + L"\"";
    }

    Wide Serialize(const Sites& sites)
    {
        Wide text = L"{";
        for (const auto& site : sites)
        {
            if (text.size() > 1) text += L",";
            text += Quoted(site.first) + L":{";
            bool first = true;
            for (const auto& entry : site.second)
            {
                if (!first) text += L",";
                first = false;
                text += Quoted(entry.first) + (entry.second ? L":true" : L":false");
            }
            text += L"}";
        }
        return text + L"}";
    }

    DWORD LoadOnce(const Wide& path, Sites& sites)
    {
        sites.clear();
        Handle file(CreateFileW(path.c_str(), GENERIC_READ,
            FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING,
            FILE_FLAG_OPEN_REPARSE_POINT, NULL));
        if (!file.valid())
        {
            const DWORD err = GetLastError();
            return err == ERROR_FILE_NOT_FOUND ? ERROR_SUCCESS : err;
        }
        LARGE_INTEGER size = {};
        if (!GetFileSizeEx(file.get(), &size)) return GetLastError();
        if (size.QuadPart > static_cast<LONGLONG>(kMaxFile)) return ERROR_FILE_TOO_LARGE;
        std::string bytes(static_cast<size_t>(size.QuadPart), '\0');
        DWORD read = 0;
        if (!bytes.empty() && !ReadFile(file.get(), &bytes[0], static_cast<DWORD>(bytes.size()), &read, NULL))
            return GetLastError();
        // DecodeUtf8 is for addresses and refuses line breaks.
        const int count = static_cast<int>(bytes.size());
        const int length = MultiByteToWideChar(CP_UTF8, 0, bytes.data(), count, NULL, 0);
        Wide text(length > 0 ? length : 0, L'\0');
        if (length > 0) MultiByteToWideChar(CP_UTF8, 0, bytes.data(), count, &text[0], length);
        if (read != bytes.size() || !Reader(text).Read(sites))
        {
            sites.clear();
            return ERROR_INVALID_DATA;
        }
        return ERROR_SUCCESS;
    }

    DWORD Load(const Wide& path, Sites& sites)
    {
        // Vega can be replacing the file at this moment.
        for (int attempt = 0;; ++attempt)
        {
            const DWORD err = LoadOnce(path, sites);
            if (attempt == 10 || (err != ERROR_ACCESS_DENIED && err != ERROR_SHARING_VIOLATION)) return err;
            Sleep(20);
        }
    }

    DWORD Save(const Wide& path, const Sites& sites)
    {
        // Quoted() leaves only ASCII. EncodeUtf8 would refuse a long list.
        const Wide text = Serialize(sites);
        const std::string bytes(text.begin(), text.end());
        if (bytes.size() > kMaxFile) return ERROR_FILE_TOO_LARGE;
        const Wide temp = path + L"." + NewTicket() + L".tmp";
        DWORD err = ERROR_SUCCESS, written = 0;
        {
            Handle file(CreateFileW(temp.c_str(), GENERIC_WRITE, 0, NULL, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, NULL));
            if (!file.valid()) return GetLastError();
            if (!WriteFile(file.get(), bytes.data(), static_cast<DWORD>(bytes.size()), &written, NULL))
                err = GetLastError();
            else if (written != bytes.size()) err = ERROR_WRITE_FAULT;
        }
        // Vega holds the file open only for moments.
        for (int attempt = 0; !err; ++attempt)
        {
            if (MoveFileExW(temp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
                return ERROR_SUCCESS;
            const DWORD failed = GetLastError();
            if (attempt == 10 || (failed != ERROR_ACCESS_DENIED && failed != ERROR_SHARING_VIOLATION)) err = failed;
            else Sleep(30);
        }
        DeleteFileW(temp.c_str());
        return err;
    }

    // Turns "Discord.com/app" into "https://discord.com", the form Vega compares.
    Wide SiteOrigin(const wchar_t* typed)
    {
        Wide text(typed);
        const size_t from = text.find_first_not_of(L" \t");
        if (from == Wide::npos) return Wide();
        text = text.substr(from, text.find_last_not_of(L" \t") - from + 1);
        std::transform(text.begin(), text.end(), text.begin(), towlower);
        Wide scheme = L"https://";
        if (HasPrefix(text, L"https://")) text.erase(0, 8);
        else if (HasPrefix(text, L"http://")) { text.erase(0, 7); scheme = L"http://"; }
        text = text.substr(0, text.find_first_of(L"/?#"));
        Wide port;
        const size_t colon = text.find(L':');
        if (colon != Wide::npos)
        {
            port = text.substr(colon + 1);
            text.erase(colon);
            const int number = _wtoi(port.c_str());
            if (port.empty() || port.size() > 5 || port.find_first_not_of(L"0123456789") != Wide::npos ||
                number < 1 || number > 65535) return Wide();
            port = number == (scheme.size() == 8 ? 443 : 80) ? Wide() : L":" + std::to_wstring(number);
        }
        if (std::any_of(text.begin(), text.end(), [](wchar_t ch) { return ch > 127; }))
        {
            // Windows Vista and later convert international names.
            typedef int (WINAPI* ToAscii)(DWORD, LPCWSTR, int, LPWSTR, int);
            const auto convert = reinterpret_cast<ToAscii>(
                GetProcAddress(GetModuleHandleW(L"kernel32.dll"), "IdnToAscii"));
            wchar_t name[256] = {};
            const int length = convert ? convert(0, text.c_str(), static_cast<int>(text.size()), name, 255) : 0;
            if (length <= 0) return Wide();
            text.assign(name, length);
        }
        if (text.empty() || text.size() > 253 || text[0] == L'.' || text[0] == L'-' || text.back() == L'.' ||
            text.find(L"..") != Wide::npos ||
            text.find_first_not_of(L"abcdefghijklmnopqrstuvwxyz0123456789-._") != Wide::npos) return Wide();
        return scheme + text + port;
    }

    struct PageState
    {
        Sites sites;                        // All profiles together.
        std::vector<Wide> order;            // The listed sites, by row.
        std::map<Wide, std::map<UINT, int>> changes; // Site, control, button state.
        std::set<Wide> added, removed;
        DWORD readError = ERROR_SUCCESS;
    };

    bool IsListed(const Decisions& site)
    {
        // Vega also remembers here for which sites it must not save passwords.
        if (site.empty()) return true;
        for (const Kind& kind : kinds)
            if (site.count(kind.name) || (kind.also && site.count(kind.also))) return true;
        return false;
    }

    int State(const Decisions& site, const Kind& kind)
    {
        auto entry = site.find(kind.name);
        if (entry == site.end() && kind.also) entry = site.find(kind.also);
        return entry == site.end() ? BST_INDETERMINATE : entry->second ? BST_CHECKED : BST_UNCHECKED;
    }

    void Apply(Decisions& site, const Kind& kind, int state)
    {
        for (const wchar_t* name : {kind.name, kind.also})
        {
            if (!name) continue;
            if (state == BST_INDETERMINATE) site.erase(name);
            else site[name] = state == BST_CHECKED;
        }
    }

    void Forget(Sites& sites, const Wide& origin)
    {
        const auto site = sites.find(origin);
        if (site == sites.end()) return;
        // Everything except the password choice, which has its own prompt.
        const auto password = site->second.find(L"Password");
        if (password == site->second.end()) { sites.erase(site); return; }
        const bool value = password->second;
        site->second.clear();
        site->second[L"Password"] = value;
    }

    Wide Selected(HWND dialog, const PageState& state)
    {
        const LRESULT row = SendDlgItemMessageW(dialog, 561, LB_GETCURSEL, 0, 0);
        return row >= 0 && static_cast<size_t>(row) < state.order.size() ? state.order[row] : Wide();
    }

    void ShowSite(HWND dialog, PageState& state)
    {
        const Wide origin = Selected(dialog, state);
        EnableWindow(GetDlgItem(dialog, 564), !origin.empty());
        for (const Kind& kind : kinds)
        {
            // Plain http pages can open windows, but never reach a device.
            const bool usable = !origin.empty() && (kind.anyScheme || HasPrefix(origin, L"https://") ||
                HasPrefix(origin, L"http://localhost") || HasPrefix(origin, L"http://127."));
            EnableWindow(GetDlgItem(dialog, kind.control), usable);
            CheckDlgButton(dialog, kind.control, usable ? State(state.sites[origin], kind) : BST_UNCHECKED);
        }
    }

    void ListSites(HWND dialog, PageState& state, const Wide& select)
    {
        HWND list = GetDlgItem(dialog, 561);
        SendMessageW(list, WM_SETREDRAW, FALSE, 0);
        SendMessageW(list, LB_RESETCONTENT, 0, 0);
        state.order.clear();
        // Group a site's https and http addresses by name.
        std::map<Wide, Wide> names;
        for (const auto& site : state.sites)
        {
            if (!IsListed(site.second) && !state.added.count(site.first)) continue;
            const Wide host = site.first.substr(site.first.find(L"://") + 3);
            names[host + L" " + site.first] = site.first;
        }
        int row = -1;
        for (const auto& name : names)
        {
            const Wide& origin = name.second;
            const Wide shown = HasPrefix(origin, L"https://") ? origin.substr(8) : origin;
            if (origin == select) row = static_cast<int>(state.order.size());
            SendMessageW(list, LB_ADDSTRING, 0, reinterpret_cast<LPARAM>(shown.c_str()));
            state.order.push_back(origin);
        }
        if (row < 0 && !state.order.empty()) row = 0;
        SendMessageW(list, LB_SETCURSEL, row, 0);
        SendMessageW(list, WM_SETREDRAW, TRUE, 0);
        InvalidateRect(list, NULL, TRUE);
        ShowSite(dialog, state);
    }

    // Repeats the user's changes on every existing profile, so tabs inside and
    // outside Protected Mode agree. Newer answers of other sites stay.
    DWORD Commit(PageState& state)
    {
        if (state.changes.empty() && state.added.empty() && state.removed.empty()) return ERROR_SUCCESS;
        DWORD err = ERROR_PATH_NOT_FOUND;
        bool saved = false;
        for (const Wide& profile : JadeProfiles())
        {
            const Wide path = profile + L"\\JadePermissions.json";
            Sites sites;
            DWORD failed = Load(path, sites);
            if (!failed)
            {
                for (const Wide& origin : state.removed) Forget(sites, origin);
                for (const Wide& origin : state.added) sites[origin];
                for (const auto& site : state.changes)
                    for (const auto& change : site.second)
                        for (const Kind& kind : kinds)
                            if (kind.control == change.first) Apply(sites[site.first], kind, change.second);
                failed = Save(path, sites);
            }
            Trace(L"Jade site permissions saved", failed);
            if (failed) err = failed;
            else saved = true;
        }
        if (!saved) return err;
        // Every Jade tab watches this key and tells its Vega to read the file.
        JadeWriteSetting(L"PermissionsRevision", NewTicket());
        state.changes.clear();
        state.added.clear();
        state.removed.clear();
        return ERROR_SUCCESS;
    }

    void ShowError(HWND dialog, DWORD err)
    {
        MessageBoxW(dialog, _com_error(HRESULT_FROM_WIN32(err)).ErrorMessage(), L"Jade", MB_ICONERROR);
    }
}

INT_PTR CALLBACK JadePrivacyPage(HWND dialog, UINT msg, WPARAM w, LPARAM l)
{
    if (msg == WM_NCDESTROY)
    {
        HFONT font = static_cast<HFONT>(RemovePropW(dialog, L"JadeDialogFont"));
        if (font) DeleteObject(font);
        delete reinterpret_cast<PageState*>(SetWindowLongPtrW(dialog, DWLP_USER, 0));
        return FALSE;
    }
    if (msg == WM_INITDIALOG)
    {
        UseJadeDialogFont(dialog);
        PageState* state = new PageState;
        SetWindowLongPtrW(dialog, DWLP_USER, reinterpret_cast<LONG_PTR>(state));
        for (const Wide& profile : JadeProfiles())
        {
            Sites sites;
            const DWORD err = Load(profile + L"\\JadePermissions.json", sites);
            if (err)
            {
                Trace(L"Jade site permissions unreadable", err);
                if (err != ERROR_PATH_NOT_FOUND) state->readError = err;
            }
            // The first profile is the preferred one.
            for (const auto& site : sites)
                state->sites[site.first].insert(site.second.begin(), site.second.end());
        }
        SendDlgItemMessageW(dialog, 562, EM_LIMITTEXT, 300, 0);
        ListSites(dialog, *state, Wide());
        return TRUE;
    }
    PageState* state = reinterpret_cast<PageState*>(GetWindowLongPtrW(dialog, DWLP_USER));
    if (!state) return FALSE;
    if (msg == WM_NOTIFY && reinterpret_cast<NMHDR*>(l)->code == PSN_APPLY)
    {
        const DWORD err = Commit(*state);
        if (err) ShowError(dialog, err);
        SetWindowLongPtrW(dialog, DWLP_MSGRESULT, err ? PSNRET_INVALID : PSNRET_NOERROR);
        return TRUE;
    }
    if (msg != WM_COMMAND) return FALSE;
    const WORD id = LOWORD(w);
    if (id == 561 && HIWORD(w) == LBN_SELCHANGE)
    {
        ShowSite(dialog, *state);
        return TRUE;
    }
    if (id == 562 && (HIWORD(w) == EN_SETFOCUS || HIWORD(w) == EN_KILLFOCUS))
    {
        // Enter adds the typed site instead of closing the options.
        const bool typing = HIWORD(w) == EN_SETFOCUS;
        SendMessageW(GetParent(dialog), DM_SETDEFID, typing ? 563 : IDOK, 0);
        SendMessageW(dialog, DM_SETDEFID, typing ? 563 : IDOK, 0);
        return TRUE;
    }
    if (id == 563)
    {
        wchar_t typed[320] = {};
        GetDlgItemTextW(dialog, 562, typed, _countof(typed));
        const Wide origin = SiteOrigin(typed);
        if (origin.empty())
        {
            MessageBoxW(dialog, JadeOptionText(632).c_str(), L"Jade", MB_ICONINFORMATION);
            SetFocus(GetDlgItem(dialog, 562));
            return TRUE;
        }
        state->sites[origin];
        state->added.insert(origin);
        SetDlgItemTextW(dialog, 562, L"");
        ListSites(dialog, *state, origin);
        PropSheet_Changed(GetParent(dialog), dialog);
        return TRUE;
    }
    const Wide origin = Selected(dialog, *state);
    if (origin.empty()) return FALSE;
    if (id == 564)
    {
        Forget(state->sites, origin);
        state->changes.erase(origin);
        state->added.erase(origin);
        state->removed.insert(origin);
        ListSites(dialog, *state, Wide());
        PropSheet_Changed(GetParent(dialog), dialog);
        return TRUE;
    }
    for (const Kind& kind : kinds)
    {
        if (id != kind.control || HIWORD(w) != BN_CLICKED) continue;
        // Ask, allow, block. The automatic order would block first.
        const int last = IsDlgButtonChecked(dialog, id);
        const int now = last == BST_INDETERMINATE ? BST_CHECKED :
            last == BST_CHECKED ? BST_UNCHECKED : BST_INDETERMINATE;
        CheckDlgButton(dialog, id, now);
        Apply(state->sites[origin], kind, now);
        // Keep the row while its last decision is gone.
        state->added.insert(origin);
        state->changes[origin][id] = now;
        PropSheet_Changed(GetParent(dialog), dialog);
        return TRUE;
    }
    return FALSE;
}
