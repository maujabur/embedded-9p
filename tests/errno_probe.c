/* SPDX-License-Identifier: MIT */
/*
 * errno_probe: perform ONE file-system operation and report exactly how it
 * ended, so a test can assert the intended errno instead of "some failure"
 * (audit C10). Used by tests/mount_smoke.sh against a 9p mount, and by
 * tests/test_errno_oracle.sh against a scratch directory.
 *
 *   errno_probe open    PATH FLAGS [DATA]   FLAGS: comma list of
 *                                           rdonly,wronly,rdwr,creat,trunc,append
 *                                           DATA (optional) is written after open
 *   errno_probe pwrite  PATH OFFSET LEN     LEN bytes of 'x' at OFFSET (wronly)
 *   errno_probe read    PATH                open rdonly + read up to 4096
 *   errno_probe stat|chdir|opendir|mkdir|unlink PATH
 *   errno_probe chmod   PATH OCTAL_MODE
 *   errno_probe truncate PATH LENGTH
 *
 * Output: EXACTLY one line on stdout, nothing else:
 *   RESULT v1 status=ok
 *   RESULT v1 status=err stage=<syscall> errno=<NAME>
 *   RESULT v1 status=short stage=<syscall> wrote=<n> want=<m>
 * A short write is its own status; no errno is invented for it. Exit status:
 * 0 ok, 1 err, 3 short, 2 usage error (no RESULT line: the caller must treat
 * that as a local failure, not as a refusal). tests/lib_errno_oracle.sh checks
 * that the status, the exit code and the line agree.
 */
#define _POSIX_C_SOURCE 200809L
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

static const struct { int e; const char *n; } names[] = {
    {EPERM, "EPERM"}, {ENOENT, "ENOENT"}, {EIO, "EIO"}, {EBADF, "EBADF"},
    {EACCES, "EACCES"}, {EBUSY, "EBUSY"}, {EEXIST, "EEXIST"},
    {ENOTDIR, "ENOTDIR"}, {EISDIR, "EISDIR"}, {EINVAL, "EINVAL"},
    {EMFILE, "EMFILE"}, {EFBIG, "EFBIG"}, {ENOSPC, "ENOSPC"},
    {EROFS, "EROFS"}, {ENAMETOOLONG, "ENAMETOOLONG"}, {ENOSYS, "ENOSYS"},
    {ENOTEMPTY, "ENOTEMPTY"}, {EOPNOTSUPP, "EOPNOTSUPP"},
    {EPROTO, "EPROTO"}, {ECONNRESET, "ECONNRESET"}, {ENOTCONN, "ENOTCONN"},
    {EPIPE, "EPIPE"}, {ESTALE, "ESTALE"}, {ETIMEDOUT, "ETIMEDOUT"},
    {ECONNREFUSED, "ECONNREFUSED"}, {EHOSTUNREACH, "EHOSTUNREACH"},
    {ECONNABORTED, "ECONNABORTED"}, {ENETDOWN, "ENETDOWN"},
    {ENETUNREACH, "ENETUNREACH"}, {ESHUTDOWN, "ESHUTDOWN"},
    {EAGAIN, "EAGAIN"}, {EINTR, "EINTR"}, {ENOMEM, "ENOMEM"},
    /* local/resource failures that tests/lib_errno_oracle.sh must recognise
     * by NAME (is_local_errno): a number such as E23 would slip past it */
    {ENFILE, "ENFILE"}, {EFAULT, "EFAULT"}, {ENOBUFS, "ENOBUFS"},
};

static int fail(const char *stage, int e)
{
    size_t i;
    for (i = 0; i < sizeof names / sizeof names[0]; i++)
        if (names[i].e == e) {
            printf("RESULT v1 status=err stage=%s errno=%s\n", stage, names[i].n);
            return 1;
        }
    printf("RESULT v1 status=err stage=%s errno=E%d\n", stage, e);
    return 1;
}

static int usage(void)
{
    fputs("usage: see tests/errno_probe.c\n", stderr);
    return 2;
}

