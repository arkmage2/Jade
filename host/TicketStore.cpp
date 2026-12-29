#include "TicketStore.h"
#include "JadeRuntime.inl"
#include "RuntimePaths.h"
#include <sddl.h>
#include <objbase.h>

namespace
{
    const wchar_t kSectionName[] = L"Local\\Jade_Tickets";
    const wchar_t kMutexName[] = L"Local\\Jade_Tickets_Mutex";
    const DWORD kVersion = 0x4D494501;
    const size_t kSlots = 32;
    const size_t kMaxTarget = 4096;

    struct TicketRecord
    {
        DWORD created;
        DWORD length;
        WCHAR id[37];
        WCHAR target[kMaxTarget + 1];
    };

    struct TicketSection
    {
        DWORD version;
        TicketRecord records[kSlots];
    };

    typedef char TicketRecordLayoutCheck[sizeof(TicketRecord) == 8276 ? 1 : -1];

    // Default token ACLs can differ between the IE frame and its tab.
    // Grant the account that both tokens represent, plus LocalSystem.
    class TicketSecurity
    {
    public:
        TicketSecurity() : label_(NULL) {}
        ~TicketSecurity() { if (label_) LocalFree(label_); }

        bool Init(DWORD packageRights)
        {
            typedef BOOL (WINAPI* ConvertDescriptor)(LPCWSTR, DWORD, PSECURITY_DESCRIPTOR*, PULONG);
            const HMODULE advapi = GetModuleHandleW(L"advapi32.dll");
            const ConvertDescriptor convert = reinterpret_cast<ConvertDescriptor>(
                advapi ? GetProcAddress(advapi, "ConvertStringSecurityDescriptorToSecurityDescriptorW") : NULL);

            HANDLE rawToken = NULL;
            if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &rawToken))
                return false;
            Handle token(rawToken);
            DWORD size = 0;
            GetTokenInformation(token.get(), TokenUser, NULL, 0, &size);
            if (!size) return false;
            std::vector<BYTE> userInfo(size);
            if (!GetTokenInformation(token.get(), TokenUser, &userInfo[0], size, &size))
                return false;
            PSID user = reinterpret_cast<TOKEN_USER*>(&userInfo[0])->User.Sid;
            SID_IDENTIFIER_AUTHORITY ntAuthority = SECURITY_NT_AUTHORITY;
            SID system = {0};
            if (!InitializeSid(&system, &ntAuthority, 1)) return false;
            *GetSidSubAuthority(&system, 0) = SECURITY_LOCAL_SYSTEM_RID;
            size = sizeof(ACL) + 2 * (sizeof(ACCESS_ALLOWED_ACE) - sizeof(DWORD)) +
                   GetLengthSid(user) + GetLengthSid(&system) + JadeOS().aceBytes();
            dacl_.resize(size);
            PACL acl = reinterpret_cast<PACL>(&dacl_[0]);
            if (!InitializeAcl(acl, size, ACL_REVISION) ||
                !AddAccessAllowedAce(acl, ACL_REVISION, GENERIC_ALL, &system) ||
                !AddAccessAllowedAce(acl, ACL_REVISION, GENERIC_ALL, user) ||
                !JadeOS().grant(acl, packageRights) ||
                !InitializeSecurityDescriptor(&descriptor_, SECURITY_DESCRIPTOR_REVISION) ||
                !SetSecurityDescriptorDacl(&descriptor_, TRUE, acl, FALSE))
                return false;

            // TokenIntegrityLevel is value 25 and is unavailable before Vista.
            DWORD integritySize = 0;
            GetTokenInformation(token.get(), static_cast<TOKEN_INFORMATION_CLASS>(25),
                NULL, 0, &integritySize);
            if (integritySize)
            {
                BOOL present = FALSE, defaulted = FALSE;
                PACL mandatory = NULL;
                if (!convert || !convert(L"S:(ML;;NW;;;LW)", SDDL_REVISION_1, &label_, NULL) ||
                    !GetSecurityDescriptorSacl(label_, &present, &mandatory, &defaulted) ||
                    !present || !SetSecurityDescriptorSacl(&descriptor_, TRUE, mandatory, FALSE))
                    return false;
            }
            attributes_.nLength = sizeof(attributes_);
            attributes_.lpSecurityDescriptor = &descriptor_;
            attributes_.bInheritHandle = FALSE;
            return true;
        }

        SECURITY_ATTRIBUTES* Get() { return &attributes_; }

    private:
        PSECURITY_DESCRIPTOR label_;
        SECURITY_DESCRIPTOR descriptor_;
        SECURITY_ATTRIBUTES attributes_;
        std::vector<BYTE> dacl_;
    };

    class TicketLock
    {
    public:
        explicit TicketLock(HANDLE mutex) : mutex_(mutex)
        {
            const DWORD result = WaitForSingleObject(mutex_, 500);
            acquired_ = result == WAIT_OBJECT_0 || result == WAIT_ABANDONED;
        }
        ~TicketLock() { if (acquired_) ReleaseMutex(mutex_); }
        bool acquired() const { return acquired_; }
    private:
        HANDLE mutex_;
        bool acquired_;
    };

    class TicketView
    {
    public:
        explicit TicketView(HANDLE section) : view_(static_cast<TicketSection*>(
            MapViewOfFile(section, FILE_MAP_WRITE, 0, 0, sizeof(TicketSection)))) {}
        ~TicketView() { if (view_) UnmapViewOfFile(view_); }
        TicketSection* get() const { return view_; }
    private:
        TicketSection* view_;
    };
}

