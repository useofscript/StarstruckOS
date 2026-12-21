#ifndef STARSTRUCK_X64_LIVE_MODE_H
#define STARSTRUCK_X64_LIVE_MODE_H

/*
 * Live mode: StarstruckOS was started from the live disc image's "Try it
 * now" entry (boot-information flag STARSTRUCK_BOOT_FLAG_LIVE). The kernel
 * sets it once from validated boot information, before any driver starts,
 * and it never changes afterwards. Code that would write to a disk, keep
 * anything after power-off, or touch the boot medium must check it first.
 * See docs/architecture/live-image.md.
 *
 * Returns 1 in live mode, 0 otherwise.
 */
int starstruck_live_mode(void);

#endif
