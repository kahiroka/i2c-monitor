// Tests: device core (capture, triggers, overflow, watcher) and the command
// protocol end to end (command -> control message -> device -> reply).
#include <stdlib.h>

#include "command.h"
#include "device.h"
#include "hal_mock.h"
#include "test.h"

static device_t    D;
static cap_event_t store[16];

#define START9  mon_mk_event(false, 9)
#define START   mon_mk_event(false, 8)
#define STOP    mon_mk_event(true, 8)
#define B(d, n) mon_mk_byte((d), (n))

static void dev_setup(void) {
    hal_mock_reset();
    device_init(&D, store, 16);
}

static void feed(const uint32_t *w, int n) {
    for (int i = 0; i < n; i++) {
        hal_mock.ts = 1000u + (uint64_t)i;
        device_on_mon_word(&D, w[i]);
    }
}

static int pop_all(cap_event_t *out, int max) { return (int)capbuf_pop(&D.cap, out, (uint32_t)max); }

static void ctl_do(uint8_t op, uint8_t arg) {
    ctl_msg_t  m = {0};
    ctl_resp_t r;
    m.op         = op;
    m.arg        = arg;
    device_handle_ctl(&D, &m, &r);
}

void test_device_capture(void) {
    dev_setup();
    CHECK_EQ(hal_mock.mode, MODE_MONITOR);
    uint32_t txn[] = {STOP, START9, B(0xA0, 0), B(0x01, 0), STOP};
    feed(txn, 5);
    cap_event_t out[32];
    CHECK_EQ(pop_all(out, 32), 0);  // capture not started
    CHECK_EQ(D.stats.events, 5);

    ctl_do(CTL_CAPTURE, CAPA_START);
    feed(txn + 1, 4);
    int n = pop_all(out, 32);
    CHECK_EQ(n, 4);
    CHECK_EQ(out[0].type, EV_START);
    CHECK_EQ(out[1].type, EV_ADDR);
    CHECK_EQ(cap_event_ts(&out[1]), 1001);
    CHECK_EQ(out[3].type, EV_STOP);

    // pause / resume
    ctl_do(CTL_CAPTURE, CAPA_PAUSE);
    feed(txn + 1, 4);
    CHECK_EQ(pop_all(out, 32), 0);
    ctl_do(CTL_CAPTURE, CAPA_RESUME);
    feed(txn + 1, 4);
    CHECK_EQ(pop_all(out, 32), 4);

    // overflow: 16-entry buffer, 4 events per transaction
    for (int i = 0; i < 6; i++) feed(txn + 1, 4);
    CHECK(D.stats.dropped > 0);
    CHECK(D.err_sticky & ERR_BUF_OVERFLOW);
    n = pop_all(out, 32);
    CHECK_EQ(n, 16);
    feed(txn + 1, 4);  // space again: overflow marker first
    n = pop_all(out, 32);
    CHECK_EQ(out[0].type, EV_OVERFLOW);
    CHECK_EQ(((uint32_t)out[0].addr << 8) | out[0].data, 8);
    CHECK_EQ(out[1].type, EV_START);
}

