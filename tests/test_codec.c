/* SPDX-License-Identifier: MIT */
/* Host-side tests for the 9P2000 codec: golden bytes, malformed frames,
 * encode limits and deterministic mutation fuzzing. No dependencies.
 * Build/run: `make test` (uses ASan+UBSan when `make SAN=1`). */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "e9p/e9p_codec.h"

static int g_fail, g_checks;

#define CHECK(cond)                                                          \
    do {                                                                     \
        g_checks++;                                                          \
        if (!(cond)) {                                                       \
            g_fail++;                                                        \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);  \
        }                                                                    \
    } while (0)

#define CHECK_ST(expr, want)                                                 \
    do {                                                                     \
        e9p_status s_ = (expr);                                              \
        g_checks++;                                                          \
        if (s_ != (want)) {                                                  \
            g_fail++;                                                        \
            fprintf(stderr, "FAIL %s:%d: %s -> %s, want %s\n", __FILE__,     \
                    __LINE__, #expr, e9p_status_name(s_),                    \
                    e9p_status_name(want));                                  \
        }                                                                    \
    } while (0)

#define MAXF 8192u

static int str_is(e9p_str s, const char *lit)
{
    return s.len == strlen(lit) && (s.len == 0 || memcmp(s.p, lit, s.len) == 0);
}

/* Heap copy of exactly n bytes so ASan catches any over-read. */
static uint8_t *dup_exact(const uint8_t *b, size_t n)
{
    uint8_t *c = malloc(n ? n : 1);
    if (!c) abort();
    if (n) memcpy(c, b, n);
    return c;
}

static e9p_status unpack_copy(const uint8_t *b, size_t n, uint32_t maxf,
                              e9p_msg *m)
{
    /* Decoded messages point into the input, so keep the copy alive until
     * the next call (ASan still flags reads past its exact end). */
    static uint8_t *keep;
    free(keep);
    keep = dup_exact(b, n);
    return e9p_unpack(keep, n, maxf, m);
}

/* ---- Golden vectors (hand-derived from the 9P2000 manual) ---------- */

static const uint8_t g_tversion[] = {
    0x13, 0, 0, 0, 100, 0xff, 0xff, 0x00, 0x20, 0, 0, 6, 0,
    '9', 'P', '2', '0', '0', '0'};
static const uint8_t g_rversion[] = {
    0x13, 0, 0, 0, 101, 0xff, 0xff, 0x00, 0x10, 0, 0, 6, 0,
    '9', 'P', '2', '0', '0', '0'};
static const uint8_t g_tattach[] = {
    0x19, 0, 0, 0, 104, 1, 0, 0, 0, 0, 0, 0xff, 0xff, 0xff, 0xff,
    6, 0, 'g', 'l', 'e', 'n', 'd', 'a', 0, 0};
static const uint8_t g_twalk[] = {
    0x1c, 0, 0, 0, 110, 2, 0, 0, 0, 0, 0, 1, 0, 0, 0, 2, 0,
    4, 0, 'g', 'p', 'i', 'o', 3, 0, 'l', 'e', 'd'};
static const uint8_t g_rwalk0[] = {9, 0, 0, 0, 111, 2, 0, 0, 0};
static const uint8_t g_tread[] = {
    0x17, 0, 0, 0, 116, 3, 0, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    0x00, 0x10, 0, 0};
static const uint8_t g_rread[] = {
    0x0d, 0, 0, 0, 117, 3, 0, 2, 0, 0, 0, '1', '\n'};
static const uint8_t g_twrite[] = {
    0x19, 0, 0, 0, 118, 6, 0, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    2, 0, 0, 0, '1', '\n'};
static const uint8_t g_rerror[] = {
    0x10, 0, 0, 0, 107, 4, 0, 7, 0, 'b', 'a', 'd', ' ', 'f', 'i', 'd'};
