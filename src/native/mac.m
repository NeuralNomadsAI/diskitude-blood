// macOS implementation of dk.h.
#include "dk.h"

#import <AppKit/AppKit.h>
#import <CoreServices/CoreServices.h>
#import <objc/runtime.h>
#include <mach-o/dyld.h>
#include <stdatomic.h>
#include <sys/mount.h>
#include <sys/stat.h>

void *blood_mac_nswindow(uint64_t host);

// "/" shows the read-only system volume; the user's files live on the Data volume joined to it.
static uint64_t dk_other_dev(void) {
    static uint64_t dev;
    static dispatch_once_t once;
    dispatch_once(&once, ^{
        struct stat root, data;
        if (lstat("/", &root) == 0 && lstat("/System/Volumes/Data", &data) == 0) dev = (uint64_t)data.st_dev;
    });
    return dev;
}

#include "posix.inc"

static NSString *str(const uint8_t *s, size_t len) {
    return [[NSString alloc] initWithBytes:s length:len encoding:NSUTF8StringEncoding];
}

uint64_t dk_volumes(uint8_t *out, size_t cap) {
    uint64_t n = 0;
    if (cap < 2) return 0;
    out[n++] = '/';
    out[n++] = 0;
    DIR *dir = opendir("/Volumes");
    for (struct dirent *e; dir && (e = readdir(dir));) {
        char path[1100];
        struct stat st;
        int k = snprintf(path, sizeof path, "/Volumes/%s", e->d_name);
        // Links such as "/Volumes/Macintosh HD" lead back to "/".
        if (e->d_name[0] == '.' || lstat(path, &st) != 0 || !S_ISDIR(st.st_mode)) continue;
        if (n + (uint64_t)k + 1 > cap) break;
        memcpy(out + n, path, (size_t)k + 1);
        n += (uint64_t)k + 1;
    }
    if (dir) closedir(dir);
    return n;
}

uint64_t dk_exe_path(uint8_t *out, size_t cap) {
    char raw[4096];
    uint32_t size = sizeof raw;
    if (_NSGetExecutablePath(raw, &size) != 0) return 0;
    char *full = realpath(raw, NULL);
    uint64_t n = put(full, out, cap);
    free(full);
    return n;
}

uint64_t dk_fs_name(const uint8_t *path, size_t len, uint8_t *out, size_t cap) {
    struct statfs s;
    char *p = cstr(path, len);
    bool ok = p && statfs(p, &s) == 0;
    free(p);
    return !ok ? 0 : put(strcmp(s.f_fstypename, "apfs") == 0 ? "APFS" : s.f_fstypename, out, cap);
}

// ---------------------------------------------------------------- live changes

typedef struct {
    FSEventStreamRef stream;
    dispatch_queue_t queue;
    dispatch_semaphore_t ready;
    pthread_mutex_t lock;
    char *root;
    uint8_t buf[1 << 18];
    size_t n;
} Watch;

static void on_events(ConstFSEventStreamRef stream, void *ctx, size_t count, void *paths,
                      const FSEventStreamEventFlags *flags, const FSEventStreamEventId *ids) {
    (void)stream, (void)flags, (void)ids;
    Watch *w = ctx;
    size_t root = strlen(w->root);
    if (root == 1) root = 0;  // "/"
    pthread_mutex_lock(&w->lock);
    for (size_t i = 0; i < count; i++) {
        const char *p = ((char **)paths)[i];
        size_t k = strlen(p);
        if (k <= root + 1 || strncmp(p, w->root, root) != 0) continue;
        p += root + 1;
        k -= root + 1;
        if (w->n + k + 1 > sizeof w->buf) break;
        memcpy(w->buf + w->n, p, k + 1);
        w->n += k + 1;
    }
    pthread_mutex_unlock(&w->lock);
    dispatch_semaphore_signal(w->ready);
}

uint64_t dk_watch_open(const uint8_t *path, size_t len) {
    @autoreleasepool {
        Watch *w = calloc(1, sizeof *w);
        if (!w) return 0;
        w->root = cstr(path, len);
        w->ready = dispatch_semaphore_create(0);
        w->queue = dispatch_queue_create("diskitude.watch", DISPATCH_QUEUE_SERIAL);
        pthread_mutex_init(&w->lock, NULL);
        FSEventStreamContext ctx = {.info = w};
        w->stream = FSEventStreamCreate(NULL, on_events, &ctx, (__bridge CFArrayRef) @[ str(path, len) ],
                                        kFSEventStreamEventIdSinceNow, 0.1,
                                        kFSEventStreamCreateFlagFileEvents | kFSEventStreamCreateFlagNoDefer);
        FSEventStreamSetDispatchQueue(w->stream, w->queue);
        FSEventStreamStart(w->stream);
        return (uint64_t)(uintptr_t)w;
    }
}

