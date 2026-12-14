/* SPDX-License-Identifier: MIT */
/* e9p_core.c - 9P2000 session state machine. See include/e9p/e9p.h. */
#include "e9p/e9p.h"

#include <limits.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#define F_USED 0x01u
#define F_OPEN 0x02u
#define F_RD 0x04u
#define F_WR 0x08u

/* Strings come from the Linux client's errno table (net/9p/error.c). The
 * array order must match enum e9p_err; checked at compile time below. */
static const char *const err_text[E9P__COUNT] = {
    "i/o error",                       /* E9P_E_OK (never sent on purpose) */
    "Operation not permitted",         /* PERM */
    "permission denied",               /* ACCES */
    "file not found",                  /* NOENT */
    "i/o error",                       /* IO */
    "Invalid argument",                /* INVAL */
    "Device or resource busy",         /* BUSY */
    "No space left on device",         /* NOSPC */
    "not a directory",                 /* NOTDIR */
    "Is a directory",                  /* ISDIR */
    "read only file system",           /* ROFS */
    "Function not implemented",        /* NOSYS */
    "Operation not supported",         /* NOTSUP */
    "Resource temporarily unavailable",/* AGAIN */
    "Connection timed out",            /* TIMEDOUT */
    "Message too long",                /* MSGSIZE */
    "fid unknown or out of range",     /* BADFID */
    "fid already in use",              /* FIDINUSE */
    "bad use of fid",                  /* BADUSE */
    "Too many open files",             /* MFILE */
    "bad offset in directory read",    /* BADDIROFF */
    "protocol botch",                  /* PROTO */
    "illegal mode",                    /* BADMODE */
    "illegal name",                    /* NAME */
    "wstat prohibited",                /* WSTAT */
    "authentication failed"            /* AUTH */
};
typedef char err_table_size_check
    [(sizeof err_text / sizeof err_text[0] == (size_t)E9P__COUNT) ? 1 : -1];

const char *e9p_err_text(int code)
{
    if (code < 0)
        code = (code == INT_MIN) ? 0 : -code; /* -INT_MIN overflows: unknown */
    if (code <= 0 || code >= (int)E9P__COUNT)
        return err_text[E9P_E_IO];
    return err_text[code];
}

/* ---- Tree validation ------------------------------------------------- */

static int name_ok(const char *nm)
{
    size_t n;
    if (nm == NULL)
        return 0;
    n = strlen(nm);
    if (n == 0 || n > E9P_NAME_MAX)
        return 0;
    if (memchr(nm, '/', n) != NULL)
        return 0;
    if (!e9p_utf8_valid(nm, n))
        return 0;
    if (strcmp(nm, ".") == 0 || strcmp(nm, "..") == 0)
        return 0;
    return 1;
}

static int tree_ok(const e9p_provider *p)
{
    uint32_t i, j;
    if (p->nodes == NULL || p->n_nodes == 0)
        return 0;
    if (!(p->nodes[0].mode & E9P_DMDIR) || p->nodes[0].parent != 0)
        return 0;
    for (i = 0; i < p->n_nodes; i++) {
        const e9p_node *n = &p->nodes[i];
        if (n->mode & ~(E9P_DMDIR | 0777u))
            return 0;
        if (n->flags & ~E9P_NF_CMD)
            return 0;
        if ((n->flags & E9P_NF_CMD) && ((n->mode & E9P_DMDIR) || i == 0))
            return 0;
        if (i == 0)
            continue;
        if (n->parent >= i || !(p->nodes[n->parent].mode & E9P_DMDIR))
            return 0;
        if (!name_ok(n->name))
            return 0;
        for (j = 1; j < i; j++)
            if (p->nodes[j].parent == n->parent &&
                strcmp(p->nodes[j].name, n->name) == 0)
                return 0;
    }
    return 1;
}

/* ---- FID table ------------------------------------------------------- */

static e9p_fid *fid_find(e9p_session *s, uint32_t id)
{
    uint16_t i;
    for (i = 0; i < s->max_fids; i++)
        if ((s->fids[i].flags & F_USED) && s->fids[i].fid == id)
            return &s->fids[i];
    return NULL;
}

