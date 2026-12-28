// What src/ombra-ui needs of user32, kernel32, DXGI, D3D11, DirectComposition and WIC beyond windows.h's
// files, on Linux. A window is a full-screen surface of the compositor (winhost.cpp), or nothing at all for
// a message-only one; messages, timers and the clipboard are GLib's underneath. Included by windows.h.
#pragma once

#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <type_traits>
#include <filesystem>
#include <new>
#include <vector>
#include <wctype.h>

using CHAR = char; using WCHAR = wchar_t; using FLOAT = float; using INT = int; using SHORT = short; using USHORT = uint16_t;
using UINT8 = uint8_t; using UINT32 = uint32_t; using INT32 = int32_t; using UINT64 = uint64_t; using INT64 = int64_t; using DWORD64 = uint64_t;
using LONG_PTR = intptr_t; using UINT_PTR = uintptr_t; using INT_PTR = intptr_t; using ULONG_PTR = uintptr_t; using DWORD_PTR = uintptr_t; using SIZE_T = size_t;
using WPARAM = uintptr_t; using LPARAM = intptr_t; using LRESULT = intptr_t; using ATOM = uint16_t;
using LPWSTR = wchar_t*; using PWSTR = wchar_t*; using LPCWSTR = const wchar_t*; using PCWSTR = const wchar_t*; using LPVOID = void*; using LPCSTR = const char*;
using HMODULE = void*; using HINSTANCE = void*; using HGLOBAL = void*; using HRSRC = void*; using HICON = void*; using HCURSOR = const wchar_t*;
using HBRUSH = void*; using HMENU = void*; using HDC = void*; using HWINEVENTHOOK = void*; using HKEY = void*; using HLOCAL = void*;
struct HWND__; using HWND = HWND__*;
struct HMONITOR__; using HMONITOR = HMONITOR__*;
#define CALLBACK
#define APIENTRY

struct POINT { LONG x, y; };
struct SIZE { LONG cx, cy; };
struct RECT { LONG left, top, right, bottom; };
using LPRECT = RECT*;
struct FILETIME { DWORD dwLowDateTime, dwHighDateTime; };
struct MSG { HWND hwnd; UINT message; WPARAM wParam; LPARAM lParam; DWORD time; POINT pt; };
struct PAINTSTRUCT { HDC hdc; };
using WNDPROC = LRESULT (*)(HWND, UINT, WPARAM, LPARAM);
struct WNDCLASSEXW { UINT cbSize, style; WNDPROC lpfnWndProc; int cbClsExtra, cbWndExtra; HINSTANCE hInstance; HICON hIcon; HCURSOR hCursor;
                     HBRUSH hbrBackground; const wchar_t *lpszMenuName, *lpszClassName; HICON hIconSm; };
struct CREATESTRUCTW { void* lpCreateParams; };
struct MONITORINFO { DWORD cbSize; RECT rcMonitor, rcWork; DWORD dwFlags; };
struct MONITORINFOEXW : MONITORINFO { wchar_t szDevice[32]; };
struct DEVMODEW { WORD dmSize; DWORD dmPelsWidth, dmPelsHeight, dmDisplayFrequency; };
struct MEMORYSTATUSEX { DWORD dwLength, dwMemoryLoad; ULONGLONG ullTotalPhys, ullAvailPhys; };
struct LASTINPUTINFO { UINT cbSize; DWORD dwTime; };
struct STARTUPINFOW { DWORD cb, dwFlags; HANDLE hStdInput, hStdOutput, hStdError; };
struct PROCESS_INFORMATION { HANDLE hProcess, hThread; DWORD dwProcessId, dwThreadId; };

constexpr HRESULT S_OK = 0, S_FALSE = 1, E_FAIL = static_cast<HRESULT>(0x80004005u), E_NOTIMPL = static_cast<HRESULT>(0x80004001u),
                  E_NOINTERFACE = static_cast<HRESULT>(0x80004002u), E_POINTER = static_cast<HRESULT>(0x80004003u), E_INVALIDARG = static_cast<HRESULT>(0x80070057u),
                  E_OUTOFMEMORY = static_cast<HRESULT>(0x8007000Eu), DXGI_ERROR_DEVICE_REMOVED = static_cast<HRESULT>(0x887A0005u),
                  DXGI_ERROR_DEVICE_HUNG = static_cast<HRESULT>(0x887A0006u), DXGI_ERROR_DEVICE_RESET = static_cast<HRESULT>(0x887A0007u),
                  D2DERR_RECREATE_TARGET = static_cast<HRESULT>(0x8899000Cu), WINCODEC_ERR_COMPONENTNOTFOUND = static_cast<HRESULT>(0x88982F50u);
constexpr DWORD ERROR_INSUFFICIENT_BUFFER = 122, ERROR_ALREADY_EXISTS = 183, ERROR_PIPE_BUSY = 231, ERROR_IO_PENDING = 997, ERROR_CANCELLED = 1223;
constexpr HRESULT HRESULT_FROM_WIN32(DWORD e) { return e ? static_cast<HRESULT>((e & 0xFFFF) | 0x80070000u) : S_OK; }
constexpr int MAX_PATH = 260;
template <class T, size_t N> constexpr size_t ArraySize(const T (&)[N]) { return N; }
#define ARRAYSIZE(a) ArraySize(a)

