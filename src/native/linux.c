// Linux implementation of dk.h.
#define _GNU_SOURCE
#include "dk.h"

#include <mntent.h>
#include <poll.h>
#include <sys/inotify.h>
#include <time.h>

static uint64_t dk_other_dev(void) { return 0; }

#include "posix.inc"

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

static uint64_t add_path(const char *path, uint8_t *out, size_t cap, uint64_t n) {
    size_t k = strlen(path) + 1;
    if (n + k > cap) return n;
    memcpy(out + n, path, k);
    return n + k;
}

uint64_t dk_volumes(uint8_t *out, size_t cap) {
    uint64_t n = add_path("/", out, cap, 0);
    FILE *f = setmntent("/proc/self/mounts", "r");
    char line[8192];
    struct mntent m;
    while (f && getmntent_r(f, &m, line, sizeof line)) {
        const char *d = m.mnt_dir;
        // What a file manager lists: removable and manually mounted drives, and a separate /home.
        if (strncmp(d, "/media/", 7) && strncmp(d, "/run/media/", 11) && strncmp(d, "/mnt/", 5) &&
            strcmp(d, "/mnt") && strcmp(d, "/home"))
            continue;
        if (!strcmp(m.mnt_type, "tmpfs") || !strcmp(m.mnt_type, "overlay") || !strcmp(m.mnt_type, "squashfs"))
            continue;
        n = add_path(d, out, cap, n);
    }
    if (f) endmntent(f);
    return n;
}

uint64_t dk_exe_path(uint8_t *out, size_t cap) {
    ssize_t n = readlink("/proc/self/exe", (char *)out, cap);
    return n > 0 && (size_t)n < cap ? (uint64_t)n : 0;
}

uint64_t dk_fs_name(const uint8_t *path, size_t len, uint8_t *out, size_t cap) {
    // The longest mount point that contains the path is the one it lives on.
    char *p = cstr(path, len), line[8192], best[64] = "";
    size_t best_len = 0;
    struct mntent m;
    FILE *f = setmntent("/proc/self/mounts", "r");
    while (p && f && getmntent_r(f, &m, line, sizeof line)) {
        size_t k = strlen(m.mnt_dir);
        bool inside = k == 1 || (!strncmp(p, m.mnt_dir, k) && (p[k] == 0 || p[k] == '/'));
        if (!inside || k < best_len) continue;
        best_len = k;
        snprintf(best, sizeof best, "%s", m.mnt_type);
    }
    if (f) endmntent(f);
    free(p);
    return put(best, out, cap);
}

// ---------------------------------------------------------------- live changes

// inotify watches one directory at a time, so keep the path of each watch, indexed by descriptor.
typedef struct {
    int fd;
    char *root;
    char **rel;
    int cap;
} Watch;

// Watches `rel` and everything below it, on the same device. Stops quietly when the system's
// watch limit (fs.inotify.max_user_watches) is reached: the rest is simply not live.
static bool watch_tree(Watch *w, const char *rel, dev_t dev) {
    char *full;
    if (asprintf(&full, "%s/%s", strcmp(w->root, "/") ? w->root : "", rel) < 0) return false;
    struct stat st;
    if (lstat(full, &st) != 0 || !S_ISDIR(st.st_mode) || (dev && st.st_dev != dev)) {
        free(full);
        return true;
    }
    int wd = inotify_add_watch(w->fd, full,
                               IN_CREATE | IN_DELETE | IN_CLOSE_WRITE | IN_MODIFY | IN_MOVED_FROM |
                                   IN_MOVED_TO | IN_ONLYDIR | IN_DONT_FOLLOW);
    if (wd < 0) {
        bool full_up = errno == ENOSPC || errno == ENOMEM;
        free(full);
        return !full_up;
    }
    if (wd >= w->cap) {
        int cap = wd * 2 + 64;
        char **rels = realloc(w->rel, (size_t)cap * sizeof *rels);
        if (!rels) {
            free(full);
            return false;
        }
        memset(rels + w->cap, 0, (size_t)(cap - w->cap) * sizeof *rels);
        w->rel = rels;
        w->cap = cap;
    }
    free(w->rel[wd]);
    w->rel[wd] = strdup(rel);
    DIR *dir = opendir(full);
    free(full);
    bool more = true;
    for (struct dirent *e; more && dir && (e = readdir(dir));) {
        if ((e->d_type != DT_DIR && e->d_type != DT_UNKNOWN) || !strcmp(e->d_name, ".") || !strcmp(e->d_name, ".."))
            continue;
        char *sub;
        if (asprintf(&sub, "%s%s%s", rel, *rel ? "/" : "", e->d_name) < 0) break;
        more = watch_tree(w, sub, st.st_dev);
        free(sub);
    }
    if (dir) closedir(dir);
    return more;
}

