// What macOS and Linux share. Included by mac.m and linux.c after their own headers, with:
//   static uint64_t dk_other_dev(void)  -- a second device to accept under "/" (0 = none)
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <signal.h>
#include <spawn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/wait.h>
#include <unistd.h>

extern char **environ;

static char *cstr(const uint8_t *s, size_t len) {
    char *c = malloc(len + 1);
    if (!c) return NULL;
    memcpy(c, s, len);
    c[len] = 0;
    return c;
}

static uint64_t put(const char *s, uint8_t *out, size_t cap) {
    size_t n = s ? strlen(s) : 0;
    if (n > cap) return 0;
    if (n) memcpy(out, s, n);
    return n;
}

static bool lstat_of(const uint8_t *path, size_t len, struct stat *st) {
    char *p = cstr(path, len);
    bool ok = p && lstat(p, st) == 0;
    free(p);
    return ok;
}

// ---------------------------------------------------------------- volumes and paths

uint64_t dk_home(uint8_t *out, size_t cap) { return put(getenv("HOME"), out, cap); }

uint64_t dk_absolute(const uint8_t *path, size_t len, uint8_t *out, size_t cap) {
    char *p = cstr(path, len), *full = p ? realpath(p, NULL) : NULL;
    uint64_t n = put(full ? full : p, out, cap);
    free(full);
    free(p);
    return n;
}

static uint64_t disk(const uint8_t *path, size_t len, bool total) {
    struct statvfs s;
    char *p = cstr(path, len);
    uint64_t n = 0;
    if (p && statvfs(p, &s) == 0) n = (uint64_t)(total ? s.f_blocks : s.f_bavail) * s.f_frsize;
    free(p);
    return n;
}
uint64_t dk_disk_free(const uint8_t *path, size_t len) { return disk(path, len, false); }
uint64_t dk_disk_total(const uint8_t *path, size_t len) { return disk(path, len, true); }

bool dk_is_volume_root(const uint8_t *path, size_t len) {
    if (len == 1 && path[0] == '/') return true;
    struct stat here, up;
    char *p = malloc(len + 4);
    if (!p) return false;
    memcpy(p, path, len);
    memcpy(p + len, "/..", 4);
    bool ok = lstat_of(path, len, &here) && lstat(p, &up) == 0 && here.st_dev != up.st_dev;
    free(p);
    return ok;
}

bool dk_is_elevated(void) { return geteuid() == 0; }

static uint64_t on_disk(const struct stat *st) {
    // Some network and FUSE filesystems report no blocks: fall back to the length.
    uint64_t blocks = (uint64_t)st->st_blocks * 512u;
    return blocks ? blocks : (uint64_t)st->st_size;
}

uint32_t dk_kind(const uint8_t *path, size_t len) {
    struct stat st;
    if (!lstat_of(path, len, &st)) return DK_MISSING;
    return S_ISDIR(st.st_mode) ? DK_DIR : DK_FILE;
}

uint64_t dk_size(const uint8_t *path, size_t len) {
    struct stat st;
    return lstat_of(path, len, &st) && !S_ISDIR(st.st_mode) ? on_disk(&st) : 0;
}

uint64_t dk_head(const uint8_t *path, size_t len, uint8_t *out, size_t cap) {
    char *p = cstr(path, len);
    int fd = p ? open(p, O_RDONLY | O_CLOEXEC) : -1;
    free(p);
    if (fd < 0) return 0;
    ssize_t n = read(fd, out, cap);
    close(fd);
    return n > 0 ? (uint64_t)n : 0;
}

// ---------------------------------------------------------------- directory listing

typedef struct {
    DIR *dir;
    uint64_t dev;
} Dir;

uint64_t dk_root_dev(const uint8_t *path, size_t len) {
    struct stat st;
    char *p = cstr(path, len);
    uint64_t dev = p && stat(p, &st) == 0 ? (uint64_t)st.st_dev : 0;
    free(p);
    return dev;
}

