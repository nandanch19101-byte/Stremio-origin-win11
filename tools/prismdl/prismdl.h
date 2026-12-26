/* C ABI header for libprismdl.dll (Rust wrapper around FortoGraphy/prism-download-manager's
   prism-engine, MIT License). Loaded dynamically at runtime by src/core/downloads.c. */
#ifndef SB_PRISMDL_H
#define SB_PRISMDL_H

#include <stdint.h>

#define PRISMDL_API_VERSION 1

enum {
  PRISMDL_WAIT = 0,
  PRISMDL_RUNNING = 1,
  PRISMDL_PAUSED = 2,
  PRISMDL_ERROR = 3,
  PRISMDL_DONE = 4,
  PRISMDL_GONE = -1
};

typedef struct {
  int state;
  int64_t total, done;
  int64_t speed;
  int connections;
  char name[256];
  char path[1024];
  char err[200];
} prismdl_stat;

typedef struct {
  int         (*api)(void);
  const char *(*version)(void);
  int         (*start)(const char *storageDir, int connections);
  int         (*add)(const char *url, const char *dir, const char *name,
                     const char *headers, char *id, int idCap);
  int         (*pause)(const char *id);
  int         (*resume)(const char *id);
  int         (*remove)(const char *id, int deleteFile);
  int         (*stat)(const char *id, prismdl_stat *out);
} prismdl_api;

typedef const prismdl_api *(*prismdl_get_fn)(void);

#endif