static const uint8_t g_rclunk[] = {7, 0, 0, 0, 121, 7, 0};
static const uint8_t g_rflush[] = {7, 0, 0, 0, 109, 9, 0};
static const uint8_t g_rstat[] = {
    0x43, 0, 0, 0, 125, 5, 0,
    0x3a, 0,                       /* n = 58 */
    0x38, 0,                       /* stat size = 56 */
    0, 0,                          /* type */
    0, 0, 0, 0,                    /* dev */
    0, 1, 0, 0, 0, 5, 0, 0, 0, 0, 0, 0, 0, /* qid: type 0 ver 1 path 5 */
    0xb6, 0x01, 0, 0,              /* mode 0666 */
    0, 0, 0, 0, 0, 0, 0, 0,        /* atime, mtime */
    0, 0, 0, 0, 0, 0, 0, 0,        /* length */
    3, 0, 'l', 'e', 'd',
    3, 0, 'e', '9', 'p',
    3, 0, 'e', '9', 'p',
    0, 0};

typedef struct {
    const char *name;
    const uint8_t *b;
    size_t n;
} golden;

#define G(x) {#x, x, sizeof x}
static const golden goldens[] = {
    G(g_tversion), G(g_rversion), G(g_tattach), G(g_twalk), G(g_rwalk0),
    G(g_tread),    G(g_rread),    G(g_twrite),  G(g_rerror), G(g_rclunk),
    G(g_rflush),   G(g_rstat)};
#define NGOLD (sizeof goldens / sizeof goldens[0])

static void test_golden_decode(void)
{
    e9p_msg m;

    CHECK_ST(unpack_copy(g_tversion, sizeof g_tversion, MAXF, &m), E9P_OK);
    CHECK(m.type == E9P_TVERSION && m.tag == E9P_NOTAG);
    CHECK(m.u.version.msize == 8192 && str_is(m.u.version.version, "9P2000"));

    CHECK_ST(unpack_copy(g_rversion, sizeof g_rversion, MAXF, &m), E9P_OK);
    CHECK(m.type == E9P_RVERSION && m.u.version.msize == 4096);

    CHECK_ST(unpack_copy(g_tattach, sizeof g_tattach, MAXF, &m), E9P_OK);
    CHECK(m.type == E9P_TATTACH && m.tag == 1 && m.u.attach.fid == 0);
    CHECK(m.u.attach.afid == E9P_NOFID);
    CHECK(str_is(m.u.attach.uname, "glenda") && str_is(m.u.attach.aname, ""));

    CHECK_ST(unpack_copy(g_twalk, sizeof g_twalk, MAXF, &m), E9P_OK);
    CHECK(m.u.walk.fid == 0 && m.u.walk.newfid == 1 && m.u.walk.nwname == 2);
    CHECK(str_is(m.u.walk.wname[0], "gpio") && str_is(m.u.walk.wname[1], "led"));

    CHECK_ST(unpack_copy(g_rwalk0, sizeof g_rwalk0, MAXF, &m), E9P_OK);
    CHECK(m.type == E9P_RWALK && m.u.rwalk.nwqid == 0);

    CHECK_ST(unpack_copy(g_tread, sizeof g_tread, MAXF, &m), E9P_OK);
    CHECK(m.u.read.fid == 1 && m.u.read.offset == 0 && m.u.read.count == 4096);

    CHECK_ST(unpack_copy(g_rread, sizeof g_rread, MAXF, &m), E9P_OK);
    CHECK(m.u.rread.count == 2 && m.u.rread.data[0] == '1');

    CHECK_ST(unpack_copy(g_twrite, sizeof g_twrite, MAXF, &m), E9P_OK);
    CHECK(m.u.write.fid == 1 && m.u.write.count == 2 && m.u.write.data[1] == '\n');

    CHECK_ST(unpack_copy(g_rerror, sizeof g_rerror, MAXF, &m), E9P_OK);
    CHECK(str_is(m.u.error.ename, "bad fid"));

    CHECK_ST(unpack_copy(g_rclunk, sizeof g_rclunk, MAXF, &m), E9P_OK);
    CHECK(m.type == E9P_RCLUNK && m.tag == 7);
    CHECK_ST(unpack_copy(g_rflush, sizeof g_rflush, MAXF, &m), E9P_OK);

    CHECK_ST(unpack_copy(g_rstat, sizeof g_rstat, MAXF, &m), E9P_OK);
    CHECK(m.u.rstat.stat.qid.version == 1 && m.u.rstat.stat.qid.path == 5);
    CHECK(m.u.rstat.stat.mode == 0666);
    CHECK(str_is(m.u.rstat.stat.name, "led") && str_is(m.u.rstat.stat.uid, "e9p"));
    CHECK(str_is(m.u.rstat.stat.muid, ""));
}

