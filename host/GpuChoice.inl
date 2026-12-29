// Chooses the graphics backend of Vega. Included by Control.cpp only.
//
// The drivers are tested in ModernIEFrameBridge.exe, never inside IE. The result
// is kept for the graphics card and driver that gave it, because loading an old
// OpenGL driver takes most of a second at every start. A backend that passes the
// test and then fails in Vega is left out for a week, and the next one is used.
#include "Diagnostics.inl"

namespace
{
    const wchar_t kGpuKey[] = L"Software\\AppDataLow\\Software\\Jade\\Gpu";
    const DWORD kGoodDays = 30, kNoneDays = 1, kFailedDays = 7;
    const DWORD kProbeWait = 2000;

    CComAutoCriticalSection gpuLock;
    JadeGpuState gpuState;

    DWORD Today()
    {
        FILETIME now;
        GetSystemTimeAsFileTime(&now);
        return static_cast<DWORD>(((static_cast<ULONGLONG>(now.dwHighDateTime) << 32) | now.dwLowDateTime) / 864000000000ULL);
    }

    // The card, its driver and the Windows build. Another one needs a new test.
    Wide GpuAdapter()
    {
        const auto enumerate = reinterpret_cast<decltype(&::EnumDisplayDevicesW)>(
            GetProcAddress(GetModuleHandleW(L"user32.dll"), "EnumDisplayDevicesW"));
        Wide id;
        DISPLAY_DEVICEW device = {};
        for (DWORD i = 0; enumerate && i < 16; ++i)
        {
            device.cb = sizeof(device);
            if (!enumerate(NULL, i, &device, 0)) break;
            if (!(device.StateFlags & DISPLAY_DEVICE_PRIMARY_DEVICE)) continue;
            id = device.DeviceID[0] ? device.DeviceID : device.DeviceString;
            // "\Registry\Machine\System\CurrentControlSet\Control\Video\{...}\0000"
            const wchar_t machine[] = L"\\Registry\\Machine\\";
            CRegKey driver;
            wchar_t version[64] = {};
            ULONG length = _countof(version);
            if (HasPrefix(device.DeviceKey, machine) &&
                driver.Open(HKEY_LOCAL_MACHINE, device.DeviceKey + _countof(machine) - 1, KEY_QUERY_VALUE) == ERROR_SUCCESS &&
                driver.QueryStringValue(L"DriverVersion", version, &length) == ERROR_SUCCESS)
                id += Wide(L"|") + version;
            break;
        }
        OSVERSIONINFOW os = {sizeof(os)};
        GetVersionExW(&os);
        return id + L"|" + std::to_wstring(os.dwMajorVersion) + L"." + std::to_wstring(os.dwBuildNumber);
    }

    // Opens the results for the present card. Results of another one are dropped.
    bool OpenGpuResults(CRegKey& key)
    {
        if (key.Create(HKEY_CURRENT_USER, kGpuKey, NULL, 0, KEY_QUERY_VALUE | KEY_SET_VALUE) != ERROR_SUCCESS)
            return false;
        const Wide adapter = GpuAdapter();
        wchar_t known[400] = {};
        ULONG length = _countof(known);
        if (key.QueryStringValue(L"Adapter", known, &length) == ERROR_SUCCESS && adapter == known) return true;
        for (const wchar_t* name : {L"Backend", L"Day", L"Time", L"Failed9", L"Failed11", L"Failed21",
                L"FailedDay9", L"FailedDay11", L"FailedDay21"})
            key.DeleteValue(name);
        return key.SetStringValue(L"Adapter", adapter.c_str()) == ERROR_SUCCESS;
    }

    DWORD FailedBackends(CRegKey& key)
    {
        DWORD skipped = 0;
        const DWORD today = Today();
        for (DWORD level : {9, 11, 21})
        {
            DWORD points = 0, day = 0;
            key.QueryDWORDValue((L"Failed" + std::to_wstring(level)).c_str(), points);
            key.QueryDWORDValue((L"FailedDay" + std::to_wstring(level)).c_str(), day);
            if (points >= 2 && today >= day && today - day < kFailedDays) skipped |= JadeGpuBit(level);
        }
        return skipped;
    }

