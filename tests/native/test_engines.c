// Tests: monitor decoder and target engine.
#include "hal_mock.h"
#include "monitor_engine.h"
#include "target_engine.h"
#include "test.h"

// ------------------------------------------------------------- monitor ----

static cap_event_t evs[64];
static int         nev;
static bool        own_answer;

static void collect(void *ctx, const cap_event_t *ev) {
    (void)ctx;
    if (nev < 64) evs[nev++] = *ev;
}
static bool is_own(void *ctx) {
    (void)ctx;
    return own_answer;
}

static void mon_setup(mon_t *m) {
    mon_init(m);
    m->emit   = collect;
    m->is_own = is_own;
    nev       = 0;
    own_answer = false;
}

#define START   mon_mk_event(false, 8)
#define START9  mon_mk_event(false, 9)
#define STOP    mon_mk_event(true, 8)
#define STOP9   mon_mk_event(true, 9)
#define B(d, n) mon_mk_byte((d), (n))

void test_monitor_words(void) {
    // word helpers round-trip
    CHECK(mon_word_is_event(START));
    CHECK(!mon_word_is_stop(START));
    CHECK(mon_word_is_stop(STOP));
    CHECK_EQ(mon_word_bitcount(mon_mk_event(true, 3)), 3);
    CHECK_EQ(mon_word_bitcount(START9), 9);
    CHECK(!mon_word_is_event(B(0xFF, 1) | 0x200));  // 10-bit word after START
    CHECK_EQ(mon_word_data(B(0xA5, 0) | 0x000), 0xA5);
}

void test_monitor_write_read(void) {
    mon_t m;
    mon_setup(&m);
    mon_feed(&m, B(0x12, 0), 1);  // unsynchronised: ignored
    CHECK_EQ(nev, 0);
    mon_feed(&m, STOP9, 2);       // first STOP synchronises silently
    CHECK_EQ(nev, 1);
    CHECK_EQ(evs[0].type, EV_STOP);
    CHECK_EQ(evs[0].err, 0);
    nev = 0;

    // write 0x10, 0xAB to 0x50, repeated start, read 2 bytes, NACK last, STOP
    uint32_t seq[] = {START9, B(0xA0, 0), B(0x10, 0), B(0xAB, 0), START, B(0xA1, 0), B(0x42, 0), B(0x43, 1), STOP};
    for (unsigned i = 0; i < sizeof(seq) / 4; i++) mon_feed(&m, seq[i] | (i == 1 ? 0x200 : 0), 100 + i);
    CHECK_EQ(nev, 9);
    CHECK_EQ(evs[0].type, EV_START);
    CHECK_EQ(evs[0].addr, ADDR_NONE);
    CHECK_EQ(evs[1].type, EV_ADDR);
    CHECK_EQ(evs[1].addr, 0x50);
    CHECK_EQ(evs[1].data, 0xA0);
    CHECK_EQ(evs[1].flags, 0);
    CHECK_EQ(evs[2].type, EV_DATA);
    CHECK_EQ(evs[2].data, 0x10);
    CHECK_EQ(evs[2].addr, 0x50);
    CHECK_EQ(evs[3].data, 0xAB);
    CHECK_EQ(evs[4].type, EV_RESTART);
    CHECK_EQ(evs[4].addr, 0x50);
    CHECK_EQ(evs[5].type, EV_ADDR);
    CHECK_EQ(evs[5].flags, EVF_READ);
    CHECK_EQ(evs[6].flags, EVF_READ);
    CHECK_EQ(evs[7].flags, EVF_READ | EVF_NACK);
    CHECK_EQ(evs[7].err, 0);  // NACK of the last read byte is normal
    CHECK_EQ(evs[8].type, EV_STOP);
    CHECK_EQ(evs[8].err, 0);
    CHECK_EQ(cap_event_ts(&evs[2]), 102);
}