constexpr WORD  LOWORD(uint64_t v) { return static_cast<WORD>(v & 0xFFFF); }
constexpr WORD  HIWORD(uint64_t v) { return static_cast<WORD>(v >> 16 & 0xFFFF); }
constexpr DWORD MAKELONG(int a, int b) { return static_cast<WORD>(a) | static_cast<DWORD>(static_cast<WORD>(b)) << 16; }
constexpr LPARAM MAKELPARAM(int a, int b) { return static_cast<LPARAM>(MAKELONG(a, b)); }
constexpr WPARAM MAKEWPARAM(int a, int b) { return MAKELONG(a, b); }
constexpr short GET_WHEEL_DELTA_WPARAM(WPARAM w) { return static_cast<short>(HIWORD(w)); }
constexpr int   GET_X_LPARAM(LPARAM l) { return static_cast<short>(LOWORD(static_cast<uint64_t>(l))); }
constexpr int   GET_Y_LPARAM(LPARAM l) { return static_cast<short>(HIWORD(static_cast<uint64_t>(l))); }
constexpr int   WHEEL_DELTA = 120;

enum : UINT {
    WM_NULL = 0, WM_CREATE = 1, WM_DESTROY = 2, WM_ACTIVATE = 6, WM_SETFOCUS = 7, WM_KILLFOCUS = 8, WM_PAINT = 0xF, WM_CLOSE = 0x10, WM_QUIT = 0x12,
    WM_ERASEBKGND = 0x14, WM_SETTINGCHANGE = 0x1A, WM_SETCURSOR = 0x20, WM_MOUSEACTIVATE = 0x21, WM_CONTEXTMENU = 0x7B, WM_NCCREATE = 0x81, WM_NCDESTROY = 0x82,
    WM_NCHITTEST = 0x84, WM_KEYFIRST = 0x100, WM_KEYLAST = 0x109, WM_MOUSEFIRST = 0x200, WM_MOUSELAST = 0x20E, WM_KEYDOWN = 0x100, WM_KEYUP = 0x101, WM_CHAR = 0x102, WM_DEADCHAR = 0x103, WM_SYSKEYDOWN = 0x104, WM_SYSKEYUP = 0x105,
    WM_SYSCHAR = 0x106, WM_SYSDEADCHAR = 0x107, WM_SYSCOMMAND = 0x112, WM_TIMER = 0x113, WM_MOUSEMOVE = 0x200, WM_LBUTTONDOWN = 0x201, WM_LBUTTONUP = 0x202,
    WM_LBUTTONDBLCLK = 0x203, WM_RBUTTONDOWN = 0x204, WM_RBUTTONUP = 0x205, WM_MBUTTONDOWN = 0x207, WM_MOUSEWHEEL = 0x20A, WM_CAPTURECHANGED = 0x215,
    WM_MOUSELEAVE = 0x2A3, WM_APP = 0x8000,
};
enum : int { VK_LBUTTON = 1, VK_BACK = 8, VK_TAB = 9, VK_RETURN = 13, VK_SHIFT = 16, VK_CONTROL = 17, VK_MENU = 18, VK_PAUSE = 19, VK_CAPITAL = 20, VK_ESCAPE = 27,
             VK_SPACE = 32, VK_PRIOR = 33, VK_NEXT = 34, VK_END = 35, VK_HOME = 36, VK_LEFT = 37, VK_UP = 38, VK_RIGHT = 39, VK_DOWN = 40, VK_SNAPSHOT = 44, VK_INSERT = 45,
             VK_DELETE = 46, VK_LWIN = 0x5B, VK_RWIN = 0x5C, VK_APPS = 0x5D, VK_NUMPAD0 = 0x60, VK_NUMPAD9 = 0x69, VK_MULTIPLY = 0x6A, VK_ADD = 0x6B, VK_SUBTRACT = 0x6D,
             VK_DECIMAL = 0x6E, VK_DIVIDE = 0x6F, VK_F1 = 0x70, VK_F4 = 0x73, VK_F10 = 0x79, VK_F12 = 0x7B, VK_F13 = 0x7C, VK_F24 = 0x87, VK_NUMLOCK = 0x90, VK_SCROLL = 0x91,
             VK_LSHIFT = 0xA0, VK_RSHIFT, VK_LCONTROL, VK_RCONTROL, VK_LMENU, VK_RMENU, VK_OEM_1 = 0xBA, VK_OEM_PLUS = 0xBB, VK_OEM_COMMA, VK_OEM_MINUS, VK_OEM_PERIOD,
             VK_OEM_2, VK_OEM_3 = 0xC0, VK_OEM_4 = 0xDB, VK_OEM_5, VK_OEM_6, VK_OEM_7, VK_OEM_102 = 0xE2 };
enum : UINT { MOD_ALT = 1, MOD_CONTROL = 2, MOD_SHIFT = 4, MOD_WIN = 8, MOD_NOREPEAT = 0x4000 };
enum : DWORD { WS_POPUP = 0x80000000u, WS_CAPTION = 0xC00000, WS_EX_TOPMOST = 8, WS_EX_TRANSPARENT = 0x20, WS_EX_TOOLWINDOW = 0x80, WS_EX_LAYERED = 0x80000,
               WS_EX_NOREDIRECTIONBITMAP = 0x200000, WS_EX_NOACTIVATE = 0x8000000 };
