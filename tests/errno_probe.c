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
 *   errno_probe wseq    PATH FLAGS OFFSET DATA [fsync]
 *                       open, ONE write (OFFSET "-": write(2) at the current
 *                       position; a number: pwrite(2) there), then fstat, an
 *                       optional fsync and close, ALL attempted even after a
 *                       failed or short write, each recorded separately in the
 *                       diagnostic file. DATA "@N" means N bytes of 'x'
 *                       (1..65536); anything else is the literal bytes. N or
 *                       the literal length must be > 0: a zero-length write
 *                       is not an experiment and is a usage error.
 *
 * Output: EXACTLY one line on stdout, nothing else:
 *   RESULT v1 status=ok
 *   RESULT v1 status=err stage=<syscall> errno=<NAME>
 *   RESULT v1 status=short stage=<syscall> wrote=<n> want=<m>
 * A short write is its own status; no errno is invented for it. Exit status:
 * 0 ok, 1 err, 3 short, 2 usage error (no RESULT line: the caller must treat
 * that as a local failure, not as a refusal). tests/lib_errno_oracle.sh checks
 * that the status, the exit code and the line agree.
 *
 * Diagnostic file (M002-G). When E9P_PROBE_DIAG names a file, every system call
 * the probe makes in the write paths (open, write/pwrite, fstat, fsync, close)
 * appends ONE line there, separate from the single RESULT line:
 *   DIAG v1 step=<call> ret=<return value> errno=<NAME|-> [off=<n>] [want=<n>]
 * ret is the value the call returned, errno is shown only when ret < 0, and the
 * data written is never recorded (only its length). The RESULT line, the exit
 * statuses and their meaning are unchanged: a short write (including a return
 * of 0 for a positive request) is still status=short, never a refusal.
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

static const char *errname(int e, char *buf, size_t n)
{
    size_t i;
    for (i = 0; i < sizeof names / sizeof names[0]; i++)
        if (names[i].e == e)
            return names[i].n;
    snprintf(buf, n, "E%d", e);
    return buf;
}

static int fail(const char *stage, int e)
{
    char b[24];
    printf("RESULT v1 status=err stage=%s errno=%s\n", stage, errname(e, b, sizeof b));
    return 1;
}

/* One diagnostic line per call; no-op unless E9P_PROBE_DIAG is set. e is the
 * errno captured right after the call (only used when ret < 0). */
static void diag(const char *step, long long ret, int e, long long off,
                 long long want)
{
    const char *path = getenv("E9P_PROBE_DIAG");
    FILE *f;
    char b[24];
    if (!path || !*path || !(f = fopen(path, "a")))
        return;
    fprintf(f, "DIAG v1 step=%s ret=%lld errno=%s", step, ret,
            ret < 0 ? errname(e, b, sizeof b) : "-");
    if (off >= 0)
        fprintf(f, " off=%lld", off);
    if (want >= 0)
        fprintf(f, " want=%lld", want);
    fputc('\n', f);
    fclose(f);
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
        {
            int e = errno;
            diag("open", fd, e, -1, -1);
            if (fd < 0)
                return fail("open", e);
        }
        if (argc >= 5) {
            size_t n = strlen(argv[4]);
            ssize_t w = write(fd, argv[4], n);
            int e = errno;
            diag("write", (long long)w, e, -1, (long long)n);
            if (w < 0) {
                int cr = close(fd), ce = errno;
                diag("close", cr, ce, -1, -1);
                return fail("write", e);
            }
            if ((size_t)w != n) {
                int cr = close(fd), ce = errno;
                diag("close", cr, ce, -1, -1);
                printf("RESULT v1 status=short stage=write wrote=%zd want=%zu\n",
                       w, n);
                return 3;
            }
        }
        {
            int cr = close(fd), ce = errno;
            diag("close", cr, ce, -1, -1);
            if (cr < 0)
                return fail("close", ce);
        }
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
        {
            int e = errno;
            diag("open", fd, e, -1, -1);
            if (fd < 0)
                return fail("open", e);
        }
        w = pwrite(fd, buf, (size_t)len, (off_t)off);
        {
            int e = errno, cr, ce;
            diag("pwrite", (long long)w, e, off, len);
            cr = close(fd);
            ce = errno;
            diag("close", cr, ce, -1, -1);
            if (w < 0)
                return fail("pwrite", e);
        }
        if (w != len) {
            printf("RESULT v1 status=short stage=pwrite wrote=%zd want=%ld\n",
                   w, len);
            return 3;
        }
    } else if (!strcmp(op, "wseq") && (argc == 6 || argc == 7)) {
        /* one write, then everything that could report a deferred error */
        static char buf[65536];
        const char *data = argv[5];
        size_t len;
        int fl, do_sync = 0, we = 0, cr, ce, fr, fe = 0, sr, se;
        long long off = -1;
        ssize_t w;
        struct stat st;
        if (argc == 7) {
            if (strcmp(argv[6], "fsync"))
                return usage();
            do_sync = 1;
        }
        if (parse_flags(argv[3], &fl) < 0)
            return usage();
        if (strcmp(argv[4], "-")) {
            char *end;
            off = strtoll(argv[4], &end, 10);
            if (!*argv[4] || *end || off < 0)
                return usage();
        }
        if (data[0] == '@') {
            char *end;
            long n = strtol(data + 1, &end, 10);
            if (!data[1] || *end || n <= 0 || (size_t)n > sizeof buf)
                return usage();
            memset(buf, 'x', (size_t)n);
            data = buf;
            len = (size_t)n;
        } else {
            len = strlen(data);
        }
        if (len == 0)
            return usage(); /* a zero-length write proves nothing */
        fd = open(path, fl, 0666);
        {
            int e = errno;
            diag("open", fd, e, -1, -1);
            if (fd < 0)
                return fail("open", e);
        }
        w = off < 0 ? write(fd, data, len) : pwrite(fd, data, len, (off_t)off);
        we = errno;
        diag(off < 0 ? "write" : "pwrite", (long long)w, we, off, (long long)len);
        sr = fstat(fd, &st);
        se = errno;
        diag("fstat", sr, se, -1, -1);
        fr = 0;
        if (do_sync) {
            fr = fsync(fd);
            fe = errno;
            diag("fsync", fr, fe, -1, -1);
        }
        cr = close(fd);
        ce = errno;
        diag("close", cr, ce, -1, -1);
        /* RESULT: the first thing that went wrong, in call order */
        if (w < 0)
            return fail(off < 0 ? "write" : "pwrite", we);
        if ((size_t)w != len) {
            printf("RESULT v1 status=short stage=%s wrote=%zd want=%zu\n",
                   off < 0 ? "write" : "pwrite", w, len);
            return 3;
        }
        if (sr < 0)
            return fail("fstat", se);
        if (do_sync && fr < 0)
            return fail("fsync", fe);
        if (cr < 0)
            return fail("close", ce);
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
