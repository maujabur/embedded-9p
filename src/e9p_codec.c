/* SPDX-License-Identifier: MIT */
/* e9p_codec.c - bounded 9P2000 codec. See include/e9p/e9p_codec.h. */
#include "e9p/e9p_codec.h"

#include <string.h>

/* ---- Bytes not in a stat's fixed part ------------------------------- */

/* Fixed bytes after stat.size[2]: type2 dev4 qid13 mode4 atime4 mtime4
 * length8 = 39; plus four string length prefixes = 8. */
#define STAT_BODY_MIN 47u

const char *e9p_status_name(e9p_status s)
{
    switch (s) {
    case E9P_OK: return "E9P_OK";
    case E9P_ERR_ARG: return "E9P_ERR_ARG";
    case E9P_ERR_SHORT: return "E9P_ERR_SHORT";
    case E9P_ERR_SIZE: return "E9P_ERR_SIZE";
    case E9P_ERR_TYPE: return "E9P_ERR_TYPE";
    case E9P_ERR_TRAILING: return "E9P_ERR_TRAILING";
    case E9P_ERR_STRING: return "E9P_ERR_STRING";
    case E9P_ERR_LIMIT: return "E9P_ERR_LIMIT";
    case E9P_ERR_STAT: return "E9P_ERR_STAT";
    case E9P_ERR_NOSPACE: return "E9P_ERR_NOSPACE";
    case E9P_ERR_ALIGN: return "E9P_ERR_ALIGN";
    case E9P_ERR_TREE: return "E9P_ERR_TREE";
    }
    return "E9P_ERR_UNKNOWN";
}

e9p_str e9p_str_from_cstr(const char *s)
{
    e9p_str r;
    size_t n = s ? strlen(s) : 0;
    r.p = s;
    r.len = (uint16_t)(n > 0xFFFFu ? 0xFFFFu : n);
    return r;
}

/* ---- Reader ---------------------------------------------------------- */

typedef struct {
    const uint8_t *p; /* next unread byte */
    size_t n;         /* bytes remaining */
    e9p_status err;   /* sticky: first error wins */
} rd;

static int rd_need(rd *r, size_t k)
{
    if (r->err != E9P_OK)
        return 0;
    if (r->n < k) {
        r->err = E9P_ERR_SHORT;
        return 0;
    }
    return 1;
}

static uint8_t rd8(rd *r)
{
    uint8_t v;
    if (!rd_need(r, 1))
        return 0;
    v = r->p[0];
    r->p += 1;
    r->n -= 1;
    return v;
}

static uint16_t rd16(rd *r)
{
    uint16_t v;
    if (!rd_need(r, 2))
        return 0;
    v = (uint16_t)(r->p[0] | ((uint16_t)r->p[1] << 8));
    r->p += 2;
    r->n -= 2;
    return v;
}

static uint32_t rd32(rd *r)
{
    uint32_t v;
    if (!rd_need(r, 4))
        return 0;
    v = (uint32_t)r->p[0] | ((uint32_t)r->p[1] << 8) |
        ((uint32_t)r->p[2] << 16) | ((uint32_t)r->p[3] << 24);
    r->p += 4;
    r->n -= 4;
    return v;
}

static uint64_t rd64(rd *r)
{
    uint64_t lo = rd32(r);
    uint64_t hi = rd32(r);
    return lo | (hi << 32);
}

int e9p_utf8_valid(const char *p, size_t len)
{
    const uint8_t *s = (const uint8_t *)p;
    size_t i = 0;
    if (len != 0 && p == NULL)
        return 0;
    while (i < len) {
        uint8_t c = s[i];
        size_t n;
        uint8_t lo = 0x80, hi = 0xBF; /* allowed range of the 2nd byte */
        if (c < 0x80) {
            i++;
            continue;
        }
        if (c >= 0xC2 && c <= 0xDF) {
            n = 1;
        } else if (c >= 0xE0 && c <= 0xEF) {
            n = 2;
            if (c == 0xE0)
                lo = 0xA0; /* no overlong */
            else if (c == 0xED)
                hi = 0x9F; /* no surrogates */
        } else if (c >= 0xF0 && c <= 0xF4) {
            n = 3;
            if (c == 0xF0)
                lo = 0x90; /* no overlong */
            else if (c == 0xF4)
                hi = 0x8F; /* <= U+10FFFF */
        } else {
            return 0; /* stray continuation, C0, C1, F5..FF */
        }
        if (len - i <= n || s[i + 1] < lo || s[i + 1] > hi)
            return 0;
        for (size_t k = 2; k <= n; k++)
            if ((s[i + k] & 0xC0u) != 0x80u)
                return 0;
        i += n + 1;
    }
    return 1;
}