static int parse_flags(const char *s, int *out)
{
    char buf[128], *tok, *save = NULL;
    int f = 0, acc = -1;
    if (strlen(s) >= sizeof buf)
        return -1;
    strcpy(buf, s);
    for (tok = strtok_r(buf, ",", &save); tok; tok = strtok_r(NULL, ",", &save)) {
        if (!strcmp(tok, "rdonly")) acc = O_RDONLY;
        else if (!strcmp(tok, "wronly")) acc = O_WRONLY;
        else if (!strcmp(tok, "rdwr")) acc = O_RDWR;
        else if (!strcmp(tok, "creat")) f |= O_CREAT;
        else if (!strcmp(tok, "trunc")) f |= O_TRUNC;
        else if (!strcmp(tok, "append")) f |= O_APPEND;
        else return -1;
    }
    if (acc < 0)
        return -1;
    *out = f | acc;
    return 0;
}

int main(int argc, char **argv)
{
    const char *op = argc > 2 ? argv[1] : NULL, *path = argc > 2 ? argv[2] : NULL;
    int fd;

    if (!op)
        return usage();
    if (!strcmp(op, "open") && argc >= 4) {
        int fl;
        if (parse_flags(argv[3], &fl) < 0)
            return usage();
        fd = open(path, fl, 0666);
        if (fd < 0)
            return fail("open", errno);
        if (argc >= 5) {
            size_t n = strlen(argv[4]);
            ssize_t w = write(fd, argv[4], n);
            if (w < 0) {
                int e = errno;
                close(fd);
                return fail("write", e);
            }
            if ((size_t)w != n) {
                close(fd);
                printf("RESULT v1 status=short stage=write wrote=%zd want=%zu\n",
                       w, n);
                return 3;
            }
        }
        if (close(fd) < 0)
            return fail("close", errno);
    } else if (!strcmp(op, "pwrite") && argc == 5) {
        static char buf[65536];
        char *end;
        long long off = strtoll(argv[3], &end, 10);
        long len = strtol(argv[4], NULL, 10);
        ssize_t w;
        if (*end || off < 0 || len < 0 || (size_t)len > sizeof buf)
            return usage();
        memset(buf, 'x', sizeof buf);
        fd = open(path, O_WRONLY);
        if (fd < 0)
            return fail("open", errno);
        w = pwrite(fd, buf, (size_t)len, (off_t)off);
        if (w < 0) {
            int e = errno;
            close(fd);
            return fail("pwrite", e);
        }
        close(fd);
        if (w != len) {
            printf("RESULT v1 status=short stage=pwrite wrote=%zd want=%ld\n",
                   w, len);
            return 3;
        }
    } else if (!strcmp(op, "read")) {
        char buf[4096];
        fd = open(path, O_RDONLY);
        if (fd < 0)
            return fail("open", errno);
        if (read(fd, buf, sizeof buf) < 0) {
            int e = errno;
            close(fd);
            return fail("read", e);
        }
        close(fd);
    } else if (!strcmp(op, "stat")) {
        struct stat st;
        if (stat(path, &st) < 0)
            return fail("stat", errno);
    } else if (!strcmp(op, "chdir")) {
        if (chdir(path) < 0)
            return fail("chdir", errno);
    } else if (!strcmp(op, "opendir")) {
        DIR *d = opendir(path);
        if (!d)
            return fail("opendir", errno);
        errno = 0;
        (void)readdir(d);
        if (errno) {
            int e = errno;
            closedir(d);
            return fail("readdir", e);
        }
        closedir(d);
    } else if (!strcmp(op, "mkdir")) {
        if (mkdir(path, 0755) < 0)
            return fail("mkdir", errno);
    } else if (!strcmp(op, "unlink")) {
        if (unlink(path) < 0)
            return fail("unlink", errno);
    } else if (!strcmp(op, "truncate") && argc == 4) {
        char *end;
        long long len = strtoll(argv[3], &end, 10);
        if (*end || len < 0)
            return usage();
        if (truncate(path, (off_t)len) < 0)
            return fail("truncate", errno);
    } else if (!strcmp(op, "chmod") && argc == 4) {
        if (chmod(path, (mode_t)strtol(argv[3], NULL, 8)) < 0)
            return fail("chmod", errno);
    } else {
        return usage();
    }
    puts("RESULT v1 status=ok");
    return 0;
}
