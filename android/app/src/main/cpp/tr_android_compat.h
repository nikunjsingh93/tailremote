#pragma once
/* Included before every shared source file. Two Linux calls that Android's C library only has from
 * Android 9 and 11 on; calling the kernel directly instead would get the app killed on Android 8. */
#include <errno.h>
#include <stdlib.h>
#include <sys/types.h>
#include <sys/random.h>
#include <unistd.h>
#include <stdio.h>

static inline ssize_t tr_compat_getrandom(void *buf, size_t len, unsigned flags) {
    (void)flags;
    arc4random_buf(buf, len);
    return (ssize_t)len;
}
#define getrandom tr_compat_getrandom

static inline int tr_compat_renameat2(int od, const char *o, int nd, const char *n, unsigned flags) {
    /* Always called with "do not replace". Apps may not make hard links, the usual other way. */
    (void)od; (void)nd; (void)flags;
    if (access(n, F_OK) == 0) {
        errno = EEXIST;
        return -1;
    }
    return rename(o, n);
}
#define renameat2 tr_compat_renameat2

int tr_android_gethostname(char *out, size_t cap);
#define gethostname tr_android_gethostname
