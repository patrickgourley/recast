#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <fnmatch.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>

#include "../runtime.h"

#define INVALID_HANDLE 0xFFFFFFFFu
#define GUEST_DIR "C:\\" GENIE_DIR

enum { ERR_FILE_NOT_FOUND = 2, ERR_PATH_NOT_FOUND = 3, ERR_NO_MORE_FILES = 18, ERR_ALREADY_EXISTS = 183 };

typedef struct {
    int fd;
    char path[1024];
} File;

typedef struct {
    int fd;
    off_t size;
} Mapping;

static uint32_t std_handles[3] = {0x10, 0x14, 0x18};

/* Game files live under game_root, which may be read-only (the app bundle on
   iPad); anything the game writes goes under user_root. On the Mac both are the
   game directory unless AOE_USER_DIR is set. Guest paths are matched to host
   names case-insensitively. */
static const char *guest_relative(const char *guest, char *buf, size_t n) {
    snprintf(buf, n, "%s", guest);
    for (char *s = buf; *s; s++)
        if (*s == '\\') *s = '/';
    const char *rel = buf;
    if (isalpha((unsigned char)rel[0]) && rel[1] == ':') rel += 2;
    while (*rel == '/') rel++;
    size_t dirlen = strlen(GENIE_DIR);
    if (!strncasecmp(rel, GENIE_DIR, dirlen) && (rel[dirlen] == '/' || !rel[dirlen])) rel += rel[dirlen] ? dirlen + 1 : dirlen;
    while (rel[0] == '.' && rel[1] == '/') rel += 2;
    return rel;
}

static void resolve_in(const char *root, const char *rel, char *out, size_t n) {
    snprintf(out, n, "%s/%s", root, rel);
    char *slash = out + strlen(root);
    for (char *s = slash + 1;; s++) {
        if (*s == '/' || !*s) {
            char save = *s;
            *s = 0;
            struct stat st;
            if (stat(out, &st) != 0) {
                char dir[1024];
                snprintf(dir, sizeof dir, "%.*s", (int)(slash - out), out);
                DIR *d = opendir(dir);
                if (d) {
                    struct dirent *e;
                    while ((e = readdir(d))) {
                        if (!strcasecmp(e->d_name, slash + 1)) {
                            memcpy(slash + 1, e->d_name, strlen(e->d_name));
                            break;
                        }
                    }
                    closedir(d);
                }
            }
            *s = save;
            if (!save) break;
            slash = s;
        }
    }
}

static bool separate_user_root(void) { return strcmp(user_root, game_root) != 0; }

bool host_path(const char *guest, char *out, size_t n) {
    char buf[1024];
    const char *rel = guest_relative(guest, buf, sizeof buf);
    if (separate_user_root()) {
        struct stat st;
        resolve_in(user_root, rel, out, n);
        if (stat(out, &st) == 0) return true;
    }
    resolve_in(game_root, rel, out, n);
    return true;
}

static void make_parents(char *path) {
    for (char *s = path + 1; *s; s++) {
        if (*s != '/') continue;
        *s = 0;
        mkdir(path, 0755);
        *s = '/';
    }
}

