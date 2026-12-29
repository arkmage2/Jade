#include "Frame.h"
#include "JadeRuntime.inl"
#include "LogPrivacy.inl"
#include <shlwapi.h>
#include <shlobj.h>
#include <aclapi.h>
#include <sddl.h>

namespace
{
    struct LocalSecurityBuffer
    {
        PVOID p = NULL;
        ~LocalSecurityBuffer() { LocalFree(p); }
    };

    // Validate the effective and inheritable parts of the ACE separately
    // from its INHERITED_ACE bit. Existing LocalLow directories often have
    // an inherited label already.
    bool HasProfileAce(PACL acl, BYTE type, PSID sid, DWORD mask)
    {
        if (!acl) return false;
        const BYTE inherit = OBJECT_INHERIT_ACE | CONTAINER_INHERIT_ACE;
        for (WORD i = 0; i < acl->AceCount; ++i)
        {
            PVOID raw = NULL;
            if (!GetAce(acl, i, &raw)) return false;
            // Mandatory label ACEs use the same header/mask/SID layout.
            const ACCESS_ALLOWED_ACE* ace = static_cast<ACCESS_ALLOWED_ACE*>(raw);
            if (ace->Header.AceType == type && (ace->Mask & mask) == mask &&
                (ace->Header.AceFlags & (inherit | INHERIT_ONLY_ACE | NO_PROPAGATE_INHERIT_ACE)) == inherit &&
                EqualSid(const_cast<DWORD*>(&ace->SidStart), sid)) return true;
        }
        return false;
    }
}

Wide JadeContainerData()
{
    PSID sid = JadeOS().sid();
    if (!sid) return Wide();
    typedef BOOL (WINAPI* ToSidString)(PSID, LPWSTR*);
    typedef HRESULT (WINAPI* ContainerFolder)(PCWSTR, PWSTR*);
    const auto convert = reinterpret_cast<ToSidString>(
        GetProcAddress(GetModuleHandleW(L"advapi32.dll"), "ConvertSidToStringSidW"));
    LocalSecurityBuffer text;
    if (!convert || !convert(sid, reinterpret_cast<LPWSTR*>(&text.p))) return Wide();
    wchar_t system[MAX_PATH];
    const UINT n = GetSystemDirectoryW(system, _countof(system));
    if (!n || n >= _countof(system)) return Wide();
    HMODULE library = LoadLibraryW((Wide(system) + L"\\userenv.dll").c_str());
    if (!library) return Wide();
    const auto folder = reinterpret_cast<ContainerFolder>(GetProcAddress(library, "GetAppContainerFolderPath"));
    PWSTR path = NULL;
    Wide result;
    if (folder && SUCCEEDED(folder(static_cast<PCWSTR>(text.p), &path)) && path)
        result = path;
    CoTaskMemFree(path);
    FreeLibrary(library);
    return result;
}

// Capture the original error before closing a previous handle or logging.
DWORD OpenProfileHandle(const Wide& path, Handle& result, DWORD access, DWORD share,
    DWORD disposition, DWORD flags)
{
    HANDLE file = CreateFileW(path.c_str(), access, share, NULL, disposition, flags, NULL);
    if (file == INVALID_HANDLE_VALUE)
    {
        const DWORD error = GetLastError();
        // Another tab owning the lock file is the normal way to share a profile,
        // and a waiting tab polls it.
        const bool owned = error == ERROR_SHARING_VIOLATION && disposition == OPEN_ALWAYS;
        if (error != ERROR_FILE_NOT_FOUND && error != ERROR_PATH_NOT_FOUND && !owned)
        {
            wchar_t args[160];
            swprintf_s(args, _countof(args),
                L"dwDesiredAccess=0x%08lX dwShareMode=0x%08lX dwCreationDisposition=%lu flags=0x%08lX ",
                access, share, disposition, flags);
            Trace(L"Jade profile CreateFileW", error, args + path);
        }
        return error;
    }
    result.reset(file);
    return ERROR_SUCCESS;
}

