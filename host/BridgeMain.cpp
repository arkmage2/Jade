#include "TicketStore.h"
#include "JadeRuntime.inl"
#include "RuntimePaths.h"
#include <cstdlib>
#include <gl/GL.h>
#include <cstdio>
#include <cctype>
#include <d3d11.h>

std::wstring FindJadeShell(const std::wstring& directory);

namespace
{
    bool ProbeOpenGL(const std::wstring& system)
    {
        HMODULE library = ::LoadLibraryW((system + L"opengl32.dll").c_str());
        if (!library) return false;
        const auto make = reinterpret_cast<decltype(&wglMakeCurrent)>(
            ::GetProcAddress(library, "wglMakeCurrent"));
        const auto create = reinterpret_cast<decltype(&wglCreateContext)>(
            ::GetProcAddress(library, "wglCreateContext"));
        const auto remove = reinterpret_cast<decltype(&wglDeleteContext)>(
            ::GetProcAddress(library, "wglDeleteContext"));
        const auto getString = reinterpret_cast<decltype(&glGetString)>(
            ::GetProcAddress(library, "glGetString"));
        bool usable = false;
        if (make && create && remove && getString)
        {
            HWND window = ::CreateWindowExW(0, L"STATIC", NULL, WS_POPUP,
                0, 0, 32, 32, NULL, NULL, GetModuleHandleW(NULL), NULL);
            HDC dc = window ? ::GetDC(window) : NULL;
            PIXELFORMATDESCRIPTOR request = {};
            request.nSize = sizeof(request);
            request.nVersion = 1;
            request.dwFlags = PFD_DRAW_TO_WINDOW | PFD_SUPPORT_OPENGL | PFD_DOUBLEBUFFER;
            request.iPixelType = PFD_TYPE_RGBA;
            request.cColorBits = 24;
            request.cDepthBits = 24;
            int format = dc ? ::ChoosePixelFormat(dc, &request) : 0;
            PIXELFORMATDESCRIPTOR actual = {};
            if (format && ::DescribePixelFormat(dc, format, sizeof(actual), &actual) &&
                (!(actual.dwFlags & PFD_GENERIC_FORMAT) ||
                 (actual.dwFlags & PFD_GENERIC_ACCELERATED)) &&
                ::SetPixelFormat(dc, format, &actual))
            {
                HGLRC context = create(dc);
                if (context && make(dc, context))
                {
                    const auto* renderer = reinterpret_cast<const char*>(getString(GL_RENDERER));
                    const auto* version = reinterpret_cast<const char*>(getString(GL_VERSION));
                    std::string name = renderer ? renderer : "";
                    for (auto& ch : name) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
                    // The pinned ANGLE WGL backend requires OpenGL 3.2.
                    int major = 0, minor = 0;
                    if (version) sscanf_s(version, "%d.%d", &major, &minor);
                    usable = !name.empty() && (major > 3 || (major == 3 && minor >= 2)) &&
                        name.find("gdi generic") == std::string::npos &&
                        name.find("microsoft") == std::string::npos &&
                        name.find("llvmpipe") == std::string::npos &&
                        name.find("softpipe") == std::string::npos &&
                        name.find("swiftshader") == std::string::npos &&
                        name.find("software") == std::string::npos;
                    make(NULL, NULL);
                }
                if (context) remove(context);
            }
            if (dc) ::ReleaseDC(window, dc);
            if (window) ::DestroyWindow(window);
        }
        ::FreeLibrary(library);
        return usable;
    }

