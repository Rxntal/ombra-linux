#include <windows.h>

#include "ombra/util.h"

#include <cerrno>
#include <fcntl.h>
#include <map>
#include <mutex>
#include <string>
#include <sys/file.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <unistd.h>

namespace {

struct Object {
    int         fd = -1;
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
std::string Path(const wchar_t* p) { return ombra::NarrowUtf8(p); }
Object* Of(HANDLE h) { return static_cast<Object*>(h); }

}  // namespace

DWORD GetLastError() { return t_error; }

HANDLE CreateFileW(const wchar_t* path, DWORD access, DWORD share, void*, DWORD disposition, DWORD flags, HANDLE) {
    const std::string p = Path(path);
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
    ::close(o->fd);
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
