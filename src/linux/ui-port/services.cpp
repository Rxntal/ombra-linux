// What the shared window code asks of Windows besides a window (that is winhost.cpp): text, time, files the
// program carries, pictures, the desktop's folders and programs. Declared in compat/winuser.h and ombra_gfx.h.
#include "ombra_gfx.h"

#include "linux/platform.h"
#include "ombra/log.h"
#include "ombra/util.h"
#include "ombra-ui/pipe_io.h"

#include <gdk-pixbuf/gdk-pixbuf.h>
#include <gio/gio.h>

#include <algorithm>
#include <chrono>
#include <climits>
#include <mntent.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/sysinfo.h>
#include <unistd.h>

using ombra::NarrowUtf8;
using ombra::WideFromUtf8;

namespace {
std::string Slashes(const wchar_t* p) {
    std::string s = NarrowUtf8(p);
    for (char& c : s) if (c == '\\') c = '/';
    return s;
}
DWORD CopyOut(const std::wstring& s, wchar_t* out, DWORD n) {
    if (!out || n <= s.size()) return static_cast<DWORD>(s.size() + 1);  // the room it needs
    ::wmemcpy(out, s.c_str(), s.size() + 1);
    return static_cast<DWORD>(s.size());
}
constexpr uint64_t kUnixEpoch = 116444736000000000ull;  // 1970 in 100 ns since 1601
uint64_t Ticks(const FILETIME& t) { return uint64_t{t.dwHighDateTime} << 32 | t.dwLowDateTime; }
FILETIME FromTicks(uint64_t v) { return {static_cast<DWORD>(v), static_cast<DWORD>(v >> 32)}; }
SYSTEMTIME FromTm(const tm& t, int ms) {
    return {static_cast<WORD>(t.tm_year + 1900), static_cast<WORD>(t.tm_mon + 1), static_cast<WORD>(t.tm_wday), static_cast<WORD>(t.tm_mday),
            static_cast<WORD>(t.tm_hour), static_cast<WORD>(t.tm_min), static_cast<WORD>(t.tm_sec), static_cast<WORD>(ms)};
}
}  // namespace

// ---- time ----
ULONGLONG GetTickCount64() { return static_cast<ULONGLONG>(ombra::QpcNow() / 1'000'000); }
DWORD GetTickCount() { return static_cast<DWORD>(GetTickCount64()); }
BOOL QueryPerformanceCounter(LARGE_INTEGER* v) { v->QuadPart = ombra::QpcNow(); return TRUE; }
BOOL QueryPerformanceFrequency(LARGE_INTEGER* v) { v->QuadPart = ombra::QpcFrequency(); return TRUE; }
void GetSystemTimeAsFileTime(FILETIME* t) {
    timespec now{};
    clock_gettime(CLOCK_REALTIME, &now);
    *t = FromTicks(kUnixEpoch + static_cast<uint64_t>(now.tv_sec) * 10000000ull + static_cast<uint64_t>(now.tv_nsec) / 100);
}
void GetSystemTime(SYSTEMTIME* t) { FILETIME f; GetSystemTimeAsFileTime(&f); FileTimeToSystemTime(&f, t); }
void GetLocalTime(SYSTEMTIME* t) {
    timespec now{};
    clock_gettime(CLOCK_REALTIME, &now);
    tm local{};
    localtime_r(&now.tv_sec, &local);
    *t = FromTm(local, static_cast<int>(now.tv_nsec / 1'000'000));
}
BOOL FileTimeToLocalFileTime(const FILETIME* t, FILETIME* local) {
    const time_t at = static_cast<time_t>((Ticks(*t) - kUnixEpoch) / 10000000ull);
    tm l{};
    localtime_r(&at, &l);
    *local = FromTicks(Ticks(*t) + static_cast<uint64_t>(l.tm_gmtoff * 10000000ll));
    return TRUE;
}
BOOL FileTimeToSystemTime(const FILETIME* t, SYSTEMTIME* out) {
    const uint64_t v = Ticks(*t) - kUnixEpoch;
    const time_t   at = static_cast<time_t>(v / 10000000ull);
    tm g{};
    gmtime_r(&at, &g);
    *out = FromTm(g, static_cast<int>(v / 10000 % 1000));
    return TRUE;
}
BOOL SystemTimeToFileTime(const SYSTEMTIME* t, FILETIME* out) {
    tm g{};
    g.tm_year = t->wYear - 1900, g.tm_mon = t->wMonth - 1, g.tm_mday = t->wDay, g.tm_hour = t->wHour, g.tm_min = t->wMinute, g.tm_sec = t->wSecond;
    *out = FromTicks(kUnixEpoch + static_cast<uint64_t>(timegm(&g)) * 10000000ull + t->wMilliseconds * 10000ull);
    return TRUE;
}

