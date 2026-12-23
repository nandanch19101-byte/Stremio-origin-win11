#define WIN32_LEAN_AND_MEAN
#include <winsock2.h>
#include <ws2tcpip.h>
#include <iphlpapi.h>
#include <windows.h>
#include <direct.h>
#include <errno.h>
#include <io.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "compat_inc/dlfcn.h"
#include "compat_inc/sys/statvfs.h"
#include "compat_inc/ifaddrs.h"

#ifdef _WIN32
/* Force discrete GPU (NVIDIA Optimus / AMD PowerXpress) on hybrid-GPU laptops */
__declspec(dllexport) unsigned long NvOptimusEnablement = 0x00000001;
__declspec(dllexport) int AmdPowerXpressRequestHighPerformance = 1;
#endif

__attribute__((constructor)) static void sb_win_wsa_init(void) {
  WSADATA wsa;
  WSAStartup(MAKEWORD(2, 2), &wsa);
}

/* ---- dlfcn -------------------------------------------------------------- */
static _Thread_local char g_dl_err[256];

static void set_dl_err_win32(DWORD err) {
  if (!err) { g_dl_err[0] = 0; return; }
  DWORD n = FormatMessageA(FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS,
                           NULL, err, MAKELANGID(LANG_NEUTRAL, SUBLANG_DEFAULT),
                           g_dl_err, (DWORD)sizeof g_dl_err - 1, NULL);
  while (n > 0 && (g_dl_err[n - 1] == '\r' || g_dl_err[n - 1] == '\n')) n--;
  g_dl_err[n] = 0;
}

void *dlopen(const char *filename, int flag) {
  (void)flag;
  g_dl_err[0] = 0;
  if (!filename) return (void *)GetModuleHandleA(NULL);
  HMODULE mod = LoadLibraryA(filename);
  if (!mod) {
    /* Try replacing .so or .dylib with .dll */
    char alt[1024];
    snprintf(alt, sizeof alt, "%s", filename);
    char *dot = strrchr(alt, '.');
    if (dot && (!strcmp(dot, ".so") || !strcmp(dot, ".dylib"))) {
      snprintf(dot, sizeof alt - (size_t)(dot - alt), ".dll");
      mod = LoadLibraryA(alt);
    }
  }
  if (!mod) set_dl_err_win32(GetLastError());
  return (void *)mod;
}

void *dlsym(void *handle, const char *symbol) {
  g_dl_err[0] = 0;
  if (!handle || !symbol || handle == RTLD_NEXT) {
    snprintf(g_dl_err, sizeof g_dl_err, "invalid handle or symbol");
    return NULL;
  }
  FARPROC fn = GetProcAddress((HMODULE)handle, symbol);
  if (!fn) set_dl_err_win32(GetLastError());
  return (void *)(uintptr_t)fn;
}

int dlclose(void *handle) {
  if (!handle || handle == RTLD_NEXT) return 0;
  if (handle == (void *)GetModuleHandleA(NULL)) return 0;
  return FreeLibrary((HMODULE)handle) ? 0 : -1;
}

const char *dlerror(void) {
  if (!g_dl_err[0]) return NULL;
  return g_dl_err;
}

