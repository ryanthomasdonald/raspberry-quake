/*
 * bootrw.h - the FAT boot partition (WADs, saves, settings) stays
 * read-only, and is made writable only while a file is being written.
 *
 * Mounted read-write, Linux marks a FAT partition "in use" and clears the
 * mark only when it is unmounted or made read-only again; and the FAT's
 * own bookkeeping can sit in memory for a while. Pulled power then left a
 * card that other computers distrust: macOS refused to read a fresh save
 * ("can't be read or written"), and its First Aid emptied it. Read-only
 * between writes, the card is always clean: making it read-only again
 * flushes everything and clears the mark.
 *
 * RQUAKE_BOOT_MOUNT names the mount point (the launcher sets /boot on the
 * device); unset, these do nothing (PCs, tests). Calls nest: the partition
 * goes read-only again when the outermost write is done.
 */
#ifndef RQUAKE_BOOTRW_H
#define RQUAKE_BOOTRW_H

#include <stdlib.h>
#ifdef __linux__
#include <sys/mount.h>
#endif

/* the options of /etc/fstab's line, kept across remounts */
#define RB_OPTIONS "flush,umask=022"

/* one counter for the whole program (weak: every file that includes this
 * shares the same one), so calls nest across files */
int rb_depth __attribute__((weak));

static inline void rb_writable(int on)
{
#ifdef __linux__
    int depth;
    const char *m = getenv("RQUAKE_BOOT_MOUNT");
    if (!m || !*m)
        return;
    unsigned long ro = 0;
    if (on) {
        depth = rb_depth++;
        if (depth != 0)
            return;
    } else {
        if (rb_depth == 0 || --rb_depth != 0)
            return;
        ro = MS_RDONLY;
    }
    /* (should a kernel refuse the options on a remount, without them) */
    if (mount(NULL, m, NULL, MS_REMOUNT | MS_NOATIME | ro, RB_OPTIONS) != 0)
        (void)mount(NULL, m, NULL, MS_REMOUNT | MS_NOATIME | ro, NULL);
#else
    (void)on;                   /* (only the Pi remounts: Linux) */
#endif
}

#endif