void test_device_trigger(void) {
    dev_setup();
    ctl_msg_t  m = {0};
    ctl_resp_t r;
    m.op               = CTL_SET_TRIGGER;
    m.u.trig.enabled   = true;
    m.u.trig.events    = TRIG_EV_DATA;
    m.u.trig.addr      = 0x50;
    m.u.trig.rw        = 0;
    m.u.trig.data      = 0x42;
    m.u.trig.data_mask = 0xFF;
    device_handle_ctl(&D, &m, &r);
    ctl_do(CTL_CAPTURE, CAPA_START);
    CHECK_EQ(D.cap_state, CAP_ARMED);
    uint32_t a[] = {STOP, START9, B(0xA0, 0), B(0x41, 0), STOP, START9, B(0xA2, 0), B(0x42, 0), STOP,
                    START9, B(0xA0, 0), B(0x42, 0), B(0x43, 0), STOP};
    feed(a, 14);
    CHECK_EQ(D.cap_state, CAP_RUNNING);
    cap_event_t out[16];
    int         n = pop_all(out, 16);
    CHECK_EQ(n, 4);
    CHECK_EQ(out[0].type, EV_TRIGGER);
    CHECK_EQ(out[0].data, 0x42);
    CHECK_EQ(out[1].type, EV_DATA);
    CHECK_EQ(out[2].data, 0x43);
    CHECK_EQ(out[3].type, EV_STOP);

    trigger_t t = {true, TRIG_EV_NACK, -1, -1, -1, 0xFF};
    cap_event_t e = {0};
    e.type        = EV_DATA;
    CHECK(!trigger_match(&t, &e));
    e.flags = EVF_NACK;
    CHECK(trigger_match(&t, &e));
    t.events = TRIG_EV_ERROR;
    e.err    = ERR_DATA_NACK;
    CHECK(!trigger_match(&t, &e));  // NACK is not a bus error
    e.err = ERR_BUS_START_STOP;
    CHECK(trigger_match(&t, &e));
}

void test_device_target_mode(void) {
    dev_setup();
    ctl_msg_t  m = {0};
    ctl_resp_t r;
    m.op = CTL_GET_CFG;
    device_handle_ctl(&D, &m, &r);
    m.u.cfg      = r.u.cfg;
    m.u.cfg.mode = MODE_MONITOR_TARGET;
    m.op         = CTL_SET_CFG;
    device_handle_ctl(&D, &m, &r);
    CHECK_EQ(r.status, CTL_OK);
    CHECK_EQ(hal_mock.mode, MODE_MONITOR_TARGET);
    hal_mock.where = TGT_SM_IDLE;
    CHECK(D.tgt.active);

    reg_t reg = {0};
    reg.access = REG_RW;
    reg.size   = 1;
    regmap_define(&D.rm, 0x05, &reg);

    // controller writes 0x77 to register 5 of 0x50
    device_on_mon_word(&D, STOP);
    ctl_do(CTL_CAPTURE, CAPA_START);
    device_on_mon_word(&D, START9);
    CHECK_EQ(hal_mock.restarts, 1);
    device_on_tgt_word(&D, 0xA0);
    device_on_mon_word(&D, B(0xA0, 0));
    device_on_tgt_word(&D, 0x05);
    device_on_mon_word(&D, B(0x05, 0));
    device_on_tgt_word(&D, 0x77);
    device_on_mon_word(&D, B(0x77, 0));
    device_on_mon_word(&D, STOP);
    CHECK_EQ(D.rm.regs[5].value, 0x77);
    cap_event_t out[16];
    int         n = pop_all(out, 16);
    CHECK_EQ(n, 5);
    CHECK_EQ(out[1].flags, EVF_TARGET | EVF_EMU);
    CHECK_EQ(out[2].flags, EVF_TARGET | EVF_EMU);

    // target-only mode: nothing recorded, emulation still works
    m.u.cfg.mode = MODE_TARGET;
    device_handle_ctl(&D, &m, &r);
    device_on_mon_word(&D, START9);
    device_on_tgt_word(&D, 0xA0);
    device_on_mon_word(&D, B(0xA0, 0));
    device_on_tgt_word(&D, 0x05);
    device_on_tgt_word(&D, 0x78);
    device_on_mon_word(&D, STOP);
    CHECK_EQ(D.rm.regs[5].value, 0x78);
    CHECK_EQ(pop_all(out, 16), 0);
}