// Get the normalized path of the object that the filesystem actually opened.
DWORD CheckProfileHandlePath(HANDLE file, const Wide& requested, const wchar_t* event, bool required)
{
    typedef DWORD (WINAPI* FinalPath)(HANDLE, LPWSTR, DWORD, DWORD);
    const auto getPath = reinterpret_cast<FinalPath>(
        GetProcAddress(GetModuleHandleW(L"kernel32.dll"), "GetFinalPathNameByHandleW"));
    if (!getPath)
    {
        if (required) Trace(event, ERROR_PROC_NOT_FOUND, requested);
        return required ? ERROR_PROC_NOT_FOUND : ERROR_SUCCESS;
    }

    wchar_t buffer[MAX_PATH];
    DWORD length = getPath(file, buffer, _countof(buffer), 0);
    DWORD error = length ? ERROR_INSUFFICIENT_BUFFER : GetLastError();
    Wide actual;
    if (length && length < _countof(buffer))
        actual.assign(buffer, length);
    else if (length && length <= 32768)
    {
        std::vector<wchar_t> extended(length);
        length = getPath(file, extended.data(), static_cast<DWORD>(extended.size()), 0);
        error = length ? ERROR_INSUFFICIENT_BUFFER : GetLastError();
        if (length && length < extended.size()) actual.assign(extended.data(), length);
    }
    if (actual.empty())
    {
        Trace(event, error, requested);
        return required ? error : ERROR_SUCCESS;
    }

    const wchar_t virtualized[] = L"\\Virtualized\\";
    for (size_t separator = actual.find(L'\\'); separator != Wide::npos;
        separator = actual.find(L'\\', separator + 1))
    {
        if (!_wcsnicmp(actual.c_str() + separator, virtualized, _countof(virtualized) - 1))
        {
            Trace(event, ERROR_BAD_PATHNAME, actual);
            return ERROR_BAD_PATHNAME;
        }
    }
    Trace(event, ERROR_SUCCESS, actual);
    return ERROR_SUCCESS;
}

