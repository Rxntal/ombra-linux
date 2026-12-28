#include <windows.h>

#include "linux/platform.h"
#include "ombra/util.h"

#include <algorithm>
#include <cerrno>
#include <fcntl.h>
#include <map>
#include <mutex>
#include <string>
#include <climits>
#include <cstdio>
#include <ctime>
#include <dirent.h>
#include <poll.h>
#include <spawn.h>
#include <sys/eventfd.h>
#include <sys/file.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/syscall.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <unistd.h>
#include <vector>

extern char** environ;

namespace {

struct Object {
    enum class Kind { File, Event, AutoEvent, Lock, Process, Find };
    Kind        kind = Kind::File;
    int         fd = -1;
    int         fd2 = -1;  // a lock: its ".open" file, which every handle to it holds shared
    int         exit_code = -1;  // a process that has ended
    void*       find = nullptr;
    std::string delete_on_close;
    size_t      map_size = 0;  // a mapping: its size, on a dup of the file's fd
};

thread_local DWORD t_error = 0;

std::mutex                g_maps_mutex;
std::map<void*, size_t>   g_maps;  // address -> size: munmap needs what VirtualFree and UnmapViewOfFile don't say

DWORD FromErrno(int e) {
    switch (e) {
        case 0: return ERROR_SUCCESS;
        case ENOENT: return ERROR_FILE_NOT_FOUND;
        case ENOTDIR: return ERROR_PATH_NOT_FOUND;
        case EACCES: case EPERM: case EISDIR: return ERROR_ACCESS_DENIED;
        case EROFS: return ERROR_WRITE_PROTECT;
        case EWOULDBLOCK: return ERROR_SHARING_VIOLATION;
        case EEXIST: return ERROR_FILE_EXISTS;
        case ENOSPC: case EDQUOT: return ERROR_DISK_FULL;
        default: return ERROR_GEN_FAILURE;
    }
}
BOOL Fail() { t_error = FromErrno(errno); return FALSE; }
// The shared sources join paths with a backslash. (No folder or file of Ombra's has one in its name.)
std::string Path(const wchar_t* p) {
    std::string s = ombra::NarrowUtf8(p);
    for (char& c : s) if (c == '\\') c = '/';
    return s;
}
FILETIME FromUnix(const timespec& t) {  // 100 ns since 1601
    const uint64_t v = (static_cast<uint64_t>(t.tv_sec) + 11644473600ull) * 10000000ull + static_cast<uint64_t>(t.tv_nsec) / 100;
    return {static_cast<DWORD>(v), static_cast<DWORD>(v >> 32)};
}
Object* Of(HANDLE h) { return static_cast<Object*>(h); }

}  // namespace

DWORD GetLastError() { return t_error; }

HANDLE CreateFileW(const wchar_t* path, DWORD access, DWORD share, void*, DWORD disposition, DWORD flags, HANDLE) {
    const std::string p = Path(path);
    if (struct stat st{}; disposition == OPEN_EXISTING && ::stat(p.c_str(), &st) == 0 && S_ISSOCK(st.st_mode)) {
        // The engine's socket, where Windows has a named pipe.
        const int s = ::socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
        sockaddr_un a{};
        a.sun_family = AF_UNIX;
        std::snprintf(a.sun_path, sizeof(a.sun_path), "%s", p.c_str());
        if (s < 0 || ::connect(s, reinterpret_cast<sockaddr*>(&a), sizeof(a)) != 0) {
            t_error = ERROR_FILE_NOT_FOUND;  // a socket left behind: the engine may be starting
            if (s >= 0) ::close(s);
            return INVALID_HANDLE_VALUE;
        }
        auto* o = new Object;
        o->fd = s;
        return o;
    }
    const bool write = access & GENERIC_WRITE;
    int oflags = O_CLOEXEC | (write ? (access & GENERIC_READ ? O_RDWR : O_WRONLY) : O_RDONLY);
    if (disposition == CREATE_ALWAYS) oflags |= O_CREAT;  // emptied below, once it is known to be ours
    if (disposition == CREATE_NEW) oflags |= O_CREAT | O_EXCL;
    const int fd = ::open(p.c_str(), oflags, 0644);
    if (fd < 0) { Fail(); return INVALID_HANDLE_VALUE; }
    // Share modes, for writers only: two never have one file (a recording being written and its recovery).
    if ((write || share == 0) && ::flock(fd, LOCK_EX | LOCK_NB) != 0 && errno == EWOULDBLOCK) {
        Fail();
        ::close(fd);
        return INVALID_HANDLE_VALUE;
    }
    // And a reader that doesn't share writing learns that a writer has it.
    if (!write && share != 0 && !(share & FILE_SHARE_WRITE)) {
        if (::flock(fd, LOCK_SH | LOCK_NB) != 0 && errno == EWOULDBLOCK) {
            Fail();
            ::close(fd);
            return INVALID_HANDLE_VALUE;
        }
        ::flock(fd, LOCK_UN);
    }
    if (disposition == CREATE_ALWAYS && ::ftruncate(fd, 0) != 0) {
        Fail();
        ::close(fd);
        return INVALID_HANDLE_VALUE;
    }
    auto* o = new Object;
    o->fd = fd;
    if (flags & FILE_FLAG_DELETE_ON_CLOSE) o->delete_on_close = p;
    return o;
}

