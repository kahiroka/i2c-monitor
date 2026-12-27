#include "target_engine.h"

#include <string.h>

#include "hal.h"
#include "tgt_hooks.h"

static void report(tgt_t *t, uint16_t err) {
    if (t->on_error) t->on_error(t->ctx, err);
}

void tgt_default_cfg(tgt_cfg_t *cfg) {
    memset(cfg, 0, sizeof(*cfg));
    cfg->addr               = 0x50;
    cfg->addr_enabled       = true;
    cfg->general_call       = false;
    cfg->stretch            = false;
    cfg->stretch_timeout_us = 10000;
    cfg->autoinc            = true;
    cfg->big_endian         = true;
    cfg->default_value      = 0xFF;
}

void tgt_init(tgt_t *t, regmap_t *rm) {
    memset(t, 0, sizeof(*t));
    t->rm          = rm;
    t->cmd_pending = -1;
    tgt_default_cfg(&t->cfg);
}

void tgt_set_active(tgt_t *t, bool active) {
    t->active     = active;
    t->st         = TS_IDLE;
    t->acked_addr = false;
    t->wait_seen  = false;
}

bool tgt_owns_transaction(const tgt_t *t) {
    return t->active && t->acked_addr && (t->st == TS_WRITE || t->st == TS_READ);
}

// ------------------------------------------------------------ read path ----

static void rcur_step(const tgt_t *t, tgt_rcur_t *c) {
    if (++c->byte >= regmap_size(t->rm, c->reg)) {
        c->byte = 0;
        if (t->cfg.autoinc) {
            c->reg++;
            c->pass = 0;
        } else {
            c->pass++;
        }
    }
}

static uint8_t next_read_byte(tgt_t *t) {
    uint8_t b;
    if (t->rd_cmd) {
        const tgt_cmd_t *c = &t->cmds[t->cmd_pending];
        b = t->rd_look_idx < c->len ? c->resp[t->rd_look_idx] : t->cfg.default_value;
        t->rd_look_idx++;
    } else {
        tgt_rcur_t  *c = &t->rd_look;
        const reg_t *r = &t->rm->regs[c->reg];
        uint8_t      size = regmap_size(t->rm, c->reg);
        reg_val_t    v;
        if (REG_READABLE(r->access)) v = regmap_peek(t->rm, c->reg, c->pass);
        else v = 0x0101010101010101ull * t->cfg.default_value;
        tgt_hook_read(c->reg, c->pass, &v);
        b = regmap_value_byte(v, size, c->byte, t->cfg.big_endian);
        rcur_step(t, c);
    }
    t->rd_expect[t->rd_pushed & 7] = b;
    t->rd_pushed++;
    return b;
}

static void read_begin(tgt_t *t) {
    t->rd_cmd       = t->cmd_pending >= 0;
    t->rd_look_idx  = 0;
    t->rd_start.reg = t->ptr;
    t->rd_start.byte = 0;
    t->rd_start.pass = 0;
    t->rd_look      = t->rd_start;
    t->rd_pushed    = 0;
    t->rd_confirmed = 0;
    t->rd_done      = false;
}

static void commit_read(tgt_t *t) {
    uint16_t n = t->rd_confirmed;
    t->stats.bytes_tx += n;
    if (t->rd_cmd) {
        if (n) t->cmd_pending = -1;  // command responses are one-shot
        return;
    }
    tgt_rcur_t c = t->rd_start;
    for (uint16_t i = 0; i < n; i++) {
        if (c.byte == 0) {
            regmap_read_done(t->rm, c.reg);
            tgt_hook_read_done(c.reg);
        }
        rcur_step(t, &c);
    }
    t->ptr = c.reg;
}

// ----------------------------------------------------------- write path ----

