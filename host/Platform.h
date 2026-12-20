#pragma once
#if defined(BUILD_LEGACY_IE6) && defined(_WIN64)
#error The IE6 variant is Win32 only.
#endif
#if defined(BUILD_LEGACY_X64) && !defined(_WIN64)
#error The Legacy-x64 configuration requires an x64 build.
#endif
#ifdef BUILD_LEGACY_IE6
#define _WIN32_WINNT 0x0500
#define WINVER 0x0500
#elif defined(BUILD_LEGACY_X64)
#define _WIN32_WINNT 0x0502
#define WINVER 0x0502
#define _WIN32_IE 0x0700
#else
#define _WIN32_WINNT 0x0501
#define WINVER 0x0501
#define _WIN32_IE 0x0700
#endif

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <string>
#include <vector>

const DWORD kBridgeLimit = 16384;
const wchar_t kPipePrefix[] = L"\\\\.\\pipe\\ModernIEFrame_";

class Handle
{
public:
    explicit Handle(HANDLE value = NULL) : value_(value) {}
    ~Handle() { reset(); }
    HANDLE get() const { return value_; }
    bool valid() const { return value_ && value_ != INVALID_HANDLE_VALUE; }
    void reset(HANDLE value = NULL)
    {
        if (valid())
            CloseHandle(value_);
        value_ = value;
    }
private:
    Handle(const Handle&);
    Handle& operator=(const Handle&);
    HANDLE value_;
};