void test_monitor_errors(void) {
    mon_t m;
    mon_setup(&m);
    mon_feed(&m, STOP, 0);
    nev = 0;
    // address NACK, then a stray byte, then STOP
    mon_feed(&m, START9, 1);
    mon_feed(&m, B(0x90, 1), 2);
    mon_feed(&m, B(0x00, 0), 3);
    mon_feed(&m, STOP, 4);
    CHECK_EQ(nev, 4);
    CHECK_EQ(evs[1].err, ERR_ADDR_NACK);
    CHECK(evs[1].flags & EVF_NACK);
    CHECK_EQ(evs[2].err, ERR_UNEXPECTED);
    CHECK_EQ(evs[3].err, 0);

    // data NACK on a write
    nev = 0;
    mon_feed(&m, START9, 5);
    mon_feed(&m, B(0xA0, 0), 6);
    mon_feed(&m, B(0x01, 1), 7);
    CHECK_EQ(evs[2].err, ERR_DATA_NACK);

    // STOP in the middle of a byte
    nev = 0;
    mon_feed(&m, mon_mk_event(true, 4), 8);
    CHECK_EQ(evs[0].type, EV_STOP);
    CHECK_EQ(evs[0].err, ERR_BUS_START_STOP);

    // data while the bus is idle -> reported once
    nev = 0;
    mon_feed(&m, B(0x11, 0), 9);
    mon_feed(&m, B(0x12, 0), 10);
    CHECK_EQ(nev, 1);
    CHECK_EQ(evs[0].type, EV_ERROR);
    CHECK_EQ(evs[0].err, ERR_UNEXPECTED);

    // STOP right after START
    nev = 0;
    mon_feed(&m, START9, 11);
    mon_feed(&m, STOP9, 12);
    CHECK_EQ(evs[1].err, ERR_UNEXPECTED);

    // general call, 10-bit prefix, stretch flag
    nev = 0;
    mon_feed(&m, START9, 13);
    mon_flag_stretch(&m);
    mon_feed(&m, B(0x00, 0), 14);
    CHECK(evs[1].flags & EVF_GCALL);
    CHECK(evs[1].flags & EVF_STRETCH);
    mon_feed(&m, START, 15);
    mon_feed(&m, B(0xF0, 0), 16);
    CHECK(evs[3].flags & EVF_10BIT);
}

void test_monitor_own(void) {
    mon_t m;
    mon_setup(&m);
    mon_feed(&m, STOP, 0);
    nev        = 0;
    own_answer = true;
    mon_feed(&m, START9, 1);
    mon_feed(&m, B(0xA1, 0), 2);
    mon_feed(&m, B(0x55, 1), 3);
    mon_feed(&m, STOP, 4);
    CHECK_EQ(evs[1].flags, EVF_READ | EVF_TARGET | EVF_EMU);
    CHECK_EQ(evs[2].flags, EVF_READ | EVF_TARGET | EVF_EMU | EVF_NACK);
    CHECK(evs[3].flags & EVF_TARGET);
}

// -------------------------------------------------------------- target ----

static regmap_t rm;
static tgt_t    T;
static uint16_t terr;

static void on_err(void *ctx, uint16_t e) {
    (void)ctx;
    terr |= e;
}

static void tgt_setup(void) {
    hal_mock_reset();
    regmap_init(&rm);
    tgt_init(&T, &rm);
    T.on_error = on_err;
    terr       = 0;
    hal_mock.where = TGT_SM_IDLE;  // bit engine waiting for START
    tgt_set_active(&T, true);
    reg_t r = {0};
    r.access = REG_RW;
    r.size   = 1;
    for (int i = 0; i < 8; i++) {
        r.value = 0x10u + (uint32_t)i;
        regmap_define(&rm, (uint8_t)i, &r);
    }
}

static cap_event_t bus_ev(uint8_t type, uint8_t data, uint8_t flags) {
    cap_event_t e = {0};
    e.type        = type;
    e.data        = data;
    e.flags       = flags;
    return e;
}

