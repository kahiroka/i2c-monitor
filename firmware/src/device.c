#include "device.h"

#include <string.h>

#include "hal.h"

// ------------------------------------------------------------- triggers ----

bool trigger_match(const trigger_t *t, const cap_event_t *ev) {
    if (!t->enabled) return true;
    if (ev->type == EV_OVERFLOW || ev->type == EV_TRIGGER) return false;
    if (t->events) {
        bool k = false;
        if ((t->events & TRIG_EV_START) && (ev->type == EV_START || ev->type == EV_RESTART)) k = true;
        if ((t->events & TRIG_EV_STOP) && ev->type == EV_STOP) k = true;
        if ((t->events & TRIG_EV_ADDR) && ev->type == EV_ADDR) k = true;
        if ((t->events & TRIG_EV_DATA) && ev->type == EV_DATA) k = true;
        if ((t->events & TRIG_EV_NACK) && (ev->type == EV_ADDR || ev->type == EV_DATA) &&
            (ev->flags & EVF_NACK))
            k = true;
        if ((t->events & TRIG_EV_ERROR) && (ev->err & ERR_MASK_BUS)) k = true;
        if (!k) return false;
    }
    if (t->addr >= 0 && ev->addr != (uint8_t)t->addr) return false;
    if (t->rw >= 0) {
        if (ev->type != EV_ADDR && ev->type != EV_DATA) return false;
        if (((ev->flags & EVF_READ) != 0) != (t->rw == 1)) return false;
    }
    if (t->data >= 0) {
        if (ev->type != EV_ADDR && ev->type != EV_DATA) return false;
        if ((ev->data & t->data_mask) != ((uint8_t)t->data & t->data_mask)) return false;
    }
    return true;
}

// -------------------------------------------------------------- capture ----

static void record(device_t *d, const cap_event_t *ev) {
    if (d->pending_drop) {
        if (capbuf_free(&d->cap) >= 2) {
            cap_event_t o;
            memset(&o, 0, sizeof(o));
            o.ts_lo      = ev->ts_lo;
            o.ts_hi      = ev->ts_hi;
            o.type       = EV_OVERFLOW;
            o.err        = ERR_BUF_OVERFLOW;
            uint32_t cnt = d->pending_drop > 0xFFFFu ? 0xFFFFu : d->pending_drop;
            o.addr       = (uint8_t)(cnt >> 8);
            o.data       = (uint8_t)cnt;
            capbuf_push(&d->cap, &o);
            d->pending_drop = 0;
        } else {
            d->pending_drop++;
            d->stats.dropped++;
            return;
        }
    }
    if (capbuf_push(&d->cap, ev)) {
        d->stats.captured++;
    } else {
        if (!d->pending_drop) {
            d->stats.err_counts[__builtin_ctz(ERR_BUF_OVERFLOW)]++;  // once per episode
            d->err_sticky |= ERR_BUF_OVERFLOW;
        }
        d->pending_drop++;
        d->stats.dropped++;
    }
}

static void capture_event(device_t *d, const cap_event_t *ev) {
    if (!MODE_HAS_MONITOR(d->cfg.mode)) return;
    if (d->cap_state == CAP_ARMED) {
        if (!trigger_match(&d->trig, ev)) return;
        d->cap_state  = CAP_RUNNING;
        cap_event_t t = *ev;
        t.type        = EV_TRIGGER;
        t.err         = 0;
        record(d, &t);
    }
    if (d->cap_state == CAP_RUNNING) record(d, ev);
}

static void count_errors(device_t *d, uint16_t err) {
    if (!err) return;
    d->err_sticky |= err;
    for (int i = 0; i < ERR_COUNT; i++)
        if (err & (1u << i)) d->stats.err_counts[i]++;
}

static void on_mon_event(void *ctx, const cap_event_t *ev) {
    device_t *d = (device_t *)ctx;
    d->stats.events++;
    if (ev->type == EV_START) d->stats.transactions++;
    if (ev->type == EV_RESTART) d->stats.transactions++;
    if (ev->type == EV_ADDR || ev->type == EV_DATA) d->stats.bytes++;
    count_errors(d, ev->err);
    tgt_on_bus_event(&d->tgt, ev);
    capture_event(d, ev);
}

static bool on_is_own(void *ctx) { return tgt_owns_transaction(&((device_t *)ctx)->tgt); }

void device_report_error(device_t *d, uint16_t err) {
    cap_event_t ev;
    memset(&ev, 0, sizeof(ev));
    cap_event_set_ts(&ev, hal_ts_now());
    ev.type = EV_ERROR;
    ev.addr = (d->mon.st == MS_DATA || d->mon.st == MS_DEAD) ? d->mon.addr : ADDR_NONE;
    ev.err  = err;
    d->stats.events++;
    count_errors(d, err);
    capture_event(d, &ev);
}

