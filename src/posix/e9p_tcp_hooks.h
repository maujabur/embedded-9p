/* SPDX-License-Identifier: MIT */
/*
 * Private test seam for e9p_tcp.c. Not installed, not part of the public API.
 *
 * Compiling e9p_tcp.c with -DE9P_TCP_TEST_HOOKS routes allocation, free,
 * setsockopt, close, clock, poll, accept4, recv and send through the functions below, which the test program
 * defines. This gives deterministic fault injection (the Nth allocation
 * fails, a given socket option is refused) and lets a test prove that no
 * descriptor it does not own is ever closed. Production builds do not define
 * the macro and call the libc functions directly.
 */
#ifndef E9P_TCP_HOOKS_H
#define E9P_TCP_HOOKS_H

#include <poll.h>
#include <stddef.h>
#include <stdint.h>
#include <sys/socket.h>
#include <sys/types.h>

void *e9p_hk_calloc(size_t n, size_t sz);
void *e9p_hk_malloc(size_t sz);
void e9p_hk_free(void *p);
int e9p_hk_setsockopt(int fd, int level, int name, const void *val,
                      socklen_t len);
int e9p_hk_close(int fd);
/* Clock and I/O seams: a test can control time and inject EMFILE, EAGAIN or
 * a time jump between two steps of one loop iteration. */
uint64_t e9p_hk_now_ms(void);
int e9p_hk_poll(struct pollfd *fds, nfds_t n, int timeout_ms);
int e9p_hk_accept4(int fd, struct sockaddr *a, socklen_t *l, int flags);
ssize_t e9p_hk_recv(int fd, void *buf, size_t n, int flags);
ssize_t e9p_hk_send(int fd, const void *buf, size_t n, int flags);

#endif
