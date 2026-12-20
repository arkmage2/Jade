// Shared by the in-process host and the bridge. No Win7/8 import-library
// dependencies. Process identity is immutable, unlike an impersonating thread.
#pragma once
#include "Platform.h"

struct JadeRuntime
{
    DWORD major = 0, minor = 0, build = 0;
    bool wow64 = false, container = false, identityKnown = true;
    typedef HRESULT (WINAPI* IEAccess)(HANDLE, int, DWORD);
    IEAccess ieAccessApi = NULL;
    bool hasPackageFamily = false;
    BYTE package[SECURITY_MAX_SID_SIZE] = {};

    bool modern() const { return major > 6 || (major == 6 && minor >= 1); }
    bool supportsContainers() const { return major > 6 || (major == 6 && minor >= 2); }
    PSID sid() const { return container && identityKnown ? const_cast<BYTE*>(package) : NULL; }
    DWORD aceBytes() const
    {
        return sid() ? sizeof(ACCESS_ALLOWED_ACE) - sizeof(DWORD) + GetLengthSid(sid()) : 0;
    }
    bool grant(PACL acl, DWORD access) const
    {
        return identityKnown && (!container || AddAccessAllowedAce(acl, ACL_REVISION, access, sid()));
    }

    JadeRuntime()
    {
#if !defined(BUILD_LEGACY_X64) && !defined(BUILD_LEGACY_IE6)
        typedef LONG (WINAPI* RtlVersion)(OSVERSIONINFOW*);
        const auto version = reinterpret_cast<RtlVersion>(
            GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "RtlGetVersion"));
        OSVERSIONINFOW os = {sizeof(os)};
        if ((!version || version(&os) != 0) && !GetVersionExW(&os)) return;
        major = os.dwMajorVersion;
        minor = os.dwMinorVersion;
        build = os.dwBuildNumber;
        if (!modern()) return;
        const HMODULE kernel = GetModuleHandleW(L"kernel32.dll");
#ifndef _WIN64
        typedef BOOL (WINAPI* Wow64)(HANDLE, PBOOL);
        const auto queryWow = reinterpret_cast<Wow64>(GetProcAddress(kernel, "IsWow64Process"));
        BOOL underWow = FALSE;
        wow64 = queryWow && queryWow(GetCurrentProcess(), &underWow) && underWow;
#endif
        if (!supportsContainers()) return;
        HMODULE urlmon = GetModuleHandleW(L"urlmon.dll");
        if (urlmon)
            ieAccessApi = reinterpret_cast<IEAccess>(GetProcAddress(urlmon, "SetAccessForIEAppContainer"));
        // Package family is diagnostic only. Desktop IE can have a lowbox
        // token without packaged application identity.
        typedef LONG (WINAPI* Family)(UINT*, PWSTR);
        const auto family = reinterpret_cast<Family>(GetProcAddress(kernel, "GetCurrentPackageFamilyName"));
        UINT length = 0;
        hasPackageFamily = family && family(&length, NULL) == ERROR_INSUFFICIENT_BUFFER && length;
        identityKnown = false;
        HANDLE raw = NULL;
        if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &raw)) return;
        Handle token(raw);
        // TokenIsAppContainer (29) and TokenAppContainerSid (31) are
        // TOKEN_INFORMATION_CLASS values, not exported functions.
        DWORD value = 0, bytes = 0;
        if (!GetTokenInformation(raw, static_cast<TOKEN_INFORMATION_CLASS>(29),
                                 &value, sizeof(value), &bytes)) return;
        container = value != 0;
        if (container)
        {
            struct PackageInfo { PSID sid; BYTE storage[SECURITY_MAX_SID_SIZE]; } info = {};
            if (!GetTokenInformation(raw, static_cast<TOKEN_INFORMATION_CLASS>(31),
                    &info, sizeof(info), &bytes) || !info.sid || !IsValidSid(info.sid) ||
                    !CopySid(sizeof(package), package, info.sid)) return;
        }
        identityKnown = true;
#endif
    }

    // A non-container IE11 peer may create the shared handoff objects first.
    // Ask URLMON for the Internet package alone, never an all-packages grant.
    void shareTicket(HANDLE object, int type, DWORD access) const
    {
        if (object && !container && identityKnown && ieAccessApi && epmConfigured())
        {
            const DWORD saved = GetLastError();
            if (FAILED(ieAccessApi(object, type, access)))
                OutputDebugStringW(L"Jade: IE AppContainer ticket sharing unavailable.\n");
            SetLastError(saved);
        }
    }

    static const JadeRuntime& Current()
    {
        static const JadeRuntime runtime;
        return runtime;
    }

    // IE's Isolation preference is useful on NT 6.1 where there is no
    // AppContainer. Never use a registry preference as an access decision.
    bool epmConfigured() const
    {
        if (!modern()) return false;
        HKEY key = NULL;
        if (RegOpenKeyExW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Internet Explorer\\Main",
                          0, KEY_QUERY_VALUE, &key)) return false;
        wchar_t value[16] = {};
        DWORD type = 0, size = sizeof(value) - sizeof(wchar_t);
        const LONG result = RegQueryValueExW(key, L"Isolation", NULL, &type,
                                            reinterpret_cast<BYTE*>(value), &size);
        RegCloseKey(key);
        return result == ERROR_SUCCESS && type == REG_SZ && !_wcsicmp(value, L"PMEM");
    }
};

inline const JadeRuntime& JadeOS() { return JadeRuntime::Current(); }

WORD IeHostMajorVersion();
inline bool JadeEdgeHost()
{
#if defined(BUILD_LEGACY_X64) || defined(BUILD_LEGACY_IE6)
    return false;
#else
    if (!JadeOS().modern()) return false;
    static const WORD ie = IeHostMajorVersion();
    return ie == 10 || ie == 11;
#endif
}
