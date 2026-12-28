#include "linux/platform.h"

#include "ombra/crash.h"
#include "ombra/log.h"
#include "ombra/util.h"

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <sstream>
#include <unistd.h>

namespace fs = std::filesystem;

namespace ombra {

// wchar_t is a whole code point here. Bytes that aren't UTF-8 (a file name can hold any) are kept
// as lone surrogates 0xDC80-0xDCFF, so a path survives the round trip.
std::wstring WideFromUtf8(const std::string& s) {
    std::wstring out;
    out.reserve(s.size());
    for (size_t i = 0; i < s.size();) {
        const auto     c = static_cast<unsigned char>(s[i]);
        const int      n = c < 0x80 ? 1 : c >= 0xC2 && c < 0xE0 ? 2 : c >= 0xE0 && c < 0xF0 ? 3 : c >= 0xF0 && c < 0xF5 ? 4 : 0;
        uint32_t       v = n == 1 ? c : n == 2 ? c & 0x1F : n == 3 ? c & 0x0F : c & 0x07;
        bool           ok = n > 0 && i + static_cast<size_t>(n) <= s.size();
        for (int k = 1; ok && k < n; ++k) {
            const auto t = static_cast<unsigned char>(s[i + static_cast<size_t>(k)]);
            ok = (t & 0xC0) == 0x80;
            v = (v << 6) | (t & 0x3F);
        }
        ok = ok && !(n == 3 && v < 0x800) && !(n == 4 && (v < 0x10000 || v > 0x10FFFF)) && !(v >= 0xD800 && v < 0xE000);
        out.push_back(static_cast<wchar_t>(ok ? v : 0xDC00u + c));
        i += ok ? static_cast<size_t>(n) : 1;
    }
    return out;
}

std::string NarrowUtf8(const std::wstring& w) {
    std::string out;
    out.reserve(w.size());
    for (const wchar_t wc : w) {
        const auto v = static_cast<uint32_t>(wc);
        const auto put = [&](uint32_t b) { out.push_back(static_cast<char>(b)); };
        if (v < 0x80) put(v);
        else if (v >= 0xDC80 && v <= 0xDCFF) put(v - 0xDC00);
        else if (v < 0x800) { put(0xC0 | v >> 6); put(0x80 | (v & 0x3F)); }
        else if (v < 0x10000) { put(0xE0 | v >> 12); put(0x80 | (v >> 6 & 0x3F)); put(0x80 | (v & 0x3F)); }
        else { put(0xF0 | v >> 18); put(0x80 | (v >> 12 & 0x3F)); put(0x80 | (v >> 6 & 0x3F)); put(0x80 | (v & 0x3F)); }
    }
    return out;
}

int64_t QpcNow() {
    timespec t{};
    clock_gettime(CLOCK_MONOTONIC, &t);
    return int64_t{t.tv_sec} * 1'000'000'000 + t.tv_nsec;
}
int64_t QpcFrequency() { return 1'000'000'000; }

bool EnsureParentDir(const std::wstring& path, DWORD* error, std::wstring* failed_dir) {
    const fs::path dir = fs::path(NarrowUtf8(path)).parent_path();
    std::error_code ec;
    if (!dir.empty()) fs::create_directories(dir, ec);
    if (error) *error = static_cast<DWORD>(ec.value());
    if (failed_dir) *failed_dir = ec ? WideFromUtf8(dir.string()) : std::wstring();
    if (ec) Log::Error("can't create the folder \u00AB%s\u00BB: %s", dir.c_str(), ec.message().c_str());
    return !ec;
}

namespace crash {
void Fatal(const char* reason) {
    Log::Error("fatal: %s", reason);
    std::exit(kExitDie);
}
}  // namespace crash

// ---- the log: state_dir/ombra.log, and stderr -----------------------------------------------------

namespace {
constexpr long        kMaxLogBytes = 4 << 20;  // then it becomes ombra.log.1
std::mutex            g_log_mutex;
FILE*                 g_log = nullptr;
std::atomic<LogLevel> g_level{LogLevel::Info};
std::atomic<bool>     g_echo{true};
thread_local const char* t_thread = nullptr;

void Line(LogLevel level, const std::string& text) {
    if (level < g_level.load()) return;
    static constexpr const char* kNames[] = {"DEBUG", "INFO", "WARN", "ERROR"};
    timespec now{};
    clock_gettime(CLOCK_REALTIME, &now);
    tm local{};
    localtime_r(&now.tv_sec, &local);
    char head[96];
    std::snprintf(head, sizeof(head), "[%04d-%02d-%02d %02d:%02d:%02d.%03ld] [%s] [%s] ", local.tm_year + 1900,
                  local.tm_mon + 1, local.tm_mday, local.tm_hour, local.tm_min, local.tm_sec, now.tv_nsec / 1'000'000,
                  kNames[static_cast<int>(level)], t_thread ? t_thread : "-");
    std::lock_guard<std::mutex> lock(g_log_mutex);
    if (g_echo) std::fprintf(stderr, "%s%s\n", head, text.c_str());
    if (!g_log) return;
    std::fprintf(g_log, "%s%s\n", head, text.c_str());
    std::fflush(g_log);
}

std::string Format(const char* fmt, va_list args) {
    va_list copy;
    va_copy(copy, args);
    const int n = std::vsnprintf(nullptr, 0, fmt, copy);
    va_end(copy);
    std::string s(n > 0 ? static_cast<size_t>(n) : 0, '\0');
    if (n > 0) std::vsnprintf(s.data(), s.size() + 1, fmt, args);
    return s;
}
std::string FormatW(const wchar_t* fmt, va_list args) {
    wchar_t buf[2048];
    const int n = std::vswprintf(buf, 2048, fmt, args);
    return n >= 0 ? NarrowUtf8(std::wstring(buf, static_cast<size_t>(n))) : NarrowUtf8(fmt);
}
}  // namespace

std::wstring Log::Init() {
    std::lock_guard<std::mutex> lock(g_log_mutex);
    const std::string path = lin::GetPaths().state_dir + "/ombra.log";
    if (!g_log) {
        std::error_code ec;
        fs::create_directories(lin::GetPaths().state_dir, ec);
        if (const auto size = fs::file_size(path, ec); !ec && size > static_cast<uintmax_t>(kMaxLogBytes))
            fs::rename(path, path + ".1", ec);
        g_log = std::fopen(path.c_str(), "ae");
    }
    return g_log ? WideFromUtf8(path) : std::wstring();
}
void     Log::SetThreadName(const char* name) { t_thread = name; pthread_setname_np(pthread_self(), std::string(name).substr(0, 15).c_str()); }
void     Log::SetLevel(LogLevel level) { g_level = level; }
LogLevel Log::Level() { return g_level; }
void     Log::SetEcho(bool on) { g_echo = on; }

#define OMBRA_LOG_BODY(name, level, ch, format) \
    void Log::name(const ch* fmt, ...) {         \
        va_list args;                            \
        va_start(args, fmt);                     \
        Line(level, format(fmt, args));          \
        va_end(args);                            \
    }
OMBRA_LOG_BODY(Debug, LogLevel::Debug, char, Format)
OMBRA_LOG_BODY(Info, LogLevel::Info, char, Format)
OMBRA_LOG_BODY(Warn, LogLevel::Warn, char, Format)
OMBRA_LOG_BODY(Error, LogLevel::Error, char, Format)
OMBRA_LOG_BODY(DebugW, LogLevel::Debug, wchar_t, FormatW)
OMBRA_LOG_BODY(InfoW, LogLevel::Info, wchar_t, FormatW)
OMBRA_LOG_BODY(WarnW, LogLevel::Warn, wchar_t, FormatW)
OMBRA_LOG_BODY(ErrorW, LogLevel::Error, wchar_t, FormatW)
#undef OMBRA_LOG_BODY

}  // namespace ombra

namespace ombra::lin {
namespace {

std::string Env(const char* name) {
    const char* v = std::getenv(name);
    return v ? v : "";
}
std::string Home() { return Env("HOME").empty() ? "/tmp" : Env("HOME"); }

// XDG_VIDEOS_DIR from user-dirs.dirs, which names it in the user's language.
std::string VideosDir(const std::string& config_home) {
    std::istringstream in(ReadTextFile(config_home + "/user-dirs.dirs"));
    for (std::string line; std::getline(in, line);) {
        const std::string key = "XDG_VIDEOS_DIR=\"";
        if (line.rfind(key, 0) != 0 || line.back() != '"') continue;
        const std::string dir = ExpandHome(line.substr(key.size(), line.size() - key.size() - 1));
        if (dir != Home() && dir != Home() + "/") return dir;
    }
    return Home() + "/Videos";
}

Paths Resolve() {
    Paths p;
    if (const std::string home = Env("OMBRA_HOME"); !home.empty()) {
        const std::string root = fs::absolute(home).lexically_normal().string();
        p.config_file = root + "/config.json";
        p.state_dir   = root + "/state";
        p.cache_dir   = root + "/cache";
        p.socket      = root + "/ombra.sock";
        p.videos_dir  = root + "/clips";
        return p;
    }
    const auto xdg = [](const char* name, const char* fallback) {
        const std::string v = Env(name);
        return !v.empty() && v[0] == '/' ? v : Home() + fallback;
    };
    const std::string config = xdg("XDG_CONFIG_HOME", "/.config");
    p.config_file = config + "/ombra/config.json";
    p.state_dir   = xdg("XDG_STATE_HOME", "/.local/state") + "/ombra";
    p.cache_dir   = xdg("XDG_CACHE_HOME", "/.cache") + "/ombra";
    const std::string run = Env("XDG_RUNTIME_DIR");
    p.socket     = (run.empty() ? p.state_dir : run) + "/ombra.sock";
    p.videos_dir = VideosDir(config) + "/Ombra";
    return p;
}

}  // namespace

const Paths& GetPaths() {
    static const Paths paths = Resolve();
    return paths;
}

std::string ExpandHome(const std::string& path) {
    // The shared settings' default, %USERPROFILE%\\Videos\\Ombra, is the videos folder here.
    if (path.rfind("%USERPROFILE%", 0) == 0) return path.find("Videos") == 14 ? GetPaths().videos_dir : Home() + "/" + path.substr(std::min<size_t>(14, path.size()));
    if (path == "~" || path.rfind("~/", 0) == 0) return Home() + path.substr(1);
    if (path.rfind("$HOME", 0) == 0) return Home() + path.substr(5);
    return path;
}

std::string SiblingProgram(const char* name) {
    std::error_code   ec;
    const std::string path = (fs::read_symlink("/proc/self/exe", ec).parent_path() / name).string();
    return !ec && ::access(path.c_str(), X_OK) == 0 ? path : std::string();
}

std::string ReadTextFile(const std::string& path) {
    std::ifstream in(path, std::ios::binary);
    std::ostringstream out;
    out << in.rdbuf();
    return in ? out.str() : std::string();
}

bool WriteTextFile(const std::string& path, const std::string& text) {
    std::error_code ec;
    fs::create_directories(fs::path(path).parent_path(), ec);
    const std::string temp = path + ".tmp" + std::to_string(::getpid());
    {
        std::ofstream out(temp, std::ios::binary | std::ios::trunc);
        out << text;
        if (!out.flush()) {
            fs::remove(temp, ec);
            return false;
        }
    }
    fs::rename(temp, path, ec);
    return !ec;
}

void SleepUntil(int64_t when) {
    const timespec t{when / kSecond, when % kSecond};
    while (clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &t, nullptr) == EINTR) {}
}

}  // namespace ombra::lin
