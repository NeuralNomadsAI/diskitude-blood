// Windows implementation of dk.h.
#include "dk.h"

#include <windows.h>
#include <shellapi.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <winioctl.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

void *blood_win_hwnd_for_host(uint64_t host);

// ---------------------------------------------------------------- text

// UTF-8 to a malloc'd NUL-terminated UTF-16 string with `extra` spare characters.
static wchar_t *wide(const uint8_t *s, size_t len, size_t extra) {
    int n = len ? MultiByteToWideChar(CP_UTF8, 0, (const char *)s, (int)len, NULL, 0) : 0;
    wchar_t *w = malloc(((size_t)n + extra + 1) * sizeof *w);
    if (!w) return NULL;
    if (n) MultiByteToWideChar(CP_UTF8, 0, (const char *)s, (int)len, w, n);
    w[n] = 0;
    return w;
}

static uint64_t narrow(const wchar_t *w, size_t n, uint8_t *out, size_t cap) {
    if (!n || !cap) return 0;
    return (uint64_t)WideCharToMultiByte(CP_UTF8, 0, w, (int)n, (char *)out, (int)cap, NULL, NULL);
}

// A path Win32 accepts whatever its length: `\\?\` is added past the classic MAX_PATH limit.
static wchar_t *wide_path(const uint8_t *s, size_t len, size_t extra) {
    wchar_t *w = wide(s, len, extra + 8);
    if (!w) return NULL;
    size_t n = wcslen(w);
    if (n < 230 || !wcsncmp(w, L"\\\\?\\", 4)) return w;
    if (!wcsncmp(w, L"\\\\", 2)) {
        memmove(w + 8, w + 2, (n - 1) * sizeof *w);
        memcpy(w, L"\\\\?\\UNC\\", 8 * sizeof *w);
    } else {
        memmove(w + 4, w, (n + 1) * sizeof *w);
        memcpy(w, L"\\\\?\\", 4 * sizeof *w);
    }
    return w;
}

// ---------------------------------------------------------------- volumes and paths

uint64_t dk_volumes(uint8_t *out, size_t cap) {
    // Ask for the letters instead of probing: touching a dead network drive can block for seconds.
    DWORD mask = GetLogicalDrives();
    uint64_t n = 0;
    for (int i = 0; i < 26 && n + 4 <= cap; i++) {
        wchar_t root[4] = {(wchar_t)(L'A' + i), L':', L'\\', 0};
        if (!(mask & (1u << i))) continue;
        UINT kind = GetDriveTypeW(root);
        if (kind == DRIVE_UNKNOWN || kind == DRIVE_NO_ROOT_DIR) continue;
        out[n++] = (uint8_t)('A' + i);
        out[n++] = ':';
        out[n++] = '\\';
        out[n++] = 0;
    }
    return n;
}

uint64_t dk_home(uint8_t *out, size_t cap) {
    wchar_t w[1024];
    DWORD n = GetEnvironmentVariableW(L"USERPROFILE", w, 1024);
    return n < 1024 ? narrow(w, n, out, cap) : 0;
}

uint64_t dk_exe_path(uint8_t *out, size_t cap) {
    wchar_t w[4096];
    DWORD n = GetModuleFileNameW(NULL, w, 4096);
    return n < 4096 ? narrow(w, n, out, cap) : 0;
}

uint64_t dk_absolute(const uint8_t *path, size_t len, uint8_t *out, size_t cap) {
    wchar_t *w = wide(path, len, 0), full[4096];
    DWORD n = w ? GetFullPathNameW(w, 4096, full, NULL) : 0;
    free(w);
    return n < 4096 ? narrow(full, n, out, cap) : 0;
}

uint64_t dk_fs_name(const uint8_t *path, size_t len, uint8_t *out, size_t cap) {
    wchar_t *w = wide(path, len, 0), root[1024], name[64];
    bool ok = w && GetVolumePathNameW(w, root, 1024) &&
              GetVolumeInformationW(root, NULL, 0, NULL, NULL, NULL, name, 64);
    free(w);
    return ok ? narrow(name, wcslen(name), out, cap) : 0;
}

