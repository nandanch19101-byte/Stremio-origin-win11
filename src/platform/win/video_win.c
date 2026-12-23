#include "core/video.h"
#include "core/store.h"
#include "ui/gfx.h"
#include <SDL2/SDL.h>
#include <mpv/client.h>
#include <mpv/render.h>
#include <mpv/render_gl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static mpv_handle *g_mpv;
static mpv_render_context *g_mpv_gl;
static GLuint g_mpv_fbo, g_mpv_tex;
static int g_mpv_fbo_w, g_mpv_fbo_h;
static int g_sw = 1280, g_sh = 720;

static volatile int g_redraw;
static int g_has_frame;
static int g_active, g_loading, g_has_media, g_playing, g_paused, g_buffering, g_ended, g_error;
static int g_settling, g_rate_refused, g_start_silent;
static double g_pos, g_dur, g_cache, g_fps;
static int g_w, g_h, g_raw_w, g_raw_h;
static char g_err[256];
static char g_hdr[32];

static float wx = 0, wy = 0, ww = SB_W, wh = SB_H;
static int crop_on, cx, cy, cw, ch;

static float vol = 100.0f, volTo = 100.0f, volStep = 0.0f;
static Uint32 lastPumpMs = 0;

#define MAX_TRACKS 32
static VidTrack g_audios[MAX_TRACKS], g_subs[MAX_TRACKS];
static int g_n_audio, g_n_sub, g_audio_cur, g_sub_cur = -1;
static int g_audio_ids[MAX_TRACKS], g_sub_ids[MAX_TRACKS];

static void *mpv_gl_get_proc(void *ctx, const char *name) {
  (void)ctx;
  return SDL_GL_GetProcAddress(name);
}

static void mpv_on_render_update(void *ctx) {
  (void)ctx;
  g_redraw = 1;
}

static void read_tracks(void) {
  mpv_node tl;
  g_n_audio = 0;
  g_n_sub = 0;
  g_audio_cur = 0;
  g_sub_cur = -1;
  if (!g_mpv || mpv_get_property(g_mpv, "track-list", MPV_FORMAT_NODE, &tl) < 0) return;
  if (tl.format != MPV_FORMAT_NODE_ARRAY || !tl.u.list) {
    mpv_free_node_contents(&tl);
    return;
  }
  for (int i = 0; i < tl.u.list->num; i++) {
    mpv_node *it = &tl.u.list->values[i];
    if (it->format != MPV_FORMAT_NODE_MAP || !it->u.list) continue;
    const char *type = "", *lang = "", *title = "", *codec = "";
    int64_t tid = 0;
    int sel = 0, forced = 0, chn = 2;
    for (int j = 0; j < it->u.list->num; j++) {
      const char *k = it->u.list->keys[j];
      mpv_node *v = &it->u.list->values[j];
      if (!strcmp(k, "type") && v->format == MPV_FORMAT_STRING) type = v->u.string;
      else if (!strcmp(k, "lang") && v->format == MPV_FORMAT_STRING) lang = v->u.string;
      else if (!strcmp(k, "title") && v->format == MPV_FORMAT_STRING) title = v->u.string;
      else if (!strcmp(k, "codec") && v->format == MPV_FORMAT_STRING) codec = v->u.string;
      else if (!strcmp(k, "id") && v->format == MPV_FORMAT_INT64) tid = v->u.int64;
      else if (!strcmp(k, "selected") && v->format == MPV_FORMAT_FLAG) sel = v->u.flag;
      else if (!strcmp(k, "forced") && v->format == MPV_FORMAT_FLAG) forced = v->u.flag;
      else if (!strcmp(k, "demux-channels") && v->format == MPV_FORMAT_STRING) {
        int c = atoi(v->u.string);
        if (c > 0) chn = c;
      }
    }
    if (!strcmp(type, "audio") && g_n_audio < MAX_TRACKS) {
      int idx = g_n_audio++;
      VidTrack *t = &g_audios[idx];
      memset(t, 0, sizeof *t);
      snprintf(t->lang, sizeof t->lang, "%s", lang);
      snprintf(t->name, sizeof t->name, "%s", title[0] ? title : (lang[0] ? lang : "Audio"));
      snprintf(t->codec, sizeof t->codec, "%s", codec);
      t->idx = idx;
      t->channels = chn;
      g_audio_ids[idx] = (int)tid;
      if (sel) g_audio_cur = idx;
    } else if (!strcmp(type, "sub") && g_n_sub < MAX_TRACKS) {
      int idx = g_n_sub++;
      VidTrack *t = &g_subs[idx];
      memset(t, 0, sizeof *t);
      snprintf(t->lang, sizeof t->lang, "%s", lang);
      snprintf(t->name, sizeof t->name, "%s", title[0] ? title : (lang[0] ? lang : "Subtitle"));
      snprintf(t->codec, sizeof t->codec, "%s", codec);
      t->idx = idx;
      t->forced = forced;
      g_sub_ids[idx] = (int)tid;
      if (sel) g_sub_cur = idx;
    }
  }
  mpv_free_node_contents(&tl);
}

