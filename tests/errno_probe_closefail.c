/* SPDX-License-Identifier: MIT */
/*
 * errno_probe with a close(2) that always fails (errno EPIPE) after really
 * closing the descriptor: the "isolated close error" of audit M002-H H5, which
 * no ordinary file can produce on demand. Test double only; see
 * tests/test_wdiag.sh.
 */
#define _POSIX_C_SOURCE 200809L
#include <errno.h>
#include <unistd.h>

static int e9p_test_close(int fd)
{
    (void)close(fd);
    errno = EPIPE;
    return -1;
}
#define close e9p_test_close
#include "errno_probe.c"
