/* Offline Downloads for Windows 11 (ported from stremio-origin/android-phone). */
#include "core/downloads.h"
#include "../tools/prismdl/prismdl.h"
#include <dlfcn.h>
#include "core/app.h"
#include "core/best.h"
#include "core/i18n.h"
#include "core/json.h"
#include "core/net.h"
#include "core/p2p.h"
#include "core/store.h"
#include "core/stremio.h"
#include "screens/streams.h"
#include "ui/sound.h"
#include <SDL2/SDL.h>
#include <ctype.h>
#include <errno.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <shellapi.h>
#include <shlobj.h>
#include <direct.h>
#include <io.h>
#endif

#define MAXD 64
#define NL 4
#define DL_MARGIN_BYTES (100LL * 1024 * 1024) /* 100 MB safety buffer */
#define DL_MIN_UNKNOWN_BYTES (512LL * 1024 * 1024) /* 512 MB if size unknown */
#define DL_MIN_VALID_BYTES (100LL * 1024 * 1024) /* < 100 MB completed file triggers retry prompt */

typedef struct {
  volatile int busy, stop, done, status;
  volatile long long got, total;
  volatile int diskFull;
  int idx;
  int hop206;
  char url[SB_URL_MAX];
  char file[600];
  char dir[600];
  char err[200];
  FILE *wf;
} Wk;

typedef struct {
  int on, idx, tok, tries;
  char url[600];
} Td;

static Dl D[MAXD];
static int nd, loaded;
static Wk WK[NL];
static Td TDL[NL];
static double savedAt;
static double tdWait;
static int qIdx[MAXD], qN, qAt, qBusy;
static const prismdl_api *P_;
static int pTried;
static int pLastConns = -1;

static int dl_conns(void) {
  int n = atoi(store_get("dlConns", "8"));
  if (n < 1) n = 1;
  if (n > 32) n = 32;
  return n;
}

static int ensure_dir_recursive(const char *path);

static const prismdl_api *prism_eng(void) {
  int cn = dl_conns();
  if (pTried) {
    if (P_ && cn != pLastConns) {
      char sd[700];
      snprintf(sd, sizeof sd, "%s\\prismdl", store_data_dir());
      P_->start(sd, cn);
      pLastConns = cn;
    }
    return P_;
  }
  pTried = 1;
  const char *names[] = { "libprismdl.dll", "build\\win\\libprismdl.dll", "prismdl.dll" };
  void *h = NULL;
  for (int i = 0; i < 3 && !h; i++) h = dlopen(names[i], RTLD_NOW);
  if (!h) {
    fprintf(stderr, "[dl] no libprismdl.dll (%s): using built-in HTTP worker\n", dlerror());
    return NULL;
  }
  prismdl_get_fn g = (prismdl_get_fn)dlsym(h, "prismdl_get");
  const prismdl_api *a = g ? g() : NULL;
  if (!a || a->api() != PRISMDL_API_VERSION) {
    fprintf(stderr, "[dl] libprismdl.dll ABI mismatch\n");
    return NULL;
  }
  char sd[700];
  snprintf(sd, sizeof sd, "%s\\prismdl", store_data_dir());
  ensure_dir_recursive(sd);
  if (a->start(sd, cn) != 0) {
    fprintf(stderr, "[dl] libprismdl.dll failed to start\n");
    return NULL;
  }
  pLastConns = cn;
  P_ = a;
  fprintf(stderr, "[dl] loaded Prism engine: %s (%d connections/file)\n", a->version(), cn);
  return P_;
}

/* ---- helpers ---- */

static int is_p2p(const Dl *d) { return !strncmp(d->url, "p2p://", 6); }

static int store_bool_d(const char *k, int def) {
  const char *v = store_get(k, def ? "true" : "false");
  return v && (!strcmp(v, "true") || !strcmp(v, "1"));
}

static int at_once(void) {
  int n = atoi(store_get("dlAtOnce", "2"));
  if (n < 1) n = 1;
  if (n > NL) n = NL;
  return n;
}

void dl_fmt_bytes(long long b, char *out, size_t cap) {
  if (b < 0) b = 0;
  if (b >= 1000000000LL) snprintf(out, cap, "%.1f GB", b / 1e9);
  else if (b >= 1000000LL) snprintf(out, cap, "%.0f MB", b / 1e6);
  else if (b >= 1000LL) snprintf(out, cap, "%.0f KB", b / 1e3);
  else snprintf(out, cap, "%lld B", b);
}

static int ensure_dir_recursive(const char *path) {
  if (!path || !*path) return 0;
  char tmp[600];
  snprintf(tmp, sizeof tmp, "%s", path);
  size_t len = strlen(tmp);
  while (len > 3 && (tmp[len - 1] == '\\' || tmp[len - 1] == '/')) tmp[--len] = 0;
  for (char *p = tmp + 1; *p; p++) {
    if (*p == '\\' || *p == '/') {
      char c = *p;
      *p = 0;
#ifdef _WIN32
      if (!(len >= 2 && tmp[1] == ':' && p == tmp + 2))
        CreateDirectoryA(tmp, NULL);
#else
      mkdir(tmp, 0755);
#endif
      *p = c;
    }
  }
#ifdef _WIN32
  CreateDirectoryA(tmp, NULL);
  DWORD attr = GetFileAttributesA(tmp);
  return attr != INVALID_FILE_ATTRIBUTES && (attr & FILE_ATTRIBUTE_DIRECTORY);
#else
  return mkdir(tmp, 0755) == 0 || errno == EEXIST;
#endif
}

void dl_default_dir(char *out, size_t cap) {
#ifdef _WIN32
  char exe[MAX_PATH] = "";
  DWORD n = GetModuleFileNameA(NULL, exe, sizeof exe);
  if (n > 0 && n < sizeof exe) {
    char *sl = strrchr(exe, '\\');
    if (!sl) sl = strrchr(exe, '/');
    if (sl) {
      *sl = 0;
      snprintf(out, cap, "%s\\downloads", exe);
      return;
    }
  }
#endif
  snprintf(out, cap, "%s/downloads", store_data_dir());
}

void dl_dir(char *out, size_t cap) {
  const char *u = store_get("dlDir", "");
  if (u && *u) {
    ensure_dir_recursive(u);
    snprintf(out, cap, "%s", u);
    return;
  }
  dl_default_dir(out, cap);
  ensure_dir_recursive(out);
}

int dl_dir_asked(void) {
  return store_bool_d("dlDirAsked", 0);
}

int dl_set_dir(const char *path) {
  if (!path || !*path) return 0;
  if (!ensure_dir_recursive(path)) {
    toast(T("Could not create download folder"), 2600, NULL);
    return 0;
  }
  store_set("dlDir", path);
  store_set("dlDirAsked", "true");
  store_flush();
  return 1;
}

