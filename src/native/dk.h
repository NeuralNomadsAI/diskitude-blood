// The whole OS surface of diskitude-blood. Blood does the rest.
//
// Every string is UTF-8 passed as (pointer, length), never NUL-terminated. Functions that return
// text write at most `cap` bytes to `out` and return the byte count (0 = nothing).
// Everything here may be called from any thread unless it says otherwise.
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

// --- volumes and paths
uint64_t dk_volumes(uint8_t *out, size_t cap);  // NUL-separated paths
uint64_t dk_home(uint8_t *out, size_t cap);
uint64_t dk_exe_path(uint8_t *out, size_t cap);
uint64_t dk_absolute(const uint8_t *path, size_t len, uint8_t *out, size_t cap);
uint64_t dk_fs_name(const uint8_t *path, size_t len, uint8_t *out, size_t cap);
uint64_t dk_disk_free(const uint8_t *path, size_t len);
uint64_t dk_disk_total(const uint8_t *path, size_t len);
bool dk_is_volume_root(const uint8_t *path, size_t len);
bool dk_is_elevated(void);

// 0 = missing, 1 = file, 2 = directory. Links are not followed.
#define DK_MISSING 0u
#define DK_FILE 1u
#define DK_DIR 2u
uint32_t dk_kind(const uint8_t *path, size_t len);
uint64_t dk_size(const uint8_t *path, size_t len);
uint64_t dk_head(const uint8_t *path, size_t len, uint8_t *out, size_t cap);  // first bytes of a file

// --- directory listing
// `dk_dir_next` fills `out` with whole records and returns their total size, 0 at the end:
//   u64 size, u64 link (0, or an identity shared by every hard link of the file),
//   u16 name_len, u8 is_dir, name bytes
#define DK_DIR_RECORD_HEAD 19u
uint64_t dk_root_dev(const uint8_t *path, size_t len);  // POSIX: stay on this device
uint64_t dk_dir_open(const uint8_t *path, size_t len, uint64_t root_dev);
uint64_t dk_dir_next(uint64_t dir, uint8_t *out, size_t cap);
void dk_dir_close(uint64_t dir);

// --- raw NTFS volume (Windows; `dk_vol_open` returns 0 elsewhere)
#define DK_VOL_DENIED 1u  // also returned by dk_vol_open when administrator rights are missing
uint64_t dk_vol_open(uint32_t drive);
uint64_t dk_vol_info(uint64_t vol, uint32_t field);  // 0 cluster, 1 record, 2 $MFT bytes, 3 $MFT LCN
uint64_t dk_vol_record(uint64_t vol, uint64_t number, uint8_t *out, size_t cap);
uint64_t dk_vol_read(uint64_t vol, uint64_t offset, uint8_t *out, size_t cap);
// Reads many places in order, several at a time. `pieces` holds u64 pairs (offset, length), each at
// most DK_VOL_PIECE; dk_vol_next then returns them one by one, 0 at the end or on an error.
#define DK_VOL_PIECE (2u << 20)
#define DK_VOL_DEPTH 8
bool dk_vol_queue(uint64_t vol, const uint8_t *pieces, size_t len);
uint64_t dk_vol_next(uint64_t vol, uint8_t *out, size_t cap);
void dk_vol_close(uint64_t vol);

// --- live changes: NUL-separated paths relative to the root, 0 on timeout
uint64_t dk_watch_open(const uint8_t *path, size_t len);
uint64_t dk_watch_next(uint64_t watch, uint32_t timeout_ms, uint8_t *out, size_t cap);
void dk_watch_close(uint64_t watch);

// --- desktop
uint64_t dk_trash(const uint8_t *path, size_t len, uint8_t *err, size_t cap);  // error text, 0 = done
void dk_reveal(const uint8_t *path, size_t len);
void dk_open(const uint8_t *path, size_t len);
bool dk_relaunch(const uint8_t *path, size_t len, bool admin);
void dk_copy(const uint8_t *text, size_t len, uint64_t host);
// Folders chosen in the dialog or dropped on the window arrive in one mailbox.
void dk_pick_folder(uint64_t host, const uint8_t *start, size_t len);
void dk_attach(uint64_t host);  // UI thread: accept drops and the Back button
uint64_t dk_take_path(uint8_t *out, size_t cap);
bool dk_take_back(void);  // the mouse's Back button was pressed
void dk_wake(uint64_t host);

// --- child processes (self-update runs the system curl); `args` is NUL-separated
uint64_t dk_run(const uint8_t *args, size_t len, uint8_t *out, size_t cap);  // stdout, 0 on failure
uint64_t dk_spawn(const uint8_t *args, size_t len);
int32_t dk_spawn_poll(uint64_t child);  // -1 running, else exit code (and the handle is gone)
bool dk_swap_exe(const uint8_t *fresh, size_t len);  // put `fresh` in place of the running program
void dk_remove(const uint8_t *path, size_t len);
void dk_sleep(uint32_t ms);
void dk_exit(int32_t code);

// --- from the `ui` package's native host
uint64_t blood_ui_post_event(uint64_t host, uint64_t kind, uint64_t mods, int64_t a, int64_t b);
uint64_t blood_ui_clipboard_write(uint64_t host, const uint8_t *text, size_t len);
#define DK_EV_TICK 1u