// ---- the process and the PC ----
DWORD GetCurrentThreadId() { return static_cast<DWORD>(::syscall(SYS_gettid)); }
DWORD GetCurrentProcessId() { return static_cast<DWORD>(::getpid()); }
DWORD GetModuleFileNameW(HMODULE, wchar_t* out, DWORD n) {
    char buf[PATH_MAX];
    const ssize_t got = ::readlink("/proc/self/exe", buf, sizeof(buf));
    return got > 0 ? CopyOut(WideFromUtf8(std::string(buf, static_cast<size_t>(got))), out, n) : 0;
}
DWORD GetEnvironmentVariableW(const wchar_t* name, wchar_t* out, DWORD n) {
    const char* v = std::getenv(NarrowUtf8(name).c_str());
    return v ? CopyOut(WideFromUtf8(v), out, n) : 0;
}
BOOL GlobalMemoryStatusEx(MEMORYSTATUSEX* m) {
    const std::string info = ombra::lin::ReadTextFile("/proc/meminfo");
    const auto kb = [&](const char* key) {
        const size_t at = info.find(key);
        return at == std::string::npos ? 0ull : std::strtoull(info.c_str() + at + ::strlen(key), nullptr, 10) * 1024;
    };
    m->ullTotalPhys = kb("MemTotal:");
    m->ullAvailPhys = kb("MemAvailable:");
    m->dwMemoryLoad = m->ullTotalPhys ? static_cast<DWORD>(100 - m->ullAvailPhys * 100 / m->ullTotalPhys) : 0;
    return m->ullTotalPhys != 0;
}
DWORD GetFullPathNameW(const wchar_t* path, DWORD n, wchar_t* out, wchar_t**) {
    return CopyOut(std::filesystem::path(Slashes(path)).lexically_normal().wstring(), out, n);
}
BOOL GetVolumePathNameW(const wchar_t* path, wchar_t* out, DWORD n) {
    const std::string p = Slashes(path);
    std::string best = "/";
    if (FILE* f = ::setmntent("/proc/self/mounts", "r")) {
        while (const mntent* m = ::getmntent(f)) {
            const std::string dir = m->mnt_dir;
            if (dir.size() > best.size() && p.compare(0, dir.size(), dir) == 0 && (p.size() == dir.size() || p[dir.size()] == '/')) best = dir;
        }
        ::endmntent(f);
    }
    return CopyOut(WideFromUtf8(best), out, n) < n;
}

// ---- text ----
int WidePrint(wchar_t* out, size_t n, const wchar_t* format, ...) {
    std::wstring f;  // %s is wide there and %hs narrow; %ls and %s here
    for (const wchar_t* p = format; *p; ++p) {
        f += *p;
        if (*p != L'%') continue;
        if (p[1] == L'%') { f += *++p; continue; }
        while (p[1] && ::wcschr(L"-+ #0123456789.*", p[1])) f += *++p;
        if (p[1] == L's') f += L'l';
        else if (p[1] == L'h' && p[2] == L's') ++p;
    }
    va_list args;
    va_start(args, format);
    const int got = std::vswprintf(out, n, f.c_str(), args);
    va_end(args);
    if (got < 0 && n) out[0] = 0;
    return got;
}
int GetLocaleInfoEx(const wchar_t* locale, DWORD, wchar_t* out, int n) {
    const std::wstring l(locale);
    return static_cast<int>(CopyOut(l.starts_with(L"ru") || l.starts_with(L"pt") ? L"," : L".", out, static_cast<DWORD>(n))) + 1;
}
BOOL GetUserPreferredUILanguages(DWORD, ULONG* count, wchar_t* out, ULONG* size) {
    std::wstring all;
    *count = 0;
    for (const char* const* l = g_get_language_names(); *l; ++l) {
        std::string s = *l;
        if (s.find_first_of(".@") != std::string::npos || s == "C") continue;
        std::replace(s.begin(), s.end(), '_', '-');
        all += WideFromUtf8(s) + L'\0';
        ++*count;
    }
    all += L'\0';
    if (out && *size >= all.size()) ::wmemcpy(out, all.data(), all.size());
    *size = static_cast<ULONG>(all.size());
    return TRUE;
}
HGLOBAL GlobalAlloc(UINT, size_t n) { return std::calloc(1, n + sizeof(wchar_t)); }