long long dl_free_bytes(const char *dir) {
  if (!dir || !*dir) return -1;
  ensure_dir_recursive(dir);
#ifdef _WIN32
  ULARGE_INTEGER avail, total, freeTotal;
  if (GetDiskFreeSpaceExA(dir, &avail, &total, &freeTotal))
    return (long long)avail.QuadPart;
  /* Fallback to drive root (e.g. "C:\") */
  if (strlen(dir) >= 3 && dir[1] == ':') {
    char root[4] = { dir[0], ':', '\\', 0 };
    if (GetDiskFreeSpaceExA(root, &avail, &total, &freeTotal))
      return (long long)avail.QuadPart;
  }
  return -1;
#else
  (void)dir;
  return store_free_bytes();
#endif
}

int dl_pick_folder(void) {
#ifdef _WIN32
  char cur[600];
  dl_dir(cur, sizeof cur);
  wchar_t wcur[MAX_PATH] = {0};
  MultiByteToWideChar(CP_UTF8, 0, cur, -1, wcur, MAX_PATH);

  HRESULT hrCo = CoInitializeEx(NULL, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
  IFileOpenDialog *pfd = NULL;
  int picked = 0;
  char result[600] = "";

  HRESULT hr = CoCreateInstance(&CLSID_FileOpenDialog, NULL, CLSCTX_INPROC_SERVER,
                                &IID_IFileOpenDialog, (void **)&pfd);
  if (SUCCEEDED(hr) && pfd) {
    DWORD opts = 0;
    pfd->lpVtbl->GetOptions(pfd, &opts);
    pfd->lpVtbl->SetOptions(pfd, opts | FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM | FOS_NOCHANGEDIR);
    pfd->lpVtbl->SetTitle(pfd, L"Choose Download Folder for Stremio Origin");

    IShellItem *psiInit = NULL;
    if (wcur[0] && SUCCEEDED(SHCreateItemFromParsingName(wcur, NULL, &IID_IShellItem, (void **)&psiInit))) {
      pfd->lpVtbl->SetFolder(pfd, psiInit);
      psiInit->lpVtbl->Release(psiInit);
    }

    HWND owner = GetForegroundWindow();
    if (SUCCEEDED(pfd->lpVtbl->Show(pfd, owner))) {
      IShellItem *psiRes = NULL;
      if (SUCCEEDED(pfd->lpVtbl->GetResult(pfd, &psiRes)) && psiRes) {
        PWSTR wpath = NULL;
        if (SUCCEEDED(psiRes->lpVtbl->GetDisplayName(psiRes, SIGDN_FILESYSPATH, &wpath)) && wpath) {
          WideCharToMultiByte(CP_UTF8, 0, wpath, -1, result, sizeof result, NULL, NULL);
          CoTaskMemFree(wpath);
          picked = result[0] != 0;
        }
        psiRes->lpVtbl->Release(psiRes);
      }
    }
    pfd->lpVtbl->Release(pfd);
  }
  if (SUCCEEDED(hrCo)) CoUninitialize();

  if (picked) {
    if (dl_set_dir(result)) {
      char msg[700];
      snprintf(msg, sizeof msg, "Downloads folder set to %s", result);
      toast(msg, 2600, NULL);
      return 1;
    }
  }
  return 0;
#else
  return 0;
#endif
}

static int ensure_dir_prompt(void) {
  if (dl_dir_asked()) return 1;
#ifdef _WIN32
  char defDir[600];
  dl_default_dir(defDir, sizeof defDir);
  char msg[1024];
  snprintf(msg, sizeof msg,
           "Where should Stremio Origin save downloaded videos?\n\n"
           "Yes — Save in the installed folder:\n%s\n\n"
           "No — Choose another folder...\n\n"
           "You can change this anytime in Settings -> Downloads.",
           defDir);
  wchar_t wmsg[1024];
  MultiByteToWideChar(CP_UTF8, 0, msg, -1, wmsg, 1024);
  int r = MessageBoxW(GetForegroundWindow(), wmsg, L"Stremio Origin — Download Location",
                      MB_YESNOCANCEL | MB_ICONQUESTION | MB_TOPMOST | MB_SETFOREGROUND);
  if (r == IDYES) {
    return dl_set_dir(defDir);
  } else if (r == IDNO) {
    if (dl_pick_folder()) return 1;
    return 0;
  }
  return 0;
#else
  return 1;
#endif
}

void dl_open_folder(void) {
  char dir[600];
  dl_dir(dir, sizeof dir);
#ifdef _WIN32
  ShellExecuteA(NULL, "explore", dir, NULL, NULL, SW_SHOWNORMAL);
#endif
}

void dl_reveal_file(int i) {
  if (i < 0 || i >= nd || !D[i].file[0]) {
    dl_open_folder();
    return;
  }
#ifdef _WIN32
  struct stat st;
  if (stat(D[i].file, &st) == 0) {
    char args[700];
    snprintf(args, sizeof args, "/select,\"%s\"", D[i].file);
    ShellExecuteA(NULL, "open", "explorer.exe", args, NULL, SW_SHOWNORMAL);
    return;
  }
#endif
  dl_open_folder();
}

/* ---- persistence ---- */

static void save(void) {
  cJSON *a = cJSON_CreateArray();
  for (int i = 0; i < nd; i++) {
    Dl *d = &D[i];
    cJSON *o = cJSON_CreateObject();
    cJSON_AddStringToObject(o, "id", d->id);
    cJSON_AddStringToObject(o, "type", d->type);
    cJSON_AddStringToObject(o, "vid", d->vid);
    cJSON_AddStringToObject(o, "name", d->name);
    cJSON_AddStringToObject(o, "ep", d->ep);
    cJSON_AddStringToObject(o, "poster", d->poster);
    cJSON_AddStringToObject(o, "bg", d->bg);
    cJSON_AddStringToObject(o, "url", d->url);
    cJSON_AddStringToObject(o, "file", d->file);
    cJSON_AddStringToObject(o, "info", d->info);
    cJSON_AddStringToObject(o, "err", d->err);
    cJSON_AddStringToObject(o, "gid", d->gid);
    cJSON_AddNumberToObject(o, "size", (double)d->size);
    cJSON_AddNumberToObject(o, "got", (double)d->got);
    cJSON_AddNumberToObject(o, "state", d->state == DL_RUNNING ? DL_QUEUED : d->state);
    cJSON_AddItemToArray(a, o);
  }
  store_set_node("downloads", a);
  store_flush();
  savedAt = app_now();
}

static void q_push(int i);
static void q_next(void);

static void load(void) {
  if (loaded) return;
  loaded = 1;
  const cJSON *a = store_node("downloads"), *o;
  nd = 0;
  cJSON_ArrayForEach(o, a) {
    if (nd >= MAXD) break;
    Dl *d = &D[nd++];
    memset(d, 0, sizeof *d);
    snprintf(d->id, sizeof d->id, "%s", js_str(o, "id", ""));
    snprintf(d->type, sizeof d->type, "%s", js_str(o, "type", "movie"));
    snprintf(d->vid, sizeof d->vid, "%s", js_str(o, "vid", ""));
    snprintf(d->name, sizeof d->name, "%s", js_str(o, "name", ""));
    snprintf(d->ep, sizeof d->ep, "%s", js_str(o, "ep", ""));
    snprintf(d->poster, sizeof d->poster, "%s", js_str(o, "poster", ""));
    snprintf(d->bg, sizeof d->bg, "%s", js_str(o, "bg", ""));
    snprintf(d->url, sizeof d->url, "%s", js_str(o, "url", ""));
    snprintf(d->file, sizeof d->file, "%s", js_str(o, "file", ""));
    snprintf(d->info, sizeof d->info, "%s", js_str(o, "info", ""));
    snprintf(d->err, sizeof d->err, "%s", js_str(o, "err", ""));
    snprintf(d->gid, sizeof d->gid, "%s", js_str(o, "gid", ""));
    d->size = (long long)js_num(o, "size", 0);
    d->got = (long long)js_num(o, "got", 0);
    d->state = (int)js_num(o, "state", DL_QUEUED);
    if (d->state == DL_CHOOSING) q_push(nd - 1);
  }
}

void dl_init(void) { load(); }

/* ---- sanitized Explorer-friendly filename ---- */

static void sanitize_name(const char *in, char *out, size_t cap) {
  size_t j = 0;
  for (size_t i = 0; in[i] && j + 1 < cap; i++) {
    unsigned char c = (unsigned char)in[i];
    if (c < 32 || c == '<' || c == '>' || c == ':' || c == '"' ||
        c == '/' || c == '\\' || c == '|' || c == '?' || c == '*') {
      if (j > 0 && out[j - 1] != ' ') out[j++] = ' ';
    } else {
      out[j++] = (char)c;
    }
  }
  while (j > 0 && (out[j - 1] == ' ' || out[j - 1] == '.')) j--;
  out[j] = 0;
}

static void build_file_path(Dl *d) {
  if (d->file[0]) return;
  char dir[600];
  dl_dir(dir, sizeof dir);

  const char *ext = "mkv";
  if (strcasestr(d->url, ".mp4") || strcasestr(d->url, ".m3u8") || strcasestr(d->url, ".mpd") || strcasestr(d->url, "/hls/")) ext = "mp4";
  else if (strcasestr(d->url, ".avi")) ext = "avi";
  else if (strcasestr(d->url, ".webm")) ext = "webm";
  else if (strcasestr(d->url, ".mov")) ext = "mov";

  char base[300] = "";
  char nameClean[180] = "";
  char epClean[100] = "";
  sanitize_name(d->name, nameClean, sizeof nameClean);
  if (!nameClean[0]) snprintf(nameClean, sizeof nameClean, "%s", d->id);

  if (d->ep[0]) {
    sanitize_name(d->ep, epClean, sizeof epClean);
    snprintf(base, sizeof base, "%s - %s", nameClean, epClean);
  } else {
    snprintf(base, sizeof base, "%s", nameClean);
  }

  /* Cap base length so full path stays well under MAX_PATH */
  if (strlen(base) > 140) base[140] = 0;

  char candidate[600];
  for (int n = 0; n < 100; n++) {
    if (n == 0)
      snprintf(candidate, sizeof candidate, "%s\\%s.%s", dir, base, ext);
    else
      snprintf(candidate, sizeof candidate, "%s\\%s (%d).%s", dir, base, n + 1, ext);
    int used = 0;
    for (int i = 0; i < nd; i++) {
      if (&D[i] != d && !strcasecmp(D[i].file, candidate)) { used = 1; break; }
    }
    if (!used) {
      snprintf(d->file, sizeof d->file, "%s", candidate);
      return;
    }
  }
  snprintf(d->file, sizeof d->file, "%s\\%s.%s", dir, base, ext);
}

/* ---- disk space check ---- */

static int check_disk_space(const char *dir, long long total, long long have, char *errOut, size_t errCap) {
  long long avail = dl_free_bytes(dir);
  if (avail < 0) return 1; /* unknown: allow attempt */
  long long need = (total > have) ? (total - have) + DL_MARGIN_BYTES : DL_MIN_UNKNOWN_BYTES;
  if (avail < need) {
    char needS[32], availS[32];
    dl_fmt_bytes(need, needS, sizeof needS);
    dl_fmt_bytes(avail, availS, sizeof availS);
    snprintf(errOut, errCap, "Not enough disk space (need %s, %s free)", needS, availS);
    return 0;
  }
  return 1;
}

/* ---- HTTP worker ---- */

static void on_hdr(const char *line, void *ud) {
  Wk *w = ud;
  if (!strncmp(line, "HTTP/", 5)) {
    const char *sp = strchr(line, ' ');
    w->hop206 = sp && atoi(sp + 1) == 206;
    return;
  }
  if (!strncasecmp(line, "Content-Type:", 13)) {
    if (strcasestr(line + 13, "bittorrent") || strcasestr(line + 13, "x-torrent")) {
      w->status = -5;
      snprintf(w->err, sizeof w->err, "%s", "Torrent (.torrent) link copied \xe2\x80\x94 download from your own torrent downloader");
      return;
    }
    if (strcasestr(line + 13, "mpegurl") || strcasestr(line + 13, "dash+xml")) {
      w->status = -6;
      snprintf(w->err, sizeof w->err, "%s", "This stream (HLS) doesn't support downloading \xe2\x80\x94 please choose another source");
      return;
    }
  }
  if (!strncasecmp(line, "Content-Range:", 14)) {
    const char *sl = strrchr(line, '/');
    if (sl && sl[1] != '*') w->total = atoll(sl + 1);
  } else if (!strncasecmp(line, "Content-Length:", 15) && !w->hop206) {
    w->total = atoll(line + 15);
  }
}

static int on_body(const unsigned char *p, size_t n, void *ud) {
  Wk *w = ud;
  if (w->stop || w->status == -5 || w->status == -6) return 0;
  if (!p || !n) return 1;

  /* Re-check disk space once we learn total size from HTTP headers */
  if (w->total > 0 && w->got == 0 && !w->diskFull) {
    char ebuf[200];
    if (!check_disk_space(w->dir, w->total, 0, ebuf, sizeof ebuf)) {
      w->diskFull = 1;
      w->status = -4;
      snprintf(w->err, sizeof w->err, "%s", ebuf);
      return 0;
    }
  }

  /* If server ignored Range and sent 200 OK whole file, restart from 0 */
  if (!w->hop206 && w->got > 0) {
    fflush(w->wf);
#ifdef _WIN32
    if (_chsize_s(_fileno(w->wf), 0) == 0) {
      fseek(w->wf, 0, SEEK_SET);
      w->got = 0;
    }
#else
    if (ftruncate(fileno(w->wf), 0) == 0) {
      fseek(w->wf, 0, SEEK_SET);
      w->got = 0;
    }
#endif
    w->hop206 = 1;
  }

  if (fwrite(p, 1, n, w->wf) != n) {
    w->diskFull = 1;
    w->status = -2;
    snprintf(w->err, sizeof w->err, "%s", "Disk full or write error");
    return 0;
  }
  w->got += (long long)n;
  return 1;
}

static void *worker(void *arg) {
  Wk *w = arg;
  struct stat st;
  long long have = (stat(w->file, &st) == 0) ? (long long)st.st_size : 0;
  w->got = have;
  w->hop206 = 0;
  w->diskFull = 0;
  w->err[0] = 0;

  w->wf = fopen(w->file, have > 0 ? "ab" : "wb");
  if (!w->wf) {
    w->status = -2;
    snprintf(w->err, sizeof w->err, "%s", "Cannot open file for writing");
    w->done = 1;
    return NULL;
  }
  setvbuf(w->wf, NULL, _IONBF, 0);

  char hdr[128];
  snprintf(hdr, sizeof hdr, "Range: bytes=%lld-", have);
  int r = net_pipe_sync(w->url, hdr, 0, on_hdr, on_body, w, 30);
  fclose(w->wf);
  w->wf = NULL;

  if (w->status != -2 && w->status != -4 && w->status != -5 && w->status != -6) w->status = r;
  if ((w->status == -4 || w->status == -5 || w->status == -6) && have == 0) remove(w->file);
  w->done = 1;
  return NULL;
}

static int lane_of(int i) {
  for (int k = 0; k < NL; k++)
    if ((TDL[k].on && TDL[k].idx == i) || (WK[k].busy && WK[k].idx == i)) return k;
  return -1;
}

static int lanes_on(void) {
  int n = 0;
  for (int k = 0; k < NL; k++) n += TDL[k].on || WK[k].busy;
  return n;
}

static int start_from(int k, int i, const char *url) {
  Dl *d = &D[i];
  Wk *w = &WK[k];
  build_file_path(d);

  char dir[600];
  dl_dir(dir, sizeof dir);
  char ebuf[200];
  if (!check_disk_space(dir, d->size, d->got, ebuf, sizeof ebuf)) {
    d->state = DL_FAILED;
    snprintf(d->err, sizeof d->err, "%s", ebuf);
    toast(ebuf, 3600, NULL);
    save();
    return 0;
  }

  d->err[0] = 0;
  w->idx = i;
  snprintf(w->url, sizeof w->url, "%s", url);
  snprintf(w->file, sizeof w->file, "%s", d->file);
  snprintf(w->dir, sizeof w->dir, "%s", dir);
  w->stop = 0;
  w->done = 0;
  w->status = 0;
  w->diskFull = 0;
  w->err[0] = 0;
  w->total = d->size;
  w->got = d->got;
  w->busy = 1;

  d->state = DL_RUNNING;
  pthread_t t;
  if (pthread_create(&t, NULL, worker, w) != 0) {
    w->busy = 0;
    d->state = DL_FAILED;
    snprintf(d->err, sizeof d->err, "%s", "Could not start download thread");
    save();
    return 0;
  }
  pthread_detach(t);
  fprintf(stderr, "[dl] start %s %s -> %s\n", d->name, d->ep, d->file);
  return 1;
}

/* ---- P2P torrent downloads ---- */

static void td_cb(void *ud, const char *url, const char *err, uint64_t size) {
  int tok = (int)(intptr_t)ud;
  for (int k = 0; k < NL; k++) {
    if (!TDL[k].on || TDL[k].tok != tok) continue;
    int i = TDL[k].idx;
    if (i < 0 || i >= nd || D[i].state != DL_RUNNING) {
      TDL[k].on = 0;
      return;
    }
    Dl *d = &D[i];
    if (!url) {
      fprintf(stderr, "[dl] torrent %s %s failed: %s\n", d->name, d->ep, err ? err : "?");
      if (++TDL[k].tries < 2) {
        d->state = DL_QUEUED;
        tdWait = app_now() + 15;
      } else {
        d->state = DL_FAILED;
        snprintf(d->err, sizeof d->err, "%s", err && *err ? err : "Couldn't download torrent");
        toast(d->err, 3000, NULL);
      }
      TDL[k].on = 0;
      save();
      return;
    }
    if (size > 0) d->size = (long long)size;
    snprintf(TDL[k].url, sizeof TDL[k].url, "%s", url);
    if (!start_from(k, i, url)) TDL[k].on = 0;
    return;
  }
}

static void td_tick(void) {
  extern int player_open(void);
  static int tokGen = 0;
  if (player_open() || app_now() < tdWait) return;
  if (lanes_on() >= at_once()) return;
  /* only one torrent resolving at a time via p2p_resolve */
  for (int k = 0; k < NL; k++) if (TDL[k].on) return;

  int k = -1;
  for (int q = 0; q < NL; q++) if (!TDL[q].on && !WK[q].busy) { k = q; break; }
  if (k < 0) return;

  for (int i = 0; i < nd; i++) {
    Dl *d = &D[i];
    if (d->state != DL_QUEUED || !is_p2p(d)) continue;
    if (!p2p_available()) {
      d->state = DL_FAILED;
      snprintf(d->err, sizeof d->err, "%s", "Torrent engine unavailable");
      toast(d->err, 2600, NULL);
      save();
      return;
    }
    char dir[600], ebuf[200];
    dl_dir(dir, sizeof dir);
    if (!check_disk_space(dir, d->size, d->got, ebuf, sizeof ebuf)) {
      d->state = DL_FAILED;
      snprintf(d->err, sizeof d->err, "%s", ebuf);
      toast(ebuf, 3600, NULL);
      save();
      return;
    }
    TDL[k].on = 1;
    TDL[k].idx = i;
    TDL[k].tok = ++tokGen;
    TDL[k].tries = 0;
    TDL[k].url[0] = 0;
    d->state = DL_RUNNING;
    d->speed = 0;
    d->err[0] = 0;
    p2p_resolve(d->url, td_cb, (void *)(intptr_t)TDL[k].tok);
    return;
  }
}

/* ---- per-frame tick ---- */

void dl_tick(void) {
  load();
  static double wt[NL], sp[NL];
  static long long wg[NL];
  static int wi[NL] = { -1, -1, -1, -1 };

  for (int k = 0; k < NL; k++) {
    Wk *w = &WK[k];
    if (!w->busy) continue;
    if (w->done && (w->idx < 0 || w->idx >= nd)) {
      w->busy = 0;
      if (TDL[k].on && TDL[k].idx < 0) TDL[k].on = 0;
      continue;
    }
    Dl *d = &D[w->idx];
    d->got = w->got;
    if (w->total > 0) d->size = w->total;

    double t = app_now();
    if (wi[k] != w->idx) {
      wi[k] = w->idx;
      wt[k] = t;
      wg[k] = w->got;
      sp[k] = 0;
    } else if (t - wt[k] >= 0.5) {
      long long dg = w->got - wg[k];
      double inst = dg > 0 ? dg / (t - wt[k]) : 0;
      sp[k] = sp[k] <= 0 ? inst : sp[k] * 0.75 + inst * 0.25;
      wt[k] = t;
      wg[k] = w->got;
      d->speed = (long long)sp[k];
    }

    if (w->done) {
      w->busy = 0;
      int ok = (w->status == 200 || w->status == 206) && d->got > 0 && (!d->size || d->got >= d->size);
      d->speed = 0;
      if (TDL[k].on && TDL[k].idx == w->idx) TDL[k].on = 0;
      if (ok && d->got < DL_MIN_VALID_BYTES) {
        /* Completed with less than 100 MB: likely invalid/error page/truncated */
        char szS[32];
        dl_fmt_bytes(d->got, szS, sizeof szS);
        if (d->file[0]) remove(d->file);
        d->state = DL_FAILED;
        snprintf(d->err, sizeof d->err, "File too small (%s < 100 MB) \xe2\x80\x94 choose another source", szS);
        save();
#ifdef _WIN32
        char prompt[640];
        snprintf(prompt, sizeof prompt,
                 "\"%s\" finished with only %s (less than 100 MB), which likely means it didn't download properly.\n\n"
                 "Would you like to choose another source?",
                 d->name, szS);
        wchar_t wprompt[640];
        MultiByteToWideChar(CP_UTF8, 0, prompt, -1, wprompt, 640);
        int r = MessageBoxW(GetForegroundWindow(), wprompt, L"Download Too Small",
                            MB_YESNO | MB_ICONWARNING | MB_TOPMOST | MB_SETFOREGROUND);
        if (r == IDYES) {
          char ty[16], id[SB_ID], vid[SB_VID], nm[256], ep[200];
          snprintf(ty, sizeof ty, "%s", d->type);
          snprintf(id, sizeof id, "%s", d->id);
          snprintf(vid, sizeof vid, "%s", d->vid);
          snprintf(nm, sizeof nm, "%s", d->name);
          snprintf(ep, sizeof ep, "%s", d->ep);
          dl_remove(w->idx >= 0 ? w->idx : (int)(d - D), 0);
          streams_show_download(ty, id, vid, nm, ep);
        }
#else
        toast(d->err, 4000, NULL);
#endif
      } else if (ok) {
        d->state = DL_DONE;
        d->err[0] = 0;
        sound_play(SND_TOGGLE);
#ifdef _WIN32
        MessageBeep(MB_OK);
#endif
        char msg[320];
        snprintf(msg, sizeof msg, "Downloaded: %s", d->name);
        toast(msg, 2800, NULL);
      } else if (w->status == -6) {
        d->state = DL_FAILED;
        snprintf(d->err, sizeof d->err, "%s", w->err);
        toast(d->err, 4000, NULL);
      } else if (w->status == -5) {
        SDL_SetClipboardText(d->url);
        d->state = DL_FAILED;
        snprintf(d->err, sizeof d->err, "%s", w->err);
        toast(d->err, 4000, NULL);
      } else if (w->stop) {
        if (d->state == DL_RUNNING) d->state = DL_PAUSED;
      } else {
        d->state = DL_FAILED;
        if (w->err[0]) snprintf(d->err, sizeof d->err, "%s", w->err);
        else snprintf(d->err, sizeof d->err, "Download failed (HTTP %d)", w->status);
        toast(d->err, 3200, NULL);
      }
      save();
    } else if (app_now() - savedAt > 5) {
      save();
    }
  }

  /* Prism multi-connection engine (libprismdl.dll) for HTTP(S) / Debrid downloads */
  const prismdl_api *pe = prism_eng();
  if (pe) {
    int pRun = 0, pChanged = 0;
    for (int i = 0; i < nd; i++)
      if (D[i].gid[0] && D[i].state == DL_RUNNING) pRun++;
    for (int i = 0; i < nd; i++) {
      Dl *d = &D[i];
      if (d->state == DL_QUEUED && !d->gid[0] && d->url[0] && (!is_p2p(d) || pe)) {
        if (pRun >= at_once()) continue;
        char dir[600], ebuf[200];
        dl_dir(dir, sizeof dir);
        if (!check_disk_space(dir, d->size, d->got, ebuf, sizeof ebuf)) {
          d->state = DL_FAILED;
          snprintf(d->err, sizeof d->err, "%s", ebuf);
          toast(ebuf, 3600, NULL);
          pChanged = 1;
          continue;
        }
        build_file_path(d);
        const char *base = strrchr(d->file, '\\');
        if (!base) base = strrchr(d->file, '/');
        base = base ? base + 1 : d->file;
        char id[48] = "";
        if (pe->add(d->url, dir, is_p2p(d) ? "" : base, NULL, id, (int)sizeof id) == 0 && id[0]) {
          snprintf(d->gid, sizeof d->gid, "%s", id);
          d->state = DL_RUNNING;
          d->err[0] = 0;
          d->speed = 0;
          d->conns = 0;
          pRun++;
          pChanged = 1;
          fprintf(stderr, "[dl] prism started %s -> %s (%s)\n", d->name, d->file, id);
        } else {
          d->state = DL_FAILED;
          snprintf(d->err, sizeof d->err, "%s", "Prism engine rejected download");
          toast(d->err, 3000, NULL);
          pChanged = 1;
        }
        continue;
      }
      if (!d->gid[0] || d->state == DL_DONE || d->state == DL_NOSTREAM) continue;
      prismdl_stat st;
      memset(&st, 0, sizeof st);
      if (pe->stat(d->gid, &st) != 0 || st.state == PRISMDL_GONE) {
        d->gid[0] = 0;
        if (d->state == DL_RUNNING) d->state = DL_QUEUED;
        pChanged = 1;
        continue;
      }
      d->got = st.done;
      if (st.total > 0) d->size = st.total;
      d->speed = st.speed;
      d->conns = st.connections;
      if (st.path[0]) snprintf(d->file, sizeof d->file, "%s", st.path);

      if (st.state == PRISMDL_DONE && d->state != DL_DONE) {
        if (d->got > 0 && d->got < DL_MIN_VALID_BYTES) {
          char szS[32];
          dl_fmt_bytes(d->got, szS, sizeof szS);
          pe->remove(d->gid, 1);
          d->gid[0] = 0;
          if (d->file[0]) remove(d->file);
          d->state = DL_FAILED;
          d->conns = 0;
          d->speed = 0;
          snprintf(d->err, sizeof d->err, "File too small (%s < 100 MB) \xe2\x80\x94 choose another source", szS);
          save();
#ifdef _WIN32
          char prompt[640];
          snprintf(prompt, sizeof prompt,
                   "\"%s\" finished with only %s (less than 100 MB), which likely means it didn't download properly.\n\n"
                   "Would you like to choose another source?",
                   d->name, szS);
          wchar_t wprompt[640];
          MultiByteToWideChar(CP_UTF8, 0, prompt, -1, wprompt, 640);
          int r = MessageBoxW(GetForegroundWindow(), wprompt, L"Download Too Small",
                              MB_YESNO | MB_ICONWARNING | MB_TOPMOST | MB_SETFOREGROUND);
          if (r == IDYES) {
            char ty[16], id2[SB_ID], vid2[SB_VID], nm2[256], ep2[200];
            snprintf(ty, sizeof ty, "%s", d->type);
            snprintf(id2, sizeof id2, "%s", d->id);
            snprintf(vid2, sizeof vid2, "%s", d->vid);
            snprintf(nm2, sizeof nm2, "%s", d->name);
            snprintf(ep2, sizeof ep2, "%s", d->ep);
            dl_remove(i, 0);
            streams_show_download(ty, id2, vid2, nm2, ep2);
            break;
          }
#endif
        } else {
          d->state = DL_DONE;
          d->speed = 0;
          d->conns = 0;
          d->err[0] = 0;
          sound_play(SND_TOGGLE);
#ifdef _WIN32
          MessageBeep(MB_OK);
#endif
          char msg[320];
          snprintf(msg, sizeof msg, "Downloaded: %s", d->name);
          toast(msg, 2800, NULL);
        }
        pChanged = 1;
      } else if (st.state == PRISMDL_ERROR && d->state == DL_RUNNING) {
        d->state = DL_FAILED;
        d->speed = 0;
        d->conns = 0;
        snprintf(d->err, sizeof d->err, "%s", st.err[0] ? st.err : "Download failed");
        toast(d->err, 3200, NULL);
        pChanged = 1;
      } else if (st.state == PRISMDL_PAUSED && d->state == DL_RUNNING) {
        d->state = DL_PAUSED;
        d->speed = 0;
        d->conns = 0;
        pChanged = 1;
      }
    }
    if (pChanged || app_now() - savedAt > 5) save();
  }

  /* Fallback: plain built-in HTTP(S) worker when libprismdl.dll is not loaded */
  if (!pe && lanes_on() < at_once()) {
    for (int k = 0; k < NL; k++) {
      if (WK[k].busy || TDL[k].on) continue;
      int started = 0;
      for (int i = 0; i < nd; i++) {
        if (D[i].state == DL_QUEUED && !is_p2p(&D[i]) && lane_of(i) < 0) {
          start_from(k, i, D[i].url);
          started = 1;
          break;
        }
      }
      if (!started) break;
    }
  }

  if (!pe) td_tick();

#ifdef _WIN32
  /* Keep Windows system awake (network & CPU active) while downloads run,
     allowing the display to sleep normally. */
  static int sleepHeld = 0;
  int wantHold = dl_active() > 0;
  if (wantHold != sleepHeld) {
    sleepHeld = wantHold;
    SetThreadExecutionState(wantHold ? (ES_CONTINUOUS | ES_SYSTEM_REQUIRED) : ES_CONTINUOUS);
  }
#endif
}

/* ---- queries ---- */

int dl_count(void) { load(); return nd; }
const Dl *dl_get(int i) { load(); return (i >= 0 && i < nd) ? &D[i] : NULL; }
int dl_active(void) {
  load();
  int n = 0;
  for (int i = 0; i < nd; i++)
    if (D[i].state == DL_QUEUED || D[i].state == DL_RUNNING || D[i].state == DL_CHOOSING) n++;
  return n;
}

int dl_find(const char *id, const char *vid) {
  load();
  if (!id) return -1;
  const char *v = (vid && *vid) ? vid : id;
  for (int i = 0; i < nd; i++)
    if (!strcmp(D[i].id, id) && (!strcmp(D[i].vid, v) || (!D[i].vid[0] && !strcmp(v, id))))
      return i;
  return -1;
}

int dl_state(const char *id, const char *vid, float *prog) {
  int i = dl_find(id, vid);
  if (i < 0) return -1;
  if (prog) *prog = D[i].size > 0 ? (float)((double)D[i].got / D[i].size) : 0;
  return D[i].state;
}

int dl_local_has(const char *id, const char *vid) {
  int i = dl_find(id, vid);
  if (i < 0 || D[i].state != DL_DONE || !D[i].file[0]) return 0;
  struct stat st;
  return stat(D[i].file, &st) == 0;
}

int dl_done_any(const char *id) {
  load();
  for (int i = 0; i < nd; i++)
    if (D[i].state == DL_DONE && !strcmp(D[i].id, id)) return 1;
  return 0;
}

long long dl_bytes(void) {
  load();
  long long b = 0;
  for (int i = 0; i < nd; i++) b += (D[i].state == DL_DONE && D[i].size > 0) ? D[i].size : D[i].got;
  return b;
}

/* ---- actions ---- */

static void info_of(const Stream *s, char *o, size_t c) {
  snprintf(o, c, "%s\n%s\n%s%s%s", s->addon, s->name, s->title, s->filename[0] ? "\n" : "", s->filename);
}

static int url_encode_simple(const char *in, char *out, size_t cap) {
  static const char hex[] = "0123456789ABCDEF";
  size_t j = 0;
  for (size_t i = 0; in && in[i] && j + 4 < cap; i++) {
    unsigned char c = (unsigned char)in[i];
    if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ||
        c == '-' || c == '_' || c == '.' || c == '~') {
      out[j++] = (char)c;
    } else {
      out[j++] = '%';
      out[j++] = hex[c >> 4];
      out[j++] = hex[c & 0x0F];
    }
  }
  out[j] = 0;
  return (int)j;
}

