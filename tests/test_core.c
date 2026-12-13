/* SPDX-License-Identifier: MIT */
/* Host tests for the 9P2000 session core: semantics of every supported
 * message, FID lifecycle, failure atomicity, malformed input and a
 * deterministic random-session fuzzer that checks invariants after every
 * request. Build/run: `make test SAN=1`. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "e9p/e9p.h"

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

#define MSIZE 4096u

/* ---- Test provider --------------------------------------------------- */
/*  0 /
 *  1   version   0444
 *  2   status    0444
 *  3   gpio/     0555
 *  4     led     0666   "0\n" / "1\n"
 *  5     button  0444
 *  6   secret    0600   (no "other" access)
 *  7   big       0444   (fills whatever count it is asked for)
 *  8   wo        0222   write-only sink
 *  9   fail      0666   provider returns a configurable code
 * 10   closed/   0700   directory with no "other" search permission
 * 11     inner   0444
 */
enum { N_ROOT, N_VERSION, N_STATUS, N_GPIO, N_LED, N_BUTTON, N_SECRET, N_BIG,
       N_WO, N_FAIL, N_CLOSED, N_INNER, N_COUNT };

static const e9p_node tree[N_COUNT] = {
    {"", E9P_DMDIR | 0555, 0, 0},
    {"version", 0444, N_ROOT, 11},
    {"status", 0444, N_ROOT, 12},
    {"gpio", E9P_DMDIR | 0555, N_ROOT, 13},
    {"led", 0666, N_GPIO, 14},
    {"button", 0444, N_GPIO, 15},
    {"secret", 0600, N_ROOT, 16},
    {"big", 0444, N_ROOT, 17},
    {"wo", 0222, N_ROOT, 18},
    {"fail", 0666, N_ROOT, 19},
    {"closed", E9P_DMDIR | 0700, N_ROOT, 20},
    {"inner", 0444, N_CLOSED, 21},
};

typedef struct {
    int led;
    int opens, clunks;
    uint32_t last_count;
    uint64_t last_off;
    int open_rc;     /* returned by open */
    int fail_rc;     /* returned by read/write of node "fail" */
    int overrun;     /* make read return count+1 */
    int reads, writes;
    uint32_t last_app_id;
    int truncs;
    uint64_t trunc_len;
    int trunc_rc;    /* returned by truncate */
    uint64_t len;    /* reported for led and status by p_length */
    int lengths;     /* p_length calls */
} pctx;

static int32_t p_read(void *c, const e9p_node *n, uint64_t off, uint8_t *buf,
                      uint32_t count)
{
    pctx *p = c;
    p->reads++;
    p->last_count = count;
    p->last_off = off;
    p->last_app_id = n->app_id;
    if (p->overrun)
        return (int32_t)count + 1;
    if (n == &tree[N_FAIL])
        return -p->fail_rc;
    if (n == &tree[N_BIG]) {
        memset(buf, 'x', count);
        return (int32_t)count;
    }
    if (n == &tree[N_LED] || n == &tree[N_BUTTON] || n == &tree[N_VERSION] ||
        n == &tree[N_STATUS]) {
        char v[3] = {n == &tree[N_LED] ? (char)('0' + p->led) : '0', '\n', 0};
        if (n == &tree[N_VERSION]) { v[0] = 'v'; }
        if (off >= 2) return 0;
        if (count > 2 - off) count = (uint32_t)(2 - off);
        memcpy(buf, v + off, count);
        return (int32_t)count;
    }
    return -E9P_E_IO;
}

static int32_t p_write(void *c, const e9p_node *n, uint64_t off,
                       const uint8_t *buf, uint32_t count)
{
    pctx *p = c;
    (void)off;
    p->writes++;
    if (n == &tree[N_FAIL])
        return -p->fail_rc;
    if (n == &tree[N_LED]) {
        if (count < 1 || (buf[0] != '0' && buf[0] != '1'))
            return -E9P_E_INVAL;
        p->led = buf[0] - '0';
        return (int32_t)count;
    }
    return (int32_t)count;
}

static int32_t p_open(void *c, const e9p_node *n, uint8_t mode)
{
    pctx *p = c;
    (void)n; (void)mode;
    if (p->open_rc < 0)
        return p->open_rc;
    p->opens++;
    return 0;
}

static void p_clunk(void *c, const e9p_node *n)
{
    (void)n;
    ((pctx *)c)->clunks++;
}

static int32_t p_trunc(void *c, const e9p_node *n, uint64_t len)
{
    pctx *p = c;
    (void)n;
    if (p->trunc_rc < 0)
        return p->trunc_rc;
    p->truncs++;
    p->trunc_len = len;
    return 0;
}
static uint64_t p_length(void *c, const e9p_node *n)
{
    pctx *p = c;
    p->lengths++;
    if (n == &tree[N_LED])
        return p->len;
    if (n == &tree[N_STATUS])
        return 0x123456789ull; /* above 32 bits */
    return 0;
}
static e9p_provider prov = {tree, N_COUNT, "e9p", p_read, p_write, p_open,
                            p_clunk, p_trunc, p_length};

/* ---- Harness --------------------------------------------------------- */

static pctx pc;
static e9p_session *S;
static uint8_t rxb[MSIZE], txb[MSIZE];
static e9p_msg R;           /* last reply (views into txb) */
static e9p_result last_res;
static size_t last_txlen;

E9P_SESSION_STORAGE(smem, 32);

static void new_session(uint16_t max_fids, uint32_t msize_max)
{
    e9p_config cfg;
    static uint64_t big_mem[(E9P_SESSION_MEM(256) + 7) / 8];
    cfg.msize_max = msize_max;
    cfg.max_fids = max_fids;
    cfg.max_pending = 0;
    memset(&pc, 0, sizeof pc);
    memset(big_mem, 0, sizeof big_mem);
    CHECK_ST(e9p_session_init(big_mem, sizeof big_mem, &cfg, &prov, &pc, &S),
             E9P_OK);
}

/* Send a raw frame. */
static e9p_result send_raw(const uint8_t *f, size_t n, uint8_t *txbuf,
                           size_t txcap)
{
    last_res = e9p_session_handle(S, f, n, txbuf, txcap, &last_txlen);
    memset(&R, 0, sizeof R);
    if (last_res == E9P_DONE)
        CHECK_ST(e9p_unpack(txbuf, last_txlen, MSIZE, &R), E9P_OK);
    return last_res;
}

static e9p_result rpc(const e9p_msg *t)
{
    size_t n;
    CHECK_ST(e9p_pack(rxb, sizeof rxb, t, &n), E9P_OK);
    return send_raw(rxb, n, txb, sizeof txb);
}

static int str_is(e9p_str s, const char *lit)
{
    return s.len == strlen(lit) && (s.len == 0 || memcmp(s.p, lit, s.len) == 0);
}

static int is_err(const char *text)
{
    return last_res == E9P_DONE && R.type == E9P_RERROR &&
           str_is(R.u.error.ename, text);
}
static int is_type(uint8_t t) { return last_res == E9P_DONE && R.type == t; }

static uint16_t g_tag = 1;

static void tmsg(e9p_msg *m, uint8_t type)
{
    memset(m, 0, sizeof *m);
    m->type = type;
    m->tag = g_tag++;
}

static int do_version(const char *v, uint32_t msize)
{
    e9p_msg m;
    tmsg(&m, E9P_TVERSION);
    m.tag = E9P_NOTAG;
    m.u.version.msize = msize;
    m.u.version.version = e9p_str_from_cstr(v);
    rpc(&m);
    return is_type(E9P_RVERSION);
}