// ---- files built in ----
#define OMBRA_FILE(symbol, path)                                                             \
    asm(".section .rodata\n.balign 16\n" #symbol ":\n.incbin \"" OMBRA_SOURCE_DIR "/" path   \
        "\"\n" #symbol "_end:\n.byte 0\n.previous\n");                                       \
    extern "C" const unsigned char symbol[], symbol##_end[];
OMBRA_FILE(ombra_inter, "third_party/fonts/inter/Inter-Regular.ttf")
OMBRA_FILE(ombra_inter_bold, "third_party/fonts/inter/Inter-SemiBold.ttf")
OMBRA_FILE(ombra_geist, "third_party/fonts/geist/Geist-Regular.ttf")
OMBRA_FILE(ombra_geist_bold, "third_party/fonts/geist/Geist-SemiBold.ttf")
OMBRA_FILE(ombra_po_pt, "lang/pt-BR.po")
OMBRA_FILE(ombra_po_ru, "lang/ru.po")
OMBRA_FILE(ombra_po_zh, "lang/zh-CN.po")

namespace {
struct Resource { int id; const wchar_t* name; const unsigned char *data, *end; };
const Resource kResources[] = {
    {201, nullptr, ombra_inter, ombra_inter_end},   {202, nullptr, ombra_inter_bold, ombra_inter_bold_end},  // ui/fonts.h's ids
    {203, nullptr, ombra_geist, ombra_geist_end},   {204, nullptr, ombra_geist_bold, ombra_geist_bold_end},
    {0, L"PT-BR", ombra_po_pt, ombra_po_pt_end},    {0, L"RU", ombra_po_ru, ombra_po_ru_end},
    {0, L"ZH-CN", ombra_po_zh, ombra_po_zh_end},
};
}  // namespace
HRSRC FindResourceW(HMODULE, const wchar_t* name, const wchar_t*) {
    const auto id = reinterpret_cast<uintptr_t>(name);
    for (const Resource& r : kResources)
        if (id < 0x10000 ? r.id == static_cast<int>(id) : r.name && ::wcscmp(r.name, name) == 0) return const_cast<Resource*>(&r);
    return nullptr;
}
const void* LockResource(HGLOBAL h) { return static_cast<const Resource*>(h)->data; }
DWORD SizeofResource(HMODULE, HRSRC h) { const auto* r = static_cast<const Resource*>(h); return static_cast<DWORD>(r->end - r->data); }
BOOL PlaySoundW(const wchar_t*, HMODULE, DWORD) { return TRUE; }  // only the Windows popups have one

// ---- the desktop ----
HINSTANCE ShellExecuteW(HWND, const wchar_t*, const wchar_t* what, const wchar_t*, const wchar_t*, int) {
    std::string target = NarrowUtf8(what);
    if (target.find("://") == std::string::npos) target = Slashes(what);
    const char* argv[] = {"xdg-open", target.c_str(), nullptr};
    GError*     error  = nullptr;
    if (!g_spawn_async(nullptr, const_cast<char**>(argv), nullptr, static_cast<GSpawnFlags>(G_SPAWN_SEARCH_PATH | G_SPAWN_STDOUT_TO_DEV_NULL | G_SPAWN_STDERR_TO_DEV_NULL),
                       nullptr, nullptr, nullptr, &error)) {
        ombra::Log::Warn("can't open %s: %s", target.c_str(), error->message);
        g_error_free(error);
        return nullptr;
    }
    return reinterpret_cast<HINSTANCE>(33);  // above 32 is success
}
HRESULT SHOpenFolderAndSelectItems(PIDLIST_ABSOLUTE file, UINT, void*, DWORD) {
    const std::string path = Slashes(file->c_str());
    char* uri = g_filename_to_uri(path.c_str(), nullptr, nullptr);
    if (!uri) return E_FAIL;
    bool shown = false;
    if (GDBusConnection* bus = g_bus_get_sync(G_BUS_TYPE_SESSION, nullptr, nullptr)) {
        const char* uris[] = {uri, nullptr};
        if (GVariant* r = g_dbus_connection_call_sync(bus, "org.freedesktop.FileManager1", "/org/freedesktop/FileManager1", "org.freedesktop.FileManager1",
                                                      "ShowItems", g_variant_new("(^ass)", uris, ""), nullptr, G_DBUS_CALL_FLAGS_NONE, 3000, nullptr, nullptr)) {
            g_variant_unref(r);
            shown = true;
        }
        g_object_unref(bus);
    }
    g_free(uri);
    if (!shown) ShellExecuteW(nullptr, L"open", WideFromUtf8(path.substr(0, path.rfind('/'))).c_str(), nullptr, nullptr, SW_SHOWNORMAL);
    return S_OK;
}

// ---- textures ----
HRESULT IDXGIAdapter::GetParent(REFIID iid, void** out) {
    Microsoft::WRL::ComPtr<IDXGIFactory2> f;
    f.Attach(new IDXGIFactory2);
    return f->QueryInterface(iid, out);
}
HRESULT ID3D11Device::CreateTexture2D(const D3D11_TEXTURE2D_DESC* d, const void*, ID3D11Texture2D** out) {
    auto* t = new ID3D11Texture2D;
    t->desc = *d;
    t->surface = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, static_cast<int>(d->Width), static_cast<int>(d->Height));
    *out = t;
    return cairo_surface_status(t->surface) == CAIRO_STATUS_SUCCESS ? S_OK : E_OUTOFMEMORY;
}
void ID3D11DeviceContext::CopyResource(ID3D11Texture2D* to, ID3D11Texture2D* from) {
    cairo_surface_flush(from->surface);
    std::memcpy(cairo_image_surface_get_data(to->surface), cairo_image_surface_get_data(from->surface),
                static_cast<size_t>(cairo_image_surface_get_stride(from->surface)) * from->desc.Height);
    cairo_surface_mark_dirty(to->surface);
}
HRESULT ID3D11DeviceContext::Map(ID3D11Texture2D* t, UINT, D3D11_MAP, UINT, D3D11_MAPPED_SUBRESOURCE* out) {
    cairo_surface_flush(t->surface);
    *out = {cairo_image_surface_get_data(t->surface), static_cast<UINT>(cairo_image_surface_get_stride(t->surface)), 0};
    return S_OK;
}
HRESULT D3D11CreateDevice(IDXGIAdapter*, D3D_DRIVER_TYPE, HMODULE, UINT, const D3D_FEATURE_LEVEL*, UINT, UINT, ID3D11Device** out, D3D_FEATURE_LEVEL* level,
                          ID3D11DeviceContext** ctx) {
    *out = new ID3D11Device;
    if (level) *level = D3D_FEATURE_LEVEL_11_0;
    if (ctx) *ctx = new ID3D11DeviceContext;
    return S_OK;
}
HRESULT IDXGIFactory2::CreateSwapChainForComposition(ID3D11Device* device, const DXGI_SWAP_CHAIN_DESC1* d, void*, IDXGISwapChain1** out) {
    auto* s = new IDXGISwapChain1;
    *out = s;
    D3D11_TEXTURE2D_DESC t{};
    t.Width = d->Width, t.Height = d->Height;
    return device->CreateTexture2D(&t, nullptr, &s->buffer);
}
HRESULT IDXGISwapChain1::ResizeBuffers(UINT, UINT w, UINT h, DXGI_FORMAT, UINT) {
    D3D11_TEXTURE2D_DESC t{};
    t.Width = w, t.Height = h;
    ID3D11Device device;
    return device.CreateTexture2D(&t, nullptr, &buffer);
}

