// COM, for util.h's ComInit: nothing to do on Linux.
#pragma once
#include <windows.h>
constexpr DWORD COINIT_MULTITHREADED = 0;
inline HRESULT CoInitializeEx(void*, DWORD) { return 0; }
inline void CoUninitialize() {}
