#include "command.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "json.h"

#define NTOK      640  // enough for a 64-register bulk SET_REGISTER
#define LINE_MAX_ 2048

static const cmd_env_t *env;
static jw_t             W;
static char             wbuf[1024];
static jtok_t           toks[NTOK];
static ctl_msg_t        cm;
static ctl_resp_t       cr;
static uint32_t         ctl_seq;
static bool             stream_on;
static bool             stream_json;
static uint32_t         usb_errors;
static cap_event_t      evbuf[FRAME_MAX_EVENTS];
static char             textbuf[LINE_MAX_ * 2];

typedef struct {
    const char *js;
    int         n;
    int         obj;
    bool        has_id;
    int64_t     id;
    char        cmd[32];
    char        err[112];
} req_t;
static req_t R;

// ---------------------------------------------------------------- names ----

static const char *const mode_names[]   = {"disabled", "monitor", "target", "monitor+target"};
static const char *const cap_names[]    = {"stopped", "armed", "running", "paused"};
static const char *const tgt_names[]    = {"idle", "addr", "write", "read", "ignore"};
static const char *const ev_names[]     = {"NONE", "START", "RESTART", "STOP", "ADDR",
                                           "DATA", "ERROR", "OVERFLOW", "TRIGGER"};
static const char *const err_names[ERR_COUNT] = {
    "bus_start_stop", "unexpected",      "addr_nack", "data_nack",      "buf_overflow",  "pio_overflow",
    "pio_underflow",  "stretch_timeout", "usb",       "target_timeout", "scl_stuck_low", "sda_stuck_low"};
static const char *const access_names[] = {"none", "ro", "wo", "rw"};
static const char *const regf_names[]   = {"counter", "clear_on_read", "w1c", "seq_hold"};
static const char *const trig_names[]   = {"start", "stop", "addr", "data", "nack", "error"};
static const char *const evf_names[]    = {"nack", "read", "emu", "target", "gcall", "stretch", "10bit"};
#define NAMES(a) (int)(sizeof(a) / sizeof((a)[0]))

// -------------------------------------------------------------- helpers ----

static void wflush(const char *b, size_t n) {
    if (!env->write(b, n)) usb_errors++;
}

static void fail(const char *fmt, ...) {
    if (R.err[0]) return;  // keep the first error
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(R.err, sizeof(R.err), fmt, ap);
    va_end(ap);
}

static int tok(const char *key) { return json_obj_get(R.js, toks, R.n, R.obj, key); }

static int name_index(const char *const *names, int n, const jtok_t *t) {
    for (int i = 0; i < n; i++)
        if (json_tok_streq(R.js, t, names[i])) return i;
    return -1;
}

static bool get_int(const char *key, int64_t min, int64_t max, int64_t *out) {
    int i = tok(key);
    if (i < 0) return false;
    int64_t v;
    if (!json_tok_int(R.js, &toks[i], &v)) {
        fail("'%s' must be an integer", key);
        return false;
    }
    if (v < min || v > max) {
        fail("'%s' out of range", key);
        return false;
    }
    *out = v;
    return true;
}

static bool get_bool(const char *key, bool *out) {
    int i = tok(key);
    if (i < 0) return false;
    if (!json_tok_bool(R.js, &toks[i], out)) {
        fail("'%s' must be true or false", key);
        return false;
    }
    return true;
}

static bool get_name(const char *key, const char *const *names, int n, int *out) {
    int i = tok(key);
    if (i < 0) return false;
    int k = name_index(names, n, &toks[i]);
    if (k < 0) {
        fail("invalid value for '%s'", key);
        return false;
    }
    *out = k;
    return true;
}

// Integer array (JSON array of numbers / numeric strings). Returns count or -1 if absent.
static int get_bytes(const char *key, uint8_t *out, int max) {
    int a = tok(key);
    if (a < 0) return -1;
    if (toks[a].type != JT_ARR) {
        fail("'%s' must be an array", key);
        return -1;
    }
    if (toks[a].size > max) {
        fail("'%s' too long (max %d)", key, max);
        return -1;
    }
    for (int k = 0; k < toks[a].size; k++) {
        int     e = json_arr_get(toks, R.n, a, k);
        int64_t v;
        if (e < 0 || !json_tok_int(R.js, &toks[e], &v) || v < 0 || v > 255) {
            fail("'%s' must contain bytes (0..255)", key);
            return -1;
        }
        out[k] = (uint8_t)v;
    }
    return toks[a].size;
}

// Bitmask from a name or an array of names (or a plain integer).
static bool get_mask(const char *key, const char *const *names, int n, uint32_t *out) {
    int i = tok(key);
    if (i < 0) return false;
    int64_t v;
    if (toks[i].type == JT_PRIM && json_tok_int(R.js, &toks[i], &v)) {
        *out = (uint32_t)v;
        return true;
    }
    uint32_t m = 0;
    if (toks[i].type == JT_STR) {
        if (json_tok_streq(R.js, &toks[i], "any") || json_tok_streq(R.js, &toks[i], "none")) {
            *out = 0;
            return true;
        }
        int k = name_index(names, n, &toks[i]);
        if (k < 0) {
            fail("invalid value for '%s'", key);
            return false;
        }
        *out = 1u << k;
        return true;
    }
    if (toks[i].type != JT_ARR) {
        fail("invalid value for '%s'", key);
        return false;
    }
    for (int j = 0; j < toks[i].size; j++) {
        int e = json_arr_get(toks, R.n, i, j);
        int k = e < 0 ? -1 : name_index(names, n, &toks[e]);
        if (k < 0) {
            fail("invalid value in '%s'", key);
            return false;
        }
        m |= 1u << k;
    }
    *out = m;
    return true;
}

