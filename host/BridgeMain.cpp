#include "TicketStore.h"
#include "JadeRuntime.inl"
#include "RuntimePaths.h"
#include <algorithm>
#include <cstdlib>
#include <gl/GL.h>
#include <cstdio>
#include <cctype>
#include <d3d11.h>
#include <d3d9.h>

std::wstring FindJadeShell(const std::wstring& directory);

namespace
{
    bool ProbeOpenGL(const std::wstring& system, DWORD& glVersion)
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
                    glVersion = MAKEWORD(minor, major);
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

    // ANGLE's Direct3D 9 renderer needs neither DXGI 1.2 nor OpenGL 3.2, which
    // Vista's drivers commonly lack. Shader model 3 excludes the GMA 900/950.
    bool ProbeD3D9(const std::wstring& system, DWORD& shaderModel)
    {
        HMODULE library = ::LoadLibraryW((system + L"d3d9.dll").c_str());
        if (!library) return false;
        const auto create = reinterpret_cast<decltype(&::Direct3DCreate9)>(
            ::GetProcAddress(library, "Direct3DCreate9"));
        bool usable = false;
        if (IDirect3D9* d3d = create ? create(D3D_SDK_VERSION) : NULL)
        {
            D3DCAPS9 caps = {};
            if (SUCCEEDED(d3d->GetDeviceCaps(D3DADAPTER_DEFAULT, D3DDEVTYPE_HAL, &caps)))
                shaderModel = (std::min)(D3DSHADER_VERSION_MAJOR(caps.PixelShaderVersion),
                    D3DSHADER_VERSION_MAJOR(caps.VertexShaderVersion));
            HWND window = shaderModel >= 3 ? ::CreateWindowExW(0, L"STATIC", NULL, WS_POPUP,
                0, 0, 32, 32, NULL, NULL, GetModuleHandleW(NULL), NULL) : NULL;
            if (window)
            {
                D3DPRESENT_PARAMETERS present = {};
                present.Windowed = TRUE;
                present.SwapEffect = D3DSWAPEFFECT_DISCARD;
                present.BackBufferFormat = D3DFMT_UNKNOWN;
                present.hDeviceWindow = window;
                IDirect3DDevice9* device = NULL;
                usable = SUCCEEDED(d3d->CreateDevice(D3DADAPTER_DEFAULT, D3DDEVTYPE_HAL, window,
                    D3DCREATE_FPU_PRESERVE | D3DCREATE_NOWINDOWCHANGES | D3DCREATE_HARDWARE_VERTEXPROCESSING,
                    &present, &device)) && device;
                if (device) device->Release();
                ::DestroyWindow(window);
            }
            d3d->Release();
        }
        ::FreeLibrary(library);
        return usable;
    }

    bool HasSwiftShaderAdapter(HMODULE driver)
    {
        // Vulkan 1.0 ABI subset. Query the bundled ICD directly, never a
        // physical device found by the system loader or a registry override.
        struct InstanceInfo
        {
            DWORD type;
            const void* next;
            DWORD flags;
            const void* application;
            DWORD layerCount;
            const char* const* layers;
            DWORD extensionCount;
            const char* const* extensions;
        };
        typedef int (WINAPI* CreateFn)(const InstanceInfo*, const void*, void**);
        typedef int (WINAPI* EnumerateFn)(void*, UINT*, void**);
        typedef void (WINAPI* DestroyFn)(void*, const void*);
        const auto create = reinterpret_cast<CreateFn>(GetProcAddress(driver, "vkCreateInstance"));
        const auto enumerate = reinterpret_cast<EnumerateFn>(GetProcAddress(driver, "vkEnumeratePhysicalDevices"));
        const auto destroy = reinterpret_cast<DestroyFn>(GetProcAddress(driver, "vkDestroyInstance"));
        if (!create || !enumerate || !destroy) return false;
        InstanceInfo info = {};
        info.type = 1; // VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO
        void* instance = NULL;
        if (create(&info, NULL, &instance) != 0 || !instance) return false;
        UINT count = 0;
        const bool available = enumerate(instance, &count, NULL) == 0 && count != 0;
        destroy(instance, NULL);
        return available;
    }

