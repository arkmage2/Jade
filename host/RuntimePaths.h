#pragma once
#include "Platform.h"

inline std::wstring ExecutableDirectory(HMODULE module)
{
    wchar_t path[MAX_PATH];
    const DWORD length = GetModuleFileNameW(module, path, MAX_PATH);
    if (!length || length >= MAX_PATH) return std::wstring();
    const std::wstring file(path, length);
    const size_t slash = file.find_last_of(L'\\');
    return slash == std::wstring::npos ? std::wstring() : file.substr(0, slash);
}

inline std::wstring PackageRoot(const std::wstring& directory)
{
    const size_t slash = directory.find_last_of(L'\\');
    if (slash != std::wstring::npos)
    {
        const wchar_t* leaf = directory.c_str() + slash + 1;
        if (!_wcsicmp(leaf, L"x64") || !_wcsicmp(leaf, L"legacy-x64"))
            return directory.substr(0, slash);
    }
    return directory;
}

inline bool PackagedFileExists(const std::wstring& path)
{
    const DWORD attrs = GetFileAttributesW(path.c_str());
    return attrs != INVALID_FILE_ATTRIBUTES && !(attrs & FILE_ATTRIBUTE_DIRECTORY);
}

inline std::wstring FindPackagedShell(const std::wstring& directory)
{
    if (directory.empty()) return std::wstring();
    const std::wstring suffix = L"\\chromium\\content_shell.exe";
    const std::wstring local = directory + suffix;
    if (PackagedFileExists(local)) return local;
    const std::wstring root = PackageRoot(directory);
    if (root != directory && PackagedFileExists(root + suffix)) return root + suffix;
    return std::wstring();
}