static bool write_nack_next(tgt_t *t) {
    uint16_t n = (uint16_t)(t->wr_count + 1u);  // 1-based number of the next byte
    if (t->cfg.max_write_len && n > t->cfg.max_write_len) return true;
    if (t->gcall || n == 1 || t->cmd_txn) return false;
    const reg_t *r = &t->rm->regs[t->wr_reg];
    if (r->access == REG_UNMAPPED && t->cfg.nack_unmapped_write) return true;
    if (r->access == REG_RO && t->cfg.nack_ro_write) return true;
    return tgt_hook_nack_write(t->wr_reg, (uint16_t)(n - 2u));
}

// Decide ACK/NACK for byte number wr_count+1 and remember it.
static bool decide_next(tgt_t *t) {
    bool nack                          = write_nack_next(t);
    t->wr_dec[(t->wr_count + 1u) & 7u] = nack;
    return nack;
}

// Two decision strategies for write data:
//  - no stretching: the decision for byte n+1 is queued as soon as byte n is
//    processed, so the bit engine never waits (the CPU has 8 bit times).
//  - stretching: byte n is processed first and its own ACK released after,
//    so SCL is held for as long as processing (hooks) takes.
static void push_write_decision(tgt_t *t) {
    hal_tgt_push(decide_next(t) ? TGT_DEC_NACK : TGT_DEC_ACK);
}

static void write_byte(tgt_t *t, uint8_t b) {
    t->wr_count++;
    t->stats.bytes_rx++;
    if (t->gcall) {
        if (b == 0x06) regmap_reset_values(t->rm);  // general call software reset
        tgt_hook_general_call(b);
        return;
    }
    if (t->wr_count == 1) {
        for (int i = 0; i < TGT_NCMDS; i++) {
            if (t->cmds[i].used && t->cmds[i].code == b) {
                t->cmd_txn     = true;
                t->cmd_pending = (int8_t)i;
                tgt_hook_command(b);
                return;
            }
        }
        t->cmd_pending = -1;
        t->ptr         = b;
        t->wr_reg      = b;
        t->wr_byte     = 0;
        t->wr_acc      = 0;
        return;
    }
    if (t->cmd_txn) return;

    uint8_t size = regmap_size(t->rm, t->wr_reg);
    if (t->cfg.big_endian) t->wr_acc = (t->wr_acc << 8) | b;
    else t->wr_acc |= (reg_val_t)b << (8u * t->wr_byte);
    if (++t->wr_byte >= size) {
        reg_val_t v = t->wr_acc;
        if (tgt_hook_write(t->wr_reg, &v)) regmap_write(t->rm, t->wr_reg, v);
        t->wr_byte = 0;
        t->wr_acc  = 0;
        if (t->cfg.autoinc) t->wr_reg++;
        t->ptr = t->wr_reg;
    }
}

// ----------------------------------------------------------- bus events ----

static void drain_rx(tgt_t *t) {
    uint32_t w;
    while (hal_tgt_pop(&w)) tgt_on_rx(t, (uint8_t)w);
}

static void finish_txn(tgt_t *t) {
    if (t->st == TS_READ) commit_read(t);
    // A partially written multi-byte register is discarded.
    t->st         = TS_IDLE;
    t->acked_addr = false;
    t->cmd_txn    = false;
    t->gcall      = false;
    t->wait_seen  = false;
}

// The bit engine waits for START by itself after a STOP and after a read that
// ended with NACK. In those cases it may already be receiving the next
// address when the CPU gets here, and must not be disturbed.
static bool engine_self_starts(const tgt_t *t, bool repeated) {
    if (!repeated && t->st == TS_IDLE) return true;
    return t->st == TS_READ && t->rd_done;
}