// Hold the directory without FILE_SHARE_DELETE while resolving the next
// component. Only application-owned profile directories are passed here.
DWORD OpenProfileDirectory(const Wide& path, Handle& directory, bool parent,
    bool openOnly, bool legacy)
{
    directory.reset();
    const auto fail = [&](const wchar_t* operation, DWORD error) -> DWORD {
        Trace(operation, error, path);
        return error;
    };
    OSVERSIONINFOW os = {sizeof(os)};
    if (!GetVersionExW(&os)) return fail(L"Jade profile OS version", GetLastError());
    const bool mandatoryIntegrity = os.dwMajorVersion >= 6;
    SECURITY_ATTRIBUTES sa = {sizeof(sa), NULL, FALSE};
    LocalSecurityBuffer desired, sidText, packageText;
    typedef BOOL (WINAPI* FromSddl)(LPCWSTR, DWORD, PSECURITY_DESCRIPTOR*, PULONG);
    FromSddl convert = NULL;
    Wide daclSddl;
    if (!JadeOS().identityKnown) return fail(L"Jade profile identity", ERROR_ACCESS_DENIED);
    const DWORD flags = FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT;
    const DWORD share = FILE_SHARE_READ | FILE_SHARE_WRITE;
    PSID package = JadeOS().sid();
    const bool restricted = mandatoryIntegrity && (package || IsLowIntegrity());
    const auto pin = [&](DWORD rights) -> DWORD {
        const DWORD error = OpenProfileHandle(path, directory, rights, share, OPEN_EXISTING, flags);
        if (error) return error;
        const DWORD pathError = CheckProfileHandlePath(directory.get(), path,
            parent ? L"Jade profile parent final path" : L"Jade profile leaf final path", restricted || openOnly);
        if (pathError) return pathError;
        BY_HANDLE_FILE_INFORMATION info = {};
        if (!GetFileInformationByHandle(directory.get(), &info)) return GetLastError();
        if (!(info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) ||
            (info.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT)) return ERROR_DIRECTORY;
        return ERROR_SUCCESS;
    };
    const wchar_t* pinStep = parent ? L"Jade profile parent open" : L"Jade profile leaf open";
    bool existingPin = false;
    if (openOnly || restricted)
    {
        // The lock file open is the write check. Keep read-only directory pins
        // compatible with the FILE_SHARE_READ pins used by history cleanup.
        const DWORD err = pin(parent ? 0 :
            FILE_READ_ATTRIBUTES | FILE_LIST_DIRECTORY | FILE_TRAVERSE | READ_CONTROL);
        if (!err)
        {
            if (parent) return ERROR_SUCCESS;
            existingPin = true;
        }
        else
        {
            if (openOnly || (err != ERROR_FILE_NOT_FOUND && err != ERROR_PATH_NOT_FOUND &&
                err != ERROR_ACCESS_DENIED)) return fail(pinStep, err);
            directory.reset();
        }
    }
    const DWORD modify = FILE_GENERIC_READ | FILE_GENERIC_WRITE | FILE_GENERIC_EXECUTE | DELETE;
    std::vector<BYTE> userInfo;
    PSID user = NULL;
    PACL lowLabel = NULL;
    // The Jade parent uses inherited security. Only User Data needs SDDL.
    if (mandatoryIntegrity && !(legacy && parent))
    {
        HMODULE advapi = GetModuleHandleW(L"advapi32.dll");
        typedef BOOL (WINAPI* ToSddlSid)(PSID, LPWSTR*);
        const ToSddlSid toSid = reinterpret_cast<ToSddlSid>(
            GetProcAddress(advapi, "ConvertSidToStringSidW"));
        convert = reinterpret_cast<FromSddl>(
            GetProcAddress(advapi, "ConvertStringSecurityDescriptorToSecurityDescriptorW"));
        if (!toSid || !convert) return fail(L"Jade profile ACL APIs", ERROR_PROC_NOT_FOUND);
        HANDLE raw = NULL;
        if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &raw))
            return fail(L"Jade profile OpenProcessToken", GetLastError());
        Handle token(raw);
        DWORD bytes = 0;
        GetTokenInformation(token.get(), TokenUser, NULL, 0, &bytes);
        if (!bytes) return fail(L"Jade profile GetTokenInformation", GetLastError());
        userInfo.resize(bytes);
        if (!GetTokenInformation(token.get(), TokenUser, &userInfo[0], bytes, &bytes))
            return fail(L"Jade profile GetTokenInformation", GetLastError());
        user = reinterpret_cast<TOKEN_USER*>(&userInfo[0])->User.Sid;
        if (!toSid(user, reinterpret_cast<LPWSTR*>(&sidText.p)))
            return fail(L"Jade profile user SID", GetLastError());
        Wide sddl = Wide(L"D:P(A;OICI;FA;;;SY)(A;OICI;FA;;;") +
            static_cast<LPCWSTR>(sidText.p) + L")";
        if (package)
        {
            if (!toSid(package, reinterpret_cast<LPWSTR*>(&packageText.p)))
                return fail(L"Jade profile package SID", GetLastError());
            sddl += Wide(L"(A;OICI;0x1301bf;;;") + static_cast<LPCWSTR>(packageText.p) + L")";
        }
        daclSddl = sddl;
        sddl += L"S:(ML;OICI;NW;;;LW)";
        if (!convert(sddl.c_str(), 1, &desired.p, NULL))
            return fail(L"Jade profile SDDL", GetLastError());
        BOOL present = FALSE, defaulted = FALSE;
        if (!GetSecurityDescriptorSacl(desired.p, &present, &lowLabel, &defaulted))
            return fail(L"Jade profile GetSecurityDescriptorSacl", GetLastError());
        if (!present || !lowLabel) return fail(L"Jade profile label", ERROR_INVALID_SECURITY_DESCR);
        sa.lpSecurityDescriptor = desired.p;
    }
    bool created = false;
    if (!existingPin)
    {
        const wchar_t* createStep = parent ? L"Jade profile parent create" : L"Jade profile leaf create";
        created = CreateDirectoryW(path.c_str(), mandatoryIntegrity && !parent ? &sa : NULL) != FALSE;
        DWORD creation = created ? ERROR_SUCCESS : GetLastError();
        if (mandatoryIntegrity && !parent && !restricted &&
            (creation == ERROR_PRIVILEGE_NOT_HELD || creation == ERROR_ACCESS_DENIED))
        {
            Trace(L"Jade profile leaf create with label", creation, path);
            LocalSecurityBuffer daclOnly;
            if (!convert(daclSddl.c_str(), 1, &daclOnly.p, NULL))
                return fail(L"Jade profile DACL SDDL", GetLastError());
            SECURITY_ATTRIBUTES aclAttributes = {sizeof(aclAttributes), daclOnly.p, FALSE};
            created = CreateDirectoryW(path.c_str(), &aclAttributes) != FALSE;
            creation = created ? ERROR_SUCCESS : GetLastError();
        }
        if (creation != ERROR_SUCCESS && creation != ERROR_ALREADY_EXISTS)
            return fail(createStep, creation);
        const DWORD opened = pin(FILE_READ_ATTRIBUTES |
            (mandatoryIntegrity && (!parent || !JadeOS().modern()) ? READ_CONTROL : 0));
        if (opened) return fail(pinStep, opened);
    }
    if (parent || !mandatoryIntegrity) return ERROR_SUCCESS;

    // Upgrade existing profiles in place. Preserve other DACL entries and
    // avoid propagating ACLs at every launch when they already match.
    const SECURITY_INFORMATION labelInfo = 0x10; // LABEL_SECURITY_INFORMATION (Vista+).
    PACL dacl = NULL, sacl = NULL;
    LocalSecurityBuffer existing, merged;
    DWORD err = GetSecurityInfo(directory.get(), SE_FILE_OBJECT, DACL_SECURITY_INFORMATION | labelInfo,
        NULL, NULL, &dacl, &sacl, &existing.p);
    if (err != ERROR_SUCCESS) return fail(L"Jade profile GetSecurityInfo", err);
    PVOID rawLabel = NULL;
    if (!GetAce(lowLabel, 0, &rawLabel)) return fail(L"Jade profile GetAce", GetLastError());
    ACCESS_ALLOWED_ACE* label = static_cast<ACCESS_ALLOWED_ACE*>(rawLabel);
    // Keep both path components pinned while the named API propagates the
    // label. A writable directory alone does not ensure inheritable access.
    if (!HasProfileAce(sacl, label->Header.AceType, &label->SidStart, label->Mask))
    {
        if (openOnly) return fail(L"Jade profile verify Low label", ERROR_ACCESS_DENIED);
        const auto setNamed = reinterpret_cast<decltype(&SetNamedSecurityInfoW)>(
            GetProcAddress(GetModuleHandleW(L"advapi32.dll"), "SetNamedSecurityInfoW"));
        err = setNamed ? setNamed(const_cast<LPWSTR>(path.c_str()), SE_FILE_OBJECT,
            labelInfo, NULL, NULL, NULL, lowLabel) : ERROR_PROC_NOT_FOUND;
        if (err) return fail(L"Jade profile SetNamedSecurityInfoW label", err);
        LocalSecurityBuffer verified;
        err = GetSecurityInfo(directory.get(), SE_FILE_OBJECT, labelInfo,
            NULL, NULL, NULL, &sacl, &verified.p);
        if (err) return fail(L"Jade profile verify GetSecurityInfo", err);
        if (!HasProfileAce(sacl, label->Header.AceType, &label->SidStart, label->Mask))
            return fail(L"Jade profile verify Low label", ERROR_INVALID_SECURITY_DESCR);
    }
    if (created || openOnly) return ERROR_SUCCESS;
    EXPLICIT_ACCESSW grants[2] = {};
    ULONG count = 0;
    auto ensure = [&](PSID sid, DWORD mask) {
        if (!sid || HasProfileAce(dacl, ACCESS_ALLOWED_ACE_TYPE, sid, mask)) return;
        EXPLICIT_ACCESSW& grant = grants[count++];
        grant.grfAccessPermissions = mask;
        grant.grfAccessMode = GRANT_ACCESS;
        grant.grfInheritance = SUB_CONTAINERS_AND_OBJECTS_INHERIT;
        BuildTrusteeWithSidW(&grant.Trustee, sid);
    };
    ensure(user, FILE_ALL_ACCESS);
    ensure(package, modify);
    if (!count) return ERROR_SUCCESS;
    err = SetEntriesInAclW(count, grants, dacl, reinterpret_cast<PACL*>(&merged.p));
    if (err != ERROR_SUCCESS) return fail(L"Jade profile SetEntriesInAcl", err);
    // SetSecurityInfo also reads the descriptor and enumerates children
    // when it propagates inheritable ACEs.
    Handle writer;
    err = OpenProfileHandle(path, writer, WRITE_DAC | READ_CONTROL | FILE_READ_ATTRIBUTES | FILE_LIST_DIRECTORY,
        share, OPEN_EXISTING, flags);
    if (err) return err;
    err = SetSecurityInfo(writer.get(), SE_FILE_OBJECT, DACL_SECURITY_INFORMATION, NULL, NULL,
        static_cast<PACL>(merged.p), NULL);
    return err ? fail(L"Jade profile SetSecurityInfo", err) : ERROR_SUCCESS;
}

