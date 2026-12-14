/* SPDX-License-Identifier: MIT */
/*
 * e9p_codec.h - bounded, allocation-free 9P2000 message codec.
 *
 * STATUS: first public interface of the portable core (issue #1). It is
 * unstable until the first tagged release; changes are recorded in
 * docs/interfaces.md.
 *
 * Properties
 *  - Pure C99. No libc beyond <stdint.h>, <stddef.h>, <string.h>.
 *  - No dynamic allocation, no global state, no I/O, no threads. Re-entrant.
 *  - Decoding is zero-copy: strings and data in a decoded e9p_msg point
 *    INTO the caller's input buffer and are valid only while it is.
 *  - Decoding is strict: a frame is accepted only if its size field equals
 *    the supplied length, every field fits, and no byte is left over.
 *    Consequently pack(unpack(x)) == x for every accepted frame
 *    (canonical encoding); the test-suite checks this property.
 *  - Wire format is little-endian, independent of host endianness.
 *
 * Scope
 *  The codec checks WIRE well-formedness only. Protocol semantics (fid and
 *  tag lifecycles, msize negotiation, '/' in walk names, permissions) belong
 *  to the state machine above it.
 *
 * Protocol dialect: plain 9P2000 only. 9P2000.u and 9P2000.L messages are
 * not decoded (Tauth/Tattach carry no n_uname, stat carries no extension).
 */
#ifndef E9P_CODEC_H
#define E9P_CODEC_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ---- Protocol constants -------------------------------------------- */

#define E9P_NOTAG ((uint16_t)0xFFFF)
#define E9P_NOFID ((uint32_t)0xFFFFFFFFu)
#define E9P_MAXWELEM 16 /* fixed by the 9P2000 specification */

/* size[4] type[1] tag[2] */
#define E9P_HDR_SIZE 7u
/* Offset of data[] in Rread (hdr + count[4]) and Twrite (hdr + fid[4]
 * offset[8] count[4]); lets a provider read directly into the tx buffer. */
#define E9P_RREAD_DATA_OFF 11u
#define E9P_TWRITE_DATA_OFF 23u
/* Smallest msize v9fs accepts (net/9p/client.c: "msize < 4096"). */
#define E9P_MIN_MSIZE_LINUX 4096u

/* Largest frame the codec will ever accept or produce, regardless of the
 * negotiated msize. Keeps all u32 arithmetic far from overflow. */
#define E9P_MAX_FRAME 0x00FFFFFFu

/* Message types. T-messages are even, R-messages are T+1. */
enum e9p_type {
    E9P_TVERSION = 100, E9P_RVERSION = 101,
    E9P_TAUTH = 102,    E9P_RAUTH = 103,
    E9P_TATTACH = 104,  E9P_RATTACH = 105,
    /* 106 (Terror) does not exist on the wire; Rerror is only an R. */
    E9P_RERROR = 107,
    E9P_TFLUSH = 108,   E9P_RFLUSH = 109,
    E9P_TWALK = 110,    E9P_RWALK = 111,
    E9P_TOPEN = 112,    E9P_ROPEN = 113,
    E9P_TCREATE = 114,  E9P_RCREATE = 115,
    E9P_TREAD = 116,    E9P_RREAD = 117,
    E9P_TWRITE = 118,   E9P_RWRITE = 119,
    E9P_TCLUNK = 120,   E9P_RCLUNK = 121,
    E9P_TREMOVE = 122,  E9P_RREMOVE = 123,
    E9P_TSTAT = 124,    E9P_RSTAT = 125,
    E9P_TWSTAT = 126,   E9P_RWSTAT = 127
};

/* Qid type bits (also the high byte of stat mode). */
#define E9P_QTDIR 0x80u
#define E9P_QTAPPEND 0x40u
#define E9P_QTEXCL 0x20u
#define E9P_QTAUTH 0x08u
#define E9P_QTFILE 0x00u

/* Stat mode bits. */
#define E9P_DMDIR 0x80000000u
#define E9P_DMAPPEND 0x40000000u
#define E9P_DMEXCL 0x20000000u
#define E9P_DMAUTH 0x08000000u