enum : UINT { CS_VREDRAW = 1, CS_HREDRAW = 2, SWP_NOSIZE = 1, SWP_NOMOVE = 2, SWP_NOZORDER = 4, SWP_NOACTIVATE = 0x10, SWP_SHOWWINDOW = 0x40, SWP_HIDEWINDOW = 0x80,
              SWP_NOOWNERZORDER = 0x200, SWP_ASYNCWINDOWPOS = 0x4000 };
enum : int { SW_HIDE = 0, SW_SHOWNORMAL = 1, SW_SHOWNOACTIVATE = 4, SW_SHOW = 5, SW_RESTORE = 9, WA_INACTIVE = 0, WA_ACTIVE = 1, HTCLIENT = 1, HTTRANSPARENT = -1,
             MA_NOACTIVATE = 3, GWLP_USERDATA = -21, GWL_STYLE = -16, GWL_EXSTYLE = -20, SM_CXSCREEN = 0, SM_CYSCREEN = 1, SM_SWAPBUTTON = 23, SPI_GETMENUSHOWDELAY = 0x6A,
             SPI_GETCLIENTAREAANIMATION = 0x1042, ENUM_CURRENT_SETTINGS = -1, SC_KEYMENU = 0xF100, SC_CLOSE = 0xF060 };
enum : UINT { MONITOR_DEFAULTTONULL, MONITOR_DEFAULTTOPRIMARY, MONITOR_DEFAULTTONEAREST, MONITORINFOF_PRIMARY = 1, PM_REMOVE = 1, PM_NOREMOVE = 0, GW_HWNDNEXT = 2,
              GW_HWNDPREV = 3, GW_OWNER = 4, GA_ROOT = 2, QS_ALLINPUT = 0x4FF, CF_UNICODETEXT = 13, GMEM_MOVEABLE = 2, TME_LEAVE = 2, EVENT_SYSTEM_FOREGROUND = 3,
              WINEVENT_OUTOFCONTEXT = 0, WINEVENT_SKIPOWNPROCESS = 2, LWA_ALPHA = 2, CP_UTF8 = 65001, CP_ACP = 0, MB_ERR_INVALID_CHARS = 8, WC_ERR_INVALID_CHARS = 0x80 };
struct TRACKMOUSEEVENT { DWORD cbSize, dwFlags; HWND hwndTrack; DWORD dwHoverTime; };
enum MONITOR_DPI_TYPE { MDT_EFFECTIVE_DPI };
constexpr DWORD INFINITE = 0xFFFFFFFFu, WAIT_OBJECT_0 = 0, WAIT_ABANDONED = 0x80, WAIT_TIMEOUT = 258, WAIT_FAILED = 0xFFFFFFFFu, STILL_ACTIVE = 259, SYNCHRONIZE = 0x100000,
                PROCESS_QUERY_LIMITED_INFORMATION = 0x1000, CREATE_NO_WINDOW = 0x8000000, DETACHED_PROCESS = 8, FILE_MAP_READ = 4,
                FILE_FLAG_OVERLAPPED = 0x40000000, SECURITY_SQOS_PRESENT = 0x100000, SECURITY_IDENTIFICATION = 0x10000, FILE_FLAG_BACKUP_SEMANTICS = 0x2000000;
#define MAKEINTRESOURCEW(i) (reinterpret_cast<const wchar_t*>(static_cast<uintptr_t>(static_cast<uint16_t>(i))))
inline const wchar_t* const IDC_ARROW = L"default", * const IDC_HAND = L"pointer", * const IDC_SIZEALL = L"move", * const IDC_IBEAM = L"text",
                    * const RT_RCDATA = L"rcdata";
inline const HWND HWND_TOPMOST = reinterpret_cast<HWND>(static_cast<intptr_t>(-1)), HWND_NOTOPMOST = reinterpret_cast<HWND>(static_cast<intptr_t>(-2)),
                  HWND_MESSAGE = reinterpret_cast<HWND>(static_cast<intptr_t>(-3)), HWND_TOP = nullptr;

