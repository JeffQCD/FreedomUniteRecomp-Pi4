// MHFU-Android -- KTX2 pictures for texture packs (host/texpack.c), through the
// Basis Universal transcoder (UASTC or ETC1S inside, zstd-supercompressed or
// not). PPSSPP's packs ship this way. Transcoded to what the GPU takes as it
// is, which keeps a high-resolution pack in a phone's memory: ASTC 4x4
// (phones), BC7 (PC graphics cards), else plain RGBA8.
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <mutex>

// basisu's asserts do not compile where uint64_t is unsigned long (Android).
#ifndef NDEBUG
#define NDEBUG
#endif
#include "basisu_transcoder.h"

#if defined(__linux__) && defined(__aarch64__) && !defined(__ANDROID__)
// A KTX2 that holds ASTC 4x4 as the GPU takes it, not supercompressed: nothing to
// transcode, only its levels (smallest first in the file) put largest first.
// 1: *out is set (NULL if the file is broken or may not be used); 0: not such a file.
// Opt-out: MHFU_NO_ASTC_PACK=1 (the game's own textures show instead).
static int astc_as_it_is(const uint8_t *data, size_t size, int want, int *w, int *h, uint32_t *gl_fmt,
                         uint32_t *bytes, uint32_t **out) {
    static const uint8_t id[12] = { 0xAB, 'K', 'T', 'X', ' ', '2', '0', 0xBB, '\r', '\n', 0x1A, '\n' };
    uint32_t hd[9];                  // vkFormat typeSize width height depth layers faces levels scheme
    if (size < 80 || memcmp(data, id, sizeof id)) return 0;
    memcpy(hd, data + 12, sizeof hd);
    if (hd[0] != 157 /* VK_FORMAT_ASTC_4x4_UNORM_BLOCK */ || hd[8] != 0) return 0;
    *out = nullptr;
    static const char *off = getenv("MHFU_NO_ASTC_PACK");
    const uint32_t width = hd[2], height = hd[3], levels = hd[7];
    if (!(want & 1) || (off && *off == '1') || !width || !height || width > 8192 || height > 8192 ||
        hd[4] || hd[5] > 1 || hd[6] != 1 || !levels || levels > 14 || size < 80 + 24 * (size_t)levels) return 1;
    uint64_t at[14], len[14], total = 0;
    for (uint32_t l = 0; l < levels; l++) {
        const uint32_t lw = width >> l ? width >> l : 1, lh = height >> l ? height >> l : 1;
        memcpy(&at[l], data + 80 + 24 * l, 8);
        memcpy(&len[l], data + 88 + 24 * l, 8);
        if (len[l] != (uint64_t)((lw + 3) / 4) * ((lh + 3) / 4) * 16 || at[l] > size || len[l] > size - at[l]) return 1;
        total += len[l];
    }
    uint8_t *p = (uint8_t *)malloc((size_t)total);
    if (!p) return 1;
    *out = (uint32_t *)p;
    for (uint32_t l = 0; l < levels; l++) { memcpy(p, data + at[l], (size_t)len[l]); p += len[l]; }
    *w = (int)width;
    *h = (int)height;
    *gl_fmt = 0x93B0;
    *bytes = (uint32_t)total;
    return 1;
}
#endif

// want: psprecomp's PSP_GL_ASTC4x4 (1) | PSP_GL_BC7 (2). *gl_fmt is the GL
// format of what came out (0 for RGBA8), *bytes its size.
extern "C" uint32_t *mhfu_ktx2_decode(const uint8_t *data, size_t size, int want, int *w, int *h,
                                      uint32_t *gl_fmt, uint32_t *bytes) {
#if defined(__linux__) && defined(__aarch64__) && !defined(__ANDROID__)
    uint32_t *astc;
    if (astc_as_it_is(data, size, want, w, h, gl_fmt, bytes, &astc)) return astc;
#endif
    static std::once_flag once;
    std::call_once(once, [] { basist::basisu_transcoder_init(); });

    basist::ktx2_transcoder t;
    if (!t.init(data, (uint32_t)size) || !t.start_transcoding()) return nullptr;
    const uint32_t width = t.get_width(), height = t.get_height();
    if (!width || !height || width > 8192 || height > 8192) return nullptr;

    basist::transcoder_texture_format fmt = basist::transcoder_texture_format::cTFRGBA32;
    uint32_t gl = 0;
    if (want & 1) { fmt = basist::transcoder_texture_format::cTFASTC_4x4_RGBA; gl = 0x93B0; }
    else if (want & 2) { fmt = basist::transcoder_texture_format::cTFBC7_RGBA; gl = 0x8E8C; }

    uint32_t units, out_bytes, pitch = 0, rows = 0;                 // blocks, or pixels for RGBA
    if (gl) {
        const uint32_t bw = (width + 3) / 4, bh = (height + 3) / 4;
        units = bw * bh;
        out_bytes = units * 16;
    } else {
        units = width * height;
        out_bytes = units * 4;
        pitch = width;
        rows = height;
    }
    const uint32_t level0_units = units;
    uint32_t levels = 1;
#if defined(__linux__) && defined(__aarch64__) && !defined(__ANDROID__)
    // Compressed: the file's smaller levels follow the first one, to the end of
    // `bytes` (render_gl.c's new_compressed takes them as they come).
    const uint32_t level0_bytes = out_bytes;
    if (gl)
        for (; levels < t.get_levels(); levels++)
            out_bytes += (((width >> levels) + 3) / 4 + !(width >> levels)) *
                         (((height >> levels) + 3) / 4 + !(height >> levels)) * 16;
#endif
    uint32_t *out = (uint32_t *)malloc(out_bytes);
    if (!out) return nullptr;
    if (!t.transcode_image_level(0, 0, 0, out, level0_units, fmt, 0, pitch, rows)) {
        free(out);
        return nullptr;
    }
#if defined(__linux__) && defined(__aarch64__) && !defined(__ANDROID__)
    for (uint32_t l = 1, at = level0_bytes; l < levels; l++) {
        const uint32_t n = (((width >> l) + 3) / 4 + !(width >> l)) * (((height >> l) + 3) / 4 + !(height >> l));
        if (!t.transcode_image_level(l, 0, 0, (uint8_t *)out + at, n, fmt)) { out_bytes = at; break; }
        at += n * 16;
    }
#endif
    (void)levels;
    *w = (int)width;
    *h = (int)height;
    *gl_fmt = gl;
    *bytes = out_bytes;
    return out;
}