// ---- pictures ----
namespace {
HRESULT TakePixbuf(GdkPixbuf* p, IWICBitmapDecoder** out) {
    if (!p) return E_FAIL;
    if (GdkPixbuf* turned = gdk_pixbuf_apply_embedded_orientation(p)) { g_object_unref(p); p = turned; }
    auto*     frame = new IWICBitmapFrameDecode;
    const int w = gdk_pixbuf_get_width(p), h = gdk_pixbuf_get_height(p), n = gdk_pixbuf_get_n_channels(p), stride = gdk_pixbuf_get_rowstride(p);
    const guint8* from = gdk_pixbuf_read_pixels(p);
    frame->w = static_cast<UINT>(w), frame->h = static_cast<UINT>(h);
    frame->bgra.resize(static_cast<size_t>(w) * static_cast<size_t>(h) * 4);
    uint8_t* to = frame->bgra.data();
    for (int y = 0; y < h; ++y)
        for (const guint8 *s = from + static_cast<ptrdiff_t>(y) * stride, *end = s + w * n; s < end; s += n, to += 4) {
            to[0] = s[2], to[1] = s[1], to[2] = s[0], to[3] = n == 4 ? s[3] : 255;
        }
    g_object_unref(p);
    *out = new IWICBitmapDecoder;
    (*out)->frame.Attach(frame);
    return S_OK;
}
}  // namespace
HRESULT IWICImagingFactory::CreateDecoderFromFilename(const wchar_t* path, void*, DWORD, WICDecodeOptions, IWICBitmapDecoder** out) {
    return TakePixbuf(gdk_pixbuf_new_from_file(Slashes(path).c_str(), nullptr), out);
}
HRESULT IWICImagingFactory::CreateDecoderFromStream(IStream* s, void*, WICDecodeOptions, IWICBitmapDecoder** out) {
    GInputStream* in = g_memory_input_stream_new_from_data(s->data.data(), static_cast<gssize>(s->data.size()), nullptr);
    GdkPixbuf*    p  = gdk_pixbuf_new_from_stream(in, nullptr, nullptr);
    g_object_unref(in);
    return TakePixbuf(p, out);
}
HRESULT IWICBitmapSource::CopyPixels(const WICRect* r, UINT stride, UINT size, BYTE* out) const {
    const WICRect at = r ? *r : WICRect{0, 0, static_cast<int>(w), static_cast<int>(h)};
    if (at.X < 0 || at.Y < 0 || static_cast<UINT>(at.X + at.Width) > w || static_cast<UINT>(at.Y + at.Height) > h ||
        stride < static_cast<UINT>(at.Width) * 4 || size < stride * static_cast<UINT>(at.Height - 1) + static_cast<UINT>(at.Width) * 4)
        return E_INVALIDARG;
    for (int y = 0; y < at.Height; ++y)
        std::memcpy(out + static_cast<size_t>(y) * stride, bgra.data() + (static_cast<size_t>(at.Y + y) * w + static_cast<size_t>(at.X)) * 4, static_cast<size_t>(at.Width) * 4);
    return S_OK;
}
HRESULT IWICImagingFactory::CreateBitmapFromMemory(UINT w, UINT h, int, UINT stride, UINT, const BYTE* from, IWICBitmap** out) {
    auto* b = new IWICBitmap;
    b->w = w, b->h = h;
    b->bgra.resize(static_cast<size_t>(w) * h * 4);
    for (UINT y = 0; y < h; ++y) std::memcpy(b->bgra.data() + static_cast<size_t>(y) * w * 4, from + static_cast<size_t>(y) * stride, static_cast<size_t>(w) * 4);
    *out = b;
    return S_OK;
}
HRESULT IWICFormatConverter::Initialize(IWICBitmapSource* s, int format, WICBitmapDitherType, void*, double, WICBitmapPaletteType) {
    w = s->w, h = s->h, bgra = s->bgra, premultiplied = s->premultiplied;
    if (format == GUID_WICPixelFormat32bppPBGRA && !premultiplied) {
        for (size_t i = 0; i < bgra.size(); i += 4)
            for (int c = 0; c < 3; ++c) bgra[i + static_cast<size_t>(c)] = static_cast<uint8_t>((bgra[i + static_cast<size_t>(c)] * bgra[i + 3] + 127) / 255);
        premultiplied = true;
    }
    return S_OK;
}
HRESULT IWICBitmapScaler::Initialize(IWICBitmapSource* s, UINT nw, UINT nh, WICBitmapInterpolationMode) {
    if (!s->w || !s->h || !nw || !nh) return E_INVALIDARG;
    premultiplied = s->premultiplied;
    GdkPixbuf* from = gdk_pixbuf_new_from_data(s->bgra.data(), GDK_COLORSPACE_RGB, TRUE, 8, static_cast<int>(s->w), static_cast<int>(s->h), static_cast<int>(s->w * 4), nullptr, nullptr);
    GdkPixbuf* to   = gdk_pixbuf_scale_simple(from, static_cast<int>(nw), static_cast<int>(nh), GDK_INTERP_BILINEAR);
    g_object_unref(from);
    if (!to) return E_OUTOFMEMORY;
    w = nw, h = nh;
    bgra.resize(static_cast<size_t>(w) * h * 4);
    for (UINT y = 0; y < h; ++y)
        std::memcpy(bgra.data() + static_cast<size_t>(y) * w * 4, gdk_pixbuf_read_pixels(to) + static_cast<size_t>(y) * static_cast<size_t>(gdk_pixbuf_get_rowstride(to)), static_cast<size_t>(w) * 4);
    g_object_unref(to);
    return S_OK;
}
HRESULT IWICBitmapFrameEncode::WritePixels(UINT rows, UINT stride, UINT, BYTE* from) {
    bgra.resize(static_cast<size_t>(w) * h * 4);
    for (UINT y = 0; y < std::min(rows, h); ++y) std::memcpy(bgra.data() + static_cast<size_t>(y) * w * 4, from + static_cast<size_t>(y) * stride, static_cast<size_t>(w) * 4);
    return S_OK;
}
HRESULT IWICBitmapEncoder::Commit() {
    if (!frame) return E_FAIL;
    std::vector<uint8_t> rgba = frame->bgra;
    for (size_t i = 0; i + 3 < rgba.size(); i += 4) std::swap(rgba[i], rgba[i + 2]);
    GdkPixbuf* p = gdk_pixbuf_new_from_data(rgba.data(), GDK_COLORSPACE_RGB, TRUE, 8, static_cast<int>(frame->w), static_cast<int>(frame->h), static_cast<int>(frame->w * 4), nullptr, nullptr);
    const bool ok = gdk_pixbuf_save(p, Slashes(file.c_str()).c_str(), "png", nullptr, nullptr);
    g_object_unref(p);
    return ok ? S_OK : E_FAIL;
}