static void confirm(uint8_t type, uint8_t data, uint8_t flags) {
    cap_event_t e = bus_ev(type, data, flags);
    tgt_on_bus_event(&T, &e);
}

void test_target_write(void) {
    tgt_setup();
    tgt_on_start(&T, T.st != TS_IDLE);
    CHECK_EQ(hal_mock.restarts, 1);
    CHECK_EQ(T.st, TS_ADDR);
    tgt_on_rx(&T, 0xA0);  // 0x50 write
    CHECK_EQ(hal_mock.tx_n, 2);
    CHECK_EQ(hal_mock.tx[0], TGT_DEC_ACK);
    CHECK_EQ(hal_mock.tx[1], TGT_DEC_ACK);  // pointer byte will be ACKed
    CHECK(tgt_owns_transaction(&T));
    tgt_on_rx(&T, 0x03);  // pointer
    tgt_on_rx(&T, 0x99);
    tgt_on_rx(&T, 0x98);
    CHECK_EQ(rm.regs[3].value, 0x99);
    CHECK_EQ(rm.regs[4].value, 0x98);
    CHECK_EQ(T.ptr, 5);
    tgt_on_stop(&T);
    CHECK_EQ(T.st, TS_IDLE);
    CHECK_EQ(T.stats.writes, 1);
    CHECK_EQ(T.stats.bytes_rx, 3);
    CHECK_EQ(terr, 0);
}

void test_target_addr_mismatch(void) {
    tgt_setup();
    tgt_on_start(&T, T.st != TS_IDLE);
    tgt_on_rx(&T, 0x42);
    CHECK_EQ(hal_mock.tx_n, 1);
    CHECK_EQ(hal_mock.tx[0], TGT_DEC_NACK);
    CHECK_EQ(T.st, TS_IGNORE);
    CHECK(!tgt_owns_transaction(&T));
    // disabled address: SM is parked, nothing pushed
    T.cfg.addr_enabled = false;
    tgt_on_start(&T, T.st != TS_IDLE);
    CHECK_EQ(hal_mock.parks, 1);
    CHECK_EQ(T.st, TS_IGNORE);
    // busy NACK
    T.cfg.addr_enabled = true;
    T.cfg.busy_nack    = 1;
    hal_mock.tx_n      = 0;
    tgt_on_start(&T, T.st != TS_IDLE);
    tgt_on_rx(&T, 0xA0);
    CHECK_EQ(hal_mock.tx[0], TGT_DEC_NACK);
    CHECK_EQ(T.cfg.busy_nack, 0);
    hal_mock.tx_n = 0;
    tgt_on_start(&T, T.st != TS_IDLE);
    tgt_on_rx(&T, 0xA0);
    CHECK_EQ(hal_mock.tx[0], TGT_DEC_ACK);
    // general call
    T.cfg.general_call = true;
    rm.regs[2].value   = 0x77;
    rm.regs[2].reset_value = 0x22;
    hal_mock.tx_n      = 0;
    tgt_on_start(&T, T.st != TS_IDLE);
    tgt_on_rx(&T, 0x00);
    CHECK_EQ(hal_mock.tx[0], TGT_DEC_ACK);
    CHECK(T.gcall);
    tgt_on_rx(&T, 0x06);  // software reset
    CHECK_EQ(rm.regs[2].value, 0x22);
}

