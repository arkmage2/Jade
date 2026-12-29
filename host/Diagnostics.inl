// What Control.cpp reports to the Diagnostics and Performance pages. Tabs can run
// on different threads, so the pages only ever get copies.
#pragma once

struct JadeGpuState
{
    enum Source { Unknown, Probed, Remembered, Pending, SafeMode };
    Source source = Unknown;
    DWORD level = 0;      // 9, 11 or 21, else software.
    DWORD probe = 0;      // The exit code of the graphics test.
    DWORD elapsed = 0;    // Milliseconds of that test.
    DWORD skipped = 0;    // Backends that failed recently, see JadeGpuBit().
};

struct JadeFlushState
{
    enum Result { None, Pending, Saved, Unanswered };
    Result result = None;
    SYSTEMTIME when = {};
    DWORD elapsed = 0;
};

struct JadeTabState
{
    DWORD thread = 0, seen = 0;     // The tab's thread, and the tick of this copy.
    DWORD engine = 0;               // Process id of its Vega.
    bool addon = false, document = false, shown = false, pipe = false, joined = false, locked = false;
    Wide profile;
    Wide error;                     // The last failed navigation, without the address.
    unsigned long commits = 0;
};

struct JadeEngineReport
{
    std::string diagnostics, processes;
    DWORD diagnosticsTick = 0, processesTick = 0;
};

struct JadeHostReport
{
    JadeGpuState gpu;
    JadeFlushState flush;
    Wide media, external, navigation;  // The last reply, link and failure.
    std::vector<JadeTabState> tabs;
    std::map<DWORD, JadeEngineReport> engines;
};

const LONG kAskDiagnostics = 1, kAskProcesses = 2;

void JadeAskEngines(LONG what);
void JadeCollectReport(JadeHostReport& report);
void JadeForgetGpuResults();
Wide JadeCleanText(const Wide& text);
bool JadeInPrivate();

inline DWORD JadeGpuBit(DWORD level) { return level == 11 ? 1 : level == 21 ? 2 : level == 9 ? 4 : 0; }
inline const wchar_t* JadeGpuName(DWORD level)
{
    return level == 11 ? L"Direct3D 11" : level == 21 ? L"OpenGL" : level == 9 ? L"Direct3D 9" : L"";
}