// ---- windows and messages (winhost.cpp) ------------------------------------------------------------
ATOM RegisterClassExW(const WNDCLASSEXW* c);
HWND CreateWindowExW(DWORD ex, const wchar_t* cls, const wchar_t* title, DWORD style, int x, int y, int w, int h, HWND parent, HMENU, HINSTANCE, void* param);
BOOL DestroyWindow(HWND h);
BOOL ShowWindow(HWND h, int how);
inline BOOL ShowWindowAsync(HWND h, int how) { return ShowWindow(h, how); }
BOOL IsWindow(HWND h);
BOOL IsWindowVisible(HWND h);
BOOL PostMessageW(HWND h, UINT m, WPARAM w, LPARAM l);  // from any thread
LRESULT SendMessageW(HWND h, UINT m, WPARAM w, LPARAM l);
BOOL GetMessageW(MSG* m, HWND, UINT, UINT);
BOOL PeekMessageW(MSG* m, HWND, UINT, UINT, UINT remove);
inline BOOL TranslateMessage(const MSG*) { return FALSE; }  // the host sends WM_CHAR itself
LRESULT DispatchMessageW(const MSG* m);
inline LRESULT DefWindowProcW(HWND, UINT, WPARAM, LPARAM) { return 0; }
void PostQuitMessage(int code);
UINT_PTR SetTimer(HWND h, UINT_PTR id, UINT ms, void*);
BOOL KillTimer(HWND h, UINT_PTR id);
LONG_PTR SetWindowLongPtrW(HWND h, int what, LONG_PTR v);
LONG_PTR GetWindowLongPtrW(HWND h, int what);
UINT RegisterWindowMessageW(const wchar_t* name);
short GetKeyState(int vk);
inline short GetAsyncKeyState(int vk) { return GetKeyState(vk); }
HWND SetCapture(HWND h);
BOOL ReleaseCapture();
HWND GetCapture();
BOOL GetCursorPos(POINT* p);
BOOL ScreenToClient(HWND h, POINT* p);
BOOL ClientToScreen(HWND h, POINT* p);
inline HCURSOR LoadCursorW(HINSTANCE, const wchar_t* name) { return name; }
HCURSOR SetCursor(HCURSOR c);
inline HICON LoadIconW(HINSTANCE, const wchar_t*) { return nullptr; }
BOOL GetWindowRect(HWND h, RECT* r);
BOOL GetClientRect(HWND h, RECT* r);
BOOL SetWindowPos(HWND h, HWND after, int x, int y, int w, int ht, UINT flags);
inline BOOL TrackMouseEvent(TRACKMOUSEEVENT*) { return TRUE; }
inline HDC  BeginPaint(HWND, PAINTSTRUCT*) { return nullptr; }
inline BOOL EndPaint(HWND, const PAINTSTRUCT*) { return TRUE; }
inline BOOL ValidateRect(HWND, const RECT*) { return TRUE; }
inline BOOL InvalidateRect(HWND h, const RECT*, BOOL) { return PostMessageW(h, WM_PAINT, 0, 0); }
DWORD GetTickCount();
ULONGLONG GetTickCount64();
inline DWORD GetMessageTime() { return GetTickCount(); }
UINT GetDpiForWindow(HWND h);
// The compositor decides who has the keyboard; the overlay's surface takes it while it shows.
#ifdef OMBRA_NO_WINDOW
inline HWND GetForegroundWindow() { return nullptr; }
#else
HWND GetForegroundWindow();  // none, unless winhost.cpp's FrontFromDesktop found one
#endif
inline HWND GetDesktopWindow() { return nullptr; }
inline HWND GetShellWindow() { return nullptr; }
inline BOOL SetForegroundWindow(HWND) { return TRUE; }
inline BOOL BringWindowToTop(HWND) { return TRUE; }
inline HWND SetFocus(HWND) { return nullptr; }
inline HWND SetActiveWindow(HWND) { return nullptr; }
inline BOOL IsIconic(HWND) { return FALSE; }
inline BOOL AttachThreadInput(DWORD, DWORD, BOOL) { return FALSE; }
inline DWORD GetWindowThreadProcessId(HWND, DWORD* pid) { if (pid) *pid = 0; return 0; }
inline HWINEVENTHOOK SetWinEventHook(DWORD, DWORD, HMODULE, void (*)(HWINEVENTHOOK, DWORD, HWND, LONG, LONG, DWORD, DWORD), DWORD, DWORD, DWORD) { return reinterpret_cast<HWINEVENTHOOK>(1); }
inline BOOL UnhookWinEvent(HWINEVENTHOOK) { return TRUE; }
inline int  GetClassNameW(HWND, wchar_t* out, int n) { if (n) out[0] = 0; return 0; }
inline int  GetWindowTextW(HWND, wchar_t* out, int n) { if (n) out[0] = 0; return 0; }
inline BOOL SetWindowTextW(HWND, const wchar_t*) { return TRUE; }
inline HWND FindWindowW(const wchar_t*, const wchar_t*) { return nullptr; }
inline HWND FindWindowExW(HWND, HWND, const wchar_t*, const wchar_t*) { return nullptr; }
inline HWND GetWindow(HWND, UINT) { return nullptr; }
inline BOOL EnumWindows(BOOL (*)(HWND, LPARAM), LPARAM) { return TRUE; }  // no Wayland program sees the others' windows
inline LONG GetWindowLongW(HWND, int) { return 0; }
inline BOOL IsZoomed(HWND) { return FALSE; }
inline BOOL SetWindowDisplayAffinity(HWND, DWORD) { return TRUE; }
constexpr DWORD WDA_NONE = 0, WDA_EXCLUDEFROMCAPTURE = 0x11;
enum DWMWINDOWATTRIBUTE { DWMWA_CLOAKED = 14, DWMWA_EXTENDED_FRAME_BOUNDS = 9 };
inline HRESULT DwmGetWindowAttribute(HWND, DWORD, void*, DWORD) { return E_FAIL; }
inline BOOL SetLayeredWindowAttributes(HWND, DWORD, BYTE, DWORD) { return TRUE; }
inline BOOL SetPropW(HWND, const wchar_t*, HANDLE) { return TRUE; }
inline HANDLE GetPropW(HWND, const wchar_t*) { return nullptr; }
inline HANDLE RemovePropW(HWND, const wchar_t*) { return nullptr; }
inline BOOL SwitchToThread() { return TRUE; }
BOOL GetLastInputInfo(LASTINPUTINFO* i);
int  GetSystemMetrics(int what);
BOOL SystemParametersInfoW(UINT what, UINT, void* out, UINT);

