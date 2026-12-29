// The Diagnostics and Performance pages of Jade Options. Both only show what
// Jade and Vega report about themselves. Nothing here guesses.
#define ISOLATION_AWARE_ENABLED 1
#include "Frame.h"
#include "JadeRuntime.inl"
#include "LogPrivacy.inl"
#include "Diagnostics.inl"
#include <commctrl.h>
#include <prsht.h>
#include <atlenc.h>
#include <shellapi.h>
#include <algorithm>

Wide JadeOptionText(UINT id);
Wide JadeOptionTextEnglish(UINT id);
void UseJadeDialogFont(HWND dialog);
Wide JadeSetting(const wchar_t* name, const wchar_t* fallback);

namespace
{
    const UINT_PTR kAsk = 1, kShow = 2;

    typedef std::map<std::string, Wide> Fields;
    typedef std::vector<std::pair<Wide, Wide>> Rows;

    struct Words
    {
        bool english;
        Wide operator()(UINT id) const { return english ? JadeOptionTextEnglish(id) : JadeOptionText(id); }
        Wide operator()(UINT id, const Wide& value) const
        {
            Wide text = (*this)(id);
            const size_t at = text.find(L"%1");
            return at == Wide::npos ? text : text.replace(at, 2, value);
        }
    };

    Wide FromUtf8(const std::string& text)
    {
        if (text.empty()) return Wide();
        const int size = static_cast<int>(text.size());
        Wide result(MultiByteToWideChar(CP_UTF8, 0, text.data(), size, NULL, 0), L'\0');
        if (!result.empty()) MultiByteToWideChar(CP_UTF8, 0, text.data(), size, &result[0], static_cast<int>(result.size()));
        return result;
    }

    std::string ToUtf8(const Wide& text)
    {
        if (text.empty()) return std::string();
        const int size = static_cast<int>(text.size());
        std::string result(WideCharToMultiByte(CP_UTF8, 0, text.data(), size, NULL, 0, NULL, NULL), '\0');
        if (!result.empty())
            WideCharToMultiByte(CP_UTF8, 0, text.data(), size, &result[0], static_cast<int>(result.size()), NULL, NULL);
        return result;
    }

    std::vector<std::string> Split(const std::string& text, char mark)
    {
        std::vector<std::string> parts;
        for (size_t from = 0;;)
        {
            const size_t end = text.find(mark, from);
            parts.push_back(text.substr(from, end - from));
            if (end == std::string::npos) return parts;
            from = end + 1;
        }
    }

    Fields ReadFields(const std::string& line)
    {
        Fields fields;
        const std::vector<std::string> parts = Split(line, '|');
        for (size_t i = 1; i < parts.size(); ++i)
        {
            const size_t equals = parts[i].find('=');
            if (equals != std::string::npos) fields[parts[i].substr(0, equals)] = FromUtf8(parts[i].substr(equals + 1));
        }
        return fields;
    }

    // The tab in front of the dialog, else the one that reported last.
    const JadeTabState* CurrentTab(const JadeHostReport& report)
    {
        const JadeTabState* found = NULL;
        for (const JadeTabState& tab : report.tabs)
        {
            if (tab.thread == GetCurrentThreadId() && tab.shown) return &tab;
            if (!found || static_cast<LONG>(tab.seen - found->seen) > 0) found = &tab;
        }
        return found;
    }

    Wide Hex(DWORD value)
    {
        wchar_t text[16];
        swprintf_s(text, _countof(text), L"0x%08lX", value);
        return text;
    }

    Wide Clock(const SYSTEMTIME& time)
    {
        wchar_t text[16];
        swprintf_s(text, _countof(text), L"%02u:%02u:%02u", time.wHour, time.wMinute, time.wSecond);
        return text;
    }