void test_target_read(void) {
    tgt_setup();
    T.ptr = 2;
    tgt_on_start(&T, T.st != TS_IDLE);
    tgt_on_rx(&T, 0xA1);
    CHECK_EQ(hal_mock.tx[0], TGT_DEC_ACK | TGT_DEC_TX);
    CHECK_EQ(hal_mock.tx[1], tgt_tx_word(0x12));
    // the SM pulls the decision and the first byte
    hal_mock.tx_level = 0;
    tgt_poll(&T);
    CHECK_EQ(hal_mock.tx_n, 2 + TGT_PREFETCH);
    CHECK_EQ(hal_mock.tx[2], tgt_tx_word(0x13));
    CHECK_EQ(hal_mock.tx[3], tgt_tx_word(0x14));
    // only two bytes were really read (second NACKed by the controller)
    confirm(EV_ADDR, 0xA1, EVF_READ);
    confirm(EV_DATA, 0x12, EVF_READ);
    confirm(EV_DATA, 0x13, EVF_READ | EVF_NACK);
    tgt_on_stop(&T);
    CHECK_EQ(T.ptr, 4);  // prefetched byte 0x14 was not consumed
    CHECK_EQ(T.stats.bytes_tx, 2);
    CHECK_EQ(terr, 0);

    // wrong byte on the bus -> underflow error
    tgt_on_start(&T, T.st != TS_IDLE);
    tgt_on_rx(&T, 0xA1);
    confirm(EV_ADDR, 0xA1, EVF_READ);
    confirm(EV_DATA, 0xFF, EVF_READ | EVF_NACK);
    CHECK(terr & ERR_PIO_UNDERFLOW);
    // address ACK too late -> target timeout
    terr = 0;
    tgt_on_start(&T, T.st != TS_IDLE);
    tgt_on_rx(&T, 0xA0);
    confirm(EV_ADDR, 0xA0, EVF_NACK);
    CHECK(terr & ERR_TARGET_TIMEOUT);
}

void test_target_multibyte_and_flags(void) {
    tgt_setup();
    reg_t r = {0};
    r.access = REG_RW;
    r.size   = 2;
    r.value  = 0xBEEF;
    regmap_define(&rm, 0x10, &r);
    // write 0x1234 big endian
    tgt_on_start(&T, T.st != TS_IDLE);
    tgt_on_rx(&T, 0xA0);
    tgt_on_rx(&T, 0x10);
    tgt_on_rx(&T, 0x12);
    CHECK_EQ(rm.regs[0x10].value, 0xBEEF);  // not committed until complete
    tgt_on_rx(&T, 0x34);
    CHECK_EQ(rm.regs[0x10].value, 0x1234);
    tgt_on_stop(&T);
    // read back with repeated start, little endian
    T.cfg.big_endian = false;
    hal_mock.tx_n    = 0;
    tgt_on_start(&T, T.st != TS_IDLE);
    tgt_on_rx(&T, 0xA0);
    tgt_on_rx(&T, 0x10);
    tgt_on_start(&T, T.st != TS_IDLE);
    hal_mock.tx_n = 0;
    tgt_on_rx(&T, 0xA1);
    CHECK_EQ(hal_mock.tx[1], tgt_tx_word(0x34));
    hal_mock.tx_level = 0;
    tgt_poll(&T);
    CHECK_EQ(hal_mock.tx[2], tgt_tx_word(0x12));

    // 6-byte register: write big endian, read back both byte orders
    tgt_setup();
    r.size  = 6;
    r.value = 0;
    regmap_define(&rm, 0x30, &r);
    tgt_on_start(&T, false);
    tgt_on_rx(&T, 0xA0);
    tgt_on_rx(&T, 0x30);
    static const uint8_t w6[6] = {0x11, 0x22, 0x33, 0x44, 0x55, 0x66};
    for (int i = 0; i < 6; i++) {
        CHECK_EQ(rm.regs[0x30].value, 0);  // committed only when all 6 bytes are in
        tgt_on_rx(&T, w6[i]);
    }
    CHECK_EQ(rm.regs[0x30].value, 0x112233445566ull);
    CHECK_EQ(T.ptr, 0x31);  // pointer advances by one register, not by bytes
    tgt_on_stop(&T);
    for (int le = 0; le < 2; le++) {
        T.cfg.big_endian = !le;
        tgt_on_start(&T, false);
        tgt_on_rx(&T, 0xA0);
        tgt_on_rx(&T, 0x30);
        tgt_on_start(&T, true);
        hal_mock.tx_n = 0;
        tgt_on_rx(&T, 0xA1);
        for (int i = 0; i < 6; i++) {
            hal_mock.tx_level = 0;
            tgt_poll(&T);
        }
        // tx[0] is the address decision, then the prefetched data bytes
        for (int i = 0; i < 6; i++) CHECK_EQ(hal_mock.tx[1 + i], tgt_tx_word(w6[le ? 5 - i : i]));
        tgt_on_stop(&T);
    }

    // read-only register write is NACKed when configured
    tgt_setup();
    r.size   = 1;
    r.access = REG_RO;
    r.value  = 5;
    regmap_define(&rm, 0x20, &r);
    T.cfg.nack_ro_write = true;
    tgt_on_start(&T, T.st != TS_IDLE);
    tgt_on_rx(&T, 0xA0);
    hal_mock.tx_n = 0;
    tgt_on_rx(&T, 0x20);
    CHECK_EQ(hal_mock.tx[0], TGT_DEC_NACK);
    tgt_on_rx(&T, 0x99);  // the NACKed byte still arrives from the SM
    CHECK_EQ(rm.regs[0x20].value, 5);
    CHECK_EQ(T.st, TS_IGNORE);
    CHECK_EQ(T.stats.nack_sent, 1);

    // max write length
    tgt_setup();
    T.cfg.max_write_len = 2;
    tgt_on_start(&T, T.st != TS_IDLE);
    tgt_on_rx(&T, 0xA0);
    tgt_on_rx(&T, 0x00);
    hal_mock.tx_n = 0;
    tgt_on_rx(&T, 0x01);
    CHECK_EQ(hal_mock.tx[0], TGT_DEC_NACK);
}