static uint64_t disk(const uint8_t *path, size_t len, bool total) {
    ULARGE_INTEGER avail = {0}, all = {0};
    wchar_t *w = wide(path, len, 0);
    if (w) GetDiskFreeSpaceExW(w, &avail, &all, NULL);
    free(w);
    return total ? all.QuadPart : avail.QuadPart;
}
uint64_t dk_disk_free(const uint8_t *path, size_t len) { return disk(path, len, false); }
uint64_t dk_disk_total(const uint8_t *path, size_t len) { return disk(path, len, true); }

bool dk_is_volume_root(const uint8_t *p, size_t len) {
    return (len == 2 || (len == 3 && (p[2] == '\\' || p[2] == '/'))) && p[1] == ':';
}

bool dk_is_elevated(void) {
    HANDLE token;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) return false;
    TOKEN_ELEVATION e = {0};
    DWORD got;
    bool ok = GetTokenInformation(token, TokenElevation, &e, sizeof e, &got) && e.TokenIsElevated;
    CloseHandle(token);
    return ok;
}

static bool attrs(const uint8_t *path, size_t len, WIN32_FILE_ATTRIBUTE_DATA *d) {
    wchar_t *w = wide_path(path, len, 0);
    bool ok = w && GetFileAttributesExW(w, GetFileExInfoStandard, d);
    free(w);
    return ok;
}

uint32_t dk_kind(const uint8_t *path, size_t len) {
    WIN32_FILE_ATTRIBUTE_DATA d;
    if (!attrs(path, len, &d)) return DK_MISSING;
    // A junction or symlink counts as a file: its target belongs elsewhere.
    bool dir = (d.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) &&
               !(d.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT);
    return dir ? DK_DIR : DK_FILE;
}

uint64_t dk_size(const uint8_t *path, size_t len) {
    WIN32_FILE_ATTRIBUTE_DATA d;
    if (!attrs(path, len, &d) || (d.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) return 0;
    return ((uint64_t)d.nFileSizeHigh << 32) | d.nFileSizeLow;
}

uint64_t dk_head(const uint8_t *path, size_t len, uint8_t *out, size_t cap) {
    wchar_t *w = wide_path(path, len, 0);
    HANDLE h = w ? CreateFileW(w, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL) : INVALID_HANDLE_VALUE;
    free(w);
    if (h == INVALID_HANDLE_VALUE) return 0;
    DWORD got = 0;
    ReadFile(h, out, (DWORD)cap, &got, NULL);
    CloseHandle(h);
    return got;
}

// ---------------------------------------------------------------- directory listing

typedef struct {
    HANDLE find;
    WIN32_FIND_DATAW data;
    bool pending;
} Dir;

uint64_t dk_root_dev(const uint8_t *path, size_t len) {
    (void)path, (void)len;
    return 0;
}

uint64_t dk_dir_open(const uint8_t *path, size_t len, uint64_t root_dev) {
    (void)root_dev;
    Dir *d = malloc(sizeof *d);
    wchar_t *w = wide_path(path, len, 2);
    if (!d || !w) goto fail;
    size_t n = wcslen(w);
    if (n && w[n - 1] != L'\\' && w[n - 1] != L'/') w[n++] = L'\\';
    w[n++] = L'*';
    w[n] = 0;
    d->find = FindFirstFileExW(w, FindExInfoBasic, &d->data, FindExSearchNameMatch, NULL,
                               FIND_FIRST_EX_LARGE_FETCH);
    if (d->find == INVALID_HANDLE_VALUE) goto fail;
    free(w);
    d->pending = true;
    return (uint64_t)(uintptr_t)d;
fail:
    free(w);
    free(d);
    return 0;
}

uint64_t dk_dir_next(uint64_t dir, uint8_t *out, size_t cap) {
    Dir *d = (Dir *)(uintptr_t)dir;
    uint64_t n = 0;
    // One name takes at most 260 UTF-16 units, so 780 UTF-8 bytes.
    while (d->pending && n + DK_DIR_RECORD_HEAD + 780 <= cap) {
        const wchar_t *name = d->data.cFileName;
        DWORD a = d->data.dwFileAttributes;
        bool dot = name[0] == L'.' && (!name[1] || (name[1] == L'.' && !name[2]));
        if (!dot && !(a & FILE_ATTRIBUTE_REPARSE_POINT)) {
            uint8_t is_dir = (a & FILE_ATTRIBUTE_DIRECTORY) != 0;
            uint64_t size =
                is_dir ? 0 : ((uint64_t)d->data.nFileSizeHigh << 32) | d->data.nFileSizeLow;
            uint64_t link = 0;
            uint16_t len = (uint16_t)narrow(name, wcslen(name), out + n + DK_DIR_RECORD_HEAD, 780);
            memcpy(out + n, &size, 8);
            memcpy(out + n + 8, &link, 8);
            memcpy(out + n + 16, &len, 2);
            out[n + 18] = is_dir;
            n += DK_DIR_RECORD_HEAD + len;
        }
        d->pending = FindNextFileW(d->find, &d->data);
    }
    return n;
}

void dk_dir_close(uint64_t dir) {
    Dir *d = (Dir *)(uintptr_t)dir;
    FindClose(d->find);
    free(d);
}

// ---------------------------------------------------------------- raw NTFS volume

typedef struct {
    HANDLE h;
    wchar_t path[8];
    NTFS_VOLUME_DATA_BUFFER info;
    // Reading ahead: a ring of requests on an unbuffered handle, which keeps an SSD busy.
    HANDLE ahead;
    uint64_t *pieces;  // offset, length
    size_t count, sent, done;
    struct {
        OVERLAPPED ov;
        uint8_t *buf;
    } slot[DK_VOL_DEPTH];
} Volume;

uint64_t dk_vol_open(uint32_t drive) {
    wchar_t path[] = L"\\\\.\\X:";
    path[4] = (wchar_t)drive;
    HANDLE h = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                           NULL, OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, NULL);
    if (h == INVALID_HANDLE_VALUE) return GetLastError() == ERROR_ACCESS_DENIED ? DK_VOL_DENIED : 0;
    Volume *v = calloc(1, sizeof *v);
    DWORD got;
    if (!v || !DeviceIoControl(h, FSCTL_GET_NTFS_VOLUME_DATA, NULL, 0, &v->info, sizeof v->info, &got,
                               NULL)) {
        CloseHandle(h);
        free(v);
        return 0;
    }
    v->h = h;
    memcpy(v->path, path, sizeof path);
    return (uint64_t)(uintptr_t)v;
}