void tgt_on_start(tgt_t *t, bool repeated) {
    if (!t->active) return;
    bool respond = t->cfg.addr_enabled;
    if (respond && engine_self_starts(t, repeated)) {
        tgt_sm_where_t w = hal_tgt_where();
        if (w == TGT_SM_IDLE || w == TGT_SM_DEAD || w == TGT_SM_TX) {
            hal_tgt_restart();  // it has not seen the START yet
        } else {
            drain_rx(t);  // a byte here belongs to the old transaction
            hal_tgt_drain_tx();
        }
        finish_txn(t);
        t->st = TS_ADDR;
        return;
    }
    // Repeated START during a write / address phase, or parking.
    drain_rx(t);
    if (respond) hal_tgt_restart();  // latency critical: before bookkeeping
    else hal_tgt_park();
    finish_txn(t);
    t->st = respond ? TS_ADDR : TS_IGNORE;
}

void tgt_on_stop(tgt_t *t) {
    if (!t->active) return;
    drain_rx(t);
    tgt_sm_where_t w = hal_tgt_where();
    if (t->st == TS_READ && t->rd_done && w != TGT_SM_TX) {
        // Engine went idle after the final NACK (or already started on the
        // next transaction): only drop stale prefetched bytes.
        hal_tgt_drain_tx();
    } else if (w != TGT_SM_IDLE) {
        hal_tgt_idle();
    }
    finish_txn(t);
}

void tgt_on_rx(tgt_t *t, uint8_t b) {
    uint32_t t0 = hal_time_us32();
    switch (t->st) {
    case TS_ADDR: {
        uint8_t a  = b >> 1;
        bool    rd = (b & 1u) != 0;
        bool    gc = a == 0 && !rd && t->cfg.general_call;
        bool    match = (a == t->cfg.addr && a != 0) || gc;
        if (!match) {
            hal_tgt_push(TGT_DEC_NACK);
            t->st = TS_IGNORE;
            return;
        }
        if (t->cfg.busy_nack) {
            t->cfg.busy_nack--;
            hal_tgt_push(TGT_DEC_NACK);
            t->stats.addr_nack++;
            t->st = TS_IGNORE;
            return;
        }
        if (!t->cfg.stretch && hal_tgt_decision_late()) {
            // Too late to ACK without stretching: driving SDA now would
            // corrupt the clock in progress. Stay off the bus and report.
            hal_tgt_push(TGT_DEC_NACK);
            t->st = TS_IGNORE;
            report(t, ERR_TARGET_TIMEOUT);
            return;
        }
        t->stats.addr_match++;
        t->acked_addr = true;
        t->gcall      = gc;
        if (!rd) {
            hal_tgt_push(TGT_DEC_ACK);
            t->st           = TS_WRITE;
            t->wr_count     = 0;
            t->wr_confirmed = 0;
            t->cmd_txn      = false;
            t->stats.writes++;
            if (!t->cfg.stretch) push_write_decision(t);
        } else {
            hal_tgt_push(TGT_DEC_ACK | TGT_DEC_TX);
            t->st = TS_READ;
            t->stats.reads++;
            read_begin(t);
            hal_tgt_push(tgt_tx_word(next_read_byte(t)));
        }
        break;
    }
    case TS_WRITE:
        if (t->cfg.stretch) {
            // SCL is held until we answer: process, then release the ACK.
            if (decide_next(t)) {
                hal_tgt_push(TGT_DEC_NACK);
                t->stats.nack_sent++;
                t->st = TS_IGNORE;
                return;
            }
            write_byte(t, b);
            hal_tgt_push(TGT_DEC_ACK);
            break;
        }
        if (t->wr_dec[(t->wr_count + 1u) & 7u]) {
            // This byte is being NACKed: the bit engine parks itself.
            t->stats.nack_sent++;
            t->st = TS_IGNORE;
            return;
        }
        write_byte(t, b);
        push_write_decision(t);
        break;
    default:
        // Unexpected byte (e.g. the bit engine woke on a glitch while we are
        // not addressed): always answer so it never waits holding SCL.
        hal_tgt_push(TGT_DEC_NACK);
        return;
    }
    uint32_t dt = hal_time_us32() - t0;
    if (dt > t->stats.max_latency_us) t->stats.max_latency_us = dt;
    if (t->cfg.stretch && dt > t->cfg.stretch_timeout_us) report(t, ERR_STRETCH_TIMEOUT);
}