static void ensure_render_ctx(void) {
  if (!g_mpv || g_mpv_gl) return;
  mpv_opengl_init_params gl_init = { mpv_gl_get_proc, NULL };
  mpv_render_param params[] = {
    { MPV_RENDER_PARAM_API_TYPE, (void *)MPV_RENDER_API_TYPE_OPENGL },
    { MPV_RENDER_PARAM_OPENGL_INIT_PARAMS, &gl_init },
    { MPV_RENDER_PARAM_INVALID, NULL }
  };
  int rrc = mpv_render_context_create(&g_mpv_gl, g_mpv, params);
  if (rrc >= 0) {
    mpv_render_context_set_update_callback(g_mpv_gl, mpv_on_render_update, NULL);
    fprintf(stderr, "[video] mpv_render_context_create ok\n");
    gfx_invalidate_state();
  } else {
    fprintf(stderr, "[video] mpv_render_context_create FAILED: %d (%s)\n", rrc, mpv_error_string(rrc));
  }
}

static const char *hwdec_string(void) {
  const char *env = getenv("SB_HWDEC");
  if (!env || !*env) env = getenv("NUVIO_HWDEC");
  if (env && *env) return env;
  const char *m = store_get("winHwdec", "copy");
  if (!strcmp(m, "cuda")) return "cuda-copy";
  if (!strcmp(m, "sw")) return "no";
  return "d3d11va-copy,dxva2-copy,auto-copy";
}

void video_win_apply_hwdec(void) {
  if (!g_mpv) return;
  const char *hw = hwdec_string();
  mpv_set_property_string(g_mpv, "hwdec", hw);
  fprintf(stderr, "[video] hwdec set to: %s\n", hw);
}