/* Caller has already checked id is neither NOFID nor in use, and that a slot
 * exists. Never fails after those checks. */
static e9p_fid *fid_add(e9p_session *s, uint32_t id, uint16_t node)
{
    uint16_t i;
    for (i = 0; i < s->max_fids; i++) {
        e9p_fid *f = &s->fids[i];
        if (!(f->flags & F_USED)) {
            memset(f, 0, sizeof *f);
            f->fid = id;
            f->node = node;
            f->flags = F_USED;
            s->nfids++;
            if (s->nfids > s->peak_fids)
                s->peak_fids = s->nfids;
            return f;
        }
    }
    return NULL; /* unreachable when the caller checked capacity */
}

static void fid_release(e9p_session *s, e9p_fid *f)
{
    if ((f->flags & F_OPEN) && s->prov->clunk)
        s->prov->clunk(s->ctx, &s->prov->nodes[f->node]);
    memset(f, 0, sizeof *f);
    s->nfids--;
}

void e9p_session_reset(e9p_session *s)
{
    uint16_t i;
    if (s == NULL)
        return;
    for (i = 0; i < s->max_fids; i++)
        if (s->fids[i].flags & F_USED)
            fid_release(s, &s->fids[i]);
    s->nfids = 0;
    s->msize = 0;
}

/* Alignment probes: portable C99 way to learn a type's alignment. */
typedef struct { char c; e9p_session v; } align_session;
typedef struct { char c; e9p_fid v; } align_fid;

e9p_status e9p_session_init(e9p_session *s, e9p_fid *fids, size_t fid_cap,
                            const e9p_config *cfg, const e9p_provider *prov,
                            void *ctx)
{
    if (s == NULL || fids == NULL || cfg == NULL || prov == NULL)
        return E9P_ERR_ARG;
    if (cfg->msize_max < E9P_MSIZE_MIN || cfg->msize_max > E9P_MAX_FRAME ||
        cfg->max_fids == 0 || cfg->max_pending != 0)
        return E9P_ERR_ARG;
    if (prov->owner != NULL &&
        (strlen(prov->owner) > E9P_NAME_MAX ||
         !e9p_utf8_valid(prov->owner, strlen(prov->owner))))
        return E9P_ERR_ARG;
    if (((uintptr_t)s % offsetof(align_session, v)) != 0 ||
        ((uintptr_t)fids % offsetof(align_fid, v)) != 0)
        return E9P_ERR_ALIGN;
    if (fid_cap < cfg->max_fids)
        return E9P_ERR_NOSPACE;
    if (!tree_ok(prov))
        return E9P_ERR_TREE;

    memset(fids, 0, (size_t)cfg->max_fids * sizeof *fids);
    memset(s, 0, sizeof *s);
    s->prov = prov;
    s->ctx = ctx;
    s->fids = fids;
    s->msize_max = cfg->msize_max;
    s->max_fids = cfg->max_fids;
    return E9P_OK;
}

uint32_t e9p_session_msize(const e9p_session *s) { return s ? s->msize : 0; }
uint16_t e9p_session_fids_in_use(const e9p_session *s) { return s ? s->nfids : 0; }
uint16_t e9p_session_fids_peak(const e9p_session *s) { return s ? s->peak_fids : 0; }

/* ---- Request context and reply helpers ------------------------------- */

typedef struct {
    e9p_session *s;
    const e9p_msg *m; /* decoded request; views into rx */
    e9p_msg *r;       /* reply under construction (zeroed by reply_begin) */
    uint8_t *tx;
    size_t txmax;
    size_t *txlen;
} rq;

static e9p_result put_err(rq *q, int code)
{
    memset(q->r, 0, sizeof *q->r);
    q->r->type = E9P_RERROR;
    q->r->tag = q->m->tag;
    q->r->u.error.ename = e9p_str_from_cstr(e9p_err_text(code));
    if (e9p_pack(q->tx, q->txmax, q->r, q->txlen) != E9P_OK) {
        *q->txlen = 0;
        return E9P_DROP; /* cannot happen with txmax >= E9P_MSIZE_MIN */
    }
    return E9P_DONE;
}