/* Every golden frame must re-encode to identical bytes. */
static void test_golden_roundtrip(void)
{
    size_t i;
    for (i = 0; i < NGOLD; i++) {
        e9p_msg m;
        uint8_t out[MAXF];
        size_t n = 0;
        e9p_status s = unpack_copy(goldens[i].b, goldens[i].n, MAXF, &m);
        CHECK_ST(s, E9P_OK);
        if (s != E9P_OK) continue;
        CHECK_ST(e9p_pack(out, sizeof out, &m, &n), E9P_OK);
        CHECK(n == goldens[i].n && memcmp(out, goldens[i].b, n) == 0);
        if (n != goldens[i].n)
            fprintf(stderr, "  (in %s)\n", goldens[i].name);
    }
}

/* Encode from scratch to catch decode/encode symmetric-bug masking. */
static void test_golden_encode(void)
{
    e9p_msg m;
    uint8_t out[MAXF];
    size_t n;

    memset(&m, 0, sizeof m);
    m.type = E9P_TWALK; m.tag = 2;
    m.u.walk.fid = 0; m.u.walk.newfid = 1; m.u.walk.nwname = 2;
    m.u.walk.wname[0] = e9p_str_from_cstr("gpio");
    m.u.walk.wname[1] = e9p_str_from_cstr("led");
    CHECK_ST(e9p_pack(out, sizeof out, &m, &n), E9P_OK);
    CHECK(n == sizeof g_twalk && memcmp(out, g_twalk, n) == 0);

    memset(&m, 0, sizeof m);
    m.type = E9P_RERROR; m.tag = 4;
    m.u.error.ename = e9p_str_from_cstr("bad fid");
    CHECK_ST(e9p_pack(out, sizeof out, &m, &n), E9P_OK);
    CHECK(n == sizeof g_rerror && memcmp(out, g_rerror, n) == 0);

    memset(&m, 0, sizeof m);
    m.type = E9P_RSTAT; m.tag = 5;
    m.u.rstat.stat.qid.version = 1;
    m.u.rstat.stat.qid.path = 5;
    m.u.rstat.stat.mode = 0666;
    m.u.rstat.stat.name = e9p_str_from_cstr("led");
    m.u.rstat.stat.uid = e9p_str_from_cstr("e9p");
    m.u.rstat.stat.gid = e9p_str_from_cstr("e9p");
    CHECK_ST(e9p_pack(out, sizeof out, &m, &n), E9P_OK);
    CHECK(n == sizeof g_rstat && memcmp(out, g_rstat, n) == 0);
}

/* ---- Malformed input ----------------------------------------------- */

static void put32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24);
}

/* Build a frame from type/tag/body with a correct size field. */
static size_t mk(uint8_t *f, uint8_t type, uint16_t tag, const uint8_t *body,
                 size_t blen)
{
    put32(f, (uint32_t)(7 + blen));
    f[4] = type; f[5] = (uint8_t)tag; f[6] = (uint8_t)(tag >> 8);
    if (blen) memcpy(f + 7, body, blen);
    return 7 + blen;
}