// ---- monitors --------------------------------------------------------------------------------------
HMONITOR MonitorFromPoint(POINT p, DWORD flags);
HMONITOR MonitorFromWindow(HWND h, DWORD flags);
HMONITOR MonitorFromRect(const RECT* r, DWORD flags);
BOOL GetMonitorInfoW(HMONITOR m, MONITORINFO* i);  // or a MONITORINFOEXW, by cbSize
BOOL EnumDisplayMonitors(HDC, const RECT*, BOOL (*each)(HMONITOR, HDC, RECT*, LPARAM), LPARAM param);
BOOL EnumDisplaySettingsW(const wchar_t* device, DWORD, DEVMODEW* m);
HRESULT GetDpiForMonitor(HMONITOR m, MONITOR_DPI_TYPE, UINT* x, UINT* y);

inline BOOL EqualRect(const RECT* a, const RECT* b) { return a->left == b->left && a->top == b->top && a->right == b->right && a->bottom == b->bottom; }
inline BOOL PtInRect(const RECT* r, POINT p) { return p.x >= r->left && p.x < r->right && p.y >= r->top && p.y < r->bottom; }
inline BOOL IsRectEmpty(const RECT* r) { return r->right <= r->left || r->bottom <= r->top; }
inline BOOL OffsetRect(RECT* r, int x, int y) { r->left += x; r->right += x; r->top += y; r->bottom += y; return TRUE; }
inline BOOL SetRectEmpty(RECT* r) { *r = {}; return TRUE; }
inline BOOL IntersectRect(RECT* o, const RECT* a, const RECT* b) {
    const RECT r{a->left > b->left ? a->left : b->left, a->top > b->top ? a->top : b->top, a->right < b->right ? a->right : b->right, a->bottom < b->bottom ? a->bottom : b->bottom};
    *o = IsRectEmpty(&r) ? RECT{} : r;
    return !IsRectEmpty(&r);
}
inline BOOL UnionRect(RECT* o, const RECT* a, const RECT* b) {
    if (IsRectEmpty(a)) *o = *b;
    else if (IsRectEmpty(b)) *o = *a;
    else *o = {a->left < b->left ? a->left : b->left, a->top < b->top ? a->top : b->top, a->right > b->right ? a->right : b->right, a->bottom > b->bottom ? a->bottom : b->bottom};
    return !IsRectEmpty(o);
}

// ---- kernel ----------------------------------------------------------------------------------------
void  Sleep(DWORD ms);
DWORD GetCurrentThreadId();
DWORD GetCurrentProcessId();
inline HANDLE GetCurrentProcess() { return nullptr; }
inline HMODULE GetModuleHandleW(const wchar_t*) { return nullptr; }
DWORD GetModuleFileNameW(HMODULE, wchar_t* out, DWORD n);
DWORD GetEnvironmentVariableW(const wchar_t* name, wchar_t* out, DWORD n);
DWORD ExpandEnvironmentStringsW(const wchar_t* s, wchar_t* out, DWORD n);
BOOL  CreateDirectoryW(const wchar_t* path, void*);
BOOL  GlobalMemoryStatusEx(MEMORYSTATUSEX* m);
inline void SetLastError(DWORD) {}
BOOL QueryPerformanceCounter(LARGE_INTEGER* v);
BOOL QueryPerformanceFrequency(LARGE_INTEGER* v);
int  MultiByteToWideChar(UINT cp, DWORD flags, const char* s, int n, wchar_t* out, int room);
int  WideCharToMultiByte(UINT cp, DWORD flags, const wchar_t* s, int n, char* out, int room, const char*, BOOL*);
void GetLocalTime(SYSTEMTIME* t);
void GetSystemTime(SYSTEMTIME* t);
void GetSystemTimeAsFileTime(FILETIME* t);
BOOL FileTimeToLocalFileTime(const FILETIME* t, FILETIME* local);
BOOL FileTimeToSystemTime(const FILETIME* t, SYSTEMTIME* out);
BOOL SystemTimeToFileTime(const SYSTEMTIME* t, FILETIME* out);
HGLOBAL GlobalAlloc(UINT, size_t n);
inline void* GlobalLock(HGLOBAL h) { return h; }
inline BOOL  GlobalUnlock(HGLOBAL) { return TRUE; }
inline HGLOBAL GlobalFree(HGLOBAL h) { std::free(h); return nullptr; }
BOOL OpenClipboard(HWND);
BOOL EmptyClipboard();
HANDLE SetClipboardData(UINT format, HANDLE data);
HANDLE GetClipboardData(UINT format);
BOOL CloseClipboard();
BOOL IsClipboardFormatAvailable(UINT format);

// ShellExecute's "open": a link, a file or a folder with the desktop's program for it.
HINSTANCE ShellExecuteW(HWND, const wchar_t* verb, const wchar_t* what, const wchar_t* args, const wchar_t* dir, int show);