bool IsTicketId(const std::wstring& ticket)
{
    if (ticket.size() != 36) return false;
    for (size_t i = 0; i < ticket.size(); ++i)
    {
        const wchar_t ch = ticket[i];
        if (i == 8 || i == 13 || i == 18 || i == 23)
        {
            if (ch != L'-') return false;
        }
        else if (!((ch >= L'0' && ch <= L'9') || (ch >= L'A' && ch <= L'F') ||
                   (ch >= L'a' && ch <= L'f')))
            return false;
    }
    return true;
}

std::wstring NormalizeTicketId(const std::wstring& ticket)
{
    std::wstring key = ticket;
    if (key.size() == 38 && key[0] == L'{' && key[37] == L'}')
        key = key.substr(1, 36);
    if (!IsTicketId(key)) return std::wstring();
    for (size_t i = 0; i < key.size(); ++i)
        if (key[i] >= L'A' && key[i] <= L'F') key[i] += L'a' - L'A';
    return key;
}

std::wstring TicketReadyEvent(const std::wstring& ticket)
{
    return L"Local\\Jade_TicketReady_" + ticket;
}

HANDLE CreateJadeEvent(const std::wstring& name)
{
    if (!JadeOS().identityKnown) { SetLastError(ERROR_ACCESS_DENIED); return NULL; }
    if (!JadeOS().container)
    {
        HANDLE event = CreateEventW(NULL, TRUE, FALSE, name.c_str());
        const DWORD saved = GetLastError();
        if (event && saved != ERROR_ALREADY_EXISTS && name.find(L"Jade_TicketReady_") != std::wstring::npos)
            JadeOS().shareTicket(event, 0 /* IE_EPM_OBJECT_EVENT */, EVENT_MODIFY_STATE);
        SetLastError(saved);
        return event;
    }
    HANDLE event = NULL;
    DWORD status = ERROR_SUCCESS;
    {
        TicketSecurity security;
        if (!security.Init(SYNCHRONIZE | EVENT_MODIFY_STATE)) return NULL;
        event = CreateEventW(security.Get(), TRUE, FALSE, name.c_str());
        status = GetLastError();
    }
    SetLastError(status);
    return event;
}

bool TicketStore::Open()
{
    if (!JadeOS().identityKnown) return false;
    if (section_.valid() && mutex_.valid()) return true;
    mutex_.reset(OpenMutexW(SYNCHRONIZE | MUTEX_MODIFY_STATE, FALSE, kMutexName));
    if (!mutex_.valid() && GetLastError() == ERROR_FILE_NOT_FOUND)
    {
        TicketSecurity security;
        if (!security.Init(SYNCHRONIZE | MUTEX_MODIFY_STATE)) return false;
        mutex_.reset(CreateMutexW(security.Get(), FALSE, kMutexName));
        if (mutex_.valid() && GetLastError() != ERROR_ALREADY_EXISTS)
            JadeOS().shareTicket(mutex_.get(), 1 /* IE_EPM_OBJECT_MUTEX */, SYNCHRONIZE | MUTEX_MODIFY_STATE);
        if (!mutex_.valid() && GetLastError() == ERROR_ACCESS_DENIED)
            mutex_.reset(OpenMutexW(SYNCHRONIZE | MUTEX_MODIFY_STATE, FALSE, kMutexName));
    }
    if (!mutex_.valid()) return false;
    TicketLock lock(mutex_.get());
    if (!lock.acquired()) return false;

    section_.reset(OpenFileMappingW(FILE_MAP_WRITE, FALSE, kSectionName));
    if (!section_.valid() && GetLastError() == ERROR_FILE_NOT_FOUND)
    {
        TicketSecurity security;
        if (!security.Init(SECTION_MAP_READ | SECTION_MAP_WRITE | SECTION_QUERY)) return false;
        section_.reset(CreateFileMappingW(INVALID_HANDLE_VALUE, security.Get(), PAGE_READWRITE,
            0, sizeof(TicketSection), kSectionName));
        if (section_.valid() && GetLastError() != ERROR_ALREADY_EXISTS)
            JadeOS().shareTicket(section_.get(), 3 /* IE_EPM_OBJECT_SHARED_MEMORY */,
                                 SECTION_MAP_READ | SECTION_MAP_WRITE | SECTION_QUERY);
    }
    if (!section_.valid()) return false;
    TicketView view(section_.get());
    TicketSection* data = view.get();
    if (data && !data->version)
        data->version = kVersion;
    if (data && data->version == kVersion) return true;
    section_.reset();
    return false;
}