static void on_tgt_error(void *ctx, uint16_t err) { device_report_error((device_t *)ctx, err); }

// --------------------------------------------------------------- config ----

void device_default_cfg(dev_cfg_t *cfg) {
    memset(cfg, 0, sizeof(*cfg));
    cfg->mode                 = MODE_MONITOR;
    cfg->ts_res               = TS_RES_US;
    cfg->stretch_threshold_us = 50;
    cfg->stuck_timeout_ms     = 100;
    tgt_default_cfg(&cfg->tgt);
}

static void apply_mode(device_t *d) {
    hal_set_mode((dev_mode_t)d->cfg.mode, d->tgt.cfg.stretch);
    mon_reset(&d->mon);
    tgt_set_active(&d->tgt, MODE_HAS_TARGET(d->cfg.mode));
}

static bool cfg_valid(const dev_cfg_t *c) {
    if (c->mode > MODE_MONITOR_TARGET) return false;
    if (c->ts_res > TS_RES_CYCLES) return false;
    if (c->tgt.addr > 0x7F) return false;
    if (c->tgt.stretch_timeout_us == 0) return false;
    return true;
}

bool device_set_cfg(device_t *d, const dev_cfg_t *c) {
    if (!cfg_valid(c)) return false;
    bool pins_changed = c->mode != d->cfg.mode || c->tgt.stretch != d->tgt.cfg.stretch;
    d->cfg     = *c;
    d->tgt.cfg = c->tgt;
    hal_ts_set_res((ts_res_t)c->ts_res);
    if (pins_changed) apply_mode(d);
    return true;
}

void device_get_cfg(device_t *d, dev_cfg_t *cfg) {
    d->cfg.tgt = d->tgt.cfg;
    *cfg       = d->cfg;
}

static void reset_state(device_t *d) {
    regmap_init(&d->rm);
    tgt_init(&d->tgt, &d->rm);
    d->tgt.on_error = on_tgt_error;
    d->tgt.ctx      = d;
    mon_init(&d->mon);
    d->mon.emit   = on_mon_event;
    d->mon.is_own = on_is_own;
    d->mon.ctx    = d;
    memset(&d->trig, 0, sizeof(d->trig));
    d->trig.addr      = -1;
    d->trig.rw        = -1;
    d->trig.data      = -1;
    d->trig.data_mask = 0xFF;
    d->cap_state      = CAP_STOPPED;
    d->pending_drop   = 0;
    memset(&d->stats, 0, sizeof(d->stats));
    d->err_sticky = 0;
    d->scl_low = d->sda_low = d->stretch_marked = d->scl_stuck = d->sda_stuck = false;
    device_default_cfg(&d->cfg);
    hal_ts_set_res((ts_res_t)d->cfg.ts_res);
    apply_mode(d);
}

void device_init(device_t *d, cap_event_t *storage, uint32_t n_pow2) {
    memset(d, 0, sizeof(*d));
    capbuf_init(&d->cap, storage, n_pow2);
    reset_state(d);
}

// ------------------------------------------------------------- hot path ----

void device_on_mon_word(device_t *d, uint32_t w) {
    uint64_t ts = hal_ts_now();
    if (mon_word_is_event(w)) {
        if (mon_word_is_stop(w)) {
            tgt_on_stop(&d->tgt);
        } else {
            bool repeated = d->mon.st == MS_ADDR || d->mon.st == MS_DATA || d->mon.st == MS_DEAD;
            tgt_on_start(&d->tgt, repeated);
        }
    }
    mon_feed(&d->mon, w, ts);
}

void device_on_tgt_word(device_t *d, uint32_t w) { tgt_on_rx(&d->tgt, (uint8_t)w); }