void test_device_watcher(void) {
    dev_setup();
    ctl_do(CTL_CAPTURE, CAPA_START);
    D.cfg.stretch_threshold_us = 50;
    D.cfg.stuck_timeout_ms     = 2;
    device_on_mon_word(&D, STOP);
    device_on_mon_word(&D, START9);
    hal_mock.us = 100;
    device_poll(&D, 0x1);  // SCL low
    hal_mock.us = 200;
    device_poll(&D, 0x1);
    device_on_mon_word(&D, B(0xA0, 0));
    hal_mock.us = 3000;
    device_poll(&D, 0x1);
    device_poll(&D, 0x1);
    cap_event_t out[16];
    int         n = pop_all(out, 16);
    CHECK_EQ(n, 4);
    CHECK(out[2].flags & EVF_STRETCH);
    CHECK_EQ(out[3].type, EV_ERROR);
    CHECK_EQ(out[3].err, ERR_SCL_STUCK_LOW);
    CHECK_EQ(D.stats.err_counts[10], 1);
    device_poll(&D, 0x3);
    CHECK(!D.scl_low);
}

// ------------------------------------------------------- command layer ----

static char   outbuf[65536];
static size_t outlen;

static int env_ctl(ctl_msg_t *m, ctl_resp_t *r) {
    device_handle_ctl(&D, m, r);
    return r->status;
}
static bool env_write(const void *b, size_t n) {
    if (outlen + n >= sizeof(outbuf)) return false;
    memcpy(outbuf + outlen, b, n);
    outlen += n;
    outbuf[outlen] = 0;
    return true;
}
static bool     env_conn(void) { return true; }
static size_t   env_avail(void) { return 4096; }
static int      rebooted;
static void     env_reboot(bool bl) { rebooted = bl ? 2 : 1; }
static uint32_t env_up(void) { return 1234; }
static uint32_t env_hz(uint8_t r) { return r ? 125000000u : 1000000u; }

static const char *cmd(const char *line) {
    static char l[2048];
    outlen    = 0;
    outbuf[0] = 0;
    strcpy(l, line);
    cmd_handle_line(l, strlen(l));
    return outbuf;
}

static void cmd_setup(void) {
    dev_setup();
    static cmd_env_t env;
    env.ctl         = env_ctl;
    env.write       = env_write;
    env.connected   = env_conn;
    env.write_avail = env_avail;
    env.reboot      = env_reboot;
    env.uptime_ms   = env_up;
    env.ts_hz       = env_hz;
    env.cap         = &D.cap;
    env.sys_hz      = 125000000;
    env.sda_pin     = 4;
    env.scl_pin     = 5;
    cmd_init(&env);
}

void test_command_basic(void) {
    cmd_setup();
    CHECK_STR_CONTAINS(cmd("{\"cmd\":\"PING\",\"id\":3}"), "{\"id\":3,\"ok\":true,\"cmd\":\"PING\",\"uptime_ms\":1234}\n");
    CHECK_STR_CONTAINS(cmd("{\"cmd\":\"GET_INFO\"}"), "\"protocol\":1");
    CHECK_STR_CONTAINS(cmd("{\"cmd\":\"GET_INFO\"}"), "\"ts_hz\":1000000");
    CHECK_STR_CONTAINS(cmd("{\"cmd\":\"NOPE\"}"), "\"ok\":false");
    CHECK_STR_CONTAINS(cmd("{\"cmd\":"), "invalid JSON");
    CHECK_STR_CONTAINS(cmd("{\"x\":1}"), "missing 'cmd'");
    CHECK_STR_CONTAINS(cmd("{\"cmd\":\"HELP\"}"), "SET_REGISTER");
    CHECK_STR_CONTAINS(cmd("get_status"), "\"mode\":\"monitor\"");
    CHECK_STR_CONTAINS(cmd("GET_STATUS"), "\"capture\":\"stopped\"");
}