static bool only_keys(const char *const *allowed) {
    int i = R.obj + 1;
    for (int k = 0; k < toks[R.obj].size && i < R.n; k++) {
        bool ok = false;
        for (const char *const *a = allowed; *a; a++)
            if (json_tok_streq(R.js, &toks[i], *a)) ok = true;
        if (!ok) {
            char key[32];
            if (json_tok_str(R.js, &toks[i], key, sizeof(key)) < 0) strcpy(key, "?");
            fail("unknown parameter '%s'", key);
            return false;
        }
        i = json_skip(toks, R.n, i + 1);
    }
    return true;
}

static int ctl(uint8_t op, uint8_t arg) {
    cm.op  = op;
    cm.arg = arg;
    cm.seq = ++ctl_seq;
    return env->ctl(&cm, &cr);
}

static bool ctl_ok(uint8_t op, uint8_t arg) {
    int s = ctl(op, arg);
    if (s == CTL_OK) return true;
    if (s == CTL_E_TIMEOUT) fail("core 0 did not respond");
    else if (s == CTL_E_FULL) fail("table full");
    else if (s == CTL_E_NOTFOUND) fail("not found");
    else fail("rejected by device");
    return false;
}

// ---------------------------------------------------------------- reply ----

static void reply_begin(bool ok) {
    jw_init(&W, wbuf, sizeof(wbuf));
    W.flush = wflush;
    jw_obj_begin(&W);
    if (R.has_id) jw_kint(&W, "id", R.id);
    jw_kbool(&W, "ok", ok);
    if (R.cmd[0]) jw_kstr(&W, "cmd", R.cmd);
}

static void reply_end(void) {
    jw_obj_end(&W);
    jw_raw(&W, "\n");
    wflush(W.buf, W.len);
    W.len = 0;
}

static void reply_error(const char *msg) {
    reply_begin(false);
    jw_kstr(&W, "error", msg);
    reply_end();
}

static void write_names(const char *key, const char *const *names, int n, uint32_t mask) {
    jw_key(&W, key);
    jw_arr_begin(&W);
    for (int i = 0; i < n; i++)
        if (mask & (1u << i)) jw_str(&W, names[i]);
    jw_arr_end(&W);
}

static void write_event(const cap_event_t *e) {
    jw_obj_begin(&W);
    jw_kuint(&W, "t", cap_event_ts(e));
    jw_kstr(&W, "type", e->type < NAMES(ev_names) ? ev_names[e->type] : "?");
    if (e->type == EV_OVERFLOW) {
        jw_kuint(&W, "lost", ((uint32_t)e->addr << 8) | e->data);
    } else {
        if (e->addr != ADDR_NONE) jw_kint(&W, "addr", e->addr);
        if (e->type == EV_ADDR || e->type == EV_DATA || e->type == EV_TRIGGER) {
            jw_kint(&W, "data", e->data);
            jw_kstr(&W, "rw", (e->flags & EVF_READ) ? "R" : "W");
            jw_kbool(&W, "ack", !(e->flags & EVF_NACK));
        }
    }
    if (e->flags) write_names("flags", evf_names, NAMES(evf_names), e->flags);
    if (e->err) write_names("errors", err_names, ERR_COUNT, e->err);
    jw_obj_end(&W);
}

static void write_cfg(const dev_cfg_t *c) {
    jw_key(&W, "config");
    jw_obj_begin(&W);
    jw_kstr(&W, "mode", mode_names[c->mode & 3]);
    jw_kint(&W, "address", c->tgt.addr);
    jw_kbool(&W, "address_enabled", c->tgt.addr_enabled);
    jw_kbool(&W, "general_call", c->tgt.general_call);
    jw_kbool(&W, "stretch", c->tgt.stretch);
    jw_kuint(&W, "stretch_timeout_us", c->tgt.stretch_timeout_us);
    jw_kbool(&W, "autoinc", c->tgt.autoinc);
    jw_kbool(&W, "big_endian", c->tgt.big_endian);
    jw_kint(&W, "default_value", c->tgt.default_value);
    jw_kbool(&W, "nack_ro_write", c->tgt.nack_ro_write);
    jw_kbool(&W, "nack_unmapped_write", c->tgt.nack_unmapped_write);
    jw_kint(&W, "max_write_len", c->tgt.max_write_len);
    jw_kint(&W, "busy_nack", c->tgt.busy_nack);
    jw_kstr(&W, "ts_res", c->ts_res == TS_RES_CYCLES ? "cycles" : "us");
    jw_kuint(&W, "ts_hz", env->ts_hz(c->ts_res));
    jw_kuint(&W, "stretch_threshold_us", c->stretch_threshold_us);
    jw_kuint(&W, "stuck_timeout_ms", c->stuck_timeout_ms);
    jw_obj_end(&W);
}