Wide ModuleDirectory()
{
    return ExecutableDirectory(_AtlBaseModule.GetModuleInstance());
}

bool HasPrefix(const Wide& value, const wchar_t* prefix)
{
    size_t length = wcslen(prefix);
    return value.size() >= length && _wcsnicmp(value.c_str(), prefix, length) == 0;
}

static Wide EscapeHtmlAttribute(const Wide& value)
{
    Wide escaped;
    for (size_t i = 0; i < value.size(); ++i)
    {
        switch (value[i])
        {
        case L'&': escaped += L"&amp;"; break;
        case L'<': escaped += L"&lt;"; break;
        case L'>': escaped += L"&gt;"; break;
        case L'"': escaped += L"&quot;"; break;
        case L'\'': escaped += L"&#39;"; break;
        default: escaped += value[i]; break;
        }
    }
    return escaped;
}

HRESULT WriteHostHtml(IHTMLDocument2* document, const Wide& ticket, const Wide& target,
    bool replaceCanceledDocument)
{
    const HMODULE module = _AtlBaseModule.GetModuleInstance();
    const HRSRC resource = FindResourceW(module, L"HOSTPAGE", MAKEINTRESOURCEW(23)); // RT_HTML
    if (!resource) return HRESULT_FROM_WIN32(GetLastError());
    const DWORD size = SizeofResource(module, resource);
    const HGLOBAL loaded = LoadResource(module, resource);
    const char* bytes = loaded ? static_cast<const char*>(LockResource(loaded)) : NULL;
    if (!bytes || !size || size > kBridgeLimit) return HRESULT_FROM_WIN32(ERROR_RESOURCE_DATA_NOT_FOUND);

    const int count = MultiByteToWideChar(CP_UTF8, 0, bytes, size, NULL, 0);
    if (!count) return HRESULT_FROM_WIN32(GetLastError());
    Wide html(count, L'\0');
    if (!MultiByteToWideChar(CP_UTF8, 0, bytes, size, &html[0], count))
        return HRESULT_FROM_WIN32(GetLastError());

    // The same HTML resource serves the maintenance targets. Preserve their
    // original document mode and markup, including the surrounding newlines.
    if (!JadeEdgeHost())
    {
        const size_t start = html.find(L"<meta http-equiv=\"X-UA-Compatible\"");
        if (start != Wide::npos)
        {
            const size_t end = html.find(L'\n', start);
            if (end != Wide::npos) html.erase(start, end - start + 1);
        }
    }
    const Wide tag = UserUiCulture();
    const wchar_t* const replacements[][6] = {
        {L"%%JADE_LANG%%", L"en-US", L"pl", L"de", L"ru", L"it-IT"},
        {L"%%JADE_TITLE%%", L"Internet Explorer could not open Jade", L"Program Internet Explorer nie mo\u017ce otworzy\u0107 Jade", L"Internet Explorer kann Jade nicht \u00f6ffnen", L"Internet Explorer \u043d\u0435 \u043c\u043e\u0436\u0435\u0442 \u043e\u0442\u043a\u0440\u044b\u0442\u044c Jade", L"Internet Explorer non riesce ad aprire Jade"},
        {L"%%JADE_CAUSES%%", L"Most likely causes", L"Najbardziej prawdopodobne przyczyny", L"Wahrscheinliche Ursachen", L"\u041d\u0430\u0438\u0431\u043e\u043b\u0435\u0435 \u0432\u0435\u0440\u043e\u044f\u0442\u043d\u044b\u0435 \u043f\u0440\u0438\u0447\u0438\u043d\u044b", L"Cause pi\u00f9 probabili"},
        {L"%%JADE_ADDON%%", L"The Jade add-on is disabled.", L"Dodatek Jade jest wy\u0142\u0105czony.", L"Das Add-On Jade ist deaktiviert.", L"\u041d\u0430\u0434\u0441\u0442\u0440\u043e\u0439\u043a\u0430 Jade \u043e\u0442\u043a\u043b\u044e\u0447\u0435\u043d\u0430.", L"Il componente aggiuntivo Jade \u00e8 disattivato."},
        {L"%%JADE_ARCH%%", L"The Jade host for this version of Internet Explorer is not registered.", L"Nie zarejestrowano hosta Jade dla tej wersji programu Internet Explorer.", L"Der Jade-Host f\u00fcr diese Version von Internet Explorer ist nicht registriert.", L"\u041a\u043e\u043c\u043f\u043e\u043d\u0435\u043d\u0442 Jade \u0434\u043b\u044f \u044d\u0442\u043e\u0439 \u0432\u0435\u0440\u0441\u0438\u0438 Internet Explorer \u043d\u0435 \u0437\u0430\u0440\u0435\u0433\u0438\u0441\u0442\u0440\u0438\u0440\u043e\u0432\u0430\u043d.", L"Il componente host di Jade per questa versione di Internet Explorer non \u00e8 registrato."},
    };
    const int column = HasPrefix(tag,L"pl") ? 2 : HasPrefix(tag,L"de") ? 3 : HasPrefix(tag,L"ru") ? 4 :
        HasPrefix(tag,L"it") ? 5 : 1;
    for (const auto& entry : replacements)
    {
        const size_t pos = html.find(entry[0]);
        if (pos != Wide::npos) html.replace(pos, wcslen(entry[0]), entry[column]);
    }
    const wchar_t placeholder[] = L"%%MODERNIEFRAME_TICKET%%";
    const size_t marker = html.find(placeholder);
    if (!IsTicketId(ticket) || !IsFrameUrl(target) || marker == Wide::npos) return E_INVALIDARG;
    html.replace(marker, _countof(placeholder) - 1, ticket);
    const wchar_t urlPlaceholder[] = L"%%MODERNIEFRAME_TARGET%%";
    const size_t urlMarker = html.find(urlPlaceholder);
    if (urlMarker == Wide::npos) return HRESULT_FROM_WIN32(ERROR_RESOURCE_DATA_NOT_FOUND);
    html.replace(urlMarker, _countof(urlPlaceholder) - 1, EscapeHtmlAttribute(target));

    CComVariant arguments;
    arguments.parray = SafeArrayCreateVector(VT_VARIANT, 0, 1);
    if (!arguments.parray) return E_OUTOFMEMORY;
    arguments.vt = VT_ARRAY | VT_VARIANT;
    CComVariant markup(html.c_str());
    if (markup.vt != VT_BSTR || !markup.bstrVal) return E_OUTOFMEMORY;
    LONG index = 0;
    HRESULT hr = SafeArrayPutElement(arguments.parray, &index, &markup);
    if (SUCCEEDED(hr) && replaceCanceledDocument)
    {
        CComVariant missing;
        missing.vt = VT_ERROR;
        missing.scode = DISP_E_PARAMNOTFOUND;
        CComPtr<IDispatch> result;
        hr = document->open(CComBSTR(L"text/html"), missing, missing, missing, &result);
        Trace(L"BHO IHTMLDocument2::open canceled document for replacement", hr);
    }
    if (SUCCEEDED(hr))
    {
        hr = document->write(arguments.parray);
        Trace(L"BHO IHTMLDocument2::write host <object>", hr);
    }
    if (SUCCEEDED(hr))
    {
        hr = document->close();
        Trace(L"BHO IHTMLDocument2::close host document", hr);
    }
    return hr;
}