int video_init(const char *appId) {
  (void)appId;
  if (g_mpv) return 1;
  g_mpv = mpv_create();
  if (!g_mpv) return 0;
  mpv_set_option_string(g_mpv, "vo", "libmpv");
  mpv_set_option_string(g_mpv, "hwdec", hwdec_string());
  mpv_set_option_string(g_mpv, "hwdec-codecs", "h264,hevc,vp9,av1");
  mpv_set_option_string(g_mpv, "opengl-pbo", "no");
  mpv_set_option_string(g_mpv, "vd-lavc-dr", "no");
  mpv_set_option_string(g_mpv, "target-prim", "bt.709");
  mpv_set_option_string(g_mpv, "target-trc", "srgb");
  mpv_set_option_string(g_mpv, "tone-mapping", "auto");
  mpv_set_option_string(g_mpv, "video-sync", "audio");
  mpv_set_option_string(g_mpv, "interpolation", "no");
  mpv_set_option_string(g_mpv, "scale", "bilinear");
  mpv_set_option_string(g_mpv, "cscale", "bilinear");
  mpv_set_option_string(g_mpv, "dscale", "bilinear");
  mpv_set_option_string(g_mpv, "dither-depth", "auto");
  mpv_set_option_string(g_mpv, "demuxer-readahead-secs", "20");
  mpv_set_option_string(g_mpv, "keep-open", "yes");
  mpv_set_option_string(g_mpv, "idle", "yes");
  mpv_set_option_string(g_mpv, "osc", "no");
  mpv_set_option_string(g_mpv, "osd-level", "0");
  mpv_set_option_string(g_mpv, "input-default-bindings", "no");
  mpv_set_option_string(g_mpv, "input-vo-keyboard", "no");
  mpv_set_option_string(g_mpv, "ytdl", "no");
  mpv_set_option_string(g_mpv, "audio-display", "no");
  mpv_set_option_string(g_mpv, "sub-auto", "fuzzy");
  mpv_set_option_string(g_mpv, "keepaspect", "no");
  if (mpv_initialize(g_mpv) < 0) {
    mpv_destroy(g_mpv);
    g_mpv = NULL;
    return 0;
  }
  mpv_request_log_messages(g_mpv, "warn");
  mpv_observe_property(g_mpv, 1, "time-pos", MPV_FORMAT_DOUBLE);
  mpv_observe_property(g_mpv, 2, "duration", MPV_FORMAT_DOUBLE);
  mpv_observe_property(g_mpv, 3, "demuxer-cache-duration", MPV_FORMAT_DOUBLE);
  mpv_observe_property(g_mpv, 4, "pause", MPV_FORMAT_FLAG);
  mpv_observe_property(g_mpv, 5, "paused-for-cache", MPV_FORMAT_FLAG);
  mpv_observe_property(g_mpv, 6, "dwidth", MPV_FORMAT_INT64);
  mpv_observe_property(g_mpv, 7, "dheight", MPV_FORMAT_INT64);
  mpv_observe_property(g_mpv, 8, "video-params/w", MPV_FORMAT_INT64);
  mpv_observe_property(g_mpv, 9, "video-params/h", MPV_FORMAT_INT64);
  mpv_observe_property(g_mpv, 10, "container-fps", MPV_FORMAT_DOUBLE);
  mpv_observe_property(g_mpv, 11, "seeking", MPV_FORMAT_FLAG);
  ensure_render_ctx();
  fprintf(stderr, "[video] libmpv initialized\n");
  return 1;
}

void video_set_live(int on) { (void)on; }
void video_live_rejoin(void) {
  if (!g_mpv) return;
  int f = 0;
  mpv_set_property(g_mpv, "pause", MPV_FORMAT_FLAG, &f);
}

void video_load(const char *url) {
  if (!url || !*url) return;
  if (!g_mpv && !video_init(NULL)) return;
  ensure_render_ctx();
  g_active = 1;
  g_loading = 1;
  g_has_media = 0;
  g_playing = 0;
  g_paused = 0;
  g_buffering = 0;
  g_ended = 0;
  g_error = 0;
  g_settling = 0;
  g_has_frame = 0;
  g_pos = 0.0;
  g_dur = 0.0;
  g_cache = 0.0;
  g_fps = 0.0;
  g_w = 0;
  g_h = 0;
  g_raw_w = 0;
  g_raw_h = 0;
  g_err[0] = 0;
  g_hdr[0] = 0;
  g_n_audio = 0;
  g_n_sub = 0;
  g_audio_cur = 0;
  g_sub_cur = -1;
  crop_on = 0;
  mpv_set_property_string(g_mpv, "video-crop", "");
  if (g_start_silent) {
    double z = 0.0;
    vol = 0.0f;
    volTo = 0.0f;
    volStep = 0.0f;
    mpv_set_property_async(g_mpv, 0, "volume", MPV_FORMAT_DOUBLE, &z);
  }
  int flag = 0;
  mpv_set_property(g_mpv, "pause", MPV_FORMAT_FLAG, &flag);
  const char *cmd[] = { "loadfile", url, "replace", NULL };
  mpv_command_async(g_mpv, 0, cmd);
}