/* Open mode (Topen / Tcreate). */
#define E9P_OREAD 0
#define E9P_OWRITE 1
#define E9P_ORDWR 2
#define E9P_OEXEC 3
#define E9P_OTRUNC 0x10
#define E9P_ORCLOSE 0x40

/* ---- Status codes --------------------------------------------------- */

typedef enum e9p_status {
    E9P_OK = 0,
    E9P_ERR_ARG,      /* NULL or inconsistent argument (caller bug)        */
    E9P_ERR_SHORT,    /* frame ends before the message does                */
    E9P_ERR_SIZE,     /* size field != length, < header, or > E9P_MAX_FRAME*/
    E9P_ERR_TYPE,     /* unknown or unsupported message type               */
    E9P_ERR_TRAILING, /* bytes left after the last field                   */
    E9P_ERR_STRING,   /* string contains NUL or is not well-formed UTF-8   */
    E9P_ERR_LIMIT,    /* nwname/nwqid > E9P_MAXWELEM                       */
    E9P_ERR_STAT,     /* stat internal size inconsistent                   */
    E9P_ERR_NOSPACE,  /* output/session memory too small                   */
    E9P_ERR_ALIGN,    /* caller-provided memory is misaligned (session)    */
    E9P_ERR_TREE      /* invalid static resource tree (session init)       */
} e9p_status;

/* Strict UTF-8 validation (RFC 3629): rejects truncated sequences, stray
 * continuation bytes, overlong forms (C0, C1, E0 80..9F, F0 80..8F),
 * surrogates (U+D800..DFFF) and codepoints above U+10FFFF. Noncharacters
 * such as U+FFFE are accepted. NUL (0x00) is valid UTF-8 here; the codec
 * rejects NUL separately. Returns 1 if valid (also for len == 0), else 0.
 * Applied by the codec to every 9P string (version, uname, aname, wname,
 * ename, names and owners in stat, Tcreate name), both when decoding and
 * when packing, and by e9p_session_init to provider node names and owner.
 * It is NOT applied to binary payloads (Tread/Twrite/Rread data). */
int e9p_utf8_valid(const char *p, size_t len);

/* Short constant name for diagnostics ("E9P_ERR_SHORT"). Never NULL. */
const char *e9p_status_name(e9p_status s);

/* ---- Value types ----------------------------------------------------- */

/* Counted string. NOT NUL-terminated. When decoded, p points into the
 * input frame. When packing, p may be NULL only if len == 0. */
typedef struct e9p_str {
    const char *p;
    uint16_t len;
} e9p_str;

/* Convenience: wrap a NUL-terminated C string (truncates at 65535). */
e9p_str e9p_str_from_cstr(const char *s);

typedef struct e9p_qid {
    uint8_t type;
    uint32_t version;
    uint64_t path;
} e9p_qid;

typedef struct e9p_stat {
    uint16_t type;
    uint32_t dev;
    e9p_qid qid;
    uint32_t mode;
    uint32_t atime;
    uint32_t mtime;
    uint64_t length;
    e9p_str name, uid, gid, muid;
} e9p_stat;

/* Decoded / to-be-encoded message. Which union member is valid is selected
 * by `type`. Fields not listed for a type are not used. */