Wide NewTicket()
{
    GUID guid;
    wchar_t text[40];
    if (FAILED(CoCreateGuid(&guid)) || !StringFromGUID2(guid, text, 40))
        return Wide();
    return Wide(text + 1, 36);
}

static bool ValidUrl(const Wide& url, size_t schemeLength)
{
    if (url.size() <= schemeLength || url.size() > 4096)
        return false;
    size_t hostEnd = url.find_first_of(L"/?#", schemeLength);
    if (hostEnd == schemeLength)
        return false;
    for (size_t i = 0; i < url.size(); ++i)
        if (url[i] <= 0x20 || url[i] == 0x7f || url[i] == L'"' || url[i] == L'\\')
            return false;
    return true;
}

bool IsWebUrl(const Wide& url)
{
    return (HasPrefix(url, L"http://") && ValidUrl(url, 7)) ||
           (HasPrefix(url, L"https://") && ValidUrl(url, 8));
}

bool IsFrameUrl(const Wide& url)
{
    return !IsLegacyUpdateUrl(url) && (IsWebUrl(url) || (HasPrefix(url, L"chrome://") && ValidUrl(url, 9)));
}

Wide JadeSetting(const wchar_t* name, const wchar_t* fallback);

// The page address in a modernie: address. The window of an allowed pop-up has
// the form modernie:popup:TOKEN:URL, where TOKEN names the page Vega holds.
Wide StripFrameScheme(const Wide& url, Wide* popup)
{
    if (popup) popup->clear();
    if (!HasPrefix(url, L"modernie:")) return url;
    const Wide target = url.substr(9);
    if (!HasPrefix(target, L"popup:") || target.size() < 43 || target[42] != L':') return target;
    const Wide token = target.substr(6, 36);
    if (!IsTicketId(token)) return target;
    if (popup) *popup = token;
    return target.substr(43);
}