static void write_reg(uint8_t n, const reg_t *r) {
    jw_obj_begin(&W);
    jw_kint(&W, "reg", n);
    jw_kstr(&W, "access", access_names[r->access & 3]);
    jw_kint(&W, "size", r->size);
    jw_kuint(&W, "value", r->value);
    jw_kuint(&W, "reset", r->reset_value);
    write_names("flags", regf_names, NAMES(regf_names), r->flags);
    if (r->seq_len) {
        jw_key(&W, "seq");
        jw_arr_begin(&W);
        for (int i = 0; i < r->seq_len; i++) jw_uint(&W, regmap_seq_get(r, i));
        jw_arr_end(&W);
        jw_kint(&W, "seq_pos", r->seq_pos);
    }
    jw_obj_end(&W);
}

static void write_trigger(const trigger_t *t) {
    jw_key(&W, "trigger");
    jw_obj_begin(&W);
    jw_kbool(&W, "enabled", t->enabled);
    write_names("event", trig_names, NAMES(trig_names), t->events);
    if (t->addr >= 0) jw_kint(&W, "addr", t->addr);
    if (t->rw >= 0) jw_kstr(&W, "rw", t->rw ? "r" : "w");
    if (t->data >= 0) {
        jw_kint(&W, "data", t->data);
        jw_kint(&W, "data_mask", t->data_mask);
    }
    jw_obj_end(&W);
}

static void send_frame(const cap_event_t *ev, uint32_t n) {
    uint32_t       size = n * sizeof(cap_event_t);
    const uint8_t *p    = (const uint8_t *)ev;
    uint8_t        hdr[5] = {FRAME_SYNC0, FRAME_SYNC1, FRAME_EVENTS, (uint8_t)size, (uint8_t)(size >> 8)};
    uint8_t        x      = 0;
    for (uint32_t i = 0; i < size; i++) x ^= p[i];
    bool ok = env->write(hdr, sizeof(hdr)) && env->write(p, size) && env->write(&x, 1);
    if (!ok) usb_errors++;
}

// -------------------------------------------------------------- commands ---

static bool h_ping(void) {
    reply_begin(true);
    jw_kuint(&W, "uptime_ms", env->uptime_ms());
    reply_end();
    return true;
}

static bool h_help(void);

static bool h_info(void) {
    if (!ctl_ok(CTL_GET_CFG, 0)) return false;
    uint8_t ts_res = cr.u.cfg.ts_res;
    reply_begin(true);
    jw_kstr(&W, "name", FW_NAME);
    jw_kstr(&W, "version", FW_VERSION);
    jw_kint(&W, "protocol", PROTOCOL_VERSION);
    jw_kstr(&W, "mcu", FW_MCU);
    jw_kuint(&W, "sys_hz", env->sys_hz);
    jw_kint(&W, "sda_pin", env->sda_pin);
    jw_kint(&W, "scl_pin", env->scl_pin);
    jw_kuint(&W, "buffer_events", capbuf_size(env->cap));
    jw_kint(&W, "event_size", (int64_t)sizeof(cap_event_t));
    jw_kuint(&W, "ts_hz", env->ts_hz(ts_res));
    jw_kint(&W, "registers", REGMAP_NREGS);
    jw_kint(&W, "commands_max", TGT_NCMDS);
    jw_kint(&W, "command_response_max", TGT_CMD_RESP_MAX);
    jw_kint(&W, "seq_max", REG_SEQ_MAX);
    jw_kint(&W, "register_size_max", REG_SIZE_MAX);
    jw_key(&W, "modes");
    jw_arr_begin(&W);
    for (int i = 0; i < 4; i++) jw_str(&W, mode_names[i]);
    jw_arr_end(&W);
    reply_end();
    return true;
}

static bool h_status(void) {
    if (!ctl_ok(CTL_GET_STATUS, 0)) return false;
    dev_status_t *s = &cr.u.st;
    reply_begin(true);
    jw_kstr(&W, "mode", mode_names[s->mode & 3]);
    jw_kstr(&W, "capture", cap_names[s->cap_state & 3]);
    jw_kbool(&W, "streaming", stream_on);
    jw_kuint(&W, "buffered", capbuf_count(env->cap));
    jw_kuint(&W, "buffer_size", capbuf_size(env->cap));
    jw_kuint(&W, "events", s->stats.events);
    jw_kuint(&W, "captured", s->stats.captured);
    jw_kuint(&W, "dropped", s->stats.dropped);
    jw_kuint(&W, "transactions", s->stats.transactions);
    jw_kuint(&W, "bytes", s->stats.bytes);
    jw_key(&W, "errors");
    jw_obj_begin(&W);
    for (int i = 0; i < ERR_COUNT; i++) {
        uint32_t c = s->stats.err_counts[i];
        if (i == 8) c += usb_errors;  // USB errors are counted on core 1
        jw_kuint(&W, err_names[i], c);
    }
    jw_obj_end(&W);
    write_names("error_flags", err_names, ERR_COUNT, s->err_sticky | (usb_errors ? ERR_USB : 0));
    jw_key(&W, "target");
    jw_obj_begin(&W);
    jw_kstr(&W, "state", tgt_names[s->tgt_state < NAMES(tgt_names) ? s->tgt_state : 0]);
    jw_kint(&W, "reg_ptr", s->reg_ptr);
    jw_kuint(&W, "addr_match", s->tgt.addr_match);
    jw_kuint(&W, "busy_nacked", s->tgt.addr_nack);
    jw_kuint(&W, "writes", s->tgt.writes);
    jw_kuint(&W, "reads", s->tgt.reads);
    jw_kuint(&W, "bytes_rx", s->tgt.bytes_rx);
    jw_kuint(&W, "bytes_tx", s->tgt.bytes_tx);
    jw_kuint(&W, "nack_sent", s->tgt.nack_sent);
    jw_kuint(&W, "max_latency_us", s->tgt.max_latency_us);
    jw_obj_end(&W);
    jw_key(&W, "bus");
    jw_obj_begin(&W);
    jw_kint(&W, "sda", s->bus_pins & 1);
    jw_kint(&W, "scl", (s->bus_pins >> 1) & 1);
    jw_obj_end(&W);
    jw_kuint(&W, "uptime_ms", env->uptime_ms());
    reply_end();
    return true;
}

