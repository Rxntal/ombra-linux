// The `ombra` command: `ombra run` is the engine, everything else talks to it. The commands, their output and
// their exit codes are the Windows version's (cli.cpp).
#include "linux/engine.h"
#include "linux/platform.h"
#include "linux/server.h"
#include "ombra/log.h"
#include "ombra/util.h"

#include <algorithm>
#include <cerrno>
#include <cmath>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <fcntl.h>
#include <initializer_list>
#include <map>
#include <optional>
#include <poll.h>
#include <set>
#include <string>
#include <sys/eventfd.h>
#include <sys/signalfd.h>
#include <sys/wait.h>
#include <unistd.h>
#include <vector>

namespace ombra::lin {
namespace {

constexpr int kExitOk = 0, kExitError = 1, kExitUsage = 2, kExitNotRunning = 3, kExitNotAllowed = 4, kExitReplayOff = 5,
              kExitNothingNew = 6;
constexpr int kAnswerMs = 15000;

const char kUsage[] =
    "Usage: ombra <command> [options]\n"
    "\n"
    "Commands:\n"
    "  clip [--before S] [--after S] [--title T] [--no-wait]\n"
    "        Save a clip from S seconds back (default: the whole buffer) to S seconds ahead\n"
    "        (default 0) and print each file's path. --no-wait prints the clip's id at once.\n"
    "  marker [LABEL] [--at -S] [--kind K] [--important]\n"
    "        Mark this moment, or S seconds ago, in every clip that covers it. K is one of\n"
    "        generic, kill, death, assist, win, loss, objective, highlight, round_start, round_end.\n"
    "  record start [--before S] [--title T]\n"
    "        Record until \"record stop\", starting S seconds back (default 0), and print the\n"
    "        recording's id. One recording at a time.\n"
    "  record stop [ID]\n"
    "        Stop the recording and print each file's path.\n"
    "  record toggle [--before S] [--title T]\n"
    "        Start, or stop the one that runs: for a single key.\n"
    "  screenshot\n"
    "        Save each recorded screen as a PNG and print the files' paths.\n"
    "  status\n"
    "        Whether Instant Replay is on and recording, the game, the buffer length.\n"
    "  replay on|off|toggle\n"
    "        Turn Instant Replay on or off.\n"
    "  watch [EVENT...]\n"
    "        Print what happens as it happens until Ombra exits: replay, buffering, game_start,\n"
    "        game_end, clip_saved, recording_started, recording_stopped, recording_recovered,\n"
    "        exiting (default: all of them).\n"
    "  monitors\n"
    "        The monitors by the names the capture.monitors setting takes.\n"
    "  start\n"
    "        Start Ombra in the background if it isn't running.\n"
    "  stop\n"
    "        Close Ombra and wait until it has.\n"
    "  run\n"
    "        Run the engine in this terminal (what a systemd service runs).\n"
    "\n"
    "Every command but start, stop and run also takes:\n"
    "  --json      Print Ombra's answer as one line of JSON.\n"
    "  --as NAME   The name to appear as (default \"Command line\").\n"
    "\n"
    "Exit codes: 0 ok, 1 error, 2 usage, 3 Ombra isn't running, 4 not allowed,\n"
    "5 Instant Replay is off, 6 nothing new to save.\n";

void Err(const std::string& text) { std::fprintf(stderr, "ombra: %s\n", text.c_str()); }
int  Usage(const std::string& text) {
    Err(text);
    Err("run \"ombra help\" for the commands");
    return kExitUsage;
}

std::string Str(const JsonValue& v, const char* key) {
    const JsonValue* f = v.Find(key);
    return f && f->type == JsonValue::Type::String ? f->str : std::string();
}
bool Flag(const JsonValue& v, const char* key) {
    const JsonValue* f = v.Find(key);
    return f && f->type == JsonValue::Type::Bool && f->b;
}
double Num(const JsonValue& v, const char* key) {
    const JsonValue* f = v.Find(key);
    return f && f->type == JsonValue::Type::Number ? f->num : 0;
}
const std::vector<JsonValue>& List(const JsonValue& v, const char* key) {
    static const std::vector<JsonValue> kNone;
    const JsonValue* f = v.Find(key);
    return f && f->type == JsonValue::Type::Array ? f->arr : kNone;
}

int ExitCode(const JsonValue& answer) {
    if (Flag(answer, "ok")) return kExitOk;
    const std::string e = Str(answer, "error");
    return e == "not_running" ? kExitNotRunning : e == "not_allowed" ? kExitNotAllowed : e == "replay_off" ? kExitReplayOff
           : e == "nothing_new" ? kExitNothingNew : kExitError;
}

struct Args {
    std::vector<std::string>           positional;
    std::map<std::string, std::string> values;
    std::set<std::string>              flags;
    std::string                        problem;
    bool Has(const char* f) const { return flags.count(f) != 0; }
};

Args Parse(int argc, char** argv, std::initializer_list<const char*> with_value, std::initializer_list<const char*> alone) {
    const auto in = [](const std::string& name, std::initializer_list<const char*> list) {
        return std::any_of(list.begin(), list.end(), [&](const char* i) { return name == i; });
    };
    Args a;
    bool options = true;
    for (int i = 2; i < argc; ++i) {
        const std::string arg = argv[i];
        if (options && arg == "--") {
            options = false;
        } else if (!options || arg.size() < 2 || arg[0] != '-') {
            a.positional.push_back(arg);
        } else {
            const size_t      eq   = arg.find('=');
            const std::string name = arg.substr(0, eq);
            if (in(name, with_value) || name == "--as") {
                if (eq != std::string::npos) a.values[name] = arg.substr(eq + 1);
                else if (i + 1 < argc) a.values[name] = argv[++i];
                else a.problem = name + " needs a value";
            } else if ((in(name, alone) || name == "--json") && eq == std::string::npos) {
                a.flags.insert(name);
            } else {
                a.problem = "unknown option " + arg + " for " + argv[1];
            }
        }
    }
    if (const auto as = a.values.find("--as"); as != a.values.end() && (as->second.empty() || as->second.size() > 64))
        a.problem = "--as needs a name of 1-64 bytes";
    return a;
}

std::optional<double> Seconds(const std::string& text) {
    char*        end = nullptr;
    const double v   = std::strtod(text.c_str(), &end);
    if (text.empty() || *end || !std::isfinite(v)) return std::nullopt;
    return v;
}

JsonValue Request(const char* type) {
    JsonValue v = JsonValue::MakeObject();
    v.Set("type", JsonValue::MakeStr(type));
    return v;
}

int Failure(bool json, const JsonValue& answer) {
    if (json) std::printf("%s\n", WriteJsonCompactAscii(answer).c_str());
    else Err(Str(answer, "message").empty() ? Str(answer, "error") : Str(answer, "message"));
    return ExitCode(answer);
}
int Failure(bool json, const char* type, const char* error, const char* message) {
    JsonValue v = Request(type);
    v.Set("ok", JsonValue::MakeBool(false));
    v.Set("error", JsonValue::MakeStr(error));
    v.Set("message", JsonValue::MakeStr(message));
    return Failure(json, v);
}

int Connect(const Args& a, const char* type, Client& client) {
    const auto as = a.values.find("--as");
    switch (client.Open(GetPaths().socket, as == a.values.end() ? "Command line" : as->second)) {
        case Client::Opened::kOk: return kExitOk;
        case Client::Opened::kNotRunning:
            return Failure(a.Has("--json"), type, "not_running", "Ombra isn't running (start it with \"ombra start\")");
        default: return Failure(a.Has("--json"), type, "no_answer", "Ombra didn't answer");
    }
}

// Asks and prints a failure or, with --json, the answer. `answer` is set, and nothing printed, on a success without --json.
int Ask(const Args& a, JsonValue req, int timeout_ms, std::optional<JsonValue>& answer) {
    const std::string type = Str(req, "type");
    Client            client;
    if (const int code = Connect(a, type.c_str(), client); code != kExitOk) return code;
    JsonValue got;
    if (!client.Ask(std::move(req), got, timeout_ms)) return Failure(a.Has("--json"), type.c_str(), "no_answer", "Ombra didn't answer");
    got.obj.erase(std::remove_if(got.obj.begin(), got.obj.end(), [](const auto& kv) { return kv.first == "id"; }), got.obj.end());
    if (!Flag(got, "ok") && !a.Has("--json")) {
        // What did save is still told.
        for (const JsonValue& m : List(got, "monitors"))
            if (const std::string path = Str(m, "path"); !path.empty()) std::printf("%s\n", path.c_str());
        return Failure(false, got);
    }
    if (a.Has("--json")) std::printf("%s\n", WriteJsonCompactAscii(got).c_str());
    else answer = got;
    return ExitCode(got);
}

bool SetSeconds(const Args& a, const char* option, JsonValue& req, bool past, std::string& problem) {
    const auto it = a.values.find(option);
    if (it == a.values.end()) return true;
    const auto s = Seconds(it->second);
    if (!s || (past ? *s > 0 : *s < 0)) {
        problem = std::string(option) + (past ? " is seconds before now: 0 or less, like --at -3" : " is seconds: a number, 0 or more");
        return false;
    }
    req.Set(option + 2, JsonValue::MakeNum(*s));
    return true;
}
void SetText(const Args& a, const char* option, JsonValue& req) {
    if (const auto it = a.values.find(option); it != a.values.end()) req.Set(option + 2, JsonValue::MakeStr(it->second));
}

int RunClip(int argc, char** argv) {
    const Args a = Parse(argc, argv, {"--before", "--after", "--title"}, {"--no-wait"});
    if (!a.problem.empty()) return Usage(a.problem);
    if (!a.positional.empty()) return Usage("clip takes no arguments, only options");
    JsonValue   req = Request("clip");
    std::string problem;
    if (!SetSeconds(a, "--before", req, false, problem) || !SetSeconds(a, "--after", req, false, problem)) return Usage(problem);
    SetText(a, "--title", req);
    const bool wait = !a.Has("--no-wait");
    req.Set("wait", JsonValue::MakeBool(wait));
    const int timeout = kAnswerMs + (wait ? static_cast<int>(std::min(Num(req, "after"), 120.0) * 1000) + 120000 : 0);
    std::optional<JsonValue> answer;
    const int code = Ask(a, std::move(req), timeout, answer);
    if (!answer) return code;
    if (!wait) std::printf("%.0f\n", Num(*answer, "clip"));
    for (const JsonValue& m : List(*answer, "monitors"))
        if (const std::string path = Str(m, "path"); !path.empty()) std::printf("%s\n", path.c_str());
    return code;
}

int RunMarker(int argc, char** argv) {
    const Args a = Parse(argc, argv, {"--at", "--kind"}, {"--important"});
    if (!a.problem.empty()) return Usage(a.problem);
    if (a.positional.size() > 1) return Usage("marker takes one label; put a label with spaces in quotes");
    JsonValue   req = Request("marker");
    std::string problem;
    if (!SetSeconds(a, "--at", req, true, problem)) return Usage(problem);
    if (!a.positional.empty()) req.Set("label", JsonValue::MakeStr(a.positional[0]));
    SetText(a, "--kind", req);
    if (a.Has("--important")) req.Set("important", JsonValue::MakeBool(true));
    std::optional<JsonValue> answer;
    return Ask(a, std::move(req), kAnswerMs, answer);
}

bool RecordingNow(const Args& a, int& code) {
    Client client;
    code = Connect(a, "record_start", client);
    JsonValue status;
    return code == kExitOk && client.Ask(Request("status"), status, kAnswerMs) && !List(status, "recordings").empty();
}

int RunRecord(int argc, char** argv) {
    const Args a = Parse(argc, argv, {"--before", "--title"}, {});
    if (!a.problem.empty()) return Usage(a.problem);
    std::string action = a.positional.empty() ? "" : a.positional[0];
    if (action == "toggle") {
        int        code    = kExitOk;
        const bool running = RecordingNow(a, code);
        if (code != kExitOk) return code;
        action = running ? "stop" : "start";
    } else if (action == "stop" && !a.values.empty() && (a.values.count("--before") || a.values.count("--title"))) {
        return Usage("--before and --title are for record start");
    }
    std::optional<JsonValue> answer;
    if (action == "start") {
        if (a.positional.size() != 1) return Usage("record start takes no arguments, only options");
        JsonValue   req = Request("record_start");
        std::string problem;
        if (!SetSeconds(a, "--before", req, false, problem)) return Usage(problem);
        SetText(a, "--title", req);
        const int code = Ask(a, std::move(req), 30000, answer);
        if (answer) std::printf("%.0f\n", Num(*answer, "recording"));
        return code;
    }
    if (action != "stop") return Usage("record takes start, stop or toggle");
    if (a.positional.size() > 2) return Usage("record stop takes at most one recording id");
    JsonValue req = Request("record_stop");
    if (a.positional.size() == 2) {
        const auto id = Seconds(a.positional[1]);
        if (!id || *id < 1 || *id != std::floor(*id)) return Usage("a recording id is a whole number, 1 or more, as record start printed it");
        req.Set("recording", JsonValue::MakeNum(*id));
    }
    const int code = Ask(a, std::move(req), 300000, answer);
    if (!answer) return code;
    for (const JsonValue& path : List(*answer, "paths")) std::printf("%s\n", path.str.c_str());
    if (Str(*answer, "end") == "disk_low") Err("the recording stopped early: the disk is nearly full");
    if (Str(*answer, "end") == "write_failed") Err("the recording stopped early: a write failed (see Ombra's log)");
    return code;
}

int RunStatus(int argc, char** argv) {
    const Args a = Parse(argc, argv, {}, {});
    if (!a.problem.empty()) return Usage(a.problem);
    if (!a.positional.empty()) return Usage("status takes no arguments");
    std::optional<JsonValue> answer;
    const int                code = Ask(a, Request("status"), kAnswerMs, answer);
    if (!answer) return code;
    std::printf("Instant Replay  %s\n", Flag(*answer, "replay") ? "on" : "off");
    std::printf("Recording       %s\n", Flag(*answer, "buffering") ? "yes" : "no");
    if (const std::string game = Str(*answer, "game"); !game.empty()) std::printf("Game            %s\n", game.c_str());
    std::printf("Buffer          %.0f s\n", Num(*answer, "buffer_seconds"));
    for (const JsonValue& s : List(*answer, "screens")) {
        const std::string problem = Str(s, "problem");
        if (!problem.empty()) {
            std::printf("Screen          %s: %s\n", Str(s, "monitor").c_str(), problem.c_str());
            continue;
        }
        std::printf("Screen          %s, %.0fx%.0f at %.0f fps, %s, %.0f s held (%.0f MB)\n", Str(s, "monitor").c_str(),
                    Num(s, "width"), Num(s, "height"), Num(s, "fps"), Str(s, "encoder").c_str(), Num(s, "held_seconds"), Num(s, "held_mb"));
        if (Num(s, "dropped") > 0) std::printf("                %.0f of %.0f frames dropped\n", Num(s, "dropped"), Num(s, "frames") + Num(s, "dropped"));
    }
    std::string sound;
    for (const JsonValue& t : List(*answer, "audio_tracks")) sound += (sound.empty() ? "" : ", ") + t.str;
    std::printf("Sound           %s\n", sound.empty() ? "none" : sound.c_str());
    for (const JsonValue& r : List(*answer, "recordings"))
        std::printf("Recording %.0f     %.0f s so far\n", Num(r, "recording"), Num(r, "seconds"));
    for (const JsonValue& r : List(*answer, "recovered"))
        for (const JsonValue& p : List(r, "paths")) std::printf("Recovered       %s\n", p.str.c_str());
    return code;
}

int RunReplay(int argc, char** argv) {
    const Args a = Parse(argc, argv, {}, {});
    if (!a.problem.empty()) return Usage(a.problem);
    const std::string to = a.positional.size() == 1 ? a.positional[0] : "";
    if (to != "on" && to != "off" && to != "toggle") return Usage("replay takes on, off or toggle");
    bool on = to == "on";
    if (to == "toggle") {
        Client client;
        if (const int code = Connect(a, "replay", client); code != kExitOk) return code;
        JsonValue status;
        if (!client.Ask(Request("status"), status, kAnswerMs)) return Failure(a.Has("--json"), "replay", "no_answer", "Ombra didn't answer");
        on = !Flag(status, "replay");
    }
    JsonValue req = Request("replay");
    req.Set("replay", JsonValue::MakeBool(on));
    std::optional<JsonValue> answer;
    return Ask(a, std::move(req), kAnswerMs, answer);
}

int RunScreenshot(int argc, char** argv) {
    const Args a = Parse(argc, argv, {}, {});
    if (!a.problem.empty()) return Usage(a.problem);
    if (!a.positional.empty()) return Usage("screenshot takes no arguments");
    std::optional<JsonValue> answer;
    const int                code = Ask(a, Request("screenshot"), kAnswerMs, answer);
    if (answer)
        for (const JsonValue& path : List(*answer, "paths")) std::printf("%s\n", path.str.c_str());
    return code;
}

int RunMonitors(int argc, char** argv) {
    const Args a = Parse(argc, argv, {}, {});
    if (!a.problem.empty()) return Usage(a.problem);
    for (const lin::Monitor& m : ListMonitors())
        std::printf("%-10s %dx%d at %.0f Hz  %s\n", m.name.c_str(), m.width, m.height, m.hz, m.description.c_str());
    return kExitOk;
}

std::string Describe(const JsonValue& e) {
    char              stamp[16];
    const std::time_t now = std::time(nullptr);
    tm                local{};
    localtime_r(&now, &local);
    std::strftime(stamp, sizeof(stamp), "%H:%M:%S  ", &local);
    const std::string name = Str(e, "event");
    std::string       text = stamp;
    if (name == "replay") return text + "Instant Replay " + (Flag(e, "replay") ? "on" : "off");
    if (name == "buffering") return text + (Flag(e, "buffering") ? "Recording" : "Not recording");
    if (name == "game_start") return text + "Game started: " + Str(e, "game");
    if (name == "game_end") return text + "Game ended: " + Str(e, "game");
    if (name == "exiting") return text + "Ombra is exiting";
    text += name == "clip_saved" ? "Clip saved" : name == "recording_started" ? "Recording started"
            : name == "recording_stopped" ? "Recording stopped" : name == "recording_recovered" ? "Recording recovered" : name;
    if (e.Find("seconds")) {
        char length[32];
        std::snprintf(length, sizeof(length), " (%.1f s)", Num(e, "seconds"));
        text += length;
    }
    for (const JsonValue& p : List(e, "paths")) text += "\n          " + p.str;
    return text;
}

int RunWatch(int argc, char** argv) {
    const Args a = Parse(argc, argv, {}, {});
    if (!a.problem.empty()) return Usage(a.problem);
    JsonValue req = Request("subscribe");
    const bool show_exit = a.positional.empty() || std::count(a.positional.begin(), a.positional.end(), "exiting");
    if (!a.positional.empty()) {
        JsonValue names = JsonValue::MakeArray();
        names.arr.push_back(JsonValue::MakeStr("exiting"));
        for (const std::string& n : a.positional)
            if (n != "exiting") names.arr.push_back(JsonValue::MakeStr(n));
        req.Set("events", std::move(names));
    }
    Client client;
    if (const int code = Connect(a, "watch", client); code != kExitOk) return code;
    JsonValue answer;
    if (!client.Ask(std::move(req), answer, kAnswerMs)) return Failure(a.Has("--json"), "watch", "no_answer", "Ombra didn't answer");
    for (const std::string& n : a.positional) {
        const auto& known = List(answer, "events");
        if (std::none_of(known.begin(), known.end(), [&](const JsonValue& k) { return k.str == n; })) return Usage("unknown event " + n);
    }
    for (JsonValue e; client.Read(e, -1);) {
        if (Str(e, "type") != "event") continue;
        const bool exiting = Str(e, "event") == "exiting";
        if (!exiting || show_exit) std::printf("%s\n", a.Has("--json") ? WriteJsonCompactAscii(e).c_str() : Describe(e).c_str());
        std::fflush(stdout);
        if (exiting) return kExitOk;
    }
    return Failure(a.Has("--json"), "watch", "disconnected", "lost the connection to Ombra");
}

bool Answers() {
    Client client;
    return client.Open(GetPaths().socket, "Command line") == Client::Opened::kOk;
}

int RunStart(int argc) {
    if (argc > 2) return Usage("start takes no options");
    if (Answers()) return kExitOk;
    char          self[4096];
    const ssize_t n = ::readlink("/proc/self/exe", self, sizeof(self) - 1);
    if (n <= 0) return Failure(false, "start", "failed", "can't find Ombra's own program");
    self[n] = '\0';
    const pid_t pid = ::fork();
    if (pid == 0) {
        // Its own session and no terminal: closing the shell leaves it running.
        ::setsid();
        const int null = ::open("/dev/null", O_RDWR);
        for (int fd = 0; fd < 3; ++fd) ::dup2(null, fd);
        if (null > 2) ::close(null);
        ::execl(self, self, "run", static_cast<char*>(nullptr));
        ::_exit(127);
    }
    if (pid < 0) return Failure(false, "start", "failed", "can't start Ombra");
    for (int i = 0; i < 300; ++i) {
        if (Answers()) return kExitOk;
        int status = 0;
        if (::waitpid(pid, &status, WNOHANG) == pid)
            return Answers() ? kExitOk : Failure(false, "start", "failed", ("Ombra stopped as it started; see " + GetPaths().state_dir + "/ombra.log").c_str());
        SleepUntil(QpcNow() + kSecond / 10);
    }
    return Failure(false, "start", "failed", "Ombra started but didn't answer within 30 s");
}

int RunStop(int argc) {
    if (argc > 2) return Usage("stop takes no options");
    Client client;
    if (client.Open(GetPaths().socket, "Command line") == Client::Opened::kNotRunning) return kExitOk;
    JsonValue answer;
    client.Ask(Request("exit"), answer, kAnswerMs);
    // The lock is the last thing the engine lets go of.
    for (int i = 0; i < 300; ++i) {
        bool taken = false;
        if (auto mine = Server::Listen(GetPaths().socket, taken)) return kExitOk;
        if (!taken) return kExitError;
        SleepUntil(QpcNow() + kSecond / 10);
    }
    return Failure(false, "exit", "failed", "Ombra is still closing after 30 s");
}

int RunEngine() {
    // Taken as a file descriptor, before any thread starts, so every thread inherits the block.
    sigset_t signals;
    sigemptyset(&signals);
    for (const int s : {SIGINT, SIGTERM, SIGHUP}) sigaddset(&signals, s);
    pthread_sigmask(SIG_BLOCK, &signals, nullptr);
    std::signal(SIGPIPE, SIG_IGN);
    const int signal_fd = ::signalfd(-1, &signals, SFD_CLOEXEC);
    const int exit_fd   = ::eventfd(0, EFD_CLOEXEC);

    Log::Init();
    Log::SetThreadName("main");
    bool taken = false;
    std::unique_ptr<Server> server = Server::Listen(GetPaths().socket, taken);
    if (!server) {
        if (taken) Err("Ombra is already running");
        return kExitError;
    }
    Log::Info("Ombra for Linux %s", OMBRA_LINUX_VERSION);
    {
        Engine engine(LoadSettings(), [&](const std::string& event, JsonValue fields) { server->Broadcast(event, std::move(fields)); });
        server->Serve([&](const std::string& type, const JsonValue& req, const std::string& app, bool overlay) {
                          return overlay ? engine.HandleOverlay(type, req) : engine.Handle(type, req, app);
                      },
                      [&] {
                          const uint64_t one = 1;
                          [[maybe_unused]] const ssize_t n = ::write(exit_fd, &one, sizeof(one));
                      });
        pollfd fds[2] = {{signal_fd, POLLIN, 0}, {exit_fd, POLLIN, 0}};
        while (::poll(fds, 2, -1) < 0 && errno == EINTR) {}
        Log::Info("exiting");
        engine.Handle("record_stop", JsonValue::MakeObject(), "");  // while its events can still be heard
        server->Broadcast("exiting", JsonValue::MakeObject());
        server->Close();
    }
    server.reset();
    ::close(signal_fd);
    ::close(exit_fd);
    return kExitOk;
}

}  // namespace

int Main(int argc, char** argv) {
    const std::string command = argc > 1 ? argv[1] : "";
    if (command.empty()) {
        std::fputs(kUsage, stderr);
        return kExitUsage;
    }
    if (command == "help" || command == "--help" || command == "-h") {
        std::fputs(kUsage, stdout);
        return kExitOk;
    }
    if (command == "--version") {
        std::printf("%s\n", OMBRA_LINUX_VERSION);
        return kExitOk;
    }
    if (command == "clip") return RunClip(argc, argv);
    if (command == "marker") return RunMarker(argc, argv);
    if (command == "record") return RunRecord(argc, argv);
    if (command == "status") return RunStatus(argc, argv);
    if (command == "replay") return RunReplay(argc, argv);
    if (command == "watch") return RunWatch(argc, argv);
    if (command == "export") {
        // The overlay's trims. ombra-ui has the decoder and the trash; its descriptors go along.
        const std::string ui = SiblingProgram("ombra-ui");
        std::string       word = "--export";
        argv[1] = word.data();
        if (!ui.empty()) ::execv(ui.c_str(), argv);
        std::printf("error ombra-ui is missing\n");
        return kExitError;
    }
    if (command == "screenshot") return RunScreenshot(argc, argv);
    if (command == "monitors") return RunMonitors(argc, argv);
    if (command == "start") return RunStart(argc);
    if (command == "stop") return RunStop(argc);
    if (command == "run") return RunEngine();
    return Usage("unknown command " + command);
}

}  // namespace ombra::lin

int main(int argc, char** argv) { return ombra::lin::Main(argc, argv); }
