/* MHFU_FRAMELOG's table of the texture pack, <prefix>_tex.csv (Linux ARM64 boards
 * only, nothing elsewhere). t_ms is the clock of the other tables:
 *   Q  the GE asked for a picture that is not in memory: queued (v1: in the queue)
 *   S  the loader took it
 *   L  loaded: v1 read ms, v2 decode ms, v3 CPU ms of the loader's thread, bytes
 *   U  handed over for the upload: v1 ms of the copy, bytes
 *   P  the same, ahead of the area's scene (texpack_stage.h; its Q has v2 1)
 *   E, C, F  an area's overlay loaded, its first frame, its list closed: file is
 *      the list's length, v1 the pictures sent ahead, v2 those missing (C), late (F)
 * Every call is made under g_lock, except the clocks. */
#ifndef MHFU_TEXPACK_LOG_H
#define MHFU_TEXPACK_LOG_H
#include "psprecomp/framelog.h"
#if PSP_FRAMELOG
#include <time.h>
static uint64_t g_tl_read_us, g_tl_dec_us;           /* the loader's last decode() */
static uint64_t tl_now(void) { return PSP_FL_ON() ? psp_framelog_now_us() : 0; }
static uint64_t tl_cpu(void) {
    struct timespec ts;
    if (!PSP_FL_ON()) return 0;
    clock_gettime(CLOCK_THREAD_CPUTIME_ID, &ts);
    return (uint64_t)ts.tv_sec * 1000000u + (uint64_t)ts.tv_nsec / 1000u;
}
static void tl_row(char kind, int fi, const char *path, double v1, double v2, double v3, uint32_t bytes) {
    static FILE *f;
    static int tried;
    if (!PSP_FL_ON()) return;
    if (!tried) {
        char p[1100];
        const char *e = getenv("MHFU_FRAMELOG");
        tried = 1;
        snprintf(p, sizeof p, "%s_tex.csv", e && strcmp(e, "1") ? e : "/tmp/mhfu_framelog");
        f = fopen(p, "w");
        if (f) { setvbuf(f, NULL, _IOFBF, 1 << 18); fprintf(f, "t_ms,kind,file,v1,v2,v3,bytes,path\n"); }
    }
    if (f) fprintf(f, "%.3f,%c,%d,%.3f,%.3f,%.3f,%u,%s\n", psp_framelog_t_ms(), kind, fi, v1, v2, v3, bytes, path);
    if (f && (kind == 'E' || kind == 'C' || kind == 'F')) fflush(f);   /* the game may end without closing it */
}
#else
static uint64_t g_tl_read_us, g_tl_dec_us;
#define tl_now() ((uint64_t)0)
#define tl_cpu() ((uint64_t)0)
#define tl_row(kind, fi, path, v1, v2, v3, bytes) ((void)0)
#endif
#endif