static bool parse_mode(const jtok_t *t, uint8_t *mode) {
    int k = name_index(mode_names, 4, t);
    if (k < 0) {
        if (json_tok_streq(R.js, t, "both") || json_tok_streq(R.js, t, "monitor_target")) k = MODE_MONITOR_TARGET;
        else if (json_tok_streq(R.js, t, "off")) k = MODE_DISABLED;
    }
    if (k < 0) return false;
    *mode = (uint8_t)k;
    return true;
}

static const char *const cfg_keys[] = {"cmd", "id", "mode", "address", "enabled", "address_enabled",
                                       "general_call", "stretch", "stretch_timeout_us", "autoinc",
                                       "big_endian", "default_value", "nack_ro_write", "nack_unmapped_write",
                                       "max_write_len", "busy_nack", "ts_res", "stretch_threshold_us",
                                       "stuck_timeout_ms", NULL};

static bool apply_config(void) {
    if (!only_keys(cfg_keys)) return false;
    if (!ctl_ok(CTL_GET_CFG, 0)) return false;
    dev_cfg_t c = cr.u.cfg;
    int64_t   v;
    bool      b;
    int       k;
    int       i = tok("mode");
    if (i >= 0 && !parse_mode(&toks[i], &c.mode)) fail("invalid mode (disabled|monitor|target|monitor+target)");
    if (get_int("address", 0, 0x7F, &v)) c.tgt.addr = (uint8_t)v;
    if (get_bool("enabled", &b)) c.tgt.addr_enabled = b;
    if (get_bool("address_enabled", &b)) c.tgt.addr_enabled = b;
    if (get_bool("general_call", &b)) c.tgt.general_call = b;
    if (get_bool("stretch", &b)) c.tgt.stretch = b;
    if (get_int("stretch_timeout_us", 1, 10000000, &v)) c.tgt.stretch_timeout_us = (uint32_t)v;
    if (get_bool("autoinc", &b)) c.tgt.autoinc = b;
    if (get_bool("big_endian", &b)) c.tgt.big_endian = b;
    if (get_int("default_value", 0, 255, &v)) c.tgt.default_value = (uint8_t)v;
    if (get_bool("nack_ro_write", &b)) c.tgt.nack_ro_write = b;
    if (get_bool("nack_unmapped_write", &b)) c.tgt.nack_unmapped_write = b;
    if (get_int("max_write_len", 0, 65535, &v)) c.tgt.max_write_len = (uint16_t)v;
    if (get_int("busy_nack", 0, 65535, &v)) c.tgt.busy_nack = (uint16_t)v;
    static const char *const ts_names[] = {"us", "cycles"};
    if (get_name("ts_res", ts_names, 2, &k)) c.ts_res = (uint8_t)k;
    if (get_int("stretch_threshold_us", 0, 10000000, &v)) c.stretch_threshold_us = (uint32_t)v;
    if (get_int("stuck_timeout_ms", 0, 600000, &v)) c.stuck_timeout_ms = (uint32_t)v;
    if (R.err[0]) return false;
    cm.u.cfg = c;
    if (!ctl_ok(CTL_SET_CFG, 0)) return false;
    reply_begin(true);
    write_cfg(&cr.u.cfg);
    reply_end();
    return true;
}

static bool h_set_config(void) { return apply_config(); }

static bool h_set_mode(void) {
    if (tok("mode") < 0) {
        fail("missing 'mode'");
        return false;
    }
    return apply_config();
}

static bool h_set_address(void) {
    if (tok("address") < 0 && tok("enabled") < 0) {
        fail("missing 'address'");
        return false;
    }
    return apply_config();
}

static bool h_get_config(void) {
    if (!ctl_ok(CTL_GET_CFG, 0)) return false;
    reply_begin(true);
    write_cfg(&cr.u.cfg);
    reply_end();
    return true;
}

// ---- registers ----

static const char *const reg_keys[] = {"cmd", "id", "reg", "value", "reset", "size", "access", "flags", "seq", NULL};

