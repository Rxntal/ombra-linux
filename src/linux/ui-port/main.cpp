// ombra-ui on Linux: the Windows overlay (src/ombra-ui, unchanged) over the Linux window host.
//   ombra-ui [--toggle] [home|settings|clips|setup]   opens it, or with --toggle closes the open one
//   ombra-ui --drive ...                               src/ombra-ui/driver.cpp: headless, for checking the screens
#include "ombra-ui/audio_levels.h"
#include "ombra-ui/driver.h"
#include "ombra-ui/overlay_window.h"
#include "ombra-ui/pipe_client.h"
#include "ombra-ui/screens.h"
#include "export.h"
#include "ombra-ui/setup_screen.h"
#include "ombra-ui/toast_window.h"

#include "linux/platform.h"
#include "linux/toast.h"
#include "ombra/config.h"
#include "ombra/i18n.h"
#include "ombra/log.h"
#include "ombra/paths.h"
#include "ombra/util.h"

#include <glib-unix.h>
#include <gtk/gtk.h>

#include <csignal>
#include <filesystem>
#include <fcntl.h>
#include <sys/file.h>
#include <unistd.h>

HANDLE MappingFromFd(int fd);  // compat/win32.cpp
void   FrontFromDesktop();      // winhost.cpp
bool   HaveLayerShell();

using namespace ombra_ui;

namespace {

// The open overlay holds this file locked, with its process id in it.
int OpenLock() {
    const std::string socket = ombra::lin::GetPaths().socket;
    return ::open((socket.substr(0, socket.rfind('/')) + "/ombra-ui.lock").c_str(), O_RDWR | O_CREAT | O_CLOEXEC, 0600);
}

bool Connect(PipeClient& client) {
    std::string refused;
    if (client.Connect(300) && client.Hello(3000, &refused)) return true;
    client.Close();
    if (!refused.empty()) return false;
    wchar_t self[4096];
    GetModuleFileNameW(nullptr, self, 4096);
    std::string engine = (std::filesystem::path(self).parent_path() / "ombra").string();
    if (!std::filesystem::exists(engine)) engine = "ombra";
    const char* argv[] = {engine.c_str(), "start", nullptr};
    int         status = -1;
    if (!g_spawn_sync(nullptr, const_cast<char**>(argv), nullptr, static_cast<GSpawnFlags>(G_SPAWN_SEARCH_PATH | G_SPAWN_STDOUT_TO_DEV_NULL), nullptr, nullptr, nullptr, nullptr, &status, nullptr) || status != 0)
        return false;
    return client.Connect(10000) && client.Hello(5000);
}

void SayItCantStart() {
    const std::string log = ombra::lin::GetPaths().state_dir + "/ombra.log";
    ombra::Log::Error("ombra-ui: no engine to talk to");
    if (!gtk_init_check()) return;
    GtkAlertDialog* d = gtk_alert_dialog_new("Ombra couldn't start");
    gtk_alert_dialog_set_detail(d, ("What went wrong is in " + log).c_str());
    bool done = false;
    gtk_alert_dialog_choose(d, nullptr, nullptr, [](GObject*, GAsyncResult*, gpointer p) { *static_cast<bool*>(p) = true; }, &done);
    while (!done) g_main_context_iteration(nullptr, TRUE);
}

int Open(bool toggle, const std::string& page) {
    const int lock = OpenLock();
    if (lock >= 0 && ::flock(lock, LOCK_EX | LOCK_NB) != 0) {  // one is open
        char pid[32] = {};
        if (toggle && ::pread(lock, pid, sizeof(pid) - 1, 0) > 0 && std::atoi(pid) > 1) ::kill(std::atoi(pid), SIGTERM);
        return 0;
    }
    if (lock >= 0) {
        const std::string pid = std::to_string(::getpid());
        if (::ftruncate(lock, 0) != 0 || ::pwrite(lock, pid.data(), pid.size(), 0) < 0) ombra::Log::Warn("ombra-ui: can't write its lock");
    }
    if (!gtk_init_check()) {
        std::fprintf(stderr, "ombra-ui: no display\n");
        return 1;
    }
    PipeClient client;
    if (!Connect(client)) {
        SayItCantStart();
        return 1;
    }
    // The previews show the desktop as it is before the overlay covers it.
    ombra::JsonValue look = ombra::JsonValue::MakeObject();
    look.Set("type", ombra::JsonValue::MakeStr("take_previews"));
    client.Request(look, 1500);

    OverlayHost  overlay;
    static OverlayHost* open = &overlay;
    const auto close = [](gpointer) -> gboolean {
        if (HWND h = open->OwnerWindow()) PostMessageW(h, WM_CLOSE, 0, 0);
        return G_SOURCE_CONTINUE;
    };
    g_unix_signal_add(SIGTERM, close, nullptr);
    g_unix_signal_add(SIGINT, close, nullptr);
    const bool first_run = !ombra::Instance().isolated && !FirstRunComplete();
    const ActiveScreen first = first_run || page == "setup" ? ActiveScreen::Setup
                               : page == "settings"         ? ActiveScreen::Settings
                               : page == "clips"            ? ActiveScreen::Clips
                                                            : ActiveScreen::Home;
    if (overlay.Show(&client, first)) {
        if (first_run) NoteFirstRunShown();
        overlay.RunModalLoop();
    }
    client.Close();
    return 0;
}

}  // namespace

