/* SPDX-License-Identifier: MIT */
/* Logical board provider, exercised through the real session with
 * hand-built frames and no transport, no sockets and no ESP-IDF. */
#include <stdio.h>
#include <string.h>

#include "board/e9p_board.h"
#include "frames.h"

static int failures;
#define CHECK(c) do { if (!(c)) { failures++; \
    printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

static uint64_t g_now;
static uint64_t clock_now(void *u) { (void)u; return g_now; }

static e9p_board_sim sim;
static e9p_board board;
static e9p_session sess;
static e9p_fid fids[16];
static uint8_t tx[4096];

static void setup(void)
{
    e9p_board_port port;
    e9p_board_info info;
    e9p_config cfg;
    g_now = 1000;
    memset(&sim, 0, sizeof sim);
    sim.now_ms = clock_now;
    port = e9p_board_sim_port(&sim);
    info.fw_version = "test-1";
    info.sdk_version = "ESP-IDF vX";
    info.msize = 4096;
    info.max_fids = 16;
    CHECK(e9p_board_init(&board, &port, &info) == 0);
    cfg.msize_max = 4096;
    cfg.max_fids = 16;
    cfg.max_pending = 0;
    CHECK(e9p_session_init(&sess, fids, 16, &cfg, &e9p_board_provider,
                           &board) == E9P_OK);
}

/* One request/reply. Returns the reply type (107 = Rerror), 0 on DROP. */
static int rpc(const fb *f, size_t *rlen)
{
    size_t n = 0;
    e9p_result r = e9p_session_handle(&sess, f->b, f->n, tx, sizeof tx, &n);
    if (rlen)
        *rlen = n;
    return r == E9P_DONE ? tx[4] : 0;
}

static void mount_to(uint32_t *gpio_fid)
{
    fb f;
    t_version(&f, 4096);
    CHECK(rpc(&f, NULL) == 101);
    t_attach(&f, 1, 1);
    CHECK(rpc(&f, NULL) == 105);
    (void)gpio_fid;
}

/* walk fid 1 -> newfid through `a[/b]`, open with mode */
static int open_path(uint32_t newfid, const char *a, const char *b, uint8_t mode)
{
    fb f;
    if (b)
        t_walk2(&f, 2, 1, newfid, a, b);
    else
        t_walk1(&f, 2, 1, newfid, a);
    if (rpc(&f, NULL) != 111)
        return -1;
    t_open(&f, 3, newfid, mode);
    return rpc(&f, NULL) == 113 ? 0 : -2;
}

/* Read up to 64 bytes at offset 0 from an open fid; returns count or -1. */
static int read_all(uint32_t fid, char *out, size_t cap)
{
    fb f;
    uint32_t n;
    t_read(&f, 4, fid, 0, 512);
    if (rpc(&f, NULL) != 117)
        return -1;
    n = rd32(tx + 7);
    if (n > cap)
        return -1;
    memcpy(out, tx + 11, n);
    return (int)n;
}

static int write_led(uint32_t fid, const char *data, uint32_t n)
{
    fb f;
    t_write(&f, 5, fid, 0, data, n);
    return rpc(&f, NULL);
}

static void test_version_and_lengths(void)
{
    char b[256];
    int n;
    uint32_t dummy = 0;
    setup();
    mount_to(&dummy);
    CHECK(open_path(2, "version", NULL, 0) == 0);
    n = read_all(2, b, sizeof b);
    CHECK(n == (int)board.version_len);
    CHECK(n > 20);
    CHECK(memcmp(b, "embedded-9p esp32 test-1\nprotocol=9P2000 msize=4096 fids=16\n"
                    "sdk=ESP-IDF vX\n", (size_t)n) == 0);
    CHECK(e9p_board_provider.length(&board, &e9p_board_provider.nodes[1]) ==
          (uint64_t)n);
}

static void test_version_sanitised_and_bounded(void)
{
    e9p_board_port port;
    e9p_board_info info;
    char longv[400];
    unsigned i;
    setup();
    port = e9p_board_sim_port(&sim);
    info.fw_version = "a\nb\x01\xc3";
    info.sdk_version = "ok";
    info.msize = 4096;
    info.max_fids = 64;
    CHECK(e9p_board_init(&board, &port, &info) == 0);
    for (i = 0; i < board.version_len; i++)
        CHECK((unsigned char)board.version_text[i] == '\n' ||
              ((unsigned char)board.version_text[i] >= 0x20 &&
               (unsigned char)board.version_text[i] < 0x7f));
    CHECK(strstr(board.version_text, "a?b??") != NULL);
    memset(longv, 'x', sizeof longv - 1);
    longv[sizeof longv - 1] = 0;
    info.fw_version = longv;
    CHECK(e9p_board_init(&board, &port, &info) == 0);
    CHECK(board.version_len == E9P_BOARD_VERSION_MAX);
    CHECK(board.version_text[board.version_len - 1] == '\n');
    CHECK(e9p_board_init(NULL, &port, &info) == -1);
    port.now_ms = NULL;
    CHECK(e9p_board_init(&board, &port, &info) == -1);
}