static e9p_str rd_str(rd *r)
{
    e9p_str s;
    uint16_t len = rd16(r);
    s.p = NULL;
    s.len = 0;
    if (!rd_need(r, len))
        return s;
    if (len != 0 && (memchr(r->p, 0, len) != NULL ||
                     !e9p_utf8_valid((const char *)r->p, len))) {
        r->err = E9P_ERR_STRING;
        return s;
    }
    s.p = (const char *)r->p;
    s.len = len;
    r->p += len;
    r->n -= len;
    return s;
}

static e9p_qid rd_qid(rd *r)
{
    e9p_qid q;
    q.type = rd8(r);
    q.version = rd32(r);
    q.path = rd64(r);
    return q;
}

/* Reads one stat structure from r. */
static void rd_stat(rd *r, e9p_stat *st)
{
    rd sub;
    uint16_t size = rd16(r);

    memset(st, 0, sizeof *st);
    if (r->err != E9P_OK)
        return;
    if (size < STAT_BODY_MIN) {
        r->err = E9P_ERR_STAT;
        return;
    }
    if (r->n < size) {
        r->err = E9P_ERR_SHORT;
        return;
    }
    sub.p = r->p;
    sub.n = size;
    sub.err = E9P_OK;

    st->type = rd16(&sub);
    st->dev = rd32(&sub);
    st->qid = rd_qid(&sub);
    st->mode = rd32(&sub);
    st->atime = rd32(&sub);
    st->mtime = rd32(&sub);
    st->length = rd64(&sub);
    st->name = rd_str(&sub);
    st->uid = rd_str(&sub);
    st->gid = rd_str(&sub);
    st->muid = rd_str(&sub);

    if (sub.err == E9P_ERR_SHORT)
        sub.err = E9P_ERR_STAT; /* strings overrun the declared size */
    if (sub.err == E9P_OK && sub.n != 0)
        sub.err = E9P_ERR_STAT; /* declared size larger than contents */
    if (sub.err != E9P_OK) {
        r->err = sub.err;
        return;
    }
    r->p += size;
    r->n -= size;
}

/* ---- Frame size ------------------------------------------------------ */

e9p_status e9p_frame_size(const uint8_t *buf, size_t avail, uint32_t max_frame,
                         uint32_t *size_out)
{
    uint32_t size;

    if (buf == NULL || size_out == NULL)
        return E9P_ERR_ARG;
    if (avail < 4)
        return E9P_ERR_SHORT;
    size = (uint32_t)buf[0] | ((uint32_t)buf[1] << 8) |
           ((uint32_t)buf[2] << 16) | ((uint32_t)buf[3] << 24);
    if (size < E9P_HDR_SIZE || size > max_frame || size > E9P_MAX_FRAME)
        return E9P_ERR_SIZE;
    *size_out = size;
    return E9P_OK;
}

/* ---- Decode ---------------------------------------------------------- */