void video_load_timed(const char *base, double durSec) {
  (void)durSec;
  video_load(base);
}

void video_unload(void) {
  if (g_mpv) {
    const char *cmd[] = { "stop", NULL };
    mpv_command_async(g_mpv, 0, cmd);
  }
  g_active = 0;
  g_loading = 0;
  g_has_media = 0;
  g_playing = 0;
  g_paused = 0;
  g_buffering = 0;
  g_ended = 0;
  g_error = 0;
  g_has_frame = 0;
  g_n_audio = 0;
  g_n_sub = 0;
}

void video_play(void) {
  int f = 0;
  g_paused = 0;
  if (g_mpv) mpv_set_property(g_mpv, "pause", MPV_FORMAT_FLAG, &f);
}

void video_pause(void) {
  int f = 1;
  g_paused = 1;
  if (g_mpv) mpv_set_property(g_mpv, "pause", MPV_FORMAT_FLAG, &f);
}

void video_set_rate(float rate) {
  if (!g_mpv) return;
  double r = (double)rate;
  if (r < 0.25) r = 0.25;
  if (r > 4.0) r = 4.0;
  mpv_set_property_async(g_mpv, 0, "speed", MPV_FORMAT_DOUBLE, &r);
}

int video_rate_refused(void) {
  int r = g_rate_refused;
  g_rate_refused = 0;
  return r;
}

void video_seek(double sec) {
  if (!g_mpv) return;
  char buf[48];
  snprintf(buf, sizeof buf, "%.3f", sec < 0 ? 0.0 : sec);
  const char *cmd[] = { "seek", buf, "absolute", NULL };
  mpv_command_async(g_mpv, 0, cmd);
}

double video_time(void) { return g_pos; }
double video_duration(void) { return g_dur; }
double video_buffered_end(void) { return g_pos + g_cache; }

VidState video_state(void) {
  if (!g_active) return VID_IDLE;
  if (g_error) return VID_ERROR;
  if (g_ended) return VID_ENDED;
  if (g_loading) return VID_LOADING;
  if (g_buffering) return VID_BUFFERING;
  if (g_paused) return VID_PAUSED;
  if (g_playing) return VID_PLAYING;
  return VID_LOADING;
}

const char *video_error(void) { return g_err; }
int video_live(void) { return g_active && g_has_frame; }
int video_has_media(void) { return g_has_media; }

void video_set_volume(int pct, int easeMs) {
  if (pct < 0) pct = 0;
  if (pct > 100) pct = 100;
  volTo = (float)pct;
  if (easeMs <= 0) {
    vol = volTo;
    volStep = 0.0f;
    if (g_mpv) {
      double v = (double)vol;
      mpv_set_property_async(g_mpv, 0, "volume", MPV_FORMAT_DOUBLE, &v);
    }
  } else {
    volStep = (volTo - vol) / (easeMs / 1000.0f);
  }
}

void video_start_silent(int on) { g_start_silent = on ? 1 : 0; }
int video_settling(void) { return g_settling; }
int video_width(void) { return g_w > 0 ? g_w : g_raw_w; }
int video_height(void) { return g_h > 0 ? g_h : g_raw_h; }
double video_fps(void) { return g_fps; }
int video_hdr(char *out, int cap) {
  if (cap > 0) out[0] = 0;
  return 0;
}

int video_audio_tracks(VidTrack *out, int max) {
  int n = g_n_audio < max ? g_n_audio : max;
  if (n > 0 && out) memcpy(out, g_audios, (size_t)n * sizeof *out);
  return n;
}
int video_audio_current(void) { return g_audio_cur; }
void video_select_audio(int idx) {
  if (!g_mpv || idx < 0 || idx >= g_n_audio) return;
  g_audio_cur = idx;
  int64_t tid = g_audio_ids[idx];
  mpv_set_property_async(g_mpv, 0, "aid", MPV_FORMAT_INT64, &tid);
}