constexpr bool IS_HIGH_SURROGATE(wchar_t c) { return static_cast<uint32_t>(c) >= 0xD800 && static_cast<uint32_t>(c) < 0xDC00; }
constexpr bool IS_LOW_SURROGATE(wchar_t c) { return static_cast<uint32_t>(c) >= 0xDC00 && static_cast<uint32_t>(c) < 0xE000; }
constexpr bool IS_SURROGATE_PAIR(wchar_t a, wchar_t b) { return IS_HIGH_SURROGATE(a) && IS_LOW_SURROGATE(b); }
inline int _wcsnicmp(const wchar_t* a, const wchar_t* b, size_t n) { return ::wcsncasecmp(a, b, n); }
inline int _stricmp(const char* a, const char* b) { return ::strcasecmp(a, b); }
inline int _strnicmp(const char* a, const char* b, size_t n) { return ::strncasecmp(a, b, n); }
// Windows' wide printf takes %s for a wide string.
// Whole numbers go as 64 bits, so its %lu and %ld (32 bits there) read them right.
int WidePrint(wchar_t* out, size_t n, const wchar_t* format, ...);
template <class T> auto PrintArg(T v) {
    if constexpr (std::is_integral_v<T> && std::is_signed_v<T>) return static_cast<long long>(v);
    else if constexpr (std::is_integral_v<T>) return static_cast<unsigned long long>(v);
    else return v;
}
template <size_t N, class... A> int swprintf_s(wchar_t (&out)[N], const wchar_t* f, A... a) { return WidePrint(out, N, f, PrintArg(a)...); }
template <class... A> int swprintf_s(wchar_t* out, size_t n, const wchar_t* f, A... a) { return WidePrint(out, n, f, PrintArg(a)...); }
#define swscanf_s swscanf
#define sscanf_s sscanf
constexpr size_t _TRUNCATE = static_cast<size_t>(-1);
template <size_t N> int wcscpy_s(wchar_t (&out)[N], const wchar_t* s) { ::wcsncpy(out, s, N - 1); out[N - 1] = 0; return 0; }
template <size_t N> int wcsncpy_s(wchar_t (&out)[N], const wchar_t* s, size_t) { ::wcsncpy(out, s, N - 1); out[N - 1] = 0; return 0; }
inline int localtime_s(struct tm* out, const time_t* t) { return ::localtime_r(t, out) ? 0 : 1; }
inline int gmtime_s(struct tm* out, const time_t* t) { return ::gmtime_r(t, out) ? 0 : 1; }

// ---- waiting: events, processes, locks (win32.cpp) ---------------------------------------------------
HANDLE CreateEventW(void*, BOOL manual, BOOL set, const wchar_t*);
BOOL   SetEvent(HANDLE h);
BOOL   ResetEvent(HANDLE h);
HANDLE CreateMutexW(void*, BOOL, const wchar_t* name);  // a lock file, across processes
BOOL   ReleaseMutex(HANDLE h);
DWORD  WaitForSingleObject(HANDLE h, DWORD ms);
DWORD  WaitForMultipleObjects(DWORD n, const HANDLE* h, BOOL all, DWORD ms);
DWORD  MsgWaitForMultipleObjects(DWORD n, const HANDLE* h, BOOL all, DWORD ms, DWORD);  // winhost.cpp
HANDLE OpenMutexW(DWORD, BOOL, const wchar_t* name);  // null unless someone has it open
struct SECURITY_ATTRIBUTES { DWORD nLength; void* lpSecurityDescriptor; BOOL bInheritHandle; };
BOOL CreatePipe(HANDLE* read, HANDLE* write, SECURITY_ATTRIBUTES*, DWORD);
// The handles a child gets are named in its command line by value: CreateProcessW writes their descriptors there.
struct ProcThreadAttributes { std::vector<HANDLE> handles; };
using LPPROC_THREAD_ATTRIBUTE_LIST = ProcThreadAttributes*;
struct STARTUPINFOEXW { STARTUPINFOW StartupInfo; LPPROC_THREAD_ATTRIBUTE_LIST lpAttributeList; };
constexpr DWORD HANDLE_FLAG_INHERIT = 1, PROC_THREAD_ATTRIBUTE_HANDLE_LIST = 0x20002, STARTF_USESTDHANDLES = 0x100, EXTENDED_STARTUPINFO_PRESENT = 0x80000;
inline BOOL SetHandleInformation(HANDLE, DWORD, DWORD) { return TRUE; }
inline BOOL InitializeProcThreadAttributeList(LPPROC_THREAD_ATTRIBUTE_LIST a, DWORD, DWORD, size_t* size) {
    if (a) new (a) ProcThreadAttributes;
    *size = sizeof(ProcThreadAttributes);
    return a != nullptr;
}
inline BOOL UpdateProcThreadAttribute(LPPROC_THREAD_ATTRIBUTE_LIST a, DWORD, DWORD, HANDLE* h, size_t bytes, void*, void*) { a->handles.assign(h, h + bytes / sizeof(HANDLE)); return TRUE; }
inline void DeleteProcThreadAttributeList(LPPROC_THREAD_ATTRIBUTE_LIST a) { a->~ProcThreadAttributes(); }
BOOL   CreateProcessW(const wchar_t* exe, wchar_t* command, void*, void*, BOOL, DWORD, void*, const wchar_t*, STARTUPINFOW*, PROCESS_INFORMATION* out);
inline BOOL WaitNamedPipeW(const wchar_t*, DWORD ms) { Sleep(ms); return TRUE; }
BOOL   GetExitCodeProcess(HANDLE h, DWORD* code);
constexpr DWORD BELOW_NORMAL_PRIORITY_CLASS = 0x4000, FILE_ATTRIBUTE_READONLY = 1, FILE_READ_ATTRIBUTES = 0x80, FILE_WRITE_ATTRIBUTES = 0x100;
inline BOOL GetProcessTimes(HANDLE, FILETIME*, FILETIME*, FILETIME*, FILETIME*) { return FALSE; }
inline void GetSystemTimePreciseAsFileTime(FILETIME* t) { GetSystemTimeAsFileTime(t); }