static e9p_result do_attach(uint32_t fid)
{
    e9p_msg m;
    tmsg(&m, E9P_TATTACH);
    m.u.attach.fid = fid;
    m.u.attach.afid = E9P_NOFID;
    m.u.attach.uname = e9p_str_from_cstr("nobody");
    m.u.attach.aname = e9p_str_from_cstr("");
    return rpc(&m);
}

/* path: names separated by '/' ("" = clone). */
static e9p_result do_walk(uint32_t fid, uint32_t newfid, const char *path)
{
    e9p_msg m;
    const char *p = path;
    tmsg(&m, E9P_TWALK);
    m.u.walk.fid = fid;
    m.u.walk.newfid = newfid;
    while (*p) {
        const char *e = strchr(p, '/');
        size_t len = e ? (size_t)(e - p) : strlen(p);
        m.u.walk.wname[m.u.walk.nwname].p = p;
        m.u.walk.wname[m.u.walk.nwname].len = (uint16_t)len;
        m.u.walk.nwname++;
        p += len;
        if (*p == '/') p++;
    }
    return rpc(&m);
}

static e9p_result do_open(uint32_t fid, uint8_t mode)
{
    e9p_msg m;
    tmsg(&m, E9P_TOPEN);
    m.u.open.fid = fid;
    m.u.open.mode = mode;
    return rpc(&m);
}

static e9p_result do_read(uint32_t fid, uint64_t off, uint32_t count)
{
    e9p_msg m;
    tmsg(&m, E9P_TREAD);
    m.u.read.fid = fid;
    m.u.read.offset = off;
    m.u.read.count = count;
    return rpc(&m);
}

static e9p_result do_write(uint32_t fid, uint64_t off, const char *d)
{
    e9p_msg m;
    tmsg(&m, E9P_TWRITE);
    m.u.write.fid = fid;
    m.u.write.offset = off;
    m.u.write.count = (uint32_t)strlen(d);
    m.u.write.data = (const uint8_t *)d;
    return rpc(&m);
}

static e9p_result do_simple(uint8_t type, uint32_t fid)
{
    e9p_msg m;
    tmsg(&m, type);
    m.u.clunk.fid = fid;
    return rpc(&m);
}

/* Fresh, negotiated session with root attached as fid 0. */
static void fresh(void)
{
    new_session(32, MSIZE);
    CHECK(do_version("9P2000", 8192));
    CHECK(do_attach(0) == E9P_DONE && is_type(E9P_RATTACH));
}

/* ---- Tests ------------------------------------------------------------ */

static void test_init(void)
{
    e9p_config cfg = {MSIZE, 8, 0};
    e9p_session *s;
    static uint64_t mem[(E9P_SESSION_MEM(8) + 7) / 8 + 1];
    e9p_provider bad;
    e9p_node nodes[4];

    CHECK_ST(e9p_session_init(mem, sizeof mem, &cfg, &prov, NULL, &s), E9P_OK);
    CHECK_ST(e9p_session_init(NULL, sizeof mem, &cfg, &prov, NULL, &s), E9P_ERR_ARG);
    CHECK_ST(e9p_session_init(mem, sizeof mem, NULL, &prov, NULL, &s), E9P_ERR_ARG);
    CHECK_ST(e9p_session_init(mem, sizeof mem, &cfg, NULL, NULL, &s), E9P_ERR_ARG);
    CHECK_ST(e9p_session_init(mem, sizeof mem, &cfg, &prov, NULL, NULL), E9P_ERR_ARG);
    CHECK_ST(e9p_session_init((uint8_t *)mem + 1, sizeof mem - 8, &cfg, &prov,
                              NULL, &s), E9P_ERR_ALIGN);
    CHECK_ST(e9p_session_init(mem, E9P_SESSION_MEM(8) - 1, &cfg, &prov, NULL, &s),
             E9P_ERR_NOSPACE);
    CHECK_ST(e9p_session_init(mem, E9P_SESSION_MEM(8), &cfg, &prov, NULL, &s),
             E9P_OK);

    cfg.msize_max = E9P_MSIZE_MIN - 1;
    CHECK_ST(e9p_session_init(mem, sizeof mem, &cfg, &prov, NULL, &s), E9P_ERR_ARG);
    cfg.msize_max = MSIZE; cfg.max_fids = 0;
    CHECK_ST(e9p_session_init(mem, sizeof mem, &cfg, &prov, NULL, &s), E9P_ERR_ARG);
    cfg.max_fids = 8; cfg.max_pending = 1; /* reserved */
    CHECK_ST(e9p_session_init(mem, sizeof mem, &cfg, &prov, NULL, &s), E9P_ERR_ARG);
    cfg.max_pending = 0;

    /* tree rules */
    bad = prov; bad.n_nodes = 0;
    CHECK_ST(e9p_session_init(mem, sizeof mem, &cfg, &bad, NULL, &s), E9P_ERR_TREE);
    bad = prov; bad.nodes = NULL;
    CHECK_ST(e9p_session_init(mem, sizeof mem, &cfg, &bad, NULL, &s), E9P_ERR_TREE);

#define TRY_TREE(n0, n1, n2, want)                                         \
    do {                                                                   \
        e9p_node a_[3] = {n0, n1, n2};                                     \
        memcpy(nodes, a_, sizeof a_);                                      \
        bad = prov; bad.nodes = nodes; bad.n_nodes = 3;                    \
        CHECK_ST(e9p_session_init(mem, sizeof mem, &cfg, &bad, NULL, &s),  \
                 want);                                                    \
    } while (0)
    {
        e9p_node root = {"", E9P_DMDIR | 0555, 0, 0};
        e9p_node a = {"a", 0444, 0, 0};
        TRY_TREE(root, a, ((e9p_node){"b", 0444, 0, 0}), E9P_OK);
        TRY_TREE(((e9p_node){"", 0555, 0, 0}), a, a, E9P_ERR_TREE);          /* root not dir */
        TRY_TREE(((e9p_node){"", E9P_DMDIR | 0555, 1, 0}), a, a, E9P_ERR_TREE); /* root parent */
        TRY_TREE(root, a, ((e9p_node){"a", 0444, 0, 0}), E9P_ERR_TREE);      /* dup sibling */
        TRY_TREE(root, a, ((e9p_node){"b", 0444, 1, 0}), E9P_ERR_TREE);      /* parent is file */
        TRY_TREE(root, a, ((e9p_node){"b", 0444, 2, 0}), E9P_ERR_TREE);      /* parent == self */
        TRY_TREE(root, ((e9p_node){"a", 0444, 2, 0}), a, E9P_ERR_TREE);      /* parent after child */
        TRY_TREE(root, a, ((e9p_node){"..", 0444, 0, 0}), E9P_ERR_TREE);
        TRY_TREE(root, a, ((e9p_node){".", 0444, 0, 0}), E9P_ERR_TREE);
        TRY_TREE(root, a, ((e9p_node){"x/y", 0444, 0, 0}), E9P_ERR_TREE);
        TRY_TREE(root, a, ((e9p_node){"", 0444, 0, 0}), E9P_ERR_TREE);
        TRY_TREE(root, a, ((e9p_node){NULL, 0444, 0, 0}), E9P_ERR_TREE);
        TRY_TREE(root, a, ((e9p_node){"b", 0444 | E9P_DMAPPEND, 0, 0}), E9P_ERR_TREE);
        TRY_TREE(root, a, ((e9p_node){"b", 01444, 0, 0}), E9P_ERR_TREE);
    }
}

