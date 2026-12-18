/* The TV at 59.94 Hz and the emulated VBLANK in phase with it: see tv_sync.h. */
#include "tv_sync.h"

#if defined(__linux__) && defined(__aarch64__) && !defined(__ANDROID__)

#include "lobby.h"
#include "psprecomp/hle.h"
#include "psprecomp/render.h"

#include <drm/drm.h>
#include <linux/sync_file.h>
#include <math.h>
#include <poll.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>

#define PERIOD_NS   (1001e6 / 60.0)
#define TARGET      0.5      /* where in the refresh a picture should be done */
#define WINDOW      60       /* game frames per correction: two seconds */
#define RING        8
#define HELD_NS     20000000 /* a swap that waited for more than one refresh */

#define EGL_SYNC_NATIVE_FENCE 0x3144   /* EGL_ANDROID_native_fence_sync */
typedef void *(*create_sync_fn)(void *dpy, unsigned type, const int *attribs);
typedef unsigned (*destroy_sync_fn)(void *dpy, void *sync);
typedef int (*dup_fence_fn)(void *dpy, void *sync);

static int g_active;         /* the 59.94 Hz mode was set */

static int env_on(const char *name) {
    const char *e = getenv(name);
    return e && *e && *e != '0';
}

/* In-between frames are held to the TV too, unless MHFU_NO_TV5994_SMOOTH=1. */
static int smooth_too(void) {
    static int on = -1;
    if (on < 0) on = !env_on("MHFU_NO_TV5994_SMOOTH");
    return on;
}

bool mhfu_tv_sync_mode(SDL_Window *win, int w, int h) {
    g_active = 0;
    const char *drv = SDL_GetCurrentVideoDriver();
    if (!drv || strcmp(drv, "kmsdrm") != 0) return false;
    if (!env_on("MHFU_VSYNC") || env_on("MHFU_NO_TV5994")) return false;
    /* The window is made before MHFU_SMOOTH is acted on (main.c). */
    if (mhfu_fps60()) return false;
    if (!smooth_too() && (env_on("MHFU_SMOOTH") || psp_render_gl_interpolation())) return false;

    /* SDL lists a size and rate once, the first the TV gave: the progressive
     * one, before 1080i. */
    SDL_DisplayMode m;
    if (!SDL_GetClosestFullscreenDisplayMode(SDL_GetDisplayForWindow(win), w, h, 59.94f, false, &m) ||
        m.w != w || m.h != h || fabsf(m.refresh_rate - 59.94f) > 0.015f) {
        printf("tv: no %dx%d at 59.94 Hz, mode left alone\n", w, h);
        return false;
    }
    if (!SDL_SetWindowFullscreenMode(win, &m)) {
        printf("tv: 59.94 Hz refused (%s)\n", SDL_GetError());
        return false;
    }
    printf("tv: %dx%d at %.2f Hz\n", m.w, m.h, m.refresh_rate);
    g_active = 1;
    return true;
}

/* The one CRTC that is on. */
static uint32_t find_crtc(int fd) {
    uint32_t ids[16];
    struct drm_mode_card_res res;
    memset(&res, 0, sizeof res);
    res.crtc_id_ptr = (uintptr_t)ids;
    res.count_crtcs = 16;
    if (ioctl(fd, DRM_IOCTL_MODE_GETRESOURCES, &res) != 0 || res.count_crtcs > 16) return 0;
    for (uint32_t i = 0; i < res.count_crtcs; i++) {
        struct drm_mode_crtc c;
        memset(&c, 0, sizeof c);
        c.crtc_id = ids[i];
        if (ioctl(fd, DRM_IOCTL_MODE_GETCRTC, &c) == 0 && c.mode_valid) {
            printf("tv: crtc %u, %s, clock %u kHz%s\n", c.crtc_id, c.mode.name, c.mode.clock,
                   c.mode.flags & DRM_MODE_FLAG_INTERLACE ? ", INTERLACED" : "");
            return c.crtc_id;
        }
    }
    return 0;
}

/* When the last refresh began, CLOCK_MONOTONIC; 0 when it cannot be told. */
static int64_t last_vblank(int fd, uint32_t crtc) {
    struct drm_crtc_get_sequence s;
    memset(&s, 0, sizeof s);
    s.crtc_id = crtc;
    return ioctl(fd, DRM_IOCTL_CRTC_GET_SEQUENCE, &s) == 0 && s.active ? s.sequence_ns : 0;
}

/* When the GPU signalled a fence, the same clock: 0 not yet, -1 cannot be told. */
static int64_t fence_time(int fence) {
    struct pollfd p = { fence, POLLIN, 0 };
    if (poll(&p, 1, 0) == 0) return 0;
    struct sync_fence_info fi;
    struct sync_file_info info;
    memset(&fi, 0, sizeof fi);
    memset(&info, 0, sizeof info);
    info.num_fences = 1;
    info.sync_fence_info = (uintptr_t)&fi;
    if (ioctl(fence, SYNC_IOC_FILE_INFO, &info) != 0 || info.num_fences != 1 || fi.status != 1) return -1;
    return (int64_t)fi.timestamp_ns;
}