bool TicketStore::Access(const std::wstring& ticket, const std::wstring* publish, std::wstring* read, bool erase, bool* alreadyPublished)
{
    if (!IsTicketId(ticket) || (publish && (publish->empty() || publish->size() > kMaxTarget)) || !Open())
        return false;
    TicketLock lock(mutex_.get());
    if (!lock.acquired()) return false;
    TicketView view(section_.get());
    TicketSection* data = view.get();
    if (!data || data->version != kVersion) return false;

    const DWORD now = GetTickCount();
    TicketRecord* empty = NULL;
    for (size_t i = 0; i < kSlots; ++i)
    {
        TicketRecord& entry = data->records[i];
        if (entry.length > kMaxTarget || (entry.length && now - entry.created >= kTicketLifetime))
            SecureZeroMemory(&entry, sizeof(entry));
        if (!entry.length)
        {
            if (!empty) empty = &entry;
            continue;
        }
        if (entry.id[36] != L'\0' || _wcsnicmp(entry.id, ticket.c_str(), 36) != 0)
            continue;
        if (publish)
        {
            if (alreadyPublished) *alreadyPublished = true;
            return false;
        }
        if (read) read->assign(entry.target, entry.length);
        if (erase) SecureZeroMemory(&entry, sizeof(entry));
        return true;
    }
    if (!publish || !empty) return false;
    empty->created = now;
    memcpy(empty->id, ticket.c_str(), sizeof(empty->id));
    memcpy(empty->target, publish->c_str(), (publish->size() + 1) * sizeof(WCHAR));
    empty->length = static_cast<DWORD>(publish->size());
    return true;
}

namespace
{
    std::wstring TicketFile(const std::wstring& key, SECURITY_ATTRIBUTES* security = NULL)
    {
        wchar_t system[MAX_PATH];
        const UINT length = GetSystemDirectoryW(system, _countof(system));
        if (!length || length >= _countof(system)) return std::wstring();
        const std::wstring library = std::wstring(system) + L"\\shell32.dll";
        HMODULE shell = GetModuleHandleW(L"shell32.dll");
        const bool loaded = !shell;
        if (loaded) shell = LoadLibraryW(library.c_str());
        if (!shell) return std::wstring();
        typedef HRESULT (WINAPI* KnownFolderPath)(REFGUID, DWORD, HANDLE, PWSTR*);
        KnownFolderPath getPath = reinterpret_cast<KnownFolderPath>(
            GetProcAddress(shell, "SHGetKnownFolderPath"));
        const GUID localLow = {0xa520a1a4, 0x1780, 0x4ff6, {0xbd, 0x18, 0x16, 0x73, 0x43, 0xc5, 0xaf, 0x16}};
        PWSTR path = NULL;
        const HRESULT hr = getPath ? getPath(localLow, 0x8000, NULL, &path) : E_NOTIMPL;
        if (loaded) FreeLibrary(shell);
        if (FAILED(hr) || !path) return std::wstring();
        const std::wstring directory = std::wstring(path) + L"\\Temp";
        CoTaskMemFree(path);
        if (security) CreateDirectoryW(directory.c_str(), security);
        const DWORD attrs = GetFileAttributesW(directory.c_str());
        if (attrs == INVALID_FILE_ATTRIBUTES || !(attrs & FILE_ATTRIBUTE_DIRECTORY) ||
            (attrs & FILE_ATTRIBUTE_REPARSE_POINT)) return std::wstring();
        return directory + L"\\Jade-" + key + L".ticket";
    }