void tgt_poll(tgt_t *t) {
    if (!t->active) return;
    if (t->st == TS_READ && !t->rd_done) {
        while (hal_tgt_tx_level() < TGT_PREFETCH) hal_tgt_push(tgt_tx_word(next_read_byte(t)));
    }
    // Stretch watchdog: never hold SCL longer than the configured timeout.
    if (t->cfg.stretch && t->st != TS_IDLE && t->st != TS_IGNORE) {
        if (hal_tgt_waiting_cpu()) {
            uint32_t now = hal_time_us32();
            if (!t->wait_seen) {
                t->wait_seen     = true;
                t->wait_since_us = now;
            } else if (now - t->wait_since_us > t->cfg.stretch_timeout_us) {
                hal_tgt_park();
                t->st         = TS_IGNORE;
                t->acked_addr = false;
                t->wait_seen  = false;
                report(t, ERR_STRETCH_TIMEOUT);
            }
        } else {
            t->wait_seen = false;
        }
    }
}

void tgt_on_bus_event(tgt_t *t, const cap_event_t *ev) {
    if (!t->active || !t->acked_addr) return;
    if (ev->type == EV_ADDR) {
        if (ev->flags & EVF_NACK) {
            // We decided ACK but the bus saw NACK: decision came too late.
            report(t, ERR_TARGET_TIMEOUT);
            t->acked_addr = false;
            t->st         = TS_IGNORE;
        }
        return;
    }
    if (ev->type != EV_DATA) return;
    if (t->st == TS_READ && (ev->flags & EVF_READ)) {
        uint16_t i = t->rd_confirmed++;
        if (i >= t->rd_pushed || ev->data != t->rd_expect[i & 7u]) report(t, ERR_PIO_UNDERFLOW);
        if (ev->flags & EVF_NACK) {
            // Controller ended the read; the engine is back in `idle`.
            t->rd_done = true;
            hal_tgt_drain_tx();
        }
    } else if (t->st == TS_WRITE && !(ev->flags & EVF_READ)) {
        uint16_t n = ++t->wr_confirmed;
        if (!t->wr_dec[n & 7u] && (ev->flags & EVF_NACK)) report(t, ERR_TARGET_TIMEOUT);
    }
}

// ------------------------------------------------------- command table ----

const tgt_cmd_t *tgt_find_cmd(const tgt_t *t, uint8_t code) {
    for (int i = 0; i < TGT_NCMDS; i++)
        if (t->cmds[i].used && t->cmds[i].code == code) return &t->cmds[i];
    return NULL;
}

bool tgt_set_cmd(tgt_t *t, const tgt_cmd_t *cmd) {
    if (cmd->len > TGT_CMD_RESP_MAX) return false;
    int slot = -1;
    for (int i = 0; i < TGT_NCMDS; i++) {
        if (t->cmds[i].used && t->cmds[i].code == cmd->code) {
            slot = i;
            break;
        }
        if (!t->cmds[i].used && slot < 0) slot = i;
    }
    if (slot < 0) return false;
    t->cmds[slot]      = *cmd;
    t->cmds[slot].used = true;
    return true;
}

bool tgt_del_cmd(tgt_t *t, uint8_t code) {
    for (int i = 0; i < TGT_NCMDS; i++) {
        if (t->cmds[i].used && t->cmds[i].code == code) {
            t->cmds[i].used = false;
            if (t->cmd_pending == i) t->cmd_pending = -1;
            return true;
        }
    }
    return false;
}

void tgt_clear_cmds(tgt_t *t) {
    memset(t->cmds, 0, sizeof(t->cmds));
    t->cmd_pending = -1;
}