int video_text_tracks(VidTrack *out, int max) {
  int n = g_n_sub < max ? g_n_sub : max;
  if (n > 0 && out) memcpy(out, g_subs, (size_t)n * sizeof *out);
  return n;
}
void video_select_text(int idx) {
  if (!g_mpv) return;
  if (idx < 0) {
    g_sub_cur = -1;
    mpv_set_property_string(g_mpv, "sid", "no");
  } else if (idx < g_n_sub) {
    g_sub_cur = idx;
    int64_t tid = g_sub_ids[idx];
    mpv_set_property_async(g_mpv, 0, "sid", MPV_FORMAT_INT64, &tid);
  }
}

VidPlaneCaps video_plane_caps(void) {
  VidPlaneCaps c = { 1, 0, 0, 0 };
  return c;
}
int video_partial_plane(void) { return 1; }
void video_set_window(float x, float y, float w, float h) {
  wx = x; wy = y; ww = w; wh = h; crop_on = 0;
}
int video_set_crop(int sx, int sy, int sw, int sh, float dx, float dy, float dw, float dh) {
  wx = dx; wy = dy; ww = dw; wh = dh;
  crop_on = 1; cx = sx; cy = sy; cw = sw; ch = sh;
  return 1;
}
void video_set_surface(int w, int h) {
  if (w > 0) g_sw = w;
  if (h > 0) g_sh = h;
}
int video_audio_unsupported(void) { return 0; }
int video_edge_colors(uint32_t *out4) { (void)out4; return 0; }
void video_ss_tick(void) {}