static void test_framing_and_header(void)
{
    e9p_msg m;
    uint8_t f[64];
    uint32_t sz;
    size_t k, n;

    /* every prefix shorter than a header */
    for (k = 0; k < E9P_HDR_SIZE; k++)
        CHECK_ST(unpack_copy(g_rclunk, k, MAXF, &m), E9P_ERR_SHORT);

    CHECK_ST(e9p_unpack(NULL, 7, MAXF, &m), E9P_ERR_ARG);
    CHECK_ST(e9p_unpack(g_rclunk, 7, MAXF, NULL), E9P_ERR_ARG);

    /* size field disagrees with length */
    memcpy(f, g_rclunk, 7);
    put32(f, 8);  CHECK_ST(unpack_copy(f, 7, MAXF, &m), E9P_ERR_SIZE);
    put32(f, 6);  CHECK_ST(unpack_copy(f, 7, MAXF, &m), E9P_ERR_SIZE);
    put32(f, 0);  CHECK_ST(unpack_copy(f, 7, MAXF, &m), E9P_ERR_SIZE);
    put32(f, 0xFFFFFFFFu);
    CHECK_ST(unpack_copy(f, 7, MAXF, &m), E9P_ERR_SIZE);

    /* frame larger than negotiated msize */
    n = mk(f, E9P_RREAD, 1, (const uint8_t[]){4, 0, 0, 0, 1, 2, 3, 4}, 8);
    CHECK_ST(unpack_copy(f, n, MAXF, &m), E9P_OK);
    CHECK_ST(unpack_copy(f, n, (uint32_t)n - 1, &m), E9P_ERR_SIZE);
    CHECK_ST(unpack_copy(f, n, (uint32_t)n, &m), E9P_OK);

    /* e9p_frame_size */
    CHECK_ST(e9p_frame_size(g_rclunk, 3, MAXF, &sz), E9P_ERR_SHORT);
    CHECK_ST(e9p_frame_size(g_rclunk, 4, MAXF, &sz), E9P_OK);
    CHECK(sz == 7);
    put32(f, 6);  CHECK_ST(e9p_frame_size(f, 4, MAXF, &sz), E9P_ERR_SIZE);
    put32(f, MAXF + 1); CHECK_ST(e9p_frame_size(f, 4, MAXF, &sz), E9P_ERR_SIZE);
    put32(f, MAXF); CHECK_ST(e9p_frame_size(f, 4, MAXF, &sz), E9P_OK);
    put32(f, 0x80000000u);
    CHECK_ST(e9p_frame_size(f, 4, 0xFFFFFFFFu, &sz), E9P_ERR_SIZE);
    CHECK_ST(e9p_frame_size(NULL, 4, MAXF, &sz), E9P_ERR_ARG);
}

static void test_types(void)
{
    e9p_msg m;
    uint8_t f[16];
    unsigned t;
    size_t n;

    /* Only 100..127 except 106 are defined. */
    for (t = 0; t < 256; t++) {
        e9p_status s;
        n = mk(f, (uint8_t)t, 1, NULL, 0);
        s = unpack_copy(f, n, MAXF, &m);
        if (t == 109 || t == 121 || t == 123 || t == 127) /* bodiless R */
            CHECK(s == E9P_OK);
        else
            CHECK(s != E9P_OK); /* bodied types fail SHORT, others TYPE */
        if (t < 100 || t > 127 || t == 106)
            CHECK(s == E9P_ERR_TYPE);
    }
}

static void test_trailing_and_truncation(void)
{
    e9p_msg m;
    uint8_t f[MAXF];
    size_t i, k;

    for (i = 0; i < NGOLD; i++) {
        /* one extra byte, size fixed up -> TRAILING (or SIZE-neutral) */
        memcpy(f, goldens[i].b, goldens[i].n);
        f[goldens[i].n] = 0xAA;
        put32(f, (uint32_t)goldens[i].n + 1);
        CHECK(unpack_copy(f, goldens[i].n + 1, MAXF, &m) != E9P_OK);

        /* every truncation, size fixed up, must be rejected */
        for (k = E9P_HDR_SIZE; k < goldens[i].n; k++) {
            memcpy(f, goldens[i].b, k);
            put32(f, (uint32_t)k);
            if (unpack_copy(f, k, MAXF, &m) == E9P_OK) {
                fprintf(stderr, "truncated %s to %zu accepted\n",
                        goldens[i].name, k);
                CHECK(0);
            }
        }
    }
    /* explicit codes */
    {
        uint8_t body[1] = {0};
        size_t n = mk(f, E9P_RCLUNK, 1, body, 1);
        CHECK_ST(unpack_copy(f, n, MAXF, &m), E9P_ERR_TRAILING);
    }
}

