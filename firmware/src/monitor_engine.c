#include "monitor_engine.h"

#include <string.h>

void mon_init(mon_t *m) { memset(m, 0, sizeof(*m)); }

void mon_reset(mon_t *m) {
    m->st                  = MS_UNSYNC;
    m->own                 = false;
    m->pending_flags       = 0;
    m->unexpected_reported = false;
}

void mon_flag_stretch(mon_t *m) { m->pending_flags |= EVF_STRETCH; }

static void emit(mon_t *m, uint64_t ts, uint8_t type, uint8_t flags, uint8_t addr, uint8_t data,
                 uint16_t err) {
    cap_event_t ev;
    cap_event_set_ts(&ev, ts);
    ev.type  = type;
    ev.flags = flags;
    ev.addr  = addr;
    ev.data  = data;
    ev.err   = err;
    if (m->emit) m->emit(m->ctx, &ev);
}

static uint8_t txn_flags(const mon_t *m) {
    uint8_t f = 0;
    if (m->rd) f |= EVF_READ;
    if (m->own) f |= EVF_TARGET;
    if (m->gcall) f |= EVF_GCALL;
    return f;
}

void mon_feed(mon_t *m, uint32_t w, uint64_t ts) {
    if (mon_word_is_event(w)) {
        uint8_t  x        = mon_word_bitcount(w);
        uint16_t err      = (x == 8 || x == 9) ? 0 : ERR_BUS_START_STOP;
        bool     in_txn   = m->st == MS_ADDR || m->st == MS_DATA || m->st == MS_DEAD;
        uint8_t  cur_addr = (m->st == MS_DATA || m->st == MS_DEAD) ? m->addr : ADDR_NONE;
        uint8_t  flags    = (m->st == MS_DATA || m->st == MS_DEAD) ? txn_flags(m) : 0;
        if (!mon_word_is_stop(w)) {
            emit(m, ts, in_txn ? EV_RESTART : EV_START, flags, cur_addr, 0, err);
            m->st                  = MS_ADDR;
            m->own                 = false;
            m->rd                  = false;
            m->gcall               = false;
            m->byte_idx            = 0;
            m->unexpected_reported = false;
        } else {
            if (m->st == MS_IDLE || m->st == MS_ADDR) err |= ERR_UNEXPECTED;
            emit(m, ts, EV_STOP, flags, cur_addr, 0, err);
            m->st                  = MS_IDLE;
            m->own                 = false;
            m->unexpected_reported = false;
        }
        return;
    }

    uint8_t d    = mon_word_data(w);
    bool    nack = mon_word_nack(w);
    uint8_t pf   = m->pending_flags;
    m->pending_flags = 0;

    switch (m->st) {
    case MS_UNSYNC:
        return;
    case MS_IDLE:
        if (!m->unexpected_reported) {
            emit(m, ts, EV_ERROR, pf, ADDR_NONE, d, ERR_UNEXPECTED);
            m->unexpected_reported = true;
        }
        return;
    case MS_ADDR: {
        m->addr     = d >> 1;
        m->rd       = (d & 1u) != 0;
        m->gcall    = m->addr == 0 && !m->rd;
        m->own      = !nack && m->is_own && m->is_own(m->ctx);
        m->byte_idx = 0;
        uint8_t f   = txn_flags(m) | pf;
        if (nack) f |= EVF_NACK;
        if (m->own) f |= EVF_EMU;
        if ((m->addr & 0x7Cu) == 0x78u) f |= EVF_10BIT;
        emit(m, ts, EV_ADDR, f, m->addr, d, nack ? ERR_ADDR_NACK : 0);
        m->st = nack ? MS_DEAD : MS_DATA;
        return;
    }
    case MS_DATA: {
        uint8_t f = txn_flags(m) | pf;
        if (nack) f |= EVF_NACK;
        if (m->own && (m->rd || !nack)) f |= EVF_EMU;
        uint16_t err = (!m->rd && nack) ? ERR_DATA_NACK : 0;
        emit(m, ts, EV_DATA, f, m->addr, d, err);
        m->byte_idx++;
        if (nack) m->st = MS_DEAD;
        return;
    }
    case MS_DEAD: {
        uint8_t f = txn_flags(m) | pf;
        if (nack) f |= EVF_NACK;
        emit(m, ts, EV_DATA, f, m->addr, d, ERR_UNEXPECTED);
        return;
    }
    }
}