static void reply_begin(rq *q, uint8_t type)
{
    memset(q->r, 0, sizeof *q->r);
    q->r->type = type;
    q->r->tag = q->m->tag;
}

static e9p_result put_reply(rq *q)
{
    e9p_status st = e9p_pack(q->tx, q->txmax, q->r, q->txlen);
    if (st == E9P_OK)
        return E9P_DONE;
    return put_err(q, st == E9P_ERR_NOSPACE ? E9P_E_MSGSIZE : E9P_E_IO);
}

/* ---- Node helpers ---------------------------------------------------- */

static const e9p_node *node_at(const e9p_session *s, uint16_t i)
{
    return &s->prov->nodes[i];
}

static int node_is_dir(const e9p_session *s, uint16_t i)
{
    return (node_at(s, i)->mode & E9P_DMDIR) != 0;
}

static e9p_qid node_qid(const e9p_session *s, uint16_t i)
{
    e9p_qid q;
    q.type = node_is_dir(s, i) ? E9P_QTDIR : E9P_QTFILE;
    q.version = 0;
    q.path = (uint64_t)i + 1u;
    return q;
}

static void node_stat(const e9p_session *s, uint16_t i, e9p_stat *st)
{
    const e9p_node *n = node_at(s, i);
    e9p_str owner = e9p_str_from_cstr(s->prov->owner ? s->prov->owner : "e9p");
    memset(st, 0, sizeof *st);
    st->qid = node_qid(s, i);
    st->mode = n->mode;
    if (!(n->mode & E9P_DMDIR) && s->prov->length)
        st->length = s->prov->length(s->ctx, n);
    st->name = (i == 0) ? e9p_str_from_cstr("/") : e9p_str_from_cstr(n->name);
    st->uid = owner;
    st->gid = owner;
    st->muid = owner;
}

/* Permission check against the "other" bits (see e9p.h). */
static int perm_ok(const e9p_node *n, uint32_t bit)
{
    return (n->mode & bit) != 0;
}

/* One walk step. Returns 1 and sets *next; 0 if there is no such entry (or
 * `cur` is not a directory); -1 if the directory may not be searched.
 * ".." is the parent (the root is its own parent). */
static int walk1(const e9p_session *s, uint16_t cur, e9p_str nm, uint16_t *next)
{
    uint32_t i;
    const e9p_provider *p = s->prov;

    if (!node_is_dir(s, cur))
        return 0;
    if (!perm_ok(&p->nodes[cur], 01u))
        return -1;
    if (nm.len == 2 && nm.p[0] == '.' && nm.p[1] == '.') {
        *next = p->nodes[cur].parent;
        return 1;
    }
    for (i = (uint32_t)cur + 1u; i < p->n_nodes; i++) {
        const e9p_node *n = &p->nodes[i];
        if (n->parent == cur && strlen(n->name) == nm.len &&
            memcmp(n->name, nm.p, nm.len) == 0) {
            *next = (uint16_t)i;
            return 1;
        }
    }
    return 0;
}

/* ---- Handlers -------------------------------------------------------- */

/* version(5): the part before the first '.' must be "9P" plus four digits;
 * any value >= 2000 (the only defined version) is answered with "9P2000". */
static int version_ok(e9p_str v)
{
    uint16_t i;
    uint32_t val = 0, digits = 0;

    if (v.len < 3 || v.p[0] != '9' || v.p[1] != 'P')
        return 0;
    for (i = 2; i < v.len && v.p[i] != '.'; i++) {
        if (v.p[i] < '0' || v.p[i] > '9' || digits >= 4)
            return 0;
        val = val * 10u + (uint32_t)(v.p[i] - '0');
        digits++;
    }
    return digits == 4 && val >= 2000u;
}

static e9p_result h_version(rq *q)
{
    uint32_t cm = q->m->u.version.msize;
    int known = version_ok(q->m->u.version.version);

    /* Tversion resets the session whatever its outcome. */
    e9p_session_reset(q->s);

    if (cm < E9P_MSIZE_MIN)
        return put_err(q, E9P_E_INVAL);

    reply_begin(q, E9P_RVERSION);
    q->r->u.version.msize = cm < q->s->msize_max ? cm : q->s->msize_max;
    if (known) {
        q->r->u.version.version = e9p_str_from_cstr("9P2000");
        q->s->msize = q->r->u.version.msize;
    } else {
        q->r->u.version.version = e9p_str_from_cstr("unknown");
    }
    return put_reply(q);
}