    // Vega reports a backend that did not start, or that crashed until Chromium
    // gave it up. One such crash can be chance. Two in a week are not.
    void NoteGpuFailure(DWORD level, bool started)
    {
        CRegKey key;
        const DWORD bit = JadeGpuBit(level);
        if (!bit || !OpenGpuResults(key)) return;
        const Wide points = L"Failed" + std::to_wstring(level), days = L"FailedDay" + std::to_wstring(level);
        DWORD count = 0, day = 0;
        const DWORD today = Today();
        key.QueryDWORDValue(points.c_str(), count);
        key.QueryDWORDValue(days.c_str(), day);
        if (today < day || today - day >= kFailedDays) count = 0;
        count = (std::min)(count + (started ? 1 : 2), DWORD(2));
        key.SetDWORDValue(points.c_str(), count);
        key.SetDWORDValue(days.c_str(), today);
        key.DeleteValue(L"Backend");
        Trace(count >= 2 ? L"Jade GPU: backend failed in Vega, using another one from the next start" :
            L"Jade GPU: backend failed in Vega", level, started ? L"after it had worked" : L"at its start");
    }

    Wide GpuArguments(const Wide& directory, bool testAgain)
    {
        JadeGpuState state;
        CRegKey key;
        const bool stored = OpenGpuResults(key);
        if (stored) state.skipped = FailedBackends(key);
        DWORD day = 0;
        const DWORD today = Today();
        if (stored && !testAgain && key.QueryDWORDValue(L"Backend", state.probe) == ERROR_SUCCESS &&
            key.QueryDWORDValue(L"Day", day) == ERROR_SUCCESS && today >= day)
        {
            const DWORD bit = JadeGpuBit(state.probe);
            if (today - day < (bit ? kGoodDays : kNoneDays) && !(bit & state.skipped))
            {
                key.QueryDWORDValue(L"Time", state.elapsed);
                state.level = bit ? state.probe : 0;
                state.source = JadeGpuState::Remembered;
            }
        }
        if (state.source == JadeGpuState::Unknown)
        {
            // The bridge stores the result itself. After a slow first load it
            // continues alone, and the next start of Vega has the answer.
            if (stored) key.DeleteValue(L"Backend");
            state.probe = STILL_ACTIVE;
            state.source = JadeGpuState::Pending;
            PROCESS_INFORMATION pi = {};
            const Wide bridge = directory + L"\\ModernIEFrameBridge.exe";
            const DWORD start = GetTickCount();
            if (StartProcess(bridge, Quote(bridge) + L" --probe-gpu " + std::to_wstring(state.skipped),
                    directory, CREATE_NO_WINDOW, pi))
            {
                Handle process(pi.hProcess), thread(pi.hThread);
                if (WaitForSingleObject(process.get(), kProbeWait) == WAIT_OBJECT_0 &&
                    GetExitCodeProcess(process.get(), &state.probe))
                {
                    state.source = JadeGpuState::Probed;
                    if (JadeGpuBit(state.probe)) state.level = state.probe;
                }
            }
            state.elapsed = GetTickCount() - start;
        }
        {
            CComCritSecLock<CComAutoCriticalSection> lock(gpuLock);
            gpuState = state;
        }
        wchar_t detail[112];
        swprintf_s(detail, _countof(detail), L"probe=0x%08lX in %lums%s skipped=%lu", state.probe, state.elapsed,
            state.source == JadeGpuState::Remembered ? L" (remembered)" :
            state.source == JadeGpuState::Pending ? L" (still running)" : L"", state.skipped);
        Trace(state.level == 11 ? L"Jade GPU: hardware D3D11 selected" :
              state.level == 9 ? L"Jade GPU: hardware D3D9 selected" :
              state.level == 21 ? L"Jade GPU: hardware OpenGL selected" :
              L"Jade GPU: no usable hardware probe result, requesting software rendering", state.level, detail);
        return state.level == 11 ? L" --use-gl=angle --use-angle=d3d11" :
               state.level == 21 ? L" --use-gl=angle --use-angle=gl" :
               state.level == 9 ? L" --use-gl=angle --use-angle=d3d9" :
                    L" --use-gl=angle --use-angle=swiftshader --enable-unsafe-swiftshader";
    }
}

void JadeForgetGpuResults()
{
    CRegKey key;
    if (OpenGpuResults(key)) key.SetStringValue(L"Adapter", L"");
    Trace(L"Jade GPU: stored results removed");
}