static int is_torrent_url(const char *u) {
  if (!u || !*u) return 0;
  if (!strncasecmp(u, "p2p://", 6)) return 1;
  if (!strncasecmp(u, "magnet:", 7)) return 1;
  /* Check path portion (before '?' or '#') for .torrent extension */
  const char *q = strpbrk(u, "?#");
  size_t len = q ? (size_t)(q - u) : strlen(u);
  if (len >= 8 && !strncasecmp(u + len - 8, ".torrent", 8)) return 1;
  if (strcasestr(u, ".torrent?") || strcasestr(u, ".torrent&")) return 1;
  return 0;
}

int dl_is_torrent(const Stream *s) {
  if (!s) return 0;
  if (s->p2p) return 1;
  if (is_torrent_url(s->url)) return 1;
  size_t fl = strlen(s->filename);
  if (fl >= 8 && !strncasecmp(s->filename + fl - 8, ".torrent", 8)) return 1;
  return 0;
}

int dl_copy_magnet(const Stream *s, const char *title) {
  if (!s) return 0;
  char link[2048] = "";
  int isDotTorrent = 0;
  if (!strncasecmp(s->url, "magnet:", 7)) {
    snprintf(link, sizeof link, "%s", s->url);
  } else if (!strncasecmp(s->url, "p2p://", 6)) {
    const char *h = s->url + 6;
    const char *sl = strchr(h, '/');
    const char *q = strchr(h, '?');
    const char *end = sl ? sl : (q ? q : h + strlen(h));
    if (q && end > q) end = q;
    int hlen = (int)(end - h);
    if (hlen <= 0 || hlen > 128) return 0;
    char dn[512] = "";
    const char *rawDn = (title && *title) ? title : (s->filename[0] ? s->filename : s->name);
    url_encode_simple(rawDn, dn, sizeof dn);
    size_t pos = (size_t)snprintf(link, sizeof link, "magnet:?xt=urn:btih:%.*s", hlen, h);
    if (dn[0] && pos + 8 < sizeof link)
      pos += (size_t)snprintf(link + pos, sizeof link - pos, "&dn=%s", dn);
    if (q && q[1] && pos + 4 < sizeof link)
      snprintf(link + pos, sizeof link - pos, "&%s", q + 1);
  } else if (!strncasecmp(s->url, "http", 4) && is_torrent_url(s->url)) {
    snprintf(link, sizeof link, "%s", s->url);
    isDotTorrent = 1;
  } else {
    return 0;
  }
  SDL_SetClipboardText(link);
  fprintf(stderr, "[dl] copied %s link to clipboard (%zu bytes)\n",
          isDotTorrent ? ".torrent" : "magnet", strlen(link));
  toast(isDotTorrent
            ? "Torrent (.torrent) link copied \xe2\x80\x94 download from your own torrent downloader"
            : "Magnet link copied \xe2\x80\x94 download from your own torrent downloader",
        4000, NULL);
  return 1;
}