BOOL CloseHandle(HANDLE h) {
    if (!h || h == INVALID_HANDLE_VALUE) return FALSE;
    Object* o = Of(h);
    if (o->fd >= 0) ::close(o->fd);
    if (o->fd2 >= 0) ::close(o->fd2);
    if (!o->delete_on_close.empty()) ::unlink(o->delete_on_close.c_str());
    delete o;
    return TRUE;
}

BOOL ReadFile(HANDLE h, void* out, DWORD size, DWORD* got, OVERLAPPED* at) {
    ssize_t n;
    do {
        n = at ? ::pread(Of(h)->fd, out, size, static_cast<off_t>((uint64_t{at->OffsetHigh} << 32) | at->Offset))
               : ::read(Of(h)->fd, out, size);
    } while (n < 0 && errno == EINTR);
    if (got) *got = n > 0 ? static_cast<DWORD>(n) : 0;
    return n < 0 ? Fail() : TRUE;
}

BOOL WriteFile(HANDLE h, const void* data, DWORD size, DWORD* wrote, OVERLAPPED*) {
    ssize_t n;
    do n = ::write(Of(h)->fd, data, size);
    while (n < 0 && errno == EINTR);
    if (wrote) *wrote = n > 0 ? static_cast<DWORD>(n) : 0;
    return n < 0 ? Fail() : TRUE;
}

BOOL SetFilePointerEx(HANDLE h, LARGE_INTEGER to, LARGE_INTEGER* now, DWORD) {
    const off_t at = ::lseek(Of(h)->fd, static_cast<off_t>(to.QuadPart), SEEK_SET);
    if (at < 0) return Fail();
    if (now) now->QuadPart = at;
    return TRUE;
}

BOOL SetEndOfFile(HANDLE h) {
    const off_t at = ::lseek(Of(h)->fd, 0, SEEK_CUR);
    return at >= 0 && ::ftruncate(Of(h)->fd, at) == 0 ? TRUE : Fail();
}

BOOL FlushFileBuffers(HANDLE h) { return ::fdatasync(Of(h)->fd) == 0 ? TRUE : Fail(); }

BOOL GetFileSizeEx(HANDLE h, LARGE_INTEGER* size) {
    struct stat st{};
    if (::fstat(Of(h)->fd, &st) != 0) return Fail();
    size->QuadPart = st.st_size;
    return TRUE;
}

BOOL DeleteFileW(const wchar_t* path) { return ::unlink(Path(path).c_str()) == 0 ? TRUE : Fail(); }

BOOL MoveFileExW(const wchar_t* from, const wchar_t* to, DWORD flags) {
    const std::string a = Path(from), b = Path(to);
    if (flags & MOVEFILE_REPLACE_EXISTING) return ::rename(a.c_str(), b.c_str()) == 0 ? TRUE : Fail();
    if (::renameat2(AT_FDCWD, a.c_str(), AT_FDCWD, b.c_str(), RENAME_NOREPLACE) == 0) return TRUE;
    return Fail();
}

DWORD GetFileAttributesW(const wchar_t* path) {
    struct stat st{};
    if (::stat(Path(path).c_str(), &st) != 0) { Fail(); return INVALID_FILE_ATTRIBUTES; }
    return S_ISDIR(st.st_mode) ? FILE_ATTRIBUTE_DIRECTORY : FILE_ATTRIBUTE_NORMAL;
}