e9p_status e9p_unpack(const uint8_t *buf, size_t len, uint32_t max_frame,
                      e9p_msg *out)
{
    rd r;
    uint32_t size, i;
    uint32_t count;

    if (buf == NULL || out == NULL)
        return E9P_ERR_ARG;
    memset(out, 0, sizeof *out);

    if (len < E9P_HDR_SIZE)
        return E9P_ERR_SHORT;
    if (len > max_frame || len > E9P_MAX_FRAME)
        return E9P_ERR_SIZE;

    r.p = buf;
    r.n = len;
    r.err = E9P_OK;

    size = rd32(&r);
    if (size != (uint32_t)len)
        return E9P_ERR_SIZE;
    out->type = rd8(&r);
    out->tag = rd16(&r);

    switch (out->type) {
    case E9P_TVERSION:
    case E9P_RVERSION:
        out->u.version.msize = rd32(&r);
        out->u.version.version = rd_str(&r);
        break;
    case E9P_TAUTH:
        out->u.auth.afid = rd32(&r);
        out->u.auth.uname = rd_str(&r);
        out->u.auth.aname = rd_str(&r);
        break;
    case E9P_RAUTH:
        out->u.rauth.aqid = rd_qid(&r);
        break;
    case E9P_TATTACH:
        out->u.attach.fid = rd32(&r);
        out->u.attach.afid = rd32(&r);
        out->u.attach.uname = rd_str(&r);
        out->u.attach.aname = rd_str(&r);
        break;
    case E9P_RATTACH:
        out->u.rattach.qid = rd_qid(&r);
        break;
    case E9P_RERROR:
        out->u.error.ename = rd_str(&r);
        break;
    case E9P_TFLUSH:
        out->u.flush.oldtag = rd16(&r);
        break;
    case E9P_TWALK:
        out->u.walk.fid = rd32(&r);
        out->u.walk.newfid = rd32(&r);
        out->u.walk.nwname = rd16(&r);
        if (r.err == E9P_OK && out->u.walk.nwname > E9P_MAXWELEM) {
            r.err = E9P_ERR_LIMIT;
            break;
        }
        for (i = 0; i < out->u.walk.nwname && r.err == E9P_OK; i++)
            out->u.walk.wname[i] = rd_str(&r);
        break;
    case E9P_RWALK:
        out->u.rwalk.nwqid = rd16(&r);
        if (r.err == E9P_OK && out->u.rwalk.nwqid > E9P_MAXWELEM) {
            r.err = E9P_ERR_LIMIT;
            break;
        }
        for (i = 0; i < out->u.rwalk.nwqid && r.err == E9P_OK; i++)
            out->u.rwalk.wqid[i] = rd_qid(&r);
        break;
    case E9P_TOPEN:
        out->u.open.fid = rd32(&r);
        out->u.open.mode = rd8(&r);
        break;
    case E9P_ROPEN:
    case E9P_RCREATE:
        out->u.ropen.qid = rd_qid(&r);
        out->u.ropen.iounit = rd32(&r);
        break;
    case E9P_TCREATE:
        out->u.create.fid = rd32(&r);
        out->u.create.name = rd_str(&r);
        out->u.create.perm = rd32(&r);
        out->u.create.mode = rd8(&r);
        break;
    case E9P_TREAD:
        out->u.read.fid = rd32(&r);
        out->u.read.offset = rd64(&r);
        out->u.read.count = rd32(&r);
        break;
    case E9P_RREAD:
        count = rd32(&r);
        if (r.err == E9P_OK && r.n != count) {
            r.err = r.n < count ? E9P_ERR_SHORT : E9P_ERR_TRAILING;
            break;
        }
        out->u.rread.count = count;
        out->u.rread.data = r.p;
        r.p += count;
        r.n -= count;
        break;
    case E9P_TWRITE:
        out->u.write.fid = rd32(&r);
        out->u.write.offset = rd64(&r);
        count = rd32(&r);
        if (r.err == E9P_OK && r.n != count) {
            r.err = r.n < count ? E9P_ERR_SHORT : E9P_ERR_TRAILING;
            break;
        }
        out->u.write.count = count;
        out->u.write.data = r.p;
        r.p += count;
        r.n -= count;
        break;
    case E9P_RWRITE:
        out->u.rwrite.count = rd32(&r);
        break;
    case E9P_TCLUNK:
    case E9P_TREMOVE:
    case E9P_TSTAT:
        out->u.clunk.fid = rd32(&r);
        break;
    case E9P_RSTAT:
    case E9P_TWSTAT: {
        e9p_stat *st = (out->type == E9P_RSTAT) ? &out->u.rstat.stat
                                                 : &out->u.wstat.stat;
        uint16_t n;
        if (out->type == E9P_TWSTAT)
            out->u.wstat.fid = rd32(&r);
        n = rd16(&r);
        if (r.err != E9P_OK)
            break;
        if (r.n != n) {
            r.err = r.n < n ? E9P_ERR_SHORT : E9P_ERR_TRAILING;
            break;
        }
        rd_stat(&r, st);
        /* outer n must be exactly the stat's own size[2] + body */
        if (r.err == E9P_OK && r.n != 0)
            r.err = E9P_ERR_STAT;
        break;
    }
    case E9P_RFLUSH:
    case E9P_RCLUNK:
    case E9P_RREMOVE:
    case E9P_RWSTAT:
        break;
    default:
        return E9P_ERR_TYPE;
    }

    if (r.err != E9P_OK)
        return r.err;
    if (r.n != 0)
        return E9P_ERR_TRAILING;
    return E9P_OK;
}

e9p_status e9p_stat_unpack(const uint8_t *buf, size_t len, e9p_stat *out,
                           size_t *consumed)
{
    rd r;

    if (buf == NULL || out == NULL || consumed == NULL)
        return E9P_ERR_ARG;
    r.p = buf;
    r.n = len;
    r.err = E9P_OK;
    rd_stat(&r, out);
    if (r.err != E9P_OK)
        return r.err;
    *consumed = len - r.n;
    return E9P_OK;
}