typedef struct e9p_msg {
    uint8_t type; /* enum e9p_type */
    uint16_t tag;
    union {
        struct { uint32_t msize; e9p_str version; } version;   /* T/Rversion */
        struct { uint32_t afid; e9p_str uname, aname; } auth;  /* Tauth */
        struct { e9p_qid aqid; } rauth;                        /* Rauth */
        struct { uint32_t fid, afid; e9p_str uname, aname; } attach; /* Tattach */
        struct { e9p_qid qid; } rattach;                       /* Rattach */
        struct { e9p_str ename; } error;                       /* Rerror */
        struct { uint16_t oldtag; } flush;                     /* Tflush */
        struct {                                               /* Twalk */
            uint32_t fid, newfid;
            uint16_t nwname;
            e9p_str wname[E9P_MAXWELEM];
        } walk;
        struct {                                               /* Rwalk */
            uint16_t nwqid;
            e9p_qid wqid[E9P_MAXWELEM];
        } rwalk;
        struct { uint32_t fid; uint8_t mode; } open;           /* Topen */
        struct { e9p_qid qid; uint32_t iounit; } ropen;        /* Ropen, Rcreate */
        struct { uint32_t fid; e9p_str name; uint32_t perm; uint8_t mode; } create;
        struct { uint32_t fid; uint64_t offset; uint32_t count; } read; /* Tread */
        struct { uint32_t count; const uint8_t *data; } rread; /* Rread */
        struct {                                               /* Twrite */
            uint32_t fid;
            uint64_t offset;
            uint32_t count;
            const uint8_t *data;
        } write;
        struct { uint32_t count; } rwrite;                     /* Rwrite */
        struct { uint32_t fid; } clunk;  /* Tclunk, Tremove, Tstat */
        struct { e9p_stat stat; } rstat;                       /* Rstat */
        struct { uint32_t fid; e9p_stat stat; } wstat;         /* Twstat */
        /* Rflush, Rclunk, Rremove, Rwstat carry no body. */
    } u;
} e9p_msg;

/* ---- Framing helper -------------------------------------------------- */

/* Given the first E9P_HDR_SIZE bytes (or more) of a frame, return its total
 * size. Intended for the transport: read 4 bytes (or 7), call this, then
 * read the rest. `max_frame` is the negotiated msize (or the pre-negotiation
 * bound). Does not look at the type.
 *   E9P_ERR_SHORT  fewer than 4 bytes supplied
 *   E9P_ERR_SIZE   size < E9P_HDR_SIZE or size > max_frame or > E9P_MAX_FRAME
 * Only the 4-byte size field is required; a caller that has only those 4
 * bytes may use this. */
e9p_status e9p_frame_size(const uint8_t *buf, size_t avail,
                          uint32_t max_frame, uint32_t *size_out);

/* ---- Decode ---------------------------------------------------------- */

/* Decode exactly one complete frame in buf[0..len). `max_frame` additionally
 * bounds len (pass the negotiated msize). On any error `out` is left in an
 * unspecified but memory-safe state and must not be used.
 * Accepts both T- and R-messages; the server core rejects R-messages. */
e9p_status e9p_unpack(const uint8_t *buf, size_t len, uint32_t max_frame,
                      e9p_msg *out);

/* Decode a single stat structure (as found in directory data). `*consumed`
 * receives the bytes used. Extra bytes after the stat are allowed here so a
 * client/test can iterate directory data. */
e9p_status e9p_stat_unpack(const uint8_t *buf, size_t len, e9p_stat *out,
                           size_t *consumed);

/* ---- Encode ---------------------------------------------------------- */

/* Encode `msg` into buf[0..cap). On success *len_out = frame length.
 * Returns E9P_ERR_NOSPACE (without partial-write guarantees) if it does not
 * fit in `cap` or exceeds E9P_MAX_FRAME. For Rread/Twrite, msg->u.*.data may
 * alias buf at E9P_RREAD_DATA_OFF / E9P_TWRITE_DATA_OFF (provider read
 * straight into the tx buffer); overlapping copies are handled. */
e9p_status e9p_pack(uint8_t *buf, size_t cap, const e9p_msg *msg,
                    size_t *len_out);

/* Size in bytes of the stat structure when encoded for directory data
 * (includes its own leading size[2]). Always >= E9P_STAT_MIN_SIZE. */
#define E9P_STAT_MIN_SIZE 49u
size_t e9p_stat_size(const e9p_stat *st);

/* Encode one stat structure (no outer n[2]). Used to build directory
 * read data. */
e9p_status e9p_stat_pack(uint8_t *buf, size_t cap, const e9p_stat *st,
                         size_t *len_out);

#ifdef __cplusplus
}
#endif

#endif /* E9P_CODEC_H */