static e9p_result h_attach(rq *q)
{
    e9p_session *s = q->s;
    e9p_str an = q->m->u.attach.aname;
    uint32_t id = q->m->u.attach.fid;

    if (q->m->u.attach.afid != E9P_NOFID)
        return put_err(q, E9P_E_AUTH);
    if (!(an.len == 0 || (an.len == 1 && an.p[0] == '/')))
        return put_err(q, E9P_E_NOENT);
    if (id == E9P_NOFID)
        return put_err(q, E9P_E_BADFID);
    if (fid_find(s, id))
        return put_err(q, E9P_E_FIDINUSE);
    if (s->nfids >= s->max_fids)
        return put_err(q, E9P_E_MFILE);

    (void)fid_add(s, id, 0);
    reply_begin(q, E9P_RATTACH);
    q->r->u.rattach.qid = node_qid(s, 0);
    return put_reply(q);
}

static e9p_result h_walk(rq *q)
{
    e9p_session *s = q->s;
    const e9p_msg *m = q->m;
    e9p_fid *f = fid_find(s, m->u.walk.fid);
    uint32_t newid = m->u.walk.newfid;
    uint16_t nw = m->u.walk.nwname, i, cur, n = 0;
    e9p_qid qids[E9P_MAXWELEM];

    if (f == NULL)
        return put_err(q, E9P_E_BADFID);
    if (f->flags & F_OPEN)
        return put_err(q, E9P_E_BADUSE);
    if (newid == E9P_NOFID)
        return put_err(q, E9P_E_BADFID);

    for (i = 0; i < nw; i++) {
        e9p_str nm = m->u.walk.wname[i];
        if (nm.len == 0 || memchr(nm.p, '/', nm.len) != NULL)
            return put_err(q, E9P_E_NAME);
    }

    /* newfid must be free unless it is the fid itself. Capacity is checked
     * now so that nothing can fail after the walk has been decided. */
    if (newid != m->u.walk.fid) {
        if (fid_find(s, newid))
            return put_err(q, E9P_E_FIDINUSE);
        if (s->nfids >= s->max_fids)
            return put_err(q, E9P_E_MFILE);
    }

    cur = f->node;
    if (nw > 0 && !node_is_dir(s, cur))
        return put_err(q, E9P_E_NOTDIR);

    for (i = 0; i < nw; i++) {
        uint16_t next;
        int w = walk1(s, cur, m->u.walk.wname[i], &next);
        if (w <= 0) {
            if (i == 0) /* first element failed: Rerror, nothing changes */
                return put_err(q, w < 0 ? E9P_E_ACCES : E9P_E_NOENT);
            break;
        }
        qids[n++] = node_qid(s, next);
        cur = next;
    }

    if (n == nw) { /* complete walk (or clone when nw == 0): commit */
        if (newid == m->u.walk.fid)
            f->node = cur;
        else
            (void)fid_add(s, newid, cur);
    } /* partial walk: newfid is not established, fid unchanged */

    reply_begin(q, E9P_RWALK);
    q->r->u.rwalk.nwqid = n;
    for (i = 0; i < n; i++)
        q->r->u.rwalk.wqid[i] = qids[i];
    return put_reply(q);
}

/* The one truncation policy (see E9P_NF_CMD in e9p.h). Permissions and
 * file-ness are checked by the callers. Returns 0 or -E9P_E_x. */
static int32_t do_truncate(const e9p_session *s, const e9p_node *n,
                           uint64_t length)
{
    if (n->flags & E9P_NF_CMD)
        return length == 0 ? 0 : -E9P_E_WSTAT;
    if (s->prov->truncate == NULL)
        return -E9P_E_PERM;
    return s->prov->truncate(s->ctx, n, length);
}