    Wide VersionText(const wchar_t* path, bool product)
    {
        DWORD ignored = 0;
        const DWORD size = GetFileVersionInfoSizeW(path, &ignored);
        std::vector<BYTE> data(size + 1);
        VS_FIXEDFILEINFO* fixed = NULL;
        wchar_t* text = NULL;
        UINT length = 0;
        if (!size || !GetFileVersionInfoW(path, 0, size, &data[0])) return L"?";
        if (product && VerQueryValueW(&data[0], L"\\StringFileInfo\\040904B0\\ProductVersion",
                reinterpret_cast<void**>(&text), &length) && length) return text;
        if (!VerQueryValueW(&data[0], L"\\", reinterpret_cast<void**>(&fixed), &length) || length < sizeof(*fixed)) return L"?";
        wchar_t number[48];
        swprintf_s(number, _countof(number), L"%u.%u.%u.%u", HIWORD(fixed->dwFileVersionMS), LOWORD(fixed->dwFileVersionMS),
            HIWORD(fixed->dwFileVersionLS), LOWORD(fixed->dwFileVersionLS));
        return number;
    }

    Wide Versions()
    {
        wchar_t module[MAX_PATH] = {}, browser[MAX_PATH] = {};
        GetModuleFileNameW(_AtlBaseModule.GetModuleInstance(), module, _countof(module) - 1);
        GetModuleFileNameW(NULL, browser, _countof(browser) - 1);
        OSVERSIONINFOEXW os = {sizeof(os)};
        typedef LONG (WINAPI* RtlVersion)(OSVERSIONINFOEXW*);
        const auto real = reinterpret_cast<RtlVersion>(GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "RtlGetVersion"));
        if (!real || real(&os)) GetVersionExW(reinterpret_cast<OSVERSIONINFOW*>(&os));
        wchar_t text[96];
        swprintf_s(text, _countof(text), L", Windows %lu.%lu.%lu SP%u, %u-bit tab", os.dwMajorVersion, os.dwMinorVersion,
            os.dwBuildNumber, os.wServicePackMajor, static_cast<unsigned>(sizeof(void*) * 8));
        return L"Jade " + VersionText(module, true) + L", " + L"Internet Explorer " + VersionText(browser, false) + text;
    }

    Wide Backends(DWORD bits)
    {
        Wide list;
        for (DWORD level : {11, 21, 9})
            if (bits & JadeGpuBit(level)) list += (list.empty() ? L"" : L", ") + Wide(JadeGpuName(level));
        return list;
    }

    Rows BuildRows(const JadeHostReport& report, bool english)
    {
        const Words word = {english};
        const JadeTabState* tab = CurrentTab(report);
        const auto engine = tab ? report.engines.find(tab->engine) : report.engines.end();
        Fields vega;
        if (engine != report.engines.end()) vega = ReadFields(engine->second.diagnostics);
        const bool known = !vega.empty();
        const auto field = [&](const char* name) { return known && !vega[name].empty() ? vega[name] : word(682); };
        Rows rows;
        const auto add = [&](UINT id, const Wide& value) { rows.push_back(std::make_pair(word(id), value)); };

        // Graphics
        const JadeGpuState& gpu = report.gpu;
        Wide value = !known || vega["ready"] != L"1" ? word(682) : word(vega["gpu"] == L"1" ? 680 : 681);
        if (known && vega["gpu"] == L"1" && !vega["renderer"].empty()) value += L" - " + vega["renderer"];
        else if (known && !vega["reason"].empty()) value += L" - " + vega["reason"];
        add(640, value);
        value = gpu.source == JadeGpuState::SafeMode ? word(687) : gpu.source == JadeGpuState::Unknown ? word(682) :
            JadeGpuBit(gpu.level) ? Wide(JadeGpuName(gpu.level)) : word(681);
        if (gpu.source == JadeGpuState::Remembered) value += L", " + word(688);
        if (gpu.source == JadeGpuState::Probed) value += L", " + word(689);
        if (gpu.source == JadeGpuState::Pending) value += L", " + word(690);
        if (gpu.skipped) value += L", " + word(691, Backends(gpu.skipped));
        add(641, value);
        add(642, gpu.source == JadeGpuState::Unknown || gpu.source == JadeGpuState::SafeMode ? word(685) :
            Hex(gpu.probe) + L", " + std::to_wstring(gpu.elapsed) + L" ms");
        value = field("crashes");
        if (known && !vega["exit"].empty()) value += L", " + vega["exit"];
        if (known) value += L", " + word(692, vega["init"]);
        add(643, value);

        // Media. "+" and "-" come from Vega.
        const auto codecs = [&](const char* name)
        {
            if (!known) return word(682);
            Wide list, missing;
            for (const std::string& part : Split(ToUtf8(vega[name]), ','))
            {
                Wide codec = FromUtf8(part);
                codec.erase(0, codec.find_first_not_of(L' '));
                if (codec.size() < 2) continue;
                Wide& target = codec.back() == L'+' ? list : missing;
                codec.pop_back();
                if (codec == L"AV1" && &target == &list && JadeSetting(L"AllowAV1", L"0") != L"1") codec += L" (" + word(693) + L")";
                target += (target.empty() ? L"" : L", ") + codec;
            }
            if (!missing.empty()) list += (list.empty() ? L"" : L"; ") + word(686, missing);
            return list;
        };
        add(644, codecs("video"));
        add(645, codecs("audio"));
        add(646, known && vega["media"].empty() ? word(685) : field("media"));
        add(647, report.media.empty() ? word(685) : report.media);
        add(648, field("widevine"));

        // Profile
        add(649, !tab || tab->profile.empty() ? word(682) : tab->profile);
        add(650, !tab ? word(682) : tab->joined ? word(695) : tab->locked ? word(694) : word(696));
        const JadeFlushState& flush = report.flush;
        add(651, flush.result == JadeFlushState::None ? word(685) : flush.result == JadeFlushState::Pending ? word(696) :
            word(flush.result == JadeFlushState::Saved ? 697 : 698) + L", " + Clock(flush.when) + L", " + std::to_wstring(flush.elapsed) + L" ms");
        add(652, JadeInPrivate() ? word(699) : word(684));

        // Internet Explorer
        add(653, !tab ? word(682) : word(tab->addon ? 683 : 684));
        add(654, !tab ? word(682) : word(tab->document ? 700 : 701));
        add(655, !tab ? word(682) : word(tab->pipe ? 702 : 703));
        add(656, field("proxy"));
        value = tab ? word(704, std::to_wstring(tab->commits)) : word(682);
        const Wide& failure = tab && !tab->error.empty() ? tab->error : report.navigation;
        if (!failure.empty()) value += L", " + failure;
        add(657, value);
        add(658, report.external.empty() ? word(685) : report.external);
        add(659, Versions());
        return rows;
    }

    struct Process
    {
        std::string role;
        Wide name;
        DWORD pid = 0;
        ULONGLONG cpu = 0, now = 0, working = 0, own = 0;
        double load = -1;   // Percent of the computer. Negative before the second look.
    };

    std::vector<Process> ReadProcesses(const JadeHostReport& report)
    {
        std::vector<Process> list;
        for (const auto& engine : report.engines)
        {
            // An engine that has closed no longer answers.
            if (engine.second.processes.empty() || GetTickCount() - engine.second.processesTick > 15000) continue;
            const std::vector<std::string> parts = Split(engine.second.processes, '|');
            for (size_t i = 2; i < parts.size(); ++i)
            {
                const std::vector<std::string> entry = Split(parts[i], ';');
                if (entry.size() != 6) continue;
                Process process;
                process.now = _strtoui64(parts[1].c_str(), NULL, 10);
                process.pid = strtoul(entry[0].c_str(), NULL, 10);
                process.role = entry[1];
                process.cpu = _strtoui64(entry[2].c_str(), NULL, 10);
                process.working = _strtoui64(entry[3].c_str(), NULL, 10);
                process.own = _strtoui64(entry[4].c_str(), NULL, 10);
                int size = Base64DecodeGetRequiredLength(static_cast<int>(entry[5].size()));
                std::string bytes(size + 1, '\0');
                if (!entry[5].empty() && Base64Decode(entry[5].c_str(), static_cast<int>(entry[5].size()),
                        reinterpret_cast<BYTE*>(&bytes[0]), &size)) process.name = FromUtf8(bytes.substr(0, size));
                for (wchar_t& ch : process.name) if (ch < 32) ch = L' ';
                if (process.pid) list.push_back(process);
            }
        }
        return list;
    }

    // Names of pages are for the screen only, never for a report.
    Wide RoleText(const Process& process, const Words& word, bool names)
    {
        const Wide name = names ? process.name : Wide(L"-");
        if (process.role == "TAB") return word(722, name);
        if (process.role == "POPUP") return word(723, name);
        if (process.role == "FRAME") return word(724, name);
        if (process.role == "DEVTOOLS") return word(725, name);
        if (process.role == "BROWSER") return word(726);
        if (process.role == "GPU") return word(727);
        if (process.role == "UTILITY") return word(728, process.name);
        return word(729);
    }

    Wide Megabytes(ULONGLONG kilobytes)
    {
        wchar_t text[32];
        swprintf_s(text, _countof(text), L"%.1f MB", static_cast<double>(kilobytes) / 1024);
        return text;
    }

    Wide Percent(double load)
    {
        if (load < 0) return L"\u2026";
        wchar_t text[16];
        swprintf_s(text, _countof(text), L"%.1f%%", load);
        return text;
    }

    Wide ReportText()
    {
        JadeHostReport report;
        JadeCollectReport(report);
        const Words word = {true};
        SYSTEMTIME now;
        GetLocalTime(&now);
        wchar_t date[48];
        swprintf_s(date, _countof(date), L"Jade diagnostics, %04u-%02u-%02u ", now.wYear, now.wMonth, now.wDay);
        Wide text = date + Clock(now) + L"\r\n\r\n";
        if (!CurrentTab(report)) text += word(705) + L"\r\n\r\n";
        for (const auto& row : BuildRows(report, true)) text += row.first + L": " + row.second + L"\r\n";
        const std::vector<Process> processes = ReadProcesses(report);
        if (!processes.empty()) text += L"\r\n";
        for (const Process& process : processes)
            text += RoleText(process, word, false) + L", PID " + std::to_wstring(process.pid) + L", " + Megabytes(process.working) +
                L", private " + Megabytes(process.own) + L", CPU time " + std::to_wstring(process.cpu / 1000) + L" s\r\n";
        // The rows are safe already. This also covers what a driver or a
        // decoder may have put into its own name.
        return JadeCleanText(text);
    }

    // The newest part of a log, cut at the start of a line.
    void AppendLog(const Wide& path, const Wide& name, std::string& out)
    {
        Handle file(CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL,
            OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT, NULL));
        LARGE_INTEGER size = {}, from = {};
        const LONGLONG limit = 2 * 1024 * 1024;
        if (!file.valid() || !GetFileSizeEx(file.get(), &size) || !size.QuadPart) return;
        from.QuadPart = (std::max)(size.QuadPart - limit, 0LL);
        std::string bytes(static_cast<size_t>(size.QuadPart - from.QuadPart), '\0');
        DWORD read = 0;
        if (!SetFilePointerEx(file.get(), from, NULL, FILE_BEGIN) ||
            !ReadFile(file.get(), &bytes[0], static_cast<DWORD>(bytes.size()), &read, NULL)) return;
        bytes.resize(read);
        if (from.QuadPart) bytes.erase(0, bytes.find('\n') + 1);
        out += "\r\n===== " + ToUtf8(name) + " =====\r\n";
        // Logs of earlier versions still have everything in them.
        out += jade_log::Clean(bytes);
    }

    struct LogFile { Wide name; ULONGLONG time; };

    std::vector<LogFile> VegaLogs(const Wide& folder)
    {
        std::vector<LogFile> logs;
        WIN32_FIND_DATAW entry;
        const HANDLE scan = FindFirstFileExW((folder + L"Jade-vega-*.log").c_str(), FindExInfoStandard, &entry,
            FindExSearchNameMatch, NULL, 0);
        if (scan == INVALID_HANDLE_VALUE) return logs;
        do
        {
            if (entry.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)) continue;
            const LogFile log = {entry.cFileName, (static_cast<ULONGLONG>(entry.ftLastWriteTime.dwHighDateTime) << 32) |
                entry.ftLastWriteTime.dwLowDateTime};
            logs.push_back(log);
        } while (FindNextFileW(scan, &entry));
        FindClose(scan);
        std::sort(logs.begin(), logs.end(), [](const LogFile& a, const LogFile& b) { return a.time > b.time; });
        if (logs.size() > 3) logs.resize(3);
        return logs;
    }

    DWORD WriteCleanLogs(Wide& path)
    {
        const Wide log = DiagnosticFile(L"Jade.log");
        if (log.empty()) return ERROR_PATH_NOT_FOUND;
        const Wide folder = log.substr(0, log.find_last_of(L'\\') + 1);
        std::string text = "\xef\xbb\xbf" + ToUtf8(ReportText());
        AppendLog(log + L".old", L"Jade.log.old", text);
        AppendLog(log, L"Jade.log", text);
        for (const LogFile& vega : VegaLogs(folder))
        {
            AppendLog(folder + vega.name, vega.name, text);
            AppendLog(folder + vega.name + L".stdio", vega.name + L".stdio", text);
        }
        SYSTEMTIME now;
        GetLocalTime(&now);
        wchar_t name[64];
        swprintf_s(name, _countof(name), L"Jade-report-%04u%02u%02u-%02u%02u%02u.txt", now.wYear, now.wMonth, now.wDay,
            now.wHour, now.wMinute, now.wSecond);
        path = folder + name;
        Handle file(CreateFileW(path.c_str(), GENERIC_WRITE, 0, NULL, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, NULL));
        DWORD written = 0;
        if (!file.valid() || !WriteFile(file.get(), text.data(), static_cast<DWORD>(text.size()), &written, NULL)) return GetLastError();
        return written == text.size() ? ERROR_SUCCESS : ERROR_WRITE_FAULT;
    }

    HWND PrepareList(HWND dialog, int id, const std::vector<std::pair<Wide, int>>& columns)
    {
        const HWND list = GetDlgItem(dialog, id);
        SendMessageW(list, LVM_SETEXTENDEDLISTVIEWSTYLE, 0, LVS_EX_FULLROWSELECT | LVS_EX_LABELTIP | 0x00010000 /* LVS_EX_DOUBLEBUFFER */);
        RECT area = {};
        GetClientRect(list, &area);
        const int width = area.right - GetSystemMetrics(SM_CXVSCROLL);
        for (size_t i = 0; i < columns.size(); ++i)
        {
            LVCOLUMNW column = {};
            column.mask = LVCF_TEXT | LVCF_WIDTH | LVCF_SUBITEM | LVCF_FMT;
            column.fmt = i && columns.size() > 2 ? LVCFMT_RIGHT : LVCFMT_LEFT;
            column.cx = MulDiv(width, columns[i].second, 100);
            column.pszText = const_cast<wchar_t*>(columns[i].first.c_str());
            column.iSubItem = static_cast<int>(i);
            SendMessageW(list, LVM_INSERTCOLUMNW, i, reinterpret_cast<LPARAM>(&column));
        }
        return list;
    }

    // Changes only the cells that differ, so that the list keeps its selection,
    // its scroll position and its calm.
    void ShowCell(HWND list, int row, int column, const Wide& text)
    {
        LVITEMW item = {};
        item.iItem = row;
        item.iSubItem = column;
        item.pszText = const_cast<wchar_t*>(text.c_str());
        if (!column && row >= static_cast<int>(SendMessageW(list, LVM_GETITEMCOUNT, 0, 0)))
        {
            item.mask = LVIF_TEXT;
            SendMessageW(list, LVM_INSERTITEMW, 0, reinterpret_cast<LPARAM>(&item));
            return;
        }
        wchar_t present[1024] = {};
        LVITEMW current = {};
        current.iSubItem = column;
        current.pszText = present;
        current.cchTextMax = _countof(present);
        SendMessageW(list, LVM_GETITEMTEXTW, row, reinterpret_cast<LPARAM>(&current));
        if (text != present) SendMessageW(list, LVM_SETITEMTEXTW, row, reinterpret_cast<LPARAM>(&item));
    }

    void ShowDiagnostics(HWND dialog)
    {
        JadeHostReport report;
        JadeCollectReport(report);
        const HWND list = GetDlgItem(dialog, 581);
        const Rows rows = BuildRows(report, false);
        for (size_t i = 0; i < rows.size(); ++i)
        {
            ShowCell(list, static_cast<int>(i), 0, rows[i].first);
            ShowCell(list, static_cast<int>(i), 1, rows[i].second.substr(0, 1000));
        }
    }

    struct PerformanceState
    {
        std::map<DWORD, std::pair<ULONGLONG, ULONGLONG>> last;  // CPU time and clock by process.
        std::map<DWORD, double> load;
        DWORD shown = 0;
        UINT interval = 2000;
    };

    void ShowPerformance(HWND dialog, PerformanceState& state)
    {
        JadeHostReport report;
        JadeCollectReport(report);
        DWORD newest = 0;
        for (const auto& engine : report.engines)
            if (!engine.second.processes.empty()) newest += engine.second.processesTick;
        if (newest == state.shown && newest) return;
        state.shown = newest;
        const Words word = {false};
        std::vector<Process> list = ReadProcesses(report);
        SYSTEM_INFO system = {};
        GetSystemInfo(&system);
        std::map<DWORD, std::pair<ULONGLONG, ULONGLONG>> next;
        std::map<DWORD, double> loads;
        double total = 0;
        ULONGLONG memory = 0;
        bool measured = false;
        for (Process& process : list)
        {
            const auto old = state.last.find(process.pid);
            const auto kept = state.load.find(process.pid);
            if (old != state.last.end() && process.now > old->second.second && process.cpu >= old->second.first)
                process.load = (std::min)(100.0, 100.0 * (process.cpu - old->second.first) /
                    (process.now - old->second.second) / (std::max)(system.dwNumberOfProcessors, DWORD(1)));
            else if (kept != state.load.end())
                process.load = kept->second;
            next[process.pid] = std::make_pair(process.cpu, process.now);
            if (process.load >= 0)
            {
                loads[process.pid] = process.load;
                total += process.load;
                measured = true;
            }
            memory += process.own;
        }
        state.last.swap(next);
        state.load.swap(loads);
        // A steady order: pages first, then the shared processes.
        const auto rank = [](const Process& process)
        {
            return process.role == "TAB" ? 0 : process.role == "POPUP" ? 1 : process.role == "FRAME" ? 2 :
                process.role == "DEVTOOLS" ? 3 : process.role == "BROWSER" ? 4 : process.role == "GPU" ? 5 :
                process.role == "UTILITY" ? 6 : 7;
        };
        std::sort(list.begin(), list.end(), [&](const Process& a, const Process& b)
        {
            return rank(a) != rank(b) ? rank(a) < rank(b) : a.pid < b.pid;
        });
        const HWND view = GetDlgItem(dialog, 591);
        while (static_cast<size_t>(SendMessageW(view, LVM_GETITEMCOUNT, 0, 0)) > list.size())
            SendMessageW(view, LVM_DELETEITEM, list.size(), 0);
        for (size_t i = 0; i < list.size(); ++i)
        {
            const int row = static_cast<int>(i);
            ShowCell(view, row, 0, RoleText(list[i], word, true));
            ShowCell(view, row, 1, std::to_wstring(list[i].pid));
            ShowCell(view, row, 2, Percent(list[i].load));
            ShowCell(view, row, 3, Megabytes(list[i].working));
            ShowCell(view, row, 4, Megabytes(list[i].own));
        }
        Wide summary = list.empty() ? word(705) : word(721, std::to_wstring(list.size()));
        if (!list.empty())
        {
            size_t at = summary.find(L"%2");
            if (at != Wide::npos) summary.replace(at, 2, Percent(measured ? total : -1));
            at = summary.find(L"%3");
            if (at != Wide::npos) summary.replace(at, 2, Megabytes(memory));
        }
        SetDlgItemTextW(dialog, 595, summary.c_str());
    }

    void SetTimers(HWND dialog, LONG what, UINT interval)
    {
        KillTimer(dialog, kAsk);
        if (interval) SetTimer(dialog, kAsk, interval, NULL);
        // The answer comes through the tab's own timer a moment later.
        SetTimer(dialog, kShow, 250, NULL);
        JadeAskEngines(what);
    }
}