int dl_is_hls(const Stream *s) {
  if (!s || !s->url[0]) return 0;
  const char *u = s->url;
  const char *q = strpbrk(u, "?#");
  size_t len = q ? (size_t)(q - u) : strlen(u);
  if (len >= 5 && !strncasecmp(u + len - 5, ".m3u8", 5)) return 1;
  if (len >= 4 && !strncasecmp(u + len - 4, ".m3u", 4)) return 1;
  if (len >= 4 && !strncasecmp(u + len - 4, ".mpd", 4)) return 1;
  if (strcasestr(u, ".m3u8?") || strcasestr(u, ".m3u8&") || strcasestr(u, "/hls/")) return 1;
  return 0;
}

static int is_local_torrent_proxy(const char *u) {
  return u && (!strncmp(u, "http://127.0.0.1:", 17) || !strncmp(u, "http://localhost:", 17)) &&
         strstr(u, "/stream/") != NULL;
}

int dl_add_stream(const Item *it, const char *vid, const char *ep, const Stream *s) {
  load();
  if (!it || !s) return 0;
  if (is_local_torrent_proxy(s->url)) {
    toast("Torrent stream \xe2\x80\x94 open Sources and long-press to copy its magnet link", 4000, NULL);
    return 0;
  }
  if (dl_is_hls(s) && !prism_eng()) {
    toast("This stream doesn't support downloading (HLS) \xe2\x80\x94 please choose another source", 4000, NULL);
    return 0;
  }
  if (dl_is_torrent(s)) {
    if (!prism_eng()) {
      char tbuf[360];
      if (ep && *ep) snprintf(tbuf, sizeof tbuf, "%s %s", it->name, ep);
      else snprintf(tbuf, sizeof tbuf, "%s", it->name);
      dl_copy_magnet(s, tbuf);
      return 0;
    }
  } else if (strncmp(s->url, "http", 4) != 0) {
    toast("This stream can't be downloaded", 2600, NULL);
    return 0;
  }
  const char *v = (vid && *vid) ? vid : it->id;
  int i = dl_find(it->id, v);
  if (i >= 0 && D[i].state == DL_DONE) {
    struct stat st;
    if (stat(D[i].file, &st) == 0) {
      toast(T("Already downloaded"), 1800, NULL);
      return 0;
    }
  }

  /* Ask the user for download location before the first download */
  if (!ensure_dir_prompt()) return 0;

  /* Check disk space before queuing */
  char dir[600], ebuf[200];
  dl_dir(dir, sizeof dir);
  if (!check_disk_space(dir, (long long)s->size, 0, ebuf, sizeof ebuf)) {
    toast(ebuf, 3600, NULL);
    return 0;
  }

  if (i < 0) {
    if (nd >= MAXD) { toast("Too many downloads: remove some first", 2200, NULL); return 0; }
    i = nd++;
  }
  Dl *d = &D[i];
  memset(d, 0, sizeof *d);
  snprintf(d->id, sizeof d->id, "%s", it->id);
  snprintf(d->type, sizeof d->type, "%s", it->type);
  snprintf(d->vid, sizeof d->vid, "%s", v);
  snprintf(d->name, sizeof d->name, "%s", it->name);
  snprintf(d->ep, sizeof d->ep, "%s", ep ? ep : "");
  char pb[600];
  snprintf(d->poster, sizeof d->poster, "%s", sb_poster_of(it, pb, sizeof pb));
  snprintf(d->bg, sizeof d->bg, "%s", it->background);
  snprintf(d->url, sizeof d->url, "%s", s->url);
  info_of(s, d->info, sizeof d->info);
  d->size = s->size > 0 ? (long long)s->size : 0;
  d->state = DL_QUEUED;
  build_file_path(d);
  save();

  char msg[320];
  snprintf(msg, sizeof msg, "Downloading: %s", d->name);
  toast(msg, 2200, NULL);
  return 1;
}