    int ProbeSwiftShader()
    {
        const std::wstring engine = FindJadeShell(ExecutableDirectory(NULL));
        if (engine.empty()) return ERROR_FILE_NOT_FOUND;
        const std::wstring local = engine.substr(0, engine.find_last_of(L"\\/") + 1);
        SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOOPENFILEERRORBOX);
        // Match a restricted DLL search. An older loader rejecting these
        // flags (ERROR_INVALID_PARAMETER) cannot be certified by retrying
        // with a broader search path. High word identifies the failed DLL.
        const wchar_t* const libraries[] = {L"vk_swiftshader.dll", L"vulkan-1.dll"};
        for (int i = 0; i < 2; ++i)
        {
            HMODULE module = LoadLibraryExW((local + libraries[i]).c_str(), NULL,
                0x00000100 /* LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR */ |
                0x00001000 /* LOAD_LIBRARY_SEARCH_DEFAULT_DIRS */);
            DWORD error = ERROR_SUCCESS;
            if (!module) error = GetLastError();
            else
            {
                if (!GetProcAddress(module, "vkGetInstanceProcAddr")) error = ERROR_PROC_NOT_FOUND;
                else if (i == 0 && !HasSwiftShaderAdapter(module)) error = ERROR_NOT_READY;
                FreeLibrary(module);
            }
            if (error) return static_cast<int>(MAKELONG(error, i + 1));
        }
        return 31; // Only an explicit success code authorizes SwANGLE.
    }

    // A driver that hangs must not leave this process behind.
    DWORD WINAPI EndSlowProbe(void*)
    {
        Sleep(20000);
        TerminateProcess(GetCurrentProcess(), 0);
        return 0;
    }

    // |skip| names the backends that failed in Vega: 1 is Direct3D 11, 2 is
    // OpenGL and 4 is Direct3D 9.
    int ProbeGpu(DWORD skip = 0)
    {
        wchar_t system[MAX_PATH] = {};
        const UINT n = GetSystemDirectoryW(system, MAX_PATH);
        if (!n || n >= MAX_PATH) return 0;
        const std::wstring prefix = std::wstring(system) + L"\\";
        const auto& os = JadeOS();
        // Without a hardware backend, report what the drivers offered as
        // 0x01SSMMmm: D3D9 shader model, then OpenGL major and minor version.
        DWORD glVersion = 0, shaderModel = 0;
        const auto unusable = [&] {
            return static_cast<int>(0x01000000 | (shaderModel & 0xff) << 16 | glVersion);
        };

        // Vista's native DXGI implementation lacks IDXGIDevice2,
        // required by ANGLE for cross-process HWND presentation. XP has none.
        // Most cards of that time have no OpenGL 3.2 driver, but Direct3D 9.
        if (LOBYTE(LOWORD(GetVersion())) < 6 ||
            (os.major == 6 && os.minor == 0))
        {
            if (!(skip & 2) && ProbeOpenGL(prefix, glVersion)) return 21;
            if (!(skip & 4) && ProbeD3D9(prefix, shaderModel)) return 9;
            return unusable();
        }
        const std::wstring engine = FindJadeShell(ExecutableDirectory(NULL));
        const std::wstring local = engine.substr(0, engine.find_last_of(L"\\/") + 1);
        // Probe the same optional pair that the engine loader will see.
        const bool pair = !local.empty() &&
            GetFileAttributesW((local + L"d3d11.dll").c_str()) != INVALID_FILE_ATTRIBUTES &&
            GetFileAttributesW((local + L"dxgi.dll").c_str()) != INVALID_FILE_ATTRIBUTES;
        // On modern hosts probe the OS driver first. Only try the local
        // compatibility pair if the system probe did not yield usable hardware.
        const int probes = skip & 1 ? 0 : pair ? 2 : 1;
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
        return !(skip & 2) && ProbeOpenGL(prefix, glVersion) ? 21 : unusable();
    }

    // Stores the result for the next start of Vega, see host\GpuChoice.inl. The
    // host may have stopped waiting by then.
    int ProbeAndStore(DWORD skip)
    {
        CloseHandle(CreateThread(NULL, 0, EndSlowProbe, NULL, 0, NULL));
        const DWORD start = GetTickCount();
        const DWORD result = static_cast<DWORD>(ProbeGpu(skip));
        const DWORD elapsed = GetTickCount() - start;
        HKEY key = NULL;
        if (RegOpenKeyExW(HKEY_CURRENT_USER, L"Software\\AppDataLow\\Software\\Jade\\Gpu", 0, KEY_SET_VALUE, &key) == ERROR_SUCCESS)
        {
            FILETIME now;
            GetSystemTimeAsFileTime(&now);
            const DWORD day = static_cast<DWORD>(((static_cast<ULONGLONG>(now.dwHighDateTime) << 32) | now.dwLowDateTime) / 864000000000ULL);
            RegSetValueExW(key, L"Time", 0, REG_DWORD, reinterpret_cast<const BYTE*>(&elapsed), sizeof(elapsed));
            RegSetValueExW(key, L"Day", 0, REG_DWORD, reinterpret_cast<const BYTE*>(&day), sizeof(day));
            RegSetValueExW(key, L"Backend", 0, REG_DWORD, reinterpret_cast<const BYTE*>(&result), sizeof(result));
            RegCloseKey(key);
        }
        return static_cast<int>(result);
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
    if (argc == 3 && wcscmp(argv[1], L"--probe-gpu") == 0) return ProbeAndStore(wcstoul(argv[2], NULL, 10));
    if (argc == 2 && wcscmp(argv[1], L"--probe-swiftshader") == 0) return ProbeSwiftShader();
    if (argc == 2 && wcscmp(argv[1], L"--check-layout") == 0)
        return FindJadeShell(ExecutableDirectory(NULL)).empty() ? 2 : 0;
    if (argc == 4 && wcscmp(argv[1], L"--watch") == 0)
        return WatchOwner(argv[2], argv[3]);
    if (argc == 3 && wcscmp(argv[1], L"--hold-ticket") == 0)
        return HoldTicket(argv[2]);
    return 1;
}