// Copies a report that is safe to publish. Also used by the General page.
bool JadeCopyReport(HWND dialog)
{
    const Wide text = ReportText();
    if (!OpenClipboard(dialog)) return false;
    bool copied = false;
    HGLOBAL memory = GlobalAlloc(GMEM_MOVEABLE, (text.size() + 1) * sizeof(wchar_t));
    if (void* target = memory ? GlobalLock(memory) : NULL)
    {
        memcpy(target, text.c_str(), (text.size() + 1) * sizeof(wchar_t));
        GlobalUnlock(memory);
        copied = EmptyClipboard() && SetClipboardData(CF_UNICODETEXT, memory);
        if (copied) memory = NULL;
    }
    if (memory) GlobalFree(memory);
    CloseClipboard();
    return copied;
}

INT_PTR CALLBACK JadeDiagnosticsPage(HWND dialog, UINT msg, WPARAM w, LPARAM l)
{
    if (msg == WM_NCDESTROY)
    {
        HFONT font = static_cast<HFONT>(RemovePropW(dialog, L"JadeDialogFont"));
        if (font) DeleteObject(font);
        return FALSE;
    }
    if (msg == WM_INITDIALOG)
    {
        UseJadeDialogFont(dialog);
        for (int i = 0; i < 3; ++i) SetDlgItemTextW(dialog, 582 + i, JadeOptionText(706 + i).c_str());
        PrepareList(dialog, 581, {{JadeOptionText(710), 32}, {JadeOptionText(711), 68}});
        ShowDiagnostics(dialog);
        return TRUE;
    }
    if (msg == WM_NOTIFY)
    {
        const UINT code = reinterpret_cast<NMHDR*>(l)->code;
        if (code == PSN_SETACTIVE) SetTimers(dialog, kAskDiagnostics | kAskProcesses, 2000);
        else if (code == PSN_KILLACTIVE)
        {
            KillTimer(dialog, kAsk);
            KillTimer(dialog, kShow);
        }
        else return FALSE;
        SetWindowLongPtrW(dialog, DWLP_MSGRESULT, 0);
        return TRUE;
    }
    if (msg == WM_TIMER)
    {
        if (w == kAsk) JadeAskEngines(kAskDiagnostics | kAskProcesses);
        else ShowDiagnostics(dialog);
        return TRUE;
    }
    if (msg != WM_COMMAND || HIWORD(w) != BN_CLICKED) return FALSE;
    switch (LOWORD(w))
    {
    case 582:
        if (JadeCopyReport(dialog)) SetDlgItemTextW(dialog, 585, JadeOptionText(709).c_str());
        else MessageBeep(MB_ICONWARNING);
        return TRUE;
    case 583:
        {
            Wide path;
            const DWORD error = WriteCleanLogs(path);
            Trace(L"Jade clean report written", error);
            if (error) MessageBeep(MB_ICONWARNING);
            else
            {
                SetDlgItemTextW(dialog, 585, path.substr(path.find_last_of(L'\\') + 1).c_str());
                ShellExecuteW(dialog, L"open", path.substr(0, path.find_last_of(L'\\')).c_str(), NULL, NULL, SW_SHOWNORMAL);
            }
        }
        return TRUE;
    case 584:
        JadeForgetGpuResults();
        SetDlgItemTextW(dialog, 585, JadeOptionText(712).c_str());
        return TRUE;
    }
    return FALSE;
}

