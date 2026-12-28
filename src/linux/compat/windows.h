// The few Win32 names the shared sources use (ring.cpp, mux.cpp, clip_file.cpp), over POSIX, so those files
// build on Linux unchanged. Only on the Linux build's include path. Not a general Win32 layer: add a
// call here only when a shared file needs it.
#pragma once

#include <cstdint>
#include <cstring>
#include <ctime>
#include <strings.h>
#include <wchar.h>

using BOOL      = int;
using BYTE      = uint8_t;
using WORD      = uint16_t;
using DWORD     = uint32_t;
using UINT      = unsigned int;
using LONG      = int32_t;
using ULONG     = uint32_t;
using LONGLONG  = long long;
using ULONGLONG = unsigned long long;
using HRESULT   = int32_t;
using HANDLE    = void*;

#ifndef TRUE  // GLib has its own
#define TRUE 1
#endif
#ifndef FALSE
#define FALSE 0
#endif
#define WINAPI
#define FAILED(hr) ((hr) < 0)
#define SUCCEEDED(hr) ((hr) >= 0)
#define INVALID_HANDLE_VALUE (reinterpret_cast<HANDLE>(static_cast<intptr_t>(-1)))
#define INVALID_FILE_ATTRIBUTES (static_cast<DWORD>(-1))

union LARGE_INTEGER {
    struct { DWORD LowPart; LONG HighPart; };
    LONGLONG QuadPart;
};
union ULARGE_INTEGER {
    struct { DWORD LowPart; DWORD HighPart; };
    ULONGLONG QuadPart;
};
struct OVERLAPPED { DWORD Offset, OffsetHigh; HANDLE hEvent; };
struct SYSTEMTIME { WORD wYear, wMonth, wDayOfWeek, wDay, wHour, wMinute, wSecond, wMilliseconds; };

enum GET_FILEEX_INFO_LEVELS { GetFileExInfoStandard };

constexpr DWORD GENERIC_READ = 0x80000000u, GENERIC_WRITE = 0x40000000u;
constexpr DWORD FILE_SHARE_READ = 1, FILE_SHARE_WRITE = 2, FILE_SHARE_DELETE = 4;
constexpr DWORD CREATE_NEW = 1, CREATE_ALWAYS = 2, OPEN_EXISTING = 3;
constexpr DWORD FILE_ATTRIBUTE_DIRECTORY = 0x10, FILE_ATTRIBUTE_NORMAL = 0x80, FILE_ATTRIBUTE_TEMPORARY = 0x100;
constexpr DWORD FILE_FLAG_SEQUENTIAL_SCAN = 0x08000000, FILE_FLAG_DELETE_ON_CLOSE = 0x04000000;
constexpr DWORD FILE_BEGIN = 0;
constexpr DWORD MOVEFILE_REPLACE_EXISTING = 1, MOVEFILE_WRITE_THROUGH = 8;
constexpr DWORD MEM_COMMIT = 0x1000, MEM_RESERVE = 0x2000, MEM_DECOMMIT = 0x4000, MEM_RELEASE = 0x8000;
constexpr DWORD PAGE_NOACCESS = 1, PAGE_READWRITE = 4;
constexpr DWORD FILE_MAP_WRITE = 2;
constexpr DWORD ERROR_SUCCESS = 0, ERROR_FILE_NOT_FOUND = 2, ERROR_PATH_NOT_FOUND = 3, ERROR_ACCESS_DENIED = 5,
                ERROR_WRITE_PROTECT = 19, ERROR_SHARING_VIOLATION = 32, ERROR_LOCK_VIOLATION = 33, ERROR_FILE_EXISTS = 80,
                ERROR_DISK_FULL = 112, ERROR_GEN_FAILURE = 31;

DWORD GetLastError();

HANDLE CreateFileW(const wchar_t* path, DWORD access, DWORD share, void* security, DWORD disposition,
                   DWORD flags, HANDLE template_file);
BOOL CloseHandle(HANDLE h);
BOOL ReadFile(HANDLE h, void* out, DWORD size, DWORD* got, OVERLAPPED* at);
BOOL WriteFile(HANDLE h, const void* data, DWORD size, DWORD* wrote, OVERLAPPED* at);
BOOL SetFilePointerEx(HANDLE h, LARGE_INTEGER to, LARGE_INTEGER* now, DWORD method);
BOOL SetEndOfFile(HANDLE h);
BOOL FlushFileBuffers(HANDLE h);
BOOL GetFileSizeEx(HANDLE h, LARGE_INTEGER* size);
BOOL DeleteFileW(const wchar_t* path);
BOOL MoveFileExW(const wchar_t* from, const wchar_t* to, DWORD flags);
DWORD GetFileAttributesW(const wchar_t* path);
BOOL GetFileAttributesExW(const wchar_t* path, GET_FILEEX_INFO_LEVELS level, void* out);
BOOL GetDiskFreeSpaceExW(const wchar_t* folder, ULARGE_INTEGER* available, ULARGE_INTEGER* total, ULARGE_INTEGER* free);

void* VirtualAlloc(void* at, size_t size, DWORD type, DWORD protect);
BOOL  VirtualFree(void* at, size_t size, DWORD type);
HANDLE CreateFileMappingW(HANDLE file, void* security, DWORD protect, DWORD size_high, DWORD size_low, const wchar_t* name);
void* MapViewOfFile(HANDLE mapping, DWORD access, DWORD offset_high, DWORD offset_low, size_t size);
BOOL  UnmapViewOfFile(const void* view);

inline int _wcsicmp(const wchar_t* a, const wchar_t* b) { return ::wcscasecmp(a, b); }

#include "winuser.h"
struct WIN32_FILE_ATTRIBUTE_DATA { DWORD dwFileAttributes; FILETIME ftCreationTime, ftLastAccessTime, ftLastWriteTime; DWORD nFileSizeHigh, nFileSizeLow; };

// Structured exceptions: libstdc++ already defines __try as try. A page of the file-backed buffer
// whose disk went away raises SIGBUS here, which nothing catches.
#define __except(filter) catch (...)