uint64_t dk_dir_open(const uint8_t *path, size_t len, uint64_t root_dev) {
    char *p = cstr(path, len);
    DIR *dir = p ? opendir(p) : NULL;
    free(p);
    if (!dir) return 0;
    Dir *d = malloc(sizeof *d);
    if (!d) {
        closedir(dir);
        return 0;
    }
    *d = (Dir){dir, root_dev};
    return (uint64_t)(uintptr_t)d;
}

uint64_t dk_dir_next(uint64_t dir, uint8_t *out, size_t cap) {
    Dir *d = (Dir *)(uintptr_t)dir;
    uint64_t n = 0;
    while (n + DK_DIR_RECORD_HEAD + 1024 <= cap) {
        struct dirent *e = readdir(d->dir);
        if (!e) break;
        const char *name = e->d_name;
        if (name[0] == '.' && (!name[1] || (name[1] == '.' && !name[2]))) continue;
        struct stat st;
        if (fstatat(dirfd(d->dir), name, &st, AT_SYMLINK_NOFOLLOW) != 0) continue;
        uint8_t is_dir = S_ISDIR(st.st_mode);
        if (!is_dir && !S_ISREG(st.st_mode)) continue;
        uint64_t dev = (uint64_t)st.st_dev;
        if (dev != d->dev && dev != dk_other_dev()) continue;
        uint64_t size = is_dir ? 0 : on_disk(&st);
        uint64_t link = !is_dir && st.st_nlink > 1 ? ((uint64_t)st.st_ino ^ (dev << 48)) | (1ull << 63) : 0;
        size_t k = strlen(name);
        uint16_t len = (uint16_t)(k < 1024 ? k : 1024);
        memcpy(out + n, &size, 8);
        memcpy(out + n + 8, &link, 8);
        memcpy(out + n + 16, &len, 2);
        out[n + 18] = is_dir;
        memcpy(out + n + DK_DIR_RECORD_HEAD, name, len);
        n += DK_DIR_RECORD_HEAD + len;
    }
    return n;
}

void dk_dir_close(uint64_t dir) {
    Dir *d = (Dir *)(uintptr_t)dir;
    closedir(d->dir);
    free(d);
}

// ---------------------------------------------------------------- raw NTFS volume: Windows only

uint64_t dk_vol_open(uint32_t drive) { return (void)drive, 0; }
uint64_t dk_vol_info(uint64_t vol, uint32_t field) { return (void)vol, (void)field, 0; }
uint64_t dk_vol_record(uint64_t vol, uint64_t number, uint8_t *out, size_t cap) {
    return (void)vol, (void)number, (void)out, (void)cap, 0;
}
uint64_t dk_vol_read(uint64_t vol, uint64_t offset, uint8_t *out, size_t cap) {
    return (void)vol, (void)offset, (void)out, (void)cap, 0;
}
void dk_vol_close(uint64_t vol) { (void)vol; }

// ---------------------------------------------------------------- mailbox

static pthread_mutex_t g_mail_lock = PTHREAD_MUTEX_INITIALIZER;
static char *g_mail;

void dk_wake(uint64_t host) {
    if (host) blood_ui_post_event(host, DK_EV_TICK, 0, 0, 0);
}

static void mail(char *path, uint64_t host) {
    pthread_mutex_lock(&g_mail_lock);
    free(g_mail);
    g_mail = path;
    pthread_mutex_unlock(&g_mail_lock);
    dk_wake(host);
}

uint64_t dk_take_path(uint8_t *out, size_t cap) {
    pthread_mutex_lock(&g_mail_lock);
    char *p = g_mail;
    g_mail = NULL;
    pthread_mutex_unlock(&g_mail_lock);
    uint64_t n = put(p, out, cap);
    free(p);
    return n;
}