static void test_version_and_reset(void)
{
    uint8_t f[16];
    new_session(32, MSIZE);

    /* nothing but Tversion before negotiation */
    CHECK(do_attach(0) == E9P_DONE && is_err("protocol botch"));
    CHECK(e9p_session_msize(S) == 0);

    CHECK(do_version("9P2000", 8192));
    CHECK(R.u.version.msize == MSIZE && str_is(R.u.version.version, "9P2000"));
    CHECK(R.tag == E9P_NOTAG);
    CHECK(e9p_session_msize(S) == MSIZE);

    CHECK(do_version("9P2000", 4096) && R.u.version.msize == 4096);
    CHECK(do_version("9P2000", 1000) && R.u.version.msize == 1000);
    CHECK(do_version("9P2000", 4096));
    CHECK(do_version("9P2000.u", 8192) && str_is(R.u.version.version, "9P2000"));
    CHECK(do_version("9P2000.L", 8192) && str_is(R.u.version.version, "9P2000"));
    CHECK(R.u.version.msize == MSIZE);

    /* unknown / look-alike versions: Rversion "unknown", session unusable */
    CHECK(do_version("9P1999", 8192) && str_is(R.u.version.version, "unknown"));
    CHECK(e9p_session_msize(S) == 0);
    CHECK(do_attach(0) == E9P_DONE && is_err("protocol botch"));
    CHECK(do_version("9p2000", 8192) && str_is(R.u.version.version, "unknown"));
    CHECK(do_version("", 8192) && str_is(R.u.version.version, "unknown"));
    CHECK(do_version("9P", 8192) && str_is(R.u.version.version, "unknown"));
    CHECK(do_version("9P2000x", 8192) && str_is(R.u.version.version, "unknown"));
    CHECK(do_version("9P20000", 8192) && str_is(R.u.version.version, "unknown"));
    CHECK(do_version("HTTP/1.1", 8192) && str_is(R.u.version.version, "unknown"));
    /* version(5): a later version is answered with the one we speak */
    CHECK(do_version("9P2001", 8192) && str_is(R.u.version.version, "9P2000"));
    CHECK(e9p_session_msize(S) == MSIZE);
    CHECK(do_version("9P2001.foo.bar", 8192) && str_is(R.u.version.version, "9P2000"));

    /* too small msize */
    CHECK(!do_version("9P2000", E9P_MSIZE_MIN - 1) && is_err("Invalid argument"));
    CHECK(e9p_session_msize(S) == 0);

    /* Tversion is a reset: fids die and open fids are clunked exactly once */
    CHECK(do_version("9P2000", 8192));
    CHECK(do_attach(0) == E9P_DONE && is_type(E9P_RATTACH));
    CHECK(do_walk(0, 1, "gpio/led") == E9P_DONE && is_type(E9P_RWALK));
    CHECK(do_open(1, E9P_ORDWR) == E9P_DONE && is_type(E9P_ROPEN));
    CHECK(pc.opens == 1 && pc.clunks == 0 && e9p_session_fids_in_use(S) == 2);
    CHECK(do_version("9P2000", 8192));
    CHECK(pc.clunks == 1 && e9p_session_fids_in_use(S) == 0);
    CHECK(do_attach(1) == E9P_DONE && is_type(E9P_RATTACH)); /* fid 1 reusable */
    CHECK(do_simple(E9P_TSTAT, 0) == E9P_DONE && is_err("fid unknown or out of range"));

    /* e9p_session_reset (transport disconnect) is idempotent */
    CHECK(do_walk(1, 2, "gpio/led") == E9P_DONE);
    CHECK(do_open(2, E9P_OREAD) == E9P_DONE && is_type(E9P_ROPEN));
    e9p_session_reset(S);
    e9p_session_reset(S);
    CHECK(pc.opens == pc.clunks && e9p_session_fids_in_use(S) == 0);
    CHECK(e9p_session_msize(S) == 0);
    (void)f;
}

static void test_attach_auth(void)
{
    e9p_msg m;
    new_session(32, MSIZE);
    CHECK(do_version("9P2000", 8192));

    tmsg(&m, E9P_TAUTH);
    m.u.auth.afid = 5;
    m.u.auth.uname = e9p_str_from_cstr("u");
    m.u.auth.aname = e9p_str_from_cstr("");
    rpc(&m);
    CHECK(is_err("Operation not supported"));

    tmsg(&m, E9P_TATTACH);
    m.u.attach.fid = 0; m.u.attach.afid = 5;
    rpc(&m);
    CHECK(is_err("authentication failed"));
    CHECK(e9p_session_fids_in_use(S) == 0);

    tmsg(&m, E9P_TATTACH);
    m.u.attach.fid = 0; m.u.attach.afid = E9P_NOFID;
    m.u.attach.aname = e9p_str_from_cstr("other");
    rpc(&m);
    CHECK(is_err("file not found"));
    CHECK(e9p_session_fids_in_use(S) == 0);

    tmsg(&m, E9P_TATTACH);
    m.u.attach.fid = 0; m.u.attach.afid = E9P_NOFID;
    m.u.attach.aname = e9p_str_from_cstr("/");
    rpc(&m);
    CHECK(is_type(E9P_RATTACH) && R.u.rattach.qid.type == E9P_QTDIR);
    CHECK(R.u.rattach.qid.path == 1 && R.u.rattach.qid.version == 0);

    CHECK(do_attach(0) == E9P_DONE && is_err("fid already in use"));
    CHECK(do_attach(E9P_NOFID) == E9P_DONE && is_err("fid unknown or out of range"));
    CHECK(do_attach(7) == E9P_DONE && is_type(E9P_RATTACH)); /* second root */
    CHECK(e9p_session_fids_in_use(S) == 2);
}