/* ---- auto-pick best stream queue ---- */

static void on_best_status(const char *t, void *ud) { (void)t; (void)ud; }

static void on_best_done(const Stream *s, const BestRate *r, void *ud) {
  (void)r;
  (void)ud;
  int i = qAt > 0 ? qIdx[qAt - 1] : -1;
  qBusy = 0;
  if (i >= 0 && i < nd && D[i].state == DL_CHOOSING) {
    if (!s) {
      D[i].state = DL_NOSTREAM;
      snprintf(D[i].err, sizeof D[i].err, "%s", "No downloadable stream found");
      toast(D[i].err, 2600, NULL);
    } else if (dl_is_torrent(s) && !prism_eng()) {
      char tbuf[360];
      if (D[i].ep[0]) snprintf(tbuf, sizeof tbuf, "%s %s", D[i].name, D[i].ep);
      else snprintf(tbuf, sizeof tbuf, "%s", D[i].name);
      dl_copy_magnet(s, tbuf);
      D[i].state = DL_FAILED;
      snprintf(D[i].err, sizeof D[i].err, "%s", "Torrent link copied to clipboard");
    } else if (!dl_is_torrent(s) && strncmp(s->url, "http", 4) != 0) {
      D[i].state = DL_NOSTREAM;
      snprintf(D[i].err, sizeof D[i].err, "%s", "No downloadable stream found");
      toast(D[i].err, 2600, NULL);
    } else {
      char dir[600], ebuf[200];
      dl_dir(dir, sizeof dir);
      if (!check_disk_space(dir, (long long)s->size, 0, ebuf, sizeof ebuf)) {
        D[i].state = DL_FAILED;
        snprintf(D[i].err, sizeof D[i].err, "%s", ebuf);
        toast(ebuf, 3600, NULL);
      } else {
        snprintf(D[i].url, sizeof D[i].url, "%s", s->url);
        info_of(s, D[i].info, sizeof D[i].info);
        D[i].size = s->size > 0 ? (long long)s->size : 0;
        D[i].state = DL_QUEUED;
        build_file_path(&D[i]);
      }
    }
    save();
  }
  q_next();
}

