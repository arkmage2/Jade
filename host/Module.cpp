#include "Frame.h"
#include "JadeRuntime.inl"

Wide FindJadeShell(const Wide& directory);
FrameModule g_module;
#include <DeleteBrowsingHistory.h>
HRESULT ClearJadeBrowsingHistory(DWORD flags);

// IE8 enumerates add-ons for this callback. Advertise the interface on the
// registered BHO, while the options dialog can activate the handler directly.
class ATL_NO_VTABLE JadeBrowserHelper : public FrameBho, public IDeleteBrowsingHistory
{
public:
    DECLARE_NOT_AGGREGATABLE(JadeBrowserHelper)
    BEGIN_COM_MAP(JadeBrowserHelper)
        COM_INTERFACE_ENTRY(IDeleteBrowsingHistory)
        COM_INTERFACE_ENTRY_CHAIN(FrameBho)
    END_COM_MAP()

    STDMETHOD(DeleteBrowsingHistory)(DWORD flags)
    {
        return ClearJadeBrowsingHistory(flags);
    }
};
OBJECT_ENTRY_AUTO(CLSID_ModernIEFrameBho, JadeBrowserHelper)
OBJECT_ENTRY_AUTO(CLSID_ModernIEFrameControl, FrameControl)
#ifndef BUILD_LEGACY_IE6
OBJECT_ENTRY_AUTO(CLSID_ModernIEMimeFilter, MimeFilter)
OBJECT_ENTRY_AUTO(CLSID_ModernIEProtocol, ModernIEProtocol)
#endif

#ifndef BUILD_LEGACY_IE6
namespace
{
    const wchar_t kElevationPolicy[] =
        L"Software\\Microsoft\\Internet Explorer\\Low Rights\\ElevationPolicy\\";
#ifdef _WIN64
    const wchar_t kBridgePolicy[] = L"{A1CC6CEF-193D-4F70-89A4-6BB31B25F9CD}";
    const wchar_t kShellPolicy[] = L"{6960B168-0E02-4D14-9796-E8C7837DD5F1}";
#else
    const wchar_t kBridgePolicy[] = L"{CA27F049-620B-46A3-BC94-3464E22E7CD7}";
    const wchar_t kShellPolicy[] = L"{993C0316-85E1-4D56-8C5D-4B799A101FAD}";
#endif

    LONG WriteLowRightsPolicy(const wchar_t* id, const Wide& directory, const wchar_t* name)
    {
        HKEY key = NULL;
        const Wide path = Wide(kElevationPolicy) + id;
        LONG status = RegCreateKeyExW(HKEY_LOCAL_MACHINE, path.c_str(), 0, NULL,
                                      REG_OPTION_NON_VOLATILE, KEY_SET_VALUE, NULL, &key, NULL);
        if (status != ERROR_SUCCESS) return status;
        const DWORD lowIntegrity = 1;
        status = RegSetValueExW(key, L"AppName", 0, REG_SZ,
            reinterpret_cast<const BYTE*>(name), static_cast<DWORD>((wcslen(name) + 1) * sizeof(wchar_t)));
        if (status == ERROR_SUCCESS)
            status = RegSetValueExW(key, L"AppPath", 0, REG_SZ,
                reinterpret_cast<const BYTE*>(directory.c_str()),
                static_cast<DWORD>((directory.size() + 1) * sizeof(wchar_t)));
        if (status == ERROR_SUCCESS)
            status = RegSetValueExW(key, L"Policy", 0, REG_DWORD,
                reinterpret_cast<const BYTE*>(&lowIntegrity), sizeof(lowIntegrity));
        RegCloseKey(key);
        return status;
    }

    LONG RemoveLowRightsPolicy(const wchar_t* id)
    {
        const Wide path = Wide(kElevationPolicy) + id;
        const LONG status = RegDeleteKeyW(HKEY_LOCAL_MACHINE, path.c_str());
        // XP has no Low Rights policy until the first registration.
        return status == ERROR_FILE_NOT_FOUND || status == ERROR_PATH_NOT_FOUND ? ERROR_SUCCESS : status;
    }

    LONG ClearAddOnFlags(REFCLSID clsid)
    {
        wchar_t id[39];
        if (!StringFromGUID2(clsid, id, _countof(id))) return ERROR_INVALID_DATA;
        const Wide path = Wide(L"Software\\Microsoft\\Windows\\CurrentVersion\\Ext\\Settings\\") + id;
        HKEY key = NULL;
        LONG status = RegOpenKeyExW(HKEY_CURRENT_USER, path.c_str(), 0, KEY_SET_VALUE, &key);
        if (status == ERROR_FILE_NOT_FOUND || status == ERROR_PATH_NOT_FOUND) return ERROR_SUCCESS;
        if (status != ERROR_SUCCESS) return status;
        status = RegDeleteValueW(key, L"Flags");
        RegCloseKey(key);
        return status == ERROR_FILE_NOT_FOUND ? ERROR_SUCCESS : status;
    }