uint64_t dk_watch_open(const uint8_t *path, size_t len) {
    Watch *w = calloc(1, sizeof *w);
    if (!w) return 0;
    w->root = cstr(path, len);
    w->fd = inotify_init1(IN_NONBLOCK | IN_CLOEXEC);
    if (w->fd < 0 || !w->root) {
        free(w->root);
        free(w);
        return 0;
    }
    watch_tree(w, "", 0);
    return (uint64_t)(uintptr_t)w;
}

uint64_t dk_watch_next(uint64_t watch, uint32_t timeout_ms, uint8_t *out, size_t cap) {
    Watch *w = (Watch *)(uintptr_t)watch;
    struct pollfd p = {.fd = w->fd, .events = POLLIN};
    if (poll(&p, 1, (int)timeout_ms) <= 0) return 0;
    _Alignas(struct inotify_event) char buf[32768];
    ssize_t got = read(w->fd, buf, sizeof buf);
    uint64_t n = 0;
    for (ssize_t at = 0; at < got;) {
        struct inotify_event *e = (struct inotify_event *)(buf + at);
        at += (ssize_t)(sizeof *e + e->len);
        if (e->wd < 0 || e->wd >= w->cap || !w->rel[e->wd]) continue;
        if (e->mask & IN_IGNORED) {
            free(w->rel[e->wd]);
            w->rel[e->wd] = NULL;
            continue;
        }
        if (!e->len) continue;
        const char *dir = w->rel[e->wd];
        int k = snprintf((char *)out + n, cap - n, "%s%s%s", dir, *dir ? "/" : "", e->name);
        if (k < 0 || (uint64_t)k + 1 > cap - n) break;
        if ((e->mask & IN_ISDIR) && (e->mask & (IN_CREATE | IN_MOVED_TO))) {
            char *rel = strdup((char *)out + n);
            if (rel) watch_tree(w, rel, 0);
            free(rel);
        }
        n += (uint64_t)k + 1;
    }
    return n;
}

void dk_watch_close(uint64_t watch) {
    Watch *w = (Watch *)(uintptr_t)watch;
    close(w->fd);
    for (int i = 0; i < w->cap; i++) free(w->rel[i]);
    free(w->rel);
    free(w->root);
    free(w);
}

// ---------------------------------------------------------------- desktop

// Percent-encodes a path the way both file:// URIs and .trashinfo files want it.
static char *encode(const char *p) {
    char *out = malloc(strlen(p) * 3 + 1), *o = out;
    for (; out && *p; p++) {
        unsigned char c = (unsigned char)*p;
        bool plain = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || strchr("/-_.~", c);
        o += sprintf(o, plain ? "%c" : "%%%02X", c);
    }
    if (out) *o = 0;
    return out;
}

static bool make_dirs(char *path) {
    for (char *p = path + 1; *p; p++) {
        if (*p != '/') continue;
        *p = 0;
        mkdir(path, 0700);
        *p = '/';
    }
    return mkdir(path, 0700) == 0 || errno == EEXIST;
}

// Moves `path` into the trash directory `trash`, following the freedesktop.org trash spec.
// Returns 0 or an errno. `top` is what the recorded path is relative to ("" = absolute).
static int trash_into(const char *trash, const char *path, const char *top) {
    char dir[4400], info[4800], file[4800], date[32];
    snprintf(dir, sizeof dir, "%s/info", trash);
    if (!make_dirs(dir)) return errno;
    snprintf(dir, sizeof dir, "%s/files", trash);
    if (!make_dirs(dir)) return errno;
    const char *name = strrchr(path, '/') + 1;
    int fd = -1;
    for (int i = 1; i < 10000 && fd < 0; i++) {
        char suffix[16] = "";
        if (i > 1) snprintf(suffix, sizeof suffix, ".%d", i);
        snprintf(info, sizeof info, "%s/info/%s%s.trashinfo", trash, name, suffix);
        snprintf(file, sizeof file, "%s/files/%s%s", trash, name, suffix);
        fd = open(info, O_WRONLY | O_CREAT | O_EXCL, 0600);
        if (fd < 0 && errno != EEXIST) return errno;
    }
    if (fd < 0) return EEXIST;
    size_t skip = strlen(top);
    char *enc = encode(path + (skip ? skip + 1 : 0));
    time_t now = time(NULL);
    struct tm tm;
    strftime(date, sizeof date, "%Y-%m-%dT%H:%M:%S", localtime_r(&now, &tm));
    dprintf(fd, "[Trash Info]\nPath=%s\nDeletionDate=%s\n", enc ? enc : path, date);
    free(enc);
    close(fd);
    if (rename(path, file) == 0) return 0;
    int e = errno;
    unlink(info);
    return e;
}