static void q_next(void) {
  if (qBusy) return;
  while (qAt < qN && (qIdx[qAt] >= nd || D[qIdx[qAt]].state != DL_CHOOSING)) qAt++;
  if (qAt >= qN) { qN = qAt = 0; return; }
  int i = qIdx[qAt++];
  qBusy = 1;
  best_choose(D[i].type, D[i].vid, strcmp(D[i].type, "series") ? 110 : 45,
              on_best_status, on_best_done, NULL);
}

static void q_push(int i) {
  if (qN < MAXD) qIdx[qN++] = i;
}

void dl_download_auto(const Item *it, const char *vid, const char *ep) {
  load();
  if (!it) return;
  if (!ensure_dir_prompt()) return;

  const char *v = (vid && *vid) ? vid : it->id;
  int i = dl_find(it->id, v);
  if (i >= 0 && D[i].state == DL_DONE) {
    struct stat st;
    if (stat(D[i].file, &st) == 0) {
      toast(T("Already downloaded"), 1800, NULL);
      return;
    }
  }
  if (i < 0) {
    if (nd >= MAXD) { toast("Too many downloads: remove some first", 2200, NULL); return; }
    i = nd++;
  }

  Dl *d = &D[i];
  memset(d, 0, sizeof *d);
  snprintf(d->id, sizeof d->id, "%s", it->id);
  snprintf(d->type, sizeof d->type, "%s", it->type);
  snprintf(d->vid, sizeof d->vid, "%s", v);
  snprintf(d->name, sizeof d->name, "%s", it->name);
  snprintf(d->ep, sizeof d->ep, "%s", ep ? ep : "");
  char pb[600];
  snprintf(d->poster, sizeof d->poster, "%s", sb_poster_of(it, pb, sizeof pb));
  snprintf(d->bg, sizeof d->bg, "%s", it->background);
  d->state = DL_CHOOSING;
  q_push(i);
  save();
  toast("Finding stream to download…", 2000, NULL);
  q_next();
}