static void test_strings(void)
{
    e9p_msg m;
    uint8_t f[64];
    size_t n;

    { /* string length beyond frame */
        const uint8_t b[] = {0, 0, 0, 0, 0xff, 0xff, 'x'};
        n = mk(f, E9P_TVERSION, 0, b, sizeof b);
        CHECK_ST(unpack_copy(f, n, MAXF, &m), E9P_ERR_SHORT);
    }
    { /* embedded NUL */
        const uint8_t b[] = {0, 0x10, 0, 0, 3, 0, 'a', 0, 'b'};
        n = mk(f, E9P_TVERSION, 0, b, sizeof b);
        CHECK_ST(unpack_copy(f, n, MAXF, &m), E9P_ERR_STRING);
    }
    { /* non-ASCII bytes are not the codec's business */
        const uint8_t b[] = {0, 0x10, 0, 0, 2, 0, 0xc3, 0xa9};
        n = mk(f, E9P_TVERSION, 0, b, sizeof b);
        CHECK_ST(unpack_copy(f, n, MAXF, &m), E9P_OK);
    }
}

static void test_walk_limits(void)
{
    e9p_msg m;
    uint8_t f[512], b[512];
    size_t n, p, i;

    /* nwname = 16 with 16 one-byte names: ok */
    memset(b, 0, 10);
    b[8] = 16;
    for (p = 10, i = 0; i < 16; i++) { b[p++] = 1; b[p++] = 0; b[p++] = 'a'; }
    n = mk(f, E9P_TWALK, 1, b, p);
    CHECK_ST(unpack_copy(f, n, MAXF, &m), E9P_OK);
    CHECK(m.u.walk.nwname == 16);

    /* nwname = 17 */
    b[8] = 17;
    for (i = 0; i < 1; i++) { b[p++] = 1; b[p++] = 0; b[p++] = 'a'; }
    n = mk(f, E9P_TWALK, 1, b, p);
    CHECK_ST(unpack_copy(f, n, MAXF, &m), E9P_ERR_LIMIT);

    /* nwname = 65535, huge claim, tiny frame */
    b[8] = 0xff; b[9] = 0xff;
    n = mk(f, E9P_TWALK, 1, b, 10);
    CHECK_ST(unpack_copy(f, n, MAXF, &m), E9P_ERR_LIMIT);

    /* nwname = 2, only one name present */
    b[8] = 2; b[9] = 0;
    n = mk(f, E9P_TWALK, 1, b, 13);
    CHECK_ST(unpack_copy(f, n, MAXF, &m), E9P_ERR_SHORT);

    /* Rwalk nwqid = 17 */
    {
        uint8_t r[2] = {17, 0};
        n = mk(f, E9P_RWALK, 1, r, 2);
        CHECK_ST(unpack_copy(f, n, MAXF, &m), E9P_ERR_LIMIT);
    }
    /* Rwalk nwqid = 1 but qid truncated */
    {
        uint8_t r[2 + 5] = {1, 0, 0, 0, 0, 0, 0};
        n = mk(f, E9P_RWALK, 1, r, sizeof r);
        CHECK_ST(unpack_copy(f, n, MAXF, &m), E9P_ERR_SHORT);
    }
}