/* ---- Writer ---------------------------------------------------------- */

typedef struct {
    uint8_t *p;
    size_t cap;
    size_t pos;
    e9p_status err;
} wr;

static uint8_t *wr_need(wr *w, size_t k)
{
    uint8_t *dst;
    if (w->err != E9P_OK)
        return NULL;
    if (k > w->cap - w->pos) {
        w->err = E9P_ERR_NOSPACE;
        return NULL;
    }
    dst = w->p + w->pos;
    w->pos += k;
    return dst;
}

static void wr8(wr *w, uint8_t v)
{
    uint8_t *d = wr_need(w, 1);
    if (d)
        d[0] = v;
}

static void wr16(wr *w, uint16_t v)
{
    uint8_t *d = wr_need(w, 2);
    if (d) {
        d[0] = (uint8_t)v;
        d[1] = (uint8_t)(v >> 8);
    }
}

static void wr32(wr *w, uint32_t v)
{
    uint8_t *d = wr_need(w, 4);
    if (d) {
        d[0] = (uint8_t)v;
        d[1] = (uint8_t)(v >> 8);
        d[2] = (uint8_t)(v >> 16);
        d[3] = (uint8_t)(v >> 24);
    }
}

static void wr64(wr *w, uint64_t v)
{
    wr32(w, (uint32_t)v);
    wr32(w, (uint32_t)(v >> 32));
}

static void wr_str(wr *w, e9p_str s)
{
    uint8_t *d;
    if (w->err != E9P_OK)
        return;
    if (s.len != 0) {
        if (s.p == NULL) {
            w->err = E9P_ERR_ARG;
            return;
        }
        if (memchr(s.p, 0, s.len) != NULL || !e9p_utf8_valid(s.p, s.len)) {
            w->err = E9P_ERR_STRING;
            return;
        }
    }
    wr16(w, s.len);
    d = wr_need(w, s.len);
    if (d && s.len)
        memmove(d, s.p, s.len);
}

static void wr_qid(wr *w, const e9p_qid *q)
{
    wr8(w, q->type);
    wr32(w, q->version);
    wr64(w, q->path);
}

static void wr_bytes(wr *w, const uint8_t *data, uint32_t count)
{
    uint8_t *d;
    if (count != 0 && data == NULL) {
        if (w->err == E9P_OK)
            w->err = E9P_ERR_ARG;
        return;
    }
    d = wr_need(w, count);
    if (d && count)
        memmove(d, data, count); /* data may alias the output buffer */
}

size_t e9p_stat_size(const e9p_stat *st)
{
    return 2u + STAT_BODY_MIN + (size_t)st->name.len + st->uid.len +
           st->gid.len + st->muid.len;
}

static void wr_stat(wr *w, const e9p_stat *st)
{
    size_t total = e9p_stat_size(st);
    /* 4 strings of up to 65535 bytes can exceed the 16-bit size[2]. */
    if (total - 2u > 0xFFFFu) {
        if (w->err == E9P_OK)
            w->err = E9P_ERR_STAT;
        return;
    }
    wr16(w, (uint16_t)(total - 2u));
    wr16(w, st->type);
    wr32(w, st->dev);
    wr_qid(w, &st->qid);
    wr32(w, st->mode);
    wr32(w, st->atime);
    wr32(w, st->mtime);
    wr64(w, st->length);
    wr_str(w, st->name);
    wr_str(w, st->uid);
    wr_str(w, st->gid);
    wr_str(w, st->muid);
}

e9p_status e9p_stat_pack(uint8_t *buf, size_t cap, const e9p_stat *st,
                         size_t *len_out)
{
    wr w;
    if (buf == NULL || st == NULL || len_out == NULL)
        return E9P_ERR_ARG;
    w.p = buf;
    w.cap = cap;
    w.pos = 0;
    w.err = E9P_OK;
    wr_stat(&w, st);
    if (w.err != E9P_OK)
        return w.err;
    *len_out = w.pos;
    return E9P_OK;
}

/* ---- Encode ---------------------------------------------------------- */