static void copy_file(const char *from, const char *to) {
    int in = open(from, O_RDONLY), out = in < 0 ? -1 : open(to, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    char buf[65536];
    ssize_t r;
    while (out >= 0 && (r = read(in, buf, sizeof buf)) > 0)
        if (write(out, buf, (size_t)r) != r) break;
    if (in >= 0) close(in);
    if (out >= 0) close(out);
}

/* The user_root path for a file about to be written; an existing game file is
   copied there first unless the caller is about to truncate it. */
bool host_path_write(const char *guest, char *out, size_t n, bool keep_contents) {
    if (!separate_user_root()) return host_path(guest, out, n);
    char buf[1024], game[1024];
    const char *rel = guest_relative(guest, buf, sizeof buf);
    resolve_in(user_root, rel, out, n);
    make_parents(out);
    struct stat st;
    if (keep_contents && stat(out, &st) != 0) {
        resolve_in(game_root, rel, game, sizeof game);
        if (stat(game, &st) == 0 && S_ISREG(st.st_mode)) copy_file(game, out);
    }
    return true;
}

static void unix_to_filetime(time_t t, uint32_t a) {
    uint64_t ft = ((uint64_t)t + 11644473600ULL) * 10000000ULL;
    MEM32(a) = (uint32_t)ft;
    MEM32(a + 4) = (uint32_t)(ft >> 32);
}

static void tm_to_systemtime(const struct tm *tm, uint32_t a, int ms) {
    MEM16(a) = (uint16_t)(tm->tm_year + 1900);
    MEM16(a + 2) = (uint16_t)(tm->tm_mon + 1);
    MEM16(a + 4) = (uint16_t)tm->tm_wday;
    MEM16(a + 6) = (uint16_t)tm->tm_mday;
    MEM16(a + 8) = (uint16_t)tm->tm_hour;
    MEM16(a + 10) = (uint16_t)tm->tm_min;
    MEM16(a + 12) = (uint16_t)tm->tm_sec;
    MEM16(a + 14) = (uint16_t)ms;
}

static uint32_t open_file(const char *guest, uint32_t access, uint32_t disp) {
    char hp[1024];
    bool wr = access & 0x40000000u, rd = access & 0x80000000u;
    struct stat st;
    if (wr) host_path_write(guest, hp, sizeof hp, disp != 2 && disp != 5);
    else if (host_path(guest, hp, sizeof hp), (disp == 1 || disp == 2 || disp == 4) && stat(hp, &st) != 0)
        host_path_write(guest, hp, sizeof hp, false);
    int flags = 0;
    flags = wr ? (rd ? O_RDWR : O_WRONLY) : O_RDONLY;
    switch (disp) {
    case 1: flags |= O_CREAT | O_EXCL; break;
    case 2: flags |= O_CREAT | O_TRUNC; break;
    case 4: flags |= O_CREAT; break;
    case 5: flags |= O_TRUNC; break;
    }
    int fd = open(hp, flags, 0644);
    if (fd < 0) {
        set_last_error(errno == ENOENT ? ERR_FILE_NOT_FOUND : 5);
        if (trace_calls) LOG("open failed: %s -> %s", guest, hp);
        return INVALID_HANDLE;
    }
    File *f = calloc(1, sizeof *f);
    f->fd = fd;
    snprintf(f->path, sizeof f->path, "%s", hp);
    if (trace_calls) LOG("open %s -> %s", guest, hp);
    set_last_error(0);
    return handle_new(H_FILE, f);
}

WINAPI_SHIM(KERNEL32, CreateFileA, 7) {
    return open_file(gstr(ARG(0)), ARG(1), ARG(4));
}

WINAPI_SHIM(KERNEL32, CloseHandle, 1) {
    File *f = handle_get(ARG(0), H_FILE);
    if (f) {
        close(f->fd);
        free(f);
    }
    Mapping *m = handle_get(ARG(0), H_MAPPING);
    if (m) {
        close(m->fd);
        free(m);
    }
    handle_close(ARG(0));
    return 1;
}

WINAPI_SHIM(KERNEL32, ReadFile, 5) {
    File *f = handle_get(ARG(0), H_FILE);
    if (!f) return 0;
    ssize_t n = read(f->fd, M + ARG(1), ARG(2));
    if (ARG(3)) MEM32(ARG(3)) = n < 0 ? 0 : (uint32_t)n;
    return n >= 0;
}

WINAPI_SHIM(KERNEL32, WriteFile, 5) {
    uint32_t h = ARG(0);
    if (h == std_handles[1] || h == std_handles[2]) {
        fwrite(M + ARG(1), 1, ARG(2), stderr);
        if (ARG(3)) MEM32(ARG(3)) = ARG(2);
        return 1;
    }
    File *f = handle_get(h, H_FILE);
    if (!f) return 0;
    ssize_t n = write(f->fd, M + ARG(1), ARG(2));
    if (ARG(3)) MEM32(ARG(3)) = n < 0 ? 0 : (uint32_t)n;
    return n >= 0;
}

WINAPI_SHIM(KERNEL32, SetFilePointer, 4) {
    File *f = handle_get(ARG(0), H_FILE);
    if (!f) return INVALID_HANDLE;
    int64_t off = (int32_t)ARG(1);
    if (ARG(2)) off = (int64_t)(((uint64_t)MEM32(ARG(2)) << 32) | ARG(1));
    off_t r = lseek(f->fd, off, ARG(3) == 0 ? SEEK_SET : ARG(3) == 1 ? SEEK_CUR : SEEK_END);
    if (ARG(2)) MEM32(ARG(2)) = (uint32_t)((uint64_t)r >> 32);
    return (uint32_t)r;
}

WINAPI_SHIM(KERNEL32, SetEndOfFile, 1) {
    File *f = handle_get(ARG(0), H_FILE);
    if (!f) return 0;
    return ftruncate(f->fd, lseek(f->fd, 0, SEEK_CUR)) == 0;
}

WINAPI_SHIM(KERNEL32, FlushFileBuffers, 1) { return 1; }

WINAPI_SHIM(KERNEL32, GetFileType, 1) {
    uint32_t h = ARG(0);
    if (h == std_handles[0] || h == std_handles[1] || h == std_handles[2]) return 2;
    return handle_get(h, H_FILE) ? 1 : 0;
}

WINAPI_SHIM(KERNEL32, DeleteFileA, 1) {
    char hp[1024];
    host_path_write(gstr(ARG(0)), hp, sizeof hp, false);
    return unlink(hp) == 0;
}

WINAPI_SHIM(KERNEL32, _lread, 3) {
    File *f = handle_get(ARG(0), H_FILE);
    if (!f) return INVALID_HANDLE;
    ssize_t n = read(f->fd, M + ARG(1), ARG(2));
    return n < 0 ? INVALID_HANDLE : (uint32_t)n;
}

WINAPI_SHIM(KERNEL32, _hread, 3) {
    File *f = handle_get(ARG(0), H_FILE);
    if (!f) return INVALID_HANDLE;
    ssize_t n = read(f->fd, M + ARG(1), ARG(2));
    return n < 0 ? INVALID_HANDLE : (uint32_t)n;
}

WINAPI_SHIM(KERNEL32, _llseek, 3) {
    File *f = handle_get(ARG(0), H_FILE);
    if (!f) return INVALID_HANDLE;
    return (uint32_t)lseek(f->fd, (int32_t)ARG(1), ARG(2) == 0 ? SEEK_SET : ARG(2) == 1 ? SEEK_CUR : SEEK_END);
}

WINAPI_SHIM(KERNEL32, _lclose, 1) {
    File *f = handle_get(ARG(0), H_FILE);
    if (f) {
        close(f->fd);
        free(f);
    }
    handle_close(ARG(0));
    return 0;
}

WINAPI_SHIM(KERNEL32, OpenFile, 3) {
    uint32_t style = ARG(2);
    const char *name = gstr(ARG(0));
    uint32_t ofs = ARG(1);
    char hp[1024];
    host_path(name, hp, sizeof hp);
    if (ofs) {
        MEM8(ofs) = 136;
        gstrncpy(ofs + 8, name, 128);
    }
    if (style & 0x4000) {
        struct stat st;
        if (stat(hp, &st) == 0) return 1;
        set_last_error(ERR_FILE_NOT_FOUND);
        return INVALID_HANDLE;
    }
    if (style & 0x200) {
        host_path_write(name, hp, sizeof hp, false);
        return unlink(hp) == 0 ? 1 : INVALID_HANDLE;
    }
    uint32_t access = (style & 3) == 0 ? 0x80000000u : (style & 3) == 1 ? 0x40000000u : 0xC0000000u;
    return open_file(name, access, (style & 0x1000) ? 2 : 3);
}

/* Lists user_root's copy of a directory, then the game's, skipping game
   entries the user copy already returned. */
typedef struct {
    char dirs[2][1024];
    int ndirs, cur;
    char pattern[256];
    DIR *d;
} Find;

static bool listed_in(const char *dir, const char *name) {
    DIR *d = opendir(dir);
    if (!d) return false;
    struct dirent *e;
    bool found = false;
    while (!found && (e = readdir(d))) found = !strcasecmp(e->d_name, name);
    closedir(d);
    return found;
}

static bool find_next(Find *f, uint32_t data) {
    for (;;) {
        if (!f->d) {
            if (f->cur >= f->ndirs) return false;
            f->d = opendir(f->dirs[f->cur]);
            if (!f->d) {
                f->cur++;
                continue;
            }
        }
        struct dirent *e = readdir(f->d);
        if (!e) {
            closedir(f->d);
            f->d = NULL;
            f->cur++;
            continue;
        }
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
        if (fnmatch(f->pattern, e->d_name, FNM_CASEFOLD) != 0 && strcmp(f->pattern, "*.*") != 0) continue;
        if (f->cur > 0 && listed_in(f->dirs[0], e->d_name)) continue;
        char full[1400];
        snprintf(full, sizeof full, "%s/%s", f->dirs[f->cur], e->d_name);
        struct stat st;
        if (stat(full, &st) != 0) continue;
        memset(M + data, 0, 320);
        MEM32(data) = S_ISDIR(st.st_mode) ? 0x10 : 0x20;
        unix_to_filetime(st.st_mtime, data + 4);
        unix_to_filetime(st.st_mtime, data + 12);
        unix_to_filetime(st.st_mtime, data + 20);
        MEM32(data + 32) = (uint32_t)st.st_size;
        gstrncpy(data + 44, e->d_name, 260);
        return true;
    }
}

static void split_dir(const char *root, const char *rel, char *dir, size_t n, char *pattern, size_t pn) {
    char hp[1024];
    resolve_in(root, rel, hp, sizeof hp);
    char *slash = strrchr(hp, '/');
    snprintf(pattern, pn, "%s", slash + 1);
    *slash = 0;
    snprintf(dir, n, "%s", hp);
}

WINAPI_SHIM(KERNEL32, FindFirstFileA, 2) {
    char buf[1024];
    const char *rel = guest_relative(gstr(ARG(0)), buf, sizeof buf);
    Find *f = calloc(1, sizeof *f);
    if (separate_user_root()) split_dir(user_root, rel, f->dirs[f->ndirs++], sizeof f->dirs[0], f->pattern, sizeof f->pattern);
    split_dir(game_root, rel, f->dirs[f->ndirs++], sizeof f->dirs[0], f->pattern, sizeof f->pattern);
    if (!find_next(f, ARG(1))) {
        if (f->d) closedir(f->d);
        free(f);
        set_last_error(ERR_FILE_NOT_FOUND);
        return INVALID_HANDLE;
    }
    return handle_new(H_FIND, f);
}

WINAPI_SHIM(KERNEL32, FindNextFileA, 2) {
    Find *f = handle_get(ARG(0), H_FIND);
    if (f && find_next(f, ARG(1))) return 1;
    set_last_error(ERR_NO_MORE_FILES);
    return 0;
}

WINAPI_SHIM(KERNEL32, FindClose, 1) {
    Find *f = handle_get(ARG(0), H_FIND);
    if (f) {
        if (f->d) closedir(f->d);
        free(f);
    }
    handle_close(ARG(0));
    return 1;
}

WINAPI_SHIM(KERNEL32, CreateFileMappingA, 6) {
    File *f = handle_get(ARG(0), H_FILE);
    if (!f) return 0;
    Mapping *m = calloc(1, sizeof *m);
    m->fd = dup(f->fd);
    struct stat st;
    fstat(m->fd, &st);
    m->size = st.st_size;
    return handle_new(H_MAPPING, m);
}

WINAPI_SHIM(KERNEL32, MapViewOfFile, 5) {
    Mapping *m = handle_get(ARG(0), H_MAPPING);
    if (!m) return 0;
    uint32_t off = ARG(3);
    uint32_t n = ARG(4) ? ARG(4) : (uint32_t)(m->size - off);
    uint32_t p = vm_reserve(0, n);
    if (!p) return 0;
    vm_commit(p, n);
    void *at = mmap(M + p, n, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_FIXED, m->fd, off);
    if (at == MAP_FAILED) {
        LOG("MapViewOfFile: mmap failed");
        vm_release(p);
        return 0;
    }
    return p;
}

WINAPI_SHIM(KERNEL32, UnmapViewOfFile, 1) {
    uint32_t n = vm_release(ARG(0));
    if (!n) return 0;
    mmap(M + ARG(0), n, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON | MAP_FIXED, -1, 0);
    return 1;
}

WINAPI_SHIM(KERNEL32, GetFullPathNameA, 4) {
    const char *name = gstr(ARG(0));
    char buf[1024];
    if (isalpha((unsigned char)name[0]) && name[1] == ':') snprintf(buf, sizeof buf, "%s", name);
    else if (name[0] == '\\') snprintf(buf, sizeof buf, "C:%s", name);
    else snprintf(buf, sizeof buf, GUEST_DIR "\\%s", name);
    uint32_t len = (uint32_t)strlen(buf);
    if (len + 1 > ARG(1)) return len + 1;
    gstrncpy(ARG(2), buf, ARG(1));
    if (ARG(3)) {
        char *last = strrchr(buf, '\\');
        MEM32(ARG(3)) = ARG(2) + (uint32_t)(last ? last + 1 - buf : 0);
    }
    return len;
}

WINAPI_SHIM(KERNEL32, GetCurrentDirectoryA, 2) {
    const char *d = GUEST_DIR;
    if (ARG(0) < strlen(d) + 1) return (uint32_t)strlen(d) + 1;
    gstrncpy(ARG(1), d, ARG(0));
    return (uint32_t)strlen(d);
}

WINAPI_SHIM(KERNEL32, GetTempPathA, 2) {
    const char *d = GUEST_DIR "\\TEMP\\";
    char hp[1024];
    snprintf(hp, sizeof hp, "%s/TEMP", user_root);
    mkdir(hp, 0755);
    gstrncpy(ARG(1), d, ARG(0));
    return (uint32_t)strlen(d);
}

WINAPI_SHIM(KERNEL32, GetTempFileNameA, 4) {
    static unsigned counter;
    char buf[512];
    snprintf(buf, sizeof buf, "%s\\%.3s%04X.TMP", gstr(ARG(0)), gstr(ARG(1)), ARG(2) ? ARG(2) : ++counter);
    gstrncpy(ARG(3), buf, 260);
    return ARG(2) ? ARG(2) : counter;
}

WINAPI_SHIM(KERNEL32, GetDriveTypeA, 1) {
    const char *r = gstr(ARG(0));
    if (r && toupper((unsigned char)r[0]) == 'D') return 5;
    return 3;
}

WINAPI_SHIM(KERNEL32, GetVolumeInformationA, 8) {
    const char *r = gstr(ARG(0));
    bool cd = r && toupper((unsigned char)r[0]) == 'D';
    if (ARG(1)) gstrncpy(ARG(1), cd ? GENIE_DIR : "MACINTOSH", ARG(2));
    if (ARG(3)) MEM32(ARG(3)) = 0x19990915;
    if (ARG(4)) MEM32(ARG(4)) = 255;
    if (ARG(5)) MEM32(ARG(5)) = 0;
    if (ARG(6)) gstrncpy(ARG(6), cd ? "CDFS" : "NTFS", ARG(7));
    return 1;
}

WINAPI_SHIM(KERNEL32, GetModuleFileNameA, 3) {
    const char *p = GUEST_DIR "\\" GENIE_EXE;
    gstrncpy(ARG(1), p, ARG(2));
    return (uint32_t)strlen(p);
}

/* Language resource DLLs by file name: Rise of Rome loads both language.dll and languagex.dll. */
static struct {
    char name[64];
    uint32_t base;
} language_dlls[4];

static uint32_t language_dll(const char *path, bool load) {
    const char *slash = strrchr(path, '\\');
    const char *name = slash ? slash + 1 : path;
    char want[64];
    snprintf(want, sizeof want, "%s", name);
    if (!strchr(want, '.')) snprintf(want + strlen(want), sizeof want - strlen(want), ".dll");
    for (int i = 0; i < 4; i++)
        if (language_dlls[i].name[0] && !strcasecmp(language_dlls[i].name, want)) return language_dlls[i].base;
    if (!load) return language_dlls[0].base;
    for (int i = 0; i < 4; i++) {
        if (language_dlls[i].name[0]) continue;
        char hp[1024];
        host_path(path, hp, sizeof hp);
        module_load_resources(hp, &language_dlls[i].base);
        if (!language_dlls[i].base) return 0;
        snprintf(language_dlls[i].name, sizeof language_dlls[i].name, "%s", want);
        return language_dlls[i].base;
    }
    return 0;
}

WINAPI_SHIM(KERNEL32, GetModuleHandleA, 1) {
    const char *n = gstr(ARG(0));
    if (!n) return IMAGE_BASE;
    if (strcasestr(n, "language")) return language_dll(n, false);
    const char *slash = strrchr(n, '\\');
    const char *base = slash ? slash + 1 : n;
    size_t stem = strcspn(GENIE_EXE, ".");
    if (!strncasecmp(base, GENIE_EXE, stem) && (base[stem] == '.' || !base[stem])) return IMAGE_BASE;
    return 0x77000000u;
}

WINAPI_SHIM(KERNEL32, LoadLibraryA, 1) {
    const char *n = gstr(ARG(0));
    LOG("LoadLibraryA(%s)", n);
    if (strcasestr(n, "language")) return language_dll(n, true);
    return 0x77000000u;
}

WINAPI_SHIM(KERNEL32, FreeLibrary, 1) { return 1; }

WINAPI_SHIM(KERNEL32, GetProcAddress, 2) {
    uint32_t name = ARG(1);
    if (name < 0x10000) {
        LOG("GetProcAddress by ordinal %u", name);
        return 0;
    }
    uint32_t a = shim_lookup_any(gstr(name));
    LOG("GetProcAddress(%s) -> %08x", gstr(name), a);
    return a;
}

WINAPI_SHIM(KERNEL32, GetCommandLineA, 0) {
    static uint32_t cmd;
    if (!cmd) {
        char line[512];
        snprintf(line, sizeof line, "%s%s", GUEST_DIR "\\" GENIE_EXE, game_args);
        cmd = gstrdup(line);
    }
    return cmd;
}

WINAPI_SHIM(KERNEL32, GetStartupInfoA, 1) {
    memset(M + ARG(0), 0, 68);
    MEM32(ARG(0)) = 68;
    return 0;
}

WINAPI_SHIM(KERNEL32, GetStdHandle, 1) {
    int32_t n = (int32_t)ARG(0);
    return n == -10 ? std_handles[0] : n == -11 ? std_handles[1] : std_handles[2];
}

WINAPI_SHIM(KERNEL32, SetStdHandle, 2) { return 1; }
WINAPI_SHIM(KERNEL32, SetHandleCount, 1) { return ARG(0); }

WINAPI_SHIM(KERNEL32, GetEnvironmentStrings, 0) {
    static uint32_t env;
    if (!env) env = gcalloc(4);
    return env;
}

WINAPI_SHIM(KERNEL32, GetEnvironmentStringsW, 0) {
    static uint32_t env;
    if (!env) env = gcalloc(4);
    return env;
}

WINAPI_SHIM(KERNEL32, FreeEnvironmentStringsA, 1) { return 1; }
WINAPI_SHIM(KERNEL32, FreeEnvironmentStringsW, 1) { return 1; }
WINAPI_SHIM(KERNEL32, SetEnvironmentVariableA, 2) { return 1; }

WINAPI_SHIM(KERNEL32, GetVersion, 0) { return 0xC0000A04u; }

/* Windows 98 (4.10.2222 A), as GetVersion says. */
WINAPI_SHIM(KERNEL32, GetVersionExA, 1) {
    uint32_t v = ARG(0);
    MEM32(v + 4) = 4;
    MEM32(v + 8) = 10;
    MEM32(v + 12) = 0x040A08AEu;
    MEM32(v + 16) = 1; /* VER_PLATFORM_WIN32_WINDOWS */
    gstrncpy(v + 20, " A", 128);
    return 1;
}
WINAPI_SHIM(KERNEL32, GetLastError, 0) { return get_last_error(); }

WINAPI_SHIM(KERNEL32, SetLastError, 1) {
    set_last_error(ARG(0));
    return 0;
}

WINAPI_SHIM(KERNEL32, GetCurrentProcess, 0) { return 0xFFFFFFFFu; }
WINAPI_SHIM(KERNEL32, GetCurrentThread, 0) { return 0xFFFFFFFEu; }
WINAPI_SHIM(KERNEL32, GetPriorityClass, 1) { return 0x20; }
WINAPI_SHIM(KERNEL32, SetPriorityClass, 2) { return 1; }
WINAPI_SHIM(KERNEL32, GetThreadPriority, 1) { return 0; }
WINAPI_SHIM(KERNEL32, SetThreadPriority, 2) { return 1; }

WINAPI_SHIM(KERNEL32, ExitProcess, 1) {
    LOG("ExitProcess(%u)", ARG(0));
    exit((int)ARG(0));
}

WINAPI_SHIM(KERNEL32, TerminateProcess, 2) {
    LOG("TerminateProcess(%u)", ARG(1));
    exit((int)ARG(1));
}

WINAPI_SHIM(KERNEL32, OutputDebugStringA, 1) {
    LOG("debug: %s", gstr(ARG(0)));
    return 0;
}

WINAPI_SHIM(KERNEL32, GetACP, 0) { return 1252; }
WINAPI_SHIM(KERNEL32, GetOEMCP, 0) { return 437; }

WINAPI_SHIM(KERNEL32, GetCPInfo, 2) {
    memset(M + ARG(1), 0, 20);
    MEM32(ARG(1)) = 1;
    MEM8(ARG(1) + 4) = '?';
    return 1;
}

WINAPI_SHIM(KERNEL32, IsDBCSLeadByte, 1) { return 0; }

WINAPI_SHIM(KERNEL32, MultiByteToWideChar, 6) {
    uint32_t src = ARG(2), dst = ARG(4);
    int32_t n = (int32_t)ARG(3), cap = (int32_t)ARG(5);
    if (n < 0) n = (int32_t)strlen(gstr(src)) + 1;
    if (!cap) return (uint32_t)n;
    int32_t k = n < cap ? n : cap;
    for (int32_t i = 0; i < k; i++) MEM16(dst + 2 * i) = MEM8(src + i);
    return (uint32_t)k;
}

WINAPI_SHIM(KERNEL32, WideCharToMultiByte, 8) {
    uint32_t src = ARG(2), dst = ARG(4);
    int32_t n = (int32_t)ARG(3), cap = (int32_t)ARG(5);
    if (n < 0) {
        n = 0;
        while (MEM16(src + 2 * n)) n++;
        n++;
    }
    if (!cap) return (uint32_t)n;
    int32_t k = n < cap ? n : cap;
    for (int32_t i = 0; i < k; i++) {
        uint16_t w = MEM16(src + 2 * i);
        MEM8(dst + i) = w < 256 ? (uint8_t)w : '?';
    }
    if (ARG(7)) MEM32(ARG(7)) = 0;
    return (uint32_t)k;
}

static int map_char(int ch, uint32_t flags) {
    if (flags & 0x200) return toupper(ch);
    if (flags & 0x100) return tolower(ch);
    return ch;
}

WINAPI_SHIM(KERNEL32, LCMapStringA, 6) {
    uint32_t src = ARG(2), dst = ARG(4);
    int32_t n = (int32_t)ARG(3), cap = (int32_t)ARG(5);
    if (n < 0) n = (int32_t)strlen(gstr(src)) + 1;
    if (!cap) return (uint32_t)n;
    int32_t k = n < cap ? n : cap;
    for (int32_t i = 0; i < k; i++) MEM8(dst + i) = (uint8_t)map_char(MEM8(src + i), ARG(1));
    return (uint32_t)k;
}

WINAPI_SHIM(KERNEL32, LCMapStringW, 6) {
    uint32_t src = ARG(2), dst = ARG(4);
    int32_t n = (int32_t)ARG(3), cap = (int32_t)ARG(5);
    if (n < 0) {
        n = 0;
        while (MEM16(src + 2 * n)) n++;
        n++;
    }
    if (!cap) return (uint32_t)n;
    int32_t k = n < cap ? n : cap;
    for (int32_t i = 0; i < k; i++) {
        uint16_t w = MEM16(src + 2 * i);
        MEM16(dst + 2 * i) = w < 128 ? (uint16_t)map_char(w, ARG(1)) : w;
    }
    return (uint32_t)k;
}

static uint16_t ctype1(int ch) {
    uint16_t t = 0;
    if (isupper(ch)) t |= 0x1;
    if (islower(ch)) t |= 0x2;
    if (isdigit(ch)) t |= 0x4;
    if (isspace(ch)) t |= 0x8;
    if (ispunct(ch)) t |= 0x10;
    if (iscntrl(ch)) t |= 0x20;
    if (ch == ' ' || ch == '\t') t |= 0x40;
    if (isxdigit(ch)) t |= 0x80;
    if (isalpha(ch) || ch >= 0xC0) t |= 0x100;
    return t;
}

WINAPI_SHIM(KERNEL32, GetStringTypeA, 5) {
    int32_t n = (int32_t)ARG(3);
    if (n < 0) n = (int32_t)strlen(gstr(ARG(2))) + 1;
    for (int32_t i = 0; i < n; i++) MEM16(ARG(4) + 2 * i) = ctype1(MEM8(ARG(2) + i));
    return 1;
}

WINAPI_SHIM(KERNEL32, GetStringTypeW, 4) {
    int32_t n = (int32_t)ARG(2);
    if (n < 0) {
        n = 0;
        while (MEM16(ARG(1) + 2 * n)) n++;
        n++;
    }
    for (int32_t i = 0; i < n; i++) {
        uint16_t w = MEM16(ARG(1) + 2 * i);
        MEM16(ARG(3) + 2 * i) = w < 256 ? ctype1(w) : 0x100;
    }
    return 1;
}

static uint32_t compare(int r) { return r < 0 ? 1 : r > 0 ? 3 : 2; }

WINAPI_SHIM(KERNEL32, CompareStringA, 6) {
    int32_t n1 = (int32_t)ARG(3), n2 = (int32_t)ARG(5);
    const char *a = gstr(ARG(2)), *b = gstr(ARG(4));
    if (n1 < 0) n1 = (int32_t)strlen(a);
    if (n2 < 0) n2 = (int32_t)strlen(b);
    int32_t n = n1 < n2 ? n1 : n2;
    int r = (ARG(1) & 1) ? strncasecmp(a, b, n) : strncmp(a, b, n);
    return compare(r ? r : n1 - n2);
}

WINAPI_SHIM(KERNEL32, CompareStringW, 6) {
    int32_t n1 = (int32_t)ARG(3), n2 = (int32_t)ARG(5);
    uint32_t a = ARG(2), b = ARG(4);
    if (n1 < 0) for (n1 = 0; MEM16(a + 2 * n1); n1++);
    if (n2 < 0) for (n2 = 0; MEM16(b + 2 * n2); n2++);
    for (int32_t i = 0; i < n1 && i < n2; i++) {
        int x = MEM16(a + 2 * i), y = MEM16(b + 2 * i);
        if (ARG(1) & 1) {
            x = x < 128 ? tolower(x) : x;
            y = y < 128 ? tolower(y) : y;
        }
        if (x != y) return compare(x - y);
    }
    return compare(n1 - n2);
}

WINAPI_SHIM(KERNEL32, MulDiv, 3) {
    int32_t d = (int32_t)ARG(2);
    if (!d) return 0xFFFFFFFFu;
    int64_t v = (int64_t)(int32_t)ARG(0) * (int32_t)ARG(1);
    v = v >= 0 ? (v + llabs((int64_t)d) / 2) / d : (v - llabs((int64_t)d) / 2) / d;
    return (uint32_t)(int32_t)v;
}

WINAPI_SHIM(KERNEL32, GetLocalTime, 1) {
    struct timeval tv;
    gettimeofday(&tv, NULL);
    struct tm tm;
    localtime_r(&tv.tv_sec, &tm);
    tm_to_systemtime(&tm, ARG(0), tv.tv_usec / 1000);
    return 0;
}

WINAPI_SHIM(KERNEL32, GetSystemTime, 1) {
    struct timeval tv;
    gettimeofday(&tv, NULL);
    struct tm tm;
    gmtime_r(&tv.tv_sec, &tm);
    tm_to_systemtime(&tm, ARG(0), tv.tv_usec / 1000);
    return 0;
}

WINAPI_SHIM(KERNEL32, GetTimeZoneInformation, 1) {
    memset(M + ARG(0), 0, 172);
    return 0;
}

WINAPI_SHIM(KERNEL32, FileTimeToLocalFileTime, 2) {
    MEM64(ARG(1)) = MEM64(ARG(0));
    return 1;
}

WINAPI_SHIM(KERNEL32, FileTimeToSystemTime, 2) {
    uint64_t ft = MEM64(ARG(0));
    time_t t = (time_t)(ft / 10000000ULL - 11644473600ULL);
    struct tm tm;
    gmtime_r(&t, &tm);
    tm_to_systemtime(&tm, ARG(1), 0);
    return 1;
}

static uint32_t format_systemtime(uint32_t st, const char *fmt, uint32_t buf, uint32_t cap) {
    struct tm tm = {0};
    if (st) {
        tm.tm_year = MEM16(st) - 1900;
        tm.tm_mon = MEM16(st + 2) - 1;
        tm.tm_mday = MEM16(st + 6);
        tm.tm_hour = MEM16(st + 8);
        tm.tm_min = MEM16(st + 10);
        tm.tm_sec = MEM16(st + 12);
    } else {
        time_t now = time(NULL);
        localtime_r(&now, &tm);
    }
    char out[128];
    strftime(out, sizeof out, fmt, &tm);
    if (!cap) return (uint32_t)strlen(out) + 1;
    gstrncpy(buf, out, cap);
    return (uint32_t)strlen(out) + 1;
}

WINAPI_SHIM(KERNEL32, GetDateFormatA, 6) { return format_systemtime(ARG(2), "%m/%d/%Y", ARG(4), ARG(5)); }
WINAPI_SHIM(KERNEL32, GetTimeFormatA, 6) { return format_systemtime(ARG(2), "%I:%M:%S %p", ARG(4), ARG(5)); }

WINAPI_SHIM(KERNEL32, HeapCreate, 3) { return 0x00150000u; }
WINAPI_SHIM(KERNEL32, HeapDestroy, 1) { return 1; }

WINAPI_SHIM(KERNEL32, HeapAlloc, 3) {
    return (ARG(1) & 8) ? gcalloc(ARG(2)) : gmalloc(ARG(2));
}

WINAPI_SHIM(KERNEL32, HeapFree, 3) {
    gfree(ARG(2));
    return 1;
}

WINAPI_SHIM(KERNEL32, HeapReAlloc, 4) {
    uint32_t old = gsize(ARG(2));
    if (ARG(1) & 0x10) {
        uint32_t blk = ARG(2);
        return ARG(3) <= old ? blk : 0;
    }
    uint32_t p = grealloc(ARG(2), ARG(3));
    if ((ARG(1) & 8) && ARG(3) > old) memset(M + p + old, 0, ARG(3) - old);
    return p;
}

WINAPI_SHIM(KERNEL32, HeapSize, 3) { return gsize(ARG(2)); }

WINAPI_SHIM(KERNEL32, GlobalAlloc, 2) {
    return (ARG(0) & 0x40) ? gcalloc(ARG(1)) : gmalloc(ARG(1));
}

WINAPI_SHIM(KERNEL32, GlobalReAlloc, 3) { return grealloc(ARG(0), ARG(1)); }

WINAPI_SHIM(KERNEL32, GlobalFree, 1) {
    gfree(ARG(0));
    return 0;
}

WINAPI_SHIM(KERNEL32, GlobalLock, 1) { return ARG(0); }
WINAPI_SHIM(KERNEL32, GlobalUnlock, 1) { return 1; }
WINAPI_SHIM(KERNEL32, GlobalHandle, 1) { return ARG(0); }

WINAPI_SHIM(KERNEL32, GlobalMemoryStatus, 1) {
    uint32_t a = ARG(0);
    MEM32(a) = 32;
    MEM32(a + 4) = 10;
    MEM32(a + 8) = 256u << 20;
    MEM32(a + 12) = 200u << 20;
    MEM32(a + 16) = 512u << 20;
    MEM32(a + 20) = 400u << 20;
    MEM32(a + 24) = 0x7FFE0000u;
    MEM32(a + 28) = 0x70000000u;
    return 0;
}

#define MEM_COMMIT 0x1000u
#define MEM_RESERVE 0x2000u
#define MEM_DECOMMIT 0x4000u
#define MEM_RELEASE 0x8000u

WINAPI_SHIM(KERNEL32, VirtualAlloc, 4) {
    uint32_t addr = ARG(0), size = ARG(1), type = ARG(2);
    if (!addr || (type & MEM_RESERVE)) {
        addr = vm_reserve(addr, size);
        if (!addr) {
            set_last_error(8);
            return 0;
        }
    }
    if (type & MEM_COMMIT) return vm_commit(addr, size);
    return addr;
}

WINAPI_SHIM(KERNEL32, VirtualFree, 3) {
    if (ARG(2) & MEM_RELEASE) return vm_release(ARG(0)) != 0;
    return vm_decommit(ARG(0), ARG(1));
}
WINAPI_SHIM(KERNEL32, VirtualLock, 2) { return 1; }

WINAPI_SHIM(KERNEL32, VirtualQuery, 3) {
    uint32_t mbi = ARG(1);
    VmInfo vi;
    vm_query(ARG(0), &vi);
    static const uint32_t states[] = {[VM_FREE] = 0x10000, [VM_RESERVED] = MEM_RESERVE, [VM_COMMITTED] = MEM_COMMIT};
    memset(M + mbi, 0, 28);
    MEM32(mbi) = vi.base;
    MEM32(mbi + 4) = vi.state == VM_FREE ? 0 : vi.alloc_base;
    MEM32(mbi + 8) = vi.state == VM_FREE ? 0 : 4;
    MEM32(mbi + 12) = vi.size;
    MEM32(mbi + 16) = states[vi.state];
    MEM32(mbi + 20) = vi.state == VM_COMMITTED ? 4 : 0;
    MEM32(mbi + 24) = vi.state == VM_FREE ? 0 : 0x20000;
    return 28;
}

WINAPI_SHIM(KERNEL32, IsBadCodePtr, 1) { return 0; }
WINAPI_SHIM(KERNEL32, IsBadReadPtr, 2) { return ARG(0) < 0x10000; }
WINAPI_SHIM(KERNEL32, IsBadWritePtr, 2) { return ARG(0) < 0x10000; }

typedef struct {
    char name[128];
    int count;
} Sync;

static uint32_t named_sync(int type, const char *name, int initial) {
    if (name) {
        for (uint32_t h = 0x1004; h < 0x1000 + 4 * 4096; h += 4) {
            Sync *s = handle_get(h, type);
            if (s && !strcmp(s->name, name)) {
                set_last_error(ERR_ALREADY_EXISTS);
                return h;
            }
        }
    }
    Sync *s = calloc(1, sizeof *s);
    if (name) snprintf(s->name, sizeof s->name, "%s", name);
    s->count = initial;
    set_last_error(0);
    return handle_new(type, s);
}

WINAPI_SHIM(KERNEL32, CreateMutexA, 3) { return named_sync(H_MUTEX, gstr(ARG(2)), 0); }
WINAPI_SHIM(KERNEL32, ReleaseMutex, 1) { return 1; }
WINAPI_SHIM(KERNEL32, CreateSemaphoreA, 4) { return named_sync(H_SEM, gstr(ARG(3)), (int)ARG(1)); }

WINAPI_SHIM(KERNEL32, ReleaseSemaphore, 3) {
    Sync *s = handle_get(ARG(0), H_SEM);
    if (ARG(2)) MEM32(ARG(2)) = s ? (uint32_t)s->count : 0;
    if (s) s->count += (int)ARG(1);
    return 1;
}

WINAPI_SHIM(KERNEL32, WaitForSingleObject, 2) {
    Sync *s = handle_get(ARG(0), H_SEM);
    if (s && s->count > 0) s->count--;
    return 0;
}

WINAPI_SHIM(KERNEL32, WinExec, 2) {
    LOG("WinExec(%s) ignored", gstr(ARG(0)));
    return 2;
}

WINAPI_SHIM(KERNEL32, FindResourceA, 3) {
    uint32_t mod = ARG(0) ? ARG(0) : IMAGE_BASE;
    uint32_t data, size;
    if (!res_find(mod, ARG(2), ARG(1), &data, &size)) return 0;
    uint32_t h = gmalloc(8);
    MEM32(h) = data;
    MEM32(h + 4) = size;
    return h;
}

WINAPI_SHIM(KERNEL32, LoadResource, 2) { return ARG(1) ? MEM32(ARG(1)) : 0; }
WINAPI_SHIM(KERNEL32, LockResource, 1) { return ARG(0); }