static e9p_result h_open(rq *q)
{
    e9p_session *s = q->s;
    e9p_fid *f = fid_find(s, q->m->u.open.fid);
    uint8_t mode = q->m->u.open.mode;
    uint8_t acc = mode & 0x03u;
    int trunc = (mode & E9P_OTRUNC) != 0;
    const e9p_node *n;
    uint8_t fl;
    int32_t rc;

    if (f == NULL)
        return put_err(q, E9P_E_BADFID);
    if (f->flags & F_OPEN)
        return put_err(q, E9P_E_BADUSE);
    if (mode & ~(0x03u | E9P_OTRUNC | E9P_ORCLOSE))
        return put_err(q, E9P_E_BADMODE);
    if (mode & E9P_ORCLOSE)
        return put_err(q, E9P_E_ACCES); /* no remove support */

    n = node_at(s, f->node);
    if (node_is_dir(s, f->node) &&
        ((acc != E9P_OREAD && acc != E9P_OEXEC) || trunc))
        return put_err(q, E9P_E_ISDIR);

    if ((acc == E9P_OREAD || acc == E9P_ORDWR) && !perm_ok(n, 04u))
        return put_err(q, E9P_E_ACCES);
    if ((acc == E9P_OWRITE || acc == E9P_ORDWR || trunc) && !perm_ok(n, 02u))
        return put_err(q, E9P_E_ACCES);
    if (acc == E9P_OEXEC && !perm_ok(n, 01u))
        return put_err(q, E9P_E_ACCES);

    /* Refuse an impossible truncation before any callback runs. */
    if (trunc && !(n->flags & E9P_NF_CMD) && s->prov->truncate == NULL)
        return put_err(q, E9P_E_PERM);

    if (s->prov->open) {
        rc = s->prov->open(s->ctx, n, (uint8_t)(mode & 0x03u));
        if (rc < 0)
            return put_err(q, (int)rc);
    }
    if (trunc) {
        rc = do_truncate(s, n, 0);
        if (rc < 0) {
            if (s->prov->clunk) /* undo the successful open */
                s->prov->clunk(s->ctx, n);
            return put_err(q, (int)rc);
        }
    }

    fl = F_OPEN;
    if (acc == E9P_OREAD || acc == E9P_ORDWR)
        fl |= F_RD;
    if (acc == E9P_OWRITE || acc == E9P_ORDWR)
        fl |= F_WR;
    f->flags |= fl;
    f->dir_idx = 1;
    f->dir_off = 0;

    reply_begin(q, E9P_ROPEN);
    q->r->u.ropen.qid = node_qid(s, f->node);
    q->r->u.ropen.iounit = s->msize - E9P_IOHDRSZ;
    return put_reply(q);
}

/* Directory read: whole stat entries only. offset 0 rewinds; any other
 * offset must equal the end of the previous read on this fid. */
static e9p_result dir_read(rq *q, e9p_fid *f, uint64_t off, uint32_t cnt)
{
    e9p_session *s = q->s;
    uint8_t *data = q->tx + E9P_RREAD_DATA_OFF;
    uint32_t used = 0;
    uint16_t idx;
    uint32_t base;

    /* The cursor is committed only once the reply is built, so a refused
     * read (Rerror) leaves the previous position intact and the client can
     * continue where it was. */
    if (off == 0) {
        idx = 1;
        base = 0;
    } else if (off == f->dir_off) {
        idx = f->dir_idx;
        base = f->dir_off;
    } else {
        return put_err(q, E9P_E_BADDIROFF);
    }

    while (idx < s->prov->n_nodes) {
        e9p_stat st;
        size_t sz;
        if (node_at(s, idx)->parent != f->node) {
            idx++;
            continue;
        }
        node_stat(s, idx, &st);
        if (e9p_stat_pack(data + used, cnt - used, &st, &sz) != E9P_OK) {
            if (used == 0)
                return put_err(q, E9P_E_MSGSIZE); /* count < one entry */
            break;
        }
        used += (uint32_t)sz;
        idx++;
    }
    reply_begin(q, E9P_RREAD);
    q->r->u.rread.count = used;
    q->r->u.rread.data = data;
    {
        e9p_result res = put_reply(q);
        if (q->r->type == E9P_RREAD) { /* not replaced by an Rerror */
            f->dir_idx = idx;
            f->dir_off = base + used;
        }
        return res;
    }
}