BOOL GetFileTime(HANDLE h, FILETIME* created, FILETIME* accessed, FILETIME* written);
BOOL SetFileTime(HANDLE h, const FILETIME* created, const FILETIME* accessed, const FILETIME* written);  // only `written` is kept
inline LONG CompareFileTime(const FILETIME* a, const FILETIME* b) {
    const uint64_t x = uint64_t{a->dwHighDateTime} << 32 | a->dwLowDateTime, y = uint64_t{b->dwHighDateTime} << 32 | b->dwLowDateTime;
    return x < y ? -1 : x > y;
}
struct WIN32_FIND_DATAW { DWORD dwFileAttributes; FILETIME ftCreationTime, ftLastAccessTime, ftLastWriteTime; DWORD nFileSizeHigh, nFileSizeLow; wchar_t cFileName[MAX_PATH]; };
HANDLE FindFirstFileW(const wchar_t* pattern, WIN32_FIND_DATAW* out);
BOOL   FindNextFileW(HANDLE h, WIN32_FIND_DATAW* out);
BOOL   FindClose(HANDLE h);
DWORD  GetFullPathNameW(const wchar_t* path, DWORD n, wchar_t* out, wchar_t** file);
BOOL   GetVolumePathNameW(const wchar_t* path, wchar_t* out, DWORD n);  // the mount point
constexpr UINT DRIVE_FIXED = 3;
inline DWORD GetLogicalDrives() { return 0; }  // no letters: a disk replay's place is the user's to pick
inline UINT  GetDriveTypeW(const wchar_t*) { return DRIVE_FIXED; }
enum { StorageDeviceSeekPenaltyProperty = 7, PropertyStandardQuery = 0 };
struct STORAGE_PROPERTY_QUERY { int PropertyId, QueryType; };
struct DEVICE_SEEK_PENALTY_DESCRIPTOR { DWORD Version, Size; bool IncursSeekPenalty; };
constexpr DWORD IOCTL_STORAGE_QUERY_PROPERTY = 0x2D1400;
inline BOOL DeviceIoControl(HANDLE, DWORD, void*, DWORD, void*, DWORD, DWORD*, void*) { return FALSE; }

// ---- text ----
BOOL SetKeyboardState(const BYTE* keys);
constexpr UINT MK_LBUTTON = 1, MK_RBUTTON = 2, USER_TIMER_MINIMUM = 10;
size_t GlobalSize(HGLOBAL h);
inline BOOL IsWindowEnabled(HWND) { return TRUE; }
HANDLE OpenProcess(DWORD, BOOL, DWORD pid);
inline BOOL TerminateProcess(HANDLE, UINT) { return FALSE; }
inline BOOL PostThreadMessageW(DWORD, UINT m, WPARAM w, LPARAM l) { return PostMessageW(nullptr, m, w, l); }
inline BOOL QueryFullProcessImageNameW(HANDLE, DWORD, wchar_t*, DWORD*) { return FALSE; }
struct DWM_TIMING_INFO { UINT cbSize; ULONGLONG qpcRefreshPeriod; };
inline HRESULT DwmGetCompositionTimingInfo(HWND, DWM_TIMING_INFO*) { return E_FAIL; }

constexpr int CSTR_EQUAL = 2;
inline int CompareStringOrdinal(const wchar_t* a, int an, const wchar_t* b, int bn, BOOL ignore_case) {
    const std::wstring x(a, an < 0 ? ::wcslen(a) : static_cast<size_t>(an)), y(b, bn < 0 ? ::wcslen(b) : static_cast<size_t>(bn));
    const int d = ignore_case ? ::wcscasecmp(x.c_str(), y.c_str()) : ::wcscmp(x.c_str(), y.c_str());
    return d < 0 ? 1 : d > 0 ? 3 : CSTR_EQUAL;
}
inline BOOL  IsCharAlphaNumericW(wchar_t c) { return ::iswalnum(static_cast<wint_t>(c)) != 0; }
inline DWORD CharLowerBuffW(wchar_t* s, DWORD n) { for (DWORD i = 0; i < n; ++i) s[i] = static_cast<wchar_t>(::towlower(static_cast<wint_t>(s[i]))); return n; }
constexpr DWORD LOCALE_SDECIMAL = 0xE, MUI_LANGUAGE_NAME = 8;
int  GetLocaleInfoEx(const wchar_t* locale, DWORD what, wchar_t* out, int n);
BOOL GetUserPreferredUILanguages(DWORD, ULONG* count, wchar_t* out, ULONG* size);