static void test_walk(void)
{
    int i;
    fresh();

    CHECK(do_walk(0, 1, "version") == E9P_DONE && is_type(E9P_RWALK));
    CHECK(R.u.rwalk.nwqid == 1 && R.u.rwalk.wqid[0].path == N_VERSION + 1);
    CHECK(R.u.rwalk.wqid[0].type == E9P_QTFILE);

    CHECK(do_walk(0, 2, "gpio/led") == E9P_DONE && is_type(E9P_RWALK));
    CHECK(R.u.rwalk.nwqid == 2 && R.u.rwalk.wqid[0].type == E9P_QTDIR);
    CHECK(R.u.rwalk.wqid[1].path == N_LED + 1);

    /* clone (nwname == 0) and in-place walk (newfid == fid) */
    CHECK(do_walk(0, 3, "") == E9P_DONE && is_type(E9P_RWALK) && R.u.rwalk.nwqid == 0);
    CHECK(do_simple(E9P_TSTAT, 3) == E9P_DONE && is_type(E9P_RSTAT));
    CHECK(str_is(R.u.rstat.stat.name, "/"));
    CHECK(do_walk(3, 3, "gpio") == E9P_DONE && is_type(E9P_RWALK));
    CHECK(do_simple(E9P_TSTAT, 3) == E9P_DONE && str_is(R.u.rstat.stat.name, "gpio"));
    CHECK(do_walk(3, 3, "") == E9P_DONE && is_type(E9P_RWALK)); /* clone onto itself */

    /* '..' : from gpio to root, from root stays at root */
    CHECK(do_walk(3, 4, "..") == E9P_DONE && is_type(E9P_RWALK));
    CHECK(R.u.rwalk.nwqid == 1 && R.u.rwalk.wqid[0].path == 1);
    CHECK(do_walk(4, 5, "..") == E9P_DONE && R.u.rwalk.wqid[0].path == 1);
    CHECK(do_walk(0, 6, "gpio/../version") == E9P_DONE && R.u.rwalk.nwqid == 3);
    CHECK(R.u.rwalk.wqid[1].path == 1 && R.u.rwalk.wqid[2].path == N_VERSION + 1);
    CHECK(do_walk(0, 7, "../../../gpio/led") == E9P_DONE && R.u.rwalk.nwqid == 5);

    /* partial walk: newfid NOT established, fid unchanged */
    {
        uint16_t before = e9p_session_fids_in_use(S);
        CHECK(do_walk(0, 8, "gpio/nope/x") == E9P_DONE && is_type(E9P_RWALK));
        CHECK(R.u.rwalk.nwqid == 1);
        CHECK(e9p_session_fids_in_use(S) == before);
        CHECK(do_simple(E9P_TSTAT, 8) == E9P_DONE && is_err("fid unknown or out of range"));
        /* in-place partial walk leaves the fid where it was */
        CHECK(do_walk(3, 3, "nope") == E9P_DONE && is_err("file not found"));
        CHECK(do_simple(E9P_TSTAT, 3) == E9P_DONE && str_is(R.u.rstat.stat.name, "gpio"));
        CHECK(do_walk(3, 3, "led/zzz") == E9P_DONE && is_type(E9P_RWALK) && R.u.rwalk.nwqid == 1);
        CHECK(do_simple(E9P_TSTAT, 3) == E9P_DONE && str_is(R.u.rstat.stat.name, "gpio"));
    }
    /* first element fails -> Rerror, nothing created */
    CHECK(do_walk(0, 9, "nope") == E9P_DONE && is_err("file not found"));
    CHECK(do_simple(E9P_TSTAT, 9) == E9P_DONE && is_err("fid unknown or out of range"));
    /* "." is not a name in this tree */
    CHECK(do_walk(0, 9, ".") == E9P_DONE && is_err("file not found"));
    /* walking through a file stops there */
    CHECK(do_walk(0, 9, "version/x") == E9P_DONE && is_type(E9P_RWALK) && R.u.rwalk.nwqid == 1);
    CHECK(do_walk(0, 9, "version/..") == E9P_DONE && is_type(E9P_RWALK) && R.u.rwalk.nwqid == 1);
    /* walking from a file with names */
    CHECK(do_walk(1, 9, "x") == E9P_DONE && is_err("not a directory"));
    CHECK(do_walk(1, 9, "..") == E9P_DONE && is_err("not a directory"));
    CHECK(do_walk(1, 9, "") == E9P_DONE && is_type(E9P_RWALK)); /* cloning a file is fine */
    CHECK(do_simple(E9P_TCLUNK, 9) == E9P_DONE && is_type(E9P_RCLUNK));

    /* search permission is enforced per element (walk(5)) */
    CHECK(do_walk(0, 9, "closed") == E9P_DONE && is_type(E9P_RWALK));       /* root is searchable */
    CHECK(do_walk(9, 13, "inner") == E9P_DONE && is_err("permission denied")); /* first element */
    CHECK(do_walk(0, 13, "closed/inner") == E9P_DONE && is_type(E9P_RWALK)); /* partial */
    CHECK(R.u.rwalk.nwqid == 1 && R.u.rwalk.wqid[0].path == N_CLOSED + 1);
    CHECK(do_walk(9, 13, "..") == E9P_DONE && is_err("permission denied"));
    CHECK(do_simple(E9P_TSTAT, 13) == E9P_DONE && is_err("fid unknown or out of range"));
    CHECK(do_simple(E9P_TCLUNK, 9) == E9P_DONE && is_type(E9P_RCLUNK));

    /* syntactically bad names */
    {
        e9p_msg m;
        tmsg(&m, E9P_TWALK);
        m.u.walk.fid = 0; m.u.walk.newfid = 9; m.u.walk.nwname = 1;
        m.u.walk.wname[0] = e9p_str_from_cstr("a/b");
        rpc(&m);
        CHECK(is_err("illegal name"));
        m.u.walk.wname[0] = e9p_str_from_cstr("");
        rpc(&m);
        CHECK(is_err("illegal name"));
        /* bad name AFTER a good one still errors the whole request */
        m.u.walk.nwname = 2;
        m.u.walk.wname[0] = e9p_str_from_cstr("gpio");
        m.u.walk.wname[1] = e9p_str_from_cstr("a/b");
        rpc(&m);
        CHECK(is_err("illegal name"));
        CHECK(do_simple(E9P_TSTAT, 9) == E9P_DONE && is_err("fid unknown or out of range"));
    }

    /* fid problems */
    CHECK(do_walk(99, 10, "gpio") == E9P_DONE && is_err("fid unknown or out of range"));
    CHECK(do_walk(0, 1, "gpio") == E9P_DONE && is_err("fid already in use"));
    CHECK(do_walk(0, E9P_NOFID, "gpio") == E9P_DONE && is_err("fid unknown or out of range"));
    CHECK(do_walk(E9P_NOFID, 10, "gpio") == E9P_DONE && is_err("fid unknown or out of range"));

    /* an open fid cannot be walked */
    CHECK(do_walk(0, 10, "gpio/led") == E9P_DONE);
    CHECK(do_open(10, E9P_OREAD) == E9P_DONE && is_type(E9P_ROPEN));
    CHECK(do_walk(10, 11, "") == E9P_DONE && is_err("bad use of fid"));
    CHECK(do_walk(10, 10, "") == E9P_DONE && is_err("bad use of fid"));

    /* maximum-length walk (16 elements) */
    {
        char path[64] = "";
        for (i = 0; i < 16; i++) strcat(path, i ? "/.." : "..");
        CHECK(do_walk(0, 12, path) == E9P_DONE && is_type(E9P_RWALK));
        CHECK(R.u.rwalk.nwqid == 16);
    }
}

static void test_fid_exhaustion(void)
{
    uint32_t i;
    new_session(4, MSIZE);
    CHECK(do_version("9P2000", MSIZE));
    CHECK(do_attach(0) == E9P_DONE && is_type(E9P_RATTACH));
    for (i = 1; i < 4; i++)
        CHECK(do_walk(0, i, "gpio") == E9P_DONE && is_type(E9P_RWALK));
    CHECK(e9p_session_fids_in_use(S) == 4 && e9p_session_fids_peak(S) == 4);
    /* table full: new fid rejected, state untouched */
    CHECK(do_walk(0, 10, "gpio") == E9P_DONE && is_err("Too many open files"));
    CHECK(do_attach(10) == E9P_DONE && is_err("Too many open files"));
    CHECK(do_walk(0, 10, "") == E9P_DONE && is_err("Too many open files"));
    CHECK(e9p_session_fids_in_use(S) == 4);
    /* in-place walk needs no new slot */
    CHECK(do_walk(1, 1, "led") == E9P_DONE && is_type(E9P_RWALK));
    /* freeing makes room again */
    CHECK(do_simple(E9P_TCLUNK, 3) == E9P_DONE && is_type(E9P_RCLUNK));
    CHECK(do_walk(0, 10, "gpio") == E9P_DONE && is_type(E9P_RWALK));
    CHECK(e9p_session_fids_peak(S) == 4);
}