static e9p_result h_read(rq *q)
{
    e9p_session *s = q->s;
    e9p_fid *f = fid_find(s, q->m->u.read.fid);
    uint32_t maxdata = (uint32_t)q->txmax - E9P_RREAD_DATA_OFF;
    uint32_t cnt = q->m->u.read.count;
    int32_t rc;

    if (f == NULL)
        return put_err(q, E9P_E_BADFID);
    if (!(f->flags & F_RD))
        return put_err(q, E9P_E_BADUSE);
    if (cnt > maxdata)
        cnt = maxdata;

    if (node_is_dir(s, f->node))
        return dir_read(q, f, q->m->u.read.offset, cnt);

    if (s->prov->read == NULL)
        return put_err(q, E9P_E_NOSYS);
    rc = cnt == 0 ? 0
                  : s->prov->read(s->ctx, node_at(s, f->node),
                                  q->m->u.read.offset,
                                  q->tx + E9P_RREAD_DATA_OFF, cnt);
    if (rc < 0)
        return put_err(q, (int)rc);
    if ((uint32_t)rc > cnt)
        return put_err(q, E9P_E_IO); /* provider overran its buffer budget */

    reply_begin(q, E9P_RREAD);
    q->r->u.rread.count = (uint32_t)rc;
    q->r->u.rread.data = q->tx + E9P_RREAD_DATA_OFF;
    return put_reply(q);
}

static e9p_result h_write(rq *q)
{
    e9p_session *s = q->s;
    e9p_fid *f = fid_find(s, q->m->u.write.fid);
    int32_t rc;

    if (f == NULL)
        return put_err(q, E9P_E_BADFID);
    if (!(f->flags & F_WR))
        return put_err(q, E9P_E_BADUSE);
    if (s->prov->write == NULL)
        return put_err(q, E9P_E_NOSYS);
    rc = s->prov->write(s->ctx, node_at(s, f->node), q->m->u.write.offset,
                        q->m->u.write.data, q->m->u.write.count);
    if (rc < 0)
        return put_err(q, (int)rc);
    if ((uint32_t)rc > q->m->u.write.count)
        return put_err(q, E9P_E_IO);

    reply_begin(q, E9P_RWRITE);
    q->r->u.rwrite.count = (uint32_t)rc;
    return put_reply(q);
}

static e9p_result h_clunk(rq *q)
{
    e9p_fid *f = fid_find(q->s, q->m->u.clunk.fid);
    if (f == NULL)
        return put_err(q, E9P_E_BADFID);
    fid_release(q->s, f);
    reply_begin(q, E9P_RCLUNK);
    return put_reply(q);
}

static e9p_result h_remove(rq *q)
{
    /* The fid is clunked even when remove fails (9P2000 remove(5)). */
    e9p_fid *f = fid_find(q->s, q->m->u.clunk.fid);
    if (f == NULL)
        return put_err(q, E9P_E_BADFID);
    fid_release(q->s, f);
    return put_err(q, E9P_E_ACCES);
}

static e9p_result h_stat(rq *q)
{
    e9p_fid *f = fid_find(q->s, q->m->u.clunk.fid);
    if (f == NULL)
        return put_err(q, E9P_E_BADFID);
    reply_begin(q, E9P_RSTAT);
    node_stat(q->s, f->node, &q->r->u.rstat.stat);
    return put_reply(q);
}

/* The all-"don't touch" wstat: v9fs sends exactly that for fsync(2)
 * (v9fs_file_fsync -> v9fs_blank_wstat). */
static int wstat_is_blank(const e9p_stat *t)
{
    return t->type == 0xFFFFu && t->dev == 0xFFFFFFFFu &&
           t->qid.type == 0xFFu && t->qid.version == 0xFFFFFFFFu &&
           t->qid.path == 0xFFFFFFFFFFFFFFFFull && t->mode == 0xFFFFFFFFu &&
           t->atime == 0xFFFFFFFFu && t->mtime == 0xFFFFFFFFu &&
           t->length == 0xFFFFFFFFFFFFFFFFull && t->name.len == 0 &&
           t->uid.len == 0 && t->gid.len == 0 && t->muid.len == 0;
}

