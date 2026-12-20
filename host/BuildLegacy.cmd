@echo off
setlocal
rem Run from a Visual Studio 2008 SP1 x86 command prompt with ATL installed.
if not defined VCINSTALLDIR (
    echo Use the Visual Studio 2008 SP1 x86 command prompt.
    exit /b 1
)
if not exist "%VCINSTALLDIR%atlmfc\include\atlbase.h" (
    echo ATL headers were not found in the selected toolset.
    exit /b 1
)
pushd "%~dp0" || exit /b 1
set "MIEF_ROOT=%CD%"
set "MIEF_OUT=%CD%\out\Win2000-Win32"
if not exist "%MIEF_OUT%\obj" mkdir "%MIEF_OUT%\obj"
cd /d "%MIEF_OUT%\obj" || goto :failed

midl /nologo /env win32 /h ModernIEFrame_h.h /iid ModernIEFrame_i.c /tlb ModernIEFrame.tlb "%MIEF_ROOT%\ModernIEFrame.idl" || goto :failed
rc /nologo /d BUILD_LEGACY_IE6 /i . /i "%MIEF_ROOT%" /fo ModernIEFrame.res "%MIEF_ROOT%\ModernIEFrame.rc" || goto :failed
cl /nologo /c /MT /O2 /EHsc /arch:SSE2 /DUNICODE /D_UNICODE /DBUILD_LEGACY_IE6 /D_ATL_STATIC_REGISTRY /D_CRT_SECURE_NO_WARNINGS /I. "%MIEF_ROOT%\Module.cpp" "%MIEF_ROOT%\Bho.cpp" "%MIEF_ROOT%\Control.cpp" "%MIEF_ROOT%\BrowserFeatures.cpp" "%MIEF_ROOT%\Support.cpp" "%MIEF_ROOT%\TicketStore.cpp" ModernIEFrame_i.c || goto :failed
link /nologo /DLL /MACHINE:X86 /SUBSYSTEM:WINDOWS,5.00 /VERSION:1.0 /DEF:"%MIEF_ROOT%\ModernIEFrame.def" /OUT:"%MIEF_OUT%\ModernIEFrame.dll" Module.obj Bho.obj Control.obj BrowserFeatures.obj Support.obj TicketStore.obj ModernIEFrame_i.obj ModernIEFrame.res atls.lib kernel32.lib ole32.lib oleaut32.lib uuid.lib version.lib shlwapi.lib shell32.lib advapi32.lib user32.lib gdi32.lib || goto :failed
cl /nologo /MT /O2 /EHsc /arch:SSE2 /DUNICODE /D_UNICODE /DBUILD_LEGACY_IE6 "%MIEF_ROOT%\BridgeMain.cpp" TicketStore.obj /link /MACHINE:X86 /SUBSYSTEM:CONSOLE,5.00 /OUT:"%MIEF_OUT%\ModernIEFrameBridge.exe" advapi32.lib ole32.lib || goto :failed
echo Output is in "%MIEF_OUT%".
popd
exit /b 0
:failed
popd
exit /b 1