uint64_t dk_vol_info(uint64_t vol, uint32_t field) {
    const NTFS_VOLUME_DATA_BUFFER *i = &((Volume *)(uintptr_t)vol)->info;
    switch (field) {
        case 0: return i->BytesPerCluster;
        case 1: return i->BytesPerFileRecordSegment;
        case 2: return (uint64_t)i->MftValidDataLength.QuadPart;
        default: return (uint64_t)i->MftStartLcn.QuadPart;
    }
}

uint64_t dk_vol_record(uint64_t vol, uint64_t number, uint8_t *out, size_t cap) {
    Volume *v = (Volume *)(uintptr_t)vol;
    NTFS_FILE_RECORD_INPUT_BUFFER in = {.FileReferenceNumber.QuadPart = (LONGLONG)number};
    const size_t head = offsetof(NTFS_FILE_RECORD_OUTPUT_BUFFER, FileRecordBuffer);
    size_t size = head + v->info.BytesPerFileRecordSegment + 8;
    NTFS_FILE_RECORD_OUTPUT_BUFFER *rec = malloc(size);
    DWORD got;
    uint64_t n = 0;
    if (rec && DeviceIoControl(v->h, FSCTL_GET_NTFS_FILE_RECORD, &in, sizeof in, rec, (DWORD)size, &got,
                               NULL) &&
        rec->FileRecordLength <= cap && head + rec->FileRecordLength <= size) {
        n = rec->FileRecordLength;
        memcpy(out, rec->FileRecordBuffer, n);
    }
    free(rec);
    return n;
}

uint64_t dk_vol_read(uint64_t vol, uint64_t offset, uint8_t *out, size_t cap) {
    Volume *v = (Volume *)(uintptr_t)vol;
    OVERLAPPED at = {.Offset = (DWORD)offset, .OffsetHigh = (DWORD)(offset >> 32)};
    DWORD got = 0;
    return ReadFile(v->h, out, (DWORD)cap, &got, &at) ? got : 0;
}