// ---- what a program carries: files built into it by name (resources.cpp) ----
constexpr DWORD LOAD_LIBRARY_AS_DATAFILE = 2, LOAD_LIBRARY_AS_IMAGE_RESOURCE = 0x20;
inline HMODULE LoadLibraryExW(const wchar_t*, HANDLE, DWORD) { return reinterpret_cast<HMODULE>(1); }
inline BOOL    FreeLibrary(HMODULE) { return TRUE; }
HRSRC FindResourceW(HMODULE, const wchar_t* name, const wchar_t* type);
inline HGLOBAL LoadResource(HMODULE, HRSRC r) { return r; }
const void* LockResource(HGLOBAL h);
DWORD SizeofResource(HMODULE, HRSRC r);
constexpr DWORD SND_ASYNC = 1, SND_NODEFAULT = 2, SND_SYNC = 0, SND_RESOURCE = 0x40004;
BOOL PlaySoundW(const wchar_t* name, HMODULE, DWORD flags);

// ---- a bitmap, which only the clips' thumbnails are ----
struct BITMAP { LONG bmWidth, bmHeight; std::vector<uint8_t> bgra; };
using HBITMAP = BITMAP*;
struct BITMAPINFOHEADER { DWORD biSize; LONG biWidth, biHeight; WORD biPlanes, biBitCount; DWORD biCompression; };
struct BITMAPINFO { BITMAPINFOHEADER bmiHeader; };
constexpr DWORD BI_RGB = 0, DIB_RGB_COLORS = 0;
inline int  GetObjectW(HBITMAP b, int, BITMAP* out) { out->bmWidth = b->bmWidth, out->bmHeight = b->bmHeight; return 1; }
inline HDC  GetDC(HWND) { return nullptr; }
inline int  ReleaseDC(HWND, HDC) { return 1; }
inline int  GetDIBits(HDC, HBITMAP b, UINT, LONG rows, void* out, BITMAPINFO*, DWORD) { std::memcpy(out, b->bgra.data(), b->bgra.size()); return static_cast<int>(rows); }
inline BOOL DeleteObject(HBITMAP b) { delete b; return TRUE; }

// ---- std::filesystem's paths are narrow here ----
inline DWORD GetFileAttributesW(const char* p) { return GetFileAttributesW(std::filesystem::path(p).wstring().c_str()); }
inline BOOL  GetFileAttributesExW(const char* p, GET_FILEEX_INFO_LEVELS l, void* out) { return GetFileAttributesExW(std::filesystem::path(p).wstring().c_str(), l, out); }
inline int   _wcsicmp(const wchar_t* a, const char* b) { return _wcsicmp(a, std::filesystem::path(b).wstring().c_str()); }

// Files on the clipboard.
struct DROPFILES { DWORD pFiles; POINT pt; BOOL fNC, fWide; };
constexpr UINT GHND = 0x42, CF_HDROP = 15, DROPEFFECT_COPY = 1;
constexpr int  SW_SHOWDEFAULT = 10;
#define CFSTR_PREFERREDDROPEFFECT L"Preferred DropEffect"
inline UINT RegisterClipboardFormatW(const wchar_t*) { return 0xC0FF; }

// ---- the shell ----
inline DWORD GetTempPathW(DWORD n, wchar_t* out) { ::wcsncpy(out, L"/tmp/", n); return 5; }
inline BOOL  CopyFileW(const wchar_t* from, const wchar_t* to, BOOL keep);
using PIDLIST_ABSOLUTE = std::wstring*;
inline PIDLIST_ABSOLUTE ILCreateFromPathW(const wchar_t* p) { return new std::wstring(p); }
inline void ILFree(PIDLIST_ABSOLUTE p) { delete p; }
HRESULT SHOpenFolderAndSelectItems(PIDLIST_ABSOLUTE file, UINT, void*, DWORD);
std::wstring ShellPickFolder(HWND owner, const std::wstring& start);  // "" when cancelled (winhost.cpp)
inline HRESULT SHDefExtractIconW(const wchar_t*, int, UINT, HICON*, HICON*, UINT) { return S_FALSE; }  // see file_icon.cpp
inline BOOL DestroyIcon(HICON) { return TRUE; }

// Streams opened by a wide path, which only Microsoft's library has. After <fstream>, so the names are only
// replaced in the sources that include windows.h.
#include <filesystem>
#include <fstream>
namespace std {
struct ombra_ifstream : ifstream {
    using ifstream::ifstream;
    explicit ombra_ifstream(const std::wstring& p, ios_base::openmode m = ios_base::in) : ifstream(OmbraStreamPath(p), m) {}
    void open(const std::wstring& p, ios_base::openmode m = ios_base::in) { ifstream::open(OmbraStreamPath(p), m); }
    static filesystem::path OmbraStreamPath(std::wstring p) { for (wchar_t& c : p) if (c == L'\\') c = L'/'; return p; }
};
struct ombra_ofstream : ofstream {
    using ofstream::ofstream;
    explicit ombra_ofstream(const std::wstring& p, ios_base::openmode m = ios_base::out) : ofstream(ombra_ifstream::OmbraStreamPath(p), m) {}
};
}  // namespace std
#define ifstream ombra_ifstream
#define ofstream ombra_ofstream
inline BOOL CopyFileW(const wchar_t* from, const wchar_t* to, BOOL keep) {
    std::error_code ec;
    return std::filesystem::copy_file(std::ombra_ifstream::OmbraStreamPath(from), std::ombra_ifstream::OmbraStreamPath(to),
                                      keep ? std::filesystem::copy_options::none : std::filesystem::copy_options::overwrite_existing, ec);
}