    LONG RemoveRetiredToolbar()
    {
        const wchar_t clsid[] = L"{6C69F7C2-A297-4315-9064-89FD52BC35AD}";
        HKEY toolbar = NULL;
        LONG status = RegOpenKeyExW(HKEY_LOCAL_MACHINE,
            L"Software\\Microsoft\\Internet Explorer\\Toolbar", 0, KEY_SET_VALUE, &toolbar);
        if (status == ERROR_SUCCESS)
        {
            status = RegDeleteValueW(toolbar, clsid);
            RegCloseKey(toolbar);
        }
        if (status != ERROR_SUCCESS && status != ERROR_FILE_NOT_FOUND &&
            status != ERROR_PATH_NOT_FOUND) return status;

        // The retired class registered only InprocServer32. Remove its owned keys
        // in the native registry view of this regsvr32 invocation.
        const Wide path = Wide(L"Software\\Classes\\CLSID\\") + clsid;
        status = RegDeleteKeyW(HKEY_LOCAL_MACHINE, (path + L"\\InprocServer32").c_str());
        if (status != ERROR_SUCCESS && status != ERROR_FILE_NOT_FOUND &&
            status != ERROR_PATH_NOT_FOUND) return status;
        status = RegDeleteKeyW(HKEY_LOCAL_MACHINE, path.c_str());
        return status == ERROR_FILE_NOT_FOUND || status == ERROR_PATH_NOT_FOUND ? ERROR_SUCCESS : status;
    }

#ifndef BUILD_LEGACY_X64
    // CATID_AppContainerCompatible is a compatibility declaration. Require
    // native validation for this Windows build in this registry view first.
    bool EpmValidated()
    {
        const auto& os = JadeOS();
        if (os.major != 6 || (os.build != 7601 && os.build != 9200 && os.build != 9600))
            return false;
        HKEY key = NULL;
        if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, L"Software\\Make It Shine Solutions\\Jade",
                          0, KEY_QUERY_VALUE, &key)) return false;
        DWORD build = 0, bytes = sizeof(build), type = 0;
        const LONG result = RegQueryValueExW(key, L"EpmValidatedBuild", NULL, &type,
                                             reinterpret_cast<BYTE*>(&build), &bytes);
        RegCloseKey(key);
        return result == ERROR_SUCCESS && type == REG_DWORD && bytes == sizeof(build) && build == os.build;
    }
#endif

    LONG RegisterIeSettings()
    {
        const Wide directory = ModuleDirectory();
        const Wide shell = FindJadeShell(directory);
        const size_t slash = shell.find_last_of(L'\\');
        if (slash == Wide::npos ||
            !PackagedFileExists(directory + L"\\ModernIEFrameBridge.exe"))
            return ERROR_FILE_NOT_FOUND;
        LONG status = WriteLowRightsPolicy(kBridgePolicy, directory, L"ModernIEFrameBridge.exe");
        if (status == ERROR_SUCCESS)
            status = WriteLowRightsPolicy(kShellPolicy, shell.substr(0, slash), shell.c_str() + slash + 1);
        if (status == ERROR_SUCCESS) status = RemoveRetiredToolbar();
        if (status == ERROR_SUCCESS) status = ClearAddOnFlags(CLSID_ModernIEFrameBho);
        if (status == ERROR_SUCCESS) status = ClearAddOnFlags(CLSID_ModernIEFrameControl);
        return status;
    }
}
#endif

extern "C" BOOL WINAPI DllMain(HINSTANCE, DWORD reason, LPVOID reserved)
{
    if (reason == DLL_PROCESS_ATTACH)
    {
        FrameControl::GetWndClassInfo().m_wc.lpszClassName = L"Jade.Control";
        FrameBho::GetWndClassInfo().m_wc.lpszClassName = L"Jade.Bho";
    }
    return g_module.DllMain(reason, reserved);
}

STDAPI DllCanUnloadNow() { return g_module.DllCanUnloadNow(); }
STDAPI DllGetClassObject(REFCLSID clsid, REFIID iid, LPVOID* out)
{
    return g_module.DllGetClassObject(clsid, iid, out);
}

STDAPI DllRegisterServer()
{
    HRESULT hr = g_module.DllRegisterServer();
#ifndef BUILD_LEGACY_IE6
    if (SUCCEEDED(hr))
    {
        hr = g_module.UpdateRegistryFromResource(IDR_PREAPPROVED, TRUE);
        if (SUCCEEDED(hr)) hr = HRESULT_FROM_WIN32(RegisterIeSettings());
#ifndef BUILD_LEGACY_X64
        // Both owning CLSID keys are removed by ATL on rollback and uninstall.
        if (SUCCEEDED(hr) && EpmValidated())
            hr = g_module.UpdateRegistryFromResource(105, TRUE);
#endif
        Trace(L"IE add-on registration", hr);
        if (FAILED(hr))
        {
            RemoveLowRightsPolicy(kShellPolicy);
            RemoveLowRightsPolicy(kBridgePolicy);
            g_module.UpdateRegistryFromResource(IDR_PREAPPROVED, FALSE);
            g_module.DllUnregisterServer();
        }
    }
#endif
    return hr;
}

STDAPI DllUnregisterServer()
{
    HRESULT hr = g_module.DllUnregisterServer();
#ifndef BUILD_LEGACY_IE6
    const HRESULT approval = g_module.UpdateRegistryFromResource(IDR_PREAPPROVED, FALSE);
    const LONG shell = RemoveLowRightsPolicy(kShellPolicy);
    const LONG bridge = RemoveLowRightsPolicy(kBridgePolicy);
    if (SUCCEEDED(hr)) hr = approval;
    if (SUCCEEDED(hr)) hr = HRESULT_FROM_WIN32(shell);
    if (SUCCEEDED(hr)) hr = HRESULT_FROM_WIN32(bridge);
    if (SUCCEEDED(hr)) hr = HRESULT_FROM_WIN32(RemoveRetiredToolbar());
#endif
    return hr;
}