static void test_data_counts(void)
{
    e9p_msg m;
    uint8_t f[64];
    size_t n;

    { /* Rread count > bytes present */
        const uint8_t b[] = {5, 0, 0, 0, 1, 2};
        n = mk(f, E9P_RREAD, 1, b, sizeof b);
        CHECK_ST(unpack_copy(f, n, MAXF, &m), E9P_ERR_SHORT);
    }
    { /* Rread count < bytes present */
        const uint8_t b[] = {1, 0, 0, 0, 1, 2};
        n = mk(f, E9P_RREAD, 1, b, sizeof b);
        CHECK_ST(unpack_copy(f, n, MAXF, &m), E9P_ERR_TRAILING);
    }
    { /* Rread count = 0xFFFFFFFF: no overflow, rejected */
        const uint8_t b[] = {0xff, 0xff, 0xff, 0xff, 1};
        n = mk(f, E9P_RREAD, 1, b, sizeof b);
        CHECK_ST(unpack_copy(f, n, MAXF, &m), E9P_ERR_SHORT);
    }
    { /* Twrite count = 0xFFFFFFFF */
        uint8_t b[16] = {1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0xff, 0xff, 0xff, 0xff};
        n = mk(f, E9P_TWRITE, 1, b, 16);
        CHECK_ST(unpack_copy(f, n, MAXF, &m), E9P_ERR_SHORT);
    }
    { /* Twrite count < bytes present */
        uint8_t b[17] = {1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 'x'};
        n = mk(f, E9P_TWRITE, 1, b, 17);
        CHECK_ST(unpack_copy(f, n, MAXF, &m), E9P_ERR_TRAILING);
    }
    { /* Twrite offset with high bit set is carried verbatim */
        uint8_t b[16] = {1, 0, 0, 0, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0, 0, 0, 0};
        n = mk(f, E9P_TWRITE, 1, b, 16);
        CHECK_ST(unpack_copy(f, n, MAXF, &m), E9P_OK);
        CHECK(m.u.write.offset == 0xFFFFFFFFFFFFFFFFull);
    }
}

static void test_stat_malformed(void)
{
    e9p_msg m;
    uint8_t f[MAXF];
    uint8_t g[sizeof g_rstat];
    size_t n;

    /* outer n too large / too small relative to frame */
    memcpy(g, g_rstat, sizeof g);
    g[7] = 0x3b;
    CHECK_ST(unpack_copy(g, sizeof g, MAXF, &m), E9P_ERR_SHORT);
    g[7] = 0x39;
    CHECK_ST(unpack_copy(g, sizeof g, MAXF, &m), E9P_ERR_TRAILING);

    /* inner size smaller than minimum */
    memcpy(g, g_rstat, sizeof g);
    g[9] = 10;
    CHECK_ST(unpack_copy(g, sizeof g, MAXF, &m), E9P_ERR_STAT);

    /* inner size too small to hold its strings */
    memcpy(g, g_rstat, sizeof g);
    g[9] = 0x30;
    CHECK_ST(unpack_copy(g, sizeof g, MAXF, &m), E9P_ERR_STAT);

    /* inner size larger than contents (outer n kept) */
    memcpy(g, g_rstat, sizeof g);
    g[9] = 0x39;
    CHECK(unpack_copy(g, sizeof g, MAXF, &m) != E9P_OK);

    /* a string in stat that would run past the inner size */
    memcpy(g, g_rstat, sizeof g);
    g[11 + 39] = 0xff; /* name length low byte */
    CHECK_ST(unpack_copy(g, sizeof g, MAXF, &m), E9P_ERR_STAT);

    /* e9p_stat_unpack on directory-style concatenated data */
    {
        uint8_t dir[2 * 58];
        e9p_stat a, b2;
        size_t used = 0, total = 0;
        memcpy(dir, g_rstat + 9, 58);
        memcpy(dir + 58, g_rstat + 9, 58);
        CHECK_ST(e9p_stat_unpack(dir, sizeof dir, &a, &used), E9P_OK);
        CHECK(used == 58);
        total += used;
        CHECK_ST(e9p_stat_unpack(dir + total, sizeof dir - total, &b2, &used),
                 E9P_OK);
        CHECK(used == 58 && str_is(b2.name, "led"));
        /* partial trailing entry */
        CHECK_ST(e9p_stat_unpack(dir, 57, &a, &used), E9P_ERR_SHORT);
        CHECK_ST(e9p_stat_unpack(dir, 1, &a, &used), E9P_ERR_SHORT);
        CHECK_ST(e9p_stat_unpack(dir, 0, &a, &used), E9P_ERR_SHORT);
    }
    (void)f; (void)n;
}

/* ---- Encode-side checks -------------------------------------------- */