/* v9fs sends open(O_TRUNC) and truncate(2) as a wstat whose only live field
 * is length; the VFS adds mtime (and atime) to it. Times alone are NOT
 * accepted: nothing here stores them. */
static int wstat_is_truncate(const e9p_stat *t)
{
    e9p_stat c = *t;
    if (c.length == 0xFFFFFFFFFFFFFFFFull)
        return 0;
    c.length = 0xFFFFFFFFFFFFFFFFull;
    c.atime = c.mtime = 0xFFFFFFFFu;
    return wstat_is_blank(&c);
}
static e9p_result h_wstat(rq *q)
{
    e9p_session *s = q->s;
    const e9p_stat *t = &q->m->u.wstat.stat;
    e9p_fid *f = fid_find(s, q->m->u.wstat.fid);
    if (f == NULL)
        return put_err(q, E9P_E_BADFID);
    if (wstat_is_truncate(t)) {
        const e9p_node *n = node_at(s, f->node);
        if (node_is_dir(s, f->node))
            return put_err(q, E9P_E_WSTAT);
        if (!perm_ok(n, 02u))
            return put_err(q, E9P_E_ACCES);
        {
            int32_t rc = do_truncate(s, n, t->length);
            if (rc < 0)
                return put_err(q, (int)rc);
        }
    } else if (!wstat_is_blank(t)) {
        return put_err(q, E9P_E_WSTAT);
    }
    reply_begin(q, E9P_RWSTAT);
    return put_reply(q);
}
/* ---- Entry point ----------------------------------------------------- */

e9p_result e9p_session_handle(e9p_session *s, const uint8_t *rx, size_t rx_len,
                              uint8_t *tx, size_t tx_cap, size_t *tx_len)
{
    e9p_msg in, out;
    rq q;
    e9p_status st;
    uint32_t limit;

    if (tx_len != NULL)
        *tx_len = 0;
    if (s == NULL || rx == NULL || tx == NULL || tx_len == NULL ||
        tx_cap < s->msize_max)
        return E9P_DROP;

    limit = s->msize ? s->msize : s->msize_max;
    q.s = s;
    q.m = &in;
    q.r = &out;
    q.tx = tx;
    q.txmax = limit;
    q.txlen = tx_len;

    st = e9p_unpack(rx, rx_len, limit, &in);
    if (st != E9P_OK) {
        /* Without a valid size/header there is no tag to answer: framing
         * is lost. Otherwise the stream is intact and we reply Rerror. */
        if (rx_len < E9P_HDR_SIZE || st == E9P_ERR_SIZE || st == E9P_ERR_ARG)
            return E9P_DROP;
        in.tag = (uint16_t)(rx[5] | ((uint16_t)rx[6] << 8));
        return put_err(&q, st == E9P_ERR_TYPE ? E9P_E_NOSYS : E9P_E_PROTO);
    }

    if (in.type == E9P_TVERSION)
        return h_version(&q);
    if (s->msize == 0) /* nothing but Tversion is valid before negotiation */
        return put_err(&q, E9P_E_PROTO);

    switch (in.type) {
    case E9P_TAUTH:   return put_err(&q, E9P_E_NOTSUP);
    case E9P_TATTACH: return h_attach(&q);
    case E9P_TFLUSH:  /* nothing is ever pending yet (max_pending == 0) */
        reply_begin(&q, E9P_RFLUSH);
        return put_reply(&q);
    case E9P_TWALK:   return h_walk(&q);
    case E9P_TOPEN:   return h_open(&q);
    case E9P_TCREATE: return put_err(&q, E9P_E_ACCES);
    case E9P_TREAD:   return h_read(&q);
    case E9P_TWRITE:  return h_write(&q);
    case E9P_TCLUNK:  return h_clunk(&q);
    case E9P_TREMOVE: return h_remove(&q);
    case E9P_TSTAT:   return h_stat(&q);
    case E9P_TWSTAT:  return h_wstat(&q);
    default:          return put_err(&q, E9P_E_PROTO); /* an R-message */
    }
}