static void test_open_read_write(void)
{
    fresh();
    CHECK(do_walk(0, 1, "gpio/led") == E9P_DONE);
    CHECK(do_walk(0, 2, "version") == E9P_DONE);
    CHECK(do_walk(0, 3, "secret") == E9P_DONE);
    CHECK(do_walk(0, 4, "gpio") == E9P_DONE);
    CHECK(do_walk(0, 5, "wo") == E9P_DONE);

    /* I/O before open */
    CHECK(do_read(1, 0, 10) == E9P_DONE && is_err("bad use of fid"));
    CHECK(do_write(1, 0, "1") == E9P_DONE && is_err("bad use of fid"));

    /* permission, mode and kind checks */
    CHECK(do_open(2, E9P_OWRITE) == E9P_DONE && is_err("permission denied"));
    CHECK(do_open(2, E9P_ORDWR) == E9P_DONE && is_err("permission denied"));
    CHECK(do_open(2, E9P_OREAD | E9P_OTRUNC) == E9P_DONE && is_err("permission denied"));
    CHECK(do_open(2, E9P_OEXEC) == E9P_DONE && is_err("permission denied"));
    CHECK(do_open(3, E9P_OREAD) == E9P_DONE && is_err("permission denied"));
    CHECK(do_open(5, E9P_OREAD) == E9P_DONE && is_err("permission denied"));
    CHECK(do_open(2, E9P_OREAD | E9P_ORCLOSE) == E9P_DONE && is_err("permission denied"));
    CHECK(do_open(2, 0x04) == E9P_DONE && is_err("illegal mode"));
    CHECK(do_open(2, 0x80) == E9P_DONE && is_err("illegal mode"));
    CHECK(do_open(4, E9P_OWRITE) == E9P_DONE && is_err("Is a directory"));
    CHECK(do_open(4, E9P_ORDWR) == E9P_DONE && is_err("Is a directory"));
    CHECK(do_open(4, E9P_OREAD | E9P_OTRUNC) == E9P_DONE && is_err("Is a directory"));
    CHECK(do_open(4, E9P_OEXEC) == E9P_DONE && is_type(E9P_ROPEN)); /* search a dir */
    CHECK(do_read(4, 0, 100) == E9P_DONE && is_err("bad use of fid")); /* but not read it */
    CHECK(do_simple(E9P_TCLUNK, 4) == E9P_DONE);
    CHECK(do_walk(0, 4, "gpio") == E9P_DONE);
    CHECK(do_open(99, E9P_OREAD) == E9P_DONE && is_err("fid unknown or out of range"));
    CHECK(pc.opens == 1); /* only the OEXEC directory open above reached the provider */

    /* provider may veto open; the fid stays usable and closed */
    pc.open_rc = -E9P_E_BUSY;
    CHECK(do_open(1, E9P_OREAD) == E9P_DONE && is_err("Device or resource busy"));
    pc.open_rc = 0;
    CHECK(do_read(1, 0, 10) == E9P_DONE && is_err("bad use of fid"));

    /* normal read/write */
    CHECK(do_open(1, E9P_ORDWR) == E9P_DONE && is_type(E9P_ROPEN));
    CHECK(R.u.ropen.iounit == MSIZE - E9P_IOHDRSZ);
    CHECK(R.u.ropen.qid.path == N_LED + 1);
    CHECK(do_open(1, E9P_OREAD) == E9P_DONE && is_err("bad use of fid")); /* twice */
    CHECK(do_read(1, 0, 100) == E9P_DONE && is_type(E9P_RREAD));
    CHECK(R.u.rread.count == 2 && memcmp(R.u.rread.data, "0\n", 2) == 0);
    CHECK(pc.last_app_id == 14); /* provider sees its own id, not the qid */
    CHECK(do_write(1, 0, "1\n") == E9P_DONE && is_type(E9P_RWRITE));
    CHECK(R.u.rwrite.count == 2 && pc.led == 1);
    CHECK(do_read(1, 0, 100) == E9P_DONE && memcmp(R.u.rread.data, "1\n", 2) == 0);
    CHECK(do_read(1, 2, 100) == E9P_DONE && R.u.rread.count == 0); /* EOF */
    CHECK(pc.last_off == 2);
    CHECK(do_write(1, 0, "x") == E9P_DONE && is_err("Invalid argument")); /* provider error */
    CHECK(pc.led == 1);

    /* write-only and read-only fids */
    CHECK(do_open(5, E9P_OWRITE | E9P_OTRUNC) == E9P_DONE && is_type(E9P_ROPEN));
    CHECK(do_read(5, 0, 10) == E9P_DONE && is_err("bad use of fid"));
    CHECK(do_write(5, 0, "abc") == E9P_DONE && R.u.rwrite.count == 3);
    CHECK(do_open(2, E9P_OREAD) == E9P_DONE && is_type(E9P_ROPEN));
    CHECK(do_write(2, 0, "abc") == E9P_DONE && is_err("bad use of fid"));

    /* OTRUNC on a writable synthetic file is accepted (echo 1 > led) */
    CHECK(do_walk(0, 6, "gpio/led") == E9P_DONE);
    CHECK(do_open(6, E9P_OWRITE | E9P_OTRUNC) == E9P_DONE && is_type(E9P_ROPEN));

    /* count clamp and zero-length operations */
    CHECK(do_walk(0, 7, "big") == E9P_DONE);
    CHECK(do_open(7, E9P_OREAD) == E9P_DONE);
    CHECK(do_read(7, 0, 0xFFFFFFFFu) == E9P_DONE && is_type(E9P_RREAD));
    CHECK(pc.last_count == MSIZE - E9P_RREAD_DATA_OFF);
    CHECK(R.u.rread.count == MSIZE - E9P_RREAD_DATA_OFF);
    CHECK(last_txlen == MSIZE);
    { int r0 = pc.reads;
      CHECK(do_read(7, 0, 0) == E9P_DONE && R.u.rread.count == 0);
      CHECK(pc.reads == r0); } /* count 0 never calls the provider */
    { int w0 = pc.writes; CHECK(do_write(5, 0, "") == E9P_DONE && is_type(E9P_RWRITE)); CHECK(pc.writes == w0 + 1); } /* zero-length write is delivered */

    /* provider misbehaviour is contained */
    pc.overrun = 1;
    CHECK(do_read(7, 0, 100) == E9P_DONE && is_err("i/o error"));
    pc.overrun = 0;

    /* provider error codes map to the intended strings */
    CHECK(do_walk(0, 8, "fail") == E9P_DONE);
    CHECK(do_open(8, E9P_ORDWR) == E9P_DONE);
    pc.fail_rc = E9P_E_NOENT;
    CHECK(do_read(8, 0, 10) == E9P_DONE && is_err("file not found"));
    pc.fail_rc = E9P_E_TIMEDOUT;
    CHECK(do_write(8, 0, "z") == E9P_DONE && is_err("Connection timed out"));
    pc.fail_rc = 9999; /* out-of-range code */
    CHECK(do_read(8, 0, 10) == E9P_DONE && is_err("i/o error"));
    pc.fail_rc = 0; /* "negative zero" is a success returning 0 bytes */
    CHECK(do_read(8, 0, 10) == E9P_DONE && is_type(E9P_RREAD) && R.u.rread.count == 0);

    /* clunk pairing: every successful open is clunked exactly once */
    {
        int open_before = pc.opens, clunk_before = pc.clunks;
        CHECK(do_simple(E9P_TCLUNK, 1) == E9P_DONE && is_type(E9P_RCLUNK));
        CHECK(pc.clunks == clunk_before + 1);
        CHECK(do_simple(E9P_TCLUNK, 1) == E9P_DONE && is_err("fid unknown or out of range"));
        CHECK(pc.clunks == clunk_before + 1);
        CHECK(do_simple(E9P_TCLUNK, 4) == E9P_DONE && is_type(E9P_RCLUNK)); /* never opened */
        CHECK(pc.clunks == clunk_before + 1);
        (void)open_before;
    }
}