bool IsLegacyUpdateUrl(const Wide& url)
{
    // Permanent native Trident bypass for *.legacyupdate.net over http and https.
    // The host must be legacyupdate.net or a subdomain. A path or query that
    // merely mentions the name does not match.
    if (!IsWebUrl(url)) return false;
    const size_t scheme = HasPrefix(url, L"https://") ? 8 : 7;
    size_t hostEnd = url.find_first_of(L"/?#", scheme);
    if (hostEnd == Wide::npos) hostEnd = url.size();
    Wide host = url.substr(scheme, hostEnd - scheme);
    const size_t at = host.find(L'@');
    if (at != Wide::npos) host = host.substr(at + 1);
    const size_t colon = host.find(L':');
    if (colon != Wide::npos) host = host.substr(0, colon);
    const wchar_t suffix[] = L"legacyupdate.net";
    const size_t suffixLen = (sizeof(suffix) / sizeof(*suffix)) - 1;
    if (!host.empty() && host.back() == L'.') host.pop_back();
    const Wide entries = JadeSetting(L"NativeDomains", L"");
    for (size_t pos = 0; pos < entries.size(); )
    {
        const size_t end = entries.find_first_of(L"\r\n", pos);
        Wide name = entries.substr(pos, end - pos);
        if (HasPrefix(name, L"*.")) name.erase(0, 2);
        if (!name.empty() && name != L"sidebar.exe" && host.size() >= name.size())
        {
            const size_t offset = host.size() - name.size();
            if ((!offset || host[offset - 1] == L'.') && !_wcsicmp(host.c_str() + offset, name.c_str()))
                return true;
        }
        if (end == Wide::npos) break;
        pos = end + 1;
    }
    if (host.size() < suffixLen) return false;
    if (_wcsicmp(host.c_str() + (host.size() - suffixLen), suffix) != 0) return false;
    return host.size() == suffixLen || host[host.size() - suffixLen - 1] == L'.';
}

