/* Downloads screen for Windows 11: live progress, Explorer access, folder picker, disk space summary. */
#include "screens/downloads_scr.h"
#include "core/app.h"
#include "core/downloads.h"
#include "core/hit.h"
#include "core/i18n.h"
#include "core/keys.h"
#include "ui/gfx.h"
#include "ui/glass.h"
#include "ui/icon.h"
#include "ui/img.h"
#include "ui/sound.h"
#include "ui/text.h"
#include "ui/widgets.h"
#include <stdio.h>
#include <string.h>

#define PAD_X 96.0f
#define TOP_Y 122.0f
#define LIST_Y 290.0f
#define ROW_H 148.0f
#define ROW_GAP 14.0f
#define N_HDR 3 /* Open Folder, Change Folder, Clear Finished */
#define N_ACT 4 /* Play, Pause/Resume/Retry, Explorer, Delete */

static struct {
  int zone;     /* 0 header buttons, 1 list */
  int hdrIdx;   /* 0..2 */
  int rowIdx;   /* 0..dl_count()-1 */
  int actIdx;   /* 0..3 */
  float scroll;
  double freeAt;
  long long freeBytes;
  char dir[600];
} S;

static void refresh_info(void) {
  dl_dir(S.dir, sizeof S.dir);
  S.freeBytes = dl_free_bytes(S.dir);
  S.freeAt = app_now();
}

static void hdr_act(int i, int b) {
  (void)b;
  S.zone = 0;
  S.hdrIdx = i;
  sound_play(SND_TOGGLE);
  if (i == 0) dl_open_folder();
  else if (i == 1) { if (dl_pick_folder()) refresh_info(); }
  else if (i == 2) { dl_clear_done(0); toast("Cleared finished items (files kept)", 2200, NULL); }
}

static void hdr_foc(int i, int b) {
  (void)b;
  S.zone = 0;
  S.hdrIdx = i;
}

static void row_act(int idx, int act) {
  const Dl *d = dl_get(idx);
  if (!d) return;
  S.zone = 1;
  S.rowIdx = idx;
  S.actIdx = act;
  sound_play(SND_TOGGLE);
  if (act == 0) dl_play(idx);
  else if (act == 1) {
    if (d->state == DL_FAILED || d->state == DL_NOSTREAM) dl_retry(idx);
    else if (d->state != DL_DONE) dl_pause(idx);
    else dl_reveal_file(idx);
  } else if (act == 2) dl_reveal_file(idx);
  else if (act == 3) dl_remove(idx, 1);
}

static void row_hit_act(int a, int b) { row_act(a, b); }
static void row_hit_foc(int a, int b) {
  (void)b;
  S.zone = 1;
  S.rowIdx = a;
  if (b >= 0) S.actIdx = b;
}

static void enter(const void *params) {
  (void)params;
  S.zone = dl_count() > 0 ? 1 : 0;
  S.hdrIdx = 0;
  S.rowIdx = 0;
  S.actIdx = 0;
  S.scroll = 0;
  refresh_info();
}

static void leave(void) {}

static int key(int k) {
  int n = dl_count();
  if (S.rowIdx >= n) S.rowIdx = n > 0 ? n - 1 : 0;
  if (k == K_BACK) { app_back(); return 1; }

  if (S.zone == 0) {
    if (k == K_UP) { topnav_focus(); return 1; }
    if (k == K_DOWN && n > 0) { S.zone = 1; sound_focus(); return 1; }
    if (k == K_LEFT && S.hdrIdx > 0) { S.hdrIdx--; sound_focus(); return 1; }
    if (k == K_RIGHT && S.hdrIdx < N_HDR - 1) { S.hdrIdx++; sound_focus(); return 1; }
    if (k == K_OK) { hdr_act(S.hdrIdx, 0); return 1; }
    return 0;
  }

  if (n == 0) { S.zone = 0; return 0; }
  if (k == K_UP) {
    if (S.rowIdx > 0) { S.rowIdx--; sound_focus(); }
    else { S.zone = 0; sound_focus(); }
    return 1;
  }
  if (k == K_DOWN) {
    if (S.rowIdx < n - 1) { S.rowIdx++; sound_focus(); }
    return 1;
  }
  if (k == K_LEFT && S.actIdx > 0) { S.actIdx--; sound_focus(); return 1; }
  if (k == K_RIGHT && S.actIdx < N_ACT - 1) { S.actIdx++; sound_focus(); return 1; }
  if (k == K_OK) { row_act(S.rowIdx, S.actIdx); return 1; }
  return 0;
}