static void test_status_fixed_width(void)
{
    char a[E9P_BOARD_STATUS_LEN], c[E9P_BOARD_STATUS_LEN];
    size_t i;
    setup();
    CHECK(e9p_board_status_text(&board, a) == E9P_BOARD_STATUS_LEN);
    CHECK(a[E9P_BOARD_STATUS_LEN - 1] == '\n');
    for (i = 0; i + 1 < E9P_BOARD_STATUS_LEN; i++)
        CHECK(a[i] != '\n' && a[i] != '\0');
    CHECK(memcmp(a, "up=00000000s led_req=? led_obs=? btn=? wr_ok=000000 "
                    "wr_bad=000000 ap_rej=000000\n", 80) == 0);
    g_now += 123456789ull * 1000u; /* uptime wraps inside its field */
    board.writes_ok = 4000000123u;
    board.apply_refused = 7;
    sim.button = 1;
    e9p_board_poll(&board);
    CHECK(e9p_board_status_text(&board, c) == E9P_BOARD_STATUS_LEN);
    CHECK(memcmp(c, "up=23456789s led_req=? led_obs=0 btn=1 wr_ok=000123 "
                    "wr_bad=000000 ap_rej=000007\n", 80) == 0);
    /* stat length and read length agree */
    CHECK(e9p_board_provider.length(&board, &e9p_board_provider.nodes[2]) == 80);
}

static void test_led_request_vs_observed(void)
{
    char b[8];
    uint32_t d = 0;
    setup();
    mount_to(&d);
    CHECK(open_path(2, "gpio", "led", 2) == 0);       /* ORDWR */
    CHECK(open_path(3, "gpio", "led_requested", 0) == 0);
    CHECK(read_all(2, b, sizeof b) == 2 && b[0] == '?');   /* never observed */
    CHECK(write_led(2, "1\n", 2) == 119);
    CHECK(sim.led == 0);                    /* the callback touched nothing */
    CHECK(read_all(2, b, sizeof b) == 2 && b[0] == '?');   /* not confirmed */
    CHECK(read_all(3, b, sizeof b) == 2 && b[0] == '1');   /* but requested */
    e9p_board_poll(&board);
    CHECK(sim.led == 1);
    CHECK(read_all(2, b, sizeof b) == 2 && b[0] == '1' && b[1] == '\n');
    CHECK(write_led(2, "0", 1) == 119);     /* no newline is accepted */
    CHECK(read_all(3, b, sizeof b) == 2 && b[0] == '0');
    CHECK(read_all(2, b, sizeof b) == 2 && b[0] == '1'); /* still old */
    e9p_board_poll(&board);
    CHECK(read_all(2, b, sizeof b) == 2 && b[0] == '0');
    CHECK(board.writes_ok == 2 && board.writes_bad == 0);
}

static void test_invalid_writes_change_nothing(void)
{
    static const struct { const char *d; uint32_t n; } bad[] = {
        {"2", 1}, {"10", 2}, {"1\r", 2}, {"1\n\n", 3}, {"on", 2}, {"", 0},
        {"\n", 1}, {"01", 2}, {" 1", 2},
    };
    char b[8];
    uint32_t d = 0;
    unsigned i;
    setup();
    mount_to(&d);
    CHECK(open_path(2, "gpio", "led", 2) == 0);
    CHECK(write_led(2, "1", 1) == 119);
    e9p_board_poll(&board);
    for (i = 0; i < sizeof bad / sizeof bad[0]; i++) {
        CHECK(write_led(2, bad[i].d, bad[i].n) == 107);
        e9p_board_poll(&board);
        CHECK(sim.led == 1);
        CHECK(board.req_led == 1);
        CHECK(read_all(2, b, sizeof b) == 2 && b[0] == '1');
    }
    CHECK(board.writes_bad == sizeof bad / sizeof bad[0]);
    CHECK(board.writes_ok == 1);
}