    bool PublishTicketFile(const std::wstring& key, const std::wstring& target)
    {
        // The address of an InPrivate page never goes into a file.
        const HMODULE frame = GetModuleHandleW(L"ieframe.dll");
        const auto inPrivate = reinterpret_cast<BOOL (WINAPI*)()>(
            frame ? GetProcAddress(frame, "IEIsInPrivateBrowsing") : NULL);
        if (inPrivate && inPrivate()) return false;
        TicketSecurity security;
        if (!security.Init(FILE_GENERIC_READ | FILE_GENERIC_WRITE | DELETE)) return false;
        const std::wstring path = TicketFile(key, security.Get());
        if (path.empty()) return false;
        Handle file(CreateFileW(path.c_str(), GENERIC_WRITE, 0, security.Get(), CREATE_NEW,
            FILE_ATTRIBUTE_TEMPORARY | FILE_FLAG_OPEN_REPARSE_POINT, NULL));
        if (!file.valid()) return false;
        TicketRecord record = {0};
        record.created = GetTickCount();
        record.length = static_cast<DWORD>(target.size());
        memcpy(record.id, key.c_str(), sizeof(record.id));
        memcpy(record.target, target.c_str(), (target.size() + 1) * sizeof(WCHAR));
        DWORD written = 0;
        return WriteFile(file.get(), &record, sizeof(record), &written, NULL) && written == sizeof(record);
    }

    bool ReadTicketFile(const std::wstring& key, std::wstring* target, bool erase)
    {
        const std::wstring path = TicketFile(key);
        if (path.empty()) return false;
        const DWORD access = GENERIC_READ | (erase ? DELETE : 0);
        const DWORD flags = FILE_FLAG_OPEN_REPARSE_POINT | (erase ? FILE_FLAG_DELETE_ON_CLOSE : 0);
        Handle file(CreateFileW(path.c_str(), access, 0, NULL, OPEN_EXISTING, flags, NULL));
        if (!file.valid()) return false;
        BY_HANDLE_FILE_INFORMATION info = {0};
        if (!GetFileInformationByHandle(file.get(), &info) ||
            (info.dwFileAttributes & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DIRECTORY)) ||
            info.nNumberOfLinks != 1 || info.nFileSizeHigh || info.nFileSizeLow != sizeof(TicketRecord))
            return false;
        FILETIME now;
        GetSystemTimeAsFileTime(&now);
        ULARGE_INTEGER current, created;
        current.LowPart = now.dwLowDateTime;
        current.HighPart = now.dwHighDateTime;
        created.LowPart = info.ftCreationTime.dwLowDateTime;
        created.HighPart = info.ftCreationTime.dwHighDateTime;
        if (current.QuadPart < created.QuadPart ||
            current.QuadPart - created.QuadPart >= kTicketLifetime * 10000ULL)
            return false;
        TicketRecord record;
        DWORD read = 0;
        if (!ReadFile(file.get(), &record, sizeof(record), &read, NULL) || read != sizeof(record) ||
            !record.length || record.length > kMaxTarget || record.id[36] ||
            _wcsnicmp(record.id, key.c_str(), 36) != 0)
            return false;
        if (target) target->assign(record.target, record.length);
        return true;
    }
}

bool TicketStore::Publish(const std::wstring& ticket, const std::wstring& target)
{
    const std::wstring key = NormalizeTicketId(ticket);
    if (key.empty() || target.empty() || target.size() > kMaxTarget) return false;
    // Publish to only one backend so there is only one possible claim.
    bool alreadyPublished = false;
    if (Access(key, &target, NULL, false, &alreadyPublished)) return true;
    return !alreadyPublished && PublishTicketFile(key, target);
}

bool TicketStore::Peek(const std::wstring& ticket, std::wstring& target)
{
    const std::wstring key = NormalizeTicketId(ticket);
    target.clear();
    return !key.empty() && (Access(key, NULL, &target) || ReadTicketFile(key, &target, false));
}

bool TicketStore::Consume(const std::wstring& ticket, std::wstring& target)
{
    const std::wstring key = NormalizeTicketId(ticket);
    target.clear();
    return !key.empty() && (Access(key, NULL, &target, true) || ReadTicketFile(key, &target, true));
}

bool TicketStore::Contains(const std::wstring& ticket)
{
    const std::wstring key = NormalizeTicketId(ticket);
    return !key.empty() && (Access(key, NULL, NULL) || ReadTicketFile(key, NULL, false));
}

void TicketStore::Remove(const std::wstring& ticket)
{
    std::wstring discarded;
    if (!ticket.empty()) Consume(ticket, discarded);
}

std::wstring FindJadeShell(const std::wstring& directory)
{
    if (directory.empty()) return std::wstring();
    const std::wstring suffix = L"\\vega\\vega.exe";
    const std::wstring local = directory + suffix;
    if (PackagedFileExists(local)) return local;
    const std::wstring shared = PackageRoot(directory) + suffix;
    if (shared != local && PackagedFileExists(shared)) return shared;
    return FindPackagedShell(directory);
}
