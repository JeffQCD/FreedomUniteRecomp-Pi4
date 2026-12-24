/* The pictures each area uses, remembered, and sent to the GPU while the game
 * still loads it (Linux ARM64 boards only, nothing elsewhere; part of texpack.c).
 *
 * The list of an area (stageNNN.ovl) is what the GE asked the pack for from the
 * overlay's load to ST_AFTER frames into the scene; a picture not seen in
 * ST_MISS visits leaves it. It is kept in texpack_stages.txt, next to
 * settings.ini. An area never visited has none: its scene waits as before
 * (render_gl_scene.h). Opt-out: MHFU_NO_TEX_PRELOAD=1. MHFU_SCENE_LOG=1 tells
 * how each area went. */
#ifndef MHFU_TEXPACK_STAGE_H
#define MHFU_TEXPACK_STAGE_H
#if defined(__linux__) && defined(__aarch64__) && !defined(__ANDROID__)
#define ST_MAX   256
#define ST_AFTER 45
#define ST_MISS  3
typedef struct { int file; uint8_t miss, seen, sent; } stent;
typedef struct { char name[16]; int n; stent v[ST_MAX]; } stlist;
static stlist **g_st;
static int g_nst, g_st_cur = -1, g_st_left, g_st_dirty, g_st_sent, g_st_late;

static stlist *stage_get(const char *name) {
    for (int i = 0; i < g_nst; i++) if (!strcmp(g_st[i]->name, name)) return g_st[i];
    stlist **p = (stlist **)realloc(g_st, sizeof *g_st * (size_t)(g_nst + 1));
    if (!p) return NULL;
    g_st = p;
    stlist *s = (stlist *)calloc(1, sizeof *s);
    if (!s) return NULL;
    snprintf(s->name, sizeof s->name, "%s", name);
    return g_st[g_nst++] = s;
}

static stent *stage_ent(stlist *s, int fi) {
    for (int i = 0; i < s->n; i++) if (s->v[i].file == fi) return &s->v[i];
    if (s->n == ST_MAX) return NULL;
    stent *e = &s->v[s->n++];
    memset(e, 0, sizeof *e);
    e->file = fi;
    return e;
}

/* The GE asked for this file (under g_lock). */
static void stage_note(int fi) {
    stent *e = g_st_cur >= 0 ? stage_ent(g_st[g_st_cur], fi) : NULL;
    if (e) e->seen = 1;
}

/* The area's scene has been on for a while (under g_lock). */
static void stage_end(void) {
    stlist *s = g_st[g_st_cur];
    int k = 0;
    for (int i = 0; i < s->n; i++) {
        stent e = s->v[i];
        e.miss = e.seen || psp_render_gl_tex_shown(e.file) ? 0 : (uint8_t)(e.miss + 1);
        if (e.miss < ST_MISS) s->v[k++] = e;
    }
    s->n = k;
    tl_row('F', k, s->name, g_st_sent, g_st_late, 0, 0);
    g_st_cur = -1;
    g_st_dirty = 1;
    SDL_SignalCondition(g_wake);                        /* the loader's thread writes the file */
    if (getenv("MHFU_SCENE_LOG"))
        fprintf(stderr, "preload: %s, %d sent ahead, %d after the scene began, %d listed\n", s->name, g_st_sent, g_st_late, k);
}

/* psprecomp's preloader: the game's thread, once a frame, the GE idle. */
static void stage_tick(int scene) {
    if (g_st_cur < 0) return;
    SDL_LockMutex(g_lock);
    stlist *s = g_st[g_st_cur];
    for (int i = 0; i < s->n; i++) {
        stent *e = &s->v[i];
        pfile *f = &g_files[e->file];
        if (e->sent || f->state != F_READY || !f->gl_fmt) continue;
        if (psp_render_gl_tex_held(e->file)) { e->sent = 1; continue; }
        if (!psp_render_gl_upload_ok(f->bytes)) break;
        uint32_t *copy = (uint32_t *)malloc(f->bytes);
        if (!copy) break;
        memcpy(copy, f->rgba, f->bytes);
        e->sent = 1;
        if (!psp_render_gl_tex_put(e->file, f->w, f->h, copy, f->gl_fmt, f->bytes)) continue;
        f->used = ++g_clock;
        tl_row('P', e->file, f->path, scene, 0, 0, f->bytes);
        if (scene || g_st_left < ST_AFTER) g_st_late++; else g_st_sent++;
    }
    if (scene && g_st_left == ST_AFTER) {                /* its first frame: what is not there yet */
        int left = 0;
        for (int i = 0; i < s->n; i++) left += !s->v[i].sent && !psp_render_gl_tex_held(s->v[i].file);
        tl_row('C', s->n, s->name, g_st_sent, left, 0, 0);
    }
    if ((scene || g_st_left < ST_AFTER) && --g_st_left <= 0) stage_end();
    SDL_UnlockMutex(g_lock);
}

