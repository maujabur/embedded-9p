/* SPDX-License-Identifier: MIT */
#include "board/e9p_board.h"

#include <string.h>

enum { N_ROOT, N_VERSION, N_STATUS, N_GPIO, N_LED, N_LED_REQ, N_LED_APP, N_BUTTON };

#define DIR_RX (E9P_DMDIR | 0555)

static const e9p_node nodes[] = {
    [N_ROOT]    = {"/",             DIR_RX, 0,      N_ROOT,    0},
    [N_VERSION] = {"version",       0444,   N_ROOT, N_VERSION, 0},
    [N_STATUS]  = {"status",        0444,   N_ROOT, N_STATUS,  0},
    [N_GPIO]    = {"gpio",          DIR_RX, N_ROOT, N_GPIO,    0},
    [N_LED]     = {"led",           0666,   N_GPIO, N_LED,     E9P_NF_CMD},
    [N_LED_REQ] = {"led_requested", 0444,   N_GPIO, N_LED_REQ, 0},
    [N_LED_APP] = {"led_applied",   0444,   N_GPIO, N_LED_APP, 0},
    [N_BUTTON]  = {"button",        0444,   N_GPIO, N_BUTTON,  0},
};

/* ---- text without printf ----------------------------------------------- */
/* No printf family: the output has fixed widths, and %u/%llu differ between
 * the libcs of the supported SDKs (newlib in ESP-IDF 5.5, picolibc in 6.0). */

typedef struct out {
    char *p;
    size_t cap, len;
} out;

static void put_c(out *o, char c)
{
    if (o->len < o->cap)
        o->p[o->len] = c;
    o->len++; /* keeps counting past the end: caller checks for truncation */
}

static void put_s(out *o, const char *s)
{
    for (; *s; s++)
        put_c(o, *s);
}

/* Printable ASCII only: the tree and the core require UTF-8, and a version
 * string must never be able to inject control characters. */
static void put_clean(out *o, const char *s)
{
    for (; s && *s; s++)
        put_c(o, (*s >= 0x20 && *s < 0x7f) ? *s : '?');
}

/* v in decimal, zero padded to `width` (at most 10); wider values keep the
 * low digits. */
static void put_dec(out *o, uint32_t v, unsigned width)
{
    char d[10];
    unsigned i;
    if (width > sizeof d)
        width = sizeof d;
    for (i = width; i > 0; i--) {
        d[i - 1] = (char)('0' + v % 10u);
        v /= 10u;
    }
    for (i = 0; i < width; i++)
        put_c(o, d[i]);
}

static void put_free_dec(out *o, uint32_t v)
{
    char d[10];
    unsigned n = 0;
    do {
        d[n++] = (char)('0' + v % 10u);
        v /= 10u;
    } while (v && n < sizeof d);
    while (n)
        put_c(o, d[--n]);
}

static char state_char(int v)
{
    return v == 0 ? '0' : v == 1 ? '1' : '?';
}

/* ---- status ------------------------------------------------------------ */

static uint32_t uptime_s(const e9p_board *b)
{
    uint64_t now = b->port.now_ms(b->port.ctx);
    uint64_t d = now >= b->t0_ms ? now - b->t0_ms : 0;
    return (uint32_t)((d / 1000u) % 100000000u);
}

size_t e9p_board_status_text(const e9p_board *b, char *out_buf)
{
    out o;
    o.p = out_buf;
    o.cap = E9P_BOARD_STATUS_LEN;
    o.len = 0;
    put_s(&o, "up=");
    put_dec(&o, uptime_s(b), 8);
    put_s(&o, "s led_req=");
    put_c(&o, state_char(b->req_led));
    put_s(&o, " led_app=");
    put_c(&o, state_char(b->app_led));
    put_s(&o, " led_cnf=");
    put_c(&o, state_char(b->conf_led));
    put_s(&o, " out=");
    put_c(&o, b->out_state == E9P_BOARD_OUT_ISOLATED ? 'I'
            : b->inflight ? 'P'
            : b->out_state == E9P_BOARD_OUT_UP ? 'U' : '-');
    put_s(&o, " btn=");
    put_c(&o, state_char(b->obs_button));
    put_s(&o, " wr_ok=");
    put_dec(&o, b->writes_ok % 1000000u, 6);
    put_s(&o, " wr_bad=");
    put_dec(&o, b->writes_bad % 1000000u, 6);
    put_s(&o, " ap_rej=");
    put_dec(&o, b->apply_refused % 1000000u, 6);
    put_c(&o, '\n');
    return E9P_BOARD_STATUS_LEN; /* fixed by construction; see test_board */
}