static uint64_t g_swap_from;  /* when the swap began; 0: not looked at */
static unsigned g_held;

/* The swap waits for the last flip before it hands the GPU this picture's work. */
void mhfu_tv_sync_swap(void) {
    static void (*flush)(void);
    static int early = -1, skip;
    if (early < 0) {
        early = !env_on("MHFU_NO_EARLY_FLUSH");
        skip = !env_on("MHFU_NO_HELD_SKIP");
        flush = (void (*)(void))SDL_GL_GetProcAddress("glFlush");
    }
    g_swap_from = 0;
    if (!g_active || !smooth_too() || !psp_render_gl_interpolation()) return;
    if (early && flush) flush();
    if (skip) g_swap_from = SDL_GetTicksNS();
}

void mhfu_tv_sync_swapped(SDL_Window *win) {
    if (g_swap_from && SDL_GetTicksNS() - g_swap_from > HELD_NS) {
        g_held++;
        psp_render_gl_swap_held();
    }
    static int state;        /* 0 to set up, 1 running, -1 off */
    static int fd, verbose;
    static uint32_t crtc;
    static void *dpy;
    static create_sync_fn create_sync;
    static destroy_sync_fn destroy_sync;
    static dup_fence_fn dup_fence;
    static int ring[RING];
    static unsigned head, tail;
    static int64_t base, prev;
    static double sx, sy;
    static int n, was_smooth;

    if (!g_active || state < 0) return;
    if (!state) {
        state = -1;
        if (env_on("MHFU_NO_PHASE_LOCK")) return;
        verbose = env_on("MHFU_TVSYNC_LOG");
        fd = (int)SDL_GetNumberProperty(SDL_GetWindowProperties(win), SDL_PROP_WINDOW_KMSDRM_DRM_FD_NUMBER, -1);
        dpy = SDL_EGL_GetCurrentDisplay();
        create_sync = (create_sync_fn)SDL_EGL_GetProcAddress("eglCreateSyncKHR");
        destroy_sync = (destroy_sync_fn)SDL_EGL_GetProcAddress("eglDestroySyncKHR");
        dup_fence = (dup_fence_fn)SDL_EGL_GetProcAddress("eglDupNativeFenceFDANDROID");
        if (fd < 0 || !dpy || !create_sync || !destroy_sync || !dup_fence ||
            !(crtc = find_crtc(fd)) || !last_vblank(fd, crtc)) {
            printf("tv: phase lock not available\n");
            return;
        }
        printf("tv: phase lock on\n");
        state = 1;
    }
    const int smooth = psp_render_gl_interpolation();
    if (smooth != was_smooth) {   /* F4 or the menu: the phase is another one */
        was_smooth = smooth;
        psp_intr_vblank_shift(0);
        n = 0;
        sx = sy = 0;
    }
    if (smooth && !smooth_too()) return;
    /* A picture's normal length: one refresh with in-between frames, else two. */
    const int64_t least = smooth ? 8000000 : 25000000, most = smooth ? 25000000 : 42000000;
    const int window = smooth ? 2 * WINDOW : WINDOW;

    /* The swap flushed the picture's work, so this fence is the picture's. */
    void *sync = create_sync(dpy, EGL_SYNC_NATIVE_FENCE, NULL);
    const int fence = sync ? dup_fence(dpy, sync) : -1;
    if (sync) destroy_sync(dpy, sync);
    if (fence < 0) {
        printf("tv: no GPU fence, phase lock off\n");
        psp_intr_vblank_shift(0);
        while (tail != head) close(ring[tail++ % RING]);
        state = -1;
        return;
    }
    if (head - tail == RING) close(ring[tail++ % RING]);
    ring[head++ % RING] = fence;

    while (tail != head) {
        const int64_t t = fence_time(ring[tail % RING]);
        if (!t) break;
        close(ring[tail++ % RING]);
        if (t < 0) continue;
        const int64_t dt = t - prev;
        prev = t;
        if (dt < least || dt > most) continue;   /* loading, or a long frame */
        if (!n && !(base = last_vblank(fd, crtc))) continue;
        const double a = 2 * M_PI * fmod((double)(t - base) / PERIOD_NS, 1.0);
        sx += cos(a);
        sy += sin(a);
        if (++n < window) continue;
        const double steady = sqrt(sx * sx + sy * sy) / n;
        double at = atan2(sy, sx) / (2 * M_PI);
        if (at < 0) at += 1;
        double err = at - TARGET;                       /* > 0: done too late */
        n = 0;
        sx = sy = 0;
        /* Half of it at a time. Scattered pictures have no phase to speak of. */
        const int64_t shift = steady > 0.5 ? (int64_t)(-err * PERIOD_NS / 2) : 0;
        psp_intr_vblank_shift(shift);
        if (verbose) printf("tv: phase %.3f steady %.2f shift %+.2f ms held %u\n", at, steady, shift / 1e6, g_held);
    }
}

#endif