static void test_create_remove_flush(void)
{
    e9p_msg m;
    fresh();
    CHECK(do_walk(0, 1, "gpio/led") == E9P_DONE);

    tmsg(&m, E9P_TCREATE);
    m.u.create.fid = 0;
    m.u.create.name = e9p_str_from_cstr("new");
    m.u.create.perm = 0644;
    m.u.create.mode = E9P_OWRITE;
    rpc(&m);
    CHECK(is_err("permission denied"));
    CHECK(do_simple(E9P_TSTAT, 0) == E9P_DONE && is_type(E9P_RSTAT)); /* fid intact */

    /* remove fails but still clunks the fid (remove(5)) */
    CHECK(do_open(1, E9P_ORDWR) == E9P_DONE);
    CHECK(do_simple(E9P_TREMOVE, 1) == E9P_DONE && is_err("permission denied"));
    CHECK(pc.opens == pc.clunks);
    CHECK(do_simple(E9P_TSTAT, 1) == E9P_DONE && is_err("fid unknown or out of range"));
    CHECK(do_simple(E9P_TREMOVE, 1) == E9P_DONE && is_err("fid unknown or out of range"));

    tmsg(&m, E9P_TFLUSH);
    m.u.flush.oldtag = 77;
    rpc(&m);
    CHECK(is_type(E9P_RFLUSH) && R.tag == m.tag);
}

static void parse_dir(const uint8_t *d, size_t n, const char **names, int *cnt,
                      size_t sizes[])
{
    *cnt = 0;
    while (n) {
        e9p_stat st;
        size_t used = 0;
        static char store[16][32];
        CHECK_ST(e9p_stat_unpack(d, n, &st, &used), E9P_OK);
        if (used == 0) break;
        memcpy(store[*cnt], st.name.p, st.name.len);
        store[*cnt][st.name.len] = 0;
        names[*cnt] = store[*cnt];
        sizes[*cnt] = used;
        (*cnt)++;
        d += used;
        n -= used;
    }
}

static void test_length(void)
{
    fresh(); /* provider with a length hook */
    CHECK(do_walk(0, 1, "status") == E9P_DONE);
    CHECK(do_simple(E9P_TSTAT, 1) == E9P_DONE &&
          R.u.rstat.stat.length == 0x123456789ull);
    CHECK(do_simple(E9P_TSTAT, 0) == E9P_DONE && R.u.rstat.stat.length == 0);
    prov.length = NULL; /* old providers: every file reports 0 */
    fresh();
    CHECK(do_walk(0, 1, "status") == E9P_DONE);
    CHECK(do_simple(E9P_TSTAT, 1) == E9P_DONE && R.u.rstat.stat.length == 0);
    prov.length = p_length;
}
static void test_dir_read(void)
{
    const char *names[16];
    size_t sizes[16];
    int cnt, i;
    uint64_t off = 0;
    uint32_t total;

    fresh();
    CHECK(do_walk(0, 1, "") == E9P_DONE);
    CHECK(do_open(1, E9P_OREAD) == E9P_DONE && is_type(E9P_ROPEN));

    CHECK(do_read(1, 0, 4096) == E9P_DONE && is_type(E9P_RREAD));
    parse_dir(R.u.rread.data, R.u.rread.count, names, &cnt, sizes);
    CHECK(cnt == 8); /* every child of root, in table order */
    CHECK(strcmp(names[0], "version") == 0 && strcmp(names[2], "gpio") == 0);
    CHECK(strcmp(names[6], "fail") == 0 && strcmp(names[7], "closed") == 0);
    total = R.u.rread.count;
    CHECK(do_read(1, total, 4096) == E9P_DONE && R.u.rread.count == 0); /* EOF */
    CHECK(do_read(1, total, 4096) == E9P_DONE && R.u.rread.count == 0); /* stays EOF */

    /* entries carry correct qid types and modes */
    {
        e9p_stat st;
        size_t used;
        CHECK(do_read(1, 0, 4096) == E9P_DONE);
        CHECK_ST(e9p_stat_unpack(R.u.rread.data + sizes[0] + sizes[1], R.u.rread.count,
                                 &st, &used), E9P_OK);
        CHECK(str_is(st.name, "gpio") && st.qid.type == E9P_QTDIR);
        CHECK(st.mode == (E9P_DMDIR | 0555) && st.qid.path == N_GPIO + 1);
        CHECK(st.length == 0); /* directories never ask the provider */
        /* directory entries carry the provider's length, above 32 bits too,
         * and it is the same number Tstat reports for the file */
        CHECK_ST(e9p_stat_unpack(R.u.rread.data + sizes[0], R.u.rread.count,
                                 &st, &used), E9P_OK);
        CHECK(str_is(st.name, "status") && st.length == 0x123456789ull);
    }

    /* read one entry at a time: counts exactly fitting each entry */
    off = 0;
    for (i = 0; i < 8; i++) {
        CHECK(do_read(1, off, (uint32_t)sizes[i]) == E9P_DONE && is_type(E9P_RREAD));
        CHECK(R.u.rread.count == sizes[i]);
        off += R.u.rread.count;
    }
    CHECK(off == total);
    CHECK(do_read(1, off, 4096) == E9P_DONE && R.u.rread.count == 0);

    /* a count that fits entry + part of the next never splits an entry */
    CHECK(do_read(1, 0, (uint32_t)sizes[0] + 10) == E9P_DONE);
    CHECK(R.u.rread.count == sizes[0]);

    /* count smaller than a single entry is an error, not an empty read */
    CHECK(do_read(1, 0, 10) == E9P_DONE && is_err("Message too long"));

    /* arbitrary offsets are rejected, rewind to 0 works, state not corrupted */
    CHECK(do_read(1, 0, 4096) == E9P_DONE && R.u.rread.count == total);
    CHECK(do_read(1, 5, 4096) == E9P_DONE && is_err("bad offset in directory read"));
    CHECK(do_read(1, total - 1, 4096) == E9P_DONE && is_err("bad offset in directory read"));
    CHECK(do_read(1, total, 4096) == E9P_DONE && R.u.rread.count == 0);
    CHECK(do_read(1, 0, 4096) == E9P_DONE && R.u.rread.count == total);

    /* subdirectory */
    CHECK(do_walk(0, 2, "gpio") == E9P_DONE);
    CHECK(do_open(2, E9P_OREAD) == E9P_DONE);
    CHECK(do_read(2, 0, 4096) == E9P_DONE);
    parse_dir(R.u.rread.data, R.u.rread.count, names, &cnt, sizes);
    CHECK(cnt == 2 && strcmp(names[0], "led") == 0 && strcmp(names[1], "button") == 0);

    /* no provider read() call for directories */
    CHECK(pc.reads == 0);
}