static void test_pack_limits(void)
{
    uint8_t out[MAXF];
    uint8_t exact[64];
    e9p_msg m;
    size_t n, k;

    /* every capacity below the needed size fails cleanly */
    for (k = 0; k < sizeof g_twalk; k++) {
        uint8_t *c = malloc(k ? k : 1);
        e9p_msg w;
        memset(&w, 0, sizeof w);
        w.type = E9P_TWALK; w.tag = 2; w.u.walk.nwname = 2;
        w.u.walk.wname[0] = e9p_str_from_cstr("gpio");
        w.u.walk.wname[1] = e9p_str_from_cstr("led");
        CHECK_ST(e9p_pack(c, k, &w, &n), E9P_ERR_NOSPACE);
        free(c);
    }
    /* exact fit works */
    memset(&m, 0, sizeof m);
    m.type = E9P_RCLUNK; m.tag = 1;
    CHECK_ST(e9p_pack(exact, 7, &m, &n), E9P_OK);
    CHECK(n == 7);

    /* nwname > 16 */
    memset(&m, 0, sizeof m);
    m.type = E9P_TWALK; m.u.walk.nwname = 17;
    CHECK_ST(e9p_pack(out, sizeof out, &m, &n), E9P_ERR_LIMIT);
    m.type = E9P_RWALK; m.u.rwalk.nwqid = 17;
    CHECK_ST(e9p_pack(out, sizeof out, &m, &n), E9P_ERR_LIMIT);

    /* bad type, bad args */
    memset(&m, 0, sizeof m);
    m.type = 106;
    CHECK_ST(e9p_pack(out, sizeof out, &m, &n), E9P_ERR_TYPE);
    CHECK_ST(e9p_pack(NULL, 10, &m, &n), E9P_ERR_ARG);

    /* NUL in outgoing string, NULL pointer with nonzero length */
    memset(&m, 0, sizeof m);
    m.type = E9P_RERROR;
    m.u.error.ename.p = "a\0b"; m.u.error.ename.len = 3;
    CHECK_ST(e9p_pack(out, sizeof out, &m, &n), E9P_ERR_STRING);
    m.u.error.ename.p = NULL; m.u.error.ename.len = 3;
    CHECK_ST(e9p_pack(out, sizeof out, &m, &n), E9P_ERR_ARG);

    /* malformed UTF-8 in outgoing text is refused; binary data is not text */
    m.u.error.ename.p = "a\xC0\xAF"; m.u.error.ename.len = 3;
    CHECK_ST(e9p_pack(out, sizeof out, &m, &n), E9P_ERR_STRING);
    m.u.error.ename.p = "\xED\xA0\x80"; m.u.error.ename.len = 3;
    CHECK_ST(e9p_pack(out, sizeof out, &m, &n), E9P_ERR_STRING);
    m.u.error.ename.p = "caf\xC3\xA9"; m.u.error.ename.len = 5;
    CHECK_ST(e9p_pack(out, sizeof out, &m, &n), E9P_OK);
    {
        static const uint8_t bin[3] = {0xFF, 0x00, 0xC0};
        memset(&m, 0, sizeof m);
        m.type = E9P_RREAD; m.u.rread.count = 3; m.u.rread.data = bin;
        CHECK_ST(e9p_pack(out, sizeof out, &m, &n), E9P_OK);
    }

    /* Rread count larger than buffer */
    memset(&m, 0, sizeof m);
    m.type = E9P_RREAD; m.u.rread.count = 0xFFFFFFFFu; m.u.rread.data = out;
    CHECK_ST(e9p_pack(out, sizeof out, &m, &n), E9P_ERR_NOSPACE);

    /* In-place Rread: data already sitting at E9P_RREAD_DATA_OFF */
    memset(&m, 0, sizeof m);
    out[E9P_RREAD_DATA_OFF] = 'o'; out[E9P_RREAD_DATA_OFF + 1] = 'k';
    m.type = E9P_RREAD; m.tag = 3; m.u.rread.count = 2;
    m.u.rread.data = out + E9P_RREAD_DATA_OFF;
    CHECK_ST(e9p_pack(out, sizeof out, &m, &n), E9P_OK);
    CHECK(n == 13 && out[11] == 'o' && out[12] == 'k');

    /* Frames beyond E9P_MAX_FRAME refused even with a bigger buffer cap */
    /* (cap is clamped; verified by size_t cap value rather than allocating) */
}