int main(int argc, char** argv) {
    std::setlocale(LC_CTYPE, "C.UTF-8");  // the wide printf's; numbers keep their point
    const std::string first = argc > 1 ? argv[1] : "";
    std::vector<std::wstring> words;
    for (int i = 0; i < argc; ++i) words.push_back(ombra::WideFromUtf8(argv[i]));
    std::vector<wchar_t*> wide;
    for (std::wstring& w : words) wide.push_back(w.data());

    int result = 0;
    if (first == "--drive") {
        std::string home = ombra::NarrowUtf8(DriveHomeDir());
        std::replace(home.begin(), home.end(), '\\', '/');
        std::filesystem::create_directories(home);
        ::setenv("OMBRA_HOME", home.c_str(), 1);
        SetSystemThemeLightProbe([] { return false; });
        ombra::Log::SetEcho(false);
        ombra::Log::Init();
        ombra::SetUiLanguage(ombra::LoadConfig().config.ui_language);
        result = RunDrive(argc, wide.data());
    } else if (first == "--export") {
        ombra::Log::SetEcho(false);
        ombra::Log::Init();
        ombra::Log::SetThreadName("export");
        result = RunExport(argc, argv);
    } else if (first == "--toast" && argc > 2) {
        // --toast EVENT [--info FD] [--sound-only]: a popup, started by the engine (linux/toast.cpp).
        ombra::Log::SetEcho(false);
        ombra::Log::Init();
        ombra::Log::SetThreadName("toast");
        ombra::SetUiLanguage(ombra::LoadConfig().config.ui_language);
        HANDLE info = nullptr;
        bool   sound_only = false;
        for (int i = 3; i < argc; ++i) {
            if (std::string(argv[i]) == "--info" && i + 1 < argc) info = MappingFromFd(std::atoi(argv[++i]));
            else if (std::string(argv[i]) == "--sound-only") sound_only = true;
        }
        if (!sound_only && !HaveLayerShell()) {
            // GNOME lets no program put a popup over the others: its own notifications say it.
            ombra::lin::NotifyEvent(argv[2], "");
            sound_only = true;
        }
        FrontFromDesktop();
        // The saved clip's card (its length, its game) is the end of the one shown while a save runs: a save
        // that is over by now.
        std::vector<HANDLE> waits;
        if (words[2] == L"save_ok" && info && !sound_only)
            for (int i = 0; i < 6; ++i) waits.push_back(CreateEventW(nullptr, TRUE, i == 0, nullptr));
        result = RunToast(waits.empty() ? words[2] : L"save", waits, info, sound_only);
    } else {
        SetLevelReaderFactory(MakeWasapiLevelReader);
        ombra::Log::SetEcho(false);
        ombra::Log::Init();
        ombra::Log::SetThreadName("overlay");
        ombra::SetUiLanguage(ombra::LoadConfig().config.ui_language);
        bool        toggle = false;
        std::string page;
        for (int i = 1; i < argc; ++i) {
            const std::string a = argv[i];
            if (a == "--toggle") toggle = true;
            else page = a;
        }
        result = Open(toggle, page);
    }
    std::fflush(nullptr);
    std::_Exit(result);  // work off the main thread may still run
}
