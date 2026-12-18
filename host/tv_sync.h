/* 30 fps, or 60 with in-between frames, on a TV driven straight from KMS (Linux ARM64 boards only).
 *
 * The PSP's screen runs at 59.94 Hz and the game follows it, so on a 60.00 Hz TV
 * a picture is held for a third refresh every so often. With vsync asked for
 * (MHFU_VSYNC=1), the TV is put in 1080p59.94 and the
 * emulated VBLANK is kept at the phase where pictures are done halfway between
 * two refreshes, as far as they can be from missing one.
 *
 * MHFU_NO_TV5994=1 leaves the TV's mode alone (and so the phase too);
 * MHFU_NO_TV5994_SMOOTH=1 both with in-between frames only;
 * With in-between frames the GPU gets a picture's work before the swap waits
 * (MHFU_NO_EARLY_FLUSH=1 not), and a swap held for longer than a refresh
 * leaves the next in-between frame out (MHFU_NO_HELD_SKIP=1 not).
 * MHFU_NO_PHASE_LOCK=1 only the phase. MHFU_TVSYNC_LOG=1 prints the phase. */
#ifndef MHFU_TV_SYNC_H
#define MHFU_TV_SYNC_H

#include <SDL3/SDL.h>

#if defined(__linux__) && defined(__aarch64__) && !defined(__ANDROID__)
/* Put the window in the 59.94 Hz mode of size w x h. False: nothing changed. */
bool mhfu_tv_sync_mode(SDL_Window *win, int w, int h);
/* Before each swap, and after it, on the render thread with its context current. */
void mhfu_tv_sync_swap(void);
void mhfu_tv_sync_swapped(SDL_Window *win);
#else
static inline bool mhfu_tv_sync_mode(SDL_Window *win, int w, int h) { (void)win; (void)w; (void)h; return false; }
static inline void mhfu_tv_sync_swap(void) { }
static inline void mhfu_tv_sync_swapped(SDL_Window *win) { (void)win; }
#endif

#endif