uint64_t dk_watch_next(uint64_t watch, uint32_t timeout_ms, uint8_t *out, size_t cap) {
    Watch *w = (Watch *)(uintptr_t)watch;
    if (dispatch_semaphore_wait(w->ready, dispatch_time(DISPATCH_TIME_NOW, timeout_ms * NSEC_PER_MSEC))) return 0;
    pthread_mutex_lock(&w->lock);
    uint64_t n = w->n <= cap ? w->n : 0;
    memcpy(out, w->buf, n);
    w->n = 0;
    pthread_mutex_unlock(&w->lock);
    return n;
}

void dk_watch_close(uint64_t watch) {
    Watch *w = (Watch *)(uintptr_t)watch;
    FSEventStreamStop(w->stream);
    FSEventStreamInvalidate(w->stream);
    FSEventStreamRelease(w->stream);
    dispatch_sync(w->queue, ^{});  // let a running callback finish
    w->queue = nil;
    w->ready = nil;
    free(w->root);
    free(w);
}

// ---------------------------------------------------------------- desktop

uint64_t dk_trash(const uint8_t *path, size_t len, uint8_t *err, size_t cap) {
    @autoreleasepool {
        NSError *e = nil;
        NSURL *url = [NSURL fileURLWithPath:str(path, len)];
        if ([NSFileManager.defaultManager trashItemAtURL:url resultingItemURL:nil error:&e]) return 0;
        uint64_t n = put((e.localizedDescription ?: @"macOS refused").UTF8String, err, cap);
        return n ? n : put("macOS refused", err, cap);
    }
}

void dk_reveal(const uint8_t *path, size_t len) {
    @autoreleasepool {
        [NSWorkspace.sharedWorkspace activateFileViewerSelectingURLs:@[ [NSURL fileURLWithPath:str(path, len)] ]];
    }
}

void dk_open(const uint8_t *path, size_t len) {
    @autoreleasepool {
        [NSWorkspace.sharedWorkspace openURL:[NSURL fileURLWithPath:str(path, len)]];
    }
}

void dk_pick_folder(uint64_t host, const uint8_t *start, size_t len) {
    NSString *from = str(start, len);
    dispatch_async(dispatch_get_main_queue(), ^{
        NSOpenPanel *p = [NSOpenPanel openPanel];
        p.canChooseDirectories = YES;
        p.canChooseFiles = NO;
        p.message = @"Choose a folder to scan";
        if (from.length) p.directoryURL = [NSURL fileURLWithPath:from];
        [p beginWithCompletionHandler:^(NSModalResponse r) {
            if (r == NSModalResponseOK && p.URL) mail(strdup(p.URL.fileSystemRepresentation), host);
        }];
    });
}

// The window hands drag messages it does not answer to its delegate, so teach the delegate two.
static uint64_t g_drop_host;
static NSDragOperation drag_entered(id self, SEL _cmd, id<NSDraggingInfo> info) {
    (void)self, (void)_cmd, (void)info;
    return NSDragOperationCopy;
}
static BOOL drag_drop(id self, SEL _cmd, id<NSDraggingInfo> info) {
    (void)self, (void)_cmd;
    NSArray<NSURL *> *urls = [info.draggingPasteboard readObjectsForClasses:@[ NSURL.class ]
                                                                    options:@{NSPasteboardURLReadingFileURLsOnlyKey : @YES}];
    if (!urls.count) return NO;
    mail(strdup(urls[0].fileSystemRepresentation), g_drop_host);
    return YES;
}

static _Atomic bool g_back;
bool dk_take_back(void) { return atomic_exchange(&g_back, false); }

void dk_attach(uint64_t host) {
    [NSEvent addLocalMonitorForEventsMatchingMask:NSEventMaskOtherMouseUp
                                          handler:^NSEvent *(NSEvent *e) {
                                              if (e.buttonNumber != 3) return e;
                                              g_back = true;
                                              dk_wake(host);
                                              return nil;
                                          }];
    NSWindow *w = (__bridge NSWindow *)blood_mac_nswindow(host);
    if (!w.delegate) return;
    g_drop_host = host;
    Class c = object_getClass(w.delegate);
    class_addMethod(c, @selector(draggingEntered:), (IMP)drag_entered, "Q@:@");
    class_addMethod(c, @selector(performDragOperation:), (IMP)drag_drop, "c@:@");
    [w registerForDraggedTypes:@[ NSPasteboardTypeFileURL ]];
}