void mhfu_texpack_stage(const char *name) {
    static int off = -1;
    if (off < 0) { const char *e = getenv("MHFU_NO_TEX_PRELOAD"); off = e && !strcmp(e, "1"); }
    if (off || !g_lock) return;
    char id[16];
    snprintf(id, sizeof id, "%.*s", (int)strcspn(name, "."), name);
    SDL_LockMutex(g_lock);
    g_st_cur = -1;
    stlist *s = stage_get(id);
    if (s) {
        for (int i = 0; i < g_nst; i++) if (g_st[i] == s) g_st_cur = i;
        g_st_left = ST_AFTER;
        g_st_sent = g_st_late = 0;
        tl_row('E', s->n, s->name, 0, 0, 0, 0);
        for (int i = s->n - 1; i >= 0; i--) {           /* the queue's end goes first */
            stent *e = &s->v[i];
            e->seen = e->sent = 0;
            if (g_files[e->file].state != F_UNLOADED || psp_render_gl_tex_held(e->file)) continue;
            g_files[e->file].state = F_LOADING;
            g_queue[g_nq++] = e->file;
            tl_row('Q', e->file, g_files[e->file].path, g_nq, 1, 0, 0);
        }
        SDL_SignalCondition(g_wake);
    }
    SDL_UnlockMutex(g_lock);
}

/* ---- the file: "stage139 0 areas/pokke/x.ktx2", the visits missed in the middle */
static char g_st_path[1024];

static int stage_cmp(const void *a, const void *b) {
    return strcmp(g_files[*(const int *)a].path, g_files[*(const int *)b].path);
}
static void stage_load(void) {
    char *pref = SDL_GetPrefPath("PateeerQ", "MHFU");
    if (!pref) return;
    snprintf(g_st_path, sizeof g_st_path, "%stexpack_stages.txt", pref);
    SDL_free(pref);
    FILE *f = fopen(g_st_path, "r");
    int *by = f ? (int *)malloc(sizeof *by * (size_t)g_nfiles) : NULL;
    if (by) {
        char line[1200], name[16], path[1024];
        int miss;
        for (int i = 0; i < g_nfiles; i++) by[i] = i;
        qsort(by, (size_t)g_nfiles, sizeof *by, stage_cmp);
        while (fgets(line, sizeof line, f)) {
            if (sscanf(line, "%15s %d %1023[^\n]", name, &miss, path) != 3) continue;
            int lo = 0, hi = g_nfiles - 1, at = -1;
            while (lo <= hi && at < 0) {
                const int m = (lo + hi) / 2, c = strcmp(path, g_files[by[m]].path);
                if (!c) at = by[m]; else if (c < 0) hi = m - 1; else lo = m + 1;
            }
            stlist *s = at >= 0 ? stage_get(name) : NULL;
            stent *e = s ? stage_ent(s, at) : NULL;
            if (e) e->miss = (uint8_t)miss;
        }
        free(by);
    }
    if (f) fclose(f);
}

/* The loader's thread, idle (under g_lock, let go to write): 1 if it wrote. */
static int stage_save(void) {
    if (!g_st_dirty) return 0;
    g_st_dirty = 0;
    size_t cap = 1, n = 0;
    for (int i = 0; i < g_nst; i++)
        for (int k = 0; k < g_st[i]->n; k++) cap += strlen(g_files[g_st[i]->v[k].file].path) + 32;
    char *b = (char *)malloc(cap), tmp[1040];
    if (!b) return 0;
    for (int i = 0; i < g_nst; i++)
        for (int k = 0; k < g_st[i]->n; k++)
            n += (size_t)snprintf(b + n, cap - n, "%s %d %s\n", g_st[i]->name, g_st[i]->v[k].miss,
                                  g_files[g_st[i]->v[k].file].path);
    SDL_UnlockMutex(g_lock);
    snprintf(tmp, sizeof tmp, "%s.tmp", g_st_path);
    FILE *f = g_st_path[0] ? fopen(tmp, "w") : NULL;
    if (f) {
        const int ok = fwrite(b, 1, n, f) == n;
        if (!fclose(f) && ok) rename(tmp, g_st_path);
    }
    free(b);
    SDL_LockMutex(g_lock);
    return 1;
}
#define stage_init() (stage_load(), psp_render_gl_set_preloader(stage_tick))
#else
#define stage_note(fi) ((void)0)
#define stage_save()   0
#define stage_init()   ((void)0)
#endif
#endif