BOOL GetFileAttributesExW(const wchar_t* path, GET_FILEEX_INFO_LEVELS, void* out) {
    struct stat st{};
    if (::stat(Path(path).c_str(), &st) != 0) return Fail();
    auto* d = static_cast<WIN32_FILE_ATTRIBUTE_DATA*>(out);
    d->dwFileAttributes = S_ISDIR(st.st_mode) ? FILE_ATTRIBUTE_DIRECTORY : FILE_ATTRIBUTE_NORMAL;
    d->ftLastWriteTime = d->ftCreationTime = FromUnix(st.st_mtim);
    d->ftLastAccessTime = FromUnix(st.st_atim);
    d->nFileSizeHigh = static_cast<DWORD>(static_cast<uint64_t>(st.st_size) >> 32);
    d->nFileSizeLow  = static_cast<DWORD>(st.st_size);
    return TRUE;
}

BOOL GetDiskFreeSpaceExW(const wchar_t* folder, ULARGE_INTEGER* available, ULARGE_INTEGER* total, ULARGE_INTEGER* free) {
    struct statvfs s{};
    if (::statvfs(Path(folder).c_str(), &s) != 0) return Fail();
    if (available) available->QuadPart = uint64_t{s.f_bavail} * s.f_frsize;
    if (total) total->QuadPart = uint64_t{s.f_blocks} * s.f_frsize;
    if (free) free->QuadPart = uint64_t{s.f_bfree} * s.f_frsize;
    return TRUE;
}