void test_target_no_autoinc_sequence(void) {
    tgt_setup();
    T.cfg.autoinc = false;
    reg_t r = {0};
    r.access  = REG_RO;
    r.size    = 1;
    r.seq_len = 3;
    regmap_seq_set(&r, 0, 0xA);
    regmap_seq_set(&r, 1, 0xB);
    regmap_seq_set(&r, 2, 0xC);
    regmap_define(&rm, 0x30, &r);
    T.ptr = 0x30;
    tgt_on_start(&T, T.st != TS_IDLE);
    tgt_on_rx(&T, 0xA1);
    hal_mock.tx_level = 0;
    tgt_poll(&T);
    CHECK_EQ(hal_mock.tx[1], tgt_tx_word(0xA));
    CHECK_EQ(hal_mock.tx[2], tgt_tx_word(0xB));
    CHECK_EQ(hal_mock.tx[3], tgt_tx_word(0xC));
    confirm(EV_ADDR, 0xA1, EVF_READ);
    confirm(EV_DATA, 0xA, EVF_READ);
    confirm(EV_DATA, 0xB, EVF_READ | EVF_NACK);
    tgt_on_stop(&T);
    CHECK_EQ(rm.regs[0x30].seq_pos, 2);
    CHECK_EQ(T.ptr, 0x30);
    CHECK_EQ(terr, 0);
}

void test_target_commands(void) {
    tgt_setup();
    tgt_cmd_t c = {0};
    c.code      = 0x9F;
    c.len       = 3;
    c.resp[0]   = 0xEF;
    c.resp[1]   = 0x40;
    c.resp[2]   = 0x18;
    CHECK(tgt_set_cmd(&T, &c));
    CHECK(tgt_find_cmd(&T, 0x9F) != NULL);
    tgt_on_start(&T, T.st != TS_IDLE);
    tgt_on_rx(&T, 0xA0);
    tgt_on_rx(&T, 0x9F);
    CHECK(T.cmd_txn);
    tgt_on_start(&T, T.st != TS_IDLE);  // repeated start
    hal_mock.tx_n = 0;
    tgt_on_rx(&T, 0xA1);
    CHECK_EQ(hal_mock.tx[1], tgt_tx_word(0xEF));
    hal_mock.tx_level = 0;
    tgt_poll(&T);
    CHECK_EQ(hal_mock.tx[2], tgt_tx_word(0x40));
    CHECK_EQ(hal_mock.tx[3], tgt_tx_word(0x18));
    hal_mock.tx_level = 0;
    tgt_poll(&T);
    CHECK_EQ(hal_mock.tx[4], tgt_tx_word(0xFF));  // past the end: default value
    confirm(EV_ADDR, 0xA1, EVF_READ);
    confirm(EV_DATA, 0xEF, EVF_READ);
    tgt_on_stop(&T);
    CHECK_EQ(T.cmd_pending, -1);  // one-shot
    CHECK(tgt_del_cmd(&T, 0x9F));
    CHECK(!tgt_del_cmd(&T, 0x9F));
}