void dl_pause(int i) {
  load();
  if (i < 0 || i >= nd) return;
  Dl *d = &D[i];
  if (d->gid[0] && prism_eng()) {
    const prismdl_api *pe = prism_eng();
    if (d->state == DL_RUNNING || d->state == DL_QUEUED) {
      pe->pause(d->gid);
      d->state = DL_PAUSED;
      d->speed = 0;
      d->conns = 0;
    } else if (d->state == DL_PAUSED || d->state == DL_FAILED) {
      char dir[600], ebuf[200];
      dl_dir(dir, sizeof dir);
      if (!check_disk_space(dir, d->size, d->got, ebuf, sizeof ebuf)) {
        snprintf(d->err, sizeof d->err, "%s", ebuf);
        toast(ebuf, 3600, NULL);
        save();
        return;
      }
      d->err[0] = 0;
      pe->resume(d->gid);
      d->state = DL_RUNNING;
    }
    save();
    return;
  }
  if (d->state == DL_RUNNING) {
    int k = lane_of(i);
    if (k >= 0) {
      WK[k].stop = 1;
      if (TDL[k].on && TDL[k].idx == i) TDL[k].on = 0;
    }
    d->state = DL_PAUSED;
  } else if (d->state == DL_QUEUED) {
    d->state = DL_PAUSED;
  } else if (d->state == DL_PAUSED || d->state == DL_FAILED) {
    char dir[600], ebuf[200];
    dl_dir(dir, sizeof dir);
    if (!check_disk_space(dir, d->size, d->got, ebuf, sizeof ebuf)) {
      snprintf(d->err, sizeof d->err, "%s", ebuf);
      toast(ebuf, 3600, NULL);
      save();
      return;
    }
    d->err[0] = 0;
    d->state = DL_QUEUED;
  }
  save();
}