uint64_t dk_trash(const uint8_t *path, size_t len, uint8_t *err, size_t cap) {
    char *p = cstr(path, len), trash[4300];
    if (!p || p[0] != '/') {
        free(p);
        return put("not an absolute path", err, cap);
    }
    const char *data = getenv("XDG_DATA_HOME"), *home = getenv("HOME");
    if (data && *data) snprintf(trash, sizeof trash, "%s/Trash", data);
    else snprintf(trash, sizeof trash, "%s/.local/share/Trash", home ? home : "");
    int e = trash_into(trash, p, "");
    if (e == EXDEV) {
        // Another volume: its own trash sits at its mount point.
        char top[4096];
        struct stat st, up;
        snprintf(top, sizeof top, "%s", p);
        lstat(p, &st);
        for (;;) {
            char *slash = strrchr(top, '/');
            if (!slash || slash == top) break;
            *slash = 0;
            if (stat(top, &up) != 0 || up.st_dev != st.st_dev) {
                *slash = '/';
                break;
            }
        }
        snprintf(trash, sizeof trash, "%s/.Trash-%u", top, (unsigned)getuid());
        e = trash_into(trash, p, top);
    }
    free(p);
    return e ? put(strerror(e), err, cap) : 0;
}

static void *reveal_thread(void *arg) {
    char *path = arg, *enc = encode(path), *list = NULL;
    if (enc && asprintf(&list, "array:string:file://%s", enc) >= 0) {
        char *ask[] = {"dbus-send", "--session", "--print-reply", "--dest=org.freedesktop.FileManager1",
                       "--type=method_call", "/org/freedesktop/FileManager1",
                       "org.freedesktop.FileManager1.ShowItems", list, "string:", NULL};
        pid_t pid = start(ask, -1);
        if (!pid || finish(pid) != 0) {
            // No file manager answers: at least open the folder.
            char *slash = strrchr(path, '/');
            if (slash && slash != path) *slash = 0;
            char *open_dir[] = {"xdg-open", path, NULL};
            pid = start(open_dir, -1);
            if (pid) finish(pid);
        }
    }
    free(list);
    free(enc);
    free(path);
    return NULL;
}

void dk_reveal(const uint8_t *path, size_t len) {
    pthread_t t;
    char *p = cstr(path, len);
    if (p && pthread_create(&t, NULL, reveal_thread, p) == 0) pthread_detach(t);
}

void dk_open(const uint8_t *path, size_t len) {
    char *p = cstr(path, len), *argv[] = {"xdg-open", p, NULL};
    if (p) launch(argv);
    free(p);
}

typedef struct {
    uint64_t host;
    char *start;
} Pick;

// GTK or KDE's own dialog, whichever is installed.
static void *pick_thread(void *arg) {
    Pick *p = arg;
    char path[4097], *from = NULL;
    if (asprintf(&from, "--filename=%s/", p->start) >= 0) {
        char zen[8192], kde[8192];
        size_t z = 0, k = 0;
        const char *za[] = {"zenity", "--file-selection", "--directory", "--title=Choose a folder to scan", from};
        const char *ka[] = {"kdialog", "--title", "Choose a folder to scan", "--getexistingdirectory", p->start};
        for (int i = 0; i < 5; i++) {
            z += (size_t)snprintf(zen + z, sizeof zen - z, "%s", za[i]) + 1;
            k += (size_t)snprintf(kde + k, sizeof kde - k, "%s", ka[i]) + 1;
        }
        bool have_zenity = system("command -v zenity >/dev/null 2>&1") == 0;
        uint64_t n = have_zenity ? dk_run((uint8_t *)zen, z, (uint8_t *)path, 4096)
                                 : dk_run((uint8_t *)kde, k, (uint8_t *)path, 4096);
        while (n && path[n - 1] == '\n') n--;
        path[n] = 0;
        if (n) mail(strdup(path), p->host);
    }
    free(from);
    free(p->start);
    free(p);
    return NULL;
}

void dk_pick_folder(uint64_t host, const uint8_t *start_at, size_t len) {
    Pick *p = malloc(sizeof *p);
    pthread_t t;
    if (!p) return;
    *p = (Pick){host, cstr(start_at, len)};
    if (pthread_create(&t, NULL, pick_thread, p) == 0) pthread_detach(t);
}

// The Linux window host of `ui` exposes no hook for drag-and-drop or the Back button yet.
void dk_attach(uint64_t host) { (void)host; }
bool dk_take_back(void) { return false; }