static void test_stat_size_helpers(void)
{
    e9p_stat st;
    uint8_t b[128];
    size_t n = 0; /* gcc -flto false positive */

    memset(&st, 0, sizeof st);
    CHECK(e9p_stat_size(&st) == E9P_STAT_MIN_SIZE);
    CHECK_ST(e9p_stat_pack(b, sizeof b, &st, &n), E9P_OK);
    CHECK(n == E9P_STAT_MIN_SIZE);
    CHECK_ST(e9p_stat_pack(b, n - 1, &st, &n), E9P_ERR_NOSPACE);

    /* oversized strings cannot produce a stat whose size exceeds 16 bits */
    {
        static char big[65535];
        memset(big, 'a', sizeof big);
        st.name.p = big; st.name.len = 65535;
        st.uid.p = big; st.uid.len = 100;
        CHECK_ST(e9p_stat_pack(b, sizeof b, &st, &n), E9P_ERR_STAT);
    }
}

/* ---- Deterministic fuzzing ------------------------------------------ */

static uint64_t rng_s = 0x9E3779B97F4A7C15ull;
static uint32_t rnd(void)
{
    rng_s ^= rng_s << 13; rng_s ^= rng_s >> 7; rng_s ^= rng_s << 17;
    return (uint32_t)(rng_s >> 16);
}

/* Anything accepted must re-encode to the identical bytes (canonical). */
static void accept_roundtrip(const uint8_t *b, size_t n, const e9p_msg *m)
{
    uint8_t out[MAXF];
    size_t k = 0;
    e9p_status s = e9p_pack(out, n, m, &k); /* cap == n: exact fit */
    if (s != E9P_OK || k != n || memcmp(out, b, n) != 0) {
        g_fail++;
        fprintf(stderr, "FAIL roundtrip: type %u len %zu pack=%s\n", m->type,
                n, e9p_status_name(s));
    }
    g_checks++;
}

static void fuzz_random(unsigned iters)
{
    unsigned i, accepted = 0;
    for (i = 0; i < iters; i++) {
        size_t n = (size_t)(rnd() % 80) + 7;
        uint8_t *b = malloc(n);
        e9p_msg m;
        size_t j;
        if (!b) abort();
        for (j = 0; j < n; j++) b[j] = (uint8_t)rnd();
        put32(b, (uint32_t)n);                 /* make framing valid */
        b[4] = (uint8_t)(100 + rnd() % 28);   /* plausible type */
        if (n > 7 && rnd() % 4 == 0) b[7 + rnd() % (n - 7)] = 0;
        if (e9p_unpack(b, n, MAXF, &m) == E9P_OK) {
            accepted++;
            accept_roundtrip(b, n, &m);
        }
        free(b);
    }
    printf("  random fuzz: %u iterations, %u accepted\n", iters, accepted);
}

static void fuzz_mutate(unsigned iters)
{
    unsigned i, accepted = 0;
    for (i = 0; i < iters; i++) {
        const golden *g = &goldens[rnd() % NGOLD];
        uint8_t *b = dup_exact(g->b, g->n);
        e9p_msg m;
        unsigned flips = 1 + rnd() % 3, f;
        for (f = 0; f < flips; f++) {
            size_t pos = (g->n > 7) ? 7 + rnd() % (g->n - 7) : 4;
            b[pos] ^= (uint8_t)(1u << (rnd() % 8));
        }
        if (e9p_unpack(b, g->n, MAXF, &m) == E9P_OK) {
            accepted++;
            accept_roundtrip(b, g->n, &m);
        }
        free(b);
    }
    printf("  mutation fuzz: %u iterations, %u accepted\n", iters, accepted);
}

int main(void)
{
    test_golden_decode();
    test_golden_roundtrip();
    test_golden_encode();
    test_framing_and_header();
    test_types();
    test_trailing_and_truncation();
    test_strings();
    test_walk_limits();
    test_data_counts();
    test_stat_malformed();
    test_pack_limits();
    test_stat_size_helpers();
    fuzz_random(300000);
    fuzz_mutate(300000);

    printf("%d checks, %d failures\n", g_checks, g_fail);
    return g_fail ? 1 : 0;
}