HRESULT CoCreateInstance(REFCLSID, IUnknown*, DWORD, REFIID iid, void** out) {
    for (IUnknown* made : {static_cast<IUnknown*>(new IWICImagingFactory), static_cast<IUnknown*>(new IFileOpenDialog), static_cast<IUnknown*>(new IFileOperation)}) {
        const HRESULT hr = made->QueryInterface(iid, out);
        made->Release();
        if (SUCCEEDED(hr)) return hr;
    }
    return E_NOINTERFACE;
}

HRESULT IFileOperation::PerformOperations() {
    GFile*     f     = g_file_new_for_path(Slashes(item->path.c_str()).c_str());
    GError*    error = nullptr;
    const bool ok    = g_file_trash(f, nullptr, &error);
    if (!ok) ombra::Log::Warn("trash: %s", error->message), g_error_free(error);
    g_object_unref(f);
    return sink->PostDeleteItem(0, item.Get(), ok ? S_OK : E_FAIL, ok ? item.Get() : nullptr);
}

// ---- the engine's socket ----
int HandleFd(HANDLE h);  // win32.cpp
namespace ombra_ui {
bool PipeTransfer(HANDLE pipe, HANDLE, HANDLE stop, bool write, char* data, DWORD size, DWORD* done, DWORD timeout_ms) {
    *done = 0;
    const int64_t end = timeout_ms == INFINITE ? INT64_MAX : ombra::QpcNow() + int64_t{timeout_ms} * 1'000'000;
    for (;;) {
        pollfd        p[2] = {{HandleFd(pipe), static_cast<short>(write ? POLLOUT : POLLIN), 0}, {stop ? HandleFd(stop) : -1, POLLIN, 0}};
        const int64_t left = end == INT64_MAX ? -1 : std::max<int64_t>(0, (end - ombra::QpcNow()) / 1'000'000);
        const int     got  = ::poll(p, 2, static_cast<int>(std::min<int64_t>(left, INT_MAX)));
        if (got < 0 && errno == EINTR) continue;
        if (got <= 0 || p[1].revents) return false;
        const ssize_t n = write ? ::send(p[0].fd, data + *done, size - *done, MSG_NOSIGNAL | MSG_DONTWAIT) : ::recv(p[0].fd, data, size, MSG_DONTWAIT);
        if (n < 0 && (errno == EINTR || errno == EAGAIN)) continue;
        if (n <= 0) return false;
        *done += static_cast<DWORD>(n);
        if (!write || *done == size) return true;
    }
}
}  // namespace ombra_ui