static void tick(float dt) {
  if (app_now() - S.freeAt > 4.0) refresh_info();
  int n = dl_count();
  if (S.rowIdx >= n) S.rowIdx = n > 0 ? n - 1 : 0;
  float viewH = SB_H - LIST_Y - 60.0f;
  float selY = S.rowIdx * (ROW_H + ROW_GAP);
  float want = S.scroll;
  if (selY < want) want = selY;
  if (selY + ROW_H > want + viewH) want = selY + ROW_H - viewH;
  float maxS = n * (ROW_H + ROW_GAP) - viewH;
  if (maxS < 0) maxS = 0;
  if (want < 0) want = 0;
  if (want > maxS) want = maxS;
  S.scroll += (want - S.scroll) * (dt * 10.0f > 1.0f ? 1.0f : dt * 10.0f);
}

static void draw_btn(float x, float y, float w, float h, const char *lbl, int focused, int danger, void (*foc)(int, int), void (*act)(int, int), int a, int b) {
  uint32_t bg = focused ? (danger ? RGBA(220, 65, 65, 235) : acc_a(0.92f))
                        : (danger ? RGBA(200, 60, 60, 55) : WHITE_A(28));
  uint32_t fg = focused ? (danger ? WHITE_A(255) : ACC_FG) : WHITE_A(230);
  gfx_rrect(x, y, w, h, h * 0.5f, bg);
  if (focused) gfx_ring(x, y, w, h, h * 0.5f, 2.0f, WHITE_A(90));
  float tw = text_width(lbl, 22, 600, 0);
  text_draw(lbl, x + (w - tw) * 0.5f, y + (h - text_line_height(22)) * 0.5f, 22, 600, fg, 0, 0, ALIGN_LEFT);
  hit_add(x, y, w, h, foc, act, a, b);
}

static void fmt_status(const Dl *d, char *out, size_t cap) {
  char gotS[32], totS[32], spdS[32];
  dl_fmt_bytes(d->got, gotS, sizeof gotS);
  dl_fmt_bytes(d->size, totS, sizeof totS);
  dl_fmt_bytes(d->speed, spdS, sizeof spdS);
  switch (d->state) {
    case DL_RUNNING:
      if (d->size > 0) {
        int pct = (int)(100.0 * d->got / d->size);
        if (pct > 100) pct = 100;
        char cn[24] = "";
        if (d->conns > 0) snprintf(cn, sizeof cn, "  \xc2\xb7  %d conn", d->conns);
        if (d->speed > 0 && d->size > d->got) {
          long long eta = (d->size - d->got) / d->speed;
          if (eta >= 3600) snprintf(out, cap, "Downloading  \xc2\xb7  %d%%  \xc2\xb7  %s / %s  \xc2\xb7  %s/s%s  \xc2\xb7  %lldh %lldm left", pct, gotS, totS, spdS, cn, eta / 3600, (eta % 3600) / 60);
          else if (eta >= 60) snprintf(out, cap, "Downloading  \xc2\xb7  %d%%  \xc2\xb7  %s / %s  \xc2\xb7  %s/s%s  \xc2\xb7  %lldm left", pct, gotS, totS, spdS, cn, eta / 60);
          else snprintf(out, cap, "Downloading  \xc2\xb7  %d%%  \xc2\xb7  %s / %s  \xc2\xb7  %s/s%s  \xc2\xb7  %llds left", pct, gotS, totS, spdS, cn, eta);
        } else {
          snprintf(out, cap, "Downloading  \xc2\xb7  %d%%  \xc2\xb7  %s / %s%s", pct, gotS, totS, cn);
        }
      } else {
        snprintf(out, cap, "Downloading  \xc2\xb7  %s  \xc2\xb7  %s/s", gotS, spdS);
      }
      break;
    case DL_QUEUED: snprintf(out, cap, "Waiting to start\xe2\x80\xa6"); break;
    case DL_PAUSED:
      if (d->size > 0) snprintf(out, cap, "Paused  \xc2\xb7  %d%%  \xc2\xb7  %s / %s", (int)(100.0 * d->got / d->size), gotS, totS);
      else snprintf(out, cap, "Paused  \xc2\xb7  %s", gotS);
      break;
    case DL_DONE:
      snprintf(out, cap, "Downloaded  \xc2\xb7  %s", d->size > 0 ? totS : gotS);
      break;
    case DL_CHOOSING: snprintf(out, cap, "Finding best stream\xe2\x80\xa6"); break;
    case DL_NOSTREAM: snprintf(out, cap, "%s", d->err[0] ? d->err : "No downloadable stream found"); break;
    case DL_FAILED: snprintf(out, cap, "%s", d->err[0] ? d->err : "Download failed"); break;
    default: snprintf(out, cap, "Unknown"); break;
  }
}