    int ProbeGpu()
    {
        wchar_t system[MAX_PATH] = {};
        const UINT n = GetSystemDirectoryW(system, MAX_PATH);
        if (!n || n >= MAX_PATH) return 0;
        const std::wstring prefix = std::wstring(system) + L"\\";
        const auto& os = JadeOS();

        // Vista's native DXGI implementation lacks IDXGIDevice2,
        // required by ANGLE for cross-process HWND presentation.
        if (LOBYTE(LOWORD(GetVersion())) < 6 ||
            (os.major == 6 && os.minor == 0))
        {
            return ProbeOpenGL(prefix) ? 21 : 0;
        }
        const std::wstring engine = FindJadeShell(ExecutableDirectory(NULL));
        const std::wstring local = engine.substr(0, engine.find_last_of(L"\\/") + 1);
        // Probe the same optional pair that the engine loader will see.
        const bool pair = !local.empty() &&
            GetFileAttributesW((local + L"d3d11.dll").c_str()) != INVALID_FILE_ATTRIBUTES &&
            GetFileAttributesW((local + L"dxgi.dll").c_str()) != INVALID_FILE_ATTRIBUTES;
        // On modern hosts probe the OS driver first. Only try the local
        // compatibility pair if the system probe did not yield usable hardware.
        const int probes = pair ? 2 : 1;
        HMODULE module = NULL;
        for (int attempt = 0; attempt < probes; ++attempt)
        {
            const bool usePair = attempt != 0;
            module = usePair ? LoadLibraryExW((local + L"d3d11.dll").c_str(), NULL,
                                              LOAD_WITH_ALTERED_SEARCH_PATH) :
                               LoadLibraryW((prefix + L"d3d11.dll").c_str());
            if (!module) continue;
            auto create = reinterpret_cast<decltype(&D3D11CreateDevice)>(
                GetProcAddress(module, "D3D11CreateDevice"));
            const D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_1,
                                                D3D_FEATURE_LEVEL_10_0};
            ID3D11Device* device = NULL;
            const bool usable = create && SUCCEEDED(create(NULL,D3D_DRIVER_TYPE_HARDWARE,NULL,0,
                levels,_countof(levels),D3D11_SDK_VERSION,&device,NULL,NULL)) && device;
            if (device) device->Release();
            FreeLibrary(module);
            if (usable) return 11;
        }
        return ProbeOpenGL(prefix) ? 21 : 0;
    }

    int WatchOwner(const wchar_t* parent, const wchar_t* name)
    {
        const DWORD pid = wcstoul(parent, NULL, 10);
        if (!pid || wcsncmp(name, L"Jade_", 5) != 0 || !IsTicketId(name + 5))
            return 2;
        const std::wstring jobName(name);
        Handle process(OpenProcess(SYNCHRONIZE, FALSE, pid));
        Handle job(OpenJobObjectW(JOB_OBJECT_TERMINATE, FALSE, name));
        Handle stop(OpenEventW(SYNCHRONIZE, FALSE, (jobName + L"_stop").c_str()));
        Handle ready(OpenEventW(EVENT_MODIFY_STATE, FALSE, (jobName + L"_ready").c_str()));
        if (!process.valid() || !job.valid() || !stop.valid() || !ready.valid())
            return 3;
        if (!SetEvent(ready.get())) return 4;
        HANDLE signals[] = {process.get(), stop.get()};
        if (WaitForMultipleObjects(2, signals, FALSE, INFINITE) == WAIT_OBJECT_0)
            TerminateJobObject(job.get(), 0);
        return 0;
    }

    int HoldTicket(const std::wstring& ticket)
    {
        if (!IsTicketId(ticket)) return 2;
        TicketStore store;
        Handle ready(OpenEventW(EVENT_MODIFY_STATE, FALSE, TicketReadyEvent(ticket).c_str()));
        if (!ready.valid() || !store.Contains(ticket) || !SetEvent(ready.get()))
            return 3;
        const DWORD start = GetTickCount();
        while (GetTickCount() - start < kTicketLifetime && store.Contains(ticket))
            Sleep(100);
        return 0;
    }
}

#include "DesktopBroker.inl"

int wmain(int argc, wchar_t** argv)
{
    if (argc == 2 && (!_wcsicmp(argv[1], L"-Embedding") || !_wcsicmp(argv[1], L"/Embedding"))) return DesktopServer();
    if (argc == 2 && wcscmp(argv[1], L"--probe-gpu") == 0) return ProbeGpu();
    if (argc == 2 && wcscmp(argv[1], L"--check-layout") == 0)
        return FindJadeShell(ExecutableDirectory(NULL)).empty() ? 2 : 0;
    if (argc == 4 && wcscmp(argv[1], L"--watch") == 0)
        return WatchOwner(argv[2], argv[3]);
    if (argc == 3 && wcscmp(argv[1], L"--hold-ticket") == 0)
        return HoldTicket(argv[2]);
    return 1;
}