/* ---- provider ---------------------------------------------------------- */

static int32_t slice(const char *src, size_t len, uint64_t off, uint8_t *buf,
                     uint32_t count)
{
    size_t n;
    if (off >= len)
        return 0;
    n = len - (size_t)off;
    if (n > count)
        n = count;
    memcpy(buf, src + off, n);
    return (int32_t)n;
}

static int32_t p_read(void *ctx, const e9p_node *n, uint64_t off, uint8_t *buf,
                      uint32_t count)
{
    const e9p_board *b = ctx;
    char two[2];
    two[1] = '\n';
    switch (n->app_id) {
    case N_VERSION:
        return slice(b->version_text, b->version_len, off, buf, count);
    case N_STATUS: {
        char tmp[E9P_BOARD_STATUS_LEN];
        size_t len = e9p_board_status_text(b, tmp);
        return slice(tmp, len, off, buf, count);
    }
    case N_LED: /* CONFIRMED, never the command or the application */
        two[0] = state_char(b->conf_led);
        return slice(two, 2, off, buf, count);
    case N_LED_REQ:
        two[0] = state_char(b->req_led);
        return slice(two, 2, off, buf, count);
    case N_LED_APP:
        two[0] = state_char(b->app_led);
        return slice(two, 2, off, buf, count);
    case N_BUTTON:
        two[0] = state_char(b->obs_button);
        return slice(two, 2, off, buf, count);
    default:
        return -E9P_E_NOSYS;
    }
}

/* Validate first, change state after: a refused write changes nothing. The
 * callback only records the request; the hardware is touched by poll(). */
static int32_t p_write(void *ctx, const e9p_node *n, uint64_t off,
                       const uint8_t *buf, uint32_t count)
{
    e9p_board *b = ctx;
    (void)off; /* instantaneous state: the offset carries no meaning */
    if (n->app_id != N_LED)
        return -E9P_E_NOSYS;
    if (count < 1 || count > 2 || (buf[0] != '0' && buf[0] != '1') ||
        (count == 2 && buf[1] != '\n')) {
        b->writes_bad++;
        return -E9P_E_INVAL;
    }
    b->req_led = (int8_t)(buf[0] == '1');
    b->apply_pending = 1;
    b->writes_ok++;
    return (int32_t)count;
}

static uint64_t p_length(void *ctx, const e9p_node *n)
{
    const e9p_board *b = ctx;
    switch (n->app_id) {
    case N_VERSION: return b->version_len;
    case N_STATUS: return E9P_BOARD_STATUS_LEN;
    case N_LED:
    case N_LED_REQ:
    case N_LED_APP:
    case N_BUTTON: return 2;
    default: return 0;
    }
}

/* No open, clunk or truncate: nothing to acquire; led is E9P_NF_CMD (truncate
 * to 0 is a no-op) and every other file refuses truncation, which is correct
 * for read-only content. */
const e9p_provider e9p_board_provider = {
    nodes, (uint16_t)(sizeof nodes / sizeof nodes[0]), "e9p",
    p_read, p_write, NULL, NULL, NULL, p_length,
};

/* ---- init and poll ----------------------------------------------------- */

int e9p_board_init(e9p_board *b, const e9p_board_port *port,
                   const e9p_board_info *info)
{
    out o;
    if (!b || !port || !port->now_ms || !info)
        return -1;
    memset(b, 0, sizeof *b);
    b->port = *port;
    b->t0_ms = port->now_ms(port->ctx);
    b->req_led = -1;
    b->app_led = -1;
    b->conf_led = -1;
    b->obs_button = -1;

    o.p = b->version_text;
    o.cap = sizeof b->version_text;
    o.len = 0;
    put_s(&o, "embedded-9p esp32 ");
    put_clean(&o, info->fw_version);
    put_s(&o, "\nprotocol=9P2000 msize=");
    put_free_dec(&o, info->msize);
    put_s(&o, " fids=");
    put_free_dec(&o, info->max_fids);
    put_s(&o, "\nsdk=");
    put_clean(&o, info->sdk_version);
    put_c(&o, '\n');
    if (o.len > sizeof b->version_text) {
        /* Too long: keep a valid, newline-terminated prefix. */
        o.len = sizeof b->version_text;
        b->version_text[o.len - 1] = '\n';
    }
    b->version_len = (uint16_t)o.len;
    return 0;
}