void device_poll(device_t *d, uint8_t pins) {
    tgt_poll(&d->tgt);

    d->bus_pins       = pins;
    uint32_t now      = hal_time_us32();
    uint32_t stuck_us = d->cfg.stuck_timeout_ms * 1000u;
    if (!(pins & 2u)) {
        if (!d->scl_low) {
            d->scl_low        = true;
            d->scl_low_since  = now;
            d->stretch_marked = false;
        } else {
            uint32_t el = now - d->scl_low_since;
            if (d->cfg.stretch_threshold_us && !d->stretch_marked && el > d->cfg.stretch_threshold_us) {
                mon_flag_stretch(&d->mon);
                d->stretch_marked = true;
            }
            if (stuck_us && !d->scl_stuck && el > stuck_us) {
                d->scl_stuck = true;
                device_report_error(d, ERR_SCL_STUCK_LOW);
            }
        }
    } else {
        d->scl_low   = false;
        d->scl_stuck = false;
    }
    if (!(pins & 1u)) {
        if (!d->sda_low) {
            d->sda_low       = true;
            d->sda_low_since = now;
        } else if (stuck_us && !d->sda_stuck && now - d->sda_low_since > stuck_us) {
            d->sda_stuck = true;
            device_report_error(d, ERR_SDA_STUCK_LOW);
        }
    } else {
        d->sda_low   = false;
        d->sda_stuck = false;
    }
}

bool device_ctl_safe(const device_t *d) {
    return d->tgt.st == TS_IDLE || d->tgt.st == TS_IGNORE || !d->tgt.active;
}

// ------------------------------------------------------------- control ----

void device_handle_ctl(device_t *d, const ctl_msg_t *m, ctl_resp_t *r) {
    memset(r, 0, sizeof(*r));
    r->seq    = m->seq;
    r->status = CTL_OK;
    switch (m->op) {
    case CTL_GET_STATUS: {
        dev_status_t *s = &r->u.st;
        s->mode         = d->cfg.mode;
        s->cap_state    = (uint8_t)d->cap_state;
        s->tgt_state    = (uint8_t)d->tgt.st;
        s->bus_pins     = d->bus_pins;
        s->reg_ptr      = d->tgt.ptr;
        s->err_sticky   = d->err_sticky;
        s->stats        = d->stats;
        s->tgt          = d->tgt.stats;
        break;
    }
    case CTL_GET_CFG:
        device_get_cfg(d, &r->u.cfg);
        break;
    case CTL_SET_CFG:
        if (!device_set_cfg(d, &m->u.cfg)) r->status = CTL_E_INVALID;
        device_get_cfg(d, &r->u.cfg);
        break;
    case CTL_SET_REG:
        if (!regmap_define(&d->rm, m->arg, &m->u.reg)) r->status = CTL_E_INVALID;
        r->u.reg = d->rm.regs[m->arg];
        break;
    case CTL_GET_REG:
        r->u.reg = d->rm.regs[m->arg];
        break;
    case CTL_DEL_REG:
        regmap_undefine(&d->rm, m->arg);
        break;
    case CTL_CLEAR_REGS:
        regmap_init(&d->rm);
        break;
    case CTL_RESET_REGS:
        regmap_reset_values(&d->rm);
        break;
    case CTL_SET_CMD:
        if (!tgt_set_cmd(&d->tgt, &m->u.cmd)) r->status = CTL_E_FULL;
        break;
    case CTL_GET_CMD:
        if (m->arg >= TGT_NCMDS) r->status = CTL_E_INVALID;
        else r->u.cmd = d->tgt.cmds[m->arg];
        break;
    case CTL_DEL_CMD:
        if (!tgt_del_cmd(&d->tgt, m->arg)) r->status = CTL_E_NOTFOUND;
        break;
    case CTL_CLEAR_CMDS:
        tgt_clear_cmds(&d->tgt);
        break;
    case CTL_GET_TRIGGER:
        r->u.trig = d->trig;
        break;
    case CTL_SET_TRIGGER:
        d->trig   = m->u.trig;
        r->u.trig = d->trig;
        break;
    case CTL_CAPTURE:
        switch (m->arg) {
        case CAPA_START:
            d->cap_state = d->trig.enabled ? CAP_ARMED : CAP_RUNNING;
            break;
        case CAPA_STOP:
            d->cap_state = CAP_STOPPED;
            break;
        case CAPA_PAUSE:
            if (d->cap_state == CAP_RUNNING || d->cap_state == CAP_ARMED) {
                d->paused_from = d->cap_state;
                d->cap_state   = CAP_PAUSED;
            }
            break;
        case CAPA_RESUME:
            if (d->cap_state == CAP_PAUSED) d->cap_state = d->paused_from;
            break;
        case CAPA_CLEAR:
            d->pending_drop = 0;
            break;
        default:
            r->status = CTL_E_INVALID;
        }
        r->u.st.cap_state = (uint8_t)d->cap_state;
        break;
    case CTL_CLEAR_ERRORS:
        memset(d->stats.err_counts, 0, sizeof(d->stats.err_counts));
        d->err_sticky = 0;
        break;
    case CTL_SOFT_RESET:
        reset_state(d);
        break;
    default:
        r->status = CTL_E_INVALID;
    }
}
