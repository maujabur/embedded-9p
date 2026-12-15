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
 *                       (1..65536), "@N:C" the same filled with the single
 *                       character C (letters/digits) so that two writes can
 *                       be told apart; anything else is the literal bytes. N or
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
#include <limits.h>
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
static int diag_bad; /* a requested DIAG line could not be written */

static void diag(const char *step, long long ret, int e, long long off,
                 long long want)
{
    const char *path = getenv("E9P_PROBE_DIAG");
    FILE *f;
    char b[24];
    int bad = 0;
    if (!path || !*path)
        return;
    if (!(f = fopen(path, "a"))) {
        diag_bad = 1;
        return;
    }
    if (fprintf(f, "DIAG v1 step=%s ret=%lld errno=%s", step, ret,
                ret < 0 ? errname(e, b, sizeof b) : "-") < 0)
        bad = 1;
    if (off >= 0 && fprintf(f, " off=%lld", off) < 0)
        bad = 1;
    if (want >= 0 && fprintf(f, " want=%lld", want) < 0)
        bad = 1;
    if (fputc('\n', f) == EOF)
        bad = 1;
    if (fclose(f) != 0)
        bad = 1;
    if (bad)
        diag_bad = 1;
}

/* With E9P_PROBE_DIAG set, the file must be appendable, and empty or absent,
 * BEFORE the target is touched: an experiment that cannot be recorded cleanly
 * is not started. */
static int diag_preflight(void)
{
    const char *path = getenv("E9P_PROBE_DIAG");
    FILE *f;
    struct stat st;
    if (!path || !*path)
        return 0;
    /* a record that already has content is not ours to extend (M002-J) */
    if (stat(path, &st) == 0 && S_ISREG(st.st_mode) && st.st_size > 0)
        return -1;
    if (!(f = fopen(path, "a")))
        return -1;
    return fclose(f) == 0 ? 0 : -1;
}

/* Offset/length validation shared by every operation that takes one. */
static int parse_off(const char *s, off_t *out)
{
    char *end;
    long long v;
    off_t o;
    if (!s || !*s)
        return -1;
    errno = 0;
    v = strtoll(s, &end, 10);
    if (errno || *end || v < 0)
        return -1;
    o = (off_t)v;
    if (o < 0 || (long long)o != v)
        return -1; /* does not fit in off_t on this platform */
    *out = o;
    return 0;
}

static off_t off_max(void)
{
    return (off_t)(((unsigned long long)1 << (sizeof(off_t) * 8 - 1)) - 1);
}

static int parse_len(const char *s, size_t cap, size_t *out)
{
    char *end;
    unsigned long v;
    if (!s || !*s)
        return -1;
    errno = 0;
    v = strtoul(s, &end, 10);
    if (errno || *end || s[0] == '-' || v > cap)
        return -1;
    *out = (size_t)v;
    return 0;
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

static int run(int argc, char **argv)
{
    const char *op = argc > 2 ? argv[1] : NULL, *path = argc > 2 ? argv[2] : NULL;
    int fd;

    if (!op)
        return usage();
    if ((!strcmp(op, "open") || !strcmp(op, "pwrite") || !strcmp(op, "wseq")) &&
        diag_preflight() < 0) {
        fputs("errno_probe: E9P_PROBE_DIAG cannot be appended to or already has content; nothing attempted\n", stderr);
        return 2;
    }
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
        off_t off;
        size_t len;
        ssize_t w;
        int cr, ce;
        if (parse_off(argv[3], &off) < 0 || parse_len(argv[4], sizeof buf, &len) < 0 ||
            off > off_max() - (off_t)len)
            return usage();
        memset(buf, 'x', sizeof buf);
        fd = open(path, O_WRONLY);
        {
            int e = errno;
            diag("open", fd, e, -1, -1);
            if (fd < 0)
                return fail("open", e);
        }
        w = pwrite(fd, buf, len, off);
        {
            int e = errno;
            diag("pwrite", (long long)w, e, (long long)off, (long long)len);
            cr = close(fd);
            ce = errno;
            diag("close", cr, ce, -1, -1);
            if (w < 0)
                return fail("pwrite", e);
        }
        if ((size_t)w != len) {
            printf("RESULT v1 status=short stage=pwrite wrote=%zd want=%zu\n",
                   w, len);
            return 3;
        }
        if (cr < 0) /* an isolated close error is a failure, not a success */
            return fail("close", ce);
    } else if (!strcmp(op, "wseq") && (argc == 6 || argc == 7)) {
        /* one write, then everything that could report a deferred error */
        static char buf[65536];
        const char *data = argv[5];
        size_t len;
        int fl, do_sync = 0, we = 0, cr, ce, fr, fe = 0, sr, se;
        off_t off = -1;
        ssize_t w;
        struct stat st;
        if (argc == 7) {
            if (strcmp(argv[6], "fsync"))
                return usage();
            do_sync = 1;
        }
        if (parse_flags(argv[3], &fl) < 0)
            return usage();
        if (strcmp(argv[4], "-") && parse_off(argv[4], &off) < 0)
            return usage();
        if (data[0] == '@') {
            size_t n;
            char fill = 'x';
            char num[16];
            const char *colon = (strchr)(data + 1, ':');
            size_t nl = colon ? (size_t)(colon - (data + 1)) : strlen(data + 1);
            if (nl == 0 || nl >= sizeof num)
                return usage();
            memcpy(num, data + 1, nl);
            num[nl] = 0;
            if (parse_len(num, sizeof buf, &n) < 0 || n == 0)
                return usage();
            if (colon) {
                if (strlen(colon) != 2 || !((colon[1] >= 'A' && colon[1] <= 'Z') ||
                                             (colon[1] >= 'a' && colon[1] <= 'z') ||
                                             (colon[1] >= '0' && colon[1] <= '9')))
                    return usage();
                fill = colon[1];
            }
            memset(buf, fill, n);
            data = buf;
            len = n;
        } else {
            len = strlen(data);
        }
        if (len == 0)
            return usage(); /* a zero-length write proves nothing */
        if (off >= 0 && off > off_max() - (off_t)len)
            return usage(); /* offset + length does not fit in off_t */
        fd = open(path, fl, 0666);
        {
            int e = errno;
            diag("open", fd, e, -1, -1);
            if (fd < 0)
                return fail("open", e);
        }
        w = off < 0 ? write(fd, data, len) : pwrite(fd, data, len, (off_t)off);
        we = errno;
        diag(off < 0 ? "write" : "pwrite", (long long)w, we, (long long)off, (long long)len);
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
        off_t len;
        if (parse_off(argv[3], &len) < 0)
            return usage();
        if (truncate(path, len) < 0)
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

int main(int argc, char **argv)
{
    int rc = run(argc, argv);
    if (diag_bad) {
        fputs("errno_probe: a DIAG line could not be written; the record is incomplete\n", stderr);
        return 4;
    }
    return rc;
}