static void test_interlock_refusal_is_visible(void)
{
    char b[8], s[E9P_BOARD_STATUS_LEN];
    uint32_t d = 0;
    setup();
    mount_to(&d);
    CHECK(open_path(2, "gpio", "led", 2) == 0);
    sim.refuse_led = 1;
    CHECK(write_led(2, "1\n", 2) == 119); /* accepted as a request ... */
    e9p_board_poll(&board);
    CHECK(sim.led == 0);                  /* ... but the port refused */
    CHECK(read_all(2, b, sizeof b) == 2 && b[0] == '0');
    CHECK(board.req_led == 1 && board.apply_refused == 1);
    e9p_board_poll(&board);               /* not retried silently */
    CHECK(board.apply_refused == 1);
    e9p_board_status_text(&board, s);
    CHECK(memcmp(s + 12, " led_req=1 led_obs=0", 20) == 0);
    CHECK(memcmp(s + 65, " ap_rej=000001\n", 15) == 0);
}

static void test_stuck_output_never_confirms(void)
{
    char b[8];
    uint32_t d = 0;
    setup();
    mount_to(&d);
    CHECK(open_path(2, "gpio", "led", 2) == 0);
    sim.stuck_led = 1;
    CHECK(write_led(2, "1\n", 2) == 119);
    e9p_board_poll(&board);
    e9p_board_poll(&board);
    CHECK(board.apply_refused == 0);        /* the port took the command */
    CHECK(read_all(2, b, sizeof b) == 2 && b[0] == '0'); /* never confirmed */
    CHECK(board.req_led == 1);
}

static void test_button_and_unknown(void)
{
    e9p_board_port port;
    e9p_board_info info;
    char b[8];
    uint32_t d = 0;
    setup();
    mount_to(&d);
    CHECK(open_path(2, "gpio", "button", 0) == 0);
    CHECK(read_all(2, b, sizeof b) == 2 && b[0] == '?');
    sim.button = 1;
    e9p_board_poll(&board);
    CHECK(read_all(2, b, sizeof b) == 2 && b[0] == '1');
    /* a port that cannot observe stays '?' */
    port = e9p_board_sim_port(&sim);
    port.observe_led = NULL;
    port.observe_button = NULL;
    port.apply_led = NULL;
    info.fw_version = "x";
    info.sdk_version = "y";
    info.msize = 4096;
    info.max_fids = 16;
    CHECK(e9p_board_init(&board, &port, &info) == 0);
    board.apply_pending = 1;
    e9p_board_poll(&board);
    CHECK(board.obs_led == -1 && board.obs_button == -1);
}

static void test_permissions_and_offsets(void)
{
    fb f;
    char b[8];
    uint32_t d = 0;
    setup();
    mount_to(&d);
    CHECK(open_path(2, "gpio", "button", 1) == -2);        /* OWRITE refused */
    CHECK(open_path(3, "gpio", "led_requested", 2) == -2);
    CHECK(open_path(4, "version", NULL, 1) == -2);
    CHECK(open_path(5, "gpio", "led", 2) == 0);
    t_read(&f, 6, 5, 2, 10);               /* at the end: EOF, no bytes */
    CHECK(rpc(&f, NULL) == 117 && rd32(tx + 7) == 0);
    t_read(&f, 6, 5, 1ull << 40, 10);      /* far beyond: EOF */
    CHECK(rpc(&f, NULL) == 117 && rd32(tx + 7) == 0);
    t_read(&f, 6, 5, 1, 10);               /* partial: second byte only */
    CHECK(rpc(&f, NULL) == 117 && rd32(tx + 7) == 1 && tx[11] == '\n');
    (void)b;
}

static void test_reset_releases(void)
{
    uint32_t d = 0;
    setup();
    mount_to(&d);
    CHECK(open_path(2, "gpio", "led", 2) == 0);
    CHECK(e9p_session_fids_in_use(&sess) == 2);
    e9p_session_reset(&sess);
    CHECK(e9p_session_fids_in_use(&sess) == 0);
    CHECK(board.req_led == -1); /* the board keeps its own state: no write yet */
}

int main(void)
{
    test_version_and_lengths();
    test_version_sanitised_and_bounded();
    test_status_fixed_width();
    test_led_request_vs_observed();
    test_invalid_writes_change_nothing();
    test_interlock_refusal_is_visible();
    test_stuck_output_never_confirms();
    test_button_and_unknown();
    test_permissions_and_offsets();
    test_reset_releases();
    if (failures) {
        printf("test_board: %d FAILED\n", failures);
        return 1;
    }
    printf("test_board: all passed\n");
    return 0;
}