void video_pump(void) {
  if (!g_mpv) return;
  Uint32 now = SDL_GetTicks();
  float dt = lastPumpMs ? (now - lastPumpMs) / 1000.0f : 0.0f;
  lastPumpMs = now;
  if (volStep != 0.0f && dt > 0.0f) {
    vol += volStep * dt;
    if ((volStep > 0.0f && vol >= volTo) || (volStep < 0.0f && vol <= volTo)) {
      vol = volTo;
      volStep = 0.0f;
    }
    double v = (double)vol;
    mpv_set_property_async(g_mpv, 0, "volume", MPV_FORMAT_DOUBLE, &v);
  }

  for (;;) {
    mpv_event *ev = mpv_wait_event(g_mpv, 0);
    if (!ev || ev->event_id == MPV_EVENT_NONE) break;
    switch (ev->event_id) {
      case MPV_EVENT_START_FILE:
        g_loading = 1;
        g_active = 1;
        g_ended = 0;
        g_error = 0;
        break;
      case MPV_EVENT_FILE_LOADED: {
        g_loading = 0;
        g_has_media = 1;
        g_playing = 1;
        read_tracks();
        char *hw = mpv_get_property_string(g_mpv, "hwdec-current");
        char *vc = mpv_get_property_string(g_mpv, "video-codec");
        char *pf = mpv_get_property_string(g_mpv, "video-params/pixelformat");
        char *hf = mpv_get_property_string(g_mpv, "video-params/hw-pixelformat");
        fprintf(stderr, "[video] loaded: codec=%s hwdec=%s pixfmt=%s hwpix=%s\n",
                vc ? vc : "?", hw ? hw : "none", pf ? pf : "?", hf ? hf : "none");
        if (hw) mpv_free(hw);
        if (vc) mpv_free(vc);
        if (pf) mpv_free(pf);
        if (hf) mpv_free(hf);
        break;
      }
      case MPV_EVENT_LOG_MESSAGE: {
        mpv_event_log_message *lm = (mpv_event_log_message *)ev->data;
        if (lm && lm->text) fprintf(stderr, "[mpv/%s] %s", lm->prefix, lm->text);
        break;
      }
      case MPV_EVENT_END_FILE: {
        mpv_event_end_file *ef = (mpv_event_end_file *)ev->data;
        g_loading = 0;
        g_playing = 0;
        if (ef && ef->reason == MPV_END_FILE_REASON_EOF) {
          g_ended = 1;
        } else if (ef && ef->reason == MPV_END_FILE_REASON_ERROR) {
          g_error = 1;
          snprintf(g_err, sizeof g_err, "%s", mpv_error_string(ef->error));
          fprintf(stderr, "[video] end error %d: %s\n", ef->error, g_err);
        }
        break;
      }
      case MPV_EVENT_PROPERTY_CHANGE: {
        mpv_event_property *p = (mpv_event_property *)ev->data;
        if (!p || !p->data) break;
        if (ev->reply_userdata == 1 && p->format == MPV_FORMAT_DOUBLE) g_pos = *(double *)p->data;
        else if (ev->reply_userdata == 2 && p->format == MPV_FORMAT_DOUBLE) g_dur = *(double *)p->data;
        else if (ev->reply_userdata == 3 && p->format == MPV_FORMAT_DOUBLE) g_cache = *(double *)p->data;
        else if (ev->reply_userdata == 4 && p->format == MPV_FORMAT_FLAG) g_paused = *(int *)p->data;
        else if (ev->reply_userdata == 5 && p->format == MPV_FORMAT_FLAG) g_buffering = *(int *)p->data;
        else if (ev->reply_userdata == 6 && p->format == MPV_FORMAT_INT64) g_w = (int)*(int64_t *)p->data;
        else if (ev->reply_userdata == 7 && p->format == MPV_FORMAT_INT64) g_h = (int)*(int64_t *)p->data;
        else if (ev->reply_userdata == 8 && p->format == MPV_FORMAT_INT64) g_raw_w = (int)*(int64_t *)p->data;
        else if (ev->reply_userdata == 9 && p->format == MPV_FORMAT_INT64) g_raw_h = (int)*(int64_t *)p->data;
        else if (ev->reply_userdata == 10 && p->format == MPV_FORMAT_DOUBLE) g_fps = *(double *)p->data;
        else if (ev->reply_userdata == 11 && p->format == MPV_FORMAT_FLAG) g_settling = *(int *)p->data;
        break;
      }
      default:
        break;
    }
  }
}