// Parse one register definition from object token `obj`.
static bool parse_reg(int obj, uint8_t *reg_out, reg_t *def) {
    int saved = R.obj;
    R.obj     = obj;
    int64_t v;
    if (!only_keys(reg_keys)) goto out;
    if (!get_int("reg", 0, 255, &v)) {
        fail("missing 'reg'");
        goto out;
    }
    *reg_out = (uint8_t)v;
    if (!ctl_ok(CTL_GET_REG, *reg_out)) goto out;
    *def          = cr.u.reg;
    bool was_new  = def->access == REG_UNMAPPED;
    if (was_new) {
        memset(def, 0, sizeof(*def));
        def->size   = 1;
        def->access = REG_RW;
    }
    int k;
    if (get_int("size", 1, REG_SIZE_MAX, &v)) def->size = (uint8_t)v;
    if (get_name("access", access_names, 4, &k)) def->access = (uint8_t)k;
    if (def->access == REG_UNMAPPED) fail("access 'none' not allowed here (use DELETE_REGISTER)");
    reg_val_t m = regmap_size_mask(def->size);
    if (get_int("value", 0, (int64_t)regmap_size_mask(REG_SIZE_MAX), &v)) {
        if ((reg_val_t)v & ~m) fail("'value' does not fit in %d byte(s)", def->size);
        def->value = (reg_val_t)v;
        if (was_new) def->reset_value = def->value;
    }
    if (get_int("reset", 0, (int64_t)regmap_size_mask(REG_SIZE_MAX), &v)) {
        if ((reg_val_t)v & ~m) fail("'reset' does not fit in %d byte(s)", def->size);
        def->reset_value = (reg_val_t)v;
    }
    uint32_t f;
    if (get_mask("flags", regf_names, NAMES(regf_names), &f)) def->flags = (uint8_t)(f & REGF_ALL);
    int a = tok("seq");
    if (a >= 0) {
        if (toks[a].type != JT_ARR || toks[a].size > REG_SEQ_MAX) {
            fail("'seq' must be an array of at most %d values", REG_SEQ_MAX);
        } else {
            for (int j = 0; j < toks[a].size; j++) {
                int e = json_arr_get(toks, R.n, a, j);
                if (e < 0 || !json_tok_int(R.js, &toks[e], &v) || v < 0 || ((uint64_t)v & ~(uint64_t)m)) {
                    fail("'seq' values must fit the register size");
                    break;
                }
                regmap_seq_set(def, j, (reg_val_t)v);
            }
            def->seq_len = (uint8_t)toks[a].size;
            def->seq_pos = 0;
        }
    }
out:
    R.obj = saved;
    return R.err[0] == 0;
}

static bool h_set_register(void) {
    uint8_t reg = 0;
    reg_t   def;
    int     a = tok("regs");
    if (a >= 0) {
        if (toks[a].type != JT_ARR) {
            fail("'regs' must be an array");
            return false;
        }
        int count = 0;
        for (int j = 0; j < toks[a].size; j++) {
            int e = json_arr_get(toks, R.n, a, j);
            if (e < 0 || toks[e].type != JT_OBJ) {
                fail("'regs[%d]' must be an object", j);
                return false;
            }
            if (!parse_reg(e, &reg, &def)) return false;
            cm.u.reg = def;
            if (!ctl_ok(CTL_SET_REG, reg)) return false;
            count++;
        }
        reply_begin(true);
        jw_kint(&W, "count", count);
        reply_end();
        return true;
    }
    if (!parse_reg(R.obj, &reg, &def)) return false;
    cm.u.reg = def;
    if (!ctl_ok(CTL_SET_REG, reg)) return false;
    reply_begin(true);
    jw_key(&W, "register");
    write_reg(reg, &cr.u.reg);
    reply_end();
    return true;
}

static bool h_get_register(void) {
    int64_t v;
    if (get_int("reg", 0, 255, &v)) {
        if (!ctl_ok(CTL_GET_REG, (uint8_t)v)) return false;
        reply_begin(true);
        jw_kbool(&W, "defined", cr.u.reg.access != REG_UNMAPPED);
        jw_key(&W, "register");
        write_reg((uint8_t)v, &cr.u.reg);
        reply_end();
        return true;
    }
    if (R.err[0]) return false;
    reply_begin(true);
    jw_key(&W, "registers");
    jw_arr_begin(&W);
    for (int r = 0; r < REGMAP_NREGS; r++) {
        if (ctl((uint8_t)CTL_GET_REG, (uint8_t)r) != CTL_OK) break;
        if (cr.u.reg.access != REG_UNMAPPED) write_reg((uint8_t)r, &cr.u.reg);
    }
    jw_arr_end(&W);
    reply_end();
    return true;
}

static bool h_delete_register(void) {
    int64_t v;
    if (!get_int("reg", 0, 255, &v)) {
        fail("missing 'reg'");
        return false;
    }
    if (!ctl_ok(CTL_DEL_REG, (uint8_t)v)) return false;
    reply_begin(true);
    reply_end();
    return true;
}

static bool simple_ctl(uint8_t op, uint8_t arg) {
    if (!ctl_ok(op, arg)) return false;
    reply_begin(true);
    reply_end();
    return true;
}

static bool h_clear_registers(void) { return simple_ctl(CTL_CLEAR_REGS, 0); }
static bool h_reset_registers(void) { return simple_ctl(CTL_RESET_REGS, 0); }

// ---- commands ----