void test_command_config(void) {
    cmd_setup();
    CHECK_STR_CONTAINS(cmd("{\"cmd\":\"SET_MODE\",\"mode\":\"monitor+target\"}"), "\"mode\":\"monitor+target\"");
    CHECK_EQ(hal_mock.mode, MODE_MONITOR_TARGET);
    CHECK_STR_CONTAINS(cmd("SET_MODE mode=both"), "\"ok\":true");
    CHECK_STR_CONTAINS(cmd("SET_MODE mode=bogus"), "invalid mode");
    CHECK_STR_CONTAINS(cmd("SET_MODE"), "missing 'mode'");
    CHECK_STR_CONTAINS(cmd("{\"cmd\":\"SET_ADDRESS\",\"address\":\"0x3C\",\"general_call\":true}"),
                       "\"address\":60");
    CHECK_EQ(D.tgt.cfg.addr, 0x3C);
    CHECK(D.tgt.cfg.general_call);
    CHECK_STR_CONTAINS(cmd("SET_ADDRESS address=200"), "out of range");
    CHECK_STR_CONTAINS(cmd("SET_CONFIG stretch=true stretch_timeout_us=5000 ts_res=cycles"), "\"ts_hz\":125000000");
    CHECK(hal_mock.stretch);
    CHECK_EQ(hal_mock.ts_res, 1);
    CHECK_STR_CONTAINS(cmd("SET_CONFIG strech=true"), "unknown parameter 'strech'");
    CHECK_STR_CONTAINS(cmd("GET_CONFIG"), "\"stretch_timeout_us\":5000");
}

void test_command_registers(void) {
    cmd_setup();
    const char *o = cmd("{\"cmd\":\"SET_REGISTER\",\"reg\":16,\"value\":4660,\"size\":2,\"access\":\"ro\","
                        "\"flags\":[\"counter\"]}");
    CHECK_STR_CONTAINS(o, "\"value\":4660");
    CHECK_STR_CONTAINS(o, "\"access\":\"ro\"");
    CHECK_STR_CONTAINS(o, "\"flags\":[\"counter\"]");
    CHECK_EQ(D.rm.regs[16].reset_value, 4660);
    CHECK_STR_CONTAINS(cmd("SET_REGISTER reg=16 value=0x10000"), "does not fit");
    o = cmd("SET_REGISTER reg=0x40 size=6 value=0xFFFFFFFFFFFF reset=0x123456789ABC seq=0x800000000000,1");
    CHECK_STR_CONTAINS(o, "\"size\":6");
    CHECK_STR_CONTAINS(o, "\"value\":281474976710655");
    CHECK_STR_CONTAINS(o, "\"reset\":20015998343868");
    CHECK_STR_CONTAINS(o, "\"seq\":[140737488355328,1]");
    CHECK_EQ(D.rm.regs[0x40].value, 0xFFFFFFFFFFFFull);
    CHECK_STR_CONTAINS(cmd("SET_REGISTER reg=0x40 value=0x1000000000000"), "\"ok\":false");
    CHECK_STR_CONTAINS(cmd("SET_REGISTER reg=0x41 size=7"), "\"ok\":false");
    CHECK_STR_CONTAINS(cmd("SET_REGISTER reg=0x41 size=2 reset=0x10000"), "does not fit");
    CHECK_STR_CONTAINS(cmd("GET_INFO"), "\"register_size_max\":6");
    cmd("DELETE_REGISTER reg=0x40");
    CHECK_STR_CONTAINS(cmd("SET_REGISTER reg=0x20 seq=1,2,3 access=ro"), "\"seq\":[1,2,3]");
    CHECK_EQ(D.rm.regs[0x20].seq_len, 3);
    CHECK_STR_CONTAINS(cmd("{\"cmd\":\"SET_REGISTER\",\"regs\":[{\"reg\":1,\"value\":1},{\"reg\":2,\"value\":2}]}"),
                       "\"count\":2");
    o = cmd("GET_REGISTER");
    CHECK_STR_CONTAINS(o, "\"reg\":1,");
    CHECK_STR_CONTAINS(o, "\"reg\":2,");
    CHECK_STR_CONTAINS(o, "\"reg\":16,");
    CHECK_STR_CONTAINS(cmd("GET_REGISTER reg=3"), "\"defined\":false");
    CHECK_STR_CONTAINS(cmd("DELETE_REGISTER reg=1"), "\"ok\":true");
    CHECK_EQ(D.rm.regs[1].access, REG_UNMAPPED);
    CHECK_STR_CONTAINS(cmd("SET_REGISTER reg=1 bogus=1"), "unknown parameter");
    CHECK_STR_CONTAINS(cmd("SET_COMMAND code=0x9F response=0xEF,0x40"), "\"ok\":true");
    CHECK_STR_CONTAINS(cmd("GET_COMMANDS"), "{\"code\":159,\"response\":[239,64]}");
    CHECK_STR_CONTAINS(cmd("SET_TRIGGER event=addr,nack addr=0x50 rw=w"), "\"event\":[\"addr\",\"nack\"]");
    CHECK_EQ(D.trig.addr, 0x50);
    CHECK_EQ(D.trig.rw, 0);
    CHECK_STR_CONTAINS(cmd("SET_TRIGGER enabled=false"), "\"enabled\":false");
}