static void draw(void) {
  int n = dl_count();
  int act = dl_active();
  int done = 0;
  for (int i = 0; i < n; i++) if (dl_get(i)->state == DL_DONE) done++;

  /* Title & summary */
  text_draw(T("Downloads"), PAD_X, TOP_Y, 44, 700, WHITE_A(255), 0, 0, ALIGN_LEFT);
  char usedS[32], freeS[32], sub[720];
  dl_fmt_bytes(dl_bytes(), usedS, sizeof usedS);
  if (S.freeBytes >= 0) dl_fmt_bytes(S.freeBytes, freeS, sizeof freeS);
  else snprintf(freeS, sizeof freeS, "?");
  snprintf(sub, sizeof sub, "%d downloading  \xc2\xb7  %d done  \xc2\xb7  %s used  \xc2\xb7  %s free  \xc2\xb7  %s",
           act, done, usedS, freeS, S.dir);
  text_draw(sub, PAD_X, TOP_Y + 54.0f, 22, 400, WHITE_A(165), 0, SB_W - PAD_X * 2, ALIGN_LEFT);

  /* Header action strip */
  const char *hLbl[N_HDR] = { "Open Folder", "Change Folder", "Clear Finished" };
  float bx = PAD_X, by = TOP_Y + 94.0f;
  for (int i = 0; i < N_HDR; i++) {
    float bw = text_width(hLbl[i], 22, 600, 0) + 46.0f;
    draw_btn(bx, by, bw, 46.0f, hLbl[i], S.zone == 0 && S.hdrIdx == i, 0, hdr_foc, hdr_act, i, 0);
    bx += bw + 14.0f;
  }

  /* Empty state */
  if (n == 0) {
    const char *em = "No downloads yet. Open any movie or episode and choose Download.";
    float ew = text_width(em, 26, 400, 0);
    text_draw(em, (SB_W - ew) * 0.5f, LIST_Y + 180.0f, 26, 400, WHITE_A(135), 0, 0, ALIGN_LEFT);
    return;
  }

  /* Download rows */
  gfx_clip_push(PAD_X - 8, LIST_Y, SB_W - PAD_X * 2 + 16, SB_H - LIST_Y - 40.0f);
  float cardW = SB_W - PAD_X * 2;
  for (int i = 0; i < n; i++) {
    float y = LIST_Y + i * (ROW_H + ROW_GAP) - S.scroll;
    if (y + ROW_H < LIST_Y - 20 || y > SB_H) continue;
    const Dl *d = dl_get(i);
    int rowFoc = (S.zone == 1 && S.rowIdx == i);
    gfx_rrect(PAD_X, y, cardW, ROW_H, 18.0f, rowFoc ? WHITE_A(32) : WHITE_A(16));
    if (rowFoc) gfx_ring(PAD_X, y, cardW, ROW_H, 18.0f, 2.0f, acc_a(0.75f));

    /* Poster */
    float pw = 76.0f, ph = 114.0f, px = PAD_X + 18.0f, py = y + (ROW_H - ph) * 0.5f;
    gfx_rrect(px, py, pw, ph, 10.0f, WHITE_A(18));
    if (d->poster[0]) {
      GLuint tex = img_get_shaped(d->poster, (int)pw, (int)ph, 10.0f, 1);
      if (tex) gfx_image(tex, px, py, pw, ph, 10.0f, WHITE_A(255), 0, 0, 1, 1);
    }

    /* Text info */
    float tx = px + pw + 22.0f;
    float rightReserve = 470.0f;
    float tw = cardW - (tx - PAD_X) - rightReserve;
    char title[360];
    if (d->ep[0]) snprintf(title, sizeof title, "%s  \xc2\xb7  %s", d->name, d->ep);
    else snprintf(title, sizeof title, "%s", d->name);
    text_draw(title, tx, y + 20.0f, 27, 700, WHITE_A(255), 0, tw, ALIGN_LEFT);

    char st[320];
    fmt_status(d, st, sizeof st);
    uint32_t stCol = (d->state == DL_FAILED || d->state == DL_NOSTREAM) ? RGBA(255, 120, 120, 255)
                   : (d->state == DL_DONE) ? RGBA(120, 235, 160, 255)
                   : WHITE_A(185);
    text_draw(st, tx, y + 60.0f, 21, 500, stCol, 0, tw, ALIGN_LEFT);

    /* Progress bar */
    float barY = y + 100.0f, barH = 8.0f;
    gfx_rrect(tx, barY, tw, barH, 4.0f, WHITE_A(28));
    float frac = 0;
    if (d->state == DL_DONE) frac = 1.0f;
    else if (d->size > 0) { frac = (float)((double)d->got / d->size); if (frac > 1.0f) frac = 1.0f; }
    if (frac > 0.005f) {
      uint32_t pc = (d->state == DL_DONE) ? RGBA(90, 220, 140, 255)
                  : (d->state == DL_FAILED) ? RGBA(230, 90, 90, 255)
                  : acc_a(1.0f);
      gfx_rrect(tx, barY, tw * frac, barH, 4.0f, pc);
    }

    /* Filename hint */
    if (d->file[0]) {
      const char *base = strrchr(d->file, '\\');
      if (!base) base = strrchr(d->file, '/');
      text_draw(base ? base + 1 : d->file, tx, y + 114.0f, 16, 400, WHITE_A(110), 0, tw, ALIGN_LEFT);
    }

    /* Row action buttons */
    const char *actLbl[N_ACT];
    actLbl[0] = "Play";
    actLbl[1] = (d->state == DL_FAILED || d->state == DL_NOSTREAM) ? "Retry"
              : (d->state == DL_PAUSED) ? "Resume"
              : (d->state == DL_DONE) ? "Open" : "Pause";
    actLbl[2] = "Folder";
    actLbl[3] = (d->state == DL_RUNNING || d->state == DL_QUEUED || d->state == DL_PAUSED || d->state == DL_CHOOSING)
                    ? "Cancel" : "Delete";

    float ax = PAD_X + cardW - 22.0f;
    float ay = y + (ROW_H - 44.0f) * 0.5f;
    for (int a = N_ACT - 1; a >= 0; a--) {
      float aw = text_width(actLbl[a], 21, 600, 0) + 34.0f;
      ax -= aw;
      draw_btn(ax, ay, aw, 44.0f, actLbl[a], rowFoc && S.actIdx == a, a == 3, row_hit_foc, row_hit_act, i, a);
      ax -= 10.0f;
    }
  }
  gfx_clip_pop();
}

Screen downloadsScreen = {
  .enter = enter,
  .leave = leave,
  .key = key,
  .tick = tick,
  .draw = draw,
};