static bool h_set_command(void) {
    int64_t v;
    if (!get_int("code", 0, 255, &v)) {
        fail("missing 'code'");
        return false;
    }
    tgt_cmd_t *c = &cm.u.cmd;
    memset(c, 0, sizeof(*c));
    c->code = (uint8_t)v;
    int n   = get_bytes("response", c->resp, TGT_CMD_RESP_MAX);
    if (R.err[0]) return false;
    if (n < 0) {
        fail("missing 'response'");
        return false;
    }
    c->len = (uint8_t)n;
    if (!ctl_ok(CTL_SET_CMD, 0)) return false;
    reply_begin(true);
    reply_end();
    return true;
}

static bool h_delete_command(void) {
    int64_t v;
    if (!get_int("code", 0, 255, &v)) {
        fail("missing 'code'");
        return false;
    }
    return simple_ctl(CTL_DEL_CMD, (uint8_t)v);
}

static bool h_clear_commands(void) { return simple_ctl(CTL_CLEAR_CMDS, 0); }

static bool h_get_commands(void) {
    reply_begin(true);
    jw_key(&W, "commands");
    jw_arr_begin(&W);
    for (int i = 0; i < TGT_NCMDS; i++) {
        if (ctl(CTL_GET_CMD, (uint8_t)i) != CTL_OK) break;
        if (!cr.u.cmd.used) continue;
        jw_obj_begin(&W);
        jw_kint(&W, "code", cr.u.cmd.code);
        jw_key(&W, "response");
        jw_arr_begin(&W);
        for (int j = 0; j < cr.u.cmd.len; j++) jw_int(&W, cr.u.cmd.resp[j]);
        jw_arr_end(&W);
        jw_obj_end(&W);
    }
    jw_arr_end(&W);
    reply_end();
    return true;
}

// ---- triggers ----

static bool h_set_trigger(void) {
    static const char *const keys[] = {"cmd", "id", "enabled", "event", "addr", "rw", "data", "data_mask", NULL};
    if (!only_keys(keys)) return false;
    trigger_t *t = &cm.u.trig;
    memset(t, 0, sizeof(*t));
    t->enabled   = true;
    t->addr      = -1;
    t->rw        = -1;
    t->data      = -1;
    t->data_mask = 0xFF;
    bool     b;
    int64_t  v;
    uint32_t m;
    if (get_bool("enabled", &b)) t->enabled = b;
    if (get_mask("event", trig_names, NAMES(trig_names), &m)) t->events = (uint8_t)m;
    if (get_int("addr", 0, 0x7F, &v)) t->addr = (int16_t)v;
    int i = tok("rw");
    if (i >= 0) {
        if (json_tok_streq(R.js, &toks[i], "r") || json_tok_streq(R.js, &toks[i], "read")) t->rw = 1;
        else if (json_tok_streq(R.js, &toks[i], "w") || json_tok_streq(R.js, &toks[i], "write")) t->rw = 0;
        else if (!json_tok_streq(R.js, &toks[i], "any")) fail("'rw' must be r, w or any");
    }
    if (get_int("data", 0, 255, &v)) t->data = (int16_t)v;
    if (get_int("data_mask", 0, 255, &v)) t->data_mask = (uint8_t)v;
    if (R.err[0]) return false;
    if (!ctl_ok(CTL_SET_TRIGGER, 0)) return false;
    reply_begin(true);
    write_trigger(&cr.u.trig);
    reply_end();
    return true;
}

static bool h_get_trigger(void) {
    if (!ctl_ok(CTL_GET_TRIGGER, 0)) return false;
    reply_begin(true);
    write_trigger(&cr.u.trig);
    reply_end();
    return true;
}

// ---- capture ----

static bool parse_stream_opts(void) {
    bool b;
    int  k;
    static const char *const fmts[] = {"bin", "json"};
    if (get_bool("stream", &b)) stream_on = b;
    if (get_bool("enabled", &b)) stream_on = b;
    if (get_name("format", fmts, 2, &k)) stream_json = k == 1;
    return R.err[0] == 0;
}

static bool capture_reply(void) {
    reply_begin(true);
    jw_kstr(&W, "capture", cap_names[cr.u.st.cap_state & 3]);
    jw_kbool(&W, "streaming", stream_on);
    jw_kstr(&W, "format", stream_json ? "json" : "bin");
    reply_end();
    return true;
}

static bool h_start_capture(void) {
    bool clear = true;
    get_bool("clear", &clear);
    if (!parse_stream_opts()) return false;
    if (clear) {
        if (!ctl_ok(CTL_CAPTURE, CAPA_CLEAR)) return false;
        capbuf_clear(env->cap);
    }
    if (!ctl_ok(CTL_CAPTURE, CAPA_START)) return false;
    return capture_reply();
}

static bool h_stop_capture(void) {
    if (!ctl_ok(CTL_CAPTURE, CAPA_STOP)) return false;
    return capture_reply();
}

static bool h_pause_capture(void) {
    if (!ctl_ok(CTL_CAPTURE, CAPA_PAUSE)) return false;
    return capture_reply();
}

static bool h_resume_capture(void) {
    if (!ctl_ok(CTL_CAPTURE, CAPA_RESUME)) return false;
    return capture_reply();
}

static bool h_clear_capture(void) {
    if (!ctl_ok(CTL_CAPTURE, CAPA_CLEAR)) return false;
    capbuf_clear(env->cap);
    return capture_reply();
}

static bool h_set_stream(void) {
    if (!parse_stream_opts()) return false;
    if (!ctl_ok(CTL_GET_STATUS, 0)) return false;
    return capture_reply();
}