void e9p_board_poll(e9p_board *b)
{
    int applied_now = 0;
    /* 1. The application in flight, if any: only ITS outcome can change the
     * applied layer, and it carries the value it was started with. */
    if (b->inflight) {
        int rc = b->port.apply_poll ? b->port.apply_poll(b->port.ctx)
                                    : E9P_BOARD_APPLY_FAILED;
        if (rc == E9P_BOARD_APPLY_OK) {
            b->inflight = 0;
            b->app_led = b->inflight_val;
            applied_now = 1;
        } else if (rc != E9P_BOARD_APPLY_PENDING) {
            b->inflight = 0;          /* failed or timed out */
            b->apply_refused++;
            b->app_led = -1;          /* the output may be in any state */
        }
    }
    /* 2. Start the newest request, never while another is in flight. */
    if (!b->inflight && b->apply_pending) {
        if (!b->port.apply_led) {
            b->apply_pending = 0; /* no output: the request stays unapplied */
        } else {
            int rc = b->port.apply_led(b->port.ctx, b->req_led == 1);
            if (rc == E9P_BOARD_APPLY_OK) {
                b->apply_pending = 0;
                b->app_led = b->req_led;
                applied_now = 1;
            } else if (rc == E9P_BOARD_APPLY_PENDING && b->port.apply_poll) {
                b->apply_pending = 0;
                b->inflight = 1;
                b->inflight_val = b->req_led;
            } else if (rc == E9P_BOARD_APPLY_RETRY) {
                b->apply_retries++; /* stays pending; not an error */
            } else {
                b->apply_pending = 0; /* not retried silently */
                b->apply_refused++;
                if (rc != E9P_BOARD_APPLY_REFUSED)
                    b->app_led = -1; /* failed, or PENDING without a way to
                                        learn the outcome: unknown */
            }
        }
    }
    b->out_state = (uint8_t)(b->port.output_state
                                 ? b->port.output_state(b->port.ctx)
                                 : E9P_BOARD_OUT_NONE);
    /* Confirmation comes from an independent path, is never read in the poll
     * that completed an application, nor while one is in flight (the output
     * is changing), so a stale value cannot pass for the new command. */
    if (applied_now || b->inflight)
        b->conf_led = -1;
    else
        b->conf_led = (int8_t)(b->port.confirm_led
                                   ? b->port.confirm_led(b->port.ctx) : -1);
    b->obs_button = (int8_t)(b->port.observe_button
                                 ? b->port.observe_button(b->port.ctx) : -1);
}

/* ---- simulation port --------------------------------------------------- */

static int sim_apply(void *ctx, int on)
{
    e9p_board_sim *s = ctx;
    if (s->retry_n > 0) {
        s->retry_n--;
        return E9P_BOARD_APPLY_RETRY;
    }
    if (s->refuse_led || s->isolated)
        return E9P_BOARD_APPLY_REFUSED;
    if (s->fail_led)
        return E9P_BOARD_APPLY_FAILED;
    if (s->async) {
        s->pending_on = on ? 1 : 0;
        s->complete = s->fail_pending = 0;
        return E9P_BOARD_APPLY_PENDING;
    }
    if (!s->stuck_led)
        s->led = on ? 1 : 0;
    return E9P_BOARD_APPLY_OK;
}

static int sim_apply_poll(void *ctx)
{
    e9p_board_sim *s = ctx;
    if (s->fail_pending)
        return E9P_BOARD_APPLY_FAILED;
    if (!s->complete)
        return E9P_BOARD_APPLY_PENDING;
    if (!s->stuck_led)
        s->led = s->pending_on;
    return E9P_BOARD_APPLY_OK;
}

static int sim_output_state(void *ctx)
{
    return ((e9p_board_sim *)ctx)->isolated ? E9P_BOARD_OUT_ISOLATED
                                            : E9P_BOARD_OUT_UP;
}

static int sim_confirm(void *ctx)
{
    e9p_board_sim *s = ctx;
    return s->sensor ? s->led : -1;
}

static int sim_obs_button(void *ctx)
{
    return ((e9p_board_sim *)ctx)->button;
}

static uint64_t sim_now(void *ctx)
{
    e9p_board_sim *s = ctx;
    return s->now_ms(s->user);
}

e9p_board_port e9p_board_sim_port(e9p_board_sim *sim)
{
    e9p_board_port p;
    memset(&p, 0, sizeof p);
    p.ctx = sim;
    p.apply_led = sim_apply;
    p.apply_poll = sim_apply_poll;
    p.output_state = sim_output_state;
    p.confirm_led = sim_confirm;
    p.observe_button = sim_obs_button;
    p.now_ms = sim_now;
    return p;
}
