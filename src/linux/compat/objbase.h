// COM, for util.h's ComInit: nothing to do on Linux.
#pragma once
#include <windows.h>
constexpr DWORD COINIT_MULTITHREADED = 0, COINIT_APARTMENTTHREADED = 2, COINIT_DISABLE_OLE1DDE = 4;
inline HRESULT CoInitializeEx(void*, DWORD) { return 0; }
inline void CoUninitialize() {}