static bool h_get_capture(void) {
    int64_t max = 256;
    int     k   = 1;
    static const char *const fmts[] = {"bin", "json"};
    get_int("max", 1, 1000000, &max);
    get_name("format", fmts, 2, &k);
    if (R.err[0]) return false;
    uint32_t n = 0;
    if (k == 0) {
        while (n < (uint32_t)max) {
            uint32_t want = (uint32_t)max - n;
            if (want > FRAME_MAX_EVENTS) want = FRAME_MAX_EVENTS;
            uint32_t got = capbuf_pop(env->cap, evbuf, want);
            if (!got) break;
            send_frame(evbuf, got);
            n += got;
        }
        reply_begin(true);
        jw_kstr(&W, "format", "bin");
    } else {
        reply_begin(true);
        jw_kstr(&W, "format", "json");
        jw_key(&W, "events");
        jw_arr_begin(&W);
        while (n < (uint32_t)max) {
            uint32_t want = (uint32_t)max - n;
            if (want > FRAME_MAX_EVENTS) want = FRAME_MAX_EVENTS;
            uint32_t got = capbuf_pop(env->cap, evbuf, want);
            if (!got) break;
            for (uint32_t i = 0; i < got; i++) write_event(&evbuf[i]);
            n += got;
        }
        jw_arr_end(&W);
    }
    jw_kuint(&W, "count", n);
    jw_kuint(&W, "remaining", capbuf_count(env->cap));
    reply_end();
    return true;
}

// ---- misc ----

static bool h_clear_errors(void) {
    usb_errors = 0;
    return simple_ctl(CTL_CLEAR_ERRORS, 0);
}

static bool h_reset(void) {
    static const char *const types[] = {"reboot", "soft", "bootloader"};
    int                      k       = 0;
    get_name("type", types, 3, &k);
    if (R.err[0]) return false;
    if (k == 1) {
        if (!ctl_ok(CTL_SOFT_RESET, 0)) return false;
        stream_on   = false;
        stream_json = false;
        usb_errors  = 0;
        capbuf_clear(env->cap);
        reply_begin(true);
        jw_kstr(&W, "type", "soft");
        reply_end();
        return true;
    }
    reply_begin(true);
    jw_kstr(&W, "type", types[k]);
    reply_end();
    env->reboot(k == 2);
    return true;
}

typedef struct {
    const char *name;
    bool (*fn)(void);
    const char *help;
} cmd_def_t;

static const cmd_def_t commands[] = {
    {"PING", h_ping, "liveness check"},
    {"HELP", h_help, "list commands"},
    {"GET_INFO", h_info, "device information"},
    {"GET_STATUS", h_status, "operating status, counters, errors"},
    {"SET_MODE", h_set_mode, "mode=disabled|monitor|target|monitor+target"},
    {"SET_ADDRESS", h_set_address, "address=0..127 [enabled] [general_call]"},
    {"SET_CONFIG", h_set_config, "any configuration key (see GET_CONFIG)"},
    {"GET_CONFIG", h_get_config, "current configuration"},
    {"START_CAPTURE", h_start_capture, "[clear=true] [stream] [format=bin|json]"},
    {"STOP_CAPTURE", h_stop_capture, "stop recording"},
    {"PAUSE_CAPTURE", h_pause_capture, "pause recording"},
    {"RESUME_CAPTURE", h_resume_capture, "resume recording"},
    {"CLEAR_CAPTURE", h_clear_capture, "empty the capture buffer"},
    {"GET_CAPTURE", h_get_capture, "[max=256] [format=json|bin] retrieve and remove events"},
    {"SET_STREAM", h_set_stream, "enabled=true|false [format=bin|json]"},
    {"SET_REGISTER", h_set_register, "reg value [size] [access] [flags] [seq] [reset] | regs=[...]"},
    {"GET_REGISTER", h_get_register, "[reg] (all defined registers if omitted)"},
    {"DELETE_REGISTER", h_delete_register, "reg"},
    {"CLEAR_REGISTERS", h_clear_registers, "undefine all registers"},
    {"RESET_REGISTERS", h_reset_registers, "restore reset values"},
    {"SET_COMMAND", h_set_command, "code response=[bytes]"},
    {"DELETE_COMMAND", h_delete_command, "code"},
    {"CLEAR_COMMANDS", h_clear_commands, "remove all command responses"},
    {"GET_COMMANDS", h_get_commands, "list command responses"},
    {"SET_TRIGGER", h_set_trigger, "[enabled] [event] [addr] [rw] [data] [data_mask]"},
    {"GET_TRIGGER", h_get_trigger, "current trigger"},
    {"CLEAR_ERRORS", h_clear_errors, "reset error counters and flags"},
    {"RESET", h_reset, "type=reboot|soft|bootloader"},
};
#define NCOMMANDS (int)(sizeof(commands) / sizeof(commands[0]))

static bool h_help(void) {
    reply_begin(true);
    jw_key(&W, "commands");
    jw_obj_begin(&W);
    for (int i = 0; i < NCOMMANDS; i++) jw_kstr(&W, commands[i].name, commands[i].help);
    jw_obj_end(&W);
    reply_end();
    return true;
}

// ------------------------------------------------------------------ API ----

