/* Offline Downloads for Windows 11 (ported from stremio-origin/android-phone).
   - Saves to the current installed folder (<exe_dir>\downloads) or a user-chosen folder.
   - Asks the user for the download location before the very first download.
   - Checks available disk space before starting (and after Content-Length arrives).
   - Uses clean, sanitized filenames so files are easy to browse in Windows Explorer.
   - Supports HTTP(S) resume (Range requests) and P2P torrents via libsbengine.dll. */
#ifndef SB_DOWNLOADS_H
#define SB_DOWNLOADS_H

#include "core/stremio.h"
#include <stddef.h>

enum {
  DL_QUEUED = 0,
  DL_RUNNING = 1,
  DL_DONE = 2,
  DL_FAILED = 3,
  DL_PAUSED = 4,
  DL_CHOOSING = 5,
  DL_NOSTREAM = 6
};

typedef struct {
  char id[SB_ID];
  char type[16];
  char vid[SB_VID];
  char name[256];
  char ep[200];
  char poster[512];
  char bg[512];
  char url[SB_URL_MAX];
  char file[600];
  char info[900];
  char err[200];
  char gid[48];     /* task id in libprismdl.dll (empty when using plain HTTP worker) */
  long long size;   /* total expected bytes (0 if unknown yet) */
  long long got;    /* bytes written to disk */
  long long speed;  /* smoothed bytes/sec */
  int conns;        /* active parallel connections (Prism engine) */
  int state;        /* DL_* */
} Dl;

void dl_init(void);
void dl_tick(void);

/* Folder & disk space management */
void dl_default_dir(char *out, size_t cap);   /* <installed_exe_dir>\downloads */
void dl_dir(char *out, size_t cap);           /* active download dir (custom or default) */
int  dl_set_dir(const char *path);            /* sets dlDir & dlDirAsked=1, creates dir */
int  dl_dir_asked(void);                      /* 1 once user confirmed/chose folder */
int  dl_pick_folder(void);                    /* opens native Windows folder picker; 1 if changed */
void dl_open_folder(void);                    /* opens active download folder in Explorer */
void dl_reveal_file(int i);                   /* selects downloaded file in Explorer */
long long dl_free_bytes(const char *dir);     /* free bytes on target volume (-1 unknown) */
void dl_fmt_bytes(long long b, char *out, size_t cap);

/* Queue & actions */
int  dl_count(void);
const Dl *dl_get(int i);
int  dl_active(void);
int  dl_find(const char *id, const char *vid);
int  dl_state(const char *id, const char *vid, float *prog); /* -1 if absent */
int  dl_local_has(const char *id, const char *vid);
int  dl_done_any(const char *id);
long long dl_bytes(void);

int  dl_add_stream(const Item *it, const char *vid, const char *ep, const Stream *s);
int  dl_is_torrent(const Stream *s);
int  dl_is_hls(const Stream *s);
int  dl_copy_magnet(const Stream *s, const char *title);
void dl_download_auto(const Item *it, const char *vid, const char *ep);
void dl_pause(int i);
void dl_retry(int i);
void dl_remove(int i, int deleteFile);
void dl_clear_done(int deleteFiles);
void dl_play(int i);

/* Local file playback helper (returns 1 if a completed download exists for id/vid) */
int  dl_local_stream(const char *id, const char *vid, Stream *out);

#endif
