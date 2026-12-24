/* The disc image read ahead into memory: see iso_warm.h. */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "iso_warm.h"

#if defined(__linux__) && defined(__aarch64__) && !defined(__ANDROID__)

#include <fcntl.h>
#include <pthread.h>
#include <sched.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#define CHUNK    (256 * 1024)        /* about 1 ms of the drive: what a game read may wait behind */
#define PAUSE_NS 4000000             /* between chunks: about 50 MB/s */
#define SPARE_KB (1536 * 1024)       /* memory left over, or the image is not read */

static double now_ms(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (double)t.tv_sec * 1e3 + (double)t.tv_nsec / 1e6;
}

static long available_kb(void) {
    char line[128];
    long kb = 0;
    FILE *f = fopen("/proc/meminfo", "r");
    if (!f) return 0;
    while (fgets(line, sizeof line, f) && sscanf(line, "MemAvailable: %ld", &kb) != 1) {}
    fclose(f);
    return kb;
}

static void *warm_main(void *arg) {
    const int fd = (int)(intptr_t)arg;
    /* The OS core, and only when nothing else wants it. */
    cpu_set_t set;
    CPU_ZERO(&set);
    CPU_SET(0, &set);
    pthread_setaffinity_np(pthread_self(), sizeof set, &set);
    struct sched_param sp = {0};
    pthread_setschedparam(pthread_self(), SCHED_IDLE, &sp);

    struct stat st;
    if (fstat(fd, &st) != 0 || available_kb() < (long)(st.st_size / 1024) + SPARE_KB) {
        printf("iso: not read ahead (not enough free memory)\n");
        close(fd);
        return NULL;
    }
    posix_fadvise(fd, 0, 0, POSIX_FADV_RANDOM);     /* only the chunks asked for */
    const double t0 = now_ms();
    double worst = 0;
    for (off_t at = 0; at < st.st_size; at += CHUNK) {
        const off_t end = at + CHUNK < st.st_size ? at + CHUNK : st.st_size;
        const double t = now_ms();
        char last;
        /* Read into the cache without a copy; the last byte tells when it is there. */
        posix_fadvise(fd, at, end - at, POSIX_FADV_WILLNEED);
        if (pread(fd, &last, 1, end - 1) != 1) {
            printf("iso: read ahead stopped at %lld MB\n", (long long)(at >> 20));
            close(fd);
            return NULL;
        }
        const double took = now_ms() - t;
        if (took > worst) worst = took;
        if (took > 0.1) nanosleep(&(struct timespec){0, PAUSE_NS}, NULL);   /* else it was in memory */
    }
    printf("iso: %lld MB in memory after %.1f s (slowest %d KB: %.1f ms)\n",
           (long long)(st.st_size >> 20), (now_ms() - t0) / 1e3, CHUNK / 1024, worst);
    close(fd);
    return NULL;
}

void mhfu_iso_warm(const char *path) {
    const char *off = getenv("MHFU_NO_ISO_WARM");
    if (!path || (off && *off && *off != '0')) return;
    const int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return;
    pthread_t t;
    if (pthread_create(&t, NULL, warm_main, (void *)(intptr_t)fd) != 0) { close(fd); return; }
    pthread_detach(t);
}

#endif