// Reserve is an inaccessible mapping, commit makes pages of it usable, decommit gives them back.
void* VirtualAlloc(void* at, size_t size, DWORD type, DWORD) {
    if (type & MEM_COMMIT && at) {
        if (::mprotect(at, size, PROT_READ | PROT_WRITE) == 0) return at;
        Fail();
        return nullptr;
    }
    void* p = ::mmap(nullptr, size, type & MEM_COMMIT ? PROT_READ | PROT_WRITE : PROT_NONE,
                     MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
    if (p == MAP_FAILED) { Fail(); return nullptr; }
    std::lock_guard<std::mutex> lock(g_maps_mutex);
    g_maps[p] = size;
    return p;
}

static BOOL Unmap(void* at) {
    std::lock_guard<std::mutex> lock(g_maps_mutex);
    const auto it = g_maps.find(at);
    if (it == g_maps.end()) return FALSE;
    ::munmap(at, it->second);
    g_maps.erase(it);
    return TRUE;
}

BOOL VirtualFree(void* at, size_t size, DWORD type) {
    if (type & MEM_RELEASE) return Unmap(at);
    // MADV_DONTNEED frees the pages now; they read as zeros if committed again.
    if (::madvise(at, size, MADV_DONTNEED) != 0) return Fail();
    return ::mprotect(at, size, PROT_NONE) == 0 ? TRUE : Fail();
}

HANDLE CreateFileMappingW(HANDLE file, void*, DWORD, DWORD size_high, DWORD size_low, const wchar_t*) {
    const uint64_t size = (uint64_t{size_high} << 32) | size_low;
    // Real blocks, not a sparse file: a disk that fills later would kill the engine on a write.
    if (const int e = ::posix_fallocate(Of(file)->fd, 0, static_cast<off_t>(size)); e != 0) {
        errno = e;
        Fail();
        return nullptr;
    }
    const int fd = ::fcntl(Of(file)->fd, F_DUPFD_CLOEXEC, 0);
    if (fd < 0) { Fail(); return nullptr; }
    auto* o = new Object;
    o->fd = fd;
    o->map_size = size;
    return o;
}

void* MapViewOfFile(HANDLE mapping, DWORD, DWORD, DWORD, size_t) {
    void* p = ::mmap(nullptr, Of(mapping)->map_size, PROT_READ | PROT_WRITE, MAP_SHARED, Of(mapping)->fd, 0);
    if (p == MAP_FAILED) { Fail(); return nullptr; }
    std::lock_guard<std::mutex> lock(g_maps_mutex);
    g_maps[p] = Of(mapping)->map_size;
    return p;
}

BOOL UnmapViewOfFile(const void* view) { return Unmap(const_cast<void*>(view)); }

// ---- waiting: every kind of object is a descriptor poll() can wait on, but a lock -------------------------

HANDLE CreateEventW(void*, BOOL manual, BOOL set, const wchar_t*) {
    const int fd = ::eventfd(set ? 1 : 0, EFD_CLOEXEC | EFD_NONBLOCK);
    if (fd < 0) { Fail(); return nullptr; }
    auto* o = new Object;
    o->kind = manual ? Object::Kind::Event : Object::Kind::AutoEvent;
    o->fd = fd;
    return o;
}
BOOL SetEvent(HANDLE h) {
    const uint64_t one = 1;
    return h && ::write(Of(h)->fd, &one, sizeof(one)) == sizeof(one);
}
BOOL ResetEvent(HANDLE h) {
    uint64_t v;
    if (h) [[maybe_unused]] const auto n = ::read(Of(h)->fd, &v, sizeof(v));
    return h != nullptr;
}

static std::string LockPath(const wchar_t* name) {
    std::string n = ombra::NarrowUtf8(name);
    for (char& c : n) if (c == '/' || c == '\\') c = '_';
    const char* run = std::getenv("XDG_RUNTIME_DIR");
    return std::string(run && *run ? run : "/tmp") + "/" + n;
}
HANDLE CreateMutexW(void*, BOOL, const wchar_t* name) {
    const std::string path = LockPath(name);
    const int fd = ::open((path + ".lock").c_str(), O_RDWR | O_CREAT | O_CLOEXEC, 0600), open = ::open((path + ".open").c_str(), O_RDWR | O_CREAT | O_CLOEXEC, 0600);
    if (fd < 0 || open < 0) { Fail(); if (fd >= 0) ::close(fd); return nullptr; }
    const bool alone = ::flock(open, LOCK_EX | LOCK_NB) == 0;
    ::flock(open, LOCK_SH);
    auto* o = new Object;
    o->kind = Object::Kind::Lock;
    o->fd = fd;
    o->fd2 = open;
    t_error = alone ? ERROR_SUCCESS : ERROR_ALREADY_EXISTS;
    return o;
}
HANDLE OpenMutexW(DWORD, BOOL, const wchar_t* name) {
    const int open = ::open((LockPath(name) + ".open").c_str(), O_RDWR | O_CLOEXEC);
    if (open < 0) { Fail(); return nullptr; }
    const bool alone = ::flock(open, LOCK_EX | LOCK_NB) == 0;
    ::close(open);
    if (alone) { t_error = ERROR_FILE_NOT_FOUND; return nullptr; }
    return CreateMutexW(nullptr, FALSE, name);
}
HANDLE OpenProcess(DWORD, BOOL, DWORD pid) {
    const int fd = pid ? static_cast<int>(::syscall(SYS_pidfd_open, static_cast<pid_t>(pid), 0)) : -1;
    if (fd < 0) return nullptr;
    auto* o = new Object;
    o->kind = Object::Kind::Process;
    o->fd = fd;
    return o;
}
BOOL CreatePipe(HANDLE* read, HANDLE* write, SECURITY_ATTRIBUTES*, DWORD) {
    int fd[2];
    if (::pipe2(fd, O_CLOEXEC) != 0) return Fail();
    auto *r = new Object, *w = new Object;
    r->fd = fd[0], w->fd = fd[1];
    *read = r, *write = w;
    return TRUE;
}
BOOL ReleaseMutex(HANDLE h) { return ::flock(Of(h)->fd, LOCK_UN) == 0; }

DWORD WaitForMultipleObjects(DWORD n, const HANDLE* h, BOOL all, DWORD ms) {
    const int64_t end = ms == INFINITE ? INT64_MAX : ombra::QpcNow() + int64_t{ms} * 1'000'000;
    if (n == 1 && Of(h[0])->kind == Object::Kind::Lock) {
        while (::flock(Of(h[0])->fd, LOCK_EX | LOCK_NB) != 0) {
            if (errno != EWOULDBLOCK && errno != EINTR) return WAIT_FAILED;
            if (ombra::QpcNow() >= end) return WAIT_TIMEOUT;
            ::usleep(2000);
        }
        return WAIT_OBJECT_0;
    }
    std::vector<pollfd> p(n);
    for (DWORD i = 0; i < n; ++i) p[i] = {Of(h[i])->fd, POLLIN, 0};
    for (;;) {
        const int64_t left = end == INT64_MAX ? -1 : std::max<int64_t>(0, (end - ombra::QpcNow() + 999'999) / 1'000'000);
        const int     got  = ::poll(p.data(), n, static_cast<int>(std::min<int64_t>(left, INT_MAX)));
        if (got < 0 && errno == EINTR) continue;
        if (got < 0) return WAIT_FAILED;
        if (got == 0) return WAIT_TIMEOUT;
        for (DWORD i = 0; i < n; ++i) {
            if (!p[i].revents) continue;
            if (Of(h[i])->kind == Object::Kind::AutoEvent) ResetEvent(h[i]);
            if (!all) return WAIT_OBJECT_0 + i;
            p[i].fd = -1;  // had it
            if (std::all_of(p.begin(), p.end(), [](const pollfd& f) { return f.fd < 0; })) return WAIT_OBJECT_0;
        }
    }
}
DWORD WaitForSingleObject(HANDLE h, DWORD ms) { return h ? WaitForMultipleObjects(1, &h, FALSE, ms) : WAIT_FAILED; }

// The command line's words, quoted as Windows' are.
BOOL CreateProcessW(const wchar_t* exe, wchar_t* command, void*, void*, BOOL, DWORD flags, void*, const wchar_t*, STARTUPINFOW* start, PROCESS_INFORMATION* out) {
    std::vector<std::string> words;
    bool quoted = false, open = false;
    for (const char c : ombra::NarrowUtf8(command)) {
        if (c == '"') { quoted = !quoted; if (!open) words.emplace_back(), open = true; continue; }
        if (c == ' ' && !quoted) { open = false; continue; }
        if (!open) words.emplace_back(), open = true;
        words.back() += c == '\\' ? '/' : c;
    }
    posix_spawn_file_actions_t actions;
    ::posix_spawn_file_actions_init(&actions);
    if (start && start->dwFlags & STARTF_USESTDHANDLES) {
        if (start->hStdOutput) ::posix_spawn_file_actions_adddup2(&actions, Of(start->hStdOutput)->fd, STDOUT_FILENO);
    }
    if (flags & EXTENDED_STARTUPINFO_PRESENT)
        for (HANDLE h : reinterpret_cast<STARTUPINFOEXW*>(start)->lpAttributeList->handles) {
            if (start->dwFlags & STARTF_USESTDHANDLES && h == start->hStdOutput) continue;
            const int fd = Of(h)->fd;
            ::posix_spawn_file_actions_adddup2(&actions, fd, fd);  // onto itself: kept across the exec
            for (std::string& w : words) if (w == std::to_string(reinterpret_cast<uintptr_t>(h))) w = std::to_string(fd);
        }
    std::vector<char*> argv;
    for (std::string& w : words) argv.push_back(w.data());
    argv.push_back(nullptr);
    pid_t pid = 0;
    const int e = ::posix_spawn(&pid, exe ? Path(exe).c_str() : argv[0], &actions, nullptr, argv.data(), environ);
    ::posix_spawn_file_actions_destroy(&actions);
    if (e != 0) {
        errno = e;
        return Fail();
    }
    auto* o = new Object;
    o->kind = Object::Kind::Process;
    o->fd = static_cast<int>(::syscall(SYS_pidfd_open, pid, 0));
    *out = {o, new Object, static_cast<DWORD>(pid), 0};
    return TRUE;
}
BOOL GetExitCodeProcess(HANDLE h, DWORD* code) {
    Object* o = Of(h);
    if (o->exit_code < 0) {
        siginfo_t info{};
        if (::waitid(P_PIDFD, static_cast<id_t>(o->fd), &info, WEXITED | WNOHANG) != 0) return Fail();
        if (info.si_pid == 0) { *code = STILL_ACTIVE; return TRUE; }
        o->exit_code = info.si_code == CLD_EXITED ? info.si_status : 255;
    }
    *code = static_cast<DWORD>(o->exit_code);
    return TRUE;
}

// ---- listing a folder: `folder\*.ext` or `folder\*` -----------------------------------------------------
namespace {
struct Find { std::string folder, ext; DIR* dir; };
}
BOOL FindNextFileW(HANDLE h, WIN32_FIND_DATAW* out) {
    auto* f = static_cast<Find*>(Of(h)->find);
    while (const dirent* e = ::readdir(f->dir)) {
        const std::string name = e->d_name;
        if (name == "." || name == ".." || name.size() < f->ext.size() || name.compare(name.size() - f->ext.size(), f->ext.size(), f->ext) != 0) continue;
        WIN32_FILE_ATTRIBUTE_DATA d{};
        if (!GetFileAttributesExW(ombra::WideFromUtf8(f->folder + "/" + name).c_str(), GetFileExInfoStandard, &d)) continue;
        *out = {d.dwFileAttributes, d.ftCreationTime, d.ftLastAccessTime, d.ftLastWriteTime, d.nFileSizeHigh, d.nFileSizeLow, {}};
        ::wcsncpy(out->cFileName, ombra::WideFromUtf8(name).c_str(), MAX_PATH - 1);
        return TRUE;
    }
    return FALSE;
}
HANDLE FindFirstFileW(const wchar_t* pattern, WIN32_FIND_DATAW* out) {
    const std::string p = Path(pattern);
    const size_t      slash = p.rfind('/'), star = p.rfind('*');
    if (slash == std::string::npos || star == std::string::npos) return INVALID_HANDLE_VALUE;
    DIR* dir = ::opendir(p.substr(0, slash).c_str());
    if (!dir) { Fail(); return INVALID_HANDLE_VALUE; }
    auto* o = new Object;
    o->kind = Object::Kind::Find;
    o->find = new Find{p.substr(0, slash), p.substr(star + 1), dir};
    if (FindNextFileW(o, out)) return o;
    FindClose(o);
    return INVALID_HANDLE_VALUE;
}
BOOL FindClose(HANDLE h) {
    auto* f = static_cast<Find*>(Of(h)->find);
    ::closedir(f->dir);
    delete f;
    delete Of(h);
    return TRUE;
}

// Of a pipe_io.h transfer: the handle's descriptor.
int HandleFd(HANDLE h) { return Of(h)->fd; }
// A mapping another process passed as a descriptor; owned by the handle.
HANDLE MappingFromFd(int fd) {
    struct stat st{};
    if (::fstat(fd, &st) != 0) { Fail(); return nullptr; }
    auto* o = new Object;
    o->fd = fd;
    o->map_size = static_cast<size_t>(st.st_size);
    return o;
}

BOOL GetFileTime(HANDLE h, FILETIME* created, FILETIME* accessed, FILETIME* written) {
    struct stat st{};
    if (::fstat(Of(h)->fd, &st) != 0) return Fail();
    if (created) *created = FromUnix(st.st_mtim);
    if (accessed) *accessed = FromUnix(st.st_atim);
    if (written) *written = FromUnix(st.st_mtim);
    return TRUE;
}
BOOL SetFileTime(HANDLE h, const FILETIME*, const FILETIME*, const FILETIME* written) {
    const uint64_t v = (uint64_t{written->dwHighDateTime} << 32 | written->dwLowDateTime) - 116444736000000000ull;
    const timespec t[2] = {{0, UTIME_OMIT}, {static_cast<time_t>(v / 10000000ull), static_cast<long>(v % 10000000ull * 100)}};
    return ::futimens(Of(h)->fd, t) == 0 ? TRUE : Fail();
}

// ---- text and folders ----
using ombra::NarrowUtf8;
using ombra::WideFromUtf8;
int MultiByteToWideChar(UINT, DWORD, const char* s, int n, wchar_t* out, int room) {
    const std::wstring w = WideFromUtf8(std::string(s, n < 0 ? ::strlen(s) + 1 : static_cast<size_t>(n)));
    if (room == 0) return static_cast<int>(w.size());
    if (static_cast<size_t>(room) < w.size()) return 0;
    ::wmemcpy(out, w.data(), w.size());
    return static_cast<int>(w.size());
}

int WideCharToMultiByte(UINT, DWORD, const wchar_t* s, int n, char* out, int room, const char*, BOOL*) {
    const std::string u = NarrowUtf8(std::wstring(s, n < 0 ? ::wcslen(s) + 1 : static_cast<size_t>(n)));
    if (room == 0) return static_cast<int>(u.size());
    if (static_cast<size_t>(room) < u.size()) return 0;
    std::memcpy(out, u.data(), u.size());
    return static_cast<int>(u.size());
}

BOOL CreateDirectoryW(const wchar_t* path, void*) { return ::mkdir(Path(path).c_str(), 0755) == 0; }

void Sleep(DWORD ms) { ::usleep(ms * 1000); }

DWORD ExpandEnvironmentStringsW(const wchar_t* s, wchar_t* out, DWORD n) {
    const std::wstring w = WideFromUtf8(ombra::lin::ExpandHome(NarrowUtf8(s)));
    if (w.size() < n) ::wmemcpy(out, w.c_str(), w.size() + 1);
    return static_cast<DWORD>(w.size()) + 1;  // the terminator counted
}
