/* The disc image, read into the system's file cache while the game starts
 * (Linux ARM64 boards only, nothing elsewhere).
 *
 * A disc read holds the game's thread until it is done. On the Pi's USB SSD
 * nearly all take under a millisecond, but now and then one takes over 100, and
 * the music breaks. With the image (850 MB) in memory a read never waits for
 * the drive. The memory stays the system's to take back, and nothing is read
 * ahead on a board that is short of it. Opt-out: MHFU_NO_ISO_WARM=1. */
#ifndef MHFU_ISO_WARM_H
#define MHFU_ISO_WARM_H
#if defined(__linux__) && defined(__aarch64__) && !defined(__ANDROID__)
void mhfu_iso_warm(const char *path);
#else
static inline void mhfu_iso_warm(const char *path) { (void)path; }
#endif
#endif