Wide EscapeUrl(const Wide& value)
{
    const std::string bytes = EncodeUtf8(value);
    const wchar_t digits[] = L"0123456789ABCDEF";
    Wide encoded;
    for (size_t i = 0; i < bytes.size(); ++i)
    {
        unsigned char ch = bytes[i];
        if ((ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') ||
            (ch >= '0' && ch <= '9') || ch == '-' || ch == '.' || ch == '_' || ch == '~')
            encoded += static_cast<wchar_t>(ch);
        else
        {
            encoded += L'%';
            encoded += digits[ch >> 4];
            encoded += digits[ch & 15];
        }
    }
    return encoded;
}

bool IsDownloadUrl(const Wide& url)
{
    const wchar_t prefix[] = L"http://127.0.0.1:";
    const size_t start = (sizeof(prefix) / sizeof(*prefix)) - 1;
    if (!IsWebUrl(url) || !HasPrefix(url, prefix) || url.find(L'#') != Wide::npos)
        return false;
    const size_t slash = url.find(L'/', start);
    if (slash == Wide::npos || slash == start || slash - start > 5)
        return false;
    unsigned port = 0;
    for (size_t i = start; i < slash; ++i)
    {
        if (url[i] < L'0' || url[i] > L'9') return false;
        port = port * 10 + (url[i] - L'0');
    }
    return port > 0 && port <= 65535;
}

bool IsNativeDownloadUrl(const Wide& url)
{
    if (!IsDownloadUrl(url)) return false;
    const size_t path = url.find(L'/', sizeof(L"http://127.0.0.1:") / sizeof(wchar_t) - 1);
    const wchar_t route[] = L"/dl/";
    const size_t token = path + _countof(route) - 1;
    const size_t slash = token + 32;
    return url.compare(path, _countof(route) - 1, route) == 0 &&
        url.size() > slash + 1 && url[slash] == L'/' &&
        url.find_first_not_of(L"0123456789abcdefABCDEF", token) == slash &&
        url.find_first_of(L"/?", slash + 1) == Wide::npos;
}

bool DecodeUtf8(const std::string& value, Wide& decoded)
{
    decoded.clear();
    if (value.empty()) return true;
    if (value.size() > kBridgeLimit || value.find('\0') != std::string::npos ||
        value.find('\r') != std::string::npos || value.find('\n') != std::string::npos)
        return false;
    const int size = static_cast<int>(value.size());
    const int length = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, value.data(), size, NULL, 0);
    if (length <= 0) return false;
    std::vector<wchar_t> text(length);
    if (!MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, value.data(), size, &text[0], length))
        return false;
    decoded.assign(&text[0], length);
    return true;
}

std::string EncodeUtf8(const Wide& value)
{
    if (value.empty() || value.size() > kBridgeLimit) return std::string();
    const int size = static_cast<int>(value.size());
    const int count = WideCharToMultiByte(CP_UTF8, 0, value.data(), size, NULL, 0, NULL, NULL);
    if (count <= 0) return std::string();
    std::vector<char> bytes(count);
    if (!WideCharToMultiByte(CP_UTF8, 0, value.data(), size, &bytes[0], count, NULL, NULL))
        return std::string();
    return std::string(&bytes[0], count);
}

HRESULT Navigate(IWebBrowser2* browser, const Wide& url, long flags)
{
    CComVariant dest(url.c_str()), options(flags), empty;
    return browser->Navigate2(&dest, &options, &empty, &empty, &empty);
}

bool UrlsEquivalentIgnoringFragment(const Wide& a, const Wide& b)
{
    if (a.empty() || b.empty())
        return false;
    const size_t hashA = a.find(L'#');
    const size_t hashB = b.find(L'#');
    const Wide baseA = (hashA == Wide::npos) ? a : a.substr(0, hashA);
    const Wide baseB = (hashB == Wide::npos) ? b : b.substr(0, hashB);
    if (baseA.empty() || baseB.empty())
        return false;
    return UrlCompareW(baseA.c_str(), baseB.c_str(), TRUE) == 0;
}


bool IsLowIntegrity()
{
    HANDLE token = NULL;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token))
        return false;
    Handle ownedToken(token);
    // TokenIntegrityLevel was added in Vista. The returned structure starts with a SID_AND_ATTRIBUTES.
    TOKEN_INFORMATION_CLASS integrityClass = static_cast<TOKEN_INFORMATION_CLASS>(25);
    DWORD bytes = 0;
    GetTokenInformation(token, integrityClass, NULL, 0, &bytes);
    if (!bytes) return false;
    std::vector<BYTE> storage(bytes);
    if (!GetTokenInformation(token, integrityClass, &storage[0], bytes, &bytes))
        return false;
    PSID sid = reinterpret_cast<SID_AND_ATTRIBUTES*>(&storage[0])->Sid;
    if (!IsValidSid(sid)) return false;
    UCHAR count = *GetSidSubAuthorityCount(sid);
    return count && *GetSidSubAuthority(sid, count - 1) <= 0x1000;
}

Wide LocalLow()
{
    typedef HRESULT (WINAPI* KnownFolderPath)(REFGUID, DWORD, HANDLE, PWSTR*);
    HMODULE shell = GetModuleHandleW(L"shell32.dll");
    FARPROC entry = shell ? GetProcAddress(shell, "SHGetKnownFolderPath") : NULL;
    KnownFolderPath getPath = reinterpret_cast<KnownFolderPath>(entry);
    const GUID folder = {0xa520a1a4, 0x1780, 0x4ff6, {0xbd, 0x18, 0x16, 0x73, 0x43, 0xc5, 0xaf, 0x16}};
    PWSTR path = NULL;
    if (!getPath || FAILED(getPath(folder, 0x8000, NULL, &path)) || !path)
        return Wide();
    Wide result(path);
    CoTaskMemFree(path);
    return result;
}