static void vol_send(Volume *v) {
    size_t s = v->sent % DK_VOL_DEPTH;
    uint64_t at = v->pieces[v->sent * 2], len = v->pieces[v->sent * 2 + 1];
    HANDLE event = v->slot[s].ov.hEvent;
    v->slot[s].ov = (OVERLAPPED){.Offset = (DWORD)at, .OffsetHigh = (DWORD)(at >> 32), .hEvent = event};
    // A failure to start shows up as a failed result in dk_vol_next.
    if (!ReadFile(v->ahead, v->slot[s].buf, (DWORD)len, NULL, &v->slot[s].ov) && GetLastError() != ERROR_IO_PENDING) {
        v->slot[s].ov.Internal = (ULONG_PTR)-1;
        SetEvent(event);
    }
    v->sent++;
}

bool dk_vol_queue(uint64_t vol, const uint8_t *pieces, size_t len) {
    Volume *v = (Volume *)(uintptr_t)vol;
    v->ahead = CreateFileW(v->path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL,
                           OPEN_EXISTING, FILE_FLAG_OVERLAPPED | FILE_FLAG_NO_BUFFERING, NULL);
    v->pieces = malloc(len);
    if (v->ahead == INVALID_HANDLE_VALUE || !v->pieces) return false;
    memcpy(v->pieces, pieces, len);
    v->count = len / 16;
    for (size_t i = 0; i < DK_VOL_DEPTH; i++) {
        v->slot[i].buf = VirtualAlloc(NULL, DK_VOL_PIECE, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
        v->slot[i].ov.hEvent = CreateEventW(NULL, TRUE, FALSE, NULL);
        if (!v->slot[i].buf || !v->slot[i].ov.hEvent) return false;
    }
    while (v->sent < v->count && v->sent < DK_VOL_DEPTH) vol_send(v);
    return true;
}

uint64_t dk_vol_next(uint64_t vol, uint8_t *out, size_t cap) {
    Volume *v = (Volume *)(uintptr_t)vol;
    if (v->done == v->sent) return 0;
    size_t s = v->done % DK_VOL_DEPTH;
    uint64_t want = v->pieces[v->done * 2 + 1];
    DWORD got = 0;
    bool ok = GetOverlappedResult(v->ahead, &v->slot[s].ov, &got, TRUE) && got == want && got <= cap;
    if (ok) memcpy(out, v->slot[s].buf, got);
    v->done++;
    if (ok && v->sent < v->count) vol_send(v);
    return ok ? got : 0;
}

void dk_vol_close(uint64_t vol) {
    Volume *v = (Volume *)(uintptr_t)vol;
    if (v->ahead && v->ahead != INVALID_HANDLE_VALUE) {
        // The buffers belong to the disk until every request has ended.
        CancelIoEx(v->ahead, NULL);
        for (DWORD got; v->done < v->sent; v->done++)
            GetOverlappedResult(v->ahead, &v->slot[v->done % DK_VOL_DEPTH].ov, &got, TRUE);
        CloseHandle(v->ahead);
    }
    for (size_t i = 0; i < DK_VOL_DEPTH; i++) {
        if (v->slot[i].buf) VirtualFree(v->slot[i].buf, 0, MEM_RELEASE);
        if (v->slot[i].ov.hEvent) CloseHandle(v->slot[i].ov.hEvent);
    }
    free(v->pieces);
    CloseHandle(v->h);
    free(v);
}

// ---------------------------------------------------------------- live changes

typedef struct {
    HANDLE dir;
    OVERLAPPED ov;
    DWORD buf[16384];  // 64 KB, the most a network share accepts
} Watch;

static bool watch_arm(Watch *w) {
    return ReadDirectoryChangesW(w->dir, w->buf, sizeof w->buf, TRUE,
                                 FILE_NOTIFY_CHANGE_FILE_NAME | FILE_NOTIFY_CHANGE_DIR_NAME |
                                     FILE_NOTIFY_CHANGE_SIZE | FILE_NOTIFY_CHANGE_LAST_WRITE,
                                 NULL, &w->ov, NULL);
}

uint64_t dk_watch_open(const uint8_t *path, size_t len) {
    Watch *w = calloc(1, sizeof *w);
    wchar_t *p = wide_path(path, len, 0);
    if (!w || !p) goto fail;
    w->dir = CreateFileW(p, FILE_LIST_DIRECTORY, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                         NULL, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OVERLAPPED, NULL);
    if (w->dir == INVALID_HANDLE_VALUE) goto fail;
    w->ov.hEvent = CreateEventW(NULL, FALSE, FALSE, NULL);
    if (!w->ov.hEvent || !watch_arm(w)) {
        if (w->ov.hEvent) CloseHandle(w->ov.hEvent);
        CloseHandle(w->dir);
        goto fail;
    }
    free(p);
    return (uint64_t)(uintptr_t)w;
fail:
    free(p);
    free(w);
    return 0;
}

uint64_t dk_watch_next(uint64_t watch, uint32_t timeout_ms, uint8_t *out, size_t cap) {
    Watch *w = (Watch *)(uintptr_t)watch;
    if (WaitForSingleObject(w->ov.hEvent, timeout_ms) != WAIT_OBJECT_0) return 0;
    DWORD got = 0;
    uint64_t n = 0;
    if (GetOverlappedResult(w->dir, &w->ov, &got, FALSE) && got) {
        for (uint8_t *at = (uint8_t *)w->buf;;) {
            FILE_NOTIFY_INFORMATION *f = (FILE_NOTIFY_INFORMATION *)at;
            size_t chars = f->FileNameLength / sizeof(wchar_t);
            if (n + chars * 3 + 1 > cap) break;
            n += narrow(f->FileName, chars, out + n, cap - n - 1);
            out[n++] = 0;
            if (!f->NextEntryOffset) break;
            at += f->NextEntryOffset;
        }
    }
    watch_arm(w);
    return n;
}

void dk_watch_close(uint64_t watch) {
    Watch *w = (Watch *)(uintptr_t)watch;
    DWORD got;
    if (CancelIoEx(w->dir, &w->ov)) GetOverlappedResult(w->dir, &w->ov, &got, TRUE);
    CloseHandle(w->dir);
    CloseHandle(w->ov.hEvent);
    free(w);
}

// ---------------------------------------------------------------- desktop

uint64_t dk_trash(const uint8_t *path, size_t len, uint8_t *err, size_t cap) {
    wchar_t *w = wide(path, len, 1);
    if (!w) return 0;
    w[wcslen(w) + 1] = 0;  // the list ends with an empty string
    // FOF_WANTNUKEWARNING: Windows asks before deleting for good what the bin cannot hold.
    SHFILEOPSTRUCTW op = {.wFunc = FO_DELETE,
                          .pFrom = w,
                          .fFlags = FOF_ALLOWUNDO | FOF_NOCONFIRMATION | FOF_SILENT | FOF_NOERRORUI |
                                    FOF_WANTNUKEWARNING};
    int code = SHFileOperationW(&op);
    free(w);
    if (!code && !op.fAnyOperationsAborted) return 0;
    const char *why = code ? "Windows refused to move it to the Recycle Bin" : "Cancelled";
    size_t n = strlen(why) < cap ? strlen(why) : cap;
    memcpy(err, why, n);
    return n;
}

void dk_reveal(const uint8_t *path, size_t len) {
    wchar_t *w = wide(path, len, 0);
    if (!w) return;
    size_t size = wcslen(w) + 16;
    wchar_t *args = malloc(size * sizeof *args);
    if (args) {
        swprintf(args, size, L"/select,\"%ls\"", w);
        ShellExecuteW(NULL, L"open", L"explorer.exe", args, NULL, SW_SHOWNORMAL);
    }
    free(args);
    free(w);
}

void dk_open(const uint8_t *path, size_t len) {
    wchar_t *w = wide(path, len, 0);
    if (w) ShellExecuteW(NULL, L"open", w, NULL, NULL, SW_SHOWNORMAL);
    free(w);
}

bool dk_relaunch(const uint8_t *path, size_t len, bool admin) {
    wchar_t exe[4096];
    if (!GetModuleFileNameW(NULL, exe, 4096)) return false;
    wchar_t *w = wide(path, len, 0);
    wchar_t *args = w ? malloc((wcslen(w) + 4) * sizeof *args) : NULL;
    if (args) {
        // A path cannot contain a quote; only trailing backslashes (`D:\`) would escape ours.
        size_t n = wcslen(w);
        args[0] = 0;
        if (n) {
            args[0] = L'"';
            memcpy(args + 1, w, n * sizeof *w);
            if (w[n - 1] == L'\\') args[++n] = L'\\';
            args[n + 1] = L'"';
            args[n + 2] = 0;
        }
    }
    HINSTANCE r = ShellExecuteW(NULL, admin ? L"runas" : L"open", exe, args, NULL, SW_SHOWNORMAL);
    free(args);
    free(w);
    return (intptr_t)r > 32;
}

void dk_copy(const uint8_t *text, size_t len, uint64_t host) { blood_ui_clipboard_write(host, text, len); }
void dk_wake(uint64_t host) {
    if (host) blood_ui_post_event(host, DK_EV_TICK, 0, 0, 0);
}

static SRWLOCK g_mail_lock = SRWLOCK_INIT;
static wchar_t *g_mail;

static void mail(wchar_t *path, uint64_t host) {
    AcquireSRWLockExclusive(&g_mail_lock);
    free(g_mail);
    g_mail = path;
    ReleaseSRWLockExclusive(&g_mail_lock);
    dk_wake(host);
}

uint64_t dk_take_path(uint8_t *out, size_t cap) {
    AcquireSRWLockExclusive(&g_mail_lock);
    wchar_t *w = g_mail;
    g_mail = NULL;
    ReleaseSRWLockExclusive(&g_mail_lock);
    uint64_t n = w ? narrow(w, wcslen(w), out, cap) : 0;
    free(w);
    return n;
}

typedef struct {
    uint64_t host;
    HWND owner;
    wchar_t *start;
} Pick;

static DWORD WINAPI pick_thread(void *arg) {
    Pick *p = arg;
    IFileOpenDialog *dlg = NULL;
    CoInitializeEx(NULL, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    if (SUCCEEDED(CoCreateInstance(&CLSID_FileOpenDialog, NULL, CLSCTX_INPROC_SERVER,
                                   &IID_IFileOpenDialog, (void **)&dlg))) {
        IShellItem *item = NULL;
        IFileOpenDialog_SetOptions(dlg, FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM);
        IFileOpenDialog_SetTitle(dlg, L"Choose a folder to scan");
        if (p->start && p->start[0] &&
            SUCCEEDED(SHCreateItemFromParsingName(p->start, NULL, &IID_IShellItem, (void **)&item))) {
            IFileOpenDialog_SetFolder(dlg, item);
            IShellItem_Release(item);
        }
        if (SUCCEEDED(IFileOpenDialog_Show(dlg, p->owner)) &&
            SUCCEEDED(IFileOpenDialog_GetResult(dlg, &item))) {
            wchar_t *path = NULL;
            if (SUCCEEDED(IShellItem_GetDisplayName(item, SIGDN_FILESYSPATH, &path))) {
                mail(_wcsdup(path), p->host);
                CoTaskMemFree(path);
            }
            IShellItem_Release(item);
        }
        IFileOpenDialog_Release(dlg);
    }
    CoUninitialize();
    free(p->start);
    free(p);
    return 0;
}

void dk_pick_folder(uint64_t host, const uint8_t *start, size_t len) {
    Pick *p = malloc(sizeof *p);
    if (!p) return;
    *p = (Pick){host, blood_win_hwnd_for_host(host), wide(start, len, 0)};
    HANDLE t = CreateThread(NULL, 0, pick_thread, p, 0, NULL);
    if (t) CloseHandle(t);
}

static LONG g_back;
bool dk_take_back(void) { return InterlockedExchange(&g_back, 0) != 0; }

static LRESULT CALLBACK window_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp, UINT_PTR id, DWORD_PTR host) {
    (void)id;
    if (msg == WM_DROPFILES) {
        HDROP drop = (HDROP)wp;
        UINT n = DragQueryFileW(drop, 0, NULL, 0);
        wchar_t *w = malloc(((size_t)n + 1) * sizeof *w);
        if (w && DragQueryFileW(drop, 0, w, n + 1)) mail(w, host);
        else free(w);
        DragFinish(drop);
        return 0;
    }
    if (msg == WM_XBUTTONUP && GET_XBUTTON_WPARAM(wp) == XBUTTON1) {
        InterlockedExchange(&g_back, 1);
        dk_wake(host);
        return TRUE;
    }
    return DefSubclassProc(hwnd, msg, wp, lp);
}

void dk_attach(uint64_t host) {
    HWND hwnd = blood_win_hwnd_for_host(host);
    if (!hwnd || !SetWindowSubclass(hwnd, window_proc, 1, (DWORD_PTR)host)) return;
    // Explorer runs without administrator rights: let its drop messages through to us.
    ChangeWindowMessageFilterEx(hwnd, WM_DROPFILES, MSGFLT_ALLOW, NULL);
    ChangeWindowMessageFilterEx(hwnd, WM_COPYDATA, MSGFLT_ALLOW, NULL);
    ChangeWindowMessageFilterEx(hwnd, 0x0049 /* WM_COPYGLOBALDATA */, MSGFLT_ALLOW, NULL);
    DragAcceptFiles(hwnd, TRUE);
}

// ---------------------------------------------------------------- child processes

// Joins NUL-separated arguments into a command line. Ours never contain quotes; one ending in a
// backslash would escape its closing quote, so double it.
static wchar_t *command_line(const uint8_t *args, size_t len) {
    wchar_t *out = malloc((len * 2 + 64) * sizeof *out);
    if (!out) return NULL;
    size_t n = 0;
    for (size_t i = 0; i < len;) {
        size_t end = i;
        while (end < len && args[end]) end++;
        wchar_t *w = wide(args + i, end - i, 0);
        if (!w) break;
        size_t k = wcslen(w);
        if (n) out[n++] = L' ';
        out[n++] = L'"';
        memcpy(out + n, w, k * sizeof *w);
        n += k;
        if (k && w[k - 1] == L'\\') out[n++] = L'\\';
        out[n++] = L'"';
        free(w);
        i = end + 1;
    }
    out[n] = 0;
    return out;
}

static HANDLE start(const uint8_t *args, size_t len, HANDLE out) {
    wchar_t *cmd = command_line(args, len);
    if (!cmd) return NULL;
    STARTUPINFOW si = {.cb = sizeof si, .dwFlags = STARTF_USESTDHANDLES, .hStdOutput = out};
    PROCESS_INFORMATION pi = {0};
    bool ok = CreateProcessW(NULL, cmd, NULL, NULL, out != NULL, CREATE_NO_WINDOW, NULL, NULL, &si, &pi);
    free(cmd);
    if (!ok) return NULL;
    CloseHandle(pi.hThread);
    return pi.hProcess;
}

uint64_t dk_run(const uint8_t *args, size_t len, uint8_t *out, size_t cap) {
    SECURITY_ATTRIBUTES sa = {.nLength = sizeof sa, .bInheritHandle = TRUE};
    HANDLE r, w;
    if (!CreatePipe(&r, &w, &sa, 0)) return 0;
    SetHandleInformation(r, HANDLE_FLAG_INHERIT, 0);
    HANDLE child = start(args, len, w);
    CloseHandle(w);
    uint64_t n = 0;
    DWORD got, code = 1;
    while (n < cap && ReadFile(r, out + n, (DWORD)(cap - n), &got, NULL) && got) n += got;
    CloseHandle(r);
    if (!child) return 0;
    WaitForSingleObject(child, INFINITE);
    GetExitCodeProcess(child, &code);
    CloseHandle(child);
    return code ? 0 : n;
}

uint64_t dk_spawn(const uint8_t *args, size_t len) { return (uint64_t)(uintptr_t)start(args, len, NULL); }

int32_t dk_spawn_poll(uint64_t child) {
    HANDLE h = (HANDLE)(uintptr_t)child;
    if (WaitForSingleObject(h, 0) == WAIT_TIMEOUT) return -1;
    DWORD code = 1;
    GetExitCodeProcess(h, &code);
    CloseHandle(h);
    return code ? 1 : 0;
}

// Windows lets a running program be renamed, not overwritten: step aside, then take the name.
bool dk_swap_exe(const uint8_t *fresh, size_t len) {
    wchar_t exe[4096], old[4104];
    if (!GetModuleFileNameW(NULL, exe, 4096)) return false;
    swprintf(old, 4104, L"%ls.old", exe);
    wchar_t *w = wide(fresh, len, 0);
    DeleteFileW(old);
    bool ok = w && MoveFileExW(exe, old, 0);
    if (ok && !MoveFileExW(w, exe, 0)) {
        MoveFileExW(old, exe, 0);
        ok = false;
    }
    free(w);
    return ok;
}

void dk_remove(const uint8_t *path, size_t len) {
    wchar_t *w = wide(path, len, 0);
    if (w) DeleteFileW(w);
    free(w);
}

void dk_sleep(uint32_t ms) { Sleep(ms); }
void dk_exit(int32_t code) { ExitProcess((UINT)code); }
