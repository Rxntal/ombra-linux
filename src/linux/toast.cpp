#include "linux/toast.h"

#include "linux/desktop.h"
#include "linux/platform.h"
#include "ombra/log.h"
#include "ombra/notice_log.h"
#include "ombra/save_toast.h"
#include "ombra/toast_events.h"
#include "ombra/util.h"

#include <cstdlib>
#include <ctime>
#include <spawn.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>
#include <vector>

extern char** environ;

namespace ombra::lin {
namespace {

// What the desktop's own notification says, when there is no popup.
const char* Words(const std::string& event) {
    static const std::pair<const char*, const char*> kWords[] = {
        {"save_ok", "Clip saved"}, {"save_nothing_new", "Nothing new to save"}, {"save_failed", "Clip not saved"},
        {"record_started", "Recording started"}, {"record_saved", "Recording saved"}, {"record_disk_low", "Recording saved: the disk is nearly full"},
        {"record_write_failed", "Recording cut short"}, {"record_recovered", "Recording recovered"}, {"buffer_on", "Buffer on"},
        {"buffer_off", "Buffer off"}, {"bookmark_added", "Bookmark added"}, {"bookmark_nothing", "Nothing to mark"},
        {"bookmark_full", "Bookmark not added"}, {"shot_saved", "Screenshot saved"}, {"shot_failed", "Screenshot not saved"}};
    for (const auto& [name, words] : kWords)
        if (event == name) return words;
    return "Ombra";
}

}  // namespace

void NotifyEvent(const std::string& event, const std::string& detail) {
    Notify(Words(event), detail, ToastRowFor(WideFromUtf8(event)) == ToastRow::kProblems);
}

void ShowToast(const Config& config, const std::string& event, double seconds, const std::string& game, int files) {
    const std::wstring wide = WideFromUtf8(event);
    if (ToastRowFor(wide) == ToastRow::kProblems) {
        NoticeParams p;
        p.game    = WideFromUtf8(game);
        p.seconds = seconds;
        p.count   = static_cast<uint32_t>(files);
        RecordNotice(wide, p, std::time(nullptr));
    }
    // A test engine's events are nobody's.
    const char* home = std::getenv("OMBRA_HOME");
    if (home && *home && !std::getenv("OMBRA_TOASTS")) return;
    const bool popup = ToastPopupOn(config, wide), sound = ToastSoundOn(config, wide);
    if (!popup && !sound) return;
    const std::string program = SiblingProgram("ombra-ui");
    if (program.empty()) {
        if (popup) NotifyEvent(event, game);
        return;
    }

    const int fd = ::memfd_create("ombra-toast", MFD_CLOEXEC);
    if (fd < 0) return;
    SaveToastInfo info;
    info.clips   = static_cast<uint32_t>(files);
    info.seconds = static_cast<float>(seconds);
    SetToastGame(info, WideFromUtf8(game));
    if (::write(fd, &info, sizeof(info)) != static_cast<ssize_t>(sizeof(info))) {
        ::close(fd);
        return;
    }
    std::vector<const char*> argv = {program.c_str(), "--toast", event.c_str(), "--info", "3"};
    if (!popup) argv.push_back("--sound-only");
    argv.push_back(nullptr);
    posix_spawn_file_actions_t actions;
    posix_spawn_file_actions_init(&actions);
    posix_spawn_file_actions_adddup2(&actions, fd, 3);  // the copy survives the exec; fd itself must not be 3
    // The engine blocks the signals it waits for; the popup shouldn't.
    posix_spawnattr_t attributes;
    posix_spawnattr_init(&attributes);
    sigset_t none;
    sigemptyset(&none);
    posix_spawnattr_setsigmask(&attributes, &none);
    posix_spawnattr_setflags(&attributes, POSIX_SPAWN_SETSIGMASK);
    pid_t     pid = 0;
    const int e   = ::posix_spawn(&pid, program.c_str(), &actions, &attributes, const_cast<char**>(argv.data()), environ);
    posix_spawnattr_destroy(&attributes);
    posix_spawn_file_actions_destroy(&actions);
    ::close(fd);
    if (e != 0) {
        Log::Warn("toast: can't start %s", program.c_str());
        return;
    }
    std::thread([pid] { ::waitpid(pid, nullptr, 0); }).detach();
}

}  // namespace ombra::lin
