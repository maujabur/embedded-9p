/* SPDX-License-Identifier: MIT */
/* Hand-built 9P2000 frames for the embedded tests. They are written from the
 * wire format (size[4] type[1] tag[2] body, little endian), not produced by
 * the project's own packer, so a symmetric bug in the codec cannot hide. */
#ifndef E9P_TEST_FRAMES_H
#define E9P_TEST_FRAMES_H

#include <stddef.h>
#include <stdint.h>
#include <string.h>

typedef struct fb {
    uint8_t b[9000];
    size_t n;
} fb;

static void fb_begin(fb *f, uint8_t type, uint16_t tag)
{
    memset(f->b, 0, 7);
    f->b[4] = type;
    f->b[5] = (uint8_t)tag;
    f->b[6] = (uint8_t)(tag >> 8);
    f->n = 7;
}
static void fb_u8(fb *f, uint32_t v) { f->b[f->n++] = (uint8_t)v; }
static void fb_u16(fb *f, uint32_t v) { fb_u8(f, v); fb_u8(f, v >> 8); }
static void fb_u32(fb *f, uint32_t v) { fb_u16(f, v); fb_u16(f, v >> 16); }
static void fb_u64(fb *f, uint64_t v) { fb_u32(f, (uint32_t)v); fb_u32(f, (uint32_t)(v >> 32)); }
static void fb_str(fb *f, const char *s)
{
    size_t l = strlen(s);
    fb_u16(f, (uint32_t)l);
    memcpy(f->b + f->n, s, l);
    f->n += l;
}
static void fb_bytes(fb *f, const void *p, size_t l)
{
    memcpy(f->b + f->n, p, l);
    f->n += l;
}
static size_t fb_end(fb *f)
{
    uint32_t n = (uint32_t)f->n;
    f->b[0] = (uint8_t)n;
    f->b[1] = (uint8_t)(n >> 8);
    f->b[2] = (uint8_t)(n >> 16);
    f->b[3] = (uint8_t)(n >> 24);
    return f->n;
}

#define NOFID_ 0xffffffffu

static size_t t_version(fb *f, uint32_t msize)
{
    fb_begin(f, 100, 0xffff);
    fb_u32(f, msize);
    fb_str(f, "9P2000");
    return fb_end(f);
}
static size_t t_attach(fb *f, uint16_t tag, uint32_t fid)
{
    fb_begin(f, 104, tag);
    fb_u32(f, fid);
    fb_u32(f, NOFID_);
    fb_str(f, "u");
    fb_str(f, "");
    return fb_end(f);
}
static size_t t_walk1(fb *f, uint16_t tag, uint32_t fid, uint32_t newfid,
                      const char *name)
{
    fb_begin(f, 110, tag);
    fb_u32(f, fid);
    fb_u32(f, newfid);
    fb_u16(f, 1);
    fb_str(f, name);
    return fb_end(f);
}
static size_t t_walk2(fb *f, uint16_t tag, uint32_t fid, uint32_t newfid,
                      const char *a, const char *b)
{
    fb_begin(f, 110, tag);
    fb_u32(f, fid);
    fb_u32(f, newfid);
    fb_u16(f, 2);
    fb_str(f, a);
    fb_str(f, b);
    return fb_end(f);
}
static size_t t_open(fb *f, uint16_t tag, uint32_t fid, uint8_t mode)
{
    fb_begin(f, 112, tag);
    fb_u32(f, fid);
    fb_u8(f, mode);
    return fb_end(f);
}
static size_t t_read(fb *f, uint16_t tag, uint32_t fid, uint64_t off,
                     uint32_t count)
{
    fb_begin(f, 116, tag);
    fb_u32(f, fid);
    fb_u64(f, off);
    fb_u32(f, count);
    return fb_end(f);
}
static size_t t_write(fb *f, uint16_t tag, uint32_t fid, uint64_t off,
                      const void *d, uint32_t count)
{
    fb_begin(f, 118, tag);
    fb_u32(f, fid);
    fb_u64(f, off);
    fb_u32(f, count);
    fb_bytes(f, d, count);
    return fb_end(f);
}
static size_t t_clunk(fb *f, uint16_t tag, uint32_t fid)
{
    fb_begin(f, 120, tag);
    fb_u32(f, fid);
    return fb_end(f);
}

static uint32_t rd32(const uint8_t *p)
{
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 |
           (uint32_t)p[3] << 24;
}

#endif
