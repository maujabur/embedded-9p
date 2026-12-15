/* SPDX-License-Identifier: MIT */
/*
 * The REAL LED adapter (esp32/components/e9p_led/e9p_led.c, compiled
 * unchanged with -DE9P_LED_TEST_HOOKS) against a fake RMT driver
 * (fake_rmt.c), driven through the real board provider and 9P session.
 * Fault injection: timeout followed by OFF, a completion that never comes, a
 * late completion, channel creation and submission failures, a completion
 * counter out of step. Checks: no call that can block, the payload is the
 * persistent frame and is never modified while the driver may read it (and,
 * under ASan, is never a dangling pointer), only the right application is
 * credited, isolation is permanent and visible, the server keeps answering.
 * What it cannot show: the behaviour of the real RMT peripheral and driver.
 */
#include <stdio.h>
#include <string.h>

#include "board/e9p_board.h"
#include "board/e9p_ws2812.h"
#include "e9p_led.h"
#include "fake_rmt.h"
#include "frames.h"

static int failures;
#define CHECK(c) do { if (!(c)) { failures++; \
    printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

static e9p_board board;
static e9p_session sess;
static e9p_fid fids[16];
static uint8_t tx[4096];

static void advance_ms(unsigned ms) { FR.now_us += (int64_t)ms * 1000; }

static void setup(void)
{
    e9p_board_port port;
    e9p_board_info info;
    e9p_config cfg;
    fb f;
    size_t n;
    fake_rmt_reset();
    FR.now_us = 5000000; /* 5 s after boot */
    e9p_led_test_reset();
    CHECK(e9p_led_port(&port) == ESP_OK);
    CHECK(FR.new_channel_calls == 0 && FR.transmit_calls == 0); /* lazy */
    info.fw_version = "t"; info.sdk_version = "t";
    info.msize = 4096; info.max_fids = 16;
    CHECK(e9p_board_init(&board, &port, &info) == 0);
    cfg.msize_max = 4096; cfg.max_fids = 16; cfg.max_pending = 0;
    CHECK(e9p_session_init(&sess, fids, 16, &cfg, &e9p_board_provider,
                           &board) == E9P_OK);
    t_version(&f, 4096);
    CHECK(e9p_session_handle(&sess, f.b, f.n, tx, sizeof tx, &n) == E9P_DONE);
    t_attach(&f, 1, 1);
    CHECK(e9p_session_handle(&sess, f.b, f.n, tx, sizeof tx, &n) == E9P_DONE &&
          tx[4] == 105);
    t_walk2(&f, 2, 1, 2, "gpio", "led");
    CHECK(e9p_session_handle(&sess, f.b, f.n, tx, sizeof tx, &n) == E9P_DONE &&
          tx[4] == 111);
    t_open(&f, 3, 2, 2);
    CHECK(e9p_session_handle(&sess, f.b, f.n, tx, sizeof tx, &n) == E9P_DONE &&
          tx[4] == 113);
}

/* One 9P request; returns the reply type. */
static int rpc(const fb *f)
{
    size_t n = 0;
    return e9p_session_handle(&sess, f->b, f->n, tx, sizeof tx, &n) == E9P_DONE
               ? tx[4] : 0;
}

static int write_led(const char *v)
{
    fb f;
    t_write(&f, 9, 2, 0, v, (uint32_t)strlen(v));
    return rpc(&f);
}

/* Read a 2-byte state file under gpio/ through 9P: returns its first byte. */
static char read_state(const char *name)
{
    fb f;
    char c = 0;
    t_walk2(&f, 10, 1, 5, "gpio", name);
    if (rpc(&f) != 111)
        return 0;
    t_open(&f, 11, 5, 0);
    if (rpc(&f) == 113) {
        t_read(&f, 12, 5, 0, 16);
        if (rpc(&f) == 117 && rd32(tx + 7) == 2)
            c = (char)tx[11];
    }
    t_clunk(&f, 13, 5);
    rpc(&f);
    return c;
}

static char status_out(void)
{
    char s[E9P_BOARD_STATUS_LEN];
    const char *p;
    e9p_board_status_text(&board, s);
    p = strstr(s, " out=");
    return p ? p[5] : 0;
}

static void poll_n(int n)
{
    while (n-- > 0)
        e9p_board_poll(&board);
}