Wide DiagnosticFile(const wchar_t* name)
{
    if (IsLowIntegrity())
    {
        const Wide profile = LocalLow();
        if (!profile.empty())
        {
            const Wide directory = profile + L"\\Temp";
            CreateDirectoryW(directory.c_str(), NULL);
            const DWORD attributes = GetFileAttributesW(directory.c_str());
            if (attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_DIRECTORY))
                return directory + L"\\" + name;
        }
    }
    wchar_t path[MAX_PATH];
    const DWORD length = GetTempPathW(MAX_PATH, path);
    if (!length || length >= MAX_PATH) return Wide();
    return Wide(path, length) + name;
}

// Whether this IE process browses InPrivate. The answer never changes during its
// life. IE 8 and later export the function. If it should be missing there, the
// tab counts as private, so that nothing it does is kept by mistake.
bool JadeInPrivate()
{
    static LONG known = 0; // 1 is ordinary, 2 is InPrivate.
    LONG state = InterlockedCompareExchange(&known, 0, 0);
    if (!state)
    {
        const HMODULE frame = GetModuleHandleW(L"ieframe.dll");
        if (!frame) return false; // Too early to ask.
        const auto ask = reinterpret_cast<BOOL (WINAPI*)()>(GetProcAddress(frame, "IEIsInPrivateBrowsing"));
        state = (ask ? ask() != FALSE : IeHostMajorVersion() >= 8) ? 2 : 1;
        InterlockedExchange(&known, state);
    }
    return state == 2;
}

// The log keeps no sign-in data, search words or user names. See LogPrivacy.inl.
Wide JadeCleanText(const Wide& text)
{
    if (text.empty()) return text;
    const int size = static_cast<int>(text.size());
    std::string bytes(WideCharToMultiByte(CP_UTF8, 0, text.data(), size, NULL, 0, NULL, NULL), '\0');
    if (bytes.empty()) return Wide();
    WideCharToMultiByte(CP_UTF8, 0, text.data(), size, &bytes[0], static_cast<int>(bytes.size()), NULL, NULL);
    const std::string clean = jade_log::Clean(bytes);
    Wide result(MultiByteToWideChar(CP_UTF8, 0, clean.data(), static_cast<int>(clean.size()), NULL, 0), L'\0');
    if (!result.empty())
        MultiByteToWideChar(CP_UTF8, 0, clean.data(), static_cast<int>(clean.size()), &result[0], static_cast<int>(result.size()));
    return result;
}

void Trace(const wchar_t* event, DWORD status, const Wide& originalDetails)
{
    const DWORD originalError = GetLastError();
    // In InPrivate even the name of a site stays out of the log.
    const Wide details = !JadeInPrivate() || HasPrefix(event, L"Jade GPU") ? originalDetails :
        originalDetails.empty() ? Wide() : Wide(L"[InPrivate]");
    const Wide path = DiagnosticFile(L"Jade.log");
    if (!path.empty())
    {
        WIN32_FILE_ATTRIBUTE_DATA attributes;
        if (GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &attributes) &&
            (attributes.nFileSizeHigh || attributes.nFileSizeLow > 5 * 1024 * 1024))
        {
            const Wide oldPath = path + L".old";
            MoveFileExW(path.c_str(), oldPath.c_str(), MOVEFILE_REPLACE_EXISTING);
        }
        Handle file(CreateFileW(path.c_str(), FILE_APPEND_DATA,
            FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL,
            OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL));
        if (file.valid())
        {
            SYSTEMTIME now;
            GetLocalTime(&now);
            wchar_t line[384];
            _snwprintf_s(line, _countof(line), _TRUNCATE,
                L"%04u-%02u-%02u %02u:%02u:%02u [Jade] pid=%lu tid=%lu %s status=0x%08lX",
                now.wYear, now.wMonth, now.wDay, now.wHour, now.wMinute, now.wSecond,
                GetCurrentProcessId(), GetCurrentThreadId(), event, status);
            Wide record(line);
            if (!details.empty())
            {
                record += L" ";
                for (size_t i = 0; i < details.size() && record.size() < kBridgeLimit - 32; ++i)
                {
                    if (details[i] == L'\r') record += L"\\r";
                    else if (details[i] == L'\n') record += L"\\n";
                    else if (details[i] == L'\0') record += L"\\0";
                    else record += details[i];
                }
                if (record.size() >= kBridgeLimit - 32) record += L" [truncated]";
            }
            record += L"\r\n";
            const std::string utf8 = jade_log::Clean(EncodeUtf8(record));
            DWORD written = 0;
            WriteFile(file.get(), utf8.data(), static_cast<DWORD>(utf8.size()), &written, NULL);
        }
    }
    SetLastError(originalError);
}