void cmd_init(const cmd_env_t *e) {
    env         = e;
    stream_on   = false;
    stream_json = false;
    usb_errors  = 0;
}

void cmd_note_usb_error(void) { usb_errors++; }

static bool is_space(char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n'; }

static bool needs_quotes(const char *s, size_t n) {
    if ((n == 4 && !memcmp(s, "true", 4)) || (n == 5 && !memcmp(s, "false", 5))) return false;
    for (size_t i = 0; i < n; i++) {
        char c = s[i];
        if (!((c >= '0' && c <= '9') || (i == 0 && c == '-'))) return true;
    }
    return n == 0;
}

static void append(size_t *o, const char *s, size_t n) {
    if (*o + n + 1 >= sizeof(textbuf)) return;
    memcpy(textbuf + *o, s, n);
    *o += n;
}

static void append_value(size_t *o, const char *s, size_t n) {
    if (needs_quotes(s, n)) {
        append(o, "\"", 1);
        for (size_t i = 0; i < n; i++)
            if (s[i] != '"' && s[i] != '\\') append(o, &s[i], 1);
        append(o, "\"", 1);
    } else {
        append(o, s, n);
    }
}

// Convert "CMD key=value key=a,b,c" into a JSON object in textbuf.
static size_t text_to_json(const char *line, size_t len) {
    size_t o = 0, p = 0;
    append(&o, "{\"cmd\":\"", 8);
    while (p < len && !is_space(line[p])) {
        if (line[p] != '"' && line[p] != '\\') append(&o, &line[p], 1);
        p++;
    }
    append(&o, "\"", 1);
    while (p < len) {
        while (p < len && is_space(line[p])) p++;
        if (p >= len) break;
        size_t ks = p;
        while (p < len && line[p] != '=' && !is_space(line[p])) p++;
        size_t ke = p;
        append(&o, ",\"", 2);
        append(&o, line + ks, ke - ks);
        append(&o, "\":", 2);
        if (p < len && line[p] == '=') {
            size_t vs = ++p;
            while (p < len && !is_space(line[p])) p++;
            const char *v  = line + vs;
            size_t      vn = p - vs;
            if (memchr(v, ',', vn) || (vn >= 2 && v[0] == '[')) {
                if (vn >= 2 && v[0] == '[' && v[vn - 1] == ']') {
                    v++;
                    vn -= 2;
                }
                append(&o, "[", 1);
                size_t i = 0;
                bool   first = true;
                while (i <= vn) {
                    size_t s = i;
                    while (i < vn && v[i] != ',') i++;
                    if (i > s) {
                        if (!first) append(&o, ",", 1);
                        append_value(&o, v + s, i - s);
                        first = false;
                    }
                    i++;
                }
                append(&o, "]", 1);
            } else {
                append_value(&o, v, vn);
            }
        } else {
            append(&o, "true", 4);  // bare flag
        }
    }
    append(&o, "}", 1);
    textbuf[o] = 0;
    return o;
}

void cmd_handle_line(char *line, size_t len) {
    memset(&R, 0, sizeof(R));
    while (len && is_space(line[len - 1])) len--;
    while (len && is_space(*line)) {
        line++;
        len--;
    }
    if (!len) return;
    if (line[0] != '{') {
        len  = text_to_json(line, len);
        line = textbuf;
    }
    R.js  = line;
    int n = json_parse(line, len, toks, NTOK);
    if (n < 1 || toks[0].type != JT_OBJ) {
        reply_error(n == JSON_ERR_NOMEM ? "request too large" : "invalid JSON");
        return;
    }
    R.n   = n;
    R.obj = 0;
    int i = tok("id");
    if (i >= 0 && json_tok_int(R.js, &toks[i], &R.id)) R.has_id = true;
    i = tok("cmd");
    if (i < 0 || json_tok_str(R.js, &toks[i], R.cmd, sizeof(R.cmd)) < 0) {
        R.cmd[0] = 0;
        reply_error("missing 'cmd'");
        return;
    }
    for (char *c = R.cmd; *c; c++)
        if (*c >= 'a' && *c <= 'z') *c = (char)(*c - 'a' + 'A');
    for (int k = 0; k < NCOMMANDS; k++) {
        if (strcmp(commands[k].name, R.cmd) == 0) {
            if (!commands[k].fn()) reply_error(R.err[0] ? R.err : "failed");
            return;
        }
    }
    reply_error("unknown command (try HELP)");
}

void cmd_stream_poll(void) {
    if (!stream_on || !env->connected()) return;
    size_t   avail = env->write_avail();
    uint32_t max   = stream_json ? avail / 160u : (avail > 6u ? (uint32_t)((avail - 6u) / sizeof(cap_event_t)) : 0u);
    if (max > FRAME_MAX_EVENTS) max = FRAME_MAX_EVENTS;
    if (!max) return;
    uint32_t n = capbuf_pop(env->cap, evbuf, max);
    if (!n) return;
    if (!stream_json) {
        send_frame(evbuf, n);
        return;
    }
    for (uint32_t i = 0; i < n; i++) {
        jw_init(&W, wbuf, sizeof(wbuf));
        W.flush = wflush;
        jw_obj_begin(&W);
        jw_key(&W, "event");
        write_event(&evbuf[i]);
        jw_obj_end(&W);
        jw_raw(&W, "\n");
        wflush(W.buf, W.len);
    }
}
