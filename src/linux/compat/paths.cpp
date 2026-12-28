// paths.h's and last_resort.h's answers on Linux: the folders of linux/platform.h.
#include "ombra/paths.h"

#include "linux/platform.h"
#include "ombra/last_resort.h"
#include "ombra/util.h"

#include <cstdlib>
#include <windows.h>

namespace ombra {

const InstancePaths& Instance() {
    static const InstancePaths instance = [] {
        const lin::Paths& p = lin::GetPaths();
        InstancePaths     i;
        i.config_dir     = WideFromUtf8(p.config_file.substr(0, p.config_file.rfind('/')));
        i.data_dir       = WideFromUtf8(p.state_dir);
        i.pipe_name      = WideFromUtf8(p.socket);
        const char* home = std::getenv("OMBRA_HOME");
        i.isolated       = home && *home;
        i.instance_mutex = L"ombra" + (i.isolated ? L"-" + std::to_wstring(std::hash<std::string>{}(home)) : std::wstring());
        return i;
    }();
    return instance;
}
std::wstring SetupCompletedPath() { return Instance().config_dir + L"/setup_completed"; }
bool SetupCompleted() { return GetFileAttributesW(SetupCompletedPath().c_str()) != INVALID_FILE_ATTRIBUTES; }
bool FirstRunDone() { return GetFileAttributesW((Instance().config_dir + L"/first_run_done").c_str()) != INVALID_FILE_ATTRIBUTES; }
std::wstring FallbackClipsDir() { return WideFromUtf8(lin::GetPaths().videos_dir); }
std::wstring ThumbsDir() { return WideFromUtf8(lin::GetPaths().cache_dir + "/thumbs"); }
std::wstring MonitorThumbPath(const std::string& device) {
    std::string name = device;
    for (char& c : name) if (c == '/' || c == '\\' || c == ':' || c == '.') c = '_';
    return ThumbsDir() + L"/mon_" + WideFromUtf8(name) + L".png";
}
std::wstring WindowThumbPath(uint64_t id) { return ThumbsDir() + L"/win_" + std::to_wstring(id) + L".png"; }

InstancePaths ResolveInstancePaths(const std::wstring&) {  // the user's own, whatever OMBRA_HOME says
    InstancePaths i;
    const char*   config = std::getenv("XDG_CONFIG_HOME");
    i.config_dir = WideFromUtf8(config && *config ? std::string(config) + "/ombra" : lin::ExpandHome("~/.config/ombra"));
    return i;
}

FolderRefusal RefusalFromName(const std::string& s) {
    return s == "full" ? FolderRefusal::kFull : s == "missing" ? FolderRefusal::kMissing : s == "read_only" ? FolderRefusal::kReadOnly : FolderRefusal::kBlocked;
}
const char* RefusalName(FolderRefusal r) {
    return r == FolderRefusal::kFull ? "full" : r == FolderRefusal::kMissing ? "missing" : r == FolderRefusal::kReadOnly ? "read_only" : "blocked";
}

}  // namespace ombra