/* Every interaction with the driver must be one that cannot wait. */
static void no_blocking(void)
{
    CHECK(FR.would_block == 0);
    CHECK(FR.wait_all_done_calls == 0);
    CHECK(FR.all_nonblocking == 1);
    CHECK(FR.payload_changed == 0);
}

static void test_normal_cycle(void)
{
    setup();
    CHECK(write_led("1\n") == 119);
    CHECK(FR.transmit_calls == 0);          /* the callback touches nothing */
    e9p_board_poll(&board);                 /* opens the channel, submits */
    CHECK(FR.new_channel_calls == 1 && FR.enable_calls == 1 &&
          FR.register_calls == 1 && FR.transmit_calls == 1);
    CHECK(FR.chan_cfg.gpio_num == 21 && FR.chan_cfg.trans_queue_depth == 1 &&
          FR.chan_cfg.resolution_hz == 10000000u);
    CHECK(FR.enc_cfg.flags.msb_first == 1 && FR.enc_cfg.bit0.duration0 == 4 &&
          FR.enc_cfg.bit0.duration1 == 8 && FR.enc_cfg.bit1.duration0 == 8 &&
          FR.enc_cfg.bit1.duration1 == 4);
    CHECK(FR.last_tx_cfg.flags.queue_nonblocking == 1 &&
          FR.last_tx_cfg.flags.eot_level == 0 && FR.last_tx_cfg.loop_count == 0);
    CHECK(FR.payload == e9p_led_test_frame()); /* the persistent buffer */
    CHECK(FR.payload_len == 3 && FR.payload_copy[0] == 16 &&
          FR.payload_copy[1] == 16 && FR.payload_copy[2] == 16);
    CHECK(status_out() == 'P');
    CHECK(read_state("led_applied") == '?');   /* in flight: not yet */
    CHECK(read_state("led") == '?');
    fake_rmt_touch();
    CHECK(fake_rmt_complete() == 0);
    e9p_board_poll(&board);
    CHECK(read_state("led_applied") == '1');
    CHECK(read_state("led_requested") == '1');
    CHECK(read_state("led") == '?');           /* no optical confirmation */
    CHECK(status_out() == 'U');
    /* OFF: spaced from the observed end of the ON frame */
    CHECK(write_led("0") == 119);
    advance_ms(19);
    e9p_board_poll(&board);
    CHECK(FR.transmit_calls == 1);             /* too soon */
    advance_ms(1);
    e9p_board_poll(&board);
    CHECK(FR.transmit_calls == 2 && FR.payload_copy[0] == 0 &&
          FR.payload_copy[1] == 0 && FR.payload_copy[2] == 0);
    CHECK(fake_rmt_complete() == 0);
    e9p_board_poll(&board);
    CHECK(read_state("led_applied") == '0');
    CHECK(board.apply_refused == 0 && FR.new_channel_calls == 1);
    CHECK(FR.log_e == 0);
    no_blocking();
}

/* The reviewer's sequence: ON submitted, no completion, timeout, then OFF. */
static void test_timeout_then_off(void)
{
    setup();
    CHECK(write_led("1\n") == 119);
    e9p_board_poll(&board);
    CHECK(FR.transmit_calls == 1 && FR.in_flight);
    advance_ms(19);
    e9p_board_poll(&board);
    CHECK(status_out() == 'P' && board.inflight == 1);
    advance_ms(1);                              /* exactly the timeout */
    e9p_board_poll(&board);
    CHECK(board.inflight == 0);
    CHECK(read_state("led_applied") == '?');    /* may be in any state */
    CHECK(read_state("led") == '?');
    CHECK(board.apply_refused == 1);
    CHECK(status_out() == 'I');
    CHECK(FR.log_e == 1 && strstr(FR.last_log, "ISOLATED") != NULL);
    /* OFF is accepted as a request, never submitted, refused and counted */
    CHECK(write_led("0\n") == 119);
    CHECK(read_state("led_requested") == '0');
    e9p_board_poll(&board);
    CHECK(FR.transmit_calls == 1);              /* no second submission */
    CHECK(board.apply_refused == 2);
    CHECK(read_state("led_applied") == '?');
    /* the channel is left alone: not disabled, not deleted, not recreated */
    CHECK(FR.disable_calls == 0 && FR.del_channel_calls == 0 &&
          FR.new_channel_calls == 1);
    /* the buffer the driver may still read is untouched, ON bytes */
    fake_rmt_touch();
    CHECK(e9p_led_test_frame()[0] == 16 && e9p_led_test_frame()[1] == 16);
    no_blocking();
}