void test_command_capture(void) {
    cmd_setup();
    uint32_t txn[] = {STOP, START9, B(0xA0, 0), B(0x01, 1), STOP};
    feed(txn, 1);  // synchronise before capturing
    CHECK_STR_CONTAINS(cmd("START_CAPTURE"), "\"capture\":\"running\"");
    feed(txn + 1, 4);
    const char *o = cmd("GET_CAPTURE max=2");
    CHECK_STR_CONTAINS(o, "\"type\":\"START\"");
    CHECK_STR_CONTAINS(o, "\"type\":\"ADDR\",\"addr\":80,\"data\":160,\"rw\":\"W\",\"ack\":true");
    CHECK_STR_CONTAINS(o, "\"count\":2,\"remaining\":2");
    o = cmd("GET_CAPTURE format=bin");
    // binary frame: A5 5A 01 len=24 00 + 2 events + checksum, then the JSON reply
    CHECK_EQ((uint8_t)o[0], 0xA5);
    CHECK_EQ((uint8_t)o[1], 0x5A);
    CHECK_EQ((uint8_t)o[2], 0x01);
    CHECK_EQ((uint8_t)o[3], 24);
    cap_event_t e[2];
    memcpy(e, o + 5, sizeof(e));
    CHECK_EQ(e[0].type, EV_DATA);
    CHECK_EQ(e[0].err, ERR_DATA_NACK);
    CHECK_EQ(e[1].type, EV_STOP);
    uint8_t x = 0;
    for (int i = 0; i < 24; i++) x ^= (uint8_t)o[5 + i];
    CHECK_EQ((uint8_t)o[29], x);
    CHECK_STR_CONTAINS(o + 30, "\"count\":2");

    // streaming
    CHECK_STR_CONTAINS(cmd("SET_STREAM enabled=true format=json"), "\"streaming\":true");
    feed(txn + 1, 4);
    outlen = 0;
    cmd_stream_poll();
    CHECK_STR_CONTAINS(outbuf, "{\"event\":{\"t\":1000,\"type\":\"START\"}}\n");
    CHECK_STR_CONTAINS(cmd("STOP_CAPTURE"), "\"capture\":\"stopped\"");
    CHECK_STR_CONTAINS(cmd("GET_STATUS"), "\"data_nack\":2");
    CHECK_STR_CONTAINS(cmd("CLEAR_ERRORS"), "\"ok\":true");
    CHECK_STR_CONTAINS(cmd("GET_STATUS"), "\"data_nack\":0");
    CHECK_STR_CONTAINS(cmd("RESET type=soft"), "\"type\":\"soft\"");
    CHECK_STR_CONTAINS(cmd("RESET type=bootloader"), "\"ok\":true");
    CHECK_EQ(rebooted, 2);
}