void dl_retry(int i) {
  load();
  if (i < 0 || i >= nd) return;
  Dl *d = &D[i];
  if (!d->url[0] || d->state == DL_NOSTREAM) {
    d->err[0] = 0;
    d->state = DL_CHOOSING;
    q_push(i);
    save();
    q_next();
  } else {
    dl_pause(i);
  }
}

void dl_remove(int i, int deleteFile) {
  load();
  if (i < 0 || i >= nd) return;
  for (int k = 0; k < NL; k++) {
    Wk *w = &WK[k];
    Td *t = &TDL[k];
    if (w->busy && w->idx == i) {
      w->stop = 1;
      w->idx = -1;
    } else if (w->busy && w->idx > i) {
      w->idx--;
    }
    if (t->on && t->idx == i) {
      t->on = 0;
      t->idx = -1;
    } else if (t->idx > i) {
      t->idx--;
    }
  }
  if (D[i].gid[0] && prism_eng()) {
    prism_eng()->remove(D[i].gid, deleteFile);
    D[i].gid[0] = 0;
  }
  if (deleteFile && D[i].file[0]) remove(D[i].file);
  memmove(&D[i], &D[i + 1], (size_t)(nd - i - 1) * sizeof *D);
  nd--;
  save();
}

void dl_clear_done(int deleteFiles) {
  load();
  for (int i = nd - 1; i >= 0; i--)
    if (D[i].state == DL_DONE) dl_remove(i, deleteFiles);
}

static void make_file_url(const char *path, char *out, size_t cap) {
  char norm[600];
  size_t j = 0;
  for (size_t i = 0; path[i] && j + 1 < sizeof norm; i++)
    norm[j++] = (path[i] == '\\') ? '/' : path[i];
  norm[j] = 0;
  snprintf(out, cap, "file:///%s", norm);
}

int dl_local_stream(const char *id, const char *vid, Stream *out) {
  int i = dl_find(id, vid);
  if (i < 0 || D[i].state != DL_DONE || !D[i].file[0]) return 0;
  struct stat st;
  if (stat(D[i].file, &st) != 0) return 0;
  memset(out, 0, sizeof *out);
  make_file_url(D[i].file, out->url, sizeof out->url);
  snprintf(out->name, sizeof out->name, "%s", "Downloaded");
  snprintf(out->title, sizeof out->title, "%s", D[i].ep[0] ? D[i].ep : D[i].name);
  snprintf(out->addon, sizeof out->addon, "%s", "On this PC");
  return 1;
}

void dl_play(int i) {
  load();
  if (i < 0 || i >= nd) return;
  Dl *d = &D[i];
  Stream st;
  memset(&st, 0, sizeof st);
  if (d->state == DL_DONE && d->file[0]) {
    struct stat stbuf;
    if (stat(d->file, &stbuf) == 0) {
      make_file_url(d->file, st.url, sizeof st.url);
      snprintf(st.name, sizeof st.name, "%s", "Downloaded");
      snprintf(st.title, sizeof st.title, "%s", d->ep[0] ? d->ep : d->name);
      snprintf(st.addon, sizeof st.addon, "%s", "On this PC");
      toast("Playing from disk", 1800, NULL);
      app_play(&st, d->type, d->id, d->vid, 0);
      return;
    }
  }
  if (d->url[0]) {
    snprintf(st.url, sizeof st.url, "%s", d->url);
    snprintf(st.name, sizeof st.name, "%s", d->name);
    snprintf(st.title, sizeof st.title, "%s", d->ep[0] ? d->ep : d->name);
    app_play(&st, d->type, d->id, d->vid, 0);
  }
}