static void test_never_completes(void)
{
    int i;
    setup();
    CHECK(write_led("1") == 119);
    e9p_board_poll(&board);
    for (i = 0; i < 2000; i++) {                /* about 8 minutes of polls */
        advance_ms(250);
        e9p_board_poll(&board);
        fake_rmt_touch();
        if (i % 100 == 0)
            CHECK(write_led(i % 200 ? "1" : "0") == 119);
    }
    CHECK(FR.transmit_calls == 1);
    CHECK(status_out() == 'I');
    CHECK(read_state("led_applied") == '?');
    CHECK(FR.log_e == 1);                       /* reported once, not flooded */
    CHECK(board.apply_refused == 1u + 20u);     /* the timeout + every request */
    no_blocking();
}

static void test_late_completion_after_isolation(void)
{
    const e9p_ws2812 *w;
    setup();
    CHECK(write_led("1\n") == 119);
    e9p_board_poll(&board);
    advance_ms(30);
    e9p_board_poll(&board);                     /* timeout: isolated */
    CHECK(status_out() == 'I');
    CHECK(write_led("0\n") == 119);             /* a newer request */
    CHECK(fake_rmt_complete() == 0);            /* the ON frame ends now */
    CHECK(FR.completed_frames[0][0] == 16);     /* and it was the ON frame */
    e9p_board_poll(&board);
    w = e9p_led_test_ws();
    CHECK(w->late_completions == 1);
    CHECK(FR.log_w == 1 && strstr(FR.last_log, "late") != NULL);
    /* not credited to the OFF request, nor to the old ON one */
    CHECK(read_state("led_applied") == '?');
    CHECK(read_state("led_requested") == '0');
    CHECK(status_out() == 'I');                 /* still isolated */
    poll_n(10);
    advance_ms(1000);
    poll_n(10);
    CHECK(FR.transmit_calls == 1);
    CHECK(w->late_completions == 1);            /* counted once */
    no_blocking();
}

/* A completion inside the window, with a newer request waiting: the
 * completion is the ON frame's, the OFF goes out after it. */
static void test_completion_is_attributed_to_its_own_request(void)
{
    setup();
    CHECK(write_led("1\n") == 119);
    e9p_board_poll(&board);
    CHECK(write_led("0\n") == 119);             /* while ON is in flight */
    advance_ms(5);
    e9p_board_poll(&board);
    CHECK(FR.transmit_calls == 1);              /* OFF waits */
    CHECK(e9p_led_test_frame()[0] == 16);       /* buffer still the ON frame */
    fake_rmt_touch();
    CHECK(fake_rmt_complete() == 0);
    e9p_board_poll(&board);
    CHECK(read_state("led_applied") == '1');    /* ON, not OFF */
    CHECK(read_state("led_requested") == '0');
    advance_ms(20);
    e9p_board_poll(&board);
    CHECK(FR.transmit_calls == 2 && FR.payload_copy[0] == 0);
    CHECK(fake_rmt_complete() == 0);
    e9p_board_poll(&board);
    CHECK(read_state("led_applied") == '0');
    CHECK(FR.completed_frames[0][0] == 16 && FR.completed_frames[1][0] == 0);
    /* several requests while one is in flight: only the newest goes out */
    CHECK(write_led("1") == 119);
    advance_ms(20);
    e9p_board_poll(&board);
    CHECK(write_led("0") == 119);
    CHECK(write_led("1") == 119);
    CHECK(write_led("0") == 119);
    CHECK(fake_rmt_complete() == 0);
    e9p_board_poll(&board);
    CHECK(read_state("led_applied") == '1');
    advance_ms(20);
    e9p_board_poll(&board);
    CHECK(FR.transmit_calls == 4 && FR.payload_copy[0] == 0);
    no_blocking();
}

