/* SPDX-License-Identifier: MIT */
/*
 * errno_emit: test driver for the REAL emitter of tests/errno_probe.c.
 *
 *   errno_emit STAGE NAME|NUMBER
 *
 * tests/errno_probe.c is compiled into this file with its main() renamed, and
 * fail() is called exactly as errno_probe would after a failed syscall, with an
 * errno chosen by name (the platform's own constant) or number. The test in
 * tests/test_errno_oracle.sh feeds that output to the oracle, so a name that is
 * missing from the emitter's table (printed as E<number>) is caught where it
 * matters: emitter -> oracle, not a hand-written line.
 */
#define main errno_probe_main
#include "errno_probe.c"
#undef main

static const struct { int e; const char *n; } known[] = {
    {EMFILE, "EMFILE"}, {ENFILE, "ENFILE"}, {ENOMEM, "ENOMEM"},
    {EINTR, "EINTR"}, {EAGAIN, "EAGAIN"}, {ENOBUFS, "ENOBUFS"},
    {EFAULT, "EFAULT"}, {ECONNRESET, "ECONNRESET"}, {ENOENT, "ENOENT"},
    {EIO, "EIO"}, {EACCES, "EACCES"},
};

int main(int argc, char **argv)
{
    size_t i;
    char *end;
    long v;

    (void)errno_probe_main; /* keep the real probe linked and type-checked */
    if (argc != 3)
        return usage();
    for (i = 0; i < sizeof known / sizeof known[0]; i++)
        if (!strcmp(known[i].n, argv[2]))
            return fail(argv[1], known[i].e);
    v = strtol(argv[2], &end, 10);
    if (*end || v <= 0)
        return usage();
    return fail(argv[1], (int)v);
}