static void test_stat_wstat(void)
{
    e9p_msg m;
    e9p_stat blank;
    fresh();
    CHECK(do_walk(0, 1, "gpio/led") == E9P_DONE);

    CHECK(do_simple(E9P_TSTAT, 1) == E9P_DONE && is_type(E9P_RSTAT));
    CHECK(str_is(R.u.rstat.stat.name, "led") && R.u.rstat.stat.mode == 0666);
    CHECK(R.u.rstat.stat.qid.path == N_LED + 1 && R.u.rstat.stat.length == 0);
    pc.len = 77; /* provider-reported length follows the provider */
    CHECK(do_simple(E9P_TSTAT, 1) == E9P_DONE && R.u.rstat.stat.length == 77);
    pc.len = 0;
    CHECK(str_is(R.u.rstat.stat.uid, "e9p") && str_is(R.u.rstat.stat.muid, "e9p"));
    CHECK(do_simple(E9P_TSTAT, 0) == E9P_DONE);
    CHECK(str_is(R.u.rstat.stat.name, "/") && (R.u.rstat.stat.mode & E9P_DMDIR));
    CHECK(R.u.rstat.stat.qid.type == E9P_QTDIR);
    CHECK(do_simple(E9P_TSTAT, 55) == E9P_DONE && is_err("fid unknown or out of range"));

    memset(&blank, 0, sizeof blank);
    blank.type = 0xFFFF; blank.dev = 0xFFFFFFFFu;
    blank.qid.type = 0xFF; blank.qid.version = 0xFFFFFFFFu;
    blank.qid.path = ~(uint64_t)0; blank.mode = 0xFFFFFFFFu;
    blank.atime = blank.mtime = 0xFFFFFFFFu; blank.length = ~(uint64_t)0;

    tmsg(&m, E9P_TWSTAT);
    m.u.wstat.fid = 1;
    m.u.wstat.stat = blank;
    rpc(&m);
    CHECK(is_type(E9P_RWSTAT)); /* v9fs fsync */

    m.u.wstat.stat.mode = 0600; /* a real change */
    rpc(&m);
    CHECK(is_err("wstat prohibited"));
    m.u.wstat.stat = blank;
    m.u.wstat.stat.name = e9p_str_from_cstr("x");
    rpc(&m);
    CHECK(is_err("wstat prohibited"));
    /* Truncation as sent by v9fs for open(O_TRUNC): only length is live,
     * usually with mtime. Regression for the first real Linux mount, where
     * "echo 1 > led" failed with EPERM. */
    m.u.wstat.stat = blank;
    m.u.wstat.stat.length = 0;
    pc.truncs = 0;
    rpc(&m);
    CHECK(is_type(E9P_RWSTAT) && pc.truncs == 1 && pc.trunc_len == 0);
    m.u.wstat.stat.mtime = 1234; /* VFS adds mtime */
    m.u.wstat.stat.atime = 5678;
    rpc(&m);
    CHECK(is_type(E9P_RWSTAT) && pc.truncs == 2);
    m.u.wstat.stat.length = 7;
    rpc(&m);
    CHECK(is_type(E9P_RWSTAT) && pc.trunc_len == 7);
    m.u.wstat.stat.length = 0;
    pc.trunc_rc = -E9P_E_NOSPC; /* provider veto is reported, nothing changes */
    rpc(&m);
    CHECK(is_err("No space left on device") && pc.truncs == 3);
    pc.trunc_rc = 0;
    m.u.wstat.stat = blank; /* times alone are not a truncation */
    m.u.wstat.stat.mtime = 1234;
    rpc(&m);
    CHECK(is_err("wstat prohibited"));
    m.u.wstat.stat = blank; /* length together with another change */
    m.u.wstat.stat.length = 0;
    m.u.wstat.stat.mode = 0600;
    rpc(&m);
    CHECK(is_err("wstat prohibited") && pc.truncs == 3);
    m.u.wstat.stat = blank; /* length together with a rename */
    m.u.wstat.stat.length = 0;
    m.u.wstat.stat.name = e9p_str_from_cstr("x");
    rpc(&m);
    CHECK(is_err("wstat prohibited") && pc.truncs == 3);
    /* Read-only node and directory: refused before the provider is asked. */
    CHECK(do_walk(0, 2, "version") == E9P_DONE);
    m.u.wstat.fid = 2;
    m.u.wstat.stat = blank;
    m.u.wstat.stat.length = 0;
    rpc(&m);
    CHECK(is_err("permission denied") && pc.truncs == 3);
    m.u.wstat.fid = 0; /* root directory */
    rpc(&m);
    CHECK(is_err("wstat prohibited") && pc.truncs == 3);
    m.u.wstat.fid = 1;
    /* Provider without a truncate hook: length 0 is a no-op, others refused. */
    prov.truncate = NULL;
    fresh();
    CHECK(do_walk(0, 1, "gpio/led") == E9P_DONE);
    m.u.wstat.stat = blank;
    m.u.wstat.stat.length = 0;
    rpc(&m);
    CHECK(is_type(E9P_RWSTAT));
    m.u.wstat.stat.length = 3;
    rpc(&m);
    CHECK(is_err("wstat prohibited"));
    prov.truncate = p_trunc;
    m.u.wstat.fid = 99;
    m.u.wstat.stat = blank;
    rpc(&m);
    CHECK(is_err("fid unknown or out of range"));
}

static void put32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24);
}

static void test_malformed(void)
{
    uint8_t f[64];
    static uint8_t big[MSIZE + 8];
    uint8_t small_tx[100];
    fresh();

    /* well-framed but truncated body: Rerror with the request's tag */
    memset(f, 0, sizeof f);
    put32(f, 9); f[4] = E9P_TREAD; f[5] = 0x34; f[6] = 0x12; f[7] = 1; f[8] = 0;
    CHECK(send_raw(f, 9, txb, sizeof txb) == E9P_DONE);
    CHECK(is_err("protocol botch") && R.tag == 0x1234);

    /* undefined message type 106 */
    put32(f, 7); f[4] = 106; f[5] = 9; f[6] = 0;
    CHECK(send_raw(f, 7, txb, sizeof txb) == E9P_DONE);
    CHECK(is_err("Function not implemented") && R.tag == 9);

    /* an R-message from the client */
    put32(f, 7); f[4] = E9P_RCLUNK; f[5] = 3; f[6] = 0;
    CHECK(send_raw(f, 7, txb, sizeof txb) == E9P_DONE);
    CHECK(is_err("protocol botch") && R.tag == 3);
    put32(f, 8); f[4] = E9P_RERROR; f[7] = 0;
    CHECK(send_raw(f, 7, txb, sizeof txb) == E9P_DROP); /* size/len mismatch */

    /* framing errors: no reply, connection must drop */
    CHECK(send_raw(f, 0, txb, sizeof txb) == E9P_DROP);
    CHECK(send_raw(f, 6, txb, sizeof txb) == E9P_DROP);
    put32(f, 100); f[4] = E9P_TCLUNK;
    CHECK(send_raw(f, 11, txb, sizeof txb) == E9P_DROP);
    CHECK(last_txlen == 0);
    memset(big, 0, sizeof big);
    put32(big, MSIZE + 8); big[4] = E9P_TWRITE;
    CHECK(send_raw(big, MSIZE + 8, txb, sizeof txb) == E9P_DROP); /* > msize */

    /* misuse of the API */
    put32(f, 7); f[4] = E9P_TFLUSH;
    CHECK(e9p_session_handle(S, f, 7, small_tx, sizeof small_tx, &last_txlen) == E9P_DROP);
    CHECK(e9p_session_handle(NULL, f, 7, txb, sizeof txb, &last_txlen) == E9P_DROP);
    CHECK(e9p_session_handle(S, NULL, 7, txb, sizeof txb, &last_txlen) == E9P_DROP);
    CHECK(e9p_session_handle(S, f, 7, NULL, sizeof txb, &last_txlen) == E9P_DROP);
    CHECK(e9p_session_handle(S, f, 7, txb, sizeof txb, NULL) == E9P_DROP);

    /* session still fully usable after all of the above */
    CHECK(do_simple(E9P_TSTAT, 0) == E9P_DONE && is_type(E9P_RSTAT));
}