INT_PTR CALLBACK JadePerformancePage(HWND dialog, UINT msg, WPARAM w, LPARAM l)
{
    if (msg == WM_NCDESTROY)
    {
        HFONT font = static_cast<HFONT>(RemovePropW(dialog, L"JadeDialogFont"));
        if (font) DeleteObject(font);
        delete reinterpret_cast<PerformanceState*>(SetWindowLongPtrW(dialog, DWLP_USER, 0));
        return FALSE;
    }
    if (msg == WM_INITDIALOG)
    {
        UseJadeDialogFont(dialog);
        SetWindowLongPtrW(dialog, DWLP_USER, reinterpret_cast<LONG_PTR>(new PerformanceState));
        PrepareList(dialog, 591, {{JadeOptionText(713), 44}, {L"PID", 11}, {JadeOptionText(714), 12},
            {JadeOptionText(715), 16}, {JadeOptionText(716), 17}});
        SetDlgItemTextW(dialog, 592, JadeOptionText(717).c_str());
        for (UINT id = 718; id < 722; ++id)
            SendDlgItemMessageW(dialog, 593, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(JadeOptionText(id == 721 ? 730 : id).c_str()));
        SendDlgItemMessageW(dialog, 593, CB_SETCURSEL, 1, 0);
        SetDlgItemTextW(dialog, 594, JadeOptionText(731).c_str());
        return TRUE;
    }
    PerformanceState* state = reinterpret_cast<PerformanceState*>(GetWindowLongPtrW(dialog, DWLP_USER));
    if (!state) return FALSE;
    if (msg == WM_NOTIFY)
    {
        const UINT code = reinterpret_cast<NMHDR*>(l)->code;
        if (code == PSN_SETACTIVE) SetTimers(dialog, kAskProcesses, state->interval);
        else if (code == PSN_KILLACTIVE)
        {
            KillTimer(dialog, kAsk);
            KillTimer(dialog, kShow);
        }
        else return FALSE;
        SetWindowLongPtrW(dialog, DWLP_MSGRESULT, 0);
        return TRUE;
    }
    if (msg == WM_TIMER)
    {
        if (w == kAsk) JadeAskEngines(kAskProcesses);
        else ShowPerformance(dialog, *state);
        return TRUE;
    }
    if (msg != WM_COMMAND) return FALSE;
    if (LOWORD(w) == 594 && HIWORD(w) == BN_CLICKED)
    {
        JadeAskEngines(kAskProcesses);
        return TRUE;
    }
    if (LOWORD(w) == 593 && HIWORD(w) == CBN_SELCHANGE)
    {
        const UINT intervals[] = {1000, 2000, 5000, 0};
        const LRESULT choice = SendDlgItemMessageW(dialog, 593, CB_GETCURSEL, 0, 0);
        if (choice < 0 || choice >= static_cast<LRESULT>(_countof(intervals))) return TRUE;
        state->interval = intervals[choice];
        SetTimers(dialog, kAskProcesses, state->interval);
        return TRUE;
    }
    return FALSE;
}
