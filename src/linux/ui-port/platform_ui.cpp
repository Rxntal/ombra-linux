// The shared engine sources the overlay links on Windows, where Linux's answer is another one: the folders
// (compat/paths.cpp), the displays (display_id.h), crash reports (crash.h) and the logs' zip (diagnostics.h).
#include "linux/platform.h"
#include "ombra/brand.h"
#include "ombra/crash.h"
#include "ombra/diagnostics.h"
#include "ombra/display_id.h"
#include "ombra/last_resort.h"
#include "ombra/log.h"
#include "ombra/paths.h"
#include "ombra/util.h"
#include "ombra/version.h"
#include "ombra/zip_writer.h"

#include <algorithm>
#include <cstdio>
#include <random>
#include <sstream>
#include <sys/utsname.h>
#include <tuple>
#include <unistd.h>

namespace ombra {

// ---- last_resort.h: the engine has no other folder to fall back on here ----
std::vector<std::wstring> LastResortClipsDirs(uint64_t) { return {}; }
void RememberLastResortDir(const std::wstring&) {}
std::vector<std::wstring> UsedLastResortDirs() { return {}; }
// ---- util.h ----
std::wstring ProcessImagePath(DWORD) { return {}; }
std::wstring ProcessImagePath(HANDLE) { return {}; }
bool WindowsAppsUseLightTheme() { return false; }
bool FolderTakesFile(const std::wstring& path, uint64_t bytes) {
    if (!EnsureParentDir(path)) return false;
    const std::string dir = NarrowUtf8(path.substr(0, path.find_last_of(L"\\/")));
    ULARGE_INTEGER    room{};
    return ::access(dir.c_str(), W_OK) == 0 && GetDiskFreeSpaceExW(WideFromUtf8(dir).c_str(), &room, nullptr, nullptr) && room.QuadPart >= bytes;
}

// ---- display_id.h: a display is its connector ----
std::vector<ActiveDisplay> ActiveDisplays() {
    std::vector<ActiveDisplay> out;
    EnumDisplayMonitors(nullptr, nullptr, [](HMONITOR m, HDC, RECT* r, LPARAM p) -> BOOL {
        MONITORINFOEXW i{};
        i.cbSize = sizeof(i);
        GetMonitorInfoW(m, &i);
        const std::string name = NarrowUtf8(i.szDevice);
        reinterpret_cast<std::vector<ActiveDisplay>*>(p)->push_back({name, name, name, name.starts_with("eDP") || name.starts_with("LVDS"), *r});
        return TRUE;
    }, reinterpret_cast<LPARAM>(&out));
    std::sort(out.begin(), out.end(), [](const ActiveDisplay& a, const ActiveDisplay& b) {
        return std::tie(a.bounds.left, a.bounds.top, a.id) < std::tie(b.bounds.left, b.bounds.top, b.id);
    });
    return out;
}
int FindDisplay(const std::vector<ActiveDisplay>& displays, const std::string& id, bool) {
    const auto it = std::find_if(displays.begin(), displays.end(), [&](const ActiveDisplay& d) { return d.id == id; });
    return id.empty() || it == displays.end() ? -1 : static_cast<int>(it - displays.begin());
}
bool HasTwin(const std::vector<ActiveDisplay>&, const std::string&) { return false; }

// ---- crash.h: nothing is reported from Linux; the system's own core dumps are kept ----
namespace crash {
std::wstring CrashesDir() { return Instance().data_dir + L"/crashes"; }
std::wstring UnansweredCrash() { return {}; }
void AnswerCrash(const std::wstring&, bool) {}
void SetContext(Context, const std::string&) {}
std::string NewReportId() {
    std::random_device r;
    char hex[33];
    for (int i = 0; i < 4; ++i) std::snprintf(hex + i * 8, 9, "%08x", r());
    return hex;
}
}  // namespace crash

// ---- diagnostics.h: the logs and the settings, as a zip for a bug report ----
std::wstring DefaultBundlePath() {
    const std::string dir = lin::ExpandHome("~/Downloads");
    if (::access(dir.c_str(), W_OK) != 0) return {};
    char       name[64];
    const time_t now = std::time(nullptr);
    std::strftime(name, sizeof(name), "/ombra-logs-%Y%m%d-%H%M%S.zip", std::localtime(&now));
    return WideFromUtf8(dir + name);
}
BundleResult WriteDiagnosticsBundle(const std::wstring& path, const BundleOptions&) {
    const lin::Paths& p = lin::GetPaths();
    const char*       home = std::getenv("HOME");
    ZipWriter         zip;
    BundleResult      r;
    for (const std::string& file : {p.state_dir + "/ombra.log", p.state_dir + "/ombra.log.1", p.config_file}) {
        std::string text = lin::ReadTextFile(file);
        if (text.empty()) continue;
        for (size_t at = 0; home && *home && (at = text.find(home, at)) != std::string::npos;) text.replace(at, std::string(home).size(), "~");
        zip.Add(file.substr(file.rfind('/') + 1), text);
        ++r.files;
    }
    zip.Add("system.txt", MachineInfo());
    zip.Finish();
    r.ok = zip.Write(path);
    WIN32_FILE_ATTRIBUTE_DATA d{};
    if (GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &d)) r.bytes = d.nFileSizeLow;
    if (!r.ok) r.error = "can't write " + NarrowUtf8(path);
    return r;
}
std::string MachineInfo() {
    utsname u{};
    ::uname(&u);
    const char* desktop = std::getenv("XDG_CURRENT_DESKTOP");
    std::ostringstream out;
    out << "Ombra for Linux " << AppVersion() << "\nLinux " << u.release << " " << u.machine << "\nDesktop " << (desktop ? desktop : "?") << "\n";
    std::istringstream os(lin::ReadTextFile("/etc/os-release"));
    for (std::string line; std::getline(os, line);) if (line.starts_with("PRETTY_NAME=")) out << line.substr(12) << "\n";
    return out.str();
}
std::string BugReportUrl(const std::string&, const std::string&) { return "https://github.com/Zyrecx/ombra/issues/new"; }

}  // namespace ombra