/* ---- filesystem / sleep / realpath -------------------------------------- */
int sb_win_rename(const char *oldpath, const char *newpath) {
  if (!oldpath || !newpath) { errno = EINVAL; return -1; }
  if (MoveFileExA(oldpath, newpath, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
    return 0;
  DWORD e = GetLastError();
  if (e == ERROR_FILE_NOT_FOUND || e == ERROR_PATH_NOT_FOUND) errno = ENOENT;
  else if (e == ERROR_ACCESS_DENIED || e == ERROR_SHARING_VIOLATION) errno = EACCES;
  else errno = EIO;
  return -1;
}

int sb_win_fsync(int fd) {
  if (fd < 0) { errno = EBADF; return -1; }
  return _commit(fd);
}

int sb_win_mkdir(const char *path, int mode) {
  char buf[1024];
  size_t len;
  (void)mode;
  if (!path || !*path) { errno = EINVAL; return -1; }
  snprintf(buf, sizeof buf, "%s", path);
  len = strlen(buf);
  while (len > 1 && (buf[len - 1] == '/' || buf[len - 1] == '\\')) {
    if (len == 3 && buf[1] == ':') break;
    buf[--len] = 0;
  }
  return _mkdir(buf);
}

char *sb_win_realpath(const char *path, char *resolved) {
  if (!path) { errno = EINVAL; return NULL; }
  char *out = resolved ? resolved : (char *)malloc(MAX_PATH);
  if (!out) { errno = ENOMEM; return NULL; }
  if (!_fullpath(out, path, MAX_PATH)) {
    if (!resolved) free(out);
    errno = ENOENT;
    return NULL;
  }
  for (char *p = out; *p; p++) {
    if (*p == '\\') *p = '/';
  }
  return out;
}

void sb_win_usleep(unsigned long usec) {
  DWORD ms = (DWORD)((usec + 999UL) / 1000UL);
  if (ms == 0 && usec > 0) ms = 1;
  Sleep(ms);
}

void sb_win_sleep(unsigned int sec) {
  Sleep((DWORD)sec * 1000U);
}

int statvfs(const char *path, struct statvfs *buf) {
  ULARGE_INTEGER avail, total, free_bytes;
  char dir[1024];
  if (!path || !*path || !buf) { errno = EINVAL; return -1; }
  snprintf(dir, sizeof dir, "%s", path);
  DWORD attr = GetFileAttributesA(dir);
  if (attr == INVALID_FILE_ATTRIBUTES || !(attr & FILE_ATTRIBUTE_DIRECTORY)) {
    char *s1 = strrchr(dir, '/'), *s2 = strrchr(dir, '\\');
    char *sep = (s1 && s2) ? (s1 > s2 ? s1 : s2) : (s1 ? s1 : s2);
    if (sep && sep > dir) *sep = 0;
  }
  if (!GetDiskFreeSpaceExA(dir, &avail, &total, &free_bytes)) {
    errno = ENOENT;
    return -1;
  }
  memset(buf, 0, sizeof *buf);
  buf->f_bsize = 4096;
  buf->f_frsize = 4096;
  buf->f_blocks = total.QuadPart / 4096ULL;
  buf->f_bfree = free_bytes.QuadPart / 4096ULL;
  buf->f_bavail = avail.QuadPart / 4096ULL;
  return 0;
}

/* ---- getifaddrs / freeifaddrs ------------------------------------------- */
int getifaddrs(struct ifaddrs **ifap) {
  if (!ifap) return -1;
  *ifap = NULL;
  ULONG buflen = 16384;
  PIP_ADAPTER_ADDRESSES addrs = NULL;
  ULONG ret = ERROR_BUFFER_OVERFLOW;
  for (int tries = 0; tries < 4 && ret == ERROR_BUFFER_OVERFLOW; tries++) {
    free(addrs);
    addrs = (PIP_ADAPTER_ADDRESSES)malloc(buflen);
    if (!addrs) return -1;
    ret = GetAdaptersAddresses(AF_INET, GAA_FLAG_INCLUDE_PREFIX, NULL, addrs, &buflen);
  }
  if (ret != NO_ERROR) { free(addrs); return -1; }

  struct ifaddrs *head = NULL, *tail = NULL;
  for (PIP_ADAPTER_ADDRESSES aa = addrs; aa; aa = aa->Next) {
    unsigned int flags = 0;
    if (aa->OperStatus == IfOperStatusUp) flags |= IFF_UP | IFF_RUNNING;
    if (aa->IfType == IF_TYPE_SOFTWARE_LOOPBACK) flags |= IFF_LOOPBACK;
    for (PIP_ADAPTER_UNICAST_ADDRESS ua = aa->FirstUnicastAddress; ua; ua = ua->Next) {
      if (!ua->Address.lpSockaddr || ua->Address.lpSockaddr->sa_family != AF_INET) continue;
      struct ifaddrs *node = (struct ifaddrs *)calloc(1, sizeof *node);
      struct sockaddr_in *sa = (struct sockaddr_in *)calloc(1, sizeof *sa);
      if (!node || !sa) { free(node); free(sa); continue; }
      memcpy(sa, ua->Address.lpSockaddr, sizeof *sa);
      node->ifa_addr = (struct sockaddr *)sa;
      node->ifa_flags = flags;
      size_t nlen = aa->AdapterName ? strlen(aa->AdapterName) + 1 : 8;
      node->ifa_name = (char *)malloc(nlen);
      if (node->ifa_name) snprintf(node->ifa_name, nlen, "%s", aa->AdapterName ? aa->AdapterName : "eth0");
      if (!head) head = node; else tail->ifa_next = node;
      tail = node;
    }
  }
  free(addrs);
  *ifap = head;
  return 0;
}

void freeifaddrs(struct ifaddrs *ifa) {
  while (ifa) {
    struct ifaddrs *next = ifa->ifa_next;
    free(ifa->ifa_name);
    free(ifa->ifa_addr);
    free(ifa->ifa_netmask);
    free(ifa);
    ifa = next;
  }
}