static void test_open_failures_isolate_without_leaks(void)
{
    int k;
    for (k = 0; k < 4; k++) {
        setup();
        if (k == 0) FR.fail_new_channel = ESP_ERR_NO_MEM;
        if (k == 1) FR.fail_new_encoder = ESP_ERR_NO_MEM;
        if (k == 2) FR.fail_register = ESP_ERR_INVALID_STATE;
        if (k == 3) FR.fail_enable = ESP_ERR_INVALID_STATE;
        CHECK(write_led("1") == 119);
        e9p_board_poll(&board);
        CHECK(FR.transmit_calls == 0);
        CHECK(FR.live_channels == 0 && FR.live_encoders == 0); /* released */
        CHECK(status_out() == 'I');
        CHECK(read_state("led_applied") == '?');
        CHECK(board.apply_refused == 1);
        /* creation is not retried: persistent isolation */
        FR.fail_new_channel = FR.fail_new_encoder = 0;
        FR.fail_register = FR.fail_enable = 0;
        CHECK(write_led("0") == 119);
        advance_ms(100);
        e9p_board_poll(&board);
        CHECK(FR.new_channel_calls == 1 && FR.transmit_calls == 0);
        CHECK(board.apply_refused == 2);
        no_blocking();
    }
}

static void test_transmit_failure_isolates(void)
{
    setup();
    FR.fail_transmit = ESP_ERR_INVALID_STATE;
    CHECK(write_led("1") == 119);
    e9p_board_poll(&board);
    CHECK(FR.transmit_calls == 1 && !FR.in_flight);
    CHECK(status_out() == 'I' && read_state("led_applied") == '?');
    FR.fail_transmit = 0;
    CHECK(write_led("0") == 119);
    advance_ms(100);
    e9p_board_poll(&board);
    CHECK(FR.transmit_calls == 1);
    no_blocking();
}

/* A completion count that moves without our transmission (or by two). */
static void test_counter_out_of_step(void)
{
    setup();
    CHECK(write_led("1") == 119);
    e9p_board_poll(&board);
    CHECK(fake_rmt_complete() == 0);
    e9p_board_poll(&board);
    CHECK(read_state("led_applied") == '1');
    /* a spurious extra completion while idle */
    FR.in_flight = 1;
    FR.payload = e9p_led_test_frame();
    FR.payload_len = 3;
    memcpy(FR.payload_copy, e9p_led_test_frame(), 3);
    CHECK(fake_rmt_complete() == 0);
    CHECK(write_led("0") == 119);
    advance_ms(20);
    e9p_board_poll(&board);
    CHECK(FR.transmit_calls == 1);               /* refused before sending */
    CHECK(status_out() == 'I');
    CHECK(read_state("led_applied") == '1');     /* refusal: applied unchanged */
    no_blocking();
}

/* The server keeps answering 9P with the output wedged: every poll returns
 * after a bounded number of driver calls (none that can wait), and requests
 * to every file are answered. */
static void test_server_stays_responsive(void)
{
    int i;
    unsigned before;
    fb f;
    setup();
    CHECK(write_led("1") == 119);
    e9p_board_poll(&board);                      /* in flight, never ends */
    for (i = 0; i < 200; i++) {
        before = FR.transmit_calls + FR.new_channel_calls + FR.enable_calls;
        advance_ms(5);
        e9p_board_poll(&board);
        CHECK(FR.transmit_calls + FR.new_channel_calls + FR.enable_calls ==
              before);                           /* nothing more is started */
        CHECK(read_state("led_requested") != 0);
        CHECK(read_state("led_applied") != 0);
        CHECK(read_state("button") != 0);
        t_walk1(&f, 20, 1, 6, "status");
        CHECK(rpc(&f) == 111);
        t_open(&f, 21, 6, 0);
        CHECK(rpc(&f) == 113);
        t_read(&f, 22, 6, 0, 200);
        CHECK(rpc(&f) == 117 && rd32(tx + 7) == E9P_BOARD_STATUS_LEN);
        t_clunk(&f, 23, 6);
        CHECK(rpc(&f) == 121);
        CHECK(write_led(i & 1 ? "1" : "0") == 119);
    }
    CHECK(status_out() == 'I');
    CHECK(e9p_session_fids_in_use(&sess) == 2);  /* nothing leaked */
    no_blocking();
}

int main(void)
{
    test_normal_cycle();
    test_timeout_then_off();
    test_never_completes();
    test_late_completion_after_isolation();
    test_completion_is_attributed_to_its_own_request();
    test_open_failures_isolate_without_leaks();
    test_transmit_failure_isolates();
    test_counter_out_of_step();
    test_server_stays_responsive();
    if (failures) {
        printf("test_led_adapter: %d FAILED\n", failures);
        return 1;
    }
    printf("test_led_adapter: all passed\n");
    return 0;
}