static void test_msize_limits(void)
{
    /* tiny msize: replies that would not fit become Rerror, never overflow */
    new_session(8, 256);
    CHECK(do_version("9P2000", 256) && R.u.version.msize == 256);
    CHECK(do_attach(0) == E9P_DONE);
    CHECK(do_walk(0, 1, "big") == E9P_DONE);
    CHECK(do_open(1, E9P_OREAD) == E9P_DONE && R.u.ropen.iounit == 256 - E9P_IOHDRSZ);
    CHECK(do_read(1, 0, 4096) == E9P_DONE);
    CHECK(R.u.rread.count == 256 - E9P_RREAD_DATA_OFF && last_txlen == 256);
    CHECK(pc.last_count == 256 - E9P_RREAD_DATA_OFF);
}

/* ---- Random-session fuzz --------------------------------------------- */

static uint64_t rng_s = 0x2545F4914F6CDD1Dull;
static uint32_t rnd(void)
{
    rng_s ^= rng_s << 13; rng_s ^= rng_s >> 7; rng_s ^= rng_s << 17;
    return (uint32_t)(rng_s >> 16);
}

static const char *const name_pool[] = {
    "version", "status", "gpio", "led", "button", "secret", "big", "wo",
    "fail", "closed", "inner", "..", ".", "nope", "a/b", ""};
#define NPOOL (sizeof name_pool / sizeof name_pool[0])

static int open_fids(const e9p_session *s)
{
    int n = 0;
    uint16_t i;
    for (i = 0; i < s->max_fids; i++)
        if (s->fids[i].flags & 0x02u) n++;
    return n;
}

static int used_fids(const e9p_session *s)
{
    int n = 0;
    uint16_t i, j;
    for (i = 0; i < s->max_fids; i++) {
        if (!(s->fids[i].flags & 0x01u)) continue;
        n++;
        if (s->fids[i].node >= N_COUNT) return -1;
        for (j = (uint16_t)(i + 1); j < s->max_fids; j++) /* ids are unique */
            if ((s->fids[j].flags & 1u) && s->fids[j].fid == s->fids[i].fid)
                return -1;
    }
    return n;
}

static void check_invariants(void)
{
    g_checks++;
    if (used_fids(S) != e9p_session_fids_in_use(S) ||
        e9p_session_fids_in_use(S) > 16 ||
        open_fids(S) != pc.opens - pc.clunks) {
        g_fail++;
        fprintf(stderr, "FAIL invariant: used=%d counter=%u open=%d opens=%d clunks=%d\n",
                used_fids(S), e9p_session_fids_in_use(S), open_fids(S),
                pc.opens, pc.clunks);
    }
}

static void fuzz_session(unsigned iters)
{
    unsigned it, done = 0, errs = 0, drops = 0;
    e9p_msg m;
    new_session(16, MSIZE);
    do_version("9P2000", MSIZE);
    do_attach(0);

    for (it = 0; it < iters; it++) {
        uint32_t fid = (uint32_t)(rnd() % 8), nfid = (uint32_t)(rnd() % 8);
        size_t n;
        e9p_result r;
        int raw = rnd() % 8 == 0;

        tmsg(&m, 0);
        switch (rnd() % 12) {
        case 0: m.type = E9P_TWALK; m.u.walk.fid = fid; m.u.walk.newfid = nfid;
            m.u.walk.nwname = (uint16_t)(rnd() % 5);
            { uint16_t k; for (k = 0; k < m.u.walk.nwname; k++)
                m.u.walk.wname[k] = e9p_str_from_cstr(name_pool[rnd() % NPOOL]); }
            break;
        case 1: m.type = E9P_TOPEN; m.u.open.fid = fid;
            m.u.open.mode = (uint8_t)((rnd() % 4) | ((rnd() % 4 == 0) ? E9P_OTRUNC : 0));
            if (rnd() % 16 == 0) m.u.open.mode = (uint8_t)rnd();
            break;
        case 2: case 3: m.type = E9P_TREAD; m.u.read.fid = fid;
            m.u.read.offset = (rnd() % 3 == 0) ? 0 : (uint64_t)(rnd() % 64);
            m.u.read.count = (rnd() % 4 == 0) ? 0xFFFFFFFFu : rnd() % 700;
            break;
        case 4: case 5: m.type = E9P_TWRITE; m.u.write.fid = fid;
            m.u.write.offset = rnd() % 4; m.u.write.count = rnd() % 3;
            m.u.write.data = (const uint8_t *)"10x";
            break;
        case 6: m.type = E9P_TCLUNK; m.u.clunk.fid = fid; break;
        case 7: m.type = E9P_TSTAT; m.u.clunk.fid = fid; break;
        case 8: m.type = E9P_TATTACH; m.u.attach.fid = fid;
            m.u.attach.afid = E9P_NOFID; break;
        case 9: m.type = E9P_TREMOVE; m.u.clunk.fid = fid; break;
        case 10: m.type = E9P_TFLUSH; m.u.flush.oldtag = (uint16_t)rnd(); break;
        default: m.type = E9P_TWSTAT; m.u.wstat.fid = fid;
            m.u.wstat.stat.type = 0xFFFF; break;
        }
        if (rnd() % 400 == 0) m.type = E9P_TVERSION, m.u.version.msize = MSIZE,
            m.u.version.version = e9p_str_from_cstr("9P2000");
        pc.fail_rc = (int)(rnd() % E9P__COUNT);
        pc.overrun = rnd() % 50 == 0;

        if (e9p_pack(rxb, sizeof rxb, &m, &n) != E9P_OK) continue;
        if (raw) { /* corrupt a byte after the header: frame stays "valid" */
            if (n > 7) rxb[7 + rnd() % (n - 7)] ^= (uint8_t)(1u << (rnd() % 8));
        }
        r = send_raw(rxb, n, txb, sizeof txb);
        if (r == E9P_DONE) {
            done++;
            /* reply must echo the tag and be an R-type (or Rerror) */
            g_checks++;
            if (R.tag != m.tag && !(m.type == E9P_TVERSION) && !raw) {
                g_fail++; fprintf(stderr, "FAIL tag mismatch\n");
            }
            if (R.type == E9P_RERROR) errs++;
        } else {
            drops++;
        }
        check_invariants();
        if (!e9p_session_msize(S)) { do_version("9P2000", MSIZE); do_attach(0); }
    }
    e9p_session_reset(S);
    CHECK(pc.opens == pc.clunks && e9p_session_fids_in_use(S) == 0);
    printf("  session fuzz: %u iterations, %u replies (%u Rerror), %u drops, "
           "peak fids %u\n", iters, done, errs, drops, e9p_session_fids_peak(S));
}

int main(void)
{
    test_init();
    test_version_and_reset();
    test_attach_auth();
    test_walk();
    test_fid_exhaustion();
    test_open_read_write();
    test_create_remove_flush();
    test_dir_read();
    test_stat_wstat();
    test_length();
    test_malformed();
    test_msize_limits();
    fuzz_session(400000);

    CHECK(strcmp(e9p_err_text(E9P_E_ACCES), "permission denied") == 0);
    CHECK(strcmp(e9p_err_text(-E9P_E_NOENT), "file not found") == 0);
    CHECK(strcmp(e9p_err_text(12345), "i/o error") == 0);
    (void)smem;

    printf("%d checks, %d failures\n", g_checks, g_fail);
    return g_fail ? 1 : 0;
}