void dk_copy(const uint8_t *text, size_t len, uint64_t host) { blood_ui_clipboard_write(host, text, len); }

// ---------------------------------------------------------------- child processes

static pid_t start(char *const argv[], int out) {
    posix_spawn_file_actions_t fa;
    pid_t pid = 0;
    posix_spawn_file_actions_init(&fa);
    if (out >= 0) posix_spawn_file_actions_adddup2(&fa, out, 1);
    posix_spawn_file_actions_addopen(&fa, 2, "/dev/null", O_WRONLY, 0);
    if (posix_spawnp(&pid, argv[0], &fa, NULL, argv, environ) != 0) pid = 0;
    posix_spawn_file_actions_destroy(&fa);
    return pid;
}

static int finish(pid_t pid) {
    int status = 1;
    while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {}
    return WIFEXITED(status) ? WEXITSTATUS(status) : 1;
}

// Starts `argv` and forgets it, without leaving a zombie behind.
static void *reap(void *pid) {
    finish((pid_t)(intptr_t)pid);
    return NULL;
}
static void launch(char *const argv[]) {
    pid_t pid = start(argv, -1);
    pthread_t t;
    if (pid && pthread_create(&t, NULL, reap, (void *)(intptr_t)pid) == 0) pthread_detach(t);
}

static pid_t start_list(const uint8_t *args, size_t len, int out) {
    char *all = cstr(args, len), *argv[32];
    if (!all) return 0;
    int n = 0;
    for (size_t i = 0; i < len && n < 31; i += strlen(all + i) + 1) argv[n++] = all + i;
    argv[n] = NULL;
    pid_t pid = n ? start(argv, out) : 0;
    free(all);
    return pid;
}

uint64_t dk_run(const uint8_t *args, size_t len, uint8_t *out, size_t cap) {
    int fd[2];
    if (pipe(fd) != 0) return 0;
    fcntl(fd[0], F_SETFD, FD_CLOEXEC);
    fcntl(fd[1], F_SETFD, FD_CLOEXEC);
    pid_t pid = start_list(args, len, fd[1]);
    close(fd[1]);
    uint64_t n = 0;
    ssize_t got;
    while (n < cap && (got = read(fd[0], out + n, cap - n)) > 0) n += (uint64_t)got;
    close(fd[0]);
    return pid && finish(pid) == 0 ? n : 0;
}

uint64_t dk_spawn(const uint8_t *args, size_t len) { return (uint64_t)start_list(args, len, -1); }

int32_t dk_spawn_poll(uint64_t child) {
    int status;
    pid_t r = waitpid((pid_t)child, &status, WNOHANG);
    if (r == 0) return -1;
    return r > 0 && WIFEXITED(status) && WEXITSTATUS(status) == 0 ? 0 : 1;
}

bool dk_swap_exe(const uint8_t *fresh, size_t len) {
    uint8_t exe[4096];
    uint64_t n = dk_exe_path(exe, sizeof exe - 1);
    char *p = cstr(fresh, len);
    exe[n] = 0;
    // rename() replaces a running program: the old file lives on until it exits.
    bool ok = n && p && chmod(p, 0755) == 0 && rename(p, (char *)exe) == 0;
    free(p);
    return ok;
}

bool dk_relaunch(const uint8_t *path, size_t len, bool admin) {
    (void)admin;
    uint8_t exe[4096];
    uint64_t n = dk_exe_path(exe, sizeof exe - 1);
    char *p = cstr(path, len);
    exe[n] = 0;
    char *argv[] = {(char *)exe, p && *p ? p : NULL, NULL};
    bool ok = n && start(argv, -1) != 0;
    free(p);
    return ok;
}

void dk_remove(const uint8_t *path, size_t len) {
    char *p = cstr(path, len);
    if (p) unlink(p);
    free(p);
}

void dk_sleep(uint32_t ms) { usleep(ms * 1000u); }
void dk_exit(int32_t code) { _exit(code); }