e9p_status e9p_pack(uint8_t *buf, size_t cap, const e9p_msg *m, size_t *len_out)
{
    wr w;
    uint32_t i;

    if (buf == NULL || m == NULL || len_out == NULL)
        return E9P_ERR_ARG;

    w.p = buf;
    w.cap = cap > E9P_MAX_FRAME ? E9P_MAX_FRAME : cap;
    w.pos = 0;
    w.err = E9P_OK;

    wr32(&w, 0); /* size, patched below */
    wr8(&w, m->type);
    wr16(&w, m->tag);

    switch (m->type) {
    case E9P_TVERSION:
    case E9P_RVERSION:
        wr32(&w, m->u.version.msize);
        wr_str(&w, m->u.version.version);
        break;
    case E9P_TAUTH:
        wr32(&w, m->u.auth.afid);
        wr_str(&w, m->u.auth.uname);
        wr_str(&w, m->u.auth.aname);
        break;
    case E9P_RAUTH:
        wr_qid(&w, &m->u.rauth.aqid);
        break;
    case E9P_TATTACH:
        wr32(&w, m->u.attach.fid);
        wr32(&w, m->u.attach.afid);
        wr_str(&w, m->u.attach.uname);
        wr_str(&w, m->u.attach.aname);
        break;
    case E9P_RATTACH:
        wr_qid(&w, &m->u.rattach.qid);
        break;
    case E9P_RERROR:
        wr_str(&w, m->u.error.ename);
        break;
    case E9P_TFLUSH:
        wr16(&w, m->u.flush.oldtag);
        break;
    case E9P_TWALK:
        if (m->u.walk.nwname > E9P_MAXWELEM)
            return E9P_ERR_LIMIT;
        wr32(&w, m->u.walk.fid);
        wr32(&w, m->u.walk.newfid);
        wr16(&w, m->u.walk.nwname);
        for (i = 0; i < m->u.walk.nwname; i++)
            wr_str(&w, m->u.walk.wname[i]);
        break;
    case E9P_RWALK:
        if (m->u.rwalk.nwqid > E9P_MAXWELEM)
            return E9P_ERR_LIMIT;
        wr16(&w, m->u.rwalk.nwqid);
        for (i = 0; i < m->u.rwalk.nwqid; i++)
            wr_qid(&w, &m->u.rwalk.wqid[i]);
        break;
    case E9P_TOPEN:
        wr32(&w, m->u.open.fid);
        wr8(&w, m->u.open.mode);
        break;
    case E9P_ROPEN:
    case E9P_RCREATE:
        wr_qid(&w, &m->u.ropen.qid);
        wr32(&w, m->u.ropen.iounit);
        break;
    case E9P_TCREATE:
        wr32(&w, m->u.create.fid);
        wr_str(&w, m->u.create.name);
        wr32(&w, m->u.create.perm);
        wr8(&w, m->u.create.mode);
        break;
    case E9P_TREAD:
        wr32(&w, m->u.read.fid);
        wr64(&w, m->u.read.offset);
        wr32(&w, m->u.read.count);
        break;
    case E9P_RREAD:
        wr32(&w, m->u.rread.count);
        wr_bytes(&w, m->u.rread.data, m->u.rread.count);
        break;
    case E9P_TWRITE:
        wr32(&w, m->u.write.fid);
        wr64(&w, m->u.write.offset);
        wr32(&w, m->u.write.count);
        wr_bytes(&w, m->u.write.data, m->u.write.count);
        break;
    case E9P_RWRITE:
        wr32(&w, m->u.rwrite.count);
        break;
    case E9P_TCLUNK:
    case E9P_TREMOVE:
    case E9P_TSTAT:
        wr32(&w, m->u.clunk.fid);
        break;
    case E9P_RSTAT:
        wr16(&w, (uint16_t)e9p_stat_size(&m->u.rstat.stat));
        if (e9p_stat_size(&m->u.rstat.stat) > 0xFFFFu)
            return E9P_ERR_STAT;
        wr_stat(&w, &m->u.rstat.stat);
        break;
    case E9P_TWSTAT:
        wr32(&w, m->u.wstat.fid);
        if (e9p_stat_size(&m->u.wstat.stat) > 0xFFFFu)
            return E9P_ERR_STAT;
        wr16(&w, (uint16_t)e9p_stat_size(&m->u.wstat.stat));
        wr_stat(&w, &m->u.wstat.stat);
        break;
    case E9P_RFLUSH:
    case E9P_RCLUNK:
    case E9P_RREMOVE:
    case E9P_RWSTAT:
        break;
    default:
        return E9P_ERR_TYPE;
    }

    if (w.err != E9P_OK)
        return w.err;

    /* patch size[4] */
    w.p[0] = (uint8_t)w.pos;
    w.p[1] = (uint8_t)(w.pos >> 8);
    w.p[2] = (uint8_t)(w.pos >> 16);
    w.p[3] = (uint8_t)(w.pos >> 24);
    *len_out = w.pos;
    return E9P_OK;
}