void test_target_self_start(void) {
    tgt_setup();
    hal_mock.where = TGT_SM_RX;  // the bit engine already saw the START itself
    tgt_on_start(&T, false);
    CHECK_EQ(hal_mock.restarts, 0);
    CHECK_EQ(T.st, TS_ADDR);
    tgt_on_rx(&T, 0xA0);
    CHECK_EQ(hal_mock.tx[0], TGT_DEC_ACK);
    hal_mock.where = TGT_SM_RX;
    tgt_on_stop(&T);
    CHECK_EQ(hal_mock.idles, 1);
    // a byte while idle (engine woke on noise) is always answered with NACK
    hal_mock.tx_n = 0;
    tgt_on_rx(&T, 0x12);
    CHECK_EQ(hal_mock.tx_n, 1);
    CHECK_EQ(hal_mock.tx[0], TGT_DEC_NACK);
    // repeated START during a write always forces a restart
    tgt_on_start(&T, false);
    tgt_on_rx(&T, 0xA0);
    tgt_on_start(&T, true);
    CHECK_EQ(hal_mock.restarts, 1);
    // after a NACKed read the engine handles Sr itself: no restart, TX drained
    tgt_on_stop(&T);
    tgt_on_start(&T, false);
    tgt_on_rx(&T, 0xA1);
    confirm(EV_ADDR, 0xA1, EVF_READ);
    confirm(EV_DATA, 0x10, EVF_READ | EVF_NACK);
    CHECK(T.rd_done);
    int drains = hal_mock.drains;
    hal_mock.where = TGT_SM_RX;
    tgt_on_start(&T, true);
    CHECK_EQ(hal_mock.restarts, 1);
    CHECK(hal_mock.drains > drains);
    CHECK_EQ(T.st, TS_ADDR);
}

void test_target_late_decision(void) {
    tgt_setup();
    hal_mock.late = true;  // SCL already high: too late to ACK
    tgt_on_start(&T, false);
    tgt_on_rx(&T, 0xA0);
    CHECK_EQ(hal_mock.tx[0], TGT_DEC_NACK);
    CHECK(terr & ERR_TARGET_TIMEOUT);
    CHECK(!tgt_owns_transaction(&T));
    // with stretching SCL is ours, so lateness is impossible: ACK
    tgt_setup();
    hal_mock.late    = true;
    T.cfg.stretch    = true;
    tgt_on_start(&T, false);
    tgt_on_rx(&T, 0xA0);
    CHECK_EQ(hal_mock.tx[0], TGT_DEC_ACK);
}

void test_target_stretch_watchdog(void) {
    tgt_setup();
    T.cfg.stretch            = true;
    T.cfg.stretch_timeout_us = 100;
    tgt_on_start(&T, T.st != TS_IDLE);
    tgt_on_rx(&T, 0xA0);
    hal_mock.waiting_cpu = true;
    hal_mock.us          = 1000;
    tgt_poll(&T);
    hal_mock.us = 1050;
    tgt_poll(&T);
    CHECK_EQ(terr, 0);
    hal_mock.us = 1200;
    tgt_poll(&T);
    CHECK(terr & ERR_STRETCH_TIMEOUT);
    CHECK_EQ(T.st, TS_IGNORE);
    CHECK_EQ(hal_mock.parks, 1);
}
