// Linux's stand-in for src/ombra-ui/pipe_io.h: the engine's pipe is its Unix socket (CreateFileW connects
// to one, compat/win32.cpp).
#pragma once
#include <windows.h>
namespace ombra_ui {
inline constexpr DWORD kPipeClientFlags = 0;
// False on a failure, a closed socket, the timeout or `stop` (may be null).
bool PipeTransfer(HANDLE pipe, HANDLE io, HANDLE stop, bool write, char* data, DWORD size, DWORD* done, DWORD timeout_ms);
}  // namespace ombra_ui