static void prepare_gl_frame(void) {
  if (!g_mpv || !g_active || g_sw <= 0 || g_sh <= 0) return;
  ensure_render_ctx();
  if (!g_mpv_gl) return;
  uint64_t flags = mpv_render_context_update(g_mpv_gl);
  if (!(flags & MPV_RENDER_UPDATE_FRAME) && !g_redraw) return;
  g_redraw = 0;

  static int isEs3 = -1;
  if (isEs3 < 0) {
    const char *ver = (const char *)glGetString(GL_VERSION);
    isEs3 = (ver && strstr(ver, "OpenGL ES 3.") != NULL) ? 1 : 0;
  }

  int w = g_sw;
  int h = g_sh;
  if (!g_mpv_fbo) glGenFramebuffers(1, &g_mpv_fbo);
  if (!g_mpv_tex) {
    glGenTextures(1, &g_mpv_tex);
    glBindTexture(GL_TEXTURE_2D, g_mpv_tex);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
  }

  if (isEs3) glBindBuffer(0x88EC /* GL_PIXEL_UNPACK_BUFFER */, 0);
  glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
  if (isEs3) {
    glPixelStorei(0x0CF2 /* GL_UNPACK_ROW_LENGTH */, 0);
    glPixelStorei(0x0CF3 /* GL_UNPACK_SKIP_ROWS */, 0);
    glPixelStorei(0x0CF4 /* GL_UNPACK_SKIP_PIXELS */, 0);
  }

  if (w != g_mpv_fbo_w || h != g_mpv_fbo_h) {
    glBindTexture(GL_TEXTURE_2D, g_mpv_tex);
    glTexImage2D(GL_TEXTURE_2D, 0, isEs3 ? 0x8058 /* GL_RGBA8 */ : GL_RGBA, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
    glBindFramebuffer(GL_FRAMEBUFFER, g_mpv_fbo);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, g_mpv_tex, 0);
    GLenum fboSt = glCheckFramebufferStatus(GL_FRAMEBUFFER);
    if (fboSt != GL_FRAMEBUFFER_COMPLETE) {
      static int fboErrLogged;
      if (!fboErrLogged) {
        fboErrLogged = 1;
        fprintf(stderr, "[video] FBO incomplete: 0x%x (%dx%d)\n", (unsigned)fboSt, w, h);
      }
    }
    g_mpv_fbo_w = w;
    g_mpv_fbo_h = h;
  }

  GLint prevFbo = 0, prevVp[4] = { 0 };
  glGetIntegerv(GL_FRAMEBUFFER_BINDING, &prevFbo);
  glGetIntegerv(GL_VIEWPORT, prevVp);

  mpv_opengl_fbo fbo = { (int)g_mpv_fbo, w, h, isEs3 ? 0x8058 /* GL_RGBA8 */ : GL_RGBA };
  int flip_y = 0;
  mpv_render_param rparams[] = {
    { MPV_RENDER_PARAM_OPENGL_FBO, &fbo },
    { MPV_RENDER_PARAM_FLIP_Y, &flip_y },
    { MPV_RENDER_PARAM_INVALID, NULL }
  };
  int rc = mpv_render_context_render(g_mpv_gl, rparams);
  if (rc < 0) {
    static Uint32 lastErrLog;
    Uint32 nowMs = SDL_GetTicks();
    if (!lastErrLog || nowMs - lastErrLog > 5000) {
      lastErrLog = nowMs;
      fprintf(stderr, "[video] mpv_render_context_render error %d (%s)\n", rc, mpv_error_string(rc));
    }
  }
  g_has_frame = 1;

  glBindFramebuffer(GL_FRAMEBUFFER, (GLuint)prevFbo);
  glViewport(prevVp[0], prevVp[1], prevVp[2], prevVp[3]);
  gfx_invalidate_state();
}

static void frame_uv(float *u0, float *v0, float *u1, float *v1) {
  *u0 = 0.0f; *v0 = 0.0f; *u1 = 1.0f; *v1 = 1.0f;
  int vw = video_width(), vh = video_height();
  if (crop_on && vw > 0 && vh > 0) {
    *u0 = (float)cx / vw;
    *v0 = (float)cy / vh;
    *u1 = (float)(cx + cw) / vw;
    *v1 = (float)(cy + ch) / vh;
  }
}

void video_win_underlay(void) {
  if (!g_active) return;
  prepare_gl_frame();
  if (!g_has_frame || !g_mpv_tex) return;
  float u0, v0, u1, v1;
  frame_uv(&u0, &v0, &u1, &v1);
  gfx_image(g_mpv_tex, wx, wy, ww, wh, 0, 0xffffffffu, u0, v0, u1, v1);
}

void video_win_hole(float x, float y, float w, float h, float r, float a) {
  if (!g_active || !g_has_frame || !g_mpv_tex || ww <= 0 || wh <= 0) return;
  float u0, v0, u1, v1;
  frame_uv(&u0, &v0, &u1, &v1);
  float fu = (x - wx) / ww, fv = (y - wy) / wh;
  float gu = (x + w - wx) / ww, gv = (y + h - wy) / wh;
  gfx_image(g_mpv_tex, x, y, w, h, r,
            ((unsigned)(255 * (a > 1 ? 1 : a)) << 24) | 0xffffffu,
            u0 + (u1 - u0) * fu, v0 + (v1 - v0) * fv,
            u0 + (u1 - u0) * gu, v0 + (v1 - v0) * gv);
}

int video_win_real(void) {
  return g_active && g_has_media;
}
